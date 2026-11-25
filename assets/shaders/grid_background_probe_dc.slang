// Background-only DC reader. Terrain, gas and inspection retain their
// point-load bilinear or masked CH readers.
#ifndef PPR_GRID_BACKGROUND_PROBE_DC_SLANG
#define PPR_GRID_BACKGROUND_PROBE_DC_SLANG

#include "world_lighting_ch.slang"

float3 backgroundProbeMean(Texture2D<float4> dc, SamplerState linear_clamp, float2 world_cell_position) {
    const float2 q = world_cell_position * 0.5 - 0.5;
    const float2 base = floor(q);
    const float2 f = q - base;
    const float inverse_edge = 1.0 / float(kFineCHEdge);

    // P1 cross6 (p1_gpu.py, MODE==8): merge the two positive middle
    // weights along each axis; only the cross products of the outer
    // corrections are omitted.
    const float2 a = -0.5 * f * (1.0 - f) * (1.0 - f);
    const float2 d = -0.5 * f * f * (1.0 - f);
    const float2 h = (f + a - 2.0 * d) / (1.0 - a - d);
    const float2 centre = base + 0.5;
    const float3 c = dc.SampleLevel(linear_clamp, (centre + h) * inverse_edge, 0.0).rgb;
    const float3 l = dc.SampleLevel(linear_clamp, (centre + float2(-1.0, h.y)) * inverse_edge, 0.0).rgb;
    const float3 r = dc.SampleLevel(linear_clamp, (centre + float2(2.0, h.y)) * inverse_edge, 0.0).rgb;
    const float3 u = dc.SampleLevel(linear_clamp, (centre + float2(h.x, -1.0)) * inverse_edge, 0.0).rgb;
    const float3 v = dc.SampleLevel(linear_clamp, (centre + float2(h.x, 2.0)) * inverse_edge, 0.0).rgb;

    // DC is one mip. Gather its four central luminances, pad for half
    // rounding, then clamp nonnegative RGB by a single hue-preserving scale.
    const float4 lum = dc.GatherAlpha(linear_clamp, (q + 0.5) * inverse_edge);
    const float lo = max(0.0, min(min(lum.x, lum.y), min(lum.z, lum.w)) * 0.9995 - 3e-8);
    const float hi = max(max(lum.x, lum.y), max(lum.z, lum.w)) * 1.0005 + 3e-8;
    const float3 rgb = max((1.0 - a.x - a.y - d.x - d.y) * c + a.x * l + d.x * r + a.y * u + d.y * v,
        float3(0.0));
    const float y = dot(rgb, kDisplayCHLuminance);
    const float3 bounded = y > 0.0 ? rgb * (clamp(y, lo, hi) / y) : float3(lo);
    return bounded * kChY0;
}

#endif
