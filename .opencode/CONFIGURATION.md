# PPR on OpenCode V2

The tracked `opencode.json` and `.opencode/commands/` define the shared workflow.
[AGENTS.md](../AGENTS.md) defines engineering requirements. OpenCode discovers
both `.agents/skills/` and `.opencode/skills/` automatically. Check the effective
catalog in a fresh session; a checkout, package cache or permission alone does
not prove a tool is available.

## Choosing a session

| Start with | Use for | Explicit command model |
|---|---|---|
| `/work <task>` | Bounded changes, tests, reproduction, summarizing logs | `opencode-go/deepseek-v4.1-flash#low` |
| `/expert <task>` | Ambiguous design, numerics, GPU synchronization, lifetime, hard regressions | `openai/gpt-6.3-astra#medium` |

As of [December 14, 2026](https://api-docs.deepseek.com/updates), OpenCode Go
lists **DeepSeek V4.1 Flash 1214** under the existing `deepseek-v4.1-flash`
ID. `/work` and explicitly delegated `explore` tasks both use `#low`. The ID
tracks Go's release; don't append `-1214` to pin it.

These foreground commands select a model for the command, not a quota guard.
Check the selected model before continuing: changing agents alone does not
reset it. Normal prompts retain the user's model choice. Other unbound children
may inherit the parent model. `implement-team` is an explicit multi-model workflow.

For subscription use, connect OpenAI with **Sign in with ChatGPT**, and OpenCode
with the intended Go workspace. Check **Use balance** is off in the Go console
and check the account's extra usage settings. Stop when the intended route is
unavailable. The harness neither verifies entitlement nor changes billing.
Go's paid models share rolling, weekly and monthly limits.

Keep one writer per overlapping scope. Reuse an authorized reviewer across
related changes; give them the original acceptance criteria, phase base, delta
and open risks. For an independent follow-up, start a fresh session with the checkout
and revision, goal, constraints, changed paths, decisive observations, failed
hypotheses, remaining question and pending gates. Pass log paths, not transcripts.
Use `/plan` for verification planning, `/validate` for execution and `/review`
for a scoped review. These commands do not select a premium model.

## Recommended tools

- Use the [cpp tool powered by clice](#clice) for C++, native V2 file tools and Git. The project
  disables the inherited CodeGraph MCP prompt; its CLI remains available for
  shader navigation and fallback. RTK is the only optional shell filter. Verify
  raw diagnostics and exit status; retain logs outside the source tree.
- Use the project skills for build, modules, HAL, allocators, concurrency,
  Slang, test updates, validation and review when applicable. Use Git planning,
  diagrams, debugging, profiling and asset skills only for their own tasks.
- Microsoft Learn is portable. Nsight Systems, Blender, Browse, CLion and
  platform tools are host integrations. Prefer native search for literals.
- Warming is off; automatic compaction remains enabled. The project excludes
  Superpowers bootstrap and its bundled skills, and the Google-only Antigravity
  auth plugin. Their global installs are untouched. For an explicit local
  opt-in, enable the installed plugin by ID in the host overlay and verify the
  effective registry. Session archaeology is denied while Reflect is unavailable.

## Linux bootstrap

Use a checkout containing the tracked `.opencode/` directory, `opencode.json`,
`clice.toml` and `scripts/`. Install Git, [OpenCode V2](https://opencode.ai/docs/)
(tested with 2.5.1), Python 3.10+ with `venv` and pip. The first install needs
GitHub Releases and PyPI access. No global plugins, API keys, model calls or
copied caches are required for these checks. Configure personal subscriptions
separately as [above](#choosing-a-session).

Run from the checkout root. Put `~/.local/bin` on the **service** PATH as well
as the shell PATH before launching OpenCode. Start with the build-independent
phase; an explicit `SKIP index` here means semantic navigation is not yet verified.

```sh
export PATH="$HOME/.local/bin:$PATH"
python3 scripts/setup_harness.py --tools-only
python3 scripts/setup_harness.py --tools-only --check
```

For the full Linux x86-64 setup, install the [native toolchain and vcpkg
prerequisites](skills/build-system/SKILL.md#linux--native-shell-and-clanglibc)
including `VCPKG_ROOT`, the matching Clang scanner and libc++ module manifest.
Build the selected preset before indexing so generated module inputs exist:

```sh
cmake --preset clang-rel
cmake --build --preset clang-rel --target app.game
python3 scripts/setup_harness.py
python3 scripts/setup_harness.py --check
```

Expect `OK metrics`, `OK clice`, `OK index` and `OK plugins` from the
[bootstrap](../scripts/setup_harness.py). It checks **this checkout's** plugin
paths, allowing for cold discovery. If discovery fails, inspect `opencode service
status` and `opencode api plugin.list --param "location[directory]=$PWD"`.
In a new session confirm `cpp` can find `GameApplication` and `metrics` can
report its hierarchy. Registration alone cannot verify the service's PATH.
Maintainers can run `node --test scripts/tests/harness.test.mjs` (Node 22+)
and `python3 -m unittest scripts.tests.test_setup_harness` without inference.

The installer has pinned glibc Linux x86_64 and aarch64 archives; the latter
does not establish an ARM engine build. It installs the
hash-locked metrics wheels in a user venv and, if absent from PATH, verifies
the release archive SHA-256 and installs clice under `~/.local/opt` with a
`~/.local/bin/clice` link. Existing clice binaries are version checked. Make
`~/.local/bin` available to the OpenCode service as well. A custom
`PPR_METRICS_PYTHON` is verified, never provisioned.

Run after building `app.game` with `clang-rel` (or pass `--preset clang-dev`
for a Dev build). The preset flag selects the index to prepare, not the
checkout default; see [clice](#clice) to select Dev for tools. If build inputs
are missing, installation can still finish, but the index check fails: build
and rerun. Setup checks the live plugin registry and runs local metrics and
hierarchy smoke checks. `--check` skips downloads, installs and explicit
indexing. Any failed component returns a nonzero exit.

## clice

OpenCode V2 loads [ppr-clice.js](plugins/ppr-clice.js) as a local server plugin.
It registers one direct tool, `cpp`. The `context` and `compaction` hooks use
the same reminder when `cpp` is available to preserve the cached prompt prefix.
It leaves summaries, shell commands and model selection alone.

| Action | Target |
|---|---|
| `find` | A symbol name (top six; qualify to narrow) |
| `read`, `refs`, `callers`, `callees` | Qualified name, returned `#id` or `file:line:column` |
| `outline`, `impact` | Checkout-relative file |

Example: `{"action":"refs","target":"ColonyDriver::setSpeed","fresh":true}`.
The first `outline` page flags [structural signals](../docs/cpp-engineering.md#structural-ownership-review)
from the full symbol list before pagination. It uses the last indexed line,
approximate member counts by enclosing line range and up to three examples
each of large types and functions. Check both declaration and implementation;
one-line nesting, macros and incomplete coverage can distort counts. The
outline cannot determine visibility, coupling or whether an owner is cohesive.

Use `fresh:true` once after edits or a stale warning. Then parallelize reads
of the stable index. [Writer coordination](lib/clice.mjs) queues refreshes and
semantic metrics per checkout within a shared plugin runtime. An explicit
external writer conflict gets one bounded retry. If still locked, identify the
active indexer and wait for its result; never delete a live lock. Avoid running
CLI indexing alongside plugin refreshes. For long results pass the
returned `offset` with the same query. Use bounded reads for exact patch
context and search for literal assignments, macros, Slang and logs. If the
tool is missing, check the project plugin status and use the CLI below.

Install the matching [v1.2.0 archive](https://github.com/clice-io/clice/releases/tag/v1.2.0)
for the host, verify the release digest, unpack the full distribution and put
its `bin` on the OpenCode shell PATH. The Linux GNU binary reports
`1.0.0+g125e55d`; `125e55d` is the release commit. No MCP bridge is required.

Run from the checkout root. [clice.toml](../clice.toml) selects the `clang-rel`
database directly, avoiding an older root `compile_commands.json`. Use an
existing configured build with generated module maps, headers and `std.cppm`
available. For a new worktree follow `build-system` for its own preset first.
Never copy another checkout's database or `.clice/` cache. Verify the path and
flags before indexing:

```sh
clice command lib/engine/sim/tick/Sim.Tick.cppm
clice index -j 4
clice query symbol-search FixedTimestep --limit 3
clice query read-symbol FixedTimestep::advance
clice query call-graph ColonyDriver::runHeldTicks --direction callers
clice query references ColonyDriver::setSpeed
```

For Dev, pass `--configuration clang-dev` to both indexing and queries or set
`default_configuration = "clang-dev"` in ignored `.clice/clice.local.toml`.
For another preset, including Windows, use a matching local rule, for example:

```toml
default_configuration = "clang-cl-rel"

[[rules]]
configuration = "clang-cl-rel"
compile_commands = ["out/build/clang-cl-rel/compile_commands.json"]
```

Check the chosen database exists, uses this worktree's paths and includes the
target. Validate navigation on each host; a Linux index cannot answer Windows
backend questions. Reindex after branch, build graph or toolchain changes.
Inspect index errors even on exit 0 (`--json`: `failed`, `compiledWithErrors`,
`tooBig`). Regenerate missing build inputs before retrying. When setup is
unavailable, use the [repository fallbacks](../AGENTS.md#working-in-this-repository).

Use the returned symbol ID (quote `#…`) or `file:line:column` to resolve
overloads. Prefer `symbol-search` over `definition` for locations: the latter
can include an entire class. Filter `document-symbols` and `impact-analysis`
locally before returning large results. Preserve `error` and `stale` fields.
Use `--fresh` after edits, e.g. `clice query read-symbol FixedTimestep::advance --fresh`.
Call graphs can omit test macros; verify with `references`. Check literal
`export import` lines for re-exports; `file-deps` reports includes.

## Cpp metrics

The [metrics plugin](plugins/ppr-metrics.js) runs [cpp_metrics.py](../scripts/cpp_metrics.py)
locally. The [Linux bootstrap](#linux-bootstrap) installs
[Lizard](https://github.com/terryyin/lizard). For metrics alone, use a
dedicated Python 3.10+ environment. From the checkout root on Linux:

```sh
envdir="$HOME/.local/share/ppr-metrics/1.26.1"
python3 -m venv "$envdir"
"$envdir/bin/python" -m pip install --require-hashes -r scripts/metrics-requirements.txt
"$envdir/bin/python" -m unittest scripts.tests.test_cpp_metrics
"$envdir/bin/python" scripts/cpp_metrics.py file game/Game.Application.cpp
```

Windows PowerShell:

```powershell
$envdir = "$HOME\.local\share\ppr-metrics\1.26.1"
py -3 -m venv $envdir
& "$envdir\Scripts\python.exe" -m pip install --require-hashes -r scripts/metrics-requirements.txt
& "$envdir\Scripts\python.exe" -m unittest scripts.tests.test_cpp_metrics
```

For another location set `PPR_METRICS_PYTHON` to the absolute interpreter
path in the OpenCode service environment. The plugin never installs packages.
Use `metrics` with `action` and `target`, or pass both positionally to the CLI.

| Action | Target | Report |
|---|---|---|
| `file` | `game/Game.Application.cpp` | Highest severity functions |
| `function` | `game/Game.Application.cpp:advanceWorldJob_` or `path:line` | Matches, including overloads |
| `class` | `GameTools` or clice `#id` | Ownership, call graph, field usage and complexity |
| `coupling` | Type or `#id` | Class summary without field-reference sweep |
| `hierarchy` | Type or `#id` | Longest indexed base path, direct subtypes |
| `diff` | Git revision, default `HEAD` | Working tree including staged and untracked C++; top 20 function deltas |
| `hotspots` | Omit | Top 12 production files by worst function and recent Git activity |

Class, coupling and hierarchy require [clice](#clice) and request a fresh
index. Use a qualified name or ID when ambiguous. Reuse reports for unchanged
inputs. For a full, reproducible snapshot redirect CLI-only
`baseline <commit>` to local JSON. This reads Git objects, not local edits.
The scope is tracked C++ under `lib`, `game` and `include`, separating tests
by path/name, generated files by `gen`/`generated` path segments and other
files such as tooling. Empty function lists are visible in the report.

Interpret results using the [engineering guide](../docs/cpp-engineering.md#complexity-evidence).
If tools or index coverage are unavailable, record the gap and inspect
the affected owners manually.

## Host integrations

Use the ignored `.opencode/opencode.jsonc` in **each checkout** for local setup,
or the user config for tools appropriate in all projects. Copy only working
entries. A project server definition replaces the full inherited entry.
Check the IDE's actual endpoint and paths before use. Grant external-directory
access only for the specific host paths needed.

```jsonc
{
  "$schema": "https://opencode.ai/config.json",
  "mcp": {
    "servers": {
      "clion": { "type": "remote", "url": "http://127.0.0.1:64362/stream" },
      "WinDbg": {
        "type": "local",
        "command": ["{env:LOCALAPPDATA}/Microsoft/WindowsApps/Microsoft.WinDbg_8wekyb3d8bbwe/DbgX.Mcp.Proxy.exe"],
        "timeout": { "catalog": 60000, "execution": 60000 }
      },
      "pix-mcp": {
        "type": "local", "command": ["local-services/pix/pix-mcp.exe"],
        "timeout": { "catalog": 60000, "execution": 60000 }
      },
      "searxng": {
        "type": "local", "command": ["node", ".opencode/node_modules/mcp-searxng/dist/cli.js"],
        "environment": { "SEARXNG_URL": "http://127.0.0.1:8080" }
      }
    }
  }
}
```

See [local services](../local-services/README.md) for Windows installation,
PIX capture deadlines and the optional SearXNG backend. Verify with
`opencode mcp list` from the intended checkout. Connectivity is not proof of
debugger attachment or successful capture.

## Comparing changes

Use matched scoped edits, cross-module investigations and performance diagnoses.
Hold revision, workload, hardware, cache state, model and effort constant when
comparing harnesses, then vary effort separately. Record accepted behavior,
gates, corrections, elapsed time, retries, tool output and provider usage.
Separate cached input, uncached input and output. Use actual allowance deltas
when available; do not infer savings from the context window or request counts.
