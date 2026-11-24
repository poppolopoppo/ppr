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
RWStructuredBuffer<HrcScalarRGB> g_hrc_octants;
// Read-side view of the eight draw sectors for the arm-1 bridge.
StructuredBuffer<HrcScalarRGB> g_hrc_bridge_octants;
RWStructuredBuffer<PackedCH> g_hrc_ch_out;
RWStructuredBuffer<uint> g_hrc_source;
StructuredBuffer<uint> g_cell_role;
RWStructuredBuffer<HrcMediumRecord> g_hrc_medium_out;
StructuredBuffer<HrcMediumRecord> g_hrc_medium;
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

// Authored medium policy constants. The stored sigma is per native cell and is
// clamped before RGB9E5 packing so an overflow can never become vacuum.
static const float kOpaqueEquivalentSigmaPerM = 64.0;
static const float kHrcMaxStoredSigmaPerCell = 1024.0;
// A cell is a CH sink only when every channel reaches this per-cell depth.
static const float kBridgeTapSinkDepth = 8.0;
static const float kHrcY0 = 0.39894228040143267794;

// Phase 1 fixtures are native-cell media, not visibility masks. The supplied
// sigma is extinction per cell; source is already the asymptotic radiance.
HrcOptics hrcFixtureOptics(int2 cell, bool withSource) {
    const uint edge = g_hrc_stage.edge;
    const uint scene = g_hrc_stage.scene;
    HrcOptics value = {float3(0.0), float3(0.0), false};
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

// Deterministic per-native-cell extinction jitter. The mean of the hash is
// 0.5, so the row mean stays within 0.5% of the authored value. Sinks (64/m)
// and zero media are excluded.
static const float kHrcSigmaCellJitter = 0.35;
float hrcCellJitter(uint index) {
    uint h = index * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h = (h >> 22u) ^ h;
    return float(h & 0xffffu) / 65535.0;
}

float3 hrcJitterSigma(uint index, float3 sigma_per_m) {
    const float3 sigma = sigma_per_m * g_hrc_stage.cellSize;
    const bool sink = all(sigma_per_m >= float3(kOpaqueEquivalentSigmaPerM));
    if (sink || !any(sigma > 0.0)) return sigma;
    return sigma * (1.0 + kHrcSigmaCellJitter * (hrcCellJitter(index) - 0.5));
}

// The only place the ordered medium policy is implemented. Scene 0 publishes
// this record once per accepted attempt; no reader recomputes it.
HrcOptics hrcAuthoredOptics(int2 cell) {
    HrcOptics value = {float3(0.0), float3(0.0), false};
    const uint index = hrcNativeIndex(cell);
    const uint resolved = g_resolved_cells[index];
    const uint material = resolved & 0xffffu;
    const uint role = g_cell_role[index];
    if (material == 0u || role == kCellRoleEmpty) return value;

    const TerrainVisual visual = g_visuals[material];
    const bool form = (visual.surfaceFlags & kParticleFormSurfaceFlag) != 0u;
    const uint model = visual.transportModel;
    float3 sigma_per_m = float3(0.0);
    if (model == 0x103u) {
        sigma_per_m = form ? float3(visual.particleSigma[0], visual.particleSigma[1], visual.particleSigma[2])
                           : float3(visual.sigma[0], visual.sigma[1], visual.sigma[2]);
    } else if (model != 0x101u) {
        if (form) {
            sigma_per_m =
                float3(visual.particleSigma[0], visual.particleSigma[1], visual.particleSigma[2]);
        } else {
            sigma_per_m = float3(kOpaqueEquivalentSigmaPerM);
            // Finite very-high extinction replaces the hard wall. A full-cell
            // chord still encodes to zero transmittance; partial chords transmit.
        }
    }

    const float3 sigma = hrcJitterSigma(index, sigma_per_m);
    if (all(isfinite(sigma)) && all(sigma >= 0.0)) {
        value.sigma = sigma;
    } else {
        value.opaque = true;
    }

    if (model != 0x101u) {
        const SourceMaterial material_source = g_source_materials[material];
        const float3 emission = unpackSourceEmission(material_source);
        const float3 thermal = thermalRGB(unpackCellTemperature(resolved));
        const float fill = sourceFillFactor(g_best_row[index], g_cell_fill[index]);
        value.source = fill * (emission + thermal);
    }
    return value;
}

// The same truth table as hrcAuthoredOptics, returning only the per-cell
// extinction used by the neighbour/open test. It reads immutable publication
// inputs, never the medium record the source dispatch is writing.
float3 hrcAuthoredSigmaForIndex(uint index) {
    const uint resolved = g_resolved_cells[index];
    const uint material = resolved & 0xffffu;
    const uint role = g_cell_role[index];
    if (material == 0u || role == kCellRoleEmpty) return float3(0.0);

    const TerrainVisual visual = g_visuals[material];
    if (visual.transportModel == 0x101u) return float3(0.0);
    const bool form = (visual.surfaceFlags & kParticleFormSurfaceFlag) != 0u;
    float3 sigma_per_m = float3(0.0);
    if (visual.transportModel == 0x103u) {
        sigma_per_m = form ? float3(visual.particleSigma[0], visual.particleSigma[1], visual.particleSigma[2])
                           : float3(visual.sigma[0], visual.sigma[1], visual.sigma[2]);
    } else {
        sigma_per_m = form ? float3(visual.particleSigma[0], visual.particleSigma[1], visual.particleSigma[2])
                           : float3(kOpaqueEquivalentSigmaPerM);
    }
    return hrcJitterSigma(index, sigma_per_m);
}

float3 hrcPriorDC(int2 cell) {
    const float2 fine = (float2(cell) + 0.5) * 0.5 - 0.5;
    const int2 base = int2(floor(fine));
    const float2 fraction = fine - float2(base);
    const int2 last = int2(int(kFineCHEdge) - 1);
    float3 c0 = float3(0.0);
    float total = 0.0;
    for (uint tap = 0u; tap < 4u; ++tap) {
        const int2 offset = int2(int(tap % 2u), int(tap / 2u));
        const float weight =
            (offset.x == 0 ? 1.0 - fraction.x : fraction.x) *
            (offset.y == 0 ? 1.0 - fraction.y : fraction.y);
        if (weight <= 0.0) continue;
        const int2 index = clamp(base + offset, int2(0), last);
        const CH field = unpackCH(g_fine_ch[index.y * int(kFineCHEdge) + index.x]);
        c0 += field.m_coefficients[0] * weight;
        total += weight;
    }
    if (total <= 0.0) return float3(0.0);
    return max(float3(0.0), c0 / total * kHrcY0);
}

// Incident light and open fraction of a cell, measured over the same eight
// neighbours. A cell's own probe is not its incident field: for a dense wall it
// is dominated by the cell's own published radiance, so sampling it would let
// the wall return only the light it had already returned. The open neighbours
// are the faces the cell can actually see.
struct HrcIncident {
    float3 m_radiance;
    float m_open_fraction;
};

HrcIncident hrcIncident(int2 cell) {
    const int edge = int(g_hrc_stage.edge);
    float3 sum = float3(0.0);
    uint open = 0u;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) continue;
            const int2 p = cell + int2(dx, dy);
            const bool interior = all(p >= int2(0)) && all(p < int2(edge));
            // A sink neighbour is the far side of a light-tight wall and cannot
            // be an incident face. Outside the domain is open sky; hrcPriorDC
            // clamps the probe, so the border field is the best available value.
            if (interior && all(hrcAuthoredSigmaForIndex(hrcNativeIndex(p)) >= kBridgeTapSinkDepth)) continue;
            sum += hrcPriorDC(p);
            ++open;
        }
    }

    const float3 mean = open > 0u ? sum / float(open) : hrcPriorDC(cell);
    HrcIncident value = {mean, float(open) / 8.0};
    return value;
}

float3 hrcScatter(int2 cell, uint index, const HrcOptics optics) {
    const uint resolved = g_resolved_cells[index];
    const uint material = resolved & 0xffffu;
    if (material == 0u || g_cell_role[index] == kCellRoleEmpty) return float3(0.0);
    const TerrainVisual visual = g_visuals[material];
    if (visual.transportModel == 0x101u) return float3(0.0);
    // A zero-extinction cell contributes nothing to the trace: every chord
    // through it is fully transmissive, so its scatter term can never be
    // observed. Skip it instead of sampling the field for glass and vacuum.
    if (all(optics.sigma == float3(0.0))) return float3(0.0);

    const float3 albedo = unpackSourceDiffuse(g_source_materials[material]);
    const float fill = sourceFillFactor(g_best_row[index], g_cell_fill[index]);
    const HrcIncident incident = hrcIncident(cell);
    return fill * albedo * incident.m_open_fraction * incident.m_radiance;
}

// Scene 0 readers use the published record. Fixtures must never dereference the
// unbound medium/role descriptors.
HrcOptics hrcCellOptics(int2 cell) {
    HrcOptics value = {float3(0.0), float3(0.0), false};
    if (g_hrc_stage.scene != 0u) return hrcFixtureOptics(cell, true);

    const HrcMediumRecord record = g_hrc_medium[hrcNativeIndex(cell)];
    value.sigma = unpackRGB9E5(record.sigma);
    value.source = unpackRGB9E5(record.source) + unpackRGB9E5(record.scatter);
    value.opaque = (record.flags & kHrcMediumOpaqueFlag) != 0u;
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
    const HrcOptics optics = hrcCellOptics(cell);
    const uint index = hrcNativeIndex(cell);
    float3 source = optics.source;
    if (g_hrc_stage.scene != 0u && optics.opaque && all(isfinite(entry_normal))) {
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

void hrcWriteMedium(int2 cell, uint index) {
    const HrcOptics optics =
        (g_hrc_stage.scene != 0u) ? hrcFixtureOptics(cell, true) : hrcAuthoredOptics(cell);
    uint source_word = 0u;
    const uint source_category = rgb9e5PackCategory(optics.source);
    if (source_category != 0u) {
        numericRecordFailure(g_hrc_stage.statusRecord, source_category - 1u, index);
    } else {
        source_word = packRGB9E5(optics.source);
    }
    g_hrc_source[index] = source_word;

    if (g_hrc_stage.scene == 0u) {
        const float3 stored_sigma = clamp(optics.sigma, float3(0.0), float3(kHrcMaxStoredSigmaPerCell));
        const uint sigma_category = rgb9e5PackCategory(stored_sigma);
        HrcMediumRecord record = {};
        if (sigma_category != 0u) {
            numericRecordFailure(g_hrc_stage.statusRecord, sigma_category - 1u, index);
        } else {
            record.sigma = packRGB9E5(stored_sigma);
        }
        record.source = source_word;
        const float3 scatter = hrcScatter(cell, index, optics);
        const uint scatter_category = rgb9e5PackCategory(scatter);
        if (scatter_category != 0u) {
            numericRecordFailure(g_hrc_stage.statusRecord, scatter_category - 1u, index);
        } else {
            record.scatter = packRGB9E5(scatter);
        }
        record.flags = optics.opaque ? kHrcMediumOpaqueFlag : 0u;
        g_hrc_medium_out[index] = record;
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
    return hrcSegment(hrcPoint(level, p, parity), hrcPoint(level, p + int2(1, lateral), parity), index, quadrant);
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

struct HrcDrawSides {
    float3 m_side[2];
};

// The two draw cones kept separate. Summing them reproduces the previous
// quadrant value; the local base term is split evenly so each sector owns half.
HrcDrawSides hrcDrawSides(int2 cell, uint index, uint quadrant) {
    const int x = cell.x + 1;
    const bool even = (x & 1) == 0;
    const uint parity = uint((x ^ cell.y) & 1);
    // Keep parity rows separate. A negative row is exterior, not the last
    // row in the previous parity's allocation.
    const int2 parent = int2(x / 2, (cell.y - int(parity) - (x & 1)) / 2);
    const float2 start = hrcPoint(0u, parent, parity) + (even ? float2(-0.98, 0.0) : float2(0.02, 1.0));
    const TaggedRay local = hrcIntegrate(hrcWorld(cell, quadrant), 0.5, float2(0.0));
    const float3 base = local.l * (kSkyTwoPi * 0.125);
    HrcDrawSides sides;
    sides.m_side[0] = float3(0.0);
    sides.m_side[1] = float3(0.0);
    for (uint side = 0u; side < 2u; ++side) {
        const int2 far = parent + int2(1, side == 0u ? (even ? -1 : 0) : 1);
        const TaggedRay near = hrcSegment(start, hrcPoint(0u, far, parity), index, quadrant);
        const float3 merged = near.l * hrcCone(2u, side) + near.t * hrcLoadR(0u, far, parity, side, quadrant);
        const float3 transport = even ? 0.5 * (hrcLoadR(0u, parent, parity, side, quadrant) + merged) : merged;
        sides.m_side[side] = base + local.t * transport;
    }
    return sides;
}

float3 hrcDraw(int2 cell, uint index, uint quadrant) {
    const HrcDrawSides sides = hrcDrawSides(cell, index, quadrant);
    return sides.m_side[0] + sides.m_side[1];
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
    float3 sum = hrcLoadDraw(index);
    float weight = 1.0;
    const int2 cross[4] = {int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1)};
    for (uint tap = 0u; tap < 4u; ++tap) {
        const int2 p = cell + cross[tap];
        if (any(p < 0) || any(p >= edge)) continue;
        // All published cells are media now: the scalar field blends across a
        // material boundary. The kernel and border weights are unchanged.
        sum += 0.25 * hrcLoadDraw(uint(p.x + p.y * edge));
        weight += 0.25;
    }
    return sum / weight;
}

// ------------------------------------------------------------------
// eight-sector to fine-CH bridge
// ------------------------------------------------------------------
// The draw keeps its two cone contributions per quadrant as eight 45-degree
// sectors. This projects them into the packed 512-square order-4 CH field with
// a fixed matrix: sector centres are -22.5 + 45*s, the width is pi/4, and the
// fourth-order cosine is identically zero for this alignment. The DC sum
// matches the four-quadrant total.
[shader("compute")]
[numthreads(16, 16, 1)]
void hrcBridgeCH(uint2 probe : SV_DispatchThreadID) {
    const uint edge = g_hrc_stage.edge;
    const uint probe_edge = edge / 2u;
    if (probe.x >= probe_edge || probe.y >= probe_edge) return;

    const uint2 base = probe * 2u;
    float3 octant_mean[8];
    for (uint sector = 0u; sector < 8u; ++sector) {
        octant_mean[sector] = float3(0.0);
    }
    for (uint dy = 0u; dy < 2u; ++dy) {
        for (uint dx = 0u; dx < 2u; ++dx) {
            const uint2 cell = min(base + uint2(dx, dy), uint2(edge - 1u, edge - 1u));
            const uint cell_index = cell.x + cell.y * edge;
            for (uint sector = 0u; sector < 8u; ++sector) {
                const HrcScalarRGB value = g_hrc_bridge_octants[sector * edge * edge + cell_index];
                octant_mean[sector] += float3(value.r, value.g, value.b);
            }
        }
    }

    float3 mean = float3(0.0);
    for (uint sector = 0u; sector < 8u; ++sector) {
        // The 2x2 average is a spatially averaged sector integral, not a sector
        // mean; divide by the sector width before projecting.
        octant_mean[sector] *= 1.0 / 3.14159265358979323846;
        mean += octant_mean[sector];
    }
    mean *= 0.125;

    const float kInvY0 = 2.50662827463100050242; // 1 / (1/sqrt(2*pi))
    const float kSectorCos[8] = {0.9238795, 0.9238795, 0.3826834, -0.3826834,
                                 -0.9238795, -0.9238795, -0.3826834, 0.3826834};
    const float kSectorSin[8] = {-0.3826834, 0.3826834, 0.9238795, 0.9238795,
                                 0.3826834, -0.3826834, -0.9238795, -0.9238795};

    CH field;
    for (uint coefficient = 0u; coefficient < 9u; ++coefficient) {
        field.m_coefficients[coefficient] = float3(0.0);
    }
    field.m_coefficients[0] = mean * kInvY0;
    for (uint m = 1u; m <= 4u; ++m) {
        float3 cosine_sum = float3(0.0);
        float3 sine_sum = float3(0.0);
        for (uint sector = 0u; sector < 8u; ++sector) {
            const float c = kSectorCos[sector];
            const float s = kSectorSin[sector];
            float cm = 1.0;
            float sm = 0.0;
            for (uint step_index = 0u; step_index < m; ++step_index) {
                const float next_c = cm * c - sm * s;
                sm = sm * c + cm * s;
                cm = next_c;
            }
            cosine_sum += octant_mean[sector] * cm;
            sine_sum += octant_mean[sector] * sm;
        }
        const float kSector = 2.0 * sin(float(m) * 0.39269908169872415481) / (float(m) * 1.7724538509055160273);
        field.m_coefficients[2u * m - 1u] = kSector * cosine_sum;
        field.m_coefficients[2u * m] = kSector * sine_sum;
    }
    field.m_coefficients[7] = float3(0.0);
    // sin4 alternates across the eight sector centres; it is sampling Nyquist,
    // not resolvable directional content. Low-pass it with the existing cos4
    // zeroing; DC is unchanged.
    field.m_coefficients[8] = float3(0.0);

    g_hrc_ch_out[probe.x + probe.y * probe_edge] = packCH(field);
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
    hrcWriteMedium(int2(tid.x % edge, tid.x / edge), tid.x);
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
    const HrcDrawSides sides = hrcDrawSides(cell, output, quadrant);
    const float3 contribution = sides.m_side[0] + sides.m_side[1];
    if (g_hrc_stage.batchIntervalStride != 0u) {
        g_hrc_accumulator[(quadrant + 1u) * edge * edge + output] = hrcFieldValue(contribution, output);
        const uint octant = (quadrant * 2u) * edge * edge + output;
        g_hrc_octants[octant] = hrcFieldValue(sides.m_side[0], output);
        g_hrc_octants[octant + edge * edge] = hrcFieldValue(sides.m_side[1], output);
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
