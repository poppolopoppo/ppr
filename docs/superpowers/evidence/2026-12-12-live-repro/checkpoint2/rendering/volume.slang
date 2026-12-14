// Optional sparse scalar view. Each 8x8 page has four 32-bit words/node.
// The header lives in the last reserved row of the publication buffer.
ByteAddressBuffer g_volume;
ConstantBuffer<uint4> g_volume_view;

float nodeVolume(int2 node, uint4 grid, uint4 pages) {
    if (any(node < 0) || any(uint2(node) >= grid.xy)) return 0.0;
    uint key = (node.y >> 3) * grid.z + (node.x >> 3);
    uint2 entry = g_volume.Load2(pages.x + 8u * key);
    if (entry.x != grid.w || entry.y >= pages.z) return 0.0;

    uint lane = (node.y & 7) * 8 + (node.x & 7);
    int value = asint(g_volume.Load(pages.y + (entry.y * 64 + lane) * 16 + 12));
    return max(0, value) / float(pages.w);
}

float4 volumeContour(int2 cell, float2 shift, float4 density) {
    if (g_volume_view.x == 0u || all(density > kParticleDensityThreshold) || !any(density > 0.0))
        return density;

    uint4 rows;
    uint material = 0;
    [unroll]
    for (uint t = 0; t < 4; ++t) {
        int2 xy = cell + int2(t & 1, t >> 1);
        uint word = g_particle_label.Load(int3(xy, 0));
        uint id = particleFieldMaterial(word);
        if (id == 0u || (t != 0u && id != material) || !(g_particle_base.Load(int3(xy, 0)).a > 0))
            return density;
        rows[t] = particleFieldRow(word);
        material = id;
    }
    if (all(rows == rows.x)) return density;

    uint header = g_volume_view.x;
    if (any(g_volume.Load2(header + 32) != g_volume_view.yz)) return density;
    uint4 grid = g_volume.Load4(header);
    uint4 pages = g_volume.Load4(header + 16);
    if (grid.w == 0u || pages.w == 0u) return density;

    float3 ray, relative;
    float layer = 0.5 * g_particle_surface.m_slab_thickness;
    if (!particleSurfaceRasterRay(float2(cell) + 1.0 + shift, float3(0,0,layer), ray, relative))
        return density;
    float2 world = (relative.z / ray.z) * ray.xy - relative.xy;
    float2 pos = world / g_grid_frame.m_cell_size_m + asfloat(g_volume_view.w) - 0.5;
    int2 base = int2(floor(pos));
    float2 f = frac(pos);
    float2 v0 = float2(nodeVolume(base, grid, pages), nodeVolume(base + int2(1,0), grid, pages));
    float2 v1 = float2(nodeVolume(base + int2(0,1), grid, pages), nodeVolume(base + 1, grid, pages));
    float2 v = lerp(v0, v1, f.y);
    float confidence = smoothstep(0.125, 0.5, lerp(v.x, v.y, f.x));

    // Same contour and marker union. No support outside the selected band.
    return max(density, confidence * 2.0 * kParticleDensityThreshold);
}
