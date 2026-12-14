# Four-story lab — contribution capture and interior support

**Checkpoint 2 verdict: reject the conic trial. Holes remain open.**
The accepted simulation and production renderer are unchanged.

[P1 4× HDR and stage panels](surface.png) · [180 material measurements](stage.csv)
· [per-gap records](gaps.csv.gz) · [neighbor audit](witnesses.csv)
· [combined source patch](../final.diff)

The correction is largely disjoint from the problem. Across all six
render modes, sand accounts for 4,367 of the 5,026 baseline small
body-gap quarters, yet not one biased sand row passed even the four
direction test. The complete search in `witness_audit.py` removes the
row-window restriction and omits the coarse barriers to give an upper
bound for rows with transverse eigenvalue >1.002. At ticks 180/660/3480
it finds 0/0/0 potential sand rows, 3/5/8 water and 0/0/5 magma.
The actual GPU trial changes 22/5/0 clay and 164/147/0 snow conics,
and zero for the other three materials. This is a negative test of
the proposed predicate, **not** a positive test of corrected liquid
shading. Expanding the search alone cannot address the dominant sand gaps.

The known open wake is a 3×3-cell box centred at (184,72), below
the water splitter at y=78–79. The nearest packed particle centre
was 9.227, 26.033 and 27.764 cells from its centre at the three ticks.
Both clipped body and visible marker must stay zero throughout that box.
The control tests a real opening, not every possible subcell cavity.
Of 1,954 witness quarters per variant, zero had body or marker coverage.

## Phase-matched results

Each entry is baseline / candidate, summed over five disjoint basin
regions. `pin` is small enclosed body-gap area in quarter samples;
`leak` repeats the component analysis on zero alpha after marker and
visibility, before resolve. These are separate connected-component
measurements, not a subtraction. The gaps' coordinate sets also match:
zero symmetric difference across 5,026 pin and 3,852 leak samples and
across the unrestricted 79,289 body and 76,853 zero-alpha gap samples.

| Tick | MSAA | P1 pin | P2 pin | P3 pin | P1 leak | P2 leak | P3 leak |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 180 | 4× | 380/380 | 62/62 | 39/39 | 311/311 | 6/6 | 2/2 |
| 660 | 4× | 514/514 | 47/47 | 27/27 | 420/420 | 3/3 | 4/4 |
| 3480 | 4× | 448/448 | 76/76 | 40/40 | 331/331 | 0/0 | 1/1 |
| 180 | 1× | 464/464 | 380/380 | 94/94 | 459/459 | 311/311 | 12/12 |
| 660 | 1× | 576/576 | 514/514 | 143/143 | 581/581 | 420/420 | 10/10 |
| 3480 | 1× | 647/647 | 448/448 | 127/127 | 647/647 | 332/332 | 2/2 |

Of the 5,026 body pin samples, 32 had no matching raw label, 4,985
already lacked sufficient bilinear support in their raw quarter, and
9 fell below threshold in filtering. None had positive filtered
quarter support and a zero clip. The marker rescued 2,768. Among the
independently classified 3,852 leak samples, first absence was density
3,790, label 41, depth 18, filter 3; none first failed at shares,
reconstruction or shading. A density deficit does not alone establish
an accumulation bug; the sampled configuration may actually contain air.
P1 4× raw thermal.a changed at 115, 72 and 0 texels respectively.

Of 196,432 visible quarters on the fixed-area Hable route per variant,
two became zero known coverage: sand P1 tick 180 (alpha 2.1655083e−8)
and water P1 tick 660 (2.5663713e−8). Both are below half the smallest
binary16 subnormal and consistent with rounding to zero, not evidence
for visible holes. Another 21,479 visible quarters reached the contact
stencil fallback; its HDR result is recorded, not a separable alpha.

## What ran

Linux Vulkan, RTX 2080, `main` fb816633 plus the accepted live repro.
The existing release game was closed by WM_DELETE_WINDOW before capture.
The staging script uses the current release Ninja compile and link commands
and replaces four translation units **in a disposable executable**. This
needs the existing matching C++ module build, the four-story map and the
local `--repro-ticks` support. It neither edits the normal executable nor
loads replacement shaders into it. Only B changes conic construction.

The scratch game checks equality at the ordinary pause boundary, waits for
the matter snapshot, then requests each mode after 24 render calls. Each
readback carries the paused driver tick; the analyzer requires identical
packed presentation rows, including motion, temperatures and material flags.
This is 12,288 matter rows plus 128 gas rows. The wider 1920×720 framing
keeps the 220-cell vertical camera setting and centres x at 320 so that
the two outer basins are not clipped. P1/2/3 are distinct from MSAA.

`stage_surface.py` reuses GridPass's unaliased reference field. It stores
four float4s per quarter from `particleSurfaceLayerSample` in the actual
scene color invocation, with a one-element sink for unarmed draws. The cap
is 2,000 × 800 field texels (409.6 MB maximum sample buffer); this is a
synchronous offline measurement, not a frame-time benchmark. The layered
resolve probe uses a second bounded buffer at 4×. Only valid
scene pixels are analyzed. The ordinary resolution stage is submitted
before reading its RGBA16F HDR result. At 1× this is the direct scene
texture: Hable is **not** executed. At 4× the matching fixed quadrant
is recovered by applying the captured half-step shift and scene guard.
The first pass exposed phase-dependent depth differences, so the final
readback waits for phase shift 3 at 4× (0 at 1×). This aligns samples;
the runs do not establish byte-identical temporal history.

## Data dictionary

For mode 0–2 (4×) and 3–5 (1×), `stageN.txt` contains tick, mode, row
count and samples/cell followed by four width/height/pitch records.
`stageN0` is the packed raw selection (material in low 12 bits);
`stageN1/2` hold raw/filtered thermal.a. `stageN3` is the actual resolved
HDR output, before tonemapping/UI. `stageN.rows` and `.conic` are the
packed draw rows and three binary16 inverse-metric coefficients.
`.samples` is field-stride float32 [y,x,4,16]. Read only the scene crop.
`.resolve` at 4× records the production layered resolver's route,
known-sample coverage, foreground norm and transmitted norm. Route 1
uses fixed area, 2 uses repeatable contact, 3 falls back to the stencil
after a nonuniform neighborhood, 0 bypasses this calculation. The 1×
CSV uses zero placeholders for these four inapplicable fields.

`contributions.py` labels 4-connected components of zero clipped area
and, independently, zero visible particle alpha, excluding those connected
to the basin ROI exterior. Counts are **quarter-footprints**, not connected
component counts. `pin` and `leak` restrict these two sets to components
of 1–4 quarters. One 1× output averages four quarters; a zero quarter
does not imply a missing output pixel. Larger enclosed areas include real
air and bars; no classification is an instruction to paint them.

`gaps.csv.gz` joins the union of both gap sets and fixed-area losses to its raw and filtered
bilinear **quarter** maxima, native field cell and quadrant, phase, clipped
area, offered marker, rejected body fraction, depth-rejected area, opaque
D32, nearest reconstructed front, visible marker alpha, total particle
alpha, last reconstructed owner, marker material, invalid/zero-alpha body
area, no-share flag, resolve record and corresponding HDR RGB. `stage.csv` aggregates by
tick, scale, MSAA, A/B and material. Basins are disjoint here.

The first observed absence is no matching selected tap, insufficient raw
support, loss through filtering, zero clip despite positive support, no
share, depth, shading or failed reconstruction. A missing label may mean
real air. Marker rescue is counted independently; the marker cannot be
the first cause of a missing body. The scene path has no independent
class rejection like the direct class-filtered pass: invalid owners are
visible through share/reconstruction failure, not a fabricated class bit.
The `resolve` category identifies positive scene alpha but zero known
coverage in the fixed-area route. The final HDR image has no particle
alpha channel. At a stencil fallback we cannot prove resolve-only loss
from a dark or transmissive pixel, and do not infer one.

## Trial

`interior.slang` runs only on B's non-neutral biased rows. Require a 3×3
ring of committed particle winners, fill ≥ .75, matching material/role
and radius on the same non-gas centre plane. Require four opposing
directional witnesses within half a cell in a bounded ±128 row window.
Reduce the transient transverse bias by at most 32 codes before the
existing half packing and determinant normalization. Canonical orientation
history, major stretch, physical radius, threshold, markers, depth,
optics and Hable are unchanged. This tests a conservative interior
predicate, not a general neighbor index. It can miss neighbors after
mixing; the winner ring cannot certify every subcell foreign row or void.
Do not promote this predicate to a universal cavity guarantee.

## Reproduce

From the checkout root, with the current clang-rel game and clang-dev
tests built. Use fresh directories (several GB of readbacks).

```bash
e=docs/superpowers/evidence/2026-12-12-live-repro/checkpoint2/rendering
python3 "$e/stage_surface.py" /tmp/opencode/stage5
python3 "$e/stage_surface.py" /tmp/opencode/stage5b --correct
python3 "$e/run_surface.py" /tmp/opencode/replay /tmp/opencode/stage5 /tmp/opencode/stage5b
python3 "$e/candidate_gates.py" /tmp/opencode/interior-tests /tmp/opencode/stage4b
cd "$e"
pairs=(180:/tmp/opencode/stage5:/tmp/opencode/fixed180b 660:/tmp/opencode/fixed660:/tmp/opencode/fixed660b 3480:/tmp/opencode/fixed3480:/tmp/opencode/fixed3480b)
python3 contributions.py "${pairs[@]}"
python3 witness_audit.py "${pairs[@]}" > witnesses.csv
python3 surface_sheet.py "${pairs[@]}"
python3 summarize_surface.py
```

`run_surface.py` packages the individual invocations used for the trial:
`app.game --display.width 1920 --display.height 720 --worldgen-profile lighting_lab_repro --pixel-scale 1 --repro-ticks T --no-focus-throttle --auto-exit 360`
(95 s for A at 180). Each run needs a fresh working directory. The
`pairs` array names the original raw captures. For `run_surface.py` use
`T:/tmp/opencode/replay/AT:/tmp/opencode/replay/BT` with T substituted.
The isolated test tree copies the existing CTest
definitions and executables and stages B's prepare shader only, without
the readback fragment. `stage4b` is the first-pass staging directory;
`stage5b` has the identical prepare shader (SHA-256
`7c23ae818ae1c8f629ff30fc736b248cc140a319bad6cf001af8c018d3db3d9c`)
and can replace it. The prior 13/13 baseline is in `gates.log`.

### Compatibility: 13/13 after rebuilding the stale asset runtime

[Gate excerpts and all 336 coverage rows](interior-gates.log). First
candidate run: 8 app gates passed, including the 130.61 s coverage
harness (`cross_gt_none` sum 0). All 5 asset gates failed at
`App.Renderer.GridPass.Particles.cpp:424` before drawing. The Nov 29
asset staging directory had `surfaceAdmitted` instead of `centreLayer`
and `surfacePlanes`; the prepare shader hash was `f15d17c7…`, not
`2190ccff…`. Pairing that old binary with today's shader invalidated
the reflected frame layout. The runner now rejects stale staging.

From the root, the following rebuilt only the affected target, checked
the new baseline (5/5, 111.02 s) and checked the same B shader against
that target (5/5, 28.47 s). No gate or assertion was removed.

```bash
cmake --build --preset clang-dev --target engine.tests.asset -j 10
ctest --test-dir out/build/clang-dev -R '^engine.tests.asset.(gpu_grid_particles|gpu_grid_surface|spatial_grid_gpu(_validation)?|resident_particles_gpu)$' --output-on-failure -O /tmp/opencode/interior-asset-base.log
python3 docs/superpowers/evidence/2026-12-12-live-repro/checkpoint2/rendering/candidate_gates.py /tmp/opencode/interior-asset /tmp/opencode/stage5b --asset-only
```

`final.diff` applies to an isolated index at fb816633, preserving the
five original simulation patch entries and adding the experiment sources.
No tracked production C++ edits. Linux Vulkan only; Windows/D3D12 and
CLion inspection unrun. Test timings are not performance comparisons.
