// Engine contour/body extensions. The upstream static-shape path stays separate.
// Included after the source types and checked integer/error helpers.
#include "../terrain_numeric.h"

// ------------------------------------------------------------------
// canonical word decode and biased dual addressing
// ------------------------------------------------------------------

ConstantBuffer<Environment> g_environment;
StructuredBuffer<uint> g_terrain_masks;
StructuredBuffer<uint> g_terrain_boundary_tiles;
StructuredBuffer<uint> g_contour_words;
StructuredBuffer<BodyBoundary> g_bodies;

int2 contourPoint32(uint index) {
    uint word = g_contour_words[64u + index];
    return int2(word & 255u, (word >> 8u) & 255u);
}

float2 contourPoint(uint index) {
    return float2(contourPoint32(index)) / 32.0;
}

ContourCase contourCase(uint mask) {
    uint first = mask * 4u;
    return {g_contour_words[first], g_contour_words[first + 1u],
        g_contour_words[first + 2u], g_contour_words[first + 3u]};
}

uint contourTriangleWord(ContourCase shape, uint ordinal) {
    return g_contour_words[84u + shape.firstTriangle + ordinal];
}

uint contourChordWord(ContourCase shape, uint ordinal) {
    return g_contour_words[150u + shape.firstEdge + ordinal];
}

void contourChord(ContourCase shape, uint ordinal, out float2 a, out float2 edge) {
    uint word = contourChordWord(shape, ordinal);
    a = contourPoint(word & 255u);
    edge = contourPoint((word >> 8u) & 255u) - a;
}

float cross2(float2 a, float2 b) { return a.x * b.y - a.y * b.x; }

float2 terrainOrigin() {
    return float2(g_environment.terrainOriginX, g_environment.terrainOriginY);
}

float2 terrainExtent() {
    return float2(g_environment.terrainWidth, g_environment.terrainHeight);
}

int terrainHomeAxis(float local, uint width) {
    // The environment stores the origin of biased dual 0, half a cell before
    // the native world origin. Synthetic one-dual fixtures have no seams.
    if (width <= 1u) return 0;
    return pprTerrainDualAddress(local - 0.5, 1.0, int(width - 1u)) + 1;
}

int2 terrainHome(float2 local) {
    return int2(terrainHomeAxis(local.x, g_environment.terrainWidth),
        terrainHomeAxis(local.y, g_environment.terrainHeight));
}

bool terrainCellValid(int2 cell) {
    return all(cell >= int2(0)) && cell.x < int(g_environment.terrainWidth) && cell.y < int(g_environment.terrainHeight);
}

bool terrainTileHasBoundary(int2 cell) {
    if (!terrainCellValid(cell)) return false;

    uint columns = (g_environment.terrainWidth + 7u) / 8u;
    uint tile = (uint(cell.y) / 8u) * columns + uint(cell.x) / 8u;
    return ((g_terrain_boundary_tiles[tile >> 5u] >> (tile & 31u)) & 1u) != 0u;
}

uint terrainMask(uint index) {
    return pprTerrainCaseNibble(g_terrain_masks[index >> 3u], index);
}

ContourCase terrainCase(int2 cell) {
    return contourCase(terrainMask(uint(cell.y) * g_environment.terrainWidth + uint(cell.x)));
}

bool containsTerrain(ContourCase shape, float2 fraction) {
    for (uint index = 0u; index < shape.triangleCount; ++index) {
        uint word = contourTriangleWord(shape, index);
        float2 a = contourPoint(word & 255u);
        float2 b = contourPoint((word >> 8u) & 255u);
        float2 c = contourPoint((word >> 16u) & 255u);
        float ab = cross2(b - a, fraction - a);
        float bc = cross2(c - b, fraction - b);
        float ca = cross2(a - c, fraction - c);
        if (ab >= 0.0 && bc >= 0.0 && ca >= 0.0) return true;
    }

    return false;
}

bool terrainInDomain(float2 local) {
    return all(isfinite(local)) && all(local >= float2(0.0)) && all(local < terrainExtent());
}

// ------------------------------------------------------------------
// incident chord distances and the certification band
// ------------------------------------------------------------------

float terrainEpsilon() {
    float2 magnitude = abs(terrainOrigin()) + terrainExtent() + 1.0;
    float scale = max(1.0, max(magnitude.x, magnitude.y));
    return 4.0 * (asfloat(asuint(scale) + 1u) - scale);
}

float2 terrainNearestOffset(float2 fromQuery, float2 edge, out float fraction) {
    fraction = clamp(dot(-fromQuery, edge) / dot(edge, edge), 0.0, 1.0);
    return fromQuery + fraction * edge;
}

float terrainIncidentFeature<let BandOnly : bool>(float2 local, float epsilon, out TerrainFeature feature) {
    feature = {int2(0), 0u, 0.0, float2(0.0)};
    float bestSquared = 3.402823466e38;
    if ((g_environment.reserved & 1u) == 0u || !all(isfinite(local)) ||
        any(local < -1.0) || any(local > terrainExtent() + 1.0)) return bestSquared;

    int2 home = terrainHome(local);
    int2 first = home - 1;
    int2 last = home + 1;
    if (BandOnly) {
        // Chords are confined to their owning square. Near a seam retain
        // both sides and their original tie order, with slack for FP32 math.
        float2 fraction = local - float2(home);
        float halo = 2.0 * epsilon;
        first += int2(fraction > halo);
        last -= int2(fraction < 1.0 - halo);
    }

    for (int y = first.y; y <= last.y; ++y) {
        for (int x = first.x; x <= last.x; ++x) {
            int2 cell = int2(x, y);
            if (!terrainTileHasBoundary(cell)) continue;

            ContourCase shape = terrainCase(cell);
            for (uint index = 0u; index < shape.edgeCount; ++index) {
                float2 a, edge;
                contourChord(shape, index, a, edge);
                float fraction;
                float2 offset = terrainNearestOffset(a - (local - float2(cell)), edge, fraction);
                float squared = dot(offset, offset);
                if (squared < bestSquared) {
                    bestSquared = squared;
                    feature = {cell, index, fraction, (terrainOrigin() + float2(cell) + a) + fraction * edge};
                }
            }
        }
    }

    return bestSquared;
}

float terrainIncidentFeature(float2 local, out TerrainFeature feature) {
    return terrainIncidentFeature<false>(local, 0.0, feature);
}

bool terrainBandFeature(float2 local, out TerrainFeature feature) {
    float eps = terrainEpsilon();
    return terrainIncidentFeature<true>(local, eps, feature) <= eps * eps;
}

bool terrainOnBoundary(float2 local) {
    TerrainFeature feature;
    return terrainBandFeature(local, feature);
}

// With no chord anywhere, closed fill implies an unresolved interior contact.
void checkTerrainCoverage(float2 p, uint node) {
    if (g_environment.hasTerrain == 0u || (g_environment.reserved & 1u) != 0u) return;

    float2 local = p - terrainOrigin();
    if (!terrainInDomain(local)) return;

    int2 home = terrainHome(local);
    if (containsTerrain(terrainCase(home), local - float2(home)))
        recordError(16u, node, 0xffffffffu, 0xffffffffu);
}

// ------------------------------------------------------------------
// complete contour boundary search in implicit dual-cell bins
// ------------------------------------------------------------------

void nearestInCell(int2 cell, int2 home, float2 fraction,
    inout float bestSquared, inout float2 bestVector, inout TerrainFeature closest) {
    if (!terrainCellValid(cell)) return;

    ContourCase shape = terrainCase(cell);
    for (uint index = 0u; index < shape.edgeCount; ++index) {
        float2 a, edge;
        contourChord(shape, index, a, edge);
        float t;
        float2 nearest = terrainNearestOffset((float2(cell - home) + a) - fraction, edge, t);
        float distanceSquared = dot(nearest, nearest);
        if (distanceSquared < bestSquared) {
            bestSquared = distanceSquared;
            bestVector = nearest;
            closest.cell = cell;
            closest.edge = index;
            closest.fraction = t;
        }
    }
}

float downPositive(float value) { return value > 0.0 ? asfloat(asuint(value) - 1u) : 0.0; }

bool terrainSearchPending(float2 p, inout Contact result, out int2 home, out float2 fraction, out TerrainFeature feature) {
    home = int2(0);
    fraction = float2(0.0);
    feature = {int2(0), 0u, 0.0, p};
    if (g_environment.hasTerrain == 0u) return false;

    float2 local = p - terrainOrigin();
    if (terrainBandFeature(local, feature)) {
        result.collides = true;
        result.point = feature.point;
        return false;
    }

    if (!terrainInDomain(local)) return false;

    home = terrainHome(local);
    fraction = local - float2(home);
    return containsTerrain(terrainCase(home), fraction);
}

Contact terrainContact(float2 p, uint node, uint particle, out TerrainFeature closest, out bool bandContact) {
    Contact result = {false, 0.0, float2(0.0), float2(0.0)};
    int2 home;
    float2 fraction;
    bandContact = false;
    if (!terrainSearchPending(p, result, home, fraction, closest)) {
        bandContact = result.collides;
        return result;
    }

    if ((g_environment.reserved & 1u) == 0u) {
        recordError(16u, node, 0xffffffffu, particle);
        return result;
    }

    float bestSquared = 3.402823466e38;
    float2 bestVector = float2(0.0);
    uint extent = max(g_environment.terrainWidth, g_environment.terrainHeight);
    for (int radius = 0; radius <= int(extent); ++radius) {
        // Only the new ring is visited. Segments stay inside their owning unit
        // cells, so distance to the unvisited square complement is a lower bound.
        int right = min(home.x + radius, int(g_environment.terrainWidth) - 1);
        for (int x = max(home.x - radius, 0); x <= right;) {
            int end = min(right, x | 7);
            // Skip a span only when both sides are empty. Retain the original
            // top/bottom interleave and strict nearest comparison for ties.
            if (terrainTileHasBoundary(int2(x, home.y - radius)) ||
                terrainTileHasBoundary(int2(x, home.y + radius))) {
                for (int cellX = x; cellX <= end; ++cellX) {
                    nearestInCell(int2(cellX, home.y - radius), home, fraction, bestSquared, bestVector, closest);
                    if (radius != 0)
                        nearestInCell(int2(cellX, home.y + radius), home, fraction, bestSquared, bestVector, closest);
                }
            }

            x = end + 1;
        }

        int bottom = min(home.y + radius - 1, int(g_environment.terrainHeight) - 1);
        for (int y = max(home.y - radius + 1, 0); y <= bottom;) {
            int end = min(bottom, y | 7);
            if (terrainTileHasBoundary(int2(home.x - radius, y)) ||
                terrainTileHasBoundary(int2(home.x + radius, y))) {
                for (int cellY = y; cellY <= end; ++cellY) {
                    nearestInCell(int2(home.x - radius, cellY), home, fraction, bestSquared, bestVector, closest);
                    nearestInCell(int2(home.x + radius, cellY), home, fraction, bestSquared, bestVector, closest);
                }
            }

            y = end + 1;
        }

        if (bestSquared != 3.402823466e38) {
            float innerFraction = min(min(fraction.x, 1.0 - fraction.x), min(fraction.y, 1.0 - fraction.y));
            float lower = downPositive(downPositive(float(radius) + innerFraction));
            // Search termination only. L1 bounds the distance to this valid
            // point on the segment, without a sqrt/division accuracy premise.
            // Admitted extents keep integer + XY32 offsets exact. The allowance
            // only bounds roundoff in the search; it does not rank candidates.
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
    closest.point = result.point;
    return result;
}

Contact terrainContact(float2 p, uint node, uint particle, out TerrainFeature closest) {
    bool bandContact;
    return terrainContact(p, node, particle, closest, bandContact);
}

Contact terrainContact(float2 p, uint node, uint particle) {
    TerrainFeature closest;
    return terrainContact(p, node, particle, closest);
}

// ------------------------------------------------------------------
// converged grid-query waves; endpoint queries retain the serial search
// ------------------------------------------------------------------

Contact terrainContactWave(float2 p, bool enabled, uint node, uint particle,
    out TerrainFeature bandFeature, out bool bandContact) {
    Contact result = {false, 0.0, float2(0.0), float2(0.0)};
    int2 home = int2(0);
    float2 fraction = float2(0.0);
    bool pending = false;
    bandFeature = {int2(0), 0u, 0.0, p};
    if (enabled) pending = terrainSearchPending(p, result, home, fraction, bandFeature);
    bandContact = result.collides;
    if (pending && (g_environment.reserved & 1u) == 0u) {
        recordError(16u, node, 0xffffffffu, particle);
        pending = false;
    }

    uint lane = WaveGetLaneIndex();
    uint rank = WavePrefixCountBits(true);
    uint count = WaveActiveCountBits(true);
    uint extent = max(g_environment.terrainWidth, g_environment.terrainHeight);
    for (;;) {
        uint owner = WaveActiveMin(pending ? lane : 0xffffffffu);
        if (owner == 0xffffffffu) break;

        // The reduced owner is active and uniform across this wave. Every
        // participating lane stays in the loop until all queries are complete.
        int2 queryHome = WaveReadLaneAt(home, owner);
        float2 queryFraction = WaveReadLaneAt(fraction, owner);
        float2 queryPoint = WaveReadLaneAt(p, owner);
        float bestSquared = 3.402823466e38;
        float2 bestVector = float2(0.0);
        for (int radius = 0; radius <= int(extent); ++radius) {
            uint ringCells = radius == 0 ? 1u : 8u * uint(radius);
            uint horizontal = 4u * uint(radius) + 2u;
            float laneSquared = 3.402823466e38;
            float2 laneVector = float2(0.0);
            uint laneOrdinal = 0xffffffffu;
            for (uint ordinal = rank; ordinal < ringCells; ordinal += count) {
                int2 cell = queryHome;
                if (radius != 0) {
                    if (ordinal < horizontal) {
                        cell.x += int(ordinal / 2u) - radius;
                        cell.y += (ordinal & 1u) == 0u ? -radius : radius;
                    } else {
                        uint vertical = ordinal - horizontal;
                        cell.x += (vertical & 1u) == 0u ? -radius : radius;
                        cell.y += int(vertical / 2u) - radius + 1;
                    }
                }

                if (!terrainTileHasBoundary(cell)) continue;

                float cellSquared = 3.402823466e38;
                float2 cellVector = float2(0.0);
                TerrainFeature closest = {int2(0), 0u, 0.0, queryPoint};
                // This retains the original per-segment expressions and the
                // first segment on equal distance within a cell.
                nearestInCell(cell, queryHome, queryFraction, cellSquared, cellVector, closest);
                if (cellSquared == 3.402823466e38) continue;

                if (cellSquared < laneSquared || (cellSquared == laneSquared && ordinal < laneOrdinal)) {
                    laneSquared = cellSquared;
                    laneVector = cellVector;
                    laneOrdinal = ordinal;
                }
            }

            // Squared distances are finite and nonnegative in the admitted
            // domain. Their uint encodings order exactly, without float sums.
            uint minimum = WaveActiveMin(asuint(laneSquared));
            if (minimum < asuint(bestSquared)) {
                uint ordinal = WaveActiveMin(asuint(laneSquared) == minimum ? laneOrdinal : 0xffffffffu);
                uint winner = WaveActiveMin(laneOrdinal == ordinal && asuint(laneSquared) == minimum ? lane : 0xffffffffu);
                bestSquared = asfloat(minimum);
                bestVector = WaveReadLaneAt(laneVector, winner);
            }

            // A complete ring is reduced before the unchanged termination test.
            if (bestSquared != 3.402823466e38) {
                float innerFraction = min(min(queryFraction.x, 1.0 - queryFraction.x), min(queryFraction.y, 1.0 - queryFraction.y));
                float lower = downPositive(downPositive(float(radius) + innerFraction));
                float allowance = 8.0 * 1.192092896e-7 * (float(extent) + 3.0);
                float upper = abs(bestVector.x) + abs(bestVector.y);
                upper = asfloat(asuint(upper) + 1u);
                upper += allowance;
                upper = asfloat(asuint(upper) + 1u);
                if (upper <= lower) break;
            }
        }

        if (lane == owner) {
            if (bestSquared == 3.402823466e38) {
                recordError(16u, node, 0xffffffffu, particle);
            } else {
                result.collides = true;
                result.penetration = sqrt(bestSquared);
                result.normal = result.penetration == 0.0 ? float2(0.0) : -bestVector / result.penetration;
                result.point = queryPoint + bestVector;
            }

            pending = false;
        }
    }

    return result;
}

// ------------------------------------------------------------------
// one-way predicted body displacement
// ------------------------------------------------------------------

float2 bodyDisplacement(BodyBoundary boundary, float2 contact) {
    float2 lever = contact - float2(boundary.comX, boundary.comY);
    float2 velocity = float2(boundary.velocityX, boundary.velocityY) + boundary.angularVelocity * float2(-lever.y, lever.x);
    return g_parameters.deltaTime * velocity;
}
