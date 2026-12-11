module;
#include "pP/UnitTest.h"

module engine.tests.app;

import engine.core;
import engine.app;
import std;

namespace pP::tests::detail::PerformanceWidgetTests {
    // ------------------------------------------------------------------
    // performance widget
    // ------------------------------------------------------------------

    namespace {
        void publishScope(
            ui::PerformanceWidget &widget, const u64 frame, const std::string_view id, const std::string_view label,
            const std::string_view lane, const std::string_view parent, const float milliseconds, const u32 order) {
            const std::array<ui::ProfileLane, 1u> lanes{
                ui::ProfileLane{.m_id = lane, .m_label = lane == "render" ? "Render CPU" : "GPU A+B+C", .m_order = 0u}};
            const std::array<ui::ProfileScopeSample, 1u> scopes{ui::ProfileScopeSample{
                .m_id = id,
                .m_label = label,
                .m_lane = lane,
                .m_parent = parent,
                .m_milliseconds = milliseconds,
                .m_order = order}};
            widget.observeProfileScopes(frame, {.m_lanes = lanes, .m_scopes = scopes});
        }
    }

    PPR_UNIT_TEST (empty_history_has_zero_statistics) {
        const ui::PerformanceWidget widget;
        PPR_TEST_ASSERT(widget.sampleCount() == 0u);
        PPR_TEST_ASSERT(widget.scopeCount() == 0u and widget.laneCount() == 0u);
        const auto &statistics = widget.frameStatistics();
        PPR_TEST_ASSERT(statistics.m_average == 0.0f);
        PPR_TEST_ASSERT(statistics.m_p50 == 0.0f);
        PPR_TEST_ASSERT(statistics.m_p95 == 0.0f);
        PPR_TEST_ASSERT(statistics.m_p99 == 0.0f);
        PPR_TEST_ASSERT(statistics.m_minimum == 0.0f);
        PPR_TEST_ASSERT(statistics.m_maximum == 0.0f);
        PPR_TEST_ASSERT(statistics.m_over_budget == 0u);
        PPR_TEST_ASSERT(widget.scopeStatistics("unknown").m_average == 0.0f);
        PPR_TEST_ASSERT(widget.scopeValue("unknown") == 0.0f);
    };

    PPR_UNIT_TEST (scope_history_is_keyed_by_frame_and_updates_in_place) {
        ui::PerformanceWidget widget;
        widget.observeFrameInterval(11u, 16.0f);
        publishScope(widget, 11u, "gpu.scene", "Scene", "gpu", "", 2.0f, 0u);
        // A repeated delivery for the same frame updates the sample, not the
        // sample count, and never shifts another frame's history.
        publishScope(widget, 11u, "gpu.scene", "Scene", "gpu", "", 2.0f, 0u);
        PPR_TEST_ASSERT(widget.scopeCount() == 1u and widget.laneCount() == 1u);
        PPR_TEST_ASSERT(widget.scopeValue("gpu.scene") == 2.0f);
        PPR_TEST_ASSERT(widget.scopeStatistics("gpu.scene").m_average == 2.0f);

        publishScope(widget, 9u, "gpu.scene", "Scene", "gpu", "", 5.0f, 0u);
        publishScope(widget, 12u, "gpu.scene", "Scene", "gpu", "", 4.0f, 0u);
        PPR_TEST_ASSERT(widget.scopeValue("gpu.scene") == 4.0f);
        const auto statistics = widget.scopeStatistics("gpu.scene");
        PPR_TEST_ASSERT(statistics.m_minimum == 2.0f and statistics.m_maximum == 5.0f);
        PPR_TEST_ASSERT(statistics.m_average > 3.66f and statistics.m_average < 3.67f);
        PPR_TEST_ASSERT(widget.sampleCount() == 1u);
    };

    PPR_UNIT_TEST (single_sample_and_budget_boundary) {
        ui::PerformanceWidget widget;
        widget.observeFrameInterval(1u, ui::PerformanceWidget::kBudgetMs);
        publishScope(widget, 1u, "render.execute", "Execute", "render", "", 20.0f, 0u);
        PPR_TEST_ASSERT(widget.sampleCount() == 1u);
        const auto &frame = widget.frameStatistics();
        PPR_TEST_ASSERT(frame.m_average == ui::PerformanceWidget::kBudgetMs);
        PPR_TEST_ASSERT(
            frame.m_p50 == frame.m_average and frame.m_p95 == frame.m_average and frame.m_p99 == frame.m_average);
        PPR_TEST_ASSERT(frame.m_minimum == frame.m_average and frame.m_maximum == frame.m_average);
        PPR_TEST_ASSERT(frame.m_over_budget == 0u);

        const auto render = widget.scopeStatistics("render.execute");
        PPR_TEST_ASSERT(render.m_average == 20.0f);
        PPR_TEST_ASSERT(render.m_p50 == 20.0f and render.m_p95 == 20.0f and render.m_p99 == 20.0f);
        PPR_TEST_ASSERT(render.m_minimum == 20.0f and render.m_maximum == 20.0f);
        PPR_TEST_ASSERT(render.m_over_budget == 1u);
    };

    PPR_UNIT_TEST (scope_channels_report_nearest_rank_percentiles) {
        ui::PerformanceWidget widget;
        for (int index = 1; index <= 16; ++index) {
            widget.observeFrameInterval(static_cast<u64>(index), static_cast<float>(index));
            publishScope(
                widget, static_cast<u64>(index), "render.execute", "Execute", "render", "",
                static_cast<float>(101 - index), 0u);
        }

        const auto &frame = widget.frameStatistics();
        PPR_TEST_ASSERT(frame.m_average == 8.5f);
        PPR_TEST_ASSERT(frame.m_p50 == 8.0f and frame.m_p95 == 16.0f and frame.m_p99 == 16.0f);
        PPR_TEST_ASSERT(frame.m_minimum == 1.0f and frame.m_maximum == 16.0f);
        PPR_TEST_ASSERT(frame.m_over_budget == 0u);

        const auto render = widget.scopeStatistics("render.execute");
        PPR_TEST_ASSERT(render.m_average == 92.5f);
        PPR_TEST_ASSERT(render.m_p50 == 92.0f and render.m_p95 == 100.0f and render.m_p99 == 100.0f);
        PPR_TEST_ASSERT(render.m_minimum == 85.0f and render.m_maximum == 100.0f);
        PPR_TEST_ASSERT(render.m_over_budget == 16u);
    };

    PPR_UNIT_TEST (rolling_history_discards_oldest_samples) {
        ui::PerformanceWidget widget;
        for (u64 frame = 1u; frame <= 256u; ++frame) {
            widget.observeFrameInterval(frame, static_cast<float>(frame));
            publishScope(widget, frame, "render.execute", "Execute", "render", "", static_cast<float>(frame * 2u), 0u);
        }

        PPR_TEST_ASSERT(widget.sampleCount() == ui::PerformanceWidget::kWindow);
        const auto &frame = widget.frameStatistics();
        PPR_TEST_ASSERT(frame.m_average == 136.5f);
        PPR_TEST_ASSERT(frame.m_p50 == 136.0f and frame.m_p95 == 244.0f and frame.m_p99 == 254.0f);
        PPR_TEST_ASSERT(frame.m_minimum == 17.0f and frame.m_maximum == 256.0f);
        PPR_TEST_ASSERT(frame.m_over_budget == 240u);

        const auto render = widget.scopeStatistics("render.execute");
        PPR_TEST_ASSERT(render.m_average == 273.0f);
        PPR_TEST_ASSERT(render.m_p50 == 272.0f and render.m_p95 == 488.0f and render.m_p99 == 508.0f);
        PPR_TEST_ASSERT(render.m_minimum == 34.0f and render.m_maximum == 512.0f);
        PPR_TEST_ASSERT(render.m_over_budget == 240u);
    };

    PPR_UNIT_TEST (paused_widget_ignores_published_samples) {
        ui::PerformanceWidget widget;
        widget.setPaused(true);
        widget.observeFrameInterval(1u, 10.0f);
        publishScope(widget, 1u, "gpu.scene", "Scene", "gpu", "", 3.0f, 0u);
        PPR_TEST_ASSERT(widget.sampleCount() == 0u);
        PPR_TEST_ASSERT(widget.scopeCount() == 0u and widget.laneCount() == 0u);

        widget.setPaused(false);
        widget.observeFrameInterval(2u, 10.0f);
        publishScope(widget, 2u, "gpu.scene", "Scene", "gpu", "", 3.0f, 0u);
        PPR_TEST_ASSERT(widget.sampleCount() == 1u);
        PPR_TEST_ASSERT(widget.scopeValue("gpu.scene") == 3.0f);
    };
}

namespace pP::tests {
    const UnitTest performance_widget = UnitTest::Named("performance_widget") / [](UnitTest::IRun &_) -> void {
        _.recurse({
            detail::PerformanceWidgetTests::empty_history_has_zero_statistics,
            detail::PerformanceWidgetTests::scope_history_is_keyed_by_frame_and_updates_in_place,
            detail::PerformanceWidgetTests::single_sample_and_budget_boundary,
            detail::PerformanceWidgetTests::scope_channels_report_nearest_rank_percentiles,
            detail::PerformanceWidgetTests::rolling_history_discards_oldest_samples,
            detail::PerformanceWidgetTests::paused_widget_ignores_published_samples,
        });
    };

    const UnitTest &performance_widgetTests() noexcept {
        return performance_widget;
    }
}
