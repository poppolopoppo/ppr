# assets/shaders/

`pbmpm/solver.slang` and `pbmpm/types.slang` are the direct pinned PB-MPM
compute port owned by `engine.matter`. Their source attribution, six-entry-point
schedule plus publication validator, explicit scalar CPU/GPU ABI and admitted scope are recorded in
`pbmpm/README.md`; `pbmpm/LICENSE.md` retains the upstream BSD-3-Clause notice.

`pbmpm/terrain_motion.slang` is the production terrain adapter: sample-centred
grid coordinates, same-substep point recovery, canonical-segment sweeps and
local convex/concave vertex response. It separates geometry from retained
motion and constitutive state, certifies published positions, and rejects
unresolved/incomplete paths through the existing transaction error buffer.
Its terrain-local rounded-leg helper protects two FP32 operations on the pinned
Slang compiler; source/core arithmetic and resource layouts are unchanged.

Production Sand additionally retains a unilateral objective-volume affine impulse
and uses terrain Coulomb friction0.5 at grid and swept endpoint contacts. The
legacy volume flag gates the impulse for Sand as well as liquid. Sand gathers
its separate contact displacement for both translation and APIC; liquids and
other materials retain the base contact path. The extra shared tile is512 bytes
per64-thread group, with no new device allocation or ABI. See the shader README
for the fixed K2 gain, contact ordering and grid-scale density limitations.

## Responsibility

Slang shader assets for application render passes. `mesh_bindless.slang` is the
`TrianglePass` static-mesh program; `grid_tiles.slang` is the `GridPass` debug-grid program (flat
tinted or per-cell quads, one instance per visible chunk-sized tile). `post_process.slang` and
`present_scene.slang` supply the independent resolved-size treatment and fixed-Presentation
enlargement with its display-referred sharpen through `PostProcessPass`. The former `triangle.slang`
reference asset was deleted. Each pass owns its shader program, and diagnostic
fixtures load their qualification assets directly.

`grid_visibility.slang` supplies GridPass compute reset and cull entries. It
matches the CPU reference's conservative boxes and frustum planes, atomically
appends at most 1024 visible IDs, and writes one indirect draw record. The tile
vertex entry optionally resolves instances through those IDs. Reset, cull,
barriers and drawing share one encoder and submission.

`tests/world_lighting_backend.slang` is a test-only qualification asset for the
`app/world_lighting_backend/` group. It declares the R8_UINT jump UAV/SRV bound
as `uint` with an explicit `r8ui` image format, uint32 winner scratch reductions,
the 4/8/32-byte structured records, the four-sample target dump entries and the
history/status probes. No runtime pass loads it.

`world_lighting_codec.slang` is the shared explicit-word mirror of the C++
world-lighting records (`PackedInterval`, `PackedCH`, `PackedFeedbackCH`, `PackedDisplayCHAC`,
`SourceMaterial`, resolved cell). It decodes FP16, RGB9E5, BF16 and signed
int8 AC bytes with explicit word extraction; no native half3/int8 struct
layout is part of the ABI.
`thermal_emission.slang` owns the one `StructuredBuffer<float4>` thermal table
binding and `thermalRGB(float kelvin)` (log-spaced row interpolation, zero below
256 K, no per-temperature normalization). Both are include-only fragments.
`tests/world_lighting_codec_probe.slang` and `tests/thermal_emission_probe.slang`
are test-only entry-point wrappers for `app/world_lighting_codec/`.

`world_lighting_hrc.slang` owns medium/source publication, native-cell segment
integration at the first two levels, the interval pyramid up/down sweeps, sky
closure, draw-sector integration and reduction, per-sector display filtering and the
fine-CH bridge. The medium is a 16-byte record per native cell (RGB9E5 depth,
intrinsic source and scatter, plus flags). The bridge projects unfiltered draw
sectors onto the 512-square feedback field. Filter and reduction share native
loads for the raw and display sums of each 2×2 probe. The normalized
centre-plus-axial cross stays at native resolution and does not test media;
only the subsequent display sum masks sinks. The bridge reads both sums
together and preserves the independent projection reductions. Dense cells
contribute exposed-face incident light; wholly dense neighbourhoods use the separable
`[1,7,7,1]/16` display-DC footprint.
The RGBA16F DC and signed AC display outputs publish together. DC stores the
checked FP32 C0 as direct per-channel binary16 (alpha positive zero), so weak
channels survive a bright one; raw feedback keeps its own shared-exponent
RGB9E5 word in a separate 28-byte six-AC feedback record (C7/C8 decode as zero).
The generic eight-AC codec remains 32 bytes and rejects no live orders. A GPU jump
flood caches nearest open offsets only when the resolved sink mask changes.
`world_lighting_hrc_interval.slang`
defines the tagged interval math; `world_lighting_sky.slang` integrates the
analytic sky over direction sectors (negative hour selects a black boundary).

`world_lighting_inspect.slang` is the retained C-stage inspection overlay
(vertex `vertexInspect`, fragment `fragmentInspect`). It reconstructs the world
plane from the captured inverse view-projection and decodes only published data:
fine-CH angular mean with the two-cell probe lattice, four-order CH AC,
intrinsic emission, scatter, optical depth, transport class, ownership,
occupancy, or per-probe directional radiance rings. The continuous RGB views use shared peak normalization:
clamp RGB to nonnegative, then
divide every channel by `1 + max(R, G, B)` of the clamped color;
categorical colors are literal. Each radiance ring evaluates its own probe's
CH in the native probe-to-pixel direction and uses independent channel tonemaps.
It writes no state and is drawn after post-presentation and before native UI.

`world_lighting_projection.slang` is the `WorldLightingPass` categorical
projection: `clearWinners`, `reduceKeys`, `reduceRows` and `resolveCells` share
one native-cell coordinate/key helper over the 1024-square domain. It reads the
committed hot64/metadata rows and the 128-byte visible palette, atomic-mins
class/distance keys and stable-ID metadata ranks into two uint32 scratch grids,
and overwrites every resolved cell with terrain, the selected particle's packed
material/temperature word, or zero, and publishes the cell role. `numeric_status.slang` defines the bounded
32-byte numeric status record (invalid-state/range-error atomic minima, reserved
zero words) shared by every numeric-producing entry.
`tests/world_lighting_projection_bind.slang` is the test-only reader for the
`bind` resolved-cell/status contract.

`world_lighting_codec.slang` also owns the 128-byte `TerrainVisual` mirror and
the explicit binary16/RGB9E5/CH encoders. `TerrainVisual` carries the optional
translucent particle form (`particleOpacity`/`particleSigma`); projection uses
`particleTerrainVisual` to classify the particle candidate with that form.

`world_lighting_ch.slang` provides the include-only circular-harmonic basis and
world-cell angular mean for visible/gas readers, plus the shared deterministic
cubic B-spline reconstruction of the published Format C display field
(`chSplineWeights`/`chSplineAxis`, 4 addresses per axis, weights formed before the
addresses clamp, no spline prefilter). `grid_tiles.slang` samples the full
fine-CH coefficients through one unmasked 4x4 spline reader for terrain and for
the non-liquid particle composite: every nonzero 2D weight contributes its
decoded DC and signed AC from the same address, and no reader consults
resolved-cell sink identity. `backgroundProbeMean` evaluates the same kernel as
four grouped hardware bilinear fetches. Open background receivers use published
`HrcProbeExclusion` records to select up to two four-connected sides in each
clipped 8×8 support and renormalise the retained cubic weights. All-open
supports alias display DC. Solid receivers and pre-publication fallback use
the ordinary spline.

Slab cells reconstruct their seven stored fine-CH coefficients with a cubic
B-spline by default. `sampleSlabFineCH` shares the background's four
hardware-filtered DC fetches, and folds the cubic weight into each packed AC
probe's decode scale. **Debug → Scene → Bicubic HRC probes** can restore the
bilinear slab reader. Both kernels form weights before clamping addresses.

The archived 4× stochastic draw has an independent compile-time gate,
`PPR_CH_STOCHASTIC_PROBE_DRAW_ENABLED` (default 0). When it is one and
the grid frame's sampling word carries the committed phase, the accepted cycle and
a usable-history bit, one joint probe draw (`chStochasticDraw`/`chSplineSelect`)
selects one address of the deterministic footprint and returns it unweighted. The
draw is two interleaved-gradient taps translated by a golden-ratio temporal
stride, an analytic approximation of a spatiotemporal blue-noise mask rather than
the Wolfe mask. Production STF awaits a dedicated lighting history: one-draw
noise needed 61–502 draws for 1-code RMS, while the composed-colour history held
about 7–39 samples. Probe tests still resolve the draw explicitly.
`angularMean` stays plain bilinear as a view of the published field.

## Design

`grid_particle_prepare.slang` is GridPass-owned resident-particle presentation:
numerical72/readonly28/metadata32/packed24/history16/frame256 byte protocols. The cold row's
last word is the engine's immutable substance-property index; presentation ignores
it and retains its original physical/visual fields. Packing uses
the committed hot/cold row identity and physical metric. The pack invocation
keeps unblended previous/current world centres in a separate `float4` per
row, blending only compatible live samples before culling. Three stable visibility
scan/compaction dispatches produce ordered IDs and indirect arguments without
reordering solver storage. The packed row's fourth word is the stable-identity
material-UV seed; the palette tint is decoded from the row's own element at
shading time. `grid_tiles.slang` shares the particle quad helper.
Historical: Task 11 retired the old smooth solid/liquid splat, filter and composite
route (`grid_liquid_kernel.slang`, `grid_solid_kernel.slang`, `grid_fluid_filter.slang`).
That retirement does not describe the current non-gas surface field: `grid_tiles.slang`
now supplies marker, selection, accumulation and deferred composite entries, owned by
`App.Renderer.GridPass.ParticleSurface.cpp`; see Key Files below. Gas remains
direct, and categorical resolved-cell world lighting is independent.

`world_lighting_material.slang` is the include-only visible response:
`diffuseIrradiance(CH, float3)` and `specularRadiance(CH, float3, float)` implement
the approved circular filters, with continuous zero-XY pole limits, and
`visibleMaterialResponse` composes kD/kS, the sampled BRDF pair, authored and
thermal emission. `material_brdf_lut.slang` owns the one-time 64x128 RG16F
isotropic VNDF/Smith integration entry (`integrateBrdfLut`, 1,024 samples/texel,
alpha=max(r,0.001)) and the bilinear/clamp pair description. GridPass retains the
resulting immutable texture.

- `mesh_bindless.slang` uses PPR's row-major, row-vector convention: transforms call
  `mul(vector, matrix)`, never `mul(matrix, vector)`. View-projection remains `view * projection`.
- Pure `StructuredBuffer` fetch driven by `SV_VertexID`: no fixed-function geometry bindings, so the
  pass needs no input layout.
- Descriptor-backed `ConstantBuffer<FrameConstants> g_frame` (unchanged288B)
  and `ConstantBuffer<DrawConstants> g_draw` (16B/four scalar u32 fields) accompany
  the structured vertex/index/material/payload buffers. Root ordinary data stays
  absent, preserving the D3D12 globalParams/g_frame binding contract.
- `vertexIndirectMain` has no ordinary entry parameters. The group's first
  payload index is `g_draw.m_payload_base`; C++ writes the cached dereferenced
  per-slot draw cursor. `SV_InstanceID` remains draw-local and
  `startInstanceLocation` remains zero on every backend.
- Textures are one bindless heap, `StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures`,
  passed as a fragment entry-point `uniform` parameter alongside a single shared
  `SamplerState.Handle g_sampler`. Heap slot 0 is the reserved white fallback, `kNoTexture`
  (`0xFFFFFFFF`) resolves to it, and albedo/ORM/emissive MULTIPLY the factor values.
- Chain: `nointerpolation uint material` -> `nonuniform(g_materials[input.material])` ->
  `m_textures` -> `resolveTextureSlot` -> `nonuniform(g_textures[slot])`. The divergent material
  index needs `nonuniform(...)` because it indexes a classic SRV, not a descriptor heap.
- Opaque/mask material shading only, with ORM channel mapping (R occlusion, G roughness,
  B metallic). Blend is rejected at pack time.
- Entry points: `[shader("vertex")] vertexIndirectMain` (the only vertex entry) and
  `[shader("fragment")] fragmentMain`. The name is `vertexIndirectMain`, not `vertexMain`; the C++
  looks it up by string.
- `grid_tiles.slang` shares the row-major, row-vector convention (`mul(world, m_view_projection)`,
  `view * projection`, `[0,1]` depth, no transpose/Y flip) on the z = 0 plane. Its
  416-byte `ConstantBuffer<GridFrame> g_grid_frame` carries the raster matrix, visibility lookup
  flag, cell metric, surface/diagnostic mode and boundary material ID. Terrain sampling uses
  the per-axis source-to-target lattice pitch (Hable `S/B`, otherwise native unity).
  Ortho relief uses a fixed world-space tilt and one unshifted ARH sample; only albedo
  and normal move. Perspective relief uses the real ray. Former lens words are reserved.
  `grid_render_tuning.slang` shares the 32-byte live tuning block across the grid,
  slab and backdrop frames. These values tune visible shading and apron reach;
  optical absorption, collision geometry and Hable's history rules stay independent.
- `grid_tiles.slang` draws six non-indexed verts (two triangles) per tile rect from
  `StructuredBuffer<GridTilePayload> g_tiles` (CPU-mirrored 32 B: rect + material + cell-word base +
  flags + pad); rasterizer culling is off. Payload tables begin at zero; the
  vertex entry has no ordinary-data parameter. GPU draws resolve compact visible
  IDs; the direct reference draw indexes by instance ID.
- `grid_surface_material.slang` owns the shared palette and material response
  (`material` in bits 0-15, FP16 Kelvin in 16-31). Callers select their own
  static/slab or particle sample. The material path samples linear texture RGB times linear tint,
  authored normal/metallic/roughness/IOR (publication-validated), `V=-forward`
  for orthographic or `normalize(origin-hit)` for perspective,
  `diffuseIrradiance`/`specularRadiance`, the shared BRDF pair and one
  authored+thermal term. Continuous world-UV gradients are captured before cell
  selection in the shared material helpers. Production beauty terrain is submitted
  through `grid_slab.slang`; no categorical production quad fill remains in `grid_tiles.slang`.
- Generic material/biome/temperature/initial-matter data previews retain the tile
  entry family, their existing palette/index data and native square-cell selection.
  Initial matter fills only the complementary empty square with its existing
  fill-height data. There is no curved boundary, displacement noise, rim or shadow.
- `grid_tiles.slang` entry points: `[shader("vertex")] vertexGridMain` and
  `[shader("fragment")] fragmentGridMain`.
- `post_process.slang` consumes the resolved scene view and bloom level 0 at the
  resolved extent and writes display-linear RGBA16F. Its 32-byte
  `ConstantBuffer<PostProcessParameters>` carries the resolved width/height, bloom
  intensity, manual EV, bloom-enabled flag and reserved words. `g_linear` combines
  the bloom tap; `g_exposure` supplies the 1x1 adapted offset. `displayAgxPunchy`
  runs exactly once on scene + `intensity*bloom` with total
  `exp2(manual_ev + adapted)` exposure. Entries: `vertexPostProcess`,
  `fragmentPostProcess`.
- `present_scene.slang` is the fixed-P nearest enlargement/crop with the display-referred
  contrast-adaptive sharpen: each window pixel loads `floor(pixel/P)` from the resolved output and
  the R*P-W excess is cropped rather than stretched, while the four CAS cross taps are the four
  **resolved** neighbours one texel apart (extent-clamped) so the nearest enlargement replicates each
  sharpened texel to its whole `P x P` block. Its 32-byte constant block carries resolved extents, the
  pixel scale, the single SDR sRGB encoding decision and the sharpen strength (0 = identity and no
  cross tap read). Float targets stay linear; sRGB attachments encode in hardware, and the sharpen
  runs before that one transfer. Entries: `vertexPresentScene`, `fragmentPresentScene`.
- `luminance_histogram.slang` downsamples the valid R region to min(R,256) with
  integer partition blocks, builds the 64-bin [-8,8] log2 histogram and reduces
  a fractional 10-90% percentile mean. `auto_exposure.slang` applies the
  exponential adaptation with finite EV clamps. Production uses three dispatches:
  `computeLuminanceAndClear` retains the serial per-texel average while clearing
  bins from the first group; `buildHistogram` merges shared integer counts;
  `reduceAndAdaptExposure` totals counts with a 64-lane integer tree, then lane
  zero evaluates the original fractional-percentile mean and adaptation in order.
  The standalone entries remain for reference-vs-fused GPU qualification. The
  Luminance, Histogram and Adaptation debug scopes distinguish these dispatches.
- `display_agx.slang` is the attributed Filament Punchy approximation used for
  the display transform and the synthetic exposure brackets. Reconstruction
  and presentation never tone-map the picture.
- `exposure_fusion.slang` seeds a quarter-resolution pyramid from the valid
  scene-plus-bloom signal. It filters the lightness and relative weights of
  the metered and shorter AgX brackets (three stops by default), then accumulates the
  signed corrections from their detail bands. Range weights limit corrections
  across HDR edges. `post_process.slang` combines those corrections with the
  full-resolution bracket blend in highlights and scales the metered color
  to the fused lightness. Fixed exposure and zero fusion strength bypass fusion.
- CPU mirrors and cursor bindings live in `TrianglePass`, `GpuCaches`, and `Mesh.Types`.
- The ImGui shader remains embedded in `App.UI.ImGui.cpp`, not under this asset directory.
- CMake stages the whole shader directory beside application and relevant test executables, so
  adding or deleting a `.slang` file needs no build-system change.

## Flow

`TrianglePass::initialize` -> `IShaderService::loadModuleFromFile(<content_dir>/shaders/mesh_bindless.slang)`
-> `io::mapFile` -> `MappedFileBlob` -> `ISession::loadModuleFromSource` -> `vertexIndirectMain` +
`fragmentMain` linked into the pass-owned program and pipeline variants; `ShaderCursor` binds frame
data, the structured buffers, the `g_draw` constants per draw group, and the descriptor heap before
each draw. `GridPass::initialize` follows the same chain for `<content_dir>/shaders/grid_tiles.slang`
(`vertexGridMain` + `fragmentGridMain`), binding frame constants, tile/cell and
   diagnostic buffers, and the bindless texture heap/shared sampler. `PostProcessPass::initialize`
loads `luminance_histogram.slang`, `auto_exposure.slang`, `exposure_fusion.slang`,
`spd_bloom.slang`, `post_process.slang` and `present_scene.slang`, then binds the
resolved scene, adapted exposure, fused lightness and bloom level 0 for the
display draw. Offscreen output, fusion, bloom and metering cohorts are reused
only through accepted-submit fences.

## Integration

- **Consumers**: `engine.shader` (compile), `engine.rhi` + `TrianglePass`/`GridPass`/`PostProcessPass`
  (pipelines + constants), `game` demo.
- **Depends on**: Slang compiler; `engine.math` matrix-layout/handedness conventions (row-major,
  row-vector, left-handed +Z forward, [0,1] depth).
- **Provides**: the runtime bindless mesh shader asset for the scene pass, the grid-tile shader
  asset for the debug-grid pass, and the resolved-size post/presentation shader assets.
- **Known limitations (documented in-shader, deliberately unfixed)**: the model matrix must be a
  rigid transform or a uniform scale, since directions are rotated with `mul()` rather than the
  inverse-transpose; and `FrameConstants` carries four fields (`m_view`, `m_projection`,
  `m_inverse_view_projection`, `m_viewport_size`) that this shader never reads but that the CPU
  `sizeof == 288` assertion and `uploadFrameConstants_` still require.

## Key Files

- `mesh_bindless.slang` - the live bindless static-mesh vertex/fragment program.
- `grid_slab.slang` - `vertexSlab` and `fragmentSlab` expand the fixed vertex
  and instance streams, clip the finite world, and shade from packed static
  cells. The rasterizer writes front and wall depth. Render cases 16/17
  bridge equal-ID diagonal solids using the reversed air-lobe chords.
  Shared half-edge candidates reject against the common solid endpoint.
  A signed contour from `math::contourWords()` partitions material seams;
  two materials share one complementary coverage ramp and each shades its
  own categorical material/temperature word. Front voxel AO samples the
  3×3 neighborhood of the air voxel facing an exposed contour. It matches
  the wall's AO at the front join and attenuates only diffuse lighting.
  `grid_voxel_ao.slang` supplies the shared corner rule for both the slab
  and nearest backdrop receiver.
  Authored ARH height can extend the visible front and rear rims into air by
  at most half a cell (`h / 2`). The rear apron contributes where the wall is
  visible from the air side. Neighboring proxies select the same closest
  canonical chord. A narrow, raster-sized fade blends the outer edge over
  the live scene, and nonzero coverage writes depth at the corresponding
  slab plane. The wall and collision contour still follow the canonical chord.
- `grid_tiles.slang` - the live debug-grid tile vertex/fragment program
  (`vertexGridMain` + `fragmentGridMain`) and particle lanes: direct gas and the
  non-gas surface field's minimum-presence marker
  (`vertexParticleSurfaceMarker` + `fragmentParticleSurfaceMarker`), label selection
  (`fragmentParticleSurfaceSelect`), attribute accumulation (`fragmentParticleSurfaceAccumulate`) and
  per-scene-sample deferred composite (`fragmentParticleSurfaceComposite`).
- `grid_particle_density.slang` - include-only screen-space particle-surface mathematics: shared
  radius (R = 1.525948559 r), area-normalized cubic sigmoid over the liquid disk or
  solid rounded-square metric, retained 5/28 threshold,
  squared-radius selection metric, and threshold contour clipped to each sample's quarter-pixel
  footprint. The minimum-presence marker is integrated over the part outside the body; its
  radius is two content pixels, and its linear energy is `saturate(pi r^2 in content pixels)`
  so a subpixel row fades. The fragment supplies only constants and functions to `grid_tiles.slang`.
- `grid_particle_geometry.slang` - front/back ray intervals for the solid rounded box
  and liquid sphere, plus the rim used to anchor density support beyond each silhouette.
- `world_lighting_material.slang` - include-only visible CH diffuse/specular filters and material response.
- `material_brdf_lut.slang` - one-time 64x128 RG16F isotropic VNDF/Smith integration entry and sampling helper.
- `world_lighting_hrc.slang` - medium/source, scalar transport and the visible CH bridge.
- `world_lighting_ch.slang` - include-only CH basis/fit and angular-mean helper.
- `world_lighting_sky.slang` - analytic terminal sky sector integration (include-only).
- `post_process.slang` - resolved-size bloom combine, AgX treatment and highlight fusion.
- `exposure_fusion.slang` - quarter-resolution lightness pyramid and range-guided reconstruction.
- `present_scene.slang` - fixed-P nearest enlargement/crop, display-referred CAS and single sRGB decision.
- `luminance_histogram.slang` / `auto_exposure.slang` - metering and adaptation.
- `display_agx.slang` - display treatment included by `post_process.slang`:
  attributed Filament scalar Punchy approximation, explicit linear-sRGB/Rec.2020
  conversions and final SDR gamut clipping. See `third_party/FilamentAgX/README.md`.
- `spatial_msaa4.slang` - standalone signed linear-HDR MSAA4-to-2x spatial
  reconstruction prerequisite, currently loaded by asset fixtures. It uses an
  admitted sample-index mapping, continuous diamond weights and corrected
  lower-bucket sums; source/derivation are in `third_party/HableMSAA/README.md`.
  The raster threshold probe establishes finite coordinate brackets for tested
  pixels, not an exact/global native pattern guarantee. Runtime pattern
  admission and real terrain sample coverage were integrated in Tasks 11–14;
  the standalone shader remains the qualification fixture.
- `hable_temporal.slang` - always-on temporal Hable reconstruction
  (`reconstructTemporal`): quarter-pixel
  lattice, continuous diamond weights, contributing-original-sample bounds,
  reprojected history rejection and the 5%-25% current-frame blend.
  Scene-linear/unexposed; history reset/reprojection policy lives in
  `ReconstructionPass`, not in this shader. Four fixed residue stencils each
  load seven distinct samples once, including rendered guard samples at the
  logical edges. Padding outside the valid rectangle is explicitly zero.
- `particle_reconstruction_layers.slang` - compact native-sample records for
  two visible particle materials. `fragmentParticleSurfaceSceneLayers` emits
  them alongside the ordinary blend and motion outputs. Hable's
  `reconstructParticleLayers` keeps their radiance and the opaque underlay in
  separate histories before recombining with current coverage.
- `scene_motion.slang` - shared native-sample motion record encoding for
  Hable. Particle writers record accepted-frame displacement, positive
  view depth and contributor confidence. Static partial overdraw updates
  the overlay marker while preserving lower record lanes.
- `tests/reconstruction_probe.slang` - test-only per-sample scene writer and
  MSAA sample dump used by the reconstruction lattice/oracle agreement tests.

Generic diagnostic tiles read only their own native cell, without neighbouring
shape tables or a logical-chunk lookup binding. Catalog color textures retain
world-space metric UVs and explicit gradients in the shared material module.
Slab and particle callers pass their actual hit/view rather than importing a
tile-plane frame into shared material code.

The background program receives exact generation heights for all 4096 fine
columns in a separate 16 KiB constant buffer. The existing 304-byte frame
carries its enable flag and cell metric. Above each column's surface it draws
a sky gradient; below it retains the four authored parallax layers. The same
rendered backdrop supplies optical terrain and particle refraction.

Translucent beauty shading separates probe reflection from the opacity-weighted
body. Slabs and liquid bodies sample authored normal detail and use the same
direct and indirect reflection helpers. Both shade mapped AO as diffuse-only
and use reference-normalized roughness for the BRDF and probe filter. The
liquid depth field supplies the geometric normal; only shading sees the
perturbed normal. Height remains an opaque-terrain relief channel.

Slab and liquid surfaces with a sampled backdrop use
Beer extinction and a single-scatter estimate from the back-facing HRC
hemisphere. Slabs use authored depth with a bounded grazing scale; liquids use
their reconstructed chord. Materials without explicit display absorption use
the palette tint, and authored roughness is the bulk haze proxy. Absorption
is exaggerated in the beauty pass to distinguish short paths
from dense or grazing views. **Debug → Tuning → Transmission** controls the
subsurface scattering coefficient from 0× to 4× independently of absorption.

Optical aprons and solid particles retain their premultiplied destination blend and
trade part of their local body lighting for scatter. Refraction and liquid
backdrop replacement fade at very low opacity. Slabs and liquids bend the
view ray through the mapped normal and material IOR and compare the rays on an
exit plane parallel to the geometric interface. Slabs derive the travel length
from their thickness; liquids use the chord capped by the authored refraction
depth. **Refraction strength** ranges
from 0× to 12× and defaults to 6×. **Red/blue split** ranges from 0× to 4×
and defaults to 2.5×. Each covered ray samples red, green and blue at their
individual offsets. Partial coverage and Hable reconstruction can use a
single original MSAA sample without dropping a colour band. Zero
dispersion or zero displacement uses one backdrop tap.
Green keeps the base refraction.
These beauty-pass effects leave transport publication, coverage and depth intact.

## Selected-fork conformance fixture

`pbmpm/fork_conformance.slang` is test-only native conformance for the selected
ErikSom859c449 fork: split64/24 particle rows, GPU buckets/indirect fused stages,
explicit workgroup zeroing and guarded signed reductions. It is consumed only
by `app/matter_fork`, comparing frozen actual-WGSL words. Production GpuSolver shares `fork_core.slang` arithmetic and uses count/allocate/insert
plus two indirect fused stages at K2. Its production-path oracle leaf observes
eight post-integration stages and exact semantic restart. Circle presentation
remains a separate implementation gate. Current evidence/limitations live under
`out/diagnostics/pbmpm-recovery-20261022/native-batch1/`.

Mesh vertex triples and instance endpoint offsets use scalar storage so SPIR-V std430
retains the CPU offsets and 64-byte vertex / 96-byte instance strides. A float3
or uint3 in these locations adds alignment padding on Vulkan.
The draw word at byte 4 enables remaining XY displacement (instance bytes
88 and 92) for accepted actors. Motion bit 1 anchors the far path endpoint;
bit 0 supplies the movement classification.


The grid material palette and grid_particle_prepare MaterialColor carrier
use 128-byte rows. The version-1 optical fields retain their offsets: model
at 80 and RGB sigma at 84/88/92, followed by the particle-form fields.
Surface index, height scale, roughness reference and a reserved word are at
112/116/120/124. The particle carrier retains the existing flags at word 17.
Active program reflection and
upload descriptors check this ABI. An isolated `qualifyMaterialOptics` compute
entry reads the real TerrainVisual and reports model/sigma/S/j for readback tests;
production draw entries do not invoke it or bind its unused output resources.
Existing linear emissive RGB*strength is source function S, with absorbing
j=sigma*S, opaque source-before-stop and zero-source vacuum. No scattering,
transport refraction, terrain/matter reconstruction or scene GI is enabled here.


## Opaque spatial sampling entries

`grid_tiles.slang::fragmentGridSpatial` is a separate opt-in entry beside the
legacy `fragmentGridMain`. It statically uses `SV_SampleIndex` and evaluates
`fine_position`/`local_cell` at the indexed sample, preserving perspective
interpolation. Binary native square-cell selection does not sum AA ramps. Material
selection, texture patches, matched normal gradients and emission are evaluated
at each sample. The admitted Vulkan standard table supplies screen offsets.
The existing smooth 1x/legacy temporal entry remains distinct, with unchanged
304-byte frame and material-buffer ABIs. No transport shader is changed.

`grid_background.slang` intersects each jittered camera ray with the nearest
backdrop receiver just behind the visual slab. One DC reconstruction at this
hit lights the composited artwork, and Hable uses the same plane for all-clear
depth. The separately authored ambient fill uses local contact visibility at
each artwork plane in both the spatial draw and optical bake. The contact
falloff uses distance from the visual slab; occluders use their authored
transport rather than display opacity. Slab contact AO also affects only the
ambient fill, and its authored material AO uses the same diffuse visibility
and roughness/view-dependent specular visibility as the tile path.
The backdrop camera beam adds direct light independently of CH and AO.
Its projected centre follows the camera through the same raster crop and
jitter as the shading point. The three deeper layers retain their original
artwork plane at reference thickness plus two cells, their parallax factors,
and their back-to-front order.
The sample-rate entries write defined colour throughout the
viewport without terrain coverage tests. Optical surfaces read the immutable
1x artwork bake, which also supplies the legacy copy entry.

`spd_bloom.slang` supplies three compute entries to `PostProcessPass`:
`prefilterBloom` (exposure-aware ceil(R/2) soft-knee + Karis bright pass),
`downsampleBloom` (one unweighted 2x2 box dispatch per coarser level, with taps
clamped to the last valid texel), and `upsampleBloom` (the weighted descent:
`w_l*raw_l + tent(result_(l+1))`, with the coarsest level applying `w_last`
alone; the tent is separable [1,2,1]/4 sampled one coarse texel apart with a
linear clamp sampler). Level 0 is ceil(R/2); later levels are ceil(previous/2),
stopping at 1x1 or six separately allocated RGBA16F images. The reflected 64-byte
`BloomParameters` block carries source/src/dst extents, exposed-unit threshold and
soft knee, manual EV, level, the upsample-add flag and reserved words. The prefilter samples the 1x1
adapted offset and converts threshold/knee to scene units exactly once:
`threshold/E`, `0.5/E` with `E=exp2(manual_ev+adapted)`.
`exposure_fusion.slang` and `post_process.slang` add level 0, scaled by
`m_bloom_intensity`, to their own samples before evaluating the AgX brackets.

## Retired reconstruction programs

`temporal_resolve.slang` and `temporal_2x.slang` were the legacy screen-history
and reactive-MRT reconstruction programs. Task 2 removed them with `RetroPass`;
`engine.app:renderer.reconstruction_pass` now owns the always-on Hable temporal
reconstruction, its history pair and its sample-rate scene entries.
`spatial_msaa4.slang` remains as the independent kernel/sample-pattern
qualification asset, not a runtime selector.
