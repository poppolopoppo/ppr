module;

#include "pP/Macros.h"

module engine.app;

import :application_editor;
import :frame.packet;
import :frame.picture_source;
import :frame.render_lane;
import :renderer;
import :renderer.frame_fence;
import :renderer.grid_pass;
import :renderer.post_process_pass;
import :renderer.presentation;
import :renderer.reconstruction_pass;
import :renderer.triangle_pass;
import :renderer.types;
import :renderer.world_lighting_pass;

import engine.core;
import engine.rhi;
import std;

namespace pP {
    PPR_DECLARE_LOG_CATEGORY(Editor)

    // ------------------------------------------------------------------
    // owner frame protocol
    // ------------------------------------------------------------------

    std::error_code ApplicationEditor::executeRenderWork_(
        const RenderFrameRequest &request, RenderFrameResult &result) {
        PPR_RETURN_ERROR_ON_FAIL(
            Editor, request.m_packet ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

        // Consume injection at the owner boundary, including attempts that
        // leave before encoding.
        const auto injected = std::exchange(m_test_stage_failure, std::nullopt);
        const bool reject_scene = std::exchange(m_test_reject_prepared_scene, false);
        const auto claim = claimRenderWork_(request, result);
        PPR_RETURN_ERROR_ON_FAIL(Editor, claim);
        if (not *claim) {
            return {};
        }

        Renderer &renderer = getRenderer();
        renderer.resetGpuWait();
        PPR_DEFER {
            result.m_gpu_wait = renderer.gpuWaitThisFrame();
        };
        PPR_DEFER {
            renderer.finishFrameCommands();
        };
        const auto selected = selectRenderWork_(request, result, **claim);
        PPR_RETURN_ERROR_ON_FAIL(Editor, selected);
        if (not *selected) {
            return {};
        }

        const auto before_encode = request.m_observe_work ? frameWorkCounts_() : FrameWorkCounts{};
        // Always time the render lane split: the Performance concurrency plot
        // needs the sub-scopes even when grid observation is off.
        const ITimerClock *const clock = &observationClock();
        RenderCpuObservations cpu{};
        RenderAttempt attempt{request, result, clock, cpu, result.m_surface_generation, injected, reject_scene};
        const auto &picture = **selected;
        const auto encoded = [&]() -> std::error_code {
            beginRenderAttempt_(attempt);
            PPR_DEFER {
                collectRenderAttempt_(attempt);
            };

            {
                PPR_DEFER {
                    releaseSceneInputs_(attempt);
                };
                auto scene = prepareSelectedScene_(attempt, picture);
                PPR_RETURN_ERROR_ON_FAIL(Editor, scene);
                if (not picture.m_decision and picture.m_decision.error() == PictureAbsence::WorldPictureUnavailable) {
                    result.m_dropped = true;
                    return {};
                }

                if (*scene) {
                    executeSceneStage_(attempt, **scene);
                    if ((**scene).m_serial != 0u) {
                        executeResolveStage_(attempt, **scene, picture.m_desired.m_key);
                    }
                }

                PPR_RETURN_ERROR_ON_FAIL(Editor, executePresentStage_(attempt, picture.m_decision));
            }

            PPR_RETURN_ERROR_ON_FAIL(Editor, finishRenderAttempt_(attempt));
            return {};
        }();

        if (result.m_execution_work) {
            result.m_execution_work->m_encode = frameWorkCounts_() - before_encode;
        }

        PPR_RETURN_ERROR_ON_FAIL(Editor, encoded);
        return {};
    }

    Expected<std::optional<PresentationGrid>> ApplicationEditor::claimRenderWork_(
        const RenderFrameRequest &request, RenderFrameResult &result) {
        const FramePacket &packet = *request.m_packet;
        if (not hasRenderTarget(packet)) {
            return std::nullopt;
        }

        if (getRenderer().isSurfaceWorkObsolete({packet.m_surface_identity, packet.m_surface_generation})) {
            result.m_dropped = true;
            result.m_drop_reason = ERenderFrameDrop::obsolete_surface;
            traceObsoleteSurface_(request);
            return std::nullopt;
        }

        if (const auto *const lane = renderLane()) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(Editor, lane->terminalError());
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(
            Editor, m_post_process and m_reconstruction and m_lane_rhi_service.isValid()
                        ? std::error_code{}
                        : std::make_error_code(std::errc::not_connected));

        const auto grid = makePresentationGrid(packet.m_framebuffer_size, request.m_pixel_scale);
        PPR_RETURN_UNEXPECTED_ON_FAIL(Editor, grid);
        return std::optional{*grid};
    }

    Expected<std::optional<ApplicationEditor::PreparedPicture>> ApplicationEditor::selectRenderWork_(
        const RenderFrameRequest &request, RenderFrameResult &result, const PresentationGrid &grid) {
        Renderer &renderer = getRenderer();
        const FramePacket &packet = *request.m_packet;
        std::optional<PreparedPicture> prepared;
        const auto before_provision = request.m_observe_work ? frameWorkCounts_() : FrameWorkCounts{};
        const auto provision = [&]() -> std::error_code {
            const hal::ProfileScope scope{"PPR.Frame.Provision"};
            const auto admitted = renderer.checkFrameAdmission();
            if (admitted == std::errc::device_or_resource_busy) {
                result.m_dropped = true;
                result.m_drop_reason = ERenderFrameDrop::stage_capacity;
                return {};
            }

            PPR_RETURN_ERROR_ON_FAIL(Editor, admitted);
            PPR_RETURN_ERROR_ON_FAIL(Editor, std::exchange(m_test_provision_failure, std::error_code{}));

            // A rebuild can advance the generation; select against C's
            // validated target.
            const auto surface = renderer.provisionFrameSurface(windowSnapshot_(packet));
            result.m_surface_handle = packet.m_surface_identity;
            result.m_surface_generation = renderer.surfaceGenerationFor(packet.m_surface_identity);
            if (surface == std::errc::device_or_resource_busy) {
                return surface;
            }

            PPR_RETURN_ERROR_ON_FAIL(Editor, surface);

            const SurfaceIdentity target{result.m_surface_handle, result.m_surface_generation};
            const DesiredPicture desired{packet.m_camera, pictureKey_(request, grid, target)};
            prepared.emplace(
                PreparedPicture{desired, selectPictureSource(request.offer(), desired, pictureAvailability_(request))});
            return provisionRenderWork_(request, grid, prepared->m_decision);
        };
        const auto capacity = provision();
        if (request.m_observe_work) {
            result.m_execution_work = RenderFrameResult::ExecutionWork{
                .m_client = request.m_client_work,
                .m_provision = frameWorkCounts_() - before_provision,
            };
        }

        if (capacity == std::errc::device_or_resource_busy and
            renderer.completedFenceValue() < renderer.lastSubmittedFenceValue()) {
            result.m_dropped = true;
            result.m_drop_reason = ERenderFrameDrop::stage_capacity;
            return std::nullopt;
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(Editor, capacity);
        if (result.m_dropped) {
            return std::nullopt;
        }

        return prepared;
    }

    // ------------------------------------------------------------------
    // selected scene inputs
    // ------------------------------------------------------------------

    std::error_code ApplicationEditor::validateSceneInputs_(const RenderFrameRequest &request) {
        PPR_RETURN_ERROR_ON_FAIL(
            Editor, m_lane_rhi_service.isValid() ? std::error_code{} : std::make_error_code(std::errc::not_connected));

        PPR_RETURN_ERROR_ON_FAIL(Editor, validatePostProcessSettings(request.m_post));
        PPR_RETURN_ERROR_ON_FAIL(Editor, validateGridRenderTuning(request.m_grid_tuning));
        PPR_RETURN_ERROR_ON_FAIL(Editor, validateLightingInspectionSettings(request.m_inspection));
        PPR_RETURN_ERROR_ON_FAIL(Editor, validateWorldLightingControls(request.m_lighting));
        PPR_RETURN_ERROR_ON_FAIL(
            Editor, request.m_sky_hour >= -1 and request.m_sky_hour <= 23
                        ? std::error_code{}
                        : std::make_error_code(std::errc::invalid_argument));

        Renderer &renderer = getRenderer();
        auto *const trace = frameTrace();
        const auto record_lighting = [trace](const WorldLightingPass::HrcGpuTiming &timing) noexcept {
            trace->lane(
                FrameTraceEvent{
                    .m_event = "hrc",
                    .m_phase = "completed",
                    .m_mode = timing.m_full_solve ? "cold" : "warm",
                    .m_fence = timing.m_submission,
                    .m_lighting = {
                        .m_projection_ms = timing.m_pairs[WorldLightingPass::kHrcTimingProjection],
                        .m_exposure_ms = timing.m_pairs[WorldLightingPass::kHrcTimingExposure],
                        .m_total_ms = timing.m_pairs[WorldLightingPass::kHrcTimingTotal],
                        .m_stages_ms = timing.m_stages}});
        };

        const auto observer = trace ? std::optional<WorldLightingPass::HrcTimingObserver>{record_lighting}
                                    : std::nullopt;
        const auto lighting_error = m_grid_pass->collectWorldLightingCompleted(
            renderer.completedFenceValue(), observer);
        if (lighting_error) {
            invalidateReleasedScene_();
            m_post_process->invalidateRetainedPicture();
            PPR_RETURN_ERROR_ON_FAIL(Editor, lighting_error);
        }

        PPR_RETURN_ERROR_ON_FAIL(Editor, m_reconstruction->collectCompleted(renderer.completedFenceValue()));
        std::ignore = m_post_process->collectCompleted(renderer.completedFenceValue());
        return {};
    }

    Expected<std::optional<ApplicationEditor::SceneAttempt>> ApplicationEditor::prepareSelectedScene_(
        RenderAttempt &attempt, const PreparedPicture &picture) {
        const auto &decision = picture.m_decision;
        auto &result = attempt.m_result;
        if (m_grid_pass and (not decision or std::holds_alternative<RetainedB>(*decision))) {
            m_grid_pass->reclaimCompleted_(getRenderer().completedFenceValue());
        }

        tracePictureSelection_(attempt, picture);
        if (not decision) {
            return std::nullopt;
        }

        if (std::holds_alternative<RetainedB>(*decision)) {
            result.m_scene_source = EFrameSceneSource::retained_c;
            return std::nullopt;
        }

        std::optional<SceneAttempt> scene;
        if (const auto *const live = std::get_if<LiveAB>(&*decision)) {
            result.m_scene_source = EFrameSceneSource::live_ab;
            scene.emplace(SceneAttempt{picture.m_desired.m_camera, picture.m_desired.m_key.m_grid, *live});
        } else {
            result.m_scene_source = EFrameSceneSource::released_ab;
            const auto &source = std::get<ReleasedAB>(*decision).scene;
            auto backing = m_grid_pass->releasedScene(source.m_stamp);
            if (not backing) {
                result.m_dropped = true;
                return std::nullopt;
            }

            scene.emplace(SceneAttempt{source.m_camera, source.m_grid, std::move(*backing)});
        }

        const auto ready = prepareScene_(attempt, *scene);
        PPR_RETURN_UNEXPECTED_ON_FAIL(Editor, ready);
        if (*ready) {
            return scene;
        }

        return std::nullopt;
    }

    // ------------------------------------------------------------------
    // attempt bookkeeping
    // ------------------------------------------------------------------

    void ApplicationEditor::beginRenderAttempt_(RenderAttempt &attempt) {
        auto &result = attempt.m_result;
        result.m_presented_grid = {};
        result.m_presented_particles.reset();
        result.m_omitted_particles.reset();
        result.m_presented_reconstruction.reset();
        result.m_presented_picture_generation = kFenceValueNone;
        result.m_world_boundary.reset();
        result.m_scene_source.reset();
        result.m_grid_slab_revision = 0u;
        result.m_particle_census.reset();
        result.m_surface_capture_sequence = 0u;
        result.m_stages = {};

        const auto &request = attempt.m_request;
        const auto &packet = *request.m_packet;
        if (attempt.m_clock) {
            attempt.m_cpu.m_frame_id = packet.m_frame_id;
            attempt.m_cpu.m_start = attempt.m_clock->now();
            attempt.m_cpu.m_queued = request.m_queued_at;
        }

        result.m_frame_id = packet.m_frame_id;
        result.m_reservation_epoch = request.m_reservation_epoch;
        result.m_reservation_frame_id = request.m_reservation_frame_id;
        result.m_active_elapsed = packet.m_active_elapsed;
    }

    void ApplicationEditor::collectRenderAttempt_(const RenderAttempt &attempt) {
        auto &result = attempt.m_result;
        PPR_DEFER {
            if (attempt.m_clock) {
                attempt.m_cpu.m_end = attempt.m_clock->now();
                result.m_cpu_observations = attempt.m_cpu;
            }
        };

        if (result.m_submit_possibly_executed) {
            invalidateReleasedScene_();
        }

        Renderer &renderer = getRenderer();
        result.m_gpu_timings = renderer.takeRetiredGpuTimings();
        if (auto *const trace = frameTrace()) {
            const auto &batch = result.m_gpu_timings;
            for (const auto &sample: std::span{batch.m_samples}.first(batch.m_count)) {
                if (sample.m_surface_fence and sample.m_stage) {
                    trace->lane(
                        {.m_event = "fence",
                            .m_phase = "drained",
                            .m_reason = "surface",
                            .m_frame = sample.m_stage->m_frame_id,
                            .m_fence = sample.m_submission,
                            .m_surface_fence = *sample.m_surface_fence});
                }
            }
        }

        if (m_grid_pass) {
            if (const auto hrc = m_grid_pass->lastWorldLightingHrcGpuTiming()) {
                RenderFrameResult::HrcTimingSample sample{};
                sample.m_submission = hrc->m_submission;
                sample.m_stages = hrc->m_stages;
                result.m_hrc_timing = sample;
            }
        }
        const auto frontier = renderer.retirementFrontier();
        for (auto &pending: m_pending_slab_work) {
            if (pending and pending->m_submission <= frontier) {
                result.m_retired_slabs[result.m_retired_slab_count++] = *pending;
                pending.reset();
            }
        }

        if (attempt.m_slab_work_armed) {
            const auto work = m_grid_pass->takeSlabWorkCounts();
            const auto fence = result.m_stages[kRenderStageScene].m_submission;
            const GpuStageIdentity identity{
                result.m_frame_id, attempt.m_prepared_surface_generation, kRenderStageScene};
            SlabWorkSample sample{identity, work, fence};
            result.m_slab_attempt = sample;

            if (fence != kFenceValueNone) {
                if (fence <= frontier) {
                    PPR_ASSERT(result.m_retired_slab_count < result.m_retired_slabs.size());
                    result.m_retired_slabs[result.m_retired_slab_count++] = sample;
                } else {
                    const auto slot = std::ranges::find_if(
                        m_pending_slab_work, [](const auto &entry) { return not entry; });
                    PPR_ASSERT(slot != m_pending_slab_work.end());
                    *slot = sample;
                }
            }
        }

        if (attempt.m_request.m_observe_grid and result.m_scene_source and m_grid_pass) {
            result.m_grid_observations = m_grid_pass->observations();
        }
    }

    void ApplicationEditor::releaseSceneInputs_(const RenderAttempt &attempt) noexcept {
        if (not attempt.m_scene_inputs_active) {
            return;
        }

        if (attempt.m_result.m_stages[kRenderStageScene].m_settlement == FrameSettlement::kRejected) {
            m_triangle_pass->discardSceneActors();
            m_grid_pass->discardLiveScene();
        }

        m_grid_pass->releaseLiveSceneInputs();
    }

    FrameWorkCounts ApplicationEditor::frameWorkCounts_() noexcept {
        const auto gpu = rhi::frameGpuActivity();
        return {
            mem::GPA::allocationCount(), gpu.m_resource_creations, gpu.m_command_encoder_creations,
            gpu.m_completion_waits};
    }
}
