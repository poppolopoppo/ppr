# Particle surface unification plan

Status: accepted plan for gpt6.2-sol implementation (high effort). Oracle-authored,
read-only; no repository behavior was changed while producing it.

## 0. Facts the plan is built on

- The field pipeline is `grid_tiles.slang`: marker → label selection → attribute
  accumulation → two separable world-space smoothing passes → per-scene-sample
  four-tap composite, with `grid_particle_density.slang` holding the
  kernel/occupancy/marker math and `grid_particle_native.slang` the conic record
  and shape constants.
- Only the liquid phase is admitted today (`deriveParticleSurfaceLane_` at
  `App.Renderer.GridPass.ParticleSurface.cpp:124-195`, `particleMaterialPhase`
  in the shader). Solids take the direct path `vertexParticleSolidLiquid` →
  `shadeSolidLiquidReactive` (rounded-square SDF rim, per-pixel terrain
  complement, per-pixel CH/refraction), drawn by `renderGpuParticleClass_` for
  the `opaque` and `optical` classes.
- `ParticleSurfaceConstants`/`ParticleSurfaceFrame` carry `m_phase_mask`;
  `GridPassSwitch` carries `surface_phase_mask`. `ParticleCullKey` and
  `ParticlePrepareFrame` carry the same mask.
- `particleSurfaceComposite` unconditionally calls `visibleSurfaceResponse(true,
  …)` (liquid) with `CH{}` and `resolved=0`.
- The accumulation uses `liquidSurfaceSampleAt` only; the two attribute targets
  are declared with a documented capacity of three ("the third entry is the
  solid phase's thermal attachment when it migrates", `particleSurfacePipeline_`).
- The composite draws at half window resolution (`makePresentationGrid`:
  `resolved = ceil(window/P)`, `raster = ceil(resolved/2)`), per scene sample,
  with MSAA AA.
- The solid amplitude/rim path is mirrored by ~10 CPU probes in
  `App.WorldLighting.Material.Tests.cpp`; the lane is exercised end-to-end by
  `runDensityCohort` there.
- Production always calls `prepareParticleSurface`
  (`App.Application.Editor.cpp:2108`). Fixtures mostly do not — they draw the
  direct liquid/solid path.

## Q1. Target architecture

Keep the existing field pipeline; do not invent a new reconstruction. Admit both
phases into it; make the phase select the metric and the material response; delete
the direct solid/liquid draw path entirely (keep only gas direct).

Per frame, one field for every non-gas particle row:

1. marker — unchanged (nearest centre + material + energy, `R16`-style record at
   `1.7071` raster samples).
2. selection — winning label, with eligibility now defined as "this row's
   profile contributes positive weight at some quadrature point" (same function
   as accumulation), depth = minimum radial conic `rho²`.
3. accumulation — `Q(rgb=Σw·base, a=Σw)`, `G(rgb=Σw·normal, a=Σw·α_p)`,
   `T(rgb=Σw·thermal, a=0)`; weight = phase profile
   (`s((1-rho)/band) · √det · A_phase`), `rho` from the disk metric (liquid) or
   the rounded-square SDF coordinate (solid).
4. smoothing — unchanged two separable label-masked Gaussian passes, extended to
   filter `T` with the same mask/weights.
5. composite — per scene sample: `C = max(B, F)`, one deferred response selected
   by the winning label's palette phase, premultiplied once, drawn at each
   class's existing scene slot.

No size split. A size threshold would reintroduce a second boundary rule and a
popping radius at exactly the zoom where the two representations disagree; the
presence marker already owns the sub-pixel regime for both phases.

Ordering stays marker → selection → accumulation → filters → composite: the
marker is label-independent and first so it can share the synthetic depth buffer
with selection, and the composite stays per class at its existing slot relative
to terrain draws.

Fixtures gain one mandatory step: a particle frame must call
`prepareParticleSurface` before drawing, because the direct fallback no longer
exists. `renderSolidLiquidParticles` returns `operation_not_permitted` when rows
are prepared and the lane is admitted but the field was not encoded in this
submission (visible failure instead of silent disappearance).

## Q2. Boundary, coverage, alpha

### 2.1 One normalized shape coordinate, two metrics

Add to the vertex (`particleConicMetric` in `grid_particle_native.slang`, filled
by `particleVertexCommon`):

```
// M = scaled conic (already · 1/R²); S = sqrt(M) so q = S · world_offset is dimensionless.
sdet  = sqrt(max(a·c − b·b, 0));
denom = sqrt(max(a + c + 2·sdet, 1e-20));
s00=(a+sdet)/denom; s01=b/denom; s11=(c+sdet)/denom;      // passes as float3
sqrt_determinant = sqrt(a·c − b·b)  (the record's value, unchanged)
```

`particleVertexCommon` surface branch already computes the scaled conic; add
`output.shape = float4(s00,s01,s11, sqrt_det)` and keep
`output.conic = float4(a,b,c, sqrt_det)` for selection depth.

In `grid_particle_density.slang`:

```
float2 particleDensityShapeOffset(float2 offset, float3 shape);   // S · offset
float  particleSolidDistanceQ(float2 q);                          // rounded-square SDF, q units
float  particleDensityRho(float2 offset, float3 conic, float3 shape, bool solid) {
    if (!solid) return sqrt(particleDensityRhoSquared(offset, conic));   // bit-identical to today
    return 1.0 + particleSolidDistanceQ(particleDensityShapeOffset(offset, shape));
}
float particleDensityWeight(offset, conic, shape, sqrt_det, solid) {
    float rho = particleDensityRho(...);
    if (!(rho < 1.0 - kParticleDensitySupportClosure)) return 0.0;
    float t = clamp((1.0-rho)/kParticleDensityBandFraction, 0, 1);
    return t*t*(3-2*t) * sqrt_det * (solid ? kParticleDensityAmplitudeSolid : kParticleDensityAmplitude);
}
```

Why this exact coordinate:

- In `q` space the rounded square's support is exactly 1 (half extent `a/R =
  1.0`, corner `c/R`), the same as the disk's, so the existing quad extent
  (`radius·(kParticleSurfaceRadiusScale·conic_support) + pad`) and the
  `kParticleConicSupportMaximum` bound stay valid with no geometry change.
- `rho = 1 + sd_q` uses the same profile, plateau (≤ 2/3), band (1/3), support
  (1) and threshold for both phases. The disk is `rho = |q|`; the square is the
  SDF analogue.
- The square is evaluated in the conic's principal frame, so the existing
  stretch/bias cue (already encoded in the conic record) deforms the rounded
  square exactly as it deforms the disk. Deliberate change: a solid's square is
  world-plane/conic-oriented, not camera-axis-oriented; with the default top-down
  orthographic camera the two coincide.

Add derived constants in `grid_particle_native.slang` (r units stay the source of
truth): `kParticleSolidHalfExtentQ = kParticleSolidHalfExtentScale /
kParticleSupportScale` (0.7630), `kParticleSolidCornerQ =
kParticleSolidCornerScale / kParticleSupportScale` (0.1908),
`kParticleSolidInnerQ = kParticleSolidInnerHalfExtentScale / kParticleSupportScale`
(0.5722). Pin `sqrt2·a_q − c_q(√2−1) = 1.0 ± 1e-4` in the existing host
static-assert/test pair.

### 2.2 Amplitude calibration

`D` must keep its meaning (reference-area concentration, `∫w dA = V`) for both
phases so a mixed body has one threshold. Define

```
I_square = ∫ s(1 + sd_q) dq    (over the q-space rounded square)
kParticleDensityAmplitudeSolid = kParticleDensitySecondMoment · π / (R²-scaled form) · (0.7π / I_square)
                               = kParticleDensityAmplitude · 0.7π / I_square
```

`I_square` is computed once by the CPU mirror (closed-form piecewise over the
SDF-erosion area, or a fixed 1-D quadrature) and pinned as a literal in
`App.WorldLighting.Material.Tests.cpp` next to `kDensityAmplitude`; the existing
`particle_surface_integrated_weight_is_the_reference_area` probe is extended with
a solid cohort. Expected magnitude ≈ 0.65 (vs `0.613510745` for liquids) → the
isolated neutral solid's occupancy contour lands ~0.116·R (≈ 0.05 cell, ≤ 0.6
content px at span64) inside the authored SDF boundary. That shift is the price
of the half-resolution field and is accepted/documented (see Q5); the alternative
(per-pixel SDF coverage) is exactly the duplicate boundary rule this change
removes.

### 2.3 Selection must share the weight

`fragmentParticleSurfaceSelect` changes from `rho² < 1` to
`particleDensityWeight(...) > 0` per quadrature point (terrain exclusion
unchanged), and stores `min(radial rho²)` as the synthetic depth. This guarantees
the existing invariant "positive weight always implies selection eligibility" for
both phases: a solid's circular selection support would otherwise label texels up
to ~27% of the footprint beyond its square, and a labelled-but-empty texel would
suppress another particle's winner. `particleDensityRhoSquared` stays as the
radial quadratic (bit-identical liquids).

### 2.4 Functions

| Action | Symbols |
|---|---|
| Keep | marker entry + `particleMarker*`, `particleSurfaceClass`, `terrainOccludesParticle`, `terrainExcludesDensity`, smoothing, `particleSurfaceReconstruct`, `visibleSurfaceAlpha`, `categoricalSurfaceResponse`, `liquidSurfaceResponse`, `visibleSurfaceResponse`, `categoricalSurfaceSampleAt`, `particleRoleVisual`, `sampleFineCH`, `surfaceToCamera` |
| Replace | `particleMaterialPhase` → `particleMaterialLiquid`/`particleMaterialSolid`; `particleDensityRhoSquared`/`particleDensityWeight` → shape-aware forms above; `particleConicMetric` (+sqrt metric); `particleSurfaceComposite` (response selection); `particleVertexCommon` (drop direct non-gas branch); `deriveParticleSurfaceLane_` (phase-agnostic admission) |
| Delete | `particleSolidDistance`, `particleFalloff`, `particleFlowLocal`, `particleTangentFalloff`, `shadeParticleSurfaceBeforeEdge`, `shadeSolidLiquidReactive`, `vertexParticleSolidLiquid` + `ParticleSolidLiquidVertexOutput`, `fragmentSolidLiquidMain/Spatial/Reactive`, `particleOrientation`, the draw-side `g_particle_orientation`, `kParticleSurfacePhaseLiquid`, tangent-contour scale/minimum/join-closure constants (keep bias cap, gradient epsilon, confidence, stretch cap — prepare/conic still read them) |

Alpha is formed once (`visibleSurfaceAlpha` at the splat), reconstructed as the
density-weighted mean (`G.a`), never re-derived (`m_alpha_reconstructed`), and
multiplied by `C` exactly once in the composite. No falloff, SDF rim or terrain
complement may reappear in the composite.

## Q3. Response selection and surviving direct-only features

### 3.1 Accumulation: one sampling stage, phase-selected profile, thermal target

`particleSurfaceAccumulate` becomes:

```
bool solid = input.solid;                            // per-instance bit resolved in the vertex
GridVisual visual = particleRoleVisual(g_terrain_visuals[min(material,65535)]);
VisibleSurfaceSample sample = categoricalSurfaceSampleAt(visual, input.canonical, context, textures, sampler);
float alpha = visibleSurfaceAlpha(visual, sample);
output.m_base_density   = float4(sample.m_base.rgb*weight, weight);
output.m_normal_alpha   = float4(sample.m_normal*weight, alpha*weight);
output.m_thermal        = float4(solid ? sample.m_thermal*weight : float3(0.0), 0.0);
```

`categoricalSurfaceSampleAt` and `liquidSurfaceSampleAt` already compute identical
tinted base and decoded normal through the same helpers (`visibleBaseColor`,
`sampleVisibleNormal`, seeded `particleUvContext`); the categorical sampler
additionally yields the row's own `thermalRGB(unpackCellTemperature(canonical))`
gated by `categoricalCellOccupied`. Liquids ignore `m_thermal` and keep their
current values bit-for-bit.

`sample.m_thermal` is a radiance, not reflectance, and `thermalRGB` is non-linear
in K, so `T` is accumulated as `Σw·thermal` and reconstructed as the
density-weighted mean — not averaged as a temperature, not packed into the label.

Required: the third attribute target (the code already reserves capacity).
Layout `RGBA16Float`: `rgb = Σ w·thermal`, `a = 0`. Add `m_thermal`/`m_thermal_view`
to `ParticleSurfaceBundle`, `slot.m_thermal` to `ParticleSurfaceSlot`, a fourth
filtered channel to both scratch bundles, and the filter's shared tile grows from
18,432 to 26,624 bytes (still under the 32 KiB guarantee; update the bound
comment). Resource cost: +8 B/texel × 3 textures × 3 slots ≈ 37 MB at 1080p — the
one real memory cost of the migration, reported in the acceptance record.

### 3.2 Composite

```
float4 particleSurfaceComposite(float2 uv, float2 fine, SamplerState.Handle g_sampler) {
    if (terrainExcludesDensity(fine)) discard;
    reconstruct L/Q/G/T  (thermal added to ParticleSurfaceReconstruction)
    C = max(binary occupancy, marker coverage, or marker coverage alone)
    VisibleSurfaceSample sample; uint material; float2 raster;
    if (resolved) { base=Q̄, normal=Ḡ, thermal=T̄, alpha=ᾱ, m_alpha_reconstructed=true; }
    else          { sample = particleSurfaceMarkerSample(material); }        // thermal = 0
    GridVisual visual = particleRoleVisual(g_terrain_visuals[min(material,65535)]);
    bool liquid = particleMaterialLiquid(material);
    CH coefficients{};
    if (!liquid && g_grid_frame.m_has_resolved_cells != 0u) coefficients = sampleFineCH(fine);
    VisibleSurfaceBackdrop backdrop = {raster, float2(0), false, float3(0)};
    float4 surface = visibleSurfaceResponse(liquid, false, visual, material, material, fine,
                                            sample, coefficients, backdrop, g_sampler);
    return float4(energy*coverage*surface.rgb*surface.a, energy*coverage*surface.a);
}
```

- `resolved` argument passed to `categoricalSurfaceResponse` is the material id
  (low 16 bits non-zero, no temperature): occupancy/emission gating reads
  material + palette flags only; thermal arrives through `sample.m_thermal`.
- CH is fetched only for solids and only when a fine-CH publication exists, at
  the scene sample's real `fine_position` — the same position the direct path
  used.
- Refraction/screen offset uses `reconstruction.m_raster`/`marker.m_raster` from
  the winning label (liquid only) and the retained backdrop, exactly as today.
- Marker-only samples keep `m_alpha_reconstructed = false`, so
  `visibleSurfaceAlpha` supplies the palette opacity once; a sub-pixel solid is
  the marker's mean-albedo dot with CH diffuse and no thermal (documented).
- Premultiplication is single: response with `premultiplied=false`, then `C·ᾱ`
  applied once.

Direct-only feature survival:

| Feature | Where it now lives |
|---|---|
| seeded UV / gradients / patch weights | accumulation (per splat, texel-centre, seeded context) — unchanged, now also for solids via `categoricalSurfaceSampleAt` |
| CH at fine position | composite, per surviving scene sample (`sampleFineCH(fine)`) |
| screen-space refraction + backdrop | `liquidSurfaceResponse` from the composite's `raster` (liquid only) |
| authored emission | `categoricalSurfaceResponse` via `g_source_materials[material]` |
| thermal | third target, reconstructed radiance mean |
| tint/opacity | `particleRoleVisual` + `visibleSurfaceAlpha` at the splat, once |
| rounded-square silhouette | the solid kernel metric (Q2) |

Required host binding fix: `bindParticleSurfaceInputs_` currently binds
`g_fine_ch` to the test field or the lighting fallback, and its own comment says
the solid migration must bind the committed CH. Mirror the
`bindMaterialBuffers_`/`bindBackgroundFineCH_` three-way pattern:
`m_world.m_lighting->bindFineCH(cursor)` when `hasPublishedCells() &&
world_edge == kWorldEdge && currentFineCHAvailable()`, else the test field, else
the fallback. `availability` already carries `kFrameHasResolvedCells` from
`bindTerrainLighting_`.

## Q4. Draw passes / host: what to delete and what remains

### Shader (`assets/shaders/grid_tiles.slang`, `grid_particle_density.slang`, `grid_particle_native.slang`)

Delete the direct solid/liquid lane (entries, helpers, varyings listed in Q2.4).
Simplify `particleVertexCommon` to two branches: gas (mask quad, `64/62`, no
conic) and surface (conic quad, shape metric, marker floor); drop `shape_scale`,
`flow`, `flow_stretch`, `surface_tangent`, `surface_strength` from
`ParticleVertexOutput`, and the `surface_phase_mask` argument. Delete
`g_particle_orientation` from this module (only `grid_particle_prepare.slang`
reads/writes the history now). Keep `g_particle_conic`, `g_particle_mask` (gas),
`g_local_*`/gas helpers.

`ParticleSurfaceFrame` → `{ float m_pixel_world; uint m_composite_class; uint
m_pad0; uint m_pad1; }` (remove `m_phase_mask`).
`GridPassSwitch` → `{ uint pass; uint particle_class; uint pad; uint pad2; }`
(remove `surface_phase_mask`; keep the block 16-byte-aligned).

### Host C++

| File | Change |
|---|---|
| `App.Renderer.GridPass.ParticleSurface.cpp` | `deriveParticleSurfaceLane_`: admit when `m_diagnostic_mode == textured && m_gpu_particles && metadata && metadata->m_moving_count > 0` and any listed material has a palette record; class mask from each palette row's `kGridSurfaceOpticalBlend`; drop the liquid/solid phase filter; update the transition log (`moving_materials`, `class_mask`). Remove `m_phase_mask` from `ParticleSurfaceConstants` + reflection asserts. `ensureParticleSurfaceTarget_`: create the thermal target and both scratch thermal textures with completeness. `encodeParticleSurfacePasses_`: 3 attachments. `encodeParticleSurfaceFilter_`: bind/filter the thermal channel. `renderParticleSurface`: bind `m_vertical.m_thermal`. `bindParticleSurfaceInputs_`: CH authority fix (Q3.2); drop the `g_particle_orientation` binding. |
| `App.Renderer.GridPass.Particles.cpp` | `renderSolidLiquidParticles` becomes "surface composites for the admitted classes" + the not-prepared error; delete both `renderGpuParticleClass_(opaque/optical)` calls. `renderGpuParticleClass_` loses its class parameter (gas only); drop the `g_particle_orientation` binding. `particlePipeline_`/`particleClassProgram_`/`particleClassReactiveProgram_` reduce to the gas lane. `ParticlePrepareFrame.m_surface_phase_mask` → `m_surface_admitted` (1 when the lane is admitted); `ParticleCullKey` likewise (the cull still widens by the marker guard when admitted). |
| `App.Renderer.GridPass.cpp` | Delete the solid/liquid program members and creations in `ensureSpatialPrograms_` (`m_gpu_particle_solid_liquid_spatial_program`, `m_reactive_particle_solid_liquid_program`) and in `createOpticalPrograms_` (`m_gpu_particle_solid_liquid_program`); delete their `clearOpticalResources_` lines. `bindGridPass_`: drop the phase-mask field/semantics. |
| `App.Renderer.GridPass.cppm` | `ParticleSurfaceLane`: `bool m_admitted` + `m_class_mask` (drop `m_phase_mask`, `kParticleSurfacePhaseLiquid`, `kParticleSurfaceNoPhase`); `ParticleSurfaceBundle` + `m_thermal`; `ParticleSurfaceTargetsForTest` + thermal (accumulation/filtered), drop `m_phase_mask`; delete `renderDirectParticleClassesForTest`, `selectParticleDescription`, `EGridParticlePhase`, `GridParticleDescription{Selection}`, `EGridParticleDescriptionReject`; keep `particleMaterialVisual` (rejection counting) and the diagnostic counters. |
| `App.Application.Editor.cpp` | no change (already prepares) |
| `game/colony/WorldGen.Capture.cpp` | add `m_pass.prepareParticleSurface(context, snapshot, viewport, scissor)` to the prepare lambda (production capture). |
| `game/colony/Checkpoint.Gpu.Tests.cpp` | add the prepare call. |

Redundant after the change: the opaque/optical direct pipelines and both
spatial/reactive solid-liquid programs, the direct `g_particle_orientation`
binding, the phase mask in three constant blocks, the host phase/description
selection helpers, the direct solid texture/terrain/SDF code. Remains: two
composite draws (one per admitted class — they are not redundant; each rejects
the other class's label), one gas draw, marker/selection/accumulation/two
filters/composite, the two back-to-back class slots in
`renderSolidLiquidParticles`, and the production draw order (particles → terrain
opaque → gas → terrain translucent).

RC / reconstruction pass: untouched. Content: no change needed (palette flags and
`[appearance.particle_optics]` already carry everything).

## Q5. Numerical and visual constraints, and what deliberately changes

Preserved:

- Liquid field and composite output bit-identical (same conic quadratic path,
  same profile order, same response expression); the existing liquid probes are
  the evidence and should pass without tolerance edits.
- No doubled premultiplication: single alpha formation, single `C` multiply.
- No temporal shimmer: no history in the field; the conic shape is world-locked
  and re-derived from the same retained orientation bytes; a held publication
  reproduces the field bit-for-bit.
- No terrain bleeding: per-quadrature exclusion + filter zeroing + per-sample
  re-check, now identical for solids.
- Gas unchanged (mask geometry, depth-disabled straight/premultiplied state),
  held/publication latching unchanged, unknown-material rows still paint nothing
  and are counted.

Deliberately changed (each needs a probe and a look):

1. Solid boundary is the theta contour of the shared profile instead of a
   per-pixel SDF coverage ramp: isolated apparent boundary ≈0.116 R inside the
   authored SDF (≤ 0.6 content px at span64), corners rounded by the smoothing
   sigma (0.15 cell) on top of the authored 0.108 cell.
2. Solid edges are MSAA-resolved binary occupancy at raster resolution (liquids'
   existing edge character) instead of an analytic per-pixel coverage ramp.
3. Solid shading resolution is the field raster (half window) with reconstructed
   attributes: interior texture detail and CH are resolved at ~2 content pixels,
   not per pixel.
4. Solid–solid material borders become a label partition (one material per scene
   sample, no cross-material alpha blending).
5. Solid silhouette orientation follows the conic (world-plane) frame, not the
   screen-axis frame.
6. A sub-pixel solid is a round presence dot, not a tiny rounded square.
7. A 2-target (reactive) grid submission no longer receives particle coverage
   (no production path uses it; fixtures that do must stop asserting it for
   particles).
8. Fixtures must prepare the surface field; the old silent direct fallback is
   gone.

## Q6. Verification

Gates (per `validation`: this is a completed render-lane behavior, so the affected
suites plus the registered matrix):

1. Format/style batch: `python scripts/format_cpp.py --mode fix`,
   `python scripts/format_cpp.py`,
   `python scripts/check_semantic_style.py --files <each touched .cpp/.cppm>` in
   one invocation, stopping at the first nonzero exit. Shaders are not
   clang-formatted; match surrounding `.slang` style and add/refresh the `// ---`
   section headers.
2. `cmake --preset clang-dev`, build `engine.tests.app` and `engine.tests.asset`,
   then `ctest --preset clang-dev -R '^engine[.]tests[.](app|asset)$'`; then the
   registered full matrix for the completed-behavior boundary.
3. CPU/GPU probes (smallest meaningful set, mostly extending existing ones):
   - `particle_surface_constants_match_revision_five` + a new
     `particle_surface_solid_shape_metric`: q-space half extent 0.763, corner
     0.1908, support exactly 1.0, `sqrt(M)` identity on a diagonal and a rotated
     metric, `rho_solid = 1+sd_q`.
   - `particle_surface_integrated_weight_is_the_reference_area` (solid cohort) →
     `∫w = V` within the existing tolerance; pins
     `kParticleDensityAmplitudeSolid`.
   - New `particle_surface_solid_contour_matches_the_sdf`: isolated neutral
     solid, field-only, occupancy contour inside the SDF by the calibrated
     amount, monotone, support not exceeded; sub-pixel translation sweep (1/8 px
     steps) monotone coverage, no re-brightening.
   - New `particle_surface_solid_and_liquid_share_the_field_but_not_the_response`:
     one solid + one liquid of the same class in one cohort; opaque solid centre
     = binary C with alpha 1 and CH-dependent colour; optical liquid centre =
     authored opacity; a zero CH world makes the solid's diffuse black while the
     liquid still shows refraction; neither class writes the other's sample
     (extend `particle_surface_two_classes_touch_at_one_owner_per_sample`).
   - New `particle_surface_solid_thermal_is_added_once`: two solid cohorts
     differing only in row temperature; the composite green delta equals the
     categorical `thermal` term once (analogue of
     `particle_surface_authored_emission_is_added_once`, which uses the
     categorical authored-emission formula for the solid case).
   - Extend `particle_surface_terrain_exclusion_masks_each_quadrature_point` with
     a solid row.
   - `particle_surface_equal_distance_competition_keeps_the_first_row` and
     `particle_surface_two_materials_of_one_class_hold_one_label_per_texel`
     re-run with solid materials (one owner, no summed densities).
   - New `particle_surface_requires_the_prepared_field`:
     `renderSolidLiquidParticles` with prepared rows but no
     `prepareParticleSurface` returns `operation_not_permitted`; with the prepare
     it draws.
   - `particle_density_held_frame_repeats_the_field_and_the_lane_draws_directly_nowhere`
     → replace the direct-only half with the requires-field assertion; keep the
     bit-identical held replay.
   - Gas probes unchanged (`gas_uses_nonzero_ch_angular_mean_and_alpha_composition`,
     `gas_angular_mean_uses_the_decoded_dc_field`).
4. Visual scene check (the one required image/observation gate): the
   ingest/lighting lab scene at span64 and span220 with (a) an opaque
   particle-form dug terrain solid, (b) an optical solid, (c) water, (d) gas,
   (e) a solid/terrain edge, (f) a magma-like opaque liquid. Capture before/after
   at fixed camera and compare: solid silhouette is still a rounded square with
   the same apparent size ±1 content px; no holes at solid/terrain or solid/solid
   borders; water unchanged; no hot dot / no double-darkening at overlaps;
   fixed-seed frame-to-frame stability (no shimmer) on a paused world and on a
   slowly moving body.
5. Performance check: the `m_particle_timing_queries` timestamps 7 (marker), 3
   (selection), 2 (accumulation), 5/6 (filters), 4 (composite) and 10/11
   (particle interval), plus `renderer.lastGpuFrameTiming()` and the CPU frame
   timing, before/after on a solid-heavy and a liquid-heavy scene at the same
   camera. Acceptance: report absolute stage times and the delta; expected
   regressions are the extra raster passes over the now-admitted solid rows and
   the third target bandwidth; expected savings are the deleted direct solid
   draws. No numeric target is invented here — record and compare.

## Q7. Risks and bounded rollback

| Risk | Mitigation |
|---|---|
| Coverage/alpha double count (marker × body, rim × profile, opacity twice) | one `visibleSurfaceAlpha` at the splat, `m_alpha_reconstructed` for the composite, `C` applied once; probes compare exact alpha at `C=1` and at a boundary |
| Label partition holes (a labelled texel with zero weight suppressing another material) | selection eligibility is the weight function itself (Q2.3); border oracle probe extended to solids |
| Terrain bleed at solid edges | three-stage exclusion (quadrature, filter, composite) — probe at the opaque-cell boundary |
| CH read from the fallback instead of the publication | explicit `bindFineCH` authority path; probe a solid in a world with non-zero CH (the milk/black-CH pair) |
| Draw order/depth: opaque composite depth-writes the plane per pixel while color is per sample | unchanged from liquids; both classes test `LessEqual` at the same plane so the optical composite is not occluded; terrain still wins ties |
| MSAA sample policy: marker/selection/accumulation are x1, composite per sample | unchanged; the marker union already carries the sub-pixel guarantee |
| Field resolution halved for solids | accepted and documented; validated by the span64/span220 images; if unacceptable the only remedy is the presentation raster resolution, not a second particle path |
| Calibration (`I_square`, apparent-boundary offset) wrong | the amplitude is pinned by `∫w=V`, contour by the new probe; the constants are one-line edits, not structural |
| Byte/ABI drift in the constant blocks | reflection asserts in `createParticleSurfacePrograms_` and the layout test pin every field/offset; update both together |
| Cost regression | staged timings; if the composite or accumulation dominates, the bounded response is to revisit the third-target smoothing (or the per-particle-temperature label variant documented in Q3) — not to reinstate the direct path |

Rollback: the whole behavior change is one atomic step (routing flip + direct-path
deletion) on a worktree branch. If the unified path is worse, `git revert` that
commit restores the direct solid/liquid entries and the liquid-only lane; the
infra commit (thermal target, response selection, CH binding, shape metric) is
inert with a liquid-only lane and can remain or be reverted independently. No
runtime switch is added (speculative configuration).

## Ordered work list

### Step 1 — inert plumbing (no behavior change; liquids must stay bit-identical)

1. Add the third attribute target (`ParticleSurfaceBundle`/slot/targets, filter
   channel, shader `T` write/read/filter/reconstruct, 3-attachment pipeline).
2. Switch the accumulation to `categoricalSurfaceSampleAt` (liquids discard
   thermal) and the composite to a phase-selected `visibleSurfaceResponse` (still
   always liquid).
3. Bind `g_fine_ch` through the lighting authority.
4. Gate: build + full app/asset suite; liquid probes pass with no tolerance edits.

### Step 2 — atomic unification (behavior switch; one commit)

5. Density/native: sqrt metric, q-space square SDF, solid amplitude, shape-aware
   `rho`/`weight`, selection eligibility = weight.
6. `particleVertexCommon`: shape output + per-instance solid bit; delete the
   direct non-gas branch and the orientation decode.
7. Composite: response selection, CH, thermal, marker sample, `energy/coverage`
   unchanged.
8. Lane admission: all non-gas moving rows; remove the phase mask from
   `ParticleSurfaceFrame`, `GridPassSwitch`, `ParticleCullKey`/`ParticlePrepareFrame`
   (as an admitted flag).
9. Delete the direct solid/liquid shader entries, host programs/pipelines/members,
   `renderDirectParticleClassesForTest`, host phase/description helpers;
   `renderSolidLiquidParticles` = composites + not-prepared error.
10. Add `prepareParticleSurface` to every fixture/capture call site:
    `Asset.Render.Gates.Tests.cpp` (`drawOpticalGrid_`, `drawOpticalGridOnly_`),
    `App.MatterGpu.Tests.cpp`, `App.WorldLighting.Material.Tests.cpp` (1557,
    3701, 4076, 4425, 4912, 5166, 5602), `Checkpoint.Gpu.Tests.cpp`,
    `WorldGen.Capture.cpp`.
11. Gate: build + all new solid probes + visual scene + timings.

### Step 3 — cleanup and test consolidation

12. Delete the direct-path CPU mirrors and their probes (`gridParticleFalloff`,
    `gridParticleShapeCoverage`, `gridParticleEdgeCoverage`,
    `gridParticleShadedFalloff`, `gridParticleFlowLocal`, tangent-contour mirrors)
    and the direct-only tests (`particle_plateau_coverage_is_conditional`,
    `particle_solid_rim_is_analytic_coverage`, `particle_tangent_*`, the
    silhouette halves of `particle_flow_cue_*` and
    `particle_shapes_share_one_support_bound`); keep the prepare/conic/cue-mapping
    and constant probes.
13. Repoint `particle_classes_declare_their_state_and_draw_once_per_class` at the
    surviving shape (one gas direct pipeline, two composite pipelines, the new
    constant-block layouts, `m_particle_root_bindings <= 3`).
14. Remove now-dead host constants/helpers (`gridParticleFalloff`, tangent
    scale/minimum/join closure, `selectParticleDescription` family) after a grep
    proves no reader; optionally drop the `kParticleClassOptical` write in
    `grid_particle_prepare.slang` (only `kParticleClassGas` is read by a draw).
15. Final: format/style batch, full matrix, code review, and the before/after
    stage-timing record.

Decisions the implementer must not take unilaterally: replacing the density-field
boundary with a per-pixel SDF/analytic coverage (reinstates the duplicate rule),
keeping the direct path as a fallback, adding a runtime switch, or changing the
presentation grid's raster resolution to compensate for the solid shading
resolution.
