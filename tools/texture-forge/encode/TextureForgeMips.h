#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace forge {
    // ------------------------------------------------------------------
    // Offline mip levels
    // ------------------------------------------------------------------

    enum class Role {
        colour,
        normal,
        surface
    };

    /// Complete, tight RGBA8 levels from the uncompressed base through 1x1.
    /// Normal levels contain octahedral R/G with B/A zero.
    [[nodiscard]] std::vector<std::vector<std::uint8_t>> generateMipLevels(
        const std::uint8_t *base, int width, int height, Role role);

    namespace detail {
        // ------------------------------------------------------------------
        // Normal filtering before octahedral quantisation
        // ------------------------------------------------------------------

        using Normal = std::array<double, 3>;

        [[nodiscard]] std::vector<Normal> filterNormals(
            std::span<const Normal> base, int width, int height, int target_width, int target_height);
    }
}
