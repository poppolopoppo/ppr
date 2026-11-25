# P4 Vulkan qualification evidence

Scope: [P4 §§6–7](2026-11-25-p4-shading-rewrite.md), pre-P4 `b9af79da`
against the P4 build at `374975b6`. This is not a full qualification sign-off.
No shading formula, palette ABI, transport, or bounce setting was changed
for these measurements.

**Disposition: not qualified.** Frontier terrain exceeded the +10% GPU
budget in both the short and extended series. Frontier frame time is
inconclusive at +2%, and the Lighting Lab timing control is not
established. The linear visual and Windows gates are still open.

## Builds and matrix

- Linux `clang-dev`, Vulkan, GeForce RTX 2080, driver `620.70.06`.
  Routine CTest: **58/58** (1147.98 s), excluding `gpu_validation`,
  `matter_long`, and `diagnostic`. Core passed in the matrix; no standalone
  rerun. GPU-validation label: **15/15** (906.86 s), including the scalar
  model and codec.
- The pre-P4 and P4 executable SHA-256s were
  `8dbf43efe117fa7f02cae146588f780ae61e7227e30edfbad3008c807f957471`
  and `13c498410fdb081f0589798a4ce8739bc66267327df825834a83223fbc785709`,
  respectively. Private capture copies retain these hashes. The only
  change for the shipped Frontier A/B was exchanging the two world
  descriptor links in the copied default pack manifest, so the controller's
  fixed `lighting_lab` key selects Frontier. Stock Frontier and the
  redirected key both produced `88ec895b8759bc5a` on both executables.
  The original Lighting Lab command and pack were not redirected.
- **DXIL/D3D12: unrun.** Vulkan test and capture results do not qualify it.

## Warm display comparisons

1280×720, fixed EV=0 and post, sky hour 12, Hable/`P=1`, paused at tick 0;
all arms reached 120 accepted scene frames before the stop request. The
capture is the final display image, not a phase-tagged or linear readback.
Residuals are candidate minus pre-P4, in 8-bit RGB codes.

| Workload / pose | Predeclared ROI | RMS | Max absolute |
|---|---|---:|---:|
| Lighting Lab, head-on | mapped zero-height glass | 0.6104 | 1 |
| Lighting Lab, head-on | neutral PBR interior | 0.1614 | 1 |
| Lighting Lab, head-on | empty sky | 0 | 0 |
| Frontier, head-on | off-axis ground | 0 | 0 |
| Frontier, head-on | axis neighborhood | 0.2061 | 11 |
| Frontier, head-on | near top | 0.1132 | 1 |
| Frontier, 20° oblique | all three overview ROIs | 0 | 0 |

The oblique pair verified its actual camera pose, but the tilted overview
clipped most of the visible surface; identical dark ROIs are not a relief
result. The matched four-way masonry close-up also produced black in
both declared ROIs and identical display images. It does not establish
landmark motion or shading registration. The declarations retain the
linear `1/255` near-black and 2% lit-region color tolerances, exact
ID/coverage/CH controls, and the separate pan/stop limits in §6; the display
residuals do not qualify those gates.

**Open:** cold/phase-matched linear and control readback, a well-exposed
off-axis normal/height isolation, and the 32-frame pan/64-frame hold
against native R. Texture swim and one-code four-phase static-control
peak-to-peak have not been measured.

## Frontier texture residency

Shipped default, seed 42, edge 1024, using `--worldgen-preview
--worldgen-gpu-output` with the ordinary `frontier` selector. The
end-of-probe engine observation showed:

| Observation | Pre-P4 | P4 | Increase |
|---|---:|---:|---:|
| Occupied texture-cache entries | 130 | 177 | 47 |
| Occupied texture descriptor slots | 130 | 177 | 47 |
| Decoded texture storage bytes | 49,632,424 | 66,060,052 | 16,427,628 |

The 47 extra images match the Frontier material closure; decoded storage
includes their complete mip chains. The offscreen probe has no resolved
cells and its GPU times do not qualify terrain shading.

The separate interactive `--worldgen-acceptance` sequence passed on both
executables (`frontier`, 1024, seeds 42 → 1 → 42). The render-result peak
was **260 → 354 texture-cache entries**. The highest reported descriptor
slot count was also **260 → 354**, observed at both replacement phase
checkpoints. At those checkpoints the live entry count was 254 → 348:
retirement removes an entry before freeing its cache's allocated slots.
Both arms settled back to their starting entry/slot count (130/177,
respectively) and one atlas; peak retained atlases were two in both arms.
These are engine observations. Physical GPU bytes, driver allocation
rounding, and the replacement byte peak are unmeasured.

## GPU timing method

The original Nsight Systems pilot recorded queue-workload windows but did
not identify terrain draws. The paired-series collector adds
`vulkan-annotations` to the profiler trace; it does not change the app's
frozen command or settings. The annotated pilot identified both
`Grid.Terrain.Opaque` and `Grid.Terrain.Translucent` GPU ranges. The terrain
metric sums the nonoverlapping draw ranges only when both were observed in
the same scene submission. The frame metric sums GPU durations of all
three complete, ordered queue submissions for a presented scene frame.
CPU submit and present calls identify grouping, not elapsed GPU time;
UI-only frames and zero-scissor timestamps are not assigned terrain cost.

The default Frontier palette has 34 mapped, positive-height rows: 33
stochastic and one repeat (masonry). Another 13 mapped rows have zero
height. This is asset coverage, not a per-pixel/sample counter. Dynamic
branch, fetch counts and actual visible coverage are not inferred.

Frontier uses six A/B pairs (three AB, three BA) and three interleaved
A/A pairs. Compare per-pair medians, their spread and the absolute A/A
envelope against the unchanged +10% terrain / +2% frame gates. Lighting
Lab is the unchanged workload control; the same tracer is used for its
A/A and A/B captures, and it cannot qualify the relief budget.

### Two-second paired series

All six Frontier A/B pairs, all four order-balanced Lab A/B pairs, and
three A/A pairs per workload completed. Times are medians of the per-run
medians for each arm; the delta column is the median of paired percentage
changes, not the percentage change between the two aggregate times.

| Workload / GPU metric | Pre-P4 → P4 (ms) | Median paired delta | A/B range | Max absolute A/A delta | Result |
|---|---:|---:|---:|---:|---|
| Frontier terrain | 0.3651 → 0.4077 | +11.66% | +10.93% to +12.83% | 0.41% | Over +10% in all six pairs |
| Frontier frame | 7.7632 → 7.8252 | +1.20% | −7.61% to +6.24% | 5.28% | Inconclusive at +2% |
| Lighting Lab terrain | 0.0726 → 0.0744 | +2.66% | −11.06% to +15.70% | 9.38% | Individual pairs outside A/A |
| Lighting Lab frame | 7.1452 → 7.4135 | +1.97% | +0.03% to +7.65% | 3.60% | Individual pairs outside A/A |

Frontier terrain had only 2–13 complete pairs of draw labels per
capture; frame counts per capture were 144–180. The consistent short
terrain regression is not a pass, and the frame noise exceeds its whole
budget. Lab's median deltas are inside its measured noise but individual
pairs are not; the stable-control gate is not established. A longer
Frontier series used the same frozen settings and thresholds, extending
only the measurement window.

### Twelve-second Frontier confirmation

All six order-balanced A/B pairs and all three interleaved A/A pairs
completed. Per capture, the longer window captured 24–49 frames with
both terrain draw labels and 856–1056 complete GPU scene frames.

| GPU metric | Pre-P4 → P4 (ms) | Median paired delta | A/B range | Max absolute A/A delta | Result |
|---|---:|---:|---:|---:|---|
| Terrain | 0.3663 → 0.4083 | +11.54% | +10.63% to +11.62% | 0.46% | Over +10% in all six pairs |
| Frame | 7.8137 → 7.8190 | +0.05% | −4.67% to +5.78% | 9.94% | Inconclusive at +2% |

The extended measurements confirm the terrain regression and do not
resolve the frame gate. Do not use the near-zero paired frame median as
evidence of a pass.

### Oblique stress pose

Two order-balanced Frontier pairs used a separate closer 20° pose (ready
origin `(173.333328, 261, −0.5)`, forward `(−0.34202, 0, 0.939693)`).
Terrain medians were **0.2555 → 0.3137 ms**, up **22.78%** (pair spread
**+22.73% to +22.82%**, 3–9 complete draw-label pairs per run). Frame
medians were **7.2725 → 7.5250 ms**, up **3.47%** (pair spread
**+0.85% to +6.10%**, 146–180 scene frames per run). This was the largest
observed relative terrain increase, not an exhaustive worst-case search.
There is no dedicated oblique A/A series; the stress pose neither
replaces the default front-on runs nor determines the frame verdict.

## Artifact index

Local evidence is under `out/diagnostics/p4-shading-rewrite/`:
`final-routine.log`, `final-gpu-validation.log`,
`frontier-capture-inputs/numeric-equivalence.json`,
`visual-rois.md`, `visual/head-on/`, `visual/frontier/`, and
`frontier-inventory/{pre-p4,candidate}/captures/gpu-cameras.txt` and
`frontier-inventory/{pre-p4,candidate}/replacement.log`.
`timing/paired-annotated/summary.json` contains each pair's sample counts,
medians, and interquartile ranges. Native Systems reports are retained
alongside the per-run `window-metrics.json`.
`timing/paired-annotated-12s/summary.json` has the same fields for the
extended Frontier series.
The oblique stress runs and their per-run metrics are in `timing/oblique20/`.
