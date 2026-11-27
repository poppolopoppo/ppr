// Background-only DC reader. Terrain, gas and inspection retain their
// point-load bilinear or masked CH readers.
#ifndef PPR_GRID_BACKGROUND_PROBE_DC_SLANG
#define PPR_GRID_BACKGROUND_PROBE_DC_SLANG

#include "world_lighting_ch.slang"

// One hardware-filtered fetch at the partial-warped (display DC) texel-centre
// position. The sampler still owns the edge clamp and the bilinear weight sum,
// so the warp changes only where inside the probe pair that fetch lands.
float3 backgroundProbeMean(Texture2D<float4> dc, SamplerState linear_clamp, float2 world_cell_position) {
    return dc.SampleLevel(linear_clamp, chWarpProbePosition(world_cell_position) / float(kFineCHEdge), 0.0).rgb *
           kChY0;
}

#endif
