#pragma once

namespace pP::tests {
    // ------------------------------------------------------------------
    // canonical DDS wire fixtures
    // ------------------------------------------------------------------

    static constexpr std::size_t kDdsFixtureHeaderBytes = 148u;

    static void setDdsFixtureWord(std::span<std::byte> bytes, const std::size_t offset, const u32 value) {
        for (u32 byte = 0u; byte < 4u; ++byte) {
            bytes[offset + byte] = static_cast<std::byte>((value >> (byte * 8u)) & 0xffu);
        }
    }

    [[nodiscard]] static std::vector<std::byte> makeDdsFixture(
        const u32 width, const u32 height, const u32 dxgi = 99u, const bool alternate = false) {
        constexpr std::array<u8, 16u> colour{8, 0, 129, 64, 32, 16, 8, 4, 254, 255, 255, 63};
        constexpr std::array<u8, 16u> other{8, 128, 193, 96, 48, 16, 8, 4, 190, 223, 239, 55};
        constexpr std::array<u8, 16u> normal{128, 128, 0, 0, 0, 0, 0, 0, 128, 128};
        constexpr std::array<u8, 16u> surface{8, 252, 255, 255, 255, 255, 255, 255, 3, 129, 64, 224, 3};
        const auto &block = dxgi == 83u ? normal : dxgi == 98u ? surface : alternate ? other : colour;

        const u32 count = static_cast<u32>(std::bit_width((std::max) (width, height)));
        std::vector<std::byte> bytes(kDdsFixtureHeaderBytes);
        u32 w = width;
        u32 h = height;
        for (u32 level = 0u; level < count; ++level) {
            const auto blocks = ((w + 3u) / 4u) * ((h + 3u) / 4u);
            for (u32 index = 0u; index < blocks; ++index) {
                for (const auto value: block) {
                    bytes.push_back(static_cast<std::byte>(value));
                }
            }

            w = (std::max) (1u, w / 2u);
            h = (std::max) (1u, h / 2u);
        }

        const std::array<std::pair<std::size_t, u32>, 14u> fields{{
            {0u, 0x20534444u},
            {4u, 124u},
            {8u, 0x000a1007u},
            {12u, height},
            {16u, width},
            {20u, ((width + 3u) / 4u) * ((height + 3u) / 4u) * 16u},
            {28u, count},
            {76u, 32u},
            {80u, 4u},
            {84u, 0x30315844u},
            {108u, 0x00401008u},
            {128u, dxgi},
            {132u, 3u},
            {140u, 1u},
        }};
        for (const auto &[offset, value]: fields) {
            setDdsFixtureWord(bytes, offset, value);
        }

        return bytes;
    }

    [[nodiscard, maybe_unused]] static std::vector<std::byte> makeDdsFixtureWithBc7Tail(
        const u32 dxgi, const bool opaque_tail = false) {
        auto bytes = makeDdsFixture(8u, 4u, dxgi);

        // Mode 6, equal endpoints (64, 128, 192, 0 or 254), zero indices.
        std::array<u8, 16u> tail{64u, 16u, 8u, 8u, 4u, 131u, 1u};
        if (opaque_tail) {
            tail[6u] = 255u;
            tail[7u] = 127u;
        }

        std::ranges::transform(tail, bytes.end() - 16, [](const u8 value) { return std::byte{value}; });
        return bytes;
    }
}
