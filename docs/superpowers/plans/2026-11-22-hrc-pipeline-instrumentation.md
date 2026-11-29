# HRC Pipeline Instrumentation Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make the Display panel report the real per-frame GPU cost and a labelled breakdown of the GPU passes, instead of one small submission.

**Architecture:** Timestamp queries are recorded per named submission, collected after the frame fence, and grouped by stable label. The panel shows each latest label and uses the sum of the frame's labels as the GPU-frame value. The renderer remains the sole owner of the query pool and keeps timing optional and non-blocking.

**Tech Stack:** C++23 modules, Slang-RHI timestamp queries, ImGui performance widget.

**Spec:** User report on the performance panel plus the existing first-increment implementation at commit `3bad29ca`.

## Global Constraints

- Timing is best effort: unsupported timestamp queries must not disable rendering or stall admission.
- Never wait on the host to collect a timing sample; use the existing completion fence.
- One accepted submission/frame result per frame; no new host wait.
- Preserve `GpuFrameTiming` identity by submission and existing dedup semantics.
- Follow `AGENTS.md` boolean/style/error/test rules and the `validation` skill.

## Discovered during execution

The labelled surface/post/UI submissions sum to only ~0.3 ms on the RTX 2080
(`scene.stage` ~0.12 ms, `post display-linear output` ~0.14 ms, `ppr` ~0.06 ms).
Those early samples were taken before the HRC attempt was admitted, so they
describe an idle scene rather than the worked frame.

The HRC work encodes inside the scene submission: `GridPass` prepares world
lighting while the scene command buffer is being recorded, so the renderer's
`scene.stage` range already contains the HRC dispatch chain. A pass-owned
timestamp pair in `WorldLightingPass::encodeScalar_` (per status slot, reset and
written around source + trace/up/sky/down + draw + filter + bridge, collected
after the attempt fence and surfaced as `WorldLighting.HRC`) therefore measures a
*sub-range* of `scene.stage`.

Accepted panel semantics:

- GPU frame total = sum of the renderer's labelled submission timings.
- `WorldLighting.HRC` is listed beneath them as a breakdown of `scene.stage` and
  is excluded from the total; adding it would double-count the scene submission.
- In the sanitizer `clang-dev` preset the timestamp spans include CPU-starvation
  gaps inside the submission (Vulkan validation plus ASAN slow command recording),
  so they read far above real GPU occupancy. Use `clang-rel` for absolute values.

Measured on `clang-rel`, map1024/seed42, HRC transport, steady state:

| Metric | Value |
|---|---|
| Frame interval (median) | 18.9 ms |
| `WorldLighting.HRC` (median) | 16.8 ms |
| HRC with `priorFaceIrradiance` gather disabled | 16.3 ms |
| Frame with the gather disabled | 18.5 ms |

The face-aware prior gather costs ~0.5 ms of the HRC pass (~3%), above the
0.12 ms run-to-run spread of repeated identical runs, and ~0.4 ms of frame time.

## Measured bottleneck (nsys 2026.5.1, TU104, GPU hardware counters)

Capture: `nsys launch` → `nsys start` after the ~26 s startup, so the window is
pure steady state; `-t vulkan --vulkan-gpu-workload=individual` with
`--gpu-metrics-set=tu10x-gfxt` (89 metrics) for the counter runs. Per-dispatch
GPU ranges are not available: `VULKAN_WORKLOAD` exposes only `vkQueueSubmit`.

| Steady state | HRC | RC |
|---|---:|---:|
| Median frame (present→present) | **23.57 ms** (42 fps) | **10.81 ms** (92 fps) |
| p95 frame | 29.96 ms | 20.4 ms |
| GPU busy per frame (SMs Active × frame) | 19.4 ms | 7.3 ms |
| GPU work-span coverage | 99.6 % | 98.8 % |
| Submissions per frame | 3.5 | 3.46 |

HRC counters (avg / p50 / p95): SM Throughput 46 / 59 / 70 %, ALU 38 / 44 / 66 %,
FMA 26 / 31 / 45 %, L2 20 / 18 / 49 %, DRAM read 20 / 13 / 54 % (≈89 GB/s avg),
DRAM write 11 / 12 / 20 %, issue 2.1 / 2.0 / 3.0 of 4 slots, resident warps
43 / 54 / 63 of 64, L2 hit 64 %. `CS Warp Can't Launch – Register Limited` is
non-zero in 77 % of samples (avg 22 %).

Per frame HRC records 200 dispatches, 248 draws and **203 pipeline barriers** on
one queue (104,942 barriers vs 103,252 dispatches over 516 frames); async compute
in flight is 0.2 %. The frame folds into a compute phase (0–7 ms, ALU 50 %+),
a streaming phase (8–15 ms, DRAM read 22→34 %), and a drain tail (16–22 ms, SM
19–23 %, resident warps 44→22).

Verdict: HRC is **GPU-throughput-bound by structural serialization** — a
continuous, nearly one-backend-barrier-per-dispatch chain — not by bandwidth
(DRAM 20 %), ALU (38 %), occupancy (43 of 64 warps resident), or CPU submission
(no Vulkan call blocks; process CPU ≈25 % of one core). The earlier "~8.3 ms"
expectation is not reproducible in this configuration: RC measures 10.8 ms and
HRC 23.6 ms. CPU descriptor churn (2,756 `vkUpdateDescriptorSets` per frame) and
Slang reflection during binding are jitter headroom, not the frame limiter.

Next steps, in order:

1. Nsight Compute handoff on the trace and down-sweep dispatches: achieved
   occupancy, registers/thread, stall reasons. The register-limited counter is a
   signal, not yet a per-kernel fact.
2. Collapse the dispatch/barrier chain: one dispatch per level (plane from
   workgroup ID) and a minimum-scope barrier per level instead of one full
   backend barrier per dispatch.
3. Move the cascade off the draw critical path (second queue) or amortize upper
   levels across frames; the drain tail already leaves SM 19–23 % idle while
   raster work runs.

## Round 2 after the bridge rule and barrier trim

Same capture method, scene-controlled flags (`--pacing=uncapped`,
`--throttle_unfocused=false`, 1280x720), repeated runs. Run-to-run spread on
frame time is +/-0.5 ms and on a counter average +/-1.5 points, so only larger
deltas are causal in this round.

| | HRC before | HRC round 2 | RC before | RC round 2 |
|---|---:|---:|---:|---:|
| Frame p50 | 23.57 ms | 20.24 ms | 10.81 ms | 7.41 ms |
| p95 | 29.96 ms | 27.18 ms | 20.4 ms | 9.71 ms |
| GPU busy / frame | 19.01 ms | 19.56 ms | 7.82 ms | 4.69 ms |
| Span coverage | 99.6 % | 99.5 % | 98.8 % | 98.9 % |
| Max inter-submission gap | 1.03 ms | 0.021 ms | 3.07 ms | 2.14 ms |

The cross-round frame drop is **scene-confounded**: RC, which touches neither
changed path, fell by the same amount, and the rendered scene differs (draws per
frame 248 -> 29). The scene-controlled gap is unchanged: HRC-RC was 12.76 ms
before and 12.83 ms after. The two clean causal results:

- **Bridge occlusion cost:** A/B on the staged shader (cache verified) is
  below 0.1 ms of frame time, with identical counters on the repeat run. The
  rule was later reverted on visual review (it over-darkened one-cell features)
  and the one-cell-wall leak is accepted for now; the measurement only records
  that the rule was free to evaluate.
- **Barrier trim:** the scalar chain drops from 26 explicit global barriers (24 stage barriers plus
  the caller's duplicate and the bridge's trailing one) to 12: source, all ten
  trace/upsample levels, draw and accumulate keep one; sky, the nine down levels,
  the filter and the bridge rely on state transitions.
  In that round SM-idle islands read 793 (408 ms) -> 1 (0.2 ms) and the maximum
  inter-submission gap 1.03 ms -> 0.021 ms, with GPU busy rising 19.01 ->
  19.56 ms/frame while the frame fell.

  **Correction (round 3):** that window had 29 draws per frame, a degenerate
  fixed scene. At 85-247 draws the SM-idle inventory scales with the draw count
  (0.24 ms/frame at 86 draws, 0.70-0.81 ms at 208-247), and the unchanged RC
  transport shows the same regression, so "bubbles eliminated" was a scene
  artefact rather than evidence about the barrier trim. The code-level 26 -> 12
  reduction stands; its frame effect is not established.

After this round the limiter is inside the dispatches, not between them: busiest
pipe 63.7 % at the median, issue 2.4 of 4, 60 of 64 warps resident, and
register-limited CS warp launches in 88 % of samples (24.9 average, 70 max).
Ranked next work: (1) Nsight Compute on the trace and down-sweep kernels to size
the register/occupancy problem, (2) cut per-thread register pressure or split the
trace kernels, (3) merge the three trace and three down levels to remove four of
the five remaining barriers and their ramp/tail pairs, (4) async placement of the
cascade against the drain valley. A scoped-barrier RHI seam is deprioritised to
at most 0.7 ms/frame by these measurements.

## Round 3: one pipeline per stage

Nsight Compute is not installed on this host, so the register count per kernel
cannot be read directly. The structural cause was visible in the source instead:
`hrcScalar` was one entry point with a runtime stage switch over source, trace,
up, sky, down, draw, accumulate and filter, so every dispatch inherited the
tracer's register allocation. The eight 4-Mi-thread draw and 1-Mi-thread filter
dispatches paid the tracer's footprint for work that only reads and blends.

Each stage is now its own entry point (`hrcSource`, `hrcTrace`, `hrcUpsweep`,
`hrcSky`, `hrcDown`, `hrcDrawCells`, `hrcAccumulate`, `hrcFilterCells`), linked as
a single-entry program with its own pipeline and root. The stage-specific leaf
functions replaced the `operation`-switched `hrcUp`/`hrcDown`, so the tracer is
no longer present in the other kernels' call graphs. Dispatch sizes, ordering,
binding sets and the barrier trim are unchanged.

Behaviour is bit-identical on the full-size test (field maximum 21.991148) and
`world_lighting_codec` passes. GPU measurement of the split is recorded by the
profiling round that follows this change; it cannot be separated from scene drift
beyond the +/-0.5 ms frame resolution.

Measured result:

- **Register limiter removed (attributable).** `CS Warp Can't Launch - Register
  Limited` went from 24.9 average / 88 % of samples non-zero to 8.4 and 6.4 /
  22 % and 19 %. On load-normalised samples (warps >= 30 resident) the average
  fell 28.3 -> 10.8 / 8.7. RC, whose encode path is untouched, stayed high
  (52-53 % non-zero), so the signal is transport-controlled.
- **No frame-time gain.** GPU busy per frame is unchanged (19.56 -> 19.75 / 19.26
  ms) and loaded-sample residency is unchanged (57.7 -> 56.0 / 57.1 warps of 64);
  issue moved 2.59 -> 2.15 / 2.34 inst/clk inside that round's own environment
  drift. The split removed a launch limiter without adding steady-state
  occupancy, which is consistent with it having blocked ramp/tail waves only.
- **No encoding regression.** Barriers 199.8 -> 199.8, descriptor updates
  2739.4 -> 2739.0, set allocations 148.4 -> 148.4, submits 3.5. Only
  `vkCmdBindPipeline` moved +7/frame, the per-stage binds that previously reused
  one already-bound program. No pipeline is created in the frame loop.
- **Attribution limit.** This round's scene was 7x heavier (draws 29 -> 208-215)
  and foreign GPU clients were resident (idle clocks 1245 MHz), so the measured
  +2-3 ms is environment, not the split; RC drifted the same way.

## Round 4: reference review (external architecture oracle)

An independent review compared the pilot with the repo's HRC author survey and
the engine RC baseline. Its quantification of the work explains the 12.8 ms gap
better than any launch or barrier effect:

- Level geometry halves probes in x only, keeps both y parities, and doubles
  angular resolution from 2 to 1024 cones per quadrant. `D+1` interval rays bound
  `D` cones, so four quadrants produce just under 44 Mi interval records at 12 B,
  about 528 MiB written per solve, plus ~320 MiB of 8 B radiance through the sky
  and nine down levels.
- Draw also traces: two short DDA segments per cell per quadrant (8.39 M segment
  calls) plus 4.19 M local half-cell integrations.
- The upper levels are not cheap: every level still writes ~4.19 M records.
- The four z planes are four angular domains in one dispatch, not redundant
  work.

Corrections it raised, accepted after checking the source:

- The SPD halo argument used the level-2 direction count. At level 9,
  `lateral = -512..511` and `lo = -256..256` parity rows, so a tile-local walk
  needs a far larger halo than stated. This strengthens, not weakens, the
  rejection of an SPD-style in-place pyramid.
- `hrcSegment` steps in quadrant space but passes a quadrant-space entry normal
  to `hrcIntegrate`, which uses it as a world neighbour offset and as the CH
  projection axis. Quadrants 1-3 therefore sample the prior field at the wrong
  neighbour and project onto the wrong axis. This is a real defect in the
  face-aware feedback and needs a rotated one-sided wall test.
- The bridge comment claiming a DC-only record is stale: it writes DC plus the
  first cosine/sine coefficients and reads the unfiltered quadrant planes, so the
  native filter cannot affect the CH that materials consume.

Recommended first change: per-stage and per-level GPU timestamps, extending the
existing fence-owned pair, so the next optimization targets the stage that
actually carries the gap. Then, in order: cache the sky cone integral per
(level, direction, quadrant, sky hour) - 4.19 M terminal calls resolve only 4,096
distinct values; specialize the native draw/trace segment families; fuse the
quadrant resolve around output ownership to avoid writing and re-reading four
12 B planes (48 MiB per pass); only then consider reducing record count.

## Round 5: stage and level timings

The timing pool now records one pair per stage and level and groups them into
nine panel rows. First measured split (sanitizer build; shares are the signal,
absolute values move 22-30 ms between runs):

| Stage | ms | share |
|---|---:|---:|
| source | 0.03 | - |
| trace L0+L1 | 2.46 | 11 % |
| upsweep L2-L9 | 8.34 | 37 % (79 % in a second run that read 17.51 ms) |
| sky | 0.89 | 4 % (measured with `sky_hour = -1`, i.e. black sky) |
| down L8-L0 | 5.82 | 26 % |
| draw | 4.17 | 19 % |
| accumulate | 0.16 | 1 % |
| filter | 0.10 | - |
| bridge | 0.39 | 2 % |

Per level: upsweep 0.92-1.39 ms and down 0.50-0.93 ms, flat, because every level
writes its full ~4.19 M interval records. The two sweeps are 63 % of the pass in
one run and 79 % in another (the upsweep sample moved 8.34 -> 17.51 ms), and the
draw DDA is 19 %, so the record volume rather than the native segment work is the
lever. The probe runs with black sky, so the 0.89 ms sky figure is not evidence
for caching analytic sky integrals, and the printed per-stage values are the last
sample rather than medians.

Refined recommendation from the architecture review: refresh the far levels
(L5-L9) every other accepted frame and keep L0-L4 current. A reuse frame skips
5.445 ms of upsweep, 0.892 ms of terminal sky and 2.653 ms of down L8-L5 in the
first capture: 8.99 ms gross, a 4.50 ms mean saving at N=2, at the cost of stale
far lighting between refreshes. Persist the L5 interval slice and the resolved R5
from the same accepted refresh, because down L4 needs both and the radiance
ping-pong overwrites R5. Alternative levers rank lower: top-7 trims 3.64 ms every
frame but cuts top reach from 1024 to 256 native cells, and a 12 -> 8 byte
interval saves ~176 MiB of logical writes with no defensible millisecond estimate
yet.

Also fixed in this round: `hrcSegment` passed a quadrant-space entry normal into
`hrcIntegrate`, which uses it as a world neighbour offset, so quadrants 1-3
sampled the prior field at the wrong neighbour. `hrcWorldDirection` rotates it
with the same matrix as `hrcWorld`.








## Review Focus

- **Timestamp units:** `DeviceInfo.timestampFrequency` is in Hz; the difference must be ticks × 1000 / Hz.
- **Frame definition:** a frame is several submissions (scene, post, surface/UI); taking only the newest submission reports the smallest pass.
- **Stale labels:** a label absent from a frame must not contribute its previous value forever; reset or age the per-label set at a frame boundary.
- **Asynchronous completion:** a resolved query belongs to a completed fence; a timing must never be attributed to a later frame.
- **Panel semantics:** “GPU frame” must be explicitly the sum of labelled frame submissions, not a debug-label span or CPU frame time.

---

### Task 1: Add the failing performance-widget contract

**Files:**
- Modify: `lib/engine/tests/app/App.PerformanceWidget.Tests.cpp`
- Modify: `lib/engine/app/ui/widgets/App.UI.Widgets.Performance.cppm`

**Interfaces:**
- Consumes: existing `PerformanceWidget::observeGpu(u64, float)`.
- Produces:
  ```cpp
  struct PerformanceWidget::GpuPassSample {
      std::string m_label;
      float m_milliseconds{};
  };
  void observeGpuPasses(u64 submission, std::span<const GpuPassSample> passes);
  std::span<const GpuPassSample> gpuPasses() const noexcept;
  ```

- [ ] **Step 1: Write the failing test**

```cpp
PPR_UNIT_TEST (gpu_passes_replace_by_label_and_preserve_frame_order) {
    ui::PerformanceWidget widget;
    const std::array<ui::PerformanceWidget::GpuPassSample, 2u> first{{
        {"scene.stage", 4.0f}, {"surface", 0.2f}}};
    widget.observeGpuPasses(1u, first);
    PPR_TEST_ASSERT(widget.gpuPasses().size() == 2u);
    PPR_TEST_ASSERT(widget.gpuPasses()[0].m_label == "scene.stage");

    const std::array<ui::PerformanceWidget::GpuPassSample, 2u> second{{
        {"scene.stage", 5.0f}, {"surface", 0.3f}}};
    widget.observeGpuPasses(2u, second);
    PPR_TEST_ASSERT(widget.gpuPasses().size() == 2u);
    PPR_TEST_ASSERT(widget.gpuPasses()[0].m_milliseconds == 5.0f);
    PPR_TEST_ASSERT(widget.gpuPasses()[1].m_milliseconds == 0.3f);
}
```

- [ ] **Step 2: Run it to verify it fails**

Run: `./engine.tests.app --run-test app/performance_widget/gpu_passes_replace_by_label_and_preserve_frame_order --loop 1`
Expected: FAIL to compile (`GpuPassSample`/`observeGpuPasses` absent).

- [ ] **Step 3: Add the sample type and storage**

Add a fixed-capacity array (8 entries), a count, and `observeGpuPasses` that replaces by label and ignores submissions `<= m_gpu_submission`. Return a span over the live entries.

- [ ] **Step 4: Run the test**

Run the same command.
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add lib/engine/tests/app/App.PerformanceWidget.Tests.cpp \
        lib/engine/app/ui/widgets/App.UI.Widgets.Performance.cppm \
        lib/engine/app/ui/widgets/App.UI.Widgets.Performance.cpp
git commit -m "ui: expose labelled GPU pass timings"
```

### Task 2: Finish labelled renderer timings and frame result plumbing

**Files:**
- Modify: `lib/engine/app/renderer/App.Renderer.cppm`
- Modify: `lib/engine/app/renderer/App.Renderer.cpp`
- Modify: `lib/engine/app/frame/App.Frame.RenderLane.cppm`
- Modify: `lib/engine/app/App.Application.Editor.cpp`
- Modify: `game/Game.Application.cpp`

**Interfaces:**
- Consumes: `GpuFrameTiming { submission, milliseconds, surface_frame, label }`.
- Produces:
  ```cpp
  std::span<const GpuFrameTiming> Renderer::gpuPassTimings() const noexcept;
  // RenderFrameResult
  std::array<GpuFrameTiming, 8u> m_gpu_pass_timings{};
  u32 m_gpu_pass_count{};
  ```

- [ ] **Step 1: Complete the renderer label path**

`beginGpuTiming_(encoder, surface_frame, description)` stores the `string_literal` in `m_gpu_query_labels[slot]`; `collectGpuTimings_` constructs the timing with that label and updates the per-label latest array. Reset the label array/count on renderer initialize and shutdown.

- [ ] **Step 2: Carry the pass list to the client**

In the editor's result `PPR_DEFER`, copy `renderer.gpuPassTimings()` into `RenderFrameResult::m_gpu_pass_timings` and set the count. Keep `m_gpu_timing` as the frame-total value.

- [ ] **Step 3: Compute the frame total**

In `Game.Application::onRenderResult`, sum the pass timings, call `observeGpuPasses(max_submission, passes)` and `observeGpu(max_submission, total_ms)`. If no pass list exists, keep the existing single-timing fallback. Remove the temporary `GPU frame timing` log and renderer `GPU timing calibration` log.

- [ ] **Step 4: Display the breakdown**

In `App.UI.Widgets.Performance.cpp`, under the GPU frame graph, add a compact table: label and milliseconds for each `gpuPasses()` entry. Keep the existing graph and statistics. Do not add labels from CPU observations.

- [ ] **Step 5: Build and validate**

Run:
```bash
cmake --build --preset clang-dev --target app.game engine.tests.app game.tests --parallel 8
ctest --test-dir out/build/clang-dev --output-on-failure -R '^engine[.]tests[.]app[.]performance_widget$'
ctest --test-dir out/build/clang-dev --output-on-failure -R '^game[.]tests$'
```
Expected: build 0; performance widget group passes; game.tests passes.

Capture a 20–30 s HRC run and verify the panel's GPU frame equals the labelled sum, and that `scene.stage` is the dominant label. Record the labels and values in the commit message or artifact log.

- [ ] **Step 6: Commit**

```bash
git add lib/engine/app/renderer/App.Renderer.cppm lib/engine/app/renderer/App.Renderer.cpp \
        lib/engine/app/frame/App.Frame.RenderLane.cppm lib/engine/app/App.Application.Editor.cpp \
        game/Game.Application.cpp lib/engine/app/ui/widgets/App.UI.Widgets.Performance.cpp
git commit -m "renderer: report labelled GPU frame and pass timings"
```

## Round 6: level-6 upsweep microbenchmark

Three kernels share the production level-6 geometry (8 probes x 1024 rows x 129
interval directions, four quadrant planes), median of nine dispatches after two
warmups, sanitizer build:

| Kernel | ms | vs stream |
|---|---:|---:|
| `benchStream` (one 12 B load, one 12 B store) | 0.323 | 1.00 |
| `benchGather` (paired two/four-child read, raw 12 B store) | 0.328 | 1.02 |
| `benchTagged` (same gather through decode/compose/blend/encode) | 0.748 | 2.28 |

The paired gather costs the same as a plain stream, while the interval codec more
than doubles the kernel. At this level the sweep cost is encode/decode and
composition, not store bandwidth or gather latency. The gather uses mip-like
child addresses rather than the production sheared offsets, so it bounds the
read-pattern cost rather than reproducing it.

Follow-up with the kernels interleaved round by round (9 rounds, medians,
repeatable across runs):

| Kernel | ms | ratio |
|---|---:|---:|
| stream | 0.327 | 1.00 |
| gather | 0.333 | 1.02 |
| tagged (generic blend) | 0.744 | 2.27 |
| tagged with fixed 0.5 blend | 0.748 | 1.00 vs tagged |
| tagged with trusted encode/decode | 0.679 | 0.91 vs tagged |

The generic blend validation is free; the specialized blend is kept because it
is simpler, not because it is faster. Skipping the encode clamps and the decode
category check saves about 9-10 %, at the cost of the per-record safety net.
The remaining 2.2x over the gather is the pack/unpack and composition itself,
so further codec micro-optimisation has a ceiling near 10 % of a level.

Distance-coding variant added to the same interleaved benchmark: storing `t`
directly (o = 1 - t) instead of the `min(t, o)` plus tag coding runs at 0.72-0.74x
the tagged kernel, repeatable. So of the 0.74 ms level: about 0.33 is the raw
load/store substrate, about 0.22 is half pack/unpack and composition, about 0.19
is the min/tag distance coding, and about 0.07 is the validation clamps.

Format analysis:

- Bytes and loads are not the cost: a plain 12-byte stream and the paired gather
  cost the same, so an 8-byte layout saves a substrate that is not limiting.
- An 8-byte layout needs RGB9E5 radiance plus 10-bit minifloat distances. RGB9E5
  needs a shared exponent, which adds ALU to an ALU-bound codec, and a 5-bit
  mantissa on the stored distance would cost ~3 % relative on transmittance.
- The existing min/tag coding buys relative precision for `t` in the strong
  extinction regime, but the absolute error is what multiplies far radiance.
  Composing 1024 weak cells gives 5e-5 relative error for both codings; at
  x = 7 per cell over 4 cells, direct-o is 31 % relative on a transmittance of
  6.9e-13, i.e. an absolute radiance error below 2e-8 even for L = 65504.

Conclusion: the 12-byte size is not the problem, but the min/tag distance coding
is a real 26 % of the codec. Replacing it with direct-o is defensible on
absolute-radiance evidence, at the cost of a codec-contract change (reference
words, fixtures and validity rules). An 8-byte format is not supported by the
measurements.

## Round 7: direct-o distance coding rejected by the fidelity gate

The direct-o coding was implemented (store the opacity, derive t = 1 - o) and
the codec suite rejected it, so it is reverted.

`gpu_tagged_paths_meet_stage_and_analytic_gates` fails on the bright path: a
front with t = 1.83e-4 (o = 0.99982) rounds the stored opacity to exactly 1.0 in
half, so the reconstructed transmittance becomes 0 and the 256-radiance source
behind it is extinguished completely. Measured error: T 1.83e-4 -> 0 and
radiance 0.0234 -> 0 against a 0.01 absolute gate. The min/tag coding exists
precisely to keep relative precision in both regimes (it stores the smaller of t
and o), and 16 bits cannot express both regimes without it.

Consequence: the 26 % distance-coding cost is the price of that precision, not
an implementation defect. With the format ruled out, the remaining levers are
the far-level reuse (~4.5 ms mean) and, at a much smaller scale, the ~10 %
validation clamps.

## Round 8: cache versus quadrant rotation (architecture review)

Decision: implement the N=2 far-level cache first; reject quadrant rotation.

- **Quadrant rotation is rejected.** The four planes are rotated directional
  sectors. `hrcAccumulate` can sum mixed ages, but the bridge's cosine and sine
  terms subtract opposing planes, so a mixture of ages can point the material
  lobe in a direction that was never present. Its ideal saving is larger
  (~16.3 ms for one quadrant, ~10.8 ms for a pair) but the artifact is worse than
  a coherent one-update far hold, and it affects near lighting too.
- **Cache visual behaviour.** A world-anchored far field produces no
  camera-motion trail; the worst case is a moving bright emitter leaving a held
  far patch for one update, and edits or sky-hour changes must force a refresh.
  One-cell walls are unchanged because the cache adds no spatial blur and the
  existing 2x2 bridge averaging remains.
- **One temporal design, two responsibilities.** The transport cache persists
  only the matched L5 intervals and resolved R5 needed by down L4, with 100 %
  replacement on refresh and 100 % hold on reuse (no per-level EMA), keyed to
  the accepted solve, world and closure, and forced fresh on cold start, world
  or transport change, closure change and topology edits. Rejected attempts
  advance neither cadence nor jitter phase. Jitter and the 512-square bridge
  history stay a separate presentation-quality change, with the seed phase held
  across a refresh/reuse pair because a reuse frame is not a second independent
  far sample; the raw accepted CH remains the face-feedback input and the
  smoothed CH is presentation output only.
- **Deciding test.** A phase-locked N=1/N=2 replay that pans past a bright moving
  emitter and closes a one-cell door on the reuse update, with a distant
  directionally shaded receiver visible. Ship only if the fidelity gates pass,
  the receiver shows no objectionable held light or lobe jump, and the saved GPU
  time improves delivered pacing.

### Revision after the dynamic-scene objection

The coordinator rejected the cache on the ground that a physics-driven scene
forces a refresh nearly every accepted update, making the cache today's solve
plus bookkeeping and invalidation. The review accepted that and revised the
ranking for this workload:

1. opposite-pair alternation (N=2);
2. fixed-cadence far-band hold, only if pair artifacts fail;
3. single-quadrant rotation (N=4);
4. spatial tiles last.

A far-band *fade* is not a scheduler: holding saves work, blending does not
refresh visibility, and fading stored radiance toward black biases a static
scene. Adaptive refresh reintroduces the invalidation problem.

Expected saving: ~10.8 ms of the measured 21.69 ms directional work, an ideal
GPU figure, not a promised frame-time gain; the dispatch count barely changes
(selected dispatches carry two z planes instead of four).

Player-visible behaviour of the pair schedule: update planes (0,2) together and
(1,3) together. Each opposing subtraction then represents a real axis at one
instant, but the bridge combines an x-axis from one update with a y-axis from
another. DC is the current pair's sum plus the old pair's sum (not a 50/50 blend
of complete frames), so a bright emitter concentrated in one sector can hold and
then jump, and a source crossing between pairs can briefly brighten or dim. On a
glossy or normal-mapped receiver, diagonal motion can expose a one-update kink
in the lobe; a closing door can leave a false diagonal highlight or a sliver on
the dark side. The native filter does not repair it because the bridge reads the
planes directly. This is still preferable to N=4, which mixes ages inside the
opposing subtractions too.

Implementation order:

1. Keep N=1 as the control, disable jitter/history, seed all four planes on cold
   start or world/transport replacement.
2. Solve two sectors across every directional stage, preserve the opposite
   accepted draw planes, publish all four atomically after acceptance.
3. Ordinary particle motion and door edits do not force a full solve; their
   one-update error is what the test judges.
4. A rejected attempt must neither overwrite accepted planes nor advance the
   schedule.
5. Only after the test passes: one coherent seed-jitter phase per two-update
   cycle, shared by both pair solves; persistent planes stay raw; face-aware
   multibounce reads the raw accepted CH, never display history.
6. Presentation smoothing, if still needed, applies only to the published
   display CH and is change-rejected.

Decision test: a bright emitter moving diagonally past a one-cell door onto a
directionally shaded receiver, closing the door immediately after the pair
carrying the strongest light updated. Compare N=1 and N=2 by accepted update;
record the four raw quadrant fluences, bridge DC/cosine/sine, dark-side and
highlight crops, and GPU pair-stage plus presented-frame p50/p95. Pass only if
the fidelity gates hold, the stale direct component clears on its next scheduled
update with feedback off, the feedback-on replay shows no objectionable false
highlight or brightness pulse, and frame time improves without a p95 regression.

### Gated single-quadrant publish: assessed, not adopted

Proposal: solve one quadrant per accepted update (25 % work) but publish an
opposite pair only once both sides exist, so a publish happens every two updates
and each axis refreshes every four. Assessment:

- Atomic publication prevents a half-written pair but does not make the two
  samples simultaneous. The opposing subtraction becomes `Q0(t-1) - Q2(t)`, a
  lighting state the scene never had: an emitter crossing between the sectors can
  cancel the lobe while boosting DC, or briefly miss both.
- A door closing between the two solves can publish a pre-close lit sector beside
  a post-close dark one, and that pair is not replaced for four accepted
  updates. Pair alternation replaces both sides within two.
- Publish stepping: sector ages are 0,1,2,3 at publication and 1,2,3,4 on the
  following hold, so the lighting pattern changes at half the accepted cadence
  while geometry keeps moving.
- A coherent 25 % variant exists: latch an immutable transport-input snapshot
  (optics, emission, sky, raw prior CH) for two solves and compute both sides
  from it. It makes the subtraction exact for an older snapshot but retains the
  publish stepping and the door delay, and costs a retained input version.

Final ranking for a physics-driven scene: opposite-pair alternation (~10.8 ms
ideal) first; fixed N=2 far-band hold (~4.5 ms) if near-field directional
response fails; gated single quadrant (~16.3 ms) only if the extra saving
materially improves delivered pacing without a visible pulse or post-close
highlight. Decision test: bright emitter crossing opposing sectors with a
one-cell door closing between the two solves, glossy receiver, all three
schedules against full rate; judge worst pulse and time to darkness in
milliseconds.

## Round 9: opposite-pair time slicing implemented

The pass now solves one opposite quadrant pair per accepted attempt after a full
seeding solve:

- `ProjectionResources::m_hrc_pair` selects pair (0,2) or (1,3);
  `m_hrc_pair_cold` keeps the first accepted solve of a world/transport full so
  all four planes exist before alternating.
- The stage frame grows to 64 bytes with `m_quadrant_base` and
  `m_quadrant_stride`; batched quadrant selection is `base + stride * tid.z`, so
  a full solve is 0/1 with four planes and a pair is 0 or 1 with stride 2 and two
  planes. Non-batched reduced harnesses keep using `m_quadrant`.
- The cadence advances only in the accepted submission path; a new world
  generation resets it to a full solve, and rejected (unsubmitted) attempts never
  reach it.
- Accumulate, filter, bridge and the published scalar field still run every
  attempt and read all four planes, so the display always sees a complete field;
  the inactive pair keeps its previously published planes.

Measured on the full-size timing probe (sanitizer build, last sample):

| | full solve (round 5) | pair solve |
|---|---:|---:|
| total | 22.37 ms | 16.43 ms |
| trace | 2.46 | 1.71 |
| upsweep | 8.34 | 5.24 |
| sky | 0.89 | 0.17 |
| down | 5.82 | 4.35 |
| draw | 4.17 | 2.00 |
| accumulate | 0.16 | 2.60 |

The directional stages fall by 25-40 %, not 50 %, and `accumulate` grows because
two of its four planes now come from the previous accepted update instead of the
just-written draw. Net saving on that sample is ~6 ms (27 %), not the 10.8 ms
ideal. The visual gate (moving emitter crossing sectors, one-cell door closing on
the inactive pair, glossy receiver) is still required before shipping.

## Round 10: directional representation (bins versus circular harmonics)

The published field is **2D circular harmonics**, not spherical: 9 coefficients
are DC plus four cosine/sine pairs. `hrcBridgeCH` writes the mean and the first
harmonic (`Q0-Q2`, `Q1-Q3`) and leaves six coefficients zero; materials
interpolate and evaluate those coefficients, and `priorFaceIrradiance` projects
the first harmonic onto a face normal.

Assessment of a per-sector bin representation:

- Bins remove the **signed subtraction**: each sector's fluence is stored
  directly and shading integrates a nonnegative kernel (diffuse by normal,
  specular by reflection and roughness), so increasing one bin cannot darken a
  receiver through cancellation. That is the real gain.
- Bins do **not** make four differently aged sectors describe one instant. A
  bright emitter crossing a boundary can be present in both bins or in neither,
  depending on update order, and a closed door can leave a stale glossy
  highlight. Smooth angular interpolation is not smooth temporal motion.
- Converting bins back into the same circular-harmonic coefficients at the
  material fixes nothing; the linear projection would simply move from producer
  to consumer.

Best candidate: four **world-aligned 90-degree sectors** per probe (16 bytes per
probe, 4 MiB per 512-square field against the current 32-byte, 8 MiB
`PackedCH`). Both staggered parities contribute to the same sector; the
quadrant-to-world rotation is applied once. Unaligned 4/6/8-bin sets need
conservative redistribution, a per-probe cube map invents elevation the cascade
does not have, and hemisphere pairs reintroduce a subtraction if an axis moment
is derived from them.

Scope: HRC only. Replace the bridge output with four averaged sector values,
bilinearly sample corresponding bins across probes, define `angularMean` as
`sum Q / 2pi`, and use the same normalized diffuse-sector integral for raw
accepted face feedback. Keep the averaged 2x2 rule and leave RC's
`fineReconstructProbe`/`chFinish` untouched; `grid_tiles.slang` is a CH consumer,
not the fit site. Keep the existing signed-CH tests for RC and add bin checks for
uniform-sky normalization, four rotated one-sector responses and sealed-wall
feedback.

Ranking: keep the implemented pair/CH path first (measured ~6 ms net saving);
bins second (the ~16.3 ms figure is ideal directional work avoided versus full
rate, not a measured net gain). The deciding experiment is a three-arm
comparison - pair/CH, pair/bins, single/bins - moving a bright emitter
diagonally across a sector boundary and closing a one-cell door onto a glossy
receiver, recording sector ages, receiver brightness and highlight direction,
dark-side decay and presented p50/p95.

## Round 11: one quadrant per accepted frame

The coordinator chose to keep the circular-harmonic field and the existing
bridge but update exactly **one quadrant per accepted frame** (0 -> 1 -> 2 -> 3),
to see the visual result and the gain before investing in a bin representation.

Implementation: the first accepted solve of a world/transport is still full so
all four planes are seeded; afterwards `directional_planes = 1` and the stage
frame selects the rotating quadrant through `m_quadrant_base`. Accumulate,
filter, bridge and the published scalar field run every attempt over all four
planes.

Measured on `clang-rel` with a temporary stderr probe (medians over the run):

| Stage | single quadrant |
|---|---:|
| total | **5.81 ms** |
| source | 0.05 |
| trace | 0.56 |
| upsweep | 2.07 |
| sky | 0.07 |
| down | 1.41 |
| draw | 0.72 |
| accumulate | 0.16 |
| filter | 0.10 |
| bridge | 0.17 |

The delivered app-loop frame interval in the same run was p50 **9.27 ms**
(p90 17.06), against ~18.9 ms for the full solve in an earlier rel run. The HRC
GPU work falls from ~19.5 ms to 5.8 ms, so the pass stops being the frame
limiter and the frame roughly halves.

Risk is now entirely visual and larger than for the pair schedule: three of the
four planes are stale on every update, and the bridge subtracts opposing planes,
so the lobe can invert while sectors move. The diagonal-emitter and one-cell-door
replay is mandatory before this is accepted.

## Round 12: sweep micro-optimisations measured

Two candidates from the sweep list were implemented and measured on `clang-rel`
with the stage probe (medians; single quadrant per accepted frame, baseline
total 5.81 ms, upsweep 2.07, down 1.41, draw 0.72):

| Variant | total | upsweep | down | draw |
|---|---:|---:|---:|---:|
| baseline | 5.81 | 2.07 | 1.41 | 0.72 |
| trusted codec, 64-thread groups | 5.76 | **1.73** | 1.38 | 0.79 |
| trusted codec, 128-thread groups | 5.92 | 1.89 | 1.35 | 0.80 |

The trusted pyramid-internal encode/decode removes ~16 % of the upsweep
(~0.34 ms) at the cost of the per-record validity branches, which remain on the
trace and scene-facing writes. 128-thread groups made the draw stage worse
(+11 %) and the total slightly worse, so the workgroup size stays at 64.

Two further candidates from the same list were rejected on mechanism:

- **Direction-pair reuse in the upsweep is small.** Even and odd directions do
  not share a pair value: `hrcPair` differs in its second operand (`lower` vs
  `lower+1`). They share only the first `hrcLoadT`, so the saving is one of six
  child decodes per direction pair (~17 % of decode work), not half the gathers.
- **Upper-radiance reuse in the down sweep has no same-thread reuse**: each side
  reads a different `hrcLoadT`/`hrcLoadR`. Cross-thread reuse needs a
  row-major group mapping and a y-band of shared memory whose width grows with
  the direction count, so it is a mapping redesign rather than a local change.

The remaining sweep lever is time slicing the far levels (~0.5-0.7 ms) or
reducing the level count, not micro-optimising the per-record codec further.

## Round 15: HRC default and the organised next tasks

HRC (the scalar pilot) is now the default cold-world transport in both the pass
frame and the game light settings; RC stays selectable as the comparison arm.
`game.tests` pass with the new default.

The review organised the remaining work:

| Order | Task | Control and acceptance |
|---|---|---|
| 0 | Finish the default change and freeze a clang-rel replay (camera path, sky, exposure, particle seed, accepted-update sequence). | HRC/CH + bilinear + zero offset is the causal baseline; RC is a visual reference only. |
| 1 | Publish and consume four RGB9E5 bins for HRC (16-byte record, per-bin independent exponents), replacing the HRC CH allocation. Keep bilinear and zero offset. | HRC/CH vs HRC/bins on the same replay; fidelity gates plus a profiling band of 16 B/record and an 8 MiB pair; reject a repeatable p50/p95 regression outside the A/A band. |
| 2 | Diagnostic display-lookup offset in the visible material and background (`p = (world + offset) * 0.5 - 0.5`), seven-phase, amplitude 0.25/0.5/1.0 cell. | Offset 0 vs each amplitude at matched phases; ship only for a straighter contour at equal or narrower 10-90 % edge width without flicker or trails; restore zero afterwards. |
| 3 | IQ fractional-coordinate smoothing `s = f*f*(3-2f)` in the same sampler, same four taps. | Bins/bilinear vs bins/smooth at zero offset; ship only if contour error improves without widening the edge or dimming a thin feature. |

The review warns that only the bridge's output write halves; the bridge read and
the background mean do not, so the change is argued on allocation and material
read reduction, not on a claimed 2x device-bandwidth win.

## Round 16: HRC consumers read the four bins

Materials (`sampleFineCH`), the background mean and `priorFaceIrradiance` now
read the four RGB9E5 bins when the HRC transport publishes them. The material
and background branches are selected by `GridFrame::m_lighting_bins`; the HRC
pass binds `g_hrc_fine_bins` to the accepted bins for face feedback. The CH
record is still written and bound, so the two representations can be compared
without a second code path; removing it follows the profiling arm.

The bins project to the existing DC + first-harmonic contract inside the
consumer, so the material response is unchanged while the published read
halves from 32 to 16 bytes per probe tap. The background mean reads four bin
words where the CH path read one DC word, which the review already flagged as a
background-side regression; the profile must decide the net.

## Round 17: engine probe capture

`hrc_probe_representation_capture` runs one HRC submission on a scene with an
emissive cell and reads the published representation at the probe covering it:
four RGB9E5 sector bins plus the CH record. First capture:

bins = [(0.785,0.393,0.197), (0.785,0.393,0.197), (1.965,0.980,0.492),
        (1.965,0.980,0.492)]
ch_dc = (2.195,1.094,0.547)  ch_c1 = (-0.665,-0.330,-0.167)  ch_s1 = same as c1

Cross-check: sum(bins)/(2pi) = (0.875,0.4375,0.21875); x kInvY0 = 2.193, which
matches ch_dc, and (q0-q2)*kInvSqrtPi = -0.665 matches c1. The equal c1/s1 and
the pairwise equal bins come from the scene's diagonal symmetry, not an error.

Stage 2 of the decisive experiment still needs the dense/native directional
evidence: retain one radiance level (for example L6, 129 directions per
quadrant) in a diagnostic buffer during the down-sweep, split the draw's two
cone contributions into eight sectors, and fit CH4 and the adaptive two-lobe
mixture from each input offline.

## Round 18: eight-sector split captured

`hrcDraw` now returns its two cone contributions separately, and the draw writes
eight native sector planes (four quadrants x two sides) when the diagnostic gate
is set. A new `hrcOctantBins` entry averages 2x2 cells per sector and publishes
eight RGB9E5 words per 512-square probe. The probe capture reads them.

Same probe as round 17:
octants = (0.393,0.196,0.099) x4, (0.785,0.393,0.197), (1.180,0.590,0.293) x2,
(0.785,0.393,0.197); quadrant sums s0+s1 = 0.785 and s4+s5 = 1.965 reproduce the
four-bin field exactly, which validates the split.

Costs while the diagnostic is enabled: 96 MiB of sector planes, doubled draw
writes, and one extra 512-square dispatch. It is a capture path, not the
production representation. The remaining stage-2 piece is the dense native
evidence: retain one radiance level (for example L6, 129 directions per
quadrant) in a diagnostic buffer during the down-sweep so the offline fit can
compare dense observations against the eight sector means.

## Round 19: dense level-6 radiance captured

The down-sweep retains level-6 radiance for the active quadrant in a diagnostic
buffer (four quadrants x 8 x 1024 x 128 records, 8 B each, 33.6 MiB) when the
capture gate is set. The probe capture reads the 128 directions of the L6 probe
containing the emitter, decoded to RGB.

Captured at the same probe (cell 512,512 -> L6 probe x=4, y=256, parity 0), the
first directions read about (0.0157, 0.0079, 0.0039) rising smoothly to
(0.0173, 0.0086, 0.0043) - the emitter's angular profile at the dense sample,
against the eight sector means captured in round 18.

The decisive inputs now all exist in one test run: four bins, eight sectors,
dense L6 directions and the CH record. The offline experiment can fit CH4 and
the two-lobe mixture from each input and compare highlight angle, peak and width
across normal and roughness sweeps.

Diagnostic costs while enabled: 96 MiB of sector planes, 33.6 MiB of L6
radiance, doubled draw writes, one extra 512-square dispatch and the down-sweep
capture store.

## Round 20: synthesis and next development cycle

Evidence corrections accepted:

- Stage medians (0.05+0.56+1.73+0.07+1.38+0.79+0.16+0.10+0.17) sum to 5.01 ms,
  not the 5.76 total quoted earlier; a sum of medians is not a median of totals.
  Neither figure supports calling the HRC chain 0.5-0.7 ms of the delivered
  frame without matched captures and a stated boundary definition.
- The bins-vs-CH profile was an A/A; it is a repeatability observation, not
  timing-neutrality evidence. Material bytes are 64 vs 128 per four-tap lookup,
  not per tap; the background's +48 bytes is useful payload, not measured DRAM.
  Dual publication adds storage and writes with no demonstrated saving.
- The engine capture's reference is the eight-sector piecewise-constant field,
  not the incoming light at the receiver. Relative to it, eight-to-CH4 cuts the
  FWHM error from 73.4 to 27.8 degrees and the sweep error from 8.37 to 2.61
  percent, both peaking at 225 degrees. The mixture's peak is +30 percent, not
  +15. The emitter sat on the probe footprint; this was not a tracking test.
  L6 served only to verify cone-width normalisation.

Next cycle:

1A (priority) - qualify the bridge on three arms with the same 32-byte CH
   output and evaluator: current four-quadrant DC+first-harmonic, four to CH4
   by analytic sector projection, and eight to CH4. Move an emitter around a
   fixed receiver at 5-85 degrees, acquire a dense full-circle near-traced
   reference over the same 2x2 footprint, compare same-time first and then under
   the production schedule; measure highlight angle/height/FWHM over roughness,
   diffuse response and boundary pulses; verify the arm by shader hash and
   readback; profile on matched replays.
1B (parallel) - locate the staircase before changing the filter: freeze an
   oblique shadow on a flat receiver and compare the native quadrant sum, the
   bilinear bridge DC and the material shading before screen history, with
   contour deviation and 10-90 percent width. Only if the native field is
   cleaner should a native DC/detail correction be tested; IQ smooth weights are
   a cheap independent A/B.
2 - validate the winning bridge under the single-quadrant schedule with a moving
   emitter and a door closing after its sector update.
3 - separate RC retirement from CH retirement. If eight-to-CH4 wins, CH is the
   publication contract and deleting it is not a cleanup step.

Eight-to-CH4 needs no extra persistent field; it replaces the bridge output at
the same CH stride. Its distinctive cost is retaining the two native cone
contributions across quadrant visits. It is worth testing, not yet shipping.

## Round 21: staircase located at the bridge

`hrc_shadow_edge_transect` freezes a wall shadow on a receiver line and compares
the filtered native field with the bridge DC reconstructed bilinearly (the
material's lookup). Window x=512..520 across a one-cell wall at x=515:

- native: 0.312, 0.282, 0.312, 0, 0, ... - a hard one-cell cliff at the wall.
- bridge DC: 0.052, 0.044, 0.030, 0.017, 0.0056, 0, ... - a four-cell decay.

Measured edge width: native 0 cells, bridge 4 cells; the lit-side level is about
six times lower in the bridge field. The staircase is therefore a bridge and
reconstruction artifact (2x2 averaging plus bilinear DC lookup), not a native
transport artifact. The native field is the cleaner reference, which points to a
native DC/detail correction or a higher-resolution publication rather than a
different interpolation filter.

## Round 22: material-aware reconstruction against the 512 field

Native resolution is out of scope, so the reconstruction was fixed instead: a
bilinear tap is rejected when its 2x2 probe block contains a cell of a
different nonempty material (the receiver's side of a wall), and the remaining
weights are renormalised. The same rule runs in the CH and bin paths; the
categorical material call passes the receiver's resolved material.

Same transect (x = 512..520, wall at 515):

| | native | bilinear bridge | material-aware bridge |
|---|---:|---:|---:|
| edge width | 0 cells | 4 cells | **1 cell** |

The bridge profile becomes 0.052, 0.051, 0.051, 0.017, 0 - a one-cell drop
instead of a four-cell decay. The absolute lit-side level remains lower than
the native scalar because the native field is a cone-integrated scalar while the
bridge DC is an angular mean; that difference is a scale convention, not a
filter defect.

Cost: four resolved-cell reads per tap (16 per material sample) plus branches.
The rule uses the material identity as the occupancy proxy; a receiver whose own
material matches a wall, and material-transition edges, need their own test
before this is accepted. The full-size tests do not exercise the material
shader, so this needs a real-scene profile and visual check.

## Round 23: arm 1 shipped, experiment paths deleted

The paired profile decided it: arm 1 (eight draw sectors to order-4 CH) stays.
Frame p50 +0.105 ms mean over six order-balanced pairs (SD 0.50, inside the A/A
and scene drift), GPU busy +0.19 ms/frame, and a repeatable DRAM-read increase
of +2.23 points average / +14.2 points p95 (about +100 MB/frame of uncached
sector reads). The work is view-independent because the bridge walks the whole
probe grid; only a DRAM-saturated scene could cost more.

Deleted with this decision: the four-quadrant bridge arm and its selector, the
four RGB9E5 bin publication and every consumer branch, the octant-bins
diagnostic entry and field, the level-6 capture buffer and writes, the
representation/sweep capture tests and their accessors, the lighting-bins frame
flag, and the four-bin test expectations.

Kept: the eight draw-sector planes (now production: the draw writes them, the
bridge reads them), the packed CH accepted/candidate pair, the trusted interval
paths, the single-quadrant schedule, stage timestamps and the timing probe, the
occupancy-aware reconstruction (still unprofiled, pending its own decision), and
RC with its cascade/fine/CH responsibilities and tests.

## Round 24: translucent particle forms (solid debris)

The black shadow lumps left after digging were solid particles entering the
tracer as opaque walls. All particles now behave as translucent absorbing
media; a material may keep an opaque terrain form and publish a different form
for the particle it becomes.

Content shape:

- A particle-representation material with an opaque transport is rewritten in
  place: `alpha_mode = "blend"`, tint alpha capped at 192, transport
  `absorbing` with the derived sigma.
- A diggable terrain material keeps its opaque terrain appearance and gains
  `[appearance.particle_optics]` (`opacity`, `sigma_r/g/b_per_m`). The group is
  valid only on a diggable terrain row; the published row carries the
  `kGridSurfaceParticleForm` surface bit, and only a particle-owned cell
  substitutes it.

One-shot derivation (`scripts/Migrate-ParticleOptics.py`, stdlib only,
dry-run by default): alpha-weighted linear Rec.709 luminance `Y` and mean
alpha `a` of the stylized albedo; substituted tint `a_p = min(a, 192/255)`;
`T = 1 - a_p a (0.10 + 0.20 (1 - Y))`; `sigma = -ln(T) / (1/3 m)`. This is a
neutral art rule (77-92% transmission per nominal cell, darker albedo slightly
more), not measured optics. Applied to 7 particle rows and 54 diggable terrain
rows. Existing authored absorbing forms (water, brine, ice, steam, ...) and
vacuum gases are untouched.

Runtime:

- `GridTerrainVisual` grows to 112 bytes with `m_particle_opacity` and
  `m_particle_sigma_per_m[3]`; the shader mirrors, `MaterialColor` carrier
  stride, static asserts and the reflected-layout tests move together.
- `hcOptics` selects the particle form from the committed `g_best_row` and
  treats a particle-owned cell as occupied matter whose absorbing form
  integrates extinction. `resolvedCellOccupied` keeps the binary visibility
  map's receive-only contract (that caller passes `particleOwned = false`).
- Presentation selects the same particle form once per particle entry: tint
  alpha is substituted (not multiplied), the row becomes optical and the
  particle class/vertex filter admits it to the optical draw.

The generated stylized textures were copied into `worldgen/default` (the
stylized tree is temporary); the migration targets the shipped default pack.

Deferred follow-up: unify solid and liquid particle surface boundary
reconstruction. That is a heavier change, to be planned by oracle and
implemented by gpt6.2-sol at high effort; flash retains the default sublane.

Validation of Round 24 (focused): `engine.tests.app.world_lighting_{backend,
projection,trace,cascade,fine,material,codec}`, their `_gpu_validation`
entries, `functional_cpu`, `frame_stages`, `game.tests`, `game.tests.lighting_lab`
and `game.tests.checkpoint_cpu` all pass (18/18, then the GridPass/lighting-lab
subset after the staged-visual flag fix). The lighting lab launches with the
migrated content without a GridPass validation failure. The interactive
dug-debris visual check remains a user-facing acceptance step.
