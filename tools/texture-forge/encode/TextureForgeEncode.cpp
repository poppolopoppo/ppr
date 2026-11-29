#include "TextureForgeMangoRevision.h"
#include "TextureForgeMips.h"

#include <mango/image/compression.hpp>
#include <mango/image/surface.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

namespace mango::image {
    // ------------------------------------------------------------------
    // Build-local Mango entry point
    // ------------------------------------------------------------------

    void encode_block_bc7_forge(const TextureCompression &info, u8 *output, const u8 *input, std::size_t stride);
}

namespace {
    // ------------------------------------------------------------------
    // Encoder protocol
    // ------------------------------------------------------------------

    using forge::Role;
    using mango::image::TextureCompression;
    using Bytes = std::vector<std::uint8_t>;

    constexpr int kEncoderRevision = 1;

    struct Request {
        Role role;
        int width;
        int height;
    };

    int extent(const std::string_view text) {
        int value = 0;
        const auto *const last = text.data() + text.size();
        const auto result = std::from_chars(text.data(), last, value);
        if (result.ec != std::errc{} or result.ptr != last or value <= 0 or value % 4 != 0) {
            throw std::invalid_argument("base width and height must be positive multiples of 4");
        }
        return value;
    }

    Request requestFromArgs(const std::span<char *> args) {
        if (args.size() != 6) {
            throw std::invalid_argument("usage: texture_forge_encode --role color|normal|arh --width W --height H");
        }

        std::optional<Role> role;
        int width = 0;
        int height = 0;
        for (std::size_t i = 0; i < args.size(); i += 2) {
            const std::string_view key(args[i]);
            const std::string_view value(args[i + 1]);
            if (key == "--width" and width == 0) {
                width = extent(value);
            } else if (key == "--height" and height == 0) {
                height = extent(value);
            } else if (key == "--role" and not role) {
                if (value == "color") {
                    role = Role::colour;
                } else if (value == "normal") {
                    role = Role::normal;
                } else if (value == "arh") {
                    role = Role::surface;
                } else {
                    throw std::invalid_argument("role must be color, normal, or arh");
                }
            } else {
                throw std::invalid_argument("unexpected or repeated encoder option");
            }
        }

        // Mango computes block offsets as signed int. For legal base extents
        // the compressed level-zero byte count equals the pixel count.
        const auto pixels = static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
        if (pixels > static_cast<std::uint64_t>(std::numeric_limits<int>::max()) or
            pixels > std::numeric_limits<std::size_t>::max() / 4) {
            throw std::invalid_argument("base extent is too large for the codec");
        }
        return {role.value(), width, height};
    }

    void useBinaryStreams() {
#if defined(_WIN32)
        if (_setmode(_fileno(stdin), _O_BINARY) == -1 or _setmode(_fileno(stdout), _O_BINARY) == -1) {
            throw std::runtime_error("cannot set stdin and stdout to binary mode");
        }
#endif
    }

    Bytes readBase(const std::size_t size) {
        Bytes result;
        std::array<std::uint8_t, 16 * 1024> chunk{};
        while (result.size() < size) {
            const auto count = std::min(size - result.size(), chunk.size());
            if (std::fread(chunk.data(), 1, count, stdin) != count) {
                throw std::runtime_error("stdin ended before the expected RGBA8 byte count");
            }
            result.insert(result.end(), chunk.data(), chunk.data() + count);
        }
        if (std::fgetc(stdin) != EOF or std::ferror(stdin) != 0) {
            throw std::runtime_error("stdin contains extra bytes or could not be read completely");
        }
        return result;
    }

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

    Bytes compress(const Request &request, const Bytes &base) {
        const auto levels = forge::generateMipLevels(base.data(), request.width, request.height, request.role);
        const auto codec = codecFor(request.role);
        const mango::image::LinearFormat rgba8(32, mango::image::Format::UNORM, mango::image::Format::RGBA, 8, 8, 8, 8);
        const mango::image::Format &format = request.role == Role::normal ? rgba8 : codec.format;
        Bytes payload;
        int width = request.width;
        int height = request.height;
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
            if (request.role == Role::normal) {
                refineBc5(padded, padded_width, padded_height, blocks);
            }

            width = std::max(1, width / 2);
            height = std::max(1, height / 2);
        }
        return payload;
    }
}

int main(const int argc, char **argv) {
    if (argc == 2 and std::string_view(argv[1]) == "--version") {
        std::cout << "texture_forge_encode revision " << kEncoderRevision << " (Mango " << forge::kMangoRevision
                  << ")\n";
        return std::cout ? 0 : 1;
    }

    try {
        const auto request = requestFromArgs(std::span(argv + 1, static_cast<std::size_t>(argc - 1)));
        useBinaryStreams();
        const auto base = readBase(
            static_cast<std::size_t>(request.width) * static_cast<std::size_t>(request.height) * 4);
        const auto payload = compress(request, base);
        if (std::fwrite(payload.data(), 1, payload.size(), stdout) != payload.size() or std::fflush(stdout) != 0) {
            throw std::runtime_error("cannot write the complete payload to stdout");
        }
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "texture_forge_encode: " << error.what() << '\n';
        return 1;
    }
}
