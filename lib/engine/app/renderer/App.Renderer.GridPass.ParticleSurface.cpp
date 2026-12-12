module;
#include "pP/Macros.h"
#include <slang.h>

module engine.app;
import :renderer.grid_pass;
import :renderer.presentation;
import :renderer.world_lighting;
import :renderer.world_lighting_pass;
import std;
import engine.core;
import engine.rhi;
import engine.shader;

namespace pP {
    using pP::make_error_code;

    // ------------------------------------------------------------------
    // screen-space particle surface: GridPass-owned resources and passes
    // ------------------------------------------------------------------
    // One field for non-gas rows, using the prepared IDs and indirect arguments
    // that also feed the separate gas draw:
    //
    //   label selection  R32Uint material and R32Float world front depth;
    //                    transient D32Float selects the nearest projected hit.
    //   presence marker  R32Uint source row per sample footprint. Strict Less
    //                    selects the greatest energy-weighted contribution.
    //                    All four footprints reuse the same D32Float.
    //   accumulation     Q/G carry the winning material's weighted reflectance,
    //                    solid normal or liquid chord/T, opacity and density. T holds
    //                    weighted solid thermal radiance and all-material density.
    //   smoothing        two separable tiled Gaussian dispatches at sigma = 0.15
    //                    world cell (+/-3 sigma), label-masked except for total density.
    //                    Horizontal into scratch, vertical back into the field.
    //   composite        integrate the density contour and the marker's
    //                    contribution on the uncovered part of each footprint;
    //                    reconstruct the material and shade the result.
    //
    // The slot stores only the current render's scratch. Raster outputs clear
    // each frame and both filter dispatches fully rewrite their targets.

    namespace {
        rhi::BufferRange particleSurfaceRange(rhi::IBuffer *const buffer) noexcept {
            return {.offset = 0u, .size = buffer->getDesc().size};
        }

        [[nodiscard]] u32 particleFootprintShift(const CameraSnapshot &camera) noexcept {
            // NDC spans two units, so these offsets are in half-pixel steps.
            const float x = camera.m_jitter.x * camera.m_viewport_size.x;
            const float y = -camera.m_jitter.y * camera.m_viewport_size.y;
            const auto half_pixel_step = [](const float value) {
                constexpr float tolerance = 1.0e-5f;
                return std::abs(value) < tolerance or std::abs(value - 1.0f) < tolerance;
            };

            if (not half_pixel_step(x) or not half_pixel_step(y)) {
                return 0u;
            }

            return u32(x > 0.5f) | (u32(y > 0.5f) << 1u);
        }

        // CPU mirror of grid_tiles.slang's ParticleSurfaceFrame. Field order,
        // widths and offsets are asserted where the program is created.
        struct ParticleSurfaceConstants {
            float m_pixel_world{};
            u32 m_composite_class{};
            float m_slab_thickness{};
            u32 m_sample_count{};
        };
        static_assert(sizeof(ParticleSurfaceConstants) == 16u and alignof(ParticleSurfaceConstants) == 4u);
        static_assert(PPR_OFFSETOF(ParticleSurfaceConstants, m_composite_class) == 4u);
        static_assert(PPR_OFFSETOF(ParticleSurfaceConstants, m_slab_thickness) == 8u);
        static_assert(PPR_OFFSETOF(ParticleSurfaceConstants, m_sample_count) == 12u);
        // A resolved-cell publication can outlive the CH available to this
        // submission. Only advertise CH when the bound view is complete.
        constexpr u32 kParticleSurfaceHasFineCH{4u};

        // CPU mirror of grid_tiles.slang's ParticleSurfaceFilterFrame, the second
        // reflected contract of the surface lane. It carries this frame's own
        // zoom, not a fixed pixel width, so the smoothing is world-sized.
        struct ParticleSurfaceFilterConstants {
            float m_samples_per_cell{};
            float m_sigma_cell{};
            u32 m_halo{};
            u32 m_pad{};
            u32 m_extent_x{};
            u32 m_extent_y{};
            u32 m_pad2{};
            u32 m_pad3{};
        };
        static_assert(sizeof(ParticleSurfaceFilterConstants) == 32u and alignof(ParticleSurfaceFilterConstants) == 4u);
        static_assert(PPR_OFFSETOF(ParticleSurfaceFilterConstants, m_sigma_cell) == 4u);
        static_assert(PPR_OFFSETOF(ParticleSurfaceFilterConstants, m_halo) == 8u);
        static_assert(PPR_OFFSETOF(ParticleSurfaceFilterConstants, m_extent_x) == 16u);

        // Mirrors grid_tiles.slang. Sigma is measured in world native cells;
        // the compute passes stream the full halo through one shared tile.
        constexpr float kParticleSurfaceSmoothingSigma{0.15f};
        constexpr u32 kParticleSurfaceFilterTile{16u};

        // Raw L/D32/Q/G/T + marker, and two L/Q/G/T filter bundles.
        // All 14 images are single-sampled in both scene modes.
        constexpr u64 kParticleSurfaceBytesPerPixel{2u * (4u + 4u + 3u * 8u) + 4u + 4u * 4u};
        static_assert(kParticleSurfaceBytesPerPixel == 84u);
        constexpr u64 kParticleSurfaceMinimumReserve{128ull * 1024ull * 1024ull};
        constexpr u64 kParticleSurfaceBudgetStep{64ull * 1024ull * 1024ull};
        // An actual OOM may pay for one synchronous driver query per 120
        // prepares, even across resizes. The driver supplies no latency bound.
        constexpr u32 kParticleSurfaceFailureRefreshInterval{120u};

        u64 particleSurfaceCeiling(const u64 capacity) noexcept {
            const u64 reserve = std::max(kParticleSurfaceMinimumReserve, capacity / 8u);
            return capacity - std::min(capacity, reserve);
        }

        // Raster samples per world native cell at the particle centre layer. The
        // smoothing sigma and its tap count are both derived from it, so the world
        // width of the filter is constant across the zoom range.
        float particleSurfaceSamplesPerCell(const float cell_size_m, const float pixel_world) noexcept {
            if (not (cell_size_m > 0.0f) or not (pixel_world > 0.0f)) {
                return 0.0f;
            }

            const float samples = cell_size_m / pixel_world;
            return std::isfinite(samples) ? samples : 0.0f;
        }

        // ceil(3*sigma*samples_per_cell).
        u32 particleSurfaceRequiredHalo(const float samples_per_cell) noexcept {
            if (not (samples_per_cell > 0.0f)) {
                return 0u;
            }

            const float required = std::ceil(3.0f * kParticleSurfaceSmoothingSigma * samples_per_cell);
            if (not std::isfinite(required) or required <= 0.0f) {
                return 0u;
            }

            const double max_halo = static_cast<double>(std::numeric_limits<u32>::max());
            return static_cast<u32>(std::min(static_cast<double>(required), max_halo));
        }

        std::error_code createParticleSurfaceProgram(
            rhi::IDevice &device, const shader::SharedModule module, const char *const vertex,
            const char *const fragment, rhi::ComPtr<rhi::IShaderProgram> &program) {
            shader::ComPtr<slang::IEntryPoint> vertex_ep, fragment_ep;
            PPR_RETURN_ERROR_ON_FAIL(GridPass, module->findEntryPointByName(vertex, vertex_ep.writeRef()));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, module->findEntryPointByName(fragment, fragment_ep.writeRef()));

            slang::IComponentType *entries[] = {vertex_ep.get(), fragment_ep.get()};
            rhi::ShaderProgramDesc desc{};
            desc.linkingStyle = rhi::LinkingStyle::SingleProgram;
            desc.slangGlobalScope = module.get();
            desc.slangEntryPoints = entries;
            desc.slangEntryPointCount = 2u;
            shader::Diagnose diagnostics;
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, device.createShaderProgram(desc, program.writeRef(), diagnostics.writeRef()));
            return {};
        }
    }

    // ------------------------------------------------------------------
    // admission and target lifetime
    // ------------------------------------------------------------------

    void GridPass::deriveParticleSurfaceLane_(const bool released_scene) noexcept {
        const ParticleSurfaceLane previous = m_world.m_particle_surface;
        m_world.m_particle_surface = {};
        if ((m_world.m_diagnostic_mode != EGridDiagnosticMode::textured and
                m_world.m_diagnostic_mode != EGridDiagnosticMode::particle_coverage) or
            not m_world.m_gpu_particles) {
            return;
        }

        // The lane must describe the rows this frame draws. A current publication
        // is about to be packed, so its incoming metadata is authoritative; a hold
        // draws the retained accepted rows, so only the accepted packed owner is.
        // The incoming view may be a rejected attempt's inventory while the packed
        // rows are still the previous publication's, which is why the owner is
        // committed with the pack instead of inferred from the latest view.
        const auto &retained = m_world.m_gpu_particles->m_packed_metadata_owner;
        const auto &metadata = not released_scene and retainedGpuParticleCurrent_()
                                   ? m_world.m_gpu_particles->m_view.m_metadata
                                   : retained;
        if (not metadata or metadata->m_moving_count == 0u) {
            return;
        }

        ParticleSurfaceLane lane{};
        // Only the transition diagnostic reads this; the release log level
        // compiles PPR_LOG out, so the counter is otherwise unused.
        [[maybe_unused]] u32 admitted_materials{};
        for (const u32 material: metadata->m_materials) {
            const auto visual = std::ranges::find(
                m_world.m_terrain_visuals, material, &GridTerrainVisual::m_material_id);
            if (visual == m_world.m_terrain_visuals.end()) {
                continue;
            }

            // Particle forms are optical even when their terrain palette row
            // remains opaque. Match particleRoleVisual in the shader.
            lane.m_admitted = true;
            const auto draw_class = (visual->m_surface_flags & (kGridSurfaceOpticalBlend | kGridSurfaceParticleForm)) !=
                                            0u
                                        ? EGridParticleDrawClass::optical
                                        : EGridParticleDrawClass::opaque;
            lane.m_class_mask |= 1u << static_cast<u32>(draw_class);
            const bool liquid = (visual->m_surface_flags & kGridSurfaceParticleLiquid) != 0u and
                                (visual->m_surface_flags & kGridSurfaceParticleSolid) == 0u;
            lane.m_transmissive_liquid |= liquid and draw_class == EGridParticleDrawClass::optical;
            ++admitted_materials;
        }

        if (not lane.admitted()) {
            return;
        }

        m_world.m_particle_surface = lane;
        if (lane != previous) {
            // Transition-only diagnostic: an unchanged admission is not re-logged
            // on every preparation.
            PPR_LOG(
                GridPass, debug, "particle surface lane admitted",
                {
                    {"palette_materials", admitted_materials},
                    {"moving_rows", metadata->m_moving_count},
                    {"class_mask", lane.m_class_mask},
                });
        }
    }

    std::error_code GridPass::prepareSceneParticleGuard_() {
        if (not m_scene_particle_raster or not m_world.m_particle_surface.admitted()) {
            return {};
        }

        const auto guarded = guardParticleRaster(m_scene_particle_raster->m_camera);
        PPR_RETURN_ERROR_ON_FAIL(GridPass, guarded);
        *m_scene_particle_raster = *guarded;
        return {};
    }

    void GridPass::setParticleTargetAllocationFailureForTest(
        const u32 successful_creates_before_failure, const std::error_code error) noexcept {
        // A clear code disarms: the seam must never report success in place of a
        // texture creation it declined to attempt.
        if (not error) {
            m_particle_target_failure_remaining.reset();
            m_particle_target_failure_error = {};
            return;
        }

        m_particle_target_failure_remaining = successful_creates_before_failure;
        m_particle_target_failure_error = error;
    }

    void GridPass::preserveParticleSelectionDepthForTest() noexcept {
        PPR_ASSERT(std::ranges::none_of(m_particle_surface_slots, [](const auto &slot) {
            return slot.m_depth.get() != nullptr;
        }));
        m_particle_surface_readback = true;
    }

    void GridPass::preserveUnfilteredParticleFieldForTest() noexcept {
        PPR_ASSERT(std::ranges::none_of(m_particle_surface_slots, [](const auto &slot) {
            return slot.m_field.m_label.get() != nullptr;
        }));
        m_particle_surface_preserve_unfiltered_for_test = true;
    }

    void GridPass::retireParticleSurfaceSlot_(const u32 index) noexcept {
        // Roots retain views independently of the slot. Drop those bindings
        // first so retirement actually releases the images before a resize.
        for (auto *const cache:
            {&m_particle_surface_marker_pipeline, &m_particle_surface_select_pipeline,
                &m_particle_surface_accumulate_pipeline, &m_particle_surface_composite_opaque_pipeline,
                &m_particle_surface_composite_optical_pipeline, &m_particle_surface_layer_pipeline,
                &m_particle_scene_pipelines[0u], &m_particle_scene_pipelines[1u], &m_particle_scene_pipelines[2u]}) {
            if (not *cache) {
                continue;
            }

            auto &pipeline = **cache;
            pipeline.m_slot_frame_cursors[index] = {};
            pipeline.m_slot_roots[index].setNull();
            pipeline.m_slot_backdrop_owners[index].clear();
            pipeline.m_slot_particle_buffers[index] = nullptr;
            pipeline.m_slot_backdrop_views[index] = nullptr;
            pipeline.m_slot_atlases[index] = nullptr;
            pipeline.m_slot_encoded[index] = false;
            pipeline.m_slot_stale_bindings[index] = false;
            pipeline.m_slot_last_use[index] = kFenceValueNone;
        }

        m_particle_surface_filter_horizontal.m_roots[index].setNull();
        m_particle_surface_filter_vertical.m_roots[index].setNull();
        m_particle_surface_slots[index] = {};
    }

    Expected<EParticleSurfaceUnavailable> GridPass::allocateParticleSurfaceTarget_(
        rhi::IDevice &device, ParticleSurfaceSlot &slot, const u32 width, const u32 height, const u64 image_bytes) {
        PPR_ASSERT(not slot.m_field.m_label);
        ++m_particle_surface_allocation_attempts;

        // One-shot test seam: the successful creates counted here are target
        // textures only, never views, pipelines, samplers or unrelated textures.
        const auto create_texture = [&](rhi::TextureDesc texture_desc, rhi::ITexture **out) -> std::error_code {
            if (m_particle_target_failure_remaining) {
                if (*m_particle_target_failure_remaining == 0u) {
                    const std::error_code error = m_particle_target_failure_error;
                    m_particle_target_failure_remaining.reset();
                    return error;
                }

                --*m_particle_target_failure_remaining;
            }

            if (m_particle_surface_readback) {
                texture_desc.usage = static_cast<rhi::TextureUsage>(
                    static_cast<u32>(texture_desc.usage) | static_cast<u32>(rhi::TextureUsage::CopySource));
            }

            return rhi::make_error_code(rhi::countFrameResource(device.createTexture(texture_desc, nullptr, out)));
        };

        // No root sees the bundle until all textures and views are ready.
        // Stop touching RHI at the first failure; the local owns the partial
        // bundle until rollback, with one admission result at the boundary.
        ParticleSurfaceSlot bundle{};
        std::error_code creation_error{};
        const auto create_target = [&](const rhi::TextureDesc &desc, rhi::ComPtr<rhi::ITexture> &texture,
                                       rhi::ComPtr<rhi::ITextureView> &view) {
            if (creation_error) {
                return;
            }

            creation_error = create_texture(desc, texture.writeRef());
            if (not creation_error) {
                creation_error = rhi::make_error_code(texture->getDefaultView(view.writeRef()));
            }
        };

        rhi::TextureDesc desc{};
        desc.type = rhi::TextureType::Texture2D;
        desc.size = {.width = width, .height = height, .depth = 1u};
        desc.arrayLength = 1u;
        desc.mipCount = 1u;
        desc.memoryType = rhi::MemoryType::DeviceLocal;

        // Reuse D32 for the four coverage winners, then the physical front.
        desc.format = rhi::Format::D32Float;
        desc.usage = rhi::TextureUsage::DepthStencil;
        desc.defaultState = rhi::ResourceState::DepthWrite;
        desc.label = "grid particle surface selection depth";
        create_target(desc, bundle.m_depth, bundle.m_depth_view);

        desc.format = rhi::Format::R32Uint;
        desc.type = rhi::TextureType::Texture2DArray;
        desc.arrayLength = static_cast<u32>(bundle.m_marker_layers.size());
        desc.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::ShaderResource));
        desc.defaultState = rhi::ResourceState::ShaderResource;
        desc.label = "grid particle surface marker";
        create_target(desc, bundle.m_marker, bundle.m_marker_view);
        for (u32 sample = 0u; sample < desc.arrayLength and not creation_error; ++sample) {
            rhi::TextureViewDesc view{};
            view.subresourceRange = {.layer = sample, .layerCount = 1u, .mip = 0u, .mipCount = 1u};
            creation_error = rhi::make_error_code(
                bundle.m_marker->createView(view, bundle.m_marker_layers[sample].writeRef()));
        }

        // Bundle A starts as render targets and holds the filtered result;
        // bundle B is only used by the separable kernels.
        const auto create_bundle = [&](const char *const label, const bool raster, ParticleSurfaceBundle &into) {
            rhi::TextureDesc scratch{};
            scratch.type = rhi::TextureType::Texture2D;
            scratch.size = {.width = width, .height = height, .depth = 1u};
            scratch.arrayLength = 1u;
            scratch.mipCount = 1u;
            scratch.memoryType = rhi::MemoryType::DeviceLocal;
            u32 usage = static_cast<u32>(rhi::TextureUsage::ShaderResource) |
                        static_cast<u32>(rhi::TextureUsage::UnorderedAccess);
            if (raster) {
                usage |= static_cast<u32>(rhi::TextureUsage::RenderTarget);
            }

            scratch.usage = static_cast<rhi::TextureUsage>(usage);
            scratch.defaultState = rhi::ResourceState::ShaderResource;
            scratch.label = label;

            scratch.format = rhi::Format::R32Uint;
            create_target(scratch, into.m_label, into.m_label_view);

            scratch.format = rhi::Format::R32Float;
            create_target(scratch, into.m_front_depth, into.m_front_depth_view);

            scratch.format = rhi::Format::RGBA16Float;
            create_target(scratch, into.m_base, into.m_base_view);
            create_target(scratch, into.m_normal, into.m_normal_view);
            create_target(scratch, into.m_thermal, into.m_thermal_view);
        };

        create_bundle("grid particle surface field", true, bundle.m_field);
        create_bundle("grid particle surface horizontal scratch", false, bundle.m_horizontal);
        if (m_particle_surface_preserve_unfiltered_for_test) {
            create_bundle("grid particle surface unaliased test reference", false, bundle.m_reference_for_test);
        }

        if (creation_error == std::errc::not_enough_memory or
            creation_error == rhi::make_error_code(rhi::errc::not_available)) {
            return EParticleSurfaceUnavailable::allocation_failed;
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, creation_error);

        bundle.m_image_bytes = image_bytes;
        bundle.m_width = width;
        bundle.m_height = height;
        bundle.m_spatial_msaa = m_spatial_msaa;
        slot = std::move(bundle);
        return EParticleSurfaceUnavailable::none;
    }

    float GridPass::particleSurfacePixelWorld_(const CameraSnapshot &camera) const noexcept {
        // Orthographic admission: the camera's own scale is already world metres
        // per raster pixel, so the quad padding and the cull-plane guard are the
        // same number with no projection maths.
        if (camera.m_camera_mode == ECameraProjection::orthographic and
            std::isfinite(camera.m_ortho_scale) and
            camera.m_ortho_scale > 0.0f) {
            return camera.m_ortho_scale;
        }

        const float2 extent = camera.m_viewport_size;
        if (not (extent.x > 0.0f) or not (extent.y > 0.0f)) {
            return 0.0f;
        }

        // Perspective may change the pitch over the raster. Take the largest
        // of the centre and four edge midpoints on the particle centre layer.
        const float layer = 0.5f * visualSlabThickness_();
        const auto plane_point = [&camera, layer](const float2 ndc) noexcept {
            const float4 near_h = float4{ndc.x, ndc.y, 0.0f, 1.0f} * camera.m_invert_jittered_view_projection;
            const float4 far_h = float4{ndc.x, ndc.y, 1.0f, 1.0f} * camera.m_invert_jittered_view_projection;
            if (near_h.w == 0.0f or far_h.w == 0.0f) {
                return float2{0.0f, 0.0f};
            }

            const float3 near_point = near_h.xyz / near_h.w;
            const float3 direction = far_h.xyz / far_h.w - near_point;
            const float t = std::abs(direction.z) > 1.0e-8f ? (layer - near_point.z) / direction.z : 0.0f;
            return float2{near_point.x + direction.x * t, near_point.y + direction.y * t};
        };

        const float2 pixel_ndc{2.0f / extent.x, 2.0f / extent.y};
        const std::array<float2, 5u> samples{
            float2{0.0f, 0.0f}, float2{-1.0f, 0.0f}, float2{1.0f, 0.0f}, float2{0.0f, -1.0f}, float2{0.0f, 1.0f}};
        float guard = 0.0f;
        for (const float2 &ndc: samples) {
            const float2 base = plane_point(ndc);
            const float2 along_x = plane_point(ndc + float2{pixel_ndc.x, 0.0f}) - base;
            const float2 along_y = plane_point(ndc + float2{0.0f, pixel_ndc.y}) - base;
            guard = std::max({guard, length(along_x), length(along_y)});
        }

        return std::isfinite(guard) ? guard : 0.0f;
    }

    // ------------------------------------------------------------------
    // programs and signature-keyed pipelines
    // ------------------------------------------------------------------

    std::error_code GridPass::createParticleSurfacePrograms_(
        IShaderService &service, rhi::IDevice &device, const std::filesystem::path &content_dir) {
        shader::SharedModule module{};
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, service.loadModuleFromFile(
                          content_dir / TEXT("shaders") / TEXT("grid_tiles.slang"), "grid_tiles", module.writeRef()));

        // Reflect the lane constant buffer the three passes share. A target that
        // widens a field or reorders the word fails program creation here instead
        // of misreading the raster scale or composite class.
        auto *const layout = module->getLayout();
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, layout != nullptr ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        slang::TypeLayoutReflection *lane_frame{};
        for (unsigned index = 0u; index < layout->getParameterCount(); ++index) {
            auto *const parameter = layout->getParameterByIndex(index);
            if (std::string_view{parameter->getName()} == "g_particle_surface") {
                lane_frame = parameter->getTypeLayout()->getElementTypeLayout();
                break;
            }
        }

        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, lane_frame != nullptr and
                              lane_frame->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM) == sizeof(ParticleSurfaceConstants)
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));
        for (const auto &[name, offset]: std::array<std::pair<const char *, u32>, 4u>{
                 std::pair{"m_pixel_world", 0u}, {"m_composite_class", 4u}, {"m_slab_thickness", 8u},
                 {"m_sample_count", 12u}}) {
            bool matched = false;
            const auto scalar = offset == 0u or offset == 8u ? slang::TypeReflection::Float32
                                                             : slang::TypeReflection::UInt32;
            for (unsigned index = 0u; index < lane_frame->getFieldCount(); ++index) {
                auto *const field = lane_frame->getFieldByIndex(index);
                if (std::string_view{field->getName()} == name) {
                    matched = field->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM) == offset and
                              field->getTypeLayout()->getType()->getScalarType() == scalar;
                    break;
                }
            }

            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, matched ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        }

        // The smoothing constant block is the lane's second reflected contract: a
        // widened block or a reordered word must fail creation here instead of
        // misreading the zoom, the halo or the field extent.
        slang::TypeLayoutReflection *filter_frame{};
        for (unsigned index = 0u; index < layout->getParameterCount(); ++index) {
            auto *const parameter = layout->getParameterByIndex(index);
            if (std::string_view{parameter->getName()} == "g_particle_filter") {
                filter_frame = parameter->getTypeLayout()->getElementTypeLayout();
                break;
            }
        }

        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, filter_frame != nullptr and filter_frame->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM) ==
                                                      sizeof(ParticleSurfaceFilterConstants)
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));
        for (const auto &[name, offset]: std::array<std::pair<const char *, u32>, 4u>{
                 std::pair{"m_samples_per_cell", 0u}, {"m_sigma_cell", 4u}, {"m_halo", 8u}, {"m_extent_x", 16u}}) {
            bool matched = false;
            for (unsigned index = 0u; index < filter_frame->getFieldCount(); ++index) {
                auto *const field = filter_frame->getFieldByIndex(index);
                if (std::string_view{field->getName()} == name) {
                    matched = field->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM) == offset;
                    break;
                }
            }

            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, matched ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        }

        const auto create = [&](const char *const vertex, const char *const fragment,
                                rhi::ComPtr<rhi::IShaderProgram> &program) -> std::error_code {
            return createParticleSurfaceProgram(device, module, vertex, fragment, program);
        };

        // Selection is a separate program: it writes the integer label plus
        // SV_Depth and must not blend. The marker pass is its own program for the
        // same reason: a winner record plus a synthetic distance, no label, no
        // attribute sum. Accumulation and the two composites are separate programs
        // so each entry declares only the inputs it reads.
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            create("vertexParticleSurfaceSelect", "fragmentParticleSurfaceSelect", m_particle_surface_select_program));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            create("vertexParticleSurfaceMarker", "fragmentParticleSurfaceMarker", m_particle_surface_marker_program));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, create(
                          "vertexParticleSurfaceSplat", "fragmentParticleSurfaceAccumulate",
                          m_particle_surface_accumulate_program));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, create(
                          "vertexParticleSurfaceComposite", "fragmentParticleSurfaceComposite",
                          m_particle_surface_composite_program));
        // The two separable smoothing passes. Each is its own compute program with
        // its own pipeline and one root per ring slot: a root's bindings are
        // authored once per frame, so the two dispatches cannot share one root even
        // though they run the same source template.
        const auto create_filter = [&](const char *const entry, ParticleSurfaceFilterProgram &into) -> std::error_code {
            shader::ComPtr<slang::IEntryPoint> point;
            PPR_RETURN_ERROR_ON_FAIL(GridPass, module->findEntryPointByName(entry, point.writeRef()));
            slang::IComponentType *entries[] = {point.get()};
            rhi::ShaderProgramDesc desc{};
            desc.linkingStyle = rhi::LinkingStyle::SingleProgram;
            desc.slangGlobalScope = module.get();
            desc.slangEntryPoints = entries;
            desc.slangEntryPointCount = 1u;
            shader::Diagnose diagnostics;
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, device.createShaderProgram(desc, into.m_program.writeRef(), diagnostics.writeRef()));

            rhi::ComputePipelineDesc pipeline{};
            pipeline.program = into.m_program;
            pipeline.label = entry;
            PPR_RETURN_ERROR_ON_FAIL(GridPass, device.createComputePipeline(pipeline, into.m_pipeline.writeRef()));

            return {};
        };
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, create_filter("smoothParticleSurfaceHorizontal", m_particle_surface_filter_horizontal));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, create_filter("smoothParticleSurfaceVertical", m_particle_surface_filter_vertical));
        return {};
    }

    Expected<GridPass::GridCachedPipeline *> GridPass::particleSurfacePipeline_(
        rhi::IDevice &device, const RenderPipelineSignature &signature, rhi::IShaderProgram *const program,
        std::optional<RenderPipelineKey> &key, std::optional<GridCachedPipeline> &cache,
        const EParticleSurfacePipelineState state, const bool depth_write, const char *const label,
        const bool write_motion) {
        const auto formats = signature.colorFormats();
        const bool particle_layers = signature.hasParticleLayers();
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, program != nullptr and not formats.empty() and (formats.size() <= 3u or particle_layers)
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));

        const bool composite = state == EParticleSurfacePipelineState::composite;
        const bool dynamic_alpha = composite and m_spatial_msaa and signature.m_sample_count == SampleCount::x4;
        if (cache and ((key and static_cast<const RenderPipelineSignature &>(*key) != signature) or
                          cache->m_pipeline->getProgram() != program or
                          (composite and (cache->m_pipeline->getDesc().targets[0].alpha.srcFactor ==
                                             rhi::BlendFactor::Zero) != dynamic_alpha))) {
            const auto last_reader = std::ranges::max(cache->m_slot_last_use);
            m_deferred_releases.defer(last_reader, [held = std::move(*cache)]() mutable { held = {}; });
            cache.reset();
            key.reset();
        }

        if (not cache) {
            std::array<rhi::ColorTargetDesc, RenderPipelineSignature::kMaxColorFormats> targets{};
            for (u32 index = 0u; index < formats.size(); ++index) {
                auto &target = targets[index];
                target.format = formats[index];
                if (index == 1u and (signature.hasSceneMotion() or particle_layers)) {
                    target.writeMask = write_motion and not depth_write ? rhi::RenderTargetWriteMask::All
                                                                        : rhi::RenderTargetWriteMask::None;
                    continue;
                }

                if (index >= 2u and particle_layers) {
                    target.writeMask = depth_write ? rhi::RenderTargetWriteMask::None : rhi::RenderTargetWriteMask::All;
                    continue;
                }

                switch (state) {
                    case EParticleSurfacePipelineState::selection:
                    case EParticleSurfacePipelineState::layer:
                        // Winners and composed layer samples replace the clear.
                        target.enableBlend = false;
                        break;
                    case EParticleSurfacePipelineState::attributes:
                        // One/One/Add on every component: the accumulation adds
                        // this fragment's weighted base, density, normal, alpha
                        // and thermal radiance without reading the target.
                        target.enableBlend = true;
                        target.color = {rhi::BlendFactor::One, rhi::BlendFactor::One, rhi::BlendOp::Add};
                        target.alpha = target.color;
                        break;
                    case EParticleSurfacePipelineState::composite:
                        // The composite blends premultiplied once: C*P over the scene.
                        target.enableBlend = true;
                        target.color = {rhi::BlendFactor::One, rhi::BlendFactor::InvSrcAlpha, rhi::BlendOp::Add};
                        // Hable alpha is eligibility, independent of RGB coverage.
                        target.alpha =
                            dynamic_alpha
                                ? rhi::
                                      AspectBlendDesc{rhi::BlendFactor::Zero, rhi::BlendFactor::Zero, rhi::BlendOp::Add}
                                : target.color;
                        break;
                    case EParticleSurfacePipelineState::scene_preserve:
                    case EParticleSurfacePipelineState::scene_dynamic:
                        target.enableBlend = true;
                        target.color = {rhi::BlendFactor::One, rhi::BlendFactor::InvSrcAlpha, rhi::BlendOp::Add};
                        // Source alpha is coverage/opacity, destination alpha is Hable eligibility.
                        target.alpha = {
                            rhi::BlendFactor::Zero,
                            state == EParticleSurfacePipelineState::scene_dynamic ? rhi::BlendFactor::Zero
                                                                                  : rhi::BlendFactor::One,
                            rhi::BlendOp::Add};
                        break;
                    case EParticleSurfacePipelineState::scene_opaque_depth:
                        target.writeMask = static_cast<rhi::RenderTargetWriteMask>(0u);
                        break;
                }
            }

            const bool selection = state == EParticleSurfacePipelineState::selection;
            const bool depth_test = selection or
                                    composite or
                                    state == EParticleSurfacePipelineState::scene_opaque_depth;
            rhi::RenderPipelineDesc desc{};
            desc.program = program;
            desc.primitiveTopology = rhi::PrimitiveTopology::TriangleList;
            desc.targets = targets.data();
            desc.targetCount = static_cast<u32>(formats.size());
            desc.multisample.sampleCount = static_cast<u32>(signature.m_sample_count);
            desc.multisample.sampleQuality = signature.m_sample_quality;
            desc.depthStencil.format = signature.m_depth_stencil_format.value_or(rhi::Format::Undefined);
            desc.depthStencil.depthTestEnable = depth_test and signature.m_depth_stencil_format.has_value();
            desc.depthStencil.depthWriteEnable = desc.depthStencil.depthTestEnable and (selection or depth_write);
            // Strict Less keeps the nearest selection hit and lets already
            // rasterized scene geometry own exact composite depth ties.
            desc.depthStencil.depthFunc = rhi::ComparisonFunc::Less;
            desc.rasterizer.cullMode = rhi::CullMode::None;
            desc.label = label;

            GridCachedPipeline value;
            const auto result = rhi::countFrameResource(device.createRenderPipeline(desc, value.m_pipeline.writeRef()));
            const auto pipeline_error = rhi::make_error_code(result);
            if (pipeline_error) {
                const auto message = std::format(
                    "Grid particle-surface pipeline creation failed result={} category={} cause={} label={} "
                    "entries={} samples={} targets={} depth_format={} state={} depth_test={} depth_write={}",
                    static_cast<int>(result), pipeline_error.category().name(), pipeline_error.message(), label,
                    program->getDesc().slangEntryPointCount, desc.multisample.sampleCount, desc.targetCount,
                    static_cast<int>(desc.depthStencil.format), static_cast<int>(state),
                    desc.depthStencil.depthTestEnable, desc.depthStencil.depthWriteEnable);
                PPR_LOG_RAW(GridPass, error, message);
            }

            PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, pipeline_error);
            cache.emplace(std::move(value));
            key.emplace(signature);
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, ensurePipelineRoots_(device, *cache));
        return &*cache;
    }

    // ------------------------------------------------------------------
    // pre-render selection and accumulation
    // ------------------------------------------------------------------

    std::error_code GridPass::encodeParticleSurfacePasses_(
        const PreRenderContext &context, ParticleSurfaceSlot &slot, const u32 slot_index, const rhi::Viewport &viewport,
        const rhi::ScissorRect &scissor) {
        // The prepared draw source is required: a hold presents its retained rows,
        // and an admitted field without them is a caller error rather than an empty
        // draw. An unprepared publication (no rows ever packed) legitimately draws
        // nothing and both passes still clear.
        const bool draw = m_world.m_gpu_particles and m_world.m_gpu_particles->m_prepared;
        rhi::IBuffer *packed{};
        rhi::IBuffer *conic{};
        rhi::IBuffer *ids{};
        rhi::IBuffer *args{};
        if (draw) {
            auto &storage = *m_world.m_gpu_particles;
            auto &particle_slot = storage.m_slots[storage.m_selected_slot];
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, storage.m_packed and particle_slot.m_ids and particle_slot.m_args
                              ? std::error_code{}
                              : std::make_error_code(std::errc::state_not_recoverable));
            packed = storage.m_packed;
            conic = particle_slot.m_conic.get();
            ids = particle_slot.m_ids;
            args = particle_slot.m_args;
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass,
                conic != nullptr ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));
        }

        // Every root that this frame's raster passes use is fully rebound: roots are
        // per pipeline AND per slot, so a slot a given pass has never visited
        // inherits nothing.
        const std::array raster_viewport{viewport.originX, viewport.originY, viewport.extentX, viewport.extentY};
        const auto bind_common = [&](rhi::ShaderCursor &cursor, const u32 marker_sample = 0u) -> std::error_code {
            u32 availability{};
            PPR_RETURN_ERROR_ON_FAIL(GridPass, bindParticleSurfaceInputs_(context.m_device, cursor, availability));
            rhi::ShaderCursor frame_cursor{};
            PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_grid_frame"].getDereferenced(frame_cursor));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, uploadParticleSurfaceFrame_(frame_cursor, availability));
            // Selection and accumulation rays use this pass's exact guarded raster.
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, frame_cursor["m_viewport"].setData(raster_viewport.data(), sizeof(raster_viewport)));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, bindGridPass_(cursor, 0u, EGridParticleDrawClass::opaque));

            ParticleSurfaceConstants constants{};
            constants.m_pixel_world = m_particle_surface_pixel_world;
            constants.m_slab_thickness = visualSlabThickness_();
            constants.m_sample_count = marker_sample;
            const rhi::ShaderCursor lane_field = cursor["g_particle_surface"];
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass,
                lane_field.isValid() ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));
            rhi::ShaderCursor lane_cursor{};
            PPR_RETURN_ERROR_ON_FAIL(GridPass, lane_field.getDereferenced(lane_cursor));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, lane_cursor.setData(&constants, sizeof(constants)));
            return {};
        };

        const auto bind_draw_source = [&](rhi::ShaderCursor &cursor) -> std::error_code {
            if (not draw) {
                return {};
            }

            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, cursor["g_particles"].setBinding(rhi::Binding(packed, particleSurfaceRange(packed))));
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, cursor["g_particle_conic"].setBinding(rhi::Binding(conic, particleSurfaceRange(conic))));
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, cursor["g_particle_ids"].setBinding(rhi::Binding(ids, particleSurfaceRange(ids))));
            return {};
        };

        constexpr rhi::SubresourceRange whole{.layer = 0u, .layerCount = 1u, .mip = 0u, .mipCount = 1u};
        const auto state = [&](rhi::ITexture *const texture, const rhi::ResourceState resource_state) {
            if (texture) {
                context.m_encoder.setTextureState(texture, whole, resource_state);
            }
        };

        // --- minimum-presence marker -----------------------------------
        // Select the most energy-weighted coverage for each footprint over
        // the same prepared rows as the splat. The four passes share 1x D32.
        RenderPipelineSignature marker_signature{};
        marker_signature.m_color_formats[0] = rhi::Format::R32Uint;
        marker_signature.m_color_format_count = 1u;
        marker_signature.m_depth_stencil_format = rhi::Format::D32Float;
        marker_signature.m_sample_count = SampleCount::x1;
        const auto marker = particleSurfacePipeline_(
            context.m_device, marker_signature, m_particle_surface_marker_program.get(), m_particle_surface_marker_key,
            m_particle_surface_marker_pipeline, EParticleSurfacePipelineState::selection, true,
            "grid particle surface marker pipeline");
        PPR_RETURN_ERROR_ON_FAIL(GridPass, marker);

        state(slot.m_depth.get(), rhi::ResourceState::DepthWrite);

        rhi::RenderPassColorAttachment marker_attachment{};
        marker_attachment.loadOp = rhi::LoadOp::Clear;
        marker_attachment.storeOp = rhi::StoreOp::Store;
        // The zero clear is the empty record: material zero owns nothing.
        rhi::RenderPassDepthStencilAttachment marker_depth{};
        marker_depth.view = slot.m_depth_view;
        marker_depth.depthLoadOp = rhi::LoadOp::Clear;
        // The marker distance is consumed only by this pass; the selection pass
        // clears the same synthetic buffer immediately afterwards.
        marker_depth.depthStoreOp = rhi::StoreOp::DontCare;
        marker_depth.depthClearValue = 1.0f;

        for (u32 sample = 0u; sample < slot.m_marker_layers.size(); ++sample) {
            if (sample != 0u) {
                context.m_encoder.globalBarrier();
            }

            const rhi::SubresourceRange layer{.layer = sample, .layerCount = 1u, .mip = 0u, .mipCount = 1u};
            context.m_encoder.setTextureState(slot.m_marker.get(), layer, rhi::ResourceState::RenderTarget);
            marker_attachment.view = slot.m_marker_layers[sample];

            auto &root = sample == 0u ? (*marker)->m_slot_roots[slot_index]
                                      : slot.m_additional_marker_roots[sample - 1u];
            if (not root) {
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, rhi::countFrameResource(context.m_device.createRootShaderObject(
                                  m_particle_surface_marker_program, root.writeRef())));
            }

            rhi::RenderPassDesc pass_desc{};
            pass_desc.colorAttachments = &marker_attachment;
            pass_desc.colorAttachmentCount = 1u;
            pass_desc.depthStencilAttachment = &marker_depth;
            auto *const pass = context.m_encoder.beginRenderPass(pass_desc);
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, pass != nullptr ? std::error_code{} : std::make_error_code(std::errc::io_error));
            pass->pushDebugGroup("Particles.Surface.Marker", {});
            PPR_DEFER {
                pass->popDebugGroup();
                pass->end();
            };
            pass->setRenderState(
                {.viewports = {viewport},
                    .viewportCount = 1u,
                    .scissorRects = {scissor},
                    .scissorRectCount = 1u,
                    .vertexBuffers = {},
                    .indexBuffer = {}});

            rhi::ShaderCursor cursor{root.get()};
            PPR_RETURN_ERROR_ON_FAIL(GridPass, bind_common(cursor, sample));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, bind_draw_source(cursor));
            pass->bindPipeline((*marker)->m_pipeline, root.get());
            markPipelineUse_(**marker, slot_index);
            if (draw) {
                pass->drawIndirect(1u, rhi::BufferOffsetPair{args});
                ++m_draw_commands;
            }
        }
        if (draw and m_particle_timing_queries) {
            context.m_encoder.writeTimestamp(m_particle_timing_queries, 7u);
        }

        // Both winner passes use the slot's D32 in separate passes. Order the
        // writes before physical selection clears the marker distance, and
        // publish the record to the composite's later read.
        context.m_encoder.globalBarrier();
        const rhi::SubresourceRange marker_layers{
            .layer = 0u, .layerCount = static_cast<u32>(slot.m_marker_layers.size()), .mip = 0u, .mipCount = 1u};
        context.m_encoder.setTextureState(slot.m_marker.get(), marker_layers, rhi::ResourceState::ShaderResource);

        // --- selection -------------------------------------------------
        RenderPipelineSignature selection_signature{};
        selection_signature.m_color_formats[0] = rhi::Format::R32Uint;
        selection_signature.m_color_formats[1] = rhi::Format::R32Float;
        selection_signature.m_color_format_count = 2u;
        selection_signature.m_depth_stencil_format = rhi::Format::D32Float;
        selection_signature.m_sample_count = SampleCount::x1;
        const auto selection = particleSurfacePipeline_(
            context.m_device, selection_signature, m_particle_surface_select_program.get(),
            m_particle_surface_select_key, m_particle_surface_select_pipeline, EParticleSurfacePipelineState::selection,
            true, "grid particle surface selection pipeline");
        PPR_RETURN_ERROR_ON_FAIL(GridPass, selection);

        auto &field = slot.m_field;
        state(field.m_label.get(), rhi::ResourceState::RenderTarget);
        state(field.m_front_depth.get(), rhi::ResourceState::RenderTarget);
        state(slot.m_depth.get(), rhi::ResourceState::DepthWrite);

        std::array<rhi::RenderPassColorAttachment, 2u> selection_attachments{};
        selection_attachments[0] = {
            .view = field.m_label_view, .loadOp = rhi::LoadOp::Clear, .storeOp = rhi::StoreOp::Store};
        selection_attachments[1] = {
            .view = field.m_front_depth_view, .loadOp = rhi::LoadOp::Clear, .storeOp = rhi::StoreOp::Store};
        // Empty texel: the default zero clear means no material owns it and no
        // composite reconstructs there.
        rhi::RenderPassDepthStencilAttachment depth_attachment{};
        depth_attachment.view = slot.m_depth_view;
        depth_attachment.depthLoadOp = rhi::LoadOp::Clear;
        // Physical D32 is transient; readers use the separate linear front. Only the
        // fixed-input fixture retains D32 to compare against the closed form.
        depth_attachment.depthStoreOp = m_particle_surface_readback ? rhi::StoreOp::Store : rhi::StoreOp::DontCare;
        depth_attachment.depthClearValue = 1.0f;

        {
            rhi::RenderPassDesc pass_desc{};
            pass_desc.colorAttachments = selection_attachments.data();
            pass_desc.colorAttachmentCount = static_cast<u32>(selection_attachments.size());
            pass_desc.depthStencilAttachment = &depth_attachment;
            auto *const pass = context.m_encoder.beginRenderPass(pass_desc);
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, pass != nullptr ? std::error_code{} : std::make_error_code(std::errc::io_error));
            pass->pushDebugGroup("Particles.Surface.Selection", {});
            PPR_DEFER {
                pass->popDebugGroup();
                pass->end();
            };
            pass->setRenderState(
                {.viewports = {viewport},
                    .viewportCount = 1u,
                    .scissorRects = {scissor},
                    .scissorRectCount = 1u,
                    .vertexBuffers = {},
                    .indexBuffer = {}});

            rhi::ShaderCursor cursor{(*selection)->m_slot_roots[slot_index].get()};
            PPR_RETURN_ERROR_ON_FAIL(GridPass, bind_common(cursor));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, bind_draw_source(cursor));
            pass->bindPipeline((*selection)->m_pipeline, (*selection)->m_slot_roots[slot_index].get());
            markPipelineUse_(**selection, slot_index);
            if (draw) {
                pass->drawIndirect(1u, rhi::BufferOffsetPair{args});
                ++m_draw_commands;
            }
        }
        if (draw and m_particle_timing_queries) {
            context.m_encoder.writeTimestamp(m_particle_timing_queries, 3u);
        }

        // The completed label is read by every accumulation fragment.
        state(field.m_label.get(), rhi::ResourceState::ShaderResource);

        // --- accumulation ----------------------------------------------
        RenderPipelineSignature attribute_signature{};
        attribute_signature.m_color_formats[0] = rhi::Format::RGBA16Float;
        attribute_signature.m_color_formats[1] = rhi::Format::RGBA16Float;
        attribute_signature.m_color_formats[2] = rhi::Format::RGBA16Float;
        attribute_signature.m_color_format_count = 3u;
        attribute_signature.m_sample_count = SampleCount::x1;
        const auto accumulation = particleSurfacePipeline_(
            context.m_device, attribute_signature, m_particle_surface_accumulate_program.get(),
            m_particle_surface_accumulate_key, m_particle_surface_accumulate_pipeline,
            EParticleSurfacePipelineState::attributes, false, "grid particle surface attribute pipeline");
        PPR_RETURN_ERROR_ON_FAIL(GridPass, accumulation);

        state(field.m_base.get(), rhi::ResourceState::RenderTarget);
        state(field.m_normal.get(), rhi::ResourceState::RenderTarget);
        state(field.m_thermal.get(), rhi::ResourceState::RenderTarget);

        // The attribute targets clear to exact zero every rendered frame; a
        // cleared target is the empty field, never last frame's sums.
        std::array<rhi::RenderPassColorAttachment, 3u> attributes{};
        attributes[0].loadOp = rhi::LoadOp::Clear;
        attributes[0].storeOp = rhi::StoreOp::Store;
        attributes[0].view = field.m_base_view;
        attributes[1].loadOp = rhi::LoadOp::Clear;
        attributes[1].storeOp = rhi::StoreOp::Store;
        attributes[1].view = field.m_normal_view;
        attributes[2].loadOp = rhi::LoadOp::Clear;
        attributes[2].storeOp = rhi::StoreOp::Store;
        attributes[2].view = field.m_thermal_view;

        {
            rhi::RenderPassDesc pass_desc{};
            pass_desc.colorAttachments = attributes.data();
            pass_desc.colorAttachmentCount = static_cast<u32>(attributes.size());
            auto *const pass = context.m_encoder.beginRenderPass(pass_desc);
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, pass != nullptr ? std::error_code{} : std::make_error_code(std::errc::io_error));
            pass->pushDebugGroup("Particles.Surface.Accumulation", {});
            PPR_DEFER {
                pass->popDebugGroup();
                pass->end();
            };
            pass->setRenderState(
                {.viewports = {viewport},
                    .viewportCount = 1u,
                    .scissorRects = {scissor},
                    .scissorRectCount = 1u,
                    .vertexBuffers = {},
                    .indexBuffer = {}});

            auto *const root = (*accumulation)->m_slot_roots[slot_index].get();
            rhi::ShaderCursor cursor{root};
            PPR_RETURN_ERROR_ON_FAIL(GridPass, bind_common(cursor));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, bind_draw_source(cursor));
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass,
                field.m_label_view ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_particle_label"].setBinding(rhi::Binding(field.m_label_view)));
            pass->bindPipeline((*accumulation)->m_pipeline, root);
            markPipelineUse_(**accumulation, slot_index);
            if (draw) {
                pass->drawIndirect(1u, rhi::BufferOffsetPair{args});
                ++m_draw_commands;
            }
        }
        if (draw and m_particle_timing_queries) {
            context.m_encoder.writeTimestamp(m_particle_timing_queries, 2u);
        }

        // --- smoothing: horizontal into scratch, vertical into the field ----
        // The field is filtered over its own target extent, not the frame's
        // scissor: the composite reconstructs every raster texel, and texels the
        // accumulation never visited hold the exact empty value, so filtering them
        // is a defined no-op rather than a truncated halo.
        {
            context.m_encoder.pushDebugGroup("Particles.Surface.Filter.Horizontal", {});
            PPR_DEFER {
                context.m_encoder.popDebugGroup();
            };
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass,
                encodeParticleSurfaceFilter_(
                    context, m_particle_surface_filter_horizontal, slot_index, field, slot.m_horizontal, slot.m_width,
                    slot.m_height, m_particle_surface_filter_samples_per_cell, m_particle_surface_filter_halo));
        }
        if (m_particle_timing_queries) {
            context.m_encoder.writeTimestamp(m_particle_timing_queries, 5u);
        }

        // The horizontal scratch is complete before the vertical pass reads it.
        context.m_encoder.globalBarrier();
        auto &filtered = slot.filtered();
        {
            context.m_encoder.pushDebugGroup("Particles.Surface.Filter.Vertical", {});
            PPR_DEFER {
                context.m_encoder.popDebugGroup();
            };
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass,
                encodeParticleSurfaceFilter_(
                    context, m_particle_surface_filter_vertical, slot_index, slot.m_horizontal, filtered, slot.m_width,
                    slot.m_height, m_particle_surface_filter_samples_per_cell, m_particle_surface_filter_halo));
        }
        if (m_particle_timing_queries) {
            context.m_encoder.writeTimestamp(m_particle_timing_queries, 6u);
        }

        context.m_encoder.globalBarrier();
        state(filtered.m_label.get(), rhi::ResourceState::ShaderResource);
        state(filtered.m_front_depth.get(), rhi::ResourceState::ShaderResource);
        state(filtered.m_base.get(), rhi::ResourceState::ShaderResource);
        state(filtered.m_normal.get(), rhi::ResourceState::ShaderResource);
        state(filtered.m_thermal.get(), rhi::ResourceState::ShaderResource);
        return {};
    }

    std::error_code GridPass::encodeParticleSurfaceFilter_(
        const PreRenderContext &context, ParticleSurfaceFilterProgram &program, const u32 slot_index,
        const ParticleSurfaceBundle &source, ParticleSurfaceBundle &target, const u32 width, const u32 height,
        const float samples_per_cell, const u32 halo) {
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, program.m_pipeline and
                              m_world.m_terrain_palette and
                              source.complete() and
                              target.complete() and
                              width != 0u and
                              height != 0u
                          ? std::error_code{}
                          : std::make_error_code(std::errc::state_not_recoverable));

        // One root per program and ring slot, authored here: the two dispatches
        // bind different bundles, so they cannot share a root.
        auto &slot_root = program.m_roots[slot_index];
        if (not slot_root) {
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, rhi::countFrameResource(
                              context.m_device.createRootShaderObject(program.m_program, slot_root.writeRef())));
        }

        auto *const root = slot_root.get();
        rhi::ShaderCursor cursor{root};
        auto *const palette = m_world.m_terrain_palette.get();
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, cursor["g_terrain_visuals"].setBinding(rhi::Binding(palette, particleSurfaceRange(palette))));

        ParticleSurfaceFilterConstants constants{};
        constants.m_samples_per_cell = samples_per_cell;
        constants.m_sigma_cell = kParticleSurfaceSmoothingSigma;
        constants.m_halo = halo;
        constants.m_extent_x = width;
        constants.m_extent_y = height;
        rhi::ShaderCursor filter_cursor{};
        PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_particle_filter"].getDereferenced(filter_cursor));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, filter_cursor.setData(&constants, sizeof(constants)));

        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, cursor["g_particle_filter_source_label"].setBinding(rhi::Binding(source.m_label_view)));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            cursor["g_particle_filter_source_front_depth"].setBinding(rhi::Binding(source.m_front_depth_view)));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, cursor["g_particle_filter_source_base"].setBinding(rhi::Binding(source.m_base_view)));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, cursor["g_particle_filter_source_normal"].setBinding(rhi::Binding(source.m_normal_view)));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, cursor["g_particle_filter_source_thermal"].setBinding(rhi::Binding(source.m_thermal_view)));

        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, cursor["g_particle_filter_target_label"].setBinding(rhi::Binding(target.m_label_view)));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            cursor["g_particle_filter_target_front_depth"].setBinding(rhi::Binding(target.m_front_depth_view)));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, cursor["g_particle_filter_target_base"].setBinding(rhi::Binding(target.m_base_view)));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, cursor["g_particle_filter_target_normal"].setBinding(rhi::Binding(target.m_normal_view)));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, cursor["g_particle_filter_target_thermal"].setBinding(rhi::Binding(target.m_thermal_view)));

        constexpr rhi::SubresourceRange whole{.layer = 0u, .layerCount = 1u, .mip = 0u, .mipCount = 1u};
        context.m_encoder.setTextureState(source.m_label.get(), whole, rhi::ResourceState::ShaderResource);
        context.m_encoder.setTextureState(source.m_front_depth.get(), whole, rhi::ResourceState::ShaderResource);
        context.m_encoder.setTextureState(source.m_base.get(), whole, rhi::ResourceState::ShaderResource);
        context.m_encoder.setTextureState(source.m_normal.get(), whole, rhi::ResourceState::ShaderResource);
        context.m_encoder.setTextureState(source.m_thermal.get(), whole, rhi::ResourceState::ShaderResource);
        context.m_encoder.setTextureState(target.m_label.get(), whole, rhi::ResourceState::UnorderedAccess);
        context.m_encoder.setTextureState(target.m_front_depth.get(), whole, rhi::ResourceState::UnorderedAccess);
        context.m_encoder.setTextureState(target.m_base.get(), whole, rhi::ResourceState::UnorderedAccess);
        context.m_encoder.setTextureState(target.m_normal.get(), whole, rhi::ResourceState::UnorderedAccess);
        context.m_encoder.setTextureState(target.m_thermal.get(), whole, rhi::ResourceState::UnorderedAccess);

        auto *const pass = context.m_encoder.beginComputePass();
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, pass != nullptr ? std::error_code{} : std::make_error_code(std::errc::io_error));
        pass->bindPipeline(program.m_pipeline, root);
        pass->dispatchCompute(
            (width + kParticleSurfaceFilterTile - 1u) / kParticleSurfaceFilterTile,
            (height + kParticleSurfaceFilterTile - 1u) / kParticleSurfaceFilterTile, 1u);
        pass->end();

        ++m_dispatch_commands;
        return {};
    }

    std::error_code GridPass::prepareParticleSurface(
        const PreRenderContext &context, const CameraSnapshot &camera, const rhi::Viewport &viewport,
        const rhi::ScissorRect &scissor) {
        return prepareParticleSurface_(context, camera, viewport, scissor, std::nullopt);
    }

    std::error_code GridPass::prepareParticleSurfaceLayer(
        const PreRenderContext &context, const ParticleLayerRaster &raster) {
        const auto &limits = context.m_device.getInfo().limits;
        const auto fits = [&](const i32 extent, const u32 axis) {
            return extent > 0 and
                   u32(extent) <= limits.maxTextureDimension2D and
                   u32(extent) <= limits.maxFramebufferDimensions[axis] and
                   u32(extent) <= limits.maxViewportDimensions[axis];
        };
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, fits(raster.m_extent.x, 0u) and fits(raster.m_extent.y, 1u)
                          ? std::error_code{}
                          : std::make_error_code(std::errc::value_too_large));

        const auto viewport = rhi::Viewport::fromSize(float(raster.m_extent.x), float(raster.m_extent.y));
        const auto scissor = rhi::ScissorRect::fromSize(u32(raster.m_extent.x), u32(raster.m_extent.y));
        const CameraSnapshot original = m_camera_view;
        m_camera_view = raster.m_camera;

        // A Hable half-pixel step permutes the four footprints. Build density
        // and markers on one camera-space grid, then remap at scene sampling.
        if (particleFootprintShift(raster.m_camera) != 0u) {
            m_camera_view.m_jitter = float2{0.0f};
            m_camera_view.m_jittered_projection = m_camera_view.m_projection;
            m_camera_view.m_jittered_view_projection = m_camera_view.m_view_projection;
            m_camera_view.m_invert_jittered_view_projection = m_camera_view.m_invert_view_projection;
        }

        PPR_DEFER {
            m_camera_view = original;
        };

        return prepareParticleSurface_(context, m_camera_view, viewport, scissor, raster.m_pixel_world);
    }

    std::error_code GridPass::prepareParticleSurface_(
        const PreRenderContext &context, const CameraSnapshot &camera, const rhi::Viewport &viewport,
        const rhi::ScissorRect &scissor, const std::optional<float> fixed_pixel_world) {
        // Composite admission is per frame: a field that was not encoded in this
        // submission is never read, and no previous frame's bundle can be shown.
        m_particle_surface_preparation = EParticleSurfacePreparation::unprepared;
        m_particle_surface_encoded = false;
        if (not m_ready) [[unlikely]] {
            return std::make_error_code(std::errc::not_connected);
        }

        auto &pressure = m_particle_surface_pressure;
        if (pressure.m_prepares_before_refresh != 0u) {
            --pressure.m_prepares_before_refresh;
        }

        const ParticleSurfaceLane lane = m_world.m_particle_surface;
        if (not lane.admitted()) {
            return {};
        }

        const float thickness = visualSlabThickness_();
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, std::isnormal(thickness) and thickness > 0.0f and thickness <= 65'504.0f
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));

        // Full-raster targets, not the window or the final presentation size.
        const u32 width = scissor.maxX;
        const u32 height = scissor.maxY;
        const u64 pixels = u64{width} * height;
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, pixels != 0u and pixels <= std::numeric_limits<u64>::max() / kParticleSurfaceBytesPerPixel
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));
        const u64 required = pixels * kParticleSurfaceBytesPerPixel;

        const auto skip = [&](const EParticleSurfaceUnavailable reason) -> std::error_code {
            m_particle_surface_unavailable = reason;
            m_particle_surface_preparation = EParticleSurfacePreparation::skipped;
            return {};
        };

        const auto completed = context.m_completed_fence_value;
        std::ignore = m_deferred_releases.reclaim(completed);

        // Prefer the last slot if it is complete and matches. Retire completed
        // incompatible slots, including their roots, before looking at budget.
        // A resize may not allocate while a reader still owns the old extent.
        u32 selected = kTileRingSize;
        u32 empty = kTileRingSize;
        bool incompatible_reader = false;
        for (u32 index = 0u; index < kTileRingSize; ++index) {
            auto &candidate = m_particle_surface_slots[index];
            const bool matches = candidate.matches(width, height, m_spatial_msaa);
            if (not slotFenceComplete(completed, candidate.m_last_use)) {
                incompatible_reader |= not matches;
                continue;
            }

            if (matches) {
                if (selected == kTileRingSize or index == m_particle_surface_slot) {
                    selected = index;
                }

                continue;
            }

            if (candidate.m_field.m_label) {
                retireParticleSurfaceSlot_(index);
            }

            if (empty == kTileRingSize) {
                empty = index;
            }
        }

        if (selected == kTileRingSize) {
            if (incompatible_reader or empty == kTileRingSize) {
                return skip(EParticleSurfaceUnavailable::readers_in_flight);
            }

            // Admit from the device's startup budget and the bundles
            // still owned after retirement. No live query is needed.
            auto ceiling = m_particle_surface_test_ceiling;
            if (not ceiling) {
                ceiling = m_particle_surface_startup_budget.transform(particleSurfaceCeiling);
            }

            u64 headroom = ceiling.value_or(0u);
            for (const auto &resident: m_particle_surface_slots) {
                headroom -= std::min(headroom, resident.m_image_bytes);
            }

            const u64 generation = headroom / kParticleSurfaceBudgetStep;
            const auto denial = std::ranges::find_if(m_particle_surface_denials, [&](const auto &entry) {
                return entry.m_width == width and entry.m_height == height and entry.m_spatial_msaa == m_spatial_msaa;
            });
            const auto end = m_particle_surface_denials.end();

            const auto deny = [&](const EParticleSurfaceUnavailable reason) -> std::error_code {
                const bool allocation_failed = reason == EParticleSurfaceUnavailable::allocation_failed;
                const bool report = allocation_failed or denial == end or generation > denial->m_reported_generation;
                if (denial == end) {
                    m_particle_surface_denials.push_back(
                        {generation, generation, width, height, reason, m_spatial_msaa});
                } else {
                    denial->m_static_headroom_bucket = generation;
                    denial->m_reported_generation = std::max(generation, denial->m_reported_generation);
                    denial->m_reason = reason;
                }

                if (report) {
                    [[maybe_unused]] const auto memory = allocation_failed and not m_particle_surface_test_ceiling
                                                             ? pressure.m_memory
                                                             : std::nullopt;
                    PPR_LOG(
                        GridPass, warning, "particle surface targets unavailable",
                        {{"width", width}, {"height", height}, {"spatial_msaa", static_cast<u32>(m_spatial_msaa)},
                            {"required_bytes", required}, {"static_headroom_bytes", headroom},
                            {"static_budget_generation", generation},
                            {"allocation_attempt", m_particle_surface_allocation_attempts},
                            {"usage_known", static_cast<u32>(memory.has_value())},
                            {"device_usage_bytes", memory.value_or(rhi::DeviceLocalMemoryBudget{}).m_usage},
                            {"device_budget_bytes", memory.value_or(rhi::DeviceLocalMemoryBudget{}).m_budget},
                            {"reason", static_cast<u32>(reason)}});
                }

                return skip(reason);
            };

            if (not ceiling) {
                return deny(EParticleSurfaceUnavailable::capacity_unavailable);
            }

            const bool failed_allocation = denial != end and
                                           denial->m_reason == EParticleSurfaceUnavailable::allocation_failed;
            if (headroom < required) {
                return failed_allocation ? skip(EParticleSurfaceUnavailable::budget_exhausted)
                                         : deny(EParticleSurfaceUnavailable::budget_exhausted);
            }

            // A swapchain generation can advance after this offscreen pass
            // without changing its extent or available headroom. Keep the
            // failure latched until this device/extent/mode gets a higher bucket.
            if (failed_allocation and generation <= denial->m_static_headroom_bucket) {
                return skip(EParticleSurfaceUnavailable::allocation_failed);
            }

            selected = empty;
            const auto target = allocateParticleSurfaceTarget_(
                context.m_device, m_particle_surface_slots[selected], width, height, required);
            PPR_RETURN_ERROR_ON_FAIL(GridPass, target);

            if (*target == EParticleSurfaceUnavailable::allocation_failed) {
                if (not m_particle_surface_test_ceiling and pressure.m_prepares_before_refresh == 0u) {
                    pressure.m_memory = rhi::deviceLocalMemoryBudget(context.m_device);
                    pressure.m_prepares_before_refresh = kParticleSurfaceFailureRefreshInterval;
                    ++m_particle_surface_budget_samples;
                }

                return deny(EParticleSurfaceUnavailable::allocation_failed);
            }

            if (denial != end) {
                denial->m_reason = EParticleSurfaceUnavailable::none;
            }
        }

        // Shared visual prerequisites are checked before opening any pass.
        PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureParticleSurfaceOwners_(context.m_device));

        m_particle_surface_slot = selected;
        auto &slot = m_particle_surface_slots[selected];
        m_particle_surface_pixel_world = fixed_pixel_world ? *fixed_pixel_world : particleSurfacePixelWorld_(camera);

        // Sigma and the full tap range follow the world width.
        m_particle_surface_filter_samples_per_cell = particleSurfaceSamplesPerCell(
            m_world.m_cell_size_m, m_particle_surface_pixel_world);
        m_particle_surface_filter_required_halo = particleSurfaceRequiredHalo(
            m_particle_surface_filter_samples_per_cell);
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, m_particle_surface_filter_required_halo <= u32{std::numeric_limits<i32>::max() / 2}
                          ? std::error_code{}
                          : std::make_error_code(std::errc::value_too_large));
        m_particle_surface_filter_halo = m_particle_surface_filter_required_halo;

        // Labelled selection, then same-label attributes, then the two separable
        // smoothing passes: the accumulation targets clear their exact empty value
        // every rendered frame and both scratch bundles are rewritten, so an empty
        // lane contributes nothing instead of last frame's field.
        PPR_RETURN_ERROR_ON_FAIL(GridPass, encodeParticleSurfacePasses_(context, slot, selected, viewport, scissor));

        m_particle_surface_encoded = true;
        m_particle_surface_preparation = EParticleSurfacePreparation::ready;
        return {};
    }

    // ------------------------------------------------------------------
    // per-scene-sample deferred composite
    // ------------------------------------------------------------------

    Expected<GridPass::ParticleLayerRaster> GridPass::particleLayerRaster(
        const CameraSnapshot &camera, const PresentationGrid &grid) const {
        const auto checked_grid = makePresentationGrid(grid.m_window, grid.m_pixel_scale);
        PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, checked_grid);
        const float2 window{float(grid.m_window.x), float(grid.m_window.y)};
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass,
            *checked_grid == grid and camera.m_viewport_size.x == window.x and camera.m_viewport_size.y == window.y
                ? std::error_code{}
                : std::make_error_code(std::errc::invalid_argument));

        const float pitch = 2.0f * float(grid.m_pixel_scale);
        const float2 extent{float(grid.m_raster.x), float(grid.m_raster.y)};
        const float2 scale = window / (extent * pitch);
        // The entire window starts at the top-left of the padded 2S lattice.
        // The extra right/bottom pixels extend the projection at the same pitch.
        float4x4 crop = float4x4::identity();
        crop[0][0] = scale.x;
        crop[1][1] = scale.y;
        crop[3][0] = scale.x - 1.0f;
        crop[3][1] = 1.0f - scale.y;

        CameraSnapshot layer = camera;
        layer.m_viewport_size = extent;
        layer.m_aspect_ratio = extent.x / extent.y;
        layer.m_ortho_scale *= pitch;
        layer.m_projection = camera.m_projection * crop;
        layer.m_view_projection = layer.m_view * layer.m_projection;
        layer.m_invert_projection = inverse(layer.m_projection);
        layer.m_invert_view_projection = inverse(layer.m_view_projection);
        layer.m_jitter = float2{0.0f, 0.0f};
        layer.m_jittered_projection = layer.m_projection;
        layer.m_jittered_view_projection = layer.m_view_projection;
        layer.m_invert_jittered_view_projection = layer.m_invert_view_projection;
        return guardParticleRaster(layer);
    }

    Expected<GridPass::ParticleLayerRaster> GridPass::guardParticleRaster(const CameraSnapshot &camera) const {
        const float pixel_world = particleSurfacePixelWorld_(camera);
        const u32 halo = particleSurfaceRequiredHalo(particleSurfaceSamplesPerCell(m_world.m_cell_size_m, pixel_world));
        // Two source taps beyond the crop for cubic reconstruction, then one
        // adjacent field texel for the footprint, then the full Gaussian.
        constexpr u32 support = 3u;
        const u64 border = u64{halo} + support;
        const double max_extent = double(std::numeric_limits<i32>::max()) - double(2u * border);
        const auto fits = [&](const float size) {
            return size > 0.0f and std::trunc(size) == size and double(size) <= max_extent;
        };
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, fits(camera.m_viewport_size.x) and fits(camera.m_viewport_size.y) and pixel_world > 0.0f
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));

        ParticleLayerRaster raster{};
        raster.m_pixel_world = pixel_world;
        raster.m_crop_origin = int2{i32(border), i32(border)};
        const i32 padding = i32(2u * border);
        raster.m_extent = int2{i32(camera.m_viewport_size.x) + padding, i32(camera.m_viewport_size.y) + padding};

        // Symmetric padding adds pixels at the same pitch; even a jittered
        // scene sample moves by exactly the integer crop offset.
        auto &guarded = raster.m_camera;
        guarded = camera;
        guarded.m_viewport_size = float2{float(raster.m_extent.x), float(raster.m_extent.y)};
        guarded.m_aspect_ratio = guarded.m_viewport_size.x / guarded.m_viewport_size.y;
        const float2 scale = camera.m_viewport_size / guarded.m_viewport_size;
        const auto inset = float4x4::scale(scale.x, scale.y, 1.0f);
        guarded.m_jitter *= scale;
        guarded.m_projection = camera.m_projection * inset;
        guarded.m_jittered_projection = camera.m_jittered_projection * inset;
        guarded.m_view_projection = guarded.m_view * guarded.m_projection;
        guarded.m_jittered_view_projection = guarded.m_view * guarded.m_jittered_projection;
        guarded.m_invert_projection = inverse(guarded.m_projection);
        guarded.m_invert_view_projection = inverse(guarded.m_view_projection);
        guarded.m_invert_jittered_view_projection = inverse(guarded.m_jittered_view_projection);

        guarded.m_frustum = makeZeroToOneFrustum(guarded.m_jittered_view_projection);
        const float4x4 depth_remap{
            float4{1.0f, 0.0f, 0.0f, 0.0f}, float4{0.0f, 1.0f, 0.0f, 0.0f}, float4{0.0f, 0.0f, 2.0f, 0.0f},
            float4{0.0f, 0.0f, -1.0f, 1.0f}};
        guarded.m_ray_frustum = RayFrustum(guarded.m_view_projection * depth_remap);
        return raster;
    }

    std::error_code GridPass::renderParticleSurface(
        const DrawContext &context, const EGridParticleDrawClass draw_class) {
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, particleSurfaceClassAdmitted(draw_class)
                          ? std::error_code{}
                          : std::make_error_code(std::errc::operation_not_permitted));
        if (m_spatial_msaa) {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, validateSpatialContent());
        }

        const bool optical = draw_class == EGridParticleDrawClass::optical;
        // Both classes test their physical sample depth against scene D32.
        // The optical class leaves the attachment unchanged.
        const auto pipeline = particleSurfacePipeline_(
            context.m_device, context.m_render_pipeline_key, m_particle_surface_composite_program.get(),
            optical ? m_particle_surface_composite_optical_key : m_particle_surface_composite_opaque_key,
            optical ? m_particle_surface_composite_optical_pipeline : m_particle_surface_composite_opaque_pipeline,
            EParticleSurfacePipelineState::composite, not optical,
            optical ? "grid particle surface optical composite pipeline" : "grid particle surface composite pipeline");
        PPR_RETURN_ERROR_ON_FAIL(GridPass, pipeline);

        return drawParticleSurface_(context, **pipeline, draw_class, nullptr);
    }

    std::error_code GridPass::renderParticleSurfaceLayer(const DrawContext &context, rhi::ITextureView &visibility) {
        if (not m_world.m_particle_surface.admitted() or
            m_particle_surface_preparation == EParticleSurfacePreparation::skipped) {
            return {};
        }

        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, m_particle_surface_preparation == EParticleSurfacePreparation::ready
                          ? std::error_code{}
                          : std::make_error_code(std::errc::operation_not_permitted));

        const auto &signature = static_cast<const RenderPipelineSignature &>(context.m_render_pipeline_key);
        const bool msaa = signature.m_sample_count == SampleCount::x4;
        const auto &slot = m_particle_surface_slots[m_particle_surface_slot];
        const auto &source = visibility.getTexture()->getDesc();
        const auto &viewport = context.m_viewport;
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, (msaa or signature.m_sample_count == SampleCount::x1) and
                              m_camera_view.m_jitter.x == 0.0f and
                              m_camera_view.m_jitter.y == 0.0f and
                              not signature.m_depth_stencil_format and
                              signature.colorFormats().size() == 1u and
                              signature.colorFormats().front() == rhi::Format::RGBA16Float and
                              (source.format == rhi::Format::D32Float or source.format == rhi::Format::R32Float) and
                              source.arrayLength == 1u and
                              source.mipCount == 1u and
                              viewport.originX == 0.0f and
                              viewport.originY == 0.0f and
                              viewport.extentX == float(slot.m_width) and
                              viewport.extentY == float(slot.m_height) and
                              source.sampleCount == static_cast<u32>(signature.m_sample_count) and
                              source.sampleQuality == signature.m_sample_quality and
                              source.size.width == slot.m_width and
                              source.size.height == slot.m_height
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));

        auto &program = m_particle_surface_layer_programs[msaa ? 1u : 0u];
        if (not program) {
            shader::SharedModule module{};
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass,
                m_shader_service->loadModuleFromFile(
                    m_content_dir / TEXT("shaders") / TEXT("grid_tiles.slang"), "grid_tiles", module.writeRef()));
            const char *const fragment = msaa ? "fragmentParticleSurfaceLayerMsaa"
                                              : "fragmentParticleSurfaceLayerSingle";
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, createParticleSurfaceProgram(
                              context.m_device, module, "vertexParticleSurfaceComposite", fragment, program));
        }

        const auto pipeline = particleSurfacePipeline_(
            context.m_device, signature, program.get(), m_particle_surface_layer_key, m_particle_surface_layer_pipeline,
            EParticleSurfacePipelineState::layer, false, "grid particle current-frame layer");
        PPR_RETURN_ERROR_ON_FAIL(GridPass, pipeline);

        return drawParticleSurface_(context, **pipeline, EGridParticleDrawClass::opaque, &visibility);
    }

    std::error_code GridPass::renderParticlesBeforeHable(
        const DrawContext &context, rhi::ITextureView &opaque_depth, const ParticleLayerRaster &raster,
        const bool stationary, const GridParticleMotionFrame *const motion) {
        if (not m_world.m_particle_surface.admitted() or
            m_particle_surface_preparation == EParticleSurfacePreparation::skipped) {
            return {};
        }

        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, m_particle_surface_preparation == EParticleSurfacePreparation::ready
                          ? std::error_code{}
                          : std::make_error_code(std::errc::operation_not_permitted));

        const auto &signature = static_cast<const RenderPipelineSignature &>(context.m_render_pipeline_key);
        const auto &source = opaque_depth.getTexture()->getDesc();
        const auto &slot = m_particle_surface_slots[m_particle_surface_slot];
        const auto &viewport = context.m_viewport;
        const auto &origin = raster.m_crop_origin;
        const bool msaa = signature.m_sample_count == SampleCount::x4;
        const bool particle_layers = signature.hasParticleLayers();
        const bool write_motion = (signature.hasSceneMotion() or particle_layers) and motion and motion->m_snapshot;
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, (msaa or signature.m_sample_count == SampleCount::x1) and
                              signature.m_depth_stencil_format == rhi::Format::D32Float and
                              (signature.colorFormats().size() == 1u or
                                  signature.hasSceneMotion() or
                                  (particle_layers and write_motion)) and
                              signature.colorFormats().front() == rhi::Format::RGBA16Float and
                              source.sampleCount == static_cast<u32>(signature.m_sample_count) and
                              source.sampleQuality == signature.m_sample_quality and
                              (source.format == rhi::Format::D32Float or source.format == rhi::Format::R32Float) and
                              viewport.originX == 0.0f and
                              viewport.originY == 0.0f and
                              viewport.extentX == float(source.size.width) and
                              viewport.extentY == float(source.size.height) and
                              origin.x >= 0 and
                              origin.y >= 0 and
                              slot.m_width == u64{source.size.width} + 2u * u32(origin.x) and
                              slot.m_height == u64{source.size.height} + 2u * u32(origin.y)
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));

        auto &program = m_particle_scene_programs[particle_layers ? 3u : (write_motion ? 2u : (msaa ? 1u : 0u))];
        if (not program) {
            shader::SharedModule module{};
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass,
                m_shader_service->loadModuleFromFile(
                    m_content_dir / TEXT("shaders") / TEXT("grid_tiles.slang"), "grid_tiles", module.writeRef()));
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, createParticleSurfaceProgram(
                              context.m_device, module, "vertexParticleSurfaceComposite",
                              particle_layers ? "fragmentParticleSurfaceSceneLayers"
                                              : (write_motion ? "fragmentParticleSurfaceSceneMotion"
                                                              : (msaa ? "fragmentParticleSurfaceScene"
                                                                      : "fragmentParticleSurfaceSceneSingle")),
                              program));
        }

        constexpr std::array modes{
            EParticleSurfacePipelineState::scene_preserve, EParticleSurfacePipelineState::scene_dynamic,
            EParticleSurfacePipelineState::scene_opaque_depth};
        const u32 color_pass = msaa and not stationary and not write_motion ? 1u : 0u;
        for (const u32 index: {color_pass, 2u}) {
            const bool depth_write = modes[index] == EParticleSurfacePipelineState::scene_opaque_depth;
            if (depth_write and not particleSurfaceClassAdmitted(EGridParticleDrawClass::opaque)) {
                break;
            }

            const auto pipeline = particleSurfacePipeline_(
                context.m_device, signature, program.get(), m_particle_scene_keys[index],
                m_particle_scene_pipelines[index], modes[index], depth_write,
                depth_write ? "grid particle opaque depth" : "grid particle scene blend", write_motion);
            PPR_RETURN_ERROR_ON_FAIL(GridPass, pipeline);

            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, drawParticleSurface_(
                              context, **pipeline, EGridParticleDrawClass::opaque, &opaque_depth, &raster, depth_write,
                              write_motion ? motion : nullptr));
        }

        return {};
    }

    std::error_code GridPass::drawParticleSurface_(
        const DrawContext &context, GridCachedPipeline &composite, const EGridParticleDrawClass draw_class,
        rhi::ITextureView *const visibility, const ParticleLayerRaster *const scene, const bool depth_only,
        const GridParticleMotionFrame *const motion) {
        auto *const root = composite.m_slot_roots[m_particle_surface_slot].get();
        rhi::ShaderCursor cursor{root};
        if (motion) {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, bindParticleMotion_(cursor, *motion));
        }

        // Shading lives here, so this root carries the deferred response's own
        // inputs and retains the backdrop it samples until the submission
        // completes; the accumulation root has neither.
        auto &owners = composite.m_slot_backdrop_owners[m_particle_surface_slot];
        const auto backdrop_view = m_background_ready ? m_background_slots[m_background_cursor].m_view
                                                      : m_terrain_fallback_view;
        if (std::ranges::none_of(owners, [&](const auto &owner) { return owner.get() == backdrop_view.get(); })) {
            owners.push_back(backdrop_view);
        }

        u32 availability{};
        PPR_RETURN_ERROR_ON_FAIL(GridPass, bindParticleSurfaceInputs_(context.m_device, cursor, availability));
        const auto &signature = static_cast<const RenderPipelineSignature &>(context.m_render_pipeline_key);
        if (visibility) {
            if (std::ranges::none_of(owners, [&](const auto &owner) { return owner.get() == visibility; })) {
                owners.emplace_back(visibility);
            }

            const char *const depth_field = signature.m_sample_count == SampleCount::x4 ? "g_particle_visibility_msaa"
                                                                                        : "g_particle_visibility";
            PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor[depth_field].setBinding(rhi::Binding(visibility)));
        }

        owners.clear();
        owners.push_back(backdrop_view);
        if (visibility) {
            owners.emplace_back(visibility);
        }
        composite.m_slot_backdrop_views[m_particle_surface_slot] = backdrop_view.get();

        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            uploadParticleSurfaceFrame_(composite.m_slot_frame_cursors[m_particle_surface_slot], availability));
        if (visibility and not scene) {
            constexpr u32 no_history{};
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, composite.m_slot_frame_cursors[m_particle_surface_slot]["m_reserved_sampling0"].setData(
                              &no_history, sizeof(no_history)));
        }

        const auto &viewport = context.m_viewport;
        const auto &slot = m_particle_surface_slots[m_particle_surface_slot];
        std::array raster_viewport{viewport.originX, viewport.originY, viewport.extentX, viewport.extentY};
        if (scene) {
            raster_viewport = {0.0f, 0.0f, float(slot.m_width), float(slot.m_height)};
            const auto shift = static_cast<i32>(particleFootprintShift(scene->m_camera));
            const std::array<i32, 4u> parameters{
                scene->m_crop_origin.x, scene->m_crop_origin.y, depth_only ? 1 : 0, shift};
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, cursor["g_particle_scene"].setData(parameters.data(), sizeof(parameters)));

            auto &frame = composite.m_slot_frame_cursors[m_particle_surface_slot];
            const auto &forward = scene->m_camera.m_jittered_view_projection;
            const auto &inverse = scene->m_camera.m_invert_jittered_view_projection;
            PPR_RETURN_ERROR_ON_FAIL(GridPass, frame["m_view_projection"].setData(&forward, sizeof(forward)));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, frame["m_inverse_view_projection"].setData(&inverse, sizeof(inverse)));

            const std::array spot_center{
                m_camera_spot_center_raster.x + float(scene->m_crop_origin.x),
                m_camera_spot_center_raster.y + float(scene->m_crop_origin.y)};
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, frame["m_camera_spot_center"].setData(spot_center.data(), sizeof(spot_center)));
        }

        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, composite.m_slot_frame_cursors[m_particle_surface_slot]["m_viewport"].setData(
                          raster_viewport.data(), sizeof(raster_viewport)));

        ParticleSurfaceConstants constants{};
        constants.m_pixel_world = m_particle_surface_pixel_world;
        constants.m_composite_class = static_cast<u32>(draw_class);
        constants.m_slab_thickness = visualSlabThickness_();
        constants.m_sample_count = static_cast<u32>(signature.m_sample_count);
        rhi::ShaderCursor lane_cursor{};
        PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_particle_surface"].getDereferenced(lane_cursor));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, lane_cursor.setData(&constants, sizeof(constants)));

        // The vertical filter has overwritten the raw field, except in the
        // explicit unaliased reference used for readback tests.
        const auto &field = slot.filtered();
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, field.complete() ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_particle_label"].setBinding(rhi::Binding(field.m_label_view)));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, cursor["g_particle_front_depth"].setBinding(rhi::Binding(field.m_front_depth_view)));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_particle_base"].setBinding(rhi::Binding(field.m_base_view)));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_particle_normal"].setBinding(rhi::Binding(field.m_normal_view)));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_particle_thermal"].setBinding(rhi::Binding(field.m_thermal_view)));

        // The marker winner record the composite unions with the reconstructed body.
        PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_particle_marker"].setBinding(rhi::Binding(slot.m_marker_view)));
        const auto &storage = *m_world.m_gpu_particles;
        const auto &particle_slot = storage.m_slots[storage.m_selected_slot];
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, storage.m_packed and particle_slot.m_conic
                          ? std::error_code{}
                          : std::make_error_code(std::errc::state_not_recoverable));

        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            cursor["g_particles"].setBinding(rhi::Binding(storage.m_packed, particleSurfaceRange(storage.m_packed))));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, cursor["g_particle_conic"].setBinding(
                          rhi::Binding(particle_slot.m_conic, particleSurfaceRange(particle_slot.m_conic))));
        composite.m_slot_particle_buffers[m_particle_surface_slot] = storage.m_packed;

        context.m_pass.pushDebugGroup("Particles.Surface.Composite", {});
        PPR_DEFER {
            context.m_pass.popDebugGroup();
        };
        context.m_pass.setRenderState(
            {.viewports = {context.m_viewport},
                .viewportCount = 1u,
                .scissorRects = {context.m_scissor},
                .scissorRectCount = 1u,
                .vertexBuffers = {},
                .indexBuffer = {}});
        context.m_pass.bindPipeline(composite.m_pipeline, root);
        markPipelineUse_(composite, m_particle_surface_slot);
        // A clip-space triangle invokes the fragment at each scene sample;
        // only the reconstructed and projected hit supplies depth.
        context.m_pass.draw({.vertexCount = 3u});
        ++m_draw_commands;
        if (m_particle_timing_queries) {
            context.m_pass.writeTimestamp(m_particle_timing_queries, 4u);
        }

        return {};
    }

    std::error_code GridPass::uploadParticleSurfaceFrame_(rhi::ShaderCursor &frame_cursor, const u32 availability) {
        PPR_RETURN_ERROR_ON_FAIL(GridPass, uploadFrameConstants_(frame_cursor, availability));

        // The field also runs without a background pass. Reconstruct with the
        // same current camera used to project the splats, not the backdrop's.
        const auto &inverse = m_camera_view.m_invert_jittered_view_projection;
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, frame_cursor["m_inverse_view_projection"].setData(&inverse, sizeof(inverse)));
        return {};
    }

    std::error_code GridPass::ensureParticleSurfaceOwners_(rhi::IDevice &device) {
        // The same owners `bindMaterialBuffers_` assumes: shared surface buffers,
        // the visible/source palette, the texture inventory with its boundary
        // noise and terrain fallback, and the zero lighting fallback. Every helper
        // is idempotent, so a caller that already prepared the scene pays nothing.
        PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureSurfaceBuffers_(device));
        const auto visuals = prepareTerrainVisuals_(device, 0u);
        PPR_RETURN_ERROR_ON_FAIL(GridPass, visuals);
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, *visuals ? std::error_code{} : std::make_error_code(std::errc::operation_in_progress));
        return ensureLightingFallback_(device);
    }

    std::error_code GridPass::bindParticleSurfaceInputs_(
        rhi::IDevice &device, rhi::ShaderCursor &cursor, u32 &availability) {
        availability = 0u;
        PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureParticleSurfaceOwners_(device));
        // Every binding is validity-guarded: a resource the linker dropped from
        // this program is skipped instead of dereferencing an invalid cursor. A
        // declared field whose owner was never created is a reported error, never
        // a null binding.
        const auto bind_buffer = [&](const char *const name, rhi::IBuffer *const buffer) -> std::error_code {
            const rhi::ShaderCursor field = cursor[name];
            if (not field.isValid()) {
                return {};
            }

            PPR_RETURN_ERROR_ON_FAIL(
                GridPass,
                buffer != nullptr ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, field.setBinding(rhi::Binding(buffer, particleSurfaceRange(buffer))));
            return {};
        };
        const auto bind_view = [&](const char *const name, rhi::ITextureView *const view) -> std::error_code {
            const rhi::ShaderCursor field = cursor[name];
            if (not field.isValid()) {
                return {};
            }

            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, view != nullptr ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, field.setBinding(rhi::Binding(view)));
            return {};
        };
        const auto bind_sampler = [&](const char *const name, rhi::ISampler *const sampler) -> std::error_code {
            const rhi::ShaderCursor field = cursor[name];
            if (not field.isValid()) {
                return {};
            }

            PPR_RETURN_ERROR_ON_FAIL(
                GridPass,
                sampler != nullptr ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, field.setBinding(rhi::Binding(sampler)));
            return {};
        };

        // The categorical response uses the committed CH when available, just
        // like terrain. Entries without a CH input need no descriptor.
        bool fine_ch_bound = false;
        if (cursor["g_fine_ch_dc"].isValid()) {
            if (m_world.m_lighting and
                m_world.m_lighting->hasPublishedCells() and
                m_world.m_world_edge == WorldLightingPass::kWorldEdge and
                m_world.m_lighting->currentFineCHAvailable()) {
                PPR_RETURN_ERROR_ON_FAIL(GridPass, m_world.m_lighting->bindFineCH(cursor));
                fine_ch_bound = true;
            } else {
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, lighting::bindDisplayCH(
                                  cursor, m_test_fine_ch ? m_test_fine_ch_dc.get() : m_lighting_fallback_dc.get(),
                                  m_test_fine_ch ? m_test_fine_ch.get() : m_lighting_fallback_ac.get()));
                fine_ch_bound = m_test_fine_ch != nullptr;
            }
        }

        PPR_RETURN_ERROR_ON_FAIL(GridPass, bind_buffer("g_terrain_visuals", m_world.m_terrain_palette.get()));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, bind_buffer("g_source_materials", m_world.m_source_materials.get()));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, bind_buffer("g_thermal_lut", m_thermal_lut.get()));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, bind_view("g_brdf_lut", m_brdf_lut_view.get()));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, bind_sampler("g_brdf_sampler", m_brdf_sampler.get()));

        rhi::IBuffer *const descriptors = m_world.m_texture_inventory and m_world.m_texture_inventory->m_cache
                                              ? m_world.m_texture_inventory->m_cache->descriptorBuffer()
                                              : nullptr;
        PPR_RETURN_ERROR_ON_FAIL(GridPass, bind_buffer("g_textures", descriptors));
        {
            const rhi::ShaderCursor sampler = cursor["g_sampler"];
            if (sampler.isValid()) {
                PPR_RETURN_ERROR_ON_FAIL(GridPass, sampler.setDescriptorHandle(m_terrain_sampler_handle));
            }
        }

        // The backdrop is a required liquid input (the refracted background copy
        // or the terrain fallback, never a null view).
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, bind_view(
                          "g_backdrop", m_background_ready ? m_background_slots[m_background_cursor].m_view.get()
                                                           : m_terrain_fallback_view.get()));

        if (cursor["g_particle_mask"].isValid() or cursor["g_particle_mask_sampler"].isValid()) {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureParticleMask_(device));
        }

        PPR_RETURN_ERROR_ON_FAIL(GridPass, bind_view("g_particle_mask", m_particle_mask_view.get()));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, bind_sampler("g_particle_mask_sampler", m_particle_mask_sampler.get()));

        if (fine_ch_bound) {
            availability = kParticleSurfaceHasFineCH;
        }

        return {};
    }
}
