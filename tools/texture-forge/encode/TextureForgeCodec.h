#pragma once

#include "TextureForgeMips.h"

namespace forge {
    // ------------------------------------------------------------------
    // Offline block encoding
    // ------------------------------------------------------------------

    /// Encode tightly packed RGBA8 input at validated base extents into a tight mip payload.
    [[nodiscard]] std::vector<std::uint8_t> compressMipChain(
        std::span<const std::uint8_t> base, int width, int height, Role role);
}
