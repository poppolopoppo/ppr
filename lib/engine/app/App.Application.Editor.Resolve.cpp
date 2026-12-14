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
import :renderer.reconstruction_pass;
import :renderer.types;

import engine.core;
import engine.math;
import engine.rhi;
import std;

namespace pP {
    PPR_DECLARE_LOG_CATEGORY(Editor)

    // ------------------------------------------------------------------
    // stage B: reconstruct and resolve
    // ------------------------------------------------------------------

    PostProcessPass::PictureSource ApplicationEditor::resolvePictureSource_(
        const RenderAttempt &attempt, const SceneAttempt &scene, PostProcessPass::AppliedPictureKey key) {
        const auto *const released = std::get_if<GridPass::ReleasedSceneFacts>(&scene.m_source);
        std::optional<WorldBoundary> boundary;
        auto lighting_publication = attempt.m_result.m_stages[kRenderStageScene].m_submission;
        if (released) {
            boundary = released->m_stamp.m_content;
            key.m_lighting = PostProcessPass::PictureLighting{
                released->m_lighting.m_lighting, released->m_lighting.m_sky_hour};
            lighting_publication = released->m_stamp.m_publication;
        } else if (attempt.m_request.m_grid_stage.m_retain_content or attempt.m_result.m_grid_stage_applied) {
            boundary = std::get<LiveAB>(scene.m_source).inputs.m_permit.m_boundary;
        }

        return {
            .m_content = {boundary, scene.m_world},
            .m_key = key,
            .m_particles = attempt.m_request.m_scene.m_particles
                               ? m_grid_pass->drawnParticleIdentity(released != nullptr)
                               : std::nullopt,
            .m_omitted_particles = boundary and not released
                                       ? m_grid_pass->omittedParticleIdentity(attempt.m_request.m_scene.m_particles)
                                       : std::nullopt,
            .m_lighting_publication = attempt.m_lighting_armed and key.m_lighting ? lighting_publication
                                                                                  : kFenceValueNone,
            .m_presentation_serial = scene.m_serial,
            .m_coverage_revision = scene.m_coverage,
            .m_camera_revision = scene.m_camera.m_revision,
            .m_released_scene = m_grid_pass->releasedSceneStamp(),
            .m_motion_pending = not released and
                                ((attempt.m_request.m_scene.m_particles and m_grid_pass->hasParticleEndpoint()) or
                                    std::ranges::any_of(
                                        attempt.m_request.m_triangle_stage.m_instances,
                                        [](const auto &row) {
                                            return row.m_finish_x != 0.0f or row.m_finish_y != 0.0f;
                                        })),
        };
    }

    void ApplicationEditor::executeResolveStage_(
        RenderAttempt &attempt, const SceneAttempt &scene, const PostProcessPass::AppliedPictureKey &key) {
        const auto &request = attempt.m_request;
        auto &result = attempt.m_result;
        auto &renderer = getRenderer();
        const auto source = resolvePictureSource_(attempt, scene, key);

        const auto prepare = [&](const PreRenderContext &context) -> std::error_code {
            const hal::ProfileScope scope_prepare{"Post.Prepare"};
            context.m_encoder.pushDebugGroup("Post.Prepare", {});
            PPR_DEFER {
                context.m_encoder.popDebugGroup();
            };

            PPR_RETURN_ERROR_ON_FAIL(Editor, m_reconstruction->prepare(context, scene.m_serial));
            return m_post_process->prepare(
                context, m_reconstruction->resolved(), request.m_post, request.m_packet->m_active_elapsed);
        };
        const auto finalize = [&](const PreRenderContext &context) -> std::error_code {
            const hal::ProfileScope scope_finalize{"Post.Finalize"};
            context.m_encoder.pushDebugGroup("Post.Finalize", {});
            PPR_DEFER {
                context.m_encoder.popDebugGroup();
            };

            std::error_code first{};
            PPR_RETAIN_ERROR_ON_FAIL(Editor, first, m_reconstruction->finalize(context));
            PPR_RETAIN_ERROR_ON_FAIL(Editor, first, m_post_process->finalize(context));
            return first;
        };
        const auto draw = [&](const DrawContext &context) { return m_post_process->render(context); };
        const DrawSubmission draws{string_literal{std::in_place, "Post.AgX"}, draw};

        rhi::ITexture &output_texture = m_post_process->outputTexture();
        const CpuObservationScope cpu_surface{attempt.m_clock, attempt.m_cpu.m_surface};
        if (attempt.m_injected_stage == kRenderStageResolve) {
            renderer.setInjectedSubmitFailure(true);
        }

        const FenceCompletionValue before = renderer.lastSubmittedFenceValue();
        traceResolveStage_(attempt, scene, nullptr);
        std::error_code frame_error{};
        try {
            frame_error = renderer.renderToTexture(
                output_texture, {draws}, ColorAttachmentOps{.m_clear_color = float4{0.0f, 0.0f, 0.0f, 1.0f}},
                PreRenderCallback{prepare}, PostRenderCallback{finalize},
                GpuStageIdentity{result.m_frame_id, result.m_surface_generation, kRenderStageResolve});
        } catch (const std::bad_alloc &) {
            throw;
        } catch (...) {
            frame_error = std::make_error_code(std::errc::state_not_recoverable);
        }

        settleResolveStage_(result, before, frame_error, source);
        traceResolveStage_(attempt, scene, &result.m_stages[kRenderStageResolve]);
    }
}
