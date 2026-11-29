module;
#include "pP/UnitTest.h"

module engine.tests.asset;

import engine.core;
import engine.image;
import std;

#include "pP/TestImageDdsFixture.h"

namespace pP::tests::detail::EmbeddedImage {
    // ------------------------------------------------------------------
    // canonical layout and independent ownership
    // ------------------------------------------------------------------

    using Format = image::ENativeImageFormat;

    PPR_UNIT_TEST (copies_full_chain_into_tight_owned_views) {
        for (const u32 width: {4u, 12u}) {
            const auto bytes = makeDdsFixture(width, 4u, 83u);
            const mem::SharedBufferView file{bytes.data(), bytes.size()};
            const auto info = image::inspectEmbeddedChain(file, Format::bc5_linear, {});
            PPR_TEST_ASSERT(info.has_value());
            PPR_TEST_ASSERT(info->m_width == width and info->m_height == 4u);
            PPR_TEST_ASSERT(info->m_format == Format::bc5_linear and info->m_tag == image::EBlockTag::bc5);
            PPR_TEST_ASSERT(info->m_payload_offset == 148u);
            PPR_TEST_ASSERT(info->m_mip_count == (width == 4u ? 3u : 4u));
            PPR_TEST_ASSERT(info->m_payload_bytes == (width == 4u ? 48u : 112u));

            const auto decoded = image::decodeEmbeddedChain(file, *info, *context::background());
            PPR_TEST_ASSERT(decoded.has_value());
            PPR_TEST_ASSERT(decoded->m_storage.isOwned() and decoded->m_subresources.size() == info->m_mip_count);
            const auto storage = decoded->m_storage.getBufferData();
            PPR_TEST_ASSERT(storage.data() != file.data() + 148u);
            PPR_TEST_ASSERT(std::ranges::equal(storage, file.subspan(148u)));

            u64 offset = 0u;
            for (u32 level = 0u; level < info->m_mip_count; ++level) {
                const u64 pitch = width == 4u ? 16u : level == 0u ? 48u : level == 1u ? 32u : 16u;
                const auto &sub = decoded->m_subresources[level];
                PPR_TEST_ASSERT(sub.m_row_pitch == pitch and sub.m_slice_pitch == pitch);
                PPR_TEST_ASSERT(sub.m_view.getBufferData().data() == storage.data() + offset);
                PPR_TEST_ASSERT(sub.m_view.getBufferData().size() == pitch);
                offset += pitch;
            }
        }
    };

    PPR_UNIT_TEST (concurrent_copies_preserve_the_payload) {
        const auto bytes = makeDdsFixture(256u, 128u);
        const mem::SharedBufferView file{bytes.data(), bytes.size()};
        const auto info = image::inspectEmbeddedChain(file, Format::bc7_srgb, {});
        PPR_TEST_ASSERT(info.has_value());

        std::atomic<u32> mismatches{};
        std::array<std::jthread, 4u> workers;
        for (auto &worker: workers) {
            worker = std::jthread{[&] {
                for (u32 attempt = 0u; attempt < 16u; ++attempt) {
                    const auto decoded = image::decodeEmbeddedChain(file, *info, *context::background());
                    if (not decoded or not std::ranges::equal(decoded->m_storage.getBufferData(), file.subspan(148u))) {
                        ++mismatches;
                    }
                }
            }};
        }

        for (auto &worker: workers) {
            worker.join();
        }
        PPR_TEST_ASSERT(mismatches.load() == 0u);
    };

    // ------------------------------------------------------------------
    // malformed and unsupported containers
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (rejects_short_truncated_and_overlong_chains) {
        auto bytes = makeDdsFixture(8u, 8u);
        for (const std::size_t length: {127u, 128u, 147u}) {
            const auto result = image::inspectEmbeddedChain({bytes.data(), length}, Format::bc7_srgb, {});
            PPR_TEST_ASSERT(not result and result.error() == std::errc::invalid_argument);
        }

        const auto inspect = [&] {
            return image::inspectEmbeddedChain({bytes.data(), bytes.size()}, Format::bc7_srgb, {});
        };
        bytes.push_back(std::byte{});
        PPR_TEST_ASSERT(inspect().error() == std::errc::invalid_argument);
        bytes.resize(bytes.size() - 2u);
        PPR_TEST_ASSERT(inspect().error() == std::errc::invalid_argument);

        bytes = makeDdsFixture(8u, 8u);
        bytes.resize(bytes.size() - 16u);
        setDdsFixtureWord(bytes, 28u, 3u);
        PPR_TEST_ASSERT(inspect().error() == std::errc::invalid_argument);
    };

    PPR_UNIT_TEST (rejects_invalid_header_fields_and_wrong_role_format) {
        for (const std::size_t offset: {8u, 12u, 16u, 20u, 24u, 28u, 32u, 80u, 108u, 144u}) {
            auto bytes = makeDdsFixture(4u, 4u);
            setDdsFixtureWord(bytes, offset, 42u);
            const auto result = image::inspectEmbeddedChain({bytes.data(), bytes.size()}, Format::bc7_srgb, {});
            PPR_TEST_ASSERT(not result and result.error() == std::errc::invalid_argument);
        }

        for (const std::size_t offset: {132u, 140u, 136u, 128u}) {
            auto bytes = makeDdsFixture(4u, 4u);
            setDdsFixtureWord(bytes, offset, offset == 136u or offset == 132u ? 4u : 2u);
            const auto result = image::inspectEmbeddedChain({bytes.data(), bytes.size()}, Format::bc7_srgb, {});
            PPR_TEST_ASSERT(not result and result.error() == std::errc::function_not_supported);
        }

        const auto linear = makeDdsFixture(4u, 4u, 98u);
        const mem::SharedBufferView file{linear.data(), linear.size()};
        PPR_TEST_ASSERT(image::inspectEmbeddedChain(file, Format::bc7_linear, {}).has_value());
        const auto mismatch = image::inspectEmbeddedChain(file, Format::bc7_srgb, {});
        PPR_TEST_ASSERT(not mismatch and mismatch.error() == std::errc::invalid_argument);
    };
}

namespace pP::tests {
    // ------------------------------------------------------------------
    // embedded-chain suite registration
    // ------------------------------------------------------------------

    const UnitTest &imageEmbeddedTests() noexcept {
        static const UnitTest embedded = UnitTest::Named("embedded") / [](UnitTest::IRun &_) -> void {
            _.recurse(
                {detail::EmbeddedImage::copies_full_chain_into_tight_owned_views,
                    detail::EmbeddedImage::concurrent_copies_preserve_the_payload,
                    detail::EmbeddedImage::rejects_short_truncated_and_overlong_chains,
                    detail::EmbeddedImage::rejects_invalid_header_fields_and_wrong_role_format});
        };
        return embedded;
    }
}
