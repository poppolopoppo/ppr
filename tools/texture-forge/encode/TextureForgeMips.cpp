#include "TextureForgeMips.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace forge {
    namespace {
        // ------------------------------------------------------------------
        // Separable filter footprints
        // ------------------------------------------------------------------

        using Bytes = std::vector<std::uint8_t>;
        using Levels = std::vector<Bytes>;

        template<typename Weight>
        struct Tap {
            std::size_t index;
            Weight weight;
        };

        template<typename Weight>
        using Axis = std::vector<std::vector<Tap<Weight>>>;

        template<typename Weight>
        Axis<Weight> areaAxis(const int source, const int target) {
            Axis<Weight> axis(static_cast<std::size_t>(target));
            for (std::size_t i = 0; i < axis.size(); ++i) {
                // Express edges in ticks of 1/target of a source pixel.
                const auto begin = static_cast<std::int64_t>(i) * source;
                const auto end = begin + source;
                const auto last = (end - 1) / target;
                for (auto j = begin / target; j <= last; ++j) {
                    const auto overlap = std::min(end, (j + 1) * target) - std::max(begin, j * target);
                    axis[i].push_back({static_cast<std::size_t>(j), static_cast<Weight>(overlap)});
                }
            }
            return axis;
        }

        double sinc(const double x) {
            if (x == 0.0) {
                return 1.0;
            }
            const double angle = std::numbers::pi * x;
            return std::sin(angle) / angle;
        }

        Axis<double> lanczosAxis(const int source, const int target) {
            Axis<double> axis(static_cast<std::size_t>(target));
            const double scale = static_cast<double>(source) / target;
            for (std::size_t i = 0; i < axis.size(); ++i) {
                if (source == target) {
                    axis[i].push_back({i, 1.0});
                    continue;
                }

                const double centre = (static_cast<double>(i) + 0.5) * scale - 0.5;
                const double radius = 3.0 * scale;
                const auto first = static_cast<std::int64_t>(std::ceil(centre - radius));
                const auto last = static_cast<std::int64_t>(std::floor(centre + radius));
                double total = 0.0;
                for (auto j = first; j <= last; ++j) {
                    const double x = (static_cast<double>(j) - centre) / scale;
                    if (std::abs(x) >= 3.0) {
                        continue;
                    }

                    const auto wrapped = ((j % source) + source) % source;
                    const double weight = sinc(x) * sinc(x / 3.0);
                    axis[i].push_back({static_cast<std::size_t>(wrapped), weight});
                    total += weight;
                }

                for (auto &tap: axis[i]) {
                    tap.weight /= total;
                }
            }
            return axis;
        }

        template<typename T, std::size_t N>
        std::vector<std::array<T, N>> resample(
            const std::span<const std::array<T, N>> base, const int width, const int height, const Axis<T> &horizontal,
            const Axis<T> &vertical) {
            const auto source_width = static_cast<std::size_t>(width);
            const auto source_height = static_cast<std::size_t>(height);
            const auto target_width = horizontal.size();
            std::vector<std::array<T, N>> rows(target_width * source_height);
            for (std::size_t y = 0; y < source_height; ++y) {
                for (std::size_t x = 0; x < target_width; ++x) {
                    auto &pixel = rows[y * target_width + x];
                    for (const auto &tap: horizontal[x]) {
                        const auto &sample = base[y * source_width + tap.index];
                        for (std::size_t c = 0; c < N; ++c) {
                            pixel[c] += sample[c] * tap.weight;
                        }
                    }
                }
            }

            std::vector<std::array<T, N>> result(target_width * vertical.size());
            for (std::size_t y = 0; y < vertical.size(); ++y) {
                for (const auto &tap: vertical[y]) {
                    for (std::size_t x = 0; x < target_width; ++x) {
                        auto &pixel = result[y * target_width + x];
                        const auto &sample = rows[tap.index * target_width + x];
                        for (std::size_t c = 0; c < N; ++c) {
                            pixel[c] += sample[c] * tap.weight;
                        }
                    }
                }
            }
            return result;
        }

        template<typename Render>
        void appendLowerLevels(Levels &levels, int width, int height, Render render) {
            while (width > 1 or height > 1) {
                width = std::max(1, width / 2);
                height = std::max(1, height / 2);
                levels.push_back(render(width, height));
            }
        }

        std::uint8_t quantize(const double value) {
            return static_cast<std::uint8_t>(std::floor(std::clamp(value, 0.0, 1.0) * 255.0 + 0.5));
        }

        // ------------------------------------------------------------------
        // Periodic colour filtering
        // ------------------------------------------------------------------

        double fromSrgb(const double value) {
            return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
        }

        double toSrgb(const double value) {
            return value <= 0.0031308 ? value * 12.92 : 1.055 * std::pow(value, 1.0 / 2.4) - 0.055;
        }

        using LinearPixel = std::array<double, 4>;

        std::vector<LinearPixel> premultiply(const std::span<const std::uint8_t> bytes) {
            std::array<double, 256> linear{};
            for (std::size_t i = 0; i < linear.size(); ++i) {
                linear[i] = fromSrgb(static_cast<double>(i) / 255.0);
            }

            std::vector<LinearPixel> result;
            result.reserve(bytes.size() / 4);
            for (std::size_t i = 0; i < bytes.size(); i += 4) {
                const double alpha = bytes[i + 3] / 255.0;
                result.push_back(
                    {linear[bytes[i]] * alpha, linear[bytes[i + 1]] * alpha, linear[bytes[i + 2]] * alpha, alpha});
            }
            return result;
        }

        Bytes encodeColour(const std::span<const LinearPixel> pixels) {
            Bytes result;
            result.reserve(pixels.size() * 4);
            for (const auto &pixel: pixels) {
                const double alpha = std::clamp(pixel[3], 0.0, 1.0);
                for (std::size_t c = 0; c < 3; ++c) {
                    const double straight = alpha <= 1e-8 ? 0.0 : std::clamp(pixel[c], 0.0, alpha) / alpha;
                    result.push_back(quantize(toSrgb(straight)));
                }
                result.push_back(quantize(alpha));
            }
            return result;
        }

        // ------------------------------------------------------------------
        // Independent area-filtered surface channels
        // ------------------------------------------------------------------

        using SurfacePixel = std::array<std::uint64_t, 4>;

        void appendSurfaceLevels(
            Levels &levels, const std::span<const std::uint8_t> bytes, const int width, const int height) {
            const auto area = static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
            if (area > std::numeric_limits<std::uint64_t>::max() / 256) {
                throw std::length_error("surface extent exceeds the area accumulator");
            }

            std::vector<SurfacePixel> source;
            source.reserve(bytes.size() / 4);
            for (std::size_t i = 0; i < bytes.size(); i += 4) {
                source.push_back({bytes[i], bytes[i + 1], bytes[i + 2], bytes[i + 3]});
            }

            appendLowerLevels(levels, width, height, [&](const int w, const int h) {
                const auto sums = resample<std::uint64_t, 4>(
                    source, width, height, areaAxis<std::uint64_t>(width, w), areaAxis<std::uint64_t>(height, h));
                Bytes result;
                result.reserve(sums.size() * 4);
                for (const auto &pixel: sums) {
                    for (const auto sum: pixel) {
                        result.push_back(static_cast<std::uint8_t>((sum + area / 2) / area));
                    }
                }
                return result;
            });
        }

        // ------------------------------------------------------------------
        // Unit vectors and upper-hemisphere octahedral encoding
        // ------------------------------------------------------------------

        constexpr detail::Normal kFlatNormal{0.0, 0.0, 1.0};

        detail::Normal normalize(const detail::Normal &normal) {
            const double length = std::hypot(normal[0], normal[1], normal[2]);
            if (length == 0.0 or normal[2] < 0.0) {
                return kFlatNormal;
            }
            return {normal[0] / length, normal[1] / length, normal[2] / length};
        }

        std::vector<detail::Normal> decodeNormals(const std::span<const std::uint8_t> bytes) {
            std::vector<detail::Normal> normals;
            normals.reserve(bytes.size() / 4);
            for (std::size_t i = 0; i < bytes.size(); i += 4) {
                if (bytes[i] == 128 and bytes[i + 1] == 128 and bytes[i + 2] == 255) {
                    normals.push_back(kFlatNormal);
                    continue;
                }

                normals.push_back(normalize(
                    {bytes[i] * (2.0 / 255.0) - 1.0, bytes[i + 1] * (2.0 / 255.0) - 1.0,
                        bytes[i + 2] * (2.0 / 255.0) - 1.0}));
            }
            return normals;
        }

        Bytes encodeNormals(const std::span<const detail::Normal> normals) {
            Bytes result;
            result.reserve(normals.size() * 4);
            for (const auto &normal: normals) {
                const double norm = std::abs(normal[0]) + std::abs(normal[1]) + normal[2];
                result.push_back(quantize(0.5 * (normal[0] / norm + 1.0)));
                result.push_back(quantize(0.5 * (normal[1] / norm + 1.0)));
                result.push_back(0);
                result.push_back(0);
            }
            return result;
        }
    }

    // ------------------------------------------------------------------
    // Complete chains from the original input extent
    // ------------------------------------------------------------------

    std::vector<detail::Normal> detail::filterNormals(
        const std::span<const Normal> base, const int width, const int height, const int target_width,
        const int target_height) {
        auto normals = resample<double, 3>(
            base, width, height, areaAxis<double>(width, target_width), areaAxis<double>(height, target_height));
        for (auto &normal: normals) {
            normal = normalize(normal);
        }
        return normals;
    }

    Levels generateMipLevels(const std::uint8_t *const base, const int width, const int height, const Role role) {
        if (base == nullptr or width <= 0 or height <= 0) {
            throw std::invalid_argument("mip generation requires nonempty RGBA8 input");
        }
        const auto area = static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
        if (area > std::numeric_limits<std::size_t>::max() / 4) {
            throw std::length_error("RGBA8 extent exceeds the addressable range");
        }

        const std::span<const std::uint8_t> bytes(base, static_cast<std::size_t>(area) * 4);
        Levels levels;
        switch (role) {
            case Role::colour: {
                levels.emplace_back(bytes.begin(), bytes.end());
                const auto source = premultiply(bytes);
                appendLowerLevels(levels, width, height, [&](const int w, const int h) {
                    return encodeColour(
                        resample<double, 4>(source, width, height, lanczosAxis(width, w), lanczosAxis(height, h)));
                });
                break;
            }
            case Role::normal: {
                const auto source = decodeNormals(bytes);
                levels.push_back(encodeNormals(source));
                appendLowerLevels(levels, width, height, [&](const int w, const int h) {
                    return encodeNormals(detail::filterNormals(source, width, height, w, h));
                });
                break;
            }
            case Role::surface:
                levels.emplace_back(bytes.begin(), bytes.end());
                appendSurfaceLevels(levels, bytes, width, height);
                break;
        }
        return levels;
    }
}
