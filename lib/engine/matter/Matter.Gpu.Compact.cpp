module;
#include "pP/Macros.h"

module engine.matter;

import :gpu;
import :gpu.types;
import std;
import engine.core;

namespace pP::matter {
    // ------------------------------------------------------------------
    // terrain install admission and upload words
    // ------------------------------------------------------------------

    float terrainContactEpsilon(
        const float origin_x, const float origin_y, const u32 width, const u32 height) noexcept {
        const float scale = std::max(
            {1.0f, std::abs(origin_x) + static_cast<float>(width) + 1.0f,
                std::abs(origin_y) + static_cast<float>(height) + 1.0f});
        return 4.0f * (std::nextafter(scale, std::numeric_limits<float>::infinity()) - scale);
    }

    std::error_code packTerrain(const TerrainView terrain, Array<u32> &mask_words, Array<u32> &tile_words) {
        const u64 cells = static_cast<u64>(terrain.m_width) * terrain.m_height;
        const bool present = not terrain.m_masks.empty();
        const bool dimensions = present ? terrain.m_width != 0u and
                                              terrain.m_height != 0u and
                                              cells == terrain.m_masks.size() and
                                              cells <= std::numeric_limits<u32>::max()
                                        : terrain.m_width == 0u and terrain.m_height == 0u;
        const float epsilon = terrainContactEpsilon(
            terrain.m_origin_x, terrain.m_origin_y, terrain.m_width, terrain.m_height);
        const bool admitted = dimensions and
                              terrain.m_packed_tiles.empty() and
                              std::isfinite(terrain.m_origin_x) and
                              std::isfinite(terrain.m_origin_y) and
                              epsilon < 1.0f / 32.0f;
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, admitted ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

        PPR_ASSERT(epsilon < 1.0f / 32.0f);
        const u32 columns = (terrain.m_width + 7u) / 8u;
        const u64 tiles = static_cast<u64>(columns) * ((terrain.m_height + 7u) / 8u);
        Array<u32> masks(static_cast<std::size_t>((cells + 7u) / 8u), 0u);
        Array<u32> boundary_tiles(static_cast<std::size_t>((tiles + 31u) / 32u), 0u);

        for (u32 index = 0u; index < cells; ++index) {
            const u32 mask = terrain.m_masks[index];
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, mask <= 15u ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

            masks[index >> 3u] |= mask << (4u * (index & 7u));
            if (mask != 0u and mask != 15u) {
                const u32 x = index % terrain.m_width;
                const u32 y = index / terrain.m_width;
                const u32 tile = (y / 8u) * columns + x / 8u;
                boundary_tiles[tile >> 5u] |= 1u << (tile & 31u);
            }
        }

        mask_words = std::move(masks);
        tile_words = std::move(boundary_tiles);
        return {};
    }
}
