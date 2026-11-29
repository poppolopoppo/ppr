#pragma once

namespace pP::tests {
    // ------------------------------------------------------------------
    // explicit RGBA mip fixture storage
    // ------------------------------------------------------------------

    [[nodiscard]] static image::ImageAsset makeRgbaMipFixture(
        const u32 width, const u32 height, const image::ENativeImageFormat format,
        const std::span<const std::span<const std::byte>> levels) {
        PPR_TEST_ASSERT(
            format == image::ENativeImageFormat::rgba8_linear or format == image::ENativeImageFormat::rgba8_srgb);
        PPR_TEST_ASSERT(width != 0u and height != 0u and not levels.empty());
        PPR_TEST_ASSERT(levels.size() <= static_cast<std::size_t>(std::bit_width((std::max) (width, height))));

        std::size_t total = 0u;
        for (const auto level: levels) {
            total += level.size();
        }

        auto owned = mem::UniqueBuffer::allocate(total);
        PPR_TEST_ASSERT(not owned.materialize());
        const auto target = owned.getMutableData();
        PPR_TEST_ASSERT(target.has_value());

        image::ImageAsset result;
        result.m_width = width;
        result.m_height = height;
        result.m_format = format;
        result.m_is_srgb = image::isSrgb(format);
        result.m_mip_count = static_cast<u32>(levels.size());

        std::size_t offset = 0u;
        for (u32 index = 0u; index < result.m_mip_count; ++index) {
            const auto level = levels[index];
            const auto row = image::rowPitchFor(image::mipExtentAt(width, index), image::EBlockTag::none);
            const auto slice = row * image::mipExtentAt(height, index);
            PPR_TEST_ASSERT(level.size() == slice);

            std::memcpy(target->data() + offset, level.data(), level.size());
            result.m_subresources.push_back({.m_row_pitch = row, .m_slice_pitch = slice});
            offset += level.size();
        }

        PPR_TEST_ASSERT(not owned.moveToShared(&result.m_storage));
        offset = 0u;
        for (auto &sub: result.m_subresources) {
            const auto size = static_cast<std::size_t>(sub.m_slice_pitch);
            sub.m_view = result.m_storage.subspan(offset, size);
            offset += size;
        }

        return result;
    }

    [[nodiscard, maybe_unused]] static image::ImageAsset makeConstantRgbaMipFixture(
        const u32 width, const u32 height, const std::array<std::byte, 4u> &pixel, const u32 count) {
        std::vector<std::byte> bytes(static_cast<std::size_t>(width) * height * 4u);
        for (std::size_t offset = 0u; offset < bytes.size(); offset += pixel.size()) {
            std::memcpy(bytes.data() + offset, pixel.data(), pixel.size());
        }

        std::vector<std::span<const std::byte>> levels;
        levels.reserve(count);
        for (u32 level = 0u; level < count; ++level) {
            const auto w = image::mipExtentAt(width, level);
            const auto h = image::mipExtentAt(height, level);
            levels.emplace_back(bytes.data(), static_cast<std::size_t>(w) * h * 4u);
        }

        return makeRgbaMipFixture(width, height, image::ENativeImageFormat::rgba8_linear, levels);
    }
}
