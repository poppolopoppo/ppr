// ------------------------------------------------------------------
// deterministic categorical native-cell projection
// ------------------------------------------------------------------
// One resolved word per native cell. Every candidate is reduced through two
// row-major uint32 scratch grids with 32-bit atomic minima only: best_key holds
// the ordered distance/class key, best_row the stable-ID metadata row rank that
// owns the winning key. Dispatch order and GPU wave layout never select the
// winner, and no winning payload races with the index reduction.
//
// A third row-major uint32 grid accumulates the cell's Q16 physical fill with a
// 32-bit saturating compare/exchange loop. The accumulator holds the exact
// capacity instead of wrapping to empty when a cell over-fills; it is still an
// integer, so the final sum is order-independent under the same contract as the
// key minima and it never feeds the winner selection.
#include "grid_particle_native.slang"
#include "numeric_status.slang"
#include "world_lighting_codec.slang"

struct ProjectionFrame {
    float origin;
    float edge;
    uint count;
    uint movingCount;
    uint materialCount;
    uint statusRecord;
    uint reserved0;
    uint reserved1;
};

ConstantBuffer<ProjectionFrame> g_projection;
StructuredBuffer<MetadataRow> g_metadata;
StructuredBuffer<NumericalRow> g_numerical;
StructuredBuffer<TerrainVisual> g_visuals;
StructuredBuffer<uint> g_terrain;
RWStructuredBuffer<uint> g_best_key;
RWStructuredBuffer<uint> g_best_row;
RWStructuredBuffer<uint> g_cell_fill;
RWStructuredBuffer<uint> g_resolved;
// One role word per native cell: 0 empty, 1 terrain, 2 particle. ResolveCells
// overwrites every cell, so this grid never needs a clear.
RWStructuredBuffer<uint> g_cell_role_out;

// Q16 fixed-point quantum of one cell's physical fill. The accumulator's exact
// capacity is UINT32_MAX quanta = 65535 + 65535/65536 cell volumes.
static const float kFillQuantum = 65536.0;
// The smallest positive normal binary32 value. A finite fill below it is not a
// representable physical volume and is reported as malformed input.
static const float kMinNormalFill = 1.17549435e-38;

static const uint kProjectionStatusClear = 0u;
static const uint kProjectionStatusKeys = 1u;
static const uint kProjectionStatusRows = 2u;
static const uint kProjectionStatusCells = 3u;

// Saturating Q16 fill accumulation. Zero bits keep the legacy "unavailable"
// meaning. A nonfinite, negative (including negative zero) or positive
// subnormal fill is malformed: it reports invalid state at its metadata row and
// contributes nothing, without discarding the row's otherwise-valid categorical
// nomination. A positive normal fill at or above one whole cell volume reports
// range and contributes the exact capacity; the test happens before scaling
// because float(UINT_MAX) rounds to 2^32. Overflow of the sum publishes the
// capacity and reports the native cell index, while a result that lands exactly
// on the capacity is not an error.
void addCellFill(uint cell, uint row, float fill) {
    if (asuint(fill) == 0u) return;
    if (!isfinite(fill) || fill < 0.0 || fill < kMinNormalFill) {
        numericRecordFailure(kProjectionStatusKeys, kNumericInvalidState, row);
        return;
    }

    uint quanta = 0xffffffffu;
    if (fill >= kFillQuantum) {
        numericRecordFailure(kProjectionStatusKeys, kNumericRangeError, cell);
    } else {
        quanta = uint(round(fill * kFillQuantum));
    }

    // The fill grid is cleared before the key reduction, and every retry starts
    // from the value a previous compare/exchange reported: a plain load here
    // would read a word other invocations are atomically updating.
    uint original = 0u;
    for (;;) {
        const bool overflow = quanta > (0xffffffffu - original);
        if (overflow) numericRecordFailure(kProjectionStatusKeys, kNumericRangeError, cell);

        const uint next = overflow ? 0xffffffffu : original + quanta;
        uint observed;
        InterlockedCompareExchange(g_cell_fill[cell], original, next, observed);
        if (observed == original) return;
        original = observed;
    }
}

// Candidate state: 0 accepted, 1 rejected (nonfinite, out-of-domain or
// otherwise invalid), 4 inactive (an ordinary skip, not a failure). The
// projection has no representational range: word 1 stays UINT32_MAX here, and
// only the separate source/transport/fine stage records use it.
static const uint kProjectionCandidateInactive = 4u;

struct ProjectionCandidate {
    uint cell;
    uint key;
    uint status;
};

// The single native-cell coordinate, distance-key and classification helper.
// Both reductions call it so their comparison operands are bit-identical:
// (native - (cell + 0.5)) squared per axis with the same ordered multiply/add,
// canonicalized zero, and the transparent receive-only class bit above the
// positive binary32 distance bits. The exact closed maximum endpoint belongs to
// the last cell; a genuinely outside or nonfinite position is rejected, never
// clamped into the scene.
ProjectionCandidate projectionCandidate(
    MetadataRow metadata, NumericalRow hot, bool sourceValid, ProjectionFrame frame) {
    ProjectionCandidate result = {0u, 0u, 0u};
    if (!sourceValid) {
        result.status = 1u;
        return result;
    }

    float enabled = hot.enabled;
    if (!isfinite(enabled)) {
        result.status = 1u;
        return result;
    }

    if (enabled <= 0.0) {
        result.status = kProjectionCandidateInactive;
        return result;
    }

    float2 native = float2(hot.positionX, hot.positionY) - frame.origin;
    if (!all(isfinite(native))) {
        result.status = 1u;
        return result;
    }

    uint material = metadata.materialTemperature & 0xffffu;
    if (material == 0u || material >= frame.materialCount) {
        result.status = 1u;
        return result;
    }

    // An in-range palette slot may be a sparse hole: its row is addressable but
    // its authored identity is zero (or another material). Reject it before
    // classification, fill or nomination instead of admitting an occluder the
    // terrain readers would discard.
    if (g_visuals[material].material != material) {
        result.status = 1u;
        return result;
    }

    if (any(native < 0.0) || any(native > frame.edge)) {
        result.status = 1u;
        return result;
    }

    uint edge = uint(frame.edge);
    uint2 cell = min(uint2(floor(min(native, float2(frame.edge)))), uint2(edge - 1u));
    float2 delta = native - (float2(cell) + 0.5);
    float distance2 = delta.x * delta.x + delta.y * delta.y;
    if (distance2 == 0.0) distance2 = 0.0;

    TerrainVisual visual = particleTerrainVisual(g_visuals[material]);
    // Emission eligibility follows the emitted radiance, not the strength alone,
    // so a glass-like cell with strength 1 and a black colour is receive-only.
    bool emits = max(max(visual.emissive[0], visual.emissive[1]), visual.emissive[2]) > 0.0
              && visual.emissiveStrength > 0.0;
    bool receiveOnly = (visual.surfaceFlags & 1u) != 0u && !emits;

    result.cell = cell.y * edge + cell.x;
    result.key = (receiveOnly ? 0x80000000u : 0u) | asuint(distance2);
    return result;
}

// ------------------------------------------------------------------
// scratch and status clear
// ------------------------------------------------------------------
[shader("compute")]
[numthreads(256, 1, 1)]
void clearWinners(uint3 id: SV_DispatchThreadID) {
    uint cells = uint(g_projection.edge) * uint(g_projection.edge);
    if (id.x < cells) {
        g_best_key[id.x] = 0xffffffffu;
        g_best_row[id.x] = 0xffffffffu;
        g_cell_fill[id.x] = 0u;
    }

    if (id.x < kNumericStatusRecords * kNumericStatusWords) {
        uint word = id.x % kNumericStatusWords;
        g_numeric_status[id.x] = word < 2u ? kNoNumericIndex : 0u;
    }
}

// ------------------------------------------------------------------
// ordered key and row reductions
// ------------------------------------------------------------------
[shader("compute")]
[numthreads(256, 1, 1)]
void reduceKeys(uint3 id: SV_DispatchThreadID) {
    if (id.x >= g_projection.count) return;

    MetadataRow metadata = g_metadata[id.x];
    // Gas is not a categorical candidate: it never nominates a cell.
    if (metadata.sourceRow == 0xffffffffu) return;

    bool sourceValid = metadata.sourceRow < g_projection.movingCount;
    NumericalRow hot = (NumericalRow)0;
    if (sourceValid) hot = g_numerical[metadata.sourceRow];

    ProjectionCandidate candidate = projectionCandidate(metadata, hot, sourceValid, g_projection);
    if (candidate.status == kProjectionCandidateInactive) return;
    if (candidate.status != 0u) {
        // Every rejected candidate (nonfinite, out-of-domain, invalid material
        // or source) is an invalid-state failure. There is no projection range
        // error; representational overflow belongs to the source/transport
        // stage records.
        numericRecordFailure(g_projection.statusRecord, kNumericInvalidState, id.x);
        return;
    }

    // Existing terrain material takes precedence in its cell.
    if (g_terrain[candidate.cell] != 0u) return;

    // Every admitted categorical candidate contributes its own Q16 physical
    // fill exactly once, so the source stage can scale the cell's emitted
    // radiance by the fill of the whole cell rather than by one winner. A row
    // with unavailable fill contributes zero; the source stage then keeps the
    // legacy full value. Malformed fill reports invalid state at this metadata
    // row and contributes nothing, but the row still nominates. Gas returned
    // above and terrain-owned cells returned just before, so neither
    // contributes fill or nominates the cell.
    addCellFill(candidate.cell, id.x, asfloat(metadata.physicalFillBits));

    InterlockedMin(g_best_key[candidate.cell], candidate.key);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void reduceRows(uint3 id: SV_DispatchThreadID) {
    if (id.x >= g_projection.count) return;

    MetadataRow metadata = g_metadata[id.x];
    if (metadata.sourceRow == 0xffffffffu) return;

    bool sourceValid = metadata.sourceRow < g_projection.movingCount;
    NumericalRow hot = (NumericalRow)0;
    if (sourceValid) hot = g_numerical[metadata.sourceRow];

    ProjectionCandidate candidate = projectionCandidate(metadata, hot, sourceValid, g_projection);
    if (candidate.status == kProjectionCandidateInactive) return;
    // Rejected candidates were already reported by reduceKeys; they own no key.
    if (candidate.status != 0u) return;
    if (g_terrain[candidate.cell] != 0u) return;

    // Only the completed winning key admits a row, so the metadata-row rank
    // resolves exact binary32 distance ties by stable ID and no payload write
    // races with the key reduction.
    if (candidate.key != g_best_key[candidate.cell]) return;

    InterlockedMin(g_best_row[candidate.cell], id.x);
}

// ------------------------------------------------------------------
// full-domain resolve
// ------------------------------------------------------------------
[shader("compute")]
[numthreads(256, 1, 1)]
void resolveCells(uint3 id: SV_DispatchThreadID) {
    uint cells = uint(g_projection.edge) * uint(g_projection.edge);
    if (id.x >= cells) return;

    // Every cell is overwritten: terrain, the selected particle's packed
    // material/temperature word, or the all-zero empty cell. The role records
    // which of those produced it, so no later stage infers ownership from a
    // winner grid or a palette flag.
    uint resolved = g_terrain[id.x];
    uint role = 0u;
    if (resolved != 0u) {
        const uint material = unpackCellMaterial(resolved);
        if (material == 0u || material >= g_projection.materialCount ||
            g_visuals[material].material != material) {
            // A malformed or sparse-hole terrain word is contained as empty
            // before any reader can index the visual palette with it. The word
            // stays nonzero, so the particle candidate cannot take over this
            // cell through the precedence rule.
            numericRecordFailure(g_projection.statusRecord, kNumericInvalidState, id.x);
            resolved = 0u;
        } else {
            role = 1u;
        }
    } else {
        uint row = g_best_row[id.x];
        if (row != 0xffffffffu) {
            uint word = g_metadata[row].materialTemperature;
            if ((word & 0xffffu) != 0u) {
                resolved = word;
                role = 2u;
            }
        }
    }

    g_resolved[id.x] = resolved;
    g_cell_role_out[id.x] = role;
}
