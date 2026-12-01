module;
#include "pP/Macros.h"
#include <slang.h>
#include <slang-com-ptr.h>
module game.colony.smoke;

import engine.app;
import engine.core;
import engine.math;
import engine.rhi;
import engine.shader;
import engine.sim;
import game.colony.driver;
import game.colony.metric;
import game.colony.sim_packet;
import std;

namespace pP::colony {
    // ------------------------------------------------------------------
    // world capture
    // ------------------------------------------------------------------

    PPR_DEFINE_LOG_CATEGORY(WorldCapture, info, none)

    // ------------------------------------------------------------------
    // exact-byte bounded RGBA8 diagnostic readback
    // ------------------------------------------------------------------

    std::error_code writeCaptureReadback(
        rhi::IDevice &device, rhi::ITexture &target, const std::filesystem::path &path) {
        const auto &description = target.getDesc();
        const u32 width = description.size.width, height = description.size.height;
        PPR_RETURN_ERROR_ON_FAIL(
            WorldCapture, description.type == rhi::TextureType::Texture2D and
                                  description.format == rhi::Format::RGBA8Unorm and
                                  description.sampleCount == 1u and
                                  width > 0u and
                                  width <= 4096u and
                                  height > 0u and
                                  height <= 4096u
                              ? std::error_code{}
                              : std::make_error_code(std::errc::not_supported));

        shader::ComPtr<ISlangBlob> blob{};
        rhi::SubresourceLayout layout{};
        PPR_RETURN_ERROR_ON_FAIL(
            WorldCapture, make_error_code(device.readTexture(&target, 0u, 0u, blob.writeRef(), &layout)));
        const std::size_t row_bytes = std::size_t{width} * 4u;
        PPR_RETURN_ERROR_ON_FAIL(
            WorldCapture, blob and
                                  blob->getBufferPointer() != nullptr and
                                  layout.rowPitch >= row_bytes and
                                  blob->getBufferSize() >= (height - 1u) * layout.rowPitch + row_bytes
                              ? std::error_code{}
                              : std::make_error_code(std::errc::protocol_error));

        std::ofstream file{path, std::ios::binary | std::ios::trunc};
        PPR_RETURN_ERROR_ON_FAIL(WorldCapture, file ? std::error_code{} : std::make_error_code(std::errc::io_error));
        file << "P6\n" << width << ' ' << height << "\n255\n";
        const auto *const data = static_cast<const u8 *>(blob->getBufferPointer());
        Array<char> row(std::size_t{width} * 3u);

        for (u32 y = 0u; y < height; ++y) {
            for (u32 x = 0u; x < width; ++x) {
                for (u32 channel = 0u; channel < 3u; ++channel) {
                    row[x * 3u + channel] = static_cast<char>(data[y * layout.rowPitch + x * 4u + channel]);
                }
            }

            file.write(row.data(), checked_cast<std::streamsize>(row.size()));
            PPR_RETURN_ERROR_ON_FAIL(
                WorldCapture, file ? std::error_code{} : std::make_error_code(std::errc::io_error));
        }

        file.close();
        PPR_RETURN_ERROR_ON_FAIL(WorldCapture, file ? std::error_code{} : std::make_error_code(std::errc::io_error));
        return {};
    }

    namespace {
        constexpr u32 kCaptureEdge = 512u;
        struct CaptureView {
            std::string_view m_name;
            float m_x{}, m_y{}, m_width{};
        };

        // ------------------------------------------------------------------
        // capture application
        // ------------------------------------------------------------------

        class WorldCaptureApp final : public Application {
            std::string m_identity;
            std::filesystem::path m_directory;
            std::unique_ptr<ColonyDriver> m_driver;
            GridPass m_pass{};
            rhi::ComPtr<rhi::ITexture> m_target{};
            rhi::ComPtr<rhi::ITexture> m_depth_target{};
            std::array<CaptureView, 4u> m_views{};
            std::error_code m_shutdown_error{};
            bool m_base_started{}, m_base_ready{}, m_pass_started{}, m_complete{};

        public:
            WorldCaptureApp(
                std::unique_ptr<ColonyDriver> driver, const std::array<CaptureView, 4u> views, std::string identity,
                std::filesystem::path directory)
                : Application(
                      ApplicationDomain{
                          .m_is_headless = true,
                          .m_is_interactive = false,
                          .m_needs_presence = false,
                          .m_needs_rendering = true,
                          .m_needs_user_interface = false},
                      "worldgen-capture", std::span<const char *const>{}),
                  m_identity(std::move(identity)), m_directory(std::move(directory)), m_driver(std::move(driver)),
                  m_views(views) {
            }

            [[nodiscard]] bool complete() const noexcept {
                return m_complete;
            }
            [[nodiscard]] std::error_code shutdownError() const noexcept {
                return m_shutdown_error;
            }

        protected:
            // ------------------------------------------------------------------
            // initialization
            // ------------------------------------------------------------------

            [[nodiscard]] std::error_code initialize() override {
                m_base_started = true;
                PPR_RETURN_ERROR_ON_FAIL(WorldCapture, Application::initialize());
                m_base_ready = true;

                const auto rhi_service = getServices().tryGet<IRhiService>();
                const auto shader_service = getServices().tryGet<IShaderService>();
                if (not rhi_service or not shader_service) {
                    PPR_RETURN_ERROR_ON_FAIL(WorldCapture, std::errc::not_connected);
                }

                std::error_code directory_error{};
                std::filesystem::create_directories(m_directory, directory_error);
                PPR_RETURN_ERROR_ON_FAIL(WorldCapture, directory_error);

                m_pass_started = true;
                PPR_RETURN_ERROR_ON_FAIL(
                    WorldCapture, m_pass.initialize(*rhi_service, *shader_service, getContentDir().path()));

                auto stage = captureWorldPresentation(*m_driver);
                PPR_RETURN_ERROR_ON_FAIL(WorldCapture, stage);
                PPR_RETURN_ERROR_ON_FAIL(WorldCapture, m_pass.applyStagedFrame(std::move(*stage)));
                return {};
            }

            // ------------------------------------------------------------------
            // update
            // ------------------------------------------------------------------

            [[nodiscard]] std::error_code update(const TimeSpan dt) override {
                // Frozen generation baseline: no simulation tick or held input enters a capture.
                return Application::update(dt);
            }

            // ------------------------------------------------------------------
            // render
            // ------------------------------------------------------------------

            [[nodiscard]] std::error_code render() override {
                PPR_RETURN_ERROR_ON_FAIL(WorldCapture, Application::render());
                const auto service = getServices().tryGet<IRhiService>();
                if (not service) {
                    PPR_RETURN_ERROR_ON_FAIL(WorldCapture, std::errc::not_connected);
                }

                auto &device = service->getDevice();
                auto &renderer = getRenderer();

                // The frozen diagnostic host advances the same bounded cohorts
                // as interactive publication, refreshing fence observations after waits.
                for (;;) {
                    PPR_RETURN_ERROR_ON_FAIL(WorldCapture, renderer.retireCompletedFrames());

                    const auto prepared = m_pass.tryPrepareCellUploads(device, renderer.completedFenceValue());
                    PPR_RETURN_ERROR_ON_FAIL(WorldCapture, prepared);

                    if (*prepared)
                        break;

                    PPR_RETURN_ERROR_ON_FAIL(WorldCapture, renderer.waitOnHost());
                }

                rhi::TextureDesc desc{};
                desc.type = rhi::TextureType::Texture2D;
                desc.size = {kCaptureEdge, kCaptureEdge, 1u};
                desc.arrayLength = 1u;
                desc.mipCount = 1u;
                desc.format = rhi::Format::RGBA8Unorm;
                desc.memoryType = rhi::MemoryType::DeviceLocal;
                desc.usage = rhi::TextureUsage::RenderTarget;
                desc.defaultState = rhi::ResourceState::RenderTarget;
                desc.label = "worldgen closeup";
                PPR_RETURN_ERROR_ON_FAIL(
                    WorldCapture, make_error_code(device.createTexture(desc, nullptr, m_target.writeRef())));

                desc.format = rhi::Format::D32Float;
                desc.usage = rhi::TextureUsage::DepthStencil;
                desc.defaultState = rhi::ResourceState::DepthWrite;
                desc.label = "worldgen closeup depth";
                PPR_RETURN_ERROR_ON_FAIL(
                    WorldCapture, make_error_code(device.createTexture(desc, nullptr, m_depth_target.writeRef())));

                const auto color_view = m_target->getDefaultView();
                const auto depth_view = m_depth_target->getDefaultView();
                PPR_RETURN_ERROR_ON_FAIL(
                    WorldCapture,
                    color_view and depth_view ? std::error_code{} : std::make_error_code(std::errc::io_error));
                const rhi::RenderPassColorAttachment color{
                    .view = color_view.get(), .clearValue = {0.1f, 0.1f, 0.2f, 1.0f}};
                const rhi::RenderPassDepthStencilAttachment depth{.view = depth_view.get(), .depthClearValue = 1.0f};
                const rhi::RenderPassDesc pass{
                    .colorAttachments = &color, .colorAttachmentCount = 1u, .depthStencilAttachment = &depth};

                std::ofstream manifest{m_directory / "gpu-cameras.txt", std::ios::trunc};
                PPR_RETURN_ERROR_ON_FAIL(
                    WorldCapture, manifest ? std::error_code{} : std::make_error_code(std::errc::io_error));
                manifest << m_identity;
                const auto &capture_clock = ITimerClock::steady();
                const float cell_metres = 1.0f / static_cast<float>(m_driver->cellsPerMetre());
                const auto thickness = static_cast<float>(m_driver->referenceThicknessMetres());

                for (const auto &view: m_views) {
                    const auto submission_begin = capture_clock.now();
                    const CameraModel model = makePlaneCameraModel(
                        float2{view.m_x, view.m_y}, view.m_width, cell_metres, thickness);
                    Camera camera;
                    camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, kCaptureEdge, kCaptureEdge}});
                    PPR_RETURN_ERROR_ON_FAIL(WorldCapture, m_pass.update(TimeSpan{}, camera.getSnapshot()));
                    const auto snapshot = camera.getSnapshot();
                    const auto viewport = rhi::Viewport::fromSize(float(kCaptureEdge), float(kCaptureEdge));
                    const auto scissor = rhi::ScissorRect::fromSize(kCaptureEdge, kCaptureEdge);
                    const auto prepare = [&](const PreRenderContext &context) -> std::error_code {
                        PPR_RETURN_ERROR_ON_FAIL(
                            WorldCapture, m_pass.prepareBackgroundInputs(context, snapshot, viewport, scissor));
                        PPR_RETURN_ERROR_ON_FAIL(
                            WorldCapture, m_pass.prepareBackground(context, snapshot, viewport, scissor));
                        PPR_RETURN_ERROR_ON_FAIL(WorldCapture, m_pass.prepareGpuVisibility(context));
                        PPR_RETURN_ERROR_ON_FAIL(WorldCapture, m_pass.prepareGpuParticles(context));
                        return m_pass.prepareParticleSurface(context, snapshot, viewport, scissor);
                    };
                    const auto draw = [&](const DrawContext &context) -> std::error_code {
                        PPR_RETURN_ERROR_ON_FAIL(WorldCapture, m_pass.renderBackground(context));
                        PPR_RETURN_ERROR_ON_FAIL(WorldCapture, m_pass.renderGpuIndirect(context));
                        return m_pass.renderParticles(context);
                    };
                    PPR_RETURN_ERROR_ON_FAIL(
                        WorldCapture, renderer.render(
                                          "worldgen closeup", pass, {DrawSubmission{"worldgen.optical", draw}},
                                          PreRenderCallback{prepare}));
                    const auto submission_end = capture_clock.now();
                    const auto submitted = renderer.lastSubmittedFenceValue();
                    m_pass.notifyFrameSubmitted(submitted);
                    PPR_RETURN_ERROR_ON_FAIL(WorldCapture, renderer.waitOnHost());
                    const auto completion_end = capture_clock.now();
                    PPR_RETURN_ERROR_ON_FAIL(WorldCapture, renderer.retireCompletedFrames());
                    const auto gpu_timing = renderer.lastGpuFrameTiming();
                    PPR_RETURN_ERROR_ON_FAIL(
                        WorldCapture,
                        writeCaptureReadback(device, *m_target, m_directory / (std::string{view.m_name} + ".ppm")));
                    manifest << std::format(
                        "{} center_m=({}, {}) plane_height_m={} pixels={}\n", view.m_name, view.m_x, view.m_y,
                        view.m_width, kCaptureEdge);
                    manifest << std::format(
                        "cpu_submission_ms={:.6f} host_completion_wait_ms={:.6f}\n",
                        time::seconds(submission_end - submission_begin) * 1000.0,
                        time::seconds(completion_end - submission_end) * 1000.0);
                    if (gpu_timing and gpu_timing->m_submission == submitted) {
                        manifest << std::format(
                            "submission={} gpu_frame_ms={:.6f}\n", submitted, gpu_timing->m_milliseconds);
                    } else {
                        manifest << std::format("submission={} gpu_frame_ms=unavailable\n", submitted);
                    }
                }

                manifest << std::format(
                    "atlas_uploaded_bytes={} atlas_writes={} atlas_serializations={} atlas_deferred={} growth_waits={} resident_table_builds={} resident_table_uploads={} cached_tiles={}\n",
                    m_pass.atlasUploadedBytes(), m_pass.atlasWriteCount(), m_pass.atlasSerializationCount(),
                    m_pass.atlasDeferredCount(), m_pass.growthWaitCount(), m_pass.residentTableBuildCount(),
                    m_pass.residentTableUploadCount(), m_pass.cachedTileCount());
                const auto observations = m_pass.observations();
                manifest << std::format(
                    "texture_entries={} texture_slots={} texture_decoded_bytes={} particle_instances={} particle_buffer_bytes={} particle_uploads={} particle_uploaded_bytes={} background_targets={} background_target_bytes={} draw_commands={} dispatch_commands={} retained_atlases={}\n",
                    observations.m_texture_entries, observations.m_texture_slots, observations.m_texture_decoded_bytes,
                    observations.m_particle_instances, observations.m_particle_buffer_bytes,
                    observations.m_particle_uploads, observations.m_particle_uploaded_bytes,
                    observations.m_background_targets, observations.m_background_target_bytes,
                    observations.m_draw_commands, observations.m_dispatch_commands, observations.m_retained_atlases);

                manifest
                    << "Timing scope: blocking diagnostic host. CPU submission and host completion wait are separate from completed GPU frame time. GPU timestamps bracket the submitted background preparation, backdrop, terrain and particle commands; they do not isolate terrain cost. Resource counters describe retained pass payload, not total VRAM or driver allocation size.\n";
                manifest.close();
                PPR_RETURN_ERROR_ON_FAIL(
                    WorldCapture, manifest ? std::error_code{} : std::make_error_code(std::errc::io_error));

                m_complete = true;
                requestExit();
                return {};
            }

            // ------------------------------------------------------------------
            // shutdown
            // ------------------------------------------------------------------

            [[nodiscard]] std::error_code shutdown() override {
                std::error_code first{};
                // A failed wait does not authorize releasing resources still used by GPU work.
                // Keep this fail-stop boundary log-free even during exception unwinding.
                try {
                    first = prepareGpuTeardown_();
                    if (gpuTeardownDisposition() == GpuQuiescence::kUnknown) {
                        failStopOnUnknownGpuTeardown_(first);
                    }
                } catch (...) {
                    failStopOnUnknownGpuTeardown_(first);
                }
                if (m_pass_started and gpuTeardownDisposition() == GpuQuiescence::kRemovalConfirmed) {
                    PPR_RETAIN_ERROR_ON_FAIL(WorldCapture, first, m_pass.notifyDeviceLost());
                }
                m_depth_target.setNull();
                m_target.setNull();
                if (m_pass_started) {
                    PPR_RETAIN_ERROR_ON_FAIL(WorldCapture, first, m_pass.shutdown());
                    m_pass_started = false;
                }
                if (m_driver) {
                    PPR_RETAIN_ERROR_ON_FAIL(WorldCapture, first, m_driver->shutdown());
                    m_driver.reset();
                }
                if (m_base_started) {
                    PPR_RETAIN_ERROR_ON_FAIL(WorldCapture, first, Application::shutdown());
                    m_base_started = false;
                    m_base_ready = false;
                }
                m_shutdown_error = first;
                return first;
            }
        };
    }

    // ------------------------------------------------------------------
    // capture entry point
    // ------------------------------------------------------------------

    std::error_code captureWorldGpuCloseups(
        std::unique_ptr<ColonyDriver> driver, const double spawn_x_m, const double floor_y_m, std::string identity,
        const std::filesystem::path &directory) {
        if (not driver or not driver->preparedWorld()) {
            PPR_RETURN_ERROR_ON_FAIL(WorldCapture, std::errc::invalid_argument);
        }
        const float x = static_cast<float>(spawn_x_m), y = static_cast<float>(floor_y_m);
        const float chunk_metres = static_cast<float>(sim::kChunkEdge * kFineCellMetres);
        const std::array<CaptureView, 4u> views{
            {{"start", x, y + 3.0f, 28.0f}, {"seam", std::floor(x / chunk_metres) * chunk_metres, y, 12.0f},
                {"surface", x, y, 4.0f}, {"texture", x, y - 1.0f, 2.0f}}};

        // Best-effort cleanup if Application construction throws before taking the owner.
        PPR_DEFER {
            if (driver) {
                PPR_LOG_WARNING_ON_FAIL(WorldCapture, driver->shutdown());
            }
        };

        WorldCaptureApp app{std::move(driver), views, identity, directory};
        PPR_RETURN_ERROR_ON_FAIL(WorldCapture, app.run());
        PPR_RETURN_ERROR_ON_FAIL(WorldCapture, app.shutdownError());
        PPR_RETURN_ERROR_ON_FAIL(
            WorldCapture, app.complete() ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));
        return {};
    }
}
