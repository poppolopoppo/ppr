# HRC Face-Aware Indirect Feedback Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Remove the indirect-light leak by sampling the previous accepted field only when a traced HRC ray hits an opaque surface, using the entry-face normal, instead of adding prior radiance isotropically to every cell source.

**Architecture:** The source pass writes only intrinsic authored/thermal radiance. The base traced levels (`hrcSegment`) compute an entry normal for each opaque hit and add one face-aware diffuse contribution sampled from the prior accepted bridge CH. The directional bridge remains the field representation; no per-trace order-4 decode is introduced.

**Tech Stack:** Slang compute shaders, C++23 modules, Slang-RHI, PPR unit-test GPU fixtures.

**Spec:** User-confirmed leak report and the existing RC face-aware hit gather in `assets/shaders/world_lighting_hit.slang` / `world_lighting_trace.slang`.

## Global Constraints

- One diffuse feedback iteration per accepted frame; no same-frame multibounce.
- The prior field is the previous accepted bridge, never the candidate being written.
- Preserve the accepted order-1 directional bridge and its normal response.
- No isotropic prior term in the source cache; no double-counting in the bridge.
- Keep performance: prior face sampling only on opaque traced hits, not every cell integration.
- Follow `AGENTS.md`, `slang-shader-developer`, `unit-test-updater`, and `validation`.

## Review Focus

- **First-cell normal:** a segment starting on or inside a cell must not fabricate a face normal; the own-surface case must remain dark.
- **Medium cells:** absorbing/participating cells do not add surface reflection; only intrinsic emission is integrated.
- **Own block / sealed room:** a wall hit must not reflect exterior sky into the sealed side; the normal selects the incident face.
- **Double counting:** the source stage must not retain the prior term while the hit path adds it.
- **Directional correctness:** the bridge is order-1; the face gather must use the first harmonic with the correct sign/orientation.
- **Performance:** prior sampling must stay on hit cells in traced levels; the previous per-cell/per-trace regression must not return.

---

### Task 1: Add the failing sealed-wall leak fixture

**Files:**
- Modify: `lib/engine/tests/app/App.WorldLighting.Codec.Tests.cpp` (reduced HRC harness) or the full-size case in `App.WorldLighting.Cascade.Tests.cpp`
- Modify: `assets/shaders/tests/world_lighting_hrc_tagged_gate.slang` only if a test entry is needed

**Interfaces:**
- Consumes: `hrcRunScalar` fixture and its prior-CH binding.
- Produces: a test that seeds a prior field containing sky outside a sealed opaque wall and asserts an interior cell receives no sky.

- [ ] **Step 1: Write the failing test**

Add a reduced fixture/test named `hrc_prior_sky_does_not_cross_sealed_wall`:

```cpp
// Prior CH probes outside the wall contain sky; the interior probe is sealed.
const auto sealed = hrcRunScalarWithPrior(_, /*closed=*/true);
const auto open = hrcRunScalarWithPrior(_, /*closed=*/false);
// Interior cell: no blue-sky contribution through the wall.
PPR_TEST_ASSERT(sealed.m_filter[interior_cell][2] < 1.0e-4f);
// Open control must receive sky.
PPR_TEST_ASSERT(open.m_filter[interior_cell][2] > 0.1f);
```

- [ ] **Step 2: Run and verify it fails**

Run: `./engine.tests.app --run-test app/world_lighting_hrc_tagged_gate/hrc_prior_sky_does_not_cross_sealed_wall --loop 1`
Expected: FAIL — the sealed interior receives sky because the prior is added in the source.

- [ ] **Step 3: Bind a deterministic prior field in the fixture**

Add a prior-CH buffer to the reduced harness, initialize it with the sky/outside values, bind it to `g_fine_ch`, and ensure the source pass and trace stages read it. Keep the seeded values fixed before scoring.

- [ ] **Step 4: Commit the failing fixture**

```bash
git add lib/engine/tests/app/App.WorldLighting.Codec.Tests.cpp assets/shaders/tests/world_lighting_hrc_tagged_gate.slang
git commit -m "test: reproduce HRC prior-field wall leak"
```

### Task 2: Remove isotropic prior from the source cache

**Files:**
- Modify: `assets/shaders/world_lighting_hrc.slang`

**Interfaces:**
- Consumes: `HrcOptics hrcOptics(int2 cell, bool withSource)`.
- Produces: `withSource` writes intrinsic `emission + thermal` only; no `angularMean` call.

- [ ] **Step 1: Change the source term**

In the real scene branch, replace:
```cpp
const float3 prior = angularMean(float2(cell) + 0.5);
value.source = fill * (emission + thermal + unpackSourceDiffuse(material_source) * prior);
```
with:
```cpp
value.source = fill * (emission + thermal);
```

- [ ] **Step 2: Run the sealed-wall test**

Expected: still fails, now because the hit path has not been added. This confirms the source is no longer the leak.

### Task 3: Add prior face irradiance and traced-hit normal

**Files:**
- Modify: `assets/shaders/world_lighting_hrc.slang`
- Test: `hrc_prior_sky_does_not_cross_sealed_wall`

**Interfaces:**
- Produces:
  ```slang
  float3 priorFaceIrradiance(int2 cell, float2 normal);
  TaggedRay hrcIntegrate(int2 cell, float distance, float2 entry_normal);
  ```
  `priorFaceIrradiance` samples `g_fine_ch` bilinearly, interpolates C0/C1/C2, and returns:
  ```slang
  mean = C0 * Y0;
  first = normal.x != 0 ? C1 * normal.x : C2 * normal.y;
  return max(0, mean + first * (pi/4) * invSqrtPi);
  ```

- [ ] **Step 1: Implement `priorFaceIrradiance`**

Use the same 2-cell probe mapping as `angularMean` (`world_cell_position * 0.5 - 0.5`), clamp edge indices, interpolate `unpackCH(...).m_coefficients[0..2]` with ordinary bilinear weights, and apply the first-harmonic factor matching `world_lighting_hit.hitFaceIrradiance`. Higher AC coefficients are zero in the bridge.

- [ ] **Step 2: Track the entry face in `hrcSegment`**

Maintain the current cell and step. When advancing, if `tx <= ty` the crossing is X and the entered face normal is `float2(-sign(delta.x), 0)`; otherwise Y with `float2(0, -sign(delta.y))`. Pass that normal to `hrcIntegrate`; use `float2(0)` for the first cell unless the start is exactly on an entering face.

- [ ] **Step 3: Add only the opaque-hit reflection**

In `hrcIntegrate`:
```slang
const HrcOptics optics = hrcOptics(cell, false);
float3 source = unpackRGB9E5(g_hrc_source[cell_index]);
if (optics.opaque && any(entry_normal != float2(0))) {
    const uint material = g_resolved_cells[cell_index] & 0xffffu;
    const SourceMaterial material_source = g_source_materials[material];
    const float fill = sourceFillFactor(g_best_row[cell_index], g_cell_fill[cell_index]);
    source += fill * unpackSourceDiffuse(material_source) * priorFaceIrradiance(cell, entry_normal);
}
return integrateCell(optics.sigma, source, distance, optics.opaque);
```

- [ ] **Step 4: Run the sealed-wall test**

Expected: PASS — the sealed interior no longer receives sky, and the open control still does.

- [ ] **Step 5: Add a normal-facing control**

Add a test with an emitter on the left of a diffuse wall and a wall normal facing left vs right. Assert the wall's reflected contribution differs and the back face is dark. This pins the normal orientation, not only the leak.

- [ ] **Step 6: Re-run the reduced HRC suite**

Run: `./engine.tests.app --run-test app/world_lighting_hrc_tagged_gate/ --loop 1` and the cascade/codec groups.
Expected: all pass; synthetic scenes 1–6 retain their behavior.

### Task 4: Full-size publication and visual verification

**Files:**
- Test: `lib/engine/tests/app/App.WorldLighting.Cascade.Tests.cpp` (`scalar_pilot_full_size_accepts_and_publishes`)
- Shader: `assets/shaders/world_lighting_hrc.slang`

- [ ] **Step 1: Verify full-size bridge and publication**

Run the full-size test and assert the bridge record remains nonzero, scalar field variation remains, and no numeric fault occurs.

- [ ] **Step 2: Visual check on the Lighting Lab**

Run the game with HRC, start a new Lighting Lab, and inspect a closed room with exterior sky. Acceptance: no blue sky inside the sealed room; existing normal response and indirect light on visible surfaces remain.

- [ ] **Step 3: Performance check**

Run the 240-submission timing probe and an nsys capture. Confirm the prior face gather did not reintroduce the per-cell/per-trace regression: frame median should remain near the pre-change baseline (~8.3 ms in the latest capture).

### Task 5: Commit

```bash
git add assets/shaders/world_lighting_hrc.slang \
        lib/engine/tests/app/App.WorldLighting.Codec.Tests.cpp \
        lib/engine/tests/app/App.WorldLighting.Cascade.Tests.cpp \
        assets/shaders/tests/world_lighting_hrc_tagged_gate.slang
git commit -m "lighting: gather HRC indirect light at traced hit faces"
```

## Stop Conditions

- Sealed-wall energy exceeds the agreed tolerance.
- Normal-facing response is inverted or missing.
- The prior term is still present in the source cache or is double-counted.
- Full-size numeric status faults.
- Frame median regresses materially from the 8.3 ms baseline without a measured tradeoff.
