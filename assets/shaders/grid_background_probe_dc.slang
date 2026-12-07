// Background-only DC reader. Terrain, gas and inspection use their own CH readers.
#ifndef PPR_GRID_BACKGROUND_PROBE_DC_SLANG
#define PPR_GRID_BACKGROUND_PROBE_DC_SLANG

#include "world_lighting_ch.slang"

// Deterministic cubic B-spline DC reconstruction in grouped four-fetch form, or
// one stratified probe draw when the archived pilot is enabled and the frame word
// carries usable history.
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

    return chSampleSplineDC(dc, linear_clamp, chSplineAxis(world_cell_position.x),
        chSplineAxis(world_cell_position.y)) * kChY0;
}

// ------------------------------------------------------------------
// side-selected cubic DC
// ------------------------------------------------------------------

StructuredBuffer<HrcProbeExclusion> g_hrc_probe_exclusion;

void accumulateBackgroundProbe(float3 colour, float weight, inout float3 reference,
    inout float3 difference, inout float mass) {
    // Measure against the first admitted colour so side selection reproduces
    // a constant field exactly for every mask.
    if (mass == 0.0) reference = colour;
    difference += weight * (colour - reference);
    mass += weight;
}

float3 backgroundProbeExclusion(Texture2D<float4> dc, SamplerState linear_clamp, float2 position,
    out float mass) {
    const ChSplineAxis x = chSplineAxis(position.x);
    const ChSplineAxis y = chSplineAxis(position.y);
    const int2 end = int2(int(kFineCHEdge) - 1);
    const int2 receiver = int2(floor(position));
    float3 reference = float3(0.0);
    float3 difference = float3(0.0);
    uint alias_taps = 0u;
    float alias_mass = 0.0;
    bool all_aliases = true;
    mass = 0.0;

    for (uint j = 0u; j < 4u; ++j) {
        for (uint i = 0u; i < 4u; ++i) {
            const float weight = x.m_weights[i] * y.m_weights[j];
            if (weight <= 0.0) continue;
            const int2 tap = clamp(int2(x.m_base + int(i) - 1, y.m_base + int(j) - 1), int2(0), end);
            const HrcProbeExclusion record = g_hrc_probe_exclusion[tap.x + int(kFineCHEdge) * tap.y];
            const bool alias_dc = (record.sideA.y >> 16u) != 0u;
            all_aliases = all_aliases && alias_dc;

            const int2 relative = receiver - (tap * 2 - 3);
            if (any(relative < 0) || any(relative >= 8)) continue;
            const uint lane = uint(relative.x + 8 * relative.y);
            const uint side = (record.selectors[lane / 16u] >> ((lane % 16u) * 2u)) & 3u;
            if (side == 0u) continue;

            if (alias_dc) {
                alias_taps |= 1u << (j * 4u + i);
                alias_mass += weight;
                continue;
            }

            const uint2 packed = side == 1u ? record.sideA : record.sideB;
            const float3 coefficient = f16tof32(uint3(packed.x & 0xffffu, packed.x >> 16u, packed.y & 0xffffu));
            accumulateBackgroundProbe(coefficient * kChY0, weight, reference, difference, mass);
        }
    }

    // When all supports are open, the grouped footprint is the only DC read.
    // For mixed support, read just the admitted aliases of the masked footprint.
    if (all_aliases) {
        mass = alias_mass;
        return backgroundProbeMean(dc, linear_clamp, position, 0u, int2(0), 0u);
    }

    while (alias_taps != 0u) {
        const uint lane = uint(firstbitlow(alias_taps));
        alias_taps &= alias_taps - 1u;
        const uint i = lane % 4u;
        const uint j = lane / 4u;
        const int2 tap = clamp(int2(x.m_base + int(i) - 1, y.m_base + int(j) - 1), int2(0), end);
        const float3 colour = dc.Load(int3(tap, 0)).rgb * kChY0;
        accumulateBackgroundProbe(colour, x.m_weights[i] * y.m_weights[j], reference, difference, mass);
    }

    // An open receiver's own probe selects its component, so mass >= (23/48)^2.
    return reference + difference / mass;
}

#endif
