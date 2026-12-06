#ifndef PPR_GRID_VISUAL_SLANG
#define PPR_GRID_VISUAL_SLANG

// CPU GridTerrainVisual: 128 bytes. Texture indices identify resident
// descriptor slots. Scalar padding keeps SPIR-V std430 stride identical.
struct GridVisual {
    uint m_material_id;
    uint m_color_rgba;
    uint m_texture_index;
    float m_texture_period_m;
    uint m_reserved_geometry;
    float m_filtered_mean_r;
    float m_filtered_mean_g;
    float m_filtered_mean_b;
    uint m_normal_texture_index;
    float m_metallic;
    float m_roughness;
    float m_opacity;
    float3 m_emissive_rgb;
    float m_emissive_strength;
    float m_ior;
    float m_normal_scale;
    float m_refraction_depth_m;
    uint m_surface_flags;
    uint m_transport_model;
    float m_sigma_r_per_m, m_sigma_g_per_m, m_sigma_b_per_m;
    float m_particle_opacity;
    float m_particle_sigma_r_per_m, m_particle_sigma_g_per_m, m_particle_sigma_b_per_m;
    uint m_surface_texture_index;
    float m_height_scale_m;
    float m_roughness_reference;
    uint m_reserved_surface;
};

static const uint kSurfaceOpticalBlend = 1u;
static const uint kSurfaceTextureRepeat = 2u;
static const uint kSurfaceParticleSolid = 4u;
static const uint kSurfaceParticleLiquid = 8u;
// Only particle shading substitutes this form; intact terrain keeps the base row.
static const uint kSurfaceParticleForm = 16u;
static const uint kSurfaceOctNormal = 0x20u;

#endif
