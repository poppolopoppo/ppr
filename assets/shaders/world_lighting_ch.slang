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

// ------------------------------------------------------------------
// stochastic probe pilot (4x with usable history only)
// ------------------------------------------------------------------
// The frame word mirrors GridFrame::m_reserved_sampling0: bits 0-1 are the
// committed reconstruction phase and bit 2 says that frame reconstructed from
// usable temporal history. A word without bit 2 keeps every reader deterministic.
static const uint kChSamplingPhaseMask = 3u;
static const uint kChSamplingHasHistory = 4u;

// 4-bit reversal: an exact, cheap stratification order for the sixteen draws.
uint chReverse4Bits(uint value) {
    value = ((value & 0x5u) << 1u) | ((value & 0xau) >> 1u);
    value = ((value & 0x3u) << 2u) | ((value & 0xcu) >> 2u);
    return value;
}

// Xorshift-multiply integer hash; used only to salt the per-pixel shifts.
uint chHash(uint value) {
    value ^= value >> 16u;
    value *= 0x7feb352du;
    value ^= value >> 15u;
    value *= 0x846ca68bu;
    value ^= value >> 16u;
    return value;
}

// Independent [0,1) shift from one salted integer hash.
float chHashShift(uint seed) {
    return float(chHash(seed) >> 8u) * (1.0 / 16777216.0);
}

// Stratified sixteen-point probe draw for one raster sample of one pixel. The key
// is n = 4*phase + sample: the phase is the committed reconstruction phase and the
// sample is that fragment's raster MSAA sample id, normalised with & 3 because it
// is a raster sample index and not a sequence index. One coordinate takes the
// 4-bit-reversed stratum, the other the forward one, and two salted per-pixel
// shifts decorrelate neighbouring pixels. This is a stratified set of sixteen
// points per pixel over four frames, not a blue-noise claim.
float2 chStratifiedDraw(int2 raster_pixel, uint raster_sample, uint phase) {
    const uint index = 4u * phase + (raster_sample & 3u);
    const uint salt = chHash(uint(raster_pixel.x) ^ (uint(raster_pixel.y) << 16u));
    const float shift_x = chHashShift(salt ^ 0x9e3779b9u);
    const float shift_y = chHashShift(salt ^ 0x85ebca6bu);
    return float2(
        frac((float(index) + 0.5) / 16.0 + shift_x),
        frac((float(chReverse4Bits(index)) + 0.5) / 16.0 + shift_y));
}

// Index of the first cumulative spline weight greater than `value`, with the last
// entry as the fallback. The draw therefore selects an address with probability
// exactly equal to that address's spline weight, so the selected tap is returned
// unweighted: dividing by its probability cancels the weight.
uint chSplineSelect(float4 weights, float value) {
    float cumulative = weights.x;
    if (value < cumulative) return 0u;
    cumulative += weights.y;
    if (value < cumulative) return 1u;
    cumulative += weights.z;
    if (value < cumulative) return 2u;
    return 3u;
}

// Resolves the pilot key into one probe address. It returns false when the frame
// has no usable history, which keeps the caller on the deterministic footprint.
// Only the probe address is stochastic: the receiver position, the parallax-shifted
// lighting position and every other shading input stay deterministic.
bool chStochasticProbeAddress(
    float2 world_cell_position, uint sampling, int2 raster_pixel, uint raster_sample, out int2 address) {
    if ((sampling & kChSamplingHasHistory) == 0u) return false;

    const float2 draw = chStratifiedDraw(raster_pixel, raster_sample, sampling & kChSamplingPhaseMask);
    const ChSplineAxis axis_x = chSplineAxis(world_cell_position.x);
    const ChSplineAxis axis_y = chSplineAxis(world_cell_position.y);
    const int2 last = int2(int(kFineCHEdge) - 1);
    address = clamp(
        int2(axis_x.m_base - 1 + int(chSplineSelect(axis_x.m_weights, draw.x)),
            axis_y.m_base - 1 + int(chSplineSelect(axis_y.m_weights, draw.y))),
        int2(0), last);
    return true;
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
