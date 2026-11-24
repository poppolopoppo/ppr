// ------------------------------------------------------------------
// cached outgoing-radiance source
// ------------------------------------------------------------------
// One RGB9E5 word per native cell, rebuilt once per accepted lighting frame
// before any tracing. The cache contains only authored and thermal radiance;
// transport evaluates diffuse reflection at the actual entry face.
//
// The cell's whole outgoing radiance is scaled by the physical fill the
// projection accumulated for that cell. A partially filled cell emits a
// partially filled cell's worth; the reserved-interval count and occupancy
// classification are unchanged, so the tracer still treats the cell as one
// opaque entry.
#include "thermal_emission.slang"
#include "world_lighting_codec.slang"
#include "numeric_status.slang"

struct SourceFrame {
    uint m_edge;
    uint m_reserved0;
    uint m_status_record;
    uint m_reserved;
};

ConstantBuffer<SourceFrame> g_source_frame;
StructuredBuffer<uint> g_resolved_cells;
StructuredBuffer<TerrainVisual> g_visuals;
StructuredBuffer<SourceMaterial> g_source_materials;
// Per-cell Q16 physical fill and the particle winner rank that owns the cell.
// Both are produced by the projection in the same submission and are read-only
// here.
StructuredBuffer<uint> g_cell_fill;
StructuredBuffer<uint> g_best_row;
RWStructuredBuffer<uint> g_cell_source;

// ------------------------------------------------------------------
// full-domain source preparation
// ------------------------------------------------------------------
[shader("compute")]
[numthreads(16, 16, 1)]
void prepareSource(uint2 cell : SV_DispatchThreadID) {
    if (cell.x >= g_source_frame.m_edge || cell.y >= g_source_frame.m_edge) return;

    uint index = cell.y * g_source_frame.m_edge + cell.x;
    uint resolved = g_resolved_cells[index];
    uint material = resolved & 0xffffu;
    TerrainVisual visual = particleTerrainVisual(g_visuals[material]);
    // A particle-owned cell is occupied matter even when its particle form is a
    // non-emissive translucent medium, and its canonical temperature must still
    // publish as a transport source.
    bool particle_owned = g_best_row[index] != 0xffffffffu;

    // The shared classification owns both rules: material zero is empty and a
    // receive-only transparent surface (including gas) is not a transport
    // source. Such cells neither emit nor diffuse, so thermal transport is not
    // evaluated for them.
    if (!resolvedCellOccupied(resolved, visual, particle_owned)) {
        g_cell_source[index] = 0u;
        return;
    }

    SourceMaterial material_source = g_source_materials[material];
    float3 emission = unpackSourceEmission(material_source);
    float3 thermal = thermalRGB(unpackCellTemperature(resolved));

    float3 value = sourceFillFactor(g_best_row[index], g_cell_fill[index]) * (emission + thermal);
    uint category = rgb9e5PackCategory(value);
    if (category != 0u) {
        numericRecordFailure(
            g_source_frame.m_status_record, category == 1u ? kNumericInvalidState : kNumericRangeError, index);
        g_cell_source[index] = 0u;
        return;
    }

    g_cell_source[index] = packRGB9E5(value);
}
