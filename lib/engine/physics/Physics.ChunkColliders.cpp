module;
#include "pP/Macros.h"
#include "../../../assets/shaders/terrain_numeric.h"

module engine.physics;

import :chunk_colliders;
import engine.core;
import engine.math;
import std;

namespace pP::physics {
    // ------------------------------------------------------------------
    // grid metric admission
    // ------------------------------------------------------------------

    namespace {
        [[nodiscard]] bool validGeometry(const ColliderGridGeometry geometry) noexcept {
            // The shortest canonical chord changes by five and three 32nds.
            constexpr double shortest_chord_32nds = 5.830951894845301; // sqrt(34)
            constexpr double min_cell_metres = kChainMinSegmentMetres * 32.0 / shortest_chord_32nds;

            return std::isfinite(geometry.m_cell_size_m) and
                   static_cast<double>(geometry.m_cell_size_m) >= min_cell_metres and
                   std::isfinite(geometry.m_origin_x_m) and
                   std::isfinite(geometry.m_origin_y_m) and
                   geometry.m_width_cells > 0u and
                   geometry.m_width_cells <= 100000u and
                   geometry.m_height_cells > 0u and
                   geometry.m_height_cells <= 100000u;
        }
    }

    Expected<ChunkColliders> ChunkColliders::install(const ColliderGridGeometry geometry) {
        if (not validGeometry(geometry)) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(Physics, std::errc::invalid_argument);
        }

        ChunkColliders colliders;
        colliders.m_geometry = geometry;
        return colliders;
    }

    // ------------------------------------------------------------------
    // contour extraction helpers
    // ------------------------------------------------------------------

    namespace {
        constexpr i32 kBlockEdge = 16;

        [[nodiscard]] ColliderBlockPos blockOf(const i32 x, const i32 y) noexcept {
            return {(x + 1) / kBlockEdge, (y + 1) / kBlockEdge};
        }

        [[nodiscard]] i32 floorDiv(const i32 value, const i32 divisor) noexcept {
            return value >= 0 ? value / divisor : (value + 1) / divisor - 1;
        }

        struct Vertex {
            i32 x{};
            i32 y{};

            [[nodiscard]] auto operator<=>(const Vertex &) const noexcept = default;
        };

        struct Edge {
            Vertex from;
            Vertex to;
        };

        template<class F>
        void cellEdges(const u32 mask, const i32 x, const i32 y, F &&append) {
            const auto contour = math::contourCase(mask);
            const auto points = math::contourPoints();
            const auto vertex = [&](const u32 ordinal) -> Vertex {
                const auto p = points[ordinal];
                return {32 * x + 16 + p.m_x32, 32 * y + 16 + p.m_y32};
            };

            for (const auto chord: math::contourChords(contour)) {
                append(Edge{vertex(chord.m_a), vertex(chord.m_b)});
            }
        }

        [[nodiscard]] int turnRank(const Edge &incoming, const Edge &outgoing) noexcept {
            const int ax = incoming.to.x - incoming.from.x;
            const int ay = incoming.to.y - incoming.from.y;
            const int bx = outgoing.to.x - outgoing.from.x;
            const int by = outgoing.to.y - outgoing.from.y;
            const int cross = ax * by - ay * bx;
            return cross > 0 ? 0 : (cross == 0 ? 1 : 2);
        }

        template<class CaseAt>
        [[nodiscard]] std::optional<Edge> exteriorEdge(
            const CaseAt &caseAt, const ColliderBlockPos owner, const Vertex vertex, const bool before) {
            const i32 x = floorDiv(vertex.x - 16, 32);
            const i32 y = floorDiv(vertex.y - 16, 32);
            const bool vertical = (vertex.x - 16) % 32 == 0;
            const bool horizontal = (vertex.y - 16) % 32 == 0;
            PPR_ASSERT(vertical != horizontal); // Only a dual edge midpoint can straddle owners.

            const std::array duals{
                Vertex{x, y}, Vertex{x - static_cast<i32>(vertical), y - static_cast<i32>(horizontal)}};
            std::optional<Edge> match;
            for (const Vertex dual: duals) {
                if (blockOf(dual.x, dual.y) == owner) {
                    continue;
                }

                cellEdges(caseAt(dual.x, dual.y), dual.x, dual.y, [&](const Edge candidate) {
                    if (before ? candidate.to == vertex : candidate.from == vertex) {
                        match = candidate;
                    }
                });
            }
            return match;
        }

        [[nodiscard]] ChainPoint point(const Vertex p, const ColliderGridGeometry &geometry) noexcept {
            const float metres_per_unit = geometry.m_cell_size_m / 32.0f;
            return {
                geometry.m_origin_x_m + static_cast<float>(p.x) * metres_per_unit,
                geometry.m_origin_y_m + static_cast<float>(p.y) * metres_per_unit};
        }

        struct DualRect {
            i32 min_x;
            i32 min_y;
            i32 max_x;
            i32 max_y;
        };

        template<class Chain, class CaseAt>
        [[nodiscard]] std::vector<Chain> extract(
            const CaseAt &caseAt, const ColliderBlockPos block, const DualRect bounds,
            const ColliderGridGeometry &geometry) {
            std::vector<Edge> edges;
            for (i32 y = bounds.min_y; y <= bounds.max_y; ++y) {
                for (i32 x = bounds.min_x; x <= bounds.max_x; ++x) {
                    cellEdges(caseAt(x, y), x, y, [&](const Edge e) { edges.push_back(e); });
                }
            }
            if (edges.empty()) {
                return {};
            }

            // Index outgoing and incoming endpoints separately; ordinal
            // tiebreaks retain the extraction order within each vertex run.
            std::vector<std::size_t> endpointOrder(2u * edges.size());
            const auto outBegin = endpointOrder.begin();
            const auto outEnd = outBegin + static_cast<std::ptrdiff_t>(edges.size());
            const auto inEnd = endpointOrder.end();
            std::iota(outBegin, outEnd, 0u);
            std::iota(outEnd, inEnd, 0u);
            std::sort(outBegin, outEnd, [&](const std::size_t a, const std::size_t b) {
                const auto order = edges[a].from <=> edges[b].from;
                return order != 0 ? order < 0 : a < b;
            });
            std::sort(outEnd, inEnd, [&](const std::size_t a, const std::size_t b) {
                const auto order = edges[a].to <=> edges[b].to;
                return order != 0 ? order < 0 : a < b;
            });

            std::vector<bool> used(edges.size());
            std::vector<Chain> lines;
            const auto fromOf = [&](const std::size_t i) -> const Vertex & { return edges[i].from; };
            const auto toOf = [&](const std::size_t i) -> const Vertex & { return edges[i].to; };
            const auto next = [&](const Vertex vertex, const Edge prior) -> std::size_t {
                std::size_t best = edges.size();
                int rank = 4;
                const auto runBegin = std::ranges::lower_bound(outBegin, outEnd, vertex, {}, fromOf);
                const auto runEnd = std::ranges::upper_bound(runBegin, outEnd, vertex, {}, fromOf);
                for (auto it = runBegin; it != runEnd; ++it) {
                    const std::size_t i = *it;
                    if (not used[i]) {
                        const int candidate = turnRank(prior, edges[i]);
                        if (candidate < rank) {
                            best = i;
                            rank = candidate;
                        }
                    }
                }

                return best;
            };

            for (int phase = 0; phase < 2; ++phase) {
                for (std::size_t seed = 0; seed < edges.size(); ++seed) {
                    if (used[seed] or
                        (phase == 0 and std::ranges::binary_search(outEnd, inEnd, edges[seed].from, {}, toOf))) {
                        continue;
                    }

                    Chain line;
                    const Vertex start = edges[seed].from;
                    line.m_points.push_back(point(start, geometry));

                    std::size_t cursor = seed;
                    std::size_t last_index = seed;
                    while (cursor != edges.size()) {
                        used[cursor] = true;
                        last_index = cursor;
                        const Edge current = edges[cursor];
                        if (current.to == start) {
                            line.m_loop = true;
                            break;
                        }

                        line.m_points.push_back(point(current.to, geometry));
                        cursor = next(current.to, current);
                    }

                    if (not line.m_loop) {
                        const Edge first = edges[seed];
                        const Edge last = edges[last_index];
                        const Vertex end = last.to;
                        const auto before = exteriorEdge(caseAt, block, start, true);
                        const auto after = exteriorEdge(caseAt, block, end, false);
                        line.m_before = before ? point(before->from, geometry)
                                               : point({2 * start.x - first.to.x, 2 * start.y - first.to.y}, geometry);
                        line.m_after = after ? point(after->to, geometry)
                                             : point({2 * end.x - last.from.x, 2 * end.y - last.from.y}, geometry);
                    }

                    lines.push_back(std::move(line));
                }
            }

            return lines;
        }
    }

    // ------------------------------------------------------------------
    // ordered chain replacement
    // ------------------------------------------------------------------

    std::error_code ChunkColliders::replaceBlock(
        Scene &scene, const ColliderBlockPos block, std::vector<StoredChain> desired) {
        const auto shapeIt = m_shapes.find(block);
        const auto existing = m_chains.find(block);
        const std::size_t oldCount = existing == m_chains.end() ? 0u : existing->second.size();
        PPR_ASSERT(
            (shapeIt == m_shapes.end() and oldCount == 0u) or
            (shapeIt != m_shapes.end() and shapeIt->second.size() == oldCount));

        const auto samePoint = [](const ChainPoint a, const ChainPoint b) { return a.m_x == b.m_x and a.m_y == b.m_y; };
        const auto sameGeometry = [&](const StoredChain &a, const StoredChain &b) {
            return a.m_loop == b.m_loop and
                   samePoint(a.m_before, b.m_before) and
                   samePoint(a.m_after, b.m_after) and
                   std::ranges::equal(a.m_points, b.m_points, samePoint);
        };

        const std::size_t common = std::min(oldCount, desired.size());
        std::vector<bool> keep(common);
        for (std::size_t i = 0u; i < common; ++i) {
            keep[i] = sameGeometry(desired[i], shapeIt->second[i]);
        }

        if (oldCount == desired.size() and std::ranges::all_of(keep, std::identity{})) {
            return {};
        }

        // Keep equal payloads in their original slots, including both ghosts.
        // Prepare the full splice before acquiring or retiring Scene handles.
        std::vector<ChainHandle> merged;
        merged.reserve(desired.size());
        std::vector<ChainHandle> created;
        created.reserve(desired.size());

        const auto [shapeCommit, shapeInserted] = m_shapes.try_emplace(block);
        bool chainInserted = false;
        bool committed = false;
        PPR_DEFER {
            if (not committed) {
                for (const auto handle: created) {
                    PPR_LOG_WARNING_ON_FAIL(Physics, scene.destroyChunkChain(handle));
                }

                if (chainInserted) {
                    m_chains.erase(block);
                }
                if (shapeInserted) {
                    m_shapes.erase(block);
                }
            }
        };

        const auto [chainCommit, inserted] = m_chains.try_emplace(block);
        chainInserted = inserted;
        auto &oldHandles = chainCommit->second;
        for (std::size_t i = 0u; i < desired.size(); ++i) {
            if (i < common and keep[i]) {
                merged.push_back(oldHandles[i]);
                continue;
            }

            const auto &line = desired[i];
            const ChainDefinition definition{line.m_points, line.m_before, line.m_after, 0u, 1u, line.m_loop};
            const auto result = scene.createChunkChain(definition);
            PPR_RETURN_ERROR_ON_FAIL(Physics, result);
            created.push_back(*result);
            merged.push_back(*result);
        }

        for (std::size_t i = 0u; i < oldCount; ++i) {
            if (i < common and keep[i]) {
                continue;
            }

            PPR_RETURN_ERROR_ON_FAIL(Physics, scene.destroyChunkChain(oldHandles[i]));
        }

        if (desired.empty()) {
            m_chains.erase(chainCommit);
            m_shapes.erase(shapeCommit);
        } else {
            oldHandles.swap(merged);
            shapeCommit->second = std::move(desired);
        }
        committed = true;
        return {};
    }

    // ------------------------------------------------------------------
    // block interest and incident ghosts
    // ------------------------------------------------------------------

    namespace {
        void sortUnique(std::vector<ColliderBlockPos> &blocks) {
            std::ranges::sort(blocks);
            blocks.erase(std::ranges::unique(blocks).begin(), blocks.end());
        }
    }

    std::error_code ChunkColliders::appendSweptInterest(
        const Scene &scene, const BodyHandle body, const u32 chunk_edge,
        std::vector<ColliderChunkPos> &interest) const {
        if (m_geometry.m_width_cells == 0u or chunk_edge == 0u or chunk_edge > 1024u) {
            PPR_RETURN_ERROR_ON_FAIL(Physics, std::errc::invalid_argument);
        }

        const auto sweep = scene.sweptBodyBounds(body);
        PPR_RETURN_ERROR_ON_FAIL(Physics, sweep);
        if (not std::isfinite(sweep->m_min_x) or
            not std::isfinite(sweep->m_min_y) or
            not std::isfinite(sweep->m_max_x) or
            not std::isfinite(sweep->m_max_y)) {
            PPR_RETURN_ERROR_ON_FAIL(Physics, std::errc::result_out_of_range);
        }

        // Keep origin subtraction and seam quantization in double precision.
        const double h = static_cast<double>(m_geometry.m_cell_size_m);
        const double chunk_metres = h * static_cast<double>(chunk_edge);
        const double width = h * static_cast<double>(m_geometry.m_width_cells);
        const double height = h * static_cast<double>(m_geometry.m_height_cells);
        const double origin_x = static_cast<double>(m_geometry.m_origin_x_m);
        const double origin_y = static_cast<double>(m_geometry.m_origin_y_m);
        const double min_x = static_cast<double>(sweep->m_min_x) - origin_x;
        const double max_x = static_cast<double>(sweep->m_max_x) - origin_x;
        const double min_y = static_cast<double>(sweep->m_min_y) - origin_y;
        const double max_y = static_cast<double>(sweep->m_max_y) - origin_y;
        if (max_x < 0.0 or max_y < 0.0 or min_x > width or min_y > height) {
            return {};
        }

        // Closed bounds: a low edge exactly on a seam touches the preceding
        // chunk too. Clamp before converting so off-world bodies stay safe.
        const i32 last_x = static_cast<i32>((m_geometry.m_width_cells - 1u) / chunk_edge);
        const i32 last_y = static_cast<i32>((m_geometry.m_height_cells - 1u) / chunk_edge);
        const auto firstChunk = [&](const double low, const double extent, const i32 last) {
            const auto chunk = static_cast<i32>(std::ceil(std::clamp(low, 0.0, extent) / chunk_metres)) - 1;
            return std::clamp(chunk, 0, last);
        };
        const auto lastChunk = [&](const double high, const double extent, const i32 last) {
            const auto chunk = static_cast<i32>(std::floor(std::clamp(high, 0.0, extent) / chunk_metres));
            return std::clamp(chunk, 0, last);
        };

        const i32 first_x = firstChunk(min_x, width, last_x);
        const i32 first_y = firstChunk(min_y, height, last_y);
        const i32 end_x = lastChunk(max_x, width, last_x);
        const i32 end_y = lastChunk(max_y, height, last_y);
        for (i32 y = first_y; y <= end_y; ++y) {
            for (i32 x = first_x; x <= end_x; ++x) {
                interest.push_back({x, y});
            }
        }

        return {};
    }

    std::error_code ChunkColliders::refreshBlocks(
        Scene &scene, const std::span<const u32> case_words, const std::span<const ColliderDualChange> dirty,
        const std::span<const ColliderChunkPos> interest, const u32 chunk_edge) {
        const hal::ProfileScope scope{"Physics.Colliders.RefreshBlocks"};
        const i32 width = static_cast<i32>(m_geometry.m_width_cells);
        const i32 height = static_cast<i32>(m_geometry.m_height_cells);
        const auto stride = static_cast<std::size_t>(width + 1);
        const std::size_t dual_count = stride * static_cast<std::size_t>(height + 1);
        if (width == 0 or chunk_edge == 0u or chunk_edge > 1024u or case_words.size() != (dual_count + 7u) / 8u) {
            PPR_RETURN_ERROR_ON_FAIL(Physics, std::errc::invalid_argument);
        }

        const auto containsDual = [&](const i32 x, const i32 y) {
            return x >= -1 and x < width and y >= -1 and y < height;
        };
        const auto caseAt = [&](const i32 x, const i32 y) -> u32 {
            if (not containsDual(x, y)) {
                return 0u;
            }

            const std::size_t index = static_cast<std::size_t>(y + 1) * stride + static_cast<std::size_t>(x + 1);
            return pprTerrainCaseNibble(case_words[index >> 3u], static_cast<u32>(index & 7u));
        };

        const auto edge = static_cast<i32>(chunk_edge);
        std::vector<ColliderBlockPos> wanted;
        for (const ColliderChunkPos chunk: interest) {
            if (chunk.m_x < 0 or chunk.m_x > (width - 1) / edge or chunk.m_y < 0 or chunk.m_y > (height - 1) / edge) {
                PPR_RETURN_ERROR_ON_FAIL(Physics, std::errc::invalid_argument);
            }

            const i32 lo_x = chunk.m_x * edge;
            const i32 lo_y = chunk.m_y * edge;
            const auto first = blockOf(lo_x - 1, lo_y - 1);
            const auto last = blockOf(std::min(lo_x + edge, width) - 1, std::min(lo_y + edge, height) - 1);
            for (i32 by = first.m_y; by <= last.m_y; ++by) {
                for (i32 bx = first.m_x; bx <= last.m_x; ++bx) {
                    wanted.push_back({bx, by});
                }
            }
        }
        sortUnique(wanted);

        std::vector<ColliderBlockPos> refresh;
        std::ranges::set_symmetric_difference(wanted, m_active_blocks, std::back_inserter(refresh));

        struct IncidentDual {
            i32 dx;
            i32 dy;
            u8 midpoint;
        };
        // Midpoint ordinals are on the neighbour's side of the shared edge.
        constexpr std::array neighbours{
            IncidentDual{0, -1, 6u}, IncidentDual{1, 0, 7u}, IncidentDual{0, 1, 4u}, IncidentDual{-1, 0, 5u}};

        for (const auto changed: dirty) {
            if (not containsDual(changed.m_x, changed.m_y)) {
                PPR_RETURN_ERROR_ON_FAIL(Physics, std::errc::invalid_argument);
            }

            const auto owner = blockOf(changed.m_x, changed.m_y);
            if (std::ranges::binary_search(wanted, owner)) {
                refresh.push_back(owner);
            }

            for (const auto side: neighbours) {
                const i32 nx = changed.m_x + side.dx;
                const i32 ny = changed.m_y + side.dy;
                if (not containsDual(nx, ny)) {
                    continue;
                }

                const auto adjacent = blockOf(nx, ny);
                if (adjacent == owner or not std::ranges::binary_search(wanted, adjacent)) {
                    continue;
                }

                // A disappeared crossing changes both dual masks, so its
                // other owner is already a dirty seed. A surviving or new
                // crossing can use a different ghost from the changed dual.
                const auto chords = math::contourChords(math::contourCase(caseAt(nx, ny)));
                if (std::ranges::any_of(chords, [&](const math::ContourChord chord) {
                        return chord.m_a == side.midpoint or chord.m_b == side.midpoint;
                    })) {
                    refresh.push_back(adjacent);
                }
            }
        }
        sortUnique(refresh);
        if (refresh.empty()) {
            return {};
        }

        const auto token = scene.beginChunkChainUpdate();
        PPR_RETURN_ERROR_ON_FAIL(Physics, token);

        bool finished = false;
        PPR_DEFER {
            if (not finished) {
                PPR_LOG_WARNING_ON_FAIL(Physics, scene.finishChunkChainUpdate(*token));
            }
        };

        const auto replace = [&]() -> std::error_code {
            for (const auto block: refresh) {
                if (not std::ranges::binary_search(wanted, block)) {
                    PPR_RETURN_ERROR_ON_FAIL(Physics, replaceBlock(scene, block, {}));
                    continue;
                }

                const i32 x = block.m_x * kBlockEdge - 1;
                const i32 y = block.m_y * kBlockEdge - 1;
                const DualRect bounds{x, y, std::min(x + kBlockEdge, width) - 1, std::min(y + kBlockEdge, height) - 1};
                PPR_RETURN_ERROR_ON_FAIL(
                    Physics, replaceBlock(scene, block, extract<StoredChain>(caseAt, block, bounds, m_geometry)));
            }

            m_active_blocks.swap(wanted);
            return {};
        };

        auto result = replace();
        PPR_RETAIN_ERROR_ON_FAIL(Physics, result, scene.finishChunkChainUpdate(*token));
        finished = true;
        PPR_RETURN_ERROR_ON_FAIL(Physics, result);
        return {};
    }

    // ------------------------------------------------------------------
    // queries
    // ------------------------------------------------------------------

    std::span<const ColliderBlockPos> ChunkColliders::activeBlocks() const noexcept {
        return m_active_blocks;
    }

    std::size_t ChunkColliders::chainCount(const ColliderBlockPos block) const noexcept {
        const auto it = m_chains.find(block);
        return it == m_chains.end() ? 0u : it->second.size();
    }

    std::optional<ChainDefinition> ChunkColliders::blockChain(
        const ColliderBlockPos block, const std::size_t ordinal) const noexcept {
        const auto it = m_shapes.find(block);
        if (it == m_shapes.end() or ordinal >= it->second.size()) {
            return std::nullopt;
        }

        const auto &line = it->second[ordinal];
        return ChainDefinition{line.m_points, line.m_before, line.m_after, 0u, 1u, line.m_loop};
    }

    std::optional<ChainHandle> ChunkColliders::blockChainHandle(
        const ColliderBlockPos block, const std::size_t ordinal) const noexcept {
        const auto it = m_chains.find(block);
        if (it == m_chains.end() or ordinal >= it->second.size()) {
            return std::nullopt;
        }

        return it->second[ordinal];
    }
}
