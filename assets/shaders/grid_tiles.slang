#include "world_lighting_codec.slang"
// The one particle shape constant set, shared with the prepare cull.
#include "grid_particle_native.slang"
// Screen-space density kernel and composite mathematics. The 1x accumulation
// and sample-rate composite entries near the end of this file consume it; the
// direct entries below are unchanged.
#include "grid_particle_density.slang"

// Grid tile pass: flat tinted or per-cell quads, one instance per visible chunk-sized
// tile. Row-major, row-vector convention: transforms call
// mul(vector, matrix), never mul(matrix, vector). View-projection remains
// view * projection with [0,1] depth, no transpose, no Y flip. Optional immutable
// world radiance and catalog texturing remain content-owned explicit inputs. Catalog sessions use the shared
// rounded quadratic-Bezier contour surface; explicit legacy fixtures keep square cells.
struct BackgroundLayer {
    uint m_texture_index;
    uint m_order;
    uint m_color_rgba;
    float m_repeat_period_m;
    float m_parallax_factor;
    uint m_reserved0;
    uint m_reserved1;
    uint m_reserved2;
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
    float2 m_camera_origin;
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
    float4 m_ambient_irradiance;
};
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
// Uploaded verbatim from engine.math; no separate shader case table.
#include "grid_contour_math.slang"
StructuredBuffer<uint> g_chunk_slots;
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
Texture2D<float4> g_boundary_noise;
// Written before the surface pass; this is never the active color attachment.
Texture2D<float4> g_backdrop;
// Renderer-owned packed 24-byte particle presentation row; the writer is
// PresentationRow in grid_particle_prepare.slang and the CPU twin is
// pP::ParticleGpu in App.Renderer.GridPass.cppm. Position and radius are world
// metres (not cells and not quantised); the material and motion fields are
// packed and the fourth word is the stable-identity UV seed. Every field name
// and offset reflects against the CPU twin.
struct ParticleGpu {
    float2 m_position;                    // 0:  world metres
    float m_radius_m;                     // 8:  metres
    uint m_material_flags_temperature;    // 12: material 12 | class 4 << 12 | binary16 K << 16
    uint m_uv_seed;                       // 16: stable-identity material-UV seed
    half2 m_motion;                       // 20: native cells per solver step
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
    uint m_pad1;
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
    if (any(sample < int2(0)) || any(sample >= int2(4096))) { return 0u; }
    uint2 cell = uint2(sample);
    uint chunk = (cell.y / 128u) * 32u + cell.x / 128u;
    uint index = (cell.y % 128u) * 128u + cell.x % 128u;
    uint packed = g_diagnostic_indices[chunk * 8192u + index / 2u];
    return ((index & 1u) != 0u) ? (packed >> 16u) : (packed & 0xffffu);
}

struct GridVertexOutput {
    float4 position : SV_Position;
    nointerpolation uint material : MATERIAL;
    nointerpolation uint cell_word_base : TEXCOORD1;
    nointerpolation uint flags : TEXCOORD2;
    float2 local_cell : TEXCOORD0;
    float2 fine_position : TEXCOORD3;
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
[shader("vertex")]
GridVertexOutput vertexGridMain(
    uint sv_vertex_id : SV_VertexID,
    uint sv_instance_id : SV_InstanceID) {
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

// Global sample addressing includes diagonal neighbors. Outside samples are
// protected solid and never form a buffer address. Missing inside residency is
// empty during incremental candidate preparation.
uint terrainSample(int2 sample) {
    if (any(sample < int2(0)) || any(sample >= int2(4096))) {
        return g_grid_frame.m_boundary_material_id;
    }
    uint2 cell = uint2(sample);
    uint chunk = (cell.y / 128u) * 32u + cell.x / 128u;
    uint slot = g_chunk_slots[chunk];
    if (slot == 0xffffffffu) {
        return 0u;
    }
    uint index = (cell.y % 128u) * 128u + cell.x % 128u;
    uint packed = g_cell_materials[slot * 8192u + index / 2u];
    return ((index & 1u) != 0u) ? (packed >> 16u) : (packed & 0xffffu);
}

float materialRoundness(uint material) {
    return (g_grid_frame.m_surface_mode & 2u) != 0u ? g_terrain_visuals[material].m_roundness : 1.0;
}

// Two solid labels share one curve, including complementary saddle cases.
// Other junctions use signed-distance partitioning inside the solid union.
bool sharedSolidRoundness(uint materials[4], out float roundness) {
    roundness = 0.0;
    uint first = materials[0];
    uint second = 0u;
    for (uint corner = 0u; corner < 4u; ++corner) {
        uint label = materials[corner];
        if (label == 0u || label == 0xffffu) { return false; }
        if (label == first) { continue; }
        if (second != 0u && label != second) { return false; }
        second = label;
    }
    if (second == 0u) { return false; }
    roundness = contourMeanRoundness(materialRoundness(first), materialRoundness(second));
    return true;
}

// Smooth materials use quintic texel interpolation; sharp materials retain
// angular ramps with broad plateaus. The world-space lattice never follows zoom.
float2 boundaryNoise(float2 position, float period, float roundness,
    float footprint, SamplerState.Handle sampler) {
    float2 texel = position * (64.0 / period) - 0.5;
    float2 fraction = frac(texel);
    float2 angular = saturate(2.0 * fraction - 0.5);
    float2 smooth = fraction * fraction * fraction * (fraction * (6.0 * fraction - 15.0) + 10.0);
    float2 uv = (floor(texel) + lerp(angular, smooth, roundness) + 0.5) / 64.0;
    // Both interpolation profiles have slope at most two. The Frobenius
    // footprint conservatively filters even angular plateaus under minification.
    float lod = clamp(log2(max(128.0 * footprint / period, 1.0)), 0.0, 6.0);
    float lower = floor(lod);
    float blend = smoothstep(0.0, 1.0, frac(lod));
    // The snapped window changes filtering only: both mips sample identical UVs,
    // so zooming cannot slide, rescale or replace the underlying spatial field.
    float2 fine = g_boundary_noise.SampleLevel(sampler, uv, lower).rg;
    float2 coarse = g_boundary_noise.SampleLevel(sampler, uv, min(lower + 1.0, 6.0)).rg;
    return lerp(fine, coarse, blend) * 2.0 - 1.0;
}

// Persistent macro and detail bands add together, rather than morphing between
// spatial octaves as zoom changes. One shared style keeps material sides joined.
float2 boundaryDisplacement(float2 position, float2 pixel_x, float2 pixel_y, SamplerState.Handle sampler) {
    int2 base = int2(floor(position - 0.5));
    float roundness = 0.0;
    float solids = 0.0;
    for (uint corner = 0u; corner < 4u; ++corner) {
        uint label = terrainSample(base + int2(g_contour_points[corner]));
        if (label == 0u || label == 0xffffu) { continue; }
        roundness += materialRoundness(label);
        solids += 1.0;
    }
    roundness = solids > 0.0 ? roundness / solids : 1.0;
    float footprint = max(sqrt(dot(pixel_x, pixel_x) + dot(pixel_y, pixel_y)), 1.0e-6);
    float2 macro = boundaryNoise(position, 512.0, roundness, footprint, sampler);
    float2 detail = boundaryNoise(position, 16.0, roundness, footprint, sampler);
    // Fixed gains preserve displacement at every roundness. Fine detail is
    // 32 times the macro frequency; their combined component bound is 0.086 cells.
    float2 displacement = 0.075 * macro + 0.011 * detail;
    float2 local = frac(position - 0.5);
    float2 envelope = 16.0 * local * local * (1.0 - local) * (1.0 - local);
    // The harmonic mean preserves edge anchoring without multiplying away
    // visible displacement in the interior. Both components still vanish C1
    // on every cell edge, even where neighboring material mixes differ.
    float shared_envelope = 2.0 * envelope.x * envelope.y / (envelope.x + envelope.y + 1.0e-6);
    float fade = 1.0 - smoothstep(0.25, 0.75, footprint);
    return displacement * shared_envelope * fade;
}

float contourPixelSize(float2 normal, float2 pixel_x, float2 pixel_y) {
    return max(length(float2(dot(normal, pixel_x), dot(normal, pixel_y))), 1.0e-6);
}

// A contour endpoint crosses one dual-cell edge. Only the solid on that edge
// contributes roundness, so a remote third label cannot deform this outer arc.
float outerEndpointRoundness(uint materials[4], float2 endpoint) {
    uint corner = endpoint.y == 0.0 ? 0u : endpoint.x == 1.0 ? 1u : endpoint.y == 1.0 ? 2u : 3u;
    uint label = materials[corner];
    if (label == 0u || label == 0xffffu) { label = materials[(corner + 1u) & 3u]; }
    return materialRoundness(label);
}

float outerSegmentRoundness(uint materials[4], uint2 segment) {
    return contourMeanRoundness(outerEndpointRoundness(materials, g_contour_points[segment.x]),
        outerEndpointRoundness(materials, g_contour_points[segment.y]));
}

float occupiedCoverage(uint materials[4], float2 point, float width) {
    uint mask = occupiedMask(materials);
    if (mask == 0u) { return 0.0; }
    if (mask == 15u) { return 1.0; }
    bool connected = occupiedSaddleConnected(materials, mask);
    uint shape_mask = connected ? 15u ^ mask : mask;
    ContourCase shape = g_contour_cases[shape_mask];
    float coverage = 0.0;
    if ((mask == 5u || mask == 10u) && !connected) {
        // Different diagonal solids separated by empty corners remain separate.
        for (uint corner = 0u; corner < 4u; ++corner) {
            if ((mask & (1u << corner)) == 0u) { continue; }
            float2 gradient;
            float score = contourScore(point, 1u << corner, materialRoundness(materials[corner]), false, gradient);
            coverage += saturate(0.5 + score / width);
        }
    } else {
        float2 gradient;
        float roundness = outerSegmentRoundness(materials, shape.m_segments[0]);
        coverage = saturate(0.5 + contourScore(point, shape_mask, roundness, connected, gradient) / width);
    }
    return saturate(coverage);
}

// Point occupancy for the selected MSAA sample. Keep the same authored contour
// and saddle topology; smooth AA ramps are not geometry and must not be summed
// or multiplied into alpha after hardware sample coverage has been selected.
float occupiedPoint(uint materials[4], float2 point) {
    uint mask = occupiedMask(materials);
    if (mask == 0u) { return 0.0; }
    if (mask == 15u) { return 1.0; }
    bool connected = occupiedSaddleConnected(materials, mask);
    uint shape_mask = connected ? 15u ^ mask : mask;
    ContourCase shape = g_contour_cases[shape_mask];

    if ((mask == 5u || mask == 10u) && !connected) {
        for (uint corner = 0u; corner < 4u; ++corner) {
            if ((mask & (1u << corner)) == 0u) { continue; }
            float2 gradient;
            if (contourScore(point, 1u << corner, materialRoundness(materials[corner]), false, gradient) >= 0.0) {
                return 1.0;
            }
        }
        return 0.0;
    }

    float2 gradient;
    float roundness = outerSegmentRoundness(materials, shape.m_segments[0]);
    return contourScore(point, shape_mask, roundness, connected, gradient) >= 0.0 ? 1.0 : 0.0;
}

struct TerrainStencil {
    int2 base;
    uint labels[16];
};

TerrainStencil terrainStencil(float2 position) {
    TerrainStencil stencil;
    stencil.base = int2(floor(position - 0.5));
    // Decoration reaches at most one neighboring dual cell. All its corners
    // and the central contour fit this exact 4x4 fragment-local stencil.
    for (uint y = 0u; y < 4u; ++y) {
        for (uint x = 0u; x < 4u; ++x) {
            stencil.labels[y * 4u + x] = terrainSample(stencil.base + int2(x, y) - 1);
        }
    }
    return stencil;
}

uint stencilSample(TerrainStencil stencil, int2 offset) {
    return stencil.labels[(offset.y + 1) * 4 + offset.x + 1];
}

uint contourMaterial(float2 position, float2 pixel_x, float2 pixel_y, float width, TerrainStencil stencil,
    out float coverage, out int2 winner, out float internal_outline, bool point_sample = false) {
    winner = int2(4096);
    internal_outline = 0.0;
    int2 base = stencil.base;
    float2 point = position - (float2(base) + 0.5);
    uint materials[4];
    float scores[4];
    float2 gradients[4];
    for (uint corner = 0u; corner < 4u; ++corner) {
        materials[corner] = stencilSample(stencil, int2(g_contour_points[corner]));
        scores[corner] = -1.0e30;
        gradients[corner] = float2(0.0);
    }
    // Identical labels have neither a material interface nor partial occupancy.
    // Decoration still examines neighbors: an exterior rim can enter this quad.
    if (materials[0] == materials[1] && materials[0] == materials[2] && materials[0] == materials[3]) {
        uint label = materials[0];
        coverage = label == 0u || label == 0xffffu ? 0.0 : 1.0;
        if (coverage == 0.0) { return 0u; }
        // Nearest-corner diagnostics retain lower-Y, then lower-X ties.
        winner = base + int2(point.x > 0.5 ? 1 : 0, point.y > 0.5 ? 1 : 0);
        return label;
    }
    coverage = point_sample ? occupiedPoint(materials, point) : occupiedCoverage(materials, point, width);
    float interface_roundness;
    bool shared_interface = sharedSolidRoundness(materials, interface_roundness);
    uint visited = 0u;
    uint candidates = 0u;
    uint selected = 0u;
    uint material = 0u;
    float best = -1.0e30;
    for (uint corner = 0u; corner < 4u; ++corner) {
        uint label = materials[corner];
        if (label == 0u || label == 0xffffu || (visited & (1u << corner)) != 0u) { continue; }
        uint mask = materialMask(materials, corner);
        visited |= mask;
        candidates |= 1u << corner;
        bool connected = connectedSaddle(materials, corner, mask);
        uint shape_mask = connected ? 15u ^ mask : mask;
        float roundness = shared_interface ? interface_roundness : materialRoundness(label);
        scores[corner] = contourScore(point, shape_mask, roundness, connected, gradients[corner]);
        if (material != 0u && scores[corner] <= best) { continue; }
        best = scores[corner];
        selected = corner;
        material = label;
    }
    // A single centered two-pixel stroke: one-pixel half-width on either side.
    // Fade still uses its full width, matching the authored outer-rim tuning.
    for (uint corner = 0u; corner < 4u; ++corner) {
        if ((candidates & (1u << corner)) == 0u || corner == selected) { continue; }
        float2 gradient = gradients[selected] - gradients[corner];
        float gradient_length = length(gradient);
        if (gradient_length < 1.0e-6) { continue; }
        float pixel = contourPixelSize(gradient / gradient_length, pixel_x, pixel_y);
        float distance_pixels = (best - scores[corner]) / (gradient_length * pixel);
        float fade = 1.0 - smoothstep(0.2, 0.3, 2.0 * pixel);
        internal_outline = max(internal_outline, fade * (1.0 - smoothstep(0.5, 1.5, distance_pixels)));
    }
    float closest = 1.0e30;
    for (uint corner = 0u; corner < 4u; ++corner) {
        if (materials[corner] != material || material == 0u) { continue; }
        float2 delta = point - g_contour_points[corner];
        float distance = dot(delta, delta);
        int2 coordinate = base + int2(g_contour_points[corner]);
        bool before = coordinate.y < winner.y || (coordinate.y == winner.y && coordinate.x < winner.x);
        if (distance < closest || (distance == closest && before)) {
            closest = distance;
            winner = coordinate;
        }
    }
    return material;
}

// Only occupied-vs-empty curves produce exterior rims and shadows. Internal
// label curves are scores, not decoration geometry, so stitched joins stay clean.
float2 contourDecoration(float2 position, float2 pixel_x, float2 pixel_y, uint material, bool need_shadow,
    TerrainStencil stencil) {
    int2 base = stencil.base;
    float2 local = position - (float2(base) + 0.5);
    float pixel_bound = length(float2(length(pixel_x), length(pixel_y)));
    float pixel_min = sqrt(max(min(dot(pixel_x, pixel_x), dot(pixel_y, pixel_y)) -
        abs(dot(pixel_x, pixel_y)), 0.0));
    bool need_outline = material != 0u && material != 0xffffu && pixel_min < 0.15;
    float radius = max(need_outline ? min(2.5 * pixel_bound, 0.375) : 0.0,
        need_shadow ? min(12.0 * pixel_bound, 1.0) : 0.0);
    if (radius == 0.0) { return float2(0.0); }
    int extent = int(ceil(radius));
    float outline = 0.0;
    float shadow = 0.0;
    for (int y = -extent; y <= extent; ++y) {
        for (int x = -extent; x <= extent; ++x) {
            float2 point = local - float2(x, y);
            float2 box_distance = max(max(-point, point - 1.0), 0.0);
            if (dot(box_distance, box_distance) >= radius * radius) { continue; }
            uint materials[4];
            for (uint corner = 0u; corner < 4u; ++corner) {
                materials[corner] = stencilSample(stencil, int2(x, y) + int2(g_contour_points[corner]));
            }
            uint mask = occupiedMask(materials);
            if (mask == 0u || mask == 15u) { continue; }
            bool connected = occupiedSaddleConnected(materials, mask);
            ContourCase shape = g_contour_cases[connected ? 15u ^ mask : mask];
            for (uint edge = 0u; edge < shape.m_segment_count; ++edge) {
                float2 a = g_contour_points[shape.m_segments[edge].x];
                float2 b = g_contour_points[shape.m_segments[edge].y];
                float roundness = outerSegmentRoundness(materials, shape.m_segments[edge]);
                float2 control = lerp((a + b) * 0.5, float2(0.5), roundness);
                float2 low = min(a, b), high = max(a, b);
                if (a.x != b.x && a.y != b.y) {
                    low = min(low, control); high = max(high, control);
                }
                float2 box = max(max(low - point, point - high), 0.0);
                if (dot(box, box) >= radius * radius) { continue; }
                float2 nearest, normal;
                float distance = roundedSegmentDistance(point, shape.m_segments[edge], roundness, nearest, normal);
                float pixel = contourPixelSize(normal, pixel_x, pixel_y);
                if (need_shadow) {
                    float depth = min(12.0 * pixel, 1.0);
                    shadow = max(shadow, 1.0 - smoothstep(0.0, depth, distance));
                }
                if (need_outline) {
                    float width = 2.0 * pixel;
                    float fade = 1.0 - smoothstep(0.2, 0.3, width);
                    float aa = 0.5 * pixel;
                    outline = max(outline, fade * (1.0 - smoothstep(width - aa, width + aa, distance)));
                }
            }
        }
    }
    return float2(outline, shadow);
}

float3 decorateTerrain(float3 color, float2 decoration) {
    // Exterior rims and centered material borders share a two-pixel total width.
    return lerp(color, float3(0.025), decoration.x);
}

// Terrain and initial matter cover complementary parts of one contour pixel.
float4 compositeMatter(float4 terrain, float4 matter) {
    float alpha = terrain.a + matter.a;
    return alpha > 0.0 ? float4((terrain.rgb * terrain.a + matter.rgb * matter.a) / alpha, alpha) : float4(0.0);
}

float2 backdropUv(float2 screen) {
    float2 extent = max(g_grid_frame.m_viewport.zw, float2(1.0));
    return clamp((screen - g_grid_frame.m_viewport.xy) / extent,
        0.5 / extent, 1.0 - 0.5 / extent);
}

float3 backdropColor(float2 screen, SamplerState.Handle sampler) {
    return g_backdrop.SampleLevel(sampler, backdropUv(screen), 0.0).rgb;
}

float4 decorateSurface(float4 surface, float2 decoration) {
    // A solid boundary has its own opacity, independent of optical opacity.
    // Normalize premultiplied contributions for the pass's straight-alpha blend.
    float rim = saturate(decoration.x);
    float optical = surface.a * (1.0 - rim);
    float alpha = optical + rim;
    float3 color = alpha > 0.0 ? (surface.rgb * optical + float3(0.025) * rim) / alpha : surface.rgb;
    return float4(color, alpha);
}

// ------------------------------------------------------------------
// categorical cell addressing
// ------------------------------------------------------------------

// Native-cell index of the continuous world-plane sample, or 0xffffffff when
// it lies outside the published domain. The resolved word and the committed
// ownership word are both addressed by this same index.
uint resolvedCellIndex(float2 fine_position) {
    int2 cell = int2(floor(fine_position));
    if (any(cell < int2(0)) || any(cell >= int2(int(kResolvedEdge)))) return 0xffffffffu;
    return uint(cell.y) * kResolvedEdge + uint(cell.x);
}

// Role publication first; the winner grid remains the fallback for fixtures
// that have resolved cells but no role buffer.
bool cellIsParticleOwned(uint index) {
    if ((g_grid_frame.m_has_resolved_cells & kGridFrameHasCellRoles) != 0u) return g_cell_role[index] == 2u;
    if ((g_grid_frame.m_has_resolved_cells & kGridFrameHasParticleOwnership) != 0u) {
        return particleOwnsCell(index, g_best_row);
    }
    return false;
}

// The physical inputs a response reads beyond position and attributes: the
// raster position the refraction offset is expressed in, the caller's
// decoration, and the retained pre-render background copy.
struct VisibleSurfaceBackdrop {
    float2 m_screen;
    float2 m_decoration;
    bool m_reuse_background;
    float3 m_unshifted_background;
};

// Current liquid response: the fixed local relief/facing term, bounded palette
// emission and the existing true-position refraction/absorption against the
// retained background copy, then one premultiplication. It has neither CH nor
// canonical-particle thermal input.
float4 liquidSurfaceResponse(GridVisual visual,float2 fine_position,VisibleSurfaceSample sample,
    VisibleSurfaceBackdrop backdrop,SamplerState.Handle sampler,bool premultiplied) {
    float2 world = fine_position * g_grid_frame.m_cell_size_m;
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
    float opacity = sample.m_alpha_reconstructed
        ? (optical_blend ? saturate(sample.m_alpha) : 1.0) : visibleSurfaceAlpha(visual, sample);
    if (g_grid_frame.m_has_background == 0u) {
        float4 surface=decorateSurface(float4(color,opacity),backdrop.m_decoration);
        if (premultiplied) surface.rgb*=surface.a;
        return surface;
    }
    if (opacity >= 1.0) { return decorateSurface(float4(color, 1.0), backdrop.m_decoration); }
    float2 offset_pixels = float2(0.0);
    if (optical_blend && visual.m_ior > 1.0 && visual.m_refraction_depth_m > 0.0 && any(normal.xy != 0.0)) {
        float2 displacement = normal.xy / max(normal.z, 0.25) *
            ((1.0 - 1.0 / visual.m_ior) * visual.m_refraction_depth_m);
        float4 start = mul(float4(world, 0.0, 1.0), g_grid_frame.m_view_projection);
        float4 shifted = mul(float4(world + displacement, 0.0, 1.0), g_grid_frame.m_view_projection);
        if (abs(start.w) > 1.0e-6 && abs(shifted.w) > 1.0e-6) {
            float2 delta_ndc = shifted.xy / shifted.w - start.xy / start.w;
            offset_pixels = delta_ndc * float2(0.5, -0.5) * g_grid_frame.m_viewport.zw;
            offset_pixels *= min(1.0, 8.0 / max(length(offset_pixels), 1.0e-6));
        }
    }
    // The refracted backdrop comes from the background copy (never the scene).
    // Beer-Lambert absorption tints the transmitted light over the fixed optical
    // thickness. This runs unconditionally, including the zero-offset and
    // premultiplied paths, so a flat/IOR<=1 absorbing cell still tints.
    float3 background = backdrop.m_reuse_background && all(offset_pixels == 0.0)
        ? backdrop.m_unshifted_background : backdropColor(backdrop.m_screen + offset_pixels, sampler);
    float3 sigma = float3(visual.m_sigma_r_per_m, visual.m_sigma_g_per_m, visual.m_sigma_b_per_m);
    if (any(sigma > 0.0)) {
        background *= exp(-sigma * visual.m_refraction_depth_m);
    }

    // Blend over the destination (particles already drawn) with the material
    // opacity, never a full replace: the refracted backdrop folds into the
    // transmitted (1-opacity) term while the destination keeps its particles.
    float4 surface = decorateSurface(float4(lerp(background, color, opacity), opacity), backdrop.m_decoration);
    if (premultiplied) surface.rgb *= surface.a;
    return surface;
}

VisibleSurfaceSample liquidSurfaceSample(uint material, float2 fine_position, float2 gradient_x,
    float2 gradient_y, StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures,
    SamplerState.Handle sampler) {
    GridVisual visual = g_terrain_visuals[min(material, 65535u)];
    VisibleUvContext context = worldUvContext(
        fine_position * g_grid_frame.m_cell_size_m, gradient_x, gradient_y, visual.m_texture_period_m);
    return liquidSurfaceSampleAt(visual, context, textures, sampler);
}

float4 materialSurface(uint material, float2 fine_position, float2 gradient_x,
    float2 gradient_y, float2 screen, float2 decoration, bool reuse_background, float3 unshifted_background,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures, SamplerState.Handle sampler, float2 receiver_position, bool moving_surface=false, bool premultiplied=false) {
    VisibleSurfaceSample sample = liquidSurfaceSample(
        material, fine_position, gradient_x, gradient_y, textures, sampler);
    VisibleSurfaceBackdrop backdrop = {screen, decoration, reuse_background, unshifted_background};
    return liquidSurfaceResponse(
        g_terrain_visuals[min(material, 65535u)], fine_position, sample, backdrop, sampler, premultiplied);
}

float4 shadeGridReactive(
    GridVertexOutput input,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    SamplerState.Handle g_sampler, bool point_sample, uint raster_sample, out float reactive_coverage) {
    reactive_coverage = 0;
    // Only the probe address is stochastic: this integer raster pixel and the
    // fragment's actual raster sample form the pilot key's spatial inputs, while
    // the receiver position and every other shading input stay deterministic.
    const int2 raster_pixel = int2(floor(input.position.xy));
    const uint sampling = g_grid_frame.m_reserved_sampling0;
    float2 world_pixel_x = ddx(input.fine_position);
    float2 world_pixel_y = ddy(input.fine_position);
    uint diagnostic_mode = g_grid_frame.m_surface_mode >> 2u;
    if (diagnostic_mode != 0u) reactive_coverage = 1;

    // ------------------------------------------------------------------
    // categorical resolved-cell path
    // ------------------------------------------------------------------
    // Each raster sample reconstructs its own continuous world-plane position
    // and selects exactly one native packed cell. This runs before the retired
    // contour/material selection so MSAA4 does not pay for work it discards.
    if (g_grid_frame.m_has_resolved_cells != 0u && diagnostic_mode == 0u) {
        uint resolved_index = resolvedCellIndex(input.fine_position);
        uint resolved = resolved_index == 0xffffffffu ? 0u : g_resolved_cells[resolved_index];
        uint resolved_material = unpackCellMaterial(resolved);
        if (resolved_material == 0u) discard;

        // Base retirement (plan §3): a native cell the committed projection
        // assigned to a particle presents only that particle union, never the
        // categorical cell fill at the winner's material. Ownership is the
        // committed winner grid of the same cell, never the resolved material,
        // so terrain-owned cells (including terrain sharing a dug particle's
        // material id) and empty cells are unchanged. This covers both the
        // opaque and the optical terrain pass below, which share this branch.
        // The bit is clear when no committed ownership grid is bound (a fixture
        // publication with no particle attempt), which keeps that surface.
        if ((g_grid_frame.m_has_resolved_cells & (kGridFrameHasParticleOwnership | kGridFrameHasCellRoles)) != 0u &&
            cellIsParticleOwned(resolved_index)) {
            discard;
        }

        GridVisual active = g_terrain_visuals[min(resolved_material, 65535u)];
        if (active.m_material_id != resolved_material) discard;
        const bool active_optical = (active.m_surface_flags & kSurfaceOpticalBlend) != 0u;
        if ((g_grid_pass.pass == 1u && active_optical) || (g_grid_pass.pass == 2u && !active_optical)) {
            discard;
        }

        if (active_optical) reactive_coverage = 1;
        float2 terrain_x = terrainWorldGradient(
            world_pixel_x, g_grid_frame.m_cell_size_m, g_grid_frame.m_material_gradient_scale_x);
        float2 terrain_y = terrainWorldGradient(
            world_pixel_y, g_grid_frame.m_cell_size_m, g_grid_frame.m_material_gradient_scale_y);
        const float cell_size_m = g_grid_frame.m_cell_size_m;
        const bool orthographic = g_grid_frame.m_camera_ortho != 0u;
        const float3 camera_origin = float3(
            g_grid_frame.m_camera_world_x, g_grid_frame.m_camera_world_y, g_grid_frame.m_camera_world_z);
        const float3 camera_forward = float3(
            g_grid_frame.m_camera_forward_x, g_grid_frame.m_camera_forward_y, g_grid_frame.m_camera_forward_z);
        const float3 view = surfaceToCamera(input.fine_position, cell_size_m, camera_origin, camera_forward, orthographic);
        const VisibleUvContext context = worldUvContext(
            input.fine_position * cell_size_m, terrain_x, terrain_y, active.m_texture_period_m);
        const CH coefficients = sampleFineCH(input.fine_position, sampling, raster_pixel, raster_sample);
        return categoricalMaterialSurface(
            active, resolved_material, resolved, context, view, cell_size_m, orthographic,
            g_grid_frame.m_ambient_irradiance.rgb, coefficients, g_textures, g_sampler, point_sample);
    }

    // ------------------------------------------------------------------
    // retained cold-start, test-fixture and authoring-preview path
    // ------------------------------------------------------------------
    // All rendered 1024 production worlds publish resolved cells and take the
    // categorical path above. This contour path remains for explicit
    // test-fixture grids with no lighting publication, the first-publication
    // window before the lighting owner has bound cells, and a publication
    // failure that keeps the last valid categorical field unavailable. The same
    // diagnostic branch serves world-generation authoring previews
    // (material/biome/temperature/initial matter). It is not a flat/ambient
    // substitute for a supported rendered world. Task 19 owns the final
    // acceptance decision on whether this fallback can be removed; retained
    // lighting inspection no longer uses it.
    float2 gradient_x = clamp(world_pixel_x * g_grid_frame.m_cell_size_m, -2048.0, 2048.0);
    float2 gradient_y = clamp(world_pixel_y * g_grid_frame.m_cell_size_m, -2048.0, 2048.0);
    float2 contour_position = input.fine_position;
    if ((g_grid_frame.m_surface_mode & 3u) == 3u) {
        contour_position += boundaryDisplacement(input.fine_position, world_pixel_x, world_pixel_y, g_sampler);
    }
    // Evaluate derivatives before coverage branches/discards so neighboring
    // helper invocations still provide a defined edge width.
    float2 pixel_x = ddx(contour_position);
    float2 pixel_y = ddy(contour_position);
    float width = clamp(length(fwidth(contour_position)), 1.0e-6, 1.0);
    uint material = input.material;
    float coverage = 1.0;
    float internal_outline = 0.0;
    int2 sample = int2(floor(input.fine_position));
    TerrainStencil stencil = {};
    if (diagnostic_mode == 2u) {
        uint index = diagnosticIndex(sample);
        if (index == 0u) { discard; }
        return diagnosticTint(g_diagnostic_colors[index].m_color_rgba, 1.0);
    }
    if ((input.flags & 1u) != 0u) {
        if ((g_grid_frame.m_surface_mode & 1u) != 0u) {
            stencil = terrainStencil(contour_position);
            material = contourMaterial(contour_position, pixel_x, pixel_y, width, stencil, coverage, sample,
                internal_outline, point_sample);
        } else {
            // Rasterized quad edges may land exactly at 128 after interpolation;
            // clamp them into the final cell rather than reading the next chunk.
            uint2 cell = uint2(clamp(input.local_cell, float2(0.0), float2(127.999)));
            uint index = cell.y * 128u + cell.x;
            uint packed = g_cell_materials[input.cell_word_base + index / 2u];
            material = ((index & 1u) != 0u) ? (packed >> 16u) : (packed & 0xffffu);
            if (material == 0xffffu || material == 0u) {
                discard;
            }
        }
    }

    // The pilot's centre mask uses this actual displaced material selector,
    // before texturing/lighting. It does not infer occupancy from scene depth.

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
        if (coverage == 0.0 || material == 0u || material >= 0xffffu) { discard; }
        uint index = diagnostic_mode == 1u ? material : diagnosticIndex(sample);
        float4 diagnostic=diagnosticTint(g_diagnostic_colors[index].m_color_rgba,coverage);
        if (point_sample) diagnostic.rgb*=diagnostic.a;
        return diagnostic;
    }

    // Lit empty samples cannot consume either decoration component: the exterior
    // shadow is suppressed below, and no terrain surface receives an outline.
    bool consumes_decoration = coverage > 0.0 && material != 0u && material < 0xffffu;
    float2 decoration = consumes_decoration && (input.flags & 1u) != 0u && (g_grid_frame.m_surface_mode & 1u) != 0u ?
        contourDecoration(contour_position, pixel_x, pixel_y, material, coverage < 1.0, stencil) : float2(0.0);
    decoration.x = max(decoration.x, internal_outline);

    // Preserve contributor provenance before static decoration shares this accumulator.
    bool reactive_matter = matter.a > 0.0;

    // Shadow lives entirely on the non-solid side. Its coverage complements the
    // terrain AA and composites over matter before the final background blend.
    float shadow = 0.45 * decoration.y;
    matter = compositeMatter(float4(float3(0.015), shadow * (1.0 - coverage)),
        float4(matter.rgb, matter.a * (1.0 - shadow)));
    if (coverage == 0.0 || material == 0u || material >= 0xffffu) {
        if (matter.a > 0.0) {
            if (reactive_matter) reactive_coverage = 1;
            if (point_sample) matter.rgb*=matter.a;
            return matter;
        }
        discard;
    }
    if ((g_grid_frame.m_surface_mode & 2u) == 0u) {
        float4 flat=compositeMatter(float4(decorateTerrain(gridTint(material),decoration),coverage),matter);
        if (point_sample) flat.rgb*=flat.a;
        return flat;
    }
    if (material == 0u || material >= 0xffffu) {
        discard;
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
    // Classify the ACTUAL selected contour before optical opacity/emission.
    if ((visual.m_surface_flags & kSurfaceOpticalBlend) != 0u || coverage != 1.0 || reactive_matter)
        reactive_coverage = 1;

    float4 surface=materialSurface(material,input.fine_position,gradient_x,gradient_y,
        input.position.xy,decoration,false,float3(0),g_textures,g_sampler,contour_position,false,point_sample);
    if (point_sample) {
        float alpha=surface.a*coverage;
        return float4(surface.rgb*coverage+matter.rgb*matter.a*(1-alpha),alpha+matter.a*(1-alpha));
    }
    return compositeMatter(float4(surface.rgb, surface.a * coverage), matter);
}

float4 shadeGrid(GridVertexOutput input,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    SamplerState.Handle g_sampler, bool point_sample, uint raster_sample) {
    float unused_reactive;
    return shadeGridReactive(input,g_textures,g_sampler,point_sample,raster_sample,unused_reactive);
}

struct GridReactiveOutput {
    float4 color : SV_Target0;
    float reactive : SV_Target1;
};

[shader("fragment")]
float4 fragmentGridMain(GridVertexOutput input,
    uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    uniform SamplerState.Handle g_sampler) : SV_Target {
    return shadeGrid(input, g_textures, g_sampler, false, 0u);
}

// This separate entry is selected by owned spatial policy, never sample count
// alone (legacy temporal also renders 4x). SampleId forces per-sample invocation;
// explicit interpolation evaluates the actual plane, including perspective.
[shader("fragment")]
float4 fragmentGridSpatial(GridVertexOutput input, uint sample_index : SV_SampleIndex,
    uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    uniform SamplerState.Handle g_sampler) : SV_Target {
    float2 fine = EvaluateAttributeAtSample(input.fine_position, sample_index);
    float2 local = EvaluateAttributeAtSample(input.local_cell, sample_index);
    static const float2 positions[4] = {
        float2(0.375, 0.125), float2(0.875, 0.375), float2(0.125, 0.625), float2(0.625, 0.875)};

    input.fine_position = fine;
    input.local_cell = local;
    input.position.xy = floor(input.position.xy) + positions[sample_index];
    return shadeGrid(input, g_textures, g_sampler, true, sample_index);
}

[shader("fragment")]
GridReactiveOutput fragmentGridReactive(GridVertexOutput input, uint sample_index : SV_SampleIndex,
    uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    uniform SamplerState.Handle g_sampler) {
    float2 fine = EvaluateAttributeAtSample(input.fine_position, sample_index);
    float2 local = EvaluateAttributeAtSample(input.local_cell, sample_index);
    static const float2 positions[4] = {
        float2(0.375, 0.125), float2(0.875, 0.375), float2(0.125, 0.625), float2(0.625, 0.875)};

    input.fine_position = fine;
    input.local_cell = local;
    input.position.xy = floor(input.position.xy) + positions[sample_index];
    GridReactiveOutput output;
    output.color=shadeGridReactive(input,g_textures,g_sampler,true,sample_index,output.reactive);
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
    uint base=3u*(row>>1u)+(row&1u);
    uint2 words=uint2(g_particle_conic[base],g_particle_conic[base+1u]);
    if ((row&1u)==0u) return particleConicMetric(words.x&0xffffu,words.x>>16u,words.y&0xffffu);
    return particleConicMetric(words.x>>16u,words.y&0xffffu,words.y>>16u);
}

struct ParticleVertexOutput {
    float4 position:SV_Position;
    float2 fine_position:TEXCOORD0;
    float2 uv:TEXCOORD1;
    nointerpolation uint material:TEXCOORD2;
    // Stable-identity material-UV seed from the row and the particle-centred world
    // offset of this vertex. They carry the seeded sampling context of the
    // particle's own texture patch; the frame is translated with the particle,
    // not rotated or stretched by the conic, so neither follows the draw class.
    // A sample-rate entry must evaluate local_m at the sample exactly as it does
    // fine_position and uv, never reuse the pixel-centre value.
    nointerpolation uint uv_seed:TEXCOORD9;
    float2 local_m:TEXCOORD10;
    // Canonical packCell word rebuilt from the row: material | temperature << 16.
    nointerpolation uint canonical:TEXCOORD4;

    // World-plane conic scaled by 1/R², with the unscaled determinant root
    // in w for weight normalization. The solid SDF uses its square root.
    nointerpolation float4 conic:TEXCOORD11;
    nointerpolation float3 shape:TEXCOORD12;
    nointerpolation uint solid:TEXCOORD13;
    nointerpolation float4 sphere:TEXCOORD15;
};

// Surface entries share one padded conic quad. The marker can widen it at far
// zoom, while the direct gas entry always uses its original mask quad.
ParticleVertexOutput particleVertexCommon(uint vertex,uint instance,bool surface,float pad,
    float minimum_extent,bool sphere_bounds=false) {
    static const float2 corners[6]={float2(-1,-1),float2(1,-1),float2(1,1),
        float2(-1,-1),float2(1,1),float2(-1,1)};
    ParticleGpu particle=g_particles[instance];
    ParticleVertexOutput output=(ParticleVertexOutput)0;
    // The row does not keep the canonical packCell word: material (12 bits),
    // class flags (4 bits) and the binary16 temperature share one word, so
    // shading reconstructs canonical = material | (temperature << 16). Alpha is
    // not stored either; the material's own alpha supplies opacity.
    uint material=particle.m_material_flags_temperature&kParticleMaterialMask;
    uint class_bits=(particle.m_material_flags_temperature>>12u)&0xfu;
    bool is_gas=(class_bits&kParticleClassGas)!=0u;

    if (is_gas==surface||(!surface&&g_grid_pass.particle_class!=kParticleDrawGas)) {
        output.position=float4(2.0,2.0,2.0,1.0);
        return output;
    }

    // The quad follows the camera axes; its conic remains world-locked.
    float3 right=normalize(mul(float4(1,0,0,0),g_grid_frame.m_inverse_view_projection).xyz);
    float3 up=normalize(mul(float4(0,1,0,0),g_grid_frame.m_inverse_view_projection).xyz);

    float4 conic=float4(1.0,0.0,1.0,1.0);
    float conic_support=1.0;
    if (surface) {
        GridVisual visual=particleRoleVisual(g_terrain_visuals[min(material,65535u)]);
        bool invisible=(visual.m_surface_flags&kSurfaceOpticalBlend)!=0u &&
            (visual.m_opacity==0.0 || (visual.m_color_rgba&255u)==0u);
        if (visual.m_material_id!=material || invisible) {
            output.position=float4(2.0,2.0,2.0,1.0);
            return output;
        }

        ParticleConicMetric metric=particleConic(instance);
        float support_radius=particle.m_radius_m*kParticleSurfaceRadiusScale;
        float inverse_area=1.0/(support_radius*support_radius);
        conic=float4(metric.m_a*inverse_area,metric.m_b*inverse_area,metric.m_c*inverse_area,
            metric.m_sqrt_determinant);
        conic_support=metric.m_support;
        output.solid=particleMaterialLiquid(visual) ? 0u : 1u;
        if (output.solid!=0u) output.shape=particleConicShape(conic.xyz);
    }

    // Pad the field for quadrature intersections, and the gas quad for the mask
    // texture's transparent border. A solid's rounded-square diagonal reaches
    // kParticleRoundedSquareSupport * R, so its quad needs that much more room
    // than the liquid disk; otherwise the square's corners clip at the quad edge.
    float support_extent=particle.m_radius_m*(kParticleSurfaceRadiusScale*conic_support);
    if (surface&&output.solid!=0u) support_extent*=kParticleRoundedSquareSupport;
    float extent=surface ? support_extent+pad : particle.m_radius_m*(64.0/62.0);
    extent=max(extent,minimum_extent);
    float layer=surface ? 0.5*g_particle_surface.m_slab_thickness : 0.0;
    float3 centre=float3(particle.m_position,layer);
    float sphere_radius=min(particle.m_radius_m,layer);
    if (sphere_bounds&&output.solid==0u&&g_grid_frame.m_camera_ortho==0u) {
        // Project the sphere's camera-space AABB onto the centre billboard.
        // The near face supplies the smallest denominator for either side.
        float3 relative=centre-float3(g_grid_frame.m_camera_world_x,g_grid_frame.m_camera_world_y,
            g_grid_frame.m_camera_world_z);
        float view_z=mul(float4(centre,1.0),g_grid_frame.m_view_projection).w;
        if (view_z>sphere_radius) {
            float side=max(abs(dot(relative,right)),abs(dot(relative,up)));
            extent=max(extent,sphere_radius*(view_z+side)/(view_z-sphere_radius));
        }
    }

    float3 offset=(right*corners[vertex].x+up*corners[vertex].y)*extent;
    float3 world=centre+offset;
    output.position=mul(float4(world,1),g_grid_frame.m_view_projection);
    output.fine_position=world.xy/g_grid_frame.m_cell_size_m;
    output.uv=corners[vertex]*0.5+0.5;
    output.material=material;
    output.uv_seed=particle.m_uv_seed;
    output.local_m=surface ? offset.xy : world.xy-particle.m_position;
    output.canonical=material|(particle.m_material_flags_temperature&0xffff0000u);
    output.conic=conic;
    output.sphere=float4(centre,sphere_radius);
    return output;
}

StructuredBuffer<uint> g_particle_ids;

// The gas entries (standard, reactive and spatial) all read the
// clip position, the native-cell offset, the material word, the seeded texture
// context and the quad-local offset, and nothing else. Their shared vertex entry
// therefore declares only those: every output of the stage interface is consumed
// by the fragment, so no write is discarded and the unwritten fields cost no
// interpolation. The quad itself is still the one shared expansion.
struct ParticleDirectVertexOutput {
    float4 position:SV_Position;
    float2 fine_position:TEXCOORD0;
    float2 uv:TEXCOORD1;
    nointerpolation uint material:TEXCOORD2;
    nointerpolation uint uv_seed:TEXCOORD3;
    float2 local_m:TEXCOORD4;
};

ParticleDirectVertexOutput particleVertex(uint vertex,uint instance) {
    ParticleVertexOutput expanded=particleVertexCommon(vertex,instance,false,0.0,0.0);
    ParticleDirectVertexOutput output;
    output.position=expanded.position;
    output.fine_position=expanded.fine_position;
    output.uv=expanded.uv;
    output.material=expanded.material;
    output.uv_seed=expanded.uv_seed;
    output.local_m=expanded.local_m;
    return output;
}

[shader("vertex")]
ParticleDirectVertexOutput vertexParticleIndirectMain(uint vertex:SV_VertexID,uint instance:SV_InstanceID) {
    return particleVertex(vertex,g_particle_ids[instance]);
}

// ------------------------------------------------------------------
// direct gas element shading
// ------------------------------------------------------------------

float4 shadeParticleReactive(ParticleDirectVertexOutput input,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    SamplerState.Handle g_sampler,bool point_sample,out float geometric_support) {
    geometric_support=0;
    // Coherent derivatives first (design §4.2): the element albedo/gradients below
    // are evaluated before the mask/terrain discards that follow.
    float2 local_gradient_x=ddx(input.local_m),local_gradient_y=ddy(input.local_m);

    // D9: the material id is the shading key and is never substituted. A row
    // whose id the palette does not carry discards here instead of reading the
    // empty entry 0; the host counts rejected materials once per publication.
    GridVisual visual = g_terrain_visuals[input.material];
    if (visual.m_material_id != input.material) discard;

    // Actual alpha texture, with filtered mip levels. No analytic circle mask.
    float alpha=g_particle_mask.Sample(g_particle_mask_sampler,input.uv).a;
    if (alpha==0) discard;

    float materialAlpha=float(visual.m_color_rgba&255u)/255.0;
    // The tint is the row's own palette element, the same authored RGBA8 word the
    // packer derived its tint from: the row's fourth word now carries the UV seed,
    // so this decodes the palette bytes directly. Alpha is not part of it; the
    // palette alpha above is the separate opacity factor.
    float3 tint=particleTint(visual.m_color_rgba);
    // The element's own albedo and alpha, sampled in the particle-attached seeded
    // frame (design §2.7). Gas keeps its mask UV above and gains no normal, no
    // emission and no density field; the palette tint still multiplies it, so an
    // untextured element's neutral albedo reproduces the previous tint-only color
    // up to the seeded patch.
    float period = visual.m_texture_period_m;
    float4 element = float4(1.0);
    if (period > 0.0 && isfinite(period)) {
        element = visibleElementAlbedo(visual,
            particleUvContext(input.uv_seed,input.local_m,local_gradient_x,local_gradient_y,period),
            g_textures,g_sampler);
    }

    float opacity=alpha*materialAlpha*element.a*visual.m_opacity;
    if (!(opacity>kParticleCoverageFloor)) discard;

    // The scene D32 tests the gas quad at the slab-front plane. A surviving gas
    // sample only blends its own albedo lit by the committed angular mean.
    geometric_support=1;
    float3 lighting=float3(0.0);
    if ((g_grid_frame.m_has_resolved_cells&kGridFrameHasParticleSurfaceFineCH)!=0u) {
        lighting=angularMean(g_fine_ch_dc,input.fine_position);
    }

    float3 color=tint*element.rgb*lighting;
    return float4(point_sample?color*opacity:color,opacity);
}

float4 shadeParticle(ParticleDirectVertexOutput input,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    SamplerState.Handle g_sampler,bool point_sample) {
    float unused_reactive;
    return shadeParticleReactive(input,g_textures,g_sampler,point_sample,unused_reactive);
}

[shader("fragment")]
float4 fragmentParticleMain(ParticleDirectVertexOutput input,
    uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    uniform SamplerState.Handle g_sampler):SV_Target {
    return shadeParticle(input,g_textures,g_sampler,false);
}

[shader("fragment")]
float4 fragmentParticleSpatial(ParticleDirectVertexOutput input,uint index:SV_SampleIndex,
    uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    uniform SamplerState.Handle g_sampler):SV_Target {
    // Evaluate the entry's actual varyings before mutating either member.
    float2 fine = EvaluateAttributeAtSample(input.fine_position, index);
    float2 uv = EvaluateAttributeAtSample(input.uv, index);
    static const float2 positions[4] = {
        float2(0.375, 0.125), float2(0.875, 0.375), float2(0.125, 0.625), float2(0.625, 0.875)};

    input.fine_position = fine;
    input.uv = uv;
    input.position.xy = floor(input.position.xy) + positions[index];
    return shadeParticle(input,g_textures,g_sampler,true);
}

[shader("fragment")]
GridReactiveOutput fragmentParticleReactive(ParticleDirectVertexOutput input,uint index:SV_SampleIndex,
    uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    uniform SamplerState.Handle g_sampler){
    // Evaluate the entry's actual varyings before mutating either member.
    float2 fine = EvaluateAttributeAtSample(input.fine_position, index);
    float2 uv = EvaluateAttributeAtSample(input.uv, index);
    static const float2 positions[4] = {
        float2(0.375, 0.125), float2(0.875, 0.375), float2(0.125, 0.625), float2(0.625, 0.875)};

    input.fine_position = fine;
    input.uv = uv;
    input.position.xy = floor(input.position.xy) + positions[index];
    GridReactiveOutput output;
    output.color=shadeParticleReactive(input,g_textures,g_sampler,true,output.reactive);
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
bool terrainOccludesParticle(uint resolved_material, uint terrain_material_id, bool terrain_optical,
    uint best_row) {
    return resolved_material!=0u && best_row==0xffffffffu &&
        terrain_material_id==resolved_material && !terrain_optical;
}

// ------------------------------------------------------------------
// screen-space particle surface: marker, label selection, attributes, composite
// ------------------------------------------------------------------
// One reconstruction method for the admitted phases (rev. 4 section 9, rev. 5
// radius, rev. 7 world-space smoothing, rev. 8 presence marker). Per rendered
// frame and phase bundle:
//
//   1. marker            M = RGBA16Unorm nearest liquid centre (pixel offset from
//                        the texel centre) + its material, Z = nearest pixel
//                        distance. Blend off, strict Less, depth writes, one
//                        candidate quad of 1.7071 raster samples per admitted row.
//   2. label selection   L = R32Uint material (low) and half linear world Z
//                        (high), D32Float = nearest projected physical depth.
//   3. accumulation      Q = (sum w*base.rgb, sum w) and
//                        G = (sum w*unit normal.xyz, sum w*alpha) for solids;
//                        G = (sum chord/slab_thickness, 0, 0, sum w*alpha) for liquids.
//                        One/One/Add on every channel, no depth attachment,
//                        attributes mask foreign labels; total density does not.
//   4. smoothing         two separable tiled label-masked Gaussian passes,
//                        sigma = 0.15 world cell, +/-3 sigma, horizontal into
//                        one scratch L/Q/G bundle and vertical into the next.
//   5. composite         categorical four-tap reconstruction of the FILTERED
//                        L/Q/G, a BINARY occupancy decision per scene sample
//                        (D > theta), one deferred response evaluation per
//                        occupied sample, and the union C = max(B, F) that keeps
//                        a particle visible where the density field cannot
//                        resolve it.
//
// The kernel, quadrature and occupancy mathematics live in
// grid_particle_density.slang. There is no temporal history, no blur of lit
// colour and no hardware resolve before the reconstruction; D is a linear HDR
// scalar and the attributes are linear reflectance/normal sums throughout. The
// silhouette is antialiased by the four scene samples alone: the composite writes
// one binary decision per sample and the reconstruction pass reads those samples
// individually, so no per-sample coverage ramp pre-filters the edge.

// One texel per guarded raster pixel. All categorical reads use the low half;
// the high half stores binary16 world Z in metres for liquid labels only.
Texture2D<uint> g_particle_label;
Texture2D<float4> g_particle_base;
Texture2D<float4> g_particle_normal;
Texture2D<float4> g_particle_thermal;
// The minimum-presence winner record of the current frame's marker pass, one
// texel per raster pixel: .xy is the nearest liquid particle's screen-space
// centre as an offset from THIS texel's centre in pixels (unorm, +/-4 px), .z is
// that particle's palette material id (unorm /65535) and .w is its energy. A zero
// material is the empty record. The composite completes the distance with its own
// sample position, so the marker is never a stored coverage value.
Texture2D<float4> g_particle_marker;

uint particleSurfaceMaterial(uint word) {
    return word&0xffffu;
}

float particleSurfaceWorldZ(uint word) {
    return f16tof32(word>>16u);
}

uint particleSurfaceDepthWord(uint material,float world_z) {
    return material|(packHalf(world_z)<<16u);
}

// ------------------------------------------------------------------
// minimum-presence marker selection
// ------------------------------------------------------------------

// One candidate quad of kParticleMarkerQuadRadius (1.7071) raster samples per
// admitted liquid row, over the same prepared instances and indirect arguments the
// splat passes use. The geometry is the shared splat quad with the marker's own
// screen-space floor, because the reconstruction support is narrower than a pixel
// as soon as the field can no longer resolve the row: a candidate must exist even
// where no density texel does.

// The marker fragment reads the centre offset, the material word and the
// reference radius, so its vertex entry declares exactly those and SV_Position.
// Every declared output is consumed: the stage interface carries no attribute the
// fragment would discard. The geometry is still the one shared expansion.
struct ParticleSurfaceMarkerVertexOutput {
    float4 position:SV_Position;
    nointerpolation uint material:TEXCOORD0;
    float2 local_m:TEXCOORD1;
    nointerpolation float radius_m:TEXCOORD2;
};

[shader("vertex")]
ParticleSurfaceMarkerVertexOutput vertexParticleSurfaceMarker(uint vertex:SV_VertexID,uint instance:SV_InstanceID) {
    ParticleVertexOutput expanded=particleVertexCommon(vertex,g_particle_ids[instance],true,g_particle_surface.m_pixel_world,
        kParticleMarkerQuadRadius*g_particle_surface.m_pixel_world);
    ParticleSurfaceMarkerVertexOutput output;
    output.position=expanded.position;
    output.material=expanded.material;
    output.local_m=expanded.local_m;
    output.radius_m=g_particles[g_particle_ids[instance]].m_radius_m;
    return output;
}

struct ParticleSurfaceMarkerOutput {
    float4 m_record:SV_Target0;
    // The nearest candidate wins, exactly like the label selection: the synthetic
    // distance is the pixel distance to the particle centre, scaled by 1/4 so
    // every in-quad distance stays strictly below the 1.0 clear value. An exact
    // tie keeps the first stable instance the rasteriser delivers.
    float m_depth:SV_Depth;
};

// One fragment per raster texel. It always writes the record: unlike the label
// selection there is no eligibility test, because the marker's whole purpose is
// the row whose quadrature points are all outside the texel. The later
// composite tests the marker against the same scene D32 as a body sample.
// The marker never influences the label or the density.
[shader("fragment")]
ParticleSurfaceMarkerOutput fragmentParticleSurfaceMarker(ParticleSurfaceMarkerVertexOutput input) {
    ParticleSurfaceMarkerOutput output;
    output.m_record=float4(0.0);
    output.m_depth=1.0;

    // The particle centre is the quad point whose local_m is zero. local_m is
    // affine in the raster position over one candidate quad, so the two screen
    // derivatives invert to the pixel offset of the centre from this fragment:
    // local_m = [ddx(local_m) ddy(local_m)] * offset_px. The projection is a
    // homography, so this is the exact first-order offset at this pixel and the
    // same interpolation the splat fragment already differentiates.
    float2 local_x=ddx(input.local_m);
    float2 local_y=ddy(input.local_m);
    float determinant=local_x.x*local_y.y-local_x.y*local_y.x;
    if (!(abs(determinant)>0.0)) discard;

    float2 offset=float2(local_y.y*input.local_m.x-local_y.x*input.local_m.y,
        local_x.x*input.local_m.y-local_x.y*input.local_m.x)/determinant;
    float distance_px=length(offset);
    // Only a pixel whose CENTRE is inside the candidate radius can hold a sample
    // with positive coverage, so nothing farther is recorded. That also keeps the
    // unorm offset inside its +/-4-pixel range when the density support quad is the
    // larger of the two.
    if (!(distance_px<=kParticleMarkerQuadRadius)) discard;

    // The record's fourth channel is this sample's ENERGY, not a free slot: the dot
    // exists so a row the field cannot resolve keeps a mark, but presence is not
    // radiance. The row's reference area is projected through this fragment's own
    // world-per-raster Jacobian - the determinant that already inverts to the
    // centre offset above - and converted to content pixels, so the factor follows
    // the camera exactly and no per-draw pixel scale is involved. The size of the
    // record does not change and no coverage is stored: the composite still
    // recomputes F from the decoded centre distance.
    float reference_area_content_px2=particleMarkerReferenceAreaContentPx2(input.radius_m,abs(determinant));
    float energy=particleMarkerEnergy(reference_area_content_px2);
    output.m_record=float4(particleMarkerEncodeCentre(offset),particleMarkerEncodeMaterial(input.material),energy);
    output.m_depth=min(distance_px*0.25,kParticleDensityDepthCeiling);
    return output;
}

// ------------------------------------------------------------------
// physical label selection
// ------------------------------------------------------------------

// Unproject the sample, independently of proxy vertex snapping. The origin and
// direction are eye-relative so the sphere solve never squares world positions.
bool particleSurfaceRay(float2 uv,float3 eye,out float3 origin,out float3 direction) {
    origin=0.0;
    direction=0.0;
    float2 ndc=uv*float2(2.0,-2.0)+float2(-1.0,1.0);
    float4 near_h=mul(float4(ndc,0.0,1.0),g_grid_frame.m_inverse_view_projection);
    if (!all(isfinite(near_h))||!(near_h.w>0.0)) return false;

    float3 near_relative=(near_h.xyz-eye*near_h.w)/near_h.w;
    if (g_grid_frame.m_camera_ortho!=0u) {
        origin=near_relative;
        direction=float3(g_grid_frame.m_camera_forward_x,g_grid_frame.m_camera_forward_y,g_grid_frame.m_camera_forward_z);
    } else {
        direction=near_relative;
    }

    return all(isfinite(near_relative))&&all(isfinite(direction))&&direction.z>0.0;
}

bool particleSurfaceRasterRay(float2 raster,float3 centre,out float3 direction,out float3 relative) {
    float2 uv=(raster-g_grid_frame.m_viewport.xy)/g_grid_frame.m_viewport.zw;
    float3 eye=float3(g_grid_frame.m_camera_world_x,g_grid_frame.m_camera_world_y,g_grid_frame.m_camera_world_z);
    float3 origin;
    bool valid=particleSurfaceRay(uv,eye,origin,direction);
    relative=(centre-eye)-origin;
    return valid;
}

bool particleSurfaceSphereFront(float3 relative,float3 direction,float radius,out float3 from_centre,out float chord) {
    from_centre=0.0;
    chord=0.0;

    float axis_distance=dot(relative,direction);
    float3 perpendicular=relative-axis_distance*direction;
    float discriminant=radius*radius-dot(perpendicular,perpendicular);
    if (!(discriminant>=0.0)) return false;

    float half_chord=sqrt(discriminant);
    if (!(axis_distance>half_chord)) return false;

    from_centre=-perpendicular-half_chord*direction;
    chord=2.0*half_chord;
    return true;
}

// The selection and accumulation passes rasterise exactly the same rows, so the
// label the second pass reads is the winner the first pass stored for that same
// footprint. They read different attributes, though, so each declares only its
// own: an auxiliary pass must not publish an output its fragment discards.
struct ParticleSurfaceSelectVertexOutput {
    float4 position:SV_Position;
    float2 local_m:TEXCOORD1;
    nointerpolation uint material:TEXCOORD2;
    nointerpolation float4 conic:TEXCOORD3;
    nointerpolation float3 shape:TEXCOORD4;
    nointerpolation uint solid:TEXCOORD5;
    nointerpolation float4 sphere:TEXCOORD6;
};

[shader("vertex")]
ParticleSurfaceSelectVertexOutput vertexParticleSurfaceSelect(uint vertex:SV_VertexID,uint instance:SV_InstanceID) {
    ParticleVertexOutput expanded=particleVertexCommon(vertex,g_particle_ids[instance],true,
        g_particle_surface.m_pixel_world,0.0,true);
    ParticleSurfaceSelectVertexOutput output;
    output.position=expanded.position;
    output.local_m=expanded.local_m;
    output.material=expanded.material;
    output.conic=expanded.conic;
    output.shape=expanded.shape;
    output.solid=expanded.solid;
    output.sphere=expanded.sphere;
    return output;
}

struct ParticleSurfaceAccumulateVertexOutput {
    float4 position:SV_Position;
    float2 local_m:TEXCOORD1;
    nointerpolation uint uv_seed:TEXCOORD2;
    nointerpolation uint canonical:TEXCOORD3;
    nointerpolation float4 conic:TEXCOORD4;
    nointerpolation float3 shape:TEXCOORD5;
    nointerpolation uint solid:TEXCOORD6;
    nointerpolation float4 sphere:TEXCOORD7;
};

[shader("vertex")]
ParticleSurfaceAccumulateVertexOutput vertexParticleSurfaceSplat(uint vertex:SV_VertexID,uint instance:SV_InstanceID) {
    ParticleVertexOutput expanded=particleVertexCommon(vertex,g_particle_ids[instance],true,
        g_particle_surface.m_pixel_world,0.0,true);
    ParticleSurfaceAccumulateVertexOutput output;
    output.position=expanded.position;
    output.local_m=expanded.local_m;
    output.uv_seed=expanded.uv_seed;
    output.canonical=expanded.canonical;
    output.conic=expanded.conic;
    output.shape=expanded.shape;
    output.solid=expanded.solid;
    output.sphere=expanded.sphere;
    return output;
}

// A positive conic quadrature weight admits the candidate. A liquid skirt that
// misses the sphere may use the centre plane only inside the far clip plane.
// Every admitted depth is physically projected.
struct ParticleSurfaceSelectionOutput {
    uint m_label:SV_Target0;
    float m_depth:SV_Depth;
};

[shader("fragment")]
ParticleSurfaceSelectionOutput fragmentParticleSurfaceSelect(ParticleSurfaceSelectVertexOutput input) {
    float2 local_x=ddx(input.local_m),local_y=ddy(input.local_m);
    float3 conic=input.conic.xyz;

    bool eligible=false;
    for (uint corner=0u;corner<4u;++corner) {
        float2 step=particleDensityQuadratureOffset(corner);
        float2 quadrature=input.local_m+step.x*local_x+step.y*local_y;
        if (particleDensityWeight(quadrature,conic,input.shape,input.conic.w,input.solid!=0u)>0.0) {
            eligible=true;
            break;
        }
    }

    if (!eligible) discard;

    float3 direction,relative;
    if (!particleSurfaceRasterRay(input.position.xy,input.sphere.xyz,direction,relative)) discard;

    float3 from_centre=0.0;
    float chord;
    bool liquid=input.solid==0u;
    bool sphere_front=liquid&&particleSurfaceSphereFront(relative,normalize(direction),input.sphere.w,from_centre,chord);
    if (!sphere_front) {
        float distance=relative.z/direction.z;
        if (!(distance>=0.0)||!isfinite(distance)) discard;
        from_centre=distance*direction-relative;
        from_centre.z=0.0;
    }

    float3 hit=input.sphere.xyz+from_centre;
    if (liquid) hit.z=max(hit.z,0.0);
    float4 clip=mul(float4(hit,1.0),g_grid_frame.m_view_projection);
    if (!all(isfinite(clip))||!(clip.w>0.0)||clip.z<0.0||clip.z>clip.w) discard;
    if (clip.z==clip.w&&liquid&&!sphere_front) discard;

    ParticleSurfaceSelectionOutput output;
    output.m_label=liquid ? particleSurfaceDepthWord(input.material,hit.z) : input.material;
    // Reserve the private depth clear value for unclaimed samples, including
    // when a visible particle lies exactly on the far clip plane.
    output.m_depth=min(clip.z/clip.w,kParticleDensityDepthCeiling);
    return output;
}

// ------------------------------------------------------------------
// attribute accumulation
// ------------------------------------------------------------------

struct ParticleSurfaceAttributeOutput {
    // Q: rgb = sum w * base reflectance, a = sum w (density).
    float4 m_base_density:SV_Target0;
    // G: solid weighted normal or liquid chord/T in R (G/B zero); weighted alpha.
    float4 m_normal_alpha:SV_Target1;
    // T: rgb = sum w * thermal radiance of the winner; a = all visible weight.
    float4 m_thermal:SV_Target2;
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
ParticleSurfaceAttributeOutput particleSurfaceAccumulate(ParticleSurfaceAccumulateVertexOutput input,uint label,
    ParticleSurfaceGradients gradients,StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    SamplerState.Handle g_sampler) {
    ParticleSurfaceAttributeOutput output;
    output.m_base_density=float4(0.0);
    output.m_normal_alpha=float4(0.0);
    output.m_thermal=float4(0.0);

    // Conic support alone can reach a texel with no valid physical hit.
    if (label==0u) return output;

    uint material=input.canonical&kParticleMaterialMask;
    GridVisual visual=particleRoleVisual(g_terrain_visuals[min(material,65535u)]);
    if (visual.m_material_id!=material) return output;
    // The admitted positive finite texture period; a malformed period writes no
    // contribution instead of an infinite coordinate.
    float period=visual.m_texture_period_m;
    if (!(period>0.0)||!isfinite(period)) return output;

    // The kernel metric is the stored conic: world XY, camera-independent, with
    // the vertex's eigenvalue correction and the record's own det normalisation.
    float3 conic=input.conic.xyz;
    float sqrt_determinant=input.conic.w;

    float weight=0.0;
    for (uint corner=0u;corner<4u;++corner) {
        float2 step=particleDensityQuadratureOffset(corner);
        float2 quadrature=input.local_m+step.x*gradients.m_local_x+step.y*gradients.m_local_y;
        weight+=particleDensityWeight(quadrature,conic,input.shape,sqrt_determinant,input.solid!=0u);
    }
    weight*=0.25;
    if (!(weight>0.0)) return output;

    // Keep union coverage even when selection chose another material. The
    // losing fragment must not fetch textures or add any shaded attribute.
    output.m_thermal.a=weight;
    if (label!=material) return output;

    // This particle's own element attributes at the texel centre, in the
    // particle-attached seeded frame. The response never runs here.
    VisibleUvContext uv=particleUvContext(input.uv_seed,input.local_m,gradients.m_local_x,gradients.m_local_y,period);
    VisibleSurfaceSample sample=(VisibleSurfaceSample)0;
    float3 geometry=0.0;
    if (input.solid!=0u) {
        sample=categoricalSurfaceSampleAt(visual,input.canonical,uv,g_textures,g_sampler);
        geometry=sample.m_normal*weight;
    } else {
        bool repeat_texture=(visual.m_surface_flags&kSurfaceTextureRepeat)!=0u;
        TexturePatches patches=visibleTexturePatches(visual,uv.m_unwrapped);
        sample.m_base=visibleBaseColor(visual,patches,repeat_texture,uv.m_gradient_x,uv.m_gradient_y,g_textures,g_sampler);
        sample.m_tint_alpha=diagnosticTint(visual.m_color_rgba,1.0).a;

        float3 direction,relative;
        if (particleSurfaceRasterRay(input.position.xy,input.sphere.xyz,direction,relative)) {
            float3 unused_hit;
            float chord;
            if (particleSurfaceSphereFront(relative,normalize(direction),input.sphere.w,unused_hit,chord)) {
                geometry.r=min(chord/g_particle_surface.m_slab_thickness,1.0);
            }
        }
    }

    float alpha=visibleSurfaceAlpha(visual,sample);

    output.m_base_density=float4(sample.m_base.rgb*weight,weight);
    output.m_normal_alpha=float4(geometry,alpha*weight);
    output.m_thermal.rgb=sample.m_thermal*weight;
    return output;
}

[shader("fragment")]
ParticleSurfaceAttributeOutput fragmentParticleSurfaceAccumulate(ParticleSurfaceAccumulateVertexOutput input,
    uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    uniform SamplerState.Handle g_sampler) {
    // Derivatives first, unconditionally: the label below is per texel and may
    // differ from a neighbouring fragment's, so no divergent guard may precede
    // ddx/ddy.
    ParticleSurfaceGradients gradients;
    gradients.m_local_x=ddx(input.local_m);
    gradients.m_local_y=ddy(input.local_m);
    int2 texel=int2(floor(input.position.xy));
    uint material=particleSurfaceMaterial(g_particle_label.Load(int3(texel,0)));
    return particleSurfaceAccumulate(input,material,gradients,g_textures,g_sampler);
}

// ------------------------------------------------------------------
// per-scene-sample deferred composite
// ------------------------------------------------------------------

struct ParticleSurfaceCompositeVertexOutput {
    float4 position:SV_Position;
    float2 uv:TEXCOORD0;
};

[shader("vertex")]
ParticleSurfaceCompositeVertexOutput vertexParticleSurfaceComposite(uint vertex:SV_VertexID) {
    float2 uv=float2((vertex<<1u)&2u,vertex&2u);
    ParticleSurfaceCompositeVertexOutput output;
    output.position=float4(uv*float2(2.0,-2.0)+float2(-1.0,1.0),0.0,1.0);
    output.uv=uv;
    return output;
}

bool particleSurfaceDepthQuotient(uint4 words,uint material,float2 fraction,out float z,out float2 gradient);
bool particleSurfaceDepthPoint(float2 uv,float world_z,float3 eye,out float3 relative);
bool particleSurfaceDepthGeometry(float2 uv,float2 pixel_uv,float z,float2 gradient,out float3 hit,out float3 normal);

struct ParticleSurfaceReconstruction {
    uint m_material;
    bool m_liquid;
    float3 m_base;
    float3 m_normal;
    float3 m_thermal;
    float m_alpha;
    float m_world_z;
    float m_path_m;
    float2 m_depth_gradient;
    float2 m_pixel_uv;
};

// Match the nearest label, with ties owned by the higher texel index. Matching
// taps supply attributes and depth; air contributes zero density and thickness.
// Foreign labels do not enter either denominator, but count toward the density
// union at seams. Linear depth excludes air as well as foreign labels.
bool particleSurfaceReconstruct(float2 uv,out ParticleSurfaceReconstruction result) {
    result=(ParticleSurfaceReconstruction)0;

    uint width,height;
    g_particle_label.GetDimensions(width,height);
    int2 extent=int2(int(width),int(height));
    if (width==0u||height==0u) return false;

    float2 raster=uv*float2(extent);
    if (any(raster<0.0)||any(raster>=float2(extent))) return false;

    int2 base=int2(floor(raster-0.5));
    float2 fraction=raster-0.5-float2(base);
    int2 nearest=int2(floor(raster));

    uint nearest_word=g_particle_label.Load(int3(nearest,0));
    uint nearest_label=particleSurfaceMaterial(nearest_word);
    if (nearest_label==0u) return false;

    GridVisual visual=g_terrain_visuals[min(nearest_label,65535u)];
    if (visual.m_material_id!=nearest_label) return false;
    if (particleSurfaceClass(nearest_label)!=g_particle_surface.m_composite_class) return false;

    float beta[4]={(1.0-fraction.x)*(1.0-fraction.y),fraction.x*(1.0-fraction.y),
        (1.0-fraction.x)*fraction.y,fraction.x*fraction.y};

    uint4 words=uint4(0u);
    uint nearest_tap=uint(nearest.x-base.x)+2u*uint(nearest.y-base.y);
    float admitted=0.0;
    float4 base_sum=float4(0.0);
    float4 normal_sum=float4(0.0);
    float3 thermal_sum=float3(0.0);
    float total_density=0.0;
    uint foreign_taps=0u;
    bool liquid=particleMaterialLiquid(visual);
    for (uint tap=0u;tap<4u;++tap) {
        int2 texel=base+int2(int(tap&1u),int(tap>>1u));
        if (all(texel>=int2(0))&&all(texel<extent)) {
            words[tap]=tap==nearest_tap ? nearest_word : g_particle_label.Load(int3(texel,0));
        }

        uint label=particleSurfaceMaterial(words[tap]);
        float weight=beta[tap];
        if (label==nearest_label) {
            float4 geometry=g_particle_normal.Load(int3(texel,0));
            float4 thermal=g_particle_thermal.Load(int3(texel,0));
            if (liquid && asuint(geometry.r)>asuint(64.0)) geometry.r=64.0;

            admitted+=weight;
            base_sum+=weight*g_particle_base.Load(int3(texel,0));
            normal_sum+=weight*geometry;
            thermal_sum+=weight*thermal.rgb;
            total_density+=weight*thermal.a;
        } else if (label==0u) {
            admitted+=weight;
        } else {
            foreign_taps|=1u<<tap;
        }
    }

    float density=base_sum.a/admitted;
    // Only a subthreshold sample needs coverage from foreign taps.
    if (density<=kParticleDensityThreshold&&total_density<=kParticleDensityThreshold) {
        while (foreign_taps!=0u) {
            uint tap=uint(firstbitlow(foreign_taps));
            foreign_taps&=foreign_taps-1u;
            int2 texel=base+int2(int(tap&1u),int(tap>>1u));
            total_density+=beta[tap]*g_particle_thermal.Load(int3(texel,0)).a;
        }
    }

    // A subthreshold label can supply a marker, but that marker has no
    // measured depth, path length or surface attributes.
    if (!(density>kParticleDensityEpsilon) ||
        particleDensityOccupancy(max(density,total_density))==0.0) return false;

    result.m_material=nearest_label;
    result.m_liquid=liquid;
    float density_denominator=max(base_sum.a,kParticleDensityEpsilon);
    result.m_base=base_sum.rgb/density_denominator;
    result.m_alpha=normal_sum.a/density_denominator;
    if (liquid) {
        result.m_path_m=g_particle_surface.m_slab_thickness*clamp(normal_sum.r/admitted,0.0,64.0);
        result.m_pixel_uv=1.0/float2(extent);
        return particleSurfaceDepthQuotient(words,nearest_label,fraction,result.m_world_z,result.m_depth_gradient);
    }

    float3 authored=normal_sum.rgb/density_denominator;
    result.m_normal=dot(authored,authored)>1.0e-12&&all(isfinite(authored))&&authored.z>0.0
        ? normalize(float3(authored.xy,-authored.z)) : float3(0.0,0.0,-1.0);
    result.m_thermal=thermal_sum/density_denominator;
    return true;
}

// The presence marker of one scene sample: the nearest particle's coverage,
// energy and the material that owns it, all read from the winner record at this
// sample's own raster pixel. The stored centre is a pixel offset from that texel's
// centre, so the sample's sub-pixel position completes the distance; nothing is
// filtered and no coverage value is stored, which is what a half-resolution presence
// image could not preserve. The energy is stored, because it is a property of the
// row and not of the sample's sub-pixel phase.
struct ParticleSurfaceMarker {
    float m_coverage;
    // The winner's linear energy factor, [0,1]: one at or above one content pixel of
    // projected reference area, the area ratio below it. Already the factor the
    // composite applies, so the unorm decode is the value itself.
    float m_energy;
    uint m_material;
};

// F at this sample, or zero when no candidate owns the pixel. The record is only
// a candidate: it still belongs to the class and ownership rules the field uses,
// so a marker never shades through the other composite and never paints a sample
// the field already assigns to the other class. Both the stored offset and the
// sample position are RESOLVED RASTER SAMPLES, the same unit as the marker radii,
// so the distance needs no conversion here even though the design contract is
// stated in content pixels.
bool particleSurfaceMarkerAt(float2 uv,out ParticleSurfaceMarker result) {
    result=(ParticleSurfaceMarker)0;

    uint width,height;
    g_particle_marker.GetDimensions(width,height);
    if (width==0u||height==0u) return false;

    float2 raster=uv*float2(width,height);
    if (any(raster<0.0)||any(raster>=float2(width,height))) return false;
    int2 texel=int2(floor(raster));

    float4 record=g_particle_marker.Load(int3(texel.x,texel.y,0));
    uint material=particleMarkerDecodeMaterial(record.z);
    if (material==0u) return false;

    // The marker carries an id, never attributes: an id the palette does not carry
    // and an id of the other class write nothing, exactly like the label rule.
    GridVisual visual=g_terrain_visuals[min(material,65535u)];
    if (visual.m_material_id!=material) return false;
    if (particleSurfaceClass(material)!=g_particle_surface.m_composite_class) return false;
    uint nearest=particleSurfaceMaterial(g_particle_label.Load(int3(texel,0)));
    if (nearest!=0u&&particleSurfaceClass(nearest)!=g_particle_surface.m_composite_class) return false;

    float2 sample_offset=raster-(float2(texel)+0.5);
    float distance_px=length(particleMarkerDecodeCentre(record.xy)-sample_offset);
    result.m_coverage=particleMarkerCoverage(distance_px);
    // Already a linear [0,1] factor, so the unorm channel decodes to the value the
    // composite multiplies by. The empty record returned above, so an unstored
    // energy can never be applied.
    result.m_energy=record.w;
    result.m_material=material;
    return result.m_coverage>0.0;
}

// The marker's own material at a resolution the field cannot reach: the element's
// mean authored reflectance, a flat facing normal and the palette's own opacity
// rule. No element texture is sampled, because a dot whose geometry is a lower
// bound on presence has no reliable surface to texture; its coverage is what the
// marker guarantees, not its albedo. An optical material keeps its authored
// opacity, so the dot can never become a fake opaque surface.
VisibleSurfaceSample particleSurfaceMarkerSample(uint material) {
    GridVisual visual=particleRoleVisual(g_terrain_visuals[min(material,65535u)]);
    float4 tint=diagnosticTint(visual.m_color_rgba,1.0);
    // The element's own mean authored albedo, so the dot carries the material's
    // colour at subpixel scale. A record without a filtered mean (an untextured
    // element) keeps its authored tint instead of shading the dot black.
    float3 mean=float3(visual.m_filtered_mean_r,visual.m_filtered_mean_g,visual.m_filtered_mean_b);
    if (!any(mean>0.0)) mean=float3(1.0);
    VisibleSurfaceSample sample=(VisibleSurfaceSample)0;
    sample.m_base=float4(tint.rgb*mean,1.0);
    sample.m_normal=float3(0.0,0.0,-1.0);
    sample.m_thermal=float3(0.0);
    sample.m_tint_alpha=tint.a;
    sample.m_alpha=1.0;
    sample.m_alpha_reconstructed=false;
    return sample;
}

float4 particleLiquidInterface(GridVisual visual,VisibleSurfaceSample sample,float3 hit,float4 clip,
    float3 view,float2 uv,float path_m,float opacity,float coverage,SamplerState.Handle sampler) {
    float3 normal=sample.m_normal;
    float3 light=normalize(float3(-0.35,0.45,-1.0));
    float facing=saturate(dot(normal,light));
    float specular=pow(saturate(dot(normal,normalize(light+view))),lerp(48.0,2.0,visual.m_roughness));
    float3 f0=lerp(float3(0.04),sample.m_base.rgb,visual.m_metallic);
    float3 surface=sample.m_base.rgb*(0.72+0.28*facing)+0.12*f0*specular;
    surface+=1.0-exp(-visual.m_emissive_rgb*min(visual.m_emissive_strength,80.0));

    if (opacity>=1.0) return float4(coverage*surface,coverage);
    if (g_grid_frame.m_has_background==0u) {
        return float4(coverage*opacity*surface,coverage*opacity);
    }

    float2 extent=g_grid_frame.m_viewport.zw;
    float2 offset=0.0;
    if (visual.m_ior>1.0 && path_m>0.0 && visual.m_refraction_depth_m>0.0) {
        float distance=(1.0-1.0/visual.m_ior)*min(path_m,visual.m_refraction_depth_m);
        float2 displacement=normal.xy*(distance/max(abs(normal.z),0.25));
        float4 shifted=mul(float4(hit.xy+displacement,hit.z,1.0),g_grid_frame.m_view_projection);
        if (all(isfinite(shifted)) && shifted.w>1.0e-6) {
            offset=(shifted.xy/shifted.w-clip.xy/clip.w)*float2(0.5,-0.5)*extent;
            offset*=min(1.0,8.0/max(length(offset),1.0e-6));
        }
    }

    // Sample the immutable artwork bake once. The scene colour attachment
    // and scene depth can never be refracted into a neighbouring sample.
    float3 artwork=backdropColor(g_grid_frame.m_viewport.xy+uv*extent+offset,sampler);
    float3 sigma=float3(visual.m_sigma_r_per_m,visual.m_sigma_g_per_m,visual.m_sigma_b_per_m);
    float3 transmitted=exp(-sigma*path_m)*artwork;
    float3 composed=lerp(transmitted,surface,opacity);
    return float4(coverage*composed,coverage);
}

struct ParticleSurfaceCompositeOutput {
    float4 m_color:SV_Target0;
    float m_depth:SV_Depth;
};

// Binary body coverage wins its tie with the marker. Only a marker-only
// sample fades by area; its centre plane is a depth test proxy, with no chord.
ParticleSurfaceCompositeOutput particleSurfaceComposite(float2 uv,SamplerState.Handle sampler,
    int2 raster_pixel,uint raster_sample) {
    ParticleSurfaceReconstruction field;
    bool body=particleSurfaceReconstruct(uv,field);
    VisibleSurfaceSample sample=(VisibleSurfaceSample)0;
    float coverage=1.0;
    uint material=field.m_material;
    if (body) {
        sample.m_base=float4(field.m_base,1.0);
        sample.m_normal=field.m_normal;
        sample.m_thermal=field.m_thermal;
        sample.m_alpha=field.m_alpha;
        sample.m_alpha_reconstructed=true;
    } else {
        ParticleSurfaceMarker marker;
        if (!particleSurfaceMarkerAt(uv,marker)) discard;

        material=marker.m_material;
        coverage=marker.m_coverage*marker.m_energy;
        sample=particleSurfaceMarkerSample(material);
    }

    GridVisual visual=particleRoleVisual(g_terrain_visuals[min(material,65535u)]);
    bool liquid=body ? field.m_liquid : particleMaterialLiquid(visual);
    bool optical=g_particle_surface.m_composite_class==kParticleDrawOptical;
    float opacity=sample.m_alpha_reconstructed
        ? (optical ? saturate(sample.m_alpha) : 1.0) : visibleSurfaceAlpha(visual,sample);
    bool composed_artwork=liquid && g_grid_frame.m_has_background!=0u;
    if (!(opacity>0.0) || !(coverage*(composed_artwork ? 1.0 : opacity)>kParticleCoverageFloor)) discard;

    float3 eye=float3(g_grid_frame.m_camera_world_x,g_grid_frame.m_camera_world_y,g_grid_frame.m_camera_world_z);
    float3 hit;
    if (body && liquid) {
        float3 normal;
        if (!particleSurfaceDepthGeometry(uv,field.m_pixel_uv,field.m_world_z,field.m_depth_gradient,hit,normal)) {
            discard;
        }

        sample.m_normal=normal;
    } else {
        float plane=0.5*g_particle_surface.m_slab_thickness;
        float3 relative;
        if (!particleSurfaceDepthPoint(uv,plane,eye,relative)) discard;

        hit=float3((eye+relative).xy,plane);
    }

    float4 clip=mul(float4(hit,1.0),g_grid_frame.m_view_projection);
    if (!all(isfinite(clip)) || !(clip.w>0.0) || clip.z<0.0 || clip.z>clip.w) discard;
    // A liquid marker's centre plane is a proxy, just like a skirt miss.
    if (clip.z==clip.w && liquid && !body) discard;

    float3 forward=float3(g_grid_frame.m_camera_forward_x,g_grid_frame.m_camera_forward_y,g_grid_frame.m_camera_forward_z);
    float3 view=g_grid_frame.m_camera_ortho!=0u ? -forward : normalize(eye-hit);
    if (!liquid && dot(sample.m_normal,view)<0.0) sample.m_normal=-sample.m_normal;

    ParticleSurfaceCompositeOutput output;
    // Scene depth uses the physical value and retains its strict tie rule.
    output.m_depth=clip.z/clip.w;
    if (liquid) {
        output.m_color=particleLiquidInterface(visual,sample,hit,clip,view,uv,
            body ? field.m_path_m : 0.0,opacity,coverage,sampler);
    } else {
        float2 fine=hit.xy/g_grid_frame.m_cell_size_m;
        CH coefficients={};
        if ((g_grid_frame.m_has_resolved_cells&kGridFrameHasParticleSurfaceFineCH)!=0u) {
            coefficients=sampleFineCH(fine,g_grid_frame.m_reserved_sampling0,raster_pixel,raster_sample);
        }

        float3 irradiance=diffuseIrradiance(coefficients,sample.m_normal,g_grid_frame.m_ambient_irradiance.rgb);
        float4 surface=categoricalSurfaceResponse(
            visual,material,material,view,coefficients,sample,true,visual.m_roughness,1.0,irradiance,1.0);
        output.m_color=coverage*surface;
    }

    return output;
}

[shader("fragment")]
ParticleSurfaceCompositeOutput fragmentParticleSurfaceComposite(ParticleSurfaceCompositeVertexOutput input,
    uint index:SV_SampleIndex,uniform SamplerState.Handle g_sampler) {
    float2 uv=EvaluateAttributeAtSample(input.uv,index);
    return particleSurfaceComposite(uv,g_sampler,int2(floor(input.position.xy)),index);
}

// ------------------------------------------------------------------
// world-space surface smoothing: two separable tiled passes
// ------------------------------------------------------------------
// The reconstruction influence is a Gaussian of sigma world cells, truncated at
// +/-3 sigma and clamped by the shared tile's widest halo. Both the width and the
// tap count are world-sized: the per-axis scale is this frame's own raster
// pixels-per-cell, so a closer camera grows the kernel in samples and a coarse
// one shrinks it. That is the whole point of the revision - a pixel-fixed stencil
// silently changes the world width with the zoom.
//
// Two passes, in this order: horizontal writes scratch bundle A from the
// accumulation field, vertical reads A and writes the final bundle B. Every
// output texel loads a 16x16 logical tile plus a one-axis halo into shared memory
// (no subgroup intrinsic, so the shape is portable), filters from shared and
// writes exactly one output texel. One group barrier per pass.
//
// Air dilutes density, attributes and liquid chord, while foreign labels leave
// their denominators. Linear liquid depth has a separate denominator that keeps
// only matching nonempty labels. Total density still sees all labels.
static const float kParticleSurfaceSmoothingSigma=0.15;
// Logical outputs per group edge. One output per thread: 256 threads per group.
static const uint kParticleSurfaceFilterTile=16u;
// Widest halo along the filtered axis. The 16 x (16 + 2*8) tile has 52 bytes
// per source texel (uint label + three float4): 26,624 bytes, plus 68 for the
// Gaussian taps, below 32 KiB. Clamp the radius without changing sigma.
static const uint kParticleSurfaceFilterMaxHalo=8u;
static const uint kParticleSurfaceFilterColumns=kParticleSurfaceFilterTile+2u*kParticleSurfaceFilterMaxHalo;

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
Texture2D<float4> g_particle_filter_source_base;
Texture2D<float4> g_particle_filter_source_normal;
Texture2D<float4> g_particle_filter_source_thermal;
RWTexture2D<uint> g_particle_filter_target_label;
RWTexture2D<float4> g_particle_filter_target_base;
RWTexture2D<float4> g_particle_filter_target_normal;
RWTexture2D<float4> g_particle_filter_target_thermal;

// The loaded tile, flat with a runtime row stride: `row` is the non-halo axis and
// `column` runs -halo..tile+halo along the filtered one. 52 bytes per source
// texel.
groupshared uint s_filter_label[kParticleSurfaceFilterTile*kParticleSurfaceFilterColumns];
groupshared float4 s_filter_base[kParticleSurfaceFilterTile*kParticleSurfaceFilterColumns];
groupshared float4 s_filter_normal[kParticleSurfaceFilterTile*kParticleSurfaceFilterColumns];
groupshared float4 s_filter_thermal[kParticleSurfaceFilterTile*kParticleSurfaceFilterColumns];
// The raw Gaussian taps for this frame's scale, evaluated once per group in world
// cells. They are NOT normalized: each output divides by the sum of the weights
// it actually admitted for each quantity.
groupshared float s_filter_weight[2u*kParticleSurfaceFilterMaxHalo+1u];

// One axis of the separable filter. `horizontal` selects which axis carries the
// halo. Both passes share the tile shape, weights, label mask and output contract.
void particleSurfaceFilterTile(uint3 thread:SV_GroupThreadID,uint3 group:SV_GroupID,bool horizontal) {
    // The extreme group edge and a degenerate frame are the only guards needed:
    // halo, stride and the extent are read once so the two entry points cannot
    // disagree about the kernel they are applying.
    uint halo=min(g_particle_filter.m_halo,kParticleSurfaceFilterMaxHalo);
    uint stride=kParticleSurfaceFilterTile+2u*halo;
    uint2 extent=uint2(g_particle_filter.m_extent_x,g_particle_filter.m_extent_y);
    uint2 origin=uint2(group.x,group.y)*kParticleSurfaceFilterTile;
    uint2 local=uint2(thread.x,thread.y);
    uint lanes=kParticleSurfaceFilterTile*kParticleSurfaceFilterTile;
    uint lane=thread.y*kParticleSurfaceFilterTile+thread.x;

    // One lane per tap evaluates the exponential in WORLD CELLS; every output of
    // the group reuses the table. The scale guard only keeps a degenerate frame
    // from dividing by zero.
    if (lane<2u*halo+1u) {
        float cells=float(int(lane)-int(halo))/max(g_particle_filter.m_samples_per_cell,1.0e-6);
        float width=cells/g_particle_filter.m_sigma_cell;
        s_filter_weight[lane]=exp(-0.5*width*width);
    }

    // Cooperative load of the 16 x (16 + 2*halo) source tile. Out of bounds is
    // air, never a replicated edge texel.
    uint count=kParticleSurfaceFilterTile*stride;
    for (uint index=lane;index<count;index+=lanes) {
        uint row=index/stride;
        uint column=index%stride;
        int2 texel=horizontal
            ? int2(int(origin.x)+int(column)-int(halo),int(origin.y)+int(row))
            : int2(int(origin.x)+int(row),int(origin.y)+int(column)-int(halo));

        uint label=0u;
        float4 base=float4(0.0),normal=float4(0.0),thermal=float4(0.0);
        if (all(texel>=int2(0))&&all(texel<int2(int(extent.x),int(extent.y)))) {
            uint2 inside=uint2(texel);
            label=g_particle_filter_source_label.Load(int3(int2(inside),0));
            base=g_particle_filter_source_base.Load(int3(int2(inside),0));
            normal=g_particle_filter_source_normal.Load(int3(int2(inside),0));
            thermal=g_particle_filter_source_thermal.Load(int3(int2(inside),0));
        }

        uint slot=row*stride+column;
        s_filter_label[slot]=label;
        s_filter_base[slot]=base;
        s_filter_normal[slot]=normal;
        s_filter_thermal[slot]=thermal;
    }

    // Every lane reaches the barrier, including the whole out-of-range edge group.
    GroupMemoryBarrierWithGroupSync();

    uint2 texel=origin+local;
    if (texel.x>=extent.x||texel.y>=extent.y) return;

    uint row=horizontal ? local.y : local.x;
    int centre=int(row*stride+halo+(horizontal ? local.x : local.y));

    // The mask label. A nonempty centre keeps its own label, so the output can
    // never acquire a foreign material's attributes. An empty centre adopts the
    // nearest nonzero tap label (ties: smaller unsigned label, then the smaller
    // signed offset), which is the deterministic halo rule of BOTH passes; its
    // only effect is to let an existing surface extend into air, never to create
    // density on its own and never selected by density.
    uint mask=particleSurfaceMaterial(s_filter_label[centre]);
    if (mask==0u) {
        for (uint distance=1u;distance<=halo;++distance) {
            uint negative=particleSurfaceMaterial(s_filter_label[centre-int(distance)]);
            uint positive=particleSurfaceMaterial(s_filter_label[centre+int(distance)]);
            if (negative==0u&&positive==0u) continue;
            if (negative==0u) { mask=positive; break; }
            if (positive==0u) { mask=negative; break; }
            mask=negative<=positive ? negative : positive;
            break;
        }
    }

    if (mask==0u) {
        g_particle_filter_target_label[texel]=0u;
        g_particle_filter_target_base[texel]=float4(0.0);
        g_particle_filter_target_normal[texel]=float4(0.0);
        g_particle_filter_target_thermal[texel]=float4(0.0);
        return;
    }

    bool liquid=particleMaterialLiquid(g_terrain_visuals[mask]);
    float4 base=float4(0.0),normal=float4(0.0);
    float3 thermal=float3(0.0);
    float denominator=0.0,total_weight=0.0,total_density=0.0;
    float depth_sum=0.0,depth_weight=0.0;
    for (uint tap=0u;tap<2u*halo+1u;++tap) {
        int neighbour=centre+int(tap)-int(halo);
        float weight=s_filter_weight[tap];
        float4 heat_and_coverage=s_filter_thermal[neighbour];
        total_weight+=weight;
        total_density+=weight*heat_and_coverage.a;

        uint word=s_filter_label[neighbour];
        uint label=particleSurfaceMaterial(word);
        if (label!=0u&&label!=mask) continue;

        denominator+=weight;
        if (label==mask) {
            float4 geometry=s_filter_normal[neighbour];
            if (liquid) {
                // Additive FP16 may overflow on overlap. Bound even +infinity
                // before multiplication (a far tap may have zero weight).
                if (asuint(geometry.r)>asuint(64.0)) geometry.r=64.0;
                depth_sum+=weight*particleSurfaceWorldZ(word);
                depth_weight+=weight;
            }

            base+=weight*s_filter_base[neighbour];
            normal+=weight*geometry;
            thermal+=weight*heat_and_coverage.rgb;
        }
    }

    if (liquid&&!(depth_weight>0.0)) {
        g_particle_filter_target_label[texel]=0u;
        g_particle_filter_target_base[texel]=float4(0.0);
        g_particle_filter_target_normal[texel]=float4(0.0);
        g_particle_filter_target_thermal[texel]=float4(0.0);
        return;
    }

    float inverse=denominator>0.0 ? 1.0/denominator : 0.0;
    float4 geometry=normal*inverse;
    // Store an exactly representable chord so the RGBA16F UAV store cannot
    // truncate it a second time on an axis that should preserve a flat value.
    if (liquid) geometry.r=unpackHalf(packHalf(geometry.r));

    g_particle_filter_target_label[texel]=liquid ? particleSurfaceDepthWord(mask,depth_sum/depth_weight) : mask;
    g_particle_filter_target_base[texel]=base*inverse;
    g_particle_filter_target_normal[texel]=geometry;
    g_particle_filter_target_thermal[texel]=float4(thermal*inverse,total_density/total_weight);
}

// Horizontal: halo along x, accumulation field in, first scratch bundle out.
[shader("compute")]
[numthreads(16,16,1)]
void smoothParticleSurfaceHorizontal(uint3 thread:SV_GroupThreadID,uint3 group:SV_GroupID) {
    particleSurfaceFilterTile(thread,group,true);
}

// Vertical: halo along y, first scratch bundle in, final field out.
[shader("compute")]
[numthreads(16,16,1)]
void smoothParticleSurfaceVertical(uint3 thread:SV_GroupThreadID,uint3 group:SV_GroupID) {
    particleSurfaceFilterTile(thread,group,false);
}

// ------------------------------------------------------------------
// liquid depth quotient and geometry
// ------------------------------------------------------------------

// Differentiate the very same bilinear quotient used for Z. The mask is held
// fixed at the sample's material so depth never interpolates through air or a
// foreign surface. Gradients are in raster pixels, +x right and +y down.
bool particleSurfaceDepthQuotient(uint4 words,uint material,float2 fraction,out float z,out float2 gradient) {
    z=0.0;
    gradient=0.0;
    if (material==0u) return false;

    float2 inverse=1.0-fraction;
    float4 beta=float4(inverse.x*inverse.y,fraction.x*inverse.y,inverse.x*fraction.y,fraction.x*fraction.y);
    float4 beta_x=float4(-inverse.y,inverse.y,-fraction.y,fraction.y);
    float4 beta_y=float4(-inverse.x,-fraction.x,inverse.x,fraction.x);
    float3 numerator=0.0,denominator=0.0;
    for (uint tap=0u;tap<4u;++tap) {
        uint word=words[tap];
        if (particleSurfaceMaterial(word)!=material) continue;

        float3 weight=float3(beta[tap],beta_x[tap],beta_y[tap]);
        numerator+=weight*particleSurfaceWorldZ(word);
        denominator+=weight;
    }

    if (!(denominator.x>0.0)) return false;

    z=numerator.x/denominator.x;
    gradient=(numerator.yz-z*denominator.yz)/denominator.x;
    return true;
}

bool particleSurfaceDepthPoint(float2 uv,float world_z,float3 eye,out float3 relative) {
    relative=0.0;
    float3 origin,direction;
    if (!particleSurfaceRay(uv,eye,origin,direction)) return false;

    float distance=(world_z-eye.z-origin.z)/direction.z;
    if (!(distance>=0.0)||!isfinite(distance)) return false;

    relative=origin+distance*direction;
    return all(isfinite(relative));
}

bool particleSurfaceDepthGeometry(float2 uv,float2 pixel_uv,float z,float2 gradient,out float3 hit,out float3 normal) {
    hit=0.0;
    normal=float3(0.0,0.0,-1.0);

    float3 eye=float3(g_grid_frame.m_camera_world_x,g_grid_frame.m_camera_world_y,g_grid_frame.m_camera_world_z);
    float3 point;
    if (!particleSurfaceDepthPoint(uv,z,eye,point)) return false;

    hit=float3((eye+point).xy,z);
    float3 along_x,along_y;
    if (particleSurfaceDepthPoint(uv+float2(pixel_uv.x,0.0),z+gradient.x,eye,along_x)&&
        particleSurfaceDepthPoint(uv+float2(0.0,pixel_uv.y),z+gradient.y,eye,along_y)) {
        float3 facing=cross(along_x-point,along_y-point);
        float length_sq=dot(facing,facing);
        if (length_sq>0.0&&isfinite(length_sq)) {
            float3 view=g_grid_frame.m_camera_ortho!=0u ?
                -float3(g_grid_frame.m_camera_forward_x,g_grid_frame.m_camera_forward_y,g_grid_frame.m_camera_forward_z) :
                -point;
            normal=facing*rsqrt(length_sq);
            if (dot(normal,view)<0.0) normal=-normal;
        }
    }

    return true;
}

// Test-only reader of the filtered depth and the quotient geometry. Each
// invocation samples halfway between the four centres of its input quad.
RWStructuredBuffer<float4> g_particle_depth_probe_out;

[shader("compute")]
[numthreads(1,1,1)]
void probeParticleSurfaceDepth(uint3 thread:SV_DispatchThreadID) {
    uint width,height;
    g_particle_filter_source_label.GetDimensions(width,height);
    uint4 words;
    int2 cell=int2(thread.xy);
    for (uint tap=0u;tap<4u;++tap) {
        int2 texel=cell+int2(int(tap&1u),int(tap>>1u));
        words[tap]=g_particle_filter_source_label.Load(int3(texel,0));
    }

    float4 result=0.0;
    float z;
    float2 gradient;
    if (particleSurfaceDepthQuotient(words,particleSurfaceMaterial(words.x),float2(0.5),z,gradient)) {
        float3 hit,normal;
        float2 pixel_uv=1.0/float2(width,height);
        if (particleSurfaceDepthGeometry((float2(cell)+1.0)*pixel_uv,pixel_uv,z,gradient,hit,normal)) {
            result=float4(hit.z,normal);
        }
    }

    g_particle_depth_probe_out[thread.y*(width-1u)+thread.x]=result;
}

// Test-only reader of the actual structured palette layout.
RWStructuredBuffer<uint4> g_palette_probe_out;

[shader("compute")]
[numthreads(2,1,1)]
void probeTerrainPaletteABI(uint3 thread : SV_DispatchThreadID) {
    GridVisual visual = g_terrain_visuals[thread.x];
    g_palette_probe_out[2u * thread.x] = uint4(
        visual.m_material_id, visual.m_color_rgba, visual.m_surface_flags, visual.m_transport_model);
    g_palette_probe_out[2u * thread.x + 1u] = uint4(
        visual.m_surface_texture_index, asuint(visual.m_height_scale_m),
        asuint(visual.m_roughness_reference), visual.m_reserved_surface);
}
