#ifndef PPR_PARTICLE_RECONSTRUCTION_LAYERS
#define PPR_PARTICLE_RECONSTRUCTION_LAYERS

#include "scene_motion.slang"
#include "world_lighting_codec.slang"

// Each record describes one material's disjoint, premultiplied share of a
// native MSAA sample. The main render targets retain the exact blend and depth.
struct ParticleReconstructionLayer {
    float4 m_color;
    float4 m_motion;
};

struct ParticleReconstructionLayers {
    ParticleReconstructionLayer m_first;
    ParticleReconstructionLayer m_second;
    bool m_overflow;
};

uint particleReconstructionKey(float4 motion) {
    return ((uint(motion.x) >> 16u) | ((uint(motion.y) >> 16u) << 8u)) >> 2u;
}

void addParticleReconstructionLayer(
    inout ParticleReconstructionLayers layers, float4 color, float4 motion) {
    const uint key = particleReconstructionKey(motion);
    if (layers.m_first.m_color.a == 0.0 || particleReconstructionKey(layers.m_first.m_motion) == key) {
        if (color.a > layers.m_first.m_color.a) { layers.m_first.m_motion = motion; }
        layers.m_first.m_color += color;
    } else if (layers.m_second.m_color.a == 0.0 || particleReconstructionKey(layers.m_second.m_motion) == key) {
        if (color.a > layers.m_second.m_color.a) { layers.m_second.m_motion = motion; }
        layers.m_second.m_color += color;
    } else {
        layers.m_overflow = true;
    }
}

static const uint4 kParticleReconstructionOverflow = uint4(0u, 0u, 0u, 0xffffffffu);

uint4 packParticleReconstructionLayer(ParticleReconstructionLayer layer) {
    const float4 motion = layer.m_motion;
    const uint confidence = (uint(motion.z) >> 16u) & 255u;
    const uint confidence_rank = uint(round(float(confidence) * (3.0 / 255.0)));
    return uint4(
        packRGB9E5(layer.m_color.rgb / max(layer.m_color.a, 1.0e-8)),
        f32tof16(layer.m_color.a) | ((uint(motion.w) & kMotionDistanceMask) << 16u),
        (uint(motion.x) & 65535u) | (uint(motion.y) << 16u),
        (uint(motion.z) & 65535u) | (particleReconstructionKey(motion) << 16u) | (confidence_rank << 30u));
}

SceneMotionRecord unpackParticleReconstructionMotion(uint4 stored) {
    SceneMotionRecord record = (SceneMotionRecord) 0;
    record.m_delta = float2(f16tof32(stored.z & 65535u), f16tof32(stored.z >> 16u));
    record.m_view_z = f16tof32(stored.w & 65535u);
    record.m_previous_view_z = f16tof32(stored.y >> 16u);
    record.m_coverage = f16tof32(stored.y & 65535u);
    record.m_confidence = float(stored.w >> 30u) / 3.0;
    record.m_key = (stored.w >> 16u) & 16383u;
    record.m_state = record.m_previous_view_z > 0.0 ? kMotionExplicit : kMotionUnmatched;
    return record;
}

#endif
