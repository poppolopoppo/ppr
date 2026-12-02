// Test-only sample writer: one deterministic colour per source pixel/sample.
struct ProbeParameters {
    int2 m_extent;
    uint m_mode;
    uint m_scene_crop_lead;
    float4 m_base;
};
ConstantBuffer<ProbeParameters> g_probe;
Texture2DMS<float4, 4> g_scene;
Texture2DMS<float, 4> g_scene_depth;
RWTexture2D<uint4> g_dump;

struct ProbeOutput {
    float4 m_position : SV_Position;
    float2 m_uv : TEXCOORD0;
};

[shader("vertex")]
ProbeOutput vertexReconstructionProbe(uint id : SV_VertexID) {
    float2 uv = float2((id << 1u) & 2u, id & 2u);
    ProbeOutput output;
    output.m_position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    output.m_uv = uv;
    return output;
}

struct ProbeFragment {
    float4 m_color : SV_Target;
    float m_depth : SV_Depth;
};

[shader("fragment")]
ProbeFragment fragmentReconstructionProbe(ProbeOutput input, uint sample : SV_SampleIndex) {
    float2 pixel = EvaluateAttributeAtSample(input.m_uv, sample) * float2(g_probe.m_extent);
    int2 physical = int2(floor(pixel));
    int2 source = physical - int2(int(g_probe.m_scene_crop_lead));

    ProbeFragment output;
    output.m_depth = 1.0;
    if (g_probe.m_mode == 2u) {
        bool guard = any(source < int2(0)) || any(physical >= g_probe.m_extent - int2(2));
        output.m_color = float4(0.25, 0.5, guard ? 1.0 : 0.0, 1.0);
        return output;
    }

    if (g_probe.m_mode == 0u) {
        uint r = uint(source.x * 13 + source.y * 7 + int(sample) * 3) & 15u;
        uint g = uint(source.x * 5 + source.y * 11 + int(sample) * 7 + 3) & 15u;
        uint b = uint(source.x * 3 + source.y * 2 + int(sample) * 13 + 7) & 15u;
        float tint = g_probe.m_base.w;
        output.m_color = float4(float(r) / 16.0 * tint, float(g) / 16.0 * tint, float(b) / 16.0 * tint, 1.0);
        return output;
    }

    output.m_color = float4(g_probe.m_base.rgb, 1.0);
    if (g_probe.m_mode >= 3u) {
        output.m_depth = g_probe.m_base.w;
        const bool first_tap = all(physical == int2(3, 3)) && sample == 0u;
        if (g_probe.m_mode == 4u && first_tap) { output.m_color.a = 0.0; }
        if (g_probe.m_mode == 5u && first_tap) { output.m_depth = 1.0; }
        if (g_probe.m_mode == 6u) { output.m_color.rgb = float3(sample == 0u ? 0.0 : 1.0); }
    }

    return output;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void dumpReconstructionProbe(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= uint2(g_probe.m_extent))) { return; }
    for (uint sample = 0u; sample < 4u; ++sample) {
        float3 rgb = g_scene.Load(int2(id.xy), sample).rgb;
        float depth = g_scene_depth.Load(int2(id.xy), sample);
        g_dump[uint2(id.x * 4u + sample, id.y)] = uint4(asuint(rgb), asuint(depth));
    }
}
