// Copyright 2025 John Hable. Temporal reconstruction adapted under the MIT
// license; see third_party/HableMSAA/{LICENSE,README.md}. This is the temporal
// algorithm described by "Temporal Super Resolution via Multisampling", not
// the earlier spatial absolute-gradient snippet. Scene-linear and unexposed:
// exposure, bloom and display encoding belong to PostProcessPass.
//
#include "particle_reconstruction_layers.slang"

struct ReconstructionParameters {
    float4x4 m_current_inverse_view_projection;
    float4x4 m_previous_view_projection;
    int2 m_resolved_extent;
    int2 m_scene_crop_origin;
    int2 m_backing_extent;
    float2 m_previous_jitter;
    int2 m_previous_window_extent;
    float2 m_jitter;
    uint m_stationary_view;
    uint m_previous_pixel_scale;
    uint m_history_valid;
    float m_backdrop_world_z;
    int2 m_raster_extent;
    float m_h;
    float m_current_eye_z;
    // xy are admitted native-index positions; zw are reserved zero.
    float4 m_sample_positions[4];
    float4x4 m_previous_jittered_view_projection;
    uint m_motion_enabled;
    uint m_motion_baseline_matches;
    float m_previous_eye_z;
    uint m_particle_history_valid;
};
ConstantBuffer<ReconstructionParameters> g_reconstruction;

Texture2DMS<float4, 4> g_scene;
Texture2DMS<float, 4> g_scene_depth;
Texture2DMS<float4, 4> g_scene_motion;
Texture2D<float4> g_history_previous;
RWTexture2D<float4> g_history_next;
Texture2D<uint> g_visibility_previous;
RWTexture2D<uint> g_visibility_next;
Texture2DMS<float4, 4> g_scene_underlay;
Texture2DMS<float, 4> g_scene_opaque_depth;
Texture2DMS<uint4, 4> g_scene_particle_first;
Texture2DMS<uint4, 4> g_scene_particle_second;
Texture2DArray<uint4> g_particle_history_previous;
RWTexture2DArray<uint4> g_particle_history_next;

// ------------------------------------------------------------------
// sample pattern and lattice arithmetic
// ------------------------------------------------------------------
float luminance(float3 color) {
    return dot(color, float3(0.25, 0.5, 0.25));
}

// Shifted quarter-raster-pixel block base of one resolved pixel, with the
// projection's +4j displacement applied.
int2 latticeBase(int2 pixel) {
    const int2 jitter_shift = int2(int(4.0 * g_reconstruction.m_jitter.x),
                                   int(4.0 * g_reconstruction.m_jitter.y));
    return int2(2 * pixel.x + jitter_shift.x, 2 * pixel.y + jitter_shift.y);
}

// ------------------------------------------------------------------
// guarded fixed stencil
// ------------------------------------------------------------------
// A block's residue (base & 3 per axis) fixes which of its four nodes is a
// known sample and which row/column brackets the other three need. Each
// residue therefore has one static stencil whose seven distinct source
// samples are loaded once and reused by every diamond and by the bounds.
// RGB, alpha, D32 and motion use these same addresses.
struct StencilAddress {
    int2 m_offset;
    int m_sample;
};

static const StencilAddress kResidue00[7] = {
    {int2(-1, 0), 0}, {int2(0, 0), 0}, {int2(0, -1), 2}, {int2(0, 0), 2},
    {int2(-1, 0), 1}, {int2(0, 0), 1}, {int2(0, 1), 0},
};
static const StencilAddress kResidue20[7] = {
    {int2(0, 0), 0}, {int2(1, 0), 0}, {int2(0, -1), 3}, {int2(0, 0), 3},
    {int2(0, -1), 1}, {int2(0, 0), 1}, {int2(-1, 0), 1},
};
static const StencilAddress kResidue02[7] = {
    {int2(0, 0), 2}, {int2(1, 0), 2}, {int2(0, 0), 0}, {int2(0, 1), 0},
    {int2(-1, 0), 3}, {int2(0, 0), 3}, {int2(0, 1), 2},
};
static const StencilAddress kResidue22[7] = {
    {int2(0, 0), 2}, {int2(1, 0), 2}, {int2(0, -1), 3}, {int2(0, 0), 3},
    {int2(0, 0), 1}, {int2(0, 1), 1}, {int2(1, 0), 3},
};

struct Reconstructed {
    float3 m_color;
    float3 m_minimum;
    float3 m_maximum;
};

Reconstructed knownValue(float3 color) {
    Reconstructed value;
    value.m_color = color;
    value.m_minimum = color;
    value.m_maximum = color;
    return value;
}

// The luminance gradient across the row and
// the column chooses the horizontal/vertical mean, and the bounds cover all
// four contributing original samples.
Reconstructed diamondValue(float3 d[7], float guide[7], int l, int r, int u, int v) {
    const float3 left = d[l], right = d[r], up = d[u], down = d[v];
    const float horizontal = max(1.0e-5, abs(guide[l] - guide[r]));
    const float vertical = max(1.0e-5, abs(guide[u] - guide[v]));
    const float weight = vertical / (horizontal + vertical);

    Reconstructed value;
    value.m_color = weight * 0.5 * (left + right) + (1.0 - weight) * 0.5 * (up + down);
    value.m_minimum = min(min(left, right), min(up, down));
    value.m_maximum = max(max(left, right), max(up, down));
    return value;
}

Reconstructed accumulateNode(Reconstructed accumulated, Reconstructed node) {
    accumulated.m_color = accumulated.m_color + node.m_color;
    accumulated.m_minimum = min(accumulated.m_minimum, node.m_minimum);
    accumulated.m_maximum = max(accumulated.m_maximum, node.m_maximum);
    return accumulated;
}

// Four node values averaged, with their bounds unioned, in lattice order.
Reconstructed latticeValue(
    Reconstructed node0, Reconstructed node1, Reconstructed node2, Reconstructed node3) {
    Reconstructed result;
    result.m_color = float3(0.0, 0.0, 0.0);
    result.m_minimum = float3(3.402823466e+38, 3.402823466e+38, 3.402823466e+38);
    result.m_maximum = float3(-3.402823466e+38, -3.402823466e+38, -3.402823466e+38);

    result = accumulateNode(result, node0);
    result = accumulateNode(result, node1);
    result = accumulateNode(result, node2);
    result = accumulateNode(result, node3);
    result.m_color = result.m_color * 0.25;
    return result;
}

// Node order is (0,0), (1,0), (0,1), (1,1) in (dx,dy).
Reconstructed reconstructColor(float3 d[7], float guide[7], uint residue) {
    if (residue == 0) {
        return latticeValue(
            diamondValue(d, guide, 0, 1, 2, 3), knownValue(d[1]),
            diamondValue(d, guide, 4, 5, 2, 3), diamondValue(d, guide, 4, 5, 1, 6));
    }

    if (residue == 1) {
        return latticeValue(
            diamondValue(d, guide, 0, 1, 2, 3), diamondValue(d, guide, 0, 1, 4, 5),
            diamondValue(d, guide, 6, 5, 2, 3), knownValue(d[5]));
    }

    if (residue == 2) {
        return latticeValue(
            knownValue(d[0]), diamondValue(d, guide, 0, 1, 2, 3),
            diamondValue(d, guide, 4, 5, 0, 6), diamondValue(d, guide, 4, 5, 2, 3));
    }

    return latticeValue(
        diamondValue(d, guide, 0, 1, 2, 3), diamondValue(d, guide, 0, 1, 4, 5),
        knownValue(d[3]), diamondValue(d, guide, 3, 6, 4, 5));
}

Reconstructed reconstructColor(float3 d[7], uint residue) {
    float guide[7];
    [unroll]
    for (int i = 0; i < 7; ++i) { guide[i] = luminance(d[i]); }
    return reconstructColor(d, guide, residue);
}

// ------------------------------------------------------------------
// current surface depth
// ------------------------------------------------------------------

// For positive finite view distance, FP16 spacing is 2^(exponent - 10),
// with a floor of 2^-24 in the subnormal range.
float halfUlp(float distance) {
    const int binary32_exponent = int(asuint(distance) >> 23u);
    return asfloat(uint(max(103, binary32_exponent - 10)) << 23u);
}

bool unprojectRaster(float2 raster, float depth, out float3 world) {
    const float2 ndc = raster / float2(g_reconstruction.m_raster_extent) *
                       float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float4 point = mul(float4(ndc, depth, 1.0), g_reconstruction.m_current_inverse_view_projection);
    world = float3(0.0);
    if (abs(point.w) < 1.0e-12) { return false; }

    world = point.xyz / point.w;
    return all(isfinite(world));
}

float2 logicalCentreInRaster(float2 current_pixel) {
    // A's crop maps logical pixel units to half-rate raster texels, starting
    // at the leading guard. Add A's jitter before applying its inverse: the
    // resulting ray is through the unjittered logical centre.
    return float2(g_reconstruction.m_scene_crop_origin) + 0.5 * current_pixel + g_reconstruction.m_jitter;
}

bool worldPointOnPlane(float2 raster, float plane, out float3 world) {
    float3 near_point, far_point;
    world = float3(0.0);
    if (!unprojectRaster(raster, 0.0, near_point) || !unprojectRaster(raster, 1.0, far_point)) {
        return false;
    }

    const float3 direction = far_point - near_point;
    if (abs(direction.z) < 1.0e-12) { return false; }

    world = float3(near_point.xy + ((plane - near_point.z) / direction.z) * direction.xy, plane);
    return all(isfinite(world));
}

bool validDistance(float distance) {
    return distance > 0.0 && distance <= 65504.0;
}

bool reconstructSurface(
    int2 origin, StencilAddress addresses[7], float2 current_pixel, out float3 world, out float2 sample_current,
    out bool covered) {
    float nearest = 1.0;
    StencilAddress foremost = addresses[0];

    // The output centre is the history coordinate for the all-clear path. The
    // covered path replaces it with the foremost sample's unjittered resolved
    // position so the caller can derive that sample's screen motion.
    world = float3(0.0);
    sample_current = current_pixel;
    covered = false;
    [unroll]
    for (int i = 0; i < 7; ++i) {
        const StencilAddress address = addresses[i];
        const float depth = g_scene_depth.Load(origin + address.m_offset, address.m_sample);
        if (!isfinite(depth) || depth < 0.0 || depth > 1.0) { return false; }
        if (depth < nearest) {
            nearest = depth;
            foremost = address;
        }
    }

    if (nearest == 1.0) {
        return worldPointOnPlane(logicalCentreInRaster(current_pixel), g_reconstruction.m_backdrop_world_z, world);
    }

    covered = true;
    // A covered depth belongs to its exact raster sample, not the logical
    // centre ray. Mixed clear/covered and local depth span do not invalidate
    // history: the nearest covered sample is the surface this output follows.
    const float2 raster = float2(origin + foremost.m_offset) +
                          g_reconstruction.m_sample_positions[foremost.m_sample].xy;
    sample_current = 2.0 * (raster - float2(g_reconstruction.m_scene_crop_origin) - g_reconstruction.m_jitter);
    if (!unprojectRaster(raster, nearest, world)) { return false; }

    return validDistance(world.z - g_reconstruction.m_current_eye_z);
}

// ------------------------------------------------------------------
// temporal tail
// ------------------------------------------------------------------
bool reprojectPrevious(float3 world, bool covered, out float2 previous_pixel) {
    const float4 previous_clip = covered
        ? mul(float4(world, 1.0), g_reconstruction.m_previous_jittered_view_projection)
        : mul(float4(world, 1.0), g_reconstruction.m_previous_view_projection);
    const float view_z = previous_clip.w;
    previous_pixel = float2(0.0);
    if (!validDistance(view_z)) { return false; }

    const float2 previous_ndc = previous_clip.xy / view_z;
    const float2 screen = float2(previous_ndc.x + 1.0, 1.0 - previous_ndc.y) * 0.5;
    if (covered) {
        // Valid history has the same grid and guard. Remove the accepted
        // raster's jitter just as reconstructSurface does for the current sample.
        const float2 raster = screen * float2(g_reconstruction.m_raster_extent);
        previous_pixel = 2.0 * (raster - float2(g_reconstruction.m_scene_crop_origin) -
                               g_reconstruction.m_previous_jitter);
    } else {
        previous_pixel = screen * float2(g_reconstruction.m_previous_window_extent) /
                         float(g_reconstruction.m_previous_pixel_scale);
    }

    return isfinite(previous_pixel.x) && isfinite(previous_pixel.y);
}

bool compatibleDepth(float first, float second) {
    return validDistance(first) && validDistance(second) &&
        abs(first - second) <= 4.0 * halfUlp(max(first, second)) + 0.125 * g_reconstruction.m_h;
}

uint packVisibility(uint key, float view_z, uint support, bool mixed_material = false) {
    const uint mixed = mixed_material ? kMotionMixedMaterialBit : 0u;
    return f32tof16(view_z) | mixed | (key << 16u) | (support << 30u);
}

// Keep the full-footprint bounds rule. A moving or mixed surface can lose
// incompatible taps without giving their weight to the surviving history.
bool sampleHistory(
    float2 previous_pixel, uint key, float expected_depth, bool motion_aware,
    out float3 color, out float retained_weight) {
    const float2 centre = previous_pixel - 0.5;
    color = float3(0.0, 0.0, 0.0);
    retained_weight = 0.0;
    if (any(centre < 0.0) || any(centre > float2(g_reconstruction.m_resolved_extent - 1))) {
        return false;
    }

    const int2 base = int2(int(floor(centre.x)), int(floor(centre.y)));
    const float2 fraction = centre - float2(base);
    const float2 weights_x = float2(1.0 - fraction.x, fraction.x);
    const float2 weights_y = float2(1.0 - fraction.y, fraction.y);
    bool rejected_tap = false;

    [unroll]
    for (int y = 0; y < 2; ++y) {
        [unroll]
        for (int x = 0; x < 2; ++x) {
            const float weight = weights_x[x] * weights_y[y];
            // Literal contract: only an exactly zero weight is ignored; any
            // nonzero out-of-R texel invalidates the history sample.
            if (weight <= 0.0) { continue; }

            const int2 texel = base + int2(x, y);
            if (texel.x < 0 || texel.y < 0 || texel.x >= g_reconstruction.m_resolved_extent.x ||
                texel.y >= g_reconstruction.m_resolved_extent.y) {
                return false;
            }
            const float4 history = g_history_previous.Load(int3(texel, 0));
            const uint visibility = g_visibility_previous.Load(int3(texel, 0));
            // A split particle footprint contains multiple shaded materials.
            // The dominant key alone cannot vouch for its combined color.
            if ((visibility & kMotionMixedMaterialBit) != 0u) {
                rejected_tap = true;
                continue;
            }

            const uint previous_key = (visibility >> 16u) & 16383u;
            const uint prior_support = visibility >> 30u;
            const bool prior_mixed = prior_support == 1u || prior_support == 2u;
            const bool static_surface = key == kMotionBackdropKey || key == kMotionStaticKey;
            if (motion_aware) {
                if (!(history.a > 0.0) || previous_key != key || (static_surface && prior_mixed) ||
                    !compatibleDepth(f16tof32(visibility & kMotionDistanceMask), expected_depth)) {
                    rejected_tap = true;
                    continue;
                }
            } else {
                // A previously mixed/moving sample may be a reveal now.
                // Legacy silhouettes otherwise retain their original rule.
                if (prior_support != 0u && (prior_mixed || !static_surface || previous_key != key)) {
                    rejected_tap = true;
                    continue;
                }
                if (!(history.a > 0.0)) { return false; }
            }

            color += weight * history.rgb;
            retained_weight += weight;
        }
    }

    if (!(retained_weight > 0.0)) { return false; }
    if (rejected_tap) {
        color /= retained_weight;
    } else {
        retained_weight = 1.0;
    }
    return true;
}

float3 blendHistory(
    Reconstructed current, float2 current_pixel, float2 delta, uint key, float expected_depth,
    bool motion_aware, float support) {
    float3 history;
    float retained_weight;
    if (!sampleHistory(current_pixel + delta, key, expected_depth, motion_aware, history, retained_weight)) {
        return current.m_color;
    }

    const float motion_t = saturate((length(delta) - 0.1) / 0.4);
    const float current_weight = lerp(0.05, 0.25, motion_t);
    const float3 temporal = current.m_color * current_weight +
        clamp(history, current.m_minimum, current.m_maximum) * (1.0 - current_weight);
    return lerp(current.m_color, temporal, support * retained_weight);
}

void resolveLegacy(
    int2 pixel, int2 origin, StencilAddress addresses[7], Reconstructed current, bool has_dynamic_sample) {
    g_visibility_next[pixel] = 0u;
    if (has_dynamic_sample) {
        g_history_next[pixel] = float4(current.m_color, 0.0);
        return;
    }

    const float2 current_pixel = float2(pixel) + 0.5;
    float3 world;
    float2 sample_current;
    bool covered;
    if (!reconstructSurface(origin, addresses, current_pixel, world, sample_current, covered)) {
        g_history_next[pixel] = float4(current.m_color, 0.0);
        return;
    }

    const float current_view_z = world.z - g_reconstruction.m_current_eye_z;
    if (!validDistance(current_view_z)) {
        g_history_next[pixel] = float4(current.m_color, 0.0);
        return;
    }

    float3 result = current.m_color;
    const uint key = covered ? kMotionStaticKey : kMotionBackdropKey;
    if (g_reconstruction.m_history_valid != 0) {
        float2 previous_pixel;
        if (reprojectPrevious(world, covered, previous_pixel)) {
            // The previous position belongs to the foremost sample, while the
            // history belongs to this output pixel. Apply the sample's motion
            // to the output centre; do not use its absolute previous position.
            // After checking the projection, stationary cameras can use
            // exact zero rather than the error from a projection round trip.
            const float2 sample_motion = g_reconstruction.m_stationary_view != 0
                ? float2(0.0)
                : previous_pixel - sample_current;
            result = blendHistory(current, current_pixel, sample_motion, key, 0.0, false, 1.0);
        }
    }

    g_visibility_next[pixel] = packVisibility(key, current_view_z, 0u);
    g_history_next[pixel] = float4(result, current_view_z);
}

// ------------------------------------------------------------------
// motion-aware surface selection
// ------------------------------------------------------------------
float2 nativeRaster(int2 origin, StencilAddress address) {
    return float2(origin + address.m_offset) + g_reconstruction.m_sample_positions[address.m_sample].xy;
}

void prepareMotionTap(
    int2 origin, StencilAddress address, bool legacy_eligible, inout SceneMotionRecord record) {
    if (record.m_state == kMotionExplicit || record.m_state == kMotionUnmatched) {
        if (g_reconstruction.m_motion_baseline_matches == 0) { record.m_previous_view_z = 0.0; }
        return;
    }

    const float2 raster = nativeRaster(origin, address);
    float3 world;
    bool covered = true;
    if (record.m_state == kMotionStaticOverlay) {
        if (!worldPointOnPlane(raster, g_reconstruction.m_current_eye_z + record.m_view_z, world)) { return; }
    } else {
        const float depth = g_scene_depth.Load(origin + address.m_offset, address.m_sample);
        if (!isfinite(depth) || depth < 0.0 || depth > 1.0) { return; }

        covered = depth < 1.0;
        if (covered) {
            if (!unprojectRaster(raster, depth, world)) { return; }
        } else if (!worldPointOnPlane(raster, g_reconstruction.m_backdrop_world_z, world)) {
            return;
        }

        record.m_key = legacy_eligible ? (covered ? kMotionStaticKey : kMotionBackdropKey) : kMotionIneligibleKey;
        record.m_view_z = world.z - g_reconstruction.m_current_eye_z;
        record.m_coverage = 1.0;
        record.m_confidence = 1.0;
    }

    float2 previous_pixel;
    if (legacy_eligible && g_reconstruction.m_history_valid != 0 && reprojectPrevious(world, covered, previous_pixel)) {
        const float2 sample_current = 2.0 * (raster - float2(g_reconstruction.m_scene_crop_origin) -
                                            g_reconstruction.m_jitter);
        record.m_delta = g_reconstruction.m_stationary_view != 0 ? float2(0.0) : previous_pixel - sample_current;
        record.m_previous_view_z = world.z - g_reconstruction.m_previous_eye_z;
    }
}

bool sameSurface(SceneMotionRecord a, SceneMotionRecord b) {
    return a.m_key != 0u && a.m_key == b.m_key && compatibleDepth(a.m_view_z, b.m_view_z);
}

void resolveMoving(
    int2 pixel, int2 origin, StencilAddress addresses[7], Reconstructed current, uint eligible,
    SceneMotionRecord records[7]) {
    bool mixed_material = false;
    for (int i = 0; i < 7; ++i) {
        prepareMotionTap(origin, addresses[i], (eligible & (1u << i)) != 0u, records[i]);
        mixed_material = mixed_material || records[i].m_mixed_material;
    }

    int surface = -1;
    float surface_weight = 0.0;
    float surface_depth = 0.0;
    for (int i = 0; i < 7; ++i) {
        float weight = 0.0;
        for (int j = 0; j < 7; ++j) {
            if (sameSurface(records[i], records[j])) { weight += records[j].m_coverage; }
        }

        if (weight > surface_weight || (weight == surface_weight && records[i].m_view_z < surface_depth)) {
            surface = i;
            surface_weight = weight;
            surface_depth = records[i].m_view_z;
        }
    }

    if (surface < 0) {
        g_history_next[pixel] = float4(current.m_color, 0.0);
        g_visibility_next[pixel] = 0u;
        return;
    }

    const SceneMotionRecord visible = records[surface];
    if (visible.m_key == kMotionIneligibleKey) {
        g_visibility_next[pixel] = 0u;
        g_history_next[pixel] = float4(current.m_color, 0.0);
        return;
    }

    int match = -1;
    float matched_weight = 0.0;
    if (g_reconstruction.m_history_valid != 0u && !mixed_material) {
        for (int i = 0; i < 7; ++i) {
            const SceneMotionRecord candidate = records[i];
            if (!sameSurface(visible, candidate) || !validDistance(candidate.m_previous_view_z)) { continue; }

            float weight = 0.0;
            for (int j = 0; j < 7; ++j) {
                const SceneMotionRecord other = records[j];
                if (sameSurface(visible, other) && compatibleDepth(candidate.m_previous_view_z, other.m_previous_view_z) &&
                    all(abs(candidate.m_delta - other.m_delta) <= 0.5)) {
                    weight += other.m_coverage * other.m_confidence;
                }
            }

            if (weight > matched_weight) {
                match = i;
                matched_weight = weight;
            }
        }
    }

    float3 result = current.m_color;
    if (match >= 0) {
        const SceneMotionRecord selected = records[match];
        result = blendHistory(current, float2(pixel) + 0.5, selected.m_delta, selected.m_key,
                              selected.m_previous_view_z, true, matched_weight / 7.0);
    }

    const uint support = surface_weight == 7.0 ? 3u : (surface_weight >= 3.5 ? 2u : 1u);
    g_visibility_next[pixel] = packVisibility(visible.m_key, visible.m_view_z, support, mixed_material);
    g_history_next[pixel] = float4(result, visible.m_view_z);
}

void resolveStencil(int2 pixel, int2 origin, StencilAddress addresses[7], uint residue) {
    float3 samples[7];
    SceneMotionRecord records[7];
    uint eligible = 0u;
    bool has_motion = false;
    [unroll]
    for (int i = 0; i < 7; ++i) {
        const StencilAddress address = addresses[i];
        const int2 source = origin + address.m_offset;
        const float4 sample = g_scene.Load(source, address.m_sample);
        samples[i] = sample.rgb;
        if (sample.a == 1.0 || sample.a == 2.0 || sample.a == 3.0) { eligible |= 1u << i; }

        records[i] = (SceneMotionRecord) 0;
        if (g_reconstruction.m_motion_enabled != 0u) {
            records[i] = unpackSceneMotion(g_scene_motion.Load(source, address.m_sample));
            has_motion = has_motion || records[i].m_state != kMotionLegacy;
        }
    }

    const Reconstructed current = reconstructColor(samples, residue);
    if (has_motion) {
        resolveMoving(pixel, origin, addresses, current, eligible, records);
    } else {
        resolveLegacy(pixel, origin, addresses, current, eligible != 127u);
    }
}

// ------------------------------------------------------------------
// independent particle and underlay reconstruction
// ------------------------------------------------------------------

uint2 packLayerHistory(float3 color, SceneMotionRecord record) {
    return uint2(packRGB9E5(color), packVisibility(record.m_key, record.m_view_z, 0u));
}

float3 blendLayerHistory(Reconstructed current, int2 pixel, SceneMotionRecord record, bool particle) {
    if ((g_reconstruction.m_particle_history_valid & 1u) == 0u || !validDistance(record.m_previous_view_z)) {
        return current.m_color;
    }

    const float2 centre = float2(pixel) + record.m_delta;
    if (any(centre < 0.0) || any(centre > float2(g_reconstruction.m_resolved_extent - 1))) {
        return current.m_color;
    }

    const int2 base = int2(floor(centre));
    const float2 fraction = centre - float2(base);
    float3 correction = float3(0.0);
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 2; ++x) {
            const float weight_x = x == 0 ? 1.0 - fraction.x : fraction.x;
            const float weight_y = y == 0 ? 1.0 - fraction.y : fraction.y;
            const float weight = weight_x * weight_y;
            if (!(weight > 0.0)) { continue; }

            const int2 tap = base + int2(x, y);
            if (any(tap >= g_reconstruction.m_resolved_extent)) { return current.m_color; }

            const uint4 prior = g_particle_history_previous.Load(int4(tap, particle ? 1 : 0, 0));
            const uint2 first = prior.xy;
            const uint2 second = prior.zw;
            const bool match_first = ((first.y >> 16u) & 16383u) == record.m_key &&
                compatibleDepth(f16tof32(first.y & kMotionDistanceMask), record.m_previous_view_z);
            const bool match_second = particle && ((second.y >> 16u) & 16383u) == record.m_key &&
                compatibleDepth(f16tof32(second.y & kMotionDistanceMask), record.m_previous_view_z);
            if (match_first || match_second) {
                const float3 rgb = unpackRGB9E5(match_first ? first.x : second.x);
                correction += weight * (clamp(rgb, current.m_minimum, current.m_maximum) - current.m_color);
            }
        }
    }

    const float current_weight = lerp(0.05, 0.25, saturate((length(record.m_delta) - 0.1) / 0.4));
    return current.m_color + (1.0 - current_weight) * record.m_confidence * correction;
}

SceneMotionRecord underlayMotion(int2 origin, StencilAddress address, bool eligible) {
    const float depth = g_scene_opaque_depth.Load(origin + address.m_offset, address.m_sample);
    const float2 raster = nativeRaster(origin, address);
    const bool covered = depth < 1.0;
    float3 world;
    SceneMotionRecord record = (SceneMotionRecord) 0;
    if (!isfinite(depth) || depth < 0.0 || depth > 1.0) { return record; }
    if (!(covered ? unprojectRaster(raster, depth, world)
                  : worldPointOnPlane(raster, g_reconstruction.m_backdrop_world_z, world))) {
        return record;
    }

    record.m_key = eligible ? (covered ? kMotionStaticKey : kMotionBackdropKey) : kMotionIneligibleKey;
    record.m_view_z = world.z - g_reconstruction.m_current_eye_z;
    record.m_confidence = 1.0;
    float2 previous_pixel;
    if (eligible && reprojectPrevious(world, covered, previous_pixel)) {
        const float2 current_pixel = 2.0 * (raster - float2(g_reconstruction.m_scene_crop_origin) -
                                            g_reconstruction.m_jitter);
        record.m_delta = g_reconstruction.m_stationary_view != 0u ? float2(0.0) : previous_pixel - current_pixel;
        record.m_previous_view_z = world.z - g_reconstruction.m_previous_eye_z;
    }

    return record;
}

float3 resolveParticleMaterial(
    int2 pixel, uint residue, uint4 center, uint4 first[7], uint4 second[7], out uint2 history) {
    history = uint2(0u);
    SceneMotionRecord record = unpackParticleReconstructionMotion(center);
    if (!(record.m_coverage > 0.0)) { return float3(0.0); }

    if (g_reconstruction.m_motion_baseline_matches == 0u) { record.m_previous_view_z = 0.0; }
    float3 colors[7];
    for (int i = 0; i < 7; ++i) {
        const SceneMotionRecord a = unpackParticleReconstructionMotion(first[i]);
        const SceneMotionRecord b = unpackParticleReconstructionMotion(second[i]);
        const uint rgb = sameSurface(record, a) ? first[i].x : (sameSurface(record, b) ? second[i].x : center.x);
        colors[i] = unpackRGB9E5(rgb);
    }

    const Reconstructed current = reconstructColor(colors, residue);
    const float3 result = blendLayerHistory(current, pixel, record, true);
    history = packLayerHistory(result, record);
    return result * record.m_coverage;
}

void reconstructContact(
    int2 origin, StencilAddress addresses[7], uint residue, uint4 first[7], uint4 second[7],
    float3 underlay[7], out float3 transmitted, out float3 foreground) {
    float3 transmission[7], source[7];
    float guide[7];
    for (int i = 0; i < 7; ++i) {
        const StencilAddress address = addresses[i];
        const float3 composite = g_scene.Load(origin + address.m_offset, address.m_sample).rgb;
        const float first_coverage = f16tof32(first[i].y & 65535u);
        const float second_coverage = f16tof32(second[i].y & 65535u);
        transmission[i] = (1.0 - saturate(first_coverage + second_coverage)) * underlay[i];
        source[i] = first_coverage * unpackRGB9E5(first[i].x) + second_coverage * unpackRGB9E5(second[i].x);
        guide[i] = luminance(composite);
    }

    transmitted = reconstructColor(transmission, guide, residue).m_color;
    foreground = reconstructColor(source, guide, residue).m_color;
}

// On an unchanged publication, four phases sample distinct shading and
// opaque visibility within the same footprint. Latch their mean as a unit:
// presenting a rolling partial sum would reintroduce a four-phase edge.
bool resolveRepeatableInterface(
    int2 pixel, bool at_interface, float3 transmitted, float3 foreground,
    inout uint4 underlay_history, out float3 result) {
    const uint prior_flags = g_particle_history_previous.Load(int4(pixel, 0, 0)).z;
    const uint4 prior = g_particle_history_previous.Load(int4(pixel, 2, 0));
    const uint count = (prior_flags & 3u) + 1u;
    const bool cycle_interface = at_interface || (prior_flags & 4u) != 0u;
    const float3 under = unpackRGB9E5(prior.x) + 0.25 * transmitted;
    const float3 particles = unpackRGB9E5(prior.y) + 0.25 * foreground;
    uint4 next = uint4(packRGB9E5(under), packRGB9E5(particles), prior.zw);

    bool ready = (prior_flags & 8u) != 0u;
    if (count == 4u) {
        ready = cycle_interface;
        next = uint4(uint2(0u), next.xy);
        underlay_history.z = ready ? 8u : 0u;
    } else {
        underlay_history.z = count | (cycle_interface ? 4u : 0u) | (ready ? 8u : 0u);
    }

    g_particle_history_next[int3(pixel, 2)] = next;
    result = unpackRGB9E5(next.z) + unpackRGB9E5(next.w);
    return ready;
}

bool resolveLayeredStencil(int2 pixel, int2 origin, StencilAddress addresses[7], uint residue) {
    g_particle_history_next[int3(pixel, 0)] = uint4(0u);
    g_particle_history_next[int3(pixel, 1)] = uint4(0u);

    uint4 first[7];
    uint4 second[7];
    bool has_particle = false;
    for (int i = 0; i < 7; ++i) {
        const StencilAddress address = addresses[i];
        const int2 source = origin + address.m_offset;
        const float4 motion = g_scene_motion.Load(source, address.m_sample);
        // Later terrain/gas has already composed over these shares. Its
        // color cannot be recovered from the pre-particle underlay.
        if (motion.w < 0.0 || (particleReconstructionKey(motion) >> 12u) == 3u) {
            g_particle_history_next[int3(pixel, 2)] = uint4(0u);
            return false;
        }

        first[i] = g_scene_particle_first.Load(source, address.m_sample);
        if (all(first[i] == kParticleReconstructionOverflow)) {
            g_particle_history_next[int3(pixel, 2)] = uint4(0u);
            return false;
        }
        second[i] = g_scene_particle_second.Load(source, address.m_sample);
        has_particle = has_particle || (first[i].y & 65535u) != 0u;
    }

    if (!has_particle && (g_reconstruction.m_particle_history_valid & 2u) == 0u) {
        g_particle_history_next[int3(pixel, 2)] = uint4(0u);
        return false;
    }

    // Exactly one native sample belongs to this output footprint in each
    // phase. Its integrated area is already on the fixed quadrant grid.
    // Reconstruct radiance with the stencil without diluting this area into
    // adjacent footprints using the luminance of the composited scene.
    static const int kKnownSample[4] = {1, 5, 0, 3};
    const int known = kKnownSample[residue];
    const float coverage = saturate(f16tof32(first[known].y & 65535u) + f16tof32(second[known].y & 65535u));

    float3 colors[7];
    SceneMotionRecord underlay_records[7];
    bool static_underlay = true;
    for (int i = 0; i < 7; ++i) {
        const StencilAddress address = addresses[i];
        const float4 underlay = g_scene_underlay.Load(origin + address.m_offset, address.m_sample);
        colors[i] = underlay.rgb;
        const bool eligible = underlay.a == 1.0 || underlay.a == 2.0 || underlay.a == 3.0;
        underlay_records[i] = underlayMotion(origin, address, eligible);
        static_underlay = static_underlay && eligible;
    }

    const SceneMotionRecord background = underlay_records[known];
    bool uniform_underlay = background.m_key == kMotionBackdropKey || background.m_key == kMotionStaticKey;
    for (int i = 0; i < 7; ++i) {
        uniform_underlay = uniform_underlay && sameSurface(background, underlay_records[i]);
    }

    uint4 underlay_history = uint4(0u);
    const bool fixed_area = has_particle && uniform_underlay;
    float3 transmitted = float3(0.0);
    float3 foreground = float3(0.0);
    if (fixed_area) {
        const Reconstructed current = reconstructColor(colors, residue);
        const float3 underlay = blendLayerHistory(current, pixel, background, false);
        underlay_history.xy = packLayerHistory(underlay, background);
        transmitted = (1.0 - coverage) * underlay;

        uint2 history_first, history_second;
        foreground = resolveParticleMaterial(pixel, residue, first[known], first, second, history_first) +
            resolveParticleMaterial(pixel, residue, second[known], first, second, history_second);
        g_particle_history_next[int3(pixel, 1)] = uint4(history_first, history_second);
    }

    float3 color = transmitted + foreground;
    bool stable_interface = false;
    if (static_underlay && (g_reconstruction.m_particle_history_valid & 2u) != 0u) {
        if (!fixed_area) {
            reconstructContact(origin, addresses, residue, first, second, colors, transmitted, foreground);
        }

        const bool at_interface = has_particle && (!uniform_underlay || coverage < 1.0 ||
            (second[known].y & 65535u) != 0u);
        float3 accumulated;
        stable_interface = resolveRepeatableInterface(
            pixel, at_interface, transmitted, foreground, underlay_history, accumulated);
        if (stable_interface) { color = accumulated; }
    } else {
        g_particle_history_next[int3(pixel, 2)] = uint4(0u);
    }

    g_particle_history_next[int3(pixel, 0)] = underlay_history;
    // The single fixed quadrant represents particle area reliably, but its
    // native depth test alone cannot represent an opaque silhouette crossing
    // that quadrant. Use the full stencil until a contact has all four tests.
    if (!fixed_area && !stable_interface) { return false; }

    g_history_next[pixel] = float4(color, background.m_view_z);
    // A legacy resolve must never use this composed color under one key.
    g_visibility_next[pixel] = packVisibility(0u, 0.0, 0u, true);
    return true;
}

// ------------------------------------------------------------------
// entries
// ------------------------------------------------------------------

// The physical scene guard bounds every stencil load for the logical crop.
// Backing padding is written explicitly and never read by reprojection.
[numthreads(8, 8, 1)]
void reconstructTemporal(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= uint2(g_reconstruction.m_backing_extent))) { return; }

    const int2 pixel = int2(id.xy);
    if (any(pixel >= g_reconstruction.m_resolved_extent)) {
        g_history_next[pixel] = float4(0.0);
        g_visibility_next[pixel] = 0u;
        return;
    }

    const int2 base = latticeBase(pixel);
    const int2 origin = base / 4 + g_reconstruction.m_scene_crop_origin;
    const uint residue = uint(((base.x >> 1) & 1) | (base.y & 2));
    if (residue == 0) { resolveStencil(pixel, origin, kResidue00, 0u); }
    else if (residue == 1) { resolveStencil(pixel, origin, kResidue20, 1u); }
    else if (residue == 2) { resolveStencil(pixel, origin, kResidue02, 2u); }
    else { resolveStencil(pixel, origin, kResidue22, 3u); }
}

[numthreads(8, 8, 1)]
void reconstructParticleLayers(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= uint2(g_reconstruction.m_backing_extent))) { return; }

    const int2 pixel = int2(id.xy);
    if (any(pixel >= g_reconstruction.m_resolved_extent)) {
        g_history_next[pixel] = float4(0.0);
        g_visibility_next[pixel] = 0u;
        g_particle_history_next[int3(pixel, 0)] = uint4(0u);
        g_particle_history_next[int3(pixel, 1)] = uint4(0u);
        g_particle_history_next[int3(pixel, 2)] = uint4(0u);
        return;
    }

    const int2 base = latticeBase(pixel);
    const int2 origin = base / 4 + g_reconstruction.m_scene_crop_origin;
    const uint residue = uint(((base.x >> 1) & 1) | (base.y & 2));
    if (residue == 0) {
        if (!resolveLayeredStencil(pixel, origin, kResidue00, 0u)) { resolveStencil(pixel, origin, kResidue00, 0u); }
    } else if (residue == 1) {
        if (!resolveLayeredStencil(pixel, origin, kResidue20, 1u)) { resolveStencil(pixel, origin, kResidue20, 1u); }
    } else if (residue == 2) {
        if (!resolveLayeredStencil(pixel, origin, kResidue02, 2u)) { resolveStencil(pixel, origin, kResidue02, 2u); }
    } else {
        if (!resolveLayeredStencil(pixel, origin, kResidue22, 3u)) { resolveStencil(pixel, origin, kResidue22, 3u); }
    }
}
