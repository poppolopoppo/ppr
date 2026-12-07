export module engine.app:renderer.presentation;

import :renderer.types;

import engine.core;
import engine.math;
import engine.rhi;
import std;

export namespace pP {
    // ------------------------------------------------------------------
    // resolution and presentation values
    // ------------------------------------------------------------------
    // The window extent W, integer pixelization P and resolved content R are
    // independent of the multisampled reconstruction extent. R is the only
    // valid post-processing/history/statistics region; B may carry padding.

    struct PresentationGrid {
        int2 m_window{zero_v}, m_resolved{zero_v}, m_raster{zero_v}, m_backing{zero_v};
        u32 m_pixel_scale{1u};

        [[nodiscard]] bool operator==(const PresentationGrid &other) const noexcept {
            return m_window.x == other.m_window.x and
                   m_window.y == other.m_window.y and
                   m_resolved.x == other.m_resolved.x and
                   m_resolved.y == other.m_resolved.y and
                   m_raster.x == other.m_raster.x and
                   m_raster.y == other.m_raster.y and
                   m_backing.x == other.m_backing.x and
                   m_backing.y == other.m_backing.y and
                   m_pixel_scale == other.m_pixel_scale;
        }
    };

    /// Checked W/P/R/S/B arithmetic for a positive framebuffer. The caller
    /// suspends scene work for a zero framebuffer instead of fabricating an
    /// extent. A zero window extent or a pixel scale outside 1..8 is rejected.
    [[nodiscard]] Expected<PresentationGrid> makePresentationGrid(int2 framebuffer, u32 pixel_scale);

    /// Source-raster texels per target texel along the same projected span.
    [[nodiscard]] float2 materialGradientScaleForSpans(int2 raster_span, int2 target_span) noexcept;

    // Scene draw settings; preparation and lighting transport are independent.
    struct SceneRenderSettings {
        bool m_background{true};
        bool m_terrain{true};
        bool m_particles{true};
        bool m_bicubic_hrc_probes{true};

        [[nodiscard]] bool operator==(const SceneRenderSettings &) const noexcept = default;
    };

    // ------------------------------------------------------------------
    // resolved scene binding and post settings
    // ------------------------------------------------------------------

    /// Immutable read binding to a resolved scene image. Strong ownership keeps
    /// the allocation alive; it does not alone exclude another GPU writer. The
    /// producer and the consuming submission order the backing through its last
    /// read. `m_valid` names the content region inside `m_backing`.
    struct ResolvedHdrView {
        rhi::ComPtr<rhi::ITextureView> m_view;
        GridWorldIdentity m_world;
        int2 m_backing{zero_v}, m_valid{zero_v};
    };

    struct ExposureFusionSettings {
        static constexpr float kMinShortStops{1.0f}, kMaxShortStops{5.0f};

        // Keep the five-stop bracket from reversing the order of midtone lightness.
        static constexpr float kMinHighlightStart{0.52f}, kMaxHighlightStart{0.85f};

        float m_strength{1.0f};
        float m_short_stops{3.0f};
        float m_highlight_start{0.55f};

        [[nodiscard]] bool operator==(const ExposureFusionSettings &) const noexcept = default;
    };

    struct PostProcessSettings {
        float m_exposure_ev{0.0f}, m_adaptation_tau{0.7f};
        float m_ev_min{-4.0f}, m_ev_max{4.0f};
        float m_bloom_intensity{0.125f}, m_bloom_threshold{1.0f};
        float m_sharpen_strength{0.5f};
        ExposureFusionSettings m_fusion{};
        bool m_auto_exposure{true}, m_bloom_enabled{true};
        bool m_sharpen_enabled{true};

        [[nodiscard]] bool operator==(const PostProcessSettings &) const noexcept = default;
    };

    /// Finite fields, a positive adaptation time constant, an ordered EV clamp,
    /// Non-negative bloom controls, a sharpen strength inside [0,1] and
    /// exposure fusion controls inside their declared domains.
    [[nodiscard]] std::error_code validatePostProcessSettings(const PostProcessSettings &settings);
}
