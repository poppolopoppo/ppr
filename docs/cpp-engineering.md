# PPR engineering reference

Detailed requirements linked from [the project contract](../AGENTS.md). Use the sections relevant to the change.

## Design simplicity and reuse

- Prefer existing engine facilities when their contracts fit. Before adding a
  parallel facility, check the owning subsystem; extend or reuse it unless a
  concrete semantic, dependency, or measured cost mismatch justifies separation.
- Introduce abstractions and services for a current responsibility, required
  boundary, or demonstrated variation — not hypothetical future reuse. Prefer a
  local implementation when indirection adds no present value; keep ownership
  and dependencies explicit.
- Implement the smallest complete solution to the current requirement, including
  required failure and teardown behavior. Follow YAGNI: do not add speculative
  extension points, configuration, generic frameworks, or fallback paths.
- Keep changes focused. Do not generalize unrelated code or extract shared helpers
  solely because implementations look similar.
- Keep temporary experiments small and isolated. Once an experiment answers its
  question, integrate what is needed into the owning subsystem and remove the
  superseded experimental code rather than leaving parallel paths.
- Apply YAGNI to documentation too. Document current behavior, requirements, and
  decisions that matter now. Update the owning document instead of duplicating
  guidance, remove superseded instructions, and label proposals and experiments
  as such rather than presenting them as supported behavior.

## Structural ownership review

Before a material change, inspect the enclosing type and its implementation,
including the owner receiving extracted code. Reuse current `cpp` outlines;
refresh changed inputs with `fresh:true`. Compare against the starting revision
or pre-edit outline. If coverage is missing, inspect declarations and relevant
bodies directly. A small diff can put a new decision in the wrong subsystem.

| Signal | Investigate at | Prioritize at |
|---|---:|---:|
| File lines | 1,000 | 2,500 |
| Class or struct lines | 500 | 1,000 |
| Direct fields | 20 | 40 |
| Methods | 30 | 60 |
| Function lines | 80 | 150 |

These are triage cues, never size limits. Start with the strongest signals.
Resolve them by naming the responsibilities, who can change the state and
why the boundary is coherent or where it breaks. A cohesive generated table
can be large; a small callback can still own the wrong policy. Group related
signals under one explanation. Don't split files or methods to hit a number.

Trace a representative decision from caller to owner, including a failure
or cancellation path where applicable. Use field `refs` and targeted reads
to check who validates, mutates and maintains invariants. Look for public
mutable state manipulated across owners, clusters of coupled flags, repeated
reach-through (`host.member.field`), and callbacks combining unrelated policies.
Plain data records are appropriate for explicit transfer or snapshots.
Count changes are supporting evidence; check what callers still decide.

For example, `GameTools` should determine whether a gesture is valid and
produce an order or refusal that can be tested without a window. The application
can supply inputs and dispatch the result. Moving preview fields into `GameTools`
while the application still interprets them leaves that boundary unfinished.
Getters, forwarding wrappers and file moves alone don't transfer responsibility.

For a decomposition, record **owner → decision/invariant → narrow interface →
observable check** for each requested boundary in the existing plan or task
handoff. Preserve open items across phases. After compaction recover the
original criteria from that record or the user's request before continuing;
reconcile any missing criteria before claiming completion. At acceptance show
which decisions left the old owner, which remain, and the supporting checks.
Do not silently substitute a smaller objective.

Block new or worsened responsibility violations and unmet in-scope boundaries.
Surface material pre-existing debt with a location, consequence and smallest
next step even if unchanged. Keep unrelated remediation outside the current
change; don't turn an isolated bug fix into an unsolicited rewrite.

### Complexity evidence

For a flagged owner or structural change, use [metrics](../.opencode/CONFIGURATION.md#cpp-metrics)
after `cpp` discovery. Compare source and destination, including helpers
introduced by extraction. Use `diff` against the task base for lexical changes;
capture semantic baselines before edits because `class` measures the working
tree. Scope unrelated concurrent edits out of the verdict. The ranked list is
bounded: inspect omitted owners directly. Signature changes and moves appear
as removals/additions; repeated signatures pair in source order.

Production baseline at `18253d2d` (Lizard 1.26.1; 391 files, 5,870 detected
functions, 252 with CC ≥ 20). Tests: 144 files, 4,051 functions. No tracked
generated paths matched. Six other files contributed 33 functions.

| Function metric | Median | p95 | p99 |
|---|---:|---:|---:|
| Cyclomatic complexity (CC) | 1 | 17 | 42 |
| Cognitive complexity (Cog) | 1 | 20 | 63 |
| Halstead volume (V) | 209 | 3,765 | 10,045 |
| Nesting estimate | 1 | 5 | 10 |
| Non-comment lines | 6 | 65 | 152 |
| Parameters | 1 | 4 | 6 |

Investigate the upper tail and regressions, especially repeated changes to
already complex owners. Severity ranks by the largest of CC/20, Cog/30 and
V/8000. `hotspots` multiplies by `1 + ln(1 + file touches)` over the last
200 non-merge C++ commits, without rename tracking. These are prioritization
heuristics. Lizard sees tokens, including inactive branches and macros; the
adapter normalizes `and`, `or`, `not`. Verify suspicious nesting, missed or
spurious functions and overloaded names against source before drawing conclusions.

- **DIT** counts indexed base edges along the longest path. **WMC** sums CC
  for matched methods only. Check matched/declared counts and missing bodies.
- **Project RFC** counts declared methods plus distinct direct external
  project callees (including free functions). **Call-only CBO proxy** counts
  distinct short owner names of called project methods. It can merge namesakes,
  includes base calls and misses data-only coupling and runtime dispatch.
- **LCOM4 proxy** counts connected groups of matched methods linked by shared
  field references or direct calls. Compare with field references outside
  matched bodies. These include initializers and tests as well as consumers;
  inspect actual `cpp refs` before inferring inappropriate access. A single
  component connected through one common field can still mix responsibilities.

## Runtime cost

- Treat CPU/GPU work, allocation, synchronization, and resource growth as design
  constraints. Material hot-path changes require proportionate cost evidence;
  claimed performance improvements require measurement.
- Applicable product budgets are defined outside AGENTS.md; do not invent
  engine-wide thresholds. Do not introduce speculative optimization, caching, or
  concurrency without demonstrated need.
- Preserve useful profiling coverage when adding or changing material runtime
  work. Use `hal::ProfileScope` at meaningful phase, batch, subsystem, and worker
  execution boundaries where timing distinguishes actionable causes of a slowdown.
  Reuse enclosing coverage when it already answers that question.
- Do not instrument every function, trivial forwarding/accessor operations, or
  per-item inner loops by default. Prefer an aggregate scope around the batch;
  add finer scopes for a concrete investigation, considering invocation frequency,
  runtime overhead, and trace volume. Review granularity without a function-coverage
  percentage or universal duration threshold.
- Prefer named RAII scope objects with stable, descriptive literal names. Manual
  `hal::profileBegin`/`hal::profileEnd` pairs must remain balanced and properly nested
  on the same thread across all exits. Do not span asynchronous handoffs or
  coroutine suspension with these thread-local scopes.
- Use `hal::profile_blocking_category` around actual CPU wait operations, keeping
  useful work outside the scope where the API permits. A wait API that also runs
  callbacks measures that combined elapsed time, not pure blocked time. See
  [profiling guidance](profiling.md) for placement and interpretation, and
  **`pix-profiling`** for capture procedures.

## Ownership, lifetime, and teardown

- Make ownership visible in types. RAII values and `unique_ptr` own; references,
  views, callbacks, `function_ref`, and `safe_ptr` do not own.
- `safe_ptr` is a non-owning lifetime-checked pointer in debug and a raw pointer
  in release. The owner must outlive every `safe_ptr`; it is never shared
  ownership. Do not conceal ownership or lifetime in global/singleton state.
- Inject dependencies through constructors, parameters, or explicit service
  boundaries. Resolve services at a top-level boundary, not silently in core
  logic. No hidden singleton may determine an object's lifetime.
- Teardown is the inverse of setup: first detach or disable callbacks,
  listeners, and submissions, and prevent new work; then cancel, wake, drain,
  or join in-flight work; then release paired resources in a valid dependency
  order. Pair every successful acquisition with its corresponding release,
  including partial-initialization paths.
- Shutdown is best effort: attempt all independent cleanup, preserve and return
  the first error, and never hide a cleanup failure behind later work.
- Time is an injected explicit dependency. Use an explicit clock at the
  application boundary; do not let lower-level logic read an implicit clock.
- For allocator selection, poisoning, and arena rules use **`memory-allocator`**;
  for channels, signals, contexts, and async I/O use **`concurrency-patterns`**.

## Errors and operational boundaries

- Use the custom logger and public macros in `include/pP/Macros.h` for engine
  diagnostics; see [logging and error propagation](logging-and-errors.md)
  for category setup, structured fields, filtering, and macro semantics.
- A `warning` reports a state the program must not sustain, so it is a defect to
  fix, not output to quiet. Remove the condition or make it impossible; never
  demote or filter it away. A warning whose trigger can no longer fire is worse
  than none, so keep it reachable and cover it with a test.
- Error-returning functions must use the applicable `PPR_RETURN_ERROR_ON_FAIL`,
  `PPR_RETURN_UNEXPECTED_ON_FAIL`, or `PPR_RETURN_ON_FAIL` macro for ordinary
  failure propagation and immediate error returns. This includes locally
  produced error codes, not only failures returned by callees. For best-effort
  cleanup, use `PPR_RETAIN_ERROR_ON_FAIL` to attempt all independent cleanup and
  preserve the first error, then return the retained code. Explicit branches are
  required when recovery, expected absence, error translation, or cleanup must
  occur before returning; document that handling and propagate the final error
  with the applicable macro. Do not replace these macros with handwritten
  log-and-return checks. `PPR_LOG_WARNING_ON_FAIL` is only for deliberately
  nonfatal failures and does not propagate an error. Success returns remain
  ordinary returns. The header's names end in `_ON_FAIL`; there is no
  `PPR_RETURN_ERROR_IF_FAILED` macro.
- Use `std::error_code` for no-value lifecycle and operational actions:
  filesystem, process, platform/HAL, GPU/shader, service initialization, and
  shutdown. Value-producing recoverable operations use
  `std::expected<T, std::error_code>` or the established equivalent. Propagate
  or translate errors with context; do not convert a recoverable failure into
  an opaque false/null/default result.
- Assertions express violated programmer invariants, not ordinary operational
  failure. `PPR_ASSERT` and `PPR_VERIFY` are not test assertions because their
  release behavior uses assumptions. Tests use `PPR_TEST_ASSERT`.
- Make failure and cancellation visible in the signature or result. A caller
  must be able to distinguish success, expected absence, and failure.
- Never swallow an exception silently to satisfy `noexcept`: a bare
  `try { ... } catch (...) {}` with no log, error code, or diagnostic is
  forbidden. Either remove `noexcept` and let the failure reach a reporting
  boundary, or translate it into the function's `std::error_code` /
  `std::expected` result (`system_error` → its code, otherwise
  `state_not_recoverable`). `std::bad_alloc` is fatal: let it reach the
  application's reporting/fatal boundary, including when it occurs during
  diagnostics. Do not translate it into `not_enough_memory` or swallow it in
  a catch-all handler. Best-effort
  paths (hints, diagnostics, best-effort teardown logging) are the only
  exception, and must say so in a comment. Never guard a smart-pointer
  assignment with a blind catch merely to keep `noexcept`; make the owning
  operation fallible instead.

## Rendering and camera contract

- Before proposing changes to colony rendering, simulation, or their shared
  world data, read [game design constraints](game-design-constraints.md).
  Check designs against full-range camera motion and a continuously changing
  world. Changing the view alone must not require world-cache preparation before
  rendering that view.
- `Renderer` owns content-free, device-facing frame orchestration and encoding
  of submitted work, including surfaces, queue submission, and presentation. A
  render pass owns its content-specific shader, pipeline, buffers, and pass-local
  resources; it produces and encodes its own draw work.
  Do not move scene/content ownership into `Renderer`.
- Renderer boundary types are camera-free. Passes consume a `CameraSnapshot`
  and must not consult a mutable `Camera` while drawing; viewport and scissor
  travel per-draw on `DrawSubmission`.
- A pass may leave work undone only by writing a defined value. `discard` writes
  nothing, so the target keeps whatever it held — usually the previous frame.
  A predicated skip is therefore sound only when another pass *certainly* writes
  that sample, and "certainly" must survive every derivation of the same
  decision: a cell-level test does not imply pixel coverage when the writer is a
  contour renderer, and two passes that compute the same index by different
  arithmetic can disagree on a boundary.
- The camera/matrix contract is row-major, row-vector, left-handed, +Z-forward,
  +Y-up, with `[0,1]` depth: use `mul(float4, matrix)`, view-projection
  `view * projection`, and no backend-specific transpose or Y flip. See
  `App.Scene.Camera.cpp` and `engine.rhi` `RHI.cppm`/`RHI.cpp` (projection
  helpers) for the canonical implementation.

## C++ and API rules

The architecture, ownership, error, and test invariants above apply to C++.
Skills own procedures and must not duplicate or compete with these rules.
- Prefer value semantics, RAII, and the simplest suitable standard or established
  repository facility. Encode ownership and meaningful invariants in types; avoid
  manual resource protocols where an existing owning type fits.
- Prefer `constexpr`, `[[nodiscard]]` for meaningful results, and truthful
  `noexcept`. Use only macros from `include/pP/Macros.h` (plus test macros in
  `pP/UnitTest.h`). Accept the weakest useful input (views/spans, fields over
  wallet aggregates; strong types where they prevent misuse). Framework hooks
  (`main`, application hooks, listeners) are thin glue delegating to engine
  logic.
- **Mango SIMD vectors do not value-initialise.** `float3 v{}` / `int2 p{}` leave
  every component indeterminate, and `std::array<float3, N> a{}` does not compile.
  Initialise components explicitly (`{0.0f, 0.0f, 0.0f}`, `int2{0, 0}`, `zero_v`),
  assign every element of a vector array, and write component-wise `operator==`
  instead of `= default` on any type containing one. See
  [Mango vector initialisation](mango-vector-initialization.md).
- Use `not`/`and`/`or` (on one line when short, otherwise trailing-operator one-operand-per-line per Boolean expressions); use `const T` and `T *const`/`const T *const` where the
  callee must not reseat; order attributes, inline-control macros, `constexpr`,
  return type, name, parameters, `const`, `noexcept`.

### Data-member layout

- Review the physical layout of every type whose data members you add or
  change. Minimize avoidable internal and trailing padding.
- Order independent members by decreasing required alignment and group
  small members together. Use actual alignment requirements; do not assume
  that `sizeof` determines alignment. Check the resulting object size,
  including trailing padding that contributes to array stride.
- Preserve initialization and destruction dependencies, external layout
  contracts, and declaration-order semantics. Reorder members only when
  those constraints remain satisfied, and update affected initializers
  and consumers.
- Keep natural alignment. Do not introduce packing, extra `alignas`,
  bit-fields, or narrower field types solely to remove padding or silence
  a diagnostic.
- Preserve intentional padding and alignment required by external layout
  contracts or justified cache-line separation to prevent false sharing.
  Base cache-line separation on actual concurrent access patterns; do not
  apply it indiscriminately. Document the reason when it is not apparent
  from the declaration.
- Verify `sizeof`, `alignof`, and relevant member offsets on the affected
  target/configuration for layout-sensitive or heavily replicated types.
  Add static assertions for actual layout contracts, not incidental
  implementation details.
- Keep this review within the changed types and their affected consumers.
  Do not expand it into unrelated layout refactoring.

### Semantic control flow

**Write code in logical paragraphs, separated by one blank line.** A function
with one responsibility can still have several steps; sharing a variable or
contributing to the same result does not make those steps one paragraph. This
applies recursively inside loops, branches, lambdas, and test bodies, including
short bodies. clang-format cannot infer these boundaries; authors MUST insert
them while writing, before handing code to validation or another agent.

- Separate successive steps: establish inputs, prepare working state, traverse
  or calculate, check the result, commit changes, and finalize. A step may be
  one statement (sorting, a propagation macro, or an accumulator update).
- Separate a completed search/count/collection loop from its result check and
  from the next action. Separate rejection/skip guards from accepted-item work,
  and independent sibling cases or traversal passes when each is a distinct step.
- Keep declarations with the step they support, not in one undifferentiated
  setup block. Separate local helper definitions from their use; distinguish
  scratch setup, deferred bookkeeping, and execution when they are separate steps.
- Keep a tightly coupled operation intact: a call and its immediate error
  propagation, a value and its local guard, one object's field initialization,
  one log record's fields, or an update and its terminating `break`/`return`.
  Place guards where their inputs become available; do not move them all to
  the function entry. A final return may stay with the result it completes.
- Separate adjacent function definitions (including short members) and distinct
  declaration groups. In classes, distinguish constants, related state groups,
  construction, mutation, friend declarations, move operations, deleted copy
  operations, and query groups where present. Keep related pairs together.
  Keep documentation comments attached to their declaration, with the separator
  before the comment when starting a new group.

Read each touched body and declaration block as a sequence of steps before
handoff, then check that sequence after formatting. Missing boundaries are an
incomplete edit even if format/style scripts pass. Preserve existing intentional
grouping when editing; dense surrounding code is not a precedent to copy. Do not
use line-count quotas, a blank after every statement/brace, or a token-saving
dense draft for a later agent to repair. A genuinely single-step body needs no
internal blank line. Keep the success path contiguous in control flow; that
does not mean removing its paragraph breaks. Extract helpers for distinct domain
operations or reuse; comments and extraction do not replace paragraph boundaries.

For example, preparation stays together, followed by submission and bookkeeping:

```cpp
DrawSubmission submission{};
submission.m_viewport = viewport;
submission.m_scissor = scissor;

PPR_RETURN_ERROR_ON_FAIL(Render, submit(submission));

++statistics.m_submissions;
statistics.m_vertices += vertex_count;
```

For examples grounded in the authored Layout corrections and commit `6fc03a2`,
see [C++ logical grouping](cpp-logical-grouping.md) when calibrating a boundary.

### Section headers

Authors MUST label the major sections of C++ interfaces, implementations, and
test files with the established three-line header (as in
`App.Input.Listener.cppm` and commit `6fc03a2`):

```cpp
// ------------------------------------------------------------------
// layout compilation
// ------------------------------------------------------------------
```

Use concise responsibility names for cohesive type/API families, implementation
areas, and test suites; include the first substantive section, not only later
transitions. Put the header at the section's indentation, separated from adjacent
content by a blank line, before any attached `///` documentation. Preserve and
extend these headers when adding sections. Inside classes, use a short label
such as `// listeners:` for distinct member/API subgroups needing a name.
Ordinary function-body steps use blank lines; do not put a banner over every
function, guard, or paragraph. A tiny forwarding/umbrella file with no substantive
section needs no artificial header. Headers provide navigation; paragraph breaks
provide local flow. Both are author-owned and independently required.

### Boolean expressions

Any boolean-operator expression — `if`/`while`/`for` conditions, returns, assignments,
assertions — SHOULD stay on one line when it fits, where "fits" means it stays
within about 120 columns, matching the configured `ColumnLimit`. Wrap it only when
it overflows, and then break AFTER the operator, never before it:
- MUST: the operator ends its line; the next operand starts the next line.
- NEVER: a continuation line starting with `and`/`or`.
- NEVER: an operator stranded alone on its line.
- NEVER: `and(`/`or(`/`not(` without a trailing space.
- NEVER: a missing space in a comparison (`x<max`); always `x < max`.
- MUST: keep `not` attached to its operand (`and not x`); never strand `not` at end of line.

## Source format

The repository-root `.clang-format` is the canonical mechanical formatting authority.
The CLion project style (`Project.xml`) is demoted to IDE convenience only and
never overrides it, and the IDE must be configured to format C/C++ through the
external `clang-format` binary rather than its own engine. Mechanical formatting
is applied by script; authors insert semantic blank lines as described above.

Both platforms use `python scripts/format_cpp.py` and
`python scripts/check_semantic_style.py`. Resolve a missing Python/clang-format
prerequisite before claiming validation complete; do not skip these gates because
PowerShell is unavailable. Whole-repository formatting is an explicit audit only:
`python scripts/format_cpp.py --all --mode fix --jobs 8`.

Run the three commands below in one shell invocation per coherent C++ edit set,
stopping at the first nonzero exit:

- `python scripts/format_cpp.py --mode fix` rewrites the lines the
  working tree changes, including untracked sources in full.
- `python scripts/format_cpp.py` (Check) is the gate. It exits 0
  only when the working tree already holds the canonical output, the case-sensitive
  code token stream (including string and char literal contents) is unchanged, and
  repeated formatting is a fixed point.
- `python scripts/check_semantic_style.py --files a.cpp b.cpp`
  checks the alternative-token rules on those files. Blocking classes are
  A-STRANDED, B-OP, and C-LEADING; `--strict` also fails on advisory findings.
  Never omit `--files` for a per-change run; a repo-wide scan is a deliberate audit.

Send their output to a batch log. Report each phase's exit status, marking unrun
phases skipped after the first failure. On failure, show a bounded excerpt from
that log and preserve the failing code. Do not spend one turn per command, and do
not pipe a command straight into `tail`: the formatter can emit a multi-kilobyte
rewrite log. Reuse a passing batch until later edits change its inputs; do not
re-run it solely for a handoff or a new report, and format once the batch is
coherent rather than after each small edit.

`ColumnLimit` is `120`, so the formatter wraps and reflows expressions and
normalizes brace placement. It does not determine semantic group boundaries;
author-inserted blank lines remain subject to the configured empty-line limits.
Division of labour:

- **The script owns** mechanical formatting: indentation, spacing, alignment,
  brace placement, expression wrapping, and consecutive empty-line limits.
- **You own** logical paragraphs, declaration groups, section headers, meaningful
  helper boundaries, and comments that state intent or invariants.
- **`code-reviewer` owns** verifying those boundaries and headers in the formatted
  source. Passing mechanical checks does not establish this acceptance criterion.

Do not use the CLion `reformat_file` router or hand-tune mechanical formatting.
It does not consistently apply the project style, reflows `and`/`or`/`not` chains
away from the trailing-operator rule, injects namespace end-comments, and inherits
a confirmed upstream non-idempotency defect. The IDE is configured to delegate
C/C++ formatting to the external `clang-format` binary so the script and the
editor cannot disagree.

Expression wrapping remains script-owned, but the alternative-token rules above
are not fully enforced by the formatter: clang-format re-flows these chains but has no option to
normalise their spacing or operator placement. `scripts/check_semantic_style.py` is
that enforcement. Include every file where you wrote or changed `and`/`or`/`not`
in the batch semantic check.

## Delegated implementation and plan changes

Delegation authorizes implementation within the accepted plan, not unilateral
redesign. The task owner identifies who can resolve design decisions. This does not grant additional tools or permissions.

- A delegated task carries the accepted plan or relevant excerpt, bounded edit
  scope, facilities to reuse, required behavior, and any already accepted
  fallback. Reuse the existing task context; no separate planning document is
  required. A missing consequential design decision goes back to the coordinator.
- Implementation details and established fixes within that scope remain the
  implementer's responsibility. Replacing a chosen subsystem with bespoke
  functions, changing ownership or dependency boundaries, weakening validation,
  or dropping supported behavior requires a planning-owner decision before edits.
  Passing tests or making a build succeed does not authorize those changes.
- An unexplained compiler ICE or an unexpected feasibility blocker requires
  the implementer to stop affected production edits and return `BLOCKED_PLAN`
  through the coordinator. Do not iterate speculative production workarounds or
  silently substitute another design. Read-only investigation may continue
  within existing grants; builds and reproducer execution stay with their owner.
  A complete diagnosis or minimal reproducer is not a prerequisite for escalation.
- The handoff identifies the blocked plan step, observed failure and available
  command/preset/toolchain/log evidence, attempted changes and their outcomes,
  current diff and any experimental edits, known facts versus hypotheses, missing
  evidence, and the decision needed. Reference existing artifacts; say when
  evidence is unavailable. Preserve user work and report partial state rather
  than performing a broad rollback or presenting a substitute as complete.
- The coordinator routes this evidence to the planning owner for re-evaluation.
  Do not reassign the same blocker with an unrestricted "make it work" goal.
  The planning owner may request targeted diagnosis or accept a bounded remedy
  or revised plan. Record that decision in the task context and return explicit
  scope to the implementer before affected implementation resumes. If that
  decision is unavailable, keep the affected work blocked; independent approved
  work may continue.
- A useful blocked handoff fulfills the delegated reporting duty; the overall
  task remains incomplete. Completion pressure, retries, and tool failures do
  not transfer design authority to the implementation lane.
