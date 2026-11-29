#include "TextureForgeMips.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string_view>
#include <utility>
#include <vector>

namespace {
    // ------------------------------------------------------------------
    // Logical levels and channel semantics
    // ------------------------------------------------------------------

    using forge::Role;
    using Pixel = std::array<std::uint8_t, 4>;

    std::vector<std::uint8_t> tile(const std::size_t pixels, const Pixel &value) {
        std::vector<std::uint8_t> base;
        base.reserve(pixels * 4);
        for (std::size_t index = 0; index < pixels; ++index) {
            base.insert(base.end(), value.begin(), value.end());
        }
        return base;
    }

    bool rectangularChain() {
        const auto base = tile(12 * 4, {51, 93, 129, 255});
        const auto levels = forge::generateMipLevels(base.data(), 12, 4, Role::surface);
        const std::array<std::size_t, 4> sizes{12 * 4 * 4, 6 * 2 * 4, 3 * 1 * 4, 1 * 1 * 4};

        if (levels.size() != sizes.size() or levels.front() != base) {
            return false;
        }
        for (std::size_t index = 0; index < sizes.size(); ++index) {
            if (levels[index].size() != sizes[index]) {
                return false;
            }
        }
        return true;
    }

    bool flatNormalsStayFlat() {
        const auto base = tile(12 * 4, {128, 128, 255, 191});
        const auto levels = forge::generateMipLevels(base.data(), 12, 4, Role::normal);
        return std::ranges::all_of(
            levels, [](const auto &level) { return level == tile(level.size() / 4, {128, 128, 0, 0}); });
    }

    bool filteredNormalsAreUnitLength() {
        using forge::detail::Normal;
        const std::array<Normal, 4> base{Normal{1, 0, 0}, Normal{0, 0, 1}, Normal{0, 1, 0}, Normal{0, 0, 1}};
        const auto levels = forge::detail::filterNormals(base, 4, 1, 2, 1);
        const double diagonal = std::sqrt(0.5);

        return levels.size() == 2 and
               std::abs(levels[0][0] - diagonal) < 1e-12 and
               std::abs(levels[0][2] - diagonal) < 1e-12 and
               std::abs(levels[1][1] - diagonal) < 1e-12 and
               std::abs(std::hypot(levels[1][0], levels[1][1], levels[1][2]) - 1.0) < 1e-12;
    }

    bool surfaceAlphaDoesNotChangeRgb() {
        auto zero = tile(12 * 4, {43, 71, 219, 0});
        auto opaque = zero;
        for (std::size_t pixel = 0; pixel < zero.size(); pixel += 4) {
            zero[pixel] = opaque[pixel] = static_cast<std::uint8_t>(pixel);
            opaque[pixel + 3] = 255;
        }

        const auto empty_mask = forge::generateMipLevels(zero.data(), 12, 4, Role::surface);
        const auto full_mask = forge::generateMipLevels(opaque.data(), 12, 4, Role::surface);
        for (std::size_t mip = 0; mip < empty_mask.size(); ++mip) {
            for (std::size_t pixel = 0; pixel < empty_mask[mip].size(); pixel += 4) {
                for (std::size_t channel = 0; channel < 3; ++channel) {
                    if (empty_mask[mip][pixel + channel] != full_mask[mip][pixel + channel]) {
                        return false;
                    }
                }
                if (empty_mask[mip][pixel + 3] != 0 or full_mask[mip][pixel + 3] != 255) {
                    return false;
                }
            }
        }
        return true;
    }

    bool transparentColourDoesNotBleed() {
        auto base = tile(4 * 4, {0, 0, 255, 0});
        for (std::size_t row = 0; row < 4; ++row) {
            base[row * 16] = 255;
            base[row * 16 + 2] = 0;
            base[row * 16 + 3] = 255;
        }

        const auto levels = forge::generateMipLevels(base.data(), 4, 4, Role::colour);
        if (levels.size() != 3 or levels.front() != base or levels.back() != tile(1, {255, 0, 0, 64})) {
            return false;
        }
        for (std::size_t mip = 1; mip < levels.size(); ++mip) {
            for (std::size_t pixel = 0; pixel < levels[mip].size(); pixel += 4) {
                if (levels[mip][pixel + 3] != 0 and levels[mip][pixel + 2] != 0) {
                    return false;
                }
            }
        }
        return true;
    }

    bool lowerLevelsUseTheBase() {
        auto base = tile(12 * 4, {0, 0, 0, 255});
        for (std::size_t pixel = 0; pixel < 8; pixel += 2) {
            base[pixel * 4] = 2;
        }

        // 8/48 rounds to zero, while recursively rounded intermediates give one.
        const auto levels = forge::generateMipLevels(base.data(), 12, 4, Role::surface);
        return levels.back() == tile(1, {0, 0, 0, 255});
    }

    bool fractionalAreaUsesExactWeights() {
        const std::array<std::uint8_t, 20> base{0, 3, 0, 0, 0, 3, 0, 0, 10, 3, 0, 100, 0, 3, 0, 0, 0, 3, 0, 0};
        const auto levels = forge::generateMipLevels(base.data(), 5, 1, Role::surface);
        const std::vector<std::uint8_t> expected{2, 3, 0, 20, 2, 3, 0, 20};
        return levels[1] == expected;
    }
}

int main() {
    const std::array<std::pair<std::string_view, bool (*)()>, 7> cases{{
        {"rectangular chain", rectangularChain},
        {"flat octahedral normals", flatNormalsStayFlat},
        {"unit filtered normals", filteredNormalsAreUnitLength},
        {"independent surface alpha", surfaceAlphaDoesNotChangeRgb},
        {"no transparent colour bleed", transparentColourDoesNotBleed},
        {"lower levels use the base", lowerLevelsUseTheBase},
        {"exact fractional areas", fractionalAreaUsesExactWeights},
    }};

    bool success = true;
    for (const auto &[name, test]: cases) {
        if (not test()) {
            std::cerr << "FAIL: " << name << '\n';
            success = false;
        }
    }
    if (success) {
        std::cout << cases.size() << " mip checks passed\n";
    }
    return success ? 0 : 1;
}
