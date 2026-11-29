#include "TextureForgeCodec.h"
#include "TextureForgeMangoRevision.h"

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

namespace {
    // ------------------------------------------------------------------
    // Encoder protocol
    // ------------------------------------------------------------------

    using forge::Role;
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
        const auto payload = forge::compressMipChain(base, request.width, request.height, request.role);
        if (std::fwrite(payload.data(), 1, payload.size(), stdout) != payload.size() or std::fflush(stdout) != 0) {
            throw std::runtime_error("cannot write the complete payload to stdout");
        }
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "texture_forge_encode: " << error.what() << '\n';
        return 1;
    }
}
