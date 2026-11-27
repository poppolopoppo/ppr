// Background-only DC reader. Terrain, gas and inspection retain their
// point-load bilinear or masked CH readers.
#ifndef PPR_GRID_BACKGROUND_PROBE_DC_SLANG
#define PPR_GRID_BACKGROUND_PROBE_DC_SLANG

#include "world_lighting_ch.slang"

// Deterministic cubic B-spline DC reconstruction in grouped four-fetch form, or
// one stratified probe draw when the archived pilot is enabled and the frame word
// carries usable history. Each axis
// folds its four weights into two adjacent spline pairs: the pair mass g is that
// pair's summed weight and the hardware bilinear sampler evaluates the pair at its
// interior boundary, so gx*gy over the four Cartesian samples adds up to the same
// 16-tap sum. The pair position is measured between the clamped pair addresses,
// which reduces to leftIndex + w1/g and (i+1) + w3/g while the two addresses are
// adjacent and keeps a collapsed edge pair on its single texel. A pair with zero
// mass samples its left address rather than dividing by zero.
float3 backgroundProbeMean(Texture2D<float4> dc, SamplerState linear_clamp, float2 world_cell_position,
    uint sampling, int2 raster_pixel, uint raster_sample) {
    // One joint draw replaces the whole footprint when the archived pilot is
    // enabled. The same (u, v) serves every lit layer because the draw depends
    // only on the pixel, the raster sample and the phase. The decoded DC is
    // returned unweighted: the draw already selected the address with probability
    // equal to its spline weight.
    if (kChStochasticProbeDrawEnabled != 0u) {
        int2 stochastic;
        if (chStochasticProbeAddress(world_cell_position, sampling, raster_pixel, raster_sample, stochastic)) {
            return dc.Load(int3(stochastic, 0)).rgb * kChY0;
        }
    }

    const ChSplineAxis axis_x = chSplineAxis(world_cell_position.x);
    const ChSplineAxis axis_y = chSplineAxis(world_cell_position.y);
    const int2 last = int2(int(kFineCHEdge) - 1);

    // Pair (i-1, i) carries w0+w1 and lerps by w1/(w0+w1).
    const int2 left = clamp(int2(axis_x.m_base - 1, axis_y.m_base - 1), int2(0), last);
    const int2 inner = clamp(int2(axis_x.m_base, axis_y.m_base), int2(0), last);
    const float2 mass_left =
        float2(axis_x.m_weights.x + axis_x.m_weights.y, axis_y.m_weights.x + axis_y.m_weights.y);
    const float2 left_lerp = float2(
        mass_left.x > 0.0 ? axis_x.m_weights.y / mass_left.x : 0.0,
        mass_left.y > 0.0 ? axis_y.m_weights.y / mass_left.y : 0.0);
    const float2 left_pair = float2(left) + float2(inner - left) * left_lerp;

    // Pair (i+1, i+2) carries w2+w3 and lerps by w3/(w2+w3).
    const int2 right = clamp(int2(axis_x.m_base + 1, axis_y.m_base + 1), int2(0), last);
    const int2 outer = clamp(int2(axis_x.m_base + 2, axis_y.m_base + 2), int2(0), last);
    const float2 mass_right =
        float2(axis_x.m_weights.z + axis_x.m_weights.w, axis_y.m_weights.z + axis_y.m_weights.w);
    const float2 right_lerp = float2(
        mass_right.x > 0.0 ? axis_x.m_weights.w / mass_right.x : 0.0,
        mass_right.y > 0.0 ? axis_y.m_weights.w / mass_right.y : 0.0);
    const float2 right_pair = float2(right) + float2(outer - right) * right_lerp;

    // Texel centres sit at index + 0.5, so the sampler coordinate adds one half.
    const float2 half_texel_uv = float2(0.5) / float(kFineCHEdge);
    const float2 left_uv = left_pair / float(kFineCHEdge) + half_texel_uv;
    const float2 right_uv = right_pair / float(kFineCHEdge) + half_texel_uv;
    const float3 pair_left_left = dc.SampleLevel(linear_clamp, float2(left_uv.x, left_uv.y), 0.0).rgb;
    const float3 pair_left_right = dc.SampleLevel(linear_clamp, float2(left_uv.x, right_uv.y), 0.0).rgb;
    const float3 pair_right_left = dc.SampleLevel(linear_clamp, float2(right_uv.x, left_uv.y), 0.0).rgb;
    const float3 pair_right_right = dc.SampleLevel(linear_clamp, float2(right_uv.x, right_uv.y), 0.0).rgb;

    return (pair_left_left * (mass_left.x * mass_left.y) + pair_left_right * (mass_left.x * mass_right.y) +
               pair_right_left * (mass_right.x * mass_left.y) + pair_right_right * (mass_right.x * mass_right.y)) *
           kChY0;
}

#endif
