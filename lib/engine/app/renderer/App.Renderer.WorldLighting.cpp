module;
#include "pP/Macros.h"
#include "App.Renderer.Binary16.h"
module engine.app;

import :renderer.world_lighting;

import engine.core;
import engine.math;
import std;

namespace pP::lighting {
    // ReSharper disable once CppUseInternalLinkage
    PPR_DEFINE_LOG_CATEGORY(WorldLighting, info, none)

    namespace {
        // ------------------------------------------------------------------
        // shared codecs and admission checks
        // ------------------------------------------------------------------

        // The exact binary16 conversion is shared with the particle-presentation
        // tests through App.Renderer.Binary16.h; there is one encoder in the
        // repository, not a second copy per consumer. Fully qualified because
        // `pP::lighting::details` already exists in this module.
        using ::pP::details::decodeHalf;
        using ::pP::details::encodeHalf;

        [[nodiscard]] bool finiteInRange(const float value, const float low, const float high) noexcept {
            return std::isfinite(value) and value >= low and value <= high;
        }

        [[nodiscard]] std::error_code invalidArgument() noexcept {
            return std::make_error_code(std::errc::invalid_argument);
        }

        [[nodiscard]] std::error_code outOfRange() noexcept {
            return std::make_error_code(std::errc::result_out_of_range);
        }

        struct RgbComponents {
            float m_r{};
            float m_g{};
            float m_b{};
        };

        [[nodiscard]] RgbComponents componentsOf(const float3 value) noexcept {
            return {value.x, value.y, value.z};
        }
    } // namespace

    // ------------------------------------------------------------------
    // resolved cell (material ID16 plus binary16 Kelvin)
    // ------------------------------------------------------------------

    Expected<u32> packCell(const u16 material, const double kelvin) {
        if (material == 0u) {
            return 0u;
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(
            WorldLighting, std::isfinite(kelvin) and kelvin >= 0.0 ? std::error_code{} : invalidArgument());
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldLighting, kelvin <= 65'504.0 ? std::error_code{} : outOfRange());

        const u16 temperature = encodeHalf(kelvin == 0.0 ? 0.0 : kelvin);
        return (static_cast<u32>(temperature) << 16u) | material;
    }

    // ------------------------------------------------------------------
    // RGB9E5 shared-exponent radiance
    // ------------------------------------------------------------------

    Expected<u32> packRGB9E5(const float3 rgb) {
        const RgbComponents components = componentsOf(rgb);
        const std::array<float, 3u> channels{components.m_r, components.m_g, components.m_b};

        for (const float channel: channels) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                WorldLighting, std::isfinite(channel) and channel >= 0.0f ? std::error_code{} : invalidArgument());
            PPR_RETURN_UNEXPECTED_ON_FAIL(WorldLighting, channel <= 65'408.0f ? std::error_code{} : outOfRange());
        }

        if (channels[0] == 0.0f and channels[1] == 0.0f and channels[2] == 0.0f) {
            return 0u;
        }

        // Smallest shared exponent whose rounded mantissas fit in [0,511].
        // Rounding is nearest/ties-up for this unsigned codec.
        for (u32 exponent = 0u; exponent <= 31u; ++exponent) {
            std::array<u32, 3u> mantissas{};
            bool fits = true;
            for (u32 channel = 0u; channel < channels.size(); ++channel) {
                const double scaled = std::ldexp(
                    static_cast<double>(channels[channel]), 24 - static_cast<int>(exponent));
                const double rounded = std::floor(scaled + 0.5);
                if (rounded > 511.0) {
                    fits = false;
                    break;
                }
                mantissas[channel] = static_cast<u32>(rounded);
            }

            if (fits) {
                return mantissas[0] | (mantissas[1] << 9u) | (mantissas[2] << 18u) | (exponent << 27u);
            }
        }

        return std::unexpected{outOfRange()};
    }

    float3 unpackRGB9E5(const u32 word) noexcept {
        const int exponent = static_cast<int>((word >> 27u) & 0x1fu) - 24;
        return float3{
            std::ldexp(static_cast<float>(word & 0x1ffu), exponent),
            std::ldexp(static_cast<float>((word >> 9u) & 0x1ffu), exponent),
            std::ldexp(static_cast<float>((word >> 18u) & 0x1ffu), exponent)};
    }

    // ------------------------------------------------------------------
    // coarse interval
    // ------------------------------------------------------------------

    Expected<PackedInterval> packInterval(const Interval &value) {
        const RgbComponents radiance = componentsOf(value.m_radiance);
        for (const float channel: std::array{radiance.m_r, radiance.m_g, radiance.m_b}) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                WorldLighting, std::isfinite(channel) and channel >= 0.0f ? std::error_code{} : invalidArgument());
            PPR_RETURN_UNEXPECTED_ON_FAIL(WorldLighting, channel <= 65'504.0f ? std::error_code{} : outOfRange());
        }
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            WorldLighting, std::isfinite(value.m_transmittance) and finiteInRange(value.m_transmittance, 0.0f, 1.0f)
                               ? std::error_code{}
                               : invalidArgument());

        PackedInterval packed{};
        packed.m_rg = static_cast<u32>(encodeHalf(static_cast<double>(radiance.m_r))) |
                      (static_cast<u32>(encodeHalf(static_cast<double>(radiance.m_g))) << 16u);
        packed.m_bt = static_cast<u32>(encodeHalf(static_cast<double>(radiance.m_b))) |
                      (static_cast<u32>(encodeHalf(static_cast<double>(value.m_transmittance))) << 16u);
        return packed;
    }

    Interval unpackInterval(const PackedInterval value) noexcept {
        Interval decoded{};
        decoded.m_radiance = float3{
            decodeHalf(static_cast<u16>(value.m_rg & 0xffffu)),
            decodeHalf(static_cast<u16>((value.m_rg >> 16u) & 0xffffu)),
            decodeHalf(static_cast<u16>(value.m_bt & 0xffffu))};
        decoded.m_transmittance = decodeHalf(static_cast<u16>((value.m_bt >> 16u) & 0xffffu));
        return decoded;
    }

    // ------------------------------------------------------------------
    // fine circular harmonics
    // ------------------------------------------------------------------

    Expected<PackedCH> packCH(const CH &value) {
        const Expected<u32> dc = packRGB9E5(value.m_coefficients[0]);
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldLighting, dc ? std::error_code{} : dc.error());

        float maximum = 0.0f;
        for (u32 coefficient = 1u; coefficient < value.m_coefficients.size(); ++coefficient) {
            const RgbComponents ac = componentsOf(value.m_coefficients[coefficient]);
            for (const float component: std::array{ac.m_r, ac.m_g, ac.m_b}) {
                PPR_RETURN_UNEXPECTED_ON_FAIL(
                    WorldLighting, std::isfinite(component) ? std::error_code{} : invalidArgument());
                maximum = (std::max) (maximum, std::abs(component));
            }
        }

        PackedCH packed{};
        packed.m_words[0] = *dc;
        if (maximum == 0.0f) {
            return packed;
        }

        const float scale = maximum / 127.0f;
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldLighting, std::isfinite(scale) ? std::error_code{} : invalidArgument());
        // A nonzero maximum whose FP32 scale underflows encodes zero AC; its
        // absolute error is below 127 times the smallest positive FP32 value.
        if (scale == 0.0f) {
            return packed;
        }
        packed.m_words[1] = std::bit_cast<u32>(scale);

        for (u32 coefficient_index = 1u; coefficient_index < value.m_coefficients.size(); ++coefficient_index) {
            const RgbComponents ac = componentsOf(value.m_coefficients[coefficient_index]);
            const std::array<float, 3u> components{ac.m_r, ac.m_g, ac.m_b};
            for (u32 channel = 0u; channel < components.size(); ++channel) {
                const float scaled = components[channel] / scale;
                const float base = std::floor(scaled);
                const float fraction = scaled - base;
                i32 quantized = static_cast<i32>(base);
                if (fraction > 0.5f or (fraction == 0.5f and (quantized & 1) != 0)) {
                    ++quantized;
                }
                quantized = (std::clamp) (quantized, -127, 127);

                const u32 component = (coefficient_index - 1u) * 3u + channel;
                packed.m_words[2u + component / 4u] |= static_cast<u32>(static_cast<u8>(quantized))
                                                       << ((component % 4u) * 8u);
            }
        }

        return packed;
    }

    CH unpackCH(const PackedCH &value) noexcept {
        CH decoded{};
        decoded.m_coefficients[0] = unpackRGB9E5(value.m_words[0]);
        const float scale = std::bit_cast<float>(value.m_words[1]);

        for (u32 coefficient = 0u; coefficient < 8u; ++coefficient) {
            std::array<float, 3u> components{};
            for (u32 channel = 0u; channel < components.size(); ++channel) {
                const u32 component = coefficient * 3u + channel;
                const u32 word = value.m_words[2u + component / 4u];
                const u8 encoded = static_cast<u8>((word >> ((component % 4u) * 8u)) & 0xffu);
                const i32 signed_value = encoded < 0x80u ? static_cast<i32>(encoded) : static_cast<i32>(encoded) - 256;
                components[channel] = static_cast<float>(signed_value) * scale;
            }
            decoded.m_coefficients[coefficient + 1u] = float3{components[0], components[1], components[2]};
        }

        return decoded;
    }

    // ------------------------------------------------------------------
    // six-AC feedback circular harmonics
    // ------------------------------------------------------------------

    Expected<PackedFeedbackCH> packFeedbackCH(const CH &value) {
        for (u32 coefficient = 7u; coefficient < value.m_coefficients.size(); ++coefficient) {
            const RgbComponents ac = componentsOf(value.m_coefficients[coefficient]);
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                WorldLighting,
                ac.m_r == 0.0f and ac.m_g == 0.0f and ac.m_b == 0.0f ? std::error_code{} : invalidArgument());
        }

        // Reuse the generic quantizer after checking the six-AC contract:
        // the live coefficients retain exactly the same bytes and FP32 step.
        const auto generic = packCH(value);
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldLighting, generic ? std::error_code{} : generic.error());

        PackedFeedbackCH packed{};
        std::copy_n(generic->m_words.begin(), packed.m_words.size(), packed.m_words.begin());
        return packed;
    }

    CH unpackFeedbackCH(const PackedFeedbackCH &value) noexcept {
        PackedCH generic{};
        std::copy(value.m_words.begin(), value.m_words.end(), generic.m_words.begin());
        // Padding is not an AC coefficient, even if a diagnostic input sets it.
        generic.m_words[6u] &= 0xffffu;
        return unpackCH(generic);
    }

    // ------------------------------------------------------------------
    // display circular harmonics
    // ------------------------------------------------------------------

    rhi::TextureDesc displayCHTextureDesc(const u32 edge) noexcept {
        rhi::TextureDesc desc{};
        desc.size = {.width = edge, .height = edge, .depth = 1u};
        desc.format = rhi::Format::RGBA16Float;
        desc.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::ShaderResource) |
            static_cast<u32>(rhi::TextureUsage::UnorderedAccess) |
            static_cast<u32>(rhi::TextureUsage::CopySource));
        desc.defaultState = rhi::ResourceState::ShaderResource;
        desc.label = "HRC display CH DC bridge";
        return desc;
    }

    std::error_code bindDisplayCH(rhi::ShaderCursor &cursor, rhi::ITexture *const dc, rhi::IBuffer *const ac) {
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, cursor["g_fine_ch_dc"].setBinding(rhi::Binding(dc)));

        // The angular-mean-only entry points do not need an AC descriptor.
        const rhi::ShaderCursor ac_cursor = cursor["g_fine_ch_ac"];
        if (ac_cursor.isValid()) {
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, ac != nullptr ? std::error_code{} : std::make_error_code(std::errc::not_connected));
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, ac_cursor.setBinding(rhi::Binding(ac, {.offset = 0u, .size = ac->getDesc().size})));
        }
        return {};
    }

    Expected<DisplayCH> packDisplayCH(const CH &value) {
        const RgbComponents c0 = componentsOf(value.m_coefficients[0]);
        for (const float component: std::array{c0.m_r, c0.m_g, c0.m_b}) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                WorldLighting, std::isfinite(component) and component >= 0.0f ? std::error_code{} : invalidArgument());
            PPR_RETURN_UNEXPECTED_ON_FAIL(WorldLighting, component <= 65'408.0f ? std::error_code{} : outOfRange());
        }

        // Direct binary16 C0: each channel round-trips through its own exponent.
        // Alpha is positive zero because no reader consumes a luminance channel.
        DisplayCH packed{};
        packed.m_dc.m_channels = {
            encodeHalf(static_cast<double>(c0.m_r)), encodeHalf(static_cast<double>(c0.m_g)),
            encodeHalf(static_cast<double>(c0.m_b)), 0u};

        float maximum = 0.0f;
        for (u32 coefficient = 1u; coefficient <= 6u; ++coefficient) {
            const RgbComponents ac = componentsOf(value.m_coefficients[coefficient]);
            for (const float component: std::array{ac.m_r, ac.m_g, ac.m_b}) {
                PPR_RETURN_UNEXPECTED_ON_FAIL(
                    WorldLighting, std::isfinite(component) ? std::error_code{} : invalidArgument());
                maximum = (std::max) (maximum, std::abs(component));
            }
        }

        const u32 scale_bits = std::bit_cast<u32>(maximum / 127.0f);
        const u32 step = (scale_bits + 0x7fffu + ((scale_bits >> 16u) & 1u)) >> 16u;
        if (step == 0u) {
            return packed;
        }

        packed.m_ac.m_words[4] = step << 16u;
        const float scale = std::bit_cast<float>(step << 16u);
        for (u32 coefficient = 1u; coefficient <= 6u; ++coefficient) {
            const RgbComponents ac = componentsOf(value.m_coefficients[coefficient]);
            const std::array<float, 3u> components{ac.m_r, ac.m_g, ac.m_b};
            for (u32 channel = 0u; channel < components.size(); ++channel) {
                const float scaled = components[channel] / scale;
                const float base = std::floor(scaled);
                const float fraction = scaled - base;
                i32 quantized = static_cast<i32>(base);
                if (fraction > 0.5f or (fraction == 0.5f and (quantized & 1) != 0)) {
                    ++quantized;
                }
                quantized = (std::clamp) (quantized, -127, 127);

                const u32 component = (coefficient - 1u) * 3u + channel;
                packed.m_ac.m_words[component / 4u] |= static_cast<u32>(static_cast<u8>(quantized))
                                                       << ((component % 4u) * 8u);
            }
        }

        return packed;
    }

    CH unpackDisplayCH(const DisplayCHTexel dc, const PackedDisplayCHAC &ac) noexcept {
        CH decoded{};
        decoded.m_coefficients[0] = float3{
            decodeHalf(dc.m_channels[0]), decodeHalf(dc.m_channels[1]), decodeHalf(dc.m_channels[2])};

        const float step = std::bit_cast<float>(ac.m_words[4] & 0xffff0000u);
        for (u32 coefficient = 0u; coefficient < 6u; ++coefficient) {
            std::array<float, 3u> components{};
            for (u32 channel = 0u; channel < components.size(); ++channel) {
                const u32 component = coefficient * 3u + channel;
                const u32 word = ac.m_words[component / 4u];
                const u8 encoded = static_cast<u8>((word >> ((component % 4u) * 8u)) & 0xffu);
                const i32 signed_value = encoded < 0x80u ? static_cast<i32>(encoded) : static_cast<i32>(encoded) - 256;
                components[channel] = static_cast<float>(signed_value) * step;
            }
            decoded.m_coefficients[coefficient + 1u] = float3{components[0], components[1], components[2]};
        }

        return decoded;
    }

    // ------------------------------------------------------------------
    // eight-byte source-material palette record
    // ------------------------------------------------------------------

    Expected<SourceMaterial> makeSourceMaterial(
        const float3 emission, const double strength, const float3 tint, const float3 texture_mean,
        const float metallic) {
        const RgbComponents emission_components = componentsOf(emission);
        const RgbComponents tint_components = componentsOf(tint);
        const RgbComponents mean_components = componentsOf(texture_mean);

        for (const float component:
            std::array{emission_components.m_r, emission_components.m_g, emission_components.m_b}) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                WorldLighting, std::isfinite(component) and component >= 0.0f ? std::error_code{} : invalidArgument());
        }
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            WorldLighting, std::isfinite(strength) and strength >= 0.0 ? std::error_code{} : invalidArgument());

        for (const float component: std::array{
                 tint_components.m_r, tint_components.m_g, tint_components.m_b, mean_components.m_r,
                 mean_components.m_g, mean_components.m_b}) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                WorldLighting, finiteInRange(component, 0.0f, 1.0f) ? std::error_code{} : invalidArgument());
        }
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            WorldLighting, finiteInRange(metallic, 0.0f, 1.0f) ? std::error_code{} : invalidArgument());

        // Checked binary64 authored-emission multiplication before encoding.
        const std::array<double, 3u> emission_channels{
            static_cast<double>(emission_components.m_r), static_cast<double>(emission_components.m_g),
            static_cast<double>(emission_components.m_b)};
        std::array<float, 3u> authored{};
        for (u32 channel = 0u; channel < authored.size(); ++channel) {
            const double product = emission_channels[channel] * strength;
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                WorldLighting, std::isfinite(product) and product <= 65'408.0 ? std::error_code{} : outOfRange());
            authored[channel] = static_cast<float>(product);
        }

        const double diffuse_factor = 1.0 - static_cast<double>(metallic);
        const std::array<float, 3u> diffuse{
            static_cast<float>(
                static_cast<double>(tint_components.m_r) * static_cast<double>(mean_components.m_r) * diffuse_factor),
            static_cast<float>(
                static_cast<double>(tint_components.m_g) * static_cast<double>(mean_components.m_g) * diffuse_factor),
            static_cast<float>(
                static_cast<double>(tint_components.m_b) * static_cast<double>(mean_components.m_b) * diffuse_factor)};

        const Expected<u32> emission_word = packRGB9E5(float3{authored[0], authored[1], authored[2]});
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldLighting, emission_word ? std::error_code{} : emission_word.error());
        const Expected<u32> diffuse_word = packRGB9E5(float3{diffuse[0], diffuse[1], diffuse[2]});
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldLighting, diffuse_word ? std::error_code{} : diffuse_word.error());

        return SourceMaterial{*emission_word, *diffuse_word};
    }

    // ------------------------------------------------------------------
    // retained direction identity
    // ------------------------------------------------------------------

    std::optional<u64> lastTraceFrame(const u64 accepted_frame, const u32 group_phase, const u32 local_probe) noexcept {
        if (group_phase > 3u or local_probe > 3u) {
            return std::nullopt;
        }

        const u32 age = (static_cast<u32>(accepted_frame & 3u) + group_phase + 4u - local_probe) & 3u;
        if (accepted_frame < age) {
            return std::nullopt;
        }

        return accepted_frame - age;
    }
}
