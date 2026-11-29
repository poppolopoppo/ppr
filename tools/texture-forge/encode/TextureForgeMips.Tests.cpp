#include "TextureForgeMips.h"

#include <mango/image/compression.hpp>
#include <mango/image/surface.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <numbers>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
    // ------------------------------------------------------------------
    // Logical levels and channel semantics
    // ------------------------------------------------------------------

    using forge::Role;
    using Pixel = std::array<std::uint8_t, 4>;

    std::vector<std::uint8_t> tile(const std::size_t pixels, const Pixel &value) {
        std::vector<std::uint8_t> base;
        base.reserve(pixels * 4);
        for (std::size_t index = 0; index < pixels; ++index) {
            base.insert(base.end(), value.begin(), value.end());
        }
        return base;
    }

    bool rectangularChain() {
        const auto base = tile(12 * 4, {51, 93, 129, 255});
        const auto levels = forge::generateMipLevels(base.data(), 12, 4, Role::surface);
        const std::array<std::size_t, 4> sizes{12 * 4 * 4, 6 * 2 * 4, 3 * 1 * 4, 1 * 1 * 4};

        if (levels.size() != sizes.size() or levels.front() != base) {
            return false;
        }
        for (std::size_t index = 0; index < sizes.size(); ++index) {
            if (levels[index].size() != sizes[index]) {
                return false;
            }
        }
        return true;
    }

    bool flatNormalsStayFlat() {
        const auto base = tile(12 * 4, {128, 128, 255, 191});
        const auto levels = forge::generateMipLevels(base.data(), 12, 4, Role::normal);
        return std::ranges::all_of(
            levels, [](const auto &level) { return level == tile(level.size() / 4, {128, 128, 0, 0}); });
    }

    bool filteredNormalsAreUnitLength() {
        using forge::detail::Normal;
        const std::array<Normal, 4> base{Normal{1, 0, 0}, Normal{0, 0, 1}, Normal{0, 1, 0}, Normal{0, 0, 1}};
        const auto levels = forge::detail::filterNormals(base, 4, 1, 2, 1);
        const double diagonal = std::sqrt(0.5);

        return levels.size() == 2 and
               std::abs(levels[0][0] - diagonal) < 1e-12 and
               std::abs(levels[0][2] - diagonal) < 1e-12 and
               std::abs(levels[1][1] - diagonal) < 1e-12 and
               std::abs(std::hypot(levels[1][0], levels[1][1], levels[1][2]) - 1.0) < 1e-12;
    }

    bool surfaceAlphaDoesNotChangeRgb() {
        auto zero = tile(12 * 4, {43, 71, 219, 0});
        auto opaque = zero;
        for (std::size_t pixel = 0; pixel < zero.size(); pixel += 4) {
            zero[pixel] = opaque[pixel] = static_cast<std::uint8_t>(pixel);
            opaque[pixel + 3] = 255;
        }

        const auto empty_mask = forge::generateMipLevels(zero.data(), 12, 4, Role::surface);
        const auto full_mask = forge::generateMipLevels(opaque.data(), 12, 4, Role::surface);
        for (std::size_t mip = 0; mip < empty_mask.size(); ++mip) {
            for (std::size_t pixel = 0; pixel < empty_mask[mip].size(); pixel += 4) {
                for (std::size_t channel = 0; channel < 3; ++channel) {
                    if (empty_mask[mip][pixel + channel] != full_mask[mip][pixel + channel]) {
                        return false;
                    }
                }
                if (empty_mask[mip][pixel + 3] != 0 or full_mask[mip][pixel + 3] != 255) {
                    return false;
                }
            }
        }
        return true;
    }

    bool transparentColourDoesNotBleed() {
        auto base = tile(4 * 4, {0, 0, 255, 0});
        for (std::size_t row = 0; row < 4; ++row) {
            base[row * 16] = 255;
            base[row * 16 + 2] = 0;
            base[row * 16 + 3] = 255;
        }

        const auto levels = forge::generateMipLevels(base.data(), 4, 4, Role::colour);
        if (levels.size() != 3 or levels.front() != base or levels.back() != tile(1, {255, 0, 0, 64})) {
            return false;
        }
        for (std::size_t mip = 1; mip < levels.size(); ++mip) {
            for (std::size_t pixel = 0; pixel < levels[mip].size(); pixel += 4) {
                if (levels[mip][pixel + 3] != 0 and levels[mip][pixel + 2] != 0) {
                    return false;
                }
            }
        }
        return true;
    }

    bool lowerLevelsUseTheBase() {
        auto base = tile(12 * 4, {0, 0, 0, 255});
        for (std::size_t pixel = 0; pixel < 8; pixel += 2) {
            base[pixel * 4] = 2;
        }

        // 8/48 rounds to zero, while recursively rounded intermediates give one.
        const auto levels = forge::generateMipLevels(base.data(), 12, 4, Role::surface);
        return levels.back() == tile(1, {0, 0, 0, 255});
    }

    bool fractionalAreaUsesExactWeights() {
        const std::array<std::uint8_t, 20> base{0, 3, 0, 0, 0, 3, 0, 0, 10, 3, 0, 100, 0, 3, 0, 0, 0, 3, 0, 0};
        const auto levels = forge::generateMipLevels(base.data(), 5, 1, Role::surface);
        const std::vector<std::uint8_t> expected{2, 3, 0, 20, 2, 3, 0, 20};
        return levels[1] == expected;
    }

    // ------------------------------------------------------------------
    // DDS measurement inputs and codec decoding
    // ------------------------------------------------------------------

    using Bytes = std::vector<std::uint8_t>;
    using Sample = std::array<double, 4>;
    using mango::image::TextureCompression;

    struct Extent {
        int width;
        int height;

        [[nodiscard]] std::size_t pixels() const {
            return static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
        }

        [[nodiscard]] std::size_t sliceBytes() const {
            return static_cast<std::size_t>((width + 3) / 4) * static_cast<std::size_t>((height + 3) / 4) * 16;
        }
    };

    struct Level {
        std::vector<Sample> reference;
        std::vector<Sample> decoded;
        Extent size;
    };

    struct Codec {
        Role role;
        std::uint32_t dxgi;
        std::uint32_t compression;
    };

    Codec measureCodec(const std::string_view name) {
        if (name == "color") {
            return {Role::colour, 99, TextureCompression::BC7_UNORM_SRGB};
        }
        if (name == "normal") {
            return {Role::normal, 83, TextureCompression::RGTC2_RG};
        }
        if (name == "arh") {
            return {Role::surface, 98, TextureCompression::BC7_UNORM};
        }
        throw std::invalid_argument("role must be color, normal, or arh");
    }

    template<typename T>
    T number(const std::string_view text, const T minimum, const T maximum) {
        T value{};
        const char *const end = text.data() + text.size();
        const auto result = std::from_chars(text.data(), end, value);
        if (result.ec != std::errc{} or result.ptr != end or not (value >= minimum and value <= maximum)) {
            throw std::invalid_argument("invalid numeric measurement argument");
        }
        return value;
    }

    Bytes readExact(const std::filesystem::path &path, const std::size_t size) {
        if (std::filesystem::file_size(path) != size or size > std::numeric_limits<std::streamsize>::max()) {
            throw std::runtime_error("unexpected byte count: " + path.string());
        }

        Bytes bytes(size);
        std::ifstream stream(path, std::ios::binary);
        if (not stream.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(size)) or
            stream.peek() != std::char_traits<char>::eof() or
            stream.bad()) {
            throw std::runtime_error("could not read exact input: " + path.string());
        }
        return bytes;
    }

    constexpr std::size_t kDdsHeaderSize = 148;

    void checkHeader(const Bytes &dds, const std::span<const Extent> sizes, const std::uint32_t dxgi) {
        // The test-only reader accepts the canonical DX10 profile written by Forge.
        const auto base = sizes.front();
        std::array<std::uint32_t, kDdsHeaderSize / 4> fields{
            0x20534444, 124, 0x000a1007, static_cast<std::uint32_t>(base.height),
            static_cast<std::uint32_t>(base.width), static_cast<std::uint32_t>(base.sliceBytes()), 0,
            static_cast<std::uint32_t>(sizes.size())};
        fields[19] = 32;
        fields[20] = 4;
        fields[21] = 0x30315844;
        fields[27] = 0x00401008;
        fields[32] = dxgi;
        fields[33] = 3; // Texture2D.
        fields[35] = 1; // One array slice.

        for (std::size_t word = 0; word < fields.size(); ++word) {
            for (std::size_t byte = 0; byte < 4; ++byte) {
                if (dds[word * 4 + byte] != static_cast<std::uint8_t>(fields[word] >> (byte * 8))) {
                    throw std::invalid_argument("DDS header does not match the requested role and mip chain");
                }
            }
        }
    }

    Sample sampleBytes(const std::uint8_t *const bytes, const Role role) {
        const auto linear = [](const double value) {
            return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
        };
        Sample sample{};
        for (std::size_t channel = 0; channel < sample.size(); ++channel) {
            const double value = bytes[channel] / 255.0;
            sample[channel] = role == Role::colour and channel < 3 ? linear(value) : value;
        }
        return sample;
    }

    Level decodeLevel(
        const TextureCompression &codec, const Role role, const Extent size, const Bytes &reference,
        const std::span<const std::uint8_t> blocks) {
        mango::image::Bitmap image((size.width + 3) / 4 * 4, (size.height + 3) / 4 * 4, codec.format);
        const auto status = codec.decompress(image, mango::ConstMemory(blocks.data(), blocks.size()));
        if (not status) {
            throw std::runtime_error(status.info);
        }

        Level level{{}, {}, size};
        level.reference.reserve(size.pixels());
        level.decoded.reserve(size.pixels());
        for (int y = 0; y < size.height; ++y) {
            const auto *const row = image.image + static_cast<std::size_t>(y) * image.stride;
            for (int x = 0; x < size.width; ++x) {
                const auto index = static_cast<std::size_t>(y) * static_cast<std::size_t>(size.width) +
                                   static_cast<std::size_t>(x);
                level.reference.push_back(sampleBytes(reference.data() + index * 4, role));
                if (role == Role::normal) {
                    std::array<float, 4> rgba{};
                    std::memcpy(rgba.data(), row + static_cast<std::size_t>(x) * sizeof(rgba), sizeof(rgba));
                    level.decoded.push_back({static_cast<double>(rgba[0]), static_cast<double>(rgba[1]), 0.0, 0.0});
                } else {
                    level.decoded.push_back(sampleBytes(row + static_cast<std::size_t>(x) * 4, role));
                }
            }
        }
        return level;
    }

    // ------------------------------------------------------------------
    // Role-space error and repeat sampling
    // ------------------------------------------------------------------

    Sample roleValue(Sample value, const Role role) {
        if (role == Role::colour) {
            for (std::size_t i = 0; i < 3; ++i) {
                value[i] *= value[3];
            }
        }
        if (role == Role::normal) {
            constexpr double flat = 128.0 / 255.0;
            constexpr double half_step = 0.5 / 255.0;
            if (std::abs(value[0] - flat) <= half_step and std::abs(value[1] - flat) <= half_step) {
                return {0, 0, 1, 0};
            }

            const double x = 2 * value[0] - 1;
            const double y = 2 * value[1] - 1;
            const double diamond = std::abs(x) + std::abs(y);
            const double scale = std::max(1.0, diamond);
            const double z = std::max(0.0, 1.0 - diamond);
            const double length = std::hypot(x / scale, y / scale, z);
            return {x / scale / length, y / scale / length, z / length, 0};
        }
        return value;
    }

    double angle(const Sample &a, const Sample &b) {
        const double dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
        const double cross = std::hypot(
            a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]);
        return std::atan2(cross, dot) * (180.0 / std::numbers::pi);
    }

    double p99(std::vector<double> &values) {
        // Nearest rank, with the maximum retained for small samples.
        const auto rank = static_cast<std::ptrdiff_t>(values.size() - values.size() / 100 - 1);
        const auto item = values.begin() + rank;
        std::nth_element(values.begin(), item, values.end());
        return *item;
    }

    Sample blend(const Sample &a, const Sample &b, const double fraction) {
        Sample result{};
        for (std::size_t i = 0; i < result.size(); ++i) {
            result[i] = std::lerp(a[i], b[i], fraction);
        }
        return result;
    }

    Sample wrappedBilinear(const std::vector<Sample> &pixels, const Extent size, const double u, const double v) {
        const double x = u * size.width - 0.5;
        const double y = v * size.height - 0.5;
        const auto x0 = static_cast<int>(std::floor(x));
        const auto y0 = static_cast<int>(std::floor(y));
        const auto texel = [&](const int column, const int row) -> const Sample & {
            const auto wrapped_x = static_cast<std::size_t>((column + size.width) % size.width);
            const auto wrapped_y = static_cast<std::size_t>((row + size.height) % size.height);
            return pixels[wrapped_y * static_cast<std::size_t>(size.width) + wrapped_x];
        };
        const auto top = blend(texel(x0, y0), texel(x0 + 1, y0), x - x0);
        const auto bottom = blend(texel(x0, y0 + 1), texel(x0 + 1, y0 + 1), x - x0);
        return blend(top, bottom, y - y0);
    }

    Sample filtered(
        const Level &level, const Level &next, const bool decoded, const double u, const double v, const double lod,
        const Role role) {
        auto value = wrappedBilinear(decoded ? level.decoded : level.reference, level.size, u, v);
        if (lod > 0) {
            value = blend(value, wrappedBilinear(decoded ? next.decoded : next.reference, next.size, u, v), lod);
        }
        return roleValue(value, role);
    }

    double repeatEdgeP99(const Level &level, const Level &next, const Role role, const double lod) {
        double worst = 0;
        for (const bool vertical: {false, true}) {
            const int along = vertical ? level.size.height : level.size.width;
            const int across = vertical ? level.size.width : level.size.height;
            const double offset = 0.25 / across;
            std::vector<double> errors;
            errors.reserve(static_cast<std::size_t>(along) * 2);
            for (int point = 0; point < along * 2; ++point) {
                // Half-texel steps along both seams; quarter-texel offsets on each side.
                const double t = (point * 0.5 + 0.25) / along;
                const auto sample = [&](const bool decoded, const double side) {
                    return filtered(level, next, decoded, vertical ? side : t, vertical ? t : side, lod, role);
                };
                const auto a = sample(true, -offset);
                const auto b = sample(true, offset);
                const auto ref_a = sample(false, -offset);
                const auto ref_b = sample(false, offset);

                double error = 0;
                if (role == Role::normal) {
                    error = std::max(0.0, angle(a, b) - angle(ref_a, ref_b));
                } else {
                    for (std::size_t i = 0; i < a.size(); ++i) {
                        error = std::max(error, std::abs((b[i] - a[i]) - (ref_b[i] - ref_a[i])));
                    }
                }
                errors.push_back(error);
            }
            worst = std::max(worst, p99(errors));
        }
        return worst;
    }

    // ------------------------------------------------------------------
    // Per-level JSON metrics
    // ------------------------------------------------------------------

    double effectiveRoughness(const double green, const double tail, const double authored) {
        return tail > 0 ? std::min(1.0, authored * (green / tail)) : authored;
    }

    double roughnessP99(
        const Level &level, const Sample &reference_tail, const Sample &decoded_tail,
        const std::span<const double> authored) {
        std::vector<double> errors(level.size.pixels());
        double worst = 0;
        for (const double value: authored) {
            for (std::size_t i = 0; i < errors.size(); ++i) {
                const double reference = effectiveRoughness(level.reference[i][1], reference_tail[1], value);
                const double decoded = effectiveRoughness(level.decoded[i][1], decoded_tail[1], value);
                errors[i] = std::abs(decoded - reference);
            }
            worst = std::max(worst, p99(errors));
        }
        return worst;
    }

    void writeLevel(
        std::ostream &out, const Level &level, const Level &next, const Role role, const Level &tail,
        const std::span<const double> authored) {
        Sample signed_error{};
        std::vector<double> angles;
        double squared_angle = 0;
        std::size_t reference_coverage = 0, decoded_coverage = 0;
        bool reference_flat = true, decoded_flat = true;
        const auto pixels = level.size.pixels();
        if (role == Role::normal) {
            angles.reserve(pixels);
        }

        for (std::size_t i = 0; i < pixels; ++i) {
            const auto reference = roleValue(level.reference[i], role);
            const auto decoded = roleValue(level.decoded[i], role);
            for (std::size_t channel = 0; channel < signed_error.size(); ++channel) {
                signed_error[channel] += decoded[channel] - reference[channel];
            }

            if (role == Role::normal) {
                const double degrees = angle(reference, decoded);
                angles.push_back(degrees);
                squared_angle += degrees * degrees;
                reference_flat &= reference[2] == 1;
                decoded_flat &= decoded[2] == 1;
            } else {
                reference_coverage += reference[3] >= 0.5;
                decoded_coverage += decoded[3] >= 0.5;
            }
        }

        const double bilinear = repeatEdgeP99(level, next, role, 0);
        const double trilinear = &level == &next ? bilinear
                                                 : std::max(
                                                       {repeatEdgeP99(level, next, role, 0.25),
                                                           repeatEdgeP99(level, next, role, 0.5),
                                                           repeatEdgeP99(level, next, role, 0.75)});
        const auto count = static_cast<double>(pixels);
        out << "{\"width\":" << level.size.width << ",\"height\":" << level.size.height << ",\"mean_error\":[";
        const std::size_t channels = role == Role::normal ? 3 : 4;
        for (std::size_t i = 0; i < channels; ++i) {
            out << (i == 0 ? "" : ",") << std::abs(signed_error[i] / count);
        }
        out << "],\"bilinear_edge_p99\":" << bilinear << ",\"trilinear_edge_p99\":" << trilinear;

        if (role == Role::normal) {
            out << ",\"alpha_coverage\":null,\"angular_rms\":" << std::sqrt(squared_angle / count)
                << ",\"angular_p99\":" << p99(angles) << ",\"flat_exact\":" << std::boolalpha
                << (not reference_flat or decoded_flat);
        } else {
            out << ",\"alpha_coverage\":{\"reference\":" << static_cast<double>(reference_coverage) / count
                << ",\"decoded\":" << static_cast<double>(decoded_coverage) / count << '}';
        }
        if (role == Role::surface) {
            const auto &reference = tail.reference.front();
            const auto &decoded = tail.decoded.front();
            out << ",\"roughness_p99\":" << roughnessP99(level, reference, decoded, authored);
            if (&level == &tail) {
                const auto delta = std::abs(std::round(decoded[1] * 255) - std::round(reference[1] * 255));
                out << ",\"tail_green_error\":" << delta / 255.0;
            }
        }
        out << '}';
    }

    // ------------------------------------------------------------------
    // Role-space mip dumps
    // ------------------------------------------------------------------

    void dumpSamples(const std::filesystem::path &path, const std::span<const Sample> pixels, const Role role) {
        static_assert(sizeof(float) == sizeof(std::uint32_t) and std::numeric_limits<float>::is_iec559);

        std::vector<std::uint32_t> words;
        words.reserve(pixels.size() * Sample{}.size());
        for (const auto &pixel: pixels) {
            for (const double component: roleValue(pixel, role)) {
                auto word = std::bit_cast<std::uint32_t>(static_cast<float>(component));
                if constexpr (std::endian::native == std::endian::big) {
                    word = std::byteswap(word);
                }
                words.push_back(word);
            }
        }

        std::ofstream stream(path, std::ios::binary | std::ios::noreplace);
        stream.write(
            reinterpret_cast<const char *>(words.data()),
            static_cast<std::streamsize>(words.size() * sizeof(std::uint32_t)));
        stream.close();
        if (not stream) {
            throw std::runtime_error("could not write level dump: " + path.string());
        }
        std::cerr << path.string() << '\n';
    }

    void dumpLevels(const std::filesystem::path &directory, const std::span<const Level> levels, const Role role) {
        std::filesystem::create_directories(directory);
        if (not std::filesystem::is_empty(directory)) {
            throw std::invalid_argument("level dump directory is not empty: " + directory.string());
        }

        for (const auto &level: levels) {
            const auto suffix = std::to_string(level.size.width) + 'x' + std::to_string(level.size.height) + ".rgba";
            dumpSamples(directory / ("reference_" + suffix), level.reference, role);
            dumpSamples(directory / ("decoded_" + suffix), level.decoded, role);
        }
    }

    // ------------------------------------------------------------------
    // Measurement command
    // ------------------------------------------------------------------

    int measure(const std::span<char *> args) {
        if (args.size() % 2 != 0) {
            throw std::invalid_argument("measurement options require values");
        }
        std::map<std::string_view, std::string_view> options;
        std::vector<double> authored;
        for (std::size_t i = 0; i < args.size(); i += 2) {
            const std::string_view key(args[i]);
            if (key == "--roughness") {
                authored.push_back(number<double>(args[i + 1], 0, 1));
            } else if (not options.emplace(key, args[i + 1]).second) {
                throw std::invalid_argument("repeated measurement option");
            }
        }
        const auto dump = options.extract("--dump-levels");
        if (options.size() != 5 or
            not options.contains("--role") or
            not options.contains("--width") or
            not options.contains("--height") or
            not options.contains("--source-rgba") or
            not options.contains("--dds")) {
            throw std::invalid_argument(
                "usage: --measure --role color|normal|arh --width W --height H "
                "--source-rgba FILE --dds FILE [--roughness VALUE ...] [--dump-levels DIR]");
        }
        const auto selection = measureCodec(options.at("--role"));
        if (not authored.empty() and selection.role != Role::surface) {
            throw std::invalid_argument("--roughness needs the arh role");
        }
        if (authored.empty()) {
            authored.push_back(1);
        }

        // Bound byte and stride arithmetic, including Mango's signed block offsets.
        constexpr auto max_pixels = static_cast<std::uint64_t>(std::numeric_limits<int>::max() / 4);
        const Extent base{
            number<int>(options.at("--width"), 4, static_cast<int>(max_pixels)),
            number<int>(options.at("--height"), 4, static_cast<int>(max_pixels))};
        if (base.width % 4 != 0 or
            base.height % 4 != 0 or
            static_cast<std::uint64_t>(base.width) * static_cast<std::uint64_t>(base.height) > max_pixels) {
            throw std::invalid_argument("base dimensions must be multiples of 4 and within the codec limits");
        }

        std::vector<Extent> sizes;
        std::size_t file_size = kDdsHeaderSize;
        for (Extent size = base;; size = {std::max(1, size.width / 2), std::max(1, size.height / 2)}) {
            sizes.push_back(size);
            file_size += size.sliceBytes();
            if (size.width == 1 and size.height == 1) {
                break;
            }
        }
        const auto source = readExact(options.at("--source-rgba"), base.pixels() * 4);
        const auto dds = readExact(options.at("--dds"), file_size);
        checkHeader(dds, sizes, selection.dxgi);

        const auto references = forge::generateMipLevels(source.data(), base.width, base.height, selection.role);
        const TextureCompression codec(selection.compression);
        std::vector<Level> levels;
        std::size_t offset = kDdsHeaderSize;
        for (std::size_t i = 0; i < sizes.size(); ++i) {
            const auto slice = sizes[i].sliceBytes();
            levels.push_back(
                decodeLevel(codec, selection.role, sizes[i], references[i], std::span(dds).subspan(offset, slice)));
            offset += slice;
        }

        std::cout << std::setprecision(std::numeric_limits<double>::max_digits10) << '[';
        for (std::size_t i = 0; i < levels.size(); ++i) {
            if (i != 0) {
                std::cout << ',';
            }
            writeLevel(
                std::cout, levels[i], levels[std::min(i + 1, levels.size() - 1)], selection.role, levels.back(),
                authored);
        }
        std::cout << "]\n";

        if (std::cout and not dump.empty()) {
            dumpLevels(dump.mapped(), levels, selection.role);
        }

        return std::cout ? 0 : 1;
    }
}

int main(const int argc, char **argv) {
    if (argc > 1) {
        try {
            if (std::string_view(argv[1]) != "--measure") {
                throw std::invalid_argument("unknown option; use --measure or run without arguments for mip checks");
            }
            return measure(std::span(argv + 2, static_cast<std::size_t>(argc - 2)));
        } catch (const std::exception &error) {
            std::cerr << "texture_forge_mips_tests: " << error.what() << '\n';
            return 1;
        }
    }

    const std::array<std::pair<std::string_view, bool (*)()>, 7> cases{{
        {"rectangular chain", rectangularChain},
        {"flat octahedral normals", flatNormalsStayFlat},
        {"unit filtered normals", filteredNormalsAreUnitLength},
        {"independent surface alpha", surfaceAlphaDoesNotChangeRgb},
        {"no transparent colour bleed", transparentColourDoesNotBleed},
        {"lower levels use the base", lowerLevelsUseTheBase},
        {"exact fractional areas", fractionalAreaUsesExactWeights},
    }};

    bool success = true;
    for (const auto &[name, test]: cases) {
        if (not test()) {
            std::cerr << "FAIL: " << name << '\n';
            success = false;
        }
    }
    if (success) {
        std::cout << cases.size() << " mip checks passed\n";
    }
    return success ? 0 : 1;
}
