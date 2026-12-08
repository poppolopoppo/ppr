#include "grid_background_world.slang"
#include "world_lighting_codec.slang"
#include "grid_background_probe_dc.slang"
#include "grid_render_tuning.slang"
#include "grid_visual.slang"
#include "grid_voxel_ao.slang"
#include "world_lighting_material.slang"

// ------------------------------------------------------------------
// background frame and lighting bindings
// ------------------------------------------------------------------
Texture2D<float4> g_fine_ch_dc;
SamplerState g_background_dc_sampler;
StructuredBuffer<HrcMediumRecord> g_hrc_medium;
StructuredBuffer<uint> g_background_terrain_cells;
StructuredBuffer<GridVisual> g_background_terrain_visuals;

static const uint kBackgroundHasFineCH = 1u;
static const uint kBackgroundHasProbeExclusion = 2u;
static const int kBackgroundFieldEdge = 2 * int(kFineCHEdge);
static const uint kBackgroundTransportVacuum = 0x101u;
static const uint kBackgroundTransportAbsorbing = 0x103u;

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

// 320-byte GridPass::BackgroundFrame. CH and reconstruction share the near
// receiver, while ambient contact visibility is evaluated at each plane.
struct BackgroundFrame {
    float4x4 m_inverse_view_projection;
    BackgroundLayer m_layers[4];
    float2 m_camera_origin;
    float2 m_raster_extent;
    float m_cell_size_m;
    float m_receiver_z;
    uint m_sampling;
    uint m_lighting_flags;
    float m_far_artwork_z;
    uint m_terrain_edge;
    float2 m_camera_spot_center; // Local to the scene raster, in pixels.
    float m_camera_spot_inverse_width;
    uint m_terrain_visual_count;
    uint m_reserved0;
    uint m_reserved1;
    float3 m_ambient_irradiance;
    float m_slab_rear_z;
    GridRenderTuning m_tuning;
};

ConstantBuffer<BackgroundFrame> g_grid_frame;
Texture2D<float4> g_backdrop;

// ------------------------------------------------------------------
// backdrop artwork and contact occlusion
// ------------------------------------------------------------------
// Layers composite from the farthest (order 0) to the nearest (order 3). A
// gentle luminance gain stands in for height fog: the farthest layer keeps 75%
// of the nearest layer's light, so distance separates the layers without
// flattening the backdrop's value range. Tune the single floor here; the
// nearest layer always keeps its authored brightness.
static const float kBackgroundFogFloor = 0.75;

float backgroundFogGain(uint order) {
    return lerp(1.0, kBackgroundFogFloor, float(3u - min(order, 3u)) / 3.0);
}

float backgroundVoxelOccupancy(int2 cell, uint edge) {
    if (any(cell < 0) || any(cell >= int(edge)))
        return 0.0;

    const uint material = unpackCellMaterial(g_background_terrain_cells[uint(cell.y) * edge + uint(cell.x)]);
    if (material == 0u)
        return 0.0;

    // A slab without a catalog has only the palette sentinel.
    if (material >= g_grid_frame.m_terrain_visual_count)
        return 1.0;

    const GridVisual visual = g_background_terrain_visuals[material];
    if (visual.m_transport_model == kBackgroundTransportAbsorbing) {
        const float3 sigma = float3(visual.m_sigma_r_per_m, visual.m_sigma_g_per_m, visual.m_sigma_b_per_m);
        const float3 absorbed = 1.0 - exp(-sigma * g_grid_frame.m_slab_rear_z);
        return dot(absorbed, float3(0.2126, 0.7152, 0.0722));
    }

    // Catalog-free fixtures cannot supply absorption for blended surfaces.
    if (visual.m_transport_model == kBackgroundTransportVacuum ||
        (visual.m_transport_model == 0u && (visual.m_surface_flags & kSurfaceOpticalBlend) != 0u))
        return 0.0;

    return 1.0;
}

float backgroundVoxelVisibility(float2 world, float receiver_z) {
    const uint edge = g_grid_frame.m_terrain_edge;
    const float h = g_grid_frame.m_cell_size_m;
    const float2 world_cells = world / h;
    if (edge == 0u || g_grid_frame.m_tuning.m_backdrop_occlusion <= 0.0 ||
        any(world_cells < 0.0) || any(world_cells >= float(edge)))
        return 1.0;

    const int2 cell = int2(floor(world_cells));
    const int2 x = int2(1, 0), y = int2(0, 1);
    const float center = backgroundVoxelOccupancy(cell, edge);
    const float4 sides = float4(
        backgroundVoxelOccupancy(cell - y, edge), backgroundVoxelOccupancy(cell + x, edge),
        backgroundVoxelOccupancy(cell + y, edge), backgroundVoxelOccupancy(cell - x, edge));
    const float4 corners = float4(
        backgroundVoxelOccupancy(cell - x - y, edge), backgroundVoxelOccupancy(cell + x - y, edge),
        backgroundVoxelOccupancy(cell + x + y, edge), backgroundVoxelOccupancy(cell - x + y, edge));
    const float4 levels = voxelCornerOcclusion(center, sides, corners);
    // A finite voxel footprint subtends less of the ambient hemisphere as
    // the receiver moves away from the back face.
    const float gap = max(receiver_z - g_grid_frame.m_slab_rear_z, 0.0) / h;
    const float strength = g_grid_frame.m_tuning.m_backdrop_occlusion / (1.0 + gap * gap);
    return 1.0 - strength * voxelOcclusionAt(levels, frac(world_cells));
}

struct BackgroundVertexOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
BackgroundVertexOutput vertexBackgroundMain(uint vertex : SV_VertexID) {
    float2 uv = float2((vertex << 1u) & 2u, vertex & 2u);
    BackgroundVertexOutput output;
    output.position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    output.uv = uv;
    return output;
}

// Cubic B-spline reconstruction uses four hardware bilinear taps instead of
// sixteen point taps. The shared wrap sampler keeps the support continuous
// across repeated texture boundaries, including negative world coordinates.
float4 sampleBackground(DescriptorHandle<Texture2D<float4>> texture, SamplerState.Handle sampler,
    float2 uv, float2 dx, float2 dy) {
    uint width, height;
    nonuniform(texture).GetDimensions(width, height);
    float2 extent = float2(width, height);
    float footprint = max(length(dx * extent), length(dy * extent));
    if (footprint >= 1.0) {
        return nonuniform(texture).SampleGrad(sampler, uv, dx, dy);
    }

    float2 pixel = uv * extent - 0.5;
    float2 base = floor(pixel);
    float2 f = pixel - base;
    float2 f2 = f * f;
    float2 f3 = f2 * f;
    float2 w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0;
    float2 w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
    float2 w2 = (1.0 + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0;
    float2 w3 = f3 / 6.0;
    float2 left_weight = w0 + w1;
    float2 right_weight = w2 + w3;
    float2 left_uv = (base - 0.5 + w1 / left_weight) / extent;
    float2 right_uv = (base + 1.5 + w3 / right_weight) / extent;

    float4 lower = lerp(
        nonuniform(texture).SampleLevel(sampler, left_uv, 0.0),
        nonuniform(texture).SampleLevel(sampler, float2(right_uv.x, left_uv.y), 0.0), right_weight.x);
    float4 upper = lerp(
        nonuniform(texture).SampleLevel(sampler, float2(left_uv.x, right_uv.y), 0.0),
        nonuniform(texture).SampleLevel(sampler, right_uv, 0.0), right_weight.x);
    float4 cubic = lerp(lower, upper, right_weight.y);
    if (footprint <= 0.75) {
        return cubic;
    }

    // Fade back to the existing gradient/mip filter as the texture approaches
    // minification, avoiding a sudden reconstruction change at one texel/pixel.
    float4 filtered = nonuniform(texture).SampleGrad(sampler, uv, dx, dy);
    return lerp(cubic, filtered, smoothstep(0.75, 1.0, footprint));
}

// ------------------------------------------------------------------
// shared background incident
// ------------------------------------------------------------------

float3 backgroundIncident(float2 world_cells, uint sampling, int2 raster_pixel, uint raster_sample) {
    if ((g_grid_frame.m_lighting_flags & kBackgroundHasProbeExclusion) != 0u) {
        const int2 cell = int2(floor(world_cells));
        if (!hrcMediumIsSolid(g_hrc_medium[cell.x + kBackgroundFieldEdge * cell.y])) {
            float mass;
            return backgroundProbeExclusion(g_fine_ch_dc, g_background_dc_sampler, world_cells, mass);
        }
    }

    return backgroundProbeMean(g_fine_ch_dc, g_background_dc_sampler, world_cells, sampling, raster_pixel, raster_sample);
}

// `sampling` is the grid frame's reconstruction sampling word: zero keeps the
// deterministic probe footprint. The single-sample optical bake passes zero
// because it is not part of the 4x accumulation.
float4 shadeBackground(BackgroundVertexOutput input, uint raster_sample, uint sampling,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    SamplerState.Handle g_sampler) {
    const bool lit = (g_grid_frame.m_lighting_flags & kBackgroundHasFineCH) != 0u;
    float3 nearPoint, direction;
    const bool rayValid = backgroundRasterRay(input.uv, g_grid_frame.m_inverse_view_projection, nearPoint, direction);
    float2 world = 0.0;
    const bool hit = rayValid && backgroundReceivingPointAt(nearPoint, direction, g_grid_frame.m_receiver_z, world);
    if (!hit && !lit) {
        world = backgroundWorldAt(input.uv, g_grid_frame.m_inverse_view_projection);
    }

    float2 deep = 0.0;
    const bool deepHit =
        rayValid && backgroundReceivingPointAt(nearPoint, direction, g_grid_frame.m_far_artwork_z, deep);
    if (!deepHit) {
        deep = hit && lit ? world : backgroundWorldAt(input.uv, g_grid_frame.m_inverse_view_projection);
    }

    const float2 nearDx = ddx(world);
    const float2 nearDy = ddy(world);
    const float2 farDx = ddx(deep);
    const float2 farDy = ddy(deep);
    const float2 world_cells = hit ? world / g_grid_frame.m_cell_size_m : float2(-1.0);
    float3 incident = float3(1.0);
    if (lit) {
        if (!hit || any(world_cells < 0.0) || any(world_cells >= float(kBackgroundFieldEdge))) {
            return float4(0.0, 0.0, 0.0, 1.0);
        }

        incident = backgroundIncident(world_cells, sampling, int2(floor(input.position.xy)), raster_sample);
    }

    if (hit && g_grid_frame.m_camera_spot_inverse_width > 0.0) {
        const float2 extent = g_grid_frame.m_raster_extent;
        const float2 offset = (input.uv * extent - g_grid_frame.m_camera_spot_center) *
            g_grid_frame.m_camera_spot_inverse_width;
        incident += kCameraSpotHalo * cameraSpotBeam(offset, g_grid_frame.m_tuning);
    }

    float3 far_artwork = float3(0.0);
    float3 near_artwork = float3(0.0);
    float near_alpha = 0.0;
    [unroll]
    for (uint index = 0u; index < 4u; ++index) {
        BackgroundLayer layer = g_grid_frame.m_layers[index];
        const float tint_alpha = float(layer.m_color_rgba & 255u) / 255.0;
        if (index != 0u && tint_alpha == 0.0) {
            continue;
        }

        const bool nearest = index == 3u;
        const float2 artworkPoint = nearest ? world : deep;
        float2 uv = (artworkPoint - g_grid_frame.m_camera_origin * (1.0 - layer.m_parallax_factor)) /
            layer.m_repeat_period_m;
        float4 texel = sampleBackground(g_textures[layer.m_texture_index], g_sampler,
            uv, (nearest ? nearDx : farDx) / layer.m_repeat_period_m,
            (nearest ? nearDy : farDy) / layer.m_repeat_period_m);
        const float3 tint = float3(layer.m_linear_tint_r, layer.m_linear_tint_g, layer.m_linear_tint_b);
        float alpha = index == 0u ? 1.0 : saturate(texel.a * tint_alpha);
        // The backdrop contract is exactly grayscale. BC7 stores RGB channels
        // independently, so reconstruct one scalar after decode instead of
        // trusting the three channels to stay equal.
        float luma = dot(texel.rgb, float3(0.2126, 0.7152, 0.0722));
        const float3 artwork = luma * tint * backgroundFogGain(layer.m_order);
        if (nearest) {
            near_artwork = artwork;
            near_alpha = alpha;
        } else {
            far_artwork = lerp(far_artwork, artwork, alpha);
        }
    }

    float3 result = lerp(far_artwork, near_artwork, near_alpha) * incident;
    if (lit && any(g_grid_frame.m_ambient_irradiance > 0.0)) {
        const float far_visibility = near_alpha < 1.0 && deepHit
            ? backgroundVoxelVisibility(deep, g_grid_frame.m_far_artwork_z) : 1.0;
        const float near_visibility = near_alpha > 0.0
            ? backgroundVoxelVisibility(world, g_grid_frame.m_receiver_z) : 1.0;
        const float3 visible_artwork = lerp(far_artwork * far_visibility, near_artwork * near_visibility, near_alpha);
        result += visible_artwork * (g_grid_frame.m_ambient_irradiance / kMaterialPi);
    }

    return float4(result, 1.0);
}

// ------------------------------------------------------------------
// bake and scene receivers
// ------------------------------------------------------------------

[shader("fragment")]
float4 fragmentBackgroundMain(BackgroundVertexOutput input,
    uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    uniform SamplerState.Handle g_sampler) : SV_Target {
    return shadeBackground(input, 0u, 0u, g_textures, g_sampler);
}

// Direct scene composition at the admitted native sample locations. The cached
// single-sample optical backdrop remains the legacy/refraction path only.
[shader("fragment")]
float4 fragmentBackgroundSpatial(BackgroundVertexOutput input, uint sample_index : SV_SampleIndex,
    uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    uniform SamplerState.Handle g_sampler) : SV_Target {
    input.uv = EvaluateAttributeAtSample(input.uv, sample_index);
    return shadeBackground(input, sample_index, g_grid_frame.m_sampling, g_textures, g_sampler);
}

struct BackgroundReactiveOutput {
    float4 color : SV_Target0;
    float reactive : SV_Target1;
};

[shader("fragment")]
BackgroundReactiveOutput fragmentBackgroundReactive(BackgroundVertexOutput input, uint sample_index : SV_SampleIndex,
    uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    uniform SamplerState.Handle g_sampler) {
    input.uv = EvaluateAttributeAtSample(input.uv, sample_index);
    BackgroundReactiveOutput output;
    output.color = shadeBackground(input, sample_index, g_grid_frame.m_sampling, g_textures, g_sampler);
    output.reactive = 0.0;
    return output;
}

[shader("fragment")]
float4 fragmentBackgroundCopy(BackgroundVertexOutput input,
    uniform SamplerState.Handle g_sampler) : SV_Target {
    const float2 extent = max(g_grid_frame.m_raster_extent, float2(1.0));
    float2 uv = clamp(input.uv, 0.5 / extent, 1.0 - 0.5 / extent);
    return g_backdrop.SampleLevel(g_sampler, uv, 0.0);
}
