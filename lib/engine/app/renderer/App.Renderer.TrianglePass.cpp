module;
#include "pP/Macros.h"
#include <slang.h>
#include <slang-com-ptr.h>
module engine.app;

import :renderer.triangle_pass;
import :renderer.frame_fence;
import :renderer.types;
import :scene.camera;
import std;
import engine.core;
import engine.math;
import engine.rhi;
import engine.shader;
import engine.image;
import engine.mesh;

namespace pP {
    // ReSharper disable once CppUseInternalLinkage
    PPR_DEFINE_LOG_CATEGORY(TrianglePass, debug, none)

    // ------------------------------------------------------------------
    // local upload and shader helpers
    // ------------------------------------------------------------------

    namespace {
        struct OrmSource final {
            mem::SharedBufferView m_bytes{};
            u64 m_row_pitch = 0u;
        };

        [[nodiscard]] const image::ImageAsset *imageForSlot_(
            const mesh::MaterialImageSlot &slot, const std::span<const image::ImageAsset> images) noexcept {
            if (not slot.enabled()) {
                return nullptr;
            }
            const auto index = *slot.m_image;
            return index < images.size() ? &images[index] : nullptr;
        }

        [[nodiscard]] Expected<OrmSource> ormSource_(
            const image::ImageAsset *const asset, const u32 width, const u32 height) noexcept {
            if (asset == nullptr) {
                return OrmSource{};
            }
            if (asset->m_dimension != image::EImageDimension::image2d or
                asset->m_format != image::ENativeImageFormat::rgba8_linear or
                asset->m_mip_count != 1u or
                asset->m_is_block or
                asset->m_width != width or
                asset->m_height != height or
                asset->m_subresources.size() != 1u) [[unlikely]] {
                return std::unexpected{std::make_error_code(std::errc::function_not_supported)};
            }
            const image::ImageSubresource &subresource = asset->m_subresources.front();
            const mem::SharedBufferView bytes = subresource.m_view.getBufferData();
            const u64 tight_row_pitch = image::rowPitchFor(width, image::EBlockTag::none);
            const u64 tight_slice_pitch = image::slicePitchFor(width, height, image::EBlockTag::none);
            if (not asset->m_storage.isValid() or
                not asset->m_storage.isMaterialized() or
                not subresource.m_view.isValid() or
                not subresource.m_view.isMaterialized() or
                subresource.m_row_pitch < tight_row_pitch or
                subresource.m_slice_pitch < tight_slice_pitch or
                bytes.size() < subresource.m_slice_pitch) [[unlikely]] {
                return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
            }
            return OrmSource{.m_bytes = bytes, .m_row_pitch = subresource.m_row_pitch};
        }

        [[nodiscard]] Expected<image::ImageAsset> composeOrm_(
            const mesh::MaterialAsset &material, const std::span<const image::ImageAsset> images) {
            const image::ImageAsset *const source_images[] = {
                imageForSlot_(material.m_occlusion_map, images),
                imageForSlot_(material.m_roughness_map, images),
                imageForSlot_(material.m_metallic_map, images),
            };
            const mesh::MaterialImageSlot *const source_slots[] = {
                &material.m_occlusion_map,
                &material.m_roughness_map,
                &material.m_metallic_map,
            };

            const image::ImageAsset *reference = nullptr;
            for (std::size_t index = 0u; index < std::size(source_slots); ++index) {
                const mesh::MaterialImageSlot *const slot = source_slots[index];
                if (not slot->enabled()) {
                    continue;
                }
                if (source_images[index] == nullptr) [[unlikely]] {
                    return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
                }
                reference = source_images[index];
                break;
            }
            if (reference == nullptr) [[unlikely]] {
                return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
            }

            OrmSource sources[3]{};
            for (std::size_t index = 0u; index < std::size(source_images); ++index) {
                const image::ImageAsset *const source_image = source_images[index];
                Expected<OrmSource> source = ormSource_(source_image, reference->m_width, reference->m_height);
                if (not source.has_value()) [[unlikely]] {
                    return std::unexpected{source.error()};
                }
                sources[index] = *source;
            }

            const u64 slice_pitch = image::slicePitchFor(
                reference->m_width, reference->m_height, image::EBlockTag::none);
            mem::UniqueBuffer storage = mem::UniqueBuffer::allocate(safe_narrowing(slice_pitch));
            PPR_RETURN_UNEXPECTED_ON_FAIL(TrianglePass, storage.materialize());
            Expected<mem::MutableBufferView> destination = storage.getMutableData();
            if (not destination.has_value()) [[unlikely]] {
                return std::unexpected{destination.error()};
            }

            const auto channel = [](const OrmSource &source, const u32 x, const u32 y, const u32 component,
                                     const u8 fallback) {
                if (source.m_bytes.empty()) {
                    return fallback;
                }
                const std::size_t offset = safe_narrowing(
                    static_cast<u64>(y) * source.m_row_pitch + static_cast<u64>(x) * 4u + component);
                return std::to_integer<u8>(source.m_bytes[offset]);
            };

            for (u32 y = 0u; y < reference->m_height; ++y) {
                for (u32 x = 0u; x < reference->m_width; ++x) {
                    const std::size_t offset = safe_narrowing((static_cast<u64>(y) * reference->m_width + x) * 4u);
                    (*destination)[offset] = std::byte{channel(sources[0], x, y, 0u, 255u)};
                    (*destination)[offset + 1u] = std::byte{channel(sources[1], x, y, 1u, 255u)};
                    (*destination)[offset + 2u] = std::byte{channel(sources[2], x, y, 2u, 255u)};
                    (*destination)[offset + 3u] = std::byte{255u};
                }
            }

            mem::SharedBuffer frozen{};
            PPR_RETURN_UNEXPECTED_ON_FAIL(TrianglePass, storage.moveToShared(&frozen));
            image::ImageAsset composite{};
            composite.m_width = reference->m_width;
            composite.m_height = reference->m_height;
            composite.m_storage = frozen;
            composite.m_subresources.push_back(
                image::ImageSubresource{
                    .m_view = frozen.subspan(0u, safe_narrowing(slice_pitch)),
                    .m_row_pitch = image::rowPitchFor(reference->m_width, image::EBlockTag::none),
                    .m_slice_pitch = slice_pitch,
                });
            return composite;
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

        [[nodiscard]] std::error_code checkRenderSignature_(
            rhi::IDevice &device, const RenderPipelineSignature &signature) {
            // Validate before any pipeline-cache mutation, including when no
            // admitted materials need a pipeline yet.
            const auto formats = signature.colorFormats();
            const bool reactive = formats.size() == 2u and
                                  formats[0] == rhi::Format::RGBA16Float and
                                  formats[1] == rhi::Format::R8Unorm and
                                  signature.m_sample_count == SampleCount::x4 and
                                  signature.m_depth_stencil_format == rhi::Format::D32Float;
            if (formats.size() != 1u and not reactive and not signature.hasSceneMotion()) {
                PPR_LOG(
                    TrianglePass, error, "unsupported render pipeline signature",
                    {
                        {"color_format_count", signature.colorFormats().size()},
                        {"has_depth_stencil", signature.m_depth_stencil_format.has_value()},
                        {"sample_count", static_cast<u32>(signature.m_sample_count)},
                    });
                PPR_RETURN_ERROR_ON_FAIL(TrianglePass, std::make_error_code(std::errc::invalid_argument));
            }

            if (reactive) {
                PPR_RETURN_ERROR_ON_FAIL(
                    TrianglePass, device.hasFeature("independent-blend-enabled")
                                      ? std::error_code{}
                                      : std::make_error_code(std::errc::not_supported));
            }

            return {};
        }

        [[nodiscard]] TrianglePipelineVariant variantFor_(const GpuMaterial &gpu) noexcept {
            const u32 alpha_bits = gpu.m_flags.m_bits & kGpuMaterialAlphaModeMask;

            auto alpha = mesh::EAlphaMode::opaque;
            if (alpha_bits == enumOrd(mesh::EAlphaMode::mask)) {
                alpha = mesh::EAlphaMode::mask;
            } else if (alpha_bits == enumOrd(mesh::EAlphaMode::blend)) {
                // Already rejected at pack and again in pipelineFor_; mapped
                // faithfully so a hand-built material cannot silently render
                // as opaque.
                alpha = mesh::EAlphaMode::blend;
            }

            return {
                .m_is_two_sided = (gpu.m_flags.m_bits & kGpuMaterialDoubleSidedBit) != 0u,
                .m_alpha = alpha,
            };
        }
    }

    namespace fs = std::filesystem;

    // ------------------------------------------------------------------
    // pass lifecycle and asset APIs
    // ------------------------------------------------------------------

    std::error_code TrianglePass::initialize(
        IRhiService &rhi_service, IShaderService &shader_service, const fs::path &content_dir) {
        rhi::IDevice &device = rhi_service.getDevice();

        bool invariant_state_started = false;
        bool shader_state_started = false;
        bool bag_cache_ready = false;
        bool texture_cache_ready = false;
        bool sampler_started = false;
        bool material_cache_ready = false;
        bool initialization_complete = false;
        PPR_DEFER {
            if (not initialization_complete) {
                if (material_cache_ready) {
                    std::ignore = m_material_cache.shutdown();
                }
                if (sampler_started) {
                    m_shared_sampler.setNull();
                    m_sampler_handle = rhi::DescriptorHandle{};
                }
                if (texture_cache_ready) {
                    std::ignore = m_texture_cache.shutdown();
                }
                if (bag_cache_ready) {
                    std::ignore = m_bag_cache.shutdown();
                }
                if (shader_state_started) {
                    m_variant_pipelines.clear();
                    m_render_pipeline_key.reset();
                    m_shader_program.setNull();
                    m_reactive_shader_program.setNull();
                    m_hable_actor_program.setNull();
                    m_shader_module = {};
                }
                if (invariant_state_started) {
                    m_fallback_view.setNull();
                    m_fallback_texture.setNull();
                    m_fallback_descriptor = rhi::DescriptorHandle{};
                }
                m_caches_ready = false;
            }
        };

        invariant_state_started = true;
        PPR_RETURN_ERROR_ON_FAIL(TrianglePass, createInvariantRenderState_(device));

        shader_state_started = true;
        PPR_RETURN_ERROR_ON_FAIL(TrianglePass, createShaderProgram_(shader_service, device, content_dir));

        // Pass-owned GPU caches (§2.4): bag → texture → sampler → material,
        // with per-acquisition rollback in reverse order on partial failure.
        if (const std::error_code err = m_bag_cache.initialize(device)) {
            PPR_LOG(
                TrianglePass, error, "bag cache init failed",
                {
                    {"message", err.message()},
                });
            return err;
        }
        bag_cache_ready = true;
        if (const std::error_code err = m_texture_cache.initialize(
                device, rhi::kBindlessTextureBudget, m_fallback_descriptor)) {
            PPR_LOG(
                TrianglePass, error, "texture cache init failed",
                {
                    {"message", err.message()},
                });
            return err;
        }
        texture_cache_ready = true;

        rhi::SamplerDesc sampler_desc{};
        sampler_desc.minFilter = rhi::TextureFilteringMode::Linear;
        sampler_desc.magFilter = rhi::TextureFilteringMode::Linear;
        sampler_desc.mipFilter = rhi::TextureFilteringMode::Linear;
        sampler_desc.addressU = rhi::TextureAddressingMode::Wrap;
        sampler_desc.addressV = rhi::TextureAddressingMode::Wrap;
        sampler_desc.addressW = rhi::TextureAddressingMode::Wrap;
        sampler_desc.maxAnisotropy = 1;
        sampler_started = true;
        if (const std::error_code err = make_error_code(
                device.createSampler(sampler_desc, m_shared_sampler.writeRef()))) {
            PPR_LOG(
                TrianglePass, error, "shared sampler creation failed",
                {
                    {"message", err.message()},
                });
            return err;
        }
        PPR_RETURN_ERROR_ON_FAIL(TrianglePass, m_shared_sampler->getDescriptorHandle(&m_sampler_handle));
        if (const std::error_code err = m_material_cache.initialize(device, m_shared_sampler.get())) {
            PPR_LOG(
                TrianglePass, error, "material cache init failed",
                {
                    {"message", err.message()},
                });
            return err;
        }
        material_cache_ready = true;
        m_caches_ready = true;
        initialization_complete = true;

        PPR_LOG(TrianglePass, info, "TrianglePass initialized");
        return default_value_v;
    }

    std::error_code TrianglePass::update([[maybe_unused]] TimeSpan dt, const CameraSnapshot &camera_view) {
        m_camera_view = camera_view;

        return default_value_v;
    }

    Expected<TriangleBagHandle> TrianglePass::uploadMesh(
        const std::span<const mesh::StaticMeshVertex> vertices, const std::span<const u32> indices) {
        if (not m_caches_ready) [[unlikely]] {
            return std::unexpected{std::make_error_code(std::errc::not_connected)};
        }
        if (vertices.empty() or indices.empty()) [[unlikely]] {
            return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
        }
        static_assert(sizeof(mesh::StaticMeshVertex) == 64u);
        return m_bag_cache.upload(vertices, indices);
    }

    Expected<TextureHandle> TrianglePass::uploadTexture(const image::ImageAsset &asset) {
        if (not m_caches_ready) [[unlikely]] {
            return std::unexpected{std::make_error_code(std::errc::not_connected)};
        }
        return m_texture_cache.upload(asset);
    }

    Expected<MaterialHandle> TrianglePass::packMaterial(
        const mesh::MaterialAsset &asset, const std::span<const TextureHandle> resolved) {
        if (not m_caches_ready) [[unlikely]] {
            return std::unexpected{std::make_error_code(std::errc::not_connected)};
        }
        // GpuTextureRefs order: albedo, metallic-roughness composite, normal,
        // emissive. Invalid handles map to none_v (shader fallback).
        // ORM compositing (occlusion/roughness/metallic→one slot, R=occl,
        // G=rough, B=metal) happens in uploadScene via composeOrm_; this path
        // only resolves the already-composited handles.
        if (resolved.size() != 4u) [[unlikely]] {
            return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
        }
        GpuTextureRefs slots{
            .m_albedo = none_v,
            .m_metallic_roughness = none_v,
            .m_normal = none_v,
            .m_emissive = none_v,
        };
        TextureBindlessIndex *const slot_refs[] = {
            &slots.m_albedo, &slots.m_metallic_roughness, &slots.m_normal, &slots.m_emissive};
        for (u32 i = 0u; i < 4u; ++i) {
            if (resolved[i]->isValid()) {
                Expected<TextureBindlessIndex> index = m_texture_cache.residentIndex(resolved[i]);
                if (not index.has_value()) [[unlikely]] {
                    return std::unexpected{index.error()};
                }
                *slot_refs[i] = *index;
            }
        }
        return m_material_cache.pack(asset, slots);
    }

    namespace {
        [[nodiscard]] TextureHandle resolveImageSlot_(
            const mesh::MaterialImageSlot &slot, const std::span<const TextureHandle> textures) noexcept {
            if (not slot.enabled()) {
                return TextureHandle{};
            }
            const auto index = *slot.m_image;
            return index < textures.size() ? textures[index] : TextureHandle{};
        }
    }

    Expected<TrianglePass::UploadedScene> TrianglePass::uploadScene(
        const mesh::SceneAsset &scene, const std::span<const image::ImageAsset> images) {
        if (not m_caches_ready) [[unlikely]] {
            return std::unexpected{std::make_error_code(std::errc::not_connected)};
        }
        if (images.size() != scene.m_images.size()) [[unlikely]] {
            return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
        }

        UploadedScene uploaded{};
        const auto rollback = [&]() noexcept {
            for (auto it = uploaded.m_materials.rbegin(); it != uploaded.m_materials.rend(); ++it) {
                std::ignore = m_material_cache.release(*it);
            }
            for (auto it = uploaded.m_textures.rbegin(); it != uploaded.m_textures.rend(); ++it) {
                std::ignore = m_texture_cache.release(*it);
            }
            for (auto it = uploaded.m_primitives.rbegin(); it != uploaded.m_primitives.rend(); ++it) {
                std::ignore = m_bag_cache.release(it->m_bag);
            }
            uploaded = UploadedScene{};
        };

        // Bags first: one per (mesh, prim) — full mesh verts plus the prim
        // index slice, Mango prim base riding TriangleBagRange::m_base.
        for (const mesh::StaticMeshAsset &mesh_asset: scene.m_meshes) {
            for (const mesh::MeshPrimitiveRange &prim: mesh_asset.m_primitives) {
                const u64 end = static_cast<u64>(prim.m_start) + prim.m_count;

                if (prim.m_count == 0u or end > mesh_asset.m_indices.size()) [[unlikely]] {
                    rollback();
                    return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
                }
                if (static_cast<std::size_t>(*prim.m_material) >= scene.m_materials.size()) [[unlikely]] {
                    rollback();
                    return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
                }
                if (mesh_asset.m_vertices.empty()) [[unlikely]] {
                    rollback();
                    return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
                }

                const std::span slice(mesh_asset.m_indices.data() + prim.m_start, prim.m_count);
                const std::span verts(mesh_asset.m_vertices.data(), mesh_asset.m_vertices.size());

                Expected<TriangleBagHandle> bag = m_bag_cache.upload(verts, slice, prim.m_base);
                if (not bag.has_value()) [[unlikely]] {
                    rollback();
                    return std::unexpected{bag.error()};
                }

                uploaded.m_primitives.push_back(UploadedPrimitive{.m_bag = *bag, .m_material = MaterialHandle{}});
            }
        }

        for (const image::ImageAsset &image: images) {
            Expected<TextureHandle> texture = m_texture_cache.upload(image);
            if (not texture.has_value()) [[unlikely]] {
                rollback();
                return std::unexpected{texture.error()};
            }

            uploaded.m_textures.push_back(*texture);
        }

        for (const mesh::MaterialAsset &material: scene.m_materials) {
            const std::span<const TextureHandle> texture_span(uploaded.m_textures.data(), images.size());

            TextureHandle orm{};
            if (material.m_metallic_map.enabled() or
                material.m_roughness_map.enabled() or
                material.m_occlusion_map.enabled()) {
                Expected<image::ImageAsset> composite = composeOrm_(material, images);
                if (not composite.has_value()) [[unlikely]] {
                    rollback();
                    return std::unexpected{composite.error()};
                }
                Expected<TextureHandle> texture = m_texture_cache.upload(*composite);
                if (not texture.has_value()) [[unlikely]] {
                    rollback();
                    return std::unexpected{texture.error()};
                }
                orm = *texture;
                uploaded.m_textures.push_back(*texture);
            }

            const TextureHandle resolved[] = {
                resolveImageSlot_(material.m_base_color_map, texture_span),
                orm,
                resolveImageSlot_(material.m_normal_map, texture_span),
                resolveImageSlot_(material.m_emissive_map, texture_span),
            };

            Expected<MaterialHandle> packed = packMaterial(material, resolved);
            if (not packed.has_value()) [[unlikely]] {
                rollback();
                return std::unexpected{packed.error()};
            }

            uploaded.m_materials.push_back(*packed);
        }

        // Join prims to packed materials by running prim order, recording the
        // mesh-major base so instance submission can share meshes via base + slot.
        std::size_t prim_cursor = 0u;
        for (const mesh::StaticMeshAsset &mesh_asset: scene.m_meshes) {
            uploaded.m_mesh_prim_base.push_back(static_cast<u32>(prim_cursor));
            for (const mesh::MeshPrimitiveRange &prim: mesh_asset.m_primitives) {
                uploaded.m_primitives[prim_cursor].m_material = uploaded.m_materials[*prim.m_material];
                ++prim_cursor;
            }
        }

        u64 receipt = m_next_scene_receipt++;
        if (receipt == 0u) [[unlikely]] {
            receipt = m_next_scene_receipt++;
        }
        uploaded.m_receipt = receipt;
        m_live_scenes.emplace(receipt);
        return uploaded;
    }

    Expected<TrianglePass::JoinedInstancePrim> TrianglePass::joinInstancePrim(
        const mesh::SceneAsset &scene, const UploadedScene &uploaded, const mesh::SceneInstance &instance,
        const std::size_t prim_slot) noexcept {
        const std::size_t mesh_index = static_cast<std::size_t>(*instance.m_mesh);
        if (mesh_index >= scene.m_meshes.size() or mesh_index >= uploaded.m_mesh_prim_base.size()) [[unlikely]] {
            return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
        }

        const std::size_t prim_index = static_cast<std::size_t>(uploaded.m_mesh_prim_base[mesh_index]) + prim_slot;
        if (prim_slot >= scene.m_meshes[mesh_index].m_primitives.size() or prim_index >= uploaded.m_primitives.size())
            [[unlikely]] {
            return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
        }

        const UploadedPrimitive &prim = uploaded.m_primitives[prim_index];
        MaterialHandle material = prim.m_material;
        if (instance.m_material_override != none_v) {
            const std::size_t override_index = static_cast<std::size_t>(*instance.m_material_override);
            if (override_index >= uploaded.m_materials.size()) [[unlikely]] {
                return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
            }

            material = uploaded.m_materials[override_index];
        }

        return JoinedInstancePrim{.m_bag = prim.m_bag, .m_material = material};
    }

    std::error_code TrianglePass::releaseScene(const UploadedScene &uploaded) noexcept {
        // Receipt first: stale/double releases fail closed here, before the
        // caches — a shared (deduped, refcounted) texture would otherwise
        // absorb the repeat release and invalidate the surviving scene.
        const auto live = m_live_scenes.find(uploaded.m_receipt);
        if (uploaded.m_receipt == 0u or live == m_live_scenes.end()) [[unlikely]] {
            return std::make_error_code(std::errc::invalid_argument);
        }
        m_live_scenes.erase(live);

        std::error_code first_err{};
        for (auto it = uploaded.m_materials.rbegin(); it != uploaded.m_materials.rend(); ++it) {
            PPR_RETAIN_ERROR_ON_FAIL(TrianglePass, first_err, m_material_cache.release(*it));
        }
        for (auto it = uploaded.m_textures.rbegin(); it != uploaded.m_textures.rend(); ++it) {
            PPR_RETAIN_ERROR_ON_FAIL(TrianglePass, first_err, m_texture_cache.release(*it));
        }
        for (auto it = uploaded.m_primitives.rbegin(); it != uploaded.m_primitives.rend(); ++it) {
            PPR_RETAIN_ERROR_ON_FAIL(TrianglePass, first_err, m_bag_cache.release(it->m_bag));
        }

        return first_err;
    }

    std::error_code TrianglePass::submitInstance(
        const TriangleBagHandle bag, const MaterialHandle material, const float4x4 &model) {
        if (not m_caches_ready) [[unlikely]] {
            return std::make_error_code(std::errc::not_connected);
        }
        if (not m_bag_cache.resolveForDraw(bag).has_value() or not m_material_cache.materialIndex(material).has_value())
            [[unlikely]] {
            return std::make_error_code(std::errc::invalid_argument);
        }

        m_submitted_instances.push_back(SubmittedInstance{.m_bag = bag, .m_material = material, .m_model = model});
        return default_value_v;
    }

    void TrianglePass::clearInstances() noexcept {
        m_submitted_instances.clear();
    }

    std::error_code TrianglePass::provisionSceneActors(
        rhi::IDevice &device, const u32 count, const FenceCompletionValue completed) {
        PPR_ASSERT(not m_candidate_actors);
        if (count == 0u) {
            return {};
        }

        const auto defer = [](FenceCompletionValue) {
            return std::make_error_code(std::errc::device_or_resource_busy);
        };
        FenceWaitHook no_wait{defer};
        const auto buffers = ensureDirectPayloads_(device, count, completed, no_wait);
        if (buffers) {
            return buffers;
        }

        m_submitted_instances.reserve(count);
        m_previous_instances.reserve(count);
        m_resolved_scratch.reserve(count);
        m_actor_group_scratch.reserve(count);
        m_actor_plan_spare.m_groups.reserve(count);
        m_actor_plan_spare.m_source_indices.reserve(count);
        return {};
    }

    std::error_code TrianglePass::stageSceneActors(
        const TriangleStagedFrame &stage, const bool replace, const FenceCompletionValue completed) {
        PPR_ASSERT(not m_candidate_actors);
        if (not replace and acceptedActors() != kFenceValueNone) {
            return {};
        }

        if (replace and not stage.m_instances.empty()) {
            bool spare = false;
            for (u32 slot = 0u; slot < kPayloadRingSize; ++slot) {
                if (m_accepted_actors.m_slot != slot and slotFenceComplete(completed, m_payload_slot_values[slot])) {
                    spare = true;
                    break;
                }
            }

            if (not spare) {
                return std::make_error_code(std::errc::device_or_resource_busy);
            }
        }

        m_candidate_actors.emplace();
        m_candidate_actors->m_plan = std::move(m_actor_plan_spare);
        m_candidate_actors->m_plan.m_groups.clear();
        m_candidate_actors->m_plan.m_source_indices.clear();
        m_candidate_actors->m_plan.m_payload_count = 0u;
        std::swap(m_previous_instances, m_submitted_instances);
        m_submitted_instances.clear();
        if (replace) {
            PPR_RETURN_ERROR_ON_FAIL(TrianglePass, applyStagedFrame(stage));
        }

        return {};
    }

    void TrianglePass::notifySceneActorsResolved() noexcept {
        m_resolved_actor_generation = acceptedActors();
    }

    void TrianglePass::discardSceneActors() noexcept {
        if (m_candidate_actors) {
            std::swap(m_previous_instances, m_submitted_instances);
            m_previous_instances.clear();
            m_actor_plan_spare = std::move(m_candidate_actors->m_plan);
            m_candidate_actors.reset();
        }

        m_accepted_actors_read = false;
        m_root_slot_used = false;
    }

    void TrianglePass::invalidateSceneActors() noexcept {
        m_accepted_actors.m_generation = kFenceValueNone;
        m_resolved_actor_generation = kFenceValueNone;
    }

    std::error_code TrianglePass::applyStagedFrame(const TriangleStagedFrame &stage) {
        // The last raster's transforms are a valid baseline only after that
        // actor payload reaches reconstruction. Reordered sequences also
        // have no reliable identity match.
        bool same_sequence = m_candidate_actors.has_value() and
                             acceptedActors() != kFenceValueNone and
                             acceptedActors() == m_resolved_actor_generation and
                             stage.m_instances.size() == m_previous_instances.size();
        if (same_sequence) {
            for (std::size_t index = 0u; index < stage.m_instances.size(); ++index) {
                const auto &current = stage.m_instances[index];
                const auto &previous = m_previous_instances[index];
                if (current.m_bag != previous.m_bag or current.m_material != previous.m_material) {
                    same_sequence = false;
                    break;
                }
            }
        }

        clearInstances();
        for (std::size_t index = 0u; index < stage.m_instances.size(); ++index) {
            const SubmittedInstance &instance = stage.m_instances[index];
            PPR_RETURN_ERROR_ON_FAIL(
                TrianglePass, submitInstance(instance.m_bag, instance.m_material, instance.m_model));
            auto &submitted = m_submitted_instances.back();
            submitted.m_finish_x = instance.m_finish_x;
            submitted.m_finish_y = instance.m_finish_y;
            submitted.m_anchor_end = instance.m_anchor_end;

            if (not same_sequence) {
                continue;
            }

            // Absolute element-wise tolerance suppresses only transform noise.
            // Nonfinite differences also fail closed as moving.
            constexpr float motion_epsilon = 1.0e-5f;
            const float *const current = instance.m_model.data();
            const float *const previous = m_previous_instances[index].m_model.data();
            bool moving = instance.m_finish_x != 0.0f or instance.m_finish_y != 0.0f;
            for (u32 component = 0u; component < 16u; ++component) {
                if (not (std::abs(current[component] - previous[component]) <= motion_epsilon)) {
                    moving = true;
                    break;
                }
            }

            m_submitted_instances.back().m_moving = moving;
        }

        return default_value_v;
    }

    // Pure, CPU-only, and unit-tested without a device: batches the
    // per-instance draws that share a pipeline variant, a resolved buffer pair,
    // and an identical geometry range, then assigns each group a contiguous
    // payload interval.
    Expected<TrianglePass::DrawPlan> TrianglePass::planDraws(const std::span<const ResolvedInstance> instances) {
        DrawPlan plan{};
        Array<u32> groups_by_source{};
        planDrawsInto_(instances, plan, groups_by_source);
        return plan;
    }

    void TrianglePass::planDrawsInto_(
        const std::span<const ResolvedInstance> instances, DrawPlan &plan, Array<u32> &groups_by_source) {
        plan.m_groups.clear();
        plan.m_payload_count = 0u;
        groups_by_source.clear();

        for (std::size_t index = 0u; index < instances.size(); ++index) {
            const ResolvedInstance &instance = instances[index];
            if (instance.m_count == 0u) {
                groups_by_source.push_back(std::numeric_limits<u32>::max());
                continue;
            }

            DrawGroup *group = nullptr;
            for (DrawGroup &candidate: plan.m_groups) {
                if (candidate.m_variant == instance.m_variant and
                    candidate.m_vertex_buffer == instance.m_vertex_buffer and
                    candidate.m_index_buffer == instance.m_index_buffer and
                    candidate.m_vb_offset == instance.m_payload.m_vb_offset and
                    candidate.m_ib_start == instance.m_payload.m_ib_start and
                    candidate.m_count == instance.m_payload.m_index_count and
                    candidate.m_base_vertex == instance.m_payload.m_base_vertex) {
                    group = &candidate;
                    break;
                }
            }

            if (group == nullptr) {
                plan.m_groups.push_back(
                    DrawGroup{
                        .m_variant = instance.m_variant,
                        .m_vertex_buffer = instance.m_vertex_buffer,
                        .m_index_buffer = instance.m_index_buffer,
                        .m_vb_offset = instance.m_payload.m_vb_offset,
                        .m_ib_start = instance.m_payload.m_ib_start,
                        .m_count = instance.m_payload.m_index_count,
                        .m_base_vertex = instance.m_payload.m_base_vertex,
                        .m_instance_count = 0u,
                    });
                group = &plan.m_groups.back();
            }

            groups_by_source.push_back(static_cast<u32>(group - plan.m_groups.data()));
            ++group->m_instance_count;
        }

        for (DrawGroup &group: plan.m_groups) {
            group.m_first_payload = plan.m_payload_count;
            plan.m_payload_count += group.m_instance_count;
            group.m_instance_count = 0u;
        }

        plan.m_source_indices.resize(plan.m_payload_count);
        for (u32 index = 0u; index < groups_by_source.size(); ++index) {
            const u32 group_index = groups_by_source[index];
            if (group_index != std::numeric_limits<u32>::max()) {
                auto &group = plan.m_groups[group_index];
                plan.m_source_indices[group.m_first_payload + group.m_instance_count++] = index;
            }
        }
    }

    // ------------------------------------------------------------------
    // sample-rate programs and pipeline variants
    // ------------------------------------------------------------------

    std::error_code TrianglePass::ensureSampleProgram_(
        rhi::IDevice &device, const char *const fragment_name, rhi::ComPtr<rhi::IShaderProgram> &cached_program) {
        if (cached_program) {
            return {};
        }

        PPR_RETURN_ERROR_ON_FAIL(
            TrianglePass, m_shader_module and
                                  device.hasFeature("standard-sample-locations-4") and
                                  device.hasFeature("sample-rate-shading")
                              ? std::error_code{}
                              : std::make_error_code(std::errc::not_supported));

        shader::ComPtr<slang::IEntryPoint> vertex, fragment;
        const char *const vertex_name = std::string_view{fragment_name} == "fragmentHableActor" ? "vertexHableActor"
                                                                                                : "vertexIndirectMain";
        PPR_RETURN_ERROR_ON_FAIL(TrianglePass, m_shader_module->findEntryPointByName(vertex_name, vertex.writeRef()));
        PPR_RETURN_ERROR_ON_FAIL(
            TrianglePass, m_shader_module->findEntryPointByName(fragment_name, fragment.writeRef()));

        slang::IComponentType *entries[]{vertex.get(), fragment.get()};
        rhi::ShaderProgramDesc description{};
        description.linkingStyle = rhi::LinkingStyle::SingleProgram;
        description.slangGlobalScope = m_shader_module.get();
        description.slangEntryPoints = entries;
        description.slangEntryPointCount = 2u;
        shader::Diagnose diagnostics;
        rhi::ComPtr<rhi::IShaderProgram> program;
        PPR_RETURN_ERROR_ON_FAIL(
            TrianglePass, device.createShaderProgram(description, program.writeRef(), diagnostics.writeRef()));

        cached_program = std::move(program);
        return {};
    }

    // Variant keys add two-sided culling and opaque/mask alpha to the target
    // signature and fragment program. Blend is rejected here and at pack time.
    Expected<TrianglePass::CachedVariantPipeline *> TrianglePass::pipelineFor_(
        rhi::IDevice &device, const RenderPipelineSignature &signature, const TrianglePipelineVariant variant,
        const bool scene_actors) {
        if (m_shader_program == nullptr) [[unlikely]] {
            return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
        }

        if (const std::error_code err = checkPipelineVariant(variant)) {
            PPR_LOG(
                TrianglePass, error, "pipeline variant rejected",
                {
                    {"message", err.message()},
                });
            return std::unexpected{err};
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(TrianglePass, checkRenderSignature_(device, signature));

        const auto formats = signature.colorFormats();
        const bool scene_motion = signature.hasSceneMotion();
        const bool reactive = formats.size() == 2u and formats[1] == rhi::Format::R8Unorm;
        const bool hable_actor = scene_actors and
                                 (formats.size() == 1u or scene_motion) and
                                 formats.front() == rhi::Format::RGBA16Float and
                                 signature.m_sample_count == SampleCount::x4 and
                                 signature.m_depth_stencil_format == rhi::Format::D32Float;
        auto *program = m_shader_program.get();
        if (reactive or hable_actor) {
            auto &sample_program = reactive ? m_reactive_shader_program : m_hable_actor_program;
            const char *const entry = reactive ? "fragmentReactive" : "fragmentHableActor";
            PPR_RETURN_UNEXPECTED_ON_FAIL(TrianglePass, ensureSampleProgram_(device, entry, sample_program));

            program = sample_program.get();
        }

        if (not m_render_pipeline_key.has_value() or
            static_cast<const RenderPipelineSignature &>(m_render_pipeline_key.value()) != signature) {
            PPR_LOG(TrianglePass, debug, "pipeline cache cleared on signature change");
            // Deferred release, not an immediate drop: in-flight submissions
            // may still reference every variant pipeline and root below.
            // Each entry retires once the fence passes the latest submission
            // that could reference it; reclaim runs at every render entry.
            if (not m_variant_pipelines.empty()) {
                VariantPipelineCache retired{};
                retired = std::move(m_variant_pipelines);
                m_variant_pipelines.clear();
                const FenceCompletionValue last_use = m_last_submitted_value;
                m_deferred_releases.defer(last_use, [held = std::move(retired)]() mutable { held.clear(); });
            }
            m_render_pipeline_key.reset();
        }

        const auto key = std::pair{variant, hable_actor};
        if (const auto found = m_variant_pipelines.find(key); found != m_variant_pipelines.end()) {
            return &found->second;
        }

        std::array<rhi::ColorTargetDesc, 2u> targets{};
        auto &color_target = targets[0];
        color_target.format = signature.colorFormats().front();
        color_target.enableBlend = false;

        if (reactive) {
            auto &mask = targets[1];
            mask.format = rhi::Format::R8Unorm;
            mask.enableBlend = true;
            mask.color = {rhi::BlendFactor::One, rhi::BlendFactor::One, rhi::BlendOp::Max};
            mask.alpha = mask.color;
            mask.writeMask = rhi::RenderTargetWriteMask::Red;
        } else if (scene_motion) {
            targets[1].format = formats[1];
            targets[1].writeMask = rhi::RenderTargetWriteMask::None;
        }

        rhi::RenderPipelineDesc pipeline_desc{};
        pipeline_desc.program = program;
        pipeline_desc.inputLayout = nullptr;
        pipeline_desc.primitiveTopology = rhi::PrimitiveTopology::TriangleList;
        pipeline_desc.targets = targets.data();
        pipeline_desc.targetCount = static_cast<u32>(formats.size());
        pipeline_desc.multisample.sampleCount = static_cast<u32>(signature.m_sample_count);
        pipeline_desc.multisample.sampleQuality = signature.m_sample_quality;
        pipeline_desc.depthStencil.format = signature.m_depth_stencil_format.value_or(rhi::Format::Undefined);
        // Slang RHI's RenderState only carries vertex/scissor state. Depth
        // testing and writes therefore belong to the bound pipeline object.
        pipeline_desc.depthStencil.depthTestEnable = signature.m_depth_stencil_format.has_value();
        pipeline_desc.depthStencil.depthWriteEnable = signature.m_depth_stencil_format.has_value();
        pipeline_desc.depthStencil.depthFunc = rhi::ComparisonFunc::LessEqual;
        pipeline_desc.rasterizer.cullMode = variant.m_is_two_sided ? rhi::CullMode::None : rhi::CullMode::Back;
        pipeline_desc.label = "mesh bindless pipeline";

        rhi::ComPtr<rhi::IRenderPipeline> pipeline{};
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            TrianglePass, rhi::countFrameResource(device.createRenderPipeline(pipeline_desc, pipeline.writeRef())));

        // ONE persistent ROOT shader object PER RING SLOT, built from the
        // same program as the pipeline: the 2-arg bindPipeline overload
        // downcasts its argument to a RootShaderObject, so
        // createShaderObject(type, container) — which returns a plain
        // ShaderObject — cannot back it. Rebinding a slot's object per
        // encode replaces the per-draw object the 1-arg overload used to
        // build; a frame touches only its selected slot's root.
        std::array<rhi::ComPtr<rhi::IShaderObject>, kPayloadRingSize> slot_roots{};
        std::array<rhi::ShaderCursor, kPayloadRingSize> slot_frame_cursors{};
        std::array<rhi::ShaderCursor, kPayloadRingSize> slot_draw_cursors{};
        rhi::IBuffer *const material_buffer = m_material_cache.materialBuffer();
        rhi::IBuffer *const texture_buffer = m_texture_cache.descriptorBuffer();
        if (material_buffer == nullptr or texture_buffer == nullptr) [[unlikely]] {
            return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
        }
        for (u32 slot = 0u; slot < kPayloadRingSize; ++slot) {
            // Cache-lifetime state, written ONCE per variant per slot: the
            // material and texture containers are created once per cache
            // lifetime (never re-created, their slots rewritten in place),
            // the sampler handle is stable after initialize, and each slot's
            // g_frame/g_draw ConstantBuffer sub-objects are fixed at creation.
            // Everything that varies — g_vertices/g_indices per group,
            // g_payloads per ring slot, g_draw data per draw — stays in
            // encodeGroup_.
            rhi::ComPtr<rhi::IShaderObject> root_object{};
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                TrianglePass,
                rhi::countFrameResource(device.createRootShaderObject(pipeline->getProgram(), root_object.writeRef())));

            const rhi::ShaderCursor invariant_cursor{root_object.get()};
            const rhi::ShaderCursor material_cursor = invariant_cursor["g_materials"];
            const rhi::ShaderCursor texture_cursor = invariant_cursor["g_textures"];
            const rhi::ShaderCursor sampler_cursor = invariant_cursor["g_sampler"];
            const rhi::ShaderCursor frame_field = invariant_cursor["g_frame"];
            const rhi::ShaderCursor draw_field = invariant_cursor["g_draw"];
            if (not material_cursor.isValid() or
                not texture_cursor.isValid() or
                not sampler_cursor.isValid() or
                not frame_field.isValid() or
                not draw_field.isValid()) [[unlikely]] {
                // A missing field means the pass and the shader disagree; fail
                // closed rather than write through a null cursor.
                return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
            }

            PPR_RETURN_UNEXPECTED_ON_FAIL(
                TrianglePass,
                material_cursor.setBinding(rhi::Binding(material_buffer, makeFullRange(material_buffer))));
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                TrianglePass, texture_cursor.setBinding(rhi::Binding(texture_buffer, makeFullRange(texture_buffer))));
            PPR_RETURN_UNEXPECTED_ON_FAIL(TrianglePass, sampler_cursor.setDescriptorHandle(m_sampler_handle));

            // Dereferenced ONCE here: the per-frame path then only writes
            // FrameConstants/DrawConstants through the cached cursors.
            rhi::ShaderCursor frame_cursor{};
            PPR_RETURN_UNEXPECTED_ON_FAIL(TrianglePass, frame_field.getDereferenced(frame_cursor));

            rhi::ShaderCursor draw_cursor{};
            PPR_RETURN_UNEXPECTED_ON_FAIL(TrianglePass, draw_field.getDereferenced(draw_cursor));

            slot_frame_cursors[slot] = frame_cursor;
            slot_draw_cursors[slot] = draw_cursor;
            slot_roots[slot] = std::move(root_object);
        }

        m_render_pipeline_key.emplace(signature);

        const auto [cached_variant_it, _] = m_variant_pipelines.emplace(
            key, CachedVariantPipeline{
                     .m_pipeline = std::move(pipeline),
                     .m_slot_roots = std::move(slot_roots),
                     .m_slot_frame_cursors = std::move(slot_frame_cursors),
                     .m_slot_draw_cursors = std::move(slot_draw_cursors),
                 });

        return &cached_variant_it->second;
    }

    // ------------------------------------------------------------------
    // admitted material readiness
    // ------------------------------------------------------------------

    std::error_code TrianglePass::prepare(rhi::IDevice &device, const RenderPipelineSignature &signature) {
        const hal::ProfileScope scope{"App.Pass.Triangle.Prepare"};
        PPR_RETURN_ERROR_ON_FAIL(
            TrianglePass, m_caches_ready ? std::error_code{} : std::make_error_code(std::errc::not_connected));
        PPR_RETURN_ERROR_ON_FAIL(TrianglePass, checkRenderSignature_(device, signature));

        // The supported domain is opaque/mask crossed with one/two-sided.
        // Collect only resident variants, with fixed stack storage and no
        // persistent registry. Validate the full collection before mutation.
        std::array<TrianglePipelineVariant, 4u> variants{};
        u32 variant_count = 0u;
        const auto collect = [&](const GpuMaterial &material) -> std::error_code {
            const TrianglePipelineVariant variant = variantFor_(material);
            PPR_RETURN_ERROR_ON_FAIL(TrianglePass, checkPipelineVariant(variant));

            const std::span<const TrianglePipelineVariant> admitted{variants.data(), variant_count};
            if (std::ranges::find(admitted, variant) != admitted.end()) {
                return {};
            }

            PPR_RETURN_ERROR_ON_FAIL(
                TrianglePass, variant_count < variants.size() ? std::error_code{}
                                                              : std::make_error_code(std::errc::invalid_argument));
            variants[variant_count++] = variant;
            return {};
        };

        PPR_RETURN_ERROR_ON_FAIL(TrianglePass, m_material_cache.visitMaterials(collect));

        const bool scene_actors = m_candidate_actors.has_value() or acceptedActors() != kFenceValueNone;
        for (const TrianglePipelineVariant variant: std::span{variants.data(), variant_count}) {
            const Expected<CachedVariantPipeline *> cached = pipelineFor_(device, signature, variant, scene_actors);
            PPR_RETURN_ERROR_ON_FAIL(TrianglePass, cached.has_value() ? std::error_code{} : cached.error());
        }

        return {};
    }

    // ------------------------------------------------------------------
    // direct instance encoding
    // ------------------------------------------------------------------

    // Failure contract, phase by phase. This is NOT an atomic-frame guarantee:
    //   staging  all-or-nothing. resolveInstances_ resolves every submitted
    //            instance before any encode, so a group is never half-built and
    //            one stale handle or stride mismatch fails the whole call.
    //   upload   all-or-nothing. uploadPayloads_ writes the entire compacted
    //            payload interval, or fails before any draw is encoded.
    //   encoding fail-closed PER GROUP, and a partial frame is possible. The
    //            loop returns the first group that cannot be encoded; the groups
    //            already encoded into the pass are not undone, so the submitted
    //            command list may contain a prefix of the plan. A caller that
    //            needs whole-frame atomicity must discard the pass.
    //            uploadScene keeps its own named rollback, which IS all-or-none.
    std::error_code TrianglePass::render(const DrawContext &draw_context) {
        const hal::ProfileScope scope{"App.Pass.Triangle"};
        if (not m_caches_ready) [[unlikely]] {
            return std::make_error_code(std::errc::not_connected);
        }
        // Retire replaced variant pipelines/roots even on frames that encode
        // nothing: deferred objects must not outlive their completion.
        reclaimCompleted_(draw_context.m_completed_fence_value);
        auto &resolved_instances = m_resolved_scratch;
        PPR_RETURN_ERROR_ON_FAIL(TrianglePass, resolveInstances_(resolved_instances));
        if (resolved_instances.empty()) {
            return default_value_v;
        }

        // Revision-stamped plan cache: resolve still runs every frame so a
        // stale handle fails closed, but the O(N x G) grouping is skipped
        // while the submitted sequence and its resolved inputs are unchanged.
        // The plan is camera-independent, so camera motion never invalidates.
        const DrawPlan *active_plan = nullptr;
        if (planCacheHit_(resolved_instances)) {
            active_plan = &m_cached_plan;
        } else {
            Expected<DrawPlan> plan = buildPlan_(resolved_instances);
            if (not plan.has_value()) [[unlikely]] {
                return plan.error();
            }
            updatePlanCache_(resolved_instances, *plan);
            active_plan = &m_cached_plan;
        }
        PPR_RETURN_ERROR_ON_FAIL(
            TrianglePass, uploadPayloads_(
                              draw_context.m_device, resolved_instances, *active_plan,
                              draw_context.m_completed_fence_value, draw_context.m_wait_for_fence));

        return encodePlan_(draw_context, *active_plan, m_direct_payloads[m_payload_ring_cursor].get(), false);
    }

    std::error_code TrianglePass::renderSceneActors(
        const DrawContext &context, const std::optional<ActorGeneration> released) {
        reclaimCompleted_(context.m_completed_fence_value);
        if (m_candidate_actors and not released) {
            auto &resolved = m_resolved_scratch;
            PPR_RETURN_ERROR_ON_FAIL(TrianglePass, resolveInstances_(resolved));
            if (resolved.empty()) {
                return {};
            }

            auto &candidate = *m_candidate_actors;
            planDrawsInto_(resolved, candidate.m_plan, m_actor_group_scratch);
            PPR_RETURN_ERROR_ON_FAIL(
                TrianglePass, uploadPayloads_(
                                  context.m_device, resolved, candidate.m_plan, context.m_completed_fence_value,
                                  context.m_wait_for_fence));

            candidate.m_payload = m_direct_payloads[m_payload_ring_cursor];
            candidate.m_slot = m_payload_ring_cursor;
            return encodePlan_(context, candidate.m_plan, candidate.m_payload.get(), true);
        }

        PPR_RETURN_ERROR_ON_FAIL(
            TrianglePass, acceptedActors() != kFenceValueNone and (not released or *released == acceptedActors())
                              ? std::error_code{}
                              : std::make_error_code(std::errc::operation_not_permitted));
        if (m_accepted_actors.m_plan.m_groups.empty()) {
            return {};
        }

        PPR_RETURN_ERROR_ON_FAIL(TrianglePass, selectSlot_(context.m_completed_fence_value, context.m_wait_for_fence));
        m_accepted_actors_read = true;
        return encodePlan_(context, m_accepted_actors.m_plan, m_accepted_actors.m_payload.get(), true);
    }

    std::error_code TrianglePass::encodePlan_(
        const DrawContext &draw_context, const DrawPlan &plan, rhi::IBuffer *const payload, const bool scene_actors) {
        m_root_slot_used = true;
        // Per-frame state, identical for every group: uploaded and applied
        // once, not re-done per draw.
        draw_context.m_pass.setRenderState({
            .viewports = {draw_context.m_viewport},
            .viewportCount = 1u,
            .scissorRects = {draw_context.m_scissor},
            .scissorRectCount = 1u,
            .vertexBuffers = {},
            .indexBuffer = {},
        });

        for (const DrawGroup &group: plan.m_groups) {
            PPR_RETURN_ERROR_ON_FAIL(TrianglePass, encodeGroup_(draw_context, group, payload, scene_actors));
        }
        if (not plan.m_groups.empty()) {
            ++m_encoded_plan_count;
        }
        return default_value_v;
    }

    // The planner is a pure static function over resolved instances, so it is
    // unit-testable without a device; this is the only production caller.
    Expected<TrianglePass::DrawPlan> TrianglePass::buildPlan_(const Array<ResolvedInstance> &resolved_instances) {
        if (resolved_instances.empty()) {
            return DrawPlan{};
        }
        return planDraws(std::span<const ResolvedInstance>{resolved_instances.data(), resolved_instances.size()});
    }

    namespace {
        [[nodiscard]] bool submittedEqual_(
            const TrianglePass::SubmittedInstance &lhs, const TrianglePass::SubmittedInstance &rhs) noexcept {
            if (not (lhs.m_bag == rhs.m_bag) or
                not (lhs.m_material == rhs.m_material) or
                lhs.m_finish_x != rhs.m_finish_x or
                lhs.m_finish_y != rhs.m_finish_y or
                lhs.m_anchor_end != rhs.m_anchor_end or
                lhs.m_moving != rhs.m_moving) {
                return false;
            }

            const float *const lhs_model = lhs.m_model.data();
            const float *const rhs_model = rhs.m_model.data();
            for (u32 component = 0u; component < 16u; ++component) {
                if (lhs_model[component] != rhs_model[component]) {
                    return false;
                }
            }

            return true;
        }

        // Plan-relevant equality only: variant, buffer pair, count, and the
        // resolved geometry/material/model payload. Padding is never compared.
        [[nodiscard]] bool resolvedEqual_(
            const TrianglePass::ResolvedInstance &lhs, const TrianglePass::ResolvedInstance &rhs) noexcept {
            if (not (lhs.m_variant == rhs.m_variant) or
                lhs.m_vertex_buffer != rhs.m_vertex_buffer or
                lhs.m_index_buffer != rhs.m_index_buffer or
                lhs.m_count != rhs.m_count or
                lhs.m_payload.m_vb_offset != rhs.m_payload.m_vb_offset or
                lhs.m_payload.m_ib_start != rhs.m_payload.m_ib_start or
                lhs.m_payload.m_index_count != rhs.m_payload.m_index_count or
                lhs.m_payload.m_material != rhs.m_payload.m_material or
                lhs.m_payload.m_base_vertex != rhs.m_payload.m_base_vertex or
                lhs.m_payload.m_finish_x != rhs.m_payload.m_finish_x or
                lhs.m_payload.m_finish_y != rhs.m_payload.m_finish_y or
                lhs.m_payload.m_moving != rhs.m_payload.m_moving) {
                return false;
            }

            for (u32 component = 0u; component < 16u; ++component) {
                if (lhs.m_payload.m_model[component] != rhs.m_payload.m_model[component]) {
                    return false;
                }
            }

            return true;
        }
    }

    bool TrianglePass::planCacheHit_(const Array<ResolvedInstance> &resolved_instances) const noexcept {
        if (not m_plan_cache_valid) {
            return false;
        }
        if (m_plan_submitted_key.size() != m_submitted_instances.size()) {
            return false;
        }
        for (std::size_t index = 0u; index < m_submitted_instances.size(); ++index) {
            if (not submittedEqual_(m_plan_submitted_key[index], m_submitted_instances[index])) {
                return false;
            }
        }
        if (m_plan_resolved_key.size() != resolved_instances.size()) {
            return false;
        }
        for (std::size_t index = 0u; index < resolved_instances.size(); ++index) {
            if (not resolvedEqual_(m_plan_resolved_key[index], resolved_instances[index])) {
                return false;
            }
        }
        return true;
    }

    void TrianglePass::updatePlanCache_(const Array<ResolvedInstance> &resolved_instances, const DrawPlan &plan) {
        m_plan_submitted_key.clear();
        m_plan_submitted_key.reserve(m_submitted_instances.size());
        for (const SubmittedInstance &instance: m_submitted_instances) {
            m_plan_submitted_key.push_back(instance);
        }
        m_plan_resolved_key.clear();
        m_plan_resolved_key.reserve(resolved_instances.size());
        for (const ResolvedInstance &instance: resolved_instances) {
            m_plan_resolved_key.push_back(instance);
        }
        m_cached_plan = plan;
        m_plan_cache_valid = true;
    }

    void TrianglePass::invalidatePlanCache_() noexcept {
        m_plan_submitted_key.clear();
        m_plan_resolved_key.clear();
        m_cached_plan.m_groups.clear();
        m_cached_plan.m_payload_count = 0u;
        m_plan_cache_valid = false;
    }

    void TrianglePass::notifyFrameSubmitted(const FenceCompletionValue submit_value) noexcept {
        m_last_submitted_value = submit_value;
        if (m_root_slot_used) {
            m_payload_slot_values[m_last_used_slot] = submit_value;
            m_root_slot_used = false;
        }

        if (m_accepted_actors_read) {
            m_accepted_actors.m_last_reader = submit_value;
            if (m_accepted_actors.m_slot) {
                m_payload_slot_values[*m_accepted_actors.m_slot] = submit_value;
            }

            m_accepted_actors_read = false;
        }

        if (m_candidate_actors) {
            if (m_accepted_actors.m_payload and not m_accepted_actors.m_slot) {
                m_deferred_releases.defer(
                    m_accepted_actors.m_last_reader,
                    [buffer = std::move(m_accepted_actors.m_payload)]() mutable { buffer.setNull(); });
            }

            m_actor_plan_spare = std::move(m_accepted_actors.m_plan);
            m_accepted_actors = std::move(*m_candidate_actors);
            m_accepted_actors.m_generation = submit_value;
            m_accepted_actors.m_last_reader = submit_value;
            m_candidate_actors.reset();
            // Keep the accepted transforms so B can confirm them as the
            // motion baseline for the next staged frame.
        }
    }

    void TrianglePass::reclaimCompleted_(const FenceCompletionValue completed) noexcept {
        std::ignore = m_deferred_releases.reclaim(completed);
    }

    std::error_code TrianglePass::selectSlot_(
        const FenceCompletionValue completed, FenceWaitHook &wait_for_fence, const bool write_payload) {
        const std::span<const FenceCompletionValue> values{m_payload_slot_values.data(), m_payload_slot_values.size()};
        u32 slot = selectRingSlot(completed, values, m_payload_ring_cursor);
        if (write_payload and m_accepted_actors.m_slot) {
            const auto writable = [&](const u32 index) {
                return m_accepted_actors.m_slot != index and slotFenceComplete(completed, values[index]);
            };
            const auto slots = std::views::iota(0u, kPayloadRingSize);
            const auto available = std::ranges::find_if(slots, writable);
            if (available == slots.end()) {
                return std::make_error_code(std::errc::device_or_resource_busy);
            }

            slot = *available;
        }
        if (not slotFenceComplete(completed, m_payload_slot_values[slot])) [[unlikely]] {
            // Backstop only: 3 slots vs at most 2 outstanding submissions.
            // Never overwrite early.
            PPR_RETURN_ERROR_ON_FAIL(TrianglePass, wait_for_fence(m_payload_slot_values[slot]));
        }
        m_payload_ring_cursor = slot;
        m_last_used_slot = slot;
        return default_value_v;
    }

    std::error_code TrianglePass::uploadPayloads_(
        rhi::IDevice &device, const Array<ResolvedInstance> &resolved_instances, const DrawPlan &plan,
        const FenceCompletionValue completed, FenceWaitHook &wait_for_fence) {
        PPR_RETURN_ERROR_ON_FAIL(
            TrianglePass, ensureDirectPayloads_(device, plan.m_payload_count, completed, wait_for_fence));

        // One rotation per submit onto a completion-selected slot: every
        // group encoded after this point reads the selected slot, whose last
        // use the fence has passed (or was waited out). The slot stays mapped
        // for its whole life, so there is no per-frame map/unmap pair and no
        // per-frame write-combined flush. The rotation is per render()
        // submit and assumes a SINGLE TrianglePass::render per frame
        // (backpressured by acquireNextImage); a second per-frame render
        // (e.g. a future TSR velocity/depth prepass) must revisit this —
        // move rotation to the frame boundary or grow the ring.
        PPR_RETURN_ERROR_ON_FAIL(TrianglePass, selectSlot_(completed, wait_for_fence, true));
        void *const mapped_payloads = m_direct_payload_mapped[m_payload_ring_cursor];
        if (mapped_payloads == nullptr) [[unlikely]] {
            return make_error_code(std::errc::invalid_argument);
        }

        // Compaction: each group owns a contiguous payload interval, and its
        // source indices name the resolved instances copied into it. Any source
        // index out of range is a planner bug — fail closed; no draw is encoded
        // after a failed upload, so the half-written slot is never read.
        for (const DrawGroup &group: plan.m_groups) {
            for (u32 offset = 0u; offset < group.m_instance_count; ++offset) {
                const u32 source_index = plan.m_source_indices[group.m_first_payload + offset];
                if (source_index >= resolved_instances.size()) [[unlikely]] {
                    return make_error_code(std::errc::invalid_argument);
                }

                std::memcpy(
                    static_cast<std::byte *>(mapped_payloads) +
                        static_cast<u64>(group.m_first_payload + offset) * sizeof(InstancePayload),
                    &resolved_instances[source_index].m_payload, sizeof(InstancePayload));
            }
        }
        return default_value_v;
    }

    std::error_code TrianglePass::ensureDirectPayloads_(
        rhi::IDevice &device, const u32 payload_count, const FenceCompletionValue completed,
        FenceWaitHook &wait_for_fence) {
        if (payload_count == 0u) [[unlikely]] {
            return std::make_error_code(std::errc::invalid_argument);
        }
        const u64 payload_bytes = static_cast<u64>(payload_count) * sizeof(InstancePayload);
        if (m_direct_payloads[0] != nullptr and m_direct_payload_capacity >= payload_bytes) {
            return default_value_v;
        }

        // Growth or first use: the whole ring is replaced, so the youngest
        // tracked submission must complete first (R6: growth MUST wait).
        // The wait is skipped when nothing was ever submitted, or when the
        // frame's polled completion already passes every tracked use.
        {
            const std::span<const FenceCompletionValue> values{
                m_payload_slot_values.data(), m_payload_slot_values.size()};
            const FenceCompletionValue youngest = maxSlotValue(values);
            if (youngest != kFenceValueNone and youngest > completed) {
                ++m_growth_wait_count;
                const std::error_code wait_error = wait_for_fence(youngest);
                if (wait_error == std::errc::device_or_resource_busy) {
                    // Provisioning installs a non-blocking hook; busy is the
                    // expected "drop this frame, grow later" answer, not an error.
                    return wait_error;
                }
                PPR_RETURN_ERROR_ON_FAIL(TrianglePass, wait_error);
            }
        }

        // Drop the whole ring (and unmap it, since a device is still
        // available here) before rebuilding it at the new size. The wait
        // above drained every tracked submission, so the completion array
        // restarts empty alongside the fresh buffers.
        m_accepted_actors.m_slot.reset();
        releaseDirectPayloads_(std::addressof(device));
        m_payload_slot_values.fill(kFenceValueNone);

        rhi::BufferDesc payload_desc{};
        payload_desc.size = payload_bytes;
        payload_desc.elementSize = sizeof(InstancePayload);
        payload_desc.memoryType = rhi::MemoryType::Upload;
        payload_desc.usage = rhi::BufferUsage::ShaderResource;
        payload_desc.defaultState = rhi::ResourceState::ShaderResource;
        payload_desc.label = "direct instance payloads";
        for (u32 slot = 0u; slot < kPayloadRingSize; ++slot) {
            if (const std::error_code err = make_error_code(
                    rhi::countFrameResource(
                        device.createBuffer(payload_desc, nullptr, m_direct_payloads[slot].writeRef())))) [[unlikely]] {
                releaseDirectPayloads_(std::addressof(device));
                return err;
            }
            if (const std::error_code err = make_error_code(device.mapBuffer(
                    m_direct_payloads[slot].get(), rhi::CpuAccessMode::Write,
                    std::addressof(m_direct_payload_mapped[slot])))) [[unlikely]] {
                releaseDirectPayloads_(std::addressof(device));
                return err;
            }
        }

        m_direct_payload_capacity = payload_bytes;
        return default_value_v;
    }

    void TrianglePass::releaseDirectPayloads_(rhi::IDevice *const device) noexcept {
        for (u32 slot = 0u; slot < kPayloadRingSize; ++slot) {
            if (m_direct_payloads[slot] == nullptr) {
                m_direct_payload_mapped[slot] = nullptr;
                continue;
            }

            // Unmap only when a device survived: shutdown and device loss have
            // none to ask, and leaving those buffers mapped is safe because
            // SLANG_RHI_DEBUG_ENABLE_BUFFER_MAP_VALIDATION defaults to 0, so a
            // still-mapped release does not poison the debug layer.
            if (device != nullptr) {
                std::ignore = device->unmapBuffer(m_direct_payloads[slot].get());
            }
            m_direct_payloads[slot].setNull();
            m_direct_payload_mapped[slot] = nullptr;
        }
        m_direct_payload_capacity = 0u;
        m_payload_ring_cursor = 0u;
    }

    std::error_code TrianglePass::encodeGroup_(
        const DrawContext &draw_context, const DrawGroup &group, rhi::IBuffer *const payload_buffer,
        const bool scene_actors) {
        if (group.m_instance_count == 0u) [[unlikely]] {
            return make_error_code(std::errc::invalid_argument);
        }
        rhi::IBuffer *const vertex_buffer = group.m_vertex_buffer;
        rhi::IBuffer *const index_buffer = group.m_index_buffer;
        rhi::IBuffer *const material_buffer = m_material_cache.materialBuffer();
        rhi::IBuffer *const texture_buffer = m_texture_cache.descriptorBuffer();
        if (vertex_buffer == nullptr or
            index_buffer == nullptr or
            material_buffer == nullptr or
            texture_buffer == nullptr or
            payload_buffer == nullptr) [[unlikely]] {
            return make_error_code(std::errc::invalid_argument);
        }

        // CPU↔Slang stride agreement: the bucket strides recorded at upload, the
        // payload stride, and the material stride must match the
        // StructuredBuffer element strides the shader was compiled against.
        // Fail closed — never draw with a reinterpreted buffer.
        if (vertex_buffer->getDesc().elementSize != sizeof(mesh::StaticMeshVertex) or
            index_buffer->getDesc().elementSize != sizeof(u32) or
            payload_buffer->getDesc().elementSize != sizeof(InstancePayload) or
            material_buffer->getDesc().elementSize != sizeof(GpuMaterial)) [[unlikely]] {
            PPR_LOG(
                TrianglePass, error, "bag/payload/material stride mismatch vs shader expectation",
                {
                    {"vertex_stride", vertex_buffer->getDesc().elementSize},
                    {"index_stride", index_buffer->getDesc().elementSize},
                    {"payload_stride", payload_buffer->getDesc().elementSize},
                    {"material_stride", material_buffer->getDesc().elementSize},
                });
            return make_error_code(std::errc::invalid_argument);
        }

        Expected<CachedVariantPipeline *> cached = pipelineFor_(
            draw_context.m_device, draw_context.m_render_pipeline_key, group.m_variant, scene_actors);
        if (not cached.has_value()) [[unlikely]] {
            return cached.error();
        }
        rhi::IRenderPipeline *const pipeline = (*cached)->m_pipeline.get();
        rhi::IShaderObject *const root_object = (*cached)->m_slot_roots[m_payload_ring_cursor].get();
        rhi::ShaderCursor &frame_cursor = (*cached)->m_slot_frame_cursors[m_payload_ring_cursor];
        rhi::ShaderCursor &draw_cursor = (*cached)->m_slot_draw_cursors[m_payload_ring_cursor];
        if (pipeline == nullptr or root_object == nullptr or not frame_cursor.isValid() or not draw_cursor.isValid())
            [[unlikely]] {
            return make_error_code(std::errc::invalid_argument);
        }

        // Per-slot root object: rebound as-is; the cache-lifetime bindings
        // (g_materials/g_textures/g_sampler) and this slot's g_frame cursor
        // were fixed at creation, so only the data below is written per
        // group — and only into a slot no in-flight submission reads.
        draw_context.m_pass.bindPipeline(pipeline, root_object);
        rhi::ShaderCursor shader_cursor{root_object};

        // Writes land in the g_frame sub-object's data buffer — what a draw
        // uploads — not in the root object's own buffer.
        PPR_RETURN_ERROR_ON_FAIL(TrianglePass, uploadFrameConstants_(frame_cursor));

        // SV_InstanceID is draw-local on D3D12, SPIR-V, and Metal alike, so the
        // startInstanceLocation never reaches the shader. The group's payload
        // base rides descriptor-backed g_draw instead and the draw
        // starts at instance 0; binding both would double-count the offset for
        // any non-zero base.
        const DrawConstants draw{
            .m_payload_base = group.m_first_payload,
            .m_finish_motion = scene_actors and m_accepted_actors_read ? 1u : 0u};
        PPR_RETURN_ERROR_ON_FAIL(TrianglePass, draw_cursor.setData(&draw, sizeof(draw)));

        // Full-buffer ranges via makeFullRange (never bare Binding()).
        // g_materials/g_textures/g_sampler ride the persistent root object
        // (set once at creation); geometry and payloads vary per group/frame.
        PPR_RETURN_ERROR_ON_FAIL(
            TrianglePass,
            shader_cursor["g_vertices"].setBinding(rhi::Binding(vertex_buffer, makeFullRange(vertex_buffer))));
        PPR_RETURN_ERROR_ON_FAIL(
            TrianglePass,
            shader_cursor["g_indices"].setBinding(rhi::Binding(index_buffer, makeFullRange(index_buffer))));
        PPR_RETURN_ERROR_ON_FAIL(
            TrianglePass,
            shader_cursor["g_payloads"].setBinding(rhi::Binding(payload_buffer, makeFullRange(payload_buffer))));

        draw_context.m_pass.draw({
            .vertexCount = group.m_count,
            .instanceCount = group.m_instance_count,
            .startInstanceLocation = 0u,
        });

        return default_value_v;
    }

    // Fail-closed resolve of every submitted instance, all-or-nothing: a stale
    // handle, a missing material, or a stride mismatch fails the whole frame
    // before anything is encoded.
    // Slice 6 abort root-cause: this array is GPA-backed BY DESIGN, never
    // mem::ScratchPad. It grows geometrically with submitted instance count
    // (100 agents x capsules + up-to-256-pt path quads + borders = thousands
    // of entries), while ScratchPad is Arena<SmallPage> with a 32752 B usable
    // slab ceiling — any single request above that aborts in LocalCache
    // require (noexcept -> terminate -> silent exit 3). Lifetime is unchanged:
    // the array is per-render() scratch, so GPA frees on scope destruction
    // exactly where the arena scope would have restored. Per-frame heap churn
    // is accepted over incorrectness; no hard cap (dropping instances would
    // change rendered output).
    std::error_code TrianglePass::resolveInstances_(Array<ResolvedInstance> &resolved) const {
        resolved.clear();

        for (const SubmittedInstance &instance: m_submitted_instances) {
            Expected<ResolvedInstance> resolved_instance = resolveOne_(instance);
            if (not resolved_instance.has_value()) [[unlikely]] {
                PPR_RETURN_ERROR_ON_FAIL(TrianglePass, resolved_instance.error());
            }
            if (resolved_instance->m_count == 0u) {
                continue;
            }
            resolved.push_back(*resolved_instance);
        }
        return {};
    }

    Expected<TrianglePass::ResolvedInstance> TrianglePass::resolveOne_(const SubmittedInstance &instance) const {
        Expected<ResolvedBag> bag = m_bag_cache.resolveForDraw(instance.m_bag);
        if (not bag.has_value()) [[unlikely]] {
            return std::unexpected{bag.error()};
        }

        Expected<GpuMaterial> gpu = m_material_cache.material(instance.m_material);
        if (not gpu.has_value()) [[unlikely]] {
            return std::unexpected{gpu.error()};
        }

        Expected<u32> material_slot = m_material_cache.materialIndex(instance.m_material);
        if (not material_slot.has_value()) [[unlikely]] {
            return std::unexpected{material_slot.error()};
        }
        if (bag->m_vertex_buffer->getDesc().elementSize != sizeof(mesh::StaticMeshVertex) or
            m_material_cache.materialBuffer() == nullptr or
            m_material_cache.materialBuffer()->getDesc().elementSize != sizeof(GpuMaterial)) [[unlikely]] {
            PPR_LOG(TrianglePass, error, "bag/material stride mismatch vs shader expectation", {});
            return std::unexpected{make_error_code(std::errc::invalid_argument)};
        }

        // Plain-array boundary copy (P1 verdict): mango float4x4 is
        // never trivially copyable, so the model crosses into the POD
        // payload component-wise; the 64 bytes match the direct path's
        // setData(&model) upload exactly (row-major, translation row 3).
        InstancePayload payload{};
        payload.m_vb_offset = bag->m_range.m_vb_offset;
        payload.m_ib_start = bag->m_range.m_ib_start;
        payload.m_index_count = bag->m_range.m_count;
        payload.m_material = *material_slot;
        payload.m_base_vertex = bag->m_range.m_base;
        payload.m_moving = (instance.m_moving ? 1u : 0u) | (instance.m_anchor_end ? 2u : 0u);
        payload.m_finish_x = instance.m_finish_x;
        payload.m_finish_y = instance.m_finish_y;
        const float *const model_data = instance.m_model.data();
        for (u32 component = 0u; component < 16u; ++component) {
            payload.m_model[component] = model_data[component];
        }

        return ResolvedInstance{
            .m_payload = payload,
            .m_variant = variantFor_(*gpu),
            .m_count = bag->m_range.m_count,
            .m_vertex_buffer = bag->m_vertex_buffer,
            .m_index_buffer = bag->m_index_buffer,
        };
    }


    // ------------------------------------------------------------------
    // teardown and resource initialization
    // ------------------------------------------------------------------

    std::error_code TrianglePass::shutdown() {
        PPR_LOG(
            TrianglePass, info, "TrianglePass shut down",
            {
                {"instances", m_submitted_instances.size()},
            });

        // Teardown order, mirroring notifyDeviceLost: cached roots first (their
        // bindings reference cache buffers and the shared sampler), then the
        // three caches, then the shared sampler they borrow
        // (m_material_cache must release its non-owning view first), then the
        // pass's own programs and buffers. Precondition (established by the
        // Editor): GPU completion was already proven idle, so no pending
        // frame can read what is released here. Deferred variant pipelines
        // drain unconditionally — after confirmed loss the objects are dead
        // either way. Slot values reset alongside the fence epoch they
        // named. Retain-first-error, best-effort.
        std::error_code first_err{};
        discardSceneActors();
        m_accepted_actors = {};
        m_resolved_actor_generation = kFenceValueNone;
        m_submitted_instances.clear();
        invalidatePlanCache_();
        m_live_scenes.clear();
        // Deferred variant pipelines drain unconditionally — the fence is
        // gone with the renderer, so nothing is worth waiting for. Slot
        // values reset alongside the fence epoch they named.
        std::ignore = m_deferred_releases.drainAll();
        m_last_submitted_value = kFenceValueNone;
        m_payload_slot_values.fill(kFenceValueNone);
        m_last_used_slot = 0u;
        m_growth_wait_count = 0u;
        m_variant_pipelines.clear();
        m_render_pipeline_key.reset();
        PPR_RETAIN_ERROR_ON_FAIL(TrianglePass, first_err, m_material_cache.shutdown());
        PPR_RETAIN_ERROR_ON_FAIL(TrianglePass, first_err, m_texture_cache.shutdown());
        PPR_RETAIN_ERROR_ON_FAIL(TrianglePass, first_err, m_bag_cache.shutdown());
        m_shared_sampler.setNull();
        m_caches_ready = false;

        m_shader_program.setNull();
        m_reactive_shader_program.setNull();
        m_hable_actor_program.setNull();
        m_shader_module = {};
        releaseDirectPayloads_(nullptr);
        m_fallback_view.setNull();
        m_fallback_texture.setNull();
        m_sampler_handle = rhi::DescriptorHandle{};
        return first_err;
    }

    std::error_code TrianglePass::notifyDeviceLost() noexcept {
        // Same order as shutdown (material → texture → bag), retain-first-error.
        // Live-scene receipts are kept: releaseScene still drains the retained
        // CPU records; only GPU-touching calls park. Programs survive device
        // loss, cached pipelines do not.
        std::error_code first_err{};
        discardSceneActors();
        m_accepted_actors = {};
        m_resolved_actor_generation = kFenceValueNone;
        m_submitted_instances.clear();
        invalidatePlanCache_();
        // Discarded outright like the Renderer and GridPass: the GPU objects
        // are gone, so nothing is in flight worth waiting for. Slot values
        // reset with the fence epoch.
        std::ignore = m_deferred_releases.drainAll();
        m_last_submitted_value = kFenceValueNone;
        m_payload_slot_values.fill(kFenceValueNone);
        m_last_used_slot = 0u;
        m_variant_pipelines.clear();
        m_render_pipeline_key.reset();
        releaseDirectPayloads_(nullptr);
        PPR_RETAIN_ERROR_ON_FAIL(TrianglePass, first_err, m_material_cache.notifyDeviceLost());
        PPR_RETAIN_ERROR_ON_FAIL(TrianglePass, first_err, m_texture_cache.notifyDeviceLost());
        PPR_RETAIN_ERROR_ON_FAIL(TrianglePass, first_err, m_bag_cache.notifyDeviceLost());
        if (not first_err) {
            m_caches_ready = false;
        }
        return first_err;
    }

    // §6 decided: NO fixed-function InputElementDesc for geometry — pure
    // StructuredBuffer fetch. Invariant state is the 1x1 white fallback texture
    // written to slot 0 of the TEXTURE descriptor heap, which is what a
    // none_v material slot resolves to; material slots themselves start
    // at 0 and are always real materials.
    std::error_code TrianglePass::createInvariantRenderState_(rhi::IDevice &device) {
        constexpr u32 kWhitePixel = 0xFFFFFFFFu;
        const rhi::SubresourceData init_data{
            .data = &kWhitePixel,
            .rowPitch = sizeof(kWhitePixel),
            .slicePitch = sizeof(kWhitePixel),
        };

        rhi::TextureDesc fallback_desc{};
        fallback_desc.type = rhi::TextureType::Texture2D;
        fallback_desc.size = {
            .width = 1u,
            .height = 1u,
            .depth = 1u,
        };
        fallback_desc.arrayLength = 1u;
        fallback_desc.mipCount = 1u;
        fallback_desc.format = rhi::Format::RGBA8Unorm;
        fallback_desc.memoryType = rhi::MemoryType::DeviceLocal;
        fallback_desc.usage = rhi::TextureUsage::ShaderResource;
        fallback_desc.defaultState = rhi::ResourceState::ShaderResource;
        fallback_desc.label = "bindless fallback white";

        PPR_RETURN_ERROR_ON_FAIL(
            TrianglePass, device.createTexture(fallback_desc, &init_data, m_fallback_texture.writeRef()));
        PPR_RETURN_ERROR_ON_FAIL(TrianglePass, m_fallback_texture->getDefaultView(m_fallback_view.writeRef()));
        PPR_RETURN_ERROR_ON_FAIL(
            TrianglePass,
            m_fallback_view->getDescriptorHandle(rhi::DescriptorHandleAccess::Read, &m_fallback_descriptor));

        return default_value_v;
    }

    std::error_code TrianglePass::createShaderProgram_(
        IShaderService &shader_service, rhi::IDevice &device, const fs::path &content_dir) {
        shader::SharedModule triangle_shader{};
        PPR_RETURN_ERROR_ON_FAIL(
            TrianglePass, shader_service.loadModuleFromFile(
                              content_dir / TEXT("shaders") / TEXT("mesh_bindless.slang"), "mesh_bindless",
                              triangle_shader.writeRef()));

        auto *const layout = triangle_shader->getLayout();
        slang::TypeLayoutReflection *draw_layout{};
        for (unsigned index = 0u; layout != nullptr and index < layout->getParameterCount(); ++index) {
            auto *const parameter = layout->getParameterByIndex(index);
            if (std::string_view{parameter->getName()} == "g_draw") {
                draw_layout = parameter->getTypeLayout()->getElementTypeLayout();
                break;
            }
        }

        PPR_RETURN_ERROR_ON_FAIL(
            TrianglePass, draw_layout != nullptr and
                                  draw_layout->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM) == sizeof(DrawConstants) and
                                  draw_layout->getFieldCount() == 4u
                              ? std::error_code{}
                              : std::make_error_code(std::errc::invalid_argument));

        constexpr std::array<std::string_view, 4> draw_fields{
            "m_payload_base", "m_finish_motion", "m_reserved1", "m_reserved2"};
        for (unsigned index = 0u; index < draw_fields.size(); ++index) {
            auto *const field = draw_layout->getFieldByIndex(index);
            auto *const type = field->getTypeLayout();
            PPR_RETURN_ERROR_ON_FAIL(
                TrianglePass, std::string_view{field->getName()} == draw_fields[index] and
                                      field->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM) == index * sizeof(u32) and
                                      type->getKind() == slang::TypeReflection::Kind::Scalar and
                                      type->getScalarType() == slang::TypeReflection::UInt32 and
                                      type->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM) == sizeof(u32)
                                  ? std::error_code{}
                                  : std::make_error_code(std::errc::invalid_argument));
        }

        shader::ComPtr<slang::IEntryPoint> vertex_ep;
        PPR_RETURN_ERROR_ON_FAIL(
            TrianglePass, triangle_shader->findEntryPointByName("vertexIndirectMain", vertex_ep.writeRef()));

        shader::ComPtr<slang::IEntryPoint> fragment_ep;
        PPR_RETURN_ERROR_ON_FAIL(
            TrianglePass, triangle_shader->findEntryPointByName("fragmentMain", fragment_ep.writeRef()));

        // One program: the payload-indexed vertex entry reads
        // g_payloads[g_draw.m_payload_base + SV_InstanceID]. The group's payload
        // base arrives through a descriptor-backed ConstantBuffer, never
        // through the draw arguments.
        slang::IComponentType *entry_points[] = {vertex_ep.get(), fragment_ep.get()};

        rhi::ShaderProgramDesc program_desc{};
        program_desc.linkingStyle = rhi::LinkingStyle::SingleProgram;
        program_desc.slangGlobalScope = triangle_shader.get();
        program_desc.slangEntryPoints = entry_points;
        program_desc.slangEntryPointCount = 2u;

        shader::Diagnose diagnostics;
        PPR_RETURN_ERROR_ON_FAIL(
            TrianglePass,
            device.createShaderProgram(program_desc, m_shader_program.writeRef(), diagnostics.writeRef()));

        m_shader_module = std::move(triangle_shader);
        return default_value_v;
    }

    std::error_code TrianglePass::uploadFrameConstants_(rhi::ShaderCursor &frame_cursor) {
        FrameConstants frame{};
        frame.m_view = m_camera_view.m_view;
        frame.m_projection = m_camera_view.m_jittered_projection;
        frame.m_view_projection = m_camera_view.m_jittered_view_projection;
        frame.m_inverse_view_projection = m_camera_view.m_invert_jittered_view_projection;
        frame.m_camera_position = float4{m_camera_view.m_origin, 1.0f}; // point promotion (w == 1).
        frame.m_viewport_size = float4{m_camera_view.m_viewport_size, 0.0f, 0.0f};

        PPR_RETURN_ERROR_ON_FAIL(TrianglePass, frame_cursor.setData(&frame, sizeof(FrameConstants)));

        return default_value_v;
    }
}
