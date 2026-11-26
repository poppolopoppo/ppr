// Background-only DC reader. Terrain, gas and inspection retain their
// point-load bilinear or masked CH readers.
#ifndef PPR_GRID_BACKGROUND_PROBE_DC_SLANG
#define PPR_GRID_BACKGROUND_PROBE_DC_SLANG

#include "world_lighting_ch.slang"

float3 backgroundProbeMean(Texture2D<float4> dc, SamplerState linear_clamp, float2 world_cell_position) {
    return dc.SampleLevel(linear_clamp, world_cell_position / (2.0 * kFineCHEdge), 0.0).rgb * kChY0;
}

#endif
