#include "grid_background_world.slang"
#include "world_lighting_codec.slang"
#include "grid_background_coverage.slang"
#include "grid_background_probe_dc.slang"

// ------------------------------------------------------------------
// background frame and lighting bindings
// ------------------------------------------------------------------
Texture2D<float4> g_fine_ch_dc;
SamplerState g_background_dc_sampler;

// Same 352-byte per-slot frame mirror as GridPass::GridFrame. Row vectors,
// +Y-up world coordinates and [0,1] depth; no backend-specific transform.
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

// ------------------------------------------------------------------
// aerial perspective
// ------------------------------------------------------------------
// Layers composite from the farthest (order 0) to the nearest (order 3). A
// progressive luminance gain stands in for height fog: distant structure loses
// light before the near silhouettes, lowering the background wash before bloom
// and tone mapping without changing each layer's own contrast. Tune the single
// floor here; the nearest layer always keeps its authored brightness.
static const float kBackgroundFogFloor = 0.30;

float backgroundFogGain(uint order) {
    return lerp(1.0, kBackgroundFogFloor, float(3u - min(order, 3u)) / 3.0);
}

struct GridFrame {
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
    uint m_has_resolved_cells;
    float m_material_gradient_scale_x;
    float m_material_gradient_scale_y;
    uint m_reserved_sampling1;
    uint m_reserved_sampling2;
    float4 m_ambient_irradiance;
};
ConstantBuffer<GridFrame> g_grid_frame;
Texture2D<float4> g_backdrop;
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

float4 linearTint(uint rgba) {
    float4 color = float4((rgba >> 24u) & 255u, (rgba >> 16u) & 255u,
        (rgba >> 8u) & 255u, rgba & 255u) / 255.0;
    color.rgb = select(color.rgb <= 0.04045, color.rgb / 12.92,
        pow((color.rgb + 0.055) / 1.055, float3(2.4)));
    return color;
}

// Catmull-Rom reconstruction uses nine hardware bilinear taps: three along
// each axis (the left texel, the interpolated middle pair, the right texel).
// The shared wrap sampler keeps the support continuous across repeated
// texture boundaries, including negative world coordinates.
float4 sampleBackground(DescriptorHandle<Texture2D<float4>> texture, SamplerState.Handle sampler,
    float2 uv, float2 dx, float2 dy) {
    uint width, height;
    nonuniform(texture).GetDimensions(width, height);
    float2 extent = float2(width, height);
    float footprint = max(length(dx * extent), length(dy * extent));
    if (footprint >= 1.0) {
        return nonuniform(texture).SampleGrad(sampler, uv, dx, dy);
    }

    float2 sample_pos = uv * extent;
    float2 center = floor(sample_pos - 0.5) + 0.5;
    float2 f = sample_pos - center;
    float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    float2 w3 = f * f * (-0.5 + 0.5 * f);
    float2 w12 = w1 + w2;
    float2 offset12 = w2 / max(w12, 1.0e-6);
    float2 texel0 = (center - 1.0) / extent;
    float2 texel3 = (center + 2.0) / extent;
    float2 texel12 = (center + offset12) / extent;

    float4 result = 0.0;
    result += nonuniform(texture).SampleLevel(sampler, float2(texel0.x, texel0.y), 0.0) * (w0.x * w0.y);
    result += nonuniform(texture).SampleLevel(sampler, float2(texel12.x, texel0.y), 0.0) * (w12.x * w0.y);
    result += nonuniform(texture).SampleLevel(sampler, float2(texel3.x, texel0.y), 0.0) * (w3.x * w0.y);
    result += nonuniform(texture).SampleLevel(sampler, float2(texel0.x, texel12.y), 0.0) * (w0.x * w12.y);
    result += nonuniform(texture).SampleLevel(sampler, float2(texel12.x, texel12.y), 0.0) * (w12.x * w12.y);
    result += nonuniform(texture).SampleLevel(sampler, float2(texel3.x, texel12.y), 0.0) * (w3.x * w12.y);
    result += nonuniform(texture).SampleLevel(sampler, float2(texel0.x, texel3.y), 0.0) * (w0.x * w3.y);
    result += nonuniform(texture).SampleLevel(sampler, float2(texel12.x, texel3.y), 0.0) * (w12.x * w3.y);
    result += nonuniform(texture).SampleLevel(sampler, float2(texel3.x, texel3.y), 0.0) * (w3.x * w3.y);
    result = float4(max(result.rgb, 0.0), saturate(result.a));
    if (footprint <= 0.75) {
        return result;
    }

    // Fade back to the existing gradient/mip filter as the texture approaches
    // minification, avoiding a sudden reconstruction change at one texel/pixel.
    float4 filtered = nonuniform(texture).SampleGrad(sampler, uv, dx, dy);
    return lerp(result, filtered, smoothstep(0.75, 1.0, footprint));
}

// ------------------------------------------------------------------
// shared background incident
// ------------------------------------------------------------------
// The probe field is sampled once per background pixel at the receiver's
// unshifted world position (the same coordinate the terrain reader uses), and
// that single incident value is shared by every parallax layer. Each layer keeps
// its own parallax-shifted texture coordinate, alpha and order.
StructuredBuffer<HrcMediumRecord> g_hrc_medium;

float3 backgroundIncident(Texture2D<float4> dc, SamplerState linear_clamp, float2 world_cells,
    uint sampling, int2 raster_pixel, uint raster_sample) {
    // Admissibility and spline weights use the same unshifted receiver.
    const int2 cell = int2(floor(world_cells));
    if (g_background_coverage.probeExclusionAvailable != 0u &&
        !hrcMediumIsSolid(g_hrc_medium[cell.x + 1024 * cell.y])) {
        float mass;
        return backgroundProbeExclusion(dc, linear_clamp, world_cells, mass);
    }

    return backgroundProbeMean(dc, linear_clamp, world_cells, sampling, raster_pixel, raster_sample);
}

// `sampling` is the grid frame's reconstruction sampling word: zero keeps the
// deterministic probe footprint, and a nonzero key makes every lit layer share one
// stratified joint draw for this pixel and raster sample. The single-sample optical
// bake passes zero because it is not part of the 4x accumulation.
float4 shadeBackground(BackgroundVertexOutput input, uint lightingSample, uint sampling,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    SamplerState.Handle g_sampler) {
    const bool lit = g_grid_frame.m_has_resolved_cells != 0u && g_grid_frame.m_camera_ortho != 0u;
    const int2 raster_pixel = int2(floor(input.position.xy));
    const uint raster_sample = lightingSample == 0u ? 0u : lightingSample - 1u;
    float2 world;
    if (lit) {
        // A lit view never substitutes the near-plane fallback: an unvalidated
        // receiving point has no field position to sample and stays black.
        if (!backgroundReceivingPointAt(input.uv, g_grid_frame.m_inverse_view_projection, world)) {
            return float4(0.0, 0.0, 0.0, 1.0);
        }
    } else {
        world = backgroundWorldAt(input.uv, g_grid_frame.m_inverse_view_projection);
    }

    float2 dx = ddx(world), dy = ddy(world);

    // Only native scene samples reject coverage. Capture gradients first so
    // surviving parallax layers retain their original texture footprint.
    // The single-sample optical bake always passes lightingSample == 0.
    if (lightingSample != 0u && backgroundCoveredByOpaqueTerrain(world / g_grid_frame.m_cell_size_m)) discard;

    const float cell = g_grid_frame.m_cell_size_m;
    const float2 world_cells = world / cell;
    if (lit) {
        if (any(world_cells < 0.0) || any(world_cells >= 1024.0)) return float4(0.0, 0.0, 0.0, 1.0);
    }

    float3 incident = float3(0.0);
    if (lit) {
        incident = backgroundIncident(
            g_fine_ch_dc, g_background_dc_sampler, world_cells, sampling, raster_pixel, raster_sample);
    }

    float3 result = float3(0.0);
    [unroll]
    for (uint index = 0u; index < 4u; ++index) {
        BackgroundLayer layer = g_grid_frame.m_layers[index];
        float2 uv = (world - g_grid_frame.m_camera_origin * (1.0 - layer.m_parallax_factor)) / layer.m_repeat_period_m;
        float4 texel = sampleBackground(g_textures[layer.m_texture_index], g_sampler,
            uv, dx / layer.m_repeat_period_m, dy / layer.m_repeat_period_m);
        float4 tint = linearTint(layer.m_color_rgba);
        float alpha = index == 0u ? 1.0 : saturate(texel.a * tint.a);
        // The backdrop contract is exactly grayscale. BC7 stores RGB channels
        // independently, so reconstruct one scalar after decode instead of
        // trusting the three channels to stay equal.
        float luma = dot(texel.rgb, float3(0.2126, 0.7152, 0.0722));
        float3 radiance = float3(luma) * tint.rgb;
        radiance *= backgroundFogGain(layer.m_order);
        if (lit) {
            radiance *= incident;
        }
        result = lerp(result, radiance, alpha);
    }
    return float4(result, 1.0);
}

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
    return shadeBackground(input, sample_index + 1u, g_grid_frame.m_reserved_sampling0, g_textures, g_sampler);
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
    output.color=shadeBackground(input,sample_index+1u,g_grid_frame.m_reserved_sampling0,g_textures,g_sampler);
    output.reactive=0;
    return output;
}

[shader("fragment")]
float4 fragmentBackgroundCopy(BackgroundVertexOutput input,
    uniform SamplerState.Handle g_sampler) : SV_Target {
    float2 extent = max(g_grid_frame.m_viewport.zw, float2(1.0));
    float2 uv = clamp(input.uv, 0.5 / extent, 1.0 - 0.5 / extent);
    return g_backdrop.SampleLevel(g_sampler, uv, 0.0);
}
