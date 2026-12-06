// Copyright 2025 John Hable. Temporal reconstruction adapted under the MIT
// license; see third_party/HableMSAA/{LICENSE,README.md}. This is the temporal
// algorithm described by "Temporal Super Resolution via Multisampling", not
// the earlier spatial absolute-gradient snippet. Scene-linear and unexposed:
// exposure, bloom and display encoding belong to PostProcessPass.
//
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
};
ConstantBuffer<ReconstructionParameters> g_reconstruction;

Texture2DMS<float4, 4> g_scene;
Texture2DMS<float, 4> g_scene_depth;
Texture2D<float4> g_history_previous;
RWTexture2D<float4> g_history_next;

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
// RGB, alpha and D32 use these same addresses; the D32 loads are skipped
// altogether if any of the original colour samples is dynamic.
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
Reconstructed diamondValue(float3 left, float3 right, float3 up, float3 down) {
    const float horizontal = max(1.0e-5, abs(luminance(left) - luminance(right)));
    const float vertical = max(1.0e-5, abs(luminance(up) - luminance(down)));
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
Reconstructed reconstructColor(float3 d[7], uint residue) {
    if (residue == 0) {
        return latticeValue(
            diamondValue(d[0], d[1], d[2], d[3]), knownValue(d[1]),
            diamondValue(d[4], d[5], d[2], d[3]), diamondValue(d[4], d[5], d[1], d[6]));
    }

    if (residue == 1) {
        return latticeValue(
            diamondValue(d[0], d[1], d[2], d[3]), diamondValue(d[0], d[1], d[4], d[5]),
            diamondValue(d[6], d[5], d[2], d[3]), knownValue(d[5]));
    }

    if (residue == 2) {
        return latticeValue(
            knownValue(d[0]), diamondValue(d[0], d[1], d[2], d[3]),
            diamondValue(d[4], d[5], d[0], d[6]), diamondValue(d[4], d[5], d[2], d[3]));
    }

    return latticeValue(
        diamondValue(d[0], d[1], d[2], d[3]), diamondValue(d[0], d[1], d[4], d[5]),
        knownValue(d[3]), diamondValue(d[3], d[6], d[4], d[5]));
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

bool backdropPoint(float2 raster, out float3 world) {
    float3 near_point, far_point;
    world = float3(0.0);
    if (!unprojectRaster(raster, 0.0, near_point) || !unprojectRaster(raster, 1.0, far_point)) {
        return false;
    }

    const float3 direction = far_point - near_point;
    if (abs(direction.z) < 1.0e-12) { return false; }

    const float plane = g_reconstruction.m_backdrop_world_z;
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

    if (nearest == 1.0) { return backdropPoint(logicalCentreInRaster(current_pixel), world); }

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

// Bilinear prior history only when every nonzero-weight texel is inside the
// valid R rectangle. Invalid history is never clamped into the image. Hable's
// clamp below, not a per-tap depth gate, decides how much of it survives; a
// phase-dependent depth comparison at a silhouette would reject history on
// alternate jitter phases and make the edge flicker.
bool sampleHistory(float2 previous_pixel, out float3 color) {
    const float2 centre = previous_pixel - 0.5;
    color = float3(0.0, 0.0, 0.0);
    if (any(centre < 0.0) || any(centre > float2(g_reconstruction.m_resolved_extent - 1))) {
        return false;
    }

    const int2 base = int2(int(floor(centre.x)), int(floor(centre.y)));
    const float2 fraction = centre - float2(base);
    const float2 weights_x = float2(1.0 - fraction.x, fraction.x);
    const float2 weights_y = float2(1.0 - fraction.y, fraction.y);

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
            // Preserve dynamic-history validity without comparing depths: a
            // zero alpha is a moving/invalid source and cannot be reused.
            if (!(history.a > 0.0)) { return false; }
            color += weight * history.rgb;
        }
    }

    return true;
}

void resolveStencil(int2 pixel, int2 origin, StencilAddress addresses[7], uint residue) {
    float3 samples[7];
    bool has_dynamic_sample = false;
    [unroll]
    for (int i = 0; i < 7; ++i) {
        const StencilAddress address = addresses[i];
        const float4 sample = g_scene.Load(origin + address.m_offset, address.m_sample);
        samples[i] = sample.rgb;
        // Optical slab tags carry provenance, but do not veto history. A
        // dynamic writer still clears eligibility independently of the mix.
        has_dynamic_sample = has_dynamic_sample || (sample.a != 1.0 && sample.a != 2.0 && sample.a != 3.0);
    }

    const Reconstructed current = reconstructColor(samples, residue);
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
    if (g_reconstruction.m_history_valid != 0) {
        float2 previous_pixel;
        float3 history;
        if (reprojectPrevious(world, covered, previous_pixel)) {
            // The previous position belongs to the foremost sample, while the
            // history belongs to this output pixel. Apply the sample's motion
            // to the output centre; do not use its absolute previous position.
            // After checking the projection, stationary cameras can use
            // exact zero rather than the error from a projection round trip.
            const float2 sample_motion = g_reconstruction.m_stationary_view != 0
                ? float2(0.0)
                : previous_pixel - sample_current;
            const float2 history_pixel = current_pixel + sample_motion;
            if (sampleHistory(history_pixel, history)) {
                const float motion = length(sample_motion);
                const float motion_t = saturate((motion - 0.1) / 0.4);
                const float current_weight = lerp(0.05, 0.25, motion_t);
                result = current.m_color * current_weight +
                         clamp(history, current.m_minimum, current.m_maximum) * (1.0 - current_weight);
            }
        }
    }

    g_history_next[pixel] = float4(result, current_view_z);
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
