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
