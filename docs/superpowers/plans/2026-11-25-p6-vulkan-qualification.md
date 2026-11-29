# P6 — Vulkan radiance-circle qualification

`radiance=9` appends to P5 without renumbering it. The UI, CLI, persisted
overlay, display exercise, and C-stage shader use the same diagnostic domain.
The original overlay faithfully implemented the DC-only P6 spec. The directional
overlay instead evaluates the accepted **display** probe at the native
probe-centre-to-pixel direction. There was no prior azimuth to reverse or
misaddress. The bridge already publishes directional AC; no fitting, transport,
visible-material filtering or record layout changed.

The fragment checks the specified 3×3 probe neighbourhood. Its largest
possible outer radius is 0.90 cells, so it discards farther probes before any
CH read. At most one probe can pass that radius bound. A dark or uniform record
needs only DC and scale; a directional candidate decodes the signed AC and
evaluates four basis pairs without trigonometry. A hit needs at most four
medium reads, only to determine whether the winning probe's entire 2×2 block
is a sink. Zero fade skips all of those reads. Ring colours and the lattice
share the existing single target sRGB conversion. The radius keeps `x/(1+x)`
instead of AGX: an independent monotonic map preserves the calibrated channel
ordering and ties. The overlay adds no allocation or work when disabled.

## Diagnostic audit

Every mode uses the same camera unprojection to `z=0` and converts metres once
to native cells. Cells use row-major `floor(native)` in `[0,1023]²`; exterior
is black. The [binding path][binding] passes the accepted display CH, published
medium and resolved/role buffers, and the publication's base visuals.

| Mode | Quantity and coordinates | Verdict |
|---|---|---|
| `probes` | Accepted `g_fine_ch.m_dc` scaled by `Y0`, bilinear at `native/2 − 0.5` with clamped taps, plus two-cell lattice | Intended angular mean, not a substitute for the reference's ring |
| `source` | `g_hrc_medium.source` at the native cell, RGB9E5 intrinsic material plus thermal emission after fill; same word as the intrinsic source publication | Correct P5 emission (the plan's `m_emission`); excludes feedback and is intentionally direction-blind |
| `scatter` | `g_hrc_medium.scatter` at the native cell, RGB9E5 transmissive feedback asymptote; dense or vacuum is zero | Correct P5 scatter, not directional dense hit-face gather or chord-integrated radiance |
| `transport` | `g_hrc_medium.sigma`/`flags` at the native cell; zero = black, positive non-sink = amber, all RGB depths ≥8 or opaque fallback = violet | Correct decoded transport classification, not authoring or exposure geometry |
| `sigma` | `g_hrc_medium.sigma` at the native cell, RGB9E5 depth per cell after jitter, cap and packing, before chord-length integration | Correct P5 depth, not authored inverse metres |
| `ownership` | `g_cell_role` at the native cell (empty/terrain/particle = black/white/cyan) | Correct P5 categorical role, independent of material occupation |
| `occupancy` | `g_resolved_cells` material ID at the native cell, then `g_visuals[material]` base optical-blend flag and emission strength; empty black, receive-only cyan, other occupied white | Correct retained base-visual view; not role, actual thermal brightness or transmissivity |
| `ch_ac` | Containing `g_fine_ch[floor(native/2)]`; norm of RGB AC coefficients only, plus first-order luminance direction tick from `2p+1` at sufficient zoom | Correct magnitude/first-order orientation, not a signed directional reconstruction. The [P5 Lab capture][p5] found 430,843 heat-gradient pixels; the fixture distinguishes first-order ticks, heat-only AC, and DC-only black |
| `radiance` | One accepted display `g_fine_ch` record per eligible candidate, at `normalize(native − (2p+1))`; medium depths/flags of the winning four native cells for muting | Old DC-only read obeyed the old spec but was isotropic. New angular slice matches the prototype's SuperSampling intent. All-sink display probes can still be isotropic by design |

Packed transport depth and the authored exposure mask need not agree near the
threshold; P5 `transport` and the existing P6 muting intentionally read the
published medium. The display bridge's exposure selection has not changed.

## Prototype comparison

The reference is [`docs/oni_v22.slang`][oni]. `Y0=1/sqrt(2π)` and
`Ym=1/sqrt(π)` match `kHrcY0`, `kChY0`, `kChInvSqrtPi`,
`kMaterialInvSqrtTwoPi` and `kMaterialInvSqrtPi`; `kInvY0` is `sqrt(2π)`.

| Reference function | Comparison |
|---|---|
| [CH `project`][oni-project] | Projects `L Δθ` at a sample direction. [`hrcProjectCH`][bridge] integrates each piecewise-constant 45° sector exactly. For the four taps, `Σ sector_integrals / π` is `Σ integrals / (4 Δθ)`; the `1/8` average then sets `C0=mean/Y0`. AC uses `2 sin(mπ/8)/(m sqrt(π))`, the sector integral of the basis at each centre, not an extra Lanczos window. `cos4` is zero at these centres; `sin4` is an alternating Nyquist mode deliberately suppressed. |
| [Streamer `add`/`resolve`][oni-stream] | Tracks weighted DC and the projection of the constant basis; subtracts `mean * Σ(w basis)` before the Lanczos window. PPR's [general CH accumulator][ch] does that algebra (relative to the first sample) with an additional quadrature normalization for arbitrary total weight. HRC does not call that accumulator: on its complete equal-width circle `∫cos(mθ)=∫sin(mθ)=0`, so subtracting the mean changes no AC. Replacing dense spatial taps adds a constant DC term; it does not remove angular sectors. |
| [CH `evaluate` / `evaluateWindowed`][oni-eval] | `evaluate` is unclipped basis reconstruction followed by a zero floor, at `atan2(y,x)`. The alternate `evaluateWindowed` negates XY and multiplies by `exp(-0.1m²)`; SuperSampling's diagnostic does not use it. P6 matches `evaluate` with the equivalent unit-vector recurrence; the radius tonemap supplies the floor and upper bound. Exact probe centre uses DC because it has no azimuth. |
| [CH diffuse and specular][oni-shading] | Both use `atan2(y,x)`. Base PPR diffuse uses the same `1/(1+m²)`, `|N.xy|` and `π` scaling. Terrain P4 intentionally changes the diffuse normal, gain and clamp. PPR specular uses the same `exp(-5m² roughness²)` plus `|R.xy|^m` to remove AC at the pole. Neither filter is applied to the rings. |
| [Cascade `probe_size`, `probeCenter`, `probeSample`, `probeDir`, indexing and load/store][oni-cascade] | Cascade levels use `2 << level`, `(p+0.5)*size`, bilinear `map/size−0.5`, uniform angular steps with optional frame phase, clamped cell/angle addressing, and FP16 interval packets. HRC uses staggered, quadrant-rotated native rays and eight fixed sectors at `−22.5°+45°s`; the fine record is not a Cascade radiance/transmittance packet. |
| [SuperSampling centre, sample, load/store][oni-ss] | Size 2, centre `2p+1`, bilinear `map/2−0.5`, clamped row-major 512-square lookup. PPR uses that same fine geometry in native cells. PPR `sampleFineCH` interpolates decoded coefficients before evaluation (with receiver-side sink rejection); prototype surface readers bilinearly mix evaluated probe results. Prototype `Radiance9` uses one exponent and **unsigned** 9-bit mantissas even for AC; it clips negative coefficients. PPR preserves their signs. |
| [SuperSampling `update2` and `update`][oni-update] | Both gather four parent probes with bilinear weights, merge near and far radiance, and pass `weight * 2π/parent.num_dirs` to the streamer. `update2` traces toward parent-basis endpoints from a TAA-offset centre; active `update` re-aims through a local AABB hit. Both lerp fitted coefficients toward history with `exp(-2 dt learning_rate)` after the first frame. HRC instead spatially averages native `2×2` sector integrals; quadrant publication is not SuperSampling's fit or temporal lerp. |
| [SuperSampling `eval`, diffuse and specular][oni-ss-eval] | `eval` calls `evaluate` on one selected probe without a shading filter. The production prototype diffuse/specular paths mix four evaluated samples. The new ring uses the single candidate's CH, not either surface path. |
| [Both diagnostic draws][oni-debug] | Both select a nearest probe, aim from its centre to the pixel (`normalizeSafe` with a +Z fallback), then AGX-map RGB to radii `(size/2−5.5*ddxy_len)*intensity` with channel strokes and a max-channel glow. `Cascade.eval` actually sums raw directional packets with a positive cosine-like weight and `π/num_dirs`, not CH; `SuperSampling.eval` is the direct CH analogue. P6 adopts the direction, not the reference's radius rule, glow, AGX or nearest-only selection. |

## CH consumer matrix

`U` = used, `–` = unused by the result. `U*` = the reader supports and evaluates
order 4, but the normal HRC bridge writes it as zero. Numbered columns include
both cosine and sine for that order. A decoder loading every word is not by
itself evidence that the result uses every order.

| Consumer and source | DC | 1 | 2 | 3 | 4 |
|---|---:|---:|---:|---:|---:|
| Dense transport [`priorFaceIrradiance` / `hrcPriorFace`][face] → `hrcIntegrate` | U | U | – | – | – |
| Dense display [`hrcDisplayFaceIrradiance`][display-face] → axial or diagonal `hrcPriorFace`; sink incident value is inserted as DC by the [bridge][bridge] | U | U | – | – | – |
| Transmissive scatter [`hrcPriorDC` / `hrcScatter`][scatter] | U | – | – | – | – |
| [`diffuseIrradiance` / `terrainDiffuseIrradiance`][material-basis], called through [solid response][solid] and [terrain P4 response][terrain] | U | U | U | U | U* |
| [`specularRadiance`][specular], via [`visibleMaterialResponseWithDiffuse`][spec-call] in [categorical terrain and solid particles][categorical] | U | U | U | U | U* |
| [`sampleFineCH`][fine], called by [categorical terrain, including optical cells][terrain-call], and [reconstructed non-liquid particles][particle] | U | U | U | U | U* |
| [Liquid particle response][liquid] bypasses `sampleFineCH`; only its already lit backdrop can indirectly carry DC | – | – | – | – | – |
| [Gas particle][gas], [background receiver][background], and [`probes`][inspect-fragment] via `angularMean` | U | – | – | – | – |
| [Directional `radiance`][inspect-rings] | U | U | U | U | U* |
| [`ch_ac` magnitude and tick][inspect-ac] (tick uses only order 1) | – | U | U | U | U* |
| [Codec GPU decode][decode] and [CPU unpack][host-decode], [bridge readback][test-bridge], [scalar finiteness check][scalar-ch] | U | U | U | U | U |
| [Material probe evaluations][material-probes] / [P4 frozen-specular comparison][p4-probe] | U | U | U | U | U |
| [Material tap/mean readback][test-mean] and [scalar incident DC readback][scalar-dc] | U | – | – | – | – |
| [P5 AC fixture][test-ac] supplies first-order and synthetic order-4 heat | – | U | – | – | U |
| [Settlement fixture][test-publication] compares the entire storage byte-for-byte; [projection binding][bind-probe] and [backend][backend-probe] fixtures only declare the CH buffer | – | – | – | – | – |

### Analytic A/B from the same eight sectors

Probe 0 has `K=(4,2,1)` added in `[-π/4,0]` above the same `K/8` pedestal
in every sector (density, not integral). Four unequal spatial taps average
to that density. Test inputs are GPU sector integrals, `density*π/4`;
the test dispatches production `hrcBridgeCH` and decodes its display and
feedback records on the CPU. These records were bit-identical for all-open
probes. Uniform and alternating inputs have ≤`2e−6` residual AC in orders
1–3; both order-4 terms are exactly zero.

`Streamer::resolve` below is a CPU analytical calculation from the reference
equations using the same eight equally weighted centres. Its correction
term vanishes because the eight basis vectors sum to zero except for the
constant; its Lanczos window remains. The packed reference row separately
simulates its actual unsigned codec. `L` uses all orders, before tonemapping.
The ratios in the table are for red (other channels scale except for packing).

| Fit / decode | `C0` RGB | `Cc1` RGB | `Cs1` RGB | `L(+X)` | `L(−X)` | Ratio |
|---|---|---|---|---:|---:|---:|
| Exact HRC sector integral | (2.506628, 1.253314, 0.626657) | (1.595769, 0.797885, 0.398942) | (−0.660989, −0.330495, −0.165247) | 2.837042 | 0.436198 | 6.5040 |
| HRC Vulkan readback | (2.507812, 1.250000, 0.625000) | (1.595768, 0.804167, 0.402083) | (−0.665951, −0.326693, −0.163346) | 2.836550 | 0.440434 | 6.4403 |
| Reference `resolve`, before packing | (2.506628, 1.253314, 0.626657) | (1.531895, 0.765948, 0.382974) | (−0.634532, −0.317266, −0.158633) | 2.592520 | 0.477795 | 5.4260 |
| Reference `Radiance9` pack/unpack simulation | (2.507812, 1.250000, 0.625000) | (1.531250, 0.765625, 0.382812) | (0, 0, 0) | 2.591663 | 0.475952 | 5.4452 |

The first red harmonic peaks at `−22.65°` after signed quantization, versus the
expected `−22.50°`. Quantization shifts the prototype peak to `0°` when its
negative sine coefficient is clamped; the ±X ratio alone cannot detect that
error. The P6 pixel test therefore also uses a negative native-Y component.

The following terms use the same HRC GPU readback, red channel, before the
reconstruction's final nonnegative clamp. For in-plane normals `±X`, the
unmodified diffuse filter multiplies AC by `π/(1+m²)`; the overlay uses
unfiltered `L` before applying the per-channel curve.

| Order | Decoded `Cc`, `Cs` (red) | `hypot(Cc,Cs)` or C0 | Ring `L` contribution `(+X, −X)` | Diffuse `E` contribution `(+X, −X)` |
|---|---|---:|---|---|
| 0 | — | 2.507812 | (1.000472, 1.000472) | (3.143077, 3.143077) |
| 1 | (1.595768, −0.665951) | 1.729152 | (0.900316, −0.900316) | (1.414213, −1.414213) |
| 2 | (1.130860, −1.130860) | 1.599278 | (0.638019, 0.638019) | (0.400879, 0.400879) |
| 3 | (0.527734, −1.281641) | 1.386040 | (0.297742, −0.297742) | (0.093538, −0.093538) |
| 4 | (0, 0) | 0 | (0, 0) | (0, 0) |

P4 terrain doubles those AC contributions for in-plane normals before its
clamp. Neither side hits the clamp in this fixture; red irradiance is about
`6.96034` versus `0.92933`. Dropping orders 2 and 3 would change both values
before the BRDF, not just the debug ring.

**No format change.** The premise is false for orders 2 and 3: both are live
in production scene shading before the overlay and far above the storage
step. Order 4 alone is deliberately absent in bridged production data, but
removing only it would not justify changing this accepted four-order payload
and its exercised readers in the P6 fix. The record remains stride 32, alignment
4: RGB9E5 DC at offset 0, common FP32 scale at 4, 24 signed bytes at 8, decoded
as `signed_byte * scale`, where `scale = max(abs(AC))/127`. On this fixture
the AC step is `0.012565` coefficient or `0.007089` radiance; max absolute
coefficient error is `0.006282`, within half a step. Each 512² field is
8,388,608 bytes; the two slots for each of display and feedback total 32 MiB.
Delta: zero bytes per probe or field, no stride/bandwidth change to bridge,
gather or shading. The enabled ring consumes AC words it previously ignored;
this is a read/evaluation cost only for the diagnostic, not a DRAM measurement.

## Vulkan oracles

- `inspection_radiance_uses_uniform_radii_and_exact_two_cell_blocks` uses known
  packed DC for a nominal `(4, 1, 0.25)` angular mean. Its approximate radii
  are `(0.650, 0.425, 0.200)` native cells; the oracle accounts for RGB9E5
  quantization. It checks the bright R/G/B radii and a dark point between
  the outer and middle rings, at 32 and 64 pixels per native cell. The
  four quadrants of the first probe prove its exact 2×2 block mapping.
  Other probes verify a white triple tie, a yellow two-channel tie,
  no zero-channel ring, no ring from a black record, corners and exterior,
  and 50% linear intensity for four sinks versus full intensity for three.
- `inspection_radiance_stroke_is_capped_and_fades_with_lattice` aligns a known
  world point with a pixel centre to test the ring and lattice independently
  at 3, 4.5 and 6 pixels per probe. The expected fade is `(0, 0.5, 1)` in
  linear light. A sample 0.15 cells from the ring at 4.5 pixels per probe
  must be black; the uncapped 0.75-pixel half-width would include it.
- `inspection_radiance_resolves_opposite_directions_of_the_same_probe` writes a
  known first harmonic at one probe and measures actual ring strokes along an
  in-plane diagonal at 128 pixels/cell. Before the fix the radii were
  `0.469563 / 0.469563 = 1.0000` and the test failed. After the fix they were
  `0.546903 / 0.303835 = 1.8000`, within one diagonal pixel of `0.55 / 0.30`.
  Uniform control: `0.469563 / 0.469563 = 1.0000`.
- `gpu_hrc_bridge_projects_a_one_sided_sector_at_the_correct_azimuth` is the
  independent GPU fit/readback above; it checks exact sector integrals within
  packing precision, DC, the uniform/alternating/black controls, and equality of
  all-open display versus feedback.
- `editor_inspection_stamp_matches_submitted_world_camera_and_revision`
  exercises each enabled mode including `radiance` through the production
  C stage. It verifies the submitted stamp and compares the full resolved,
  fill, source, medium, role, and fine-CH buffers before and after the draws.
  `off` continues to present without a stamp.

## Validation

Linux `clang-dev`, Clang 23.1.5, Slang 2026.17.1, Vulkan, NVIDIA GeForce RTX
2080 / 620.70.06. Logs and source fingerprints are in
`out/diagnostics/p6-directional/`.

| Gate | Result |
|---|---|
| Changed-line format fix, check and semantic style | 0 / 0 / 0 |
| Slang `vertexInspect` and `fragmentInspect`, row-major SPIR-V; Vulkan 1.3 `spirv-val` | Passed; radiance's DC fast path does not load packed AC words |
| `cmake --build out/build/clang-dev --parallel 2 --target engine.tests.app app.game game.tests` | Passed (16.84 s) |
| Focused GPU test filter: three radiance leaves, published inspection views, one-sided bridge | 5/5 leaves passed; the new radiance leaf failed on the original shader as expected |
| `world_lighting_material` and `world_lighting_codec` CTest entries | 2/2 passed (108.63 s), including the P4 diffuse drift, bounds, and specular/NoV bit comparison |
| `ctest --preset clang-dev` | 58/58 passed (960.61 s) |
| `ctest --preset clang-dev-gpu` | 15/15 passed (869.17 s), including material, codec, settlement, and the scalar model's dense hit-face and transmissive-feedback gates |

CLion did not have this worktree open. DXIL/D3D12 execution, a new stock-Lab
capture and GPU timing for the enabled ring were not measured in this pass.

[binding]: ../../../lib/engine/app/renderer/App.Renderer.WorldLightingPass.cpp#L999
[p5]: 2026-11-25-p5-vulkan-qualification.md
[oni]: ../../oni_v22.slang
[oni-project]: ../../oni_v22.slang#L5906
[oni-stream]: ../../oni_v22.slang#L6028
[oni-eval]: ../../oni_v22.slang#L5929
[oni-shading]: ../../oni_v22.slang#L5968
[oni-cascade]: ../../oni_v22.slang#L6175
[oni-ss]: ../../oni_v22.slang#L6698
[oni-update]: ../../oni_v22.slang#L6739
[oni-ss-eval]: ../../oni_v22.slang#L6843
[oni-debug]: ../../oni_v22.slang#L9663
[ch]: ../../../assets/shaders/world_lighting_ch.slang#L75
[bridge]: ../../../assets/shaders/world_lighting_hrc.slang#L753
[face]: ../../../assets/shaders/world_lighting_hrc.slang#L421
[display-face]: ../../../assets/shaders/world_lighting_hrc.slang#L662
[scatter]: ../../../assets/shaders/world_lighting_hrc.slang#L312
[material-basis]: ../../../assets/shaders/world_lighting_material.slang#L26
[specular]: ../../../assets/shaders/world_lighting_material.slang#L74
[spec-call]: ../../../assets/shaders/world_lighting_material.slang#L150
[categorical]: ../../../assets/shaders/grid_tiles.slang#L1034
[solid]: ../../../assets/shaders/grid_tiles.slang#L1121
[terrain]: ../../../assets/shaders/grid_tiles.slang#L1312
[terrain-call]: ../../../assets/shaders/grid_tiles.slang#L1451
[fine]: ../../../assets/shaders/grid_tiles.slang#L838
[particle]: ../../../assets/shaders/grid_tiles.slang#L2631
[liquid]: ../../../assets/shaders/grid_tiles.slang#L1060
[gas]: ../../../assets/shaders/grid_tiles.slang#L1863
[background]: ../../../assets/shaders/grid_background.slang#L125
[inspect-fragment]: ../../../assets/shaders/world_lighting_inspect.slang#L227
[inspect-rings]: ../../../assets/shaders/world_lighting_inspect.slang#L157
[inspect-ac]: ../../../assets/shaders/world_lighting_inspect.slang#L115
[decode]: ../../../assets/shaders/tests/world_lighting_codec_probe.slang#L40
[host-decode]: ../../../lib/engine/app/renderer/App.Renderer.WorldLighting.cpp#L207
[test-bridge]: ../../../lib/engine/tests/app/App.WorldLighting.Codec.Tests.cpp#L1281
[scalar-ch]: ../../../lib/engine/tests/app/App.WorldLighting.Scalar.Tests.cpp#L1333
[scalar-dc]: ../../../lib/engine/tests/app/App.WorldLighting.Scalar.Tests.cpp#L980
[material-probes]: ../../../assets/shaders/tests/world_lighting_material_probe.slang#L166
[p4-probe]: ../../../assets/shaders/tests/world_lighting_material_probe.slang#L108
[test-mean]: ../../../assets/shaders/tests/world_lighting_material_probe.slang#L194
[test-ac]: ../../../lib/engine/tests/app/App.WorldLighting.Material.Tests.cpp#L3546
[test-publication]: ../../../lib/engine/tests/app/App.WorldLighting.Settlement.Tests.cpp#L1619
[bind-probe]: ../../../assets/shaders/tests/world_lighting_projection_bind.slang#L15
[backend-probe]: ../../../assets/shaders/tests/world_lighting_backend.slang#L68
