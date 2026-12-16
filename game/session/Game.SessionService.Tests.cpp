module;
#include "pP/Macros.h"
#include "pP/UnitTest.h"
#include <cstdio>

module game.tests;

import game.application;
import game.display_exercise;
import game.colony.agents;
import game.colony.buildings;
import game.colony.driver;
import game.colony.matter;
import game.colony.metric;
import game.colony.panel;
import game.colony.pathfinding;
import game.colony.tools;
import game.ui;
import engine.app;
import engine.core;
import engine.math;
import engine.sim;
import engine.asset;
import engine.image;
import game.colony.content;
import game.colony.worldgen;
import std;

#include "../colony/Colony.AuthoredFixture.Tests.h"

namespace pP::game::tests::detail {
    // ------------------------------------------------------------------
    // Terrain automation without a window or renderer
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (terrain_toolbar_waits_for_presentation_and_scopes_failures_to_one_action) {
        TerrainExercise exercise;
        const colony::ColonyUiState state{};
        const ui::ChromeBounds chrome{};
        TerrainExercise::Inputs inputs{.m_map = {}, .m_ui_state = state, .m_ui_chrome = chrome};
        exercise.startToolbar();
        exercise.uiFrame().m_frame = 1u;
        exercise.advance(inputs);

        DisplayExerciseObservation loading{};
        exercise.observe(inputs, loading);
        PPR_TEST_ASSERT(not loading.m_action_error and not loading.m_terrain_toolbar_complete);

        inputs.m_world_frame_presented = true;
        inputs.m_presented_world = {1u, 2u, 3u};
        ++exercise.uiFrame().m_frame;
        exercise.advance(inputs);

        DisplayExerciseObservation missing{};
        exercise.observe(inputs, missing);
        PPR_TEST_ASSERT(missing.m_action_error == std::errc::state_not_recoverable);
        PPR_TEST_ASSERT(missing.m_action_message == "toolbar item absent");

        exercise.reset(inputs);
        DisplayExerciseObservation next{};
        next.m_action_error = std::make_error_code(std::errc::permission_denied);
        exercise.observe(inputs, next);
        PPR_TEST_ASSERT(next.m_action_error == std::errc::permission_denied and next.m_action_message.empty());
    };

    // ------------------------------------------------------------------
    // live session pacing
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (presentation_tracks_identity_and_rejects_stale_samples) {
        GamePresentation presentation;
        WorldBoundary boundary{1u, 2u, 3u, EWorldBoundaryPhase::released};
        const TimePoint start{};
        constexpr auto delay = std::chrono::milliseconds{10};

        std::array<colony::AgentSummary, 1> agents{};
        agents[0].m_key = 12u;
        agents[0].m_x = 1.0f;
        GridParticleGpuView particles{};
        particles.m_joint_tick = 3u;
        presentation.sample(boundary, 3u, 1u, start, delay, agents);
        presentation.apply(particles);
        PPR_TEST_ASSERT(particles.m_interpolation == 1.0f);

        ++boundary.m_released_sequence;
        agents[0].m_x = 5.0f;
        particles.m_joint_tick = 4u;
        presentation.sample(boundary, 4u, 1u, start + 2 * delay, delay, agents);
        presentation.apply(particles);
        PPR_TEST_ASSERT(particles.m_previous_tick == 3u and particles.m_interpolation == 0.5f);
        PPR_TEST_ASSERT(presentation.pose(12u, 5.0f, 0.0f).m_x == 3.0f);
        PPR_TEST_ASSERT(presentation.pose(13u, 5.0f, 0.0f).m_x == 5.0f);

        RenderFrameResult result{};
        result.m_reservation_epoch = 2u;
        result.m_presented = true;
        result.m_scene_source = EFrameSceneSource::released_ab;
        result.m_world_boundary = boundary;
        presentation.settle(result, 3u);
        PPR_TEST_ASSERT(presentation.pose(12u, 5.0f, 0.0f).m_x == 3.0f);

        presentation.settle(result, 2u);
        PPR_TEST_ASSERT(presentation.pose(12u, 5.0f, 0.0f).m_x == 5.0f);

        presentation.sample(boundary, 4u, 1u, start + 3 * delay, delay, agents);
        presentation.apply(particles);
        PPR_TEST_ASSERT(particles.m_interpolation == 1.0f);

        ++boundary.m_released_sequence;
        particles.m_joint_tick = 5u;
        presentation.sample(boundary, 5u, 2u, start + 4 * delay, delay, agents);
        presentation.apply(particles);
        PPR_TEST_ASSERT(particles.m_interpolation == 1.0f);
    };

    PPR_UNIT_TEST (scene_handoff_expires_without_credit_and_redraws_only_the_same_release) {
        GamePresentation presentation;
        const WorldBoundary boundary{1u, 2u, 3u, EWorldBoundaryPhase::released};
        GridStagedFrame grid{};
        Camera camera{};
        CameraModel model{};
        const Viewport viewport{PixelRect{int2{0, 0}, int2{800, 600}}, ViewportLayout{}};
        const auto dt = std::chrono::milliseconds{16};
        camera.updateModel(dt, model, viewport);

        presentation.publish(boundary, 10u);
        PPR_TEST_ASSERT(presentation.offerTurn(10u, false));
        PPR_TEST_ASSERT(not presentation.offerTurn(11u, true));
        PPR_TEST_ASSERT(not presentation.stageOverlap(11u, boundary, grid, false, camera));
        PPR_TEST_ASSERT(presentation.offerTurn(12u, true));
        PPR_TEST_ASSERT(not presentation.offerTurn(14u, true));
        camera.updateModel(dt, model, viewport);
        PPR_TEST_ASSERT(presentation.stageOverlap(14u, boundary, grid, false, camera));
        PPR_TEST_ASSERT(std::holds_alternative<PictureReadOnly>(std::get<WorldOffer>(grid.m_offer).m_access));

        grid.resetForReuse();
        presentation.publish(boundary, 20u);
        PPR_TEST_ASSERT(not presentation.stageOverlap(20u, boundary, grid, false, camera));
        PPR_TEST_ASSERT(presentation.offerTurn(21u, true));
        model.m_origin.y += 1.0f;
        camera.updateModel(dt, model, viewport);
        PPR_TEST_ASSERT(presentation.stageOverlap(21u, boundary, grid, false, camera));
        PPR_TEST_ASSERT(liveInput(grid.m_offer) and liveInput(grid.m_offer)->m_boundary == boundary);
        PPR_TEST_ASSERT(grid.m_retain_content and grid.m_particle_presentation == EParticlePresentation::held);
        PPR_TEST_ASSERT(not grid.m_gpu_particles and grid.uploads().empty());
        PPR_TEST_ASSERT(not presentation.offerTurn(22u, true));

        grid.resetForReuse();
        presentation.publish(boundary, 30u);
        PPR_TEST_ASSERT(not presentation.stageOverlap(30u, boundary, grid, false, camera));
        PPR_TEST_ASSERT(presentation.offerTurn(31u, true));
        auto successor = boundary;
        ++successor.m_released_sequence;
        PPR_TEST_ASSERT(not presentation.stageOverlap(31u, successor, grid, false, camera));

        presentation.publish(boundary, 40u);
        PPR_TEST_ASSERT(not presentation.stageOverlap(40u, boundary, grid, false, camera));
        PPR_TEST_ASSERT(presentation.offerTurn(41u, true));
        PPR_TEST_ASSERT(not presentation.stageOverlap(41u, boundary, grid, true, camera));

        presentation.publish(boundary, 50u);
        PPR_TEST_ASSERT(not presentation.stageOverlap(50u, boundary, grid, false, camera));
        RenderFrameResult dropped{};
        dropped.m_reservation_epoch = 1u;
        dropped.m_frame_id = 50u;
        dropped.m_dropped = true;
        presentation.settle(dropped, 1u);
        PPR_TEST_ASSERT(not presentation.stageOverlap(51u, boundary, grid, false, camera));

        presentation.publish(boundary, 60u);
        presentation.resetSamples();
        PPR_TEST_ASSERT(not presentation.offerTurn(60u, false));
    };

    PPR_UNIT_TEST (presentation_counts_returns_independently_of_updates_and_drops) {
        GameTelemetry telemetry;
        auto &widget = telemetry.widget();
        widget.setFrameBudget(10.0f);
        RenderFrameResult result{};
        result.m_frame_id = 1u;
        result.m_presented = true;
        result.m_world_boundary = WorldBoundary{1u, 2u, 3u, EWorldBoundaryPhase::released};
        result.m_scene_source = EFrameSceneSource::live_ab;
        telemetry.observe(result);
        PPR_TEST_ASSERT(widget.sampleCount() == 0u);

        result.m_frame_id = 2u;
        result.m_dropped = true;
        result.m_present_return += std::chrono::milliseconds{5};
        telemetry.observe(result);
        PPR_TEST_ASSERT(widget.sampleCount() == 0u);

        result.m_frame_id = 3u;
        result.m_dropped = false;
        result.m_scene_source = EFrameSceneSource::retained_c;
        result.m_present_return += std::chrono::milliseconds{15};
        telemetry.observe(result);
        PPR_TEST_ASSERT(widget.sampleCount() == 1u and widget.framesPerSecond() == 50.0f);
        PPR_TEST_ASSERT(widget.frameStatistics().m_over_budget == 1u);
        widget.setFrameBudget(25.0f);
        PPR_TEST_ASSERT(widget.frameStatistics().m_over_budget == 0u);

        result.m_frame_id = 4u;
        result.m_world_boundary = WorldBoundary{1u, 2u, 6u, EWorldBoundaryPhase::released};
        result.m_scene_source = EFrameSceneSource::released_ab;
        result.m_present_return += std::chrono::milliseconds{980};
        telemetry.observe(result);
        const auto &stats = telemetry.presentation();
        PPR_TEST_ASSERT(stats.m_frames == 3u and stats.m_average_ms == 500.0f);
        PPR_TEST_ASSERT(stats.m_world_hz == 1.0f);
        PPR_TEST_ASSERT(stats.m_drop_hz == 1.0f and stats.m_redraw_hz == 1.0f and stats.m_repeat_hz == 1.0f);
    };

    // ------------------------------------------------------------------
    // Runtime startup and terminal collection
    // ------------------------------------------------------------------

    colony::MatterRuntime &startInlineRuntime(GameSession &session, const bool cancel) {
        // An inline drain uses the same completion protocol without a device.
        colony::MatterRuntime *owner{};
        PPR_TEST_ASSERT(not session.startRuntime([&](colony::MatterRuntime &runtime) {
            owner = &runtime;
            auto request = runtime.beginDrain();
            PPR_TEST_ASSERT(request.has_value());
            if (cancel) {
                PPR_TEST_ASSERT(not runtime.cancel(*request));
            }
            return request;
        }));
        PPR_TEST_ASSERT(owner);
        return *owner;
    }

    colony::MatterRuntime &readyInlineRuntime(GameSession &session) {
        auto &runtime = startInlineRuntime(session, false);
        const auto ready = session.advanceRuntime();
        PPR_TEST_ASSERT(ready and *ready and not session.runtimePending());
        return runtime;
    }

    PPR_UNIT_TEST (session_startup_collects_once_and_leaves_later_requests_to_their_owner) {
        GameSession session;
        const auto reject = [](colony::MatterRuntime &) -> Expected<colony::MatterRequest> {
            return std::unexpected{std::make_error_code(std::errc::not_connected)};
        };
        PPR_TEST_ASSERT(session.startRuntime(reject) == std::errc::not_connected);

        for (const bool cancel: {true, false}) {
            auto &runtime = startInlineRuntime(session, cancel);
            PPR_TEST_ASSERT(session.startRuntime(reject) == std::errc::device_or_resource_busy);

            const auto initialized = session.advanceRuntime();
            PPR_TEST_ASSERT(not session.runtimePending());
            if (cancel) {
                PPR_TEST_ASSERT(not initialized and initialized.error() == std::errc::operation_canceled);
                continue;
            }
            PPR_TEST_ASSERT(initialized and *initialized);

            const auto later = runtime.beginDrain();
            PPR_TEST_ASSERT(later.has_value());
            const auto ready = session.advanceRuntime();
            PPR_TEST_ASSERT(ready and *ready and runtime.requestPending());
            const auto completion = runtime.advance(*later);
            PPR_TEST_ASSERT(completion and *completion and (**completion).m_execution.m_ran);
        }
    };

    PPR_UNIT_TEST (session_shutdown_requires_execution_of_the_outstanding_request) {
        for (const bool cancel: {false, true}) {
            GameSession session;
            startInlineRuntime(session, cancel);

            const auto result = session.settleDeviceWork(
                nullptr, [] { return std::make_error_code(std::errc::operation_not_permitted); });
            PPR_TEST_ASSERT(not session.runtimePending());
            if (cancel) {
                PPR_TEST_ASSERT(result.m_disposition == GpuQuiescence::kUnknown);
                PPR_TEST_ASSERT(result.m_error == std::errc::operation_canceled);
            } else {
                PPR_TEST_ASSERT(result.m_disposition == GpuQuiescence::kIdleProven);
                PPR_TEST_ASSERT(not result.m_error);
            }
        }
    };

    PPR_UNIT_TEST (empty_delivery_turn_allows_ready_runtime_collection) {
        GameSession session;
        Array<SessionDelivery> deliveries;
        deliveries.emplace_back(SessionWorldAction{11u, ui::EWorldAction::cancel});
        session.retain(std::move(deliveries));

        auto &runtime = readyInlineRuntime(session);
        std::optional<colony::MatterRequest> request;
        const auto apply = [&](const SessionDelivery &) -> std::error_code {
            auto drain = runtime.beginDrain();
            if (not drain) {
                return drain.error();
            }

            request = std::move(*drain);
            return {};
        };

        const auto started = session.dispatch(apply);
        PPR_TEST_ASSERT(started and *started == GameSession::Dispatch::yield);
        PPR_TEST_ASSERT(request and runtime.requestPending() and runtime.serviceReady());

        session.retain({});
        const auto empty = session.dispatch(apply);
        PPR_TEST_ASSERT(empty and *empty == GameSession::Dispatch::proceed);

        const auto completed = runtime.advance(*request);
        PPR_TEST_ASSERT(completed and *completed and (**completed).m_execution.m_ran);
        PPR_TEST_ASSERT(not (**completed).m_execution.m_operation_error and not runtime.requestPending());
    };

    // ------------------------------------------------------------------
    // Renderer admission, retry and publication
    // ------------------------------------------------------------------

    [[nodiscard]] GridWorldResult uploadResult(const GridWorldCommand &command) {
        return {
            .m_sequence = command.m_sequence,
            .m_job_id = command.m_job_id,
            .m_world_generation = command.m_world_generation,
            .m_content_fingerprint = command.m_content_fingerprint,
            .m_kind = command.m_kind};
    }

    PPR_UNIT_TEST (world_upload_retains_busy_header_and_settles_one_matching_result) {
        WorldUpload upload;
        GridStagedFrame source{};
        constexpr GridWorldIdentity world{7u, 12u, 23u};
        upload.queue(world, &source, false);

        std::shared_ptr<const GridWorldCommand> retained;
        const auto busy = upload.submit([&](const auto &command) {
            retained = command;
            return std::make_error_code(std::errc::device_or_resource_busy);
        });
        PPR_TEST_ASSERT(busy and not *busy and retained and retained->m_kind == EGridWorldCommand::begin);
        PPR_TEST_ASSERT(
            retained->m_job_id == world.m_job_id and retained->m_world_generation == world.m_world_generation);
        PPR_TEST_ASSERT(retained->m_content_fingerprint == world.m_content_fingerprint);

        auto result = uploadResult(*retained);
        PPR_TEST_ASSERT(not upload.acceptResult(result));
        result.m_error = std::make_error_code(std::errc::device_or_resource_busy);
        const auto inline_reply = [&](const auto &command) {
            PPR_TEST_ASSERT(command == retained);
            PPR_TEST_ASSERT(upload.acceptResult(result));
            PPR_TEST_ASSERT(not upload.acceptResult(uploadResult(*command)));
            return std::error_code{};
        };
        const auto retried = upload.submit(inline_reply);
        PPR_TEST_ASSERT(retried and not *retried);

        std::optional<GridWorldResult> settled;
        PPR_TEST_ASSERT(not upload.takeResult(settled) and not settled and upload.pending());
        const auto deferred = upload.submit([&](const auto &command) {
            PPR_TEST_ASSERT(command == retained);
            return std::error_code{};
        });
        PPR_TEST_ASSERT(deferred and not *deferred);

        const auto waiting = upload.submit(
            [](const auto &) { return std::make_error_code(std::errc::operation_not_permitted); });
        PPR_TEST_ASSERT(waiting and not *waiting);

        result.m_error.clear();
        for (auto member:
            {&GridWorldResult::m_sequence, &GridWorldResult::m_job_id, &GridWorldResult::m_world_generation,
                &GridWorldResult::m_content_fingerprint}) {
            auto stale = result;
            ++(stale.*member);
            PPR_TEST_ASSERT(not upload.acceptResult(stale));
        }

        auto wrong = result;
        wrong.m_kind = EGridWorldCommand::activate;
        PPR_TEST_ASSERT(not upload.acceptResult(wrong));
        PPR_TEST_ASSERT(upload.acceptResult(result));
        PPR_TEST_ASSERT(not upload.takeResult(settled) and settled and not settled->m_error);
        PPR_TEST_ASSERT(not upload.pending() and not upload.acceptResult(result));
        PPR_TEST_ASSERT(not upload.takeResult(settled) and not settled);
    };

    PPR_UNIT_TEST (world_upload_failed_preparation_requires_renderer_cancellation) {
        WorldUpload upload;
        GridStagedFrame source{};
        constexpr GridWorldIdentity world{7u, 12u, 23u};
        upload.queue(world, &source, true);

        const auto rejected = upload.submit(
            [](const auto &) { return std::make_error_code(std::errc::operation_canceled); });
        PPR_TEST_ASSERT(not rejected and rejected.error() == std::errc::operation_canceled);
        PPR_TEST_ASSERT(upload.pending(EGridWorldCommand::begin) and not upload.hasResult());

        const auto submitted = upload.submit([&](const auto &command) {
            auto result = uploadResult(*command);
            result.m_error = std::make_error_code(std::errc::io_error);
            PPR_TEST_ASSERT(upload.acceptResult(result));
            return std::error_code{};
        });
        PPR_TEST_ASSERT(submitted and not *submitted);

        std::optional<GridWorldResult> settled;
        PPR_TEST_ASSERT(not upload.takeResult(settled) and settled and settled->m_error == std::errc::io_error);
        PPR_TEST_ASSERT(upload.cancelling() and not upload.idle());

        upload.queue(world, nullptr, false);
        PPR_TEST_ASSERT(upload.pending(EGridWorldCommand::cancel));

        const auto cancel = upload.submit([&](const auto &command) {
            auto result = uploadResult(*command);
            result.m_error = std::make_error_code(std::errc::operation_canceled);
            PPR_TEST_ASSERT(upload.acceptResult(result));
            return std::error_code{};
        });
        PPR_TEST_ASSERT(cancel and not *cancel);
        PPR_TEST_ASSERT(upload.takeResult(settled) == std::errc::operation_canceled and not settled);
    };

    PPR_UNIT_TEST (world_upload_waits_for_activation_and_preserves_cancellation_during_append) {
        WorldUpload upload;
        GridStagedFrame source{};
        constexpr GridWorldIdentity world{7u, 12u, 23u};
        std::optional<GridWorldResult> settled;

        const auto send = [&](const EGridWorldCommand kind) {
            upload.queue(world, &source, true);
            const auto admitted = upload.submit([&](const auto &command) {
                PPR_TEST_ASSERT(command->m_kind == kind);
                if (kind == EGridWorldCommand::append) {
                    PPR_TEST_ASSERT(not command->m_final_batch and command->m_stage.m_uploads.size() == 8u);
                }

                auto result = uploadResult(*command);
                result.m_ready = true;
                PPR_TEST_ASSERT(upload.acceptResult(result));
                return std::error_code{};
            });
            PPR_TEST_ASSERT(admitted and *admitted == (kind == EGridWorldCommand::activate));
            PPR_TEST_ASSERT(upload.hasResult());
        };

        source.m_uploads.resize(9u);
        send(EGridWorldCommand::begin);
        PPR_TEST_ASSERT(not upload.takeResult(settled) and settled);

        send(EGridWorldCommand::append);
        PPR_TEST_ASSERT(upload.stagedChunks() == 0u);
        upload.cancelPending();
        PPR_TEST_ASSERT(not upload.takeResult(settled) and settled and upload.stagedChunks() == 8u);
        send(EGridWorldCommand::cancel);
        PPR_TEST_ASSERT(not upload.takeResult(settled) and settled and upload.idle());

        source.m_uploads.clear();
        for (const bool admit: {false, true}) {
            const auto previous = settled->m_sequence;
            upload.reset();
            send(EGridWorldCommand::begin);
            PPR_TEST_ASSERT(not upload.takeResult(settled) and settled and settled->m_sequence > previous);
            send(EGridWorldCommand::advance);
            PPR_TEST_ASSERT(not upload.takeResult(settled) and settled and upload.ready());

            upload.queue(world, &source, false);
            PPR_TEST_ASSERT(not upload.pending());
            upload.queue(world, &source, true);
            PPR_TEST_ASSERT(upload.pending(EGridWorldCommand::activate));
            if (admit) {
                send(EGridWorldCommand::activate);
            }

            upload.cancelPending();
            PPR_TEST_ASSERT(upload.activationPending() == admit and upload.cancelling() != admit);
            if (not admit) {
                send(EGridWorldCommand::cancel);
            }

            PPR_TEST_ASSERT(not upload.takeResult(settled) and settled and upload.idle());
        }
    };

    PPR_UNIT_TEST (world_latency_matches_first_return_and_independent_fence_drain) {
        using namespace std::chrono_literals;
        GameTelemetry telemetry;
        RenderFrameResult result{};
        result.m_frame_id = 1u;
        result.m_presented = true;
        telemetry.observe(result);

        const WorldBoundary boundary{1u, 2u, 3u, EWorldBoundaryPhase::released};
        const TimePoint commit = TimePoint{} + 100ms;
        telemetry.noteCommit(boundary, commit);

        result.m_frame_id = 2u;
        result.m_world_boundary = WorldBoundary{1u, 9u, 3u, EWorldBoundaryPhase::released};
        result.m_present_return = commit + 1ms;
        telemetry.observe(result);

        result.m_frame_id = 3u;
        result.m_world_boundary = boundary;
        result.m_dropped = true;
        telemetry.observe(result);

        result.m_frame_id = 4u;
        result.m_dropped = false;
        result.m_present_return = commit + 20ms;
        result.m_cpu_observations = RenderCpuObservations{
            .m_frame_id = 4u, .m_queued = commit + 2ms, .m_present_start = commit + 10ms, .m_acquire = 7ms};
        result.m_execution_sample = RenderExecutionSample{4u, 3ms, 15ms};
        telemetry.observe(result);

        result.m_frame_id = 5u;
        result.m_scene_source = EFrameSceneSource::retained_c;
        result.m_present_return = TimePoint{} + 1s;
        result.m_cpu_observations->m_frame_id = 5u;
        result.m_execution_sample->m_frame_id = 5u;
        result.m_gpu_timings.m_supported = true;
        result.m_gpu_timings.m_count = 1u;
        result.m_gpu_timings.m_samples[0] = GpuFrameTiming{
            .m_submission = 42u,
            .m_surface_frame = true,
            .m_stage = GpuStageIdentity{4u, 1u, kRenderStagePresent},
            .m_surface_fence = SurfaceFenceTiming{6.0f, 8.0f}};
        telemetry.observe(result);

        const auto &stats = telemetry.presentation();
        PPR_TEST_ASSERT(stats.m_matches == 1u and stats.m_latency_ms == 20.0f and stats.m_latency_p95_ms == 20.0f);
        PPR_TEST_ASSERT(stats.m_admit_ms == 2.0f and stats.m_queue_ms == 3.0f and stats.m_prepare_ms == 5.0f);
        PPR_TEST_ASSERT(stats.m_present_ms == 10.0f and stats.m_acquire_ms == 7.0f);
        PPR_TEST_ASSERT(
            stats.m_fences == 1u and stats.m_fence.m_lower_ms == 6.0f and stats.m_fence.m_observed_ms == 8.0f);

        result.m_frame_id = 6u;
        result.m_present_return += 1s;
        result.m_gpu_timings.m_count = 0u;
        telemetry.observe(result);
        PPR_TEST_ASSERT(stats.m_matches == 0u and stats.m_fences == 0u);
    };

    PPR_UNIT_TEST (session_pacing_batches_game_time_and_excludes_paused_time) {
        SimulationController lifecycle;
        lifecycle.start();
        PPR_TEST_ASSERT(lifecycle.scheduled() == TimePoint{});

        lifecycle.schedule(nullptr, TimePoint{}, true);
        PPR_TEST_ASSERT(lifecycle.scheduled() > TimePoint{});

        lifecycle.stop();
        PPR_TEST_ASSERT(not lifecycle.scheduled());

        colony::test_fixture::AuthoredFixture authored;
        colony::ColonyDriver driver;
        PPR_DEFER {
            PPR_TEST_ASSERT(not driver.shutdown());
        };

        PPR_TEST_ASSERT(not authored.initialize(driver, {.m_agent_count = 1u, .m_world_generation = 20u}));
        driver.setPaused(false);

        SimulationController pacing;
        TimePoint now{};
        const auto service = [&] {
            const auto elapsed = pacing.admit(driver, now);
            PPR_TEST_ASSERT(elapsed.has_value());
            PPR_TEST_ASSERT(not driver.update(*elapsed));
        };

        service();

        const auto due = pacing.deadline(driver, now);
        const auto carry_limit = due + (due - now);
        PPR_TEST_ASSERT(pacing.canYieldToScene(driver, due));
        PPR_TEST_ASSERT(pacing.canYieldToScene(driver, carry_limit - TimeSpan{1}));
        PPR_TEST_ASSERT(not pacing.canYieldToScene(driver, carry_limit));

        // A slow device must not change the selection or invent completed time.
        for (u32 window = 0u; window < 2u; ++window) {
            PPR_TEST_ASSERT(driver.speed() == 2u);
            for (u32 turn = 0u; turn < 13u; ++turn) {
                now += std::chrono::milliseconds{80};
                service();
            }
        }

        PPR_TEST_ASSERT(driver.speed() == 2u and driver.tickCount() == 26u);
        PPR_TEST_ASSERT(pacing.measuredHz() > 12.0 and pacing.measuredHz() < 13.0);
        PPR_TEST_ASSERT(pacing.deferredTicks(driver, now) == 1.0);
        PPR_TEST_ASSERT(pacing.deadline(driver, now) <= now);
        service();
        PPR_TEST_ASSERT(pacing.deadline(driver, now) > now);

        now += std::chrono::seconds{1};
        pacing.schedule(&driver, now, true);
        now += std::chrono::seconds{1};
        pacing.schedule(&driver, now, true);
        PPR_TEST_ASSERT(pacing.measured() and pacing.measuredHz() == 0.0);

        driver.setPaused(true);
        service();
        PPR_TEST_ASSERT(not pacing.select(driver, 1u, now));

        // No service callback is required between a paused speed selection
        // and unpausing, even after a long wall-clock interval.
        const auto paused = driver.tickCount();
        now += std::chrono::seconds{30};
        driver.setPaused(false);
        service();
        PPR_TEST_ASSERT(driver.tickCount() == paused and pacing.measuredHz() == 0.0);

        const auto period = TimeSpan{std::chrono::seconds{1}} / 60;
        PPR_TEST_ASSERT(pacing.deadline(driver, now) == now + 2 * period);
        PPR_TEST_ASSERT(not pacing.select(driver, 3u, now + period));
        now += period * 2;
        service();
        PPR_TEST_ASSERT(driver.tickCount() == paused + 1u);
        service();
        PPR_TEST_ASSERT(driver.tickCount() == paused + 2u);

        // Uneven service intervals must earn the same total at the new
        // rate, including sub-period fractions crossing a render boundary.
        const auto start = driver.tickCount();
        for (u32 frame = 0u; frame < 120u; ++frame) {
            now += frame % 2u == 0u ? period / 4 : period - period / 4;
            service();
            if (pacing.deadline(driver, now) <= now) {
                service();
            }
            if (frame % 2u != 0u) {
                PPR_TEST_ASSERT(driver.tickCount() == start + 3u * ((frame + 1u) / 2u) / 2u);
            }
        }

        PPR_TEST_ASSERT(driver.tickCount() == start + 90u and driver.speed() == 3u);

        now += std::chrono::seconds{30};
        PPR_TEST_ASSERT(not pacing.select(driver, 2u, now));
        service();
        PPR_TEST_ASSERT(driver.tickCount() == start + 92u);
        PPR_TEST_ASSERT(pacing.deadline(driver, now) > now);
    };

    // ------------------------------------------------------------------
    // owned lifecycle wait fixture
    // ------------------------------------------------------------------

    PPR_DEFINE_LOG_CATEGORY(SessionWaitFixture, debug, none)

    /// Injected service time for the retry budget: tests advance it explicitly
    /// instead of reading a clock, so expiry is deterministic.
    constexpr TimePoint kToolServiceTime{};

    FrameReceipt makeReceipt(const u32 chunk, const u64 revision) {
        FrameRequestSlots slots;
        auto handle = slots.reserve();
        PPR_TEST_ASSERT(handle.has_value());
        auto &stage = handle->request().m_grid_stage;
        stage.m_ack_chunk_ids.push_back(chunk);
        stage.m_ack_revisions.push_back(revision);
        return std::move(*handle).finish();
    }

    std::error_code finishOwnedOperation(
        RenderLane &lane, std::unique_ptr<RenderLaneOperation> operation, bool *const out_ran) {
        PPR_TEST_ASSERT(out_ran != nullptr);
        *out_ran = false;

        auto ticket = lane.tryBeginOperation(operation);
        PPR_RETURN_ERROR_ON_FAIL(SessionWaitFixture, ticket);

        auto completion = lane.waitOperation(*ticket);
        PPR_RETURN_ERROR_ON_FAIL(SessionWaitFixture, completion);
        *out_ran = completion->m_ran;

        PPR_RETURN_ERROR_ON_FAIL(
            SessionWaitFixture,
            completion->m_operation_error ? completion->m_operation_error : completion->m_transport_error);
        return {};
    }

    // ------------------------------------------------------------------
    // actual activated-world presentation
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (retained_workshop_selection_follows_bundle_authority) {
        constexpr GridWorldIdentity game_world{17u, 7u, 101u};
        GridParticleGpuView final{};
        final.m_world = game_world;
        final.m_device_epoch = 24u;
        final.m_publication = 23u;
        final.m_joint_tick = 22u;
        final.m_live_epoch = std::make_shared<std::atomic<u64>>(24u);
        std::optional<GridParticleGpuView> held{final};

        // Entry retains the final committed identity even before any new terrain
        // frame and independently of the temporarily transferred Driver owner.
        const auto selected = selectWorkshopRetainedParticles(held, game_world, true, true, false, false, false);
        PPR_TEST_ASSERT(selected and selected->m_live_epoch == final.m_live_epoch);
        PPR_TEST_ASSERT(
            selected->m_device_epoch == 24u and selected->m_publication == 23u and selected->m_joint_tick == 22u);

        // Activation admission removes authority before its asynchronous ACK;
        // selected previews and Return use their own independently acknowledged view.
        PPR_TEST_ASSERT(not selectWorkshopRetainedParticles(held, game_world, true, true, false, false, true));
        PPR_TEST_ASSERT(not selectWorkshopRetainedParticles(held, game_world, true, true, true, false, false));
        PPR_TEST_ASSERT(not selectWorkshopRetainedParticles(held, game_world, true, true, false, true, false));

        for (const auto other: std::array<GridWorldIdentity, 3u>{{{18u, 7u, 101u}, {17u, 8u, 101u}, {17u, 7u, 102u}}}) {
            PPR_TEST_ASSERT(not selectWorkshopRetainedParticles(held, other, true, true, false, false, false));
        }

        PPR_TEST_ASSERT(not selectWorkshopRetainedParticles(held, game_world, false, true, false, false, false));
        PPR_TEST_ASSERT(not selectWorkshopRetainedParticles(held, game_world, true, false, false, false, false));
        held.reset();
        PPR_TEST_ASSERT(not selectWorkshopRetainedParticles(held, game_world, true, true, false, false, false));
        PPR_TEST_ASSERT(selected->m_live_epoch->load(std::memory_order_acquire) == 24u);
    };

    PPR_UNIT_TEST (playable_capture_waits_for_first_present_ack_and_closed_progress) {
        constexpr GridWorldIdentity world{17u, 7u, 101u};
        constexpr u64 epoch = 23u;
        SessionWorldFacts facts{world, true, true, false, true, false};
        PPR_TEST_ASSERT(not canCapturePlayableSessionFrame(facts, false, false));

        RenderFrameResult first{};
        first.m_reservation_epoch = epoch;
        first.m_presented_grid = world;
        first.m_presented = true;
        facts.m_presented = hasSessionWorldPresentation(first, epoch, world, facts.m_published, facts.m_activated);
        PPR_TEST_ASSERT(facts.m_presented);
        PPR_TEST_ASSERT(not canCapturePlayableSessionFrame(facts, true, false));

        // The same first-present facts qualify only after the owner actually
        // dismisses progress and successfully builds the playable panel.
        PPR_TEST_ASSERT(canCapturePlayableSessionFrame(facts, false, false));

        auto stale = first;
        --stale.m_presented_grid.m_world_generation;
        facts.m_presented = hasSessionWorldPresentation(stale, epoch, world, facts.m_published, facts.m_activated);
        PPR_TEST_ASSERT(not canCapturePlayableSessionFrame(facts, false, false));
    };

    PPR_UNIT_TEST (grid_consumption_matches_generation_and_defers_receipts_until_driver_return) {
        colony::test_fixture::AuthoredFixture authored;
        colony::ColonyDriver driver;
        PPR_TEST_ASSERT(not authored.initialize(driver, {.m_seed = 42u, .m_world_generation = 7u}));
        PPR_DEFER {
            PPR_TEST_ASSERT(not driver.shutdown());
        };

        driver.setPaused(true);
        for (const u32 x: {10u, 200u}) {
            PPR_TEST_ASSERT(not driver.grid().setCell({x, 10u}, sim::Cell{.m_element = 1u, .m_temperature = 293.0f}));
            PPR_TEST_ASSERT(not driver.requestDig({x, 10u}, 1u, 1u));
            PPR_TEST_ASSERT(not driver.update(std::chrono::milliseconds{16}));
        }
        PPR_TEST_ASSERT(driver.presentEditsCapture().size() == 2u);
        const auto first = driver.presentEditsCapture().front();
        const auto second = driver.presentEditsCapture().back();

        GamePresentation presentation;
        presentation.worldPublished();
        RenderFrameResult result{};
        result.m_grid_ack_seed = 6u;
        result.m_grid_stage_applied = true;
        result.m_grid_full_refresh = true;
        result.m_receipt = makeReceipt(sim::chunkIndexOf(first.m_pos), first.m_revision);
        PPR_TEST_ASSERT(not presentation.settleGrid(result, &driver));
        PPR_TEST_ASSERT(presentation.requiresRefresh() and driver.presentEditsCapture().size() == 2u);

        result.m_grid_ack_seed = 7u;
        result.m_dropped = true;
        result.m_grid_reset_caches = true;
        result.m_grid_staging_applied = true;
        PPR_TEST_ASSERT(not presentation.settleGrid(result, &driver));
        PPR_TEST_ASSERT(not presentation.resetPending() and driver.presentEditsCapture().size() == 2u);

        result.m_dropped = false;
        presentation.deferGridAcks(driver.worldGeneration());
        PPR_TEST_ASSERT(not presentation.settleGrid(result, nullptr));
        PPR_TEST_ASSERT(not presentation.requiresRefresh() and driver.presentEditsCapture().size() == 2u);

        result.m_receipt = makeReceipt(sim::chunkIndexOf(second.m_pos), second.m_revision);
        result.m_grid_ack_seed = 6u;
        result.m_error = std::make_error_code(std::errc::io_error);
        PPR_TEST_ASSERT(not presentation.settleGrid(result, nullptr));
        PPR_TEST_ASSERT(not presentation.requiresRefresh() and not presentation.resetPending());

        result.m_grid_ack_seed = 7u;
        PPR_TEST_ASSERT(not presentation.settleGrid(result, nullptr));
        PPR_TEST_ASSERT(presentation.requiresRefresh() and presentation.resetPending());
        presentation.resumeGridAcks(driver);
        PPR_TEST_ASSERT(not presentation.deferringGridAcks() and driver.presentEditsCapture().size() == 1u);
        PPR_TEST_ASSERT(driver.presentEditsCapture().front().m_pos == second.m_pos);

        result.m_error.clear();
        PPR_TEST_ASSERT(presentation.settleGrid(result, &driver));
        PPR_TEST_ASSERT(not presentation.requiresRefresh() and driver.presentEditsCapture().empty());
    };

    PPR_UNIT_TEST (retained_presentation_matches_current_activation_without_consuming_staging) {
        constexpr GridWorldIdentity requested{17u, 7u, 101u};
        constexpr u64 epoch = 23u;
        RenderFrameResult retained{};
        retained.m_presented_grid = requested;
        retained.m_reservation_epoch = epoch;
        retained.m_presented = true;
        retained.m_grid_reset_caches = true;
        retained.m_grid_full_refresh = true;
        retained.m_grid_ack_seed = 7u;
        retained.m_receipt = makeReceipt(31u, 103u);

        SessionService service;
        PPR_TEST_ASSERT(not service.post(retained));

        Array<SessionDelivery> acknowledgments;
        service.takeAcknowledgments(acknowledgments);
        PPR_TEST_ASSERT(acknowledgments.size() == 1u);

        const auto &delivered = std::get<RenderFrameResult>(acknowledgments[0u]);
        PPR_TEST_ASSERT(hasSessionWorldPresentation(delivered, epoch, requested, true, true));
        PPR_TEST_ASSERT(not hasSessionWorldPresentation(delivered, epoch, requested, false, true));
        PPR_TEST_ASSERT(not hasSessionWorldPresentation(delivered, epoch, requested, true, false));

        // Visibility recognition must leave the independent edit manifest intact.
        PPR_TEST_ASSERT(not delivered.m_grid_stage_applied and not delivered.m_grid_staging_applied);
        PPR_TEST_ASSERT(delivered.m_grid_full_refresh and delivered.m_grid_reset_caches);
        PPR_TEST_ASSERT(delivered.m_grid_ack_seed == 7u);
        PPR_TEST_ASSERT(delivered.gridAckChunkIds().size() == 1u and delivered.gridAckChunkIds()[0u] == 31u);
        PPR_TEST_ASSERT(delivered.gridAckRevisions().size() == 1u and delivered.gridAckRevisions()[0u] == 103u);

        const auto rejects = [&](const RenderFrameResult &result) {
            PPR_TEST_ASSERT(not hasSessionWorldPresentation(result, epoch, requested, true, true));
        };

        auto stale = retained;
        stale.m_reservation_epoch = epoch - 1u;
        rejects(stale);

        stale.m_reservation_epoch = 0u;
        rejects(stale);

        stale = retained;
        --stale.m_presented_grid.m_job_id;
        rejects(stale); // Preview jobs reuse the same generation.

        stale = retained;
        --stale.m_presented_grid.m_world_generation;
        rejects(stale);

        stale = retained;
        --stale.m_presented_grid.m_content_fingerprint;
        rejects(stale);

        stale = retained;
        stale.m_presented = false;
        stale.m_submit_value = 11u;
        rejects(stale); // Queue submission alone proves no presentation.

        stale = retained;
        stale.m_error = std::make_error_code(std::errc::io_error);
        rejects(stale);

        stale = retained;
        stale.m_dropped = true;
        rejects(stale);

        stale = retained;
        stale.m_presented_grid = {};
        rejects(stale); // Empty/obsolete/minimized/control frames have no world proof.

        PPR_TEST_ASSERT(not hasSessionWorldPresentation(retained, epoch, {}, true, true));

        // A preparation frame delivered after host publication still cannot
        // release resident readiness. Only its exact joint publication can.
        constexpr GridParticlePresentationIdentity resident{requested, 5u, 3u, 2u};
        PPR_TEST_ASSERT(not hasSessionWorldPresentation(retained, epoch, requested, true, true, resident));

        auto resident_frame = retained;
        resident_frame.m_presented_particles = resident;
        PPR_TEST_ASSERT(hasSessionWorldPresentation(resident_frame, epoch, requested, true, true, resident));

        auto old_resident = resident_frame;
        --old_resident.m_presented_particles->m_publication;
        PPR_TEST_ASSERT(not hasSessionWorldPresentation(old_resident, epoch, requested, true, true, resident));

        old_resident = resident_frame;
        --old_resident.m_presented_particles->m_terrain_revision;
        PPR_TEST_ASSERT(not hasSessionWorldPresentation(old_resident, epoch, requested, true, true, resident));

        old_resident = resident_frame;
        --old_resident.m_presented_particles->m_joint_tick;
        PPR_TEST_ASSERT(not hasSessionWorldPresentation(old_resident, epoch, requested, true, true, resident));

        old_resident = resident_frame;
        --old_resident.m_presented_particles->m_world.m_job_id;
        PPR_TEST_ASSERT(not hasSessionWorldPresentation(old_resident, epoch, requested, true, true, resident));

        resident_frame.m_presented = false;
        PPR_TEST_ASSERT(not hasSessionWorldPresentation(resident_frame, epoch, requested, true, true, resident));

        // Exercise the production pending-return state, not a parallel matcher.
        colony::MatterRuntime runtime;
        const WorldBoundary boundary{11u, 32u, 4u, EWorldBoundaryPhase::released};
        SessionWorldTransition returning{};
        returning.m_expected = resident;
        returning.m_expected_boundary = boundary;
        returning.m_reservation_epoch = epoch;
        returning.m_phase = ESessionWorldPhase::awaiting_presentation;
        returning.m_returning = true;

        const auto observe = [&](const RenderFrameResult &frame) {
            const auto step = advanceSessionWorldTransition(returning, nullptr, nullptr, runtime, {.m_frame = &frame});
            PPR_TEST_ASSERT(step.has_value());
            return *step;
        };

        resident_frame.m_presented = true;
        resident_frame.m_world_boundary = boundary;
        const auto pending = [&](const RenderFrameResult &frame) {
            PPR_TEST_ASSERT(observe(frame) == ESessionWorldStep::wait);
            PPR_TEST_ASSERT(returning.m_phase == ESessionWorldPhase::awaiting_presentation);
        };

        stale = resident_frame;
        --stale.m_world_boundary->m_released_sequence;
        pending(stale);

        stale = resident_frame;
        --stale.m_reservation_epoch;
        pending(stale);

        stale = resident_frame;
        --stale.m_presented_grid.m_job_id;
        pending(stale);

        stale = resident_frame;
        --stale.m_presented_grid.m_world_generation;
        pending(stale);

        stale = resident_frame;
        --stale.m_presented_grid.m_content_fingerprint;
        pending(stale);

        stale = resident_frame;
        --stale.m_presented_particles->m_publication;
        pending(stale);

        stale = resident_frame;
        --stale.m_presented_particles->m_terrain_revision;
        pending(stale);

        stale = resident_frame;
        --stale.m_presented_particles->m_joint_tick;
        pending(stale);

        stale = resident_frame;
        stale.m_presented_particles.reset();
        pending(stale);

        auto omitted = stale;
        omitted.m_omitted_particles = resident;
        stale = omitted;
        --stale.m_omitted_particles->m_publication;
        pending(stale);

        stale = resident_frame;
        stale.m_presented = false;
        stale.m_submit_value = 91u;
        pending(stale);

        stale = resident_frame;
        stale.m_dropped = true;
        pending(stale);

        stale = resident_frame;
        stale.m_error = std::make_error_code(std::errc::io_error);
        pending(stale);

        const auto activation_only = advanceSessionWorldTransition(
            returning, nullptr, nullptr, runtime, {.m_activated = true});
        PPR_TEST_ASSERT(activation_only and *activation_only == ESessionWorldStep::wait);
        auto drawn = returning;
        const auto drawn_step = advanceSessionWorldTransition(
            drawn, nullptr, nullptr, runtime, {.m_frame = &resident_frame});
        PPR_TEST_ASSERT(drawn_step and *drawn_step == ESessionWorldStep::finish);
        PPR_TEST_ASSERT(observe(omitted) == ESessionWorldStep::finish);
        PPR_TEST_ASSERT(returning.m_phase == ESessionWorldPhase::complete);
        PPR_TEST_ASSERT(observe(resident_frame) == ESessionWorldStep::wait);

        std::fprintf(
            stderr, "[presentation-layout] identity=%zu/%zu result=%zu/%zu identity_offset=%td frame_offset=%td\n",
            sizeof(GridWorldIdentity), alignof(GridWorldIdentity), sizeof(RenderFrameResult),
            alignof(RenderFrameResult),
            reinterpret_cast<const std::byte *>(&delivered.m_presented_grid) -
                reinterpret_cast<const std::byte *>(&delivered),
            reinterpret_cast<const std::byte *>(&delivered.m_frame_id) -
                reinterpret_cast<const std::byte *>(&delivered));

        PPR_TEST_ASSERT(not service.close());
    };

    // ------------------------------------------------------------------
    // world activation admission and reversible cancellation
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (world_transition_cancel_before_preparation_restores_the_retained_pause) {
        colony::MatterRuntime runtime;
        colony::ColonyDriver current;
        for (const bool paused: {false, true}) {
            SessionWorldTransition transition{};
            transition.m_previous.m_paused = paused;
            transition.m_phase = ESessionWorldPhase::detaching;
            current.setPaused(true);

            auto step = advanceSessionWorldTransition(
                transition, &current, nullptr, runtime, {.m_cancel = true, .m_renderer_idle = true});
            PPR_TEST_ASSERT(step and *step == ESessionWorldStep::release_candidate);
            PPR_TEST_ASSERT(current.paused() and not runtime.requestPending());

            step = advanceSessionWorldTransition(transition, &current, nullptr, runtime, {});
            PPR_TEST_ASSERT(step and *step == ESessionWorldStep::restore and current.paused() == paused);

            current.setPaused(not paused);
            step = advanceSessionWorldTransition(transition, &current, nullptr, runtime, {});
            PPR_TEST_ASSERT(step and *step == ESessionWorldStep::wait and current.paused() != paused);
        }
    };

    PPR_UNIT_TEST (world_transition_admission_freezes_selection_and_cancellation_cannot_roll_back) {
        colony::MatterRuntime runtime;
        SessionWorldTransition queued{};
        queued.m_phase = ESessionWorldPhase::prepared;
        queued.m_previous = {{71u, 9u, 103u}, true, true, true, true, true};
        const auto retained = queued.m_previous;

        auto step = advanceSessionWorldTransition(queued, nullptr, nullptr, runtime, {.m_cancel = true});
        PPR_TEST_ASSERT(step and *step == ESessionWorldStep::wait);
        PPR_TEST_ASSERT(queued.m_phase == ESessionWorldPhase::cancelling);
        PPR_TEST_ASSERT(canSelectSessionWorldView(queued));

        step = advanceSessionWorldTransition(queued, nullptr, nullptr, runtime, {.m_renderer_idle = true});
        PPR_TEST_ASSERT(step and *step == ESessionWorldStep::release_candidate);
        PPR_TEST_ASSERT(sessionTransitionOwnsDriverService(queued));

        step = advanceSessionWorldTransition(queued, nullptr, nullptr, runtime, {});
        PPR_TEST_ASSERT(step and *step == ESessionWorldStep::restore);
        PPR_TEST_ASSERT(not sessionTransitionOwnsDriverService(queued));
        PPR_TEST_ASSERT(queued.m_previous.m_world == retained.m_world and queued.m_previous.m_paused);
        PPR_TEST_ASSERT(queued.m_previous.m_ready and queued.m_previous.m_presented);

        SessionWorldTransition admitted{};
        admitted.m_phase = ESessionWorldPhase::prepared;
        step = advanceSessionWorldTransition(admitted, nullptr, nullptr, runtime, {.m_activation_admitted = true});
        PPR_TEST_ASSERT(step and *step == ESessionWorldStep::wait);
        PPR_TEST_ASSERT(admitted.m_phase == ESessionWorldPhase::activating);
        PPR_TEST_ASSERT(not canSelectSessionWorldView(admitted));

        step = advanceSessionWorldTransition(
            admitted, nullptr, nullptr, runtime, {.m_cancel = true, .m_renderer_idle = true});
        PPR_TEST_ASSERT(step and *step == ESessionWorldStep::wait);
        PPR_TEST_ASSERT(admitted.m_phase == ESessionWorldPhase::activating and not admitted.m_expected);

        // Malformed post-activation ownership is terminal. The shared advance
        // cannot reinterpret it as a pre-activation restoration of the old world.
        step = advanceSessionWorldTransition(admitted, nullptr, nullptr, runtime, {.m_activated = true});
        PPR_TEST_ASSERT(not step and step.error() == std::errc::invalid_argument);
        PPR_TEST_ASSERT(admitted.m_phase == ESessionWorldPhase::attaching);
        PPR_TEST_ASSERT(not canSelectSessionWorldView(admitted));

        std::fprintf(
            stderr, "[world-transition-layout] facts=%zu/%zu transition=%zu/%zu input=%zu/%zu\n",
            sizeof(SessionWorldFacts), alignof(SessionWorldFacts), sizeof(SessionWorldTransition),
            alignof(SessionWorldTransition), sizeof(SessionWorldTransitionInput), alignof(SessionWorldTransitionInput));
    };

    // ------------------------------------------------------------------
    // owned acknowledgment extraction
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (pending_owner_extracts_acknowledgments_and_close_without_mutation_overtaking) {
        SessionService service;
        PPR_TEST_ASSERT(not service.post(SessionWorldAction{11u, ui::EWorldAction::cancel}));
        PPR_TEST_ASSERT(not service.post(RenderFrameResult{.m_frame_id = 17u}));
        PPR_TEST_ASSERT(not service.post(SessionWorldAction{12u, ui::EWorldAction::retry}));
        PPR_TEST_ASSERT(not service.post(GridWorldResult{.m_sequence = 19u}));
        service.requestClose();

        PPR_TEST_ASSERT(service.acknowledgmentsPending());
        Array<SessionDelivery> acknowledgments;
        service.takeAcknowledgments(acknowledgments);
        PPR_TEST_ASSERT(acknowledgments.size() == 2u);
        PPR_TEST_ASSERT(std::get<RenderFrameResult>(acknowledgments[0]).m_frame_id == 17u);
        PPR_TEST_ASSERT(std::get<GridWorldResult>(acknowledgments[1]).m_sequence == 19u);
        PPR_TEST_ASSERT(service.takeClose());
        PPR_TEST_ASSERT(not service.takeClose() and not service.acknowledgmentsPending());

        auto batch = service.beginService(kToolServiceTime);
        PPR_TEST_ASSERT(batch and batch->m_deliveries.size() == 2u and not batch->m_close);
        PPR_TEST_ASSERT(std::get<SessionWorldAction>(batch->m_deliveries[0]).m_job == 11u);
        PPR_TEST_ASSERT(std::get<SessionWorldAction>(batch->m_deliveries[1]).m_job == 12u);
        service.endService();
    };

    PPR_UNIT_TEST (session_acknowledgments_skip_consumed_results_and_isolate_pumped_arrivals) {
        GameSession session;
        Array<SessionDelivery> retained;
        retained.emplace_back(RenderFrameResult{.m_frame_id = 1u});
        retained.emplace_back(SessionWorldAction{2u, ui::EWorldAction::retry});
        retained.emplace_back(GridWorldResult{.m_sequence = 3u});
        session.retain(std::move(retained));

        auto &runtime = readyInlineRuntime(session);
        auto drain = runtime.beginDrain();
        PPR_TEST_ASSERT(drain.has_value());

        const auto started = session.dispatch([](const SessionDelivery &delivery) {
            PPR_TEST_ASSERT(std::get<RenderFrameResult>(delivery).m_frame_id == 1u);
            return std::error_code{};
        });
        PPR_TEST_ASSERT(started and *started == GameSession::Dispatch::yield);

        PPR_TEST_ASSERT(not session.m_service.post(RenderFrameResult{.m_frame_id = 4u}));

        unsigned applied{};
        const auto result = session.settleAcknowledgments([&](const SessionDelivery &delivery) {
            if (++applied == 1u) {
                PPR_TEST_ASSERT(std::get<RenderFrameResult>(delivery).m_frame_id == 4u);
                return session.m_service.post(RenderFrameResult{.m_frame_id = 5u});
            }

            PPR_TEST_ASSERT(std::get<GridWorldResult>(delivery).m_sequence == 3u);
            return std::make_error_code(std::errc::io_error);
        });
        PPR_TEST_ASSERT(result == std::errc::io_error and applied == 2u);

        PPR_TEST_ASSERT(not session.settleAcknowledgments([&](const SessionDelivery &delivery) {
            PPR_TEST_ASSERT(std::get<RenderFrameResult>(delivery).m_frame_id == 5u);
            ++applied;
            return std::error_code{};
        }));
        PPR_TEST_ASSERT(applied == 3u);

        const auto completed = runtime.advance(*drain);
        PPR_TEST_ASSERT(completed and *completed and (**completed).m_execution.m_ran);
        PPR_TEST_ASSERT(not (**completed).m_execution.m_operation_error);

        const auto remaining = session.dispatch([&](const SessionDelivery &delivery) {
            PPR_TEST_ASSERT(std::get<SessionWorldAction>(delivery).m_job == 2u);
            ++applied;
            return std::error_code{};
        });
        PPR_TEST_ASSERT(remaining and *remaining == GameSession::Dispatch::proceed and applied == 4u);
    };

    // ------------------------------------------------------------------
    // real lane-pumped exclusive session delivery
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (lane_pump_defers_owned_ack_and_ordered_controls_until_next_service) {
        SessionService service;
        RenderLane lane;
        std::binary_semaphore release{0};
        bool released = false, pumped = false, reentry_rejected = false;
        PPR_DEFER {
            lane.setWaitPump({});
            if (not released) {
                release.release();
            }

            lane.requestStop();
            PPR_TEST_ASSERT(not lane.join());
        };

        PPR_TEST_ASSERT(not lane.start(
            {}, [](const RenderFrameRequest &, RenderFrameResult &) { return std::error_code{}; }, {}, {}));

        {
            auto batch = service.beginService(kToolServiceTime);
            PPR_TEST_ASSERT(batch.has_value());
            PPR_DEFER {
                service.endService();
            };
            PPR_TEST_ASSERT(batch->m_deliveries.empty() and not batch->m_close);

            lane.setWaitPump([&] {
                if (pumped) {
                    return;
                }

                PPR_DEFER {
                    release.release();
                    released = true;
                };
                RenderFrameResult result{};
                result.m_grid_ack_seed = 7u;
                result.m_receipt = makeReceipt(31u, 101u);
                PPR_TEST_ASSERT(not service.post(result));
                result.m_receipt = makeReceipt(99u, 101u);

                PPR_TEST_ASSERT(not service.post(SessionWorldAction{9u, ui::EWorldAction::cancel}));
                PPR_TEST_ASSERT(
                    not service.post(SessionColonyIntent{7u, {.m_kind = colony::EColonyIntent::regenerate}}));
                for (u32 repeat = 0u; repeat < 2u; ++repeat) {
                    PPR_TEST_ASSERT(
                        not service.post(SessionColonyIntent{7u, {.m_kind = colony::EColonyIntent::pause_toggle}}));
                    PPR_TEST_ASSERT(not service.post(SessionColonyIntent{7u, {.m_kind = colony::EColonyIntent::step}}));
                }

                service.requestClose();
                reentry_rejected = not service.beginService(kToolServiceTime).has_value();
                pumped = true;
            });

            bool acknowledged = false;
            PPR_TEST_ASSERT(not finishOwnedOperation(
                lane, std::make_unique<RenderLaneOperation>([&] {
                    release.acquire();
                    return std::error_code{};
                }),
                &acknowledged));
            PPR_TEST_ASSERT(acknowledged and pumped and reentry_rejected);
            PPR_TEST_ASSERT(batch->m_deliveries.empty() and not batch->m_close);
        }

        {
            auto batch = service.beginService(kToolServiceTime);
            PPR_TEST_ASSERT(batch.has_value());
            PPR_DEFER {
                service.endService();
            };
            PPR_TEST_ASSERT(batch->m_close and batch->m_deliveries.size() == 7u);
            const auto &ack = std::get<RenderFrameResult>(batch->m_deliveries[0u]);
            PPR_TEST_ASSERT(ack.m_grid_ack_seed == 7u and ack.gridAckChunkIds()[0u] == 31u);
            PPR_TEST_ASSERT(ack.gridAckRevisions()[0u] == 101u);
            PPR_TEST_ASSERT(std::get<SessionWorldAction>(batch->m_deliveries[1u]).m_action == ui::EWorldAction::cancel);
            PPR_TEST_ASSERT(
                std::get<SessionColonyIntent>(batch->m_deliveries[2u]).m_intent.m_kind ==
                colony::EColonyIntent::regenerate);
            for (std::size_t row = 3u; row < 7u; row += 2u) {
                PPR_TEST_ASSERT(
                    std::get<SessionColonyIntent>(batch->m_deliveries[row]).m_intent.m_kind ==
                    colony::EColonyIntent::pause_toggle);
                PPR_TEST_ASSERT(
                    std::get<SessionColonyIntent>(batch->m_deliveries[row + 1u]).m_intent.m_kind ==
                    colony::EColonyIntent::step);
            }

            // A callback arriving during delivery remains in the next batch;
            // rejected reentry consumes neither that payload nor native close.
            PPR_TEST_ASSERT(not service.post(SessionWorldAction{10u, ui::EWorldAction::retry}));
            service.requestClose();
            PPR_TEST_ASSERT(not service.beginService(kToolServiceTime));
        }

        {
            auto batch = service.beginService(kToolServiceTime);
            PPR_TEST_ASSERT(batch.has_value());
            PPR_DEFER {
                service.endService();
            };
            PPR_TEST_ASSERT(batch->m_close and batch->m_deliveries.size() == 1u);
            PPR_TEST_ASSERT(std::get<SessionWorldAction>(batch->m_deliveries[0u]).m_job == 10u);
        }
    };

    PPR_UNIT_TEST (acknowledged_precommit_error_releases_service_and_preserves_pumped_arrivals) {
        SessionService service;
        RenderLane lane;
        std::binary_semaphore release{0};
        const auto cause = std::make_error_code(std::errc::io_error);
        bool released = false, pumped = false, acknowledged = false;
        PPR_DEFER {
            lane.setWaitPump({});
            if (not released) {
                release.release();
            }

            lane.requestStop();
            const auto joined = lane.join();
            PPR_TEST_ASSERT(not joined or joined == cause);
        };

        PPR_TEST_ASSERT(not lane.start(
            {}, [](const RenderFrameRequest &, RenderFrameResult &) { return std::error_code{}; }, {}, {}));

        lane.setWaitPump([&] {
            if (pumped) {
                return;
            }

            PPR_DEFER {
                release.release();
                released = true;
            };
            RenderFrameResult arrival{};
            arrival.m_receipt = makeReceipt(42u, 117u);
            PPR_TEST_ASSERT(not service.post(arrival));
            service.requestClose();
            PPR_TEST_ASSERT(not service.beginService(kToolServiceTime));
            pumped = true;
        });

        const auto operation = [&]() -> std::error_code {
            auto batch = service.beginService(kToolServiceTime);
            PPR_TEST_ASSERT(batch.has_value());
            PPR_DEFER {
                service.endService();
            };

            return finishOwnedOperation(
                lane, std::make_unique<RenderLaneOperation>([&] {
                    release.acquire();
                    return cause; // Acknowledged rejection before any publication.
                }),
                &acknowledged);
        };

        PPR_TEST_ASSERT(operation() == cause);
        PPR_TEST_ASSERT(acknowledged and pumped and not service.active());

        auto batch = service.beginService(kToolServiceTime);
        PPR_TEST_ASSERT(batch.has_value());
        PPR_DEFER {
            service.endService();
        };
        PPR_TEST_ASSERT(batch->m_close and batch->m_deliveries.size() == 1u);
        const auto &arrival = std::get<RenderFrameResult>(batch->m_deliveries[0u]);
        PPR_TEST_ASSERT(arrival.gridAckChunkIds()[0u] == 42u and arrival.gridAckRevisions()[0u] == 117u);
    };

    PPR_UNIT_TEST (blocked_tool_retries_do_not_make_fresh_service_immediately_due) {
        SessionService service;
        const SessionBuildOrder order{
            7u, {.m_min = {1u, 2u}, .m_width = 1u, .m_height = 1u}, colony::EBuildAction::demolish};
        PPR_TEST_ASSERT(not service.deferTool(order, kToolServiceTime));
        PPR_TEST_ASSERT(service.retriesPending() and not service.pending());
        PPR_TEST_ASSERT(not service.post(SessionColonyIntent{7u, {.m_kind = colony::EColonyIntent::pause_toggle}}));
        PPR_TEST_ASSERT(service.pending());

        {
            auto batch = service.beginService(kToolServiceTime);
            PPR_TEST_ASSERT(batch.has_value());
            PPR_DEFER {
                service.endService();
            };
            PPR_TEST_ASSERT(batch->m_deliveries.size() == 2u);
            PPR_TEST_ASSERT(std::holds_alternative<SessionColonyIntent>(batch->m_deliveries[0u]));
            PPR_TEST_ASSERT(std::get<SessionBuildOrder>(batch->m_deliveries[1u]).m_world == 7u);
            // The budget entry stays owned while its order is in flight; only a
            // repeated deferral keeps it past this service.
            PPR_TEST_ASSERT(service.retriesPending());

            PPR_TEST_ASSERT(not service.deferTool(order, kToolServiceTime));
            PPR_TEST_ASSERT(not service.beginService(kToolServiceTime));
            PPR_TEST_ASSERT(service.retriesPending() and not service.pending());
        }

        PPR_TEST_ASSERT(service.retriesPending() and not service.pending());

        service.stopControls();
        PPR_TEST_ASSERT(not service.retriesPending());
        PPR_TEST_ASSERT(not service.close());
    };

    PPR_UNIT_TEST (terminal_control_stop_retains_acknowledgments_until_receiver_close) {
        std::fprintf(
            stderr,
            "[session-layout] owner=%zu/%zu batch=%zu/%zu delivery=%zu/%zu colony=%zu/%zu build=%zu/%zu terrain=%zu/%zu world=%zu/%zu retry=%zu/%zu\n",
            sizeof(SessionService), alignof(SessionService), sizeof(SessionServiceBatch), alignof(SessionServiceBatch),
            sizeof(SessionDelivery), alignof(SessionDelivery), sizeof(SessionColonyIntent),
            alignof(SessionColonyIntent), sizeof(SessionBuildOrder), alignof(SessionBuildOrder),
            sizeof(colony::TerrainInput), alignof(colony::TerrainInput), sizeof(SessionWorldAction),
            alignof(SessionWorldAction), sizeof(SessionToolOrder), alignof(SessionToolOrder));

        SessionService service;
        PPR_TEST_ASSERT(not service.post(SessionColonyIntent{7u, {.m_kind = colony::EColonyIntent::step}}));
        RenderFrameResult result{};
        result.m_receipt = makeReceipt(13u, 0u);
        PPR_TEST_ASSERT(not service.post(result));

        service.stopControls();
        PPR_TEST_ASSERT(
            service.post(SessionWorldAction{1u, ui::EWorldAction::cancel}) == std::errc::operation_canceled);
        PPR_TEST_ASSERT(not service.post(GridWorldResult{}));
        PPR_TEST_ASSERT(service.close() == std::errc::device_or_resource_busy);
        {
            auto batch = service.beginService(kToolServiceTime);
            PPR_TEST_ASSERT(batch.has_value());
            PPR_DEFER {
                service.endService();
            };
            PPR_TEST_ASSERT(batch->m_deliveries.size() == 2u and not batch->m_close);
            PPR_TEST_ASSERT(std::get<RenderFrameResult>(batch->m_deliveries[0u]).gridAckChunkIds()[0u] == 13u);
            PPR_TEST_ASSERT(std::holds_alternative<GridWorldResult>(batch->m_deliveries[1u]));
        }

        PPR_TEST_ASSERT(not service.close());
        PPR_TEST_ASSERT(not service.beginService(kToolServiceTime));
        PPR_TEST_ASSERT(service.post(result) == std::errc::operation_canceled);
        service.requestClose();
        PPR_TEST_ASSERT(not service.pending());
    };

    // ------------------------------------------------------------------
    // stale displayed-world tool rejection
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (stale_build_and_dig_orders_never_touch_replacement_driver) {
        colony::test_fixture::AuthoredFixture authored;

        colony::ColonyDriver driver;
        PPR_DEFER {
            PPR_TEST_ASSERT(not driver.shutdown());
        };

        PPR_TEST_ASSERT(not authored.initialize(driver, {.m_agent_count = 1u, .m_world_generation = 20u}));
        const auto before = driver.grid().getCell({32u, 32u});
        PPR_TEST_ASSERT(before.has_value());
        const auto errands = driver.errandCount();
        const auto dug = driver.digTotal();

        const SessionBuildOrder build{
            19u, {.m_min = {32u, 32u}, .m_width = 1u, .m_height = 1u, .m_element = 1u}, colony::EBuildAction::wall};
        const auto world = driver.terrainBrushObservation().m_world;
        const colony::TerrainInput dig{
            {.m_world = world + 1u, .m_stroke = 1u, .m_first_wave = 1u, .m_point = {32.5, 32.5}, .m_radius = 0.5},
            colony::ETerrainInput::begin};
        const auto stale_build = applySessionBuildOrder(driver, build, 20u);
        const auto stale_dig = applySessionTerrainInput(driver, dig, dig.m_command.m_world);
        PPR_TEST_ASSERT(stale_build and not stale_build->has_value());
        PPR_TEST_ASSERT(stale_dig and not *stale_dig);

        auto undisplayed_build = build;
        auto undisplayed_dig = dig;
        undisplayed_build.m_world = 20u;
        undisplayed_dig.m_command.m_world = world;
        const auto hidden_build = applySessionBuildOrder(driver, undisplayed_build, 19u);
        const auto hidden_dig = applySessionTerrainInput(driver, undisplayed_dig, world + 1u);
        PPR_TEST_ASSERT(hidden_build and not hidden_build->has_value());
        PPR_TEST_ASSERT(hidden_dig and not *hidden_dig);
        PPR_TEST_ASSERT(driver.terrainBrushObservation().m_held_stroke == 0u);
        PPR_TEST_ASSERT(driver.errandCount() == errands and driver.digTotal() == dug);
        PPR_TEST_ASSERT(driver.tickCount() == 0u and driver.captureReady());
        const auto after = driver.grid().getCell({32u, 32u});
        PPR_TEST_ASSERT(
            after and after->m_element == before->m_element and after->m_temperature == before->m_temperature);
    };

    PPR_UNIT_TEST (particle_orders_ignore_stale_and_hidden_worlds_and_report_unavailable_runtime) {
        colony::test_fixture::AuthoredFixture authored;
        colony::ColonyDriver driver;
        PPR_DEFER {
            PPR_TEST_ASSERT(not driver.shutdown());
        };
        PPR_TEST_ASSERT(not authored.initialize(driver, {.m_agent_count = 1u, .m_world_generation = 20u}));
        driver.setPaused(true);

        const auto before = driver.grid().getCell({32u, 32u});
        PPR_TEST_ASSERT(before.has_value());
        const auto particle_count = driver.particleCount();
        const auto errands = driver.errandCount();
        const auto dug = driver.digTotal();
        for (const auto kind: {colony::EParticleToolKind::spawn, colony::EParticleToolKind::destroy}) {
            SessionParticleOrder order{
                19u,
                {.m_x_m = 12.0, .m_y_m = 12.0, .m_radius_m = 2.0, .m_count = 1u, .m_material = 1u, .m_kind = kind}};
            const auto stale = applySessionParticleOrder(driver, order, 20u);
            PPR_TEST_ASSERT(stale and not *stale);

            order.m_world = 20u;
            const auto hidden = applySessionParticleOrder(driver, order, 19u);
            PPR_TEST_ASSERT(hidden and not *hidden);

            // The authored CPU fixture deliberately has no resident runtime.
            // A current delivery must expose that absence, never silently edit.
            const auto unavailable = applySessionParticleOrder(driver, order, 20u);
            PPR_TEST_ASSERT(not unavailable and unavailable.error() == std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(driver.captureReady() and driver.paused());
            PPR_TEST_ASSERT(driver.particleCount() == particle_count and driver.tickCount() == 0u);
            PPR_TEST_ASSERT(driver.errandCount() == errands and driver.digTotal() == dug);
        }

        const auto after = driver.grid().getCell({32u, 32u});
        PPR_TEST_ASSERT(
            after and after->m_element == before->m_element and after->m_temperature == before->m_temperature);
    };

    // ------------------------------------------------------------------
    // owned particle-tool delivery and retry
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (particle_orders_keep_owned_parameters_through_delivery_and_retry) {
        SessionService service;
        SessionParticleOrder spawn{
            7u, {.m_x_m = 12.5,
                    .m_y_m = 20.5,
                    .m_radius_m = 3.5,
                    .m_count = 17u,
                    .m_material = 4u,
                    .m_kind = colony::EParticleToolKind::spawn}};
        auto destroy = spawn;
        destroy.m_command.m_kind = colony::EParticleToolKind::destroy;
        destroy.m_command.m_radius_m = 6.0;
        PPR_TEST_ASSERT(not service.post(spawn));
        PPR_TEST_ASSERT(not service.deferTool(destroy, kToolServiceTime));

        spawn.m_world = 99u;
        spawn.m_command.m_count = 4096u;
        destroy.m_command.m_radius_m = 1.0;
        {
            auto batch = service.beginService(kToolServiceTime);
            PPR_TEST_ASSERT(batch.has_value());
            PPR_DEFER {
                service.endService();
            };
            PPR_TEST_ASSERT(batch->m_deliveries.size() == 2u);
            const auto &delivered = std::get<SessionParticleOrder>(batch->m_deliveries[0u]);
            const auto &retried = std::get<SessionParticleOrder>(batch->m_deliveries[1u]);
            PPR_TEST_ASSERT(delivered.m_world == 7u and delivered.m_command.m_count == 17u);
            PPR_TEST_ASSERT(delivered.m_command.m_x_m == 12.5 and delivered.m_command.m_y_m == 20.5);
            PPR_TEST_ASSERT(delivered.m_command.m_radius_m == 3.5 and delivered.m_command.m_material == 4u);
            PPR_TEST_ASSERT(delivered.m_command.m_kind == colony::EParticleToolKind::spawn);
            PPR_TEST_ASSERT(retried.m_world == 7u and retried.m_command.m_kind == colony::EParticleToolKind::destroy);
            PPR_TEST_ASSERT(retried.m_command.m_radius_m == 6.0);

            PPR_TEST_ASSERT(not service.deferTool(retried, kToolServiceTime));
        }

        PPR_TEST_ASSERT(service.retriesPending());
        service.stopControls();
        PPR_TEST_ASSERT(not service.retriesPending());
        PPR_TEST_ASSERT(service.post(spawn) == std::errc::operation_canceled);
        PPR_TEST_ASSERT(not service.close());
    };

    // ------------------------------------------------------------------
    // build-order rejection and retry budget
    // ------------------------------------------------------------------

    [[nodiscard]] bool footprintIsVacuum(const sim::ChunkGrid &grid, const colony::Footprint &print) {
        for (u32 y = 0u; y < print.m_height; ++y) {
            for (u32 x = 0u; x < print.m_width; ++x) {
                const auto cell = grid.getCell({print.m_min.m_x + x, print.m_min.m_y + y});
                if (not cell or cell->m_element != 0u) {
                    return false;
                }
            }
        }
        return true;
    }

    /// The authored landing carves vacuum around the start, so a metre-aligned
    /// 3x3 destination exists within a few metres of the spawn.
    [[nodiscard]] std::optional<colony::Footprint> findVacuumFootprint(
        const sim::ChunkGrid &grid, const float x_m, const float y_m, const u32 radius_m) {
        const auto origin_x = static_cast<u32>(std::max(x_m, 0.0f));
        const auto origin_y = static_cast<u32>(std::max(y_m, 0.0f));
        for (u32 step_y = 0u; step_y <= radius_m * 2u; ++step_y) {
            for (u32 step_x = 0u; step_x <= radius_m * 2u; ++step_x) {
                const colony::Footprint print{
                    .m_min = {.m_x = (origin_x + step_x) * 3u, .m_y = (origin_y + step_y) * 3u},
                    .m_width = 3u,
                    .m_height = 3u};
                if (footprintIsVacuum(grid, print)) {
                    return print;
                }
            }
        }
        return std::nullopt;
    }

    /// The fixture creates exactly one agent. It is the only transient occupant
    /// a session test can place and move without a resident matter runtime.
    [[nodiscard]] sim::Entity soleAgent(colony::ColonyDriver &driver) {
        sim::Entity found{};
        for (const auto &[entity, agent]: driver.registry().view<colony::Agent>()) {
            (void) agent;
            found = entity;
        }
        return found;
    }

    /// Authored world plus one liquid particle seeded in a vacuum tile near the
    /// spawn. The restored driver owns that snapshot as its CPU matter inventory.
    struct ParticleSeed {
        std::optional<colony::PreparedWorld> m_world{};
        sim::MatterParticleSnapshot m_particles{};
        sim::GlobalCellPos m_tile{};
        sim::GlobalCellPos m_cell{};
    };

    [[nodiscard]] std::error_code prepareParticleWorld(
        const colony::test_fixture::AuthoredFixture &authored, ParticleSeed &seed) {
        auto world = authored.prepare(17u, 31u);
        PPR_RETURN_ERROR_ON_FAIL(SessionWaitFixture, world);

        const auto &start = world->generated().m_start;
        const auto tile = findVacuumFootprint(
            world->grid(), static_cast<float>(start.m_spawn_x_m), static_cast<float>(start.m_spawn_y_m), 3u);
        PPR_RETURN_ERROR_ON_FAIL(
            SessionWaitFixture,
            tile.has_value() ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));

        const auto *const water = world->catalog().findMaterial("water");
        PPR_RETURN_ERROR_ON_FAIL(
            SessionWaitFixture,
            water != nullptr ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));

        seed.m_tile = tile->m_min;
        seed.m_cell = {tile->m_min.m_x + 1u, tile->m_min.m_y + 1u};
        const double x_m = (static_cast<double>(seed.m_cell.m_x) + 0.5) * colony::kFineCellMetres;
        const double y_m = (static_cast<double>(seed.m_cell.m_y) + 0.5) * colony::kFineCellMetres;
        Array<sim::MatterParticle> rows;
        rows.push_back(
            {.m_id = 1u,
                .m_x_m = x_m,
                .m_y_m = y_m,
                .m_volume_m3 = 0.1,
                .m_mass_kg = 0.1,
                .m_temperature_k = 293.0,
                .m_bulk_density_kg_m3 = 1.0,
                .m_material = water->m_numeric_id,
                .m_phase = sim::EGenerationMatter::liquid});

        seed.m_particles.m_next_id = 2u;
        seed.m_particles.m_chunks.push_back(
            {sim::chunkOf(seed.m_cell), std::make_shared<const Array<sim::MatterParticle>>(std::move(rows))});
        seed.m_world = std::move(*world);
        return {};
    }

    PPR_UNIT_TEST (build_retries_coalesce_only_matching_actions_and_materials) {
        SessionService service;
        const SessionBuildOrder wall{
            7u, {.m_min = {3u, 4u}, .m_width = 1u, .m_height = 1u, .m_element = 1u}, colony::EBuildAction::wall};
        auto lamp = wall;
        lamp.m_action = colony::EBuildAction::lamp;
        auto other_wall = wall;
        other_wall.m_footprint.m_element = 2u;

        for (const auto &order: {wall, lamp, wall, other_wall}) {
            PPR_TEST_ASSERT(not service.deferTool(order, kToolServiceTime));
        }

        const auto batch = service.beginService(kToolServiceTime);
        PPR_TEST_ASSERT(batch and batch->m_deliveries.size() == 3u);
        PPR_TEST_ASSERT(std::get<SessionBuildOrder>(batch->m_deliveries[0u]) == wall);
        PPR_TEST_ASSERT(std::get<SessionBuildOrder>(batch->m_deliveries[1u]) == lamp);
        PPR_TEST_ASSERT(std::get<SessionBuildOrder>(batch->m_deliveries[2u]) == other_wall);
        service.endService();

        PPR_TEST_ASSERT(not service.retriesPending());
        PPR_TEST_ASSERT(not service.close());
    };

    PPR_UNIT_TEST (world_gesture_claims_one_button_and_releases_camera_input_on_cancel) {
        GameTools tools;
        auto &left = tools.m_actions[GameTools::kToolPressAction];
        auto &right = tools.m_actions[GameTools::kToolSecondaryAction];
        auto &cursor = tools.m_actions[GameTools::kToolCursorAction];

        left = std::make_unique<InputAction>("primary", EInputValueType::digital, EInputActionFlags::none);
        right = std::make_unique<InputAction>("secondary", EInputValueType::digital, EInputActionFlags::none);
        cursor = std::make_unique<InputAction>("cursor", EInputValueType::axis_2d, EInputActionFlags::none);

        constexpr sim::GlobalCellPos cell{3u, 4u};
        tools.m_ui_state.m_tool = colony::EColonyTool::build_lamp;
        tools.m_window_focused = false;
        PPR_TEST_ASSERT(not tools.beginGesture(EMouseButton::left, 7u, 1u, cell, false));
        PPR_TEST_ASSERT(not left->hasConsumeInput() and not cursor->hasConsumeInput());

        tools.m_window_focused = true;
        PPR_TEST_ASSERT(not tools.beginGesture(EMouseButton::right, 7u, 1u, cell, true));
        PPR_TEST_ASSERT(tools.beginGesture(EMouseButton::left, 7u, 1u, cell, false));
        PPR_TEST_ASSERT(left->hasConsumeInput() and cursor->hasConsumeInput() and not right->hasConsumeInput());
        PPR_TEST_ASSERT(not tools.beginGesture(EMouseButton::left, 8u, 1u, cell, false));
        PPR_TEST_ASSERT(tools.heldIn(7u) and not tools.heldIn(8u));

        tools.clearGesture();
        PPR_TEST_ASSERT(not tools.releaseBuild(7u, cell) and not tools.heldButton());
        PPR_TEST_ASSERT(not left->hasConsumeInput() and not cursor->hasConsumeInput());

        tools.m_ui_state.m_tool = colony::EColonyTool::terrain_add;
        PPR_TEST_ASSERT(not tools.beginGesture(EMouseButton::right, 7u, 0u, {}, false));
        PPR_TEST_ASSERT(tools.beginGesture(EMouseButton::right, 7u, 0u, {}, true));
        PPR_TEST_ASSERT(right->hasConsumeInput() and cursor->hasConsumeInput() and not left->hasConsumeInput());

        tools.clearGesture();
        PPR_TEST_ASSERT(not right->hasConsumeInput() and not cursor->hasConsumeInput());
    };

    PPR_UNIT_TEST (identical_build_gestures_keep_independent_deadlines_and_results) {
        GameTools tools;
        SessionService service;

        tools.m_ui_state.m_tool = colony::EColonyTool::build_wall;
        const auto place = [&] {
            constexpr sim::GlobalCellPos cell{3u, 4u};
            PPR_TEST_ASSERT(tools.beginGesture(EMouseButton::left, 7u, 1u, cell, false));
            const auto order = tools.releaseBuild(7u, cell);
            tools.clearGesture();
            return order;
        };

        const auto first = place();
        PPR_TEST_ASSERT(first and not service.deferTool(*first, kToolServiceTime));

        const auto second = place();
        const auto later = kToolServiceTime + kToolRetryExpiry;
        PPR_TEST_ASSERT(second and not service.deferTool(*second, later));
        PPR_TEST_ASSERT(not service.deferTool(*first, later));

        const auto batch = service.beginService(later + std::chrono::milliseconds{1});
        const auto expired = service.takeExpiredTools();
        PPR_TEST_ASSERT(batch and batch->m_deliveries.size() == 1u and expired.size() == 1u);
        PPR_TEST_ASSERT(std::get<SessionBuildOrder>(expired.front()) == *first);
        PPR_TEST_ASSERT(std::get<SessionBuildOrder>(batch->m_deliveries.front()) == *second);
        PPR_TEST_ASSERT(*first != *second);

        const auto &notice = tools.m_ui_state.m_notice;
        PPR_TEST_ASSERT(notice.visible() and notice.m_pending_interaction == second->m_interaction);

        auto foreign = *second;
        ++foreign.m_world;
        tools.reportBuild(foreign, 7u, std::make_error_code(std::errc::file_exists));
        tools.reportBuild(*first, 7u, std::make_error_code(std::errc::timed_out));
        PPR_TEST_ASSERT(not notice.m_error and notice.m_pending_interaction == second->m_interaction);

        tools.reportBuild(*second, 7u, {}, true);
        PPR_TEST_ASSERT(not notice.m_error and notice.m_text.contains("queued"));
        const auto accepted = notice.m_text;

        tools.reportBuild(*first, 7u, std::make_error_code(std::errc::timed_out));
        PPR_TEST_ASSERT(not notice.m_error and notice.m_text == accepted);
        tools.reportBuild(*second, 7u, std::make_error_code(std::errc::file_exists));
        PPR_TEST_ASSERT(not notice.m_error and notice.m_text == accepted);

        service.endService();
        PPR_TEST_ASSERT(not service.retriesPending() and not service.close());

        for (const auto world: {0u, 7u, 8u}) {
            const auto pending = place();
            PPR_TEST_ASSERT(pending and notice.visible());
            const auto outcome = world == 7u ? std::errc::operation_canceled : std::errc::timed_out;
            tools.reportBuild(*pending, world, std::make_error_code(outcome));
            PPR_TEST_ASSERT(not notice.visible() and not notice.m_error);
        }
    };

    PPR_UNIT_TEST (permanently_rejected_build_order_is_not_retained) {
        colony::test_fixture::AuthoredFixture authored;
        colony::ColonyDriver driver;
        PPR_DEFER {
            PPR_TEST_ASSERT(not driver.shutdown());
        };
        PPR_TEST_ASSERT(not authored.initialize(driver, {.m_agent_count = 1u, .m_world_generation = 20u}));
        const u64 world = driver.worldGeneration();

        const auto *const pose = driver.registry().get<sim::BodyState>(soleAgent(driver));
        PPR_TEST_ASSERT(pose != nullptr);
        const auto print = findVacuumFootprint(driver.grid(), pose->m_x, pose->m_y, 3u);
        PPR_TEST_ASSERT(print.has_value());

        // Completed terrain in one destination cell can never become vacuum by
        // waiting, so the whole order is a permanent rejection.
        PPR_TEST_ASSERT(not driver.grid().setCell(
            {print->m_min.m_x + 1u, print->m_min.m_y + 1u}, {driver.boundaryMaterial(), 300.0f}));

        SessionService service;
        const SessionBuildOrder order{world, *print, colony::EBuildAction::wall};
        PPR_TEST_ASSERT(not service.post(order));
        const auto errands = driver.errandCount();

        {
            auto batch = service.beginService(kToolServiceTime);
            PPR_TEST_ASSERT(batch and batch->m_deliveries.size() == 1u);
            PPR_DEFER {
                service.endService();
            };
            const auto placed = applySessionBuildOrder(
                driver, std::get<SessionBuildOrder>(batch->m_deliveries[0u]), world);
            PPR_TEST_ASSERT(not placed);
            PPR_TEST_ASSERT(placed.error() != std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(placed.error() == std::errc::file_exists);
            PPR_TEST_ASSERT(driver.errandCount() == errands);
        }

        // The host acks and drops a non-busy rejection: nothing waits for the
        // next service and no budget is consumed.
        PPR_TEST_ASSERT(not service.retriesPending());
        PPR_TEST_ASSERT(service.takeExpiredTools().empty());

        // A second delivery through a fresh batch reaches the same verdict and
        // is not silently applied.
        PPR_TEST_ASSERT(not service.post(order));
        {
            auto batch = service.beginService(kToolServiceTime);
            PPR_TEST_ASSERT(batch and batch->m_deliveries.size() == 1u);
            PPR_DEFER {
                service.endService();
            };
            const auto again = applySessionBuildOrder(
                driver, std::get<SessionBuildOrder>(batch->m_deliveries[0u]), world);
            PPR_TEST_ASSERT(not again and again.error() == std::errc::file_exists);
            PPR_TEST_ASSERT(driver.errandCount() == errands);
        }

        PPR_TEST_ASSERT(not service.retriesPending());
        PPR_TEST_ASSERT(not service.close());
    };

    PPR_UNIT_TEST (valid_build_order_still_places_once) {
        colony::test_fixture::AuthoredFixture authored;
        colony::ColonyDriver driver;
        PPR_DEFER {
            PPR_TEST_ASSERT(not driver.shutdown());
        };
        PPR_TEST_ASSERT(not authored.initialize(driver, {.m_agent_count = 1u, .m_world_generation = 20u}));
        const u64 world = driver.worldGeneration();

        auto *const pose = driver.registry().get<sim::BodyState>(soleAgent(driver));
        PPR_TEST_ASSERT(pose != nullptr);
        const auto print = findVacuumFootprint(driver.grid(), pose->m_x, pose->m_y, 3u);
        PPR_TEST_ASSERT(print.has_value());

        // Keep the actor clear so only the destination decides.
        *pose = {static_cast<float>(print->m_min.m_x) / 3.0f + 5.0f, pose->m_y};

        SessionService service;
        const SessionBuildOrder order{world, *print, colony::EBuildAction::wall};
        const auto errands = driver.errandCount();
        const auto placed = applySessionBuildOrder(driver, order, world);
        PPR_TEST_ASSERT(placed and placed->has_value());
        PPR_TEST_ASSERT(driver.errandCount() == errands + 1u);

        // The errand owns the destination but has written nothing yet; complete
        // it the way advanceErrands does before the single-shot replay.
        auto *const errand = driver.registry().get<colony::BuildErrand>(**placed);
        PPR_TEST_ASSERT(errand != nullptr);
        const auto *const basalt = authored.m_catalog->findMaterial("basalt");
        PPR_TEST_ASSERT(basalt != nullptr);
        PPR_TEST_ASSERT(errand->m_print.m_element == basalt->m_numeric_id);
        for (u32 y = 0u; y < print->m_height; ++y) {
            for (u32 x = 0u; x < print->m_width; ++x) {
                PPR_TEST_ASSERT(not driver.grid().setCell(
                    {print->m_min.m_x + x, print->m_min.m_y + y}, {driver.boundaryMaterial(), 300.0f}));
            }
        }

        errand->m_progress = errand->m_total;

        const auto replay = applySessionBuildOrder(driver, order, world);
        PPR_TEST_ASSERT(not replay and replay.error() == std::errc::file_exists);
        PPR_TEST_ASSERT(driver.errandCount() == errands + 1u);
        PPR_TEST_ASSERT(not service.retriesPending());
        PPR_TEST_ASSERT(not service.close());
    };

    PPR_UNIT_TEST (lamp_build_order_resolves_the_authored_material_and_progresses) {
        colony::test_fixture::AuthoredFixture authored{true};
        colony::ColonyDriver driver;
        PPR_DEFER {
            PPR_TEST_ASSERT(not driver.shutdown());
        };
        PPR_TEST_ASSERT(not authored.initialize(driver, {.m_agent_count = 1u, .m_world_generation = 20u}));
        const u64 world = driver.worldGeneration();

        const auto *const lamp = authored.m_catalog->findMaterial("showcase_amber_lamp");
        PPR_TEST_ASSERT(lamp != nullptr and lamp->m_phase == colony::EMaterialPhase::solid);
        PPR_TEST_ASSERT(driver.buildMaterial(colony::EBuildAction::lamp) == lamp->m_numeric_id);

        GameTools tools;
        tools.m_ui_state.m_tool = colony::EColonyTool::build_lamp;
        PPR_TEST_ASSERT(tools.buildPreview(driver).m_material == lamp->m_display_name);

        auto *const pose = driver.registry().get<sim::BodyState>(soleAgent(driver));
        PPR_TEST_ASSERT(pose != nullptr);
        const auto tile = findVacuumFootprint(driver.grid(), pose->m_x, pose->m_y, 3u);
        PPR_TEST_ASSERT(tile.has_value());

        // Keep the actor clear so only the raw-cell destination decides.
        *pose = {static_cast<float>(tile->m_min.m_x) / 3.0f + 5.0f, pose->m_y};

        // A click-sized lamp is one raw cell, not a metre-aligned tile.
        const colony::Footprint print{.m_min = tile->m_min, .m_width = 1u, .m_height = 1u};
        const SessionBuildOrder order{world, print, colony::EBuildAction::lamp};
        const auto errands = driver.errandCount();
        const auto placed = applySessionBuildOrder(driver, order, world);
        PPR_TEST_ASSERT(placed and placed->has_value());
        PPR_TEST_ASSERT(driver.errandCount() == errands + 1u);

        auto *const errand = driver.registry().get<colony::BuildErrand>(**placed);
        PPR_TEST_ASSERT(errand != nullptr);
        PPR_TEST_ASSERT(errand->m_print.m_solid and errand->m_print.m_element == lamp->m_numeric_id);
        PPR_TEST_ASSERT(errand->m_total == 1u and errand->m_progress == 0u);

        // The lamp uses the ordinary errand path: one build step writes it.
        colony::Pathfinder finder{};
        Array<sim::ChunkPos> touched{};
        PPR_TEST_ASSERT(not colony::advanceErrands(
            driver.grid(), driver.registry(), finder, touched, colony::kErrandCellsPerTick, authored.m_catalog.get()));
        PPR_TEST_ASSERT(errand->m_progress == errand->m_total);
        const auto cell = driver.grid().getCell(print.m_min);
        PPR_TEST_ASSERT(cell and cell->m_element == lamp->m_numeric_id);
    };

    PPR_UNIT_TEST (occupied_lamp_placement_is_a_permanent_rejection) {
        colony::test_fixture::AuthoredFixture authored{true};
        colony::ColonyDriver driver;
        PPR_DEFER {
            PPR_TEST_ASSERT(not driver.shutdown());
        };
        PPR_TEST_ASSERT(not authored.initialize(driver, {.m_agent_count = 1u, .m_world_generation = 20u}));
        const u64 world = driver.worldGeneration();

        const auto *const pose = driver.registry().get<sim::BodyState>(soleAgent(driver));
        PPR_TEST_ASSERT(pose != nullptr);
        const auto tile = findVacuumFootprint(driver.grid(), pose->m_x, pose->m_y, 3u);
        PPR_TEST_ASSERT(tile.has_value());

        // Completed terrain in the lamp's only destination can never become
        // vacuum by waiting: a permanent rejection, never a retry.
        PPR_TEST_ASSERT(not driver.grid().setCell(tile->m_min, {driver.boundaryMaterial(), 300.0f}));

        const colony::Footprint print{.m_min = tile->m_min, .m_width = 1u, .m_height = 1u};
        const SessionBuildOrder order{world, print, colony::EBuildAction::lamp};
        const auto errands = driver.errandCount();
        const auto placed = applySessionBuildOrder(driver, order, world);
        PPR_TEST_ASSERT(not placed);
        PPR_TEST_ASSERT(placed.error() != std::errc::device_or_resource_busy);
        PPR_TEST_ASSERT(placed.error() == std::errc::file_exists);
        PPR_TEST_ASSERT(driver.errandCount() == errands);
    };

    PPR_UNIT_TEST (lamp_without_authored_content_is_a_non_retryable_rejection) {
        colony::test_fixture::AuthoredFixture authored;
        colony::ColonyDriver driver;
        PPR_DEFER {
            PPR_TEST_ASSERT(not driver.shutdown());
        };
        PPR_TEST_ASSERT(not authored.initialize(driver, {.m_agent_count = 1u, .m_world_generation = 20u}));

        const auto *const pose = driver.registry().get<sim::BodyState>(soleAgent(driver));
        PPR_TEST_ASSERT(pose != nullptr);
        const auto tile = findVacuumFootprint(driver.grid(), pose->m_x, pose->m_y, 3u);
        PPR_TEST_ASSERT(tile.has_value());
        const auto errands = driver.errandCount();

        const auto binding = driver.buildMaterial(colony::EBuildAction::lamp);
        PPR_TEST_ASSERT(not binding and binding.error() == std::errc::no_such_file_or_directory);

        GameTools tools;
        tools.m_ui_state.m_tool = colony::EColonyTool::build_lamp;
        const auto preview = tools.buildPreview(driver);
        PPR_TEST_ASSERT(preview.m_material.empty() and preview.m_reason[0] != '\0');

        const auto placed = driver.placeBuild(
            colony::EBuildAction::lamp, {.m_min = tile->m_min, .m_width = 1u, .m_height = 1u});
        PPR_TEST_ASSERT(not placed);
        PPR_TEST_ASSERT(placed.error() != std::errc::device_or_resource_busy);
        PPR_TEST_ASSERT(placed.error() == std::errc::no_such_file_or_directory);
        PPR_TEST_ASSERT(driver.errandCount() == errands);
    };

    PPR_UNIT_TEST (build_orders_reject_a_footprint_that_covers_a_particle) {
        colony::test_fixture::AuthoredFixture authored{true};
        colony::ColonyDriver driver;
        PPR_DEFER {
            PPR_TEST_ASSERT(not driver.shutdown());
        };

        ParticleSeed seed;
        PPR_TEST_ASSERT(not prepareParticleWorld(authored, seed));
        PPR_TEST_ASSERT(seed.m_world.has_value());

        const colony::ColonyDriverDesc desc{
            .m_seed = 17u,
            .m_tick_hz = 60u,
            .m_agent_count = 1u,
            .m_world_generation = 31u,
            .m_world_edge = seed.m_world->grid().edge()};
        sim::Registry registry;
        PPR_TEST_ASSERT(not colony::registerColonyComponents(registry));
        const auto snapshot = sim::captureFull(seed.m_world->grid(), registry, desc.m_seed);
        PPR_TEST_ASSERT(snapshot.has_value());

        auto matter = colony::makeMatterState(
            seed.m_particles, colony::kFineCellMetres, colony::kReferenceThicknessMetres, colony::kMatterGravityY,
            desc.m_world_generation, seed.m_world->grid().edge());
        PPR_TEST_ASSERT(matter.has_value());
        matter->m_identity.m_terrain_revision = 1u;

        PPR_TEST_ASSERT(not driver.initRestored(
            desc, std::move(*seed.m_world), *snapshot, seed.m_particles, std::move(*matter), 0u, false, std::nullopt));
        const u64 world = driver.worldGeneration();
        const auto errands = driver.errandCount();

        // The particle's native cell lies in the lamp footprint: a permanent,
        // non-busy rejection that records nothing and never defers a terrain
        // edit on a later frame.
        const SessionBuildOrder lamp_order{
            world, {.m_min = seed.m_cell, .m_width = 1u, .m_height = 1u}, colony::EBuildAction::lamp};
        const auto lamp = applySessionBuildOrder(driver, lamp_order, world);
        PPR_TEST_ASSERT(not lamp and lamp.error() == std::errc::file_exists);
        PPR_TEST_ASSERT(driver.errandCount() == errands);
        PPR_TEST_ASSERT(not driver.takeEditRejection());

        // Repeating the order keeps the same one-shot verdict instead of
        // becoming a retryable busy.
        const auto repeated = applySessionBuildOrder(driver, lamp_order, world);
        PPR_TEST_ASSERT(not repeated and repeated.error() == std::errc::file_exists);
        PPR_TEST_ASSERT(driver.errandCount() == errands);
        PPR_TEST_ASSERT(not driver.takeEditRejection());

        // Walls share the clearance rule.
        const SessionBuildOrder wall_order{
            world, {.m_min = seed.m_tile, .m_width = 3u, .m_height = 3u, .m_element = driver.boundaryMaterial()},
            colony::EBuildAction::wall};
        const auto wall = applySessionBuildOrder(driver, wall_order, world);
        PPR_TEST_ASSERT(not wall and wall.error() == std::errc::file_exists);
        PPR_TEST_ASSERT(driver.errandCount() == errands);
        PPR_TEST_ASSERT(not driver.takeEditRejection());
    };

    PPR_UNIT_TEST (stuck_transient_busy_is_dropped_after_budget) {
        colony::test_fixture::AuthoredFixture authored;
        colony::ColonyDriver driver;
        PPR_DEFER {
            PPR_TEST_ASSERT(not driver.shutdown());
        };
        PPR_TEST_ASSERT(not authored.initialize(driver, {.m_agent_count = 1u, .m_world_generation = 20u}));
        const u64 world = driver.worldGeneration();

        auto *const pose = driver.registry().get<sim::BodyState>(soleAgent(driver));
        PPR_TEST_ASSERT(pose != nullptr);
        const auto print = findVacuumFootprint(driver.grid(), pose->m_x, pose->m_y, 3u);
        PPR_TEST_ASSERT(print.has_value());

        // An actor standing in the destination is a genuine transient busy.
        *pose = {
            static_cast<float>(print->m_min.m_x) / 3.0f + 0.5f, static_cast<float>(print->m_min.m_y) / 3.0f + 0.5f};
        const auto errands = driver.errandCount();

        SessionService service;
        const SessionBuildOrder order{world, *print, colony::EBuildAction::wall};
        const auto blocked = applySessionBuildOrder(driver, order, world);
        PPR_TEST_ASSERT(not blocked and blocked.error() == std::errc::device_or_resource_busy);
        PPR_TEST_ASSERT(not service.deferTool(order, kToolServiceTime));

        // The first service is still inside the budget: the order is delivered
        // again and re-deferred exactly as the host would.
        const auto first_service = kToolServiceTime + std::chrono::milliseconds{400};
        {
            auto batch = service.beginService(first_service);
            PPR_TEST_ASSERT(batch and batch->m_deliveries.size() == 1u);
            PPR_DEFER {
                service.endService();
            };
            const auto retried = applySessionBuildOrder(
                driver, std::get<SessionBuildOrder>(batch->m_deliveries[0u]), world);
            PPR_TEST_ASSERT(not retried and retried.error() == std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(not service.deferTool(order, first_service));
        }

        PPR_TEST_ASSERT(service.retriesPending());
        PPR_TEST_ASSERT(service.takeExpiredTools().empty());

        // Past the expiry the stuck order is dropped instead of injected, so the
        // 1 ms retry deadline can no longer spin the pump.
        const auto expired_at = kToolServiceTime + std::chrono::milliseconds{2000};
        {
            auto batch = service.beginService(expired_at);
            PPR_TEST_ASSERT(batch and batch->m_deliveries.empty());
            PPR_DEFER {
                service.endService();
            };

            auto expired = service.takeExpiredTools();
            PPR_TEST_ASSERT(expired.size() == 1u);
            const auto &dropped = std::get<SessionBuildOrder>(expired[0u]);
            PPR_TEST_ASSERT(dropped.m_world == world);
            PPR_TEST_ASSERT(dropped.m_footprint == *print);
        }

        PPR_TEST_ASSERT(not service.retriesPending());
        PPR_TEST_ASSERT(service.takeExpiredTools().empty());
        PPR_TEST_ASSERT(driver.errandCount() == errands);
        PPR_TEST_ASSERT(not service.close());
    };

    PPR_UNIT_TEST (transient_busy_still_applies_when_the_destination_clears) {
        colony::test_fixture::AuthoredFixture authored;
        colony::ColonyDriver driver;
        PPR_DEFER {
            PPR_TEST_ASSERT(not driver.shutdown());
        };
        PPR_TEST_ASSERT(not authored.initialize(driver, {.m_agent_count = 1u, .m_world_generation = 20u}));
        const u64 world = driver.worldGeneration();

        auto *const pose = driver.registry().get<sim::BodyState>(soleAgent(driver));
        PPR_TEST_ASSERT(pose != nullptr);
        const auto print = findVacuumFootprint(driver.grid(), pose->m_x, pose->m_y, 3u);
        PPR_TEST_ASSERT(print.has_value());

        *pose = {
            static_cast<float>(print->m_min.m_x) / 3.0f + 0.5f, static_cast<float>(print->m_min.m_y) / 3.0f + 0.5f};
        const auto errands = driver.errandCount();

        SessionService service;
        const SessionBuildOrder order{world, *print, colony::EBuildAction::wall};
        const auto blocked = applySessionBuildOrder(driver, order, world);
        PPR_TEST_ASSERT(not blocked and blocked.error() == std::errc::device_or_resource_busy);
        PPR_TEST_ASSERT(not service.deferTool(order, kToolServiceTime));
        PPR_TEST_ASSERT(service.retriesPending());

        // The actor steps out well before the budget expires.
        *pose = {pose->m_x + 5.0f, pose->m_y + 5.0f};

        const auto next_service = kToolServiceTime + std::chrono::milliseconds{500};
        {
            auto batch = service.beginService(next_service);
            PPR_TEST_ASSERT(batch and batch->m_deliveries.size() == 1u);
            PPR_DEFER {
                service.endService();
            };
            const auto placed = applySessionBuildOrder(
                driver, std::get<SessionBuildOrder>(batch->m_deliveries[0u]), world);
            PPR_TEST_ASSERT(placed and placed->has_value());
            PPR_TEST_ASSERT(driver.errandCount() == errands + 1u);
        }

        // Success resolves the retry: nothing is re-deferred and nothing expires.
        PPR_TEST_ASSERT(not service.retriesPending());
        PPR_TEST_ASSERT(service.takeExpiredTools().empty());
        PPR_TEST_ASSERT(not service.close());
    };
}

namespace pP::game::tests {
    // ------------------------------------------------------------------
    // session-service registration
    // ------------------------------------------------------------------

    const UnitTest session_service = UnitTest::Named("session_service") / [](UnitTest::IRun &_) {
        _.recurse({
            detail::terrain_toolbar_waits_for_presentation_and_scopes_failures_to_one_action,
            detail::presentation_tracks_identity_and_rejects_stale_samples,
            detail::scene_handoff_expires_without_credit_and_redraws_only_the_same_release,
            detail::presentation_counts_returns_independently_of_updates_and_drops,
            detail::session_startup_collects_once_and_leaves_later_requests_to_their_owner,
            detail::session_shutdown_requires_execution_of_the_outstanding_request,
            detail::empty_delivery_turn_allows_ready_runtime_collection,
            detail::world_upload_retains_busy_header_and_settles_one_matching_result,
            detail::world_upload_failed_preparation_requires_renderer_cancellation,
            detail::world_upload_waits_for_activation_and_preserves_cancellation_during_append,
            detail::world_latency_matches_first_return_and_independent_fence_drain,
            detail::session_pacing_batches_game_time_and_excludes_paused_time,
            detail::retained_workshop_selection_follows_bundle_authority,
            detail::playable_capture_waits_for_first_present_ack_and_closed_progress,
            detail::grid_consumption_matches_generation_and_defers_receipts_until_driver_return,
            detail::retained_presentation_matches_current_activation_without_consuming_staging,
            detail::world_transition_cancel_before_preparation_restores_the_retained_pause,
            detail::world_transition_admission_freezes_selection_and_cancellation_cannot_roll_back,
            detail::pending_owner_extracts_acknowledgments_and_close_without_mutation_overtaking,
            detail::session_acknowledgments_skip_consumed_results_and_isolate_pumped_arrivals,
            detail::lane_pump_defers_owned_ack_and_ordered_controls_until_next_service,
            detail::acknowledged_precommit_error_releases_service_and_preserves_pumped_arrivals,
            detail::blocked_tool_retries_do_not_make_fresh_service_immediately_due,
            detail::terminal_control_stop_retains_acknowledgments_until_receiver_close,
            detail::stale_build_and_dig_orders_never_touch_replacement_driver,
            detail::particle_orders_ignore_stale_and_hidden_worlds_and_report_unavailable_runtime,
            detail::particle_orders_keep_owned_parameters_through_delivery_and_retry,
            detail::build_retries_coalesce_only_matching_actions_and_materials,
            detail::world_gesture_claims_one_button_and_releases_camera_input_on_cancel,
            detail::identical_build_gestures_keep_independent_deadlines_and_results,
            detail::permanently_rejected_build_order_is_not_retained,
            detail::valid_build_order_still_places_once,
            detail::lamp_build_order_resolves_the_authored_material_and_progresses,
            detail::occupied_lamp_placement_is_a_permanent_rejection,
            detail::lamp_without_authored_content_is_a_non_retryable_rejection,
            detail::build_orders_reject_a_footprint_that_covers_a_particle,
            detail::stuck_transient_busy_is_dropped_after_budget,
            detail::transient_busy_still_applies_when_the_destination_clears,
        });
    };

    const UnitTest &gameSessionServiceTests() noexcept {
        return session_service;
    }
}
