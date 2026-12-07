module;
#include "pP/Macros.h"
#include "../../../../assets/shaders/terrain_numeric.h"
#include <slang.h>

module engine.app;

import :renderer.frame_fence;
import :renderer.gpu_caches;
import :renderer.grid_pass;
import :renderer.types;
import :renderer.world_lighting;
import :renderer.world_lighting_pass;
import :scene.camera;
import engine.core;
import engine.math;
import engine.rhi;
import engine.shader;
import std;

namespace pP {
    // ------------------------------------------------------------------
    // packed terrain mirror
    // ------------------------------------------------------------------

    namespace {
        constexpr u32 kBoundaryTileEdge{8u};
        constexpr u32 kSlabBridge5{16u};
        constexpr u32 kSlabBridge10{17u};

        [[nodiscard]] constexpr u32 slabAxisCount(const u32 extent, const u32 stride) noexcept {
            return (extent + stride - 1u) / stride;
        }

        [[nodiscard]] constexpr bool validSlabEdge(const u32 edge) noexcept {
            return edge != 0u and edge <= static_cast<u32>(GridPass::kGridWorldEdge);
        }

        [[nodiscard]] constexpr bool slabSolid(const u32 word) noexcept {
            return (word & 0xffffu) != 0u;
        }

        [[nodiscard]] constexpr u32 slabPrefixLength(const SlabGroupCounts &counts) noexcept {
            return std::accumulate(counts.begin(), counts.end(), 0u);
        }

        [[nodiscard]] SlabBlockUpload blockUpload(const u32 id, const SlabBlock &block, const u32 count) {
            const auto first = block.m_records.begin();
            return {
                .m_records = Array<SlabInstance>(first, first + count),
                .m_group_counts = block.m_group_counts,
                .m_block_id = id};
        }

        void appendWord(SlabWordWrites &patch, const u32 index, const u32 value) {
            if (patch.m_ranges.empty() or patch.m_ranges.back().m_first_word + patch.m_ranges.back().m_count != index) {
                patch.m_ranges.push_back({index, 0u});
            }

            ++patch.m_ranges.back().m_count;
            patch.m_words.push_back(value);
        }

        void installWords(const SlabWordWrites &patch, const std::span<u32> destination) noexcept {
            std::size_t offset = 0u;
            for (const auto range: patch.m_ranges) {
                std::copy_n(patch.m_words.data() + offset, range.m_count, destination.data() + range.m_first_word);
                offset += range.m_count;
            }
        }
    }

    Expected<SlabTerrain> SlabTerrain::create(const u32 edge, Array<u32> static_words) {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, validSlabEdge(edge) and static_words.size() == static_cast<std::size_t>(edge) * edge
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));

        SlabTerrain terrain;
        terrain.m_edge = edge;
        terrain.m_dual_edge = edge + 1u;
        terrain.m_tile_edge = slabAxisCount(terrain.m_dual_edge, kBoundaryTileEdge);
        terrain.m_block_edge = slabAxisCount(terrain.m_dual_edge, kSlabBlockEdge);

        const u32 dual_count = terrain.m_dual_edge * terrain.m_dual_edge;
        const u32 tile_count = terrain.m_tile_edge * terrain.m_tile_edge;
        terrain.m_static_words = std::move(static_words);
        terrain.m_case_words.resize(slabAxisCount(dual_count, 8u));
        terrain.m_tile_words.resize(slabAxisCount(tile_count, 32u));
        terrain.m_blocks.resize(terrain.m_block_edge * terrain.m_block_edge);

        for (u32 index = 0u; index < dual_count; ++index) {
            terrain.refreshDual_(index);
        }

        for (u32 tile = 0u; tile < tile_count; ++tile) {
            terrain.refreshTile_(tile);
        }

        for (u32 block = 0u; block < terrain.m_blocks.size(); ++block) {
            terrain.refreshBlock_(block);
        }

        return terrain;
    }

    u32 SlabTerrain::caseAt_(const u32 x, const u32 y) const noexcept {
        const u32 index = y * m_dual_edge + x;
        return pprTerrainCaseNibble(m_case_words[index >> 3u], index);
    }

    void SlabTerrain::refreshDual_(const u32 index) noexcept {
        const i32 x = static_cast<i32>(index % m_dual_edge) - 1;
        const i32 y = static_cast<i32>(index / m_dual_edge) - 1;
        const auto solid = [this](const i32 sx, const i32 sy) {
            return static_cast<u32>(sx) >= m_edge or
                   static_cast<u32>(sy) >= m_edge or
                   slabSolid(m_static_words[static_cast<u32>(sy) * m_edge + static_cast<u32>(sx)]);
        };

        const u32 mask = math::contourMask(x, y, solid);
        const u32 shift = 4u * (index & 7u);
        u32 &word = m_case_words[index >> 3u];
        word = (word & ~(15u << shift)) | (mask << shift);
    }

    void SlabTerrain::refreshTile_(const u32 tile) noexcept {
        const u32 min_x = (tile % m_tile_edge) * kBoundaryTileEdge;
        const u32 min_y = (tile / m_tile_edge) * kBoundaryTileEdge;
        const u32 end_x = (std::min) (m_dual_edge, min_x + kBoundaryTileEdge);
        const u32 end_y = (std::min) (m_dual_edge, min_y + kBoundaryTileEdge);

        bool mixed = false;
        for (u32 y = min_y; y < end_y and not mixed; ++y) {
            for (u32 x = min_x; x < end_x; ++x) {
                const u32 mask = caseAt_(x, y);
                if (mask != 0u and mask != 15u) {
                    mixed = true;
                    break;
                }
            }
        }

        const u32 bit = 1u << (tile & 31u);
        u32 &word = m_tile_words[tile >> 5u];
        const bool was_mixed = (word & bit) != 0u;
        if (mixed != was_mixed) {
            word ^= bit;
            m_nonempty_tiles = mixed ? m_nonempty_tiles + 1u : m_nonempty_tiles - 1u;
        }
    }

    // ------------------------------------------------------------------
    // render block records
    // ------------------------------------------------------------------

    void SlabTerrain::refreshBlock_(const u32 id) noexcept {
        const u32 min_x = (id % m_block_edge) * kSlabBlockEdge;
        const u32 min_y = (id / m_block_edge) * kSlabBlockEdge;
        const u32 end_x = (std::min) (m_dual_edge, min_x + kSlabBlockEdge);
        const u32 end_y = (std::min) (m_dual_edge, min_y + kSlabBlockEdge);
        const auto instance = [](const u32 x, const u32 y, const u32 width, const u32 height, const u32 mask) {
            return SlabInstance{x | (y << 16u), width | (height << 8u) | (mask << 16u)};
        };

        const auto render_case = [this](const u32 x, const u32 y, const u32 mask) {
            if (mask != 5u and mask != 10u) {
                return mask;
            }

            // The protected virtual samples form adjacent sides, so a saddle
            // always has four real corners. Only the two solid IDs matter.
            PPR_ASSERT(x > 0u and y > 0u and x < m_edge and y < m_edge);
            const u32 left = (y - 1u) * m_edge + x - 1u;
            const u32 right = y * m_edge + x;
            const u32 crossed = mask == 10u ? 1u : 0u;
            const u32 first = m_static_words[left + crossed] & 0xffffu;
            const u32 second = m_static_words[right - crossed] & 0xffffu;
            return first == second ? (mask == 5u ? kSlabBridge5 : kSlabBridge10) : mask;
        };

        std::array<SlabInstance, kSlabBlockCapacity> candidates;
        SlabGroupCounts counts{};
        u32 emitted = 0u;
        u32 full_cells = 0u;
        for (u32 y = min_y; y < end_y; ++y) {
            for (u32 x = min_x; x < end_x;) {
                const u32 mask = caseAt_(x, y);
                const u32 start_x = x++;
                if (mask == 0u) {
                    continue;
                }

                if (mask == 15u) {
                    while (x < end_x and caseAt_(x, y) == 15u) {
                        ++x;
                    }

                    full_cells += x - start_x;
                }

                const u32 group = render_case(start_x, y, mask);
                candidates[emitted++] = instance(start_x, y, x - start_x, 1u, group);
                ++counts[group];
            }
        }

        auto &block = m_blocks[id];
        const u32 old_length = slabPrefixLength(block.m_group_counts);
        if (full_cells == (end_x - min_x) * (end_y - min_y)) {
            emitted = 1u;
            counts[15] = 1u;
            block.m_records.front() = instance(min_x, min_y, end_x - min_x, end_y - min_y, 15u);
        } else {
            std::array<u32, std::tuple_size_v<SlabGroupCounts>> offsets{};
            std::exclusive_scan(counts.begin(), counts.end(), offsets.begin(), 0u);
            for (u32 i = 0u; i < emitted; ++i) {
                const SlabInstance row = candidates[i];
                const u32 group = (row.m_shape >> 16u) & 0xffu;
                block.m_records[offsets[group]++] = row;
            }
        }

        if (emitted < old_length) {
            std::fill(block.m_records.begin() + emitted, block.m_records.begin() + old_length, SlabInstance{});
        }

        block.m_group_counts = counts;
    }

    Array<SlabBlockUpload> SlabTerrain::initialBlocks() const {
        Array<SlabBlockUpload> uploads;
        for (u32 id = 0u; id < m_blocks.size(); ++id) {
            const u32 count = slabPrefixLength(m_blocks[id].m_group_counts);
            if (count != 0u) {
                uploads.push_back(blockUpload(id, m_blocks[id], count));
            }
        }

        return uploads;
    }

    SlabBlockUpload SlabTerrain::captureBlock(const u32 id) const {
        const auto &source = block(id);
        return blockUpload(id, source, slabPrefixLength(source.m_group_counts));
    }

    // ------------------------------------------------------------------
    // incremental terrain edits
    // ------------------------------------------------------------------

    Expected<SlabEdits> SlabTerrain::apply(const std::span<const SlabCellWrite> writes) {
        auto prepared = prepare_(writes, true);
        PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, prepared);

        applyPrepared(*prepared);
        SlabEdits edits;
        edits.m_static_ranges = std::move(prepared->m_static.m_ranges);
        edits.m_static_words = std::move(prepared->m_static.m_words);
        for (const u32 block: prepared->m_blocks) {
            edits.m_blocks.push_back(captureBlock(block));
        }

        return edits;
    }

    Expected<SlabTerrainEdit> SlabTerrain::prepareFromMirror(const std::span<const SlabCellWrite> writes) const {
        return prepare_(writes, false);
    }

    Expected<SlabTerrainEdit> SlabTerrain::prepare_(
        const std::span<const SlabCellWrite> writes, const bool check_old) const {
        SlabTerrainEdit edit;
        std::map<u32, u32> masks;
        const auto flip = [&](const u32 index, const u32 corner) {
            auto [word, inserted] = masks.try_emplace(index / 8u, m_case_words[index / 8u]);
            (void) inserted;
            word->second ^= corner << (4u * (index % 8u));
            edit.m_changed_duals.push_back(index);
        };

        const auto add_render_block = [&](const u32 dual_x, const u32 dual_y) {
            edit.m_blocks.push_back((dual_y / kSlabBlockEdge) * m_block_edge + dual_x / kSlabBlockEdge);
        };

        std::optional<u32> previous;
        for (const SlabCellWrite &write: writes) {
            const u32 x = write.m_xy & 0xffffu;
            const u32 y = write.m_xy >> 16u;
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                GridPass, x < m_edge and y < m_edge and (not previous or write.m_xy > *previous)
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));
            previous = write.m_xy;

            const u32 native = y * m_edge + x;
            const u32 old_word = m_static_words[native];
            if (check_old) {
                const auto expected = lighting::packCell(write.m_old_id, static_cast<double>(write.m_old_k));
                PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, expected);
                PPR_RETURN_UNEXPECTED_ON_FAIL(
                    GridPass,
                    old_word == *expected ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
            }

            const auto word = lighting::packCell(write.m_new_id, static_cast<double>(write.m_new_k));
            PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, word);

            if (*word == old_word) {
                continue;
            }

            appendWord(edit.m_static, native, *word);

            if (slabSolid(old_word) != slabSolid(*word)) {
                // The four affected duals are p - {0,1}², then biased by (+1,+1).
                const u32 k = y * m_dual_edge + x;
                flip(k, 4u);
                flip(k + 1u, 8u);
                flip(k + m_dual_edge, 2u);
                flip(k + m_dual_edge + 1u, 1u);
            } else if (((old_word ^ *word) & 0xffffu) != 0u) {
                // Repainting either solid may join or split a saddle, including
                // when both of its solids are repainted by this same batch.
                for (u32 dy = y; dy <= y + 1u; ++dy) {
                    for (u32 dx = x; dx <= x + 1u; ++dx) {
                        const u32 mask = caseAt_(dx, dy);
                        if (mask == 5u or mask == 10u) {
                            add_render_block(dx, dy);
                        }
                    }
                }
            }
        }

        for (const auto [index, word]: masks) {
            appendWord(edit.m_masks, index, word);
        }

        Array<u32> tiles;
        auto &duals = edit.m_changed_duals;
        std::ranges::sort(duals);
        duals.erase(std::ranges::unique(duals).begin(), duals.end());
        for (const u32 index: duals) {
            const u32 x = index % m_dual_edge;
            const u32 y = index / m_dual_edge;
            tiles.push_back((y / kBoundaryTileEdge) * m_tile_edge + x / kBoundaryTileEdge);
            add_render_block(x, y);
        }

        std::ranges::sort(tiles);
        tiles.erase(std::ranges::unique(tiles).begin(), tiles.end());
        std::ranges::sort(edit.m_blocks);
        edit.m_blocks.erase(std::ranges::unique(edit.m_blocks).begin(), edit.m_blocks.end());

        edit.m_nonempty_tiles = m_nonempty_tiles;
        std::map<u32, u32> tile_words;
        for (const u32 tile: tiles) {
            const u32 min_x = (tile % m_tile_edge) * kBoundaryTileEdge;
            const u32 min_y = (tile / m_tile_edge) * kBoundaryTileEdge;
            const u32 end_x = (std::min) (m_dual_edge, min_x + kBoundaryTileEdge);
            const u32 end_y = (std::min) (m_dual_edge, min_y + kBoundaryTileEdge);

            bool mixed = false;
            for (u32 y = min_y; y < end_y and not mixed; ++y) {
                for (u32 x = min_x; x < end_x; ++x) {
                    const u32 index = y * m_dual_edge + x;
                    const auto word = masks.find(index / 8u);
                    const u32 packed = word == masks.end() ? m_case_words[index / 8u] : word->second;
                    const u32 mask = pprTerrainCaseNibble(packed, index);
                    if (mask != 0u and mask != 15u) {
                        mixed = true;
                        break;
                    }
                }
            }

            const u32 word = tile / 32u;
            const u32 bit = 1u << (tile % 32u);
            const bool was_mixed = (m_tile_words[word] & bit) != 0u;
            if (mixed != was_mixed) {
                auto [changed, inserted] = tile_words.try_emplace(word, m_tile_words[word]);
                (void) inserted;
                changed->second ^= bit;
                edit.m_nonempty_tiles = mixed ? edit.m_nonempty_tiles + 1u : edit.m_nonempty_tiles - 1u;
            }
        }

        for (const auto [index, word]: tile_words) {
            appendWord(edit.m_tiles, index, word);
        }

        return edit;
    }

    void SlabTerrain::applyPrepared(const SlabTerrainEdit &edit) noexcept {
        installWords(edit.m_static, m_static_words);
        installWords(edit.m_masks, m_case_words);
        installWords(edit.m_tiles, m_tile_words);
        m_nonempty_tiles = edit.m_nonempty_tiles;

        for (const u32 block: edit.m_blocks) {
            refreshBlock_(block);
        }
    }

    // ------------------------------------------------------------------
    // owner-lane slab upload staging
    // ------------------------------------------------------------------

    namespace {
        struct SlabVertex {
            u32 m_local{}, m_flags{};
            float m_nx{}, m_ny{};
        };
        static_assert(std::is_standard_layout_v<SlabVertex> and std::is_trivially_copyable_v<SlabVertex>);
        static_assert(sizeof(SlabVertex) == 16u and alignof(SlabVertex) == 4u);
        static_assert(PPR_OFFSETOF(SlabVertex, m_local) == 0u);
        static_assert(PPR_OFFSETOF(SlabVertex, m_flags) == 4u);
        static_assert(PPR_OFFSETOF(SlabVertex, m_nx) == 8u);
        static_assert(PPR_OFFSETOF(SlabVertex, m_ny) == 12u);

        constexpr u32 kSlabCanonicalVertices{510u};
        constexpr u32 kSlabBridgeLoopSize{12u};
        constexpr u32 kSlabBridgeVertices{3u * (kSlabBridgeLoopSize - 2u) + 6u * kSlabBridgeLoopSize};
        constexpr u32 kSlabApronStart{kSlabCanonicalVertices + 2u * kSlabBridgeVertices};
        constexpr u32 kSlabApronVertices{6u};
        constexpr u32 kSlabFrontApronStart{kSlabApronStart + kSlabApronVertices};
        constexpr u32 kSlabVertexCount{kSlabFrontApronStart + kSlabApronVertices};
        constexpr float kSlabApronCap{0.5f}; // Native-cell units; mirrors grid_slab.slang.

        constexpr u32 kSlabWall{1u << 4u};
        constexpr u32 kSlabRear{1u << 5u};
        constexpr u32 kSlabAoShift{6u};
        constexpr u32 kSlabPerimeter{1u << 8u};
        constexpr u32 kSlabApron{1u << 9u};

        static_assert(kSlabBridgeVertices == 102u);
        static_assert(kSlabApronStart * sizeof(SlabVertex) == 11'424u);

        [[nodiscard]] float2 pointXY(const math::ContourPoint point) noexcept {
            return float2{static_cast<float>(point.m_x32), static_cast<float>(point.m_y32)};
        }

        [[nodiscard]] float2 outwardNormal(const float2 tangent) noexcept {
            return normalize(float2{tangent.y, -tangent.x});
        }

        [[nodiscard]] i32 slabCross(
            const math::ContourPoint a, const math::ContourPoint b, const math::ContourPoint c) noexcept {
            return (b.m_x32 - a.m_x32) * (c.m_y32 - a.m_y32) - (b.m_y32 - a.m_y32) * (c.m_x32 - a.m_x32);
        }

        using SlabVertices = std::array<SlabVertex, kSlabVertexCount>;

        void appendSlabWall(
            SlabVertices &vertices, u32 &next, const SlabVertex front_a, const SlabVertex front_b) noexcept {
            const SlabVertex rear_a{front_a.m_local, front_a.m_flags | kSlabRear, front_a.m_nx, front_a.m_ny};
            const SlabVertex rear_b{front_b.m_local, front_b.m_flags | kSlabRear, front_b.m_nx, front_b.m_ny};

            vertices[next++] = front_a;
            vertices[next++] = front_b;
            vertices[next++] = rear_b;
            vertices[next++] = front_a;
            vertices[next++] = rear_b;
            vertices[next++] = rear_a;
        }

        [[nodiscard]] u32 slabWallAoLevel(const u32 mask, const math::ContourPoint point) noexcept {
            u32 nearest = 0u;
            i32 best_distance = 2049;
            for (u32 corner = 0u; corner < 4u; ++corner) {
                if ((mask & (1u << corner)) != 0u) {
                    continue;
                }

                const i32 x = (corner == 1u or corner == 2u) ? 32 : 0;
                const i32 y = corner >= 2u ? 32 : 0;
                const i32 dx = x - point.m_x32;
                const i32 dy = y - point.m_y32;
                const i32 distance = dx * dx + dy * dy;
                if (distance < best_distance) {
                    best_distance = distance;
                    nearest = corner;
                }
            }

            const u32 sx = (mask >> (nearest ^ 1u)) & 1u;
            const u32 sy = (mask >> (nearest ^ 3u)) & 1u;
            const u32 diagonal = (mask >> (nearest ^ 2u)) & 1u;
            return (sx != 0u and sy != 0u) ? 3u : sx + sy + diagonal;
        }

        void appendSlabBridge(SlabVertices &vertices, u32 &next, const u32 mask) noexcept {
            const auto points = math::contourPoints();
            const auto lobes = math::contourChords(math::contourCase(15u ^ mask));
            std::array<math::ContourPoint, kSlabBridgeLoopSize> loop{};
            u32 loop_size = 0u;
            u32 first_lobe_chord = 0u;
            for (u32 corner = 0u; corner < 4u; ++corner) {
                if ((mask & (1u << corner)) != 0u) {
                    loop[loop_size++] = points[corner];
                    continue;
                }

                // Traverse the air arc in reverse to keep solid on the left.
                PPR_ASSERT(lobes[first_lobe_chord].m_component_bits == (1u << corner));
                loop[loop_size++] = points[lobes[first_lobe_chord + 3u].m_b];
                for (u32 i = first_lobe_chord + 4u; i > first_lobe_chord; --i) {
                    loop[loop_size++] = points[lobes[i - 1u].m_a];
                }

                first_lobe_chord += 4u;
            }

            PPR_ASSERT(loop_size == loop.size() and first_lobe_chord == lobes.size());
            i32 area = 0;
            for (u32 i = 0u; i < loop_size; ++i) {
                area += slabCross(points[0u], loop[i], loop[(i + 1u) % loop_size]);
            }

            auto remaining = loop;
            i32 covered = 0;
            while (loop_size > 3u) {
                bool clipped = false;
                for (u32 i = 0u; i < loop_size; ++i) {
                    const u32 previous = (i + loop_size - 1u) % loop_size;
                    const u32 following = (i + 1u) % loop_size;
                    const auto a = remaining[previous];
                    const auto b = remaining[i];
                    const auto c = remaining[following];
                    const i32 triangle = slabCross(a, b, c);
                    if (triangle <= 0) {
                        continue;
                    }

                    bool contains_corner = false;
                    for (u32 p = 0u; p < loop_size and not contains_corner; ++p) {
                        if (p == previous or p == i or p == following) {
                            continue;
                        }

                        const auto point = remaining[p];
                        contains_corner = slabCross(a, b, point) >= 0 and
                                          slabCross(b, c, point) >= 0 and
                                          slabCross(c, a, point) >= 0;
                    }

                    if (contains_corner) {
                        continue;
                    }

                    vertices[next++] = {a.word(), mask};
                    vertices[next++] = {c.word(), mask};
                    vertices[next++] = {b.word(), mask};
                    covered += triangle;
                    std::move(remaining.begin() + i + 1u, remaining.begin() + loop_size, remaining.begin() + i);
                    --loop_size;
                    clipped = true;
                    break;
                }

                PPR_ASSERT(clipped);
            }

            const i32 last = slabCross(remaining[0u], remaining[1u], remaining[2u]);
            PPR_ASSERT(last > 0 and covered + last == area and area == 1216);
            vertices[next++] = {remaining[0u].word(), mask};
            vertices[next++] = {remaining[2u].word(), mask};
            vertices[next++] = {remaining[1u].word(), mask};

            for (u32 index = 0u; index < lobes.size(); ++index) {
                const u32 first = index - index % 4u;
                const auto a = points[lobes[index].m_b];
                const auto b = points[lobes[index].m_a];
                const float2 control{16.0f, 16.0f};
                const float2 from = pointXY(points[lobes[first].m_a]) - control;
                const float2 to = control - pointXY(points[lobes[first + 3u].m_b]);
                const float i = static_cast<float>(index - first);
                const float2 normal_a = outwardNormal((3.0f - i) * from + (i + 1.0f) * to);
                const float2 normal_b = outwardNormal((4.0f - i) * from + i * to);

                const u32 flags_a = mask | kSlabWall | (slabWallAoLevel(mask, a) << kSlabAoShift);
                const u32 flags_b = mask | kSlabWall | (slabWallAoLevel(mask, b) << kSlabAoShift);
                appendSlabWall(
                    vertices, next, {a.word(), flags_a, normal_a.x, normal_a.y},
                    {b.word(), flags_b, normal_b.x, normal_b.y});
            }

            for (u32 edge = 0u; edge < 4u; ++edge) {
                const u32 following = (edge + 1u) % 4u;
                const bool starts_solid = (mask & (1u << edge)) != 0u;
                const auto a = points[starts_solid ? edge : edge + 4u];
                const auto b = points[starts_solid ? edge + 4u : following];
                const float2 normal = outwardNormal(pointXY(b) - pointXY(a));
                const u32 solid_corner = 1u << (starts_solid ? edge : following);
                const u32 flags = solid_corner | kSlabWall | kSlabPerimeter;
                appendSlabWall(
                    vertices, next, {a.word(), flags, normal.x, normal.y}, {b.word(), flags, normal.x, normal.y});
            }
        }

        [[nodiscard]] SlabVertices makeSlabVertices() noexcept {
            const auto points = math::contourPoints();
            SlabVertices vertices{};
            u32 next = 0u;
            for (u32 mask = 0u; mask < 16u; ++mask) {
                const auto shape = math::contourCase(mask);
                PPR_ASSERT(next == shape.startVertex());

                for (const auto triangle: math::contourTriangles(shape)) {
                    vertices[next++] = {points[triangle.m_a].word(), triangle.m_component_bits};
                    vertices[next++] = {points[triangle.m_c].word(), triangle.m_component_bits};
                    vertices[next++] = {points[triangle.m_b].word(), triangle.m_component_bits};
                }

                const auto chords = math::contourChords(shape);
                for (u32 index = 0u; index < shape.m_edge_count; ++index) {
                    const auto chord = chords[index];
                    const auto a = points[chord.m_a];
                    const auto b = points[chord.m_b];
                    float2 normal_a = outwardNormal(pointXY(b) - pointXY(a));
                    float2 normal_b = normal_a;
                    if (shape.m_edge_count > 1u) {
                        // Each curved component contributes four consecutive
                        // chords of a quadratic with control point (16,16).
                        const u32 first = index - index % 4u;
                        const float2 control{16.0f, 16.0f};
                        const float2 from = control - pointXY(points[chords[first].m_a]);
                        const float2 to = pointXY(points[chords[first + 3u].m_b]) - control;
                        const float i = static_cast<float>(index - first);
                        normal_a = outwardNormal((4.0f - i) * from + i * to);
                        normal_b = outwardNormal((3.0f - i) * from + (i + 1.0f) * to);
                    }

                    const u32 flags = chord.m_component_bits | kSlabWall;
                    const u32 flags_a = flags | (slabWallAoLevel(mask, a) << kSlabAoShift);
                    const u32 flags_b = flags | (slabWallAoLevel(mask, b) << kSlabAoShift);
                    const SlabVertex front_a{a.word(), flags_a, normal_a.x, normal_a.y};
                    const SlabVertex front_b{b.word(), flags_b, normal_b.x, normal_b.y};

                    // Independently, all air corners see the same population;
                    // the two neighbours around a saddle's air corner make 3.
                    const u32 expected_ao = (mask == 5u or mask == 10u) ? 3u : static_cast<u32>(std::popcount(mask));
                    PPR_ASSERT((front_a.m_flags >> kSlabAoShift) == expected_ao);
                    PPR_ASSERT((front_b.m_flags >> kSlabAoShift) == expected_ao);
                    appendSlabWall(vertices, next, front_a, front_b);
                }
            }

            PPR_ASSERT(next == kSlabCanonicalVertices);
            appendSlabBridge(vertices, next, 5u);
            PPR_ASSERT(next == kSlabCanonicalVertices + kSlabBridgeVertices);
            appendSlabBridge(vertices, next, 10u);
            PPR_ASSERT(next == kSlabApronStart);

            for (const u32 plane: {kSlabRear, 0u}) {
                for (const u32 corner: {0u, 2u, 1u, 0u, 3u, 2u}) {
                    vertices[next++] = {points[corner].word(), kSlabApron | plane};
                }
            }

            PPR_ASSERT(next == vertices.size());
            return vertices;
        }

        [[nodiscard]] std::error_code validateSlabBlocks(
            const std::span<const SlabBlockUpload> blocks, const u32 count) {
            std::optional<u32> previous;
            for (const auto &block: blocks) {
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, block.m_block_id < count and
                                      (not previous or block.m_block_id > *previous) and
                                      block.m_records.size() <= kSlabBlockCapacity and
                                      block.m_group_counts.front() == 0u and
                                      block.m_records.size() == slabPrefixLength(block.m_group_counts)
                                  ? std::error_code{}
                                  : std::make_error_code(std::errc::invalid_argument));
                previous = block.m_block_id;
            }

            return {};
        }

        [[nodiscard]] std::error_code validateSlabWords(
            const std::span<const SlabWordRange> ranges, const std::size_t payload_count, const u32 capacity) {
            u32 previous_end = 0u;
            std::size_t total = 0u;
            for (const SlabWordRange range: ranges) {
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, range.m_first_word >= previous_end and
                                      range.m_first_word < capacity and
                                      range.m_count != 0u and
                                      range.m_count <= capacity - range.m_first_word
                                  ? std::error_code{}
                                  : std::make_error_code(std::errc::invalid_argument));

                previous_end = range.m_first_word + range.m_count;
                total += range.m_count;
            }

            PPR_RETURN_ERROR_ON_FAIL(
                GridPass,
                total == payload_count ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
            return {};
        }
    }

    std::error_code GridPass::stageSlabInitial(
        const u32 edge, const u64 revision, Array<u32> initial_words, Array<SlabBlockUpload> blocks, const u64 seed) {
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, validSlabEdge(edge) and
                              (m_world.m_world_edge == 0u or m_world.m_world_edge == edge) and
                              initial_words.size() == static_cast<std::size_t>(edge) * edge
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, not m_world.m_slab and not m_world.m_terrain_staging_encoded
                          ? std::error_code{}
                          : std::make_error_code(std::errc::operation_in_progress));

        const float h = m_world.m_cell_size_m;
        const float thickness = visualSlabThickness_();
        const u32 boundary_material = m_world.m_boundary_material_id;
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, h >= 0.32f / std::sqrt(34.0f) and
                              std::isfinite(static_cast<float>(edge) * h) and
                              std::isfinite(thickness) and
                              thickness > 0.0f and
                              boundary_material > 0u and
                              boundary_material < 0xffffu
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));

        if (m_world.m_visuals_set) {
            const auto &visuals = m_world.m_terrain_visuals;
            const auto visual = std::ranges::find(visuals, boundary_material, &GridTerrainVisual::m_material_id);
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass,
                visual != visuals.end() ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        }

        const u32 axis = slabAxisCount(edge + 1u, kSlabBlockEdge);
        const u32 block_count = axis * axis;
        PPR_RETURN_ERROR_ON_FAIL(GridPass, validateSlabBlocks(blocks, block_count));

        auto staged = std::make_unique<SlabUploadState>();
        staged->m_seed = seed;
        staged->m_cell_size_m = h;
        staged->m_thickness_m = thickness;
        staged->m_boundary_material_id = boundary_material;
        staged->m_groups.resize(block_count);

        auto &pending = staged->m_pending.emplace();
        pending.m_revision = revision;
        pending.m_edits.m_static_ranges.push_back({0u, edge * edge});
        pending.m_edits.m_static_words = std::move(initial_words);
        pending.m_initial_instances.resize(block_count * kSlabBlockCapacity);
        for (const auto &block: blocks) {
            std::ranges::copy(
                block.m_records, pending.m_initial_instances.data() + block.m_block_id * kSlabBlockCapacity);
            staged->m_groups[block.m_block_id] = block.m_group_counts;
        }

        m_world.m_slab = std::move(staged);
        m_world.m_world_edge = edge;
        return {};
    }

    std::error_code GridPass::stageSlabEdits(
        const u64 ticket, const u64 revision, Array<SlabWordRange> static_word_ranges, Array<u32> static_words,
        Array<SlabBlockUpload> blocks) {
        auto *const staged = m_world.m_slab.get();
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, staged != nullptr ? std::error_code{} : std::make_error_code(std::errc::not_connected));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            not staged->m_pending ? std::error_code{} : std::make_error_code(std::errc::operation_in_progress));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, ticket > staged->m_ticket and revision > staged->m_revision
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));

        const u32 edge = m_world.m_world_edge;
        PPR_RETURN_ERROR_ON_FAIL(GridPass, validateSlabWords(static_word_ranges, static_words.size(), edge * edge));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, validateSlabBlocks(blocks, static_cast<u32>(staged->m_groups.size())));

        auto &pending = staged->m_pending.emplace();
        pending.m_ticket = ticket;
        pending.m_revision = revision;
        pending.m_edits = {std::move(static_word_ranges), std::move(static_words), std::move(blocks)};
        return {};
    }

    std::error_code GridPass::applySlabPublication_(const GridStagedFrame &stage) {
        const auto &publication = *stage.slabPublication();
        const auto &edits = publication.m_edits;
        const auto *const live = liveInput(stage.m_offer);
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            live and
                    live->m_boundary.isBound() and
                    (publication.m_initial or (live->m_boundary.m_phase == EWorldBoundaryPhase::released and
                                                  publication.m_ticket == live->m_boundary.m_released_sequence))
                ? std::error_code{}
                : std::make_error_code(std::errc::invalid_argument));

        if (publication.m_initial) {
            if (m_world.m_slab and m_world.m_slab->m_seed == stage.m_ack_seed) {
                return {};
            }

            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, stageSlabInitial(
                              stage.m_world_edge, publication.m_revision, edits.m_static_words, edits.m_blocks,
                              stage.m_ack_seed));
            return {};
        }

        auto *const slab = m_world.m_slab.get();
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, slab and slab->m_seed == stage.m_ack_seed ? std::error_code{}
                                                                : std::make_error_code(std::errc::invalid_argument));
        if (publication.m_revision <= slab->m_revision or
            (slab->m_pending and publication.m_revision <= slab->m_pending->m_revision)) {
            return {};
        }

        // A newer offer includes every unacknowledged range. Supersede an
        // unsubmitted edit, but keep the install until its first scene submits.
        if (slab->m_pending) {
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, slab->m_pending->m_ticket != 0u and not slab->m_encoded
                              ? std::error_code{}
                              : std::make_error_code(std::errc::operation_in_progress));
        }

        auto previous = std::exchange(slab->m_pending, std::nullopt);
        if (stage.m_has_slab_delta) {
            const auto checked = [&]() -> std::error_code {
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, publication.m_ticket > slab->m_ticket
                                  ? std::error_code{}
                                  : std::make_error_code(std::errc::invalid_argument));

                const u32 edge = m_world.m_world_edge;
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, validateSlabWords(edits.m_static_ranges, edits.m_static_words.size(), edge * edge));
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, validateSlabBlocks(edits.blockUploads(), static_cast<u32>(slab->m_groups.size())));
                return {};
            }();
            if (checked) {
                slab->m_pending = std::move(previous);
                PPR_RETURN_ERROR_ON_FAIL(GridPass, checked);
            }

            // The request slot outlives synchronous encoding and settlement.
            // uploadBufferData copies the bytes before the encoder returns.
            slab->m_pending.emplace(
                SlabPendingUpload{
                    .m_ticket = publication.m_ticket, .m_revision = publication.m_revision, .m_live_edits = &edits});
            return {};
        }

        const auto staged = stageSlabEdits(
            publication.m_ticket, publication.m_revision, edits.m_static_ranges, edits.m_static_words, edits.m_blocks);
        if (staged) {
            slab->m_pending = std::move(previous);
            PPR_RETURN_ERROR_ON_FAIL(GridPass, staged);
        }

        return {};
    }

    u64 GridPass::slabRevision() const noexcept {
        return m_world.m_slab ? m_world.m_slab->m_revision : 0u;
    }

    void GridPass::discardPendingSlabEdit() noexcept {
        auto *const slab = m_world.m_slab.get();
        if (slab and slab->m_pending and slab->m_pending->m_ticket != 0u) {
            PPR_ASSERT(not slab->m_encoded);
            slab->m_pending.reset();
        }
    }

    void GridPass::releaseLiveSceneInputs() noexcept {
        auto *const slab = m_world.m_slab.get();
        if (slab and slab->m_pending and slab->m_pending->m_live_edits) {
            slab->m_encoded = false;
            slab->m_pending.reset();
        }
    }

    u64 GridPass::slabEditCountForTest() const noexcept {
        return m_world.m_slab ? m_world.m_slab->m_accepted_edits : 0u;
    }

    rhi::IBuffer *GridPass::slabInstancesForTest() const noexcept {
        return m_world.m_slab ? m_world.m_slab->m_instances.get() : nullptr;
    }

    // ------------------------------------------------------------------
    // copy encoding on the existing scene submission
    // ------------------------------------------------------------------

    std::error_code GridPass::prepareSlabUploads(const PreRenderContext &context) {
        settleSlabDraw_(kFenceValueNone);
        auto *const staged = m_world.m_slab.get();
        if (staged == nullptr or not staged->m_pending) {
            return {};
        }

        const hal::ProfileScope upload_scope{"GridPass.SlabUploads"};
        staged->m_encoded = false;
        auto &pending = *staged->m_pending;
        const auto &edits = pending.edits();
        auto terrain = m_world.m_terrain_cells;
        auto instances = staged->m_instances;
        auto template_vertices = staged->m_template_vertices;
        if (not terrain) {
            rhi::BufferDesc desc{};
            desc.size = static_cast<u64>(m_world.m_world_edge) * m_world.m_world_edge * sizeof(u32);
            desc.elementSize = sizeof(u32);
            desc.memoryType = rhi::MemoryType::DeviceLocal;
            desc.usage = enumCombine(
                enumCombine(rhi::BufferUsage::ShaderResource, rhi::BufferUsage::CopyDestination),
                rhi::BufferUsage::CopySource);
            desc.defaultState = rhi::ResourceState::CopyDestination;
            desc.label = "world packed terrain input";
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, rhi::countFrameResource(context.m_device.createBuffer(desc, nullptr, terrain.writeRef())));
        }

        if (not instances) {
            rhi::BufferDesc desc{};
            desc.size = staged->m_groups.size() * kSlabBlockCapacity * sizeof(SlabInstance);
            desc.elementSize = sizeof(SlabInstance);
            desc.memoryType = rhi::MemoryType::DeviceLocal;
            desc.usage = enumCombine(
                enumCombine(rhi::BufferUsage::VertexBuffer, rhi::BufferUsage::CopyDestination),
                rhi::BufferUsage::CopySource);
            desc.defaultState = rhi::ResourceState::CopyDestination;
            desc.label = "world slab instances";
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, rhi::countFrameResource(context.m_device.createBuffer(desc, nullptr, instances.writeRef())));
        }

        // uploadBufferData copies into encoder-owned staging; the command buffer
        // retains it through the same submission fence as its copy commands.
        auto &encoder = context.m_encoder;
        const auto upload = [&](rhi::IBuffer *buffer, u64 offset, u64 bytes, const void *data) -> std::error_code {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, encoder.uploadBufferData(buffer, offset, bytes, data));

            m_slab_work.m_upload_bytes += bytes;
            ++m_slab_work.m_upload_ranges;
            m_slab_work.m_content_upload_bytes += bytes;
            return {};
        };

        if (not pending.m_initial_instances.empty()) {
            const auto vertices = makeSlabVertices();
            if (not template_vertices) {
                rhi::BufferDesc desc{};
                desc.size = sizeof(vertices);
                desc.elementSize = sizeof(SlabVertex);
                desc.memoryType = rhi::MemoryType::DeviceLocal;
                desc.usage = enumCombine(rhi::BufferUsage::VertexBuffer, rhi::BufferUsage::CopyDestination);
                desc.defaultState = rhi::ResourceState::VertexBuffer;
                desc.label = "slab template vertices";
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, rhi::countFrameResource(
                                  context.m_device.createBuffer(desc, nullptr, template_vertices.writeRef())));
            }

            encoder.setBufferState(template_vertices, rhi::ResourceState::CopyDestination);
            PPR_RETURN_ERROR_ON_FAIL(GridPass, upload(template_vertices, 0u, sizeof(vertices), vertices.data()));
            encoder.setBufferState(template_vertices, rhi::ResourceState::VertexBuffer);
        }

        if (not edits.m_static_ranges.empty()) {
            encoder.setBufferState(terrain, rhi::ResourceState::CopyDestination);
            std::size_t source = 0u;
            for (const SlabWordRange range: edits.m_static_ranges) {
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, upload(
                                  terrain, range.m_first_word * sizeof(u32), range.m_count * sizeof(u32),
                                  edits.m_static_words.data() + source));
                source += range.m_count;
            }

            encoder.setBufferState(terrain, rhi::ResourceState::ShaderResource);
        }

        if (not pending.m_initial_instances.empty()) {
            encoder.setBufferState(instances, rhi::ResourceState::CopyDestination);
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, upload(
                              instances, 0u, pending.m_initial_instances.size() * sizeof(SlabInstance),
                              pending.m_initial_instances.data()));
            encoder.setBufferState(instances, rhi::ResourceState::VertexBuffer);
        } else if (not edits.blockUploads().empty()) {
            encoder.setBufferState(instances, rhi::ResourceState::CopyDestination);
            for (const auto &block: edits.blockUploads()) {
                const u32 old_length = slabPrefixLength(staged->m_groups[block.m_block_id]);
                const u64 offset = static_cast<u64>(block.m_block_id) * kSlabBlockCapacity * sizeof(SlabInstance);
                if (old_length > block.m_records.size()) {
                    std::array<SlabInstance, kSlabBlockCapacity> padded{};
                    std::ranges::copy(block.m_records, padded.begin());
                    PPR_RETURN_ERROR_ON_FAIL(
                        GridPass, upload(instances, offset, old_length * sizeof(SlabInstance), padded.data()));
                } else if (not block.m_records.empty()) {
                    PPR_RETURN_ERROR_ON_FAIL(
                        GridPass,
                        upload(
                            instances, offset, block.m_records.size() * sizeof(SlabInstance), block.m_records.data()));
                }
            }

            encoder.setBufferState(instances, rhi::ResourceState::VertexBuffer);
        }

        m_world.m_terrain_cells = std::move(terrain);
        staged->m_instances = std::move(instances);
        staged->m_template_vertices = std::move(template_vertices);
        staged->m_encoded = true;
        return {};
    }

    void GridPass::commitSlabUploads_() noexcept {
        auto *const staged = m_world.m_slab.get();
        if (staged == nullptr or not staged->m_encoded) {
            return;
        }

        const auto &pending = *staged->m_pending;
        for (const auto &block: pending.edits().blockUploads()) {
            staged->m_groups[block.m_block_id] = block.m_group_counts;
        }

        staged->m_ticket = pending.m_ticket;
        staged->m_revision = pending.m_revision;
        staged->m_accepted_edits += pending.m_ticket != 0u;
        staged->m_pending.reset();
        staged->m_encoded = false;
    }

    // ------------------------------------------------------------------
    // jittered slab visibility and fenced indirect lists
    // ------------------------------------------------------------------

    std::pair<rhi::IBuffer *, std::size_t> GridPass::slabIndirectBufferForTest() const noexcept {
        PPR_ASSERT(m_world.m_slab and m_world.m_slab->m_draw_prepared);
        const auto &slab = *m_world.m_slab;
        if (not slab.m_draw_slot) {
            return {};
        }

        const auto &slot = slab.m_args_slots[*slab.m_draw_slot];
        return {slot.m_buffer.get(), slot.m_args.size()};
    }

    namespace {
        static_assert(
            std::is_standard_layout_v<rhi::IndirectDrawArguments> and
            std::is_trivially_copyable_v<rhi::IndirectDrawArguments>);
        static_assert(sizeof(rhi::IndirectDrawArguments) == 16u and alignof(rhi::IndirectDrawArguments) == 4u);
        static_assert(PPR_OFFSETOF(rhi::IndirectDrawArguments, vertexCountPerInstance) == 0u);
        static_assert(PPR_OFFSETOF(rhi::IndirectDrawArguments, instanceCount) == 4u);
        static_assert(PPR_OFFSETOF(rhi::IndirectDrawArguments, startVertexLocation) == 8u);
        static_assert(PPR_OFFSETOF(rhi::IndirectDrawArguments, startInstanceLocation) == 12u);

        [[nodiscard]] Box slabFootprint(
            const float4x4 &inverse_jittered_vp, const float thickness, const float extent) noexcept {
            Box footprint;
            std::array<float3, 8u> corners;
            for (u32 index = 0u; index < corners.size(); ++index) {
                const float4 clip{
                    (index & 1u) != 0u ? 1.0f : -1.0f, (index & 2u) != 0u ? 1.0f : -1.0f,
                    (index & 4u) != 0u ? 1.0f : 0.0f, 1.0f};
                const float4 world = clip * inverse_jittered_vp;
                const float3 point{world.x / world.w, world.y / world.w, world.z / world.w};
                if (not std::isfinite(point.x) or not std::isfinite(point.y) or not std::isfinite(point.z)) {
                    // An unbounded projection skips the coarse restriction.
                    return Box{float3{0.0f, 0.0f, 0.0f}, float3{extent, extent, thickness}};
                }

                corners[index] = point;
                if (point.z >= 0.0f and point.z <= thickness) {
                    footprint.extend(point);
                }
            }

            // A frustum clipped to [0,T] has only original corners and
            // intersections of these planes with its twelve edges.
            for (u32 axis = 1u; axis < corners.size(); axis <<= 1u) {
                for (u32 index = 0u; index < corners.size(); ++index) {
                    if ((index & axis) != 0u) {
                        continue;
                    }

                    const float3 a = corners[index];
                    const float3 b = corners[index | axis];
                    for (const float plane: {0.0f, thickness}) {
                        if ((a.z < plane) == (b.z < plane)) {
                            continue;
                        }

                        const float t = (plane - a.z) / (b.z - a.z);
                        footprint.extend(float3{std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t), plane});
                    }
                }
            }

            return footprint;
        }
    }

    void GridPass::settleSlabDraw_(const FenceCompletionValue submitted) noexcept {
        auto *const slab = m_world.m_slab.get();
        if (slab == nullptr) {
            return;
        }

        if (slab->m_draw_slot) {
            auto &slot = slab->m_args_slots[*slab->m_draw_slot];
            if (submitted != kFenceValueNone and (slab->m_args_uploaded or slab->m_args_read)) {
                slot.m_last_use = submitted;
            } else if (slab->m_args_uploaded) {
                // A failed submission did not publish the uploaded list.
                slot.m_args.clear();
            }
        }

        slab->m_draw_slot.reset();
        slab->m_draw_prepared = false;
        slab->m_args_uploaded = false;
        slab->m_args_read = false;
    }

    void GridPass::discardUnsubmittedSlab() noexcept {
        if (m_world.m_slab) {
            m_world.m_slab->m_encoded = false;
            settleSlabDraw_(kFenceValueNone);
        }
    }

    std::error_code GridPass::prepareSlabDraw_(const PreRenderContext &context, const bool released_scene) {
        const hal::ProfileScope scope{"GridPass.SlabVisibility"};
        settleSlabDraw_(kFenceValueNone);
        auto &slab = *m_world.m_slab;
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, released_scene or not slab.m_pending or slab.m_encoded
                          ? std::error_code{}
                          : std::make_error_code(std::errc::operation_not_permitted));

        const u32 edge = m_world.m_world_edge;
        const u32 axis = slabAxisCount(edge + 1u, kSlabBlockEdge);
        const float h = slab.m_cell_size_m;
        const float extent = static_cast<float>(edge) * h;
        const Box footprint = slabFootprint(
            m_camera_view.m_invert_jittered_view_projection, slab.m_thickness_m, extent);
        const auto &lo = footprint.corner[0];
        const auto &hi = footprint.corner[1];
        if (lo.x > hi.x or hi.x < 0.0f or hi.y < 0.0f or lo.x > extent or lo.y > extent) {
            slab.m_draw_prepared = true;
            return {};
        }

        const bool relief_apron = m_render_tuning.m_rim_reach > 0.0f and
                                  std::ranges::any_of(m_world.m_terrain_visuals, [](const GridTerrainVisual &visual) {
                                      return visual.m_height_scale_m > 0.0f;
                                  });
        const float relief_guard = relief_apron ? kSlabApronCap * h : 0.0f;

        // Include the proxy reach as well as a half cell for the coarse
        // block range and inverse projection roundoff.
        const auto block_at = [h, edge](const float coordinate) {
            return static_cast<u32>(pprTerrainDualAddress(coordinate, h, static_cast<i32>(edge)) + 1) / kSlabBlockEdge;
        };
        const float coarse_guard = 0.5f * h + relief_guard;
        const u32 first_x = block_at(lo.x - coarse_guard);
        const u32 first_y = block_at(lo.y - coarse_guard);
        const u32 last_x = block_at(hi.x + coarse_guard);
        const u32 last_y = block_at(hi.y + coarse_guard);
        const auto frustum = makeZeroToOneFrustum(m_camera_view.m_jittered_view_projection);

        const auto bounds = [edge, h, extent, relief_guard](const u32 block) {
            const u32 low = block * kSlabBlockEdge;
            const u32 end = (std::min) (low + kSlabBlockEdge, edge + 1u);
            return std::pair{
                (std::max) (0.0f, (static_cast<float>(low) - 0.5f) * h - relief_guard),
                (std::min) (extent, (static_cast<float>(end) - 0.5f) * h + relief_guard)};
        };

        auto &args = slab.m_args_scratch;
        args.clear();
        const std::span<const SlabBlockUpload> edits = not released_scene and slab.m_pending
                                                           ? slab.m_pending->edits().blockUploads()
                                                           : std::span<const SlabBlockUpload>{};
        for (u32 y = first_y; y <= last_y; ++y) {
            const auto [low_y, high_y] = bounds(y);
            auto edit = std::ranges::lower_bound(edits, y * axis + first_x, {}, &SlabBlockUpload::m_block_id);
            for (u32 x = first_x; x <= last_x; ++x) {
                const u32 block = y * axis + x;
                const SlabGroupCounts *counts = &slab.m_groups[block];
                if (edit != edits.end() and edit->m_block_id == block) {
                    counts = &edit->m_group_counts;
                    ++edit;
                }

                if (*counts == SlabGroupCounts{}) {
                    continue;
                }

                const auto [low_x, high_x] = bounds(x);
                const Box box{float3{low_x, low_y, 0.0f}, float3{high_x, high_y, slab.m_thickness_m}};
                if (not frustum.isVisible(box)) {
                    continue;
                }

                ++m_slab_work.m_visible_blocks;
                u32 start_instance = block * kSlabBlockCapacity;
                for (u32 mask = 1u; mask < counts->size(); ++mask) {
                    const u32 count = (*counts)[mask];
                    if (count != 0u) {
                        if (mask < kSlabBridge5) {
                            const auto shape = math::contourCase(mask);
                            args.push_back({shape.vertexCount(), count, shape.startVertex(), start_instance});
                        } else {
                            const u32 first = kSlabCanonicalVertices + (mask - kSlabBridge5) * kSlabBridgeVertices;
                            args.push_back({kSlabBridgeVertices, count, first, start_instance});
                        }

                        start_instance += count;
                    }
                }
            }
        }

        m_slab_work.m_visible_groups = args.size();
        if (args.empty()) {
            slab.m_draw_prepared = true;
            return {};
        }

        if (relief_apron) {
            // A straight-on orthographic camera cannot see the rear rim.
            const bool rear_visible = m_camera_view.m_camera_mode != ECameraProjection::orthographic or
                                      m_camera_view.m_forward.x != 0.0f or
                                      m_camera_view.m_forward.y != 0.0f;
            const auto group_count = args.size();
            const u32 full_start = math::contourCase(15u).startVertex();
            for (const u32 start: {kSlabApronStart, kSlabFrontApronStart}) {
                if (start == kSlabApronStart and not rear_visible) {
                    continue;
                }

                for (std::size_t group = 0u; group < group_count; ++group) {
                    const auto base = args[group];
                    if (base.startVertexLocation != full_start) {
                        args.push_back({kSlabApronVertices, base.instanceCount, start, base.startInstanceLocation});
                    }
                }
            }
        }

        const auto visuals = prepareTerrainVisuals_(context.m_device, 0u);
        PPR_RETURN_ERROR_ON_FAIL(GridPass, visuals);
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, *visuals ? std::error_code{} : std::make_error_code(std::errc::operation_in_progress));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureLightingFallback_(context.m_device));

        const u64 bytes = args.size() * sizeof(rhi::IndirectDrawArguments);
        for (u32 index = 0u; index < slab.m_args_slots.size(); ++index) {
            const auto &cached = slab.m_args_slots[index].m_args;
            if (cached.size() == args.size() and std::memcmp(cached.data(), args.data(), bytes) == 0) {
                slab.m_draw_slot = index;
                slab.m_draw_prepared = true;
                return {};
            }
        }

        const std::array uses{slab.m_args_slots[0].m_last_use, slab.m_args_slots[1].m_last_use};
        const u32 selected = selectRingSlot(context.m_completed_fence_value, uses, 0u);
        auto &slot = slab.m_args_slots[selected];
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, slotFenceComplete(context.m_completed_fence_value, slot.m_last_use)
                          ? std::error_code{}
                          : std::make_error_code(std::errc::operation_would_block));

        auto buffer = slot.m_buffer;
        if (not buffer or buffer->getDesc().size < bytes) {
            rhi::BufferDesc desc{};
            desc.size = bytes;
            desc.elementSize = sizeof(rhi::IndirectDrawArguments);
            desc.memoryType = rhi::MemoryType::DeviceLocal;
            desc.usage = enumCombine(
                enumCombine(rhi::BufferUsage::IndirectArgument, rhi::BufferUsage::CopyDestination),
                rhi::BufferUsage::CopySource);
            desc.defaultState = rhi::ResourceState::IndirectArgument;
            desc.label = "visible slab indirect arguments";
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, rhi::countFrameResource(context.m_device.createBuffer(desc, nullptr, buffer.writeRef())));
        }

        auto &encoder = context.m_encoder;
        encoder.setBufferState(buffer, rhi::ResourceState::CopyDestination);
        PPR_RETURN_ERROR_ON_FAIL(GridPass, encoder.uploadBufferData(buffer, 0u, bytes, args.data()));
        encoder.setBufferState(buffer, rhi::ResourceState::IndirectArgument);

        m_slab_work.m_upload_bytes += bytes;
        ++m_slab_work.m_upload_ranges;

        slot.m_buffer = std::move(buffer);
        slot.m_args.swap(args);
        slab.m_draw_slot = selected;
        slab.m_args_uploaded = true;
        slab.m_draw_prepared = true;
        return {};
    }

    // ------------------------------------------------------------------
    // slab material program and D32 draw
    // ------------------------------------------------------------------

    namespace {
        constexpr u32 kSlabHasFineCH{1u};
        constexpr u32 kSlabHasBackdrop{2u};
        constexpr u32 kSlabHasPalette{4u};
        constexpr u32 kSlabOrtho{8u};
        constexpr u32 kSlabHableEligibility{16u};
        constexpr u32 kSlabCameraSpotlight{32u};
        constexpr u32 kSlabBicubicHrcProbes{64u};
        constexpr u32 kSlabMultisampled{128u}; // Mirrors grid_slab.slang.

        struct alignas(16) SlabFrame {
            float m_view_projection[4][4]{};
            float m_eye[3]{}, m_cell_size_m{};
            float m_thickness_m{};
            u32 m_extent{}, m_boundary_material_id{}, m_flags{};
            float m_camera_spot_raster[4]{};
        };
        static_assert(std::is_standard_layout_v<SlabFrame> and std::is_trivially_copyable_v<SlabFrame>);
        static_assert(sizeof(SlabFrame) == 112u and alignof(SlabFrame) == 16u);
        static_assert(PPR_OFFSETOF(SlabFrame, m_view_projection) == 0u);
        static_assert(PPR_OFFSETOF(SlabFrame, m_eye) == 64u);
        static_assert(PPR_OFFSETOF(SlabFrame, m_cell_size_m) == 76u);
        static_assert(PPR_OFFSETOF(SlabFrame, m_thickness_m) == 80u);
        static_assert(PPR_OFFSETOF(SlabFrame, m_extent) == 84u);
        static_assert(PPR_OFFSETOF(SlabFrame, m_boundary_material_id) == 88u);
        static_assert(PPR_OFFSETOF(SlabFrame, m_flags) == 92u);
        static_assert(PPR_OFFSETOF(SlabFrame, m_camera_spot_raster) == 96u);

        struct alignas(16) SlabMaterialFrame {
            float m_camera_forward[3]{}, m_gradient_scale_x{};
            float m_ambient_irradiance[3]{}, m_gradient_scale_y{};
            float m_backdrop_viewport[4]{};
            GridRenderTuning m_tuning{};
        };
        static_assert(std::is_standard_layout_v<SlabMaterialFrame> and std::is_trivially_copyable_v<SlabMaterialFrame>);
        static_assert(sizeof(SlabMaterialFrame) == 96u and alignof(SlabMaterialFrame) == 16u);
        static_assert(PPR_OFFSETOF(SlabMaterialFrame, m_camera_forward) == 0u);
        static_assert(PPR_OFFSETOF(SlabMaterialFrame, m_gradient_scale_x) == 12u);
        static_assert(PPR_OFFSETOF(SlabMaterialFrame, m_ambient_irradiance) == 16u);
        static_assert(PPR_OFFSETOF(SlabMaterialFrame, m_gradient_scale_y) == 28u);
        static_assert(PPR_OFFSETOF(SlabMaterialFrame, m_backdrop_viewport) == 32u);
        static_assert(PPR_OFFSETOF(SlabMaterialFrame, m_tuning) == 48u);

        [[nodiscard]] std::error_code validateSlabLayout(slang::IModule &module) noexcept {
            auto *const layout = module.getLayout();
            slang::TypeLayoutReflection *frame{}, *material{}, *static_word{}, *visual{};
            if (layout != nullptr) {
                for (u32 index = 0u; index < layout->getParameterCount(); ++index) {
                    auto *const param = layout->getParameterByIndex(index);
                    const std::string_view name = param->getName();
                    if (name == "g_slabFrame") {
                        frame = param->getTypeLayout()->getElementTypeLayout();
                    } else if (name == "g_slabMaterial") {
                        material = param->getTypeLayout()->getElementTypeLayout();
                    } else if (name == "g_staticCells") {
                        static_word = param->getTypeLayout()->getElementTypeLayout();
                    } else if (name == "g_terrain_visuals") {
                        visual = param->getTypeLayout()->getElementTypeLayout();
                    }
                }
            }

            constexpr auto uniform = SLANG_PARAMETER_CATEGORY_UNIFORM;
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, frame != nullptr and
                                  frame->getSize(uniform) == sizeof(SlabFrame) and
                                  material != nullptr and
                                  material->getSize(uniform) == sizeof(SlabMaterialFrame) and
                                  static_word != nullptr and
                                  static_word->getStride(uniform) == sizeof(u32) and
                                  visual != nullptr and
                                  visual->getStride(uniform) == sizeof(GridTerrainVisual)
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));

            const auto validate_fields = [](slang::TypeLayoutReflection &block, const auto &fields) -> std::error_code {
                for (const auto &[name, offset]: fields) {
                    const auto index = block.findFieldIndexByName(name);
                    PPR_RETURN_ERROR_ON_FAIL(
                        GridPass, index >= 0 and std::cmp_less(index, block.getFieldCount())
                                      ? std::error_code{}
                                      : std::make_error_code(std::errc::invalid_argument));

                    auto *const field = block.getFieldByIndex(static_cast<u32>(index));
                    PPR_RETURN_ERROR_ON_FAIL(
                        GridPass, field->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM) == offset
                                      ? std::error_code{}
                                      : std::make_error_code(std::errc::invalid_argument));
                }

                return {};
            };

            constexpr std::array frame_fields{
                std::pair{"viewProjection", PPR_OFFSETOF(SlabFrame, m_view_projection)},
                std::pair{"eye", PPR_OFFSETOF(SlabFrame, m_eye)},
                std::pair{"h", PPR_OFFSETOF(SlabFrame, m_cell_size_m)},
                std::pair{"T", PPR_OFFSETOF(SlabFrame, m_thickness_m)},
                std::pair{"E", PPR_OFFSETOF(SlabFrame, m_extent)},
                std::pair{"boundaryMaterialId", PPR_OFFSETOF(SlabFrame, m_boundary_material_id)},
                std::pair{"flags", PPR_OFFSETOF(SlabFrame, m_flags)},
                std::pair{"cameraSpotRaster", PPR_OFFSETOF(SlabFrame, m_camera_spot_raster)}};
            constexpr std::array material_fields{
                std::pair{"cameraForward", PPR_OFFSETOF(SlabMaterialFrame, m_camera_forward)},
                std::pair{"gradientScaleX", PPR_OFFSETOF(SlabMaterialFrame, m_gradient_scale_x)},
                std::pair{"ambientIrradiance", PPR_OFFSETOF(SlabMaterialFrame, m_ambient_irradiance)},
                std::pair{"gradientScaleY", PPR_OFFSETOF(SlabMaterialFrame, m_gradient_scale_y)},
                std::pair{"backdropViewport", PPR_OFFSETOF(SlabMaterialFrame, m_backdrop_viewport)},
                std::pair{"tuning", PPR_OFFSETOF(SlabMaterialFrame, m_tuning)}};
            PPR_RETURN_ERROR_ON_FAIL(GridPass, validate_fields(*frame, frame_fields));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, validate_fields(*material, material_fields));

            PPR_RETURN_ERROR_ON_FAIL(
                GridPass,
                frame->getFieldByIndex(0u)->getTypeLayout()->getMatrixLayoutMode() == SLANG_MATRIX_LAYOUT_ROW_MAJOR
                    ? std::error_code{}
                    : std::make_error_code(std::errc::invalid_argument));
            return {};
        }
    }

    std::error_code GridPass::ensureSlabPipeline_(
        rhi::IDevice &device, const RenderPipelineSignature &signature, const bool apron) {
        const bool same_signature = m_slab_signature == signature;
        if (same_signature and (not apron or m_slab_apron_pipelines.front())) {
            return {};
        }

        const auto formats = signature.colorFormats();
        const bool scene_motion = signature.hasSceneMotion();
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            (formats.size() == 1u or scene_motion) and signature.m_depth_stencil_format == rhi::Format::D32Float
                ? std::error_code{}
                : std::make_error_code(std::errc::invalid_argument));

        auto &selected_program = scene_motion ? m_slab_motion_program : m_slab_program;
        if (not selected_program) {
            shader::SharedModule module{};
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, m_shader_service->loadModuleFromFile(
                              m_content_dir / "shaders" / "grid_slab.slang", "grid_slab", module.writeRef()));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, validateSlabLayout(*module.get()));

            shader::ComPtr<slang::IEntryPoint> vertex, fragment;
            PPR_RETURN_ERROR_ON_FAIL(GridPass, module->findEntryPointByName("vertexSlab", vertex.writeRef()));
            const char *const fragment_name = scene_motion ? "fragmentSlabMotion" : "fragmentSlab";
            PPR_RETURN_ERROR_ON_FAIL(GridPass, module->findEntryPointByName(fragment_name, fragment.writeRef()));

            slang::IComponentType *entry_points[]{vertex.get(), fragment.get()};
            rhi::ShaderProgramDesc desc{};
            desc.linkingStyle = rhi::LinkingStyle::SingleProgram;
            desc.slangGlobalScope = module.get();
            desc.slangEntryPoints = entry_points;
            desc.slangEntryPointCount = std::size(entry_points);
            shader::Diagnose diagnostics;
            rhi::ComPtr<rhi::IShaderProgram> program{};
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, device.createShaderProgram(desc, program.writeRef(), diagnostics.writeRef()));

            if (not m_slab_contours) {
                const auto words = math::contourWords();
                const rhi::BufferDesc contours{
                    .size = words.size_bytes(),
                    .elementSize = sizeof(u32),
                    .memoryType = rhi::MemoryType::DeviceLocal,
                    .usage = rhi::BufferUsage::ShaderResource,
                    .defaultState = rhi::ResourceState::ShaderResource,
                    .label = "slab contour words"};
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass,
                    rhi::countFrameResource(device.createBuffer(contours, words.data(), m_slab_contours.writeRef())));
            }

            selected_program = std::move(program);
        }

        constexpr rhi::InputElementDesc elements[]{
            {"TEXCOORD", 0u, rhi::Format::RG32Uint, PPR_OFFSETOF(SlabVertex, m_local), 0u},
            {"TEXCOORD", 1u, rhi::Format::RG32Float, PPR_OFFSETOF(SlabVertex, m_nx), 0u},
            {"TEXCOORD", 2u, rhi::Format::RG32Uint, PPR_OFFSETOF(SlabInstance, m_origin), 1u}};
        using VertexStream = std::remove_cvref_t<decltype(*rhi::InputLayoutDesc{}.vertexStreams)>;
        using InputRate = decltype(VertexStream::slotClass);
        constexpr VertexStream streams[]{
            {sizeof(SlabVertex), InputRate::PerVertex, 0u}, {sizeof(SlabInstance), InputRate::PerInstance, 1u}};
        rhi::InputLayoutDesc input{};
        input.inputElements = elements;
        input.inputElementCount = std::size(elements);
        input.vertexStreams = streams;
        input.vertexStreamCount = std::size(streams);
        rhi::ComPtr<rhi::IInputLayout> layout{};
        PPR_RETURN_ERROR_ON_FAIL(GridPass, device.createInputLayout(input, layout.writeRef()));

        std::array<rhi::ColorTargetDesc, 2u> targets{};
        auto &color = targets[0];
        color.format = formats.front();
        if (scene_motion) {
            targets[1].format = formats[1];
        }

        rhi::RenderPipelineDesc desc{};
        desc.program = selected_program;
        desc.inputLayout = layout;
        desc.primitiveTopology = rhi::PrimitiveTopology::TriangleList;
        desc.targets = targets.data();
        desc.targetCount = static_cast<u32>(formats.size());
        desc.multisample.sampleCount = static_cast<u32>(signature.m_sample_count);
        desc.multisample.sampleQuality = signature.m_sample_quality;
        desc.depthStencil.format = rhi::Format::D32Float;
        desc.depthStencil.depthTestEnable = true;
        desc.depthStencil.depthWriteEnable = true;
        desc.depthStencil.depthFunc = rhi::ComparisonFunc::Less;
        desc.rasterizer.frontFace = decltype(desc.rasterizer.frontFace)::Clockwise;
        desc.rasterizer.cullMode = rhi::CullMode::Back;

        desc.label = "grid slab";
        rhi::ComPtr<rhi::IRenderPipeline> canonical{};
        if (not same_signature) {
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, rhi::countFrameResource(device.createRenderPipeline(desc, canonical.writeRef())));
        }

        decltype(m_slab_apron_pipelines) blended{};
        if (apron) {
            color.enableBlend = true;
            color.color = {rhi::BlendFactor::One, rhi::BlendFactor::InvSrcAlpha, rhi::BlendOp::Add};

            // Same order as the shader's full opaque, preserve, and optical
            // passes. A partial composite retains the live destination tag.
            constexpr std::array alpha_states{
                rhi::AspectBlendDesc{rhi::BlendFactor::One, rhi::BlendFactor::Zero, rhi::BlendOp::Add},
                rhi::AspectBlendDesc{rhi::BlendFactor::Zero, rhi::BlendFactor::One, rhi::BlendOp::Add},
                rhi::AspectBlendDesc{rhi::BlendFactor::Zero, rhi::BlendFactor::One, rhi::BlendOp::Add}};
            constexpr std::array labels{"grid slab apron", "grid slab apron preserve", "grid slab apron optical"};
            for (std::size_t index = 0u; index < blended.size(); ++index) {
                color.alpha = alpha_states[index];
                if (scene_motion and index != 0u) {
                    targets[1].writeMask = rhi::RenderTargetWriteMask::Alpha;
                }

                desc.label = labels[index];
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, rhi::countFrameResource(device.createRenderPipeline(desc, blended[index].writeRef())));
            }
        }

        if (not same_signature) {
            if (m_slab_pipeline) {
                m_deferred_releases.defer(
                    m_last_submitted_value, [old = m_slab_pipeline, old_aprons = m_slab_apron_pipelines]() mutable {
                        old.setNull();
                        old_aprons = {};
                    });
            }

            m_slab_pipeline = std::move(canonical);
            m_slab_signature = signature;
        }

        m_slab_apron_pipelines = std::move(blended);
        return {};
    }

    std::error_code GridPass::renderSlab_(
        const DrawContext &context, const bool hable_eligibility, const bool bicubic_hrc_probes) {
        auto &slab = *m_world.m_slab;
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            slab.m_draw_prepared ? std::error_code{} : std::make_error_code(std::errc::operation_not_permitted));
        slab.m_draw_prepared = false;
        if (not slab.m_draw_slot) {
            return {};
        }

        const hal::ProfileScope scope{"GridPass.SlabDraw"};
        auto &slot = slab.m_args_slots[*slab.m_draw_slot];
        auto *const static_cells = m_world.m_terrain_cells.get();
        auto *const palette = m_world.m_terrain_palette.get();
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, static_cells != nullptr and
                              palette != nullptr and
                              slab.m_instances and
                              slab.m_template_vertices and
                              slot.m_buffer and
                              static_cells->getDesc().elementSize == sizeof(u32) and
                              palette->getDesc().elementSize == sizeof(GridTerrainVisual) and
                              slab.m_instances->getDesc().elementSize == sizeof(SlabInstance) and
                              slab.m_template_vertices->getDesc().elementSize == sizeof(SlabVertex) and
                              slot.m_buffer->getDesc().elementSize == sizeof(rhi::IndirectDrawArguments)
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));

        // Preparation appends separate rear and front ranges after the canonical prefix.
        const auto first_apron = std::ranges::partition_point(
            slot.m_args, [](const auto &record) { return record.startVertexLocation < kSlabApronStart; });
        const auto first_front = std::partition_point(first_apron, slot.m_args.end(), [](const auto &record) {
            return record.startVertexLocation < kSlabFrontApronStart;
        });
        const std::size_t canonical_size = static_cast<std::size_t>(first_apron - slot.m_args.begin());
        const u32 canonical_count = safe_narrowing(canonical_size);
        const u32 rear_count = safe_narrowing(first_front - first_apron);
        const u32 front_count = safe_narrowing(slot.m_args.end() - first_front);
        const u32 apron_count = rear_count + front_count;
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, ensureSlabPipeline_(context.m_device, context.m_render_pipeline_key, apron_count != 0u));

        const bool current_ch = m_world.m_lighting and m_world.m_lighting->currentFineCHAvailable();
        const bool fixture_ch = not current_ch and m_test_fine_ch != nullptr;
        SlabFrame frame{};
        const auto &vp = m_camera_view.m_jittered_view_projection;
        for (u32 row = 0u; row < 4u; ++row) {
            for (u32 column = 0u; column < 4u; ++column) {
                frame.m_view_projection[row][column] = vp[row][column];
            }
        }

        frame.m_eye[0] = m_camera_view.m_origin.x;
        frame.m_eye[1] = m_camera_view.m_origin.y;
        frame.m_eye[2] = m_camera_view.m_origin.z;
        frame.m_cell_size_m = slab.m_cell_size_m;
        frame.m_thickness_m = slab.m_thickness_m;
        frame.m_extent = m_world.m_world_edge;
        frame.m_boundary_material_id = slab.m_boundary_material_id;
        frame.m_flags = (current_ch or fixture_ch) ? kSlabHasFineCH : 0u;
        frame.m_flags |= m_background_ready ? kSlabHasBackdrop : 0u;
        frame.m_flags |= m_world.m_terrain_visuals.empty() ? 0u : kSlabHasPalette;
        frame.m_flags |= m_camera_view.m_camera_mode == ECameraProjection::orthographic ? kSlabOrtho : 0u;
        frame.m_flags |= hable_eligibility ? kSlabHableEligibility : 0u;
        frame.m_flags |= m_camera_spot_inverse_width > 0.0f ? kSlabCameraSpotlight : 0u;
        frame.m_flags |= bicubic_hrc_probes ? kSlabBicubicHrcProbes : 0u;
        const auto &signature = static_cast<const RenderPipelineSignature &>(context.m_render_pipeline_key);
        frame.m_flags |= signature.m_sample_count != SampleCount::x1 ? kSlabMultisampled : 0u;

        frame.m_camera_spot_raster[0] = context.m_viewport.originX + m_camera_spot_center_raster.x;
        frame.m_camera_spot_raster[1] = context.m_viewport.originY + m_camera_spot_center_raster.y;
        frame.m_camera_spot_raster[2] = m_camera_spot_inverse_width;

        const SlabMaterialFrame material{
            .m_camera_forward = {m_camera_view.m_forward.x, m_camera_view.m_forward.y, m_camera_view.m_forward.z},
            .m_gradient_scale_x = m_material_gradient_scale.x,
            .m_ambient_irradiance = {m_ambient_irradiance.x, m_ambient_irradiance.y, m_ambient_irradiance.z},
            .m_gradient_scale_y = m_material_gradient_scale.y,
            .m_backdrop_viewport =
                {m_background_viewport.originX, m_background_viewport.originY, m_background_viewport.extentX,
                    m_background_viewport.extentY},
            .m_tuning = m_render_tuning};

        const auto bind_draw = [&](rhi::IRenderPipeline &pipeline, const u32 apron_pass) -> std::error_code {
            rhi::ComPtr<rhi::IShaderObject> root{};
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, rhi::countFrameResource(
                              context.m_device.createRootShaderObject(pipeline.getProgram(), root.writeRef())));
            rhi::ShaderCursor cursor{root.get()}, constants{}, material_constants{};
            PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_slabFrame"].getDereferenced(constants));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_slabMaterial"].getDereferenced(material_constants));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, constants.setData(&frame, sizeof(frame)));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, material_constants.setData(&material, sizeof(material)));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_slabApronPass"].setData(&apron_pass, sizeof(apron_pass)));

            const auto bind_buffer = [&](const char *name, rhi::IBuffer *const buffer) -> std::error_code {
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, buffer != nullptr ? std::error_code{} : std::make_error_code(std::errc::not_connected));
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass,
                    cursor[name].setBinding(rhi::Binding(buffer, rhi::BufferRange{0u, buffer->getDesc().size})));
                return {};
            };

            PPR_RETURN_ERROR_ON_FAIL(GridPass, bind_buffer("g_staticCells", static_cells));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, bind_buffer("g_slabContours", m_slab_contours.get()));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, bind_buffer("g_terrain_visuals", palette));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, bind_buffer("g_source_materials", m_world.m_source_materials.get()));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, bind_buffer("g_thermal_lut", m_thermal_lut.get()));
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, bind_buffer("g_textures", m_world.m_texture_inventory->m_cache->descriptorBuffer()));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_sampler"].setDescriptorHandle(m_terrain_sampler_handle));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_brdf_lut"].setBinding(rhi::Binding(m_brdf_lut_view)));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_brdf_sampler"].setBinding(rhi::Binding(m_brdf_sampler)));

            if (current_ch) {
                PPR_RETURN_ERROR_ON_FAIL(GridPass, m_world.m_lighting->bindFineCH(cursor));
            } else {
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, lighting::bindDisplayCH(
                                  cursor, fixture_ch ? m_test_fine_ch_dc.get() : m_lighting_fallback_dc.get(),
                                  fixture_ch ? m_test_fine_ch.get() : m_lighting_fallback_ac.get()));
            }

            const auto &backdrop = m_background_ready ? m_background_slots[m_background_cursor].m_view
                                                      : m_terrain_fallback_view;
            PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_backdrop"].setBinding(rhi::Binding(backdrop)));

            context.m_pass.bindPipeline(&pipeline, root);
            return {};
        };

        PPR_RETURN_ERROR_ON_FAIL(GridPass, bind_draw(*m_slab_pipeline, 0u));
        context.m_pass.setRenderState(
            {.viewports = {context.m_viewport},
                .viewportCount = 1u,
                .scissorRects = {context.m_scissor},
                .scissorRectCount = 1u,
                .vertexBuffers = {{slab.m_template_vertices.get(), 0u}, {slab.m_instances.get(), 0u}},
                .vertexBufferCount = 2u,
                .indexBuffer = {}});

        u32 draw_commands = 0u;
        const auto draw_records = [&](u32 count, u64 offset) {
            while (count != 0u) {
                const u32 batch = std::min(count, m_slab_indirect_draw_limit);
                context.m_pass.drawIndirect(batch, rhi::BufferOffsetPair{slot.m_buffer, offset});

                offset += u64{batch} * sizeof(rhi::IndirectDrawArguments);
                count -= batch;
                ++draw_commands;
            }
        };

        draw_records(canonical_count, 0u);

        const u32 apron_draws = apron_count == 0u
                                    ? 0u
                                    : (hable_eligibility ? safe_narrowing(m_slab_apron_pipelines.size()) : 1u);
        u64 apron_offset = canonical_size * sizeof(rhi::IndirectDrawArguments);

        // Finish the rear's color and depth before any partial front hit can
        // block it. This includes rear samples that mix optical materials.
        for (const u32 count: {rear_count, front_count}) {
            if (count == 0u) {
                continue;
            }

            for (u32 index = 0u; index < apron_draws; ++index) {
                // Standalone rendering draws the whole apron and stores opacity.
                const u32 apron_pass = hable_eligibility ? index + 1u : 0u;
                PPR_RETURN_ERROR_ON_FAIL(GridPass, bind_draw(*m_slab_apron_pipelines[index], apron_pass));
                draw_records(count, apron_offset);
            }

            apron_offset += count * sizeof(rhi::IndirectDrawArguments);
        }

        m_draw_commands += draw_commands;
        m_slab_work.m_indirect_records = canonical_count + u64{apron_count} * apron_draws;
        for (const auto &record: slot.m_args) {
            const u32 draws = record.startVertexLocation >= kSlabApronStart ? apron_draws : 1u;
            m_slab_work.m_triangles += u64{record.vertexCountPerInstance} * record.instanceCount / 3u * draws;
        }

        slab.m_args_read = true;
        return {};
    }
}
