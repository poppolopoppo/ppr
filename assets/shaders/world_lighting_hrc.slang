// World-space scalar HRC. One batch contains both staggered lattices of one
// quadrant. The host orders dependent dispatches and reuses the batch storage.
#include "world_lighting_hrc_interval.slang"
#include "world_lighting_sky.slang"
#include "thermal_emission.slang"

static const uint kHrcTrace = 0u;
static const uint kHrcUp = 1u;
static const uint kHrcTerminal = 2u;
static const uint kHrcDown = 3u;
static const uint kHrcDraw = 4u;
static const uint kHrcFilter = 5u;
static const uint kHrcAccumulateBatch = 6u;
static const uint kHrcWriteSource = 7u;

struct HrcStage {
    uint edge;
    uint level;
    uint quadrant;
    uint operation;
    uint intervalOffset;
    uint adjacentOffset;
    uint statusRecord;
    int skyHour;
    uint scene;
    float cellSize;
    uint uniformSky;
    uint batchIntervalStride; // zero for the serialized production shape
};

ConstantBuffer<HrcStage> g_hrc_stage;
RWStructuredBuffer<TaggedWords> g_hrc_intervals;
StructuredBuffer<uint2> g_hrc_r_in;
RWStructuredBuffer<uint2> g_hrc_r_out;
// Three scalar members give the accumulator and published RGB field a
// 12-byte stride without relying on float3 alignment rules across backends.
struct HrcScalarRGB {
    float r;
    float g;
    float b;
};
RWStructuredBuffer<HrcScalarRGB> g_hrc_accumulator;
RWStructuredBuffer<HrcScalarRGB> g_hrc_result;
RWStructuredBuffer<PackedCH> g_hrc_ch_out;
RWStructuredBuffer<uint> g_hrc_source;
// Cone widths for 2, 4, ... directions, concatenated in that order.
StructuredBuffer<float> g_hrc_cones;
// Real per-cell optics. Scene 0 reads these; scenes 1..6 are reduced test
// fixtures.
StructuredBuffer<uint> g_resolved_cells;
StructuredBuffer<TerrainVisual> g_visuals;
StructuredBuffer<SourceMaterial> g_source_materials;
StructuredBuffer<uint> g_cell_fill;
StructuredBuffer<uint> g_best_row;

struct HrcOptics {
    float3 sigma;
    float3 source;
    bool opaque;
};

// Phase 1 fixtures are native-cell media, not visibility masks. The supplied
// sigma is extinction per cell; source is already the asymptotic radiance.
HrcOptics hrcOptics(int2 cell) {
    const uint edge = g_hrc_stage.edge;
    const uint scene = g_hrc_stage.scene;
    HrcOptics value = {float3(0.0), float3(0.0), false};
    if (scene != 0u) {
        if (scene == 1u || (scene == 2u && cell.x < int(edge / 2u))) {
            value.sigma = float3(0.05, 0.1, 0.2);
            value.source = float3(1.0, 0.75, 0.5);
        } else if (scene == 2u) {
            value.sigma = float3(0.5, 0.3, 0.18);
            value.source = float3(0.25, 0.5, 1.0);
        } else if (scene == 3u && cell.x == int(edge / 2u)) {
            value.opaque = true;
            value.source = float3(1.0, 0.5, 0.25);
        } else if (scene == 4u && cell.x == int(edge / 2u)) {
            value.sigma = float3(9.010913, 8.605448, 8.317766);
        } else if (scene == 4u && cell.x == int(edge / 2u + 1u)) {
            value.opaque = true;
            value.source = float3(256.0, 128.0, 64.0);
        } else if (scene == 5u) {
            value.sigma = float3(0.00005, 0.00010, 0.00020);
            value.source = float3(1.0, 0.75, 0.5);
        } else if (scene == 6u && cell.x == 0 && cell.y < int(edge / 2u)) {
            value.sigma = float3(0.27, 0.08, 0.56);
            value.source = float3(0.25, 1.0, 0.5);
        } else if (scene == 6u && cell.y == int(edge) - 1 && cell.x > int(edge / 2u)) {
            value.opaque = true;
            value.source = float3(1.0, 0.125, 0.3);
        }
        return value;
    }

    const uint index = hrcNativeIndex(cell);
    const uint resolved = g_resolved_cells[index];
    const uint material = resolved & 0xffffu;
    const TerrainVisual visual = g_visuals[material];
    if (!resolvedCellOccupied(resolved, visual)) {
        return value;
    }

    const SourceMaterial material_source = g_source_materials[material];
    const float3 emission = unpackSourceEmission(material_source);
    const float3 thermal = thermalRGB(unpackCellTemperature(resolved));
    const float fill = sourceFillFactor(g_best_row[index], g_cell_fill[index]);
    value.source = fill * (emission + thermal);

    if (visual.transportModel == 0x103u) {
        const float3 sigma =
            float3(visual.sigma[0], visual.sigma[1], visual.sigma[2]) * g_hrc_stage.cellSize;
        if (all(isfinite(sigma)) && all(sigma >= 0.0)) {
            value.sigma = sigma;
        } else {
            // Authored optics must be finite and nonnegative. A malformed
            // palette row cannot become a transmissive interval; fail closed as
            // an opaque surface rather than emitting NaN/negative transmittance.
            value.opaque = true;
        }
    } else {
        value.opaque = true;
    }
    return value;
}

int2 hrcWorld(int2 cell, uint quadrant) {
    const int end = int(g_hrc_stage.edge) - 1;
    switch (quadrant) {
        case 1u: return int2(end - cell.y, cell.x);
        case 2u: return int2(end - cell.x, end - cell.y);
        case 3u: return int2(cell.y, end - cell.x);
        default: return cell;
    }
}

uint hrcWidth(uint level) { return (g_hrc_stage.edge / 2u) >> level; }
uint hrcDirections(uint level) { return 2u << level; }
float hrcCone(uint count, uint direction) { return g_hrc_cones[count - 2u + direction]; }

float3 hrcSkyIntegral(uint count, uint direction, uint quadrant) {
    if (g_hrc_stage.uniformSky != 0u) return float3(0.25, 0.5, 1.0) * hrcCone(count, direction);
    if (g_hrc_stage.skyHour < 0) return float3(0.0);

    const float half_count = 0.5 * float(count);
    const float lo = (float(direction) - half_count) / half_count;
    const float rotation = kSkyTwoPi * (0.25 * float(quadrant) + float(g_hrc_stage.skyHour) / 24.0);
    const float2 angles = float2(atan(lo), atan(lo + 1.0 / half_count)) + rotation;
    return worldLightingSkyIntegrate(angles) * (kSkyTwoPi * kSkyIntensity);
}

bool hrcInGrid(uint level, int2 p) {
    return all(p >= 0) && p.x < int(hrcWidth(level)) && p.y < int(g_hrc_stage.edge / 2u);
}

uint hrcIndex(uint level, int2 p, uint parity, uint direction, bool intervals) {
    const uint count = hrcDirections(level) + (intervals ? 1u : 0u);
    const uint row = parity * (g_hrc_stage.edge / 2u) + uint(p.y);
    return (uint(p.x) * g_hrc_stage.edge + row) * count + direction;
}

float2 hrcPoint(uint level, int2 p, uint parity) {
    // Keep the native grid-face tie break identical in every rotation.
    return float2(float(p.x * (2 << level)) + 0.501, float(2 * p.y + int(parity)) + 0.499);
}

uint hrcNativeIndex(int2 cell) {
    return uint(cell.x) + uint(cell.y) * g_hrc_stage.edge;
}

TaggedRay hrcIntegrate(int2 cell, float distance) {
    const HrcOptics optics = hrcOptics(cell);
    return integrateCell(optics.sigma, unpackRGB9E5(g_hrc_source[hrcNativeIndex(cell)]), distance, optics.opaque);
}

void hrcWriteSource(int2 cell, uint index) {
    const float3 source = hrcOptics(cell).source;
    const uint category = rgb9e5PackCategory(source);
    if (category != 0u) {
        numericRecordFailure(g_hrc_stage.statusRecord, category - 1u, index);
        g_hrc_source[index] = 0u;
    } else {
        g_hrc_source[index] = packRGB9E5(source);
    }
}

// Trace in quadrant coordinates so cell-face crossing and rotation use the
// same lattice. Distances are in native cells; exterior contributes vacuum.
TaggedRay hrcSegment(float2 start, float2 end, uint index, uint quadrant) {
    TaggedRay result = referenceT(float3(0.0), float3(1.0));
    const float2 delta = end - start;
    const float length = sqrt(dot(delta, delta));
    if (length == 0.0) return result;

    const float edge = float(g_hrc_stage.edge);
    float first = 0.0;
    float last = 1.0;
    for (uint axis = 0u; axis < 2u; ++axis) {
        if (delta[axis] == 0.0) {
            if (start[axis] < 0.0 || start[axis] >= edge) return result;
        } else {
            const float a = -start[axis] / delta[axis];
            const float b = (edge - start[axis]) / delta[axis];
            first = max(first, min(a, b));
            last = min(last, max(a, b));
        }
    }
    if (last <= first) return result;

    int2 p = int2(floor(start + first * delta));
    const int2 step = int2(delta.x < 0.0 ? -1 : 1, delta.y < 0.0 ? -1 : 1);
    const int bound = int(g_hrc_stage.edge) - 1;
    // Clipping already proves entry is inside; this only snaps the rounded
    // point on a domain face to the cell on the interior side.
    p = clamp(p, int2(0), int2(bound));
    float at = first;
    for (uint cell = 0u; cell < 16u; ++cell) {
        const int2 face = p + int2(step.x > 0 ? 1 : 0, step.y > 0 ? 1 : 0);
        const float tx = delta.x == 0.0 ? 2.0 : (float(face.x) - start.x) / delta.x;
        const float ty = delta.y == 0.0 ? 2.0 : (float(face.y) - start.y) / delta.y;
        const float until = min(last, min(tx, ty));
        if (until < at || !isfinite(until)) break;

        result = overTagged(result, hrcIntegrate(hrcWorld(p, quadrant), length * (until - at)));
        // Clipped domain exits and corner crossings can land one float ULP
        // short of `last`; treat that as the exit instead of stepping outside
        // and reporting a false numeric failure.
        if (until >= last - 1.0e-4 || all(result.t == 0.0)) return result;
        if (tx <= ty) p.x += step.x;
        if (ty <= tx) p.y += step.y;
        if (any(p < 0) || any(p > bound)) return result;
        at = until;
    }

    return result;
}

uint hrcIntervalBase(uint quadrant) { return quadrant * g_hrc_stage.batchIntervalStride; }
uint hrcRadianceBase(uint quadrant) {
    return g_hrc_stage.batchIntervalStride == 0u ? 0u : quadrant * g_hrc_stage.edge * g_hrc_stage.edge;
}

TaggedRay hrcLoadT(uint level, uint offset, int2 p, uint parity, uint direction, uint index, uint quadrant) {
    if (!hrcInGrid(level, p)) return referenceT(float3(0.0), float3(1.0));
    const uint address = hrcIntervalBase(quadrant) + offset + hrcIndex(level, p, parity, direction, true);
    return decodeTagged(g_hrc_stage.statusRecord, index, g_hrc_intervals[address]);
}

float3 hrcLoadR(uint level, int2 p, uint parity, uint direction, uint quadrant) {
    const uint count = hrcDirections(level);
    if (!hrcInGrid(level, p)) return hrcSkyIntegral(count, direction, quadrant);

    const uint2 words = g_hrc_r_in[hrcRadianceBase(quadrant) + hrcIndex(level, p, parity, direction, false)];
    return float3(unpackHalf(words.x & 0xffffu), unpackHalf(words.x >> 16u), unpackHalf(words.y & 0xffffu));
}

void hrcStoreR(uint index, float3 l, uint quadrant) {
    const uint category = hrcRadianceCategory(l);
    if (category != 0u) {
        numericRecordFailure(g_hrc_stage.statusRecord, category - 1u, index);
        l = float3(0.0);
    }
    g_hrc_r_out[hrcRadianceBase(quadrant) + index] = uint2(packHalf(l.x) | (packHalf(l.y) << 16u), packHalf(l.z));
}

TaggedRay hrcPair(uint previous, int2 p, uint parity, uint first, int offset, uint second, uint index, uint quadrant) {
    const uint base = g_hrc_stage.adjacentOffset;
    return overTagged(hrcLoadT(previous, base, p, parity, first, index, quadrant),
                      hrcLoadT(previous, base, p + int2(1, offset), parity, second, index, quadrant));
}

TaggedRay hrcUp(uint level, int2 p, uint parity, uint direction, uint index, uint quadrant) {
    const int lateral = int(direction) - int(hrcDirections(level) / 2u);
    if (g_hrc_stage.operation == kHrcTrace) {
        return hrcSegment(hrcPoint(level, p, parity), hrcPoint(level, p + int2(1, lateral), parity), index, quadrant);
    }

    p.x *= 2;
    const uint lower = direction / 2u;
    const int lo = int(floor(0.5 * float(lateral)));
    if ((direction & 1u) == 0u) return hrcPair(level - 1u, p, parity, lower, lo, lower, index, quadrant);

    const TaggedRay a = hrcPair(level - 1u, p, parity, lower, lo, lower + 1u, index, quadrant);
    const TaggedRay b = hrcPair(level - 1u, p, parity, lower + 1u, lo + 1, lower, index, quadrant);
    return blendTagged(g_hrc_stage.statusRecord, index, a, b, float2(0.5));
}

float3 hrcDown(uint level, int2 p, uint parity, uint direction, uint index, uint quadrant) {
    const uint count = hrcDirections(level);
    if (g_hrc_stage.operation == kHrcTerminal) {
        // No intrinsic R above the top stored R level. Carry only sky that
        // actually crosses a top interval; black sky is the reference closure.
        const TaggedRay a = hrcLoadT(level, g_hrc_stage.intervalOffset, p, parity, direction, index, quadrant);
        const TaggedRay b = hrcLoadT(level, g_hrc_stage.intervalOffset, p, parity, direction + 1u, index, quadrant);
        return (0.5 * (a.t + b.t)) * hrcSkyIntegral(count, direction, quadrant);
    }

    const bool even = (p.x & 1) == 0;
    const int2 parent = int2(p.x / 2, p.y);
    float3 sum = float3(0.0);
    for (uint side = 0u; side < 2u; ++side) {
        const uint cone = 2u * direction + side;
        const uint ray = direction + side;
        const int lateral = int(ray) - int(count / 2u);
        const int2 far = parent + int2(1, even ? lateral * 2 : lateral);
        const TaggedRay near = even
            ? hrcLoadT(level + 1u, g_hrc_stage.adjacentOffset, parent, parity, ray * 2u, index, quadrant)
            : hrcLoadT(level, g_hrc_stage.intervalOffset, p, parity, ray, index, quadrant);
        const float3 merged = near.l * hrcCone(2u * count, cone) + near.t * hrcLoadR(level + 1u, far, parity, cone, quadrant);
        sum += even ? 0.5 * (hrcLoadR(level + 1u, parent, parity, cone, quadrant) + merged) : merged;
    }
    return sum;
}

float3 hrcDraw(int2 cell, uint index, uint quadrant) {
    const int x = cell.x + 1;
    const bool even = (x & 1) == 0;
    const uint parity = uint((x ^ cell.y) & 1);
    // Keep parity rows separate. A negative row is exterior, not the last
    // row in the previous parity's allocation.
    const int2 parent = int2(x / 2, (cell.y - int(parity) - (x & 1)) / 2);
    const float2 start = hrcPoint(0u, parent, parity) + (even ? float2(-0.98, 0.0) : float2(0.02, 1.0));
    float3 sum = float3(0.0);
    for (uint side = 0u; side < 2u; ++side) {
        const int2 far = parent + int2(1, side == 0u ? (even ? -1 : 0) : 1);
        const TaggedRay near = hrcSegment(start, hrcPoint(0u, far, parity), index, quadrant);
        const float3 merged = near.l * hrcCone(2u, side) + near.t * hrcLoadR(0u, far, parity, side, quadrant);
        sum += even ? 0.5 * (hrcLoadR(0u, parent, parity, side, quadrant) + merged) : merged;
    }
    const TaggedRay local = hrcIntegrate(hrcWorld(cell, quadrant), 0.5);
    return local.l * (kSkyTwoPi * 0.25) + local.t * sum;
}

float3 hrcLoadDraw(uint index) {
    const HrcScalarRGB rgb = g_hrc_accumulator[index];
    return float3(rgb.r, rgb.g, rgb.b);
}

HrcScalarRGB hrcFieldValue(float3 l, uint index) {
    if (!all(isfinite(l)) || any(l < 0.0)) {
        numericRecordFailure(g_hrc_stage.statusRecord, kNumericInvalidState, index);
        l = float3(0.0);
    }
    HrcScalarRGB value = {l.r, l.g, l.b};
    return value;
}

float3 hrcFilter(int2 cell, uint index) {
    const int edge = int(g_hrc_stage.edge);
    const HrcOptics center = hrcOptics(cell);
    float3 sum = hrcLoadDraw(index);
    float weight = 1.0;
    const int2 cross[4] = {int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1)};
    for (uint tap = 0u; tap < 4u; ++tap) {
        const int2 p = cell + cross[tap];
        if (any(p < 0) || any(p >= edge)) continue;
        const HrcOptics neighbour = hrcOptics(p);
        if (center.opaque != neighbour.opaque || (!center.opaque && any(center.sigma != neighbour.sigma))) continue;
        sum += 0.25 * hrcLoadDraw(uint(p.x + p.y * edge));
        weight += 0.25;
    }
    return sum / weight;
}

// ------------------------------------------------------------------
// scalar-to-fine-CH bridge
// ------------------------------------------------------------------
// The scalar pilot resolves native-cell radiance. Existing visible material
// and background readers consume the packed 512-square order-4 CH field. Write
// an isotropic DC record per 2-cell probe: the normal-dependent AC terms are
// zero until Phase 2 produces a directional resolve.
[shader("compute")]
[numthreads(16, 16, 1)]
void hrcBridgeCH(uint2 probe : SV_DispatchThreadID) {
    const uint edge = g_hrc_stage.edge;
    const uint probe_edge = edge / 2u;
    if (probe.x >= probe_edge || probe.y >= probe_edge) return;

    const uint2 base = probe * 2u;
    float3 radiance = float3(0.0);
    for (uint dy = 0u; dy < 2u; ++dy) {
        for (uint dx = 0u; dx < 2u; ++dx) {
            const uint2 cell = min(base + uint2(dx, dy), uint2(edge - 1u, edge - 1u));
            const HrcScalarRGB value = g_hrc_result[cell.x + cell.y * edge];
            radiance += float3(value.r, value.g, value.b);
        }
    }

    CH field;
    for (uint coefficient = 0u; coefficient < 9u; ++coefficient) {
        field.m_coefficients[coefficient] = float3(0.0);
    }
    field.m_coefficients[0] = radiance * (0.25 / 0.39894228040143267794);
    g_hrc_ch_out[probe.x + probe.y * probe_edge] = packCH(field);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void hrcScalar(uint3 tid : SV_DispatchThreadID) {
    const uint index = tid.x;
    const uint edge = g_hrc_stage.edge;
    const uint operation = g_hrc_stage.operation;
    const uint level = g_hrc_stage.level;
    const bool batched = g_hrc_stage.batchIntervalStride != 0u;
    const uint quadrant = batched ? tid.z : g_hrc_stage.quadrant;
    if (operation <= kHrcDown) {
        const bool intervals = operation <= kHrcUp;
        const uint count = hrcDirections(level) + (intervals ? 1u : 0u);
        if (index >= hrcWidth(level) * edge * count) return;

        const uint dir = index % count;
        const uint probe = index / count;
        const uint parity = (probe % edge) / (edge / 2u);
        const int2 p = int2(probe / edge, probe % (edge / 2u));
        if (intervals) {
            const TaggedRay value = hrcUp(level, p, parity, dir, index, quadrant);
            const uint target = hrcIntervalBase(quadrant) + g_hrc_stage.intervalOffset + index;
            g_hrc_intervals[target] = encodeTagged(g_hrc_stage.statusRecord, index, value);
        } else {
            hrcStoreR(index, hrcDown(level, p, parity, dir, index, quadrant), quadrant);
        }
    } else if (index < edge * edge) {
        const int2 cell = int2(index % edge, index / edge);
        if (operation == kHrcWriteSource) {
            hrcWriteSource(cell, index);
        } else if (operation == kHrcDraw) {
            const int2 p = hrcWorld(cell, quadrant);
            const uint output = uint(p.x) + uint(p.y) * edge;
            const float3 contribution = hrcDraw(cell, output, quadrant);
            if (batched) {
                g_hrc_accumulator[(quadrant + 1u) * edge * edge + output] = hrcFieldValue(contribution, output);
            } else {
                const float3 prior = quadrant == 0u ? float3(0.0) : hrcLoadDraw(output);
                g_hrc_accumulator[output] = hrcFieldValue(prior + contribution, output);
            }
        } else if (operation == kHrcAccumulateBatch) {
            float3 sum = float3(0.0);
            for (uint quadrant_index = 0u; quadrant_index < 4u; ++quadrant_index) {
                sum += hrcLoadDraw((quadrant_index + 1u) * edge * edge + index);
            }
            g_hrc_accumulator[index] = hrcFieldValue(sum, index);
        } else {
            g_hrc_result[index] = hrcFieldValue(hrcFilter(cell, index), index);
        }
    }
}
