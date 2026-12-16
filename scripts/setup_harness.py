#!/usr/bin/env python3
"""Install and check PPR's Linux C++ navigation and complexity tools."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.request


ROOT = Path(__file__).resolve().parents[1]
LOCAL = Path.home() / ".local"
LOCK = ROOT / "scripts/metrics-requirements.txt"
CLICE = "1.2.0"
ARCHIVES = {
    "x86_64": "a85066b2161cbbb254bb2ee1caf457b595328d8f6c99981b29a1484844503c3d",
    "aarch64": "0001e2d8b520b88d5cf6fcadaacae8a8a4a10884d4ad542d3eac20a773460267",
}


def run(*args, timeout=120):
    p = subprocess.run(args, cwd=ROOT, capture_output=True, text=True, timeout=timeout)
    if p.returncode:
        # clice emits structured failures on stdout alongside unrelated warnings.
        detail = (p.stdout.strip()[:600] + "\n" + p.stderr.strip()[:600]).strip()
        raise ValueError(f"{args[0]} exited {p.returncode}: {detail}")
    return p.stdout


def install_clice(arch, destination):
    filename = f"clice-{CLICE}.{arch}-unknown-linux-gnu.tar.gz"
    url = f"https://github.com/clice-io/clice/releases/download/v{CLICE}/{filename}"
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=destination.parent) as temp:
        archive = Path(temp) / filename
        with urllib.request.urlopen(url, timeout=90) as response, archive.open("wb") as out:
            shutil.copyfileobj(response, out)
        if hashlib.sha256(archive.read_bytes()).hexdigest() != ARCHIVES[arch]:
            raise ValueError(f"SHA-256 mismatch: {filename}")
        unpacked = Path(temp) / "dist"
        with tarfile.open(archive, "r:gz") as tar:
            for entry in tar:
                path = Path(entry.name)
                if (not path.is_relative_to("clice") or ".." in path.parts
                        or not (entry.isfile() or entry.isdir())):
                    raise ValueError(f"Unexpected archive entry: {entry.name}")
                tar.extract(entry, unpacked)
        check_version(unpacked / "clice/bin/clice")
        unpacked.rename(destination)


def check_version(binary):
    if "1.0.0+g125e55d" not in run(binary, "--version"):
        raise ValueError(f"Expected clice v{CLICE} (125e55d) at {binary}")


def clice(check):
    arch = platform.machine()
    if arch not in ARCHIVES or platform.libc_ver()[0] != "glibc":
        raise ValueError("Automatic clice installation requires glibc x86_64 or aarch64")
    existing = shutil.which("clice")
    if existing:
        check_version(existing)
        return
    link = LOCAL / "bin/clice"
    if check:
        raise ValueError("clice missing from PATH")
    destination = LOCAL / "opt" / f"clice-{CLICE}"
    if not destination.exists():
        install_clice(arch, destination)
    binary = destination / "clice/bin/clice"
    check_version(binary)
    if not link.exists():
        link.parent.mkdir(parents=True, exist_ok=True)
        link.symlink_to(binary)
    if not shutil.which("clice"):
        raise ValueError("Add ~/.local/bin to the shell and OpenCode service PATH, then rerun")


def metrics(check):
    env = LOCAL / "share/ppr-metrics/1.26.1"
    override = os.environ.get("PPR_METRICS_PYTHON")
    python = Path(override) if override else env / "bin/python"
    if not python.is_absolute():
        raise ValueError("PPR_METRICS_PYTHON must be absolute")
    if not python.is_file() and not check and not override:
        run(sys.executable, "-m", "venv", env)
    if not python.is_file():
        raise ValueError(f"Missing interpreter {python}; check PPR_METRICS_PYTHON or run setup")
    expected = [line.split()[0] for line in LOCK.read_text().splitlines() if line.strip()]
    probe = ("from importlib.metadata import distributions; "
             "print('\\n'.join(d.name.lower()+'=='+d.version for d in distributions()))")

    def missing():
        return set(item.lower() for item in expected) - set(run(python, "-I", "-c", probe).splitlines())

    if missing() and not check and not override:
        if not (env / "pyvenv.cfg").is_file():
            raise ValueError(f"Not a virtual environment: {env}")
        run(python, "-I", "-m", "pip", "--disable-pip-version-check", "install",
            "--only-binary=:all:", "--require-hashes", "-r", LOCK)
    gaps = missing()
    if gaps:
        raise ValueError(f"{python} needs {sorted(gaps)}; install from {LOCK}")
    run(python, "-B", "-m", "unittest", "scripts.tests.test_cpp_metrics")
    print(run(python, "-I", "scripts/cpp_metrics.py", "function",
              "game/Game.Application.cpp:runGame").splitlines()[0])


def plugins():
    expected = {name: ROOT / ".opencode/plugins" / f"{name}.js"
                for name in ("ppr-clice", "ppr-metrics")}
    for path in [*expected.values(), ROOT / ".opencode/lib/clice.mjs"]:
        if not path.is_file():
            raise ValueError(f"Missing plugin file: {path}")
    version = run("opencode", "--version").strip()
    if not version.removeprefix("opencode v").startswith("2."):
        raise ValueError(f"Expected OpenCode V2, found {version}")
    # On a cold location the first plugin.list may precede plugin discovery.
    for pause in (0, 0.25, 0.5, 1, 2):
        if pause:
            time.sleep(pause)
        registry = json.loads(run("opencode", "api", "plugin.list", "--param", f"location[directory]={ROOT}"))
        active = {item["id"] for item in registry["data"]
                  if item["id"] in expected and item["state"]["status"] == "active"
                  and Path(item["source"].get("path", "")).resolve() == expected[item["id"]]}
        if active == expected.keys():
            print(f"{version}: active plugins from {ROOT}")
            return
    raise ValueError(f"Missing or inactive checkout plugins: {sorted(expected.keys() - active)}")


def check_build(preset):
    database = ROOT / "out/build" / preset / "compile_commands.json"
    if not database.is_file():
        raise ValueError(f"Configure and build {preset} first: missing {database}")
    entries = json.loads(database.read_bytes())
    source = ROOT / "game/Game.Application.cpp"
    entry = next((e for e in entries if Path(e["directory"]) / e["file"] == source), None)
    if not entry or Path(entry["directory"]) != database.parent:
        raise ValueError(f"Regenerate {database} for this checkout")
    if not any(Path(e["file"]).name == "std.cppm" and (Path(e["directory"]) / e["file"]).is_file()
               for e in entries):
        raise ValueError(f"Missing std.cppm in {database}")
    if not (database.parent / "game/CMakeFiles/app.game.dir/Game.Application.cpp.o.modmap").is_file():
        raise ValueError(f"Build app.game with {preset} to generate module maps")


def index(check, preset):
    check_build(preset)
    scope = ["--workspace", str(ROOT), "--configuration", preset]
    if not check:
        report = json.loads(run("clice", "index", *scope, "-j", "4", "--json", timeout=1800))
        problems = {key: len(report[key]) for key in ("failed", "compiledWithErrors", "tooBig") if report[key]}
        if problems or not report["completed"] or report["damaged"] or report["unsaved"]:
            raise ValueError(f"Incomplete index {problems}; inspect {report['sessionDir']}")
        print(f"{preset}: {report['indexedTus']} indexed TUs, {report['symbolCount']} symbols")
    result = json.loads(run("clice", "query", "type-hierarchy", "GameApplication", *scope))
    if (result.get("stale") or result["result"]["root"]["file"] != str(ROOT / "game/Game.Application.cpp")
            or not result["result"]["supertypes"]):
        raise ValueError(f"Stale or incomplete {preset} index; rerun setup without --check")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="verify only; no installs or explicit indexing")
    parser.add_argument("--tools-only", action="store_true",
                        help="bootstrap or check tools and plugins before the first C++ build; skip index")
    parser.add_argument("--preset", choices=["clang-rel", "clang-dev"], default="clang-rel")
    args = parser.parse_args()
    if sys.platform != "linux" or sys.version_info < (3, 10):
        sys.exit("Requires Linux and Python 3.10+")
    failed = []
    if not shutil.which("git"):
        print("FAIL git: required for diff and hotspot reports", file=sys.stderr)
        failed.append("git")
    for name, task in (("metrics", lambda: metrics(args.check)), ("clice", lambda: clice(args.check)),
                       ("index", lambda: index(args.check, args.preset)), ("plugins", plugins)):
        if name == "index" and args.tools_only:
            print("SKIP index: --tools-only; run full setup after building")
            continue
        if name == "index" and "clice" in failed:
            print("SKIP index: clice unavailable")
            continue
        try:
            task()
        except (OSError, ValueError, KeyError, subprocess.SubprocessError, tarfile.TarError) as error:
            print(f"FAIL {name}: {error}", file=sys.stderr)
            failed.append(name)
        else:
            print(f"OK {name}")
    return int(bool(failed))


if __name__ == "__main__":
    sys.exit(main())
