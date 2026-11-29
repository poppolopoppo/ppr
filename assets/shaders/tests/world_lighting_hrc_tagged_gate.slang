// Qualification fixtures for the shared HRC interval codec.
#include "../world_lighting_hrc_interval.slang"

RWStructuredBuffer<TaggedWords> g_hrc_gate;

void writeTagged(uint index, TaggedRay value) {
    g_hrc_gate[index] = encodeTagged(0u, index, value);
}

TaggedRay readTagged(uint index) {
    return decodeTagged(0u, index, g_hrc_gate[index]);
}

void traceTaggedColumn(uint first, float3 sigma, float3 source) {
    const TaggedRay cell = integrateCell(sigma, source, 1.0, false);
    TaggedRay integrated = integrateCell(sigma, source, 0.0, false);
    for (uint index = 1u; index <= 4u; ++index) {
        integrated = overTagged(integrated, cell);
        if (index == 2u || index == 4u) writeTagged(first + (index >> 2u), integrated);
    }

    for (uint level = 2u; level < 9u; ++level) {
        // The isolated fixture uses one invocation for separate stored stages.
        DeviceMemoryBarrier();
        const TaggedRay parent = readTagged(first + level - 1u);
        writeTagged(first + level, overTagged(parent, parent));
    }
}

[shader("compute")]
[numthreads(1, 1, 1)]
void taggedWords() {
    const float subnormal = 1.0 / 16777216.0;
    writeTagged(0u, referenceT(
        float3(1.0 + 1.0 / 2048.0, 1.0 + 3.0 / 2048.0, 1.5 * subnormal),
        float3(-0.0, 1.0, subnormal)));
    writeTagged(1u, referenceT(float3(65504.0, 2.0, -0.0), float3(0.5, 1.0 - subnormal, 1.5 * subnormal)));
    writeTagged(2u, referenceT(
        float3(0.0), float3(0.5 - 1.0 / 4096.0, 0.5 + 1.0 / 4096.0, 0.5 + 1.0 / 16384.0)));
    writeTagged(3u, referenceT(
        float3(0.0), float3(0.5 * subnormal, 1.0 - 2.0 * subnormal, 0.5 - 1.0 / 8192.0)));

    DeviceMemoryBarrier();
    for (uint index = 0u; index < 4u; ++index) {
        writeTagged(index + 4u, readTagged(index));
    }
}

[shader("compute")]
[numthreads(1, 1, 1)]
void taggedPaths() {
    traceTaggedColumn(0u, float3(0.00005, 0.00010, 0.00020), float3(1.0, 0.75, 0.5));
    traceTaggedColumn(9u, float3(0.003, 0.006, 0.012), float3(0.25, 0.5, 1.0));
    writeTagged(19u, referenceT(float3(0.0), float3(1.0 / 8192.0, 3.0 / 16384.0, 1.0 / 4096.0)));
    writeTagged(20u, referenceT(float3(256.0, 128.0, 64.0), float3(1.0)));
    writeTagged(22u, integrateCell(float3(0.0), float3(0.0), 1.0, true));
    writeTagged(24u, referenceT(float3(0.25, 0.5, 0.75), float3(0.125, 0.75, 0.25)));
    writeTagged(25u, referenceT(float3(1.0, 0.125, 0.375), float3(0.875, 0.25, 0.75)));

    DeviceMemoryBarrier();
    writeTagged(18u, overTagged(readTagged(7u), readTagged(16u)));
    writeTagged(21u, overTagged(readTagged(19u), readTagged(20u)));
    writeTagged(23u, overTagged(readTagged(22u), readTagged(20u)));
    writeTagged(26u, blendTagged(0u, 26u, readTagged(24u), readTagged(25u), float2(0.25, 0.75)));

    DeviceMemoryBarrier();
    writeTagged(27u, overTagged(readTagged(26u), readTagged(9u)));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void taggedNoncanonical() {
    TaggedWords words = {0u, 0xb8000000u, 0u};
    strictTaggedWords(0u, 0u, words);
    writeTagged(0u, decodeTagged(0u, 0u, words));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void taggedInvalidMagnitude() {
    TaggedWords words = {0u, 0u, 0xfc003801u};
    strictTaggedWords(0u, 0u, words);
    writeTagged(0u, decodeTagged(0u, 0u, words));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void taggedInvalidWeight() {
    const TaggedRay vacuum = referenceT(float3(0.0), float3(1.0));
    writeTagged(0u, blendTagged(0u, 0u, vacuum, vacuum, float2(0.25, 0.5)));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void taggedInvalidT() {
    const TaggedRay value = referenceT(float3(0.0), float3(1.0001, 0.0, 1.0));
    strictTaggedRay(0u, 0u, value);
    writeTagged(0u, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void taggedOverflow() {
    const TaggedRay value = referenceT(float3(65504.5, 0.0, 0.0), float3(1.0));
    strictTaggedRay(0u, 0u, value);
    writeTagged(0u, value);
}
