module;
#include "../../../../assets/shaders/terrain_numeric.h"
#include "pP/UnitTest.h"

module engine.tests.core;

import engine.core;
import engine.math;
import std;

namespace pP::tests::detail {
    // ------------------------------------------------------------------
    // math
    // ------------------------------------------------------------------

    namespace Math {
        // ------------------------------------------------------------------
        // canonical terrain contour oracle
        // ------------------------------------------------------------------

        struct ContourXY {
            i32 x;
            i32 y;

            auto operator<=>(const ContourXY &) const = default;
        };

        struct DirectedEdge {
            ContourXY a;
            ContourXY b;
            u32 component;

            auto operator<=>(const DirectedEdge &) const = default;
        };

        using Boundary = std::set<DirectedEdge>;
        using TriangleXY = std::array<ContourXY, 3>;

        constexpr std::array<ContourXY, 4> corners{{{0, 0}, {32, 0}, {32, 32}, {0, 32}}};
        constexpr std::array<ContourXY, 6> lower_left_lobe{{{0, 0}, {16, 0}, {15, 7}, {12, 12}, {7, 15}, {0, 16}}};

        ContourXY contourXY(const u32 index) {
            const auto points = math::contourPoints();
            PPR_TEST_ASSERT(index < points.size());

            const auto point = points[index];
            return {point.m_x32, point.m_y32};
        }

        TriangleXY triangleXY(const math::ContourTriangle triangle) {
            return {contourXY(triangle.m_a), contourXY(triangle.m_b), contourXY(triangle.m_c)};
        }

        constexpr i32 sideOf(const ContourXY a, const ContourXY b, const ContourXY p) {
            return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
        }

        bool contourContains(const math::ContourCase shape, const ContourXY p, const i32 scale = 1) {
            for (const auto triangle: math::contourTriangles(shape)) {
                auto vertices = triangleXY(triangle);
                for (auto &vertex: vertices) {
                    vertex = {vertex.x * scale, vertex.y * scale};
                }

                if (sideOf(vertices[0], vertices[1], p) >= 0 and
                    sideOf(vertices[1], vertices[2], p) >= 0 and
                    sideOf(vertices[2], vertices[0], p) >= 0) {
                    return true;
                }
            }

            return false;
        }

        Boundary fillBoundary(const math::ContourCase shape) {
            Boundary boundary;
            for (const auto triangle: math::contourTriangles(shape)) {
                const auto points = triangleXY(triangle);
                for (std::size_t i = 0; i < points.size(); ++i) {
                    const auto a = points[i];
                    const auto b = points[(i + 1u) % points.size()];
                    if (boundary.erase({b, a, triangle.m_component_bits}) == 0) {
                        PPR_TEST_ASSERT(boundary.insert({a, b, triangle.m_component_bits}).second);
                    }
                }
            }

            return boundary;
        }

        ContourXY transformContourXY(ContourXY point, const u32 turns, const bool reflect) {
            if (reflect) {
                point.x = 32 - point.x;
            }

            for (u32 i = 0; i < turns; ++i) {
                point = {32 - point.y, point.x};
            }

            return point;
        }

        u32 transformCornerBits(const u32 bits, const u32 turns, const bool reflect) {
            u32 result = 0;
            for (u32 i = 0; i < corners.size(); ++i) {
                if ((bits & (1u << i)) != 0) {
                    const auto point = transformContourXY(corners[i], turns, reflect);
                    const auto target = std::ranges::find(corners, point) - corners.begin();
                    result |= 1u << target;
                }
            }

            return result;
        }

        bool separatedByTriangleEdge(const TriangleXY &a, const TriangleXY &b) {
            for (std::size_t i = 0; i < a.size(); ++i) {
                const auto from = a[i];
                const auto to = a[(i + 1u) % a.size()];
                const auto project = [&](const ContourXY point) { return sideOf(from, to, point); };
                const auto [low_a, high_a] = std::ranges::minmax(a | std::views::transform(project));
                const auto [low_b, high_b] = std::ranges::minmax(b | std::views::transform(project));
                if (high_b <= low_a or high_a <= low_b) {
                    return true;
                }
            }

            return false;
        }

        PPR_UNIT_TEST (contour_canonical_words_and_vertex_ranges) {
            const auto words = math::contourWords();
            PPR_TEST_ASSERT(words.size() == 202u and words.size_bytes() == 808u);
            PPR_TEST_ASSERT(math::contourPoints().size() == 20u);

            // Literal ABI words, with the ears clipped starting at LL (or the next vertex after its removal).
            constexpr std::array<u32, 4> lower_left_case{0, 4, 0, 4};
            constexpr std::array<u32, 11> lower_left_points{
                0x0000, 0x0020, 0x2020, 0x2000, 0x0010, 0x1020, 0x2010, 0x1000, 0x070f, 0x0c0c, 0x0f07};
            constexpr std::array<u32, 4> lower_left_triangles{0x01040007, 0x01080407, 0x01090807, 0x01070a09};
            constexpr std::array<u32, 4> lower_left_chords{0x00010804, 0x00010908, 0x00010a09, 0x0001070a};
            constexpr std::array<u32, 4> full_case{64, 2, 52, 0};
            constexpr std::array<u32, 2> full_triangles{0x0f010003, 0x0f030201};

            PPR_TEST_ASSERT(std::ranges::equal(words.subspan(4, 4), lower_left_case));
            PPR_TEST_ASSERT(std::ranges::equal(words.subspan(64, 11), lower_left_points));
            PPR_TEST_ASSERT(std::ranges::equal(words.subspan(84, 4), lower_left_triangles));
            PPR_TEST_ASSERT(std::ranges::equal(words.subspan(150, 4), lower_left_chords));
            PPR_TEST_ASSERT(std::ranges::equal(words.subspan(60, 4), full_case));
            PPR_TEST_ASSERT(std::ranges::equal(words.subspan(148, 2), full_triangles));

            constexpr std::array<u32, 16> triangle_counts{0, 4, 4, 2, 4, 8, 2, 6, 4, 2, 8, 6, 2, 6, 6, 2};
            constexpr std::array<u32, 16> chord_counts{0, 4, 4, 1, 4, 8, 1, 4, 4, 1, 8, 4, 1, 4, 4, 0};
            u32 triangles = 0;
            u32 chords = 0;
            u32 vertices = 0;
            for (u32 mask = 0; mask < 16u; ++mask) {
                const auto shape = math::contourCase(mask);
                const u32 count = 3u * (triangle_counts[mask] + 2u * chord_counts[mask]);
                PPR_TEST_ASSERT(shape.m_first_triangle == triangles and shape.m_first_edge == chords);
                PPR_TEST_ASSERT(math::contourTriangles(shape).size() == triangle_counts[mask]);
                PPR_TEST_ASSERT(math::contourChords(shape).size() == chord_counts[mask]);
                PPR_TEST_ASSERT(shape.startVertex() == vertices and shape.vertexCount() == count);

                triangles += triangle_counts[mask];
                chords += chord_counts[mask];
                vertices += count;
            }

            PPR_TEST_ASSERT(triangles == 66u and chords == 52u);
            PPR_TEST_ASSERT(vertices == 510u and vertices * 16u == 8160u);
        };

        PPR_UNIT_TEST (contour_all_cases_have_exact_area_and_oriented_boundaries) {
            i32 lobe_area2 = 0;
            for (std::size_t i = 0; i < lower_left_lobe.size(); ++i) {
                lobe_area2 += sideOf({0, 0}, lower_left_lobe[i], lower_left_lobe[(i + 1u) % lower_left_lobe.size()]);
            }

            constexpr i32 full_area2 = 2 * 32 * 32;
            PPR_TEST_ASSERT(lobe_area2 * 64 == 13 * full_area2);

            for (u32 mask = 0; mask < 16u; ++mask) {
                const bool saddle = mask == 5u or mask == 10u;
                const auto shape = math::contourCase(mask);
                i32 area2 = 0;
                for (const auto triangle: math::contourTriangles(shape)) {
                    const auto points = triangleXY(triangle);
                    const i32 triangle_area2 = sideOf(points[0], points[1], points[2]);
                    PPR_TEST_ASSERT(triangle_area2 > 0);
                    PPR_TEST_ASSERT(
                        saddle ? std::has_single_bit(triangle.m_component_bits) : triangle.m_component_bits == mask);
                    PPR_TEST_ASSERT((triangle.m_component_bits & ~mask) == 0);

                    for (const u32 id: {triangle.m_a, triangle.m_b, triangle.m_c}) {
                        PPR_TEST_ASSERT(id >= 4u or (triangle.m_component_bits & (1u << id)) != 0);
                    }

                    area2 += triangle_area2;
                }

                const std::array<i32, 5> areas{0, lobe_area2, full_area2 / 2, full_area2 - lobe_area2, full_area2};
                const auto occupied = static_cast<std::size_t>(std::popcount(mask));
                PPR_TEST_ASSERT(area2 == (saddle ? 2 * lobe_area2 : areas[occupied]));
                if (saddle) {
                    PPR_TEST_ASSERT(not contourContains(shape, {16, 16}));
                }

                Boundary expected;
                for (const auto chord: math::contourChords(shape)) {
                    const auto a = contourXY(chord.m_a);
                    const auto b = contourXY(chord.m_b);
                    PPR_TEST_ASSERT(expected.insert({a, b, chord.m_component_bits}).second);
                    PPR_TEST_ASSERT(chord.m_reserved == 0);

                    // Offset from the midpoint to either side by one scaled edge normal.
                    const ContourXY mid{64 * (a.x + b.x), 64 * (a.y + b.y)};
                    const ContourXY left{a.y - b.y, b.x - a.x};
                    PPR_TEST_ASSERT(contourContains(shape, {mid.x + left.x, mid.y + left.y}, 128));
                    PPR_TEST_ASSERT(not contourContains(shape, {mid.x - left.x, mid.y - left.y}, 128));
                }

                for (u32 corner = 0; corner < corners.size(); ++corner) {
                    const u32 next = (corner + 1u) % 4u;
                    const u32 from_bit = mask & (1u << corner);
                    const u32 to_bit = mask & (1u << next);
                    const auto a = corners[corner];
                    const auto b = corners[next];
                    const ContourXY mid{(a.x + b.x) / 2, (a.y + b.y) / 2};

                    PPR_TEST_ASSERT(contourContains(shape, a) == (from_bit != 0));
                    if (from_bit != 0 or to_bit != 0) {
                        expected.insert(
                            {from_bit != 0 ? a : mid, to_bit != 0 ? b : mid, saddle ? from_bit | to_bit : mask});
                    }
                }

                PPR_TEST_ASSERT(fillBoundary(shape) == expected);
            }

            // The x+y supports of the two lobes in case 5 are 24 and 40, attained
            // at (12,12) and (20,20). The separation is 16 / (32 sqrt(2)) cells.
            i32 ll_support = 0;
            i32 ur_support = 64;
            for (const auto edge: fillBoundary(math::contourCase(5u))) {
                const i32 projection = edge.a.x + edge.a.y;
                if (edge.component == 1u) {
                    ll_support = std::max(ll_support, projection);
                } else {
                    ur_support = std::min(ur_support, projection);
                }
            }

            PPR_TEST_ASSERT(ll_support == 24 and ur_support == 40);
        };

        PPR_UNIT_TEST (contour_symmetry_and_monotone_coverage) {
            std::array<Boundary, 16> boundaries;
            for (u32 mask = 0; mask < boundaries.size(); ++mask) {
                boundaries[mask] = fillBoundary(math::contourCase(mask));
            }

            for (u32 mask = 0; mask < boundaries.size(); ++mask) {
                if (mask != 5u and mask != 10u) {
                    const auto shape = math::contourCase(mask);
                    const auto opposite = math::contourChords(math::contourCase(mask ^ 15u));
                    PPR_TEST_ASSERT(math::contourChords(shape).size() == opposite.size());
                    for (const auto chord: math::contourChords(shape)) {
                        PPR_TEST_ASSERT(std::ranges::any_of(opposite, [&](const auto other) {
                            return chord.m_a == other.m_b and chord.m_b == other.m_a;
                        }));
                    }
                }

                for (const bool reflect: {false, true}) {
                    for (u32 turns = 0; turns < 4u; ++turns) {
                        Boundary transformed;
                        for (const auto edge: boundaries[mask]) {
                            const auto a = transformContourXY(edge.a, turns, reflect);
                            const auto b = transformContourXY(edge.b, turns, reflect);
                            transformed.insert(
                                {reflect ? b : a, reflect ? a : b,
                                    transformCornerBits(edge.component, turns, reflect)});
                        }

                        PPR_TEST_ASSERT(transformed == boundaries[transformCornerBits(mask, turns, reflect)]);
                    }
                }

                for (u32 bit = 1; bit < 16u; bit <<= 1u) {
                    if ((mask & bit) != 0 or mask == 0) {
                        continue;
                    }

                    const u32 more = mask | bit;
                    if (more == 5u or more == 10u) {
                        // Adding a diagonal corner leaves the original component's boundary intact.
                        Boundary retained;
                        for (const auto edge: boundaries[more]) {
                            if (edge.component == mask) {
                                retained.insert(edge);
                            }
                        }

                        PPR_TEST_ASSERT(retained == boundaries[mask]);
                        continue;
                    }

                    // For a nonsaddle the bitwise complement tiles exactly the space outside the fill.
                    // Triangle-separating axes check the entire area, including sub-32nd slivers.
                    const auto removed = math::contourTriangles(math::contourCase(more ^ 15u));
                    for (const auto triangle: math::contourTriangles(math::contourCase(mask))) {
                        const auto a = triangleXY(triangle);
                        for (const auto outside: removed) {
                            const auto b = triangleXY(outside);
                            PPR_TEST_ASSERT(separatedByTriangleEdge(a, b) or separatedByTriangleEdge(b, a));
                        }
                    }
                }
            }
        };

        struct SeamEnd {
            ContourXY point;
            i32 direction;
        };

        std::optional<SeamEnd> seamEnd(const u32 mask, const u32 axis, const i32 side) {
            const auto axis_value = [axis](const ContourXY p) { return axis == 0u ? p.x : p.y; };
            std::optional<SeamEnd> end;
            for (const auto chord: math::contourChords(math::contourCase(mask))) {
                const auto a = contourXY(chord.m_a);
                const auto b = contourXY(chord.m_b);
                const bool starts = axis_value(a) == side;
                const bool finishes = axis_value(b) == side;
                if (starts or finishes) {
                    PPR_TEST_ASSERT(starts != finishes and not end);
                    end = starts ? SeamEnd{a, 1} : SeamEnd{b, -1};
                }
            }

            return end;
        }

        PPR_UNIT_TEST (contour_saddles_are_disconnected_and_neighbour_edges_agree) {
            constexpr std::array<ContourXY, 4> dual_origins{{{-1, -1}, {14, 14}, {126, 126}, {127, 127}}};
            for (u32 axis = 0; axis < 2u; ++axis) {
                for (u32 a = 0; a < 16u; ++a) {
                    const u32 side_a = axis == 0u ? (a >> 1u) & 3u : ((a >> 3u) & 1u) | ((a >> 1u) & 2u);
                    const auto end_a = seamEnd(a, axis, 32);
                    PPR_TEST_ASSERT(end_a.has_value() == std::has_single_bit(side_a));

                    for (u32 b = 0; b < 16u; ++b) {
                        const u32 side_b = axis == 0u ? (b & 1u) | ((b >> 2u) & 2u) : b & 3u;
                        if (side_a != side_b) {
                            continue;
                        }

                        const auto end_b = seamEnd(b, axis, 0);
                        PPR_TEST_ASSERT(end_b.has_value() == end_a.has_value());
                        if (not end_a) {
                            continue;
                        }

                        PPR_TEST_ASSERT(end_a->direction == -end_b->direction);
                        for (const auto dual: dual_origins) {
                            const ContourXY next{dual.x + (axis == 0u), dual.y + (axis == 1u)};
                            const ContourXY key_a{32 * dual.x + 16 + end_a->point.x, 32 * dual.y + 16 + end_a->point.y};
                            const ContourXY key_b{32 * next.x + 16 + end_b->point.x, 32 * next.y + 16 + end_b->point.y};
                            const ContourXY expected{
                                32 * (dual.x + 1) + (axis == 0u ? 16 : 0), 32 * (dual.y + 1) + (axis == 1u ? 16 : 0)};
                            PPR_TEST_ASSERT(key_a == key_b);
                            PPR_TEST_ASSERT(key_a == expected);
                        }
                    }
                }
            }
        };

        PPR_UNIT_TEST (terrain_signed_address_and_finite_rim) {
            constexpr auto h = 0.25f;
            constexpr int extent = 2;
            PPR_TEST_ASSERT(pprTerrainDualAddress(-100.0f, h, extent) == -1);
            PPR_TEST_ASSERT(pprTerrainDualAddress(0.0f, h, extent) == -1);
            PPR_TEST_ASSERT(pprTerrainDualAddress(std::nextafter(0.125f, 0.0f), h, extent) == -1);
            PPR_TEST_ASSERT(pprTerrainDualAddress(0.125f, h, extent) == 0);
            PPR_TEST_ASSERT(pprTerrainDualAddress(0.375f, h, extent) == 1);
            PPR_TEST_ASSERT(pprTerrainDualAddress(0.5f, h, extent) == 1);
            PPR_TEST_ASSERT(pprTerrainDualAddress(100.0f, h, extent) == 1);

            // All four real samples are empty. In row-major dual order, the protected virtual
            // samples give masks 11,3,7 / 9,0,6 / 13,12,14 (including the word-7/8 seam).
            constexpr std::array<u32, 2> words{0xcd60973bu, 0xeu};
            constexpr std::array<u32, 9> masks{11, 3, 7, 9, 0, 6, 13, 12, 14};
            for (u32 k = 0; k < masks.size(); ++k) {
                PPR_TEST_ASSERT(pprTerrainCaseNibble(words[k >> 3u], k) == masks[k]);
            }

            const auto solid_at = [&](const ContourXY fine32) {
                const i32 dx = pprTerrainDualAddress(static_cast<float>(fine32.x) / 32.0f, 1.0f, extent);
                const i32 dy = pprTerrainDualAddress(static_cast<float>(fine32.y) / 32.0f, 1.0f, extent);
                const auto k = static_cast<u32>((dy + 1) * 3 + dx + 1);
                const u32 mask = pprTerrainCaseNibble(words[k >> 3u], k);
                return contourContains(math::contourCase(mask), {fine32.x - 32 * dx - 16, fine32.y - 32 * dy - 16});
            };

            PPR_TEST_ASSERT(solid_at({0, 0}) and solid_at({64, 64}));
            PPR_TEST_ASSERT(solid_at({-16, 32}) and solid_at({80, 32}));
            PPR_TEST_ASSERT(solid_at({32, -16}) and solid_at({32, 80}));
            PPR_TEST_ASSERT(not solid_at({-17, 32}) and not solid_at({81, 32}));
            PPR_TEST_ASSERT(not solid_at({32, -17}) and not solid_at({32, 81}));
            PPR_TEST_ASSERT(not solid_at({1, 32}) and not solid_at({32, 63}));
            PPR_TEST_ASSERT(not solid_at({32, 32}));
        };

        // ------------------------------------------------------------------
        // rounding and conversion
        // ------------------------------------------------------------------

        PPR_UNIT_TEST (scalar_rounding_to_int) {
            static_assert(std::same_as<decltype(ceilToInt(1.0f)), i32>);
            static_assert(std::same_as<decltype(floorToInt(1.0f)), i32>);
            static_assert(std::same_as<decltype(roundToInt(1.0f)), i32>);
            static_assert(std::same_as<decltype(truncToInt(1.0f)), i32>);

            PPR_TEST_ASSERT(ceilToInt(-1.25f) == -1);
            PPR_TEST_ASSERT(floorToInt(-1.25f) == -2);
            PPR_TEST_ASSERT(roundToInt(-1.5f) == -2);
            PPR_TEST_ASSERT(roundToInt(2.5f) == 3);
            PPR_TEST_ASSERT(roundToInt(-2.5f) == -3);
            PPR_TEST_ASSERT(truncToInt(-1.75f) == -1);
        };

        PPR_UNIT_TEST (scalar_rounding_to_uint) {
            static_assert(std::same_as<decltype(ceilToUInt(1.0f)), u32>);
            static_assert(std::same_as<decltype(floorToUInt(1.0f)), u32>);
            static_assert(std::same_as<decltype(roundToUInt(1.0f)), u32>);
            static_assert(std::same_as<decltype(truncToUInt(1.0f)), u32>);

            PPR_TEST_ASSERT(ceilToUInt(1.25f) == 2u);
            PPR_TEST_ASSERT(floorToUInt(1.25f) == 1u);
            PPR_TEST_ASSERT(roundToUInt(1.5f) == 2u);
            PPR_TEST_ASSERT(roundToUInt(2.5f) == 3u);
            PPR_TEST_ASSERT(truncToUInt(1.75f) == 1u);
        };

        PPR_UNIT_TEST (float2_rounding_to_int) {
            const float2 value{-1.25f, 1.75f};

            const int2 ceil_value = ceilToInt<float, 2>(value);
            const int2 floor_value = floorToInt<float, 2>(value);
            const int2 round_value = roundToInt<float, 2>(value);
            const int2 trunc_value = truncToInt<float, 2>(value);

            PPR_TEST_ASSERT(ceil_value.x == -1 and ceil_value.y == 2);
            PPR_TEST_ASSERT(floor_value.x == -2 and floor_value.y == 1);
            PPR_TEST_ASSERT(round_value.x == -1 and round_value.y == 2);
            PPR_TEST_ASSERT(trunc_value.x == -1 and trunc_value.y == 1);
        };

        PPR_UNIT_TEST (float3_rounding_to_uint) {
            const float3 value{1.25f, 2.75f, 3.5f};

            const uint3 ceil_value = ceilToUInt<float, 3>(value);
            const uint3 floor_value = floorToUInt<float, 3>(value);
            const uint3 round_value = roundToUInt<float, 3>(value);
            const uint3 trunc_value = truncToUInt<float, 3>(value);

            PPR_TEST_ASSERT(ceil_value.x == 2u and ceil_value.y == 3u and ceil_value.z == 4u);
            PPR_TEST_ASSERT(floor_value.x == 1u and floor_value.y == 2u and floor_value.z == 3u);
            PPR_TEST_ASSERT(round_value.x == 1u and round_value.y == 3u and round_value.z == 4u);
            PPR_TEST_ASSERT(trunc_value.x == 1u and trunc_value.y == 2u and trunc_value.z == 3u);
        };

        PPR_UNIT_TEST (float4_rounding) {
            const float4 signed_value{-1.25f, -2.75f, 3.5f, 4.25f};
            const float4 unsigned_value{1.25f, 2.75f, 3.5f, 4.25f};
            const float4 signed_tie_value{2.5f, -2.5f, 0.0f, 0.0f};
            const float4 unsigned_tie_value{2.5f, 0.0f, 0.0f, 0.0f};

            const int4 signed_ceil = ceilToInt<float, 4>(signed_value);
            const int4 signed_floor = floorToInt<float, 4>(signed_value);
            const int4 signed_round = roundToInt<float, 4>(signed_value);
            const int4 signed_trunc = truncToInt<float, 4>(signed_value);
            const uint4 unsigned_ceil = ceilToUInt<float, 4>(unsigned_value);
            const uint4 unsigned_floor = floorToUInt<float, 4>(unsigned_value);
            const uint4 unsigned_round = roundToUInt<float, 4>(unsigned_value);
            const uint4 unsigned_trunc = truncToUInt<float, 4>(unsigned_value);
            const int4 signed_tie_round = roundToInt<float, 4>(signed_tie_value);
            const uint4 unsigned_tie_round = roundToUInt<float, 4>(unsigned_tie_value);

            PPR_TEST_ASSERT(signed_ceil.x == -1 and signed_ceil.y == -2 and signed_ceil.z == 4 and signed_ceil.w == 5);
            PPR_TEST_ASSERT(
                signed_floor.x == -2 and signed_floor.y == -3 and signed_floor.z == 3 and signed_floor.w == 4);
            PPR_TEST_ASSERT(
                signed_round.x == -1 and signed_round.y == -3 and signed_round.z == 4 and signed_round.w == 4);
            PPR_TEST_ASSERT(
                signed_trunc.x == -1 and signed_trunc.y == -2 and signed_trunc.z == 3 and signed_trunc.w == 4);
            PPR_TEST_ASSERT(
                unsigned_ceil.x == 2u and unsigned_ceil.y == 3u and unsigned_ceil.z == 4u and unsigned_ceil.w == 5u);
            PPR_TEST_ASSERT(
                unsigned_floor.x == 1u and
                unsigned_floor.y == 2u and
                unsigned_floor.z == 3u and
                unsigned_floor.w == 4u);
            PPR_TEST_ASSERT(
                unsigned_round.x == 1u and
                unsigned_round.y == 3u and
                unsigned_round.z == 4u and
                unsigned_round.w == 4u);
            PPR_TEST_ASSERT(
                unsigned_trunc.x == 1u and
                unsigned_trunc.y == 2u and
                unsigned_trunc.z == 3u and
                unsigned_trunc.w == 4u);
            PPR_TEST_ASSERT(signed_tie_round.x == 3 and signed_tie_round.y == -3);
            PPR_TEST_ASSERT(unsigned_tie_round.x == 3u);
        };

        PPR_UNIT_TEST (double_rounding_fallbacks) {
            const double2 signed_value{-1.25, 2.75};
            const double4 unsigned_value{1.25, 2.75, 3.5, 4.25};

            const int2 signed_ceil = ceilToInt<double, 2>(signed_value);
            const int2 signed_floor = floorToInt<double, 2>(signed_value);
            const int2 signed_round = roundToInt<double, 2>(signed_value);
            const int2 signed_trunc = truncToInt<double, 2>(signed_value);
            const uint4 unsigned_ceil = ceilToUInt<double, 4>(unsigned_value);
            const uint4 unsigned_floor = floorToUInt<double, 4>(unsigned_value);
            const uint4 unsigned_round = roundToUInt<double, 4>(unsigned_value);
            const uint4 unsigned_trunc = truncToUInt<double, 4>(unsigned_value);

            PPR_TEST_ASSERT(signed_ceil.x == -1 and signed_ceil.y == 3);
            PPR_TEST_ASSERT(signed_floor.x == -2 and signed_floor.y == 2);
            PPR_TEST_ASSERT(signed_round.x == -1 and signed_round.y == 3);
            PPR_TEST_ASSERT(signed_trunc.x == -1 and signed_trunc.y == 2);
            PPR_TEST_ASSERT(
                unsigned_ceil.x == 2u and unsigned_ceil.y == 3u and unsigned_ceil.z == 4u and unsigned_ceil.w == 5u);
            PPR_TEST_ASSERT(
                unsigned_floor.x == 1u and
                unsigned_floor.y == 2u and
                unsigned_floor.z == 3u and
                unsigned_floor.w == 4u);
            PPR_TEST_ASSERT(
                unsigned_round.x == 1u and
                unsigned_round.y == 3u and
                unsigned_round.z == 4u and
                unsigned_round.w == 4u);
            PPR_TEST_ASSERT(
                unsigned_trunc.x == 1u and
                unsigned_trunc.y == 2u and
                unsigned_trunc.z == 3u and
                unsigned_trunc.w == 4u);
        };

        PPR_UNIT_TEST (to_float_from_integral_vectors) {
            const int4 signed_value{-1, 2, -3, 4};
            const uint4 unsigned_value{1u, 2u, 3u, 4u};
            math::Vector<i32, 5> fallback_value{};
            fallback_value[0] = -1;
            fallback_value[1] = 2;
            fallback_value[2] = -3;
            fallback_value[3] = 4;
            fallback_value[4] = -5;

            const float4 signed_float = toFloat<int, 4u>(signed_value);
            const float4 unsigned_float = toFloat<u32, 4u>(unsigned_value);
            const math::Vector<float, 5> fallback_float = toFloat<i32, 5u>(fallback_value);

            PPR_TEST_ASSERT(
                signed_float.x == -1.0f and
                signed_float.y == 2.0f and
                signed_float.z == -3.0f and
                signed_float.w == 4.0f);
            PPR_TEST_ASSERT(
                unsigned_float.x == 1.0f and
                unsigned_float.y == 2.0f and
                unsigned_float.z == 3.0f and
                unsigned_float.w == 4.0f);
            PPR_TEST_ASSERT(
                fallback_float[0] == -1.0f and
                fallback_float[1] == 2.0f and
                fallback_float[2] == -3.0f and
                fallback_float[3] == 4.0f and
                fallback_float[4] == -5.0f);
        };

        PPR_UNIT_TEST (generic_vector_rounding_fallback) {
            math::Vector<float, 5> value{};
            value[0] = -1.25f;
            value[1] = -2.75f;
            value[2] = 3.5f;
            value[3] = 4.25f;
            value[4] = 5.75f;
            const math::Vector<i32, 5> result = truncToInt<float, 5>(value);

            PPR_TEST_ASSERT(
                result[0] == -1 and result[1] == -2 and result[2] == 3 and result[3] == 4 and result[4] == 5);
        };
    }
} // namespace pP::tests::detail

namespace pP::tests {
    const UnitTest math = UnitTest::Named("math") / [](UnitTest::IRun &_) -> void {
        _.recurse({
            detail::Math::scalar_rounding_to_int,
            detail::Math::scalar_rounding_to_uint,
            detail::Math::float2_rounding_to_int,
            detail::Math::float3_rounding_to_uint,
            detail::Math::float4_rounding,
            detail::Math::double_rounding_fallbacks,
            detail::Math::to_float_from_integral_vectors,
            detail::Math::generic_vector_rounding_fallback,
            detail::Math::contour_canonical_words_and_vertex_ranges,
            detail::Math::contour_all_cases_have_exact_area_and_oriented_boundaries,
            detail::Math::contour_symmetry_and_monotone_coverage,
            detail::Math::contour_saddles_are_disconnected_and_neighbour_edges_agree,
            detail::Math::terrain_signed_address_and_finite_rim,
        });
    };

    const UnitTest &mathTests() noexcept {
        return math;
    }
} // namespace pP::tests
