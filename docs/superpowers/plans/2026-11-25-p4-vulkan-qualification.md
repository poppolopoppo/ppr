# P4 Vulkan qualification evidence

Scope: [P4 §§6–7](2026-11-25-p4-shading-rewrite.md), pre-P4 `b9af79da`
against the P4 build at `374975b6`. This is not a full qualification sign-off.
No shading formula, palette ABI, transport, or bounce setting was changed
for these measurements.

**Two-fetch P4 disposition: not qualified.** Frontier terrain exceeded the +10% GPU
budget in both the short and extended series. Frontier frame time is
inconclusive at +2%, and the Lighting Lab timing control is not
established. The linear visual and Windows gates are still open.

**Single-fetch follow-up:** the front-on terrain gate passes at **+8.72%**.
Frame time is still inconclusive and full P4 qualification remains open.
These measurements retain the centred virtual eye and do not cover a
fixed-tilt redesign.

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

## Single-fetch follow-up

After the extended terrain result, the coordinator authorized one change:
AO, roughness and height share the single unshifted ARH sample. Relief still
shifts albedo and normal exactly as before. Relative lookup misregistration
is bounded by `min(0.05 × cell size, 0.02 × texture period)` metres; this is
not a bound on color error. The absent-map branch still skips ARH;
particles, liquids, gradient/LOD logic, ABI, transport and bounce are
unchanged. The follow-up timing bundle preserves the original P4 executable
and Frontier input bundle; only `shaders/grid_tiles.slang` differs.

### Follow-up Vulkan validation

- New production draw test: height on/off must yield identical off-axis
  samples on dielectric and metallic terrain with spatially varying R/G and
  no albedo/normal maps. Failed on the old shader at the expected
  dielectric equality; passed with the single fetch. The pure-metal
  set is sensitive to roughness, with no diffuse AO.
- **7/7 focused** (material/PBR and footprint, reconstruction, grid surface
  and particles, Lighting Lab, Frontier and Hollows content). AO red at
  0/0.5/1 remained `0.312559 / 0.437618 / 0.562677`, metal red `0.461067`;
  roughness probes still returned 0.2/0.6. Native/half footprint remained
  mip 3/mip 2 and native unity/default was bit-identical.
- Relief: 24 cases, max observed error `1.8626451e−9`, head-on X
  `−0.0025000 … +0.0025000` UV. The frozen old and new relief probe
  entry points compiled to byte-identical SPIR-V with Slang 2026.17.1.
- Full post-change matrix: **58/58 routine** (1225.93 s) and
  **15/15 GPU validation** (883.35 s), including material GPU validation;
  core passed on the routine run. C++ format fix/check and semantic gate
  passed. Direct SPIR-V compilation: 21 grid and 12 material probe entries.
- Follow-up evidence is under `out/diagnostics/p4-shading-rewrite/single-arh/`
  (`red-observed.log`, `focused.log`, `routine.log`, `gpu-validation.log`,
  `style.log`, `spirv/`, `relief-{candidate,bundle}.spv`).

### Lit Frontier relief isolation

The seed-42 material map identified opaque, ARH-mapped dirt at the lit
surface. All four variants used a matched head-on pose (centre
`(201.75, 278.50) m`, 0.003 m/pixel, 1280×720, Hable/`P=1`, fixed EV=0,
tick 0). Only dirt's normal and height scales vary across the four copies;
ARH R/G are held at bytes 255/128, with authored B, albedo and normal
preserved. No black pixels were present in either predeclared ROI.

| Comparison | Off-axis RMS / max RGB codes | Centre RMS / max RGB codes |
|---|---:|---:|
| Flat/zero → normal only | 9.523 / 52 | 7.970 / 52 |
| Flat/zero → height only | 0.407 / 6 | 0.215 / 1 |
| Flat/zero → both | 9.447 / 52 | 7.958 / 52 |
| Normal only → both | 0.974 / 16 | 0.325 / 6 |

The off-axis ROI was `[858,1140) × [224,454)` and the centre control
`[538,743) × [260,461)`. Median display luma was 101.35 and 96.94 codes
respectively. Height-only changed 35.0% of pixels off-axis and 13.2% at
the centre. Normal-only increased ridge contrast; the combined crop
showed no obvious doubled rim. The height-only signal is visible in the
residuals but the exploratory local display-luma translation fit did
not resolve a displacement. This is a successful framed SDR capture,
not a measured landmark-displacement or complete linear visual pass.

Capture paths: `single-arh/visual/surface-isolation/{flat-zero,normal-only,
height-only,combined}/surface-isolation.png`, with `off-axis-contact.png`,
`residuals.json` and `display-translation-fit.json` in the same capture
root. The pre-capture declaration is `single-arh/isolation-declaration.md`;
it retains the `1/255` near-black absolute and 2% lit-region relative
linear tolerances and `1e−6` UV tolerance for matched stage-A positions.
The rig saves only the final display on stop and does not retain linear
stage-A positions, matched native-R history, or accepted phase tags.
Pan/stop texture swim, exact landmark displacement and the four-phase
static peak-to-peak are therefore unverified.

### Follow-up GPU timing

Same pre-P4 bundle, device and camera as the prior measurements. Frontier
repeated six 12-second front-on pairs and three interleaved A/A pairs.
One A/A and one A/B baseline trace were rejected for invalid string
encoding during report analysis; both were recaptured, with failed
artifacts retained. To avoid exporting the console text into the report,
remaining runs wrote it to a separate file. App settings, GPU collection
and query were unchanged.

| Workload / GPU metric | Pre-P4 → single fetch (ms) | Two-fetch median delta | Single-fetch median delta | A/B spread | Max absolute A/A |
|---|---:|---:|---:|---:|---:|
| Front-on terrain | 0.3658 → 0.3975 | +11.54% | **+8.72%** | +8.14% to +9.33% | 0.98% |
| Front-on frame | 8.0397 → 7.8760 | +0.05% | +0.22% | −4.79% to +2.58% | 8.98% |
| 20° terrain | 0.2556 → 0.3034 | +22.78% | +18.70% | +17.58% to +19.83% | Unrun |
| 20° frame | 7.2823 → 7.5276 | +3.47% | +3.37% | +0.22% to +6.51% | Unrun |

The absolute arm times are medians of per-run medians; the percentages
are medians of paired changes. Front-on captures had 26–55 complete
terrain draw-label pairs and 858–1056 complete scene frames each. The
oblique series had 2–7 complete terrain draw-label pairs per run; it is
a stress observation, not a substitute for front-on timing.

| Front-on pair order | Terrain | Frame |
|---|---:|---:|
| AB | +8.14% | −4.06% |
| BA | +9.29% | +2.58% |
| AB | +8.64% | −4.79% |
| BA | +9.33% | +0.58% |
| AB | +8.80% | +0.41% |
| BA | +8.59% | +0.03% |
| A/A controls (chronological) | +0.98%, −0.08%, −0.32% | −4.81%, +8.98%, −2.20% |

The front-on terrain gate passes: all six pairs are below +10%. Relative
to pre-P4 the improvement is 2.82 percentage points, or 2.53% less
terrain GPU time after normalizing each series to its own pre-P4 arm.
The front-on **frame gate is inconclusive** at +2%. Lighting Lab's
correctness entries were rerun; its timing was not repeated in this
Frontier-only follow-up. No further optimization was attempted.

Timing artifacts: `single-arh/timing/before-after.json`;
`single-arh/timing/paired-annotated-12s/{summary.json,frontier/}`;
`single-arh/timing/oblique20/frontier/`. Physical VRAM and DXIL/D3D12
remain unmeasured/unrun.

## Fixed 45° world tilt

This follow-up replaces only the centred virtual-eye relief. In
`assets/shaders/grid_tiles.slang`, orthographic terrain uses the fixed
world-XY slope `(0.6,0.8)`, including at view centre, and perspective
uses the finite real ray. Set `M=min(cell_size_m/12, period_m/64)` and
`a=min(height_scale_m, 2M)`; the UV shift is
`limitLength((B−0.5) a q,M)/period_m`. At the same world point and
filtered B, neither camera motion nor zoom changes that UV shift.
Zoom can change filtered B through the unchanged texture footprint.
Only albedo and normal move. AO, roughness and B still use one unshifted
ARH evaluation (one repeat tap or three stochastic taps); absent maps
still cause zero ARH reads, and particles and liquids keep their own
unshifted paths. The optical-blend, zero-scale and reference-height
cases do not shift. The 352-byte grid frame keeps its offsets; former
lens words at 172/344/348 are zero-reserved. Palette, transport, bounce,
ownership, camera projection and reconstruction are unchanged.

`python scripts/pack_terrain_surface_maps.py --height-only
assets/worldgen/default assets/worldgen/stylized` changes 36 opaque rows
per pack from 0.01 m to 0.05 m. It retains all 50/49 mapped rows, including
blend rows at zero, and 48 ARH textures per pack. Only the 72 material
TOMLs changed; no bake or manifest change. Repeating the migration
changes zero rows.

The Vulkan relief probe passed 21 cases (max error `1.8626451e−9`).
For dirt and B of `0, 0.25, 0.5, 0.75, 1` the expected UV pairs are
`(−.0075,−.0100)`, `(−.00375,−.0050)`, `(0,0)`, `(.00375,.0050)`,
`(.0075,.0100)`. The white sample is bit-identical across the tested
ortho view directions; the shader takes no camera or fragment position
for this offset. The probe separately exercises absent/blend/liquid
and zero scale, both amplitude caps, perspective head-on, matching
unit slope, radial knee, grazing and nonfinite input. The unchanged AO
response is `0.312559 / 0.437618 / 0.562677`, with metal `0.461067`;
roughness remains 0.2/0.6 and native unity/default stays bit-identical
(native mip 3, half footprint mip 2).

For the matched P=1 close-up, keep the previously declared pose,
exposure, dirt material and ROIs. The authored filtered-B prediction
and landmarks were frozen from the previous flat/zero image before
looking at any revised captures, with `scripts/p4_relief_landmarks.py`.
The declaration is `fixed-tilt/landmarks.json` in the evidence directory.
The centre target `(659,297)` predicts `(-0.88,+1.17) px`; the off-axis
target `(976,369)` predicts `(-2.20,+2.93) px` in screen X/Y. Height-only
must move each by at least 1 reconstructed pixel with vector error at
most 0.5 pixel from its prediction. The prior linear tolerances remain
in force, separate from the final display measurement.

### Fixed-tilt validation and timing

- **4/4** migration tests; default and stylized migration repeated with
  no edits. All **7** deployed world catalogs admitted. The shipped and
  redirected Frontier selectors both reported `88ec895b8759bc5a`.
- **7/7** focused CTest entries (288.56 s), **58/58** routine (1031.44 s),
  and **15/15** GPU validation (866.04 s). Core passed in the matrix; no
  standalone rerun. **38/38** SPIR-V entries: 21 grid, five background,
  and 12 material probes. Format fix/check and touched-file semantic
  gate passed.

Front-on timing spot-check, not a fresh six-pair qualification: two
order-balanced 12-second A/B pairs against the same archived pre-P4
bundle and one A/A pair, RTX 2080/Vulkan, shipped Frontier seed 42 at
1024 and the unchanged frozen overview. It uses the same GPU scene
submission and terrain-label query as the earlier series.

| Pair | Terrain GPU | Frame GPU |
|---|---:|---:|
| A/A | +1.20% | +1.10% |
| A/B | +8.30% | +3.69% |
| B/A (B vs A) | +7.80% | +5.60% |
| Paired A/B median | **+8.05%** | **+4.65%** |

The terrain arm medians were 0.3655 → 0.3949 ms, with 30–50 complete
draw-label pairs per capture. The terrain delta is 0.67 percentage
points below the centred single-fetch result (+8.72%), inside the
measured terrain A/A spread; the spot-check shows no resolved terrain
cost change. The frame arm medians were 7.6626 → 8.0201 ms with 852–1053
scene frames per capture. Both observed frame pairs exceed +2%, but
the change remains within the previous full-series 8.98% frame A/A
envelope. Do not call the frame gate passed or infer a reproducible
regression from the two-pair spot-check. No new oblique or Lab timing
was collected in this follow-up.

Evidence: `fixed-tilt/{focused.log,routine.log,gpu-validation.log,
style.log,packer-tests.log,migration.log,migration-repeat.log,spirv/}`;
`fixed-tilt/timing/paired-summary.json`.

### Fixed-tilt P=1 isolation verdict

**Visual gate passed (coordinator ruling).** Both declared landmarks
moved by at least one reconstructed pixel in the height-only crop.
Combined shading appears attached, with no obvious doubled rim. Neither
tracked signed displacement agreed with the filtered-height lookup
prediction to within 0.5 pixel, as originally reported below. The
coordinator withdrew that acceptance criterion for natural textures:
the reported 1.2–1.65× motion and off-axis sign flip are consistent with
the ridge stretch/fold risk in §7. A tracked ridge is not the shader's
lookup vector. The original landmarks, thresholds, and crops are retained.

| Lit dirt crop | Predicted screen X/Y (px) | Fitted screen X/Y (px) | Fitted length (px) | Vector error (px) |
|---|---:|---:|---:|---:|
| Centre `[538,743) × [260,461)` | −0.88, +1.17 | −1.60, +1.80 | **2.41** | **0.96** |
| Off-axis `[858,1140) × [224,454)` | −2.20, +2.93 | −4.30, −0.50 | **4.33** | **4.02** |

| Comparison | Centre RMS / max RGB code | Off-axis RMS / max RGB code |
|---|---:|---:|
| Flat/zero → normal only | 7.970 / 52 | 9.523 / 52 |
| Flat/zero → height only | 1.391 / 17 | 1.780 / 26 |
| Flat/zero → combined | 7.610 / 48 | 9.289 / 63 |
| Normal only → height only | 8.443 / 52 | 9.943 / 58 |
| Normal only → combined | 3.829 / 40 | 4.904 / 62 |
| Height only → combined | 7.899 / 49 | 9.424 / 51 |

In the SDR crops, normal-only changes shading contrast. The fit measures
a local display feature, not Stage-A UV; it does not establish why the
off-axis signed direction differs. The capture rig retains final display
images only, so phase-matched linear controls, native-R pan/stop texture
swim and four-phase static peak-to-peak remain unverified. P=3, P=8 and
play/overview landmark runs were not attempted after the P=1 miss.
Physical VRAM and Windows DXIL/D3D12 remain unmeasured/unrun.

All four PNGs, both contact sheets and `landmark-results.json` are in
`fixed-tilt/visual/surface-isolation/`; `fixed-tilt/landmarks.json`
contains the predeclared points and signed predictions.

### P4 closure: stepped-height analytic oracle

The production single-sample terrain draw renders one native P=1
crop at a fixed orthographic pose, with a one-metre repeat, 128
pixels per repeat and independent linear red/U and blue/V ramps.
Four known B plateaux are separated by hard texel steps; measurements
are taken in their interiors, away from the ramp wrap and the height
transitions. The no-height region measures the same ramps at matching
world-UV positions. Subtract green to remove achromatic specular and
use the known slope of 1.5 color codes per pixel to infer the UV
lookup in two reconstructed pixel axes (world +X/+Y, not screen Y).
The 0.05 m row is capped by the texture period: its amplitude is
`2 × 1/64 m` and the endpoint displacement reaches the `1/64 m`
cap. The existing FP32 probe independently covers the perspective
radial clamp and exact reference height.

| B byte | Scale (m) | Expected lookup (px) | Measured lookup (px) |
|---:|---:|---:|---:|
| 0 | 0.01 | −0.38400, −0.51200 | −0.33203, −0.49805 |
| 0 | 0.05 | −1.20000, −1.60000 | −1.16211, −1.61865 |
| 64 | 0.01 | −0.19125, −0.25500 | −0.16602, −0.24902 |
| 64 | 0.05 | −0.59765, −0.79686 | −0.58105, −0.78857 |
| 192 | 0.01 | +0.19426, +0.25901 | +0.24902, +0.24902 |
| 192 | 0.05 | +0.60706, +0.80941 | +0.66406, +0.83008 |
| 255 | 0.01 | +0.38400, +0.51200 | +0.41504, +0.49805 |
| 255 | 0.05 | +1.20000, +1.60000 | +1.24512, +1.57715 |

All eight signed comparisons passed the fixture's 0.14-pixel vector
tolerance (includes half-float readback); maximum error **0.06063 px**.
Together with the validated natural-texture visual gate, this closes
the relief visibility/lookup check without touching the P4 shader,
materials or cost. It does not qualify the separate pan/stop or
four-phase static-control checks, frame timing, physical VRAM, or
DXIL/D3D12.

P4-closure validation: `engine.tests.app` and `app.game` built; material
entry **1/1** (83.66 s), routine **58/58** (925.89 s), GPU validation
**15/15** (836.31 s), format fix/check and semantic style passed.
See `closure/{build,focused,routine,gpu-validation,style}.log`.
