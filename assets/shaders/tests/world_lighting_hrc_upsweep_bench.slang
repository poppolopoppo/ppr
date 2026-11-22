// Microbenchmark for one scalar-HRC upsweep level. Three kernels share the
// production level-6 dispatch geometry (8 probes x 1024 rows x 129 interval
// directions, four quadrant planes) so their times can be compared directly:
//
//   benchStream: one 12-byte load and one 12-byte store per record.
//   benchGather: the paired two/four-child read pattern and a raw 12-byte store.
//   benchTagged: the same gather through the production interval codec
//                (decode, compose, blend, encode).
//
// The read addresses are mip-like (child = 2 * record) rather than the exact
// sheared offsets of the production pyramid; the load count, record count and
// store size match, which is what separates streaming, gather and codec cost.

#include "../world_lighting_hrc_interval.slang"

static const uint kBenchRecords = 8u * 1024u * 129u;

StructuredBuffer<TaggedWords> g_bench_in;
RWStructuredBuffer<TaggedWords> g_bench_out;

uint benchBase(uint3 tid) { return tid.z * kBenchRecords; }

[shader("compute")]
[numthreads(64, 1, 1)]
void benchStream(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= kBenchRecords) return;

    const uint index = benchBase(tid) + tid.x;
    const TaggedWords value = g_bench_in[index];
    // Keep every loaded word live so the load cannot be folded away.
    TaggedWords stored = {value.rg ^ 0x9e3779b9u, value.bc ^ 0x85ebca6bu, value.cc ^ 0xc2b2ae35u};
    g_bench_out[index] = stored;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void benchGather(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= kBenchRecords) return;

    const uint base = benchBase(tid);
    const uint child = 2u * tid.x;
    const TaggedWords a = g_bench_in[base + min(child, kBenchRecords - 1u)];
    const TaggedWords b = g_bench_in[base + min(child + 1u, kBenchRecords - 1u)];
    uint3 sum = uint3(a.rg + b.rg, a.bc + b.bc, a.cc + b.cc);
    if ((tid.x & 1u) != 0u) {
        const TaggedWords c = g_bench_in[base + min(child + 2u, kBenchRecords - 1u)];
        const TaggedWords d = g_bench_in[base + min(child + 3u, kBenchRecords - 1u)];
        sum = (sum + uint3(c.rg + d.rg, c.bc + d.bc, c.cc + d.cc)) >> 2u;
    }

    TaggedWords stored = {sum.x, sum.y, sum.z};
    g_bench_out[base + tid.x] = stored;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void benchTagged(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= kBenchRecords) return;

    const uint base = benchBase(tid);
    const uint record = base + tid.x;
    const uint child = 2u * tid.x;
    const TaggedRay a = decodeTagged(0u, record, g_bench_in[base + min(child, kBenchRecords - 1u)]);
    const TaggedRay b = decodeTagged(0u, record, g_bench_in[base + min(child + 1u, kBenchRecords - 1u)]);
    TaggedRay value = overTagged(a, b);
    if ((tid.x & 1u) != 0u) {
        const TaggedRay c = decodeTagged(0u, record, g_bench_in[base + min(child + 2u, kBenchRecords - 1u)]);
        const TaggedRay d = decodeTagged(0u, record, g_bench_in[base + min(child + 3u, kBenchRecords - 1u)]);
        value = blendTagged(0u, record, value, overTagged(c, d), float2(0.5));
    }

    g_bench_out[record] = encodeTagged(0u, record, value);
}

// Same as benchTagged with the fixed-weight blend the production upsweep now
// uses, isolating the generic weight validation cost.
[shader("compute")]
[numthreads(64, 1, 1)]
void benchTaggedHalf(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= kBenchRecords) return;

    const uint base = benchBase(tid);
    const uint record = base + tid.x;
    const uint child = 2u * tid.x;
    const TaggedRay a = decodeTagged(0u, record, g_bench_in[base + min(child, kBenchRecords - 1u)]);
    const TaggedRay b = decodeTagged(0u, record, g_bench_in[base + min(child + 1u, kBenchRecords - 1u)]);
    TaggedRay value = overTagged(a, b);
    if ((tid.x & 1u) != 0u) {
        const TaggedRay c = decodeTagged(0u, record, g_bench_in[base + min(child + 2u, kBenchRecords - 1u)]);
        const TaggedRay d = decodeTagged(0u, record, g_bench_in[base + min(child + 3u, kBenchRecords - 1u)]);
        value = blendTaggedHalf(value, overTagged(c, d));
    }

    g_bench_out[record] = encodeTagged(0u, record, value);
}

// Trusted variants: the pyramid feeds itself, so decoded values are finite,
// non-negative and in range by construction. These skip the per-record
// validation clamps to expose their cost.
TaggedRay decodeTrusted(TaggedWords words) {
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

TaggedWords encodeTrusted(TaggedRay value) {
    const uint3 l = uint3(packHalf(value.l.r), packHalf(value.l.g), packHalf(value.l.b)) & 0x7fffu;
    const uint cr = encodeDistance(value.t.r, value.o.r);
    const uint cg = encodeDistance(value.t.g, value.o.g);
    const uint cb = encodeDistance(value.t.b, value.o.b);
    return {l.r | (l.g << 16u), l.b | (cr << 16u), cg | (cb << 16u)};
}

[shader("compute")]
[numthreads(64, 1, 1)]
void benchTaggedTrusted(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= kBenchRecords) return;

    const uint base = benchBase(tid);
    const uint record = base + tid.x;
    const uint child = 2u * tid.x;
    const TaggedRay a = decodeTrusted(g_bench_in[base + min(child, kBenchRecords - 1u)]);
    const TaggedRay b = decodeTrusted(g_bench_in[base + min(child + 1u, kBenchRecords - 1u)]);
    TaggedRay value = overTagged(a, b);
    if ((tid.x & 1u) != 0u) {
        const TaggedRay c = decodeTrusted(g_bench_in[base + min(child + 2u, kBenchRecords - 1u)]);
        const TaggedRay d = decodeTrusted(g_bench_in[base + min(child + 3u, kBenchRecords - 1u)]);
        value = blendTaggedHalf(value, overTagged(c, d));
    }

    g_bench_out[record] = encodeTrusted(value);
}

// Distance-coding variant: store t directly (o = 1 - t) with no min/tag
// compare, same 12-byte layout. Isolates the min/tag coding from the half
// pack/unpack cost, which no storage format can avoid.
TaggedWords encodeSimple(TaggedRay value) {
    const uint3 l = uint3(packHalf(value.l.r), packHalf(value.l.g), packHalf(value.l.b));
    const uint tr = packHalf(value.t.r);
    const uint tg = packHalf(value.t.g);
    const uint tb = packHalf(value.t.b);
    return {l.r | (l.g << 16u), l.b | (tr << 16u), tg | (tb << 16u)};
}

TaggedRay decodeSimple(TaggedWords words) {
    TaggedRay ray;
    ray.l = float3(unpackHalf(words.rg & 0xffffu), unpackHalf(words.rg >> 16u), unpackHalf(words.bc & 0xffffu));
    ray.t = float3(unpackHalf(words.bc >> 16u), unpackHalf(words.cc & 0xffffu), unpackHalf(words.cc >> 16u));
    ray.o = 1.0 - ray.t;
    return ray;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void benchTaggedSimple(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= kBenchRecords) return;

    const uint base = benchBase(tid);
    const uint record = base + tid.x;
    const uint child = 2u * tid.x;
    const TaggedRay a = decodeSimple(g_bench_in[base + min(child, kBenchRecords - 1u)]);
    const TaggedRay b = decodeSimple(g_bench_in[base + min(child + 1u, kBenchRecords - 1u)]);
    TaggedRay value = overTagged(a, b);
    if ((tid.x & 1u) != 0u) {
        const TaggedRay c = decodeSimple(g_bench_in[base + min(child + 2u, kBenchRecords - 1u)]);
        const TaggedRay d = decodeSimple(g_bench_in[base + min(child + 3u, kBenchRecords - 1u)]);
        value = blendTaggedHalf(value, overTagged(c, d));
    }

    g_bench_out[record] = encodeSimple(value);
}
