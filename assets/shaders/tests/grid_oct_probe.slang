#include "../grid_surface_material.slang"

StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures;
RWStructuredBuffer<float4> samples;
uniform uint slot;

[shader("compute")][numthreads(4, 1, 1)] void probe(uint3 id : SV_DispatchThreadID) {
    GridVisual visual = {};
    visual.m_surface_flags = kSurfaceOctNormal;
    float3 stored = textures[slot].Load(int3(0, 0, id.x)).xyz;
    samples[id.x] = float4(decodeStoredNormal(visual, stored), 1.0);
}
