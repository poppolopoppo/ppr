module;
#include "pP/Macros.h"
module engine.app;

import :renderer.presentation;
import :renderer.types;

import engine.core;
import engine.math;
import engine.rhi;
import std;

namespace pP {
    // ReSharper disable once CppUseInternalLinkage
    PPR_DEFINE_LOG_CATEGORY(Presentation, debug, none)

    namespace {
        constexpr u32 kMinPixelScale{1u};
        constexpr u32 kMaxPixelScale{8u};
    }

    // ------------------------------------------------------------------
    // resolution and presentation values
    // ------------------------------------------------------------------

    Expected<u64> allocateWorldLifetimeId() noexcept {
        static std::atomic<u64> highwater{};
        u64 prior = highwater.load(std::memory_order_relaxed);
        do {
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                Presentation, prior != std::numeric_limits<u64>::max()
                                  ? std::error_code{}
                                  : std::make_error_code(std::errc::value_too_large));
        } while (not highwater.compare_exchange_weak(prior, prior + 1u, std::memory_order_relaxed));

        return prior + 1u;
    }

    Expected<PresentationGrid> makePresentationGrid(const int2 framebuffer, const u32 pixel_scale) {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            Presentation, pixel_scale >= kMinPixelScale and pixel_scale <= kMaxPixelScale
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            Presentation, framebuffer.x > 0 and framebuffer.y > 0 ? std::error_code{}
                                                                  : std::make_error_code(std::errc::invalid_argument));

        // Each axis is independent so one odd axis never stretches the other.
        // The intermediate arithmetic is wide enough that only the resolve
        // backing can overflow an i32 for an extreme window.
        const auto axis = [pixel_scale](const i32 window, i32 &resolved, i32 &raster, i32 &backing) {
            const i64 w = window;
            const i64 p = pixel_scale;
            const i64 r = (w + p - 1) / p;
            const i64 s = (r + 1) / 2;
            const i64 b = 2 * s;
            PPR_RETURN_ERROR_ON_FAIL(
                Presentation, b <= std::numeric_limits<i32>::max() ? std::error_code{}
                                                                   : std::make_error_code(std::errc::value_too_large));
            resolved = static_cast<i32>(r);
            raster = static_cast<i32>(s);
            backing = static_cast<i32>(b);
            return std::error_code{};
        };

        PresentationGrid grid{};
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            Presentation, axis(framebuffer.x, grid.m_resolved.x, grid.m_raster.x, grid.m_backing.x));
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            Presentation, axis(framebuffer.y, grid.m_resolved.y, grid.m_raster.y, grid.m_backing.y));
        grid.m_window = framebuffer;
        grid.m_pixel_scale = pixel_scale;
        return grid;
    }

    float2 materialGradientScaleForSpans(const int2 raster_span, const int2 target_span) noexcept {
        PPR_ASSERT(raster_span.x > 0 and raster_span.y > 0 and target_span.x > 0 and target_span.y > 0);
        return float2{
            static_cast<float>(raster_span.x) / static_cast<float>(target_span.x),
            static_cast<float>(raster_span.y) / static_cast<float>(target_span.y)};
    }

    // ------------------------------------------------------------------
    // post settings
    // ------------------------------------------------------------------

    std::error_code validatePostProcessSettings(const PostProcessSettings &settings) {
        PPR_RETURN_ERROR_ON_FAIL(
            Presentation, std::isfinite(settings.m_exposure_ev) and
                                  settings.m_exposure_ev >= -16.0f and
                                  settings.m_exposure_ev <= 16.0f and
                                  std::isfinite(settings.m_adaptation_tau) and
                                  std::isfinite(settings.m_ev_min) and
                                  std::isfinite(settings.m_ev_max) and
                                  std::isfinite(settings.m_bloom_intensity) and
                                  std::isfinite(settings.m_bloom_threshold) and
                                  std::isfinite(settings.m_sharpen_strength)
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));

        PPR_RETURN_ERROR_ON_FAIL(
            Presentation, settings.m_adaptation_tau > 0.0f and settings.m_ev_min <= settings.m_ev_max
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));
        PPR_RETURN_ERROR_ON_FAIL(
            Presentation, settings.m_bloom_intensity >= 0.0f and settings.m_bloom_threshold >= 0.0f
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));
        // The sharpen strength is a kernel weight: outside [0,1] it would either
        // invert the local contrast or exceed the configured cross-tap peak.
        PPR_RETURN_ERROR_ON_FAIL(
            Presentation, settings.m_sharpen_strength >= 0.0f and settings.m_sharpen_strength <= 1.0f
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));

        const auto &fusion = settings.m_fusion;
        PPR_RETURN_ERROR_ON_FAIL(
            Presentation, std::isfinite(fusion.m_strength) and
                                  fusion.m_strength >= 0.0f and
                                  fusion.m_strength <= 1.0f and
                                  std::isfinite(fusion.m_short_stops) and
                                  fusion.m_short_stops >= ExposureFusionSettings::kMinShortStops and
                                  fusion.m_short_stops <= ExposureFusionSettings::kMaxShortStops and
                                  std::isfinite(fusion.m_highlight_start) and
                                  fusion.m_highlight_start >= ExposureFusionSettings::kMinHighlightStart and
                                  fusion.m_highlight_start <= ExposureFusionSettings::kMaxHighlightStart
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));

        return {};
    }
}
