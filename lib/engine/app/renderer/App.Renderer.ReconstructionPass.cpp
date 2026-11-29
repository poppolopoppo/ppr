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
        // Mirrors hable_temporal.slang. The unjittered current inverse
        // view-projection rebuilds the world-plane position for each resolved
        // pixel; the previous accepted unjittered view-projection maps that
        // position into the previous resolved grid. Mango vectors have a
        // user-provided empty default constructor, so every vector member is
        // zeroed explicitly rather than with `{}`; `prepare` assigns them all.
        struct alignas(16) ReconstructionParameters {
            float4x4 m_current_inverse_view_projection{identity_v};
            float4x4 m_previous_view_projection{identity_v};
            int2 m_resolved_extent{0, 0};
            int2 m_scene_crop_origin{0, 0};
            int2 m_backing_extent{0, 0};
            int2 m_window_extent{0, 0};
            int2 m_previous_window_extent{0, 0};
            float2 m_jitter{0.0f, 0.0f};
            u32 m_pixel_scale{};
            u32 m_previous_pixel_scale{};
            u32 m_history_valid{};
            u32 m_reserved0{};
        };
        static_assert(sizeof(ReconstructionParameters) == 192u);
        static_assert(alignof(ReconstructionParameters) == 16u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_resolved_extent) == 128u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_scene_crop_origin) == 136u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_previous_window_extent) == 160u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_jitter) == 168u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_pixel_scale) == 176u);
        static_assert(PPR_OFFSETOF(ReconstructionParameters, m_history_valid) == 184u);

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
                hasFieldOffset(layout, "m_jitter", PPR_OFFSETOF(ReconstructionParameters, m_jitter)) and
                hasFieldOffset(layout, "m_history_valid", PPR_OFFSETOF(ReconstructionParameters, m_history_valid));

            PPR_RETURN_ERROR_ON_FAIL(
                Reconstruction, fields_match ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
            return {};
        }

        [[nodiscard]] std::error_code configureResolveRoot(
            rhi::IShaderObject &root, const ReconstructionParameters &parameters,
            const rhi::ComPtr<rhi::ITextureView> &scene, const rhi::ComPtr<rhi::ITextureView> &previous,
            const rhi::ComPtr<rhi::ITextureView> &next) {
            rhi::ShaderCursor cursor{&root};
            rhi::ShaderCursor constants;
            PPR_RETURN_ERROR_ON_FAIL(Reconstruction, cursor["g_reconstruction"].getDereferenced(constants));
            PPR_RETURN_ERROR_ON_FAIL(Reconstruction, constants.setData(&parameters, sizeof(parameters)));
            PPR_RETURN_ERROR_ON_FAIL(Reconstruction, cursor["g_scene"].setBinding(rhi::Binding(scene)));
            PPR_RETURN_ERROR_ON_FAIL(Reconstruction, cursor["g_history_previous"].setBinding(rhi::Binding(previous)));
            PPR_RETURN_ERROR_ON_FAIL(Reconstruction, cursor["g_history_next"].setBinding(rhi::Binding(next)));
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

        // Requirements are explicit: RGBA16F render/multisample/load/UAV and
        // the standard 4x pattern. No alternate AA path exists.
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
            Reconstruction, device.hasFeature("standard-sample-locations-4")
                                ? std::error_code{}
                                : std::make_error_code(std::errc::function_not_supported));

        PPR_RETURN_ERROR_ON_FAIL(Reconstruction, createPrograms_(shader_service, device, content_dir));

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

        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, createProgram(device, module.get(), "reconstructTemporal", m_resolve.m_program));

        rhi::ComputePipelineDesc pipeline{};
        pipeline.program = m_resolve.m_program;
        pipeline.label = "Hable reconstruction";
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, device.createComputePipeline(pipeline, m_resolve.m_pipeline.writeRef()));

        for (auto &root: m_resolve.m_roots) {
            PPR_RETURN_ERROR_ON_FAIL(
                Reconstruction, device.createRootShaderObject(m_resolve.m_program, root.writeRef()));
        }

        return {};
    }

    bool ReconstructionPass::matchesExtents_(
        const FrameResources &resources, const PresentationGrid &grid, const bool pixel_debug) noexcept {
        return resources.m_scene and
               resources.m_pixel_debug == pixel_debug and
               resources.m_scene_extent.x == grid.m_raster.x and
               resources.m_scene_extent.y == grid.m_raster.y and
               resources.m_backing_extent.x == grid.m_backing.x and
               resources.m_backing_extent.y == grid.m_backing.y and
               (pixel_debug or resources.m_history[0]);
    }

    Expected<ReconstructionPass::FrameResources> ReconstructionPass::createResources_(
        rhi::IDevice &device, const PresentationGrid &grid, const bool pixel_debug) const {
        // Allocate into locals; the caller publishes the extents only after
        // every object exists, so a partial failure cannot leave a wrong-sized
        // or null view under the old extent.
        ReconstructionPass::FrameResources resources{};

        rhi::TextureDesc scene_description{};
        scene_description.type = pixel_debug ? rhi::TextureType::Texture2D : rhi::TextureType::Texture2DMS;
        scene_description.size = {
            .width = static_cast<u32>(grid.m_raster.x), .height = static_cast<u32>(grid.m_raster.y), .depth = 1u};
        scene_description.arrayLength = 1u;
        scene_description.mipCount = 1u;
        scene_description.format = rhi::Format::RGBA16Float;
        scene_description.sampleCount = pixel_debug ? 1u : kSampleCount;
        scene_description.memoryType = rhi::MemoryType::DeviceLocal;
        scene_description.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::ShaderResource));
        scene_description.defaultState = rhi::ResourceState::RenderTarget;
        scene_description.label = "reconstruction scene color";
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            Reconstruction, device.createTexture(scene_description, nullptr, resources.m_scene.writeRef()));
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            Reconstruction, resources.m_scene->getDefaultView(resources.m_scene_view.writeRef()));

        for (u32 index = 0u; index < resources.m_history.size() and not pixel_debug; ++index) {
            rhi::TextureDesc history_description{};
            history_description.type = rhi::TextureType::Texture2D;
            history_description.size = {
                .width = static_cast<u32>(grid.m_backing.x), .height = static_cast<u32>(grid.m_backing.y), .depth = 1u};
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
                Reconstruction,
                device.createTexture(history_description, nullptr, resources.m_history[index].writeRef()));
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                Reconstruction,
                resources.m_history[index]->getDefaultView(resources.m_history_views[index].writeRef()));
        }

        resources.m_scene_extent = grid.m_raster;
        resources.m_backing_extent = grid.m_backing;
        resources.m_pixel_debug = pixel_debug;
        return resources;
    }

    void ReconstructionPass::deferResources_(ReconstructionPass::FrameResources &&resources) noexcept {
        if (resources.m_scene) {
            m_deferred_releases.defer(
                resources.m_scene_use, [held = std::move(resources.m_scene)]() mutable { held.setNull(); });
        }
        if (resources.m_scene_view) {
            m_deferred_releases.defer(
                resources.m_scene_use, [held = std::move(resources.m_scene_view)]() mutable { held.setNull(); });
        }
        for (u32 index = 0u; index < resources.m_history.size(); ++index) {
            if (resources.m_history[index]) {
                m_deferred_releases.defer(
                    resources.m_history_use,
                    [held = std::move(resources.m_history[index])]() mutable { held.setNull(); });
            }
            if (resources.m_history_views[index]) {
                m_deferred_releases.defer(
                    resources.m_history_use,
                    [held = std::move(resources.m_history_views[index])]() mutable { held.setNull(); });
            }
        }
    }

    ReconstructionPass::FrameResources &ReconstructionPass::pendingResources_() noexcept {
        return m_pending.m_tentative ? *m_tentative : m_committed;
    }

    const ReconstructionPass::FrameResources &ReconstructionPass::pendingResources_() const noexcept {
        return m_pending.m_tentative ? *m_tentative : m_committed;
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
        m_committed = FrameResources{};
        m_tentative.reset();
        m_resolve = ResolveKernel{};
        m_root_use = {};

        m_history_grid = {};
        m_history_camera = CameraSnapshot{};
        m_history_world = {};
        m_history_camera_cut = 0u;
        m_history_index = 0u;
        m_phase = 0u;
        m_cycle = 0u;
        m_history_established = false;
        m_history_reset = false;
        m_root_cursor = 0u;
        m_pending = PendingFrame{};
        m_ready = false;
    }

    // ------------------------------------------------------------------
    // frame entry and resource proposal
    // ------------------------------------------------------------------

    std::error_code ReconstructionPass::beginFrame(
        rhi::IDevice &device, const CameraSnapshot &camera, const PresentationGrid &grid, const GridWorldIdentity world,
        const u64 camera_cut, const FenceCompletionValue completed, const bool pixel_debug) {
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, m_ready ? std::error_code{} : std::make_error_code(std::errc::not_connected));

        // The caller supplies the checked W/P/R/S/B tuple; recomputing it keeps
        // every derived extent and the padding arithmetic verified here.
        const auto expected = makePresentationGrid(grid.m_window, grid.m_pixel_scale);
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction,
            expected.has_value() ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, *expected == grid ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction,
            m_pending.m_active ? std::make_error_code(std::errc::operation_not_permitted) : std::error_code{});

        // Only 4x binds a reconstruction root; never reuse one an earlier B
        // submission might still be reading.
        u32 root{};
        if (not pixel_debug) {
            root = selectRingSlot(completed, m_root_use, m_root_cursor);
            PPR_RETURN_ERROR_ON_FAIL(
                Reconstruction, slotFenceComplete(completed, m_root_use[root])
                                    ? std::error_code{}
                                    : std::make_error_code(std::errc::device_or_resource_busy));
        }

        PresentationGrid effective = grid;
        if (pixel_debug) {
            effective.m_raster = grid.m_resolved;
            effective.m_backing = grid.m_resolved;
        } else {
            constexpr i32 max_raster = std::numeric_limits<i32>::max() - kSceneGuardExtra;
            PPR_RETURN_ERROR_ON_FAIL(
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

        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, axis_fits(0u, effective.m_raster.x, effective.m_backing.x) and
                                    axis_fits(1u, effective.m_raster.y, effective.m_backing.y)
                                ? std::error_code{}
                                : std::make_error_code(std::errc::value_too_large));

        // Extent and mode changes replace the cohort only on acceptance.
        PPR_ASSERT(not m_tentative);
        if (not matchesExtents_(m_committed, effective, pixel_debug)) {
            auto created = createResources_(device, effective, pixel_debug);
            PPR_RETURN_ERROR_ON_FAIL(Reconstruction, created.has_value() ? std::error_code{} : created.error());
            m_tentative = std::move(*created);
        }

        const bool reset = not pixel_debug and (not m_history_established or
                                                   m_history_world != world or
                                                   m_history_camera_cut != camera_cut or
                                                   m_history_grid != grid);
        const u32 phase = pixel_debug or reset ? 0u : (m_phase + 1u) % kPhaseCount;
        // With a reused committed pair, always write the non-committed member
        // so even a reset attempt cannot overwrite the accepted history bytes
        // before notifySubmitted. A tentative pair starts at zero.
        const u32 write_index = pixel_debug or m_tentative.has_value() ? 0u : 1u - m_history_index;

        m_pending = PendingFrame{};
        m_pending.m_camera = CameraSnapshot{camera};
        m_pending.m_scene_camera = makeSceneCamera_(camera, effective, phaseJitter_(phase), pixel_debug);
        m_pending.m_grid = grid;
        m_pending.m_world = world;
        m_pending.m_camera_cut = camera_cut;
        m_pending.m_phase = phase;
        m_pending.m_root = root;
        m_pending.m_write_index = write_index;
        m_pending.m_previous_index = 1u - write_index;
        m_pending.m_history_valid = not pixel_debug and not reset;
        m_pending.m_tentative = m_tentative.has_value();
        m_pending.m_active = true;

        if (not pixel_debug) {
            m_root_cursor = (root + 1u) % kFrameRingSlots;
        }

        return {};
    }

    const CameraSnapshot &ReconstructionPass::sceneCamera() const noexcept {
        PPR_ASSERT(m_pending.m_active);
        return m_pending.m_scene_camera;
    }

    float2 ReconstructionPass::materialGradientScale() const noexcept {
        PPR_ASSERT(m_pending.m_active);
        const auto &resources = pendingResources_();
        const auto &logical = m_pending.m_grid;
        if (resources.m_pixel_debug) {
            return materialGradientScaleForSpans(resources.m_scene_extent, logical.m_resolved);
        }

        // S and B describe the same padded projected span. The guard only
        // translates and extends the backing; it does not change its pitch.
        return materialGradientScaleForSpans(logical.m_raster, logical.m_backing);
    }

    PresentationGrid ReconstructionPass::effectiveGrid() const noexcept {
        PPR_ASSERT(m_pending.m_active);
        const FrameResources &resources = pendingResources_();
        PresentationGrid effective = m_pending.m_grid;
        effective.m_raster = resources.m_scene_extent;
        effective.m_backing = resources.m_backing_extent;
        return effective;
    }

    rhi::ITexture &ReconstructionPass::sceneTexture() const noexcept {
        PPR_ASSERT(m_pending.m_active);
        const FrameResources &resources = pendingResources_();
        PPR_ASSERT(resources.m_scene);
        return *resources.m_scene;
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

    std::error_code ReconstructionPass::prepare(const PreRenderContext &context) {
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, m_ready ? std::error_code{} : std::make_error_code(std::errc::not_connected));
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, m_pending.m_active and not m_pending.m_prepared
                                ? std::error_code{}
                                : std::make_error_code(std::errc::operation_not_permitted));

        const PendingFrame &pending = m_pending;
        const FrameResources &resources = pendingResources_();
        if (resources.m_pixel_debug) {
            context.m_encoder.setTextureState(resources.m_scene, baseRange(), rhi::ResourceState::ShaderResource);
            m_pending.m_prepared = true;
            return {};
        }

        rhi::ITexture *const scene = resources.m_scene.get();
        rhi::ITexture *const previous = resources.m_history[pending.m_previous_index].get();
        rhi::ITexture *const next = resources.m_history[pending.m_write_index].get();
        const rhi::ComPtr<rhi::ITextureView> &scene_view = resources.m_scene_view;
        const rhi::ComPtr<rhi::ITextureView> &previous_view = resources.m_history_views[pending.m_previous_index];
        const rhi::ComPtr<rhi::ITextureView> &next_view = resources.m_history_views[pending.m_write_index];

        const float2 jitter = phaseJitter_(pending.m_phase);
        ReconstructionParameters parameters{};
        parameters.m_current_inverse_view_projection = pending.m_camera.m_invert_view_projection;
        parameters.m_previous_view_projection = pending.m_history_valid ? m_history_camera.m_view_projection
                                                                        : pending.m_camera.m_view_projection;
        parameters.m_resolved_extent = pending.m_grid.m_resolved;
        parameters.m_scene_crop_origin = int2{kSceneGuardLead, kSceneGuardLead};
        parameters.m_backing_extent = pending.m_grid.m_backing;
        parameters.m_window_extent = pending.m_grid.m_window;
        parameters.m_previous_window_extent = pending.m_history_valid ? m_history_grid.m_window
                                                                      : pending.m_grid.m_window;
        parameters.m_jitter = jitter;
        parameters.m_pixel_scale = pending.m_grid.m_pixel_scale;
        parameters.m_previous_pixel_scale = pending.m_history_valid ? m_history_grid.m_pixel_scale
                                                                    : pending.m_grid.m_pixel_scale;
        parameters.m_history_valid = pending.m_history_valid ? 1u : 0u;

        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction,
            configureResolveRoot(*m_resolve.m_roots[pending.m_root], parameters, scene_view, previous_view, next_view));

        const rhi::SubresourceRange range = baseRange();
        context.m_encoder.setTextureState(scene, range, rhi::ResourceState::ShaderResource);
        context.m_encoder.setTextureState(previous, range, rhi::ResourceState::ShaderResource);
        context.m_encoder.setTextureState(next, range, rhi::ResourceState::UnorderedAccess);

        const hal::ProfileScope scope{"Hable.Resolve"};
        context.m_encoder.pushDebugGroup("Hable.Resolve", {});
        PPR_DEFER {
            context.m_encoder.popDebugGroup();
        };

        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, encodeDispatch_(m_resolve, pending.m_root, pending.m_grid.m_backing, context));

        // Post-processing in the same stage-B submission reads the written
        // history as a shader resource.
        context.m_encoder.setTextureState(next, range, rhi::ResourceState::ShaderResource);
        m_pending.m_prepared = true;
        return {};
    }

    ResolvedHdrView ReconstructionPass::resolved() const {
        PPR_ASSERT(m_pending.m_active and m_pending.m_prepared);
        const FrameResources &resources = pendingResources_();
        ResolvedHdrView view{};
        view.m_view = resources.m_pixel_debug ? resources.m_scene_view
                                              : resources.m_history_views[m_pending.m_write_index];
        view.m_world = m_pending.m_world;
        view.m_backing = resources.m_backing_extent;
        view.m_valid = m_pending.m_grid.m_resolved;
        return view;
    }

    std::error_code ReconstructionPass::finalize(const PreRenderContext &context) {
        PPR_RETURN_ERROR_ON_FAIL(
            Reconstruction, m_ready ? std::error_code{} : std::make_error_code(std::errc::not_connected));
        if (not m_pending.m_active or not m_pending.m_prepared) {
            return {};
        }

        const FrameResources &resources = pendingResources_();
        const rhi::SubresourceRange range = baseRange();
        if (not resources.m_pixel_debug) {
            context.m_encoder.setTextureState(
                resources.m_history[m_pending.m_write_index], range, rhi::ResourceState::ShaderResource);
        }

        context.m_encoder.setTextureState(resources.m_scene, range, rhi::ResourceState::RenderTarget);
        return {};
    }

    // ------------------------------------------------------------------
    // settlement
    // ------------------------------------------------------------------

    void ReconstructionPass::notifySceneSubmitted(const FenceCompletionValue submit_value) noexcept {
        if (not m_pending.m_active) {
            return;
        }

        FrameResources &resources = pendingResources_();
        resources.m_scene_use = std::max(resources.m_scene_use, submit_value);
    }

    void ReconstructionPass::notifySubmitted(const FenceCompletionValue submit_value) noexcept {
        if (not m_pending.m_active or not m_pending.m_prepared) {
            return;
        }

        FrameResources &resources = pendingResources_();
        resources.m_scene_use = std::max(resources.m_scene_use, submit_value);
        if (not resources.m_pixel_debug) {
            resources.m_history_use = std::max(resources.m_history_use, submit_value);
            m_root_use[m_pending.m_root] = std::max(m_root_use[m_pending.m_root], submit_value);
        }

        if (m_pending.m_tentative) {
            // Acceptance swaps the tentative pair in and retires the old
            // committed pair only after its readers complete.
            deferResources_(std::move(m_committed));
            m_committed = std::move(*m_tentative);
            m_tentative.reset();
        }

        m_history_established = not m_committed.m_pixel_debug;
        m_history_reset = m_history_established and not m_pending.m_history_valid;
        m_history_index = m_pending.m_write_index;
        m_phase = m_pending.m_phase;
        // One accepted update, one step of the probe draw's temporal sequence. The
        // wrap is explicit so the key stays inside its eight bits.
        m_cycle = (m_cycle + 1u) & kCommittedCycleMask;
        m_history_world = m_pending.m_world;
        m_history_grid = m_pending.m_grid;
        m_history_camera = m_pending.m_camera;
        m_history_camera_cut = m_pending.m_camera_cut;
        m_pending = PendingFrame{};
    }

    void ReconstructionPass::discardUnsubmitted() noexcept {
        // Definitely unsubmitted work commits nothing. A tentative allocation
        // is retired after its reported stage-A readers; the committed pair and
        // all accepted history state remain valid.
        if (m_pending.m_tentative and m_tentative) {
            deferResources_(std::move(*m_tentative));
            m_tentative.reset();
        }
        m_pending = PendingFrame{};
    }

    std::error_code ReconstructionPass::collectCompleted(const FenceCompletionValue completed) {
        std::ignore = m_deferred_releases.reclaim(completed);
        return {};
    }
} // namespace pP
