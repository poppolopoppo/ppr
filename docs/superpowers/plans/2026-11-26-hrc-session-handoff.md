# HRC pilot — session handoff (2026-11-26)

Branch `hrc-pilot-scalar-floor`, HEAD `2cc2173d`, tree clean, **nothing pushed**.
Worktree: `/home/bek/.local/share/opencode/worktree/4bb70a/hrc-pilot-scalar-floor`
(Linux host, RTX 2080, driver `620.73.04` after the 2026-11-26 reboot).

This file is the resumption index. Read it, then `AGENTS.md`, then only the
plan sections relevant to the next task.

## 1. How to work in the next session

- **Flash is the implementer, natively.** Edit, build with
  `cmake --build --preset clang-dev` / `clang-rel`, run the game, capture,
  test, commit. Do **not** delegate implementation to Sol unless the user
  explicitly asks.
- **Oracle** (read-only design/attribution lane, Astra high) is used on
  request for model decisions and image/measurement attribution. It may write
  plan/evidence documents and Python experiments, never engine sources.
- Follow `AGENTS.md`: format gate (`scripts/format_cpp.py --mode fix`, then
  Check), `scripts/check_semantic_style.py --files …`, logical paragraphs and
  the three-line section headers, `PPR_RETURN_*_ON_FAIL`, no silent failures.
- Commits are imperative, measured, and separate per coherent area. Never push.

## 2. Validation lanes and commands

- Routine: `ctest --preset clang-dev -LE "gpu_validation|matter_long|diagnostic"`
  (58 entries, ~18–20 min).
- GPU validation: `ctest --preset clang-dev-gpu` (15 entries, ~15 min).
- Focused scalar leaves live in `app/world_lighting_scalar_extra` (label
  `diagnostic`, so opt-in only). Run from the build asset dir:
  `cd out/build/clang-dev/lib/engine/tests/app && LSAN_OPTIONS="suppressions=<repo>/cmake/sanitizers/nvidia.lsan.supp" ./engine.tests.app --filter <path>`.
  Exit 1 from the LSan dbus/nvidia report is expected outside CTest.
- `app.game` needs a display: `export DISPLAY=:0` before launching.
- The diagnostic timing leaf (`app/world_lighting_scalar_diagnostic/scalar_pilot_full_size_timing_probe`)
  prints `HRC_SCALAR_STAGES`; use it for per-stage GPU medians, not as the
  frame budget.
- Known flake: `engine.tests.core` can trip its watchdog inside the matrix on
  the deliberate stack-overflow leaf; it passes standalone. Re-run it alone
  and record both results rather than treating it as a regression.
- `game.tests` (~160 s) contains the Panel/UI unit tests, including the
  Performance-panel reproduction/screenshot leaf.

## 3. What the HRC pipeline is (current model)

Data model: every interval entry is a `TaggedRay { l, t, o }` (radiance,
transmittance, coverage); `overTagged(near, far) = { near.l + near.t·far.l,
near.t·far.t, … }`; a cell is integrated analytically
(`l = source·(1−e^{−σL})`, `t = e^{−σL}`). Pyramid levels 0–9:
`kHrcTop = 9`, level `L` has `512 >> L` probes/row and `2 << L` directions.

Solve-exclusive passes, in encoding order (`App.Renderer.WorldLightingPass.Transport.cpp`):

| Pass | Role |
|---|---|
| source | per-cell medium: σ, intrinsic emission/thermal, transmissive scatter, opaque flag, display incident + exposure cache |
| trace (levels 0–1) | the only ray-marching pass; DDA over native cells, integrates source + dense-cell gather per hit; writes `TaggedRay` intervals |
| up (levels 2–9) | merges child intervals into parents (`overTagged`, 50/50 blend for odd directions); dispatch-bound |
| sky (top level) | `t × analytic sky integral` for the top boundary |
| down (9→0) | propagates coarse radiance to finer probes (`near.l·cone + near.t·parent`) |
| draw (per cell, per quadrant) | cell outgoing radiance in two 45° sectors: `local.l·2π/8 + local.t·transport`; also writes dense-cell display incident |
| accumulate | sums the four quadrant buffers into `g_hrc_result`; **test seam only**, no display/feedback consumer |
| filter | per probe × 8 sectors: 4:1:1:1:1 cross with border renormalisation; feeds the bridge |
| bridge | projects the 8 filtered sectors into the CH; writes feedback CH and the display DC/AC |

Two CH publications share the accepted/candidate rotation:
- **feedback CH** (32 B `PackedCH`, order-4, order 4 Nyquist-zeroed) — read only
  by the transport gather and the inspection field views;
- **display CH** (Format C, 28 B/probe = RGBA16F DC+luminance texel + 20 B
  signed AC record) — read by terrain `sampleFineCH`, background, overlay.

Bounce model (accepted): dense cells publish **zero** per-cell scatter and
bounce through the **incident-side hit-face gather**; transmissive media keep a
smooth per-cell scatter `fill·albedo·priorDC`; solid cells additionally publish
their **incident field** into the display CH (exposed-face cache + jump-flood),
so walls are visible instead of black.

## 4. Delivered this session (commit map, newest first)

- `2cc2173d` — filter/bridge budget reduction (filter 0.527→0.472 ms,
  bridge 0.678→0.336 ms, −48 MiB scratch), footprint unchanged.
- `7154cf6d` — `Scene.Prepare/Finalize`, `Post.Prepare/Finalize` GPU markers;
  `docs/profiling.md` records the capture recipe.
- `1cc66e0a` — docs: probe-publication jitter/EMA measured and rejected.
- `ac96c207` — docs: pillar-quad model deferred by the user.
- `08f2404b` — docs: buried-fill candidates rejected (contrast/continuity).
- `638b691a` — per-sector filter active (bridge consumes filtered sectors).
- `24b90132` — background DC six-lookup luminance-bounded cubic
  (knee −62.9 %).
- `538787f7` — display CH split: Format C (28 B/probe, 14 MiB/pair).
- `e69bb0f2` — docs: reader + display-format decision.
- `bdd9159e` — Performance panel owns the reproduction block + screenshot
  action (moved from Display; Debug-menu shortcut), release-safe `.txt`
  sidecar with path + reproduction lines.
- `3ccfc6d1` — docs: CH temporal/spatial model evaluation.
- `c798f0d8`, `bf418a61` — screenshot button and copyable reproduction block.
- `dc790b93` — radiance overlay evaluates the probe toward the pixel
  (opposite-direction radii 1.80×; was isotropic by spec).
- `0e4219e6` — P5 overlay modes (`off/probes/source/scatter/transport/sigma/ownership/occupancy/ch_ac`,
  later `radiance`).
- `3ba0935b`, `321f044f`, `048f03c7` — P4 closure: fixed 45° world tilt
  relief, six-lookup background cubic, anisotropy DC/bounds/bit gates.
- `21fdee6e`, `fc0ba092`, `f27abf1a`, `374975b6` — P4 data/ABI (ARH bake,
  128-byte palette, reconstructed-rate sampling, AO/roughness/height).
- `0d1096a1` — restored directional wall bounce (dense gather; open-room
  1.25× → 2.78×).
- `a63b9a68` — P3 opacity uplift (the migration multiplied σ before; the plan
  says opacity).
- `afe3ab1e` — sink predicate by σ + CH tap rejection polarity.
- `9ab1d26d` — retired RC path removal; `08e35eef` — window LSan GLX fix;
  `19957c18` — resumable projection setup + cell-size admission.
- `5c96bdc6`, `c133e238`, `272258f2`, `c6657a88` — P3 assertions, sink/media
  coverage, binding manifests, model GPU gate.

## 5. Measurements worth keeping

Stage medians (GPU, current build, colony view, nsys labels):

```
Hrc.Up 1.96 | Hrc.Draw 1.78 | Hrc.Filter 0.47 | Hrc.Trace 0.46
Hrc.Down 0.32 | Hrc.Bridge 0.30 | Hrc.Accumulate 0.17 | Hrc.Source 0.14
Scene.Prepare 0.10 | background 0.19 | terrain opaque 0.07 | translucent 0.05
```

Frame budget chain (matched pairs): pre-aliasing **8.370 ms** → before
optimization **10.563** → optimized **9.039**; order-balanced pairs saved
0.337–0.507 ms; whole-frame recovery inconclusive against 2.0–2.5 ms IQR.
Background −5.8 % and terrain −3.3 % versus the pre-Format-C baseline.

Quality metrics: background penumbra knee p95 **0.002638 → 0.000979 Y**
(−62.9 %); pillar probe-line p95 **0.006319 → ~0.00513 Y** with the shifted
footprint (−19 %, contrast 95.6–98.7 %); P4 relief oracle max error
0.06063 px vs 0.14 px; P4 anisotropy DC 21/21 bit-identical, 20/20
specular bits, drift +0.000001 %.

## 6. Open work, prioritized

1. **Per-pass GPU decomposition (authoritative).** Nsight label spans are not
   enclosing ranges (a parent label can be shorter than a child), so summing
   them understates coverage (44.6 % per frame median). Use the engine's own
   timestamp pairs (`Renderer::beginGpuTiming_`, `PerformanceWidget::gpuPasses`).
   A one-line temporary dump of those samples would settle whether any GPU work
   is untimed. Known capture config: `--trace=vulkan,vulkan-annotations,osrt`,
   device `--gpu-validation=true`, and **never** `--core-validation=true`
   (it starves the queue and inflates the submission window).
2. **Keep or drop the per-sector filter.** It costs ~0.47 ms (vs 0.072 scalar)
   for the transported smoothing. Dropping it lands the frame near the
   pre-aliasing budget; keeping it keeps the smoother shadows. User decision
   pending.
3. **Opaque-pillar quads** (deferred by the user): 2-cell display quads on
   thick terrain. Rejected: 12-sweep diffusion (7/8 faces below 82 % contrast)
   and 624 rim-continuation variants (same-side/switch steps fail). Active:
   shifted `[1,7,7,1]/16` footprint. Remaining option: a display-only
   front-face light model (room light on the camera-facing side), which needs
   the four-sided directional measurement Oracle specified.
4. **Coverage the plan names but the suite lacks**: medium truth table (8
   rows), role publication/lifecycle, stop-policy matrix (zero/full/half/
   grazing chords + the `L=65408` packing-threshold pair), CH boundary/halo
   (normalization, 1-cell strip, sink vs particle), alternating-sector
   `sin4`/DC conservation.
5. **Verification debt**: linear RGB9E5-step image equality for Format C,
   native incident-light attribution, live four-attempt warm toggle,
   feedback-byte equivalence, pan/stop + four-phase temporal stability (rig
   lacks phase-tagged/native-R readback), the +2 % frame gate (inconclusive),
   and Windows/DXIL/D3D12 (unrun; `dxc` missing).
6. **Final matrices at HEAD** after the CH/format/filter changes; the last
   58/58 and 15/15 were reported for `2cc2173d` by the implementation lane,
   with focused re-runs green here.

## 7. Gotchas

- Display CH and feedback CH are separate pairs; never feed the display fill
  back into the transport prior (the gather would double count).
- `hrcFilterCells` writes filtered **sectors**; `g_hrc_result` (accumulate) is
  a test seam only.
- Dense cells: scatter 0 + hit-face gather; media: scatter; solid display
  incident is display-only.
- Format C: RGBA16F DC+luminance texel + 20 B AC (orders 1–3, BF16 step);
  order 4 is the Nyquist bin of the 8-sector fit and is always zero.
- The per-sector filter uses shared halo reads; keep the 4:1:1:1:1 order and
  border renormalisation if touching it.
- Screenshot system: Performance panel → Visual reproduction block +
  **Save screenshot (PNG)** (also Debug menu). Writes `captures/*.png` plus a
  same-stem `.txt` sidecar with the absolute path and world/seed/edge/camera/
  zoom; info logs are compiled out at the release `WARNING` threshold, the
  sidecar is the release-safe record.
- The game needs `DISPLAY=:0`; profile/report tooling lives under
  `~/.local/nvidia/nsights-system/target-linux-x64/`; harness recipes are in
  `docs/profiling.md` and `out/diagnostics/…`.
- Evidence dirs under `out/diagnostics/` are scratch; Oracle's committed
  experiments live in `docs/superpowers/evidence/2026-11-26-ch-temporal-model/`.

## 8. Where the code is

- Shaders: `assets/shaders/world_lighting_hrc.slang` (solve, display fill,
  filter, bridge), `world_lighting_hrc_interval.slang` (TaggedRay,
  integrateCell), `world_lighting_codec.slang` (PackedCH, Format C record),
  `world_lighting_ch.slang` (CH fit/decode, `angularMean`), `grid_tiles.slang`
  (terrain shading, `sampleFineCH`, background reader entry), `world_lighting_material.slang`
  (BRDF + CH irradiance/anisotropy), `world_lighting_inspect.slang` (all overlay
  modes incl. directional radiance).
- Host: `App.Renderer.WorldLightingPass.Transport.cpp` (solve encoding,
  bindings, budget stages), `…Pass.Projection.cpp` (roles/occupancy),
  `…Pass.cpp` (inspection, exposure overlay), `App.Renderer.GridPass.*`
  (terrain/particle passes, palette), `App.Application.Editor.cpp` (frame
  stages A/B/C, markers), `game/Game.Application.cpp` (screenshot plumbing,
  reproduction assembly), `lib/engine/app/ui/widgets/App.UI.Widgets.{Display,Performance}`,
  `game/ui/ColonyPanel.cpp` (Performance window, Debug menu).
- Plans: `docs/superpowers/plans/2026-11-24-explicit-terrain-transport.md`
  (P0–P6), `-hrc-implementation-checklist.md`, `2026-11-25-p4-shading-rewrite.md`,
  `2026-11-26-ch-temporal-model-evaluation.md` (reader/format/quad decisions),
  `2026-11-25-p4-vulkan-qualification.md`, `2026-11-25-p5-vulkan-qualification.md`,
  `2026-11-26-p6-vulkan-qualification.md`.
