// World-space scalar HRC. One batch contains both staggered lattices of one
// quadrant. The host orders dependent dispatches and reuses the batch storage.
#include "world_lighting_hrc_interval.slang"
#include "world_lighting_sky.slang"
#include "thermal_emission.slang"

// Prior accepted fine field for one diffuse feedback iteration.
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
struct HrcProbeSector {
    HrcScalarRGB raw;
    HrcScalarRGB display;
};
RWStructuredBuffer<HrcScalarRGB> g_hrc_accumulator;
RWStructuredBuffer<HrcScalarRGB> g_hrc_result;
RWStructuredBuffer<HrcScalarRGB> g_hrc_octants;
// Read-side view of the eight native sectors for the filter/reduction pass.
StructuredBuffer<HrcScalarRGB> g_hrc_bridge_octants;
[[vk::image_format("rgba16f")]]
RWTexture2D<float4> g_hrc_display_dc_out;
RWStructuredBuffer<PackedDisplayCHAC> g_hrc_display_ac_out;
RWStructuredBuffer<PackedCH> g_hrc_feedback_ch_out;
StructuredBuffer<uint> g_hrc_exposed;
RWStructuredBuffer<uint> g_hrc_display_incident_out;
StructuredBuffer<uint> g_hrc_display_incident;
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
static const float kHrcMaxStoredSigmaPerCell = 1024.0;
static const float kHrcY0 = 0.39894228040143267794;
// Separable instantaneous equivalent of the four-phase shifted footprint:
// averaging a 2x2 box at the four quarter-cell offsets collapses to this
// 4-tap kernel per axis, so the probe knots soften without a history, lag
// or cycle sparkle.
static const float kHrcShiftedFootprint[4] = {0.0625, 0.4375, 0.4375, 0.0625};

// ------------------------------------------------------------------
// cached exposed-face geometry
// ------------------------------------------------------------------

struct HrcExposureFrame {
    uint edge;
    uint jump;
    uint mode;
    float cellSize;
};

ConstantBuffer<HrcExposureFrame> g_hrc_exposure;
StructuredBuffer<uint> g_hrc_jump_in;
RWStructuredBuffer<uint> g_hrc_jump_out;
RWStructuredBuffer<uint> g_hrc_jump_args;
RWStructuredBuffer<HrcProbeSector> g_hrc_probe_sectors_out;
StructuredBuffer<HrcProbeSector> g_hrc_probe_sectors;

// Cached words hold signed 11-bit X/Y offsets, four axial exposure bits and
// a sink bit. A sink with no seed in the world retains a zero offset.
// During flooding, the low 21 bits instead hold a one-based seed index.
static const uint kHrcExposedAxisShift = 22u;
static const uint kHrcExposedSink = 1u << 26u;
static const uint kHrcSeedMask = (1u << 21u) - 1u;
static const int2 kHrcExposureAxes[4] = {int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1)};

bool hrcExposedSink(uint record) { return (record & kHrcExposedSink) != 0u; }

int2 hrcExposedOffset(uint record) {
    return int2(int(record << 21u) >> 21, int(record << 10u) >> 21);
}

bool resolvedCellIsSink(uint resolved) {
    const uint material = unpackCellMaterial(resolved);
    if (material == 0u) return false;

    const TerrainVisual visual = g_visuals[material];
    if (visual.material != material) return false;

    return authoredCellIsSink(
        visual.transportModel, visual.surfaceFlags, float3(visual.sigma[0], visual.sigma[1], visual.sigma[2]),
        float3(visual.particleSigma[0], visual.particleSigma[1], visual.particleSigma[2]), g_hrc_exposure.cellSize);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void hrcResetExposure() {
    g_hrc_jump_args[0] = 0u;
    g_hrc_jump_args[1] = g_hrc_exposure.edge / 16u;
    g_hrc_jump_args[2] = 1u;
}

[shader("compute")]
[numthreads(16, 16, 1)]
void hrcSeedExposure(uint2 cell : SV_DispatchThreadID) {
    const uint edge = g_hrc_exposure.edge;
    const uint index = cell.x + cell.y * edge;
    const bool sink = resolvedCellIsSink(g_resolved_cells[index]);
    g_hrc_jump_out[index] = sink ? kHrcExposedSink : index + 1u;

    const bool changed = g_hrc_exposure.mode == 0u ? index == 0u : sink != hrcExposedSink(g_hrc_exposed[index]);
    if (changed) InterlockedOr(g_hrc_jump_args[0], edge / 16u);
}

int2 hrcSeedOffset(uint seed, int2 cell, uint edge) {
    const uint index = seed - 1u;
    return int2(index % edge, index / edge) - cell;
}

[shader("compute")]
[numthreads(16, 16, 1)]
void hrcFloodExposure(uint2 cell : SV_DispatchThreadID) {
    const uint edge = g_hrc_exposure.edge;
    const uint index = cell.x + cell.y * edge;
    const uint local = g_hrc_jump_in[index];
    const bool final = g_hrc_exposure.mode != 0u;
    if (!hrcExposedSink(local)) {
        g_hrc_jump_out[index] = final ? 0u : local;
        return;
    }

    const int step = int(g_hrc_exposure.jump);
    uint seed = local & kHrcSeedMask;
    int distance = 0x7fffffff;
    if (seed != 0u) {
        const int2 offset = hrcSeedOffset(seed, int2(cell), edge);
        distance = dot(offset, offset);
    }

    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) continue;

            const int2 neighbour = int2(cell) + int2(dx, dy) * step;
            if (any(neighbour < 0) || any(neighbour >= int(edge))) continue;

            const uint candidate = g_hrc_jump_in[neighbour.x + neighbour.y * int(edge)] & kHrcSeedMask;
            if (candidate == 0u) continue;

            const int2 offset = hrcSeedOffset(candidate, int2(cell), edge);
            const int candidate_distance = dot(offset, offset);
            if (candidate_distance < distance || (candidate_distance == distance && candidate < seed)) {
                seed = candidate;
                distance = candidate_distance;
            }
        }
    }

    if (!final) {
        g_hrc_jump_out[index] = kHrcExposedSink | seed;
        return;
    }

    uint exposed = kHrcExposedSink;
    for (uint face = 0u; face < 4u; ++face) {
        const int2 neighbour = int2(cell) + kHrcExposureAxes[face];
        if (any(neighbour < 0) || any(neighbour >= int(edge))) continue;
        if (!hrcExposedSink(g_hrc_jump_in[neighbour.x + neighbour.y * int(edge)])) {
            exposed |= 1u << (kHrcExposedAxisShift + face);
        }
    }
    if (seed != 0u) {
        const int2 offset = hrcSeedOffset(seed, int2(cell), edge);
        exposed |= (uint(offset.x) & 0x7ffu) | ((uint(offset.y) & 0x7ffu) << 11u);
    }
    g_hrc_jump_out[index] = exposed;
}

bool hrcIsDense(const HrcOptics optics) {
    return optics.opaque || all(optics.sigma >= kBridgeTapSinkDepth);
}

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

float3 hrcScatter(int2 cell, uint index, const HrcOptics optics) {
    // A cell-quantized isotropic order cannot represent the incident light on
    // a light-tight cell's individual faces. The hit-face gather owns those.
    // Vacuum and receive-only cells also have no observable scatter.
    if (hrcIsDense(optics) || all(optics.sigma == float3(0.0))) return float3(0.0);

    const uint material = g_resolved_cells[index] & 0xffffu;
    const float3 albedo = unpackSourceDiffuse(g_source_materials[material]);
    const float fill = sourceFillFactor(g_best_row[index], g_cell_fill[index]);
    // A binary open-neighbour mask would introduce cell-scale discontinuities
    // into the otherwise bilinearly smooth incident field in transmissive media.
    return fill * albedo * hrcPriorDC(cell);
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
// directional harmonic onto the incident face. This keeps the wall return
// on the side hit by the ray instead of storing it in the isotropic source cache.
float3 hrcPriorFace(int2 cell, float2 normal, bool diagonal) {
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
    const float3 first = diagonal ? c1 * normal.x + c2 * normal.y
                                  : normal.x != 0.0 ? c1 * normal.x : c2 * normal.y;
    return max(float3(0.0), mean + first * (0.78539816339744830962 * 0.56418958354775628694));
}

float3 priorFaceIrradiance(int2 cell, float2 normal) {
    return hrcPriorFace(cell, normal, false);
}

TaggedRay hrcIntegrate(int2 cell, float distance, float2 entry_normal) {
    const HrcOptics optics = hrcCellOptics(cell);
    const uint index = hrcNativeIndex(cell);
    float3 source = optics.source;
    if ((optics.opaque || (g_hrc_stage.scene == 0u && hrcIsDense(optics))) && all(isfinite(entry_normal))) {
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
    HrcOptics optics =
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

        // Classify the same depth the trace decodes, so packing near the
        // threshold cannot give a cell both kinds of feedback.
        optics.sigma = unpackRGB9E5(record.sigma);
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

// Presentation uses the brightest exposed axial face. Buried cells use the
// nearest open cell instead; normalize long offsets before projecting the lobe.
float3 hrcDisplayFaceIrradiance(int2 cell, uint exposed) {
    const uint axes = (exposed >> kHrcExposedAxisShift) & 0xfu;
    if (axes != 0u) {
        float3 incident = float3(0.0);
        for (uint face = 0u; face < 4u; ++face) {
            if ((axes & (1u << face)) == 0u) continue;

            const int2 offset = kHrcExposureAxes[face];
            incident = max(incident, priorFaceIrradiance(cell + offset, -float2(offset)));
        }
        return incident;
    }

    const int2 offset = hrcExposedOffset(exposed);
    if (all(offset == 0)) return float3(0.0);

    return hrcPriorFace(cell + offset, normalize(-float2(offset)), true);
}

// The two draw cones kept separate. Summing them reproduces the previous
// quadrant value. Scene 0 also publishes a separate local display term for
// sinks: exposed-face incident light and no transmitted sector.
HrcDrawSides hrcDrawSides(int2 cell, uint index, uint quadrant, bool write_display) {
    const int2 world = hrcWorld(cell, quadrant);
    if (g_hrc_stage.scene == 0u && write_display) {
        const uint exposed = g_hrc_exposed[index];
        if (hrcExposedSink(exposed)) {
            g_hrc_display_incident_out[index] = packRGB9E5(hrcDisplayFaceIrradiance(world, exposed));
        }
    }

    const int x = cell.x + 1;
    const bool even = (x & 1) == 0;
    const uint parity = uint((x ^ cell.y) & 1);
    // Keep parity rows separate. A negative row is exterior, not the last
    // row in the previous parity's allocation.
    const int2 parent = int2(x / 2, (cell.y - int(parity) - (x & 1)) / 2);
    const float2 start = hrcPoint(0u, parent, parity) + (even ? float2(-0.98, 0.0) : float2(0.02, 1.0));
    const TaggedRay local = hrcIntegrate(world, 0.5, float2(0.0));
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

float3 hrcRgb(HrcScalarRGB rgb) {
    return float3(rgb.r, rgb.g, rgb.b);
}

float3 hrcFilterTap(float3 center, float3 left, float3 right, float3 below, float3 above, uint neighbours, uint index) {
    // Preserve the native cross's addition order before reducing across taps.
    const float3 filtered = (center + 0.25 * left + 0.25 * right + 0.25 * below + 0.25 * above) /
                            (1.0 + 0.25 * float(neighbours));
    return hrcRgb(hrcFieldValue(filtered, index));
}

// ------------------------------------------------------------------
// eight-sector to fine-CH bridge
// ------------------------------------------------------------------
// The draw keeps its two cone contributions per quadrant as eight 45-degree
// sectors. This projects them into the packed 512-square order-4 CH field with
// a fixed matrix: sector centres are -22.5 + 45*s, the width is pi/4, and the
// fourth-order cosine is identically zero for this alignment. The DC sum
// matches the four-quadrant total for the unchanged feedback projection.
CH hrcProjectCH(float3 octant_mean[8], float3 display_incident) {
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
    field.m_coefficients[0] = (mean + display_incident) * kInvY0;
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
    // not resolvable directional content. Keep the existing order-4 zeroing.
    field.m_coefficients[8] = float3(0.0);

    return field;
}

[shader("compute")]
[numthreads(16, 16, 1)]
void hrcBridgeCH(uint2 probe : SV_DispatchThreadID) {
    const uint edge = g_hrc_stage.edge;
    const uint probe_edge = edge / 2u;
    if (probe.x >= probe_edge || probe.y >= probe_edge) return;

    const uint index = probe.x + probe.y * probe_edge;
    const uint2 base = probe * 2u;
    uint open_mask = 0u;
    float3 display_incident = float3(0.0);
    if (g_hrc_stage.scene == 0u) {
        for (uint tap = 0u; tap < 4u; ++tap) {
            const uint2 cell = base + uint2(tap % 2u, tap / 2u);
            const uint cell_index = cell.x + cell.y * edge;
            if (hrcExposedSink(g_hrc_exposed[cell_index])) {
                display_incident += unpackRGB9E5(g_hrc_display_incident[cell_index]);
            } else {
                open_mask |= 1u << tap;
            }
        }
    }

    float3 raw_octants[8];
    float3 display_octants[8];
    for (uint sector = 0u; sector < 8u; ++sector) {
        const HrcProbeSector pair = g_hrc_probe_sectors[sector * probe_edge * probe_edge + index];
        raw_octants[sector] = hrcRgb(pair.raw);
        display_octants[sector] = hrcRgb(pair.display);
    }

    // Share the sector fetch, not the two harmonic reductions. Fusing their
    // arithmetic can change how the driver contracts near-cancelling sums,
    // including the packed AC scale.
    const CH projected = hrcProjectCH(raw_octants, float3(0.0));
    g_hrc_feedback_ch_out[index] = packCH(projected);
    if (g_hrc_stage.scene != 0u) return;

    // For each sink use only its local incident value (isotropic), with zero
    // contribution from transported sectors. Only open taps read filtered CH inputs.
    uint dc;
    PackedDisplayCHAC ac;
    if (open_mask == 0u) {
        // A fully dense probe inside thick opaque terrain is the artifact the
        // shifted footprint targets: its four native display values are a hard
        // 2-cell box. Average the 4x4 native neighbourhood with the separable
        // kernel when all sixteen cells are dense, and keep the plain box at
        // rims or thin features where the neighbourhood is mixed.
        const int2 first = int2(base) - int2(1);
        const int last = int(edge) - 1;
        float3 smoothed = float3(0.0);
        bool fully_dense = true;
        for (int dy = 0; dy < 4 && fully_dense; ++dy) {
            for (int dx = 0; dx < 4; ++dx) {
                const int2 cell = clamp(first + int2(dx, dy), int2(0), int2(last));
                const uint cell_index = uint(cell.x) + uint(cell.y) * edge;
                if (!hrcExposedSink(g_hrc_exposed[cell_index])) {
                    fully_dense = false;
                    break;
                }
                smoothed += kHrcShiftedFootprint[dx] * kHrcShiftedFootprint[dy] *
                            unpackRGB9E5(g_hrc_display_incident[cell_index]);
            }
        }

        const float3 buried = fully_dense ? smoothed : display_incident * 0.25;
        dc = packRGB9E5(buried / kHrcY0);
        ac = {};
    } else {
        const CH display = hrcProjectCH(display_octants, display_incident * 0.25);
        dc = packRGB9E5(display.m_coefficients[0]);
        ac = packDisplayCHAC(display);
    }

    g_hrc_display_dc_out[probe] = displayCHTexel(dc);
    g_hrc_display_ac_out[index] = ac;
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
    const HrcDrawSides sides = hrcDrawSides(cell, output, quadrant, tid.z == 0u);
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
    // The native scalar test seam reads the unfiltered quadrant sum. No
    // display or feedback stage consumes this result.
    g_hrc_result[index] = hrcFieldValue(sum, index);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void hrcFilterCells(uint3 tid : SV_DispatchThreadID) {
    const uint edge = g_hrc_stage.edge;
    const uint probe_edge = edge / 2u;
    if (tid.x >= probe_edge * probe_edge || tid.z >= 8u) return;

    const uint x = 2u * (tid.x % probe_edge);
    const uint y = 2u * (tid.x / probe_edge);
    const uint index = x + y * edge;
    const uint address = tid.z * edge * edge + index;
    const float3 c00 = hrcRgb(g_hrc_bridge_octants[address]);
    const float3 c10 = hrcRgb(g_hrc_bridge_octants[address + 1u]);
    const float3 c01 = hrcRgb(g_hrc_bridge_octants[address + edge]);
    const float3 c11 = hrcRgb(g_hrc_bridge_octants[address + edge + 1u]);
    const float3 raw_sum = ((c00 + c10) + c01) + c11;

    // Each thread owns four native centres of one sector. Their cross taps
    // reuse those four values and need only eight unique axial halo values.
    const bool left = x > 0u;
    const bool right = x + 2u < edge;
    const bool below = y > 0u;
    const bool above = y + 2u < edge;
    const float3 l0 = left ? hrcRgb(g_hrc_bridge_octants[address - 1u]) : float3(0.0);
    const float3 l1 = left ? hrcRgb(g_hrc_bridge_octants[address + edge - 1u]) : float3(0.0);
    const float3 r0 = right ? hrcRgb(g_hrc_bridge_octants[address + 2u]) : float3(0.0);
    const float3 r1 = right ? hrcRgb(g_hrc_bridge_octants[address + edge + 2u]) : float3(0.0);
    const float3 b0 = below ? hrcRgb(g_hrc_bridge_octants[address - edge]) : float3(0.0);
    const float3 b1 = below ? hrcRgb(g_hrc_bridge_octants[address - edge + 1u]) : float3(0.0);
    const float3 a0 = above ? hrcRgb(g_hrc_bridge_octants[address + 2u * edge]) : float3(0.0);
    const float3 a1 = above ? hrcRgb(g_hrc_bridge_octants[address + 2u * edge + 1u]) : float3(0.0);

    const float3 f00 = hrcFilterTap(c00, l0, c10, b0, c01, 2u + uint(left) + uint(below), index);
    const float3 f10 = hrcFilterTap(c10, c00, r0, b1, c11, 2u + uint(right) + uint(below), index + 1u);
    const float3 f01 = hrcFilterTap(c01, l1, c11, c00, a0, 2u + uint(left) + uint(above), index + edge);
    const float3 f11 = hrcFilterTap(c11, c01, r1, c10, a1, 2u + uint(right) + uint(above), index + edge + 1u);
    const float3 filtered_sum =
        ((hrcExposedSink(g_hrc_exposed[index]) ? float3(0.0) : f00) +
         (hrcExposedSink(g_hrc_exposed[index + 1u]) ? float3(0.0) : f10)) +
         (hrcExposedSink(g_hrc_exposed[index + edge]) ? float3(0.0) : f01) +
         (hrcExposedSink(g_hrc_exposed[index + edge + 1u]) ? float3(0.0) : f11);

    const HrcProbeSector pair = {{raw_sum.x, raw_sum.y, raw_sum.z}, {filtered_sum.x, filtered_sum.y, filtered_sum.z}};
    g_hrc_probe_sectors_out[tid.z * probe_edge * probe_edge + tid.x] = pair;
}
