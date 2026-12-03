// ------------------------------------------------------------------
// compact particle geometry in the same frame as the density kernel
// ------------------------------------------------------------------

// Intersect the calibrated solid: a box with rounded edges/corners in
// normalized conic coordinates. Its XY section at z = 0 is the density
// kernel's rounded square, and its Z half-extent fits the reference slab.
// The ray parameter remains in world metres after transforming to that frame.
bool particleRoundedBoxInterval(float3 origin, float3 ray, out float first, out float last) {
    first = 0.0;
    last = 0.0;
    float enter = -3.402823466e38, exit = 3.402823466e38;
    static const float inner = kParticleSolidInnerQ;
    static const float outer = kParticleSolidInnerQ + kParticleSolidCornerQ;
    float2 turns[3];
    [unroll]
    for (uint axis = 0u; axis < 3u; ++axis) {
        float speed = ray[axis];
        turns[axis] = float2(3.402823466e38);
        if (abs(speed) > 1.0e-12) {
            float2 endpoints = (float2(-outer, outer) - origin[axis]) / speed;
            enter = max(enter, min(endpoints.x, endpoints.y));
            exit = min(exit, max(endpoints.x, endpoints.y));
            turns[axis] = (float2(-inner, inner) - origin[axis]) / speed;
        } else if (abs(origin[axis]) > outer) {
            return false;
        }
    }

    if (!(exit > enter))
        return false;

    // The squared distance to the inner box is quadratic between successive
    // crossings of its six face planes. Solve the sublevel interval in each
    // segment (including those which traverse the flat inner volume).
    bool hit = false;
    float begin = enter;
    for (uint segment = 0u; segment < 7u && begin < exit; ++segment) {
        float end = exit;
        [unroll]
        for (uint axis = 0u; axis < 3u; ++axis) {
            float2 candidates = turns[axis];
            if (candidates.x > begin)
                end = min(end, candidates.x);
            if (candidates.y > begin)
                end = min(end, candidates.y);
        }

        float middle = (begin + end) * 0.5;
        float3 point = origin + middle * ray;
        float3 delta = point - clamp(point, -inner, inner);
        float3 slope = ray * float3(abs(point) > inner);
        float a = dot(slope, slope);
        float c = dot(delta, delta) - kParticleSolidCornerQ * kParticleSolidCornerQ;
        float2 roots = float2(begin, end);
        if (a > 0.0) {
            float b = dot(delta, slope);
            float discriminant = b * b - a * c;
            if (discriminant < 0.0) {
                begin = end;
                continue;
            }

            float extent = sqrt(discriminant);
            roots = middle + (float2(-extent, extent) - b) / a;
            roots = float2(max(begin, roots.x), min(end, roots.y));
        } else if (c > 0.0) {
            begin = end;
            continue;
        }

        if (roots.x <= roots.y) {
            if (!hit)
                first = roots.x;
            last = roots.y;
            hit = true;
        }

        begin = end;
    }

    return hit;
}

bool particleGeometryInterval(
    float3 relative, float3 ray, float radius, float3 shape, bool solid, out float3 front, out float path) {
    front = 0.0;
    path = 0.0;
    float along = dot(relative, ray);
    float3 offset = along * ray - relative;
    float first, last;
    if (solid) {
        float z_scale = (kParticleSolidInnerQ + kParticleSolidCornerQ) / radius;
        float3 q_origin = float3(particleDensityShapeOffset(offset.xy, shape), offset.z * z_scale);
        float3 q_ray = float3(particleDensityShapeOffset(ray.xy, shape), ray.z * z_scale);
        if (!particleRoundedBoxInterval(q_origin, q_ray, first, last))
            return false;
    } else {
        // The liquid keeps its calibrated circular optical chord.
        float discriminant = radius * radius - dot(offset, offset);
        if (!(discriminant >= 0.0))
            return false;

        last = sqrt(discriminant);
        first = -last;
    }

    if (!(along + first > 0.0))
        return false;

    front = offset + first * ray;
    path = last - first;
    return true;
}

// The density footprint may extend past a volume's projected silhouette.
// Such a texel can still seed a label and accumulate density; anchor its
// front to the closest lateral support of the same volume, with no view chord.
float3 particleGeometryRim(float2 lateral, float radius, float3 shape, bool solid) {
    if (!solid) {
        float distance_sq = dot(lateral, lateral);
        float radius_sq = radius * radius;
        if (distance_sq > radius_sq)
            return float3(lateral * (radius * rsqrt(distance_sq)), 0.0);
        return float3(lateral, -sqrt(max(0.0, radius_sq - distance_sq)));
    }

    float2 q = particleDensityShapeOffset(lateral, shape);
    float2 inner_point = clamp(q, -kParticleSolidInnerQ, kParticleSolidInnerQ);
    float2 delta = q - inner_point;
    float distance_sq = dot(delta, delta);
    float corner_sq = kParticleSolidCornerQ * kParticleSolidCornerQ;
    float z_scale = radius / (kParticleSolidInnerQ + kParticleSolidCornerQ);
    if (distance_sq > corner_sq) {
        float2 rim = inner_point + delta * (kParticleSolidCornerQ * rsqrt(distance_sq));
        float determinant = shape.x * shape.z - shape.y * shape.y;
        float2 xy = float2(shape.z * rim.x - shape.y * rim.y, shape.x * rim.y - shape.y * rim.x) / determinant;
        return float3(xy, -kParticleSolidInnerQ * z_scale);
    }

    return float3(lateral, -(kParticleSolidInnerQ + sqrt(max(0.0, corner_sq - distance_sq))) * z_scale);
}
