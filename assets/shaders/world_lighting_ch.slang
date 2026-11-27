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
// Deterministic cubic B-spline reconstruction of the published Format C display
// field. For each axis the probe coordinate p = world/2-0.5 selects the integer
// base i = floor(p) and the fraction t = p-i; the four weights below apply to the
// addresses i-1, i, i+1, i+2 and always sum to one. The weights are formed BEFORE
// the addresses clamp, so a footprint that leaves the field collapses onto
// duplicated edge addresses that keep their full probability mass and a constant
// field stays constant. There is no spline prefilter: the published values are
// the samples, so this reconstructs that field and never reweights its meaning.
float4 chSplineWeights(float t) {
    const float t2 = t * t;
    const float t3 = t2 * t;
    return float4(
        (1.0 - t) * (1.0 - t) * (1.0 - t) / 6.0,
        (4.0 - 6.0 * t2 + 3.0 * t3) / 6.0,
        (1.0 + 3.0 * t + 3.0 * t2 - 3.0 * t3) / 6.0,
        t3 / 6.0);
}

// Per-axis footprint of that kernel: the integer base i and the four weights for
// i-1..i+2 in x/y/z/w order.
struct ChSplineAxis {
    int m_base;
    float4 m_weights;
};

ChSplineAxis chSplineAxis(float world_cell_position) {
    const float probe = world_cell_position * 0.5 - 0.5;
    const int base = int(floor(probe));

    ChSplineAxis axis;
    axis.m_base = base;
    axis.m_weights = chSplineWeights(probe - float(base));
    return axis;
}

// Fine-probe field sample at a continuous world-cell position. Fine probe
// centres sit at (probe+0.5)*2 native cells, so the probe coordinate is
// position/2-0.5. Decoded DC is interpolated in FP32 with ordinary bilinear
// weights and clamped edge indices (the weights still sum to one), then scaled
// by Y0. No additional pi, cosine, normal, roughness or Fresnel factor applies.
// This is a view of the published field, not a pixel-exact preview of the
// display reconstruction: between knots the cubic reader and this one differ.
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
