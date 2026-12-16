module;
#include "pP/UnitTest.h"

module game.tests;

import engine.core;
import engine.sim;
import game.colony.buildings;
import game.colony.tools;
import game.colony.driver;
import std;

namespace pP::game::tests::detail::tools {
    // ------------------------------------------------------------------
    // construction gestures
    // ------------------------------------------------------------------

    using namespace colony;

    PPR_UNIT_TEST (construction_keeps_the_press_corner_and_consumes_one_order) {
        BuildGesture build;
        build.begin(7u, EBuildAction::lamp, 42u, sim::GlobalCellPos{40u, 32u});
        build.track(sim::GlobalCellPos{0u, 63u});
        PPR_TEST_ASSERT(build.clampedX() and not build.clampedY());

        const Footprint expected{.m_min = {9u, 32u}, .m_width = 32u, .m_height = 32u, .m_element = 42u};
        PPR_TEST_ASSERT(build.footprint() == expected);
        build.track(std::nullopt);
        PPR_TEST_ASSERT(build.anchored() and not build.inside() and build.footprint() == expected);

        build.track(sim::GlobalCellPos{41u, 100u});
        PPR_TEST_ASSERT(not build.clampedX() and build.clampedY());
        const auto order = build.release(7u);
        PPR_TEST_ASSERT(order and order->m_world == 7u and order->m_action == EBuildAction::lamp);
        PPR_TEST_ASSERT(
            order->m_footprint == Footprint{.m_min = {40u, 32u}, .m_width = 2u, .m_height = 32u, .m_element = 42u});
        PPR_TEST_ASSERT(not build.active() and not build.release(7u));
    };

    PPR_UNIT_TEST (construction_requires_a_valid_press_release_and_world) {
        BuildGesture build;
        constexpr sim::GlobalCellPos cell{5u, 6u};
        build.begin(7u, EBuildAction::wall, 1u, std::nullopt);
        build.track(cell);
        PPR_TEST_ASSERT(not build.anchored() and not build.release(7u));

        build.begin(7u, EBuildAction::wall, 1u, cell);
        build.track(std::nullopt);
        PPR_TEST_ASSERT(not build.release(7u));

        build.begin(7u, EBuildAction::demolish, 1u, cell);
        build.cancel();
        build.track(cell);
        PPR_TEST_ASSERT(not build.release(7u));

        build.begin(7u, EBuildAction::demolish, 1u, cell);
        PPR_TEST_ASSERT(not build.release(8u) and not build.release(7u));

        build.begin(8u, EBuildAction::demolish, 1u, cell);
        const auto order = build.release(8u);
        PPR_TEST_ASSERT(order and order->m_action == EBuildAction::demolish);
        PPR_TEST_ASSERT(order->m_footprint == Footprint{.m_min = cell, .m_width = 1u, .m_height = 1u, .m_element = 1u});
    };

    // ------------------------------------------------------------------
    // Terrain stroke continuity
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (continuous_strokes_split_at_chrome_without_replaying_or_bridging) {
        TerrainGesture gesture;
        TerrainStrokeCommand brush{
            .m_world = 12u,
            .m_first_wave = 1u,
            .m_point = {2.5, 3.5},
            .m_radius = 4.0,
            .m_kelvin = -10.0,
            .m_tool = ETerrainBrush::heat};
        const auto first = gesture.begin(brush, true);
        PPR_TEST_ASSERT(first.m_kind == ETerrainInput::begin and first.m_command.m_stroke != 0u);
        PPR_TEST_ASSERT(not gesture.track(brush.m_point));

        brush.m_kelvin = 100.0;
        const TerrainBrushPoint bend{3.5, 4.0};
        const auto move = gesture.track(bend);
        PPR_TEST_ASSERT(move and move->m_kind == ETerrainInput::move);
        PPR_TEST_ASSERT(move->m_command.m_stroke == first.m_command.m_stroke and move->m_command.m_kelvin == -10.0);

        const auto release = gesture.track(std::nullopt);
        PPR_TEST_ASSERT(release and release->m_kind == ETerrainInput::release);
        PPR_TEST_ASSERT(release->m_command.m_point == bend and not gesture.track(std::nullopt));

        const auto resumed = gesture.track(bend);
        PPR_TEST_ASSERT(resumed and resumed->m_kind == ETerrainInput::begin);
        PPR_TEST_ASSERT(resumed->m_command.m_stroke > first.m_command.m_stroke);
        PPR_TEST_ASSERT(resumed->m_command.m_world == 12u and resumed->m_command.m_kelvin == -10.0);

        const auto final = gesture.finish();
        PPR_TEST_ASSERT(final and final->m_stroke == resumed->m_command.m_stroke);
        PPR_TEST_ASSERT(not gesture.finish() and not gesture.track(bend));

        const auto stamp = gesture.begin(brush, false);
        PPR_TEST_ASSERT(stamp.m_command.m_stroke > final->m_stroke and stamp.m_command.m_kelvin == 100.0);
        PPR_TEST_ASSERT(not gesture.track(bend) and not gesture.track(std::nullopt));
        const auto end = gesture.finish();
        PPR_TEST_ASSERT(end and end->m_point == brush.m_point);
    };

    // ------------------------------------------------------------------
    // physical brush settings and lifecycle admission
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (settings_domains_and_disabled_driver_cleanup) {
        ToolSettings settings{};
        PPR_TEST_ASSERT(settings.m_acceleration_m_s2 == 100.0);
        PPR_TEST_ASSERT(not validateToolSettings(settings));

        settings.m_radius_m = 1.0 / 3.0;
        settings.m_acceleration_m_s2 = 0.0;
        settings.m_spawn_count = 1u;
        PPR_TEST_ASSERT(not validateToolSettings(settings));

        settings.m_radius_m = 32.0;
        settings.m_acceleration_m_s2 = 1000.0;
        settings.m_spawn_count = 4096u;
        PPR_TEST_ASSERT(not validateToolSettings(settings));

        for (const double value:
            {0.0, 32.001, std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()}) {
            auto invalid = settings;
            invalid.m_radius_m = value;
            PPR_TEST_ASSERT(validateToolSettings(invalid) == std::errc::invalid_argument);
        }

        for (const double value: {-1.0, 1000.001, std::numeric_limits<double>::quiet_NaN()}) {
            auto invalid = settings;
            invalid.m_acceleration_m_s2 = value;
            PPR_TEST_ASSERT(validateToolSettings(invalid) == std::errc::invalid_argument);
        }

        for (const u32 count: {0u, 4097u}) {
            auto invalid = settings;
            invalid.m_spawn_count = count;
            PPR_TEST_ASSERT(validateToolSettings(invalid) == std::errc::invalid_argument);
        }

        settings.m_spawn_material.clear();
        PPR_TEST_ASSERT(validateToolSettings(settings) == std::errc::invalid_argument);

        ColonyDriver driver;
        PPR_TEST_ASSERT(not driver.setRadialForce({}));
        PPR_TEST_ASSERT(driver.setRadialForce({1.0, 1.0, 2.0, 20.0}) == std::errc::operation_not_permitted);
        PPR_TEST_ASSERT(driver.requestParticleTool({}) == std::errc::operation_not_permitted);
        PPR_TEST_ASSERT(not driver.shutdown());
        PPR_TEST_ASSERT(not driver.setRadialForce({}));
    };
}

namespace pP::game::tests {
    const UnitTest tools = UnitTest::Named("tools") / [](UnitTest::IRun &_) {
        _.recurse({
            detail::tools::construction_keeps_the_press_corner_and_consumes_one_order,
            detail::tools::construction_requires_a_valid_press_release_and_world,
            detail::tools::continuous_strokes_split_at_chrome_without_replaying_or_bridging,
            detail::tools::settings_domains_and_disabled_driver_cleanup,
        });
    };

    const UnitTest &gameToolsTests() noexcept {
        return tools;
    }
}
