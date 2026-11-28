// ------------------------------------------------------------------
// probe visibility trace (background production, terrain diagnostics)
// ------------------------------------------------------------------
// Shared by the production background probe reader and the staged terrain
// diagnostic. The production terrain reader is always untraced. The terrain
// diagnostic compiles this only when PPR_PROBE_ORDER_DIAGNOSTIC_MODE is at
// least 5; the background compiles it when PPR_PROBE_VISIBILITY_ENABLED is 1.
#ifndef PPR_PROBE_VISIBILITY_TRACE_SLANG
#define PPR_PROBE_VISIBILITY_TRACE_SLANG

#include "world_lighting_codec.slang"

// The trace reads the per-native-cell published medium of the same attempt that
// produced the fine CH and resolved cells this draw consumes. The draw follows
// the transport in one submission, so the medium is ordered before this read.
StructuredBuffer<HrcMediumRecord> g_hrc_medium;

static const uint kProbeTraceEdge = 1024u;
static const uint kProbeTraceMaxVisits = 9u;
static const float kProbeTraceMaxChordTau = 32.0;
static const float kProbeVisibilityGain = 20.0;

struct ProbeTraceResult {
    float3 transmittance;
    // Total optical depth and the part accumulated in the first positive-length
    // cell, both per channel. m_first_opaque marks a first cell with the explicit
    // opaque flag, for which the share is one by definition.
    float3 m_tau;
    float3 m_first_tau;
    uint visits;
    bool m_first_opaque;
    bool failed;
};

// Sigma and the malformed-optics opaque flag of one native cell, decoded from
// the same record in one load. Sigma is the same RGB9E5 per-cell value
// hrcCellOptics publishes; no other optical policy is consulted.
struct ProbeCellMedium {
    float3 sigma;
    bool opaque;
};

ProbeCellMedium probeTraceCellMedium(int2 cell) {
    const uint index = uint(cell.x) + uint(cell.y) * kProbeTraceEdge;
    const HrcMediumRecord record = g_hrc_medium[index];
    ProbeCellMedium medium;
    medium.sigma = unpackRGB9E5(record.sigma);
    medium.opaque = (record.flags & kHrcMediumOpaqueFlag) != 0u;
    return medium;
}

// 2D grid DDA in native-cell units. Cells are half-open [x, x+1) x [y, y+1):
// a receiver exactly on a grid line belongs to the cell the ray leaves in the
// negative direction. A positive-length chord accumulates min(sigma*length, 32)
// componentwise; an explicitly opaque cell sets T = 0 for that chord. The first
// and last cells contribute only their positive-length parts; a cell touched
// only at a point contributes nothing. More than nine positive-length visits is
// a failed reference, never a clear result.
ProbeTraceResult probeTraceVisibility(float2 origin, float2 target) {
    ProbeTraceResult result;
    result.transmittance = float3(1.0);
    result.m_tau = float3(0.0);
    result.m_first_tau = float3(0.0);
    result.visits = 0u;
    result.m_first_opaque = false;
    result.failed = false;

    const float2 delta = target - origin;
    const float travel = length(delta);
    if (travel <= 1.0e-6) return result;

    const float2 direction = sign(delta);
    int2 cell = int2(floor(origin));
    if (delta.x < 0.0 && origin.x == floor(origin.x)) cell.x -= 1;
    if (delta.y < 0.0 && origin.y == floor(origin.y)) cell.y -= 1;

    float2 t_max = float2(1.0e30);
    float2 t_delta = float2(1.0e30);
    if (delta.x != 0.0) {
        const float next = delta.x > 0.0 ? float(cell.x + 1) : float(cell.x);
        t_max.x = (next - origin.x) / delta.x;
        t_delta.x = abs(1.0 / delta.x);
    }
    if (delta.y != 0.0) {
        const float next = delta.y > 0.0 ? float(cell.y + 1) : float(cell.y);
        t_max.y = (next - origin.y) / delta.y;
        t_delta.y = abs(1.0 / delta.y);
    }

    float3 tau = float3(0.0);
    float last = 0.0;
    for (uint iteration = 0u; iteration < 64u; ++iteration) {
        const float next_t = min(min(t_max.x, t_max.y), 1.0);
        const float chord = next_t - last;
        if (chord > 1.0e-7) {
            ++result.visits;
            if (result.visits > kProbeTraceMaxVisits ||
                any(cell < int2(0)) || any(cell >= int2(int(kProbeTraceEdge)))) {
                result.failed = true;
                return result;
            }

            const ProbeCellMedium medium = probeTraceCellMedium(cell);
            if (medium.opaque) {
                if (result.visits == 1u) result.m_first_opaque = true;
                result.transmittance = float3(0.0);
                return result;
            }

            const float3 chord_tau = min(medium.sigma * (chord * travel), float3(kProbeTraceMaxChordTau));
            if (result.visits == 1u) result.m_first_tau = chord_tau;
            tau += chord_tau;
        }

        if (next_t >= 1.0) {
            last = 1.0;
            break;
        }

        last = next_t;
        if (t_max.x < t_max.y) {
            cell.x += int(direction.x);
            t_max.x += t_delta.x;
        } else if (t_max.y < t_max.x) {
            cell.y += int(direction.y);
            t_max.y += t_delta.y;
        } else {
            // A corner crossing only touches the two side cells at a point.
            cell.x += int(direction.x);
            cell.y += int(direction.y);
            t_max += t_delta;
        }
    }

    if (last < 1.0 - 1.0e-4) result.failed = true;
    result.m_tau = tau;
    result.transmittance = exp(-tau);
    return result;
}

// Receiver-origin decision for the production background trace. A background
// receiver inside a solid cell is left untraced: measured first-cell
// optical-depth share is 0.727 (all terrain) and 0.756 (cliff) with 91.5% full
// extinction. Air, gas and transmissive media still trace per tap.
// Out-of-field origins have no valid medium record and keep the untraced result.
// This is only the origin decision; the first visited cell of an admitted trace
// is never exempted. The terrain reader is always untraced and does not call it.
bool probeReceiverIsSolid(float2 origin) {
    const int2 cell = int2(floor(origin));
    if (any(cell < int2(0)) || any(cell >= int2(int(kProbeTraceEdge)))) return true;

    const ProbeCellMedium medium = probeTraceCellMedium(cell);
    return medium.opaque || all(medium.sigma >= float3(kBridgeTapSinkDepth));
}

// Fraction of the optical depth that belongs to the receiver's first visited
// cell. An explicitly opaque first cell is 1 by definition; a purely vacuum
// trace is 0.
float probeTraceFirstShare(ProbeTraceResult trace) {
    if (trace.m_first_opaque) return 1.0;
    const float first = dot(trace.m_first_tau, float3(1.0 / 3.0));
    const float total = dot(trace.m_tau, float3(1.0 / 3.0));
    return total > 1.0e-8 ? saturate(first / total) : 0.0;
}

#endif
