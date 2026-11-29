module;
export module engine.image:mips;

import :types;
import engine.core;
import std;

export namespace pP::image {
    // ------------------------------------------------------------------
    // mip geometry and owned layout
    // ------------------------------------------------------------------

    /// Halved logical extent, floored at one pixel.
    [[nodiscard]] constexpr u32 mipExtentAt(const u32 base, const u32 level) noexcept {
        if (level >= std::numeric_limits<u32>::digits) {
            return 1u;
        }

        const u32 extent = base >> level;
        return extent > 0u ? extent : 1u;
    }

    /// Validate an owned, tightly packed RGBA8 or block chain. Partial chains are legal.
    [[nodiscard]] std::error_code validateMipChain(const ImageAsset &asset);
}
