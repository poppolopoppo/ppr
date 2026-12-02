module;
#include "pP/Macros.h"
export module engine.app:renderer.world_lighting;

import :renderer.types;

import engine.core;
import engine.math;
import engine.rhi;
import std;

export namespace pP::lighting {
    PPR_DECLARE_LOG_CATEGORY(WorldLighting)

    // ------------------------------------------------------------------
    // published record words
    // ------------------------------------------------------------------
    // Byte-identical to assets/shaders/world_lighting_codec.slang. The CPU
    // records are the publication/storage shape; CH and Interval are decoded
    // math values and are never uploaded as GPU records.

    struct PackedInterval {
        u32 m_rg{};
        u32 m_bt{};
    };

    static_assert(sizeof(PackedInterval) == 8u and alignof(PackedInterval) == 4u);
    static_assert(PPR_OFFSETOF(PackedInterval, m_rg) == 0u and PPR_OFFSETOF(PackedInterval, m_bt) == 4u);

    struct PackedCH {
        std::array<u32, 8u> m_words{};
    };

    static_assert(sizeof(PackedCH) == 32u and alignof(PackedCH) == 4u);

    // HRC feedback only: RGB9E5 C0, FP32 step, eighteen signed C1..C6
    // bytes and two zero padding bytes. C7/C8 must be zero on admission.
    struct PackedFeedbackCH {
        std::array<u32, 7u> m_words{};
    };

    static_assert(sizeof(PackedFeedbackCH) == 28u and alignof(PackedFeedbackCH) == 4u);
    static_assert(PPR_OFFSETOF(PackedFeedbackCH, m_words) == 0u);
    static_assert(std::is_standard_layout_v<PackedFeedbackCH> and std::is_trivially_copyable_v<PackedFeedbackCH>);

    // Display only. The texel is RGBA16F holding direct per-channel binary16
    // C0 with alpha positive zero; the independent storage-buffer record ends
    // with a BF16 step in the high half of word 4. Raw feedback keeps its own
    // RGB9E5 DC word.
    struct DisplayCHTexel {
        std::array<u16, 4u> m_channels{};
    };

    struct PackedDisplayCHAC {
        std::array<u32, 5u> m_words{};
    };

    static_assert(std::endian::native == std::endian::little);
    static_assert(sizeof(DisplayCHTexel) == 8u and PPR_OFFSETOF(DisplayCHTexel, m_channels) == 0u);
    static_assert(sizeof(PackedDisplayCHAC) == 20u and alignof(PackedDisplayCHAC) == 4u);
    static_assert(PPR_OFFSETOF(PackedDisplayCHAC, m_words) == 0u);
    static_assert(std::is_standard_layout_v<DisplayCHTexel> and std::is_trivially_copyable_v<DisplayCHTexel>);
    static_assert(std::is_standard_layout_v<PackedDisplayCHAC> and std::is_trivially_copyable_v<PackedDisplayCHAC>);

    struct SourceMaterial {
        u32 m_emission{};
        u32 m_diffuse{};
    };

    static_assert(sizeof(SourceMaterial) == 8u and alignof(SourceMaterial) == 4u);
    static_assert(PPR_OFFSETOF(SourceMaterial, m_emission) == 0u and PPR_OFFSETOF(SourceMaterial, m_diffuse) == 4u);

    static_assert(
        std::is_standard_layout_v<PackedInterval> and
        std::is_trivially_copyable_v<PackedInterval> and
        std::is_standard_layout_v<PackedCH> and
        std::is_trivially_copyable_v<PackedCH> and
        std::is_standard_layout_v<SourceMaterial> and
        std::is_trivially_copyable_v<SourceMaterial>);

    // ------------------------------------------------------------------
    // HRC publication sizes
    // ------------------------------------------------------------------

    inline constexpr u32 kLightingEdge{1024u};

    // Feedback stores only C0..C6. Display stores its DC texture and
    // AC buffer independently at the same probe resolution.
    inline constexpr u32 kFineCHEdge{512u};
    inline constexpr u32 kFineCHRecordCount{kFineCHEdge * kFineCHEdge};
    inline constexpr u64 kFineCHBytes{static_cast<u64>(kFineCHRecordCount) * sizeof(PackedFeedbackCH)};
    inline constexpr u64 kDisplayCHDcBytes{static_cast<u64>(kFineCHRecordCount) * sizeof(DisplayCHTexel)};
    inline constexpr u64 kDisplayCHAcBytes{static_cast<u64>(kFineCHRecordCount) * sizeof(PackedDisplayCHAC)};

    static_assert(kFineCHBytes == 7'340'032u);
    static_assert(kDisplayCHDcBytes == 2'097'152u and kDisplayCHAcBytes == 5'242'880u);

    [[nodiscard]] rhi::TextureDesc displayCHTextureDesc(u32 edge = kFineCHEdge) noexcept;
    [[nodiscard]] std::error_code bindDisplayCH(rhi::ShaderCursor &cursor, rhi::ITexture *dc, rhi::IBuffer *ac);

    // ------------------------------------------------------------------
    // optical-blend classification
    // ------------------------------------------------------------------
    // The legacy presentation predicate checks optical blend and authored
    // emission. HRC extinction is determined separately by authored transport.
    inline constexpr u32 kOpticalBlendSurfaceFlag{1u};

    [[nodiscard]] constexpr bool receiveOnlyCell(const u32 surface_flags, const float emissive_strength) noexcept {
        return (surface_flags & kOpticalBlendSurfaceFlag) != 0u and emissive_strength == 0.0f;
    }

    // ------------------------------------------------------------------
    // CPU math values
    // ------------------------------------------------------------------

    struct Interval {
        float3 m_radiance{float3{zero_v}};
        float m_transmittance{};
    };

    // C0 followed by cos1, sin1, cos2, sin2, cos3, sin3, cos4, sin4; each
    // coefficient keeps its RGB components together.
    struct CH {
        std::array<float3, 9u> m_coefficients;

        CH() noexcept {
            for (float3 &coefficient: m_coefficients) {
                coefficient = float3{zero_v};
            }
        }
    };

    // ------------------------------------------------------------------
    // codecs and admission
    // ------------------------------------------------------------------

    // Material ID zero canonicalizes the empty cell to an all-zero word.
    // Negative/NaN/Inf Kelvin is invalid; above 65,504 K is out of range.
    // Valid Kelvin rounds to IEEE binary16 nearest/ties-to-even and
    // canonicalizes -0 to +0.
    [[nodiscard]] Expected<u32> packCell(u16 material, double kelvin);

    // Shared-exponent RGB9E5: mantissas in bits 0..26, exponent in 27..31.
    [[nodiscard]] Expected<u32> packRGB9E5(float3 rgb);
    [[nodiscard]] float3 unpackRGB9E5(u32 word) noexcept;

    // Coarse interval words: word 0 = FP16 R/G, word 1 = FP16 B/T.
    [[nodiscard]] Expected<PackedInterval> packInterval(const Interval &value);
    [[nodiscard]] Interval unpackInterval(PackedInterval value) noexcept;

    // Feedback CH: RGB9E5 C0, FP32 shared AC scale, six words of signed int8 AC.
    [[nodiscard]] Expected<PackedCH> packCH(const CH &value);
    [[nodiscard]] CH unpackCH(const PackedCH &value) noexcept;

    // Rejects nonzero or nonfinite C7/C8; never truncates an eight-AC input.
    [[nodiscard]] Expected<PackedFeedbackCH> packFeedbackCH(const CH &value);
    [[nodiscard]] CH unpackFeedbackCH(const PackedFeedbackCH &value) noexcept;

    // Host codec result, not an interleaved GPU record. Order four is omitted.
    struct DisplayCH {
        PackedDisplayCHAC m_ac{};
        DisplayCHTexel m_dc{};
    };

    [[nodiscard]] Expected<DisplayCH> packDisplayCH(const CH &value);
    [[nodiscard]] CH unpackDisplayCH(DisplayCHTexel dc, const PackedDisplayCHAC &ac) noexcept;

    // Eight-byte source palette record. Emission is multiplied in binary64 and
    // range-checked before RGB9E5 encoding; pure metals have zero diffuse.
    [[nodiscard]] Expected<SourceMaterial> makeSourceMaterial(
        float3 emission, double strength, float3 tint, float3 texture_mean, float metallic);

    // Fixed four-frame probe schedule. group_phase is the group offset h in
    // [0,3]; local_probe is k = local_x + 2*local_y in [0,3]. Returns the
    // probe's actual last trace frame, or nullopt before its first update.
    [[nodiscard]] std::optional<u64> lastTraceFrame(u64 accepted_frame, u32 group_phase, u32 local_probe) noexcept;

    // ------------------------------------------------------------------
    // committed thermal table shape
    // ------------------------------------------------------------------

    inline constexpr u32 kThermalLutRows = 2048u;
    inline constexpr u32 kThermalLutStride = 16u;
    inline constexpr u32 kThermalLutBytes = kThermalLutRows * kThermalLutStride;
    inline constexpr double kThermalLutMinKelvin = 256.0;
    inline constexpr double kThermalLutMaxKelvin = 65504.0;
    static_assert(kThermalLutBytes == 32768u);

    // ------------------------------------------------------------------
    // immutable isotropic BRDF integration table shape
    // ------------------------------------------------------------------
    // One RG16F texel pair per (NoV, roughness) with 64 x 128 centres and
    // 1,024 golden-ratio/radical-inverse samples per texel. 32 KiB total.
    inline constexpr u32 kBrdfLutWidth = 64u;
    inline constexpr u32 kBrdfLutHeight = 128u;
    inline constexpr u32 kBrdfLutChannels = 2u;
    inline constexpr u32 kBrdfLutTexelBytes = kBrdfLutChannels * sizeof(u16);
    inline constexpr u32 kBrdfLutBytes = kBrdfLutWidth * kBrdfLutHeight * kBrdfLutTexelBytes;
    inline constexpr u32 kBrdfLutSampleCount = 1024u;
    static_assert(kBrdfLutBytes == 32768u);

    // ------------------------------------------------------------------
    // immutable per-world lighting publication inputs
    // ------------------------------------------------------------------

    // Strong owners only: the consumer never resolves a pass/service for these
    // buffers. m_terrain is the full-domain packed cell grid, m_visible_materials
    // is the admitted GridTerrainVisual palette, m_source_materials is the
    // eight-byte derived source palette and m_thermal_lut is the shared table.
    struct WorldLightingInputs {
        pP::GridParticleGpuView m_particles{};
        pP::GridParticlePresentationIdentity m_identity{};
        rhi::ComPtr<rhi::IBuffer> m_terrain{};
        rhi::ComPtr<rhi::IBuffer> m_visible_materials{};
        rhi::ComPtr<rhi::IBuffer> m_source_materials{};
        rhi::ComPtr<rhi::IBuffer> m_thermal_lut{};
        u32 m_material_count{};
    };
}

export namespace pP {
    // Plan spelling for the lighting owner; the record is defined alongside
    // the shared codecs so worlds and passes share one layout authority.
    using WorldLightingInputs = lighting::WorldLightingInputs;
}
