// ------------------------------------------------------------------
// frozen quarter-area liquid bonds
// ------------------------------------------------------------------
struct BondSite {
    float2 position;
    uint degree;
    uint property;
};
RWStructuredBuffer<BondSite> g_sites;

// 2 sqrt(0.25/pi), rounded inward. A longer bond could span actual air.
static const float kDiameter = 0.56418;
static const float kFixed = 16777216.0;

float2 bondShift<let Freeze : bool>(uint row, Particle p) {
    uint property = g_cold[row].propertyRow;
    bool eligible = p.material == MaterialLiquid && p.volume == 0.25 && property != 0xffffffffu;
    float2 pos = float2(p.positionX, p.positionY);
    if (!eligible) {
        if (Freeze) g_sites[row] = {pos, 0u, 0xffffffffu};
        return 0.0;
    }

    uint degree = 0u, support = 0u;
    if (!Freeze) {
        degree = g_sites[row].degree;
        if (degree == 0u) return 0.0;
        pos = g_sites[row].position;
    }

    int2 sum = 0;
    int2 lower = max(int2(0), int2(floor(pos - kDiameter)) / 6);
    int2 upper = min(int2(g_sparse.width - 1, g_sparse.height - 1) / 6, int2(floor(pos + kDiameter)) / 6);
    for (int y = lower.y; y <= upper.y; ++y) {
        for (int x = lower.x; x <= upper.x; ++x) {
            SparseIndex entry = g_bucketIndex[y * g_sparse.bucketColumns + x];
            if (entry.generation != g_sparse.generation || entry.slot >= g_sparse.bucketCapacity) continue;

            SparseBucket bucket = g_activeBuckets[entry.slot];
            for (uint i = 0; i < bucket.count; ++i) {
                uint other = g_rows[bucket.rowStart + i];
                if (other == row) continue;
                float2 q;
                uint peerDegree = 0u;
                if (Freeze) {
                    if (g_cold[other].propertyRow != property || g_cold[other].volume != 0.25) continue;
                    q = float2(g_hot[other].px, g_hot[other].py);
                } else {
                    BondSite peer = g_sites[other];
                    if (peer.property != property || peer.degree == 0u) continue;
                    q = peer.position;
                    peerDegree = peer.degree;
                }

                float2 delta = q - pos;
                float r2 = dot(delta, delta);
                if (!(r2 > 0.0 && r2 < kDiameter * kDiameter)) continue;
                if (Freeze) {
                    ++degree;
                    // Four disjoint cones, each narrower than a quadrant.
                    if (abs(delta.x) > 1.1 * abs(delta.y)) support |= delta.x > 0.0 ? 1u : 2u;
                    if (abs(delta.y) > 1.1 * abs(delta.x)) support |= delta.y > 0.0 ? 4u : 8u;
                    continue;
                }

                // Signed rest-distance kernel. Both lobes vanish at rest;
                // the compressed branch vanishes again at coincidence.
                float r = sqrt(r2);
                float t = r < 0.5 ? r / 0.5 : (r - 0.5) / (kDiameter - 0.5);
                float shape = (r < 0.5 ? -0.25 : 1.0) * 4.0 * t * (1.0 - t);
                float mass = min(min(p.mass, g_cold[other].mass), 1.0);
                float budget = 0.001 * kFixed * mass / float(max(degree, peerDegree));
                sum += int2(delta * (budget * shape / r));
            }
        }
    }

    if (Freeze) {
        g_sites[row] = {pos, support == 15u ? degree : 0u, property};
        return 0.0;
    }
    return float2(sum) / kFixed / p.mass;
}
