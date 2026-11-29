#include "TextureForgeCodec.h"

#include <mango/image/compression.hpp>
#include <mango/image/surface.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <vector>

namespace mango::image {
    // ------------------------------------------------------------------
    // Build-local Mango entry point
    // ------------------------------------------------------------------

    void encode_block_bc7_forge(const TextureCompression &info, u8 *output, const u8 *input, std::size_t stride);
}

namespace {
    using forge::Role;
    using mango::image::TextureCompression;
    using Bytes = std::vector<std::uint8_t>;

    // ------------------------------------------------------------------
    // BC5 quantised endpoint refinement
    // ------------------------------------------------------------------

    using Channel = std::array<std::uint8_t, 16>;
    using ChannelBlock = std::array<std::uint8_t, 8>;

    std::array<int, 8> palette(const int first, const int second) {
        // 35 is divisible by both interpolation denominators (7 and 5).
        // Integer scoring keeps comparisons exact, including index ties.
        std::array<int, 8> values{first * 35, second * 35};
        const int steps = first > second ? 7 : 5;
        for (int step = 1; step < steps; ++step) {
            values[static_cast<std::size_t>(step + 1)] = ((steps - step) * first + step * second) * (35 / steps);
        }
        if (first <= second) {
            values[6] = 0;
            values[7] = 255 * 35;
        }
        return values;
    }

    std::uint64_t indexByteOrder(const std::uint64_t index, const std::size_t texel) {
        const auto contribution = index << ((3 * texel) % 8);
        return ((contribution & 0xff) << 8) | (contribution >> 8);
    }

    int scoreChannel(const Channel &channel, const int first, const int second, ChannelBlock &block) {
        const auto values = palette(first, second);
        std::uint64_t indices = 0;
        int error = 0;
        for (std::size_t texel = 0; texel < channel.size(); ++texel) {
            int minimum = std::numeric_limits<int>::max();
            std::size_t best = 0;
            for (std::size_t index = 0; index < values.size(); ++index) {
                const int difference = channel[texel] * 35 - values[index];
                const int squared = difference * difference;
                if (squared < minimum or
                    (squared == minimum and indexByteOrder(index, texel) < indexByteOrder(best, texel))) {
                    minimum = squared;
                    best = index;
                }
            }
            indices |= static_cast<std::uint64_t>(best) << (3 * texel);
            error += minimum;
        }

        block[0] = static_cast<std::uint8_t>(first);
        block[1] = static_cast<std::uint8_t>(second);
        for (std::size_t byte = 0; byte < 6; ++byte) {
            block[byte + 2] = static_cast<std::uint8_t>(indices >> (8 * byte));
        }
        return error;
    }

    ChannelBlock refineChannel(const Channel &channel, const std::uint8_t first, const std::uint8_t second) {
        if (std::ranges::all_of(channel, [&channel](const auto value) { return value == channel.front(); })) {
            return {channel.front(), channel.front()};
        }

        ChannelBlock best{};
        int minimum = std::numeric_limits<int>::max();
        const std::array<int, 2> endpoints{first, second};
        for (std::size_t order = 0; order < endpoints.size(); ++order) {
            for (int offset0 = -2; offset0 <= 2; ++offset0) {
                for (int offset1 = -2; offset1 <= 2; ++offset1) {
                    const int endpoint0 = std::clamp(endpoints[order] + offset0, 0, 255);
                    const int endpoint1 = std::clamp(endpoints[1 - order] + offset1, 0, 255);
                    ChannelBlock candidate{};
                    const int error = scoreChannel(channel, endpoint0, endpoint1, candidate);
                    if (error < minimum or (error == minimum and candidate < best)) {
                        minimum = error;
                        best = candidate;
                    }
                }
            }
        }
        return best;
    }

    void refineBc5(
        const std::span<const std::uint8_t> rgba, const int width, const int height,
        const std::span<std::uint8_t> blocks) {
        const auto stride = static_cast<std::size_t>(width) * 4;
        std::size_t block = 0;
        for (int y = 0; y < height; y += 4) {
            for (int x = 0; x < width; x += 4) {
                for (std::size_t c = 0; c < 2; ++c) {
                    Channel channel{};
                    for (std::size_t i = 0; i < channel.size(); ++i) {
                        const auto row = static_cast<std::size_t>(y) + i / 4;
                        const auto column = static_cast<std::size_t>(x) + i % 4;
                        channel[i] = rgba[row * stride + column * 4 + c];
                    }

                    auto bytes = blocks.subspan(block + c * 8, 8);
                    const auto best = refineChannel(channel, bytes[0], bytes[1]);
                    std::ranges::copy(best, bytes.begin());
                }
                block += 16;
            }
        }
    }

    // ------------------------------------------------------------------
    // Neutral BC7 alpha
    // ------------------------------------------------------------------

    bool hasOpaqueAlpha(const std::span<const std::uint8_t> rgba) {
        for (std::size_t alpha = 3; alpha < rgba.size(); alpha += 4) {
            if (rgba[alpha] != 255) {
                return false;
            }
        }
        return true;
    }

    void repairNeutralBc7Alpha(const TextureCompression &codec, const std::span<std::uint8_t> blocks) {
        // Mango EmitBlock writes the 7-bit mode prefix, then two 7-bit endpoints for each of R, G, B, A,
        // followed by the two shared endpoint P-bits. Alpha spans bits 49–62; P0/P1 are bits 63/64.
        constexpr std::size_t block_bytes = 16;
        constexpr std::uint8_t alpha0_mask = 0xfe;
        constexpr std::uint8_t p1_mask = 0x01;

        // Mango decodes RGBA by writing one 32-bit word per pixel.
        alignas(std::uint32_t) std::array<std::uint8_t, 64> decoded{};
        for (std::size_t offset = 0; offset < blocks.size(); offset += block_bytes) {
            const auto block = blocks.subspan(offset, block_bytes);
            if (std::countr_zero(block.front()) != 6) {
                continue;
            }

            if ((block[6] & alpha0_mask) == alpha0_mask and block[7] == 0xff and (block[8] & p1_mask) != 0) {
                continue;
            }

            // A sub-255 endpoint can still yield opaque samples at the selected indices.
            codec.decodeBlock(codec, decoded.data(), block.data(), 16);
            if (hasOpaqueAlpha(decoded)) {
                continue;
            }

            block[6] |= alpha0_mask;
            block[7] = 0xff;
            block[8] |= p1_mask;
        }
    }

    // ------------------------------------------------------------------
    // Tight block payloads
    // ------------------------------------------------------------------

    TextureCompression codecFor(const Role role) {
        if (role == Role::normal) {
            return TextureCompression(TextureCompression::RGTC2_RG);
        }

        TextureCompression codec(
            role == Role::colour ? TextureCompression::BC7_UNORM_SRGB : TextureCompression::BC7_UNORM);
        codec.encodeBlock = mango::image::encode_block_bc7_forge;
        return codec;
    }

    Bytes padEdges(
        const std::span<const std::uint8_t> pixels, const int width, const int height, const int padded_width,
        const int padded_height) {
        const auto source_width = static_cast<std::size_t>(width);
        const auto target_width = static_cast<std::size_t>(padded_width);
        Bytes padded(target_width * static_cast<std::size_t>(padded_height) * 4);
        for (int y = 0; y < padded_height; ++y) {
            const auto row = static_cast<std::size_t>(std::min(y, height - 1)) * source_width;
            for (int x = 0; x < padded_width; ++x) {
                const auto source = (row + static_cast<std::size_t>(std::min(x, width - 1))) * 4;
                const auto target = (static_cast<std::size_t>(y) * target_width + static_cast<std::size_t>(x)) * 4;
                std::copy_n(pixels.data() + source, 4, padded.data() + target);
            }
        }
        return padded;
    }

}

namespace forge {
    // ------------------------------------------------------------------
    // Shared offline encoder
    // ------------------------------------------------------------------

    Bytes compressMipChain(const std::span<const std::uint8_t> base, int width, int height, const Role role) {
        const bool neutral_surface = role == Role::surface and hasOpaqueAlpha(base);
        const auto levels = generateMipLevels(base.data(), width, height, role);
        const auto codec = codecFor(role);
        const mango::image::LinearFormat rgba8(32, mango::image::Format::UNORM, mango::image::Format::RGBA, 8, 8, 8, 8);
        const mango::image::Format &format = role == Role::normal ? rgba8 : codec.format;
        Bytes payload;
        for (const auto &level: levels) {
            const int padded_width = (width + 3) / 4 * 4;
            const int padded_height = (height + 3) / 4 * 4;
            const auto size = static_cast<std::size_t>(padded_width) * static_cast<std::size_t>(padded_height);
            const auto offset = payload.size();
            payload.resize(offset + size);

            const auto padded = padEdges(level, width, height, padded_width, padded_height);
            const mango::image::Surface surface(
                padded_width, padded_height, format, static_cast<std::size_t>(padded_width) * 4, padded.data());
            const auto blocks = std::span(payload).subspan(offset, size);
            const auto status = codec.compress(mango::Memory(blocks.data(), blocks.size()), surface);
            if (not status) {
                throw std::runtime_error(status.info);
            }
            if (role == Role::normal) {
                refineBc5(padded, padded_width, padded_height, blocks);
            } else if (neutral_surface) {
                repairNeutralBc7Alpha(codec, blocks);
            }

            width = std::max(1, width / 2);
            height = std::max(1, height / 2);
        }
        return payload;
    }
}
