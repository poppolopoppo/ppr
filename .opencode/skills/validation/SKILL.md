---
name: validation
description: >
  Executes proportionate post-change configure, build, test, and inspection
  checks for the PPR engine, then incorporates the code-reviewer verdict.
---

# Validation

## Contract

The task owner runs validation unless a separate execution owner is assigned.
Apart from the required
`scripts/format_cpp.py --mode fix` pass, it does not edit the working tree. It
selects and runs the requested checks, records exact results, and treats the
`code-reviewer` verdict as a release gate rather than duplicating review
dimensions. In-plan defects return to the author; unexplained compiler
ICEs and feasibility blockers require a design decision under
AGENTS.md's delegated-implementation contract. Only affected checks are repeated,
and the C++ format phases plus the touched-file semantic check run as one batch
rather than after individual edits.

## Execution flow

1. Before implementation, establish the acceptance and verification scope in the
   existing task context, following AGENTS.md and the test skill's fixture
   preflight. Identify whether this is a local batch, completed behavior/phase,
   or merge/release gate. Honor explicit user scope. Otherwise a local batch
   defaults to the affected Dev target closure and justified focused tests;
   do not expand it to all presets or the full CTest matrix automatically.
   For material C++ work capture the starting owner outline and apply the
   [structural ownership review](../../../docs/cpp-engineering.md#structural-ownership-review).
   For flagged owners or structural changes retain scoped `metrics` results
   before edits and compare against the task base at acceptance. Reuse that
   evidence in review, including unavailable or partial coverage.
   Preserve the original boundaries and open acceptance checks through
   compaction, handoffs and changes of focus.
2. The author self-reviews behavior, error/lifetime contracts,
   [data-member layout](../../../AGENTS.md#data-member-layout), and the
   [logical paragraphs and section headers](../../../AGENTS.md#semantic-control-flow)
   while implementing, including nested bodies and declaration groups. This is
   part of authoring, not a cleanup task deferred to the formatter or reviewer.
   Consult a specialist before coding only when
   unresolved architectural or domain uncertainty could cause substantial
   rework; routine work needs no separate design approval or planning artifact.
3. Once a coherent batch is ready, run the C++ format gate and the touched-file
   semantic-style gate as one shell invocation (Fix, Check, then the semantic
   check) before expensive execution. Confirm the author inspected the formatted
   bodies, declaration groups, and section headers against that contract. Route
   missing boundaries/headers to the author, then rerun the batch gate once.
   Mechanical formatting is script-owned; semantic blank lines and headers are
   author-owned. Do not format or recheck after every small edit.
4. For completed behavior, use one independent review under `code-reviewer`.
   Include the original ownership criteria, before/after evidence and open
   gaps in the review scope, even when the latest fixes concern performance.
   If delegation is unavailable or not authorized, record the self-review
   separately and identify independent review as pending. Do not automatically
   spend premium quota. Stable-code review may precede or overlap long execution so
   findings arrive early; it need not wait for the last build, test, or CLion
   result. Keep source-review and execution statuses distinct until final
   reconciliation. Re-review fixes as a delta, widening scope only when their
   effects require it. Local edit batches use author self-review, not an
   automatic additional independent review for every iteration.
5. Configure, build, and test the selected scope through `build-system` in the
   persistent shell, with builds and executable checks serialized.
   Set the child working directory explicitly: repository root for relative
   CMake paths, or the generated build root for compiler commands whose module
   maps contain relative paths. A persistent shell's displayed prompt is not
   evidence of a helper child's directory. Capture the immediate child exit
   status before logging or another command overwrites it; retain the raw
   status alongside any normalized result. Verify a new execution wrapper with
   harmless zero and nonzero exits before trusting it. Produce structured result
   JSON with a serializer rather than interpolating command text into JSON.
   The game harness caps `--run-test` at 1024 characters; preflight filter length
   and split longer filters across serialized runs while preserving the approved
   aggregate leaf scope and checking that the expected leaves actually ran.
   Run triggered
   boundary/performance checks once; do not substitute a tiny fixture for a claim
   that requires production parity or stress. Collect the evidence required by
   the data-member layout contract through these checks. Discover current IDE capabilities
    when needed and perform the staged touched-file CLion inspection when
   available. Report unavailable or timed-out inspection honestly.
6. Reuse passed evidence when the checked source/dependency closure, configuration,
   tools, and workload remain applicable. After a fix, rerun failed and affected
   checks only; a broader suite is repeated only if its evidence was invalidated
   or a delivery/risk trigger requires new coverage. Reconcile final review and
   execution results; unresolved findings or required unrun gates leave delivery
   incomplete. For structural work report correctness and architecture
   separately. Require a disposition for every accepted boundary; a missing
   assessment is pending, and a passing delta cannot clear the wider scope.
   Summarize passed, failed, and skipped checks with reasons.

## Scope rules

- **Local edit batch:** affected Dev build and one loop of justified focused
  leaves/groups, plus applicable format/style checks and author self-review.
  Record why those checks prove the changed claim. Use a whole affected suite
  when focused selection cannot establish it. Additional presets require an
  explicit request or concrete compatibility, optimization, or toolchain risk.
- **Completed behavior/local phase:** one loop of all affected suites and one
  independent review, reusing applicable earlier results. Cross-cutting shared
  app/render-lane transaction changes require the full registered CTest matrix,
  including asset and both shipped-profile validators; a bounded app/UI edit
  alone does not trigger it. Define completion at a coherent behavior boundary,
  not at every tool call, file edit, or conversational turn.
- **Pre-merge CI:** the hosted workflow is deliberately cost-bound — it compiles
  the full tree and runs only the core suite (~6 s). The simulation suite alone
  exceeds its 300 s ceiling on a 4-vCPU hosted runner, so everything else
  (simulation, app, asset, game, GPU validation, the platform/build matrix)
  runs locally on the host before merge; a green hosted run is compile coverage
  plus a smoke signal, not the full matrix.
- **Nightly stress:** run the full ASan matrix with three same-process
  shuffled loops (`-DPPR_TEST_LOOPS=3`).
- **High-risk merge:** run three-loop affected suites for concurrency,
  lifetime, teardown, or render-transaction changes.
- Asset is not nightly-only: it is required when rendering, surfaces,
  resource lifetime, asset handling, or shared dependencies change. Unrelated
  config-only iterations need not rerun it.
- Keep failure seeds in the validation record; do not use automatic retries
  to mask flakes. An unexplained assertion failure followed by an isolated
  pass leaves integrated qualification **partial**. Preserve both outcomes,
  the failing selection and run order, the first divergent operation and
  missing diagnostics. Do not report a union of passes as a clean sweep.
  Follow `build-system` for loop-cache restoration and
  exclusive matrix scheduling.
- Documentation-only changes need no build or executable tests unless they
  alter executable instructions; run proportionate reference/link checks and
  request `code-reviewer`'s docs-only gate.
- Config-only changes run syntax/reference checks plus the smallest affected
  configure/build/test command; expand only if they alter wider behavior.
- Script/tooling changes use syntax checks and focused behavior/exit-code cases;
  they do not trigger C++ builds or CTest unless engine behavior is affected.
- Runtime marker changes require a bounded representative timing trace under
  `pix-profiling` to verify names/nesting, expected execution threads, and work
  versus waits. When granularity materially increases marker frequency, compare
  matching baseline/candidate workloads and settings, retaining event rate,
  trace bytes per second, runtime samples/spread, and capture overhead as described
  in [profiling guidance](../../../docs/profiling.md). Do not invent a global
  threshold or expand marker-only edits into render-transaction stress gates.
  Reuse relevant correctness checks; marker no-fault tests do not validate trace
  coverage or cost. Record unavailable sampling controls, elevation, timing
  inspection, or baseline evidence explicitly; those checks remain unverified.

## Evidence and efficiency

Use the existing validation record, not a new tracking service. Retain exact
commands, scope/preset, exit status, wall time, log path, and source/configuration
identity sufficient to judge evidence reuse. Bind executable and matching debug
symbols (PDB on Windows) to the compiled-source snapshot, including changed-file
hashes when needed; later working-tree edits are separate from that build identity.
For acceptance replays hash the actual staged binary before launching it;
`PPR_GAME_SOURCE_IDENTITY` records configure-time HEAD only. Record content
identity, settings and device where they affect the result. See the
[execution preflight](../../../docs/debugging/execution-tools.md#establish-the-route-before-an-expensive-reproduction).
For longer campaigns keep a compact manifest, decisive logs and repro commands
in ignored `out/evidence/<campaign>/` outside disposable build and temp trees.
Put the verdict and remaining gates in the tracked handoff. Local artifacts do
not travel with a push; transfer required evidence separately.
Record individual completed test-leaf durations separately from overlapping
group-node totals. Record first-build failures, review fix rounds, repeated checks
and their reason, and subsequent reopened defects.
When session usage is available, keep uncached input, cached-input subset and
output tokens distinct. Report concurrent interval unions separately from summed
agent time; do not infer savings, phase costs, or billing from command counts.
Compare similar tasks before claiming that the revised workflow is faster.

## Triggered build-performance gate

For triggers defined in `build-system`'s Build-performance workflow, retain the
representative workload evidence. For optimization claims compare baseline and
candidate with identical workload, toolchain, parallelism, and cache policy.
Repeat paired runs and report samples plus spread, not one percentage. A single
run is a runtime observation, not a causal performance benchmark. Use
UNINSTRUMENTED timing for the improvement claim; tracing explains it. Preserve
correctness tests, module dependencies, sanitizers, and requested output semantics.
Do not invent a global percentage threshold. Missing required evidence leaves
the claim unverified; a successful capture alone does not prove a fix.

## C++ formatting gate

Applies whenever the change set includes a C++ file. The repository-root
`.clang-format` is the canonical mechanical formatting authority; the CLion project
style is IDE convenience only. Mechanical formatting goes through one script, which
applies clang-format to changed lines only and enforces three invariants: the
case-sensitive code token stream (including literal contents) is unchanged, the
result is a fixed point within a bounded pass budget, and in Check mode the working tree already holds the
canonical output.

Fix, Check, and the semantic check in the next section run as one batch in a
single shell invocation per coherent change set, stopping at the first failure.
Send their output to a log. Report each phase's exit status, marking unrun phases
skipped after the first failure. On failure, show only a bounded excerpt; never
pipe a phase straight into `tail`.

- Fix, once over the change set:
  `python scripts/format_cpp.py --mode fix`
- Gate:
  `python scripts/format_cpp.py` (or `--base <merge-base>` in CI)
- Both Windows and Linux use Python 3.10+ plus clang-format on PATH. `python`
  denotes that interpreter; use `python3` or `py -3` if needed. Preflight versions
  before C++ edits. PowerShell availability has no bearing on these gates.
- For explicit whole-file scope use `--paths a.cpp b.cpp`; quote each path that
  contains spaces. Default scope is changed lines against `--base` (HEAD by
  default), including untracked C++ sources in full. Do not pass `--paths` for
  changed-line scope. `--all --mode fix --jobs 8` is a deliberate full-source
  audit, not a routine gate.
- Exit 0 is required. `DRIFT` means lines are not canonical, `UNSAFE` means the
  formatter would change the code token stream, and `UNSTABLE` means no fixed
  point within the pass budget. Each class blocks validation and is routed to the
  task owner; do not hand-tune mechanical formatting or rerun the formatter hoping
  for a different result.
- Do not use the CLion `reformat_file` router. It does not consistently apply the
  project style, reflows `and`/`or`/`not` chains away from the trailing-operator
  rule, injects namespace end-comments, and inherits a confirmed upstream
  non-idempotency defect class.
- Authors insert semantic blank lines and section headers under AGENTS.md. A
  successful Fix/Check establishes mechanical layout only; it cannot certify
  logical paragraphs or supply missing headers. Do not hand-tune mechanical
  formatting; rerun the gate after semantic grouping edits. Reuse a passed Check
  only while its source and check inputs are unchanged. Fix and Check remain
  separate: convergence during Fix alone does not establish the final Check.
- If no C++ files changed, record this gate as not applicable.

## C++ semantic style gate

Applies to touched C++ after the formatting gate and before CLion inspection.
This gate is deterministic only. Design-level readability is not, and lives with
`code-reviewer`; validation does not duplicate that pass.

- Run the tripwire on the touched files only, never repo-wide:
  `python scripts/check_semantic_style.py --files a.cpp b.cpp`.
  Pass paths as separate arguments (comma/semicolon-joined lists are also
  accepted). An unresolvable path exits 2 rather than reporting a false clean.
- Blocking classes are A-STRANDED, B-OP, and C-LEADING. B-CMP, C-DETACHED, and
  D-DENSE are advisory: B-CMP cannot separate template brackets such as `view<T>`
  from a genuine `x<max`, C-DETACHED brace placement is owned by the formatter,
  and D-DENSE is a blank-line count heuristic that must not become a blocking
  numeric line limit. Exit 1 on blocking findings, exit 0 on advisory-only.
- Add `--strict` only for a deliberate full audit; it also fails on advisory hits.
  Default output contains blocker details and advisory counts; use
  `--show-advisories` for detailed advisory inspection. Counts do not prove semantic
  readability, and a single arbitrary blank line is not a readability fix.
- Route blocking findings to the author for a bounded fix. Batch the
  corrections, then rerun the combined gate once.
- Track semantic grouping/section-header review separately from the three gate
  phase results, using author self-review for local batches and the existing
  independent reviewer at completion. A green script result or absent D-DENSE
  advisory cannot mark that review passed. Apply AGENTS.md's contract through
  `code-reviewer`, without another review pass or a numeric density threshold;
  unresolved confirmed missing boundaries or headers block delivery.

## CLion inspection gate

For touched C++ files when CLion is available, load and follow
[the staged inspection procedure](references/clion-inspection.md). Its final
warnings-inclusive pass and bounded recovery rules are required; retain unavailable
or timed-out results in final reconciliation rather than claiming a pass.

## Native execution diagnostics

When native debugging/profiling is requested during validation, load and follow
[native diagnostics](references/native-diagnostics.md) before a new reproduction.

## Official WinDbg MCP gate

For WinDbg client wiring, skill/runbook, or crash-preparation changes, load and
follow [the WinDbg gate](references/native-diagnostics.md#official-windbg-mcp-gate).
Otherwise record `windbg_gate: not_applicable`. Windows-host checks remain unrun
when that host is unavailable; Linux results do not establish them.

## Triage

Apply the [root cause investigation sequence](../../../AGENTS.md#working-in-this-repository)
before proposing a fix. Preserve a minimal failing case for the regression check.

- Build/test failure: preserve the command, preset, toolchain, exit code, and
  relevant log. Distinguish an in-plan defect from an unexplained compiler ICE
  or a remedy that would change the accepted design. Route the latter through
  the `BLOCKED_PLAN` handoff in AGENTS.md before production workaround edits;
  the execution owner supplies requested diagnostic/reproducer evidence. After
  an authorized fix, rerun only the affected preset/check.
- Inspection issue: confirm against compiler/build configuration before editing;
  apply the staged CLion timeout-recovery sequence and record every final timeout
  as inspection-unavailable/skipped with the timeout evidence.
- Review finding: follow the `code-reviewer` resolution policy. Do not create a
  second review checklist here.

## Report

Report the selected scope, configure/build/test/inspection results, reviewer
verdict, failures or skips, and rerun evidence. Include final CLion inspection
timeouts in the inspection-unavailable/skipped result with their evidence. Do
not claim a green result for checks that were not executed.
For triggered build-performance work, reference the evidence directory and give
the measurement verdict, explicitly separating measured and pending evidence and
workflow success from any unverified optimization/fix claim.
Use commands and statuses, concise excerpts, evidence references, and one verdict;
do not duplicate design review.
