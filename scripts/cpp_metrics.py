"""Read-only PPR complexity reports. Run from the checkout root."""
import argparse
import collections
import contextlib
import functools
import importlib.metadata
import io
import json
import math
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
SOURCES = ("*.cpp", "*.cppm", "*.cc", "*.cxx", "*.h", "*.hpp", "*.inl")
VERSION = "1.26.1"


def run(*args, timeout=60):
    p = subprocess.run(args, cwd=ROOT, capture_output=True, timeout=timeout)
    if p.returncode:
        raise ValueError((p.stdout or p.stderr).decode(errors="replace")[:400] or f"{args[0]} failed")
    return p.stdout.decode("utf-8")


def revision(ref):
    return run("git", "rev-parse", "--verify", "--end-of-options", ref + "^{commit}").strip()


def group(path):
    if re.search(r"(^|[./])(generated|gen)[./]", path, re.I):
        return "generated"
    if re.search(r"(^|[./])(tests?|TestFixtures|TestAllocationFailure|UnitTest)[./]", path, re.I):
        return "tests"
    return "production" if path.startswith(("game/", "include/", "lib/")) else "other"


def logical(tokens, reader):
    operators = {"and": "&&", "or": "||", "not": "!"}
    for token in tokens:
        yield operators.get(token, token)


logical.ordering_index = 0


def analyze(path, text):
    import lizard
    processors = lizard.get_extensions([logical, "halstead", "cognitive", "nd"])
    # Lizard can report recursion skips on stderr and still return partial results.
    with contextlib.redirect_stderr(io.StringIO()) as warnings:
        info = lizard.FileAnalyzer(processors).analyze_source_code(path, text)
    if warnings.getvalue():
        raise ValueError(f"{path}: {warnings.getvalue()[:300]}")
    return [dict(name=f.name, signature=f.long_name, line=f.start_line, end=f.end_line,
                 cc=f.cyclomatic_complexity, cognitive=f.cognitive_complexity,
                 volume=round(f.halstead_volume, 2), nesting=f.max_nesting_depth,
                 nloc=f.nloc, params=len(f.full_parameters))
            for f in info.function_list if f.name != "catch"]


def source(path):
    file = (ROOT / path).resolve()
    if not file.is_relative_to(ROOT) or file.suffix not in {s[1:] for s in SOURCES}:
        raise ValueError("Expected a checkout-relative C++ source")
    return file.read_text(encoding="utf-8")


@functools.cache
def current(path):
    return analyze(path, source(path))


def rank(f):
    return max(f["cc"] / 20, f["cognitive"] / 30, f["volume"] / 8000)


def describe(f):
    return (f"{f['name']}:{f['line']} CC {f['cc']} Cog {f['cognitive']} "
            f"V {f['volume']:.0f} nesting {f['nesting']} NLOC {f['nloc']} params {f['params']}")


def summarize(files):
    summary = {}
    for category in ("production", "tests", "generated", "other"):
        scope = [rows for path, rows in files.items() if group(path) == category]
        rows = [r for file in scope for r in file]
        entry = dict(files=len(scope), no_functions=scope.count([]), functions=len(rows),
                     cc20=sum(f["cc"] >= 20 for f in rows))
        if rows:
            for key in ("cc", "cognitive", "volume", "nesting", "nloc", "params"):
                values = sorted(r[key] for r in rows)
                entry[key] = {f"p{p}": values[math.ceil(p * len(rows) / 100) - 1] for p in (50, 95, 99, 100)}
        summary[category] = entry
    return summary


def baseline(ref):
    commit = revision(ref)
    paths = run("git", "ls-tree", "-r", "--name-only", "-z", commit).split("\0")
    files = {}
    for path in paths:
        if path.endswith(tuple(s[1:] for s in SOURCES)):
            files[path] = analyze(path, run("git", "show", f"{commit}:{path}"))
    return dict(revision=commit, lizard=VERSION, summary=summarize(files), files=files)


def hotspots():
    history = run("git", "log", "-200", "--no-merges", "--name-only", "--format=", "--", *SOURCES)
    touches = collections.Counter(history.splitlines())
    paths = run("git", "ls-files", "-z", "--", *SOURCES).split("\0")
    ranked = []
    for path in paths:
        if group(path) != "production" or not (ROOT / path).is_file():
            continue
        rows = current(path)
        if rows:
            worst = max(rows, key=rank)
            ranked.append((rank(worst) * (1 + math.log1p(touches[path])), path, worst))
    print("Working tree, production; severity × (1 + ln(1 + file touches in last 200 non-merge C++ commits))")
    for _, path, f in sorted(ranked, reverse=True)[:12]:
        print(f"{touches[path]} touches {path} {describe(f)}")


def changes(old, new):
    # Preserve overloads and repeated signatures rather than overwriting them.
    def keyed(rows):
        seen = collections.Counter()
        for row in rows:
            sig = row["signature"]
            seen[sig] += 1
            yield (sig, seen[sig]), row
    before, after = dict(keyed(old)), dict(keyed(new))
    for key in sorted(before.keys() | after.keys()):
        a, b = before.get(key), after.get(key)
        if not a or not b:
            yield rank(a or b), ("+ " if b else "- ") + describe(a or b)
        else:
            delta = [f"{k} {a[k]}→{b[k]}" for k in ("cc", "cognitive", "volume", "nesting", "nloc", "params")
                     if a[k] != b[k]]
            if delta:
                yield max(rank(a), rank(b)), f"{b['name']}:{b['line']} " + " ".join(delta)


def diff(ref):
    commit = revision(ref)
    tracked = run("git", "diff", "--no-renames", "--name-only", "-z", commit, "--", *SOURCES)
    untracked = run("git", "ls-files", "--others", "--exclude-standard", "-z", "--", *SOURCES)
    original = set(run("git", "ls-tree", "-r", "--name-only", "-z", commit).split("\0"))
    paths = sorted(set((tracked + untracked).split("\0")) - {""})
    print(f"{commit[:12]} → working tree: {len(paths)} changed sources; signature changes appear as +/-")
    results = []
    for path in paths:
        old = analyze(path, run("git", "show", f"{commit}:{path}")) if path in original else []
        new = current(path) if (ROOT / path).exists() else []
        results.extend((score, path, text) for score, text in changes(old, new))
    print(f"{len(results)} function deltas; highest severity first (lexical, not ownership)")
    for _, path, text in sorted(results, reverse=True)[:20]:
        print(path, text)


def query(action, symbol, *args):
    if not symbol or symbol.startswith("-"):
        raise ValueError("Expected clice name or #id")
    data = json.loads(run("clice", "query", action, symbol, "--workspace", str(ROOT), *args, timeout=120))
    if data.get("stale"):
        raise ValueError("Stale clice index; refresh cpp with fresh:true")
    if "result" not in data:
        raise ValueError(data.get("error", "Missing clice result"))
    return data["result"]


@functools.cache
def outline(path):
    return query("document-symbols", path)["symbols"]


def project_path(file):
    path = Path(file)
    if path.is_relative_to(ROOT):
        relative = path.relative_to(ROOT).as_posix()
        if relative.startswith(("game/", "include/", "lib/", "tools/")):
            return relative
    return None


def owner(rows, member):
    containers = [r for r in rows if r["kind"] in ("Class", "Struct", "Union")
                  and r["startLine"] <= member["startLine"] and member["endLine"] <= r["endLine"]]
    return min(containers, key=lambda r: r["endLine"] - r["startLine"], default={})


def called_owner(call):
    rows = outline(project_path(call["file"]))
    for row in rows:
        if row["symbol"] == call["symbol"]:
            record = owner(rows, row)
            if record:
                return record["name"]
            return row["name"].rpartition("::")[0].split("::")[-1]
    return None


def components(methods, edges):
    adjacent = {m: set() for m in methods}
    for a, b in edges:
        adjacent[a].add(b)
        adjacent[b].add(a)
    remaining = set(methods)
    count = 0
    while remaining:
        count += 1
        todo = [remaining.pop()]
        while todo:
            found = adjacent[todo.pop()] & remaining
            remaining -= found
            todo.extend(found)
    return count


def cohesion(fields, spans, edges):
    # Assign references by definition range, not by possibly overloaded name.
    outside = collections.Counter()
    for field in fields:
        users = set()
        for ref in query("references", field)["references"]:
            path = project_path(ref["file"])
            if not path:
                continue
            hits = [m for m, (file, first, last) in spans.items()
                    if file == path and first <= ref["line"] <= last]
            if len(hits) == 1:
                users.add(hits[0])
            elif not hits:
                outside[path] += 1
        if users:
            first = min(users)
            edges.extend((first, m) for m in users)
    print(f"LCOM4 proxy {components(spans, edges) if spans else 'n/a'} (shared fields or direct calls)")
    for path, count in outside.most_common(4):
        print(f"Field refs outside matched methods: {path} {count}")


def hierarchy(tree):
    root = tree["root"]

    @functools.cache
    def longest(symbol):
        node = tree if symbol == root["symbol"] else query("type-hierarchy", symbol)
        parents = [longest(base["symbol"]) for base in node["supertypes"]]
        return [node["root"]["name"]] + max(parents, key=len, default=[])

    chain = longest(root["symbol"])
    print(f"DIT {len(chain)-1}, direct subtypes {len(tree['subtypes'])}: " + " → ".join(chain))


def direct_members(path, symbol):
    rows = outline(path)
    if not any(r["symbol"] == symbol and r["endLine"] > r["startLine"] for r in rows):
        raise ValueError("No multi-line class definition in clice outline")
    return {r["symbol"]: r for r in rows if r["kind"] in ("Method", "Operator", "Field")
            and owner(rows, r).get("symbol") == symbol}


def method_graph(methods, members):
    calls = {}
    spans = {}
    edges = []
    matched = []
    for symbol in sorted(methods):
        graph = query("call-graph", symbol, "--direction", "callees")
        for call in graph["callees"]:
            callee = call["symbol"]
            if callee in methods:
                edges.append((symbol, callee))
            elif project_path(call["file"]):
                calls[callee] = call
        file = project_path(graph["root"]["file"])
        if not file:
            continue
        body = next((r for r in outline(file) if r["symbol"] == symbol), None)
        if body:
            matches = [f for f in current(file) if f["end"] == body["endLine"]
                       and f["name"].split("::")[-1] == members[symbol]["name"]]
            if len(matches) == 1:
                spans[symbol] = (file, body["startLine"], body["endLine"])
                matched.extend(matches)
    return calls, spans, edges, matched


def structural(action, target):
    tree = query("type-hierarchy", target, "--fresh")
    hierarchy(tree)
    if action == "hierarchy":
        return
    root = tree["root"]
    path = project_path(root["file"])
    if not path:
        raise ValueError("Select a project type")
    members = direct_members(path, root["symbol"])
    fields = {k for k, r in members.items() if r["kind"] == "Field"}
    methods = members.keys() - fields
    calls, spans, edges, matched = method_graph(methods, members)
    print(f"{path}:{root['line']} fields {len(fields)}, methods {len(methods)}, "
          f"WMC {sum(m['cc'] for m in matched)} (matched {len(matched)}/{len(methods)})")
    if methods - spans.keys():
        print("Unmatched (including default/deleted):", ", ".join(sorted(
            members[k]["name"] for k in methods - spans.keys())[:8]))
    print(f"Project RFC (one hop) {len(methods) + len(calls)}, direct external callees {len(calls)}, "
          f"callee files {len({c['file'] for c in calls.values()})}")
    names = [called_owner(c) for c in calls.values() if c["kind"] in ("Method", "Operator")]
    owners = collections.Counter(n for n in names if n)
    print(f"Call-only CBO proxy {len(owners)} ({sum(not n for n in names)} unresolved); "
          "top owners by distinct callees:", ", ".join(f"{n} {v}" for n, v in owners.most_common(8)))
    if action == "class":
        cohesion(fields, spans, [(a, b) for a, b in edges if a in spans and b in spans])
        for f in sorted(matched, key=rank, reverse=True)[:6]:
            print(describe(f))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["baseline", "file", "function", "diff", "hotspots",
                                          "class", "hierarchy", "coupling"])
    parser.add_argument("target", nargs="?", default="")
    args = parser.parse_args()
    action, target = args.action, args.target
    if importlib.metadata.version("lizard") != VERSION:
        raise ValueError(f"Expected lizard=={VERSION}; see .opencode/CONFIGURATION.md")
    if action == "baseline":
        json.dump(baseline(target or "HEAD"), sys.stdout, allow_nan=False)
    elif action == "hotspots":
        hotspots()
    elif action == "diff":
        diff(target or "HEAD")
    elif action in ("file", "function"):
        path, _, selector = target.partition(":")
        rows = current(path)
        if action == "function":
            rows = [r for r in rows if selector and (r["name"] == selector or r["name"].endswith("::" + selector)
                    or (selector.isdecimal() and r["line"] <= int(selector) <= r["end"]))]
            if not rows:
                raise ValueError("No matching Lizard function; use path:line or path:name and verify cpp outline")
        print(f"{path}: {len(rows)} Lizard matches, {sum(r['cc'] >= 20 for r in rows)} CC≥20; verify coverage with cpp")
        for row in sorted(rows, key=rank, reverse=True)[:12]:
            print(describe(row))
    else:
        structural(action, target)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, subprocess.SubprocessError, importlib.metadata.PackageNotFoundError) as error:
        sys.exit(f"Metrics unavailable: {error}")
