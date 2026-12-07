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

// Fold adjacent spline weights into a sampler position and a pair mass. The
// two masses are positive throughout a knot interval; clamp the pair addresses
// before interpolating to keep their entire mass at a collapsed edge.
float2 chSplinePairUV(ChSplineAxis axis, out float2 mass) {
    const int last = int(kFineCHEdge) - 1;
    const int2 first = clamp(axis.m_base + int2(-1, 1), 0, last);
    const int2 second = clamp(axis.m_base + int2(0, 2), 0, last);
    mass = axis.m_weights.xz + axis.m_weights.yw;
    const float2 pair = float2(first) + float2(second - first) * (axis.m_weights.yw / mass);
    return (pair + 0.5) / float(kFineCHEdge);
}

// The separable cubic B-spline of the filterable DC field in four hardware
// bilinear fetches. Returns the raw coefficient; angular mean is C0 * Y0.
float3 chSampleSplineDC(Texture2D<float4> dc, SamplerState linear_clamp, ChSplineAxis x, ChSplineAxis y) {
    float2 mass_x, mass_y;
    const float2 u = chSplinePairUV(x, mass_x);
    const float2 v = chSplinePairUV(y, mass_y);

    return dc.SampleLevel(linear_clamp, float2(u.x, v.x), 0.0).rgb * (mass_x.x * mass_y.x) +
           dc.SampleLevel(linear_clamp, float2(u.x, v.y), 0.0).rgb * (mass_x.x * mass_y.y) +
           dc.SampleLevel(linear_clamp, float2(u.y, v.x), 0.0).rgb * (mass_x.y * mass_y.x) +
           dc.SampleLevel(linear_clamp, float2(u.y, v.y), 0.0).rgb * (mass_x.y * mass_y.y);
}

// ------------------------------------------------------------------
// stochastic probe pilot (archived 4x experiment)
// ------------------------------------------------------------------
// Archived STF draw. Production STF is unimplemented and awaits a dedicated
// lighting history. One-draw noise required 61–502 draws for 1-code RMS, while
// composed-colour history held about 7–39 samples and could not converge.
#ifndef PPR_CH_STOCHASTIC_PROBE_DRAW_ENABLED
#define PPR_CH_STOCHASTIC_PROBE_DRAW_ENABLED 0
#endif
static const uint kChStochasticProbeDrawEnabled = PPR_CH_STOCHASTIC_PROBE_DRAW_ENABLED;

// The frame word mirrors GridFrame::m_reserved_sampling0: bits 0-1 are the
// committed reconstruction phase, bit 2 says that frame reconstructed from usable
// temporal history, and bits 8-15 are the accepted-cycle counter. A word without
// bit 2 keeps every reader deterministic.
static const uint kChSamplingPhaseMask = 3u;
static const uint kChSamplingHasHistory = 4u;
static const uint kChSamplingCycleShift = 8u;
static const uint kChSamplingCycleMask = 0xffu;

// Interleaved gradient noise: the standard 2014 screen-space dither. It is an
// analytic low-discrepancy gradient pattern whose value wraps every few pixels, so
// adjacent pixels take large opposite-sign steps instead of independent uniform
// values. That is what removes the single-pixel speckle a per-pixel hash produces.
float chInterleavedGradientNoise(float2 pixel) {
    return frac(52.9829189 * frac(0.06711056 * pixel.x + 0.00583715 * pixel.y));
}

// Spatiotemporal probe draw for one raster sample of one pixel: two interleaved
// gradient taps at decorrelated spatial offsets, both translated by one
// golden-ratio (R2) temporal stride. `frame = 4*cycle + phase` advances on every
// accepted reconstruction frame, and the four raster sample offsets separate the
// samples inside one pixel, which a per-pixel shift cannot do.
//
// This is an approximation of a spatiotemporal blue-noise mask, not the
// Wolfe/SDBN mask: the pattern is deterministic and low-discrepancy with strongly
// anti-correlated neighbours, but its spectrum is analytic rather than optimised,
// so band-limited blue noise is not guaranteed.
float2 chStochasticDraw(int2 raster_pixel, uint raster_sample, uint phase, uint cycle) {
    // The same four raster sample offsets the spatial entries evaluate, so the draw
    // follows the sample position rather than an abstract index.
    static const float2 offsets[4] = {
        float2(0.375, 0.125), float2(0.875, 0.375), float2(0.125, 0.625), float2(0.625, 0.875)};

    const float frame = float(((cycle & kChSamplingCycleMask) * 4u) + (phase & kChSamplingPhaseMask));
    const float2 temporal = frame * float2(0.7548776662, 0.5698402910);
    const float2 pixel = float2(raster_pixel) + offsets[raster_sample & 3u];
    return float2(
        chInterleavedGradientNoise(pixel + temporal),
        chInterleavedGradientNoise(float2(pixel.y + 31.7, pixel.x + 17.3) + temporal.yx));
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
    // Every exit path defines the out parameter so the module compiles without
    // E41018; callers ignore the address whenever this returns false.
    address = int2(0);
    if ((sampling & kChSamplingHasHistory) == 0u) return false;

    const float2 draw = chStochasticDraw(
        raster_pixel, raster_sample, sampling & kChSamplingPhaseMask,
        (sampling >> kChSamplingCycleShift) & kChSamplingCycleMask);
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
