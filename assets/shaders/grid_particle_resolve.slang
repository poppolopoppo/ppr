// ------------------------------------------------------------------
// current-frame particle layer composite
// ------------------------------------------------------------------

Texture2D<float4> g_particle_layer;
SamplerState g_particle_layer_sampler;

[shader("vertex")] float4 vertexParticleResolve(uint vertex : SV_VertexID) : SV_Position {
    float2 uv = float2((vertex << 1u) & 2u, vertex & 2u);
    return float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

// Draw with a linear clamp sampler and premultiplied One/InvSrcAlpha
// blending into the current picture. Fragment centres, not interpolated
// viewport UVs, address the 2S lattice even when the draw is cropped to R.
[shader("fragment")] float4 fragmentParticleResolve(
    float4 position : SV_Position, uniform int2 g_particle_crop_origin) : SV_Target {
    uint width, height;
    g_particle_layer.GetDimensions(width, height);
    float2 extent = float2(width, height);
    float2 pixel = float2(g_particle_crop_origin) + position.xy * 0.5 - 0.5;
    float2 base = floor(pixel);
    float2 f = pixel - base;
    float2 f2 = f * f;
    float2 f3 = f2 * f;

    float2 w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0;
    float2 w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
    float2 w2 = (1.0 + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0;
    float2 w3 = f3 / 6.0;

    // Pair each two adjacent point taps into one hardware bilinear tap,
    // keeping the same weights on premultiplied RGB and coverage alpha.
    float2 left_mass = w0 + w1;
    float2 right_mass = w2 + w3;
    float2 left = (base - 0.5 + w1 / left_mass) / extent;
    float2 right = (base + 1.5 + w3 / right_mass) / extent;
    float4 low = lerp(
        g_particle_layer.SampleLevel(g_particle_layer_sampler, left, 0.0),
        g_particle_layer.SampleLevel(g_particle_layer_sampler, float2(right.x, left.y), 0.0), right_mass.x);
    float4 high = lerp(
        g_particle_layer.SampleLevel(g_particle_layer_sampler, float2(left.x, right.y), 0.0),
        g_particle_layer.SampleLevel(g_particle_layer_sampler, right, 0.0), right_mass.x);
    return lerp(low, high, right_mass.y);
}
