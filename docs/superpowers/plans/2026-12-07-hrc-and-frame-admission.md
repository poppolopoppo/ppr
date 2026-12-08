# HRC Work, Scratch Residency, and Frame Admission Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans for inline execution. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Reduce fixed world-lighting work and scratch residency, then independently reduce fresh-frame loss at world-boundary claim.

**Architecture:** Keep `WorldLightingPass` on the existing encoder and accepted-publication schedule. Evaluate each HRC candidate independently before combining retained changes. In a separate batch, coordinate the existing world writer and render admission without changing the boundary identity accepted by the render lane.

**Tech stack:** C++23, Slang, Slang-RHI, Vulkan, PPR device tests and frame receipts, Nsight Systems.

**Spec:** Approved conversational design: benchmark sky integral reuse, shared exclusion loads, resolve/exposure fusion, sweep load reuse, and serialized cold scratch. Separately test a bounded fresh admission opportunity after world-boundary release. Retain each candidate only if its targeted metric supports it and correctness checks pass.

## Global Constraints

- Match windowed, uncapped Lighting Lab seed 42, noon, auto exposure, no focus throttle, Vulkan, 2560×1440 output, pixel scale 3, 427×240 scene and 854×480 resolve. Verify extents independently; exclude warm-up, shutdown and screenshots from cadence.
- Compare fresh intervals and simulation progress in clean receipts; use completed scene-fence timing and aligned native traces for attribution. Preserve the native captures and Expert Systems diagnostics. Reuse the established DeepSeek profiling lane for capture and analysis.
- Keep current RGB tagged interval semantics, world reach, cold four-quadrant publication, warm accepted quadrant cadence, independent feedback/display CH, authored optics, fixtures, and production Hable/environment behavior.
- Preserve exact writer, world generation, surface and staging-slot checks at enqueue and claim. Keep paused/edit, rebind, failure and shutdown behavior. Use existing queues, ownership and locks.
- Do not stage or replace unrelated worktree edits. Report native D3D12 checks separately from offline compilation and Linux Vulkan.

## Review Focus

1. A rejected cold attempt must not seed or advance the accepted quadrant state: exercise cold discard/retry and subsequent warm rotation.
2. The bridge's clipped support and one-cell barrier must classify both sides exactly: compare open, dense, mixed and world-edge probes with the existing quadrant replay.
3. Sink transitions in both directions must launch a full exposure rebuild: match offsets for unchanged, newly solid, and newly open cells, with no bound scratch read/write alias.
4. Exterior sky and half-precision interval boundary cases must keep the existing result: exercise black sky, asymmetric boundaries and the tagged codec gates.
5. A pending render opportunity must not block a writer indefinitely: test no credit, replacement, cancellation, terminal failure and stop, and verify exactly-once settlement and preserved tick progress.

## Batch 1: HRC and scratch

### Task 1: Fence-matched timing and baseline

**Files:** `lib/engine/app/renderer/App.Renderer.WorldLightingPass.{cpp,cppm}`, `App.Renderer.WorldLightingPass.Transport.cpp` in the same directory, `lib/engine/tests/app/App.WorldLighting.Scalar.Tests.cpp`.

- [x] Extend `HrcGpuTiming` with projection/exposure measurements and an enclosing elapsed span distinct from the sum of stage pairs. Reset on the selected slot before projection, close the span after transport, and collect only completed queries. Preserve old indices and subtotal semantics.
- [x] Extend `scalar_pilot_timing_consistency` for resolved ranges and fence attribution. Observe each completed slot even when cold and warm fences retire during one poll; held work produces no new HRC sample.
- [x] Capture repeat baseline receipts and native traces; establish the A/A band. Record time spent in the GPU ranges and the warm/cold work mix.

### Task 2: Reuse angular sky integrals

**Files:** `assets/shaders/world_lighting_hrc.slang`, `App.Renderer.WorldLightingPass.Transport.cpp`, `lib/engine/tests/app/App.WorldLighting.Codec.Tests.cpp`.

- [ ] Compare the existing sky evaluator and a buffered evaluator using the same Slang arithmetic and `float3` terms keyed by quadrant, `count - 2 + direction`, and current sky inputs. Populate the buffer in the source stage; order writes before terminal and exterior readers. Keep position-dependent transmittance in the solver and the fixture sky controls intact.
- [ ] Compare tagged/sky qualification and asymmetrical boundaries, then measure Source, Sky, Downsweep and enclosing HRC time on a matched build. Retain the change only if total cost benefits.

### Task 3: Share probe-exclusion reads

**Files:** `assets/shaders/world_lighting_hrc.slang`, `assets/shaders/world_lighting_probe_exclusion.slang`, `lib/engine/tests/app/App.WorldLighting.Codec.Tests.cpp`.

- [ ] Stage the 38×38 support of a 16×16 bridge group as shared solid flags. Complete group synchronization before the output guard. Preserve clipped supports, authored bridge-open classification, connectivity, side colours and incident reads.
- [ ] Compare the existing probe-side fixtures and matched Bridge/total timing. Retain only if the cheaper loads outweigh the group synchronization and occupancy cost.

### Task 4: Fuse exposure seeding with cell resolve

**Files:** `assets/shaders/world_lighting_projection.slang`, `assets/shaders/world_lighting_hrc.slang`, `App.Renderer.WorldLightingPass.Projection.cpp`, `App.Renderer.WorldLightingPass.Transport.cpp`.

- [ ] Read the old published exposure flags and write new seeds/indirect enable from the final contained resolved word, after initializing the argument buffer. Use distinct live scratch until resolve finishes reading its winner/fill inputs; hand off the seed buffer to the existing flood. Preserve both the no-change indirect path and the cold/changed rebuild.
- [ ] Compare qualification for unchanged and changed sink masks and compare combined projection + exposure + HRC timing. Report steady and flood-active cases separately.

### Task 5: Sweep load reuse

**Files:** `assets/shaders/world_lighting_hrc.slang`, `assets/shaders/tests/world_lighting_hrc_upsweep_bench.slang`, `lib/engine/tests/app/App.WorldLighting.Codec.Tests.cpp`.

- [x] Measure a neighboring direction pair sharing the common first child load in the upsweep; leave each direction's distinct second child and original blend/pack order intact. Preserve the existing 64-thread group size and cross-level dependencies.
- [x] Compare packed intervals, status, and qualified scene output before testing per-level, enclosing HRC, and clean cadence. Retain the paired mapping and the matching dispatch size.

### Task 6: Reuse one quadrant's scratch

**Files:** `App.Renderer.WorldLightingPass.Transport.cpp`, `assets/shaders/world_lighting_hrc.slang`, `lib/engine/tests/app/App.WorldLighting.{Codec,Scalar,Settlement}.Tests.cpp`.

- [ ] Compare one ordered cold sweep per quadrant against the current batched cold solve using `gpu_reduced_serialized_matches_batched_at_asymmetric_boundaries` and a production-size cold/abort/retry/warm run. Keep source/exposure once per attempt, bridge after all cold draws, one dense-incident writer, and accepted publication atomic. Order interval/radiance scratch reuse on the encoder.
- [ ] Verify device buffer payload and full-world cold-to-first-picture/timing, then warm steady cost. The estimated payload reduction is ~444 MiB; report the measured cold latency tradeoff before retaining.

## Batch 2: Frame admission

### Task 7: Test a release-aligned fresh opportunity

**Files:** `game/Game.Application.cpp`, `game/colony/ColonyDriver.Matter.cpp`, `lib/engine/app/frame/App.Frame.RenderLane.{cpp,cppm}`, `lib/engine/tests/app/App.RenderLane.Tests.cpp` and the existing colony boundary tests. Touch only the owners needed for the measured intervention.

- [ ] Trace release, writer seal, producer enqueue, worker claim and matching result for one boundary. Distinguish stale live offers from expired released redraw permits before changing priority.
- [ ] Exercise the relevant ordering with a deterministic worker gate. The existing game capture window already holds a fresh offer through its claim. When a released redraw is waiting to be claimed, test keeping the remaining queue space available for the fresh offer before the next writer turn. Preserve enqueue and claim checks and a single settlement per reservation. Never substitute a later boundary into an older request.
- [ ] Exercise no credit, writer failure, cancellation, replacement and teardown. Compare matched receipts and native traces for rejects, release-to-claim/retry delay, fresh cadence and simulation progress, with retained presents a separate series.

## Final checks

- [x] Run affected Linux Dev/Release builds and focused Vulkan qualification; compile changed entries offline to SPIR-V and DXIL. Native Windows execution remains unrun.
- [x] Run format and semantic-style checks as one batch and source-review retained deltas. Run `nsys analyze` on returned native reports over verified steady windows, preserving processed-empty versus skipped diagnostics.
- [x] Report per-candidate results and balanced final receipts, distinguishing logical work, allocation payload, pass GPU time, and end-to-end fresh cadence.

## Measured decisions

The [evidence index](../../../out/profiling/hrc-admission/README.md) records the
commands, aligned windows and candidate verdicts. The retained optimization is
the adjacent-direction upsweep with matching host dispatch size.

- Sky: the isolated workgroup variant shared terminal sky integrals without
  changing the shader bindings. It did not improve terminal timing. Exterior
  reuse through a world-wide table was not measured.
- Bridge: the shared support tile ran at QHD/P3. Its local saving did not
  produce a repeatable overall result.
- Exposure: the warm GPU ranges and the older CPU recording spans justified
  leaving resolve fusion out of this iteration. Dirty-flood cost is separate.
- Scratch: serial cold sweeps passed the focused qualification and reduced
  resident memory, with a warm timing penalty in the matched comparison.
- Admission: receipt classification showed that stale claims were released
  redraws. The bounded queue gate passed its deterministic test, then failed
  to improve the clean fresh-frame tail reliably. Enqueue/claim and live
  boundary-sequence receipts were sufficient to reject the candidate;
  release-to-claim time was not attributed independently.
