# PPR engineering contract

These are repository-wide requirements. [Engineering details](docs/cpp-engineering.md)
extend this contract; read the relevant sections before changing an area.
Specialist skills own procedure. Neither documents nor skills grant permissions.

## Working in this repository

- Check the checkout, revision and existing changes before edits, builds or benchmarks.
  Work in one checkout; preserve unrelated changes. Do not commit or push unless asked.
- Use [the atlas](codemap.md) and the affected subsystem's map selectively.
  [Documentation guide](docs/README.md) distinguishes current guidance from history.
  CMake files decide dependency and source membership when a map disagrees.
- **Use the `cpp` tool (clice) first** for C++ and modules throughout discovery,
  edits and review, overriding generic CodeGraph-first guidance. `find` a name,
  `read` one body, use `callers`/`callees` for call paths and `refs` for field
  uses and tests. Prefer these over repeated `rg`/`sed` scans. Reuse source;
  continue with the returned offset. Use `fresh:true` after edits or stale results.
- If `cpp` is absent, use `clice query` from the checkout root (`--fresh` after
  edits). Check the active preset and
  coverage before inferring absence. If unavailable, incomplete or unindexed,
  use bounded search/read or `codegraph explore "symbols"` as a fallback.
  Use those directly for Slang, macros and literal imports. See
  [clice setup and recovery](.opencode/CONFIGURATION.md#clice).
- Establish observable behavior, ownership, failure paths, reuse and the smallest
  meaningful check before implementation. Routine work needs no separate plan.
- For campaigns, agree on outcomes, exclusions and a stopping point. Keep the
  current scope and verdict at the top of the decision record. Finish required
  correctness and ownership work; defer unrelated improvements rather than
  expanding the campaign. Carry unresolved gates into the closing handoff.
- Before proposing a fix, reproduce the failure or characterize it from evidence.
  Trace the first divergence from expected behavior and test one hypothesis at a
  time with a check that distinguishes competing explanations. If the root cause
  is unknown, report the missing evidence rather than guessing. After the fix,
  verify the original failure is resolved and run the affected regression checks.
- Prefer one task owner. Keep raw logs local; summarize failures, counters,
  percentiles, representative exceptions and artifact paths. Preserve exit codes.
  Pilot expensive sweeps. If the required regime is unreachable, report actual
  conditions and continue independent checks. After two failed attempts with
  the same cause and no new evidence, stop the loop and name the decision needed.
- [OpenCode setup](.opencode/CONFIGURATION.md) covers models, host tools and handoffs.

## Agent host and platform support

Windows and Linux are development hosts. Resolve paths from the current host.
Discover live tools and the IDE host's project path; never assume a shared filesystem.
PIX, WinDbg, vcvars, WER and Windows game control require a Windows host. Report
unavailable gates; a result on one platform does not establish support on another.

## Architecture and module boundaries

- Before materially changing C++, inspect the enclosing owner with `cpp outline`
  (declaration and implementation); refresh affected outlines before acceptance.
  Apply the [ownership review](docs/cpp-engineering.md#structural-ownership-review)
  even on performance work. Flag existing hotspots; don't deepen them or count
  field relocation as decomposition. Keep decisions with the state they govern.
- For structural changes or flagged hotspots use [metrics](.opencode/CONFIGURATION.md#cpp-metrics)
  on the relevant owner or function and compare the change. Verify signals
  with `cpp`; report gaps. Reserve repository-wide scans for broad audits.
- For structural work preserve named owners, decisions, acceptance checks and
  open gaps in the plan or handoff. Recover them after compaction and give them
  to the reviewer. Report architectural completion separately from correctness;
  passing tests or a narrow fix review cannot close an unmet design objective.

PPR is an unreleased real-time C++23 game engine using C++20 modules. Change
development formats with their consumers; prefer one-off conversion to legacy readers.
Choose the smallest complete change. Reuse existing facilities unless a concrete
contract, dependency or measured cost rules them out. Remove superseded experiments.

- `game/main.cpp` calls `runGame` in `game/Game.Application.cpp`.
  `engine.core` owns foundational facilities and HAL; `engine.math` wraps Mango.
  `engine.shader` compiles Slang; `engine.rhi` wraps Slang-RHI.
- Dependencies point down and stay acyclic. `engine.sim` is renderer-independent;
  `engine.app` links neither sim nor physics. Physics publicly exposes core/math
  and privately links Box2D. Game and `engine.tests.sim` consume physics privately.
- Register new sources in CMake with the change. Export declarations and only
  inline/template definitions in `.cppm`; put other definitions in matching `.cpp`.
  Use `module-architect` for boundaries and `build-system` for targets and presets.
- Respect immutable `ApplicationDomain` capabilities. Use `hal-developer` for HAL
  changes and `build-introspection` for existing configured target graphs.

## Runtime cost

Budget CPU/GPU work, allocation, synchronization and growth. Measure improvements;
provide evidence for material hot-path changes. Keep meaningful aggregate
`hal::ProfileScope` coverage, mark actual blocking, and never span asynchronous
handoffs with thread-local scopes. See [profiling](docs/profiling.md) and
[scope rules](docs/cpp-engineering.md#runtime-cost).

## Ownership, lifetime, and teardown

Use RAII and explicit dependency injection, including clocks. Values and `unique_ptr`
own; references, views, callbacks and `safe_ptr` do not. Disable submissions and
callbacks, cancel/wake/drain/join work, then release paired resources in dependency
order, including partial setup. Attempt all independent cleanup, retaining the first
error. Apply [lifetime rules](docs/cpp-engineering.md#ownership-lifetime-and-teardown),
`memory-allocator` for allocation and `concurrency-patterns` for concurrent work.

## Errors and operational boundaries

Use `include/pP/Macros.h` and the custom logger. Warnings indicate defects; fix
their cause and test reachable triggers. Return `std::error_code` for actions and
`std::expected<T, std::error_code>` or the established equivalent for values.
Distinguish absence, failure and cancellation. Use the applicable `PPR_RETURN_*ON_FAIL`
or `PPR_RETURN_ON_FAIL` for ordinary propagation and `PPR_RETAIN_ERROR_ON_FAIL`
for independent cleanup. Document recovery. Never silently swallow exceptions;
allocation failure reaches the fatal boundary. Apply the [full error contract](docs/cpp-engineering.md#errors-and-operational-boundaries)
and [logging guidance](docs/logging-and-errors.md).

## Rendering and camera contract

Before proposing colony rendering, simulation or shared data changes, read
[game constraints](docs/game-design-constraints.md) and the
[rendering contract](docs/cpp-engineering.md#rendering-and-camera-contract).
Use `slang-shader-developer` for shader source, reflection, layouts and bindings.
The client owns scene, player, camera, viewport and UI. Renderer encodes submitted
work; passes own content resources and consume `CameraSnapshot`. Viewport and
scissor travel per draw. No camera-driven world-cache preparation. Every sample
needs a guaranteed writer; `discard` writes nothing. Row vectors, row-major,
left-handed, +Z forward, +Y up, depth `[0,1]`, `view * projection`; no backend flip.

## C++ and API rules

Before C++ edits check Python 3.10+ and `clang-format --version`, then apply
[C++ and API rules](docs/cpp-engineering.md#c-and-api-rules) and
[source format](docs/cpp-engineering.md#source-format). Prefer value semantics,
truthful `noexcept`, const inputs and narrow interfaces. Keep framework hooks thin.
Explicitly initialize every Mango vector component and compare component-wise.

### Data-member layout

Review [layout](docs/cpp-engineering.md#data-member-layout) for each changed type.
Minimize avoidable padding while preserving alignment, lifetime order and external
contracts. Verify size, alignment and relevant offsets for layout-sensitive types.

### Semantic control flow

Separate logical steps and declaration groups with one blank line, recursively.
Keep coupled calls and error propagation together. Authors own these boundaries
before and after formatting. See [examples](docs/cpp-logical-grouping.md).

### Section headers

Use the [three-line section header](docs/cpp-engineering.md#section-headers)
at each major C++ responsibility, including the first. Use `and`, `or`, `not`;
wrap after binary operators only when necessary. Keep `not` with its operand.

## Tests and delivery readiness

- Use `unit-test-updater` for test changes. Test observable contracts, errors
  and lifetime effects with `PPR_TEST_ASSERT`, never release assumptions.
  Assert `not ec` or compare a specific error. Keep core/sim GLFW-free.
- Run `validation` for proportionate checks and `code-reviewer` for the verdict.
  For each coherent C++ batch run `python scripts/format_cpp.py --mode fix`,
  `python scripts/format_cpp.py`, then `python scripts/check_semantic_style.py --files <touched files>`
  in one logged invocation stopping on failure. Report each exit or skipped phase.
  No IDE reformatting. Check logical grouping and headers separately.
- Deliver complete supported behavior. Report actual checks, limitations and unmet
  gates; do not infer success from missing evidence or repeat passing checks without cause.

### Delegated implementation and plan changes

Delegate only within approved scope. For a compiler ICE or unexpected feasibility
blocker, stop affected production edits. Return `BLOCKED_PLAN` with evidence,
current diff, uncertainties and decision needed. No speculative redesign, weakened
checks or silent fallback. Follow the [handoff contract](docs/cpp-engineering.md#delegated-implementation-and-plan-changes).
