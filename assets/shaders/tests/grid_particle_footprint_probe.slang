#include "../grid_particle_native.slang"
#include "../grid_particle_density.slang"

RWStructuredBuffer<float2> g_coverage;

[shader("compute")][numthreads(1, 1, 1)]
void sweepParticleThreshold(uint3 thread : SV_DispatchThreadID) {
    float below = kParticleDensityThreshold - 0.125;
    float above = kParticleDensityThreshold + float(int(thread.x) - 4) * 0.00001;
    g_coverage[thread.x] = particleContourFootprint(
        float4(above, below, below, below), float2(0.0), float2(0.5), float2(0.25, -0.75), 1.0);
}
