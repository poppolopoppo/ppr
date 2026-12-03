#include "terrain_numeric.h"
#include "grid_surface_material.slang"

// ------------------------------------------------------------------
// fixed-input slab geometry
// ------------------------------------------------------------------

struct SlabFrame {
    row_major float4x4 viewProjection;
    float3 eye;
    float h;
    float T;
    uint E;
    uint boundaryMaterialId;
    uint flags;
    uint rasterWidth;
    uint rasterHeight;
    uint seedLo;
    uint seedHi;
};

struct SlabMaterialFrame {
    float3 cameraForward;
    float gradientScaleX;
    float3 ambientIrradiance;
    float gradientScaleY;
    float4 backdropViewport;
};

ConstantBuffer<SlabFrame> g_slabFrame;
ConstantBuffer<SlabMaterialFrame> g_slabMaterial;
StructuredBuffer<uint> g_staticCells;
StructuredBuffer<uint> g_slabContours;
StructuredBuffer<GridVisual> g_terrain_visuals;
Texture2D<float4> g_backdrop;

struct SlabInput {
    uint2 localFlags: TEXCOORD0; // Per vertex: point word, flags.
    float2 normalXY: TEXCOORD1;
    uint2 originShape: TEXCOORD2; // Per instance: biased origin, width/height/case.
};

struct SlabRaster {
    float4 position: SV_Position;
    sample float3 world: TEXCOORD0;
    sample float3 normal: TEXCOORD1;
    nointerpolation int2 dualOrigin: TEXCOORD2;
    nointerpolation uint shapeCase: TEXCOORD3;
    nointerpolation uint component: TEXCOORD4;
    sample float aoLevel: TEXCOORD5;
    nointerpolation uint wall: TEXCOORD6;
};

static const uint kSlabWall = 1u << 4u;
static const uint kSlabRear = 1u << 5u;
static const uint kSlabAoShift = 6u;
static const uint kSlabPerimeter = 1u << 8u;

static const uint kSlabHasFineCH = 1u;
static const uint kSlabHasBackdrop = 2u;
static const uint kSlabHasPalette = 4u;
static const uint kSlabOrtho = 8u;
static const uint kSlabHableEligibility = 16u;

[shader("vertex")] SlabRaster vertexSlab(SlabInput input) {
    const uint origin = input.originShape.x;
    const uint shape = input.originShape.y;
    const uint local = input.localFlags.x;
    const uint flags = input.localFlags.y;

    const int2 dual = int2(origin & 0xffffu, origin >> 16u) - int2(1, 1);
    const float2 size = float2(shape & 0xffu, (shape >> 8u) & 0xffu);
    const float2 xy32 = float2(local & 0xffu, (local >> 8u) & 0xffu);
    const float2 xy = g_slabFrame.h * (float2(dual) + 0.5f + xy32 * (1.0f / 32.0f) * size);
    const float z = (flags & kSlabRear) != 0u ? g_slabFrame.T : 0.0f;

    SlabRaster result;
    result.world = float3(xy, z);
    result.position = mul(float4(result.world, 1.0f), g_slabFrame.viewProjection);
    result.wall = flags & (kSlabWall | kSlabPerimeter);
    result.normal = result.wall != 0u ? float3(input.normalXY, 0.0f) : float3(0.0f, 0.0f, -1.0f);
    result.dualOrigin = dual;
    result.shapeCase = (shape >> 16u) & 0xffu;
    result.component = flags & 0xfu;
    result.aoLevel = float((flags >> kSlabAoShift) & 3u);
    return result;
}

// ------------------------------------------------------------------
// canonical signed contour and material seams
// ------------------------------------------------------------------

static const int2 kSlabCorners[4] = {int2(0, 0), int2(1, 0), int2(1, 1), int2(0, 1)};

bool slabNativeCell(int2 cell) {
    const int edge = int(g_slabFrame.E);
    return all(cell >= 0) && all(cell < edge);
}

uint slabCellWord(int2 cell) {
    return slabNativeCell(cell) ? g_staticCells[uint(cell.y) * g_slabFrame.E + uint(cell.x)]
                                : g_slabFrame.boundaryMaterialId;
}

bool slabWallExposed(SlabRaster input) {
    if ((input.wall & kSlabPerimeter) == 0u)
        return true;

    // Both duals incident to a perimeter half-edge share this exact native
    // endpoint. A solid endpoint fills its half-edge on both sides, including
    // for a disconnected saddle. Test the endpoint, not floating raster XY.
    const uint corner = uint(firstbitlow(input.component));
    return unpackCellMaterial(slabCellWord(input.dualOrigin + kSlabCorners[corner])) == 0u;
}

float2 slabContourPoint(uint index) {
    const uint packed = g_slabContours[64u + index];
    return float2(packed & 255u, (packed >> 8u) & 255u) * (1.0 / 32.0);
}

struct SlabContourSample {
    float score;
    float2 gradient;
};

SlabContourSample slabContour(float2 p, uint mask, bool complement) {
    // Layout is math::contourWords(): 16 headers, then the shared point,
    // triangle and chord arrays. Chords have canonical solid on the left.
    const uint first = g_slabContours[mask * 4u + 2u];
    const uint count = g_slabContours[mask * 4u + 3u];
    float best = 3.402823466e+38;
    float2 delta = 0.0;
    float2 normal = 0.0;
    for (uint i = 0u; i < count; ++i) {
        const uint chord = g_slabContours[150u + first + i];
        const float2 a = slabContourPoint(chord & 255u);
        const float2 b = slabContourPoint((chord >> 8u) & 255u);
        const float2 edge = b - a;
        const float2 candidate = p - a - edge * saturate(dot(p - a, edge) / dot(edge, edge));
        const float distanceSquared = dot(candidate, candidate);
        if (distanceSquared < best) {
            best = distanceSquared;
            delta = candidate;
            normal = normalize(float2(-edge.y, edge.x));
        }
    }

    const float distance = sqrt(best);
    const float side = dot(normal, delta) < 0.0 ? -1.0 : 1.0;
    const float sign = complement ? -side : side;
    return {sign * distance, distance > 1.0e-6 ? sign * delta / distance : (complement ? -normal : normal)};
}

uint slabMaterialWord(uint4 words, uint mask, float2 p) {
    uint bestCorner = uint(firstbitlow(mask));
    float best = 3.402823466e+38;
    [unroll] for (uint i = 0u; i < 4u; ++i) {
        const float2 delta = p - float2(kSlabCorners[i]);
        const float score = dot(delta, delta);
        if ((mask & (1u << i)) != 0u && score < best) {
            best = score;
            bestCorner = i;
        }
    }

    return words[bestCorner];
}

bool slabConnectedSaddle(uint4 labels, uint corner, uint mask) {
    if (mask != 5u && mask != 10u)
        return false;

    const uint other = labels[(corner + 1u) & 3u];
    return other == 0u || other != labels[(corner + 3u) & 3u] || labels[corner] < other;
}

struct SlabMaterialMix {
    uint first;
    uint second;
    float secondCoverage;
};

float slabSeamCoverage(SlabContourSample field, float2 pixelX, float2 pixelY) {
    const float width = max(length(float2(dot(field.gradient, pixelX), dot(field.gradient, pixelY))), 1.0e-6);
    return saturate(0.5 + field.score / width);
}

SlabMaterialMix slabMaterials(SlabRaster input, float2 pixelX, float2 pixelY) {
    const float h = g_slabFrame.h;
    const int edge = int(g_slabFrame.E);
    int2 dual = input.dualOrigin;
    if (input.shapeCase == 15u)
        dual = int2(pprTerrainDualAddress(input.world.x, h, edge), pprTerrainDualAddress(input.world.y, h, edge));

    uint4 words = 0u;
    uint4 labels = 0u;
    uint occupied = 0u;
    [unroll] for (uint corner = 0u; corner < 4u; ++corner) {
        const int2 cell = dual + kSlabCorners[corner];
        if ((input.component & (1u << corner)) != 0u && slabNativeCell(cell)) {
            words[corner] = slabCellWord(cell);
            labels[corner] = unpackCellMaterial(words[corner]);
            if (labels[corner] != 0u)
                occupied |= 1u << corner;
        }
    }

    if (occupied == 0u)
        return {g_slabFrame.boundaryMaterialId, 0u, 0.0};

    const float2 p = input.world.xy / h - (float2(dual) + 0.5);
    const uint firstCorner = uint(firstbitlow(occupied));
    const uint firstLabel = labels[firstCorner];
    const bool4 matches = labels == firstLabel;
    const uint firstMask = dot(uint4(matches), uint4(1u, 2u, 4u, 8u));
    if (firstMask == occupied)
        return {slabMaterialWord(words, firstMask, p), 0u, 0.0};

    const uint remaining = occupied ^ firstMask;
    const uint secondCorner = uint(firstbitlow(remaining));
    const uint secondMask = dot(uint4(labels == labels[secondCorner]), uint4(1u, 2u, 4u, 8u));
    if (occupied == 15u && secondMask == remaining) {
        // One interface owns both materials. In a competing saddle take the
        // other label's lobes and negate their score when the first label wins.
        const bool bridge = slabConnectedSaddle(labels, firstCorner, firstMask);
        const SlabContourSample field = slabContour(p, bridge ? secondMask : firstMask, bridge);
        return {slabMaterialWord(words, firstMask, p), slabMaterialWord(words, secondMask, p),
                1.0 - slabSeamCoverage(field, pixelX, pixelY)};
    }

    uint bestMask = 0u;
    SlabContourSample best = {-3.402823466e+38, float2(0.0)};
    SlabContourSample alternate = best;
    uint visited = 0u;
    for (uint corner = 0u; corner < 4u; ++corner) {
        const uint bit = 1u << corner;
        if ((occupied & bit) == 0u || (visited & bit) != 0u)
            continue;

        const uint mask = dot(uint4(labels == labels[corner]), uint4(1u, 2u, 4u, 8u));
        visited |= mask;
        const bool bridge = slabConnectedSaddle(labels, corner, mask);
        const SlabContourSample field = slabContour(p, bridge ? 15u ^ mask : mask, bridge);
        // Strict improvement leaves equal scores with the earlier LL/LR/UR/UL
        // corner. IDs and temperatures are each taken from a whole native word.
        if (field.score > best.score) {
            alternate = best;
            best = field;
            bestMask = mask;
        } else if (field.score > alternate.score) {
            alternate = field;
        }
    }

    const uint winner = slabMaterialWord(words, bestMask, p);
    if (secondMask != remaining)
        return {winner, 0u, 0.0};

    const SlabContourSample seam = {best.score - alternate.score, best.gradient - alternate.gradient};
    return {winner, slabMaterialWord(words, occupied ^ bestMask, p), 1.0 - slabSeamCoverage(seam, pixelX, pixelY)};
}

// ------------------------------------------------------------------
// voxel occlusion at the silhouette
// ------------------------------------------------------------------

float slabOccupied(int2 cell) {
    return unpackCellMaterial(slabCellWord(cell)) != 0u ? 1.0 : 0.0;
}

float4 slabVoxelOcclusion(int2 cell) {
    const int2 x = int2(1, 0), y = int2(0, 1);
    const float4 sides = float4(
        slabOccupied(cell - y), slabOccupied(cell + x), slabOccupied(cell + y), slabOccupied(cell - x));
    const float4 corners = float4(
        slabOccupied(cell - x - y), slabOccupied(cell + x - y),
        slabOccupied(cell + x + y), slabOccupied(cell - x + y));
    const float4 adjacent = sides.wxyz;
    return (sides + adjacent + max(corners, sides * adjacent)) / 3.0;
}

float slabAmbientOcclusion(SlabRaster input) {
    const float frontWeight = 0.35;
    const float strength = 0.45;
    if (input.wall != 0u) {
        return 1.0 - strength * (input.aoLevel / 3.0) *
            lerp(frontWeight, 1.0, saturate(input.world.z / g_slabFrame.T));
    }

    if (input.shapeCase == 15u)
        return 1.0;

    const bool joined = input.shapeCase >= 16u;
    const uint mask = joined ? (input.shapeCase == 16u ? 5u : 10u) : input.shapeCase;
    const float2 fine = input.world.xy / g_slabFrame.h;
    const float2 p = fine - (float2(input.dualOrigin) + 0.5);
    const SlabContourSample field = slabContour(p, joined ? 15u ^ mask : mask, joined);
    const float inside = smoothstep(0.0, 0.5, field.score);
    if (inside >= 1.0)
        return 1.0;

    // Sample the 3x3 neighborhood of the air voxel facing this fragment.
    // At the join its vertex toward the solid is exactly the wall's corner.
    uint air = 0u;
    float best = 3.402823466e+38;
    [unroll] for (uint corner = 0u; corner < 4u; ++corner) {
        const float2 offset = p - float2(kSlabCorners[corner]);
        const float distance = dot(offset, offset);
        if ((mask & (1u << corner)) == 0u && distance < best) {
            air = corner;
            best = distance;
        }
    }

    const int2 cell = input.dualOrigin + kSlabCorners[air];
    const float4 levels = slabVoxelOcclusion(cell);
    const float2 uv = saturate(fine - float2(cell));
    const float localLevel = lerp(lerp(levels.x, levels.y, uv.x), lerp(levels.w, levels.z, uv.x), uv.y);
    const float joinLevel = levels[air ^ 2u];
    const float level = lerp(joinLevel, localLevel, inside) * (1.0 - inside);
    return 1.0 - strength * frontWeight * level;
}

// ------------------------------------------------------------------
// authored maps in the slab's material frame
// ------------------------------------------------------------------

struct SlabProjectionSample {
    float4 base;
    float4 arh;
    float3 tangentNormal;
};

SlabProjectionSample sampleSlabProjection(
    GridVisual visual, VisibleUvContext context, float3 view, bool front, bool orthographic,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures, SamplerState.Handle sampler) {
    const bool repeatTexture = (visual.m_surface_flags & kSurfaceTextureRepeat) != 0u;
    TexturePatches patches = visibleTexturePatches(visual, context.m_unwrapped);

    SlabProjectionSample sample;
    sample.arh = float4(1.0, 1.0, 0.5, 1.0);
    if (visual.m_surface_texture_index != 0xffffffffu) {
        sample.arh = sampleTerrainArh(
            visual.m_surface_texture_index, patches, repeatTexture, context, textures, sampler);
        if (front) {
            // Relief moves only the fetch coordinates of albedo and normal.
            const float2 offset = terrainReliefOffsetUV(visual, sample.arh.b, g_slabFrame.h, view, orthographic);
            patches.uv0 += offset;
            patches.uv1 += offset;
            patches.uv2 += offset;
        }
    }

    sample.base = visibleBaseColor(
        visual, patches, repeatTexture, context.m_gradient_x, context.m_gradient_y, textures, sampler);
    sample.tangentNormal = sampleVisibleNormal(
        visual, patches, repeatTexture, context.m_gradient_x, context.m_gradient_y, textures, sampler);
    return sample;
}

SlabProjectionSample sampleSlabWall(
    GridVisual visual, float3 world, float3 dx, float3 dy, float3 normal,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures, SamplerState.Handle sampler) {
    const float3 vertical = float3(0.0, 0.0, 1.0);
    const float2 axisSign = select(normal.xy < 0.0, float2(-1.0), float2(1.0));
    const float2 squared = normal.xy * normal.xy;
    const float2 fourth = squared * squared;
    const float2 weights = fourth / (fourth.x + fourth.y);
    const float period = visual.m_texture_period_m;

    SlabProjectionSample result = {};
    for (uint axis = 0u; axis < 2u; ++axis) {
        const float weight = weights[axis];
        if (weight == 0.0)
            continue;

        const float3 n = axis == 0u ? float3(axisSign.x, 0.0, 0.0) : float3(0.0, axisSign.y, 0.0);
        const float3 u = cross(vertical, n);
        const VisibleUvContext context = worldUvContext(
            float2(dot(world, u), world.z), float2(dot(dx, u), dx.z), float2(dot(dy, u), dy.z), period);
        const SlabProjectionSample projection = sampleSlabProjection(
            visual, context, float3(0.0), false, false, textures, sampler);
        const float3 mapped = projection.tangentNormal;
        result.base += weight * projection.base;
        result.arh += weight * projection.arh;
        result.tangentNormal += weight * (mapped.x * u + mapped.y * vertical + mapped.z * n);
    }

    // Axis weights choose the texture, not the wall's nominal direction. Rotate
    // the blend from its neutral axis mix onto the smooth wall normal. This
    // preserves vertical detail and lets a neutral map reproduce the wall.
    const float3 neutral = normalize(float3(weights * axisSign, 0.0));
    const float2 horizontal = result.tangentNormal.xy;
    const float2 neutralU = cross(vertical, neutral).xy;
    const float2 wallU = cross(vertical, normal).xy;
    result.tangentNormal.xy = dot(horizontal, neutral.xy) * normal.xy + dot(horizontal, neutralU) * wallU;
    const float lengthSquared = dot(result.tangentNormal, result.tangentNormal);
    result.tangentNormal = lengthSquared > 1.0e-8 ? normalize(result.tangentNormal) : normal;
    return result;
}

// ------------------------------------------------------------------
// lighting and one depth-writing optical interface
// ------------------------------------------------------------------

float3 slabTransmittedArtwork(GridVisual visual, SlabRaster input, float3 normal, SamplerState.Handle sampler) {
    if ((g_slabFrame.flags & kSlabHasBackdrop) == 0u)
        return float3(0.0);

    const float4 viewport = g_slabMaterial.backdropViewport;
    float2 offset = float2(0.0);
    if (visual.m_ior > 1.0 && visual.m_refraction_depth_m > 0.0) {
        const float2 displacement = normal.xy /
                                    max(abs(normal.z), 0.25) *
                                    ((1.0 - 1.0 / visual.m_ior) * visual.m_refraction_depth_m);
        const float4 start = mul(float4(input.world, 1.0), g_slabFrame.viewProjection);
        const float4 shifted = mul(
            float4(input.world.xy + displacement, input.world.z, 1.0), g_slabFrame.viewProjection);
        if (abs(start.w) > 1.0e-6 && abs(shifted.w) > 1.0e-6) {
            offset = (shifted.xy / shifted.w - start.xy / start.w) * float2(0.5, -0.5) * viewport.zw;
            offset *= min(1.0, 8.0 / max(length(offset), 1.0e-6));
        }
    }

    const float2 uv = clamp(
        (input.position.xy + offset - viewport.xy) / viewport.zw, 0.5 / viewport.zw, 1.0 - 0.5 / viewport.zw);
    const float3 artwork = g_backdrop.SampleLevel(sampler, uv, 0.0).rgb;
    const float3 sigma = float3(visual.m_sigma_r_per_m, visual.m_sigma_g_per_m, visual.m_sigma_b_per_m);
    return artwork * exp(-sigma * visual.m_refraction_depth_m);
}

float4 shadeSlabMaterial(
    SlabRaster input, uint word, CH coefficients, float3 dx, float3 dy, float voxelAO,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures, SamplerState.Handle sampler) {
    const float2 xy = input.world.xy;
    const uint material = unpackCellMaterial(word);
    const GridVisual visual = g_terrain_visuals[material];
    if (visual.m_material_id != material || material == 0u)
        return float4(0.0, 0.0, 0.0, 1.0);

    const bool orthographic = (g_slabFrame.flags & kSlabOrtho) != 0u;
    const float3 view = surfaceToCamera(input.world, g_slabFrame.eye, g_slabMaterial.cameraForward, orthographic);
    SlabProjectionSample projection;
    if (input.wall != 0u) {
        projection = sampleSlabWall(visual, input.world, dx, dy, normalize(input.normal), textures, sampler);
    } else {
        const VisibleUvContext context = worldUvContext(xy, dx.xy, dy.xy, visual.m_texture_period_m);
        projection = sampleSlabProjection(visual, context, view, true, orthographic, textures, sampler);
        // Front U=+X, V=-Y, N=-Z. Texture v increases toward +Y, so
        // negate that tangent component before applying the V basis.
        const float3 tangent = projection.tangentNormal * float3(1.0, -1.0, 1.0);
        projection.tangentNormal = tangent * float3(1.0, -1.0, -1.0);
    }

    VisibleSurfaceSample surface;
    surface.m_base = projection.base;
    surface.m_normal = projection.tangentNormal;
    surface.m_tint_alpha = float(visual.m_color_rgba & 255u) / 255.0;
    surface.m_thermal = categoricalCellOccupied(word, visual) ? thermalRGB(unpackCellTemperature(word)) : float3(0.0);
    surface.m_alpha = 1.0;
    surface.m_alpha_reconstructed = false;

    // The shared response's occlusion argument also affects specular. Modulate
    // irradiance here instead so neither specular nor emission consumes AO.
    const float3 irradiance = terrainDiffuseIrradiance(
                                  coefficients, surface.m_normal, g_slabMaterial.ambientIrradiance) *
                              (projection.arh.r * voxelAO);
    const float roughness = terrainMaterialRoughness(visual, projection.arh.g);
    const float4 shaded = categoricalSurfaceResponse(
        visual, material, word, view, coefficients, surface, false, roughness, 1.0, irradiance, projection.arh.a);

    // The scene alpha lane carries Hable eligibility independently of the
    // optical opacity used to compose RGB. Standalone draws still write one.
    const bool optical = (visual.m_surface_flags & kSurfaceOpticalBlend) != 0u;
    const bool writeEligibility = (g_slabFrame.flags & kSlabHableEligibility) != 0u;
    const float sceneAlpha = writeEligibility && optical ? 0.0 : 1.0;
    if (shaded.a >= 1.0)
        return float4(shaded.rgb, sceneAlpha);

    const float3 artwork = slabTransmittedArtwork(visual, input, surface.m_normal, sampler);
    return float4(lerp(artwork, shaded.rgb, shaded.a), sceneAlpha);
}

[shader("fragment")] float4 fragmentSlab(
    SlabRaster input, uint sampleIndex : SV_SampleIndex,
    uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures, uniform SamplerState.Handle g_sampler)
    : SV_Target {
    const float3 pixelX = ddx(input.world);
    const float3 pixelY = ddy(input.world);
    const float3 dx = clamp(pixelX * g_slabMaterial.gradientScaleX, -2048.0, 2048.0);
    const float3 dy = clamp(pixelY * g_slabMaterial.gradientScaleY, -2048.0, 2048.0);
    const float extent = float(g_slabFrame.E) * g_slabFrame.h;
    const float2 xy = input.world.xy;
    if (any(xy < 0.0) || any(xy > extent) || !slabWallExposed(input))
        discard;

    // Standalone depth fixtures may deliberately omit the visual catalog.
    if ((g_slabFrame.flags & kSlabHasPalette) == 0u)
        return float4(0.0, 0.0, 0.0, 1.0);

    const SlabMaterialMix materials = slabMaterials(input, pixelX.xy / g_slabFrame.h, pixelY.xy / g_slabFrame.h);
    const float voxelAO = slabAmbientOcclusion(input);
    // Both sides of the seam receive lighting at the same raster hit.
    CH coefficients = {};
    if ((g_slabFrame.flags & kSlabHasFineCH) != 0u)
        coefficients = sampleFineCHBilinear(xy / g_slabFrame.h, 0u, int2(input.position.xy), sampleIndex);

    if (materials.secondCoverage >= 1.0)
        return shadeSlabMaterial(input, materials.second, coefficients, dx, dy, voxelAO, g_textures, g_sampler);

    const float4 first = shadeSlabMaterial(input, materials.first, coefficients, dx, dy, voxelAO, g_textures, g_sampler);
    if (materials.secondCoverage <= 0.0)
        return first;

    const float4 second = shadeSlabMaterial(input, materials.second, coefficients, dx, dy, voxelAO, g_textures, g_sampler);
    return float4(lerp(first.rgb, second.rgb, materials.secondCoverage), min(first.a, second.a));
}
