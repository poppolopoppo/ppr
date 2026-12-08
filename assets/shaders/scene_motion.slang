#ifndef PPR_SCENE_MOTION
#define PPR_SCENE_MOTION

// RGBA32Float carries exact numeric integers in XYZ. This keeps arbitrary
// metadata bits out of float NaN/denormal encodings on the render target.
static const uint kMotionLegacy = 0u;
static const uint kMotionExplicit = 1u;
static const uint kMotionUnmatched = 2u;
static const uint kMotionStaticOverlay = 3u;
static const uint kMotionBackdropKey = 1u;
static const uint kMotionStaticKey = 2u;
static const uint kMotionIneligibleKey = 3u;
static const float kMotionFullOverlay = -33554432.0;
// Previous view distance is nonnegative, leaving the FP16 sign bit free.
static const uint kMotionMixedMaterialBit = 0x8000u;
static const uint kMotionDistanceMask = 0x7fffu;

struct SceneMotionRecord {
    float2 m_delta;
    float m_view_z;
    float m_previous_view_z;
    float m_coverage;
    float m_confidence;
    uint m_key;
    uint m_state;
    bool m_mixed_material;
};

bool validMotionDepth(float view_z) {
    return view_z > 0.0 && view_z <= 65504.0;
}

float4 packSceneMotion(SceneMotionRecord record) {
    if (!validMotionDepth(record.m_view_z)) { record.m_view_z = 0.0; }
    if (record.m_state == kMotionExplicit &&
        (!all(abs(record.m_delta) <= 65504.0) || !validMotionDepth(record.m_previous_view_z))) {
        record.m_state = kMotionUnmatched;
    }

    if (record.m_state != kMotionExplicit) {
        record.m_delta = float2(0.0);
        record.m_previous_view_z = 0.0;
    }

    const uint confidence = uint(round(255.0 * saturate(record.m_confidence)));
    const uint coverage = max(1u, uint(round(255.0 * saturate(record.m_coverage))));
    const uint meta = (confidence << 16u) | (record.m_key << 2u) | record.m_state;
    const uint3 words = uint3(f32tof16(record.m_delta.x), f32tof16(record.m_delta.y), f32tof16(record.m_view_z));
    const uint3 bytes = (uint3(meta, meta >> 8u, meta >> 16u) & 255u) << 16u;
    const uint mixed = record.m_mixed_material ? kMotionMixedMaterialBit : 0u;
    const uint previous = (coverage << 16u) | mixed | f32tof16(record.m_previous_view_z);
    return float4(float3(words | bytes), float(previous));
}

float packSceneMotionOverlay(float view_z, float opacity) {
    const uint depth = validMotionDepth(view_z) ? f32tof16(view_z) : 0u;
    // A full replacement ignores the old XYZ lanes even when the pass can
    // only write W. The four-unit spacing is exact in this float range.
    if (opacity >= 1.0) { return kMotionFullOverlay - 4.0 * float(depth); }

    const uint confidence = max(1u, uint(round(255.0 * saturate(opacity))));
    return -1.0 - float((confidence << 16u) | depth);
}

SceneMotionRecord unpackSceneMotion(float4 stored) {
    SceneMotionRecord record = (SceneMotionRecord) 0;
    if (stored.w <= kMotionFullOverlay) {
        record.m_state = kMotionStaticOverlay;
        record.m_key = kMotionStaticKey;
        record.m_view_z = f16tof32(uint((kMotionFullOverlay - stored.w) * 0.25));
        record.m_coverage = 1.0;
        record.m_confidence = 1.0;
        return record;
    }

    const uint3 words = uint3(stored.xyz);
    if (all(words == 0u)) { return record; }

    if (stored.w < 0.0) {
        const uint overlay = uint(-1.0 - stored.w);
        record.m_state = kMotionStaticOverlay;
        record.m_key = kMotionStaticKey;
        record.m_view_z = f16tof32(overlay & 65535u);
        record.m_coverage = float(overlay >> 16u) / 255.0;
        record.m_confidence = 1.0;
        return record;
    }

    const uint3 bytes = words >> 16u;
    const uint meta = bytes.x | (bytes.y << 8u) | (bytes.z << 16u);
    record.m_state = meta & 3u;
    record.m_key = (meta >> 2u) & 16383u;
    record.m_confidence = float(meta >> 16u) / 255.0;
    record.m_delta = float2(f16tof32(words.x & 65535u), f16tof32(words.y & 65535u));
    record.m_view_z = f16tof32(words.z & 65535u);
    const uint previous = uint(stored.w);
    record.m_previous_view_z = f16tof32(previous & kMotionDistanceMask);
    record.m_coverage = float(previous >> 16u) / 255.0;
    record.m_mixed_material = (previous & kMotionMixedMaterialBit) != 0u;
    return record;
}

#endif
