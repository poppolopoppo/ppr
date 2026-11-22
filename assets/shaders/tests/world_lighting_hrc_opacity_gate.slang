// Test-only HRC opacity representation. No pass or material path loads this.
#include "../world_lighting_codec.slang"
#include "../numeric_status.slang"

struct OpacityWords {
    uint rg;
    uint bo;
    uint oo;
};

struct OpacityRay {
    float3 radiance;
    float3 opacity;
};

RWStructuredBuffer<OpacityWords> g_hrc_gate;

bool validUnit(float3 value) {
    return all(isfinite(value)) && all(value >= 0.0) && all(value <= 1.0);
}

uint roundNonnegativeHalf(float value) {
    return packHalf(value) & 0x7fffu;
}

uint halfPair(float low, float high) {
    return roundNonnegativeHalf(low) | (roundNonnegativeHalf(high) << 16u);
}

void writeOpacity(uint index, OpacityRay value) {
    const bool invalid = !validUnit(value.opacity) || !all(isfinite(value.radiance)) || any(value.radiance < 0.0);
    const bool overflow = any(value.radiance > 65504.0);
    OpacityWords packed = {0u, 0u, 0u};
    if (invalid || overflow) {
        numericRecordFailure(0u, invalid ? kNumericInvalidState : kNumericRangeError, index);
    } else {
        packed.rg = halfPair(value.radiance.r, value.radiance.g);
        packed.bo = halfPair(value.radiance.b, value.opacity.r);
        packed.oo = halfPair(value.opacity.g, value.opacity.b);
    }
    g_hrc_gate[index] = packed;
}

OpacityRay readOpacity(uint index) {
    OpacityWords words = g_hrc_gate[index];
    OpacityRay value = {
        float3(unpackHalf(words.rg & 0xffffu), unpackHalf(words.rg >> 16u), unpackHalf(words.bo & 0xffffu)),
        float3(unpackHalf(words.bo >> 16u), unpackHalf(words.oo & 0xffffu), unpackHalf(words.oo >> 16u))
    };
    return value;
}

void writeReferenceT(uint index, float3 l, float3 t) {
    if (!validUnit(t)) {
        numericRecordFailure(0u, kNumericInvalidState, index);
        t = float3(0.0);
    }
    OpacityRay value = {l, 1.0 - t};
    writeOpacity(index, value);
}

OpacityRay overOpacity(OpacityRay near, OpacityRay far) {
    const float3 t = 1.0 - near.opacity;
    OpacityRay value = {near.radiance + t * far.radiance, near.opacity + t * far.opacity};
    return value;
}

OpacityRay nativeCell(float3 sigma, float3 source, float length, bool opaque) {
    if (length == 0.0) {
        OpacityRay vacuum = {float3(0.0), float3(0.0)};
        return vacuum;
    }
    if (opaque) {
        OpacityRay surface = {source, float3(1.0)};
        return surface;
    }

    // -expm1(-x) through x^5. At the cutoff the alternating-series
    // remainder is at most 0.015625^6/720, below 2e-14.
    const float3 x = sigma * length;
    const float3 series = x * (1.0 + x * (-0.5 + x * (1.0 / 6.0 + x * (-1.0 / 24.0 + x / 120.0))));
    const float3 opacity = select(x <= 0.015625, series, 1.0 - exp(-x));
    OpacityRay value = {source * opacity, opacity};
    return value;
}

void traceColumn(uint first, uint levels, float3 sigma, float3 source) {
    const OpacityRay cell = nativeCell(sigma, source, 1.0, false);
    OpacityRay integrated = nativeCell(sigma, source, 0.0, false);
    for (uint index = 1u; index <= 4u; ++index) {
        integrated = overOpacity(integrated, cell);
        if (index == 2u || index == 4u) writeOpacity(first + (index >> 2u), integrated);
    }

    for (uint level = 2u; level < levels; ++level) {
        // Several stored stages share this test invocation; force visibility
        // of the parent UAV store before decoding it.
        DeviceMemoryBarrier();
        const OpacityRay parent = readOpacity(first + level - 1u);
        writeOpacity(first + level, overOpacity(parent, parent));
    }
}

[shader("compute")]
[numthreads(1, 1, 1)]
void opacityWords() {
    const float subnormal = 1.0 / 16777216.0;
    OpacityRay ties = {
        float3(1.0 + 1.0 / 2048.0, 1.0 + 3.0 / 2048.0, 1.5 * subnormal), float3(-0.0, 1.0, subnormal)
    };
    OpacityRay edge = {
        float3(65504.0, 2.0, 0.5 * subnormal), float3(0.5, 1.5 * subnormal, -0.0)
    };
    writeOpacity(0u, ties);
    writeOpacity(1u, edge);
    writeOpacity(2u, nativeCell(float3(0.0), float3(0.0), 0.0, true));
    const OpacityRay opaque = nativeCell(float3(0.0), float3(0.0), 1.0, true);
    writeReferenceT(3u, opaque.radiance, float3(1.0 - opaque.opacity.r, 1.0 / 4096.0, 3.0 / 8192.0));

    DeviceMemoryBarrier();
    for (uint index = 0u; index < 4u; ++index) {
        writeOpacity(index + 4u, readOpacity(index));
    }
}

[shader("compute")]
[numthreads(1, 1, 1)]
void opacityPaths() {
    traceColumn(0u, 9u, float3(0.00005, 0.00010, 0.00020), float3(1.0, 0.75, 0.5));
    traceColumn(9u, 8u, float3(0.003, 0.006, 0.012), float3(0.25, 0.5, 1.0));

    DeviceMemoryBarrier();
    const OpacityRay weak = readOpacity(7u);
    const OpacityRay strong = readOpacity(16u);
    writeOpacity(17u, overOpacity(weak, strong));
    writeOpacity(18u, overOpacity(strong, weak));
    writeReferenceT(20u, float3(0.0), float3(1.0 / 8192.0, 3.0 / 16384.0, 1.0 / 4096.0));
    writeReferenceT(21u, float3(256.0, 128.0, 64.0), float3(1.0));

    DeviceMemoryBarrier();
    const OpacityRay first = readOpacity(17u);
    const OpacityRay second = readOpacity(18u);
    const OpacityRay weighted = {
        0.25 * first.radiance + 0.75 * second.radiance, 0.25 * first.opacity + 0.75 * second.opacity
    };
    writeOpacity(19u, weighted);
    writeOpacity(22u, overOpacity(readOpacity(20u), readOpacity(21u)));
}
