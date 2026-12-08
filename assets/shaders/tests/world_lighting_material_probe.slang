// Test-only probe for the shared visible material response, CH filters, BRDF
// table sampling, fine-CH angular mean and the categorical texture/normal
// helpers. It includes the real grid_tiles program so the production helpers
// are exercised verbatim; no runtime entry point consumes this file.
#include "../grid_tiles.slang"
#include "../grid_background_probe_dc.slang"

struct MaterialProbeFrame {
    uint m_count;
    uint m_reserved[3];
};

ConstantBuffer<MaterialProbeFrame> g_material_probe;
// Eight float4 records per case: base, parameters, normal/reflection, view,
// environment pair, authored emission, thermal emission, lookup position.
StructuredBuffer<float4> g_probe_fields;
StructuredBuffer<PackedCH> g_probe_ch;
Texture2D<float2> g_probe_brdf;
SamplerState g_probe_brdf_sampler;
Texture2D<float4> g_probe_backdrop;
RWStructuredBuffer<float4> g_probe_output;
RWStructuredBuffer<float4> g_probe_detail;

float4 probeField(uint index, uint field) {
    return g_probe_fields[index * 8u + field];
}

// ------------------------------------------------------------------
// probe exclusion fixtures
// ------------------------------------------------------------------

[shader("compute")][numthreads(64, 1, 1)] void probeExcludedBackground(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= g_material_probe.m_count)
        return;

    const float2 position = probeField(thread.x, 7u).xy;
    float retained;
    const float3 colour = backgroundProbeExclusion(g_fine_ch_dc, g_probe_brdf_sampler, position, retained);
    g_probe_output[thread.x] = float4(colour, retained);
}

    [shader("compute")][numthreads(64, 1, 1)] void probeExclusionConnectivity(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= g_material_probe.m_count)
        return;

    const uint first = uint(probeField(thread.x, 0u).x);
    const uint second = uint(probeField(thread.x, 0u).y);
    const uint2 seed = hrcProbeSupportBit(first);
    const uint2 neighbor = hrcProbeSupportBit(second);
    const uint2 reached = hrcProbeFlood(seed, seed | neighbor);
    g_probe_output[thread.x] = float4(any(reached & neighbor) ? 1.0 : 0.0, float3(0.0));
}

[shader("compute")][numthreads(64, 1, 1)] void probeResponse(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= g_material_probe.m_count)
        return;

    float4 base = probeField(thread.x, 0u);
    float4 parameters = probeField(thread.x, 1u);
    float4 normal = probeField(thread.x, 2u);
    float4 view = probeField(thread.x, 3u);
    float4 environment = probeField(thread.x, 4u);
    float4 authored = probeField(thread.x, 5u);
    float4 thermal = probeField(thread.x, 6u);
    CH coefficients = unpackCH(g_probe_ch[thread.x]);
    float3 hdr = visibleMaterialResponse(
        base.rgb, parameters.x, parameters.y, parameters.z, normalize(normal.xyz), normalize(view.xyz), coefficients,
        environment.xy, authored.rgb, thermal.rgb);
    g_probe_output[thread.x] = float4(hdr, 0.0);
}

[shader("compute")][numthreads(64, 1, 1)] void probeOpticalVolume(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= g_material_probe.m_count)
        return;

    const float3 absorption = probeField(thread.x, 6u).rgb;
    const float3 normal = probeField(thread.x, 2u).xyz;
    const float2 tuning = probeField(thread.x, 7u).xy;
    GridVisual visual = {};
    const uint4 tint = uint4(round(255.0 * saturate(probeField(thread.x, 0u))));
    visual.m_color_rgba = tint.r << 24u | tint.g << 16u | tint.b << 8u | tint.a;
    visual.m_roughness = probeField(thread.x, 1u).y;
    visual.m_sigma_r_per_m = absorption.r;
    visual.m_sigma_g_per_m = absorption.g;
    visual.m_sigma_b_per_m = absorption.b;
    const VisibleOpticalVolume volume =
        visibleOpticalVolume(visual, tuning.x, unpackCH(g_probe_ch[thread.x]), normal, tuning.y);
    g_probe_output[thread.x] = float4(volume.transmittance, 0.0);
    g_probe_detail[thread.x] = float4(volume.scattered, 0.0);
}

[shader("compute")][numthreads(64, 1, 1)] void probeClearReflection(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= g_material_probe.m_count)
        return;

    const float4 base = probeField(thread.x, 0u);
    const float3 normal = probeField(thread.x, 2u).xyz;
    const float3 view = probeField(thread.x, 3u).xyz;
    const float3 artwork = probeField(thread.x, 5u).rgb;
    const CH coefficients = unpackCH(g_probe_ch[thread.x]);
    const VisibleProbeReflection reflected = visibleProbeReflection(
        float3(0.04), 0.1, normal, view, coefficients, probeField(thread.x, 4u).xy);
    const uint mode = uint(probeField(thread.x, 7u).w);
    if (mode == 1u) {
        GridVisual visual = {};
        visual.m_color_rgba = 0xffffffffu;
        visual.m_roughness = 0.5;
        const VisibleOpticalVolume volume = visibleOpticalVolume(visual, 1.0, coefficients, normal, 1.0);
        g_probe_output[thread.x] = float4(premultipliedOpticalColor(
            base.rgb, base.a, reflected, float3(0.0), volume), base.a);
        return;
    }

    const VisibleOpticalVolume volume = {float3(1.0), float3(0.0), float3(0.0)};
    const float3 body = mode >= 2u ? liquidDiffuseBody(base.rgb, 1.0, reflected.transmissionBudget) : base.rgb;
    if (mode == 3u) {
        g_probe_output[thread.x] = float4(premultipliedOpticalColor(
            body, base.a, reflected, float3(0.0), volume), base.a);
        return;
    }

    g_probe_output[thread.x] = float4(composeOpticalBackdrop(
        artwork, body, base.a, reflected, float3(0.0), volume), base.a);
}

[shader("compute")][numthreads(64, 1, 1)] void probeOpticalBackdrop(
    uint3 thread : SV_DispatchThreadID, uniform SamplerState.Handle g_dispersion_sampler) {
    if (thread.x >= g_material_probe.m_count)
        return;

    uint width, height;
    g_probe_backdrop.GetDimensions(width, height);
    const float4 ray = probeField(thread.x, 7u);
    const float4 parameters = probeField(thread.x, 1u);
    g_probe_output[thread.x] = float4(sampleOpticalBackdrop(
        g_probe_backdrop, g_dispersion_sampler, ray.zw, float2(width, height), ray.xy,
        parameters.z, parameters.x), 1.0);
}

[shader("compute")][numthreads(64, 1, 1)] void probeOpticalRay(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= g_material_probe.m_count)
        return;

    const float4 parameters = probeField(thread.x, 1u);
    const float3 normal = probeField(thread.x, 2u).xyz;
    const float3 view = probeField(thread.x, 3u).xyz;
    const float rayLength = parameters.y / max(abs(dot(normal, view)), 0.25);
    const float3 shift = opticalRayDisplacement(normal, normal, view, rayLength, parameters.z, parameters.x);
    g_probe_output[thread.x] = float4(shift, 0.0);
}

    [shader("compute")][numthreads(64, 1, 1)] void probeTerrainRelief(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= g_material_probe.m_count)
        return;

    float4 parameters = probeField(thread.x, 1u);
    float4 surface = probeField(thread.x, 2u);
    float4 controls = probeField(thread.x, 4u);
    GridVisual visual = {};
    visual.m_height_scale_m = parameters.x;
    visual.m_texture_period_m = parameters.z;
    visual.m_surface_flags = uint(parameters.w);
    visual.m_surface_texture_index = surface.w != 0.0 ? 0u : 0xffffffffu;
    visual.m_roughness = controls.y;
    visual.m_roughness_reference = surface.z;

    float2 offset = terrainReliefOffsetUV(
        visual, surface.x, parameters.y, probeField(thread.x, 3u).xyz, controls.x != 0.0, 4.0);
    g_probe_output[thread.x] = float4(offset, terrainMaterialRoughness(visual, surface.y), 0.0);
}

[shader("compute")][numthreads(64, 1, 1)] void probeTerrainPbr(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= g_material_probe.m_count)
        return;

    float4 parameters = probeField(thread.x, 1u);
    float3 normal = normalize(probeField(thread.x, 2u).xyz);
    float3 view = normalize(probeField(thread.x, 3u).xyz);
    float4 environment = probeField(thread.x, 4u);
    CH coefficients = unpackCH(g_probe_ch[thread.x]);
    float3 hdr = visibleMaterialResponseWithDiffuse(
        probeField(thread.x, 0u).rgb, parameters.x, parameters.y, parameters.z, normal, view, coefficients,
        environment.xy, probeField(thread.x, 5u).rgb, probeField(thread.x, 6u).rgb,
        diffuseIrradiance(coefficients, normal), environment.z);
    g_probe_output[thread.x] = float4(hdr, 0.0);
}

// Frozen pre-ambient filters. The default image must preserve both the pole
// and directional branches of each filter on the executing backend.
float3 preAmbientIrradiance(CH coefficients, float3 normal, bool terrain) {
    if (terrain)
        normal = normalize(float3(1.6 * normal.xy, normal.z));

    float3 mean = coefficients.m_coefficients[0] * kMaterialInvSqrtTwoPi;
    float length_xy = length(normal.xy);
    if (length_xy == 0.0)
        return kMaterialPi * mean;

    float3 sum = diffuseCircularSum(coefficients, atan2(normal.y, normal.x));
    float3 ac = terrain ? clamp(2.0 * length_xy * sum, -mean, 2.0 * mean) : length_xy * sum;
    return kMaterialPi * max(float3(0.0), mean + ac);
}

[shader("compute")][numthreads(64, 1, 1)] void probeAmbient(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= g_material_probe.m_count)
        return;

    const uint index = thread.x;
    const CH coefficients = unpackCH(g_probe_ch[index]);
    const float3 normal = normalize(probeField(index, 2u).xyz);
    const float4 controls = probeField(index, 7u);
    const bool terrain = controls.w != 0.0;
    const float3 irradiance = terrain ? terrainDiffuseIrradiance(coefficients, normal, controls.xyz)
                                      : diffuseIrradiance(coefficients, normal, controls.xyz);
    const float3 previous = preAmbientIrradiance(coefficients, normal, terrain);

    const float4 parameters = probeField(index, 1u);
    const float4 environment = probeField(index, 4u);
    const float3 base = probeField(index, 0u).rgb;
    const float3 view = normalize(probeField(index, 3u).xyz);
    const float3 authored = probeField(index, 5u).rgb;
    const float3 thermal = probeField(index, 6u).rgb;
    g_probe_output[index] = float4(
        visibleMaterialResponseWithDiffuse(
            base, parameters.x, parameters.y, parameters.z, normal, view, coefficients, environment.xy, authored,
            thermal, irradiance, environment.z),
        0.0);
    g_probe_detail[index * 8u] = float4(
        visibleMaterialResponseWithDiffuse(
            base, parameters.x, parameters.y, parameters.z, normal, view, coefficients, environment.xy, authored,
            thermal, previous, environment.z),
        0.0);
}

// Frozen pre-P4 angular specular filter. Keep its operations independent of
// the terrain diffuse filter so this compares bits on the executing backend.
float3 preP4Specular(CH coefficients, float3 reflection, float roughness) {
    float3 mean = coefficients.m_coefficients[0] * 0.39894228040143267794;
    float length_xy = length(reflection.xy);
    if (length_xy == 0.0)
        return mean;

    float theta = atan2(reflection.y, reflection.x);
    float squared_roughness = roughness * roughness;
    float3 sum = float3(0.0);
    for (uint order = 1u; order <= 4u; ++order) {
        float weight = pow(length_xy, float(order)) * exp(-5.0 * float(order * order) * squared_roughness);
        float cosine = cos(float(order) * theta);
        float sine = sin(float(order) * theta);
        float3 term = (coefficients.m_coefficients[2u * order - 1u] * cosine +
                          coefficients.m_coefficients[2u * order] * sine) *
                      0.56418958354775628694;
        sum += weight * term;
    }

    return max(float3(0.0), mean + sum);
}

[shader("compute")][numthreads(64, 1, 1)] void probeTerrainAnisotropy(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= g_material_probe.m_count)
        return;

    float3 base = saturate(probeField(thread.x, 0u).rgb);
    float3 parameters = probeField(thread.x, 1u).xyz;
    float3 normal = normalize(probeField(thread.x, 2u).xyz);
    float3 view = normalize(probeField(thread.x, 3u).xyz);
    CH coefficients = unpackCH(g_probe_ch[thread.x]);
    float3 dc = 3.14159265358979323846 * (coefficients.m_coefficients[0] * 0.39894228040143267794);
    float3 irradiance = terrainDiffuseIrradiance(coefficients, normal);
    float3 previous_diffuse = diffuseIrradiance(coefficients, normal);

    float n_dot_v = visibleNoV(normal, view);
    float2 lut = brdfLutPair(g_probe_brdf, g_probe_brdf_sampler, n_dot_v, parameters.y);
    float3 reflection = reflect(-view, normal);
    float3 spec = specularRadiance(coefficients, reflection, parameters.y);
    // Occlusion now attenuates specular as well, so isolate the specular term by
    // zeroing irradiance instead of the occlusion. This keeps the frozen
    // specular filter comparison on the executing backend.
    float3 weighted = visibleMaterialResponseWithDiffuse(
        base, parameters.x, parameters.y, parameters.z, normal, view, coefficients, lut, float3(0.0), float3(0.0),
        float3(0.0), 1.0);

    float previous_no_v = max(dot(normal, view), 1.0e-5);
    float2 previous_lut = g_probe_brdf.SampleLevel(
        g_probe_brdf_sampler, float2(saturate(previous_no_v), saturate(parameters.y)), 0.0);
    float3 previous_reflection = reflect(-view, normal);
    float3 previous_spec = preP4Specular(coefficients, previous_reflection, parameters.y);
    float dielectric = (parameters.z - 1.0) / (parameters.z + 1.0);
    float3 f0 = lerp(float3(dielectric * dielectric), base, parameters.x);
    float schlick_base = max(1.0 - saturate(previous_no_v), 0.0);
    float squared = schlick_base * schlick_base;
    float3 previous_fresnel = f0 + (max(float3(1.0 - parameters.y), f0) - f0) * (squared * squared * schlick_base);
    float3 fresnel = visibleFresnel(f0, parameters.y, n_dot_v);
    float3 energy_compensation = 1.0 + f0 * (1.0 / max(previous_lut.y, 1.0e-5) - 1.0);
    float3 previous_weight = max(
        float3(0.0), lerp(float3(previous_lut.x), float3(previous_lut.y), f0) * energy_compensation);
    float3 previous_weighted = previous_weight * previous_spec;
    bool equivalent = asuint(n_dot_v) == asuint(previous_no_v) &&
                      all(asuint(lut) == asuint(previous_lut)) &&
                      all(asuint(fresnel) == asuint(previous_fresnel)) &&
                      all(asuint(reflection) == asuint(previous_reflection)) &&
                      all(asuint(spec) == asuint(previous_spec)) &&
                      all(asuint(weighted) == asuint(previous_weighted));

    float3 lit = visibleMaterialResponseWithDiffuse(
        base, parameters.x, parameters.y, parameters.z, normal, view, coefficients, lut, float3(0.0), float3(0.0),
        irradiance, 1.0);
    float3 previous_lit = visibleMaterialResponse(
        base, parameters.x, parameters.y, parameters.z, normal, view, coefficients, previous_lut, float3(0.0),
        float3(0.0));
    g_probe_output[thread.x] = float4(irradiance, equivalent ? 1.0 : 0.0);
    uint detail = thread.x * 8u;
    g_probe_detail[detail] = float4(dc, 0.0);
    g_probe_detail[detail + 1u] = float4(previous_diffuse, 0.0);
    g_probe_detail[detail + 2u] = float4(previous_lit, 0.0);
    g_probe_detail[detail + 3u] = float4(lit, 0.0);
}

    [shader("compute")][numthreads(64, 1, 1)] void probeDiffuse(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= g_material_probe.m_count)
        return;
    CH coefficients = unpackCH(g_probe_ch[thread.x]);
    float3 irradiance = diffuseIrradiance(coefficients, normalize(probeField(thread.x, 2u).xyz));
    g_probe_output[thread.x] = float4(irradiance, 0.0);
}

[shader("compute")][numthreads(64, 1, 1)] void probeSpecular(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= g_material_probe.m_count)
        return;
    CH coefficients = unpackCH(g_probe_ch[thread.x]);
    float3 radiance = specularRadiance(
        coefficients, normalize(probeField(thread.x, 2u).xyz), probeField(thread.x, 1u).y);
    g_probe_output[thread.x] = float4(radiance, 0.0);
}

    [shader("compute")][numthreads(64, 1, 1)] void probeBrdf(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= g_material_probe.m_count)
        return;
    float4 position = probeField(thread.x, 7u);
    float2 pair = brdfLutPair(g_probe_brdf, g_probe_brdf_sampler, position.x, position.y);
    g_probe_output[thread.x] = float4(pair, 0.0, 0.0);
}

[shader("compute")][numthreads(64, 1, 1)] void probeAngularMean(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= g_material_probe.m_count)
        return;
    float4 position = probeField(thread.x, 7u);
    g_probe_output[thread.x] = float4(angularMean(g_fine_ch_dc, position.xy), 0.0);
}

    [shader("compute")][numthreads(64, 1, 1)] void probeBackgroundMean(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= g_material_probe.m_count)
        return;
    const float2 position = probeField(thread.x, 7u).xy;
    // Deterministic path: the sampling key is zero, so the reader keeps its cubic
    // B-spline footprint.
    g_probe_output[thread.x] = float4(
        backgroundProbeMean(g_fine_ch_dc, g_probe_brdf_sampler, position, 0u, int2(0), 0u), 0.0);
}

// ------------------------------------------------------------------
// terrain probe interpolation
// ------------------------------------------------------------------

// Slab-only coefficient readout: the lookup's last component selects bicubic.
[shader("compute")][numthreads(64, 1, 1)] void probeSlabFineCH(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= g_material_probe.m_count)
        return;

    const float4 lookup = probeField(thread.x, 7u);
    const CH field = sampleSlabFineCH(lookup.xy, lookup.w != 0.0, int2(0), 0u);
    g_probe_output[thread.x] = float4(field.m_coefficients[uint(lookup.z)], 0.0);
}

    // Reports the decoded angular mean and signed first cosine at a continuous
    // world-cell position. Two resolved-cell readouts let a fixture state its own
    // publication: the block's first native cell distinguishes a sink-containing
    // probe block from an all-open control, and the sampled cell confirms the
    // sampled row stays transmissive. The reader itself no longer consults either.
    [shader("compute")][numthreads(64, 1, 1)] void probeFineTapBoundary(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= g_material_probe.m_count)
        return;

    const float4 lookup = probeField(thread.x, 7u);
    // Deterministic path: the sampling key is zero, so the reader keeps its cubic
    // B-spline footprint.
    const CH field = sampleFineCH(lookup.xy, 0u, int2(0), 0u);

    const int2 block = clamp(int2(floor(lookup.xy * 0.5 - 0.5)), int2(0), int2(int(kFineCHEdge) - 1));
    const uint block_index = resolvedCellIndex(float2(block) * 2.0);
    const uint sample_index = resolvedCellIndex(lookup.xy);
    const float block_material = float(unpackCellMaterial(g_resolved_cells[block_index]));
    const float sample_material = sample_index == 0xffffffffu
                                      ? 0.0
                                      : float(unpackCellMaterial(g_resolved_cells[sample_index]));

    g_probe_output[thread.x] = float4(
        field.m_coefficients[0].x * kChY0, field.m_coefficients[1].x * kChInvSqrtPi, block_material, sample_material);
}

    // ------------------------------------------------------------------
    // stochastic pilot selection
    // ------------------------------------------------------------------
    // One joint draw for an explicit key: field 1 carries the packed sampling word and
    // the raster pixel, field 7 the world-cell position. The material readers keep the
    // deterministic footprint while the archived pilot is disabled, so this probe still
    // resolves the draw explicitly and decodes its address with the same reader helpers.
    // A key without usable history takes the deterministic path, exactly like the
    // production readers. The result is unweighted, so a fixture can compare it with the
    // decoded tap values directly.
    [shader("compute")][numthreads(64, 1, 1)] void probeStochasticDraw(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= g_material_probe.m_count)
        return;

    const float4 key = probeField(thread.x, 1u);
    const float2 position = probeField(thread.x, 7u).xy;
    const uint sampling = uint(key.x);
    const int2 raster_pixel = int2(int(key.y), int(key.z));
    const uint raster_sample = uint(key.w);

    int2 stochastic;
    if (!chStochasticProbeAddress(position, sampling, raster_pixel, raster_sample, stochastic)) {
        const float3 background = backgroundProbeMean(
            g_fine_ch_dc, g_probe_brdf_sampler, position, sampling, raster_pixel, raster_sample);
        const CH field = sampleFineCH(position, sampling, raster_pixel, raster_sample);
        g_probe_output[thread.x] = float4(
            background.x, field.m_coefficients[0].x * kChY0, field.m_coefficients[1].x * kChInvSqrtPi, 0.0);
        return;
    }

    const float3 background = g_fine_ch_dc.Load(int3(stochastic, 0)).rgb * kChY0;
    const CH field = loadDisplayCH(g_fine_ch_dc, g_fine_ch_ac, stochastic);
    g_probe_output[thread.x] = float4(
        background.x, field.m_coefficients[0].x * kChY0, field.m_coefficients[1].x * kChInvSqrtPi, 0.0);
}

// Reports the pilot's raw (u, v) draw for an explicit key, so a fixture can test the
// sequence itself rather than one selected probe address.
[shader("compute")][numthreads(64, 1, 1)] void probeStochasticSequence(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= g_material_probe.m_count)
        return;

    const float4 key = probeField(thread.x, 1u);
    const uint sampling = uint(key.x);
    const float2 draw = chStochasticDraw(
        int2(int(key.y), int(key.z)), uint(key.w), sampling & kChSamplingPhaseMask,
        (sampling >> kChSamplingCycleShift) & kChSamplingCycleMask);
    g_probe_output[thread.x] = float4(draw, 0.0, 0.0);
}

    [shader("compute")][numthreads(64, 1, 1)] void probeView(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= g_material_probe.m_count)
        return;

    // field 0: camera origin xyz, cell size w
    // field 1: camera forward xyz, orthographic flag w
    // field 2: fine position xy
    // field 3: world normal xyz
    float4 origin = probeField(thread.x, 0u);
    float4 forward = probeField(thread.x, 1u);
    float4 fine = probeField(thread.x, 2u);
    float4 normal = probeField(thread.x, 3u);
    float3 view = surfaceToCamera(float3(fine.xy * origin.w, 0.0), origin.xyz, forward.xyz, forward.w != 0.0);
    float n_dot_v = visibleNoV(normalize(normal.xyz), view);
    g_probe_detail[thread.x * 2u + 0u] = float4(view, n_dot_v);
    g_probe_detail[thread.x * 2u + 1u] = float4(visibleFresnel(float3(0.04), 0.5, n_dot_v), 0.0);
}

[shader("compute")][numthreads(64, 1, 1)] void probeCategoricalBase(
    uint3 thread : SV_DispatchThreadID, uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    uniform SamplerState.Handle g_sampler) {
    if (thread.x >= g_material_probe.m_count)
        return;

    // field 0: gradient x xy, gradient y xy
    // field 1: texture period, cell size
    // field 2: fine position xy
    // field 3: material id in x
    uint material = uint(probeField(thread.x, 3u).x);
    GridVisual visual = g_terrain_visuals[material];
    float4 gradients = probeField(thread.x, 0u);
    float4 parameters = probeField(thread.x, 1u);
    float2 fine = probeField(thread.x, 2u).xy;
    float2 gradient_x = gradients.xy;
    float2 gradient_y = gradients.zw;
    float period = parameters.x;
    float2 world = fine * parameters.y;
    float2 uv = world / period;
    bool repeat_texture = (visual.m_surface_flags & kSurfaceTextureRepeat) != 0u;
    TexturePatches patches;
    if (repeat_texture) {
        patches.uv0 = frac(uv);
        patches.uv1 = patches.uv0;
        patches.uv2 = patches.uv0;
        patches.weights = float3(1.0, 0.0, 0.0);
    } else {
        patches = texturePatches(uv);
    }

    float2 uv_gradient_x = textureUvGradient(gradient_x, period);
    float2 uv_gradient_y = textureUvGradient(gradient_y, period);
    float4 raw = sampleVisibleAlbedo(
        visual, patches, repeat_texture, uv_gradient_x, uv_gradient_y, g_textures, g_sampler);
    float4 base = normalizeVisibleAlbedo(visual, raw, patches.weights, repeat_texture);
    float3 normal = sampleVisibleNormal(
        visual, patches, repeat_texture, uv_gradient_x, uv_gradient_y, g_textures, g_sampler);

    uint base_index = thread.x * 8u;
    g_probe_detail[base_index + 0u] = float4(base.rgb, base.a);
    g_probe_detail[base_index + 1u] = raw;
    g_probe_detail[base_index + 2u] = float4(patches.weights, 1.0);
    g_probe_detail[base_index + 3u] = float4(patches.uv0, patches.uv1);
    g_probe_detail[base_index + 4u] = float4(patches.uv2, normal.xy);
    g_probe_detail[base_index + 5u] = float4(normal.z, uv_gradient_x.x, uv_gradient_x.y, 0.0);
    g_probe_detail[base_index + 6u] = float4(uv_gradient_y.x, uv_gradient_y.y, 0.0, 0.0);
    g_probe_detail[base_index + 7u] = float4(
        visual.m_filtered_mean_r, visual.m_filtered_mean_g, visual.m_filtered_mean_b, 0.0);
}

    // ------------------------------------------------------------------
    // particle terrain-occlusion decision
    // ------------------------------------------------------------------
    // Reads the committed resolved/ownership words and the real palette record for
    // each probed native cell and reports the shared occlusion decision. The probe
    // exercises grid_tiles' production helper; the particle fragment applies it.
    [shader("compute")][numthreads(64, 1, 1)] void probeTerrainOcclusion(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= g_material_probe.m_count)
        return;

    // field 0: committed native-cell index in x
    uint cell = uint(probeField(thread.x, 0u).x);
    uint resolved = g_resolved_cells[cell];
    uint resolved_material = unpackCellMaterial(resolved);
    GridVisual terrain = g_terrain_visuals[min(resolved_material, 65535u)];
    uint best_row = g_best_row[cell];
    bool occludes = terrainOccludesParticle(
        resolved_material, terrain.m_material_id, (terrain.m_surface_flags & kSurfaceOpticalBlend) != 0u, best_row);
    // Exactly representable diagnostics: decision, resolved material id and the
    // committed-ownership flag. No raw 32-bit word is cast through float.
    g_probe_detail[thread.x] = float4(
        occludes ? 1.0 : 0.0, float(resolved_material), best_row != 0xffffffffu ? 1.0 : 0.0, 0.0);
}
