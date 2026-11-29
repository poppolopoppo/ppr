module;
#include "pP/UnitTest.h"

module engine.tests.asset;

import engine.core;
import engine.image;
import std;

#include "pP/TestImageDdsFixture.h"
#include "pP/TestImageMipFixture.h"

namespace pP::tests::detail::ImageMips {
    // ------------------------------------------------------------------
    // layout geometry and storage validation
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (rectangular_logical_extents_and_tight_rgba_subviews) {
        PPR_TEST_ASSERT(image::mipExtentAt(12u, 0u) == 12u);
        PPR_TEST_ASSERT(image::mipExtentAt(12u, 1u) == 6u and image::mipExtentAt(12u, 2u) == 3u);
        PPR_TEST_ASSERT(image::mipExtentAt(12u, 3u) == 1u and image::mipExtentAt(12u, 32u) == 1u);

        constexpr std::array pixel{std::byte{17}, std::byte{38}, std::byte{57}, std::byte{255}};
        auto full = makeConstantRgbaMipFixture(12u, 4u, pixel, 4u);
        const auto partial = makeConstantRgbaMipFixture(12u, 4u, pixel, 2u);
        PPR_TEST_ASSERT(not image::validateMipChain(full) and not image::validateMipChain(partial));
        PPR_TEST_ASSERT(full.m_storage.getBufferData().size() == 256u);
        PPR_TEST_ASSERT(full.m_subresources.back().m_view.getBufferData()[1u] == pixel[1u]);

        full.m_mip_count = 0u;
        PPR_TEST_ASSERT(image::validateMipChain(full) == image::errc::invalid_argument);
    };

    PPR_UNIT_TEST (rejects_wrong_pitch_truncated_storage_and_format_mismatch) {
        const auto dds = makeDdsFixture(12u, 4u, 83u);
        const mem::SharedBufferView bytes{dds.data(), dds.size()};
        const auto info = image::inspectEmbeddedChain(bytes, image::ENativeImageFormat::bc5_linear, {});
        PPR_TEST_ASSERT(info.has_value());
        const auto original = image::decodeEmbeddedChain(bytes, *info, *context::background());
        PPR_TEST_ASSERT(original.has_value() and not image::validateMipChain(*original));

        auto invalid = *original;
        ++invalid.m_subresources[1u].m_row_pitch;
        PPR_TEST_ASSERT(image::validateMipChain(invalid) == image::errc::invalid_argument);

        invalid = *original;
        invalid.m_storage = mem::SharedBuffer::clone(original->m_storage.getBufferData().first(111u));
        PPR_TEST_ASSERT(image::validateMipChain(invalid) == image::errc::invalid_argument);

        invalid = *original;
        invalid.m_format = image::ENativeImageFormat::bc7_linear;
        PPR_TEST_ASSERT(image::validateMipChain(invalid) == image::errc::invalid_argument);
    };
}

namespace pP::tests {
    // ------------------------------------------------------------------
    // mip layout suite registration
    // ------------------------------------------------------------------

    const UnitTest &imageMipsTests() noexcept {
        static const UnitTest mips = UnitTest::Named("mips") / [](UnitTest::IRun &_) -> void {
            _.recurse(
                {detail::ImageMips::rectangular_logical_extents_and_tight_rgba_subviews,
                    detail::ImageMips::rejects_wrong_pitch_truncated_storage_and_format_mismatch});
        };
        return mips;
    }
}
