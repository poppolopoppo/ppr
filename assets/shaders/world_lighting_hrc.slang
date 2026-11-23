// World-space scalar HRC. One batch contains both staggered lattices of one
// quadrant. The host orders dependent dispatches and reuses the batch storage.
#include "world_lighting_hrc_interval.slang"
#include "world_lighting_sky.slang"
#include "thermal_emission.slang"

// Prior accepted fine field for one diffuse feedback iteration. The includer
// must declare the resource before world_lighting_ch.slang.
StructuredBuffer<PackedCH> g_fine_ch;
#include "world_lighting_ch.slang"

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
    // Batched quadrant selection: quadrant = base + stride * tid.z. The full
    // solve uses 0/1, an opposite pair uses base 0 or 1 with stride 2.
    uint quadrantBase;
    uint quadrantStride;
    // One golden-ratio seed phase per four-quadrant cycle; zero disables it.
    uint jitterSequence;
    // Bridge history weight; 1 disables the blend (first accepted field).
    float historyWeight;
    // Bitmask of quadrants solved by this attempt (0xF when seeding).
    uint quadrantMask;
    uint reserved0;
    uint reserved1;
    uint reserved2;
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
StructuredBuffer<HrcScalarRGB> g_hrc_quadrants;
RWStructuredBuffer<float4> g_hrc_bins;
RWStructuredBuffer<PackedCH> g_hrc_display;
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
HrcOptics hrcOptics(int2 cell, bool withSource) {
    const uint edge = g_hrc_stage.edge;
    const uint scene = g_hrc_stage.scene;
    HrcOptics value = {float3(0.0), float3(0.0), false};
    if (scene != 0u) {
        if (scene == 1u || (scene == 2u && cell.x < int(edge / 2u))) {
            value.sigma = float3(0.05, 0.1, 0.2);
            if (withSource) value.source = float3(1.0, 0.75, 0.5);
        } else if (scene == 2u) {
            value.sigma = float3(0.5, 0.3, 0.18);
            if (withSource) value.source = float3(0.25, 0.5, 1.0);
        } else if (scene == 3u && cell.x == int(edge / 2u)) {
            value.opaque = true;
            if (withSource) value.source = float3(1.0, 0.5, 0.25);
        } else if (scene == 4u && cell.x == int(edge / 2u)) {
            value.sigma = float3(9.010913, 8.605448, 8.317766);
        } else if (scene == 4u && cell.x == int(edge / 2u + 1u)) {
            value.opaque = true;
            if (withSource) value.source = float3(256.0, 128.0, 64.0);
        } else if (scene == 5u) {
            value.sigma = float3(0.00005, 0.00010, 0.00020);
            if (withSource) value.source = float3(1.0, 0.75, 0.5);
        } else if (scene == 6u && cell.x == 0 && cell.y < int(edge / 2u)) {
            value.sigma = float3(0.27, 0.08, 0.56);
            if (withSource) value.source = float3(0.25, 1.0, 0.5);
        } else if (scene == 6u && cell.y == int(edge) - 1 && cell.x > int(edge / 2u)) {
            value.opaque = true;
            if (withSource) value.source = float3(1.0, 0.125, 0.3);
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

    if (withSource) {
        const SourceMaterial material_source = g_source_materials[material];
        const float3 emission = unpackSourceEmission(material_source);
        const float3 thermal = thermalRGB(unpackCellTemperature(resolved));
        const float fill = sourceFillFactor(g_best_row[index], g_cell_fill[index]);
        // Intrinsic only. Reflected prior light is gathered at traced hit faces
        // in hrcIntegrate, where an entry normal exists.
        value.source = fill * (emission + thermal);
    }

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


// Bounded subcell offset for the traced seed position. One sequence number is
// shared by all four quadrants of a cycle so the bridge's opposing-sector
// differences see the same sample geometry.
float2 hrcJitterOffset(uint sequence) {
    if (sequence == 0u) return float2(0.0);
    const float a = frac(float(sequence) * 0.6180339887498949);
    const float b = frac(float(sequence) * 0.3819660112501051);
    return (float2(a, b) - 0.5) * 0.5;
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

// Directions rotate with the same matrix as cells (no translation). The trace
// steps in quadrant space but hrcIntegrate works in world cells, so the entry
// normal must cross the same rotation before it addresses a neighbour or
// projects a CH lobe.
float2 hrcWorldDirection(float2 direction, uint quadrant) {
    switch (quadrant) {
        case 1u: return float2(-direction.y, direction.x);
        case 2u: return float2(-direction.x, -direction.y);
        case 3u: return float2(direction.y, -direction.x);
        default: return direction;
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

// Sample the prior accepted bridge at a cell centre and project its first
// directional harmonic onto the incident face. This mirrors the RC hit-face
// gather and keeps prior light out of the isotropic source cache.
float3 priorFaceIrradiance(int2 cell, float2 normal) {
    const int edge = int(g_hrc_stage.edge);
    if (any(cell < 0) || any(cell >= edge) || all(normal == float2(0.0))) return float3(0.0);

    const int fine_edge = edge / 2;
    const float2 fine = (float2(cell) + 0.5) * 0.5 - 0.5;
    const int2 base = int2(floor(fine));
    const float2 fraction = fine - float2(base);
    float3 c0 = float3(0.0);
    float3 c1 = float3(0.0);
    float3 c2 = float3(0.0);
    float total = 0.0;
    for (uint tap = 0u; tap < 4u; ++tap) {
        const int2 offset = int2(int(tap % 2u), int(tap / 2u));
        const float weight =
            (offset.x == 0 ? 1.0 - fraction.x : fraction.x) *
            (offset.y == 0 ? 1.0 - fraction.y : fraction.y);
        if (weight <= 0.0) continue;
        const int2 index = clamp(base + offset, int2(0), int2(fine_edge - 1));
        const CH field = unpackCH(g_fine_ch[index.y * fine_edge + index.x]);
        c0 += field.m_coefficients[0] * weight;
        c1 += field.m_coefficients[1] * weight;
        c2 += field.m_coefficients[2] * weight;
        total += weight;
    }
    if (total <= 0.0) return float3(0.0);

    c0 /= total;
    c1 /= total;
    c2 /= total;
    const float3 mean = c0 * 0.39894228040143267794;
    const float3 first = normal.x != 0.0 ? c1 * normal.x : c2 * normal.y;
    return max(float3(0.0), mean + first * (0.78539816339744830962 * 0.56418958354775628694));
}

TaggedRay hrcIntegrate(int2 cell, float distance, float2 entry_normal) {
    const HrcOptics optics = hrcOptics(cell, false);
    const uint index = hrcNativeIndex(cell);
    float3 source = unpackRGB9E5(g_hrc_source[index]);
    if (optics.opaque && all(isfinite(entry_normal))) {
        const int2 incident = cell + int2(int(entry_normal.x), int(entry_normal.y));
        if (all(incident >= 0) && all(incident < int(g_hrc_stage.edge))) {
            const uint material = g_resolved_cells[index] & 0xffffu;
            const float fill = sourceFillFactor(g_best_row[index], g_cell_fill[index]);
            source += fill * unpackSourceDiffuse(g_source_materials[material]) *
                      priorFaceIrradiance(incident, entry_normal);
        }
    }
    return integrateCell(optics.sigma, source, distance, optics.opaque);
}

void hrcWriteSource(int2 cell, uint index) {
    const float3 source = hrcOptics(cell, true).source;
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
    float2 entry_normal = float2(0.0);
    for (uint cell = 0u; cell < 16u; ++cell) {
        const int2 face = p + int2(step.x > 0 ? 1 : 0, step.y > 0 ? 1 : 0);
        const float tx = delta.x == 0.0 ? 2.0 : (float(face.x) - start.x) / delta.x;
        const float ty = delta.y == 0.0 ? 2.0 : (float(face.y) - start.y) / delta.y;
        const float until = min(last, min(tx, ty));
        if (until < at || !isfinite(until)) break;

        result =
            overTagged(result, hrcIntegrate(hrcWorld(p, quadrant), length * (until - at), hrcWorldDirection(entry_normal, quadrant)));
        // Clipped domain exits and corner crossings can land one float ULP
        // short of `last`; treat that as the exit instead of stepping outside
        // and reporting a false numeric failure.
        if (until >= last - 1.0e-4 || all(result.t == 0.0)) return result;
        if (tx <= ty) {
            p.x += step.x;
            entry_normal = float2(-float(step.x), 0.0);
        }
        if (ty <= tx) {
            p.y += step.y;
            entry_normal = float2(0.0, -float(step.y));
        }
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
    return decodeTaggedTrusted(g_hrc_intervals[address]);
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

// Level 0-1 trace: the only path that walks native cells. Keeping it out of the
// upsample/down kernels lets those dispatches compile with their own (much
// smaller) register footprint instead of inheriting the tracer's.
TaggedRay hrcTraceInterval(uint level, int2 p, uint parity, uint direction, uint index, uint quadrant) {
    const int lateral = int(direction) - int(hrcDirections(level) / 2u);
    const float2 jitter = hrcJitterOffset(g_hrc_stage.jitterSequence);
    return hrcSegment(
        hrcPoint(level, p, parity) + jitter, hrcPoint(level, p + int2(1, lateral), parity) + jitter, index,
        quadrant);
}

TaggedRay hrcUpsampleInterval(uint level, int2 p, uint parity, uint direction, uint index, uint quadrant) {
    const int lateral = int(direction) - int(hrcDirections(level) / 2u);
    p.x *= 2;
    const uint lower = direction / 2u;
    const int lo = int(floor(0.5 * float(lateral)));
    if ((direction & 1u) == 0u) return hrcPair(level - 1u, p, parity, lower, lo, lower, index, quadrant);

    const TaggedRay a = hrcPair(level - 1u, p, parity, lower, lo, lower + 1u, index, quadrant);
    const TaggedRay b = hrcPair(level - 1u, p, parity, lower + 1u, lo + 1, lower, index, quadrant);
    return blendTaggedHalf(a, b);
}

float3 hrcSkyTerminal(uint level, int2 p, uint parity, uint direction, uint index, uint quadrant) {
    // No intrinsic R above the top stored R level. Carry only sky that actually
    // crosses a top interval; black sky is the reference closure.
    const uint count = hrcDirections(level);
    const TaggedRay a = hrcLoadT(level, g_hrc_stage.intervalOffset, p, parity, direction, index, quadrant);
    const TaggedRay b = hrcLoadT(level, g_hrc_stage.intervalOffset, p, parity, direction + 1u, index, quadrant);
    return (0.5 * (a.t + b.t)) * hrcSkyIntegral(count, direction, quadrant);
}

float3 hrcDownMerge(uint level, int2 p, uint parity, uint direction, uint index, uint quadrant) {
    const uint count = hrcDirections(level);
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
    const float2 jitter = hrcJitterOffset(g_hrc_stage.jitterSequence);
    const float2 start =
        hrcPoint(0u, parent, parity) + (even ? float2(-0.98, 0.0) : float2(0.02, 1.0)) + jitter;
    float3 sum = float3(0.0);
    for (uint side = 0u; side < 2u; ++side) {
        const int2 far = parent + int2(1, side == 0u ? (even ? -1 : 0) : 1);
        const TaggedRay near = hrcSegment(start, hrcPoint(0u, far, parity) + jitter, index, quadrant);
        const float3 merged = near.l * hrcCone(2u, side) + near.t * hrcLoadR(0u, far, parity, side, quadrant);
        sum += even ? 0.5 * (hrcLoadR(0u, parent, parity, side, quadrant) + merged) : merged;
    }
    const TaggedRay local = hrcIntegrate(hrcWorld(cell, quadrant), 0.5, float2(0.0));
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
    const HrcOptics center = hrcOptics(cell, false);
    float3 sum = hrcLoadDraw(index);
    float weight = 1.0;
    const int2 cross[4] = {int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1)};
    for (uint tap = 0u; tap < 4u; ++tap) {
        const int2 p = cell + cross[tap];
        if (any(p < 0) || any(p >= edge)) continue;
        const HrcOptics neighbour = hrcOptics(p, false);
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
    // The probe averages its 2x2 native block. Blocking a mixed block here would
    // over-darken one-cell features, which is worse in gameplay than the thin
    // wall leak it removes, so the averaged record stays until a per-cell probe
    // lattice exists.
    float3 quadrant_fluence[4];
    for (uint quadrant = 0u; quadrant < 4u; ++quadrant) {
        quadrant_fluence[quadrant] = float3(0.0);
    }
    for (uint dy = 0u; dy < 2u; ++dy) {
        for (uint dx = 0u; dx < 2u; ++dx) {
            const uint2 cell = min(base + uint2(dx, dy), uint2(edge - 1u, edge - 1u));
            const uint cell_index = cell.x + cell.y * edge;
            for (uint quadrant = 0u; quadrant < 4u; ++quadrant) {
                const HrcScalarRGB value = g_hrc_quadrants[(quadrant + 1u) * edge * edge + cell_index];
                quadrant_fluence[quadrant] += float3(value.r, value.g, value.b);
            }
        }
    }
    for (uint quadrant = 0u; quadrant < 4u; ++quadrant) {
        quadrant_fluence[quadrant] *= 0.25;
    }

    // The scalar resolve accumulates angular fluence over four quadrants. The
    // existing material contract wants mean radiance, and the first circular
    // harmonic recovers the normal-dependent lobe without claiming the order-4
    // directional detail the scalar pilot does not carry.
    const float kInvSqrtPi = 0.56418958354775628694;
    const float kInvY0 = 2.50662827463100050242; // 1 / (1/sqrt(2*pi))
    const float3 total = quadrant_fluence[0] + quadrant_fluence[1] + quadrant_fluence[2] + quadrant_fluence[3];
    const float3 mean = total * (1.0 / 6.28318530717958647692);
    const float3 cosine = (quadrant_fluence[0] - quadrant_fluence[2]) * kInvSqrtPi;
    const float3 sine = (quadrant_fluence[1] - quadrant_fluence[3]) * kInvSqrtPi;

    CH field;
    for (uint coefficient = 0u; coefficient < 9u; ++coefficient) {
        field.m_coefficients[coefficient] = float3(0.0);
    }
    field.m_coefficients[0] = mean * kInvY0;
    field.m_coefficients[1] = cosine;
    field.m_coefficients[2] = sine;
    // Raw accepted field: the face-feedback path reads this, never the
    // presentation history.
    g_hrc_ch_out[probe.x + probe.y * probe_edge] = packCH(field);

    // Presentation history. Each quadrant bin is smoothed only on the attempt
    // that solves it; held bins keep their value, so a held sector is never
    // counted as new evidence. The display CH is rebuilt from the smoothed
    // bins every attempt.
    const uint bin = probe.x + probe.y * probe_edge;
    const uint bins = probe_edge * probe_edge;
    const uint mask = g_hrc_stage.quadrantMask;
    const float weight = saturate(g_hrc_stage.historyWeight);
    float3 smoothed[4];
    for (uint quadrant = 0u; quadrant < 4u; ++quadrant) {
        const uint address = quadrant * bins + bin;
        float4 prior = g_hrc_bins[address];
        float4 next = prior;
        if ((mask & (1u << quadrant)) != 0u) {
            const float3 current = quadrant_fluence[quadrant];
            next = (weight >= 1.0) ? float4(current, 1.0) : float4(lerp(prior.rgb, current, weight), 1.0);
        }
        g_hrc_bins[address] = next;
        smoothed[quadrant] = next.rgb;
    }

    const float3 display_total = smoothed[0] + smoothed[1] + smoothed[2] + smoothed[3];
    const float3 display_mean = display_total * (1.0 / 6.28318530717958647692);
    const float3 display_cosine = (smoothed[0] - smoothed[2]) * kInvSqrtPi;
    const float3 display_sine = (smoothed[1] - smoothed[3]) * kInvSqrtPi;
    CH display;
    for (uint coefficient = 0u; coefficient < 9u; ++coefficient) {
        display.m_coefficients[coefficient] = float3(0.0);
    }
    display.m_coefficients[0] = display_mean * kInvY0;
    display.m_coefficients[1] = display_cosine;
    display.m_coefficients[2] = display_sine;
    g_hrc_display[bin] = packCH(display);
}

// ------------------------------------------------------------------
// stage entry points
// ------------------------------------------------------------------

// Each stage is its own entry point. The runtime stage switch that used to
// share `hrcScalar` forced every dispatch to reserve registers for the widest
// path in the module (the native tracer), which throttled launches on the
// cheap 4-Mi-invocation draw and filter dispatches. One entry per stage keeps
// each pipeline's register footprint to its own call graph.

struct HrcIntervalThread {
    uint m_direction;
    int2 m_probe;
    uint m_parity;
    uint m_index;
    uint m_quadrant;
};

bool hrcIntervalThread(uint3 tid, uint count, out HrcIntervalThread thread) {
    const uint edge = g_hrc_stage.edge;
    thread.m_index = tid.x;
    thread.m_quadrant = g_hrc_stage.batchIntervalStride != 0u
                            ? g_hrc_stage.quadrantBase + g_hrc_stage.quadrantStride * tid.z
                            : g_hrc_stage.quadrant;
    if (thread.m_index >= hrcWidth(g_hrc_stage.level) * edge * count) return false;

    thread.m_direction = thread.m_index % count;
    const uint probe = thread.m_index / count;
    thread.m_parity = (probe % edge) / (edge / 2u);
    thread.m_probe = int2(probe / edge, probe % (edge / 2u));
    return true;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void hrcSource(uint3 tid : SV_DispatchThreadID) {
    const uint edge = g_hrc_stage.edge;
    if (tid.x >= edge * edge) return;
    hrcWriteSource(int2(tid.x % edge, tid.x / edge), tid.x);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void hrcTrace(uint3 tid : SV_DispatchThreadID) {
    HrcIntervalThread thread;
    if (!hrcIntervalThread(tid, hrcDirections(g_hrc_stage.level) + 1u, thread)) return;

    const TaggedRay value = hrcTraceInterval(
        g_hrc_stage.level, thread.m_probe, thread.m_parity, thread.m_direction, thread.m_index,
        thread.m_quadrant);
    g_hrc_intervals[hrcIntervalBase(thread.m_quadrant) + g_hrc_stage.intervalOffset + thread.m_index] =
        encodeTagged(g_hrc_stage.statusRecord, thread.m_index, value);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void hrcUpsweep(uint3 tid : SV_DispatchThreadID) {
    HrcIntervalThread thread;
    if (!hrcIntervalThread(tid, hrcDirections(g_hrc_stage.level) + 1u, thread)) return;

    const TaggedRay value = hrcUpsampleInterval(
        g_hrc_stage.level, thread.m_probe, thread.m_parity, thread.m_direction, thread.m_index,
        thread.m_quadrant);
    g_hrc_intervals[hrcIntervalBase(thread.m_quadrant) + g_hrc_stage.intervalOffset + thread.m_index] =
        encodeTaggedTrusted(value);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void hrcSky(uint3 tid : SV_DispatchThreadID) {
    HrcIntervalThread thread;
    if (!hrcIntervalThread(tid, hrcDirections(g_hrc_stage.level), thread)) return;

    hrcStoreR(
        thread.m_index,
        hrcSkyTerminal(
            g_hrc_stage.level, thread.m_probe, thread.m_parity, thread.m_direction, thread.m_index,
            thread.m_quadrant),
        thread.m_quadrant);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void hrcDown(uint3 tid : SV_DispatchThreadID) {
    HrcIntervalThread thread;
    if (!hrcIntervalThread(tid, hrcDirections(g_hrc_stage.level), thread)) return;

    hrcStoreR(
        thread.m_index,
        hrcDownMerge(
            g_hrc_stage.level, thread.m_probe, thread.m_parity, thread.m_direction, thread.m_index,
            thread.m_quadrant),
        thread.m_quadrant);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void hrcDrawCells(uint3 tid : SV_DispatchThreadID) {
    const uint edge = g_hrc_stage.edge;
    if (tid.x >= edge * edge) return;

    const uint quadrant = g_hrc_stage.batchIntervalStride != 0u
                              ? g_hrc_stage.quadrantBase + g_hrc_stage.quadrantStride * tid.z
                              : g_hrc_stage.quadrant;
    const int2 cell = int2(tid.x % edge, tid.x / edge);
    const int2 p = hrcWorld(cell, quadrant);
    const uint output = uint(p.x) + uint(p.y) * edge;
    const float3 contribution = hrcDraw(cell, output, quadrant);
    if (g_hrc_stage.batchIntervalStride != 0u) {
        g_hrc_accumulator[(quadrant + 1u) * edge * edge + output] = hrcFieldValue(contribution, output);
    } else {
        const float3 prior = quadrant == 0u ? float3(0.0) : hrcLoadDraw(output);
        g_hrc_accumulator[output] = hrcFieldValue(prior + contribution, output);
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void hrcAccumulate(uint3 tid : SV_DispatchThreadID) {
    const uint index = tid.x;
    const uint edge = g_hrc_stage.edge;
    if (index >= edge * edge) return;

    float3 sum = float3(0.0);
    for (uint quadrant = 0u; quadrant < 4u; ++quadrant) {
        sum += hrcLoadDraw((quadrant + 1u) * edge * edge + index);
    }
    g_hrc_accumulator[index] = hrcFieldValue(sum, index);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void hrcFilterCells(uint3 tid : SV_DispatchThreadID) {
    const uint index = tid.x;
    const uint edge = g_hrc_stage.edge;
    if (index >= edge * edge) return;

    g_hrc_result[index] = hrcFieldValue(hrcFilter(int2(index % edge, index / edge), index), index);
}
