module;
#include "pP/Macros.h"
#include "pP/UnitTest.h"

#include <mango/image/image.hpp>
#include <mango/import3d/mesh.hpp>
#include <slang.h>

module engine.tests.asset;

import engine.core;
import engine.math;
import engine.app;
import engine.rhi;
import engine.shader;
import engine.image;
import engine.mesh;
import imgui_internal;
import std;

#include "pP/TestImageMipFixture.h"
#include "pP/TestImageDdsFixture.h"
#include "pP/TestQueueGate.h"

#include "../DisplayCH.TestSupport.h"

namespace m3d = mango::import3d;

namespace pP::tests::detail::SharedGpu {
    // ------------------------------------------------------------------
    // render gates
    // ------------------------------------------------------------------

    [[nodiscard]] safe_ptr<IRhiService> rhiService();

    [[nodiscard]] safe_ptr<IShaderService> shaderService();

    [[nodiscard]] Renderer *renderer();
} // namespace pP::tests::detail::SharedGpu

namespace pP::tests::detail {
    namespace Gate {
        PPR_DEFINE_LOG_CATEGORY(GridMaterialGate, info, none)

        struct GateEditorApp : ApplicationEditor {
            TrianglePass::TriangleStagedFrame m_box{};
            std::optional<RenderFrameResult> m_last_capture_result{};
            std::shared_ptr<const SurfaceFramePixels> m_capture{};
            std::error_code m_capture_error{};
            FenceCompletionValue m_last_submission{};
            u64 m_last_ui_version{};
            std::optional<GridWorldResult> m_last_world_result{};
            std::error_code m_last_render_error{};
            ERenderFrameDrop m_last_drop_reason{};
            u32 m_capture_attempts{};
            bool m_last_presented{}, m_last_dropped{}, m_last_grid_staging_applied{};

            explicit GateEditorApp(const std::string_view name, const std::span<const char *const> argv)
                : ApplicationEditor(name, argv) {
                // Inline renderer posture: the editor flow drives
                // Renderer::renderToTexture / waitOnHost from the test
                // thread, not the render lane.
                setRenderLaneEnabled(false);
            }

            [[nodiscard]] std::error_code boot() {
                return ApplicationEditor::initialize();
            }
            [[nodiscard]] std::error_code teardown() {
                return ApplicationEditor::shutdown();
            }
            [[nodiscard]] std::error_code tick(const TimeSpan dt) {
                PPR_RETURN_ERROR_ON_FAIL(GridMaterialGate, serviceControls_());
                PPR_RETURN_ERROR_ON_FAIL(GridMaterialGate, ApplicationEditor::update(dt));
                submitTriangleStage(m_box);
                return {};
            }
            [[nodiscard]] std::error_code draw() {
                return ApplicationEditor::render();
            }

            void releaseBox(const TrianglePass::UploadedScene &uploaded) {
                // This fixture disables the lane. Revoke retained inputs on the
                // inline owner and prove completion before releasing the receipt.
                m_box.m_instances.clear();
                getGridPass().invalidateReleasedScene();
                getTrianglePass().invalidateSceneActors();
                getPostProcessPassForTest().invalidateRetainedPicture();

                PPR_TEST_ASSERT(not getRenderer().waitOnHost());
                getTrianglePass().clearInstances();
                PPR_TEST_ASSERT(not getTrianglePass().releaseScene(uploaded));
            }

            [[nodiscard]] std::error_code rearmCapture() {
                return rearmFrameCapture();
            }

            void observePriorCapture(const RenderFrameResult &result) {
                ApplicationEditor::onLaneFrameConsumed_(result);
            }

            void setCaptureEligibility(const bool eligible) noexcept {
                setFrameCaptureEligible(eligible);
            }

            void onGridWorldCompleted_(const GridWorldResult &result) override {
                m_last_world_result = result;
            }

            void onLaneFrameConsumed_(const RenderFrameResult &result) override {
                ApplicationEditor::onLaneFrameConsumed_(result);

                if (result.m_surface_capture_attempted) {
                    ++m_capture_attempts;
                    m_capture = result.m_surface_pixels;
                    m_last_capture_result = result;
                    m_capture_error = result.m_surface_capture_error;
                }

                m_last_submission = result.m_submit_value;
                m_last_ui_version = result.m_ui_font_version_applied;
                m_last_render_error = result.m_error;
                m_last_drop_reason = result.m_drop_reason;
                m_last_presented = result.m_presented;
                m_last_dropped = result.m_dropped;
                m_last_grid_staging_applied = result.m_grid_staging_applied;
            }
        };

        [[nodiscard]] std::filesystem::path gateMeshDir() {
            return std::filesystem::current_path() / "meshes" / "";
        }

        [[nodiscard]] Expected<image::ImageAsset> decodeFilePng(const std::string_view name) {
            Expected<mem::SharedBuffer> mapped = mem::SharedBuffer::mapFile(gateMeshDir() / std::string{name});
            if (not mapped.has_value()) {
                return std::unexpected{mapped.error()};
            }
            return image::decodeToRgba8(
                mapped->getBufferData(), ".png", image::ImageDecodeDesc{}, image::EImageUsage::color);
        }

        [[nodiscard]] mem::SharedBuffer gatePngBytes(
            const std::string_view name, const std::array<std::byte, 64u> &rgba) {
            const std::filesystem::path dir = std::filesystem::current_path() / "temp_gate_fixtures";
            std::error_code ec{};
            std::filesystem::create_directories(dir, ec);
            const std::filesystem::path path = dir / name;
            const mango::image::Surface surface{
                4, 4, mango::image::Format(32, mango::image::Format::UNORM, mango::image::Format::RGBA, 8, 8, 8, 8),
                16u, rgba.data()};
            if (not static_cast<bool>(surface.save(path.string()))) {
                return {};
            }
            if (Expected<mem::SharedBuffer> mapped = mem::SharedBuffer::mapFile(path); mapped.has_value()) {
                return *mapped;
            }
            return {};
        }

        [[nodiscard]] Expected<image::ImageAsset> goldenOrmFixture_(
            const std::string_view name, const std::array<u8, 3u> rgb) {
            std::array<std::byte, 64u> rgba{};
            for (std::size_t pixel = 0u; pixel < 16u; ++pixel) {
                const std::size_t offset = pixel * 4u;
                rgba[offset] = std::byte{rgb[0]};
                rgba[offset + 1u] = std::byte{rgb[1]};
                rgba[offset + 2u] = std::byte{rgb[2]};
                rgba[offset + 3u] = std::byte{255u};
            }
            const mem::SharedBuffer png = gatePngBytes(name, rgba);
            if (not png.isValid()) [[unlikely]] {
                return std::unexpected{std::make_error_code(std::errc::io_error)};
            }
            return image::decodeToRgba8(
                png.getBufferData(), ".png", image::ImageDecodeDesc{}, image::EImageUsage::data);
        }

        [[nodiscard]] CameraSnapshot gateCamera_(const float3 &eye, const float3 &target, const float2 &extent) {
            CameraSnapshot snapshot{};
            // Mango lookat takes (target, viewer, up) — not the GL order.
            snapshot.m_view = float4x4::lookat(target, eye, math::axis_y);
            snapshot.m_projection = rhi::getPerspectiveMatrix(pi_v<float> / 3.0f, extent.x / extent.y, 0.05f, 100.0f);
            snapshot.m_view_projection = snapshot.m_view * snapshot.m_projection;
            snapshot.m_jittered_projection = snapshot.m_projection;
            snapshot.m_jittered_view_projection = snapshot.m_view_projection;
            snapshot.m_invert_jittered_view_projection = inverse(snapshot.m_view_projection);

            snapshot.m_origin = eye;
            snapshot.m_viewport_size = extent;
            return snapshot;
        }

        [[nodiscard]] rhi::ITexture &targetRef_(const Expected<rhi::ComPtr<rhi::ITexture>> &target) {
            return *(*target).get();
        }

        [[nodiscard]] Expected<rhi::ComPtr<rhi::ITexture>> makeRenderTarget_(
            rhi::IDevice &device, const u32 size, const u32 height = 0u) {
            rhi::TextureDesc desc{};
            desc.type = rhi::TextureType::Texture2D;
            desc.size = {size, height != 0u ? height : size, 1u};
            desc.arrayLength = 1u;
            desc.mipCount = 1u;
            desc.format = rhi::Format::RGBA8Unorm;
            desc.memoryType = rhi::MemoryType::DeviceLocal;
            desc.usage = static_cast<rhi::TextureUsage>(
                static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::CopySource));
            desc.defaultState = rhi::ResourceState::RenderTarget;
            desc.label = "gate render target";
            rhi::ComPtr<rhi::ITexture> target{};
            if (const std::error_code err = make_error_code(device.createTexture(desc, nullptr, target.writeRef()))) {
                return std::unexpected{err};
            }
            return target;
        }

        // MSAA variant of makeRenderTarget_: sampleCount (and the matching
        // Texture2DMS type — a non-MS type with sampleCount > 1 is rejected as
        // invalid by the RHI's texture validation) is the only difference, so
        // a multisampled pass with a single-sample resolve target can be built
        // without touching the pipeline path.
        [[nodiscard]] Expected<rhi::ComPtr<rhi::ITexture>> makeMsaaTarget_(
            rhi::IDevice &device, const u32 size, const u32 sample_count, const char *const label,
            const rhi::Format format = rhi::Format::RGBA8Unorm, const u32 sample_quality = 0u) {
            rhi::TextureDesc desc{};
            desc.type = sample_count > 1u ? rhi::TextureType::Texture2DMS : rhi::TextureType::Texture2D;
            desc.size = {size, size, 1u};
            desc.arrayLength = 1u;
            desc.mipCount = 1u;
            desc.format = format;
            desc.sampleCount = sample_count;
            desc.sampleQuality = sample_quality;
            desc.memoryType = rhi::MemoryType::DeviceLocal;
            desc.usage = static_cast<rhi::TextureUsage>(
                static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::CopySource));
            desc.defaultState = rhi::ResourceState::RenderTarget;
            desc.label = label;
            rhi::ComPtr<rhi::ITexture> target{};
            if (const std::error_code err = make_error_code(device.createTexture(desc, nullptr, target.writeRef()))) {
                return std::unexpected{err};
            }
            return target;
        }

        // Axis-aligned quad facing +Z for the MSAA accept-path gate below —
        // the same geometry shape Draws::drawsQuad_ draws (that helper lives
        // in a different translation unit of this module).
        [[nodiscard]] Array<mesh::StaticMeshVertex> msaaQuad_(const float half) {
            const auto vertex = [half](const float x, const float y) {
                return mesh::StaticMeshVertex{
                    .m_position = {x, y, 0.0f},
                    .m_normal = {0.0f, 0.0f, 1.0f},
                    .m_texcoord = {(x / half) * 0.5f + 0.5f, (y / half) * 0.5f + 0.5f},
                    .m_tangent = {1.0f, 0.0f, 0.0f, 1.0f},
                    .m_color = {1.0f, 1.0f, 1.0f, 1.0f},
                };
            };
            return {vertex(-half, -half), vertex(half, -half), vertex(half, half), vertex(-half, half)};
        }

        // Wound CLOCKWISE as seen from the camera — the front face this
        // pipeline's CullMode::Back accepts (see Draws::drawsQuadIndices_).
        [[nodiscard]] Array<u32> msaaQuadIndices_() {
            return {0u, 3u, 2u, 0u, 2u, 1u};
        }

        // Untextured flat-colour material: the shader multiplies the albedo by
        // the fallback white texture, so the drawn colour is this colour under
        // the fixed light rig (see Draws::drawsColorMaterial_).
        [[nodiscard]] Expected<MaterialHandle> msaaColorMaterial_(TrianglePass &pass, const float4 &rgb) {
            mesh::MaterialAsset material{};
            material.m_base_color = float4{rgb.x, rgb.y, rgb.z, 1.0f};
            material.m_roughness = 1.0f;
            material.m_metallic = 0.0f;
            const TextureHandle none[4] = {TextureHandle{}, TextureHandle{}, TextureHandle{}, TextureHandle{}};
            return pass.packMaterial(material, none);
        }

        [[nodiscard]] Expected<rhi::ComPtr<rhi::ITexture>> makeDepthTarget_(
            rhi::IDevice &device, const u32 size, const u32 sample_count = 1u, const u32 sample_quality = 0u) {
            rhi::TextureDesc desc{};
            desc.type = sample_count > 1u ? rhi::TextureType::Texture2DMS : rhi::TextureType::Texture2D;
            desc.size = {size, size, 1u};
            desc.arrayLength = 1u;
            desc.mipCount = 1u;
            desc.format = rhi::Format::D32Float;
            desc.sampleCount = sample_count;
            desc.sampleQuality = sample_quality;
            desc.memoryType = rhi::MemoryType::DeviceLocal;
            desc.usage = rhi::TextureUsage::DepthStencil;
            desc.defaultState = rhi::ResourceState::DepthWrite;
            desc.label = "depth gate target";
            rhi::ComPtr<rhi::ITexture> target{};
            if (const std::error_code err = make_error_code(device.createTexture(desc, nullptr, target.writeRef()))) {
                return std::unexpected{err};
            }
            return target;
        }

        struct GatePixels {
            Array<std::byte> m_bytes{};
            u64 m_row_pitch = 0u;
            u32 m_size = 0u;
        };

        [[nodiscard]] double hdrChannel_(const GatePixels &pixels, u32 x, u32 y, u32 channel);

        [[nodiscard]] Expected<GatePixels> readback_(rhi::IDevice &device, rhi::ITexture &target, const u32 size) {
            shader::ComPtr<ISlangBlob> blob{};
            rhi::SubresourceLayout layout{};
            if (const std::error_code err = make_error_code(
                    device.readTexture(&target, 0u, 0u, blob.writeRef(), &layout))) {
                return std::unexpected{err};
            }
            if (blob.get() == nullptr or blob->getBufferPointer() == nullptr) {
                return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
            }
            GatePixels pixels{};
            pixels.m_row_pitch = layout.rowPitch;
            pixels.m_size = size;
            const auto *src = static_cast<const std::byte *>(blob->getBufferPointer());
            pixels.m_bytes.assign(src, src + blob->getBufferSize());
            return pixels;
        }

        [[nodiscard]] std::array<u8, 4u> gateTexel_(const GatePixels &pixels, const u32 x, const u32 y) noexcept {
            const std::size_t off = static_cast<std::size_t>(y) * static_cast<std::size_t>(pixels.m_row_pitch) +
                                    static_cast<std::size_t>(x) * 4u;
            return {
                static_cast<u8>(pixels.m_bytes[off]),
                static_cast<u8>(pixels.m_bytes[off + 1u]),
                static_cast<u8>(pixels.m_bytes[off + 2u]),
                static_cast<u8>(pixels.m_bytes[off + 3u]),
            };
        }

        // Chromatic spread kills the base-color fallback: fallback white under
        // white light is grayscale, so a spread texel proves texture binding.
        [[nodiscard]] u8 spread_(const std::array<u8, 4u> &texel) noexcept {
            const u8 hi = std::max({texel[0], texel[1], texel[2]});
            const u8 lo = std::min({texel[0], texel[1], texel[2]});
            return static_cast<u8>(hi - lo);
        }

        [[nodiscard]] u8 texelDist_(const std::array<u8, 4u> &lhs, const std::array<u8, 4u> &rhs) noexcept {
            u8 dist = 0u;
            for (u32 i = 0u; i < 3u; ++i) {
                const u8 d = lhs[i] > rhs[i] ? static_cast<u8>(lhs[i] - rhs[i]) : static_cast<u8>(rhs[i] - lhs[i]);
                dist = std::max(dist, d);
            }
            return dist;
        }

        // Build the same instance payload for direct and editor-driven draws.
        [[nodiscard]] TrianglePass::TriangleStagedFrame sceneStage_(
            const mesh::SceneAsset &scene, const TrianglePass::UploadedScene &uploaded) {
            TrianglePass::TriangleStagedFrame stage{};
            for (const mesh::SceneInstance &instance: scene.m_instances) {
                const std::size_t mesh_index = static_cast<std::size_t>(*instance.m_mesh);
                const std::size_t node_index = static_cast<std::size_t>(*instance.m_node);
                PPR_TEST_ASSERT(mesh_index < scene.m_meshes.size() and node_index < scene.m_nodes.size());

                const float4x4 world = scene.m_nodes[node_index].m_world.toMatrix();
                for (std::size_t prim_slot = 0u; prim_slot < scene.m_meshes[mesh_index].m_primitives.size();
                    ++prim_slot) {
                    const auto joined = TrianglePass::joinInstancePrim(scene, uploaded, instance, prim_slot);
                    PPR_TEST_ASSERT(joined.has_value());
                    stage.m_instances.push_back(
                        TrianglePass::SubmittedInstance{
                            .m_bag = joined->m_bag, .m_material = joined->m_material, .m_model = world});
                }
            }

            return stage;
        }

        [[nodiscard]] TrianglePass::UploadedScene uploadBox_(TrianglePass &pass, const mesh::SceneAsset &scene) {
            PPR_TEST_ASSERT(scene.m_meshes.size() == 1u and not scene.m_instances.empty());
            PPR_TEST_ASSERT(scene.m_images.size() == 1u and scene.m_images.front().m_is_file);
            const auto decoded = decodeFilePng(scene.m_images.front().m_rel_path);
            PPR_TEST_ASSERT(decoded.has_value());

            Array<image::ImageAsset> images{};
            images.push_back(*decoded);
            auto uploaded = pass.uploadScene(scene, images);
            PPR_TEST_ASSERT(uploaded.has_value());
            return std::move(*uploaded);
        }

        void checkTexturedBox_(const GatePixels &pixels) {
            const std::array<u8, 4u> center_texel = gateTexel_(pixels, 128u, 128u);
            PPR_TEST_ASSERT(spread_(center_texel) > 12u);

            // Dark-sage center (debugger-measured 38,56,46) is mid-gradient,
            // never a saturated primary: calibrate against the read-back
            // background corner (25,25,51 live) instead of a hardcoded clear
            // color. Observed dist is 31; the bar sits between readback noise
            // (<5) and signal.
            const std::array<u8, 4u> background_texel = gateTexel_(pixels, 8u, 8u);
            PPR_TEST_ASSERT(texelDist_(center_texel, background_texel) > 20u);

            u32 chromatic = 0u;
            const u32 sample_at[] = {64u, 128u, 192u};

            for (const u32 y: sample_at) {
                for (const u32 x: sample_at) {
                    if (spread_(gateTexel_(pixels, x, y)) > 10u) {
                        ++chromatic;
                    }
                }
            }

            PPR_TEST_ASSERT(chromatic >= 5u);
            PPR_TEST_ASSERT(
                texelDist_(gateTexel_(pixels, 64u, 64u), gateTexel_(pixels, 192u, 192u)) > 12u or
                texelDist_(gateTexel_(pixels, 64u, 192u), gateTexel_(pixels, 192u, 64u)) > 12u);
        }

        // Final gate: textured glTF through the bindless pass with
        // MULTI-pixel DISTINCTIVE texels — the gradient texture is chromatic
        // everywhere a base-color fallback renders grayscale.
        PPR_UNIT_TEST (bindless_textured_box_gate) {
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            const auto shader = SharedGpu::shaderService();
            PPR_TEST_ASSERT(shader.isValid());
            rhi::IDevice &device = rhi->getDevice();

            TrianglePass pass{};
            PPR_TEST_ASSERT(not pass.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not pass.shutdown());
            };

            const Expected<mesh::SceneAsset> scene = mesh::importAndConvert(gateMeshDir(), "textured_box.gltf");
            PPR_TEST_ASSERT(scene.has_value());
            const auto uploaded = uploadBox_(pass, *scene);
            PPR_TEST_ASSERT(pass.textureCache().descriptorBuffer() != nullptr);
            PPR_TEST_ASSERT(not pass.applyStagedFrame(sceneStage_(*scene, uploaded)));

            const mesh::StaticMeshAsset &mesh_asset = scene->m_meshes.front();
            const float3 center = mesh_asset.m_bounds.center();
            const float3 size = mesh_asset.m_bounds.size();
            const float max_dim = std::max({size.x, size.y, size.z});
            const float3 eye{center.x + 0.25f * max_dim, center.y + 0.2f * max_dim, center.z + 2.2f * max_dim};
            PPR_TEST_ASSERT(not pass.update(TimeSpan{}, gateCamera_(eye, center, float2{256.0f, 256.0f})));

            const Expected<rhi::ComPtr<rhi::ITexture>> target = makeRenderTarget_(device, 256u);
            PPR_TEST_ASSERT(target.has_value());
            Renderer *const p_renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(p_renderer != nullptr);
            Renderer &renderer = *p_renderer;
            PPR_TEST_ASSERT(
                not renderer.renderToTexture(targetRef_(target), {DrawSubmission{pass}}, ColorAttachmentOps{}));
            PPR_TEST_ASSERT(not renderer.waitOnHost());

            const Expected<GatePixels> pixels = readback_(device, targetRef_(target), 256u);
            PPR_TEST_ASSERT(pixels.has_value());
            checkTexturedBox_(*pixels);

            PPR_TEST_ASSERT(not pass.releaseScene(uploaded));
        };

        PPR_UNIT_TEST (triangle_depth_occlusion_gate) {
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            const auto shader = SharedGpu::shaderService();
            PPR_TEST_ASSERT(shader.isValid());
            rhi::IDevice &device = rhi->getDevice();

            TrianglePass pass{};
            PPR_TEST_ASSERT(not pass.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not pass.shutdown());
            };

            const Expected<mesh::SceneAsset> scene = mesh::importAndConvert(gateMeshDir(), "textured_box.gltf");
            PPR_TEST_ASSERT(scene.has_value());
            const Expected<image::ImageAsset> decoded = decodeFilePng("textured_box.png");
            PPR_TEST_ASSERT(decoded.has_value());
            Array<image::ImageAsset> images{};
            images.push_back(*decoded);
            const Expected<TrianglePass::UploadedScene> uploaded = pass.uploadScene(*scene, images);
            PPR_TEST_ASSERT(uploaded.has_value());
            PPR_TEST_ASSERT(not uploaded->m_primitives.empty());
            PPR_TEST_ASSERT(not scene->m_materials.empty());

            mesh::MaterialAsset green_material = scene->m_materials.front();
            green_material.m_base_color = float4{0.0f, 1.0f, 0.0f, 1.0f};
            green_material.m_metallic = 0.0f;
            green_material.m_roughness = 1.0f;
            green_material.m_base_color_map.m_image = none_v;
            mesh::MaterialAsset red_material = green_material;
            red_material.m_base_color = float4{1.0f, 0.0f, 0.0f, 1.0f};
            const TextureHandle no_texture[] = {
                TextureHandle{},
                TextureHandle{},
                TextureHandle{},
                TextureHandle{},
            };
            const Expected<MaterialHandle> green_gpu_material = pass.packMaterial(green_material, no_texture);
            PPR_TEST_ASSERT(green_gpu_material.has_value());
            const Expected<MaterialHandle> red_gpu_material = pass.packMaterial(red_material, no_texture);
            PPR_TEST_ASSERT(red_gpu_material.has_value());

            const mesh::StaticMeshAsset &mesh_asset = scene->m_meshes.front();
            const float3 center = mesh_asset.m_bounds.center();
            const float max_dim = std::max(
                {mesh_asset.m_bounds.size().x, mesh_asset.m_bounds.size().y, mesh_asset.m_bounds.size().z});
            const float3 eye{center.x, center.y, center.z + 2.5f * max_dim};
            PPR_TEST_ASSERT(not pass.update(TimeSpan{}, gateCamera_(eye, center, float2{256.0f, 256.0f})));

            pass.clearInstances();
            const TrianglePass::UploadedPrimitive &primitive = uploaded->m_primitives.front();
            const float4x4 green_transform{
                float4{1.0f, 0.0f, 0.0f, 0.0f},
                float4{0.0f, 1.0f, 0.0f, 0.0f},
                float4{0.0f, 0.0f, 1.0f, 0.0f},
                float4{0.0f, 0.0f, -0.6f * max_dim, 1.0f},
            };
            const float4x4 red_transform{
                float4{1.0f, 0.0f, 0.0f, 0.0f},
                float4{0.0f, 1.0f, 0.0f, 0.0f},
                float4{0.0f, 0.0f, 1.0f, 0.0f},
                float4{0.0f, 0.0f, 0.6f * max_dim, 1.0f},
            };
            PPR_TEST_ASSERT(not pass.submitInstance(primitive.m_bag, *red_gpu_material, red_transform));
            PPR_TEST_ASSERT(not pass.submitInstance(primitive.m_bag, *green_gpu_material, green_transform));

            const Expected<rhi::ComPtr<rhi::ITexture>> color_target = makeRenderTarget_(device, 256u);
            PPR_TEST_ASSERT(color_target.has_value());
            const Expected<rhi::ComPtr<rhi::ITexture>> depth_target = makeDepthTarget_(device, 256u);
            PPR_TEST_ASSERT(depth_target.has_value());
            const rhi::ComPtr<rhi::ITextureView> color_view = targetRef_(*color_target).getDefaultView();
            const rhi::ComPtr<rhi::ITextureView> depth_view = targetRef_(*depth_target).getDefaultView();
            rhi::RenderPassColorAttachment color_attachment{};
            color_attachment.view = color_view.get();
            rhi::RenderPassDepthStencilAttachment depth_attachment{};
            depth_attachment.view = depth_view.get();

            Renderer *const p_renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(p_renderer != nullptr);
            PPR_TEST_ASSERT(not p_renderer->render(
                string_literal{std::in_place, "triangle depth gate"},
                rhi::RenderPassDesc{
                    .colorAttachments = &color_attachment,
                    .colorAttachmentCount = 1u,
                    .depthStencilAttachment = &depth_attachment,
                },
                {DrawSubmission{pass}}));
            PPR_TEST_ASSERT(not p_renderer->waitOnHost());

            const Expected<GatePixels> pixels = readback_(device, targetRef_(*color_target), 256u);
            PPR_TEST_ASSERT(pixels.has_value());
            const std::array<u8, 4u> center_texel = gateTexel_(*pixels, 128u, 128u);
            PPR_TEST_ASSERT(center_texel[0u] > center_texel[1u] + 20u);
            PPR_TEST_ASSERT(center_texel[0u] > center_texel[2u] + 20u);

            pass.clearInstances();
            PPR_TEST_ASSERT(not pass.releaseScene(*uploaded));
            PPR_TEST_ASSERT(not pass.materialCache().release(*green_gpu_material));
            PPR_TEST_ASSERT(not pass.materialCache().release(*red_gpu_material));
        };

        PPR_UNIT_TEST (orm_golden_distinct_channels) {
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            const auto shader = SharedGpu::shaderService();
            PPR_TEST_ASSERT(shader.isValid());

            TrianglePass pass{};
            PPR_TEST_ASSERT(not pass.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not pass.shutdown());
            };

            Expected<mesh::SceneAsset> imported = mesh::importAndConvert(gateMeshDir(), "textured_box.gltf");
            PPR_TEST_ASSERT(imported.has_value());
            mesh::SceneAsset scene = std::move(*imported);
            PPR_TEST_ASSERT(scene.m_materials.size() == 1u);
            scene.m_images.clear();
            scene.m_images.push_back({});
            scene.m_images.push_back({});
            scene.m_images.push_back({});

            const Expected<image::ImageAsset> occlusion = goldenOrmFixture_("orm_occlusion_golden.png", {255u, 1u, 2u});
            const Expected<image::ImageAsset> roughness = goldenOrmFixture_("orm_roughness_golden.png", {3u, 255u, 4u});
            const Expected<image::ImageAsset> metallic = goldenOrmFixture_("orm_metallic_golden.png", {255u, 255u, 0u});
            PPR_TEST_ASSERT(occlusion.has_value());
            PPR_TEST_ASSERT(roughness.has_value());
            PPR_TEST_ASSERT(metallic.has_value());
            Array<image::ImageAsset> images{};
            images.push_back(*occlusion);
            images.push_back(*roughness);
            images.push_back(*metallic);

            mesh::MaterialAsset &material = scene.m_materials.front();
            material.m_base_color = float4{1.0f, 0.5f, 0.25f, 1.0f};
            material.m_metallic = 1.0f;
            material.m_roughness = 1.0f;
            material.m_occlusion_strength = 1.0f;
            material.m_base_color_map = {};
            material.m_normal_map = {};
            material.m_emissive_map = {};
            material.m_occlusion_map.m_image = mesh::ImageAssetId{0u};
            material.m_roughness_map.m_image = mesh::ImageAssetId{1u};
            material.m_metallic_map.m_image = mesh::ImageAssetId{2u};

            const Expected<TrianglePass::UploadedScene> uploaded = pass.uploadScene(scene, images);
            PPR_TEST_ASSERT(uploaded.has_value());
            PPR_DEFER {
                PPR_TEST_ASSERT(not pass.releaseScene(*uploaded));
            };
            PPR_TEST_ASSERT(not pass.applyStagedFrame(sceneStage_(scene, *uploaded)));

            const mesh::StaticMeshAsset &box = scene.m_meshes.front();
            const float3 center = box.m_bounds.center();
            const float3 size = box.m_bounds.size();
            const float max_dim = std::max({size.x, size.y, size.z});
            const float3 eye{center.x + 0.25f * max_dim, center.y + 0.2f * max_dim, center.z + 2.2f * max_dim};
            PPR_TEST_ASSERT(not pass.update(TimeSpan{}, gateCamera_(eye, center, float2{256.0f, 256.0f})));

            rhi::IDevice &device = rhi->getDevice();
            const Expected<rhi::ComPtr<rhi::ITexture>> target = makeRenderTarget_(device, 256u);
            PPR_TEST_ASSERT(target.has_value());
            Renderer *const p_renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(p_renderer != nullptr);
            Renderer &renderer = *p_renderer;
            PPR_TEST_ASSERT(
                not renderer.renderToTexture(targetRef_(target), {DrawSubmission{pass}}, ColorAttachmentOps{}));
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            const Expected<GatePixels> pixels = readback_(device, targetRef_(target), 256u);
            PPR_TEST_ASSERT(pixels.has_value());

            // Analytic prediction: composite (1,1,0) gives occlusion=1,
            // roughness=1 (specular killed), metallic=0, so lit =
            // albedo*(0.35+0.65*d) with d≈0.76 → (215,108,54) (debugger-read).
            // Bounds bracket that point: occlusion-wrong collapses to black,
            // metallic-wrong halves every channel, roughness-wrong adds a
            // specular lift — each breaks at least one bound below.
            const std::array<u8, 4u> center_texel = gateTexel_(*pixels, 128u, 128u);
            PPR_TEST_ASSERT(center_texel[0] > 190u and center_texel[0] < 235u);
            PPR_TEST_ASSERT(center_texel[1] > 90u and center_texel[1] < 130u);
            PPR_TEST_ASSERT(center_texel[2] > 40u and center_texel[2] < 70u);
            PPR_TEST_ASSERT(center_texel[1] + 80u < center_texel[0]);
            PPR_TEST_ASSERT(center_texel[2] + 30u < center_texel[1]);
        };

        // Tangent-w arbitration on the render gate: fixtures carry no file
        // tangents (all converted tangents are MikkTSpace-regenerated, correct
        // by construction), so the gate arbitrates with an independent
        // in-fork MikkTSpace reference + analytic prediction. Debugger verdict
        // (live): ref_tangent == (1,0,0,1) — w is 1, NOT 0, so the MikkTSpace
        // w==0 suspect is refuted. The first tilt (191,191,218) kept the
        // shaded normal facing away from the key light for BOTH w signs
        // (diffuse 0 both sides, 0.349 gray) — insensitive by construction,
        // not a render bug. The (128,255,128) tilt is bitangent-dominant, so
        // the w sign flips the lit component and ref/flip visibly differ;
        // the flat map matches the unmapped path (TBN sanity). Outcome: NO
        // inversion — file-tangent w=-w is kept, negate at convert.
        PPR_UNIT_TEST (tangent_w_render_proof) {
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            const auto shader = SharedGpu::shaderService();
            PPR_TEST_ASSERT(shader.isValid());
            rhi::IDevice &device = rhi->getDevice();

            TrianglePass pass{};
            PPR_TEST_ASSERT(not pass.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not pass.shutdown());
            };

            const Expected<mesh::SceneAsset> scene = mesh::importAndConvert(gateMeshDir(), "textured_quad.glb");
            PPR_TEST_ASSERT(scene.has_value());
            const mesh::StaticMeshAsset &quad = scene->m_meshes.front();
            PPR_TEST_ASSERT(quad.m_vertices.size() == 4u);
            PPR_TEST_ASSERT(quad.m_indices.size() == 6u);
            PPR_TEST_ASSERT(not scene->m_materials.empty());
            const mesh::MaterialAsset &quad_mat = scene->m_materials.front();

            // Independent MikkTSpace reference, straight from Mango (not
            // through the converter): soup from converted positions/normals/
            // uvs, tangents read back per corner.
            m3d::Mesh soup{};
            soup.flags = m3d::Vertex::Position | m3d::Vertex::Normal | m3d::Vertex::Texcoord;
            for (std::size_t t = 0u; t < quad.m_indices.size(); t += 3u) {
                m3d::Triangle tri{};
                for (u32 c = 0u; c < 3u; ++c) {
                    const mesh::StaticMeshVertex &src = quad.m_vertices[quad.m_indices[t + c]];
                    m3d::Vertex corner{};
                    corner.position = m3d::float32x3{src.m_position[0], src.m_position[1], src.m_position[2]};
                    corner.normal = m3d::float32x3{src.m_normal[0], src.m_normal[1], src.m_normal[2]};
                    corner.texcoord = m3d::float32x2{src.m_texcoord[0], src.m_texcoord[1]};
                    tri.vertex[c] = corner;
                }
                soup.triangles.push_back(tri);
            }
            soup.computeTangents();
            PPR_TEST_ASSERT((soup.flags & m3d::Vertex::Tangent) != 0u);
            const m3d::float32x4 ref_tangent = soup.triangles.front().vertex[0].tangent;

            // Constant bitangent-dominant normal map: every texel identical,
            // so bilinear filtering is exact and the analytic prediction is
            // tight. The tilt points along +bitangent so the w sign flips the
            // lit component (a normal-dominant tilt stays unlit for both w).
            std::array<std::byte, 64u> tilt_bytes{};
            for (std::size_t i = 0u; i < tilt_bytes.size(); i += 4u) {
                tilt_bytes[i] = static_cast<std::byte>(128);
                tilt_bytes[i + 1u] = static_cast<std::byte>(255);
                tilt_bytes[i + 2u] = static_cast<std::byte>(128);
                tilt_bytes[i + 3u] = static_cast<std::byte>(255);
            }
            const mem::SharedBuffer tilt_mapped = gatePngBytes("tangent_tilt.png", tilt_bytes);
            PPR_TEST_ASSERT(tilt_mapped.isValid());
            const Expected<image::ImageAsset> tilt_decoded = image::decodeToRgba8(
                tilt_mapped.getBufferData(), ".png", image::ImageDecodeDesc{}, image::EImageUsage::data);
            PPR_TEST_ASSERT(tilt_decoded.has_value());
            const Expected<TextureHandle> tilt_tex = pass.uploadTexture(*tilt_decoded);
            PPR_TEST_ASSERT(tilt_tex.has_value());
            const Expected<TextureBindlessIndex> tilt_slot = pass.textureCache().residentIndex(*tilt_tex);
            PPR_TEST_ASSERT(tilt_slot.has_value());

            mesh::MaterialAsset normal_mat = quad_mat;
            normal_mat.m_is_two_sided = true;
            normal_mat.m_normal_map.m_image = mesh::ImageAssetId{0u};
            normal_mat.m_normal_map.m_texcoord = quad_mat.m_base_color_map.m_texcoord;
            const TextureHandle invalid_tex{};
            const TextureHandle tilt_resolved[] = {invalid_tex, invalid_tex, *tilt_tex, invalid_tex};
            const Expected<MaterialHandle> tilt_mat = pass.packMaterial(normal_mat, tilt_resolved);
            PPR_TEST_ASSERT(tilt_mat.has_value());
            const TextureHandle flat_resolved[] = {invalid_tex, invalid_tex, invalid_tex, invalid_tex};
            const Expected<MaterialHandle> flat_mat = pass.packMaterial(normal_mat, flat_resolved);
            PPR_TEST_ASSERT(flat_mat.has_value());

            // Camera faces the quad along its geometric normal.
            const float3 center = quad.m_bounds.center();
            const float3 size = quad.m_bounds.size();
            const float max_dim = std::max({size.x, size.y, size.z});
            float3 face_normal{
                quad.m_vertices.front().m_normal[0], quad.m_vertices.front().m_normal[1],
                quad.m_vertices.front().m_normal[2]};
            const float normal_len = std::sqrt(
                face_normal.x * face_normal.x + face_normal.y * face_normal.y + face_normal.z * face_normal.z);
            face_normal.x /= normal_len;
            face_normal.y /= normal_len;
            face_normal.z /= normal_len;
            const float3 eye{
                center.x + face_normal.x * 2.5f * max_dim,
                center.y + face_normal.y * 2.5f * max_dim,
                center.z + face_normal.z * 2.5f * max_dim,
            };
            PPR_TEST_ASSERT(not pass.update(TimeSpan{}, gateCamera_(eye, center, float2{128.0f, 128.0f})));

            const auto render_center = [&](const TriangleBagHandle bag, const MaterialHandle mat) -> Expected<float3> {
                if (const std::error_code submit_err = pass.submitInstance(bag, mat, float4x4::identity())) {
                    return std::unexpected{submit_err};
                }
                const Expected<rhi::ComPtr<rhi::ITexture>> target = makeRenderTarget_(device, 128u);
                if (not target.has_value()) {
                    pass.clearInstances();
                    return std::unexpected{target.error()};
                }
                Renderer *const p_renderer = SharedGpu::renderer();
                PPR_TEST_ASSERT(p_renderer != nullptr);
                Renderer &renderer = *p_renderer;
                const std::error_code render_err = renderer.renderToTexture(
                    targetRef_(target), {DrawSubmission{pass}}, ColorAttachmentOps{});
                pass.clearInstances();
                if (render_err) {
                    return std::unexpected{render_err};
                }
                if (const std::error_code wait_err = renderer.waitOnHost()) {
                    return std::unexpected{wait_err};
                }
                const Expected<GatePixels> pixels = readback_(device, targetRef_(target), 128u);
                if (not pixels.has_value()) {
                    return std::unexpected{pixels.error()};
                }
                const std::array<u8, 4u> texel = gateTexel_(*pixels, 64u, 64u);
                return float3{
                    static_cast<float>(texel[0]) / 255.0f,
                    static_cast<float>(texel[1]) / 255.0f,
                    static_cast<float>(texel[2]) / 255.0f,
                };
            };

            // Analytic shader twin (ambient + lambert + blinn from the .slang):
            // constant map ⇒ center texel is exact; occlusion 1, metal/rough
            // from quad factors, emissive black.
            const auto analytic = [&](const float t[3], const float w) -> float3 {
                const float3 n{
                    quad.m_vertices.front().m_normal[0], quad.m_vertices.front().m_normal[1],
                    quad.m_vertices.front().m_normal[2]};
                const float b[3] = {
                    w * (n.y * t[2] - n.z * t[1]),
                    w * (n.z * t[0] - n.x * t[2]),
                    w * (n.x * t[1] - n.y * t[0]),
                };
                constexpr float kTex[3] = {
                    2.0f * 128.0f / 255.0f - 1.0f, 2.0f * 255.0f / 255.0f - 1.0f, 2.0f * 128.0f / 255.0f - 1.0f};
                float shaded[3] = {
                    t[0] * kTex[0] + b[0] * kTex[1] + n.x * kTex[2],
                    t[1] * kTex[0] + b[1] * kTex[1] + n.y * kTex[2],
                    t[2] * kTex[0] + b[2] * kTex[1] + n.z * kTex[2],
                };
                const float len = std::sqrt(shaded[0] * shaded[0] + shaded[1] * shaded[1] + shaded[2] * shaded[2]);
                shaded[0] /= len;
                shaded[1] /= len;
                shaded[2] /= len;
                constexpr float kLight[3] = {-0.35f, 0.55f, 0.76f};
                const float light_len = std::sqrt(
                    kLight[0] * kLight[0] + kLight[1] * kLight[1] + kLight[2] * kLight[2]);
                const float diff = std::max(
                    0.0f, (shaded[0] * kLight[0] + shaded[1] * kLight[1] + shaded[2] * kLight[2]) / light_len);
                float view[3] = {eye.x - center.x, eye.y - center.y, eye.z - center.z};
                const float view_len = std::sqrt(view[0] * view[0] + view[1] * view[1] + view[2] * view[2]);
                view[0] /= view_len;
                view[1] /= view_len;
                view[2] /= view_len;
                float half_v[3] = {
                    kLight[0] / light_len + view[0], kLight[1] / light_len + view[1], kLight[2] / light_len + view[2]};
                const float half_len = std::sqrt(half_v[0] * half_v[0] + half_v[1] * half_v[1] + half_v[2] * half_v[2]);
                const float spec = std::pow(
                    std::max(0.0f, (shaded[0] * half_v[0] + shaded[1] * half_v[1] + shaded[2] * half_v[2]) / half_len),
                    64.0f + (8.0f - 64.0f) * quad_mat.m_roughness);
                const float gain = (0.35f + 0.65f * diff) * (1.0f - 0.5f * quad_mat.m_metallic);
                const float spec_gain = spec * (1.0f - quad_mat.m_roughness) * 0.25f;
                return float3{gain + spec_gain, gain + spec_gain, gain + spec_gain};
            };

            const auto closeEnough = [](const float3 &lhs, const float3 &rhs, const float tol) noexcept {
                return std::abs(lhs.x - rhs.x) < tol and
                       std::abs(lhs.y - rhs.y) < tol and
                       std::abs(lhs.z - rhs.z) < tol;
            };

            Array<mesh::StaticMeshVertex> ref_verts(quad.m_vertices.begin(), quad.m_vertices.end());
            for (mesh::StaticMeshVertex &vert: ref_verts) {
                vert.m_tangent[0] = ref_tangent.x;
                vert.m_tangent[1] = ref_tangent.y;
                vert.m_tangent[2] = ref_tangent.z;
                vert.m_tangent[3] = ref_tangent.w;
            }
            const std::span<const u32> quad_idx(quad.m_indices.data(), quad.m_indices.size());
            const std::span<const mesh::StaticMeshVertex> ref_span(ref_verts.data(), ref_verts.size());
            const Expected<TriangleBagHandle> ref_bag = pass.uploadMesh(ref_span, quad_idx);
            PPR_TEST_ASSERT(ref_bag.has_value());
            const Expected<float3> ref_lit = render_center(*ref_bag, *tilt_mat);
            PPR_TEST_ASSERT(ref_lit.has_value());

            Array<mesh::StaticMeshVertex> flip_verts(quad.m_vertices.begin(), quad.m_vertices.end());
            for (mesh::StaticMeshVertex &vert: flip_verts) {
                vert.m_tangent[0] = ref_tangent.x;
                vert.m_tangent[1] = ref_tangent.y;
                vert.m_tangent[2] = ref_tangent.z;
                vert.m_tangent[3] = -ref_tangent.w;
            }
            const std::span<const mesh::StaticMeshVertex> flip_span(flip_verts.data(), flip_verts.size());
            const Expected<TriangleBagHandle> flip_bag = pass.uploadMesh(flip_span, quad_idx);
            PPR_TEST_ASSERT(flip_bag.has_value());
            const Expected<float3> flip_lit = render_center(*flip_bag, *tilt_mat);
            PPR_TEST_ASSERT(flip_lit.has_value());

            const float ref_t[3] = {ref_tangent.x, ref_tangent.y, ref_tangent.z};
            PPR_TEST_ASSERT(closeEnough(*ref_lit, analytic(ref_t, ref_tangent.w), 0.05f));
            PPR_TEST_ASSERT(closeEnough(*flip_lit, analytic(ref_t, -ref_tangent.w), 0.05f));
            PPR_TEST_ASSERT(
                std::abs(ref_lit->x - flip_lit->x) > 0.05f or
                std::abs(ref_lit->y - flip_lit->y) > 0.05f or
                std::abs(ref_lit->z - flip_lit->z) > 0.05f);

            const Expected<float3> flat_lit = render_center(*ref_bag, *flat_mat);
            PPR_TEST_ASSERT(flat_lit.has_value());
            const TextureHandle plain_resolved[] = {invalid_tex, invalid_tex, invalid_tex, invalid_tex};
            const Expected<MaterialHandle> plain_mat = pass.packMaterial(normal_mat, plain_resolved);
            PPR_TEST_ASSERT(plain_mat.has_value());
            const Expected<float3> plain_lit = render_center(*ref_bag, *plain_mat);
            PPR_TEST_ASSERT(plain_lit.has_value());
            PPR_TEST_ASSERT(closeEnough(*flat_lit, *plain_lit, 0.03f));

            // releaseScene only releases uploadScene products
            // (receipt-checked); piecemeal handles release via their caches.
            PPR_TEST_ASSERT(not pass.materialCache().release(*tilt_mat));
            PPR_TEST_ASSERT(not pass.materialCache().release(*flat_mat));
            PPR_TEST_ASSERT(not pass.materialCache().release(*plain_mat));
            PPR_TEST_ASSERT(not pass.textureCache().release(*tilt_tex));
            PPR_TEST_ASSERT(not pass.bagCache().release(*ref_bag));
            PPR_TEST_ASSERT(not pass.bagCache().release(*flip_bag));
        };

        // RenderPipelineSignature is count-sensitive but tail-insensitive:
        // only the first m_color_format_count entries participate in
        // equality and hashing, and colorFormats() clamps a stale count so
        // the public u8 can never build an out-of-bounds span.
        PPR_UNIT_TEST (pipeline_signature_count_sensitivity) {
            RenderPipelineSignature one{};
            one.m_color_formats[0] = rhi::Format::RGBA8Unorm;
            one.m_color_format_count = 1u;
            RenderPipelineSignature two = one;
            two.m_color_formats[1] = rhi::Format::RGBA8Unorm;
            two.m_color_format_count = 2u;
            PPR_TEST_ASSERT(one.colorFormats().size() == 1u);
            PPR_TEST_ASSERT(two.colorFormats().size() == 2u);
            PPR_TEST_ASSERT(not (one == two));
            PPR_TEST_ASSERT(not (two == one));
        };

        PPR_UNIT_TEST (pipeline_signature_tail_insensitivity) {
            RenderPipelineSignature lhs{};
            lhs.m_color_formats[0] = rhi::Format::RGBA8Unorm;
            lhs.m_color_format_count = 1u;
            RenderPipelineSignature rhs = lhs;
            rhs.m_color_formats[1] = rhi::Format::D32Float;
            rhs.m_color_formats[2] = rhi::Format::RG32Float;
            rhs.m_color_formats[3] = rhi::Format::RGBA8UnormSrgb;
            PPR_TEST_ASSERT(lhs == rhs);
            PPR_TEST_ASSERT(rhs == lhs);
            PPR_TEST_ASSERT(hashValue(lhs) == hashValue(rhs));
        };

        PPR_UNIT_TEST (pipeline_signature_hash_consistent_with_equality) {
            RenderPipelineSignature base{};
            base.m_color_formats[0] = rhi::Format::RGBA8Unorm;
            base.m_color_format_count = 1u;
            base.m_depth_stencil_format = rhi::Format::D32Float;
            base.m_sample_count = SampleCount::x1;
            const RenderPipelineSignature copy = base;
            PPR_TEST_ASSERT(base == copy);
            PPR_TEST_ASSERT(hashValue(base) == hashValue(copy));
            RenderPipelineSignature resampled = base;
            resampled.m_sample_count = SampleCount::x4;
            PPR_TEST_ASSERT(not (base == resampled));
            // The sample count is part of the key: a resampled signature must
            // not collide with the single-sampled one it came from.
            PPR_TEST_ASSERT(hashValue(base) != hashValue(resampled));
        };

        // Fail closed: more color attachments than kMaxColorFormats is
        // rejected before any attachment is inspected — never truncated.
        PPR_UNIT_TEST (render_rejects_color_attachments_beyond_capacity) {
            Renderer *const p_renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(p_renderer != nullptr);
            Renderer &renderer = *p_renderer;
            std::array<rhi::RenderPassColorAttachment, 5u> attachments{};
            const std::error_code err = renderer.render(
                string_literal{std::in_place, "over-capacity color attachments"},
                rhi::RenderPassDesc{
                    .colorAttachments = attachments.data(),
                    .colorAttachmentCount = 5u,
                },
                {});
            PPR_TEST_ASSERT(err == std::make_error_code(std::errc::invalid_argument));
        };

        void discardExpectedFailureLog_(const Log::Entry &) noexcept {
        }

        class ExpectedFailureLogGuard final {
            Log::Policy m_previous;

        public:
            ExpectedFailureLogGuard() noexcept : m_previous(Log::setWriterPolicy(discardExpectedFailureLog_)) {
            }

            ~ExpectedFailureLogGuard() noexcept {
                // Drain under the discard policy (see Asset.Search.Tests.cpp):
                // the logger is async, and an unrestored queue would fail a
                // later test nondeterministically.
                std::ignore = Log::flush(true);
                Log::setWriterPolicy(m_previous);
            }
        };

        // Fail closed: default views spanning multiple layers or mips are
        // rejected as color attachments — never silently narrowed to one slice.
        PPR_UNIT_TEST (render_rejects_multilayer_multimip_color_attachment) {
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            rhi::IDevice &device = rhi->getDevice();
            Renderer *const p_renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(p_renderer != nullptr);
            Renderer &renderer = *p_renderer;

            {
                rhi::TextureDesc desc{};
                desc.type = rhi::TextureType::Texture2DArray;
                desc.size = {64u, 64u, 1u};
                desc.arrayLength = 2u;
                desc.mipCount = 1u;
                desc.format = rhi::Format::RGBA8Unorm;
                desc.memoryType = rhi::MemoryType::DeviceLocal;
                desc.usage = rhi::TextureUsage::RenderTarget;
                desc.defaultState = rhi::ResourceState::RenderTarget;
                desc.label = "gate array render target";
                rhi::ComPtr<rhi::ITexture> target{};
                PPR_TEST_ASSERT(not make_error_code(device.createTexture(desc, nullptr, target.writeRef())));
                const rhi::ComPtr<rhi::ITextureView> view = target->getDefaultView();
                PPR_TEST_ASSERT(view.get() != nullptr);
                rhi::RenderPassColorAttachment attachment{};
                attachment.view = view.get();
                ExpectedFailureLogGuard expected_failure_log{};
                const std::error_code err = renderer.render(
                    string_literal{std::in_place, "array-spanning color attachment"},
                    rhi::RenderPassDesc{
                        .colorAttachments = &attachment,
                        .colorAttachmentCount = 1u,
                    },
                    {});
                PPR_TEST_ASSERT(err == std::make_error_code(std::errc::invalid_argument));
            }

            {
                rhi::TextureDesc desc{};
                desc.type = rhi::TextureType::Texture2D;
                desc.size = {64u, 64u, 1u};
                desc.arrayLength = 1u;
                desc.mipCount = 2u;
                desc.format = rhi::Format::RGBA8Unorm;
                desc.memoryType = rhi::MemoryType::DeviceLocal;
                desc.usage = rhi::TextureUsage::RenderTarget;
                desc.defaultState = rhi::ResourceState::RenderTarget;
                desc.label = "gate mipped render target";
                rhi::ComPtr<rhi::ITexture> target{};
                PPR_TEST_ASSERT(not make_error_code(device.createTexture(desc, nullptr, target.writeRef())));
                const rhi::ComPtr<rhi::ITextureView> view = target->getDefaultView();
                PPR_TEST_ASSERT(view.get() != nullptr);
                rhi::RenderPassColorAttachment attachment{};
                attachment.view = view.get();
                ExpectedFailureLogGuard expected_failure_log{};
                const std::error_code err = renderer.render(
                    string_literal{std::in_place, "mip-spanning color attachment"},
                    rhi::RenderPassDesc{
                        .colorAttachments = &attachment,
                        .colorAttachmentCount = 1u,
                    },
                    {});
                PPR_TEST_ASSERT(err == std::make_error_code(std::errc::invalid_argument));
            }
        };

        // Acceptance: a multisampled color attachment with a single-sample
        // resolve target is a valid render-pass shape. There are no draws —
        // the clear alone must survive the multisampled pass and land in the
        // 1x target, which is what the pixel readback checks.
        PPR_UNIT_TEST (render_resolves_msaa_color_attachment) {
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            rhi::IDevice &device = rhi->getDevice();
            Renderer *const p_renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(p_renderer != nullptr);
            Renderer &renderer = *p_renderer;

            constexpr u32 kSize = 64u;
            const Expected<rhi::ComPtr<rhi::ITexture>> msaa_target = makeMsaaTarget_(
                device, kSize, 4u, "gate msaa target");
            PPR_TEST_ASSERT(msaa_target.has_value());
            const Expected<rhi::ComPtr<rhi::ITexture>> resolve_target = makeMsaaTarget_(
                device, kSize, 1u, "gate resolve target");
            PPR_TEST_ASSERT(resolve_target.has_value());

            const rhi::ComPtr<rhi::ITextureView> msaa_view = targetRef_(msaa_target).getDefaultView();
            const rhi::ComPtr<rhi::ITextureView> resolve_view = targetRef_(resolve_target).getDefaultView();
            PPR_TEST_ASSERT(msaa_view.get() != nullptr);
            PPR_TEST_ASSERT(resolve_view.get() != nullptr);

            rhi::RenderPassColorAttachment attachment{};
            attachment.view = msaa_view.get();
            attachment.resolveTarget = resolve_view.get();
            attachment.loadOp = rhi::LoadOp::Clear;
            attachment.storeOp = rhi::StoreOp::Store;
            attachment.clearValue[0] = 0.0f;
            attachment.clearValue[1] = 1.0f;
            attachment.clearValue[2] = 0.0f;
            attachment.clearValue[3] = 1.0f;

            PPR_TEST_ASSERT(not renderer.render(
                string_literal{std::in_place, "msaa resolve"},
                rhi::RenderPassDesc{
                    .colorAttachments = &attachment,
                    .colorAttachmentCount = 1u,
                },
                {}));
            PPR_TEST_ASSERT(not renderer.waitOnHost());

            const Expected<GatePixels> pixels = readback_(device, targetRef_(resolve_target), kSize);
            PPR_TEST_ASSERT(pixels.has_value());
            const std::array<u8, 4u> clear_texel{0u, 255u, 0u, 255u};
            PPR_TEST_ASSERT(texelDist_(gateTexel_(*pixels, 32u, 32u), clear_texel) <= 1u);
        };

        // Accept path for the closed SampleCount set: 2x and 4x are the two
        // non-1x enumerators a multisampled pass can carry, so both must build
        // a pipeline (the pass rejects nothing by count any more) and land the
        // drawn quad in the 1x resolve target. Enum exhaustiveness is by
        // construction — a signature cannot hold a count outside {1,2,4,8} —
        // so there is no invalid sample count left to build a negative test
        // against; the fail-closed mapping from the raw u32 is unreachable per
        // RHI validation and therefore covered by the mapping itself, not here.
        PPR_UNIT_TEST (render_accepts_msaa_sample_counts) {
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            const auto shader = SharedGpu::shaderService();
            PPR_TEST_ASSERT(shader.isValid());
            rhi::IDevice &device = rhi->getDevice();
            Renderer *const p_renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(p_renderer != nullptr);
            Renderer &renderer = *p_renderer;

            TrianglePass pass{};
            PPR_TEST_ASSERT(not pass.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not pass.shutdown());
            };

            constexpr u32 kSize = 256u;

            const Array<mesh::StaticMeshVertex> quad = msaaQuad_(0.5f);
            const Array<u32> indices = msaaQuadIndices_();
            const Expected<TriangleBagHandle> bag = pass.uploadMesh(quad, indices);
            PPR_TEST_ASSERT(bag.has_value());
            const Expected<MaterialHandle> material = msaaColorMaterial_(pass, float4{0.0f, 0.0f, 1.0f, 1.0f});
            PPR_TEST_ASSERT(material.has_value());

            // Camera faces the quad head-on: its centre lands mid-frame.
            pass.clearInstances();
            PPR_TEST_ASSERT(not pass.submitInstance(*bag, *material, float4x4::identity()));
            const float3 eye{0.0f, 0.0f, 3.0f};
            PPR_TEST_ASSERT(not pass.update(TimeSpan{}, gateCamera_(eye, float3{zero_v}, float2{256.0f, 256.0f})));

            for (const u32 sample_count: {2u, 4u}) {
                const Expected<rhi::ComPtr<rhi::ITexture>> msaa_target = makeMsaaTarget_(
                    device, kSize, sample_count, "gate msaa draw target");
                PPR_TEST_ASSERT(msaa_target.has_value());
                const Expected<rhi::ComPtr<rhi::ITexture>> resolve_target = makeMsaaTarget_(
                    device, kSize, 1u, "gate msaa draw resolve");
                PPR_TEST_ASSERT(resolve_target.has_value());

                const rhi::ComPtr<rhi::ITextureView> msaa_view = targetRef_(msaa_target).getDefaultView();
                const rhi::ComPtr<rhi::ITextureView> resolve_view = targetRef_(resolve_target).getDefaultView();
                PPR_TEST_ASSERT(msaa_view.get() != nullptr);
                PPR_TEST_ASSERT(resolve_view.get() != nullptr);

                rhi::RenderPassColorAttachment attachment{};
                attachment.view = msaa_view.get();
                attachment.resolveTarget = resolve_view.get();
                attachment.loadOp = rhi::LoadOp::Clear;
                attachment.storeOp = rhi::StoreOp::Store;
                attachment.clearValue[0] = 0.0f;
                attachment.clearValue[1] = 0.0f;
                attachment.clearValue[2] = 0.0f;
                attachment.clearValue[3] = 1.0f;

                PPR_TEST_ASSERT(not renderer.render(
                    string_literal{std::in_place, "msaa quad resolve"},
                    rhi::RenderPassDesc{
                        .colorAttachments = &attachment,
                        .colorAttachmentCount = 1u,
                    },
                    {DrawSubmission{pass}}));
                PPR_TEST_ASSERT(not renderer.waitOnHost());

                const Expected<GatePixels> pixels = readback_(device, targetRef_(resolve_target), kSize);
                PPR_TEST_ASSERT(pixels.has_value());

                // The quad drew and resolved: the centre is no longer the flat
                // black clear, and the flat blue material keeps blue dominant
                // over red and green (the clear is neutral, so it cannot).
                const std::array<u8, 4u> background = gateTexel_(*pixels, 4u, 4u);
                const std::array<u8, 4u> centre = gateTexel_(*pixels, kSize / 2u, kSize / 2u);
                PPR_TEST_ASSERT(texelDist_(centre, background) > 20u);
                PPR_TEST_ASSERT(centre[2] > centre[0] + 20u);
                PPR_TEST_ASSERT(centre[2] > centre[1] + 20u);
            }

            // The production interactive variant combines HDR, MSAA4 and depth.
            // Distinct payload groups also check each stage's independent
            // push-constant block, not merely successful pipeline creation.
            pass.clearInstances();
            const auto small_bag = pass.uploadMesh(msaaQuad_(0.25f), indices);
            PPR_TEST_ASSERT(small_bag.has_value());
            const auto green = msaaColorMaterial_(pass, float4{0.0f, 1.0f, 0.0f, 1.0f});
            PPR_TEST_ASSERT(green.has_value());

            const auto placed = [](const float x) {
                return float4x4{float4{1, 0, 0, 0}, float4{0, 1, 0, 0}, float4{0, 0, 1, 0}, float4{x, 0, 0, 1}};
            };

            PPR_TEST_ASSERT(not pass.submitInstance(*small_bag, *material, placed(-0.8f)));
            PPR_TEST_ASSERT(not pass.submitInstance(*small_bag, *green, placed(0.0f)));
            PPR_TEST_ASSERT(not pass.submitInstance(*small_bag, *material, placed(0.8f)));

            const auto hdr_msaa = makeMsaaTarget_(
                device, kSize, 4u, "production Triangle HDR MSAA4", rhi::Format::RGBA16Float,
                rhi->sceneMsaa4Capabilities().m_sample_quality);
            PPR_TEST_ASSERT(hdr_msaa.has_value());
            const auto hdr_resolve = makeMsaaTarget_(
                device, kSize, 1u, "production Triangle HDR resolve", rhi::Format::RGBA16Float);
            PPR_TEST_ASSERT(hdr_resolve.has_value());
            const auto hdr_depth = makeDepthTarget_(device, kSize, 4u, hdr_msaa.value()->getDesc().sampleQuality);
            PPR_TEST_ASSERT(hdr_depth.has_value());
            PPR_DEFER {
                if (renderer.waitOnHost()) {
                    hal::fatalExit("triangle-hdr-msaa-completion-unknown");
                }
            };

            const auto hdr_view = targetRef_(hdr_msaa).getDefaultView();
            const auto resolve_view = targetRef_(hdr_resolve).getDefaultView();
            const auto depth_view = targetRef_(hdr_depth).getDefaultView();
            rhi::RenderPassColorAttachment hdr_attachment{};
            hdr_attachment.view = hdr_view;
            hdr_attachment.resolveTarget = resolve_view;
            hdr_attachment.loadOp = rhi::LoadOp::Clear;
            hdr_attachment.storeOp = rhi::StoreOp::Store;
            hdr_attachment.clearValue[3] = 1.0f;
            rhi::RenderPassDepthStencilAttachment depth_attachment{};
            depth_attachment.view = depth_view;
            depth_attachment.depthClearValue = 1.0f;

            PPR_TEST_ASSERT(not renderer.render(
                string_literal{std::in_place, "production Triangle HDR MSAA4 payload groups"},
                {.colorAttachments = &hdr_attachment,
                    .colorAttachmentCount = 1u,
                    .depthStencilAttachment = &depth_attachment},
                {DrawSubmission{pass}}));
            PPR_TEST_ASSERT(not renderer.waitOnHost());

            const auto hdr_pixels = readback_(device, targetRef_(hdr_resolve), kSize);
            PPR_TEST_ASSERT(hdr_pixels.has_value());
            PPR_TEST_ASSERT(hdrChannel_(*hdr_pixels, 128u, 128u, 1u) > 0.2);
            PPR_TEST_ASSERT(hdrChannel_(*hdr_pixels, 128u, 128u, 0u) < 0.01);
            PPR_TEST_ASSERT(hdrChannel_(*hdr_pixels, 128u, 128u, 2u) < 0.01);

            for (const u32 x: {64u, 192u}) {
                PPR_TEST_ASSERT(hdrChannel_(*hdr_pixels, x, 128u, 2u) > 0.2);
                PPR_TEST_ASSERT(hdrChannel_(*hdr_pixels, x, 128u, 0u) < 0.01);
                PPR_TEST_ASSERT(hdrChannel_(*hdr_pixels, x, 128u, 1u) < 0.01);
            }

            pass.clearInstances();
        };

        [[nodiscard]] GridPass::GridStagedFrame opticalGridFixture_(
            const GridTerrainVisual &visual, const u16 terrain, const bool layered = false) {
            GridPass::GridStagedFrame stage{};
            stage.m_has_background = true;
            stage.m_terrain_visuals.push_back(visual);
            for (u32 layer = 0u; layer < 4u; ++layer) {
                std::array<std::byte, 64u> rgba{};
                for (u32 pixel = 0u; pixel < 16u; ++pixel) {
                    const u32 x = pixel % 4u;
                    const u32 y = pixel / 4u;
                    rgba[pixel * 4u] = std::byte{static_cast<u8>(20u + x * 70u)};
                    rgba[pixel * 4u + 1u] = std::byte{static_cast<u8>(20u + y * 70u)};
                    rgba[pixel * 4u + 2u] = std::byte{static_cast<u8>((x + y) % 2u == 0u ? 30u : 230u)};
                    rgba[pixel * 4u + 3u] = std::byte{static_cast<u8>(layer == 0u ? 255u : layered ? 96u : 0u)};
                }
                const auto png = gatePngBytes(std::format("grid_optics_layer_{}.png", layer), rgba);
                PPR_TEST_ASSERT(png.isValid());
                const auto decoded = image::decodeToRgba8(
                    png.getBufferData(), ".png", image::ImageDecodeDesc{}, image::EImageUsage::color);
                PPR_TEST_ASSERT(decoded.has_value());
                stage.m_terrain_images.push_back(*decoded);
                const float factors[] = {0.08f, 0.22f, 0.45f, 0.70f};
                const u32 colors[] = {0xffffffffu, 0xff8080ffu, 0x80ff80ffu, 0x8080ffffu};
                stage.m_background_layers[layer] = GridBackgroundLayer{
                    .m_texture_index = layer,
                    .m_order = layer,
                    .m_color_rgba = colors[layer],
                    .m_repeat_period_m = 8.0f + 3.0f * layer,
                    .m_parallax_factor = factors[layer],
                };
            }
            const auto flat = goldenOrmFixture_("grid_normal_flat.png", {128u, 128u, 255u});
            const auto tilt = goldenOrmFixture_("grid_normal_tilt.png", {220u, 128u, 220u});
            PPR_TEST_ASSERT(flat.has_value() and tilt.has_value());
            stage.m_terrain_images.push_back(*flat);
            stage.m_terrain_images.push_back(*tilt);
            stage.m_tiles.push_back(
                GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 0u});
            GridPass::GridStagedUpload upload{};
            upload.m_payload.m_rect[2] = 128.0f;
            upload.m_payload.m_rect[3] = 128.0f;
            upload.m_cell_materials.assign(GridPass::kCellsPerChunk, terrain);
            stage.m_uploads.push_back(std::move(upload));
            return stage;
        }

        [[nodiscard]] RenderPipelineSignature gateSceneSignature_() noexcept {
            RenderPipelineSignature signature{};
            signature.m_color_formats[0] = rhi::Format::RGBA16Float;
            signature.m_color_format_count = 1u;
            signature.m_depth_stencil_format = rhi::Format::D32Float;
            signature.m_sample_count = SampleCount::x1;
            return signature;
        }

        struct PostSceneCapture {
            int2 m_window{128, 128};
            u32 m_pixel_scale{1u};
            PostProcessSettings m_settings{};
            rhi::Format m_format{rhi::Format::RGBA16Float};
            bool m_draw_ui{};
        };

        // The cleanup presentation path: a single-sample R-sized scene image,
        // PostProcessPass's metering/bloom/AgX output and fixed-P presentation.
        // The caller owns the scene/prepare callbacks; this helper owns the
        // temporary images and target for one synchronous capture.
        [[nodiscard]] GatePixels capturePostScene_(
            PostProcessPass &post, const PostSceneCapture &frame, const DrawCallback scene_draw,
            const std23::function_ref<std::error_code(const PreRenderContext &)> prepare_scene,
            const DrawCallback ui_draw) {
            const auto rhi = SharedGpu::rhiService();
            Renderer *const renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(rhi.isValid() and renderer != nullptr);
            auto &device = rhi->getDevice();

            const auto grid = makePresentationGrid(frame.m_window, frame.m_pixel_scale);
            PPR_TEST_ASSERT(grid.has_value());

            rhi::TextureDesc target_desc{};
            target_desc.type = rhi::TextureType::Texture2D;
            target_desc.size = {
                .width = static_cast<u32>(grid->m_window.x), .height = static_cast<u32>(grid->m_window.y), .depth = 1u};
            target_desc.arrayLength = 1u;
            target_desc.mipCount = 1u;
            target_desc.format = frame.m_format;
            target_desc.memoryType = rhi::MemoryType::DeviceLocal;
            target_desc.usage = static_cast<rhi::TextureUsage>(
                static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::CopySource));
            target_desc.defaultState = rhi::ResourceState::RenderTarget;
            target_desc.label = "post capture target";
            rhi::ComPtr<rhi::ITexture> target;
            PPR_TEST_ASSERT(not make_error_code(device.createTexture(target_desc, nullptr, target.writeRef())));
            PPR_DEFER {
                if (renderer->waitOnHost()) {
                    hal::fatalExit("post-capture-completion-unknown");
                }
            };

            const int2 resolved = grid->m_resolved;
            const u32 resolved_width = static_cast<u32>(resolved.x);
            const u32 resolved_height = static_cast<u32>(resolved.y);

            rhi::TextureDesc color_desc{};
            color_desc.type = rhi::TextureType::Texture2D;
            color_desc.size = {.width = resolved_width, .height = resolved_height, .depth = 1u};
            color_desc.arrayLength = 1u;
            color_desc.mipCount = 1u;
            color_desc.format = rhi::Format::RGBA16Float;
            color_desc.memoryType = rhi::MemoryType::DeviceLocal;
            color_desc.usage = static_cast<rhi::TextureUsage>(
                static_cast<u32>(rhi::TextureUsage::RenderTarget) |
                static_cast<u32>(rhi::TextureUsage::ShaderResource));
            color_desc.defaultState = rhi::ResourceState::ShaderResource;
            color_desc.label = "post capture resolved scene";

            rhi::ComPtr<rhi::ITexture> color;
            rhi::ComPtr<rhi::ITextureView> color_view;
            PPR_TEST_ASSERT(not make_error_code(device.createTexture(color_desc, nullptr, color.writeRef())));
            PPR_TEST_ASSERT(not make_error_code(color->getDefaultView(color_view.writeRef())));

            rhi::TextureDesc depth_desc = color_desc;
            depth_desc.format = rhi::Format::D32Float;
            depth_desc.usage = rhi::TextureUsage::DepthStencil;
            depth_desc.defaultState = rhi::ResourceState::DepthWrite;
            depth_desc.label = "post capture resolved depth";
            rhi::ComPtr<rhi::ITexture> depth;
            rhi::ComPtr<rhi::ITextureView> depth_view;
            PPR_TEST_ASSERT(not make_error_code(device.createTexture(depth_desc, nullptr, depth.writeRef())));
            PPR_TEST_ASSERT(not make_error_code(depth->getDefaultView(depth_view.writeRef())));

            const GridWorldIdentity world{.m_job_id = 1u, .m_world_generation = 1u, .m_content_fingerprint = 1u};
            PPR_TEST_ASSERT(
                not post.beginFrame(device, resolved, world, renderer->completedFenceValue(), frame.m_settings));

            const rhi::Viewport viewport = rhi::Viewport::fromSize(
                static_cast<float>(resolved.x), static_cast<float>(resolved.y));
            const rhi::ScissorRect scissor = rhi::ScissorRect::fromSize(
                static_cast<u32>(resolved.x), static_cast<u32>(resolved.y));
            const rhi::SubresourceRange range{.layer = 0u, .layerCount = 1u, .mip = 0u, .mipCount = 1u};

            const auto prepare = [&](const PreRenderContext &context) -> std::error_code {
                PPR_RETURN_ERROR_ON_FAIL(GridMaterialGate, prepare_scene(context));

                context.m_encoder.setTextureState(color, range, rhi::ResourceState::RenderTarget);
                context.m_encoder.setTextureState(depth, range, rhi::ResourceState::DepthWrite);
                const std::array<rhi::RenderPassColorAttachment, 1> scene_colors{
                    rhi::RenderPassColorAttachment{.view = color_view, .clearValue = {0.1f, 0.1f, 0.2f, 1.0f}}};
                rhi::RenderPassDepthStencilAttachment scene_depth{};
                scene_depth.view = depth_view;
                scene_depth.depthClearValue = 1.0f;
                rhi::RenderPassDesc scene_desc{};
                scene_desc.colorAttachments = scene_colors.data();
                scene_desc.colorAttachmentCount = 1u;
                scene_desc.depthStencilAttachment = &scene_depth;
                rhi::IRenderPassEncoder *const scene_pass = context.m_encoder.beginRenderPass(scene_desc);
                PPR_RETURN_ERROR_ON_FAIL(
                    GridMaterialGate,
                    scene_pass != nullptr ? std::error_code{} : std::make_error_code(std::errc::io_error));

                const RenderPipelineKey scene_key(gateSceneSignature_());
                {
                    PPR_DEFER {
                        scene_pass->end();
                    };

                    FenceWaitHook wait{};
                    if (context.m_wait_for_fence) {
                        wait = FenceWaitHook{[&context](const FenceCompletionValue value) -> std::error_code {
                            return context.m_wait_for_fence(value);
                        }};
                    }
                    const DrawContext scene_context{
                        .m_device = context.m_device,
                        .m_pass = *scene_pass,
                        .m_render_pipeline_key = scene_key,
                        .m_viewport = viewport,
                        .m_scissor = scissor,
                        .m_target_extent = resolved,
                        .m_completed_fence_value = context.m_completed_fence_value,
                        .m_wait_for_fence = std::move(wait),
                    };
                    scene_pass->setRenderState({
                        .viewports = {viewport},
                        .viewportCount = 1u,
                        .scissorRects = {scissor},
                        .scissorRectCount = 1u,
                        .vertexBuffers = {},
                        .indexBuffer = {},
                    });
                    PPR_RETURN_ERROR_ON_FAIL(GridMaterialGate, scene_draw(scene_context));
                }

                context.m_encoder.setTextureState(color, range, rhi::ResourceState::ShaderResource);
                const ResolvedHdrView view{
                    .m_view = color_view,
                    .m_world = world,
                    .m_backing = resolved,
                    .m_valid = resolved,
                };
                return post.prepare(context, view, frame.m_settings, TimeSpan{});
            };
            const auto render_post = [&](const DrawContext &context) { return post.render(context); };
            const auto finalize = [&](const PreRenderContext &context) { return post.finalize(context); };
            PPR_TEST_ASSERT(not renderer->renderToTexture(
                post.outputTexture(), {DrawSubmission{"post.resolve", render_post}}, {}, PreRenderCallback{prepare},
                PostRenderCallback{finalize}));
            const auto generation = renderer->lastSubmittedFenceValue();
            post.notifySubmitted(generation, {.m_key = {.m_grid = *grid}, .m_presentation_serial = 1u});
            const auto picture = post.latchProducedPicture(generation);
            PPR_TEST_ASSERT(picture.has_value());

            const auto present = [&](const DrawContext &context) -> std::error_code {
                return post.present(context, *picture);
            };
            const DrawSubmission present_submission{"post.present", present};
            const DrawSubmission ui_submission{"post.ui", ui_draw};

            std::error_code error{};
            if (frame.m_draw_ui) {
                error = renderer->renderToTexture(*target.get(), {present_submission, ui_submission});
            } else {
                error = renderer->renderToTexture(*target.get(), {present_submission});
            }

            PPR_TEST_ASSERT(not error);
            post.settlePictureRead(*picture, renderer->lastSubmittedFenceValue());
            PPR_TEST_ASSERT(not renderer->waitOnHost());
            PPR_TEST_ASSERT(not renderer->retireCompletedFrames());
            const auto pixels = readback_(device, *target.get(), static_cast<u32>(grid->m_window.x));
            PPR_TEST_ASSERT(pixels.has_value());
            return *pixels;
        }

        [[nodiscard]] GatePixels drawOpticalGrid_(
            GridPass &grid, const float origin_x = 56.0f, const float origin_y = 56.0f, const float width_m = 16.0f,
            const u32 edge = 128u, u32 *const forced_background_waits = nullptr,
            bool *const admission_during_draw = nullptr, const PostProcessSettings *const post_settings = nullptr,
            const u32 pixel_scale = 1u, PostProcessPass *const retained_pass = nullptr, const bool camera_cut = false,
            const u64 world_job = 0u, const u64 world_content = 0u, const bool capture = true,
            const float camera_roll = 0.0f, const u32 viewport_height = 0u, const float camera_z = -0.5f) {
            std::ignore = world_job;
            std::ignore = world_content;
            const auto rhi = SharedGpu::rhiService();
            Renderer *const renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(rhi.isValid() and renderer != nullptr);
            auto &device = rhi->getDevice();
            const auto post_grid = makePresentationGrid(int2{int(edge), int(edge)}, pixel_scale);
            PPR_TEST_ASSERT(post_grid.has_value());
            const bool post_process = post_settings != nullptr or pixel_scale > 1u;
            const int2 scene_extent = post_process ? post_grid->m_resolved : int2{int(edge), int(edge)};
            const int2 scene_pixels{scene_extent.x, viewport_height != 0u ? int(viewport_height) : scene_extent.y};

            PostProcessPass owned_pass;
            PostProcessPass &picture = retained_pass != nullptr ? *retained_pass : owned_pass;
            if (post_process and retained_pass == nullptr) {
                PPR_TEST_ASSERT(not picture.initialize(*SharedGpu::shaderService(), std::filesystem::current_path()));
            }

            PPR_DEFER {
                PPR_TEST_ASSERT(not renderer->waitOnHost());
                if (retained_pass == nullptr) {
                    PPR_TEST_ASSERT(not picture.shutdown());
                }
            };

            CameraModel model{};
            model.m_camera_mode = ECameraProjection::orthographic;
            model.m_origin = float3{origin_x, origin_y, camera_z};
            model.m_ortho_scale = width_m / static_cast<float>(scene_pixels.x);
            model.m_basis = Quaternion::rotateZ(camera_roll);
            Camera camera{ECameraProjection::orthographic};
            camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, scene_pixels.x, scene_pixels.y}});
            const float height_m = model.m_ortho_scale * static_cast<float>(scene_pixels.y);
            const float3 centre{origin_x + width_m * 0.5f, origin_y + height_m * 0.5f, camera_z};
            model.m_origin = centre - camera.getRight() * (width_m * 0.5f) - camera.getUp() * (height_m * 0.5f);
            camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, scene_pixels.x, scene_pixels.y}});
            auto snapshot = camera.getSnapshot();
            snapshot.m_has_camera_cut = camera_cut;

            const auto viewport = rhi::Viewport::fromSize(float(scene_pixels.x), float(scene_pixels.y));
            const auto scissor = rhi::ScissorRect::fromSize(
                static_cast<u32>(scene_pixels.x), static_cast<u32>(scene_pixels.y));
            std::array<rhi::IBuffer *, 3u> prepared_particles{};
            const auto prepare_content = [&](const PreRenderContext &context) {
                if (forced_background_waits != nullptr) {
                    PPR_TEST_ASSERT(static_cast<bool>(context.m_wait_for_fence));
                    const auto wait = [&](const FenceCompletionValue value) {
                        ++*forced_background_waits;
                        return context.m_wait_for_fence(value);
                    };
                    const PreRenderContext stale{
                        context.m_device, context.m_encoder, kFenceValueNone, FenceWaitHook{wait}};
                    PPR_RETURN_ERROR_ON_FAIL(
                        GridMaterialGate, grid.prepareBackgroundInputs(stale, snapshot, viewport, scissor));
                    PPR_RETURN_ERROR_ON_FAIL(
                        GridMaterialGate, grid.prepareBackground(stale, snapshot, viewport, scissor));
                } else {
                    PPR_RETURN_ERROR_ON_FAIL(
                        GridMaterialGate, grid.prepareBackgroundInputs(context, snapshot, viewport, scissor));
                    PPR_RETURN_ERROR_ON_FAIL(
                        GridMaterialGate, grid.prepareBackground(context, snapshot, viewport, scissor));
                }

                PPR_RETURN_ERROR_ON_FAIL(GridMaterialGate, grid.prepareGpuParticles(context));
                prepared_particles = grid.particleBuffersForTest();
                return grid.prepareParticleSurface(context, snapshot, viewport, scissor);
            };
            const auto draw_content = [&](const DrawContext &context) -> std::error_code {
                if (const auto ec = grid.renderBackground(context)) {
                    return ec;
                }
                if (const auto ec = grid.render(context)) {
                    return ec;
                }

                PPR_TEST_ASSERT(grid.particleBuffersForTest() == prepared_particles);
                if (const auto ec = grid.renderParticles(context)) {
                    return ec;
                }
                if (admission_during_draw != nullptr) {
                    *admission_during_draw = false;
                    for (u32 step = 0u; step < 32u and not *admission_during_draw; ++step) {
                        *admission_during_draw = grid.worldCandidateAdmissionReady(context.m_completed_fence_value);
                    }
                }
                return std::error_code{};
            };

            PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot));
            for (;;) {
                PPR_TEST_ASSERT(not renderer->retireCompletedFrames());
                const auto prepared = grid.tryPrepareCellUploads(device, renderer->completedFenceValue());
                PPR_TEST_ASSERT(prepared.has_value());
                if (*prepared) {
                    break;
                }

                PPR_TEST_ASSERT(not renderer->waitOnHost());
            }

            if (not post_process) {
                PPR_ASSERT(retained_pass == nullptr);
                const auto target = makeRenderTarget_(device, edge);
                PPR_TEST_ASSERT(target.has_value());
                DrawSubmission submission{"grid optical gate", draw_content};
                submission.m_viewport = viewport;
                submission.m_scissor = scissor;
                PPR_TEST_ASSERT(not renderer->renderToTexture(
                    targetRef_(target), {submission}, {}, PreRenderCallback{prepare_content}));
                grid.notifyFrameSubmitted(renderer->lastSubmittedFenceValue());
                PPR_TEST_ASSERT(not renderer->waitOnHost());
                PPR_TEST_ASSERT(not renderer->retireCompletedFrames());
                if (not capture) {
                    return GatePixels{};
                }

                const auto pixels = readback_(device, targetRef_(target), edge);
                PPR_TEST_ASSERT(pixels.has_value());
                return *pixels;
            }

            PostSceneCapture frame{};
            frame.m_window = int2{int(edge), int(edge)};
            frame.m_pixel_scale = pixel_scale;
            frame.m_format = rhi::Format::RGBA8Unorm;
            frame.m_settings = post_settings != nullptr ? *post_settings : PostProcessSettings{};
            frame.m_draw_ui = false;
            const auto ui_draw = [](const DrawContext &) -> std::error_code { return {}; };

            const GatePixels pixels = capturePostScene_(
                picture, frame, DrawCallback{draw_content}, prepare_content, DrawCallback{ui_draw});
            grid.notifyFrameSubmitted(renderer->lastSubmittedFenceValue());
            return pixels;
        }

        // Submit-and-drain variant for frames whose pixels are not inspected.
        void drawOpticalGridOnly_(
            GridPass &grid, const float origin_x = 56.0f, const float origin_y = 56.0f, const float width_m = 16.0f,
            const u32 edge = 128u, u32 *const forced_background_waits = nullptr,
            bool *const admission_during_draw = nullptr) {
            std::ignore = drawOpticalGrid_(
                grid, origin_x, origin_y, width_m, edge, forced_background_waits, admission_during_draw);
        }

        void prepareOpticalGrid_(GridPass &grid, const GridPass::GridStagedFrame &stage, const u64 generation) {
            const auto rhi = SharedGpu::rhiService();
            Renderer *const renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(rhi.isValid() and renderer != nullptr);

            bool admitted = false;
            for (u32 step = 0u; step < 32u and not admitted; ++step) {
                admitted = grid.worldCandidateAdmissionReady(renderer->completedFenceValue());
            }

            PPR_TEST_ASSERT(admitted);

            // Each control owns an independent world/catalog; only immutable
            // shader programs and signature-compatible pipelines are reused.
            auto candidate = stage;
            candidate.m_content_fingerprint = generation;
            PPR_TEST_ASSERT(not grid.stageWorldCandidate(generation, generation, candidate));

            // Textures advance one image at a time; indexed diagnostic modes
            // also initialize the complete logical atlas, including empty slots.
            // Keep the production eight-chunk cadence and bound the number of
            // calls by that real work, rather than a fixed fixture-size guess.
            constexpr u32 chunk_budget = 8u;
            const u32 atlas_chunks = stage.m_diagnostic_mode > EGridDiagnosticMode::material
                                         ? GridPass::kGridTileCacheCapacity
                                         : safe_narrowing(stage.m_uploads.size());
            const u32 image_count = safe_narrowing(stage.m_terrain_images.size());
            const u32 prepare_steps = image_count + (atlas_chunks + chunk_budget - 1u) / chunk_budget + 1u;
            bool prepared = false;
            for (u32 step = 0u; step < prepare_steps and not prepared; ++step) {
                const auto progress = grid.advanceWorldCandidate(
                    rhi->getDevice(), renderer->completedFenceValue(), chunk_budget);
                PPR_TEST_ASSERT(progress.has_value());
                prepared = *progress;
            }

            PPR_TEST_ASSERT(prepared);

            PPR_TEST_ASSERT(not grid.activateWorldCandidate(generation, generation, generation));
        }

        [[nodiscard]] GatePixels captureOpticalGrid_(
            GridPass &grid, const GridPass::GridStagedFrame &stage, const u64 generation) {
            prepareOpticalGrid_(grid, stage, generation);

            return drawOpticalGrid_(grid);
        }

        [[nodiscard]] u32 changedOpticalPixels_(const GatePixels &a, const GatePixels &b) {
            PPR_TEST_ASSERT(a.m_size == b.m_size);
            u32 changed = 0u;
            for (u32 y = 8u; y + 8u < a.m_size; y += 3u) {
                for (u32 x = 8u; x + 8u < a.m_size; x += 3u) {
                    changed += texelDist_(gateTexel_(a, x, y), gateTexel_(b, x, y)) > 2u ? 1u : 0u;
                }
            }
            return changed;
        }

        // ------------------------------------------------------------------
        // independent HDR display fixtures through PostProcessPass
        // ------------------------------------------------------------------

        struct HdrGolden {
            double m_input[3];
            double m_output[4][3];
        };
        constexpr HdrGolden kHdrGoldens[] = {
#include "../../../../third_party/FilamentAgX/Golden.inc"
        };
        static_assert(std::size(kHdrGoldens) == 32u);

        [[nodiscard]] std::error_code validateHdrProducer_(const std::span<const float> values) {
            for (const float value: values) {
                PPR_RETURN_ERROR_ON_FAIL(
                    GridMaterialGate, std::isfinite(value) and std::abs(value) <= 65504.0f
                                          ? std::error_code{}
                                          : std::make_error_code(std::errc::invalid_argument));
            }

            return {};
        }

        [[nodiscard]] rhi::ComPtr<rhi::IShaderProgram> hdrFixtureProgram_(const bool reactive = false) {
            constexpr string_literal source = R"(
struct Fixture { float4 colors[32]; float edge; uint ui; uint encode; uint pattern;
    uint reactive; float depth; uint reserved1; uint reserved2; float4x4 view_projection; };
ConstantBuffer<Fixture> g_fixture;
struct Vertex { float4 position:SV_Position; float2 world:TEXCOORD0; };
[shader("vertex")]
Vertex vertexHdr(uint id:SV_VertexID) {
    float2 uv = float2((id << 1u) & 2u, id & 2u);
    Vertex output;
    output.world = uv * float2(2.0,-2.0) + float2(-1.0,1.0);
    output.position = float4(output.world, 0.0, 1.0);
    if (g_fixture.pattern == 4u || g_fixture.pattern == 5u || g_fixture.pattern == 6u) {
        output.position = mul(float4(output.world,g_fixture.pattern == 6u ? 1.0 : g_fixture.depth,1.0),g_fixture.view_projection);
    }
    return output;
}
float4 shadeHdr(Vertex input) {
    if (g_fixture.ui != 0u) {
        float3 linear = float3(0.125, 0.25, 0.5);
        float3 encoded = select(linear <= 0.0031308, linear * 12.92,
            1.055 * pow(linear, float3(1.0 / 2.4)) - 0.055);
        return float4(g_fixture.encode != 0u ? encoded : linear, 1.0);
    }
    if (g_fixture.pattern == 1u) {
        return g_fixture.colors[0];
    }
    if (g_fixture.pattern == 2u) {
        uint2 pixel = uint2(input.position.xy);
        uint first = uint(g_fixture.edge) / 2u - 1u;
        return all(pixel >= first) && all(pixel < first + 2u) ? g_fixture.colors[0] : float4(0, 0, 0, 1);
    }
    if (g_fixture.pattern == 3u) {
        float value = ((uint(input.position.x) + uint(input.position.y)) & 1u) != 0u ? 4.0 : 0.0;
        return float4(value + g_fixture.colors[0].rgb, 1.0);
    }
    if (g_fixture.pattern == 4u || g_fixture.pattern == 6u) {
        int2 cell = int2(floor(input.world * 16.0));
        float value = ((cell.x + cell.y) & 1) != 0 ? 4.0 : 0.0;
        return float4(value + g_fixture.colors[0].rgb,1.0);
    }
    if (g_fixture.pattern == 5u) {
        return float4(input.world.x + 2.0 * input.world.y + 4.0, input.world.x + 2.0, input.world.y + 2.0,1.0);
    }
    uint index = min(uint(input.position.x * 32.0 / g_fixture.edge), 31u);
    return g_fixture.colors[index];
}
[shader("fragment")]
float4 fragmentHdr(Vertex input):SV_Target { return shadeHdr(input); }
struct ReactiveOutput { float4 color:SV_Target0; float reactive:SV_Target1; };
[shader("fragment")]
ReactiveOutput fragmentHdrReactive(Vertex input,uint sample:SV_SampleIndex) {
    static const float2 positions[4] = {
        float2(.375,.125),float2(.875,.375),float2(.125,.625),float2(.625,.875)};
    input.position.xy = floor(input.position.xy) + positions[sample];
    input.world = EvaluateAttributeAtSample(input.world,sample);
    ReactiveOutput output;
    output.color = shadeHdr(input);
    output.reactive = g_fixture.reactive == 1u || (g_fixture.reactive == 2u && input.world.x < 0.0) ? 1.0 : 0.0;
    return output;
}
)";
            const auto shaders = SharedGpu::shaderService();
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(shaders.isValid() and rhi.isValid());

            shader::SharedModule module{};
            PPR_TEST_ASSERT(
                not shaders->loadModuleFromSource("hdr_fixture", "hdr_fixture.slang", source, module.writeRef()));

            bool reflected = false;
            auto *const layout = module->getLayout();
            for (unsigned index = 0u; layout != nullptr and index < layout->getParameterCount(); ++index) {
                auto *const parameter = layout->getParameterByIndex(index);
                if (std::string_view{parameter->getName()} != "g_fixture") {
                    continue;
                }

                auto *const type = parameter->getTypeLayout()->getElementTypeLayout();
                PPR_TEST_ASSERT(type != nullptr and type->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM) == 608u);
                PPR_TEST_ASSERT(type->getFieldCount() == 10u);
                PPR_TEST_ASSERT(type->getFieldByIndex(5u)->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM) == 528u);
                PPR_TEST_ASSERT(type->getFieldByIndex(6u)->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM) == 532u);
                PPR_TEST_ASSERT(type->getFieldByIndex(9u)->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM) == 544u);
                reflected = true;
            }

            PPR_TEST_ASSERT(reflected);

            shader::ComPtr<shader::IEntryPoint> vertex, fragment;
            PPR_TEST_ASSERT(not make_error_code(module->findEntryPointByName("vertexHdr", vertex.writeRef())));
            PPR_TEST_ASSERT(not make_error_code(
                module->findEntryPointByName(reactive ? "fragmentHdrReactive" : "fragmentHdr", fragment.writeRef())));
            shader::IComponentType *entries[] = {vertex.get(), fragment.get()};
            rhi::ShaderProgramDesc desc{};
            desc.linkingStyle = rhi::LinkingStyle::SingleProgram;
            desc.slangGlobalScope = module.get();
            desc.slangEntryPoints = entries;
            desc.slangEntryPointCount = 2u;
            rhi::ComPtr<rhi::IShaderProgram> program;
            shader::Diagnose diagnostics;
            PPR_TEST_ASSERT(not make_error_code(
                rhi->getDevice().createShaderProgram(desc, program.writeRef(), diagnostics.writeRef())));
            return program;
        }

        [[nodiscard]] double hdrChannel_(const GatePixels &pixels, const u32 x, const u32 y, const u32 channel) {
            const std::size_t offset = std::size_t(y) * pixels.m_row_pitch + std::size_t(x) * 8u + channel * 2u;
            u16 bits{};
            std::memcpy(&bits, pixels.m_bytes.data() + offset, sizeof(bits));
            const u32 exponent = (bits >> 10u) & 31u;
            const u32 fraction = bits & 1023u;
            PPR_TEST_ASSERT(exponent != 31u);

            const double magnitude = exponent == 0u ? std::ldexp(double(fraction), -24)
                                                    : std::ldexp(1.0 + double(fraction) / 1024.0, int(exponent) - 15);
            return (bits & 32768u) != 0u ? -magnitude : magnitude;
        }

        struct HdrPattern {
            float m_color[3]{};
            u32 m_kind{1u};
            u32 m_reactive{};
            float m_depth{.5f};
        };

        // The bloom controls share one immutable MSAA4 producer pipeline and
        // one completion-guarded root across their captures on this device.
        struct HdrFixtureDrawState {
            rhi::ComPtr<rhi::IRenderPipeline> m_pipeline{};
            rhi::ComPtr<rhi::IShaderObject> m_root{};
        };

        [[nodiscard]] GatePixels captureHdr_(
            PostProcessPass &picture, rhi::IShaderProgram &program, const rhi::Format format,
            const PostProcessSettings &settings, const u32 edge = 128u, const bool draw_ui = false,
            const HdrPattern *const pattern = nullptr, const bool capture = true) {
            const auto rhi = SharedGpu::rhiService();
            Renderer *const renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(rhi.isValid() and renderer != nullptr);

            struct alignas(16) Fixture {
                float m_colors[32][4]{};
                float m_edge{};
                u32 m_ui{}, m_encode{}, m_reserved{};
                u32 m_reactive{};
                float m_depth{.5f};
                u32 m_reserved1{}, m_reserved2{};
                float4x4 m_view_projection{identity_v};
            };
            static_assert(sizeof(Fixture) == 608u and alignof(Fixture) == 16u);
            static_assert(PPR_OFFSETOF(Fixture, m_edge) == 512u);
            static_assert(PPR_OFFSETOF(Fixture, m_reactive) == 528u);
            static_assert(PPR_OFFSETOF(Fixture, m_depth) == 532u);
            static_assert(PPR_OFFSETOF(Fixture, m_view_projection) == 544u);

            Fixture values{};
            for (u32 index = 0u; index < 32u; ++index) {
                for (u32 channel = 0u; channel < 3u; ++channel) {
                    values.m_colors[index][channel] = float(kHdrGoldens[index].m_input[channel]);
                }

                values.m_colors[index][3] = 1.0f;
                PPR_TEST_ASSERT(not validateHdrProducer_(values.m_colors[index]));
            }

            if (pattern != nullptr) {
                for (u32 channel = 0u; channel < 3u; ++channel) {
                    values.m_colors[0][channel] = pattern->m_color[channel];
                }

                values.m_reserved = pattern->m_kind;
                values.m_reactive = pattern->m_reactive;
                values.m_depth = pattern->m_depth;
                PPR_TEST_ASSERT(not validateHdrProducer_(values.m_colors[0]));
            }

            rhi::ComPtr<rhi::IRenderPipeline> pipeline;
            rhi::ComPtr<rhi::IShaderObject> root;
            rhi::ComPtr<rhi::IRenderPipeline> ui_pipeline;
            rhi::ComPtr<rhi::IShaderObject> ui_root;
            const auto draw = [&](const DrawContext &context, const bool ui) -> std::error_code {
                const RenderPipelineSignature &signature = context.m_render_pipeline_key;
                rhi::ColorTargetDesc color{};
                color.format = signature.colorFormats().front();
                rhi::RenderPipelineDesc desc{};
                desc.program = &program;
                desc.primitiveTopology = rhi::PrimitiveTopology::TriangleList;
                desc.targets = &color;
                desc.targetCount = 1u;
                desc.multisample.sampleCount = static_cast<u32>(signature.m_sample_count);
                desc.multisample.sampleQuality = signature.m_sample_quality;
                desc.depthStencil.format = ui ? rhi::Format::Undefined : rhi::Format::D32Float;
                desc.depthStencil.depthTestEnable = false;
                desc.depthStencil.depthWriteEnable = false;
                desc.rasterizer.cullMode = rhi::CullMode::None;
                auto &target_pipeline = ui ? ui_pipeline : pipeline;
                auto &target_root = ui ? ui_root : root;
                if (not target_pipeline) {
                    PPR_RETURN_ERROR_ON_FAIL(
                        GridMaterialGate, rhi->getDevice().createRenderPipeline(desc, target_pipeline.writeRef()));
                    PPR_RETURN_ERROR_ON_FAIL(
                        GridMaterialGate,
                        rhi->getDevice().createRootShaderObject(desc.program, target_root.writeRef()));
                }

                values.m_ui = ui ? 1u : 0u;
                values.m_encode = ui and (format == rhi::Format::RGBA8Unorm or format == rhi::Format::BGRA8Unorm) ? 1u
                                                                                                                  : 0u;
                values.m_edge = float(ui ? edge : static_cast<u32>(context.m_target_extent.x));
                rhi::ShaderCursor constants{};
                PPR_RETURN_ERROR_ON_FAIL(
                    GridMaterialGate, rhi::ShaderCursor{target_root.get()}["g_fixture"].getDereferenced(constants));
                PPR_RETURN_ERROR_ON_FAIL(GridMaterialGate, constants.setData(&values, sizeof(values)));

                const auto viewport = ui ? rhi::Viewport::fromSize(8.0f, 8.0f) : context.m_viewport;
                const auto scissor = ui ? rhi::ScissorRect::fromSize(8u, 8u) : context.m_scissor;
                context.m_pass.setRenderState(
                    {.viewports = {viewport},
                        .viewportCount = 1u,
                        .scissorRects = {scissor},
                        .scissorRectCount = 1u,
                        .vertexBuffers = {},
                        .indexBuffer = {}});
                context.m_pass.bindPipeline(target_pipeline, target_root);
                context.m_pass.draw({.vertexCount = 3u});
                return {};
            };

            PostSceneCapture frame{};
            frame.m_window = int2{int(edge), int(edge)};
            frame.m_pixel_scale = 1u;
            frame.m_settings = settings;
            frame.m_format = format;
            frame.m_draw_ui = draw_ui;
            const auto scene_draw = [&](const DrawContext &context) -> std::error_code { return draw(context, false); };
            const auto prepare_scene = [](const PreRenderContext &) -> std::error_code { return {}; };
            const auto ui_draw = [&](const DrawContext &context) -> std::error_code { return draw(context, true); };

            if (not capture) {
                return GatePixels{};
            }

            return capturePostScene_(picture, frame, DrawCallback{scene_draw}, prepare_scene, DrawCallback{ui_draw});
        }

        void checkHdrIdentity_(const GatePixels &a, const GatePixels &b, const u32 edge) {
            PPR_TEST_ASSERT(a.m_size >= edge and b.m_size >= edge);

            for (u32 y = 0u; y < edge; ++y) {
                PPR_TEST_ASSERT(
                    std::memcmp(
                        a.m_bytes.data() + y * a.m_row_pitch, b.m_bytes.data() + y * b.m_row_pitch,
                        std::size_t(edge) * 8u) == 0);
            }
        }

        void checkBloomDisplay_(PostProcessPass &picture, rhi::IShaderProgram &program) {
            const auto capture = [&](const PostProcessSettings &settings, const HdrPattern &pattern,
                                     const u32 edge = 128u, const rhi::Format format = rhi::Format::RGBA16Float,
                                     const bool ui = false) {
                return captureHdr_(picture, program, format, settings, edge, ui, &pattern);
            };

            PostProcessSettings off{};
            off.m_auto_exposure = false;
            off.m_bloom_enabled = false;
            PostProcessSettings on = off;
            on.m_bloom_enabled = true;

            // Zero and subthreshold extraction must be byte-identical to off,
            // including after a completed bloom cohort has occupied the ring.
            for (const float value: {0.0f, 0.25f, 1.0f}) {
                const HdrPattern pattern{{value, value, value}};
                const auto baseline = capture(off, pattern);
                const auto bloom = capture(on, pattern);
                const auto disabled_again = capture(off, pattern);
                checkHdrIdentity_(baseline, bloom, 128u);
                checkHdrIdentity_(baseline, disabled_again, 128u);
            }

            const HdrPattern two{{2.0f, 2.0f, 2.0f}};
            const auto baseline = capture(off, two);
            const auto glow = capture(on, two);
            const auto disabled_again = capture(off, two);
            checkHdrIdentity_(baseline, disabled_again, 128u);

            // A bright uniform scene blooms: the additive bloom sample is finite,
            // never darkens, and raises the picture. (The exact falloff and level
            // geometry are pinned in the post_process suite.)
            for (u32 y = 0u; y < 128u; ++y) {
                for (u32 x = 0u; x < 128u; ++x) {
                    for (u32 channel = 0u; channel < 3u; ++channel) {
                        const double base = hdrChannel_(baseline, x, y, channel);
                        const double bloomed = hdrChannel_(glow, x, y, channel);
                        PPR_TEST_ASSERT(std::isfinite(bloomed));
                        PPR_TEST_ASSERT(bloomed >= base - 1e-6);
                    }
                }
            }
            PPR_TEST_ASSERT(hdrChannel_(glow, 64u, 64u, 0u) > hdrChannel_(baseline, 64u, 64u, 0u) + 1e-4);

            // A compact bright block stays finite through the full chain.
            const HdrPattern impulse{{16.0f, 16.0f, 16.0f}, 2u};
            const auto blurred = capture(on, impulse);
            for (u32 y = 0u; y < 128u; ++y) {
                for (u32 x = 0u; x < 128u; ++x) {
                    for (u32 channel = 0u; channel < 3u; ++channel) {
                        PPR_TEST_ASSERT(std::isfinite(hdrChannel_(blurred, x, y, channel)));
                    }
                }
            }

            // Extreme exposure and value stay finite through the chain.
            PostProcessSettings high = on;
            high.m_exposure_ev = 16.0f;
            const HdrPattern maximum{{65504.0f, 65504.0f, 65504.0f}};
            const auto finite = capture(high, maximum, 10u);
            for (u32 y = 0u; y < 10u; ++y) {
                for (u32 x = 0u; x < 10u; ++x) {
                    for (u32 channel = 0u; channel < 3u; ++channel) {
                        PPR_TEST_ASSERT(std::isfinite(hdrChannel_(finite, x, y, channel)));
                    }
                }
            }

            const auto ui = capture(high, two, 128u, rhi::Format::RGBA16Float, true);
            PPR_TEST_ASSERT(hdrChannel_(ui, 4u, 4u, 0u) == 0.125);
            PPR_TEST_ASSERT(hdrChannel_(ui, 4u, 4u, 1u) == 0.25);
            PPR_TEST_ASSERT(hdrChannel_(ui, 4u, 4u, 2u) == 0.5);

            const auto unorm = capture(on, two, 128u, rhi::Format::RGBA8Unorm);
            const auto srgb = capture(on, two, 128u, rhi::Format::RGBA8UnormSrgb);
            const auto encoded = gateTexel_(unorm, 64u, 64u);
            const auto hardware = gateTexel_(srgb, 64u, 64u);
            for (u32 channel = 0u; channel < 3u; ++channel) {
                const double value = hdrChannel_(glow, 64u, 64u, channel);
                const double srgb_value = value <= 0.0031308 ? value * 12.92
                                                             : 1.055 * std::pow(value, 1.0 / 2.4) - 0.055;
                PPR_TEST_ASSERT(std::abs(int(encoded[channel]) - int(hardware[channel])) <= 1);
                PPR_TEST_ASSERT(std::abs(double(encoded[channel]) - srgb_value * 255.0) < 1.5);
            }
        }

        PPR_UNIT_TEST (picture_hdr_punchy_matches_frozen_reference_and_single_encoding) {
            const auto rhi = SharedGpu::rhiService();
            const auto shaders = SharedGpu::shaderService();
            Renderer *const renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(rhi.isValid() and shaders.isValid() and renderer != nullptr);
            const auto program = hdrFixtureProgram_();
            PostProcessPass picture;
            PPR_TEST_ASSERT(not picture.initialize(*shaders, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not renderer->waitOnHost());
                PPR_TEST_ASSERT(not picture.shutdown());
            };

            const float invalid_inputs[] = {
                std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), 65505.0f};
            for (const float invalid: invalid_inputs) {
                PPR_TEST_ASSERT(validateHdrProducer_(std::span{&invalid, 1u}) == std::errc::invalid_argument);
            }

            const float exposures[] = {0.0f, 1.0f, -16.0f, 16.0f};
            std::array<GatePixels, std::size(exposures)> exposure_pixels{};
            for (u32 ev = 0u; ev < std::size(exposures); ++ev) {
                PostProcessSettings settings{};
                settings.m_auto_exposure = false;
                settings.m_bloom_enabled = false;
                settings.m_exposure_ev = exposures[ev];
                const auto pixels = captureHdr_(picture, *program, rhi::Format::RGBA16Float, settings);
                exposure_pixels[ev] = pixels;

                for (u32 patch = 0u; patch < 32u; ++patch) {
                    for (u32 channel = 0u; channel < 3u; ++channel) {
                        const double actual = hdrChannel_(pixels, patch * 4u + 2u, 64u, channel);
                        PPR_TEST_ASSERT(std::abs(actual - kHdrGoldens[patch].m_output[ev][channel]) < 0.003);
                    }
                }

                for (u32 patch = 16u; patch < 32u; ++patch) {
                    const double red = hdrChannel_(pixels, patch * 4u + 2u, 64u, 0u);
                    PPR_TEST_ASSERT(std::abs(red - hdrChannel_(pixels, patch * 4u + 2u, 64u, 1u)) < 0.002);
                    PPR_TEST_ASSERT(std::abs(red - hdrChannel_(pixels, patch * 4u + 2u, 64u, 2u)) < 0.002);
                }
            }

            // EV0 and EV1 are already captured above with identical settings;
            // reuse them for the one-stop relationship instead of re-rendering.
            const auto &normal = exposure_pixels[0u];
            const auto &exposed = exposure_pixels[1u];

            for (u32 channel = 0u; channel < 3u; ++channel) {
                PPR_TEST_ASSERT(
                    std::abs(
                        hdrChannel_(exposed, 14u * 4u + 2u, 64u, channel) -
                        hdrChannel_(normal, 15u * 4u + 2u, 64u, channel)) < 0.002);
            }

            PostProcessSettings linear_settings{};
            linear_settings.m_auto_exposure = false;
            linear_settings.m_bloom_enabled = false;
            const auto linear = captureHdr_(picture, *program, rhi::Format::RGBA16Float, linear_settings);
            const auto unorm = captureHdr_(picture, *program, rhi::Format::RGBA8Unorm, linear_settings);
            const auto srgb = captureHdr_(picture, *program, rhi::Format::RGBA8UnormSrgb, linear_settings);
            for (u32 patch = 0u; patch < 32u; ++patch) {
                const auto a = gateTexel_(unorm, patch * 4u + 2u, 64u);
                const auto b = gateTexel_(srgb, patch * 4u + 2u, 64u);
                for (u32 channel = 0u; channel < 3u; ++channel) {
                    const double value = hdrChannel_(linear, patch * 4u + 2u, 64u, channel);
                    const double encoded = value <= 0.0031308 ? value * 12.92
                                                              : 1.055 * std::pow(value, 1.0 / 2.4) - 0.055;
                    PPR_TEST_ASSERT(std::abs(int(a[channel]) - int(b[channel])) <= 1);
                    PPR_TEST_ASSERT(std::abs(double(a[channel]) - encoded * 255.0) < 1.5);
                }
            }

            // A native-resolution draw after presentation must remain outside
            // EV/AgX and keep the surface's color-space convention.
            PostProcessSettings ui_settings{};
            ui_settings.m_auto_exposure = false;
            ui_settings.m_bloom_enabled = false;
            ui_settings.m_exposure_ev = 16.0f;
            const auto ui = captureHdr_(picture, *program, rhi::Format::RGBA16Float, ui_settings, 64u, true);
            PPR_TEST_ASSERT(hdrChannel_(ui, 4u, 4u, 0u) == 0.125);
            PPR_TEST_ASSERT(hdrChannel_(ui, 4u, 4u, 1u) == 0.25);
            PPR_TEST_ASSERT(hdrChannel_(ui, 4u, 4u, 2u) == 0.5);

            checkBloomDisplay_(picture, *program);
        };

        PPR_UNIT_TEST (picture_hdr_rejected_policy_preserves_prepared_frame_and_history) {
            const auto rhi = SharedGpu::rhiService();
            const auto shaders = SharedGpu::shaderService();
            Renderer *const renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(rhi.isValid() and shaders.isValid() and renderer != nullptr);
            const auto program = hdrFixtureProgram_();
            PostProcessPass picture;
            PPR_TEST_ASSERT(not picture.initialize(*shaders, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not renderer->waitOnHost());
                PPR_TEST_ASSERT(not picture.shutdown());
            };

            // Invalid settings are rejected as a value-only precondition; no
            // backend work or exposure commit occurs for that attempt.
            const float invalid_exposures[] = {
                -16.01f, 16.01f, std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
                std::numeric_limits<float>::quiet_NaN()};
            for (const float invalid: invalid_exposures) {
                PostProcessSettings rejected{};
                rejected.m_exposure_ev = invalid;
                PPR_TEST_ASSERT(validatePostProcessSettings(rejected) == std::errc::invalid_argument);
            }

            PostProcessSettings accepted{};
            accepted.m_auto_exposure = false;
            accepted.m_bloom_enabled = false;
            accepted.m_exposure_ev = 0.0f;
            const auto original = captureHdr_(picture, *program, rhi::Format::RGBA16Float, accepted);

            // A real rejected attempt enters beginFrame and prepare. The invalid
            // binding is rejected before submission; discardUnsubmitted then
            // leaves the accepted picture path reusable. No exposure role is
            // exposed, so the subsequent byte-identical capture is the evidence
            // that the rejected attempt committed neither exposure nor output.
            auto &device = rhi->getDevice();
            rhi::ComPtr<rhi::ICommandQueue> rejected_queue;
            PPR_TEST_ASSERT(not make_error_code(device.getQueue(rhi::QueueType::Graphics, rejected_queue.writeRef())));
            rhi::ComPtr<rhi::ICommandEncoder> rejected_encoder;
            PPR_TEST_ASSERT(not make_error_code(rejected_queue->createCommandEncoder(rejected_encoder.writeRef())));

            const GridWorldIdentity rejected_world{
                .m_job_id = 1u, .m_world_generation = 1u, .m_content_fingerprint = 1u};
            PPR_TEST_ASSERT(not picture.beginFrame(
                device, int2{128, 128}, rejected_world, renderer->completedFenceValue(), accepted));
            const rhi::ComPtr<rhi::ITextureView> rejected_view = picture.outputTexture().getDefaultView();
            const PreRenderContext rejected_context{device, *rejected_encoder, renderer->completedFenceValue(), {}};
            const ResolvedHdrView mismatched_valid{
                .m_view = rejected_view,
                .m_world = rejected_world,
                .m_backing = int2{128, 128},
                .m_valid = int2{127, 128},
            };
            PPR_TEST_ASSERT(
                picture.prepare(rejected_context, mismatched_valid, accepted, TimeSpan{}) ==
                std::errc::invalid_argument);
            picture.discardUnsubmitted();

            // An invalid settings tuple is also rejected before any encoding.
            PostProcessSettings rejected_settings = accepted;
            rejected_settings.m_bloom_threshold = std::numeric_limits<float>::quiet_NaN();
            PPR_TEST_ASSERT(validatePostProcessSettings(rejected_settings) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(not picture.beginFrame(
                device, int2{128, 128}, rejected_world, renderer->completedFenceValue(), rejected_settings));
            const ResolvedHdrView valid_view{
                .m_view = picture.outputTexture().getDefaultView(),
                .m_world = rejected_world,
                .m_backing = int2{128, 128},
                .m_valid = int2{128, 128},
            };
            PPR_TEST_ASSERT(
                picture.prepare(rejected_context, valid_view, rejected_settings, TimeSpan{}) ==
                std::errc::invalid_argument);
            picture.discardUnsubmitted();

            const auto repeated = captureHdr_(picture, *program, rhi::Format::RGBA16Float, accepted);
            checkHdrIdentity_(original, repeated, 128u);

            PostProcessSettings brighter{};
            brighter.m_auto_exposure = false;
            brighter.m_bloom_enabled = false;
            brighter.m_exposure_ev = 1.0f;
            const auto replacement = captureHdr_(picture, *program, rhi::Format::RGBA16Float, brighter);
            PPR_TEST_ASSERT(hdrChannel_(replacement, 38u, 64u, 0u) != hdrChannel_(original, 38u, 64u, 0u));

            const auto held = captureHdr_(picture, *program, rhi::Format::RGBA16Float, brighter);
            checkHdrIdentity_(replacement, held, 128u);
        };

        // ------------------------------------------------------------------
        // spatial MSAA sample qualification and current-frame reconstruction
        // ------------------------------------------------------------------

        struct alignas(16) SpatialConstants {
            u32 m_source_extent[2]{};
            u32 m_output_extent[2]{};
            u32 m_sample_indices[4]{};
        };
        static_assert(sizeof(SpatialConstants) == 32u and alignof(SpatialConstants) == 16u);
        static_assert(PPR_OFFSETOF(SpatialConstants, m_output_extent) == 8u);
        static_assert(PPR_OFFSETOF(SpatialConstants, m_sample_indices) == 16u);

        struct SpatialCapture {
            GatePixels m_samples{}, m_resolved{}, m_reactive{};
        };

        [[nodiscard]] rhi::ComPtr<rhi::IShaderProgram> spatialProgram_(
            const shader::SharedModule &module, const std::span<const char *const> names) {
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            std::array<shader::ComPtr<shader::IEntryPoint>, 2> entries{};
            std::array<shader::IComponentType *, 2> pointers{};
            PPR_TEST_ASSERT(names.size() <= entries.size());
            for (u32 index = 0u; index < names.size(); ++index) {
                PPR_TEST_ASSERT(
                    not make_error_code(module->findEntryPointByName(names[index], entries[index].writeRef())));
                pointers[index] = entries[index].get();
            }

            rhi::ShaderProgramDesc description{};
            description.linkingStyle = rhi::LinkingStyle::SingleProgram;
            description.slangGlobalScope = module.get();
            description.slangEntryPoints = pointers.data();
            description.slangEntryPointCount = safe_narrowing(names.size());
            rhi::ComPtr<rhi::IShaderProgram> program;
            shader::Diagnose diagnostics;
            PPR_TEST_ASSERT(not make_error_code(
                rhi->getDevice().createShaderProgram(description, program.writeRef(), diagnostics.writeRef())));
            return program;
        }

        // Immutable setup only: no roots, bindings, render targets or per-case
        // constants enter this owner. Captures borrow it through their existing
        // completion guard, which fail-stops on unknown submission quiescence.
        struct SpatialPrograms {
            shader::SharedModule m_fixture{}, m_spatial{};
            rhi::ComPtr<rhi::IShaderProgram> m_graphics{}, m_dump_program{}, m_resolve_program{}, m_sample_program{};
            rhi::ComPtr<rhi::IRenderPipeline> m_raster{}, m_sample_raster{};
            rhi::ComPtr<rhi::IComputePipeline> m_dump_pipeline{}, m_resolve_pipeline{};
        };

        void initializeSpatialPrograms_(SpatialPrograms &family) {
            const auto shaders = SharedGpu::shaderService();
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(shaders.isValid() and rhi.isValid());
            auto &device = rhi->getDevice();

            // Real geometry determines probe coverage. Synthetic data uses a
            // separate explicit coverage mask. Mode 5 measures the backend's
            // actual per-sample attribute positions; it is qualification, not
            // a shading path.
            constexpr string_literal source = R"(
struct Fixture { uint2 extent; uint mode; uint sample_index; uint4 mapping; };
ConstantBuffer<Fixture> g_fixture;
Texture2DMS<float4,4> g_samples;
RWTexture2D<float4> g_dump;
struct Vertex { float4 position:SV_Position; float2 pixel:TEXCOORD0; };
[shader("vertex")]
Vertex vertexSpatialFixture(uint id:SV_VertexID, uint instance:SV_InstanceID) {
    Vertex output;
    if (g_fixture.mode == 0u) {
        uint2 pixel = uint2(instance % g_fixture.extent.x, instance / g_fixture.extent.x);
        float threshold = (float(pixel.x) + 0.5) / float(g_fixture.extent.x);
        float2 corners[6] = {float2(0,0),float2(1,0),float2(0,1),
            float2(0,1),float2(1,0),float2(1,1)};
        float2 size = (pixel.y & 1u) == 0u ? float2(threshold,1) : float2(1,threshold);
        float2 uv = (float2(pixel) + corners[id] * size) / float2(g_fixture.extent);
        output.position = float4(uv * float2(2,-2) + float2(-1,1), 0, 1);
        output.pixel = uv * float2(g_fixture.extent);
    } else {
        float2 uv = float2((id << 1u) & 2u, id & 2u);
        output.position = float4(uv * float2(2,-2) + float2(-1,1), 0, 1);
        output.pixel = uv * float2(g_fixture.extent);
    }
    return output;
}
struct Fragment { float4 color:SV_Target; uint coverage:SV_Coverage; };
[shader("fragment")]
Fragment fragmentSpatialFixture(Vertex input) {
    Fragment output;
    output.color = float4(1);
    output.coverage = 15u;
    if (g_fixture.mode == 0u) { return output; }
    uint canonical = 0u;
    for (uint index=0u; index<4u; ++index) {
        if (g_fixture.mapping[index] == g_fixture.sample_index) { canonical = index; }
    }
    uint2 p = uint2(input.position.xy);
    if (g_fixture.mode == 1u) {
        output.color = float4(float((p.x*7u+p.y*3u+canonical*11u)%29u)*0.25-2.0,
            float((p.x*5u+p.y*13u+canonical*7u)%31u)*0.5,
            float((p.x*17u+p.y*11u+canonical*3u)%23u)*0.125-1.0,1);
    } else if (g_fixture.mode == 2u) {
        output.color = float4(16,-2,0.25,1);
    } else if (g_fixture.mode == 3u) {
        float2 positions[4] = {float2(0.375,0.125),float2(0.875,0.375),
            float2(0.125,0.625),float2(0.625,0.875)};
        float2 xy = float2(p) + positions[canonical];
        output.color = float4(xy,2*xy.x+3*xy.y,1);
    } else { output.color = float4(0,0,0,1); }
    output.coverage = 1u << g_fixture.sample_index;
    return output;
}
[shader("fragment")]
float4 fragmentSamplePositions(Vertex input, uint sample:SV_SampleIndex) : SV_Target {
    float2 position = EvaluateAttributeAtSample(input.pixel, sample);
    return float4(position, float(sample), 1);
}
[shader("compute")]
[numthreads(8,8,1)]
void dumpSpatialSamples(uint3 id:SV_DispatchThreadID) {
    if (any(id.xy >= g_fixture.extent)) { return; }
    for (uint index=0u; index<4u; ++index) {
        g_dump[uint2(id.x*4u+index,id.y)] = g_samples.Load(int2(id.xy),index);
    }
}
)";
            PPR_TEST_ASSERT(not shaders->loadModuleFromSource(
                "spatial_fixture", "spatial_fixture.slang", source, family.m_fixture.writeRef()));

            const char *const graphics_names[] = {"vertexSpatialFixture", "fragmentSpatialFixture"};
            const char *const sample_names[] = {"vertexSpatialFixture", "fragmentSamplePositions"};
            const char *const dump_names[] = {"dumpSpatialSamples"};
            family.m_graphics = spatialProgram_(family.m_fixture, graphics_names);
            family.m_sample_program = spatialProgram_(family.m_fixture, sample_names);
            family.m_dump_program = spatialProgram_(family.m_fixture, dump_names);

            PPR_TEST_ASSERT(not shaders->loadModuleFromFile(
                std::filesystem::current_path() / "shaders" / "spatial_msaa4.slang", "spatial_msaa4",
                family.m_spatial.writeRef()));

            auto *const layout = family.m_spatial->getLayout();
            bool reflected = false;
            for (unsigned index = 0u; layout != nullptr and index < layout->getParameterCount(); ++index) {
                auto *const parameter = layout->getParameterByIndex(index);
                if (std::string_view{parameter->getName()} != "g_spatial") {
                    continue;
                }

                auto *const type = parameter->getTypeLayout()->getElementTypeLayout();
                PPR_TEST_ASSERT(type != nullptr and type->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM) == 32u);
                PPR_TEST_ASSERT(type->getFieldCount() == 3u);
                PPR_TEST_ASSERT(type->getFieldByIndex(1u)->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM) == 8u);
                PPR_TEST_ASSERT(type->getFieldByIndex(2u)->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM) == 16u);

                reflected = true;
            }

            PPR_TEST_ASSERT(reflected);

            const char *const resolve_names[] = {"resolveSpatialMsaa4"};
            family.m_resolve_program = spatialProgram_(family.m_spatial, resolve_names);

            rhi::ColorTargetDesc color{};
            color.format = rhi::Format::RGBA16Float;
            rhi::RenderPipelineDesc raster_description{};
            raster_description.program = family.m_graphics.get();
            raster_description.targets = &color;
            raster_description.targetCount = 1u;
            raster_description.multisample.sampleCount = 4u;
            raster_description.multisample.sampleQuality = rhi->sceneMsaa4Capabilities().m_sample_quality;
            raster_description.rasterizer.cullMode = rhi::CullMode::None;
            raster_description.depthStencil.depthTestEnable = false;
            raster_description.depthStencil.depthWriteEnable = false;
            PPR_TEST_ASSERT(
                not make_error_code(device.createRenderPipeline(raster_description, family.m_raster.writeRef())));

            raster_description.program = family.m_sample_program.get();
            PPR_TEST_ASSERT(not make_error_code(
                device.createRenderPipeline(raster_description, family.m_sample_raster.writeRef())));

            rhi::ComputePipelineDesc compute_description{};
            compute_description.program = family.m_dump_program.get();
            PPR_TEST_ASSERT(not make_error_code(
                device.createComputePipeline(compute_description, family.m_dump_pipeline.writeRef())));

            compute_description.program = family.m_resolve_program.get();
            PPR_TEST_ASSERT(not make_error_code(
                device.createComputePipeline(compute_description, family.m_resolve_pipeline.writeRef())));
        }

        [[nodiscard]] SpatialCapture captureSpatial_(
            const SpatialPrograms &family, const u32 width, const u32 height, const u32 mode,
            const std::array<u32, 4> &mapping, GridPass *const grid, const CameraSnapshot *const camera,
            const bool spatial_policy = true,
            const std::optional<std23::function_ref<void(FenceCompletionValue)>> after_submit = std::nullopt,
            const bool draw_terrain = true, const bool draw_particles = true, const bool reactive = false,
            TrianglePass *const triangles = nullptr, const bool occluded = false) {
            const auto shaders = SharedGpu::shaderService();
            const auto rhi = SharedGpu::rhiService();
            Renderer *const renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(shaders.isValid() and rhi.isValid() and renderer != nullptr);
            auto &device = rhi->getDevice();
            const auto &graphics = family.m_graphics;
            const auto &sample_program = family.m_sample_program;
            const auto &dump_program = family.m_dump_program;
            const auto &resolve_program = family.m_resolve_program;
            const auto &raster = family.m_raster;
            const auto &sample_raster = family.m_sample_raster;
            const auto &dump_pipeline = family.m_dump_pipeline;
            const auto &resolve_pipeline = family.m_resolve_pipeline;

            if (grid != nullptr) {
                PPR_TEST_ASSERT(camera != nullptr);

                PPR_TEST_ASSERT(not grid->update(TimeSpan{}, *camera, spatial_policy));

                for (;;) {
                    PPR_TEST_ASSERT(not renderer->retireCompletedFrames());
                    const auto ready = grid->tryPrepareCellUploads(device, renderer->completedFenceValue());
                    PPR_TEST_ASSERT(ready.has_value());
                    if (*ready) {
                        break;
                    }

                    PPR_TEST_ASSERT(not renderer->waitOnHost());
                }
            }

            const u32 scene_sample_quality = rhi->sceneMsaa4Capabilities().m_sample_quality;
            const auto make_texture = [&](const u32 x, const u32 y, const bool multisample) {
                rhi::TextureDesc description{};
                description.type = multisample ? rhi::TextureType::Texture2DMS : rhi::TextureType::Texture2D;
                description.size = {x, y, 1u};
                description.sampleCount = multisample ? 4u : 1u;
                description.sampleQuality = multisample ? scene_sample_quality : 0u;
                description.format = rhi::Format::RGBA16Float;
                description.usage = static_cast<rhi::TextureUsage>(
                    static_cast<u32>(rhi::TextureUsage::ShaderResource) |
                    (multisample ? static_cast<u32>(rhi::TextureUsage::RenderTarget)
                                 : static_cast<u32>(rhi::TextureUsage::UnorderedAccess) |
                                       static_cast<u32>(rhi::TextureUsage::CopySource)));
                description.defaultState = multisample ? rhi::ResourceState::RenderTarget
                                                       : rhi::ResourceState::UnorderedAccess;
                rhi::ComPtr<rhi::ITexture> texture;
                PPR_TEST_ASSERT(not make_error_code(device.createTexture(description, nullptr, texture.writeRef())));
                return texture;
            };

            PPR_TEST_ASSERT(not reactive or grid != nullptr or triangles != nullptr);
            const auto samples = make_texture(width, height, true);
            rhi::ComPtr<rhi::ITexture> reactive_samples, reactive_dump;
            rhi::ComPtr<rhi::ITextureView> reactive_view, reactive_dump_view;
            if (reactive) {
                auto descriptor = samples->getDesc();
                descriptor.format = rhi::Format::R8Unorm;
                PPR_TEST_ASSERT(
                    not make_error_code(device.createTexture(descriptor, nullptr, reactive_samples.writeRef())));
                PPR_TEST_ASSERT(not make_error_code(reactive_samples->getDefaultView(reactive_view.writeRef())));
                reactive_dump = make_texture(width * 4u, height, false);
                PPR_TEST_ASSERT(not make_error_code(reactive_dump->getDefaultView(reactive_dump_view.writeRef())));
            }
            rhi::ComPtr<rhi::ITexture> depth;
            rhi::ComPtr<rhi::ITextureView> depth_view;
            if (grid != nullptr or triangles != nullptr) {
                rhi::TextureDesc description{};
                description.type = rhi::TextureType::Texture2DMS;
                description.size = {width, height, 1u};
                description.sampleCount = 4u;
                description.sampleQuality = scene_sample_quality;
                description.format = rhi::Format::D32Float;
                description.usage = rhi::TextureUsage::DepthStencil;
                description.defaultState = rhi::ResourceState::DepthWrite;
                PPR_TEST_ASSERT(not make_error_code(device.createTexture(description, nullptr, depth.writeRef())));
                PPR_TEST_ASSERT(not make_error_code(depth->getDefaultView(depth_view.writeRef())));
            }

            const auto dump = make_texture(width * 4u, height, false);
            const auto resolved = make_texture(width * 2u, height * 2u, false);
            const auto target = makeRenderTarget_(device, 1u);
            PPR_TEST_ASSERT(target.has_value());
            rhi::ComPtr<rhi::ITextureView> samples_view, dump_view, resolved_view;
            PPR_TEST_ASSERT(not make_error_code(samples->getDefaultView(samples_view.writeRef())));
            PPR_TEST_ASSERT(not make_error_code(dump->getDefaultView(dump_view.writeRef())));
            PPR_TEST_ASSERT(not make_error_code(resolved->getDefaultView(resolved_view.writeRef())));

            std::array<rhi::ComPtr<rhi::IShaderObject>, 7> roots{};
            PPR_DEFER {
                // A failed submit may have executed; prove completion before
                // releasing roots, pipelines, views or their textures.
                if (renderer->waitOnHost()) {
                    hal::fatalExit("spatial-fixture-completion-unknown");
                }
            };

            struct alignas(16) Fixture {
                u32 m_extent[2]{}, m_mode{}, m_sample_index{}, m_mapping[4]{};
            };
            static_assert(sizeof(Fixture) == 32u and alignof(Fixture) == 16u);
            static_assert(PPR_OFFSETOF(Fixture, m_mapping) == 16u);

            Fixture values{};
            values.m_extent[0] = width;
            values.m_extent[1] = height;
            values.m_mode = mode;
            std::copy(mapping.begin(), mapping.end(), values.m_mapping);

            const auto bind_fixture = [&](const u32 index, rhi::IShaderProgram &program) {
                PPR_TEST_ASSERT(not make_error_code(device.createRootShaderObject(&program, roots[index].writeRef())));

                rhi::ShaderCursor constants{};
                PPR_TEST_ASSERT(
                    not make_error_code(rhi::ShaderCursor{roots[index].get()}["g_fixture"].getDereferenced(constants)));
                PPR_TEST_ASSERT(not make_error_code(constants.setData(&values, sizeof(values))));
            };

            for (u32 index = 0u; index < ((mode == 0u or mode == 5u) ? 1u : 4u); ++index) {
                values.m_sample_index = index;
                bind_fixture(index, *(mode == 5u ? sample_program : graphics));
            }

            bind_fixture(4u, *dump_program);
            PPR_TEST_ASSERT(not make_error_code(
                rhi::ShaderCursor{roots[4].get()}["g_samples"].setBinding(rhi::Binding(samples_view))));
            PPR_TEST_ASSERT(
                not make_error_code(rhi::ShaderCursor{roots[4].get()}["g_dump"].setBinding(rhi::Binding(dump_view))));

            if (reactive) {
                // The existing float4 MSAA dump accepts normalized scalar SRVs;
                // its red component preserves the actual per-sample R8 mask.
                bind_fixture(6u, *dump_program);
                PPR_TEST_ASSERT(not make_error_code(
                    rhi::ShaderCursor{roots[6].get()}["g_samples"].setBinding(rhi::Binding(reactive_view))));
                PPR_TEST_ASSERT(not make_error_code(
                    rhi::ShaderCursor{roots[6].get()}["g_dump"].setBinding(rhi::Binding(reactive_dump_view))));
            }

            PPR_TEST_ASSERT(
                not make_error_code(device.createRootShaderObject(resolve_program.get(), roots[5].writeRef())));

            SpatialConstants constants{};
            constants.m_source_extent[0] = width;
            constants.m_source_extent[1] = height;
            constants.m_output_extent[0] = width * 2u;
            constants.m_output_extent[1] = height * 2u;
            std::copy(mapping.begin(), mapping.end(), constants.m_sample_indices);
            rhi::ShaderCursor spatial_constants{};
            PPR_TEST_ASSERT(
                not make_error_code(rhi::ShaderCursor{roots[5].get()}["g_spatial"].getDereferenced(spatial_constants)));
            PPR_TEST_ASSERT(not make_error_code(spatial_constants.setData(&constants, sizeof(constants))));
            PPR_TEST_ASSERT(not make_error_code(
                rhi::ShaderCursor{roots[5].get()}["g_source"].setBinding(rhi::Binding(samples_view))));
            PPR_TEST_ASSERT(not make_error_code(
                rhi::ShaderCursor{roots[5].get()}["g_output"].setBinding(rhi::Binding(resolved_view))));

            const auto prepare = [&](const PreRenderContext &context) -> std::error_code {
                if (grid != nullptr) {
                    PPR_RETURN_ERROR_ON_FAIL(
                        GridMaterialGate, grid->prepareBackgroundInputs(
                                              context, *camera, rhi::Viewport::fromSize(float(width), float(height)),
                                              rhi::ScissorRect::fromSize(width, height)));
                    PPR_RETURN_ERROR_ON_FAIL(
                        GridMaterialGate, grid->prepareBackground(
                                              context, *camera, rhi::Viewport::fromSize(float(width), float(height)),
                                              rhi::ScissorRect::fromSize(width, height)));
                    PPR_RETURN_ERROR_ON_FAIL(GridMaterialGate, grid->prepareGpuParticles(context));
                    PPR_RETURN_ERROR_ON_FAIL(GridMaterialGate, grid->prepareGpuVisibility(context));
                    const auto viewport = rhi::Viewport::fromSize(float(width), float(height));
                    const auto scissor = rhi::ScissorRect::fromSize(width, height);
                    PPR_RETURN_ERROR_ON_FAIL(
                        GridMaterialGate, grid->prepareParticleSurface(context, *camera, viewport, scissor));
                }

                const rhi::SubresourceRange range{.layer = 0u, .layerCount = 1u, .mip = 0u, .mipCount = 1u};
                const std::array<rhi::RenderPassColorAttachment, 2> attachments{
                    rhi::RenderPassColorAttachment{.view = samples_view, .clearValue = {0, 0, 0, 0}},
                    rhi::RenderPassColorAttachment{.view = reactive_view, .clearValue = {0, 0, 0, 0}},
                };
                rhi::RenderPassDesc description{};
                description.colorAttachments = attachments.data();
                description.colorAttachmentCount = reactive ? 2u : 1u;
                rhi::RenderPassDepthStencilAttachment depth_attachment{};
                if (depth_view) {
                    depth_attachment.view = depth_view;
                    depth_attachment.depthClearValue = occluded ? 0.0f : 1.0f;
                    description.depthStencilAttachment = &depth_attachment;
                }

                auto *const pass = context.m_encoder.beginRenderPass(description);
                PPR_RETURN_ERROR_ON_FAIL(
                    GridMaterialGate, pass != nullptr ? std::error_code{} : std::make_error_code(std::errc::io_error));

                {
                    PPR_DEFER {
                        pass->end();
                    };

                    pass->setRenderState(
                        {.viewports = {rhi::Viewport::fromSize(float(width), float(height))},
                            .viewportCount = 1u,
                            .scissorRects = {rhi::ScissorRect::fromSize(width, height)},
                            .scissorRectCount = 1u,
                            .vertexBuffers = {},
                            .indexBuffer = {}});

                    if (grid != nullptr) {
                        RenderPipelineSignature spatial_signature{};
                        spatial_signature.m_color_formats[0] = rhi::Format::RGBA16Float;
                        spatial_signature.m_color_format_count = reactive ? 2u : 1u;
                        spatial_signature.m_color_formats[1] = rhi::Format::R8Unorm;
                        spatial_signature.m_depth_stencil_format = rhi::Format::D32Float;
                        spatial_signature.m_sample_count = SampleCount::x4;
                        spatial_signature.m_sample_quality = scene_sample_quality;
                        const RenderPipelineKey key(spatial_signature);
                        FenceWaitHook wait{};
                        if (context.m_wait_for_fence) {
                            wait = FenceWaitHook{[&context](const FenceCompletionValue value) {
                                return context.m_wait_for_fence(value);
                            }};
                        }

                        const DrawContext draw_context{
                            .m_device = device,
                            .m_pass = *pass,
                            .m_render_pipeline_key = key,
                            .m_viewport = rhi::Viewport::fromSize(float(width), float(height)),
                            .m_scissor = rhi::ScissorRect::fromSize(width, height),
                            .m_target_extent = int2{int(width), int(height)},
                            .m_completed_fence_value = context.m_completed_fence_value,
                            .m_wait_for_fence = std::move(wait),
                        };
                        PPR_RETURN_ERROR_ON_FAIL(GridMaterialGate, grid->renderBackground(draw_context));
                        if (draw_terrain) {
                            PPR_RETURN_ERROR_ON_FAIL(GridMaterialGate, grid->renderGpuIndirect(draw_context));
                        }
                        if (draw_particles) {
                            PPR_RETURN_ERROR_ON_FAIL(GridMaterialGate, grid->renderParticles(draw_context));
                        }
                    } else if (triangles != nullptr) {
                        RenderPipelineSignature triangle_signature{};
                        triangle_signature.m_color_formats[0] = rhi::Format::RGBA16Float;
                        triangle_signature.m_color_formats[1] = rhi::Format::R8Unorm;
                        triangle_signature.m_color_format_count = 2u;
                        triangle_signature.m_depth_stencil_format = rhi::Format::D32Float;
                        triangle_signature.m_sample_count = SampleCount::x4;
                        triangle_signature.m_sample_quality = scene_sample_quality;
                        const RenderPipelineKey key(triangle_signature);
                        FenceWaitHook wait{};
                        if (context.m_wait_for_fence) {
                            wait = FenceWaitHook{[&context](const FenceCompletionValue value) {
                                return context.m_wait_for_fence(value);
                            }};
                        }

                        const DrawContext draw_context{
                            .m_device = device,
                            .m_pass = *pass,
                            .m_render_pipeline_key = key,
                            .m_viewport = rhi::Viewport::fromSize(float(width), float(height)),
                            .m_scissor = rhi::ScissorRect::fromSize(width, height),
                            .m_target_extent = int2{int(width), int(height)},
                            .m_completed_fence_value = context.m_completed_fence_value,
                            .m_wait_for_fence = std::move(wait),
                        };
                        PPR_RETURN_ERROR_ON_FAIL(GridMaterialGate, triangles->render(draw_context));
                    } else if (mode == 5u) {
                        pass->bindPipeline(sample_raster, roots[0]);
                        pass->draw({.vertexCount = 3u, .instanceCount = 1u});
                    } else {
                        for (u32 index = 0u; index < (mode == 0u ? 1u : 4u); ++index) {
                            pass->bindPipeline(raster, roots[index]);
                            pass->draw(
                                {.vertexCount = mode == 0u ? 6u : 3u,
                                    .instanceCount = mode == 0u ? width * height : 1u});
                        }
                    }
                }

                context.m_encoder.setTextureState(samples, range, rhi::ResourceState::ShaderResource);
                if (reactive) {
                    context.m_encoder.setTextureState(reactive_samples, range, rhi::ResourceState::ShaderResource);
                }

                auto *const compute = context.m_encoder.beginComputePass();
                PPR_RETURN_ERROR_ON_FAIL(
                    GridMaterialGate,
                    compute != nullptr ? std::error_code{} : std::make_error_code(std::errc::io_error));

                compute->bindPipeline(dump_pipeline, roots[4]);
                compute->dispatchCompute((width + 7u) / 8u, (height + 7u) / 8u, 1u);

                if (reactive) {
                    compute->bindPipeline(dump_pipeline, roots[6]);
                    compute->dispatchCompute((width + 7u) / 8u, (height + 7u) / 8u, 1u);
                }

                if (mode != 0u and mode != 5u) {
                    compute->bindPipeline(resolve_pipeline, roots[5]);
                    compute->dispatchCompute((width + 7u) / 8u, (height + 7u) / 8u, 1u);
                }

                compute->end();
                return {};
            };

            PPR_TEST_ASSERT(not renderer->renderToTexture(targetRef_(target), {}, {}, PreRenderCallback{prepare}));
            if (grid != nullptr) {
                grid->notifyFrameSubmitted(renderer->lastSubmittedFenceValue());
            }

            if (triangles != nullptr) {
                triangles->notifyFrameSubmitted(renderer->lastSubmittedFenceValue());
            }

            if (after_submit) {
                (*after_submit)(renderer->lastSubmittedFenceValue());
            }

            PPR_TEST_ASSERT(not renderer->waitOnHost());

            const auto sample_pixels = readback_(device, *dump, width * 4u);
            PPR_TEST_ASSERT(sample_pixels.has_value());
            SpatialCapture capture{};
            capture.m_samples = *sample_pixels;
            if (mode != 0u and mode != 5u) {
                const auto output_pixels = readback_(device, *resolved, width * 2u);
                PPR_TEST_ASSERT(output_pixels.has_value());
                capture.m_resolved = *output_pixels;
            }

            if (reactive) {
                const auto mask_pixels = readback_(device, *reactive_dump, width * 4u);
                PPR_TEST_ASSERT(mask_pixels.has_value());
                capture.m_reactive = *mask_pixels;
                for (u32 y = 0u; y < height; ++y) {
                    for (u32 x = 0u; x < width * 4u; ++x) {
                        const auto value = hdrChannel_(capture.m_reactive, x, y, 0u);
                        PPR_TEST_ASSERT(value == 0.0 or value == 1.0);
                    }
                }
            }

            return capture;
        }

        [[nodiscard]] SpatialCapture captureSpatial_(
            const u32 width, const u32 height, const u32 mode, const std::array<u32, 4> &mapping,
            GridPass *const grid = nullptr, const CameraSnapshot *const camera = nullptr) {
            SpatialPrograms family;
            initializeSpatialPrograms_(family);

            return captureSpatial_(family, width, height, mode, mapping, grid, camera);
        }

        [[nodiscard]] std::array<u32, 4> qualifySpatialSamples_(UnitTest::IRun &_) {
            SpatialPrograms family;
            initializeSpatialPrograms_(family);

            const auto capture = captureSpatial_(family, 16u, 8u, 0u, {0u, 1u, 2u, 3u}, nullptr, nullptr);
            constexpr u32 positions[4][2] = {{6u, 2u}, {14u, 6u}, {2u, 10u}, {10u, 14u}};
            std::array<u32, 4> mapping{};
            u32 seen = 0u;
            for (u32 sample = 0u; sample < 4u; ++sample) {
                u32 recovered[2]{};
                for (u32 axis = 0u; axis < 2u; ++axis) {
                    for (u32 repeat = 0u; repeat < 4u; ++repeat) {
                        u32 zeros = 0u;
                        bool covered = false;
                        for (u32 threshold = 0u; threshold < 16u; ++threshold) {
                            const double value = hdrChannel_(
                                capture.m_samples, threshold * 4u + sample, repeat * 2u + axis, 0u);
                            PPR_TEST_ASSERT(value == 0.0 or value == 1.0);
                            PPR_TEST_ASSERT(not covered or value == 1.0);
                            covered = value == 1.0;
                            zeros += value == 0.0 ? 1u : 0u;
                        }

                        PPR_TEST_ASSERT(covered);
                        if (repeat == 0u) {
                            recovered[axis] = zeros;
                        }

                        PPR_TEST_ASSERT(recovered[axis] == zeros);
                    }
                }

                u32 canonical = 4u;
                for (u32 index = 0u; index < 4u; ++index) {
                    if (recovered[0] == positions[index][0] and recovered[1] == positions[index][1]) {
                        canonical = index;
                    }
                }

                PPR_TEST_ASSERT(canonical < 4u and (seen & (1u << canonical)) == 0u);

                mapping[canonical] = sample;
                seen |= 1u << canonical;

                // Nominal +/-1/32 brackets also inherit rasterizer subpixel
                // quantization; they do not establish exact/global locations.
                _.log(
                    std::format(
                        "SPATIAL_MSAA4 native={} nominal_x_bracket=({},{}) nominal_y_bracket=({},{})", sample,
                        (double(recovered[0]) - 0.5) / 16.0, (double(recovered[0]) + 0.5) / 16.0,
                        (double(recovered[1]) - 0.5) / 16.0, (double(recovered[1]) + 0.5) / 16.0));
            }

            PPR_TEST_ASSERT(seen == 15u);
            _.log(
                std::format(
                    "SPATIAL_MSAA4 measured canonical-to-native indices={},{},{},{}", mapping[0], mapping[1],
                    mapping[2], mapping[3]));

            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            const auto capabilities = rhi->sceneMsaa4Capabilities();
            if (capabilities.m_standard_sample_locations) {
                for (u32 index = 0u; index < mapping.size(); ++index) {
                    PPR_TEST_ASSERT(mapping[index] == index);
                    PPR_TEST_ASSERT(capabilities.m_sample_positions[index].x == float(positions[index][0]) / 16.0f);
                    PPR_TEST_ASSERT(capabilities.m_sample_positions[index].y == float(positions[index][1]) / 16.0f);
                }
            }

            // The threshold sweep above only brackets each location. Mode 5
            // evaluates the pixel-coordinate plane at every sample, so it states
            // the actual backend positions and index order exactly.
            const auto measured = captureSpatial_(family, 16u, 8u, 5u, {0u, 1u, 2u, 3u}, nullptr, nullptr);
            constexpr double exact[4][2] = {
                {3.0 / 8.0, 1.0 / 8.0}, {7.0 / 8.0, 3.0 / 8.0}, {1.0 / 8.0, 5.0 / 8.0}, {5.0 / 8.0, 7.0 / 8.0}};
            for (u32 y = 0u; y < 8u; ++y) {
                for (u32 x = 0u; x < 16u; ++x) {
                    for (u32 native = 0u; native < 4u; ++native) {
                        u32 canonical = 4u;
                        for (u32 index = 0u; index < 4u; ++index) {
                            if (mapping[index] == native) {
                                canonical = index;
                            }
                        }

                        PPR_TEST_ASSERT(canonical < 4u);
                        const double measured_x = hdrChannel_(measured.m_samples, x * 4u + native, y, 0u);
                        const double measured_y = hdrChannel_(measured.m_samples, x * 4u + native, y, 1u);
                        PPR_TEST_ASSERT(std::abs(measured_x - (double(x) + exact[canonical][0])) <= 1e-4);
                        PPR_TEST_ASSERT(std::abs(measured_y - (double(y) + exact[canonical][1])) <= 1e-4);
                        PPR_TEST_ASSERT(hdrChannel_(measured.m_samples, x * 4u + native, y, 2u) == canonical);
                    }
                }
            }

            _.log(
                std::format(
                    "SPATIAL_MSAA4 exact sample positions confirmed for all pixels: (3/8,1/8)(7/8,3/8)(1/8,5/8)(5/8,7/8)"));
            return mapping;
        }

        [[nodiscard]] std::array<double, 3> spatialReference_(
            const GatePixels &samples, const u32 width, const u32 height, const std::array<u32, 4> &mapping,
            const u32 output_x, const u32 output_y) {
            struct Point {
                std::array<double, 3> m_color{};
                int m_x{}, m_y{};
            };

            constexpr int offsets[5][2] = {{0, 0}, {-1, 0}, {1, 0}, {0, -1}, {0, 1}};
            constexpr int positions[4][2] = {{1, 0}, {3, 1}, {0, 2}, {2, 3}};
            std::array<Point, 20> points{};
            for (u32 pixel = 0u; pixel < 5u; ++pixel) {
                const int x = std::clamp(int(output_x / 2u) + offsets[pixel][0], 0, int(width) - 1);
                const int y = std::clamp(int(output_y / 2u) + offsets[pixel][1], 0, int(height) - 1);
                for (u32 sample = 0u; sample < 4u; ++sample) {
                    auto &point = points[pixel * 4u + sample];
                    point.m_x = offsets[pixel][0] * 4 + positions[sample][0];
                    point.m_y = offsets[pixel][1] * 4 + positions[sample][1];
                    for (u32 channel = 0u; channel < 3u; ++channel) {
                        point.m_color[channel] = hdrChannel_(samples, u32(x) * 4u + mapping[sample], u32(y), channel);
                    }
                }
            }

            const auto grid = [&](const int x, const int y) {
                const Point *left{}, *right{}, *up{}, *down{};
                for (const auto &point: points) {
                    if (point.m_x == x and point.m_y == y) {
                        return point.m_color;
                    }

                    if (point.m_y == y and point.m_x < x and (left == nullptr or point.m_x > left->m_x)) {
                        left = &point;
                    }
                    if (point.m_y == y and point.m_x > x and (right == nullptr or point.m_x < right->m_x)) {
                        right = &point;
                    }
                    if (point.m_x == x and point.m_y < y and (up == nullptr or point.m_y > up->m_y)) {
                        up = &point;
                    }
                    if (point.m_x == x and point.m_y > y and (down == nullptr or point.m_y < down->m_y)) {
                        down = &point;
                    }
                }

                PPR_TEST_ASSERT(left != nullptr and right != nullptr and up != nullptr and down != nullptr);

                const auto luminance = [](const Point &point) {
                    return point.m_color[0] * 0.25 + point.m_color[1] * 0.5 + point.m_color[2] * 0.25;
                };

                const double horizontal = std::max(1.0e-5, std::abs(luminance(*left) - luminance(*right)));
                const double vertical = std::max(1.0e-5, std::abs(luminance(*up) - luminance(*down)));
                const double weight = vertical / (horizontal + vertical);
                std::array<double, 3> result{};
                for (u32 channel = 0u; channel < 3u; ++channel) {
                    result[channel] = 0.5 * (weight * (left->m_color[channel] + right->m_color[channel]) +
                                                (1.0 - weight) * (up->m_color[channel] + down->m_color[channel]));
                }

                return result;
            };

            std::array<double, 3> result{};
            for (int row = 0; row < 2; ++row) {
                for (int column = 0; column < 2; ++column) {
                    const auto value = grid(int(output_x % 2u) * 2 + column, int(output_y % 2u) * 2 + row);
                    for (u32 channel = 0u; channel < 3u; ++channel) {
                        result[channel] += value[channel] * 0.25;
                    }
                }
            }

            return result;
        }

        [[nodiscard]] CameraSnapshot spatialGridCamera_(
            const u32 width, const u32 height, const float x = 124.7f, const float y = 60.0f, const float span = 8.0f) {
            CameraModel model{};
            model.m_camera_mode = ECameraProjection::orthographic;
            model.m_origin = float3{x, y, -0.5f};
            model.m_ortho_scale = span / float(width);
            Camera camera{ECameraProjection::orthographic};
            camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, int(width), int(height)}});
            return camera.getSnapshot();
        }

        [[nodiscard]] GridPass::GridStagedFrame spatialGridFixture_(
            const u32 shape, const u32 normal = 4u, const float emission = 0.0f,
            const bool patterned_background = false) {
            GridTerrainVisual red{};
            red.m_material_id = 1u;
            red.m_color_rgba = 0xff0000ffu;
            red.m_normal_texture_index = normal;
            red.m_emissive_rgb[0] = 1.0f;
            red.m_emissive_strength = emission;
            auto stage = opticalGridFixture_(red, 0u, true);
            stage.m_has_catalog = true;
            if (not patterned_background) {
                const auto black = goldenOrmFixture_("spatial_background_black.png", {0u, 0u, 0u});
                PPR_TEST_ASSERT(black.has_value());
                for (u32 layer = 0u; layer < 4u; ++layer) {
                    stage.m_terrain_images[layer] = *black;
                }
            }

            auto green = red;
            green.m_material_id = 2u;
            green.m_color_rgba = 0x00ff00ffu;
            green.m_emissive_rgb[0] = 0.0f;
            green.m_emissive_rgb[1] = 1.0f;
            stage.m_terrain_visuals.push_back(green);
            stage.m_tiles.push_back(
                GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = {128, 0, 256, 128}, .m_chunk_id = 1u});
            auto second = stage.m_uploads.front();
            second.m_chunk_id = 1u;
            second.m_payload.m_rect[0] = 128.0f;
            second.m_payload.m_rect[2] = 256.0f;
            stage.m_uploads.push_back(std::move(second));

            for (u32 chunk = 0u; chunk < 2u; ++chunk) {
                auto &cells = stage.m_uploads[chunk].m_cell_materials;
                for (u32 y = 0u; y < 128u; ++y) {
                    for (u32 x = 0u; x < 128u; ++x) {
                        const u32 global_x = chunk * 128u + x;
                        u16 label{};
                        if (shape == 0u) {
                            label = global_x >= 128u ? 1u : 0u;
                        } else if (shape == 1u) {
                            label = global_x < 128u ? 1u : 2u;
                        } else if (shape == 2u) {
                            label = global_x == 128u and y == 64u ? 1u : global_x == 129u and y == 65u ? 2u : 0u;
                        }
                        cells[y * 128u + x] = label;
                    }
                }
            }

            return stage;
        }

        void checkActualGridSpatialSamples_(UnitTest::IRun &_) {
            const auto rhi = SharedGpu::rhiService();
            const auto shaders = SharedGpu::shaderService();
            Renderer *const renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(rhi.isValid() and shaders.isValid() and renderer != nullptr);

            SpatialPrograms family;
            initializeSpatialPrograms_(family);

            GridPass grid;
            PPR_TEST_ASSERT(not grid.initialize(*rhi, *shaders, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not renderer->waitOnHost());
                PPR_TEST_ASSERT(not grid.shutdown());
            };

            const auto camera = spatialGridCamera_(16u, 16u);
            u64 generation{};
            u32 capture_count{};
            const auto capture = [&](const GridPass::GridStagedFrame &stage, const CameraSnapshot &view) {
                // These controls consume only the raw native capture.
                // Keep candidate isolation without a discarded legacy draw/readback.
                _.log(
                    std::format(
                        "SPATIAL_GRID_PREPARE generation={} diagnostic_mode={}", generation + 1u,
                        static_cast<u32>(stage.m_diagnostic_mode)));
                prepareOpticalGrid_(grid, stage, ++generation);

                auto result = captureSpatial_(
                    family, 16u, 16u, 1u, {0u, 1u, 2u, 3u}, &grid, &view, true, std::nullopt, true, true, true);
                for (u32 y = 0u; y < 16u; ++y) {
                    for (u32 x = 0u; x < 64u; ++x) {
                        if (const double mask = hdrChannel_(result.m_reactive, x, y, 0u);
                            stage.m_diagnostic_mode == EGridDiagnosticMode::textured and mask != 0.0) {
                            const auto &first = stage.m_terrain_visuals.front();
                            const auto &last = stage.m_terrain_visuals.back();
                            _.log(
                                std::format(
                                    "STATIC_REACTIVE_FIRST_MISMATCH capture={} generation={} pixel=({},{}) sample={} "
                                    "mask={} rawRGBA=({},{},{},{}) camera=({},{},{}) orthoScale={} "
                                    "first=(id={},flags={},tint={},normal={},opacity={},ior={},S=({},{},{})) "
                                    "last=(id={},flags={},tint={},normal={},opacity={},ior={},S=({},{},{}))",
                                    capture_count, generation, x / 4u, y, x % 4u, mask,
                                    hdrChannel_(result.m_samples, x, y, 0u), hdrChannel_(result.m_samples, x, y, 1u),
                                    hdrChannel_(result.m_samples, x, y, 2u), hdrChannel_(result.m_samples, x, y, 3u),
                                    view.m_origin.x, view.m_origin.y, view.m_origin.z, view.m_ortho_scale,
                                    first.m_material_id, first.m_surface_flags, first.m_color_rgba,
                                    first.m_normal_texture_index, first.m_opacity, first.m_ior,
                                    first.m_emissive_rgb[0] * first.m_emissive_strength,
                                    first.m_emissive_rgb[1] * first.m_emissive_strength,
                                    first.m_emissive_rgb[2] * first.m_emissive_strength, last.m_material_id,
                                    last.m_surface_flags, last.m_color_rgba, last.m_normal_texture_index,
                                    last.m_opacity, last.m_ior, last.m_emissive_rgb[0] * last.m_emissive_strength,
                                    last.m_emissive_rgb[1] * last.m_emissive_strength,
                                    last.m_emissive_rgb[2] * last.m_emissive_strength));
                        }

                        if (stage.m_diagnostic_mode == EGridDiagnosticMode::textured) {
                            PPR_TEST_ASSERT(hdrChannel_(result.m_reactive, x, y, 0u) == 0.0);
                        }
                    }
                }
                ++capture_count;
                return result;
            };

            const auto silhouette = capture(spatialGridFixture_(0u), camera);
            // x=6 has centre x=127.95 outside the right half-plane, while
            // indexed sample1 is x=128.1375 inside the native square.
            PPR_TEST_ASSERT(hdrChannel_(silhouette.m_samples, 6u * 4u, 8u, 0u) < 0.05);
            PPR_TEST_ASSERT(hdrChannel_(silhouette.m_samples, 6u * 4u + 1u, 8u, 0u) > 0.2);

            const auto mixed = capture(spatialGridFixture_(1u), camera);
            PPR_TEST_ASSERT(hdrChannel_(mixed.m_samples, 6u * 4u, 8u, 0u) > 0.2);
            PPR_TEST_ASSERT(hdrChannel_(mixed.m_samples, 6u * 4u, 8u, 1u) < 0.05);
            PPR_TEST_ASSERT(hdrChannel_(mixed.m_samples, 6u * 4u + 1u, 8u, 1u) > 0.2);
            PPR_TEST_ASSERT(hdrChannel_(mixed.m_samples, 6u * 4u + 1u, 8u, 0u) < 0.05);

            const auto tilted = capture(spatialGridFixture_(1u, 5u), camera);
            const auto glowing = capture(spatialGridFixture_(1u, 4u, 1.0f), camera);
            for (u32 sample = 0u; sample < 4u; ++sample) {
                const auto x = 12u * 4u + sample;
                PPR_TEST_ASSERT(
                    std::abs(hdrChannel_(tilted.m_samples, x, 8u, 1u) - hdrChannel_(mixed.m_samples, x, 8u, 1u)) >
                    0.01);
                PPR_TEST_ASSERT(
                    hdrChannel_(glowing.m_samples, x, 8u, 1u) > hdrChannel_(mixed.m_samples, x, 8u, 1u) + 0.4);
            }

            const auto curve_camera = spatialGridCamera_(16u, 16u, 126.1f, 62.3f, 4.0f);
            const auto curved = capture(spatialGridFixture_(2u), curve_camera);
            u32 covered{};
            for (u32 y = 0u; y < 16u; ++y) {
                for (u32 x = 0u; x < 64u; ++x) {
                    covered += hdrChannel_(curved.m_samples, x, y, 0u) > 0.2 or
                                       hdrChannel_(curved.m_samples, x, y, 1u) > 0.2
                                   ? 1u
                                   : 0u;
                }
            }

            PPR_TEST_ASSERT(covered > 0u);

            // Data previews select the native cell, not a neighbouring shape.
            // Isolated diagonal cells expose both lost corners and leaked air.
            constexpr std::array<std::array<float, 2u>, 4u> sample_positions{
                {{0.375f, 0.125f}, {0.875f, 0.375f}, {0.125f, 0.625f}, {0.625f, 0.875f}}};
            for (const auto mode:
                {EGridDiagnosticMode::material, EGridDiagnosticMode::biome, EGridDiagnosticMode::temperature,
                    EGridDiagnosticMode::initial_matter}) {
                auto stage = spatialGridFixture_(2u);
                stage.m_diagnostic_mode = mode;
                stage.m_diagnostic_revision = generation + 1u;
                stage.m_initial_matter_valid = true;
                stage.m_diagnostic_palette.resize(mode == EGridDiagnosticMode::material ? 65536u : 3u);
                stage.m_diagnostic_palette[1].m_color_rgba = mode == EGridDiagnosticMode::biome or
                                                                     mode == EGridDiagnosticMode::initial_matter
                                                                 ? 0x0000ffffu
                                                                 : 0xff0000ffu;
                stage.m_diagnostic_palette[1].m_fill_height_fine = 4096.0f;
                stage.m_diagnostic_palette[2].m_color_rgba = 0x00ff00ffu;
                if (mode != EGridDiagnosticMode::material) {
                    for (auto &upload: stage.m_uploads) {
                        upload.m_diagnostic_indices = upload.m_cell_materials;
                        if (mode != EGridDiagnosticMode::temperature) {
                            upload.m_diagnostic_indices.assign(GridPass::kCellsPerChunk, 1u);
                        }
                    }
                }

                const auto preview = capture(stage, curve_camera);
                for (u32 y = 0u; y < 16u; ++y) {
                    for (u32 x = 0u; x < 16u; ++x) {
                        for (u32 sample = 0u; sample < 4u; ++sample) {
                            const auto &offset = sample_positions[sample];
                            const i32 cell_x = static_cast<i32>(
                                std::floor(126.1f + (static_cast<float>(x) + offset[0]) * 0.25f));
                            const i32 cell_y = static_cast<i32>(
                                std::floor(66.3f - (static_cast<float>(y) + offset[1]) * 0.25f));
                            const bool red = cell_x == 128 and cell_y == 64;
                            const bool green = cell_x == 129 and cell_y == 65;
                            const bool biome = mode == EGridDiagnosticMode::biome;
                            const bool matter = mode == EGridDiagnosticMode::initial_matter;
                            const u32 column = x * 4u + sample;

                            PPR_TEST_ASSERT(
                                (hdrChannel_(preview.m_samples, column, y, 0u) > 0.2) == (red and not biome));
                            PPR_TEST_ASSERT(
                                (hdrChannel_(preview.m_samples, column, y, 1u) > 0.2) == (green and not biome));
                            PPR_TEST_ASSERT(
                                (hdrChannel_(preview.m_samples, column, y, 2u) > 0.2) ==
                                (biome or (matter and not red and not green)));
                        }
                    }
                }
            }

            PPR_TEST_ASSERT(capture_count == 9u);

            _.log(
                std::format(
                    "SPATIAL_GRID_SETUP families=1 programs=3 pipelines=3 world_producers=0 captures={} "
                    "discarded_legacy_draws_omitted=5 discarded_legacy_readbacks_omitted=5 wall_time_speedup=UNMEASURED",
                    capture_count));
        }

        void checkSpatialAllocationAdmission_() {
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());

            auto &device = rhi->getDevice();
            const bool standard = device.hasFeature("standard-sample-locations-4");
            if (device.getDeviceType() != rhi::DeviceType::Vulkan) {
                return;
            }

            // This opt-in qualification requires the Vulkan guarantee. Other
            // devices fail admission rather than inferring it from a probe.
            PPR_TEST_ASSERT(standard);
            PPR_TEST_ASSERT(device.hasFeature(rhi::Feature::StandardSampleLocations4));

            u32 feature_count{};
            PPR_TEST_ASSERT(not make_error_code(device.getFeatures(&feature_count, nullptr)));
            Array<rhi::Feature> features(feature_count);
            PPR_TEST_ASSERT(not make_error_code(device.getFeatures(&feature_count, features.data())));
            for (const auto feature: features) {
                // An old consumer header paired with the patched library must
                // not silently reinterpret the added enum/count boundary.
                PPR_TEST_ASSERT(static_cast<u32>(feature) < static_cast<u32>(rhi::Feature::_Count));
            }

            rhi::TextureDesc color{};
            color.type = rhi::TextureType::Texture2DMS;
            color.size = {8u, 8u, 1u};
            color.sampleCount = 4u;
            color.sampleQuality = rhi->sceneMsaa4Capabilities().m_sample_quality;
            color.format = rhi::Format::RGBA16Float;
            color.memoryType = rhi::MemoryType::DeviceLocal;
            color.usage = static_cast<rhi::TextureUsage>(
                static_cast<u32>(rhi::TextureUsage::ShaderResource) |
                static_cast<u32>(rhi::TextureUsage::RenderTarget));

            auto depth = color;
            depth.format = rhi::Format::D32Float;
            depth.usage = static_cast<rhi::TextureUsage>(
                static_cast<u32>(rhi::TextureUsage::ShaderResource) |
                static_cast<u32>(rhi::TextureUsage::DepthStencil));

            auto output = color;
            output.type = rhi::TextureType::Texture2D;
            output.sampleCount = 1u;
            output.sampleQuality = 0u;
            output.usage = static_cast<rhi::TextureUsage>(
                static_cast<u32>(rhi::TextureUsage::ShaderResource) |
                static_cast<u32>(rhi::TextureUsage::UnorderedAccess));

            const auto query = [&](const rhi::TextureDesc &description, const rhi::Result expected) {
                std::size_t size = 123u, alignment = 456u;
                const auto result = device.getTextureAllocationInfo(description, &size, &alignment);
                PPR_TEST_ASSERT(result == expected);

                if (result == SLANG_OK) {
                    PPR_TEST_ASSERT(size > 0u and alignment > 0u);
                } else {
                    PPR_TEST_ASSERT(size == 123u and alignment == 456u);
                }
            };

            for (const auto &description: {color, depth, output}) {
                query(description, SLANG_OK);

                for (const u32 invalid_sample: {0u, 3u, 128u}) {
                    auto invalid = description;
                    invalid.sampleCount = invalid_sample;
                    query(invalid, SLANG_E_INVALID_ARG);
                }

                for (u32 field = 0u; field < 6u; ++field) {
                    auto invalid = description;
                    if (field == 0u) {
                        invalid.size.width = 0u;
                    }
                    if (field == 1u) {
                        invalid.size.height = 0u;
                    }
                    if (field == 2u) {
                        invalid.size.depth = 0u;
                    }
                    if (field == 3u) {
                        invalid.arrayLength = 0u;
                    }
                    if (field == 4u) {
                        invalid.mipCount = 0u;
                    }
                    if (field == 5u) {
                        invalid.mipCount = 5u;
                    }

                    query(invalid, SLANG_E_INVALID_ARG);
                }

                auto oversized = description;
                const u32 maximum = device.getInfo().limits.maxTextureDimension2D;
                PPR_TEST_ASSERT(maximum < std::numeric_limits<u32>::max());
                oversized.size.width = maximum + 1u;
                query(oversized, SLANG_E_NOT_AVAILABLE);
            }

            constexpr u32 all_mips = std::numeric_limits<u32>::max();
            for (const u32 mips: {2u, all_mips}) {
                auto invalid = color;
                invalid.mipCount = mips;
                query(invalid, SLANG_E_INVALID_ARG);
            }

            auto mismatched = color;
            mismatched.sampleCount = 1u;
            query(mismatched, SLANG_OK);

            mismatched = output;
            mismatched.sampleCount = 4u;
            query(mismatched, SLANG_E_INVALID_ARG);

            mismatched.type = rhi::TextureType::Texture2DMS;
            query(mismatched, SLANG_E_NOT_AVAILABLE);

            auto normalized = output;
            normalized.mipCount = all_mips;
            query(normalized, SLANG_OK);
        }

        PPR_UNIT_TEST (spatial_msaa4_raster_thresholds_recover_indexed_pattern) {
            checkSpatialAllocationAdmission_();

            std::ignore = qualifySpatialSamples_(_);
        };

        PPR_UNIT_TEST (spatial_msaa4_matches_grid_reference_and_affine_moments) {
            const auto measured = qualifySpatialSamples_(_);
            const std::array<u32, 4> permuted{measured[2], measured[0], measured[3], measured[1]};

            for (const auto &mapping: {measured, permuted}) {
                for (const auto extent: {std::array<u32, 2>{1u, 1u}, std::array<u32, 2>{7u, 5u}}) {
                    const auto [width, height] = extent;

                    for (const u32 mode: {1u, 2u, 3u, 4u}) {
                        const auto capture = captureSpatial_(width, height, mode, mapping);

                        PPR_TEST_ASSERT(capture.m_resolved.m_row_pitch >= width * 2u * 8u);
                        PPR_TEST_ASSERT(
                            capture.m_resolved.m_bytes.size() >= capture.m_resolved.m_row_pitch * height * 2u);

                        if (mode == 1u) {
                            // Prove that the controlled source actually retained
                            // four asymmetric colours; an empty draw must fail.
                            constexpr double first[4][3] = {
                                {-2.0, 0.0, -1.0}, {0.75, 3.5, -0.625}, {3.5, 7.0, -0.25}, {-1.0, 10.5, 0.125}};
                            for (u32 sample = 0u; sample < 4u; ++sample) {
                                for (u32 channel = 0u; channel < 3u; ++channel) {
                                    PPR_TEST_ASSERT(
                                        hdrChannel_(capture.m_samples, mapping[sample], 0u, channel) ==
                                        first[sample][channel]);
                                }
                            }
                        }

                        for (u32 y = 0u; y < height * 2u; ++y) {
                            for (u32 x = 0u; x < width * 2u; ++x) {
                                const auto reference = spatialReference_(
                                    capture.m_samples, width, height, mapping, x, y);
                                for (u32 channel = 0u; channel < 3u; ++channel) {
                                    const double actual = hdrChannel_(capture.m_resolved, x, y, channel);
                                    PPR_TEST_ASSERT(
                                        std::abs(actual - reference[channel]) <=
                                        std::max(0.002, std::abs(reference[channel]) * 0.0015));

                                    if (mode == 2u or mode == 4u) {
                                        const double constant[3] = {16.0, -2.0, 0.25};
                                        PPR_TEST_ASSERT(actual == (mode == 2u ? constant[channel] : 0.0));
                                    }

                                    if (mode == 3u and
                                        x >= 2u and
                                        y >= 2u and
                                        x < width * 2u - 2u and
                                        y < height * 2u - 2u) {
                                        const double px = (double(x) + 0.5) * 0.5;
                                        const double py = (double(y) + 0.5) * 0.5;
                                        const double affine[3] = {px, py, 2.0 * px + 3.0 * py};
                                        PPR_TEST_ASSERT(actual == affine[channel]);
                                    }
                                }

                                PPR_TEST_ASSERT(hdrChannel_(capture.m_resolved, x, y, 3u) == 1.0);
                            }
                        }
                    }
                }
            }
        };

        [[nodiscard]] bool admitSpatialIntegrationFixture_(UnitTest::IRun &_) {
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            if (not rhi->getDevice().hasFeature("standard-sample-locations-4") or
                not rhi->getDevice().hasFeature("sample-rate-shading")) {
                _.log(std::format("SPATIAL_INTEGRATION unsupported: sample-rate shading is unavailable"));
                return false;
            }

            return true;
        }

        // ------------------------------------------------------------------
        // resolved-size grading and native-resolution UI
        // ------------------------------------------------------------------

        PPR_UNIT_TEST (spatial_grid_samples_preserve_contours_materials_normals_and_emission) {
            if (not admitSpatialIntegrationFixture_(_)) {
                return;
            }

            checkActualGridSpatialSamples_(_);
        };

        PPR_UNIT_TEST (spatial_hdr_grading_and_native_ui_follow_reconstruction) {
            const auto rhi = SharedGpu::rhiService();
            const auto shaders = SharedGpu::shaderService();
            Renderer *const renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(rhi.isValid() and shaders.isValid() and renderer != nullptr);
            const auto program = hdrFixtureProgram_();
            PostProcessPass picture;
            PPR_TEST_ASSERT(not picture.initialize(*shaders, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not renderer->waitOnHost());
                PPR_TEST_ASSERT(not picture.shutdown());
            };

            // Post-processing runs at the resolved extent after reconstruction;
            // a 512x512 capture exercises the same AgX path at a larger size.
            PostProcessSettings grading{};
            grading.m_auto_exposure = false;
            grading.m_bloom_enabled = false;
            grading.m_exposure_ev = 0.0f;
            const auto reconstructed = captureHdr_(picture, *program, rhi::Format::RGBA16Float, grading, 512u);
            for (u32 patch = 0u; patch < 32u; ++patch) {
                for (u32 channel = 0u; channel < 3u; ++channel) {
                    PPR_TEST_ASSERT(
                        std::abs(
                            hdrChannel_(reconstructed, patch * 16u + 8u, 256u, channel) -
                            kHdrGoldens[patch].m_output[0u][channel]) < 0.003);
                }
            }

            PostProcessSettings ui_settings{};
            ui_settings.m_auto_exposure = false;
            ui_settings.m_bloom_enabled = false;
            ui_settings.m_exposure_ev = 16.0f;
            const auto ui = captureHdr_(picture, *program, rhi::Format::RGBA16Float, ui_settings, 64u, true);
            PPR_TEST_ASSERT(hdrChannel_(ui, 4u, 4u, 0u) == 0.125);
            PPR_TEST_ASSERT(hdrChannel_(ui, 4u, 4u, 1u) == 0.25);
            PPR_TEST_ASSERT(hdrChannel_(ui, 4u, 4u, 2u) == 0.5);
        };

        // ------------------------------------------------------------------
        // material optics and authored background layers
        // ------------------------------------------------------------------


        [[nodiscard]] image::ImageAsset gridPattern_(const bool normal, const bool constant = false) {
            constexpr u32 size = 128u;
            std::vector<std::byte> pixels(size * size * 4u);
            for (u32 y = 0u; y < size; ++y) {
                for (u32 x = 0u; x < size; ++x) {
                    const float a = std::sin((float(x) + 2.0f * float(y)) * 2.0f * pi_v<float> / size);
                    const float b = std::cos((3.0f * float(x) - float(y)) * 2.0f * pi_v<float> / size);
                    const auto byte = [](const float value) {
                        return std::byte{u8(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f))};
                    };
                    const auto offset = (y * size + x) * 4u;
                    if (normal) {
                        const float nx = constant ? 0.0f : 0.45f * a;
                        const float ny = constant ? 0.0f : 0.35f * b;
                        pixels[offset] = byte(0.5f + 0.5f * nx);
                        pixels[offset + 1u] = byte(0.5f + 0.5f * ny);
                        pixels[offset + 2u] = byte(0.5f + 0.5f * std::sqrt(1.0f - nx * nx - ny * ny));
                    } else {
                        pixels[offset] = byte(constant ? 0.5f : 0.5f + 0.25f * a + 0.125f * b);
                        pixels[offset + 1u] = byte(constant ? 0.5f : 0.5f - 0.25f * a);
                        pixels[offset + 2u] = byte(constant ? 0.5f : 0.5f + 0.25f * b);
                    }
                    pixels[offset + 3u] = std::byte{255};
                }
            }
            // The probes exercise the patterned base and the neutral coarse levels independently.
            const std::array tail_pixel{
                std::byte{128}, std::byte{128}, normal ? std::byte{255} : std::byte{128}, std::byte{255}};
            std::vector<std::byte> tail(size / 2u * (size / 2u) * 4u);
            for (std::size_t offset = 0u; offset < tail.size(); offset += tail_pixel.size()) {
                std::memcpy(tail.data() + offset, tail_pixel.data(), tail_pixel.size());
            }

            std::array<std::span<const std::byte>, 8u> levels;
            levels[0u] = pixels;
            for (u32 level = 1u; level < levels.size(); ++level) {
                const auto extent = image::mipExtentAt(size, level);
                levels[level] = {tail.data(), extent * extent * 4u};
            }

            auto image = makeRgbaMipFixture(size, size, image::ENativeImageFormat::rgba8_linear, levels);
            PPR_TEST_ASSERT(image.m_mip_count == 8u);
            PPR_TEST_ASSERT(std::ranges::equal(image.m_subresources.back().m_view.getBufferData(), tail_pixel));
            return image;
        }

        void saveGridQa_(const GatePixels &pixels, const std::string_view name, const u32 height = 0u) {
            const char *const directory = std::getenv("PPR_GRID_QA_DIR");
            if (directory == nullptr) {
                return;
            }
            const std::filesystem::path root{directory};
            std::filesystem::create_directories(root);
            const mango::image::Surface surface{
                int(pixels.m_size), int(height != 0u ? height : pixels.m_size),
                mango::image::Format(32, mango::image::Format::UNORM, mango::image::Format::RGBA, 8, 8, 8, 8),
                pixels.m_row_pitch, pixels.m_bytes.data()};
            PPR_TEST_ASSERT(static_cast<bool>(surface.save((root / (std::string{name} + ".png")).string())));
        }

        PPR_UNIT_TEST (picture_controls_preserve_independent_color_and_scene_history) {
            const auto rhi = SharedGpu::rhiService();
            const auto shader = SharedGpu::shaderService();
            Renderer *const renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(rhi.isValid() and shader.isValid() and renderer != nullptr);
            GridPass grid;
            PostProcessPass picture_pass;
            PPR_TEST_ASSERT(not grid.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_TEST_ASSERT(not picture_pass.initialize(*shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not renderer->waitOnHost());
                PPR_TEST_ASSERT(not picture_pass.shutdown());
                PPR_TEST_ASSERT(not grid.shutdown());
            };

            GridTerrainVisual visual{};
            visual.m_material_id = 1u;
            visual.m_color_rgba = 0x7090b0ffu;
            std::ignore = captureOpticalGrid_(grid, opticalGridFixture_(visual, 0u), 1u);
            const auto capture = [&](const PostProcessSettings &settings, const u32 edge = 128u,
                                     const u32 pixel_scale = 1u) {
                return drawOpticalGrid_(
                    grid, 56.0f, 56.0f, 16.0f, edge, nullptr, nullptr, &settings, pixel_scale, &picture_pass);
            };

            const auto differing_pixels = [](const GatePixels &a, const GatePixels &b) {
                PPR_TEST_ASSERT(a.m_size == b.m_size);
                u32 changed = 0u;
                for (u32 y = 0u; y < a.m_size; ++y) {
                    for (u32 x = 0u; x < a.m_size; ++x) {
                        changed += gateTexel_(a, x, y) != gateTexel_(b, x, y) ? 1u : 0u;
                    }
                }

                return changed;
            };

            const auto mean_luminance = [](const GatePixels &pixels) {
                double sum = 0.0;
                for (u32 y = 0u; y < pixels.m_size; ++y) {
                    for (u32 x = 0u; x < pixels.m_size; ++x) {
                        const auto texel = gateTexel_(pixels, x, y);
                        sum += 0.2126 * texel[0] + 0.7152 * texel[1] + 0.0722 * texel[2];
                    }
                }

                return sum / (double(pixels.m_size) * double(pixels.m_size));
            };

            PostProcessSettings baseline{};
            baseline.m_auto_exposure = false;
            baseline.m_exposure_ev = 0.0f;
            const auto base = capture(baseline);
            const auto repeated = capture(baseline);
            PPR_TEST_ASSERT(differing_pixels(base, repeated) == 0u);

            // Pixelization is a resolution control: each P=4 block is one exact
            // source texel and the P=1 image keeps distinct neighbours. The
            // sharpen is an independent display treatment applied to the enlarged
            // picture, so this block-exactness check keeps it off.
            PostProcessSettings unsharpened = baseline;
            unsharpened.m_sharpen_enabled = false;
            const auto unsharpened_base = capture(unsharpened);
            const auto pixelized = capture(unsharpened, 128u, 4u);
            for (u32 y = 0u; y < 4u; ++y) {
                for (u32 x = 0u; x < 4u; ++x) {
                    PPR_TEST_ASSERT(gateTexel_(pixelized, 16u + x, 16u + y) == gateTexel_(pixelized, 16u, 16u));
                }
            }
            PPR_TEST_ASSERT(differing_pixels(unsharpened_base, pixelized) > 100u);
            saveGridQa_(pixelized, "picture-pixelized-independent-post");

            // Exposure is a display treatment: it changes color/brightness but
            // not the scene/history allocation or its coverage.
            PostProcessSettings brighter = baseline;
            brighter.m_exposure_ev = 2.0f;
            const auto exposed = capture(brighter);
            PPR_TEST_ASSERT(mean_luminance(exposed) > mean_luminance(base));
            PPR_TEST_ASSERT(differing_pixels(base, exposed) > 100u);
            const auto exposed_again = capture(brighter);
            PPR_TEST_ASSERT(differing_pixels(exposed, exposed_again) == 0u);

            // Bloom is independent of exposure and of the scene image. A
            // subthreshold scene is byte-identical with bloom enabled/disabled;
            // repeated bright captures stay stable.
            PostProcessSettings bloom_off = baseline;
            bloom_off.m_bloom_enabled = false;
            PostProcessSettings bloom_on = baseline;
            bloom_on.m_bloom_enabled = true;
            const auto off_frame = capture(bloom_off);
            const auto on_frame = capture(bloom_on);
            PPR_TEST_ASSERT(differing_pixels(off_frame, on_frame) == 0u);

            PostProcessSettings bright_off = bloom_off;
            bright_off.m_bloom_threshold = 0.0f;
            PostProcessSettings bright_on = bloom_on;
            bright_on.m_bloom_threshold = 0.0f;
            const auto bloomed = capture(bright_on);
            const auto bloomed_again = capture(bright_on);
            PPR_TEST_ASSERT(differing_pixels(bloomed, bloomed_again) == 0u);
            PPR_TEST_ASSERT(mean_luminance(bloomed) >= mean_luminance(capture(bright_off)));
            saveGridQa_(bloomed, "picture-bloom-independent-post");

            // A rejected settings edit never reaches the encoder; the next
            // accepted frame still reproduces the baseline exactly.
            PostProcessSettings rejected = baseline;
            rejected.m_adaptation_tau = std::numeric_limits<float>::quiet_NaN();
            PPR_TEST_ASSERT(validatePostProcessSettings(rejected) == std::errc::invalid_argument);
            const auto after_rejection = capture(baseline);
            PPR_TEST_ASSERT(differing_pixels(base, after_rejection) == 0u);
        };

        PPR_UNIT_TEST (background_magnification_matches_wrapped_cubic_reference) {
            const auto rhi = SharedGpu::rhiService();
            const auto shader = SharedGpu::shaderService();
            Renderer *const renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(rhi.isValid() and shader.isValid() and renderer != nullptr);
            GridPass grid;
            PPR_TEST_ASSERT(not grid.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not renderer->waitOnHost());
                PPR_TEST_ASSERT(not grid.shutdown());
            };

            GridTerrainVisual visual{};
            visual.m_material_id = 1u;
            auto stage = opticalGridFixture_(visual, 0u);
            stage.m_terrain_images[0u].m_format = image::ENativeImageFormat::rgba8_linear;
            stage.m_background_layers[0u].m_parallax_factor = 1.0f;
            std::ignore = captureOpticalGrid_(grid, stage, 1u);
            const auto pixels = drawOpticalGrid_(grid, 7.8f, -0.2f, 0.8f);
            const auto &image = stage.m_terrain_images[0u];
            const auto &level = image.m_subresources.front();
            const auto bytes = level.m_view.getBufferData();
            const auto basis = [](const double distance) {
                const double d = std::abs(distance);
                if (d < 1.0)
                    return (4.0 - 6.0 * d * d + 3.0 * d * d * d) / 6.0;

                return d < 2.0 ? std::pow(2.0 - d, 3.0) / 6.0 : 0.0;
            };

            // This is a sixteen-point cardinal B-spline convolution, independent of
            // the shader's four bilinear taps. The view crosses both repeat
            // seams and magnifies each source texel to hundreds of pixels.
            // Layer 0 carries the farthest fog gain (0.30), so the reference
            // scales by it exactly as the shader does.
            constexpr double kFarthestFogGain = 0.75;
            for (const u32 y: {4u, 31u, 63u, 95u, 123u}) {
                for (const u32 x: {4u, 31u, 63u, 95u, 123u}) {
                    const double world_x = 7.8 + (double(x) + 0.5) * 0.8 / 128.0;
                    const double world_y = -0.2 + (127.5 - double(y)) * 0.8 / 128.0;
                    const double tx = world_x * 0.5 - 0.5;
                    const double ty = world_y * 0.5 - 0.5;
                    const int base_x = int(std::floor(tx)), base_y = int(std::floor(ty));
                    std::array<double, 3u> expected{};
                    for (int dy = -1; dy <= 2; ++dy) {
                        for (int dx = -1; dx <= 2; ++dx) {
                            const int ix = base_x + dx, iy = base_y + dy;
                            const u32 sx = u32((ix % 4 + 4) % 4), sy = u32((iy % 4 + 4) % 4);
                            const double weight = basis(tx - ix) * basis(ty - iy);
                            for (u32 channel = 0u; channel < 3u; ++channel) {
                                expected[channel] += weight * std::to_integer<u8>(
                                                                  bytes[sy * level.m_row_pitch + sx * 4u + channel]);
                            }
                        }
                    }

                    const auto actual = gateTexel_(pixels, x, y);
                    // The backdrop contract is grayscale: the shader reconstructs
                    // one luminance scalar after decode, so compare every channel
                    // to the luminance of the CR-blended RGB.
                    const double luma = 0.2126 * expected[0] + 0.7152 * expected[1] + 0.0722 * expected[2];
                    const int expected_byte = int(std::lround(std::max(0.0, std::min(255.0, luma * kFarthestFogGain))));
                    PPR_TEST_ASSERT(actual[0] == actual[1] and actual[1] == actual[2]);
                    for (u32 channel = 0u; channel < 3u; ++channel) {
                        PPR_TEST_ASSERT(std::abs(int(actual[channel]) - expected_byte) <= 2);
                    }
                }
            }

            saveGridQa_(pixels, "background-catmull-rom-repeat-seams");
        };

        void addAdjacentGridChunk_(GridPass::GridStagedFrame &stage) {
            stage.m_tiles.push_back(
                GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = {128, 0, 256, 128}, .m_chunk_id = 1u});
            auto upload = stage.m_uploads[0];
            upload.m_chunk_id = 1u;
            upload.m_payload.m_rect[0] = 128.0f;
            upload.m_payload.m_rect[2] = 256.0f;
            stage.m_uploads.push_back(std::move(upload));
        }

        [[nodiscard]] double gridPixelDifference_(const GatePixels &a, const GatePixels &b, const u32 shift_x = 0u) {
            PPR_TEST_ASSERT(a.m_size == b.m_size);
            double sum = 0.0;
            u64 count = 0u;
            for (u32 y = 16u; y + 16u < a.m_size; ++y) {
                for (u32 x = 16u; x + shift_x + 16u < a.m_size; ++x) {
                    const auto pa = gateTexel_(a, x + shift_x, y);
                    const auto pb = gateTexel_(b, x, y);
                    for (u32 channel = 0u; channel < 3u; ++channel) {
                        sum += std::abs(int(pa[channel]) - int(pb[channel]));
                        ++count;
                    }
                }
            }
            return sum / double(count);
        }

        [[nodiscard]] std::array<double, 4u> gridBilinear_(
            const image::ImageAsset &image, const double u, const double v) {
            const double x = (u - std::floor(u)) * image.m_width - 0.5;
            const double y = (v - std::floor(v)) * image.m_height - 0.5;
            const int ix = int(std::floor(x)), iy = int(std::floor(y));
            const auto &level = image.m_subresources.front();
            const auto bytes = level.m_view.getBufferData();
            std::array<double, 4u> result{};
            for (int dy = 0; dy < 2; ++dy) {
                for (int dx = 0; dx < 2; ++dx) {
                    const u32 sx = u32((ix + dx + int(image.m_width)) % int(image.m_width));
                    const u32 sy = u32((iy + dy + int(image.m_height)) % int(image.m_height));
                    const double weight = (dx == 0 ? 1.0 - (x - ix) : x - ix) * (dy == 0 ? 1.0 - (y - iy) : y - iy);
                    for (u32 channel = 0u; channel < 4u; ++channel) {
                        result[channel] += weight *
                                           std::to_integer<u8>(bytes[sy * level.m_row_pitch + sx * 4u + channel]) /
                                           255.0;
                    }
                }
            }
            return result;
        }

        [[nodiscard]] std::array<double, 3u> gridPatternReference_(
            const image::ImageAsset &albedo, const image::ImageAsset &normals, const float u, const float v,
            const bool stochastic) {
            const float lx = u - v * 0.577350269f, ly = v * 1.154700538f;
            const int cx = int(std::floor(lx)), cy = int(std::floor(ly));
            const float fx = lx - static_cast<float>(cx), fy = ly - static_cast<float>(cy);
            std::array<std::array<int, 2u>, 3u> vertices{};
            std::array<double, 3u> weights{};
            if (fx + fy <= 1.0f) {
                vertices = {{{cx, cy}, {cx + 1, cy}, {cx, cy + 1}}};
                weights = {
                    1.0 - static_cast<double>(fx) - static_cast<double>(fy), static_cast<double>(fx),
                    static_cast<double>(fy)};
            } else {
                vertices = {{{cx + 1, cy + 1}, {cx, cy + 1}, {cx + 1, cy}}};
                weights = {
                    static_cast<double>(fx) + static_cast<double>(fy) - 1.0, 1.0 - static_cast<double>(fx),
                    1.0 - static_cast<double>(fy)};
            }
            if (not stochastic) {
                weights = {1.0, 0.0, 0.0};
            }
            std::array<double, 3u> color{}, normal{};
            for (u32 patch = 0u; patch < 3u; ++patch) {
                u32 hash = (u32(vertices[patch][0]) & 65535u) * 0x9e3779b9u ^
                           (u32(vertices[patch][1]) & 65535u) * 0x85ebca6bu;
                hash ^= hash >> 16u;
                hash *= 0x7feb352du;
                hash ^= hash >> 15u;
                hash *= 0x846ca68bu;
                hash ^= hash >> 16u;
                const double pu = static_cast<double>(u) + (stochastic ? double(hash & 65535u) / 65536.0 : 0.0);
                const double pv = static_cast<double>(v) + (stochastic ? double(hash >> 16u) / 65536.0 : 0.0);
                const auto a = gridBilinear_(albedo, pu, pv);
                const auto n = gridBilinear_(normals, pu, pv);
                for (u32 channel = 0u; channel < 3u; ++channel) {
                    color[channel] += a[channel] * weights[patch];
                    double decoded = n[channel] * 2.0 - 1.0;
                    if (channel < 2u and std::abs(decoded) <= 1.0 / 255.0 + 1.0e-6) {
                        decoded = 0.0;
                    }
                    normal[channel] += decoded * weights[patch];
                }
            }
            const double inverse_length = 1.0 /
                                          std::sqrt(
                                              std::inner_product(normal.begin(), normal.end(), normal.begin(), 0.0));
            const double facing = std::clamp(
                (normal[0] * -0.35 + normal[1] * 0.45 + normal[2]) * inverse_length / std::sqrt(1.325), 0.0, 1.0);
            const auto tail = albedo.m_subresources.back().m_view.getBufferData();
            const double correction = stochastic ? 1.0 / std::sqrt(
                                                             std::inner_product(
                                                                 weights.begin(), weights.end(), weights.begin(), 0.0))
                                                 : 1.0;
            for (u32 channel = 0u; channel < 3u; ++channel) {
                const double mean = std::to_integer<u8>(tail[channel]) / 255.0;
                color[channel] = std::clamp(mean + (color[channel] - mean) * correction, 0.0, 1.0);
                color[channel] = (color[channel] * (0.72 + 0.28 * facing) + 0.04 * facing * facing * 0.12) * 255.0;
            }
            return color;
        }

        PPR_UNIT_TEST (grid_stochastic_world_uvs_mips_and_chunk_seams) {
            const auto rhi = SharedGpu::rhiService();
            const auto shader = SharedGpu::shaderService();
            PPR_TEST_ASSERT(rhi.isValid() and shader.isValid());
            GridPass grid;
            PPR_TEST_ASSERT(not grid.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not grid.shutdown());
            };
            GridTerrainVisual visual{};
            visual.m_material_id = 1u;
            visual.m_color_rgba = 0xffffff80u;
            visual.m_surface_flags = 1u;
            visual.m_texture_index = 6u;
            visual.m_normal_texture_index = 7u;
            visual.m_texture_period_m = 8.0f;
            auto stage = opticalGridFixture_(visual, 1u);
            stage.m_has_catalog = true;
            stage.m_terrain_images.push_back(gridPattern_(false));
            stage.m_terrain_images.push_back(gridPattern_(true));
            addAdjacentGridChunk_(stage);
            std::ignore = captureOpticalGrid_(grid, stage, 1u);
            const auto solid = drawOpticalGrid_(grid, 120.0f, 56.0f, 16.0f, 256u);
            saveGridQa_(solid, "pattern-solid-chunk-seam");
            const auto subpixel = drawOpticalGrid_(grid, 120.015625f, 56.0f, 16.0f, 256u);
            saveGridQa_(subpixel, "pattern-terrain-subpixel-pan");
            PPR_TEST_ASSERT(gridPixelDifference_(solid, subpixel) < 8.0);

            // A whole source period must no longer repeat the same patch.
            double repetition_difference = 0.0;
            for (u32 y = 32u; y < 224u; ++y) {
                for (u32 x = 16u; x < 112u; ++x) {
                    repetition_difference += texelDist_(gateTexel_(solid, x, y), gateTexel_(solid, x + 128u, y));
                }
            }
            PPR_TEST_ASSERT(repetition_difference / (192.0 * 96.0) > 12.0);

            auto repeated = stage;
            repeated.m_has_background = false;
            repeated.m_terrain_visuals[0].m_surface_flags = kGridSurfaceTextureRepeat;
            std::ignore = captureOpticalGrid_(grid, repeated, 7u);
            const auto regular = drawOpticalGrid_(grid, 120.0f, 56.0f, 16.0f, 256u);
            saveGridQa_(regular, "pattern-authored-repeat");
            double regular_difference = 0.0;
            for (u32 y = 32u; y < 224u; ++y) {
                for (u32 x = 16u; x < 112u; ++x) {
                    regular_difference += texelDist_(gateTexel_(regular, x, y), gateTexel_(regular, x + 128u, y));
                }
            }
            PPR_TEST_ASSERT(regular_difference / (192.0 * 96.0) < 0.3);
            repeated.m_terrain_visuals[0].m_surface_flags = 0u;
            std::ignore = captureOpticalGrid_(grid, repeated, 8u);
            const auto coherent = drawOpticalGrid_(grid, 120.0f, 56.0f, 16.0f, 256u);
            // Isolate world sampling from the backdrop's deliberate parallax.
            const auto panned = drawOpticalGrid_(grid, 120.0625f, 56.0f, 16.0f, 256u);
            PPR_TEST_ASSERT(gridPixelDifference_(coherent, panned, 1u) < 0.3);
            // At exactly one source texel per pixel the base-level bilinear
            // reference pins patch translations, weights and signed normal
            // decoding together, rather than merely checking image variation.
            for (u32 y = 32u; y < 224u; y += 31u) {
                for (u32 x = 32u; x < 224u; x += 31u) {
                    const float u = (120.0f + (float(x) + 0.5f) / 16.0f) / 8.0f;
                    const float v = (56.0f + (255.5f - float(y)) / 16.0f) / 8.0f;
                    for (const bool stochastic: {false, true}) {
                        const auto expected = gridPatternReference_(
                            stage.m_terrain_images[6], stage.m_terrain_images[7], u, v, stochastic);
                        const auto actual = gateTexel_(stochastic ? coherent : regular, x, y);
                        for (u32 channel = 0u; channel < 3u; ++channel) {
                            PPR_TEST_ASSERT(std::abs(expected[channel] - actual[channel]) <= 3.0);
                        }
                    }
                }
            }

            // Positive world coordinates can still produce a negative skewed
            // lattice coordinate. Preserve its fractional precision and hash.
            const auto negative_skew = drawOpticalGrid_(grid, 56.0f, 112.0f, 16.0f, 256u);
            for (u32 y = 32u; y < 224u; y += 31u) {
                for (u32 x = 32u; x < 224u; x += 31u) {
                    const float u = (56.0f + (float(x) + 0.5f) / 16.0f) / 8.0f;
                    const float v = (112.0f + (255.5f - float(y)) / 16.0f) / 8.0f;
                    const auto expected = gridPatternReference_(
                        stage.m_terrain_images[6], stage.m_terrain_images[7], u, v, true);
                    const auto actual = gateTexel_(negative_skew, x, y);
                    for (u32 channel = 0u; channel < 3u; ++channel) {
                        PPR_TEST_ASSERT(std::abs(expected[channel] - actual[channel]) <= 3.0);
                    }
                }
            }

            auto coarse = stage;
            coarse.m_particle_batches.clear();
            coarse.m_has_background = false;
            coarse.m_terrain_visuals[0].m_surface_flags = 0u;
            coarse.m_terrain_visuals[0].m_normal_texture_index = 0xffffffffu;
            coarse.m_terrain_visuals[0].m_texture_period_m = 0.001f;
            for (auto &upload: coarse.m_uploads) {
                std::ranges::fill(upload.m_cell_materials, u16{1u});
            }
            std::ignore = captureOpticalGrid_(grid, coarse, 4u);
            const auto minified = drawOpticalGrid_(grid, 120.0f, 56.0f, 16.0f, 256u);
            saveGridQa_(minified, "pattern-coarsest-mip");
            const auto tail = coarse.m_terrain_images[6].m_subresources.back().m_view.getBufferData();
            for (u32 y = 16u; y < 240u; y += 7u) {
                for (u32 x = 16u; x < 240u; x += 7u) {
                    const auto pixel = gateTexel_(minified, x, y);
                    for (u32 channel = 0u; channel < 3u; ++channel) {
                        PPR_TEST_ASSERT(std::abs(int(pixel[channel]) - std::to_integer<int>(tail[channel])) <= 1);
                    }
                }
            }
            coarse.m_terrain_visuals[0].m_texture_period_m = 4096.0f / (std::numeric_limits<float>::max)();
            std::ignore = captureOpticalGrid_(grid, coarse, 5u);
            const auto extreme = drawOpticalGrid_(grid, 120.0f, 56.0f, 16.0f, 256u);
            PPR_TEST_ASSERT(gridPixelDifference_(minified, extreme) < 0.1);
            coarse.m_terrain_images[6] = gridPattern_(false, true);
            // GPU format is authoritative even if caller metadata disagrees.
            coarse.m_terrain_images[6].m_is_srgb = true;
            coarse.m_terrain_visuals[0].m_texture_period_m = 8.0f;
            std::ignore = captureOpticalGrid_(grid, coarse, 6u);
            const auto constant = drawOpticalGrid_(grid, 120.0f, 56.0f, 16.0f, 256u);
            for (u32 y = 16u; y < 240u; y += 7u) {
                for (u32 x = 16u; x < 240u; x += 7u) {
                    const auto pixel = gateTexel_(constant, x, y);
                    PPR_TEST_ASSERT(pixel[0] == 128u and pixel[1] == 128u and pixel[2] == 128u);
                }
            }
        };

        PPR_UNIT_TEST (grid_categorical_resolved_boundary_and_translucency) {
            const auto rhi = SharedGpu::rhiService();
            const auto shader = SharedGpu::shaderService();
            const auto renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(rhi.isValid() and shader.isValid() and renderer != nullptr);
            GridPass grid;
            PPR_TEST_ASSERT(not grid.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not renderer->waitOnHost());
                PPR_TEST_ASSERT(not grid.shutdown());
            };

            GridTerrainVisual opaque{};
            opaque.m_material_id = 1u;
            opaque.m_color_rgba = 0xffffffffu;
            opaque.m_ior = 1.5f;
            opaque.m_roughness = 0.5f;
            opaque.m_opacity = 1.0f;
            GridTerrainVisual glass = opaque;
            glass.m_material_id = 2u;
            glass.m_surface_flags = kGridSurfaceOpticalBlend;
            glass.m_opacity = 0.5f;

            auto stage = opticalGridFixture_(opaque, 1u);
            stage.m_has_background = false;
            stage.m_world_edge = WorldLightingPass::kWorldEdge;
            stage.m_terrain_visuals = {opaque, glass};

            Array<u32> resolved(static_cast<std::size_t>(WorldLightingPass::kCellCount), 0u);
            for (u32 y = 60u; y < 68u; ++y) {
                for (u32 x = 60u; x < 68u; ++x) {
                    resolved[y * WorldLightingPass::kWorldEdge + x] = 1u;
                }
            }

            for (u32 y = 63u; y < 66u; ++y) {
                for (u32 x = 63u; x < 66u; ++x) {
                    resolved[y * WorldLightingPass::kWorldEdge + x] = 2u;
                }
            }

            for (u32 y = 60u; y < 64u; ++y) {
                for (u32 x = 60u; x < 64u; ++x) {
                    resolved[y * WorldLightingPass::kWorldEdge + x] = 2u;
                }
            }

            Array<lighting::PackedCH> fine(lighting::kFineCHRecordCount);
            lighting::CH uniform{};
            uniform.m_coefficients[0] = float3{0.4f, 0.5f, 0.6f} / 0.39894228040143267794f;
            const auto packed = lighting::packCH(uniform);
            PPR_TEST_ASSERT(packed.has_value());
            for (auto &record: fine)
                record = *packed;

            prepareOpticalGrid_(grid, stage, 1u);
            const auto make_buffer = [&](const u64 stride, const u32 count, const void *data) {
                rhi::BufferDesc desc{};
                desc.size = std::max<u64>(1u, static_cast<u64>(count) * stride);
                desc.elementSize = safe_narrowing(stride);
                desc.memoryType = rhi::MemoryType::DeviceLocal;
                desc.usage = rhi::BufferUsage::ShaderResource;
                desc.defaultState = rhi::ResourceState::ShaderResource;
                rhi::ComPtr<rhi::IBuffer> result;
                PPR_TEST_ASSERT(not make_error_code(rhi->getDevice().createBuffer(desc, data, result.writeRef())));
                return result;
            };
            PPR_TEST_ASSERT(not DisplayCHTest::set(
                grid, rhi->getDevice(), make_buffer(sizeof(u32), safe_narrowing(resolved.size()), resolved.data()),
                fine));

            const auto pixels = drawOpticalGrid_(grid, 56.0f, 56.0f, 16.0f, 128u);
            const auto clear = gateTexel_(pixels, 0u, 0u);
            const auto opaque_pixel = gateTexel_(pixels, 32u, 32u);
            const auto glass_pixel = gateTexel_(pixels, 64u, 64u);
            _.log(
                std::format(
                    "CATEGORICAL_BOUNDARY clear={},{},{} opaque={},{},{} glass={},{},{} palette={} desc={}", clear[0],
                    clear[1], clear[2], opaque_pixel[0], opaque_pixel[1], opaque_pixel[2], glass_pixel[0],
                    glass_pixel[1], glass_pixel[2], grid.terrainPaletteForTest() != nullptr,
                    grid.textureDescriptorsForTest() != nullptr));
            PPR_TEST_ASSERT(texelDist_(opaque_pixel, clear) > 10u);
            PPR_TEST_ASSERT(texelDist_(glass_pixel, opaque_pixel) > 10u);
            PPR_TEST_ASSERT(texelDist_(glass_pixel, clear) > 2u);
            saveGridQa_(pixels, "categorical-resolved-boundary");
        };

        PPR_UNIT_TEST (grid_particle_support_and_resource_repeat) {
            const auto rhi = SharedGpu::rhiService();
            const auto shader = SharedGpu::shaderService();
            Renderer *const renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(rhi.isValid() and shader.isValid() and renderer != nullptr);
            GridTerrainVisual visual{};
            visual.m_material_id = 1u;
            visual.m_color_rgba = 0xff0000ffu;
            auto stage = opticalGridFixture_(visual, 0u);
            auto records = std::make_shared<Array<GridParticleInstance>>();
            records->push_back(GridParticleInstance{1u, 64.5, 64.5, 1.0, 1.0, 300.0, 1u});
            records->push_back(GridParticleInstance{2u, 65.5, 64.5, 1.0, 1.0, 300.0, 1u});
            GridPass grid;
            PPR_TEST_ASSERT(not grid.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not grid.shutdown());
            };
            PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));
            const auto baseline = drawOpticalGrid_(grid, 63.5f, 63.5f, 4.0f);
            stage.m_particle_batches.push_back(GridParticleBatch{0u, records});
            PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));
            const auto centered = drawOpticalGrid_(grid, 63.5f, 63.5f, 4.0f);
            // Gas is CH-lit; the cold-start fixture environment is black, so the
            // live disk composites as a real per-pixel darkening over the scene.
            PPR_TEST_ASSERT(changedOpticalPixels_(baseline, centered) > 100u);
            for (u32 x = 17u; x < 79u; ++x) {
                const auto pixel = gateTexel_(centered, x, 96u);
                PPR_TEST_ASSERT(pixel[0] <= 250u);
            }
            stage.m_uploads.clear();
            stage.m_tiles[0].m_dirty_mask = 0u;
            auto offcenter = std::make_shared<Array<GridParticleInstance>>(*records);
            (*offcenter)[0].m_position_x_m = 64.01;
            (*offcenter)[0].m_position_y_m = 64.01;
            (*offcenter)[1].m_position_x_m = 65.99;
            (*offcenter)[1].m_position_y_m = 64.99;
            stage.m_particle_batches[0].m_particles = offcenter;
            PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));
            const auto displaced = drawOpticalGrid_(grid, 63.5f, 63.5f, 4.0f);
            PPR_TEST_ASSERT(changedOpticalPixels_(centered, displaced) > 0u);
            auto half = std::make_shared<Array<GridParticleInstance>>(*offcenter);
            (*half)[0].m_volume_m3 = 0.5;
            stage.m_particle_batches[0].m_particles = half;
            PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));
            const auto partial = drawOpticalGrid_(grid, 63.5f, 63.5f, 4.0f);
            PPR_TEST_ASSERT(changedOpticalPixels_(displaced, partial) > 0u);
            stage.m_particle_batches[0].m_particles = offcenter;
            PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));
            for (u32 frame = 0u; frame < 6u; ++frame) {
                drawOpticalGridOnly_(grid, 63.5f, 63.5f, 4.0f);
            }
            const auto stable = grid.observations();
            const auto log_particle_resources = [&](const char *phase, const GridPassObservations &observed) {
                const auto buffers = grid.particleBuffersForTest();
                const auto bytes = [](const rhi::IBuffer *buffer) {
                    return buffer ? const_cast<rhi::IBuffer *>(buffer)->getDesc().size : 0u;
                };

                _.log(
                    std::format(
                        "grid particles {} instances={} bytes={} packed_bytes={} selected_ids_bytes={} "
                        "selected_args_bytes={} selected_conic_bytes={} orientation_bytes={} retained_metadata_bytes={} "
                        "fixture: capacity=2 slots=3 blocks=1 hot_stride=72 cold_stride=28 metadata_stride=32 "
                        "packed_stride=24 index_stride=4 orientation_roles=2 orientation_stride=4 census=0 "
                        "source_rows=max(1,instances)",
                        phase, observed.m_particle_instances, observed.m_particle_buffer_bytes, bytes(buffers[0]),
                        bytes(buffers[2]), bytes(buffers[1]), bytes(grid.particleConicForTest()),
                        observed.m_particle_orientation_bytes, observed.m_particle_retained_metadata_bytes));
            };

            // Exact live descriptor-byte budget: seed hot/cold + metadata + packed/ranks +
            // block counts/prefix + three slots (IDs/args/pair-packed conics) + two orientation roles.
            // 2*(72+28+32) + 2*(24+4) + (1+2)*4 + 3*(2*4+16+12) + 2*2*4 = 456.
            // History/draw alias a role; accepted metadata aliases the publication. No census is requested.
            // Pins bounded storage and once-only accounting across repeats and world retirement.
            constexpr u64 kTwoParticleBytes = 456u;
            log_particle_resources("stable", stable);
            PPR_TEST_ASSERT(stable.m_particle_instances == 2u);
            PPR_TEST_ASSERT(stable.m_particle_buffer_bytes == kTwoParticleBytes);
            PPR_TEST_ASSERT(stable.m_background_targets == 3u);
            PPR_TEST_ASSERT(stable.m_background_target_bytes == 3u * 128u * 128u * 8u);
            for (u32 frame = 0u; frame < 6u; ++frame) {
                drawOpticalGridOnly_(grid, 63.5f, 63.5f, 4.0f);
            }
            PPR_TEST_ASSERT(grid.observations().m_particle_uploads == stable.m_particle_uploads);
            PPR_TEST_ASSERT(grid.observations().m_particle_buffer_bytes == stable.m_particle_buffer_bytes);
            PPR_TEST_ASSERT(grid.observations().m_texture_entries == stable.m_texture_entries);
            PPR_TEST_ASSERT(grid.observations().m_texture_decoded_bytes == stable.m_texture_decoded_bytes);
            u32 forced_background_waits = 0u;
            for (u32 frame = 0u; frame < 3u; ++frame) {
                drawOpticalGridOnly_(grid, 3000.0f, 3000.0f, 4.0f, 64u, &forced_background_waits);
            }
            PPR_TEST_ASSERT(forced_background_waits == 3u);
            // The particles remain alive but offscreen. Resizing every old slot
            // must detach their completed roots without requiring another draw.
            PPR_TEST_ASSERT(grid.observations().m_particle_instances == 2u);
            // Three class pipelines (gas, opaque, optical) each retain at most
            // one binding per ring slot.
            PPR_TEST_ASSERT(grid.observations().m_particle_root_bindings <= 3u);
            stage.m_particle_batches[0].m_particles = std::make_shared<const Array<GridParticleInstance>>();
            PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));
            for (u32 frame = 0u; frame < 6u; ++frame) {
                drawOpticalGridOnly_(grid, 63.5f, 63.5f, 4.0f, 64u);
            }
            const auto empty = grid.observations();
            // Empty publication allocates one dummy hot/cold/metadata row; capacity stays two:
            // (72+28+32) + 2*(24+4) + (1+2)*4 + 3*(2*4+16+12) + 2*2*4 = 324.
            log_particle_resources("empty", empty);
            PPR_TEST_ASSERT(empty.m_particle_instances == 0u);
            PPR_TEST_ASSERT(empty.m_particle_buffer_bytes == 324u);
            PPR_TEST_ASSERT(empty.m_particle_root_bindings <= 3u);
            PPR_TEST_ASSERT(empty.m_background_targets == 3u);
            PPR_TEST_ASSERT(empty.m_background_target_bytes == 3u * 64u * 64u * 8u);
            _.log(
                std::format(
                    "grid resources decoded={} particle={} backdrop={} draws={} uploads={}",
                    empty.m_texture_decoded_bytes, stable.m_particle_buffer_bytes, empty.m_background_target_bytes,
                    empty.m_draw_commands, empty.m_particle_uploads));
            const auto timing = renderer->lastGpuFrameTiming();
            PPR_TEST_ASSERT(timing.has_value());
            PPR_TEST_ASSERT(std::isfinite(timing->m_milliseconds) and timing->m_milliseconds >= 0.0f);
            _.log(std::format("grid completed GPU frame ms={}", timing->m_milliseconds));
            const auto empty_pixels = drawOpticalGrid_(grid, 63.5f, 63.5f, 4.0f, 64u);
            for (u64 cycle = 0u; cycle < 3u; ++cycle) {
                auto replacement = opticalGridFixture_(visual, 0u);
                replacement.m_content_fingerprint = 100u + cycle;
                replacement.m_particle_batches.push_back(GridParticleBatch{0u, records});
                const u64 job = 20u + cycle * 2u;
                // Diagnostic previews replace graphics while retaining one simulation generation.
                constexpr u64 generation = 41u;
                PPR_TEST_ASSERT(grid.worldCandidateAdmissionReady(renderer->completedFenceValue()));
                PPR_TEST_ASSERT(not grid.stageWorldCandidate(job, generation, replacement));
                const auto partial_candidate = grid.advanceWorldCandidate(
                    rhi->getDevice(), renderer->completedFenceValue(), 1u);
                PPR_TEST_ASSERT(partial_candidate.has_value());
                grid.cancelWorldCandidate(job);
                // Settle initialization uploads through the next owned submit
                // before asking retirement to release their resources.
                const auto retained = drawOpticalGrid_(grid, 63.5f, 63.5f, 4.0f, 64u);
                bool admitted = false;
                for (u32 step = 0u; step < 32u and not admitted; ++step) {
                    admitted = grid.worldCandidateAdmissionReady(renderer->completedFenceValue());
                }
                PPR_TEST_ASSERT(admitted);
                if (cycle == 0u) {
                    PPR_TEST_ASSERT(changedOpticalPixels_(empty_pixels, retained) == 0u);
                }
                PPR_TEST_ASSERT(not grid.stageWorldCandidate(job + 1u, generation, replacement));
                bool prepared = false;
                for (u32 step = 0u; step < 32u and not prepared; ++step) {
                    const auto progress = grid.advanceWorldCandidate(
                        rhi->getDevice(), renderer->completedFenceValue(), 8u);
                    PPR_TEST_ASSERT(progress.has_value());
                    prepared = *progress;
                }
                PPR_TEST_ASSERT(prepared);
                PPR_TEST_ASSERT(
                    not grid.activateWorldCandidate(job + 1u, generation, replacement.m_content_fingerprint));
                PPR_TEST_ASSERT(grid.worldGeneration() == generation);
                admitted = false;
                // Drain inside the first active encode. Waiting another frame
                // could make generation-only retirement accidentally succeed.
                drawOpticalGridOnly_(grid, 63.5f, 63.5f, 4.0f, 64u, nullptr, &admitted);
                PPR_TEST_ASSERT(admitted);
                const auto settled = grid.observations();
                // The retired world has drained; the replacement owns the same two-row cohort.
                log_particle_resources("settled replacement", settled);
                PPR_TEST_ASSERT(settled.m_particle_instances == 2u);
                PPR_TEST_ASSERT(settled.m_particle_buffer_bytes == kTwoParticleBytes);
                PPR_TEST_ASSERT(settled.m_texture_entries == stable.m_texture_entries);
                PPR_TEST_ASSERT(settled.m_texture_decoded_bytes == stable.m_texture_decoded_bytes);
                PPR_TEST_ASSERT(settled.m_background_target_bytes == empty.m_background_target_bytes);
                PPR_TEST_ASSERT(grid.observations().m_retained_atlases == 1u);
            }
        };

        // ------------------------------------------------------------------
        // resident particle coverage, ownership and source revocation
        // ------------------------------------------------------------------

        PPR_UNIT_TEST (grid_resident_circle_mask_motion_overlap_occlusion_and_leases) {
            const auto rhi = SharedGpu::rhiService();
            const auto shader = SharedGpu::shaderService();
            Renderer *const renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(rhi.isValid() and shader.isValid() and renderer != nullptr);
            auto &device = rhi->getDevice();
            GridPass grid;
            PPR_TEST_ASSERT(not grid.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not renderer->waitOnHost());
                PPR_TEST_ASSERT(not grid.shutdown());
            };
            // This black optical liquid shows coverage by attenuating the
            // clear color. The liquid response does not sample fine CH.
            GridTerrainVisual visual{};
            visual.m_material_id = 1u;
            visual.m_color_rgba = 0x000000ffu;
            visual.m_opacity = 0.5f;
            visual.m_ior = 1.0f;
            visual.m_surface_flags = kGridSurfaceParticleLiquid | kGridSurfaceOpticalBlend;
            auto stage = opticalGridFixture_(visual, 0u);
            stage.m_has_background = false;
            // These fixed pixel probes use a 0.5 m sphere and skirt plane.
            stage.m_reference_thickness_m = 2.0f;
            auto terrain_visual = visual;
            terrain_visual.m_material_id = 2u;
            terrain_visual.m_color_rgba = 0x0000ffffu;
            terrain_visual.m_opacity = 1.0f;
            // Terrain, not a particle material: no phase and no optical blend.
            terrain_visual.m_surface_flags = 0u;
            stage.m_terrain_visuals.push_back(terrain_visual);
            PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));

            struct Hot {
                std::array<float, 18u> fields{};
            };
            struct Cold {
                std::array<float, 7u> fields{};
            };
            // Numerical: 18 scalar words * 4 = 72 bytes. Read-only: six floats
            // plus the property-row word * 4 = 28 bytes (not the pre-B1 24).
            static_assert(sizeof(Hot) == kGridParticleNumericalStride and sizeof(Cold) == kGridParticleReadonlyStride);
            std::array<Hot, 2u> hot{};
            std::array<Cold, 2u> cold{};
            // At 16 px/m the calibrated contour has a radius of 16.13 px
            // before filtering (0.881068630 * 1.525948559 * 0.75 m). The
            // authored radius projects to 12 px, but the intersection sphere
            // is slab-clamped to 0.5 m (8 px). The rim probe exercises the
            // density skirt. Keep the 0.5 m skirt plane
            // inside the camera's one-metre orthographic depth range.
            constexpr float kBodyRadius = 0.75f;
            const auto draw_liquid = [&](const float x = 60.0f, const float y = 60.0f, const float width = 8.0f,
                                         const PostProcessSettings *const post = nullptr, const u32 scale = 1u,
                                         const float roll = 0.0f, const u32 height = 0u,
                                         const float camera_z = -0.25f) {
                return drawOpticalGrid_(
                    grid, x, y, width, 128u, nullptr, nullptr, post, scale, nullptr, false, 0u, 0u, true, roll, height,
                    camera_z);
            };

            const auto draw_with_far_plane_through_particle = [&] {
                // The far plane at z=0.25 m separates the front hit and sphere centre.
                return draw_liquid(60.0f, 60.0f, 8.0f, nullptr, 1u, 0.0f, 0u, -0.75f);
            };

            for (u32 row = 0u; row < 2u; ++row) {
                hot[row].fields[0u] = 67.0f;
                hot[row].fields[1u] = 67.0f;
                hot[row].fields[15u] = 1.0f;
                cold[row].fields[1u] = std::numbers::pi_v<float> * kBodyRadius * kBodyRadius;
                cold[row].fields[3u + row] = 1.0f;
            }

            auto live = std::make_shared<std::atomic<u64>>(0u);
            u64 epoch = 0u;
            GridParticleGpuView selected;

            const auto apply_view = [&](const GridParticleGpuView &view) {
                const auto error = grid.applyGpuParticleView(view);
                if (not error) {
                    return error;
                }

                const auto numerical = view.m_numerical ? view.m_numerical->getDesc() : rhi::BufferDesc{};
                const auto readonly = view.m_readonly ? view.m_readonly->getDesc() : rhi::BufferDesc{};
                const auto count = view.m_metadata ? view.m_metadata->m_count : 0u;
                const auto moving = view.m_metadata ? view.m_metadata->m_moving_count : 0u;
                _.log(
                    std::format(
                        "PARTICLE_VIEW_REJECTED error={} layout={} numerical_stride={} readonly_stride={} origin={} "
                        "metadata_present={} rows_present={} count={} moving_count={} numerical_present={} "
                        "numerical_buffer_size={} numerical_buffer_stride={} readonly_present={} "
                        "readonly_buffer_size={} readonly_buffer_stride={} cell_metres={}",
                        error.message(), view.m_layout, view.m_stride, view.m_readonly_stride, view.m_origin,
                        bool(view.m_metadata), view.m_metadata and bool(view.m_metadata->m_rows), count, moving,
                        bool(view.m_numerical), numerical.size, numerical.elementSize, bool(view.m_readonly),
                        readonly.size, readonly.elementSize, view.m_metadata ? view.m_metadata->m_cell_metres : 0.0));

                const auto check = [&](const bool valid, const std::string_view term) {
                    if (not valid) {
                        _.log(std::format("PARTICLE_VIEW_FAILED_TERM {}", term));
                    }
                };

                check(grid.gpuParticleFrameCurrent(view), "frame identity");
                check(bool(view.m_metadata), "metadata present");
                check(bool(view.m_numerical), "numerical buffer present");
                check(bool(view.m_readonly), "readonly buffer present");
                check(view.m_layout == kGridParticleNumericalLayout, "layout == 5");
                check(view.m_stride == kGridParticleNumericalStride, "numerical stride == 72");
                check(view.m_readonly_stride == kGridParticleReadonlyStride, "readonly stride == 28");
                check(view.m_origin == 3.0, "origin == 3");
                check(count <= kGridParticleCapacity, "count <= capacity");
                check(view.m_metadata and bool(view.m_metadata->m_rows), "metadata rows present");
                check(numerical.elementSize == kGridParticleNumericalStride, "numerical descriptor stride == 72");
                check(
                    numerical.size >= std::max<u64>(1u, moving) * kGridParticleNumericalStride,
                    "numerical descriptor size >= max(1, moving_count) * 72");
                check(readonly.elementSize == kGridParticleReadonlyStride, "readonly descriptor stride == 28");
                check(
                    readonly.size >= std::max<u64>(1u, moving) * kGridParticleReadonlyStride,
                    "readonly descriptor size >= max(1, moving_count) * 28");
                check(
                    view.m_metadata and
                        view.m_metadata->m_cell_metres == (stage.m_cell_size_m == 1.0f ? 1.0 : 1.0 / 3.0),
                    "metadata cell metres == fixture cell metres");
                return error;
            };

            const auto buffer = [&](const u64 stride, const u32 count, const void *data) {
                rhi::BufferDesc desc{};
                desc.size = std::max(1u, count) * stride;
                desc.elementSize = safe_narrowing(stride);
                desc.memoryType = rhi::MemoryType::DeviceLocal;
                desc.usage = rhi::BufferUsage::ShaderResource;
                desc.defaultState = rhi::ResourceState::ShaderResource;
                rhi::ComPtr<rhi::IBuffer> result;
                PPR_TEST_ASSERT(not make_error_code(device.createBuffer(desc, data, result.writeRef())));
                return result;
            };

            const auto publish = [&](const u32 count) {
                Array<GridParticleMetadataRow> rows(count);
                for (u32 row = 0u; row < count; ++row) {
                    rows[row].m_id_low = row + 1u;
                    rows[row].m_source_row = row;
                    rows[row].m_material_temperature = 1u;
                    rows[row].m_radius = 1.0f;
                }

                const auto metadata = prepareGridParticleMetadata(device, rows, count, 1.0, ++epoch);
                PPR_TEST_ASSERT(metadata.has_value());
                selected.m_numerical = buffer(sizeof(Hot), count, hot.data());
                selected.m_readonly = buffer(sizeof(Cold), count, cold.data());
                selected.m_metadata = *metadata;
                selected.m_live_epoch = live;
                selected.m_world = grid.activeWorldIdentity();
                selected.m_device_epoch = epoch;
                selected.m_publication = epoch;
                live->store(epoch, std::memory_order_release);
                PPR_TEST_ASSERT(not apply_view(selected));
            };

            publish(0u);
            const auto background = draw_liquid();
            const auto clipped_background = draw_with_far_plane_through_particle();
            publish(1u);
            const auto circle = draw_liquid();
            // Reference terrain rotates after particle preparation. Both slots
            // must retain this submission, and the pixel checks must draw its IDs.
            PPR_TEST_ASSERT(std::ranges::count(grid.slotCompletionValues(), renderer->lastSubmittedFenceValue()) == 2);

            const auto centre = gateTexel_(circle, 64u, 64u);
            const auto clear = gateTexel_(background, 64u, 64u);
            _.log(
                std::format(
                    "RESIDENT-PARTICLE centre_rgba=[{},{},{},{}] clear_rgba=[{},{},{},{}] expected_rgb=[{},{},{}] tolerance=2",
                    centre[0], centre[1], centre[2], centre[3], clear[0], clear[1], clear[2], clear[3],
                    std::lround(clear[0] * 0.5), std::lround(clear[1] * 0.5), std::lround(clear[2] * 0.5)));

            // The optical liquid's authored black tint keeps its premultiplied
            // color black, so alpha0.5 over the captured clear leaves half of
            // every clear channel.
            for (u32 channel = 0u; channel < 3u; ++channel) {
                PPR_TEST_ASSERT(std::abs(int(centre[channel]) - int(std::lround(clear[channel] * 0.5))) <= 2);
            }
            PPR_TEST_ASSERT(gateTexel_(circle, 78u, 78u) == gateTexel_(background, 78u, 78u));
            PPR_TEST_ASSERT(texelDist_(gateTexel_(circle, 76u, 64u), gateTexel_(background, 76u, 64u)) > 2u);
            saveGridQa_(circle, "particle-circle-native");

            const auto clipped_circle = draw_with_far_plane_through_particle();
            PPR_TEST_ASSERT(
                texelDist_(gateTexel_(clipped_circle, 64u, 64u), gateTexel_(clipped_background, 64u, 64u)) > 2u);

            hot[0u].fields[0u] += 0.125f;
            publish(1u);
            const auto moved = draw_liquid();
            PPR_TEST_ASSERT(changedOpticalPixels_(circle, moved) > 0u);
            // 1/8 cell at16 pixels/cell translates exactly two native pixels.
            for (u32 y = 44u; y < 84u; ++y) {
                for (u32 x = 44u; x < 84u; ++x)
                    PPR_TEST_ASSERT(gateTexel_(moved, x + 2u, y) == gateTexel_(circle, x, y));
            }

            hot[0u].fields[0u] = 67.0f;
            publish(2u);
            const auto overlap = draw_liquid();
            // At 17.5 px, two coincident supports cross the body threshold
            // where one does not. The center still applies mean opacity once.
            PPR_TEST_ASSERT(gateTexel_(overlap, 64u, 64u) == centre);
            PPR_TEST_ASSERT(gateTexel_(circle, 81u, 64u) == gateTexel_(background, 81u, 64u));
            PPR_TEST_ASSERT(texelDist_(gateTexel_(overlap, 81u, 64u), gateTexel_(background, 81u, 64u)) > 2u);

            rhi::IndirectDrawArguments args{};
            const auto buffers = grid.particleBuffersForTest();
            PPR_TEST_ASSERT(not make_error_code(device.readBuffer(buffers[1u], 0u, sizeof(args), &args)));
            PPR_TEST_ASSERT(args.vertexCountPerInstance == 6u and args.instanceCount == 2u);
            saveGridQa_(overlap, "particle-overlap-native");

            // A second row lies inside the first row's padded quad but outside
            // its body. Its center must still appear.
            hot[1u].fields[0u] = 67.85f;
            hot[1u].fields[1u] = 67.85f;
            constexpr float kCornerRadius = 0.125f;
            cold[1u].fields[1u] = std::numbers::pi_v<float> * kCornerRadius * kCornerRadius;
            publish(2u);
            const auto corner = draw_liquid();
            PPR_TEST_ASSERT(gateTexel_(circle, 77u, 50u) == gateTexel_(background, 77u, 50u));
            PPR_TEST_ASSERT(gateTexel_(corner, 77u, 50u)[1] < gateTexel_(background, 77u, 50u)[1]);

            publish(1u);
            const auto zoomed_out = draw_liquid(56.0f, 56.0f, 16.0f);
            PPR_TEST_ASSERT(gateTexel_(zoomed_out, 76u, 64u) == gateTexel_(background, 76u, 64u));
            const auto aspect = draw_liquid(60.0f, 62.0f, 8.0f, nullptr, 1u, 0.0f, 64u);
            // Width 8 at 128 pixels gives 16 pixels/metre on both axes. The
            // body must contain +/-12 and exclude +/-20 in the 128x64 viewport.
            PPR_TEST_ASSERT(texelDist_(gateTexel_(aspect, 64u, 32u), clear) > 2u);
            for (const int direction: {-1, 1}) {
                PPR_TEST_ASSERT(texelDist_(gateTexel_(aspect, u32(64 + direction * 12), 32u), clear) > 2u);
                PPR_TEST_ASSERT(texelDist_(gateTexel_(aspect, 64u, u32(32 + direction * 12)), clear) > 2u);
                PPR_TEST_ASSERT(gateTexel_(aspect, u32(64 + direction * 20), 32u) == clear);
                PPR_TEST_ASSERT(gateTexel_(aspect, 64u, u32(32 + direction * 20)) == clear);
            }

            const auto rotated = draw_liquid(60.0f, 60.0f, 8.0f, nullptr, 1u, std::numbers::pi_v<float> * 0.25f);
            PPR_TEST_ASSERT(std::abs(int(gateTexel_(rotated, 64u, 64u)[0]) - int(centre[0])) <= 2);
            PPR_TEST_ASSERT(gateTexel_(rotated, 78u, 78u) == gateTexel_(background, 78u, 78u));
            PostProcessSettings circle_post{};
            circle_post.m_auto_exposure = false;
            const auto pixelized = draw_liquid(60.0f, 60.0f, 8.0f, &circle_post, 4u);
            PPR_TEST_ASSERT(texelDist_(gateTexel_(pixelized, 64u, 64u), gateTexel_(pixelized, 80u, 80u)) > 2u);
            saveGridQa_(pixelized, "particle-circle-pixelized");

            // The field clips to the committed opaque cell, not the legacy
            // contour ramp. Publish the resolved cell and its no-winner entry
            // together; the other three quadrants of the disk remain in vacuum.
            stage.m_uploads[0u].m_cell_materials[64u * 128u + 64u] = 2u;
            PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));
            Array<u32> resolved(WorldLightingPass::kCellCount, 0u);
            const auto terrain_cell = lighting::packCell(2u, 300.0);
            PPR_TEST_ASSERT(terrain_cell.has_value());
            resolved[64u * WorldLightingPass::kWorldEdge + 64u] = *terrain_cell;

            const Array<lighting::PackedCH> fine_ch(lighting::kFineCHRecordCount, lighting::PackedCH{});
            const Array<u32> winners(resolved.size(), 0xffffffffu);
            PPR_TEST_ASSERT(not DisplayCHTest::set(
                grid, rhi->getDevice(), buffer(sizeof(u32), safe_narrowing(resolved.size()), resolved.data()),
                fine_ch));
            PPR_TEST_ASSERT(not grid.setParticleOwnershipForTest(
                buffer(sizeof(u32), safe_narrowing(winners.size()), winners.data())));

            publish(0u);
            const auto terrain = draw_liquid();
            publish(1u);
            const auto occupied = draw_liquid();

            for (const auto &[x, y]: {std::pair{72u, 56u}, std::pair{65u, 62u}}) {
                PPR_TEST_ASSERT(texelDist_(gateTexel_(circle, x, y), gateTexel_(background, x, y)) > 2u);
                PPR_TEST_ASSERT(texelDist_(gateTexel_(terrain, x, y), gateTexel_(background, x, y)) > 2u);
                PPR_TEST_ASSERT(gateTexel_(occupied, x, y) == gateTexel_(terrain, x, y));
            }

            PPR_TEST_ASSERT(texelDist_(gateTexel_(occupied, 56u, 56u), gateTexel_(terrain, 56u, 56u)) > 2u);
            saveGridQa_(occupied, "particle-terrain-categorical");

            const auto before = grid.observations();
            drawOpticalGridOnly_(grid, 3000.0f, 3000.0f, 8.0f);
            const auto culled = grid.particleBuffersForTest();
            PPR_TEST_ASSERT(not make_error_code(device.readBuffer(culled[1u], 0u, sizeof(args), &args)));
            PPR_TEST_ASSERT(args.instanceCount == 0u);
            PPR_TEST_ASSERT(grid.observations().m_particle_uploads == before.m_particle_uploads);

            // Null GPU buffers and layout/stride mismatches make current() false
            // and therefore hold. Probe structural rejection with current views.
            auto invalid = selected;
            invalid.m_origin = 0.0;
            PPR_TEST_ASSERT(invalid.current());
            PPR_TEST_ASSERT(apply_view(invalid) == std::errc::invalid_argument);

            invalid = selected;
            invalid.m_metadata.reset();
            PPR_TEST_ASSERT(invalid.current());
            PPR_TEST_ASSERT(apply_view(invalid) == std::errc::invalid_argument);

            const auto uploads_before_hold = grid.observations().m_particle_uploads;
            const auto packs_before_hold = grid.particlePackEncodesForTest();
            const auto packed_epoch_before_hold = grid.particlePackedEpochForTest();
            live->fetch_add(1u, std::memory_order_release);
            PPR_TEST_ASSERT(not selected.current());
            PPR_TEST_ASSERT(not apply_view(selected));
            PPR_TEST_ASSERT(grid.particlePresentationForTest() == EParticlePresentation::held);
            PPR_TEST_ASSERT(not grid.activeParticlePresentation().has_value());
            PPR_TEST_ASSERT(grid.observations().m_particle_uploads == uploads_before_hold);
            PPR_TEST_ASSERT(grid.particlePackEncodesForTest() == packs_before_hold);
            PPR_TEST_ASSERT(grid.particlePackedEpochForTest() == packed_epoch_before_hold);

            // The capture-only projection observes committed metadata order,
            // independently of circle packing, visibility and later epochs.
            const auto publish_census = [&](const std::span<const Hot> numerical, const std::span<const Cold> readonly,
                                            const std::span<const GridParticleMetadataRow> rows, const u32 moving_count,
                                            const double cell_metres = 1.0) {
                const auto metadata = prepareGridParticleMetadata(device, rows, moving_count, cell_metres, ++epoch);
                PPR_TEST_ASSERT(metadata.has_value());
                PPR_TEST_ASSERT(
                    numerical.size() >= std::max(1u, moving_count) and readonly.size() >= std::max(1u, moving_count));

                GridParticleGpuView next{};
                next.m_numerical = buffer(sizeof(Hot), moving_count, numerical.data());
                next.m_readonly = buffer(sizeof(Cold), moving_count, readonly.data());
                next.m_metadata = *metadata;
                next.m_live_epoch = live;
                next.m_world = grid.activeWorldIdentity();
                next.m_device_epoch = epoch;
                next.m_publication = epoch;
                next.m_terrain_revision = 17u;
                next.m_joint_tick = epoch * 3u;
                live->store(epoch, std::memory_order_release);
                PPR_TEST_ASSERT(not apply_view(next));
                selected = std::move(next);
            };

            const auto census_target = makeRenderTarget_(device, 16u);
            PPR_TEST_ASSERT(census_target.has_value());
            PPR_DEFER {
                if (renderer->waitOnHost()) {
                    hal::fatalExit("particle-census-fixture-completion-unknown");
                }
            };

            const auto capture_census = [&](const u32 world_edge) {
                const auto camera = spatialGridCamera_(16u, 16u, 3000.0f, 3000.0f, 8.0f);
                PPR_TEST_ASSERT(not grid.update(TimeSpan{}, camera));

                const auto prepare = [&](const PreRenderContext &context) {
                    return grid.prepareGpuParticles(context, world_edge);
                };

                const auto previous_submission = renderer->lastSubmittedFenceValue();
                PPR_TEST_ASSERT(
                    not renderer->renderToTexture(targetRef_(census_target), {}, {}, PreRenderCallback{prepare}));
                PPR_TEST_ASSERT(renderer->lastSubmitSettlement() == FrameSettlement::kSubmitted);
                const auto submitted = renderer->lastSubmittedFenceValue();
                PPR_TEST_ASSERT(submitted > previous_submission);
                grid.notifyFrameSubmitted(submitted);

                const auto unknown_completion = grid.readParticleCensus(kFenceValueNone, submitted);
                PPR_TEST_ASSERT(not unknown_completion and unknown_completion.error() == std::errc::invalid_argument);

                PPR_TEST_ASSERT(not renderer->waitOnHost());
                PPR_TEST_ASSERT(not renderer->waitForFenceValue(submitted));
                const auto completed = renderer->completedFenceValue();
                PPR_TEST_ASSERT(completed >= submitted);

                const auto wrong_fence = grid.readParticleCensus(completed, previous_submission);
                PPR_TEST_ASSERT(not wrong_fence and wrong_fence.error() == std::errc::invalid_argument);
                const auto no_fence = grid.readParticleCensus(completed, kFenceValueNone);
                PPR_TEST_ASSERT(not no_fence and no_fence.error() == std::errc::invalid_argument);

                auto census = grid.readParticleCensus(completed, submitted);
                PPR_TEST_ASSERT(census.has_value());
                const GridParticlePresentationIdentity identity{
                    selected.m_world, selected.m_publication, selected.m_terrain_revision, selected.m_joint_tick};
                PPR_TEST_ASSERT(census->m_identity == identity);
                PPR_TEST_ASSERT(
                    census->m_device_epoch == selected.m_device_epoch and census->m_submission == submitted);
                PPR_TEST_ASSERT(
                    census->m_world_edge == world_edge and census->m_rows.size() == selected.m_metadata->m_count);

                const u64 minimum_bytes = std::max<std::size_t>(1u, census->m_rows.size()) *
                                          sizeof(GridParticleCensusRow);
                PPR_TEST_ASSERT(
                    census->m_device_bytes >= minimum_bytes and census->m_readback_bytes == census->m_device_bytes);
                PPR_TEST_ASSERT(census->m_cpu_bytes >= census->m_rows.size() * sizeof(GridParticleCensusRow));
                return std::move(*census);
            };
            const auto check_rows = [](const GridParticleCensus &census,
                                        const std::span<const GridParticleCensusRow> expected) {
                PPR_TEST_ASSERT(census.m_rows.size() == expected.size());

                for (std::size_t index = 0u; index < expected.size(); ++index) {
                    const auto &actual = census.m_rows[index];
                    const auto &wanted = expected[index];
                    PPR_TEST_ASSERT(actual.m_id_low == wanted.m_id_low and actual.m_id_high == wanted.m_id_high);
                    PPR_TEST_ASSERT(actual.m_material == wanted.m_material and actual.m_status == wanted.m_status);
                    PPR_TEST_ASSERT(actual.m_cell_x == wanted.m_cell_x and actual.m_cell_y == wanted.m_cell_y);
                }
            };

            auto census_hot = hot;
            census_hot[0u].fields[0u] = 67.75f;
            census_hot[0u].fields[1u] = 67.5f;
            census_hot[1u].fields[0u] = 67.25f;
            census_hot[1u].fields[1u] = 67.125f;
            const std::array<GridParticleMetadataRow, 4u> census_metadata{{
                {1u, 1u, 1u, 2u, 0.0f, 0.0f, 1.0f},
                {2u, 1u, 0u, 1u, 0.0f, 0.0f, 1.0f},
                {3u, 1u, 0xffff'ffffu, 1u, 64.375f, 64.625f, 1.0f},
                {4u, 1u, 0xffff'ffffu, 2u, 256.25f, 300.75f, 1.0f},
            }};
            const std::array<GridParticleCensusRow, 4u> expected_census{{
                {1u, 1u, 2u, 0u, 64u, 64u},
                {2u, 1u, 1u, 0u, 64u, 64u},
                {3u, 1u, 1u, 0u, 64u, 64u},
                {4u, 1u, 2u, 0u, 256u, 300u},
            }};

            const auto absent_census = grid.readParticleCensus(
                renderer->completedFenceValue(), renderer->lastSubmittedFenceValue());
            PPR_TEST_ASSERT(not absent_census and absent_census.error() == std::errc::state_not_recoverable);

            publish_census(census_hot, cold, census_metadata, 2u);
            const auto first_census = capture_census(4096u);
            check_rows(first_census, expected_census);

            // The same packed cohort is reused, but a different diagnostic
            // domain must still produce a new all-row census and exact receipt.
            auto expected_small = expected_census;
            expected_small[3u] = {4u, 1u, 2u, kGridParticleCensusOutside};
            const auto cached_census = capture_census(256u);
            check_rows(cached_census, expected_small);
            PPR_TEST_ASSERT(
                cached_census.m_identity == first_census.m_identity and
                cached_census.m_device_epoch == first_census.m_device_epoch);
            PPR_TEST_ASSERT(cached_census.m_submission > first_census.m_submission);
            check_rows(first_census, expected_census);

            const std::weak_ptr<const GridParticleMetadataResource> captured_metadata = selected.m_metadata;
            publish_census(census_hot, cold, census_metadata, 2u);
            PPR_TEST_ASSERT(not captured_metadata.expired());
            const auto later_tick = grid.readParticleCensus(
                renderer->completedFenceValue(), cached_census.m_submission);
            PPR_TEST_ASSERT(later_tick.has_value());
            PPR_TEST_ASSERT(later_tick->m_identity == cached_census.m_identity);
            PPR_TEST_ASSERT(later_tick->m_device_epoch == cached_census.m_device_epoch);
            check_rows(*later_tick, expected_small);

            auto wrong_cohort = selected;
            ++wrong_cohort.m_world.m_content_fingerprint;
            PPR_TEST_ASSERT(grid.applyGpuParticleView(wrong_cohort) == std::errc::invalid_argument);

            std::array<Hot, 6u> boundary_hot{};
            std::array<Cold, 6u> boundary_cold{};
            for (u32 row = 0u; row < boundary_hot.size(); ++row) {
                boundary_hot[row].fields[15u] = 1.0f;
                boundary_cold[row].fields[1u] = 1.0f;
            }

            boundary_hot[0u].fields[0u] = boundary_hot[0u].fields[1u] = 3.0f;
            boundary_hot[1u].fields[0u] = 4099.0f;
            boundary_hot[1u].fields[1u] = 3.0f;
            boundary_hot[2u].fields[0u] = 2.75f;
            boundary_hot[2u].fields[1u] = 4.0f;
            boundary_hot[3u].fields[0u] = std::numeric_limits<float>::quiet_NaN();
            boundary_hot[3u].fields[1u] = 67.0f;
            for (const u32 row: {4u, 5u}) {
                boundary_hot[row].fields[0u] = 8.75f;
                boundary_hot[row].fields[1u] = 9.25f;
            }

            boundary_hot[4u].fields[15u] = 0.0f;
            boundary_hot[5u].fields[15u] = std::numeric_limits<float>::quiet_NaN();
            const std::array<GridParticleMetadataRow, 8u> boundary_metadata{{
                {10u, 2u, 2u, 1u, 0.0f, 0.0f, 1.0f},
                {20u, 2u, 5u, 2u, 0.0f, 0.0f, 1.0f},
                {30u, 2u, 0u, 1u, 0.0f, 0.0f, 1.0f},
                {40u, 2u, 4u, 2u, 0.0f, 0.0f, 1.0f},
                {50u, 2u, 1u, 1u, 0.0f, 0.0f, 1.0f},
                {60u, 2u, 3u, 2u, 0.0f, 0.0f, 1.0f},
                {70u, 2u, 0xffff'ffffu, 1u, 4096.0f, 0.0f, 1.0f},
                {80u, 2u, 0xffff'ffffu, 2u, 0.0f, 4095.75f, 1.0f},
            }};
            const std::array<GridParticleCensusRow, 8u> expected_boundary{{
                {10u, 2u, 1u, kGridParticleCensusOutside},
                {20u, 2u, 2u, kGridParticleCensusInvalid, 5u, 6u},
                {30u, 2u, 1u, 0u, 0u, 0u},
                {40u, 2u, 2u, kGridParticleCensusInactive, 5u, 6u},
                {50u, 2u, 1u, kGridParticleCensusOutside},
                {60u, 2u, 2u, kGridParticleCensusInvalid},
                {70u, 2u, 1u, kGridParticleCensusOutside},
                {80u, 2u, 2u, 0u, 0u, 4095u},
            }};
            publish_census(boundary_hot, boundary_cold, boundary_metadata, 6u);
            const auto boundary_census = capture_census(4096u);
            check_rows(boundary_census, expected_boundary);
            check_rows(first_census, expected_census);

            publish_census(census_hot, cold, {}, 0u);
            const auto empty_census = capture_census(4096u);
            PPR_TEST_ASSERT(empty_census.m_rows.empty() and empty_census.m_cpu_bytes == 0u);

            // An encoded census without an accepted submission cannot be
            // relabelled with the previously completed capture fence.
            const auto rejected_prepare = [&](const PreRenderContext &context) -> std::error_code {
                PPR_RETURN_ERROR_ON_FAIL(GridMaterialGate, grid.prepareGpuParticles(context, 4096u));
                PPR_RETURN_ERROR_ON_FAIL(GridMaterialGate, std::make_error_code(std::errc::operation_canceled));
                return {};
            };

            const auto before_rejection = renderer->lastSubmittedFenceValue();
            const auto rejected_census = renderer->renderToTexture(
                targetRef_(census_target), {}, {}, PreRenderCallback{rejected_prepare});
            PPR_TEST_ASSERT(rejected_census == std::errc::operation_canceled);
            PPR_TEST_ASSERT(renderer->lastSubmitSettlement() == FrameSettlement::kRejected);
            PPR_TEST_ASSERT(renderer->lastSubmittedFenceValue() == before_rejection);

            const auto unsubmitted_census = grid.readParticleCensus(renderer->completedFenceValue(), before_rejection);
            PPR_TEST_ASSERT(not unsubmitted_census and unsubmitted_census.error() == std::errc::invalid_argument);

            auto invalid_metadata = census_metadata;
            invalid_metadata[2u].m_gas_x = std::numeric_limits<float>::quiet_NaN();
            const auto nonfinite_gas = prepareGridParticleMetadata(device, invalid_metadata, 2u, 1.0, epoch + 1u);
            PPR_TEST_ASSERT(not nonfinite_gas and nonfinite_gas.error() == std::errc::invalid_argument);

            invalid_metadata = census_metadata;
            invalid_metadata[0u].m_material_temperature = 0u;
            const auto vacuum_metadata = prepareGridParticleMetadata(device, invalid_metadata, 2u, 1.0, epoch + 1u);
            PPR_TEST_ASSERT(not vacuum_metadata and vacuum_metadata.error() == std::errc::invalid_argument);

            // Gas metadata stores metres; moving Hot64 positions store native
            // cells plus the border. A third-metre cell must preserve BOTH.
            stage.m_cell_size_m = 1.0f / 3.0f;
            GridTerrainVisual vacuum_visual = visual;
            vacuum_visual.m_material_id = 3u;
            vacuum_visual.m_opacity = 1.0f;
            vacuum_visual.m_transport_model = kGridTransportVacuumV1;
            stage.m_terrain_visuals.push_back(vacuum_visual);
            prepareOpticalGrid_(grid, stage, 1u);

            auto metric_metadata = census_metadata;
            for (const u32 row: {2u, 3u}) {
                metric_metadata[row].m_gas_x /= 3.0f;
                metric_metadata[row].m_gas_y /= 3.0f;
            }

            metric_metadata[2u].m_material_temperature = 3u;
            auto expected_metric = expected_census;
            expected_metric[2u] = {3u, 1u, 3u, kGridParticleCensusVacuum, 64u, 64u};
            publish_census(census_hot, cold, metric_metadata, 2u, 1.0 / 3.0);
            const auto metric_census = capture_census(4096u);
            check_rows(metric_census, expected_metric);
            check_rows(first_census, expected_census);

            _.log(
                std::format(
                    "PARTICLE_CENSUS rows={} boundary_rows={} empty_rows={} cached_pack_capture=true "
                    "metadata_source_permutation=true later_tick_owned=true gas_cell_metres=one,one_third "
                    "final_fence={} device_bytes={} readback_bytes={} cpu_bytes={}",
                    first_census.m_rows.size(), boundary_census.m_rows.size(), empty_census.m_rows.size(),
                    metric_census.m_submission, metric_census.m_device_bytes, metric_census.m_readback_bytes,
                    metric_census.m_cpu_bytes));
        };

        // ------------------------------------------------------------------
        // element-textured solids and reconstructed liquid surfaces
        // ------------------------------------------------------------------


        PPR_UNIT_TEST (grid_surface_inventory_transitions_preserve_gas_visibility_and_single_blending) {
            const auto rhi = SharedGpu::rhiService();
            const auto shader = SharedGpu::shaderService();
            Renderer *const renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(rhi.isValid() and shader.isValid() and renderer != nullptr);
            GridPass grid;
            PPR_TEST_ASSERT(not grid.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not renderer->waitOnHost());
                PPR_TEST_ASSERT(not grid.shutdown());
            };

            GridTerrainVisual solid{};
            solid.m_material_id = 1u;
            solid.m_color_rgba = 0x0000ffffu;
            solid.m_surface_flags = kGridSurfaceParticleSolid;
            auto stage = opticalGridFixture_(solid, 0u);
            stage.m_has_background = false;
            stage.m_cell_size_m = 1.0f / 3.0f;
            auto liquid = solid;
            liquid.m_material_id = 2u;
            liquid.m_surface_flags = kGridSurfaceParticleLiquid | kGridSurfaceOpticalBlend;
            stage.m_terrain_visuals.push_back(liquid);
            // Seed rows are moving rows, so under the restored path they are
            // never gas-class: a blended particle is authored as an optical
            // liquid. The visual is named `blended` because this fixture's
            // subject (and its CMake filter) predates the solid/liquid split.
            auto blended = solid;
            blended.m_material_id = 3u;
            blended.m_color_rgba = 0x00ff0080u;
            blended.m_opacity = 0.5f;
            blended.m_surface_flags = kGridSurfaceParticleLiquid | kGridSurfaceOpticalBlend;
            stage.m_terrain_visuals.push_back(blended);
            const auto capture = [&](const std::initializer_list<GridParticleInstance> particles) {
                stage.m_particle_batches.clear();
                if (particles.size() != 0u) {
                    auto rows = std::make_shared<Array<GridParticleInstance>>(particles);
                    stage.m_particle_batches.push_back({0u, std::move(rows)});
                }

                PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));
                return drawOpticalGrid_(grid, 21.0f, 21.0f, 2.0f);
            };

            const GridParticleInstance solid_row{1u, 21.4, 22.0, 1.0 / 9.0, 1.0, 300.0, 1u};
            const GridParticleInstance liquid_row{2u, 21.8, 22.0, 1.0 / 9.0, 1.0, 300.0, 2u};
            const GridParticleInstance blended_row{3u, 22.6, 22.0, 1.0 / 9.0, 1.0, 300.0, 3u};
            const auto empty = capture({});
            const auto reference = capture({blended_row});
            const auto gas_pixel = gateTexel_(reference, 102u, 64u);
            const auto clear_pixel = gateTexel_(empty, 102u, 64u);
            // The blended liquid composites its own tint over the clear color
            // once. Visibility is proven by a real per-pixel change, not a fixed
            // color.
            PPR_TEST_ASSERT(texelDist_(gas_pixel, clear_pixel) > 2u);

            std::ignore = capture({solid_row, liquid_row});
            const auto appended = capture({solid_row, liquid_row, blended_row});
            PPR_TEST_ASSERT(texelDist_(gateTexel_(appended, 102u, 64u), gas_pixel) <= 2u);
            auto replacement = blended_row;
            replacement.m_id = 101u;
            const auto replaced = capture({replacement});
            PPR_TEST_ASSERT(texelDist_(gateTexel_(replaced, 102u, 64u), gas_pixel) <= 2u);

            const auto removed = capture({solid_row, liquid_row});
            PPR_TEST_ASSERT(texelDist_(gateTexel_(removed, 102u, 64u), clear_pixel) <= 2u);
            const auto cleared = capture({});
            PPR_TEST_ASSERT(texelDist_(gateTexel_(cleared, 102u, 64u), clear_pixel) <= 2u);
            const auto returned = capture({replacement});
            PPR_TEST_ASSERT(texelDist_(gateTexel_(returned, 102u, 64u), gas_pixel) <= 2u);
        };


        // ------------------------------------------------------------------
        // bounded slab density and deterministic encoded-work gate
        // ------------------------------------------------------------------

        // This synthetic density/cost curve is NOT the plan's separate 4K
        // product profiling run or its p50/p95 whole-frame acceptance target.
        // No worldgen mode, density cap or machine-dependent timing assertion.
        PPR_UNIT_TEST (grid_slab_density_cost_curve) {
            constexpr u32 world_edge = 128u;
            constexpr u32 raster_edge = 512u;
            constexpr u32 frame_count = 20u;
            constexpr u32 sample_count = 4u;
            const auto rhi = SharedGpu::rhiService();
            const auto shaders = SharedGpu::shaderService();
            Renderer *const renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(rhi.isValid() and shaders.isValid() and renderer != nullptr);
            auto &device = rhi->getDevice();
            GridPass grid;
            PPR_TEST_ASSERT(not grid.initialize(*rhi, *shaders, std::filesystem::current_path()));
            PPR_DEFER {
                // Completion must be known before releasing pass resources,
                // including when a deterministic assertion fails.
                if (renderer->waitOnHost()) {
                    hal::fatalExit("slab-density-completion-unknown");
                }

                std::ignore = grid.shutdown();
            };

            const auto presentation = makePresentationGrid(int2{int(raster_edge), int(raster_edge)}, 1u);
            PPR_TEST_ASSERT(presentation.has_value());
            PPR_TEST_ASSERT(presentation->m_resolved.x == raster_edge and presentation->m_resolved.y == raster_edge);
            const auto color = makeMsaaTarget_(
                device, raster_edge, sample_count, "slab density 4x scene", rhi::Format::RGBA16Float);
            PPR_TEST_ASSERT(color.has_value());
            rhi::TextureDesc depth_desc = targetRef_(color).getDesc();
            depth_desc.format = rhi::Format::D32Float;
            depth_desc.usage = rhi::TextureUsage::DepthStencil;
            depth_desc.defaultState = rhi::ResourceState::DepthWrite;
            depth_desc.label = "slab density 4x depth";
            rhi::ComPtr<rhi::ITexture> depth;
            PPR_TEST_ASSERT(not make_error_code(device.createTexture(depth_desc, nullptr, depth.writeRef())));
            const auto color_view = targetRef_(color).getDefaultView();
            const auto depth_view = depth->getDefaultView();
            PPR_TEST_ASSERT(color_view and depth_view);
            PPR_DEFER {
                if (renderer->waitOnHost()) {
                    hal::fatalExit("slab-density-target-completion-unknown");
                }
            };

            const auto stone = lighting::packCell(1u, 300.0);
            PPR_TEST_ASSERT(stone.has_value());
            const auto solid = [](const u32 scenario, const u32 x, const u32 y) {
                switch (scenario) {
                    case 0u: return true;
                    case 1u: return x % 2u == 0u or y % 2u == 0u;
                    case 2u: return x % 2u == 0u;
                    case 3u: return x % 2u == 0u and y % 2u == 0u;
                    case 4u: return (x + y) % 2u == 0u;
                    case 5u: return false;
                    default: return x < 56u or x >= 72u or y < 56u or y >= 72u;
                }
            };
            const std::array names{
                "solid100", "solid75", "solid50_stripes", "solid25", "checker50_native_max", "empty", "cavity_near",
                "cavity_far"};
            const auto percentile = [](auto values, const u32 percent) {
                std::ranges::sort(values);
                return values[(values.size() * percent + 99u) / 100u - 1u];
            };

            // 128² cells bound extraction/upload memory to one native chunk.
            // The common [32,95]² view sees exactly blocks [2,5]² (4096 dual
            // cells), enough for multi-block/multi-case MDI. Excluding the rim
            // is intentional: virtual samples outside a slab are always solid.
            _.log(
                "SLAB_DENSITY_CONFIG world=128x128 cell_m=1 visual_thickness_m=0.5 window=512x512 "
                "pixel_scale=1 raster=512x512 samples=4 raster_sample_slots=1048576 "
                "camera=ortho,+Z,origin(32,32,-0.5),width63 cavity_near=origin(48,48,-0.5),width31 "
                "clip_depth=[0,4] warmup_frames=1 measured_frames=20 percentile=nearest_rank "
                "cold_upload_excluded=true readback_and_retirement_excluded_from_timings=true");
            _.log(
                "SLAB_DENSITY_MISSING shaded_samples: no SlabWorkCounts shaded/fragment-invocation accessor; "
                "raster_sample_slots is capacity, NOT shaded work. Total slab resident bytes and encoder-owned "
                "uploadBufferData staging residency have no GridPass accessor; exposed buffer bytes below are partial.");
            _.log(
                "SLAB_DENSITY_TABLE case solid_cells completed blocks groups instances triangles draws "
                "raster_w raster_h samples raster_sample_slots encode_ms[p50,p95,max] wait_ms[p50,p95,max] "
                "warmup_upload_bytes measured_upload_bytes instance_buffer_bytes indirect_buffer_bytes "
                "terrain_staging_buffer_bytes");

            std::array<u64, names.size()> triangle_totals{}, instance_totals{};
            for (u32 scenario = 0u; scenario < names.size(); ++scenario) {
                Array<u32> words(world_edge * world_edge, 0u);
                u64 solid_cells{};
                for (u32 y = 0u; y < world_edge; ++y) {
                    for (u32 x = 0u; x < world_edge; ++x) {
                        if (solid(scenario, x, y)) {
                            words[y * world_edge + x] = *stone;
                            ++solid_cells;
                        }
                    }
                }

                auto terrain = SlabTerrain::create(world_edge, words);
                PPR_TEST_ASSERT(terrain.has_value());
                const auto blocks = terrain->initialBlocks();
                const bool near = scenario == 6u;
                const u32 first_block = near ? 3u : 2u;
                const u32 last_block = near ? 4u : 5u;
                u64 expected_blocks{}, expected_groups{}, expected_instances{}, expected_triangles{};
                for (const auto &block: blocks) {
                    const u32 bx = block.m_block_id % 9u;
                    const u32 by = block.m_block_id / 9u;
                    if (bx < first_block or bx > last_block or by < first_block or by > last_block) {
                        continue;
                    }

                    ++expected_blocks;
                    expected_instances += block.m_records.size();
                    for (u32 mask = 1u; mask < block.m_group_counts.size(); ++mask) {
                        if (block.m_group_counts[mask] != 0u) {
                            ++expected_groups;
                            const u32 vertices = mask < 16u ? math::contourCase(mask).vertexCount() : 102u;
                            expected_triangles += u64(block.m_group_counts[mask]) * vertices / 3u;
                        }
                    }
                }

                // Analytic periodic-density oracle, independent of extraction.
                // No case-15 rectangles exist in the four fragmented patterns;
                // each visible dual cell emits one instance. Filled blocks merge.
                if (scenario <= 5u) {
                    const std::array<u64, 6u> expected_solid{16384u, 12288u, 8192u, 4096u, 8192u, 0u};

                    // Rounded corner chords have four segments, not one:
                    // 75% = 6 front + 8 wall; 25% = 4 front + 8 wall;
                    // a joined saddle has 10 front + 16 arc walls + 8 half-edge candidates.
                    const std::array<u64, 6u> triangles_per_cell{0u, 14u, 4u, 12u, 34u, 0u};
                    PPR_TEST_ASSERT(solid_cells == expected_solid[scenario]);
                    PPR_TEST_ASSERT(expected_instances == (scenario == 0u ? 16u : scenario == 5u ? 0u : 4096u));
                    PPR_TEST_ASSERT(
                        expected_triangles == (scenario == 0u ? 32u : 4096u * triangles_per_cell[scenario]));
                }

                GridStagedFrame stage{};
                stage.m_world_edge = world_edge;
                stage.m_has_catalog = true;
                stage.m_ack_seed = scenario + 1u;
                stage.m_offer = WorldOffer::live(WorldBoundary{1u, scenario + 1u, 0u, EWorldBoundaryPhase::initial});
                GridTerrainVisual visual{};
                visual.m_material_id = 1u;
                visual.m_color_rgba = 0x808080ffu;
                stage.m_terrain_visuals.push_back(visual);
                auto publication = std::make_shared<SlabPublication>();
                publication->m_initial = true;
                publication->m_revision = 1u;
                publication->m_edits.m_static_words = std::move(words);
                publication->m_edits.m_blocks = blocks;
                stage.m_slab = std::move(publication);
                prepareOpticalGrid_(grid, stage, scenario + 1u);
                PPR_TEST_ASSERT(grid.slabActive());

                CameraModel model{};
                model.m_camera_mode = ECameraProjection::orthographic;
                model.m_origin = near ? float3{48.0f, 48.0f, -0.5f} : float3{32.0f, 32.0f, -0.5f};
                model.m_ortho_scale = (near ? 31.0f : 63.0f) / float(raster_edge);
                Camera camera{ECameraProjection::orthographic};
                camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, int(raster_edge), int(raster_edge)}});
                auto snapshot = camera.getSnapshot();

                // Keep the entire front and rear inside the depth range from eye Z=-0.5.
                const float width = near ? 31.0f : 63.0f;
                snapshot.m_projection = float4x4::orthoD3D(0.0f, width, 0.0f, width, 0.0f, 4.0f);
                snapshot.m_jittered_projection = snapshot.m_projection;
                snapshot.m_view_projection = snapshot.m_view * snapshot.m_projection;
                snapshot.m_jittered_view_projection = snapshot.m_view_projection;
                snapshot.m_invert_projection = inverse(snapshot.m_projection);
                snapshot.m_invert_view_projection = inverse(snapshot.m_view_projection);
                snapshot.m_invert_jittered_view_projection = snapshot.m_invert_view_projection;

                const auto viewport = rhi::Viewport::fromSize(float(raster_edge), float(raster_edge));
                const auto scissor = rhi::ScissorRect::fromSize(raster_edge, raster_edge);
                const auto prepare = [&](const PreRenderContext &context) -> std::error_code {
                    PPR_RETURN_ERROR_ON_FAIL(
                        GridMaterialGate, grid.prepareBackgroundInputs(context, snapshot, viewport, scissor));
                    PPR_RETURN_ERROR_ON_FAIL(
                        GridMaterialGate, grid.prepareBackground(context, snapshot, viewport, scissor));
                    PPR_RETURN_ERROR_ON_FAIL(GridMaterialGate, grid.prepareGpuVisibility(context));
                    return {};
                };

                rhi::IBuffer *indirect{};
                std::size_t indirect_count{};
                const auto draw = [&](const DrawContext &context) -> std::error_code {
                    PPR_TEST_ASSERT(context.m_render_pipeline_key.m_value.m_sample_count == SampleCount::x4);

                    // The getter requires prepared visibility. renderGpuIndirect
                    // consumes that state on entry, before encoding any draw.
                    std::tie(indirect, indirect_count) = grid.slabIndirectBufferForTest();
                    PPR_RETURN_ERROR_ON_FAIL(GridMaterialGate, grid.renderGpuIndirect(context));
                    return {};
                };

                DrawSubmission submission{"slab density curve", draw};
                submission.m_viewport = viewport;
                submission.m_scissor = scissor;
                const rhi::RenderPassColorAttachment attachment{.view = color_view, .clearValue = {0, 0, 0, 1}};
                rhi::RenderPassDepthStencilAttachment depth_attachment{};
                depth_attachment.view = depth_view;
                depth_attachment.depthClearValue = 1.0f;
                const rhi::RenderPassDesc pass{
                    .colorAttachments = &attachment,
                    .colorAttachmentCount = 1u,
                    .depthStencilAttachment = &depth_attachment};

                const u32 draw_limit = rhi::indirectDrawBatchLimit(device);
                const u64 expected_draws = expected_groups == 0u ? 0u : 1u + (expected_groups - 1u) / draw_limit;
                std::array<double, frame_count> encode_ms{}, wait_ms{};
                u64 completed{}, warmup_upload_bytes{}, measured_upload_bytes{}, indirect_bytes{};
                std::ignore = grid.takeSlabWorkCounts();
                for (u32 frame = 0u; frame <= frame_count; ++frame) {
                    PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot));
                    const auto before = grid.observations();
                    const auto previous_submission = renderer->lastSubmittedFenceValue();

                    const auto start = std::chrono::steady_clock::now();
                    PPR_TEST_ASSERT(not renderer->render(
                        string_literal{std::in_place, "slab density 4x scene"}, pass, {submission},
                        PreRenderCallback{prepare}));
                    const auto submitted_at = std::chrono::steady_clock::now();
                    const auto submitted = renderer->lastSubmittedFenceValue();
                    PPR_TEST_ASSERT(submitted > previous_submission);
                    grid.notifyFrameSubmitted(submitted);

                    const auto wait_start = std::chrono::steady_clock::now();
                    PPR_TEST_ASSERT(not renderer->waitForFenceValue(submitted));
                    const auto waited_at = std::chrono::steady_clock::now();

                    PPR_TEST_ASSERT(not renderer->retireCompletedFrames());
                    PPR_TEST_ASSERT(renderer->completedFenceValue() >= submitted);

                    const auto work = grid.takeSlabWorkCounts();
                    PPR_TEST_ASSERT(work.m_visible_blocks == expected_blocks);
                    PPR_TEST_ASSERT(work.m_visible_groups == expected_groups);
                    PPR_TEST_ASSERT(work.m_indirect_records == expected_groups);
                    PPR_TEST_ASSERT(work.m_triangles == expected_triangles);
                    const u64 draws = grid.observations().m_draw_commands - before.m_draw_commands;
                    PPR_TEST_ASSERT(draws == expected_draws);
                    PPR_TEST_ASSERT(indirect_count == expected_groups);

                    // The draw callback captured the args before consuming
                    // prepared visibility. The pass owns the buffer until the
                    // next preparation; read only after this exact fence.
                    Array<rhi::IndirectDrawArguments> args(indirect_count);
                    if (indirect_count != 0u) {
                        PPR_TEST_ASSERT(indirect != nullptr);
                        PPR_TEST_ASSERT(not make_error_code(
                            device.readBuffer(indirect, 0u, args.size() * sizeof(args.front()), args.data())));
                        indirect_bytes = indirect->getDesc().size;
                    }

                    u64 instances{}, triangles{};
                    for (const auto &arg: args) {
                        instances += arg.instanceCount;
                        triangles += u64(arg.vertexCountPerInstance) * arg.instanceCount / 3u;
                    }

                    PPR_TEST_ASSERT(instances == expected_instances and triangles == expected_triangles);
                    if (frame == 0u) {
                        warmup_upload_bytes = work.m_upload_bytes;
                        continue;
                    }

                    const double encode = std::chrono::duration<double, std::milli>(submitted_at - start).count();
                    const double wait = std::chrono::duration<double, std::milli>(waited_at - wait_start).count();
                    encode_ms[frame - 1u] = encode;
                    wait_ms[frame - 1u] = wait;
                    measured_upload_bytes += work.m_upload_bytes;
                    ++completed;
                    _.log(
                        std::format(
                            "SLAB_DENSITY_FRAME case={} frame={} completed={} fence={} encode_submit_ms={:.6f} "
                            "fence_wait_ms={:.6f} blocks={} groups={} instances={} triangles={} draws={} upload_bytes={}",
                            names[scenario], frame, completed, submitted, encode, wait, work.m_visible_blocks,
                            work.m_visible_groups, instances, triangles, draws, work.m_upload_bytes));
                }

                PPR_TEST_ASSERT(completed == frame_count);
                auto *const instance_buffer = grid.slabInstancesForTest();
                auto *const staging_buffer = grid.terrainStagingForTest();

                _.log(
                    std::format(
                        "SLAB_DENSITY_TABLE {} {} {} {} {} {} {} {} {} {} {} {} "
                        "[{:.6f},{:.6f},{:.6f}] [{:.6f},{:.6f},{:.6f}] {} {} {} {} {}",
                        names[scenario], solid_cells, completed, expected_blocks, expected_groups, expected_instances,
                        expected_triangles, expected_groups == 0u ? 0u : 1u, raster_edge, raster_edge, sample_count,
                        u64(raster_edge) * raster_edge * sample_count, percentile(encode_ms, 50u),
                        percentile(encode_ms, 95u), percentile(encode_ms, 100u), percentile(wait_ms, 50u),
                        percentile(wait_ms, 95u), percentile(wait_ms, 100u), warmup_upload_bytes, measured_upload_bytes,
                        instance_buffer ? instance_buffer->getDesc().size : 0u, indirect_bytes,
                        staging_buffer ? staging_buffer->getDesc().size : 0u));

                triangle_totals[scenario] = expected_triangles;
                instance_totals[scenario] = expected_instances;
            }

            // Work is not monotone in occupancy alone: 50% straight stripes
            // cost less than 25% isolated rounded cells. Assert topology order.
            PPR_TEST_ASSERT(triangle_totals[0] < triangle_totals[2]);
            PPR_TEST_ASSERT(triangle_totals[2] < triangle_totals[3] and triangle_totals[3] < triangle_totals[1]);
            PPR_TEST_ASSERT(triangle_totals[4] == std::ranges::max(triangle_totals));
            PPR_TEST_ASSERT(instance_totals[4] == std::ranges::max(instance_totals));
            PPR_TEST_ASSERT(triangle_totals[5] == 0u and instance_totals[5] == 0u);
            PPR_TEST_ASSERT(not renderer->waitOnHost());
            PPR_TEST_ASSERT(not grid.shutdown());
        };

        // ------------------------------------------------------------------
        // terrain visibility and retained world publication
        // ------------------------------------------------------------------

        PPR_UNIT_TEST (grid_compute_visibility_matches_reference_and_draws) {
            const auto rhi = SharedGpu::rhiService();
            const auto shader = SharedGpu::shaderService();
            Renderer *const renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(rhi.isValid() and shader.isValid() and renderer != nullptr);
            rhi::IDevice &device = rhi->getDevice();
            GridPass grid;
            PPR_TEST_ASSERT(not grid.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                std::ignore = renderer->waitOnHost();
                std::ignore = grid.shutdown();
            };
            const auto target = makeRenderTarget_(device, 128u);
            PPR_TEST_ASSERT(target.has_value());
            const GridTileSubmission cached_tile{
                .m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 0u, .m_material_id = 1u};
            PPR_TEST_ASSERT(not grid.submitTiles(std::span{&cached_tile, 1u}));
            GridTilePayload stale_geometry{};
            stale_geometry.m_rect[0] = 2048.0f;
            stale_geometry.m_rect[1] = 2048.0f;
            stale_geometry.m_rect[2] = 2176.0f;
            stale_geometry.m_rect[3] = 2176.0f;
            stale_geometry.m_material = 1u;
            PPR_TEST_ASSERT(grid.requestUpload(GridUploadRequest{0u, std::span{&stale_geometry, 1u}}).has_value());
            const GridTileSubmission offscreen_cells{
                .m_dirty_mask = 1u, .m_tile_range = {2048, 2048, 2176, 2176}, .m_chunk_id = 528u};
            PPR_TEST_ASSERT(not grid.submitTiles(std::span{&offscreen_cells, 1u}));
            GridTilePayload cell_payload{};
            Array<u16> cell_materials;
            cell_materials.resize(GridPass::kCellsPerChunk, 1u);
            PPR_TEST_ASSERT(
                grid.requestUpload(
                        GridUploadRequest{528u, std::span{&cell_payload, 1u}, std::span<const u16>{cell_materials}})
                    .has_value());
            const std::array<GridTileSubmission, 3u> tiles{
                GridTileSubmission{.m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 0u, .m_material_id = 1u},
                GridTileSubmission{.m_tile_range = {128, 0, 256, 128}, .m_chunk_id = 1u, .m_material_id = 2u},
                GridTileSubmission{.m_tile_range = {2048, 2048, 2176, 2176}, .m_chunk_id = 528u, .m_material_id = 3u},
            };
            const auto prepare = [&](const PreRenderContext &context) { return grid.prepareGpuVisibility(context); };
            const auto draw = [&](const DrawContext &context) { return grid.renderGpuIndirect(context); };
            Array<GridTileSubmission> full_capacity;
            for (u32 chunk = 0u; chunk < GridPass::kGridTileCacheCapacity; ++chunk) {
                full_capacity.push_back(
                    GridTileSubmission{.m_tile_range = {0, 0, 128, 128}, .m_chunk_id = chunk, .m_material_id = 1u});
            }
            // Mixed visibility, edge touch, all outside, all visible, and empty.
            for (const u32 scenario: {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 0u}) {
                const float cell_size_m = scenario == 6u or scenario == 7u ? 1.0f / 3.0f : 1.0f;
                GridPass::GridStagedFrame metric_stage{};
                metric_stage.m_cell_size_m = cell_size_m;
                PPR_TEST_ASSERT(not grid.applyStagedFrame(metric_stage));
                CameraModel model{};
                model.m_camera_mode = ECameraProjection::orthographic;
                model.m_origin = float3{scenario == 2u ? 3500.0f : scenario == 6u ? 64.0f : 0.0f, 0.0f, 0.0f};
                model.m_ortho_scale = scenario == 3u ? 64.0f : scenario == 0u ? 2.0f : 1.0f;
                Camera camera;
                camera.updateModel(
                    TimeSpan{}, model, Viewport{PixelRect{int2{0, 0}, int2{128, 128}}, ViewportLayout{}});
                const auto snapshot = camera.getSnapshot();
                const std::span<const GridTileSubmission> submitted =
                    scenario == 4u   ? std::span<const GridTileSubmission>{}
                    : scenario == 5u ? std::span<const GridTileSubmission>{full_capacity}
                                     : std::span<const GridTileSubmission>{tiles};
                PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot));
                PPR_TEST_ASSERT(not grid.submitTiles(submitted));
                const auto reference = GridPass::planTiles(snapshot, submitted, cell_size_m);
                PPR_TEST_ASSERT(reference.has_value());
                for (;;) {
                    PPR_TEST_ASSERT(not renderer->retireCompletedFrames());

                    const auto prepared = grid.tryPrepareCellUploads(device, renderer->completedFenceValue());
                    PPR_TEST_ASSERT(prepared.has_value());

                    if (*prepared)
                        break;

                    PPR_TEST_ASSERT(not renderer->waitOnHost());
                }

                PPR_TEST_ASSERT(not renderer->renderToTexture(
                    targetRef_(target), {DrawSubmission{"GPU culled grid", draw}}, {}, PreRenderCallback{prepare}));
                grid.notifyFrameSubmitted(renderer->lastSubmittedFenceValue());
                PPR_TEST_ASSERT(not renderer->waitOnHost());
                const auto [args_buffer, ids_buffer] = grid.visibilityBuffersForTest();
                rhi::IndirectDrawArguments args{};
                PPR_TEST_ASSERT(not make_error_code(device.readBuffer(args_buffer, 0u, sizeof(args), &args)));
                PPR_TEST_ASSERT(args.vertexCountPerInstance == 6u);
                PPR_TEST_ASSERT(args.startVertexLocation == 0u and args.startInstanceLocation == 0u);
                PPR_TEST_ASSERT(args.instanceCount == reference->m_tiles.size());
                Array<u32> actual;
                actual.resize(args.instanceCount);
                if (not actual.empty()) {
                    PPR_TEST_ASSERT(not make_error_code(
                        device.readBuffer(ids_buffer, 0u, actual.size() * sizeof(u32), actual.data())));
                }
                Array<u32> expected;
                for (const auto &tile: reference->m_tiles) {
                    expected.push_back(tile.m_submission_index);
                }
                std::ranges::sort(actual);
                std::ranges::sort(expected);
                PPR_TEST_ASSERT(std::ranges::equal(actual, expected));
                if (scenario == 0u or scenario == 2u or scenario == 4u or scenario == 7u) {
                    const auto pixels = readback_(device, targetRef_(target), 128u);
                    PPR_TEST_ASSERT(pixels.has_value());
                    const auto centre = gateTexel_(*pixels, 32u, 96u);
                    _.log(
                        std::format(
                            "grid scenario={} visible={} centre={},{},{},{}", scenario, args.instanceCount, centre[0],
                            centre[1], centre[2], centre[3]));
                    if (scenario == 0u or scenario == 7u) {
                        PPR_TEST_ASSERT(centre[0] > 160u and centre[1] < 80u);
                        if (scenario == 7u) {
                            const auto outside = gateTexel_(*pixels, 96u, 96u);
                            PPR_TEST_ASSERT(outside[0] < 80u and outside[1] < 80u);
                        }
                        PPR_TEST_ASSERT(not renderer->renderToTexture(targetRef_(target), {DrawSubmission{grid}}));
                        grid.notifyFrameSubmitted(renderer->lastSubmittedFenceValue());
                        PPR_TEST_ASSERT(not renderer->waitOnHost());
                        const auto direct_pixels = readback_(device, targetRef_(target), 128u);
                        PPR_TEST_ASSERT(direct_pixels.has_value());
                        PPR_TEST_ASSERT(gateTexel_(*direct_pixels, 32u, 96u) == centre);
                    } else {
                        PPR_TEST_ASSERT(centre[0] < 80u and centre[1] < 80u);
                    }
                }
            }

            // Clean camera motion reuses the resident table after each safe
            // ring slot has received it once. Atlas work remains quiescent.
            const u64 table_builds = grid.residentTableBuildCount();
            const u64 atlas_writes = grid.atlasWriteCount();
            const u64 atlas_bytes = grid.atlasUploadedBytes();

            for (u32 frame = 0u; frame < 6u; ++frame) {
                CameraModel moving_model{};
                moving_model.m_camera_mode = ECameraProjection::orthographic;
                moving_model.m_origin = float3{static_cast<float>(frame), 0.0f, 0.0f};
                Camera moving_camera;
                moving_camera.updateModel(
                    TimeSpan{}, moving_model, Viewport{PixelRect{int2{0, 0}, int2{128, 128}}, ViewportLayout{}});
                PPR_TEST_ASSERT(not grid.update(TimeSpan{}, moving_camera.getSnapshot()));
                PPR_TEST_ASSERT(not grid.submitTiles(tiles));
                const u64 uploads = grid.residentTableUploadCount();
                const auto before_draw = grid.observations();

                PPR_TEST_ASSERT(not renderer->renderToTexture(
                    targetRef_(target), {DrawSubmission{"persistent grid", draw}}, {}, PreRenderCallback{prepare}));
                grid.notifyFrameSubmitted(renderer->lastSubmittedFenceValue());
                PPR_TEST_ASSERT(not renderer->waitOnHost());

                const auto after_draw = grid.observations();
                PPR_TEST_ASSERT(after_draw.m_draw_commands > before_draw.m_draw_commands);
                PPR_TEST_ASSERT(after_draw.m_dispatch_commands > before_draw.m_dispatch_commands);
                PPR_TEST_ASSERT(grid.residentTableBuildCount() == table_builds);
                if (frame >= 3u) {
                    PPR_TEST_ASSERT(grid.residentTableUploadCount() == uploads);
                }
            }

            PPR_TEST_ASSERT(grid.atlasWriteCount() == atlas_writes);
            PPR_TEST_ASSERT(grid.atlasUploadedBytes() == atlas_bytes);

            // A clean submission can change bounds even with a cached payload.
            auto moved_tiles = tiles;
            moved_tiles[0u].m_tile_range = {3072, 0, 3200, 128};
            PPR_TEST_ASSERT(not grid.submitTiles(moved_tiles));
            PPR_TEST_ASSERT(not renderer->renderToTexture(
                targetRef_(target), {DrawSubmission{"moved resident grid", draw}}, {}, PreRenderCallback{prepare}));
            grid.notifyFrameSubmitted(renderer->lastSubmittedFenceValue());
            PPR_TEST_ASSERT(not renderer->waitOnHost());
            PPR_TEST_ASSERT(grid.residentTableBuildCount() == table_builds + 1u);
            const auto moved_pixels = readback_(device, targetRef_(target), 128u);
            PPR_TEST_ASSERT(moved_pixels.has_value());
            const auto moved_texel = gateTexel_(*moved_pixels, 32u, 96u);
            PPR_TEST_ASSERT(moved_texel[0] < 80u and moved_texel[1] < 80u);

            // A bounded cohort preserves the previous GPU table until every
            // replacement is ready, including identical unacknowledged replays.
            CameraModel cohort_model{};
            cohort_model.m_camera_mode = ECameraProjection::orthographic;
            Camera cohort_camera;
            cohort_camera.updateModel(
                TimeSpan{}, cohort_model, Viewport{PixelRect{int2{0, 0}, int2{128, 128}}, ViewportLayout{}});
            PPR_TEST_ASSERT(not grid.update(TimeSpan{}, cohort_camera.getSnapshot()));
            const auto queue_cells = [&](const u32 chunk, const u16 material) {
                cell_materials.assign(GridPass::kCellsPerChunk, material);
                const auto uploaded = grid.requestUpload(
                    GridUploadRequest{chunk, std::span{&cell_payload, 1u}, std::span<const u16>{cell_materials}});
                PPR_TEST_ASSERT(uploaded and *uploaded == 1u);
                return uploaded;
            };
            auto cohort_tiles = tiles;
            for (auto &tile: cohort_tiles) {
                tile.m_dirty_mask = 1u;
            }
            PPR_TEST_ASSERT(not grid.submitTiles(std::span{cohort_tiles.data(), 2u}));
            for (u32 chunk = 0u; chunk < 2u; ++chunk) {
                PPR_TEST_ASSERT(queue_cells(chunk, 1u).has_value());
            }
            auto published = grid.tryPrepareCellUploads(device, renderer->completedFenceValue(), 2u);
            PPR_TEST_ASSERT(published and *published);
            PPR_TEST_ASSERT(not renderer->renderToTexture(
                targetRef_(target), {DrawSubmission{"old atlas cohort", draw}}, {}, PreRenderCallback{prepare}));
            grid.notifyFrameSubmitted(renderer->lastSubmittedFenceValue());
            PPR_TEST_ASSERT(not renderer->waitOnHost());
            const auto old_pixels = readback_(device, targetRef_(target), 128u);
            PPR_TEST_ASSERT(old_pixels.has_value());
            const auto old_texel = gateTexel_(*old_pixels, 32u, 96u);
            const u64 old_builds = grid.residentTableBuildCount();
            GridPass::GridStagedFrame replacement_stage{};
            replacement_stage.m_has_catalog = true;
            replacement_stage.m_cell_size_m = 1.0f / 3.0f;
            replacement_stage.m_tiles.assign(cohort_tiles.begin(), cohort_tiles.begin() + 2u);
            PPR_TEST_ASSERT(not grid.applyStagedFrame(replacement_stage));
            for (u32 chunk = 0u; chunk < 2u; ++chunk) {
                PPR_TEST_ASSERT(queue_cells(chunk, 2u).has_value());
            }
            const u64 bytes_before = grid.atlasUploadedBytes();
            published = grid.tryPrepareCellUploads(device, renderer->completedFenceValue(), 1u);
            PPR_TEST_ASSERT(published and not *published);
            PPR_TEST_ASSERT(grid.atlasUploadedBytes() == bytes_before + GridPass::kCellWordsPerChunk * sizeof(u32));
            PPR_TEST_ASSERT(not renderer->renderToTexture(
                targetRef_(target), {DrawSubmission{"deferred atlas cohort", draw}}, {}, PreRenderCallback{prepare}));
            grid.notifyFrameSubmitted(renderer->lastSubmittedFenceValue());
            PPR_TEST_ASSERT(not renderer->waitOnHost());
            const auto deferred_pixels = readback_(device, targetRef_(target), 128u);
            PPR_TEST_ASSERT(deferred_pixels.has_value());
            PPR_TEST_ASSERT(gateTexel_(*deferred_pixels, 32u, 96u) == old_texel);
            PPR_TEST_ASSERT(grid.residentTableBuildCount() == old_builds);
            for (u32 chunk = 0u; chunk < 2u; ++chunk) {
                PPR_TEST_ASSERT(queue_cells(chunk, 2u).has_value());
            }
            published = grid.tryPrepareCellUploads(device, renderer->completedFenceValue(), 1u);
            PPR_TEST_ASSERT(published and *published);
            PPR_TEST_ASSERT(
                grid.atlasUploadedBytes() == bytes_before + 2u * GridPass::kCellWordsPerChunk * sizeof(u32));
            PPR_TEST_ASSERT(not renderer->renderToTexture(
                targetRef_(target), {DrawSubmission{"published atlas cohort", draw}}, {}, PreRenderCallback{prepare}));
            grid.notifyFrameSubmitted(renderer->lastSubmittedFenceValue());
            PPR_TEST_ASSERT(not renderer->waitOnHost());
            const auto new_pixels = readback_(device, targetRef_(target), 128u);
            PPR_TEST_ASSERT(new_pixels.has_value());
            PPR_TEST_ASSERT(gateTexel_(*new_pixels, 32u, 96u) != old_texel);
            PPR_TEST_ASSERT(gateTexel_(*new_pixels, 96u, 96u)[0u] < 80u);

            // Hold a real reader of generation one while publishing generation
            // two. Only this thread can release the queue after the third defers.
            // This phase needs a fresh atlas generation history: the earlier
            // phases already consumed table slots, so a new pass lifetime is
            // part of the assertion, not a fixture reset.
            PPR_TEST_ASSERT(not grid.shutdown());
            PPR_TEST_ASSERT(not grid.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_TEST_ASSERT(not grid.update(TimeSpan{}, cohort_camera.getSnapshot()));
            Array<GridTileSubmission> atlas_tiles;
            for (u32 chunk = 0u; chunk < GridPass::kGridTileCacheCapacity; ++chunk) {
                const i32 x = static_cast<i32>(chunk % 32u) * 128;
                const i32 y = static_cast<i32>(chunk / 32u) * 128;
                atlas_tiles.push_back(
                    GridTileSubmission{
                        .m_dirty_mask = 1u, .m_tile_range = {x, y, x + 128, y + 128}, .m_chunk_id = chunk});
            }
            PPR_TEST_ASSERT(not grid.submitTiles(atlas_tiles));

            const auto queue_generation = [&](const u16 material) {
                for (u32 chunk = 0u; chunk < GridPass::kGridTileCacheCapacity; ++chunk) {
                    PPR_TEST_ASSERT(queue_cells(chunk, material).has_value());
                }
            };
            const auto prepare_generation = [&] {
                return grid.tryPrepareCellUploads(
                    device, renderer->completedFenceValue(), GridPass::kGridTileCacheCapacity);
            };

            queue_generation(1u);
            published = prepare_generation();
            PPR_TEST_ASSERT(published and *published);
            PPR_TEST_ASSERT(not renderer->renderToTexture(
                targetRef_(target), {DrawSubmission{"warm atlas", draw}}, {}, PreRenderCallback{prepare}));
            grid.notifyFrameSubmitted(renderer->lastSubmittedFenceValue());
            PPR_TEST_ASSERT(not renderer->waitOnHost());
            PPR_TEST_ASSERT(not renderer->retireCompletedFrames());

            const auto warm = readback_(device, targetRef_(target), 128u);
            PPR_TEST_ASSERT(warm.has_value());
            const auto warm_texel = gateTexel_(*warm, 32u, 96u);

            rhi::ComPtr<rhi::IFence> gate;
            auto *const queue = renderer->graphicsQueue();
            PPR_TEST_ASSERT(queue != nullptr);
            PPR_TEST_ASSERT(not closeQueueGate(device, *queue, gate));
            bool released = false;
            PPR_DEFER {
                if (not released) {
                    std::ignore = make_error_code(gate->setCurrentValue(1u));
                    std::ignore = renderer->waitOnHost();
                }
            };

            PPR_TEST_ASSERT(not renderer->renderToTexture(
                targetRef_(target), {DrawSubmission{"held atlas reader", draw}}, {}, PreRenderCallback{prepare}));
            const auto reader = renderer->lastSubmittedFenceValue();
            grid.notifyFrameSubmitted(reader);

            queue_generation(2u);
            published = prepare_generation();
            PPR_TEST_ASSERT(published and *published);

            queue_generation(3u);

            const auto full = grid.observations();
            for (u64 attempt = 1u; attempt <= 2u; ++attempt) {
                published = prepare_generation();
                PPR_TEST_ASSERT(published and not *published);

                const auto held = grid.observations();
                PPR_TEST_ASSERT(held.m_atlas_deferrals == full.m_atlas_deferrals + attempt);
                PPR_TEST_ASSERT(held.m_atlas_uploaded_bytes == full.m_atlas_uploaded_bytes);
                PPR_TEST_ASSERT(held.m_atlas_writes == full.m_atlas_writes);
                PPR_TEST_ASSERT(held.m_table_builds == full.m_table_builds);
            }

            PPR_TEST_ASSERT(not renderer->retireCompletedFrames());
            PPR_TEST_ASSERT(renderer->completedFenceValue() < reader);
            PPR_TEST_ASSERT(not make_error_code(gate->setCurrentValue(1u)));
            released = true;
            PPR_TEST_ASSERT(not renderer->waitForFenceValue(reader));
            PPR_TEST_ASSERT(not renderer->retireCompletedFrames());

            const auto held_pixels = readback_(device, targetRef_(target), 128u);
            PPR_TEST_ASSERT(held_pixels.has_value());
            PPR_TEST_ASSERT(gateTexel_(*held_pixels, 32u, 96u) == warm_texel);

            published = prepare_generation();
            PPR_TEST_ASSERT(published and *published);
            PPR_TEST_ASSERT(grid.atlasWriteCount() == full.m_atlas_writes + 1u);
            PPR_TEST_ASSERT(
                grid.atlasUploadedBytes() == full.m_atlas_uploaded_bytes + GridPass::kGridTileCacheCapacity *
                                                                               GridPass::kCellWordsPerChunk *
                                                                               sizeof(u32));

            // No render preparation between this full publication and a new
            // edit: retirement of table pins must not depend on frame admission.
            PPR_TEST_ASSERT(queue_cells(0u, 4u).has_value());
            published = grid.tryPrepareCellUploads(device, renderer->completedFenceValue(), 1u);
            PPR_TEST_ASSERT(published and *published);
            // Mixing explicit reference preparation with an async partial cohort
            // must clear the deferred state once the whole cohort is ready.
            PPR_TEST_ASSERT(queue_cells(0u, 5u).has_value());
            PPR_TEST_ASSERT(queue_cells(1u, 5u).has_value());
            published = grid.tryPrepareCellUploads(device, renderer->completedFenceValue(), 1u);
            PPR_TEST_ASSERT(published and not *published);
            for (;;) {
                PPR_TEST_ASSERT(not renderer->retireCompletedFrames());

                const auto prepared = grid.tryPrepareCellUploads(device, renderer->completedFenceValue());
                PPR_TEST_ASSERT(prepared.has_value());

                if (*prepared)
                    break;

                PPR_TEST_ASSERT(not renderer->waitOnHost());
            }

            PPR_TEST_ASSERT(queue_cells(2u, 6u).has_value());
            published = grid.tryPrepareCellUploads(device, renderer->completedFenceValue(), 1u);
            PPR_TEST_ASSERT(published and *published);
            PPR_TEST_ASSERT(not renderer->renderToTexture(
                targetRef_(target), {DrawSubmission{"mixed atlas preparation", draw}}, {}, PreRenderCallback{prepare}));
            grid.notifyFrameSubmitted(renderer->lastSubmittedFenceValue());
            PPR_TEST_ASSERT(not renderer->waitOnHost());

            // A new legacy pass lifetime must not inherit the prepared metric.
            GridPass::GridStagedFrame metric_stage{};
            metric_stage.m_cell_size_m = 1.0f / 3.0f;
            PPR_TEST_ASSERT(not grid.applyStagedFrame(metric_stage));
            PPR_TEST_ASSERT(not grid.shutdown());
            PPR_TEST_ASSERT(not grid.initialize(*rhi, *shader, std::filesystem::current_path()));
            CameraModel legacy_model{};
            legacy_model.m_camera_mode = ECameraProjection::orthographic;
            Camera legacy_camera;
            legacy_camera.updateModel(
                TimeSpan{}, legacy_model, Viewport{PixelRect{int2{0, 0}, int2{128, 128}}, ViewportLayout{}});
            PPR_TEST_ASSERT(not grid.update(TimeSpan{}, legacy_camera.getSnapshot()));
            PPR_TEST_ASSERT(not grid.submitTiles(std::span{tiles.data(), 1u}));
            PPR_TEST_ASSERT(not renderer->renderToTexture(targetRef_(target), {DrawSubmission{grid}}));
            grid.notifyFrameSubmitted(renderer->lastSubmittedFenceValue());
            PPR_TEST_ASSERT(not renderer->waitOnHost());
            const auto legacy_pixels = readback_(device, targetRef_(target), 128u);
            PPR_TEST_ASSERT(legacy_pixels.has_value());
            const auto legacy_texel = gateTexel_(*legacy_pixels, 96u, 96u);
            PPR_TEST_ASSERT(legacy_texel[0] > 160u and legacy_texel[1] < 80u);
        };

        PPR_UNIT_TEST (grid_source_palette_uses_filtered_texture_mean) {
            const auto rhi = SharedGpu::rhiService();
            const auto shader = SharedGpu::shaderService();
            PPR_TEST_ASSERT(rhi.isValid() and shader.isValid());
            rhi::IDevice &device = rhi->getDevice();
            GridPass grid;
            PPR_TEST_ASSERT(not grid.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not grid.shutdown());
            };

            // Constant linear 0.5 albedo: the production filtered mean, not the
            // explicit gridSourceMaterial() parameter, must feed the palette.
            std::array<std::byte, 4u> pixels{};
            pixels[0u] = std::byte{128u};
            pixels[1u] = std::byte{128u};
            pixels[2u] = std::byte{128u};
            pixels[3u] = std::byte{255u};
            image::ImageAsset image{};
            image.m_width = 1u;
            image.m_height = 1u;
            image.m_mip_count = 1u;
            image.m_format = image::ENativeImageFormat::rgba8_linear;
            image.m_storage = mem::SharedBuffer::clone(mem::SharedBufferView{pixels.data(), pixels.size()});
            image.m_subresources.push_back(
                image::ImageSubresource{.m_view = image.m_storage, .m_row_pitch = 4u, .m_slice_pitch = pixels.size()});

            GridPass::GridStagedFrame stage{};
            stage.m_world_edge = 1024u;
            stage.m_cell_size_m = 1.0f;
            stage.m_has_catalog = true;
            stage.m_boundary_material_id = 1u;
            stage.m_reference_thickness_m = 1.0f;
            stage.m_terrain_images.push_back(std::move(image));
            using Format = image::ENativeImageFormat;
            for (const auto &[dxgi, format, opaque]:
                {std::tuple{99u, Format::bc7_srgb, false}, std::tuple{98u, Format::bc7_linear, false},
                    std::tuple{98u, Format::bc7_linear, true}}) {
                const auto bytes = makeDdsFixtureWithBc7Tail(dxgi, opaque);
                const auto info = image::inspectEmbeddedChain(bytes, format, {});
                PPR_TEST_ASSERT(info.has_value());
                auto chain = image::decodeEmbeddedChain(bytes, *info, *context::background());
                PPR_TEST_ASSERT(chain.has_value());
                stage.m_terrain_images.push_back(std::move(*chain));
            }

            GridTerrainVisual visual{};
            visual.m_material_id = 7u;
            visual.m_color_rgba = 0xffffffffu;
            visual.m_texture_index = 0u;
            visual.m_texture_period_m = 1.0f;
            visual.m_metallic = 0.0f;
            visual.m_roughness = 0.5f;
            visual.m_opacity = 1.0f;
            visual.m_ior = 1.0f;
            stage.m_terrain_visuals.push_back(visual);

            visual.m_material_id = 8u;
            visual.m_texture_index = 1u;
            visual.m_surface_texture_index = 2u;
            stage.m_terrain_visuals.push_back(visual);

            visual.m_material_id = 9u;
            visual.m_surface_texture_index = 3u;
            stage.m_terrain_visuals.push_back(visual);

            stage.m_tiles.push_back(
                GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 0u});
            GridPass::GridStagedUpload upload{};
            upload.m_cell_materials.assign(GridPass::kCellsPerChunk, 7u);
            upload.m_cell_words.assign(GridPass::kCellsPerChunk, *lighting::packCell(7u, 300.0));
            stage.m_uploads.push_back(std::move(upload));
            PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));

            for (std::size_t index = 0u; index < stage.m_terrain_images.size(); ++index) {
                const auto prepared = grid.tryPrepareCellUploads(device, kFenceValueNone);
                PPR_TEST_ASSERT(prepared and *prepared == (index + 1u == stage.m_terrain_images.size()));
            }

            const auto inputs = grid.lightingInputs();
            PPR_TEST_ASSERT(inputs.has_value());
            PPR_TEST_ASSERT(inputs->m_material_count == GridPass::kGridMaterialPaletteCapacity);

            lighting::SourceMaterial source{};
            PPR_TEST_ASSERT(not make_error_code(device.readBuffer(
                inputs->m_source_materials, 7u * sizeof(lighting::SourceMaterial), sizeof(lighting::SourceMaterial),
                &source)));
            const float3 diffuse = lighting::unpackRGB9E5(source.m_diffuse);
            const float expected = 128.0f / 255.0f;
            PPR_TEST_ASSERT(std::abs(diffuse.x - expected) <= 0.002f);
            PPR_TEST_ASSERT(std::abs(diffuse.y - expected) <= 0.002f);
            PPR_TEST_ASSERT(std::abs(diffuse.z - expected) <= 0.002f);
            PPR_TEST_ASSERT(source.m_diffuse != *lighting::packRGB9E5(float3{1.0f, 1.0f, 1.0f}));

            std::array<GridTerrainVisual, 2u> palette{};
            PPR_TEST_ASSERT(grid.terrainPaletteForTest() != nullptr);
            PPR_TEST_ASSERT(not make_error_code(device.readBuffer(
                grid.terrainPaletteForTest(), 8u * sizeof(GridTerrainVisual), sizeof(palette), palette.data())));
            for (const auto &row: palette) {
                PPR_TEST_ASSERT(std::abs(row.m_roughness_reference - 128.0f / 255.0f) < 1.0e-6f);
                PPR_TEST_ASSERT(std::abs(row.m_filtered_mean_rgb[0u] - 0.051269458f) < 1.0e-6f);
                PPR_TEST_ASSERT(std::abs(row.m_filtered_mean_rgb[1u] - 0.215860500f) < 1.0e-6f);
                PPR_TEST_ASSERT(std::abs(row.m_filtered_mean_rgb[2u] - 0.527115125f) < 1.0e-6f);
            }

            std::array<lighting::SourceMaterial, 2u> cooked_sources{};
            PPR_TEST_ASSERT(not make_error_code(device.readBuffer(
                inputs->m_source_materials, 8u * sizeof(lighting::SourceMaterial), sizeof(cooked_sources),
                cooked_sources.data())));
            PPR_TEST_ASSERT(cooked_sources[0u].m_diffuse == cooked_sources[1u].m_diffuse);
            PPR_TEST_ASSERT(cooked_sources[0u].m_emission == cooked_sources[1u].m_emission);
        };

        PPR_UNIT_TEST (grid_candidate_world_retains_active_until_matching_activation) {
            const auto rhi = SharedGpu::rhiService();
            const auto shader = SharedGpu::shaderService();
            Renderer *const renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(rhi.isValid() and shader.isValid() and renderer != nullptr);
            rhi::IDevice &device = rhi->getDevice();
            GridPass grid;
            PPR_TEST_ASSERT(not grid.initialize(*rhi, *shader, std::filesystem::current_path()));
            PPR_DEFER {
                std::ignore = renderer->waitOnHost();
                std::ignore = grid.shutdown();
            };
            const auto target = makeRenderTarget_(device, 128u);
            PPR_TEST_ASSERT(target.has_value());
            CameraModel model{};
            model.m_camera_mode = ECameraProjection::orthographic;
            model.m_origin = float3{0.0f, 0.0f, 0.0f};
            model.m_ortho_scale = 1.0f;
            Camera camera;
            camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{int2{0, 0}, int2{128, 128}}, ViewportLayout{}});
            PPR_TEST_ASSERT(not grid.update(TimeSpan{}, camera.getSnapshot()));
            const auto prepare = [&](const PreRenderContext &context) { return grid.prepareGpuVisibility(context); };
            const auto draw = [&](const DrawContext &context) { return grid.renderGpuIndirect(context); };
            const auto render = [&] {
                PPR_TEST_ASSERT(not renderer->renderToTexture(
                    targetRef_(target), {DrawSubmission{"candidate world", draw}}, {}, PreRenderCallback{prepare}));
                grid.notifyFrameSubmitted(renderer->lastSubmittedFenceValue());
                PPR_TEST_ASSERT(not renderer->waitOnHost());

                // Queue idleness precedes the cached completion observation used by retirement.
                PPR_TEST_ASSERT(not renderer->retireCompletedFrames());
                PPR_TEST_ASSERT(renderer->completedFenceValue() >= renderer->lastSubmittedFenceValue());

                const auto pixels = readback_(device, targetRef_(target), 128u);
                PPR_TEST_ASSERT(pixels.has_value());
                return gateTexel_(*pixels, 64u, 64u);
            };
            GridPass::GridStagedFrame active{};
            active.m_world_edge = 1024u;
            active.m_tiles.push_back(
                GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 0u});
            GridPass::GridStagedUpload upload{};
            upload.m_cell_materials.resize(GridPass::kCellsPerChunk, 1u);
            upload.m_cell_words.assign(GridPass::kCellsPerChunk, *lighting::packCell(1u, 300.0));
            active.m_uploads.push_back(std::move(upload));
            PPR_TEST_ASSERT(not grid.applyStagedFrame(active));
            auto prepared = grid.tryPrepareCellUploads(device, renderer->completedFenceValue());
            PPR_TEST_ASSERT(prepared and *prepared);
            const auto before = render();
            PPR_TEST_ASSERT(before[0] > 160u and before[1] < 80u);

            // Full-domain terrain words are device-local and published by a
            // queue-ordered copy from the fenced staging ring.
            const auto inputs = grid.lightingInputs();
            PPR_TEST_ASSERT(inputs.has_value());
            PPR_TEST_ASSERT(
                inputs->m_terrain and
                inputs->m_terrain->getDesc().memoryType == rhi::MemoryType::DeviceLocal and
                inputs->m_terrain->getDesc().size == 1024ull * 1024ull * sizeof(u32));
            Array<u32> terrain_words(GridPass::kCellsPerChunk);
            PPR_TEST_ASSERT(not make_error_code(
                device.readBuffer(inputs->m_terrain, 0u, terrain_words.size() * sizeof(u32), terrain_words.data())));
            PPR_TEST_ASSERT(terrain_words[0u] == *lighting::packCell(1u, 300.0));

            PPR_TEST_ASSERT(render() == before);
            PPR_TEST_ASSERT(render() == before);
            PPR_TEST_ASSERT(grid.observations().m_retained_atlases == 1u);

            // A temperature-only replacement reaches the device buffer after
            // the previous reader fence and the new queue-ordered copy.
            auto warmed = active;
            warmed.m_uploads[0u].m_cell_words[0u] = *lighting::packCell(1u, 900.0);
            PPR_TEST_ASSERT(not grid.applyStagedFrame(warmed));
            prepared = grid.tryPrepareCellUploads(device, renderer->completedFenceValue());
            PPR_TEST_ASSERT(prepared and *prepared);
            PPR_TEST_ASSERT(not renderer->retireCompletedFrames());
            PPR_TEST_ASSERT(render() == before);
            PPR_TEST_ASSERT(not make_error_code(
                device.readBuffer(inputs->m_terrain, 0u, terrain_words.size() * sizeof(u32), terrain_words.data())));
            PPR_TEST_ASSERT(terrain_words[0u] == *lighting::packCell(1u, 900.0));

            auto candidate = active;
            candidate.m_content_fingerprint = 77u;
            std::ranges::fill(candidate.m_uploads[0].m_cell_materials, u16{2u});
            candidate.m_tiles.push_back(
                GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = {128, 0, 256, 128}, .m_chunk_id = 1u});
            auto second = candidate.m_uploads[0];
            second.m_chunk_id = 1u;
            candidate.m_uploads.push_back(std::move(second));
            PPR_TEST_ASSERT(not grid.stageWorldCandidate(10u, 20u, candidate));
            PPR_TEST_ASSERT(grid.stageWorldCandidate(11u, 21u, candidate) == std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(grid.activateWorldCandidate(10u, 20u, 77u) == std::errc::operation_not_permitted);
            prepared = grid.advanceWorldCandidate(device, renderer->completedFenceValue(), 1u);
            PPR_TEST_ASSERT(prepared and not *prepared);
            PPR_TEST_ASSERT(grid.observations().m_retained_atlases == 2u);
            PPR_TEST_ASSERT(render() == before);
            prepared = grid.advanceWorldCandidate(device, renderer->completedFenceValue(), 1u);
            PPR_TEST_ASSERT(prepared and *prepared);
            PPR_TEST_ASSERT(render() == before);
            PPR_TEST_ASSERT(grid.activateWorldCandidate(9u, 20u, 77u) == std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(grid.activateWorldCandidate(10u, 21u, 77u) == std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(grid.activateWorldCandidate(10u, 20u, 78u) == std::errc::operation_not_permitted);
            grid.cancelWorldCandidate(9u);
            PPR_TEST_ASSERT(not grid.activateWorldCandidate(10u, 20u, 77u));
            PPR_TEST_ASSERT(grid.stageWorldCandidate(11u, 21u, candidate) == std::errc::device_or_resource_busy);
            const auto after = render();
            PPR_TEST_ASSERT(after[1] > 160u and after[0] < 80u);
            PPR_TEST_ASSERT(grid.observations().m_retained_atlases == 1u);

            // Completed old readers permit another candidate. A stale cancel
            // cannot discard it; a matching cancel preserves the active world.
            PPR_TEST_ASSERT(not grid.stageWorldCandidate(11u, 21u, candidate));
            PPR_TEST_ASSERT(grid.worldCandidateMatches(11u, 21u, 77u));
            PPR_TEST_ASSERT(not grid.worldCandidateMatches(10u, 20u, 77u));
            grid.cancelWorldCandidate(10u);
            PPR_TEST_ASSERT(grid.worldCandidateMatches(11u, 21u, 77u));
            prepared = grid.advanceWorldCandidate(device, renderer->completedFenceValue(), 1u);
            PPR_TEST_ASSERT(prepared and not *prepared);
            PPR_TEST_ASSERT(grid.observations().m_retained_atlases == 2u);
            grid.cancelWorldCandidate(11u);
            PPR_TEST_ASSERT(grid.observations().m_retained_atlases == 2u);
            PPR_TEST_ASSERT(grid.stageWorldCandidate(12u, 22u, candidate) == std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(render() == after);
            const auto absent = grid.advanceWorldCandidate(device, renderer->completedFenceValue());
            PPR_TEST_ASSERT(not absent and absent.error() == std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(grid.observations().m_retained_atlases == 1u);
            auto invalid = candidate;
            invalid.m_cell_size_m = 2.0f;
            PPR_TEST_ASSERT(grid.stageWorldCandidate(12u, 22u, invalid) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(render() == after);

            for (const bool device_loss: {false, true}) {
                PPR_TEST_ASSERT(not (device_loss ? grid.notifyDeviceLost() : grid.shutdown()));
                PPR_TEST_ASSERT(not grid.initialize(*rhi, *shader, std::filesystem::current_path()));
                PPR_TEST_ASSERT(not grid.stageWorldCandidate(12u, 22u, candidate));
                prepared = grid.advanceWorldCandidate(device, renderer->completedFenceValue(), 2u);
                PPR_TEST_ASSERT(prepared and *prepared);
                PPR_TEST_ASSERT(not grid.activateWorldCandidate(12u, 22u, 77u));
                // A fresh fence epoch starts at zero. The restored active
                // bundle has not drawn and must carry no old reader fence.
                const auto no_candidate = grid.advanceWorldCandidate(device, kFenceValueNone);
                PPR_TEST_ASSERT(not no_candidate and no_candidate.error() == std::errc::operation_not_permitted);
                PPR_TEST_ASSERT(not grid.stageWorldCandidate(13u, 23u, candidate));
                grid.cancelWorldCandidate(13u);
                PPR_TEST_ASSERT(render() == after);
            }

            // A cancelled, never-uploaded candidate still owns large CPU blocks.
            // Retirement must yield between bounded batches and keep the old draw live.
            GridPass::GridStagedFrame header{};
            header.m_content_fingerprint = 77u;
            header.m_diagnostic_mode = EGridDiagnosticMode::biome;
            header.m_diagnostic_revision = 14u;
            header.m_diagnostic_palette.push_back({.m_color_rgba = 0xffffffffu});
            for (u32 chunk = 0u; chunk < 32u; ++chunk) {
                const i32 x = static_cast<i32>(chunk * 128u);
                header.m_tiles.push_back(
                    GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = {x, 0, x + 128, 128}, .m_chunk_id = chunk});
            }
            PPR_TEST_ASSERT(not grid.stageWorldCandidate(14u, 24u, header, false));
            for (u32 first = 0u; first < 32u; first += 8u) {
                Array<GridPass::GridStagedUpload> batch;
                for (u32 chunk = first; chunk < first + 8u; ++chunk) {
                    GridPass::GridStagedUpload row{};
                    row.m_chunk_id = chunk;
                    row.m_cell_materials.resize(GridPass::kCellsPerChunk, 1u);
                    row.m_diagnostic_indices.resize(GridPass::kCellsPerChunk, 0u);
                    batch.push_back(std::move(row));
                }
                PPR_TEST_ASSERT(not grid.appendWorldCandidate(14u, 24u, batch, first == 24u));
            }
            grid.cancelWorldCandidate(14u);
            const auto retirement_before = grid.observations();
            PPR_TEST_ASSERT(not grid.worldCandidateAdmissionReady(renderer->completedFenceValue()));
            const auto first_step = grid.observations();
            PPR_TEST_ASSERT(first_step.m_retirement_steps == retirement_before.m_retirement_steps + 1u);
            PPR_TEST_ASSERT(first_step.m_retired_chunk_blocks == retirement_before.m_retired_chunk_blocks + 8u);
            PPR_TEST_ASSERT(grid.stageWorldCandidate(15u, 25u, candidate) == std::errc::device_or_resource_busy);
            bool retired = false;
            for (u32 frame = 0u; frame < 32u and not retired; ++frame) {
                PPR_TEST_ASSERT(render() == after);
                retired = grid.worldCandidateAdmissionReady(renderer->completedFenceValue());
                const auto observed = grid.observations();
                PPR_TEST_ASSERT(
                    observed.m_retired_chunk_blocks - retirement_before.m_retired_chunk_blocks <=
                    8u * (observed.m_retirement_steps - retirement_before.m_retirement_steps));
            }
            PPR_TEST_ASSERT(retired);
            PPR_TEST_ASSERT(
                grid.observations().m_retired_chunk_blocks == retirement_before.m_retired_chunk_blocks + 64u);
        };

        PPR_UNIT_TEST (gpu_timestamps_follow_completed_submissions_and_reject_abandoned_encoders) {
            Renderer *const renderer = SharedGpu::renderer();
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(renderer != nullptr and rhi.isValid());
            const auto target = makeRenderTarget_(rhi->getDevice(), 128u);
            PPR_TEST_ASSERT(target.has_value());
            PPR_DEFER {
                std::ignore = renderer->waitOnHost();
            };
            FenceCompletionValue previous{};
            for (u32 frame = 0u; frame < 4u; ++frame) {
                PPR_TEST_ASSERT(not renderer->renderToTexture(targetRef_(target), {}));
                const auto submitted = renderer->lastSubmittedFenceValue();
                PPR_TEST_ASSERT(not renderer->waitOnHost());
                PPR_TEST_ASSERT(not renderer->retireCompletedFrames());
                const auto timing = renderer->lastGpuFrameTiming();
                PPR_TEST_ASSERT(timing and timing->m_submission == submitted and timing->m_submission > previous);
                PPR_TEST_ASSERT(std::isfinite(timing->m_milliseconds) and timing->m_milliseconds >= 0.0f);
                PPR_TEST_ASSERT(not timing->m_surface_frame);
                PPR_TEST_ASSERT(not timing->m_surface_fence);
                PPR_TEST_ASSERT(not renderer->lastSurfaceGpuFrameTiming());
                previous = submitted;
                const auto reject = [](const DrawContext &) {
                    return std::make_error_code(std::errc::invalid_argument);
                };
                PPR_TEST_ASSERT(
                    renderer->renderToTexture(
                        targetRef_(target), {DrawSubmission{"abandoned timestamp encoder", reject}}) ==
                    std::errc::invalid_argument);
                PPR_TEST_ASSERT(renderer->lastGpuFrameTiming()->m_submission == submitted);
            }
        };

        PPR_UNIT_TEST (pre_render_preparation_orders_and_rejects_submission) {
            const auto rhi = SharedGpu::rhiService();
            PPR_TEST_ASSERT(rhi.isValid());
            Renderer *const renderer = SharedGpu::renderer();
            PPR_TEST_ASSERT(renderer != nullptr);
            const auto target = makeRenderTarget_(rhi->getDevice(), 32u);
            PPR_TEST_ASSERT(target.has_value());

            u32 phase = 0u;
            const auto prepare = [&](const PreRenderContext &context) -> std::error_code {
                PPR_TEST_ASSERT(phase == 0u);
                PPR_TEST_ASSERT(std::addressof(context.m_device) == std::addressof(rhi->getDevice()));
                PPR_TEST_ASSERT(static_cast<bool>(context.m_wait_for_fence));
                context.m_encoder.globalBarrier();
                phase = 1u;
                return {};
            };
            const auto draw = [&](const DrawContext &) -> std::error_code {
                PPR_TEST_ASSERT(phase == 1u);
                phase = 2u;
                return {};
            };
            PPR_TEST_ASSERT(not renderer->renderToTexture(
                targetRef_(target), {DrawSubmission{"prepared draw", draw}}, {}, PreRenderCallback{prepare}));
            PPR_TEST_ASSERT(phase == 2u);
            PPR_TEST_ASSERT(not renderer->waitOnHost());
            const FenceCompletionValue accepted = renderer->lastSubmittedFenceValue();

            const auto reject = [&](const PreRenderContext &) -> std::error_code {
                phase = 3u;
                return std::make_error_code(std::errc::invalid_argument);
            };
            PPR_TEST_ASSERT(
                renderer->renderToTexture(
                    targetRef_(target), {DrawSubmission{"unreachable draw", draw}}, {}, PreRenderCallback{reject}) ==
                std::make_error_code(std::errc::invalid_argument));
            PPR_TEST_ASSERT(phase == 3u);
            PPR_TEST_ASSERT(renderer->lastSubmittedFenceValue() == accepted);
            PPR_TEST_ASSERT(renderer->lastSubmitSettlement() == FrameSettlement::kRejected);

            phase = 0u;
            PPR_TEST_ASSERT(not renderer->renderToTexture(
                targetRef_(target), {DrawSubmission{"retry prepared draw", draw}}, {}, PreRenderCallback{prepare}));
            PPR_TEST_ASSERT(phase == 2u);
            PPR_TEST_ASSERT(not renderer->waitOnHost());
        };

        // Drive the editor as a client: stage the box each tick, verify replay
        // and capture, then release on the inline cache owner before teardown.
        PPR_UNIT_TEST (editor_scene_flow) {
            constexpr u32 particle_material = 1u;
            constexpr auto frame_delta = std::chrono::milliseconds{16};
            GateEditorApp test_app{"AssetEditorFlow", std::span<const char *const>{}};
            PPR_TEST_ASSERT(not test_app.enableSurfaceReadbackAtStartup());
            PPR_TEST_ASSERT(not test_app.boot());
            PPR_TEST_ASSERT(test_app.enableSurfaceReadbackAtStartup() == std::errc::operation_not_permitted);
            PPR_DEFER {
                // Best-effort: never throw during unwind (an assert here
                // while unwinding from a body failure terminates the process
                // and hides both messages). Happy path asserts below.
                std::ignore = test_app.teardown();
            };

            {
                // An even framebuffer with a non-64-multiple width exercises
                // real row padding without violating the exact 2x picture rule.
                const auto windows = test_app.getServices().get<IWindowService>();
                PPR_TEST_ASSERT(windows.isValid());
                const auto &window = windows->getMainWindow();
                PPR_TEST_ASSERT(window.isValid());
                // WindowModel/GLFW impose no minimum-size or aspect constraint.
                // Applying this legal native request is asynchronous under a WM.
                const int2 requested{104, 104};
                auto geometry = windows->configureDisplayWindow(
                    *window, nullptr, window->m_window_position, requested, std::nullopt);
                PPR_TEST_ASSERT(geometry.has_value());
                const auto initial = *geometry;

                const auto suitable = [&] {
                    return geometry->m_framebuffer_size.x > 40 and
                           geometry->m_framebuffer_size.y > 40 and
                           geometry->m_framebuffer_size.x % 2 == 0 and
                           geometry->m_framebuffer_size.y % 2 == 0 and
                           geometry->m_framebuffer_size.x % 64 != 0 and
                           geometry->m_framebuffer_size.x == window->m_framebuffer_size.x and
                           geometry->m_framebuffer_size.y == window->m_framebuffer_size.y;
                };

                u32 waits{};
                while (not suitable() and waits < 256u) {
                    PPR_TEST_ASSERT(not windows->waitEventsTimeout(std::chrono::milliseconds{10}));
                    geometry = windows->displayWindowGeometry(*window);
                    PPR_TEST_ASSERT(geometry.has_value());
                    ++waits;
                }

                const opaque::KeyValue observed[]{
                    {"requested_width", requested.x}, {"requested_height", requested.y},
                    {"initial_width", initial.m_size.x}, {"initial_height", initial.m_size.y},
                    {"initial_framebuffer_width", initial.m_framebuffer_size.x},
                    {"initial_framebuffer_height", initial.m_framebuffer_size.y}, {"final_width", geometry->m_size.x},
                    {"final_height", geometry->m_size.y}, {"final_framebuffer_width", geometry->m_framebuffer_size.x},
                    {"final_framebuffer_height", geometry->m_framebuffer_size.y}, {"native_waits", waits}};
                if (not suitable()) {
                    PPR_LOG(
                        GridMaterialGate, error, "Editor readback fixture native geometry did not settle",
                        (opaque::Dict{observed, std::size(observed)}));
                } else {
                    PPR_LOG(
                        GridMaterialGate, info, "Editor readback fixture native geometry settled",
                        (opaque::Dict{observed, std::size(observed)}));
                }

                PPR_TEST_ASSERT(suitable());
                PPR_TEST_ASSERT(geometry->m_framebuffer_size.x > 40 and geometry->m_framebuffer_size.y > 40);
                PPR_TEST_ASSERT(geometry->m_framebuffer_size.x % 2 == 0 and geometry->m_framebuffer_size.y % 2 == 0);
                PPR_TEST_ASSERT(geometry->m_framebuffer_size.x % 64 != 0);
            }

            const auto bounds_scene = mesh::importAndConvert(gateMeshDir(), "textured_box.gltf");
            PPR_TEST_ASSERT(bounds_scene.has_value());
            const auto uploaded = uploadBox_(test_app.getTrianglePass(), *bounds_scene);
            test_app.m_box = sceneStage_(*bounds_scene, uploaded);
            PPR_TEST_ASSERT(not test_app.tick(frame_delta));

            const auto rhi = test_app.getServices().get<IRhiService>();
            PPR_TEST_ASSERT(rhi.isValid());
            rhi::IDevice &device = rhi->getDevice();
            Expected<rhi::ComPtr<rhi::ITexture>> target = makeRenderTarget_(device, 256u);
            PPR_TEST_ASSERT(target.has_value());
            Renderer &renderer = test_app.getRenderer();

            const auto stage_capture_catalog = [&] {
                // Install the fixture catalog through the first owned frame,
                // before GPU preparation freezes its palette.
                GridTerrainVisual visual{};
                visual.m_material_id = particle_material;
                visual.m_color_rgba = 0xffffffffu;
                GridStagedFrame world{};
                world.m_terrain_visuals.push_back(visual);
                test_app.submitGridStage(std::move(world));
            };

            std::array<u32, 2u> capture_ui_point{};
            const auto draw_capture_frame = [&] {
                // Scope the UI service safe_ptr: teardown destroys the service,
                // so no observers may outlive the in-frame draw below.
                const auto ui = test_app.getServices().get<IUIService>();
                PPR_TEST_ASSERT(ui.isValid());
                ImGui::SetCurrentContext(static_cast<ImGuiContext *>(ui->getContext()));
                PPR_DEFER {
                    ImGui::SetCurrentContext(nullptr);
                };

                const auto scale = ImGui::GetIO().DisplayFramebufferScale;
                PPR_TEST_ASSERT(scale.x > 0.0f and scale.y > 0.0f);
                capture_ui_point = {static_cast<u32>(24.0f * scale.x), static_cast<u32>(24.0f * scale.y)};
                ImGui::GetForegroundDrawList()->AddRectFilled(ImVec2{8.0f, 8.0f}, ImVec2{40.0f, 40.0f}, 0xffff00ffu);

                PPR_TEST_ASSERT(not test_app.draw());
            };

            test_app.setPostProcessSettings(PostProcessSettings{}, 1u);
            PPR_TEST_ASSERT(test_app.rearmCapture() == std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(not test_app.requestFrameCapture());
            PPR_TEST_ASSERT(test_app.rearmCapture() == std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(test_app.requestFrameCapture() == std::errc::operation_not_permitted);

            // A real presented frame with UI is still not capture-eligible when
            // its client says the playable transition has not completed.
            test_app.setCaptureEligibility(false);
            stage_capture_catalog();
            draw_capture_frame();
            if (test_app.m_last_drop_reason == ERenderFrameDrop::client_capacity) {
                PPR_TEST_ASSERT(test_app.m_last_dropped and not test_app.m_last_grid_staging_applied);
                PPR_TEST_ASSERT(test_app.m_last_submission == kFenceValueNone);

                // The first detached draw reports the required capacity.
                // The next control pass provisions it; restage the unconsumed catalog.
                PPR_TEST_ASSERT(not test_app.tick(frame_delta));
                stage_capture_catalog();
                draw_capture_frame();
            }

            PPR_TEST_ASSERT(test_app.m_last_presented and not test_app.m_capture);
            PPR_TEST_ASSERT(test_app.m_capture_attempts == 0u and not test_app.m_capture_error);
            PPR_TEST_ASSERT(test_app.m_last_grid_staging_applied);

            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not renderer.retireCompletedFrames());

            // Only a consumed editor draw replays the staged instances. Reframe
            // that same geometry from the lit side for the calibrated box gate.
            const float3 box_center = bounds_scene->m_meshes.front().m_bounds.center();
            const float3 box_size = bounds_scene->m_meshes.front().m_bounds.size();
            const float box_max = std::max({box_size.x, box_size.y, box_size.z});
            const float3 box_eye{
                box_center.x + 0.25f * box_max, box_center.y + 0.2f * box_max, box_center.z + 2.2f * box_max};
            PPR_TEST_ASSERT(not test_app.getTrianglePass().update(
                TimeSpan{}, gateCamera_(box_eye, box_center, float2{256.0f, 256.0f})));

            PPR_TEST_ASSERT(not renderer.renderToTexture(
                targetRef_(target), {DrawSubmission{test_app.getTrianglePass()}}, ColorAttachmentOps{}));
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not renderer.retireCompletedFrames());

            const Expected<GatePixels> pixels = readback_(device, targetRef_(target), 256u);
            PPR_TEST_ASSERT(pixels.has_value());
            checkTexturedBox_(*pixels);

            PPR_TEST_ASSERT(not test_app.tick(frame_delta));
            GridStagedFrame eligible_frame{};
            eligible_frame.m_retain_content = true;
            test_app.submitGridStage(std::move(eligible_frame));
            test_app.setCaptureEligibility(true);

            // Real accepted offscreen submissions occupy the existing Renderer
            // credits. The armed capture must survive this pre-acquire busy fate.
            PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
            {
                renderer.setTestHoldSweep(true);
                PPR_DEFER {
                    renderer.setTestHoldSweep(false);
                };

                for (u32 index = 0u; index < FrameCreditLedger::capacity(); ++index) {
                    PPR_TEST_ASSERT(not renderer.renderToTexture(targetRef_(target), {}));
                }

                PPR_TEST_ASSERT(renderer.outstandingFrameCount() == FrameCreditLedger::capacity());
                const auto before_busy = renderer.lastSubmittedFenceValue();
                draw_capture_frame();
                PPR_TEST_ASSERT(not test_app.m_last_presented and not test_app.m_capture);
                PPR_TEST_ASSERT(test_app.m_capture_attempts == 0u and not test_app.m_capture_error);
                PPR_TEST_ASSERT(test_app.m_last_drop_reason == ERenderFrameDrop::stage_capacity);
                PPR_TEST_ASSERT(renderer.lastSubmittedFenceValue() == before_busy);
            }

            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
            PPR_TEST_ASSERT(not test_app.tick(frame_delta));

            // CPU catalog staging succeeded before the busy surface rejection.
            // Retain that immutable cohort rather than submit an empty replacement.
            GridStagedFrame capture_retry{};
            capture_retry.m_retain_content = true;
            test_app.submitGridStage(std::move(capture_retry));

            draw_capture_frame();

            // This is the final presented surface after the resolved post output
            // and detached native UI, not an offscreen scene-only replacement.
            PPR_TEST_ASSERT(test_app.m_capture_attempts == 1u and not test_app.m_capture_error);
            PPR_TEST_ASSERT(test_app.m_capture and test_app.m_last_presented);
            const auto capture = test_app.m_capture;
            PPR_TEST_ASSERT(capture->m_submission == renderer.lastSubmittedFenceValue());
            PPR_TEST_ASSERT(renderer.completedFenceValue() >= capture->m_submission);
            PPR_TEST_ASSERT(capture->m_extent.x > 40 and capture->m_extent.y > 40);

            const u64 pixel_row_bytes = static_cast<u64>(capture->m_extent.x) * 4u;
            PPR_TEST_ASSERT(capture->m_row_pitch > pixel_row_bytes and capture->m_row_pitch % 256u == 0u);
            PPR_TEST_ASSERT(capture->m_bytes.size() >= capture->m_row_pitch * static_cast<u64>(capture->m_extent.y));

            for (u64 row = 0u; row < static_cast<u64>(capture->m_extent.y); ++row) {
                for (u64 column = pixel_row_bytes; column < capture->m_row_pitch; ++column) {
                    PPR_TEST_ASSERT(
                        capture->m_bytes[static_cast<std::size_t>(row * capture->m_row_pitch + column)] == std::byte{});
                }
            }

            for (u64 tail = capture->m_row_pitch * static_cast<u64>(capture->m_extent.y);
                tail < capture->m_bytes.size(); ++tail) {
                PPR_TEST_ASSERT(capture->m_bytes[static_cast<std::size_t>(tail)] == std::byte{});
            }

            const bool captured_bgra = capture->m_format == rhi::Format::BGRA8Unorm or
                                       capture->m_format == rhi::Format::BGRA8UnormSrgb;
            const auto capture_pixel = [&](const u32 x, const u32 y) {
                const auto offset = static_cast<std::size_t>(y * capture->m_row_pitch + x * 4u);
                return std::array<u8, 3u>{
                    std::to_integer<u8>(capture->m_bytes[offset + (captured_bgra ? 2u : 0u)]),
                    std::to_integer<u8>(capture->m_bytes[offset + 1u]),
                    std::to_integer<u8>(capture->m_bytes[offset + (captured_bgra ? 0u : 2u)])};
            };

            PPR_TEST_ASSERT(
                capture_ui_point[0] < static_cast<u32>(capture->m_extent.x) and
                capture_ui_point[1] < static_cast<u32>(capture->m_extent.y));
            const auto ui_pixel = capture_pixel(capture_ui_point[0], capture_ui_point[1]);
            PPR_TEST_ASSERT(ui_pixel[0] > 240u and ui_pixel[1] < 16u and ui_pixel[2] > 240u);
            PPR_TEST_ASSERT(
                capture_pixel(static_cast<u32>(capture->m_extent.x - 1), static_cast<u32>(capture->m_extent.y - 1)) !=
                ui_pixel);

            // Rearming is explicit and only follows this exact clean owned
            // result. A late prior ACK cannot consume the newer pending request.
            const auto first_capture_result = *test_app.m_last_capture_result;
            PPR_TEST_ASSERT(not test_app.rearmCapture());
            PPR_TEST_ASSERT(not test_app.requestFrameCapture());
            PPR_TEST_ASSERT(test_app.rearmCapture() == std::errc::operation_not_permitted);
            test_app.observePriorCapture(first_capture_result);

            PPR_TEST_ASSERT(not test_app.tick(frame_delta));
            GridStagedFrame second_capture_stage{};
            second_capture_stage.m_retain_content = true;
            test_app.submitGridStage(std::move(second_capture_stage));

            draw_capture_frame();

            PPR_TEST_ASSERT(test_app.m_capture_attempts == 2u and test_app.m_capture and not test_app.m_capture_error);
            PPR_TEST_ASSERT(
                test_app.m_last_capture_result->m_surface_capture_sequence >
                first_capture_result.m_surface_capture_sequence);
            PPR_TEST_ASSERT(test_app.m_capture->m_submission > capture->m_submission);
            const auto second_capture = test_app.m_capture;
            PPR_TEST_ASSERT(test_app.requestFrameCapture() == std::errc::operation_not_permitted);

            test_app.setPostProcessSettings(PostProcessSettings{}, 3u);

            std::optional<GridParticleGpuView> unconsumed_teardown_view{};

            {
                // A final joint publication can revoke the pass's cached E
                // before a terrain frame carries E+1. The frame then holds: it
                // presents the renderer's retained packed rows and never
                // acknowledges the revoked lease, so the workshop's final strong
                // lease is still what a later current frame installs.
                auto &grid = test_app.getGridPass();

                const auto live = std::make_shared<std::atomic<u64>>(1u);
                const auto viewAt = [&](const u64 epoch) {
                    std::array<float, 18u> hot{};
                    hot[0u] = hot[1u] = 3.0f;
                    hot[15u] = 1.0f;
                    std::array<float, 7u> cold{};
                    cold[0u] = 1.0f;
                    cold[1u] = std::numbers::pi_v<float> * 0.25f;
                    cold[2u] = static_cast<float>(particle_material);
                    cold[3u] = 1.0f;

                    const auto buffer = [&](const u64 bytes, const void *const data) {
                        rhi::BufferDesc desc{};
                        desc.size = bytes;
                        desc.elementSize = safe_narrowing(bytes);
                        desc.memoryType = rhi::MemoryType::DeviceLocal;
                        desc.usage = rhi::BufferUsage::ShaderResource;
                        desc.defaultState = rhi::ResourceState::ShaderResource;
                        rhi::ComPtr<rhi::IBuffer> result;
                        PPR_TEST_ASSERT(not make_error_code(device.createBuffer(desc, data, result.writeRef())));
                        return result;
                    };

                    GridParticleMetadataRow row{};
                    row.m_id_low = 1u;
                    row.m_source_row = 0u;
                    row.m_material_temperature = particle_material;
                    row.m_radius = 0.5f;
                    const auto metadata = prepareGridParticleMetadata(device, {&row, 1u}, 1u, 1.0, epoch);
                    PPR_TEST_ASSERT(metadata.has_value());

                    GridParticleGpuView view{};
                    view.m_numerical = buffer(sizeof(hot), hot.data());
                    view.m_readonly = buffer(sizeof(cold), cold.data());
                    view.m_metadata = *metadata;
                    view.m_live_epoch = live;
                    view.m_world = grid.activeWorldIdentity();
                    view.m_device_epoch = epoch;
                    view.m_publication = epoch;
                    return view;
                };

                const auto draw_retained = [&](const std::optional<GridParticleGpuView> &view) {
                    PPR_TEST_ASSERT(not renderer.waitOnHost());
                    PPR_TEST_ASSERT(not renderer.retireCompletedFrames());

                    PPR_TEST_ASSERT(not test_app.tick(frame_delta));
                    const auto ui = test_app.getServices().get<IUIService>();
                    PPR_TEST_ASSERT(ui.isValid());
                    ImGui::SetCurrentContext(static_cast<ImGuiContext *>(ui->getContext()));
                    PPR_DEFER {
                        ImGui::SetCurrentContext(nullptr);
                    };

                    bool show = true;
                    ImGui::ShowDemoWindow(&show);

                    GridStagedFrame retained{};
                    retained.m_retain_content = true;
                    retained.m_gpu_particles = view;
                    test_app.submitGridStage(std::move(retained));
                    PPR_TEST_ASSERT(not test_app.draw());
                    PPR_TEST_ASSERT(not test_app.m_last_render_error);
                };

                const auto previous = viewAt(1u);
                PPR_TEST_ASSERT(not grid.applyGpuParticleView(previous));
                draw_retained(previous);
                PPR_TEST_ASSERT(test_app.m_last_presented and not test_app.m_last_dropped);
                const auto accepted = renderer.lastSubmittedFenceValue();

                const auto final = viewAt(2u);
                live->store(2u, std::memory_order_release);
                PPR_TEST_ASSERT(not previous.current() and final.current());
                PPR_TEST_ASSERT(grid.gpuParticleFrameCurrent({}));

                // Publication hold (plan §3, Task 5): a superseded view is not a
                // reason to drop the frame. The frame presents the renderer's own
                // retained packed rows and still never acknowledges the revoked
                // lease - `activeParticlePresentation()` stays empty until the
                // current publication is installed.
                draw_retained(std::nullopt);
                PPR_TEST_ASSERT(test_app.m_last_presented and not test_app.m_last_dropped);
                PPR_TEST_ASSERT(not grid.activeParticlePresentation().has_value());
                const auto held_submission = renderer.lastSubmittedFenceValue();
                PPR_TEST_ASSERT(held_submission > accepted);

                draw_retained(previous);
                PPR_TEST_ASSERT(test_app.m_last_presented and not test_app.m_last_dropped);
                PPR_TEST_ASSERT(not grid.activeParticlePresentation().has_value());
                PPR_TEST_ASSERT(renderer.lastSubmittedFenceValue() > held_submission);

                draw_retained(final);
                PPR_TEST_ASSERT(test_app.m_last_presented and not test_app.m_last_dropped);
                PPR_TEST_ASSERT(test_app.m_last_submission > accepted and test_app.m_last_ui_version != 0u);
                const auto presented = grid.activeParticlePresentation();
                PPR_TEST_ASSERT(presented and presented->m_publication == 2u);
                PPR_TEST_ASSERT(not renderer.waitOnHost());

                // A fresh real lease is never installed in Grid or submitted.
                // Its only final strong owner will be the main-side stage.
                unconsumed_teardown_view = viewAt(4u);
                unconsumed_teardown_view->m_live_epoch = std::make_shared<std::atomic<u64>>(4u);
                PPR_TEST_ASSERT(unconsumed_teardown_view->current());
            }

            {
                const auto windows = test_app.getServices().get<IWindowService>();
                PPR_TEST_ASSERT(windows.isValid());
                const auto &window = windows->getMainWindow();
                PPR_TEST_ASSERT(window.isValid());
                const SurfaceGeneration initial = renderer.surfaceGenerationFor(window->m_handle);
                const auto before = renderer.appliedSurfaceSettingsFor(window->m_handle);
                PPR_TEST_ASSERT(initial != kSurfaceGenerationNone and before.m_available);

                // Real-backend vsync-only change, no window resize required.
                // A successful host present is not physical display delivery.
                const auto changed = renderer.reconfigureWindowSurface(
                    window->m_handle, initial, SurfaceSettings{.m_vsync = not before.m_vsync});
                PPR_TEST_ASSERT(changed.has_value());
                PPR_TEST_ASSERT(changed->m_extent.x == before.m_extent.x and changed->m_extent.y == before.m_extent.y);
                PPR_TEST_ASSERT(changed->m_vsync != before.m_vsync and changed->m_generation != initial);
                PPR_TEST_ASSERT(not renderer.renderAndPresent(*window, {SurfaceRenderPass{}}));
                const FenceCompletionValue accepted = renderer.lastSubmittedFenceValue();
                PPR_TEST_ASSERT(accepted != kFenceValueNone);

                PPR_TEST_ASSERT(not renderer.waitOnHost());
                PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
                const auto surface_timing = renderer.lastGpuFrameTiming();
                PPR_TEST_ASSERT(surface_timing and surface_timing->m_submission == accepted);
                PPR_TEST_ASSERT(surface_timing->m_surface_frame);
                const auto &probe = surface_timing->m_surface_fence;
                PPR_TEST_ASSERT(probe and probe->m_lower_ms >= 0.0f and probe->m_lower_ms <= probe->m_observed_ms);
                PPR_TEST_ASSERT(
                    renderer.lastSurfaceGpuFrameTiming() and
                    renderer.lastSurfaceGpuFrameTiming()->m_submission == accepted);

                // Resize and explicit control share one update path. A control
                // captured before the shape change cannot apply afterwards.
                const auto minimized = renderer.reconfigureWindowSurface(
                    window->m_handle, changed->m_generation,
                    SurfaceSettings{.m_vsync = changed->m_vsync, .m_extent = int2{zero_v}});
                PPR_TEST_ASSERT(minimized.has_value() and not minimized->m_available);
                const auto stale = renderer.reconfigureWindowSurface(window->m_handle, initial, SurfaceSettings{});
                PPR_TEST_ASSERT(
                    not stale and stale.error() == std::make_error_code(std::errc::resource_unavailable_try_again));
                PPR_TEST_ASSERT(renderer.lastSubmittedFenceValue() == accepted);
                PPR_TEST_ASSERT(not renderer.renderAndPresent(*window, {SurfaceRenderPass{}}));

                const SurfaceGeneration restored = renderer.surfaceGenerationFor(window->m_handle);
                PPR_TEST_ASSERT(restored != minimized->m_generation);
                PPR_TEST_ASSERT(not renderer.destroyWindowSurface(window->m_handle));
                const auto destroyed = renderer.reconfigureWindowSurface(window->m_handle, restored, SurfaceSettings{});
                PPR_TEST_ASSERT(not destroyed);
                // A stale packet cannot lazily resurrect the destroyed record.
                PPR_TEST_ASSERT(
                    renderer.renderAndPresent(
                        *window, {SurfaceRenderPass{}}, SurfaceIdentity{window->m_handle, restored}) ==
                    std::make_error_code(std::errc::resource_unavailable_try_again));
                PPR_TEST_ASSERT(not renderer.renderAndPresent(*window, {SurfaceRenderPass{}}));
                PPR_TEST_ASSERT(renderer.surfaceGenerationFor(window->m_handle) != restored);
                PPR_TEST_ASSERT(not renderer.reconfigureWindowSurface(window->m_handle, restored, SurfaceSettings{}));

                const SurfaceWindowSnapshot snapshot{
                    .m_handle = window->m_handle,
                    .m_native = window->m_native,
                    .m_display = window->m_display,
                    .m_framebuffer_size = window->m_framebuffer_size,
                    .m_title = window->m_title};
                const std::array passes{SurfaceRenderPass{}};
                using Readback = SurfacePresentation::Readback;
                SurfacePresentation result{.m_pixels = capture, .m_image_acquired = true, .m_presented = true};
                const auto &readback = result.m_pixels;
                const auto before_rejected_capture = renderer.lastSubmittedFenceValue();

                PPR_TEST_ASSERT(
                    renderer.renderAndPresent(
                        snapshot, passes, {window->m_handle, restored}, result, Readback::required) ==
                    std::errc::resource_unavailable_try_again);
                PPR_TEST_ASSERT(not result.m_presented and not readback and not result.m_image_acquired);
                PPR_TEST_ASSERT(
                    result.m_settlement == FrameSettlement::kRejected and result.m_submission == kFenceValueNone);
                PPR_TEST_ASSERT(renderer.lastSubmitSettlement() == FrameSettlement::kRejected);
                PPR_TEST_ASSERT(renderer.lastSubmittedFenceValue() == before_rejected_capture);

                // Default-false runtime settings did not disable the startup
                // capability through vsync, minimize, restore or recreation.
                PPR_TEST_ASSERT(not renderer.renderAndPresent(snapshot, passes, {}, result, Readback::required));
                PPR_TEST_ASSERT(
                    result.m_presented and
                    result.m_image_acquired and
                    readback and
                    readback->m_submission > before_rejected_capture);
                PPR_TEST_ASSERT(
                    result.m_settlement == FrameSettlement::kSubmitted and
                    result.m_submission == readback->m_submission);
                PPR_TEST_ASSERT(renderer.completedFenceValue() >= readback->m_submission);
                PPR_TEST_ASSERT(
                    readback->m_extent.x == window->m_framebuffer_size.x and
                    readback->m_extent.y == window->m_framebuffer_size.y);

                PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
                const auto retained_surface_timing = renderer.lastSurfaceGpuFrameTiming();
                PPR_TEST_ASSERT(
                    retained_surface_timing and retained_surface_timing->m_submission == readback->m_submission);
                const auto timing_target = makeRenderTarget_(rhi->getDevice(), 32u);
                PPR_TEST_ASSERT(timing_target.has_value());
                PPR_TEST_ASSERT(not renderer.renderToTexture(targetRef_(timing_target), {}));
                PPR_TEST_ASSERT(not renderer.waitOnHost());
                PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
                PPR_TEST_ASSERT(renderer.lastGpuFrameTiming() and not renderer.lastGpuFrameTiming()->m_surface_frame);
                PPR_TEST_ASSERT(
                    renderer.lastSurfaceGpuFrameTiming() and
                    renderer.lastSurfaceGpuFrameTiming()->m_submission == retained_surface_timing->m_submission);

                // A failed prepare still owes the acquired image one present.
                // Reusing the result must not inherit the previous capture or fence.
                const auto reject = [](const PreRenderContext &) {
                    return std::make_error_code(std::errc::operation_not_permitted);
                };
                auto rejected_passes = passes;
                rejected_passes.front().m_prepare = PreRenderCallback{reject};
                const auto before_rejection = renderer.lastSubmittedFenceValue();
                PPR_TEST_ASSERT(
                    renderer.renderAndPresent(snapshot, rejected_passes, {}, result, Readback::optional) ==
                    std::errc::operation_not_permitted);
                PPR_TEST_ASSERT(result.m_image_acquired and not result.m_presented and not readback);
                PPR_TEST_ASSERT(not result.m_readback_error and not result.m_timing_acquired);
                PPR_TEST_ASSERT(
                    result.m_settlement == FrameSettlement::kRejected and result.m_submission == kFenceValueNone);
                PPR_TEST_ASSERT(renderer.lastSubmittedFenceValue() == before_rejection);

                // ------------------------------------------------------------------
                // materialized-extent drift (interactive resize transient)
                // ------------------------------------------------------------------
                // A configure carries the requested extent, but only the backend
                // owns the swapchain size: the Vulkan surface materializes the
                // live window instead. Claiming the recorded size after that
                // request is the drag-resize race — the acquired image disagrees
                // with the packet, and the frame must drop, never fail.
                const SurfaceGeneration presented_generation = renderer.surfaceGenerationFor(window->m_handle);
                PPR_TEST_ASSERT(presented_generation != kSurfaceGenerationNone);
                const auto drifted = renderer.reconfigureWindowSurface(
                    window->m_handle, presented_generation, SurfaceSettings{.m_extent = int2{1, 1}});
                PPR_TEST_ASSERT(drifted.has_value());
                PPR_TEST_ASSERT(drifted->m_extent.x == 1 and drifted->m_extent.y == 1);

                const SurfaceWindowSnapshot requested_snapshot{
                    .m_handle = window->m_handle,
                    .m_native = window->m_native,
                    .m_display = window->m_display,
                    .m_framebuffer_size = int2{1, 1},
                    .m_title = window->m_title};
                const auto before_drift = renderer.lastSubmittedFenceValue();
#if !defined(_WIN32)
                PPR_TEST_ASSERT(
                    renderer.renderAndPresent(
                        requested_snapshot, passes, {window->m_handle, drifted->m_generation}, result) ==
                    std::errc::resource_unavailable_try_again);
                PPR_TEST_ASSERT(not result.m_presented and result.m_image_acquired);
                PPR_TEST_ASSERT(renderer.lastSubmitSettlement() == FrameSettlement::kRejected);
                PPR_TEST_ASSERT(renderer.lastSubmittedFenceValue() == before_drift);
#else
                // D3D12 honors an explicit resize target, so the drift cannot be
                // produced here; the pass-level case owns the predicate itself.
                PPR_TEST_ASSERT(not renderer.renderAndPresent(requested_snapshot, passes, {}, result));
                PPR_TEST_ASSERT(renderer.lastSubmittedFenceValue() > before_drift);
#endif

                // The next frame reconfigures to the window's live extent and
                // presents there: recovery needs no retry inside the renderer.
                PPR_TEST_ASSERT(not renderer.renderAndPresent(snapshot, passes, {}, result, Readback::required));
                PPR_TEST_ASSERT(result.m_presented and result.m_image_acquired and readback);
                PPR_TEST_ASSERT(
                    readback->m_extent.x == window->m_framebuffer_size.x and
                    readback->m_extent.y == window->m_framebuffer_size.y);

                // The Editor owns the retry through its stage-rejection drop; the
                // next tick/draw presents the same surface with no error.
                PPR_TEST_ASSERT(not renderer.waitOnHost());
                PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
                {
                    const auto ui = test_app.getServices().get<IUIService>();
                    PPR_TEST_ASSERT(ui.isValid());
                    ImGui::SetCurrentContext(static_cast<ImGuiContext *>(ui->getContext()));
                    PPR_DEFER {
                        ImGui::SetCurrentContext(nullptr);
                    };

                    PPR_TEST_ASSERT(not test_app.tick(frame_delta));
                    GridStagedFrame converged_frame{};
                    converged_frame.m_retain_content = true;
                    test_app.submitGridStage(std::move(converged_frame));

                    const auto before_editor_frame = renderer.lastSubmittedFenceValue();
                    draw_capture_frame();
                    PPR_TEST_ASSERT(test_app.m_last_presented and not test_app.m_last_dropped);
                    PPR_TEST_ASSERT(not test_app.m_last_render_error);
                    PPR_TEST_ASSERT(test_app.m_last_submission > before_editor_frame);
                }
            }

            PPR_TEST_ASSERT(test_app.m_capture_attempts == 2u and test_app.m_capture == second_capture);
            test_app.m_capture.reset();

            test_app.releaseBox(uploaded);

            // Release the device ref BEFORE teardown: the render target holds a
            // DeviceChild ref and RHI destroy asserts on live children (same
            // contract as the frame-fence EditorShutdownHarness).
            target = Expected<rhi::ComPtr<rhi::ITexture>>{};

            // Simulate update staging real GPU leases followed by an error that
            // skips render. No subsequent draw may consume this pending stage.
            PPR_TEST_ASSERT(unconsumed_teardown_view.has_value());

            const std::weak_ptr unconsumed_metadata{unconsumed_teardown_view->m_metadata};
            GridStagedFrame unconsumed_stage{};
            unconsumed_stage.m_gpu_particles = std::move(*unconsumed_teardown_view);
            unconsumed_teardown_view.reset();
            test_app.submitGridStage(std::move(unconsumed_stage));
            PPR_TEST_ASSERT(not unconsumed_metadata.expired());

            {
                // Existing owner-idle proof permits removing the actual surface.
                // Editor teardown must recognize its absence without swallowing
                // a failure from destruction of a real, present surface.
                PPR_TEST_ASSERT(not renderer.waitOnHost());
                const auto windows = test_app.getServices().get<IWindowService>();
                PPR_TEST_ASSERT(windows.isValid());
                const auto &window = windows->getMainWindow();
                PPR_TEST_ASSERT(window.isValid());
                PPR_TEST_ASSERT(renderer.surfaceGenerationFor(window->m_handle) != kSurfaceGenerationNone);
                PPR_TEST_ASSERT(not renderer.destroyWindowSurface(*window));
                PPR_TEST_ASSERT(renderer.surfaceGenerationFor(window->m_handle) == kSurfaceGenerationNone);
            }

            PPR_TEST_ASSERT(not test_app.teardown());
            PPR_TEST_ASSERT(unconsumed_metadata.expired());

            // CPU bytes retain no device ownership and remain usable after teardown.
            PPR_TEST_ASSERT(capture_pixel(capture_ui_point[0], capture_ui_point[1]) == ui_pixel);
        };
    } // namespace Gate
} // namespace pP::tests::detail

namespace pP::tests {
    // Render gates under the shared render scope (the asset/render parent in
    // Asset.Tests.cpp owns the single SharedGpu acquire). The editor flow is
    // quarantined: it boots its private GateEditorApp and is recursed from
    // asset/render/quarantine, never from here.
    const UnitTest gates = UnitTest::Named("gates") / [](UnitTest::IRun &_) -> void {
        _.recurse({
            detail::Gate::bindless_textured_box_gate,
            detail::Gate::triangle_depth_occlusion_gate,
            detail::Gate::orm_golden_distinct_channels,
            detail::Gate::tangent_w_render_proof,
            detail::Gate::pipeline_signature_count_sensitivity,
            detail::Gate::pipeline_signature_tail_insensitivity,
            detail::Gate::pipeline_signature_hash_consistent_with_equality,
            detail::Gate::render_rejects_color_attachments_beyond_capacity,
            detail::Gate::render_rejects_multilayer_multimip_color_attachment,
            detail::Gate::render_resolves_msaa_color_attachment,
            detail::Gate::render_accepts_msaa_sample_counts,
            detail::Gate::gpu_timestamps_follow_completed_submissions_and_reject_abandoned_encoders,
            detail::Gate::pre_render_preparation_orders_and_rejects_submission,
            detail::Gate::grid_compute_visibility_matches_reference_and_draws,
            detail::Gate::grid_slab_density_cost_curve,
            detail::Gate::grid_resident_circle_mask_motion_overlap_occlusion_and_leases,
            detail::Gate::grid_surface_inventory_transitions_preserve_gas_visibility_and_single_blending,
            detail::Gate::grid_candidate_world_retains_active_until_matching_activation,
            detail::Gate::grid_source_palette_uses_filtered_texture_mean,
            detail::Gate::picture_controls_preserve_independent_color_and_scene_history,
            detail::Gate::picture_hdr_punchy_matches_frozen_reference_and_single_encoding,
            detail::Gate::picture_hdr_rejected_policy_preserves_prepared_frame_and_history,
            detail::Gate::spatial_msaa4_raster_thresholds_recover_indexed_pattern,
            detail::Gate::spatial_msaa4_matches_grid_reference_and_affine_moments,
            detail::Gate::spatial_grid_samples_preserve_contours_materials_normals_and_emission,
            detail::Gate::spatial_hdr_grading_and_native_ui_follow_reconstruction,
            detail::Gate::background_magnification_matches_wrapped_cubic_reference,
            detail::Gate::grid_particle_support_and_resource_repeat,
            detail::Gate::grid_stochastic_world_uvs_mips_and_chunk_seams,
            detail::Gate::grid_categorical_resolved_boundary_and_translucency,
        });
    };

    const UnitTest &renderGatesTests() noexcept {
        return gates;
    }

    const UnitTest &gateEditorLeaf() noexcept {
        return detail::Gate::editor_scene_flow;
    }
} // namespace pP::tests
