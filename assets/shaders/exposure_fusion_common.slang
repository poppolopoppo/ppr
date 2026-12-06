#ifndef PPR_EXPOSURE_FUSION_COMMON_SLANG
#define PPR_EXPOSURE_FUSION_COMMON_SLANG

// Highlight-only exposure fusion, based on the multiscale technique described
// by Bart Wronski: https://bartwronski.com/2022/02/28/exposure-fusion-local-tonemapping-for-real-time-rendering/
float fusionLightness(float3 displayLinear) {
    return sqrt(dot(displayLinear, float3(0.2126, 0.7152, 0.0722)));
}

float fusionShortWeight(float2 lightness) {
    // Normalized Gaussian well-exposedness at middle lightness. With two
    // brackets, the ratio reduces to one exponential (sigma = 0.18).
    const float2 distance = lightness - 0.5;
    return rcp(1.0 + exp((distance.y * distance.y - distance.x * distance.x) / (2.0 * 0.18 * 0.18)));
}

float fusionRangeWeight(float2 reference, float2 sampleLightness) {
    const float2 delta = abs(reference - sampleLightness);
    return 1.0 - smoothstep(0.02, 0.09, max(delta.x, delta.y));
}

#endif
