module;
#include "pP/Macros.h"

module engine.math;

import engine.core;
import std;

namespace pP::math {
    namespace {
        // ------------------------------------------------------------------
        // integer contour construction
        // ------------------------------------------------------------------

        struct XY32 {
            i32 x;
            i32 y;
        };

        struct ContourLoop {
            std::array<u32, 8> ids{};
            u32 size{};
        };

        constexpr void requireContour(const bool condition) {
            if (not condition) {
                std::unreachable(); // Invalid topology cannot initialize the constexpr table.
            }
        }

        constexpr u32 packRecord(const u32 a, const u32 b, const u32 c, const u32 d) noexcept {
            return a | (b << 8u) | (c << 16u) | (d << 24u);
        }

        constexpr u32 packPoint(const XY32 p) noexcept {
            return packRecord(static_cast<u32>(p.x), static_cast<u32>(p.y), 0u, 0u);
        }

        constexpr XY32 unpackPoint(const u32 word) noexcept {
            const auto record = std::bit_cast<ContourPoint>(word);
            return {record.m_x32, record.m_y32};
        }

        constexpr i32 crossXY(const XY32 a, const XY32 b, const XY32 c) noexcept {
            return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
        }

        constexpr bool inClosedTriangle(const XY32 a, const XY32 b, const XY32 c, const XY32 p) noexcept {
            return crossXY(a, b, p) >= 0 and crossXY(b, c, p) >= 0 and crossXY(c, a, p) >= 0;
        }

        constexpr bool edgesIntersect(const XY32 a, const XY32 b, const XY32 c, const XY32 d) noexcept {
            return std::min(a.x, b.x) <= std::max(c.x, d.x) and
                   std::min(c.x, d.x) <= std::max(a.x, b.x) and
                   std::min(a.y, b.y) <= std::max(c.y, d.y) and
                   std::min(c.y, d.y) <= std::max(a.y, b.y) and
                   crossXY(a, b, c) * crossXY(a, b, d) <= 0 and
                   crossXY(c, d, a) * crossXY(c, d, b) <= 0;
        }

        struct ContourBuilder {
            std::array<u32, 202> words{};
            u32 points{};
            u32 triangles{};
            u32 chords{};

            constexpr XY32 point(const u32 id) const noexcept {
                return unpackPoint(words[contour_point_word_offset + id]);
            }

            constexpr u32 internPoint(const XY32 p) {
                const u32 word = packPoint(p);
                for (u32 id = 0; id < points; ++id) {
                    if (words[contour_point_word_offset + id] == word) {
                        return id;
                    }
                }

                requireContour(points < 20u);
                words[contour_point_word_offset + points] = word;
                return points++;
            }

            constexpr void appendChord(const u32 a, const u32 b, const u32 component) {
                requireContour(chords < 52u);
                words[contour_chord_word_offset + chords++] = packRecord(a, b, component, 0u);
            }

            constexpr void appendExposedPath(ContourLoop &loop, const u32 a, const u32 b, const u32 component) {
                if ((a + 2u) % 4u == b % 4u) {
                    appendChord(a, b, component);
                    return;
                }

                const auto start = point(a);
                const auto end = point(b);
                u32 previous = a;
                for (i32 i = 1; i < 4; ++i) {
                    const i32 j = 4 - i;
                    const i32 control_weighted = 2 * i * j * 16;
                    const i32 x = j * j * start.x + control_weighted + i * i * end.x;
                    const i32 y = j * j * start.y + control_weighted + i * i * end.y;
                    requireContour(x % 16 == 0 and y % 16 == 0);

                    const u32 next = internPoint({x / 16, y / 16});
                    requireContour(loop.size < loop.ids.size());
                    loop.ids[loop.size++] = next;
                    appendChord(previous, next, component);
                    previous = next;
                }

                appendChord(previous, b, component);
            }

            constexpr i32 checkLoop(const ContourLoop &loop) const {
                i32 area = 0;
                for (u32 i = 0; i < loop.size; ++i) {
                    const auto a = point(loop.ids[i]);
                    const auto b = point(loop.ids[(i + 1u) % loop.size]);
                    area += a.x * b.y - a.y * b.x;

                    for (u32 j = i + 2u; j < loop.size; ++j) {
                        const u32 next_j = (j + 1u) % loop.size;
                        if (next_j != i) {
                            requireContour(not edgesIntersect(a, b, point(loop.ids[j]), point(loop.ids[next_j])));
                        }
                    }
                }

                requireContour(area > 0);
                return area;
            }

            constexpr bool isEar(const ContourLoop &loop, const u32 prev, const u32 tip, const u32 next) const {
                const auto a = point(loop.ids[prev]);
                const auto b = point(loop.ids[tip]);
                const auto c = point(loop.ids[next]);
                if (crossXY(a, b, c) <= 0) {
                    return false;
                }

                for (u32 i = 0; i < loop.size; ++i) {
                    if (i != prev and i != tip and i != next and inClosedTriangle(a, b, c, point(loop.ids[i]))) {
                        return false;
                    }
                }

                return true;
            }

            constexpr i32 appendTriangle(const u32 a, const u32 b, const u32 c, const u32 component) {
                const i32 area = crossXY(point(a), point(b), point(c));
                requireContour(area > 0 and triangles < 66u);

                words[contour_triangle_word_offset + triangles++] = packRecord(a, b, c, component);
                return area;
            }

            constexpr void triangulate(ContourLoop loop, const u32 component) {
                const i32 loop_area = checkLoop(loop);
                i32 triangle_area = 0;
                while (loop.size > 3u) {
                    u32 tip = 0;
                    for (; tip < loop.size; ++tip) {
                        const u32 prev = (tip + loop.size - 1u) % loop.size;
                        const u32 next = (tip + 1u) % loop.size;
                        if (isEar(loop, prev, tip, next)) {
                            triangle_area += appendTriangle(loop.ids[prev], loop.ids[tip], loop.ids[next], component);
                            break;
                        }
                    }

                    requireContour(tip < loop.size);
                    --loop.size;
                    for (u32 i = tip; i < loop.size; ++i) {
                        loop.ids[i] = loop.ids[i + 1u];
                    }
                }

                triangle_area += appendTriangle(loop.ids[0], loop.ids[1], loop.ids[2], component);
                requireContour(triangle_area == loop_area);
            }

            constexpr void addLoop(const u32 component, const std::initializer_list<u32> vertices) {
                ContourLoop loop{};
                const auto ids = vertices.begin();
                for (std::size_t i = 0; i < vertices.size(); ++i) {
                    requireContour(loop.size < loop.ids.size());
                    const u32 a = ids[i];
                    loop.ids[loop.size++] = a;

                    // The only off-perimeter step joins two crossings, including
                    // the closing step when the authored loop starts at a crossing.
                    const u32 b = ids[(i + 1u) % vertices.size()];
                    if (a >= 4u and b >= 4u) {
                        appendExposedPath(loop, a, b, component);
                    }
                }

                triangulate(loop, component);
            }

            constexpr void addCase(const u32 mask) {
                const u32 first_triangle = triangles;
                const u32 first_chord = chords;
                switch (mask) {
                    case 0u: break;
                    case 1u: addLoop(1u, {0u, 4u, 7u}); break;
                    case 2u: addLoop(2u, {1u, 5u, 4u}); break;
                    case 3u: addLoop(3u, {0u, 1u, 5u, 7u}); break;
                    case 4u: addLoop(4u, {2u, 6u, 5u}); break;
                    case 5u:
                        addLoop(1u, {0u, 4u, 7u});
                        addLoop(4u, {2u, 6u, 5u});
                        break;
                    case 6u: addLoop(6u, {4u, 1u, 2u, 6u}); break;
                    case 7u: addLoop(7u, {0u, 1u, 2u, 6u, 7u}); break;
                    case 8u: addLoop(8u, {3u, 7u, 6u}); break;
                    case 9u: addLoop(9u, {0u, 4u, 6u, 3u}); break;
                    case 10u:
                        addLoop(2u, {1u, 5u, 4u});
                        addLoop(8u, {3u, 7u, 6u});
                        break;
                    case 11u: addLoop(11u, {0u, 1u, 5u, 6u, 3u}); break;
                    case 12u: addLoop(12u, {7u, 5u, 2u, 3u}); break;
                    case 13u: addLoop(13u, {0u, 4u, 5u, 2u, 3u}); break;
                    case 14u: addLoop(14u, {4u, 1u, 2u, 3u, 7u}); break;
                    case 15u: addLoop(15u, {0u, 1u, 2u, 3u}); break;
                }

                const u32 first_word = mask * 4u;
                words[first_word] = first_triangle;
                words[first_word + 1u] = triangles - first_triangle;
                words[first_word + 2u] = first_chord;
                words[first_word + 3u] = chords - first_chord;
            }
        };

        consteval auto generateContourWords() {
            constexpr std::array<XY32, 8> base_points{
                {{0, 0}, {32, 0}, {32, 32}, {0, 32}, {16, 0}, {32, 16}, {16, 32}, {0, 16}}};
            ContourBuilder builder{};
            for (const auto p: base_points) {
                builder.internPoint(p);
            }

            for (u32 mask = 0; mask < 16u; ++mask) {
                builder.addCase(mask);
            }

            requireContour(builder.points == 20u and builder.triangles == 66u and builder.chords == 52u);
            requireContour(3u * (builder.triangles + 2u * builder.chords) == 510u);
            return builder.words;
        }

        constexpr auto kContourWords = generateContourWords();

        static_assert(sizeof(kContourWords) == 808u and alignof(decltype(kContourWords)) == 4u);
        static_assert(contour_point_word_offset == 16u * sizeof(ContourCase) / sizeof(u32));
        static_assert(contour_triangle_word_offset == contour_point_word_offset + 20u);
        static_assert(contour_chord_word_offset == contour_triangle_word_offset + 66u);
        static_assert(kContourWords.size() == contour_chord_word_offset + 52u);

        // ------------------------------------------------------------------
        // compile-time fill disjointness
        // ------------------------------------------------------------------

        using FillTriangle = std::array<XY32, 3>;

        constexpr FillTriangle fillTriangle(const u32 index) noexcept {
            const auto tri = std::bit_cast<ContourTriangle>(kContourWords[contour_triangle_word_offset + index]);
            return {
                unpackPoint(kContourWords[contour_point_word_offset + tri.m_a]),
                unpackPoint(kContourWords[contour_point_word_offset + tri.m_b]),
                unpackPoint(kContourWords[contour_point_word_offset + tri.m_c]),
            };
        }

        constexpr bool hasSeparatingAxis(const FillTriangle &a, const FillTriangle &b) noexcept {
            for (std::size_t i = 0; i < a.size(); ++i) {
                const auto p = a[i];
                const auto q = a[(i + 1u) % a.size()];
                // Project onto the left normal to this edge. Triangle a's
                // minimum is zero (the edge itself) because a is CCW.
                const i32 extent = crossXY(p, q, a[(i + 2u) % a.size()]);
                const i32 b0 = crossXY(p, q, b[0]);
                const i32 b1 = crossXY(p, q, b[1]);
                const i32 b2 = crossXY(p, q, b[2]);
                if (std::max({b0, b1, b2}) <= 0 or std::min({b0, b1, b2}) >= extent) {
                    return true;
                }
            }

            return false;
        }

        consteval bool disjointFill(const u32 mask) {
            const u32 first = kContourWords[mask * 4u];
            const u32 last = first + kContourWords[mask * 4u + 1u];
            for (u32 i = first; i < last; ++i) {
                const auto a = fillTriangle(i);
                for (u32 j = i + 1u; j < last; ++j) {
                    const auto b = fillTriangle(j);
                    if (not hasSeparatingAxis(a, b) and not hasSeparatingAxis(b, a)) {
                        return false;
                    }
                }
            }

            return true;
        }

        template<u32 MaskV>
        constexpr bool kDisjointFill = disjointFill(MaskV);

        static_assert(kDisjointFill<0> and kDisjointFill<1> and kDisjointFill<2> and kDisjointFill<3>);
        static_assert(kDisjointFill<4> and kDisjointFill<5> and kDisjointFill<6> and kDisjointFill<7>);
        static_assert(kDisjointFill<8> and kDisjointFill<9> and kDisjointFill<10> and kDisjointFill<11>);
        static_assert(kDisjointFill<12> and kDisjointFill<13> and kDisjointFill<14> and kDisjointFill<15>);
    }

    std::span<const u32, 202> contourWords() noexcept {
        return kContourWords;
    }
}
