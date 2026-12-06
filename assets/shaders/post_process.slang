// ------------------------------------------------------------------
// resolved-size post-processing: bloom combine and attributed AgX
// ------------------------------------------------------------------
// Runs at the resolved content extent after world reconstruction. It consumes
// the immutable resolved scene view and the pass-owned bloom chain, then writes
// display-linear RGBA16F. AgX supplies the bracket colors for this treatment;
// scene/history stays unexposed, and presentation never tonemaps again.

#include "display_agx.slang"
#include "exposure_fusion_common.slang"

struct PostProcessParameters {
    uint m_width;
    uint m_height;
    float m_bloom_intensity;
    float m_manual_ev;
    uint m_bloom_enabled;
    float m_fusion_strength;
    float m_short_exposure;
    float m_highlight_start;
};
ConstantBuffer<PostProcessParameters> g_post;

Texture2D<float4> g_scene;
Texture2D<float4> g_bloom;
// 1x1 adapted EV offset around the manual exposure. Manual mode binds a zero
// offset texture, so the total exposure remains exp2(manual EV).
Texture2D<float4> g_exposure;
Texture2D<float4> g_fused_lightness;
uniform SamplerState.Handle g_linear;

struct PostProcessVertexOutput {
    float4 position : SV_Position;
};

[shader("vertex")]
PostProcessVertexOutput vertexPostProcess(uint vertex : SV_VertexID) {
    float2 uv = float2((vertex << 1u) & 2u, vertex & 2u);
    PostProcessVertexOutput output;
    output.position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return output;
}

[shader("fragment")]
float4 fragmentPostProcess(PostProcessVertexOutput input) : SV_Target {
    uint2 extent = max(uint2(g_post.m_width, g_post.m_height), uint2(1u, 1u));
    uint2 pixel = min(uint2(input.position.xy), extent - 1u);
    float2 uv = (float2(pixel) + 0.5) / float2(extent);

    float3 combined = g_scene.Load(int3(pixel, 0)).rgb;
    if (g_post.m_bloom_enabled != 0u) {
        // One bilinear bloom-0 tap at the resolved picture resolution. The FP32
        // combination preserves signed intermediates until the display boundary.
        combined += g_post.m_bloom_intensity * g_bloom.SampleLevel(g_linear, uv, 0.0).rgb;
    }

    float adapted = g_exposure.Load(int3(0, 0, 0)).x;
    float exposure = exp2(g_post.m_manual_ev + adapted);
    const float3 base = displayAgxPunchy(combined, exposure);
    if (g_post.m_fusion_strength == 0.0)
        return float4(base, 1.0);

    const float mid = fusionLightness(base);
    const float shoulderStart = g_post.m_highlight_start;
    if (mid <= shoulderStart)
        return float4(base, 1.0);

    const float3 shortColor = displayAgxPunchy(combined, exposure * g_post.m_short_exposure);
    const float shortLightness = fusionLightness(shortColor);
    if (shortLightness >= mid)
        return float4(base, 1.0);

    // Apply the multiscale correction where the coarse brackets represent this
    // pixel. Across an HDR edge, the coarse sample can describe mostly the
    // neighboring cell; fall back smoothly to the pixel's own bracket blend.
    const float3 coarse = g_fused_lightness.SampleLevel(g_linear, uv, 0.0).xyz;
    const float2 lightness = float2(mid, shortLightness);
    const float local = lerp(mid, shortLightness, fusionShortWeight(lightness));
    const float coarseCorrection = coarse.z * fusionRangeWeight(lightness, coarse.xy);

    // Well-exposedness can favor the short bracket faster than either bracket
    // brightens. Limit that drop with a monotonic shoulder that joins the
    // untouched midtones at unit slope.
    const float excess = mid - shoulderStart;
    const float shoulder = shoulderStart + excess / (1.0 + 3.0 * excess);
    const float recovered = clamp(local + coarseCorrection, max(shortLightness, shoulder), mid);

    // Apply the fused lightness while preserving the metered bracket's hue.
    // The scale can only darken a channel, even for saturated highlights.
    const float scale = recovered / mid;
    return float4(base * lerp(1.0, scale * scale, g_post.m_fusion_strength), 1.0);
}
