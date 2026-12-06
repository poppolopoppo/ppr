#ifndef PPR_GRID_VOXEL_AO_SLANG
#define PPR_GRID_VOXEL_AO_SLANG

// Sides follow -Y,+X,+Y,-X and corners LL,LR,UR,UL. On an air voxel the
// two adjacent sides and the diagonal give the classic voxel corner rule.
// Including the receiver's occupancy makes a backdrop vertex independent
// of the cell from which it is evaluated, including diagonally touching solids.
float4 voxelCornerOcclusion(float center, float4 sides, float4 corners) {
    const float4 adjacent = sides.wxyz;
    const float4 diagonal = max(sides * adjacent, center * corners);
    return saturate((center + sides + adjacent + corners + diagonal) / 3.0);
}

float voxelOcclusionAt(float4 corners, float2 uv) {
    return lerp(lerp(corners.x, corners.y, uv.x), lerp(corners.w, corners.z, uv.x), uv.y);
}

#endif
