// ------------------------------------------------------------------
// display-probe side publication
// ------------------------------------------------------------------

RWStructuredBuffer<HrcProbeExclusion> g_hrc_probe_exclusion_out;

float3 hrcProbeNativeIncident(uint index, uint plane) {
    if (hrcExposedSink(g_hrc_exposed[index])) {
        return unpackRGB9E5(g_hrc_display_incident[index]);
    }

    float3 sum = float3(0.0);
    for (uint sector = 0u; sector < 8u; ++sector) {
        const HrcScalarRGB value = g_hrc_bridge_octants[sector * plane + index];
        sum += float3(value.r, value.g, value.b);
    }
    return sum * (0.5 / 3.14159265358979323846);
}

uint2 hrcPackProbeSide(float3 rgb, uint report_index) {
    // Round in the same coefficient units as the aliased display texel.
    const float3 coefficient = hrcContainPacked(rgb * 2.50662827463100050242, report_index);
    const uint3 bits = f32tof16(coefficient);
    return uint2(bits.x | (bits.y << 16u), bits.z);
}

HrcProbeExclusion hrcBuildProbeExclusion(uint2 base, uint bridge_open, uint edge, uint report_index) {
    HrcProbeExclusion result = {};
    const int2 origin = int2(base) - 3;
    uint2 open = uint2(0u);
    uint blocked = 0u;
    for (uint lane = 0u; lane < 64u; ++lane) {
        const int2 cell = origin + int2(lane % 8u, lane / 8u);
        if (any(cell < 0) || any(cell >= int(edge))) continue;
        const uint index = uint(cell.x) + edge * uint(cell.y);
        if (hrcMediumIsSolid(g_hrc_medium[index])) {
            ++blocked;
        } else {
            open |= hrcProbeSupportBit(lane);
        }
    }

    if (blocked == 0u && bridge_open == 15u) {
        // Out-of-world slots cannot be queried by a receiver.
        result.selectors = uint4(0x55555555u);
        result.sideA.y = 0x3c000000u;
        return result;
    }

    const uint children[4] = {27u, 28u, 35u, 36u};
    uint2 side_a = uint2(0u);
    uint2 side_b = uint2(0u);
    float3 colour_a = float3(0.0);
    float3 colour_b = float3(0.0);
    uint count_a = 0u;
    uint count_b = 0u;
    for (uint child = 0u; child < 4u; ++child) {
        const uint2 seed = hrcProbeSupportBit(children[child]);
        if (!any(seed & open)) continue;
        const uint2 cell = base + uint2(child % 2u, child / 2u);
        const float3 colour = hrcProbeNativeIncident(cell.x + edge * cell.y, edge * edge);

        if (!any(side_a)) side_a = hrcProbeFlood(seed, open);
        if (any(side_a & seed)) {
            colour_a += colour;
            ++count_a;
        } else {
            if (!any(side_b)) side_b = hrcProbeFlood(seed, open);
            colour_b += colour;
            ++count_b;
        }
    }

    for (uint lane = 0u; lane < 64u; ++lane) {
        const uint2 bit = hrcProbeSupportBit(lane);
        const uint side = any(side_a & bit) ? 1u : (any(side_b & bit) ? 2u : 0u);
        result.selectors[lane / 16u] |= side << ((lane % 16u) * 2u);
    }
    if (count_a != 0u) result.sideA = hrcPackProbeSide(colour_a / float(count_a), report_index);
    if (count_b != 0u) result.sideB = hrcPackProbeSide(colour_b / float(count_b), report_index);
    return result;
}
