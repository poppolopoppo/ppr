# Shading-inversion height/normal — design (2026-11-05)

## Intent
Make the lit render reveal the structure the albedo depicts. Crystals
(uranium_ore, emerald, the shard family) and salt currently read smooth /
mushy even though the detailed source clearly paints facets, seams and
per-shard gradients. The fix must model the heightfield, not add edges: the
normal map has to be the one that re-lights the flat albedo back into the
detailed source appearance.

## Root cause (validated)
- Lit result = `albedo_flat × shade(N, light)`.
- The pipeline already owns the target appearance `I` (pre-flatten,
  post-signature 512 detailed albedo) and the flat albedo `ρ`
  (`flatten_albedo(I)`). The correct normals satisfy
  `ρ · shade(N, l) ≈ I` — an inverse-rendering problem with an exactly
  computable target.
- v6 and the seven mocks instead hand-engineered DoG bands of flattened
  luminance and matched only a scalar magnitude (mean `|n.xy|`) to the
  default pack. That proxy cannot encode surface orientation; interiors
  collapse to plateaus and the lit look is mush.
- Evidence: rendered normals vs source shading correlation is ≈0 for the
  shipped chain; a crude linearized SfS spike already reaches
  +0.63…+0.74 on emerald/salt/basalt. (Marigold depth/normals — SOTA
  scene-geometry family — is near-flat on texture images, p99 slope
  0.01–0.14 vs 0.5–1.3 needed: not applicable; documented, rejected.)

## State of the art
Chord (SIGGRAPH Asia 2025), HiMat, Teamwork all use generate-and-estimate:
a learned image-conditional predictor estimates SVBRDF maps (normal
included) with cross-map consistency. We cannot train/obtain that predictor
here, but our data provides the exact pair the estimator would need, so a
classical inverse-rendering solution is the faithful in-house equivalent.

## Goals
- Per material, recover a periodic height whose Lambertian relighting of the
  flat albedo reproduces the detailed source shading.
- Shard/facet boundaries and rims appear where the source shading places
  them; no synthetic stamps, no added masks, no hand-tuned frequency bands.
- Keep albedo, opacity, emissive, roughness, transmittance, fog byte-identical.
- Deterministic, toroidal (3×3-tile seamless), CPU-feasible per material.

## Non-goals / anti-goals
- No new geometry or edges stamped from masks.
- No reliance on pretrained normal/depth models (proven unsuitable at
  texture scale).
- No per-material hand-authored structure parameter lists (only solver
  hyperparameters shared across materials).
- Do not change the depth-anchor contract semantics silently.

## Approach chosen (option 1)
Joint light + height inverse rendering from the `(I, ρ)` pair.

Unknowns per material: height `h` (512², torus), light `l` (3), ambient `a`,
shading exponent `γ`.

Forward: `s = a + (1−a) · max(0, n·l)^γ`, `n = normalize(−∇h·k, 1)` with the
existing world-height scale; target `s_target = log I_lum − log ρ_lum`
(high-passed at the flatten radius, i.e. the un-baked lighting).

Solve by alternating:
1. Given `h`, estimate `(l, a, γ)` robustly (Huber) over pixels.
2. Given `(l, a, γ)`, compute per-pixel target slope correction and solve
   the update `Δh` by FFT Poisson integration (`min ‖∇Δh − δ‖² + λ₁‖∇²Δh‖²`)
   — periodic, deterministic, Gauss-Newton-like.
3. Multi-scale: initialize from the existing v6 height, refine coarse→fine.
Robust loss (`Huber`/Tukey) downweights cast shadows/speculars that a height
cannot represent.

Height-derived channels (height/ao/cavity/wetness/material_id) consume the
same solved `h`; normals are computed from the solved `h` and solved light
scale (no bisection-to-anchor distortion, except a bounded sanity clamp if
mean `|n.xy|` leaves `[0.6×, 1.6×]` the default-pack anchor).

## Rollout / gating (objective)
- Phase 1: signature materials (uranium_ore, autunite, copper_ore, iron_ore,
  wolframite, azurite, fluorite, crystal, clear_quartz, diamond, emerald,
  ruby, sulfur) + salt.
- Phase 2: every other material behind an automatic gate — adopt the solved
  height only if `corr(relight(ρ,h,l,a), I)` improves over v6 by a margin
  (proposed: ≥ +0.10 absolute and ≥ 0.5 absolute value); else keep v6.
- Per-material QA table logs: corr before/after, mean `|n.xy|` before/after,
  solver iterations, light/ambient/gamma.

## Acceptance criteria
- Phase-1 materials: relight-vs-source corr ≥ 0.8 (or ≥ +0.25 improvement
  where the source is ambiguous), and visibly faceted in viewer screenshots.
- Stones/bed materials do not regress (gate enforces).
- 63 materials export; only height-derived channels change (378 files max);
  default pack 0 changed; byte-identical re-export; fingerprint
  `6dbee66b47a65ebc` unchanged; seam ratio in line with current.
- Viewer regenerated; engine closeups re-run.

## Left to the builder
- Exact solver hyperparameters (λ₁, robustness threshold, iteration counts,
  multiscale schedule) and runtime budget.
- Whether to expose `γ` (sRGB-ish shading) or fix it.
- Handling of materials with almost no shading contrast (gate handles).
- CHANGES_PPR.md v10 entry and QA artifact format.
