// ------------------------------------------------------------------
// quarter-resolution exposure and well-exposedness pyramid
// ------------------------------------------------------------------

#include "display_agx.slang"
#include "exposure_fusion_common.slang"

struct FusionParameters {
    uint m_width;
    uint m_height;
    float m_manual_ev;
    uint m_levels;
    float m_bloom_intensity;
    uint m_bloom_enabled;
    float m_short_exposure;
    uint m_reserved1;
};
ConstantBuffer<FusionParameters> g_fusion;

Texture2D<float4> g_scene;
Texture2D<float4> g_exposure;
Texture2D<float4> g_bloom;
Texture2D<float4> g_fusion_source;
[[vk::image_format("rgba16f")]]
RWTexture2D<float4> g_fusion_target;
uniform SamplerState.Handle g_linear;

[shader("compute")][numthreads(8, 8, 1)]
void seedExposureFusion(uint3 id : SV_DispatchThreadID) {
    uint2 extent;
    g_fusion_target.GetDimensions(extent.x, extent.y);
    if (any(id.xy >= extent))
        return;

    // Center the four bilinear taps on the same normalized grid used for
    // reconstruction. At exact 4:1 scale they average the full 4x4 footprint.
    // Clamp in valid-rectangle coordinates before normalizing for the backing.
    uint2 backing;
    g_scene.GetDimensions(backing.x, backing.y);
    const float2 valid = float2(g_fusion.m_width, g_fusion.m_height);
    const float2 footprint = valid / float2(extent);
    const float2 center = (float2(id.xy) + 0.5) * footprint;
    float3 average = float3(0.0);
    [unroll]
    for (uint y = 0u; y < 2u; ++y) {
        [unroll]
        for (uint x = 0u; x < 2u; ++x) {
            const float2 offset = (float2(x, y) - 0.5) * footprint * 0.5;
            const float2 tap = clamp(center + offset, 0.5, valid - 0.5);
            average += g_scene.SampleLevel(g_linear, tap / float2(backing), 0.0).rgb;
            if (g_fusion.m_bloom_enabled != 0u) {
                average += g_fusion.m_bloom_intensity * g_bloom.SampleLevel(g_linear, tap / valid, 0.0).rgb;
            }
        }
    }
    average *= 0.25;

    const float exposure = exp2(g_fusion.m_manual_ev + g_exposure.Load(int3(0, 0, 0)).x);
    const float2 lightness = float2(
        fusionLightness(displayAgxPunchy(average, exposure)),
        fusionLightness(displayAgxPunchy(average, exposure * g_fusion.m_short_exposure)));
    g_fusion_target[id.xy] = float4(lightness, fusionShortWeight(lightness), 0.0);
}

[shader("compute")][numthreads(8, 8, 1)]
void reduceExposureFusion(uint3 id : SV_DispatchThreadID) {
    uint2 extent;
    g_fusion_target.GetDimensions(extent.x, extent.y);
    if (any(id.xy >= extent))
        return;

    uint2 source_extent;
    g_fusion_source.GetDimensions(source_extent.x, source_extent.y);
    // Binomial [1,3,3,1]/8 per axis at exact 2:1, sampled on the normalized
    // grid so odd levels and one-texel axes remain centered.
    const float2 uv = (float2(id.xy) + 0.5) / float2(extent);
    const float2 offset = 0.75 / float2(source_extent);
    const float4 sum = g_fusion_source.SampleLevel(g_linear, uv + float2(-offset.x, -offset.y), 0.0) +
        g_fusion_source.SampleLevel(g_linear, uv + float2(offset.x, -offset.y), 0.0) +
        g_fusion_source.SampleLevel(g_linear, uv + float2(-offset.x, offset.y), 0.0) +
        g_fusion_source.SampleLevel(g_linear, uv + offset, 0.0);
    g_fusion_target[id.xy] = sum * 0.25;
}

// ------------------------------------------------------------------
// blend signed detail bands at their own spatial scale
// ------------------------------------------------------------------

[shader("compute")][numthreads(8, 8, 1)]
void reconstructExposureFusion(uint3 id : SV_DispatchThreadID) {
    uint2 extent;
    g_fusion_target.GetDimensions(extent.x, extent.y);
    if (any(id.xy >= extent))
        return;

    const float2 uv = (float2(id.xy) + 0.5) / float2(extent);
    float3 finer = g_fusion_source.Load(int3(id.xy, 0)).xyz;
    const float2 base = finer.xy;
    float correction = 0.0;
    for (uint level = 1u; level < g_fusion.m_levels; ++level) {
        const float3 coarser = g_fusion_source.SampleLevel(g_linear, uv, float(level)).xyz;
        // The signed Laplacian blend telescopes to the base blend plus the
        // change in weight at each coarser scale, times its bracket difference.
        // Reject that correction when the coarser lightness crosses an edge.
        correction += (coarser.z - finer.z) * (coarser.y - coarser.x) * fusionRangeWeight(base, coarser.xy);
        finer = coarser;
    }

    g_fusion_target[id.xy] = float4(base, correction, 0.0);
}
