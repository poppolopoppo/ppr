#ifndef PPR_GRID_SURFACE_MATERIAL_SLANG
#define PPR_GRID_SURFACE_MATERIAL_SLANG

#include "world_lighting_codec.slang"
#include "grid_visual.slang"

// ------------------------------------------------------------------
// material palette and particle form
// ------------------------------------------------------------------

// The particle form of one palette row. A dug terrain material keeps its opaque
// terrain row and publishes this translucent substitute; a particle-
// representation material carries no form flag because its base row already is
// its particle form. The substitution happens once at every particle entry so
// class admission, sampling, opacity and the response all read one record.
GridVisual particleRoleVisual(GridVisual visual) {
    if ((visual.m_surface_flags & kSurfaceParticleForm) == 0u)
        return visual;

    // The authored particle opacity replaces the palette tint alpha, never
    // multiplies it: a dug terrain tint is authored for its opaque form.
    const uint alpha = uint(round(saturate(visual.m_particle_opacity) * 255.0));
    visual.m_color_rgba = (visual.m_color_rgba & 0xffffff00u) | alpha;
    visual.m_surface_flags |= kSurfaceOpticalBlend;
    visual.m_sigma_r_per_m = visual.m_particle_sigma_r_per_m;
    visual.m_sigma_g_per_m = visual.m_particle_sigma_g_per_m;
    visual.m_sigma_b_per_m = visual.m_particle_sigma_b_per_m;
    return visual;
}

// ------------------------------------------------------------------
// particle texture frame and tint
// ------------------------------------------------------------------

// The row's palette tint in the linear r/g/b byte order the packer used, with
// no sRGB decode: the particle response multiplies this by the lighting/cue term
// and never by the palette alpha (that supplies the material opacity separately).
// Deliberately not `diagnosticTint`, whose authored-sRGB decode and coverage
// scale belong to the terrain path.
float3 particleTint(uint rgba) {
    return float3(float((rgba >> 24u) & 255u), float((rgba >> 16u) & 255u), float((rgba >> 8u) & 255u)) / 255.0;
}

// The row's fourth word is the seed derived at pack time from the existing stable
// 64-bit metadata id (grid_particle_prepare.slang). It is not a palette copy and
// not a per-frame token, so a checkpoint/replay that restores the same ids
// recreates the same offsets with no saved seed state.
//
// The two 16-bit halves plus a half step are the particle's constant offset in
// texture periods. Every value is exactly representable in binary32, and the
// hash bits are portable, so the offset itself is bit-identical on both backends.
float2 particleUvOffset(uint seed) {
    return (float2(float(seed & 0xffffu), float(seed >> 16u)) + 0.5) / 65536.0;
}

// The particle-attached texture coordinate and its unwrapped gradients: a frame
// translated with the particle centre p, aligned to world XY and never rotated or
// stretched by the conic.
//
//   uv_unwrapped = offset(seed) + (x - p) / texture_period_m
//   uv_dx, uv_dy = d(x - p)/d(raster) / texture_period_m
//
// The offset is a pure translation: it leaves every gradient untouched (a
// constant has zero derivative) and is applied before the sampler's own
// wrap/patch derivation, so a repeating material still samples
// frac(uv_unwrapped) through SampleGrad with these unwrapped gradients and a
// stochastic material still feeds texturePatches(uv_unwrapped) without a prior
// frac. At x == p the sample is the seed offset itself, so the patch is anchored
// to the particle rather than to the viewport or the world origin.
float2 particleUvUnwrapped(uint seed, float2 local_metres, float period) {
    return particleUvOffset(seed) + local_metres / period;
}

// Explicit solid authoring wins. Moving materials with no phase bits also
// use the solid metric and response.
bool particleMaterialLiquid(GridVisual visual) {
    bool liquid = (visual.m_surface_flags & kSurfaceParticleLiquid) != 0u;
    bool solid = (visual.m_surface_flags & kSurfaceParticleSolid) != 0u;
    return liquid && !solid;
}

// ------------------------------------------------------------------
// visible lighting resources
// ------------------------------------------------------------------

// DC/AC and source rows come from world lighting. GridPass owns the BRDF table.
Texture2D<float4> g_fine_ch_dc;
StructuredBuffer<PackedDisplayCHAC> g_fine_ch_ac;

#include "world_lighting_ch.slang"
#include "thermal_emission.slang"
#include "world_lighting_material.slang"

StructuredBuffer<SourceMaterial> g_source_materials;

Texture2D<float2> g_brdf_lut;
SamplerState g_brdf_sampler;

// ------------------------------------------------------------------
// authored tint
// ------------------------------------------------------------------

float4 diagnosticTint(uint rgba, float coverage) {
    float4 tint = float4((rgba >> 24u) & 255u, (rgba >> 16u) & 255u, (rgba >> 8u) & 255u, rgba & 255u) / 255.0;
    tint.rgb = select(tint.rgb <= 0.04045, tint.rgb / 12.92, pow((tint.rgb + 0.055) / 1.055, float3(2.4)));

    // The normalized RGB endpoint is exactly1. Shader pow approximation can
    // otherwise exceed it and violate the admitted material reflectance domain.
    tint.rgb = select(
        uint3((rgba >> 24u) & 255u, (rgba >> 16u) & 255u, (rgba >> 8u) & 255u) == 255u, float3(1.0), tint.rgb);
    return float4(tint.rgb, tint.a * coverage);
}

// ------------------------------------------------------------------
// three-patch texture sampling
// ------------------------------------------------------------------

struct TexturePatches {
    float2 uv0;
    float2 uv1;
    float2 uv2;
    float3 weights;
};

float2 patchTranslation(int2 vertex) {
    uint2 bounded = uint2(vertex) & 0xffffu;
    uint value = bounded.x * 0x9e3779b9u ^ bounded.y * 0x85ebca6bu;
    value ^= value >> 16u;
    value *= 0x7feb352du;
    value ^= value >> 15u;
    value *= 0x846ca68bu;
    value ^= value >> 16u;
    return float2(value & 0xffffu, value >> 16u) / 65536.0;
}

TexturePatches texturePatches(float2 uv) {
    // Equilateral triangular lattice: neighboring triangles share translated
    // patches and barycentric weights vanish continuously at their edges.
    // Half-scale arithmetic cannot overflow for admitted nonnegative world UVs.
    // Wrap the hash lattice before integer conversion; modulo vertex hashing
    // keeps shared triangles continuous at that bounded domain's seam.
    float2 half_lattice = float2(uv.x * 0.5 - uv.y * 0.288675135, uv.y * 0.577350269);
    float2 lattice = fmod(half_lattice, 32768.0) * 2.0;
    int2 cell = int2(floor(lattice));
    float2 fraction = frac(lattice);
    int2 vertices[3];
    TexturePatches patches;
    if (fraction.x + fraction.y <= 1.0) {
        vertices[0] = cell;
        vertices[1] = cell + int2(1, 0);
        vertices[2] = cell + int2(0, 1);
        patches.weights = float3(1.0 - fraction.x - fraction.y, fraction.x, fraction.y);
    } else {
        vertices[0] = cell + int2(1, 1);
        vertices[1] = cell + int2(0, 1);
        vertices[2] = cell + int2(1, 0);
        patches.weights = float3(fraction.x + fraction.y - 1.0, 1.0 - fraction.x, 1.0 - fraction.y);
    }
    // Translation only preserves authored strata direction and the normal frame.
    float2 repeat_uv = frac(uv);
    patches.uv0 = repeat_uv + patchTranslation(vertices[0]);
    patches.uv1 = repeat_uv + patchTranslation(vertices[1]);
    patches.uv2 = repeat_uv + patchTranslation(vertices[2]);
    return patches;
}

float3 decodePatchNormal(float3 value) {
    float3 decoded = value * 2.0 - 1.0;
    decoded.xy = select(abs(decoded.xy) <= (1.0 / 255.0 + 1.0e-6), float2(0.0), decoded.xy);
    return decoded;
}

float3 decodeOctNormal(float2 value) {
    if (all(abs(value - (128.0 / 255.0)) <= (0.5 / 255.0))) {
        return float3(0.0, 0.0, 1.0);
    }

    float2 p = 2.0 * value - 1.0;
    float l1 = abs(p.x) + abs(p.y);
    p /= max(1.0, l1);
    float z = max(0.0, 1.0 - abs(p.x) - abs(p.y));
    return normalize(float3(p, z));
}

float3 decodeStoredNormal(GridVisual visual, float3 value) {
    return (visual.m_surface_flags & kSurfaceOctNormal) != 0u ? decodeOctNormal(value.xy) : decodePatchNormal(value);
}

bool usablePatchBlend(GridVisual visual, float3 normal) {
    // The octahedral diamond includes tangent directions (z = 0).
    bool front = normal.z > 0.0 || (normal.z == 0.0 && (visual.m_surface_flags & kSurfaceOctNormal) != 0u);
    return front && all(isfinite(normal)) && dot(normal, normal) > 1.0e-8;
}

// ------------------------------------------------------------------
// fine circular-harmonic reconstruction
// ------------------------------------------------------------------

// Decode the seven stored coefficients at each tap of the 4x4 cubic B-spline
// footprint, then interpolate at the continuous shading location before any
// directional evaluation, or decode one stratified joint probe draw when the
// archived pilot is enabled and the frame word carries usable history. Every
// nonzero 2D weight applies to the DC and signed AC decoded from the same address,
// so both are reconstructed at one effective position; the stochastic draw decodes
// one address and returns it unweighted because the draw already selected it with
// probability equal to its spline weight. The weights are formed before the
// addresses clamp, so a footprint that leaves the field duplicates its edge
// address and keeps its mass. A probe block that contains a sink cell is still a
// published field sample here: terrain does not reject a neighbouring tap, so the
// ramp stays continuous across a light-tight block.
//
// Probe exclusion is background-only; terrain uses the published CH field.
CH sampleFineCH(float2 world_cell_position, uint sampling, int2 raster_pixel, uint raster_sample) {
    if (kChStochasticProbeDrawEnabled != 0u) {
        int2 stochastic;
        if (chStochasticProbeAddress(world_cell_position, sampling, raster_pixel, raster_sample, stochastic)) {
            return loadDisplayCH(g_fine_ch_dc, g_fine_ch_ac, stochastic);
        }
    }

    const ChSplineAxis axis_x = chSplineAxis(world_cell_position.x);
    const ChSplineAxis axis_y = chSplineAxis(world_cell_position.y);
    const int2 last = int2(int(kFineCHEdge) - 1);
    CH result;
    for (uint coefficient = 0u; coefficient < 9u; ++coefficient) {
        result.m_coefficients[coefficient] = float3(0.0);
    }

    for (uint tap_y = 0u; tap_y < 4u; ++tap_y) {
        for (uint tap_x = 0u; tap_x < 4u; ++tap_x) {
            const float weight = axis_x.m_weights[tap_x] * axis_y.m_weights[tap_y];
            if (weight <= 0.0)
                continue;

            const int2 index = clamp(
                int2(axis_x.m_base - 1 + int(tap_x), axis_y.m_base - 1 + int(tap_y)), int2(0), last);
            const CH decoded = loadDisplayCH(g_fine_ch_dc, g_fine_ch_ac, index);
            for (uint coefficient = 0u; coefficient < 7u; ++coefficient) {
                result.m_coefficients[coefficient] += decoded.m_coefficients[coefficient] * weight;
            }
        }
    }

    return result;
}

// The fallback slab mode reconstructs fine CH bilinearly.
// Hardware filters DC with the existing linear clamp sampler; signed AC keeps
// explicit weights formed before address clamping over the same four taps.
// Sink-containing blocks remain ordinary published samples.
CH sampleFineCHBilinear(float2 world_cell_position, uint sampling, int2 raster_pixel, uint raster_sample) {
    if (kChStochasticProbeDrawEnabled != 0u) {
        int2 stochastic;
        if (chStochasticProbeAddress(world_cell_position, sampling, raster_pixel, raster_sample, stochastic)) {
            return loadDisplayCH(g_fine_ch_dc, g_fine_ch_ac, stochastic);
        }
    }

    const float2 probe = world_cell_position * 0.5 - 0.5;
    const int2 base = int2(floor(probe));
    const float2 fraction = probe - float2(base);
    const int2 last = int2(int(kFineCHEdge) - 1);
    CH result;
    for (uint coefficient = 0u; coefficient < 9u; ++coefficient) {
        result.m_coefficients[coefficient] = float3(0.0);
    }

    const float2 uv = world_cell_position / float(2 * kFineCHEdge);
    result.m_coefficients[0] = g_fine_ch_dc.SampleLevel(g_brdf_sampler, uv, 0.0).rgb;

    for (uint tap_y = 0u; tap_y < 2u; ++tap_y) {
        for (uint tap_x = 0u; tap_x < 2u; ++tap_x) {
            const float weight = (tap_x == 0u ? 1.0 - fraction.x : fraction.x) *
                                 (tap_y == 0u ? 1.0 - fraction.y : fraction.y);
            if (weight <= 0.0)
                continue;

            const int2 index = clamp(base + int2(int(tap_x), int(tap_y)), int2(0), last);
            const CH decoded = unpackDisplayCH(float3(0.0), g_fine_ch_ac[index.y * int(kFineCHEdge) + index.x]);
            for (uint coefficient = 1u; coefficient < 7u; ++coefficient) {
                result.m_coefficients[coefficient] += decoded.m_coefficients[coefficient] * weight;
            }
        }
    }

    return result;
}

CH sampleSlabFineCH(float2 world_cell_position, bool bicubic, int2 raster_pixel, uint raster_sample) {
    [branch]
    if (!bicubic)
        return sampleFineCHBilinear(world_cell_position, 0u, raster_pixel, raster_sample);

    const ChSplineAxis x = chSplineAxis(world_cell_position.x);
    const ChSplineAxis y = chSplineAxis(world_cell_position.y);
    const int last = int(kFineCHEdge) - 1;
    const int4 offsets = int4(-1, 0, 1, 2);
    const int4 columns = clamp(x.m_base + offsets, 0, last);
    const int4 rows = clamp(y.m_base + offsets, 0, last) * int(kFineCHEdge);

    CH result = {};
    result.m_coefficients[0] = chSampleSplineDC(g_fine_ch_dc, g_brdf_sampler, x, y);

    // Signed AC bytes have a scale per probe and cannot be filtered by the
    // sampler. Fold the spline weight into that scale before decoding RGB.
    for (uint j = 0u; j < 4u; ++j) {
        for (uint i = 0u; i < 4u; ++i) {
            const PackedDisplayCHAC packed = g_fine_ch_ac[rows[j] + columns[i]];
            const float step = asfloat(packed.m_words[4] & 0xffff0000u) * (x.m_weights[i] * y.m_weights[j]);
            [unroll]
            for (uint coefficient = 0u; coefficient < 6u; ++coefficient) {
                const uint base = coefficient * 3u;
                result.m_coefficients[coefficient + 1u] += float3(
                    decodeDisplayCHAC(packed, base, step),
                    decodeDisplayCHAC(packed, base + 1u, step),
                    decodeDisplayCHAC(packed, base + 2u, step));
            }
        }
    }

    return result;
}

// ------------------------------------------------------------------
// camera and surface sampling
// ------------------------------------------------------------------

// The pass supplies the actual world-space hit, including depth. Shared material
// code never imports a tile/slab frame or silently projects the receiver to z=0.
float3 surfaceToCamera(float3 hit, float3 camera_origin, float3 camera_forward, bool orthographic) {
    return normalize(orthographic ? -camera_forward : camera_origin - hit);
}

// Raw weighted texture albedo before tint and filtered-mean normalization.
float4 sampleVisibleAlbedo(
    GridVisual visual, TexturePatches patches, bool repeat_texture, float2 uv_gradient_x, float2 uv_gradient_y,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures, SamplerState.Handle sampler) {
    float4 a0 =
        nonuniform(textures[visual.m_texture_index]).SampleGrad(sampler, patches.uv0, uv_gradient_x, uv_gradient_y);
    float4 a1 = float4(0.0), a2 = float4(0.0);
    if (!repeat_texture) {
        a1 =
            nonuniform(textures[visual.m_texture_index]).SampleGrad(sampler, patches.uv1, uv_gradient_x, uv_gradient_y);
        a2 =
            nonuniform(textures[visual.m_texture_index]).SampleGrad(sampler, patches.uv2, uv_gradient_x, uv_gradient_y);
    }

    return a0 * patches.weights.x + a1 * patches.weights.y + a2 * patches.weights.z;
}

// The approved filtered-mean variance normalization for stochastic (non-repeat)
// materials; alpha keeps ordinary barycentric blending. Kept separate from the
// tint so the direct gas path can reuse it without adopting the terrain tint's
// authored-sRGB decode.
float4 albedoVarianceNormalized(GridVisual visual, float4 albedo, float3 weights, bool repeat_texture) {
    if (!repeat_texture) {
        float3 mean = float3(visual.m_filtered_mean_r, visual.m_filtered_mean_g, visual.m_filtered_mean_b);
        albedo.rgb = saturate(mean + (albedo.rgb - mean) * rsqrt(dot(weights, weights)));
    }

    return albedo;
}

// Linear tint times the visible albedo.
float4 normalizeVisibleAlbedo(GridVisual visual, float4 albedo, float3 weights, bool repeat_texture) {
    float4 tint = diagnosticTint(visual.m_color_rgba, 1.0);
    float4 normalized = albedoVarianceNormalized(visual, albedo, weights, repeat_texture);
    return float4(tint.rgb * normalized.rgb, normalized.a);
}

float4 visibleBaseColor(
    GridVisual visual, TexturePatches patches, bool repeat_texture, float2 uv_gradient_x, float2 uv_gradient_y,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures, SamplerState.Handle sampler) {
    float4 albedo = sampleVisibleAlbedo(
        visual, patches, repeat_texture, uv_gradient_x, uv_gradient_y, textures, sampler);
    return normalizeVisibleAlbedo(visual, albedo, patches.weights, repeat_texture);
}

// Authored normal-map decode, orientation and scale in the same world XY basis
// as the CH field.
float3 sampleVisibleNormal(
    GridVisual visual, TexturePatches patches, bool repeat_texture, float2 uv_gradient_x, float2 uv_gradient_y,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures, SamplerState.Handle sampler) {
    float3 normal = float3(0.0, 0.0, 1.0);
    if (visual.m_normal_texture_index == 0xffffffffu || visual.m_normal_scale == 0.0)
        return normal;

    float3 n0 = decodeStoredNormal(
        visual, nonuniform(textures[visual.m_normal_texture_index])
                    .SampleGrad(sampler, patches.uv0, uv_gradient_x, uv_gradient_y)
                    .xyz);
    float3 n1 = float3(0.0), n2 = float3(0.0);
    if (!repeat_texture) {
        n1 = decodeStoredNormal(
            visual, nonuniform(textures[visual.m_normal_texture_index])
                        .SampleGrad(sampler, patches.uv1, uv_gradient_x, uv_gradient_y)
                        .xyz);
        n2 = decodeStoredNormal(
            visual, nonuniform(textures[visual.m_normal_texture_index])
                        .SampleGrad(sampler, patches.uv2, uv_gradient_x, uv_gradient_y)
                        .xyz);
    }

    float3 decoded = n0 * patches.weights.x + n1 * patches.weights.y + n2 * patches.weights.z;
    decoded.xy *= visual.m_normal_scale;
    if (usablePatchBlend(visual, decoded)) {
        normal = normalize(decoded);
    }

    return normal;
}

// Occupancy is opaque classification, not brightness or a nonzero material ID:
// material zero is empty, a non-emissive receive-only (optical blend) surface is
// transparent, and every other resolved material is opaque regardless of its
// emission. This mirrors the shared source classification without reusing the
// codec's identically named mirror struct.
bool categoricalCellOccupied(uint resolved, GridVisual visual) {
    if ((resolved & 0xffffu) == 0u)
        return false;
    // Emitted radiance, not the strength alone, decides emission eligibility: a
    // blend cell with a nonzero strength and black emissive colour emits nothing.
    bool emits = max(max(visual.m_emissive_rgb.r, visual.m_emissive_rgb.g), visual.m_emissive_rgb.b) > 0.0 &&
                 visual.m_emissive_strength > 0.0;
    bool receive_only = (visual.m_surface_flags & kSurfaceOpticalBlend) != 0u && !emits;
    return !receive_only;
}

// ------------------------------------------------------------------
// attribute-taking visible material response
// ------------------------------------------------------------------

// One surface's own sampled material attributes, before any lighting: the
// linear tint*albedo base, the decoded unit normal, the palette authoring alpha
// and the canonical-temperature thermal radiance the categorical response
// consumes. The response helpers below take exactly these plus the physical
// sample position, so the same response can shade a reconstruction of several
// particles' attributes instead of one particle's texture sample.
struct VisibleSurfaceSample {
    // rgb: linear tint * sampled albedo (reflectance); a: sampled texture alpha.
    float4 m_base;
    // Unit world-plane normal after the element's decode, scale and patch mix.
    float3 m_normal;
    // thermalRGB of the row's canonical half-temperature, or zero when the
    // material's response is not emission-eligible. Unused by the liquid policy.
    float3 m_thermal;
    // Palette tint alpha: the authored factor of the optical opacity rule.
    float m_tint_alpha;
    // Reconstructed surface alpha. The deferred composite already formed
    // alphaBar = sum(w*alpha_p)/sum(w) from G.a, which includes the palette tint
    // alpha and authored opacity exactly once, so `m_alpha_reconstructed` tells
    // the response to use this value instead of re-deriving it. Every direct
    // sampling stage leaves the flag false.
    float m_alpha;
    bool m_alpha_reconstructed;
};

// The one surface-alpha rule: opaque classes are exactly one, an optical surface
// is the authored palette tint alpha times the sampled albedo alpha times the
// authored opacity. The direct responses and the deferred attribute accumulation
// both read this, so alpha_p is formed once and never re-applied.
float visibleSurfaceAlpha(GridVisual visual, VisibleSurfaceSample sample) {
    bool optical_blend = (visual.m_surface_flags & kSurfaceOpticalBlend) != 0u;
    return optical_blend ? saturate(sample.m_tint_alpha * sample.m_base.a * visual.m_opacity) : 1.0;
}

// CH diffuse/specular, the BRDF pair, eligible authored emission and thermal.
// The caller owns the sampling policy; particles retain neutral occlusion and
// use their authored scalar roughness.
float4 categoricalSurfaceResponse(
    GridVisual visual, uint material, uint resolved, float3 view, CH coefficients, VisibleSurfaceSample sample,
    bool premultiplied, float roughness, float occlusion, float3 irradiance, float emission_mask,
    out VisibleProbeReflection reflected) {
    float metallic = visual.m_metallic;
    float eta = visual.m_ior;

    float n_dot_v = visibleNoV(sample.m_normal, view);
    float2 environment = brdfLutPair(g_brdf_lut, g_brdf_sampler, n_dot_v, roughness);
    // `resolved` is the canonical material|temperature word the caller resolved
    // for this sample, so occupancy (and therefore authored emission) is decided
    // from that word and its matched palette record, never from brightness.
    // The approved transport surface scope also bounds visible emission:
    // receive-only transparent cells and gas never acquire a thermal or authored
    // glow, while opaque surfaces and the approved emissive-liquid class do.
    bool occupied = categoricalCellOccupied(resolved, visual);
    // The spatial mask is local to visible authored emission. Transport and
    // thermal emission retain their independently resolved source values.
    float3 authored = occupied ? unpackSourceEmission(g_source_materials[material]) * emission_mask : float3(0.0);
    float3 hdr = visibleMaterialResponseWithDiffuse(
        sample.m_base.rgb, metallic, roughness, eta, sample.m_normal, view, coefficients, environment, authored,
        sample.m_thermal, irradiance, occlusion, reflected);

    bool optical_blend = (visual.m_surface_flags & kSurfaceOpticalBlend) != 0u;
    float opacity = sample.m_alpha_reconstructed ? (optical_blend ? saturate(sample.m_alpha) : 1.0)
                                                 : visibleSurfaceAlpha(visual, sample);
    if (premultiplied)
        hdr *= opacity;
    return float4(hdr, opacity);
}

float4 categoricalSurfaceResponse(
    GridVisual visual, uint material, uint resolved, float3 view, CH coefficients, VisibleSurfaceSample sample,
    bool premultiplied, float roughness, float occlusion, float3 irradiance, float emission_mask) {
    VisibleProbeReflection reflected;
    return categoricalSurfaceResponse(visual, material, resolved, view, coefficients, sample, premultiplied,
        roughness, occlusion, irradiance, emission_mask, reflected);
}

// ------------------------------------------------------------------
// optical interfaces
// ------------------------------------------------------------------

struct VisibleOpticalVolume {
    float3 transmittance;
    float3 scattered;
    float3 scatterWeight;
};

// Fade optics with the material at very low opacity, independently of the
// geometric coverage. Most authored glass reaches the full interface weight.
float opticalInterfaceWeight(float opacity) {
    return saturate(4.0 * opacity);
}

float3 liquidDiffuseBody(float3 baseColor, float facing, float3 transmissionBudget) {
    return baseColor * (0.72 + 0.28 * facing) * transmissionBudget;
}

VisibleOpticalVolume visibleOpticalVolume(
    GridVisual visual, float path, CH coefficients, float3 geometricNormal, float subsurfaceStrength) {
    float3 absorption = float3(visual.m_sigma_r_per_m, visual.m_sigma_g_per_m, visual.m_sigma_b_per_m);
    // Some gems are opaque to world transport but translucent in the beauty
    // pass. Their palette tint supplies display absorption without changing HRC.
    if (!any(absorption > 0.0))
        absorption = 4.0 * (1.0 - particleTint(visual.m_color_rgba));

    // Use the authored roughness as a bulk haze proxy. Texture roughness only
    // changes the surface reflection, so the interior does not crawl with it.
    const float scattering = subsurfaceStrength * (4.0 * visual.m_roughness * visual.m_roughness);
    // Amplify the visible optical depth so the transmitted colour deepens
    // across a longer path. HRC transport still uses the authored coefficients.
    const float absorptionScale = 2.5;
    const float3 transmittance = exp(-(absorptionScale * absorption + scattering) * path);

    // A broad rear-light estimate from DC and the first circular harmonic.
    // At a straight-on slab front, there is no preferred XY azimuth.
    const float3 mean = max(0.0, coefficients.m_coefficients[0] * kMaterialInvSqrtTwoPi);
    const float3 directional = (coefficients.m_coefficients[1] * geometricNormal.x +
        coefficients.m_coefficients[2] * geometricNormal.y) * (0.5 * kMaterialInvSqrtPi);
    const float3 rear = clamp(mean - directional, 0.0, 2.0 * mean);

    // Single forward scatter through a homogeneous segment. x*exp(-x) is
    // bounded by 1-exp(-x), and the rear-light contribution fades in thick media.
    const float3 scatterWeight = (scattering * path) * transmittance;
    return {transmittance, rear * scatterWeight, scatterWeight};
}

float3 composeOpticalBackdrop(
    float3 artwork, float3 body, float opacity, VisibleProbeReflection reflected, float3 directReflection,
    VisibleOpticalVolume volume) {
    const float interfaceWeight = opticalInterfaceWeight(opacity);
    const float3 through = lerp(1.0, reflected.transmissionBudget, interfaceWeight);
    const float3 interior = lerp(artwork, artwork * volume.transmittance + volume.scattered, interfaceWeight);
    return (1.0 - opacity) * through * interior + opacity * body +
        interfaceWeight * (reflected.radiance + directReflection);
}

// The live destination already owns (1 - opacity) in source-over. Keep the
// authored alpha and trade part of the local body budget for scatter.
float3 premultipliedOpticalColor(
    float3 body, float opacity, VisibleProbeReflection reflected, float3 directReflection,
    VisibleOpticalVolume volume) {
    const float3 interior = (1.0 - volume.scatterWeight) * body + reflected.transmissionBudget * volume.scattered;
    return opacity * (interior + reflected.radiance + directReflection);
}

float2 artworkRefractionDisplacement(float2 normal_xy, float normal_z, float optical_shift, float strength) {
    // Exaggerate the visible offset without changing the absorption path.
    return (strength * optical_shift) * normal_xy / max(normal_z, 0.25);
}

float3 opticalRayDisplacement(
    float3 normal, float3 geometricNormal, float3 view, float rayLength, float ior, float strength) {
    const float3 incident = -view;
    const float3 facing = dot(geometricNormal, view) >= 0.0 ? geometricNormal : -geometricNormal;
    const float3 bent = refract(incident, dot(normal, view) >= 0.0 ? normal : facing, 1.0 / ior);

    // Intersect both rays with a virtual exit parallel to the geometric
    // interface. Bound the intersection at grazing angles; a micro-normal
    // must not send the ray back through the entry face.
    const float straightCosine = dot(facing, view);
    const float bentCosine = -dot(facing, bent);
    if (bentCosine <= 0.0)
        return float3(0.0);

    const float3 tangentShift = bent * straightCosine - incident * bentCosine;
    return (strength * rayLength / max(bentCosine, 0.25)) * tangentShift;
}

static const float kOpticalRefractionLimit = 32.0;
static const float kOpticalBandLimit = 48.0;

float2 limitArtworkRefraction(float2 offset_pixels, float limit = 12.0) {
    return offset_pixels * min(1.0, limit / max(length(offset_pixels), 1.0e-6));
}

struct OpticalBandSample {
    float2 offset;
    bool blue;
};

OpticalBandSample opticalBandSample(
    float2 refractionOffset, float ior, float dispersionStrength, int2 pixel, uint rasterSample,
    bool complementarySamples) {
    // A balanced, toroidal 16x16 blue-noise mask, packed two rows per word.
    // Adjacent MSAA sample indices take opposite bands without a frame seed.
    static const uint bandMask[8] = {
        0x55499976u, 0xea962555u, 0xb0c48eb2u, 0x5ac5a73du,
        0xaa9924b5u, 0x5a5aab66u, 0x69b9a545u, 0xe6921aadu};
    const uint2 tile = uint2(pixel) & 15u;
    const uint bit = 16u * (tile.y & 1u) + tile.x;
    const bool blue = (((bandMask[tile.y >> 1u] >> bit) ^ rasterSample) & 1u) != 0u;

    // Approximate normal dispersion around the authored green-band IOR.
    // At MSAA resolve each band owns half of the covered sample pattern.
    // Strengthen its offset from green when complementary taps share the pixel.
    const float skew = (blue ? 0.18 : -0.18) * dispersionStrength;
    const float bandIor = ior + skew * (ior - 1.0);
    const float compensation = complementarySamples ? 2.0 : 1.0;
    const float scale = max(0.0, 1.0 + compensation * ((1.0 + skew) * ior / bandIor - 1.0));
    return {limitArtworkRefraction(refractionOffset * scale, kOpticalBandLimit), blue};
}

float3 sampleOpticalBackdrop(
    Texture2D<float4> backdrop, SamplerState.Handle sampler, float2 pixel, float2 extent, float2 refractionOffset,
    float ior, float dispersionStrength, uint rasterSample, bool complementarySamples) {
    const float2 inset = 0.5 / extent;
    const float2 uv = clamp((pixel + refractionOffset) / extent, inset, 1.0 - inset);
    float3 artwork = backdrop.SampleLevel(sampler, uv, 0.0).rgb;
    if (dispersionStrength == 0.0 || dot(refractionOffset, refractionOffset) < 0.0625)
        return artwork;

    const OpticalBandSample band = opticalBandSample(
        refractionOffset, ior, dispersionStrength, int2(floor(pixel)), rasterSample, complementarySamples);
    const float2 bandUv = clamp((pixel + band.offset) / extent, inset, 1.0 - inset);
    const float4 chromatic = backdrop.SampleLevel(sampler, bandUv, 0.0);
    return band.blue ? float3(artwork.rg, chromatic.b) : float3(chromatic.r, artwork.gb);
}

// ------------------------------------------------------------------
// texture coordinate context and material attributes
// ------------------------------------------------------------------

// Texture coordinates and gradients are independent of the physical hit used
// for lighting and refraction. Particles translate this context by a stable seed.
struct VisibleUvContext {
    float2 m_unwrapped;
    float2 m_gradient_x;
    float2 m_gradient_y;
};

// The patch set of one element sample in a supplied texture context. The repeat
// path wraps the unwrapped coordinate with frac and keeps the unwrapped gradient;
// the stochastic path feeds texturePatches the unwrapped coordinate, never a prior
// frac. Every stage below shares this one construction.
TexturePatches visibleTexturePatches(GridVisual visual, float2 unwrapped) {
    TexturePatches patches;
    if ((visual.m_surface_flags & kSurfaceTextureRepeat) != 0u) {
        patches.uv0 = frac(unwrapped);
        patches.uv1 = patches.uv0;
        patches.uv2 = patches.uv0;
        patches.weights = float3(1.0, 0.0, 0.0);
    } else {
        patches = texturePatches(unwrapped);
    }

    return patches;
}

// A world-space projection and its gradients in metres, before repeat or bombing.
VisibleUvContext worldUvContext(float2 world, float2 gradient_x, float2 gradient_y, float period) {
    VisibleUvContext context;
    context.m_unwrapped = world / period;
    context.m_gradient_x = gradient_x / period;
    context.m_gradient_y = gradient_y / period;
    return context;
}

// Convert the continuous plane derivative to the target lattice before the
// existing finite-world clamp. Unity retains the original operation order.
float2 terrainWorldGradient(float2 fine_gradient, float cell_size_m, float material_scale) {
    float2 metres = fine_gradient * cell_size_m;
    if (material_scale != 1.0)
        metres *= material_scale;
    return clamp(metres, -2048.0, 2048.0);
}

// Particle-centred seeded context of one surface splat: the stable-identity
// offset plus the interpolated world-plane offset, and the unwrapped world
// gradients of that same offset over the texture period. The seed translates the
// patch and leaves every derivative untouched.
VisibleUvContext particleUvContext(
    uint seed, float2 local_metres, float2 local_gradient_x, float2 local_gradient_y, float period) {
    VisibleUvContext context;
    context.m_unwrapped = particleUvUnwrapped(seed, local_metres, period);
    context.m_gradient_x = local_gradient_x / period;
    context.m_gradient_y = local_gradient_y / period;
    return context;
}

// The element's own tinted albedo, decoded normal and canonical-temperature
// thermal. A terrain caller can translate the original patches; the gradients
// still belong to the continuous, unshifted plane.
VisibleSurfaceSample sampleCategoricalSurface(
    GridVisual visual, uint resolved, VisibleUvContext context, TexturePatches patches, bool repeat_texture,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures, SamplerState.Handle sampler) {
    float4 tint = diagnosticTint(visual.m_color_rgba, 1.0);
    VisibleSurfaceSample sample;
    sample.m_base = visibleBaseColor(
        visual, patches, repeat_texture, context.m_gradient_x, context.m_gradient_y, textures, sampler);
    sample.m_normal = sampleVisibleNormal(
        visual, patches, repeat_texture, context.m_gradient_x, context.m_gradient_y, textures, sampler);
    sample.m_tint_alpha = tint.a;
    sample.m_thermal = categoricalCellOccupied(resolved, visual) ? thermalRGB(unpackCellTemperature(resolved))
                                                                 : float3(0.0);
    sample.m_alpha = 1.0;
    sample.m_alpha_reconstructed = false;
    return sample;
}

VisibleSurfaceSample categoricalSurfaceSampleAt(
    GridVisual visual, uint resolved, VisibleUvContext context,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures, SamplerState.Handle sampler) {
    bool repeat_texture = (visual.m_surface_flags & kSurfaceTextureRepeat) != 0u;
    TexturePatches patches = visibleTexturePatches(visual, context.m_unwrapped);
    return sampleCategoricalSurface(visual, resolved, context, patches, repeat_texture, textures, sampler);
}

// The element's own albedo (variance-normalized) and sampled alpha in a supplied
// texture context, WITHOUT a tint: the direct gas path multiplies its palette tint
// itself, keeping the existing byte tint rather than the terrain sRGB decode.
float4 visibleElementAlbedo(
    GridVisual visual, VisibleUvContext context, StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures,
    SamplerState.Handle sampler) {
    bool repeat_texture = (visual.m_surface_flags & kSurfaceTextureRepeat) != 0u;
    TexturePatches patches = visibleTexturePatches(visual, context.m_unwrapped);
    float4 albedo = sampleVisibleAlbedo(
        visual, patches, repeat_texture, context.m_gradient_x, context.m_gradient_y, textures, sampler);
    return albedoVarianceNormalized(visual, albedo, patches.weights, repeat_texture);
}

// ------------------------------------------------------------------
// authored terrain ARH and one-step relief
// ------------------------------------------------------------------

float4 sampleTerrainArh(
    uint index, TexturePatches patches, bool repeat_texture, VisibleUvContext context,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures, SamplerState.Handle sampler) {
    float4 a0 =
        nonuniform(textures[index]).SampleGrad(sampler, patches.uv0, context.m_gradient_x, context.m_gradient_y);
    if (repeat_texture)
        return a0;

    float4 a1 =
        nonuniform(textures[index]).SampleGrad(sampler, patches.uv1, context.m_gradient_x, context.m_gradient_y);
    float4 a2 =
        nonuniform(textures[index]).SampleGrad(sampler, patches.uv2, context.m_gradient_x, context.m_gradient_y);
    // Affine barycentric weighting with w0 = 1 - w1 - w2 retains a constant
    // coarsest mip and the exact reference plane without a roundoff seam.
    return saturate(a0 + patches.weights.y * (a1 - a0) + patches.weights.z * (a2 - a0));
}

float terrainMaterialRoughness(GridVisual visual, float green) {
    if (visual.m_surface_texture_index == 0xffffffffu || visual.m_roughness_reference <= 0.0)
        return visual.m_roughness;

    return saturate(visual.m_roughness * (green / visual.m_roughness_reference));
}

float2 terrainReliefOffsetUV(
    GridVisual visual, float height, float cell_size_m, float3 view, bool orthographic, float relief_depth) {
    if (visual.m_surface_texture_index == 0xffffffffu ||
        (visual.m_surface_flags & (kSurfaceOpticalBlend | kSurfaceParticleLiquid)) != 0u)
        return float2(0.0);

    float period = visual.m_texture_period_m;
    float cap = min(cell_size_m / 4.0, period / 24.0);
    float amplitude = min(relief_depth * visual.m_height_scale_m, 2.0 * cap);
    float depth = (height - 0.5) * amplitude;
    if (depth == 0.0)
        return float2(0.0);

    float2 slope;
    if (orthographic) {
        // Fixed in world UV axes, including the view centre and tilted ortho views.
        slope = float2(0.6, 0.8);
    } else {
        if (!all(isfinite(view)))
            return float2(0.0);
        slope = view.xy / max(abs(view.z), 0.25);
    }

    float2 offset_m = depth * slope;
    float squared = dot(offset_m, offset_m);
    if (squared > cap * cap)
        offset_m *= cap * rsqrt(squared);
    return offset_m / period;
}

// ------------------------------------------------------------------
// terrain shading response
// ------------------------------------------------------------------

float4 categoricalMaterialSurface(
    GridVisual visual, uint material, uint resolved, VisibleUvContext context, float3 view, float cell_size_m,
    bool orthographic, float relief_depth, float3 ambient, CH coefficients,
    StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures, SamplerState.Handle sampler, bool premultiplied) {
    bool repeat_texture = (visual.m_surface_flags & kSurfaceTextureRepeat) != 0u;
    TexturePatches patches = visibleTexturePatches(visual, context.m_unwrapped);

    float occlusion = 1.0;
    float roughness = visual.m_roughness;
    float emission_mask = 1.0;
    if (visual.m_surface_texture_index != 0xffffffffu) {
        uint index = visual.m_surface_texture_index;
        const float4 arh = sampleTerrainArh(index, patches, repeat_texture, context, textures, sampler);
        float2 offset = terrainReliefOffsetUV(visual, arh.b, cell_size_m, view, orthographic, relief_depth);
        // Only albedo and normal follow relief. AO, roughness and the emission
        // mask reuse the unshifted sample.
        if (any(offset != 0.0)) {
            patches.uv0 += offset;
            patches.uv1 += offset;
            patches.uv2 += offset;
        }

        occlusion = arh.r;
        roughness = terrainMaterialRoughness(visual, arh.g);
        emission_mask = arh.a;
    }

    VisibleSurfaceSample sample = sampleCategoricalSurface(
        visual, resolved, context, patches, repeat_texture, textures, sampler);
    return categoricalSurfaceResponse(
        visual, material, resolved, view, coefficients, sample, premultiplied, roughness, occlusion,
        terrainDiffuseIrradiance(coefficients, sample.m_normal, ambient), emission_mask);
}

// Optical opacity and geometric coverage are separate. Native zero-offset RGB
// stays premultiplied so actual destination samples supply transmission.
// Callers blend coverage once.
//
// The liquid sampling stage: the element's own albedo (with the filtered-mean
// variance normalization), normal and authoring alpha in the supplied texture
// context. The repeat path wraps the unwrapped coordinate with frac and keeps
// the unwrapped gradients; the stochastic path feeds texturePatches the
// unwrapped coordinate, never a prior frac. All albedo and normal patches share
// these gradients and translations.
VisibleSurfaceSample liquidSurfaceSampleAt(
    GridVisual visual, VisibleUvContext context, StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures,
    SamplerState.Handle sampler) {
    float4 tint = diagnosticTint(visual.m_color_rgba, 1.0);
    bool repeat_texture = (visual.m_surface_flags & kSurfaceTextureRepeat) != 0u;
    TexturePatches patches = visibleTexturePatches(visual, context.m_unwrapped);

    float4 albedo = sampleVisibleAlbedo(
        visual, patches, repeat_texture, context.m_gradient_x, context.m_gradient_y, textures, sampler);
    albedo = albedoVarianceNormalized(visual, albedo, patches.weights, repeat_texture);

    VisibleSurfaceSample sample;
    sample.m_base = float4(tint.rgb * albedo.rgb, albedo.a);
    sample.m_normal = sampleVisibleNormal(
        visual, patches, repeat_texture, context.m_gradient_x, context.m_gradient_y, textures, sampler);
    sample.m_thermal = float3(0.0);
    sample.m_tint_alpha = tint.a;
    sample.m_alpha = 1.0;
    sample.m_alpha_reconstructed = false;
    return sample;
}

#endif
