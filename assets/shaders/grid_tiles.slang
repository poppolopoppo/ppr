#include "world_lighting_codec.slang"
#include "grid_render_tuning.slang"
// The one particle shape constant set, shared with the prepare cull.
#include "grid_particle_native.slang"
// Screen-space density kernel and composite mathematics. The 1x accumulation
// and sample-rate composite entries near the end of this file consume it; the
// direct entries below are unchanged.
#include "grid_particle_density.slang"
#include "grid_particle_geometry.slang"
#include "particle_reconstruction_layers.slang"

// ------------------------------------------------------------------
// generic tile and particle frame inputs
// ------------------------------------------------------------------

// Grid tile pass: flat tinted or per-cell quads, one instance per visible chunk-sized
// tile. Row-major, row-vector convention: transforms call
// mul(vector, matrix), never mul(matrix, vector). View-projection remains
// view * projection with [0,1] depth, no transpose, no Y flip. Optional immutable
// world radiance and catalog texturing remain content-owned explicit inputs.
// These quads serve generic square-cell data previews; production terrain uses grid_slab.slang.
struct BackgroundLayer {
    uint m_texture_index;
    uint m_order;
    uint m_color_rgba;
    float m_repeat_period_m;
    float m_parallax_factor;
    float m_linear_tint_r;
    float m_linear_tint_g;
    float m_linear_tint_b;
};
struct GridFrame {
    // Unjittered view * projection, followed by the per-slot visibility mode.
    float4x4 m_view_projection;
    uint m_use_visible_ids;
    float m_cell_size_m;
    uint m_surface_mode;
    uint m_boundary_material_id;
    float4x4 m_inverse_view_projection;
    float4 m_viewport;
    float2 m_camera_spot_center; // Local to the current raster, in pixels.
    uint m_has_background;
    uint m_reserved_sampling0;
    BackgroundLayer m_layers[4];
    float m_camera_world_x;
    float m_camera_world_y;
    float m_camera_world_z;
    float m_camera_forward_x;
    float m_camera_forward_y;
    float m_camera_forward_z;
    uint m_camera_ortho;
    // Availability bits for the categorical publication. Bit 0 is the resolved
    // cell and fine-CH publication this terrain pass shades from. Bit 1 is the
    // committed particle-ownership grid (g_best_row) bound for that same
    // submission's projection attempt; it is never set while the zero fallback
    // is bound, so it alone authorizes reading the 1-Mi-cell grid. Consumers
    // that only need the categorical publication test the word as nonzero.
    uint m_has_resolved_cells;
    float m_material_gradient_scale_x;
    float m_material_gradient_scale_y;
    uint m_reserved_sampling1;
    uint m_reserved_sampling2;
    float4 m_ambient_irradiance; // RGB: ambient fill; W: inverse visible window width, or zero with spotlight off.
    GridRenderTuning m_tuning;
};
// EGridDiagnosticMode::particle_coverage (ordinal pinned by a C++
// static_assert in App.Renderer.GridPass.cppm).
static const uint kParticleCoverageDebugMode = 5u;
static const uint kGridFrameHasResolvedCells = 1u;
static const uint kGridFrameHasParticleOwnership = 2u;
static const uint kGridFrameHasCellRoles = 8u;
static const uint kGridFrameHasParticleSurfaceFineCH = 4u;

// CPU mirror GridTilePayload: 32 B = 16 rect + 4 material + 4 base
// + 4 flags + 4 pad,
// 16-aligned. m_rect is min_x, min_y, max_x, max_y in world-cell units on
// the z = 0 plane; m_material is the element/material tint index. Field
// order, widths, signedness, and offsets are asserted on the CPU side.
struct GridTilePayload {
    float4 m_rect;
    uint m_material;
    uint m_cell_word_base;
    uint m_flags;
    uint m_pad;
};

// Global scope carries NO ordinary data: a ConstantBuffer nested beside
// $Globals ordinary data is misbound (D3D12SerializeRootSignature then
// reports the generated globalParams b0 overlapping g_grid_frame b1), which
// fails program creation. Frame values belong in the explicit constant buffer.
ConstantBuffer<GridFrame> g_grid_frame;
StructuredBuffer<GridTilePayload> g_tiles;
StructuredBuffer<uint> g_visible_ids;
// Physical slot n occupies 8192 words at n*8192; low halfword = even cell,
// high halfword = odd cell. Only read when payload flag bit 0 is set.
StructuredBuffer<uint> g_cell_materials;
StructuredBuffer<GridVisual> g_terrain_visuals;

// Terrain pass selector: 0 draws every material in one pass (the legacy
// reference lanes), 1 discards optical-blend (translucent) cells for the
// depth-writing opaque pass, 2 discards opaque cells for the blended
// translucent pass. The same 128x128 chunk quad geometry is drawn twice.
// The direct particle entry uses the same block to select gas.
struct GridPassSwitch {
    uint pass;
    uint particle_class;
    uint pad;
    uint pad2;
};
ConstantBuffer<GridPassSwitch> g_grid_pass;
// Written before the surface pass; this is never the active color attachment.
Texture2D<float4> g_backdrop;
// Renderer-owned packed 24-byte particle presentation row; the writer is
// PresentationRow in grid_particle_prepare.slang and the CPU twin is
// pP::ParticleGpu in App.Renderer.GridPass.cppm. Position and radius are world
// metres (not cells and not quantised); the material and motion fields are
// packed and the fourth word is the stable-identity UV seed. Every field name
// and offset reflects against the CPU twin.
struct ParticleGpu {
    float2 m_position; // 0:  world metres
    float m_radius_m; // 8:  metres
    uint m_material_flags_temperature; // 12: material 12 | class 4 << 12 | binary16 K << 16
    uint m_uv_seed; // 16: stable-identity material-UV seed
    half2 m_motion; // 20: native cells per solver step
};
static const uint kParticleMaterialMask = 0xfffu;
// Class nibble of material_flags_temperature. It sits beside the material id
// because a gas row and a solid particle can share one material id. Bits 2..3
// are reserved; solid versus liquid is selected by the material's own surface
// flags at shading time.
static const uint kParticleClassGas = 1u;
// Draw classes select ownership and depth/blend state, not a phase metric.
static const uint kParticleDrawGas = 0u;
static const uint kParticleDrawOpaque = 1u;
static const uint kParticleDrawOptical = 2u;

Texture2D<float4> g_particle_mask;
SamplerState g_particle_mask_sampler;
StructuredBuffer<ParticleGpu> g_particles;
// Per-row six-byte conic draw records, pair-packed into three uints per two rows
// by the same prepare rank that advances the canonical history. Writer: the
// pair-packed layout documented in grid_particle_native.slang; the density splat
// vertex decodes one record with two aligned uint loads. A structured buffer of
// uints, exactly like g_particle_ids: the packing is explicit, and the slot
// buffer carries a stride but no format. The gas entry does not read it.
StructuredBuffer<uint> g_particle_conic;

// Per-frame splat scale and per-composite sample ownership.
struct ParticleSurfaceFrame {
    // One density pixel in world metres at the particle centre layer.
    float m_pixel_world;
    // The composite class of the current composite draw (kParticleDrawOpaque or
    // kParticleDrawOptical); zero for the selection and accumulation passes,
    // which serve every admitted class in one draw and let the label choose.
    uint m_composite_class;
    float m_slab_thickness;
    // Marker selection uses this word for the footprint index instead.
    uint m_sample_count;
};
ConstantBuffer<ParticleSurfaceFrame> g_particle_surface;

// ------------------------------------------------------------------
// particle phase and class admission
// ------------------------------------------------------------------

// The composite class a label's own palette record selects. Opaque and optical
// composites read the same label and the same reconstructed attributes;
// exactly one of them owns the sample.
uint particleSurfaceClass(uint material) {
    GridVisual visual = particleRoleVisual(g_terrain_visuals[min(material, 65535u)]);
    return (visual.m_surface_flags & kSurfaceOpticalBlend) != 0u ? kParticleDrawOptical : kParticleDrawOpaque;
}
struct DiagnosticColor {
    uint m_color_rgba;
    float m_fill_height_fine;
    uint2 m_reserved;
};
StructuredBuffer<uint> g_diagnostic_indices;
StructuredBuffer<DiagnosticColor> g_diagnostic_colors;

// ------------------------------------------------------------------
// categorical cell publication
// ------------------------------------------------------------------
// The world-lighting owner publishes one packed material+temperature word per
// native cell.
static const uint kResolvedEdge = kParticleNativeEdge;
StructuredBuffer<uint> g_resolved_cells;
// Committed per-native-cell winner grid from the same projection attempt, one
// word per cell; 0xffffffff means no particle winner. Terrain reads it only to
// retire the categorical base of particle-owned cells (plan §3), the particle
// draw to occlude. It is read-only here and never identifies ownership by
// material. The Q16 fill accumulation of the same attempt is not read here: the
// prepare pass's fused target is its only consumer now.
StructuredBuffer<uint> g_best_row;
// Per-cell role publication: 0 empty, 1 terrain, 2 particle. Read only when
// kGridFrameHasCellRoles is set; otherwise the legacy winner grid is used.
StructuredBuffer<uint> g_cell_role;

#include "grid_surface_material.slang"

uint diagnosticIndex(int2 sample) {
    if (any(sample < int2(0)) || any(sample >= int2(4096))) {
        return 0u;
    }
    uint2 cell = uint2(sample);
    uint chunk = (cell.y / 128u) * 32u + cell.x / 128u;
    uint index = (cell.y % 128u) * 128u + cell.x % 128u;
    uint packed = g_diagnostic_indices[chunk * 8192u + index / 2u];
    return ((index & 1u) != 0u) ? (packed >> 16u) : (packed & 0xffffu);
}

struct GridVertexOutput {
    float4 position: SV_Position;
    nointerpolation uint material: MATERIAL;
    nointerpolation uint cell_word_base: TEXCOORD1;
    nointerpolation uint flags: TEXCOORD2;
    float2 local_cell: TEXCOORD0;
    float2 fine_position: TEXCOORD3;
};

// Deterministic tint from the low 3 bits: the 8 corners of a dim/bright
// cube, so adjacent element ids never alias. No palette table, no texture.
float3 gridTint(uint material) {
    uint index = material % 8u;
    float red = ((index & 1u) != 0u) ? 0.85 : 0.15;
    float green = ((index & 2u) != 0u) ? 0.85 : 0.15;
    float blue = ((index & 4u) != 0u) ? 0.85 : 0.15;
    return float3(red, green, blue);
}

// Every payload table begins at zero. GPU visibility supplies compact indices;
// direct draws use the instance ID.
// No vertex ordinary-data range is needed alongside the fragment sampler handle.
[shader("vertex")] GridVertexOutput vertexGridMain(
    uint sv_vertex_id : SV_VertexID, uint sv_instance_id : SV_InstanceID) {
    uint tile_id = (g_grid_frame.m_use_visible_ids != 0u) ? g_visible_ids[sv_instance_id] : sv_instance_id;
    GridTilePayload tile = g_tiles[tile_id];
    float2 min_xy = tile.m_rect.xy;
    float2 max_xy = tile.m_rect.zw;
    // Six non-indexed verts: two triangles over the tile rect. Rasterizer
    // culling is off for this pipeline, so the winding is don't-care; it
    // stays consistent anyway.
    float2 corner = min_xy;
    if (sv_vertex_id == 1u) {
        corner = float2(max_xy.x, min_xy.y);
    } else if (sv_vertex_id == 2u) {
        corner = float2(min_xy.x, max_xy.y);
    } else if (sv_vertex_id == 3u) {
        corner = float2(min_xy.x, max_xy.y);
    } else if (sv_vertex_id == 4u) {
        corner = float2(max_xy.x, min_xy.y);
    } else if (sv_vertex_id == 5u) {
        corner = max_xy;
    }
    GridVertexOutput output;
    // Row-vector convention (mirrors the CPU Mango transform): translation
    // in row 3, positive clip.w for +Z view-space points. Tiles live on the
    // z = 0 plane.
    float4 world = float4(corner * g_grid_frame.m_cell_size_m, 0.0, 1.0);
    output.position = mul(world, g_grid_frame.m_view_projection);
    output.material = tile.m_material;
    output.cell_word_base = tile.m_cell_word_base;
    output.flags = tile.m_flags;
    output.local_cell = corner - min_xy;
    output.fine_position = corner;
    return output;
}

// Terrain and initial matter cover complementary square-cell samples.
float4 compositeMatter(float4 terrain, float4 matter) {
    float alpha = terrain.a + matter.a;
    return alpha > 0.0 ? float4((terrain.rgb * terrain.a + matter.rgb * matter.a) / alpha, alpha) : float4(0.0);
}

float2 backdropUv(float2 screen) {
    float2 extent = max(g_grid_frame.m_viewport.zw, float2(1.0));
    return clamp((screen - g_grid_frame.m_viewport.xy) / extent, 0.5 / extent, 1.0 - 0.5 / extent);
}

float3 backdropColor(float2 screen, SamplerState.Handle sampler) {
    return g_backdrop.SampleLevel(sampler, backdropUv(screen), 0.0).rgb;
}

// ------------------------------------------------------------------
// categorical probe addressing and generic preview response
// ------------------------------------------------------------------

// Native-cell index of the continuous world-plane sample, or 0xffffffff when
// it lies outside the published domain. The resolved word and the committed
// ownership word are both addressed by this same index.
uint resolvedCellIndex(float2 fine_position) {
    int2 cell = int2(floor(fine_position));
    if (any(cell < int2(0)) || any(cell >= int2(int(kResolvedEdge))))
        return 0xffffffffu;
    return uint(cell.y) * kResolvedEdge + uint(cell.x);
}

// Preview-only response: the fixed local relief/facing term, bounded palette
// emission and the existing true-position refraction/absorption against the
// retained background copy, then one premultiplication. It has neither CH nor
// canonical-particle thermal input.
float4 liquidSurfaceResponse(
    GridVisual visual, float3 hit, VisibleSurfaceSample sample, float2 screen, SamplerState.Handle sampler,
    bool premultiplied) {
    float3 normal = sample.m_normal;
    float3 color = sample.m_base.rgb;

    // Fixed local relief response uses PBR parameters without a world light/GI
    // dependency. Roughness widens the facing lobe; metallic colors its F0.
    float facing = saturate(dot(normal, normalize(float3(-0.35, 0.45, 1.0))));
    float3 f0 = lerp(float3(0.04), color, visual.m_metallic);
    if (visual.m_normal_texture_index != 0xffffffffu) {
        color = color * (0.72 + 0.28 * facing) + f0 * pow(facing, lerp(48.0, 2.0, visual.m_roughness)) * 0.12;
    }

    // Self color only, bounded without overflowing large finite strengths.
    color += 1.0 - exp(-visual.m_emissive_rgb * min(visual.m_emissive_strength, 80.0));
    bool optical_blend = (visual.m_surface_flags & kSurfaceOpticalBlend) != 0u;
    float opacity = sample.m_alpha_reconstructed ? (optical_blend ? saturate(sample.m_alpha) : 1.0)
                                                 : visibleSurfaceAlpha(visual, sample);
    if (g_grid_frame.m_has_background == 0u) {
        float4 surface = float4(color, opacity);
        if (premultiplied)
            surface.rgb *= surface.a;
        return surface;
    }

    if (opacity >= 1.0) {
        return float4(color, 1.0);
    }

    float2 offset_pixels = float2(0.0);
    const float refraction = g_grid_frame.m_tuning.m_refraction_strength;
    if (refraction > 0.0 && optical_blend && visual.m_ior > 1.0 && visual.m_refraction_depth_m > 0.0 &&
        any(normal.xy != 0.0)) {
        float2 displacement = artworkRefractionDisplacement(
            normal.xy, normal.z, (1.0 - 1.0 / visual.m_ior) * visual.m_refraction_depth_m, refraction);
        float4 start = mul(float4(hit, 1.0), g_grid_frame.m_view_projection);
        float4 shifted = mul(float4(hit.xy + displacement, hit.z, 1.0), g_grid_frame.m_view_projection);
        if (abs(start.w) > 1.0e-6 && abs(shifted.w) > 1.0e-6) {
            float2 delta_ndc = shifted.xy / shifted.w - start.xy / start.w;
            offset_pixels = delta_ndc * float2(0.5, -0.5) * g_grid_frame.m_viewport.zw;
            offset_pixels = limitArtworkRefraction(offset_pixels);
        }
    }

    // The refracted backdrop comes from the background copy (never the scene).
    // Beer-Lambert absorption tints the transmitted light over the fixed optical
    // thickness. This runs unconditionally, including the zero-offset and
    // premultiplied paths, so a flat/IOR<=1 absorbing cell still tints.
    float3 background = backdropColor(screen + offset_pixels, sampler);
    float3 sigma = float3(visual.m_sigma_r_per_m, visual.m_sigma_g_per_m, visual.m_sigma_b_per_m);
    if (any(sigma > 0.0)) {
        background *= exp(-sigma * visual.m_refraction_depth_m);
    }

    // Blend over the destination (particles already drawn) with the material
    // opacity, never a full replace: the refracted backdrop folds into the
    // transmitted (1-opacity) term while the destination keeps its particles.
    float4 surface = float4(lerp(background, color, opacity), opacity);
    if (premultiplied)
        surface.rgb *= surface.a;
    return surface;
}

VisibleSurfaceSample liquidSurfaceSample(
    uint material, float2 fine_position, float2 gradient_x, float2 gradient_y,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures, SamplerState.Handle sampler) {
    GridVisual visual = g_terrain_visuals[min(material, 65535u)];
    VisibleUvContext context = worldUvContext(
        fine_position * g_grid_frame.m_cell_size_m, gradient_x, gradient_y, visual.m_texture_period_m);
    return liquidSurfaceSampleAt(visual, context, textures, sampler);
}

float4 materialSurface(
    uint material, float2 fine_position, float2 gradient_x, float2 gradient_y, float2 screen,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures, SamplerState.Handle sampler, bool premultiplied) {
    VisibleSurfaceSample sample = liquidSurfaceSample(
        material, fine_position, gradient_x, gradient_y, textures, sampler);

    return liquidSurfaceResponse(
        g_terrain_visuals[min(material, 65535u)], float3(fine_position * g_grid_frame.m_cell_size_m, 0.0), sample,
        screen, sampler, premultiplied);
}

float4 shadeGridReactive(
    GridVertexOutput input, StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    SamplerState.Handle g_sampler, bool point_sample, uint raster_sample, out float reactive_coverage) {
    reactive_coverage = 0;
    float2 world_pixel_x = ddx(input.fine_position);
    float2 world_pixel_y = ddy(input.fine_position);
    uint diagnostic_mode = g_grid_frame.m_surface_mode >> 2u;
    // particle_coverage is a measurement view over the particle field, not a
    // terrain preview: forcing terrain reactive would change the background
    // the record is read against, so mode 5 is excluded here.
    if (diagnostic_mode != 0u && diagnostic_mode != kParticleCoverageDebugMode)
        reactive_coverage = 1;

    // ------------------------------------------------------------------
    // generic square-cell data previews
    // ------------------------------------------------------------------
    // Production beauty terrain is submitted as a slab, never as this generic
    // tile entry. Each data sample belongs to its own native square cell.
    float2 gradient_x = clamp(world_pixel_x * g_grid_frame.m_cell_size_m, -2048.0, 2048.0);
    float2 gradient_y = clamp(world_pixel_y * g_grid_frame.m_cell_size_m, -2048.0, 2048.0);

    // The fill-height ramp is data, not terrain geometry. Capture its width
    // before any per-cell rejection; square terrain coverage is binary.
    float width = clamp(length(fwidth(input.fine_position)), 1.0e-6, 1.0);
    uint material = input.material;
    int2 sample = int2(floor(input.fine_position));
    // Generic material qualification can explicitly publish resolved words.
    // Its data source then supersedes the static ID-only atlas, but diagnostic
    // material/biome/temperature/initial-matter views keep their own inputs.
    const bool resolved_preview = diagnostic_mode == 0u &&
                                  (g_grid_frame.m_has_resolved_cells & kGridFrameHasResolvedCells) != 0u;
    uint resolved = 0u;

    if (diagnostic_mode == 2u) {
        uint index = diagnosticIndex(sample);
        if (index == 0u) {
            discard;
        }
        return diagnosticTint(g_diagnostic_colors[index].m_color_rgba, 1.0);
    }

    if (resolved_preview) {
        const uint index = resolvedCellIndex(input.fine_position);
        resolved = index == 0xffffffffu ? 0u : g_resolved_cells[index];
        material = unpackCellMaterial(resolved);
    } else if ((input.flags & 1u) != 0u) {
        // Rasterized quad edges may land exactly at 128 after interpolation;
        // clamp them into the final cell rather than reading the next chunk.
        uint2 cell = uint2(clamp(input.local_cell, float2(0.0), float2(127.999)));
        uint index = cell.y * 128u + cell.x;
        uint packed = g_cell_materials[input.cell_word_base + index / 2u];
        material = ((index & 1u) != 0u) ? (packed >> 16u) : (packed & 0xffffu);
    }

    float coverage = material != 0u && material < 0xffffu ? 1.0 : 0.0;
    float4 matter = float4(0.0);
    if (diagnostic_mode == 4u) {
        uint index = diagnosticIndex(int2(floor(input.fine_position)));
        if (index != 0u) {
            DiagnosticColor entry = g_diagnostic_colors[index];
            float fill = saturate(0.5 + (entry.m_fill_height_fine - input.fine_position.y) / width);
            if (fill > 0.0 && coverage < 1.0) {
                matter = diagnosticTint(entry.m_color_rgba, fill * (1.0 - coverage));
            }
        }
    }

    if (diagnostic_mode == 1u || diagnostic_mode == 3u) {
        if (coverage == 0.0 || material == 0u || material >= 0xffffu) {
            discard;
        }
        uint index = diagnostic_mode == 1u ? material : diagnosticIndex(sample);
        float4 diagnostic = diagnosticTint(g_diagnostic_colors[index].m_color_rgba, coverage);
        if (point_sample)
            diagnostic.rgb *= diagnostic.a;
        return diagnostic;
    }

    bool reactive_matter = matter.a > 0.0;
    if (coverage == 0.0 || material == 0u || material >= 0xffffu) {
        if (matter.a > 0.0) {
            if (reactive_matter)
                reactive_coverage = 1;
            if (point_sample)
                matter.rgb *= matter.a;
            return matter;
        }
        discard;
    }

    if ((g_grid_frame.m_surface_mode & 2u) == 0u) {
        float4 flat = compositeMatter(float4(gridTint(material), coverage), matter);
        if (point_sample)
            flat.rgb *= flat.a;
        return flat;
    }

    GridVisual visual = g_terrain_visuals[min(material, 65535u)];
    if (visual.m_material_id != material) {
        discard;
    }

    // Terrain pass selection: the opaque pass skips optical-blend (translucent)
    // cells and the translucent pass skips opaque cells. Both draw the same
    // chunk quad; the pipeline depth states separate their ordering.
    const bool optical = (visual.m_surface_flags & kSurfaceOpticalBlend) != 0u;
    if ((g_grid_pass.pass == 1u && optical) || (g_grid_pass.pass == 2u && !optical)) {
        discard;
    }

    if ((visual.m_surface_flags & kSurfaceOpticalBlend) != 0u || coverage != 1.0 || reactive_matter)
        reactive_coverage = 1;

    // This is the explicitly submitted generic material preview, not a colony
    // beauty fallback: slab production never enters the tile program.
    if (resolved_preview) {
        const float h = g_grid_frame.m_cell_size_m;
        const bool orthographic = g_grid_frame.m_camera_ortho != 0u;
        const float3 eye = float3(
            g_grid_frame.m_camera_world_x, g_grid_frame.m_camera_world_y, g_grid_frame.m_camera_world_z);
        const float3 forward = float3(
            g_grid_frame.m_camera_forward_x, g_grid_frame.m_camera_forward_y, g_grid_frame.m_camera_forward_z);
        const float3 view = surfaceToCamera(float3(input.fine_position * h, 0.0), eye, forward, orthographic);
        const VisibleUvContext context = worldUvContext(
            input.fine_position * h, terrainWorldGradient(world_pixel_x, h, g_grid_frame.m_material_gradient_scale_x),
            terrainWorldGradient(world_pixel_y, h, g_grid_frame.m_material_gradient_scale_y),
            visual.m_texture_period_m);
        const CH coefficients = sampleFineCH(
            input.fine_position, g_grid_frame.m_reserved_sampling0, int2(floor(input.position.xy)), raster_sample);
        return categoricalMaterialSurface(
            visual, material, resolved, context, view, h, orthographic, g_grid_frame.m_tuning.m_relief_depth,
            g_grid_frame.m_ambient_irradiance.rgb, coefficients, g_textures, g_sampler, point_sample);
    }

    float4 surface = materialSurface(
        material, input.fine_position, gradient_x, gradient_y, input.position.xy, g_textures, g_sampler, point_sample);
    if (point_sample) {
        float alpha = surface.a * coverage;
        return float4(surface.rgb * coverage + matter.rgb * matter.a * (1 - alpha), alpha + matter.a * (1 - alpha));
    }

    return compositeMatter(float4(surface.rgb, surface.a * coverage), matter);
}

float4 shadeGrid(
    GridVertexOutput input, StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    SamplerState.Handle g_sampler, bool point_sample, uint raster_sample) {
    float unused_reactive;
    return shadeGridReactive(input, g_textures, g_sampler, point_sample, raster_sample, unused_reactive);
}

struct GridReactiveOutput {
    float4 color: SV_Target0;
    float reactive: SV_Target1;
};

struct GridMotionOutput {
    float4 color : SV_Target0;
    float4 motion : SV_Target1;
};

static const float2 kSceneMotionSamplePositions[4] = {
    float2(0.375, 0.125), float2(0.875, 0.375), float2(0.125, 0.625), float2(0.625, 0.875)};

[shader("fragment")] float4 fragmentGridMain(
    GridVertexOutput input, uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    uniform SamplerState.Handle g_sampler)
    : SV_Target {
    return shadeGrid(input, g_textures, g_sampler, false, 0u);
}

// This separate entry is selected by owned spatial policy, never sample count
// alone (legacy temporal also renders 4x). SampleId forces per-sample invocation;
// explicit interpolation evaluates the actual plane, including perspective.
[shader("fragment")] float4 fragmentGridSpatial(
    GridVertexOutput input, uint sample_index : SV_SampleIndex,
    uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures, uniform SamplerState.Handle g_sampler)
    : SV_Target {
    float2 fine = EvaluateAttributeAtSample(input.fine_position, sample_index);
    float2 local = EvaluateAttributeAtSample(input.local_cell, sample_index);
    static const float2 positions[4] = {
        float2(0.375, 0.125), float2(0.875, 0.375), float2(0.125, 0.625), float2(0.625, 0.875)};

    input.fine_position = fine;
    input.local_cell = local;
    input.position.xy = floor(input.position.xy) + positions[sample_index];
    return shadeGrid(input, g_textures, g_sampler, true, sample_index);
}

[shader("fragment")] GridMotionOutput fragmentGridTranslucentMotion(
    GridVertexOutput input, uint sample_index : SV_SampleIndex,
    uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures, uniform SamplerState.Handle g_sampler) {
    const float2 fine = EvaluateAttributeAtSample(input.fine_position, sample_index);
    const float2 local = EvaluateAttributeAtSample(input.local_cell, sample_index);
    input.fine_position = fine;
    input.local_cell = local;
    input.position.xy = floor(input.position.xy) + kSceneMotionSamplePositions[sample_index];
    const float4 color = shadeGrid(input, g_textures, g_sampler, true, sample_index);
    if (!(color.a > 0.0)) { discard; }

    return {color, float4(0.0, 0.0, 0.0, packSceneMotionOverlay(-g_grid_frame.m_camera_world_z, color.a))};
}

[shader("fragment")] GridReactiveOutput fragmentGridReactive(
    GridVertexOutput input, uint sample_index : SV_SampleIndex,
    uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures, uniform SamplerState.Handle g_sampler) {
    float2 fine = EvaluateAttributeAtSample(input.fine_position, sample_index);
    float2 local = EvaluateAttributeAtSample(input.local_cell, sample_index);
    static const float2 positions[4] = {
        float2(0.375, 0.125), float2(0.875, 0.375), float2(0.125, 0.625), float2(0.625, 0.875)};

    input.fine_position = fine;
    input.local_cell = local;
    input.position.xy = floor(input.position.xy) + positions[sample_index];
    GridReactiveOutput output;
    output.color = shadeGridReactive(input, g_textures, g_sampler, true, sample_index, output.reactive);
    return output;
}

// ------------------------------------------------------------------
// particle quad expansion
// ------------------------------------------------------------------

// One decoded conic record. Two aligned uint loads cover the six logical bytes:
// even row 2j starts at word 3j (a = low, b = high) and spans word 3j+1 for c;
// odd row 2j+1 starts at word 3j+1 (a = high) and spans word 3j+2 for b and c.
// The two loads always lie inside the 12*ceil(capacity/2)-byte allocation.
ParticleConicMetric particleConic(uint row) {
    uint base = 3u * (row >> 1u) + (row & 1u);
    uint2 words = uint2(g_particle_conic[base], g_particle_conic[base + 1u]);
    if ((row & 1u) == 0u)
        return particleConicMetric(words.x & 0xffffu, words.x >> 16u, words.y & 0xffffu);
    return particleConicMetric(words.x >> 16u, words.y & 0xffffu, words.y >> 16u);
}

struct ParticleVertexOutput {
    float4 position: SV_Position;
    float2 fine_position: TEXCOORD0;
    float2 uv: TEXCOORD1;
    nointerpolation uint material: TEXCOORD2;
    // Stable-identity material-UV seed from the row and the particle-centred world
    // offset of this vertex. They carry the seeded sampling context of the
    // particle's own texture patch; the frame is translated with the particle,
    // not rotated or stretched by the conic, so neither follows the draw class.
    // A sample-rate entry must evaluate local_m at the sample exactly as it does
    // fine_position and uv, never reuse the pixel-centre value.
    nointerpolation uint uv_seed: TEXCOORD9;
    float2 local_m: TEXCOORD10;
    // Canonical packCell word rebuilt from the row: material | temperature << 16.
    nointerpolation uint canonical: TEXCOORD4;

    // World-plane conic scaled by 1/R², with the unscaled determinant root
    // in w for weight normalization. The solid SDF uses its square root.
    nointerpolation float4 conic: TEXCOORD11;
    nointerpolation float3 shape: TEXCOORD12;
    nointerpolation uint solid: TEXCOORD13;
    nointerpolation float4 sphere: TEXCOORD15;
    float world_z;
};

// Surface entries share one padded conic quad. The marker can widen it at far
// zoom, while the direct gas entry always uses its original mask quad.
ParticleVertexOutput particleVertexCommon(
    uint vertex, uint instance, bool surface, float pad, float minimum_extent, bool volume_bounds = false) {
    static const float2 corners[6] = {
        float2(-1, -1), float2(1, -1), float2(1, 1), float2(-1, -1), float2(1, 1), float2(-1, 1)};
    ParticleGpu particle = g_particles[instance];
    ParticleVertexOutput output = (ParticleVertexOutput) 0;
    // The row does not keep the canonical packCell word: material (12 bits),
    // class flags (4 bits) and the binary16 temperature share one word, so
    // shading reconstructs canonical = material | (temperature << 16). Alpha is
    // not stored either; the material's own alpha supplies opacity.
    uint material = particle.m_material_flags_temperature & kParticleMaterialMask;
    uint class_bits = (particle.m_material_flags_temperature >> 12u) & 0xfu;
    bool is_gas = (class_bits & kParticleClassGas) != 0u;

    if (is_gas == surface || (!surface && g_grid_pass.particle_class != kParticleDrawGas)) {
        output.position = float4(2.0, 2.0, 2.0, 1.0);
        return output;
    }

    // The quad follows the camera axes; its conic remains world-locked.
    float3 right = normalize(mul(float4(1, 0, 0, 0), g_grid_frame.m_inverse_view_projection).xyz);
    float3 up = normalize(mul(float4(0, 1, 0, 0), g_grid_frame.m_inverse_view_projection).xyz);

    float4 conic = float4(1.0, 0.0, 1.0, 1.0);
    float conic_support = 1.0;
    float draw_radius = particle.m_radius_m * g_grid_frame.m_tuning.m_particle_radius;
    if (surface) {
        GridVisual visual = particleRoleVisual(g_terrain_visuals[min(material, 65535u)]);
        bool invisible = (visual.m_surface_flags & kSurfaceOpticalBlend) != 0u &&
                         (visual.m_opacity == 0.0 || (visual.m_color_rgba & 255u) == 0u);
        if (visual.m_material_id != material || invisible) {
            output.position = float4(2.0, 2.0, 2.0, 1.0);
            return output;
        }

        ParticleConicMetric metric = particleConic(instance);
        float support_radius = draw_radius * kParticleSurfaceRadiusScale;
        float inverse_area = 1.0 / (support_radius * support_radius);
        conic = float4(
            metric.m_a * inverse_area, metric.m_b * inverse_area, metric.m_c * inverse_area, metric.m_sqrt_determinant);
        conic_support = metric.m_support;
        output.solid = particleMaterialLiquid(visual) ? 0u : 1u;
        if (output.solid != 0u)
            output.shape = particleConicShape(conic.xyz);
    }

    // Pad the field for quadrature intersections, and the gas quad for the mask
    // texture's transparent border. A solid's rounded-square diagonal reaches
    // kParticleRoundedSquareSupport * R, so its quad needs that much more room
    // than the liquid disk; otherwise the square's corners clip at the quad edge.
    float support_extent = draw_radius * (kParticleSurfaceRadiusScale * conic_support);
    if (surface && output.solid != 0u)
        support_extent *= kParticleRoundedSquareSupport;
    float extent = surface ? support_extent + pad : particle.m_radius_m * (64.0 / 62.0);
    extent = max(extent, minimum_extent);
    float layer = surface ? 0.5 * g_particle_surface.m_slab_thickness : 0.0;
    float3 centre = float3(particle.m_position, layer);
    float sphere_radius = min(draw_radius, layer);
    if (volume_bounds) {
        float bound = output.solid != 0u ? length(float2(support_extent, sphere_radius)) : sphere_radius;
        if (g_grid_frame.m_camera_ortho == 0u) {
            // Project the volume's camera-space AABB onto the centre billboard.
            // The near face supplies the smallest denominator for either side.
            float3 relative = centre - float3(
                                           g_grid_frame.m_camera_world_x, g_grid_frame.m_camera_world_y,
                                           g_grid_frame.m_camera_world_z);
            float view_z = mul(float4(centre, 1.0), g_grid_frame.m_view_projection).w;
            if (view_z > bound) {
                float side = max(abs(dot(relative, right)), abs(dot(relative, up)));
                bound *= (view_z + side) / (view_z - bound);
            }
        }

        extent = max(extent, bound + pad);
    }

    float3 offset = (right * corners[vertex].x + up * corners[vertex].y) * extent;
    float3 world = centre + offset;
    output.position = mul(float4(world, 1), g_grid_frame.m_view_projection);
    if (volume_bounds && output.position.w > 0.0 && output.position.z > output.position.w) {
        // Selection writes the physical hit depth. Let a volume that crosses
        // the far plane reach that test without extending wholly clipped rows.
        float4x4 projection = g_grid_frame.m_view_projection;
        float3 far_normal = float3(
            projection[0].w - projection[0].z, projection[1].w - projection[1].z,
            projection[2].w - projection[2].z);
        float4 centre_clip = mul(float4(centre, 1.0), projection);
        float radius = output.solid != 0u ? length(float2(support_extent, sphere_radius)) : sphere_radius;
        if (centre_clip.z - centre_clip.w <= radius * length(far_normal))
            output.position.z = output.position.w;
    }

    output.fine_position = world.xy / g_grid_frame.m_cell_size_m;
    output.uv = corners[vertex] * 0.5 + 0.5;
    output.material = material;
    output.uv_seed = particle.m_uv_seed;
    output.local_m = surface ? offset.xy : world.xy - particle.m_position;
    output.canonical = material | (particle.m_material_flags_temperature & 0xffff0000u);
    output.conic = conic;
    output.sphere = float4(centre, sphere_radius);
    output.world_z = world.z;
    return output;
}

StructuredBuffer<uint> g_particle_ids;

struct ParticleMotionDelta {
    float m_x;
    float m_y;
    uint m_matched;
};

struct SceneMotionProjection {
    float4x4 m_previous_view_projection;
    float2 m_current_jitter;
    float2 m_previous_jitter;
    float2 m_raster_extent;
    float m_previous_eye_z;
    uint m_stationary_view;
};

ConstantBuffer<SceneMotionProjection> g_scene_motion_projection;
StructuredBuffer<ParticleMotionDelta> g_particle_motion;

float4 particleMotionRecord(
    uint key, float3 hit, float2 raster, float2 displacement, bool matched, float coverage, float confidence = 1.0) {
    SceneMotionRecord record = (SceneMotionRecord) 0;
    record.m_key = key;
    record.m_state = kMotionUnmatched;
    record.m_view_z = hit.z - g_grid_frame.m_camera_world_z;
    record.m_coverage = coverage;
    record.m_confidence = confidence;
    if (matched) {
        const float3 previous = hit + float3(displacement, 0.0);
        const float4 clip = mul(float4(previous, 1.0), g_scene_motion_projection.m_previous_view_projection);
        if (all(isfinite(clip)) && clip.w > 0.0 && clip.z >= 0.0 && clip.z <= clip.w) {
            const float2 ndc = clip.xy / clip.w;
            const float2 previous_raster = (ndc * float2(0.5, -0.5) + 0.5) * g_scene_motion_projection.m_raster_extent;
            // Both coordinates have the same guarded origin. Remove each
            // raster's jitter before converting to resolved pixel units.
            record.m_delta = g_scene_motion_projection.m_stationary_view != 0u && all(displacement == 0.0)
                ? float2(0.0)
                : 2.0 * ((previous_raster - g_scene_motion_projection.m_previous_jitter) -
                         (raster - g_scene_motion_projection.m_current_jitter));
            record.m_previous_view_z = previous.z - g_scene_motion_projection.m_previous_eye_z;
            record.m_state = kMotionExplicit;
        }
    }

    return packSceneMotion(record);
}

// The gas entries (standard, reactive and spatial) all read the
// clip position, the native-cell offset, the material word, the seeded texture
// context and the quad-local offset, and nothing else. Their shared vertex entry
// therefore declares only those: every output of the stage interface is consumed
// by the fragment, so no write is discarded and the unwritten fields cost no
// interpolation. The quad itself is still the one shared expansion.
struct ParticleDirectVertexOutput {
    float4 position: SV_Position;
    float2 fine_position: TEXCOORD0;
    float2 uv: TEXCOORD1;
    nointerpolation uint material: TEXCOORD2;
    nointerpolation uint uv_seed: TEXCOORD3;
    float2 local_m: TEXCOORD4;
};

ParticleDirectVertexOutput particleVertex(uint vertex, uint instance) {
    ParticleVertexOutput expanded = particleVertexCommon(vertex, instance, false, 0.0, 0.0);
    ParticleDirectVertexOutput output;
    output.position = expanded.position;
    output.fine_position = expanded.fine_position;
    output.uv = expanded.uv;
    output.material = expanded.material;
    output.uv_seed = expanded.uv_seed;
    output.local_m = expanded.local_m;
    return output;
}

struct ParticleMotionVertexOutput {
    ParticleDirectVertexOutput m_particle;
    float m_world_z : TEXCOORD5;
    nointerpolation uint m_row : TEXCOORD6;
};

[shader("vertex")] ParticleMotionVertexOutput vertexParticleMotion(
    uint vertex : SV_VertexID, uint instance : SV_InstanceID) {
    const uint row = g_particle_ids[instance];
    const ParticleVertexOutput expanded = particleVertexCommon(vertex, row, false, 0.0, 0.0);
    ParticleMotionVertexOutput output;
    output.m_particle.position = expanded.position;
    output.m_particle.fine_position = expanded.fine_position;
    output.m_particle.uv = expanded.uv;
    output.m_particle.material = expanded.material;
    output.m_particle.uv_seed = expanded.uv_seed;
    output.m_particle.local_m = expanded.local_m;
    output.m_world_z = expanded.world_z;
    output.m_row = row;
    return output;
}

[shader("vertex")] ParticleDirectVertexOutput vertexParticleIndirectMain(
    uint vertex : SV_VertexID, uint instance : SV_InstanceID) {
    return particleVertex(vertex, g_particle_ids[instance]);
}

// ------------------------------------------------------------------
// direct gas element shading
// ------------------------------------------------------------------

float4 shadeParticleReactive(
    ParticleDirectVertexOutput input, StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    SamplerState.Handle g_sampler, bool point_sample, out float geometric_support) {
    geometric_support = 0;
    // Coherent derivatives first (design §4.2): the element albedo/gradients below
    // are evaluated before the mask/terrain discards that follow.
    float2 local_gradient_x = ddx(input.local_m), local_gradient_y = ddy(input.local_m);

    // D9: the material id is the shading key and is never substituted. A row
    // whose id the palette does not carry discards here instead of reading the
    // empty entry 0; the host counts rejected materials once per publication.
    GridVisual visual = g_terrain_visuals[input.material];
    if (visual.m_material_id != input.material)
        discard;

    // Actual alpha texture, with filtered mip levels. No analytic circle mask.
    float alpha = g_particle_mask.Sample(g_particle_mask_sampler, input.uv).a;
    if (alpha == 0)
        discard;

    float materialAlpha = float(visual.m_color_rgba & 255u) / 255.0;
    // The tint is the row's own palette element, the same authored RGBA8 word the
    // packer derived its tint from: the row's fourth word now carries the UV seed,
    // so this decodes the palette bytes directly. Alpha is not part of it; the
    // palette alpha above is the separate opacity factor.
    float3 tint = particleTint(visual.m_color_rgba);
    // The element's own albedo and alpha, sampled in the particle-attached seeded
    // frame (design §2.7). Gas keeps its mask UV above and gains no normal, no
    // emission and no density field; the palette tint still multiplies it, so an
    // untextured element's neutral albedo reproduces the previous tint-only color
    // up to the seeded patch.
    float period = visual.m_texture_period_m;
    float4 element = float4(1.0);
    if (period > 0.0 && isfinite(period)) {
        element = visibleElementAlbedo(
            visual, particleUvContext(input.uv_seed, input.local_m, local_gradient_x, local_gradient_y, period),
            g_textures, g_sampler);
    }

    float opacity = alpha * materialAlpha * element.a * visual.m_opacity;
    if (!(opacity > kParticleCoverageFloor))
        discard;

    // The scene D32 tests the gas quad at the slab-front plane. A surviving gas
    // sample only blends its own albedo lit by the committed angular mean.
    geometric_support = 1;
    float3 lighting = float3(0.0);
    if ((g_grid_frame.m_has_resolved_cells & kGridFrameHasParticleSurfaceFineCH) != 0u) {
        lighting = angularMean(g_fine_ch_dc, input.fine_position);
    }

    if (g_grid_frame.m_ambient_irradiance.w > 0.0) {
        const float4 viewport = g_grid_frame.m_viewport;
        const float2 center = viewport.xy + g_grid_frame.m_camera_spot_center;
        const float2 offset = (input.position.xy - center) * g_grid_frame.m_ambient_irradiance.w;
        lighting += kCameraSpotHalo * cameraSpotBeam(offset, g_grid_frame.m_tuning);
    }

    float3 color = tint * element.rgb * lighting;
    return float4(point_sample ? color * opacity : color, opacity);
}

float4 shadeParticle(
    ParticleDirectVertexOutput input, StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    SamplerState.Handle g_sampler, bool point_sample) {
    float unused_reactive;
    return shadeParticleReactive(input, g_textures, g_sampler, point_sample, unused_reactive);
}

[shader("fragment")] float4 fragmentParticleMain(
    ParticleDirectVertexOutput input, uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    uniform SamplerState.Handle g_sampler)
    : SV_Target {
    return shadeParticle(input, g_textures, g_sampler, false);
}

[shader("fragment")] float4 fragmentParticleSpatial(
    ParticleDirectVertexOutput input, uint index : SV_SampleIndex,
    uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures, uniform SamplerState.Handle g_sampler)
    : SV_Target {
    // Evaluate the entry's actual varyings before mutating either member.
    float2 fine = EvaluateAttributeAtSample(input.fine_position, index);
    float2 uv = EvaluateAttributeAtSample(input.uv, index);
    static const float2 positions[4] = {
        float2(0.375, 0.125), float2(0.875, 0.375), float2(0.125, 0.625), float2(0.625, 0.875)};

    input.fine_position = fine;
    input.uv = uv;
    input.position.xy = floor(input.position.xy) + positions[index];
    return shadeParticle(input, g_textures, g_sampler, true);
}

[shader("fragment")] GridMotionOutput fragmentParticleMotion(
    ParticleMotionVertexOutput input, uint index : SV_SampleIndex,
    uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures, uniform SamplerState.Handle g_sampler) {
    ParticleDirectVertexOutput particle = input.m_particle;
    particle.fine_position = EvaluateAttributeAtSample(input.m_particle.fine_position, index);
    particle.uv = EvaluateAttributeAtSample(input.m_particle.uv, index);
    particle.position.xy = floor(particle.position.xy) + kSceneMotionSamplePositions[index];
    const float world_z = EvaluateAttributeAtSample(input.m_world_z, index);
    const float4 color = shadeParticle(particle, g_textures, g_sampler, true);
    const float3 hit = float3(particle.fine_position * g_grid_frame.m_cell_size_m, world_z);
    const ParticleMotionDelta movement = g_particle_motion[input.m_row];
    const float4 motion = particleMotionRecord(
        (3u << 12u) | particle.material, hit, particle.position.xy, float2(movement.m_x, movement.m_y),
        movement.m_matched != 0u, color.a);
    return {color, motion};
}

[shader("fragment")] GridReactiveOutput fragmentParticleReactive(
    ParticleDirectVertexOutput input, uint index : SV_SampleIndex,
    uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures, uniform SamplerState.Handle g_sampler) {
    // Evaluate the entry's actual varyings before mutating either member.
    float2 fine = EvaluateAttributeAtSample(input.fine_position, index);
    float2 uv = EvaluateAttributeAtSample(input.uv, index);
    static const float2 positions[4] = {
        float2(0.375, 0.125), float2(0.875, 0.375), float2(0.125, 0.625), float2(0.625, 0.875)};

    input.fine_position = fine;
    input.uv = uv;
    input.position.xy = floor(input.position.xy) + positions[index];
    GridReactiveOutput output;
    output.color = shadeParticleReactive(input, g_textures, g_sampler, true, output.reactive);
    return output;
}

// ------------------------------------------------------------------
// particle surface terrain exclusion
// ------------------------------------------------------------------
// Pure full-cell occlusion decision. A particle is hidden by its destination
// native cell only when the cell is owned by opaque terrain: it carries a
// material, the committed projection recorded no particle winner for it, the
// resolved material matches the palette record (identity guard), and the
// material is not optical-blend. Ownership is the committed winner grid, not the
// material id, so terrain sharing a dug particle's material still occludes;
// optical terrain keeps the existing blend-under behaviour. Shared with the
// nonvisual material probe so the asserted decision is this one.
bool terrainOccludesParticle(uint resolved_material, uint terrain_material_id, bool terrain_optical, uint best_row) {
    return resolved_material != 0u &&
           best_row == 0xffffffffu &&
           terrain_material_id == resolved_material &&
           !terrain_optical;
}

// ------------------------------------------------------------------
// screen-space particle surface: marker, label selection, attributes, composite
// ------------------------------------------------------------------
// One reconstruction method for the admitted phases (rev. 4 section 9, rev. 5
// radius, rev. 7 world-space smoothing, rev. 8 presence marker). Per rendered
// frame and phase bundle:
//
//   1. marker            Four R32Uint row winners, one per sample footprint.
//                        Rank energy-weighted coverage with strict Less, using
//                        a candidate quad of 1.7071 raster samples per row.
//   2. label selection   L = R32Uint material, R32Float linear front world Z,
//                        D32Float = nearest projected volume.
//   3. accumulation      Q = (sum w*base.rgb, sum w) and
//                        G = (sum w*unit normal.xyz, sum w*alpha) for solids;
//                        G = (sum chord/slab_thickness, sum w*unit normal.xy, sum w*alpha) for liquids.
//                        T.rgb stores weighted thermal for solids or weighted AO, roughness and emission mask for liquids.
//                        One/One/Add on every channel, no depth attachment,
//                        attributes mask foreign labels; total density does not.
//   4. smoothing         two separable tiled label-masked Gaussian passes,
//                        sigma = 0.15 world cell, +/-3 sigma, horizontal into
//                        scratch and vertical back into the original field.
//   5. composite         clip the reconstructed D > theta contour against each
//                        sample footprint. Read categorical attributes from
//                        contributing taps and integrate the energy-weighted
//                        marker on the rest of the footprint.
//
// The kernel, quadrature and contour mathematics live in
// grid_particle_density.slang. There is no temporal history, no blur of lit
// colour and no hardware resolve before the reconstruction; D is a linear HDR
// scalar and the attributes are linear reflectance/normal sums throughout.

// One texel per guarded raster pixel, with a separate categorical label and depth.
Texture2D<uint> g_particle_label;

uint particleFieldMaterial(uint record) { return record & kParticleMaterialMask; }
uint particleFieldRow(uint record) { return record >> 12u; }
Texture2D<float> g_particle_front_depth;
Texture2D<float4> g_particle_base;
Texture2D<float4> g_particle_normal;
Texture2D<float4> g_particle_thermal;
// Source row plus one for each of the four sample footprints. Zero is empty.
Texture2DArray<uint> g_particle_marker;

// ------------------------------------------------------------------
// minimum-presence marker selection
// ------------------------------------------------------------------

// One candidate quad of kParticleMarkerQuadRadius (1.7071) raster samples per
// admitted liquid row, over the same prepared instances and indirect arguments the
// splat passes use. The geometry is the shared splat quad with the marker's own
// screen-space floor, because the reconstruction support is narrower than a pixel
// as soon as the field can no longer resolve the row: a candidate must exist even
// where no density texel does.

bool projectParticleMarker(ParticleGpu row, out float2 centre, out float energy) {
    centre = 0.0;
    energy = 0.0;
    float4 clip = mul(float4(row.m_position, 0.5 * g_particle_surface.m_slab_thickness, 1.0),
        g_grid_frame.m_view_projection);
    if (!all(isfinite(clip)) || !(clip.w > 0.0))
        return false;

    float2 ndc = clip.xy / clip.w;
    float2 scale = float2(0.5, -0.5) * g_grid_frame.m_viewport.zw;
    centre = g_grid_frame.m_viewport.xy + 0.5 * g_grid_frame.m_viewport.zw + ndc * scale;
    float4 x = mul(float4(1, 0, 0, 0), g_grid_frame.m_view_projection);
    float4 y = mul(float4(0, 1, 0, 0), g_grid_frame.m_view_projection);
    float2 dx = (x.xy - ndc * x.w) * (scale / clip.w);
    float2 dy = (y.xy - ndc * y.w) * (scale / clip.w);
    float projected_area_scale = abs(dx.x * dy.y - dx.y * dy.x);
    if (!(projected_area_scale > 0.0) || !isfinite(projected_area_scale))
        return false;
    float draw_radius = row.m_radius_m * g_grid_frame.m_tuning.m_particle_radius;
    energy = particleMarkerEnergy(particleMarkerReferenceAreaContentPx2(draw_radius, rcp(projected_area_scale)));
    return all(isfinite(centre)) && energy > 0.0;
}

float2 particleFootprintQuadrant(uint sample) {
    return float2(sample & 1u, sample >> 1u);
}

struct ParticleSurfaceMarkerVertexOutput {
    float4 position: SV_Position;
    nointerpolation uint row: TEXCOORD0;
    nointerpolation float2 centre: TEXCOORD1;
    nointerpolation float energy: TEXCOORD2;
};

[shader("vertex")] ParticleSurfaceMarkerVertexOutput vertexParticleSurfaceMarker(
    uint vertex : SV_VertexID, uint instance : SV_InstanceID) {
    uint row = g_particle_ids[instance];
    ParticleVertexOutput expanded = particleVertexCommon(
        vertex, row, true, g_particle_surface.m_pixel_world,
        kParticleMarkerQuadRadius * g_particle_surface.m_pixel_world);
    ParticleSurfaceMarkerVertexOutput output;
    output.position = expanded.position;
    output.row = row + 1u;
    if (!projectParticleMarker(g_particles[row], output.centre, output.energy))
        output.position = float4(2.0, 2.0, 2.0, 1.0);
    return output;
}

struct ParticleSurfaceMarkerOutput {
    uint m_row: SV_Target0;
    float m_depth: SV_Depth;
};

// One 1x raster pass per MSAA footprint reuses the same selection depth.
// Strict Less keeps the greatest integrated contribution and the first row
// in stable draw order at ties.
[shader("fragment")] ParticleSurfaceMarkerOutput fragmentParticleSurfaceMarker(
    ParticleSurfaceMarkerVertexOutput input) {
    float2 pixel = floor(input.position.xy);
    float2 centre = input.centre - pixel;
    float2 lower = 0.5 * particleFootprintQuadrant(g_particle_surface.m_sample_count);
    float2 upper = lower + 0.5;
    float2 separation = clamp(centre, lower, upper) - centre;
    if (dot(separation, separation) >= kParticleMarkerRadius * kParticleMarkerRadius)
        discard;

    float score = particleContourFootprint(0.0, lower, upper, centre, input.energy).y;
    if (!(score > 0.0))
        discard;

    ParticleSurfaceMarkerOutput output;
    output.m_row = input.row;
    // Reverse the positive FP32 encoding to preserve the ranking of even
    // tiny contributions. Start at the smallest normal depth so the greatest
    // contributions never recruit subnormal depth writes.
    uint depth_code = asuint(1.0) + 0x00800000u - asuint(saturate(score));
    output.m_depth = min(asfloat(depth_code), kParticleDensityDepthCeiling);
    return output;
}

// ------------------------------------------------------------------
// physical label selection
// ------------------------------------------------------------------

// Unproject the sample, independently of proxy vertex snapping. The origin and
// direction are eye-relative so the sphere solve never squares world positions.
bool particleSurfaceRay(float2 uv, float3 eye, out float3 origin, out float3 direction) {
    origin = 0.0;
    direction = 0.0;
    float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    float4 near_h = mul(float4(ndc, 0.0, 1.0), g_grid_frame.m_inverse_view_projection);
    if (!all(isfinite(near_h)) || !(near_h.w > 0.0))
        return false;

    float3 near_relative = (near_h.xyz - eye * near_h.w) / near_h.w;
    if (g_grid_frame.m_camera_ortho != 0u) {
        origin = near_relative;
        direction = float3(
            g_grid_frame.m_camera_forward_x, g_grid_frame.m_camera_forward_y, g_grid_frame.m_camera_forward_z);
    } else {
        direction = near_relative;
    }

    return all(isfinite(near_relative)) && all(isfinite(direction)) && direction.z > 0.0;
}

bool particleSurfaceRasterRay(float2 raster, float3 centre, out float3 direction, out float3 relative) {
    float2 uv = (raster - g_grid_frame.m_viewport.xy) / g_grid_frame.m_viewport.zw;
    float3 eye = float3(g_grid_frame.m_camera_world_x, g_grid_frame.m_camera_world_y, g_grid_frame.m_camera_world_z);
    float3 origin;
    bool valid = particleSurfaceRay(uv, eye, origin, direction);
    relative = (centre - eye) - origin;
    return valid;
}

// The selection and accumulation passes rasterise exactly the same rows, so the
// label the second pass reads is the winner the first pass stored for that same
// footprint. They read different attributes, though, so each declares only its
// own: an auxiliary pass must not publish an output its fragment discards.
struct ParticleSurfaceSelectVertexOutput {
    float4 position: SV_Position;
    float2 local_m: TEXCOORD1;
    nointerpolation uint material: TEXCOORD2;
    nointerpolation float4 conic: TEXCOORD3;
    nointerpolation float3 shape: TEXCOORD4;
    nointerpolation uint solid: TEXCOORD5;
    nointerpolation float4 sphere: TEXCOORD6;
    nointerpolation uint row: TEXCOORD7;
};

[shader("vertex")] ParticleSurfaceSelectVertexOutput vertexParticleSurfaceSelect(
    uint vertex : SV_VertexID, uint instance : SV_InstanceID) {
    const uint row = g_particle_ids[instance];
    ParticleVertexOutput expanded = particleVertexCommon(
        vertex, row, true, g_particle_surface.m_pixel_world, 0.0, true);
    ParticleSurfaceSelectVertexOutput output;
    output.position = expanded.position;
    output.local_m = expanded.local_m;
    output.material = expanded.material;
    output.conic = expanded.conic;
    output.shape = expanded.shape;
    output.solid = expanded.solid;
    output.sphere = expanded.sphere;
    output.row = row;
    return output;
}

struct ParticleSurfaceAccumulateVertexOutput {
    float4 position: SV_Position;
    float2 local_m: TEXCOORD1;
    nointerpolation uint uv_seed: TEXCOORD2;
    nointerpolation uint canonical: TEXCOORD3;
    nointerpolation float4 conic: TEXCOORD4;
    nointerpolation float3 shape: TEXCOORD5;
    nointerpolation uint solid: TEXCOORD6;
    nointerpolation float4 sphere: TEXCOORD7;
};

[shader("vertex")] ParticleSurfaceAccumulateVertexOutput vertexParticleSurfaceSplat(
    uint vertex : SV_VertexID, uint instance : SV_InstanceID) {
    ParticleVertexOutput expanded = particleVertexCommon(
        vertex, g_particle_ids[instance], true, g_particle_surface.m_pixel_world, 0.0, true);
    ParticleSurfaceAccumulateVertexOutput output;
    output.position = expanded.position;
    output.local_m = expanded.local_m;
    output.uv_seed = expanded.uv_seed;
    output.canonical = expanded.canonical;
    output.conic = expanded.conic;
    output.shape = expanded.shape;
    output.solid = expanded.solid;
    output.sphere = expanded.sphere;
    return output;
}

// A positive conic quadrature weight admits the candidate. When the central
// ray misses, shade from the volume's rim; the kernel and Gaussian can extend
// past the original volume but cannot create a chord.
struct ParticleSurfaceSelectionOutput {
    uint m_label: SV_Target0;
    float m_front_depth: SV_Target1;
    float m_depth: SV_Depth;
};

[shader("fragment")] ParticleSurfaceSelectionOutput fragmentParticleSurfaceSelect(
    ParticleSurfaceSelectVertexOutput input) {
    float2 local_x = ddx(input.local_m), local_y = ddy(input.local_m);
    float3 conic = input.conic.xyz;

    bool eligible = false;
    for (uint corner = 0u; corner < 4u; ++corner) {
        float2 step = particleDensityQuadratureOffset(corner);
        float2 quadrature = input.local_m + step.x * local_x + step.y * local_y;
        if (particleDensityWeight(quadrature, conic, input.shape, input.conic.w, input.solid != 0u) > 0.0) {
            eligible = true;
            break;
        }
    }

    if (!eligible)
        discard;

    float3 direction, relative;
    if (!particleSurfaceRasterRay(input.position.xy, input.sphere.xyz, direction, relative))
        discard;

    float3 from_centre = 0.0;
    float chord;
    bool solid = input.solid != 0u;
    bool volume_front = particleGeometryInterval(
        relative, normalize(direction), input.sphere.w, input.shape, solid, from_centre, chord);
    if (!volume_front) {
        float distance = relative.z / direction.z;
        if (!(distance >= 0.0) || !isfinite(distance))
            discard;

        float2 lateral = distance * direction.xy - relative.xy;
        from_centre = particleGeometryRim(lateral, input.sphere.w, input.shape, solid);
    }

    float3 hit = input.sphere.xyz + from_centre;
    hit.z = max(hit.z, 0.0);
    float4 clip = mul(float4(hit, 1.0), g_grid_frame.m_view_projection);
    if (!all(isfinite(clip)) || !(clip.w > 0.0) || clip.z < 0.0 || clip.z > clip.w)
        discard;
    if (clip.z == clip.w && !volume_front)
        discard;

    ParticleSurfaceSelectionOutput output;
    // The existing R32Uint winner carries the 12-bit material and 20-bit row.
    output.m_label = input.material | (input.row << 12u);
    output.m_front_depth = hit.z;
    // Reserve the private depth clear value for unclaimed samples, including
    // when a visible particle lies exactly on the far clip plane.
    output.m_depth = min(clip.z / clip.w, kParticleDensityDepthCeiling);
    return output;
}

// ------------------------------------------------------------------
// attribute accumulation
// ------------------------------------------------------------------

struct ParticleSurfaceAttributeOutput {
    // Q: rgb = sum w * base reflectance, a = sum w (density).
    float4 m_base_density: SV_Target0;
    // G: solid weighted normal or liquid chord/T in R and weighted tangent XY in G/B; weighted alpha.
    float4 m_normal_alpha: SV_Target1;
    // T: weighted thermal RGB or liquid surface attributes; a = all visible weight.
    float4 m_thermal: SV_Target2;
};

// Coherent per-pixel derivatives of one particle sample. ddx/ddy are
// primitive-coherent state (design §4.2): every lane of the 2x2 fragment quad must
// reach them, so they are evaluated by the entry point BEFORE any per-texel
// rejection. Evaluating them inside the accumulation after a label-driven early
// return left them undefined exactly at a material boundary, where adjacent texels
// have different winning labels, and both the quadrature offsets and the texture
// gradients are then unspecified.
struct ParticleSurfaceGradients {
    // d(world-plane offset)/d(pixel) in metres; this particle's raster Jacobian.
    float2 m_local_x;
    float2 m_local_y;
};

// One fragment per raster texel of an admitted splat. The four-point
// quadrature weight contributes to coverage wherever selection found a surface.
// Only the winner's material contributes attributes, which are
// sampled ONCE at this texel's centre in the particle's own seeded texture
// context, never at the quadrature points (those integrate weight only) and never
// through the response. CH, BRDF, authored emission and refraction are deferred
// to the composite; only the row's thermal radiance enters the field.
ParticleSurfaceAttributeOutput particleSurfaceAccumulate(
    ParticleSurfaceAccumulateVertexOutput input, uint label, ParticleSurfaceGradients gradients,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures, SamplerState.Handle g_sampler) {
    ParticleSurfaceAttributeOutput output;
    output.m_base_density = float4(0.0);
    output.m_normal_alpha = float4(0.0);
    output.m_thermal = float4(0.0);

    // Conic support alone can reach a texel with no valid physical hit.
    if (label == 0u)
        return output;

    uint material = input.canonical & kParticleMaterialMask;
    GridVisual visual = particleRoleVisual(g_terrain_visuals[min(material, 65535u)]);
    if (visual.m_material_id != material)
        return output;
    // The admitted positive finite texture period; a malformed period writes no
    // contribution instead of an infinite coordinate.
    float period = visual.m_texture_period_m;
    if (!(period > 0.0) || !isfinite(period))
        return output;

    // The kernel metric is the stored conic: world XY, camera-independent, with
    // the vertex's eigenvalue correction and the record's own det normalisation.
    float3 conic = input.conic.xyz;
    float sqrt_determinant = input.conic.w;

    float weight = 0.0;
    for (uint corner = 0u; corner < 4u; ++corner) {
        float2 step = particleDensityQuadratureOffset(corner);
        float2 quadrature = input.local_m + step.x * gradients.m_local_x + step.y * gradients.m_local_y;
        weight += particleDensityWeight(quadrature, conic, input.shape, sqrt_determinant, input.solid != 0u);
    }
    weight *= 0.25;
    if (!(weight > 0.0))
        return output;

    // Keep union coverage even when selection chose another material. The
    // losing fragment must not fetch textures or add any shaded attribute.
    output.m_thermal.a = weight;
    if (label != material)
        return output;

    // This particle's own element attributes at the texel centre, in the
    // particle-attached seeded frame. The response never runs here.
    VisibleUvContext uv = particleUvContext(
        input.uv_seed, input.local_m, gradients.m_local_x, gradients.m_local_y, period);
    VisibleSurfaceSample sample = (VisibleSurfaceSample) 0;
    float3 geometry = 0.0;
    float3 lightingAttributes;
    if (input.solid != 0u) {
        sample = categoricalSurfaceSampleAt(visual, input.canonical, uv, g_textures, g_sampler);
        geometry = sample.m_normal * weight;
        lightingAttributes = sample.m_thermal;
    } else {
        bool repeat_texture = (visual.m_surface_flags & kSurfaceTextureRepeat) != 0u;
        TexturePatches patches = visibleTexturePatches(visual, uv.m_unwrapped);
        sample.m_base = visibleBaseColor(
            visual, patches, repeat_texture, uv.m_gradient_x, uv.m_gradient_y, g_textures, g_sampler);
        sample.m_tint_alpha = diagnosticTint(visual.m_color_rgba, 1.0).a;
        const float3 detail = sampleVisibleNormal(
            visual, patches, repeat_texture, uv.m_gradient_x, uv.m_gradient_y, g_textures, g_sampler);
        geometry.gb = weight * detail.xy;

        lightingAttributes = float3(1.0);
        if (visual.m_surface_texture_index != 0xffffffffu) {
            lightingAttributes = sampleTerrainArh(
                visual.m_surface_texture_index, patches, repeat_texture, uv, g_textures, g_sampler).rga;
        }

        float3 direction, relative;
        if (particleSurfaceRasterRay(input.position.xy, input.sphere.xyz, direction, relative)) {
            float3 unused_hit;
            float chord;
            if (particleGeometryInterval(
                    relative, normalize(direction), input.sphere.w, input.shape, false, unused_hit, chord)) {
                geometry.r = min(chord / g_particle_surface.m_slab_thickness, 1.0);
            }
        }
    }

    float alpha = visibleSurfaceAlpha(visual, sample);

    output.m_base_density = float4(sample.m_base.rgb * weight, weight);
    output.m_normal_alpha = float4(geometry, alpha * weight);
    output.m_thermal.rgb = lightingAttributes * weight;
    return output;
}

[shader("fragment")] ParticleSurfaceAttributeOutput fragmentParticleSurfaceAccumulate(
    ParticleSurfaceAccumulateVertexOutput input,
    uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures, uniform SamplerState.Handle g_sampler) {
    // Derivatives first, unconditionally: the label below is per texel and may
    // differ from a neighbouring fragment's, so no divergent guard may precede
    // ddx/ddy.
    ParticleSurfaceGradients gradients;
    gradients.m_local_x = ddx(input.local_m);
    gradients.m_local_y = ddy(input.local_m);
    int2 texel = int2(floor(input.position.xy));
    uint material = particleFieldMaterial(g_particle_label.Load(int3(texel, 0)));
    return particleSurfaceAccumulate(input, material, gradients, g_textures, g_sampler);
}

// ------------------------------------------------------------------
// per-scene-sample deferred composite
// ------------------------------------------------------------------

struct ParticleSurfaceCompositeVertexOutput {
    float4 position: SV_Position;
    float2 uv: TEXCOORD0;
};

[shader("vertex")] ParticleSurfaceCompositeVertexOutput vertexParticleSurfaceComposite(uint vertex : SV_VertexID) {
    float2 uv = float2((vertex << 1u) & 2u, vertex & 2u);
    ParticleSurfaceCompositeVertexOutput output;
    output.position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    output.uv = uv;
    return output;
}

bool particleSurfaceDepthQuotient(
    uint4 labels, float4 depths, uint material, float2 fraction, out float z, out float2 gradient);
bool particleSurfaceDepthPoint(float2 uv, float world_z, float3 eye, out float3 relative);
bool particleSurfaceDepthGeometry(
    float2 uv, float2 pixel_uv, float z, float2 gradient, out float3 hit, out float3 normal);

struct ParticleSurfaceReconstruction {
    uint m_material;
    bool m_liquid;
    float3 m_base;
    float3 m_normal;
    float3 m_thermal;
    float3 m_liquid_surface;
    float m_alpha;
    float m_world_z;
    float m_path_m;
    float2 m_depth_gradient;
    float2 m_pixel_uv;
    uint4 m_rows;
    float4 m_motion_weights;
};

struct ParticleSurfaceTaps {
    uint4 labels;
    uint4 rows;
    float4 attributes[4];
};

ParticleSurfaceTaps particleSurfaceTaps(int2 base, int2 extent) {
    ParticleSurfaceTaps taps = (ParticleSurfaceTaps) 0;
    [unroll]
    for (uint tap = 0u; tap < 4u; ++tap) {
        const int2 texel = base + int2(int(tap & 1u), int(tap >> 1u));
        if (all(texel >= 0) && all(texel < extent)) {
            const uint owner = g_particle_label.Load(int3(texel, 0));
            taps.labels[tap] = particleFieldMaterial(owner);
            taps.rows[tap] = particleFieldRow(owner);
            if (taps.labels[tap] != 0u)
                taps.attributes[tap] = g_particle_base.Load(int3(texel, 0));
        }
    }

    return taps;
}

float4 particleSurfaceWeights(float2 fraction) {
    return float4(
        (1.0 - fraction.x) * (1.0 - fraction.y), fraction.x * (1.0 - fraction.y),
        (1.0 - fraction.x) * fraction.y, fraction.x * fraction.y);
}

// The contour decides coverage independently of material. From the same
// density cell, select the closest valid contributing tap, then reconstruct
// only its label's attributes. Air can dilute the chord but cannot veto a hit.
bool particleSurfaceReconstruct(
    int2 base, int2 extent, ParticleSurfaceTaps taps, float2 fraction, out ParticleSurfaceReconstruction result,
    uint material = 0u) {
    result = (ParticleSurfaceReconstruction) 0;

    const float4 beta = particleSurfaceWeights(fraction);
    float4 depths = float4(0.0);
    uint nearest_label = material;
    float nearest_weight = 0.0;
    [unroll]
    for (uint tap = 0u; tap < 4u; ++tap) {
        if (material == 0u && taps.attributes[tap].a > 0.0 && beta[tap] >= nearest_weight) {
            nearest_label = taps.labels[tap];
            nearest_weight = beta[tap];
        }
    }

    if (nearest_label == 0u)
        return false;
    GridVisual visual = g_terrain_visuals[nearest_label];
    if (visual.m_material_id != nearest_label)
        return false;

    float admitted = 0.0;
    float4 base_sum = float4(0.0);
    float4 normal_sum = float4(0.0);
    float3 lighting_sum = float3(0.0);
    bool liquid = particleMaterialLiquid(visual);
    for (uint tap = 0u; tap < 4u; ++tap) {
        int2 texel = base + int2(int(tap & 1u), int(tap >> 1u));
        uint label = taps.labels[tap];
        float weight = beta[tap];
        if (label == nearest_label) {
            float4 geometry = g_particle_normal.Load(int3(texel, 0));
            float4 lighting = g_particle_thermal.Load(int3(texel, 0));
            depths[tap] = g_particle_front_depth.Load(int3(texel, 0));
            if (liquid && asuint(geometry.r) > asuint(64.0))
                geometry.r = 64.0;

            admitted += weight;
            base_sum += weight * taps.attributes[tap];
            normal_sum += weight * geometry;
            lighting_sum += weight * lighting.rgb;
            if (taps.attributes[tap].a > 0.0) { result.m_motion_weights[tap] = weight; }
        } else if (label == 0u) {
            admitted += weight;
        }
    }

    if (!(base_sum.a > 0.0) || !isfinite(base_sum.a) || !(admitted > 0.0))
        return false;

    result.m_material = nearest_label;
    result.m_rows = taps.rows;
    result.m_liquid = liquid;
    float density_denominator = max(base_sum.a, kParticleDensityEpsilon);
    result.m_base = base_sum.rgb / density_denominator;
    result.m_alpha = normal_sum.a / density_denominator;
    result.m_pixel_uv = 1.0 / float2(extent);
    if (liquid) {
        result.m_path_m = g_particle_surface.m_slab_thickness * clamp(normal_sum.r / admitted, 0.0, 64.0);
        const float2 xy = normal_sum.gb / density_denominator;
        if (all(isfinite(xy))) {
            result.m_normal = float3(xy, sqrt(max(1.0 - dot(xy, xy), 0.0)));
        }
        result.m_liquid_surface = saturate(lighting_sum / density_denominator);
    } else {
        float3 authored = normal_sum.rgb / density_denominator;
        result.m_normal = dot(authored, authored) > 1.0e-12 && all(isfinite(authored)) && authored.z > 0.0
                              ? normalize(authored) : float3(0.0, 0.0, 1.0);
        result.m_thermal = lighting_sum / density_denominator;
    }

    return particleSurfaceDepthQuotient(
        taps.labels, depths, nearest_label, fraction, result.m_world_z, result.m_depth_gradient);
}

struct ParticleSurfaceMarker {
    float2 m_centre;
    float m_energy;
    uint m_material;
    uint m_row;
};

ParticleSurfaceMarker particleSurfaceMarkerAt(int2 pixel, uint sample) {
    uint record = g_particle_marker.Load(int4(pixel, sample, 0));
    if (record == 0u)
        return (ParticleSurfaceMarker) 0;

    uint index = record - 1u;
    ParticleGpu row = g_particles[index];
    uint material = row.m_material_flags_temperature & kParticleMaterialMask;
    ParticleSurfaceMarker result = (ParticleSurfaceMarker) 0;
    if (material == 0u || g_terrain_visuals[material].m_material_id != material ||
        !projectParticleMarker(row, result.m_centre, result.m_energy))
        return (ParticleSurfaceMarker) 0;

    result.m_centre -= float2(pixel) + 0.5;
    result.m_material = material;
    result.m_row = index;
    return result;
}

bool particleSurfaceMarkerGeometry(
    ParticleSurfaceMarker marker, float2 uv, bool solid, out float3 hit, out float path) {
    hit = 0.0;
    path = 0.0;
    ParticleGpu row = g_particles[marker.m_row];
    float layer = 0.5 * g_particle_surface.m_slab_thickness;
    float3 centre = float3(row.m_position, layer);
    float2 raster = g_grid_frame.m_viewport.xy + uv * g_grid_frame.m_viewport.zw;
    float3 direction, relative;
    if (!particleSurfaceRasterRay(raster, centre, direction, relative))
        return false;

    float draw_radius = row.m_radius_m * g_grid_frame.m_tuning.m_particle_radius;
    float radius = min(draw_radius, layer);
    float3 shape = 0.0;
    if (solid) {
        ParticleConicMetric metric = particleConic(marker.m_row);
        float support = draw_radius * kParticleSurfaceRadiusScale;
        shape = particleConicShape(float3(metric.m_a, metric.m_b, metric.m_c) / (support * support));
    }

    float3 front;
    if (!particleGeometryInterval(relative, normalize(direction), radius, shape, solid, front, path)) {
        float distance = relative.z / direction.z;
        if (!(distance >= 0.0) || !isfinite(distance))
            return false;
        front = particleGeometryRim(distance * direction.xy - relative.xy, radius, shape, solid);
    }

    hit = centre + front;
    hit.z = max(hit.z, 0.0);
    return true;
}

// The marker's own material at a resolution the field cannot reach: the element's
// mean authored reflectance, a flat facing normal and the palette's own opacity
// rule. No element texture is sampled, because a dot whose geometry is a lower
// bound on presence has no reliable surface to texture; its coverage is what the
// marker guarantees, not its albedo. An optical material keeps its authored
// opacity, so the dot can never become a fake opaque surface.
VisibleSurfaceSample particleSurfaceMarkerSample(uint material) {
    GridVisual visual = particleRoleVisual(g_terrain_visuals[min(material, 65535u)]);
    float4 tint = diagnosticTint(visual.m_color_rgba, 1.0);
    // The element's own mean authored albedo, so the dot carries the material's
    // colour at subpixel scale. A record without a filtered mean (an untextured
    // element) keeps its authored tint instead of shading the dot black.
    float3 mean = float3(visual.m_filtered_mean_r, visual.m_filtered_mean_g, visual.m_filtered_mean_b);
    if (!any(mean > 0.0))
        mean = float3(1.0);
    VisibleSurfaceSample sample = (VisibleSurfaceSample) 0;
    sample.m_base = float4(tint.rgb * mean, 1.0);
    sample.m_normal = float3(0.0, 0.0, -1.0);
    sample.m_thermal = float3(0.0);
    sample.m_tint_alpha = tint.a;
    sample.m_alpha = 1.0;
    sample.m_alpha_reconstructed = false;
    return sample;
}

float4 particleLiquidInterface(
    GridVisual visual, VisibleSurfaceSample sample, float3 geometricNormal, float3 hit, float4 clip, float3 view,
    float2 uv, float path_m, float opacity, float coverage, float roughness, float3 surfaceMap,
    CameraSpotResponse spot, CH coefficients, bool hasProbes, SamplerState.Handle sampler, int2 crop_origin) {
    float3 normal = sample.m_normal;
    float3 light = normalize(float3(-0.35, 0.45, -1.0));
    float facing = saturate(dot(normal, light));
    const float3 emission = surfaceMap.z * (1.0 - exp(-visual.m_emissive_rgb * min(visual.m_emissive_strength, 80.0)));

    if ((visual.m_surface_flags & kSurfaceOpticalBlend) == 0u) {
        const float3 body = surfaceMap.x * liquidDiffuseBody(sample.m_base.rgb, facing, float3(1.0));
        const float specular = pow(saturate(dot(normal, normalize(light + view))), lerp(48.0, 2.0, roughness));
        const float3 f0 = lerp(float3(0.04), sample.m_base.rgb, visual.m_metallic);
        const float3 surface = body + 0.12 * f0 * specular + emission + spot.diffuse;
        return float4(coverage * (surface + spot.specular), coverage);
    }

    const float2 environment = brdfLutPair(g_brdf_lut, g_brdf_sampler, visibleNoV(normal, view), roughness);
    VisibleProbeReflection reflected;
    const float3 ambient = g_grid_frame.m_ambient_irradiance.rgb;
    float3 body;
    if (hasProbes || any(ambient > 0.0)) {
        const float3 irradiance = surfaceMap.x * terrainDiffuseIrradiance(coefficients, normal, ambient);
        const float3 shaded = visibleMaterialResponseWithDiffuse(
            sample.m_base.rgb, visual.m_metallic, roughness, visual.m_ior, normal, view, coefficients, environment,
            float3(0.0), float3(0.0), irradiance, 1.0, reflected);
        body = max(0.0, shaded - reflected.radiance);
    } else {
        reflected = visibleProbeReflection(
            materialF0(saturate(sample.m_base.rgb), visual.m_metallic, visual.m_ior), roughness, normal, view,
            coefficients, environment);
        body = surfaceMap.x * liquidDiffuseBody(sample.m_base.rgb, facing, reflected.transmissionBudget);
    }

    const float3 surface = body + emission + spot.diffuse;
    if (opacity >= 1.0)
        return coverage * float4(surface + reflected.radiance + spot.specular, 1.0);

    const VisibleOpticalVolume volume =
        visibleOpticalVolume(visual, path_m, coefficients, geometricNormal, g_grid_frame.m_tuning.m_subsurface_strength);
    if (g_grid_frame.m_has_background == 0u) {
        const float3 local = premultipliedOpticalColor(surface, opacity, reflected, spot.specular, volume);
        return coverage * float4(local, opacity);
    }

    float2 extent = g_grid_frame.m_viewport.zw;
    float2 offset = 0.0;
    const float interfaceWeight = opticalInterfaceWeight(opacity);
    const float refraction = g_grid_frame.m_tuning.m_refraction_strength * interfaceWeight;
    if (refraction > 0.0 && visual.m_ior > 1.0 && path_m > 0.0 && visual.m_refraction_depth_m > 0.0) {
        const float path = min(path_m, visual.m_refraction_depth_m);
        const float3 displacement = opticalRayDisplacement(normal, geometricNormal, view, path, visual.m_ior, refraction);
        float4 shifted = mul(float4(hit + displacement, 1.0), g_grid_frame.m_view_projection);
        if (all(isfinite(shifted)) && shifted.w > 1.0e-6) {
            offset = (shifted.xy / shifted.w - clip.xy / clip.w) * float2(0.5, -0.5) * extent;
            offset = limitArtworkRefraction(offset, kOpticalRefractionLimit);
        }
    }

    // Sample the immutable artwork bake. The scene colour attachment
    // and scene depth can never be refracted into a neighbouring sample.
    // The background bake remains at scene pitch and extent, without the
    // particle field's guard. Refraction offsets are already in raster pixels.
    float2 crop = float2(crop_origin);
    float2 backdrop_extent = extent - 2.0 * crop;
    const float3 artwork = sampleOpticalBackdrop(
        g_backdrop, sampler, uv * extent - crop, backdrop_extent, offset, visual.m_ior,
        g_grid_frame.m_tuning.m_dispersion_strength);
    const float3 composed = composeOpticalBackdrop(artwork, surface, opacity, reflected, spot.specular, volume);
    // At vanishing opacity the bake must give way to the live destination.
    return (coverage * interfaceWeight) * float4(composed, 1.0);
}

struct ParticleSurfaceCompositeOutput {
    float4 m_color: SV_Target0;
    float m_depth: SV_Depth;
};

struct ParticleSurfacePiece {
    float4 m_color;
    float m_depth;
    float3 m_hit;
};

ParticleSurfacePiece particleSurfaceShade(
    float2 uv, SamplerState.Handle sampler, int2 raster_pixel, uint raster_sample, uint material,
    VisibleSurfaceSample sample, ParticleSurfaceReconstruction field, ParticleSurfaceMarker marker,
    float coverage, bool body, int2 crop_origin) {
    ParticleSurfacePiece output = {float4(0.0), 1.0, float3(0.0)};
    GridVisual visual = particleRoleVisual(g_terrain_visuals[min(material, 65535u)]);
    bool liquid = body ? field.m_liquid : particleMaterialLiquid(visual);
    bool optical = (visual.m_surface_flags & kSurfaceOpticalBlend) != 0u;
    float opacity = sample.m_alpha_reconstructed ? (optical ? saturate(sample.m_alpha) : 1.0)
                                                  : visibleSurfaceAlpha(visual, sample);
    if (!(opacity > 0.0) || !(coverage > 0.0))
        return output;

    float3 eye = float3(g_grid_frame.m_camera_world_x, g_grid_frame.m_camera_world_y, g_grid_frame.m_camera_world_z);
    float3 hit;
    float3 geometricNormal = sample.m_normal;
    float path = field.m_path_m;
    if (body) {
        if (!particleSurfaceDepthGeometry(
                uv, field.m_pixel_uv, field.m_world_z, field.m_depth_gradient, hit, geometricNormal)) {
            return output;
        }

        if (liquid && all(sample.m_normal.xy == 0.0)) {
            sample.m_normal = geometricNormal;
        } else {
            // Preserve the authored tangent normal as detail on the shared
            // depth-derived geometry. Flat authored detail leaves it intact.
            float3 tangent = float3(-geometricNormal.z, 0.0, geometricNormal.x);
            tangent = dot(tangent, tangent) > 1.0e-8 ? normalize(tangent) : float3(1.0, 0.0, 0.0);
            float3 bitangent = cross(tangent, geometricNormal);
            sample.m_normal = normalize(tangent * sample.m_normal.x + bitangent * sample.m_normal.y +
                geometricNormal * sample.m_normal.z);
        }
    } else if (!particleSurfaceMarkerGeometry(marker, uv, !liquid, hit, path)) {
        return output;
    }

    float4 clip = mul(float4(hit, 1.0), g_grid_frame.m_view_projection);
    if (!all(isfinite(clip)) || !(clip.w > 0.0) || clip.z < 0.0 || clip.z > clip.w)
        return output;
    if (clip.z == clip.w && liquid && !body)
        return output;

    float3 forward = float3(
        g_grid_frame.m_camera_forward_x, g_grid_frame.m_camera_forward_y, g_grid_frame.m_camera_forward_z);
    float3 view = surfaceToCamera(hit, eye, forward, g_grid_frame.m_camera_ortho != 0u);
    if (liquid) {
        if (dot(sample.m_normal, view) <= 0.0)
            sample.m_normal = geometricNormal;
    } else {
        if (dot(sample.m_normal, view) < 0.0)
            sample.m_normal = -sample.m_normal;
        if (dot(geometricNormal, view) < 0.0)
            geometricNormal = -geometricNormal;
    }

    const float3 surfaceMap = liquid && body ? field.m_liquid_surface : float3(1.0);
    const float roughness = liquid && body ? terrainMaterialRoughness(visual, surfaceMap.y) : visual.m_roughness;
    CameraSpotResponse spot = {};
    if (g_grid_frame.m_ambient_irradiance.w > 0.0) {
        const float2 extent = g_grid_frame.m_viewport.zw;
        const float2 offset = (uv * extent - g_grid_frame.m_camera_spot_center) * g_grid_frame.m_ambient_irradiance.w;
        const float beam = cameraSpotBeam(offset, g_grid_frame.m_tuning);
        spot = cameraSpotResponse(
            beam, sample.m_normal, view, sample.m_base.rgb, visual.m_metallic, roughness, visual.m_ior);
    }

    // Scene depth uses the physical value and retains its strict tie rule.
    output.m_depth = clip.z / clip.w;
    output.m_hit = hit;
    const float2 fine = hit.xy / g_grid_frame.m_cell_size_m;
    const bool hasProbes = (g_grid_frame.m_has_resolved_cells & kGridFrameHasParticleSurfaceFineCH) != 0u;
    if (liquid) {
        CH coefficients = {};
        if (optical && hasProbes) {
            coefficients = sampleFineCH(fine, g_grid_frame.m_reserved_sampling0, raster_pixel - crop_origin,
                raster_sample);
        }
        output.m_color = particleLiquidInterface(
            visual, sample, geometricNormal, hit, clip, view, uv, path, opacity, coverage, roughness, surfaceMap, spot,
            coefficients, hasProbes, sampler, crop_origin);
    } else {
        CH coefficients = {};
        if (hasProbes) {
            coefficients = sampleFineCH(fine, g_grid_frame.m_reserved_sampling0, raster_pixel - crop_origin,
                raster_sample);
        }

        float3 irradiance = diffuseIrradiance(coefficients, sample.m_normal, g_grid_frame.m_ambient_irradiance.rgb);
        VisibleProbeReflection reflected;
        float4 surface = categoricalSurfaceResponse(
            visual, material, material, view, coefficients, sample, false, visual.m_roughness, 1.0, irradiance, 1.0,
            reflected);
        if (optical && opacity < 1.0) {
            const float fallbackThickness = visual.m_refraction_depth_m > 0.0 ? visual.m_refraction_depth_m :
                min(g_grid_frame.m_cell_size_m, g_particle_surface.m_slab_thickness);
            const VisibleOpticalVolume volume = visibleOpticalVolume(visual, path > 0.0 ? path : fallbackThickness,
                coefficients, geometricNormal, g_grid_frame.m_tuning.m_subsurface_strength);
            const float3 bodyColor = max(0.0, surface.rgb - reflected.radiance) + spot.diffuse;
            surface.rgb = premultipliedOpticalColor(bodyColor, surface.a, reflected, spot.specular, volume);
        } else {
            surface.rgb *= surface.a;
            surface.rgb += surface.a * (spot.diffuse + spot.specular);
        }
        output.m_color = coverage * surface;
    }

    return output;
}

// Measure the two disjoint pieces of the footprint before selecting material.
// Integrating the marker only on the complement of the contour is the union
// max(body, marker * energy), with no step at a sample's threshold crossing.
float2 particleSurfaceFootprint(
    int2 pixel, int2 extent, uint index, ParticleSurfaceMarker marker, out int2 cell) {
    int2 quadrant = int2(int(index & 1u), int(index >> 1u));
    cell = pixel + quadrant - 1;
    float2 lower = 0.5 * float2(1 - quadrant);
    float2 upper = lower + 0.5;
    float2 centre = marker.m_centre + float2(pixel - cell);
    float2 closest = clamp(centre, lower, upper);
    float2 separation = closest - centre;
    float energy = dot(separation, separation) < kParticleMarkerRadius * kParticleMarkerRadius ? marker.m_energy : 0.0;

    float4 density = 0.0;
    [unroll]
    for (uint tap = 0u; tap < 4u; ++tap) {
        int2 texel = cell + int2(int(tap & 1u), int(tap >> 1u));
        if (all(texel >= 0) && all(texel < extent)) {
            density[tap] = g_particle_thermal.Load(int3(texel, 0)).a;
        }
    }

    return particleContourFootprint(density, lower, upper, centre, energy, g_grid_frame.m_tuning.m_particle_threshold);
}

static const float2 kParticleSurfaceSamplePositions[4] = {
    float2(0.375, 0.125), float2(0.875, 0.375), float2(0.125, 0.625), float2(0.625, 0.875)};

ParticleSurfacePiece shadeParticleSurfaceBody(
    float2 uv, SamplerState.Handle sampler, int2 pixel, uint index,
    ParticleSurfaceReconstruction field, float coverage, int2 crop_origin = int2(0)) {
    VisibleSurfaceSample sample = (VisibleSurfaceSample) 0;
    sample.m_base = float4(field.m_base, 1.0);
    sample.m_normal = field.m_normal;
    sample.m_thermal = field.m_thermal;
    sample.m_alpha = field.m_alpha;
    sample.m_alpha_reconstructed = true;
    return particleSurfaceShade(uv, sampler, pixel, index, field.m_material, sample, field,
        (ParticleSurfaceMarker) 0, coverage, true, crop_origin);
}

ParticleSurfacePiece shadeParticleSurfacePresence(
    float2 uv, SamplerState.Handle sampler, int2 pixel, uint index, ParticleSurfaceMarker marker, float coverage,
    int2 crop_origin = int2(0)) {
    return particleSurfaceShade(uv, sampler, pixel, index, marker.m_material, particleSurfaceMarkerSample(marker.m_material),
        (ParticleSurfaceReconstruction) 0, marker, coverage, false, crop_origin);
}

// ------------------------------------------------------------------
// particle coverage diagnostic record (EGridDiagnosticMode::particle_coverage)
// ------------------------------------------------------------------
// A measurement view, not a shading path: each composite below still runs
// its ordinary body/marker selection and visibility decisions, and this
// record only replaces the colour it finally returns. One definition for
// both entries. Channels are
// (D/4, theta, coverage_source_bits, conic_inverse_scale):
//
//   D                    the filtered density bilinearly sampled at the
//                        sample from the g_particle_thermal.a taps of the
//                        same cell particleSurfaceFootprint contours;
//                        theta = kParticleDensityThreshold applies to
//                        this D (never to unfiltered g_particle_base).
//   conic_inverse_scale  sqrt(det M) of the reconstructed row's stored
//                        conic, i.e. 1/det F for the conic's own
//                        deformation F = rotation*diag(k, eta) of the
//                        neutral disk. This is the stored inverse metric
//                        used to normalise the kernel weight, NOT a
//                        solver deformation determinant (not detJ). 0
//                        when no visible piece supplied a row; a
//                        separate found flag selects the row, so 0.0 is
//                        never overloaded as "unset".
//   coverage_source_bits independent bits (0 = none):
//                        body_visible=1   a body piece shaded and passed
//                                         the entry's visibility checks
//                        marker_visible=2 a marker piece shaded and
//                                         passed them
//                        no_body=4        contour body coverage was
//                                         present but no body piece was
//                                         ever shaded: reconstruct failed
//                                         (the two silent exits in
//                                         fragmentParticleSurfaceComposite
//                                         and the per-share failures in
//                                         particleSurfaceLayerSample) or
//                                         the class gate rejected the
//                                         owner
//                        no_marker=8      marker coverage was present
//                                         but no marker piece was ever
//                                         shaded because the class gate
//                                         rejected the owner
//                        occluded=16      a piece was shaded but did not
//                                         become visible: zero alpha
//                                         (opacity/geometry/clip), or
//                                         rejection by the visibility
//                                         test (layer path: occluder
//                                         depth or non-finite colour)
//
// Readback contract (Task 3 harness): capture through the blend-disabled
// MSAA layer-replace entry (fragmentParticleSurfaceLayerMsaa) into a float
// colour target. The Single entry is not used for the debug record and
// retains its normal four-sample average. Blended composite/scene entries
// add or premultiply copies and corrupt the record. A UNORM8 target would
// quantise D/4 and theta (5/28 -> 46/255) and needs an explicit deadband;
// do not use one silently. Aggregation is pinned to footprint sample 0:
// the RHI cannot read MSAA colour samples back individually, so in this
// mode the MSAA entry writes sample 0's record scaled by four (the resolve
// average then reproduces it exactly). Scene entries are not authoritative
// for this record.
//
// Default accumulated shading is unchanged: this branch is reachable only
// when the diagnostic mode word selects particle_coverage.
static const uint kParticleCoverageSourceNone = 0u;
static const uint kParticleCoverageSourceBodyVisible = 1u;
static const uint kParticleCoverageSourceMarkerVisible = 2u;
static const uint kParticleCoverageSourceNoBody = 4u;
static const uint kParticleCoverageSourceNoMarker = 8u;
static const uint kParticleCoverageSourceOccluded = 16u;

bool particleCoverageDebugActive() {
    return (g_grid_frame.m_surface_mode >> 2u) == kParticleCoverageDebugMode;
}

float4 particleCoverageDebugRecord(float density, uint source_bits, float conic_inverse_scale) {
    return float4(0.25 * density, g_grid_frame.m_tuning.m_particle_threshold, float(source_bits), conic_inverse_scale);
}

// The reconstructed row's conic: the tap particleSurfaceReconstruct itself
// selects, i.e. the maximum-beta tap among the admitted taps carrying the
// reconstructed label with a positive density attribute (its scan keeps
// the later tap on ties, mirrored by >= here). Returns 0 and clears
// `found` when no such tap exists.
float particleCoverageConicScale(
    ParticleSurfaceTaps taps, uint material, float4 beta, inout bool found) {
    float best_weight = 0.0;
    uint best_tap = 0u;
    found = false;
    [unroll]
    for (uint tap = 0u; tap < 4u; ++tap) {
        if (taps.labels[tap] == material && taps.attributes[tap].a > 0.0 && beta[tap] >= best_weight) {
            best_weight = beta[tap];
            best_tap = tap;
            found = true;
        }
    }

    return found ? particleConic(taps.rows[best_tap]).m_sqrt_determinant : 0.0;
}

// The filtered density the contour thresholds, bilinearly sampled at
// `fraction` from the same four thermal taps particleSurfaceFootprint
// loads for this cell.
float particleCoverageFilteredDensity(int2 cell, int2 extent, float2 fraction) {
    float4 density = 0.0;
    [unroll]
    for (uint tap = 0u; tap < 4u; ++tap) {
        const int2 texel = cell + int2(int(tap & 1u), int(tap >> 1u));
        if (all(texel >= 0) && all(texel < extent))
            density[tap] = g_particle_thermal.Load(int3(texel, 0)).a;
    }

    return dot(particleSurfaceWeights(clamp(fraction, 0.0, 1.0)), density);
}

[shader("fragment")] ParticleSurfaceCompositeOutput fragmentParticleSurfaceComposite(
    ParticleSurfaceCompositeVertexOutput input, uint index : SV_SampleIndex, uniform SamplerState.Handle g_sampler) {
    float2 uv = EvaluateAttributeAtSample(input.uv, index);
    int2 pixel = int2(floor(input.position.xy));
    uint width, height;
    g_particle_label.GetDimensions(width, height);
    int2 extent = int2(width, height);
    if (any(pixel < 0) || any(pixel >= extent))
        discard;

    ParticleSurfaceMarker marker = (ParticleSurfaceMarker) 0;
    float2 coverage = 0.0;
    ParticleSurfaceReconstruction field = (ParticleSurfaceReconstruction) 0;
    const bool debug = particleCoverageDebugActive();
    float debug_density = 0.0;
    bool debug_density_captured = false;
    float debug_body_conic_scale = 0.0;
    bool debug_body_conic_found = false;
    bool debug_contour = false;
    bool debug_reconstruct_failed = false;
    uint count = g_particle_surface.m_sample_count;
    if (count == 4u) {
        marker = particleSurfaceMarkerAt(pixel, index);
        int2 cell;
        coverage = particleSurfaceFootprint(pixel, extent, index, marker, cell);
        float2 fraction = float2(pixel - cell) + kParticleSurfaceSamplePositions[index] - 0.5;
        debug_contour = coverage.x > 0.0;
        if (debug) {
            debug_density = particleCoverageFilteredDensity(cell, extent, fraction);
            debug_density_captured = true;
        }
        if (coverage.x > 0.0) {
            const ParticleSurfaceTaps taps = particleSurfaceTaps(cell, extent);
            if (!particleSurfaceReconstruct(cell, extent, taps, fraction, field)) {
                coverage.x = 0.0;
                debug_reconstruct_failed = true;
            } else if (debug) {
                debug_body_conic_scale = particleCoverageConicScale(
                    taps, field.m_material, particleSurfaceWeights(fraction), debug_body_conic_found);
            }
        }
    } else {
        // Offscreen 1x callers get the entire pixel footprint, with the
        // largest valid quadrant supplying its categorical body attributes.
        float strongest = 0.0;
        float strongest_marker = 0.0;
        for (uint i = 0u; i < 4u; ++i) {
            int2 cell;
            ParticleSurfaceMarker candidate_marker = particleSurfaceMarkerAt(pixel, i);
            float2 part = particleSurfaceFootprint(pixel, extent, i, candidate_marker, cell);
            debug_contour = debug_contour || part.x > 0.0;
            ParticleSurfaceReconstruction candidate;
            float2 fraction = 0.5 * float2(pixel - cell) + 0.25;
            if (debug && part.x > 0.0 && !debug_density_captured) {
                debug_density = particleCoverageFilteredDensity(cell, extent, fraction);
                debug_density_captured = true;
            }
            if (part.x > strongest) {
                const ParticleSurfaceTaps taps = particleSurfaceTaps(cell, extent);
                if (particleSurfaceReconstruct(cell, extent, taps, fraction, candidate)) {
                    field = candidate;
                    strongest = part.x;
                    if (debug) {
                        debug_body_conic_scale = particleCoverageConicScale(
                            taps, field.m_material, particleSurfaceWeights(fraction), debug_body_conic_found);
                    }
                }
            }
            if (part.y > strongest_marker) {
                marker = candidate_marker;
                strongest_marker = part.y;
            }
            coverage += part * 0.25;
        }
        if (strongest == 0.0) {
            coverage.x = 0.0;
            debug_reconstruct_failed = debug_contour;
        }
    }

    uint owner = coverage.x > 0.0 ? field.m_material : marker.m_material;
    const bool class_ok =
        owner != 0u && particleSurfaceClass(owner) == g_particle_surface.m_composite_class;

    ParticleSurfacePiece body = {float4(0.0), 1.0, float3(0.0)};
    ParticleSurfacePiece presence = {float4(0.0), 1.0, float3(0.0)};
    const bool body_shaded = class_ok && coverage.x > 0.0;
    const bool marker_shaded = class_ok && coverage.y > 0.0;
    if (body_shaded)
        body = shadeParticleSurfaceBody(uv, g_sampler, pixel, index, field, coverage.x);
    if (marker_shaded)
        presence = shadeParticleSurfacePresence(uv, g_sampler, pixel, index, marker, coverage.y);

    if (debug) {
        const bool body_visible = body.m_color.a > 0.0 && all(isfinite(body.m_color));
        const bool marker_visible = presence.m_color.a > 0.0 && all(isfinite(presence.m_color));
        uint bits = kParticleCoverageSourceNone;
        if (body_visible)
            bits |= kParticleCoverageSourceBodyVisible;
        if (marker_visible)
            bits |= kParticleCoverageSourceMarkerVisible;
        if (debug_reconstruct_failed || (debug_contour && !class_ok))
            bits |= kParticleCoverageSourceNoBody;
        if (coverage.y > 0.0 && !class_ok)
            bits |= kParticleCoverageSourceNoMarker;
        if ((body_shaded && !body_visible) || (marker_shaded && !marker_visible))
            bits |= kParticleCoverageSourceOccluded;

        float conic_scale = 0.0;
        if (body_visible && debug_body_conic_found)
            conic_scale = debug_body_conic_scale;
        else if (marker_visible)
            conic_scale = particleConic(marker.m_row).m_sqrt_determinant;

        ParticleSurfaceCompositeOutput debug_output;
        debug_output.m_color = particleCoverageDebugRecord(debug_density, bits, conic_scale);
        debug_output.m_depth = 1.0;
        return debug_output;
    }

    if (!class_ok)
        discard;

    ParticleSurfaceCompositeOutput output;
    output.m_color = body.m_color + presence.m_color;
    output.m_depth = body.m_color.a > 0.0 ? body.m_depth : presence.m_depth;
    if (!(output.m_color.a > 0.0) || !all(isfinite(output.m_color)))
        discard;
    return output;
}

// ------------------------------------------------------------------
// current-frame premultiplied layer
// ------------------------------------------------------------------

Texture2D<float> g_particle_visibility;
Texture2DMS<float, 4> g_particle_visibility_msaa;

float4 visibleParticlePiece(ParticleSurfacePiece piece, float occluder_depth) {
    return piece.m_depth < occluder_depth && all(isfinite(piece.m_color)) ? piece.m_color : float4(0.0);
}

struct ParticleLayerSample {
    float4 m_color;
    float m_opaque_depth;
    float4 m_motion;
    ParticleReconstructionLayers m_layers;
};

// Integrate each bilinear basis over the quadrant. Its mean is the value at
// the quadrant centre. Normalize the material shares independently of the
// contour area so an empty corner cannot open a seam between two bodies.
float4 particleBodyShares(ParticleSurfaceTaps taps, uint index) {
    const float2 centre = 0.75 - 0.5 * particleFootprintQuadrant(index);
    float4 shares = particleSurfaceWeights(centre);
    [unroll]
    for (uint tap = 0u; tap < 4u; ++tap) {
        if (!(taps.attributes[tap].a > 0.0))
            shares[tap] = 0.0;
    }

    const float total = dot(shares, float4(1.0));

    // Merge repeated identities before shading. Every label within this
    // footprint has at least one of the four original categorical taps.
    for (uint tap = 1u; tap < 4u; ++tap) {
        for (uint prior = 0u; prior < tap; ++prior) {
            if (taps.labels[prior] == taps.labels[tap]) {
                shares[prior] += shares[tap];
                shares[tap] = 0.0;
                break;
            }
        }
    }

    return total > 0.0 ? shares / total : float4(0.0);
}

float4 particleBodyMotion(ParticleSurfaceReconstruction field, float3 hit, float2 raster, float coverage) {
    ParticleMotionDelta deltas[4];
    float reference_weight = 0.0;
    float2 reference = float2(0.0);
    for (uint tap = 0u; tap < 4u; ++tap) {
        deltas[tap] = (ParticleMotionDelta) 0;
        const float weight = field.m_motion_weights[tap];
        if (!(weight > 0.0)) { continue; }

        const ParticleMotionDelta delta = g_particle_motion[field.m_rows[tap]];
        deltas[tap] = delta;
        if (delta.m_matched != 0u && weight > reference_weight) {
            reference = float2(delta.m_x, delta.m_y);
            reference_weight = weight;
        }
    }

    float2 sum = float2(0.0);
    float admitted = 0.0;
    const float world_tolerance = 0.25 * g_particle_surface.m_pixel_world;
    for (uint tap = 0u; tap < 4u; ++tap) {
        const float2 delta = float2(deltas[tap].m_x, deltas[tap].m_y);
        if (deltas[tap].m_matched != 0u && all(abs(delta - reference) <= world_tolerance)) {
            admitted += field.m_motion_weights[tap];
            sum += field.m_motion_weights[tap] * delta;
        }
    }

    const float total = dot(field.m_motion_weights, float4(1.0));
    const bool matched = admitted > 0.0;
    const float confidence = matched ? admitted / total : 0.0;
    const uint cls = particleSurfaceClass(field.m_material) == kParticleDrawOptical ? 2u : 1u;
    return particleMotionRecord((cls << 12u) | field.m_material, hit, raster,
        matched ? sum / admitted : float2(0.0), matched, coverage, confidence);
}

ParticleLayerSample particleSurfaceLayerSample(
    float2 uv, SamplerState.Handle sampler, int2 pixel, int2 extent, uint index, float occluder_depth,
    int2 crop_origin = int2(0), bool write_motion = false, uint phase_shift = 0u, bool write_layers = false) {
    // Sample area belongs to an unjittered quadrant; shading, depth and
    // reprojection still belong to the original native scene sample.
    const int2 subpixel_shift = int2(phase_shift & 1u, phase_shift >> 1u);
    const int2 quadrant = 2 * pixel + int2(particleFootprintQuadrant(index)) - subpixel_shift;
    const int2 field_pixel = quadrant / 2;
    const uint field_index = uint(quadrant.x & 1) | (uint(quadrant.y & 1) << 1u);
    ParticleSurfaceMarker marker = particleSurfaceMarkerAt(field_pixel, field_index);
    const float2 raster_shift = 0.5 * float2(subpixel_shift);
    marker.m_centre -= raster_shift;

    int2 cell;
    float2 coverage = particleSurfaceFootprint(field_pixel, extent, field_index, marker, cell);
    const float2 fraction =
        float2(pixel - cell) + kParticleSurfaceSamplePositions[index] - 0.5 - raster_shift;
    ParticleLayerSample result = (ParticleLayerSample) 0;
    result.m_opaque_depth = 1.0;
    const float2 raster = float2(pixel - crop_origin) + kParticleSurfaceSamplePositions[index];

    float strongest = 0.0;
    uint visible_material = 0u;
    bool mixed_material = false;
    float rejected_body_share = 0.0;
    const float contour_coverage = coverage.x;
    const bool debug = particleCoverageDebugActive();
    bool debug_body_visible = false;
    bool debug_marker_visible = false;
    bool debug_occluded = false;
    bool debug_reconstruct_failed = false;
    bool debug_no_shares = false;
    float debug_body_conic_scale = 0.0;
    bool debug_body_conic_found = false;
    if (coverage.x > 0.0) {
        const ParticleSurfaceTaps taps = particleSurfaceTaps(cell, extent);
        const float4 shares = particleBodyShares(taps, field_index);
        const bool has_body = any(shares > 0.0);
        debug_no_shares = !has_body;
        bool fully_opaque = coverage.x == 1.0 && has_body;
        rejected_body_share = has_body ? 0.0 : 1.0;
        float farthest = 0.0;
        for (uint tap = 0u; tap < 4u; ++tap) {
            const float area = coverage.x * shares[tap];
            if (!(area > 0.0)) { continue; }

            ParticleSurfaceReconstruction field;
            if (!particleSurfaceReconstruct(cell, extent, taps, fraction, field, taps.labels[tap])) {
                fully_opaque = false;
                rejected_body_share += shares[tap];
                debug_reconstruct_failed = true;
                continue;
            }

            const ParticleSurfacePiece body =
                shadeParticleSurfaceBody(uv, sampler, pixel, index, field, area, crop_origin);
            const float4 visible = visibleParticlePiece(body, occluder_depth);
            if (visible.a > 0.0) {
                debug_body_visible = true;
                if (debug && !debug_body_conic_found) {
                    debug_body_conic_scale = particleCoverageConicScale(
                        taps, field.m_material, particleSurfaceWeights(fraction), debug_body_conic_found);
                }
            } else {
                debug_occluded = true;
            }
            result.m_color += visible;
            rejected_body_share += visible.a > 0.0 ? 0.0 : shares[tap];
            if (write_motion && visible.a > 0.0) {
                mixed_material = mixed_material || (visible_material != 0u && visible_material != field.m_material);
                visible_material = field.m_material;
                if (visible.a > strongest || write_layers) {
                    const float4 motion = particleBodyMotion(field, body.m_hit, raster, visible.a);
                    if (write_layers) { addParticleReconstructionLayer(result.m_layers, visible, motion); }
                    if (visible.a > strongest) { result.m_motion = motion; }
                }
                if (visible.a > strongest) {
                    strongest = visible.a;
                }
            }

            fully_opaque = fully_opaque && visible.a == area &&
                particleSurfaceClass(field.m_material) != kParticleDrawOptical;
            farthest = max(farthest, body.m_depth);
        }

        if (fully_opaque)
            result.m_opaque_depth = farthest;
    }

    float marker_coverage = coverage.y;
    if (rejected_body_share > 0.0 && marker.m_energy > 0.0) {
        // Restore only the rejected share of contour–marker overlap before
        // evaluating the marker against the same opaque depth.
        float2 lower = 0.5 * (1.0 - particleFootprintQuadrant(field_index));
        float2 centre = marker.m_centre + float2(field_pixel - cell);
        float full_marker = marker.m_energy * particleMarkerRectangle(lower, lower + 0.5, centre);
        marker_coverage = result.m_color.a > 0.0
            ? lerp(marker_coverage, full_marker, saturate(rejected_body_share))
            : full_marker;
    }

    if (marker_coverage > 0.0) {
        ParticleSurfacePiece presence = shadeParticleSurfacePresence(uv, sampler, pixel, index, marker,
            marker_coverage, crop_origin);
        float4 visible = visibleParticlePiece(presence, occluder_depth);
        if (visible.a > 0.0) {
            debug_marker_visible = true;
        } else {
            debug_occluded = true;
        }
        result.m_color += visible;
        if (write_motion && visible.a > 0.0)
            mixed_material = mixed_material || (visible_material != 0u && visible_material != marker.m_material);
        if (write_motion && (visible.a > strongest || (write_layers && visible.a > 0.0))) {
            const uint cls = particleSurfaceClass(marker.m_material) == kParticleDrawOptical ? 2u : 1u;
            const ParticleMotionDelta delta = g_particle_motion[marker.m_row];
            const float4 motion = particleMotionRecord((cls << 12u) | marker.m_material, presence.m_hit, raster,
                float2(delta.m_x, delta.m_y), delta.m_matched != 0u, visible.a);
            if (write_layers) { addParticleReconstructionLayer(result.m_layers, visible, motion); }
            if (visible.a > strongest) { result.m_motion = motion; }
        }
        if (marker_coverage == 1.0 && visible.a == 1.0 && particleSurfaceClass(marker.m_material) != kParticleDrawOptical)
            result.m_opaque_depth = presence.m_depth;
    }

    if (debug) {
        const float density = particleCoverageFilteredDensity(cell, extent, fraction);

        uint bits = kParticleCoverageSourceNone;
        if (debug_body_visible)
            bits |= kParticleCoverageSourceBodyVisible;
        if (debug_marker_visible)
            bits |= kParticleCoverageSourceMarkerVisible;
        if (debug_reconstruct_failed || debug_no_shares)
            bits |= kParticleCoverageSourceNoBody;
        if (coverage.y > 0.0 && !(marker_coverage > 0.0))
            bits |= kParticleCoverageSourceNoMarker;
        if (debug_occluded)
            bits |= kParticleCoverageSourceOccluded;

        float conic_scale = 0.0;
        if (debug_body_visible && debug_body_conic_found)
            conic_scale = debug_body_conic_scale;
        else if (debug_marker_visible)
            conic_scale = particleConic(marker.m_row).m_sqrt_determinant;

        result.m_color = particleCoverageDebugRecord(density, bits, conic_scale);
        result.m_motion = 0.0;
        result.m_layers = (ParticleReconstructionLayers) 0;
        result.m_opaque_depth = 1.0;
        return result;
    }

    // Both contributions carry their own material response and visibility.
    // Their areas are disjoint, so they add before the layer is blended.
    if (mixed_material)
        result.m_motion.w += float(kMotionMixedMaterialBit);

    return result;
}

[shader("fragment")] float4 fragmentParticleSurfaceLayerMsaa(
    ParticleSurfaceCompositeVertexOutput input, uint index : SV_SampleIndex, uniform SamplerState.Handle g_sampler) : SV_Target {
    int2 pixel = int2(floor(input.position.xy));
    uint width, height;
    g_particle_label.GetDimensions(width, height);
    int2 extent = int2(width, height);
    if (any(pixel < 0) || any(pixel >= extent))
        return 0.0;

    float4 color = particleSurfaceLayerSample(EvaluateAttributeAtSample(input.uv, index), g_sampler, pixel, extent,
        index, g_particle_visibility_msaa.Load(pixel, int(index))).m_color;

    // Debug readout fallback: the RHI cannot read MSAA colour samples back
    // individually (verified: per-sample readTexture returns zeros), so in
    // particle_coverage mode sample 0 writes the record scaled by the
    // sample count and the other samples write zero; the hardware resolve
    // average is then exactly sample 0's record. Limitation: this is a
    // sample-0 point sample, not a four-sample aggregate, and production
    // P1 averaging is not exercised by it. Default shading is untouched
    // (the branch is mode-5 only).
    if (particleCoverageDebugActive())
        return index == 0u ? 4.0 * color : 0.0;

    return color;
}

[shader("fragment")] float4 fragmentParticleSurfaceLayerSingle(
    ParticleSurfaceCompositeVertexOutput input, uniform SamplerState.Handle g_sampler) : SV_Target {
    int2 pixel = int2(floor(input.position.xy));
    uint width, height;
    g_particle_label.GetDimensions(width, height);
    int2 extent = int2(width, height);
    if (any(pixel < 0) || any(pixel >= extent))
        return 0.0;

    float depth = g_particle_visibility.Load(int3(pixel, 0));
    float2 pixel_uv = 1.0 / g_grid_frame.m_viewport.zw;
    // P1 aggregation: the four footprint samples average (0.25 * sum). The
    // particle_coverage sample-0 fallback lives only in the MSAA entry
    // above; this entry is never used for the debug record.
    float4 color = 0.0;
    for (uint index = 0u; index < 4u; ++index) {
        float2 uv = input.uv + (kParticleSurfaceSamplePositions[index] - 0.5) * pixel_uv;
        color += particleSurfaceLayerSample(uv, g_sampler, pixel, extent, index, depth).m_color;
    }

    return 0.25 * color;
}

// ------------------------------------------------------------------
// scene blend before Hable
// ------------------------------------------------------------------

ParticleSurfaceCompositeOutput particleSceneOutput(ParticleLayerSample particle, bool depth_only) {
    // A depth-only draw protects the entire sample only with full opaque
    // coverage. Fractional coverage cannot be stored in D32.
    if (!(particle.m_color.a > 0.0) || (depth_only && particle.m_opaque_depth == 1.0)) {
        // The coverage record's alpha is conic_inverse_scale, which is
        // legitimately zero where no visible piece supplied a row; the
        // colour pass must still write it.
        if (!depth_only && particleCoverageDebugActive() && all(isfinite(particle.m_color)))
            return {particle.m_color, 1.0};
        discard;
    }
    return {particle.m_color, particle.m_opaque_depth};
}

[shader("fragment")] ParticleSurfaceCompositeOutput fragmentParticleSurfaceScene(
    ParticleSurfaceCompositeVertexOutput input, uint index : SV_SampleIndex, uniform SamplerState.Handle g_sampler,
    uniform int4 g_particle_scene) {
    uint width, height, samples;
    g_particle_visibility_msaa.GetDimensions(width, height, samples);
    int2 scene_pixel = int2(floor(input.position.xy));
    int2 pixel = scene_pixel + g_particle_scene.xy;
    int2 extent = int2(g_grid_frame.m_viewport.zw);
    float2 uv = (EvaluateAttributeAtSample(input.uv, index) * float2(width, height) + float2(g_particle_scene.xy)) /
        float2(extent);

    ParticleLayerSample particle = particleSurfaceLayerSample(
        uv, g_sampler, pixel, extent, index, g_particle_visibility_msaa.Load(scene_pixel, int(index)),
        g_particle_scene.xy, false, uint(g_particle_scene.w));
    return particleSceneOutput(particle, g_particle_scene.z != 0);
}

struct ParticleSurfaceSceneMotionOutput {
    float4 m_color : SV_Target0;
    float4 m_motion : SV_Target1;
    float m_depth : SV_Depth;
};

[shader("fragment")] ParticleSurfaceSceneMotionOutput fragmentParticleSurfaceSceneMotion(
    ParticleSurfaceCompositeVertexOutput input, uint index : SV_SampleIndex, uniform SamplerState.Handle g_sampler,
    uniform int4 g_particle_scene) {
    const float2 native_uv = EvaluateAttributeAtSample(input.uv, index);
    uint width, height, samples;
    g_particle_visibility_msaa.GetDimensions(width, height, samples);
    const int2 scene_pixel = int2(floor(input.position.xy));
    const int2 pixel = scene_pixel + g_particle_scene.xy;
    const int2 extent = int2(g_grid_frame.m_viewport.zw);
    const float2 uv = (native_uv * float2(width, height) + float2(g_particle_scene.xy)) / float2(extent);
    const ParticleLayerSample particle = particleSurfaceLayerSample(
        uv, g_sampler, pixel, extent, index, g_particle_visibility_msaa.Load(scene_pixel, int(index)),
        g_particle_scene.xy, g_particle_scene.z == 0, uint(g_particle_scene.w));
    const ParticleSurfaceCompositeOutput scene = particleSceneOutput(particle, g_particle_scene.z != 0);
    return {scene.m_color, particle.m_motion, scene.m_depth};
}

struct ParticleSurfaceSceneLayerOutput {
    float4 m_color : SV_Target0;
    float4 m_motion : SV_Target1;
    uint4 m_layer_first : SV_Target2;
    uint4 m_layer_second : SV_Target3;
    float m_depth : SV_Depth;
};

[shader("fragment")] ParticleSurfaceSceneLayerOutput fragmentParticleSurfaceSceneLayers(
    ParticleSurfaceCompositeVertexOutput input, uint index : SV_SampleIndex, uniform SamplerState.Handle g_sampler,
    uniform int4 g_particle_scene) {
    const float2 native_uv = EvaluateAttributeAtSample(input.uv, index);
    uint width, height, samples;
    g_particle_visibility_msaa.GetDimensions(width, height, samples);
    const int2 scene_pixel = int2(floor(input.position.xy));
    const int2 pixel = scene_pixel + g_particle_scene.xy;
    const int2 extent = int2(g_grid_frame.m_viewport.zw);
    const float2 uv = (native_uv * float2(width, height) + float2(g_particle_scene.xy)) / float2(extent);
    const bool color_pass = g_particle_scene.z == 0;
    const ParticleLayerSample particle = particleSurfaceLayerSample(
        uv, g_sampler, pixel, extent, index, g_particle_visibility_msaa.Load(scene_pixel, int(index)),
        g_particle_scene.xy, color_pass, uint(g_particle_scene.w), color_pass);
    const ParticleSurfaceCompositeOutput scene = particleSceneOutput(particle, !color_pass);
    const uint4 first = particle.m_layers.m_overflow ? kParticleReconstructionOverflow :
        packParticleReconstructionLayer(particle.m_layers.m_first);
    const uint4 second = packParticleReconstructionLayer(particle.m_layers.m_second);
    return {scene.m_color, particle.m_motion, first, second, scene.m_depth};
}

[shader("fragment")] ParticleSurfaceCompositeOutput fragmentParticleSurfaceSceneSingle(
    ParticleSurfaceCompositeVertexOutput input, uniform SamplerState.Handle g_sampler, uniform int4 g_particle_scene) {
    int2 scene_pixel = int2(floor(input.position.xy));
    int2 pixel = scene_pixel + g_particle_scene.xy;
    int2 extent = int2(g_grid_frame.m_viewport.zw);
    float depth = g_particle_visibility.Load(int3(scene_pixel, 0));
    ParticleLayerSample result = (ParticleLayerSample) 0;
    for (uint index = 0u; index < 4u; ++index) {
        float2 uv = (float2(pixel) + kParticleSurfaceSamplePositions[index]) / float2(extent);
        ParticleLayerSample footprint = particleSurfaceLayerSample(
            uv, g_sampler, pixel, extent, index, depth, g_particle_scene.xy);
        result.m_color += 0.25 * footprint.m_color;
        // All four footprints must be opaque. Use the farthest depth so a
        // later draw in front of any part of the pixel is never blocked.
        result.m_opaque_depth = max(result.m_opaque_depth, footprint.m_opaque_depth);
    }

    return particleSceneOutput(result, g_particle_scene.z != 0);
}

// ------------------------------------------------------------------
// world-space surface smoothing: two separable tiled passes
// ------------------------------------------------------------------
// The reconstruction influence is a Gaussian of sigma world cells, truncated at
// +/-3 sigma. Both the width and the
// tap count are world-sized: the per-axis scale is this frame's own raster
// pixels-per-cell, so a closer camera grows the kernel in samples and a coarse
// one shrinks it. That is the whole point of the revision - a pixel-fixed stencil
// silently changes the world width with the zoom.
//
// Two passes, in this order: horizontal writes scratch bundle B from the
// accumulation field A, vertical reads B and overwrites field A. Every
// group streams a 16x16 logical tile plus one-axis tap chunks into shared memory
// and writes exactly one output per texel. The entire group shares each load.
//
// Air dilutes density, attributes and liquid chord, while foreign labels leave
// their denominators. Linear front depth has a separate denominator that keeps
// only matching nonempty labels. Total density still sees all labels.
static const float kParticleSurfaceSmoothingSigma = 0.15;
// Logical outputs per group edge. One output per thread: 256 threads per group.
static const uint kParticleSurfaceFilterTile = 16u;
// The 16 x (16 + 2*8) tile has 56 bytes per source texel: 28,672 bytes,
// plus 68 for the Gaussian taps. Eight is the shared halo per side, not
// the maximum kernel radius.
static const uint kParticleSurfaceFilterChunk = 8u;
static const uint kParticleSurfaceFilterColumns = kParticleSurfaceFilterTile + 2u * kParticleSurfaceFilterChunk;

struct ParticleSurfaceFilterFrame {
    // Raster samples per world native cell for this frame.
    float m_samples_per_cell;
    // The smoothing sigma in world native cells (kParticleSurfaceSmoothingSigma).
    float m_sigma_cell;
    // Loaded halo per axis, in raster samples.
    uint m_halo;
    uint m_pad;
    // The field's raster extent.
    uint m_extent_x;
    uint m_extent_y;
    uint m_pad2;
    uint m_pad3;
};
ConstantBuffer<ParticleSurfaceFilterFrame> g_particle_filter;

// One axis of the separable pair. Both programs declare the same names and each
// entry keeps only what it uses, so the horizontal program binds the accumulation
// field and the vertical program binds the horizontal scratch bundle.
Texture2D<uint> g_particle_filter_source_label;
Texture2D<float> g_particle_filter_source_front_depth;
Texture2D<float4> g_particle_filter_source_base;
Texture2D<float4> g_particle_filter_source_normal;
Texture2D<float4> g_particle_filter_source_thermal;
RWTexture2D<uint> g_particle_filter_target_label;
RWTexture2D<float> g_particle_filter_target_front_depth;
RWTexture2D<float4> g_particle_filter_target_base;
RWTexture2D<float4> g_particle_filter_target_normal;
RWTexture2D<float4> g_particle_filter_target_thermal;

// `row` is the non-filtered axis and `column` walks a shifted range of
// neighbours along the filtered one. 56 bytes per source texel.
groupshared uint s_filter_label[kParticleSurfaceFilterTile * kParticleSurfaceFilterColumns];
groupshared float s_filter_front_depth[kParticleSurfaceFilterTile * kParticleSurfaceFilterColumns];
groupshared float4 s_filter_base[kParticleSurfaceFilterTile * kParticleSurfaceFilterColumns];
groupshared float4 s_filter_normal[kParticleSurfaceFilterTile * kParticleSurfaceFilterColumns];
groupshared float4 s_filter_thermal[kParticleSurfaceFilterTile * kParticleSurfaceFilterColumns];
// The raw Gaussian taps for this frame's scale, evaluated once per group in world
// cells. They are NOT normalized: each output divides by the sum of the weights
// it actually admitted for each quantity.
groupshared float s_filter_weight[2u * kParticleSurfaceFilterChunk + 1u];

void loadParticleFilterChunk(
    uint lane, int2 origin, int2 extent, bool horizontal, int first, uint taps) {
    uint stride = kParticleSurfaceFilterTile + taps - 1u;
    if (lane < taps) {
        float cells = float(first + int(lane)) / max(g_particle_filter.m_samples_per_cell, 1.0e-6);
        float width = cells / g_particle_filter.m_sigma_cell;
        s_filter_weight[lane] = exp(-0.5 * width * width);
    }

    // Out of bounds is air, never a replicated edge texel.
    uint lanes = kParticleSurfaceFilterTile * kParticleSurfaceFilterTile;
    uint count = kParticleSurfaceFilterTile * stride;
    for (uint index = lane; index < count; index += lanes) {
        uint row = index / stride;
        uint column = index % stride;
        int axis = first + int(column);
        int2 texel = origin + (horizontal ? int2(axis, int(row)) : int2(int(row), axis));

        uint label = 0u;
        float front_depth = 0.0;
        float4 base = float4(0.0), normal = float4(0.0), thermal = float4(0.0);
        if (all(texel >= 0) && all(texel < extent)) {
            label = g_particle_filter_source_label.Load(int3(texel, 0));
            front_depth = g_particle_filter_source_front_depth.Load(int3(texel, 0));
            base = g_particle_filter_source_base.Load(int3(texel, 0));
            normal = g_particle_filter_source_normal.Load(int3(texel, 0));
            thermal = g_particle_filter_source_thermal.Load(int3(texel, 0));
        }

        uint slot = row * stride + column;
        s_filter_label[slot] = label;
        s_filter_front_depth[slot] = front_depth;
        s_filter_base[slot] = base;
        s_filter_normal[slot] = normal;
        s_filter_thermal[slot] = thermal;
    }

    GroupMemoryBarrierWithGroupSync();
}

uint particleFilterLabel(int2 texel, int2 extent) {
    return all(texel >= 0) && all(texel < extent) ? g_particle_filter_source_label.Load(int3(texel, 0)) : 0u;
}

uint particleFilterMask(int2 texel, int2 extent, int2 axis, uint centre, uint shared_radius, uint radius) {
    // The mask label. A nonempty centre keeps its own label, so the output can
    // never acquire a foreign material's attributes. An empty centre adopts the
    // nearest nonzero tap label (ties: smaller unsigned label, then the smaller
    // signed offset), which is the deterministic halo rule of BOTH passes; its
    // only effect is to let an existing surface extend into air, never to create
    // density on its own and never selected by density.
    uint label = s_filter_label[centre];
    if (label != 0u)
        return label;

    uint last = min(radius, uint(dot(extent - 1, axis)));
    for (uint distance = 1u; distance <= last; ++distance) {
        uint negative, positive;
        if (distance <= shared_radius) {
            negative = s_filter_label[centre - distance];
            positive = s_filter_label[centre + distance];
        } else {
            int2 offset = int(distance) * axis;
            negative = particleFilterLabel(texel - offset, extent);
            positive = particleFilterLabel(texel + offset, extent);
        }

        if (negative != 0u || positive != 0u) {
            return negative == 0u ||
                (positive != 0u && particleFieldMaterial(positive) < particleFieldMaterial(negative))
                ? positive : negative;
        }
    }

    return 0u;
}

struct ParticleFilterSum {
    float4 m_base;
    float4 m_normal;
    float3 m_thermal;
    float m_denominator;
    float m_total_weight;
    float m_total_density;
    float m_depth;
    float m_depth_weight;
};

void sumParticleFilterChunk(uint start, uint taps, uint mask, bool liquid, inout ParticleFilterSum sum) {
    for (uint tap = 0u; tap < taps; ++tap) {
        uint neighbour = start + tap;
        float weight = s_filter_weight[tap];
        float4 heat_and_coverage = s_filter_thermal[neighbour];
        sum.m_total_weight += weight;
        sum.m_total_density += weight * heat_and_coverage.a;

        uint label = particleFieldMaterial(s_filter_label[neighbour]);
        if (label != 0u && label != mask)
            continue;

        sum.m_denominator += weight;
        if (label == mask) {
            float4 geometry = s_filter_normal[neighbour];
            if (liquid) {
                // Additive FP16 may overflow on overlap. Bound even +infinity
                // before multiplication (a far tap may have zero weight).
                if (asuint(geometry.r) > asuint(64.0))
                    geometry.r = 64.0;
            }

            sum.m_depth += weight * s_filter_front_depth[neighbour];
            sum.m_depth_weight += weight;
            sum.m_base += weight * s_filter_base[neighbour];
            sum.m_normal += weight * geometry;
            sum.m_thermal += weight * heat_and_coverage.rgb;
        }
    }
}

void particleSurfaceFilterTile(uint3 thread : SV_GroupThreadID, uint3 group : SV_GroupID, bool horizontal) {
    uint radius = g_particle_filter.m_halo;
    uint shared_radius = min(radius, kParticleSurfaceFilterChunk);
    uint taps = 2u * shared_radius + 1u;
    int2 extent = int2(g_particle_filter.m_extent_x, g_particle_filter.m_extent_y);
    int2 origin = int2(group.xy * kParticleSurfaceFilterTile);
    int2 texel = origin + int2(thread.xy);
    int2 axis = horizontal ? int2(1, 0) : int2(0, 1);
    uint lane = thread.y * kParticleSurfaceFilterTile + thread.x;
    uint row = horizontal ? thread.y : thread.x;
    uint column = horizontal ? thread.x : thread.y;

    loadParticleFilterChunk(lane, origin, extent, horizontal, -int(shared_radius), taps);
    uint start = row * (kParticleSurfaceFilterTile + taps - 1u) + column;
    bool inside = all(texel < extent);
    const uint owner = inside ? particleFilterMask(texel, extent, axis, start + shared_radius, shared_radius, radius) : 0u;
    uint mask = particleFieldMaterial(owner);
    bool liquid = mask != 0u && particleMaterialLiquid(g_terrain_visuals[mask]);
    ParticleFilterSum sum = (ParticleFilterSum) 0;
    if (mask != 0u)
        sumParticleFilterChunk(start, taps, mask, liquid, sum);

    for (uint distance = shared_radius + 1u; distance <= radius; distance += kParticleSurfaceFilterChunk) {
        taps = min(radius - distance + 1u, kParticleSurfaceFilterChunk);
        start = row * (kParticleSurfaceFilterTile + taps - 1u) + column;

        // Idle and out-of-raster lanes must also finish reading before a
        // different chunk can overwrite the shared tile.
        GroupMemoryBarrierWithGroupSync();
        loadParticleFilterChunk(lane, origin, extent, horizontal, -int(distance + taps - 1u), taps);
        if (mask != 0u)
            sumParticleFilterChunk(start, taps, mask, liquid, sum);

        GroupMemoryBarrierWithGroupSync();
        loadParticleFilterChunk(lane, origin, extent, horizontal, int(distance), taps);
        if (mask != 0u)
            sumParticleFilterChunk(start, taps, mask, liquid, sum);
    }

    if (!inside)
        return;

    float inverse = sum.m_denominator > 0.0 ? 1.0 / sum.m_denominator : 0.0;
    float4 geometry = sum.m_normal * inverse;
    // Store an exactly representable chord so the RGBA16F UAV store cannot
    // truncate it a second time on an axis that should preserve a flat value.
    if (liquid)
        geometry.r = unpackHalf(packHalf(geometry.r));

    g_particle_filter_target_label[texel] = owner;
    g_particle_filter_target_front_depth[texel] = sum.m_depth_weight > 0.0 ? sum.m_depth / sum.m_depth_weight : 0.0;
    g_particle_filter_target_base[texel] = sum.m_base * inverse;
    g_particle_filter_target_normal[texel] = geometry;
    float density = sum.m_total_weight > 0.0 ? sum.m_total_density / sum.m_total_weight : 0.0;
    g_particle_filter_target_thermal[texel] = float4(sum.m_thermal * inverse, density);
}

// Horizontal: halo along x, accumulation field in, first scratch bundle out.
[shader("compute")][numthreads(16, 16, 1)] void smoothParticleSurfaceHorizontal(
    uint3 thread : SV_GroupThreadID, uint3 group : SV_GroupID) { particleSurfaceFilterTile(thread, group, true); }

// Vertical: halo along y, first scratch bundle in, final field out.
[shader("compute")][numthreads(16, 16, 1)] void smoothParticleSurfaceVertical(
    uint3 thread : SV_GroupThreadID, uint3 group : SV_GroupID) {
    particleSurfaceFilterTile(thread, group, false);
}

// ------------------------------------------------------------------
// depth quotient and geometry
// ------------------------------------------------------------------

// Differentiate the very same bilinear quotient used for Z. The mask is held
// fixed at the sample's material so depth never interpolates through air or a
// foreign surface. Gradients are in raster pixels, +x right and +y down.
bool particleSurfaceDepthQuotient(
    uint4 labels, float4 depths, uint material, float2 fraction, out float z, out float2 gradient) {
    z = 0.0;
    gradient = 0.0;
    if (material == 0u)
        return false;

    float2 inverse = 1.0 - fraction;
    float4 beta = float4(
        inverse.x * inverse.y, fraction.x * inverse.y, inverse.x * fraction.y, fraction.x * fraction.y);
    float4 beta_x = float4(-inverse.y, inverse.y, -fraction.y, fraction.y);
    float4 beta_y = float4(-inverse.x, -fraction.x, inverse.x, fraction.x);
    float3 numerator = 0.0, denominator = 0.0;
    for (uint tap = 0u; tap < 4u; ++tap) {
        if (labels[tap] != material)
            continue;

        float3 weight = float3(beta[tap], beta_x[tap], beta_y[tap]);
        numerator += weight * depths[tap];
        denominator += weight;
    }

    if (!(denominator.x > 0.0))
        return false;

    z = numerator.x / denominator.x;
    gradient = (numerator.yz - z * denominator.yz) / denominator.x;
    return true;
}

bool particleSurfaceDepthPoint(float2 uv, float world_z, float3 eye, out float3 relative) {
    relative = 0.0;
    float3 origin, direction;
    if (!particleSurfaceRay(uv, eye, origin, direction))
        return false;

    float distance = (world_z - eye.z - origin.z) / direction.z;
    if (!(distance >= 0.0) || !isfinite(distance))
        return false;

    relative = origin + distance * direction;
    return all(isfinite(relative));
}

bool particleSurfaceDepthGeometry(
    float2 uv, float2 pixel_uv, float z, float2 gradient, out float3 hit, out float3 normal) {
    hit = 0.0;
    normal = float3(0.0, 0.0, -1.0);

    float3 eye = float3(g_grid_frame.m_camera_world_x, g_grid_frame.m_camera_world_y, g_grid_frame.m_camera_world_z);
    float3 point;
    if (!particleSurfaceDepthPoint(uv, z, eye, point))
        return false;

    hit = float3((eye + point).xy, z);
    float3 along_x, along_y;
    if (particleSurfaceDepthPoint(uv + float2(pixel_uv.x, 0.0), z + gradient.x, eye, along_x) &&
        particleSurfaceDepthPoint(uv + float2(0.0, pixel_uv.y), z + gradient.y, eye, along_y)) {
        float3 facing = cross(along_x - point, along_y - point);
        float length_sq = dot(facing, facing);
        if (length_sq > 0.0 && isfinite(length_sq)) {
            float3 view = g_grid_frame.m_camera_ortho != 0u
                              ? -float3(
                                    g_grid_frame.m_camera_forward_x, g_grid_frame.m_camera_forward_y,
                                    g_grid_frame.m_camera_forward_z)
                              : -point;
            normal = facing * rsqrt(length_sq);
            if (dot(normal, view) < 0.0)
                normal = -normal;
        }
    }

    return true;
}

// Test-only reader of the filtered depth and the quotient geometry. Each
// invocation samples halfway between the four centres of its input quad.
RWStructuredBuffer<float4> g_particle_depth_probe_out;

[shader("compute")][numthreads(1, 1, 1)] void probeParticleSurfaceDepth(uint3 thread : SV_DispatchThreadID) {
    uint width, height;
    g_particle_filter_source_label.GetDimensions(width, height);
    uint4 labels;
    float4 depths;
    int2 cell = int2(thread.xy);
    for (uint tap = 0u; tap < 4u; ++tap) {
        int2 texel = cell + int2(int(tap & 1u), int(tap >> 1u));
        labels[tap] = particleFieldMaterial(g_particle_filter_source_label.Load(int3(texel, 0)));
        depths[tap] = g_particle_filter_source_front_depth.Load(int3(texel, 0));
    }

    float4 result = 0.0;
    float z;
    float2 gradient;
    if (particleSurfaceDepthQuotient(labels, depths, labels.x, float2(0.5), z, gradient)) {
        float3 hit, normal;
        float2 pixel_uv = 1.0 / float2(width, height);
        if (particleSurfaceDepthGeometry((float2(cell) + 1.0) * pixel_uv, pixel_uv, z, gradient, hit, normal)) {
            result = float4(hit.z, normal);
        }
    }

    g_particle_depth_probe_out[thread.y * (width - 1u) + thread.x] = result;
}

// Test-only reader of the actual structured palette layout.
RWStructuredBuffer<uint4> g_palette_probe_out;

[shader("compute")][numthreads(2, 1, 1)] void probeTerrainPaletteABI(uint3 thread : SV_DispatchThreadID) {
    GridVisual visual = g_terrain_visuals[thread.x];
    g_palette_probe_out[2u * thread.x] = uint4(
        visual.m_material_id, visual.m_color_rgba, visual.m_surface_flags, visual.m_transport_model);
    g_palette_probe_out[2u * thread.x + 1u] = uint4(
        visual.m_surface_texture_index, asuint(visual.m_height_scale_m), asuint(visual.m_roughness_reference),
        visual.m_reserved_surface);
}
