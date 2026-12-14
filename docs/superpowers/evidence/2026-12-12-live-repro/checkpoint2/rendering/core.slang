// Conservative inner envelope of the continuous, normalized kernels.
// Only inspect deficient quarters with four compatible owners. Each added
// subrectangle must lie wholly inside one actual particle, not a bridge
// between disconnected owners. Both the superlevel set and the midplane
// section of the geometry are convex, so the four corners suffice.
float4 particleCoreEnvelope(int2 cell, float2 lower, float2 shift) {
    uint4 labels, rows;
    [unroll]
    for (uint t = 0; t < 4; ++t) {
        int2 texel = cell + int2(t & 1u, t >> 1u);
        uint word = g_particle_label.Load(int3(texel, 0));
        labels[t] = particleFieldMaterial(word);
        rows[t] = particleFieldRow(word);
        if (labels[t] == 0u || labels[t] != labels.x || !(g_particle_base.Load(int3(texel, 0)).a > 0.0))
            return 0.0;
    }
    if (all(rows == rows.x)) return 0.0;

    bool solid = !particleMaterialLiquid(particleRoleVisual(g_terrain_visuals[labels.x]));
    float layer = 0.5 * g_particle_surface.m_slab_thickness;
    float2 world[9];
    [unroll]
    for (uint j = 0; j < 9; ++j) {
        float2 raster = float2(cell) + 0.5 + shift + lower + 0.25 * float2(j % 3u, j / 3u);
        float3 ray, relative;
        if (!particleSurfaceRasterRay(raster, float3(0, 0, layer), ray, relative) || !(ray.z > 0.0))
            return 0.0;
        float distance = relative.z / ray.z;
        if (!(distance > 0.0)) return 0.0;
        world[j] = distance * ray.xy - relative.xy;
    }

    float4 covered = 0.0;
    [loop]
    for (uint i = 0u; i < 4u; ++i) {
        if ((i > 0 && rows[i] == rows.x) || (i > 1 && rows[i] == rows.y) || (i > 2 && rows[i] == rows.z))
            continue;
        ParticleGpu p = g_particles[rows[i]];
        if ((p.m_material_flags_temperature & 0x1fffu) != labels.x || !(p.m_radius_m > 0.0))
            return 0.0;

        ParticleConicMetric metric = particleConic(rows[i]);
        float support = p.m_radius_m * kParticleSurfaceRadiusScale;
        float3 conic = float3(metric.m_a, metric.m_b, metric.m_c) / (support * support);
        float3 shape = solid ? particleConicShape(conic) : float3(0);
        float radius = min(p.m_radius_m, layer);
        float margin[9];
        [unroll]
        for (uint j = 0; j < 9; ++j) {
            float2 d = world[j] - p.m_position;
            float interior = solid ? -particleSolidDistanceQ(particleDensityShapeOffset(d, shape)) :
                                     1.0 - length(d) / radius;
            float density = particleDensityWeight(d, conic, shape, metric.m_sqrt_determinant, solid);
            margin[j] = min(interior, density / kParticleDensityThreshold - 1.0);
        }
        [unroll]
        for (uint k = 0; k < 4; ++k) {
            uint j = (k & 1u) + 3u * (k >> 1u);
            float depth = min(min(margin[j], margin[j+1]), min(margin[j+3], margin[j+4]));
            covered[k] = max(covered[k], smoothstep(0.0001, 0.1, depth));
        }
    }
    return covered;
}
