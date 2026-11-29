module;
#include "pP/Macros.h"
#include "pP/UnitTest.h"

module engine.tests.asset;

import engine.core;
import engine.math;
import engine.app;
import engine.rhi;
import engine.shader;
import engine.image;
import engine.mesh;
import std;

#include "pP/TestImageDdsFixture.h"

// Bindless cache proofs under the shared render scope (the asset/render
// parent in Asset.Tests.cpp owns the single SharedGpu acquire): upload /
// resolve / release, capacity telemetry, overflow + wrong-thread
// fail-closed, scene coexistence, residency, plus the GPU-owned cache
// lifecycle logging leaf. One flat group: asset/render/caches.
namespace pP::tests::detail::SharedGpu {
    // ------------------------------------------------------------------
    // render caches
    // ------------------------------------------------------------------

    [[nodiscard]] safe_ptr<IRhiService> rhiService();

    [[nodiscard]] safe_ptr<IShaderService> shaderService();

    [[nodiscard]] Renderer *renderer();
} // namespace pP::tests::detail::SharedGpu

namespace pP::tests::detail::LoggingGpu {
    [[nodiscard]] Expected<image::ImageAsset> decodeBoxPng_();
} // namespace pP::tests::detail::LoggingGpu

namespace pP::tests::detail {
    namespace Gpu {
        [[nodiscard]] mesh::StaticMeshVertex quadVert(const float x, const float y) {
            mesh::StaticMeshVertex vert{};
            vert.m_position[0] = x;
            vert.m_position[1] = y;
            vert.m_position[2] = 0.0f;
            vert.m_normal[0] = 0.0f;
            vert.m_normal[1] = 0.0f;
            vert.m_normal[2] = 1.0f;
            vert.m_texcoord[0] = x + 0.5f;
            vert.m_texcoord[1] = y + 0.5f;
            vert.m_tangent[0] = 1.0f;
            vert.m_tangent[3] = -1.0f;
            vert.m_color[0] = 1.0f;
            vert.m_color[1] = 1.0f;
            vert.m_color[2] = 1.0f;
            vert.m_color[3] = 1.0f;
            return vert;
        }

        // Synthetic scenes: one quad mesh, one prim, one
        // base-color-textured material, one image ref. Distinct solid colors
        // give distinct dedup bytes; equal colors share one cache entry.
        [[nodiscard]] Expected<image::ImageAsset> solidImage_(const u8 r, const u8 g, const u8 b) {
            mem::UniqueBuffer storage = mem::UniqueBuffer::allocate(16u);
            if (const std::error_code err = storage.materialize()) [[unlikely]] {
                return std::unexpected{err};
            }
            Expected<mem::MutableBufferView> destination = storage.getMutableData();
            if (not destination.has_value()) [[unlikely]] {
                return std::unexpected{destination.error()};
            }

            for (std::size_t i = 0u; i < 16u; i += 4u) {
                (*destination)[i] = static_cast<std::byte>(r);
                (*destination)[i + 1u] = static_cast<std::byte>(g);
                (*destination)[i + 2u] = static_cast<std::byte>(b);
                (*destination)[i + 3u] = std::byte{255};
            }

            mem::SharedBuffer frozen{};
            if (const std::error_code err = storage.moveToShared(&frozen)) [[unlikely]] {
                return std::unexpected{err};
            }

            image::ImageAsset picture{};
            picture.m_width = 2u;
            picture.m_height = 2u;
            picture.m_storage = frozen;
            picture.m_subresources.push_back(
                image::ImageSubresource{
                    .m_view = frozen.subspan(0u, 16u),
                    .m_row_pitch = 8u,
                    .m_slice_pitch = 16u,
                });
            return picture;
        }

        struct SyntheticScene {
            mesh::SceneAsset m_scene;
            Array<image::ImageAsset> m_images;
        };

        [[nodiscard]] Expected<SyntheticScene> singleQuadScene_(const u8 r, const u8 g, const u8 b) {
            Expected<image::ImageAsset> image = solidImage_(r, g, b);
            if (not image.has_value()) [[unlikely]] {
                return std::unexpected{image.error()};
            }

            SyntheticScene out{};
            mesh::StaticMeshAsset mesh_asset{};
            mesh_asset.m_vertices.push_back(quadVert(-0.5f, -0.5f));
            mesh_asset.m_vertices.push_back(quadVert(0.5f, -0.5f));
            mesh_asset.m_vertices.push_back(quadVert(0.5f, 0.5f));
            mesh_asset.m_vertices.push_back(quadVert(-0.5f, 0.5f));
            for (const u32 index: {0u, 1u, 2u, 0u, 2u, 3u}) {
                mesh_asset.m_indices.push_back(index);
            }
            mesh_asset.m_primitives.push_back(
                mesh::MeshPrimitiveRange{
                    .m_start = 0u, .m_count = 6u, .m_base = 0, .m_material = mesh::MaterialAssetId{0u}});
            mesh_asset.m_flags = mesh::EMeshAttribute::position |
                                 mesh::EMeshAttribute::normal |
                                 mesh::EMeshAttribute::texcoord |
                                 mesh::EMeshAttribute::tangent |
                                 mesh::EMeshAttribute::color;

            mesh::MaterialAsset material{};
            material.m_base_color_map.m_image = mesh::ImageAssetId{0u};
            material.m_base_color_map.m_texcoord = mesh::UvSetId{0u};
            out.m_scene.m_meshes.push_back(std::move(mesh_asset));
            out.m_scene.m_materials.push_back(material);
            out.m_scene.m_images.push_back(mesh::ImageRef{});
            out.m_images.push_back(*image);
            return out;
        }


        // ------------------------------------------------------------------
        // native texture upload
        // ------------------------------------------------------------------

        [[nodiscard]] shader::SharedModule textureMipProbe_(IShaderService &shader) {
            constexpr string_literal source{R"(
                StructuredBuffer<DescriptorHandle<Texture2D<float4>>> textures;
                RWStructuredBuffer<float4> samples;
                uniform uint slot;

                [shader("compute")]
                [numthreads(4, 1, 1)]
                void probe(uint3 id : SV_DispatchThreadID) {
                    samples[id.x] = textures[slot].Load(int3(0, 0, id.x));
                }
            )"};
            shader::SharedModule module;
            PPR_TEST_ASSERT(not shader.loadModuleFromSource(
                "texture_mip_probe", "texture_mip_probe.slang", source, module.writeRef()));
            return module;
        }

        [[nodiscard]] rhi::ComPtr<rhi::IComputePipeline> textureProbePipeline_(
            rhi::IDevice &device, const shader::SharedModule &module) {
            shader::ComPtr<shader::IEntryPoint> entry;
            PPR_TEST_ASSERT(not make_error_code(module->findEntryPointByName("probe", entry.writeRef())));
            shader::IComponentType *component = entry.get();
            rhi::ShaderProgramDesc desc{};
            desc.slangGlobalScope = module.get();
            desc.slangEntryPoints = &component;
            desc.slangEntryPointCount = 1u;

            rhi::ComPtr<rhi::IShaderProgram> program;
            shader::Diagnose diagnostics;
            PPR_TEST_ASSERT(
                not make_error_code(device.createShaderProgram(desc, program.writeRef(), diagnostics.writeRef())));

            rhi::ComPtr<rhi::IComputePipeline> pipeline;
            rhi::ComputePipelineDesc compute_desc{};
            compute_desc.program = program.get();
            PPR_TEST_ASSERT(not make_error_code(device.createComputePipeline(compute_desc, pipeline.writeRef())));
            return pipeline;
        }

        [[nodiscard]] std::array<std::array<float, 4u>, 4u> readTextureMips_(
            rhi::IDevice &device, rhi::IComputePipeline &pipeline, rhi::IBuffer *const heap, const u32 slot) {
            std::array<std::array<float, 4u>, 4u> result{};
            rhi::BufferDesc desc{};
            desc.size = sizeof(result);
            desc.elementSize = sizeof(result[0u]);
            desc.usage = static_cast<rhi::BufferUsage>(
                static_cast<u32>(rhi::BufferUsage::UnorderedAccess) | static_cast<u32>(rhi::BufferUsage::CopySource));
            desc.defaultState = rhi::ResourceState::UnorderedAccess;
            rhi::ComPtr<rhi::IBuffer> samples;
            PPR_TEST_ASSERT(not make_error_code(device.createBuffer(desc, nullptr, samples.writeRef())));

            rhi::ComPtr<rhi::ICommandQueue> queue;
            PPR_TEST_ASSERT(not make_error_code(device.getQueue(rhi::QueueType::Graphics, queue.writeRef())));
            rhi::ComPtr<rhi::ICommandEncoder> encoder;
            PPR_TEST_ASSERT(not make_error_code(queue->createCommandEncoder(encoder.writeRef())));
            auto *const compute = encoder->beginComputePass();
            PPR_TEST_ASSERT(compute != nullptr);

            const rhi::ShaderCursor root{compute->bindPipeline(&pipeline)};
            PPR_TEST_ASSERT(not make_error_code(
                root["textures"].setBinding(rhi::Binding(heap, rhi::BufferRange{0u, heap->getDesc().size}))));
            PPR_TEST_ASSERT(not make_error_code(root["samples"].setBinding(rhi::Binding(samples.get()))));
            PPR_TEST_ASSERT(not make_error_code(root["slot"].setData(slot)));
            compute->dispatchCompute(1u, 1u, 1u);
            compute->end();

            rhi::ComPtr<rhi::ICommandBuffer> commands;
            PPR_TEST_ASSERT(not make_error_code(encoder->finish(commands.writeRef())));
            PPR_TEST_ASSERT(not make_error_code(queue->submit(commands)));
            PPR_TEST_ASSERT(not make_error_code(queue->waitOnHost()));
            PPR_TEST_ASSERT(not make_error_code(device.readBuffer(samples.get(), 0u, sizeof(result), result.data())));
            return result;
        }

        PPR_UNIT_TEST (cooked_texture_upload_preserves_native_formats) {
            const auto rhi = SharedGpu::rhiService();
            const auto shader = SharedGpu::shaderService();
            PPR_TEST_ASSERT(rhi.isValid() and shader.isValid());

            TrianglePass pass;
            PPR_TEST_ASSERT(not pass.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not pass.shutdown());
            };

            using Format = image::ENativeImageFormat;
            PPR_TEST_ASSERT(textureUploadFormat(Format::rgba8_linear) == rhi::Format::RGBA8Unorm);
            PPR_TEST_ASSERT(textureUploadFormat(Format::rgba8_srgb) == rhi::Format::RGBA8UnormSrgb);
            PPR_TEST_ASSERT(textureUploadFormat(Format::bc5_linear) == rhi::Format::BC5Unorm);
            PPR_TEST_ASSERT(textureUploadFormat(Format::bc7_linear) == rhi::Format::BC7Unorm);
            PPR_TEST_ASSERT(textureUploadFormat(Format::bc7_srgb) == rhi::Format::BC7UnormSrgb);

            auto &device = rhi->getDevice();
            const auto pipeline = textureProbePipeline_(device, textureMipProbe_(*shader));
            const auto head_reference = image::decodeToRgba8(
                makeDdsFixture(4u, 4u), ".dds", {}, image::EImageUsage::data);
            const auto tail_fixture = makeDdsFixture(4u, 4u, 99u, true);
            const auto tail_reference = image::decodeToRgba8(tail_fixture, ".dds", {}, image::EImageUsage::data);
            PPR_TEST_ASSERT(head_reference.has_value() and tail_reference.has_value());

            for (const auto [dxgi, format]:
                {std::pair{83u, Format::bc5_linear}, std::pair{98u, Format::bc7_linear},
                    std::pair{99u, Format::bc7_srgb}}) {
                auto bytes = makeDdsFixture(8u, 4u, dxgi == 83u ? 83u : 99u);
                setDdsFixtureWord(bytes, 128u, dxgi);
                if (dxgi == 83u) {
                    bytes[bytes.size() - 16u] = bytes[bytes.size() - 15u] = std::byte{64u};
                } else {
                    std::copy_n(tail_fixture.begin() + kDdsFixtureHeaderBytes, 16u, bytes.end() - 16);
                }

                const auto info = image::inspectEmbeddedChain(bytes, format, {});
                PPR_TEST_ASSERT(info.has_value());
                const auto chain = image::decodeEmbeddedChain(bytes, *info, *context::background());
                PPR_TEST_ASSERT(chain.has_value());

                const auto handle = pass.uploadTexture(*chain);
                PPR_TEST_ASSERT(handle.has_value());
                const auto slot = pass.textureCache().residentIndex(*handle);
                PPR_TEST_ASSERT(slot.has_value());

                const auto samples = readTextureMips_(
                    device, *pipeline, pass.textureCache().descriptorBuffer(), **slot);
                for (std::size_t level = 0u; level < samples.size(); ++level) {
                    const bool tail = level == samples.size() - 1u;
                    if (dxgi == 83u) {
                        PPR_TEST_ASSERT(std::abs(samples[level][0u] - (tail ? 64.0f : 128.0f) / 255.0f) < 0.001f);
                        PPR_TEST_ASSERT(std::abs(samples[level][1u] - 128.0f / 255.0f) < 0.001f);
                        continue;
                    }

                    const auto rgba = (tail ? tail_reference : head_reference)->m_storage.getBufferData();
                    for (std::size_t channel = 0u; channel < 4u; ++channel) {
                        float expected = static_cast<float>(std::to_integer<u8>(rgba[channel])) / 255.0f;
                        if (dxgi == 99u and channel < 3u) {
                            expected = expected <= 0.04045f ? expected / 12.92f
                                                            : std::pow((expected + 0.055f) / 1.055f, 2.4f);
                        }

                        PPR_TEST_ASSERT(std::abs(samples[level][channel] - expected) < 0.008f);
                    }
                }
            }

            auto rgba = solidImage_(32u, 64u, 96u);
            PPR_TEST_ASSERT(rgba.has_value());
            PPR_TEST_ASSERT(pass.uploadTexture(*rgba).has_value());

            rgba->m_format = Format::bc1_linear;
            const auto format = textureUploadFormat(rgba->m_format);
            PPR_TEST_ASSERT(not format and format.error() == std::errc::function_not_supported);
            const auto unsupported = pass.uploadTexture(*rgba);
            PPR_TEST_ASSERT(not unsupported and unsupported.error() == std::errc::function_not_supported);
        };

        PPR_UNIT_TEST (cooked_flat_normal_decodes_to_exact_positive_z_at_every_mip) {
            const auto rhi = SharedGpu::rhiService();
            const auto shader = SharedGpu::shaderService();
            PPR_TEST_ASSERT(rhi.isValid() and shader.isValid());

            TrianglePass pass;
            PPR_TEST_ASSERT(not pass.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not pass.shutdown());
            };

            const auto bytes = makeDdsFixture(8u, 4u, 83u);
            const auto info = image::inspectEmbeddedChain(bytes, image::ENativeImageFormat::bc5_linear, {});
            PPR_TEST_ASSERT(info.has_value() and info->m_mip_count == 4u);
            const auto chain = image::decodeEmbeddedChain(bytes, *info, *context::background());
            PPR_TEST_ASSERT(chain.has_value());
            const auto handle = pass.uploadTexture(*chain);
            PPR_TEST_ASSERT(handle.has_value());
            const auto slot = pass.textureCache().residentIndex(*handle);
            PPR_TEST_ASSERT(slot.has_value());

            shader::SharedModule module;
            PPR_TEST_ASSERT(not shader->loadModuleFromFile(
                std::filesystem::current_path() / "shaders/tests/grid_oct_probe.slang", "grid_oct_probe",
                module.writeRef()));
            auto &device = rhi->getDevice();
            const auto pipeline = textureProbePipeline_(device, module);
            const auto samples = readTextureMips_(device, *pipeline, pass.textureCache().descriptorBuffer(), **slot);
            for (const auto &sample: samples) {
                PPR_TEST_ASSERT(sample[0u] == 0.0f and sample[1u] == 0.0f and sample[2u] == 1.0f);
            }
        };

        // ------------------------------------------------------------------
        // cache lifecycle and capacity
        // ------------------------------------------------------------------

        PPR_UNIT_TEST (gpu_caches_upload_resolve_release) {
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            const auto shader = SharedGpu::shaderService();
            PPR_TEST_ASSERT(shader.isValid());
            rhi::IDevice &device = rhi->getDevice();
            PPR_TEST_ASSERT(device.hasFeature(rhi::Feature::Bindless));

            TrianglePass pass{};
            PPR_TEST_ASSERT(not pass.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not pass.shutdown());
            };

            const mesh::StaticMeshVertex quad[] = {
                quadVert(-0.5f, -0.5f), quadVert(0.5f, -0.5f), quadVert(0.5f, 0.5f), quadVert(-0.5f, 0.5f)};
            const u32 quad_idx[] = {0u, 1u, 2u, 0u, 2u, 3u};
            const Expected<TriangleBagHandle> bag0 = pass.uploadMesh(quad, quad_idx);
            PPR_TEST_ASSERT(bag0.has_value());
            PPR_TEST_ASSERT((*bag0)->isValid());
            const Expected<ResolvedBag> bag0_draw = pass.bagCache().resolveForDraw(*bag0);
            PPR_TEST_ASSERT(bag0_draw.has_value());
            PPR_TEST_ASSERT(bag0_draw->m_range.m_count == 6u);
            PPR_TEST_ASSERT(bag0_draw->m_range.m_vb_offset == 0u);
            PPR_TEST_ASSERT(bag0_draw->m_vertex_buffer != nullptr);
            PPR_TEST_ASSERT(bag0_draw->m_index_buffer != nullptr);

            const Expected<TriangleBagHandle> bag1 = pass.uploadMesh(quad, quad_idx);
            PPR_TEST_ASSERT(bag1.has_value());
            PPR_TEST_ASSERT(*bag1 != *bag0);
            PPR_TEST_ASSERT(pass.bagCache().resolveForDraw(*bag1)->m_range.m_vb_offset == 4u);

            PPR_TEST_ASSERT(not pass.bagCache().resolveForDraw(TriangleBagHandle{}).has_value());
            PPR_TEST_ASSERT(
                pass.bagCache().resolveForDraw(TriangleBagHandle{}).error() ==
                std::make_error_code(std::errc::invalid_argument));
            PPR_TEST_ASSERT(not pass.bagCache().release(*bag0));
            PPR_TEST_ASSERT(pass.bagCache().release(*bag0) == std::make_error_code(std::errc::invalid_argument));
            PPR_TEST_ASSERT(not pass.bagCache().resolveForDraw(*bag0).has_value());

            const Expected<image::ImageAsset> decoded = LoggingGpu::decodeBoxPng_();
            PPR_TEST_ASSERT(decoded.has_value());

            const Expected<TextureHandle> tex0 = pass.uploadTexture(*decoded);
            PPR_TEST_ASSERT(tex0.has_value());
            const Expected<TextureHandle> tex1 = pass.uploadTexture(*decoded);
            PPR_TEST_ASSERT(tex1.has_value());
            PPR_TEST_ASSERT(*tex1 == *tex0);
            PPR_TEST_ASSERT(pass.textureCache().residentIndex(*tex0) == pass.textureCache().residentIndex(*tex1));
            PPR_TEST_ASSERT(pass.textureCache().residentIndex(*tex0).has_value());
            PPR_TEST_ASSERT(not pass.textureCache().residentIndex(TextureHandle{}).has_value());
            PPR_TEST_ASSERT(not pass.textureCache().release(*tex0));
            PPR_TEST_ASSERT(pass.textureCache().residentIndex(*tex0).has_value());
            PPR_TEST_ASSERT(not pass.textureCache().release(*tex0));
            PPR_TEST_ASSERT(not pass.textureCache().residentIndex(*tex0).has_value());
            PPR_TEST_ASSERT(pass.textureCache().release(*tex0) == std::make_error_code(std::errc::invalid_argument));

            const Expected<TextureHandle> tex2 = pass.uploadTexture(*decoded);
            PPR_TEST_ASSERT(tex2.has_value());
            PPR_TEST_ASSERT(pass.textureCache().descriptorBuffer() != nullptr);
            PPR_TEST_ASSERT(pass.textureCache().descriptorBuffer()->getDesc().elementSize == sizeof(u64));
            PPR_TEST_ASSERT(*pass.textureCache().residentIndex(*tex2) >= 1u);
            const TextureHandle invalid_tex{};
            const TextureHandle resolved_slots[] = {*tex2, invalid_tex, invalid_tex, invalid_tex};
            const Expected<MaterialHandle> mat0 = pass.packMaterial(mesh::MaterialAsset{}, resolved_slots);
            PPR_TEST_ASSERT(mat0.has_value());
            const Expected<u32> slot0 = pass.materialCache().materialIndex(*mat0);
            PPR_TEST_ASSERT(slot0.has_value());
            PPR_TEST_ASSERT(pass.materialCache().materialBuffer() != nullptr);

            mesh::MaterialAsset blend{};
            blend.m_alpha_mode = mesh::EAlphaMode::blend;
            PPR_TEST_ASSERT(
                pass.packMaterial(blend, resolved_slots).error() ==
                std::make_error_code(std::errc::function_not_supported));
            const TextureHandle short_slots[] = {*tex2, invalid_tex, invalid_tex};
            PPR_TEST_ASSERT(
                pass.packMaterial(mesh::MaterialAsset{}, short_slots).error() ==
                std::make_error_code(std::errc::invalid_argument));

            PPR_TEST_ASSERT(not pass.submitInstance(*bag1, *mat0, float4x4::identity()));
            PPR_TEST_ASSERT(
                pass.submitInstance(TriangleBagHandle{}, *mat0, float4x4::identity()) ==
                std::make_error_code(std::errc::invalid_argument));
            PPR_TEST_ASSERT(
                pass.submitInstance(*bag1, MaterialHandle{}, float4x4::identity()) ==
                std::make_error_code(std::errc::invalid_argument));
            pass.clearInstances();
            PPR_TEST_ASSERT(not pass.textureCache().release(*tex2));
            PPR_TEST_ASSERT(not pass.materialCache().release(*mat0));
            PPR_TEST_ASSERT(not pass.bagCache().release(*bag1));
        };

        PPR_UNIT_TEST (gpu_caches_capacity_telemetry) {
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            const auto shader = SharedGpu::shaderService();
            PPR_TEST_ASSERT(shader.isValid());
            rhi::IDevice &device = rhi->getDevice();
            PPR_TEST_ASSERT(device.hasFeature(rhi::Feature::Bindless));

            PPR_TEST_ASSERT(kTriangleBagVertexCapacity == 4u * 1024u * 1024u);
            PPR_TEST_ASSERT(kTriangleBagIndexCapacity == 1u * 1024u * 1024u);
            PPR_TEST_ASSERT(kBindlessMaterialCapacity == 512u);
            PPR_TEST_ASSERT(rhi::kBindlessTextureBudget == 4096u);

            TrianglePass pass{};
            PPR_TEST_ASSERT(not pass.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not pass.shutdown());
            };

            PPR_TEST_ASSERT(pass.bagCache().vertexUsed() == 0u);
            PPR_TEST_ASSERT(pass.bagCache().vertexCapacity() == 0u);
            PPR_TEST_ASSERT(pass.bagCache().indexUsed() == 0u);
            PPR_TEST_ASSERT(pass.bagCache().indexCapacity() == 0u);
            PPR_TEST_ASSERT(pass.bagCache().rangeCount() == 0u);
            PPR_TEST_ASSERT(pass.textureCache().textureUsed() == 0u);
            PPR_TEST_ASSERT(pass.textureCache().textureBudget() == rhi::kBindlessTextureBudget);
            PPR_TEST_ASSERT(pass.textureCache().entryCount() == 0u);
            PPR_TEST_ASSERT(pass.materialCache().materialUsed() == 0u);
            PPR_TEST_ASSERT(pass.materialCache().materialCapacity() == kBindlessMaterialCapacity);
            PPR_TEST_ASSERT(pass.materialCache().entryCount() == 0u);

            const mesh::StaticMeshVertex quad[] = {
                quadVert(-0.5f, -0.5f), quadVert(0.5f, -0.5f), quadVert(0.5f, 0.5f), quadVert(-0.5f, 0.5f)};
            const u32 quad_idx[] = {0u, 1u, 2u, 0u, 2u, 3u};
            const Expected<TriangleBagHandle> bag = pass.uploadMesh(quad, quad_idx);
            PPR_TEST_ASSERT(bag.has_value());
            PPR_TEST_ASSERT(pass.bagCache().vertexUsed() == sizeof(quad));
            PPR_TEST_ASSERT(pass.bagCache().vertexCapacity() == kTriangleBagVertexCapacity);
            PPR_TEST_ASSERT(pass.bagCache().indexUsed() == sizeof(quad_idx));
            PPR_TEST_ASSERT(pass.bagCache().indexCapacity() == kTriangleBagIndexCapacity);
            PPR_TEST_ASSERT(pass.bagCache().rangeCount() == 1u);

            PPR_TEST_ASSERT(not pass.bagCache().release(*bag));
            PPR_TEST_ASSERT(pass.bagCache().rangeCount() == 0u);
            // Bump-allocated: release retires the record, bytes stay committed.
            PPR_TEST_ASSERT(pass.bagCache().vertexUsed() == sizeof(quad));
            PPR_TEST_ASSERT(pass.bagCache().indexUsed() == sizeof(quad_idx));
        };

        PPR_UNIT_TEST (gpu_caches_overflow_is_fail_closed) {
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            const auto shader = SharedGpu::shaderService();
            PPR_TEST_ASSERT(shader.isValid());
            rhi::IDevice &device = rhi->getDevice();
            PPR_TEST_ASSERT(device.hasFeature(rhi::Feature::Bindless));

            TrianglePass pass{};
            PPR_TEST_ASSERT(not pass.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not pass.shutdown());
            };

            const std::error_code kNoSpace = std::make_error_code(std::errc::no_buffer_space);
            const u32 small_idx[] = {0u, 1u, 2u};

            // One vertex upload past the 4 MiB bucket fails closed.
            const std::size_t big_vert_count = kTriangleBagVertexCapacity / sizeof(mesh::StaticMeshVertex) + 1u;
            const std::vector<mesh::StaticMeshVertex> huge_verts(big_vert_count);
            const Expected<TriangleBagHandle> vert_overflow = pass.uploadMesh(huge_verts, small_idx);
            PPR_TEST_ASSERT(not vert_overflow.has_value());
            PPR_TEST_ASSERT(vert_overflow.error() == kNoSpace);
            PPR_TEST_ASSERT(pass.bagCache().rangeCount() == 0u);

            // Small verts with index bytes past the 1 MiB bucket fail closed.
            const mesh::StaticMeshVertex one = quadVert(0.0f, 0.0f);
            const std::vector<u32> many_idx(kTriangleBagIndexCapacity / sizeof(u32) + 16u, 0u);
            const Expected<TriangleBagHandle> idx_overflow = pass.uploadMesh(
                std::span<const mesh::StaticMeshVertex>{&one, 1u}, many_idx);
            PPR_TEST_ASSERT(not idx_overflow.has_value());
            PPR_TEST_ASSERT(idx_overflow.error() == kNoSpace);
            PPR_TEST_ASSERT(pass.bagCache().rangeCount() == 0u);

            // All 512 material slots pack; the 513th fails closed.
            const TextureHandle empty_slots[] = {TextureHandle{}, TextureHandle{}, TextureHandle{}, TextureHandle{}};
            std::vector<MaterialHandle> packed{};
            for (u32 i = 0u; i < kBindlessMaterialCapacity; ++i) {
                const Expected<MaterialHandle> mat = pass.packMaterial(mesh::MaterialAsset{}, empty_slots);
                PPR_TEST_ASSERT(mat.has_value());
                packed.push_back(*mat);
            }
            PPR_TEST_ASSERT(pass.materialCache().materialUsed() == kBindlessMaterialCapacity);
            const Expected<MaterialHandle> mat_overflow = pass.packMaterial(mesh::MaterialAsset{}, empty_slots);
            PPR_TEST_ASSERT(not mat_overflow.has_value());
            PPR_TEST_ASSERT(mat_overflow.error() == kNoSpace);
            PPR_TEST_ASSERT(pass.materialCache().entryCount() == kBindlessMaterialCapacity);
            for (const MaterialHandle handle: packed) {
                PPR_TEST_ASSERT(not pass.materialCache().release(handle));
            }

            // A budget-3 cache proves the texture no_buffer_space path (slot 0
            // stays fallback-reserved, so two real uploads fill it); the
            // production budget is the 4096 constant asserted above.
            constexpr u32 kWhitePixel = 0xFFFFFFFFu;
            const rhi::SubresourceData fallback_init{
                .data = &kWhitePixel,
                .rowPitch = sizeof(kWhitePixel),
                .slicePitch = sizeof(kWhitePixel),
            };
            rhi::TextureDesc fallback_desc{};
            fallback_desc.type = rhi::TextureType::Texture2D;
            fallback_desc.size = {1u, 1u, 1u};
            fallback_desc.arrayLength = 1u;
            fallback_desc.mipCount = 1u;
            fallback_desc.format = rhi::Format::RGBA8Unorm;
            fallback_desc.memoryType = rhi::MemoryType::DeviceLocal;
            fallback_desc.usage = rhi::TextureUsage::ShaderResource;
            fallback_desc.defaultState = rhi::ResourceState::ShaderResource;
            fallback_desc.label = "overflow test fallback";
            rhi::ComPtr<rhi::ITexture> fallback_tex{};
            PPR_TEST_ASSERT(
                not make_error_code(device.createTexture(fallback_desc, &fallback_init, fallback_tex.writeRef())));
            rhi::ComPtr<rhi::ITextureView> fallback_view{};
            PPR_TEST_ASSERT(not make_error_code(fallback_tex->getDefaultView(fallback_view.writeRef())));
            rhi::DescriptorHandle fallback_dh{};
            PPR_TEST_ASSERT(not make_error_code(
                fallback_view->getDescriptorHandle(rhi::DescriptorHandleAccess::Read, &fallback_dh)));

            BindlessTextureCache small{};
            PPR_TEST_ASSERT(not small.initialize(device, 3u, fallback_dh));
            PPR_TEST_ASSERT(small.textureBudget() == 3u);
            // Distinct solid colors give distinct dedup bytes (see solidImage_).
            Expected<image::ImageAsset> decoded[] = {
                solidImage_(200u, 30u, 30u),
                solidImage_(30u, 200u, 30u),
                solidImage_(30u, 30u, 200u),
            };
            for (const Expected<image::ImageAsset> &image: decoded) {
                PPR_TEST_ASSERT(image.has_value());
            }
            const Expected<TextureHandle> tex_a = small.upload(*decoded[0]);
            PPR_TEST_ASSERT(tex_a.has_value());
            const Expected<TextureHandle> tex_b = small.upload(*decoded[1]);
            PPR_TEST_ASSERT(tex_b.has_value());
            PPR_TEST_ASSERT(small.textureUsed() == 2u);
            const Expected<TextureHandle> tex_overflow = small.upload(*decoded[2]);
            PPR_TEST_ASSERT(not tex_overflow.has_value());
            PPR_TEST_ASSERT(tex_overflow.error() == kNoSpace);
            PPR_TEST_ASSERT(small.entryCount() == 2u);
            PPR_TEST_ASSERT(not small.release(*tex_a));
            PPR_TEST_ASSERT(not small.release(*tex_b));
            PPR_TEST_ASSERT(not small.shutdown());
        };

        PPR_UNIT_TEST (gpu_caches_wrong_thread_fails_closed) {
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            const auto shader = SharedGpu::shaderService();
            PPR_TEST_ASSERT(shader.isValid());
            PPR_TEST_ASSERT(rhi->getDevice().hasFeature(rhi::Feature::Bindless));

            TrianglePass pass{};
            PPR_TEST_ASSERT(not pass.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not pass.shutdown());
            };

            const mesh::StaticMeshVertex quad[] = {
                quadVert(-0.5f, -0.5f), quadVert(0.5f, -0.5f), quadVert(0.5f, 0.5f), quadVert(-0.5f, 0.5f)};
            const u32 quad_idx[] = {0u, 1u, 2u, 0u, 2u, 3u};
            const Expected<TriangleBagHandle> bag = pass.uploadMesh(quad, quad_idx);
            PPR_TEST_ASSERT(bag.has_value());

            const Expected<image::ImageAsset> decoded = LoggingGpu::decodeBoxPng_();
            PPR_TEST_ASSERT(decoded.has_value());
            const Expected<TextureHandle> tex = pass.uploadTexture(*decoded);
            PPR_TEST_ASSERT(tex.has_value());

            struct WrongThreadOutcome {
                std::error_code m_bag_upload{};
                std::error_code m_bag_release{};
                std::error_code m_tex_upload{};
                std::error_code m_tex_release{};
                std::error_code m_mat_pack{};
            };
            WrongThreadOutcome outcome{};
            std::thread worker([&] {
                const Expected<TriangleBagHandle> worker_bag = pass.bagCache().upload(
                    std::span<const mesh::StaticMeshVertex>{quad}, std::span<const u32>{quad_idx});
                outcome.m_bag_upload = worker_bag.has_value() ? std::error_code{} : worker_bag.error();
                outcome.m_bag_release = pass.bagCache().release(*bag);
                const Expected<TextureHandle> worker_tex = pass.textureCache().upload(*decoded);
                outcome.m_tex_upload = worker_tex.has_value() ? std::error_code{} : worker_tex.error();
                outcome.m_tex_release = pass.textureCache().release(*tex);
                const Expected<MaterialHandle> worker_mat = pass.materialCache().pack(
                    mesh::MaterialAsset{}, {none_v, none_v, none_v, none_v});
                outcome.m_mat_pack = worker_mat.has_value() ? std::error_code{} : worker_mat.error();
            });
            worker.join();

            const std::error_code kNotPermitted = std::make_error_code(std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(outcome.m_bag_upload == kNotPermitted);
            PPR_TEST_ASSERT(outcome.m_bag_release == kNotPermitted);
            PPR_TEST_ASSERT(outcome.m_tex_upload == kNotPermitted);
            PPR_TEST_ASSERT(outcome.m_tex_release == kNotPermitted);
            PPR_TEST_ASSERT(outcome.m_mat_pack == kNotPermitted);

            // Fail-closed: the worker retired nothing; owner-thread state intact.
            PPR_TEST_ASSERT(pass.bagCache().resolveForDraw(*bag).has_value());
            PPR_TEST_ASSERT(pass.textureCache().residentIndex(*tex).has_value());
            PPR_TEST_ASSERT(pass.bagCache().rangeCount() == 1u);
            PPR_TEST_ASSERT(pass.textureCache().entryCount() == 1u);
            PPR_TEST_ASSERT(not pass.textureCache().release(*tex));
            PPR_TEST_ASSERT(not pass.bagCache().release(*bag));
        };

        // Two scenes coexist through ONE pass with independent
        // unload — A stays drawable while B loads/unloads beside it, and
        // unloading A leaves B drawable. Caches stay pass-owned throughout.
        PPR_UNIT_TEST (two_scenes_coexist_and_unload_independently) {
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            const auto shader = SharedGpu::shaderService();
            PPR_TEST_ASSERT(shader.isValid());
            PPR_TEST_ASSERT(rhi->getDevice().hasFeature(rhi::Feature::Bindless));

            TrianglePass pass{};
            PPR_TEST_ASSERT(not pass.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not pass.shutdown());
            };

            const Expected<SyntheticScene> scene_a = singleQuadScene_(200u, 30u, 30u);
            PPR_TEST_ASSERT(scene_a.has_value());
            const Expected<SyntheticScene> scene_b = singleQuadScene_(30u, 200u, 30u);
            PPR_TEST_ASSERT(scene_b.has_value());

            const Expected<TrianglePass::UploadedScene> up_a = pass.uploadScene(scene_a->m_scene, scene_a->m_images);
            PPR_TEST_ASSERT(up_a.has_value());
            const Expected<TrianglePass::UploadedScene> up_b = pass.uploadScene(scene_b->m_scene, scene_b->m_images);
            PPR_TEST_ASSERT(up_b.has_value());
            PPR_TEST_ASSERT(up_a->m_receipt != 0u);
            PPR_TEST_ASSERT(up_b->m_receipt != 0u);
            PPR_TEST_ASSERT(up_a->m_receipt != up_b->m_receipt);

            // Scene A renders while scene B sits beside it in the same pass.
            PPR_TEST_ASSERT(not pass.submitInstance(
                up_a->m_primitives[0].m_bag, up_a->m_primitives[0].m_material, float4x4::identity()));
            PPR_TEST_ASSERT(pass.bagCache().resolveForDraw(up_b->m_primitives[0].m_bag).has_value());
            PPR_TEST_ASSERT(pass.materialCache().material(up_b->m_primitives[0].m_material).has_value());

            // Unloading A leaves B drawable; stale A handles fail closed.
            PPR_TEST_ASSERT(not pass.releaseScene(*up_a));
            PPR_TEST_ASSERT(not pass.bagCache().resolveForDraw(up_a->m_primitives[0].m_bag).has_value());
            PPR_TEST_ASSERT(pass.bagCache().resolveForDraw(up_b->m_primitives[0].m_bag).has_value());
            PPR_TEST_ASSERT(pass.textureCache().residentIndex(up_b->m_textures[0]).has_value());
            PPR_TEST_ASSERT(pass.textureCache().residentIndex(up_b->m_textures[0]).has_value());
            pass.clearInstances();
            PPR_TEST_ASSERT(not pass.submitInstance(
                up_b->m_primitives[0].m_bag, up_b->m_primitives[0].m_material, float4x4::identity()));
            pass.clearInstances();

            PPR_TEST_ASSERT(not pass.releaseScene(*up_b));
        };

        // Identical bytes dedup to one refcounted entry — the
        // first unload retires one owner, the survivor keeps its texture.
        PPR_UNIT_TEST (two_scenes_shared_texture_survives_single_unload) {
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            const auto shader = SharedGpu::shaderService();
            PPR_TEST_ASSERT(shader.isValid());
            PPR_TEST_ASSERT(rhi->getDevice().hasFeature(rhi::Feature::Bindless));

            TrianglePass pass{};
            PPR_TEST_ASSERT(not pass.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not pass.shutdown());
            };

            const Expected<SyntheticScene> scene_a = singleQuadScene_(90u, 90u, 200u);
            PPR_TEST_ASSERT(scene_a.has_value());
            const Expected<SyntheticScene> scene_b = singleQuadScene_(90u, 90u, 200u);
            PPR_TEST_ASSERT(scene_b.has_value());

            const Expected<TrianglePass::UploadedScene> up_a = pass.uploadScene(scene_a->m_scene, scene_a->m_images);
            PPR_TEST_ASSERT(up_a.has_value());
            const Expected<TrianglePass::UploadedScene> up_b = pass.uploadScene(scene_b->m_scene, scene_b->m_images);
            PPR_TEST_ASSERT(up_b.has_value());
            PPR_TEST_ASSERT(*up_a->m_textures[0] == *up_b->m_textures[0]);
            PPR_TEST_ASSERT(pass.textureCache().entryCount() == 1u);
            PPR_TEST_ASSERT(pass.bagCache().rangeCount() == 2u);

            PPR_TEST_ASSERT(not pass.releaseScene(*up_a));
            PPR_TEST_ASSERT(pass.textureCache().residentIndex(up_b->m_textures[0]).has_value());
            PPR_TEST_ASSERT(pass.textureCache().residentIndex(up_b->m_textures[0]).has_value());
            PPR_TEST_ASSERT(pass.bagCache().resolveForDraw(up_b->m_primitives[0].m_bag).has_value());
            pass.clearInstances();
            PPR_TEST_ASSERT(not pass.submitInstance(
                up_b->m_primitives[0].m_bag, up_b->m_primitives[0].m_material, float4x4::identity()));
            pass.clearInstances();

            PPR_TEST_ASSERT(not pass.releaseScene(*up_b));
            PPR_TEST_ASSERT(not pass.textureCache().residentIndex(up_b->m_textures[0]).has_value());
            PPR_TEST_ASSERT(pass.textureCache().entryCount() == 0u);
        };

        // Scene releases are single-shot — repeats and
        // never-issued scenes fail closed without touching the caches.
        PPR_UNIT_TEST (scene_double_release_fails_closed) {
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            const auto shader = SharedGpu::shaderService();
            PPR_TEST_ASSERT(shader.isValid());
            PPR_TEST_ASSERT(rhi->getDevice().hasFeature(rhi::Feature::Bindless));

            TrianglePass pass{};
            PPR_TEST_ASSERT(not pass.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not pass.shutdown());
            };

            const std::error_code kInvalid = std::make_error_code(std::errc::invalid_argument);
            PPR_TEST_ASSERT(pass.releaseScene(TrianglePass::UploadedScene{}) == kInvalid);

            const Expected<SyntheticScene> scene_a = singleQuadScene_(200u, 200u, 30u);
            PPR_TEST_ASSERT(scene_a.has_value());
            const Expected<TrianglePass::UploadedScene> up_a = pass.uploadScene(scene_a->m_scene, scene_a->m_images);
            PPR_TEST_ASSERT(up_a.has_value());
            PPR_TEST_ASSERT(not pass.releaseScene(*up_a));
            PPR_TEST_ASSERT(pass.releaseScene(*up_a) == kInvalid);

            // Failed repeats retire nothing further: a new scene uploads,
            // draws, and releases cleanly afterwards.
            const Expected<SyntheticScene> scene_b = singleQuadScene_(30u, 30u, 30u);
            PPR_TEST_ASSERT(scene_b.has_value());
            const Expected<TrianglePass::UploadedScene> up_b = pass.uploadScene(scene_b->m_scene, scene_b->m_images);
            PPR_TEST_ASSERT(up_b.has_value());
            PPR_TEST_ASSERT(pass.bagCache().resolveForDraw(up_b->m_primitives[0].m_bag).has_value());
            PPR_TEST_ASSERT(not pass.submitInstance(
                up_b->m_primitives[0].m_bag, up_b->m_primitives[0].m_material, float4x4::identity()));
            pass.clearInstances();
            PPR_TEST_ASSERT(not pass.releaseScene(*up_b));
        };

        // Exact stride buckets: two adjacent strides coexist in separate
        // buckets with independent offsets (no hash aliasing between
        // layouts, no shared cursor).
        PPR_UNIT_TEST (gpu_caches_close_strides_coexist_in_exact_buckets) {
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            const auto shader = SharedGpu::shaderService();
            PPR_TEST_ASSERT(shader.isValid());
            PPR_TEST_ASSERT(rhi->getDevice().hasFeature(rhi::Feature::Bindless));

            TrianglePass pass{};
            PPR_TEST_ASSERT(not pass.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not pass.shutdown());
            };

            struct Stride63 {
                std::array<u8, 63> m_data{};
            };
            struct Stride64 {
                std::array<u8, 64> m_data{};
            };
            static_assert(std::is_trivially_copyable_v<Stride63>);
            static_assert(std::is_trivially_copyable_v<Stride64>);
            static_assert(sizeof(Stride63) == 63u);
            static_assert(sizeof(Stride64) == 64u);

            const std::array<Stride63, 4> verts63{};
            const std::array<Stride64, 4> verts64{};
            const u32 quad_idx[] = {0u, 1u, 2u, 0u, 2u, 3u};
            const Expected<TriangleBagHandle> bag63 = pass.bagCache().upload(
                std::span<const Stride63>{verts63}, std::span<const u32>{quad_idx});
            const Expected<TriangleBagHandle> bag64 = pass.bagCache().upload(
                std::span<const Stride64>{verts64}, std::span<const u32>{quad_idx});
            PPR_TEST_ASSERT(bag63.has_value());
            PPR_TEST_ASSERT(bag64.has_value());
            PPR_TEST_ASSERT(*bag63 != *bag64);
            PPR_TEST_ASSERT(pass.bagCache().rangeCount() == 2u);

            const Expected<ResolvedBag> draw63 = pass.bagCache().resolveForDraw(*bag63);
            const Expected<ResolvedBag> draw64 = pass.bagCache().resolveForDraw(*bag64);
            PPR_TEST_ASSERT(draw63.has_value());
            PPR_TEST_ASSERT(draw64.has_value());
            PPR_TEST_ASSERT(draw63->m_vertex_buffer != draw64->m_vertex_buffer);
            PPR_TEST_ASSERT(draw63->m_index_buffer != draw64->m_index_buffer);
            PPR_TEST_ASSERT(draw63->m_range.m_vb_offset == 0u);
            PPR_TEST_ASSERT(draw64->m_range.m_vb_offset == 0u);
            PPR_TEST_ASSERT(pass.bagCache().vertexUsed() == 4u * 63u + 4u * 64u);

            PPR_TEST_ASSERT(not pass.bagCache().release(*bag63));
            PPR_TEST_ASSERT(not pass.bagCache().release(*bag64));
        };

        // Dedup confirms by byte equality only: same dimensions with distinct
        // pixels never alias (a hash match alone never decides), while
        // identical bytes still share one refcounted entry. The outright
        // refusal branch needs a genuine 64-bit content-hash collision and is
        // not constructible here — this pins the observable half of that
        // contract.
        PPR_UNIT_TEST (gpu_caches_dedup_never_aliases_distinct_bytes) {
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            const auto shader = SharedGpu::shaderService();
            PPR_TEST_ASSERT(shader.isValid());
            PPR_TEST_ASSERT(rhi->getDevice().hasFeature(rhi::Feature::Bindless));

            TrianglePass pass{};
            PPR_TEST_ASSERT(not pass.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not pass.shutdown());
            };

            const Expected<image::ImageAsset> red = solidImage_(200u, 30u, 30u);
            const Expected<image::ImageAsset> green = solidImage_(30u, 200u, 30u);
            PPR_TEST_ASSERT(red.has_value());
            PPR_TEST_ASSERT(green.has_value());

            const Expected<TextureHandle> tex_red = pass.uploadTexture(*red);
            const Expected<TextureHandle> tex_green = pass.uploadTexture(*green);
            PPR_TEST_ASSERT(tex_red.has_value());
            PPR_TEST_ASSERT(tex_green.has_value());
            PPR_TEST_ASSERT(*tex_red != *tex_green);
            PPR_TEST_ASSERT(pass.textureCache().entryCount() == 2u);
            PPR_TEST_ASSERT(
                *pass.textureCache().residentIndex(*tex_red) != *pass.textureCache().residentIndex(*tex_green));

            const Expected<TextureHandle> tex_red_again = pass.uploadTexture(*red);
            PPR_TEST_ASSERT(tex_red_again.has_value());
            PPR_TEST_ASSERT(*tex_red_again == *tex_red);
            PPR_TEST_ASSERT(pass.textureCache().entryCount() == 2u);

            PPR_TEST_ASSERT(not pass.textureCache().release(*tex_red));
            PPR_TEST_ASSERT(not pass.textureCache().release(*tex_red_again));
            PPR_TEST_ASSERT(not pass.textureCache().release(*tex_green));
            PPR_TEST_ASSERT(pass.textureCache().entryCount() == 0u);
        };

        // Single boot (lifecycle + rebase share one device): residency state machine —
        // uninitialized → ready → device_lost → uninitialized (shutdown;
        // restart is shutdown + initialize) — plus the composed-identity ABA
        // proof (handles carry the full 32-bit generation while SparseVector
        // keeps its u32-index/u8-seed shape and GPU fields stay 4 B).
        // notifyDeviceLost is the cheap device-loss injection: GPU objects
        // drop, CPU records stay, GPU-touching ops fail closed with
        // no_such_device while release/telemetry keep working.
        PPR_UNIT_TEST (cache_residency_and_composed_identity) {
            PPR_TEST_ASSERT(sizeof(SparseHandle) == 8u);
            PPR_TEST_ASSERT(sizeof(TriangleBagHandle) == 8u);
            PPR_TEST_ASSERT(sizeof(TextureHandle) == 8u);
            PPR_TEST_ASSERT(sizeof(MaterialHandle) == 8u);
            PPR_TEST_ASSERT(sizeof(TextureBindlessIndex) == 4u);

            const std::error_code kNotConnected = std::make_error_code(std::errc::not_connected);
            const std::error_code kNoDevice = std::make_error_code(std::errc::no_such_device);
            const std::error_code kBusy = std::make_error_code(std::errc::device_or_resource_busy);
            const std::error_code kInvalid = std::make_error_code(std::errc::invalid_argument);

            // Partial init: a never-initialized cache is uninitialized —
            // notify is a no-op success, GPU ops fail not_connected.
            TriangleBagCache fresh_bag{};
            PPR_TEST_ASSERT(fresh_bag.residency() == CacheResidency::uninitialized);
            PPR_TEST_ASSERT(not fresh_bag.notifyDeviceLost());
            PPR_TEST_ASSERT(fresh_bag.residency() == CacheResidency::uninitialized);
            const mesh::StaticMeshVertex quad[] = {
                quadVert(-0.5f, -0.5f), quadVert(0.5f, -0.5f), quadVert(0.5f, 0.5f), quadVert(-0.5f, 0.5f)};
            const u32 quad_idx[] = {0u, 1u, 2u, 0u, 2u, 3u};
            PPR_TEST_ASSERT(
                fresh_bag.upload(std::span<const mesh::StaticMeshVertex>{quad}, std::span<const u32>{quad_idx})
                    .error() == kNotConnected);
            PPR_TEST_ASSERT(not fresh_bag.shutdown());

            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            const auto shader = SharedGpu::shaderService();
            PPR_TEST_ASSERT(shader.isValid());
            rhi::IDevice &device = rhi->getDevice();
            PPR_TEST_ASSERT(device.hasFeature(rhi::Feature::Bindless));

            TrianglePass pass{};
            PPR_TEST_ASSERT(not pass.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_TEST_ASSERT(pass.bagCache().residency() == CacheResidency::ready);
            PPR_TEST_ASSERT(pass.textureCache().residency() == CacheResidency::ready);
            PPR_TEST_ASSERT(pass.materialCache().residency() == CacheResidency::ready);

            // Rebase proof first (empty cache → clean slot reuse): 300
            // same-slot upload/release cycles wrap the 8-bit seed; the
            // released first handle must never revalidate.
            const Expected<TriangleBagHandle> first = pass.uploadMesh(quad, quad_idx);
            PPR_TEST_ASSERT(first.has_value());
            const TriangleBagHandle stale = *first;
            PPR_TEST_ASSERT(not pass.bagCache().release(*first));
            u32 last_generation = 0u;
            for (u32 round = 0u; round < 300u; ++round) {
                const Expected<TriangleBagHandle> cycled = pass.uploadMesh(quad, quad_idx);
                PPR_TEST_ASSERT(cycled.has_value());
                const SparseHandle identity = **cycled;
                PPR_TEST_ASSERT(identity.isValid());
                PPR_TEST_ASSERT(identity != *stale);
                PPR_TEST_ASSERT(identity.m_generation != (*stale).m_generation);
                PPR_TEST_ASSERT(identity.m_generation > last_generation);
                last_generation = identity.m_generation;
                // The stale handle never revalidates, even past the 255-cycle
                // seed wrap — generations are 32-bit monotonic, not 8-bit.
                PPR_TEST_ASSERT(pass.bagCache().resolveForDraw(stale).error() == kInvalid);
                PPR_TEST_ASSERT(pass.bagCache().release(stale) == kInvalid);
                PPR_TEST_ASSERT(not pass.bagCache().release(*cycled));
            }
            PPR_TEST_ASSERT(pass.bagCache().rangeCount() == 0u);

            // Residency flow on the same pass (in-memory image: no fixture
            // I/O on the timed path; upload validation is identical).
            const Expected<image::ImageAsset> picture = solidImage_(91u, 140u, 200u);
            PPR_TEST_ASSERT(picture.has_value());
            const Expected<TriangleBagHandle> bag0 = pass.uploadMesh(quad, quad_idx);
            PPR_TEST_ASSERT(bag0.has_value());
            const Expected<TextureHandle> tex0 = pass.uploadTexture(*picture);
            PPR_TEST_ASSERT(tex0.has_value());
            const TextureHandle no_slots[] = {TextureHandle{}, TextureHandle{}, TextureHandle{}, TextureHandle{}};
            const Expected<MaterialHandle> mat0 = pass.packMaterial(mesh::MaterialAsset{}, no_slots);
            PPR_TEST_ASSERT(mat0.has_value());
            PPR_TEST_ASSERT(pass.bagCache().resolveForDraw(*bag0).has_value());
            PPR_TEST_ASSERT(pass.textureCache().residentIndex(*tex0).has_value());
            PPR_TEST_ASSERT(pass.materialCache().materialIndex(*mat0).has_value());
            const Expected<ResolvedBag> bag0_draw = pass.bagCache().resolveForDraw(*bag0);
            PPR_TEST_ASSERT(bag0_draw.has_value());
            PPR_TEST_ASSERT(bag0_draw->m_vertex_buffer != nullptr);

            PPR_TEST_ASSERT(not pass.notifyDeviceLost());
            PPR_TEST_ASSERT(pass.bagCache().residency() == CacheResidency::device_lost);
            PPR_TEST_ASSERT(pass.textureCache().residency() == CacheResidency::device_lost);
            PPR_TEST_ASSERT(pass.materialCache().residency() == CacheResidency::device_lost);

            // Parked: pass-level uploads fail not_connected, cache-level GPU
            // ops fail no_such_device, GPU views drop to null.
            PPR_TEST_ASSERT(pass.uploadMesh(quad, quad_idx).error() == kNotConnected);
            PPR_TEST_ASSERT(
                pass.bagCache()
                    .upload(std::span<const mesh::StaticMeshVertex>{quad}, std::span<const u32>{quad_idx})
                    .error() == kNoDevice);
            PPR_TEST_ASSERT(pass.textureCache().upload(*picture).error() == kNoDevice);
            PPR_TEST_ASSERT(
                pass.materialCache().pack(mesh::MaterialAsset{}, {none_v, none_v, none_v, none_v}).error() ==
                kNoDevice);
            PPR_TEST_ASSERT(pass.bagCache().resolveForDraw(*bag0).error() == kNoDevice);
            PPR_TEST_ASSERT(pass.textureCache().residentIndex(*tex0).error() == kInvalid);
            PPR_TEST_ASSERT(not pass.textureCache().residentIndex(*tex0).has_value());
            PPR_TEST_ASSERT(pass.materialCache().materialIndex(*mat0).error() == kInvalid);
            PPR_TEST_ASSERT(pass.textureCache().descriptorBuffer() == nullptr);
            PPR_TEST_ASSERT(pass.materialCache().materialBuffer() == nullptr);

            // Retained: CPU records, counters, and release() keep working.
            PPR_TEST_ASSERT(pass.bagCache().rangeCount() == 1u);
            PPR_TEST_ASSERT(pass.textureCache().entryCount() == 1u);
            PPR_TEST_ASSERT(pass.materialCache().entryCount() == 1u);
            // Bump-allocated bytes never reclaim: first + 300 rebase cycles
            // plus the live upload stay committed after records retire.
            PPR_TEST_ASSERT(pass.bagCache().vertexUsed() == 302u * sizeof(quad));
            PPR_TEST_ASSERT(not pass.bagCache().release(*bag0));
            PPR_TEST_ASSERT(not pass.textureCache().release(*tex0));
            PPR_TEST_ASSERT(not pass.materialCache().release(*mat0));
            PPR_TEST_ASSERT(pass.bagCache().rangeCount() == 0u);
            PPR_TEST_ASSERT(pass.textureCache().entryCount() == 0u);
            PPR_TEST_ASSERT(pass.materialCache().entryCount() == 0u);

            // Idempotent notify; re-initialize while lost fails closed —
            // restart is shutdown + initialize, never in place.
            PPR_TEST_ASSERT(not pass.notifyDeviceLost());
            PPR_TEST_ASSERT(pass.bagCache().initialize(device) == kBusy);
            PPR_TEST_ASSERT(pass.materialCache().initialize(device, nullptr) == kBusy);

            // Shutdown plan clears everything; the restart plan re-initializes
            // (cache-level here — no second shader compile on the timed path;
            // the pass-level shutdown + initialize order is covered by the
            // initialize/shutdown pairs every gpu test already runs).
            PPR_TEST_ASSERT(not pass.shutdown());
            PPR_TEST_ASSERT(pass.bagCache().residency() == CacheResidency::uninitialized);
            PPR_TEST_ASSERT(pass.textureCache().residency() == CacheResidency::uninitialized);
            PPR_TEST_ASSERT(pass.materialCache().residency() == CacheResidency::uninitialized);

            TriangleBagCache restarted{};
            PPR_TEST_ASSERT(not restarted.initialize(device));
            PPR_TEST_ASSERT(restarted.residency() == CacheResidency::ready);
            const Expected<TriangleBagHandle> bag1 = restarted.upload(
                std::span<const mesh::StaticMeshVertex>{quad}, std::span<const u32>{quad_idx});
            PPR_TEST_ASSERT(bag1.has_value());
            PPR_TEST_ASSERT(restarted.resolveForDraw(*bag1).has_value());
            PPR_TEST_ASSERT(not restarted.release(*bag1));
            PPR_TEST_ASSERT(not restarted.shutdown());
            PPR_TEST_ASSERT(restarted.residency() == CacheResidency::uninitialized);
        };
    } // namespace Gpu
} // namespace pP::tests::detail

namespace pP::tests::detail {
    namespace LoggingGpu {
        struct Captured {
            Log::ELevel m_level = Log::ELevel::debug;
            std::string m_message{};
        };

        struct LogCapture {
            static inline std::vector<Captured> s_entries{};

            static void push_(const Log::Entry &entry) noexcept {
                try {
                    s_entries.push_back(
                        Captured{
                            entry.m_site.m_verbosity,
                            std::string(entry.m_message),
                        });
                } catch (...) {
                }
            }
        };

        class CaptureGuard final {
            Log::Policy m_previous_policy;
            Log::ELevel m_previous_level;

        public:
            CaptureGuard() noexcept
                : m_previous_policy(Log::setWriterPolicy(LogCapture::push_)),
                  m_previous_level(Log::setMinimumVerboseLevel(Log::ELevel::debug)) {
                LogCapture::s_entries.clear();
                Log::Once::resetForTests();
            }

            ~CaptureGuard() noexcept {
                std::ignore = Log::flush(true);
                Log::setWriterPolicy(m_previous_policy);
                Log::setMinimumVerboseLevel(m_previous_level);
            }

            CaptureGuard(const CaptureGuard &) = delete;

            CaptureGuard &operator=(const CaptureGuard &) = delete;
        };

        [[nodiscard]] u64 countAt_(const Log::ELevel level, const std::string_view needle) noexcept {
            u64 found = 0u;
            try {
                for (const Captured &entry: LogCapture::s_entries) {
                    if (entry.m_level == level and entry.m_message.find(needle) != std::string::npos) {
                        ++found;
                    }
                }
            } catch (...) {
            }
            return found;
        }

        [[nodiscard]] Expected<image::ImageAsset> decodeBoxPng_() {
            Expected<mem::SharedBuffer> mapped = mem::SharedBuffer::mapFile(
                std::filesystem::current_path() / "meshes" / "textured_box.png");
            if (not mapped.has_value()) {
                return std::unexpected{mapped.error()};
            }
            return image::decodeToRgba8(
                mapped->getBufferData(), ".png", image::ImageDecodeDesc{}, image::EImageUsage::color);
        }

        PPR_UNIT_TEST (gpu_cache_lifecycle_logs) {
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            const auto shader = SharedGpu::shaderService();
            PPR_TEST_ASSERT(shader.isValid());

            CaptureGuard capture{};
            TrianglePass pass{};
            PPR_TEST_ASSERT(not pass.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                std::ignore = pass.shutdown();
            };

            const Expected<image::ImageAsset> decoded = decodeBoxPng_();
            PPR_TEST_ASSERT(decoded.has_value());

            const Expected<TextureHandle> first = pass.textureCache().upload(*decoded);
            PPR_TEST_ASSERT(first.has_value());
            const Expected<TextureHandle> second = pass.textureCache().upload(*decoded);
            PPR_TEST_ASSERT(second.has_value());
            PPR_TEST_ASSERT(not pass.textureCache().release(*first));
            PPR_TEST_ASSERT(not pass.textureCache().release(*second));

            // Bag release logs exactly ONE line per event and calls it a
            // release, not an eviction: nothing is evicted under the
            // single-load contract.
            const mesh::StaticMeshVertex bag_quad[] = {
                {.m_position = {-0.5f, -0.5f, 0.0f},
                    .m_normal = {0.0f, 0.0f, 1.0f},
                    .m_texcoord = {0.0f, 0.0f},
                    .m_tangent = {1.0f, 0.0f, 0.0f, 1.0f},
                    .m_color = {1.0f, 1.0f, 1.0f, 1.0f}},
                {.m_position = {0.5f, -0.5f, 0.0f},
                    .m_normal = {0.0f, 0.0f, 1.0f},
                    .m_texcoord = {1.0f, 0.0f},
                    .m_tangent = {1.0f, 0.0f, 0.0f, 1.0f},
                    .m_color = {1.0f, 1.0f, 1.0f, 1.0f}},
                {.m_position = {0.5f, 0.5f, 0.0f},
                    .m_normal = {0.0f, 0.0f, 1.0f},
                    .m_texcoord = {1.0f, 1.0f},
                    .m_tangent = {1.0f, 0.0f, 0.0f, 1.0f},
                    .m_color = {1.0f, 1.0f, 1.0f, 1.0f}},
                {.m_position = {-0.5f, 0.5f, 0.0f},
                    .m_normal = {0.0f, 0.0f, 1.0f},
                    .m_texcoord = {0.0f, 1.0f},
                    .m_tangent = {1.0f, 0.0f, 0.0f, 1.0f},
                    .m_color = {1.0f, 1.0f, 1.0f, 1.0f}},
            };
            const u32 bag_idx[] = {0u, 1u, 2u, 0u, 2u, 3u};
            const Expected<TriangleBagHandle> bag = pass.uploadMesh(bag_quad, bag_idx);
            PPR_TEST_ASSERT(bag.has_value());
            PPR_TEST_ASSERT(not pass.bagCache().release(*bag));

            PPR_TEST_ASSERT(not pass.shutdown());
            std::ignore = Log::flush(true);

            // Compile-filtered severities cannot reach the capture writer.
#if PPR_LOG_LEVEL_THRESHOLD <= PPR_LOG_LEVEL_INFO
            PPR_TEST_ASSERT(countAt_(Log::ELevel::info, "shader module loaded from file") >= 1u);
            PPR_TEST_ASSERT(countAt_(Log::ELevel::info, "released texture") == 2u);
            PPR_TEST_ASSERT(countAt_(Log::ELevel::info, "TriangleBagCache released range") == 1u);
            PPR_TEST_ASSERT(countAt_(Log::ELevel::info, "TriangleBagCache shut down") == 1u);
            PPR_TEST_ASSERT(countAt_(Log::ELevel::info, "BindlessTextureCache shut down") == 1u);
            PPR_TEST_ASSERT(countAt_(Log::ELevel::info, "BindlessMaterialCache shut down") == 1u);
#else
            PPR_TEST_ASSERT(countAt_(Log::ELevel::info, "shader module loaded from file") == 0u);
            PPR_TEST_ASSERT(countAt_(Log::ELevel::info, "released texture") == 0u);
            PPR_TEST_ASSERT(countAt_(Log::ELevel::info, "TriangleBagCache released range") == 0u);
            PPR_TEST_ASSERT(countAt_(Log::ELevel::info, "TriangleBagCache shut down") == 0u);
            PPR_TEST_ASSERT(countAt_(Log::ELevel::info, "BindlessTextureCache shut down") == 0u);
            PPR_TEST_ASSERT(countAt_(Log::ELevel::info, "BindlessMaterialCache shut down") == 0u);
#endif

#if PPR_LOG_LEVEL_THRESHOLD <= PPR_LOG_LEVEL_DEBUG
            PPR_TEST_ASSERT(countAt_(Log::ELevel::debug, "texture upload dedup hit") == 1u);
            PPR_TEST_ASSERT(countAt_(Log::ELevel::debug, "texture entry retired") == 1u);
#else
            PPR_TEST_ASSERT(countAt_(Log::ELevel::debug, "texture upload dedup hit") == 0u);
            PPR_TEST_ASSERT(countAt_(Log::ELevel::debug, "texture entry retired") == 0u);
#endif
        };
    } // namespace LoggingGpu
} // namespace pP::tests::detail

namespace pP::tests {
    const UnitTest caches = UnitTest::Named("caches") / [](UnitTest::IRun &_) -> void {
        _.recurse({
            detail::Gpu::cooked_texture_upload_preserves_native_formats,
            detail::Gpu::cooked_flat_normal_decodes_to_exact_positive_z_at_every_mip,
            detail::Gpu::gpu_caches_upload_resolve_release,
            detail::Gpu::gpu_caches_capacity_telemetry,
            detail::Gpu::gpu_caches_overflow_is_fail_closed,
            detail::Gpu::gpu_caches_wrong_thread_fails_closed,
            detail::Gpu::two_scenes_coexist_and_unload_independently,
            detail::Gpu::two_scenes_shared_texture_survives_single_unload,
            detail::Gpu::scene_double_release_fails_closed,
            detail::Gpu::gpu_caches_close_strides_coexist_in_exact_buckets,
            detail::Gpu::gpu_caches_dedup_never_aliases_distinct_bytes,
            detail::Gpu::cache_residency_and_composed_identity,
            detail::LoggingGpu::gpu_cache_lifecycle_logs,
        });
    };

    const UnitTest &renderCachesTests() noexcept {
        return caches;
    }
} // namespace pP::tests
