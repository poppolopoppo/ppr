module;
#include "pP/Macros.h"
#include <slang.h>
#include <slang-com-ptr.h>
module engine.app;

import :renderer.grid_pass;
import :renderer.frame_fence;
import :renderer.types;
import :renderer.world_lighting;
import :renderer.world_lighting_pass;
import :scene.camera;
import std;
import engine.core;
import engine.math;
import engine.rhi;
import engine.shader;
import engine.image;

namespace pP {
    // ReSharper disable once CppUseInternalLinkage
    PPR_DEFINE_LOG_CATEGORY(GridPass, debug, none)

    // ------------------------------------------------------------------
    // exact ordered immutable image identity
    // ------------------------------------------------------------------

    static bool sameTerrainImages_(
        const std::span<const image::ImageAsset> left, const std::span<const image::ImageAsset> right) noexcept {
        return std::ranges::equal(left, right, [](const image::ImageAsset &a, const image::ImageAsset &b) {
            // SharedBuffer equality names the backing owner, not a hash or
            // content comparison. Recreated subviews must name the same bytes.
            // Publication through SharedBuffer supplies const shared access;
            // moveToShared need not change the allocation's mutable flag.
            if (a.m_storage != b.m_storage or
                not a.m_storage.isOwned() or
                not b.m_storage.isOwned() or
                not a.m_storage.isMaterialized() or
                not b.m_storage.isMaterialized() or
                a.m_storage.getBufferData().data() != b.m_storage.getBufferData().data() or
                a.m_storage.getBufferData().size() != b.m_storage.getBufferData().size() or
                a.m_width != b.m_width or
                a.m_height != b.m_height or
                a.m_mip_count != b.m_mip_count or
                a.m_block_w != b.m_block_w or
                a.m_block_h != b.m_block_h or
                a.m_bytes_per_block != b.m_bytes_per_block or
                a.m_dimension != b.m_dimension or
                a.m_format != b.m_format or
                a.m_tag != b.m_tag or
                a.m_is_srgb != b.m_is_srgb or
                a.m_is_block != b.m_is_block) {
                return false;
            }

            return std::ranges::equal(
                a.m_subresources, b.m_subresources,
                [](const image::ImageSubresource &x, const image::ImageSubresource &y) {
                    return x.m_view.isMaterialized() and
                           y.m_view.isMaterialized() and
                           x.m_view.getBufferData().data() == y.m_view.getBufferData().data() and
                           x.m_view.getBufferData().size() == y.m_view.getBufferData().size() and
                           x.m_row_pitch == y.m_row_pitch and
                           x.m_slice_pitch == y.m_slice_pitch;
                });
        });
    }

    // ------------------------------------------------------------------
    // authored versioned material transport boundary
    // ------------------------------------------------------------------

    std::error_code validateGridMaterialOptics(const GridTerrainVisual &visual) {
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, visual.m_transport_model == kGridTransportUnavailable or
                              visual.m_transport_model == kGridTransportVacuumV1 or
                              visual.m_transport_model == kGridTransportOpaqueV1 or
                              visual.m_transport_model == kGridTransportAbsorbingV1
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));

        for (std::size_t channel = 0u; channel < 3u; ++channel) {
            const float sigma = visual.m_sigma_per_m[channel];
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, std::isfinite(sigma) and
                                  sigma >= 0.0f and
                                  (visual.m_transport_model == kGridTransportAbsorbingV1 or sigma == 0.0f)
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));

            if (visual.m_transport_model == kGridTransportUnavailable) {
                continue;
            }

            const float rgb = visual.m_emissive_rgb[channel];
            const float strength = visual.m_emissive_strength;
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass,
                std::isfinite(rgb) and rgb >= 0.0f and rgb <= 1.0f and std::isfinite(strength) and strength >= 0.0f
                    ? std::error_code{}
                    : std::make_error_code(std::errc::invalid_argument));

            const double source = static_cast<double>(rgb) * static_cast<double>(strength);
            const float encoded_source = rgb * strength;
            const double volume = static_cast<double>(sigma) * static_cast<double>(encoded_source);
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, (source == 0.0 or encoded_source > 0.0f) and
                                  volume <= static_cast<double>((std::numeric_limits<float>::max)()) and
                                  (visual.m_transport_model != kGridTransportVacuumV1 or source == 0.0)
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));
            const float encoded_volume = sigma * encoded_source;
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, volume == 0.0 or encoded_volume > 0.0f ? std::error_code{}
                                                                 : std::make_error_code(std::errc::invalid_argument));
        }

        if ((visual.m_surface_flags & kGridSurfaceParticleForm) != 0u) {
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, std::isfinite(visual.m_particle_opacity) and
                                  visual.m_particle_opacity >= 0.0f and
                                  visual.m_particle_opacity <= 1.0f
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));

            for (const float sigma: visual.m_particle_sigma_per_m) {
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, std::isfinite(sigma) and sigma >= 0.0f
                                  ? std::error_code{}
                                  : std::make_error_code(std::errc::invalid_argument));
            }
        }

        return {};
    }

    // ------------------------------------------------------------------
    // derived transport source palette
    // ------------------------------------------------------------------

    Expected<lighting::SourceMaterial> gridSourceMaterial(const GridTerrainVisual &visual, const float3 texture_mean) {
        const bool receive_only = (visual.m_surface_flags & kGridSurfaceOpticalBlend) != 0u and
                                  visual.m_emissive_strength == 0.0f;

        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, visual.m_roughness >= 0.0f and
                              visual.m_roughness <= 1.0f and
                              visual.m_opacity >= 0.0f and
                              visual.m_opacity <= 1.0f and
                              std::isfinite(visual.m_ior) and
                              visual.m_ior >= 1.0f and
                              std::isfinite(visual.m_texture_period_m) and
                              visual.m_texture_period_m > 0.0f and
                              std::isfinite(texture_mean.x) and
                              texture_mean.x >= 0.0f and
                              texture_mean.x <= 1.0f and
                              std::isfinite(texture_mean.y) and
                              texture_mean.y >= 0.0f and
                              texture_mean.y <= 1.0f and
                              std::isfinite(texture_mean.z) and
                              texture_mean.z >= 0.0f and
                              texture_mean.z <= 1.0f
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));

        if (receive_only) {
            return lighting::SourceMaterial{};
        }

        const auto channel = [](const u32 rgba, const u32 shift) {
            const float encoded = static_cast<float>((rgba >> shift) & 255u) / 255.0f;
            return encoded <= 0.04045f ? encoded / 12.92f : std::pow((encoded + 0.055f) / 1.055f, 2.4f);
        };
        const float3 tint{
            channel(visual.m_color_rgba, 24u), channel(visual.m_color_rgba, 16u), channel(visual.m_color_rgba, 8u)};
        return lighting::makeSourceMaterial(
            float3{visual.m_emissive_rgb[0], visual.m_emissive_rgb[1], visual.m_emissive_rgb[2]},
            static_cast<double>(visual.m_emissive_strength), tint, texture_mean, visual.m_metallic);
    }

    // ------------------------------------------------------------------
    // particle palette identity
    // ------------------------------------------------------------------

    const GridTerrainVisual *particleMaterialVisual(
        const std::span<const GridTerrainVisual> visuals, const u32 material_flags_temperature) noexcept {
        const u32 material = material_flags_temperature & 0xfffu;
        // The GPU palette is dense by material id and every unpopulated entry
        // keeps m_material_id == 0, so this lookup is the same identity test as
        // g_terrain_visuals[material].m_material_id == material in the shader.
        const auto found = std::ranges::find(visuals, material, &GridTerrainVisual::m_material_id);
        return found == visuals.end() ? nullptr : &*found;
    }

    namespace {
        [[nodiscard]] std::array<float, 3u> filteredAlbedoMean_(const image::ImageAsset &source) {
            const auto &level = source.m_subresources.back();
            const u32 width = image::mipExtentAt(source.m_width, source.m_mip_count - 1u);
            const u32 height = image::mipExtentAt(source.m_height, source.m_mip_count - 1u);
            const auto bytes = level.m_view.getBufferData();
            std::array<double, 3u> sum{};
            for (u32 y = 0u; y < height; ++y) {
                for (u32 x = 0u; x < width; ++x) {
                    const auto offset = static_cast<std::size_t>(y * level.m_row_pitch + x * 4u);
                    for (u32 channel = 0u; channel < 3u; ++channel) {
                        const double value = std::to_integer<u8>(bytes[offset + channel]) / 255.0;
                        sum[channel] += source.m_format == image::ENativeImageFormat::rgba8_srgb
                                            ? value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4)
                                            : value;
                    }
                }
            }
            const double count = static_cast<double>(width) * height;
            return {float(sum[0] / count), float(sum[1] / count), float(sum[2] / count)};
        }

        // Never bind a bare rhi::Binding(): the default range does not survive
        // the module boundary and would build an empty SRV view. Every
        // setBinding below goes through makeFullRange.
        [[nodiscard]] rhi::BufferRange makeFullRange(rhi::IBuffer *const buffer) noexcept {
            return rhi::BufferRange{
                .offset = 0u,
                .size = buffer->getDesc().size,
            };
        }

        // Chunk-sized tiles are square in x/y by construction, so the scalar
        // Box size is exact in x/y (mango sizes by the full extent, hence the
        // doubling of the half-extent); the z slab is a conservative half
        // cell so grazing views never drop an in-frustum tile on depth.
        [[nodiscard]] Box tileBox_(const GridTileRange &range, const float cell_size_m) noexcept {
            const float center_x = (static_cast<float>(range.m_min_x) + static_cast<float>(range.m_max_x)) * 0.5f;
            const float center_y = (static_cast<float>(range.m_min_y) + static_cast<float>(range.m_max_y)) * 0.5f;
            const float half_x = (static_cast<float>(range.m_max_x) - static_cast<float>(range.m_min_x)) * 0.5f;
            const float half_y = (static_cast<float>(range.m_max_y) - static_cast<float>(range.m_min_y)) * 0.5f;
            const float half = std::max({half_x, half_y, 0.5f}) + GridPass::kGridCullEpsilon;
            return Box{float3{center_x * cell_size_m, center_y * cell_size_m, 0.0f}, half * 2.0f * cell_size_m};
        }

        void applySubmissionBounds_(GridTilePayload &payload, const GridTileRange &range) noexcept {
            payload.m_rect[0] = static_cast<float>(range.m_min_x);
            payload.m_rect[1] = static_cast<float>(range.m_min_y);
            payload.m_rect[2] = static_cast<float>(range.m_max_x);
            payload.m_rect[3] = static_cast<float>(range.m_max_y);
        }
    }

    std::error_code validateGridMaterialSurface(
        const GridTerrainVisual &visual, const std::span<const image::ImageAsset> images) {
        const bool mapped = visual.m_surface_texture_index != 0xffffffffu;
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, std::isfinite(visual.m_height_scale_m) and
                              visual.m_height_scale_m >= 0.0f and
                              visual.m_height_scale_m <= 0.05f and
                              (visual.m_height_scale_m == 0.0f or
                                  (mapped and (visual.m_surface_flags & kGridSurfaceOpticalBlend) == 0u)) and
                              visual.m_roughness_reference == 1.0f and
                              visual.m_reserved_surface == 0u
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));

        if (mapped) {
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, visual.m_surface_texture_index < images.size()
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));

            const auto &surface = images[visual.m_surface_texture_index];
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, surface.m_format == image::ENativeImageFormat::rgba8_linear and not surface.m_is_srgb
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));
        }

        return {};
    }

    Expected<std::array<float, 3u>> gridFilteredAlbedoMean(const image::ImageAsset &source) {
        // Full prepared chains reach1x1; mipCountFor is the truncated-to4px
        // generation policy, not the image subsystem's maximum legal count.
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, source.m_width > 0u and
                              source.m_height > 0u and
                              source.m_mip_count > 0u and
                              source.m_mip_count <=
                                  static_cast<u32>(std::bit_width((std::max) (source.m_width, source.m_height))) and
                              source.m_subresources.size() == source.m_mip_count and
                              (source.m_format == image::ENativeImageFormat::rgba8_linear or
                                  source.m_format == image::ENativeImageFormat::rgba8_srgb)
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));

        const auto &level = source.m_subresources.back();
        const u64 width = image::mipExtentAt(source.m_width, source.m_mip_count - 1u);
        const u64 height = image::mipExtentAt(source.m_height, source.m_mip_count - 1u);
        const auto bytes = level.m_view.getBufferData();
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, level.m_row_pitch >= width * 4u and
                              level.m_row_pitch <= std::numeric_limits<u64>::max() / height and
                              level.m_row_pitch * (height - 1u) + width * 4u <= bytes.size()
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));

        return filteredAlbedoMean_(source);
    }

    namespace fs = std::filesystem;

    // ------------------------------------------------------------------
    // validation and planning
    // ------------------------------------------------------------------

    std::error_code GridPass::validateSubmission_(const GridTileSubmission &submission) noexcept {
        const GridTileRange &range = submission.m_tile_range;
        if (range.m_max_x <= range.m_min_x or range.m_max_y <= range.m_min_y) [[unlikely]] {
            return std::make_error_code(std::errc::invalid_argument);
        }
        if (range.m_min_x < 0 or range.m_min_y < 0 or range.m_max_x > kGridWorldEdge or range.m_max_y > kGridWorldEdge)
            [[unlikely]] {
            return std::make_error_code(std::errc::invalid_argument);
        }
        // Chunk-sized tiles use bit 0 only; higher bits name tiles that do
        // not exist, so they fail closed instead of silently uploading nothing.
        if ((submission.m_dirty_mask & ~1u) != 0u) [[unlikely]] {
            return std::make_error_code(std::errc::invalid_argument);
        }
        return default_value_v;
    }

    // Pure, CPU-only, and unit-tested without a device: keeps the submissions
    // whose epsilon-expanded tile boxes intersect the snapshot frustum, in
    // submission order. Quiescent/off-screen tiles never reach the plan.
    Expected<GridTilePlan> GridPass::planTiles(
        const CameraSnapshot &snapshot, const std::span<const GridTileSubmission> submissions,
        const float cell_size_m) {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, (cell_size_m == 1.0f or cell_size_m == 1.0f / 3.0f)
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));
        GridTilePlan plan{};
        for (std::size_t index = 0u; index < submissions.size(); ++index) {
            const GridTileSubmission &submission = submissions[index];
            if (const std::error_code err = validateSubmission_(submission)) [[unlikely]] {
                return std::unexpected{err};
            }
            if (not snapshot.m_frustum.isVisible(tileBox_(submission.m_tile_range, cell_size_m))) {
                continue;
            }
            plan.m_tiles.push_back(
                GridPlannedTile{
                    .m_submission_index = static_cast<u32>(index),
                    .m_chunk_id = submission.m_chunk_id,
                    .m_tile_range = submission.m_tile_range,
                    .m_material_id = submission.m_material_id,
                });
        }
        return plan;
    }

    // Pure, CPU-only, and unit-tested without a device: one indirect draw per
    // planned tile in plan order, so the args sequence IS the visible set.
    // Past the tile-cache budget the lane fails closed (no_buffer_space)
    // under the same policy as requestUpload, never a partial args buffer.
    // An empty plan compacts to zero args: zero tiles, zero draws.
    Expected<Array<rhi::IndirectDrawArguments>> GridPass::compactIndirect(const GridTilePlan &plan) {
        if (plan.m_tiles.size() > kGridTileCacheCapacity) [[unlikely]] {
            return std::unexpected{std::make_error_code(std::errc::no_buffer_space)};
        }

        Array<rhi::IndirectDrawArguments> args{};
        args.reserve(plan.m_tiles.size());
        for (std::size_t index = 0u; index < plan.m_tiles.size(); ++index) {
            args.push_back(
                rhi::IndirectDrawArguments{
                    .vertexCountPerInstance = kGridTileVertexCount,
                    .instanceCount = 1u,
                    .startVertexLocation = 0u,
                    .startInstanceLocation = safe_narrowing(index),
                });
        }
        return args;
    }

    // ------------------------------------------------------------------
    // pass lifecycle and submission APIs
    // ------------------------------------------------------------------

    std::error_code GridPass::initialize(
        IRhiService &rhi_service, IShaderService &shader_service, const fs::path &content_dir) {
        rhi::IDevice &device = rhi_service.getDevice();

        bool shader_state_started = false;
        bool initialization_complete = false;
        PPR_DEFER {
            if (not initialization_complete) {
                if (shader_state_started) {
                    m_cached_pipeline.reset();
                    m_render_pipeline_key.reset();
                    m_shader_program.setNull();
                    clearOpticalResources_();
                }
                m_ready = false;
            }
        };

        shader_state_started = true;
        PPR_RETURN_ERROR_ON_FAIL(GridPass, createShaderProgram_(shader_service, device, content_dir));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, createVisibilityPrograms_(shader_service, device, content_dir));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, createOpticalPrograms_(shader_service, device, content_dir));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, createGpuParticlePrograms_(shader_service, device, content_dir));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, createParticleSurfacePrograms_(shader_service, device, content_dir));
        // The attribute bundle is additive HDR at RGBA16F and the label is an
        // integer render target. A device that cannot render-and-blend the
        // attributes fails here rather than falling back to a clamped or
        // storage-only path; the label needs no blend support.
        {
            rhi::FormatSupport support{};
            constexpr u32 required = static_cast<u32>(rhi::FormatSupport::RenderTarget) |
                                     static_cast<u32>(rhi::FormatSupport::Blendable) |
                                     static_cast<u32>(rhi::FormatSupport::ShaderSample);
            PPR_RETURN_ERROR_ON_FAIL(GridPass, device.getFormatSupport(rhi::Format::RGBA16Float, &support));
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, (static_cast<u32>(support) & required) == required
                              ? std::error_code{}
                              : std::make_error_code(std::errc::function_not_supported));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, device.getFormatSupport(rhi::Format::R32Uint, &support));
            constexpr u32 label_required = static_cast<u32>(rhi::FormatSupport::RenderTarget);
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, (static_cast<u32>(support) & label_required) == label_required
                              ? std::error_code{}
                              : std::make_error_code(std::errc::function_not_supported));
        }
        PPR_RETURN_ERROR_ON_FAIL(GridPass, createThermalLut_(device, content_dir));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, createBrdfLut_(rhi_service, shader_service, content_dir));

        m_shader_service = safe_ptr{&shader_service};
        m_content_dir = content_dir;
        m_device = &device;
        m_spatial_supported = device.hasFeature("standard-sample-locations-4") and
                              device.hasFeature("sample-rate-shading");

        m_ready = true;
        initialization_complete = true;

        PPR_LOG(GridPass, info, "GridPass initialized");
        return default_value_v;
    }

    std::error_code GridPass::validateSpatialContent() const noexcept {
        // Content admission is shared with the ordinary staging validators.
        // Spatial policy changes final sampling/blending, not the scene inventory.
        return {};
    }

    // ------------------------------------------------------------------
    // terrain sampling frame
    // ------------------------------------------------------------------

    void GridPass::fillTerrainSamplingFrame_(GridFrame &frame) const noexcept {
        frame.m_material_gradient_scale_x = m_material_gradient_scale.x;
        frame.m_material_gradient_scale_y = m_material_gradient_scale.y;
    }

    std::error_code GridPass::update(
        [[maybe_unused]] TimeSpan dt, const CameraSnapshot &camera_view, const bool spatial_msaa,
        const float2 material_gradient_scale, const u32 sampling_key) {
        const bool valid_material_scale = std::isfinite(material_gradient_scale.x) and
                                          std::isfinite(material_gradient_scale.y) and
                                          material_gradient_scale.x > 0.0f and
                                          material_gradient_scale.y > 0.0f;
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, valid_material_scale ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

        if (spatial_msaa) {
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, m_spatial_supported ? std::error_code{} : std::make_error_code(std::errc::not_supported));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, validateSpatialContent());
        }

        m_spatial_msaa = spatial_msaa;
        m_visibility_prepared = false;
        m_background_ready = false;
        m_background_inputs_prepared = false;
        // A density lane is admitted by that frame's preparation only: an
        // unaccumulated target is never composited.
        m_particle_surface_preparation = EParticleSurfacePreparation::unprepared;
        m_particle_surface_encoded = false;
        // A frame's particle draws are admitted by that frame's preparation. The
        // reset lives here so the opaque, optical and gas class draws can all
        // share the one preparation this frame encoded.
        if (m_world.m_gpu_particles) {
            m_world.m_gpu_particles->m_prepared = false;
        }
        // The held lighting publication lasts exactly one submission: the scene
        // prepare re-establishes it when the frame is still held.
        if (m_world.m_lighting) {
            m_world.m_lighting->clearHeldAttempt();
        }

        for (auto *const pipeline: cachedPipelines_()) {
            if (*pipeline) {
                (**pipeline).m_slot_encoded.fill(false);
            }
        }

        m_camera_view = camera_view;
        m_material_gradient_scale = material_gradient_scale;
        // The key only moves when the reconstruction owner's committed state moves,
        // so logging the transitions proves which path the display readers take
        // without per-frame noise.
        if (sampling_key != m_sampling_key) {
            PPR_LOG(GridPass, info, "Reconstruction probe sampling key changed", {{"sampling_key", sampling_key}});
        }
        m_sampling_key = sampling_key;

        return default_value_v;
    }

    std::error_code GridPass::submitTiles(const std::span<const GridTileSubmission> submissions) {
        m_visibility_prepared = false;
        // Pure CPU: staging needs no device, so device-free tests and the
        // colony translator can stage before (or without) initialize; only
        // render touches the GPU.
        for (const GridTileSubmission &submission: submissions) {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, validateSubmission_(submission));
        }
        const bool unchanged = std::ranges::equal(
            m_world.m_submitted_tiles, submissions, [](const GridTileSubmission &lhs, const GridTileSubmission &rhs) {
                return lhs.m_chunk_id == rhs.m_chunk_id and
                       lhs.m_material_id == rhs.m_material_id and
                       lhs.m_tile_range.m_min_x == rhs.m_tile_range.m_min_x and
                       lhs.m_tile_range.m_min_y == rhs.m_tile_range.m_min_y and
                       lhs.m_tile_range.m_max_x == rhs.m_tile_range.m_max_x and
                       lhs.m_tile_range.m_max_y == rhs.m_tile_range.m_max_y;
            });
        m_world.m_resident_table_stale = m_world.m_resident_table_stale or not unchanged;
        m_world.m_submitted_tiles.clear();
        m_world.m_submitted_tiles.reserve(submissions.size());
        for (const GridTileSubmission &submission: submissions) {
            m_world.m_submitted_tiles.push_back(submission);
        }
        return default_value_v;
    }

    void GridPass::clearTiles() noexcept {
        m_visibility_prepared = false;
        m_world.m_resident_table_stale = true;
        m_world.m_submitted_tiles.clear();
    }

    void GridPass::clearCache() noexcept {
        m_visibility_prepared = false;
        m_world.m_resident_table_stale = true;
        cancelCellCohort_();
        m_world.m_cell_slots.fill(std::nullopt);
        m_world.m_cell_slots_current.reset();
        m_world.m_cell_publication_deferred = false;
        m_world.m_tile_cache.clear();
        m_world.m_cell_cache.clear();
        // Keep the atlas allocated: its previous contents may still be read
        // by an in-flight draw. A future cell request repopulates its slot
        // only after its last submitted reader fence completes.
    }


    std::error_code GridPass::applyStagedFrame(const GridStagedFrame &stage) {
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, std::isfinite(stage.m_reference_thickness_m) and stage.m_reference_thickness_m > 0.0f
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));
        if (stage.m_has_background) {
            for (u32 order = 0u; order < 4u; ++order) {
                const auto &layer = stage.m_background_layers[order];
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, layer.m_order == order and
                                      layer.m_texture_index < stage.m_terrain_images.size() and
                                      std::isfinite(layer.m_repeat_period_m) and
                                      layer.m_repeat_period_m >= 0.125f and
                                      layer.m_repeat_period_m <= 65536.0f and
                                      std::isfinite(layer.m_parallax_factor) and
                                      layer.m_parallax_factor >= 0.0f and
                                      layer.m_parallax_factor <= 1.0f and
                                      (order != 0u or (layer.m_color_rgba & 255u) == 255u)
                                  ? std::error_code{}
                                  : std::make_error_code(std::errc::invalid_argument));
            }
        }
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, (stage.m_cell_size_m == 1.0f or stage.m_cell_size_m == 1.0f / 3.0f)
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, stage.m_boundary_material_id > 0u and stage.m_boundary_material_id < 0xffffu
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, stage.m_terrain_images.size() <= 256u and stage.m_terrain_visuals.size() <= 65534u
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));
        u64 decoded_bytes = 0u;
        for (const auto &image: stage.m_terrain_images) {
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, image.m_width > 0u and
                                  image.m_width <= 2048u and
                                  image.m_height > 0u and
                                  image.m_height <= 2048u and
                                  image.m_storage.isOwned() and
                                  image.m_mip_count > 0u and
                                  image.m_mip_count <=
                                      static_cast<u32>(std::bit_width((std::max) (image.m_width, image.m_height))) and
                                  image.m_subresources.size() == image.m_mip_count and
                                  image.m_dimension == image::EImageDimension::image2d and
                                  not image.m_is_block and
                                  image.m_tag == image::EBlockTag::none and
                                  (image.m_format == image::ENativeImageFormat::rgba8_linear or
                                      image.m_format == image::ENativeImageFormat::rgba8_srgb) and
                                  image.m_storage.isMaterialized()
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));
            const u64 bytes = image.m_storage.getBufferData().size();
            u64 offset = 0u;
            for (u32 level = 0u; level < image.m_mip_count; ++level) {
                const u64 width = image::mipExtentAt(image.m_width, level);
                const u64 height = image::mipExtentAt(image.m_height, level);
                const u64 expected = width * height * 4u;
                const auto &subresource = image.m_subresources[level];
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, offset <= bytes and expected <= bytes - offset
                                  ? std::error_code{}
                                  : std::make_error_code(std::errc::invalid_argument));
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, subresource.m_view.isMaterialized() and
                                      subresource.m_view.getBufferData().data() ==
                                          image.m_storage.getBufferData().data() + offset and
                                      subresource.m_view.getBufferData().size() == expected and
                                      subresource.m_row_pitch == width * 4u and
                                      subresource.m_slice_pitch == expected
                                  ? std::error_code{}
                                  : std::make_error_code(std::errc::invalid_argument));
                offset += expected;
            }
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, bytes == offset ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, bytes <= 128u * 1024u * 1024u - decoded_bytes
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));
            decoded_bytes += bytes;
        }
        std::bitset<65536u> material_ids;
        for (const GridTerrainVisual &visual: stage.m_terrain_visuals) {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, validateGridMaterialOptics(visual));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, validateGridMaterialSurface(visual, stage.m_terrain_images));

            const auto in_range = [](const float value, const float lo, const float hi) {
                return std::isfinite(value) and value >= lo and value <= hi;
            };
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, in_range(visual.m_metallic, 0.0f, 1.0f) and
                                  in_range(visual.m_roughness, 0.0f, 1.0f) and
                                  in_range(visual.m_opacity, 0.0f, 1.0f) and
                                  in_range(visual.m_ior, 1.0f, 3.0f) and
                                  in_range(visual.m_normal_scale, 0.0f, 4.0f) and
                                  in_range(visual.m_refraction_depth_m, 0.0f, 1.0f) and
                                  in_range(visual.m_emissive_rgb[0], 0.0f, 1.0f) and
                                  in_range(visual.m_emissive_rgb[1], 0.0f, 1.0f) and
                                  in_range(visual.m_emissive_rgb[2], 0.0f, 1.0f) and
                                  std::isfinite(visual.m_emissive_strength) and
                                  visual.m_emissive_strength >= 0.0f and
                                  (visual.m_surface_flags & ~(kGridSurfaceOpticalBlend |
                                                                kGridSurfaceTextureRepeat |
                                                                kGridSurfaceParticleSolid |
                                                                kGridSurfaceParticleLiquid |
                                                                kGridSurfaceParticleForm)) == 0u and
                                  (visual.m_surface_flags & (kGridSurfaceParticleSolid | kGridSurfaceParticleLiquid)) !=
                                      (kGridSurfaceParticleSolid | kGridSurfaceParticleLiquid) and
                                  (visual.m_normal_texture_index == 0xffffffffu or
                                      (visual.m_normal_texture_index < stage.m_terrain_images.size() and
                                          stage.m_terrain_images[visual.m_normal_texture_index].m_format ==
                                              image::ENativeImageFormat::rgba8_linear))
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, visual.m_material_id > 0u and
                                  visual.m_material_id < 0xffffu and
                                  not material_ids.test(visual.m_material_id) and
                                  std::isfinite(visual.m_roundness) and
                                  visual.m_roundness >= 0.0f and
                                  visual.m_roundness <= 1.0f and
                                  std::isfinite(visual.m_texture_period_m) and
                                  visual.m_texture_period_m >= 4096.0f / (std::numeric_limits<float>::max)() and
                                  (visual.m_texture_index == 0xffffffffu or
                                      visual.m_texture_index < stage.m_terrain_images.size())
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));
            material_ids.set(visual.m_material_id);
        }
        PPR_RETURN_ERROR_ON_FAIL(GridPass, validateParticles_(stage));

        const bool optical_policy_change = m_world.m_cell_size_m != stage.m_cell_size_m or
                                           m_world.m_contours_enabled != stage.m_has_catalog or
                                           m_world.m_boundary_material_id != stage.m_boundary_material_id;

        if (m_world.m_visuals_set) {
            const bool same = m_world.m_content_fingerprint == stage.m_content_fingerprint and
                              m_world.m_cell_size_m == stage.m_cell_size_m and
                              m_world.m_reference_thickness_m == stage.m_reference_thickness_m and
                              m_world.m_has_background == stage.m_has_background and
                              std::ranges::equal(
                                  m_world.m_background_layers, stage.m_background_layers,
                                  [](const GridBackgroundLayer &a, const GridBackgroundLayer &b) {
                                      return a.m_texture_index == b.m_texture_index and
                                             a.m_order == b.m_order and
                                             a.m_color_rgba == b.m_color_rgba and
                                             a.m_repeat_period_m == b.m_repeat_period_m and
                                             a.m_parallax_factor == b.m_parallax_factor;
                                  }) and
                              sameTerrainImages_(m_world.m_texture_inventory->m_images, stage.m_terrain_images) and
                              std::ranges::equal(
                                  m_world.m_terrain_visuals, stage.m_terrain_visuals,
                                  [](const GridTerrainVisual &a, const GridTerrainVisual &b) {
                                      return a.m_material_id == b.m_material_id and
                                             a.m_color_rgba == b.m_color_rgba and
                                             a.m_texture_index == b.m_texture_index and
                                             a.m_texture_period_m == b.m_texture_period_m and
                                             a.m_roundness == b.m_roundness and
                                             a.m_normal_texture_index == b.m_normal_texture_index and
                                             a.m_metallic == b.m_metallic and
                                             a.m_roughness == b.m_roughness and
                                             a.m_opacity == b.m_opacity and
                                             std::ranges::equal(a.m_emissive_rgb, b.m_emissive_rgb) and
                                             a.m_emissive_strength == b.m_emissive_strength and
                                             a.m_ior == b.m_ior and
                                             a.m_normal_scale == b.m_normal_scale and
                                             a.m_refraction_depth_m == b.m_refraction_depth_m and
                                             a.m_surface_flags == b.m_surface_flags and
                                             a.m_transport_model == b.m_transport_model and
                                             std::ranges::equal(a.m_sigma_per_m, b.m_sigma_per_m) and
                                             a.m_particle_opacity == b.m_particle_opacity and
                                             std::ranges::equal(a.m_particle_sigma_per_m, b.m_particle_sigma_per_m) and
                                             a.m_surface_texture_index == b.m_surface_texture_index and
                                             a.m_height_scale_m == b.m_height_scale_m;
                                  });
            // Catalog changes require an independently prepared world bundle.
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, same ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        } else if (not stage.m_terrain_visuals.empty()) {
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, m_world.m_terrain_palette == nullptr
                              ? std::error_code{}
                              : std::make_error_code(std::errc::operation_not_permitted));
            m_world.m_terrain_visuals = stage.m_terrain_visuals;
            m_world.m_texture_inventory = std::make_shared<TerrainTextureInventory>();
            m_world.m_texture_inventory->m_images = stage.m_terrain_images;
            m_world.m_content_fingerprint = stage.m_content_fingerprint;
            m_world.m_visuals_set = true;
        }
        if (optical_policy_change) {
            m_world.m_resident_table_stale = true;
        }
        m_world.m_cell_size_m = stage.m_cell_size_m;
        m_world.m_contours_enabled = stage.m_has_catalog;
        m_world.m_boundary_material_id = stage.m_boundary_material_id;
        m_world.m_has_background = stage.m_has_background;
        m_world.m_background_layers = stage.m_background_layers;
        m_world.m_reference_thickness_m = stage.m_reference_thickness_m;
        if (stage.m_reset_caches) {
            clearTiles();
            clearCache();
        }
        PPR_RETURN_ERROR_ON_FAIL(GridPass, stageDiagnostic_(stage));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, submitTiles(std::span<const GridTileSubmission>{stage.m_tiles}));
        if (m_device != nullptr) {
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, ensureTerrainCells_(*m_device, stage.m_world_edge, stage.m_reset_caches));
        }

        for (const GridStagedUpload &upload: stage.m_uploads) {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, appendDiagnostic_(upload));
            GridUploadRequest request{};
            request.m_chunk_id = upload.m_chunk_id;
            request.m_tile_data_view = std::span<const GridTilePayload>{&upload.m_payload, 1u};
            request.m_cell_materials = std::span<const u16>{
                upload.m_cell_materials.data(), upload.m_cell_materials.size()};
            request.m_cell_words = std::span<const u32>{upload.m_cell_words.data(), upload.m_cell_words.size()};
            const Expected<u32> uploaded = requestUpload(request);
            if (not uploaded) [[unlikely]] {
                clearTiles();
                clearCache();
                return uploaded.error();
            }
            if (*uploaded != 1u) [[unlikely]] {
                clearTiles();
                clearCache();
                return std::make_error_code(std::errc::state_not_recoverable);
            }
        }

        stageParticles_(stage);
        // The packet's publication state travels with the stage so the pass can
        // report it and so a `held` draw knows a missing preparation is the hold,
        // not a caller error. Liveness itself is re-derived in
        // prepareGpuParticles, never trusted from this field (finding D10).
        m_world.m_particle_presentation = stage.m_particle_presentation;
        return default_value_v;
    }

    std::error_code GridPass::stageWorldCandidate(
        const u64 job_id, const u64 world_generation, const GridStagedFrame &stage, const bool uploads_complete) {
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, job_id != 0u and world_generation != 0u ? std::error_code{}
                                                              : std::make_error_code(std::errc::invalid_argument));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, stage.m_diagnostic_revision == 0u or stage.m_diagnostic_revision == job_id
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, not m_candidate_world and not m_retiring_world
                          ? std::error_code{}
                          : std::make_error_code(std::errc::device_or_resource_busy));
        auto candidate = std::make_unique<WorldResources>();
        std::swap(m_world, *candidate);
        bool staged = false;
        PPR_DEFER {
            std::swap(m_world, staged ? *m_candidate_world : *candidate);
            m_resident_table_uploaded.fill(false);
            m_chunk_slot_uploaded.fill(false);
            m_visibility_prepared = false;
        };
        PPR_RETURN_ERROR_ON_FAIL(GridPass, applyStagedFrame(stage));
        m_world.m_job_id = job_id;
        m_world.m_world_generation = world_generation;
        m_world.m_content_fingerprint = stage.m_content_fingerprint;
        m_world.m_candidate_uploads_complete = uploads_complete;

        if (stage.m_gpu_particles) {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, applyGpuParticleView(*stage.m_gpu_particles));
        }

        // The guard restores the active world; retain the candidate owner only
        // after all CPU staging has succeeded.
        m_candidate_world = std::move(candidate);
        staged = true;
        return {};
    }

    std::error_code GridPass::appendWorldCandidate(
        const u64 job_id, const u64 world_generation, const std::span<const GridStagedUpload> uploads,
        const bool final_batch) {
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, m_candidate_world and
                              m_candidate_world->m_job_id == job_id and
                              m_candidate_world->m_world_generation == world_generation and
                              not m_candidate_world->m_candidate_uploads_complete
                          ? std::error_code{}
                          : std::make_error_code(std::errc::operation_not_permitted));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, not uploads.empty() and uploads.size() <= 8u ? std::error_code{}
                                                                   : std::make_error_code(std::errc::invalid_argument));
        std::swap(m_world, *m_candidate_world);
        PPR_DEFER {
            std::swap(m_world, *m_candidate_world);
        };

        for (const auto &upload: uploads) {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, appendDiagnostic_(upload));
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, upload.m_cell_materials.size() == kCellsPerChunk
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));
            if (m_device != nullptr) {
                PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureTerrainCells_(*m_device, m_world.m_world_edge));
            }
            const auto applied = requestUpload(
                GridUploadRequest{
                    upload.m_chunk_id, std::span{&upload.m_payload, 1u}, std::span<const u16>{upload.m_cell_materials},
                    std::span<const u32>{upload.m_cell_words}});
            PPR_RETURN_ERROR_ON_FAIL(GridPass, applied);
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, *applied == 1u ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        }
        if (final_batch) {
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, m_world.m_cell_cache.size() == m_world.m_submitted_tiles.size()
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));
            m_world.m_candidate_uploads_complete = true;
        }
        return {};
    }

    Expected<bool> GridPass::advanceWorldCandidate(
        rhi::IDevice &device, const FenceCompletionValue completed, const u32 chunk_budget) {
        reclaimCompleted_(completed);
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, m_candidate_world != nullptr ? std::error_code{}
                                                   : std::make_error_code(std::errc::operation_not_permitted));

        ++m_candidate_advances;
        auto &inventory = m_candidate_world->m_texture_inventory;
        if (inventory and not inventory->m_reuse_checked) {
            inventory->m_reuse_checked = true;

            const auto &active = m_world.m_texture_inventory;
            if (active and
                active->m_sealed and
                active->m_device == &device and
                not m_world.m_upload_submission_pending) {
                ++m_texture_inventory_comparisons;
                if (sameTerrainImages_(active->m_images, inventory->m_images)) {
                    inventory = active;
                    ++m_texture_inventory_reuses;
                    PPR_LOG(
                        GridPass, info, "Terrain texture inventory reused",
                        {{"job", m_candidate_world->m_job_id}, {"generation", m_candidate_world->m_world_generation},
                            {"images", inventory->m_images.size()}, {"new_texture_uploads", 0u},
                            {"new_texture_bytes", 0u}, {"reuses", m_texture_inventory_reuses}});
                }
            }
        }

        std::swap(m_world, *m_candidate_world);
        PPR_DEFER {
            std::swap(m_world, *m_candidate_world);
            m_resident_table_uploaded.fill(false);
            m_chunk_slot_uploaded.fill(false);
            m_visibility_prepared = false;
        };

        if (not m_world.m_candidate_uploads_complete) {
            const auto visuals = prepareTerrainVisuals_(device, 1u);
            PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, visuals);
            return false;
        }

        const auto prepared = tryPrepareCellUploads(device, completed, chunk_budget);
        PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, prepared);

        m_world.m_prepared = *prepared;
        if (m_world.m_prepared) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, admitParticleSeeds_(device));
        }

        return m_world.m_prepared;
    }

    std::error_code GridPass::stageDiagnostic_(const GridStagedFrame &stage) {
        if (stage.m_diagnostic_revision == 0u) {
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass,
                stage.m_diagnostic_mode == EGridDiagnosticMode::textured and stage.m_diagnostic_palette.empty()
                    ? std::error_code{}
                    : std::make_error_code(std::errc::invalid_argument));
            // Publish invalidation with the entire cell cohort, preserving the
            // old baseline while replacement slots are still being filled.
            m_world.m_initial_matter_invalidation_pending = m_world.m_initial_matter_invalidation_pending or
                                                            not stage.m_initial_matter_valid;
            return {}; // Ordinary terrain frames retain the active immutable preview.
        }
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, m_world.m_world_generation == 0u and m_world.m_diagnostic_revision == 0u
                          ? std::error_code{}
                          : std::make_error_code(std::errc::operation_not_permitted));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            stage.m_diagnostic_mode <= EGridDiagnosticMode::initial_matter and
                    stage.m_diagnostic_palette.size() <= 65536u and
                    (stage.m_diagnostic_mode == EGridDiagnosticMode::textured or not stage.m_diagnostic_palette.empty())
                ? std::error_code{}
                : std::make_error_code(std::errc::invalid_argument));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            stage.m_diagnostic_mode != EGridDiagnosticMode::material or stage.m_diagnostic_palette.size() == 65536u
                ? std::error_code{}
                : std::make_error_code(std::errc::invalid_argument));
        for (const auto &entry: stage.m_diagnostic_palette) {
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, std::isfinite(entry.m_fill_height_fine) and
                                  entry.m_fill_height_fine >= 0.0f and
                                  entry.m_fill_height_fine <= 4096.0f
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));
        }
        m_world.m_diagnostic_mode = stage.m_diagnostic_mode;
        m_world.m_diagnostic_revision = stage.m_diagnostic_revision;
        m_world.m_diagnostic_palette = stage.m_diagnostic_palette;
        m_world.m_initial_matter_valid = stage.m_initial_matter_valid;
        return {};
    }

    std::error_code GridPass::appendDiagnostic_(const GridStagedUpload &upload) {
        if (m_world.m_diagnostic_mode == EGridDiagnosticMode::textured or
            m_world.m_diagnostic_mode == EGridDiagnosticMode::material) {
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, upload.m_diagnostic_indices.empty() ? std::error_code{}
                                                              : std::make_error_code(std::errc::invalid_argument));
            return {};
        }
        if (upload.m_diagnostic_indices.empty() and m_world.m_prepared) {
            return {}; // Later terrain edits retain immutable biome/temperature identity.
        }
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, upload.m_chunk_id < kGridTileCacheCapacity and
                              upload.m_diagnostic_indices.size() == kCellsPerChunk and
                              m_world.m_diagnostic_atlas == nullptr
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));
        auto &words = m_world.m_diagnostic_words[upload.m_chunk_id];
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, words.empty() ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        words.resize(kCellWordsPerChunk);
        for (u32 index = 0u; index < kCellsPerChunk; index += 2u) {
            const u16 a = upload.m_diagnostic_indices[index], b = upload.m_diagnostic_indices[index + 1u];
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, a < m_world.m_diagnostic_palette.size() and b < m_world.m_diagnostic_palette.size()
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));
            words[index / 2u] = a | (static_cast<u32>(b) << 16u);
        }
        return {};
    }

    Expected<bool> GridPass::prepareDiagnostic_(rhi::IDevice &device, const u32 chunk_budget) {
        if (m_world.m_diagnostic_mode == EGridDiagnosticMode::textured) {
            return true;
        }
        if (not m_world.m_diagnostic_colors) {
            rhi::BufferDesc desc{};
            desc.size = m_world.m_diagnostic_palette.size() * sizeof(GridDiagnosticColor);
            desc.elementSize = sizeof(GridDiagnosticColor);
            desc.usage = rhi::BufferUsage::ShaderResource;
            desc.defaultState = rhi::ResourceState::ShaderResource;
            desc.label = "grid diagnostic palette";
            // Initialization may enqueue an upload even before the bundle is drawn.
            m_world.m_upload_submission_pending = true;
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                GridPass,
                device.createBuffer(desc, m_world.m_diagnostic_palette.data(), m_world.m_diagnostic_colors.writeRef()));
        }
        if (m_world.m_diagnostic_mode == EGridDiagnosticMode::material) {
            return true;
        }
        if (not m_world.m_diagnostic_atlas) {
            rhi::BufferDesc desc{};
            desc.size = static_cast<u64>(kGridTileCacheCapacity) * kCellWordsPerChunk * sizeof(u32);
            desc.elementSize = sizeof(u32);
            desc.memoryType = rhi::MemoryType::Upload;
            desc.usage = rhi::BufferUsage::ShaderResource;
            desc.defaultState = rhi::ResourceState::ShaderResource;
            desc.label = "grid diagnostic index atlas";
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                GridPass, device.createBuffer(desc, nullptr, m_world.m_diagnostic_atlas.writeRef()));
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                GridPass,
                device.mapBuffer(m_world.m_diagnostic_atlas, rhi::CpuAccessMode::Write, &m_world.m_diagnostic_mapped));
        }
        auto *const target = static_cast<u32 *>(m_world.m_diagnostic_mapped);
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, target != nullptr ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        const u32 end = m_world.m_diagnostic_cursor +
                        std::min(chunk_budget, kGridTileCacheCapacity - m_world.m_diagnostic_cursor);
        for (; m_world.m_diagnostic_cursor < end; ++m_world.m_diagnostic_cursor) {
            const auto &words = m_world.m_diagnostic_words[m_world.m_diagnostic_cursor];
            u32 *const destination = target + m_world.m_diagnostic_cursor * kCellWordsPerChunk;
            if (words.empty()) {
                std::fill_n(destination, kCellWordsPerChunk, 0u);
            } else {
                std::memcpy(destination, words.data(), kCellWordsPerChunk * sizeof(u32));
            }
        }
        return m_world.m_diagnostic_cursor == kGridTileCacheCapacity;
    }

    std::error_code GridPass::activateWorldCandidate(
        const u64 job_id, const u64 world_generation, const u64 fingerprint) {
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, m_candidate_world and
                              m_candidate_world->m_prepared and
                              m_candidate_world->m_job_id == job_id and
                              m_candidate_world->m_world_generation == world_generation and
                              m_candidate_world->m_content_fingerprint == fingerprint
                          ? std::error_code{}
                          : std::make_error_code(std::errc::operation_not_permitted));
        PPR_ASSERT(not m_retiring_world);
        std::swap(m_world, *m_candidate_world);
        m_background_ready = false;
        m_retiring_world = std::move(m_candidate_world);
        if (m_retiring_world->m_initial_particle_epoch)
            m_retiring_world->m_initial_particle_epoch->fetch_add(1u, std::memory_order_release);
        m_resident_table_uploaded.fill(false);
        m_chunk_slot_uploaded.fill(false);
        m_visibility_prepared = false;
        return {};
    }

    void GridPass::cancelWorldCandidate(const u64 job_id) noexcept {
        if (m_candidate_world and m_candidate_world->m_job_id == job_id) {
            PPR_ASSERT(not m_retiring_world);
            // Even an unprepared header owns decoded images and chunk payloads.
            // Dispose it incrementally; submitted initialization also needs its fence.
            m_retiring_world = std::move(m_candidate_world);
            if (m_retiring_world->m_initial_particle_epoch)
                m_retiring_world->m_initial_particle_epoch->fetch_add(1u, std::memory_order_release);
        }
    }

    bool GridPass::worldCandidateAdmissionReady(const FenceCompletionValue completed) noexcept {
        reclaimCompleted_(completed);
        return not m_candidate_world and not m_retiring_world;
    }

    bool GridPass::worldCandidateMatches(
        const u64 job_id, const u64 world_generation, const u64 fingerprint) const noexcept {
        return m_candidate_world and
               m_candidate_world->m_job_id == job_id and
               m_candidate_world->m_world_generation == world_generation and
               m_candidate_world->m_content_fingerprint == fingerprint;
    }

    Expected<u32> GridPass::requestUpload(const GridUploadRequest &request) {
        m_visibility_prepared = false;
        // Pure CPU like submitTiles: the tile cache is pass-owned CPU data,
        // so quiescent tiles keep serving through device loss while
        // GPU-touching calls park.
        const GridTileSubmission *staged = nullptr;
        for (const GridTileSubmission &submission: m_world.m_submitted_tiles) {
            if (submission.m_chunk_id == request.m_chunk_id) {
                staged = &submission;
                break;
            }
        }
        if (staged == nullptr) [[unlikely]] {
            return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
        }

        const u32 dirty_count = static_cast<u32>(std::popcount(staged->m_dirty_mask));
        const bool has_cells = not request.m_cell_materials.empty();
        const bool has_words = not request.m_cell_words.empty();
        if (request.m_tile_data_view.size() < dirty_count or
            (has_cells and request.m_cell_materials.size() != kCellsPerChunk) or
            (has_words and request.m_cell_words.size() != kCellsPerChunk) or
            (has_words and not has_cells) or
            (has_words and m_device != nullptr and (m_world.m_world_edge == 0u or not m_world.m_terrain_cells)))
            [[unlikely]] {
            return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
        }
        if (has_cells) {
            const u32 chunk_x = request.m_chunk_id % (kGridWorldEdge / kGridTileEdge);
            const u32 chunk_y = request.m_chunk_id / (kGridWorldEdge / kGridTileEdge);
            const GridTileRange &range = staged->m_tile_range;
            if (request.m_chunk_id >= kGridTileCacheCapacity or
                range.m_min_x != static_cast<i32>(chunk_x * kGridTileEdge) or
                range.m_min_y != static_cast<i32>(chunk_y * kGridTileEdge) or
                range.m_max_x != static_cast<i32>((chunk_x + 1u) * kGridTileEdge) or
                range.m_max_y != static_cast<i32>((chunk_y + 1u) * kGridTileEdge)) [[unlikely]] {
                return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
            }
            if (has_words and
                m_world.m_world_edge != 0u and
                (range.m_min_x < 0 or
                    range.m_min_y < 0 or
                    static_cast<u32>(range.m_max_x) > m_world.m_world_edge or
                    static_cast<u32>(range.m_max_y) > m_world.m_world_edge)) [[unlikely]] {
                return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
            }
        }
        if (dirty_count == 0u) {
            // Quiescent chunk: nothing to upload, the cache keeps serving it.
            return 0u;
        }

        const bool is_new_entry = m_world.m_tile_cache.find(request.m_chunk_id) == m_world.m_tile_cache.end();
        if (is_new_entry and m_world.m_tile_cache.size() >= kGridTileCacheCapacity) [[unlikely]] {
            return std::unexpected{std::make_error_code(std::errc::no_buffer_space)};
        }

        // Pack before touching either cache. The low halfword is even cell i,
        // the high halfword is cell i+1 (including transparent 0xffff).
        std::unique_ptr<std::array<u32, kCellWordsPerChunk>> packed{};
        Array<u32> full_words;
        if (has_cells) {
            packed = std::make_unique<std::array<u32, kCellWordsPerChunk>>();
            for (u32 word = 0u; word < kCellWordsPerChunk; ++word) {
                (*packed)[word] = static_cast<u32>(request.m_cell_materials[word * 2u]) |
                                  (static_cast<u32>(request.m_cell_materials[word * 2u + 1u]) << 16u);
            }
        }
        if (has_words) {
            full_words.assign(request.m_cell_words.begin(), request.m_cell_words.end());
        }

        // Chunk-sized tiles carry exactly one dirty tile (bit 0); the loop
        // stays general in tile-index order for a finer tiling that never
        // arrived, consuming one view element per set bit.
        u32 uploaded = 0u;
        for (u32 tile = 0u; tile < kTilesPerChunk; ++tile) {
            if ((staged->m_dirty_mask & (u64{1u} << tile)) == 0u) {
                continue;
            }
            GridCachedTile cached{};
            cached.m_payload = request.m_tile_data_view[uploaded];
            cached.m_material_id = staged->m_material_id;
            if (const auto found = m_world.m_tile_cache.find(request.m_chunk_id); found != m_world.m_tile_cache.end()) {
                found->second = cached;
            } else {
                m_world.m_tile_cache.emplace(request.m_chunk_id, cached);
            }
            ++uploaded;
        }

        m_upload_count += uploaded;
        m_world.m_resident_table_stale = true;
        if (has_cells) {
            const auto previous = m_world.m_cell_cache.find(request.m_chunk_id);
            const bool changed = previous == m_world.m_cell_cache.end() or
                                 *previous->second.m_words != *packed or
                                 (has_words and previous->second.m_cells != full_words);
            // A deferred frame can replay the same unacknowledged revision.
            // Keep its partially copied cohort unless the actual cells change.
            if (changed) {
                const u64 generation = previous == m_world.m_cell_cache.end() ? 1u : previous->second.m_generation + 1u;
                bool has_optical = false;
                float optical_min_x = 128.0f;
                float optical_min_y = 128.0f;
                float optical_max_x = 0.0f;
                float optical_max_y = 0.0f;
                for (u32 cell_index = 0u; cell_index < request.m_cell_materials.size(); ++cell_index) {
                    const u16 material = request.m_cell_materials[cell_index];
                    if (material == 0u or
                        material >= 0xffffu or
                        material >= m_world.m_terrain_visuals.size() or
                        (m_world.m_terrain_visuals[material].m_surface_flags & kGridSurfaceOpticalBlend) == 0u) {
                        continue;
                    }
                    const float cell_x = static_cast<float>(cell_index % 128u);
                    const float cell_y = static_cast<float>(cell_index / 128u);
                    has_optical = true;
                    optical_min_x = std::min(optical_min_x, cell_x);
                    optical_min_y = std::min(optical_min_y, cell_y);
                    optical_max_x = std::max(optical_max_x, cell_x);
                    optical_max_y = std::max(optical_max_y, cell_y);
                }
                cancelCellCohort_();
                m_world.m_cell_cache.insert_or_assign(
                    request.m_chunk_id,
                    GridCachedCells{
                        std::move(packed), std::move(full_words), generation, true, has_words, has_optical,
                        float2{optical_min_x, optical_min_y}, float2{optical_max_x, optical_max_y}});
            }
        } else {
            cancelCellCohort_();
            m_world.m_cell_cache.erase(request.m_chunk_id);
            if (request.m_chunk_id < kGridTileCacheCapacity and m_world.m_cell_slots[request.m_chunk_id]) {
                m_world.m_cell_slots_current.reset(*m_world.m_cell_slots[request.m_chunk_id]);
                m_world.m_cell_slots[request.m_chunk_id].reset();
            }
        }
        return uploaded;
    }

    std::error_code GridPass::createThermalLut_(rhi::IDevice &device, const std::filesystem::path &content_dir) {
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            m_thermal_lut == nullptr ? std::error_code{} : std::make_error_code(std::errc::already_connected));
        std::ifstream file{content_dir / "lighting" / "thermal_lut.bin", std::ios::binary};
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, file ? std::error_code{} : std::make_error_code(std::errc::no_such_file_or_directory));
        Array<std::byte> bytes(lighting::kThermalLutBytes);
        file.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, file.gcount() == static_cast<std::streamsize>(bytes.size())
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));

        rhi::BufferDesc desc{};
        desc.size = bytes.size();
        desc.elementSize = lighting::kThermalLutStride;
        desc.memoryType = rhi::MemoryType::Upload;
        desc.usage = rhi::BufferUsage::ShaderResource;
        desc.defaultState = rhi::ResourceState::ShaderResource;
        desc.label = "generated thermal lookup";
        return make_error_code(device.createBuffer(desc, bytes.data(), m_thermal_lut.writeRef()));
    }

    std::error_code GridPass::createBrdfLut_(
        IRhiService &rhi_service, IShaderService &shader_service, const std::filesystem::path &content_dir) {
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, m_brdf_lut == nullptr ? std::error_code{} : std::make_error_code(std::errc::already_connected));
        rhi::IDevice &device = rhi_service.getDevice();

        shader::SharedModule module{};
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, shader_service.loadModuleFromFile(
                          content_dir / TEXT("shaders") / TEXT("material_brdf_lut.slang"), "material_brdf_lut",
                          module.writeRef()));
        shader::ComPtr<slang::IEntryPoint> entry;
        PPR_RETURN_ERROR_ON_FAIL(GridPass, module->findEntryPointByName("integrateBrdfLut", entry.writeRef()));
        slang::IComponentType *entries[]{entry.get()};
        rhi::ShaderProgramDesc program_desc{};
        program_desc.linkingStyle = rhi::LinkingStyle::SingleProgram;
        program_desc.slangGlobalScope = module.get();
        program_desc.slangEntryPoints = entries;
        program_desc.slangEntryPointCount = 1u;
        shader::ComPtr<rhi::IShaderProgram> program;
        shader::Diagnose diagnostics;
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, device.createShaderProgram(program_desc, program.writeRef(), diagnostics.writeRef()));
        rhi::ComPtr<rhi::IComputePipeline> pipeline;
        rhi::ComputePipelineDesc pipeline_desc{};
        pipeline_desc.program = program.get();
        PPR_RETURN_ERROR_ON_FAIL(GridPass, device.createComputePipeline(pipeline_desc, pipeline.writeRef()));

        rhi::TextureDesc texture_desc{};
        texture_desc.type = rhi::TextureType::Texture2D;
        texture_desc.size = {.width = lighting::kBrdfLutWidth, .height = lighting::kBrdfLutHeight, .depth = 1u};
        texture_desc.arrayLength = 1u;
        texture_desc.mipCount = 1u;
        texture_desc.format = rhi::Format::RG16Float;
        texture_desc.memoryType = rhi::MemoryType::DeviceLocal;
        texture_desc.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::ShaderResource) | static_cast<u32>(rhi::TextureUsage::UnorderedAccess));
        texture_desc.defaultState = rhi::ResourceState::UnorderedAccess;
        texture_desc.label = "immutable BRDF integration table";
        rhi::ComPtr<rhi::ITexture> texture;
        PPR_RETURN_ERROR_ON_FAIL(GridPass, device.createTexture(texture_desc, nullptr, texture.writeRef()));
        rhi::ComPtr<rhi::ITextureView> view;
        PPR_RETURN_ERROR_ON_FAIL(GridPass, texture->getDefaultView(view.writeRef()));

        rhi::SamplerDesc sampler_desc{};
        sampler_desc.minFilter = rhi::TextureFilteringMode::Linear;
        sampler_desc.magFilter = rhi::TextureFilteringMode::Linear;
        sampler_desc.mipFilter = rhi::TextureFilteringMode::Linear;
        sampler_desc.addressU = rhi::TextureAddressingMode::ClampToEdge;
        sampler_desc.addressV = rhi::TextureAddressingMode::ClampToEdge;
        sampler_desc.addressW = rhi::TextureAddressingMode::ClampToEdge;
        sampler_desc.maxAnisotropy = 1u;
        rhi::ComPtr<rhi::ISampler> sampler;
        PPR_RETURN_ERROR_ON_FAIL(GridPass, device.createSampler(sampler_desc, sampler.writeRef()));

        rhi::ComPtr<rhi::ICommandQueue> queue;
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, make_error_code(device.getQueue(rhi::QueueType::Graphics, queue.writeRef())));
        rhi::ComPtr<rhi::ICommandEncoder> encoder;
        PPR_RETURN_ERROR_ON_FAIL(GridPass, make_error_code(queue->createCommandEncoder(encoder.writeRef())));
        encoder->setTextureState(texture, rhi::ResourceState::UnorderedAccess);

        rhi::ComPtr<rhi::IShaderObject> root;
        PPR_RETURN_ERROR_ON_FAIL(GridPass, device.createRootShaderObject(program, root.writeRef()));
        rhi::ShaderCursor cursor{root.get()};
        PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_brdf_lut"].setBinding(rhi::Binding(view)));
        {
            encoder->pushDebugGroup("Grid.BrdfLut", {});
            PPR_DEFER {
                encoder->popDebugGroup();
            };
            auto *const pass = encoder->beginComputePass();
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, pass != nullptr ? std::error_code{} : std::make_error_code(std::errc::io_error));
            PPR_DEFER {
                pass->end();
            };
            pass->bindPipeline(pipeline, root);
            pass->dispatchCompute(lighting::kBrdfLutWidth / 8u, lighting::kBrdfLutHeight / 8u, 1u);
        }

        encoder->setTextureState(texture, rhi::ResourceState::ShaderResource);
        rhi::ComPtr<rhi::ICommandBuffer> commands;
        PPR_RETURN_ERROR_ON_FAIL(GridPass, make_error_code(encoder->finish(commands.writeRef())));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, make_error_code(queue->submit(commands)));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, make_error_code(queue->waitOnHost()));

        m_brdf_lut = std::move(texture);
        m_brdf_lut_view = std::move(view);
        m_brdf_sampler = std::move(sampler);
        return {};
    }

    std::error_code GridPass::ensureTerrainCells_(rhi::IDevice &device, const u32 edge, const bool recreate) {
        if (edge == 0u) {
            return {};
        }
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, edge <= static_cast<u32>(kGridWorldEdge) ? std::error_code{}
                                                               : std::make_error_code(std::errc::invalid_argument));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, (m_world.m_world_edge == 0u or m_world.m_world_edge == edge)
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));
        if (not recreate and m_world.m_terrain_cells and m_world.m_terrain_staging) {
            return {};
        }

        rhi::BufferDesc desc{};
        desc.size = static_cast<u64>(edge) * edge * sizeof(u32);
        desc.elementSize = sizeof(u32);
        desc.memoryType = rhi::MemoryType::DeviceLocal;
        desc.usage = static_cast<rhi::BufferUsage>(
            static_cast<u32>(rhi::BufferUsage::ShaderResource) | static_cast<u32>(rhi::BufferUsage::CopyDestination));
        desc.defaultState = rhi::ResourceState::ShaderResource;
        desc.label = "world packed terrain input";
        // Chunks that are never presented (and chunks still awaiting a batched
        // upload) must read as the all-zero empty word, never undefined memory.
        Array<std::byte> zeros(static_cast<std::size_t>(desc.size), std::byte{0});
        rhi::ComPtr<rhi::IBuffer> terrain;
        PPR_RETURN_ERROR_ON_FAIL(GridPass, device.createBuffer(desc, zeros.data(), terrain.writeRef()));

        // The staging ring is bounded like the existing cohort and reuses the
        // completion-selected frame slot. Host writes target only this mapped
        // upload buffer; a queue-ordered copy publishes device-visible words.
        constexpr u32 staging_chunks = kTerrainUploadChunks * kTileRingSize;
        rhi::BufferDesc staging_desc{};
        staging_desc.size = static_cast<u64>(staging_chunks) * kCellsPerChunk * sizeof(u32);
        staging_desc.elementSize = sizeof(u32);
        staging_desc.memoryType = rhi::MemoryType::Upload;
        staging_desc.usage = rhi::BufferUsage::CopySource;
        staging_desc.defaultState = rhi::ResourceState::CopySource;
        staging_desc.label = "world packed terrain upload staging";
        rhi::ComPtr<rhi::IBuffer> staging;
        PPR_RETURN_ERROR_ON_FAIL(GridPass, device.createBuffer(staging_desc, nullptr, staging.writeRef()));
        void *mapped{};
        PPR_RETURN_ERROR_ON_FAIL(GridPass, device.mapBuffer(staging, rhi::CpuAccessMode::Write, &mapped));

        if (m_world.m_terrain_staging) {
            // The previous staging buffer is a recorded copy source for
            // submissions that may still be in flight. Defer both the buffer
            // and its mapping view; the closure unmaps before releasing.
            auto previous_staging = std::move(m_world.m_terrain_staging);
            rhi::IDevice *const unmap_device = &device;
            m_deferred_releases.defer(
                m_world.m_last_reader, [held = std::move(previous_staging), unmap_device]() mutable {
                    if (held != nullptr) {
                        std::ignore = unmap_device->unmapBuffer(held.get());
                    }
                    held.setNull();
                });
        }
        if (m_world.m_terrain_cells) {
            // The replaced full-domain input stays owned until its last
            // submitted reader completes; strong references alone do not make
            // its bytes immutable.
            auto previous = std::move(m_world.m_terrain_cells);
            m_deferred_releases.defer(
                m_world.m_last_reader, [held = std::move(previous)]() mutable { held.setNull(); });
        }
        m_world.m_terrain_cells = std::move(terrain);
        m_world.m_terrain_staging = std::move(staging);
        m_world.m_terrain_staging_mapped = mapped;
        m_world.m_terrain_staging_values.fill(kFenceValueNone);
        m_world.m_terrain_encoded_chunks.clear();
        m_world.m_terrain_encoded_generations.clear();
        m_world.m_terrain_staging_encoded = false;
        m_world.m_world_edge = edge;
        return {};
    }

    std::error_code GridPass::flushTerrainCells_(const PreRenderContext &context) {
        if (not m_world.m_terrain_cells or
            not m_world.m_terrain_staging or
            m_world.m_terrain_staging_mapped == nullptr or
            m_world.m_world_edge == 0u) {
            return {};
        }

        Array<u32> chunks;
        Array<u64> generations;
        for (const auto entry: m_world.m_cell_cache) {
            if (not entry.second.m_full_pending or entry.second.m_cells.size() != kCellsPerChunk) {
                continue;
            }
            chunks.push_back(entry.first);
            generations.push_back(entry.second.m_generation);
            if (chunks.size() == kTerrainUploadChunks) {
                break;
            }
        }
        if (chunks.empty()) {
            return {};
        }

        const u32 slot = m_tile_ring_cursor;
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, slot < kTileRingSize ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        if (not slotFenceComplete(context.m_completed_fence_value, m_world.m_terrain_staging_values[slot])) {
            if (not context.m_wait_for_fence) {
                return std::make_error_code(std::errc::device_or_resource_busy);
            }
            PPR_RETURN_ERROR_ON_FAIL(GridPass, context.m_wait_for_fence(m_world.m_terrain_staging_values[slot]));
        }

        auto *const staging = static_cast<u32 *>(m_world.m_terrain_staging_mapped);
        u32 *const slot_base = staging + static_cast<std::size_t>(slot) * kTerrainUploadChunks * kCellsPerChunk;
        for (std::size_t index = 0u; index < chunks.size(); ++index) {
            const auto found = m_world.m_cell_cache.find(chunks[index]);
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, found != m_world.m_cell_cache.end() and
                                  found->second.m_cells.size() == kCellsPerChunk and
                                  found->second.m_generation == generations[index]
                              ? std::error_code{}
                              : std::make_error_code(std::errc::state_not_recoverable));
            std::memcpy(slot_base + index * kCellsPerChunk, found->second.m_cells.data(), kCellsPerChunk * sizeof(u32));
        }

        const u32 chunks_per_edge = static_cast<u32>(kGridWorldEdge) / kGridTileEdge;
        context.m_encoder.setBufferState(m_world.m_terrain_cells, rhi::ResourceState::CopyDestination);
        context.m_encoder.setBufferState(m_world.m_terrain_staging, rhi::ResourceState::CopySource);
        for (std::size_t index = 0u; index < chunks.size(); ++index) {
            const u32 chunk_x = chunks[index] % chunks_per_edge;
            const u32 chunk_y = chunks[index] / chunks_per_edge;
            for (u32 row = 0u; row < kGridTileEdge; ++row) {
                const u64 destination = (static_cast<u64>(chunk_y * kGridTileEdge + row) * m_world.m_world_edge +
                                            chunk_x * kGridTileEdge) *
                                        sizeof(u32);
                const u64 source = (static_cast<u64>(slot) * kTerrainUploadChunks * kCellsPerChunk +
                                       index * kCellsPerChunk +
                                       row * kGridTileEdge) *
                                   sizeof(u32);
                context.m_encoder.copyBuffer(
                    m_world.m_terrain_cells, destination, m_world.m_terrain_staging, source,
                    kGridTileEdge * sizeof(u32));
            }
        }
        context.m_encoder.setBufferState(m_world.m_terrain_cells, rhi::ResourceState::ShaderResource);

        m_world.m_terrain_encoded_chunks = std::move(chunks);
        m_world.m_terrain_encoded_generations = std::move(generations);
        m_world.m_terrain_staging_slot = slot;
        m_world.m_terrain_staging_encoded = true;
        return {};
    }

    std::error_code GridPass::ensureCellBuffer_(rhi::IDevice &device, const bool atlas_required) {
        rhi::ComPtr<rhi::IBuffer> &buffer = atlas_required ? m_world.m_cell_atlas : m_world.m_cell_dummy;
        if (buffer != nullptr) {
            return default_value_v;
        }
        rhi::BufferDesc desc{};
        desc.size = atlas_required ? static_cast<u64>(kCellAtlasWords) * sizeof(u32) : sizeof(u32);
        desc.elementSize = sizeof(u32);
        desc.memoryType = rhi::MemoryType::Upload;
        desc.usage = rhi::BufferUsage::ShaderResource;
        desc.defaultState = rhi::ResourceState::ShaderResource;
        desc.label = atlas_required ? "grid cell material atlas" : "grid cell material dummy";
        PPR_RETURN_ERROR_ON_FAIL(GridPass, device.createBuffer(desc, nullptr, buffer.writeRef()));
        if (atlas_required) {
            if (const std::error_code err = make_error_code(device.mapBuffer(
                    buffer.get(), rhi::CpuAccessMode::Write, &m_world.m_cell_atlas_mapped))) [[unlikely]] {
                buffer.setNull();
                return err;
            }
        }
        return default_value_v;
    }

    void GridPass::cancelCellCohort_() noexcept {
        for (const u32 slot: m_world.m_cell_cohort_slots) {
            m_world.m_cell_slots_reserved.reset(slot);
        }
        m_world.m_cell_cohort_chunks.clear();
        m_world.m_cell_cohort_slots.clear();
        m_world.m_cell_cohort_cursor = 0u;
    }

    Expected<bool> GridPass::tryPrepareCellUploads(
        rhi::IDevice &device, const FenceCompletionValue completed, const u32 chunk_budget) {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, m_ready ? std::error_code{} : std::make_error_code(std::errc::not_connected));
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, chunk_budget > 0u and chunk_budget <= kGridTileCacheCapacity
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));
        const auto visuals = prepareTerrainVisuals_(device, 1u);
        PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, visuals);
        if (not *visuals) {
            m_world.m_cell_publication_deferred = true;
            return false;
        }
        Array<u32> pending;
        for (const auto entry: m_world.m_cell_cache) {
            if (entry.second.m_pending) {
                pending.push_back(entry.first);
            }
        }
        const auto prepared = prepareCellCohort_(device, pending, completed, chunk_budget);
        PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, prepared);
        const auto diagnostic = prepareDiagnostic_(device, chunk_budget);
        PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, diagnostic);
        if (*prepared and m_world.m_resident_table_stale) {
            // Retire the old table's pins before accepting another cohort,
            // even if frame admission later rejects the draw. Reader fences
            // continue protecting every retired physical slot.
            PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, rebuildResidentTable_());
        }
        m_world.m_cell_publication_deferred = not *prepared or not *diagnostic;
        if (m_world.m_cell_publication_deferred) {
            ++m_atlas_deferred_count;
        }
        if (*prepared and *diagnostic and m_world.m_initial_matter_invalidation_pending) {
            m_world.m_initial_matter_valid = false;
            m_world.m_initial_matter_invalidation_pending = false;
        }
        return *prepared and *diagnostic;
    }

    Expected<bool> GridPass::prepareCellCohort_(
        rhi::IDevice &device, const std::span<const u32> chunks, const FenceCompletionValue completed,
        const u32 chunk_budget) {
        if (chunks.empty()) {
            return true;
        }
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, chunks.size() <= kGridTileCacheCapacity ? std::error_code{}
                                                              : std::make_error_code(std::errc::no_buffer_space));
        if (m_world.m_cell_cohort_chunks.empty()) {
            Array<u32> slots;
            slots.reserve(chunks.size());
            for (u32 slot = 0u; slot < kCellAtlasSlots and slots.size() < chunks.size(); ++slot) {
                if (not m_world.m_cell_slots_current.test(slot) and
                    not m_world.m_resident_cell_slots.test(slot) and
                    not m_world.m_cell_slots_reserved.test(slot) and
                    slotFenceComplete(completed, m_world.m_cell_slot_values[slot])) {
                    slots.push_back(slot);
                }
            }
            if (slots.size() != chunks.size()) {
                return false;
            }
            // Allocate/copy all CPU state before reserving any physical slot.
            Array<u32> cohort;
            cohort.assign(chunks.begin(), chunks.end());
            m_world.m_cell_cohort_chunks = std::move(cohort);
            m_world.m_cell_cohort_slots = std::move(slots);
            for (const u32 slot: m_world.m_cell_cohort_slots) {
                m_world.m_cell_slots_reserved.set(slot);
            }
        }
        PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, ensureCellBuffer_(device, true));
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, m_world.m_cell_atlas_mapped != nullptr ? std::error_code{}
                                                             : std::make_error_code(std::errc::invalid_argument));
        auto *const atlas = static_cast<u32 *>(m_world.m_cell_atlas_mapped);
        const u32 end = std::min<u32>(
            safe_narrowing(m_world.m_cell_cohort_chunks.size()), m_world.m_cell_cohort_cursor + chunk_budget);
        for (; m_world.m_cell_cohort_cursor < end; ++m_world.m_cell_cohort_cursor) {
            const u32 chunk_id = m_world.m_cell_cohort_chunks[m_world.m_cell_cohort_cursor];
            const u32 slot = m_world.m_cell_cohort_slots[m_world.m_cell_cohort_cursor];
            const auto found = m_world.m_cell_cache.find(chunk_id);
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                GridPass, found != m_world.m_cell_cache.end() and found->second.m_pending
                              ? std::error_code{}
                              : std::make_error_code(std::errc::state_not_recoverable));
            std::memcpy(
                atlas + static_cast<std::size_t>(slot) * kCellWordsPerChunk, found->second.m_words->data(),
                sizeof(u32) * kCellWordsPerChunk);
            m_atlas_uploaded_bytes += sizeof(u32) * kCellWordsPerChunk;
        }
        if (m_world.m_cell_cohort_cursor != m_world.m_cell_cohort_chunks.size()) {
            return false;
        }

        // Publish the complete mapping only after every chunk was copied.
        for (u32 index = 0u; index < m_world.m_cell_cohort_chunks.size(); ++index) {
            const u32 chunk = m_world.m_cell_cohort_chunks[index];
            const u32 slot = m_world.m_cell_cohort_slots[index];
            if (m_world.m_cell_slots[chunk]) {
                m_world.m_cell_slots_current.reset(*m_world.m_cell_slots[chunk]);
            }
            m_world.m_cell_slots[chunk] = slot;
            m_world.m_cell_slots_current.set(slot);
            m_world.m_cell_cache.find(chunk)->second.m_pending = false;
        }
        cancelCellCohort_();
        m_world.m_resident_table_stale = true;
        ++m_atlas_write_count;
        return true;
    }

    std::error_code GridPass::validateCellDraw_(const GridTilePlan &plan) const noexcept {
        for (const GridPlannedTile &tile: plan.m_tiles) {
            const auto found = m_world.m_cell_cache.find(tile.m_chunk_id);
            if (found != m_world.m_cell_cache.end() and (found->second.m_pending or m_world.m_cell_atlas == nullptr))
                [[unlikely]] {
                return std::make_error_code(std::errc::operation_in_progress);
            }
        }
        return default_value_v;
    }

    void GridPass::applyCellPayload_(GridTilePayload &payload, const u32 chunk_id) const noexcept {
        if (m_world.m_cell_cache.find(chunk_id) != m_world.m_cell_cache.end()) {
            PPR_ASSERT(m_world.m_cell_slots[chunk_id].has_value());
            payload.m_cell_word_base = *m_world.m_cell_slots[chunk_id] * kCellWordsPerChunk;
            payload.m_flags = 1u;
        } else {
            payload.m_cell_word_base = 0u;
            payload.m_flags = 0u;
        }
        payload.m_pad = 0u;
    }

    Expected<GridTilePayload> GridPass::resolveCached(const u32 chunk_id) noexcept {
        const auto found = m_world.m_tile_cache.find(chunk_id);
        if (found == m_world.m_tile_cache.end()) [[unlikely]] {
            return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
        }
        ++m_cache_hit_count;
        return found->second.m_payload;
    }

    void GridPass::notifyFrameSubmitted(const FenceCompletionValue submit_value) noexcept {
        m_last_submitted_value = submit_value;
        m_world.m_last_reader = submit_value;
        if (m_world.m_terrain_staging_encoded) {
            const u32 slot = m_world.m_terrain_staging_slot;
            if (slot < kTileRingSize) {
                m_world.m_terrain_staging_values[slot] = submit_value;
            }
            for (std::size_t index = 0u; index < m_world.m_terrain_encoded_chunks.size(); ++index) {
                const auto found = m_world.m_cell_cache.find(m_world.m_terrain_encoded_chunks[index]);
                if (found != m_world.m_cell_cache.end() and
                    found->second.m_generation == m_world.m_terrain_encoded_generations[index]) {
                    found->second.m_full_pending = false;
                }
            }
            m_world.m_terrain_encoded_chunks.clear();
            m_world.m_terrain_encoded_generations.clear();
            m_world.m_terrain_staging_encoded = false;
        }
        if (m_world.m_gpu_particles and m_world.m_gpu_particles->m_pending_pack) {
            auto &particles = *m_world.m_gpu_particles;
            particles.m_packed_owner = std::move(particles.m_pending_owner);
            particles.m_packed_epoch = particles.m_pending_epoch;
            particles.m_packed_metadata = particles.m_pending_metadata;
            particles.m_packed_terrain = particles.m_pending_terrain;
            particles.m_packed_count = particles.m_pending_count;
            particles.m_packed_metadata_owner = std::move(particles.m_pending_packed_metadata_owner);
            particles.m_pending_pack = false;
        }
        if (m_world.m_gpu_particles) {
            auto &particles = *m_world.m_gpu_particles;
            // The orientation candidate becomes accepted with this submission and
            // only this submission. A rejected encoding never reaches here, so it
            // cannot mutate the accepted history; a failure after scene A does not
            // undo the acceptance (this hook runs once, after a successful submit).
            if (particles.m_orientation_pending) {
                particles.m_orientation_accepted_role ^= 1u;
                particles.m_orientation_role_valid = true;
                particles.m_orientation_valid = true;
                particles.m_orientation_count = particles.m_pending_orientation_count;
                particles.m_orientation_metadata = std::move(particles.m_pending_orientation_metadata);
                particles.m_orientation_identity = particles.m_pending_orientation_identity;
                particles.m_orientation_world = particles.m_pending_orientation_world;
                particles.m_orientation_version = particles.m_pending_orientation_version;
                particles.m_orientation_pending = false;
                // The written role is now the complete accepted history; a retained
                // pre-growth history allocation is retired past this submission.
                auto previous = std::move(particles.m_orientation_history);
                particles.m_orientation_history = particles.m_orientation[particles.m_orientation_accepted_role];
                if (previous and previous.get() != particles.m_orientation_history.get()) {
                    m_deferred_releases.defer(submit_value, [kept = std::move(previous)]() mutable { kept.setNull(); });
                }
            }
            // A held frame draws the retained accepted history, so the draw source is
            // resolved between publications.
            particles.m_orientation_draw = particles.m_orientation_role_valid
                                               ? particles.m_orientation[particles.m_orientation_accepted_role]
                                               : particles.m_orientation_history;
        }

        m_world.m_upload_submission_pending = false;
        for (WorldResources *const world: {m_candidate_world.get(), m_retiring_world.get()}) {
            if (world != nullptr and world->m_upload_submission_pending) {
                world->m_last_reader = submit_value;
                world->m_upload_submission_pending = false;
            }
        }
        m_tile_slot_values[m_last_used_slot] = submit_value;
        if (m_world.m_gpu_particles and m_world.m_gpu_particles->m_slot_encoded) {
            // Particle preparation can precede a reference terrain rotation.
            // Fence both sets of roots, even if no particle draw was requested.
            auto &particles = *m_world.m_gpu_particles;
            m_tile_slot_values[particles.m_selected_slot] = submit_value;
            auto &census = particles.m_slots[particles.m_selected_slot].m_census;
            if (census and census->m_encoded) {
                census->m_submission = submit_value;
            }

            // The compaction encoded into this slot is now the retained one. The
            // key is committed here, never at encode time, so a definitely
            // unsubmitted attempt can never describe the retained slot.
            if (particles.m_pending_cull_valid) {
                particles.m_cull = particles.m_pending_cull;
                particles.m_cull_slot = particles.m_selected_slot;
                particles.m_cull_valid = true;
                particles.m_pending_cull_valid = false;
            }

            particles.m_slot_encoded = false;
        }

        if (m_background_ready) {
            m_background_slots[m_background_cursor].m_last_use = submit_value;
        }

        // The density targets of this frame were read by the composite in this
        // submission; only a successful submit fences them. A definitely
        // unsubmitted frame clears the flag instead.
        if (m_particle_surface_encoded) {
            m_particle_surface_slots[m_particle_surface_slot].m_last_use = submit_value;
            m_particle_surface_encoded = false;
        }

        for (auto *const pipeline: cachedPipelines_()) {
            if (*pipeline) {
                for (u32 slot = 0u; slot < kTileRingSize; ++slot) {
                    if ((**pipeline).m_slot_encoded[slot]) {
                        (**pipeline).m_slot_last_use[slot] = submit_value;
                        (**pipeline).m_slot_encoded[slot] = false;
                    }
                }
            }
        }
        for (u32 slot = 0u; slot < kCellAtlasSlots; ++slot) {
            if (m_world.m_cell_slots_current.test(slot) or m_world.m_resident_cell_slots.test(slot)) {
                m_world.m_cell_slot_values[slot] = submit_value;
            }
        }
    }

    void GridPass::reclaimCompleted_(const FenceCompletionValue completed) noexcept {
        std::ignore = m_deferred_releases.reclaim(completed);
        if (m_retiring_world and
            not m_retiring_world->m_upload_submission_pending and
            m_retiring_world->m_last_reader <= completed and
            m_deferred_releases.pendingCount() == 0u) {
            // Shader bindings own resources too. Drop completed roots before
            // releasing the retired bundle or admitting another candidate.
            // Active roots with unfinished readers remain untouched.
            bool roots_detached = true;
            for (auto *const pipeline: cachedPipelines_()) {
                if (*pipeline) {
                    for (u32 slot = 0u; slot < kTileRingSize; ++slot) {
                        auto &entry = **pipeline;
                        if (entry.m_slot_roots[slot] and
                            entry.m_slot_world_generation[slot] == m_retiring_world->m_world_generation and
                            entry.m_slot_world_job_id[slot] == m_retiring_world->m_job_id) {
                            if (not entry.m_slot_encoded[slot] and
                                slotFenceComplete(completed, entry.m_slot_last_use[slot])) {
                                entry.m_slot_frame_cursors[slot] = {};
                                entry.m_slot_roots[slot].setNull();
                                entry.m_slot_backdrop_owners[slot].clear();
                                entry.m_slot_atlases[slot] = nullptr;
                                entry.m_slot_particle_buffers[slot] = nullptr;
                                entry.m_slot_backdrop_views[slot] = nullptr;
                                entry.m_slot_stale_bindings[slot] = false;
                            } else {
                                roots_detached = false;
                            }
                        }
                    }
                }
            }

            auto &retiring = *m_retiring_world;
            ++m_retirement_steps;
            u32 remaining_blocks = 8u;

            while (remaining_blocks != 0u and not retiring.m_cell_cache.empty()) {
                // Tail erasure never shifts the surviving flat-map payloads.
                retiring.m_cell_cache.erase(std::prev(retiring.m_cell_cache.end()));
                --remaining_blocks;
                ++m_retired_chunk_blocks;
            }

            while (remaining_blocks != 0u and retiring.m_retirement_diagnostic_cursor < kGridTileCacheCapacity) {
                auto &words = retiring.m_diagnostic_words[retiring.m_retirement_diagnostic_cursor++];
                if (words.capacity() != 0u) {
                    Array<u32>{}.swap(words);
                    --remaining_blocks;
                    ++m_retired_chunk_blocks;
                }
            }

            while (remaining_blocks != 0u and retiring.m_retirement_particle_cursor < kGridTileCacheCapacity) {
                auto &chunk = retiring.m_particles[retiring.m_retirement_particle_cursor++];
                if (chunk.m_source) {
                    chunk = {};
                    --remaining_blocks;
                    ++m_retired_chunk_blocks;
                }
            }

            m_retiring_world->m_retirement_roots_detached = roots_detached;
            if (roots_detached and retiring.m_texture_inventory) {
                if (retiring.m_texture_inventory.use_count() > 1) {
                    // Another world owns this sealed inventory. Never mutate
                    // its slots, cache or pins while dropping this lease.
                    retiring.m_texture_inventory.reset();
                } else {
                    auto &inventory = *retiring.m_texture_inventory;
                    if (not inventory.m_handles.empty()) {
                        // Final-owner cleanup retains the existing paced drain.
                        PPR_VERIFY(not inventory.m_cache->release(inventory.m_handles.back()));
                        inventory.m_handles.pop_back();
                    }

                    if (not inventory.m_images.empty()) {
                        inventory.m_images.pop_back();
                    }

                    if (inventory.m_handles.empty() and inventory.m_images.empty()) {
                        retiring.m_texture_inventory.reset();
                    }
                }
            }

            if (roots_detached and
                retiring.m_cell_cache.empty() and
                retiring.m_retirement_diagnostic_cursor == kGridTileCacheCapacity and
                retiring.m_retirement_particle_cursor == kGridTileCacheCapacity and
                not retiring.m_texture_inventory) {
                // Drain the retiring world's lighting status before its owner
                // is destroyed: completed attempts are inspected here, and a
                // pending (never-completed) attempt is reported by the owner's
                // own shutdown rather than silently dropped. The world is being
                // replaced, so a numeric failure is diagnostic, never a reason
                // to keep the old world alive.
                if (retiring.m_lighting) {
                    if (const std::error_code status = retiring.m_lighting->collectCompleted(completed)) {
                        PPR_LOG_WARNING_ON_FAIL(WorldLighting, status);
                    }
                    if (const std::error_code status = retiring.m_lighting->shutdown()) {
                        PPR_LOG_WARNING_ON_FAIL(WorldLighting, status);
                    }
                    retiring.m_lighting.reset();
                }

                // Only metadata and a fixed number of GPU objects remain.
                // Admission remains blocked until these owning releases finish.
                m_retiring_world.reset();
            }
        }
    }

    std::error_code GridPass::selectSlot_(const FenceCompletionValue completed, FenceWaitHook &wait_for_fence) {
        const std::span<const FenceCompletionValue> values{m_tile_slot_values.data(), m_tile_slot_values.size()};
        const u32 slot = selectRingSlot(completed, values, m_tile_ring_cursor);
        if (not slotFenceComplete(completed, m_tile_slot_values[slot])) [[unlikely]] {
            // Backstop only: 3 slots vs at most 2 outstanding submissions
            // means the scan above always finds a complete slot unless
            // completion is artificially delayed. Never overwrite early.
            PPR_RETURN_ERROR_ON_FAIL(GridPass, wait_for_fence(m_tile_slot_values[slot]));
        }
        m_tile_ring_cursor = slot;
        m_last_used_slot = slot;
        return default_value_v;
    }

    // ------------------------------------------------------------------
    // tiling encode
    // ------------------------------------------------------------------

    // Failure contract, phase by phase. This is NOT an atomic-frame guarantee:
    //   planning all-or-nothing. planTiles validates every staged submission
    //            before any encode, so one malformed range fails the whole call.
    //   upload   all-or-nothing. ensureTilePayloads_ grows the ring before any
    //            draw is encoded.
    //   encoding fail-closed single draw: the one instanced draw either encodes
    //            whole or the frame stays empty. A caller that needs
    //            whole-frame atomicity must discard the pass.
    std::error_code GridPass::render(const DrawContext &draw_context) {
        m_surface_retained_table = false;
        m_visibility_prepared = false;
        const hal::ProfileScope scope{"App.Pass.Grid"};
        if (not m_ready) [[unlikely]] {
            return std::make_error_code(std::errc::not_connected);
        }
        // Retire replaced pipelines/roots even on frames that encode
        // nothing: deferred objects must not outlive their completion.
        reclaimCompleted_(draw_context.m_completed_fence_value);
        if (m_world.m_submitted_tiles.empty()) {
            return default_value_v;
        }

        Expected<GridTilePlan> plan = planTiles(
            m_camera_view,
            std::span<const GridTileSubmission>{m_world.m_submitted_tiles.data(), m_world.m_submitted_tiles.size()},
            m_world.m_cell_size_m);
        if (not plan.has_value()) [[unlikely]] {
            return plan.error();
        }
        if (plan->m_tiles.empty()) {
            return default_value_v;
        }
        PPR_RETURN_ERROR_ON_FAIL(GridPass, validateCellDraw_(*plan));
        const bool has_cells = std::ranges::any_of(plan->m_tiles, [this](const GridPlannedTile &tile) {
            return m_world.m_cell_cache.find(tile.m_chunk_id) != m_world.m_cell_cache.end();
        });
        PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureCellBuffer_(draw_context.m_device, has_cells));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureCellBuffer_(draw_context.m_device, false));

        // Resolve payloads: cache hits serve quiescent tiles, while a tile
        // with no cache entry yet stages cold straight from its submission so
        // the CPU-staged path still draws before its first upload.
        Array<GridTilePayload> payloads{};
        payloads.reserve(plan->m_tiles.size());
        for (const GridPlannedTile &tile: plan->m_tiles) {
            Expected<GridTilePayload> cached = resolveCached(tile.m_chunk_id);
            if (cached.has_value()) {
                applySubmissionBounds_(*cached, tile.m_tile_range);
                applyCellPayload_(*cached, tile.m_chunk_id);
                payloads.push_back(*cached);
                continue;
            }
            GridTilePayload staged_payload{};
            staged_payload.m_rect[0] = static_cast<float>(tile.m_tile_range.m_min_x);
            staged_payload.m_rect[1] = static_cast<float>(tile.m_tile_range.m_min_y);
            staged_payload.m_rect[2] = static_cast<float>(tile.m_tile_range.m_max_x);
            staged_payload.m_rect[3] = static_cast<float>(tile.m_tile_range.m_max_y);
            staged_payload.m_material = tile.m_material_id;
            applyCellPayload_(staged_payload, tile.m_chunk_id);
            payloads.push_back(staged_payload);
        }

        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, ensureTilePayloads_(
                          draw_context.m_device, safe_narrowing(payloads.size()), draw_context.m_completed_fence_value,
                          draw_context.m_wait_for_fence));

        // One rotation per submit onto a completion-selected slot: the draws
        // encoded after this point read the selected slot, whose last use
        // the fence has passed (or was waited out). The slot stays mapped
        // for its whole life, so there is no per-frame map/unmap pair. The
        // rotation is per render() submit and assumes a SINGLE
        // GridPass::render per frame (backpressured by acquireNextImage).
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, selectSlot_(draw_context.m_completed_fence_value, draw_context.m_wait_for_fence));
        void *const mapped_payloads = m_tile_payload_mapped[m_tile_ring_cursor];
        if (mapped_payloads == nullptr) [[unlikely]] {
            return make_error_code(std::errc::invalid_argument);
        }
        std::memcpy(
            mapped_payloads, payloads.data(), static_cast<std::size_t>(payloads.size()) * sizeof(GridTilePayload));
        // The reference lane shares storage with the persistent GPU table.
        m_resident_table_uploaded[m_tile_ring_cursor] = false;

        draw_context.m_pass.setRenderState({
            .viewports = {draw_context.m_viewport},
            .viewportCount = 1u,
            .scissorRects = {draw_context.m_scissor},
            .scissorRectCount = 1u,
            .vertexBuffers = {},
            .indexBuffer = {},
        });

        rhi::IBuffer *const payload_buffer = m_tile_payloads[m_tile_ring_cursor].get();
        if (payload_buffer == nullptr or payload_buffer->getDesc().elementSize != sizeof(GridTilePayload))
            [[unlikely]] {
            PPR_LOG(
                GridPass, error, "tile payload stride mismatch vs shader expectation",
                {
                    {"payload_stride", payload_buffer == nullptr ? 0u : payload_buffer->getDesc().elementSize},
                });
            return make_error_code(std::errc::invalid_argument);
        }

        Expected<GridCachedPipeline *> cached = pipelineFor_(draw_context.m_device, draw_context.m_render_pipeline_key);
        if (not cached.has_value()) [[unlikely]] {
            return cached.error();
        }
        rhi::IRenderPipeline *const pipeline = (*cached)->m_pipeline.get();
        rhi::IShaderObject *const root_object = (*cached)->m_slot_roots[m_tile_ring_cursor].get();
        rhi::ShaderCursor &frame_cursor = (*cached)->m_slot_frame_cursors[m_tile_ring_cursor];
        if (pipeline == nullptr or root_object == nullptr or not frame_cursor.isValid()) [[unlikely]] {
            return make_error_code(std::errc::invalid_argument);
        }

        // Per-slot root object: bound as-is; this frame's slot cursor was
        // resolved at creation, so only the data below is written — and only
        // into a slot no in-flight submission still reads.
        draw_context.m_pass.bindPipeline(pipeline, root_object);
        markPipelineUse_(**cached, m_tile_ring_cursor);
        rhi::ShaderCursor shader_cursor{root_object};

        u32 availability{};
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            bindSurfaceBuffers_(draw_context.m_device, shader_cursor, false, availability, &*m_cached_pipeline));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, uploadFrameConstants_(frame_cursor, availability));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, shader_cursor["g_visible_ids"].setBinding(
                          rhi::Binding(m_world.m_cell_dummy.get(), makeFullRange(m_world.m_cell_dummy.get()))));

        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, shader_cursor["g_tiles"].setBinding(rhi::Binding(payload_buffer, makeFullRange(payload_buffer))));
        rhi::IBuffer *const cell_buffer = has_cells ? m_world.m_cell_atlas.get() : m_world.m_cell_dummy.get();
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            shader_cursor["g_cell_materials"].setBinding(rhi::Binding(cell_buffer, makeFullRange(cell_buffer))));
        m_cached_pipeline->m_slot_atlases[m_tile_ring_cursor] = cell_buffer == m_world.m_cell_atlas.get() ? cell_buffer
                                                                                                          : nullptr;

        draw_context.m_pass.draw({
            .vertexCount = 6u,
            .instanceCount = safe_narrowing(payloads.size()),
            .startInstanceLocation = 0u,
        });

        return default_value_v;
    }

    // Additive MDI lane beside render(): plan -> resolve payloads (cache hit,
    // or stage cold from the submission) -> upload tile ring plus the
    // compacted args ring -> one drawIndirect over the args. The CPU-staged
    // drawInstanced path above is untouched. Empty or fully-culled input
    // encodes zero draws and returns before any m_pass call.
    //
    // Offset discipline: payloads compact in plan order from slot 0 and
    // each arg carries its tile's
    // first-payload offset as startInstanceLocation instead. Whether the
    // shader receives that offset as SV_InstanceID is backend-dependent and
    // MUST be verified by an MDI GPU readback parity test; do not infer parity
    // from the CPU-side args alone.
    std::error_code GridPass::renderIndirect(const DrawContext &draw_context) {
        m_surface_retained_table = false;
        m_visibility_prepared = false;
        if (not m_ready) [[unlikely]] {
            return std::make_error_code(std::errc::not_connected);
        }
        reclaimCompleted_(draw_context.m_completed_fence_value);
        if (m_world.m_submitted_tiles.empty()) {
            return default_value_v;
        }

        Expected<GridTilePlan> plan = planTiles(
            m_camera_view,
            std::span<const GridTileSubmission>{m_world.m_submitted_tiles.data(), m_world.m_submitted_tiles.size()},
            m_world.m_cell_size_m);
        if (not plan.has_value()) [[unlikely]] {
            return plan.error();
        }
        if (plan->m_tiles.empty()) {
            return default_value_v;
        }
        PPR_RETURN_ERROR_ON_FAIL(GridPass, validateCellDraw_(*plan));
        const bool has_cells = std::ranges::any_of(plan->m_tiles, [this](const GridPlannedTile &tile) {
            return m_world.m_cell_cache.find(tile.m_chunk_id) != m_world.m_cell_cache.end();
        });
        PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureCellBuffer_(draw_context.m_device, has_cells));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureCellBuffer_(draw_context.m_device, false));

        Expected<Array<rhi::IndirectDrawArguments>> args = compactIndirect(*plan);
        if (not args.has_value()) [[unlikely]] {
            return args.error();
        }

        // Same resolve rule as the CPU path: cache hits serve quiescent
        // tiles, while a tile with no cache entry yet stages cold straight
        // from its submission.
        Array<GridTilePayload> payloads{};
        payloads.reserve(plan->m_tiles.size());
        for (const GridPlannedTile &tile: plan->m_tiles) {
            Expected<GridTilePayload> cached = resolveCached(tile.m_chunk_id);
            if (cached.has_value()) {
                applySubmissionBounds_(*cached, tile.m_tile_range);
                applyCellPayload_(*cached, tile.m_chunk_id);
                payloads.push_back(*cached);
                continue;
            }
            GridTilePayload staged_payload{};
            staged_payload.m_rect[0] = static_cast<float>(tile.m_tile_range.m_min_x);
            staged_payload.m_rect[1] = static_cast<float>(tile.m_tile_range.m_min_y);
            staged_payload.m_rect[2] = static_cast<float>(tile.m_tile_range.m_max_x);
            staged_payload.m_rect[3] = static_cast<float>(tile.m_tile_range.m_max_y);
            staged_payload.m_material = tile.m_material_id;
            applyCellPayload_(staged_payload, tile.m_chunk_id);
            payloads.push_back(staged_payload);
        }

        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, ensureTilePayloads_(
                          draw_context.m_device, safe_narrowing(payloads.size()), draw_context.m_completed_fence_value,
                          draw_context.m_wait_for_fence));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, ensureIndirectArgs_(
                          draw_context.m_device, safe_narrowing(args->size()), draw_context.m_completed_fence_value,
                          draw_context.m_wait_for_fence));

        // One rotation per submit, shared with the payload ring and covered
        // by the single completion array: the draws encoded after this point
        // read the selected slot in BOTH rings, which no in-flight frame is
        // still reading. Both slots stay mapped for their whole life, so
        // there is no per-frame map/unmap pair.
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, selectSlot_(draw_context.m_completed_fence_value, draw_context.m_wait_for_fence));
        void *const mapped_payloads = m_tile_payload_mapped[m_tile_ring_cursor];
        void *const mapped_args = m_indirect_args_mapped[m_tile_ring_cursor];
        if (mapped_payloads == nullptr or mapped_args == nullptr) [[unlikely]] {
            return make_error_code(std::errc::invalid_argument);
        }
        std::memcpy(
            mapped_payloads, payloads.data(), static_cast<std::size_t>(payloads.size()) * sizeof(GridTilePayload));
        m_resident_table_uploaded[m_tile_ring_cursor] = false;
        std::memcpy(
            mapped_args, args->data(), static_cast<std::size_t>(args->size()) * sizeof(rhi::IndirectDrawArguments));

        draw_context.m_pass.setRenderState({
            .viewports = {draw_context.m_viewport},
            .viewportCount = 1u,
            .scissorRects = {draw_context.m_scissor},
            .scissorRectCount = 1u,
            .vertexBuffers = {},
            .indexBuffer = {},
        });

        rhi::IBuffer *const payload_buffer = m_tile_payloads[m_tile_ring_cursor].get();
        if (payload_buffer == nullptr or payload_buffer->getDesc().elementSize != sizeof(GridTilePayload))
            [[unlikely]] {
            PPR_LOG(
                GridPass, error, "tile payload stride mismatch vs shader expectation",
                {
                    {"payload_stride", payload_buffer == nullptr ? 0u : payload_buffer->getDesc().elementSize},
                });
            return make_error_code(std::errc::invalid_argument);
        }

        rhi::IBuffer *const args_buffer = m_indirect_args[m_tile_ring_cursor].get();
        if (args_buffer == nullptr or args_buffer->getDesc().elementSize != sizeof(rhi::IndirectDrawArguments))
            [[unlikely]] {
            PPR_LOG(
                GridPass, error, "indirect args stride mismatch vs drawIndirect expectation",
                {
                    {"args_stride", args_buffer == nullptr ? 0u : args_buffer->getDesc().elementSize},
                });
            return make_error_code(std::errc::invalid_argument);
        }

        Expected<GridCachedPipeline *> cached = pipelineFor_(draw_context.m_device, draw_context.m_render_pipeline_key);
        if (not cached.has_value()) [[unlikely]] {
            return cached.error();
        }
        rhi::IRenderPipeline *const pipeline = (*cached)->m_pipeline.get();
        rhi::IShaderObject *const root_object = (*cached)->m_slot_roots[m_tile_ring_cursor].get();
        rhi::ShaderCursor &frame_cursor = (*cached)->m_slot_frame_cursors[m_tile_ring_cursor];
        if (pipeline == nullptr or root_object == nullptr or not frame_cursor.isValid()) [[unlikely]] {
            return make_error_code(std::errc::invalid_argument);
        }

        // Same bindings as the CPU path: this frame's slot root rebound
        // as-is, the frame constants (per-draw bases ride the
        // args, see above), and the payload buffer.
        draw_context.m_pass.bindPipeline(pipeline, root_object);
        markPipelineUse_(**cached, m_tile_ring_cursor);
        rhi::ShaderCursor shader_cursor{root_object};

        u32 availability{};
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            bindSurfaceBuffers_(draw_context.m_device, shader_cursor, false, availability, &*m_cached_pipeline));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, uploadFrameConstants_(frame_cursor, availability));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, shader_cursor["g_visible_ids"].setBinding(
                          rhi::Binding(m_world.m_cell_dummy.get(), makeFullRange(m_world.m_cell_dummy.get()))));

        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, shader_cursor["g_tiles"].setBinding(rhi::Binding(payload_buffer, makeFullRange(payload_buffer))));
        rhi::IBuffer *const cell_buffer = has_cells ? m_world.m_cell_atlas.get() : m_world.m_cell_dummy.get();
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            shader_cursor["g_cell_materials"].setBinding(rhi::Binding(cell_buffer, makeFullRange(cell_buffer))));
        m_cached_pipeline->m_slot_atlases[m_tile_ring_cursor] = cell_buffer == m_world.m_cell_atlas.get() ? cell_buffer
                                                                                                          : nullptr;

        draw_context.m_pass.drawIndirect(safe_narrowing(args->size()), rhi::BufferOffsetPair{args_buffer});

        return default_value_v;
    }

    std::error_code GridPass::ensureTilePayloads_(
        rhi::IDevice &device, const u32 tile_count, const FenceCompletionValue completed,
        FenceWaitHook &wait_for_fence) {
        if (tile_count == 0u) [[unlikely]] {
            return std::make_error_code(std::errc::invalid_argument);
        }
        const u64 payload_bytes = static_cast<u64>(tile_count) * sizeof(GridTilePayload);
        if (m_tile_payloads[0] != nullptr and m_tile_payload_capacity >= payload_bytes) {
            return default_value_v;
        }

        // Growth or first use: the whole ring is replaced, so every
        // submission that may still read it must complete first. Waiting for
        // the youngest tracked use covers all three slots at once; the wait
        // is skipped when nothing was ever submitted, or when the frame's
        // polled completion already passes every tracked use. Growth MUST
        // wait — unfenced replacement here was the highest-severity reuse
        // hole (R6).
        {
            const std::span<const FenceCompletionValue> values{m_tile_slot_values.data(), m_tile_slot_values.size()};
            const FenceCompletionValue youngest = maxSlotValue(values);
            if (youngest != kFenceValueNone and youngest > completed) {
                ++m_growth_wait_count;
                PPR_RETURN_ERROR_ON_FAIL(GridPass, wait_for_fence(youngest));
            }
        }

        // Drop the whole ring (and unmap it, since a device is still
        // available here) before rebuilding it at the new size. The wait
        // above drained every tracked submission, so the shared completion
        // array restarts empty alongside the fresh buffers.
        releaseTilePayloads_(std::addressof(device));
        m_tile_slot_values.fill(kFenceValueNone);

        rhi::BufferDesc payload_desc{};
        payload_desc.size = payload_bytes;
        payload_desc.elementSize = sizeof(GridTilePayload);
        payload_desc.memoryType = rhi::MemoryType::Upload;
        payload_desc.usage = rhi::BufferUsage::ShaderResource;
        payload_desc.defaultState = rhi::ResourceState::ShaderResource;
        payload_desc.label = "grid tile payloads";
        for (u32 slot = 0u; slot < kTileRingSize; ++slot) {
            if (const std::error_code err = make_error_code(
                    device.createBuffer(payload_desc, nullptr, m_tile_payloads[slot].writeRef()))) [[unlikely]] {
                releaseTilePayloads_(std::addressof(device));
                return err;
            }
            if (const std::error_code err = make_error_code(device.mapBuffer(
                    m_tile_payloads[slot].get(), rhi::CpuAccessMode::Write,
                    std::addressof(m_tile_payload_mapped[slot])))) [[unlikely]] {
                releaseTilePayloads_(std::addressof(device));
                return err;
            }
        }

        m_tile_payload_capacity = payload_bytes;
        return default_value_v;
    }

    void GridPass::releaseTilePayloads_(rhi::IDevice *const device) noexcept {
        m_resident_table_uploaded.fill(false);
        for (u32 slot = 0u; slot < kTileRingSize; ++slot) {
            if (m_tile_payloads[slot] == nullptr) {
                m_tile_payload_mapped[slot] = nullptr;
                continue;
            }

            // Unmap only when a device survived: shutdown and device loss have
            // none to ask, and leaving those buffers mapped is safe because
            // SLANG_RHI_DEBUG_ENABLE_BUFFER_MAP_VALIDATION defaults to 0, so a
            // still-mapped release does not poison the debug layer.
            if (device != nullptr) {
                std::ignore = device->unmapBuffer(m_tile_payloads[slot].get());
            }
            m_tile_payloads[slot].setNull();
            m_tile_payload_mapped[slot] = nullptr;
        }
        m_tile_payload_capacity = 0u;
        m_tile_ring_cursor = 0u;
    }

    std::error_code GridPass::ensureIndirectArgs_(
        rhi::IDevice &device, const u32 arg_count, const FenceCompletionValue completed,
        FenceWaitHook &wait_for_fence) {
        if (arg_count == 0u) [[unlikely]] {
            return std::make_error_code(std::errc::invalid_argument);
        }
        const u64 args_bytes = static_cast<u64>(arg_count) * sizeof(rhi::IndirectDrawArguments);
        if (m_indirect_args[0] != nullptr and m_indirect_args_capacity >= args_bytes) {
            return default_value_v;
        }

        // Growth or first use: same whole-ring drop as the payload ring (and
        // unmap it while a device is still available here). The shared
        // completion array governs both rings, so the youngest-use wait
        // below covers the args ring together with the payload ring.
        {
            const std::span<const FenceCompletionValue> values{m_tile_slot_values.data(), m_tile_slot_values.size()};
            const FenceCompletionValue youngest = maxSlotValue(values);
            if (youngest != kFenceValueNone and youngest > completed) {
                ++m_growth_wait_count;
                PPR_RETURN_ERROR_ON_FAIL(GridPass, wait_for_fence(youngest));
            }
        }
        releaseIndirectArgs_(std::addressof(device));
        m_tile_slot_values.fill(kFenceValueNone);

        rhi::BufferDesc args_desc{};
        args_desc.size = args_bytes;
        args_desc.elementSize = sizeof(rhi::IndirectDrawArguments);
        args_desc.memoryType = rhi::MemoryType::Upload;
        args_desc.usage = rhi::BufferUsage::IndirectArgument;
        args_desc.defaultState = rhi::ResourceState::IndirectArgument;
        args_desc.label = "grid indirect args";
        for (u32 slot = 0u; slot < kTileRingSize; ++slot) {
            if (const std::error_code err = make_error_code(
                    device.createBuffer(args_desc, nullptr, m_indirect_args[slot].writeRef()))) [[unlikely]] {
                releaseIndirectArgs_(std::addressof(device));
                return err;
            }
            if (const std::error_code err = make_error_code(device.mapBuffer(
                    m_indirect_args[slot].get(), rhi::CpuAccessMode::Write,
                    std::addressof(m_indirect_args_mapped[slot])))) [[unlikely]] {
                releaseIndirectArgs_(std::addressof(device));
                return err;
            }
        }

        m_indirect_args_capacity = args_bytes;
        return default_value_v;
    }

    void GridPass::releaseIndirectArgs_(rhi::IDevice *const device) noexcept {
        for (u32 slot = 0u; slot < kTileRingSize; ++slot) {
            if (m_indirect_args[slot] == nullptr) {
                m_indirect_args_mapped[slot] = nullptr;
                continue;
            }

            // Same unmap contract as the payload ring: only when a device
            // survived (growth/replacement); shutdown and device loss release
            // still-mapped buffers as-is.
            if (device != nullptr) {
                std::ignore = device->unmapBuffer(m_indirect_args[slot].get());
            }
            m_indirect_args[slot].setNull();
            m_indirect_args_mapped[slot] = nullptr;
        }
        m_indirect_args_capacity = 0u;
    }

    Expected<GridPass::GridCachedPipeline *> GridPass::pipelineFor_(
        rhi::IDevice &device, const RenderPipelineSignature &signature) {
        if (m_shader_program == nullptr) [[unlikely]] {
            return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
        }

        // Shape validation runs BEFORE the cache is touched: an unsupported
        // signature must never drop the pipeline built for the last good one.
        // The sample count is a SampleCount by construction — all four
        // enumerators are accepted — so only the color shape is checked.
        const auto formats = signature.colorFormats();
        const bool reactive = formats.size() == 2u and
                              formats[0] == rhi::Format::RGBA16Float and
                              formats[1] == rhi::Format::R8Unorm and
                              signature.m_sample_count == SampleCount::x4 and
                              signature.m_depth_stencil_format == rhi::Format::D32Float and
                              m_spatial_msaa;
        if (formats.size() != 1u and not reactive) {
            PPR_LOG(
                GridPass, error, "unsupported render pipeline signature",
                {
                    {"color_format_count", signature.colorFormats().size()},
                    {"has_depth_stencil", signature.m_depth_stencil_format.has_value()},
                    {"sample_count", static_cast<u32>(signature.m_sample_count)},
                });
            return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, not reactive or device.hasFeature("independent-blend-enabled")
                          ? std::error_code{}
                          : std::make_error_code(std::errc::not_supported));

        if (m_spatial_msaa) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, validateSpatialContent());
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                GridPass, signature.m_sample_count == SampleCount::x4
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));
            PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, ensureSpatialPrograms_(device));
            if (reactive) {
                PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, ensureSpatialPrograms_(device, true));
            }
        }

        if (not m_render_pipeline_key.has_value() or
            static_cast<const RenderPipelineSignature &>(m_render_pipeline_key.value()) != signature or
            m_cached_spatial_msaa != m_spatial_msaa) {
            PPR_LOG(GridPass, debug, "pipeline cache cleared on signature change");
            // Deferred release, not an immediate drop: in-flight submissions
            // may still reference the old pipeline and its roots. The entry
            // retires once the fence passes the latest submission that could
            // reference it; reclaim runs at every render entry.
            if (m_cached_pipeline.has_value()) {
                GridCachedPipeline retired = std::move(*m_cached_pipeline);
                m_cached_pipeline.reset();
                const FenceCompletionValue last_use = m_last_submitted_value;
                m_deferred_releases.defer(last_use, [held = std::move(retired)]() mutable {
                    held.m_pipeline.setNull();
                    for (rhi::ComPtr<rhi::IShaderObject> &root: held.m_slot_roots) {
                        root.setNull();
                    }
                });
            }
            m_render_pipeline_key.reset();
        }

        if (m_cached_pipeline.has_value()) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, ensurePipelineRoots_(device, *m_cached_pipeline));
            return &m_cached_pipeline.value();
        }

        std::array<rhi::ColorTargetDesc, 2u> targets{};
        auto &color_target = targets[0];
        color_target.format = signature.colorFormats().front();
        color_target.enableBlend = true;
        color_target.color.srcFactor = m_spatial_msaa ? rhi::BlendFactor::One : rhi::BlendFactor::SrcAlpha;
        color_target.color.dstFactor = rhi::BlendFactor::InvSrcAlpha;
        color_target.color.op = rhi::BlendOp::Add;
        color_target.alpha.srcFactor = rhi::BlendFactor::One;
        color_target.alpha.dstFactor = rhi::BlendFactor::InvSrcAlpha;
        color_target.alpha.op = rhi::BlendOp::Add;

        if (reactive) {
            auto &mask = targets[1];
            mask.format = rhi::Format::R8Unorm;
            mask.enableBlend = true;
            mask.color = {rhi::BlendFactor::One, rhi::BlendFactor::One, rhi::BlendOp::Max};
            mask.alpha = mask.color;
            mask.writeMask = rhi::RenderTargetWriteMask::Red;
        }

        rhi::RenderPipelineDesc pipeline_desc{};
        pipeline_desc.program = reactive         ? m_reactive_shader_program.get()
                                : m_spatial_msaa ? m_spatial_shader_program.get()
                                                 : m_shader_program.get();
        pipeline_desc.inputLayout = nullptr;
        pipeline_desc.primitiveTopology = rhi::PrimitiveTopology::TriangleList;
        pipeline_desc.targets = targets.data();
        pipeline_desc.targetCount = reactive ? 2u : 1u;
        pipeline_desc.multisample.sampleCount = static_cast<u32>(signature.m_sample_count);
        pipeline_desc.depthStencil.format = signature.m_depth_stencil_format.value_or(rhi::Format::Undefined);
        pipeline_desc.depthStencil.depthTestEnable = signature.m_depth_stencil_format.has_value();
        pipeline_desc.depthStencil.depthWriteEnable = signature.m_depth_stencil_format.has_value();
        pipeline_desc.depthStencil.depthFunc = rhi::ComparisonFunc::LessEqual;
        // Tiles are flat quads on the z = 0 plane: culling is off so the winding
        // choice in the vertex entry can never hide a tile.
        pipeline_desc.rasterizer.cullMode = rhi::CullMode::None;
        pipeline_desc.label = "grid tiles pipeline";

        rhi::ComPtr<rhi::IRenderPipeline> pipeline{};
        PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, device.createRenderPipeline(pipeline_desc, pipeline.writeRef()));

        m_render_pipeline_key.emplace(signature);
        m_cached_spatial_msaa = m_spatial_msaa;
        m_cached_pipeline.emplace();
        m_cached_pipeline->m_pipeline = std::move(pipeline);
        PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, ensurePipelineRoots_(device, *m_cached_pipeline));

        return &m_cached_pipeline.value();
    }

    Expected<GridPass::GridCachedPipeline *> GridPass::translucentPipelineFor_(
        rhi::IDevice &device, const RenderPipelineSignature &signature) {
        if (m_shader_program == nullptr) [[unlikely]] {
            return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
        }

        const auto formats = signature.colorFormats();
        const bool reactive = formats.size() == 2u and
                              formats[0] == rhi::Format::RGBA16Float and
                              formats[1] == rhi::Format::R8Unorm and
                              signature.m_sample_count == SampleCount::x4 and
                              signature.m_depth_stencil_format == rhi::Format::D32Float and
                              m_spatial_msaa;
        if (formats.size() != 1u and not reactive) {
            PPR_LOG(
                GridPass, error, "unsupported translucent render pipeline signature",
                {
                    {"color_format_count", signature.colorFormats().size()},
                    {"has_depth_stencil", signature.m_depth_stencil_format.has_value()},
                    {"sample_count", static_cast<u32>(signature.m_sample_count)},
                });
            return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, not reactive or device.hasFeature("independent-blend-enabled")
                          ? std::error_code{}
                          : std::make_error_code(std::errc::not_supported));

        if (m_spatial_msaa) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, validateSpatialContent());
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                GridPass, signature.m_sample_count == SampleCount::x4
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));
            PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, ensureSpatialPrograms_(device));
            if (reactive) {
                PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, ensureSpatialPrograms_(device, true));
            }
        }

        if (not m_translucent_pipeline_key.has_value() or
            static_cast<const RenderPipelineSignature &>(m_translucent_pipeline_key.value()) != signature or
            m_cached_spatial_msaa != m_spatial_msaa) {
            PPR_LOG(GridPass, debug, "translucent pipeline cache cleared on signature change");
            if (m_translucent_pipeline.has_value()) {
                GridCachedPipeline retired = std::move(*m_translucent_pipeline);
                m_translucent_pipeline.reset();
                const FenceCompletionValue last_use = m_last_submitted_value;
                m_deferred_releases.defer(last_use, [held = std::move(retired)]() mutable {
                    held.m_pipeline.setNull();
                    for (rhi::ComPtr<rhi::IShaderObject> &root: held.m_slot_roots) {
                        root.setNull();
                    }
                });
            }
            m_translucent_pipeline_key.reset();
        }

        if (m_translucent_pipeline.has_value()) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, ensurePipelineRoots_(device, *m_translucent_pipeline));
            return &m_translucent_pipeline.value();
        }

        std::array<rhi::ColorTargetDesc, 2u> targets{};
        auto &color_target = targets[0];
        color_target.format = signature.colorFormats().front();
        color_target.enableBlend = true;
        color_target.color.srcFactor = m_spatial_msaa ? rhi::BlendFactor::One : rhi::BlendFactor::SrcAlpha;
        color_target.color.dstFactor = rhi::BlendFactor::InvSrcAlpha;
        color_target.color.op = rhi::BlendOp::Add;
        color_target.alpha.srcFactor = rhi::BlendFactor::One;
        color_target.alpha.dstFactor = rhi::BlendFactor::InvSrcAlpha;
        color_target.alpha.op = rhi::BlendOp::Add;

        if (reactive) {
            auto &mask = targets[1];
            mask.format = rhi::Format::R8Unorm;
            mask.enableBlend = true;
            mask.color = {rhi::BlendFactor::One, rhi::BlendFactor::One, rhi::BlendOp::Max};
            mask.alpha = mask.color;
            mask.writeMask = rhi::RenderTargetWriteMask::Red;
        }

        rhi::RenderPipelineDesc pipeline_desc{};
        pipeline_desc.program = reactive         ? m_reactive_shader_program.get()
                                : m_spatial_msaa ? m_spatial_shader_program.get()
                                                 : m_shader_program.get();
        pipeline_desc.inputLayout = nullptr;
        pipeline_desc.primitiveTopology = rhi::PrimitiveTopology::TriangleList;
        pipeline_desc.targets = targets.data();
        pipeline_desc.targetCount = reactive ? 2u : 1u;
        pipeline_desc.multisample.sampleCount = static_cast<u32>(signature.m_sample_count);
        pipeline_desc.depthStencil.format = signature.m_depth_stencil_format.value_or(rhi::Format::Undefined);
        // Translucent cells test the opaque pass's depth but never write it, so
        // they composite over particles without reordering the 2D depth layer.
        pipeline_desc.depthStencil.depthTestEnable = signature.m_depth_stencil_format.has_value();
        pipeline_desc.depthStencil.depthWriteEnable = false;
        pipeline_desc.depthStencil.depthFunc = rhi::ComparisonFunc::LessEqual;
        pipeline_desc.rasterizer.cullMode = rhi::CullMode::None;
        pipeline_desc.label = "grid translucent tiles pipeline";

        rhi::ComPtr<rhi::IRenderPipeline> pipeline{};
        PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, device.createRenderPipeline(pipeline_desc, pipeline.writeRef()));

        m_translucent_pipeline_key.emplace(signature);
        m_translucent_pipeline.emplace();
        m_translucent_pipeline->m_pipeline = std::move(pipeline);
        PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, ensurePipelineRoots_(device, *m_translucent_pipeline));

        return &m_translucent_pipeline.value();
    }

    std::error_code GridPass::ensurePipelineRoots_(rhi::IDevice &device, GridCachedPipeline &pipeline) {
        for (u32 slot = 0u; slot < kTileRingSize; ++slot) {
            if (pipeline.m_slot_roots[slot]) {
                continue;
            }
            rhi::ComPtr<rhi::IShaderObject> root;
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, device.createRootShaderObject(pipeline.m_pipeline->getProgram(), root.writeRef()));
            const rhi::ShaderCursor cursor{root.get()};
            const rhi::ShaderCursor field = cursor["g_grid_frame"];
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, field.isValid() ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
            rhi::ShaderCursor frame;
            PPR_RETURN_ERROR_ON_FAIL(GridPass, field.getDereferenced(frame));
            pipeline.m_slot_frame_cursors[slot] = frame;
            pipeline.m_slot_roots[slot] = std::move(root);
        }
        return {};
    }

    GridPassObservations GridPass::observations() const noexcept {
        GridPassObservations out{
            .m_draw_commands = m_draw_commands,
            .m_dispatch_commands = m_dispatch_commands,
            .m_atlas_uploaded_bytes = m_atlas_uploaded_bytes,
            .m_atlas_writes = m_atlas_write_count,
            .m_atlas_serializations = 0u,
            .m_atlas_deferrals = m_atlas_deferred_count,
            .m_growth_waits = m_growth_wait_count,
            .m_table_builds = m_resident_table_build_count,
            .m_table_uploads = m_resident_table_upload_count,
            .m_retirement_steps = m_retirement_steps,
            .m_retired_chunk_blocks = m_retired_chunk_blocks,
            .m_texture_inventory_comparisons = m_texture_inventory_comparisons,
            .m_texture_inventory_reuses = m_texture_inventory_reuses,
            .m_texture_uploads = m_texture_uploads,
            .m_texture_uploaded_bytes = m_texture_uploaded_bytes,
            .m_candidate_advances = m_candidate_advances,
            .m_retained_atlases = retainedAtlasCountForTest(),
        };

        std::array<const TerrainTextureInventory *, 3u> counted{};
        u32 counted_count = 0u;
        const auto count_textures = [&](const WorldResources &world) {
            const auto *const inventory = world.m_texture_inventory.get();
            if (inventory == nullptr or std::ranges::find(counted, inventory) != counted.end()) {
                return;
            }

            counted[counted_count++] = inventory;
            for (const auto &image: world.m_texture_inventory->m_images) {
                out.m_texture_decoded_bytes += image.m_storage.getBufferData().size();
            }

            if (world.m_texture_inventory->m_cache) {
                out.m_texture_entries += world.m_texture_inventory->m_cache->entryCount();
                out.m_texture_slots += world.m_texture_inventory->m_cache->textureUsed();
            }
        };

        count_textures(m_world);
        if (m_candidate_world) {
            count_textures(*m_candidate_world);
        }
        if (m_retiring_world) {
            count_textures(*m_retiring_world);
        }
        out.m_particle_uploads = m_particle_uploads;
        out.m_particle_uploaded_bytes = m_particle_uploaded_bytes;
        out.m_particle_description_rejections = m_particle_description_rejections;
        const auto count_particles = [&](const WorldResources &world) {
            if (world.m_gpu_particles) {
                const auto &particles = *world.m_gpu_particles;
                out.m_particle_instances += particles.m_view.m_metadata->m_count;
                if (world.m_initial_particle_epoch) {
                    out.m_particle_buffer_bytes += particles.m_view.m_numerical->getDesc().size +
                                                   particles.m_view.m_readonly->getDesc().size;
                }
                for (auto *const buffer:
                    {particles.m_packed.get(), particles.m_ranks.get(), particles.m_counts.get(),
                        particles.m_prefix.get(), particles.m_view.m_metadata->m_rows.get()}) {
                    out.m_particle_buffer_bytes += buffer != nullptr ? buffer->getDesc().size : 0u;
                }

                for (const auto &slot: particles.m_slots) {
                    out.m_particle_buffer_bytes += slot.m_ids ? slot.m_ids->getDesc().size : 0u;
                    out.m_particle_buffer_bytes += slot.m_args ? slot.m_args->getDesc().size : 0u;
                    out.m_particle_buffer_bytes += slot.m_conic ? slot.m_conic->getDesc().size : 0u;
                    if (slot.m_census) {
                        out.m_particle_buffer_bytes += slot.m_census->m_projected->getDesc().size +
                                                       slot.m_census->m_readback->getDesc().size;
                    }
                }

                // Orientation roles, the retained pre-growth history and the draw
                // source are counted once per unique allocation. The accepted
                // metadata owner is counted separately when it is not the current
                // publication's metadata.
                std::array<rhi::IBuffer *, 4u> orientation_allocations{};
                u32 orientation_count = 0u;
                const auto add_orientation = [&](rhi::IBuffer *const buffer) {
                    if (buffer == nullptr or
                        std::find(
                            orientation_allocations.begin(), orientation_allocations.begin() + orientation_count,
                            buffer) != orientation_allocations.begin() + orientation_count)
                        return;
                    orientation_allocations[orientation_count++] = buffer;
                    out.m_particle_orientation_bytes += buffer->getDesc().size;
                    out.m_particle_buffer_bytes += buffer->getDesc().size;
                };
                for (const auto &role: particles.m_orientation) {
                    add_orientation(role.get());
                }
                add_orientation(particles.m_orientation_history.get());
                add_orientation(particles.m_orientation_draw.get());
                if (particles.m_orientation_metadata and
                    particles.m_orientation_metadata != particles.m_view.m_metadata and
                    particles.m_orientation_metadata->m_rows) {
                    const u64 bytes = particles.m_orientation_metadata->m_rows->getDesc().size;
                    out.m_particle_retained_metadata_bytes += bytes;
                    out.m_particle_buffer_bytes += bytes;
                }
                // The accepted packed cohort's own metadata owner is retained
                // separately from the latest incoming view.
                if (particles.m_packed_metadata_owner and
                    particles.m_packed_metadata_owner != particles.m_view.m_metadata and
                    particles.m_packed_metadata_owner->m_rows) {
                    const u64 bytes = particles.m_packed_metadata_owner->m_rows->getDesc().size;
                    out.m_particle_retained_metadata_bytes += bytes;
                    out.m_particle_buffer_bytes += bytes;
                }

                return;
            }
        };
        count_particles(m_world);
        if (m_candidate_world) {
            count_particles(*m_candidate_world);
        }
        if (m_retiring_world) {
            count_particles(*m_retiring_world);
        }
        for (const auto &slot: m_background_slots) {
            if (slot.m_texture) {
                ++out.m_background_targets;
                out.m_background_target_bytes += static_cast<u64>(slot.m_width) * slot.m_height * 8u;
            }
        }
        if (m_particle_gas_pipeline) {
            for (auto *const buffer: m_particle_gas_pipeline->m_slot_particle_buffers) {
                out.m_particle_root_bindings += buffer != nullptr ? 1u : 0u;
            }
        }

        return out;
    }

    u32 GridPass::retainedAtlasCountForTest() const noexcept {
        std::array<const rhi::IBuffer *, 6u> atlases{};
        u32 count = 0u;
        const auto append = [&](const rhi::IBuffer *const atlas) {
            if (atlas != nullptr and
                std::find(atlases.begin(), atlases.begin() + count, atlas) == atlases.begin() + count) {
                atlases[count++] = atlas;
            }
        };
        append(m_world.m_cell_atlas.get());
        append(m_candidate_world ? m_candidate_world->m_cell_atlas.get() : nullptr);
        append(m_retiring_world ? m_retiring_world->m_cell_atlas.get() : nullptr);
        if (m_cached_pipeline) {
            for (const auto *const atlas: m_cached_pipeline->m_slot_atlases) {
                append(atlas);
            }
        }
        return count;
    }

    // ------------------------------------------------------------------
    // teardown and resource initialization
    // ------------------------------------------------------------------

    std::error_code GridPass::shutdown() {
        PPR_LOG(
            GridPass, info, "GridPass shut down",
            {
                {"staged_tiles", m_world.m_submitted_tiles.size()},
                {"cached_tiles", m_world.m_tile_cache.size()},
            });

        // Teardown order: stop submissions first (no new work), then drop the
        // cached pipeline roots (their bindings reference the payload ring),
        // then the CPU tile cache, then the pass's own program and buffers.
        // Precondition (established by the Editor): GPU completion was
        // already proven idle, so no pending frame can read what is
        // released here. Deferred releases drain unconditionally — after
        // confirmed loss the objects are dead either way. Slot values reset
        // alongside the fence epoch they named. Retain-first-error,
        // best-effort.
        std::error_code first_err{};
        PPR_RETAIN_ERROR_ON_FAIL(
            GridPass, first_err, m_world.m_lighting ? m_world.m_lighting->shutdown() : std::error_code{});
        m_world.m_lighting.reset();
        if (m_retiring_world and m_retiring_world->m_lighting) {
            // The retiring owner may still hold inspection resources; drain it
            // here as well instead of releasing its tickets implicitly.
            PPR_RETAIN_ERROR_ON_FAIL(GridPass, first_err, m_retiring_world->m_lighting->shutdown());
            m_retiring_world->m_lighting.reset();
        }
        clearOpticalResources_();
        m_world.m_particles = {};
        m_world.m_has_background = false;
        m_world.m_background_layers = {};
        m_particle_uploads = 0u;
        m_particle_uploaded_bytes = 0u;
        m_particle_pack_encodes = 0u;
        m_candidate_world.reset();
        m_retiring_world.reset();
        m_world.m_submitted_tiles.clear();
        clearCache();
        m_upload_count = 0u;
        m_cache_hit_count = 0u;
        m_atlas_write_count = 0u;
        m_world.m_cell_size_m = 1.0f;
        m_world.m_contours_enabled = false;
        m_world.m_resident_contours_enabled = false;
        m_world.m_resident_cell_size_m = 1.0f;
        m_world.m_boundary_material_id = 1u;
        m_world.m_resident_boundary_material_id = 1u;
        m_world.m_job_id = 0u;
        m_world.m_world_generation = 0u;
        m_world.m_content_fingerprint = 0u;
        m_world.m_visuals_set = false;
        m_world.m_terrain_visuals.clear();
        m_world.m_diagnostic_mode = EGridDiagnosticMode::textured;
        m_world.m_diagnostic_revision = 0u;
        m_world.m_diagnostic_palette.clear();
        m_world.m_diagnostic_words = {};
        m_world.m_diagnostic_cursor = 0u;
        m_world.m_initial_matter_valid = true;
        m_world.m_initial_matter_invalidation_pending = false;
        m_world.m_diagnostic_atlas.setNull();
        m_world.m_diagnostic_mapped = nullptr;
        m_world.m_diagnostic_colors.setNull();
        m_world.m_prepared = false;
        m_world.m_last_reader = kFenceValueNone;
        m_world.m_upload_submission_pending = false;
        m_world.m_cell_slot_values.fill(kFenceValueNone);
        m_world.m_resident_cell_slots.reset();
        m_atlas_deferred_count = 0u;
        m_atlas_uploaded_bytes = 0u;
        m_world.m_resident_table.clear();
        m_draw_commands = 0u;
        m_dispatch_commands = 0u;
        m_retirement_steps = 0u;
        m_retired_chunk_blocks = 0u;
        m_texture_inventory_comparisons = 0u;
        m_texture_inventory_reuses = 0u;
        m_texture_uploads = 0u;
        m_texture_uploaded_bytes = 0u;
        m_candidate_advances = 0u;
        m_resident_table_build_count = 0u;
        m_resident_table_upload_count = 0u;
        m_growth_wait_count = 0u;
        std::ignore = m_deferred_releases.drainAll();
        m_last_submitted_value = kFenceValueNone;
        m_tile_slot_values.fill(kFenceValueNone);
        m_last_used_slot = 0u;
        m_cached_pipeline.reset();
        m_render_pipeline_key.reset();
        m_translucent_pipeline.reset();
        m_translucent_pipeline_key.reset();
        m_world.m_terrain_palette.setNull();
        if (m_world.m_texture_inventory and m_world.m_texture_inventory->m_cache) {
            PPR_RETAIN_ERROR_ON_FAIL(GridPass, first_err, m_world.m_texture_inventory->m_cache->shutdown());
        }

        m_world.m_texture_inventory.reset();
        m_boundary_noise_view.setNull();
        m_boundary_noise.setNull();
        m_terrain_sampler.setNull();
        m_terrain_fallback_view.setNull();
        m_terrain_fallback.setNull();
        m_terrain_fallback_handle = {};
        m_terrain_sampler_handle = {};
        m_ready = false;

        m_shader_program.setNull();
        m_visibility_programs = {};
        m_visibility_slots = {};
        m_visibility_prepared = false;
        m_world.m_cell_atlas.setNull();
        m_world.m_cell_atlas_mapped = nullptr;
        m_world.m_cell_dummy.setNull();
        m_contour_points.setNull();
        m_contour_cases.setNull();
        m_chunk_slot_buffers = {};
        m_chunk_slot_mapped = {};
        m_chunk_slot_uploaded.fill(false);
        releaseIndirectArgs_(nullptr);
        releaseTilePayloads_(nullptr);
        return first_err;
    }

    std::error_code GridPass::notifyDeviceLost() noexcept {
        clearOpticalResources_();
        // Device recreation is a new orientation lineage: the GPU objects are gone,
        // so the accepted/candidate roles and their metadata owner reset now and the
        // first publication after restart re-initialises every row.
        resetParticleOrientation_();
        if (m_world.m_lighting) {
            // The device's GPU objects are gone; the owner recompiles on the
            // next successful prepare against the restarted device.
            m_world.m_lighting->notifyDeviceLost();
        }
        m_world.m_diagnostic_atlas.setNull();
        m_world.m_diagnostic_colors.setNull();
        m_world.m_diagnostic_mapped = nullptr;
        m_world.m_diagnostic_cursor = 0u;
        // Same order as shutdown, retain-first-error. CPU records (staged
        // submissions, tile cache, counters) are KEPT: resolveCached still
        // serves quiescent tiles while GPU-touching calls park. Programs
        // survive device loss, cached pipelines do not. Deferred releases
        // are discarded outright — the GPU objects are gone, so nothing is
        // in flight worth waiting for (same contract as the Renderer and the
        // pass-owned caches). Slot values reset with the fence epoch.
        std::error_code first_err{};
        m_candidate_world.reset();
        m_retiring_world.reset();
        m_world.m_submitted_tiles.clear();
        m_world.m_resident_table_stale = true;
        cancelCellCohort_();
        m_world.m_cell_slots.fill(std::nullopt);
        m_world.m_cell_slots_current.reset();
        m_world.m_resident_cell_slots.reset();
        m_world.m_cell_slot_values.fill(kFenceValueNone);
        m_world.m_cell_publication_deferred = false;
        m_world.m_last_reader = kFenceValueNone;
        m_world.m_upload_submission_pending = false;
        m_world.m_prepared = false;
        std::ignore = m_deferred_releases.drainAll();
        m_last_submitted_value = kFenceValueNone;
        m_tile_slot_values.fill(kFenceValueNone);
        m_last_used_slot = 0u;
        m_cached_pipeline.reset();
        m_render_pipeline_key.reset();
        m_translucent_pipeline.reset();
        m_translucent_pipeline_key.reset();
        m_world.m_terrain_palette.setNull();
        if (m_world.m_texture_inventory) {
            // Device removal and root release are proven; the active world is
            // now the only inventory owner. Keep CPU images for reconstruction.
            PPR_ASSERT(m_world.m_texture_inventory.use_count() == 1);
            auto &inventory = *m_world.m_texture_inventory;
            if (inventory.m_cache) {
                PPR_RETAIN_ERROR_ON_FAIL(GridPass, first_err, inventory.m_cache->shutdown());
                inventory.m_cache.reset();
            }

            inventory.m_slots.clear();
            inventory.m_handles.clear();
            inventory.m_cursor = 0u;
            inventory.m_device = nullptr;
            inventory.m_sealed = false;
            inventory.m_reuse_checked = false;
        }
        m_boundary_noise_view.setNull();
        m_boundary_noise.setNull();
        m_terrain_sampler.setNull();
        m_terrain_fallback_view.setNull();
        m_terrain_fallback.setNull();
        m_terrain_fallback_handle = {};
        m_terrain_sampler_handle = {};
        m_world.m_cell_atlas.setNull();
        m_visibility_programs = {};
        m_visibility_slots = {};
        m_visibility_prepared = false;
        m_world.m_cell_atlas_mapped = nullptr;
        m_world.m_cell_dummy.setNull();
        m_contour_points.setNull();
        m_contour_cases.setNull();
        m_chunk_slot_buffers = {};
        m_chunk_slot_mapped = {};
        m_chunk_slot_uploaded.fill(false);
        for (auto it = m_world.m_cell_cache.begin(); it != m_world.m_cell_cache.end(); ++it) {
            it->second.m_pending = true;
            // Entries with a complete packed-word row republish from CPU. A
            // partial/legacy entry has no authoritative full-domain words and
            // is legitimately requested again by its producer after recovery.
            if (it->second.m_cells.size() == kCellsPerChunk) {
                it->second.m_full_pending = true;
            }
        }
        releaseIndirectArgs_(nullptr);
        releaseTilePayloads_(nullptr);
        if (not first_err) {
            m_ready = false;
        }
        return first_err;
    }

    std::error_code GridPass::createShaderProgram_(
        IShaderService &shader_service, rhi::IDevice &device, const fs::path &content_dir) {
        shader::SharedModule grid_shader{};
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            shader_service.loadModuleFromFile(
                content_dir / TEXT("shaders") / TEXT("grid_tiles.slang"), "grid_tiles", grid_shader.writeRef()));

        auto *const layout = grid_shader->getLayout();
        slang::TypeLayoutReflection *visual{};
        if (layout != nullptr) {
            for (unsigned index = 0u; index < layout->getParameterCount(); ++index) {
                auto *const parameter = layout->getParameterByIndex(index);
                if (std::string_view{parameter->getName()} == "g_terrain_visuals") {
                    visual = parameter->getTypeLayout()->getElementTypeLayout();
                    break;
                }
            }
        }

        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, visual != nullptr and
                              visual->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM) == sizeof(GridTerrainVisual) and
                              visual->getStride(SLANG_PARAMETER_CATEGORY_UNIFORM) == sizeof(GridTerrainVisual)
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));
        for (const auto &[name, offset]: std::array<std::pair<const char *, u32>, 8>{
                 std::pair{"m_transport_model", 80u}, {"m_sigma_r_per_m", 84u}, {"m_sigma_g_per_m", 88u},
                 {"m_sigma_b_per_m", 92u}, {"m_surface_texture_index", 112u}, {"m_height_scale_m", 116u},
                 {"m_roughness_reference", 120u}, {"m_reserved_surface", 124u}}) {
            bool matched = false;
            for (unsigned index = 0u; index < visual->getFieldCount(); ++index) {
                auto *const field = visual->getFieldByIndex(index);
                if (std::string_view{field->getName()} == name) {
                    matched = field->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM) == offset;
                    break;
                }
            }

            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, matched ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        }

        shader::ComPtr<slang::IEntryPoint> vertex_ep;
        PPR_RETURN_ERROR_ON_FAIL(GridPass, grid_shader->findEntryPointByName("vertexGridMain", vertex_ep.writeRef()));

        shader::ComPtr<slang::IEntryPoint> fragment_ep;
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, grid_shader->findEntryPointByName("fragmentGridMain", fragment_ep.writeRef()));

        // One zero-based payload table. The GPU lane resolves visible IDs;
        // reference draws use their instance IDs directly.
        slang::IComponentType *entry_points[] = {vertex_ep.get(), fragment_ep.get()};

        rhi::ShaderProgramDesc program_desc{};
        program_desc.linkingStyle = rhi::LinkingStyle::SingleProgram;
        program_desc.slangGlobalScope = grid_shader.get();
        program_desc.slangEntryPoints = entry_points;
        program_desc.slangEntryPointCount = 2u;

        shader::Diagnose diagnostics;
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, device.createShaderProgram(program_desc, m_shader_program.writeRef(), diagnostics.writeRef()));

        return default_value_v;
    }

    std::error_code GridPass::createVisibilityPrograms_(
        IShaderService &service, rhi::IDevice &device, const fs::path &content_dir) {
        shader::SharedModule module{};
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            service.loadModuleFromFile(
                content_dir / TEXT("shaders") / TEXT("grid_visibility.slang"), "grid_visibility", module.writeRef()));
        std::array<VisibilityProgram, 2u> programs{};
        const std::array<const char *, 2u> names{"resetVisibility", "cullVisibility"};
        for (u32 index = 0u; index < programs.size(); ++index) {
            shader::ComPtr<slang::IEntryPoint> entry;
            PPR_RETURN_ERROR_ON_FAIL(GridPass, module->findEntryPointByName(names[index], entry.writeRef()));
            slang::IComponentType *entries[]{entry.get()};
            rhi::ShaderProgramDesc desc{};
            desc.linkingStyle = rhi::LinkingStyle::SingleProgram;
            desc.slangGlobalScope = module.get();
            desc.slangEntryPoints = entries;
            desc.slangEntryPointCount = 1u;
            shader::Diagnose diagnostics;
            VisibilityProgram &program = programs[index];
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, device.createShaderProgram(desc, program.m_program.writeRef(), diagnostics.writeRef()));
            rhi::ComputePipelineDesc pipeline{};
            pipeline.program = program.m_program.get();
            PPR_RETURN_ERROR_ON_FAIL(GridPass, device.createComputePipeline(pipeline, program.m_pipeline.writeRef()));
            for (auto &root: program.m_roots) {
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, device.createRootShaderObject(program.m_program.get(), root.writeRef()));
            }
        }
        m_visibility_programs = std::move(programs);
        return {};
    }

    std::error_code GridPass::ensureVisibilityBuffers_(rhi::IDevice &device) {
        if (m_visibility_slots[0].m_ids) {
            return {};
        }
        std::array<VisibilitySlot, kTileRingSize> slots{};
        for (VisibilitySlot &slot: slots) {
            rhi::BufferDesc ids{};
            ids.size = kGridTileCacheCapacity * sizeof(u32);
            ids.elementSize = sizeof(u32);
            ids.memoryType = rhi::MemoryType::DeviceLocal;
            ids.usage = static_cast<rhi::BufferUsage>(
                static_cast<u32>(rhi::BufferUsage::UnorderedAccess) |
                static_cast<u32>(rhi::BufferUsage::ShaderResource) |
                static_cast<u32>(rhi::BufferUsage::CopySource));
            ids.defaultState = rhi::ResourceState::UnorderedAccess;
            ids.label = "grid GPU visible IDs";
            PPR_RETURN_ERROR_ON_FAIL(GridPass, device.createBuffer(ids, nullptr, slot.m_ids.writeRef()));
            rhi::BufferDesc args = ids;
            args.size = sizeof(rhi::IndirectDrawArguments);
            args.elementSize = sizeof(rhi::IndirectDrawArguments);
            args.usage = static_cast<rhi::BufferUsage>(
                static_cast<u32>(rhi::BufferUsage::UnorderedAccess) |
                static_cast<u32>(rhi::BufferUsage::IndirectArgument) |
                static_cast<u32>(rhi::BufferUsage::CopySource));
            args.label = "grid GPU draw arguments";
            PPR_RETURN_ERROR_ON_FAIL(GridPass, device.createBuffer(args, nullptr, slot.m_args.writeRef()));
        }
        m_visibility_slots = std::move(slots);
        return {};
    }

    std::error_code GridPass::ensureLightingFallback_(rhi::IDevice &device) {
        if (m_lighting_fallback_ac) {
            return {};
        }

        // Zero-valued resolved-cell, display and committed-grid fallback. The shader
        // never reads it while m_has_resolved_cells is clear; it keeps every
        // static binding valid for worlds whose lighting owner has not published
        // an attempt yet. The resolved cells, winner grid and Q16 fill share
        // the u32 buffer; the display descriptors retain their own formats.
        rhi::BufferDesc buffer{};
        buffer.size = sizeof(u32) * 16u;
        buffer.elementSize = sizeof(u32);
        buffer.memoryType = rhi::MemoryType::Upload;
        buffer.usage = rhi::BufferUsage::ShaderResource;
        buffer.defaultState = rhi::ResourceState::ShaderResource;
        buffer.label = "grid lighting binding fallback";
        const std::array<u32, 16u> zeros{};
        if (not m_lighting_fallback) {
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, device.createBuffer(buffer, zeros.data(), m_lighting_fallback.writeRef()));
        }

        if (not m_lighting_fallback_dc) {
            rhi::TextureDesc dc = lighting::displayCHTextureDesc(1u);
            dc.usage = rhi::TextureUsage::ShaderResource;
            dc.label = "grid display DC binding fallback";
            constexpr lighting::DisplayCHTexel zero_dc{};
            const rhi::SubresourceData data{
                .data = &zero_dc, .rowPitch = sizeof(zero_dc), .slicePitch = sizeof(zero_dc)};
            PPR_RETURN_ERROR_ON_FAIL(GridPass, device.createTexture(dc, &data, m_lighting_fallback_dc.writeRef()));
        }

        buffer.size = sizeof(lighting::PackedDisplayCHAC);
        buffer.elementSize = sizeof(lighting::PackedDisplayCHAC);
        buffer.label = "grid display AC binding fallback";
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, device.createBuffer(buffer, zeros.data(), m_lighting_fallback_ac.writeRef()));
        return {};
    }

    // Diagnostic-only zero medium for roots that declare g_hrc_medium before any
    // lighting publication exists. The field is absent in production mode 0, so
    // this allocation never happens there.
    std::error_code GridPass::ensureProbeMediumFallback_(rhi::IDevice &device) {
        if (m_probe_medium_fallback) {
            return {};
        }

        constexpr u64 kMediumStride = 16u;
        const auto bytes = static_cast<std::size_t>(WorldLightingPass::kCellCount) * kMediumStride;
        std::vector<std::byte> zeros(bytes, std::byte{0u});
        rhi::BufferDesc buffer{};
        buffer.size = bytes;
        buffer.elementSize = kMediumStride;
        buffer.memoryType = rhi::MemoryType::Upload;
        buffer.usage = rhi::BufferUsage::ShaderResource;
        buffer.defaultState = rhi::ResourceState::ShaderResource;
        buffer.label = "probe visibility medium fallback";
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, device.createBuffer(buffer, zeros.data(), m_probe_medium_fallback.writeRef()));
        return {};
    }

    std::error_code GridPass::ensureSurfaceBuffers_(rhi::IDevice &device) {
        PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureLightingFallback_(device));
        if (m_contour_cases) {
            return {};
        }
        static_assert(sizeof(math::ContourPoint) == 8u);
        static_assert(sizeof(math::ContourTriangle) == 16u);
        static_assert(sizeof(math::ContourCase) == 72u);
        static_assert(PPR_OFFSETOF(math::ContourCase, m_segments) == 8u);
        static_assert(PPR_OFFSETOF(math::ContourCase, m_triangles) == 24u);
        rhi::ComPtr<rhi::IBuffer> points;
        rhi::ComPtr<rhi::IBuffer> cases;
        std::array<rhi::ComPtr<rhi::IBuffer>, kTileRingSize> maps{};
        std::array<void *, kTileRingSize> mapped{};
        rhi::BufferDesc desc{};
        desc.memoryType = rhi::MemoryType::Upload;
        desc.usage = rhi::BufferUsage::ShaderResource;
        desc.defaultState = rhi::ResourceState::ShaderResource;
        desc.elementSize = sizeof(math::ContourPoint);
        desc.size = math::contourPoints().size_bytes();
        desc.label = "grid shared contour points";
        PPR_RETURN_ERROR_ON_FAIL(GridPass, device.createBuffer(desc, math::contourPoints().data(), points.writeRef()));
        desc.elementSize = sizeof(math::ContourCase);
        desc.size = math::contourCases().size_bytes();
        desc.label = "grid shared contour cases";
        PPR_RETURN_ERROR_ON_FAIL(GridPass, device.createBuffer(desc, math::contourCases().data(), cases.writeRef()));
        desc.elementSize = sizeof(u32);
        desc.size = sizeof(u32) * kGridTileCacheCapacity;
        desc.label = "grid logical chunk slots";
        for (u32 slot = 0u; slot < kTileRingSize; ++slot) {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, device.createBuffer(desc, nullptr, maps[slot].writeRef()));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, device.mapBuffer(maps[slot], rhi::CpuAccessMode::Write, &mapped[slot]));
        }
        m_contour_points = std::move(points);
        m_contour_cases = std::move(cases);
        m_chunk_slot_buffers = std::move(maps);
        m_chunk_slot_mapped = mapped;

        return {};
    }

    std::error_code GridPass::ensureTerrainSampler_(rhi::IDevice &device) {
        if (m_terrain_sampler != nullptr) {
            return {};
        }
        constexpr u32 white = 0xffffffffu;
        const rhi::SubresourceData initial{.data = &white, .rowPitch = 4u, .slicePitch = 4u};
        rhi::TextureDesc desc{};
        desc.type = rhi::TextureType::Texture2D;
        desc.size = {.width = 1u, .height = 1u, .depth = 1u};
        desc.arrayLength = 1u;
        desc.mipCount = 1u;
        desc.format = rhi::Format::RGBA8Unorm;
        desc.memoryType = rhi::MemoryType::DeviceLocal;
        desc.usage = rhi::TextureUsage::ShaderResource;
        desc.defaultState = rhi::ResourceState::ShaderResource;
        desc.label = "terrain fallback white";
        rhi::ComPtr<rhi::ITexture> texture;
        rhi::ComPtr<rhi::ITextureView> view;
        rhi::ComPtr<rhi::ISampler> sampler;
        rhi::DescriptorHandle fallback_handle{}, sampler_handle{};
        PPR_RETURN_ERROR_ON_FAIL(GridPass, device.createTexture(desc, &initial, texture.writeRef()));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, texture->getDefaultView(view.writeRef()));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, view->getDescriptorHandle(rhi::DescriptorHandleAccess::Read, &fallback_handle));
        rhi::SamplerDesc sampler_desc{};
        sampler_desc.minFilter = rhi::TextureFilteringMode::Linear;
        sampler_desc.magFilter = rhi::TextureFilteringMode::Linear;
        sampler_desc.mipFilter = rhi::TextureFilteringMode::Linear;
        sampler_desc.addressU = rhi::TextureAddressingMode::Wrap;
        sampler_desc.addressV = rhi::TextureAddressingMode::Wrap;
        sampler_desc.addressW = rhi::TextureAddressingMode::Wrap;
        sampler_desc.maxAnisotropy = 1u;
        PPR_RETURN_ERROR_ON_FAIL(GridPass, device.createSampler(sampler_desc, sampler.writeRef()));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, sampler->getDescriptorHandle(&sampler_handle));
        // Shared linear noise, with a complete mip chain. Global shader UVs and
        // wrapped sampling make this independent of chunk residency and camera.
        std::array<u32, 5461u> noise{};
        std::array<rhi::SubresourceData, 7u> levels{};
        u32 state = 0x9e3779b9u;
        for (u32 index = 0u; index < 4096u; ++index) {
            state ^= state << 13u;
            state ^= state >> 17u;
            state ^= state << 5u;
            noise[index] = (state & 0x0000ffffu) | 0xff800000u;
        }
        u32 offset = 0u;
        u32 previous = 0u;
        for (u32 mip = 0u, size = 64u; mip < 7u; ++mip, size /= 2u) {
            if (mip != 0u) {
                for (u32 y = 0u; y < size; ++y) {
                    for (u32 x = 0u; x < size; ++x) {
                        const u32 start = previous + (2u * y) * (2u * size) + 2u * x;
                        u32 value = 0xff800000u;
                        for (u32 channel = 0u; channel < 2u; ++channel) {
                            const u32 shift = channel * 8u;
                            const u32 sum = ((noise[start] >> shift) & 255u) +
                                            ((noise[start + 1u] >> shift) & 255u) +
                                            ((noise[start + 2u * size] >> shift) & 255u) +
                                            ((noise[start + 2u * size + 1u] >> shift) & 255u);
                            value |= ((sum + 2u) / 4u) << shift;
                        }
                        noise[offset + y * size + x] = value;
                    }
                }
            }
            levels[mip] = {.data = noise.data() + offset, .rowPitch = size * 4u, .slicePitch = size * size * 4u};
            previous = offset;
            offset += size * size;
        }
        desc.size = {.width = 64u, .height = 64u, .depth = 1u};
        desc.mipCount = 7u;
        desc.label = "terrain boundary noise";
        rhi::ComPtr<rhi::ITexture> boundary_noise;
        rhi::ComPtr<rhi::ITextureView> boundary_view;
        PPR_RETURN_ERROR_ON_FAIL(GridPass, device.createTexture(desc, levels.data(), boundary_noise.writeRef()));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, boundary_noise->getDefaultView(boundary_view.writeRef()));
        m_boundary_noise = std::move(boundary_noise);
        m_boundary_noise_view = std::move(boundary_view);
        m_terrain_fallback = std::move(texture);
        m_terrain_fallback_view = std::move(view);
        m_terrain_sampler = std::move(sampler);
        m_terrain_fallback_handle = fallback_handle;
        m_terrain_sampler_handle = sampler_handle;
        return {};
    }

    Expected<bool> GridPass::prepareTerrainVisuals_(rhi::IDevice &device, const u32 image_budget) {
        if (m_world.m_terrain_palette != nullptr) {
            return true;
        }

        m_world.m_upload_submission_pending = true;
        PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, ensureTerrainSampler_(device));

        if (not m_world.m_texture_inventory) {
            m_world.m_texture_inventory = std::make_shared<TerrainTextureInventory>();
        }

        auto &inventory = *m_world.m_texture_inventory;
        if (not inventory.m_cache) {
            auto cache = std::make_unique<BindlessTextureCache>();
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                GridPass,
                cache->initialize(device, safe_narrowing(inventory.m_images.size() + 1u), m_terrain_fallback_handle));

            inventory.m_slots.resize(inventory.m_images.size());
            inventory.m_handles.reserve(inventory.m_images.size());
            inventory.m_cache = std::move(cache);
            inventory.m_device = &device;
            inventory.m_reuse_checked = true;
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass,
            inventory.m_device == &device ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

        if (not inventory.m_sealed) {
            PPR_ASSERT(m_world.m_texture_inventory.use_count() == 1);
            const u32 image_count = safe_narrowing(inventory.m_images.size());
            const u32 end = inventory.m_cursor + std::min(image_budget, image_count - inventory.m_cursor);
            for (; inventory.m_cursor < end; ++inventory.m_cursor) {
                const auto &image = inventory.m_images[inventory.m_cursor];
                const u64 entries = inventory.m_cache->entryCount();
                const auto texture = inventory.m_cache->upload(image);
                PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, texture);

                inventory.m_handles.push_back(*texture);
                if (inventory.m_cache->entryCount() != entries) {
                    ++m_texture_uploads;
                    m_texture_uploaded_bytes += image.m_storage.getBufferData().size();
                }

                const auto slot = inventory.m_cache->residentIndex(*texture);
                PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, slot);

                inventory.m_slots[inventory.m_cursor] = slot->m_value;
            }

            if (inventory.m_cursor != inventory.m_images.size()) {
                return false;
            }

            inventory.m_sealed = true;
        }

        // One immutable dense lookup per world. Ordinary SRV indexing is
        // separate from the nonuniform descriptor lookup in the fragment shader.
        // Visible and source palettes are derived from the same computed mean in
        // this one admitted publication pass.
        const u32 palette_size = materialPaletteSize(not m_world.m_terrain_visuals.empty());
        Array<GridTerrainVisual> palette(palette_size);
        Array<lighting::SourceMaterial> source_materials(palette_size, lighting::SourceMaterial{});
        for (GridTerrainVisual visual: m_world.m_terrain_visuals) {
            // Shipped chains end at one texel. Truncated admitted chains use the
            // coarsest level's average. This filtered, quantized estimate keeps
            // coarse LODs constant without a per-fragment mean texture read.
            const auto mean = visual.m_texture_index == 0xffffffffu
                                  ? Expected<std::array<float, 3u>>{std::array{1.0f, 1.0f, 1.0f}}
                                  : gridFilteredAlbedoMean(
                                        m_world.m_texture_inventory->m_images[visual.m_texture_index]);
            PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, mean);
            std::ranges::copy(*mean, visual.m_filtered_mean_rgb);
            const auto source = gridSourceMaterial(
                visual,
                float3{visual.m_filtered_mean_rgb[0], visual.m_filtered_mean_rgb[1], visual.m_filtered_mean_rgb[2]});
            PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, source);
            source_materials[visual.m_material_id] = *source;

            visual.m_texture_index = visual.m_texture_index == 0xffffffffu
                                         ? 0u
                                         : m_world.m_texture_inventory->m_slots[visual.m_texture_index];
            if (visual.m_normal_texture_index != 0xffffffffu) {
                visual.m_normal_texture_index = m_world.m_texture_inventory->m_slots[visual.m_normal_texture_index];
            }

            if (visual.m_surface_texture_index != 0xffffffffu) {
                const u32 index = visual.m_surface_texture_index;
                const auto surface_mean = gridFilteredAlbedoMean(m_world.m_texture_inventory->m_images[index]);
                PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, surface_mean);

                visual.m_roughness_reference = (*surface_mean)[1u];
                visual.m_surface_texture_index = m_world.m_texture_inventory->m_slots[index];
            }

            palette[visual.m_material_id] = visual;
        }

        rhi::BufferDesc source_desc{};
        source_desc.size = source_materials.size() * sizeof(lighting::SourceMaterial);
        source_desc.elementSize = sizeof(lighting::SourceMaterial);
        source_desc.memoryType = rhi::MemoryType::Upload;
        source_desc.usage = rhi::BufferUsage::ShaderResource;
        source_desc.defaultState = rhi::ResourceState::ShaderResource;
        source_desc.label = "terrain source-material palette";
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, source_desc.size <= device.getInfo().limits.maxBufferSize
                          ? std::error_code{}
                          : std::make_error_code(std::errc::no_buffer_space));
        rhi::ComPtr<rhi::IBuffer> source_buffer;
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, device.createBuffer(source_desc, source_materials.data(), source_buffer.writeRef()));

        rhi::BufferDesc desc{};
        desc.size = palette.size() * sizeof(GridTerrainVisual);
        desc.elementSize = sizeof(GridTerrainVisual);
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, desc.size <= device.getInfo().limits.maxBufferSize
                          ? std::error_code{}
                          : std::make_error_code(std::errc::no_buffer_space));

        desc.memoryType = rhi::MemoryType::Upload;
        desc.usage = rhi::BufferUsage::ShaderResource;
        desc.defaultState = rhi::ResourceState::ShaderResource;
        desc.label = "terrain material palette";
        rhi::ComPtr<rhi::IBuffer> visual_buffer;
        PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, device.createBuffer(desc, palette.data(), visual_buffer.writeRef()));
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, visual_buffer->getDesc().size == desc.size and
                              visual_buffer->getDesc().elementSize == sizeof(GridTerrainVisual)
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));

        m_world.m_source_materials = std::move(source_buffer);
        m_world.m_terrain_palette = std::move(visual_buffer);
        return true;
    }

    Expected<lighting::WorldLightingInputs> GridPass::lightingInputs() const {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, lightingInputsAvailable() ? std::error_code{} : std::make_error_code(std::errc::not_connected));

        lighting::WorldLightingInputs result{};
        // A hold (or a superseded publication) must not become a lighting
        // failure. A not-current view is withdrawn before this boundary so the
        // projection runs with no particle candidates and never reads a
        // superseded epoch; the alternative is the old
        // `resource_unavailable_try_again` that stopped the loop (D10/D12).
        const bool particles_current = m_world.m_gpu_particles and m_world.m_gpu_particles->m_view.current();
        result.m_particles = particles_current ? m_world.m_gpu_particles->m_view : GridParticleGpuView{};
        result.m_identity = activeParticlePresentation().value_or(GridParticlePresentationIdentity{});
        result.m_terrain = m_world.m_terrain_cells;
        result.m_visible_materials = m_world.m_terrain_palette;
        result.m_source_materials = m_world.m_source_materials;
        result.m_thermal_lut = m_thermal_lut;
        result.m_material_count = materialPaletteSize(not m_world.m_terrain_visuals.empty());
        return result;
    }

    // ------------------------------------------------------------------
    // world-lighting owner
    // ------------------------------------------------------------------

    std::error_code GridPass::prepareWorldLighting(const PreRenderContext &context, const WorldLightingFrame &frame) {
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, m_ready and m_shader_service.isValid() and not m_content_dir.empty()
                          ? std::error_code{}
                          : std::make_error_code(std::errc::not_connected));

        const auto inputs = lightingInputs();
        PPR_RETURN_ERROR_ON_FAIL(GridPass, inputs.has_value() ? std::error_code{} : inputs.error());

        if (not m_world.m_lighting) {
            m_world.m_lighting = std::make_unique<WorldLightingPass>();
        }

        PPR_RETURN_ERROR_ON_FAIL(GridPass, m_world.m_lighting->initialize(*m_shader_service, m_content_dir));

        // A held particle publication must hold the lighting publication too. The
        // projection would otherwise be re-run from a superseded view with zero
        // particle candidates, alternating the source, fill, best_row/ownership
        // and CH between zero and full every other frame (the Lighting Lab source
        // diagnostic flickers). Serving the last accepted attempt keeps transport
        // stable and reads no solver row: every output is renderer-owned and was
        // accepted earlier. Transport resumes on the next current publication.
        if (m_world.m_gpu_particles and
            not retainedGpuParticleCurrent_() and
            m_world.m_lighting->holdAcceptedAttempt()) {
            return {};
        }

        PPR_RETURN_ERROR_ON_FAIL(GridPass, m_world.m_lighting->prepare(context, *inputs, frame));
        return {};
    }

    std::optional<WorldLightingPass::HrcGpuTiming> GridPass::lastWorldLightingHrcGpuTiming() const noexcept {
        return m_world.m_lighting ? m_world.m_lighting->lastHrcGpuTiming() : std::nullopt;
    }

    std::error_code GridPass::finalizeWorldLighting(const PreRenderContext &context) {
        if (not m_world.m_lighting) {
            return {};
        }

        PPR_RETURN_ERROR_ON_FAIL(GridPass, m_world.m_lighting->finalize(context));
        return {};
    }

    std::error_code GridPass::bindWorldLighting(rhi::ShaderCursor &cursor) const {
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, m_world.m_lighting ? std::error_code{} : std::make_error_code(std::errc::not_connected));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, m_world.m_lighting->bind(cursor));
        return {};
    }

    bool GridPass::inspectionAvailable() const noexcept {
        return m_world.m_lighting and
               m_world.m_lighting->inspectionAvailable() and
               m_world.m_world_edge == WorldLightingPass::kWorldEdge;
    }

    std::error_code GridPass::renderWorldLightingInspection(
        const DrawContext &context, const CameraSnapshot &camera, const LightingInspectionSettings &settings) {
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, m_world.m_lighting and inspectionAvailable() ? std::error_code{}
                                                                   : std::make_error_code(std::errc::not_connected));
        // The overlay indexes native cells; the world's authored metric is the
        // only source of the reciprocal. It is converted here and nowhere else.
        return m_world.m_lighting->renderInspection(context, camera, settings, 1.0f / m_world.m_cell_size_m);
    }

    std::error_code GridPass::setLightingBuffersForTest(
        rhi::ComPtr<rhi::IBuffer> resolved, rhi::ComPtr<rhi::ITexture> dc, rhi::ComPtr<rhi::IBuffer> ac) {
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, resolved and
                              dc and
                              ac and
                              resolved->getDesc().elementSize == sizeof(u32) and
                              resolved->getDesc().size >= WorldLightingPass::kResolvedCellBytes and
                              dc->getDesc().format == rhi::Format::RGBA16Float and
                              dc->getDesc().size.width >= WorldLightingPass::kFineCHEdge and
                              dc->getDesc().size.height >= WorldLightingPass::kFineCHEdge and
                              ac->getDesc().elementSize == sizeof(lighting::PackedDisplayCHAC) and
                              ac->getDesc().size >= lighting::kDisplayCHAcBytes
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));
        m_test_resolved = std::move(resolved);
        m_test_fine_ch_dc = std::move(dc);
        m_test_fine_ch = std::move(ac);
        return {};
    }

    std::error_code GridPass::setParticleOwnershipForTest(rhi::ComPtr<rhi::IBuffer> best_row) {
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, best_row and
                              best_row->getDesc().elementSize == sizeof(u32) and
                              best_row->getDesc().size >= WorldLightingPass::kResolvedCellBytes
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));
        m_test_best_row = std::move(best_row);
        return {};
    }

    std::error_code GridPass::bindTerrainLightingForTest(
        rhi::IDevice &device, rhi::ShaderCursor &cursor, u32 &availability) {
        // The draw path always runs ensureSurfaceBuffers_ first; the fixture seam
        // must own the same fallback lifetime before the no-ownership branches.
        PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureLightingFallback_(device));
        return bindTerrainLighting_(cursor, availability);
    }

    void GridPass::notifyWorldLightingSubmitted(const FenceCompletionValue value) noexcept {
        if (m_world.m_lighting) {
            m_world.m_lighting->notifySubmitted(value);
        }
    }

    void GridPass::notifyWorldLightingReadSubmitted(const FenceCompletionValue value) noexcept {
        if (m_world.m_lighting) {
            m_world.m_lighting->notifyReadSubmitted(value);
            // A confirmed inspection draw reads the world's lighting storage, so
            // retirement must wait for that C submission too, not only the slot
            // reader fence.
            if (value != kFenceValueNone) {
                m_world.m_last_reader = std::max(m_world.m_last_reader, value);
            }
        }
    }

    void GridPass::discardWorldLightingUnsubmitted() noexcept {
        if (m_world.m_lighting) {
            m_world.m_lighting->discardUnsubmitted();
        }
    }

    void GridPass::discardUnsubmittedParticles() noexcept {
        settleParticleAttempt_();
    }

    std::error_code GridPass::collectWorldLightingCompleted(const FenceCompletionValue completed) {
        if (not m_world.m_lighting) {
            return {};
        }

        PPR_RETURN_ERROR_ON_FAIL(GridPass, m_world.m_lighting->collectCompleted(completed));
        return {};
    }

    std::error_code GridPass::bindMaterialBuffers_(
        rhi::IDevice &device, rhi::ShaderCursor &cursor, const bool retained_table, u32 &availability) {
        availability = 0u;
        PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureSurfaceBuffers_(device));
        const auto visuals = prepareTerrainVisuals_(device, 0u);
        PPR_RETURN_ERROR_ON_FAIL(GridPass, visuals);
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, *visuals ? std::error_code{} : std::make_error_code(std::errc::operation_in_progress));

        rhi::IBuffer *const indices = m_world.m_diagnostic_atlas ? m_world.m_diagnostic_atlas.get()
                                                                 : m_world.m_cell_dummy.get();
        rhi::IBuffer *const colors = m_world.m_diagnostic_colors ? m_world.m_diagnostic_colors.get()
                                                                 : m_world.m_terrain_palette.get();
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, cursor["g_diagnostic_indices"].setBinding(rhi::Binding(indices, makeFullRange(indices))));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, cursor["g_diagnostic_colors"].setBinding(rhi::Binding(colors, makeFullRange(colors))));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, cursor["g_terrain_visuals"].setBinding(
                          rhi::Binding(m_world.m_terrain_palette, makeFullRange(m_world.m_terrain_palette))));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_brdf_lut"].setBinding(rhi::Binding(m_brdf_lut_view)));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_brdf_sampler"].setBinding(rhi::Binding(m_brdf_sampler)));

        if (m_world.m_lighting and m_world.m_lighting->hasPublishedCells()) {
            // The world-lighting owner is the single supplier of resolved cells,
            // fine CH, source palette and thermal table.
            PPR_RETURN_ERROR_ON_FAIL(GridPass, bindWorldLighting(cursor));
        } else {
            if (m_test_resolved and m_test_fine_ch) {
                auto *const resolved = m_test_resolved.get();
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, cursor["g_resolved_cells"].setBinding(rhi::Binding(resolved, makeFullRange(resolved))));
                PPR_RETURN_ERROR_ON_FAIL(GridPass, lighting::bindDisplayCH(cursor, m_test_fine_ch_dc, m_test_fine_ch));
            } else {
                PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureLightingFallback_(device));
                auto *const fallback = m_lighting_fallback.get();
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, cursor["g_resolved_cells"].setBinding(rhi::Binding(fallback, makeFullRange(fallback))));
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, lighting::bindDisplayCH(cursor, m_lighting_fallback_dc, m_lighting_fallback_ac));
            }

            // GridPass's admitted world owns the fallback source/thermal pair.
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, cursor["g_source_materials"].setBinding(
                              rhi::Binding(m_world.m_source_materials, makeFullRange(m_world.m_source_materials))));
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass,
                cursor["g_thermal_lut"].setBinding(rhi::Binding(m_thermal_lut, makeFullRange(m_thermal_lut))));
        }

        // Base retirement (plan §3): one authority derives the frame's ownership
        // bit and performs the g_best_row binding, so the bit can never
        // authorize a read of a fallback grid. A stale attempt therefore keeps
        // the base and clears the bit instead of reading last attempt's winners.
        PPR_RETURN_ERROR_ON_FAIL(GridPass, bindTerrainLighting_(cursor, availability));

        rhi::IBuffer *const descriptors = m_world.m_texture_inventory->m_cache->descriptorBuffer();
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, cursor["g_textures"].setBinding(rhi::Binding(descriptors, makeFullRange(descriptors))));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_sampler"].setDescriptorHandle(m_terrain_sampler_handle));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_boundary_noise"].setBinding(rhi::Binding(m_boundary_noise_view)));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            cursor["g_backdrop"].setBinding(
                rhi::Binding(
                    m_background_ready ? m_background_slots[m_background_cursor].m_view : m_terrain_fallback_view)));

        prepareChunkSlotMap_(retained_table);
        rhi::IBuffer *const map = m_chunk_slot_buffers[m_tile_ring_cursor].get();
        PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_chunk_slots"].setBinding(rhi::Binding(map, makeFullRange(map))));

        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            cursor["g_contour_points"].setBinding(rhi::Binding(m_contour_points, makeFullRange(m_contour_points))));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            cursor["g_contour_cases"].setBinding(rhi::Binding(m_contour_cases, makeFullRange(m_contour_cases))));

        // Published per-cell medium for the staged terrain visibility diagnostic.
        // The production terrain reader is always untraced and does not declare
        // the field, so this block binds nothing there. Diagnostic mode 5+ traces
        // the terrain and follows this attempt's transport in the same submission;
        // a module without the field binds and allocates nothing.
        constexpr bool kProbeVisibilityEnabled = true;
        const rhi::ShaderCursor medium = cursor["g_hrc_medium"];
        if (kProbeVisibilityEnabled and medium.isValid()) {
            std::error_code medium_error = m_world.m_lighting ? m_world.m_lighting->bindPublishedMedium(cursor)
                                                              : std::make_error_code(std::errc::state_not_recoverable);
            if (medium_error) {
                // No published attempt yet (or no lighting owner): a zero medium
                // keeps the root valid and yields vacuum until publication.
                PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureProbeMediumFallback_(device));
                rhi::IBuffer *const buffer = m_probe_medium_fallback.get();
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass,
                    buffer != nullptr ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));
                PPR_RETURN_ERROR_ON_FAIL(GridPass, medium.setBinding(rhi::Binding(buffer, makeFullRange(buffer))));
            }
        }
        return {};
    }

    std::error_code GridPass::bindOwnershipFallback_(rhi::ShaderCursor &cursor) const {
        // Roots that do not declare the committed ownership grids (material and
        // inspection programs) need no binding.
        const rhi::ShaderCursor ownership = cursor["g_best_row"];
        const rhi::ShaderCursor fill = cursor["g_cell_fill"];
        const rhi::ShaderCursor roles = cursor["g_cell_role"];
        if (not ownership.isValid() and not fill.isValid() and not roles.isValid()) {
            return {};
        }

        // The shader gates both reads on the frame's ownership bit, so these zero
        // fallback bindings are never read: they only keep the root's static
        // bindings valid when no current projection attempt owns the committed
        // grids. One buffer serves both fields: the same 16-word zero upload that
        // already backs the resolved-cell/CH/winner fallbacks, with the same u32
        // element stride, which is sufficient because nothing indexes it while the
        // bit is clear.
        auto *const fallback = m_lighting_fallback.get();
        if (ownership.isValid()) {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, ownership.setBinding(rhi::Binding(fallback, makeFullRange(fallback))));
        }
        if (fill.isValid()) {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, fill.setBinding(rhi::Binding(fallback, makeFullRange(fallback))));
        }
        if (roles.isValid()) {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, roles.setBinding(rhi::Binding(fallback, makeFullRange(fallback))));
        }
        return {};
    }

    std::error_code GridPass::bindTerrainLighting_(rhi::ShaderCursor &cursor, u32 &availability) {
        availability = 0u;
        // Assume the fallback until the current attempt's committed grid is
        // actually bound; the frame's ownership bit is derived from this result.
        m_terrain_ownership_fallback_used = true;

        // The frame's resolved-cell publication in force. The material and
        // particle-surface bindings prefer the world-lighting publication whenever
        // it holds cells, so the fixture publication is in force only when the
        // world holds none.
        const bool world_cells = m_world.m_lighting and m_world.m_lighting->hasPublishedCells();
        const bool published = world_cells and m_world.m_world_edge == WorldLightingPass::kWorldEdge;
        const bool resolved = (m_test_resolved and m_test_fine_ch) or published;
        if (not resolved) {
            // No categorical publication: no ownership source either. Keep a
            // static binding valid where the root declares the field; the
            // shader's ownership bit stays clear.
            PPR_RETURN_ERROR_ON_FAIL(GridPass, bindOwnershipFallback_(cursor));
            return {};
        }

        availability = kFrameHasResolvedCells;
        // Resolved cells and winners are one publication authority, so a fixture
        // winner grid is the ownership authority only when this frame's resolved
        // cells came from the same fixture publication. Pairing world-published
        // cells with a fixture grid would mix two publications.
        const bool fixture_cells = not world_cells and m_test_resolved and m_test_fine_ch;
        if (fixture_cells and m_test_best_row) {
            // Rebind every ownership field the root declares so none keeps an
            // unrelated static binding: the winner grid is the fixture grid
            // itself, while the Q16 fill has no fixture source and keeps the
            // pass's zero fallback (the roots this path serves declare only the
            // winner grid).
            auto *const best_row = m_test_best_row.get();
            const rhi::ShaderCursor ownership = cursor["g_best_row"];
            if (ownership.isValid()) {
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, ownership.setBinding(rhi::Binding(best_row, makeFullRange(best_row))));
            }

            const rhi::ShaderCursor fill = cursor["g_cell_fill"];
            if (fill.isValid()) {
                auto *const fallback = m_lighting_fallback.get();
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass,
                    fallback != nullptr ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));
                PPR_RETURN_ERROR_ON_FAIL(GridPass, fill.setBinding(rhi::Binding(fallback, makeFullRange(fallback))));
            }

            availability |= kFrameHasParticleOwnership;
            m_terrain_ownership_fallback_used = false;
            return {};
        }

        if (published) {
            bool ownership_bound = false;
            const std::error_code ownership = m_world.m_lighting->bindTerrainOwnership(cursor, ownership_bound);
            if (ownership == std::errc::resource_unavailable_try_again) {
                // A stale or unavailable attempt never authorizes a read of the
                // committed grid; keep the zero fallback and the bit clear.
                PPR_RETURN_ERROR_ON_FAIL(GridPass, bindOwnershipFallback_(cursor));
                return {};
            }
            PPR_RETURN_ERROR_ON_FAIL(GridPass, ownership);

            if (ownership_bound) {
                availability |= kFrameHasParticleOwnership;
                m_terrain_ownership_fallback_used = false;
            }

            bool roles_bound = false;
            PPR_RETURN_ERROR_ON_FAIL(GridPass, m_world.m_lighting->bindCellRoles(cursor, roles_bound));
            if (roles_bound) {
                availability |= kFrameHasCellRoles;
            }
            return {};
        }

        // A fixture publication without the winner-grid seam has no committed
        // particle attempt, so no cell is particle-owned and the bit stays clear.
        PPR_RETURN_ERROR_ON_FAIL(GridPass, bindOwnershipFallback_(cursor));
        return {};
    }

    std::error_code GridPass::bindSurfaceBuffers_(
        rhi::IDevice &device, rhi::ShaderCursor &cursor, const bool retained_table, u32 &availability,
        GridCachedPipeline *const pipeline, const std::optional<u32> owner_slot) {
        const u32 slot = owner_slot.value_or(m_tile_ring_cursor);
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, slot < kTileRingSize ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

        if (pipeline) {
            // A failed partial rebind may retain its previous backdrop too.
            // Keep both strong owners until the entire root is rebound safely.
            auto &owners = pipeline->m_slot_backdrop_owners[slot];
            const auto view = m_background_ready ? m_background_slots[m_background_cursor].m_view
                                                 : m_terrain_fallback_view;
            if (std::ranges::none_of(owners, [&](const auto &owner) { return owner.get() == view.get(); }))
                owners.push_back(view);
        }

        PPR_RETURN_ERROR_ON_FAIL(GridPass, bindMaterialBuffers_(device, cursor, retained_table, availability));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, bindGridPass_(cursor, 0u));

        if (pipeline) {
            auto &owners = pipeline->m_slot_backdrop_owners[slot];
            owners.clear();
            owners.push_back(
                m_background_ready ? m_background_slots[m_background_cursor].m_view : m_terrain_fallback_view);
        }

        return {};
    }

    std::error_code GridPass::bindGridPass_(
        rhi::ShaderCursor &cursor, const u32 pass, const EGridParticleDrawClass particle_class) {
        // CPU mirror of the 16-byte Slang GridPassSwitch.
        struct GridPassSwitch {
            u32 m_pass{};
            u32 m_particle_class{};
            u32 m_pad{};
            u32 m_pad2{};
        };
        static_assert(sizeof(GridPassSwitch) == 16u and alignof(GridPassSwitch) == 4u);
        static_assert(PPR_OFFSETOF(GridPassSwitch, m_particle_class) == 4u);
        static_assert(PPR_OFFSETOF(GridPassSwitch, m_pad) == 8u);
        static_assert(PPR_OFFSETOF(GridPassSwitch, m_pad2) == 12u);

        GridPassSwitch sw{};
        sw.m_pass = pass;
        sw.m_particle_class = static_cast<u32>(particle_class);
        rhi::ShaderCursor constants{};
        PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_grid_pass"].getDereferenced(constants));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, constants.setData(&sw, sizeof(sw)));
        return {};
    }

    void GridPass::prepareChunkSlotMap_(const bool retained_table) {
        if (not retained_table or not m_chunk_slot_uploaded[m_tile_ring_cursor]) {
            std::array<u32, kGridTileCacheCapacity> slots;
            slots.fill(0xffffffffu);
            if (retained_table) {
                slots = m_world.m_resident_chunk_slots;
            } else {
                for (u32 chunk = 0u; chunk < kGridTileCacheCapacity; ++chunk) {
                    if (m_world.m_cell_slots[chunk]) {
                        slots[chunk] = *m_world.m_cell_slots[chunk];
                    }
                }
            }
            std::memcpy(m_chunk_slot_mapped[m_tile_ring_cursor], slots.data(), sizeof(slots));
            m_chunk_slot_uploaded[m_tile_ring_cursor] = retained_table;
        }
    }

    std::error_code GridPass::rebuildResidentTable_() {
        Array<GridTilePayload> payloads;
        payloads.reserve(m_world.m_submitted_tiles.size());
        bool has_cells = false;
        for (const GridTileSubmission &tile: m_world.m_submitted_tiles) {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, validateSubmission_(tile));
            const auto cells = m_world.m_cell_cache.find(tile.m_chunk_id);
            if (cells != m_world.m_cell_cache.end()) {
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, not cells->second.m_pending and m_world.m_cell_atlas != nullptr
                                  ? std::error_code{}
                                  : std::make_error_code(std::errc::operation_in_progress));
                has_cells = true;
            }
            GridTilePayload payload{};
            const auto cached = resolveCached(tile.m_chunk_id);
            if (cached) {
                payload = *cached;
            } else {
                payload.m_material = tile.m_material_id;
            }
            // Submission bounds are authoritative for both the reference cull
            // and GPU geometry, including clean submissions with cached data.
            applySubmissionBounds_(payload, tile.m_tile_range);
            applyCellPayload_(payload, tile.m_chunk_id);
            payloads.push_back(payload);
        }

        m_world.m_resident_cell_slots.reset();
        m_world.m_resident_chunk_slots.fill(0xffffffffu);
        for (u32 chunk = 0u; chunk < kGridTileCacheCapacity; ++chunk) {
            if (m_world.m_cell_slots[chunk]) {
                m_world.m_resident_chunk_slots[chunk] = *m_world.m_cell_slots[chunk];
                // Fragments can read diagonal neighbors absent from the compact
                // draw table. Pin the entire published lookup, not just draws.
                m_world.m_resident_cell_slots.set(*m_world.m_cell_slots[chunk]);
            }
        }
        m_chunk_slot_uploaded.fill(false);
        m_world.m_resident_table = std::move(payloads);
        m_world.m_resident_cell_size_m = m_world.m_cell_size_m;
        m_world.m_resident_contours_enabled = m_world.m_contours_enabled;
        m_world.m_resident_boundary_material_id = m_world.m_boundary_material_id;
        m_world.m_visibility_has_cells = has_cells;
        m_world.m_resident_table_stale = false;
        m_resident_table_uploaded.fill(false);
        ++m_resident_table_build_count;
        return {};
    }

    std::error_code GridPass::prepareGpuVisibility(const PreRenderContext &context) {
        m_visibility_prepared = false;
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, m_ready ? std::error_code{} : std::make_error_code(std::errc::not_connected));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, m_world.m_submitted_tiles.size() <= kGridTileCacheCapacity
                          ? std::error_code{}
                          : std::make_error_code(std::errc::no_buffer_space));

        reclaimCompleted_(context.m_completed_fence_value);
        if (m_world.m_resident_table_stale and not m_world.m_cell_publication_deferred) {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, rebuildResidentTable_());
        }
        const auto &payloads = m_world.m_resident_table;
        PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureCellBuffer_(context.m_device, false));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureVisibilityBuffers_(context.m_device));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, ensureTilePayloads_(
                          context.m_device, std::max<u32>(1u, safe_narrowing(payloads.size())),
                          context.m_completed_fence_value, context.m_wait_for_fence));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, selectSlot_(context.m_completed_fence_value, context.m_wait_for_fence));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, flushTerrainCells_(context));
        if (not payloads.empty() and not m_resident_table_uploaded[m_tile_ring_cursor]) {
            std::memcpy(
                m_tile_payload_mapped[m_tile_ring_cursor], payloads.data(), payloads.size() * sizeof(GridTilePayload));
            m_resident_table_uploaded[m_tile_ring_cursor] = true;
            ++m_resident_table_upload_count;
        }

        struct alignas(16) VisibilityFrame {
            float m_planes[6][4]{};
            u32 m_count{};
            float m_cell_size_m{1.0f};
            std::array<u32, 2u> m_padding{};
        };
        static_assert(sizeof(VisibilityFrame) == 112u);
        VisibilityFrame frame{};
        for (u32 plane = 0u; plane < 6u; ++plane) {
            std::memcpy(
                frame.m_planes[plane], m_camera_view.m_frustum.clip[plane].data(), sizeof(frame.m_planes[plane]));
        }
        frame.m_count = safe_narrowing(payloads.size());
        frame.m_cell_size_m = m_world.m_resident_cell_size_m;
        VisibilitySlot &slot = m_visibility_slots[m_tile_ring_cursor];
        context.m_encoder.setBufferState(slot.m_args, rhi::ResourceState::UnorderedAccess);
        context.m_encoder.setBufferState(slot.m_ids, rhi::ResourceState::UnorderedAccess);
        constexpr std::array<const char *, 2u> phase_names{"Grid.Visibility.Reset", "Grid.Visibility.Cull"};
        for (u32 phase = 0u; phase < 2u; ++phase) {
            VisibilityProgram &program = m_visibility_programs[phase];
            rhi::IShaderObject *const root = program.m_roots[m_tile_ring_cursor].get();
            rhi::ShaderCursor cursor{root};
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, cursor["g_args"].setBinding(rhi::Binding(slot.m_args, makeFullRange(slot.m_args))));
            if (phase == 1u) {
                rhi::ShaderCursor constants{};
                PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_visibility"].getDereferenced(constants));
                PPR_RETURN_ERROR_ON_FAIL(GridPass, constants.setData(&frame, sizeof(frame)));
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, cursor["g_visible_ids"].setBinding(rhi::Binding(slot.m_ids, makeFullRange(slot.m_ids))));
                rhi::IBuffer *const tiles = m_tile_payloads[m_tile_ring_cursor].get();
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, cursor["g_tiles"].setBinding(rhi::Binding(tiles, makeFullRange(tiles))));
            }
            context.m_encoder.pushDebugGroup(phase_names[phase], {});
            PPR_DEFER {
                context.m_encoder.popDebugGroup();
            };
            rhi::IComputePassEncoder *const pass = context.m_encoder.beginComputePass();
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, pass != nullptr ? std::error_code{} : std::make_error_code(std::errc::io_error));
            {
                PPR_DEFER {
                    pass->end();
                };
                pass->bindPipeline(program.m_pipeline, root);
                pass->dispatchCompute(phase == 0u ? 1u : std::max(1u, (frame.m_count + 63u) / 64u), 1u, 1u);
                ++m_dispatch_commands;
            }
            context.m_encoder.globalBarrier();
        }
        context.m_encoder.setBufferState(slot.m_args, rhi::ResourceState::IndirectArgument);
        context.m_encoder.setBufferState(slot.m_ids, rhi::ResourceState::ShaderResource);
        m_visibility_prepared = true;
        return {};
    }

    std::error_code GridPass::renderGpuIndirect(const DrawContext &context) {
        m_surface_retained_table = true;
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            m_visibility_prepared ? std::error_code{} : std::make_error_code(std::errc::operation_not_permitted));
        m_visibility_prepared = false;

        const auto cached = pipelineFor_(context.m_device, context.m_render_pipeline_key);
        PPR_RETURN_ERROR_ON_FAIL(GridPass, cached ? std::error_code{} : cached.error());
        {
            context.m_pass.pushDebugGroup("Grid.Terrain.Opaque", {});
            PPR_DEFER {
                context.m_pass.popDebugGroup();
            };
            PPR_RETURN_ERROR_ON_FAIL(GridPass, encodeTerrainIndirect_(context, **cached, nullptr, 0u, 1u));
        }
        ++m_draw_commands;
        return {};
    }

    std::error_code GridPass::renderTranslucent(const DrawContext &context) {
        m_surface_retained_table = true;
        // No optical-blend (translucent) material means the second pass draws
        // nothing; skip it entirely so flat-tint and opaque-only worlds keep a
        // single terrain draw.
        if (std::ranges::none_of(m_world.m_terrain_visuals, [](const GridTerrainVisual &visual) {
                return (visual.m_surface_flags & kGridSurfaceOpticalBlend) != 0u;
            })) {
            return {};
        }

        const auto cached = translucentPipelineFor_(context.m_device, context.m_render_pipeline_key);
        PPR_RETURN_ERROR_ON_FAIL(GridPass, cached ? std::error_code{} : cached.error());
        {
            context.m_pass.pushDebugGroup("Grid.Terrain.Translucent", {});
            PPR_DEFER {
                context.m_pass.popDebugGroup();
            };
            PPR_RETURN_ERROR_ON_FAIL(GridPass, encodeTerrainIndirect_(context, **cached, nullptr, 0u, 2u));
        }
        ++m_draw_commands;
        return {};
    }

    std::error_code GridPass::encodeTerrainIndirect_(
        const DrawContext &context, GridCachedPipeline &pipeline, rhi::IQueryPool *const queries, const u32 first_query,
        const u32 pass) {
        rhi::IShaderObject *const root = pipeline.m_slot_roots[m_tile_ring_cursor].get();
        rhi::ShaderCursor cursor{root};
        GridFrame frame{};
        frame.m_view_projection = m_camera_view.m_jittered_view_projection;
        frame.m_use_visible_ids = 1u;
        frame.m_surface_mode = m_world.m_resident_contours_enabled ? 1u : 0u;
        frame.m_surface_mode |= m_world.m_terrain_visuals.empty() ? 0u : 2u;
        frame.m_surface_mode |= (m_world.m_diagnostic_mode == EGridDiagnosticMode::initial_matter and
                                    not m_world.m_initial_matter_valid)
                                    ? 0u
                                    : static_cast<u32>(m_world.m_diagnostic_mode) << 2u;
        frame.m_boundary_material_id = m_world.m_resident_boundary_material_id;
        frame.m_cell_size_m = m_world.m_resident_cell_size_m;
        frame.m_camera_world_x = m_camera_view.m_origin.x;
        frame.m_camera_world_y = m_camera_view.m_origin.y;
        frame.m_camera_world_z = m_camera_view.m_origin.z;
        frame.m_camera_forward_x = m_camera_view.m_forward.x;
        frame.m_camera_forward_y = m_camera_view.m_forward.y;
        frame.m_camera_forward_z = m_camera_view.m_forward.z;
        frame.m_camera_ortho = m_camera_view.m_camera_mode == ECameraProjection::orthographic ? 1u : 0u;
        // Bind the material set first: that call is the single authority for the
        // frame's availability word and derives its ownership bit from the
        // actual g_best_row binding outcome.
        u32 availability{};
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, bindSurfaceBuffers_(context.m_device, cursor, true, availability, &pipeline));
        frame.m_has_resolved_cells = availability;
        fillOpticalFrame_(frame);
        fillTerrainSamplingFrame_(frame);
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, pipeline.m_slot_frame_cursors[m_tile_ring_cursor].setData(&frame, sizeof(frame)));
        rhi::IBuffer *const tiles = m_tile_payloads[m_tile_ring_cursor].get();
        VisibilitySlot &slot = m_visibility_slots[m_tile_ring_cursor];
        rhi::IBuffer *const cells = m_world.m_visibility_has_cells ? m_world.m_cell_atlas.get()
                                                                   : m_world.m_cell_dummy.get();
        PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_tiles"].setBinding(rhi::Binding(tiles, makeFullRange(tiles))));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, cursor["g_visible_ids"].setBinding(rhi::Binding(slot.m_ids, makeFullRange(slot.m_ids))));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, cursor["g_cell_materials"].setBinding(rhi::Binding(cells, makeFullRange(cells))));
        pipeline.m_slot_atlases[m_tile_ring_cursor] = cells == m_world.m_cell_atlas.get() ? cells : nullptr;
        PPR_RETURN_ERROR_ON_FAIL(GridPass, bindGridPass_(cursor, pass));

        rhi::RenderState raster{
            .viewports = {context.m_viewport},
            .viewportCount = 1u,
            .scissorRects = {context.m_scissor},
            .scissorRectCount = 1u,
            .vertexBuffers = {},
            .indexBuffer = {}};
        context.m_pass.bindPipeline(pipeline.m_pipeline, root);
        markPipelineUse_(pipeline, m_tile_ring_cursor);

        if (queries) {
            raster.scissorRects[0] = rhi::ScissorRect::fromSize(0u, 0u);
            context.m_pass.setRenderState(raster);
            context.m_pass.writeTimestamp(queries, first_query + 1u);
            context.m_pass.drawIndirect(1u, rhi::BufferOffsetPair{slot.m_args});
            context.m_pass.writeTimestamp(queries, first_query + 2u);
            raster.scissorRects[0] = context.m_scissor;
        }

        context.m_pass.setRenderState(raster);
        context.m_pass.drawIndirect(1u, rhi::BufferOffsetPair{slot.m_args});
        if (queries)
            context.m_pass.writeTimestamp(queries, first_query + 3u);
        return {};
    }

    std::error_code GridPass::uploadFrameConstants_(rhi::ShaderCursor &frame_cursor, const u32 availability) {
        GridFrame frame{};
        frame.m_view_projection = m_camera_view.m_jittered_view_projection;
        frame.m_cell_size_m = m_world.m_cell_size_m;
        frame.m_surface_mode = m_world.m_contours_enabled ? 1u : 0u;
        frame.m_surface_mode |= m_world.m_terrain_visuals.empty() ? 0u : 2u;
        frame.m_surface_mode |= (m_world.m_diagnostic_mode == EGridDiagnosticMode::initial_matter and
                                    not m_world.m_initial_matter_valid)
                                    ? 0u
                                    : static_cast<u32>(m_world.m_diagnostic_mode) << 2u;
        frame.m_boundary_material_id = m_world.m_boundary_material_id;
        frame.m_camera_world_x = m_camera_view.m_origin.x;
        frame.m_camera_world_y = m_camera_view.m_origin.y;
        frame.m_camera_world_z = m_camera_view.m_origin.z;
        frame.m_camera_forward_x = m_camera_view.m_forward.x;
        frame.m_camera_forward_y = m_camera_view.m_forward.y;
        frame.m_camera_forward_z = m_camera_view.m_forward.z;
        frame.m_camera_ortho = m_camera_view.m_camera_mode == ECameraProjection::orthographic ? 1u : 0u;
        frame.m_has_resolved_cells = availability;
        fillOpticalFrame_(frame);
        fillTerrainSamplingFrame_(frame);

        PPR_RETURN_ERROR_ON_FAIL(GridPass, frame_cursor.setData(&frame, sizeof(GridFrame)));

        return default_value_v;
    }

    std::error_code GridPass::validateParticles_(const GridStagedFrame &stage) const {
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            stage.m_particle_batches.empty() or
                    (not stage.m_gpu_particles and (not m_world.m_gpu_particles or m_world.m_initial_particle_epoch))
                ? std::error_code{}
                : std::make_error_code(std::errc::operation_not_permitted));

        std::bitset<kGridTileCacheCapacity> chunks;
        u64 count = 0u;
        for (const auto &chunk: m_world.m_particles) {
            if (chunk.m_source) {
                count += chunk.m_source->size();
            }
        }

        for (const auto &batch: stage.m_particle_batches) {
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, batch.m_chunk_id < kGridTileCacheCapacity and
                                  not chunks.test(batch.m_chunk_id) and
                                  batch.m_particles != nullptr and
                                  batch.m_particles->size() <= 1024u * 1024u
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));
            chunks.set(batch.m_chunk_id);
            const auto &prior = m_world.m_particles[batch.m_chunk_id].m_source;
            count -= prior ? prior->size() : 0u;
            count += batch.m_particles->size();
            if (m_world.m_particles[batch.m_chunk_id].m_source == batch.m_particles) {
                continue;
            }
            for (const auto &particle: *batch.m_particles) {
                const double cell = stage.m_cell_size_m == 1.0f ? 1.0 : 1.0 / 3.0;
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, particle.m_id != 0u and
                                      std::isfinite(particle.m_position_x_m) and
                                      std::isfinite(particle.m_position_y_m) and
                                      particle.m_position_x_m >= 0.0 and
                                      particle.m_position_y_m >= 0.0 and
                                      particle.m_position_x_m <= kGridWorldEdge * cell and
                                      particle.m_position_y_m <= kGridWorldEdge * cell and
                                      std::isfinite(particle.m_volume_m3) and
                                      particle.m_volume_m3 > 0.0 and
                                      particle.m_volume_m3 <= static_cast<double>(stage.m_cell_size_m) *
                                                                  static_cast<double>(stage.m_cell_size_m) *
                                                                  static_cast<double>(stage.m_reference_thickness_m) *
                                                                  1.001 and
                                      std::isfinite(particle.m_mass_kg) and
                                      particle.m_mass_kg > 0.0 and
                                      std::isfinite(particle.m_temperature_k) and
                                      particle.m_temperature_k >= 0.0 and
                                      particle.m_material_id > 0u and
                                      particle.m_material_id < 0xffffu
                                  ? std::error_code{}
                                  : std::make_error_code(std::errc::invalid_argument));

                // Moving records may overlap and retain their closed endpoint.
                // Only the owner bin is bounded, exactly as in the game adapter.
                const u32 x = std::min(static_cast<u32>(particle.m_position_x_m / cell), kGridWorldEdge - 1u);
                const u32 y = std::min(static_cast<u32>(particle.m_position_y_m / cell), kGridWorldEdge - 1u);
                const u32 actual_chunk = (y / 128u) * 32u + x / 128u;
                const bool known_material = std::ranges::any_of(
                    stage.m_terrain_visuals, [&](const auto &v) { return v.m_material_id == particle.m_material_id; });
                if (actual_chunk != batch.m_chunk_id or not known_material) {
                    PPR_LOG(
                        GridPass, error, "particle presentation admission rejected a record",
                        {{"field", actual_chunk != batch.m_chunk_id ? "chunk" : "material"},
                            {"particle_id", particle.m_id}, {"expected_chunk", batch.m_chunk_id},
                            {"actual_chunk", actual_chunk}, {"material", particle.m_material_id},
                            {"position_x_m", particle.m_position_x_m}, {"position_y_m", particle.m_position_y_m}});
                    PPR_RETURN_ERROR_ON_FAIL(GridPass, std::errc::invalid_argument);
                }
            }
        }
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, count <= 1024u * 1024u ? std::error_code{} : std::make_error_code(std::errc::no_buffer_space));
        return {};
    }

    void GridPass::stageParticles_(const GridStagedFrame &stage) {
        // Validation precedes publication; empty immutable batches remove chunks.
        for (const auto &batch: stage.m_particle_batches) {
            auto &chunk = m_world.m_particles[batch.m_chunk_id];
            if (chunk.m_source != batch.m_particles) {
                chunk.m_source = batch.m_particles;
                chunk.m_dirty = true;
                m_world.m_particle_seeds_dirty = true;

                // Current accepted content summary for the bake-elision rule:
                // bounds and whether any particle resolves to an optical-blend
                // material. Recomputed only when the immutable batch changes.
                chunk.m_bounds_min = float2{0.0f, 0.0f};
                chunk.m_bounds_max = float2{0.0f, 0.0f};
                chunk.m_has_optical = false;
                if (batch.m_particles and not batch.m_particles->empty()) {
                    float m_min_x = std::numeric_limits<float>::max();
                    float m_min_y = std::numeric_limits<float>::max();
                    float m_max_x = std::numeric_limits<float>::lowest();
                    float m_max_y = std::numeric_limits<float>::lowest();
                    for (const GridParticleInstance &particle: *batch.m_particles) {
                        const float x = static_cast<float>(particle.m_position_x_m);
                        const float y = static_cast<float>(particle.m_position_y_m);
                        m_min_x = std::min(m_min_x, x);
                        m_min_y = std::min(m_min_y, y);
                        m_max_x = std::max(m_max_x, x);
                        m_max_y = std::max(m_max_y, y);
                        const u32 material = particle.m_material_id;
                        if (material < m_world.m_terrain_visuals.size() and
                            (m_world.m_terrain_visuals[material].m_surface_flags & kGridSurfaceOpticalBlend) != 0u) {
                            chunk.m_has_optical = true;
                        }
                    }
                    chunk.m_bounds_min = float2{m_min_x, m_min_y};
                    chunk.m_bounds_max = float2{m_max_x, m_max_y};
                }
            }
        }
    }

    void GridPass::fillOpticalFrame_(GridFrame &frame) const noexcept {
        // Every frame fill goes through here, so this is the one place the
        // reconstruction sampling key reaches both display-field readers.
        frame.m_reserved_sampling0 = m_sampling_key;
        frame.m_has_background = m_background_ready ? 1u : 0u;
        frame.m_inverse_view_projection = m_background_camera.m_invert_jittered_view_projection;
        frame.m_viewport[0] = m_background_viewport.originX;
        frame.m_viewport[1] = m_background_viewport.originY;
        frame.m_viewport[2] = m_background_viewport.extentX;
        frame.m_viewport[3] = m_background_viewport.extentY;
        frame.m_camera_origin[0] = m_background_camera.m_origin.x;
        frame.m_camera_origin[1] = m_background_camera.m_origin.y;
        frame.m_layers = m_world.m_background_layers;

        for (auto &layer: frame.m_layers) {
            if (m_world.m_texture_inventory and layer.m_texture_index < m_world.m_texture_inventory->m_slots.size()) {
                layer.m_texture_index = m_world.m_texture_inventory->m_slots[layer.m_texture_index];
            }
        }
    }

    void GridPass::fillBackgroundFrame_(GridFrame &frame) const noexcept {
        frame.m_view_projection = m_background_camera.m_jittered_view_projection;
        frame.m_cell_size_m = m_world.m_cell_size_m;
        frame.m_camera_world_x = m_background_camera.m_origin.x;
        frame.m_camera_world_y = m_background_camera.m_origin.y;
        frame.m_camera_world_z = m_background_camera.m_origin.z;
        frame.m_camera_forward_x = m_background_camera.m_forward.x;
        frame.m_camera_forward_y = m_background_camera.m_forward.y;
        frame.m_camera_forward_z = m_background_camera.m_forward.z;
        frame.m_camera_ortho = m_background_camera.m_camera_mode == ECameraProjection::orthographic ? 1u : 0u;
        fillOpticalFrame_(frame);
    }

    std::error_code GridPass::bindBackgroundFineCH_(
        rhi::IDevice &device, rhi::ShaderCursor &cursor, u32 &has_resolved_cells, const bool terrain_draw_enabled) {
        // Coverage uses the terrain publication/ownership authority, independently
        // of the current-FineCH gate below. Bind the same resources on every root
        // from this module, including the bake whose entry never rejects coverage.
        PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureLightingFallback_(device));
        const auto visuals = prepareTerrainVisuals_(device, 0u);
        PPR_RETURN_ERROR_ON_FAIL(GridPass, visuals);
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, *visuals ? std::error_code{} : std::make_error_code(std::errc::operation_in_progress));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, cursor["g_terrain_visuals"].setBinding(
                          rhi::Binding(m_world.m_terrain_palette, makeFullRange(m_world.m_terrain_palette))));

        struct BackgroundCoverage {
            u32 m_availability{};
            u32 m_diagnostic{};
            u32 m_reserved0{};
            u32 m_terrain_disabled{};
        } coverage{};
        static_assert(sizeof(BackgroundCoverage) == 16u and alignof(BackgroundCoverage) == 4u);
        static_assert(PPR_OFFSETOF(BackgroundCoverage, m_diagnostic) == 4u);
        static_assert(PPR_OFFSETOF(BackgroundCoverage, m_terrain_disabled) == 12u);
        PPR_RETURN_ERROR_ON_FAIL(GridPass, bindTerrainLighting_(cursor, coverage.m_availability));
        coverage.m_diagnostic = static_cast<u32>(m_world.m_diagnostic_mode);
        coverage.m_terrain_disabled = terrain_draw_enabled ? 0u : 1u;

        if (m_world.m_lighting and
            m_world.m_lighting->hasPublishedCells() and
            m_world.m_world_edge == WorldLightingPass::kWorldEdge) {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, m_world.m_lighting->bindResolvedCells(cursor));
        } else {
            auto *const resolved = m_test_resolved and m_test_fine_ch ? m_test_resolved.get()
                                                                      : m_lighting_fallback.get();
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, cursor["g_resolved_cells"].setBinding(rhi::Binding(resolved, makeFullRange(resolved))));
        }

        // Published per-cell medium for the background's traced reader. The
        // background declares the field whenever PPR_PROBE_VISIBILITY_ENABLED is
        // on, and the bake/terrain draws follow this attempt's transport in the
        // same submission. A module without the field binds and allocates nothing.
        constexpr bool kProbeVisibilityEnabled = true;
        const rhi::ShaderCursor medium = cursor["g_hrc_medium"];
        if (kProbeVisibilityEnabled and medium.isValid()) {
            std::error_code medium_error = m_world.m_lighting ? m_world.m_lighting->bindPublishedMedium(cursor)
                                                              : std::make_error_code(std::errc::state_not_recoverable);
            if (medium_error) {
                // No published attempt yet (or no lighting owner): a zero medium
                // keeps the root valid and yields vacuum until publication.
                PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureProbeMediumFallback_(device));
                rhi::IBuffer *const buffer = m_probe_medium_fallback.get();
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass,
                    buffer != nullptr ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));
                PPR_RETURN_ERROR_ON_FAIL(GridPass, medium.setBinding(rhi::Binding(buffer, makeFullRange(buffer))));
            }
        }

        rhi::ShaderCursor coverage_cursor{};
        PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_background_coverage"].getDereferenced(coverage_cursor));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, coverage_cursor.setData(&coverage, sizeof(coverage)));

        // The BRDF table and DC reader both require linear clamp-to-edge.
        // The authored background textures still use the separate wrap sampler.
        const rhi::ShaderCursor dc_sampler = cursor["g_background_dc_sampler"];
        if (dc_sampler.isValid()) {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, dc_sampler.setBinding(rhi::Binding(m_brdf_sampler)));
        }

        // The narrow binder reads only this attempt's fine CH; the full
        // world-lighting bind would require material/source/thermal resources
        // the background root does not carry.
        if (m_world.m_lighting and
            m_world.m_world_edge == WorldLightingPass::kWorldEdge and
            m_world.m_lighting->currentFineCHAvailable()) {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, m_world.m_lighting->bindFineCH(cursor));
            has_resolved_cells = 1u;
            return {};
        }

        if (m_test_resolved and m_test_fine_ch) {
            // Tests-only external field follows the same gate and binding.
            PPR_RETURN_ERROR_ON_FAIL(GridPass, lighting::bindDisplayCH(cursor, m_test_fine_ch_dc, m_test_fine_ch));
            has_resolved_cells = 1u;
            return {};
        }

        // No current field: keep the authored unlit fallback. The ensure owns
        // creation so this path is valid even when only a background frame was
        // prepared; the clear gate means the shader never reads the texture.
        PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureLightingFallback_(device));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, lighting::bindDisplayCH(cursor, m_lighting_fallback_dc, m_lighting_fallback_ac));
        has_resolved_cells = 0u;
        return {};
    }

    // ------------------------------------------------------------------
    // opt-in opaque sample-frequency programs
    // ------------------------------------------------------------------

    std::error_code GridPass::ensureSpatialPrograms_(rhi::IDevice &device, const bool reactive) {
        auto &terrain_program = reactive ? m_reactive_shader_program : m_spatial_shader_program;
        auto &background_program = reactive ? m_reactive_background_program : m_background_spatial_program;
        auto &particle_gas_program = reactive ? m_reactive_particle_gas_program : m_gpu_particle_gas_spatial_program;
        if (terrain_program and background_program and particle_gas_program) {
            return {};
        }

        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, m_spatial_supported ? std::error_code{} : std::make_error_code(std::errc::not_supported));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, m_shader_service.isValid() ? std::error_code{} : std::make_error_code(std::errc::not_connected));

        const auto create = [&](const char *const file, const char *const module_name, const char *const vertex,
                                const char *const fragment,
                                rhi::ComPtr<rhi::IShaderProgram> &program) -> std::error_code {
            shader::SharedModule module{};
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, m_shader_service->loadModuleFromFile(
                              m_content_dir / TEXT("shaders") / file, module_name, module.writeRef()));

            shader::ComPtr<slang::IEntryPoint> vertex_ep, fragment_ep;
            PPR_RETURN_ERROR_ON_FAIL(GridPass, module->findEntryPointByName(vertex, vertex_ep.writeRef()));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, module->findEntryPointByName(fragment, fragment_ep.writeRef()));

            slang::IComponentType *entries[] = {vertex_ep.get(), fragment_ep.get()};
            rhi::ShaderProgramDesc description{};
            description.linkingStyle = rhi::LinkingStyle::SingleProgram;
            description.slangGlobalScope = module.get();
            description.slangEntryPoints = entries;
            description.slangEntryPointCount = 2u;
            shader::Diagnose diagnostics;
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, device.createShaderProgram(description, program.writeRef(), diagnostics.writeRef()));
            return {};
        };

        rhi::ComPtr<rhi::IShaderProgram> terrain, background, particles;
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, create(
                          "grid_tiles.slang", "grid_tiles", "vertexGridMain",
                          reactive ? "fragmentGridReactive" : "fragmentGridSpatial", terrain));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, create(
                          "grid_background.slang", "grid_background", "vertexBackgroundMain",
                          reactive ? "fragmentBackgroundReactive" : "fragmentBackgroundSpatial", background));

        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, create(
                          "grid_tiles.slang", "grid_tiles", "vertexParticleIndirectMain",
                          reactive ? "fragmentParticleReactive" : "fragmentParticleSpatial", particles));
        particle_gas_program = std::move(particles);
        terrain_program = std::move(terrain);
        background_program = std::move(background);
        return {};
    }

    // ------------------------------------------------------------------
    // legacy optical programs and signature-keyed pipelines
    // ------------------------------------------------------------------

    std::error_code GridPass::createOpticalPrograms_(
        IShaderService &service, rhi::IDevice &device, const fs::path &content_dir) {
        const auto create = [&](const char *file, const char *module_name, const char *vertex, const char *fragment,
                                rhi::ComPtr<rhi::IShaderProgram> &program) -> std::error_code {
            shader::SharedModule module{};
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass,
                service.loadModuleFromFile(content_dir / TEXT("shaders") / file, module_name, module.writeRef()));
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
        };
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, create(
                          "grid_tiles.slang", "grid_tiles", "vertexParticleIndirectMain", "fragmentParticleMain",
                          m_gpu_particle_gas_program));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, create(
                          "grid_background.slang", "grid_background", "vertexBackgroundMain", "fragmentBackgroundMain",
                          m_background_program));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, create(
                          "grid_background.slang", "grid_background", "vertexBackgroundMain", "fragmentBackgroundCopy",
                          m_background_copy_program));
        return {};
    }

    Expected<GridPass::GridCachedPipeline *> GridPass::opticalPipeline_(
        rhi::IDevice &device, const RenderPipelineSignature &signature, rhi::IShaderProgram *const program,
        std::optional<RenderPipelineKey> &key, std::optional<GridCachedPipeline> &cache, const GridPipelineState state,
        rhi::ComPtr<rhi::IShaderProgram> *const reactive_program) {
        const auto formats = signature.colorFormats();
        const bool reactive = formats.size() == 2u and
                              formats[0] == rhi::Format::RGBA16Float and
                              formats[1] == rhi::Format::R8Unorm and
                              signature.m_sample_count == SampleCount::x4 and
                              signature.m_depth_stencil_format == rhi::Format::D32Float and
                              m_spatial_msaa;
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, (formats.size() == 1u or reactive) and program != nullptr
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));

        PPR_RETURN_UNEXPECTED_ON_FAIL(
            GridPass, not reactive or device.hasFeature("independent-blend-enabled")
                          ? std::error_code{}
                          : std::make_error_code(std::errc::not_supported));

        // A reactive signature needs the matching MRT entry point. The caller
        // names the lane explicitly, so no pointer comparison decides it; the
        // program slot is resolved only after ensureSpatialPrograms_ has had the
        // chance to create it (the caller's arguments were evaluated earlier).
        auto *selected_program = program;
        if (reactive) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, ensureSpatialPrograms_(device, true));
            auto *const lane = reactive_program != nullptr ? reactive_program->get() : nullptr;
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                GridPass, lane != nullptr ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
            selected_program = lane;
        }

        if (cache and ((key and static_cast<const RenderPipelineSignature &>(*key) != signature) or
                          cache->m_pipeline->getProgram() != selected_program)) {
            if (cache) {
                m_deferred_releases.defer(m_last_submitted_value, [held = std::move(*cache)]() mutable { held = {}; });
                cache.reset();
            }
            key.reset();
        }
        if (not cache) {
            std::array<rhi::ColorTargetDesc, 2u> targets{};
            auto &target = targets[0];
            target.format = signature.colorFormats().front();
            target.enableBlend = state.m_blend;
            target.color.srcFactor = state.m_premultiplied ? rhi::BlendFactor::One : rhi::BlendFactor::SrcAlpha;
            target.color.dstFactor = rhi::BlendFactor::InvSrcAlpha;
            target.color.op = rhi::BlendOp::Add;
            target.alpha.srcFactor = rhi::BlendFactor::One;
            target.alpha.dstFactor = rhi::BlendFactor::InvSrcAlpha;
            target.alpha.op = rhi::BlendOp::Add;

            if (reactive) {
                auto &mask = targets[1];
                mask.format = rhi::Format::R8Unorm;
                mask.enableBlend = true;
                mask.color = {rhi::BlendFactor::One, rhi::BlendFactor::One, rhi::BlendOp::Max};
                mask.alpha = mask.color;
                mask.writeMask = rhi::RenderTargetWriteMask::Red;
            }

            rhi::RenderPipelineDesc desc{};
            desc.program = selected_program;
            desc.primitiveTopology = rhi::PrimitiveTopology::TriangleList;
            desc.targets = targets.data();
            desc.targetCount = reactive ? 2u : 1u;
            desc.multisample.sampleCount = static_cast<u32>(signature.m_sample_count);
            desc.depthStencil.format = signature.m_depth_stencil_format.value_or(rhi::Format::Undefined);
            // No depth attachment means no depth test: the declared state only
            // applies when the pass supplies the format the signature names.
            desc.depthStencil.depthTestEnable = state.m_depth_test and signature.m_depth_stencil_format.has_value();
            desc.depthStencil.depthWriteEnable = state.m_depth_write and desc.depthStencil.depthTestEnable;
            desc.depthStencil.depthFunc = rhi::ComparisonFunc::LessEqual;
            desc.rasterizer.cullMode = rhi::CullMode::None;
            desc.label = state.m_label;

            GridCachedPipeline value;
            const auto result = device.createRenderPipeline(desc, value.m_pipeline.writeRef());
            const auto pipeline_error = rhi::make_error_code(result);
            if (pipeline_error) {
                const auto message = std::format(
                    "Grid pipeline creation failed result={} category={} cause={} label={} "
                    "entries={} samples={} color_format={} depth_format={} topology={} blend={} "
                    "premultiplied={} depth_test={} depth_write={} input_layout={}",
                    static_cast<int>(result), pipeline_error.category().name(), pipeline_error.message(), state.m_label,
                    selected_program->getDesc().slangEntryPointCount, desc.multisample.sampleCount,
                    static_cast<int>(target.format), static_cast<int>(desc.depthStencil.format),
                    static_cast<int>(desc.primitiveTopology), state.m_blend, state.m_premultiplied,
                    desc.depthStencil.depthTestEnable, desc.depthStencil.depthWriteEnable, desc.inputLayout != nullptr);
                PPR_LOG_RAW(GridPass, error, message);
            }

            PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, pipeline_error);

            cache.emplace(std::move(value));
            key.emplace(signature);
        }
        PPR_RETURN_UNEXPECTED_ON_FAIL(GridPass, ensurePipelineRoots_(device, *cache));
        return &*cache;
    }

    Expected<GridPass::GridCachedPipeline *> GridPass::particlePipeline_(
        rhi::IDevice &device, const RenderPipelineSignature &signature) {
        auto *const program = m_spatial_msaa ? m_gpu_particle_gas_spatial_program.get()
                                             : m_gpu_particle_gas_program.get();

        // Gas premultiplies only in the sample-rate entry.
        const GridPipelineState state{
            .m_blend = true,
            .m_premultiplied = m_spatial_msaa,
            .m_depth_test = false,
            .m_depth_write = false,
            .m_label = "grid particle gas pipeline"};
        return opticalPipeline_(
            device, signature, program, m_particle_gas_key, m_particle_gas_pipeline, state,
            std::addressof(m_reactive_particle_gas_program));
    }

    rhi::IRenderPipeline *GridPass::particlePipelineForTest(const EGridParticleDrawClass draw_class) const noexcept {
        const auto &entry = draw_class == EGridParticleDrawClass::gas ? m_particle_gas_pipeline
                            : draw_class == EGridParticleDrawClass::opaque
                                ? m_particle_surface_composite_opaque_pipeline
                                : m_particle_surface_composite_optical_pipeline;
        return entry ? entry->m_pipeline.get() : nullptr;
    }

    bool GridPass::backdropConsumerVisible_() const {
        if (m_world.m_submitted_tiles.empty()) {
            return false;
        }

        const std::span<const GridTileSubmission> submissions{
            m_world.m_submitted_tiles.data(), m_world.m_submitted_tiles.size()};
        const Expected<GridTilePlan> plan = planTiles(m_camera_view, submissions, m_world.m_cell_size_m);
        if (not plan.has_value()) {
            // An unplannable frame is not proof of absence; keep the bake.
            return true;
        }
        for (const GridPlannedTile &tile: plan->m_tiles) {
            const auto cells = m_world.m_cell_cache.find(tile.m_chunk_id);
            // A planned tile without an accepted cell cache falls back to its
            // flat tint, whose material cannot be ruled out here; keep the bake.
            if (cells == m_world.m_cell_cache.end()) {
                return true;
            }
            if (not cells->second.m_has_optical) {
                continue;
            }
            // Test the optical cells' own bounds, not the 128-cell chunk: a
            // chunk can intersect the view while its optical cells do not.
            constexpr u32 kChunkCells = 128u;
            const float chunk_x = static_cast<float>((tile.m_chunk_id % 32u) * kChunkCells);
            const float chunk_y = static_cast<float>((tile.m_chunk_id / 32u) * kChunkCells);
            const float2 world_min = (float2{chunk_x, chunk_y} + cells->second.m_optical_min) * m_world.m_cell_size_m;
            const float2 world_max = (float2{chunk_x, chunk_y} + cells->second.m_optical_max + float2{1.0f, 1.0f}) *
                                     m_world.m_cell_size_m;
            const float2 center = (world_min + world_max) * 0.5f;
            const float2 extent = world_max - world_min;
            const float guard = m_world.m_cell_size_m + kGridCullEpsilon;
            const float half = std::max(extent.x, extent.y) * 0.5f + guard;
            if (m_camera_view.m_frustum.isVisible(Box{float3{center.x, center.y, 0.0f}, half * 2.0f})) {
                return true;
            }
        }

        // A particle chunk is a consumer when its accepted bounds can reach the
        // view. The guard covers the splat footprint beyond the stored points.
        const float guard = m_world.m_cell_size_m * 2.0f + kGridCullEpsilon;
        for (const ParticleChunk &chunk: m_world.m_particles) {
            if (not chunk.m_source or chunk.m_source->empty() or not chunk.m_has_optical) {
                continue;
            }
            const float2 center = (chunk.m_bounds_min + chunk.m_bounds_max) * 0.5f;
            const float2 extent = chunk.m_bounds_max - chunk.m_bounds_min;
            const float half = std::max(extent.x, extent.y) * 0.5f + guard;
            if (m_camera_view.m_frustum.isVisible(Box{float3{center.x, center.y, 0.0f}, half * 2.0f})) {
                return true;
            }
        }
        return false;
    }

    std::error_code GridPass::prepareBackgroundInputs(
        const PreRenderContext &context, const CameraSnapshot &camera, const rhi::Viewport &viewport,
        const rhi::ScissorRect &scissor) {
        if (m_spatial_msaa) {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, validateSpatialContent());
        }

        // The encoding half requires this admission call in the same frame and
        // clears the flag once consumed.
        m_background_inputs_prepared = true;
        m_background_needs_backdrop = false;
        m_background_ready = false;
        m_background_camera = camera;
        m_background_viewport = viewport;
        m_background_scissor = scissor;

        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, m_ready ? std::error_code{} : std::make_error_code(std::errc::not_connected));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureLightingFallback_(context.m_device));
        reclaimCompleted_(context.m_completed_fence_value);
        PPR_RETURN_ERROR_ON_FAIL(GridPass, admitParticleSeeds_(context.m_device));
        if (not m_world.m_has_background) {
            return {};
        }
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, std::isfinite(viewport.originX) and
                              std::isfinite(viewport.originY) and
                              std::isfinite(viewport.extentX) and
                              std::isfinite(viewport.extentY) and
                              viewport.extentX > 0.0f and
                              viewport.extentY > 0.0f and
                              viewport.extentX <= 16384.0f and
                              viewport.extentY <= 16384.0f
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));
        const auto visuals = prepareTerrainVisuals_(context.m_device, 256u);
        PPR_RETURN_ERROR_ON_FAIL(GridPass, visuals);
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, *visuals ? std::error_code{} : std::make_error_code(std::errc::operation_in_progress));

        if (m_spatial_msaa) {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, validateSpatialContent());
            PPR_RETURN_ERROR_ON_FAIL(GridPass, ensureSpatialPrograms_(context.m_device));
        }

        std::array<FenceCompletionValue, kTileRingSize> values;
        for (u32 slot = 0u; slot < kTileRingSize; ++slot) {
            values[slot] = m_background_slots[slot].m_last_use;
        }
        const u32 selected = selectRingSlot(context.m_completed_fence_value, values, m_background_cursor);
        FenceCompletionValue effective_completed = context.m_completed_fence_value;
        if (not slotFenceComplete(context.m_completed_fence_value, values[selected])) {
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, context.m_wait_for_fence ? context.m_wait_for_fence(values[selected])
                                                   : std::make_error_code(std::errc::operation_would_block));
            // A successful value-scoped wait proves completion even when the
            // borrowed frame context still carries its earlier snapshot.
            effective_completed = std::max(effective_completed, values[selected]);
        }
        m_background_cursor = selected;
        m_background_inputs_completed = effective_completed;

        // The backdrop has a consumer only when the non-spatial copy path is
        // encoded (it samples every bake texel) or the current frame submits an
        // optical terrain tile or optical particle chunk in view. The world-wide
        // optical palette is not authority: it marks the bake needed even when
        // no visible draw can reach backdropColor.
        const bool copy_encoded = not m_spatial_msaa;
        m_background_needs_backdrop = copy_encoded or backdropConsumerVisible_();
        if (m_spatial_msaa and not m_background_needs_backdrop) {
            // No consumer can read a backdrop this frame. Leave m_background_ready
            // false so the binding path uses the defined fallback and no stale
            // slot from an earlier frame is exposed.
            m_background_ready = false;
        }

        return {};
    }

    std::error_code GridPass::prepareBackground(
        const PreRenderContext &context, [[maybe_unused]] const CameraSnapshot &camera,
        [[maybe_unused]] const rhi::Viewport &viewport, [[maybe_unused]] const rhi::ScissorRect &scissor) {
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, m_background_inputs_prepared ? std::error_code{}
                                                   : std::make_error_code(std::errc::operation_not_permitted));
        m_background_inputs_prepared = false;

        if (not m_world.m_has_background) {
            return {};
        }
        if (m_spatial_msaa and not m_background_needs_backdrop) {
            // The inputs half already marked the fenced roots ready.
            return {};
        }

        const u32 selected = m_background_cursor;
        auto &slot = m_background_slots[selected];
        const u32 width = static_cast<u32>(std::ceil(m_background_viewport.extentX));
        const u32 height = static_cast<u32>(std::ceil(m_background_viewport.extentY));
        if (not slot.m_texture or slot.m_width != width or slot.m_height != height) {
            // This slot's last reader completed; roots may still retain its view.
            for (auto *const cache: cachedPipelines_()) {
                if (*cache) {
                    for (u32 index = 0u; index < kTileRingSize; ++index) {
                        auto &pipeline = **cache;
                        if (pipeline.m_slot_backdrop_views[index] == slot.m_view.get() and
                            slotFenceComplete(m_background_inputs_completed, pipeline.m_slot_last_use[index])) {
                            pipeline.m_slot_roots[index].setNull();
                            pipeline.m_slot_backdrop_owners[index].clear();
                            pipeline.m_slot_frame_cursors[index] = {};
                            pipeline.m_slot_particle_buffers[index] = nullptr;
                            pipeline.m_slot_backdrop_views[index] = nullptr;
                            pipeline.m_slot_atlases[index] = nullptr;
                            pipeline.m_slot_stale_bindings[index] = false;
                        }
                    }
                }
            }
            if (m_background_copy_pipeline) {
                m_background_copy_pipeline->m_slot_roots[selected].setNull();
                m_background_copy_pipeline->m_slot_frame_cursors[selected] = {};
            }
            rhi::TextureDesc desc{};
            desc.type = rhi::TextureType::Texture2D;
            desc.size = {.width = width, .height = height, .depth = 1u};
            desc.arrayLength = 1u;
            desc.mipCount = 1u;
            desc.format = rhi::Format::RGBA16Float;
            desc.memoryType = rhi::MemoryType::DeviceLocal;
            desc.usage = static_cast<rhi::TextureUsage>(
                static_cast<u32>(rhi::TextureUsage::RenderTarget) |
                static_cast<u32>(rhi::TextureUsage::ShaderResource));
            desc.defaultState = rhi::ResourceState::ShaderResource;
            desc.label = "immutable grid backdrop";
            rhi::ComPtr<rhi::ITexture> texture;
            rhi::ComPtr<rhi::ITextureView> view;
            PPR_RETURN_ERROR_ON_FAIL(GridPass, context.m_device.createTexture(desc, nullptr, texture.writeRef()));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, texture->getDefaultView(view.writeRef()));
            slot.m_texture = std::move(texture);
            slot.m_view = std::move(view);
            slot.m_width = width;
            slot.m_height = height;
        }
        RenderPipelineSignature signature{};
        signature.m_color_formats[0] = rhi::Format::RGBA16Float;
        signature.m_color_format_count = 1u;
        const auto pipeline = opticalPipeline_(
            context.m_device, signature, m_background_program, m_background_key, m_background_pipeline,
            GridPipelineState{.m_label = "grid background pipeline"});
        PPR_RETURN_ERROR_ON_FAIL(GridPass, pipeline);
        auto *const root = (*pipeline)->m_slot_roots[selected].get();
        rhi::ShaderCursor cursor{root};
        GridFrame frame{};
        fillBackgroundFrame_(frame);
        frame.m_has_background = 1u;
        frame.m_viewport[0] = 0.0f;
        frame.m_viewport[1] = 0.0f;
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, bindBackgroundFineCH_(context.m_device, cursor, frame.m_has_resolved_cells, true));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, (*pipeline)->m_slot_frame_cursors[selected].setData(&frame, sizeof(frame)));
        auto *const descriptors = m_world.m_texture_inventory->m_cache->descriptorBuffer();
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, cursor["g_textures"].setBinding(rhi::Binding(descriptors, makeFullRange(descriptors))));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_sampler"].setDescriptorHandle(m_terrain_sampler_handle));
        context.m_encoder.setTextureState(
            slot.m_texture, rhi::SubresourceRange{.layer = 0u, .layerCount = 1u, .mip = 0u, .mipCount = 1u},
            rhi::ResourceState::RenderTarget);
        rhi::RenderPassColorAttachment attachment{};
        attachment.view = slot.m_view;
        attachment.clearValue[3] = 1.0f;
        rhi::RenderPassDesc pass_desc{};
        pass_desc.colorAttachments = &attachment;
        pass_desc.colorAttachmentCount = 1u;
        {
            auto *const pass = context.m_encoder.beginRenderPass(pass_desc);
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, pass != nullptr ? std::error_code{} : std::make_error_code(std::errc::io_error));
            pass->pushDebugGroup("Grid.Background.Bake", {});
            PPR_DEFER {
                pass->popDebugGroup();
                pass->end();
            };
            pass->setRenderState(
                {.viewports = {rhi::Viewport::fromSize(static_cast<float>(width), static_cast<float>(height))},
                    .viewportCount = 1u,
                    .scissorRects = {rhi::ScissorRect::fromSize(width, height)},
                    .scissorRectCount = 1u,
                    .vertexBuffers = {},
                    .indexBuffer = {}});
            pass->bindPipeline((*pipeline)->m_pipeline, root);
            markPipelineUse_(**pipeline, selected);
            pass->draw({.vertexCount = 3u});
        }
        context.m_encoder.setTextureState(
            slot.m_texture, rhi::SubresourceRange{.layer = 0u, .layerCount = 1u, .mip = 0u, .mipCount = 1u},
            rhi::ResourceState::ShaderResource);
        m_background_ready = true;
        return {};
    }

    std::error_code GridPass::renderBackground(const DrawContext &context, const bool terrain_draw_enabled) {
        if (not m_world.m_has_background) {
            return {};
        }
        // The spatial path draws the background from the field and does not read
        // the cached backdrop, so a frame whose bake was elided is still valid
        // there. The non-spatial copy path requires the bake (guarded below).
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, (m_background_ready or m_spatial_msaa) and
                              context.m_viewport.originX == m_background_viewport.originX and
                              context.m_viewport.originY == m_background_viewport.originY and
                              context.m_viewport.extentX == m_background_viewport.extentX and
                              context.m_viewport.extentY == m_background_viewport.extentY
                          ? std::error_code{}
                          : std::make_error_code(std::errc::operation_not_permitted));

        context.m_pass.pushDebugGroup("Grid.Background", {});
        PPR_DEFER {
            context.m_pass.popDebugGroup();
        };
        if (m_spatial_msaa) {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, validateSpatialContent());
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, static_cast<const RenderPipelineSignature &>(context.m_render_pipeline_key).m_sample_count ==
                                  SampleCount::x4
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));

            const hal::ProfileScope scope{"App.Grid.Background.Spatial"};
            const auto pipeline = opticalPipeline_(
                context.m_device, context.m_render_pipeline_key, m_background_spatial_program, m_background_spatial_key,
                m_background_spatial_pipeline, GridPipelineState{.m_label = "grid background spatial pipeline"},
                std::addressof(m_reactive_background_program));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, pipeline);
            const u32 slot = m_background_cursor;
            auto *const root = (*pipeline)->m_slot_roots[slot].get();
            rhi::ShaderCursor cursor{root};
            GridFrame frame{};
            fillBackgroundFrame_(frame);
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass,
                bindBackgroundFineCH_(context.m_device, cursor, frame.m_has_resolved_cells, terrain_draw_enabled));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, (*pipeline)->m_slot_frame_cursors[slot].setData(&frame, sizeof(frame)));
            auto *const descriptors = m_world.m_texture_inventory->m_cache->descriptorBuffer();
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, cursor["g_textures"].setBinding(rhi::Binding(descriptors, makeFullRange(descriptors))));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_sampler"].setDescriptorHandle(m_terrain_sampler_handle));

            context.m_pass.setRenderState({
                .viewports = {context.m_viewport},
                .viewportCount = 1u,
                .scissorRects = {context.m_scissor},
                .scissorRectCount = 1u,
                .vertexBuffers = {},
                .indexBuffer = {},
            });
            context.m_pass.bindPipeline((*pipeline)->m_pipeline, root);
            markPipelineUse_(**pipeline, slot);
            context.m_pass.draw({.vertexCount = 3u});
            return {};
        }

        const auto pipeline = opticalPipeline_(
            context.m_device, context.m_render_pipeline_key, m_background_copy_program, m_background_copy_key,
            m_background_copy_pipeline, GridPipelineState{.m_label = "grid background copy pipeline"});
        PPR_RETURN_ERROR_ON_FAIL(GridPass, pipeline);
        const u32 slot = m_background_cursor;
        auto *const root = (*pipeline)->m_slot_roots[slot].get();
        rhi::ShaderCursor cursor{root};
        GridFrame frame{};
        fillOpticalFrame_(frame);
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, bindBackgroundFineCH_(context.m_device, cursor, frame.m_has_resolved_cells, true));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, (*pipeline)->m_slot_frame_cursors[slot].setData(&frame, sizeof(frame)));
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass, cursor["g_backdrop"].setBinding(rhi::Binding(m_background_slots[slot].m_view)));
        // The copy path samples every bake texel, so it is only legal on a frame
        // whose bake ran. prepareBackgroundInputs keeps copy_encoded frames
        // baking; this guard makes a future inversion fail instead of exposing a
        // stale slot.
        PPR_RETURN_ERROR_ON_FAIL(
            GridPass,
            m_background_ready ? std::error_code{} : std::make_error_code(std::errc::operation_not_permitted));
        PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_sampler"].setDescriptorHandle(m_terrain_sampler_handle));
        context.m_pass.setRenderState(
            {.viewports = {context.m_viewport},
                .viewportCount = 1u,
                .scissorRects = {context.m_scissor},
                .scissorRectCount = 1u,
                .vertexBuffers = {},
                .indexBuffer = {}});
        context.m_pass.bindPipeline((*pipeline)->m_pipeline, root);
        markPipelineUse_(**pipeline, slot);
        context.m_pass.draw({.vertexCount = 3u});
        ++m_draw_commands;
        return {};
    }

    std::error_code GridPass::renderParticles(const DrawContext &context) {
        // Single-pass convenience order for capture and fixtures: opaque, then
        // optical, then gas. The Editor calls the two entries separately so
        // terrain opaque draws between the particle classes and the gas lane.
        PPR_RETURN_ERROR_ON_FAIL(GridPass, renderSolidLiquidParticles(context));
        return renderGasParticles(context);
    }

    void GridPass::clearOpticalResources_() noexcept {
        m_background_ready = false;
        m_background_inputs_prepared = false;
        m_background_needs_backdrop = false;
        m_background_inputs_completed = kFenceValueNone;
        m_background_spatial_pipeline.reset();
        m_background_spatial_key.reset();
        m_background_spatial_program.setNull();
        m_spatial_shader_program.setNull();
        m_reactive_shader_program.setNull();
        m_reactive_background_program.setNull();
        m_reactive_particle_gas_program.setNull();
        m_shader_service = nullptr;
        m_content_dir.clear();
        m_device = nullptr;
        m_spatial_msaa = false;
        m_cached_spatial_msaa = false;
        m_spatial_supported = false;
        m_particle_gas_pipeline.reset();
        m_particle_gas_key.reset();

        m_gpu_particle_gas_program.setNull();
        m_gpu_particle_gas_spatial_program.setNull();
        m_particle_prepare_programs = {};
        m_world.m_gpu_particles.reset();
        m_particle_census_program = {};
        m_particle_timing_queries.setNull();
        // Screen-space particle surface: the pass-owned programs, cached
        // pipelines and completion-fenced bundles are dropped together. The lane
        // itself is world-scoped and re-derived on the next preparation.
        m_particle_surface_select_program.setNull();
        m_particle_surface_accumulate_program.setNull();
        m_particle_surface_marker_program.setNull();
        m_particle_surface_composite_program.setNull();
        m_particle_surface_select_key.reset();
        m_particle_surface_select_pipeline.reset();
        m_particle_surface_marker_key.reset();
        m_particle_surface_marker_pipeline.reset();
        m_particle_surface_accumulate_key.reset();
        m_particle_surface_accumulate_pipeline.reset();
        m_particle_surface_composite_opaque_key.reset();
        m_particle_surface_composite_opaque_pipeline.reset();
        m_particle_surface_composite_optical_key.reset();
        m_particle_surface_composite_optical_pipeline.reset();
        m_particle_surface_filter_horizontal = {};
        m_particle_surface_filter_vertical = {};
        m_particle_surface_filter_required_halo = 0u;
        m_particle_surface_slots = {};
        m_particle_surface_slot = 0u;
        m_particle_surface_pixel_world = 0.0f;
        m_particle_surface_filter_samples_per_cell = 0.0f;
        m_particle_surface_filter_halo = 0u;
        m_particle_surface_encoded = false;
        m_particle_surface_preparation = EParticleSurfacePreparation::unprepared;
        m_world.m_particle_surface = {};
        m_background_pipeline.reset();
        m_background_copy_pipeline.reset();
        m_background_key.reset();
        m_background_copy_key.reset();
        m_background_slots = {};
        m_background_cursor = 0u;
        m_background_program.setNull();
        m_background_copy_program.setNull();
        if (m_world.m_initial_particle_epoch)
            m_world.m_initial_particle_epoch->fetch_add(1u, std::memory_order_release);

        m_world.m_initial_particle_epoch.reset();
        m_particle_mask_sampler.setNull();
        m_particle_mask_view.setNull();
        m_particle_mask.setNull();
        m_thermal_lut.setNull();
        m_brdf_lut_view.setNull();
        m_brdf_lut.setNull();
        m_brdf_sampler.setNull();
        m_lighting_fallback.setNull();
        m_lighting_fallback_dc.setNull();
        m_lighting_fallback_ac.setNull();
        m_test_resolved.setNull();
        m_test_fine_ch.setNull();
        m_test_fine_ch_dc.setNull();
        m_test_best_row.setNull();
        m_world.m_source_materials.setNull();
        m_world.m_terrain_cells.setNull();
        m_world.m_terrain_staging.setNull();
        m_world.m_terrain_staging_mapped = nullptr;
        m_world.m_terrain_staging_values.fill(kFenceValueNone);
        m_world.m_terrain_encoded_chunks.clear();
        m_world.m_terrain_encoded_generations.clear();
        m_world.m_terrain_staging_encoded = false;
        m_world.m_world_edge = 0u;
    }

    void GridPass::markPipelineUse_(GridCachedPipeline &pipeline, const u32 slot) noexcept {
        // Preview replacements share simulation generation but own distinct graphics bundles.
        pipeline.m_slot_world_generation[slot] = m_world.m_world_generation;
        pipeline.m_slot_world_job_id[slot] = m_world.m_job_id;
        pipeline.m_slot_encoded[slot] = true;
        pipeline.m_slot_backdrop_views[slot] = m_background_ready ? m_background_slots[m_background_cursor].m_view.get()
                                                                  : nullptr;
    }
}
