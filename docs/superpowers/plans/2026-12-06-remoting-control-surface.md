# Remoting Control Surface Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Control a running PPR host through its production operations and obtain evidence of their effects without guessing coordinates or restarting the world.

**Architecture:** `engine.remoting` projects explicitly published typed models and actions into one sealed catalogue. `Application` owns the optional endpoint; editor and game owners remain responsible for input, mutation and settlement. Compiler diagnostics and conditional post-treatment installation are independent deliveries.

**Tech Stack:** C++23 modules, CMake 4.4+/Ninja, standalone Asio 1.38.2, simdjson 5.3.0, restricted JSON-RPC 2.0/UTF-8 JSONL, OpenRPC 1.3.2, Python 3.10+.

**Spec:** `docs/superpowers/specs/2026-12-06-remoting-control-surface-design.md`

## Global Constraints

- Linux lead, Windows required. No new build flavor; absent startup authority means no remoting resources. Explicit CLI port, loopback only, token never logged.
- One authenticated controller, one outstanding operation, one deciding owner, four delivery phases. Use the spec's exact limits, methods, close/error rules and completion meanings.
- Core-only PPR dependency for remoting; vendor headers confined to private implementation units. No global lookups in features, retained replaced-driver pointers, blocking main-thread I/O or waits, remote-only gameplay paths or independent GPU slot.
- Partition implementations use `module engine.remoting; import :protocol;` etc., never `module engine.remoting:protocol;`. Register interfaces/implementations with their owning target in the same commit.
- `PPR_RETURN_ERROR_ON_FAIL`, `PPR_RETURN_UNEXPECTED_ON_FAIL` or `PPR_RETURN_ON_FAIL` for ordinary propagation; `PPR_RETAIN_ERROR_ON_FAIL` for best-effort cleanup. Do not translate `bad_alloc` to a recoverable error. Use `PPR_UNIT_TEST` and `PPR_TEST_ASSERT`, not production assertions for tests.
- No public `RemoteField`, feature-authored `RemoteCommand`, remote controllers, `step N`, TOML catalogue, MCP server, automatic reload, global registry, broad refactors or unrelated staged files.

## Review Focus

1. A schema bound of `UINT64_MAX` rounds as `double`; `exact_model_projection` (T4) must document and round-trip the exact decimal value.
2. A late old-client completion arrives after reconnect with identical ID; `connection_generation` (T6) must prove it cannot answer or mutate the new request.
3. Focus loss while a background-origin drag is held; `remote_edges_follow_native_replay` (T8) must prove release/reset before the next controller gets input.
4. An already-submitted old frame arrives after the capture barrier and a replacement drops; `capture_matches_new_present` (T9) must reject the old frame and stamp the replacement.
5. An included shader changes without changing the root filename; `compile_same_name_new_include` (T12) must prove fresh target code and unchanged live generation.

---

## File structure and exact commit manifests

Run the following definitions in the persistent Linux execution shell at checkout root. The arrays are also the file map: each task's **Files** refers to its literal path list here; `git add -- "${Fxx[@]}"` is an exact allowlist, not a glob over the working tree. Brace expansion names **both** files. `A`, `C`, `R`, `S`, `T`, `P`, `D` below are path prefixes only.

```bash
A=lib/engine/app C=lib/engine/core R=lib/engine/remoting S=lib/engine/shader
T=lib/engine/tests/app P=game/ui D=$A/ui/widgets
F01=(docs/superpowers/plans/2026-12-06-remoting-measurements.md)
F02=(game/Game.Config.{cppm,cpp} "$P"/ColonyPanel.cpp "$D"/App.UI.Widgets.Display.{cppm,cpp} "$P"/Game.UI.Tests.cpp)
F03=("$C"/Core.Action.cppm "$C"/Core.cppm "$C"/CMakeLists.txt game/Game.SessionService.{cppm,cpp} game/Game.SessionService.Tests.cpp game/Game.Application.cpp)
F04=(lib/engine/CMakeLists.txt "$R"/CMakeLists.txt "$R"/Remoting.cppm "$R"/Remoting.Protocol.cppm "$R"/Remoting.Catalogue.{cppm,cpp} "$T"/App.Remoting.Tests.cpp "$T"/App.Tests.cpp "$T"/CMakeLists.txt codemap.md)
F05=("$R"/Remoting.Protocol.{cppm,cpp} "$R"/CMakeLists.txt "$T"/App.Remoting.Tests.cpp third_party/simdjson/README.md third_party/README.md)
F06=(vcpkg.json third_party/Asio/{README.md,LICENSE} third_party/README.md "$R"/Remoting.Socket.{cppm,cpp} "$R"/Remoting.Service.{cppm,cpp} "$R"/Remoting.cppm "$R"/CMakeLists.txt "$T"/App.Remoting.Tests.cpp)
F07=("$A"/App.Application.{cppm,cpp} "$A"/CMakeLists.txt game/Game.Config.{cppm,cpp} game/Game.Config.Tests.cpp game/Game.Application.cpp game/CMakeLists.txt "$T"/App.RunGate.Tests.cpp)
F08=("$A"/App.Application.Editor.{cppm,cpp} "$A"/input/App.Input.Remote.{cppm,cpp} "$A"/CMakeLists.txt "$T"/App.ImGuiRouting.Tests.cpp)
F09=("$A"/App.Application.Editor.{cppm,cpp} game/Game.Application.cpp game/Game.Display.{cppm,cpp} game/Game.Display.Tests.cpp "$T"/App.RunGate.Tests.cpp)
F10=(game/Game.Application.cpp game/Game.SessionService.{cppm,cpp} game/Game.SessionService.Tests.cpp "$A"/App.Application.Editor.cpp)
F11=(scripts/game_control.py scripts/tests/test_game_control.py scripts/tests/game_control_live.py "$P"/Game.UI.Tests.cpp game/CMakeLists.txt docs/remoting.md docs/superpowers/plans/2026-12-06-remoting-measurements.md)
F12=("$S"/Shader.{cppm,cpp} "$A"/App.Application.Editor.{cppm,cpp} "$T"/App.Shader.Tests.cpp scripts/tests/game_control_live.py)
F13=("$A"/renderer/App.Renderer.PostProcessPass.{cppm,cpp} "$A"/frame/App.Frame.RenderLane.cppm "$A"/App.Application.Editor.{cppm,cpp} "$T"/App.PostProcess.Tests.cpp scripts/tests/game_control_live.py docs/superpowers/plans/2026-12-06-remoting-measurements.md)
```

**Module/target key** (applies to every occurrence above):

| Unit(s) | Declaration / registration | Single responsibility |
|---|---|---|
| `Core.Action`, `Core` | `export module engine.core:action;`, `export module engine.core;` / `engine.core` | Header-only neutral typed spec; umbrella re-export. |
| `Remoting`, `Remoting.Protocol`, `.Catalogue`, `.Socket`, `.Service` | `export module engine.remoting;`, partitions `:protocol`, `:catalogue`, `:socket`, `:service` / new `engine.remoting` | Umbrella, owned values/codec, model projection, private socket, session/lifecycle respectively. Make socket an **internal implementation partition** (`module engine.remoting:socket;` in its `.cppm`, internal declarations, not re-exported); its `.cpp` opens primary and imports `:socket`. No external importer sees Asio. |
| `App.Application`, `App.Application.Editor`, `App.Input.Remote`, `App.UI.Widgets.Display` | `engine.app:application`, `:application_editor`, `:input.remote`, `:ui.widgets.display` / `engine.app` | Run owner, editor ownership, input edge schedule, display widget draft. Keep input implementation detail internal as for socket; editor may forward-declare its owned implementation. |
| `App.Frame.RenderLane`, `App.Renderer.PostProcessPass` | `engine.app:frame.render_lane`, `:renderer.post_process_pass` / `engine.app` | Packet/result generation stamps; owner-lane treatment resources. Reuse existing lane operation tickets, not a new executor. |
| `Game.Config`, `Game.Display`, `ColonyPanel`, `Game.SessionService` | `game.config`, `game.display`, `game.colony.panel`, `game.application:session_service` / **both** `app.game` and `game.tests` | Typed schema/invocation; artifact policy; UI input; session effects. `Game.Application.cpp` is `module game.application;` in **app.game only**, wiring private `TurboLarbin`. `Shader.*` is `engine.shader` / `engine.shader`. |
| `Game.*Tests.cpp` including `ui/Game.UI.Tests.cpp` | `module game.tests;` / `game.tests` | Game tests within existing named groups. |
| `$T/App.*Tests.cpp` | `module engine.tests.app;` / `engine.tests.app` | Private leaves. New `App.Remoting.Tests.cpp` defines `remotingTests()`; `App.Tests.cpp` forward-declares/accesses it once. No test partition. |
| CMake files, manifest, third-party notices, codemap, docs, scripts | Non-module | Source registration/target edges, dependency audit, navigation, measurements/protocol contract, Python CLI and black-box checks respectively. |

Use the existing public CXX_MODULES file set for `.cppm`, private sources for `.cpp`; same-parent `import :partition;`, cross-target primary imports only. New public remoting partitions re-exported once. `setup_ppr_project(engine.remoting INTERNAL_PUBLIC_DEPS engine.core …)`; append dependencies in the task needing them. Actual discovery in `game.tests` must not require linking the private `TurboLarbin` implementation.

## Native execution, evidence and common steps

DeepSeek v4.1 Flash 1017 is implementer, build owner and validator. Native `superpowers:executing-plans`, **not** per-task implementer subagents. Start with `using-git-worktrees`: clean feature worktree `remoting-control-surface` from the agreed base commit. Record `git rev-parse HEAD`, `git status --porcelain=v1` in source and new worktree. Preserve the dirty original; never stash, reset, copy assets or import its diff. If these approved docs are not committed, copy **only these two files** into their exact paths in the feature worktree, commit only those paths as `docs: carry approved remoting design and plan`, then require empty status. Do not use shared build trees. Set `BASE0=$(git rev-parse HEAD)` there.

Load `test-driven-development`, `unit-test-updater`, `build-system`, `validation`; follow executing-plans' `sdd-workspace`, `task-start`, `task-done` and ledger procedure. Keep raw logs under `E=$PWD/out/remoting-evidence` (ignored, survives ledger cleanup); `mkdir -p "$E"`. Record actual command, source ID, exit, duration, seed, toolchain, cwd and source changes per run. Use the 1M context for continuity: consult CodeGraph and only the relevant codemap/source once per phase. Re-read only changed inputs, a stale index entry, or a specific gap. Do not generate intermediate reports or use Sol for exploration. A necessary local correction gets a ledger ruling; design substitutions require human approval.

Preflight `python3 --version`, `clang-format --version`, `cmake --version`, `ninja --version`, `clang++ --version`, `clang-scan-deps --version`, `test -f "$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"`. Require Python ≥3.10, CMake ≥4.4, matching Clang scanner/libc++ module manifest, overlay triplet `x64-linux-libcxx`, X11/Vulkan for live checks. `cmake --preset clang-dev -DPPR_TEST_LOOPS=1` then `ctest --test-dir out/build/clang-dev -N`; verify cache paths. Use repository root for build commands; run executable tests from the actual executable directory.

**Command notation used literally in the tasks.** Define these shell functions (session only). Give every invocation its own log: `cmd >"$E/TNN-red.log" 2>&1` etc., capture `$?` immediately. Bound standalone fake-peer tests and individual game launches on either host by a 300 s runner timeout (kill owned process tree on expiry); retain suite-specific CTest timeouts. Preflight logging with `true` and `false`; never pipe an execution into `tail`. Check logs for named leaf actually running; exit 0 with no leaf is not a pass.

```bash
B=out/build/clang-dev
gameleaf() { cmake --build "$B" --target game.tests && (cd "$B/game" && timeout -k 5s 300s ./game.tests --loop 1 --run-test "$1"); }
appleaf() { cmake --build "$B" --target engine.tests.app && (cd "$B/lib/engine/tests/app" && timeout -k 5s 300s ./engine.tests.app --loop 1 --run-test "$1"); }
live() { cmake --build "$B" --target app.game game.tests && ctest --test-dir "$B" --no-tests=error --output-on-failure -R '^app[.]game[.]remoting_live$'; }
style() {
  local n=$1; shift; local -a cpp=(); local p a=skipped b=skipped c=skipped
  for p in "$@"; do case "$p" in *.cpp|*.cppm|*.h|*.hpp) cpp+=("$p");; esac; done
  if ((${#cpp[@]}==0)); then echo 'style: not applicable'; return 0; fi
  { python3 scripts/format_cpp.py --mode fix; a=$?
    if [[ $a == 0 ]]; then python3 scripts/format_cpp.py; b=$?; fi
    if [[ $b == 0 ]]; then python3 scripts/check_semantic_style.py --files "${cpp[@]}"; c=$?; fi
    echo "fix=$a check=$b semantic=$c"; } >"$E/$n-style.log" 2>&1
  [[ $a == 0 && $b == 0 && $c == 0 ]]
}
```

Use `style` **once per coherent edit set before the expensive GREEN**; inspect formatted logical paragraphs/section headers/member layout. If inputs changed, rerun affected gate. One C++ task sequence: add real failing `PPR_UNIT_TEST (leaf)` in the named group, register it in that group's recurse list; run RED (nonzero named assertion, or missing *new* symbol only); minimal implementation; style; run GREEN (exit 0 and named leaf); commit only allowed files and ledger result. Run prerequisite target configure after CMake edits; a broken toolchain or missing test registration is not TDD red. No automatic retries. **After two unsuccessful implementation attempts at any task, stop with `BLOCKED_PLAN`; an unexplained compiler ICE, security/lifetime design conflict or destructive fix stops immediately.** Preserve failures; do not broaden scope. Baseline/checkpoints collect evidence, not fictitious production REDs.

## Oracle checkpoints (mandatory checkpoint tasks)

Each G below is one checkpoint task. Record `GBASE` at previous approved checkpoint (`BASE0` for G0). Main lane runs:

```bash
git status --short >"$E/$G-status.txt"
git diff --stat "$GBASE"..HEAD >"$E/$G-stat.txt"
git diff "$GBASE"..HEAD >"$E/$G.patch"
git log --oneline "$GBASE"..HEAD >"$E/$G-commits.txt"
```

Send Sol the phase goal, range, stat, **relevant hunks themselves**, test names/assertions plus raw exit/status and bounded log excerpts (`$E/TNN-{red,green,style}.log`), paths of full patch/logs, commands run or skipped, rulings and open questions. Normal cap: 300 lines of selected hunks and 60 lines of logs; include the actual risky code, never just filenames. Split a large final bundle by owner inside **one** call. The main lane provides missing context in the one permitted recheck. For final gate also run executing-plans `review-package PLAN_FILE BASE0 HEAD`, summarize entire branch and attach Review Focus evidence. Sol cannot open files or fetch missing evidence.

```text
subagent({agent:"general", model:"openai/gpt-6.2-sol", prompt:
 "READ ONLY; do not edit, build, use tools, or run commands. Evaluate ONLY the supplied evidence.
 Gate <G>, scope <range>, focus <gate-specific question below>. Check AGENTS.md/module/error contracts;
 ownership/partial init/disconnect/teardown; dependency isolation/hidden coupling; player vs remote
 paths and actual completion; adequacy of negative tests; scope/cost creep. Distinguish observed
 results from claims. Return APPROVE, CHANGES_REQUIRED with ranked blocking/important/minor findings
 and file:line + smallest in-plan remedy, or BLOCKED with the design decision/missing proof needed.
 <spec extract, focus, evidence bundle, outstanding limitations>"})
```

| Gate | After | Additional question |
|---|---|---|
| G0 | T1, phase 0 | Same scene and dated desktop evidence, or proxy-only sample explicitly excluded from ROI? |
| G1 | T3, phase 1 | Did players actually acquire the shared setter/step operation? |
| G2 | T4, phase 2 + CMake/module wiring | Is the target core-only, the BMI vendor-free, the schema lossless? |
| G3 | T6, phase 3 + socket lifecycle | Are ports, stale keys, partial writes and stop-before-destroy covered? |
| G4i | T8, high-risk input | Did native ordering, capture arbitration and cleanup survive? |
| G4 | T9, phase 4 + capture admission | Can an older packet, another owner or a failed write falsely succeed? |
| G5 | T11, phase 5 | Is a newly discovered capability usable without a client edit; is the live evidence correlated? |
| G6 | T12, phase 6 + shader candidate lifetime | Is compiler state isolated, target code emitted, old picture unchanged? If no pilot, also final whole-branch review. |
| G7 | T13, conditional phase 7 | Prove complete generation swap, fence discipline, bounded retention and actual A/B pixels; final whole-branch review. |

One oracle call per gate, none per ordinary task. **8 calls without pilot, 9 with pilot**. One in-plan correction pass and at most one delta recheck per gate (hard maximum 16/18 calls respectively); no retry of BLOCKED with an open-ended brief. Escalate unresolved findings with step, commands/preset/toolchain, logs, what was tried, current diff/experiments, facts vs hypotheses, missing evidence and exact decision needed. No redesign to placate a reviewer. Critical/important findings block; log any deferred minor explicitly. If exact Sol/model/tool unavailable, stop at gate rather than silently self-approving.

## Tasks

### Task 1: Baseline the actual workflow (phase 0)

**Files:** create `F01` only; no source changes. **Interfaces:** three sample records: `startup_ms`, `edit_to_picture_ms`, `guesses` (nullable), readiness proxy, artifacts and host/scene/build identity. Before launch `mkdir "$E"/base-{1,2,3}`; require fresh directories so stale PNGs cannot pass.

- [ ] Before measuring, `test -s "${F01[0]}"`; expected false on a new branch. Configure `cmake --preset clang-rel` and `cmake --build out/build/clang-rel --target app.game`. Use that same preset, X11 display, window dimensions and backend for T11/T13 measurements. One host workload at a time.
- [ ] Discover Linux desktop input **and** observation: check the connected computer-use tool inventory for X11 screenshot/key/click, or verify `command -v xdotool && command -v import && timeout 5s xdotool getmouselocation && timeout 5s import -window root "$E/desktop-probe.png"`. Confirm the screenshot is viewable. Record the working path; if neither works, mark `input_unavailable` and still run the bounded baseline.
- [ ] For `i=1,2,3`, use a fresh `d="$E/base-$i"` and `g=out/build/clang-rel/game`. Stage with `cmake --build out/build/clang-rel --target app.game.assets`. Timestamp edit start and launch using `python3 -c 'import time; print(time.monotonic_ns())'`. Between them replace exactly one staged `return float4(displayAgxPunchy(combined, exposure), 1.0);` in `$g/shaders/post_process.slang` with `return float4(displayAgxPunchy(combined, exposure) * float3(1,0,1), 1.0);`. Launch `timeout -k 5s 210s "$g/app.game" --worldgen-profile=lighting_lab --worldgen-seed=42 --worldgen-report --auto-exit=180 --capture-frame="$d/final.png" >"$d/game.log" 2>&1 & run=$!`; observe concurrently, then `wait "$run"` and record exit. A watchdog kill is a failed sample.
- [ ] With input, save the first **observed** tinted world with playable panel and its monotonic timestamp; subtract launch/edit start for the two intervals. Focus the verified game window, press Space if running, click Step and count every coordinate guess (X11: `xdotool key space`, `xdotool mousemove X Y click 1`). Keep before/after screenshots. Without interaction, leave both observed intervals and guesses unavailable; sum logged `startup_to_loading_ack_ms` and `loading_ack_to_world_ack_ms` only as a **readiness proxy**. Inspect the decoded final PNG only for tint; missing logs/pixels are missing evidence. Never time the first picture from shutdown. Restage even on failure. Record raw samples/limitations in F01; missing interaction blocks the pilot ROI gate. `style T01 "${F01[@]}"` = N/A. `git add -- "${F01[@]}" && git commit -m "docs: record control-loop baseline"`; **G0**.

### Task 2: One sky-hour edit for both widgets (phase 1)

**Files:** `F02`; test `game/ui/Game.UI.Tests.cpp`. **Interfaces:** `WorldLightDisplaySettings::skyHourField()` returns the existing constexpr typed field; `std::error_code applySkyHour(WorldLightDisplaySettings&, i32)` in `game.config`. `LightingPostWidgetDraft` receives the sky candidate by reference plus `i32 m_sky_min,m_sky_max`.

- [ ] Add `sky_hour_uses_owner_domain`: `PPR_TEST_ASSERT(not applySkyHour(s,-1)); PPR_TEST_ASSERT(not applySkyHour(s,23));` reject 24 with previous value 23; both UI entry points can commit noon and preserve ambient color. Update widget fixtures to use bounds from the owner.
- [ ] RED `gameleaf game/ui/sky_hour_uses_owner_domain` → missing owner API. Implement the one assignment after typed constraint validation. `describe()` returns `skyHourField()`; debug slider and display draft call the owner, not a remote controller. Read `Game.UI.Tests.cpp:1548–1593` before changing fixtures; preserve reset/default 8.
- [ ] `style T02 "${F02[@]}"`; GREEN same command, then `gameleaf game/ui/`. `git add -- "${F02[@]}" && git commit -m "refactor: share the sky-hour edit and domain"`.

### Task 3: Single-step owner receipt (phase 1)

**Files:** `F03`; test `game/Game.SessionService.Tests.cpp`. **Interfaces:** `pP::ActionSpec<Q,R>{string_view m_name,m_description,m_completion}`; `game::StepColony{}`, `game::ColonyStepResult{u64 m_world,m_tick}`, `Expected<ColonyStepResult> admitColonyStep(colony::ColonyDriver&, u64 expected_world)`; `kStepColony` names `colony.step`, completion `tick-committed`. Result at admission denotes the **target**, not proof of completion.

- [ ] `one_step_target_is_not_a_commit`: stale world → `operation_canceled`, running → `invalid_argument`, paused → `target.m_tick == before+1`; delayed edit receipt cannot settle before observed tick reaches target. Use authored fixture already in suite. No second admitted step to satisfy one receipt.
- [ ] RED `gameleaf game/session_service/one_step_target_is_not_a_commit` → missing operation. Add neutral template in `engine.core:action` and re-export; described empty request + result. Bind UI shortcut text to spec, preserve session generation/modal gate, route UI step to `admitColonyStep`/existing `stepOne()`. Keep UI notice for invalid state, sticky operational errors for real driver failures.
- [ ] `style T03 "${F03[@]}"`; GREEN same command, then `gameleaf game/session_service/`. `git add -- "${F03[@]}" && git commit -m "refactor: expose the committed colony step contract"`; **G1**.

### Task 4: Derive the catalogue without a socket (phase 2)

**Files:** `F04`; test `App.Remoting.Tests.cpp`, group `app/remoting`. **Interfaces:** in `pP::remoting`, `Value` owns null/bool/i64/u64/double/string/`Array<Value>`/ordered unique string–value members; `Key{u64 m_connection,m_sequence}`, `Phase{transport,input,session,presentation}` spelled `ERemotePhase`. `Catalogue::seal() -> std::error_code`, `Catalogue::describeOpenRpc() const -> Value`. Define `Outcome{std::error_code m_error; Value m_result; ERemoteStatus m_status; bool m_execution_began;}` with statuses corresponding to the spec plus `applied`. Bound operation callable signature `Expected<std::optional<Outcome>>(Key,const Value&)`; empty = admitted/pending. Keep dispatch entry private.

- [ ] `exact_model_projection`: fixture contains a runtime enum, typed u64 max, startup, read-only and sensitive members. Assert sorted `methods`, exactly authorized setters, no sensitive name, `max == "18446744073709551615"` in exact bound metadata, enum choices not ordinals; adding fixture field changes read schema without registration. Duplicate and unsupported domains fail `seal()`. A fixture action completes using the bound owner.
- [ ] RED `appleaf app/remoting/exact_model_projection` → missing remoting module after registering test. Implement `publishModel<T>(Catalogue&,string_view,ERemotePhase,Reader,Writer)` and `publishAction<Q,R>(Catalogue&,ActionSpec<Q,R>,ERemotePhase,Handler)` returning `std::error_code` (Reader returns `Expected<T>`, `nullptr` writer means read-only; writer takes `Key,const T&` and returns the bound operation result; handler takes `Key,const Q&`, returns `Expected<std::optional<R>>`). Decode against typed fields on a candidate, reject unknowns, invoke only deciding owner. Use `describeRecursive`/`describeProperty`, exact typed bounds (`x-ppr-maximum` decimal string for encoded u64), schema shapes/`x-ppr-completion` from spec. Templates encode/decode described values in `:catalogue`; codec in T5 handles only `Value`. No parse or network dependency yet.
- [ ] `style T04 "${F04[@]}"`; GREEN `cmake --preset clang-dev && appleaf app/remoting/`; inspect clean vs incremental module fan-out per `build-performance.md`. `git add -- "${F04[@]}" && git commit -m "feat: derive remoting discovery from typed models"`; **G2**.

### Task 5: Bounded wire codec (phase 3)

**Files:** `F05`; test `App.Remoting.Tests.cpp`. **Interfaces:** `Expected<Request> decodeRequest(std::string_view)`, `Expected<std::string> encodeReply(std::string_view id,const Outcome&)`; `Request` owns ID, method, params and notification flag. Internal parse error reply encodes null ID; distinguish malformed JSON from invalid envelope.

- [ ] `local_rpc_profile`: duplicate key, malformed UTF-8, nested depth 33, array batch, `id:null`, no-id notification, invalid param kind, 65-byte ID; escape literal LF/quotes; verify exact signed/unsigned round trips and no DOM references after reusing parser. Assert protocol errors `-32700/-32600/-32601/-32602`, result XOR error.
- [ ] RED `appleaf app/remoting/local_rpc_profile` → missing codec. Private `simdjson::dom` + `builder::string_builder`; copy values, bound allocations before encoding, reject nonfinite, never interpolate strings. Link `simdjson::simdjson` privately, update existing survey (not a new manifest package).
- [ ] `style T05 "${F05[@]}"`; GREEN same command. `git add -- "${F05[@]}" && git commit -m "feat: implement the bounded local JSON-RPC profile"`.

### Task 6: Socket and one-operation service (phase 3)

**Files:** `F06`; test `App.Remoting.Tests.cpp`. **Interfaces:** `Startup{u16 m_port; std::string m_token;}`, `IRemotingService : IService`; `createService() -> std::unique_ptr<IRemotingService>`, `catalogue() -> Catalogue&`, `start(const Startup&) -> std::error_code`, `pump(TimePoint) -> std::error_code`, `dispatch(ERemotePhase) -> std::error_code`, `pending(ERemotePhase) const noexcept -> bool`, `active(Key) const noexcept -> bool`, `complete(Key,Outcome) -> void`, `stopAdmission() noexcept -> void`, `shutdown() -> std::error_code`. Phase dispatch handles handler errors as replies; infrastructure failure is distinct. `LoopbackSocket` privately owns Asio context, acceptor and peer.

- [ ] `connection_generation`: real loopback client fragments hello, attempts mutation before auth, pipelines requests, half-closes mid-line and reconnects reusing ID `"1"`. Assert old key cannot answer, one mutation, no notification effect; blocked writer/full buffer closes without waiting. Inject times 5/30/120 s; assert timeout after admission reports executionBegan; include port conflict, partial init, repeated shutdown. Use Python stdlib peer for OS behavior if run as part of live test; C++ fixture uses real peer via test-local native calls, **no test Asio dependency**.
- [ ] RED `appleaf app/remoting/connection_generation` → missing service. Add pinned manifest `asio` only (BSL-1.0), preserve `LICENSE_1_0.txt` as `third_party/Asio/LICENSE`, record byte count/hash and source pin. `find_package(asio CONFIG REQUIRED)`; `asio::asio` private. No secondary event loop. Implement spec bounds, full-length secret comparison and request key validation. Auth errors close silently. Stall prevention applies on receive **and** transmit. No automatic retry of effects.
- [ ] `style T06 "${F06[@]}"`; GREEN `cmake --preset clang-dev && appleaf app/remoting/`. `git add -- "${F06[@]}" && git commit -m "feat: serve one authenticated local controller"`; **G3**.

### Task 7: Activate and stop at the application boundary (phase 4)

**Files:** `F07`; tests `App.RunGate.Tests.cpp`, `Game.Config.Tests.cpp`. **Interfaces:** `Application::configureRemoting(u16,std::string) -> std::error_code` before init; private `pumpApplicationControls_() -> std::error_code`, `stopRemotingAdmission_() noexcept -> void`; `GameSettings::m_control_port` optional u32.

- [ ] `inert_without_authority` and `activation_epoch`: repeated default runs show zero remoting constructions/allocations/listens/jobs (factory-entry counter in test fixture plus successful enabled positive control), absent `tryGet`; derived init failure never listens. Enabled re-run gets fresh generation. Config rejects port 0/65536, token-only cannot activate, explicit port conflicts with automated modes; absence of token on explicit request is invalid invocation.
- [ ] RED `appleaf app/run_gate/inert_without_authority` and `gameleaf game/game_config/control_requires_explicit_port` (new invocation leaf; verify name selected). Implement CLI-only `--control-port` and secret lookup after invocation resolution; never log token. Store under exact interface; create a closed service in base initialize **only when enabled**, register after owners exist, start only in `run` after most-derived init. Stop before GPU prepare, exception guard, direct shutdown and init rollback. Wrap both existing pump sites; do not require subclass to call base. Bind `state.session`, `session.quit` (ack before ordinary graceful exit; bounded best-effort final flush, client handles EOF).
- [ ] `style T07 "${F07[@]}"`; GREEN both RED commands and `appleaf app/run_gate/activation_epoch`. `git add -- "${F07[@]}" && git commit -m "feat: bind remoting to explicit application startup"`.

### Task 8: Real input advancement (phase 4)

**Files:** `F08`; test `App.ImGuiRouting.Tests.cpp`. **Interfaces:** private editor-owned `InputEdges::advance(IInputService&,InputContext&)`, `releaseOwned(IInputService&,InputContext&)`, both `void`; `ApplicationEditor::advanceRemoteInput_() -> std::error_code`.

- [ ] `remote_edges_follow_native_replay`: use real window context/ImGui listener; native focus record before synthetic down, UI gets first refusal, background-origin drag crosses UI, focus loss/disconnect releases without consuming a later controller's press; held tap ignores skipped admission. Assert final edge acknowledged only after release; invalid UTF-8/non-ASCII text never posted.
- [ ] RED `appleaf app/imgui_routing/remote_edges_follow_native_replay` → missing edge path. Execute after `Application::update(dt)` before viewport/camera; publish typed operations `input.key {key,down}`, `input.button {button,down}`, `input.tap {key,hold_frames:1..120}`, `input.move {x,y}`, `input.scroll {x,y}`, `input.text {text}`, `input.release_all {}`. Use canonical enum names from existing device-key mappings, lower-case `space` for Space and `n` for N, left/middle/right buttons; reject unsupported names, duplicate synthetic downs and unowned ups. Printable ASCII 0x20–0x7e, max 256 chars, finite client coordinates/wheel; reply `{delivered:true}`. No key repeat emulation. New peer cannot inject until old edges released. No global device reset for release_all.
- [ ] `style T08 "${F08[@]}"`; GREEN same command then `appleaf app/imgui_routing/`. `git add -- "${F08[@]}" && git commit -m "feat: deliver controller input through the window context"`; **G4i**.

### Task 9: Share capture admission and asynchronous artifact writing (phase 4)

**Files:** `F09`; tests `Game.Display.Tests.cpp`, `App.RunGate.Tests.cpp`. **Interfaces:** extend `GameCaptureRequest` (replace private `PendingScreenshot`) with requester key, sequence, frame and packet stamp, filename policy and optional owned write future. `game::writeScreenshotResult(const RenderFrameResult&,const std::filesystem::path&,std::string_view,EScreenshotPathPolicy) -> Expected<std::filesystem::path>`; default existing callers to `ui_unique`. Second policy `control_exact`. Editor owns one `requestFrameCapture`/`rearmSettledFrameCapture` slot; protected virtual `onCapturedFrame_(const RenderFrameResult&)` selects host artifact policy, **not** a second slot.

- [ ] `capture_matches_new_present` plus `exclusive_control_filename`: older ack, dropped replacement, two simultaneous origins, mismatch sequence, zero and two after-frames, minimized deadline, directory escape/reparse/symlink, filename collision, partial failure, rearm failure after write. Assert `m_presented && !m_dropped`, returned path/stamp and no leaked owner; existing UI sidecar remains.
- [ ] RED `appleaf app/run_gate/capture_matches_new_present` and `gameleaf game/display/exclusive_control_filename`. Implement `capture {name,after_frames=0}` at editor composition, reserve game's common arbiter even before arming, bind after UI on each eligible packet, retry only matching never-attempt. Loading/workshop have nullable world/tick. For non-game editors write exact PNG from editor's default hook. Game uses existing UI writer policy; move PNG and paired sidecar work off main via one nonblocking background admission, own pixels/path/reproduction until settled, retain first error; no waiting in pump. Secure root/leaf creation must not rely solely on prechecking a symlink and reopening an arbitrary path. Return absolute path, dimensions, frame/world/surface/tick/sequence only after write+rearm. Preserve special exit/exercise reservation when control disabled.
- [ ] `style T09 "${F09[@]}"`; GREEN both commands and existing screenshot UI tests `gameleaf game/ui/`. `git add -- "${F09[@]}" && git commit -m "feat: correlate controller captures with presented artifacts"`; **G4**.

### Task 10: Publish game facts and typed operations (phase 5)

**Files:** `F10`; test `Game.SessionService.Tests.cpp`. **Interfaces:** `TurboLarbin::bindColonyModels_() -> std::error_code`, `applySessionControl_(const SessionControlAction&) -> std::error_code`. `SessionControlAction` owns expected world, request key values and typed payload; `SessionDelivery` carries it, no callbacks or driver pointers. `admitColonyStep` from T3 is the only semantic step implementation.

- [ ] `model_action_uses_presented_world`: request on world A, transition to B → stale, no step; denied modal, queued busy driver, one paused commit, focus/pick over chrome → absence, invalid tool → no mutation. Compare the normal UI intent delivery and semantic action at the session owner; T11 separately proves the button produces that intent.
- [ ] RED `gameleaf game/session_service/model_action_uses_presented_world`. Publish spec state models; readiness values `loading/playable/workshop/closing`; annotate sampled vs presented frame; store only small owned stamps. `camera.focus {x,y}` in world metres → active pan controller; `world.pick {x,y}` in client pixels → `{cell:null|{x,y}}`; `colony.select_tool {tool}` uses existing `EColonyTool` names; `colony.step {}` returns `{world,tick}`; `game.world_light.sky_hour.set {value}` uses T2. Document unavailability on wrong controller. Post semantic operations once at exclusive service admission; keep ack-first order and generation/modal gating, no spin while owned matter work is pending. Do not force camera prewarming or wait for a frame.
- [ ] `style T10 "${F10[@]}"`; GREEN same command then `gameleaf game/session_service/`. `git add -- "${F10[@]}" && git commit -m "feat: publish colony observations and production actions"`.

### Task 11: Generic client and live acceptance (phase 5)

**Files:** `F11`; tests Python files therein. **Interfaces:** `ControlClient.call(method:str,params:dict)->dict`, `main(argv:list[str])->int`. CLI `launch EXE --port PORT`, `call PORT METHOD JSON`, `help PORT [METHOD]`, `describe PORT --json`, `replay PORT FILE`, `probe PNG X Y`; `call` etc. attach using `PPR_CONTROL_TOKEN`. Launcher generates token with `secrets.token_hex(32)`, writes owner-private run rendezvous for authorized attach (no token in logs/argv), starts detached game with redirected logs. CLI supports `PPR_CONTROL_RUN` path to launcher-created private credentials; on Windows use a current-user-private profile directory, never a shared temp file. `probe` alone imports Pillow.

- [ ] `test_live_catalogue_drives_help`, `test_reconnect_never_replays`, `test_partial_reply_and_nonzero_error`, `test_schema_matches_discovery`: stdlib fake peer with one unknown-to-client fixture action; validate dynamic help/replay, correlation, exit 0 success/1 rejected or transport error/2 usage. Check discovered fixture params/results against an independently authored expected OpenRPC object using Python `unittest.assertEqual`, including `openrpc`, `info`, method names, by-name params, required flags, exact bounds and result schema. This verifies PPR's documented subset; do not install a JSON Schema dependency or claim general OpenRPC validation. No token/credential data in reports.
- [ ] RED `gameleaf game/ui/step_button_emits_one_step` (missing witness), then add the real-widget parity oracle **only in `game/ui/Game.UI.Tests.cpp`**. Draw the paused topbar; use the existing `itemCenter`/`click` pattern with `topbar->GetID("###Step")` (the production label's stable ID). Require a nonempty rect, exactly one `EColonyIntent::step` on click and no repeat next frame; log `STEP_CLICK_VERIFIED` after assertions. T3/T10 prove the owner effect. No runtime binding. Add `test_live_requires_click_witness`: absent binary, nonzero exit or exit 0 without marker must fail acceptance.
- [ ] RED `python3 -m unittest discover -s scripts/tests -p test_game_control.py -v` → missing client/witness check. Implement client and bootstrap docs. Register `app.game.remoting_live` running `game_control_live.py --game "$<TARGET_FILE:app.game>" --game-tests "$<TARGET_FILE:game.tests>" --output "${CMAKE_CURRENT_BINARY_DIR}/remoting-live"`; labels `game;interactive;gpu_device`, lock `gpu`, timeout 300. Python first runs the named C++ leaf (`--loop 1 --run-test game/ui/step_button_emits_one_step`, binary directory, 30 s), requiring exit 0 **and** marker. Then launch the game, reject pre-auth, authenticate and verify discovery has no UI-test/selector method. Use `input.tap` Space to reach paused state (toggle twice if already paused); verify `colony.step` commits exactly one tick in that world, set noon, pick, verify capture PNG/stamps, reconnect and quit. Bound polling and child waits by one 240 s monotonic deadline; terminate then kill/reap the owned process on failure. Missing evidence fails, never skips.
- [ ] `style T11 "${F11[@]}"`; GREEN same unittest command and `cmake --preset clang-dev && live`. Repeat T1's release edit/launch/desktop observation three times, same host, clocks and tint; on controlled launches use RPC capture and the live harness watchdog, **not** `--capture-frame`. Measure three warm semantic-step-to-correlated-PNG intervals. Record raw samples/medians in F01; readiness or PNG write time cannot replace missing desktop timing. `git add -- "${F11[@]}" && git commit -m "feat: add discoverable local control client and live proof"`; **G5**.

### Task 12: Compile diagnostics with no live installation (phase 6)

**Files:** `F12`; test `App.Shader.Tests.cpp`, live script. **Interfaces:** `shader::ShaderCompileRequest{std::filesystem::path m_staged_root; SlangCompileTarget m_target;}`; `shader::compileForDiagnostics(const ShaderCompileRequest&) -> Expected<ShaderCompileReport>`. Report owns target, source/include identities, diagnostics, truncation flag and per-entry emission success. `shader.compile {}` limited to staged treatment, two entries `vertexPostProcess/fragmentPostProcess`; controller result `installed:false`, `compiled:bool`. Expose active target value from `IShaderService`, not its live session.

- [ ] `compile_same_name_new_include`: hash emitted stage blobs in the fixture; change a used expression in staged `display_agx.slang` and require different fragment code for the same root/name. Reject invalid entry/import with multiline diagnostics, not application failure. For live proof compare decoded pixels in a fixed world-only patch before/after compile (paused scene, fixed sky/camera, settled exposure); no installed-generation counter exists until T13. Cover worker busy, disconnect and shutdown while outstanding; do not race staging.
- [ ] RED `appleaf app/shader/compile_same_name_new_include` → missing diagnostic API. Factor production target/profile/row-major session config, create independent global+session per job. Capture the root and `display_agx.slang` once under the approved staged root; compile those exact bytes. Report per-file `hash::memory` fingerprints (`Core.Hashing.cppm`) as decimal strings labelled `rapidhash`, for change detection only. Link and emit both entries through Slang, no RHI mutation. One owned future, nonblocking try-admission + poll, no abandoned future destruction on main while running, join at shutdown. Register in editor only on supported target.
- [ ] `style T12 "${F12[@]}"`; GREEN same leaf plus `live`; run final gates below if no pilot. `git add -- "${F12[@]}" && git commit -m "feat: compile staged post treatment without live installation"`; **G6**. Apply spec ROI gate to T1/T11 medians: require three valid paired samples, restart ≥10 s and ≥50% of edit-to-picture, and three verified warm captures with zero guesses. Missing samples, failed gate, unavailable GPU/required baseline or unresolved lifetime issue → **do not implement T13**. Report decision, diagnostics and measured limits; no substitute broader reload.

### Task 13: Install one measured treatment generation (conditional phase 7)

**Files:** `F13`; tests `App.PostProcess.Tests.cpp`, live script. **Interfaces:** private `PostProcessPass::PostTreatmentGeneration`; `PostProcessPass::reloadPostTreatment(const std::filesystem::path& staged_root) -> Expected<u64>` on GPU owner only; output generation in `RenderFrameResult::m_post_treatment_generation` from actual scene rendering. Editor action `shader.reload_post_treatment {}` returns installed generation; `state.presentation` proves visible generation.

- [ ] `post_treatment_generation_is_atomic`: visible A→B→A changing SAME file and import; reject syntax, wrong ABI/resource kind/offset, wrong entry, root creation failure; old image unchanged; queued frame tagged old, late presentation cannot pass; resize/live slots, teardown in flight. Over 20 installs count acquisition/release of pass-owned program/pipeline/root handles in the test fixture at retirement; do not infer device-wide counts from frame stamps. Unknown fence outcome never frees resources on inference.
- [ ] RED `appleaf app/post_process/post_treatment_generation_is_atomic` → missing install. Build candidate with production target, verify `g_post` layout and all five draw bindings against `App.Renderer.PostProcessPass.cpp:1188–1199`; replace only treatment roots/program/pipeline. Gate affected admissions, drain old packets and GPU fence before swap; candidate destroyed without live mutation on failure. Use nonblocking `tryBeginOperation`/`takeOperation`, never teardown as live sync. Inline headless test uses ordinary inline owner. Retain proven generation only; no unbounded cache. Restore admission on every recoverable exit.
- [ ] `style T13 "${F13[@]}"`; GREEN same leaf + `live`; repeat staged A/B workload three times without restart, record measurements, run final matrix. `git add -- "${F13[@]}" && git commit -m "feat: reload post treatment at a proven retirement boundary"`; **G7**.

## Delivery gates and handoff

At completed phases run the affected suites one loop per `validation`, reusing valid evidence. Run `ctest --test-dir "$B" -N -L interactive` and `-N -L gpu_device`; confirm named live entry before claiming coverage. For cross-cutting application/surface lifetime changes (T9, and T13 if executed) build the full registered closure `cmake --build "$B"`; run `ctest --test-dir "$B" -j4 --output-on-failure -LE gpu_validation` then `ctest --test-dir "$B" -j1 --output-on-failure -L gpu_validation` exclusively. Include asset and shipped worldgen validators. For high-risk merge stress configure `cmake --preset clang-dev -DPPR_TEST_LOOPS=3`, rebuild/run affected lifetime/teardown entries, restore `-DPPR_TEST_LOOPS=1`. Release compatibility: `cmake --preset clang-rel && cmake --build out/build/clang-rel --target app.game`. Record actual first errors, proof of no vendor header in exported interface, CLion touched-file inspection when available, and author/independent grouping and lifetime review.

Windows-required gates on a Windows machine, separate clean worktree/build trees, **one persistent VS 18 Insiders vcvars64.cmd environment** (call installed `VC\Auxiliary\Build\vcvars64.bat`), verify `where cl`, `echo %VSINSTALLDIR%`, `py -3 --version`, `clang-format --version`, `VCPKG_ROOT`. Follow build-system Windows recovery preflight on first configure. Run `cmake --preset msvc-dev -DPPR_TEST_LOOPS=1`, `cmake --build out/build/msvc-dev`, `ctest --test-dir out/build/msvc-dev -N`, `ctest --test-dir out/build/msvc-dev -j4 --output-on-failure -LE gpu_validation`, `ctest --test-dir out/build/msvc-dev -j1 --output-on-failure -L gpu_validation`. Require the actual D3D12 pilot evidence if enabled. `cmake --preset msvc-live` then `cmake --build out/build/msvc-live --target app.game engine.tests.app game.tests`; `cmake --preset msvc-rel` then `cmake --build out/build/msvc-rel --target app.game` (tests disabled there). Check disabled release launch, port collision, Windows reparse rejection and focus-loss release on that host. Unavailable host = **UNRUN**, no cross-platform success claim. Before merge complete the repo matrix/three-loop affected stress or record unmet gate.

**Self-review / execution handoff:** scope-to-task mapping: owner parity T2–3/T8/T10; model/schema T4/T11; protocol/isolation T5–7; capture T9; end-to-end ROI T1/T11; compiler isolation T12; conditional visible install T13. The five Review Focus cases have named RED→GREEN witnesses. Gate verdicts are distinct from execution evidence. Review the two documents first; on approval execute natively, not in this documentation turn.
