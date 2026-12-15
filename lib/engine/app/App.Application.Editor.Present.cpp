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
import :renderer.types;
import :service.ui;

import engine.core;
import engine.rhi;
import std;

namespace pP {
    PPR_DECLARE_LOG_CATEGORY(Editor)

    // ------------------------------------------------------------------
    // stage C: show the selected picture and native UI
    // ------------------------------------------------------------------

    std::error_code ApplicationEditor::executePresentStage_(RenderAttempt &attempt, const PictureDecision &decision) {
        if (not decision) {
            presentNoWorld_(attempt);
            return {};
        }

        if (const auto *const retained = std::get_if<RetainedB>(&*decision)) {
            PPR_RETURN_ERROR_ON_FAIL(
                Editor, m_post_process->latchPicture(retained->picture)
                            ? std::error_code{}
                            : std::make_error_code(std::errc::state_not_recoverable));
            presentPicture(retained->picture, attempt);
            return {};
        }

        const auto &resolve = attempt.m_result.m_stages[kRenderStageResolve];
        if (resolve.m_settlement != FrameSettlement::kSubmitted) {
            return {};
        }

        const auto picture = m_post_process->latchProducedPicture(resolve.m_submission);
        PPR_RETURN_ERROR_ON_FAIL(
            Editor, picture ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));
        presentPicture(*picture, attempt);
        return {};
    }

    void ApplicationEditor::presentPicture(const PictureReadLease picture, RenderAttempt &attempt) {
        const auto &request = attempt.m_request;
        const auto &packet = *request.m_packet;
        const auto &source = m_post_process->pictureSource(picture);
        tracePresent_(attempt, picture, source, nullptr);

        const auto present_draw = [&](const DrawContext &context) { return m_post_process->present(context, picture); };
        const auto inspect_draw = [&](const DrawContext &context) {
            return m_grid_pass->renderWorldLightingInspection(context, packet.m_camera, request.m_inspection);
        };
        const std::initializer_list<const DrawSubmission> present_draws{
            DrawSubmission{string_literal{std::in_place, "Present.Scene"}, present_draw}};
        const std::initializer_list<const DrawSubmission> inspection_draws{
            DrawSubmission{string_literal{std::in_place, "lighting.inspect"}, inspect_draw}};

        // Retained B does not arm a lighting reader for this frame.
        const bool inspection_active = attempt.m_lighting_armed and
                                       request.m_inspection.m_diagnostic != ELightingDiagnostic::off and
                                       m_grid_pass->inspectionAvailable();
        std::array<SurfaceRenderPass, 3u> passes{};
        passes[0].m_draws = present_draws;
        passes[1].m_surface_color.m_load_op = rhi::LoadOp::Load;
        passes[2].m_surface_color.m_load_op = rhi::LoadOp::Load;
        if (inspection_active) {
            passes[1].m_draws = inspection_draws;
        }

        const bool capture = attempt.m_result.m_scene_source != EFrameSceneSource::retained_c and
                             request.m_capture_final_frame and
                             request.m_surface_capture_sequence > m_frame_capture_attempted_sequence;
        submitPresentPasses_(attempt, {passes.data(), inspection_active ? 3u : 2u}, capture);

        tracePresent_(attempt, picture, source, &attempt.m_result.m_stages[kRenderStagePresent]);
        settlePicturePresent_(attempt, picture, source, inspection_active);
    }

    void ApplicationEditor::presentNoWorld_(RenderAttempt &attempt) {
        SurfaceRenderPass ui_pass{};
        submitPresentPasses_(attempt, {&ui_pass, 1u}, false);
        traceNoWorld_(attempt);
    }

    void ApplicationEditor::settlePicturePresent_(
        RenderAttempt &attempt, const PictureReadLease picture, const PostProcessPass::PictureSource &source,
        const bool inspection_active) {
        const auto &request = attempt.m_request;
        auto &out_result = attempt.m_result;
        const auto &present_stage = out_result.m_stages[kRenderStagePresent];

        if (out_result.m_presented and present_stage.m_settlement == FrameSettlement::kSubmitted) {
            out_result.m_world_boundary = source.m_content.m_boundary;
            out_result.m_presented_grid = source.m_content.m_grid;
            out_result.m_presented_particles = source.m_particles;
            out_result.m_omitted_particles = source.m_omitted_particles;
            out_result.m_presented_reconstruction = source.m_history;
            out_result.m_presented_picture_generation = picture.generation();
            out_result.m_presented_picture_slot = picture.slot();
            out_result.m_presented_camera_revision = source.m_camera_revision;
            out_result.m_presented_camera_cut = source.m_key.m_cut;
            out_result.m_presented_coverage_revision = source.m_coverage_revision;
            out_result.m_presented_lighting_matches_request = source.m_key.m_lighting ==
                                                              PostProcessPass::PictureLighting{
                                                                  request.m_lighting, request.m_sky_hour};
        }

        if (inspection_active and present_stage.m_settlement == FrameSettlement::kSubmitted) {
            m_grid_pass->notifyWorldLightingReadSubmitted(present_stage.m_submission);
            out_result.m_inspection = LightingInspectionStamp{
                .m_settings = request.m_inspection,
                .m_world = source.m_content.m_grid,
                .m_camera_revision = source.m_camera_revision,
                .m_submission = present_stage.m_submission,
            };
        }

        if (present_stage.m_settlement != FrameSettlement::kSubmitFailed) {
            m_post_process->settlePictureRead(picture, present_stage.m_submission);
        }
    }

    void ApplicationEditor::submitPresentPasses_(
        RenderAttempt &attempt, const std::span<SurfaceRenderPass> passes, const bool capture) {
        const auto &request = attempt.m_request;
        auto &out_result = attempt.m_result;
        const FramePacket &packet = *request.m_packet;
        Renderer &renderer = getRenderer();
        const SurfaceIdentity packet_surface{packet.m_surface_identity, out_result.m_surface_generation};
        const auto window_snapshot = windowSnapshot_(packet);

        const auto ui_encode = [&](const DrawContext &context) {
            const CpuObservationScope cpu_ui{attempt.m_clock, attempt.m_cpu.m_ui_draw};
            PPR_ASSERT(m_ui_service != nullptr);
            return m_ui_service->renderDetachedUiFrame(request.m_ui, context);
        };
        const std::initializer_list<const DrawSubmission> ui_draws{
            DrawSubmission{string_literal{std::in_place, "Present.UI"}, ui_encode}};
        passes.back().m_draws = ui_draws;

        PPR_DEFER {
            passes.back().m_draws = {};
        };

        if (attempt.m_injected_stage == kRenderStagePresent) {
            renderer.setInjectedSubmitFailure(true);
        }

        SurfacePresentation presentation{};
        auto &stage = out_result.m_stages[kRenderStagePresent];
        {
            const CpuObservationScope cpu_surface{attempt.m_clock, attempt.m_cpu.m_surface};
            attempt.m_cpu.m_present_start = attempt.m_clock->now();
            try {
                stage.m_error = renderer.renderAndPresent(
                    window_snapshot, passes, packet_surface, presentation,
                    capture ? SurfacePresentation::Readback::optional : SurfacePresentation::Readback::none,
                    GpuStageIdentity{packet.m_frame_id, out_result.m_surface_generation, kRenderStagePresent});
            } catch (const std::bad_alloc &) {
                throw; // The run boundary drains accepted work before fatal propagation.
            } catch (...) {
                stage.m_error = std::make_error_code(std::errc::state_not_recoverable);
            }
        }

        stage.m_submission = presentation.m_submission;
        stage.m_settlement = presentation.m_settlement;
        stage.m_timing_acquired = presentation.m_timing_acquired;
        out_result.m_presented = presentation.m_presented;
        out_result.m_present_return = presentation.m_return;
        attempt.m_cpu.m_acquire = presentation.m_acquire;
        settlePresentStage_(out_result);

        if (not capture) {
            return;
        }

        const auto frame_error = stage.m_error;
        const bool retryable = not frame_error or
                               frame_error == std::errc::resource_unavailable_try_again or
                               frame_error == std::errc::device_or_resource_busy or
                               frame_error == std::errc::operation_would_block;
        if (retryable and not presentation.m_image_acquired and stage.m_settlement == FrameSettlement::kRejected) {
            return; // A transient miss before acquisition leaves the sequence armed.
        }

        m_frame_capture_attempted_sequence = request.m_surface_capture_sequence;
        out_result.m_surface_capture_attempted = true;
        out_result.m_surface_capture_sequence = request.m_surface_capture_sequence;

        out_result.m_surface_pixels = std::move(presentation.m_pixels);
        out_result.m_surface_capture_error = frame_error ? frame_error : presentation.m_readback_error;
        if (not out_result.m_surface_capture_error and
            (not out_result.m_presented or not out_result.m_surface_pixels)) {
            out_result.m_surface_capture_error = std::make_error_code(std::errc::io_error);
        }
    }

    // ------------------------------------------------------------------
    // result aggregation
    // ------------------------------------------------------------------

    std::error_code ApplicationEditor::finishRenderAttempt_(const RenderAttempt &attempt) {
        const auto &request = attempt.m_request;
        auto &out_result = attempt.m_result;
        const auto &packet = *request.m_packet;

        // The aggregate accepted value is the latest accepted stage, retained
        // across a later rejection. A never-attempted or rejected frame keeps
        // kFenceValueNone.
        out_result.m_submit_value = aggregateAcceptedSubmission(out_result.m_stages);
        out_result.m_surface_handle = packet.m_surface_identity;
        out_result.m_surface_generation = getRenderer().surfaceGenerationFor(packet.m_surface_identity);
        if (m_ui_service) {
            out_result.m_ui_font_version_applied = m_ui_service->installedFontVersion();
        }

        // The first failing stage/error remains explicit. Ordinary capacity
        // backpressure is a dropped presentation, never an app failure, and a
        // replaced stage is never retried or committed in place.
        std::error_code stage_failure{};
        for (const RenderStageResult &stage: out_result.m_stages) {
            if (stage.m_error and not stage_failure) {
                stage_failure = stage.m_error;
            }
        }
        if (stage_failure == std::errc::resource_unavailable_try_again or
            stage_failure == std::errc::device_or_resource_busy or
            stage_failure == std::errc::operation_would_block) {
            // A later stage was definitely rejected by ordinary backpressure:
            // earlier accepted stages stand and the frame is not presented.
            // This is a dropped submission stage, distinct from a frame that
            // never had a render target or an obsolete surface claim.
            out_result.m_drop_reason = ERenderFrameDrop::stage_capacity;
            [[maybe_unused]] u32 dropped_stage = kRenderStageCount;
            for (u32 stage = 0u; stage < kRenderStageCount; ++stage) {
                if (out_result.m_stages[stage].m_error == stage_failure) {
                    dropped_stage = stage;
                    break;
                }
            }
            traceStageCapacity_(request, dropped_stage, stage_failure);

            PPR_LOG(
                Editor, info, "dropped frame at stage rejection",
                {
                    {"frame", packet.m_frame_id},
                    {"stage", dropped_stage},
                    {"accepted", out_result.m_submit_value},
                    {"error", stage_failure.message()},
                });
            return default_value_v;
        }
        PPR_RETURN_ERROR_ON_FAIL(Editor, stage_failure);

        return default_value_v;
    }
}
