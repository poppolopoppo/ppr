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
    result.wall = flags & kSlabWall;
    result.normal = result.wall != 0u ? float3(input.normalXY, 0.0f) : float3(0.0f, 0.0f, -1.0f);
    result.dualOrigin = dual;
    result.shapeCase = (shape >> 16u) & 0xffu;
    result.component = flags & 0xfu;
    result.aoLevel = float((flags >> kSlabAoShift) & 3u);
    return result;
}

// ------------------------------------------------------------------
// finite-domain static-cell selection
// ------------------------------------------------------------------

uint slabStaticWord(SlabRaster input) {
    const float h = g_slabFrame.h;
    const int edge = int(g_slabFrame.E);
    const float2 fine = input.world.xy / h;

    int2 dual = input.dualOrigin;
    if (input.shapeCase == 15u) {
        dual = int2(pprTerrainDualAddress(input.world.x, h, edge), pprTerrainDualAddress(input.world.y, h, edge));
    }

    // Visit real solid corners in row-major order so a strict distance
    // improvement resolves ties by y, then x. Canonical mask order is LL/LR/UR/UL.
    const uint4 cornerBits = uint4(1u, 2u, 8u, 4u);
    float bestDistance = 3.402823466e+38f;
    int2 bestCell = int2(-1, -1);
    [unroll] for (uint corner = 0u; corner < 4u; ++corner) {
        const int2 cell = dual + int2(corner & 1u, corner >> 1u);
        if ((input.component & cornerBits[corner]) == 0u || any(cell < 0) || any(cell >= edge)) {
            continue;
        }

        const float2 offset = fine - (float2(cell) + 0.5f);
        const float distance = dot(offset, offset);
        if (distance < bestDistance) {
            bestDistance = distance;
            bestCell = cell;
        }
    }

    if (bestCell.x < 0) {
        return g_slabFrame.boundaryMaterialId;
    }

    return g_staticCells[uint(bestCell.y * edge + bestCell.x)];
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

[shader("fragment")] float4 fragmentSlab(
    SlabRaster input, uint sampleIndex : SV_SampleIndex,
    uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures, uniform SamplerState.Handle g_sampler)
    : SV_Target {
    const float3 dx = clamp(ddx(input.world) * g_slabMaterial.gradientScaleX, -2048.0, 2048.0);
    const float3 dy = clamp(ddy(input.world) * g_slabMaterial.gradientScaleY, -2048.0, 2048.0);
    const float extent = float(g_slabFrame.E) * g_slabFrame.h;
    const float2 xy = input.world.xy;
    if (xy.x < 0.0f || extent - xy.x < 0.0f || xy.y < 0.0f || extent - xy.y < 0.0f) {
        discard;
    }

    // Standalone depth fixtures may deliberately omit the visual catalog.
    if ((g_slabFrame.flags & kSlabHasPalette) == 0u)
        return float4(0.0, 0.0, 0.0, 1.0);

    const uint word = slabStaticWord(input);
    const uint material = unpackCellMaterial(word);
    const GridVisual visual = g_terrain_visuals[material];
    if (visual.m_material_id != material || material == 0u)
        return float4(0.0, 0.0, 0.0, 1.0);

    const bool orthographic = (g_slabFrame.flags & kSlabOrtho) != 0u;
    const float3 view = surfaceToCamera(input.world, g_slabFrame.eye, g_slabMaterial.cameraForward, orthographic);
    SlabProjectionSample projection;
    float voxelAO = 1.0;
    if (input.wall != 0u) {
        projection = sampleSlabWall(visual, input.world, dx, dy, normalize(input.normal), g_textures, g_sampler);
        voxelAO = 1.0 - 0.45 * (input.aoLevel / 3.0) * (0.35 + 0.65 * saturate(input.world.z / g_slabFrame.T));
    } else {
        const VisibleUvContext context = worldUvContext(xy, dx.xy, dy.xy, visual.m_texture_period_m);
        projection = sampleSlabProjection(visual, context, view, true, orthographic, g_textures, g_sampler);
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

    // One deterministic XY receiver at the actual hit, reused by both lobes.
    CH coefficients = {};
    if ((g_slabFrame.flags & kSlabHasFineCH) != 0u) {
        coefficients = sampleFineCHBilinear(xy / g_slabFrame.h, 0u, int2(input.position.xy), sampleIndex);
    }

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

    const float3 artwork = slabTransmittedArtwork(visual, input, surface.m_normal, g_sampler);
    return float4(lerp(artwork, shaded.rgb, shaded.a), sceneAlpha);
}
