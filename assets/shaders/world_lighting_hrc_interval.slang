#ifndef PPR_WORLD_LIGHTING_HRC_INTERVAL_SLANG
#define PPR_WORLD_LIGHTING_HRC_INTERVAL_SLANG

#include "world_lighting_codec.slang"
#include "numeric_status.slang"

// GPU ABI: three uint32 words, low half first. Only distance words use tags.
struct TaggedWords {
    uint rg;
    uint bc;
    uint cc;
};

struct TaggedRay {
    float3 l;
    float3 t;
    float3 o;
};

bool unitOptics(float3 value) {
    return all(isfinite(value)) && all(value >= 0.0) && all(value <= 1.0);
}

uint encodeDistance(float t, float o) {
    const bool upper = t > 0.5;
    const uint magnitude = packHalf(upper ? o : t) & 0x7fffu;
    return magnitude | (upper && magnitude != 0x3800u ? 0x8000u : 0u);
}

bool decodeDistance(uint raw, out float t, out float o) {
    const uint magnitude = raw & 0x7fffu;
    const bool upper = (raw & 0x8000u) != 0u;
    t = 0.0;
    o = 1.0;
    if (magnitude > 0x3800u || (upper && magnitude == 0x3800u)) return false;

    const float d = unpackHalf(magnitude);
    t = upper ? 1.0 - d : d;
    o = upper ? d : 1.0 - d;
    return true;
}

TaggedRay referenceT(float3 l, float3 t) {
    TaggedRay value = {l, t, 1.0 - t};
    return value;
}

uint hrcRadianceCategory(float3 l) {
    if (!all(isfinite(l)) || any(l < 0.0)) return 1u;
    return any(l > 65504.0) ? 2u : 0u;
}

TaggedWords encodeTagged(uint record, uint index, TaggedRay value) {
    TaggedRay stored = value;
    stored.l = select(isfinite(stored.l), clamp(stored.l, float3(0.0), float3(65504.0)), float3(0.0));
    stored.t = select(isfinite(stored.t), clamp(stored.t, float3(0.0), float3(1.0)), float3(1.0));
    stored.o = select(isfinite(stored.o), clamp(stored.o, float3(0.0), float3(1.0)), float3(0.0));

    const uint3 l = uint3(packHalf(stored.l.r), packHalf(stored.l.g), packHalf(stored.l.b)) & 0x7fffu;
    const uint cr = encodeDistance(stored.t.r, stored.o.r);
    const uint cg = encodeDistance(stored.t.g, stored.o.g);
    const uint cb = encodeDistance(stored.t.b, stored.o.b);
    TaggedWords words = {l.r | (l.g << 16u), l.b | (cr << 16u), cg | (cb << 16u)};
    return words;
}

// Strict qualification helpers. Production storage clamps malformed inputs so
// a single bad authoring value cannot abort a frame; the codec fixtures still
// assert the original invalid/range contract through these checks.
bool strictTaggedRay(uint record, uint index, TaggedRay value) {
    const uint radiance = hrcRadianceCategory(value.l);
    const bool invalid = !unitOptics(value.t) || !unitOptics(value.o) || radiance == 1u;
    if (invalid || radiance == 2u) {
        numericRecordFailure(record, invalid ? kNumericInvalidState : kNumericRangeError, index);
        return false;
    }
    return true;
}

bool strictTaggedWords(uint record, uint index, TaggedWords words) {
    TaggedRay ray;
    ray.l = float3(unpackHalf(words.rg & 0xffffu), unpackHalf(words.rg >> 16u), unpackHalf(words.bc & 0xffffu));
    const bool valid_r = decodeDistance(words.bc >> 16u, ray.t.r, ray.o.r);
    const bool valid_g = decodeDistance(words.cc & 0xffffu, ray.t.g, ray.o.g);
    const bool valid_b = decodeDistance(words.cc >> 16u, ray.t.b, ray.o.b);
    if (!valid_r || !valid_g || !valid_b || hrcRadianceCategory(ray.l) != 0u) {
        numericRecordFailure(record, kNumericInvalidState, index);
        return false;
    }
    return true;
}

TaggedRay decodeTagged(uint record, uint index, TaggedWords words) {
    TaggedRay ray;
    ray.l = float3(unpackHalf(words.rg & 0xffffu), unpackHalf(words.rg >> 16u), unpackHalf(words.bc & 0xffffu));
    ray.t = float3(1.0);
    ray.o = float3(0.0);
    float tr = 1.0;
    float or_ = 0.0;
    if (decodeDistance(words.bc >> 16u, tr, or_)) {
        ray.t.r = tr;
        ray.o.r = or_;
    }
    if (decodeDistance(words.cc & 0xffffu, tr, or_)) {
        ray.t.g = tr;
        ray.o.g = or_;
    }
    if (decodeDistance(words.cc >> 16u, tr, or_)) {
        ray.t.b = tr;
        ray.o.b = or_;
    }
    if (hrcRadianceCategory(ray.l) != 0u) {
        ray.l = float3(0.0);
    }
    return ray;
}


// Pyramid-internal trusted paths. Values stored by encodeTagged are already
// clamped finite radiance/opacity, so the strict category and validity
// branches cannot fire on data the cascade itself produced. The trace and the
// scene-facing writes keep the strict paths.
TaggedRay decodeTaggedTrusted(TaggedWords words) {
    TaggedRay ray;
    ray.l = float3(unpackHalf(words.rg & 0xffffu), unpackHalf(words.rg >> 16u), unpackHalf(words.bc & 0xffffu));
    ray.t = float3(1.0);
    ray.o = float3(0.0);
    float tr = 1.0;
    float or_ = 0.0;
    if (decodeDistance(words.bc >> 16u, tr, or_)) {
        ray.t.r = tr;
        ray.o.r = or_;
    }
    if (decodeDistance(words.cc & 0xffffu, tr, or_)) {
        ray.t.g = tr;
        ray.o.g = or_;
    }
    if (decodeDistance(words.cc >> 16u, tr, or_)) {
        ray.t.b = tr;
        ray.o.b = or_;
    }
    return ray;
}

TaggedWords encodeTaggedTrusted(TaggedRay value) {
    const float3 radiance = clamp(value.l, float3(0.0), float3(65504.0));
    const uint3 l = uint3(packHalf(radiance.r), packHalf(radiance.g), packHalf(radiance.b)) & 0x7fffu;
    const uint cr = encodeDistance(value.t.r, value.o.r);
    const uint cg = encodeDistance(value.t.g, value.o.g);
    const uint cb = encodeDistance(value.t.b, value.o.b);
    return {l.r | (l.g << 16u), l.b | (cr << 16u), cg | (cb << 16u)};
}
TaggedRay overTagged(TaggedRay near, TaggedRay far) {
    TaggedRay value = {near.l + near.t * far.l, near.t * far.t, near.o + near.t * far.o};
    return value;
}

TaggedRay blendTagged(uint record, uint index, TaggedRay a, TaggedRay b, float2 weights) {
    if (!all(isfinite(weights)) || any(weights < 0.0) || dot(weights, float2(1.0)) != 1.0) {
        numericRecordFailure(record, kNumericInvalidState, index);
        return referenceT(float3(0.0), float3(0.0));
    }
    TaggedRay value = {
        weights.x * a.l + weights.y * b.l, weights.x * a.t + weights.y * b.t,
        weights.x * a.o + weights.y * b.o
    };
    return value;
}

// Fixed equal-weight blend for the upsweep's paired children. The weights are
// compile-time 0.5/0.5, so the generic weight validation cannot fail here and
// is not paid per record.
TaggedRay blendTaggedHalf(TaggedRay a, TaggedRay b) {
    TaggedRay value = {0.5 * (a.l + b.l), 0.5 * (a.t + b.t), 0.5 * (a.o + b.o)};
    return value;
}

// Source is asymptotic radiance, not an emission density. A zero-sigma
// channel therefore contributes no radiance; no fill factor is applied here.
// The traversal never stops on a transmittance threshold; this only bounds the
// arithmetic. A stored 1024/cell clamped to 32 still encodes to zero T for a
// full cell while a short grazing chord remains representable.
static const float kHrcMaxCellOpticalDepth = 32.0;

TaggedRay integrateCell(float3 sigma, float3 source, float length, bool opaque) {
    if (length == 0.0) return referenceT(float3(0.0), float3(1.0));
    if (opaque) return referenceT(source, float3(0.0));

    // -expm1(-x) through x^5; alternating-series error below 2e-14
    // at the 1/64 cutoff. The weak cells must not subtract T from 1.
    const float3 x = min(sigma * length, float3(kHrcMaxCellOpticalDepth));
    const float3 t = exp(-x);
    const float3 series = x * (1.0 + x * (-0.5 + x * (1.0 / 6.0 + x * (-1.0 / 24.0 + x / 120.0))));
    const float3 o = select(x <= 0.015625, series, 1.0 - t);
    TaggedRay value = {source * o, t, o};
    return value;
}

#endif
