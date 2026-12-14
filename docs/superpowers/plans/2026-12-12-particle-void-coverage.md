# Particle Void and Coverage Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Identify whether persistent particle holes are renderer under-coverage or simulation voids in the Lighting Lab, then apply one bounded, council-reviewed fix per failure class without masking air cavities or adding speculative material heuristics.

**Architecture:** First replace the synthetic dam-break judge with a lab-faithful, multi-family diagnostic and a particle-field coverage test at production scale. A decision gate then selects renderer coverage work, the missing two-sided volume response, or frozen-sample pairwise free-surface attraction. The design spec is the authority; this plan only fixes file/interface/test decisions.

**Tech Stack:** C++23 modules, `PPR_UNIT_TEST`, PB-MPM Slang compute, Slang-RHI, CMake, GPU validation tests, existing particle-surface CPU mirror.

**Spec:** `docs/superpowers/specs/2026-12-12-particle-void-coverage-design.md`

## Global Constraints

- Work in `/home/bek/Projects/ppr` on `main`; do not use `pbmpm-liquid-spacing` as the base or carry its unrelated material/CMake commits.
- Transient ballistic droplets are allowed if they rejoin. The failure is persistent detached/isolated particles and persistent interior voids.
- Measure the five basins the Lighting Lab actually seeds: water (48), sand (48), magma (48), clay (24), snow (24), each with its catalog-calibrated material row and mass. Also measure pebbles/gravel and pumice as catalog-calibrated solid-family basins, clearly labeled as law probes rather than lab-location replicas.
- Stable particle rows/IDs, mass/volume, checkpoint layout, and publication contracts must not change.
- No OIT, depth peeling, multi-layer liquid surface, global hole-fill, air/gas phase, split/merge/reseed, or damping added to force rest.
- No new solid constitutive law before the law audit and field evidence identify a specific missing response.
- Every task ends with the independent three-seat council gate; no next task starts without a recorded verdict.
- Linux/Vulkan is the validated host. Windows/D3D12 remains unrun and must be reported as such.
- The existing synthetic diagnostic and its CTest entry are the starting point. Replace their metrics and lab fidelity; do not maintain two diagnostic truths.

## Review Focus

- **Render scale:** the same frozen rows can fail at 1280×720/P1 and pass at 512×512/12 m. The gate must test both and must not choose the friendly scale.
- **Baseline identity:** the ≤50% target is against the new lab-faithful diagnostic's pre-fix window maximum, not the old synthetic tick-120 numbers or the screenshot.
- **Rest vs transient:** a reflective dam break may not settle in 660 ticks. An unreached rest gate is not a pass; do not add damping to manufacture it.
- **Mixed families:** renderer under-coverage and simulation voids can coexist or differ by family. Fix renderer first, re-run all families, then simulate the remainder.
- **Documentation drift:** main already has cohesive/compacting mappings for clay/snow/pumice; the old “sand placeholder” text is stale.

---

### Task 1: Lab-faithful multi-family particle diagnostic

**Files:**
- Modify: `lib/engine/tests/app/App.MatterGpu.Tests.cpp` (replace `liquid_dam_break_detachment_and_void_diagnostic`)
- Modify: `lib/engine/tests/app/CMakeLists.txt` (replace the `matter_liquid_dam_break_diagnostic` entry)

**Interfaces:**
- Consumes: `Fixture`, `GpuParticle`, `ESourceMaterial`, `TerrainView`, `submitResidentTick`.
- Produces: `ParticleVoidMetrics`, `measureParticleBasin(std::span<const GpuParticle>, ESourceMaterial)`, `runParticleBasinDiagnostic(ESourceMaterial)`.
- Produces: CTest entry `engine.tests.app.particle_basin_void_diagnostic` (diagnostic, non-gating).

- [ ] **Step 1: Write the diagnostic test with initial-condition assertions**

Add `particle_basin_void_diagnostic` to `App.MatterGpu.Tests.cpp`. Seed the actual 48×16-cell lab water region at `kBasinSubdivision=2` (0.5-cell pitch, volume 0.25), enclose it with terrain masks matching the lab, and assert:

```cpp
PPR_TEST_ASSERT(initial.size() == 48u * 16u * 4u);
PPR_TEST_ASSERT(initial.front().m_volume == 0.25f);
PPR_TEST_ASSERT(initial.front().m_mass == 0.25f);
PPR_TEST_ASSERT(initial.front().m_material == static_cast<float>(ESourceMaterial::liquid));
```

Add `measureParticleBasin` returning:

```cpp
struct ParticleVoidMetrics {
    u64 m_transient_detached;
    u64 m_persistent_detached;
    u64 m_isolated;
    u64 m_void_cells;
    u64 m_void_components;
    u64 m_largest_void_cells;
    u64 m_max_gap_cells;
    float m_mean_j;
    float m_max_j;
    double m_com_x;
    double m_kinetic_energy;
    u64 m_hash;
};
```

- [ ] **Step 2: Run the test and verify it fails for the missing helper**

Run: `cmake --build out/build/clang-dev --target engine.tests.app -j32`
Expected: compile failure naming the missing metrics/helper.

- [ ] **Step 3: Implement lab-faithful helpers and the diagnostic**

Run water, sand, magma, clay, and snow with their actual lab widths and catalog-calibrated rows, plus pebbles/gravel and pumice as labeled catalog-calibrated solid-family probes. Use K5, eight substeps, 660 ticks, terrain masks, and snapshots at ticks 0, 60, 120, 180, 300, 480, 600, 660; retain the frozen rows at those ticks for the render gate. Compute persistent detachment as above the local free surface by 1.5 local-pitch cells for at least 30 consecutive ticks, not rejoined within 120 ticks. Use a probe radius above the lattice covering radius; report void components and largest component, not only total cells.

- [ ] **Step 4: Run the diagnostic and record the baseline table**

Run: `ctest --test-dir out/build/clang-dev -V -R '^engine[.]tests[.]app[.]particle_basin_void_diagnostic$' --output-on-failure`
Expected: PASS as a diagnostic; print one line per family with the metrics and the deterministic hash. Use a 900 s CTest timeout for this non-routine 48×16/660-tick diagnostic.

- [ ] **Step 5: Council gate**

Dispatch the three seats with the exact test diff and baseline table. Expected: PASS or a recorded objection. Do not commit or start Task 2 without the verdict.

- [ ] **Step 6: Commit**

Use `git-commit-planner`; include only the test/CMake files. Do not commit the design/plan unless the user authorizes it.

---

### Task 2: Particle-field coverage debug mode and CPU-mirror test

**Files:**
- Modify: `lib/engine/app/renderer/App.Renderer.GridPass.cppm` (`EGridDiagnosticMode`)
- Modify: `lib/engine/app/renderer/App.Renderer.GridPass.cpp` (mode validation and wiring)
- Modify: `assets/shaders/grid_tiles.slang` (coverage diagnostic output)
- Modify: `lib/engine/tests/app/App.WorldLighting.Material.Tests.cpp`

**Interfaces:**
- Consumes: existing `densityLatticeSample`, `kDensityThreshold`, `particleSurfaceReconstruct`, `surfaceFilterField`/`filteredLatticeDensity`.
- Produces: `EGridDiagnosticMode::particle_coverage` and `particle_surface_lab_coverage_matches_cpu_mirror`.
- Produces: `bool neutralLiquidPointCoverageForTest(std::span<const ParticleGpu> rows, Double2 point, double rest_pitch)`, a CPU helper for neutral undeformed liquid rows only. It is not a general renderer oracle; Task 3's ground truth is the GPU readback.

- [ ] **Step 1: Write the failing coverage test**

Add `particle_surface_lab_coverage_matches_cpu_mirror` using a 0.5-cell lattice with two removed rows (1.0 cell tall; 1.5-cell survivor-to-survivor gap). Define the gap centre, a marginal edge point, and an interior point from the lattice. Assert the frozen-row density and the helper outcomes, including the full-lattice control and one point whose filtered density is within a stated distance of theta:

```cpp
PPR_TEST_ASSERT(frozenLatticeDensity(gap_centre) < kDensityThreshold);
PPR_TEST_ASSERT(filteredLatticeDensity(full_lattice, gap_centre) >= kDensityThreshold);
PPR_TEST_ASSERT(not neutralLiquidPointCoverageForTest(frozen_rows, gap_centre, 0.5));
PPR_TEST_ASSERT(neutralLiquidPointCoverageForTest(frozen_rows, interior_point, 0.5));
PPR_TEST_ASSERT(neutralLiquidPointCoverageForTest(frozen_rows, marginal_point, 0.5) == expected_marginal);
```

Use the existing CPU filter helpers for the marginal point. State the filter reach honestly (support 0.4305 + one pass 0.45; two passes 1.3305).

- [ ] **Step 2: Run and verify the test fails**

Run: `ctest --test-dir out/build/clang-dev -V -R '^engine[.]tests[.]app[.]matter_material_gpu$' --output-on-failure`
Expected: compile or assertion failure naming the missing mode/coverage helper.

- [ ] **Step 3: Add `particle_coverage` and the field output**

Extend `EGridDiagnosticMode` and its validation, and add a `static_assert` pinning its ordinal. In the particle debug path write a readable field record `float4(D/4, theta, source_bits, conic_inverse_scale)` where `D` is the filtered thermal density the contour uses, `source_bits` is the documented bitfield (body/marker/no-body/no-marker/occluded), and the conic channel is the stored `sqrt(det M)` (i.e. `1/det F`), selected by the reconstruction's own tap, not scan order. Do not create a second shading path; do not add default-path texture loads. Make the silent no-body exits observable. Document that the authoritative capture entry is the blend-disabled layer-replace path and that P1 averages four footprint samples.

- [ ] **Step 4: Verify the coverage test and the existing full-pool test**

Run: `ctest --test-dir out/build/clang-dev -V -R '^engine[.]tests[.]app[.]matter_material_gpu$' --output-on-failure`
Expected: PASS, including `evolved_liquid_pool_has_no_interior_render_holes`.

- [ ] **Step 5: Council gate**

Dispatch the three seats with the shader/test diff and the field-output definition. Expected: PASS or a recorded objection; no renderer behavior change beyond the debug mode.

- [ ] **Step 6: Commit**

Use `git-commit-planner`; keep the debug mode and test together.

---

### Task 3A: Frozen-row render harness

**Files:**
- No production code.
- Add/extend a test-only harness in `lib/engine/tests/app/` (extend the existing particle surface density fixture in `App.WorldLighting.Material.Tests.cpp`, or add `App.ParticleCoverageGate.Tests.cpp`) plus CMake registration.

**Interfaces:**
- Consumes: Task 1 `.pprbasin` frozen rows, Task 2 `particle_coverage` record, the existing offscreen particle-surface render/readback fixture.
- Produces: a diagnostic test that stages `EGridDiagnosticMode::particle_coverage` with frozen rows through the blend-disabled layer-replace entry into a float offscreen target at 512×512/12 m and 1280×720/P1, and reads the record back.

- [ ] **Step 1: Add the harness and its scale parameters**

Extend the existing render/readback fixture rather than building a second engine harness. Load the Task 1 snapshot files by path; fail loudly with the generating command if absent (no silent skip). Pin one entry (blend-disabled layer-replace), one target format (RGBA16Float), and per-sample decoding. Scale (a) is 512×512 at ~14.2 px/native-cell framed as a per-family crest-ROI window (print origin and row-in-frame fraction, assert ≥0.95); scale (b) is 1280×720 full-shell at 96-cell width. Stage the Task 1 basin shell terrain so the wall is real. Print the snapshot content hash, subdivision/count/height, and the family ordinal.

- [ ] **Step 2: Verify the harness on synthetic lattices**

Full rest lattice → `body_visible` across the interior at both scales. Gap scan removing 1/2/3 rows (1.0/1.5/2.0-cell survivor distance) → monotone D crossing of theta and the expected source transitions. Construct one contour-present, reconstruct-failed case and assert `no_body`. Compare one case with the registered CPU mirror. This proves the per-sample decode before trusting family data.

- [ ] **Step 3: Derive the ROI and joint cross-tab**

Rasterize row occupancy, erode by 2 cells for interior, define a 4-cell crest band minus a 2-cell wall band, and cross-tabulate `D > theta` against the source bitfield per family/scale/tick for all eight frozen ticks. Print the D bounding box, ROI counts, full bit histogram, near-theta count, and the exterior count separately. Per-sample strict `>`; no threshold slack.

- [ ] **Step 4: Council gate**

Dispatch the three seats with the harness diff and the synthetic verification. Expected: PASS or a recorded objection. Do not run the family gate on an unverified harness.

- [ ] **Step 5: Commit the harness**

Use `git-commit-planner`; keep the harness and CMake registration together. Do not commit the design/plan/evidence.

---

### Task 3B: Evidence gate — renderer vs simulation

**Files:**
- No production code.
- Record: `docs/superpowers/evidence/2026-12-12-particle-void-gate/README.md` (do not commit unless authorized).

**Interfaces:**
- Consumes: Task 1 metrics, Task 3A harness readback at both scales.
- Produces: a decision record selecting Task 4A, Task 4B, or both in renderer-first order.

- [ ] **Step 1: Run the diagnostic and the harness for every family at both scales**

Record `D`, theta, coverage source, persistent detached, void components, and largest cavity per family. Use the same frozen rows for both scales.

- [ ] **Step 2: Classify**

Gate quantities, per family and scale, inside the interior and crest ROIs:

- **Renderer under-coverage:** `D > theta` texels whose source is none or no-body
  (`gt_none + gt_no_body`), counted separately from marker-visible
  (`gt_marker`, a visible fill), occluded (`gt_occluded`), and mixed boundary
  texels. Do not use `gt_none` alone; the full `D > theta` row minus body is the
  gate population.
- **Simulation void:** `D <= theta` texels inside the occupied interior (the
  interior count minus `D > theta`), plus the persistent void components and
  largest cavity from Task 1 in the same region.
- **Scale authority:** the 1280×720 full shell is authoritative for the whole
  basin; the 512 frame is a per-family right-end crest slice. Both must agree
  on the overlapping crest slice; a disagreement is renderer under-coverage.
- **Decision:** renderer defects first (Task 4A), then re-run every family;
  only remaining `D <= theta` persistent interior voids go to Task 4B.

- [ ] **Step 3: Council gate**

Dispatch the three seats with the full table and the proposed classification. Expected: PASS or a recorded objection. Do not start a fix on author-only classification.

---

### Task 4A: Renderer coverage fix (only if Task 3 selects it)

**Files:**
- Modify: `assets/shaders/grid_particle_prepare.slang` (radius/support path only)
- Modify: `lib/engine/tests/app/App.WorldLighting.Material.Tests.cpp`
- Modify: the field-coverage test from Task 2

**Interfaces:**
- Consumes: `cold.volume`, `hot.deformationGradient` determinant, `kParticleSurfaceRadiusScale`.
- Produces: a clamped support scale that is a no-op at `det F = 1`.

- [ ] **Step 1: Write a failing dilated/rarefied-lattice coverage test**

Assert that a legitimately dilated row (`det F > 1`) crosses `theta` after the support scale while a rest row is unchanged.

- [ ] **Step 2: Run and verify failure**

Run the Task 2 coverage test; expected failure for the dilated row.

- [ ] **Step 3: Implement the bounded `sqrt(det F)` radius scale**

Clamp to `[0.75, 1.5]`, reject non-finite determinants, and keep the integrated area invariant. Do not add a hole fill or OIT.

- [ ] **Step 4: Verify the coverage test and the pool test**

Run `engine.tests.app.matter_material_gpu`; expected PASS. Re-run Task 3's every-family coverage table.

- [ ] **Step 5: Council gate**

Dispatch the three seats with the diff, both-scale table, and pool test. Expected: PASS or a recorded objection.

- [ ] **Step 6: Commit**

Use `git-commit-planner`; include the shader, test, and any updated constants together.

---

### Task 4B: Bounded simulation void fix — CLOSED, no-op

**Outcome:** B1 volume-side rejected on evidence; no change ships. Working tree
has no tracked change from this task (HEAD `aef7bf95`).

Seven bounded variants in the existing `liquidDensity` volume channel were
measured against the baseline (water 20.25 cells² / gap 3 / persistent 0):

| variant | void area | max gap | persistent detached |
|---|---:|---:|---:|
| J up, cap 1.10, gain 0.10, r>1.0 | 170.75 | 4 | 0 |
| J up, cap 1.03, gain 0.05, r>1.2 | 34.75 | 2 | 0 |
| J down, clamp 0.90, gain 0.05, r>1.0 | 0.25 | 0.5 | 573 |
| J down, clamp 0.97, gain 0.01, r>1.2 | 71 | 3 | 1082 |
| J up, cap 1.05, gain 0.05, r>2.0 | 18.75 | 3 | 0 |
| J up, cap 1.05, gain 0.10, r>1.5 | 21.75 | 2 | 0 |
| J up, cap 1.10, gain 0.10, r>3.0 | 20.0 | 3 | 0 |

No variant met the joint gates (void ≤10.125, persistent ==0, gap ≤3). Scalar
sampled volume cannot distinguish a void edge from a free surface; contraction
enlarges a cavity, and expansion closes it only by tearing the surface.

**Decision:** documented no-op. Baseline enclosed voids are accepted: water
largest 1.5 cells², window-max total 20.25 cells², gap 3 only at the transient
tick-180 wave peak (1.5 at settled ticks), persistent detached 0 in every
family, rendered interior closed at both harness scales. This does not claim the
live Lighting Lab frame is hole-free; the production P1 entry, marker rescue,
wall contact, and Windows/D3D12 remain unmeasured.

**Reopen only on:** persistent detached >0; an identity-tracked persistent
cavity; rendered-interior holes >0 at either scale; or a reproducible non-crest
interior hole in the live capture. A surface-gated B1′ or B2 requires that
evidence plus its own RED/gates; CSF is a later follow-up.

**Preserved evidence:** `docs/superpowers/evidence/2026-12-12-particle-void-gate/`
(decision record, variant table, log extracts).

---

---

### Task 5: Solid-law audit and documentation correction

**Files:**
- Modify: `assets/shaders/pbmpm/README.md`
- Verify: `game/colony/MatterRuntime.cpp` mappings and `docs/pbmpm-element-calibration.md`
- Consume: Task 1 solid-family results; Task 1 already owns the seeding and metrics

**Interfaces:**
- Consumes: existing `ESourceMaterial` family mapping.
- Produces: corrected documentation and a law audit table; no new law unless a family fails for a specific missing response.

- [ ] **Step 1: Write the law audit table**

Confirm `clay → cohesive`, `snow/pumice → compacting`, `pebbles/gravel → sand` with each row's own catalog coefficients (not one shared generic row), that magma uses the liquid law, and that the calibrated laws activate. Record the actual coefficients.

- [ ] **Step 2: Run the solid-family diagnostic**

Consume Task 1 for clay, snow, magma, pebbles, and pumice. Classify holes with the same `D`/theta contract.

- [ ] **Step 3: Correct the stale documentation**

Replace the “sand placeholders”/“cannot activate” text with the current mapping and mark any genuinely incomplete law explicitly.

- [ ] **Step 4: Council gate**

Dispatch the three seats with the audit and doc diff. Expected: PASS or a recorded objection. Do not add a solid law from this task.

- [ ] **Step 5: Commit**

Use `git-commit-planner`; docs and any audit test together.

---

### Task 6: Final validation and council

**Files:**
- No new production code unless a prior gate requires it.

- [ ] **Step 1: Build and run the affected targets**

Run: `cmake --build out/build/clang-dev --target engine.tests.app engine.app app.game -j32`
Run the Task 1 diagnostic, `engine.tests.app.matter_material_gpu`, and the affected game/app tests.

- [ ] **Step 2: Run formatting and semantic gates**

Run: `python scripts/format_cpp.py --mode fix`
Run: `python scripts/format_cpp.py`
Run: `python scripts/check_semantic_style.py --files <changed C++ files>`

- [ ] **Step 3: Council gate**

Dispatch the three seats with the full branch diff, test transcript, metric table, pool-render result, and cost. Expected: PASS or a recorded objection. Report Windows/D3D12 as unrun.

- [ ] **Step 4: Commit and hand off**

Use `git-commit-planner`. Do not commit the design/plan unless the user authorizes it.

## Self-Review

- Spec coverage: Task 1 = lab-faithful diagnostics; Task 2 = field coverage; Task 3 = decision gate; Task 4A/4B = renderer/simulation fix; Task 5 = solid audit/docs; Task 6 = validation.
- All tasks include a council gate before commit/next task.
- The plan contains no OIT, air phase, split/merge, stable-row change, or forced rest.
- The ≤50% target and rest definition refer to the new lab-faithful baseline, not the old synthetic numbers.
- Remaining builder choices are explicitly resolved by Task 3: renderer-first, then volume-side vs pairwise by the observed failure.
