module;

#include "pP/Macros.h"
#include "Colony.Elements.h"

module game.colony.digtool;

import engine.core;
import engine.sim;
import game.colony.content;

import std;

namespace pP::colony {
    PPR_DEFINE_LOG_CATEGORY(ColonyDig, info, none)

    // ------------------------------------------------------------------
    // helpers
    // ------------------------------------------------------------------

    namespace {
        [[nodiscard]] bool chunkListed(const Array<sim::ChunkPos> &touched, const sim::ChunkPos pos) noexcept {
            for (const sim::ChunkPos listed: touched) {
                if (listed == pos) {
                    return true;
                }
            }
            return false;
        }

        [[nodiscard]] std::error_code validateDigRect(const DigRect &rect, const u32 world_edge) noexcept {
            const bool bad_edge = rect.m_width == 0u or
                                  rect.m_height == 0u or
                                  rect.m_width > kMaxDigEdge or
                                  rect.m_height > kMaxDigEdge;
            if (bad_edge) {
                return std::make_error_code(std::errc::invalid_argument);
            }

            const u64 area = static_cast<u64>(rect.m_width) * rect.m_height;
            if (area > kMaxDigCells) {
                return std::make_error_code(std::errc::invalid_argument);
            }

            const u64 far_x = static_cast<u64>(rect.m_min.m_x) + rect.m_width;
            const u64 far_y = static_cast<u64>(rect.m_min.m_y) + rect.m_height;
            if (far_x > world_edge or far_y > world_edge) {
                return std::make_error_code(std::errc::invalid_argument);
            }
            return {};
        }

        struct DigTarget {
            u32 m_x{};
            u32 m_y{};
            sim::Cell m_cell{};
        };
    }

    // ------------------------------------------------------------------
    // dig cells
    // ------------------------------------------------------------------

    Expected<u32> planDigCells(
        const sim::ChunkGrid &grid, const DigRect &rect, const ContentCatalog *const catalog,
        const std23::function_ref<void(sim::GlobalCellPos, sim::Cell, sim::Cell)> write) {
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyDig, validateDigRect(rect, grid.edge()));

        Array<DigTarget> targets{};
        for (u32 row = 0u; row < rect.m_height; ++row) {
            for (u32 col = 0u; col < rect.m_width; ++col) {
                const u32 x = rect.m_min.m_x + col;
                const u32 y = rect.m_min.m_y + row;
                const auto current = grid.getCell({x, y});
                PPR_ASSERT(current.has_value());
                if (current->m_element == kElementVacuum) {
                    // Already vacuum: no write (so `setCell`'s dirty contract
                    // is never charged), no budget, no touched chunk.
                    continue;
                }
                if (catalog != nullptr) {
                    const auto *const material = catalog->findMaterial(current->m_element);
                    if (material == nullptr or
                        material->m_representation != EMaterialRepresentation::terrain or
                        material->m_phase != EMaterialPhase::solid) {
                        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyDig, std::errc::invalid_argument);
                    }
                    if (not material->m_diggable.value_or(false)) {
                        continue;
                    }
                }
                if (targets.size() >= kMaxDigCells) {
                    PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyDig, std::errc::invalid_argument);
                }
                targets.push_back({x, y, *current});
            }
        }

        for (const DigTarget target: targets) {
            write({target.m_x, target.m_y}, target.m_cell, {kElementVacuum, target.m_cell.m_temperature});
        }

        return static_cast<u32>(targets.size());
    }

    Expected<DigResult> digCells(sim::ChunkGrid &grid, const DigRect &rect, const ContentCatalog *const catalog) {
        DigResult result{};
        const auto write = [&](const sim::GlobalCellPos pos, const sim::Cell, const sim::Cell replacement) {
            const auto set_error = grid.setCell(pos, replacement);
            PPR_ASSERT(not set_error);

            const auto chunk = sim::chunkOf(pos);
            if (not chunkListed(result.m_touched, chunk)) {
                result.m_touched.push_back(chunk);
            }
        };
        const auto dug = planDigCells(grid, rect, catalog, write);
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyDig, dug);

        result.m_dug = *dug;
        return result;
    }
}
