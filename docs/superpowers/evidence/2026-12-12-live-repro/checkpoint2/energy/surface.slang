// ------------------------------------------------------------------
// frozen thin-interface quadrature on the first transfer only
// ------------------------------------------------------------------
// A diameter of physical contact, not the rendering support. Require two
// opposed contacts and reject transverse support. A mask avoids any
// dependency on the order of the sparse row permutation.
int2 sheetAxis(uint row, float2 position) {
    uint property = g_cold[row].propertyRow;
    if (property == 0xffffffffu) return 0;

    uint occupied = 0u;
    int2 lo = max(int2(0), int2(floor(position - 0.75)) / 6);
    int2 hi = min(int2(g_sparse.width - 1, g_sparse.height - 1) / 6, int2(floor(position + 0.75)) / 6);
    for (int y = lo.y; y <= hi.y; ++y) {
        for (int x = lo.x; x <= hi.x; ++x) {
            SparseIndex entry = g_bucketIndex[y * g_sparse.bucketColumns + x];
            if (entry.generation != g_sparse.generation || entry.slot >= g_sparse.bucketCapacity) continue;

            SparseBucket bucket = g_activeBuckets[entry.slot];
            for (uint i = 0; i < bucket.count; ++i) {
                uint other = g_rows[bucket.rowStart + i];
                if (other == row) continue;

                float2 d = float2(g_hot[other].px, g_hot[other].py) - position;
                float r2 = dot(d, d);
                if (r2 >= 0.75 * 0.75) continue;
                if (g_cold[other].propertyRow != property || g_cold[other].volume != 0.25 || r2 < 1e-8)
                    return 0;

                float2 a = abs(d);
                uint axis = a.y < 0.41421356 * a.x ? 0u : (a.x < 0.41421356 * a.y ? 1u :
                            (d.x * d.y > 0.0 ? 2u : 3u));
                uint bit = 1u << axis;
                occupied |= bit;
                if (countbits(occupied & 15u) > 1u) return 0;

                if (r2 < 0.56418 * 0.56418)
                    occupied |= (axis == 1u ? d.y : d.x) > 0.0 ? 16u : 32u;
            }
        }
    }

    if ((occupied & 48u) != 48u) return 0;
    if ((occupied & 1u) != 0u) return int2(1, 0);
    if ((occupied & 2u) != 0u) return int2(0, 1);
    return int2(1, (occupied & 4u) != 0u ? 1 : -1);
}

void addSurfaceMomentum(int2 node, int2 origin, float2 momentum, uint row) {
    int2 local = node - origin;
    uint at = (uint(local.y) * 8 + uint(local.x)) * 4;
    uint address = (uint(node.y) * g_parameters.gridWidth + uint(node.x)) * 4;
    scatterChecked(at, address, momentum.x, row, 0u);
    scatterChecked(at + 1, address + 1, momentum.y, row, 1u);
}

void scatterSurfaceEnergy(uint row, Particle p, Weights weights, int2 origin) {
    if (p.material != MaterialLiquid || p.volume != 0.25) return;
    // The ordinary scatter reports any invalid stencil.
    if (any(weights.base < origin) || any(weights.base + 2 >= origin + 8)) return;
    int2 e = sheetAxis(row, float2(p.positionX, p.positionY));
    if (all(e == 0)) return;

    // Two exposed half-cell faces per sample. Lump their length to grid
    // edges with positive quadratic support at both endpoints.
    float total = 0.0;
    for (int i = 0; i < 9; ++i) {
        int2 a = int2(i % 3, i / 3), b = a + e;
        if (any(b < 0) || any(b >= 3)) continue;
        total += min(weights.w[a.x].x * weights.w[a.y].y, weights.w[b.x].x * weights.w[b.y].y);
    }
    if (!(total > 0.0)) return;

    float length2 = float(dot(float2(e), float2(e)));
    float dt = g_parameters.deltaTime;
    float tension = 8.0 * dt * dt / (total * length2);
    float quantum = rcp(float(g_parameters.fixedPointMultiplier));
    for (int i = 0; i < 9; ++i) {
        int2 a = int2(i % 3, i / 3), b = a + e;
        if (any(b < 0) || any(b >= 3)) continue;
        float weight = min(weights.w[a.x].x * weights.w[a.y].y, weights.w[b.x].x * weights.w[b.y].y);
        float supported = weight * p.mass - quantum;
        if (supported < 1.0e-5) continue;

        // At most two incident edges per particle/node. Cap the scalar
        // once before applying opposite signs, never clip endpoints apart.
        float scalar = min(weight * tension, 0.00025 * supported * rsqrt(length2));
        float2 impulse = scalar * float2(e);
        addSurfaceMomentum(weights.base + a, origin, impulse, row);
        addSurfaceMomentum(weights.base + b, origin, -impulse, row);
    }
}
