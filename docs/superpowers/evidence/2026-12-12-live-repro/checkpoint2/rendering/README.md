# Checkpoint 2 — four-story rendering review

Latest: [solver volume A/B, coverage and GPU measurements](volume/README.md).
Prior: [continuous particle core trial and GPU measurements](core/README.md).
Prior: [exact-tick contribution capture and interior support trial](interior.md).

**Decision:** accept the simulation for this round. Keep both visual issues
open. **Do not ship the denser quadrature trial.** It improved field accuracy
but did not visibly close the main defects. The experiment changes no shipping shaders. It
identifies an error in approximating the field, not a count of holes in the
final image.

## What established methods transfer

| Work | Principle and fit here |
|---|---|
| [van der Laan, Green & Sainz, 2009](https://wstahw.win.tue.nl/edu/2IV06/andrei/particle_rendering/provided/p91-van_der_laan.pdf) | Reconstruct front depth and thickness and smooth the depth by curvature flow before shading. Useful for liquid normals. A depth smoother has no reliable target inside a true gap, and repeated passes are expensive. This plane already has a front and chord. |
| [Truong & Yuksel, 2018](https://www.cemyuksel.com/research/papers/narrowrangefilter.pdf), [Oliveira & Paiva, 2022](https://doi.org/10.1111/cgf.14510) | Limit smoothing across discontinuities and concentrate work near the surface. Here material, valid support and terrain visibility are better barriers than depth alone: disconnected streams can lie at the same Z. |
| [Zhu & Bridson, 2005](https://www.cs.ubc.ca/~rbridson/docs/zhu-siggraph05-sandfluid.pdf), [Yu & Turk, 2013](https://faculty.cc.gatech.edu/~turk/my_papers/particle_surfaces_tog.pdf) | Weighted-center implicit surfaces and neighborhood PCA kernels adapt to irregular SPH samples. PPR's motion/fill conic is not position covariance. [APIC](https://doi.org/10.1145/2766996) transfers affine motion, not surface connectivity. Stretching along a stream can make the cross-stream gap worse. Avoid a new neighbor search or moving positions. |
| [Bhatacharya, Gao & Bargteil, 2011](https://doi.org/10.1145/2019406.2019409) | Constrained level-set smoothing can bound the surface between inner and outer envelopes. A future narrow band around an ambiguous contour could use this idea. A maintained world SDF, redistancing or flood-filling enclosed air is disproportionate for changing single-plane data and instant camera jumps. The current solid SDF is per sample, not a global inside/outside oracle. |
| [Zwicker et al., EWA splatting](https://www.merl.com/publications/docs/TR2002-49.pdf), [Sigg & Hadwiger, GPU Gems 2](https://developer.nvidia.com/gpugems/gpugems2/part-iii-high-quality-rendering/chapter-20-fast-third-order-texture-filtering) | Separate reconstruction from pixel low-pass filtering. Integrate the projected kernel rather than enlarge the world support. Paired bilinear fetches work on continuous same-field data, not categorical IDs, masked denominators or visibility. Preserve tiled reuse. |
| [Vulkan rasterization and multisampling](https://docs.vulkan.org/spec/latest/chapters/primsrast.html), [Hable temporal reconstruction](../../../../../../third_party/HableMSAA/README.md) | Sample locations, continuous area and resolve are distinct. Integrate threshold contour area on the native footprint before premultiplied composition. A sample-frequency shader cannot recover evidence missing from an upstream single-sample field. |

## Production and test paths

Source paths below are relative to `assets/shaders`, `lib/engine/app/renderer`
or `lib/engine/app`. `WorldGen.cpp:152` passes `true` for both lab profiles.
`WorldGen.LightingLab.cpp:477–511,639–660` uses centred 46/34, staggered 22/10,
start +62 instead of +2, 16-wide lamps. The older 48-cell test is not this map.

**P is pixel scale, not sample count.** `App.Renderer.Presentation.cpp:39`,
`App.Renderer.ReconstructionPass.cpp:604–618,789–807`, `App.Application.Editor.Scene.cpp:185–350,481`
and `game/ui/ColonyPanel.cppm:208` establish this routing. For 1280×720:

| P | resolved and 1× debug | 4× logical raster | 4× scene with guards | raster texels/cell at 220-cell span |
|---|---|---|---|---:|
| 1 | 1280×720 | 640×360 | 643×363 | 1.636 |
| 2 | 640×360 | 320×180 | 323×183 | .818 |
| 3 | 427×240 | 214×120 | 217×123 | .545 |

Per axis R = ceil(W/P), S = ceil(R/2); 2S backing, logical crop, final
nearest enlargement. P3 is the configuration default; MSAA upsampling is
normally on. The field adds its own symmetric halo + 3 guard. No need to
warm a world cache after a zoom.

* **Production 4×.** `App.Renderer.GridPass.ParticleSurface.cpp:1195–1218,1588–1665,1724–1740`
  prepares an unjittered field for supported half-texel shifts. The scene
  samples remap quadrant, field texel and marker back to that grid. Each
  sample uses its own shading ray and copied opaque D32. `grid_tiles.slang:2231–2391,2460–2528`
  supplies `Scene`, `SceneMotion` or `SceneLayers` depending on resources.
  Integrated body shares use normalized valid bilinear bases with duplicate
  material IDs merged. Each piece, including the marker, tests strictly in
  front of opaque depth. Fully covered opaque pieces may write depth;
  optical ones cannot. Fractional coverage is not opaque depth.
  Gas is a later direct mask draw, not a density kernel.
* **Resolve.** `hable_temporal.slang:588–810` can keep two keyed particle
  shares per sample and an underlay. On a continuous underlay a known
  quadrant supplies area while the stencil reconstructs radiance. Depth
  edges use the stencil; layer overflow or later overlays can force the
  ordinary scene path. History is conditional on support, key, motion and
  depth. It cannot safely manufacture stable coverage. Examine these
  transitions separately from the body field. Neither OIT nor post-resolve
  closing is required. Optical transmission/refraction can show backdrop
  even at full geometric coverage; dark water is not an alpha mask.
* **Production 1× debug.** `fragmentParticleSurfaceSceneSingle` at 2529
  averages four independently shaded quarters against one depth. Only
  all-opaque quarters can write the farthest depth. It runs at R without
  temporal history. The marker helper still assumes two content pixels per
  raster pixel; compare energy under 1× directly, rather than assuming
  identical visibility or retuning it globally.
* **Other callers.** `fragmentParticleSurfaceComposite` at 2017 is the
  separate class-filtered direct path: sample-indexed at 4×, strongest valid
  body/marker identities with averaged area at 1×. The offscreen
  `renderParticleSurfaceLayer` path uses `LayerMsaa` or `LayerSingle` at
  2393/2419; optional `grid_particle_resolve.slang` uses cubic reconstruction
  with bilinear fetches. This is not the Editor's Hable path. MSAA debug
  returns 4× sample 0 and zero for the others so resolve extracts sample 0.
  Single-sample debug averages four records: a positive mean does not prove
  four valid quarters, and an averaged bitfield cannot be decoded as flags.
  Earlier `distribution-p1.csv` is useful isolated evidence only.

## Where a gap can originate

1. `App.Renderer.GridPass.Particles.cpp` manages publication, orientation
   history, culling, indirect draws and gas. `grid_particle_prepare.slang:139–170,470–555,593–614`
   packs unrounded positions; invalid/disabled rows are excluded. Cull bound
   3.0625r plus guard covers the largest solid (~3r). Missing resources,
   allocation pressure or a busy slot can skip an entire field, distinct
   from recurring local pinholes. Check admission telemetry first.
2. `grid_particle_native.slang:106–144,245–295` and
   `grid_particle_density.slang:54–175`: quarter-area r = .282095 cell;
   R = 1.525948559r = .43047. Liquid disk amplitude .61351, solid
   rounded-square .483622; plateau through 2/3, cubic falloff, zero outside.
   The neutral liquid threshold 5/28 crosses at .37927 cell **before**
   filtering. Rest-grid diagonal midpoint .35355 leaves little margin.
   Solid half extent ≈R, corner radius .25 of half extent, diagonal
   bound 1.3106R. Do not substitute disks for solids. Liquid sphere chord
   and rounded box depth/rim use `grid_particle_geometry.slang`.
   Bias b ≤ .3999 gives transverse factor (1−b/2)/(1+b/2) ≥ .6667;
   k ≤ 1.5 along the axis. Corrected half-float metric and sqrt(det)
   scale the peak inversely with area. More stretch can lower the peak;
   more bias can narrow support to .287 cell. Sobel tangent and flow
   confidence, disagreement and slew (32 amplitude codes/update) affect
   both shapes. An old three-story isotropic comparison does not certify
   the new bed. Check fully evolved conics at both free edges and seams.
3. `grid_tiles.slang:1184–1426`: selection and additive accumulation use
   the same 2×2 quarter-offset quadrature. A support missed by all four
   taps cannot win; a centre ray miss can still use the rim. Nonwinning
   rows contribute to total density T.a but not the winner's attributes.
   At lab P1/P2/P3 R spans .704/.352/.235 raster texel; the nearest tap
   can be .354 texel away. At P2/P3 even a neutral disk can be missed.
   A biased disk can be thinner. A 4× scene does not change this sampling.
4. `grid_tiles.slang:2552–2801`: two 16×16 tiled separable discrete Gaussian
   dispatches, σ=.15 cell, halo ceil(3σ × raster texels/cell). **Not**
   a bilinear Gaussian texture lookup. At this framing adjacent relative
   weights are about .00025, 4e−15, 4e−33: essentially no smoothing.
   At close zoom a larger stencil fills some valleys but dilutes isolated
   peaks. Empty taps dilute; foreign labels are excluded from attribute
   denominators; depth only admits matches; total density spans labels.
   Nearest-owner halo propagation is not new mass. Never blend labels,
   thermal RGB with liquid surface parameters, or normals across classes.
5. `grid_tiles.slang:1472–1582,1857–1882,2169–2194` and
   `grid_particle_density.slang:323–405`: bilinear field, strict threshold,
   trivial full/empty cases, otherwise 4×4 subdivisions with saddle handling
   and polygon area. **This is a different 4×4 from the proposed quadrature.**
   No contour if all four local corners are below threshold. A supported
   contour still needs valid shares, reconstruction, finite shading and
   visible depth. At a mixed rim, rejection of one piece need not be a bug.
6. Four separate single-sample marker draws retain one best integrated row
   per quarter. The .5–1 raster-pixel ramp fades with projected area and
   contributes only on the complement, including rejected body shares where
   visible. It preserves specks, not connectivity. One winner may be hidden
   while another particle would be visible. A marker-only crossing can hide
   body loss. Distinguish this from true wakes and resolved optical shading.

## Measured A/B, not a proposed global fill

[Live comparison](comparison.png) and [capture log](captures.log): release
Vulkan final frames including the Hable path, not diagnostic overlays.
The first three share **identical 12,288 GPU rows** (SHA-256 prefix
`7e0b9a6d4dd10b`). A different first P3 dump was excluded. The game pauses
at `tickCount() >= request`; header v2 has no tick. These are requests,
not claims of exact tick or identical temporal history. Splitter wakes persist
across scales. The full view clips parts of the outer basins, so use the row
study for all five materials, not screenshot counts for offscreen grains.

[quadrature.py](quadrature.py) screens the same frozen P1 rows at three
scales. Single material at a time, neutral conic, nominal orthographic
220-cell framing, full pool including offscreen samples, FP64 integration,
same discrete Gaussian. Counts are filtered **texel-centre classifications**
versus 16×16 midpoint quadrature of the same kernel. No marker, shading,
terrain, FP16 blending, phase history or resolve. Not final pixel counts.
`miss` means reference positive only, `extra` approximate positive only.

| 180 + 660 requests, five materials | Ref positive | 2×2 miss / extra | 3×3 | 4×4 |
|---|---:|---:|---:|---:|
| P1 | 21,237 | 746 / 519 | 448 / 181 | 142 / 94 |
| P2 | 5,969 | 402 / 173 | 240 / 174 | 155 / 96 |
| P3 | 2,780 | 266 / 120 | 144 / 88 | 109 / 78 |

P1 misses 2×2 → 4×4: sand 507 → 100, water 88 → 10, magma 81 → 15,
clay 40 → 10, snow 30 → 7. [Late holdout](late.csv), request 3480:
P1 383 / 291 → 76 / 46. [Convergence](convergence.csv): 16×16 vs 32×32
flips only 3/3/9 classifications at P1/P2/P3 on the first two dumps.
But only **189 of 677** P1 subthreshold centres with four positive axial
neighbors were positive in the reference. Filling all would invent coverage
relative to the field at 488 locations. Even the reference does not tell
us which cavities are physical. Existing packed-pebble evidence in
`grid_particle_density.slang:34–39` also rejects a global radius or threshold
change: +2% barely helped and halving θ already connected the separator.

An [equal-tap test](equal-cost.csv) using two Gauss–Legendre nodes per
axis (±1/√12) trades P1 misses for false positives: 746/519 → 650/742;
P3 misses rise 266 → 323. Reject that substitution too.

### Actual P1 A/B

[Side-by-side and 5× absolute RGB difference](ab.png) · [ROI data](ab.csv).
`stage_trial.py` copied the release binary and shader tree into a fresh
directory, compiled both changed fragments to SPIR-V, then the game loaded
the scratch `grid_tiles.slang` through its ordinary shader service. Only
selection and accumulation quadrature changed. All 12,288 GPU rows match
within each A/B pair. The 660 pair used a repeat baseline with a different
hash from the CPU study. No 3480 repeat matched, so there is no 3480 GPU
A/B claim. Timing, history and auto-exposure were not locked.

| Request | Water p99 / pixels >5 | Magma | Sand (partial) | Clay (partial) |
|---|---:|---:|---:|---:|
| 180 | 1 / 32 | 4 / 215 | 3 / 89 | 1 / 8 |
| 660 | 1 / 45 | 5 / 471 | 3 / 105 | 1 / 23 |

Values are maximum absolute 8-bit channel changes per pixel in fixed
rectangles including background. They are **not** visibility counts.
Changes concentrate near rims; the central openings and broken stream
structure remain. An upstream integration error is measurable but does
not explain the entire visible problem. The full snow pool is outside
the camera. No per-sample post-depth readback was collected in this trial.

## GPU cost context

Nsight Systems `lab-p1-four.nsys-rep`, Linux RTX 2080, Vulkan individual
workloads and annotations. [Bounded report-query SQL and rows](nsys.json)
join `VULKAN_WORKLOAD.textId` with `StringIds`; start after 30 s to
exclude initial loading. These are debug-label ranges, **not** per-shader
counters or exclusive costs. Concurrent desktop, game and test GPU work,
pause and incomplete label capture preclude FPS or speedup claims.

| Range | observed | median / p95 µs |
|---|---:|---:|
| Marker (each) | 2128 | 15.07 / 18.08 |
| Selection | 532 | 39.68 / 47.36 |
| Accumulation | 532 | 54.43 / 63.95 |
| Horizontal / vertical filter | 122 / 532 | 45.83 / 51.26; 48.83 / 51.95 |
| Composite | 217 | 754.24 / 853.91 |
| Scene.Particles | 532 | 757.73 / 5947.40 |
| Hable.Resolve (whole scene) | 94 | 4826.64 / 7631.02 |

Full capture `VULKAN_DEBUG_API` has 545 selection/accumulation/filter/
composite labels each and 2180 marker labels. Unequal GPU counts mean
do not sum medians. `frame_summary` includes startup; frame 203 API
follow-up cannot establish cause without scheduling/stacks. No VSync data.
`nsight_compute_handoff` reports no CUPTI kernel table. Hardware counters,
occupancy and microarchitectural stalls are unverified: use Nsight Compute
for supported CUDA kernels, a Vulkan graphics shader profiler for these
graphics workloads. No inference of bandwidth or execution-unit saturation.

Full-capture matched-request P1 medians (A 545 / B 710 observed ranges):
selection 39.65 → 59.30 µs, accumulation 54.34 → 76.48 µs. Marker
15.04 → 14.43 µs per range. The profiles are different lengths and
not paired frame benchmarks. These observations argue against paying
for four times the kernel evaluations everywhere for a small visual delta.

## Checkpoint 2 — next decision

1. **Completed, rejected as a general fix.** A is the existing renderer.
   The scratch B changed **only** the
   shared positive-support test and integration in `fragmentParticleSurfaceSelect`
   and `particleSurfaceAccumulate`. Use 4×4 symmetric midpoints (±1/8,
   ±3/8), average by 16, same projected offsets in both. Use the same
   integral for all attributes and total density. Preserve depth/rim,
   determinant, material mask, marker, θ, Gaussian, area clip and Hable.
   Check pad/guard at the larger corner offset. No new target, list, barrier,
   texture fetch per tap or full-screen pass. Up to 16 vs 4 weight
   evaluations per covered fragment in each pass; selection can exit early.
   This was a quality upper-bound trial, not a production change.
2. **Next: isolate the first lost contribution.** Freeze actual rows, **accepted orientation records**, camera, palette,
   terrain and opaque depth. Use a matched, fixed exposure, bloom-off
   diagnostic plus natural final render. Record each quarter independently
   at the scene entries: raw/filtered D, clipped area, owner/share,
   reconstructed body, marker-only/rejected area, occlusion, pre-Hable color
   and post-Hable result. Separate zero from partial coverage and from
   optical transmission. Decode flags before averaging. Compare P1/2/3
   at 1× debug and normal 4×, four phases, span 64/220, subpixel pan,
   zoom, cuts, static and moving; frame all solids individually.
3. Keep the reference .90-cell bridge and 1.00-cell separation, packed
   vacancy/separator, isolated droplet growth, silhouette, area, true
   enclosed cavity, open stair wake, adjacent liquid/solid and same-class
   identities, gas, terrain and depth edges. Test synthetic known-air
   masks independently of dense integration. Reject any newly connected
   separator, class/occluder leak, concealed cavity or materially worse
   phase variation. Require fewer reference-supported misses **and**
   visible improvement in actual P1; compare matched warmed GPU ranges.
4. If field misses improve but the final image does not, stop at the first
   failing stage. Marker-only loss warrants per-quarter visibility review;
   correct pre-Hable support with final loss warrants a layered/stencil
   comparison. Persistent deficits in the reference require independent
   same-material interior evidence before considering a narrow-band
   constrained surface. Do not infer inside from an enclosed dark region.
   No simulator or map changes.

   For a confirmed field deficit, the next small test is **same-material
   cross-stream support**, not screen-space painting. On frozen data first,
   identify opposing same-owner support on two axes within one rest pitch,
   rejecting missing owners, foreign labels, terrain, discontinuous depth
   or a protected air sample. Compare the existing conic against a neutral
   transverse bound only there, renormalizing area and retaining the
   original disk or rounded-square metric. If the neutral reference also
   has a gap, do not widen further. At P1 a field texel can already span
   more than one pitch: do not infer this predicate from a 3×3 raster mask.
   Require a reliable fine-world witness, or reject this option. Only if
   the frozen result clears the negative controls should GPU work follow.

## Reproduction and tests

Run from the checkout root. [Gate excerpts](gates.log): **13/13** on
the untouched production renderer. The fixture regenerated in 311.90 s;
the coverage harness passed in 130.41 s, 336 ROI lines, sum of
`cross_gt_none` zero. These tests are not a pass for scratch B. Linux
Vulkan only. The coverage preset uses its own basins, not the live lab.

```sh
e=docs/superpowers/evidence/2026-12-12-live-repro/checkpoint2/rendering
ctest --test-dir out/build/clang-dev -R '^engine.tests.(app.(reconstruction(_gpu_validation)?|world_lighting_material(_particles|_gpu_validation)?|particle_coverage_harness)|asset.(gpu_grid_particles|resident_particles_gpu))$' -V -O /tmp/opencode/render-gates.log
ctest --test-dir out/build/clang-dev -R '^engine.tests.asset.(gpu_grid_surface|spatial_grid_gpu(_validation)?)$' --output-on-failure -O /tmp/opencode/render-spatial.log
ctest --test-dir out/build/clang-dev -R '^engine.tests.app.functional_gpu$' -V -O /tmp/opencode/render-functional.log
python3 "$e/quadrature.py" "$e/lab-p1-four.npy" "$e/lab-p1-four-660.npy" > /tmp/opencode/recheck.csv
cmp /tmp/opencode/recheck.csv "$e/quadrature.csv"
python3 "$e/quadrature.py" "$e/lab-p1-four-3480.npy" > /tmp/opencode/recheck-late.csv
cmp /tmp/opencode/recheck-late.csv "$e/late.csv"
python3 "$e/stage_trial.py" /tmp/opencode/lab-q4
```

Archived `.npy` holds only solver x/y and mass for each particle; the script
also accepts raw live `.pprbasin` dumps. `screen(file,(2,"GL2"))` runs the
equal-tap check; `screen(file,(16,2,4),32)` gives the convergence check by
summing miss + extra by scale and rule. To regenerate images, use an empty
output location, compare hashes over bytes `[40:40+12288*96]`, and exclude
unmatched pairs. Commands below use the CLI from the installed skill
bootstrap as `$NSYS`. Report analysis used `report-context`, `report-fact`
and the queries in `nsys.json`.

```sh
game=./out/build/clang-rel/game/app.game
trial=/tmp/opencode/lab-q4/app.game
base=(--display.width 1280 --display.height 720 --worldgen-profile lighting_lab_repro --no-focus-throttle)
profile=(profile --sample=none --cpuctxsw=none --trace=vulkan,vulkan-annotations --vulkan-gpu-workload=individual)
"$NSYS" "${profile[@]}" --output=/tmp/opencode/lab-p1-four "$game" "${base[@]}" --pixel-scale 1 --repro-ticks 180 --capture-frame /tmp/opencode/lab-p1-four.png --auto-exit 70
"$NSYS" "${profile[@]}" --output=/tmp/opencode/lab-p1-q4 "$trial" "${base[@]}" --pixel-scale 1 --repro-ticks 180 --capture-frame /tmp/opencode/lab-p1-q4.png --auto-exit 70
"$game" "${base[@]}" --pixel-scale 2 --repro-ticks 180 --capture-frame /tmp/opencode/lab-p2-four-180.png --auto-exit 90
"$game" "${base[@]}" --pixel-scale 3 --repro-ticks 180 --capture-frame /tmp/opencode/lab-p3-repeat.png --auto-exit 90
"$game" "${base[@]}" --pixel-scale 1 --repro-ticks 660 --capture-frame /tmp/opencode/lab-p1-four-660.png --auto-exit 90
"$game" "${base[@]}" --pixel-scale 1 --repro-ticks 3480 --capture-frame /tmp/opencode/lab-p1-four-3480.png --auto-exit 160
"$trial" "${base[@]}" --pixel-scale 1 --repro-ticks 660 --capture-frame /tmp/opencode/lab-p1-q4-660.png --auto-exit 90
"$game" "${base[@]}" --pixel-scale 1 --repro-ticks 660 --capture-frame /tmp/opencode/lab-p1-a-660.png --auto-exit 240
```
