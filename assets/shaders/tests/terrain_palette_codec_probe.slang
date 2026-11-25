#include "../world_lighting_codec.slang"

StructuredBuffer<TerrainVisual> g_probe_palette;
RWStructuredBuffer<uint4> g_palette_probe_out;

[shader("compute")]
[numthreads(2,1,1)]
void probeTerrainPaletteABI(uint3 thread : SV_DispatchThreadID) {
    TerrainVisual visual = g_probe_palette[thread.x];
    g_palette_probe_out[2u * thread.x] = uint4(
        visual.material, visual.rgba, visual.surfaceFlags, visual.transportModel);
    g_palette_probe_out[2u * thread.x + 1u] = uint4(
        visual.surfaceTextureIndex, asuint(visual.heightScaleM), asuint(visual.roughnessReference), visual.reservedSurface);
}
