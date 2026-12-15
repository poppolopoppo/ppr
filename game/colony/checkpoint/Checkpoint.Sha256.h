#pragma once

// Private checkpoint implementation header, included after the module imports.
namespace pP::colony {
    namespace {
        // ------------------------------------------------------------------
        // FIPS 180-4 SHA-256
        // ------------------------------------------------------------------

        constexpr std::array<u32, 64u> kSha256Rounds{
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

        constexpr void sha256Block(std::array<u32, 8u> &state, const std::span<const u8, 64u> block) noexcept {
            std::array<u32, 64u> words;
            for (std::size_t i = 0u; i < 16u; ++i) {
                const std::size_t byte = 4u * i;
                words[i] = (u32(block[byte]) << 24u) |
                           (u32(block[byte + 1u]) << 16u) |
                           (u32(block[byte + 2u]) << 8u) |
                           u32(block[byte + 3u]);
            }

            for (std::size_t i = 16u; i < words.size(); ++i) {
                const u32 x = words[i - 15u], y = words[i - 2u];
                const u32 s0 = std::rotr(x, 7) ^ std::rotr(x, 18) ^ (x >> 3u);
                const u32 s1 = std::rotr(y, 17) ^ std::rotr(y, 19) ^ (y >> 10u);
                words[i] = words[i - 16u] + s0 + words[i - 7u] + s1;
            }

            auto [a, b, c, d, e, f, g, h] = state;
            for (std::size_t i = 0u; i < words.size(); ++i) {
                const u32 s1 = std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25);
                const u32 choose = (e & f) ^ (~e & g);
                const u32 t1 = h + s1 + choose + kSha256Rounds[i] + words[i];
                const u32 s0 = std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22);
                const u32 majority = (a & b) ^ (a & c) ^ (b & c);
                const u32 t2 = s0 + majority;

                h = g;
                g = f;
                f = e;
                e = d + t1;
                d = c;
                c = b;
                b = a;
                a = t1 + t2;
            }

            const std::array result{a, b, c, d, e, f, g, h};
            for (std::size_t i = 0u; i < state.size(); ++i) {
                state[i] += result[i];
            }
        }

        [[nodiscard]] constexpr std::array<u8, 32u> checkpointSha256(std::span<const u8> bytes) noexcept {
            std::array state{
                0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au, 0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
            const u64 bit_length = static_cast<u64>(bytes.size()) * 8u;
            while (bytes.size() >= 64u) {
                sha256Block(state, bytes.first<64u>());
                bytes = bytes.subspan(64u);
            }

            std::array<u8, 64u> tail{};
            std::ranges::copy(bytes, tail.begin());
            tail[bytes.size()] = 0x80u;
            if (bytes.size() >= 56u) {
                sha256Block(state, tail);
                tail.fill(0u);
            }

            for (std::size_t i = 0u; i < sizeof(bit_length); ++i) {
                tail[63u - i] = static_cast<u8>(bit_length >> (i * 8u));
            }
            sha256Block(state, tail);

            std::array<u8, 32u> digest{};
            for (std::size_t i = 0u; i < state.size(); ++i) {
                for (std::size_t byte = 0u; byte < sizeof(u32); ++byte) {
                    digest[4u * i + byte] = static_cast<u8>(state[i] >> ((3u - byte) * 8u));
                }
            }
            return digest;
        }

        static_assert(
            checkpointSha256(std::array<u8, 3u>{0x61u, 0x62u, 0x63u}) ==
            std::array<u8, 32u>{
                0xbau, 0x78u, 0x16u, 0xbfu, 0x8fu, 0x01u, 0xcfu, 0xeau, 0x41u, 0x41u, 0x40u, 0xdeu, 0x5du, 0xaeu, 0x22u,
                0x23u, 0xb0u, 0x03u, 0x61u, 0xa3u, 0x96u, 0x17u, 0x7au, 0x9cu, 0xb4u, 0x10u, 0xffu, 0x61u, 0xf2u, 0x00u,
                0x15u, 0xadu});
    }
}
