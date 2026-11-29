# HRC pilot — fresh-session handoff (2026-11-26, after the cleanup/review pass)

Branch/worktree: `hrc-pilot-scalar-floor`
`/home/bek/.local/share/opencode/worktree/4bb70a/hrc-pilot-scalar-floor`
HEAD: `d1e0c71c`, **nothing pushed**. Working tree has one pre-existing deletion:
`docs/superpowers/plans/2026-11-26-hrc-session-handoff.md` (the previous handoff,
superseded by this one). Do not treat that deletion as new work.

This is the resumption index. Read it, then `AGENTS.md`, then only the code/doc
sections for the next task. The user's latest visual and performance verdict is
the primary acceptance signal; automated tests are necessary but not sufficient.

## 1. Working rules that still hold

- **Flash implements natively**: edit, build, run the game, capture, test,
  commit. Do not delegate production edits to Sol unless the user explicitly
  asks. Oracle remains the read-only design/attribution lane.
- Follow `AGENTS.md`: `scripts/format_cpp.py --mode fix`, then Check,
  `scripts/check_semantic_style.py --files …`, logical paragraphs, section
  headers, `PPR_RETURN_*_ON_FAIL`, no silent failures.
- Do not push. Commit coherent areas separately with measured/visual evidence.
- The user accepts lower precision if the image is more pleasant, but **does
  not accept visible boundary/ringing/colour artifacts**. “Pleasant” is decided
  by the user's eyes, not by a mean-image metric.
- The user will validate visually. Do not claim a visual fix from tests alone.

## 2. Current HRC architecture (accurate at `d1e0c71c`)

- 1024² native cells; 512² published probes; each probe aggregates a **2×2
  native-cell footprint**. Feedback CH is 32 B/probe (order-4, m4 zeroed);
  display CH is Format C (28 B/probe: RGBA16F DC+luminance texel + 20 B signed
  AC/BF16). Both are 512² and rotate accepted/candidate together.
- Solve order: source/medium → trace L0–L1 → up L2–L9 → sky terminal → down
  L9→L0 → draw (eight 45° sectors, two per quadrant) → bridge. Top level is
  **9**. Cold solves four quadrant planes; warm accepted attempts rotate one
  quadrant. There is **no `hrcAccumulate`** and **no separate per-sector filter
  pass** anymore.
- `hrcBridgeCH` is the remaining spatial window: it gathers the four native
  cells around each 512² probe and sums their eight sectors. All-open probes
  reuse the raw projection; fully dense probes publish the local incident box
  (zero AC); mixed probes project only their open taps. This 2×2 gather is the
  “filter window” the user now wants removed/evaluated.
- Display consumers: terrain `sampleFineCH`/angular mean, the background
  five-lookup DC cubic, material/specular readers, inspection. The background
  cubic and the terrain CH readers are per-screen-pixel, not grid-resolution.
- `ReconstructionPass` keeps 4× temporal supersampling: the whole stage-A
  raster (grid, triangles, backdrop, culling) now consumes the jittered scene
  snapshot; logical history stays unjittered. MSAA-off (1×) is a debug path
  (“not the shipping image”), but it is what the user is testing and profiling.
- The screen-space particle surface has two separable smoothing bundles at the
  scene raster. At 1× that raster is full-res, so its textures are 4× the 4×
  size. If allocation fails, `prepareParticleSurface` now skips the lane for
  the frame (warning + backoff) instead of failing the frame. The user
  confirmed this fixes the MSAA-off crash.
- Accepted feedback stays instantaneous and world-addressed; no display EMA or
  TAA history is used for the lighting field.

## 3. What is committed in this pass

Review/remediation:
- `33fa14cf` independent Astra review (0 critical, 5 high, 8 medium, 4 low).
- `c34bd65e` Oracle contracts for the review.
- `7d1b0010` removed the duplicate intrinsic-source plane, cold sector upload,
  held-inspection slot mismatch, timing/scene-fence mismatch, profiling retry
  storm, stale comments/codemap.
- `4ab147ae` contained RGB9E5 overflow (clamp + Fine record 7), validated
  particle metadata/ranges, made `hasPublishedCells` mean accepted-only,
  retained accepted source/thermal owners for holds, extended world retirement
  through inspection C, fixed display hemisphere sign, saturated Q16 fill via
  CAS, removed the particle-derived cold reset.
- `736c9506` deleted the unused CH Lanczos fitter, dead operation constants and
  orphan bin accessors.
- `a461d097` proved test publication extents; `63d8a0a6` removed unused
  material-optics/roundness probes; `bf383674` restored the dense/mixed/
  raw-feedback bridge oracle; `85116003` pinned RGB9E5 clamp/report.
- `4b7622f2` jittered the whole scene raster (H5), so the resolve and the scene
  agree.
- `0a38857d` graceful particle-surface allocation failure (MSAA-off crash).
- `d1e0c71c` relaxed release-only cohort texel tolerances to 5%; labels, zero
  texels, integral bounds and the isolated droplet stay strict.

Validation at this HEAD:
- `clang-dev` builds; the full routine matrix passed **69/69** before the last
  test-only/particle-fallback edits. After those edits, `scalar`, `codec`,
  `material`, `settlement` pass in dev.
- `clang-rel` builds; `world_lighting_material` passes the relaxed cohort, but
  `terrain_relief_stepped_height_shifts_a_native_pixel_ramp` flaked once in
  three runs with a wildly different readback (`0.00000` vs `-0.384`), not a
  tolerance edge. Treat that as an open release-only investigation, not a pass.
- The user confirmed the MSAA-off crash is gone.

Still open from the review: dedicated regression tests for H3 (accept A /
discard B / hold A with distinguishable tables), H4 (C-fence retirement),
M4 (fill saturation), M1 (signed m1 sign); the L4 test-accessor boundary; the
L1 `probeTerrainPaletteABI` move to a test shader. None of these fixes the
visual problem below.

## 4. Aliasing / encoding work: what was tried and why it did not settle it

All of these were measured or modelled; do not repeat them without new evidence.

- **Per-sector 4:1:1:1:1 filter** (`638b691a`): no pillar/wedge win, +0.4 ms,
  +96 MiB. Reverted in `4a97b1fd`.
- **Dense `[1,7,7,1]/16` footprint** (`2cc2173d`): 19% model knee reduction,
  selected-face cliff and two-cell knots remain. Reverted with the filter.
- **12-sweep Jacobi diffusion**: pillar knee improved but contrast collapsed
  (55.8–94.8% of the needed floor). Rejected.
- **One-sided medial continuation**: 624 variants; none passed same-side and
  switch gates. Rejected.
- **Background six-lookup cubic** (`24b90132`): kept. It reduced the background
  knee ~63% at +0.024 ms. It is a **candidate for the boundary ringing/halo**
  the user now sees; A/B it before assuming it is innocent.
- **Format C** (`538787f7`): kept for storage/reader cost, but the user's latest
  high-contrast artifacts put the CH display representation itself back in
  question. Do not treat Format C as sacred.
- **256² full solve + jitter + EMA/TAA**: rejected. 22.08M main-pass records vs
  24.38M warm (9.4% fewer), 4.24× fewer only against cold; central estimate
  8.60 ms; coarsening feedback fails the no-transport-change gate; EMA lag.
- **OctaOctree**: rejected as a solver (per-scene learned radiance, ~1 h/scene).
  Only the display-only DC@512 + AC@256 storage split was noted, not adopted.
- **Screen-space jitter + TAA of the published field**: mean-image knee −9/−19%,
  median frame only −7/−5%, static fluctuation 9–10×, wedges unchanged; the
  selected-face cliff survives. Not implemented as a fix.
- **Grid-space bilateral**: 41/39% knee reduction, but plain masked 3×3 blur was
  38/41%; the guide added no consistent benefit and both retained only 17.8% of
  contact-shadow contrast. Not implemented.
- **Dropping level 9**: saves ~0.42 ms warm but loses consequential coarse
  occlusion/energy (analytic corridor 0→1 sky radiance). Kept level 9.

The honest lesson: the aliasing work repeatedly softened or modelled the field
without removing the **boundary/encoding** error. The user's verdict has
consistently overruled the mean-image metrics.

## 5. The user's latest findings (the starting point for the fresh session)

Three captures, all `ppr_frontier:lighting_lab`, seed 42, sky hour 8, Bloom off,
**4× MSAA unchecked (1× pixel debug)**, maximized window:

- `out/build/clang-rel/game/captures/ppr-2026-11-26-123226-ppr_frontier-lighting_lab-s42.png`
  camera `(255.119, 170.684)` m, half-height `1.319` m.
- `.../ppr-2026-11-26-123345-...png`
  camera `(270.360, 83.680)` m, half-height `3.243` m.
- `.../ppr-2026-11-26-123415-...png`
  camera `(316.021, 200.905)` m, half-height `3.584` m.

What they show (user's description, confirmed by inspection):
- Close to surface boundaries, the probes ring and take incorrect colours even
  where contrast is not high.
- The user attributes this to a **filter window merging probes with the cell
  below** and proposes removing that filter. Note: the separate per-sector
  filter pass is already gone; the remaining 2×2 native-cell gather in
  `hrcBridgeCH`, the dense incident box, the terrain bilinear CH reader and the
  background cubic are the candidates. The rectangular/blocky look in the
  second capture may also involve the screen-space particle surface or the 1×
  scene crop, not CH alone.
- The probe encoding fails in many places at high contrast; the user says this
  was not visible before HRC because the particles branch did not use CH.
- **Performance**: at maximized window and pixel ratio 1, this HRC worktree is
  about **2× slower** than the particles branch. HRC should scale mainly with
  grid resolution, not screen resolution. This is a serious regression on top
  of the visual issues.

## 6. What to do first in the fresh session

1. **Profile before touching the solver.** Use the `nsight-systems` / PIX
   skills at the same maximized window, pixel ratio 1, both branches and the
   same pose. Decompose:
   - HRC solve (source/trace/up/sky/down/draw/bridge) — expected grid-fixed;
   - display readers (terrain CH, background cubic, material/specular,
     inspection);
   - Hable 4× resolve/history and post;
   - screen-space particle surface (full-res scratch at 1×);
   - scene raster/backdrop/MSAA-off path.
   Record median/IQR, not label medians. Find which part doubles before
   changing design.
2. **Reproduce the three poses with explicit settings** (MSAA off, pixel scale
   1, Bloom off, sky 8) and capture HRC vs the particles branch. Toggle one
   layer at a time (terrain, background, particles, post) to isolate the
   rectangular/ringing artifacts.
3. **Test removing the 2×2 gather** in `hrcBridgeCH` as a controlled display
   experiment: use the native cell under the probe centre (or the nearest
   surface cell) instead of the four taps; keep feedback raw. Compare the three
   poses. This directly tests the user's filter hypothesis. Expect more
   aliasing; decide by eye.
4. **Test a direct display representation**: bypass the CH fit for display
   (eight raw sector integrals, or DC-only with the centre cell) while keeping
   CH for feedback if needed. The high-contrast ringing is a CH fit/quantization
   symptom; a direct path is the cleanest falsification.
5. **A/B the background cubic** (cubic off, plain bilinear/nearest) at the same
   poses; it may contribute the halos near silhouettes.
6. **Only then** consider changing storage/encoding or the solve. Do not
   re-open the rejected filters/EMA/256²/OctaOctree without new measurements.

## 7. Do-not-repeat list

- Do not reintroduce the per-sector filter, `[1,7,7,1]` footprint, 12-sweep
  diffusion, one-sided continuation, bilateral filter, reader/background EMA,
  256² jitter+EMA, or OctaOctree as a solver.
- Do not claim a visual fix from a mean-image knee, a model, or a passing test.
  The user's eyes decide.
- Do not treat Format C, level 9, the unfiltered bridge, the background cubic or
  the 2×2 gather as untouchable. The review's “keep” list predates the latest
  screenshots.
- Do not relax tests further without visual validation; the 5% cohort tolerance
  is already a deliberate acceptance of release-only FP16 drift.
- Do not reintroduce the scalar accumulation pass or the test-only source plane.

## 8. Key files and commands

Shaders:
- `assets/shaders/world_lighting_hrc.slang` — source/medium, trace/up/sky/down,
  draw sectors, `hrcProjectCH`, `hrcDisplayFaceIrradiance`, `hrcContainPacked`,
  bridge.
- `assets/shaders/world_lighting_hrc_interval.slang` — `TaggedRay`, `overTagged`,
  `integrateCell`.
- `assets/shaders/world_lighting_ch.slang` — CH codec/angular mean.
- `assets/shaders/grid_background*.slang` — five-lookup cubic and coverage.
- `assets/shaders/grid_tiles.slang`, `hable_temporal.slang`.

Pass:
- `lib/engine/app/renderer/App.Renderer.WorldLightingPass.{cppm,cpp,Transport.cpp,Projection.cpp}`
- `lib/engine/app/renderer/App.Renderer.GridPass*`
- `lib/engine/app/renderer/App.Renderer.ReconstructionPass.cpp`
- `lib/engine/app/App.Application.Editor.cpp`

Docs:
- Review: `docs/superpowers/reviews/2026-11-26-hrc-shading-review.md`
- Decision/evidence: `docs/superpowers/plans/2026-11-26-ch-publication-redesign.md`
  and `docs/superpowers/evidence/2026-11-26-ch-temporal-model/`
- Contracts: `docs/superpowers/plans/2026-11-26-hrc-review-contracts.md`

Commands (Linux, from the repo root):
```sh
cmake --build out/build/clang-dev --target engine.tests.app app.game -j 8
cmake --build out/build/clang-rel --target engine.tests.app app.game -j 8
DISPLAY=:0 ctest --test-dir out/build/clang-dev -j4 --output-on-failure -LE gpu_validation
DISPLAY=:0 ctest --test-dir out/build/clang-dev -j1 -R 'engine[.]tests[.]app[.]world_lighting_' --output-on-failure
python scripts/format_cpp.py --mode fix
python scripts/format_cpp.py
python scripts/check_semantic_style.py --files <changed.cpp>...
```

Game captures go to `out/build/clang-rel/game/captures/` with a `.txt` sidecar;
the sidecar records camera/zoom/world but **not** MSAA/pixel scale/bloom/sky —
record those manually in the new evidence.

## 9. Bottom line

The cleanup/review pass fixed real correctness and lifetime bugs, removed dead
state and made MSAA-off nonfatal, but it did **not** fix the visual quality.
The remaining work is an attribution problem first (profile the 2× screen-space
cost; isolate boundary ringing/colour from the 2×2 gather, the CH fit, the
background cubic and the particle surface) and only then an implementation
problem. Start by reproducing and measuring, not by another filter.
