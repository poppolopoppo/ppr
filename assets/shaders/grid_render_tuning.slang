#ifndef PPR_GRID_RENDER_TUNING_SLANG
#define PPR_GRID_RENDER_TUNING_SLANG

// CPU GridRenderTuning: three 16-byte rows in the grid, slab and backdrop frames.
struct GridRenderTuning {
    float m_headlight_strength;
    float m_headlight_radius;
    float m_headlight_falloff;
    float m_relief_depth;
    float m_rim_reach;
    float m_backdrop_occlusion;
    float m_refraction_strength;
    float m_subsurface_strength;
    float m_dispersion_strength;
    float m_particle_radius;
    float m_particle_threshold;
    uint m_padding2;
};

// Offset and radius are both measured in visible window widths.
float cameraSpotBeam(float2 offset, GridRenderTuning tuning) {
    const float radius = tuning.m_headlight_radius;
    const float distanceSquared = dot(offset, offset) / (radius * radius);
    if (distanceSquared >= 1.0)
        return 0.0;

    // Remove the remaining exponential tail at the rim without dimming the centre.
    const float falloff = tuning.m_headlight_falloff;
    const float rim = exp2(-falloff);
    const float beam = (exp2(-falloff * distanceSquared) - rim) / (1.0 - rim);
    return tuning.m_headlight_strength * beam;
}

#endif
