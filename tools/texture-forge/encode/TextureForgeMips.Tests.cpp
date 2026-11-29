#include "TextureForgeCodec.h"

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
#include <optional>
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

    auto ddsHeader(const std::span<const Extent> sizes, const std::uint32_t dxgi) {
        // The measurement tool and control writer use Forge's canonical DX10 profile.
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

        std::array<std::uint8_t, kDdsHeaderSize> header{};
        for (std::size_t word = 0; word < fields.size(); ++word) {
            for (std::size_t byte = 0; byte < 4; ++byte) {
                header[word * 4 + byte] = static_cast<std::uint8_t>(fields[word] >> (byte * 8));
            }
        }
        return header;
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

    std::vector<Level> decodeLevels(
        const Codec &selection, const std::span<const Extent> sizes, const std::span<const Bytes> references,
        const std::span<const std::uint8_t> payload) {
        const TextureCompression codec(selection.compression);
        std::vector<Level> levels;
        std::size_t offset = 0;
        for (std::size_t i = 0; i < sizes.size(); ++i) {
            const auto slice = sizes[i].sliceBytes();
            levels.push_back(
                decodeLevel(codec, selection.role, sizes[i], references[i], payload.subspan(offset, slice)));
            offset += slice;
        }
        return levels;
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
    // Effective roughness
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

    // ------------------------------------------------------------------
    // Qualification: wrap seams versus matched block boundaries
    // ------------------------------------------------------------------

    using Coordinates = std::array<double, 2>;
    constexpr std::array kQualificationLods{0.0, 0.25, 0.5, 0.75};

    Sample addedJump(
        const Level &level, const Level &next, const Coordinates &before, const Coordinates &after, const double lod,
        const Role role) {
        const auto a = filtered(level, next, true, before[0], before[1], lod, role);
        const auto b = filtered(level, next, true, after[0], after[1], lod, role);
        const auto ref_a = filtered(level, next, false, before[0], before[1], lod, role);
        const auto ref_b = filtered(level, next, false, after[0], after[1], lod, role);

        if (role == Role::normal) {
            return {std::max(0.0, angle(a, b) - angle(ref_a, ref_b)), 0, 0, 0};
        }

        Sample error{};
        for (std::size_t channel = 0; channel < error.size(); ++channel) {
            error[channel] = std::abs((b[channel] - a[channel]) - (ref_b[channel] - ref_a[channel]));
        }
        return error;
    }

    struct BoundaryStats {
        Sample percentiles;
        std::size_t count;
    };

    BoundaryStats boundaryStats(
        const Level &level, const Level &next, const Role role, const double lod, const bool x_axis,
        const bool interior) {
        const int across = x_axis ? level.size.width : level.size.height;
        const int along = x_axis ? level.size.height : level.size.width;
        const int first = interior ? 4 : 0;
        const int end = interior ? across : 1;
        const std::size_t points = static_cast<std::size_t>(2 * along);
        const std::size_t boundaries = static_cast<std::size_t>(interior ? (across - 1) / 4 : 1);
        const std::size_t count = points * boundaries;
        const std::size_t channels = role == Role::normal ? 1 : 4;

        std::array<std::vector<double>, 4> errors;
        for (auto &channel: std::span(errors).first(channels)) {
            channel.reserve(count);
        }

        for (int boundary = first; boundary < end; boundary += 4) {
            const double lo = (boundary - 0.25) / across;
            const double hi = (boundary + 0.25) / across;
            for (int point = 0; point < 2 * along; ++point) {
                const double t = (point * 0.5 + 0.25) / along;
                const auto error = addedJump(
                    level, next, x_axis ? Coordinates{lo, t} : Coordinates{t, lo},
                    x_axis ? Coordinates{hi, t} : Coordinates{t, hi}, lod, role);
                for (std::size_t channel = 0; channel < channels; ++channel) {
                    errors[channel].push_back(error[channel]);
                }
            }
        }

        BoundaryStats result{{}, count};
        for (std::size_t channel = 0; channel < channels; ++channel) {
            result.percentiles[channel] = p99(errors[channel]);
        }
        return result;
    }

    void writeComponents(std::ostream &out, const std::span<const double> values) {
        out << '[';
        for (std::size_t channel = 0; channel < values.size(); ++channel) {
            if (channel != 0) {
                out << ',';
            }
            out << values[channel];
        }
        out << ']';
    }

    void writeBoundaryTrial(
        std::ostream &out, const Level &level, const Level &next, const Role role, const double lod,
        const bool x_axis) {
        const std::size_t channels = role == Role::normal ? 1 : 4;
        const auto seam = boundaryStats(level, next, role, lod, x_axis, false);
        out << "{\"seam_count\":" << seam.count << ",\"seam\":";
        writeComponents(out, std::span(seam.percentiles).first(channels));

        if ((x_axis ? level.size.width : level.size.height) < 16) {
            out << ",\"interior_count\":0,\"interior\":null,\"excess\":null}";
            return;
        }

        const auto interior = boundaryStats(level, next, role, lod, x_axis, true);
        Sample excess{};
        for (std::size_t channel = 0; channel < channels; ++channel) {
            excess[channel] = std::max(0.0, seam.percentiles[channel] - interior.percentiles[channel]);
        }

        out << ",\"interior_count\":" << interior.count << ",\"interior\":";
        writeComponents(out, std::span(interior.percentiles).first(channels));
        out << ",\"excess\":";
        writeComponents(out, std::span(excess).first(channels));
        out << '}';
    }

    // ------------------------------------------------------------------
    // Qualification: absolute error on the filtered spatial grid
    // ------------------------------------------------------------------

    struct SpatialErrors {
        std::vector<double> errors;
        Coordinates max_uv{};
        double sum{};
        double maximum{};

        void append(const double error, const Coordinates &uv) {
            if (errors.empty() or error > maximum) {
                maximum = error;
                max_uv = uv;
            }
            sum += error;
            errors.push_back(error);
        }

        void write(std::ostream &out) {
            out << "\"mae\":" << sum / static_cast<double>(errors.size()) << ",\"p99\":" << p99(errors)
                << ",\"max\":" << maximum << ",\"max_uv\":";
            writeComponents(out, max_uv);
        }
    };

    void writeSpatialTrial(
        std::ostream &out, const Level &level, const Level &next, const Role role, const double lod, const Level &tail,
        const std::span<const double> authored) {
        constexpr std::array offsets{
            Coordinates{0.5, 0.5},
            Coordinates{0.25, 0.25},
            Coordinates{0.25, 0.75},
            Coordinates{0.75, 0.25},
            Coordinates{0.75, 0.75},
        };
        const std::size_t count = level.size.pixels() * offsets.size();
        const std::size_t channels = role == Role::normal ? 3 : 4;
        std::array<SpatialErrors, 4> channel_errors;
        std::vector<double> angles;
        double squared_angle = 0;
        std::vector<SpatialErrors> roughness(role == Role::surface ? authored.size() : 0);
        const auto reference_tail = tail.reference.front()[1];
        const auto decoded_tail = tail.decoded.front()[1];

        for (auto &channel: std::span(channel_errors).first(channels)) {
            channel.errors.reserve(count);
        }
        if (role == Role::normal) {
            angles.reserve(count);
        }
        for (auto &error: roughness) {
            error.errors.reserve(count);
        }

        for (int y = 0; y < level.size.height; ++y) {
            for (int x = 0; x < level.size.width; ++x) {
                for (const auto &offset: offsets) {
                    const Coordinates uv{(x + offset[0]) / level.size.width, (y + offset[1]) / level.size.height};
                    const auto reference = filtered(level, next, false, uv[0], uv[1], lod, role);
                    const auto decoded = filtered(level, next, true, uv[0], uv[1], lod, role);
                    for (std::size_t channel = 0; channel < channels; ++channel) {
                        channel_errors[channel].append(std::abs(decoded[channel] - reference[channel]), uv);
                    }

                    if (role == Role::normal) {
                        const auto degrees = angle(reference, decoded);
                        angles.push_back(degrees);
                        squared_angle += degrees * degrees;
                    }
                    for (std::size_t i = 0; i < roughness.size(); ++i) {
                        const double expected = effectiveRoughness(reference[1], reference_tail, authored[i]);
                        const double actual = effectiveRoughness(decoded[1], decoded_tail, authored[i]);
                        roughness[i].append(std::abs(actual - expected), uv);
                    }
                }
            }
        }

        out << "{\"lod\":" << lod << ",\"sample_count\":" << count << ",\"channels\":[";
        for (std::size_t channel = 0; channel < channels; ++channel) {
            out << (channel == 0 ? "{" : ",{");
            channel_errors[channel].write(out);
            out << '}';
        }
        out << ']';

        if (role == Role::normal) {
            out << ",\"normal_absolute\":{\"rms\":" << std::sqrt(squared_angle / static_cast<double>(count))
                << ",\"p99\":" << p99(angles) << '}';
        }
        if (role == Role::surface) {
            out << ",\"roughness_filtered\":[";
            for (std::size_t i = 0; i < roughness.size(); ++i) {
                out << (i == 0 ? "{" : ",{") << "\"authored\":" << authored[i] << ',';
                roughness[i].write(out);
                out << '}';
            }
            out << ']';
        }
        out << '}';
    }

    void writeQualification(
        std::ostream &out, const Level &level, const Level &next, const Role role, const Level &tail,
        const std::span<const double> authored, const bool neutral_alpha) {
        const auto lods = std::span(kQualificationLods).first(&level == &next ? 1 : kQualificationLods.size());
        out << ",\"metrics_version\":2,\"qualification\":{\"seam_excess\":[";
        for (const double lod: lods) {
            out << (lod == 0 ? "{" : ",{") << "\"lod\":" << lod << ",\"x\":";
            writeBoundaryTrial(out, level, next, role, lod, true);
            out << ",\"y\":";
            writeBoundaryTrial(out, level, next, role, lod, false);
            out << '}';
        }

        out << "],\"absolute_spatial_error\":[";
        for (const double lod: lods) {
            if (lod != 0) {
                out << ',';
            }
            writeSpatialTrial(out, level, next, role, lod, tail, authored);
        }
        out << ']';

        if (role == Role::surface) {
            out << ",\"neutral_alpha_exact\":" << std::boolalpha << neutral_alpha;
        }
        out << '}';
    }

    // ------------------------------------------------------------------
    // Per-level JSON metrics
    // ------------------------------------------------------------------

    void writeLevel(
        std::ostream &out, const Level &level, const Level &next, const Role role, const Level &tail,
        const std::span<const double> authored, const bool neutral_alpha) {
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

        writeQualification(out, level, next, role, tail, authored, neutral_alpha);
        out << '}';
    }

    void writeMeasurements(
        std::ostream &out, const std::span<const Level> levels, const Role role,
        const std::span<const double> authored) {
        const auto opaque = [](const Sample &sample) { return sample[3] == 1.0; };
        const bool neutral_alpha = role == Role::surface and std::ranges::all_of(levels, [&](const Level &level) {
            return std::ranges::all_of(level.reference, opaque) and std::ranges::all_of(level.decoded, opaque);
        });

        out << std::setprecision(std::numeric_limits<double>::max_digits10) << '[';
        for (std::size_t i = 0; i < levels.size(); ++i) {
            if (i != 0) {
                out << ',';
            }
            writeLevel(
                out, levels[i], levels[std::min(i + 1, levels.size() - 1)], role, levels.back(), authored,
                neutral_alpha);
        }
        out << "]\n";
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

    void requireEmptyDirectory(const std::filesystem::path &directory, const std::string_view purpose) {
        std::filesystem::create_directories(directory);
        if (not std::filesystem::is_empty(directory)) {
            throw std::invalid_argument(std::string(purpose) + " directory is not empty: " + directory.string());
        }
    }

    void dumpLevels(const std::filesystem::path &directory, const std::span<const Level> levels, const Role role) {
        requireEmptyDirectory(directory, "level dump");

        for (const auto &level: levels) {
            const auto suffix = std::to_string(level.size.width) + 'x' + std::to_string(level.size.height) + ".rgba";
            dumpSamples(directory / ("reference_" + suffix), level.reference, role);
            dumpSamples(directory / ("decoded_" + suffix), level.decoded, role);
        }
    }

    // ------------------------------------------------------------------
    // Qualification controls
    // ------------------------------------------------------------------

    enum class Control {
        seam,
        interior,
        facet,
        green,
        alpha
    };

    bool selectedTexel(const Control control, const Extent size, const int x, const int y) {
        if (control == Control::seam) {
            return x == 0;
        }

        if (control == Control::interior) {
            const int bx = std::min(x, size.width - 1 - x) / 4;
            const int by = std::min(y, size.height - 1 - y) / 4;
            if (bx == 0 or by == 0) {
                return false;
            }

            // Reflect the checker at the tile centre so filtering preserves the seam.
            if (size.width == 16 and size.height == 16) {
                return (x / 4 + y / 4) % 2 == 0;
            }
            return (bx + by) % 2 == 0;
        }

        return x >= size.width / 4 and x < 3 * (size.width / 4) and y >= size.height / 4 and y < 3 * (size.height / 4);
    }

    void rotateControlNormal(
        const std::span<std::uint8_t> pixel, const std::uint8_t *const reference, const double cosine,
        const double sine) {
        const auto normal = roleValue(sampleBytes(reference, Role::normal), Role::normal);
        const auto horizontal = std::hypot(normal[0], normal[1]);
        const std::array<double, 3> tangent = horizontal == 0
                                                  ? std::array{1.0, 0.0, 0.0}
                                                  : std::array{-normal[1] / horizontal, normal[0] / horizontal, 0.0};
        for (std::size_t c = 0; c < tangent.size(); ++c) {
            const double value = std::clamp(normal[c] * cosine + tangent[c] * sine, -1.0, 1.0);
            pixel[c] = static_cast<std::uint8_t>(std::lround((value + 1.0) * 127.5));
        }
    }

    Bytes controlPixels(
        const Bytes &source, const Bytes &reference, const Extent size, const Role role, const Control control,
        const bool mild) {
        const int step = mild ? 16 : 96;
        const double radians = (mild ? 3.0 : 18.0) * std::numbers::pi / 180.0;
        const double cosine = std::cos(radians);
        const double sine = std::sin(radians);
        const std::size_t first = control == Control::green ? 1 : control == Control::alpha ? 3 : 0;
        const std::size_t end = first == 0 ? 3 : first + 1;

        Bytes result = source;
        for (int y = 0; y < size.height; ++y) {
            for (int x = 0; x < size.width; ++x) {
                if (not selectedTexel(control, size, x, y)) {
                    continue;
                }

                const auto offset = (static_cast<std::size_t>(y) * static_cast<std::size_t>(size.width) +
                                        static_cast<std::size_t>(x)) *
                                    4;
                auto pixel = std::span(result).subspan(offset, 4);
                if (role == Role::normal) {
                    rotateControlNormal(pixel, reference.data() + offset, cosine, sine);
                } else {
                    for (std::size_t c = first; c < end; ++c) {
                        pixel[c] = static_cast<std::uint8_t>(pixel[c] + (pixel[c] < 128 ? step : -step));
                    }
                }
            }
        }
        return result;
    }

    void writeControlMetrics(
        const std::filesystem::path &path, const std::span<const Level> levels, const Role role,
        const std::span<const double> authored) {
        std::ofstream stream(path, std::ios::binary | std::ios::noreplace);
        writeMeasurements(stream, levels, role, authored);
        stream.close();
        if (not stream) {
            throw std::runtime_error("could not write control metrics: " + path.string());
        }
    }

    void writeControlDds(
        const std::filesystem::path &path, const std::span<const Extent> sizes, const std::uint32_t dxgi,
        const Bytes &payload) {
        const auto header = ddsHeader(sizes, dxgi);
        std::ofstream stream(path, std::ios::binary | std::ios::noreplace);
        stream.write(reinterpret_cast<const char *>(header.data()), static_cast<std::streamsize>(header.size()));
        stream.write(reinterpret_cast<const char *>(payload.data()), static_cast<std::streamsize>(payload.size()));
        stream.close();
        if (not stream) {
            throw std::runtime_error("could not write control DDS: " + path.string());
        }
    }

    void qualify(
        const std::filesystem::path &directory, const Codec &selection, const std::span<const Extent> sizes,
        const Bytes &source, const std::span<const Bytes> references, const std::span<const double> authored) {
        constexpr std::array controls{
            std::pair{Control::seam, "seam"},
            std::pair{Control::interior, "interior"},
            std::pair{Control::facet, "facet"},
            std::pair{Control::green, "green"},
            std::pair{Control::alpha, "alpha"},
        };
        const auto size = sizes.front();
        if (size.width < 16 or size.height < 16) {
            throw std::invalid_argument("qualification controls need both extents at least 16 for interior blocks");
        }
        requireEmptyDirectory(directory, "qualification");

        const auto role = selection.role;
        const auto encoded = [&](const Bytes &input, const std::string &name) {
            const auto payload = forge::compressMipChain(input, size.width, size.height, role);
            writeControlDds(directory / (name + ".dds"), sizes, selection.dxgi, payload);
            auto levels = decodeLevels(selection, sizes, references, payload);
            writeControlMetrics(directory / (name + ".json"), levels, role, authored);
            return levels;
        };
        auto identity = encoded(source, "encoded_reference");
        for (auto &level: identity) {
            level.decoded = level.reference;
        }
        writeControlMetrics(directory / "reference.json", identity, role, authored);

        for (const auto &[control, name]: controls) {
            if ((control == Control::facet and role != Role::normal) or
                ((control == Control::green or control == Control::alpha) and role != Role::surface)) {
                continue;
            }

            for (const bool mild: {true, false}) {
                const auto input = controlPixels(source, references.front(), size, role, control, mild);
                encoded(input, std::string(name) + (mild ? "_mild" : "_visible"));
            }
        }
    }

    // ------------------------------------------------------------------
    // Measurement command
    // ------------------------------------------------------------------

    int measure(
        const std::span<char *> args, const std::optional<std::filesystem::path> &qualification = std::nullopt) {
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
        if (options.size() != (qualification ? 4u : 5u) or
            not options.contains("--role") or
            not options.contains("--width") or
            not options.contains("--height") or
            not options.contains("--source-rgba") or
            (qualification ? not dump.empty() : not options.contains("--dds"))) {
            if (qualification) {
                throw std::invalid_argument(
                    "usage: --qualify DIR --role color|normal|arh --width W --height H "
                    "--source-rgba FILE [--roughness VALUE ...]");
            }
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

        if (qualification) {
            const auto references = forge::generateMipLevels(source.data(), base.width, base.height, selection.role);
            qualify(*qualification, selection, sizes, source, references, authored);
            return 0;
        }

        const auto dds = readExact(options.at("--dds"), file_size);
        const auto header = ddsHeader(sizes, selection.dxgi);
        if (not std::ranges::equal(header, std::span(dds).first(kDdsHeaderSize))) {
            throw std::invalid_argument("DDS header does not match the requested role and mip chain");
        }

        const auto references = forge::generateMipLevels(source.data(), base.width, base.height, selection.role);
        const auto levels = decodeLevels(selection, sizes, references, std::span(dds).subspan(kDdsHeaderSize));
        writeMeasurements(std::cout, levels, selection.role, authored);

        if (std::cout and not dump.empty()) {
            dumpLevels(dump.mapped(), levels, selection.role);
        }

        return std::cout ? 0 : 1;
    }
}

int main(const int argc, char **argv) {
    if (argc > 1) {
        try {
            const std::string_view command(argv[1]);
            if (command == "--measure") {
                return measure(std::span(argv + 2, static_cast<std::size_t>(argc - 2)));
            }
            if (command == "--qualify" and argc > 2) {
                return measure(std::span(argv + 3, static_cast<std::size_t>(argc - 3)), std::filesystem::path(argv[2]));
            }
            throw std::invalid_argument("use --measure, --qualify DIR, or run without arguments for mip checks");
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
