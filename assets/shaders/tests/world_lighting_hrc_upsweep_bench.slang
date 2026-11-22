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
