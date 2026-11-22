// ------------------------------------------------------------------
// fine CH reconstruction and temporal accumulation
// ------------------------------------------------------------------
// 512x512 probes, one 32-byte record each. Every invocation gathers the four
// clamped L1 probes around its fine centre, builds the 64 nominal L1
// connectors, traces only the near connector segment against the current
// resolved occupancy and cached source, merges each connector with the L1
// probe's retained interval at its own last trace direction, and fits one
// signed circular harmonic field.
//
// The immutable accepted prior feeds both the hit-side gather and temporal
// accumulation. Every invocation writes its full candidate record.
#include "world_lighting_trace.slang"
#include "world_lighting_schedule.slang"

StructuredBuffer<PackedCH> g_fine_ch;
RWStructuredBuffer<PackedCH> g_fine_ch_out;
StructuredBuffer<uint> g_best_row;
StructuredBuffer<uint> g_cell_fill;
StructuredBuffer<SourceMaterial> g_source_materials;

#include "world_lighting_ch.slang"
#include "world_lighting_hit.slang"

struct FineFrame {
    uint m_frame_low;
    uint m_frame_high;
    uint m_fine_edge;
    uint m_status_record;
    float m_current_weight;
    uint m_first_field;
    uint m_reserved0;
    uint m_reserved1;
};

ConstantBuffer<FineFrame> g_fine;
StructuredBuffer<uint2> g_cascades;

static const float kFineOriginOffset = 0.001;
static const float kFineConnectorHalfExtent = 4.0;

// ------------------------------------------------------------------
// per-probe schedule and connector geometry
// ------------------------------------------------------------------

// L1 probe frame. The probe index is already clamped to the L1 domain by the
// caller before this derives its group, validity or trace frame.
CascadeProbeFrame fineProbeFrame(uint2 probe) {
    uint2 group = probe / 2u;
    uint local = (probe.x % 2u) + 2u * (probe.y % 2u);
    uint phase = cascadeGroupPhase(group, 1u);
    return cascadeProbeFrame(g_fine.m_frame_low, g_fine.m_frame_high, phase, local);
}

PackedCH fineZeroCH() {
    PackedCH result;
    result.m_dc = 0u;
    result.m_scale = 0.0;
    result.m_ac[0] = 0u;
    result.m_ac[1] = 0u;
    result.m_ac[2] = 0u;
    result.m_ac[3] = 0u;
    result.m_ac[4] = 0u;
    result.m_ac[5] = 0u;
    return result;
}

// Blend the nine decoded FP32 coefficients, then encode exactly once. The
// first field bypasses the blend under cold start. Negative AC is preserved;
// coefficients are never clamped and DC is never renormalized. A nonencodable
// result returns zero containment and reports its category to the caller.
PackedCH fineEncodeCH(
    CH reconstructed, PackedCH previous, bool first_field, float current_weight, out uint category) {
    CH blended = reconstructed;
    if (!first_field) {
        CH prior = unpackCH(previous);
        for (uint coefficient = 0u; coefficient < 9u; ++coefficient) {
            blended.m_coefficients[coefficient] =
                prior.m_coefficients[coefficient] +
                (reconstructed.m_coefficients[coefficient] - prior.m_coefficients[coefficient]) * current_weight;
        }
    }

    category = chPackCategory(blended);
    if (category != 0u) return fineZeroCH();
    return packCH(blended);
}

// ------------------------------------------------------------------
// one fine probe
// ------------------------------------------------------------------
bool fineReconstructProbe(uint2 probe, out CH result) {
    float2 fine_center = (float2(probe) + 0.5) * 2.0;
    int2 own_block_max = int2(fine_center);
    int2 own_block_min = own_block_max - 1;
    // Jump zero marks a transport-occupied authored cell. With all four
    // occupied, the near trace cannot leave the probe's own block.
    if (g_jump[own_block_min] == 0u && g_jump[int2(own_block_max.x, own_block_min.y)] == 0u &&
        g_jump[int2(own_block_min.x, own_block_max.y)] == 0u && g_jump[own_block_max] == 0u) {
        // Zero only the fresh fit. The caller still blends and validates the prior.
        for (uint coefficient = 0u; coefficient < 9u; ++coefficient) {
            result.m_coefficients[coefficient] = float3(0.0);
        }
        return true;
    }

    float2 relative = fine_center * 0.25 - 0.5;

    // The clamped L1 index is derived before its centre, group, validity, trace
    // frame or storage address. Repeated edge taps keep their ordinary bilinear
    // weights, whose sum remains one.
    int2 base = int2(floor(relative));
    float2 fraction = relative - float2(base);
    int2 last = int2(int(cascadeProbeEdge(1u)) - 1);
    uint directions = cascadeDirections(1u);
    float direction_weight = kChTwoPi / float(directions);
    uint invocation = probe.y * g_fine.m_fine_edge + probe.x;

    float2 box_min = fine_center - kFineConnectorHalfExtent;
    float2 box_max = fine_center + kFineConnectorHalfExtent;

    // The probe corner is shared by four native cells, which are the probe's
    // own surface. An occupied cell of that block is an opaque black
    // self-occluder in the near trace, so the probe sees its room light but no
    // radiance can cross the wall. Vacuum cells in the block stay transparent.
    // The coarse and cascade traces keep the ordinary rule.
    CHAccumulator accumulator = chAccumulator();
    for (uint tap = 0u; tap < 4u; ++tap) {
        // Bilinear tap offset in the order the CH field sample uses.
        int2 offset = int2(int(tap % 2u), int(tap / 2u));
        float tap_weight =
            (offset.x == 0 ? 1.0 - fraction.x : fraction.x) * (offset.y == 0 ? 1.0 - fraction.y : fraction.y);
        if (tap_weight <= 0.0) continue;

        int2 l1_probe = clamp(base + offset, int2(0), last);
        uint2 l1 = uint2(l1_probe);
        CascadeProbeFrame frame = fineProbeFrame(l1);
        // A never-initialized tap has no stored direction identity: its near
        // connector uses the current frame, and its far interval stays zero.
        uint trace_low = frame.m_valid ? frame.m_trace_low : g_fine.m_frame_low;
        float2 center = (float2(l1) + 0.5) * float(cascadeSpacing(1u));

        // The connector box distances from this tap's L1 centre and the sample
        // weight belong to the tap. Only the direction and the exit point vary
        // per connector, so both are formed once here.
        float2 positive_extent = box_max - center;
        float2 negative_extent = box_min - center;
        float connector_weight = tap_weight * direction_weight;

        for (uint phi = 0u; phi < directions; ++phi) {
            float2 direction = cascadeProbeDirection(phi, directions, trace_low);

            // Exit the connector box [f-4, f+4] from the L1 centre. The basis
            // direction is the actual connector f->e, never the L1 schedule
            // direction, except for an exactly zero connector length.
            float2 slip = float2(kTraceFar, kTraceFar);
            if (direction.x > 0.0) slip.x = positive_extent.x / direction.x;
            else if (direction.x < 0.0) slip.x = negative_extent.x / direction.x;
            if (direction.y > 0.0) slip.y = positive_extent.y / direction.y;
            else if (direction.y < 0.0) slip.y = negative_extent.y / direction.y;

            float exit_parameter = min(slip.x, slip.y);
            float2 exit_point = center + direction * exit_parameter;
            float2 connector = exit_point - fine_center;
            float connector_length = length(connector);
            // One reciprocal shared by both components. A zero length still
            // takes the schedule direction; its discarded infinity never
            // reaches the fit.
            float2 basis = connector_length == 0.0 ? direction : connector * (1.0 / connector_length);

            // Near segment against the current resolved occupancy and cached
            // source. An occupied cell of the probe's own/neighbour block is a
            // terminal black self-occluder with zero transmittance, so it also
            // suppresses the far interval. The far interval is the L1 probe's
            // retained transport for this direction; a never-initialized
            // interval is (0,0) and cannot suppress a current near hit.
            SegmentHit near_hit = traceSegmentDetailed(
                fine_center + basis * kFineOriginOffset, exit_point, invocation, g_fine.m_status_record,
                own_block_min, own_block_max);
            near_hit.m_interval.m_radiance = traceGatheredRadiance(near_hit);

            Interval far_interval;
            far_interval.m_radiance = float3(0.0);
            far_interval.m_transmittance = 0.0;
            if (frame.m_valid) {
                uint2 record = g_cascades[cascadeRecordIndex(1u, l1, phi)];
                PackedInterval packed;
                packed.m_rg = record.x;
                packed.m_bt = record.y;
                far_interval = unpackInterval(packed);
            }

            Interval merged = cascadeMerge(near_hit.m_interval, far_interval);
            chAccumulateDirection(accumulator, merged.m_radiance, basis, connector_weight);
        }
    }

    return chFinish(accumulator, result);
}

// ------------------------------------------------------------------
// full field
// ------------------------------------------------------------------
[shader("compute")]
[numthreads(8, 8, 1)]
void reconstructFine(uint2 probe : SV_DispatchThreadID) {
    if (probe.x >= g_fine.m_fine_edge || probe.y >= g_fine.m_fine_edge) return;

    uint index = probe.y * g_fine.m_fine_edge + probe.x;
    CH reconstructed;
    bool valid = fineReconstructProbe(probe, reconstructed);

    // EMA uses this probe's accepted record, independently of its hit taps.
    PackedCH previous = g_fine_ch[index];
    if (!valid) {
        numericRecordFailure(g_fine.m_status_record, kNumericInvalidState, index);
        g_fine_ch_out[index] = fineZeroCH();
        return;
    }

    uint category = 0u;
    PackedCH packed = fineEncodeCH(
        reconstructed, previous, g_fine.m_first_field != 0u, g_fine.m_current_weight, category);
    if (category != 0u) {
        numericRecordFailure(
            g_fine.m_status_record, category == 1u ? kNumericInvalidState : kNumericRangeError, index);
        packed = fineZeroCH();
    }

    // Every invocation writes all 32 bytes of its own record.
    g_fine_ch_out[index] = packed;
}
