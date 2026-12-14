// Four-story lab only. All non-gas rows share one centre plane. Require
// equal radii (same front envelope), matching role and a full owner ring.
bool interior(uint row) {
    if (g_particle_prepare.orientationOwned == 0u) return false;
    PresentationRow p = g_packed[row];
    if (!(p.radius > 0) || (p.material_flags_temperature & 4096u) != 0u) return false;
    float2 centre = p.position / g_particle_prepare.cellMetres;
    int2 cell = int2(floor(centre));
    if (any(cell < 1) || any(cell >= int(kParticleNativeEdge)-1)) return false;
    [loop]
    for (int j = -1; j <= 1; ++j) {
        for (int i = -1; i <= 1; ++i) {
            int2 c = cell + int2(i,j);
            uint id = g_best_row[uint(c.y)*kParticleNativeEdge+uint(c.x)];
            if (id >= g_particle_prepare.count || particleFillTap(c) < 0.75) return false;
            PresentationRow q = g_packed[id];
            if (q.radius != p.radius || ((q.material_flags_temperature ^ p.material_flags_temperature) & 65535u) != 0u)
                return false;
        }
    }
    // A row-local search may miss witnesses; absence never authorizes widening.
    uint mask = 0u;
    [loop]
    for (uint id = row - min(row,128u); id < min(row+129u,g_particle_prepare.count); ++id) {
        PresentationRow q = g_packed[id];
        float2 d = q.position / g_particle_prepare.cellMetres - centre;
        if (dot(d,d) > 0.25 || id == row) continue;
        if (q.radius != p.radius || ((q.material_flags_temperature ^ p.material_flags_temperature) & 65535u) != 0u)
            return false;
        if (abs(d.x) > 2.0 * abs(d.y)) mask |= d.x > 0 ? 1u : 2u;
        if (abs(d.y) > 2.0 * abs(d.x)) mask |= d.y > 0 ? 4u : 8u;
    }
    return mask == 15u;
}
