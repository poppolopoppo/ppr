// Monotone cubic Hermite interpolation: harmonic tangents for compatible
// slopes, zero at extrema. Keep each interval within its two endpoint values.
float volumeSlope(float a, float b) {
    if (a * b <= 0.0) return 0.0;
    return 2.0 * a * b / (a + b);
}

float2 volumePair(float4 p, float2 t) {
    float d = p.z - p.y;
    float m0 = volumeSlope(p.y - p.x, d);
    float m1 = volumeSlope(d, p.w - p.z);
    float2 value = p.y + t * (m0 + t * (3.0 * d - 2.0 * m0 - m1 + t * (m0 + m1 - 2.0 * d)));
    return clamp(value, min(p.y, p.z), max(p.y, p.z));
}

// Evaluate the four surrounding refined lattice nodes, then bilinearly
// sample that virtual texture. Integer refinement keeps each pair in one
// source interval; the 4x4 sparse stencil is shared by all four evaluations.
float refinedVolume(int2 base, float2 f, uint4 grid, uint4 pages) {
    float2 scaled = f * kVolumeScale;
    float2 lo = floor(scaled) / kVolumeScale;
    float2 hi = lo + 1.0 / kVolumeScale;
    float4 left, right;
    [unroll]
    for (int y = 0; y < 4; ++y) {
        float4 p;
        [unroll]
        for (int x = 0; x < 4; ++x)
            p[x] = nodeVolume(base + int2(x, y) - 1, grid, pages);

        float2 pair = volumePair(p, float2(lo.x, hi.x));
        left[y] = pair.x;
        right[y] = pair.y;
    }

    float2 a = volumePair(left, float2(lo.y, hi.y));
    float2 b = volumePair(right, float2(lo.y, hi.y));
    float2 v = lerp(a, b, frac(scaled.x));
    return lerp(v.x, v.y, frac(scaled.y));
}
