// Test-only sample writer: one deterministic colour per source pixel/sample.
#include "../scene_motion.slang"

struct ProbeParameters {
    int2 m_extent;
    uint m_mode;
    uint m_scene_crop_lead;
    float4 m_base;
};
ConstantBuffer<ProbeParameters> g_probe;
Texture2DMS<float4, 4> g_scene;
Texture2DMS<float, 4> g_scene_depth;
Texture2D<float4> g_scene_single;
Texture2D<float> g_scene_depth_single;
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

ProbeFragment shadeReconstructionProbe(float2 pixel, uint sample) {
    int2 physical = int2(floor(pixel));
    int2 source = physical - int2(int(g_probe.m_scene_crop_lead));

    ProbeFragment output;
    output.m_depth = 1.0;
    if (g_probe.m_mode == 24u) {
        // A stationary opaque edge crosses the liquid at a non-lattice
        // location. m_base.x removes the native camera's horizontal jitter.
        const float edge = 0.5 * float(g_probe.m_extent.x - 3) + float(g_probe.m_scene_crop_lead) + 0.25;
        const bool wall = pixel.x - g_probe.m_base.x >= edge;
        output.m_color = float4(wall ? float3(2.0, 0.75, 0.25) : float3(4.0, 1.0, 0.5), 1.0);
        output.m_depth = wall ? 0.5 : 1.0;
        return output;
    }

    if (g_probe.m_mode >= 8u && g_probe.m_mode <= 10u) {
        // Static planar scene: m_base.xy removes the *actual* raster-camera
        // jitter, and m_base.w is its fixed D32. No animation or frame hash.
        const float2 world = pixel - g_probe.m_base.xy;
        const bool marker = all(world >= float2(3.0)) && all(world < float2(3.5));
        const float3 pattern = 0.5 + 0.125 * sin(float3(
            2.7 * world.x + 1.3 * world.y,
            1.1 * world.x - 2.3 * world.y,
            1.9 * world.x + 2.1 * world.y));
        output.m_color = float4(marker ? float3(0.25) : pattern, 1.0);
        output.m_depth = g_probe.m_base.w;
        // The fixed half-texel square hits exactly one native MSAA sample in
        // each jitter phase (indices 0,1,2,3), rather than moving with the raster.
        if (marker && g_probe.m_mode == 9u) { output.m_depth = 1.0; }
        if (marker && g_probe.m_mode == 10u) { output.m_color.a = 0.0; }
        return output;
    }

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
        if (g_probe.m_mode == 11u) { output.m_color.a = 0.0; }
        if (g_probe.m_mode == 13u) { output.m_color.a = 0.5; }
        if (g_probe.m_mode == 5u && first_tap) { output.m_depth = 1.0; }
        if (g_probe.m_mode >= 14u) {
            output.m_color.rgb = float3(sample < 2u ? 0.0 : 1.0);
        } else if (g_probe.m_mode == 6u || g_probe.m_mode == 7u) {
            output.m_color.rgb = float3(sample == 0u ? 0.0 : 1.0);
        }
        if (g_probe.m_mode == 7u) {
            // Affine screen-space D32 is one planar sloped wall, sampled at
            // the actual raster positions rather than the pixel centre.
            output.m_depth += 0.00025 * (pixel.x - 5.0) + 0.0000625 * (pixel.y - 4.0);
        }
    }

    return output;
}

[shader("fragment")]
ProbeFragment fragmentReconstructionProbe(ProbeOutput input, uint sample : SV_SampleIndex) {
    const float2 pixel = EvaluateAttributeAtSample(input.m_uv, sample) * float2(g_probe.m_extent);
    return shadeReconstructionProbe(pixel, sample);
}

struct MotionProbeFragment {
    float4 m_color : SV_Target0;
    float4 m_motion : SV_Target1;
    float m_depth : SV_Depth;
};

[shader("fragment")]
MotionProbeFragment fragmentReconstructionMotionProbe(ProbeOutput input, uint sample : SV_SampleIndex) {
    const float2 pixel = EvaluateAttributeAtSample(input.m_uv, sample) * float2(g_probe.m_extent);
    ProbeFragment scene = shadeReconstructionProbe(pixel, sample);
    if (g_probe.m_mode == 24u) { return {scene.m_color, float4(0.0), scene.m_depth}; }

    float4 motion = float4(float(sample + 1u), -float(sample + 1u), 0.5, 1.0);
    if (g_probe.m_mode == 1u) { motion = float4(0.0); }
    if (g_probe.m_mode >= 14u) {
        const bool unmatched = g_probe.m_mode == 14u ||
            (g_probe.m_mode == 16u && all(int2(pixel) == int2(3, 3)) && sample == 0u);
        const uint meta = (255u << 16u) | (0x2001u << 2u) | (unmatched ? 2u : 1u);
        const uint x = f32tof16(g_probe.m_base.x) | ((meta & 255u) << 16u);
        const uint y = ((meta >> 8u) & 255u) << 16u;
        const uint z = 0x3c00u | ((meta >> 16u) << 16u);
        const uint previous = (255u << 16u) | (unmatched ? 0u : 0x3c00u);
        motion = g_probe.m_mode == 17u ? float4(0.0) : float4(float(x), float(y), float(z), float(previous));
    }

    if (g_probe.m_mode >= 18u && g_probe.m_mode <= 20u) {
        const uint witness = g_probe.m_mode == 19u ? 3u : 0u;
        const bool particle = all(int2(pixel) == int2(3, 3)) && sample == witness;
        if (!particle) { motion = float4(0.0); }
        if (g_probe.m_mode == 20u) { scene.m_color.a = 0.0; }
    }

    if (g_probe.m_mode == 21u) {
        // Five optical taps with weak correspondence compete with two
        // backdrop taps in the first phase. Their coverage is full.
        motion = sample == 2u ? float4(0.0) : float4(motion.xy, float(0x203e00u), motion.w);
    }

    if (g_probe.m_mode == 22u) {
        if (sample < 2u) { motion.xyz = float3(0.0); }
        motion.w = packSceneMotionOverlay(2.0, 1.0);
    }

    if (g_probe.m_mode == 23u) {
        // The second material shares the native footprint. It must not be
        // reused under only the dominant material's key when that key survives.
        motion.w += 32768.0;
    }

    return {scene.m_color, motion, scene.m_depth};
}

[shader("compute")]
[numthreads(8, 8, 1)]
void dumpReconstructionProbe(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= uint2(g_probe.m_extent))) { return; }
    for (uint sample = 0u; sample < 4u; ++sample) {
        float4 color = g_scene.Load(int2(id.xy), sample);
        float last = g_probe.m_mode == 0u ? g_scene_depth.Load(int2(id.xy), sample) : color.a;
        g_dump[uint2(id.x * 4u + sample, id.y)] = uint4(asuint(color.rgb), asuint(last));
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void dumpReconstructionProbeSingle(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= uint2(g_probe.m_extent))) { return; }
    float4 color = g_scene_single.Load(int3(id.xy, 0));
    float last = g_probe.m_mode == 0u ? g_scene_depth_single.Load(int3(id.xy, 0)) : color.a;
    g_dump[id.xy] = uint4(asuint(color.rgb), asuint(last));
}
