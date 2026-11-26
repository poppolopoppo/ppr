// Test-only probes for the production H1 publication containment boundary.
// The helpers under test are the real definitions compiled from
// ../world_lighting_hrc.slang; no runtime pass loads this file.

#include "../world_lighting_hrc.slang"

struct ContainmentProbeParameters {
    uint m_count;
    uint m_reserved[3];
};

ConstantBuffer<ContainmentProbeParameters> g_containment_probe;
StructuredBuffer<float4> g_containment_c0_in;
StructuredBuffer<float4> g_containment_ac_in;
StructuredBuffer<uint> g_containment_index_in;
RWStructuredBuffer<float4> g_containment_c0_out;
RWStructuredBuffer<float4> g_containment_ac_out;
RWStructuredBuffer<uint> g_containment_dc_out;

CH containmentEmptyField() {
    CH field;
    for (uint coefficient = 0u; coefficient < 9u; ++coefficient) {
        field.m_coefficients[coefficient] = float3(0.0);
    }
    return field;
}

// One invocation classifies one original C0 triple and one signed AC triple, so
// the fixture can place the invalid and range minima at different indices.
[shader("compute")]
[numthreads(64, 1, 1)]
void containmentBoundary(uint3 id : SV_DispatchThreadID) {
    if (id.x >= g_containment_probe.m_count) return;

    const uint index = g_containment_index_in[id.x];
    CH field = containmentEmptyField();
    field.m_coefficients[0] = hrcContainPacked(g_containment_c0_in[id.x].xyz, index);
    field.m_coefficients[1] = g_containment_ac_in[id.x].xyz;
    field = hrcContainAC(field, index);

    g_containment_c0_out[id.x] = float4(field.m_coefficients[0], 0.0);
    g_containment_ac_out[id.x] = float4(field.m_coefficients[1], 0.0);
    g_containment_dc_out[id.x] = packRGB9E5(field.m_coefficients[0]);
}
