// ------------------------------------------------------------------
// visible directional material response
// ------------------------------------------------------------------
// The visible scene reuses the fine circular-harmonic field for directional
// diffuse irradiance and roughness-dependent specular radiance. These are
// approximate circular filters over the decoded coefficients, not a
// reconstruction of a full three-dimensional GGX environment. Decode and
// interpolate the coefficients at the shading location before calling these
// helpers.
#ifndef PPR_WORLD_LIGHTING_MATERIAL_SLANG
#define PPR_WORLD_LIGHTING_MATERIAL_SLANG

#include "world_lighting_codec.slang"

static const float kMaterialPi = 3.14159265358979323846;
static const float kMaterialInvSqrtPi = 0.56418958354775628694;
static const float kMaterialInvSqrtTwoPi = 0.39894228040143267794;

// x^5 with negative inputs contained at zero.
float materialPow5(float value) {
    value = max(value, 0.0);
    float squared = value * value;
    return squared * squared * value;
}

// Hm(theta) = (Cc_m*cos(m*theta) + Cs_m*sin(m*theta)) / sqrt(pi).
float3 circularHarmonicTerm(CH coefficients, uint order, float theta) {
    float cosine = cos(float(order) * theta);
    float sine = sin(float(order) * theta);
    return (coefficients.m_coefficients[2u * order - 1u] * cosine + coefficients.m_coefficients[2u * order] * sine) *
           kMaterialInvSqrtPi;
}

float3 diffuseCircularSum(CH coefficients, float theta) {
    float3 sum = float3(0.0);
    for (uint order = 1u; order <= 4u; ++order) {
        sum += circularHarmonicTerm(coefficients, order, theta) / (1.0 + float(order * order));
    }

    return sum;
}

float3 addAmbientIrradiance(float3 irradiance, float3 ambient) {
    // Preserve the old result bit for bit when ambient is disabled.
    return any(ambient != 0.0) ? irradiance + ambient : irradiance;
}

// pi * max(0, mean + length(N.xy) * sum(Hm(atan2(N.y, N.x)) / (1 + m*m))).
// Exactly zero XY returns pi*mean without evaluating atan2(0, 0).
float3 diffuseIrradiance(CH coefficients, float3 normal, float3 ambient = float3(0.0)) {
    float3 mean = coefficients.m_coefficients[0] * kMaterialInvSqrtTwoPi;
    float length_xy = length(normal.xy);
    if (length_xy == 0.0)
        return addAmbientIrradiance(kMaterialPi * mean, ambient);

    float3 sum = diffuseCircularSum(coefficients, atan2(normal.y, normal.x));
    return addAmbientIrradiance(kMaterialPi * max(float3(0.0), mean + length_xy * sum), ambient);
}

// Terrain-only directional contrast. The asymmetric clamp bounds energy per
// channel to [0,3*pi*mean], but does not conserve the angular mean.
float3 terrainDiffuseIrradiance(CH coefficients, float3 normal, float3 ambient = float3(0.0)) {
    float3 diffuse_normal = normalize(float3(1.6 * normal.xy, normal.z));
    float3 mean = coefficients.m_coefficients[0] * kMaterialInvSqrtTwoPi;
    float length_xy = length(diffuse_normal.xy);
    if (length_xy == 0.0)
        return addAmbientIrradiance(kMaterialPi * mean, ambient);

    float3 sum = diffuseCircularSum(coefficients, atan2(diffuse_normal.y, diffuse_normal.x));
    float3 ac = clamp(2.0 * length_xy * sum, -mean, 2.0 * mean);
    return addAmbientIrradiance(kMaterialPi * max(float3(0.0), mean + ac), ambient);
}

// max(0, mean + sum(length(R.xy)^m * exp(-5*m*m*roughness*roughness)
//                  * Hm(atan2(R.y, R.x)))).
// The length(R.xy)^m factor makes every directional term vanish continuously at
// the pole instead of selecting an arbitrary azimuth. Exactly zero XY returns
// mean without evaluating atan2(0, 0).
float3 specularRadiance(CH coefficients, float3 reflection, float roughness) {
    float3 mean = coefficients.m_coefficients[0] * kMaterialInvSqrtTwoPi;
    float length_xy = length(reflection.xy);
    if (length_xy == 0.0)
        return mean;

    float theta = atan2(reflection.y, reflection.x);
    float squared_roughness = roughness * roughness;
    float3 sum = float3(0.0);
    for (uint order = 1u; order <= 4u; ++order) {
        float weight = pow(length_xy, float(order)) * exp(-5.0 * float(order * order) * squared_roughness);
        sum += weight * circularHarmonicTerm(coefficients, order, theta);
    }

    return max(float3(0.0), mean + sum);
}

// Bilinearly samples the immutable 64x128 RG16F integration table at
// (NoV, roughness) with clamp-to-edge addressing. Both inputs are physical
// domains, so saturate before the normalized lookup.
float2 brdfLutPair(Texture2D<float2> lut, SamplerState sampler, float n_dot_v, float roughness) {
    return lut.SampleLevel(sampler, float2(saturate(n_dot_v), saturate(roughness)), 0.0);
}

// NoV uses the specified 1e-5 clamp. Authored metallic/roughness/IOR ranges are
// validated on publication and are not repaired here.
float visibleNoV(float3 normal, float3 view) {
    return max(dot(normal, view), 1.0e-5);
}

float3 visibleFresnel(float3 f0, float roughness, float n_dot_v) {
    return f0 + (max(float3(1.0 - roughness), f0) - f0) * materialPow5(1.0 - saturate(n_dot_v));
}

float3 materialF0(float3 reflectance, float metallic, float eta) {
    float dielectric = (eta - 1.0) / (eta + 1.0);
    return lerp(float3(dielectric * dielectric), reflectance, metallic);
}

// ------------------------------------------------------------------
// camera spotlight
// ------------------------------------------------------------------

// Keep the diffuse halo faint so the headlight reads through material highlights.
static const float kCameraSpotHalo = 0.001;

struct CameraSpotResponse {
    float3 diffuse;
    float3 specular;
};

// The light sits at the eye, so its direction and the halfway vector are both
// the surface-to-camera direction. This direct contribution never enters CH.
CameraSpotResponse cameraSpotResponse(
    float beam, float3 normal, float3 view,
    float3 base_color, float metallic, float roughness, float eta) {
    const float facing = saturate(dot(normal, view));
    if (!(beam > 0.0) || !(facing > 0.0))
        return {float3(0.0), float3(0.0)};

    const float3 reflectance = saturate(base_color);
    const float3 f0 = materialF0(reflectance, metallic, eta);
    const float width = 0.02 + 0.40 * roughness * roughness;
    const float lobe = width / (width + 1.0 - facing);
    const float incident = beam * facing;
    return {
        kCameraSpotHalo * incident * (1.0 - metallic) * (1.0 - f0) * reflectance,
        0.12 * incident * f0 * lobe * lobe * (1.0 - 0.6 * roughness)};
}

// ------------------------------------------------------------------
// indirect material response
// ------------------------------------------------------------------

struct VisibleProbeReflection {
    float3 radiance;
    float3 transmissionBudget;
};

VisibleProbeReflection visibleProbeReflection(
    float3 f0, float roughness, float3 normal, float3 view, CH coefficients, float2 environment) {
    const float3 energyCompensation = 1.0 + f0 * (1.0 / max(environment.y, 1.0e-5) - 1.0);
    const float3 weight = max(float3(0.0), lerp(float3(environment.x), float3(environment.y), f0) * energyCompensation);
    return {
        weight * specularRadiance(coefficients, reflect(-view, normal), roughness),
        saturate(1.0 - saturate(weight))};
}

// The continuous world-UV derivative divided by the authored texture period.
// Callers capture the gradient before any cell or material selection.
float2 textureUvGradient(float2 world_gradient, float period) {
    return world_gradient / period;
}

// Scalar material AO describes diffuse visibility. The Lagarde specular
// approximation estimates how much of the reflection lobe remains visible.
float materialSpecularVisibility(float ao, float n_dot_v, float roughness) {
    if (ao >= 1.0)
        return 1.0;

    return saturate(pow(saturate(n_dot_v) + ao, exp2(-16.0 * roughness - 1.0)) - 1.0 + ao);
}

// Base is linear texture RGB times linear tint, saturated to [0,1].
// The visibility terms do not alter the BRDF or its transmission budget.
float3 visibleMaterialResponseWithDiffuse(
    float3 base_color, float metallic, float roughness, float eta, float3 normal, float3 view, CH coefficients,
    float2 environment, float3 authored_emission, float3 thermal_emission, float3 irradiance, float material_ao,
    out VisibleProbeReflection reflected) {
    float3 reflectance = saturate(base_color);
    float m = metallic;
    float r = roughness;

    float n_dot_v = visibleNoV(normal, view);
    float3 f0 = materialF0(reflectance, m, eta);
    float3 fresnel = visibleFresnel(f0, r, n_dot_v);

    reflected = visibleProbeReflection(f0, r, normal, view, coefficients, environment);

    // White-furnace budget: the diffuse lobe only receives what the integrated
    // specular lobe does not already reflect, so diffuse plus specular cannot
    // exceed the incident energy at any roughness or view angle.
    float3 diffuse_budget = reflected.transmissionBudget;
    float3 diffuse_weight = (1.0 - fresnel) * (1.0 - m) * reflectance / kMaterialPi * diffuse_budget;

    const float3 diffuse = (diffuse_weight * irradiance) * material_ao;
    reflected.radiance *= materialSpecularVisibility(material_ao, n_dot_v, r);

    return (diffuse + reflected.radiance) + authored_emission + thermal_emission;
}

float3 visibleMaterialResponseWithDiffuse(
    float3 base_color, float metallic, float roughness, float eta, float3 normal, float3 view, CH coefficients,
    float2 environment, float3 authored_emission, float3 thermal_emission, float3 irradiance, float material_ao) {
    VisibleProbeReflection reflected;
    return visibleMaterialResponseWithDiffuse(
        base_color, metallic, roughness, eta, normal, view, coefficients, environment, authored_emission,
        thermal_emission, irradiance, material_ao, reflected);
}

// Non-terrain uses the existing diffuse filter without surface occlusion.
float3 visibleMaterialResponse(
    float3 base_color, float metallic, float roughness, float eta, float3 normal, float3 view, CH coefficients,
    float2 environment, float3 authored_emission, float3 thermal_emission) {
    return visibleMaterialResponseWithDiffuse(
        base_color, metallic, roughness, eta, normal, view, coefficients, environment, authored_emission,
        thermal_emission, diffuseIrradiance(coefficients, normal), 1.0);
}

#endif
