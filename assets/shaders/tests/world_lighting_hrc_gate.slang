// Test-only representation gate. This isolates an aligned HRC interval chain
// from cone reconstruction, boundary lighting, and the native cross filter.
#include "../world_lighting_codec.slang"
#include "../numeric_status.slang"

// Structured element: precisely three uint32 words, low half first.
struct GateWords {
    uint rg;
    uint bt;
    uint tt;
};

struct GateInterval {
    float3 radiance;
    float3 transmittance;
};

RWStructuredBuffer<GateWords> g_hrc_gate;

uint gateHalf(float value) {
    return packHalf(value) & 0x7fffu;
}

void gateStore(uint index, GateInterval value) {
    const bool invalid = !all(isfinite(value.radiance)) || any(value.radiance < 0.0) ||
                         !all(isfinite(value.transmittance)) ||
                         any(value.transmittance < 0.0) || any(value.transmittance > 1.0);
    const bool overflow = any(value.radiance > 65504.0);
    GateWords packed = {0u, 0u, 0u};
    if (invalid || overflow) {
        numericRecordFailure(0u, invalid ? kNumericInvalidState : kNumericRangeError, index);
    } else {
        packed.rg = gateHalf(value.radiance.r) | (gateHalf(value.radiance.g) << 16u);
        packed.bt = gateHalf(value.radiance.b) | (gateHalf(value.transmittance.r) << 16u);
        packed.tt = gateHalf(value.transmittance.g) | (gateHalf(value.transmittance.b) << 16u);
    }
    g_hrc_gate[index] = packed;
}

GateInterval gateLoad(uint index) {
    GateWords packed = g_hrc_gate[index];
    GateInterval value = {
        float3(unpackHalf(packed.rg & 0xffffu), unpackHalf(packed.rg >> 16u), unpackHalf(packed.bt & 0xffffu)),
        float3(unpackHalf(packed.bt >> 16u), unpackHalf(packed.tt & 0xffffu), unpackHalf(packed.tt >> 16u))
    };
    return value;
}

GateInterval overGate(GateInterval near, GateInterval far) {
    GateInterval value = {
        near.radiance + near.transmittance * far.radiance,
        near.transmittance * far.transmittance
    };
    return value;
}

[shader("compute")]
[numthreads(1, 1, 1)]
void fixedWords() {
    const float half_subnormal = 1.0 / 16777216.0;
    GateInterval ties = {
        float3(1.0 + 1.0 / 2048.0, 1.0 + 3.0 / 2048.0, 1.5 * half_subnormal),
        float3(-0.0, 1.0, half_subnormal)
    };
    GateInterval edge = {
        float3(65504.0, 2.0, 0.5 * half_subnormal),
        float3(0.5, 1.5 * half_subnormal, -0.0)
    };
    GateInterval vacuum = {float3(0.0), float3(1.0)};
    gateStore(0u, ties);
    gateStore(1u, edge);
    gateStore(2u, vacuum);
    for (uint index = 0u; index < 3u; ++index) {
        gateStore(index + 3u, gateLoad(index));
    }
}

[shader("compute")]
[numthreads(1, 1, 1)]
void weakSlab() {
    const float3 sigma = float3(0.00005, 0.00010, 0.00020);
    const float3 source = float3(1.0, 0.75, 0.5);
    // For these weak cells, the quadratic remainder is below 1.4e-12.
    // Avoid cancellation in 1 - exp(-sigma) when computing radiance.
    const float3 absorbed = sigma * (1.0 - 0.5 * sigma);
    GateInterval cell = {source * absorbed, exp(-sigma)};
    GateInterval accumulated = {float3(0.0), float3(1.0)};
    for (uint index = 1u; index <= 4u; ++index) {
        accumulated = overGate(accumulated, cell);
        if (index == 2u || index == 4u) gateStore(index >> 2u, accumulated);
    }

    // With an even, axis-aligned direction and identical adjacent segments,
    // merging is exactly one near-over-far on decoded parents.
    for (uint level = 2u; level < 9u; ++level) {
        DeviceMemoryBarrier();
        GateInterval parent = gateLoad(level - 1u);
        gateStore(level, overGate(parent, parent));
    }
}
