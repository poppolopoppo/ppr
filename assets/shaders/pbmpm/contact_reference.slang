// Test-only untiled ring traversal. The CPU mirror supplies the unpacked case
// indices; both searches read the canonical geometry words.

StructuredBuffer<uint> g_reference_masks;

ContourCase referenceTerrainCase(int2 cell) {
    return contourCase(g_reference_masks[uint(cell.y) * g_environment.terrainWidth + uint(cell.x)]);
}

void referenceNearestInCell(int2 cell, int2 home, float2 fraction, inout float bestSquared, inout float2 bestVector) {
    if (!terrainCellValid(cell)) return;

    ContourCase shape = referenceTerrainCase(cell);
    for (uint index = 0u; index < shape.edgeCount; ++index) {
        float2 a, edge;
        contourChord(shape, index, a, edge);
        float t;
        float2 nearest = terrainNearestOffset((float2(cell - home) + a) - fraction, edge, t);
        float distanceSquared = dot(nearest, nearest);
        if (distanceSquared < bestSquared) {
            bestSquared = distanceSquared;
            bestVector = nearest;
        }
    }
}

// ------------------------------------------------------------------
// frozen complete contour ring traversal
// ------------------------------------------------------------------

bool referenceTerrainBandFeature(float2 local, out TerrainFeature feature) {
    float epsilon = terrainEpsilon();
    return terrainIncidentFeature(local, feature) <= epsilon * epsilon;
}

Contact referenceTerrainContact(float2 p, uint node, uint particle) {
    Contact result = {false, 0.0, float2(0.0), float2(0.0)};
    if (g_environment.hasTerrain == 0u) return result;

    float2 local = p - terrainOrigin();
    TerrainFeature feature;
    if (referenceTerrainBandFeature(local, feature)) {
        result.collides = true;
        result.point = feature.point;
        return result;
    }

    if (!terrainInDomain(local)) return result;

    int2 home = terrainHome(local);
    float2 fraction = local - float2(home);
    if (!containsTerrain(referenceTerrainCase(home), fraction)) return result;

    float bestSquared = 3.402823466e38;
    float2 bestVector = float2(0.0);
    uint extent = max(g_environment.terrainWidth, g_environment.terrainHeight);
    for (int radius = 0; radius <= int(extent); ++radius) {
        // Only the new ring is visited. Segments stay inside their owning unit
        // cells, so distance to the unvisited square complement is a lower bound.
        for (int x = home.x - radius; x <= home.x + radius; ++x) {
            referenceNearestInCell(int2(x, home.y - radius), home, fraction, bestSquared, bestVector);
            if (radius != 0) referenceNearestInCell(int2(x, home.y + radius), home, fraction, bestSquared, bestVector);
        }

        for (int y = home.y - radius + 1; y < home.y + radius; ++y) {
            referenceNearestInCell(int2(home.x - radius, y), home, fraction, bestSquared, bestVector);
            referenceNearestInCell(int2(home.x + radius, y), home, fraction, bestSquared, bestVector);
        }

        if (bestSquared != 3.402823466e38) {
            float innerFraction = min(min(fraction.x, 1.0 - fraction.x), min(fraction.y, 1.0 - fraction.y));
            float lower = downPositive(downPositive(float(radius) + innerFraction));
            // Search termination only. L1 bounds the distance to this valid
            // point on the segment, without a sqrt/division accuracy premise.
            // Admitted extents keep integer + XY32 offsets exact.
            float allowance = 8.0 * 1.192092896e-7 * (float(extent) + 3.0);
            float upper = abs(bestVector.x) + abs(bestVector.y);
            upper = asfloat(asuint(upper) + 1u);
            upper += allowance;
            upper = asfloat(asuint(upper) + 1u);
            if (upper <= lower) break;
        }
    }

    if (bestSquared == 3.402823466e38) {
        recordError(16u, node, 0xffffffffu, particle);
        return result;
    }

    result.collides = true;
    result.penetration = sqrt(bestSquared);
    result.normal = result.penetration == 0.0 ? float2(0.0) : -bestVector / result.penetration;
    result.point = p + bestVector;
    return result;
}
