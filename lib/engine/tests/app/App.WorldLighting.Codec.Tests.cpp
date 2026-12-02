module;

#include "pP/Macros.h"
#include "pP/UnitTest.h"
#include "../../app/renderer/App.Renderer.Binary16.h"
#include <slang.h>
#include <slang-rhi.h>

module engine.tests.app;

import std;
import engine.core;
import engine.app;
import engine.math;
import engine.shader;
import engine.rhi;

namespace pP::tests::detail::WorldLightingCodec {
    using lighting::CH;
    using lighting::Interval;
    using lighting::PackedCH;
    using lighting::PackedInterval;
    using lighting::SourceMaterial;
    using lighting::kThermalLutBytes;
    using lighting::kThermalLutMaxKelvin;
    using lighting::kThermalLutMinKelvin;
    using lighting::kThermalLutRows;
    using lighting::kThermalLutStride;
    using lighting::lastTraceFrame;
    using lighting::makeSourceMaterial;
    using lighting::packCell;
    using lighting::packCH;
    using lighting::packInterval;
    using lighting::packRGB9E5;
    using lighting::unpackCH;
    using lighting::unpackInterval;
    using lighting::unpackRGB9E5;

    // ------------------------------------------------------------------
    // frozen binary64 colour reference
    // ------------------------------------------------------------------
    // The same pinned 360-830 nm CIE 1931 2-degree rows the offline generator
    // consumes. This file is an independent transcription used only to check
    // the committed table; it is not a runtime asset.

    struct CieSample {
        double m_wavelength_nm;
        double m_x;
        double m_y;
        double m_z;
    };

    inline constexpr CieSample kCieSamples[] = {
#include "../../../../third_party/CIE/CIE_xyz_1931_2deg_reference.inc"
    };

    static_assert(std::size(kCieSamples) == 471u);
    static_assert(kCieSamples[0].m_wavelength_nm == 360.0 and kCieSamples[470].m_wavelength_nm == 830.0);

    inline constexpr double kPlanckH = 6.62607015e-34;
    inline constexpr double kPlanckC = 299792458.0;
    inline constexpr double kBoltzmann = 1.380649e-23;
    inline constexpr double kNanometre = 1e-9;
    inline constexpr double kExponentCutoff = 700.0;
    inline constexpr double kCalibrationKelvin = 6500.0;

    struct RgbReference {
        double m_r, m_g, m_b;
    };

    [[nodiscard]] double planckRadiance(const double wavelength_m, const double kelvin) noexcept {
        if (kelvin <= 0.0) {
            return 0.0;
        }

        const double exponent = kPlanckH * kPlanckC / (wavelength_m * kBoltzmann * kelvin);
        if (exponent > kExponentCutoff) {
            return 0.0;
        }

        return 2.0 * kPlanckH * kPlanckC * kPlanckC / (std::pow(wavelength_m, 5.0) * std::expm1(exponent));
    }

    [[nodiscard]] std::array<double, 3u> integrateXyz(const double kelvin) noexcept {
        std::array<double, 3u> xyz{};
        if (kelvin <= 0.0) {
            return xyz;
        }

        for (std::size_t index = 0u; index < std::size(kCieSamples); ++index) {
            const CieSample &sample = kCieSamples[index];
            const double weight = index == 0u or index + 1u == std::size(kCieSamples) ? 0.5 : 1.0;
            const double scale = planckRadiance(sample.m_wavelength_nm * kNanometre, kelvin) * weight * kNanometre;
            xyz[0] += scale * sample.m_x;
            xyz[1] += scale * sample.m_y;
            xyz[2] += scale * sample.m_z;
        }

        return xyz;
    }

    [[nodiscard]] RgbReference linearSrgb(const std::array<double, 3u> &xyz) noexcept {
        if (xyz[0] == 0.0 and xyz[1] == 0.0 and xyz[2] == 0.0) {
            return {};
        }

        std::array<double, 3u> linear{
            (std::max) (3.2406 * xyz[0] - 1.5372 * xyz[1] - 0.4986 * xyz[2], 0.0),
            (std::max) (-0.9689 * xyz[0] + 1.8758 * xyz[1] + 0.0415 * xyz[2], 0.0),
            (std::max) (0.0557 * xyz[0] - 0.2040 * xyz[1] + 1.0570 * xyz[2], 0.0)};

        const double luminance = 0.2126 * linear[0] + 0.7152 * linear[1] + 0.0722 * linear[2];
        if (luminance <= 0.0) {
            return {};
        }

        const double scale = xyz[1] / luminance;
        return {linear[0] * scale, linear[1] * scale, linear[2] * scale};
    }

    [[nodiscard]] double calibrationY() noexcept {
        static const double reference = integrateXyz(kCalibrationKelvin)[1];
        return reference;
    }

    [[nodiscard]] RgbReference engineReference(const double kelvin) noexcept {
        if (kelvin <= 0.0) {
            return {};
        }

        const RgbReference rgb = linearSrgb(integrateXyz(kelvin));
        const double reference = calibrationY();
        return {rgb.m_r / reference, rgb.m_g / reference, rgb.m_b / reference};
    }

    [[nodiscard]] double referenceLuminance(const RgbReference &rgb) noexcept {
        return 0.2126 * rgb.m_r + 0.7152 * rgb.m_g + 0.0722 * rgb.m_b;
    }

    // ------------------------------------------------------------------
    // CPU codec values
    // ------------------------------------------------------------------

    [[nodiscard]] Interval makeInterval(
        const float red, const float green, const float blue, const float transmittance) {
        Interval value{};
        value.m_radiance = float3{red, green, blue};
        value.m_transmittance = transmittance;
        return value;
    }

    [[nodiscard]] CH zeroCH() {
        CH value{};
        for (float3 &coefficient: value.m_coefficients) {
            coefficient = float3{zero_v};
        }
        return value;
    }

    [[nodiscard]] u16 intervalHalf(const PackedInterval &value, const u32 word, const bool high) noexcept {
        const u32 raw = word == 0u ? value.m_rg : value.m_bt;
        return static_cast<u16>((raw >> (high ? 16u : 0u)) & 0xffffu);
    }

    [[nodiscard]] float halfValue(const u16 bits) noexcept {
        return unpackInterval(PackedInterval{static_cast<u32>(bits), 0u}).m_radiance.x;
    }

    // ------------------------------------------------------------------
    // codec contracts
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (record_sizes_and_exact_zero_encoding) {
        static_assert(sizeof(PackedInterval) == 8u, "coarse interval stride");
        static_assert(sizeof(PackedCH) == 32u, "fine CH stride");
        static_assert(sizeof(lighting::PackedFeedbackCH) == 28u, "six-AC feedback stride");
        static_assert(lighting::kFineCHBytes == 7u * 1024u * 1024u);
        static_assert(sizeof(SourceMaterial) == 8u, "source material stride");
        static_assert(PPR_OFFSETOF(PackedInterval, m_bt) == 4u);
        static_assert(PPR_OFFSETOF(SourceMaterial, m_diffuse) == 4u);

        PPR_TEST_ASSERT(packCell(0u, 1234.5) == 0u);
        // Empty cells carry no meaningful temperature: material zero is the
        // canonical all-zero word even if a stale temperature is supplied.
        PPR_TEST_ASSERT(packCell(0u, -1.0) == 0u);

        const auto zero_rgb = packRGB9E5(float3{zero_v});
        PPR_TEST_ASSERT(zero_rgb.has_value() and *zero_rgb == 0u);

        const auto zero_interval = packInterval(makeInterval(0.0f, 0.0f, 0.0f, 0.0f));
        PPR_TEST_ASSERT(zero_interval.has_value() and zero_interval->m_rg == 0u and zero_interval->m_bt == 0u);

        const auto zero_ch = packCH(zeroCH());
        PPR_TEST_ASSERT(zero_ch.has_value());
        for (const u32 word: zero_ch->m_words) {
            PPR_TEST_ASSERT(word == 0u);
        }

        const auto zero_material = makeSourceMaterial(
            float3{zero_v}, 0.0, float3{zero_v}, float3{1.0f, 1.0f, 1.0f}, 0.0f);
        PPR_TEST_ASSERT(
            zero_material.has_value() and zero_material->m_emission == 0u and zero_material->m_diffuse == 0u);

        const auto decoded_interval = unpackInterval(PackedInterval{});
        PPR_TEST_ASSERT(
            decoded_interval.m_radiance.x == 0.0f and
            decoded_interval.m_radiance.y == 0.0f and
            decoded_interval.m_radiance.z == 0.0f and
            decoded_interval.m_transmittance == 0.0f);
        PPR_TEST_ASSERT(unpackRGB9E5(0u).x == 0.0f and unpackRGB9E5(0u).y == 0.0f and unpackRGB9E5(0u).z == 0.0f);
    };

    // ------------------------------------------------------------------
    // binary16 rounding and interval range
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (interval_half_rounding_ties_subnormals_and_maximum) {
        const auto encode = [](const float value) -> Expected<PackedInterval> {
            return packInterval(makeInterval(value, 0.0f, 0.0f, 1.0f));
        };

        // Nearest/ties-to-even: both exact midpoints select the even neighbour.
        const auto tie_low = encode(1.00048828125f);
        PPR_TEST_ASSERT(tie_low.has_value() and intervalHalf(*tie_low, 0u, false) == 0x3c00u);
        const auto tie_high = encode(1.00146484375f);
        PPR_TEST_ASSERT(tie_high.has_value() and intervalHalf(*tie_high, 0u, false) == 0x3c02u);

        const auto min_subnormal = encode(std::ldexp(1.0f, -24));
        PPR_TEST_ASSERT(min_subnormal.has_value() and intervalHalf(*min_subnormal, 0u, false) == 0x0001u);
        PPR_TEST_ASSERT(halfValue(0x0001u) == std::ldexp(1.0f, -24));

        const auto half_min_subnormal = encode(std::ldexp(1.0f, -25));
        PPR_TEST_ASSERT(half_min_subnormal.has_value() and intervalHalf(*half_min_subnormal, 0u, false) == 0x0000u);
        const auto three_halves = encode(std::ldexp(3.0f, -25));
        PPR_TEST_ASSERT(three_halves.has_value() and intervalHalf(*three_halves, 0u, false) == 0x0002u);
        PPR_TEST_ASSERT(halfValue(0x0002u) == std::ldexp(1.0f, -23));

        const auto smallest_normal = encode(std::ldexp(1.0f, -14));
        PPR_TEST_ASSERT(smallest_normal.has_value() and intervalHalf(*smallest_normal, 0u, false) == 0x0400u);
        const auto maximum = encode(65504.0f);
        PPR_TEST_ASSERT(maximum.has_value() and intervalHalf(*maximum, 0u, false) == 0x7bffu);
        PPR_TEST_ASSERT(halfValue(0x7bffu) == 65504.0f);

        const auto over_maximum = encode(65504.5f);
        PPR_TEST_ASSERT(not over_maximum.has_value() and over_maximum.error() == std::errc::result_out_of_range);

        const auto negative = encode(-1.0f);
        PPR_TEST_ASSERT(not negative.has_value() and negative.error() == std::errc::invalid_argument);
        const auto not_a_number = encode(std::numeric_limits<float>::quiet_NaN());
        PPR_TEST_ASSERT(not not_a_number.has_value() and not_a_number.error() == std::errc::invalid_argument);
        const auto infinity = encode(std::numeric_limits<float>::infinity());
        PPR_TEST_ASSERT(not infinity.has_value() and infinity.error() == std::errc::invalid_argument);

        const auto bad_transmittance = packInterval(makeInterval(1.0f, 1.0f, 1.0f, 1.5f));
        PPR_TEST_ASSERT(not bad_transmittance.has_value());
        const auto nan_transmittance = packInterval(
            makeInterval(1.0f, 1.0f, 1.0f, std::numeric_limits<float>::quiet_NaN()));
        PPR_TEST_ASSERT(not nan_transmittance.has_value());

        _.log(
            std::format(
                "WORLD_LIGHTING_CODEC interval_half=0x{:04x},0x{:04x},0x{:04x} max=0x{:04x}",
                intervalHalf(*tie_low, 0u, false), intervalHalf(*tie_high, 0u, false),
                intervalHalf(*min_subnormal, 0u, false), intervalHalf(*maximum, 0u, false)));
    };

    // ------------------------------------------------------------------
    // RGB9E5 rounding, exponent selection and range
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (rgb9e5_exponent_boundaries_ties_and_range) {
        PPR_TEST_ASSERT(*packRGB9E5(float3{zero_v}) == 0u);

        const auto one = packRGB9E5(float3{1.0f, 1.0f, 1.0f});
        PPR_TEST_ASSERT(one.has_value() and ((*one >> 27u) & 0x1fu) == 16u);
        PPR_TEST_ASSERT(
            (*one & 0x1ffu) == 256u and ((*one >> 9u) & 0x1ffu) == 256u and ((*one >> 18u) & 0x1ffu) == 256u);
        PPR_TEST_ASSERT(unpackRGB9E5(*one).x == 1.0f and unpackRGB9E5(*one).y == 1.0f and unpackRGB9E5(*one).z == 1.0f);

        const auto maximum = packRGB9E5(float3{65408.0f, 65408.0f, 65408.0f});
        PPR_TEST_ASSERT(maximum.has_value() and ((*maximum >> 27u) & 0x1fu) == 31u);
        PPR_TEST_ASSERT((*maximum & 0x1ffu) == 511u);
        PPR_TEST_ASSERT(
            unpackRGB9E5(*maximum).x == 65408.0f and
            unpackRGB9E5(*maximum).y == 65408.0f and
            unpackRGB9E5(*maximum).z == 65408.0f);

        const auto over_maximum = packRGB9E5(float3{65408.5f, 0.0f, 0.0f});
        PPR_TEST_ASSERT(not over_maximum.has_value() and over_maximum.error() == std::errc::result_out_of_range);

        // Ties round up for the unsigned shared-exponent codec.
        const auto tie_up = packRGB9E5(float3{std::ldexp(1.0f, -25), 0.0f, 0.0f});
        PPR_TEST_ASSERT(tie_up.has_value() and *tie_up == 1u);
        PPR_TEST_ASSERT(unpackRGB9E5(*tie_up).x == std::ldexp(1.0f, -24));
        const auto tie_two = packRGB9E5(float3{3.0f * std::ldexp(1.0f, -25), 0.0f, 0.0f});
        PPR_TEST_ASSERT(tie_two.has_value() and (*tie_two & 0x1ffu) == 2u);

        // A tiny positive value legitimately quantizes to zero.
        PPR_TEST_ASSERT(*packRGB9E5(float3{1.0e-9f, 0.0f, 0.0f}) == 0u);

        const auto five_eleven = packRGB9E5(float3{511.0f, 0.0f, 0.0f});
        PPR_TEST_ASSERT(five_eleven.has_value() and ((*five_eleven >> 27u) & 0x1fu) == 24u);
        PPR_TEST_ASSERT(unpackRGB9E5(*five_eleven).x == 511.0f);

        const auto negative = packRGB9E5(float3{-1.0f, 0.0f, 0.0f});
        PPR_TEST_ASSERT(not negative.has_value() and negative.error() == std::errc::invalid_argument);
        const auto not_a_number = packRGB9E5(float3{std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f});
        PPR_TEST_ASSERT(not not_a_number.has_value() and not_a_number.error() == std::errc::invalid_argument);
        const auto infinity = packRGB9E5(float3{std::numeric_limits<float>::infinity(), 0.0f, 0.0f});
        PPR_TEST_ASSERT(not infinity.has_value() and infinity.error() == std::errc::invalid_argument);

        _.log(
            std::format("WORLD_LIGHTING_CODEC rgb9e5_one=0x{:08x} max=0x{:08x} tie=0x{:08x}", *one, *maximum, *tie_up));
    };

    // ------------------------------------------------------------------
    // signed AC endpoints, zero scale and DC range
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (display_ch_encodes_half_dc_and_little_endian_bf16_ac) {
        CH source{};
        source.m_coefficients[0] = float3{1.0f, 0.5f, 0.25f};
        source.m_coefficients[1] = float3{-127.0f, 0.5f, -1.5f};
        source.m_coefficients[2] = float3{2.5f, 0.0f, 0.0f};
        source.m_coefficients[6] = float3{10.0f, -10.0f, 3.0f};
        source.m_coefficients[8] = float3{254.0f, 0.0f, 0.0f};

        const auto display = lighting::packDisplayCH(source);
        PPR_TEST_ASSERT(display.has_value());
        PPR_TEST_ASSERT(display->m_dc.m_channels == (std::array<u16, 4u>{0x3c00u, 0x3800u, 0x3400u, 0u}));
        PPR_TEST_ASSERT(display->m_ac.m_words == (std::array<u32, 5u>{0x02fe0081u, 0u, 0u, 0x0a000000u, 0x3f8003f6u}));

        const CH decoded = lighting::unpackDisplayCH(display->m_dc, display->m_ac);
        PPR_TEST_ASSERT(decoded.m_coefficients[0].x == 1.0f);
        PPR_TEST_ASSERT(decoded.m_coefficients[0].y == 0.5f);
        PPR_TEST_ASSERT(decoded.m_coefficients[0].z == 0.25f);
        PPR_TEST_ASSERT(decoded.m_coefficients[1].x == -127.0f);
        PPR_TEST_ASSERT(decoded.m_coefficients[6].y == -10.0f);
        PPR_TEST_ASSERT(decoded.m_coefficients[8].x == 0.0f);
    };

    PPR_UNIT_TEST (display_ch_quantizes_ac_with_its_stored_step) {
        CH source{};
        source.m_coefficients[1] = float3{1.0f, 0.5f, -0.5f};

        // The BF16 step rounds down from 1/127. This puts both half-amplitude
        // values above the halfway magnitude used by the signed quantizer.
        const auto display = lighting::packDisplayCH(source);
        PPR_TEST_ASSERT(display.has_value());
        PPR_TEST_ASSERT(display->m_ac.m_words[0] == 0x00c0407fu);
        PPR_TEST_ASSERT(display->m_ac.m_words[4] == 0x3c010000u);

        source.m_coefficients[1] = float3{std::numeric_limits<float>::denorm_min(), 0.0f, 0.0f};
        const auto tiny = lighting::packDisplayCH(source);
        PPR_TEST_ASSERT(tiny.has_value());
        PPR_TEST_ASSERT(tiny->m_ac.m_words == (std::array<u32, 5u>{}));
    };

    PPR_UNIT_TEST (display_ch_preserves_direct_half_extrema_and_admission) {
        // Each visible channel keeps its own binary16 exponent, so weak green
        // and blue survive a bright red. Alpha is positive zero: no channel
        // reads luminance any more.
        CH source{};
        source.m_coefficients[0] = float3{32.0f, 0.025f, 0.004f};
        const auto weak = lighting::packDisplayCH(source);
        PPR_TEST_ASSERT(weak.has_value());
        PPR_TEST_ASSERT(weak->m_dc.m_channels == (std::array<u16, 4u>{0x5000u, 0x2666u, 0x1c19u, 0u}));

        source.m_coefficients[0] = float3{0x1p-24f, 0.0f, 0.0f};
        const auto tiny = lighting::packDisplayCH(source);
        PPR_TEST_ASSERT(tiny.has_value() and tiny->m_dc.m_channels[0] == 0x0001u);

        // Binary16 nearest/ties-to-even at a binade boundary.
        source.m_coefficients[0] = float3{1.0f + 0x1p-11f, 1.0f + 3.0f * 0x1p-11f, 0.0f};
        const auto ties = lighting::packDisplayCH(source);
        PPR_TEST_ASSERT(ties.has_value());
        PPR_TEST_ASSERT(ties->m_dc.m_channels == (std::array<u16, 4u>{0x3c00u, 0x3c02u, 0u, 0u}));

        source.m_coefficients[0] = float3{65408.0f, 65408.0f, 65408.0f};
        const auto bright = lighting::packDisplayCH(source);
        PPR_TEST_ASSERT(bright.has_value());
        PPR_TEST_ASSERT(bright->m_dc.m_channels == (std::array<u16, 4u>{0x7bfcu, 0x7bfcu, 0x7bfcu, 0u}));

        source.m_coefficients[0].x = 65409.0f;
        const auto over = lighting::packDisplayCH(source);
        PPR_TEST_ASSERT(not over.has_value() and over.error() == std::errc::result_out_of_range);

        source.m_coefficients[0].x = -1.0f;
        const auto negative = lighting::packDisplayCH(source);
        PPR_TEST_ASSERT(not negative.has_value() and negative.error() == std::errc::invalid_argument);

        source.m_coefficients[0].x = std::numeric_limits<float>::quiet_NaN();
        const auto invalid = lighting::packDisplayCH(source);
        PPR_TEST_ASSERT(not invalid.has_value() and invalid.error() == std::errc::invalid_argument);
    };

    PPR_UNIT_TEST (ch_signed_ac_endpoints_scale_zero_and_dc_range) {
        CH positive = zeroCH();
        positive.m_coefficients[0] = float3{1.0f, 1.0f, 1.0f};
        positive.m_coefficients[1] = float3{127.0f, 0.0f, 0.0f};
        const auto packed_positive = packCH(positive);
        PPR_TEST_ASSERT(packed_positive.has_value());
        // max(abs(AC)) is 127, so scale is 1.0 and the endpoint byte is +127.
        PPR_TEST_ASSERT(std::bit_cast<float>(packed_positive->m_words[1]) == 1.0f);
        PPR_TEST_ASSERT(((packed_positive->m_words[2] >> 0u) & 0xffu) == 127u);
        const CH decoded_positive = unpackCH(*packed_positive);
        PPR_TEST_ASSERT(decoded_positive.m_coefficients[0].x == 1.0f);
        PPR_TEST_ASSERT(decoded_positive.m_coefficients[1].x == 127.0f);
        PPR_TEST_ASSERT(decoded_positive.m_coefficients[1].y == 0.0f);

        CH negative = zeroCH();
        negative.m_coefficients[1] = float3{-127.0f, 0.0f, 0.0f};
        const auto packed_negative = packCH(negative);
        PPR_TEST_ASSERT(packed_negative.has_value());
        PPR_TEST_ASSERT(((packed_negative->m_words[2] >> 0u) & 0xffu) == 0x81u);
        PPR_TEST_ASSERT(((packed_negative->m_words[2] >> 0u) & 0xffu) != 0x80u);
        PPR_TEST_ASSERT(unpackCH(*packed_negative).m_coefficients[1].x == -127.0f);

        for (u32 index = 2u; index < packed_negative->m_words.size(); ++index) {
            const u32 word = packed_negative->m_words[index];
            for (u32 byte = 0u; byte < 4u; ++byte) {
                PPR_TEST_ASSERT(((word >> (byte * 8u)) & 0xffu) != 0x80u);
            }
        }

        const auto zero_ac = packCH(zeroCH());
        PPR_TEST_ASSERT(zero_ac.has_value());
        PPR_TEST_ASSERT(zero_ac->m_words[0] == 0u and zero_ac->m_words[1] == 0u);
        for (u32 index = 2u; index < zero_ac->m_words.size(); ++index) {
            PPR_TEST_ASSERT(zero_ac->m_words[index] == 0u);
        }

        // Nonzero AC whose FP32 scale underflows encodes zero AC, not an error.
        CH underflow = zeroCH();
        underflow.m_coefficients[1] = float3{std::numeric_limits<float>::denorm_min(), 0.0f, 0.0f};
        const auto packed_underflow = packCH(underflow);
        PPR_TEST_ASSERT(packed_underflow.has_value());
        PPR_TEST_ASSERT(packed_underflow->m_words[1] == 0u);
        for (u32 index = 2u; index < packed_underflow->m_words.size(); ++index) {
            PPR_TEST_ASSERT(packed_underflow->m_words[index] == 0u);
        }

        CH out_of_range = zeroCH();
        out_of_range.m_coefficients[0] = float3{65409.0f, 0.0f, 0.0f};
        const auto packed_out_of_range = packCH(out_of_range);
        PPR_TEST_ASSERT(
            not packed_out_of_range.has_value() and packed_out_of_range.error() == std::errc::result_out_of_range);

        CH not_a_number = zeroCH();
        not_a_number.m_coefficients[3] = float3{std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f};
        const auto packed_not_a_number = packCH(not_a_number);
        PPR_TEST_ASSERT(
            not packed_not_a_number.has_value() and packed_not_a_number.error() == std::errc::invalid_argument);

        // Mixed signs and magnitudes round-trip through the shared scale.
        CH mixed = zeroCH();
        mixed.m_coefficients[1] = float3{2.0f, -1.0f, 0.25f};
        mixed.m_coefficients[5] = float3{-0.5f, 0.125f, 0.0f};
        const auto packed_mixed = packCH(mixed);
        PPR_TEST_ASSERT(packed_mixed.has_value());
        const CH decoded_mixed = unpackCH(*packed_mixed);
        for (u32 coefficient = 1u; coefficient < 9u; ++coefficient) {
            const float3 expected = mixed.m_coefficients[coefficient];
            const float3 actual = decoded_mixed.m_coefficients[coefficient];
            const float tolerance = std::abs(std::bit_cast<float>(packed_mixed->m_words[1])) * 0.5f;
            PPR_TEST_ASSERT(std::abs(expected.x - actual.x) <= tolerance + 1.0e-6f);
            PPR_TEST_ASSERT(std::abs(expected.y - actual.y) <= tolerance + 1.0e-6f);
            PPR_TEST_ASSERT(std::abs(expected.z - actual.z) <= tolerance + 1.0e-6f);
        }

        _.log(
            std::format(
                "WORLD_LIGHTING_CODEC ch_endpoint_positive={} ch_endpoint_negative={} ch_zero_scale=true",
                decoded_positive.m_coefficients[1].x, unpackCH(*packed_negative).m_coefficients[1].x));
    };

    // ------------------------------------------------------------------
    // six-AC feedback contract and generic-codec equivalence
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (feedback_ch_rejects_live_order_four_and_preserves_six_ac_bits) {
        for (const float amplitude: {0.0f, 127.0f, 0.135f, 12000.0f}) {
            CH source{};
            source.m_coefficients[0] = float3{1.0f, 0.5f, 0.25f};
            for (u32 coefficient = 1u; coefficient <= 6u; ++coefficient) {
                source.m_coefficients[coefficient] = float3{
                    amplitude * float(coefficient) / 6.0f, -amplitude * float(coefficient) / 7.0f,
                    amplitude * float(7u - coefficient) / 8.0f};
            }

            const auto generic = packCH(source);
            const auto feedback = lighting::packFeedbackCH(source);
            PPR_TEST_ASSERT(generic.has_value() and feedback.has_value());
            for (u32 word = 0u; word < feedback->m_words.size(); ++word) {
                PPR_TEST_ASSERT(feedback->m_words[word] == generic->m_words[word]);
            }
            PPR_TEST_ASSERT((feedback->m_words.back() & 0xffff0000u) == 0u);

            const CH expected = unpackCH(*generic);
            auto padded = *feedback;
            padded.m_words.back() |= 0xffff0000u;
            const CH actual = lighting::unpackFeedbackCH(padded);
            for (u32 coefficient = 0u; coefficient < 9u; ++coefficient) {
                for (u32 channel = 0u; channel < 3u; ++channel) {
                    PPR_TEST_ASSERT(
                        std::bit_cast<u32>(actual.m_coefficients[coefficient][channel]) ==
                        std::bit_cast<u32>(expected.m_coefficients[coefficient][channel]));
                }
            }
        }

        for (u32 coefficient = 7u; coefficient <= 8u; ++coefficient) {
            for (u32 channel = 0u; channel < 3u; ++channel) {
                for (const float live:
                    {1.0f, -1.0f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
                    CH source{};
                    source.m_coefficients[coefficient][channel] = live;
                    const auto rejected = lighting::packFeedbackCH(source);
                    PPR_TEST_ASSERT(not rejected.has_value() and rejected.error() == std::errc::invalid_argument);

                    if (std::isfinite(live)) {
                        const auto generic = packCH(source);
                        PPR_TEST_ASSERT(generic.has_value());
                        PPR_TEST_ASSERT(unpackCH(*generic).m_coefficients[coefficient][channel] == live);
                    }
                }
            }
        }
    };

    // ------------------------------------------------------------------
    // resolved-cell packing
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (cell_rounds_to_binary16_and_rejects_invalid_kelvin) {
        const auto zero = packCell(7u, 0.0);
        PPR_TEST_ASSERT(zero.has_value() and (*zero & 0xffffu) == 7u and (*zero >> 16u) == 0u);
        const auto negative_zero = packCell(7u, -0.0);
        PPR_TEST_ASSERT(negative_zero.has_value() and *negative_zero == *zero);

        const auto tie_down = packCell(7u, 1234.5);
        PPR_TEST_ASSERT(tie_down.has_value() and halfValue(static_cast<u16>(*tie_down >> 16u)) == 1234.0f);
        const auto tie_up = packCell(7u, 1235.5);
        PPR_TEST_ASSERT(tie_up.has_value() and halfValue(static_cast<u16>(*tie_up >> 16u)) == 1236.0f);

        const auto maximum = packCell(3u, 65504.0);
        PPR_TEST_ASSERT(maximum.has_value() and (*maximum >> 16u) == 0x7bffu);
        PPR_TEST_ASSERT(halfValue(static_cast<u16>(*maximum >> 16u)) == 65504.0f);
        PPR_TEST_ASSERT((*maximum & 0xffffu) == 3u);

        const auto reserved_material = packCell(0xffffu, 300.0);
        PPR_TEST_ASSERT(reserved_material.has_value() and (*reserved_material & 0xffffu) == 0xffffu);

        const auto over_maximum = packCell(1u, 65504.5);
        PPR_TEST_ASSERT(not over_maximum.has_value() and over_maximum.error() == std::errc::result_out_of_range);
        const auto negative = packCell(1u, -1.0);
        PPR_TEST_ASSERT(not negative.has_value() and negative.error() == std::errc::invalid_argument);
        const auto not_a_number = packCell(1u, std::numeric_limits<double>::quiet_NaN());
        PPR_TEST_ASSERT(not not_a_number.has_value() and not_a_number.error() == std::errc::invalid_argument);
        const auto infinity = packCell(1u, std::numeric_limits<double>::infinity());
        PPR_TEST_ASSERT(not infinity.has_value() and infinity.error() == std::errc::invalid_argument);

        _.log(std::format("WORLD_LIGHTING_CODEC cell_zero=0x{:08x} cell_max=0x{:08x}", *zero, *maximum));
    };

    // ------------------------------------------------------------------
    // eight-byte source material
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (source_material_multiplies_emission_in_binary64_and_zeroes_metals) {
        const auto encode = [](const double red, const double green, const double blue) -> u32 {
            const Expected<u32> word = packRGB9E5(
                float3{static_cast<float>(red), static_cast<float>(green), static_cast<float>(blue)});
            PPR_TEST_ASSERT(word.has_value());
            return *word;
        };

        const float3 emission{0.4f, 0.5f, 0.6f};
        const double strength = 3.0;
        const float3 tint{0.5f, 0.25f, 1.0f};
        const float3 mean{0.8f, 0.6f, 0.4f};
        const float metallic = 0.25f;

        const auto material = makeSourceMaterial(emission, strength, tint, mean, metallic);
        PPR_TEST_ASSERT(material.has_value());
        PPR_TEST_ASSERT(
            material->m_emission == encode(
                                        static_cast<double>(emission.x) * strength,
                                        static_cast<double>(emission.y) * strength,
                                        static_cast<double>(emission.z) * strength));
        PPR_TEST_ASSERT(
            material->m_diffuse ==
            encode(
                static_cast<double>(tint.x) * static_cast<double>(mean.x) * (1.0 - static_cast<double>(metallic)),
                static_cast<double>(tint.y) * static_cast<double>(mean.y) * (1.0 - static_cast<double>(metallic)),
                static_cast<double>(tint.z) * static_cast<double>(mean.z) * (1.0 - static_cast<double>(metallic))));

        const auto pure_metal = makeSourceMaterial(emission, strength, tint, mean, 1.0f);
        PPR_TEST_ASSERT(pure_metal.has_value() and pure_metal->m_diffuse == 0u);

        // A missing albedo texture contributes white.
        const auto white_mean = makeSourceMaterial(float3{zero_v}, 0.0, tint, float3{1.0f, 1.0f, 1.0f}, 0.0f);
        PPR_TEST_ASSERT(
            white_mean.has_value() and
            white_mean->m_diffuse ==
                encode(static_cast<double>(tint.x), static_cast<double>(tint.y), static_cast<double>(tint.z)));

        // The Lab's red wall reaches the palette as its authored linear tint:
        // lab_white is an all-255 texture, so its filtered mean is exactly one.
        const auto red_wall = makeSourceMaterial(
            float3{zero_v}, 0.0, float3{0.7f, 0.05f, 0.05f}, float3{1.0f, 1.0f, 1.0f}, 0.0f);
        PPR_TEST_ASSERT(red_wall.has_value());
        const float3 red_diffuse = unpackRGB9E5(red_wall->m_diffuse);
        PPR_TEST_ASSERT(std::abs(red_diffuse.x - 0.7f) <= 2.0e-3f);
        PPR_TEST_ASSERT(std::abs(red_diffuse.y - 0.05f) <= 2.0e-3f);
        PPR_TEST_ASSERT(std::abs(red_diffuse.z - 0.05f) <= 2.0e-3f);
        PPR_TEST_ASSERT(red_diffuse.y < red_diffuse.x * 0.1f and red_diffuse.z < red_diffuse.x * 0.1f);

        const auto zero_tint = makeSourceMaterial(float3{zero_v}, 0.0, float3{zero_v}, mean, 0.0f);
        PPR_TEST_ASSERT(zero_tint.has_value() and zero_tint->m_diffuse == 0u);

        // The binary64 product is admitted at exactly 65,408 and rejected above.
        const auto admissible = makeSourceMaterial(
            float3{1.0f, 0.0f, 0.0f}, 65408.0, float3{zero_v}, float3{1.0f, 1.0f, 1.0f}, 0.0f);
        PPR_TEST_ASSERT(admissible.has_value() and unpackRGB9E5(admissible->m_emission).x == 65408.0f);
        const auto overflow = makeSourceMaterial(
            float3{1.0f, 0.0f, 0.0f}, 65504.0, float3{zero_v}, float3{1.0f, 1.0f, 1.0f}, 0.0f);
        PPR_TEST_ASSERT(not overflow.has_value() and overflow.error() == std::errc::result_out_of_range);
        const auto huge = makeSourceMaterial(
            float3{1.0f, 0.0f, 0.0f}, 1.0e308, float3{zero_v}, float3{1.0f, 1.0f, 1.0f}, 0.0f);
        PPR_TEST_ASSERT(not huge.has_value() and huge.error() == std::errc::result_out_of_range);

        const auto invalid = [](const Expected<SourceMaterial> &result) {
            return not result.has_value() and result.error() == std::errc::invalid_argument;
        };
        PPR_TEST_ASSERT(invalid(makeSourceMaterial(float3{-0.1f, 0.0f, 0.0f}, 1.0, tint, mean, 0.0f)));
        PPR_TEST_ASSERT(invalid(
            makeSourceMaterial(float3{std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f}, 1.0, tint, mean, 0.0f)));
        PPR_TEST_ASSERT(invalid(makeSourceMaterial(emission, -1.0, tint, mean, 0.0f)));
        PPR_TEST_ASSERT(
            invalid(makeSourceMaterial(emission, std::numeric_limits<double>::quiet_NaN(), tint, mean, 0.0f)));
        PPR_TEST_ASSERT(invalid(makeSourceMaterial(emission, strength, float3{1.1f, 0.0f, 0.0f}, mean, 0.0f)));
        PPR_TEST_ASSERT(invalid(makeSourceMaterial(emission, strength, tint, float3{-0.1f, 0.0f, 0.0f}, 0.0f)));
        PPR_TEST_ASSERT(invalid(makeSourceMaterial(emission, strength, tint, mean, 1.1f)));
        PPR_TEST_ASSERT(
            invalid(makeSourceMaterial(emission, strength, tint, mean, std::numeric_limits<float>::quiet_NaN())));

        _.log(
            std::format(
                "WORLD_LIGHTING_CODEC source_emission=0x{:08x} source_diffuse=0x{:08x} metal_diffuse=0x{:08x}",
                material->m_emission, material->m_diffuse, pure_metal->m_diffuse));
    };

    // ------------------------------------------------------------------
    // retained direction identity
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (last_trace_frame_follows_the_four_frame_schedule) {
        PPR_TEST_ASSERT(lastTraceFrame(0u, 0u, 0u) == 0u);
        PPR_TEST_ASSERT(not lastTraceFrame(0u, 0u, 1u).has_value());
        PPR_TEST_ASSERT(lastTraceFrame(1u, 0u, 1u) == 1u);
        PPR_TEST_ASSERT(lastTraceFrame(3u, 0u, 3u) == 3u);
        PPR_TEST_ASSERT(lastTraceFrame(4u, 0u, 3u) == 3u);
        PPR_TEST_ASSERT(lastTraceFrame(5u, 0u, 3u) == 3u);
        PPR_TEST_ASSERT(not lastTraceFrame(2u, 0u, 3u).has_value());
        PPR_TEST_ASSERT(lastTraceFrame(4u, 1u, 0u) == 3u);
        PPR_TEST_ASSERT(lastTraceFrame(7u, 1u, 0u) == 7u);
        PPR_TEST_ASSERT(lastTraceFrame(3u, 3u, 2u) == 3u);

        PPR_TEST_ASSERT(not lastTraceFrame(4u, 4u, 0u).has_value());
        PPR_TEST_ASSERT(not lastTraceFrame(4u, 0u, 4u).has_value());

        constexpr u64 maximum = std::numeric_limits<u64>::max();
        PPR_TEST_ASSERT(lastTraceFrame(maximum, 0u, 0u) == maximum - 3u);

        for (u64 frame = 0u; frame < 32u; ++frame) {
            for (u32 phase = 0u; phase < 4u; ++phase) {
                for (u32 probe = 0u; probe < 4u; ++probe) {
                    const u32 age = (static_cast<u32>(frame & 3u) + phase + 4u - probe) & 3u;
                    const auto trace = lastTraceFrame(frame, phase, probe);
                    if (frame >= age) {
                        PPR_TEST_ASSERT(trace.has_value() and *trace == frame - age);
                        PPR_TEST_ASSERT((*trace + phase) % 4u == probe);
                    } else {
                        PPR_TEST_ASSERT(not trace.has_value());
                    }
                }
            }
        }

        _.log(std::format("WORLD_LIGHTING_CODEC last_trace_frame_schedule=fixed4"));
    };

    // ------------------------------------------------------------------
    // device fixture and codec probe plumbing
    // ------------------------------------------------------------------

    inline constexpr u32 kRecordCount = 13u;

    struct Fixture {
        safe_ptr<IShaderService> m_shaders{IShaderService::get()};
        safe_ptr<IRhiService> m_rhi{IRhiService::get()};
        rhi::ComPtr<rhi::ICommandQueue> m_queue;

        void initialize(UnitTest::IRun &_) {
            PPR_TEST_ASSERT(not m_shaders->initialize());
#ifdef _WIN32
            constexpr auto backend = rhi::DeviceType::D3D12;
#else
            constexpr auto backend = rhi::DeviceType::Vulkan;
#endif
            PPR_TEST_ASSERT(not m_rhi->initialize(backend, *m_shaders));
            PPR_TEST_ASSERT(m_rhi->getDevice().getDeviceType() == backend);
            PPR_TEST_ASSERT(
                not make_error_code(m_rhi->getDevice().getQueue(rhi::QueueType::Graphics, m_queue.writeRef())));

            const rhi::DeviceInfo &info = m_rhi->getDevice().getInfo();
            _.log(
                std::format(
                    "WORLD_LIGHTING_CODEC api={} adapter={} backend={}",
                    info.apiName != nullptr ? info.apiName : "unknown",
                    info.adapterName != nullptr ? info.adapterName : "unknown", static_cast<int>(info.deviceType)));
        }

        void shutdown() {
            m_queue.setNull();
            PPR_TEST_ASSERT(not m_rhi->shutdown());
            PPR_TEST_ASSERT(not m_shaders->shutdown());
        }

        [[nodiscard]] rhi::IDevice &device() {
            return m_rhi->getDevice();
        }
    };

    [[nodiscard]] rhi::ComPtr<rhi::IShaderProgram> makeProgram(
        rhi::IDevice &device, shader::SharedModule &module, const std::span<const char *const> names) {
        std::array<shader::ComPtr<shader::IEntryPoint>, 2> entries{};
        std::array<shader::IComponentType *, 2> components{};
        PPR_TEST_ASSERT(names.size() <= entries.size());

        for (u32 index = 0u; index < names.size(); ++index) {
            PPR_TEST_ASSERT(not make_error_code(module->findEntryPointByName(names[index], entries[index].writeRef())));
            components[index] = entries[index].get();
        }

        rhi::ShaderProgramDesc description{};
        description.linkingStyle = rhi::LinkingStyle::SingleProgram;
        description.slangGlobalScope = module.get();
        description.slangEntryPoints = components.data();
        description.slangEntryPointCount = static_cast<u32>(names.size());

        rhi::ComPtr<rhi::IShaderProgram> program;
        shader::Diagnose diagnostics;
        PPR_TEST_ASSERT(
            not make_error_code(device.createShaderProgram(description, program.writeRef(), diagnostics.writeRef())));
        return program;
    }

    struct ComputePipeline {
        rhi::ComPtr<rhi::IComputePipeline> m_pipeline;
        rhi::ComPtr<rhi::IShaderObject> m_root;
    };

    [[nodiscard]] ComputePipeline makeComputePipeline(rhi::IDevice &device, rhi::IShaderProgram *const program) {
        ComputePipeline result{};
        rhi::ComputePipelineDesc description{};
        description.program = program;
        PPR_TEST_ASSERT(not make_error_code(device.createComputePipeline(description, result.m_pipeline.writeRef())));
        PPR_TEST_ASSERT(not make_error_code(device.createRootShaderObject(program, result.m_root.writeRef())));
        return result;
    }

    void bindBuffer(rhi::IShaderObject &root, const char *const name, rhi::IBuffer *const buffer) {
        PPR_TEST_ASSERT(not make_error_code(rhi::ShaderCursor{&root}[name].setBinding(rhi::Binding(buffer))));
    }

    [[nodiscard]] rhi::ComPtr<rhi::ICommandEncoder> makeEncoder(Fixture &fixture) {
        rhi::ComPtr<rhi::ICommandEncoder> encoder;
        PPR_TEST_ASSERT(not make_error_code(fixture.m_queue->createCommandEncoder(encoder.writeRef())));
        return encoder;
    }

    void submit(Fixture &fixture, rhi::ICommandEncoder &encoder) {
        rhi::ComPtr<rhi::ICommandBuffer> commands;
        PPR_TEST_ASSERT(not make_error_code(encoder.finish(commands.writeRef())));

        bool submitted = true;
        PPR_DEFER {
            if (submitted) {
                PPR_TEST_ASSERT(not make_error_code(fixture.m_queue->waitOnHost()));
            }
        };

        PPR_TEST_ASSERT(not make_error_code(fixture.m_queue->submit(commands)));
        PPR_TEST_ASSERT(not make_error_code(fixture.m_queue->waitOnHost()));
        submitted = false;
    }

    [[nodiscard]] rhi::ComPtr<rhi::IBuffer> makeStorageBuffer(
        rhi::IDevice &device, const u64 bytes, const u32 stride, const void *const initial = nullptr,
        const rhi::ResourceState state = rhi::ResourceState::UnorderedAccess) {
        rhi::BufferDesc description{};
        description.size = bytes;
        description.elementSize = stride;
        description.memoryType = rhi::MemoryType::DeviceLocal;
        description.usage = static_cast<rhi::BufferUsage>(
            static_cast<u32>(rhi::BufferUsage::ShaderResource) |
            static_cast<u32>(rhi::BufferUsage::UnorderedAccess) |
            static_cast<u32>(rhi::BufferUsage::CopySource) |
            static_cast<u32>(rhi::BufferUsage::CopyDestination));
        description.defaultState = state;
        rhi::ComPtr<rhi::IBuffer> buffer;
        PPR_TEST_ASSERT(not make_error_code(device.createBuffer(description, initial, buffer.writeRef())));
        return buffer;
    }

    void bindBridgeExclusion(rhi::IDevice &device, rhi::IShaderObject &root, const u32 edge) {
        // Isolate coefficient transport while providing a valid sidecar input and output.
        using Medium = std::array<u32, 4u>;
        const std::vector<Medium> cells(edge * edge);
        const auto medium = makeStorageBuffer(
            device, cells.size() * sizeof(Medium), sizeof(Medium), cells.data(), rhi::ResourceState::ShaderResource);
        const auto exclusion = makeStorageBuffer(
            device, (cells.size() / 4u) * WorldLightingPass::kProbeExclusionStride,
            WorldLightingPass::kProbeExclusionStride);

        bindBuffer(root, "g_hrc_medium", medium);
        bindBuffer(root, "g_hrc_probe_exclusion_out", exclusion);
    }

    [[nodiscard]] slang::TypeLayoutReflection *parameterElementLayout(
        slang::ProgramLayout *const layout, const std::string_view name) {
        PPR_TEST_ASSERT(layout != nullptr);
        for (unsigned index = 0u; index < layout->getParameterCount(); ++index) {
            auto *const parameter = layout->getParameterByIndex(index);
            if (parameter->getName() != nullptr and name == std::string_view{parameter->getName()}) {
                return parameter->getTypeLayout()->getElementTypeLayout();
            }
        }

        return nullptr;
    }

    [[nodiscard]] u32 reflectedFieldOffset(slang::TypeLayoutReflection *const type, const std::string_view name) {
        for (u32 index = 0u; index < type->getFieldCount(); ++index) {
            auto *const field = type->getFieldByIndex(index);
            if (field->getName() != nullptr and name == std::string_view{field->getName()}) {
                return static_cast<u32>(field->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM));
            }
        }

        return 0xffff'ffffu;
    }

    struct CodecProbeParameters {
        u32 m_count{};
        u32 m_reserved[3]{};
    };

    static_assert(sizeof(CodecProbeParameters) == 16u);

    void setCodecProbe(rhi::IShaderObject &root, const u32 count) {
        const CodecProbeParameters parameters{.m_count = count};
        rhi::ShaderCursor cursor{&root};
        rhi::ShaderCursor constants{};
        PPR_TEST_ASSERT(not make_error_code(cursor["g_codec_probe"].getDereferenced(constants)));
        PPR_TEST_ASSERT(not make_error_code(constants.setData(&parameters, sizeof(parameters))));
    }

    // ------------------------------------------------------------------
    // reflected record ABI
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (gpu_reflection_matches_record_strides_and_word_offsets) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);
        auto &device = fixture.device();

        shader::SharedModule module{};
        PPR_TEST_ASSERT(not fixture.m_shaders->loadModuleFromFile(
            std::filesystem::current_path() / "shaders" / "tests" / "world_lighting_codec_probe.slang",
            "world_lighting_codec_probe", module.writeRef()));

        auto *const layout = module->getLayout();
        auto *const intervals = parameterElementLayout(layout, "g_codec_intervals");
        auto *const fine_ch = parameterElementLayout(layout, "g_codec_fine_ch");
        auto *const feedback_ch = parameterElementLayout(layout, "g_codec_feedback_out");
        auto *const sources = parameterElementLayout(layout, "g_codec_source_materials");
        PPR_TEST_ASSERT(intervals != nullptr and fine_ch != nullptr and feedback_ch != nullptr and sources != nullptr);

        PPR_TEST_ASSERT(intervals->getStride(SLANG_PARAMETER_CATEGORY_UNIFORM) == 8u);
        PPR_TEST_ASSERT(intervals->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM) == 8u);
        PPR_TEST_ASSERT(reflectedFieldOffset(intervals, "m_rg") == 0u);
        PPR_TEST_ASSERT(reflectedFieldOffset(intervals, "m_bt") == 4u);

        PPR_TEST_ASSERT(fine_ch->getStride(SLANG_PARAMETER_CATEGORY_UNIFORM) == 32u);
        PPR_TEST_ASSERT(fine_ch->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM) == 32u);
        PPR_TEST_ASSERT(fine_ch->getFieldCount() == 3u);
        PPR_TEST_ASSERT(reflectedFieldOffset(fine_ch, "m_dc") == 0u);
        PPR_TEST_ASSERT(reflectedFieldOffset(fine_ch, "m_scale") == 4u);
        PPR_TEST_ASSERT(reflectedFieldOffset(fine_ch, "m_ac") == 8u);

        PPR_TEST_ASSERT(feedback_ch->getStride(SLANG_PARAMETER_CATEGORY_UNIFORM) == 28u);
        PPR_TEST_ASSERT(feedback_ch->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM) == 28u);
        PPR_TEST_ASSERT(reflectedFieldOffset(feedback_ch, "m_dc") == 0u);
        PPR_TEST_ASSERT(reflectedFieldOffset(feedback_ch, "m_scale") == 4u);
        PPR_TEST_ASSERT(reflectedFieldOffset(feedback_ch, "m_ac") == 8u);

        PPR_TEST_ASSERT(sources->getStride(SLANG_PARAMETER_CATEGORY_UNIFORM) == 8u);
        PPR_TEST_ASSERT(sources->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM) == 8u);
        PPR_TEST_ASSERT(reflectedFieldOffset(sources, "m_emission") == 0u);
        PPR_TEST_ASSERT(reflectedFieldOffset(sources, "m_diffuse") == 4u);

        // Reflection alone is not execution: build a real compute pipeline
        // from the same module while the layout is qualified.
        constexpr const char *const entries[] = {"decodeRecords"};
        const auto program = makeProgram(device, module, entries);
        auto pipeline = makeComputePipeline(device, program);
        PPR_TEST_ASSERT(pipeline.m_pipeline.get() != nullptr and pipeline.m_root.get() != nullptr);

        _.log(std::format("WORLD_LIGHTING_CODEC reflection_strides=8/32/28/8 word_offsets=0/4/8..28"));
    };

    // ------------------------------------------------------------------
    // CPU and GPU decoded agreement
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (gpu_feedback_contract_preserves_live_bits_and_rejects_order_four) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);
        auto &device = fixture.device();

        shader::SharedModule module{};
        PPR_TEST_ASSERT(not fixture.m_shaders->loadModuleFromFile(
            std::filesystem::current_path() / "shaders" / "tests" / "world_lighting_codec_probe.slang",
            "world_lighting_codec_probe", module.writeRef()));
        constexpr const char *entries[]{"feedbackRecords"};
        const auto program = makeProgram(device, module, entries);
        const auto pipeline = makeComputePipeline(device, program);

        constexpr u32 count = 4u;
        std::array<PackedCH, count> inputs{};
        std::array<CH, count> expected{};
        for (u32 record = 1u; record < count; ++record) {
            CH source{};
            source.m_coefficients[0] = float3{1.0f, 0.5f, 0.25f};
            for (u32 coefficient = 1u; coefficient <= 6u; ++coefficient) {
                source.m_coefficients[coefficient] = float3{
                    float(coefficient), -float(coefficient), float(7u - coefficient)};
            }

            source.m_coefficients[1].x = 127.0f;
            if (record == 2u)
                source.m_coefficients[7].y = 1.0f;

            if (record == 3u)
                source.m_coefficients[8].z = -1.0f;

            const auto generic = packCH(source);
            PPR_TEST_ASSERT(generic.has_value());
            inputs[record] = *generic;
            if (record == 1u)
                expected[record] = unpackCH(*generic);
        }

        const auto input = makeStorageBuffer(device, sizeof(inputs), sizeof(PackedCH), inputs.data());
        std::array<lighting::PackedFeedbackCH, count> packed{};
        std::array<u32, count> accepted{};
        std::array<float, count * 9u * 4u> decoded{};
        const auto packed_output = makeStorageBuffer(device, sizeof(packed), sizeof(lighting::PackedFeedbackCH));
        const auto accepted_output = makeStorageBuffer(device, sizeof(accepted), sizeof(u32));
        const auto decoded_output = makeStorageBuffer(device, sizeof(decoded), 4u * sizeof(float));

        setCodecProbe(*pipeline.m_root, count);
        bindBuffer(*pipeline.m_root, "g_codec_fine_ch", input);
        bindBuffer(*pipeline.m_root, "g_codec_feedback_out", packed_output);
        bindBuffer(*pipeline.m_root, "g_codec_feedback_accepted", accepted_output);
        bindBuffer(*pipeline.m_root, "g_codec_ch_out", decoded_output);

        auto encoder = makeEncoder(fixture);
        auto *const pass = encoder->beginComputePass();
        PPR_TEST_ASSERT(pass != nullptr);
        pass->bindPipeline(pipeline.m_pipeline, pipeline.m_root);
        pass->dispatchCompute(1u, 1u, 1u);
        pass->end();
        submit(fixture, *encoder);

        PPR_TEST_ASSERT(not make_error_code(device.readBuffer(packed_output, 0u, sizeof(packed), packed.data())));
        PPR_TEST_ASSERT(not make_error_code(device.readBuffer(accepted_output, 0u, sizeof(accepted), accepted.data())));
        PPR_TEST_ASSERT(not make_error_code(device.readBuffer(decoded_output, 0u, sizeof(decoded), decoded.data())));
        PPR_TEST_ASSERT(accepted == (std::array<u32, count>{1u, 1u, 0u, 0u}));

        for (u32 record = 0u; record < count; ++record) {
            const auto cpu = lighting::packFeedbackCH(unpackCH(inputs[record]));
            PPR_TEST_ASSERT(cpu.has_value() == (accepted[record] == 1u));
            PPR_TEST_ASSERT(packed[record].m_words == (cpu ? cpu->m_words : lighting::PackedFeedbackCH{}.m_words));

            for (u32 coefficient = 0u; coefficient < 9u; ++coefficient) {
                for (u32 channel = 0u; channel < 3u; ++channel) {
                    PPR_TEST_ASSERT(
                        std::bit_cast<u32>(decoded[(record * 9u + coefficient) * 4u + channel]) ==
                        std::bit_cast<u32>(expected[record].m_coefficients[coefficient][channel]));
                }
            }
        }
    };

    PPR_UNIT_TEST (gpu_decodes_every_record_identically_to_the_cpu_codec) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);
        auto &device = fixture.device();

        shader::SharedModule module{};
        PPR_TEST_ASSERT(not fixture.m_shaders->loadModuleFromFile(
            std::filesystem::current_path() / "shaders" / "tests" / "world_lighting_codec_probe.slang",
            "world_lighting_codec_probe", module.writeRef()));

        constexpr const char *const entries[] = {"decodeRecords"};
        const auto program = makeProgram(device, module, entries);
        auto pipeline = makeComputePipeline(device, program);

        Array<PackedInterval> intervals(kRecordCount);
        constexpr std::array<float, kRecordCount> reds{
            0.0f, 0x1p-24f, 0x1p-14f, 1.0f, 1.00048828125f, 2.5f, 100.0f, 1234.5f, 32768.0f, 65504.0f, 0.25f, 65503.0f,
            0.0f};
        constexpr std::array<float, kRecordCount> greens{
            0.0f, 1.0f, 0.0f, 3.0f, 0.75f, 65504.0f, 42.0f, 0.0f, 1024.0f, 0.0f, 0.125f, 1.0f, 0.0f};
        constexpr std::array<float, kRecordCount> blues{
            0.0f, 0.5f, 0.25f, 7.0f, 1.0f, 0.0f, 0.5f, 2048.0f, 0.0f, 2.0f, 0.25f, 4.0f, 0.0f};
        constexpr std::array<float, kRecordCount> transmittance{
            0.0f, 1.0f, 0.5f, 0.25f, 0.75f, 0.0f, 1.0f, 0.125f, 0.875f, 0.5f, 1.0f, 0.0f, 0.5f};
        for (u32 index = 0u; index < kRecordCount; ++index) {
            const auto packed = packInterval(
                makeInterval(reds[index], greens[index], blues[index], transmittance[index]));
            PPR_TEST_ASSERT(packed.has_value());
            intervals[index] = *packed;
        }

        Array<PackedCH> fine_ch(kRecordCount);
        Array<CH> decoded_ch(kRecordCount);
        for (u32 index = 0u; index < kRecordCount; ++index) {
            CH value = zeroCH();
            const float dc = index == 0u ? 0.0f : index == kRecordCount - 1u ? 65408.0f : float(index) * 0.5f;
            value.m_coefficients[0] = float3{dc, dc * 0.5f, dc * 0.25f};
            if (index > 0u) {
                value.m_coefficients[1] = float3{float(index) * 1.5f, -float(index), 0.25f};
                value.m_coefficients[4] = float3{-0.5f, 0.125f, float(index) * 0.75f};
                value.m_coefficients[8] = float3{1.0f, -2.0f, 3.0f};
            }
            const auto packed = packCH(value);
            PPR_TEST_ASSERT(packed.has_value());
            fine_ch[index] = *packed;
            decoded_ch[index] = unpackCH(*packed);
        }

        Array<SourceMaterial> sources(kRecordCount);
        for (u32 index = 0u; index < kRecordCount; ++index) {
            const float metallic = index % 3u == 0u ? 1.0f : 0.25f;
            const auto material = makeSourceMaterial(
                float3{0.05f * float(index), 0.2f, 0.05f}, static_cast<double>(index) * 0.5, float3{0.5f, 0.4f, 0.3f},
                float3{0.9f, 0.8f, 0.7f}, metallic);
            PPR_TEST_ASSERT(material.has_value());
            sources[index] = *material;
        }

        Array<u32> cells(kRecordCount);
        constexpr std::array<double, kRecordCount> temperatures{
            0.0, 0.5, 256.0, 300.5, 1234.5, 4095.0, 6500.0, 10000.0, 65504.0, 65503.0, 1.0, 2.0, 3.0};
        for (u32 index = 0u; index < kRecordCount; ++index) {
            const auto cell = packCell(static_cast<u16>(index % 6u + 1u), temperatures[index]);
            PPR_TEST_ASSERT(cell.has_value());
            cells[index] = *cell;
        }

        Array<u32> rgb_words(kRecordCount);
        constexpr std::array<float, kRecordCount> rgb_values{
            0.0f, 0x1p-25f, 1.0f, 65408.0f, 1.0e-9f, 511.0f, 0.333f, 1234.5f, 65.0f, 4.0f, 0.5f, 3.0f, 100.0f};
        for (u32 index = 0u; index < kRecordCount; ++index) {
            const auto word = packRGB9E5(float3{rgb_values[index], rgb_values[index] * 0.5f, 0.0f});
            PPR_TEST_ASSERT(word.has_value());
            rgb_words[index] = *word;
        }

        const auto interval_buffer = makeStorageBuffer(
            device, kRecordCount * sizeof(PackedInterval), sizeof(PackedInterval), intervals.data());
        const auto ch_buffer = makeStorageBuffer(
            device, kRecordCount * sizeof(PackedCH), sizeof(PackedCH), fine_ch.data());
        const auto source_buffer = makeStorageBuffer(
            device, kRecordCount * sizeof(SourceMaterial), sizeof(SourceMaterial), sources.data());
        const auto cell_buffer = makeStorageBuffer(device, kRecordCount * sizeof(u32), sizeof(u32), cells.data());
        const auto rgb_buffer = makeStorageBuffer(device, kRecordCount * sizeof(u32), sizeof(u32), rgb_words.data());

        const auto interval_output = makeStorageBuffer(device, kRecordCount * 4u * sizeof(float), 16u);
        const auto ch_output = makeStorageBuffer(device, kRecordCount * 9u * 4u * sizeof(float), 16u);
        const auto emission_output = makeStorageBuffer(device, kRecordCount * 4u * sizeof(float), 16u);
        const auto diffuse_output = makeStorageBuffer(device, kRecordCount * 4u * sizeof(float), 16u);
        const auto cell_output = makeStorageBuffer(device, kRecordCount * 2u * sizeof(float), 8u);
        const auto rgb_output = makeStorageBuffer(device, kRecordCount * 4u * sizeof(float), 16u);

        setCodecProbe(*pipeline.m_root, kRecordCount);
        bindBuffer(*pipeline.m_root, "g_codec_intervals", interval_buffer);
        bindBuffer(*pipeline.m_root, "g_codec_fine_ch", ch_buffer);
        bindBuffer(*pipeline.m_root, "g_codec_source_materials", source_buffer);
        bindBuffer(*pipeline.m_root, "g_codec_cells", cell_buffer);
        bindBuffer(*pipeline.m_root, "g_codec_rgb9e5", rgb_buffer);
        bindBuffer(*pipeline.m_root, "g_codec_interval_out", interval_output);
        bindBuffer(*pipeline.m_root, "g_codec_ch_out", ch_output);
        bindBuffer(*pipeline.m_root, "g_codec_source_emission_out", emission_output);
        bindBuffer(*pipeline.m_root, "g_codec_source_diffuse_out", diffuse_output);
        bindBuffer(*pipeline.m_root, "g_codec_cell_out", cell_output);
        bindBuffer(*pipeline.m_root, "g_codec_rgb9e5_out", rgb_output);

        auto encoder = makeEncoder(fixture);
        {
            auto *const pass = encoder->beginComputePass();
            PPR_TEST_ASSERT(pass != nullptr);
            pass->bindPipeline(pipeline.m_pipeline, pipeline.m_root);
            pass->dispatchCompute((kRecordCount + 63u) / 64u, 1u, 1u);
            pass->end();
        }
        submit(fixture, *encoder);

        Array<float> gpu_intervals(kRecordCount * 4u);
        Array<float> gpu_ch(kRecordCount * 9u * 4u);
        Array<float> gpu_emission(kRecordCount * 4u);
        Array<float> gpu_diffuse(kRecordCount * 4u);
        Array<float> gpu_cells(kRecordCount * 2u);
        Array<float> gpu_rgb(kRecordCount * 4u);
        PPR_TEST_ASSERT(not make_error_code(
            device.readBuffer(interval_output, 0u, gpu_intervals.size() * sizeof(float), gpu_intervals.data())));
        PPR_TEST_ASSERT(
            not make_error_code(device.readBuffer(ch_output, 0u, gpu_ch.size() * sizeof(float), gpu_ch.data())));
        PPR_TEST_ASSERT(not make_error_code(
            device.readBuffer(emission_output, 0u, gpu_emission.size() * sizeof(float), gpu_emission.data())));
        PPR_TEST_ASSERT(not make_error_code(
            device.readBuffer(diffuse_output, 0u, gpu_diffuse.size() * sizeof(float), gpu_diffuse.data())));
        PPR_TEST_ASSERT(not make_error_code(
            device.readBuffer(cell_output, 0u, gpu_cells.size() * sizeof(float), gpu_cells.data())));
        PPR_TEST_ASSERT(
            not make_error_code(device.readBuffer(rgb_output, 0u, gpu_rgb.size() * sizeof(float), gpu_rgb.data())));

        for (u32 index = 0u; index < kRecordCount; ++index) {
            const Interval expected = unpackInterval(intervals[index]);
            PPR_TEST_ASSERT(gpu_intervals[index * 4u] == expected.m_radiance.x);
            PPR_TEST_ASSERT(gpu_intervals[index * 4u + 1u] == expected.m_radiance.y);
            PPR_TEST_ASSERT(gpu_intervals[index * 4u + 2u] == expected.m_radiance.z);
            PPR_TEST_ASSERT(gpu_intervals[index * 4u + 3u] == expected.m_transmittance);

            for (u32 coefficient = 0u; coefficient < 9u; ++coefficient) {
                const float3 expected_coefficient = decoded_ch[index].m_coefficients[coefficient];
                const float *const gpu = gpu_ch.data() + (index * 9u + coefficient) * 4u;
                const float tolerance = 1.0e-6f * (std::max)({std::abs(expected_coefficient.x),
                                                              std::abs(expected_coefficient.y),
                                                              std::abs(expected_coefficient.z), 1.0f});
                PPR_TEST_ASSERT(std::abs(gpu[0] - expected_coefficient.x) <= tolerance);
                PPR_TEST_ASSERT(std::abs(gpu[1] - expected_coefficient.y) <= tolerance);
                PPR_TEST_ASSERT(std::abs(gpu[2] - expected_coefficient.z) <= tolerance);
            }

            const float3 expected_emission = unpackRGB9E5(sources[index].m_emission);
            const float3 expected_diffuse = unpackRGB9E5(sources[index].m_diffuse);
            PPR_TEST_ASSERT(gpu_emission[index * 4u] == expected_emission.x);
            PPR_TEST_ASSERT(gpu_emission[index * 4u + 1u] == expected_emission.y);
            PPR_TEST_ASSERT(gpu_emission[index * 4u + 2u] == expected_emission.z);
            PPR_TEST_ASSERT(gpu_diffuse[index * 4u] == expected_diffuse.x);
            PPR_TEST_ASSERT(gpu_diffuse[index * 4u + 1u] == expected_diffuse.y);
            PPR_TEST_ASSERT(gpu_diffuse[index * 4u + 2u] == expected_diffuse.z);

            const float expected_temperature = halfValue(static_cast<u16>(cells[index] >> 16u));
            PPR_TEST_ASSERT(gpu_cells[index * 2u] == static_cast<float>(cells[index] & 0xffffu));
            PPR_TEST_ASSERT(gpu_cells[index * 2u + 1u] == expected_temperature);

            const float3 expected_rgb = unpackRGB9E5(rgb_words[index]);
            PPR_TEST_ASSERT(gpu_rgb[index * 4u] == expected_rgb.x);
            PPR_TEST_ASSERT(gpu_rgb[index * 4u + 1u] == expected_rgb.y);
            PPR_TEST_ASSERT(gpu_rgb[index * 4u + 2u] == expected_rgb.z);
        }

        _.log(std::format("WORLD_LIGHTING_CODEC cpu_gpu_decode_records={} agreement=true", kRecordCount));
    };

    // ------------------------------------------------------------------
    // GPU encode-category boundary (FP16 interval maximum)
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (gpu_interval_category_accepts_fp16_maximum_and_rejects_above) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);
        auto &device = fixture.device();

        shader::SharedModule module{};
        PPR_TEST_ASSERT(not fixture.m_shaders->loadModuleFromFile(
            std::filesystem::current_path() / "shaders" / "tests" / "world_lighting_codec_probe.slang",
            "world_lighting_codec_probe", module.writeRef()));

        constexpr const char *const entries[] = {"intervalCategories"};
        const auto program = makeProgram(device, module, entries);
        auto pipeline = makeComputePipeline(device, program);

        const std::array<float4, 6u> inputs{{
            float4{65504.0f, 0.0f, 0.0f, 1.0f},
            float4{65504.5f, 0.0f, 0.0f, 1.0f},
            float4{65408.0f, 65408.0f, 65408.0f, 1.0f},
            float4{-1.0f, 0.0f, 0.0f, 1.0f},
            float4{std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f, 1.0f},
            float4{1.0f, 1.0f, 1.0f, 1.5f},
        }};
        const auto input_buffer = makeStorageBuffer(
            device, inputs.size() * sizeof(float4), sizeof(float4), inputs.data());
        const auto output_buffer = makeStorageBuffer(device, inputs.size() * sizeof(u32), sizeof(u32));

        setCodecProbe(*pipeline.m_root, static_cast<u32>(inputs.size()));
        bindBuffer(*pipeline.m_root, "g_codec_category_inputs", input_buffer);
        bindBuffer(*pipeline.m_root, "g_codec_category_out", output_buffer);

        auto encoder = makeEncoder(fixture);
        {
            auto *const pass = encoder->beginComputePass();
            PPR_TEST_ASSERT(pass != nullptr);
            pass->bindPipeline(pipeline.m_pipeline, pipeline.m_root);
            pass->dispatchCompute(1u, 1u, 1u);
            pass->end();
        }
        submit(fixture, *encoder);

        Array<u32> categories(inputs.size());
        PPR_TEST_ASSERT(not make_error_code(
            device.readBuffer(output_buffer, 0u, categories.size() * sizeof(u32), categories.data())));

        // 0 = encodable, 1 = invalid arithmetic/state, 2 = representational
        // overflow. The FP16 maximum is encodable; one step above is not.
        PPR_TEST_ASSERT(categories[0u] == 0u);
        PPR_TEST_ASSERT(categories[1u] == 2u);
        PPR_TEST_ASSERT(categories[2u] == 0u);
        PPR_TEST_ASSERT(categories[3u] == 1u);
        PPR_TEST_ASSERT(categories[4u] == 1u);
        PPR_TEST_ASSERT(categories[5u] == 1u);

        _.log(
            std::format(
                "WORLD_LIGHTING_CODEC interval_category fp16_max={} above={} rgb9e5_max={} negative={} nan={} transmittance={}",
                categories[0u], categories[1u], categories[2u], categories[3u], categories[4u], categories[5u]));
    };

    // ------------------------------------------------------------------
    // isolated HRC interval representation qualification
    // ------------------------------------------------------------------

    using HrcWords = std::array<u32, 3u>;
    static_assert(sizeof(HrcWords) == 12u and alignof(HrcWords) == 4u);

    template<std::size_t count>
    [[nodiscard]] std::array<HrcWords, count> hrcGateProbe(
        UnitTest::IRun &run, const char *const entry, const char *const asset, const u32 invalid = kNoNumericIndex,
        const u32 range = kNoNumericIndex) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(run);
        auto &device = fixture.device();

        shader::SharedModule module{};
        PPR_TEST_ASSERT(not fixture.m_shaders->loadModuleFromFile(
            std::filesystem::current_path() / "shaders" / "tests" / std::format("{}.slang", asset), asset,
            module.writeRef()));

        const std::array names{entry};
        const auto program = makeProgram(device, module, names);
        const auto pipeline = makeComputePipeline(device, program);
        std::array<HrcWords, count> result{};
        const auto output = makeStorageBuffer(device, sizeof(result), sizeof(HrcWords));
        constexpr NumericStatusRecord clean_status{};
        const auto status = makeStorageBuffer(device, sizeof(clean_status), sizeof(u32), &clean_status);
        bindBuffer(*pipeline.m_root, "g_hrc_gate", output);
        bindBuffer(*pipeline.m_root, "g_numeric_status", status);

        auto encoder = makeEncoder(fixture);
        auto *const pass = encoder->beginComputePass();
        PPR_TEST_ASSERT(pass != nullptr);
        pass->bindPipeline(pipeline.m_pipeline, pipeline.m_root);
        pass->dispatchCompute(1u, 1u, 1u);
        pass->end();
        submit(fixture, *encoder);

        NumericStatusRecord reported{};
        PPR_TEST_ASSERT(not make_error_code(device.readBuffer(status, 0u, sizeof(reported), &reported)));
        PPR_TEST_ASSERT(reported.m_invalid_index == invalid and reported.m_range_index == range);
        PPR_TEST_ASSERT(not make_error_code(device.readBuffer(output, 0u, sizeof(result), result.data())));
        return result;
    }

    // ------------------------------------------------------------------
    // HRC path reference oracles
    // ------------------------------------------------------------------

    [[nodiscard]] u16 hrcComponent(const HrcWords &words, const u32 index) {
        return static_cast<u16>(words[index / 2u] >> (16u * (index % 2u)));
    }

    [[nodiscard]] int hrcOracleHalf(const double value) {
        const auto record = packInterval(makeInterval(static_cast<float>(value), 0.0f, 0.0f, 0.0f));
        PPR_TEST_ASSERT(record.has_value());
        return intervalHalf(*record, 0u, false);
    }

    struct HrcReferenceRay {
        double m_l;
        double m_t;
    };

    [[nodiscard]] HrcReferenceRay hrcReferenceOver(const HrcReferenceRay near, const HrcReferenceRay far) {
        return {near.m_l + near.m_t * far.m_l, near.m_t * far.m_t};
    }

    [[nodiscard]] HrcReferenceRay hrcReferenceSlab(const double sigma, const double source, const u32 distance) {
        const double depth = sigma * static_cast<double>(distance);
        return {source * -std::expm1(-depth), std::exp(-depth)};
    }

    // ------------------------------------------------------------------
    // HRC tagged endpoint qualification
    // ------------------------------------------------------------------

    constexpr char kHrcTaggedGate[] = "world_lighting_hrc_tagged_gate";

    [[nodiscard]] double hrcTaggedT(const u16 code) {
        const double distance = static_cast<double>(halfValue(static_cast<u16>(code & 0x7fffu)));
        return (code & 0x8000u) == 0u ? distance : 1.0 - distance;
    }

    [[nodiscard]] double hrcDistanceUlp(const double t) {
        const auto code = static_cast<u16>(hrcOracleHalf((std::min) (t, 1.0 - t)));
        const auto neighbour = static_cast<u16>(code == 0x3800u ? code - 1u : code + 1u);
        return std::abs(static_cast<double>(halfValue(code)) - static_cast<double>(halfValue(neighbour)));
    }

    PPR_UNIT_TEST (gpu_tagged_words_and_stride) {
        const auto actual = hrcGateProbe<8u>(_, "taggedWords", kHrcTaggedGate);
        constexpr std::array<HrcWords, 4u> expected{{
            {0x3c02'3c00u, 0x0000'0002u, 0x0001'8000u},
            {0x4000'7bffu, 0x3800'0000u, 0x0002'8001u},
            {0u, 0x37ff'0000u, 0x3800'b7ffu},
            {0u, 0u, 0x3800'8002u},
        }};

        for (u32 index = 0u; index < expected.size(); ++index) {
            std::println(
                "HRC_TAGGED_FIXED {} {:08x} {:08x} {:08x}", index, actual[index][0], actual[index][1],
                actual[index][2]);
            PPR_TEST_ASSERT(actual[index] == expected[index]);
            PPR_TEST_ASSERT(actual[index + 4u] == expected[index]);
        }
    };

    PPR_UNIT_TEST (gpu_tagged_rejects_invalid_codes_and_inputs) {
        // An isolated dispatch per fault avoids one atomic minimum masking a
        // different check. The invalid-code probe also exercises both tags.
        std::ignore = hrcGateProbe<1u>(_, "taggedNoncanonical", kHrcTaggedGate, 0u);
        std::ignore = hrcGateProbe<1u>(_, "taggedInvalidMagnitude", kHrcTaggedGate, 0u);
        std::ignore = hrcGateProbe<1u>(_, "taggedInvalidWeight", kHrcTaggedGate, 0u);
        std::ignore = hrcGateProbe<1u>(_, "taggedInvalidT", kHrcTaggedGate, 0u);
        std::ignore = hrcGateProbe<1u>(_, "taggedOverflow", kHrcTaggedGate, kNoNumericIndex, 0u);
    };

    PPR_UNIT_TEST (gpu_tagged_paths_meet_stage_and_analytic_gates) {
        constexpr std::array<float, 3u> weak_sigma{0.00005f, 0.00010f, 0.00020f};
        constexpr std::array<float, 3u> weak_source{1.0f, 0.75f, 0.5f};
        constexpr std::array<float, 3u> strong_sigma{0.003f, 0.006f, 0.012f};
        constexpr std::array<float, 3u> strong_source{0.25f, 0.5f, 1.0f};
        constexpr std::array<double, 3u> front_t{0x1p-13, 0x1.8p-13, 0x1p-12};
        constexpr std::array<double, 3u> bright_l{256.0, 128.0, 64.0};
        constexpr std::array<double, 3u> a_t{0.125, 0.75, 0.25}, b_t{0.875, 0.25, 0.75};
        constexpr std::array<double, 3u> a_l{0.25, 0.5, 0.75}, b_l{1.0, 0.125, 0.375};
        constexpr double tolerance = 0.01;
        const auto stages = hrcGateProbe<28u>(_, "taggedPaths", kHrcTaggedGate);

        bool stage_ok = true;
        bool analytic_ok = true;
        for (u32 channel = 0u; channel < weak_sigma.size(); ++channel) {
            const auto read = [&](const u32 index) -> HrcReferenceRay {
                const auto &words = stages[index];
                return {
                    static_cast<double>(halfValue(hrcComponent(words, channel))),
                    hrcTaggedT(hrcComponent(words, channel + 3u)),
                };
            };
            const auto check_stage = [&](const u32 index, const HrcReferenceRay expected) {
                const auto actual = read(index);
                const u16 stored_c = hrcComponent(stages[index], channel + 3u);
                const int stored_l = hrcComponent(stages[index], channel);
                const double error_t = std::abs(actual.m_t - expected.m_t);
                const bool endpoint_ok = (expected.m_t != 0.0 or stored_c == 0x0000u) and
                                         (expected.m_t != 1.0 or stored_c == 0x8000u);
                const bool pass = endpoint_ok and
                                  error_t <= hrcDistanceUlp(expected.m_t) and
                                  std::abs(stored_l - hrcOracleHalf(expected.m_l)) <= 1;

                _.log(
                    std::format(
                        "HRC_TAGGED_STAGE index={} channel={} Lbits={:04x} Cbits={:04x} T={} L={} oracle_T={} oracle_L={} pass={}",
                        index, channel, stored_l, stored_c, actual.m_t, actual.m_l, expected.m_t, expected.m_l, pass));
                stage_ok = stage_ok and pass;
            };
            const auto check_path = [&](const char *const label, const u32 index, const HrcReferenceRay expected) {
                const auto actual = read(index);
                const double error_t = std::abs(actual.m_t - expected.m_t);
                const double error_l = std::abs(actual.m_l - expected.m_l);
                std::println(
                    "HRC_TAGGED_PATH {} channel={} T={} analytic_T={} error_T={} L={} analytic_L={} error_L={}", label,
                    channel, actual.m_t, expected.m_t, error_t, actual.m_l, expected.m_l, error_l);
                analytic_ok = (error_t <= tolerance and error_l <= tolerance) and analytic_ok;
            };
            const auto weak = [&](const u32 length) {
                return hrcReferenceSlab(
                    static_cast<double>(weak_sigma[channel]), static_cast<double>(weak_source[channel]), length);
            };
            const auto strong = [&](const u32 length) {
                return hrcReferenceSlab(
                    static_cast<double>(strong_sigma[channel]), static_cast<double>(strong_source[channel]), length);
            };

            for (u32 level = 0u; level < 9u; ++level) {
                const u32 strong_index = level + 9u;
                check_stage(
                    level, level < 2u ? weak(2u << level) : hrcReferenceOver(read(level - 1u), read(level - 1u)));
                check_stage(
                    strong_index, level < 2u ? strong(2u << level)
                                             : hrcReferenceOver(read(strong_index - 1u), read(strong_index - 1u)));
            }

            const HrcReferenceRay front{0.0, front_t[channel]};
            const HrcReferenceRay bright{bright_l[channel], 1.0};
            constexpr HrcReferenceRay opaque{0.0, 0.0};
            const HrcReferenceRay a{a_l[channel], a_t[channel]};
            const HrcReferenceRay b{b_l[channel], b_t[channel]};
            const HrcReferenceRay weighted{0.25 * a.m_l + 0.75 * b.m_l, 0.25 * a.m_t + 0.75 * b.m_t};

            check_stage(18u, hrcReferenceOver(read(7u), read(16u)));
            check_stage(19u, front);
            check_stage(20u, bright);
            check_stage(21u, hrcReferenceOver(read(19u), read(20u)));
            check_stage(22u, opaque);
            check_stage(23u, hrcReferenceOver(read(22u), read(20u)));
            check_stage(24u, a);
            check_stage(25u, b);

            const auto first = read(24u);
            const auto second = read(25u);
            check_stage(26u, {0.25 * first.m_l + 0.75 * second.m_l, 0.25 * first.m_t + 0.75 * second.m_t});
            check_stage(27u, hrcReferenceOver(read(26u), read(9u)));

            check_path("weak", 8u, weak(512u));
            check_path("strong", 17u, strong(512u));
            check_path("layered", 18u, hrcReferenceOver(weak(256u), strong(256u)));
            check_path("bright", 21u, hrcReferenceOver(front, bright));
            check_path("opaque", 23u, opaque);
            check_path("weighted", 26u, weighted);
            check_path("weighted_then_serial", 27u, hrcReferenceOver(weighted, strong(2u)));

            const bool crosses_midpoint = (hrcComponent(stages[9u], channel + 3u) & 0x8000u) != 0u and
                                          (hrcComponent(stages[16u], channel + 3u) & 0x8000u) == 0u;
            stage_ok = stage_ok and crosses_midpoint;
        }

        PPR_TEST_ASSERT(stage_ok and analytic_ok);
    };

    // ------------------------------------------------------------------
    // reduced-domain HRC sweep and native resolve
    // ------------------------------------------------------------------

    struct alignas(16) HrcStageMirror {
        u32 m_edge{};
        u32 m_level{};
        u32 m_quadrant{};
        u32 m_operation{};
        u32 m_interval_offset{};
        u32 m_adjacent_offset{};
        u32 m_status_record{};
        i32 m_sky_hour{-1};
        u32 m_scene{};
        float m_cell_size_m{1.0f};
        u32 m_uniform_sky{};
        u32 m_batch_interval_stride{};
        u32 m_quadrant_base{};
        u32 m_quadrant_stride{1u};
        float m_sky_intensity{5.0f};
        float m_diffuse_boost{};
    };

    static_assert(sizeof(HrcStageMirror) == 64u and alignof(HrcStageMirror) == 16u);
    static_assert(PPR_OFFSETOF(HrcStageMirror, m_interval_offset) == 16u);
    static_assert(
        PPR_OFFSETOF(HrcStageMirror, m_scene) == 32u and
        PPR_OFFSETOF(HrcStageMirror, m_cell_size_m) == 36u and
        PPR_OFFSETOF(HrcStageMirror, m_uniform_sky) == 40u and
        PPR_OFFSETOF(HrcStageMirror, m_batch_interval_stride) == 44u and
        PPR_OFFSETOF(HrcStageMirror, m_sky_intensity) == 56u and
        PPR_OFFSETOF(HrcStageMirror, m_diffuse_boost) == 60u);

    constexpr u32 kHrcTestEdge = 16u;
    constexpr u32 kHrcTestTop = 3u;
    constexpr u32 kHrcTestCells = kHrcTestEdge * kHrcTestEdge;
    using HrcRgb = std::array<float, 3u>;
    using HrcField = std::array<HrcRgb, kHrcTestCells>;
    using HrcMediumWords = std::array<u32, 4u>;
    static_assert(sizeof(HrcRgb) == 12u and alignof(HrcRgb) == 4u);
    static_assert(sizeof(HrcMediumWords) == 16u and alignof(HrcMediumWords) == 4u);

    PPR_UNIT_TEST (gpu_hrc_bridge_projects_a_one_sided_sector_at_the_correct_azimuth) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);
        auto &device = fixture.device();

        shader::SharedModule module{};
        PPR_TEST_ASSERT(not fixture.m_shaders->loadModuleFromFile(
            std::filesystem::current_path() / "shaders" / "world_lighting_hrc.slang", "world_lighting_hrc",
            module.writeRef()));
        constexpr const char *entries[]{"hrcBridgeCH"};
        const auto program = makeProgram(device, module, entries);
        const auto pipeline = makeComputePipeline(device, program);

        constexpr u32 edge = 4u;
        constexpr u32 cells = edge * edge;
        constexpr u32 probes = cells / 4u;
        const float pi = std::numbers::pi_v<float>;
        const float sector_width = pi / 4.0f;
        constexpr HrcRgb peak{4.0f, 2.0f, 1.0f};
        constexpr std::array cell_scales{1.0f, 0.75f, 1.5f, 0.75f};
        std::array<HrcRgb, 8u * cells> sectors{};
        for (u32 s = 0u; s < 8u; ++s) {
            for (u32 y = 0u; y < edge; ++y) {
                for (u32 x = 0u; x < edge; ++x) {
                    const u32 probe = x / 2u + 2u * (y / 2u);
                    const u32 tap = x % 2u + 2u * (y % 2u);
                    // Probe 0 adds a one-sided lobe on [-pi/4,0] atop a
                    // uniform floor; unequal cell amplitudes average to peak.
                    // The others are uniform, alternating Nyquist, and black.
                    const float gain = probe == 0u ? 0.125f + (s == 0u ? cell_scales[tap] : 0.0f)
                                                   : float(probe == 1u or (probe == 2u and s % 2u == 0u));
                    auto &integral = sectors[s * cells + x + y * edge];
                    for (u32 channel = 0u; channel < peak.size(); ++channel) {
                        integral[channel] = peak[channel] * gain * sector_width;
                    }
                }
            }
        }

        const auto octants = makeStorageBuffer(device, sizeof(sectors), sizeof(HrcRgb), sectors.data());
        constexpr std::array<u32, cells> open{};
        const auto exposed = makeStorageBuffer(device, sizeof(open), sizeof(u32), open.data());
        const auto incident = makeStorageBuffer(device, sizeof(open), sizeof(u32), open.data());
        std::array<lighting::PackedDisplayCHAC, probes> display{};
        std::array<lighting::PackedFeedbackCH, probes> feedback{};
        const auto display_buffer = makeStorageBuffer(device, sizeof(display), sizeof(display.front()));
        const auto feedback_buffer = makeStorageBuffer(device, sizeof(feedback), sizeof(lighting::PackedFeedbackCH));
        rhi::ComPtr<rhi::ITexture> display_dc{};
        const rhi::TextureDesc dc_desc = lighting::displayCHTextureDesc(edge / 2u);
        PPR_TEST_ASSERT(not make_error_code(device.createTexture(dc_desc, nullptr, display_dc.writeRef())));

        const HrcStageMirror stage{.m_edge = edge};
        rhi::ShaderCursor constants{};
        PPR_TEST_ASSERT(
            not make_error_code(rhi::ShaderCursor{pipeline.m_root}["g_hrc_stage"].getDereferenced(constants)));
        PPR_TEST_ASSERT(not make_error_code(constants.setData(&stage, sizeof(stage))));
        bindBuffer(*pipeline.m_root, "g_hrc_bridge_octants", octants);
        bindBuffer(*pipeline.m_root, "g_hrc_exposed", exposed);
        bindBuffer(*pipeline.m_root, "g_hrc_display_incident", incident);
        bindBridgeExclusion(device, *pipeline.m_root, edge);
        PPR_TEST_ASSERT(not make_error_code(
            rhi::ShaderCursor{pipeline.m_root}["g_hrc_display_dc_out"].setBinding(rhi::Binding(display_dc))));
        bindBuffer(*pipeline.m_root, "g_hrc_display_ac_out", display_buffer);
        bindBuffer(*pipeline.m_root, "g_hrc_feedback_ch_out", feedback_buffer);

        auto encoder = makeEncoder(fixture);
        encoder->setBufferState(octants, rhi::ResourceState::ShaderResource);
        encoder->setBufferState(exposed, rhi::ResourceState::ShaderResource);
        encoder->setBufferState(incident, rhi::ResourceState::ShaderResource);
        encoder->setTextureState(display_dc, rhi::ResourceState::UnorderedAccess);
        auto *const pass = encoder->beginComputePass();
        PPR_TEST_ASSERT(pass != nullptr);
        pass->bindPipeline(pipeline.m_pipeline, pipeline.m_root);
        pass->dispatchCompute(1u, 1u, 1u);
        pass->end();
        submit(fixture, *encoder);

        PPR_TEST_ASSERT(not make_error_code(device.readBuffer(display_buffer, 0u, sizeof(display), display.data())));
        rhi::ComPtr<slang::IBlob> pixels{};
        rhi::SubresourceLayout layout{};
        PPR_TEST_ASSERT(not make_error_code(device.readTexture(display_dc, 0u, 0u, pixels.writeRef(), &layout)));

        // Display C0 is the direct binary16 rounding of the bridge's checked
        // FP32 coefficient, not of the decoded RGB9E5 feedback. Reconstruct the
        // same open-tap projection the shader uses.
        const float display_inv_y0 = 2.50662827463100050242f;
        const auto projected_display_c0 = [&](const u32 probe) {
            const u32 base_x = 2u * (probe % 2u);
            const u32 base_y = 2u * (probe / 2u);
            std::vector<float3> octant_mean(8u, float3{zero_v});
            for (u32 dy = 0u; dy < 2u; ++dy) {
                for (u32 dx = 0u; dx < 2u; ++dx) {
                    const u32 cell = base_x + dx + (base_y + dy) * edge;
                    for (u32 sector = 0u; sector < 8u; ++sector) {
                        const HrcRgb &integral = sectors[sector * cells + cell];
                        octant_mean[sector] += float3{integral[0], integral[1], integral[2]};
                    }
                }
            }

            float3 mean{zero_v};
            for (float3 &value: octant_mean) {
                value *= 1.0f / pi;
                mean += value;
            }
            mean *= 0.125f;
            return mean * display_inv_y0;
        };

        std::array<CH, probes> decoded_display{};
        for (u32 probe = 0u; probe < probes; ++probe) {
            constexpr u32 probe_edge = edge / 2u;
            const auto *const bytes = static_cast<const std::byte *>(pixels->getBufferPointer());
            const u64 offset = (probe / probe_edge) * layout.rowPitch +
                               (probe % probe_edge) * sizeof(lighting::DisplayCHTexel);
            lighting::DisplayCHTexel texel{};
            std::memcpy(&texel, bytes + offset, sizeof(texel));

            const float3 expected_c0 = projected_display_c0(probe);
            const std::array<u16, 4u> expected_channels{
                ::pP::details::encodeHalf(static_cast<double>(expected_c0.x)),
                ::pP::details::encodeHalf(static_cast<double>(expected_c0.y)),
                ::pP::details::encodeHalf(static_cast<double>(expected_c0.z)), 0u};
            PPR_TEST_ASSERT(texel.m_channels == expected_channels);
            decoded_display[probe] = lighting::unpackDisplayCH(texel, display[probe]);
        }

        constexpr std::array dc_factors{0.25f, 1.0f, 0.5f, 0.0f};
        constexpr std::array dc_tolerance{0.004f, 0.016f, 0.008f, 0.0f};
        const float dc_norm = std::sqrt(2.0f * pi);
        for (u32 probe = 0u; probe < probes; ++probe) {
            const auto &decoded = decoded_display[probe];
            const auto dc = decoded.m_coefficients[0u];
            const HrcRgb dc_read{dc.x, dc.y, dc.z};
            std::println("P6_BRIDGE_DC probe={} rgb=({:.6f},{:.6f},{:.6f})", probe, dc_read[0], dc_read[1], dc_read[2]);
            for (u32 channel = 0u; channel < peak.size(); ++channel) {
                const float expected = peak[channel] * dc_norm * dc_factors[probe];
                PPR_TEST_ASSERT(std::abs(dc_read[channel] - expected) <= dc_tolerance[probe]);
            }

            for (u32 order = 1u; order <= 4u; ++order) {
                const bool directional = probe == 0u and order < 4u;
                const float m = static_cast<float>(order);
                const float norm = 1.0f / (m * std::sqrt(pi));
                // Exact integrals of cos(m theta) and sin(m theta) over
                // [-pi/4,0], independent of the shader's centre-angle matrix.
                const float cosine = std::sin(m * sector_width) * norm;
                const float sine = (std::cos(m * sector_width) - 1.0f) * norm;
                const auto c = decoded.m_coefficients[2u * order - 1u];
                const auto s = decoded.m_coefficients[2u * order];
                const HrcRgb c_read{c.x, c.y, c.z};
                const HrcRgb s_read{s.x, s.y, s.z};
                if (probe == 0u) {
                    std::println(
                        "P6_BRIDGE_AC m={} c=({:.6f},{:.6f},{:.6f}) s=({:.6f},{:.6f},{:.6f})", order, c_read[0],
                        c_read[1], c_read[2], s_read[0], s_read[1], s_read[2]);
                }

                for (u32 channel = 0u; channel < peak.size(); ++channel) {
                    if (directional) {
                        // Half the shared int8 quantization step, rounded up.
                        PPR_TEST_ASSERT(std::abs(c_read[channel] - peak[channel] * cosine) <= 0.007f);
                        PPR_TEST_ASSERT(std::abs(s_read[channel] - peak[channel] * sine) <= 0.007f);
                    } else if (order == 4u or probe == 3u) {
                        PPR_TEST_ASSERT(c_read[channel] == 0.0f and s_read[channel] == 0.0f);
                    } else {
                        // The sector matrix is orthogonal here; its FP32
                        // summation can still leave cancellation noise.
                        PPR_TEST_ASSERT(std::abs(c_read[channel]) <= 2.0e-6f and std::abs(s_read[channel]) <= 2.0e-6f);
                    }
                }
            }
        }
    };

    PPR_UNIT_TEST (gpu_hrc_bridge_keeps_feedback_and_masks_dense_and_mixed_probes) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);
        auto &device = fixture.device();

        shader::SharedModule module{};
        PPR_TEST_ASSERT(not fixture.m_shaders->loadModuleFromFile(
            std::filesystem::current_path() / "shaders" / "world_lighting_hrc.slang", "world_lighting_hrc",
            module.writeRef()));
        constexpr const char *entries[]{"hrcBridgeCH"};
        const auto program = makeProgram(device, module, entries);
        const auto pipeline = makeComputePipeline(device, program);

        constexpr u32 edge = 4u;
        constexpr u32 cells = edge * edge;
        constexpr u32 probes = cells / 4u;
        constexpr u32 sink = 1u << 26u;
        const float pi = std::numbers::pi_v<float>;
        const float sector_width = pi / 4.0f;
        const float inv_y0 = 2.50662827463100050242f;
        constexpr std::array<float, 8u> sector_cos{
            0.9238795f, 0.9238795f, 0.3826834f, -0.3826834f, -0.9238795f, -0.9238795f, -0.3826834f, 0.3826834f};
        constexpr std::array<float, 8u> sector_sin{
            -0.3826834f, 0.3826834f, 0.9238795f, 0.9238795f, 0.3826834f, -0.3826834f, -0.9238795f, -0.9238795f};

        const auto sector_value = [](const u32 sector) {
            return HrcRgb{1.0f + 0.1f * float(sector), 0.5f + 0.05f * float(sector), 0.25f};
        };

        std::array<HrcRgb, 8u * cells> sectors{};
        for (u32 s = 0u; s < 8u; ++s) {
            for (u32 cell = 0u; cell < cells; ++cell) {
                const HrcRgb value = sector_value(s);
                for (u32 channel = 0u; channel < 3u; ++channel) {
                    sectors[s * cells + cell][channel] = value[channel] * sector_width;
                }
            }
        }
        const auto octants = makeStorageBuffer(device, sizeof(sectors), sizeof(HrcRgb), sectors.data());

        const float3 incident_rgb{0.75f, 0.5f, 0.25f};
        const auto incident_word = packRGB9E5(incident_rgb);
        PPR_TEST_ASSERT(incident_word.has_value());

        std::array<u32, cells> baseline_exposed{};
        std::array<u32, cells> baseline_incident{};
        std::array<u32, cells> mixed_exposed{};
        std::array<u32, cells> mixed_incident{};
        for (u32 probe = 0u; probe < probes; ++probe) {
            const u32 base_x = 2u * (probe % 2u);
            const u32 base_y = 2u * (probe / 2u);
            for (u32 tap = 0u; tap < 4u; ++tap) {
                const u32 cell = base_x + tap % 2u + (base_y + tap / 2u) * edge;
                const bool dense = probe == 0u or probe == 3u;
                const bool closed = dense or (probe == 1u and (tap == 0u or tap == 2u));
                if (closed) {
                    mixed_exposed[cell] = sink;
                    mixed_incident[cell] = *incident_word;
                }
            }
        }

        const auto baseline_exposed_buffer = makeStorageBuffer(
            device, sizeof(baseline_exposed), sizeof(u32), baseline_exposed.data());
        const auto baseline_incident_buffer = makeStorageBuffer(
            device, sizeof(baseline_incident), sizeof(u32), baseline_incident.data());
        const auto mixed_exposed_buffer = makeStorageBuffer(
            device, sizeof(mixed_exposed), sizeof(u32), mixed_exposed.data());
        const auto mixed_incident_buffer = makeStorageBuffer(
            device, sizeof(mixed_incident), sizeof(u32), mixed_incident.data());

        HrcStageMirror stage{.m_edge = edge};
        stage.m_status_record = 7u;
        rhi::ShaderCursor constants{};
        PPR_TEST_ASSERT(
            not make_error_code(rhi::ShaderCursor{pipeline.m_root}["g_hrc_stage"].getDereferenced(constants)));
        PPR_TEST_ASSERT(not make_error_code(constants.setData(&stage, sizeof(stage))));
        bindBuffer(*pipeline.m_root, "g_hrc_bridge_octants", octants);

        std::array<u32, 8u * 8u> status_words{};
        status_words.fill(0xffffffffu);
        const auto status_buffer = makeStorageBuffer(device, sizeof(status_words), sizeof(u32), status_words.data());
        bindBuffer(*pipeline.m_root, "g_numeric_status", status_buffer);

        const rhi::TextureDesc dc_desc = lighting::displayCHTextureDesc(edge / 2u);
        std::array<lighting::PackedDisplayCHAC, probes> display{};
        std::array<lighting::PackedFeedbackCH, probes> feedback{};
        const auto display_buffer = makeStorageBuffer(device, sizeof(display), sizeof(display.front()));
        const auto feedback_buffer = makeStorageBuffer(device, sizeof(feedback), sizeof(lighting::PackedFeedbackCH));
        rhi::ComPtr<rhi::ITexture> display_dc{};
        PPR_TEST_ASSERT(not make_error_code(device.createTexture(dc_desc, nullptr, display_dc.writeRef())));

        const auto run = [&](rhi::IBuffer *const exposure, rhi::IBuffer *const incident,
                             std::array<lighting::PackedFeedbackCH, probes> &feedback_out) {
            bindBuffer(*pipeline.m_root, "g_hrc_exposed", exposure);
            bindBuffer(*pipeline.m_root, "g_hrc_display_incident", incident);
            bindBridgeExclusion(device, *pipeline.m_root, edge);
            PPR_TEST_ASSERT(not make_error_code(
                rhi::ShaderCursor{pipeline.m_root}["g_hrc_display_dc_out"].setBinding(rhi::Binding(display_dc))));
            bindBuffer(*pipeline.m_root, "g_hrc_display_ac_out", display_buffer);
            bindBuffer(*pipeline.m_root, "g_hrc_feedback_ch_out", feedback_buffer);

            auto encoder = makeEncoder(fixture);
            encoder->setBufferState(octants, rhi::ResourceState::ShaderResource);
            encoder->setBufferState(exposure, rhi::ResourceState::ShaderResource);
            encoder->setBufferState(incident, rhi::ResourceState::ShaderResource);
            encoder->setTextureState(display_dc, rhi::ResourceState::UnorderedAccess);
            auto *const pass = encoder->beginComputePass();
            PPR_TEST_ASSERT(pass != nullptr);
            pass->bindPipeline(pipeline.m_pipeline, pipeline.m_root);
            pass->dispatchCompute(1u, 1u, 1u);
            pass->end();
            submit(fixture, *encoder);
            PPR_TEST_ASSERT(
                not make_error_code(device.readBuffer(feedback_buffer, 0u, sizeof(feedback), feedback_out.data())));
        };

        std::array<lighting::PackedFeedbackCH, probes> baseline_feedback{};
        run(baseline_exposed_buffer, baseline_incident_buffer, baseline_feedback);
        std::array<lighting::PackedFeedbackCH, probes> mixed_feedback{};
        run(mixed_exposed_buffer, mixed_incident_buffer, mixed_feedback);
        PPR_TEST_ASSERT(std::memcmp(mixed_feedback.data(), baseline_feedback.data(), sizeof(baseline_feedback)) == 0);

        // Finite contained channels keep their unequal values; neither run may
        // report invalid or range for them.
        std::array<u32, 8u * 8u> clean_words{};
        PPR_TEST_ASSERT(
            not make_error_code(device.readBuffer(status_buffer, 0u, sizeof(clean_words), clean_words.data())));
        PPR_TEST_ASSERT(clean_words[7u * 8u] == 0xffff'ffffu and clean_words[7u * 8u + 1u] == 0xffff'ffffu);
        const float3 open_c0 = lighting::unpackFeedbackCH(baseline_feedback[1u]).m_coefficients[0];
        PPR_TEST_ASSERT(std::isfinite(open_c0.x) and std::isfinite(open_c0.y) and std::isfinite(open_c0.z));
        PPR_TEST_ASSERT(open_c0.x > open_c0.y and open_c0.y > open_c0.z);

        const auto project = [&](const u32 open_mask, const float3 incident) {
            const u32 open_count = static_cast<u32>(std::popcount(open_mask));
            std::array<float3, 8u> octant;
            const float score = static_cast<float>(open_count) * sector_width / pi;
            for (u32 s = 0u; s < 8u; ++s) {
                const HrcRgb value = sector_value(s);
                octant[s] = float3{value[0], value[1], value[2]} * score;
            }

            float3 mean{0.0f, 0.0f, 0.0f};
            for (const float3 &value: octant)
                mean += value;
            mean *= 0.125f;

            CH field{};
            for (u32 coefficient = 0u; coefficient < 9u; ++coefficient) {
                field.m_coefficients[coefficient] = float3{0.0f, 0.0f, 0.0f};
            }
            field.m_coefficients[0] = (mean + incident) * inv_y0;
            for (u32 m = 1u; m <= 4u; ++m) {
                float3 cosine{0.0f, 0.0f, 0.0f};
                float3 sine{0.0f, 0.0f, 0.0f};
                for (u32 s = 0u; s < 8u; ++s) {
                    float c = 1.0f;
                    float sn = 0.0f;
                    for (u32 step = 0u; step < m; ++step) {
                        const float next_c = c * sector_cos[s] - sn * sector_sin[s];
                        sn = sn * sector_cos[s] + c * sector_sin[s];
                        c = next_c;
                    }
                    cosine += octant[s] * c;
                    sine += octant[s] * sn;
                }

                const float sector_scale = 2.0f *
                                           std::sin(static_cast<float>(m) * pi / 8.0f) /
                                           (static_cast<float>(m) * std::sqrt(pi));
                field.m_coefficients[2u * m - 1u] = cosine * sector_scale;
                field.m_coefficients[2u * m] = sine * sector_scale;
            }
            field.m_coefficients[7] = float3{0.0f, 0.0f, 0.0f};
            field.m_coefficients[8] = float3{0.0f, 0.0f, 0.0f};
            return field;
        };

        rhi::ComPtr<slang::IBlob> pixels{};
        rhi::SubresourceLayout layout{};
        PPR_TEST_ASSERT(not make_error_code(device.readTexture(display_dc, 0u, 0u, pixels.writeRef(), &layout)));
        PPR_TEST_ASSERT(not make_error_code(device.readBuffer(display_buffer, 0u, sizeof(display), display.data())));

        // The display texel is the direct binary16 rounding of the contained
        // FP32 C0 the bridge publishes, not the decoded RGB9E5 feedback.
        const auto contain_c0 = [](const float3 &value) {
            const std::array<float, 3u> original{value.x, value.y, value.z};
            std::array<float, 3u> contained{};
            for (u32 channel = 0u; channel < 3u; ++channel) {
                const float component = original[channel];
                contained[channel] = not std::isfinite(component) or component < 0.0f
                                         ? 0.0f
                                         : (std::min) (component, 65408.0f);
            }
            return contained;
        };
        const auto half_ulp = [](const u16 bits) {
            const int exponent = static_cast<int>((bits >> 10u) & 0x1fu);
            return std::ldexp(1.0f, exponent - 25);
        };

        for (u32 probe = 0u; probe < probes; ++probe) {
            const u32 open_mask = probe == 0u or probe == 3u ? 0u : (probe == 1u ? 0xau : 0xfu);
            const u32 sink_count = 4u - static_cast<u32>(std::popcount(open_mask));
            const float3 incident = incident_rgb * (0.25f * static_cast<float>(sink_count));
            const CH expected = project(open_mask, incident);
            const auto *const bytes = static_cast<const std::byte *>(pixels->getBufferPointer());
            const u64 offset = (probe / (edge / 2u)) * layout.rowPitch +
                               (probe % (edge / 2u)) * sizeof(lighting::DisplayCHTexel);
            lighting::DisplayCHTexel texel{};
            std::memcpy(&texel, bytes + offset, sizeof(texel));
            const CH decoded = lighting::unpackDisplayCH(texel, display[probe]);
            for (u32 coefficient = 0u; coefficient < 9u; ++coefficient) {
                const float3 actual = decoded.m_coefficients[coefficient];
                const float3 want = expected.m_coefficients[coefficient];
                for (u32 channel = 0u; channel < 3u; ++channel) {
                    PPR_TEST_ASSERT(std::abs(actual[channel] - want[channel]) <= 0.02f);
                }
            }

            const std::array<float, 3u> modeled_c0 = contain_c0(expected.m_coefficients[0]);
            PPR_TEST_ASSERT(texel.m_channels[3u] == 0u);
            for (u32 channel = 0u; channel < 3u; ++channel) {
                const float stored = ::pP::details::decodeHalf(texel.m_channels[channel]);
                const float half_step = texel.m_channels[channel] == 0u ? 0x1p-25f
                                                                        : 0.5f * half_ulp(texel.m_channels[channel]);
                PPR_TEST_ASSERT(std::abs(stored - modeled_c0[channel]) <= half_step);
            }
        }

        // A finite but unencodable DC coefficient is clamped and reported, not
        // published as black. Four max-range incident taps scale to 65408 after
        // the dense 0.25 factor, then to a coefficient above the codec limit.
        const auto huge_word = packRGB9E5(float3{65408.0f, 65408.0f, 65408.0f});
        PPR_TEST_ASSERT(huge_word.has_value());
        std::array<u32, cells> huge_exposed{};
        std::array<u32, cells> huge_incident{};
        for (u32 tap = 0u; tap < 4u; ++tap) {
            const u32 cell = tap % 2u + (tap / 2u) * edge;
            huge_exposed[cell] = sink;
            huge_incident[cell] = *huge_word;
        }
        const auto huge_exposed_buffer = makeStorageBuffer(
            device, sizeof(huge_exposed), sizeof(u32), huge_exposed.data());
        const auto huge_incident_buffer = makeStorageBuffer(
            device, sizeof(huge_incident), sizeof(u32), huge_incident.data());
        std::array<lighting::PackedFeedbackCH, probes> huge_feedback{};
        run(huge_exposed_buffer, huge_incident_buffer, huge_feedback);

        std::array<u32, 8u * 8u> reported{};
        PPR_TEST_ASSERT(not make_error_code(device.readBuffer(status_buffer, 0u, sizeof(reported), reported.data())));
        PPR_TEST_ASSERT(reported[7u * 8u + 1u] == 0x8000'0000u);
        PPR_TEST_ASSERT(not make_error_code(device.readTexture(display_dc, 0u, 0u, pixels.writeRef(), &layout)));
        const auto *const huge_bytes = static_cast<const std::byte *>(pixels->getBufferPointer());
        lighting::DisplayCHTexel huge_texel{};
        std::memcpy(&huge_texel, huge_bytes + (0u / (edge / 2u)) * layout.rowPitch, sizeof(huge_texel));
        const CH huge_decoded = lighting::unpackDisplayCH(huge_texel, display[0]);
        PPR_TEST_ASSERT(huge_decoded.m_coefficients[0].x > 0.0f);
        // The checked dense coefficient clamps to 65,408 before the direct
        // half store, so every visible channel is the exact half maximum and
        // alpha stays positive zero.
        PPR_TEST_ASSERT(huge_texel.m_channels == (std::array<u16, 4u>{0x7bfcu, 0x7bfcu, 0x7bfcu, 0u}));
    };

    // ------------------------------------------------------------------
    // H1 componentwise publication containment
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (gpu_hrc_containment_reports_each_category_and_preserves_good_channels) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);
        auto &device = fixture.device();

        constexpr u32 kNoFailure = 0xffff'ffffu;
        constexpr u32 kBridgeTag = 0x8000'0000u;
        const float nan = std::numeric_limits<float>::quiet_NaN();
        constexpr u32 kStatusRecord = 7u;

        // ------------------------------------------------------------------
        // production helper boundary
        // ------------------------------------------------------------------
        // The real bridge cannot receive arbitrary nonfinite C0: its octants are
        // validated draw output and its sink incident words are packed RGB9E5.
        // The production helpers are therefore exercised at their exact input
        // values with the same bindings the bridge uses.
        shader::SharedModule probe_module{};
        PPR_TEST_ASSERT(not fixture.m_shaders->loadModuleFromFile(
            std::filesystem::current_path() / "shaders" / "tests" / "world_lighting_hrc_containment_probe.slang",
            "world_lighting_hrc_containment_probe", probe_module.writeRef()));
        constexpr const char *probe_entries[]{"containmentBoundary"};
        const auto probe_program = makeProgram(device, probe_module, probe_entries);
        const auto probe_pipeline = makeComputePipeline(device, probe_program);

        // Invalid and range minima come from different invocations, so the two
        // status words are checked independently. Untagged indices model the
        // native draw/face boundary; the bridge uses bit 31 instead.
        constexpr u32 kInvalidIndex = 9u;
        constexpr u32 kRangeIndex = 6u;
        constexpr u32 kBothIndex = 12u;
        constexpr u32 kCleanIndex = 7u;

        const std::array<float4, 4u> c0_inputs{{
            float4{nan, 20.0f, 2.0f, 0.0f},
            float4{1.0f, 70000.0f, 2.0f, 0.0f},
            float4{nan, 70000.0f, 32.0f, 0.0f},
            float4{65408.0f, 32704.0f, 128.0f, 0.0f},
        }};
        const std::array<float4, 4u> ac_inputs{{
            float4{-1.0f, nan, 2.0f, 0.0f},
            float4{0.0f, 0.0f, 0.0f, 0.0f},
            float4{12.0f, nan, -7.0f, 0.0f},
            float4{0.0f, 0.0f, 0.0f, 0.0f},
        }};
        constexpr std::array<u32, 4u> input_indices{{kInvalidIndex, kRangeIndex, kBothIndex, kCleanIndex}};

        const auto c0_buffer = makeStorageBuffer(device, sizeof(c0_inputs), sizeof(float4), c0_inputs.data());
        const auto ac_buffer = makeStorageBuffer(device, sizeof(ac_inputs), sizeof(float4), ac_inputs.data());
        const auto index_buffer = makeStorageBuffer(device, sizeof(input_indices), sizeof(u32), input_indices.data());
        const auto c0_out_buffer = makeStorageBuffer(device, sizeof(c0_inputs), sizeof(float4));
        const auto ac_out_buffer = makeStorageBuffer(device, sizeof(ac_inputs), sizeof(float4));
        const auto dc_out_buffer = makeStorageBuffer(device, sizeof(input_indices), sizeof(u32));
        std::array<u32, 8u * 8u> clean_status{};
        clean_status.fill(kNoFailure);
        const auto helper_status = makeStorageBuffer(device, sizeof(clean_status), sizeof(u32), clean_status.data());

        const HrcStageMirror helper_stage{.m_edge = 4u, .m_status_record = kStatusRecord};
        rhi::ShaderCursor helper_constants{};
        PPR_TEST_ASSERT(not make_error_code(
            rhi::ShaderCursor{probe_pipeline.m_root}["g_hrc_stage"].getDereferenced(helper_constants)));
        PPR_TEST_ASSERT(not make_error_code(helper_constants.setData(&helper_stage, sizeof(helper_stage))));

        const CodecProbeParameters probe_parameters{.m_count = static_cast<u32>(c0_inputs.size())};
        rhi::ShaderCursor probe_constants{};
        PPR_TEST_ASSERT(not make_error_code(
            rhi::ShaderCursor{probe_pipeline.m_root}["g_containment_probe"].getDereferenced(probe_constants)));
        PPR_TEST_ASSERT(not make_error_code(probe_constants.setData(&probe_parameters, sizeof(probe_parameters))));

        bindBuffer(*probe_pipeline.m_root, "g_containment_c0_in", c0_buffer);
        bindBuffer(*probe_pipeline.m_root, "g_containment_ac_in", ac_buffer);
        bindBuffer(*probe_pipeline.m_root, "g_containment_index_in", index_buffer);
        bindBuffer(*probe_pipeline.m_root, "g_containment_c0_out", c0_out_buffer);
        bindBuffer(*probe_pipeline.m_root, "g_containment_ac_out", ac_out_buffer);
        bindBuffer(*probe_pipeline.m_root, "g_containment_dc_out", dc_out_buffer);

        const auto dispatch_helper = [&](rhi::IBuffer *const status) {
            bindBuffer(*probe_pipeline.m_root, "g_numeric_status", status);
            auto encoder = makeEncoder(fixture);
            auto *const pass = encoder->beginComputePass();
            PPR_TEST_ASSERT(pass != nullptr);
            pass->bindPipeline(probe_pipeline.m_pipeline, probe_pipeline.m_root);
            pass->dispatchCompute(1u, 1u, 1u);
            pass->end();
            submit(fixture, *encoder);
        };

        const auto read_status = [&](rhi::IBuffer *const status) {
            std::array<u32, 8u * 8u> words{};
            PPR_TEST_ASSERT(not make_error_code(device.readBuffer(status, 0u, sizeof(words), words.data())));
            return words;
        };

        dispatch_helper(helper_status);

        std::vector<float4> c0_outputs(c0_inputs.size(), float4{zero_v});
        std::vector<float4> ac_outputs(ac_inputs.size(), float4{zero_v});
        std::array<u32, 4u> dc_outputs{};
        PPR_TEST_ASSERT(not make_error_code(
            device.readBuffer(c0_out_buffer, 0u, c0_outputs.size() * sizeof(float4), c0_outputs.data())));
        PPR_TEST_ASSERT(not make_error_code(
            device.readBuffer(ac_out_buffer, 0u, ac_outputs.size() * sizeof(float4), ac_outputs.data())));
        PPR_TEST_ASSERT(
            not make_error_code(device.readBuffer(dc_out_buffer, 0u, sizeof(dc_outputs), dc_outputs.data())));

        // Invalid, unencodable and valid components are classified from the
        // original value: the good channels survive and the overflow clamps.
        PPR_TEST_ASSERT(c0_outputs[0u].x == 0.0f and c0_outputs[0u].y == 20.0f and c0_outputs[0u].z == 2.0f);
        PPR_TEST_ASSERT(c0_outputs[1u].x == 1.0f and c0_outputs[1u].y == 65408.0f and c0_outputs[1u].z == 2.0f);
        PPR_TEST_ASSERT(c0_outputs[2u].x == 0.0f and c0_outputs[2u].y == 65408.0f and c0_outputs[2u].z == 32.0f);
        PPR_TEST_ASSERT(c0_outputs[3u].x == 65408.0f and c0_outputs[3u].y == 32704.0f and c0_outputs[3u].z == 128.0f);
        PPR_TEST_ASSERT(dc_outputs[2u] == *packRGB9E5(float3{0.0f, 65408.0f, 32.0f}));
        PPR_TEST_ASSERT(dc_outputs[3u] == *packRGB9E5(float3{65408.0f, 32704.0f, 128.0f}));

        // Signed AC keeps its finite negative lobe; only the nonfinite
        // component is zeroed and reported.
        PPR_TEST_ASSERT(ac_outputs[0u].x == -1.0f and ac_outputs[0u].y == 0.0f and ac_outputs[0u].z == 2.0f);
        PPR_TEST_ASSERT(ac_outputs[2u].x == 12.0f and ac_outputs[2u].y == 0.0f and ac_outputs[2u].z == -7.0f);

        const auto helper_words = read_status(helper_status.get());
        PPR_TEST_ASSERT(helper_words[kStatusRecord * 8u] == kInvalidIndex);
        PPR_TEST_ASSERT(helper_words[kStatusRecord * 8u + 1u] == kRangeIndex);
        for (u32 word = 2u; word < 8u; ++word) {
            PPR_TEST_ASSERT(helper_words[kStatusRecord * 8u + word] == kNoFailure);
        }

        // ------------------------------------------------------------------
        // real bridge: all-open, mixed and dense paths
        // ------------------------------------------------------------------
        shader::SharedModule hrc_module{};
        PPR_TEST_ASSERT(not fixture.m_shaders->loadModuleFromFile(
            std::filesystem::current_path() / "shaders" / "world_lighting_hrc.slang", "world_lighting_hrc",
            hrc_module.writeRef()));
        constexpr const char *hrc_entries[]{"hrcBridgeCH"};
        const auto hrc_program = makeProgram(device, hrc_module, hrc_entries);
        const auto pipeline = makeComputePipeline(device, hrc_program);

        constexpr u32 edge = 4u;
        constexpr u32 cells = edge * edge;
        constexpr u32 probes = cells / 4u;
        constexpr u32 sink = 1u << 26u;
        const float pi = std::numbers::pi_v<float>;
        // A uniform sector integral projects to C0 = integral * 4 / (pi * Y0).
        const float c0_per_integral = 4.0f * 2.50662827463100050242f / pi;

        const auto fill_probe = [&](std::array<HrcRgb, 8u * cells> &target, const u32 probe, const float3 c0) {
            const HrcRgb integral{c0.x / c0_per_integral, c0.y / c0_per_integral, c0.z / c0_per_integral};
            const u32 base_x = 2u * (probe % 2u);
            const u32 base_y = 2u * (probe / 2u);
            for (u32 sector = 0u; sector < 8u; ++sector) {
                for (u32 dy = 0u; dy < 2u; ++dy) {
                    for (u32 dx = 0u; dx < 2u; ++dx) {
                        target[sector * cells + base_x + dx + (base_y + dy) * edge] = integral;
                    }
                }
            }
        };

        // All-open probe 0: NaN red and an above-cap mean green are contained,
        // one lower sector keeps a finite signed green lobe, blue stays valid.
        std::array<HrcRgb, 8u * cells> open_sectors{};
        fill_probe(open_sectors, 0u, float3{nan, 70000.0f, 2.0f});
        for (u32 dy = 0u; dy < 2u; ++dy) {
            for (u32 dx = 0u; dx < 2u; ++dx) {
                open_sectors[0u * cells + dx + dy * edge][1u] = 40000.0f / c0_per_integral;
            }
        }

        // Mixed probe 2 and dense probe 3 keep clean zero feedback; only their
        // sink incident box overflows the display coefficient.
        const std::array<HrcRgb, 8u * cells> clean_sectors{};
        constexpr u32 mixed_base_x = 2u * (2u % 2u);
        constexpr u32 mixed_base_y = 2u * (2u / 2u);
        std::array<u32, cells> mixed_exposed{};
        std::array<u32, cells> mixed_incident{};
        for (u32 tap = 0u; tap < 4u; ++tap) {
            if (tap % 2u != 0u)
                continue;

            mixed_exposed[mixed_base_x + tap % 2u + (mixed_base_y + tap / 2u) * edge] = sink;
        }
        std::array<u32, cells> dense_exposed{};
        std::array<u32, cells> dense_incident{};
        for (u32 tap = 0u; tap < 4u; ++tap) {
            const u32 cell = 2u + tap % 2u + (2u + tap / 2u) * edge;
            dense_exposed[cell] = sink;
        }
        const auto huge_word = packRGB9E5(float3{65408.0f, 65408.0f, 65408.0f});
        PPR_TEST_ASSERT(huge_word.has_value());
        // Probe 2 taps 0 and 2 are the sink cells.
        mixed_incident[mixed_base_x + mixed_base_y * edge] = *huge_word;
        mixed_incident[mixed_base_x + (mixed_base_y + 1u) * edge] = *huge_word;
        for (u32 tap = 0u; tap < 4u; ++tap) {
            dense_incident[2u + tap % 2u + (2u + tap / 2u) * edge] = *huge_word;
        }

        const auto octants_open = makeStorageBuffer(device, sizeof(open_sectors), sizeof(HrcRgb), open_sectors.data());
        const auto octants_clean = makeStorageBuffer(
            device, sizeof(clean_sectors), sizeof(HrcRgb), clean_sectors.data());
        const std::array<u32, cells> empty_cells{};
        const auto empty_exposure = makeStorageBuffer(device, sizeof(empty_cells), sizeof(u32), empty_cells.data());
        const auto empty_incident = makeStorageBuffer(device, sizeof(empty_cells), sizeof(u32), empty_cells.data());
        const auto mixed_exposed_buffer = makeStorageBuffer(
            device, sizeof(mixed_exposed), sizeof(u32), mixed_exposed.data());
        const auto mixed_incident_buffer = makeStorageBuffer(
            device, sizeof(mixed_incident), sizeof(u32), mixed_incident.data());
        const auto dense_exposed_buffer = makeStorageBuffer(
            device, sizeof(dense_exposed), sizeof(u32), dense_exposed.data());
        const auto dense_incident_buffer = makeStorageBuffer(
            device, sizeof(dense_incident), sizeof(u32), dense_incident.data());

        const auto bridge_status_1 = makeStorageBuffer(device, sizeof(clean_status), sizeof(u32), clean_status.data());
        const auto bridge_status_2 = makeStorageBuffer(device, sizeof(clean_status), sizeof(u32), clean_status.data());
        const auto bridge_status_3 = makeStorageBuffer(device, sizeof(clean_status), sizeof(u32), clean_status.data());

        const HrcStageMirror bridge_stage{.m_edge = edge, .m_status_record = kStatusRecord};
        rhi::ShaderCursor constants{};
        PPR_TEST_ASSERT(
            not make_error_code(rhi::ShaderCursor{pipeline.m_root}["g_hrc_stage"].getDereferenced(constants)));
        PPR_TEST_ASSERT(not make_error_code(constants.setData(&bridge_stage, sizeof(bridge_stage))));

        std::array<lighting::PackedDisplayCHAC, probes> display{};
        std::array<lighting::PackedFeedbackCH, probes> feedback{};
        const auto display_buffer = makeStorageBuffer(device, sizeof(display), sizeof(display.front()));
        const auto feedback_buffer = makeStorageBuffer(device, sizeof(feedback), sizeof(lighting::PackedFeedbackCH));
        rhi::ComPtr<rhi::ITexture> display_dc{};
        const rhi::TextureDesc dc_desc = lighting::displayCHTextureDesc(edge / 2u);
        PPR_TEST_ASSERT(not make_error_code(device.createTexture(dc_desc, nullptr, display_dc.writeRef())));

        const auto bridge_run = [&](rhi::IBuffer *const octants, rhi::IBuffer *const exposure,
                                    rhi::IBuffer *const incident, rhi::IBuffer *const status) {
            bindBuffer(*pipeline.m_root, "g_hrc_bridge_octants", octants);
            bindBuffer(*pipeline.m_root, "g_hrc_exposed", exposure);
            bindBuffer(*pipeline.m_root, "g_hrc_display_incident", incident);
            bindBridgeExclusion(device, *pipeline.m_root, edge);
            bindBuffer(*pipeline.m_root, "g_numeric_status", status);
            PPR_TEST_ASSERT(not make_error_code(
                rhi::ShaderCursor{pipeline.m_root}["g_hrc_display_dc_out"].setBinding(rhi::Binding(display_dc))));
            bindBuffer(*pipeline.m_root, "g_hrc_display_ac_out", display_buffer);
            bindBuffer(*pipeline.m_root, "g_hrc_feedback_ch_out", feedback_buffer);

            auto encoder = makeEncoder(fixture);
            encoder->setBufferState(octants, rhi::ResourceState::ShaderResource);
            encoder->setBufferState(exposure, rhi::ResourceState::ShaderResource);
            encoder->setBufferState(incident, rhi::ResourceState::ShaderResource);
            encoder->setBufferState(status, rhi::ResourceState::UnorderedAccess);
            encoder->setTextureState(display_dc, rhi::ResourceState::UnorderedAccess);
            auto *const pass = encoder->beginComputePass();
            PPR_TEST_ASSERT(pass != nullptr);
            pass->bindPipeline(pipeline.m_pipeline, pipeline.m_root);
            pass->dispatchCompute(1u, 1u, 1u);
            pass->end();
            submit(fixture, *encoder);
        };

        const auto read_bridge = [&](rhi::IBuffer *const status) {
            PPR_TEST_ASSERT(
                not make_error_code(device.readBuffer(feedback_buffer, 0u, sizeof(feedback), feedback.data())));
            PPR_TEST_ASSERT(
                not make_error_code(device.readBuffer(display_buffer, 0u, sizeof(display), display.data())));
            return read_status(status);
        };

        const auto read_texel = [&](const u32 probe) {
            rhi::ComPtr<slang::IBlob> pixels{};
            rhi::SubresourceLayout layout{};
            PPR_TEST_ASSERT(not make_error_code(device.readTexture(display_dc, 0u, 0u, pixels.writeRef(), &layout)));
            const auto *const bytes = static_cast<const std::byte *>(pixels->getBufferPointer());
            const u64 offset = (probe / (edge / 2u)) * layout.rowPitch +
                               (probe % (edge / 2u)) * sizeof(lighting::DisplayCHTexel);
            lighting::DisplayCHTexel texel{};
            std::memcpy(&texel, bytes + offset, sizeof(texel));
            return texel;
        };

        // A native (untagged) failure wins the minimum over a tagged probe
        // failure of the same category in one bounded witness.
        bridge_run(octants_open.get(), empty_exposure.get(), empty_incident.get(), helper_status.get());
        const auto shared_words = read_status(helper_status.get());
        PPR_TEST_ASSERT(shared_words[kStatusRecord * 8u] == kInvalidIndex);
        PPR_TEST_ASSERT(shared_words[kStatusRecord * 8u + 1u] == kRangeIndex);

        // The diagnostic decodes the domain from the same word the ticket holds.
        PPR_TEST_ASSERT(not numericIndexIsBridgeProbe(shared_words[kStatusRecord * 8u]));
        PPR_TEST_ASSERT(numericIndexValue(shared_words[kStatusRecord * 8u]) == kInvalidIndex);

        bridge_run(octants_open.get(), empty_exposure.get(), empty_incident.get(), bridge_status_1.get());
        const auto open_words = read_bridge(bridge_status_1.get());
        PPR_TEST_ASSERT(open_words[kStatusRecord * 8u] == (kBridgeTag | 0u));
        PPR_TEST_ASSERT(open_words[kStatusRecord * 8u + 1u] == (kBridgeTag | 0u));
        PPR_TEST_ASSERT(numericIndexIsBridgeProbe(open_words[kStatusRecord * 8u]));
        PPR_TEST_ASSERT(numericIndexValue(open_words[kStatusRecord * 8u + 1u]) == 0u);
        for (u32 word = 2u; word < 8u; ++word) {
            PPR_TEST_ASSERT(open_words[kStatusRecord * 8u + word] == kNoFailure);
        }

        const CH open_feedback = lighting::unpackFeedbackCH(feedback[0u]);
        PPR_TEST_ASSERT(open_feedback.m_coefficients[0].x == 0.0f);
        PPR_TEST_ASSERT(open_feedback.m_coefficients[0].y == 65408.0f);
        PPR_TEST_ASSERT((feedback[0u].m_words[2u] & 0xffu) == 0u);
        PPR_TEST_ASSERT((display[0u].m_words[0u] & 0xffu) == 0u);

        const lighting::DisplayCHTexel open_texel = read_texel(0u);
        PPR_TEST_ASSERT(open_texel.m_channels[0u] == 0u);
        PPR_TEST_ASSERT(open_texel.m_channels[1u] == 0x7bfcu);

        bridge_run(octants_clean.get(), mixed_exposed_buffer.get(), mixed_incident_buffer.get(), bridge_status_2.get());
        const auto mixed_words = read_bridge(bridge_status_2.get());
        PPR_TEST_ASSERT(mixed_words[kStatusRecord * 8u] == kNoFailure);
        PPR_TEST_ASSERT(mixed_words[kStatusRecord * 8u + 1u] == (kBridgeTag | 2u));
        PPR_TEST_ASSERT(numericIndexIsBridgeProbe(mixed_words[kStatusRecord * 8u + 1u]));
        PPR_TEST_ASSERT(numericIndexValue(mixed_words[kStatusRecord * 8u + 1u]) == 2u);
        PPR_TEST_ASSERT(feedback[2u].m_words == (std::array<u32, 7u>{}));

        const lighting::DisplayCHTexel mixed_texel = read_texel(2u);
        PPR_TEST_ASSERT(
            mixed_texel.m_channels[0u] == 0x7bfcu and
            mixed_texel.m_channels[1u] == 0x7bfcu and
            mixed_texel.m_channels[2u] == 0x7bfcu);

        bridge_run(octants_clean.get(), dense_exposed_buffer.get(), dense_incident_buffer.get(), bridge_status_3.get());
        const auto dense_words = read_bridge(bridge_status_3.get());
        PPR_TEST_ASSERT(dense_words[kStatusRecord * 8u] == kNoFailure);
        PPR_TEST_ASSERT(dense_words[kStatusRecord * 8u + 1u] == (kBridgeTag | 3u));
        PPR_TEST_ASSERT(feedback[3u].m_words == (std::array<u32, 7u>{}));

        const lighting::DisplayCHTexel dense_texel = read_texel(3u);
        PPR_TEST_ASSERT(
            dense_texel.m_channels[0u] == 0x7bfcu and
            dense_texel.m_channels[1u] == 0x7bfcu and
            dense_texel.m_channels[2u] == 0x7bfcu);
    };

    // ------------------------------------------------------------------
    // Format C direct binary16 display C0
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (gpu_hrc_bridge_writes_independent_half_display_dc) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);
        auto &device = fixture.device();

        shader::SharedModule module{};
        PPR_TEST_ASSERT(not fixture.m_shaders->loadModuleFromFile(
            std::filesystem::current_path() / "shaders" / "world_lighting_hrc.slang", "world_lighting_hrc",
            module.writeRef()));
        constexpr const char *entries[]{"hrcBridgeCH"};
        const auto program = makeProgram(device, module, entries);
        const auto pipeline = makeComputePipeline(device, program);

        constexpr u32 edge = 4u;
        constexpr u32 cells = edge * edge;
        constexpr u32 probes = cells / 4u;
        const float pi = std::numbers::pi_v<float>;
        // A uniform sector integral projects to C0 = integral * 4 / (pi * Y0).
        const float c0_per_integral = 4.0f * 2.50662827463100050242f / pi;
        const float3 target{32.0f, 0.025f, 0.004f};
        const HrcRgb integral{target.x / c0_per_integral, target.y / c0_per_integral, target.z / c0_per_integral};
        std::array<HrcRgb, 8u * cells> sectors{};
        sectors.fill(integral);
        const auto octants = makeStorageBuffer(device, sizeof(sectors), sizeof(HrcRgb), sectors.data());

        const std::array<u32, cells> empty_cells{};
        const auto exposed = makeStorageBuffer(device, sizeof(empty_cells), sizeof(u32), empty_cells.data());
        const auto incident = makeStorageBuffer(device, sizeof(empty_cells), sizeof(u32), empty_cells.data());

        const HrcStageMirror stage{.m_edge = edge, .m_status_record = 7u};
        rhi::ShaderCursor constants{};
        PPR_TEST_ASSERT(
            not make_error_code(rhi::ShaderCursor{pipeline.m_root}["g_hrc_stage"].getDereferenced(constants)));
        PPR_TEST_ASSERT(not make_error_code(constants.setData(&stage, sizeof(stage))));
        bindBuffer(*pipeline.m_root, "g_hrc_bridge_octants", octants);
        bindBuffer(*pipeline.m_root, "g_hrc_exposed", exposed);
        bindBuffer(*pipeline.m_root, "g_hrc_display_incident", incident);
        bindBridgeExclusion(device, *pipeline.m_root, edge);

        std::array<u32, 8u * 8u> status_words{};
        status_words.fill(0xffff'ffffu);
        const auto status_buffer = makeStorageBuffer(device, sizeof(status_words), sizeof(u32), status_words.data());
        bindBuffer(*pipeline.m_root, "g_numeric_status", status_buffer);

        std::array<lighting::PackedDisplayCHAC, probes> display{};
        std::array<lighting::PackedFeedbackCH, probes> feedback{};
        const auto display_buffer = makeStorageBuffer(device, sizeof(display), sizeof(display.front()));
        const auto feedback_buffer = makeStorageBuffer(device, sizeof(feedback), sizeof(lighting::PackedFeedbackCH));
        rhi::ComPtr<rhi::ITexture> display_dc{};
        const rhi::TextureDesc dc_desc = lighting::displayCHTextureDesc(edge / 2u);
        PPR_TEST_ASSERT(not make_error_code(device.createTexture(dc_desc, nullptr, display_dc.writeRef())));

        PPR_TEST_ASSERT(not make_error_code(
            rhi::ShaderCursor{pipeline.m_root}["g_hrc_display_dc_out"].setBinding(rhi::Binding(display_dc))));
        bindBuffer(*pipeline.m_root, "g_hrc_display_ac_out", display_buffer);
        bindBuffer(*pipeline.m_root, "g_hrc_feedback_ch_out", feedback_buffer);

        auto encoder = makeEncoder(fixture);
        encoder->setBufferState(octants, rhi::ResourceState::ShaderResource);
        encoder->setBufferState(exposed, rhi::ResourceState::ShaderResource);
        encoder->setBufferState(incident, rhi::ResourceState::ShaderResource);
        encoder->setTextureState(display_dc, rhi::ResourceState::UnorderedAccess);
        auto *const pass = encoder->beginComputePass();
        PPR_TEST_ASSERT(pass != nullptr);
        pass->bindPipeline(pipeline.m_pipeline, pipeline.m_root);
        pass->dispatchCompute(1u, 1u, 1u);
        pass->end();
        submit(fixture, *encoder);

        PPR_TEST_ASSERT(not make_error_code(device.readBuffer(feedback_buffer, 0u, sizeof(feedback), feedback.data())));
        rhi::ComPtr<slang::IBlob> pixels{};
        rhi::SubresourceLayout layout{};
        PPR_TEST_ASSERT(not make_error_code(device.readTexture(display_dc, 0u, 0u, pixels.writeRef(), &layout)));

        for (u32 probe = 0u; probe < probes; ++probe) {
            const auto *const bytes = static_cast<const std::byte *>(pixels->getBufferPointer());
            const u64 offset = (probe / (edge / 2u)) * layout.rowPitch +
                               (probe % (edge / 2u)) * sizeof(lighting::DisplayCHTexel);
            lighting::DisplayCHTexel texel{};
            std::memcpy(&texel, bytes + offset, sizeof(texel));

            // Independent binary16 exponents: the weak channels survive the
            // bright red exactly as the direct-half conversion rounds them.
            PPR_TEST_ASSERT(texel.m_channels == (std::array<u16, 4u>{0x5000u, 0x2666u, 0x1c19u, 0u}));

            // Raw RGB9E5 feedback keeps its existing shared exponent and
            // therefore cannot represent the weak channels.
            const float3 feedback_c0 = lighting::unpackFeedbackCH(feedback[probe]).m_coefficients[0];
            PPR_TEST_ASSERT(feedback_c0.x == 32.0f and feedback_c0.y == 0.0f and feedback_c0.z == 0.0f);
        }

        const auto reported = [&] {
            std::array<u32, 8u * 8u> words{};
            PPR_TEST_ASSERT(not make_error_code(device.readBuffer(status_buffer, 0u, sizeof(words), words.data())));
            return words;
        }();
        PPR_TEST_ASSERT(reported[7u * 8u] == 0xffff'ffffu and reported[7u * 8u + 1u] == 0xffff'ffffu);
    };

    struct HrcScalarResult {
        HrcField m_draw{};
        std::array<u32, kHrcTestCells> m_display_incident{};
        std::array<HrcMediumWords, kHrcTestCells> m_medium{};
        std::array<HrcMediumWords, kHrcTestCells> m_empty_medium{};
        std::vector<HrcWords> m_intervals;
        std::array<u32, kHrcTestTop + 1u> m_offsets{};
    };

    // Seeded draw inputs for the reduced signed-face check. The prior field is
    // written to every fine probe, and the exposed words select the sink faces
    // the production draw reads.
    struct HrcDrawSeed {
        CH m_prior{};
        std::array<u32, kHrcTestCells> m_exposed{};
        lighting::SourceMaterial m_material{};
    };

    [[nodiscard]] u32 hrcTestCount(const u32 level, const bool intervals) {
        return ((kHrcTestEdge / 2u) >> level) * kHrcTestEdge * ((2u << level) + u32(intervals));
    }

    struct HrcBindingProbe {
        u32 m_range_multiplier{1u};
        u32 m_extra_source_bindings{};
    };

    [[nodiscard]] HrcScalarResult hrcRunScalar(
        UnitTest::IRun &run, const u32 scene, const bool uniform_sky, const u32 quadrants = 4u, const i32 sky_hour = -1,
        const bool batched = false, const bool check_source_transition = false, const HrcBindingProbe bindings = {},
        const HrcDrawSeed *const draw_seed = nullptr, const float sky_intensity = 5.0f,
        const float diffuse_boost = 0.0f) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(run);
        auto &device = fixture.device();

        shader::SharedModule module{};
        PPR_TEST_ASSERT(not fixture.m_shaders->loadModuleFromFile(
            std::filesystem::current_path() / "shaders" / "world_lighting_hrc.slang", "world_lighting_hrc",
            module.writeRef()));
        // The production shader exposes one entry point per stage. The reduced
        // harness mirrors that mapping instead of the retired single entry.
        constexpr std::array<const char *, 6u> entry_names{
            "hrcSource", "hrcTrace", "hrcUpsweep", "hrcSky", "hrcDown", "hrcDrawCells"};
        const auto entry_for = [&](const u32 operation) -> u32 {
            switch (operation) {
                case 0u: return 1u; // kHrcTrace
                case 1u: return 2u; // kHrcUp
                case 2u: return 3u; // kHrcTerminal
                case 3u: return 4u; // kHrcDown
                case 4u: return 5u; // kHrcDraw
                case 7u: return 0u; // kHrcWriteSource
                default: return static_cast<u32>(entry_names.size());
            }
        };
        std::array<rhi::ComPtr<rhi::IShaderProgram>, entry_names.size()> programs{};
        std::array<rhi::ComPtr<rhi::IComputePipeline>, entry_names.size()> pipelines{};
        for (u32 entry = 0u; entry < entry_names.size(); ++entry) {
            const char *single[]{entry_names[entry]};
            programs[entry] = makeProgram(device, module, single);
            const auto stage_pipeline = makeComputePipeline(device, programs[entry]);
            pipelines[entry] = stage_pipeline.m_pipeline;
        }

        HrcScalarResult result;
        std::array<float, (4u << kHrcTestTop) - 2u> widths{};
        u32 records = 0u;
        for (u32 level = 0u; level <= kHrcTestTop; ++level) {
            result.m_offsets[level] = records;
            records += hrcTestCount(level, true);

            const u32 count = 2u << level;
            const float half = 0.5f * static_cast<float>(count);
            for (u32 dir = 0u; dir < count; ++dir) {
                const float lo = (static_cast<float>(dir) - half) / half;
                widths[count - 2u + dir] = std::atan(lo + 1.0f / half) - std::atan(lo);
            }
        }

        PPR_TEST_ASSERT(not batched or quadrants == 4u);
        const u32 sets = batched ? 4u : 1u;
        const u32 stored_records = records * sets;
        result.m_intervals.resize(stored_records);
        const auto intervals = makeStorageBuffer(
            device, stored_records * sizeof(HrcWords) * bindings.m_range_multiplier, sizeof(HrcWords));
        constexpr u32 radiance_stride = 8u;
        const std::array radiance{
            makeStorageBuffer(
                device, sets * kHrcTestCells * radiance_stride * bindings.m_range_multiplier, radiance_stride),
            makeStorageBuffer(
                device, sets * kHrcTestCells * radiance_stride * bindings.m_range_multiplier, radiance_stride),
        };
        const auto octants = makeStorageBuffer(device, 8u * sizeof(HrcField), sizeof(HrcRgb));
        const auto previous_medium = check_source_transition
                                         ? makeStorageBuffer(
                                               device, kHrcTestCells * sizeof(HrcMediumWords), sizeof(HrcMediumWords))
                                         : rhi::ComPtr<rhi::IBuffer>{};
        const auto cones = makeStorageBuffer(device, sizeof(widths), sizeof(float), widths.data());
        constexpr NumericStatusRecord clean_status{};
        const auto status = makeStorageBuffer(device, sizeof(clean_status), sizeof(u32), &clean_status);

        // Empty authored publication (scene 0) and a black prior field even
        // when an opaque synthetic hit enters the shared face gather.
        constexpr std::array<u32, kHrcTestCells> empty{};
        constexpr std::array<u32, kHrcTestCells> no_winner = [] {
            std::array<u32, kHrcTestCells> winners{};
            winners.fill(0xffff'ffffu);
            return winners;
        }();
        constexpr GridTerrainVisual vacuum_visual{};
        const lighting::SourceMaterial material = draw_seed ? draw_seed->m_material : lighting::SourceMaterial{};
        const auto resolved = makeStorageBuffer(device, sizeof(empty), sizeof(u32), empty.data());
        const auto roles = makeStorageBuffer(device, sizeof(empty), sizeof(u32), empty.data());
        const auto display_incident = makeStorageBuffer(device, sizeof(empty), sizeof(u32));
        const auto fill = makeStorageBuffer(device, sizeof(empty), sizeof(u32), empty.data());
        const auto winner = makeStorageBuffer(device, sizeof(no_winner), sizeof(u32), no_winner.data());
        const auto visuals = makeStorageBuffer(device, sizeof(vacuum_visual), sizeof(vacuum_visual), &vacuum_visual);
        const auto materials = makeStorageBuffer(device, sizeof(material), sizeof(material), &material);
        const std::vector<u8> thermal_data(lighting::kThermalLutBytes);
        const auto thermal = makeStorageBuffer(
            device, thermal_data.size(), lighting::kThermalLutStride, thermal_data.data());
        std::array<lighting::PackedFeedbackCH, (kHrcTestEdge / 2u) * (kHrcTestEdge / 2u)> prior_words{};
        if (draw_seed != nullptr) {
            const auto packed_prior = lighting::packFeedbackCH(draw_seed->m_prior);
            PPR_TEST_ASSERT(packed_prior.has_value());
            std::ranges::fill(prior_words, *packed_prior);
        }

        std::array<u32, kHrcTestCells> exposed_words{};
        if (draw_seed != nullptr) {
            exposed_words = draw_seed->m_exposed;
        }

        const auto prior = makeStorageBuffer(
            device, sizeof(prior_words), sizeof(lighting::PackedFeedbackCH), prior_words.data());
        const auto exposed = makeStorageBuffer(device, sizeof(exposed_words), sizeof(u32), exposed_words.data());
        std::array<HrcMediumWords, kHrcTestCells> poisoned_medium{};
        poisoned_medium.fill({0xffff'ffffu, 0xffff'ffffu, 0xffff'ffffu, 0xffff'ffffu});
        const auto medium = makeStorageBuffer(
            device, sizeof(poisoned_medium), sizeof(HrcMediumWords), poisoned_medium.data());

        auto encoder = makeEncoder(fixture);
        for (rhi::IBuffer *const buffer:
            {cones.get(), resolved.get(), roles.get(), fill.get(), winner.get(), visuals.get(), materials.get(),
                thermal.get(), prior.get(), exposed.get()}) {
            encoder->setBufferState(buffer, rhi::ResourceState::ShaderResource);
        }

        // Keep the roots alive for the whole submission. The reduced harness
        // gives each recorded stage its own constants and buffer roles.
        std::vector<rhi::ComPtr<rhi::IShaderObject>> roots;
        u32 write = 0u;
        const auto dispatch = [&](const HrcStageMirror &stage, const u32 count, const u32 groups_z = 1u) {
            const u32 entry = entry_for(stage.m_operation);
            auto &root = roots.emplace_back();
            PPR_TEST_ASSERT(not make_error_code(device.createRootShaderObject(programs[entry], root.writeRef())));
            rhi::ShaderCursor constants{};
            PPR_TEST_ASSERT(not make_error_code(rhi::ShaderCursor{root}["g_hrc_stage"].getDereferenced(constants)));
            PPR_TEST_ASSERT(not make_error_code(constants.setData(&stage, sizeof(stage))));

            const auto bind = [&](const char *name, rhi::IBuffer *buffer) {
                const rhi::ShaderCursor cursor = rhi::ShaderCursor{root}[name];
                PPR_TEST_ASSERT(cursor.isValid());
                bindBuffer(*root, name, buffer);
            };

            if (entry == 0u or entry == 1u or entry == 5u) {
                bind("g_resolved_cells", resolved);
                bind("g_cell_fill", fill);
                bind("g_best_row", winner);
                bind("g_source_materials", materials);
                bind("g_fine_ch", prior);
            }

            if (entry == 0u) {
                encoder->setBufferState(medium, rhi::ResourceState::UnorderedAccess);
                bind("g_hrc_medium_out", medium);
                bind("g_cell_role", roles);
                bind("g_visuals", visuals);
                bind("g_thermal_lut", thermal);
            } else if (entry == 1u or entry == 5u) {
                encoder->setBufferState(medium, rhi::ResourceState::ShaderResource);
                bind("g_hrc_medium", medium);
            }

            if (entry >= 1u and entry <= 4u) {
                bind("g_hrc_intervals", intervals);
            }

            if (entry >= 3u and entry <= 5u) {
                bind("g_hrc_cones", cones);
            }

            if (entry == 4u or entry == 5u) {
                encoder->setBufferState(radiance[write ^ 1u], rhi::ResourceState::ShaderResource);
                bind("g_hrc_r_in", radiance[write ^ 1u]);
            }

            if (entry == 3u or entry == 4u) {
                encoder->setBufferState(radiance[write], rhi::ResourceState::UnorderedAccess);
                bind("g_hrc_r_out", radiance[write]);
            }

            if (entry == 5u) {
                bind("g_hrc_octants", octants);
                // The reduced scene's exposed words are seeded by the signed
                // face test; an unseeded run keeps today's all-zero field.
                bind("g_hrc_exposed", exposed);
                bind("g_hrc_display_incident_out", display_incident);
            }

            if (entry == 0u or entry >= 3u) {
                bind("g_numeric_status", status);
            }

            auto *const pass = encoder->beginComputePass();
            PPR_TEST_ASSERT(pass != nullptr);
            pass->bindPipeline(pipelines[entry], root);
            pass->dispatchCompute((count + 63u) / 64u, 1u, groups_z);
            pass->end();
            encoder->globalBarrier();
        };

        const HrcStageMirror prepare_source{
            .m_edge = kHrcTestEdge, .m_operation = 7u, .m_scene = scene, .m_diffuse_boost = diffuse_boost};
        dispatch(prepare_source, kHrcTestCells);
        // Each pass exercises the complete concrete HRC layout. Only one
        // group executes; it rewrites the same already-valid source prefix.
        for (u32 binding = 0u; binding < bindings.m_extra_source_bindings; ++binding) {
            dispatch(prepare_source, 1u);
        }

        const u32 batches = batched ? 1u : quadrants;
        for (u32 quadrant = 0u; quadrant < batches; ++quadrant) {
            HrcStageMirror stage{
                .m_edge = kHrcTestEdge,
                .m_quadrant = quadrant,
                .m_sky_hour = sky_hour,
                .m_scene = scene,
                .m_uniform_sky = static_cast<u32>(uniform_sky),
                .m_batch_interval_stride = batched ? records : 0u,
                .m_sky_intensity = sky_intensity,
                .m_diffuse_boost = diffuse_boost};
            for (u32 level = 0u; level <= kHrcTestTop; ++level) {
                stage.m_level = level;
                stage.m_operation = level < 2u ? 0u : 1u;
                stage.m_interval_offset = result.m_offsets[level];
                stage.m_adjacent_offset = level == 0u ? 0u : result.m_offsets[level - 1u];
                dispatch(stage, hrcTestCount(level, true), sets);
            }

            stage.m_operation = 2u;
            dispatch(stage, hrcTestCount(kHrcTestTop, false), sets);
            for (u32 reverse = kHrcTestTop; reverse > 0u; --reverse) {
                const u32 level = reverse - 1u;
                write ^= 1u;
                stage.m_level = level;
                stage.m_operation = 3u;
                stage.m_interval_offset = result.m_offsets[level];
                stage.m_adjacent_offset = result.m_offsets[level + 1u];
                dispatch(stage, hrcTestCount(level, false), sets);
            }

            write ^= 1u;
            stage.m_operation = 4u;
            dispatch(stage, kHrcTestCells, sets);
        }

        if (check_source_transition) {
            encoder->setBufferState(medium, rhi::ResourceState::CopySource);
            encoder->setBufferState(previous_medium, rhi::ResourceState::CopyDestination);
            encoder->copyBuffer(previous_medium, 0u, medium, 0u, kHrcTestCells * sizeof(HrcMediumWords));
            encoder->setBufferState(medium, rhi::ResourceState::UnorderedAccess);
            // The poisoned medium was first overwritten by the selected
            // emitting fixture. Now switch explicitly to the empty publication.
            const HrcStageMirror empty_source{.m_edge = kHrcTestEdge, .m_operation = 7u, .m_scene = 0u};
            dispatch(empty_source, kHrcTestCells);
        }
        submit(fixture, *encoder);

        NumericStatusRecord reported{};
        PPR_TEST_ASSERT(not make_error_code(device.readBuffer(status, 0u, sizeof(reported), &reported)));
        run.log(std::format("HRC_SCALAR_STATUS invalid={} range={}", reported.m_invalid_index, reported.m_range_index));
        PPR_TEST_ASSERT(reported.m_invalid_index == kNoNumericIndex and reported.m_range_index == kNoNumericIndex);

        // Reconstruct the summed field from the eight production draw sectors:
        // every dispatched quadrant contributes its two side values at the
        // rotated world position.
        std::array<HrcField, 8u> sectors{};
        PPR_TEST_ASSERT(not make_error_code(device.readBuffer(octants, 0u, sizeof(sectors), sectors.data())));
        const u32 quadrant_sectors = 2u * (batched ? 4u : quadrants);
        for (u32 index = 0u; index < kHrcTestCells; ++index) {
            for (u32 channel = 0u; channel < 3u; ++channel) {
                float sum = 0.0f;
                for (u32 sector = 0u; sector < quadrant_sectors; ++sector) {
                    sum += sectors[sector][index][channel];
                }

                result.m_draw[index][channel] = sum;
            }
        }

        PPR_TEST_ASSERT(not make_error_code(device.readBuffer(
            display_incident, 0u, sizeof(result.m_display_incident), result.m_display_incident.data())));

        PPR_TEST_ASSERT(not make_error_code(
            device.readBuffer(intervals, 0u, stored_records * sizeof(HrcWords), result.m_intervals.data())));
        if (check_source_transition) {
            PPR_TEST_ASSERT(not make_error_code(
                device.readBuffer(previous_medium, 0u, sizeof(poisoned_medium), result.m_medium.data())));
            PPR_TEST_ASSERT(not make_error_code(
                device.readBuffer(medium, 0u, sizeof(poisoned_medium), result.m_empty_medium.data())));
        }
        return result;
    }

    PPR_UNIT_TEST (gpu_reduced_source_overwrites_poison_and_emitting_to_empty) {
        const auto fixture = hrcRunScalar(_, 4u, false, 4u, -1, false, true);
        const auto bright = packRGB9E5(float3{256.0f, 128.0f, 64.0f});
        PPR_TEST_ASSERT(bright.has_value());

        for (u32 index = 0u; index < kHrcTestCells; ++index) {
            const bool emitter = index % kHrcTestEdge == kHrcTestEdge / 2u + 1u;
            PPR_TEST_ASSERT(fixture.m_medium[index][1] == (emitter ? *bright : 0u));
            PPR_TEST_ASSERT(fixture.m_empty_medium[index] == HrcMediumWords{});
        }
    };

    PPR_UNIT_TEST (scalar_pilot_admits_then_rejects_missing_inputs_before_publication) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);

        WorldLightingPass pass;
        PPR_DEFER {
            PPR_TEST_ASSERT(not pass.shutdown());
        };
        PPR_TEST_ASSERT(not pass.initialize(*fixture.m_shaders, std::filesystem::current_path()));
        const auto encoder = makeEncoder(fixture);
        const PreRenderContext context{fixture.device(), *encoder, kFenceValueNone, {}};
        const WorldLightingFrame pilot{};

        // The owner-authorized shared RHI binding allowance admits the pilot;
        // missing projection inputs are rejected before any publication.
        PPR_TEST_ASSERT(pass.prepare(context, lighting::WorldLightingInputs{}, pilot) == std::errc::not_connected);
        PPR_TEST_ASSERT(pass.acceptedFrameForTest() == 0u);
        PPR_TEST_ASSERT(
            pass.fineCHDcForTest() == nullptr and
            pass.fineCHAcForTest() == nullptr and
            not pass.currentFineCHAvailable());
        PPR_TEST_ASSERT(not pass.holdAcceptedAttempt() and not pass.inspectionAvailable());

        rhi::ShaderCursor absent{};
        PPR_TEST_ASSERT(pass.bindFineCH(absent) == std::errc::not_connected);
        PPR_TEST_ASSERT(pass.bind(absent) == std::errc::not_connected);
    };

    PPR_UNIT_TEST (gpu_reduced_scalar_vacuum_sky_corners_and_quadrants) {
        const auto black = hrcRunScalar(_, 0u, false);
        const auto sky = hrcRunScalar(_, 0u, true);
        const auto quadrant = hrcRunScalar(_, 0u, true, 1u);
        const auto outdoor = hrcRunScalar(_, 0u, false, 4u, 12);
        const auto zero_intensity = hrcRunScalar(_, 0u, false, 4u, 12, false, false, {}, nullptr, 0.0f);
        const auto half_intensity = hrcRunScalar(_, 0u, false, 4u, 12, false, false, {}, nullptr, 2.5f);
        PPR_TEST_ASSERT(std::memcmp(black.m_draw.data(), zero_intensity.m_draw.data(), sizeof(black.m_draw)) == 0);

        constexpr std::array colors{0.25, 0.5, 1.0};
        constexpr double turn = 2.0 * std::numbers::pi;
        constexpr std::array sky_rgb{0.2, 0.5, 1.0};
        constexpr std::array sun_rgb{20.0, 10.0, 2.0};
        const double sun_integral = (std::atan(8.0 * (turn - 5.0)) - std::atan(-40.0)) / 8.0;

        for (u32 index = 0u; index < kHrcTestCells; ++index) {
            for (u32 channel = 0u; channel < colors.size(); ++channel) {
                PPR_TEST_ASSERT(black.m_draw[index][channel] == 0.0f);
                PPR_TEST_ASSERT(
                    std::abs(static_cast<double>(sky.m_draw[index][channel]) - turn * colors[channel]) < 0.01);
                PPR_TEST_ASSERT(
                    std::abs(static_cast<double>(quadrant.m_draw[index][channel]) - 0.25 * turn * colors[channel]) <
                    0.01);
                const double incident = (sky_rgb[channel] * turn + sun_rgb[channel] * sun_integral) * turn * 5.0 / 6.0;
                PPR_TEST_ASSERT(std::abs(static_cast<double>(outdoor.m_draw[index][channel]) - incident) < 0.03);
                PPR_TEST_ASSERT(half_intensity.m_draw[index][channel] == outdoor.m_draw[index][channel] * 0.5f);
            }
        }
    };

    PPR_UNIT_TEST (gpu_diffuse_boost_scales_prior_face_feedback_only) {
        constexpr u32 kEmittingWall{3u};
        const auto emission = hrcRunScalar(_, kEmittingWall, false);
        const auto boosted_emission = hrcRunScalar(
            _, kEmittingWall, false, 4u, -1, false, false, {}, nullptr, 5.0f, 2.0f);
        PPR_TEST_ASSERT(
            std::memcmp(emission.m_draw.data(), boosted_emission.m_draw.data(), sizeof(emission.m_draw)) == 0);

        HrcDrawSeed seed{};
        seed.m_prior = zeroCH();
        seed.m_prior.m_coefficients[0] = float3{2.0f, 2.0f, 2.0f};
        const auto diffuse = packRGB9E5(float3{0.5f, 0.5f, 0.5f});
        PPR_TEST_ASSERT(diffuse.has_value());
        seed.m_material.m_diffuse = *diffuse;

        const auto original = hrcRunScalar(_, kEmittingWall, false, 4u, -1, false, false, {}, &seed);
        const auto boosted = hrcRunScalar(_, kEmittingWall, false, 4u, -1, false, false, {}, &seed, 5.0f, 2.0f);
        float strongest_feedback = 0.0f;
        for (u32 index = 0u; index < kHrcTestCells; ++index) {
            for (u32 channel = 0u; channel < 3u; ++channel) {
                const float intrinsic = emission.m_draw[index][channel];
                const float feedback = original.m_draw[index][channel] - intrinsic;
                strongest_feedback = std::max(strongest_feedback, feedback);
                PPR_TEST_ASSERT(std::abs(boosted.m_draw[index][channel] - (intrinsic + 3.0f * feedback)) < 0.02f);
            }
        }

        PPR_TEST_ASSERT(strongest_feedback > 0.1f);
    };

    PPR_UNIT_TEST (gpu_reduced_scalar_optics_and_rotation) {
        const auto homogeneous = hrcRunScalar(_, 1u, false);
        const auto layered = hrcRunScalar(_, 2u, false, 1u);
        constexpr std::array sigma{0.05, 0.1, 0.2};
        constexpr std::array source{1.0, 0.75, 0.5};
        constexpr std::array strong_sigma{0.5, 0.3, 0.18};
        constexpr std::array strong_source{0.25, 0.5, 1.0};

        // The two traced levels include both parities, not an interleaved
        // approximation of one. Horizontal rays are analytic native slabs.
        for (u32 level = 0u; level < 2u; ++level) {
            const u32 directions = 2u << level;
            for (u32 parity = 0u; parity < 2u; ++parity) {
                const u32 record = layered.m_offsets[level] +
                                   parity * (kHrcTestEdge / 2u) * (directions + 1u) +
                                   directions / 2u;
                for (u32 channel = 0u; channel < sigma.size(); ++channel) {
                    const auto expected = hrcReferenceSlab(sigma[channel], source[channel], directions);
                    const auto &words = layered.m_intervals[record];
                    PPR_TEST_ASSERT(std::abs(hrcTaggedT(hrcComponent(words, channel + 3u)) - expected.m_t) <= 0.01);
                    PPR_TEST_ASSERT(
                        std::abs(static_cast<double>(halfValue(hrcComponent(words, channel))) - expected.m_l) <= 0.01);
                }
            }
        }

        // The horizontal top interval stops at the actual exit (x=16), not
        // at the biased probe endpoint (x=16.501).
        const auto &top = layered.m_intervals[layered.m_offsets[kHrcTestTop] + (1u << kHrcTestTop)];
        for (u32 channel = 0u; channel < sigma.size(); ++channel) {
            const double weak_depth = sigma[channel] * 7.499;
            const HrcReferenceRay near{source[channel] * -std::expm1(-weak_depth), std::exp(-weak_depth)};
            const auto far = hrcReferenceSlab(strong_sigma[channel], strong_source[channel], 8u);
            const auto expected = hrcReferenceOver(near, far);
            PPR_TEST_ASSERT(std::abs(hrcTaggedT(hrcComponent(top, channel + 3u)) - expected.m_t) <= 0.01);
            PPR_TEST_ASSERT(
                std::abs(static_cast<double>(halfValue(hrcComponent(top, channel))) - expected.m_l) <= 0.01);
        }

        for (u32 y = 0u; y < kHrcTestEdge; ++y) {
            for (u32 x = 0u; x < kHrcTestEdge; ++x) {
                const u32 index = y * kHrcTestEdge + x;
                const u32 rotated = x * kHrcTestEdge + kHrcTestEdge - 1u - y;
                for (u32 channel = 0u; channel < sigma.size(); ++channel) {
                    PPR_TEST_ASSERT(
                        std::abs(homogeneous.m_draw[index][channel] - homogeneous.m_draw[rotated][channel]) < 0.01f);
                }
            }
        }
    };

    PPR_UNIT_TEST (gpu_solid_faces_publish_the_signed_first_order_lobe) {
        // Production draw geometry: one sink cell with the requested axial
        // exposure bits. Every fine probe carries the same decoded prior, so the
        // bilinear sample is exactly that coefficient set.
        constexpr float kChY0{0.39894228040143267794f};
        constexpr float kFirstOrder{0.78539816339744830962f * 0.56418958354775628694f};
        constexpr u32 kExposedSink{1u << 26u};
        constexpr u32 kAxisShift{22u};
        constexpr std::array<u32, 4u> kAxes{1u << 0u, 1u << 1u, 1u << 2u, 1u << 3u};
        constexpr u32 kWest{0u};
        constexpr u32 kEast{1u};
        constexpr u32 kNorth{3u};
        constexpr u32 kCell{8u * kHrcTestEdge + 8u};

        const auto makePrior = [](const float cosine, const float sine) {
            CH prior = zeroCH();
            prior.m_coefficients[0] = float3{10000.0f, 10000.0f, 10000.0f};
            prior.m_coefficients[1] = float3{cosine, cosine, cosine};
            prior.m_coefficients[2] = float3{sine, sine, sine};
            return prior;
        };

        const auto runFace = [&](const CH &prior, const u32 first_axis, const u32 second_axis) {
            HrcDrawSeed seed{};
            seed.m_prior = prior;
            seed.m_exposed[kCell] = kExposedSink | (kAxes[first_axis] << kAxisShift);
            if (second_axis != first_axis) {
                seed.m_exposed[kCell] |= kAxes[second_axis] << kAxisShift;
            }

            return hrcRunScalar(_, 0u, false, 1u, -1, false, false, {}, &seed);
        };

        // A buried cell has no axial exposure bit; its low-offset word points at
        // the nearest open cell and the projection normalizes that offset before
        // applying both first-order coefficients.
        const auto runDiagonal = [&](const CH &prior) {
            HrcDrawSeed seed{};
            seed.m_prior = prior;
            seed.m_exposed[kCell] = kExposedSink | 3u | (4u << 11u);
            return hrcRunScalar(_, 0u, false, 1u, -1, false, false, {}, &seed);
        };

        const auto expectedFace = [&](const CH &prior, const float signed_term) {
            const auto packed = lighting::packFeedbackCH(prior);
            PPR_TEST_ASSERT(packed.has_value());
            const CH decoded = lighting::unpackFeedbackCH(*packed);
            return std::max(0.0f, decoded.m_coefficients[0].x * kChY0 + signed_term);
        };

        const auto expectedDiagonal = [&](const CH &prior) {
            const auto packed = lighting::packFeedbackCH(prior);
            PPR_TEST_ASSERT(packed.has_value());
            const CH decoded = lighting::unpackFeedbackCH(*packed);
            const float first = decoded.m_coefficients[1].x * (3.0f / 5.0f) +
                                decoded.m_coefficients[2].x * (4.0f / 5.0f);
            return std::max(0.0f, decoded.m_coefficients[0].x * kChY0 + first * kFirstOrder);
        };

        const auto assertFace = [&](const HrcScalarResult &result, const float expected) {
            const float3 actual = unpackRGB9E5(result.m_display_incident[kCell]);
            for (const float channel: {actual.x, actual.y, actual.z}) {
                PPR_TEST_ASSERT(std::abs(channel - expected) <= 9.0f);
            }
        };

        constexpr float kVisible{1000.0f};
        const auto packed_a = lighting::packFeedbackCH(makePrior(kVisible, 0.0f));
        PPR_TEST_ASSERT(packed_a.has_value());
        const float decoded_a = lighting::unpackFeedbackCH(*packed_a).m_coefficients[1].x;
        const auto positive = makePrior(kVisible, 0.0f);
        const auto negative = makePrior(-kVisible, 0.0f);

        // East samples the receiver-to-open-neighbour direction with a plus
        // first-order term for positive Cc1 and a minus term for negative Cc1.
        assertFace(runFace(positive, kEast, kEast), expectedFace(positive, decoded_a * kFirstOrder));
        assertFace(runFace(negative, kEast, kEast), expectedFace(negative, -decoded_a * kFirstOrder));

        // West flips the sign for the same positive coefficient.
        assertFace(runFace(positive, kWest, kWest), expectedFace(positive, -decoded_a * kFirstOrder));

        // North uses Cs1 on the other axis.
        const auto sine_prior = makePrior(0.0f, kVisible);
        const auto packed_sine = lighting::packFeedbackCH(sine_prior);
        PPR_TEST_ASSERT(packed_sine.has_value());
        const float decoded_sine = lighting::unpackFeedbackCH(*packed_sine).m_coefficients[2].x;
        assertFace(runFace(sine_prior, kNorth, kNorth), expectedFace(sine_prior, decoded_sine * kFirstOrder));

        // Two exposed faces keep the componentwise maximum: with positive Cc1
        // the east face is the brighter of east and west.
        assertFace(runFace(positive, kEast, kWest), expectedFace(positive, decoded_a * kFirstOrder));

        // A buried diagonal normalizes the open offset before combining both
        // first-order coefficients; it is not an axial sign or the raw length.
        const auto diagonal = makePrior(600.0f, 800.0f);
        assertFace(runDiagonal(diagonal), expectedDiagonal(diagonal));

        _.log(
            std::format(
                "WORLD_LIGHTING_CODEC signed_face dc={} east={} west={} north={} diagonal={}",
                expectedFace(positive, 0.0f), expectedFace(positive, decoded_a * kFirstOrder),
                expectedFace(positive, -decoded_a * kFirstOrder), expectedFace(sine_prior, decoded_sine * kFirstOrder),
                expectedDiagonal(diagonal)));
    };

    PPR_UNIT_TEST (gpu_reduced_serialized_matches_batched_at_asymmetric_boundaries) {
        const auto serialized = hrcRunScalar(_, 6u, false, 4u, 7);
        const auto batched = hrcRunScalar(_, 6u, false, 4u, 7, true);
        const auto records = serialized.m_intervals.size();
        PPR_TEST_ASSERT(batched.m_intervals.size() == 4u * records);

        // The serialized pyramid holds the fourth quadrant when complete.
        PPR_TEST_ASSERT(
            std::ranges::equal(serialized.m_intervals, std::span{batched.m_intervals}.subspan(3u * records)));
        PPR_TEST_ASSERT(serialized.m_draw == batched.m_draw);

        // Non-degenerate colored fixture: the opposing corners must not
        // collapse to the same value or a scalar monochrome field.
        PPR_TEST_ASSERT(serialized.m_draw.front() != serialized.m_draw.back());
        PPR_TEST_ASSERT(serialized.m_draw.front()[0] != serialized.m_draw.front()[1]);
    };

    PPR_UNIT_TEST (gpu_reduced_hrc_binding_range_and_pool_pressure_probe) {
        // API-dump replay distinguishes three devices in this fixed order:
        // baseline extent, doubled bound buffer ranges, and pool pressure.
        const auto regular = hrcRunScalar(_, 6u, false);
        const auto padded = hrcRunScalar(_, 6u, false, 4u, -1, false, false, {.m_range_multiplier = 2u});
        const auto pressure = hrcRunScalar(_, 6u, false, 4u, -1, false, false, {.m_extra_source_bindings = 540u});

        PPR_TEST_ASSERT(regular.m_intervals == padded.m_intervals and regular.m_intervals == pressure.m_intervals);
        PPR_TEST_ASSERT(regular.m_draw == padded.m_draw and regular.m_draw == pressure.m_draw);
    };

    // ------------------------------------------------------------------
    // unbound full-size descriptor requirements
    // ------------------------------------------------------------------

    struct HrcLedgerBytes {
        u64 m_payload{};
        u64 m_rounded{};

        void add(const HrcLedgerBytes amount) {
            m_payload += amount.m_payload;
            m_rounded += amount.m_rounded;
        }
    };

    PPR_UNIT_TEST (gpu_hrc_full_descriptor_requirements_without_world_allocation) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);
        auto &device = fixture.device();

        constexpr u32 edge = WorldLightingPass::kWorldEdge;
        constexpr u64 cells = WorldLightingPass::kCellCount;
        constexpr u32 slots = WorldLightingPass::kStatusRingSize;
        constexpr u64 mib = 1024u * 1024u;
        constexpr u64 core_limit = 160u * mib;
        constexpr u64 transport_limit = 208u * mib;
        constexpr u64 pilot_total_limit = 256u * mib;
        constexpr u64 shared_binding_allowance = WorldLightingPass::kHrcSharedBindingAllowanceBytes;
        // Phase 1 no longer gates on the pilot memory envelope: the reference
        // batching shape holds four rotations.
        constexpr u64 quadrants = 4u;
        constexpr auto storage = static_cast<rhi::BufferUsage>(
            static_cast<u32>(rhi::BufferUsage::ShaderResource) |
            static_cast<u32>(rhi::BufferUsage::UnorderedAccess) |
            static_cast<u32>(rhi::BufferUsage::CopySource));
        constexpr auto projection_storage = static_cast<rhi::BufferUsage>(
            static_cast<u32>(storage) | static_cast<u32>(rhi::BufferUsage::CopyDestination));
        constexpr auto indirect_storage = static_cast<rhi::BufferUsage>(
            static_cast<u32>(rhi::BufferUsage::UnorderedAccess) | static_cast<u32>(rhi::BufferUsage::IndirectArgument));
        const auto query_buffer = [&](const char *const name, const u64 bytes, const u32 stride, const u32 count,
                                      const rhi::BufferUsage usage = rhi::BufferUsage::None,
                                      const rhi::MemoryType memory = rhi::MemoryType::DeviceLocal) {
            rhi::BufferDesc desc{};
            desc.size = bytes;
            desc.elementSize = stride;
            desc.memoryType = memory;
            desc.usage = usage == rhi::BufferUsage::None ? storage : usage;
            ::rhi::ResourceMemoryRequirements requirements{};
            PPR_TEST_ASSERT(not make_error_code(device.getBufferMemoryRequirements(desc, &requirements)));
            PPR_TEST_ASSERT(requirements.size >= bytes and requirements.alignment != 0u);
            std::println(
                "HRC_LEDGER {} count={} stride={} payload_each={} rounded_each={} align={}", name, count, stride, bytes,
                requirements.size, requirements.alignment);
            return HrcLedgerBytes{bytes * count, requirements.size * count};
        };

        u64 interval_records = 0u;
        for (u32 level = 0u; level <= 9u; ++level) {
            const u64 records = ((edge / 2u) >> level) * edge * ((2u << level) + 1u);
            std::println("HRC_LEDGER_LEVEL {} records={} logical_bytes={}", level, records, records * sizeof(HrcWords));
            interval_records += records;
        }
        auto core = query_buffer("intervals", interval_records * sizeof(HrcWords), sizeof(HrcWords), quadrants);
        core.add(query_buffer("ping_pong_radiance", cells * 8u, 8u, 2u * quadrants));

        auto transport = core;
        constexpr u32 medium_stride = 4u * sizeof(u32);
        transport.add(query_buffer("medium", cells * medium_stride, medium_stride, 1u));
        transport.add(
            query_buffer("feedback_ch", WorldLightingPass::kFineCHBytes, sizeof(lighting::PackedFeedbackCH), 2u));
        transport.add(query_buffer("display_ac", lighting::kDisplayCHAcBytes, sizeof(lighting::PackedDisplayCHAC), 2u));
        ::rhi::ResourceMemoryRequirements dc{};
        PPR_TEST_ASSERT(
            not make_error_code(device.getTextureMemoryRequirements(lighting::displayCHTextureDesc(), &dc)));
        PPR_TEST_ASSERT(dc.size >= lighting::kDisplayCHDcBytes and dc.alignment != 0u);
        std::println(
            "HRC_LEDGER display_dc count=2 stride={} payload_each={} rounded_each={} align={}",
            sizeof(lighting::DisplayCHTexel), lighting::kDisplayCHDcBytes, dc.size, dc.alignment);
        transport.add({2u * lighting::kDisplayCHDcBytes, 2u * dc.size});
        transport.add(query_buffer("display_incident", cells * sizeof(u32), sizeof(u32), 1u));
        // Jump flood alternates the persistent offsets with the projection
        // winner-key scratch already accounted for below.
        transport.add(query_buffer("exposed_offsets", cells * sizeof(u32), sizeof(u32), 1u));
        transport.add(query_buffer("exposure_dispatch", 3u * sizeof(u32), sizeof(u32), 1u, indirect_storage));
        transport.add(query_buffer("draw_sectors", cells * sizeof(HrcRgb), sizeof(HrcRgb), 8u));
        transport.add(query_buffer(
            "direct_mapped_cone_widths", ((4u << WorldLightingPass::kHrcTop) - 2u) * sizeof(float), sizeof(float), 1u,
            rhi::BufferUsage::ShaderResource, rhi::MemoryType::Upload));

        HrcLedgerBytes shared{};
        shared.add(query_buffer(
            "projection_words", cells * sizeof(u32), sizeof(u32), WorldLightingPass::kScratchGridCount + 2u,
            projection_storage));
        shared.add(query_buffer(
            "empty_metadata", sizeof(GridParticleMetadataRow), sizeof(GridParticleMetadataRow), 1u,
            projection_storage));
        shared.add(query_buffer(
            "numeric_status", WorldLightingPass::kStatusAttemptBytes, sizeof(u32), slots, projection_storage));
        shared.add(query_buffer(
            "status_readback", WorldLightingPass::kStatusAttemptBytes, 0u, slots, rhi::BufferUsage::CopyDestination,
            rhi::MemoryType::ReadBack));

        auto total = transport;
        total.add(shared);
        // Per-plane descriptor rounding is an accounting estimate; production
        // combines all planes of a family into one buffer.
        std::println(
            "HRC_LEDGER_TOTAL core={}/{} transport={}/{} shared={}/{} total={}/{}", core.m_payload, core.m_rounded,
            transport.m_payload, transport.m_rounded, shared.m_payload, shared.m_rounded, total.m_payload,
            total.m_rounded);
        // Report the Vulkan standard upload page size. Descriptor requirements
        // do not establish live upload page counts or a startup peak.
        if (device.getDeviceType() == rhi::DeviceType::Vulkan) {
            const ::rhi::DeviceDesc defaults{};
            constexpr auto staging_usage = static_cast<rhi::BufferUsage>(
                static_cast<u32>(rhi::BufferUsage::CopySource) | static_cast<u32>(rhi::BufferUsage::CopyDestination));
            (void) query_buffer(
                "shared_retained_upload_page", defaults.stagingHeapPageSize, 0u, 1u, staging_usage,
                rhi::MemoryType::Upload);
        }

        // Descriptor assertions are not an allocation authorization.
        // Timing, transient binding, upload and deferred resources are not
        // included. The allowance is historical, not a measured binding cost.
        std::println("HRC_LEDGER_SHARED_BINDING historical_allowance={}", shared_binding_allowance);
        std::println(
            "HRC_LEDGER_BATCHED quadrants={} core={} transport={} total={} historical_limits={}/{}/{}", quadrants,
            core.m_rounded, transport.m_rounded, total.m_rounded, core_limit, transport_limit, pilot_total_limit);
    };

    // ------------------------------------------------------------------
    // committed thermal table and binary64 reference
    // ------------------------------------------------------------------

    [[nodiscard]] Array<u8> readThermalTable() {
        Array<u8> bytes(kThermalLutBytes);
        std::ifstream file{std::filesystem::current_path() / "lighting" / "thermal_lut.bin", std::ios::binary};
        PPR_TEST_ASSERT(file.is_open());
        file.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        PPR_TEST_ASSERT(file.gcount() == static_cast<std::streamsize>(bytes.size()));
        return bytes;
    }

    [[nodiscard]] double tableValue(const Array<u8> &bytes, const u32 row, const u32 channel) noexcept {
        u32 bits{};
        std::memcpy(&bits, bytes.data() + row * kThermalLutStride + channel * sizeof(u32), sizeof(bits));
        return static_cast<double>(std::bit_cast<float>(bits));
    }

    [[nodiscard]] RgbReference sampleThermalTable(const Array<u8> &bytes, const double kelvin) noexcept {
        if (kelvin <= kThermalLutMinKelvin) {
            return {};
        }

        const double q = (kThermalLutRows - 1u) *
                         std::log(kelvin / kThermalLutMinKelvin) /
                         std::log(kThermalLutMaxKelvin / kThermalLutMinKelvin);
        const u32 lower = (std::min) (static_cast<u32>(std::floor(q)), kThermalLutRows - 1u);
        const u32 upper = (std::min) (lower + 1u, kThermalLutRows - 1u);
        const float fraction = static_cast<float>(q - static_cast<double>(lower));

        const double weight = static_cast<double>(fraction);
        const auto interpolate = [&](const u32 channel) {
            return tableValue(bytes, lower, channel) +
                   (tableValue(bytes, upper, channel) - tableValue(bytes, lower, channel)) * weight;
        };
        return {interpolate(0u), interpolate(1u), interpolate(2u)};
    }

    PPR_UNIT_TEST (binary64_reference_calibration_and_committed_table) {
        const double reference_y = calibrationY();
        PPR_TEST_ASSERT(std::abs(reference_y - 4'498'563.65869) <= 1.0e-2);
        const double normalized_y = integrateXyz(kCalibrationKelvin)[1] / reference_y;
        PPR_TEST_ASSERT(std::abs(normalized_y - 1.0) <= 1.0e-12);

        const std::array<std::pair<double, double>, 7u> reference_luminance{{
            {1500.0, 0.0000025192},
            {2000.0, 0.000150939},
            {3000.0, 0.00983498},
            {4095.0, 0.0954911},
            {6500.0, 1.0},
            {10000.0, 4.31582},
            {65504.0, 112.467},
        }};
        for (const auto &[kelvin, expected]: reference_luminance) {
            const double luminance = referenceLuminance(engineReference(kelvin));
            PPR_TEST_ASSERT(std::abs(luminance - expected) <= std::abs(expected) * 1.0e-4 + 1.0e-12);
        }

        const Array<u8> table = readThermalTable();
        PPR_TEST_ASSERT(table.size() == kThermalLutBytes);
        PPR_TEST_ASSERT(table.size() % kThermalLutStride == 0u);
        for (u32 row = 0u; row < kThermalLutRows; ++row) {
            for (u32 byte = 12u; byte < kThermalLutStride; ++byte) {
                PPR_TEST_ASSERT(table[row * kThermalLutStride + byte] == 0u);
            }
        }

        // The committed rows retain absolute brightness and are calibrated, not
        // normalized per temperature.
        const RgbReference at_6500 = sampleThermalTable(table, 6500.0);
        PPR_TEST_ASSERT(std::abs(referenceLuminance(at_6500) - 1.0) <= 1.0e-3);
        const RgbReference at_10000 = sampleThermalTable(table, 10000.0);
        PPR_TEST_ASSERT(std::abs(referenceLuminance(at_10000) - 4.31582) <= 4.31582 * 1.0e-3);
        const RgbReference at_3000 = sampleThermalTable(table, 3000.0);
        PPR_TEST_ASSERT(std::abs(referenceLuminance(at_3000) - 0.00983498) <= 0.00983498 * 1.0e-3);
        PPR_TEST_ASSERT(sampleThermalTable(table, 256.0).m_r == 0.0);

        const double last_row_r = tableValue(table, kThermalLutRows - 1u, 0u);
        const double last_row_g = tableValue(table, kThermalLutRows - 1u, 1u);
        const double last_row_b = tableValue(table, kThermalLutRows - 1u, 2u);
        PPR_TEST_ASSERT(std::abs(last_row_r - 77.0781) <= 77.0781 * 1.0e-3);
        PPR_TEST_ASSERT(std::abs(last_row_g - 110.264) <= 110.264 * 1.0e-3);
        PPR_TEST_ASSERT(std::abs(last_row_b - 238.496) <= 238.496 * 1.0e-3);

        _.log(
            std::format(
                "WORLD_LIGHTING_CODEC y6500={:.9f} table_bytes={} row65504=({:.5f},{:.5f},{:.5f})", reference_y,
                table.size(), last_row_r, last_row_g, last_row_b));
    };

    // ------------------------------------------------------------------
    // every finite nonnegative binary16 Kelvin through the GPU table
    // ------------------------------------------------------------------

    struct ThermalProbeParameters {
        u32 m_count{};
        u32 m_reserved[3]{};
    };

    static_assert(sizeof(ThermalProbeParameters) == 16u);

    void setThermalProbe(rhi::IShaderObject &root, const u32 count) {
        const ThermalProbeParameters parameters{.m_count = count};
        rhi::ShaderCursor cursor{&root};
        rhi::ShaderCursor constants{};
        PPR_TEST_ASSERT(not make_error_code(cursor["g_thermal_probe"].getDereferenced(constants)));
        PPR_TEST_ASSERT(not make_error_code(constants.setData(&parameters, sizeof(parameters))));
    }

    PPR_UNIT_TEST (gpu_thermal_sampling_matches_binary64_for_every_half_kelvin) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);
        auto &device = fixture.device();

        shader::SharedModule module{};
        PPR_TEST_ASSERT(not fixture.m_shaders->loadModuleFromFile(
            std::filesystem::current_path() / "shaders" / "tests" / "thermal_emission_probe.slang",
            "thermal_emission_probe", module.writeRef()));

        constexpr const char *const entries[] = {"sampleThermal"};
        const auto program = makeProgram(device, module, entries);
        auto pipeline = makeComputePipeline(device, program);

        const Array<u8> table = readThermalTable();
        PPR_TEST_ASSERT(table.size() == kThermalLutBytes);

        constexpr u32 kFiniteHalfCount = 0x7c00u;
        Array<u32> half_bits(kFiniteHalfCount);
        for (u32 bits = 0u; bits < kFiniteHalfCount; ++bits) {
            half_bits[bits] = bits;
        }

        const auto table_buffer = makeStorageBuffer(device, kThermalLutBytes, kThermalLutStride, table.data());
        const auto half_buffer = makeStorageBuffer(
            device, kFiniteHalfCount * sizeof(u32), sizeof(u32), half_bits.data());
        const auto output_buffer = makeStorageBuffer(device, kFiniteHalfCount * 4u * sizeof(float), 16u);

        setThermalProbe(*pipeline.m_root, kFiniteHalfCount);
        bindBuffer(*pipeline.m_root, "g_thermal_lut", table_buffer);
        bindBuffer(*pipeline.m_root, "g_thermal_half_bits", half_buffer);
        bindBuffer(*pipeline.m_root, "g_thermal_output", output_buffer);

        auto encoder = makeEncoder(fixture);
        {
            auto *const pass = encoder->beginComputePass();
            PPR_TEST_ASSERT(pass != nullptr);
            pass->bindPipeline(pipeline.m_pipeline, pipeline.m_root);
            pass->dispatchCompute((kFiniteHalfCount + 63u) / 64u, 1u, 1u);
            pass->end();
        }
        submit(fixture, *encoder);

        Array<float> output(kFiniteHalfCount * 4u);
        PPR_TEST_ASSERT(
            not make_error_code(device.readBuffer(output_buffer, 0u, output.size() * sizeof(float), output.data())));

        double maximum_relative_error = 0.0;
        double maximum_absolute_error = 0.0;
        double maximum_rgb9e5_relative_error = 0.0;
        float maximum_kelvin = 0.0f;
        for (u32 bits = 0u; bits < kFiniteHalfCount; ++bits) {
            const float kelvin = halfValue(static_cast<u16>(bits));
            const float red = output[bits * 4u];
            const float green = output[bits * 4u + 1u];
            const float blue = output[bits * 4u + 2u];

            if (kelvin <= static_cast<float>(kThermalLutMinKelvin)) {
                PPR_TEST_ASSERT(red == 0.0f and green == 0.0f and blue == 0.0f);
                continue;
            }

            const RgbReference exact = engineReference(static_cast<double>(kelvin));
            const double maximum_exact = (std::max) ({exact.m_r, exact.m_g, exact.m_b});
            const double component_error = (std::max)({std::abs(static_cast<double>(red) - exact.m_r),
                                                        std::abs(static_cast<double>(green) - exact.m_g),
                                                        std::abs(static_cast<double>(blue) - exact.m_b)});
            const double relative_error = component_error / (std::max) (maximum_exact, 1.0e-6);
            PPR_TEST_ASSERT(relative_error <= 1.0e-3);

            if (relative_error > maximum_relative_error) {
                maximum_relative_error = relative_error;
                maximum_kelvin = kelvin;
            }
            maximum_absolute_error = (std::max) (maximum_absolute_error, component_error);

            const Expected<u32> quantized = packRGB9E5(
                float3{static_cast<float>(exact.m_r), static_cast<float>(exact.m_g), static_cast<float>(exact.m_b)});
            PPR_TEST_ASSERT(quantized.has_value());
            const float3 decoded = unpackRGB9E5(*quantized);
            const double maximum_decoded = (std::
                    max) ({static_cast<double>(decoded.x), static_cast<double>(decoded.y), static_cast<double>(decoded.z)});
            const double quantization_error =
                (std::max)({std::abs(static_cast<double>(decoded.x) - exact.m_r),
                            std::abs(static_cast<double>(decoded.y) - exact.m_g),
                            std::abs(static_cast<double>(decoded.z) - exact.m_b)});
            maximum_rgb9e5_relative_error = (std::max) (maximum_rgb9e5_relative_error,
                quantization_error / (std::max) (maximum_decoded, 1.0e-6));

            if (kelvin == 6500.0f) {
                const double luminance = 0.2126 * static_cast<double>(red) +
                                         0.7152 * static_cast<double>(green) +
                                         0.0722 * static_cast<double>(blue);
                PPR_TEST_ASSERT(std::abs(luminance - 1.0) <= 1.0e-3);
            }
        }

        PPR_TEST_ASSERT(maximum_relative_error <= 1.0e-3);

        _.log(
            std::format(
                "WORLD_LIGHTING_CODEC thermal_half_values={} max_relative={:.9f} at_kelvin={:.5f} max_absolute={:.9f} "
                "rgb9e5_max_relative={:.9f}",
                kFiniteHalfCount, maximum_relative_error, maximum_kelvin, maximum_absolute_error,
                maximum_rgb9e5_relative_error));
    };
}

namespace pP::tests {
    // ------------------------------------------------------------------
    // world-lighting codecs and thermal table
    // ------------------------------------------------------------------

    const UnitTest &world_lighting_codecTests() noexcept {
        static const UnitTest group = UnitTest::Named("world_lighting_codec") / [](UnitTest::IRun &run) {
            run.recurse({
                detail::WorldLightingCodec::record_sizes_and_exact_zero_encoding,
                detail::WorldLightingCodec::interval_half_rounding_ties_subnormals_and_maximum,
                detail::WorldLightingCodec::rgb9e5_exponent_boundaries_ties_and_range,
                detail::WorldLightingCodec::display_ch_encodes_half_dc_and_little_endian_bf16_ac,
                detail::WorldLightingCodec::display_ch_quantizes_ac_with_its_stored_step,
                detail::WorldLightingCodec::display_ch_preserves_direct_half_extrema_and_admission,
                detail::WorldLightingCodec::ch_signed_ac_endpoints_scale_zero_and_dc_range,
                detail::WorldLightingCodec::feedback_ch_rejects_live_order_four_and_preserves_six_ac_bits,
                detail::WorldLightingCodec::cell_rounds_to_binary16_and_rejects_invalid_kelvin,
                detail::WorldLightingCodec::source_material_multiplies_emission_in_binary64_and_zeroes_metals,
                detail::WorldLightingCodec::last_trace_frame_follows_the_four_frame_schedule,
                detail::WorldLightingCodec::gpu_reflection_matches_record_strides_and_word_offsets,
                detail::WorldLightingCodec::gpu_feedback_contract_preserves_live_bits_and_rejects_order_four,
                detail::WorldLightingCodec::gpu_decodes_every_record_identically_to_the_cpu_codec,
                detail::WorldLightingCodec::gpu_interval_category_accepts_fp16_maximum_and_rejects_above,
                detail::WorldLightingCodec::gpu_hrc_bridge_projects_a_one_sided_sector_at_the_correct_azimuth,
                detail::WorldLightingCodec::gpu_hrc_bridge_keeps_feedback_and_masks_dense_and_mixed_probes,
                detail::WorldLightingCodec::gpu_hrc_containment_reports_each_category_and_preserves_good_channels,
                detail::WorldLightingCodec::gpu_hrc_bridge_writes_independent_half_display_dc,
                detail::WorldLightingCodec::gpu_solid_faces_publish_the_signed_first_order_lobe,
                detail::WorldLightingCodec::binary64_reference_calibration_and_committed_table,
                detail::WorldLightingCodec::gpu_thermal_sampling_matches_binary64_for_every_half_kelvin,
            });
        };
        return group;
    }

    // ------------------------------------------------------------------
    // upsweep microbenchmark
    // ------------------------------------------------------------------

    // Separates the three cost components of one HRC upsweep level at the
    // production level-6 geometry: a pure 12-byte stream, the paired two/four
    // child gather with a raw store, and the same gather through the production
    // interval codec.
    PPR_UNIT_TEST (hrc_upsweep_level6_microbenchmark) {
        detail::WorldLightingCodec::Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);

        constexpr u32 kPlanes = 4u;
        constexpr u32 kRecords = 8u * 1024u * 129u;
        constexpr u64 kRecordBytes = 12u;
        constexpr u64 kBytes = u64(kPlanes) * kRecords * kRecordBytes;

        const std::vector<u8> zero(static_cast<std::size_t>(kBytes), 0u);
        auto input = detail::WorldLightingCodec::makeStorageBuffer(fixture.device(), kBytes, kRecordBytes, zero.data());
        auto output = detail::WorldLightingCodec::makeStorageBuffer(fixture.device(), kBytes, kRecordBytes);
        auto status = detail::WorldLightingCodec::makeStorageBuffer(fixture.device(), 64u, sizeof(u32));

        shader::SharedModule module{};
        PPR_TEST_ASSERT(not make_error_code(fixture.m_shaders->loadModuleFromFile(
            std::filesystem::current_path() / "shaders" / "tests" / "world_lighting_hrc_upsweep_bench.slang",
            "world_lighting_hrc_upsweep_bench", module.writeRef())));

        struct Bench {
            rhi::ComPtr<rhi::IComputePipeline> m_pipeline;
            rhi::ComPtr<rhi::IShaderObject> m_root;
        };
        const auto makeBench = [&](const char *const entry) {
            const char *names[]{entry};
            auto program = detail::WorldLightingCodec::makeProgram(fixture.device(), module, names);
            Bench bench{};
            rhi::ComputePipelineDesc description{};
            description.program = program;
            PPR_TEST_ASSERT(
                not make_error_code(fixture.device().createComputePipeline(description, bench.m_pipeline.writeRef())));
            PPR_TEST_ASSERT(
                not make_error_code(fixture.device().createRootShaderObject(program, bench.m_root.writeRef())));
            detail::WorldLightingCodec::bindBuffer(*bench.m_root, "g_bench_in", input);
            detail::WorldLightingCodec::bindBuffer(*bench.m_root, "g_bench_out", output);
            const rhi::ShaderCursor status_cursor = rhi::ShaderCursor{bench.m_root.get()}["g_numeric_status"];
            if (status_cursor.isValid()) {
                detail::WorldLightingCodec::bindBuffer(*bench.m_root, "g_numeric_status", status);
            }
            return bench;
        };

        std::array<Bench, 6u> benches{
            makeBench("benchStream"), makeBench("benchGather"), makeBench("benchTagged"), makeBench("benchTaggedHalf"),
            makeBench("benchTaggedTrusted"), makeBench("benchTaggedSimple")};

        const auto time_once = [&](Bench &bench) {
            const auto start = std::chrono::steady_clock::now();
            auto encoder = detail::WorldLightingCodec::makeEncoder(fixture);
            {
                auto *const pass = encoder->beginComputePass();
                PPR_TEST_ASSERT(pass != nullptr);
                pass->bindPipeline(bench.m_pipeline, bench.m_root);
                pass->dispatchCompute((kRecords + 63u) / 64u, 1u, kPlanes);
                pass->end();
            }
            detail::WorldLightingCodec::submit(fixture, *encoder);
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        };

        for (u32 warmup = 0u; warmup < 2u; ++warmup) {
            for (Bench &bench: benches) {
                std::ignore = time_once(bench);
            }
        }

        // Interleave the kernels round by round so clock or client drift hits
        // every variant equally instead of one block of samples.
        constexpr u32 kRounds = 9u;
        std::array<std::array<double, kRounds>, benches.size()> samples{};
        for (u32 round = 0u; round < kRounds; ++round) {
            for (u32 index = 0u; index < benches.size(); ++index) {
                samples[index][round] = time_once(benches[index]);
            }
        }

        const auto median = [&](const std::array<double, kRounds> &values) {
            auto sorted = values;
            std::ranges::sort(sorted);
            return sorted[kRounds / 2u];
        };
        const double stream = median(samples[0]);
        const double gather = median(samples[1]);
        const double tagged = median(samples[2]);
        const double tagged_half = median(samples[3]);
        const double tagged_trusted = median(samples[4]);
        const double tagged_simple = median(samples[5]);
        std::println(
            "HRC_BENCH_L6 records={} planes={} stream_ms={:.3f} gather_ms={:.3f} tagged_ms={:.3f} "
            "tagged_half_ms={:.3f} tagged_trusted_ms={:.3f} tagged_simple_ms={:.3f} "
            "gather_over_stream={:.2f} tagged_over_gather={:.2f} half_over_tagged={:.2f} "
            "trusted_over_tagged={:.2f} simple_over_tagged={:.2f}",
            kRecords, kPlanes, stream, gather, tagged, tagged_half, tagged_trusted, tagged_simple, gather / stream,
            tagged / gather, tagged_half / tagged, tagged_trusted / tagged, tagged_simple / tagged);
        PPR_TEST_ASSERT(stream > 0.0 and gather > 0.0 and tagged > 0.0);
    };

    const UnitTest &world_lighting_hrc_tagged_gateTests() noexcept {
        static const UnitTest group = UnitTest::Named("world_lighting_hrc_tagged_gate") / [](UnitTest::IRun &run) {
            run.recurse({
                detail::WorldLightingCodec::gpu_tagged_words_and_stride,
                detail::WorldLightingCodec::gpu_tagged_rejects_invalid_codes_and_inputs,
                detail::WorldLightingCodec::gpu_tagged_paths_meet_stage_and_analytic_gates,
                detail::WorldLightingCodec::gpu_reduced_scalar_vacuum_sky_corners_and_quadrants,
                detail::WorldLightingCodec::gpu_diffuse_boost_scales_prior_face_feedback_only,
                detail::WorldLightingCodec::gpu_reduced_source_overwrites_poison_and_emitting_to_empty,
                detail::WorldLightingCodec::scalar_pilot_admits_then_rejects_missing_inputs_before_publication,
                detail::WorldLightingCodec::gpu_reduced_scalar_optics_and_rotation,
                detail::WorldLightingCodec::gpu_reduced_serialized_matches_batched_at_asymmetric_boundaries,
                detail::WorldLightingCodec::gpu_reduced_hrc_binding_range_and_pool_pressure_probe,
                detail::WorldLightingCodec::gpu_hrc_full_descriptor_requirements_without_world_allocation,
                hrc_upsweep_level6_microbenchmark,
            });
        };
        return group;
    }
}
