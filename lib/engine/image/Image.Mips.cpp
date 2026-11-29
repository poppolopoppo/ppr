module;
#include "pP/Macros.h"

module engine.image;

import :mips;
import :types;
import engine.core;
import std;

namespace pP::image {
    using pP::make_error_code;

    // ------------------------------------------------------------------
    // owned mip layout validation
    // ------------------------------------------------------------------

    std::error_code validateMipChainLayout(const ImageAsset &asset) {
        const auto tag = blockTagOf(asset.m_format);
        const bool rgba = asset.m_format == ENativeImageFormat::rgba8_linear or
                          asset.m_format == ENativeImageFormat::rgba8_srgb;
        if (asset.m_dimension != EImageDimension::image2d or
            (not rgba and tag == EBlockTag::none) or
            asset.m_tag != tag or
            asset.m_is_block != (tag != EBlockTag::none) or
            asset.m_block_w != blockWidthOf(tag) or
            asset.m_block_h != blockHeightOf(tag) or
            asset.m_bytes_per_block != bytesPerBlockOf(tag) or
            asset.m_width == 0u or
            asset.m_height == 0u or
            asset.m_mip_count == 0u or
            asset.m_mip_count > static_cast<u32>(std::bit_width((std::max) (asset.m_width, asset.m_height))) or
            asset.m_subresources.size() != asset.m_mip_count or
            not asset.m_storage.isOwned() or
            not asset.m_storage.isMaterialized()) {
            PPR_RETURN_ERROR_ON_FAIL(Image, errc::invalid_argument);
        }

        const auto storage = asset.m_storage.getBufferData();
        u64 offset = 0u;
        for (u32 level = 0u; level < asset.m_mip_count; ++level) {
            const auto width = mipExtentAt(asset.m_width, level);
            const auto height = mipExtentAt(asset.m_height, level);
            const auto row = rowPitchFor(width, tag);
            const u64 rows = (u64{height} + asset.m_block_h - 1u) / asset.m_block_h;
            if (row > (storage.size() - offset) / rows) {
                PPR_RETURN_ERROR_ON_FAIL(Image, errc::invalid_argument);
            }

            const auto slice = slicePitchFor(width, height, tag);
            const auto &sub = asset.m_subresources[level];
            const auto view = sub.m_view.getBufferData();
            if (sub.m_row_pitch != row or
                sub.m_slice_pitch != slice or
                view.size() != slice or
                view.data() != storage.data() + offset) {
                PPR_RETURN_ERROR_ON_FAIL(Image, errc::invalid_argument);
            }

            offset += slice;
        }

        PPR_RETURN_ERROR_ON_FAIL(
            Image, offset != storage.size() ? make_error_code(errc::invalid_argument) : std::error_code{});
        return {};
    }

    std::error_code validateMipChain(const ImageAsset &asset) {
        PPR_RETURN_ERROR_ON_FAIL(
            Image,
            asset.m_is_srgb == isSrgb(asset.m_format) ? std::error_code{} : make_error_code(errc::invalid_argument));
        PPR_RETURN_ERROR_ON_FAIL(Image, validateMipChainLayout(asset));
        return {};
    }
}
