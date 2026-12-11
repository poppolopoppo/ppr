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
import :scene.camera;

import engine.core;
import engine.math;
import engine.rhi;
import std;

namespace pP {
    PPR_DECLARE_LOG_CATEGORY(Editor)

    // ------------------------------------------------------------------
    // scene preparation
    // ------------------------------------------------------------------

    Expected<bool> ApplicationEditor::prepareScene_(RenderAttempt &attempt, SceneAttempt &scene) {
        const auto &request = attempt.m_request;
        if (auto *const trace = frameTrace()) {
            trace->lane(traceScene_(attempt, scene, "stageA", "prepare", scene.m_grid.m_raster));
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(Editor, validateSceneInputs_(request));
        attempt.m_scene_inputs_active = true;
        const auto *const released = std::get_if<GridPass::ReleasedSceneFacts>(&scene.m_source);
        auto &device = m_lane_rhi_service->getDevice();
        scene.m_lighting = {
            .m_active_elapsed = request.m_packet->m_active_elapsed,
            .m_sky_hour = request.m_sky_hour,
            .m_cell_size_m = request.m_cell_size_m,
            .m_lighting = request.m_lighting,
        };

        {
            const hal::ProfileScope scope_frame_prepare{"PPR.Frame.PrepareRender"};
            const CpuObservationScope cpu_staging{attempt.m_clock, attempt.m_cpu.m_staging};
            if (released) {
                scene.m_world = released->m_world;
                scene.m_coverage = released->m_coverage_revision;
            } else {
                const auto staged = stageLiveInputs_(attempt, scene.m_staging, device);
                PPR_RETURN_UNEXPECTED_ON_FAIL(Editor, staged);
                if (not *staged) {
                    return false;
                }

                scene.m_world = m_grid_pass->activeWorldIdentity();
                scene.m_coverage = m_active_coverage_world == scene.m_world ? m_active_coverage_revision : 0u;
            }

            if (request.m_coverage_revision and attempt.m_result.m_grid_stage_applied) {
                scene.m_coverage = std::max(scene.m_coverage, *request.m_coverage_revision);
            }

            const auto &lighting = released ? released->m_lighting : scene.m_lighting;
            const auto targets = beginSceneTargets_(attempt, scene, device, lighting.m_cell_size_m);
            PPR_RETURN_UNEXPECTED_ON_FAIL(Editor, targets);
            if (not *targets) {
                return false;
            }

            const auto updated = updateScenePasses_(request, lighting.m_lighting);
            if (updated) {
                discardUnsubmittedStages_();
                return std::unexpected(updated);
            }
        }

        attempt.m_result.m_grid_staged_tiles = m_grid_pass->stagedTileCount();
        attempt.m_result.m_grid_cached_tiles = m_grid_pass->cachedTileCount();
        return true;
    }

    Expected<bool> ApplicationEditor::stageLiveInputs_(
        RenderAttempt &attempt, GridPass::SceneStaging &staging, rhi::IDevice &device) {
        const auto &request = attempt.m_request;
        const auto &grid = request.m_grid_stage;
        auto &result = attempt.m_result;
        Renderer &renderer = getRenderer();
        const auto actor_stage = m_triangle_pass->stageSceneActors(
            request.m_triangle_stage, not grid.m_retain_content or grid.m_update_actors_on_retained_terrain,
            renderer.completedFenceValue());
        if (actor_stage == std::errc::device_or_resource_busy) {
            result.m_dropped = true;
            result.m_drop_reason = ERenderFrameDrop::stage_capacity;
            return false;
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(Editor, actor_stage);

        const hal::ProfileScope scope_uploads{"App.Editor.PrepareUploads"};
        const CpuObservationScope cpu_uploads{attempt.m_clock, attempt.m_cpu.m_uploads};
        const auto staged = m_grid_pass->stageLiveScene(grid, device, renderer.completedFenceValue());
        PPR_RETURN_UNEXPECTED_ON_FAIL(Editor, staged);
        staging = *staged;
        result.m_grid_staging_applied = staging.m_applied;
        result.m_grid_stage_applied = staging.m_applied and staging.m_uploaded;
        return staging.m_ready;
    }

    Expected<bool> ApplicationEditor::beginSceneTargets_(
        RenderAttempt &attempt, const SceneAttempt &scene, rhi::IDevice &device, const float cell_size) {
        const auto &request = attempt.m_request;
        auto &result = attempt.m_result;
        auto &renderer = getRenderer();

        const auto &tuning = request.m_grid_tuning;
        const auto *const released = std::get_if<GridPass::ReleasedSceneFacts>(&scene.m_source);
        std::optional<ReconstructionPass::SceneInputs::RepeatableInterface> repeatable;
        if (released) {
            repeatable = ReconstructionPass::SceneInputs::RepeatableInterface{
                .m_actors = released->m_actors,
                .m_lighting = released->m_lighting.m_lighting,
                .m_grid_tuning = std::bit_cast<std::array<u32, 12u>>(tuning),
                .m_sky_hour = released->m_lighting.m_sky_hour};
        }

        const ReconstructionPass::SceneInputs history_inputs{
            .m_repeatable_interface = repeatable,
            .m_released_scene = released ? released->m_stamp : ReleasedSceneStamp{},
            .m_coverage_revision = scene.m_coverage,
            .m_cell_size_m = cell_size,
            .m_backdrop_world_z = m_grid_pass->backdropReceiverZ(),
            .m_shading =
                {.m_refraction_strength = tuning.m_refraction_strength,
                    .m_subsurface_strength = tuning.m_subsurface_strength,
                    .m_dispersion_strength = tuning.m_dispersion_strength,
                    .m_rim_reach = tuning.m_rim_reach,
                    .m_scene = request.m_scene},
        };
        const auto scene_begin = m_reconstruction->beginFrame(
            device, scene.m_camera, scene.m_grid, scene.m_world, request.m_packet->m_render_camera_cut,
            renderer.completedFenceValue(), not request.m_msaa_upsampling, history_inputs, true);
        if (scene_begin == std::errc::device_or_resource_busy) {
            traceSceneCapacity_(attempt, scene, "scene_output", scene.m_grid.m_raster, scene_begin);
            result.m_dropped = true;
            result.m_drop_reason = ERenderFrameDrop::stage_capacity;
            return false;
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(Editor, scene_begin);

        const auto post_begin = m_post_process->beginFrame(
            device, scene.m_grid.m_resolved, scene.m_world, renderer.completedFenceValue(), request.m_post, true);
        if (post_begin) {
            m_reconstruction->discardUnsubmitted();
            if (post_begin == std::errc::device_or_resource_busy) {
                result.m_dropped = true;
                result.m_drop_reason = ERenderFrameDrop::stage_capacity;
                traceSceneCapacity_(attempt, scene, "post_output", scene.m_grid.m_resolved, post_begin);
                return false;
            }

            return std::unexpected(post_begin);
        }

        return true;
    }

    std::error_code ApplicationEditor::updateScenePasses_(
        const RenderFrameRequest &request, const WorldLightingControls &lighting) {
        const CameraSnapshot &scene_camera = m_reconstruction->sceneCamera();
        const auto triangle_update = m_triangle_pass->update(request.m_packet->m_delta_time, scene_camera);
        if (triangle_update) {
            return triangle_update;
        }

        const bool spatial_msaa = m_reconstruction->sceneTexture().getDesc().sampleCount ==
                                  ReconstructionPass::kSampleCount;
        const auto sampling = m_reconstruction->committedSamplingState();
        const float3 ambient_irradiance = unpackLightingColor(lighting.m_ambient_color) * lighting.m_ambient_intensity;
        const auto grid_update = m_grid_pass->update(
            request.m_packet->m_delta_time, scene_camera, spatial_msaa, m_reconstruction->materialGradientScale(),
            GridPass::packSamplingKey(sampling.m_phase, sampling.m_history_usable, sampling.m_cycle),
            ambient_irradiance, m_reconstruction->sceneWindowViewport(), request.m_grid_tuning);
        if (grid_update) {
            return grid_update;
        }

        return resolveStageAttachments_();
    }

    // ------------------------------------------------------------------
    // stage A: scene submission and publication
    // ------------------------------------------------------------------

    void ApplicationEditor::executeSceneStage_(RenderAttempt &attempt, SceneAttempt &scene) {
        const CameraSnapshot scene_camera = m_reconstruction->sceneCamera();
        const PresentationGrid scene_grid = m_reconstruction->effectiveGrid();
        const auto *const released = std::get_if<GridPass::ReleasedSceneFacts>(&scene.m_source);
        const rhi::Viewport viewport = rhi::Viewport::fromSize(
            static_cast<float>(scene_grid.m_raster.x), static_cast<float>(scene_grid.m_raster.y));
        const rhi::ScissorRect scissor = rhi::ScissorRect::fromSize(
            safe_narrowing(scene_grid.m_raster.x), safe_narrowing(scene_grid.m_raster.y));

        // DrawSubmission borrows these through synchronous encode.
        RenderPipelineSignature signature{};
        GridPass::ParticleLayerRaster particle_raster{};
        bool split_scene = false;
        const auto content_draw = [&](const DrawContext &context) -> std::error_code {
            signature = context.m_render_pipeline_key;
            split_scene = attempt.m_request.m_scene.m_particles and
                          (m_grid_pass->particleSurfaceClassAdmitted(EGridParticleDrawClass::opaque) or
                              m_grid_pass->particleSurfaceClassAdmitted(EGridParticleDrawClass::optical));
            PPR_RETURN_ERROR_ON_FAIL(Editor, drawSceneContent_(context, attempt, released));
            return split_scene ? std::error_code{} : drawSceneTransparency_(context, attempt);
        };
        DrawSubmission draws{string_literal{std::in_place, "scene.content"}, content_draw};
        draws.m_viewport = viewport;
        draws.m_scissor = scissor;

        auto *const motion = m_reconstruction->sceneMotionView();
        if (motion) {
            m_reconstruction->stageMotionBaseline(m_reconstruction->stagedMotionReference().m_serial);
        }

        auto *const particle_motion = motion and attempt.m_request.m_scene.m_particles
                                          ? &m_reconstruction->stagedParticleMotionFrame()
                                          : nullptr;
        auto preparation = ERenderPreparation::ready;
        const auto prepare = [&](const PreRenderContext &context) -> PreRenderResult {
            const CpuObservationScope cpu_prepare{attempt.m_clock, attempt.m_cpu.m_grid_prepare};
            const hal::ProfileScope scope_prepare{"Scene.Prepare"};
            context.m_encoder.pushDebugGroup("Scene.Prepare", {});
            PPR_DEFER {
                context.m_encoder.popDebugGroup();
            };

            auto &renderer = getRenderer();
            const auto prepared = m_grid_pass->prepareScene(
                context, scene_camera, viewport, scissor, scene.m_lighting,
                renderer.sceneGpuRange(EGpuSceneRange::lighting),
                renderer.sceneGpuRange(EGpuSceneRange::particle_prepare),
                released ? nullptr : &attempt.m_request.m_grid_stage, scene.m_staging,
                released ? &released->m_stamp : nullptr, attempt.m_lighting_armed, particle_raster, particle_motion);
            if (not prepared) {
                return prepared.error();
            }

            preparation = *prepared;
            return preparation;
        };
        const std::array scene_colors{
            rhi::RenderPassColorAttachment{.view = m_scene_color_view, .clearValue = {0.1f, 0.1f, 0.2f, 1.0f}},
            rhi::RenderPassColorAttachment{.view = motion, .clearValue = {0.0f, 0.0f, 0.0f, 0.0f}}};
        rhi::RenderPassDepthStencilAttachment scene_depth{};
        scene_depth.view = &m_reconstruction->sceneDepthView();
        scene_depth.depthClearValue = 1.0f;
        scene_depth.depthStoreOp = rhi::StoreOp::Store; // B reads the per-sample depth.

        rhi::RenderPassDesc desc{};
        desc.colorAttachments = scene_colors.data();
        desc.colorAttachmentCount = motion ? 2u : 1u;
        desc.depthStencilAttachment = &scene_depth;

        const auto finalize = [&](const PreRenderContext &context) -> std::error_code {
            const hal::ProfileScope scope_finalize{"Scene.Finalize"};
            context.m_encoder.pushDebugGroup("Scene.Finalize", {});
            PPR_DEFER {
                context.m_encoder.popDebugGroup();
            };

            if (attempt.m_reject_prepared_scene) {
                PPR_RETURN_ERROR_ON_FAIL(Editor, std::make_error_code(std::errc::resource_unavailable_try_again));
            }

            if (split_scene) {
                const auto snapshot = [&] {
                    const hal::ProfileScope scope{"Scene.OpaqueDepthSnapshot"};
                    return m_reconstruction->snapshotOpaqueDepth(context);
                }();
                PPR_RETURN_ERROR_ON_FAIL(Editor, snapshot);

                auto colors = scene_colors;
                for (auto &color: std::span{colors}.first(desc.colorAttachmentCount)) {
                    color.loadOp = rhi::LoadOp::Load;
                }

                auto depth = scene_depth;
                depth.depthLoadOp = rhi::LoadOp::Load;
                auto resumed = desc;
                resumed.colorAttachments = colors.data();
                resumed.depthStencilAttachment = &depth;
                const auto wait_for_fence = [&](const FenceCompletionValue value) {
                    return context.m_wait_for_fence(value);
                };
                std::optional<std::array<rhi::ITextureView *, 2u>> layers;
                if (particle_motion and particle_motion->m_snapshot) {
                    const auto prepared_layers = [&] {
                        const hal::ProfileScope scope{"Scene.ParticleUnderlaySnapshot"};
                        return m_reconstruction->prepareParticleLayers(context);
                    }();
                    PPR_RETURN_ERROR_ON_FAIL(Editor, prepared_layers);
                    layers = *prepared_layers;
                }

                if (layers) {
                    const std::array attachments{
                        colors[0], colors[1], rhi::RenderPassColorAttachment{.view = (*layers)[0]},
                        rhi::RenderPassColorAttachment{.view = (*layers)[1]}};
                    auto layer_desc = resumed;
                    layer_desc.colorAttachments = attachments.data();
                    layer_desc.colorAttachmentCount = static_cast<u32>(attachments.size());
                    auto *const layer_pass = context.m_encoder.beginRenderPass(layer_desc);
                    PPR_RETURN_ERROR_ON_FAIL(
                        Editor, layer_pass ? std::error_code{} : std::make_error_code(std::errc::io_error));
                    PPR_DEFER {
                        layer_pass->end();
                    };

                    auto layer_signature = signature;
                    layer_signature.m_color_format_count = static_cast<u8>(attachments.size());
                    layer_signature.m_color_formats[2] = rhi::Format::RGBA32Uint;
                    layer_signature.m_color_formats[3] = rhi::Format::RGBA32Uint;
                    const RenderPipelineKey key{layer_signature};
                    const DrawContext draw{
                        context.m_device, *layer_pass, key, viewport, scissor, scene_grid.m_raster,
                        context.m_completed_fence_value, wait_for_fence};
                    PPR_RETURN_ERROR_ON_FAIL(Editor, drawSceneParticles_(draw, attempt, particle_raster, **snapshot));
                }

                auto *const pass = context.m_encoder.beginRenderPass(resumed);
                PPR_RETURN_ERROR_ON_FAIL(Editor, pass ? std::error_code{} : std::make_error_code(std::errc::io_error));
                PPR_DEFER {
                    pass->end();
                };

                const RenderPipelineKey key{signature};
                const DrawContext draw{
                    context.m_device, *pass, key, viewport, scissor, scene_grid.m_raster,
                    context.m_completed_fence_value, wait_for_fence};
                if (not layers) {
                    PPR_RETURN_ERROR_ON_FAIL(Editor, drawSceneParticles_(draw, attempt, particle_raster, **snapshot));
                }

                PPR_RETURN_ERROR_ON_FAIL(Editor, drawSceneTransparency_(draw, attempt));
            }

            return attempt.m_lighting_armed ? m_grid_pass->finalizeWorldLighting(context) : std::error_code{};
        };

        if (m_grid_pass->slabActive()) {
            std::ignore = m_grid_pass->takeSlabWorkCounts();
            attempt.m_slab_work_armed = true;
        }

        submitSceneStage_(
            attempt, scene, desc, draws, PreRenderCallback{prepare}, PostRenderCallback{finalize}, preparation);
        publishSceneReceipt_(attempt, scene);
    }

    void ApplicationEditor::submitSceneStage_(
        RenderAttempt &attempt, SceneAttempt &scene, const rhi::RenderPassDesc &desc, const DrawSubmission &draw,
        const PreRenderCallback prepare, const PostRenderCallback finalize, const ERenderPreparation &preparation) {
        const hal::ProfileScope scope_frame_execute{"PPR.Frame.Execute"};
        const CpuObservationScope cpu_surface{attempt.m_clock, attempt.m_cpu.m_surface};
        Renderer &renderer = getRenderer();
        auto &result = attempt.m_result;
        const GpuStageIdentity identity{result.m_frame_id, result.m_surface_generation, kRenderStageScene};
        if (attempt.m_injected_stage == kRenderStageScene) {
            renderer.setInjectedSubmitFailure(true);
        }

        const FenceCompletionValue before = renderer.lastSubmittedFenceValue();
        std::error_code frame_error{};
        try {
            frame_error = renderer.render(
                string_literal{std::in_place, "scene.stage"}, desc, {draw}, prepare, finalize, identity);
        } catch (const std::bad_alloc &) {
            throw;
        } catch (...) {
            frame_error = std::make_error_code(std::errc::state_not_recoverable);
        }

        scene.m_serial = settleSceneStage_(result, before, frame_error);
        if (preparation == ERenderPreparation::deferred) {
            result.m_dropped = true;
            result.m_grid_stage_applied = false;
        }

        traceSceneSubmit_(attempt, scene, preparation);
    }

    void ApplicationEditor::publishSceneReceipt_(const RenderAttempt &attempt, const SceneAttempt &scene) {
        auto &result = attempt.m_result;
        const auto &grid = attempt.m_request.m_grid_stage;
        if (result.m_grid_staging_applied and m_grid_pass->slabActive()) {
            result.m_grid_stage_applied = result.m_grid_stage_applied and scene.m_serial != 0u;
            if (const auto *const publication = grid.slabPublication()) {
                result.m_grid_stage_applied = result.m_grid_stage_applied and
                                              m_grid_pass->slabRevision() == publication->m_revision;
                if (result.m_grid_stage_applied) {
                    result.m_grid_slab_revision = publication->m_revision;
                }
            }
        }

        const auto *const live = std::get_if<LiveAB>(&scene.m_source);
        if (scene.m_serial != 0u and live) {
            m_active_coverage_world = scene.m_world;
            m_active_coverage_revision = scene.m_coverage;
            m_grid_pass->installReleasedScene(
                grid, live->inputs.m_permit.m_boundary, scene.m_staging, scene.m_lighting, scene.m_coverage,
                m_triangle_pass->acceptedActors(), result.m_stages[kRenderStageScene].m_submission);
            mirrorReleasedScene_();
        }
    }

    std::error_code ApplicationEditor::drawSceneContent_(
        const DrawContext &context, const RenderAttempt &attempt, const GridPass::ReleasedSceneFacts *const released) {
        const auto &request = attempt.m_request;
        auto &cpu = attempt.m_cpu;
        const auto *const clock = attempt.m_clock;

        if (request.m_scene.m_background) {
            const CpuObservationScope cpu_draw{clock, cpu.m_grid_draw};
            const auto timing = getRenderer().sceneGpuRange(EGpuSceneRange::background);
            const u64 before = m_grid_pass->encodedCommandCount();
            timing.begin(context.m_pass);
            PPR_DEFER {
                timing.end(context.m_pass, m_grid_pass->encodedCommandCount() != before);
            };
            PPR_RETURN_ERROR_ON_FAIL(Editor, m_grid_pass->renderBackground(context));
        }

        {
            const CpuObservationScope cpu_draw{clock, cpu.m_triangle_draw};
            const u64 before = m_triangle_pass->encodedPlanCount();
            const auto timing = getRenderer().sceneGpuRange(EGpuSceneRange::actors);
            timing.begin(context.m_pass);
            PPR_DEFER {
                timing.end(context.m_pass, m_triangle_pass->encodedPlanCount() != before);
            };
            PPR_RETURN_ERROR_ON_FAIL(Editor, m_triangle_pass->prepare(context.m_device, context.m_render_pipeline_key));
            PPR_RETURN_ERROR_ON_FAIL(
                Editor, m_triangle_pass->renderSceneActors(
                            context, released ? std::optional{released->m_actors} : std::nullopt));
        }

        if (request.m_scene.m_terrain) {
            const CpuObservationScope cpu_draw{clock, cpu.m_grid_draw};
            // Establish opaque depth before either particle class. With
            // strict Less, particles tied with existing depth cannot
            // overwrite it; the optical class never changes depth.
            const hal::ProfileScope scope{"Scene.Materials"};
            context.m_pass.pushDebugGroup("Scene.Materials", {});
            PPR_DEFER {
                context.m_pass.popDebugGroup();
            };
            const auto timing = getRenderer().sceneGpuRange(EGpuSceneRange::terrain);
            const u64 before = m_grid_pass->encodedCommandCount();
            timing.begin(context.m_pass);
            PPR_DEFER {
                timing.end(context.m_pass, m_grid_pass->encodedCommandCount() != before);
            };
            PPR_RETURN_ERROR_ON_FAIL(
                Editor, m_grid_pass->renderGpuIndirect(
                            context, request.m_msaa_upsampling, request.m_scene.m_bicubic_hrc_probes));
        }

        return {};
    }

    std::error_code ApplicationEditor::drawSceneParticles_(
        const DrawContext &context, const RenderAttempt &attempt, const GridPass::ParticleLayerRaster &raster,
        rhi::ITextureView &opaque_depth) {
        const CpuObservationScope cpu_draw{attempt.m_clock, attempt.m_cpu.m_grid_draw};
        const hal::ProfileScope scope{"Scene.Particles"};
        context.m_pass.pushDebugGroup("Scene.Particles", {});
        PPR_DEFER {
            context.m_pass.popDebugGroup();
        };

        const auto *const motion = m_reconstruction->sceneMotionView() ? &m_reconstruction->stagedParticleMotionFrame()
                                                                       : nullptr;
        const auto timing = getRenderer().sceneGpuRange(EGpuSceneRange::solid_liquid);
        const u64 before = m_grid_pass->encodedCommandCount();
        timing.begin(context.m_pass);
        PPR_RETURN_ERROR_ON_FAIL(
            Editor, m_grid_pass->renderParticlesBeforeHable(context, opaque_depth, raster, false, motion));
        const bool drew = m_grid_pass->encodedCommandCount() != before;
        timing.end(context.m_pass, drew);

        if (drew and motion) {
            u32 classes{};
            for (const auto draw_class: {EGridParticleDrawClass::opaque, EGridParticleDrawClass::optical}) {
                if (m_grid_pass->particleSurfaceClassAdmitted(draw_class)) {
                    classes |= 1u << static_cast<u32>(draw_class);
                }
            }

            m_reconstruction->stageParticleDrawnClasses(classes);
        }

        return {};
    }

    std::error_code ApplicationEditor::drawSceneTransparency_(
        const DrawContext &context, const RenderAttempt &attempt) {
        const auto &request = attempt.m_request;
        auto &renderer = getRenderer();
        const CpuObservationScope cpu_draw{attempt.m_clock, attempt.m_cpu.m_grid_draw};
        const auto *const motion = m_reconstruction->sceneMotionView() ? &m_reconstruction->stagedParticleMotionFrame()
                                                                       : nullptr;

        if (request.m_scene.m_terrain) {
            const hal::ProfileScope scope{"Scene.Materials"};
            context.m_pass.pushDebugGroup("Scene.Materials", {});
            PPR_DEFER {
                context.m_pass.popDebugGroup();
            };
            const auto timing = renderer.sceneGpuRange(EGpuSceneRange::transparency);
            const u64 before = m_grid_pass->encodedCommandCount();
            timing.begin(context.m_pass);
            PPR_DEFER {
                timing.end(context.m_pass, m_grid_pass->encodedCommandCount() != before);
            };
            PPR_RETURN_ERROR_ON_FAIL(Editor, m_grid_pass->renderTranslucent(context));
        }

        if (request.m_scene.m_particles) {
            const hal::ProfileScope scope{"Scene.Gas"};
            context.m_pass.pushDebugGroup("Scene.Gas", {});
            PPR_DEFER {
                context.m_pass.popDebugGroup();
            };
            const auto timing = renderer.sceneGpuRange(EGpuSceneRange::gas);
            const u64 before = m_grid_pass->encodedCommandCount();
            timing.begin(context.m_pass);
            PPR_RETURN_ERROR_ON_FAIL(Editor, m_grid_pass->renderGasParticles(context, motion));
            const bool drew = m_grid_pass->encodedCommandCount() != before;
            timing.end(context.m_pass, drew);
            if (drew and m_reconstruction->sceneMotionView()) {
                m_reconstruction->stageParticleDrawnClasses(1u << static_cast<u32>(EGridParticleDrawClass::gas));
            }
        }
        return {};
    }
}
