module;
#include "pP/Macros.h"
#include "pP/UnitTest.h"
#include <cstdio>

module game.tests;
import engine.core;
import engine.sim;
import game.colony.agents;
import game.colony.buildings;
import game.colony.driver;
import game.colony.metric;
import game.colony.pathfinding;
import engine.asset;
import engine.image;
import game.colony.content;
import game.colony.worldgen;
import std;

#include "Colony.AuthoredFixture.Tests.h"

namespace pP::game::tests::detail::movement {
    // ------------------------------------------------------------------
    // movement
    // ------------------------------------------------------------------

    using namespace colony;

    PPR_UNIT_TEST (frontier_landing_copper_shaft_reaches_a_floor_gallery) {
        constexpr u64 seed = 106u;
        constexpr u32 edge = 1024u;
        constexpr sim::GlobalCellPos shaft{578u, 685u};
        constexpr u32 shaft_width = 3u, shaft_height = 17u;
        constexpr float shaft_centre_m = (shaft.m_x + 1.5f) / kFineCellsPerMetre;
        const auto period = TimeSpan{std::chrono::seconds{1}} / 60u;

        config::Diagnostics diagnostics;
        ParallelScheduler workers{
            "Frontier traversal preparation", 4u, 4u * static_cast<std::size_t>(hal::page_granularity)};
        const sim::GenerationExecution execution{.m_scheduler = &workers};
        auto prepared = prepareWorld(
            std::filesystem::current_path() / "worldgen/default", "frontier", seed, ITimerClock::steady(), diagnostics,
            execution, edge);
        PPR_TEST_ASSERT(prepared.has_value());

        ColonyDriver driver;
        PPR_TEST_ASSERT(
            not driver.initPrepared({.m_seed = seed, .m_world_edge = edge}, std::move(*prepared), &execution));
        const auto actor = driver.controlledEntity();
        PPR_TEST_ASSERT(actor.has_value());
        const auto pose = [&]() {
            const auto *const body = driver.registry().get<sim::BodyState>(*actor);
            PPR_TEST_ASSERT(body != nullptr);
            return *body;
        };
        const auto start = pose();

        // The narrow shaft starts in the exposed copper patch. Removing it
        // through the normal dig path opens the landing floor into a cave.
        driver.setPaused(true);
        PPR_TEST_ASSERT(not driver.requestDig(shaft, shaft_width, shaft_height));
        PPR_TEST_ASSERT(not driver.update(TimeSpan{}));
        PPR_TEST_ASSERT(not driver.editPending() and driver.digTotal() == 42u);
        driver.setPaused(false);

        PPR_TEST_ASSERT(not driver.setPlayerCommand({1, 0}));
        for (u32 tick = 0u; tick < 300u and pose().m_x < shaft_centre_m - 0.02f; ++tick) {
            PPR_TEST_ASSERT(not driver.update(period));
        }

        driver.clearPlayerCommand();
        PPR_TEST_ASSERT(std::abs(pose().m_x - shaft_centre_m) < 0.1f);
        for (u32 tick = 0u; tick < 240u; ++tick) {
            PPR_TEST_ASSERT(not driver.update(period));
        }

        const auto gallery = pose();
        PPR_TEST_ASSERT(gallery.m_y < start.m_y - 12.0f);
        PPR_TEST_ASSERT(std::abs(gallery.m_velocity_y) < 0.1f);

        PPR_TEST_ASSERT(not driver.setPlayerCommand({1, 0}));
        for (u32 tick = 0u; tick < 45u; ++tick) {
            PPR_TEST_ASSERT(not driver.update(period));
        }

        constexpr sim::GlobalCellPos lip{582u, 651u};
        constexpr u32 lip_width = 8u;
        const auto blocked = pose();
        PPR_TEST_ASSERT(blocked.m_x < static_cast<float>(lip.m_x) / kFineCellsPerMetre);

        // The apparent gallery has a one-cell floor step at the shaft exit.
        // Cut the step through the terrain tool while keeping its support.
        driver.setPaused(true);
        PPR_TEST_ASSERT(not driver.requestDig(lip, lip_width, 1u));
        PPR_TEST_ASSERT(not driver.update(TimeSpan{}));
        PPR_TEST_ASSERT(not driver.editPending() and driver.digTotal() == 42u + lip_width);
        driver.setPaused(false);

        PPR_TEST_ASSERT(not driver.setPlayerCommand({1, 0}));
        for (u32 tick = 0u; tick < 45u; ++tick) {
            PPR_TEST_ASSERT(not driver.update(period));
        }

        const auto reached = pose();
        PPR_TEST_ASSERT(reached.m_x > gallery.m_x + 1.0f);
        PPR_TEST_ASSERT(std::abs(reached.m_y - gallery.m_y) < 0.34f);
        _.log(
            std::format(
                "Frontier 106 landing ({:.3f}, {:.3f}) -> shaft ({:.3f}, {:.3f}) -> gallery ({:.3f}, {:.3f})",
                start.m_x, start.m_y, gallery.m_x, gallery.m_y, reached.m_x, reached.m_y));
        PPR_TEST_ASSERT(not driver.shutdown());
    };

    sim::Entity addFixtureActor(sim::Registry &registry) {
        const auto entity = registry.create();
        const u64 key = (static_cast<u64>(entity.m_generation) << 32u) | entity.m_index;
        registry.emplace<Agent>(entity, Agent{.m_key = key});
        registry.emplace<Needs>(entity, Needs{});
        registry.emplace<sim::BodyState>(entity, sim::BodyState{});
        registry.emplace<sim::BodyDefinition>(
            entity, sim::BodyDefinition{
                        .m_motion = sim::EMotionKind::dynamic,
                        .m_half_width = 0.4f,
                        .m_half_height = 0.9f,
                        .m_fixed_rotation = true});
        return entity;
    }

    // ------------------------------------------------------------------
    // released navigation writes
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (far_navigation_write_preserves_active_search) {
        sim::Registry registry;
        sim::ChunkGrid grid;
        PPR_TEST_ASSERT(not registerColonyComponents(registry));
        const auto entity = registry.create();
        registry.emplace<PathReq>(entity, PathReq{entity, {10u, 10u}, {16u, 10u}});
        PPR_TEST_ASSERT(not grid.setCell({10u, 11u}, {1u, 293.0f}));

        Pathfinder finder;
        stepPathfinding(grid, registry, finder, 2u);
        const auto node_count = finder.m_nodes.size();
        const auto head = finder.m_head;
        const auto *const bits = finder.m_bits.data();
        const auto bounds = finder.m_probed;
        const std::array writes{NavigationWrite{{400u, 10u}, 0u, 1u}};
        PPR_TEST_ASSERT(not grid.setCell(writes[0].m_pos, {1u, 293.0f}));
        applyReleasedNavigationWrites(registry, finder, writes);

        PPR_TEST_ASSERT(finder.m_has_search and finder.m_nodes.size() == node_count and finder.m_head == head);
        PPR_TEST_ASSERT(finder.m_bits.data() == bits);
        PPR_TEST_ASSERT(finder.m_probed.m_min == bounds.m_min and finder.m_probed.m_max == bounds.m_max);

        const std::array paint{NavigationWrite{{10u, 11u}, 1u, 2u}};
        PPR_TEST_ASSERT(not grid.setCell(paint[0].m_pos, {2u, 293.0f}));
        applyReleasedNavigationWrites(registry, finder, paint);

        const std::array heat{NavigationWrite{{10u, 11u}, 2u, 2u}};
        PPR_TEST_ASSERT(not grid.setCell(heat[0].m_pos, {2u, 400.0f}));
        applyReleasedNavigationWrites(registry, finder, heat);
        applyReleasedNavigationWrites(registry, finder, {});
        PPR_TEST_ASSERT(finder.m_has_search and finder.m_nodes.size() == node_count and finder.m_head == head);

        stepPathfinding(grid, registry, finder, kExpansionsPerTick);
        const auto *const path = registry.get<PathComp>(entity);
        PPR_TEST_ASSERT(path and not path->m_partial and path->m_count == 6u);
    };

    PPR_UNIT_TEST (near_navigation_closure_resets_active_search_and_reuses_visited_storage) {
        sim::Registry registry;
        sim::ChunkGrid grid;
        PPR_TEST_ASSERT(not registerColonyComponents(registry));
        const auto entity = registry.create();
        registry.emplace<PathReq>(entity, PathReq{entity, {10u, 10u}, {16u, 10u}});

        Pathfinder finder;
        stepPathfinding(grid, registry, finder, 2u);
        PPR_TEST_ASSERT(finder.m_nodes.size() == 8u);
        const auto old_nodes = finder.m_nodes;
        const auto *const bits = finder.m_bits.data();
        const auto *const nodes = finder.m_nodes.data();
        const auto *const frontier = finder.m_frontier.data();
        const auto visited = [&](const u32 x, const u32 y) {
            const u32 packed = y * sim::kWorldEdge + x;
            return (finder.m_bits[packed / 64u] & (u64{1u} << (packed % 64u))) != 0u;
        };

        PPR_TEST_ASSERT(visited(11u, 10u) and visited(12u, 10u) and visited(9u, 10u));

        const std::array writes{NavigationWrite{{11u, 10u}, 0u, 1u}};
        PPR_TEST_ASSERT(not grid.setCell(writes[0].m_pos, {1u, 293.0f}));
        applyReleasedNavigationWrites(registry, finder, writes);

        PPR_TEST_ASSERT(not finder.m_has_search and finder.m_nodes.empty() and finder.m_frontier.empty());
        PPR_TEST_ASSERT(finder.m_head == 0u and finder.m_closest == 0u and finder.m_closest_dist == 0u);
        PPR_TEST_ASSERT(finder.m_probed.m_min == sim::GlobalCellPos{sim::kWorldEdge, sim::kWorldEdge});
        PPR_TEST_ASSERT(finder.m_probed.m_max == sim::GlobalCellPos{0u, 0u});
        PPR_TEST_ASSERT(finder.m_bits.data() == bits and finder.m_nodes.data() == nodes);
        PPR_TEST_ASSERT(finder.m_frontier.data() == frontier);

        for (const auto &node: old_nodes) {
            PPR_TEST_ASSERT((finder.m_bits[node.m_packed / 64u] & (u64{1u} << (node.m_packed % 64u))) == 0u);
        }

        PPR_TEST_ASSERT(registry.get<PathReq>(entity)->m_from == sim::GlobalCellPos{10u, 10u});
        PPR_TEST_ASSERT(not registry.get<PathComp>(entity));
        stepPathfinding(grid, registry, finder, kExpansionsPerTick);
        const auto *const path = registry.get<PathComp>(entity);
        PPR_TEST_ASSERT(path and not path->m_partial and path->m_count == 8u);

        for (u32 point = 0u; point < path->m_count; ++point) {
            PPR_TEST_ASSERT(isWalkable(grid, path->m_pts[point]));
        }
    };

    PPR_UNIT_TEST (opening_a_rejected_probe_restarts_pending_search) {
        sim::Registry registry;
        sim::ChunkGrid grid;
        PPR_TEST_ASSERT(not registerColonyComponents(registry));
        const auto entity = registry.create();
        registry.emplace<PathReq>(entity, PathReq{entity, {10u, 10u}, {13u, 10u}});
        PPR_TEST_ASSERT(not grid.setCell({11u, 10u}, {1u, 293.0f}));

        Pathfinder finder;
        stepPathfinding(grid, registry, finder, 1u);
        const auto *const bits = finder.m_bits.data();
        const std::array writes{NavigationWrite{{11u, 10u}, 1u, 0u}};
        PPR_TEST_ASSERT(not grid.setCell(writes[0].m_pos, {}));
        applyReleasedNavigationWrites(registry, finder, writes);
        PPR_TEST_ASSERT(not finder.m_has_search and finder.m_nodes.empty() and finder.m_frontier.empty());
        PPR_TEST_ASSERT(finder.m_bits.data() == bits);

        // Restarting the pending request probes the formerly rejected cell.
        stepPathfinding(grid, registry, finder, 1u);
        const u32 opened = 10u * sim::kWorldEdge + 11u;
        PPR_TEST_ASSERT((finder.m_bits[opened / 64u] & (u64{1u} << (opened % 64u))) != 0u);

        stepPathfinding(grid, registry, finder, kExpansionsPerTick);
        const auto *const path = registry.get<PathComp>(entity);
        PPR_TEST_ASSERT(path and not path->m_partial and path->m_count == 3u);
    };

    PPR_UNIT_TEST (any_opening_requeues_partial_and_blocked_routes_but_retains_complete_routes) {
        for (const u32 start_x: {9u, 10u}) {
            sim::Registry registry;
            sim::ChunkGrid grid;
            PPR_TEST_ASSERT(not registerColonyComponents(registry));
            const auto entity = registry.create();
            registry.emplace<PathReq>(entity, PathReq{entity, {start_x, 10u}, {13u, 10u}});
            const auto complete = registry.create();
            registry.emplace<PathReq>(complete, PathReq{complete, {20u, 20u}, {21u, 20u}});

            for (u32 x = 9u; x <= 10u; ++x) {
                PPR_TEST_ASSERT(not grid.setCell({x, 9u}, {1u, 293.0f}));
                PPR_TEST_ASSERT(not grid.setCell({x, 11u}, {1u, 293.0f}));
            }

            PPR_TEST_ASSERT(not grid.setCell({8u, 10u}, {1u, 293.0f}));
            PPR_TEST_ASSERT(not grid.setCell({11u, 10u}, {1u, 293.0f}));
            PPR_TEST_ASSERT(not grid.setCell({100u, 10u}, {1u, 293.0f}));

            Pathfinder finder;
            stepPathfinding(grid, registry, finder, kExpansionsPerTick);
            stepPathfinding(grid, registry, finder, kExpansionsPerTick);
            const auto *const path = registry.get<PathComp>(entity);
            PPR_TEST_ASSERT(path and path->m_partial and path->m_count == 10u - start_x);
            const auto before = *path;
            const auto complete_before = *registry.get<PathComp>(complete);
            const std::array paint{NavigationWrite{{11u, 10u}, 1u, 2u}};
            PPR_TEST_ASSERT(not grid.setCell(paint[0].m_pos, {2u, 293.0f}));
            applyReleasedNavigationWrites(registry, finder, paint);
            PPR_TEST_ASSERT(registry.get<PathComp>(entity) and *registry.get<PathComp>(entity) == before);

            const std::array remote_opening{NavigationWrite{{100u, 10u}, 1u, 0u}};
            PPR_TEST_ASSERT(not grid.setCell(remote_opening[0].m_pos, {}));
            applyReleasedNavigationWrites(registry, finder, remote_opening);
            PPR_TEST_ASSERT(not registry.get<PathComp>(entity));
            PPR_TEST_ASSERT(*registry.get<PathComp>(complete) == complete_before);

            stepPathfinding(grid, registry, finder, kExpansionsPerTick);
            PPR_TEST_ASSERT(registry.get<PathComp>(entity) and *registry.get<PathComp>(entity) == before);

            const std::array writes{NavigationWrite{{11u, 10u}, 2u, 0u}};
            PPR_TEST_ASSERT(not grid.setCell(writes[0].m_pos, {}));
            applyReleasedNavigationWrites(registry, finder, writes);
            PPR_TEST_ASSERT(not registry.get<PathComp>(entity));
            stepPathfinding(grid, registry, finder, kExpansionsPerTick);

            const auto *const retried = registry.get<PathComp>(entity);
            PPR_TEST_ASSERT(retried and not retried->m_partial and retried->m_count == 13u - start_x);
        }
    };

    PPR_UNIT_TEST (blocked_next_waypoint_reroutes_from_current_cell_and_can_use_ladder) {
        sim::Registry registry;
        sim::ChunkGrid grid;
        PPR_TEST_ASSERT(not registerColonyComponents(registry));
        const auto actor = addFixtureActor(registry);
        *registry.get<sim::BodyState>(actor) = {11.5f, 10.5f};
        constexpr sim::GlobalCellPos goal{15u, 10u};
        registry.emplace<PathReq>(actor, PathReq{actor, {10u, 10u}, goal});
        Plan plan{.m_site = goal};
        plan.m_actions[0] = {.m_target = goal};
        plan.m_action_count = 1u;
        registry.emplace<Plan>(actor, plan);

        Pathfinder finder;
        stepPathfinding(grid, registry, finder, kExpansionsPerTick);
        auto *const path = registry.get<PathComp>(actor);
        PPR_TEST_ASSERT(path and path->m_count == 5u);
        const auto before = *path;
        const auto ladder = registry.create();
        registry.emplace<BuildErrand>(
            ladder, BuildErrand{.m_print = {.m_min = {11u, 10u}, .m_width = 1u, .m_height = 2u, .m_ladder = true}});
        PPR_TEST_ASSERT(not grid.setCell({11u, 9u}, {1u, 293.0f}));

        const std::array writes{NavigationWrite{{12u, 10u}, 0u, 1u}};
        PPR_TEST_ASSERT(not grid.setCell(writes[0].m_pos, {1u, 293.0f}));
        applyReleasedNavigationWrites(registry, finder, writes);

        PPR_TEST_ASSERT(registry.get<PathComp>(actor) and *registry.get<PathComp>(actor) == before);
        Intent intent{1.0f, 1.0f, true};
        PPR_TEST_ASSERT(not agentIntent(grid, registry, finder, actor, intent));
        PPR_TEST_ASSERT(not registry.get<PathComp>(actor));
        PPR_TEST_ASSERT(registry.get<PathReq>(actor)->m_from == sim::GlobalCellPos{11u, 10u});
        PPR_TEST_ASSERT(*registry.get<Plan>(actor) == plan);
        PPR_TEST_ASSERT(not agentIntent(grid, registry, finder, actor, intent));
        PPR_TEST_ASSERT(intent.m_velocity_x == 0.0f and intent.m_velocity_y == 0.0f);

        stepPathfinding(grid, registry, finder, kExpansionsPerTick);
        const auto *const rerouted = registry.get<PathComp>(actor);
        PPR_TEST_ASSERT(rerouted and not rerouted->m_partial and rerouted->m_count == 6u);
        PPR_TEST_ASSERT(rerouted->m_pts[0] == sim::GlobalCellPos{11u, 11u});
        PPR_TEST_ASSERT(not agentIntent(grid, registry, finder, actor, intent));
        PPR_TEST_ASSERT(intent.m_climbing and intent.m_velocity_x == 0.0f and intent.m_velocity_y == kAgentSpeed);
    };

    PPR_UNIT_TEST (released_goal_closure_leaves_controlled_actor_untouched) {
        sim::Registry registry;
        sim::ChunkGrid grid;
        PPR_TEST_ASSERT(not registerColonyComponents(registry));
        const auto actor = addFixtureActor(registry);
        const auto controlled = addFixtureActor(registry);
        constexpr sim::GlobalCellPos goal{15u, 10u};
        for (const auto entity: {actor, controlled}) {
            *registry.get<sim::BodyState>(entity) = {10.5f, 10.5f};
            registry.emplace<PathReq>(entity, PathReq{entity, {10u, 10u}, goal});
        }

        Pathfinder finder;
        stepPathfinding(grid, registry, finder, kExpansionsPerTick);
        stepPathfinding(grid, registry, finder, kExpansionsPerTick);
        PPR_TEST_ASSERT(registry.get<PathComp>(actor) and registry.get<PathComp>(controlled));
        const auto player_path = *registry.get<PathComp>(controlled);
        Plan plan{.m_site = goal};
        plan.m_actions[0] = {.m_target = goal};
        plan.m_action_count = 1u;
        registry.emplace<Plan>(actor, plan);
        Intent before{};
        PPR_TEST_ASSERT(not playerIntent(registry, controlled, {-1, 0}, before));

        const std::array writes{NavigationWrite{goal, 0u, 1u}};
        PPR_TEST_ASSERT(not grid.setCell(goal, {1u, 293.0f}));
        applyReleasedNavigationWrites(registry, finder, writes, controlled);

        PPR_TEST_ASSERT(registry.get<PathComp>(actor));
        Intent neutral{1.0f, 1.0f, true};
        PPR_TEST_ASSERT(not agentIntent(grid, registry, finder, actor, neutral));
        PPR_TEST_ASSERT(not registry.get<PathComp>(actor));
        PPR_TEST_ASSERT(neutral.m_velocity_x == 0.0f and neutral.m_velocity_y == 0.0f and not neutral.m_climbing);
        PPR_TEST_ASSERT(registry.get<PathComp>(controlled) and *registry.get<PathComp>(controlled) == player_path);
        Intent after{};
        PPR_TEST_ASSERT(not playerIntent(registry, controlled, {-1, 0}, after));
        PPR_TEST_ASSERT(after.m_velocity_x == before.m_velocity_x and after.m_velocity_y == before.m_velocity_y);

        stepPathfinding(grid, registry, finder, kExpansionsPerTick);
        PPR_TEST_ASSERT(registry.remove<PathComp>(controlled));
        registry.get<PathReq>(controlled)->m_to = {16u, 10u};
        stepPathfinding(grid, registry, finder, 1u);
        PPR_TEST_ASSERT(finder.m_has_search and finder.m_entity == controlled);
        const auto node_count = finder.m_nodes.size();
        const auto head = finder.m_head;
        const std::array near_closure{NavigationWrite{{11u, 10u}, 0u, 1u}};
        PPR_TEST_ASSERT(not grid.setCell(near_closure[0].m_pos, {1u, 293.0f}));
        applyReleasedNavigationWrites(registry, finder, near_closure, controlled);
        PPR_TEST_ASSERT(finder.m_has_search and finder.m_nodes.size() == node_count and finder.m_head == head);
    };

    // ------------------------------------------------------------------
    // movement
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (interactive_dig_holds_cells_bodies_and_ticks_until_complete_publication) {
        colony::test_fixture::AuthoredFixture authored;

        ColonyDriver driver;
        PPR_TEST_ASSERT(not authored.initialize(driver, {.m_seed = 42u, .m_agent_count = 1u}));
        driver.grid() = sim::ChunkGrid{driver.grid().edge()};
        for (u32 x = 100u; x < 150u; ++x) {
            PPR_TEST_ASSERT(not driver.grid().setCell({x, 40u}, {1u, 293.0f}));
        }

        sim::Entity actor{};
        for (const auto &[entity, agent]: driver.registry().view<Agent>()) {
            (void) agent;
            actor = entity;
        }

        *driver.registry().get<sim::BodyState>(actor) = {110.0f, 43.0f};
        PPR_TEST_ASSERT(not driver.restoreBodies());
        PPR_TEST_ASSERT(not driver.assignControl(actor));

        const auto before = *driver.registry().get<sim::BodyState>(actor);
        const auto terrain_revision = driver.terrainRevision();
        const auto coverage_revision = driver.lastCoverageRevision();
        driver.setPaused(true);
        PPR_TEST_ASSERT(not driver.requestDig({127u, 40u}, 2u, 1u));
        PPR_TEST_ASSERT(not driver.update(TimeSpan{}));
        PPR_TEST_ASSERT(not driver.editPending());
        PPR_TEST_ASSERT(driver.tickCount() == 0u and driver.digTotal() == 2u);
        PPR_TEST_ASSERT(driver.grid().getCell({127u, 40u})->m_element == 0u);
        PPR_TEST_ASSERT(driver.grid().getCell({128u, 40u})->m_element == 0u);
        PPR_TEST_ASSERT(driver.terrainRevision() == terrain_revision + 1u);
        PPR_TEST_ASSERT(driver.lastCoverageRevision() > coverage_revision);
        const auto held = *driver.registry().get<sim::BodyState>(actor);
        PPR_TEST_ASSERT(held.m_x == before.m_x and held.m_y == before.m_y);

        const auto released = driver.releasedBoundary();
        PPR_TEST_ASSERT(released.has_value());
        const auto last_coverage = driver.lastCoverageRevision();
        const auto particle_epoch = driver.particleEpoch();
        PPR_TEST_ASSERT(not driver.requestDig({127u, 40u}, 2u, 1u));
        PPR_TEST_ASSERT(not driver.update(TimeSpan{}));
        PPR_TEST_ASSERT(driver.releasedBoundary() == released);
        PPR_TEST_ASSERT(driver.terrainRevision() == terrain_revision + 1u);
        PPR_TEST_ASSERT(driver.lastCoverageRevision() == last_coverage and driver.particleEpoch() == particle_epoch);
        PPR_TEST_ASSERT(driver.digTotal() == 2u);

        PPR_TEST_ASSERT(not driver.stepOne());
        PPR_TEST_ASSERT(driver.tickCount() == 1u);

        PPR_TEST_ASSERT(not driver.setSpeed(2u));
        driver.setPaused(false);
        const auto period = TimeSpan{std::chrono::seconds{1}} / 60u;
        PPR_TEST_ASSERT(not driver.update(period * 2u));
        PPR_TEST_ASSERT(not driver.update(TimeSpan{}));
        PPR_TEST_ASSERT(driver.tickCount() == 3u);

        PPR_TEST_ASSERT(not driver.shutdown());
    };

    PPR_UNIT_TEST (queued_steps_survive_edit_publication_and_each_complete_one_held_slice) {
        colony::test_fixture::AuthoredFixture authored;

        std::fprintf(stderr, "[step-layout] driver=%zu/%zu\n", sizeof(ColonyDriver), alignof(ColonyDriver));

        ColonyDriver driver;
        PPR_DEFER {
            PPR_TEST_ASSERT(not driver.shutdown());
        };

        PPR_TEST_ASSERT(
            not authored.initialize(driver, {.m_seed = 42u, .m_agent_count = 1u, .m_world_generation = 81u}));
        driver.grid() = sim::ChunkGrid{driver.grid().edge()};
        PPR_TEST_ASSERT(not driver.grid().setCell({127u, 40u}, {1u, 293.0f}));
        PPR_TEST_ASSERT(not driver.restoreBodies());
        PPR_TEST_ASSERT(not driver.requestDig({127u, 40u}, 1u, 1u));

        driver.setPaused(true);
        for (u64 tick = 1u; tick <= 3u; ++tick) {
            PPR_TEST_ASSERT(not driver.stepOne());
            PPR_TEST_ASSERT(not driver.update(TimeSpan{}));
            PPR_TEST_ASSERT(driver.tickCount() == tick and driver.paused());
        }

        PPR_TEST_ASSERT(driver.digTotal() == 1u and driver.grid().getCell({127u, 40u})->m_element == 0u);

        PPR_TEST_ASSERT(not driver.update(TimeSpan{}));
        PPR_TEST_ASSERT(driver.tickCount() == 3u and driver.captureReady());
    };

    PPR_UNIT_TEST (held_dig_owns_its_command_while_the_input_fifo_fills) {
        colony::test_fixture::AuthoredFixture authored;

        ColonyDriver driver;
        PPR_TEST_ASSERT(not authored.initialize(driver, {.m_seed = 42u, .m_agent_count = 1u}));
        driver.grid() = sim::ChunkGrid{driver.grid().edge()};
        for (u32 x = 100u; x <= 102u; ++x) {
            PPR_TEST_ASSERT(not driver.grid().setCell({x, 40u}, {1u, 293.0f}));
        }

        PPR_TEST_ASSERT(not driver.restoreBodies());
        driver.setPaused(true);
        PPR_TEST_ASSERT(not driver.requestDig({100u, 40u}, 1u, 1u));
        PPR_TEST_ASSERT(not driver.update(TimeSpan{}));
        PPR_TEST_ASSERT(driver.digTotal() == 1u and not driver.editPending());
        PPR_TEST_ASSERT(not driver.requestDig({101u, 40u}, 1u, 1u));
        for (u32 request = 0u; request < 255u; ++request) {
            PPR_TEST_ASSERT(not driver.requestDig({102u, 40u}, 1u, 1u));
        }

        PPR_TEST_ASSERT(not driver.update(TimeSpan{}));
        PPR_TEST_ASSERT(driver.digTotal() == 2u and driver.tickCount() == 0u);
        PPR_TEST_ASSERT(driver.grid().getCell({101u, 40u})->m_element == 0u);
        PPR_TEST_ASSERT(driver.grid().getCell({102u, 40u})->m_element == 1u);
        PPR_TEST_ASSERT(not driver.shutdown());
    };

    PPR_UNIT_TEST (moving_interest_materializes_new_terrain_without_edits_and_retires_old_owners) {
        colony::test_fixture::AuthoredFixture authored{false, sim::kWorldEdge};

        ColonyDriver driver;
        PPR_TEST_ASSERT(not authored.initialize(driver, {.m_seed = 42u, .m_agent_count = 1u}));
        driver.grid() = sim::ChunkGrid{driver.grid().edge()};
        for (u32 x = 0u; x < 3072u; ++x) {
            PPR_TEST_ASSERT(not driver.grid().setCell({x, 120u}, {1u, 293.0f}));
        }

        auto &registry = driver.registry();
        sim::Entity actor{};
        for (const auto &[entity, agent]: registry.view<Agent>()) {
            (void) agent;
            actor = entity;
        }
        registry.get<Agent>(actor)->m_speed = 300.0f;
        *registry.get<sim::BodyState>(actor) = {100.0f, 42.0f};
        PPR_TEST_ASSERT(not driver.restoreBodies());
        PPR_TEST_ASSERT(not driver.assignControl(actor));
        driver.grid().clearAllDirty();
        PPR_TEST_ASSERT(driver.chainCount({12u, 0u}) == 0u);
        PPR_TEST_ASSERT(driver.chainCount({2u, 0u}) > 0u);
        PPR_TEST_ASSERT(not driver.setSpeed(2u));
        PPR_TEST_ASSERT(not driver.setPlayerCommand({1, 0}));
        for (u32 tick = 0u; tick < 80u; ++tick) {
            PPR_TEST_ASSERT(not driver.update(TimeSpan{std::chrono::seconds{1}} / 60u));
        }

        PPR_TEST_ASSERT(registry.get<sim::BodyState>(actor)->m_x > 450.0f);
        PPR_TEST_ASSERT(registry.get<sim::BodyState>(actor)->m_y > 41.0f);
        PPR_TEST_ASSERT(driver.chainCount({12u, 0u}) > 0u);
        PPR_TEST_ASSERT(driver.chainCount({2u, 0u}) == 0u);
        PPR_TEST_ASSERT(not driver.shutdown());
    };

    PPR_UNIT_TEST (metric_actor_targets_and_ladders_use_fine_cells_without_scaling_speed_or_body) {
        sim::Registry registry;
        sim::ChunkGrid grid;
        PPR_TEST_ASSERT(not registerColonyComponents(registry));
        PPR_TEST_ASSERT(not spawnAgents(grid, registry, 42u, 1u, nullptr, kFineCellsPerMetre));
        sim::Entity actor{};
        for (const auto &[entity, agent]: registry.view<Agent>()) {
            actor = entity;
            const auto *const pose = registry.get<sim::BodyState>(entity);
            PPR_TEST_ASSERT(std::abs(pose->m_x - (static_cast<float>(agent.m_spawn.m_x) + 0.5f) / 3.0f) < 0.0002f);
            const auto *const body = registry.get<sim::BodyDefinition>(entity);
            PPR_TEST_ASSERT(body->m_half_width == 0.4f and body->m_half_height == 0.9f);
        }

        auto *const pose = registry.get<sim::BodyState>(actor);
        *pose = {10.5f, 20.5f};
        registry.get<Agent>(actor)->m_spawn = {50u, 61u};
        registry.get<Needs>(actor)->m_rest = 10.0f;
        planAgent(grid, registry, std::nullopt, kFineCellsPerMetre);
        PPR_TEST_ASSERT((registry.get<PathReq>(actor)->m_from == sim::GlobalCellPos{31u, 61u}));
        Intent intent{};
        Pathfinder finder;
        PPR_TEST_ASSERT(not agentIntent(grid, registry, finder, actor, intent, kFineCellsPerMetre));
        PPR_TEST_ASSERT(intent.m_velocity_x == kAgentSpeed and intent.m_velocity_y == 0.0f);

        const auto ladder = registry.create();
        registry.emplace<BuildErrand>(
            ladder,
            BuildErrand{
                .m_print = {.m_min = {30u, 60u}, .m_width = 3u, .m_height = 6u, .m_solid = false, .m_ladder = true},
                .m_progress = 18u,
                .m_total = 18u});
        PPR_TEST_ASSERT(not playerIntent(registry, actor, {0, -1}, intent, kFineCellsPerMetre));
        PPR_TEST_ASSERT(intent.m_climbing and intent.m_velocity_y == -kAgentSpeed);

        pose->m_x = 12.0f;
        PPR_TEST_ASSERT(not playerIntent(registry, actor, {1, 1}, intent, kFineCellsPerMetre));
        PPR_TEST_ASSERT(not intent.m_climbing and intent.m_velocity_y == 0.0f and intent.m_velocity_x == kAgentSpeed);
        PPR_TEST_ASSERT(agentIntent(grid, registry, finder, actor, intent, 2u) == std::errc::invalid_argument);
        pose->m_x = std::numeric_limits<float>::quiet_NaN();
        PPR_TEST_ASSERT(playerIntent(registry, actor, {}, intent, kFineCellsPerMetre) == std::errc::invalid_argument);
        PPR_TEST_ASSERT(registry.remove<Plan>(actor));
        planAgent(grid, registry, std::nullopt, kFineCellsPerMetre);
        PPR_TEST_ASSERT(not registry.get<Plan>(actor));
        PPR_TEST_ASSERT(metreToFineCell({10.5, 20.5}, 1u)->m_x == 10u);
        PPR_TEST_ASSERT(metreToFineCell({10.5, 20.5}, 2u).error() == std::errc::invalid_argument);
    };

    PPR_UNIT_TEST (colony_speed_modes_preserve_fractional_ticks) {
        colony::test_fixture::AuthoredFixture authored;
        ColonyDriver driver;
        PPR_TEST_ASSERT(not authored.initialize(driver, {.m_seed = 42u, .m_agent_count = 1u}));
        PPR_TEST_ASSERT(driver.setSpeed(0u) == std::errc::invalid_argument);
        PPR_TEST_ASSERT(driver.setSpeed(4u) == std::errc::invalid_argument);
        PPR_TEST_ASSERT(driver.speed() == 2u);
        driver.setPaused(false);

        const auto period = TimeSpan{std::chrono::seconds{1}} / 60u;
        u64 expected{};
        for (const auto mode: {1u, 2u, 3u}) {
            PPR_TEST_ASSERT(not driver.setSpeed(mode));
            const auto delay = driver.nextTickDelay();
            PPR_TEST_ASSERT(delay * mode >= 2 * period and (delay - TimeSpan{1}) * mode < 2 * period);

            for (u32 frame = 0u; frame < 60u; ++frame) {
                PPR_TEST_ASSERT(not driver.update(period));
            }

            expected += 30u * mode;
            PPR_TEST_ASSERT(driver.tickCount() == expected);
        }

        // The first update leaves one clock unit outstanding. A slow
        // frame then earns eight more ticks, only five serviced at once.
        PPR_TEST_ASSERT(not driver.setSpeed(2u));
        PPR_TEST_ASSERT(not driver.update(period - TimeSpan{2}));
        PPR_TEST_ASSERT(driver.tickCount() == expected);

        PPR_TEST_ASSERT(not driver.setSpeed(2u, TimeSpan{1}));
        PPR_TEST_ASSERT(not driver.update(period * 8));
        PPR_TEST_ASSERT(driver.tickCount() == expected + 5u);

        PPR_TEST_ASSERT(not driver.setSpeed(1u));
        PPR_TEST_ASSERT(not driver.update(TimeSpan{2}));
        PPR_TEST_ASSERT(driver.tickCount() == expected + 9u);

        ColonyDriver reference;
        PPR_TEST_ASSERT(not authored.initialize(reference, {.m_seed = 42u, .m_agent_count = 1u}));
        PPR_TEST_ASSERT(not reference.setSpeed(2u));
        reference.setPaused(false);
        for (u64 tick = 0u; tick < expected + 9u; ++tick) {
            PPR_TEST_ASSERT(not reference.update(period));
        }

        PPR_TEST_ASSERT(driver.tickCount() == reference.tickCount());
        for (const auto &[entity, body]: driver.registry().view<sim::BodyState>()) {
            const auto *const other = reference.registry().get<sim::BodyState>(entity);
            PPR_TEST_ASSERT(other != nullptr);
            PPR_TEST_ASSERT(body.m_x == other->m_x and body.m_y == other->m_y);
            PPR_TEST_ASSERT(body.m_velocity_x == other->m_velocity_x and body.m_velocity_y == other->m_velocity_y);
        }

        PPR_TEST_ASSERT(not reference.shutdown());
        PPR_TEST_ASSERT(not driver.shutdown());
    };

    PPR_UNIT_TEST (colony_rate_change_neither_duplicates_nor_drops_a_tick) {
        colony::test_fixture::AuthoredFixture authored;
        ColonyDriver driver;
        PPR_TEST_ASSERT(not authored.initialize(driver, {.m_seed = 42u, .m_agent_count = 1u}));
        driver.setPaused(false);

        const auto period = TimeSpan{std::chrono::seconds{1}} / 60;
        const auto start = driver.tickCount();

        // Every interval is charged once, at the rate that was selected while it
        // elapsed: a speed change neither repeats an interval nor loses one, so
        // the committed ticks follow exactly the requested time.
        PPR_TEST_ASSERT(not driver.update(period));
        PPR_TEST_ASSERT(driver.tickCount() == start + 1u);

        PPR_TEST_ASSERT(not driver.setSpeed(1u, period));
        PPR_TEST_ASSERT(not driver.update({}));
        PPR_TEST_ASSERT(driver.tickCount() == start + 2u);

        PPR_TEST_ASSERT(not driver.update(period));
        PPR_TEST_ASSERT(driver.tickCount() == start + 2u);

        PPR_TEST_ASSERT(not driver.setSpeed(3u, period));
        PPR_TEST_ASSERT(not driver.update({}));
        PPR_TEST_ASSERT(driver.tickCount() == start + 3u);

        PPR_TEST_ASSERT(not driver.update(period * 2));
        PPR_TEST_ASSERT(driver.tickCount() == start + 6u);
        PPR_TEST_ASSERT(driver.deferredTicks() == 0.0 and not driver.rateLimited());

        PPR_TEST_ASSERT(not driver.shutdown());
    };

    PPR_UNIT_TEST (overload_preserves_two_batches_and_resumes_without_catch_up) {
        colony::test_fixture::AuthoredFixture authored;
        ColonyDriver driver;
        PPR_TEST_ASSERT(not authored.initialize(driver, {.m_seed = 42u, .m_agent_count = 1u}));
        driver.setPaused(false);

        const auto period = TimeSpan{std::chrono::seconds{1}} / 60;
        PPR_TEST_ASSERT(not driver.setSpeed(3u));
        PPR_TEST_ASSERT(not driver.update(period * 60));
        PPR_TEST_ASSERT(driver.tickCount() == 5u);
        PPR_TEST_ASSERT(driver.rateLimited() and driver.deferredTicks() == 5.0);
        PPR_TEST_ASSERT(driver.nextTickDelay() == TimeSpan{});

        PPR_TEST_ASSERT(not driver.setSpeed(1u));
        PPR_TEST_ASSERT(not driver.update({}));
        PPR_TEST_ASSERT(driver.tickCount() == 10u);
        PPR_TEST_ASSERT(not driver.rateLimited() and driver.deferredTicks() == 0.0);

        PPR_TEST_ASSERT(not driver.update({}));
        PPR_TEST_ASSERT(driver.tickCount() == 10u);
        PPR_TEST_ASSERT(not driver.update(period * 2));
        PPR_TEST_ASSERT(driver.tickCount() == 11u);

        PPR_TEST_ASSERT(not driver.setSpeed(3u, period * 100));
        PPR_TEST_ASSERT(driver.rateLimited() and driver.deferredTicks() == 10.0);
        PPR_TEST_ASSERT(not driver.setSpeed(2u, period));
        PPR_TEST_ASSERT(driver.deferredTicks() == 10.0);

        PPR_TEST_ASSERT(not driver.shutdown());
    };

    PPR_UNIT_TEST (fixed_tick_control_bypasses_planning_and_clears_held_commands) {
        colony::test_fixture::AuthoredFixture authored;

        ColonyDriver driver;
        PPR_TEST_ASSERT(not authored.initialize(driver, {.m_seed = 42u, .m_agent_count = 1u}));
        driver.grid() = sim::ChunkGrid{driver.grid().edge()};
        auto &registry = driver.registry();
        (void) addFixtureActor(registry);
        PPR_TEST_ASSERT(not driver.assignControl(std::nullopt));

        Array<sim::Entity> actors;
        for (const auto &[entity, agent]: registry.view<Agent>()) {
            (void) agent;
            actors.push_back(entity);
            *registry.get<sim::BodyState>(entity) = {50.5f + static_cast<float>(actors.size()) * 10.0f, 50.5f};
            registry.get<Agent>(entity)->m_spawn = {240u, 150u};
        }

        PPR_TEST_ASSERT(actors.size() == 2u);
        PPR_TEST_ASSERT(not driver.restoreBodies());
        PPR_TEST_ASSERT(not driver.assignControl(actors[0u]));
        PPR_TEST_ASSERT(driver.controlledEntity() == actors[0u]);

        const auto tick = TimeSpan{std::chrono::seconds{1}} / 60u;
        const auto controlled = actors[0u];
        PPR_TEST_ASSERT(not driver.setPlayerCommand({1, 0}));
        PPR_TEST_ASSERT(not driver.update(tick));
        PPR_TEST_ASSERT(registry.get<sim::BodyState>(controlled)->m_velocity_x > 0.0f);
        PPR_TEST_ASSERT(not registry.get<Plan>(controlled) and not registry.get<PathReq>(controlled));
        PPR_TEST_ASSERT(registry.get<Plan>(actors[1u]) != nullptr);
        for (u32 slice = 0u; slice < 20u; ++slice) {
            PPR_TEST_ASSERT(not driver.update(tick));
        }
        const auto *const path = registry.get<PathComp>(actors[1u]);
        PPR_TEST_ASSERT(path != nullptr and path->m_count > 0u and path->m_cursor > 0u);
        PPR_TEST_ASSERT(registry.get<sim::BodyState>(actors[1u])->m_velocity_x > 0.0f);

        const auto falling = registry.get<sim::BodyState>(controlled)->m_velocity_y;
        PPR_TEST_ASSERT(not driver.setPlayerCommand({-1, 0}));
        PPR_TEST_ASSERT(not driver.update(tick));
        PPR_TEST_ASSERT(registry.get<sim::BodyState>(controlled)->m_velocity_x < 0.0f);
        PPR_TEST_ASSERT(registry.get<sim::BodyState>(controlled)->m_velocity_y < falling);
        PPR_TEST_ASSERT(driver.setPlayerCommand({2, 0}) == std::errc::invalid_argument);
        PPR_TEST_ASSERT(driver.assignControl(registry.create()) == std::errc::invalid_argument);
        PPR_TEST_ASSERT(driver.controlledEntity() == controlled);

        driver.setPaused(true);
        PPR_TEST_ASSERT(not driver.setPlayerCommand({1, 0}));
        PPR_TEST_ASSERT(not driver.stepOne());
        PPR_TEST_ASSERT(registry.get<sim::BodyState>(controlled)->m_velocity_x == 0.0f);
        driver.setPaused(false);

        const auto ladder = registry.create();
        registry.emplace<BuildErrand>(
            ladder,
            BuildErrand{
                .m_print =
                    {.m_min = {120u, 120u}, .m_width = 180u, .m_height = 90u, .m_solid = false, .m_ladder = true},
                .m_progress = 16200u,
                .m_total = 16200u});
        PPR_TEST_ASSERT(not driver.setPlayerCommand({0, -1}));
        PPR_TEST_ASSERT(not driver.update(tick));
        PPR_TEST_ASSERT(registry.get<sim::BodyState>(controlled)->m_velocity_y == -kAgentSpeed);

        driver.clearPlayerCommand();
        PPR_TEST_ASSERT(not driver.update(tick));
        PPR_TEST_ASSERT(registry.get<sim::BodyState>(controlled)->m_velocity_y == 0.0f);
        PPR_TEST_ASSERT(registry.remove<BuildErrand>(ladder));
        PPR_TEST_ASSERT(not driver.update(tick));
        PPR_TEST_ASSERT(registry.get<sim::BodyState>(controlled)->m_velocity_y < 0.0f);

        PPR_TEST_ASSERT(not driver.setPlayerCommand({1, 0}));
        PPR_TEST_ASSERT(not driver.restoreBodies());
        PPR_TEST_ASSERT(not driver.update(tick));
        PPR_TEST_ASSERT(registry.get<sim::BodyState>(controlled)->m_velocity_x == 0.0f);
        PPR_TEST_ASSERT(not driver.setPlayerCommand({-1, 0}));
        PPR_TEST_ASSERT(not driver.assignControl(actors[1u]));
        PPR_TEST_ASSERT(not driver.update(tick));
        PPR_TEST_ASSERT(registry.get<sim::BodyState>(actors[1u])->m_velocity_x == 0.0f);
        PPR_TEST_ASSERT(not driver.assignControl(std::nullopt));
        PPR_TEST_ASSERT(driver.setPlayerCommand({1, 0}) == std::errc::operation_not_permitted);
        PPR_TEST_ASSERT(not driver.shutdown());
        PPR_TEST_ASSERT(not driver.controlledEntity());
    };

    PPR_UNIT_TEST (unplanned_actor_is_idle_but_missing_required_state_fails) {
        sim::Registry registry;
        sim::ChunkGrid grid;
        Pathfinder finder;
        PPR_TEST_ASSERT(not registerColonyComponents(registry));
        const auto entity = registry.create();
        registry.emplace<Agent>(entity, Agent{});
        registry.emplace<Needs>(entity, Needs{});
        registry.emplace<sim::BodyState>(entity, sim::BodyState{});
        Intent intent{1.0f, 2.0f, true};
        PPR_TEST_ASSERT(not agentIntent(grid, registry, finder, entity, intent));
        PPR_TEST_ASSERT(intent.m_velocity_x == 0.0f and intent.m_velocity_y == 0.0f and not intent.m_climbing);
        PPR_TEST_ASSERT(registry.remove<Needs>(entity));
        PPR_TEST_ASSERT(agentIntent(grid, registry, finder, entity, intent) == std::errc::invalid_argument);
        registry.emplace<Needs>(entity, Needs{});
        PPR_TEST_ASSERT(registry.remove<sim::BodyState>(entity));
        PPR_TEST_ASSERT(agentIntent(grid, registry, finder, entity, intent) == std::errc::invalid_argument);
    };

    PPR_UNIT_TEST (movement_preserves_falling_momentum_and_restores_ladder_gravity) {
        colony::test_fixture::AuthoredFixture authored;

        ColonyDriver driver;
        PPR_TEST_ASSERT(not authored.initialize(driver, {.m_seed = 42u, .m_agent_count = 1u}));
        driver.grid() = sim::ChunkGrid{driver.grid().edge()};
        auto &registry = driver.registry();
        (void) addFixtureActor(registry);
        PPR_TEST_ASSERT(not driver.assignControl(std::nullopt));

        Array<sim::Entity> actors;
        for (const auto &[entity, agent]: registry.view<Agent>()) {
            (void) agent;
            actors.push_back(entity);
        }

        PPR_TEST_ASSERT(actors.size() == 2u);

        for (u32 index = 0u; index < actors.size(); ++index) {
            const auto entity = actors[index];
            registry.get<Agent>(entity)->m_spawn = {240u, 150u};
            registry.get<Needs>(entity)->m_rest = 10.0f;
            *registry.get<sim::BodyState>(entity) = {
                50.0f + static_cast<float>(index) * 10.0f, 50.0f, 0.0f, 0.0f, -2.0f, 0.0f};
            Plan plan{.m_goal = EGoal::seek, .m_site = {240u, 150u}};
            plan.m_actions[0u] = {.m_target = {240u, 150u}};
            plan.m_action_count = 1u;
            registry.emplace<Plan>(entity, plan);
        }

        PPR_TEST_ASSERT(not driver.restoreBodies());
        driver.setPaused(true);

        PPR_TEST_ASSERT(not driver.stepOne());
        const auto entity = actors[0u];
        auto pose = *registry.get<sim::BodyState>(entity);
        PPR_TEST_ASSERT(pose.m_velocity_x > 0.0f and pose.m_velocity_y < -2.0f);
        registry.get<Plan>(entity)->m_actions[0u].m_target = {60u, 150u};
        PPR_TEST_ASSERT(not driver.stepOne());
        const auto reversed = *registry.get<sim::BodyState>(entity);
        PPR_TEST_ASSERT(reversed.m_velocity_x < 0.0f and reversed.m_velocity_y < pose.m_velocity_y);

        const auto ladder = registry.create();
        registry.emplace<BuildErrand>(
            ladder,
            BuildErrand{
                .m_print = {.m_min = {120u, 120u}, .m_width = 90u, .m_height = 90u, .m_solid = false, .m_ladder = true},
                .m_progress = 8100u,
                .m_total = 8100u});
        PPR_TEST_ASSERT(not driver.stepOne());
        const float climbing_speed = registry.get<sim::BodyState>(entity)->m_velocity_y;
        PPR_TEST_ASSERT(climbing_speed == registry.get<Agent>(entity)->m_speed);
        PPR_TEST_ASSERT(registry.remove<BuildErrand>(ladder));
        PPR_TEST_ASSERT(not driver.stepOne());
        PPR_TEST_ASSERT(registry.get<sim::BodyState>(entity)->m_velocity_y < climbing_speed);

        const auto other_published = *registry.get<sim::BodyState>(actors[1u]);
        PPR_TEST_ASSERT(other_published.m_velocity_x > 0.0f);
        registry.get<Plan>(actors[1u])->m_actions[0u].m_target = {60u, 150u};
        const u64 tick = driver.tickCount();

        PPR_TEST_ASSERT(registry.remove<Needs>(entity));
        PPR_TEST_ASSERT(driver.stepOne() == std::errc::invalid_argument);
        PPR_TEST_ASSERT(driver.tickCount() == tick);
        PPR_TEST_ASSERT(std::string_view{driver.stepStage()} == "movestep");

        // The already-running movement batch may issue partial Scene commands,
        // but its error prevents both Scene.step and the Registry mirror. Only
        // the published six-float state is unchanged; no Scene rollback is claimed.
        PPR_TEST_ASSERT(
            std::bit_cast<std::array<u32, 6u>>(*registry.get<sim::BodyState>(actors[1u])) ==
            std::bit_cast<std::array<u32, 6u>>(other_published));

        PPR_TEST_ASSERT(not driver.shutdown());
    };

    PPR_UNIT_TEST (restoration_releases_previous_terrain_chains) {
        colony::test_fixture::AuthoredFixture authored;

        ColonyDriver driver;
        PPR_TEST_ASSERT(not authored.initialize(driver, {.m_seed = 42u, .m_agent_count = 1u}));
        driver.grid() = sim::ChunkGrid{driver.grid().edge()};
        for (u32 x = 120u; x < 210u; ++x) {
            PPR_TEST_ASSERT(not driver.grid().setCell({x, 120u}, {1u, 293.0f}));
        }

        auto &registry = driver.registry();
        sim::Entity actor{};
        for (const auto &[entity, agent]: registry.view<Agent>()) {
            (void) agent;
            actor = entity;
        }
        registry.get<Agent>(actor)->m_speed = 0.0f;
        *registry.get<sim::BodyState>(actor) = {50.0f, 43.0f};
        PPR_TEST_ASSERT(not driver.restoreBodies());
        driver.setPaused(true);
        for (u32 tick = 0u; tick < 60u; ++tick) {
            PPR_TEST_ASSERT(not driver.stepOne());
        }

        PPR_TEST_ASSERT(registry.get<sim::BodyState>(actor)->m_y > 41.0f);

        driver.grid() = sim::ChunkGrid{driver.grid().edge()};
        PPR_TEST_ASSERT(not driver.restoreBodies());
        for (u32 tick = 0u; tick < 60u; ++tick) {
            PPR_TEST_ASSERT(not driver.stepOne());
        }

        PPR_TEST_ASSERT(registry.get<sim::BodyState>(actor)->m_y < 40.0f);
        PPR_TEST_ASSERT(not driver.shutdown());
    };

    // ------------------------------------------------------------------
    // paused edit wake witnesses at the authored metric
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (paused_dig_wakes_only_nearby_sleeping_bodies_and_vacuum_is_a_noop) {
        colony::test_fixture::AuthoredFixture authored;
        ColonyDriver driver;
        PPR_TEST_ASSERT(not authored.initialize(driver));
        PPR_DEFER {
            PPR_TEST_ASSERT(not driver.shutdown());
        };

        driver.grid() = sim::ChunkGrid{driver.grid().edge()};
        auto &registry = driver.registry();
        const auto inside = *driver.controlledEntity();
        const auto outside = addFixtureActor(registry);
        *registry.get<sim::BodyState>(inside) = {35.0f, 35.0f};
        *registry.get<sim::BodyState>(outside) = {200.0f, 35.0f};
        for (const auto entity: {inside, outside}) {
            auto *const definition = registry.get<sim::BodyDefinition>(entity);
            definition->m_enable_sleep = true;
            definition->m_is_awake = false;
        }

        for (u32 y = 100u; y < 104u; ++y) {
            for (u32 x = 100u; x < 104u; ++x) {
                PPR_TEST_ASSERT(not driver.grid().setCell({x, y}, {1u, 293.0f}));
            }
        }

        registry.emplace<Plan>(inside, Plan{});
        registry.emplace<PathReq>(inside, PathReq{inside, {105u, 105u}, {110u, 105u}, kPathCapsWalk});
        registry.emplace<PathComp>(inside, PathComp{});
        const auto errand = registry.create();
        registry.emplace<BuildErrand>(errand, BuildErrand{Footprint{{300u, 300u}, 3u, 3u, 1u}, 9u, 9u});

        driver.setPaused(true);
        const auto sleeping = [&]() {
            PPR_TEST_ASSERT(not driver.restoreBodies());

            const auto snapshot = driver.snapshotWithBodies();
            PPR_TEST_ASSERT(snapshot.m_bodies.m_records.size() == 2u);

            for (const auto &record: snapshot.m_bodies.m_records) {
                PPR_TEST_ASSERT(not record.m_awake);
            }
        };

        sleeping();

        const auto inside_before = *registry.get<sim::BodyState>(inside);
        const auto outside_before = *registry.get<sim::BodyState>(outside);
        const auto before = driver.snapshotWithBodies();
        const auto tick = driver.tickCount();
        const auto elapsed = driver.simMs();

        PPR_TEST_ASSERT(not driver.requestDig({100u, 100u}, 4u, 4u));
        PPR_TEST_ASSERT(not driver.update(std::chrono::milliseconds{17}));
        PPR_TEST_ASSERT(driver.digTotal() == 16u and driver.tickCount() == tick and driver.simMs() == elapsed);
        PPR_TEST_ASSERT(driver.lastEditChunks().size() == 1u and driver.lastEditChunks()[0] == sim::ChunkPos{0u, 0u});

        const auto changed = driver.snapshotWithBodies();
        PPR_TEST_ASSERT(changed.m_ecs == before.m_ecs);

        for (const auto &record: changed.m_bodies.m_records) {
            PPR_TEST_ASSERT(record.m_entity == inside ? record.m_awake : not record.m_awake);
        }

        PPR_TEST_ASSERT(
            std::bit_cast<std::array<u32, 6u>>(*registry.get<sim::BodyState>(inside)) ==
            std::bit_cast<std::array<u32, 6u>>(inside_before));
        PPR_TEST_ASSERT(
            std::bit_cast<std::array<u32, 6u>>(*registry.get<sim::BodyState>(outside)) ==
            std::bit_cast<std::array<u32, 6u>>(outside_before));

        sleeping();

        const u32 dug_before_noop = driver.digTotal();
        const Array<sim::ChunkPos> touched_before(driver.lastEditChunks().begin(), driver.lastEditChunks().end());
        PPR_TEST_ASSERT(not driver.requestDig({100u, 100u}, 4u, 4u));
        PPR_TEST_ASSERT(not driver.update(std::chrono::milliseconds{17}));
        PPR_TEST_ASSERT(
            driver.digTotal() == dug_before_noop and driver.tickCount() == tick and driver.simMs() == elapsed);
        PPR_TEST_ASSERT(std::ranges::equal(driver.lastEditChunks(), touched_before));

        const auto unchanged = driver.snapshotWithBodies();
        PPR_TEST_ASSERT(unchanged.m_ecs == before.m_ecs);

        for (const auto &record: unchanged.m_bodies.m_records) {
            PPR_TEST_ASSERT(not record.m_awake);
        }

        PPR_TEST_ASSERT(
            std::bit_cast<std::array<u32, 6u>>(*registry.get<sim::BodyState>(inside)) ==
            std::bit_cast<std::array<u32, 6u>>(inside_before));
        PPR_TEST_ASSERT(
            std::bit_cast<std::array<u32, 6u>>(*registry.get<sim::BodyState>(outside)) ==
            std::bit_cast<std::array<u32, 6u>>(outside_before));
    };
}

namespace pP::game::tests {
    const UnitTest movement = UnitTest::Named("movement") / [](UnitTest::IRun &_) -> void {
        _.recurse(
            {detail::movement::far_navigation_write_preserves_active_search,
                detail::movement::near_navigation_closure_resets_active_search_and_reuses_visited_storage,
                detail::movement::opening_a_rejected_probe_restarts_pending_search,
                detail::movement::any_opening_requeues_partial_and_blocked_routes_but_retains_complete_routes,
                detail::movement::blocked_next_waypoint_reroutes_from_current_cell_and_can_use_ladder,
                detail::movement::released_goal_closure_leaves_controlled_actor_untouched,
                detail::movement::held_dig_owns_its_command_while_the_input_fifo_fills,
                detail::movement::interactive_dig_holds_cells_bodies_and_ticks_until_complete_publication,
                detail::movement::queued_steps_survive_edit_publication_and_each_complete_one_held_slice,
                detail::movement::moving_interest_materializes_new_terrain_without_edits_and_retires_old_owners,
                detail::movement::metric_actor_targets_and_ladders_use_fine_cells_without_scaling_speed_or_body,
                detail::movement::frontier_landing_copper_shaft_reaches_a_floor_gallery,
                detail::movement::colony_speed_modes_preserve_fractional_ticks,
                detail::movement::colony_rate_change_neither_duplicates_nor_drops_a_tick,
                detail::movement::overload_preserves_two_batches_and_resumes_without_catch_up,
                detail::movement::fixed_tick_control_bypasses_planning_and_clears_held_commands,
                detail::movement::unplanned_actor_is_idle_but_missing_required_state_fails,
                detail::movement::movement_preserves_falling_momentum_and_restores_ladder_gravity,
                detail::movement::restoration_releases_previous_terrain_chains,
                detail::movement::paused_dig_wakes_only_nearby_sleeping_bodies_and_vacuum_is_a_noop});
    };

    const UnitTest &gameMovementTests() noexcept {
        return movement;
    }
}
