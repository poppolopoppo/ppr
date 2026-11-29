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

    /// Validate owned, tightly packed RGBA8 or block storage. Partial chains are legal.
    /// The format determines transfer; this check does not inspect the redundant sRGB flag.
    [[nodiscard]] std::error_code validateMipChainLayout(const ImageAsset &asset);

    /// Validate layout and agreement between the format and the sRGB flag.
    [[nodiscard]] std::error_code validateMipChain(const ImageAsset &asset);
}
