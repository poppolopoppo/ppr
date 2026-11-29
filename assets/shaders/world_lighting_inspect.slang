// ------------------------------------------------------------------
// retained world-lighting inspection overlay
// ------------------------------------------------------------------
// One fullscreen diagnostic draw in the C stage, after post-processing and
// before native UI. Every view decodes already-published data with the captured
// camera; nothing here writes world, CH, source or history state.
//
// Continuous RGB inspection views divide nonnegative RGB by one plus its
// peak channel. Radiance rings use independent per-channel curves.
#include "world_lighting_codec.slang"

// Mirrored by WorldLightingPass's InspectionStageFrame.
struct InspectFrame {
    float4x4 m_inverse_view_projection;
    uint m_diagnostic;
    uint m_encode_srgb;
    float m_cells_per_metre;
    uint m_reserved;
};
ConstantBuffer<InspectFrame> g_inspect;

Texture2D<float4> g_fine_ch_dc;
StructuredBuffer<PackedDisplayCHAC> g_fine_ch_ac;
#include "world_lighting_ch.slang"

StructuredBuffer<uint> g_resolved_cells;
StructuredBuffer<TerrainVisual> g_visuals;
StructuredBuffer<HrcMediumRecord> g_hrc_medium;
StructuredBuffer<uint> g_cell_role;

static const uint kInspectEdge = 1024u;
static const uint kDiagnosticOff = 0u;
static const uint kDiagnosticProbes = 1u;
static const uint kDiagnosticSource = 2u;
static const uint kDiagnosticScatter = 3u;
static const uint kDiagnosticTransport = 4u;
static const uint kDiagnosticSigma = 5u;
static const uint kDiagnosticOwnership = 6u;
static const uint kDiagnosticOccupancy = 7u;
static const uint kDiagnosticChAc = 8u;
static const uint kDiagnosticRadiance = 9u;

struct InspectVertexOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
InspectVertexOutput vertexInspect(uint vertex : SV_VertexID) {
    float2 uv = float2((vertex << 1u) & 2u, vertex & 2u);
    InspectVertexOutput output;
    output.position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    output.uv = uv;
    return output;
}

// ------------------------------------------------------------------
// display mapping
// ------------------------------------------------------------------

float3 inspectionCurve(float3 radiance) {
    float3 positive = max(radiance, float3(0.0));
    float peak = max(positive.x, max(positive.y, positive.z));
    return positive / (1.0 + peak);
}

float3 inspectionSrgb(float3 display_linear) {
    return select(display_linear <= 0.0031308, display_linear * 12.92,
        1.055 * pow(max(display_linear, float3(0.0)), float3(1.0 / 2.4)) - 0.055);
}

// ------------------------------------------------------------------
// world reconstruction
// ------------------------------------------------------------------

// The world plane is z = 0. Each window pixel unprojects through the captured
// camera and intersects that plane, so cell selection matches the presented
// framing rather than the UI coordinate scale.
float3 worldOnPlane(float2 uv) {
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 near_h = mul(float4(ndc, 0.0, 1.0), g_inspect.m_inverse_view_projection);
    float4 far_h = mul(float4(ndc, 1.0, 1.0), g_inspect.m_inverse_view_projection);
    float3 near_point = near_h.xyz / near_h.w;
    float3 far_point = far_h.xyz / far_h.w;
    float3 direction = far_point - near_point;
    if (abs(direction.z) > 1.0e-12) {
        return near_point + direction * (-near_point.z / direction.z);
    }
    return near_point;
}

bool cellInside(int2 cell) {
    return cell.x >= 0 && cell.y >= 0 && cell.x < int(kInspectEdge) && cell.y < int(kInspectEdge);
}

uint cellIndex(int2 cell) {
    return uint(cell.y) * kInspectEdge + uint(cell.x);
}

// ------------------------------------------------------------------
// published medium and CH diagnostics
// ------------------------------------------------------------------

bool inspectionSink(HrcMediumRecord medium, float3 sigma) {
    // The record already stores optical depth per native cell.
    return (medium.flags & kHrcMediumOpaqueFlag) != 0u || all(sigma >= kBridgeTapSinkDepth);
}

float3 inspectionTransport(HrcMediumRecord medium) {
    float3 sigma = unpackRGB9E5(medium.sigma);
    if (inspectionSink(medium, sigma)) return float3(0.6, 0.1, 1.0);
    return any(sigma > 0.0) ? float3(1.0, 0.45, 0.0) : float3(0.0);
}

float3 inspectionChAc(float2 native, float footprint) {
    int2 probe = int2(floor(native * 0.5));
    CH field = loadDisplayCH(g_fine_ch_dc, g_fine_ch_ac, probe);
    float square = 0.0;
    for (uint order = 1u; order <= 6u; ++order) {
        float3 coefficient = field.m_coefficients[order];
        square += dot(coefficient, coefficient);
    }
    float magnitude = sqrt(square) * kChInvSqrtPi;
    float heat = magnitude / (1.0 + magnitude);
    float3 color = heat * float3(heat, 0.35 * (1.0 - heat), 1.0 - heat);

    const float3 luma = float3(0.2126, 0.7152, 0.0722);
    float2 first = float2(dot(luma, field.m_coefficients[1]), dot(luma, field.m_coefficients[2]));
    float first_squared = dot(first, first);
    if (first_squared > 0.0) {
        float2 direction = first * rsqrt(first_squared);
        float2 relative = native - (float2(probe) * 2.0 + 1.0);
        float along = dot(relative, direction);
        float across = abs(dot(relative, float2(-direction.y, direction.x)));
        float fade = smoothstep(3.0, 6.0, 2.0 / footprint);
        if (along >= 0.0 && along < 0.6 && across < min(0.75 * footprint, 0.10)) {
            color = lerp(color, float3(1.0), fade);
        }
    }
    return color;
}

// ------------------------------------------------------------------
// per-probe radiance circles
// ------------------------------------------------------------------

static const float kCircleMin = 0.05;
static const float kCircleMax = 0.80;
static const float kCircleHalfWidthPixels = 0.75;
static const float kCircleMaxHalfWidthCells = 0.10;

bool inspectionCellSink(int2 cell) {
    HrcMediumRecord medium = g_hrc_medium[cellIndex(cell)];
    return inspectionSink(medium, unpackRGB9E5(medium.sigma));
}

float3 inspectionDirectionalRadiance(int2 probe, float2 relative, float radial) {
    // The centre has no in-plane azimuth. A zero scale also means DC only.
    const float3 c0 = g_fine_ch_dc.Load(int3(probe, 0)).rgb;
    if (radial == 0.0) {
        return c0 * kChY0;
    }
    const PackedDisplayCHAC record = g_fine_ch_ac[probe.y * int(kFineCHEdge) + probe.x];
    if ((record.m_words[4] >> 16u) == 0u) {
        return c0 * kChY0;
    }

    const CH field = unpackDisplayCH(c0, record);
    const float2 dir = relative / radial;
    // (x,y) = (cos(theta),sin(theta)), with theta = atan2(dir.y, dir.x)
    // in native +Y-up coordinates. Successive complex products give m*theta.
    float2 basis = dir;
    float3 ac = float3(0.0);
    for (uint order = 1u; order <= 3u; ++order) {
        ac += field.m_coefficients[2u * order - 1u] * basis.x + field.m_coefficients[2u * order] * basis.y;
        basis = float2(basis.x * dir.x - basis.y * dir.y, basis.y * dir.x + basis.x * dir.y);
    }

    return field.m_coefficients[0] * kChY0 + ac * kChInvSqrtPi;
}

float3 inspectionRadiance(float2 native, float footprint) {
    float fade = smoothstep(3.0, 6.0, 2.0 / footprint);
    if (fade <= 0.0) return float3(0.0);

    float half_width = min(kCircleHalfWidthPixels * footprint, kCircleMaxHalfWidthCells);
    int2 base = int2(floor(native * 0.5 - 0.5));
    float closest = 2.0;
    int2 winner = int2(0);
    float3 channels = float3(0.0);
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            int2 probe = base + int2(x, y);
            if (any(probe < 0) || any(probe >= int(kFineCHEdge))) continue;

            float2 relative = native - (float2(probe) * 2.0 + 1.0);
            float radial = length(relative);
            if (radial > kCircleMax + half_width) continue;

            float3 radiance = clamp(inspectionDirectionalRadiance(probe, relative, radial), float3(0.0), float3(65504.0));
            float3 radius = kCircleMin + (kCircleMax - kCircleMin) * (radiance / (1.0 + radiance));
            float3 distance = select(radiance > 0.0, abs(radial - radius), float3(2.0));
            float nearest = min(distance.x, min(distance.y, distance.z));
            if (nearest <= half_width && nearest < closest) {
                closest = nearest;
                winner = probe;
                // The nearest stroke selects the probe; coincident channel
                // masks of that probe mix by channel set, not brightness.
                channels = select(distance <= half_width, float3(1.0), float3(0.0));
            }
        }
    }

    if (closest <= half_width) {
        int2 block = winner * 2;
        bool muted = inspectionCellSink(block) && inspectionCellSink(block + int2(1, 0)) &&
            inspectionCellSink(block + int2(0, 1)) && inspectionCellSink(block + int2(1, 1));
        return channels * (muted ? 0.5 : 1.0) * fade;
    }

    float2 lattice_distance = abs(frac(native * 0.5) - 0.5) * 2.0;
    float line = saturate(1.0 - 2.0 * min(lattice_distance.x, lattice_distance.y) / footprint);
    return float3(0.03 * 0.55 * line * fade);
}

// ------------------------------------------------------------------
// diagnostic fragment
// ------------------------------------------------------------------

[shader("fragment")]
float4 fragmentInspect(InspectVertexOutput input) : SV_Target {
    float2 uv = saturate(input.uv);
    // World metres -> native gameplay cells, converted once for every view that
    // indexes published records.
    float2 native = worldOnPlane(uv).xy * g_inspect.m_cells_per_metre;
    float footprint = max(1.0e-6, max(fwidth(native.x), fwidth(native.y)));
    int2 cell = int2(floor(native));
    float3 color = float3(0.0);

    if (cellInside(cell)) {
        uint index = cellIndex(cell);
        if (g_inspect.m_diagnostic == kDiagnosticProbes) {
            color = inspectionCurve(angularMean(g_fine_ch_dc, native));

            // Fine probes sit every two native cells at native coordinate 2p+1.
            // With fine = native*0.5, frac(fine) - 0.5 is zero at those probe
            // centres, so these lines mark the fine-probe sampling points
            // themselves; this is an inspection aid, not a scene feature. The
            // lattice keeps its true two-cell period and only fades: full
            // strength at >=6 window pixels of spacing, gone at <=3, so an
            // overview shows the underlying field instead of a dense pattern.
            float2 fine = native * 0.5;
            float2 distance = abs(frac(fine) - 0.5);
            float2 lattice_footprint = max(fwidth(fine), float2(1.0e-6));
            float spacing_px = 1.0 / max(lattice_footprint.x, lattice_footprint.y);
            float fade = smoothstep(3.0, 6.0, spacing_px);
            float edge = min(distance.x / lattice_footprint.x, distance.y / lattice_footprint.y);
            if (edge < 0.5) {
                color = lerp(color, float3(0.03), 0.55 * (1.0 - edge * 2.0) * fade);
            }
        } else if (g_inspect.m_diagnostic == kDiagnosticSource) {
            color = inspectionCurve(unpackRGB9E5(g_hrc_medium[index].source));
        } else if (g_inspect.m_diagnostic == kDiagnosticScatter) {
            color = inspectionCurve(unpackRGB9E5(g_hrc_medium[index].scatter));
        } else if (g_inspect.m_diagnostic == kDiagnosticTransport) {
            color = inspectionTransport(g_hrc_medium[index]);
        } else if (g_inspect.m_diagnostic == kDiagnosticSigma) {
            color = inspectionCurve(unpackRGB9E5(g_hrc_medium[index].sigma));
        } else if (g_inspect.m_diagnostic == kDiagnosticOwnership) {
            uint role = g_cell_role[index];
            if (role == kCellRoleTerrain) color = float3(1.0);
            else if (role == kCellRoleParticle) color = float3(0.0, 1.0, 1.0);
        } else if (g_inspect.m_diagnostic == kDiagnosticOccupancy) {
            uint material = unpackCellMaterial(g_resolved_cells[index]);
            if (material != 0u) {
                TerrainVisual visual = g_visuals[material];
                bool receive_only =
                    (visual.surfaceFlags & kOpticalBlendSurfaceFlag) != 0u && visual.emissiveStrength == 0.0;
                color = receive_only ? float3(0.0, 1.0, 1.0) : float3(1.0, 1.0, 1.0);
            }
        } else if (g_inspect.m_diagnostic == kDiagnosticChAc) {
            color = inspectionChAc(native, footprint);
        } else if (g_inspect.m_diagnostic == kDiagnosticRadiance) {
            color = inspectionRadiance(native, footprint);
        }
    }

    if (g_inspect.m_encode_srgb != 0u) {
        color = inspectionSrgb(color);
    }

    return float4(color, 1.0);
}
