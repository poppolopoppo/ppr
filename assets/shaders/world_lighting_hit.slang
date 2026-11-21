#ifndef PPR_WORLD_LIGHTING_HIT_SLANG
#define PPR_WORLD_LIGHTING_HIT_SLANG

// ------------------------------------------------------------------
// hit-side diffuse reflection from the accepted fine field
// ------------------------------------------------------------------
// Includers provide the tracer and g_fine_ch, g_source_materials, g_best_row
// and g_cell_fill. The prior field is an SRV, including during Fine writes.
static const int kHitFineEdge = 512;

float3 hitFaceIrradiance(CH field, float2 normal) {
    // Normalized 2D Lambertian moments pi/4, 1/3, 0, -1/15. For
    // cardinal normals only the first-order sine and cosine and the
    // second/fourth cosine survive. The stored coefficients are windowed.
    const float kY0 = 0.39894228040143267794;
    const float kInvSqrtPi = 0.56418958354775628694;
    float3 first = normal.x != 0.0 ? field.m_coefficients[1] * normal.x
                                    : field.m_coefficients[2] * normal.y;
    float second_sign = normal.x != 0.0 ? 1.0 : -1.0;
    return field.m_coefficients[0] * kY0 +
           first * (0.7853981633974483 * kInvSqrtPi) +
           field.m_coefficients[3] * (second_sign * kInvSqrtPi / 3.0) -
           field.m_coefficients[7] * (kInvSqrtPi / 15.0);
}

float3 hitIndirectIrradiance(SegmentHit hit, uint invocation, uint status_record) {
    float2 fine = (hit.m_entry + hit.m_normal) * 0.5 - 0.5;
    int2 base = int2(floor(fine));
    float2 fraction = fine - float2(base);
    float2 support_start = hit.m_entry + hit.m_normal * 0.001;
    float3 weighted = float3(0.0);
    float total_weight = 0.0;

    [unroll]
    for (uint tap = 0u; tap < 4u; ++tap) {
        int2 offset = int2(int(tap % 2u), int(tap / 2u));
        float weight = (offset.x == 0 ? 1.0 - fraction.x : fraction.x) *
                       (offset.y == 0 ? 1.0 - fraction.y : fraction.y);
        if (!(weight > 0.0)) continue;

        int2 probe = clamp(base + offset, int2(0), int2(kHitFineEdge - 1));
        float2 centre = (float2(probe) + 0.5) * 2.0;
        if (dot(centre - hit.m_entry, hit.m_normal) <= 0.0) continue;
        if (g_jump[int2(centre)] == 0u) continue;

        SegmentHit support = traceSegmentDetailed(support_start, centre, invocation, status_record);
        if (support.m_interval.m_transmittance != 1.0) continue;

        CH field = unpackCH(g_fine_ch[probe.y * kHitFineEdge + probe.x]);
        weighted += weight * hitFaceIrradiance(field, hit.m_normal);
        total_weight += weight;
    }

    // Reject negative irradiance only after blending the signed coefficients.
    return total_weight > 0.0 ? max(weighted / total_weight, float3(0.0)) : float3(0.0);
}

float3 traceGatheredRadiance(SegmentHit hit, uint invocation, uint status_record) {
    float3 intrinsic = hit.m_interval.m_radiance;
    if (hit.m_cell == 0xffffffffu || all(hit.m_normal == float2(0.0))) return intrinsic;

    uint material = unpackCellMaterial(g_resolved_cells[hit.m_cell]);
    float3 diffuse = unpackSourceDiffuse(g_source_materials[material]);
    if (!any(diffuse > float3(0.0))) return intrinsic;

    float fill = sourceFillFactor(g_best_row[hit.m_cell], g_cell_fill[hit.m_cell]);
    return intrinsic + fill * diffuse * hitIndirectIrradiance(hit, invocation, status_record);
}

#endif
