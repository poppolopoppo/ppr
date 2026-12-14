module;

module engine.app;

import :application_editor;
import :frame.packet;
import :frame.picture_source;
import :frame.render_lane;
import :renderer;
import :renderer.grid_pass;
import :renderer.post_process_pass;
import :renderer.types;

import engine.core;
import engine.math;
import std;

namespace pP {
    // ------------------------------------------------------------------
    // owner frame trace records
    // ------------------------------------------------------------------

    FrameTraceEvent ApplicationEditor::tracePacket_(
        const RenderFrameRequest &request, const char *event, const char *phase, const int2 target) noexcept {
        FrameTraceEvent entry{.m_event = event, .m_phase = phase, .m_target = target};
        request.stampOfferForTrace(entry);
        entry.stamp(*request.m_packet);
        return entry;
    }

    void ApplicationEditor::traceStageSettlement_(FrameTraceEvent &event, const RenderStageResult &stage) noexcept {
        event.m_fence = stage.m_submission;
        event.m_error = stage.m_error.value();
        switch (stage.m_settlement) {
            case FrameSettlement::kRejected: event.m_reason = "rejected"; break;
            case FrameSettlement::kSubmitted: event.m_reason = "submitted"; break;
            case FrameSettlement::kSubmitFailed: event.m_reason = "submit_unknown"; break;
        }
    }

    void ApplicationEditor::traceObsoleteSurface_(const RenderFrameRequest &request) {
        if (auto *const trace = frameTrace()) {
            auto event = tracePacket_(request, "admission", "execute");
            event.m_reason = "obsolete_generation";
            event.m_expected_generation = getRenderer().surfaceGenerationFor(request.m_packet->m_surface_identity);
            trace->lane(event);
        }
    }

    void ApplicationEditor::tracePictureSelection_(const RenderAttempt &attempt, const PreparedPicture &picture) {
        auto *const trace = frameTrace();
        if (not trace) {
            return;
        }

        auto event = tracePacket_(attempt.m_request, "picture", "select", picture.m_desired.m_key.m_grid.m_resolved);
        const auto &decision = picture.m_decision;
        if (not decision) {
            event.m_mode = "no_world";
            switch (decision.error()) {
                case PictureAbsence::Loading: event.m_reason = "loading"; break;
                case PictureAbsence::NoWorld: event.m_reason = "unbound"; break;
                case PictureAbsence::SurfaceOnly: event.m_reason = "surface_only"; break;
                case PictureAbsence::WorldPictureUnavailable:
                    event.m_mode = "none";
                    event.m_reason = "world_picture_unavailable";
                    break;
            }
        } else {
            event.m_reason = "selected";
            if (const auto *const live = std::get_if<LiveAB>(&*decision)) {
                event.m_mode = "live_AB";
                event.m_boundary = live->inputs.m_permit.m_boundary;
            } else if (const auto *const released = std::get_if<ReleasedAB>(&*decision)) {
                event.m_mode = "released_AB";
                event.m_boundary = released->scene.m_stamp.m_content;
            } else {
                const auto &lease = std::get<RetainedB>(*decision).picture;
                event.m_mode = "retained_C";
                event.m_picture.m_slot = lease.slot();
                event.m_picture.m_fence = lease.generation();
            }
        }

        trace->lane(event);
    }

    FrameTraceEvent ApplicationEditor::traceScene_(
        const RenderAttempt &attempt, const SceneAttempt &scene, const char *stage, const char *phase,
        const int2 extent) {
        auto event = tracePacket_(attempt.m_request, stage, phase, extent);
        event.m_generation = attempt.m_result.m_surface_generation;
        if (const auto *const live = std::get_if<LiveAB>(&scene.m_source)) {
            event.m_mode = "live_AB";
            event.m_boundary = live->inputs.m_permit.m_boundary;
        } else {
            event.m_mode = "released_AB";
            event.m_boundary = std::get<GridPass::ReleasedSceneFacts>(scene.m_source).m_stamp.m_content;
        }

        return event;
    }

    void ApplicationEditor::traceSceneCapacity_(
        const RenderAttempt &attempt, const SceneAttempt &scene, const char *phase, const int2 extent,
        const std::error_code error) {
        if (auto *const trace = frameTrace()) {
            auto event = traceScene_(attempt, scene, "admission", phase, extent);
            event.m_reason = "stage_capacity";
            event.m_error = error.value();
            trace->lane(event);
        }
    }

    void ApplicationEditor::traceSceneSubmit_(
        const RenderAttempt &attempt, const SceneAttempt &scene, const ERenderPreparation preparation) {
        if (auto *const trace = frameTrace()) {
            auto event = traceScene_(attempt, scene, "stageA", "submit", scene.m_grid.m_raster);
            traceStageSettlement_(event, attempt.m_result.m_stages[kRenderStageScene]);
            if (preparation == ERenderPreparation::deferred) {
                event.m_reason = "live_inputs_deferred";
            }

            trace->lane(event);
        }
    }

    void ApplicationEditor::traceResolveStage_(
        const RenderAttempt &attempt, const SceneAttempt &scene, const RenderStageResult *const settled) {
        if (auto *const trace = frameTrace()) {
            auto event = traceScene_(attempt, scene, "stageB", settled ? "submit" : "prepare", scene.m_grid.m_resolved);
            event.m_picture = {
                .m_frame = event.m_frame,
                .m_generation = event.m_generation,
                .m_camera = event.m_camera,
                .m_camera_cut = event.m_camera_cut,
                .m_scene_serial = scene.m_serial,
                .m_extent = scene.m_grid.m_resolved,
                .m_slot = m_post_process->outputSlotForTrace(),
            };
            if (settled) {
                traceStageSettlement_(event, *settled);
                event.m_picture.m_fence = settled->m_submission;
                trace->rememberPicture(event.m_picture);
            }

            trace->lane(event);
        }
    }

    void ApplicationEditor::tracePresent_(
        const RenderAttempt &attempt, const PictureReadLease picture, const PostProcessPass::PictureSource &source,
        const RenderStageResult *const settled) {
        if (auto *const trace = frameTrace()) {
            const auto &grid = source.m_key.m_grid;
            auto event = tracePacket_(
                attempt.m_request, "presentC", settled ? "return" : "select",
                settled ? grid.m_window : grid.m_resolved);
            event.m_mode = attempt.m_result.m_scene_source == EFrameSceneSource::retained_c ? "retained" : "fresh";
            event.m_reason = "selected";
            event.m_boundary = source.m_content.m_boundary.value_or(WorldBoundary{});
            event.m_picture.m_slot = picture.slot();
            event.m_picture.m_fence = picture.generation();
            if (const auto *const stamped = trace->picture(picture.slot(), picture.generation())) {
                event.m_picture = *stamped;
            }

            if (settled) {
                event.m_generation = getRenderer().surfaceGenerationFor(attempt.m_request.m_packet->m_surface_identity);
                traceStageSettlement_(event, *settled);
                if (attempt.m_result.m_presented) {
                    event.m_reason = "presented";
                    event.m_acquire_ms = std::chrono::duration<float, std::milli>(attempt.m_cpu.m_acquire).count();
                }
            }

            trace->lane(event);
        }
    }

    void ApplicationEditor::traceNoWorld_(const RenderAttempt &attempt) {
        if (auto *const trace = frameTrace()) {
            const auto &request = attempt.m_request;
            auto event = tracePacket_(request, "presentC", "return", request.m_packet->m_framebuffer_size);
            event.m_mode = "no_world";
            traceStageSettlement_(event, attempt.m_result.m_stages[kRenderStagePresent]);
            trace->lane(event);
        }
    }

    void ApplicationEditor::traceStageCapacity_(
        const RenderFrameRequest &request, const u32 dropped_stage, const std::error_code error) {
        if (auto *const trace = frameTrace()) {
            constexpr std::array phases{"stageA", "stageB", "presentC"};
            auto event = tracePacket_(
                request, "admission", dropped_stage < phases.size() ? phases[dropped_stage] : "execute");
            event.m_reason = "stage_capacity";
            event.m_error = error.value();
            trace->lane(event);
        }
    }
}
