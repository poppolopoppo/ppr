// ------------------------------------------------------------------
// circular-harmonic basis, weighted fitting and angular mean
// ------------------------------------------------------------------
// Orthonormal circular basis approved for the fine CH field:
//
//   Y0       = 1/sqrt(2*pi)
//   Yc_m     = cos(m*theta)/sqrt(pi)
//   Ys_m     = sin(m*theta)/sqrt(pi), m=1..4
//   L(theta) = C0*Y0 + sum(Cc_m*Yc_m + Cs_m*Ys_m)
//
// Sample fitting normalizes the quadrature weight, subtracts the mean before
// the AC projection so sample density cannot leak into the harmonic, and
// applies the Lanczos window sinc(m*pi/5) exactly once. Loading, interpolating
// and blending decoded coefficients never re-apply the window.
//
// This include declares no resource of its own. Readers pass their display
// publication explicitly; fitting and feedback do not depend on its layout.
#ifndef PPR_WORLD_LIGHTING_CH_SLANG
#define PPR_WORLD_LIGHTING_CH_SLANG

#include "world_lighting_codec.slang"

static const uint kFineCHEdge = 512u;
static const float kChY0 = 0.39894228040143267794;      // 1/sqrt(2*pi)
static const float kChInvSqrtPi = 0.56418958354775628694; // 1/sqrt(pi)

// ------------------------------------------------------------------
// display-field reconstruction
// ------------------------------------------------------------------
// The Format C display DC readers reconstruct the field with a partial smoothstep
// warp of the fraction inside the probe pair: s = f + 0.5*(f*f*(3-2f) - f), a
// fixed tension of one half baked into this helper (no runtime toggle). Probe
// centres (f=0), halfway seams (f=0.5) and therefore the 50% crossing of a
// straight step are fixed points; intermediate values move toward the nearer
// probe, which narrows the transition without the negative outer weights that
// ring. The clamped 2x2 footprint and the bilinear weight sum are unchanged, and
// with s = f the mapping reduces exactly to plain bilinear weights. Signed AC
// keeps the plain fraction, and angularMean (gas/inspection) stays plain
// bilinear, so an inspection using it is not a pixel-exact oracle for displayed
// DC between knots.
float chWarpFraction(float fraction) {
    const float smooth = fraction * fraction * (3.0 - 2.0 * fraction);
    return fraction + 0.5 * (smooth - fraction);
}

// Warped texel-centre coordinate of the display DC field for a continuous
// world-cell position. Probe p sits at world cell 2*p+1, so p = world/2-0.5;
// the pair base stays floor(p) and only the fraction inside that pair is
// warped. The result is separable per axis and, for s = f, equals world/2.
float2 chWarpProbePosition(float2 world_cell_position) {
    const float2 probe = world_cell_position * 0.5 - 0.5;
    const float2 base = floor(probe);
    const float2 fraction = probe - base;
    return base + float2(chWarpFraction(fraction.x), chWarpFraction(fraction.y)) + 0.5;
}

// Fine-probe field sample at a continuous world-cell position. Fine probe
// centres sit at (probe+0.5)*2 native cells, so the probe coordinate is
// position/2-0.5. Decoded DC is interpolated in FP32 with ordinary bilinear
// weights and clamped edge indices (the weights still sum to one), then scaled
// by Y0. No additional pi, cosine, normal, roughness or Fresnel factor applies.
float3 angularMean(Texture2D<float4> dc, float2 world_cell_position) {
    float2 fine = world_cell_position * 0.5 - 0.5;
    int2 base = int2(floor(fine));
    float2 fraction = fine - float2(base);
    int2 last = int2(int(kFineCHEdge) - 1);

    float3 result = float3(0.0);
    for (uint tap = 0u; tap < 4u; ++tap) {
        int2 offset = int2(int(tap % 2u), int(tap / 2u));
        float weight =
            (offset.x == 0 ? 1.0 - fraction.x : fraction.x) * (offset.y == 0 ? 1.0 - fraction.y : fraction.y);
        if (weight <= 0.0) continue;

        int2 index = clamp(base + offset, int2(0), last);
        result += dc.Load(int3(index, 0)).rgb * weight;
    }

    return result * kChY0;
}

CH loadDisplayCH(Texture2D<float4> dc, StructuredBuffer<PackedDisplayCHAC> ac, int2 index) {
    return unpackDisplayCH(dc.Load(int3(index, 0)).rgb, ac[index.y * int(kFineCHEdge) + index.x]);
}

#endif
