// Compile only the optional final-stage program with contact storage.
#define PBMPM_EXPERIMENTAL_CONTACT 1
#include "solver.slang"

[shader("compute")]
[numthreads(64,1,1)]
void contactStage(uint lane:SV_GroupIndex,uint3 group:SV_GroupID) {
    fusedIteration<false,false>(lane,group);
}

[shader("compute")]
[numthreads(64,1,1)]
void contactStageWave(uint lane:SV_GroupIndex,uint3 group:SV_GroupID) {
    fusedIteration<false,true>(lane,group);
}
