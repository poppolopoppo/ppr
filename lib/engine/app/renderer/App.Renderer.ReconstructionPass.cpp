module;
#include "pP/Macros.h"
#include <slang.h>
#include <slang-com-ptr.h>
module engine.app;

import :renderer.reconstruction_pass;
import :renderer.frame_fence;
import :renderer.presentation;
import :renderer.types;
import :scene.camera;

import engine.core;
import engine.math;
import engine.rhi;
import engine.shader;
import std;

namespace pP {
    // ReSharper disable once CppUseInternalLinkage
    PPR_DEFINE_LOG_CATEGORY(Reconstruction, debug, none)

    // ------------------------------------------------------------------
    // CPU/GPU constant-buffer ABI
    // ------------------------------------------------------------------

    namespace {
        // The inverse is stage A's actual guarded, jittered raster VP. The
        // History keeps both the last accepted logical VP and its raster VP.
        struct alignas(16) ReconstructionParameters {
            float4x4 m_current_inverse_view_projection{identity_v};
            float4x4 m_previous_view_projection{identity_v};
            int2 m_resolved_extent{0, 0};
            int2 m_scene_crop_origin{0, 0};
            int2 m_backing_extent{0, 0};
            float2 m_previous_jitter{0.0f, 0.0f};
            int2 m_previous_window_extent{0, 0};
            float2 m_jitter{0.0f, 0.0f};
            u32 m_stationary_view{};
            u32 m_previous_pixel_scale{};
            u32 m_history_valid{};
            float m_backdrop_world_z{};
            int2 m_raster_extent{0, 0};
            float m_h{};
            float m_current_eye_z{};
            std::array<float4, 4> m_sample_positions{float4{zero_v}, float4{zero_v}, float4{zero_v}, float4{zero_v}};
            float4x4 m_previous_jittered_view_projection{identity_v};
            u32 m_motion_enabled{};
            u32 m_motion_baseline_matches{};
            float m_previous_eye_z{};
            u32 m_particle_history_valid{};
        };
        static_assert(sizeof(ReconstructionParameters) == 352u);
        static_assert(alignof(ReconstructionParameters) == 16u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_resolved_extent) == 128u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_scene_crop_origin) == 136u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_previous_jitter) == 152u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_previous_window_extent) == 160u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_jitter) == 168u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_stationary_view) == 176u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_previous_pixel_scale) == 180u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_history_valid) == 184u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_backdrop_world_z) == 188u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_raster_extent) == 192u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_h) == 200u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_current_eye_z) == 204u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_sample_positions) == 208u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_previous_jittered_view_projection) == 272u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_motion_enabled) == 336u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_motion_baseline_matches) == 340u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_particle_history_valid) == 348u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_previous_eye_z) == 344u);
        static_assert(sizeof(float4) == 16u);

        [[nodiscard]] rhi::SubresourceRange baseRange() noexcept {
            return {.layer = 0u, .layerCount = 1u, .mip = 0u, .mipCount = 1u};
        }

        [[nodiscard]] slang::TypeLayoutReflection *parameterLayout(
            slang::IModule *const program, const char *const name) noexcept {
            auto *const layout = program->getLayout();
            if (layout == nullptr) {
                return nullptr;
            }

            for (unsigned index = 0u; index < layout->getParameterCount(); ++index) {
                auto *const parameter = layout->getParameterByIndex(index);
                if (std::string_view{parameter->getName()} == name) {
                    return parameter->getTypeLayout()->getElementTypeLayout();
                }
            }

            return nullptr;
        }

        [[nodiscard]] bool hasFieldOffset(
            slang::TypeLayoutReflection *const layout, const char *const name, const u32 offset) noexcept {
            if (layout == nullptr) {
                return false;
            }

            for (unsigned index = 0u; index < layout->getFieldCount(); ++index) {
                auto *const field = layout->getFieldByIndex(index);
                if (std::string_view{field->getName()} == name) {
                    return field->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM) == offset;
                }
            }

            return false;
        }

        [[nodiscard]] std::error_code createProgram(
            rhi::IDevice &device, slang::IModule *const module, const char *const entry,
            rhi::ComPtr<rhi::IShaderProgram> &out) {
            shader::ComPtr<slang::IEntryPoint> entry_point;
            PPR_RETURN_ERROR_ON_FAIL(Reconstruction, module->findEntryPointByName(entry, entry_point.writeRef()));

            slang::IComponentType *components[] = {entry_point.get()};
            rhi::ShaderProgramDesc description{};
            description.linkingStyle = rhi::LinkingStyle::SingleProgram;
            description.slangGlobalScope = module;
            description.slangEntryPoints = components;
            description.slangEntryPointCount = 1u;
            shader::Diagnose diagnostics;
            PPR_RETURN_ERROR_ON_FAIL(
                Reconstruction, device.createShaderProgram(description, out.writeRef(), diagnostics.writeRef()));
            return {};
        }

        [[nodiscard]] std::error_code validateParameterLayout(slang::IModule *const module) {
            auto *const layout = parameterLayout(module, "g_reconstruction");
            const bool size_matches = layout != nullptr and layout->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM) ==
                                                                sizeof(ReconstructionParameters);
            const bool fields_match =
                size_matches and
                hasFieldOffset(
                    layout, "m_resolved_extent", PPR_OFFSETOF(ReconstructionParameters, m_resolved_extent)) and
                hasFieldOffset(
                    layout, "m_scene_crop_origin", PPR_OFFSETOF(ReconstructionParameters, m_scene_crop_origin)) and
                hasFieldOffset(
                    layout, "m_previous_window_extent",
                    PPR_OFFSETOF(ReconstructionParameters, m_previous_window_extent)) and
                hasFieldOffset(
                    layout, "m_previous_jitter", PPR_OFFSETOF(ReconstructionParameters, m_previous_jitter)) and
                hasFieldOffset(layout, "m_jitter", PPR_OFFSETOF(ReconstructionParameters, m_jitter)) and
                hasFieldOffset(
                    layout, "m_stationary_view", PPR_OFFSETOF(ReconstructionParameters, m_stationary_view)) and
                hasFieldOffset(layout, "m_history_valid", PPR_OFFSETOF(ReconstructionParameters, m_history_valid)) and
                hasFieldOffset(
                    layout, "m_backdrop_world_z", PPR_OFFSETOF(ReconstructionParameters, m_backdrop_world_z)) and
                hasFieldOffset(layout, "m_raster_extent", PPR_OFFSETOF(ReconstructionParameters, m_raster_extent)) and
                hasFieldOffset(layout, "m_h", PPR_OFFSETOF(ReconstructionParameters, m_h)) and
                hasFieldOffset(layout, "m_current_eye_z", PPR_OFFSETOF(ReconstructionParameters, m_current_eye_z)) and
                hasFieldOffset(
                    layout, "m_sample_positions", PPR_OFFSETOF(ReconstructionParameters, m_sample_positions)) and
                hasFieldOffset(
                    layout, "m_previous_jittered_view_projection",
                    PPR_OFFSETOF(ReconstructionParameters, m_previous_jittered_view_projection)) and
                hasFieldOffset(layout, "m_motion_enabled", PPR_OFFSETOF(ReconstructionParameters, m_motion_enabled)) and
                hasFieldOffset(
                    layout, "m_motion_baseline_matches",
                    PPR_OFFSETOF(ReconstructionParameters, m_motion_baseline_matches)) and
                hasFieldOffset(layout, "m_previous_eye_z", PPR_OFFSETOF(ReconstructionParameters, m_previous_eye_z)) and
                hasFieldOffset(
                    layout, "m_particle_history_valid",
                    PPR_OFFSETOF(ReconstructionParameters, m_particle_history_valid));

            PPR_RETURN_ERROR_ON_FAIL(
                Reconstruction, fields_match ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
            return {};
        }

        [[nodiscard]] std::error_code configureResolveRoot(
            rhi::IShaderObject &root, const ReconstructionParameters &parameters,
            std::span<const std::pair<const char *, rhi::ITextureView *>> textures) {
            rhi::ShaderCursor cursor{&root};
            rhi::ShaderCursor constants;
            PPR_RETURN_ERROR_ON_FAIL(Reconstruction, cursor["g_reconstruction"].getDereferenced(constants));
            PPR_RETURN_ERROR_ON_FAIL(Reconstruction, constants.setData(&parameters, sizeof(parameters)));
            for (const auto &[name, view]: textures) {
                PPR_RETURN_ERROR_ON_FAIL(Reconstruction, cursor[name].setBinding(rhi::Binding(view)));
            }

            return {};
        }
    }

    // ------------------------------------------------------------------
    // phase and scene camera
    // ------------------------------------------------------------------

    constexpr i32 kSceneGuardLead = 1;
    constexpr i32 kSceneGuardExtra = kSceneGuardLead + 2;

    float2 ReconstructionPass::phaseJitter_(const u32 phase) noexcept {
        const u32 accepted = phase % kPhaseCount;
        return float2{0.5f * static_cast<float>(accepted & 1u), 0.5f * static_cast<float>((accepted >> 1u) & 1u)};
    }

    CameraSnapshot ReconstructionPass::makeSceneCamera_(
        const CameraSnapshot &camera, const PresentationGrid &grid, const float2 jitter,
        const bool pixel_debug) noexcept {
        CameraSnapshot scene = camera;
        scene.m_viewport_size = float2{static_cast<float>(grid.m_raster.x), static_cast<float>(grid.m_raster.y)};

        if (pixel_debug) {
            // Preserve framing. Odd extents can give different axis scales;
            // the larger one keeps particle padding conservative.
            if (camera.m_camera_mode == ECameraProjection::orthographic) {
                const float2 raster_scale = camera.m_viewport_size / scene.m_viewport_size;
                scene.m_ortho_scale = camera.m_ortho_scale * std::max<float>(raster_scale.x, raster_scale.y);
            }

            scene.m_jitter = float2{0.0f, 0.0f};
            scene.m_jittered_projection = scene.m_projection;
            scene.m_jittered_view_projection = scene.m_view_projection;
            scene.m_invert_jittered_view_projection = scene.m_invert_view_projection;
            return scene;
        }

        // The logical window retains its scale and starts one raster texel
        // into the physical scene. Jitter moves only the scene, not history.
        const float scale = 2.0f * static_cast<float>(grid.m_pixel_scale);
        const float raster_x = static_cast<float>(grid.m_raster.x);
        const float raster_y = static_cast<float>(grid.m_raster.y);
        const float ax = static_cast<float>(grid.m_window.x) / (scale * raster_x);
        const float ay = static_cast<float>(grid.m_window.y) / (scale * raster_y);

        float4x4 crop = float4x4::identity();
        crop[0][0] = ax;
        crop[1][1] = ay;
        crop[3][0] = ax - 1.0f + 2.0f * kSceneGuardLead / raster_x;
        crop[3][1] = 1.0f - ay - 2.0f * kSceneGuardLead / raster_y;

        // A positive raster jitter shifts the rendered image right/down.
        const float2 ndc_jitter{2.0f * jitter.x / raster_x, -2.0f * jitter.y / raster_y};
        float4x4 jitter_matrix = float4x4::identity();
        jitter_matrix[3][0] = ndc_jitter.x;
        jitter_matrix[3][1] = ndc_jitter.y;

        scene.m_projection = camera.m_projection * crop;
        scene.m_jittered_projection = scene.m_projection * jitter_matrix;
        scene.m_view_projection = scene.m_view * scene.m_projection;
        scene.m_jittered_view_projection = scene.m_view * scene.m_jittered_projection;
        scene.m_invert_projection = inverse(scene.m_projection);
        scene.m_invert_view_projection = inverse(scene.m_view_projection);
        scene.m_invert_jittered_view_projection = inverse(scene.m_jittered_view_projection);
        scene.m_jitter = ndc_jitter;

        // Grid geometry, the backdrop and the triangle scene consume the same
        // jittered raster, so culling uses that frustum; logical history keeps
        // the unjittered camera.
        scene.m_frustum = makeZeroToOneFrustum(scene.m_jittered_view_projection);
        const float4x4 zero_to_one_vp = scene.m_view_projection * float4x4{
                                                                      float4{1.0f, 0.0f, 0.0f, 0.0f},
                                                                      float4{0.0f, 1.0f, 0.0f, 0.0f},
                                                                      float4{0.0f, 0.0f, 2.0f, 0.0f},
                                                                      float4{0.0f, 0.0f, -1.0f, 1.0f},
                                                                  };
        scene.m_ray_frustum = RayFrustum(zero_to_one_vp);
        return scene;
    }

    // ------------------------------------------------------------------
    // initialization and teardown
    // ------------------------------------------------------------------

    std::error_code ReconstructionPass::initialize(
        IShaderService &shader_service, const std::filesystem::path &content_dir) {
        const safe_ptr<IRhiService> rhi_service = IRhiService::get();
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction,
            rhi_service != nullptr ? std::error_code{} : std::make_error_code(std::errc::not_connected));
        rhi::IDevice &device = rhi_service->getDevice();

        bool initialization_complete = false;
        PPR_DEFER {
            if (not initialization_complete) {
                releaseGpuResources_();
            }
        };

        const auto capabilities = rhi_service->sceneMsaa4Capabilities();
        if (not capabilities.m_standard_sample_locations or
            not capabilities.m_sample_rate_shading or
            not capabilities.m_sampleable_depth) {
            PPR_LOG(
                Reconstruction, error, "4x Hable reconstruction capabilities unavailable",
                {{"standard_sample_locations", capabilities.m_standard_sample_locations},
                    {"sample_rate_shading", capabilities.m_sample_rate_shading},
                    {"sampleable_d32", capabilities.m_sampleable_depth}});
            PPR_RETURN_ERROR_ON_FAIL(Reconstruction, std::make_error_code(std::errc::function_not_supported));
        }

        rhi::FormatSupport support{};
        PPR_RETURN_ERROR_ON_FAIL(Reconstruction, device.getFormatSupport(rhi::Format::RGBA16Float, &support));
        constexpr u32 required = static_cast<u32>(rhi::FormatSupport::Texture) |
                                 static_cast<u32>(rhi::FormatSupport::RenderTarget) |
                                 static_cast<u32>(rhi::FormatSupport::Multisampling) |
                                 static_cast<u32>(rhi::FormatSupport::ShaderLoad) |
                                 static_cast<u32>(rhi::FormatSupport::ShaderUavStore);
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, (static_cast<u32>(support) & required) == required
                                ? std::error_code{}
                                : std::make_error_code(std::errc::function_not_supported));

        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, device.getFormatSupport(RenderPipelineSignature::kSceneMotionFormat, &support));
        constexpr u32 motion_required = required & ~static_cast<u32>(rhi::FormatSupport::ShaderUavStore);
        const bool independent_writes = device.getDeviceType() != rhi::DeviceType::Vulkan or
                                        device.hasFeature("independent-blend-enabled");
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, (static_cast<u32>(support) & motion_required) == motion_required and independent_writes
                                ? std::error_code{}
                                : std::make_error_code(std::errc::function_not_supported));

        PPR_RETURN_ERROR_ON_FAIL(Reconstruction, createPrograms_(shader_service, device, content_dir));

        m_scene_sample_quality = capabilities.m_sample_quality;
        for (u32 index = 0u; index < kSampleCount; ++index) {
            const float2 position = capabilities.m_sample_positions[index];
            m_sample_positions[index] = float4{position.x, position.y, 0.0f, 0.0f};
        }

        m_ready = true;
        initialization_complete = true;

        PPR_LOG(Reconstruction, info, "ReconstructionPass initialized");
        return {};
    }

    std::error_code ReconstructionPass::createPrograms_(
        IShaderService &shader_service, rhi::IDevice &device, const std::filesystem::path &content_dir) {
        shader::SharedModule module{};
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, shader_service.loadModuleFromFile(
                                content_dir / "shaders" / "hable_temporal.slang", "hable_temporal", module.writeRef()));
        PPR_RETURN_ERROR_ON_FAIL(Reconstruction, validateParameterLayout(module.get()));

        const auto create = [&](ResolveKernel &kernel, const char *entry, const char *label) -> std::error_code {
            PPR_RETURN_ERROR_ON_FAIL(Reconstruction, createProgram(device, module.get(), entry, kernel.m_program));

            rhi::ComputePipelineDesc pipeline{};
            pipeline.program = kernel.m_program;
            pipeline.label = label;
            PPR_RETURN_ERROR_ON_FAIL(
                Reconstruction, device.createComputePipeline(pipeline, kernel.m_pipeline.writeRef()));

            return {};
        };
        PPR_RETURN_ERROR_ON_FAIL(Reconstruction, create(m_resolve, "reconstructTemporal", "Hable reconstruction"));
        for (auto &root: m_resolve.m_roots) {
            PPR_RETURN_ERROR_ON_FAIL(
                Reconstruction, device.createRootShaderObject(m_resolve.m_program, root.writeRef()));
        }

        if (device.hasFeature(rhi::Feature::SampledParticleLayers4)) {
            PPR_RETURN_ERROR_ON_FAIL(
                Reconstruction,
                create(m_layered_resolve, "reconstructParticleLayers", "Hable particle reconstruction"));
        }

        return {};
    }

    bool ReconstructionPass::historyMatches_(const SceneSlot &scene) const noexcept {
        return m_history_established and
               m_history_world == scene.m_world and
               m_history_camera_cut == scene.m_camera_cut and
               m_history_grid == scene.m_grid and
               m_history_coverage_revision == scene.m_inputs.m_coverage_revision and
               m_history_shading == scene.m_inputs.m_shading;
    }

    u32 ReconstructionPass::oldestScene_() const noexcept {
        u32 oldest = kFrameRingSlots;
        for (u32 slot = 0u; slot < kFrameRingSlots; ++slot) {
            const u64 serial = m_scenes[slot].m_serial;
            if (serial != 0u and (oldest == kFrameRingSlots or serial < m_scenes[oldest].m_serial)) {
                oldest = slot;
            }
        }

        return oldest;
    }

    bool ReconstructionPass::sceneTexturesMatch_(
        const SceneSlot &slot, const int2 extent, const bool pixel_debug) noexcept {
        return slot.m_color and
               slot.m_pixel_debug == pixel_debug and
               slot.m_effective_grid.m_raster.x == extent.x and
               slot.m_effective_grid.m_raster.y == extent.y;
    }

    std::error_code ReconstructionPass::ensureSceneTextures_(
        rhi::IDevice &device, SceneSlot &slot, const int2 extent, const bool pixel_debug) {
        if (sceneTexturesMatch_(slot, extent, pixel_debug)) {
            return {};
        }

        // The reservation is already fence-complete. Replace the attachments
        // together after creation succeeds, keeping the old slot on failure.
        rhi::TextureDesc scene_description{};
        scene_description.type = pixel_debug ? rhi::TextureType::Texture2D : rhi::TextureType::Texture2DMS;
        scene_description.size = {
            .width = static_cast<u32>(extent.x), .height = static_cast<u32>(extent.y), .depth = 1u};
        scene_description.arrayLength = 1u;
        scene_description.mipCount = 1u;
        scene_description.format = rhi::Format::RGBA16Float;
        scene_description.sampleCount = pixel_debug ? 1u : kSampleCount;
        scene_description.sampleQuality = pixel_debug ? 0u : m_scene_sample_quality;
        scene_description.memoryType = rhi::MemoryType::DeviceLocal;
        scene_description.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::RenderTarget) |
            static_cast<u32>(rhi::TextureUsage::ShaderResource) |
            static_cast<u32>(rhi::TextureUsage::CopySource));
        scene_description.defaultState = rhi::ResourceState::RenderTarget;
        scene_description.label = "reconstruction scene color";
        rhi::ComPtr<rhi::ITexture> color;
        rhi::ComPtr<rhi::ITextureView> color_view;
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction,
            rhi::countFrameResource(device.createTexture(scene_description, nullptr, color.writeRef())));
        PPR_RETURN_ERROR_ON_FAIL(Reconstruction, color->getDefaultView(color_view.writeRef()));

        rhi::TextureDesc depth_description = scene_description;
        depth_description.format = rhi::Format::D32Float;
        depth_description.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::DepthStencil) | static_cast<u32>(rhi::TextureUsage::CopySource));
        if (not pixel_debug) {
            depth_description.usage = static_cast<rhi::TextureUsage>(
                static_cast<u32>(depth_description.usage) | static_cast<u32>(rhi::TextureUsage::ShaderResource));
        }
        depth_description.defaultState = rhi::ResourceState::DepthWrite;
        depth_description.label = "reconstruction scene depth";
        rhi::ComPtr<rhi::ITexture> depth;
        rhi::ComPtr<rhi::ITextureView> depth_view;
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction,
            rhi::countFrameResource(device.createTexture(depth_description, nullptr, depth.writeRef())));
        PPR_RETURN_ERROR_ON_FAIL(Reconstruction, depth->getDefaultView(depth_view.writeRef()));

        rhi::ComPtr<rhi::ITexture> motion;
        rhi::ComPtr<rhi::ITextureView> motion_view;
        if (not pixel_debug) {
            auto description = scene_description;
            description.format = RenderPipelineSignature::kSceneMotionFormat;
            description.label = "reconstruction scene motion";
            PPR_RETURN_ERROR_ON_FAIL(
                Reconstruction, rhi::countFrameResource(device.createTexture(description, nullptr, motion.writeRef())));
            PPR_RETURN_ERROR_ON_FAIL(Reconstruction, motion->getDefaultView(motion_view.writeRef()));
        }

        slot.m_color = std::move(color);
        slot.m_color_view = std::move(color_view);
        slot.m_depth = std::move(depth);
        slot.m_depth_view = std::move(depth_view);
        slot.m_motion = std::move(motion);
        slot.m_motion_view = std::move(motion_view);
        slot.m_opaque_depth_snapshot.setNull();
        slot.m_particle_underlay.setNull();
        slot.m_particle_layers = {};
        slot.m_particle_history = {};
        slot.m_effective_grid.m_raster = extent;
        slot.m_pixel_debug = pixel_debug;
        return {};
    }

    Expected<ReconstructionPass::HistoryResources> ReconstructionPass::createHistory_(
        rhi::IDevice &device, const int2 extent) {
        HistoryResources resources{};
        for (u32 index = 0u; index < resources.m_history.size(); ++index) {
            rhi::TextureDesc history_description{};
            history_description.type = rhi::TextureType::Texture2D;
            history_description.size = {
                .width = static_cast<u32>(extent.x), .height = static_cast<u32>(extent.y), .depth = 1u};
            history_description.arrayLength = 1u;
            history_description.mipCount = 1u;
            history_description.format = rhi::Format::RGBA16Float;
            history_description.sampleCount = 1u;
            history_description.memoryType = rhi::MemoryType::DeviceLocal;
            // Copy flags support diagnostic readback/padding-poisoning seams;
            // the production pass only needs SRV/UAV.
            history_description.usage = static_cast<rhi::TextureUsage>(
                static_cast<u32>(rhi::TextureUsage::ShaderResource) |
                static_cast<u32>(rhi::TextureUsage::UnorderedAccess) |
                static_cast<u32>(rhi::TextureUsage::CopySource) |
                static_cast<u32>(rhi::TextureUsage::CopyDestination));
            history_description.defaultState = rhi::ResourceState::ShaderResource;
            history_description.label = "reconstruction resolved history";
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                Reconstruction, rhi::countFrameResource(device.createTexture(
                                    history_description, nullptr, resources.m_history[index].writeRef())));
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                Reconstruction,
                resources.m_history[index]->getDefaultView(resources.m_history_views[index].writeRef()));

            auto visibility_description = history_description;
            visibility_description.format = rhi::Format::R32Uint;
            visibility_description.usage = static_cast<rhi::TextureUsage>(
                static_cast<u32>(rhi::TextureUsage::ShaderResource) |
                static_cast<u32>(rhi::TextureUsage::UnorderedAccess));
            visibility_description.label = "reconstruction resolved visibility";
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                Reconstruction, rhi::countFrameResource(device.createTexture(
                                    visibility_description, nullptr, resources.m_visibility[index].writeRef())));
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                Reconstruction,
                resources.m_visibility[index]->getDefaultView(resources.m_visibility_views[index].writeRef()));
        }

        resources.m_backing_extent = extent;
        return resources;
    }

    void ReconstructionPass::deferHistory_(HistoryResources &&resources) noexcept {
        if (resources.m_history.front()) {
            const auto fence = resources.m_history_use;
            m_deferred_releases.defer(fence, [held = std::move(resources)]() mutable { held = {}; });
        }
    }

    const ReconstructionPass::HistoryResources &ReconstructionPass::writerHistory_() const noexcept {
        return m_tentative ? *m_tentative : m_committed;
    }

    std::error_code ReconstructionPass::shutdown() {
        PPR_LOG(Reconstruction, info, "ReconstructionPass shut down");
        releaseGpuResources_();
        return {};
    }

    std::error_code ReconstructionPass::notifyDeviceLost() noexcept {
        // GPU objects are gone: drain deferred releases and drop every owned
        // resource without waiting.
        releaseGpuResources_();
        return {};
    }

    void ReconstructionPass::releaseGpuResources_() noexcept {
        std::ignore = m_deferred_releases.drainAll();
        m_committed = HistoryResources{};
        m_provisioned_history.reset();
        m_tentative.reset();
        m_resolve = ResolveKernel{};
        m_layered_resolve = ResolveKernel{};
        m_root_use = {};
        m_layered_root_use = {};
        m_layered_root_history = {};
        m_committed_particle_history = {};
        m_layer_denial.reset();
        m_layer_headroom_for_test.reset();
        m_layer_failure_after_for_test.reset();
        m_root_cursor = 0u;

        m_scenes = {};
        m_committed_scene_texture.setNull();
        m_last_scene_serial = 0u;
        m_staged_scene = kFrameRingSlots;
        m_scene_cursor = 0u;
        m_scene_sample_quality = 0u;
        for (auto &position: m_sample_positions) {
            position = float4{zero_v};
        }

        m_history_grid = {};
        m_history_view_projection = float4x4::identity();
        m_history_jittered_view_projection = float4x4::identity();
        m_history_world = {};
        m_history_camera_cut = 0u;
        m_history_coverage_revision = 0u;
        m_history_shading = {};
        m_history_stationary_particles.reset();
        m_history_repeatable_interface.reset();
        m_history_released_scene = {};
        m_history_particles = {};
        m_history_serial = 0u;
        m_history_eye_z = 0.0f;
        m_history_index = 0u;
        m_phase = 0u;
        m_history_raster_phase = 0u;
        m_cycle = 0u;
        m_history_established = false;
        m_history_reset = false;
        m_writer = {};
        m_admission_stopped = false;
        m_ready = false;
    }

    // ------------------------------------------------------------------
    // frame entry and resource proposal
    // ------------------------------------------------------------------

    std::error_code ReconstructionPass::beginFrame(
        rhi::IDevice &device, const CameraSnapshot &camera, const PresentationGrid &grid, const GridWorldIdentity world,
        const u64 camera_cut, const FenceCompletionValue completed, const bool pixel_debug) {
        return beginFrame(device, camera, grid, world, camera_cut, completed, pixel_debug, SceneInputs{});
    }

    Expected<PresentationGrid> ReconstructionPass::effectiveGrid_(
        rhi::IDevice &device, const PresentationGrid &grid, const bool pixel_debug) {
        // The caller supplies the checked W/P/R/S/B tuple; recomputing it keeps
        // every derived extent and the padding arithmetic verified here.
        const auto expected = makePresentationGrid(grid.m_window, grid.m_pixel_scale);
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            Reconstruction,
            expected.has_value() ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            Reconstruction, *expected == grid ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

        PresentationGrid effective = grid;
        if (pixel_debug) {
            effective.m_raster = grid.m_resolved;
            effective.m_backing = grid.m_resolved;
        } else {
            constexpr i32 max_raster = std::numeric_limits<i32>::max() - kSceneGuardExtra;
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                Reconstruction, grid.m_raster.x <= max_raster and grid.m_raster.y <= max_raster
                                    ? std::error_code{}
                                    : std::make_error_code(std::errc::value_too_large));
            effective.m_raster += int2{kSceneGuardExtra, kSceneGuardExtra};
        }

        const auto &limits = device.getInfo().limits;
        const auto axis_fits = [&](const u32 axis, const i32 raster, const i32 backing) {
            const auto scene = static_cast<u32>(raster);
            const auto history = static_cast<u32>(backing);
            return scene <= limits.maxTextureDimension2D and
                   scene <= limits.maxFramebufferDimensions[axis] and
                   scene <= limits.maxViewportDimensions[axis] and
                   history <= limits.maxTextureDimension2D and
                   (pixel_debug or (history + 7u) / 8u <= limits.maxComputeDispatchThreadGroups[axis]);
        };

        PPR_RETURN_UNEXPECTED_ON_FAIL(
            Reconstruction, axis_fits(0u, effective.m_raster.x, effective.m_backing.x) and
                                    axis_fits(1u, effective.m_raster.y, effective.m_backing.y)
                                ? std::error_code{}
                                : std::make_error_code(std::errc::value_too_large));
        return effective;
    }

    std::error_code ReconstructionPass::provisionFrame(
        rhi::IDevice &device, const PresentationGrid &grid, const FenceCompletionValue completed,
        const bool pixel_debug) {
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, m_ready and not m_admission_stopped and m_staged_scene == kFrameRingSlots
                                ? std::error_code{}
                                : std::make_error_code(std::errc::operation_not_permitted));
        const auto effective = effectiveGrid_(device, grid, pixel_debug);
        PPR_RETURN_ERROR_ON_FAIL(Reconstruction, effective);

        bool writable{};
        for (auto &slot: m_scenes) {
            if (slot.m_serial == 0u and slotFenceComplete(completed, slot.m_last_use)) {
                PPR_RETURN_ERROR_ON_FAIL(
                    Reconstruction, ensureSceneTextures_(device, slot, effective->m_raster, pixel_debug));
                writable = true;
            }
        }

        if (not writable) {
            return std::make_error_code(std::errc::device_or_resource_busy);
        }

        const auto matches = [&](const HistoryResources &history) {
            return history.m_history[0] and
                   history.m_backing_extent.x == grid.m_backing.x and
                   history.m_backing_extent.y == grid.m_backing.y;
        };
        if (not pixel_debug and
            not matches(m_committed) and
            (not m_provisioned_history or not matches(*m_provisioned_history))) {
            auto prepared = createHistory_(device, grid.m_backing);
            PPR_RETURN_ERROR_ON_FAIL(Reconstruction, prepared);
            m_provisioned_history = std::move(*prepared);
        }

        return {};
    }

    std::error_code ReconstructionPass::beginFrame(
        rhi::IDevice &device, const CameraSnapshot &camera, const PresentationGrid &grid, const GridWorldIdentity world,
        const u64 camera_cut, const FenceCompletionValue completed, const bool pixel_debug, const SceneInputs inputs,
        const bool provisioned) {
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, m_ready ? std::error_code{} : std::make_error_code(std::errc::not_connected));
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, not m_admission_stopped and m_staged_scene == kFrameRingSlots
                                ? std::error_code{}
                                : std::make_error_code(std::errc::operation_not_permitted));
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, std::isfinite(inputs.m_cell_size_m) and
                                    inputs.m_cell_size_m > 0.0f and
                                    std::isfinite(inputs.m_backdrop_world_z)
                                ? std::error_code{}
                                : std::make_error_code(std::errc::invalid_argument));
        const auto checked_grid = effectiveGrid_(device, grid, pixel_debug);
        PPR_RETURN_ERROR_ON_FAIL(Reconstruction, checked_grid);
        const auto &effective = *checked_grid;

        // An accepted A still awaiting B owns its slot even when A's own fence
        // is complete. Another A can use any of the other completed slots.
        u32 selected = kFrameRingSlots;
        const SceneSlot *latest = nullptr;
        for (u32 offset = 0u; offset < kFrameRingSlots; ++offset) {
            const u32 index = (m_scene_cursor + offset) % kFrameRingSlots;
            const SceneSlot &slot = m_scenes[index];
            if (slot.m_serial != 0u and (latest == nullptr or slot.m_serial > latest->m_serial)) {
                latest = &slot;
            }

            if (selected == kFrameRingSlots and
                slot.m_serial == 0u and
                slotFenceComplete(completed, slot.m_last_use) and
                (not provisioned or sceneTexturesMatch_(slot, effective.m_raster, pixel_debug))) {
                selected = index;
            }
        }

        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction,
            selected < kFrameRingSlots ? std::error_code{} : std::make_error_code(std::errc::device_or_resource_busy));
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, m_last_scene_serial < std::numeric_limits<u64>::max()
                                ? std::error_code{}
                                : std::make_error_code(std::errc::value_too_large));

        SceneSlot &slot = m_scenes[selected];
        if (not provisioned) {
            PPR_RETURN_ERROR_ON_FAIL(
                Reconstruction, ensureSceneTextures_(device, slot, effective.m_raster, pixel_debug));
        }

        slot.m_camera = camera;
        slot.m_world = world;
        slot.m_inputs = inputs;
        slot.m_camera_cut = camera_cut;
        slot.m_grid = grid;
        slot.m_effective_grid = effective;
        slot.m_pixel_debug = pixel_debug;
        slot.m_provisioned = provisioned;
        slot.m_motion_enabled = false;
        slot.m_particle_layers_written = false;
        slot.m_motion_baseline = 0u;

        auto &motion = slot.m_particle_motion;
        motion.m_snapshot.reset();
        motion.m_drawn_classes = 0u;
        const bool compatible = not pixel_debug and historyMatches_(slot);
        motion.m_previous = compatible ? m_history_particles.m_snapshot : nullptr;
        motion.m_previous_classes = compatible ? m_history_particles.m_drawn_classes : 0u;

        // A's jitter is fixed when rasterized. Predict from the latest scene,
        // then let B derive the committed sampling phase independently if an
        // earlier scene was declined. B always uses this actual raster jitter.
        u32 raster_phase = 0u;
        if (not pixel_debug) {
            if (latest != nullptr and
                not latest->m_pixel_debug and
                latest->m_world == world and
                latest->m_camera_cut == camera_cut and
                latest->m_grid == grid and
                latest->m_inputs.m_coverage_revision == inputs.m_coverage_revision and
                latest->m_inputs.m_shading == inputs.m_shading) {
                raster_phase = (latest->m_raster_phase + 1u) % kPhaseCount;
            } else if (latest == nullptr and historyMatches_(slot)) {
                raster_phase = (m_history_raster_phase + 1u) % kPhaseCount;
            }
        }

        slot.m_raster_phase = raster_phase;
        slot.m_scene_camera = makeSceneCamera_(camera, effective, phaseJitter_(raster_phase), pixel_debug);
        m_staged_scene = selected;
        m_scene_cursor = (selected + 1u) % kFrameRingSlots;
        motion.m_slot = selected;
        motion.m_projection = stagedMotionReference().m_projection;
        return {};
    }

    const CameraSnapshot &ReconstructionPass::sceneCamera() const noexcept {
        PPR_ASSERT(m_staged_scene < kFrameRingSlots);
        return m_scenes[m_staged_scene].m_scene_camera;
    }

    float2 ReconstructionPass::materialGradientScale() const noexcept {
        PPR_ASSERT(m_staged_scene < kFrameRingSlots);
        const SceneSlot &scene = m_scenes[m_staged_scene];
        if (scene.m_pixel_debug) {
            return materialGradientScaleForSpans(scene.m_effective_grid.m_raster, scene.m_grid.m_resolved);
        }

        // S and B describe the same padded projected span. The guard only
        // translates and extends the backing; it does not change its pitch.
        return materialGradientScaleForSpans(scene.m_grid.m_raster, scene.m_grid.m_backing);
    }

    rhi::Viewport ReconstructionPass::sceneWindowViewport() const noexcept {
        PPR_ASSERT(m_staged_scene < kFrameRingSlots);
        const SceneSlot &scene = m_scenes[m_staged_scene];
        const auto &grid = scene.m_effective_grid;
        const float pitch = (scene.m_pixel_debug ? 1.0f : 2.0f) * static_cast<float>(grid.m_pixel_scale);
        const float lead = scene.m_pixel_debug ? 0.0f : static_cast<float>(kSceneGuardLead);
        const auto &camera = scene.m_scene_camera;
        const float2 jitter = 0.5f * camera.m_jitter * camera.m_viewport_size;

        return {
            .originX = lead + jitter.x,
            .originY = lead - jitter.y,
            .extentX = static_cast<float>(grid.m_window.x) / pitch,
            .extentY = static_cast<float>(grid.m_window.y) / pitch};
    }

    PresentationGrid ReconstructionPass::effectiveGrid() const noexcept {
        PPR_ASSERT(m_staged_scene < kFrameRingSlots);
        return m_scenes[m_staged_scene].m_effective_grid;
    }

    rhi::ITexture &ReconstructionPass::sceneTexture() const noexcept {
        PPR_ASSERT(m_staged_scene < kFrameRingSlots);
        return *m_scenes[m_staged_scene].m_color;
    }

    rhi::ITextureView &ReconstructionPass::sceneDepthView() const noexcept {
        PPR_ASSERT(m_staged_scene < kFrameRingSlots);
        return *m_scenes[m_staged_scene].m_depth_view;
    }

    rhi::ITextureView *ReconstructionPass::sceneMotionView() const noexcept {
        PPR_ASSERT(m_staged_scene < kFrameRingSlots);
        return m_scenes[m_staged_scene].m_motion_view.get();
    }

    void ReconstructionPass::stageMotionBaseline(const u64 serial) noexcept {
        PPR_ASSERT(m_staged_scene < kFrameRingSlots and not m_scenes[m_staged_scene].m_pixel_debug);
        auto &scene = m_scenes[m_staged_scene];
        scene.m_motion_baseline = serial;
        scene.m_motion_enabled = true;
    }

    ReconstructionPass::SceneMotionReference ReconstructionPass::stagedMotionReference() const noexcept {
        PPR_ASSERT(m_staged_scene < kFrameRingSlots);
        const auto &scene = m_scenes[m_staged_scene];
        const bool compatible = not scene.m_pixel_debug and historyMatches_(scene);
        const auto previous = std::as_bytes(std::span{&m_history_view_projection, 1u});
        const auto current = std::as_bytes(std::span{&scene.m_camera.m_view_projection, 1u});
        const auto jitter = phaseJitter_(scene.m_raster_phase);
        const auto raster = scene.m_effective_grid.m_raster;
        return {
            .m_projection =
                {.m_previous_view_projection = compatible ? m_history_jittered_view_projection
                                                          : scene.m_scene_camera.m_jittered_view_projection,
                    .m_current_jitter = jitter,
                    .m_previous_jitter = compatible ? phaseJitter_(m_history_raster_phase) : jitter,
                    .m_raster_extent = float2{float(raster.x), float(raster.y)},
                    .m_previous_eye_z = compatible ? m_history_eye_z : scene.m_camera.m_origin.z,
                    .m_stationary_view = compatible and std::ranges::equal(previous, current) ? 1u : 0u},
            .m_serial = compatible ? m_history_serial : 0u};
    }

    GridParticleMotionFrame &ReconstructionPass::stagedParticleMotionFrame() noexcept {
        PPR_ASSERT(m_staged_scene < kFrameRingSlots);
        return m_scenes[m_staged_scene].m_particle_motion;
    }

    const GridParticleMotionAcceptance &ReconstructionPass::acceptedParticleMotion() const noexcept {
        return m_history_particles;
    }

    void ReconstructionPass::stageParticleDrawnClasses(const u32 classes) noexcept {
        stagedParticleMotionFrame().m_drawn_classes |= classes;
    }

    Expected<rhi::ITextureView *> ReconstructionPass::snapshotOpaqueDepth(const PreRenderContext &context) {
        PPR_ASSERT(m_staged_scene < kFrameRingSlots);
        auto &slot = m_scenes[m_staged_scene];
        const auto &source = slot.m_depth->getDesc();
        if (not slot.m_opaque_depth_snapshot) {
            auto desc = source;
            // D3D12 requires an attachment-capable multisampled resource.
            // The snapshot is still bound only as a shader resource for drawing.
            desc.usage = static_cast<rhi::TextureUsage>(
                static_cast<u32>(rhi::TextureUsage::DepthStencil) |
                static_cast<u32>(rhi::TextureUsage::CopyDestination) |
                static_cast<u32>(rhi::TextureUsage::ShaderResource));
            desc.defaultState = rhi::ResourceState::ShaderResource;
            desc.label = "scene opaque depth snapshot";

            rhi::ComPtr<rhi::ITexture> texture;
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                Reconstruction,
                rhi::countFrameResource(context.m_device.createTexture(desc, nullptr, texture.writeRef())));
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                Reconstruction, texture->getDefaultView(slot.m_opaque_depth_snapshot.writeRef()));
        }

        const auto range = baseRange();
        auto *const destination = slot.m_opaque_depth_snapshot->getTexture();
        context.m_encoder.copyTexture(destination, range, {}, slot.m_depth, range, {}, source.size);
        context.m_encoder.setTextureState(destination, range, rhi::ResourceState::ShaderResource);
        context.m_encoder.setTextureState(slot.m_depth, range, rhi::ResourceState::DepthWrite);
        return slot.m_opaque_depth_snapshot.get();
    }

    Expected<bool> ReconstructionPass::provisionParticleLayers_(
        rhi::IDevice &device, SceneSlot &slot, ParticleViews &history) {
        // A denied allocation may require a blocking budget refresh. Try a
        // different extent immediately; bound retries for the same extent.
        constexpr u64 retry_after_scenes = 120u;
        if (m_layer_denial and
            m_layer_denial->m_grid == slot.m_grid and
            m_last_scene_serial - m_layer_denial->m_scene_serial < retry_after_scenes) {
            return false;
        }

        const auto budget = m_layer_headroom_for_test.or_else([&] {
            return rhi::deviceLocalMemoryBudget(device).transform([](const rhi::DeviceLocalMemoryBudget memory) {
                return memory.m_budget - std::min(memory.m_budget, memory.m_usage);
            });
        });
        if (not budget or *budget == 0u) {
            m_layer_denial = LayerDenial{m_last_scene_serial, slot.m_grid};
            return false;
        }

        auto underlay_desc = slot.m_color->getDesc();
        underlay_desc.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::CopyDestination) |
            static_cast<u32>(rhi::TextureUsage::RenderTarget) |
            static_cast<u32>(rhi::TextureUsage::ShaderResource));
        underlay_desc.defaultState = rhi::ResourceState::ShaderResource;
        underlay_desc.label = "scene opaque color for particle AA";

        auto layer_desc = underlay_desc;
        layer_desc.format = rhi::Format::RGBA32Uint;
        layer_desc.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::ShaderResource));
        layer_desc.defaultState = rhi::ResourceState::RenderTarget;
        layer_desc.label = "scene particle AA contributions";

        auto history_desc = layer_desc;
        history_desc.type = rhi::TextureType::Texture2DArray;
        history_desc.size = {
            .width = static_cast<u32>(slot.m_grid.m_backing.x),
            .height = static_cast<u32>(slot.m_grid.m_backing.y),
            .depth = 1u};
        history_desc.arrayLength = 3u;
        history_desc.sampleCount = 1u;
        history_desc.sampleQuality = 0u;
        history_desc.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::ShaderResource) | static_cast<u32>(rhi::TextureUsage::UnorderedAccess));
        history_desc.defaultState = rhi::ResourceState::ShaderResource;
        history_desc.label = "reconstruction layered history";

        auto underlay = slot.m_particle_underlay;
        auto layers = slot.m_particle_layers;
        auto history_views = history;
        const std::array targets{
            std::pair{&underlay_desc, std::addressof(underlay)}, std::pair{&layer_desc, std::addressof(layers[0])},
            std::pair{&layer_desc, std::addressof(layers[1])},
            std::pair{&history_desc, std::addressof(history_views[0])},
            std::pair{&history_desc, std::addressof(history_views[1])}};

        const auto allocate = [&]() -> std::error_code {
            u64 headroom = *budget;
            for (const auto &[description, view]: targets) {
                if (*view) {
                    continue;
                }

                std::size_t bytes{}, alignment{};
                if (const auto error = make_error_code(
                        device.getTextureAllocationInfo(*description, &bytes, &alignment))) {
                    return error;
                }

                if (bytes > headroom) {
                    return std::make_error_code(std::errc::not_enough_memory);
                }

                headroom -= bytes;
            }

            auto fail_after = m_layer_failure_after_for_test;
            for (const auto &[description, view]: targets) {
                if (*view) {
                    continue;
                }

                if (fail_after and *fail_after == 0u) {
                    return std::make_error_code(std::errc::not_enough_memory);
                }

                rhi::ComPtr<rhi::ITexture> texture;
                const auto created = rhi::countFrameResource(
                    device.createTexture(*description, nullptr, texture.writeRef()));
                if (const auto error = make_error_code(created)) {
                    return error;
                }

                if (const auto error = make_error_code(texture->getDefaultView(view->writeRef()))) {
                    return error;
                }

                if (fail_after) {
                    --*fail_after;
                }
            }

            return {};
        };
        const auto error = allocate();
        if (error == std::errc::not_enough_memory or error == rhi::make_error_code(rhi::errc::not_available)) {
            m_layer_denial = LayerDenial{m_last_scene_serial, slot.m_grid};
            return false;
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(Reconstruction, error);
        slot.m_particle_underlay = std::move(underlay);
        slot.m_particle_layers = std::move(layers);
        history = std::move(history_views);
        m_layer_denial.reset();
        return true;
    }

    Expected<std::optional<std::array<rhi::ITextureView *, 2u>>> ReconstructionPass::prepareParticleLayers(
        const PreRenderContext &context) {
        PPR_ASSERT(m_staged_scene < kFrameRingSlots);
        auto &slot = m_scenes[m_staged_scene];
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            Reconstruction,
            slot.m_motion_enabled and slot.m_opaque_depth_snapshot and not slot.m_particle_layers_written
                ? std::error_code{}
                : std::make_error_code(std::errc::operation_not_permitted));
        if (not m_layered_resolve.m_pipeline) {
            return std::nullopt;
        }

        const auto matches = [&](const ParticleViews &history) {
            if (not history.front()) {
                return false;
            }

            const auto size = history.front()->getTexture()->getDesc().size;
            return size.width == static_cast<u32>(slot.m_grid.m_backing.x) and
                   size.height == static_cast<u32>(slot.m_grid.m_backing.y);
        };
        ParticleViews history;
        if (matches(m_committed_particle_history)) {
            history = m_committed_particle_history;
        } else {
            const auto pending = std::ranges::find_if(m_scenes, [&](const SceneSlot &scene) {
                return scene.m_serial != 0u and scene.m_particle_layers_written and matches(scene.m_particle_history);
            });
            if (pending != m_scenes.end()) {
                history = pending->m_particle_history;
            }
        }

        if (not slot.m_particle_underlay or not history.front()) {
            const auto provisioned = provisionParticleLayers_(context.m_device, slot, history);
            PPR_RETURN_UNEXPECTED_ON_FAIL(Reconstruction, provisioned);
            if (not *provisioned) {
                return std::nullopt;
            }
        }

        slot.m_particle_history = std::move(history);
        const auto source = slot.m_color->getDesc();
        const auto range = baseRange();
        auto *const destination = slot.m_particle_underlay->getTexture();
        context.m_encoder.copyTexture(destination, range, {}, slot.m_color, range, {}, source.size);
        context.m_encoder.setTextureState(destination, range, rhi::ResourceState::ShaderResource);
        context.m_encoder.setTextureState(slot.m_color, range, rhi::ResourceState::RenderTarget);
        slot.m_particle_layers_written = true;
        return std::optional{std::array{slot.m_particle_layers[0].get(), slot.m_particle_layers[1].get()}};
    }

    // ------------------------------------------------------------------
    // reconstruction encoding and resolved binding
    // ------------------------------------------------------------------

    std::error_code ReconstructionPass::encodeDispatch_(
        const ResolveKernel &kernel, const u32 root, const int2 extent, const PreRenderContext &context) {
        auto *const pass = context.m_encoder.beginComputePass();
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, pass != nullptr ? std::error_code{} : std::make_error_code(std::errc::io_error));
        pass->bindPipeline(kernel.m_pipeline, kernel.m_roots[root]);
        pass->dispatchCompute((static_cast<u32>(extent.x) + 7u) / 8u, (static_cast<u32>(extent.y) + 7u) / 8u, 1u);
        pass->end();
        return {};
    }

    std::error_code ReconstructionPass::prepare(const PreRenderContext &context, const u64 serial) {
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, m_ready ? std::error_code{} : std::make_error_code(std::errc::not_connected));
        const u32 oldest = oldestScene_();
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, not m_admission_stopped and oldest < kFrameRingSlots
                                ? std::error_code{}
                                : std::make_error_code(std::errc::operation_not_permitted));

        const SceneSlot &scene = m_scenes[oldest];
        if (scene.m_serial != serial) {
            const bool waiting = serial != 0u and std::ranges::any_of(m_scenes, [serial](const SceneSlot &slot) {
                return slot.m_serial == serial;
            });
            PPR_RETURN_ERROR_ON_FAIL(
                Reconstruction, std::make_error_code(
                                    waiting ? std::errc::device_or_resource_busy : std::errc::operation_not_permitted));
        }

        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, m_writer.m_scene == kFrameRingSlots
                                ? std::error_code{}
                                : std::make_error_code(std::errc::operation_not_permitted));

        if (scene.m_pixel_debug) {
            m_writer.m_scene = oldest;
            context.m_encoder.setTextureState(scene.m_color, baseRange(), rhi::ResourceState::ShaderResource);
            m_writer.m_prepared = true;
            return {};
        }

        const u32 root = selectRingSlot(context.m_completed_fence_value, m_root_use, m_root_cursor);
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, slotFenceComplete(context.m_completed_fence_value, m_root_use[root])
                                ? std::error_code{}
                                : std::make_error_code(std::errc::device_or_resource_busy));

        const int2 extent = scene.m_grid.m_backing;
        if (not m_committed.m_history[0] or
            m_committed.m_backing_extent.x != extent.x or
            m_committed.m_backing_extent.y != extent.y) {
            if (scene.m_provisioned) {
                if (not m_provisioned_history or
                    m_provisioned_history->m_backing_extent.x != extent.x or
                    m_provisioned_history->m_backing_extent.y != extent.y) {
                    return std::make_error_code(std::errc::device_or_resource_busy);
                }

                m_tentative = std::move(m_provisioned_history);
                m_provisioned_history.reset();
            } else {
                auto created = createHistory_(context.m_device, extent);
                PPR_RETURN_ERROR_ON_FAIL(Reconstruction, created);
                m_tentative = std::move(*created);
            }
        }

        const bool history_valid = historyMatches_(scene) and
                                   (scene.m_motion_enabled or
                                       m_history_stationary_particles == scene.m_inputs.m_stationary_particles);
        const u32 write_index = m_tentative ? 0u : 1u - m_history_index;
        m_writer = PendingWriter{
            .m_scene = oldest,
            .m_root = root,
            .m_write_index = write_index,
            .m_phase = history_valid ? (m_phase + 1u) % kPhaseCount : 0u,
            .m_history_valid = history_valid};
        m_root_cursor = (root + 1u) % kFrameRingSlots;

        const HistoryResources &resources = writerHistory_();
        const u32 previous_index = 1u - write_index;
        rhi::ITexture *const previous = resources.m_history[previous_index].get();
        rhi::ITexture *const next = resources.m_history[write_index].get();
        ReconstructionParameters parameters{};
        parameters.m_current_inverse_view_projection = scene.m_scene_camera.m_invert_jittered_view_projection;
        parameters.m_previous_view_projection = history_valid ? m_history_view_projection
                                                              : scene.m_camera.m_view_projection;
        parameters.m_previous_jittered_view_projection = history_valid
                                                             ? m_history_jittered_view_projection
                                                             : scene.m_scene_camera.m_jittered_view_projection;
        parameters.m_resolved_extent = scene.m_grid.m_resolved;
        parameters.m_scene_crop_origin = int2{kSceneGuardLead, kSceneGuardLead};
        parameters.m_backing_extent = extent;
        parameters.m_previous_window_extent = history_valid ? m_history_grid.m_window : scene.m_grid.m_window;
        parameters.m_jitter = phaseJitter_(scene.m_raster_phase);
        parameters.m_previous_jitter = history_valid ? phaseJitter_(m_history_raster_phase) : parameters.m_jitter;
        parameters.m_previous_pixel_scale = history_valid ? m_history_grid.m_pixel_scale : scene.m_grid.m_pixel_scale;
        parameters.m_history_valid = history_valid ? 1u : 0u;
        parameters.m_backdrop_world_z = scene.m_inputs.m_backdrop_world_z;
        parameters.m_raster_extent = scene.m_effective_grid.m_raster;
        parameters.m_h = scene.m_inputs.m_cell_size_m;
        parameters.m_current_eye_z = scene.m_camera.m_origin.z;
        parameters.m_sample_positions = m_sample_positions;
        parameters.m_motion_enabled = scene.m_motion_enabled ? 1u : 0u;
        parameters.m_motion_baseline_matches = history_valid and scene.m_motion_baseline == m_history_serial ? 1u : 0u;
        parameters.m_previous_eye_z = history_valid ? m_history_eye_z : parameters.m_current_eye_z;
        const auto &repeatable = scene.m_inputs.m_repeatable_interface;
        parameters.m_particle_history_valid = history_valid and
                                                      scene.m_particle_layers_written and
                                                      scene.m_particle_history.front().get() ==
                                                          m_committed_particle_history.front().get() and
                                                      repeatable == m_history_repeatable_interface
                                                  ? 1u
                                                  : 0u;

        // A matched grid and identical logical projection have exactly zero
        // motion; do not introduce a subpixel offset through a matrix round trip.
        const auto previous_view = std::as_bytes(std::span{&parameters.m_previous_view_projection, 1u});
        const auto current_view = std::as_bytes(std::span{&scene.m_camera.m_view_projection, 1u});
        parameters.m_stationary_view = history_valid and std::ranges::equal(previous_view, current_view) ? 1u : 0u;

        const auto &snapshot = scene.m_particle_motion.m_snapshot;
        const auto &prior_snapshot = m_history_particles.m_snapshot;
        const auto &released = scene.m_inputs.m_released_scene;
        const bool repeatable_contacts = parameters.m_particle_history_valid != 0u and
                                         parameters.m_stationary_view != 0u and
                                         repeatable and
                                         released.m_publication != kFenceValueNone and
                                         released == m_history_released_scene and
                                         snapshot and
                                         prior_snapshot and
                                         snapshot->m_lineage == prior_snapshot->m_lineage and
                                         snapshot->m_identity == prior_snapshot->m_identity and
                                         scene.m_raster_phase == (m_history_raster_phase + 1u) % kPhaseCount;
        parameters.m_particle_history_valid |= repeatable_contacts ? 2u : 0u;

        const std::array textures{
            std::pair{"g_scene", scene.m_color_view.get()}, std::pair{"g_scene_depth", scene.m_depth_view.get()},
            std::pair{"g_scene_motion", scene.m_motion_view.get()},
            std::pair{"g_history_previous", resources.m_history_views[previous_index].get()},
            std::pair{"g_history_next", resources.m_history_views[write_index].get()},
            std::pair{"g_visibility_previous", resources.m_visibility_views[previous_index].get()},
            std::pair{"g_visibility_next", resources.m_visibility_views[write_index].get()}};
        const rhi::SubresourceRange range = baseRange();
        auto &kernel = scene.m_particle_layers_written ? m_layered_resolve : m_resolve;
        auto &binding = kernel.m_roots[root];
        if (scene.m_particle_layers_written) {
            if (not binding) {
                PPR_RETURN_ERROR_ON_FAIL(
                    Reconstruction, context.m_device.createRootShaderObject(kernel.m_program, binding.writeRef()));
            }

            m_layered_root_history[root] = scene.m_particle_history.front();
        }

        auto &shader_root = *binding;
        PPR_RETURN_ERROR_ON_FAIL(Reconstruction, configureResolveRoot(shader_root, parameters, textures));
        if (scene.m_particle_layers_written) {
            const auto &particle_previous = scene.m_particle_history[previous_index];
            const auto &particle_next = scene.m_particle_history[write_index];
            rhi::ShaderCursor cursor{&shader_root};
            const std::array particle_textures{
                std::pair{"g_scene_underlay", scene.m_particle_underlay.get()},
                std::pair{"g_scene_opaque_depth", scene.m_opaque_depth_snapshot.get()},
                std::pair{"g_scene_particle_first", scene.m_particle_layers[0].get()},
                std::pair{"g_scene_particle_second", scene.m_particle_layers[1].get()},
                std::pair{"g_particle_history_previous", particle_previous.get()},
                std::pair{"g_particle_history_next", particle_next.get()}};
            for (const auto &[name, view]: particle_textures) {
                PPR_RETURN_ERROR_ON_FAIL(Reconstruction, cursor[name].setBinding(rhi::Binding(view)));
            }

            for (const auto &view: scene.m_particle_layers) {
                context.m_encoder.setTextureState(view->getTexture(), range, rhi::ResourceState::ShaderResource);
            }

            auto layers = range;
            layers.layerCount = 3u;
            context.m_encoder.setTextureState(
                particle_previous->getTexture(), layers, rhi::ResourceState::ShaderResource);
            context.m_encoder.setTextureState(particle_next->getTexture(), layers, rhi::ResourceState::UnorderedAccess);
        }

        context.m_encoder.setTextureState(scene.m_color, range, rhi::ResourceState::ShaderResource);
        context.m_encoder.setTextureState(scene.m_depth, range, rhi::ResourceState::ShaderResource);
        context.m_encoder.setTextureState(scene.m_motion, range, rhi::ResourceState::ShaderResource);
        context.m_encoder.setTextureState(previous, range, rhi::ResourceState::ShaderResource);
        context.m_encoder.setTextureState(next, range, rhi::ResourceState::UnorderedAccess);
        context.m_encoder.setTextureState(
            resources.m_visibility[previous_index], range, rhi::ResourceState::ShaderResource);
        context.m_encoder.setTextureState(
            resources.m_visibility[write_index], range, rhi::ResourceState::UnorderedAccess);

        const hal::ProfileScope scope{"Hable.Resolve"};
        context.m_encoder.pushDebugGroup("Hable.Resolve", {});
        PPR_DEFER {
            context.m_encoder.popDebugGroup();
        };

        PPR_RETURN_ERROR_ON_FAIL(Reconstruction, encodeDispatch_(kernel, root, extent, context));

        // Post-processing in the same stage-B submission reads the written
        // history as a shader resource.
        context.m_encoder.setTextureState(next, range, rhi::ResourceState::ShaderResource);
        context.m_encoder.setTextureState(
            resources.m_visibility[write_index], range, rhi::ResourceState::ShaderResource);
        m_writer.m_prepared = true;
        return {};
    }

    ResolvedHdrView ReconstructionPass::resolved() const {
        PPR_ASSERT(m_writer.m_prepared);
        const SceneSlot &scene = m_scenes[m_writer.m_scene];
        ResolvedHdrView view{};
        view.m_view = scene.m_pixel_debug ? scene.m_color_view
                                          : writerHistory_().m_history_views[m_writer.m_write_index];
        view.m_world = scene.m_world;
        view.m_backing = scene.m_effective_grid.m_backing;
        view.m_valid = scene.m_grid.m_resolved;
        return view;
    }

    std::error_code ReconstructionPass::finalize(const PreRenderContext &context) {
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, m_ready ? std::error_code{} : std::make_error_code(std::errc::not_connected));
        if (not m_writer.m_prepared) {
            return {};
        }

        const SceneSlot &scene = m_scenes[m_writer.m_scene];
        const rhi::SubresourceRange range = baseRange();

        context.m_encoder.setTextureState(scene.m_color, range, rhi::ResourceState::RenderTarget);
        if (scene.m_motion) {
            context.m_encoder.setTextureState(scene.m_motion, range, rhi::ResourceState::RenderTarget);
        }

        return {};
    }

    // ------------------------------------------------------------------
    // settlement
    // ------------------------------------------------------------------

    void ReconstructionPass::omitStagedStationaryParticles() noexcept {
        PPR_ASSERT(m_staged_scene < kFrameRingSlots);
        m_scenes[m_staged_scene].m_inputs.m_stationary_particles.reset();
    }

    u64 ReconstructionPass::notifySceneSubmitted(const FenceCompletionValue submit_value) noexcept {
        PPR_ASSERT(not m_admission_stopped and m_staged_scene < kFrameRingSlots and submit_value != kFenceValueNone);

        SceneSlot &scene = m_scenes[m_staged_scene];
        scene.m_last_use = submit_value;
        scene.m_scene_submit = submit_value;
        scene.m_serial = ++m_last_scene_serial;
        m_staged_scene = kFrameRingSlots;
        return scene.m_serial;
    }

    void ReconstructionPass::notifySubmitted(const FenceCompletionValue submit_value, const u64 serial) noexcept {
        if (m_admission_stopped or not m_writer.m_prepared or m_scenes[m_writer.m_scene].m_serial != serial) {
            return;
        }

        SceneSlot &scene = m_scenes[m_writer.m_scene];
        PPR_ASSERT(submit_value > scene.m_scene_submit);
        scene.m_last_use = submit_value;
        if (not scene.m_pixel_debug) {
            HistoryResources &resources = m_tentative ? *m_tentative : m_committed;
            resources.m_history_use = std::max(resources.m_history_use, submit_value);
            m_root_use[m_writer.m_root] = submit_value;
        }

        if (scene.m_particle_layers_written) {
            m_layered_root_use[m_writer.m_root] = submit_value;
            m_committed_particle_history = scene.m_particle_history;
        } else {
            m_committed_particle_history = {};
        }

        if (m_tentative or scene.m_pixel_debug) {
            deferHistory_(std::move(m_committed));
            m_committed = m_tentative ? std::move(*m_tentative) : HistoryResources{};
            m_tentative.reset();
        }

        m_history_established = not scene.m_pixel_debug;
        m_history_reset = m_history_established and not m_writer.m_history_valid;
        m_history_repeatable_interface = scene.m_inputs.m_repeatable_interface;
        m_history_released_scene = scene.m_inputs.m_released_scene;
        m_history_index = m_writer.m_write_index;
        m_phase = m_writer.m_phase;
        m_history_raster_phase = scene.m_raster_phase;
        m_cycle = (m_cycle + 1u) & kCommittedCycleMask;
        m_history_world = scene.m_world;
        m_history_grid = scene.m_grid;
        m_history_view_projection = scene.m_camera.m_view_projection;
        m_history_jittered_view_projection = scene.m_scene_camera.m_jittered_view_projection;
        m_history_camera_cut = scene.m_camera_cut;
        m_history_coverage_revision = scene.m_inputs.m_coverage_revision;
        m_history_shading = scene.m_inputs.m_shading;
        m_history_stationary_particles = scene.m_inputs.m_stationary_particles;
        const auto &motion = scene.m_particle_motion;
        m_history_particles = m_history_established and motion.m_drawn_classes != 0u and motion.m_snapshot
                                  ? GridParticleMotionAcceptance{motion.m_snapshot, motion.m_drawn_classes}
                                  : GridParticleMotionAcceptance{};
        m_history_serial = serial;
        m_history_eye_z = scene.m_camera.m_origin.z;
        m_committed_scene_texture = scene.m_color;

        scene.m_serial = 0u;
        m_writer = {};
    }

    void ReconstructionPass::discardUnsubmitted() noexcept {
        if (not m_admission_stopped) {
            m_staged_scene = kFrameRingSlots;
        }
    }

    void ReconstructionPass::discardUnsubmitted(const u64 serial) noexcept {
        if (m_admission_stopped or serial == 0u) {
            return;
        }

        for (u32 slot = 0u; slot < kFrameRingSlots; ++slot) {
            if (m_scenes[slot].m_serial != serial) {
                continue;
            }

            if (m_writer.m_scene == slot) {
                if (m_scenes[slot].m_particle_layers_written) {
                    // This root was selected only after its previous use
                    // completed. A definite discard has no new GPU reader.
                    const u32 root = m_writer.m_root;
                    m_layered_resolve.m_roots[root].setNull();
                    m_layered_root_history[root].setNull();
                    m_layered_root_use[root] = kFenceValueNone;
                }

                if (m_scenes[slot].m_provisioned and m_tentative) {
                    m_provisioned_history = std::move(m_tentative);
                }

                m_tentative.reset();
                m_writer = {};
            }

            // A's fence still protects the attachments. Clearing this serial
            // removes its only admission path, even if a later scene uses the slot.
            m_scenes[slot].m_serial = 0u;
            return;
        }
    }

    void ReconstructionPass::stopAdmission() noexcept {
        // The writer's roots and resources may be in flight. Teardown owns them
        // after the renderer settles the queue/device.
        m_admission_stopped = true;
    }

    std::error_code ReconstructionPass::collectCompleted(const FenceCompletionValue completed) {
        std::ignore = m_deferred_releases.reclaim(completed);
        if (m_admission_stopped) {
            return {};
        }

        const auto *const active_history = m_committed_particle_history.front().get();
        for (u32 index = 0u; index < kFrameRingSlots; ++index) {
            auto &root_history = m_layered_root_history[index];
            const bool pending_writer = m_writer.m_scene < kFrameRingSlots and m_writer.m_root == index;
            if (root_history and
                root_history.get() != active_history and
                not pending_writer and
                slotFenceComplete(completed, m_layered_root_use[index])) {
                m_layered_resolve.m_roots[index].setNull();
                root_history.setNull();
            }

            auto &scene = m_scenes[index];
            if (index != m_staged_scene and
                scene.m_serial == 0u and
                scene.m_particle_underlay and
                scene.m_particle_history.front().get() != active_history and
                slotFenceComplete(completed, scene.m_last_use)) {
                scene.m_particle_underlay.setNull();
                scene.m_particle_layers = {};
                scene.m_particle_history = {};
            }
        }

        return {};
    }

    // ------------------------------------------------------------------
    // particle backing test seams
    // ------------------------------------------------------------------

    void ReconstructionPass::setParticleLayerHeadroomForTest(
        const std::optional<u64> headroom, const std::optional<u32> fail_after_allocations) noexcept {
        m_layer_headroom_for_test = headroom;
        m_layer_failure_after_for_test = fail_after_allocations;
        m_layer_denial.reset();
    }

    bool ReconstructionPass::hasParticleLayerBackingForTest() const noexcept {
        return m_committed_particle_history.front() or
               std::ranges::any_of(m_scenes, [](const SceneSlot &scene) { return bool(scene.m_particle_underlay); }) or
               std::ranges::any_of(m_layered_root_history, [](const auto &view) { return bool(view); });
    }
} // namespace pP
