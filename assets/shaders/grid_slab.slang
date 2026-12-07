#include "terrain_numeric.h"
#include "grid_render_tuning.slang"
#include "grid_surface_material.slang"
#include "grid_voxel_ao.slang"
#include "scene_motion.slang"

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
    float4 cameraSpotRaster; // XY: projected centre; Z: inverse visible window width in raster pixels.
};

struct SlabMaterialFrame {
    float3 cameraForward;
    float gradientScaleX;
    float3 ambientIrradiance;
    float gradientScaleY;
    float4 backdropViewport;
    GridRenderTuning tuning;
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
static const uint kSlabApron = 1u << 9u;
static const uint kSlabRearApron = 1u << 10u;
static const float kSlabApronCap = 0.5; // Native-cell units; mirrors the slab draw bounds.
static const float kSlabApronFadeMaximum = 0.25;
static const uint kSlabApronFullOpaque = 1u;
static const uint kSlabApronPreserve = 2u;
static const uint kSlabApronOptical = 3u;

static const uint kSlabHasFineCH = 1u;
static const uint kSlabHasBackdrop = 2u;
static const uint kSlabHasPalette = 4u;
static const uint kSlabOrtho = 8u;
static const uint kSlabHableEligibility = 16u;
static const uint kSlabCameraSpotlight = 32u;
static const uint kSlabMultisampled = 128u;
static const uint kSlabBicubicHrcProbes = 64u;

[shader("vertex")] SlabRaster vertexSlab(SlabInput input) {
    const uint origin = input.originShape.x;
    const uint shape = input.originShape.y;
    const uint local = input.localFlags.x;
    const uint flags = input.localFlags.y;

    const int2 dual = int2(origin & 0xffffu, origin >> 16u) - int2(1, 1);
    const float2 size = float2(shape & 0xffu, (shape >> 8u) & 0xffu);
    const float2 xy32 = float2(local & 0xffu, (local >> 8u) & 0xffu);
    float2 localXY = xy32 * (1.0f / 32.0f) * size;
    if ((flags & kSlabApron) != 0u)
        localXY += (2.0 * localXY - 1.0) * kSlabApronCap;
    const float2 xy = g_slabFrame.h * (float2(dual) + 0.5f + localXY);
    const float z = (flags & kSlabRear) != 0u ? g_slabFrame.T : 0.0f;

    SlabRaster result;
    result.world = float3(xy, z);
    result.position = mul(float4(result.world, 1.0f), g_slabFrame.viewProjection);
    result.wall = flags & (kSlabWall | kSlabPerimeter);
    result.normal = result.wall != 0u ? float3(input.normalXY, 0.0f) : float3(0.0f, 0.0f, -1.0f);
    result.dualOrigin = dual;
    result.shapeCase = ((shape >> 16u) & 0xffu) | (flags & kSlabApron);
    if ((flags & (kSlabApron | kSlabRear)) == (kSlabApron | kSlabRear))
        result.shapeCase |= kSlabRearApron;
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
    uint component;
};

SlabContourSample slabContour(float2 p, uint mask, bool complement) {
    // Layout is math::contourWords(): 16 headers, then the shared point,
    // triangle and chord arrays. Chords have canonical solid on the left.
    const uint first = g_slabContours[mask * 4u + 2u];
    const uint count = g_slabContours[mask * 4u + 3u];
    float best = 3.402823466e+38;
    float2 delta = 0.0;
    float2 normal = 0.0;
    uint component = 0u;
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
            component = (chord >> 16u) & 15u;
        }
    }

    const float distance = sqrt(best);
    const float side = dot(normal, delta) < 0.0 ? -1.0 : 1.0;
    const float sign = complement ? -side : side;
    return {sign * distance, distance > 1.0e-6 ? sign * delta / distance : (complement ? -normal : normal), component};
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
    SlabContourSample best = {-3.402823466e+38, float2(0.0), 0u};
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

    const SlabContourSample seam = {best.score - alternate.score, best.gradient - alternate.gradient, 0u};
    return {winner, slabMaterialWord(words, occupied ^ bestMask, p), 1.0 - slabSeamCoverage(seam, pixelX, pixelY)};
}

// ------------------------------------------------------------------
// front and rear relief aprons
// ------------------------------------------------------------------

uint slabApronShape(int2 dual) {
    uint4 labels;
    [unroll] for (uint corner = 0u; corner < 4u; ++corner)
        labels[corner] = unpackCellMaterial(slabCellWord(dual + kSlabCorners[corner]));

    const uint mask = dot(uint4(labels != 0u), uint4(1u, 2u, 4u, 8u));
    if (mask == 5u && labels.x == labels.z)
        return 16u;
    if (mask == 10u && labels.y == labels.w)
        return 17u;
    return mask;
}

uint slabShapeMask(uint shape) {
    return shape < 16u ? shape : (shape == 16u ? 5u : 10u);
}

SlabContourSample slabShapeContour(float2 p, uint shape) {
    const uint mask = slabShapeMask(shape);
    return slabContour(p, shape < 16u ? mask : 15u ^ mask, shape >= 16u);
}

SlabContourSample slabApronContour(SlabRaster input, bool rear) {
    const float2 fine = input.world.xy / g_slabFrame.h - 0.5;
    const SlabContourSample field = slabShapeContour(fine - float2(input.dualOrigin), input.shapeCase);
    if (abs(field.score) >= kSlabApronCap)
        discard;

    if (rear) {
        // Only a ray that enters the solid can see its rear rim past the wall.
        const float2 ray = (g_slabFrame.flags & kSlabOrtho) != 0u
            ? g_slabMaterial.cameraForward.xy : input.world.xy - g_slabFrame.eye.xy;
        if (dot(ray, field.gradient) <= 0.0)
            discard;
    }

    const int2 destination = int2(floor(fine));
    if (all(destination == input.dualOrigin)) {
        if (field.score > 0.0)
            discard;
    } else {
        const uint shape = slabApronShape(destination);
        if (shape == 15u || (shape != 0u && slabShapeContour(fine - float2(destination), shape).score > 0.0))
            discard;
    }

    // Both sides of a dual seam visit the same candidate set. Only the closest
    // canonical chord's proxy may write; equal distances belong to the
    // earlier dual. Interior fragments need no neighboring probes.
    const float2 local = fine - float2(destination);
    const int2 lower = destination - int2(local <= kSlabApronCap);
    const int2 upper = destination + int2(local >= 1.0 - kSlabApronCap);
    for (int y = lower.y; y <= upper.y; ++y) {
        for (int x = lower.x; x <= upper.x; ++x) {
            const int2 other = int2(x, y);
            if (all(other == input.dualOrigin))
                continue;

            const uint shape = slabApronShape(other);
            if (shape == 0u || shape == 15u)
                continue;

            const float distance = abs(slabShapeContour(fine - float2(other), shape).score);
            const bool earlier = y < input.dualOrigin.y || (y == input.dualOrigin.y && x < input.dualOrigin.x);
            if (distance < abs(field.score) || (distance == abs(field.score) && earlier))
                discard;
        }
    }
    return field;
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
    return voxelCornerOcclusion(0.0, sides, corners);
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

    const uint mask = slabShapeMask(input.shapeCase);
    const float2 fine = input.world.xy / g_slabFrame.h;
    const float2 p = fine - (float2(input.dualOrigin) + 0.5);
    const SlabContourSample field = slabShapeContour(p, input.shapeCase);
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
    const float localLevel = voxelOcclusionAt(levels, uv);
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
            const float2 offset = terrainReliefOffsetUV(
                visual, sample.arh.b, g_slabFrame.h, view, orthographic, g_slabMaterial.tuning.m_relief_depth);
            patches.uv0 += offset;
            patches.uv1 += offset;
            patches.uv2 += offset;
        }
    }

    sample.base = visibleBaseColor(
        visual, patches, repeatTexture, context.m_gradient_x, context.m_gradient_y, textures, sampler);
    // Boost relief on opaque terrain. Optical maps keep the authored normal
    // strength because the same normal steers transmitted artwork.
    if ((visual.m_surface_flags & kSurfaceOpticalBlend) == 0u)
        visual.m_normal_scale *= 2.5;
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

SlabProjectionSample sampleSlabFront(
    GridVisual visual, SlabRaster input, float3 view, bool orthographic, float3 dx, float3 dy,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures, SamplerState.Handle sampler) {
    const VisibleUvContext context = worldUvContext(input.world.xy, dx.xy, dy.xy, visual.m_texture_period_m);
    SlabProjectionSample projection = sampleSlabProjection(visual, context, view, true, orthographic, textures, sampler);

    // Front U=+X, V=-Y, N=-Z. Texture v increases toward +Y, so
    // negate that tangent component before applying the V basis.
    const float3 tangent = projection.tangentNormal * float3(1.0, -1.0, 1.0);
    projection.tangentNormal = tangent * float3(1.0, -1.0, -1.0);
    return projection;
}

CH slabLighting(SlabRaster input, uint sampleIndex) {
    CH coefficients = {};
    if ((g_slabFrame.flags & kSlabHasFineCH) != 0u)
        coefficients = sampleSlabFineCH(input.world.xy / g_slabFrame.h,
            (g_slabFrame.flags & kSlabBicubicHrcProbes) != 0u, int2(input.position.xy), sampleIndex);
    return coefficients;
}

float3 slabRefractedArtwork(
    GridVisual visual, SlabRaster input, float3 normal, float3 geometricNormal, float3 view, float opacity,
    SamplerState.Handle sampler,
    uint rasterSample) {
    if ((g_slabFrame.flags & kSlabHasBackdrop) == 0u)
        return float3(0.0);

    const float4 viewport = g_slabMaterial.backdropViewport;
    float2 offset = float2(0.0);
    const float refraction = g_slabMaterial.tuning.m_refraction_strength * opticalInterfaceWeight(opacity);
    if (refraction > 0.0 && visual.m_ior > 1.0 && visual.m_refraction_depth_m > 0.0) {
        const float rayLength = visual.m_refraction_depth_m / max(abs(dot(geometricNormal, view)), 0.25);
        const float3 displacement = opticalRayDisplacement(
            normal, geometricNormal, view, rayLength, visual.m_ior, refraction);
        const float4 start = mul(float4(input.world, 1.0), g_slabFrame.viewProjection);
        const float4 shifted = mul(float4(input.world + displacement, 1.0), g_slabFrame.viewProjection);
        if (start.w > 1.0e-6 && shifted.w > 1.0e-6) {
            offset = (shifted.xy / shifted.w - start.xy / start.w) * float2(0.5, -0.5) * viewport.zw;
            offset = limitArtworkRefraction(offset, kOpticalRefractionLimit);
        }
    }

    return sampleOpticalBackdrop(
        g_backdrop, sampler, input.position.xy - viewport.xy, viewport.zw, offset, visual.m_ior,
        g_slabMaterial.tuning.m_dispersion_strength, rasterSample, (g_slabFrame.flags & kSlabMultisampled) != 0u);
}

float4 ineligibleSlabApron(float4 layer) {
    // Keep an ineligible alpha below one even after an RGBA16F store. The
    // premultiplied colour and destination weight must use the same opacity.
    const float maxIneligible = 0.99951171875; // Largest binary16 below one.
    return (g_slabFrame.flags & kSlabHableEligibility) != 0u && layer.a > maxIneligible
        ? layer * (maxIneligible / layer.a) : layer;
}

// RGBA16F stores these codes exactly. Eligibility, optical provenance and
// registration are properties of the surviving colour, not an ordering of tags.
struct SlabHistoryTag {
    bool eligible;
    bool optical;
    bool registered;
};

SlabHistoryTag decodeSlabHistoryTag(float tag) {
    return {tag == 1.0 || tag == 3.0, tag == 2.0 || tag == 3.0, tag == 3.0};
}

float combineSlabHistoryTags(float firstTag, float secondTag, bool sameMapping) {
    const SlabHistoryTag first = decodeSlabHistoryTag(firstTag);
    const SlabHistoryTag second = decodeSlabHistoryTag(secondTag);
    const bool eligible = first.eligible && second.eligible;
    if (!first.optical && !second.optical)
        return eligible ? 1.0 : 0.0;

    // Both sides have nonzero RGB weight here. A registered optical source
    // cannot certify unrelated opaque colour or a different optical mapping.
    return eligible && first.registered && second.registered && sameMapping ? 3.0 : 2.0;
}

float4 shadeSlabMaterial(
    SlabRaster input, uint word, CH coefficients, float3 dx, float3 dy, float voxelAO,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures, SamplerState.Handle sampler, bool apron,
    uint rasterSample, out bool opticalContribution) {
    opticalContribution = false;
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
        projection = sampleSlabFront(visual, input, view, orthographic, dx, dy, textures, sampler);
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
    VisibleProbeReflection reflected;
    float4 shaded = categoricalSurfaceResponse(
        visual, material, word, view, coefficients, surface, false, roughness, 1.0, irradiance, projection.arh.a,
        reflected);

    CameraSpotResponse spot = {};
    if ((g_slabFrame.flags & kSlabCameraSpotlight) != 0u && shaded.a > 0.0) {
        const float4 beam_raster = g_slabFrame.cameraSpotRaster;
        const float beam = cameraSpotBeam(
            (input.position.xy - beam_raster.xy) * beam_raster.z, g_slabMaterial.tuning);
        spot = cameraSpotResponse(
            beam, surface.m_normal, view, surface.m_base.rgb, visual.m_metallic, roughness, visual.m_ior);
    }

    // The scene alpha lane carries Hable eligibility independently of the
    // optical opacity used to compose RGB. Standalone draws still write one.
    const bool optical = (visual.m_surface_flags & kSurfaceOpticalBlend) != 0u;
    const bool writeEligibility = (g_slabFrame.flags & kSlabHableEligibility) != 0u;
    const float sceneAlpha = writeEligibility && optical ? 2.0 : 1.0;
    if (!optical || shaded.a >= 1.0) {
        shaded.rgb += spot.diffuse + spot.specular;
        if (apron) {
            opticalContribution = optical && shaded.a > 0.0;
            return optical ? ineligibleSlabApron(shaded) : shaded;
        }
        return float4(shaded.rgb, sceneAlpha);
    }

    // Measure against the slab face, not the textured micro-normal. Limit the
    // grazing path to twice the authored depth and leave refraction unchanged.
    const float3 geometricNormal = normalize(input.normal);
    const float path = visual.m_refraction_depth_m / max(abs(dot(geometricNormal, view)), 0.5);
    const VisibleOpticalVolume volume =
        visibleOpticalVolume(visual, path, coefficients, geometricNormal, g_slabMaterial.tuning.m_subsurface_strength);
    const float3 body = max(0.0, shaded.rgb - reflected.radiance) + spot.diffuse;
    if (apron) {
        opticalContribution = shaded.a > 0.0;
        shaded.rgb = premultipliedOpticalColor(body, shaded.a, reflected, spot.specular, volume);
        return ineligibleSlabApron(shaded);
    }

    const float3 artwork = slabRefractedArtwork(
        visual, input, surface.m_normal, geometricNormal, view, shaded.a, sampler, rasterSample);
    return float4(composeOpticalBackdrop(artwork, body, shaded.a, reflected, spot.specular, volume), sceneAlpha);
}

float4 shadeSlabMaterials(
    SlabRaster input, SlabMaterialMix materials, CH coefficients, float3 dx, float3 dy, float voxelAO,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures, SamplerState.Handle sampler, bool apron,
    uint rasterSample, out bool opticalContribution) {
    if (materials.secondCoverage >= 1.0)
        return shadeSlabMaterial(
            input, materials.second, coefficients, dx, dy, voxelAO, textures, sampler, apron, rasterSample,
            opticalContribution);

    const float4 first = shadeSlabMaterial(
        input, materials.first, coefficients, dx, dy, voxelAO, textures, sampler, apron, rasterSample,
        opticalContribution);
    if (materials.secondCoverage <= 0.0)
        return first;

    bool secondOptical;
    const float4 second = shadeSlabMaterial(
        input, materials.second, coefficients, dx, dy, voxelAO, textures, sampler, apron, rasterSample, secondOptical);
    if (apron) {
        opticalContribution = opticalContribution || secondOptical;
        const float4 layer = lerp(first, second, materials.secondCoverage);
        return opticalContribution ? ineligibleSlabApron(layer) : layer;
    }

    // The full replacements above have already removed the zero-weight side.
    // Matching material IDs use the same authored mapping at this raster hit.
    const bool sameMapping = unpackCellMaterial(materials.first) == unpackCellMaterial(materials.second);
    return float4(
        lerp(first.rgb, second.rgb, materials.secondCoverage), combineSlabHistoryTags(first.a, second.a, sameMapping));
}

float slabApronOffset(
    uint word, float2 chord, float2 dx, float2 dy,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures, SamplerState.Handle sampler) {
    const uint material = unpackCellMaterial(word);
    const GridVisual visual = g_terrain_visuals[material];
    if (material == 0u || visual.m_material_id != material || visual.m_height_scale_m <= 0.0)
        return 0.0;

    const VisibleUvContext context = worldUvContext(chord, dx, dy, visual.m_texture_period_m);
    const TexturePatches patches = visibleTexturePatches(visual, context.m_unwrapped);
    const bool repeated = (visual.m_surface_flags & kSurfaceTextureRepeat) != 0u;
    const float height = sampleTerrainArh(visual.m_surface_texture_index, patches, repeated, context, textures, sampler).b;
    return (g_slabMaterial.tuning.m_rim_reach * saturate(height)) * visual.m_height_scale_m / g_slabFrame.h;
}

bool slabApronHasOpticalOpacity(
    uint word, SlabRaster input, float3 dx, float3 dy,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures, SamplerState.Handle sampler) {
    const uint material = unpackCellMaterial(word);
    const GridVisual visual = g_terrain_visuals[material];
    if (material == 0u || visual.m_material_id != material || (visual.m_surface_flags & kSurfaceOpticalBlend) == 0u)
        return false;

    // terrainReliefOffsetUV is zero for optical materials. Use the same
    // front-face albedo patches without evaluating the other texture lanes.
    const VisibleUvContext context = worldUvContext(input.world.xy, dx.xy, dy.xy, visual.m_texture_period_m);
    const TexturePatches patches = visibleTexturePatches(visual, context.m_unwrapped);
    const bool repeated = (visual.m_surface_flags & kSurfaceTextureRepeat) != 0u;
    VisibleSurfaceSample surface = {};
    surface.m_base = visibleBaseColor(
        visual, patches, repeated, context.m_gradient_x, context.m_gradient_y, textures, sampler);
    surface.m_tint_alpha = float(visual.m_color_rgba & 255u) / 255.0;
    return visibleSurfaceAlpha(visual, surface) > 0.0;
}

float4 shadeSlabApron(
    SlabRaster input, uint sampleIndex, float3 dx, float3 dy, float2 pixelX, float2 pixelY,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures, SamplerState.Handle sampler, uint apronPass) {
    const bool rear = (input.shapeCase & kSlabRearApron) != 0u;
    input.shapeCase &= 255u;
    const SlabContourSample field = slabApronContour(input, rear);
    input.component = input.shapeCase < 16u ? field.component : slabShapeMask(input.shapeCase);

    // Sample height on the fixed chord and continue the canonical material
    // AA into the air. In a disconnected saddle the owning chord supplies
    // its lobe's material, just as on the adjacent canonical front.
    SlabRaster chord = input;
    chord.world.xy -= (field.score * g_slabFrame.h) * field.gradient;
    const SlabMaterialMix materials = slabMaterials(chord, pixelX, pixelY);
    float offset = 0.0;
    if (materials.secondCoverage < 1.0) {
        offset = (1.0 - materials.secondCoverage) *
            slabApronOffset(materials.first, chord.world.xy, dx.xy, dy.xy, textures, sampler);
    }
    if (materials.secondCoverage > 0.0) {
        offset += materials.secondCoverage *
            slabApronOffset(materials.second, chord.world.xy, dx.xy, dy.xy, textures, sampler);
    }

    offset = min(offset, kSlabApronCap);
    const float distance = abs(field.score);
    const float insideCutoff = offset - distance;
    if (insideCutoff <= 0.0)
        discard;

    // Restrict blending to the outer raster footprint so even bright artwork
    // does not show through the bulk of a chip.
    const float footprint = abs(dot(field.gradient, pixelX)) + abs(dot(field.gradient, pixelY));
    const float fade = min(offset, min(kSlabApronFadeMaximum, footprint));
    const bool fullCoverage = insideCutoff >= fade;
    const float coverage = fullCoverage ? 1.0 : smoothstep(0.0, fade, insideCutoff);
    if (coverage <= 0.0)
        discard;

    // Reject the other opaque-apron draws before evaluating material shading.
    // The preserve draw only needs the albedo alpha to reject an
    // optical contribution. Leave lighting and the optical response to its writer.
    if (apronPass != 0u) {
        const bool mayBeOptical =
            (materials.secondCoverage < 1.0 &&
                (g_terrain_visuals[unpackCellMaterial(materials.first)].m_surface_flags & kSurfaceOpticalBlend) != 0u) ||
            (materials.secondCoverage > 0.0 &&
                (g_terrain_visuals[unpackCellMaterial(materials.second)].m_surface_flags & kSurfaceOpticalBlend) != 0u);
        if (apronPass == kSlabApronFullOpaque && (!fullCoverage || mayBeOptical))
            discard;
        if (apronPass == kSlabApronPreserve && fullCoverage && !mayBeOptical)
            discard;
        if (apronPass == kSlabApronOptical && !mayBeOptical)
            discard;
        if (apronPass == kSlabApronPreserve && mayBeOptical &&
            ((materials.secondCoverage < 1.0 && slabApronHasOpticalOpacity(materials.first, input, dx, dy, textures, sampler)) ||
             (materials.secondCoverage > 0.0 && slabApronHasOpticalOpacity(materials.second, input, dx, dy, textures, sampler))))
            discard;
    }

    bool opticalContribution;
    const CH coefficients = slabLighting(input, sampleIndex);
    const float4 layer = coverage * shadeSlabMaterials(
        input, materials, coefficients, dx, dy, slabAmbientOcclusion(input), textures, sampler, true,
        0u, opticalContribution);
    if (apronPass == kSlabApronOptical && !opticalContribution)
        discard;

    // The blend unit composites against the live colour of this depth-tested
    // sample, which can include actors. Keep geometric coverage in source
    // alpha; the selected draw controls the stored eligibility independently.
    return opticalContribution && !fullCoverage ? ineligibleSlabApron(layer) : layer;
}

float4 shadeSlab(
    SlabRaster input, uint sampleIndex, StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures,
    SamplerState.Handle g_sampler, uint g_slabApronPass) {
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

    const float2 px = pixelX.xy / g_slabFrame.h;
    const float2 py = pixelY.xy / g_slabFrame.h;
    if ((input.shapeCase & kSlabApron) != 0u)
        return shadeSlabApron(input, sampleIndex, dx, dy, px, py, g_textures, g_sampler, g_slabApronPass);

    // Both sides of the seam receive lighting at the same raster hit.
    const CH coefficients = slabLighting(input, sampleIndex);
    const SlabMaterialMix materials = slabMaterials(input, px, py);
    bool unusedOpticalContribution;
    return shadeSlabMaterials(
        input, materials, coefficients, dx, dy, slabAmbientOcclusion(input), g_textures, g_sampler, false,
        sampleIndex, unusedOpticalContribution);
}

[shader("fragment")] float4 fragmentSlab(
    SlabRaster input, uint sampleIndex : SV_SampleIndex,
    uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures, uniform SamplerState.Handle g_sampler,
    uniform uint g_slabApronPass) : SV_Target {
    return shadeSlab(input, sampleIndex, g_textures, g_sampler, g_slabApronPass);
}

struct SlabMotionOutput {
    float4 color : SV_Target0;
    float4 motion : SV_Target1;
};

[shader("fragment")] SlabMotionOutput fragmentSlabMotion(
    SlabRaster input, uint sampleIndex : SV_SampleIndex,
    uniform StructuredBuffer<DescriptorHandle<Texture2D<float4>>> g_textures, uniform SamplerState.Handle g_sampler,
    uniform uint g_slabApronPass) {
    const float4 color = shadeSlab(input, sampleIndex, g_textures, g_sampler, g_slabApronPass);
    float4 motion = float4(0.0);
    if ((input.shapeCase & kSlabApron) != 0u) {
        if (!(color.a > 0.0)) { discard; }
        if (g_slabApronPass != kSlabApronFullOpaque) {
            motion.w = packSceneMotionOverlay(input.world.z - g_slabFrame.eye.z, color.a);
        }
    }

    return {color, motion};
}
