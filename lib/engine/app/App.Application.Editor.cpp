module;

#include "pP/Macros.h"

module engine.app;

import :application_editor;
import :display;
import :display.settings;
import :frame.packet;
import :frame.picture_source;
import :frame.render_lane;
import :input.action;
import :input.device;
import :input.key;
import :input.listener;
import :input.routing;
import :platform.glfw.input;
import :renderer;
import :renderer.grid_pass;
import :renderer.post_process_pass;
import :renderer.presentation;
import :renderer.frame_fence;
import :renderer.triangle_pass;
import :renderer.types;
import :scene.camera.controller;
import :service.input;
import :service.ui;
import :service.window;
import :ui.imgui;
import :window.viewport;
import :window.monitor;

import engine.core;
import engine.image;
import engine.math;
import engine.mesh;
import engine.rhi;
import std;

namespace pP {
    namespace {
        class CpuObservationScope {
        public:
            CpuObservationScope(const ITimerClock *const clock, TimeSpan &duration) noexcept
                : m_clock(clock), m_duration(duration), m_start(clock ? clock->now() : TimePoint{}) {
            }
            ~CpuObservationScope() noexcept {
                if (m_clock) {
                    m_duration += m_clock->now() - m_start;
                }
            }

        private:
            const ITimerClock *m_clock;
            TimeSpan &m_duration;
            TimePoint m_start;
        };

        // Call only with tracing enabled so disabled frames never construct a record.
        [[nodiscard]] FrameTraceEvent tracePacket(
            const RenderFrameRequest &request, const char *event, const char *phase, int2 target = zero_v) noexcept {
            FrameTraceEvent entry{
                .m_event = event,
                .m_phase = phase,
                .m_target = target,
            };
            request.stampOfferForTrace(entry);
            entry.stamp(*request.m_packet);
            return entry;
        }

        void traceStageSettlement(FrameTraceEvent &event, const RenderStageResult &stage) noexcept {
            event.m_fence = stage.m_submission;
            event.m_error = stage.m_error.value();
            switch (stage.m_settlement) {
                case FrameSettlement::kRejected: event.m_reason = "rejected"; break;
                case FrameSettlement::kSubmitted: event.m_reason = "submitted"; break;
                case FrameSettlement::kSubmitFailed: event.m_reason = "submit_unknown"; break;
            }
        }

        [[nodiscard]] FrameWorkCounts frameWorkCounts() noexcept {
            const auto gpu = rhi::frameGpuActivity();
            return {
                mem::GPA::allocationCount(), gpu.m_resource_creations, gpu.m_command_encoder_creations,
                gpu.m_completion_waits};
        }

        // Stage B (resolve/post) renders into the post pass's own R-sized
        // RGBA16F output; the Renderer derives that one-color, no-depth,
        // single-sample signature from the attachment it is handed, and stage C
        // samples the same display-linear image.

    } // namespace

    // UI frontend/GPU split handoffs (defined in App.UI.ImGui.cpp with
    // external linkage): the Editor runs Detached + Context halves on main
    // and the GPU half on the owner lane. Forward-declared here so this
    // implementation unit stays within its allowed scope (no service-header
    // change); the concrete type never leaks across the boundary.
    [[nodiscard]] std::error_code shutdownImGuiFrontendDetachedOnMain(class IUIService &ui);
    [[nodiscard]] std::error_code releaseImGuiGpuResourcesOnOwnerLane(class IUIService &ui);
    [[nodiscard]] std::error_code shutdownImGuiFrontendContextOnMain(class IUIService &ui);

    // ReSharper disable once CppUseInternalLinkage
    PPR_DEFINE_LOG_CATEGORY(Editor, debug, none)

    // ------------------------------------------------------------------
    // application editor
    // ------------------------------------------------------------------

    ApplicationEditor::ApplicationEditor(const std::string_view name, const std::span<const char *const> argv)
        : ApplicationEditor(name, argv, nullptr) {
    }

    ApplicationEditor::ApplicationEditor(
        const std::string_view name, const std::span<const char *const> argv,
        const GpuTeardownFailureHandler on_gpu_teardown_failure)
        : Application(
              ApplicationDomain{
                  .m_is_headless = false,
                  .m_is_interactive = true,
                  .m_needs_presence = false,
                  .m_needs_rendering = true,
                  .m_needs_user_interface = true,
              },
              name, argv, on_gpu_teardown_failure) {
    }

    ApplicationEditor::ApplicationEditor(
        const std::string_view name, const std::span<const char *const> argv, std::unique_ptr<IPlatform> platform,
        const ITimerClock &clock, const GpuTeardownFailureHandler on_gpu_teardown_failure)
        : Application(
              ApplicationDomain{
                  .m_is_headless = false,
                  .m_is_interactive = true,
                  .m_needs_presence = false,
                  .m_needs_rendering = true,
                  .m_needs_user_interface = true,
              },
              name, argv, std::move(platform), clock, on_gpu_teardown_failure) {
    }

    ApplicationEditor::~ApplicationEditor() noexcept = default;

    // ------------------------------------------------------------------
    // client service
    // ------------------------------------------------------------------

    safe_ptr<const Camera> ApplicationEditor::getMainCamera() const noexcept {
        return m_camera.get();
    }

    safe_ptr<const Player> ApplicationEditor::getMainPlayer() const noexcept {
        return m_player.get();
    }

    safe_ptr<const WindowViewport> ApplicationEditor::getMainViewport() const noexcept {
        return m_main_viewport.get();
    }

    safe_ptr<Camera> ApplicationEditor::getMainCamera() noexcept {
        return m_camera.get();
    }

    safe_ptr<Player> ApplicationEditor::getMainPlayer() noexcept {
        return m_player.get();
    }

    safe_ptr<WindowViewport> ApplicationEditor::getMainViewport() noexcept {
        return m_main_viewport.get();
    }

    safe_ptr<const InputContext> ApplicationEditor::getMainInputContext() const noexcept {
        return safe_ptr(&m_main_input_context->m_context);
    }

    safe_ptr<InputContext> ApplicationEditor::getMainInputContext() noexcept {
        return safe_ptr(&m_main_input_context->m_context);
    }

    // ------------------------------------------------------------------
    // lifecycle
    // ------------------------------------------------------------------

    std::error_code ApplicationEditor::initialize() {
        PPR_RETURN_ERROR_ON_FAIL(Editor, Application::initialize());

        m_player = std::make_unique<Player>(PlayerIdentity{});
        m_camera = std::make_unique<Camera>(ECameraProjection::perspective);

        // Camera controller is a pure motion integrator; the
        // background-drag latch lives in Routing (m_bg_state).
        m_camera_input_mapping = std::make_unique<InputMapping>("camera_input_mapping");
        auto free_camera = std::make_unique<FreeCameraController>();
        free_camera->lookAt(float3{0.0f, 0.0f, -2.0f}, float3{0.0f, 0.0f, 0.0f}, math::axis_y);
        free_camera->provideInputActionKeyMappings(*m_camera_input_mapping);
        m_camera_controller = std::move(free_camera);

        m_player->getListener().addInputMapping(
            m_camera_input_mapping, static_cast<int>(EInputMappingPriority::camera));
        if (auto *const trace = frameTrace()) {
            m_player->getListener().setRawKeyCallback(
                [this, trace, grabbing = false](TimeSpan, const InputMessage &message) mutable noexcept {
                    const char *interaction = nullptr;
                    if (message.m_key == InputKey::mouse_wheel_axis_y) {
                        interaction = "wheel";
                    } else if (message.m_key == InputKey::middle_mouse_button) {
                        grabbing = not message.isReleased();
                        interaction = grabbing ? "pan_begin" : "pan_end";
                    } else if (grabbing and message.m_key == InputKey::mouse_2d) {
                        interaction = "pan";
                    }

                    if (interaction and m_main_viewport) {
                        const Window &window = m_main_viewport->getWindow();
                        const auto generation = renderLaneOwnsRenderer_()
                                                    ? laneSurfaceGeneration(window.m_handle)
                                                    : getRenderer().surfaceGenerationFor(window.m_handle);
                        const auto &camera = m_camera->getSnapshot();
                        trace->main({
                            .m_event = "request",
                            .m_phase = "input",
                            .m_reason = interaction,
                            .m_frame = getFrameIndex(),
                            .m_generation = generation,
                            .m_camera = camera.m_revision,
                            .m_camera_cut = m_camera_cut_generation,
                            .m_extent = window.m_framebuffer_size,
                            .m_camera_origin = camera.m_origin,
                            .m_camera_scale = camera.m_ortho_scale,
                            .m_camera_fov = camera.m_fov,
                        });
                    }

                    return EInputMessageResponse::unhandled;
                });
        }

        const safe_ptr<IInputService> input_service = getPlatform().getInputService();

        m_main_input_context = std::make_unique<WindowInputContext>(input_service);

        m_input_background_latch = std::make_unique<InputBackgroundLatch>(
            static_cast<int>(EInputListenerPriority::ui), safe_ptr{&m_player->getListener()},
            static_cast<int>(EInputListenerPriority::player), static_cast<int>(EInputListenerPriority::detector));

        // Lifetime rule: the broadcast stores a non-owning function_ref
        // view, so the member below owns the callable; it is assigned
        // before subscribing a view of it, and the handle is reset in
        // shutdown() before member destruction.
        m_on_device_disconnected = [this](const IInputDevice &) noexcept {
            // Session reset (Routing latch) is separate from motion reset (controller).
            if (m_input_background_latch) {
                m_input_background_latch->resetInputState();
            }
            if (m_camera_controller) {
                m_camera_controller->resetInputState();
            }
            return default_value_v;
        };
        m_device_disconnected_handle = input_service->whenDeviceDisconnected(m_on_device_disconnected);

        ServicesStore &app_services = getServices();
        const safe_ptr<IRhiService> rhi_service{app_services.inject()};
        const safe_ptr<IShaderService> shader_service{app_services.inject()};

        // Quiescent-startup handoff (explicit): pass + UI GPU objects
        // initialize here on main while the render lane owns no work yet —
        // no frame is queued, no sweep runs, and the executor below is
        // installed only afterwards. This quiescent start is the handoff
        // permission for main-side creation; it does NOT mean all later
        // lifecycle runs on one lane. Steady-state pass mutations run on
        // the owner lane via staged payloads (executeRenderWork_), UI GPU
        // work runs on the encode lane via detached data, and teardown
        // releases split frontend (main) from GPU (owner lane) below.
        m_triangle_pass = std::make_unique<TrianglePass>();
        PPR_RETURN_ERROR_ON_FAIL(Editor, m_triangle_pass->initialize(*rhi_service, *shader_service, getContentDir()));

        m_grid_pass = std::make_unique<GridPass>();
        const std::error_code grid_err = m_grid_pass->initialize(*rhi_service, *shader_service, getContentDir());
        if (grid_err) [[unlikely]] {
            // run() also calls shutdown on failed initialization. Clean the
            // partially initialized pass now, retaining the original error.
            std::error_code cleanup_err{};
            PPR_RETAIN_ERROR_ON_FAIL(Editor, cleanup_err, m_grid_pass->shutdown());
            m_grid_pass.reset();
            return grid_err;
        }

        m_post_process = std::make_unique<PostProcessPass>();
        const std::error_code post_err = m_post_process->initialize(*shader_service, getContentDir());
        if (post_err) [[unlikely]] {
            // Mirror the grid failure path: release whatever the partial
            // initialization created and retain the original error.
            std::error_code cleanup_err{};
            PPR_RETAIN_ERROR_ON_FAIL(Editor, cleanup_err, m_post_process->shutdown());
            m_post_process.reset();
            PPR_RETURN_ERROR_ON_FAIL(Editor, post_err);
        }

        // Always-on temporal reconstruction owns the padded 4x scene target
        // and the resolved history pair. Stage A draws into its scene texture,
        // stage B reconstructs into its next history image.
        m_reconstruction = std::make_unique<ReconstructionPass>();
        const std::error_code reconstruction_err = m_reconstruction->initialize(*shader_service, getContentDir());
        if (reconstruction_err) [[unlikely]] {
            std::error_code cleanup_err{};
            PPR_RETAIN_ERROR_ON_FAIL(Editor, cleanup_err, m_reconstruction->shutdown());
            m_reconstruction.reset();
            PPR_RETAIN_ERROR_ON_FAIL(Editor, cleanup_err, m_post_process->shutdown());
            m_post_process.reset();
            PPR_RETURN_ERROR_ON_FAIL(Editor, reconstruction_err);
        }

        m_ui_service = ui::createImGuiService();

        // UI face slots: Sour Gummy carries body, emphasis and the smaller
        // read-out the Inspector binds (ui::theme::EFont::tiny); Jersey 25
        // carries headings. Font Awesome merges into the body, so it does not
        // consume a separate slot. Keep ui::theme::font's contract in sync.
        // Static pinned artifacts are staged beside the executable. The
        // digests pin the exact bytes: a missing or altered file fails UI
        // initialization instead of silently substituting a default font.
        const std::filesystem::path font_root = getContentDir().path() / "fonts";
        const std::array font_sources{
            UIFontSource{
                .m_path = font_root / "SourGummy-Medium.ttf",
                .m_expected_bytes = 71728u,
                .m_size_pixels = 15.0f,
                .m_sha256 = sha256DigestFromHex("4fc77ca2182c2b0f21724f87d7b4343d56c009f13430f174f2820296444bd075"),
            },
            UIFontSource{
                .m_path = font_root / "Font Awesome 7 Free-Solid-900.otf",
                .m_merge_glyphs = ui::icons::kMergeRanges,
                .m_expected_bytes = 414704u,
                // Merged icons bake slightly below the body size: Font Awesome
                // solid glyphs fill their em box, so at 1:1 they read taller
                // than the text cap height beside them.
                .m_size_pixels = 13.0f,
                .m_sha256 = sha256DigestFromHex("daa92774861a14e9ccbccc5e73a5fba514271ba4d1bd7e5adbf952182bc00835"),
                .m_merge_into_previous = true,
            },
            UIFontSource{
                .m_path = font_root / "SourGummy-Bold.ttf",
                .m_expected_bytes = 72180u,
                .m_size_pixels = 15.0f,
                .m_sha256 = sha256DigestFromHex("62c9d98e95e1bb971e8d7a2d3a6d197575156d5ec69d2498ae8f2a7c925411b1"),
            },
            UIFontSource{
                .m_path = font_root / "Jersey25-Regular.ttf",
                .m_expected_bytes = 142372u,
                .m_size_pixels = 21.0f,
                .m_sha256 = sha256DigestFromHex("4d4acdd89a748e9548041a3046d95536c500e1a7be9197c6aeef7d980f79d370"),
            },
            // The compact read-out binding: the same pinned body file at a
            // smaller size, so no new artifact or licence enters the set.
            UIFontSource{
                .m_path = font_root / "SourGummy-Medium.ttf",
                .m_expected_bytes = 71728u,
                .m_size_pixels = 13.0f,
                .m_sha256 = sha256DigestFromHex("4fc77ca2182c2b0f21724f87d7b4343d56c009f13430f174f2820296444bd075"),
            },
        };

        PPR_RETURN_ERROR_ON_FAIL(
            Editor, m_ui_service->initialize(
                        *m_main_input_context, *rhi_service, *shader_service, font_sources,
                        m_input_background_latch->m_foreground_priority));

        PPR_RETURN_ERROR_ON_FAIL(
            Editor,
            m_input_background_latch->initialize(m_main_input_context->m_context, m_ui_service->getInputListener()));
        m_input_latch_initialized = true;

        IWindowService &window_service = *getPlatform().getWindowService();

        safe_ptr<Window> main_window{};
        PPR_RETURN_ERROR_ON_FAIL(
            Editor, window_service.createWindow(
                        WindowModel{
                            .m_title = getName(),
                            .m_window_size = int2{1280, 720},
                        },
                        &main_window));

        // There is no surface or admitted frame yet. Apply validated startup
        // window intent on the native thread; the first surface is created on
        // its owner lane from this resulting framebuffer geometry. Runtime
        // changes instead use Application's suspended request/ack transaction.
        DisplaySettings display_settings = displayController().committed();
        const auto capabilities = displayCapabilities();
        if (not capabilities) {
            PPR_RETURN_ERROR_ON_FAIL(Editor, capabilities.error());
        }
        config::Diagnostics display_diagnostics{};
        if (const std::error_code error = validateDisplaySettings(
                display_settings, *capabilities, display_diagnostics)) {
            PPR_RETURN_ERROR_ON_FAIL(Editor, error);
        }
        const auto selected_monitor = resolveDisplayMonitor(
            display_settings.m_monitor, *capabilities, display_diagnostics);
        PPR_RETURN_ERROR_ON_FAIL(Editor, selected_monitor);
        const DisplayMonitorCapability *const selected_capability = *selected_monitor;
        if (display_settings.m_monitor != "auto" and
            selected_capability != nullptr and
            not selected_capability->m_identity.empty()) {
            display_settings.m_monitor = selected_capability->m_identity;
            setDisplaySettings(display_settings);
        }

        SharedMonitor monitor{};
        PPR_RETURN_ERROR_ON_FAIL(Editor, window_service.enumerateMonitors([&](const SharedMonitor &entry) {
            if (selected_capability != nullptr and
                (not selected_capability->m_identity.empty() ? entry->m_identity == selected_capability->m_identity
                                                             : entry->m_name == selected_capability->m_name)) {
                if (monitor) {
                    PPR_RETURN_ERROR_ON_FAIL(Editor, std::make_error_code(std::errc::invalid_argument));
                }

                monitor = entry;
            }

            return std::error_code{};
        }));

        if (not monitor) {
            PPR_RETURN_ERROR_ON_FAIL(Editor, std::make_error_code(std::errc::no_such_device));
        }

        if (displayWindowChange(display_settings, DisplaySettings{})) {
            int2 size = main_window->m_window_size;
            if (display_settings.m_width != 0u) {
                size = int2{static_cast<int>(display_settings.m_width), static_cast<int>(display_settings.m_height)};
            } else if (display_settings.m_window_mode == EDisplayWindowMode::fullscreen) {
                size = monitor->m_video_mode.m_resolution;
            }

            const auto geometry = window_service.configureDisplayWindow(
                *main_window, display_settings.m_window_mode == EDisplayWindowMode::fullscreen ? &*monitor : nullptr,
                display_settings.m_window_mode == EDisplayWindowMode::fullscreen ? monitor->m_virtual_position
                                                                                 : main_window->m_window_position,
                size,
                display_settings.m_refresh_hz != 0u ? std::optional<u32>{display_settings.m_refresh_hz} : std::nullopt);
            PPR_RETURN_ERROR_ON_FAIL(Editor, geometry);
        }

        if (display_settings.m_window_mode == EDisplayWindowMode::windowed) {
            const auto centered = window_service.centerDisplayWindow(*main_window, *monitor);
            PPR_RETURN_ERROR_ON_FAIL(Editor, centered);
        }

        // Phase 3 approved default (follow-vsync): no monitor-derived CPU
        // cap. The foreground target comes from the committed
        // DisplaySettings (Application::setDisplaySettings); monitor refresh
        // stays informational (a panel "use current refresh as cap" action
        // is Phase 5, never an implicit cap).
        m_main_viewport = std::make_unique<WindowViewport>(main_window, ViewportLayout{});
        bindDisplaySurface_(main_window->m_handle);

        PPR_RETURN_ERROR_ON_FAIL(Editor, m_main_input_context->initialize(main_window));

        std::ignore = window_service.setMainWindow(main_window);

        // Window-blur drag clear: focus loss releases background hold.
        main_window->m_when_focused.subscribe<&ApplicationEditor::onMainWindowFocused_>(this);

        getServices().insert_or_assign(safe_ptr(m_ui_service));

        // P2 lane executor install (startup boundary): the worker consumes
        // owned packets + detached UI through this hook. Services resolve
        // once here, never mid-frame on the worker. Passes stay
        // editor-owned; the lane is only their execution affinity.
        // Captured at the service boundary for executeRenderWork_: on the
        // worker this is the only legal source (never read the store from
        // the lane); on the inline path it is the same main-owned service,
        // so the inline branch decodes it identically.
        m_lane_rhi_service = getServices().tryGet<IRhiService>();
        m_lane_shader_service = getServices().tryGet<IShaderService>();
        const auto owner = allocateWorldLifetimeId();
        PPR_RETURN_ERROR_ON_FAIL(Editor, owner);
        m_editor_device_owner = *owner;
        m_editor_world_incarnation.store(*owner, std::memory_order_release);

        if (renderLaneOwnsRenderer_()) {
            renderLane()->setEditorBoundary(editorBoundary_());
            renderLane()->setWorldExecutor([this](const GridWorldCommand &command, GridWorldResult &result) {
                result.m_error = executeGridWorld_(command, result);
            });
            renderLane()->setExecutor(
                [this](const RenderFrameRequest &request, RenderFrameResult &result) -> std::error_code {
                    return executeRenderWork_(request, result);
                });
        }

        m_discarded_ui.provision({});
        PPR_RETURN_ERROR_ON_FAIL(Editor, ApplicationEditor::serviceControls_());
        return default_value_v;
    }

    std::error_code ApplicationEditor::serviceControls_() {
        if (m_ui_capacity_pending) {
            const bool ready = renderLaneOwnsRenderer_() ? renderLane()->provisionFrameUi(m_ui_capacity)
                                                         : m_inline_frame_slots.provisionUi(m_ui_capacity);
            m_ui_capacity_pending = not ready;
        }

        if (m_scene) {
            std::size_t instances{};
            for (const auto &instance: m_scene->m_instances) {
                if (instance.m_mesh < m_scene->m_meshes.size()) {
                    instances += m_scene->m_meshes[instance.m_mesh].m_primitives.size();
                }
            }

            provisionTriangleStage(instances);
        }

        return Application::serviceControls_();
    }

    void ApplicationEditor::provisionTriangleStage(const std::size_t count) {
        m_triangle_stage.m_instances.reserve(count);
    }

    void ApplicationEditor::deferClientFrame() noexcept {
        m_client_frame_deferred = true;
        requestFrameAdmissionWake();
    }

    void ApplicationEditor::setPostProcessSettings(
        const PostProcessSettings &settings, const u32 pixel_scale) noexcept {
        // CPU-only policy set: no GPU work and no frame drain. Clamping once
        // here keeps every owned frame request value-valid; the next submit
        // copies the stored values onto both request paths.
        m_post_settings = settings;
        m_pixel_scale = std::clamp(pixel_scale, 1u, 8u);
    }

    void ApplicationEditor::setLightingInspectionSettings(
        const LightingInspectionSettings &settings, const i32 sky_hour, const float cell_size_m,
        const WorldLightingControls &lighting) noexcept {
        // CPU-only policy set: no GPU work and no frame drain. The frame
        // request revalidates the settings before any backend work.
        m_inspection = settings;
        m_sky_hour = sky_hour;
        m_cell_size_m = cell_size_m;
        m_lighting = lighting;
    }

    void ApplicationEditor::setSceneVisibility(const SceneVisibility &visibility) noexcept {
        m_scene_visibility = visibility;
    }

    void ApplicationEditor::setMsaaUpsampling(const bool enabled) noexcept {
        m_msaa_upsampling = enabled;
    }

    std::error_code ApplicationEditor::resolveStageAttachments_() {
        rhi::ITexture &scene_color = m_reconstruction->sceneTexture();
        if (m_scene_color_texture != &scene_color) {
            PPR_RETURN_ERROR_ON_FAIL(Editor, scene_color.getDefaultView(m_scene_color_view.writeRef()));
            m_scene_color_texture = &scene_color;
        }

        rhi::ITexture &post_output = m_post_process->outputTexture();
        if (m_post_output_texture != &post_output) {
            PPR_RETURN_ERROR_ON_FAIL(Editor, post_output.getDefaultView(m_post_output_view.writeRef()));
            m_post_output_texture = &post_output;
        }

        return {};
    }

    void ApplicationEditor::releaseStageTargets_() noexcept {
        m_active_coverage_world = {};
        m_active_coverage_revision = 0u;

        m_scene_color_view.setNull();
        m_scene_color_texture = nullptr;
        m_post_output_view.setNull();
        m_post_output_texture = nullptr;
    }

    // ------------------------------------------------------------------
    // scene flow
    // ------------------------------------------------------------------

    std::error_code ApplicationEditor::replaceMainCameraController(
        std::unique_ptr<ICameraController> controller, const ECameraProjection projection) {
        if (not controller) [[unlikely]] {
            return make_error_code(std::errc::invalid_argument);
        }
        if (not m_camera or
            not m_camera_controller or
            not m_camera_input_mapping or
            not m_player or
            not m_main_input_context or
            not m_main_viewport) [[unlikely]] {
            return make_error_code(std::errc::not_connected);
        }

        // Prepare before detaching so allocation failures leave the current
        // controller and its mapping intact.
        auto next_mapping = std::make_unique<InputMapping>("camera_input_mapping");
        controller->resetInputState();
        controller->provideInputActionKeyMappings(*next_mapping);

        InputListener &listener = m_player->getListener();
        if (not listener.removeInputMapping(*m_camera_input_mapping)) [[unlikely]] {
            return make_error_code(std::errc::not_connected);
        }

        m_camera_controller->resetInputState();
        m_player->clearFrameMessages();
        if (m_input_background_latch) {
            m_input_background_latch->resetInputState();
        }

        // Destroy the old mapping (including its callback captures) before
        // the old controller at scope exit.
        auto previous_controller = std::move(m_camera_controller);
        auto previous_mapping = std::move(m_camera_input_mapping);
        m_camera_controller = std::move(controller);
        m_camera_input_mapping = std::move(next_mapping);
        listener.addInputMapping(m_camera_input_mapping, static_cast<int>(EInputMappingPriority::camera));
        m_camera->setCameraMode(projection);
        m_camera->signalCameraCutNextFrame();
        return default_value_v;
    }

    std::error_code ApplicationEditor::loadScene(const std::filesystem::path &dir, const std::string_view file) {
        PPR_RETURN_ERROR_ON_FAIL(Editor, unloadScene());
        if (not m_triangle_pass) [[unlikely]] {
            return make_error_code(std::errc::not_connected);
        }

        Expected<mesh::SceneAsset> scene = mesh::importAndConvert(dir, file);
        if (not scene.has_value()) [[unlikely]] {
            return scene.error();
        }

        return setLoadedScene(dir, std::move(*scene));
    }

    std::error_code ApplicationEditor::setLoadedScene(
        const std::filesystem::path &dir, mesh::SceneAsset &&loaded_scene) {
        const hal::ProfileScope profile_scope{"ApplicationEditor::setLoadedScene", "Scene"};
        Array<image::ImageAsset> images{};
        for (const mesh::ImageRef &ref: loaded_scene.m_images) {
            mem::SharedBuffer bytes{};
            if (ref.m_is_file) {
                Expected<mem::SharedBuffer> mapped = mem::SharedBuffer::mapFile(dir / ref.m_rel_path);
                if (not mapped.has_value()) [[unlikely]] {
                    return mapped.error();
                }

                bytes = *mapped;
            } else {
                bytes = ref.m_bytes;
            }

            if (not bytes.isValid()) [[unlikely]] {
                return make_error_code(std::errc::invalid_argument);
            }

            Expected<image::ImageAsset> decoded = image::decodeToRgba8(
                bytes.getBufferData(), ref.m_ext, image::ImageDecodeDesc{}, image::EImageUsage::color);
            if (not decoded.has_value()) [[unlikely]] {
                return decoded.error();
            }

            images.push_back(*decoded);
        }

        if (m_scene) {
            PPR_RETURN_ERROR_ON_FAIL(Editor, unloadScene());
        }

        Expected<TrianglePass::UploadedScene> uploaded = m_triangle_pass->uploadScene(loaded_scene, images);
        if (not uploaded.has_value()) [[unlikely]] {
            return uploaded.error();
        }

        m_scene = std::move(loaded_scene);
        m_images = std::move(images);
        m_uploaded_scene = std::move(*uploaded);

        PPR_LOG(
            Editor, info, "scene loaded",
            {
                {"meshes", m_scene->m_meshes.size()},
                {"images", m_images.size()},
                {"prims", m_uploaded_scene.m_primitives.size()},
            });
        return default_value_v;
    }

    std::error_code ApplicationEditor::unloadScene() {
        std::error_code first_err{};
        // Release on main: the GpuCaches that own these scene handles have
        // main-thread affinity (pass caches are main-initialized). The
        // per-frame instance list is a lane-side replay now: dropping the
        // client stage below empties it next execute. Explicit
        // affinity-and-quiescence contract: startup and quiesced/shutdown
        // only — mid-run use rides the staged payload on the owner lane.
        if (m_scene.has_value() and m_triangle_pass) {
            const auto revoke = [this]() -> std::error_code {
                if (auto *const lane = renderLane(); lane and lane->hasQueuedFrames()) {
                    return std::make_error_code(std::errc::device_or_resource_busy);
                }

                invalidateReleasedScene_();
                if (m_post_process) {
                    m_post_process->invalidateRetainedPicture();
                }

                return gpuTeardownDisposition() == GpuQuiescence::kUnknown ? getRenderer().waitOnHost()
                                                                           : std::error_code{};
            };
            if (renderLaneOwnsRenderer_()) {
                auto operation = std::make_unique<RenderLaneOperation>(revoke);
                const auto ticket = renderLane()->tryBeginOperation(operation);
                PPR_RETURN_ERROR_ON_FAIL(Editor, ticket);
                const auto done = renderLane()->waitOperation(*ticket);
                PPR_RETURN_ERROR_ON_FAIL(Editor, done);
                PPR_RETURN_ERROR_ON_FAIL(Editor, done->m_transport_error);
                PPR_RETURN_ERROR_ON_FAIL(
                    Editor, done->m_ran ? std::error_code{} : make_error_code(std::errc::operation_canceled));
                PPR_RETURN_ERROR_ON_FAIL(Editor, done->m_operation_error);
            } else if (m_post_process) {
                PPR_RETURN_ERROR_ON_FAIL(Editor, revoke());
            }

            PPR_RETAIN_ERROR_ON_FAIL(Editor, first_err, m_triangle_pass->releaseScene(m_uploaded_scene));
        }

        m_uploaded_scene = TrianglePass::UploadedScene{};
        m_images.clear();
        m_scene.reset();
        m_triangle_stage.m_instances.clear();
        return first_err;
    }

    std::error_code ApplicationEditor::submitSceneInstances_() {
        const hal::ProfileScope profile_scope{"App.Editor.Update.SubmitInstances", "Update"};
        // Stage owned instances instead of mutating the pass: the lane
        // replays this payload onto the pass inside executeRenderWork_.
        m_triangle_stage.m_instances.clear();

        const mesh::SceneAsset &scene = *m_scene;

        for (const mesh::SceneInstance &instance: scene.m_instances) {
            if (instance.m_mesh >= scene.m_meshes.size() or instance.m_node >= scene.m_nodes.size()) [[unlikely]] {
                return make_error_code(std::errc::invalid_argument);
            }

            const mesh::StaticMeshAsset &mesh_asset = scene.m_meshes[instance.m_mesh];
            const float4x4 world = scene.m_nodes[instance.m_node].m_world.toMatrix();
            for (std::size_t prim_slot = 0u; prim_slot < mesh_asset.m_primitives.size(); ++prim_slot) {
                Expected<TrianglePass::JoinedInstancePrim> joined = TrianglePass::joinInstancePrim(
                    scene, m_uploaded_scene, instance, prim_slot);
                if (not joined.has_value()) [[unlikely]] {
                    return joined.error();
                }

                if (m_triangle_stage.m_instances.size() == m_triangle_stage.m_instances.capacity()) {
                    deferClientFrame();
                    return {};
                }

                m_triangle_stage.m_instances.push_back(
                    TrianglePass::SubmittedInstance{
                        .m_bag = joined->m_bag, .m_material = joined->m_material, .m_model = world});
            }
        }
        return default_value_v;
    }

    // ------------------------------------------------------------------
    // teardown
    // ------------------------------------------------------------------

    std::error_code ApplicationEditor::shutdown() {
        std::error_code first_err{};
        if (auto *const lane = renderLane()) {
            lane->publishReleasedScene(std::nullopt);
        }

        // Teardown is the inverse of setup. B1' fail-stop first: admission
        // is already stopped and GPU quiescence established (or re-reported)
        // idempotently here — no new frames enter shutdown on this lane.
        // UNKNOWN completion fail-stops BEFORE anything a pending frame may
        // still read is released; the OS reclaims retained objects. Only
        // proven idle or positively-confirmed removal takes the release path
        // below (removal = no_such_device_or_address or a latched-terminal
        // fence). abandon()/notifyDeviceLost() prove nothing by themselves
        // and are never used as proof on the UNKNOWN path. The boundary is
        // log-free (see Application::shutdown): the quiescence error is
        // retained silently so a throw during message formatting cannot
        // escape before the fail-stop below. The catch-all hardens the
        // UNKNOWN boundary itself: no exception between classification and
        // the fail-stop may skip _Exit.
        try {
            if (const std::error_code teardown_err = prepareGpuTeardown_()) {
                if (not first_err) {
                    first_err = teardown_err;
                }
            }
            if (gpuTeardownDisposition() == GpuQuiescence::kUnknown) {
                failStopOnUnknownGpuTeardown_(first_err);
            }
        } catch (...) {
            failStopOnUnknownGpuTeardown_(first_err);
        }
        const bool device_loss_confirmed = gpuTeardownDisposition() == GpuQuiescence::kRemovalConfirmed;
        // P2 teardown order: settle lane packets first (no new lane frame
        // can start afterwards), then release renderer/lane-owned GPU state
        // ON the lane while main-owned triangle GPU state releases on main
        // below (its GpuCaches captured the initializing main thread and
        // reject other threads). The UI service shuts down on main below
        // (ImGui context is client-owned); windows die on main after the
        // base shutdown joins the lane.
        bool lane_releases_done = false;
        if (renderLaneOwnsRenderer_()) {
            // Gated settle: the drain's handoff error is retained and an
            // unacknowledged drain escalates (no release behind outstanding
            // handoff), mirroring the acknowledged-handoff rule below.
            bool drain_acknowledged = false;
            const std::error_code drain_err = renderLane()->drainQueuedFrames(&drain_acknowledged);
            if (drain_err and not first_err) {
                first_err = drain_err;
            }
            if (not drain_acknowledged) {
                failStopOnUnknownGpuTeardown_(
                    drain_err ? drain_err : std::make_error_code(std::errc::operation_canceled));
            }

            // These main-owned packets were never handed to the lane. Release
            // their GPU leases only below positive quiescence and drain proof,
            // while their owning passes and RHI service still exist.
            m_grid_stage = GridPass::GridStagedFrame{};
            m_triangle_stage = TrianglePass::TriangleStagedFrame{};

            std::error_code lane_sync_err{};
            // Acknowledged completion (the lane ran the release) is the
            // only permission to treat its result as an operation error;
            // a handoff failure means the releases may still be pending.
            bool lane_acknowledged = false;
            try {
                auto operation_owner = std::make_unique<RenderLaneOperation>(
                    [this, device_loss_confirmed]() -> std::error_code {
                        std::error_code lane_err{};
                        invalidateReleasedScene_();
                        if (device_loss_confirmed) {
                            PPR_LOG(Editor, warning, "shutdown idle wait failed, confirming device loss", {});
                            getRenderer().notifyDeviceLost();
                            if (m_grid_pass) {
                                PPR_RETAIN_ERROR_ON_FAIL(Editor, lane_err, m_grid_pass->notifyDeviceLost());
                            }
                            if (m_post_process) {
                                PPR_RETAIN_ERROR_ON_FAIL(Editor, lane_err, m_post_process->notifyDeviceLost());
                            }
                            if (m_reconstruction) {
                                PPR_RETAIN_ERROR_ON_FAIL(Editor, lane_err, m_reconstruction->notifyDeviceLost());
                            }
                            // Triangle device-loss notification runs on main
                            // below: its GpuCaches captured the initializing
                            // main thread and reject other threads.
                        }
                        // Triangle scene release runs on main below (scene
                        // handles before triangle caches, while they are
                        // still alive).
                        if (m_grid_pass) {
                            PPR_RETAIN_ERROR_ON_FAIL(Editor, lane_err, m_grid_pass->shutdown());
                        }
                        if (m_post_process) {
                            PPR_RETAIN_ERROR_ON_FAIL(Editor, lane_err, m_post_process->shutdown());
                        }
                        if (m_reconstruction) {
                            PPR_RETAIN_ERROR_ON_FAIL(Editor, lane_err, m_reconstruction->shutdown());
                        }
                        // Triangle shutdown runs on main below, before the
                        // resets and the base shutdown's renderer/RHI release.
                        return lane_err;
                    });

                auto operation_ticket = renderLane()->tryBeginOperation(operation_owner);

                const auto operation_completion = operation_ticket ? renderLane()->waitOperation(*operation_ticket)
                                                                   : Expected<RenderLaneOperationCompletion>{
                                                                         std::unexpected{operation_ticket.error()}};

                lane_acknowledged = operation_completion and operation_completion->m_ran;
                lane_sync_err = operation_completion ? (operation_completion->m_operation_error
                                                               ? operation_completion->m_operation_error
                                                               : operation_completion->m_transport_error)
                                                     : operation_completion.error();
            } catch (...) {
                lane_sync_err = std::make_error_code(std::errc::state_not_recoverable);
            }
            // UNKNOWN retain-and-fail-stop, log-free and BEFORE any
            // PPR_RETAIN_ERROR_ON_FAIL(message()-allocating) diagnostic and
            // BEFORE dependent destruction: an incomplete lane handoff (or
            // a lane whose terminal error latched without a confirmed
            // removal behind it) means the lane may still hold borrowed
            // captures — never reset passes/scene/services behind live work.
            // Process-level fail-stop, as in Application::shutdown's UNKNOWN
            // route. Owners are retained (no reset runs) for the OS.
            if (not lane_acknowledged) {
                failStopOnUnknownGpuTeardown_(lane_sync_err);
            }
            // Completed handoff: the release operation's error follows
            // normal propagation (retained silently — a throwing
            // message() must never escape shutdown).
            if (lane_sync_err and not first_err) {
                first_err = lane_sync_err;
            }
            // A sticky lane terminal is missing proof ONLY when no
            // acknowledged removal stands behind it. After a completed
            // RemovalConfirmed handoff the same latch is the proof itself —
            // preserve the confirmed removal, never reinterpret it as UNKNOWN.
            if (const std::error_code terminal = renderLane()->terminalError()) {
                if (not device_loss_confirmed) {
                    failStopOnUnknownGpuTeardown_(terminal);
                }
            }
            // Main-side triangle teardown (main-owned GpuCaches affinity:
            // the pass caches captured the initializing main thread at
            // Editor.cpp:221-222 and reject other threads, so quiescence
            // above permits the release here — it never migrates ownership
            // to the lane). Release scene handles before triangle caches;
            // finish before the base shutdown releases renderer/RHI below.
            // No further triangle work is admitted after. Each stage retains
            // the first error and continues independent cleanup; no
            // exception escapes past the resets and the base shutdown's
            // stop/join. UNKNOWN/unacknowledged fail-stop above is preserved
            // (failStopOnUnknownGpuTeardown_ never returns); ordinary
            // operation errors propagate via retain only.
            try {
                if (device_loss_confirmed and m_triangle_pass) {
                    PPR_RETAIN_ERROR_ON_FAIL(Editor, first_err, m_triangle_pass->notifyDeviceLost());
                }
            } catch (const std::bad_alloc &) {
                hal::fatalExit("allocation-failure");
            } catch (...) {
                if (not first_err) {
                    first_err = std::make_error_code(std::errc::state_not_recoverable);
                }
            }
            try {
                if (m_scene.has_value() and m_triangle_pass) {
                    PPR_RETAIN_ERROR_ON_FAIL(Editor, first_err, m_triangle_pass->releaseScene(m_uploaded_scene));
                }
            } catch (const std::bad_alloc &) {
                hal::fatalExit("allocation-failure");
            } catch (...) {
                if (not first_err) {
                    first_err = std::make_error_code(std::errc::state_not_recoverable);
                }
            }
            try {
                if (m_triangle_pass) {
                    PPR_RETAIN_ERROR_ON_FAIL(Editor, first_err, m_triangle_pass->shutdown());
                }
            } catch (const std::bad_alloc &) {
                hal::fatalExit("allocation-failure");
            } catch (...) {
                if (not first_err) {
                    first_err = std::make_error_code(std::errc::state_not_recoverable);
                }
            }
            // CPU-side scene clear on main; the guarded blocks below observe
            // the resets and skip (no double release).
            m_uploaded_scene = TrianglePass::UploadedScene{};
            m_images.clear();
            m_scene.reset();
            if (m_triangle_pass) {
                m_triangle_pass->clearInstances();
            }
            m_grid_pass.reset();
            m_post_process.reset();
            m_reconstruction.reset();
            releaseStageTargets_();
            m_triangle_pass.reset();
            lane_releases_done = true;
        }

        if (not lane_releases_done) {
            // Inline has no queued lane packets. The positive quiescence guard
            // above likewise precedes release of unconsumed main-side stages.
            m_grid_stage = GridPass::GridStagedFrame{};
            m_triangle_stage = TrianglePass::TriangleStagedFrame{};
        }

        if (device_loss_confirmed and not lane_releases_done and not renderLaneOwnsRenderer_()) {
            PPR_LOG(Editor, warning, "shutdown idle wait failed, confirming device loss", {});
            getRenderer().notifyDeviceLost();
            if (m_grid_pass) {
                PPR_RETAIN_ERROR_ON_FAIL(Editor, first_err, m_grid_pass->notifyDeviceLost());
            }
            if (m_post_process) {
                PPR_RETAIN_ERROR_ON_FAIL(Editor, first_err, m_post_process->notifyDeviceLost());
            }
            if (m_reconstruction) {
                PPR_RETAIN_ERROR_ON_FAIL(Editor, first_err, m_reconstruction->notifyDeviceLost());
            }
            if (m_triangle_pass) {
                PPR_RETAIN_ERROR_ON_FAIL(Editor, first_err, m_triangle_pass->notifyDeviceLost());
            }
        }

        // Release scene GPU handles while the pass caches are still alive,
        // before the §2.4 pass shutdown below. Skipped when the lane already
        // released them above (resets make every guard below a no-op).
        if (m_scene.has_value() and not lane_releases_done) {
            PPR_RETAIN_ERROR_ON_FAIL(Editor, first_err, unloadScene());
        }
        noteTeardownStage_("scene");

        // Detach detector first so no callback fires during teardown.
        m_device_disconnected_handle.reset();

        if (m_camera_controller) {
            m_camera_controller->resetInputState();
        }

        if (m_input_background_latch) {
            if (m_input_latch_initialized) {
                PPR_RETAIN_ERROR_ON_FAIL(
                    Editor, first_err, m_input_background_latch->shutdown(m_main_input_context->m_context));
                m_input_latch_initialized = false;
            }
            m_input_background_latch.reset();
        }

        if (m_ui_service) {
            ServicesStore &app_services = getServices();
            if (not app_services.erase(*m_ui_service)) {
                PPR_LOG(Editor, warning, "ui service was not registered");
            }

            // Frontend/GPU split (client-owned frontend stays on main):
            // detach the input listener + consume gating on main first, so
            // no client callback fires while the worker releases GPU state;
            // release GPU objects on the owner lane after quiescence (the
            // acknowledged handoff is the only permission to treat the
            // result as an operation error); destroy the live ImGui context
            // on main last. Quiescence permits the GPU release — it never
            // migrates frontend destruction to the worker.
            PPR_RETAIN_ERROR_ON_FAIL(Editor, first_err, shutdownImGuiFrontendDetachedOnMain(*m_ui_service));
            if (renderLaneOwnsRenderer_()) {
                std::error_code ui_err{};
                bool ui_acknowledged = false;
                try {
                    auto operation_owner = std::make_unique<RenderLaneOperation>(
                        [this]() -> std::error_code { return releaseImGuiGpuResourcesOnOwnerLane(*m_ui_service); });

                    auto operation_ticket = renderLane()->tryBeginOperation(operation_owner);

                    const auto operation_completion = operation_ticket ? renderLane()->waitOperation(*operation_ticket)
                                                                       : Expected<RenderLaneOperationCompletion>{
                                                                             std::unexpected{operation_ticket.error()}};

                    ui_acknowledged = operation_completion and operation_completion->m_ran;
                    ui_err = operation_completion
                                 ? (operation_completion->m_operation_error ? operation_completion->m_operation_error
                                                                            : operation_completion->m_transport_error)
                                 : operation_completion.error();
                } catch (...) {
                    ui_err = std::make_error_code(std::errc::state_not_recoverable);
                }
                // Incomplete handoff → retain the owner (no reset below) and
                // fail-stop; a completed release's error propagates.
                // Dependent destruction (context destroy + reset below)
                // runs only after this acknowledgement.
                if (not ui_acknowledged) {
                    failStopOnUnknownGpuTeardown_(ui_err);
                }
                if (ui_err and not first_err) {
                    first_err = ui_err;
                }
                PPR_RETAIN_ERROR_ON_FAIL(Editor, first_err, shutdownImGuiFrontendContextOnMain(*m_ui_service));
            } else {
                PPR_RETAIN_ERROR_ON_FAIL(Editor, first_err, releaseImGuiGpuResourcesOnOwnerLane(*m_ui_service));
                PPR_RETAIN_ERROR_ON_FAIL(Editor, first_err, shutdownImGuiFrontendContextOnMain(*m_ui_service));
            }
            m_ui_service.reset();
        }
        noteTeardownStage_("ui");

        if (m_grid_pass and not lane_releases_done) {
            PPR_RETAIN_ERROR_ON_FAIL(Editor, first_err, m_grid_pass->shutdown());
            m_grid_pass.reset();
        }

        if (m_post_process and not lane_releases_done) {
            PPR_RETAIN_ERROR_ON_FAIL(Editor, first_err, m_post_process->shutdown());
            m_post_process.reset();
        }

        if (m_reconstruction and not lane_releases_done) {
            PPR_RETAIN_ERROR_ON_FAIL(Editor, first_err, m_reconstruction->shutdown());
            m_reconstruction.reset();
        }

        releaseStageTargets_();

        if (m_triangle_pass and not lane_releases_done) {
            PPR_RETAIN_ERROR_ON_FAIL(Editor, first_err, m_triangle_pass->shutdown());
            m_triangle_pass.reset();
        }

        // The captured lane/inline RHI service is detached on every path:
        // the engine tears the service down below and the safe_ptr must not
        // outlive it on the inline route either.
        m_lane_rhi_service.reset();
        m_lane_shader_service.reset();

        safe_ptr<Window> main_window{};
        if (m_main_input_context) {
            // Discard pump-collected input records BEFORE destroying the input
            // context they observe. A throwing dispatch already releases its
            // own records via the batch guard, but never-dispatched records
            // would otherwise strand safe_ptr observers across this
            // context's destruction (GlfwInput::shutdown clears the batch
            // only later, via Application::shutdown below).
            if (const safe_ptr<IInputService> input_service = getPlatform().getInputService()) {
                if (GlfwInput *const glfw_inputs = dynamic_cast<GlfwInput *>(input_service.get())) {
                    glfw_inputs->m_native_batch.clear();
                }
            }

            main_window = m_main_input_context->m_window;

            PPR_RETAIN_ERROR_ON_FAIL(Editor, first_err, m_main_input_context->shutdown());

            m_main_input_context->m_context.clearInputListeners();
            m_main_input_context.reset();
        }

        if (m_main_viewport) {
            PPR_ASSERT(main_window == &m_main_viewport->getWindow());
            m_main_viewport.reset();
        }

        if (main_window) {
            // Drop blur subscription alongside detector detach.
            main_window->m_when_focused.reset();

            // Release the surface while the renderer still owns the queue;
            // the window handle dies in destroyWindow below. Skipped after
            // confirmed loss: notifyDeviceLost above already released every
            // surface without touching the device. On the lane the release
            // runs there (by handle — the live Window is never touched off
            // main); inline it runs here directly.
            if (not device_loss_confirmed) {
                if (renderLaneOwnsRenderer_()) {
                    const WindowHandle doomed_handle = main_window->m_handle;
                    std::error_code surface_err{};
                    bool surface_acknowledged = false;
                    try {
                        auto operation_owner = std::make_unique<RenderLaneOperation>(
                            [this, doomed_handle]() -> std::error_code {
                                // A live window need not have presented yet;
                                // the Renderer creates its surface lazily.
                                if (getRenderer().surfaceGenerationFor(doomed_handle) == kSurfaceGenerationNone) {
                                    return {};
                                }

                                return getRenderer().destroyWindowSurface(doomed_handle);
                            });

                        auto operation_ticket = renderLane()->tryBeginOperation(operation_owner);

                        const auto operation_completion = operation_ticket
                                                              ? renderLane()->waitOperation(*operation_ticket)
                                                              : Expected<RenderLaneOperationCompletion>{
                                                                    std::unexpected{operation_ticket.error()}};

                        surface_acknowledged = operation_completion and operation_completion->m_ran;
                        surface_err = operation_completion ? (operation_completion->m_operation_error
                                                                     ? operation_completion->m_operation_error
                                                                     : operation_completion->m_transport_error)
                                                           : operation_completion.error();
                    } catch (...) {
                        surface_err = std::make_error_code(std::errc::state_not_recoverable);
                    }
                    // Incomplete handoff → retain the window/renderer (no
                    // destroyWindow/reset below) and fail-stop BEFORE the
                    // window destruction; a completed release's error
                    // propagates normally.
                    if (not surface_acknowledged) {
                        failStopOnUnknownGpuTeardown_(surface_err);
                    }
                    if (surface_err and not first_err) {
                        first_err = surface_err;
                    }
                } else if (getRenderer().surfaceGenerationFor(main_window->m_handle) != kSurfaceGenerationNone) {
                    PPR_RETAIN_ERROR_ON_FAIL(Editor, first_err, getRenderer().destroyWindowSurface(*main_window));
                }
            }

            IWindowService &window_service = *getPlatform().getWindowService();
            std::ignore = window_service.setMainWindow(nullptr);
            PPR_RETAIN_ERROR_ON_FAIL(Editor, first_err, window_service.destroyWindow(std::move(main_window)));
        }

        if (m_player) {
            m_player->getListener().clearInputMappings();
            m_player->clearFrameMessages();
        }

        m_camera_input_mapping.reset();
        m_camera_controller.reset();
        m_camera.reset();

        PPR_RETAIN_ERROR_ON_FAIL(Editor, first_err, Application::shutdown());
        return first_err;
    }

    // ------------------------------------------------------------------
    // frame update and settlement
    // ------------------------------------------------------------------

    void ApplicationEditor::onMainWindowFocused_([[maybe_unused]] const Window &window, const bool focused) {
        setBackgroundPriority(backgroundThrottleWanted_(focused));

        if (not focused) {
            // Session reset (Routing latch) is separate from motion reset (controller).
            if (m_input_background_latch) {
                m_input_background_latch->resetInputState();
            }

            if (m_camera_controller) {
                m_camera_controller->resetInputState();
            }
        }
    }

    bool ApplicationEditor::backgroundThrottleWanted_(const bool focused) const noexcept {
        // Raw focus loss only: the legacy opt-out and
        // display.throttle_unfocused apply centrally in
        // Application::getTargetFrameTime/displayView, so enabling
        // throttling while already blurred takes effect without another
        // focus event.
        return not focused;
    }

    std::error_code ApplicationEditor::update(TimeSpan dt) {
        const hal::ProfileScope scope{"App.Editor.Update"};
        if (m_observe_work) {
            m_client_work_start = frameWorkCounts();
        }

        if (not m_main_viewport) [[unlikely]] {
            return make_error_code(std::errc::not_connected);
        }

        PPR_RETURN_ERROR_ON_FAIL(Editor, Application::update(dt));

        m_main_viewport->updateFromWindow();

        m_camera->updateModel(dt, *m_camera_controller, m_main_viewport->getViewport());

        // B2' single admission gate: run() already probed BEFORE this whole
        // virtual stage (busy frames never reach update), so the packet is
        // always built here. The Renderer re-checks admission at submit time
        // as the defensive enforcement backstop (quarantine/terminal
        // included); capacity-busy there retires as a dropped frame in the
        // execute step, never an app failure.

        // P0 serial-explicit build-packet stage (same thread): copy the
        // camera snapshot, viewport (+ revision), and window metadata into
        // owned packet storage BEFORE pass staging. Owner-lane pass updates
        // consume the packet-owned snapshot — never the live camera — so a
        // post-capture producer mutation cannot alter render preparation.
        {
            const hal::ProfileScope scope_frame_packet{"PPR.Frame.BuildPacket"};
            m_frame_packet = makeFramePacket(
                getFrameIndex(), dt, getTimerManager().getTotalElapsed(), m_camera->getSnapshot(),
                m_main_viewport->getViewport(), m_main_viewport->getViewportRevision(), m_main_viewport->getWindow(),
                false);
            // Generational surface claim at capture: the consume path rejects
            // a stale packet before acquisition. First frame observes
            // kSurfaceGenerationNone (no record yet) and always accepts. On the
            // lane the mirror (fed by lane results) is the hint; the lane
            // re-verifies every claim against the live record at submit — main
            // never touches Renderer state while the lane owns it.
            if (renderLaneOwnsRenderer_()) {
                m_frame_packet->m_surface_generation = laneSurfaceGeneration(m_main_viewport->getWindow().m_handle);
            } else {
                m_frame_packet->m_surface_generation = getRenderer().surfaceGenerationFor(
                    m_main_viewport->getWindow().m_handle);
            }

            // One active-presentation clock at the application boundary. A
            // minimized window has no render target, so its interval never
            // accumulates; rejected attempts keep the value and simply do not
            // commit a pass baseline. No pass reads a clock.
            //
            // Caveat (recorded, not changed): this excludes minimized
            // suspension only. An OS sleep/suspend can still deliver one large
            // dt to the first admitted frame afterwards; suppressing that needs
            // an explicit suspend-aware clock decision at the application
            // boundary, which is outside this task.
            if (hasRenderTarget(*m_frame_packet)) {
                m_active_elapsed += dt;
            }
            m_frame_packet->m_active_elapsed = m_active_elapsed;

            // Screen-history reset identity: only a frame whose capture observed
            // a camera cut advances it, so a rejected cut frame leaves the next
            // frame on the same reset generation.
            if (m_frame_packet->m_camera.m_has_camera_cut) {
                ++m_camera_cut_generation;
            }
            m_frame_packet->m_render_camera_cut = m_camera_cut_generation;
            if (auto *const trace = frameTrace()) {
                FrameTraceEvent event{.m_event = "request", .m_phase = "camera"};
                event.stamp(*m_frame_packet);
                trace->main(event);
            }
        }

        // P2 pass-affinity: pass mutations run ON the owner lane (worker
        // or inline) inside executeRenderWork_ via the owned staged
        // payloads — the client only builds the owned payload here and
        // never touches pass state (m_camera_view / m_submitted_tiles /
        // m_submitted_instances / tile caches).
        if (m_scene.has_value()) {
            PPR_RETURN_ERROR_ON_FAIL(Editor, submitSceneInstances_());
        } else {
            // No scene: the staging payload is empty so the lane replay
            // clears the per-frame instance list, mirroring the old
            // clearInstances-on-unload edge.
            m_triangle_stage.m_instances.clear();
        }

        if (m_ui_service) [[likely]] {
            PPR_RETURN_ERROR_ON_FAIL(Editor, m_ui_service->update(dt, *m_main_viewport));
        }

        PPR_ASSERT(m_frame_packet.has_value());
        return default_value_v;
    }

    std::error_code ApplicationEditor::render() {
        const hal::ProfileScope scope{"App.Editor.Render"};
        PPR_RETURN_ERROR_ON_FAIL(Editor, Application::render());

        // P0 serial-explicit consume: single-use packet owned by this frame.
        // A missing packet means update() never staged one (fail closed).
        if (not m_frame_packet) [[unlikely]] {
            return make_error_code(std::errc::not_connected);
        }
        FramePacket packet = std::move(*m_frame_packet);
        m_frame_packet.reset();
        return submitRenderWork_(std::move(packet));
    }

    std::error_code ApplicationEditor::requestFrameCapture() {
        PPR_RETURN_ERROR_ON_FAIL(
            Editor, surfaceReadbackEnabled() and not m_frame_capture_armed
                        ? std::error_code{}
                        : std::make_error_code(std::errc::operation_not_permitted));
        PPR_RETURN_ERROR_ON_FAIL(
            Editor, m_frame_capture_sequence != std::numeric_limits<u64>::max()
                        ? std::error_code{}
                        : std::make_error_code(std::errc::value_too_large));

        ++m_frame_capture_sequence;
        m_frame_capture_armed = true;
        m_frame_capture_requested = true;
        return {};
    }

    std::error_code ApplicationEditor::rearmFrameCapture() {
        PPR_RETURN_ERROR_ON_FAIL(
            Editor, m_frame_capture_success_sequence == m_frame_capture_sequence
                        ? std::error_code{}
                        : std::make_error_code(std::errc::operation_not_permitted));

        return rearmSettledFrameCapture(m_frame_capture_sequence);
    }

    std::error_code ApplicationEditor::rearmSettledFrameCapture(const u64 sequence) {
        PPR_RETURN_ERROR_ON_FAIL(
            Editor, m_frame_capture_armed and
                            not m_frame_capture_requested and
                            sequence != 0u and
                            sequence == m_frame_capture_sequence
                        ? std::error_code{}
                        : std::make_error_code(std::errc::operation_not_permitted));

        m_frame_capture_armed = false;
        return {};
    }

    void ApplicationEditor::onLaneFrameConsumed_(const RenderFrameResult &result) {
        // Chain the base settlement contract first: reconciles the
        // construction-reservation credit against the lane's settlement.
        // A stale result (foreign epoch) never reaches diagnostics or edit
        // acks: the consumption slot that fell out of order was for ANOTHER
        // run, so validating it against the current packet would cross-wire.
        // GPU retirement stays the fence/ledger's milestone, never this hook:
        // the consumption ack says the WORLD EDIT applied; it does NOT say
        // the GPU finished, nor release a GPU-pending construction credit.
        // A stale result (foreign epoch) neither releases a credit in the
        // base hook nor acks world edits/mirrors here: the settlement
        // belongs to another run, and nothing it posted is applies here.
        if (result.m_reservation_epoch != 0u and result.m_reservation_epoch != reservationEpoch_()) {
            return;
        }

        Application::onLaneFrameConsumed_(result);
        if (auto *const trace = frameTrace();
            trace and result.m_presented and not result.m_error and not result.m_dropped) {
            trace->main({
                .m_event = "observed",
                .m_phase = "completion",
                .m_mode = result.m_presented_reconstruction ? "picture" : "surface_only",
                .m_frame = result.m_frame_id,
                .m_generation = result.m_surface_generation,
                .m_revision = displayController().resolved().m_revision,
                .m_boundary = result.m_world_boundary.value_or(WorldBoundary{}),
                .m_fence = result.m_stages[kRenderStagePresent].m_submission,
            });
        }

        if (result.m_drop_reason != ERenderFrameDrop::none) {
            ++m_diagnostics.m_drops[static_cast<std::size_t>(result.m_drop_reason)];
        }

        if (result.m_slab_attempt) {
            const auto &attempt = *result.m_slab_attempt;
            ++m_diagnostics.m_slab_attempts;
            m_diagnostics.m_attempted_slab_work += attempt.m_work;
            if (attempt.m_submission != kFenceValueNone) {
                ++m_diagnostics.m_slab_submits;
                m_diagnostics.m_submitted_slab_work += attempt.m_work;
            }
        }

        for (const auto &retired: std::span{result.m_retired_slabs}.first(result.m_retired_slab_count)) {
            ++m_diagnostics.m_slab_retirements;
            m_diagnostics.m_retired_slab_work += retired.m_work;
        }

        if (result.m_accepted_upsampling.has_value()) {
            m_msaa_committed = *result.m_accepted_upsampling;
        }

        if (result.m_surface_capture_attempted and result.m_surface_capture_sequence == m_frame_capture_sequence) {
            m_frame_capture_requested = false;

            if (result.m_presented and
                not result.m_dropped and
                not result.m_error and
                not result.m_sweep_error and
                not result.m_surface_capture_error and
                not result.m_submit_possibly_executed and
                result.m_submit_value != kFenceValueNone and
                result.m_surface_pixels and
                result.m_surface_pixels->m_submission == result.m_submit_value) {
                m_frame_capture_success_sequence = result.m_surface_capture_sequence;
            }
        }

        if (result.m_grid_observations) {
            m_diagnostics.m_grid_observations = result.m_grid_observations;
        }

        m_diagnostics.m_grid_staged_tiles = result.m_grid_staged_tiles;
        m_diagnostics.m_grid_cached_tiles = result.m_grid_cached_tiles;
        m_diagnostics.m_last_sweep_error = result.m_sweep_error;
        m_diagnostics.m_ui_font_version_applied = result.m_ui_font_version_applied;
        m_diagnostics.m_last_submit_value = result.m_submit_value;
    }

    // ------------------------------------------------------------------
    // stage settlement
    // ------------------------------------------------------------------
    void ApplicationEditor::discardUnsubmittedStages_() noexcept {
        if (m_grid_pass) {
            m_grid_pass->discardWorldLightingUnsubmitted();
            m_grid_pass->discardUnsubmittedParticles();
            m_grid_pass->discardUnsubmittedSlab();
        }
        if (m_reconstruction) {
            m_reconstruction->discardUnsubmitted();
        }
        if (m_post_process) {
            m_post_process->discardUnsubmitted();
        }
    }

    u64 ApplicationEditor::settleSceneStage_(
        RenderFrameResult &out, const FenceCompletionValue before, const std::error_code error) noexcept {
        RenderStageResult &stage = out.m_stages[kRenderStageScene];
        stage.m_error = error;
        stage.m_settlement = FrameSettlement::kRejected;

        // Off-thread (affinity) rejection is invocation-local: the Renderer
        // leaves owner-confined settlement untouched, so classify from the
        // returned error and never consult the member fate.
        if (error == std::make_error_code(std::errc::operation_not_permitted)) {
            discardUnsubmittedStages_();
            return 0u;
        }

        Renderer &renderer = getRenderer();
        const FenceCompletionValue after = renderer.lastSubmittedFenceValue();
        const FrameSettlement fate = renderer.lastSubmitSettlement();
        if (fate == FrameSettlement::kSubmitted and after != kFenceValueNone and after > before) {
            // Confirmed acceptance: commit A's state exactly once. Publication
            // consumers stamp the same value; the reconstruction pins the
            // scene writer even if B is rejected.
            stage.m_submission = after;
            stage.m_settlement = FrameSettlement::kSubmitted;
            m_grid_pass->notifyFrameSubmitted(after, out.m_scene_source == EFrameSceneSource::released_ab);
            m_triangle_pass->notifyFrameSubmitted(after);
            m_grid_pass->notifyWorldLightingSubmitted(after);
            return m_reconstruction->notifySceneSubmitted(after);
        }

        if (fate == FrameSettlement::kSubmitFailed) {
            // Possibly executed: admission stops and dependent GPU storage is
            // quarantined. No retry, no in-place rollback, no discard.
            stage.m_settlement = FrameSettlement::kSubmitFailed;
            out.m_submit_possibly_executed = true;
            m_reconstruction->stopAdmission();
            return 0u;
        }

        // Definite pre-submit rejection: nothing for this stage is committed.
        discardUnsubmittedStages_();
        return 0u;
    }

    void ApplicationEditor::settleResolveStage_(
        RenderFrameResult &out, const FenceCompletionValue before, const std::error_code error,
        PostProcessPass::PictureSource source) noexcept {
        RenderStageResult &stage = out.m_stages[kRenderStageResolve];
        stage.m_error = error;
        stage.m_settlement = FrameSettlement::kRejected;
        if (m_reconstruction) {
            // A rejected/not-attempted B commits nothing: report the accepted
            // history role and explicitly clear the frame-local reset fact.
            out.m_reconstruction = m_reconstruction->historyStamp();
            out.m_reconstruction->m_frame = out.m_frame_id;
            out.m_reconstruction->m_reset = false;
        }

        if (error == std::make_error_code(std::errc::operation_not_permitted)) {
            m_reconstruction->discardUnsubmitted(source.m_presentation_serial);
            m_post_process->discardUnsubmitted();
            return;
        }

        Renderer &renderer = getRenderer();
        const FenceCompletionValue after = renderer.lastSubmittedFenceValue();
        const FrameSettlement fate = renderer.lastSubmitSettlement();
        if (fate == FrameSettlement::kSubmitted and after != kFenceValueNone and after > before) {
            // Confirmed acceptance: the written history role/camera/phase and
            // the exposure role/active-time baseline commit together exactly
            // once. A's commits above remain untouched.
            stage.m_submission = after;
            stage.m_settlement = FrameSettlement::kSubmitted;
            m_reconstruction->notifySubmitted(after, source.m_presentation_serial);
            out.m_accepted_upsampling = m_reconstruction->committedUpsampling();
            out.m_reconstruction = m_reconstruction->historyStamp();
            out.m_reconstruction->m_frame = out.m_frame_id;

            source.m_history = *out.m_reconstruction;
            source.m_key.m_upsampling = *out.m_accepted_upsampling;
            m_post_process->notifySubmitted(after, source);
            return;
        }

        if (fate == FrameSettlement::kSubmitFailed) {
            stage.m_settlement = FrameSettlement::kSubmitFailed;
            out.m_submit_possibly_executed = true;
            m_reconstruction->stopAdmission();
            return;
        }

        // Rejected B keeps A's commits and the previous screen-history role,
        // camera, phase and exposure baseline. Only the pending resolution is
        // discarded; A's scene fence continues to protect its attachments.
        m_reconstruction->discardUnsubmitted(source.m_presentation_serial);
        m_post_process->discardUnsubmitted();
    }

    void ApplicationEditor::settlePresentStage_(
        RenderFrameResult &out, const FenceCompletionValue before, const std::error_code error) noexcept {
        RenderStageResult &stage = out.m_stages[kRenderStagePresent];
        stage.m_error = error;
        stage.m_settlement = FrameSettlement::kRejected;

        if (error == std::make_error_code(std::errc::operation_not_permitted)) {
            return;
        }

        Renderer &renderer = getRenderer();
        const FenceCompletionValue after = renderer.lastSubmittedFenceValue();
        const FrameSettlement fate = renderer.lastSubmitSettlement();
        if (fate == FrameSettlement::kSubmitted and after != kFenceValueNone and after > before) {
            stage.m_submission = after;
            stage.m_settlement = FrameSettlement::kSubmitted;
            if (auto *fence_aware = dynamic_cast<IFenceAwareUiService *>(m_ui_service.get())) {
                fence_aware->notifyFrameSubmitted(after);
            }
            return;
        }

        if (fate == FrameSettlement::kSubmitFailed) {
            stage.m_settlement = FrameSettlement::kSubmitFailed;
            out.m_submit_possibly_executed = true;
            m_reconstruction->stopAdmission();
        }
    }

    // ------------------------------------------------------------------
    // lane submission and execution
    // ------------------------------------------------------------------

    WorldBoundary ApplicationEditor::editorBoundary_() const noexcept {
        return {
            m_editor_device_owner, m_editor_world_incarnation.load(std::memory_order_acquire), 0u,
            EWorldBoundaryPhase::initial};
    }

    WorldOffer ApplicationEditor::sealedWorldOffer(const WorldUpdateTicket &writer) noexcept {
        const auto scope = writer.m_source.scope();
        if (renderLaneOwnsRenderer_()) {
            if (const auto permit = renderLane()->releasedRedrawPermit(writer)) {
                return {scope, *permit};
            }
        } else if (const auto stamp = m_grid_pass->releasedSceneStamp(); stamp and stamp->matches(writer.m_source)) {
            return {scope, ReleasedRedrawPermit{*stamp, writer}};
        }

        return {scope, PictureReadOnly{}};
    }

    void ApplicationEditor::buildRenderRequest_(RenderFrameRequest &request, FramePacket packet) {
        const StagingSlotLease slot{reservationEpoch_(), packet.m_frame_id};
        auto &grid = request.m_grid_stage;

        if (liveInput(m_grid_stage.m_offer)) {
            std::swap(grid, m_grid_stage);
            auto *const world = std::get_if<WorldOffer>(&grid.m_offer);
            auto *const live = std::get_if<LiveInputPermit>(&world->m_access);
            if (world->m_scope == WorldScope{} and live->m_boundary == WorldBoundary{}) {
                *world = WorldOffer::live(editorBoundary_(), slot);
            } else {
                live->m_slot = slot;
            }

            std::swap(request.m_triangle_stage, m_triangle_stage);
            request.m_coverage_revision = std::exchange(m_grid_coverage_revision, std::nullopt);
        } else {
            grid.m_offer = m_grid_stage.m_offer;
            m_grid_stage.resetForReuse();
            m_triangle_stage.m_instances.clear();
            m_grid_coverage_revision.reset();
            request.m_coverage_revision.reset();
        }

        request.m_observe_grid = m_observe_grid;
        request.m_observe_work = m_observe_work;
        request.m_capture_final_frame = m_frame_capture_requested and m_frame_capture_eligible;
        request.m_post = m_post_settings;
        request.m_pixel_scale = m_pixel_scale;
        request.m_inspection = m_inspection;
        request.m_sky_hour = m_sky_hour;
        request.m_cell_size_m = m_cell_size_m;
        request.m_lighting = m_lighting;
        request.m_scene = m_scene_visibility;
        request.m_msaa_upsampling = m_msaa_upsampling;

        request.m_packet.emplace(std::move(packet));
        request.m_reservation_epoch = slot.m_epoch;
        request.m_reservation_frame_id = slot.m_frame_id;
        request.m_surface_capture_sequence = m_frame_capture_sequence;
    }

    std::error_code ApplicationEditor::submitRenderWork_(FramePacket packet) {
        // CLIENT lane (main): detach the UI frame, then hand the owned
        // packet to the worker — or run it inline when no lane owns the
        // Renderer. Either way the same execute step runs exactly once.
        if (not m_ui_service) [[unlikely]] {
            PPR_RETURN_ERROR_ON_FAIL(Editor, make_error_code(std::errc::not_connected));
        }

        // Complete the frontend frame even when minimization or a display
        // transition leaves no render target. The next update starts a new
        // ImGui frame regardless of whether this packet can reach the GPU.
        const auto client_start = std::exchange(m_client_work_start, std::nullopt);
        const bool worker = renderLaneOwnsRenderer_();
        ERenderFrameDrop slot_drop{};
        auto handle = worker ? renderLane()->reserveFrame(&slot_drop) : m_inline_frame_slots.reserve(&slot_drop);
        auto &detached = handle ? handle->request().m_ui : m_discarded_ui;
        detached.m_frame_id = packet.m_frame_id;
        const auto ui_error = m_ui_service->buildDetachedUiFrame(detached);
        const bool ui_deferred = ui_error == std::errc::no_buffer_space;
        const bool client_deferred = std::exchange(m_client_frame_deferred, false);
        if (ui_deferred and handle) {
            m_ui_capacity.include(detached.m_required);
            m_ui_capacity_pending = true;
            requestFrameAdmissionWake();
        } else if (not ui_deferred) {
            PPR_RETURN_ERROR_ON_FAIL(Editor, ui_error);
        }

        RenderFrameResult result{};
        const u64 frame_id = packet.m_frame_id;
        result.m_frame_id = frame_id;
        result.m_reservation_epoch = reservationEpoch_();
        result.m_reservation_frame_id = frame_id;
        if (not handle) {
            if (liveInput(m_grid_stage.m_offer)) {
                result.m_grid_reset_caches = m_grid_stage.m_reset_caches;
                result.m_grid_full_refresh = m_grid_stage.m_full_refresh;
                result.m_grid_ack_seed = m_grid_stage.m_ack_seed;
            }

            result.m_dropped = true;
            result.m_drop_reason = slot_drop;
            onLaneFrameConsumed_(result);
            return {};
        }

        const bool has_target = hasRenderTarget(packet);
        const auto offered = m_grid_stage.m_offer;
        auto &request = handle->request();
        buildRenderRequest_(request, std::move(packet));
        request.m_client_work = client_start ? frameWorkCounts() - *client_start : FrameWorkCounts{};

        stampFrameGridIntent(request, result);

        if (not has_target or ui_deferred or client_deferred) {
            result.m_dropped = true;
            if (ui_deferred or client_deferred) {
                result.m_drop_reason = ERenderFrameDrop::client_capacity;
            }

            result.m_receipt = std::move(*handle).finish();
            onLaneFrameConsumed_(result);
            return {};
        }

        if (worker) {
            if (const std::error_code submit_err = renderLane()->submitFrame(*handle, &result.m_drop_reason)) {
                result.m_dropped = true;
                if (submit_err == std::make_error_code(std::errc::device_or_resource_busy)) {
                    if (liveInput(offered)) {
                        std::swap(request.m_grid_stage, m_grid_stage);
                        std::swap(request.m_triangle_stage, m_triangle_stage);
                        m_grid_stage.m_offer = offered;
                        m_grid_coverage_revision = request.m_coverage_revision;
                    }

                    if (result.m_drop_reason == ERenderFrameDrop::queue_full and
                        (++m_lane_dropped_frames % 60u) == 1u) {
                        PPR_LOG(
                            Editor, info, "dropping frame on full render transport",
                            {
                                {"frame", frame_id},
                                {"dropped", m_lane_dropped_frames},
                            });
                    }
                    onLaneFrameConsumed_(result);
                    if (result.m_drop_reason == ERenderFrameDrop::queue_full) {
                        waitForAdmissionHint_();
                    }

                    return default_value_v;
                }
                // Non-busy transport failure (lane closed / cancelled): the
                // slot never settles through the lane, so fire the same
                // never-applied settlement here — no silent loss of the
                // armed flags or the ack manifest — then surface the error.
                result.m_error = submit_err;
                result.m_receipt = std::move(*handle).finish();
                onLaneFrameConsumed_(result);
                PPR_RETURN_ERROR_ON_FAIL(Editor, submit_err);
            }
            // Successful transport handoff: the record's queued half owns
            // the frame until its GPU submission settles. Definitely
            // unsubmitted transport outcomes never park here.
            noteReservationQueued_(frame_id);
            return default_value_v;
        }

        std::error_code inline_err{};
        if (auto *const trace = frameTrace()) {
            auto event = tracePacket(request, "admission", "inline");
            event.m_reason = "accepted";
            trace->main(event);
        }

        try {
            const auto started = observationClock().now();
            PPR_DEFER {
                result.m_execution_sample.emplace(
                    RenderExecutionSample{frame_id, {}, observationClock().now() - started});
            };
            inline_err = executeRenderWork_(request, result);
        } catch (const std::bad_alloc &) {
            throw; // The run boundary drains accepted work before fatal propagation.
        } catch (...) {
            inline_err = std::make_error_code(std::errc::state_not_recoverable);
        }

        result.m_error = inline_err;
        // The inline route settles the same owned result the lane would post:
        // its aggregate value and per-stage outcomes are already final in
        // `m_stages`. Any future inline settlement must consume the stage
        // record, not reintroduce a single-submission assumption here.
        m_diagnostics.m_grid_staged_tiles = result.m_grid_staged_tiles;
        m_diagnostics.m_grid_cached_tiles = result.m_grid_cached_tiles;
        m_diagnostics.m_last_sweep_error = result.m_sweep_error;
        m_diagnostics.m_ui_font_version_applied = result.m_ui_font_version_applied;
        m_diagnostics.m_last_submit_value = result.m_submit_value;
        result.m_receipt = std::move(*handle).finish();
        onLaneFrameConsumed_(result);
        PPR_RETURN_ERROR_ON_FAIL(Editor, inline_err);
        return {};
    }

    std::error_code ApplicationEditor::submitGridWorld(std::shared_ptr<const GridWorldCommand> command) {
        PPR_RETURN_ERROR_ON_FAIL(
            Editor, command ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        if (renderLaneOwnsRenderer_()) {
            return renderLane()->requestGridWorld(std::move(command));
        }
        GridWorldResult result{};
        result.m_kind = command->m_kind;
        result.m_sequence = command->m_sequence;
        result.m_job_id = command->m_job_id;
        result.m_world_generation = command->m_world_generation;
        result.m_content_fingerprint = command->m_content_fingerprint;
        result.m_error = executeGridWorld_(*command, result);
        onGridWorldCompleted_(result);
        return {};
    }

    std::error_code ApplicationEditor::executeGridWorld_(const GridWorldCommand &command, GridWorldResult &result) {
        PPR_RETURN_ERROR_ON_FAIL(
            Editor, m_lane_rhi_service.isValid() ? std::error_code{} : std::make_error_code(std::errc::not_connected));

        if (const auto *const lane = renderLane()) {
            PPR_RETURN_ERROR_ON_FAIL(Editor, lane->terminalError());
        }

        const auto admission = getRenderer().checkFrameAdmission();
        if (admission != std::errc::device_or_resource_busy) {
            PPR_RETURN_ERROR_ON_FAIL(Editor, admission);
        }

        const auto completed = getRenderer().completedFenceValue();
        if (command.m_kind != EGridWorldCommand::begin and command.m_kind != EGridWorldCommand::cancel) {
            PPR_RETURN_ERROR_ON_FAIL(
                Editor, m_grid_pass->worldCandidateMatches(
                            command.m_job_id, command.m_world_generation, command.m_content_fingerprint)
                            ? std::error_code{}
                            : std::make_error_code(std::errc::operation_not_permitted));
        }
        switch (command.m_kind) {
            case EGridWorldCommand::begin:
                PPR_RETURN_ERROR_ON_FAIL(
                    Editor, command.m_stage.m_uploads.empty() and
                                    command.m_stage.m_tiles.size() <= GridPass::kGridTileCacheCapacity and
                                    command.m_content_fingerprint == command.m_stage.m_content_fingerprint and
                                    (not command.m_final_batch or command.m_stage.m_tiles.empty())
                                ? std::error_code{}
                                : std::make_error_code(std::errc::invalid_argument));
                if (command.m_stage.m_slab) {
                    PPR_RETURN_ERROR_ON_FAIL(
                        Editor, command.m_final_batch and
                                        command.m_stage.m_slab->m_initial and
                                        command.m_stage.m_ack_seed == command.m_world_generation
                                    ? std::error_code{}
                                    : std::make_error_code(std::errc::invalid_argument));
                }

                if (not m_grid_pass->worldCandidateAdmissionReady(completed)) {
                    // The previous world is still retiring; retain the command and retry.
                    return std::make_error_code(std::errc::device_or_resource_busy);
                }

                PPR_RETURN_ERROR_ON_FAIL(
                    Editor, m_grid_pass->stageWorldCandidate(
                                command.m_job_id, command.m_world_generation, command.m_stage, command.m_final_batch));

                result.m_applied = true;
                return {};
            case EGridWorldCommand::append:
                PPR_RETURN_ERROR_ON_FAIL(
                    Editor, m_grid_pass->appendWorldCandidate(
                                command.m_job_id, command.m_world_generation, command.m_stage.m_uploads,
                                command.m_final_batch));
                result.m_applied = true;
                break;
            case EGridWorldCommand::advance: break;
            case EGridWorldCommand::activate: {
                const auto incarnation = allocateWorldLifetimeId();
                PPR_RETURN_ERROR_ON_FAIL(Editor, incarnation);
                PPR_RETURN_ERROR_ON_FAIL(
                    Editor, m_grid_pass->activateWorldCandidate(
                                command.m_job_id, command.m_world_generation, command.m_content_fingerprint));
                mirrorReleasedScene_();
                m_triangle_pass->invalidateSceneActors();
                m_post_process->invalidateRetainedPicture();
                if (auto *const lane = renderLane()) {
                    lane->setEditorBoundary({m_editor_device_owner, *incarnation, 0u, EWorldBoundaryPhase::initial});
                }

                m_editor_world_incarnation.store(*incarnation, std::memory_order_release);
                result.m_applied = true;
                return {};
            }
            case EGridWorldCommand::cancel: {
                if (not m_grid_pass->worldCandidateMatches(
                        command.m_job_id, command.m_world_generation, command.m_content_fingerprint)) {
                    result.m_applied = false;
                    return {};
                }

                m_grid_pass->cancelWorldCandidate(command.m_job_id);
                result.m_applied = true;
                return {};
            }
            default: PPR_RETURN_ERROR_ON_FAIL(Editor, std::errc::invalid_argument);
        }

        const auto ready = m_grid_pass->advanceWorldCandidate(m_lane_rhi_service->getDevice(), completed);
        PPR_RETURN_ERROR_ON_FAIL(Editor, ready);

        result.m_applied = true;
        result.m_ready = *ready;
        return {};
    }

    // ------------------------------------------------------------------
    // picture request and owner availability
    // ------------------------------------------------------------------

    PostProcessPass::AppliedPictureKey ApplicationEditor::pictureKey_(
        const RenderFrameRequest &request, const PresentationGrid &grid, const SurfaceIdentity surface) noexcept {
        const auto &packet = *request.m_packet;
        PostProcessPass::AppliedPictureKey view{
            .m_surface = surface,
            .m_viewport = packet.m_viewport,
            .m_grid = grid,
            .m_cut = packet.m_render_camera_cut,
            .m_post = request.m_post,
            .m_lighting = PostProcessPass::PictureLighting{request.m_lighting, request.m_sky_hour},
            .m_visibility = request.m_scene,
            .m_upsampling = request.m_msaa_upsampling,
        };

        for (u32 row = 0u; row < 4u; ++row) {
            for (u32 column = 0u; column < 4u; ++column) {
                const u32 index = 4u * row + column;
                view.m_matrices[index] = packet.m_camera.m_view[row][column];
                view.m_matrices[16u + index] = packet.m_camera.m_projection[row][column];
            }
        }

        return view;
    }

    OwnerAvailability ApplicationEditor::pictureAvailability_(const RenderFrameRequest &request) {
        OwnerAvailability available{};
        const auto *const world = std::get_if<WorldOffer>(&request.offer());
        if (not world) {
            return available;
        }

        const auto *const live = std::get_if<LiveInputPermit>(&world->m_access);
        if (live) {
            available.m_live_ready = live->m_boundary.isBound() and
                                     live->m_boundary.scope() == world->m_scope and
                                     live->m_slot ==
                                         StagingSlotLease{
                                             request.m_reservation_epoch, request.m_reservation_frame_id} and
                                     m_grid_pass->liveSceneReady_(request.m_grid_stage, live->m_boundary);
        }

        available.m_overlay_compatible = request.m_inspection.m_diagnostic == ELightingDiagnostic::off;
        available.m_accepted = m_post_process->acceptedPicture();
        const auto scene = m_grid_pass->releasedSceneStamp();
        if (not scene or not m_grid_pass->releasedScene(*scene)) {
            return available;
        }

        if (not renderLaneOwnsRenderer_()) {
            available.m_released = scene;
        } else if (live) {
            if (renderLane()->releasedSceneForLive(live->m_boundary) == scene) {
                available.m_released = scene;
            }
        } else if (const auto *const redraw = std::get_if<ReleasedRedrawPermit>(&world->m_access)) {
            const auto admitted = renderLane()->releasedRedrawPermit(redraw->m_writer);
            if (admitted and admitted->m_scene == scene) {
                available.m_released = scene;
            }
        }

        return available;
    }

    void ApplicationEditor::mirrorReleasedScene_() noexcept {
        if (auto *const lane = renderLane()) {
            lane->publishReleasedScene(m_grid_pass ? m_grid_pass->releasedSceneStamp() : std::nullopt);
        }
    }

    void ApplicationEditor::invalidateReleasedScene_() noexcept {
        if (m_grid_pass) {
            m_grid_pass->invalidateReleasedScene();
        }
        if (m_triangle_pass) {
            m_triangle_pass->invalidateSceneActors();
        }

        mirrorReleasedScene_();
    }

    // ------------------------------------------------------------------
    // owner-side frame capacity
    // ------------------------------------------------------------------

    SurfaceWindowSnapshot ApplicationEditor::windowSnapshot_(const FramePacket &packet) const noexcept {
        return {
            .m_handle = packet.m_surface_identity,
            .m_native = packet.m_surface_native,
            .m_display = packet.m_surface_display,
            .m_framebuffer_size = packet.m_framebuffer_size,
            .m_title = getName(),
        };
    }

    std::error_code ApplicationEditor::provisionRenderWork_(
        const RenderFrameRequest &request, const PresentationGrid &grid, const PictureDecision &decision) {
        if (not decision and decision.error() == PictureAbsence::WorldPictureUnavailable) {
            return {};
        }

        Renderer &renderer = getRenderer();
        auto &device = m_lane_rhi_service->getDevice();
        const auto completed = renderer.completedFenceValue();
        const bool live = decision and std::holds_alternative<LiveAB>(*decision);
        const bool draw_scene = live or (decision and std::holds_alternative<ReleasedAB>(*decision));
        if (draw_scene) {
            const auto ab_completed = m_test_ab_provision_frontier.value_or(completed);
            PPR_RETURN_ERROR_ON_FAIL(
                Editor, m_reconstruction->provisionFrame(device, grid, ab_completed, not request.m_msaa_upsampling));
            PPR_RETURN_ERROR_ON_FAIL(Editor, m_post_process->provisionFrame(device, grid.m_resolved, ab_completed));

            if (live) {
                PPR_RETURN_ERROR_ON_FAIL(
                    Editor, m_triangle_pass->provisionSceneActors(
                                device, checked_cast<u32>(request.m_triangle_stage.m_instances.size()), completed));
            }
        }

        PPR_RETURN_ERROR_ON_FAIL(
            Editor, m_ui_service->provisionDetachedUiFrame(
                        request.m_ui, device, completed, renderer.lastSubmittedFenceValue()));
        PPR_RETURN_ERROR_ON_FAIL(
            Editor, renderer.provisionFrameCommands(request.m_packet->m_frame_id, draw_scene ? kRenderStageCount : 1u));
        return {};
    }

    std::error_code ApplicationEditor::executeRenderWork_(
        const RenderFrameRequest &request, RenderFrameResult &result) {
        PPR_RETURN_ERROR_ON_FAIL(
            Editor, request.m_packet ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

        // Fault injection belongs to this owner attempt, even if admission
        // or provisioning rejects it before any stage can be encoded.
        const auto injected_stage = std::exchange(m_test_stage_failure, std::nullopt);
        const bool reject_prepared_scene = std::exchange(m_test_reject_prepared_scene, false);

        const FramePacket &packet = *request.m_packet;
        if (not hasRenderTarget(packet)) {
            return {};
        }

        Renderer &renderer = getRenderer();
        if (renderer.isSurfaceWorkObsolete({packet.m_surface_identity, packet.m_surface_generation})) {
            result.m_dropped = true;
            result.m_drop_reason = ERenderFrameDrop::obsolete_surface;

            if (auto *const trace = frameTrace()) {
                auto event = tracePacket(request, "admission", "execute");
                event.m_reason = "obsolete_generation";
                event.m_expected_generation = renderer.surfaceGenerationFor(packet.m_surface_identity);
                trace->lane(event);
            }

            return {};
        }

        if (const auto *const lane = renderLane()) {
            PPR_RETURN_ERROR_ON_FAIL(Editor, lane->terminalError());
        }

        PPR_RETURN_ERROR_ON_FAIL(
            Editor, m_post_process and m_reconstruction and m_lane_rhi_service.isValid()
                        ? std::error_code{}
                        : std::make_error_code(std::errc::not_connected));

        const auto grid = makePresentationGrid(packet.m_framebuffer_size, request.m_pixel_scale);
        PPR_RETURN_ERROR_ON_FAIL(Editor, grid);

        struct PreparedPicture {
            DesiredPicture m_desired;
            PictureDecision m_decision;
        };

        std::optional<PreparedPicture> prepared;
        const auto before_provision = request.m_observe_work ? frameWorkCounts() : FrameWorkCounts{};
        PPR_DEFER {
            renderer.finishFrameCommands();
        };

        const auto provision = [&]() -> std::error_code {
            const hal::ProfileScope scope{"PPR.Frame.Provision"};
            const auto admitted = renderer.checkFrameAdmission();
            if (admitted == std::errc::device_or_resource_busy) {
                result.m_dropped = true;
                result.m_drop_reason = ERenderFrameDrop::stage_capacity;
                return {};
            }

            PPR_RETURN_ERROR_ON_FAIL(Editor, admitted);
            PPR_RETURN_ERROR_ON_FAIL(Editor, std::exchange(m_test_provision_failure, std::error_code{}));

            // Surface rebuild can advance the generation; select against the
            // validated target C will actually use.
            const auto surface = renderer.provisionFrameSurface(windowSnapshot_(packet));
            result.m_surface_handle = packet.m_surface_identity;
            result.m_surface_generation = renderer.surfaceGenerationFor(packet.m_surface_identity);
            if (surface == std::errc::device_or_resource_busy) {
                return surface; // Busy may be resolved by a pending fence.
            }

            PPR_RETURN_ERROR_ON_FAIL(Editor, surface);

            const SurfaceIdentity target{result.m_surface_handle, result.m_surface_generation};
            const DesiredPicture desired{packet.m_camera, pictureKey_(request, *grid, target)};
            prepared.emplace(
                PreparedPicture{desired, selectPictureSource(request.offer(), desired, pictureAvailability_(request))});
            return provisionRenderWork_(request, *grid, prepared->m_decision);
        };
        const auto capacity = provision();
        if (request.m_observe_work) {
            result.m_execution_work = RenderFrameResult::ExecutionWork{
                .m_client = request.m_client_work,
                .m_provision = frameWorkCounts() - before_provision,
            };
        }

        if (capacity == std::errc::device_or_resource_busy and
            renderer.completedFenceValue() < renderer.lastSubmittedFenceValue()) {
            result.m_dropped = true;
            result.m_drop_reason = ERenderFrameDrop::stage_capacity;
            return {};
        }

        PPR_RETURN_ERROR_ON_FAIL(Editor, capacity);
        if (result.m_dropped) {
            return {};
        }

        const auto before_encode = request.m_observe_work ? frameWorkCounts() : FrameWorkCounts{};
        const auto encoded = runPreparedRenderWork_(
            request, result, prepared->m_desired, prepared->m_decision, injected_stage, reject_prepared_scene);
        if (result.m_execution_work) {
            result.m_execution_work->m_encode = frameWorkCounts() - before_encode;
        }

        PPR_RETURN_ERROR_ON_FAIL(Editor, encoded);
        return {};
    }

    // ------------------------------------------------------------------
    // scene and resolve execution
    // ------------------------------------------------------------------

    std::error_code ApplicationEditor::runPreparedRenderWork_(
        const RenderFrameRequest &request, RenderFrameResult &out_result, const DesiredPicture &desired,
        const PictureDecision &decision, const std::optional<u32> injected_stage, const bool reject_prepared_scene) {
        Renderer &renderer = getRenderer();
        out_result.m_presented_grid = {};
        out_result.m_presented_particles.reset();
        out_result.m_presented_reconstruction.reset();
        out_result.m_presented_picture_generation = kFenceValueNone;
        out_result.m_world_boundary.reset();
        out_result.m_scene_source.reset();
        out_result.m_grid_slab_revision = 0u;
        out_result.m_particle_census.reset();
        out_result.m_surface_capture_sequence = 0u;
        out_result.m_stages = {};

        const ITimerClock *const clock = request.m_observe_grid ? &observationClock() : nullptr;
        RenderCpuObservations cpu{};
        if (clock) {
            cpu.m_frame_id = request.m_packet->m_frame_id;
            cpu.m_start = clock->now();
        }
        PPR_DEFER {
            if (clock) {
                cpu.m_end = clock->now();
                out_result.m_cpu_observations = cpu;
            }
        };
        const FramePacket &packet = *request.m_packet;
        auto *const trace = frameTrace();
        const GpuStageIdentity scene_identity{packet.m_frame_id, out_result.m_surface_generation, kRenderStageScene};
        bool slab_work_armed{};
        PPR_DEFER {
            if (out_result.m_submit_possibly_executed) {
                invalidateReleasedScene_();
            }

            out_result.m_gpu_timings = renderer.takeRetiredGpuTimings();
            const auto frontier = renderer.retirementFrontier();
            for (auto &pending: m_pending_slab_work) {
                if (pending and pending->m_submission <= frontier) {
                    out_result.m_retired_slabs[out_result.m_retired_slab_count++] = *pending;
                    pending.reset();
                }
            }

            if (slab_work_armed) {
                const auto work = m_grid_pass->takeSlabWorkCounts();
                const auto fence = out_result.m_stages[kRenderStageScene].m_submission;
                SlabWorkSample sample{scene_identity, work, fence};
                out_result.m_slab_attempt = sample;

                if (fence != kFenceValueNone) {
                    if (fence <= frontier) {
                        PPR_ASSERT(out_result.m_retired_slab_count < out_result.m_retired_slabs.size());
                        out_result.m_retired_slabs[out_result.m_retired_slab_count++] = sample;
                    } else {
                        const auto slot = std::ranges::find_if(
                            m_pending_slab_work, [](const auto &entry) { return not entry; });
                        PPR_ASSERT(slot != m_pending_slab_work.end());
                        *slot = sample;
                    }
                }
            }

            // A retained picture can outlive the draw that produced it
            // while pass resources continue to retire.
            if (request.m_observe_grid and out_result.m_scene_source and m_grid_pass) {
                out_result.m_grid_observations = m_grid_pass->observations();
            }
        };
        out_result.m_frame_id = packet.m_frame_id;
        out_result.m_reservation_epoch = request.m_reservation_epoch;
        out_result.m_reservation_frame_id = request.m_reservation_frame_id;
        out_result.m_active_elapsed = packet.m_active_elapsed;

        RenderAttempt attempt{request, out_result, clock, cpu, injected_stage, reject_prepared_scene};

        // Scene preparation normally drains the grid's completed resources.
        // Keep that drain progressing when the frame uses only the surface.
        if (m_grid_pass and (not decision or std::holds_alternative<RetainedB>(*decision))) {
            m_grid_pass->reclaimCompleted_(renderer.completedFenceValue());
        }

        const auto trace_selection = [&](const char *mode, const char *reason, const WorldBoundary &boundary = {},
                                         const PictureReadLease *picture = nullptr) {
            if (trace) {
                auto event = tracePacket(request, "picture", "select", desired.m_key.m_grid.m_resolved);
                event.m_mode = mode;
                event.m_reason = reason;
                event.m_boundary = boundary;

                if (picture) {
                    event.m_picture.m_slot = picture->slot();
                    event.m_picture.m_fence = picture->generation();
                }

                trace->lane(event);
            }
        };

        if (not decision) {
            switch (decision.error()) {
                case PictureAbsence::Loading: trace_selection("no_world", "loading"); break;
                case PictureAbsence::NoWorld: trace_selection("no_world", "unbound"); break;
                case PictureAbsence::SurfaceOnly: trace_selection("no_world", "surface_only"); break;
                case PictureAbsence::WorldPictureUnavailable:
                    trace_selection("none", "world_picture_unavailable");
                    out_result.m_dropped = true;
                    return {};
            }

            presentNoWorld(std::get<NoWorldScreen>(request.offer()), attempt);
            PPR_RETURN_ERROR_ON_FAIL(Editor, finishRenderAttempt_(attempt));
            return {};
        }

        const auto error = std::visit(
            overloaded{
                [&](const LiveAB &source) {
                    out_result.m_scene_source = EFrameSceneSource::live_ab;
                    trace_selection("live_AB", "selected", source.inputs.m_permit.m_boundary);
                    return executeAB_(
                        attempt, desired.m_camera, desired.m_key.m_grid, desired.m_key, &source.inputs.m_permit,
                        nullptr, slab_work_armed);
                },
                [&](const ReleasedAB &source) {
                    out_result.m_scene_source = EFrameSceneSource::released_ab;
                    trace_selection("released_AB", "selected", source.scene.m_stamp.m_content);
                    const auto backing = m_grid_pass->releasedScene(source.scene.m_stamp);
                    if (not backing) {
                        out_result.m_dropped = true;
                        return std::error_code{};
                    }

                    return executeAB_(
                        attempt, source.scene.m_camera, source.scene.m_grid, desired.m_key, nullptr, &*backing,
                        slab_work_armed);
                },
                [&](const RetainedB &source) -> std::error_code {
                    out_result.m_scene_source = EFrameSceneSource::retained_c;
                    trace_selection("retained_C", "selected", {}, &source.picture);
                    PPR_RETURN_ERROR_ON_FAIL(
                        Editor, m_post_process->latchPicture(source.picture)
                                    ? std::error_code{}
                                    : make_error_code(std::errc::state_not_recoverable));
                    presentPicture(source.picture, attempt, false);
                    return {};
                },
            },
            *decision);
        PPR_RETURN_ERROR_ON_FAIL(Editor, error);

        PPR_RETURN_ERROR_ON_FAIL(Editor, finishRenderAttempt_(attempt));
        return {};
    }

    std::error_code ApplicationEditor::executeAB_(
        RenderAttempt &attempt, const CameraSnapshot &camera, const PresentationGrid &grid,
        const PostProcessPass::AppliedPictureKey &requested_key, const LiveInputPermit *const live,
        const GridPass::ReleasedSceneFacts *const released, bool &slab_work_armed) {
        const auto &request = attempt.m_request;
        auto &out_result = attempt.m_result;
        auto &cpu = attempt.m_cpu;
        const auto *const clock = attempt.m_clock;
        const auto &packet = *request.m_packet;
        const auto &grid_stage = request.m_grid_stage;
        const auto &triangle_stage = request.m_triangle_stage;
        const auto live_boundary = live ? std::optional{live->m_boundary} : std::nullopt;
        const GpuStageIdentity scene_identity{packet.m_frame_id, out_result.m_surface_generation, kRenderStageScene};
        Renderer &renderer = getRenderer();
        auto *const trace = frameTrace();

        const auto scene_trace = [&](const char *const stage, const char *const phase, const int2 extent) {
            auto event = tracePacket(request, stage, phase, extent);
            event.m_generation = out_result.m_surface_generation;
            event.m_mode = released ? "released_AB" : "live_AB";
            event.m_boundary = released ? released->m_stamp.m_content : live->m_boundary;
            return event;
        };
        if (trace) {
            trace->lane(scene_trace("stageA", "prepare", grid.m_raster));
        }

        // The owner lane uses the service captured at startup; a live service
        // store lookup here could race teardown on the main thread.
        const safe_ptr<IRhiService> rhi_service = m_lane_rhi_service;
        if (not rhi_service.isValid()) [[unlikely]] {
            PPR_RETURN_ERROR_ON_FAIL(Editor, std::errc::not_connected);
        }

        // These settings are preconditions for A/B only.
        PPR_RETURN_ERROR_ON_FAIL(Editor, validatePostProcessSettings(request.m_post));
        PPR_RETURN_ERROR_ON_FAIL(Editor, validateLightingInspectionSettings(request.m_inspection));
        PPR_RETURN_ERROR_ON_FAIL(Editor, validateWorldLightingControls(request.m_lighting));
        PPR_RETURN_ERROR_ON_FAIL(
            Editor, request.m_sky_hour >= -1 and request.m_sky_hour <= 23
                        ? std::error_code{}
                        : std::make_error_code(std::errc::invalid_argument));
        // Completed numeric-status inspection and bounded retirements ride the
        // ordinary frame boundary. A completed numeric failure stops further
        // admission with its category; it is never reported as success.
        const auto lighting_error = m_grid_pass->collectWorldLightingCompleted(renderer.completedFenceValue());
        if (lighting_error) {
            invalidateReleasedScene_();
            m_post_process->invalidateRetainedPicture();
            PPR_RETURN_ERROR_ON_FAIL(Editor, lighting_error);
        }

        PPR_RETURN_ERROR_ON_FAIL(Editor, m_reconstruction->collectCompleted(renderer.completedFenceValue()));
        std::ignore = m_post_process->collectCompleted(renderer.completedFenceValue());

        // ------------------------------------------------------------------
        // frame preparation (before stage A arms its owners)
        // ------------------------------------------------------------------
        GridWorldIdentity active_identity = released ? released->m_world : GridWorldIdentity{};
        rhi::IDevice &device = rhi_service->getDevice();
        u64 scene_coverage{};
        GridPass::SceneStaging staging{};
        const WorldLightingFrame live_lighting{
            .m_active_elapsed = packet.m_active_elapsed,
            .m_sky_hour = request.m_sky_hour,
            .m_cell_size_m = request.m_cell_size_m,
            .m_lighting = request.m_lighting,
        };
        PPR_DEFER {
            if (out_result.m_stages[kRenderStageScene].m_settlement == FrameSettlement::kRejected) {
                m_triangle_pass->discardSceneActors();
                m_grid_pass->discardLiveScene();
            }

            m_grid_pass->releaseLiveSceneInputs();
        };

        {
            const hal::ProfileScope scope_frame_prepare{"PPR.Frame.PrepareRender"};
            const CpuObservationScope cpu_staging{clock, cpu.m_staging};
            if (live) {
                const auto actor_stage = m_triangle_pass->stageSceneActors(
                    triangle_stage, not grid_stage.m_retain_content or grid_stage.m_update_actors_on_retained_terrain,
                    renderer.completedFenceValue());
                if (actor_stage == std::errc::device_or_resource_busy) {
                    out_result.m_dropped = true;
                    out_result.m_drop_reason = ERenderFrameDrop::stage_capacity;
                    return {};
                }

                PPR_RETURN_ERROR_ON_FAIL(Editor, actor_stage);

                const hal::ProfileScope scope_uploads{"App.Editor.PrepareUploads"};
                const CpuObservationScope cpu_uploads{clock, cpu.m_uploads};
                const auto staged = m_grid_pass->stageLiveScene(grid_stage, device, renderer.completedFenceValue());
                PPR_RETURN_ERROR_ON_FAIL(Editor, staged);
                staging = *staged;
                out_result.m_grid_staging_applied = staging.m_applied;
                out_result.m_grid_stage_applied = staging.m_applied and staging.m_uploaded;
                if (not staging.m_ready) {
                    return {};
                }
            }

            // Stage A/B inputs are selected here, before any attachment is
            // evaluated. Reconstruction proposes the scene camera and render
            // target; post selects its own resolved output cohort.
            if (live) {
                active_identity = m_grid_pass->activeWorldIdentity();
            }

            scene_coverage = released ? released->m_coverage_revision
                                      : (m_active_coverage_world == active_identity ? m_active_coverage_revision : 0u);

            // Advance the coverage stamp only when this capture's terrain
            // finished publishing.
            if (request.m_coverage_revision and out_result.m_grid_stage_applied) {
                scene_coverage = std::max(scene_coverage, *request.m_coverage_revision);
            }

            const ReconstructionPass::SceneInputs history_inputs{
                .m_coverage_revision = scene_coverage,
                .m_cell_size_m = released ? released->m_lighting.m_cell_size_m : request.m_cell_size_m,
                .m_backdrop_world_z = m_grid_pass->backdropReceiverZ(),
            };
            const auto scene_begin = m_reconstruction->beginFrame(
                device, camera, grid, active_identity, packet.m_render_camera_cut, renderer.completedFenceValue(),
                not request.m_msaa_upsampling, history_inputs, true);
            if (scene_begin == std::errc::device_or_resource_busy) {
                if (trace) {
                    auto event = scene_trace("admission", "scene_output", grid.m_raster);
                    event.m_reason = "stage_capacity";
                    event.m_error = scene_begin.value();
                    trace->lane(event);
                }

                out_result.m_dropped = true;
                out_result.m_drop_reason = ERenderFrameDrop::stage_capacity;
                return {};
            }

            PPR_RETURN_ERROR_ON_FAIL(Editor, scene_begin);

            const std::error_code post_begin = m_post_process->beginFrame(
                device, grid.m_resolved, active_identity, renderer.completedFenceValue(), true);
            if (post_begin) {
                m_reconstruction->discardUnsubmitted();
                if (post_begin == std::make_error_code(std::errc::device_or_resource_busy)) {
                    out_result.m_dropped = true;
                    out_result.m_drop_reason = ERenderFrameDrop::stage_capacity;
                    if (trace) {
                        auto event = scene_trace("admission", "post_output", grid.m_resolved);
                        event.m_reason = "stage_capacity";
                        event.m_error = post_begin.value();
                        trace->lane(event);
                    }

                    return {};
                }
                return post_begin;
            }

            // The reconstruction owner supplies the padded/jittered camera to
            // the scene passes; post-processing consumes only the resolved
            // content rectangle.
            const CameraSnapshot &scene_camera = m_reconstruction->sceneCamera();
            const std::error_code triangle_update = m_triangle_pass->update(packet.m_delta_time, scene_camera);
            if (triangle_update) {
                discardUnsubmittedStages_();
                return triangle_update;
            }

            const bool spatial_msaa = m_reconstruction->sceneTexture().getDesc().sampleCount ==
                                      ReconstructionPass::kSampleCount;
            // The reconstruction owner owns the committed phase, accepted cycle and
            // whether that frame had usable history; the grid only carries the packed
            // key to the display readers.
            const ReconstructionPass::CommittedSamplingState sampling = m_reconstruction->committedSamplingState();
            const auto &lighting = released ? released->m_lighting.m_lighting : request.m_lighting;
            const float3 ambient_irradiance = unpackLightingColor(lighting.m_ambient_color) *
                                              lighting.m_ambient_intensity;
            const std::error_code grid_update = m_grid_pass->update(
                packet.m_delta_time, scene_camera, spatial_msaa, m_reconstruction->materialGradientScale(),
                GridPass::packSamplingKey(sampling.m_phase, sampling.m_history_usable, sampling.m_cycle),
                ambient_irradiance);
            if (grid_update) {
                discardUnsubmittedStages_();
                return grid_update;
            }

            const std::error_code attachments = resolveStageAttachments_();
            if (attachments) {
                discardUnsubmittedStages_();
                return attachments;
            }
        }
        const CameraSnapshot scene_camera = m_reconstruction->sceneCamera();
        const PresentationGrid scene_grid = m_reconstruction->effectiveGrid();
        out_result.m_grid_staged_tiles = m_grid_pass->stagedTileCount();
        out_result.m_grid_cached_tiles = m_grid_pass->cachedTileCount();

        // ------------------------------------------------------------------
        // stage A: publication, lighting, scene and gas
        // ------------------------------------------------------------------
        const rhi::Viewport scene_viewport = rhi::Viewport::fromSize(
            static_cast<float>(scene_grid.m_raster.x), static_cast<float>(scene_grid.m_raster.y));
        const rhi::ScissorRect scene_scissor = rhi::ScissorRect::fromSize(
            safe_narrowing(scene_grid.m_raster.x), safe_narrowing(scene_grid.m_raster.y));

        // Named local closures: DrawSubmission stores a function_ref to them,
        // so a temporary closure would dangle the moment the full-expression
        // ends (ASan stack-use-after-scope at encode time).
        const auto scene_content_draw = [&](const DrawContext &context) -> std::error_code {
            if (request.m_scene.m_background) {
                const CpuObservationScope cpu_draw{clock, cpu.m_grid_draw};
                PPR_RETURN_ERROR_ON_FAIL(Editor, m_grid_pass->renderBackground(context));
            }

            {
                const CpuObservationScope cpu_draw{clock, cpu.m_triangle_draw};
                PPR_RETURN_ERROR_ON_FAIL(
                    Editor, m_triangle_pass->prepare(context.m_device, context.m_render_pipeline_key));
                PPR_RETURN_ERROR_ON_FAIL(
                    Editor, m_triangle_pass->renderSceneActors(
                                context, released ? std::optional{released->m_actors} : std::nullopt));
            }

            {
                const CpuObservationScope cpu_draw{clock, cpu.m_grid_draw};
                // Establish opaque depth before either particle class. With
                // strict Less, particles tied with existing depth cannot
                // overwrite it; the optical class never changes depth.
                if (request.m_scene.m_terrain) {
                    const hal::ProfileScope scope{"Scene.Materials"};
                    context.m_pass.pushDebugGroup("Scene.Materials", {});
                    PPR_DEFER {
                        context.m_pass.popDebugGroup();
                    };
                    PPR_RETURN_ERROR_ON_FAIL(Editor, m_grid_pass->renderGpuIndirect(context));
                }

                if (request.m_scene.m_particles) {
                    const hal::ProfileScope scope{"Scene.Particles"};
                    context.m_pass.pushDebugGroup("Scene.Particles", {});
                    PPR_DEFER {
                        context.m_pass.popDebugGroup();
                    };
                    const auto timing = renderer.sceneGpuRange(EGpuSceneRange::solid_liquid);
                    const u64 before = m_grid_pass->encodedCommandCount();
                    timing.begin(context.m_pass);
                    PPR_RETURN_ERROR_ON_FAIL(Editor, m_grid_pass->renderSolidLiquidParticles(context));
                    timing.end(context.m_pass, m_grid_pass->encodedCommandCount() != before);
                }

                if (request.m_scene.m_terrain) {
                    const hal::ProfileScope scope{"Scene.Materials"};
                    context.m_pass.pushDebugGroup("Scene.Materials", {});
                    PPR_DEFER {
                        context.m_pass.popDebugGroup();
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
                    PPR_RETURN_ERROR_ON_FAIL(Editor, m_grid_pass->renderGasParticles(context));
                    timing.end(context.m_pass, m_grid_pass->encodedCommandCount() != before);
                }
            }

            return {};
        };
        DrawSubmission scene_draws{string_literal{std::in_place, "scene.content"}, scene_content_draw};
        scene_draws.m_viewport = scene_viewport;
        scene_draws.m_scissor = scene_scissor;

        bool lighting_armed{};
        auto scene_preparation = ERenderPreparation::ready;
        const auto scene_prepare = [&](const PreRenderContext &context) -> PreRenderResult {
            const CpuObservationScope cpu_prepare{clock, cpu.m_grid_prepare};
            const hal::ProfileScope scope_prepare{"Scene.Prepare"};
            context.m_encoder.pushDebugGroup("Scene.Prepare", {});
            PPR_DEFER {
                context.m_encoder.popDebugGroup();
            };

            const auto prepared = m_grid_pass->prepareScene(
                context, scene_camera, scene_viewport, scene_scissor, live_lighting,
                renderer.sceneGpuRange(EGpuSceneRange::lighting),
                renderer.sceneGpuRange(EGpuSceneRange::particle_prepare), live ? &grid_stage : nullptr, staging,
                released ? &released->m_stamp : nullptr, lighting_armed);
            if (not prepared) {
                return prepared.error();
            }

            scene_preparation = *prepared;
            return scene_preparation;
        };

        // Submission-local numeric status copies observe this attempt's draws;
        // the tail runs after the render pass ends and before submit.
        const auto scene_finalize = [&](const PreRenderContext &context) -> std::error_code {
            const hal::ProfileScope scope_finalize{"Scene.Finalize"};
            context.m_encoder.pushDebugGroup("Scene.Finalize", {});
            PPR_DEFER {
                context.m_encoder.popDebugGroup();
            };
            if (attempt.m_reject_prepared_scene) {
                return std::make_error_code(std::errc::resource_unavailable_try_again);
            }

            return lighting_armed ? m_grid_pass->finalizeWorldLighting(context) : std::error_code{};
        };

        const std::array<rhi::RenderPassColorAttachment, 1> scene_colors{
            rhi::RenderPassColorAttachment{.view = m_scene_color_view, .clearValue = {0.1f, 0.1f, 0.2f, 1.0f}}};
        rhi::RenderPassDepthStencilAttachment scene_depth{};
        scene_depth.view = &m_reconstruction->sceneDepthView();
        scene_depth.depthClearValue = 1.0f;
        // The paired resolve reads the scene's per-sample depth.
        scene_depth.depthStoreOp = rhi::StoreOp::Store;

        rhi::RenderPassDesc scene_pass_desc{};
        scene_pass_desc.colorAttachments = scene_colors.data();
        scene_pass_desc.colorAttachmentCount = 1u;
        scene_pass_desc.depthStencilAttachment = &scene_depth;

        std::error_code frame_error{};
        u64 scene_serial{};
        if (m_grid_pass->slabActive()) {
            std::ignore = m_grid_pass->takeSlabWorkCounts();
            slab_work_armed = true;
        }

        {
            const hal::ProfileScope scope_frame_execute{"PPR.Frame.Execute"};
            const CpuObservationScope cpu_surface{clock, cpu.m_surface};
            if (attempt.m_injected_stage == kRenderStageScene) {
                renderer.setInjectedSubmitFailure(true);
            }
            const FenceCompletionValue before = renderer.lastSubmittedFenceValue();
            try {
                frame_error = renderer.render(
                    string_literal{std::in_place, "scene.stage"}, scene_pass_desc, {scene_draws},
                    PreRenderCallback{scene_prepare}, PostRenderCallback{scene_finalize}, scene_identity);
            } catch (const std::bad_alloc &) {
                throw; // The run boundary drains accepted work before fatal propagation.
            } catch (...) {
                frame_error = std::make_error_code(std::errc::state_not_recoverable);
            }
            scene_serial = settleSceneStage_(out_result, before, frame_error);
            if (scene_preparation == ERenderPreparation::deferred) {
                out_result.m_dropped = true;
                out_result.m_grid_stage_applied = false;
            }

            if (trace) {
                auto event = scene_trace("stageA", "submit", grid.m_raster);
                traceStageSettlement(event, out_result.m_stages[kRenderStageScene]);
                if (scene_preparation == ERenderPreparation::deferred) {
                    event.m_reason = "live_inputs_deferred";
                }
                trace->lane(event);
            }
        }

        if (out_result.m_grid_staging_applied and m_grid_pass->slabActive()) {
            out_result.m_grid_stage_applied = out_result.m_grid_stage_applied and scene_serial != 0u;
            if (const auto *const publication = grid_stage.slabPublication()) {
                out_result.m_grid_stage_applied = out_result.m_grid_stage_applied and
                                                  m_grid_pass->slabRevision() == publication->m_revision;
                if (out_result.m_grid_stage_applied) {
                    out_result.m_grid_slab_revision = publication->m_revision;
                }
            }
        }

        if (scene_serial != 0u and live) {
            m_active_coverage_world = active_identity;
            m_active_coverage_revision = scene_coverage;
            m_grid_pass->installReleasedScene(
                grid_stage, *live_boundary, staging, live_lighting, scene_coverage, m_triangle_pass->acceptedActors(),
                out_result.m_stages[kRenderStageScene].m_submission);
            mirrorReleasedScene_();
        }

        // ------------------------------------------------------------------
        // stage B: Hable resolve and independent post-processing
        // ------------------------------------------------------------------
        if (scene_serial != 0u) {
            const bool captured_terrain = live and (grid_stage.m_retain_content or out_result.m_grid_stage_applied);
            auto applied_key = requested_key;
            if (released) {
                applied_key.m_lighting = PostProcessPass::PictureLighting{
                    released->m_lighting.m_lighting, released->m_lighting.m_sky_hour};
            }

            const auto lighting_publication = released ? released->m_stamp.m_publication
                                                       : out_result.m_stages[kRenderStageScene].m_submission;
            const PostProcessPass::PictureSource source{
                .m_content =
                    {
                        released ? std::optional{released->m_stamp.m_content}
                                 : (captured_terrain ? live_boundary : std::nullopt),
                        active_identity,
                    },
                .m_key = applied_key,
                .m_particles = request.m_scene.m_particles ? m_grid_pass->drawnParticleIdentity(released != nullptr)
                                                           : std::nullopt,
                .m_lighting_publication = lighting_armed and applied_key.m_lighting ? lighting_publication
                                                                                    : kFenceValueNone,
                .m_presentation_serial = scene_serial,
                .m_coverage_revision = scene_coverage,
                .m_camera_revision = camera.m_revision,
                .m_released_scene = m_grid_pass->releasedSceneStamp(),
            };
            const auto trace_resolve = [&](const char *const phase, const RenderStageResult *const settled) {
                auto event = scene_trace("stageB", phase, grid.m_resolved);
                event.m_picture = {
                    .m_frame = event.m_frame,
                    .m_generation = event.m_generation,
                    .m_camera = event.m_camera,
                    .m_camera_cut = event.m_camera_cut,
                    .m_scene_serial = scene_serial,
                    .m_extent = grid.m_resolved,
                    .m_slot = m_post_process->outputSlotForTrace(),
                };
                if (settled) {
                    traceStageSettlement(event, *settled);
                    event.m_picture.m_fence = settled->m_submission;
                    trace->rememberPicture(event.m_picture);
                }

                trace->lane(event);
            };

            const auto resolve_prepare = [&](const PreRenderContext &context) -> std::error_code {
                const hal::ProfileScope scope_prepare{"Post.Prepare"};
                context.m_encoder.pushDebugGroup("Post.Prepare", {});
                PPR_DEFER {
                    context.m_encoder.popDebugGroup();
                };
                // Prepare the history or direct 1x scene view before post
                // samples it in the same submission.
                PPR_RETURN_ERROR_ON_FAIL(Editor, m_reconstruction->prepare(context, scene_serial));
                return m_post_process->prepare(
                    context, m_reconstruction->resolved(), request.m_post, packet.m_active_elapsed);
            };
            const auto resolve_finalize = [&](const PreRenderContext &context) -> std::error_code {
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
            const auto resolved_draw = [&](const DrawContext &context) -> std::error_code {
                return m_post_process->render(context);
            };
            DrawSubmission resolve_draws{string_literal{std::in_place, "Post.AgX"}, resolved_draw};

            rhi::ITexture &output_texture = m_post_process->outputTexture();
            const CpuObservationScope cpu_surface{clock, cpu.m_surface};
            if (attempt.m_injected_stage == kRenderStageResolve) {
                renderer.setInjectedSubmitFailure(true);
            }

            const FenceCompletionValue before = renderer.lastSubmittedFenceValue();
            if (trace) {
                trace_resolve("prepare", nullptr);
            }

            try {
                frame_error = renderer.renderToTexture(
                    output_texture, {resolve_draws},
                    ColorAttachmentOps{.m_clear_color = float4{0.0f, 0.0f, 0.0f, 1.0f}},
                    PreRenderCallback{resolve_prepare}, PostRenderCallback{resolve_finalize},
                    GpuStageIdentity{packet.m_frame_id, out_result.m_surface_generation, kRenderStageResolve});
            } catch (const std::bad_alloc &) {
                throw; // The run boundary drains accepted work before fatal propagation.
            } catch (...) {
                frame_error = std::make_error_code(std::errc::state_not_recoverable);
            }
            settleResolveStage_(out_result, before, frame_error, source);

            if (trace) {
                trace_resolve("submit", &out_result.m_stages[kRenderStageResolve]);
            }
        }

        // A/B either produces the picture for C or ends this attempt.
        const auto &resolve = out_result.m_stages[kRenderStageResolve];
        if (resolve.m_settlement != FrameSettlement::kSubmitted) {
            return {};
        }

        const auto picture = m_post_process->latchProducedPicture(resolve.m_submission);
        PPR_RETURN_ERROR_ON_FAIL(
            Editor, picture ? std::error_code{} : make_error_code(std::errc::state_not_recoverable));
        presentPicture(*picture, attempt, lighting_armed);
        return {};
    }

    // ------------------------------------------------------------------
    // stage C: fixed-P presentation and native UI
    // ------------------------------------------------------------------

    void ApplicationEditor::presentPicture(
        const PictureReadLease picture, RenderAttempt &attempt, const bool lighting_armed) {
        const auto &request = attempt.m_request;
        auto &out_result = attempt.m_result;
        const auto &packet = *request.m_packet;
        const auto &source = m_post_process->pictureSource(picture);
        auto *const trace = frameTrace();
        const bool fresh = out_result.m_scene_source != EFrameSceneSource::retained_c;
        const auto trace_present = [&](const char *phase, int2 extent, const RenderStageResult *settled) {
            auto event = tracePacket(request, "presentC", phase, extent);
            event.m_mode = fresh ? "fresh" : "retained";
            event.m_reason = "selected";
            event.m_boundary = source.m_content.m_boundary.value_or(WorldBoundary{});
            event.m_picture.m_slot = picture.slot();
            event.m_picture.m_fence = picture.generation();
            if (const auto *const stamped_picture = trace->picture(picture.slot(), picture.generation())) {
                event.m_picture = *stamped_picture;
            }

            if (settled) {
                event.m_generation = getRenderer().surfaceGenerationFor(packet.m_surface_identity);
                traceStageSettlement(event, *settled);
                if (out_result.m_presented) {
                    event.m_reason = "presented";
                }
            }
            trace->lane(event);
        };
        if (trace) {
            trace_present("select", source.m_key.m_grid.m_resolved, nullptr);
        }

        const auto present_draw = [&](const DrawContext &context) { return m_post_process->present(context, picture); };
        const auto inspect_draw = [&](const DrawContext &context) {
            return m_grid_pass->renderWorldLightingInspection(context, packet.m_camera, request.m_inspection);
        };
        const std::initializer_list<const DrawSubmission> present_draws{
            DrawSubmission{string_literal{std::in_place, "Present.Scene"}, present_draw}};
        const std::initializer_list<const DrawSubmission> inspection_draws{
            DrawSubmission{string_literal{std::in_place, "lighting.inspect"}, inspect_draw}};

        // Retained B has no matching inspection resources. A freshly
        // submitted A must have armed lighting for this C reader.
        const bool inspection_active = lighting_armed and
                                       request.m_inspection.m_diagnostic != ELightingDiagnostic::off and
                                       m_grid_pass->inspectionAvailable();
        std::array<SurfaceRenderPass, 3u> passes{};
        passes[0].m_draws = present_draws;
        passes[1].m_surface_color.m_load_op = rhi::LoadOp::Load;
        passes[2].m_surface_color.m_load_op = rhi::LoadOp::Load;
        if (inspection_active) {
            passes[1].m_draws = inspection_draws;
        }

        // A fresh B owns the only frame eligible to attempt this capture.
        const bool capture = fresh and
                             request.m_capture_final_frame and
                             request.m_surface_capture_sequence > m_frame_capture_attempted_sequence;
        submitPresentPasses_(attempt, {passes.data(), inspection_active ? 3u : 2u}, capture);

        const RenderStageResult &present_stage = out_result.m_stages[kRenderStagePresent];
        if (trace) {
            trace_present("return", source.m_key.m_grid.m_window, &present_stage);
        }

        if (out_result.m_presented and present_stage.m_settlement == FrameSettlement::kSubmitted) {
            out_result.m_world_boundary = source.m_content.m_boundary;
            out_result.m_presented_grid = source.m_content.m_grid;
            out_result.m_presented_particles = source.m_particles;
            out_result.m_presented_reconstruction = source.m_history;
            out_result.m_presented_picture_generation = picture.generation();
            out_result.m_presented_camera_revision = source.m_camera_revision;
            out_result.m_presented_camera_cut = source.m_key.m_cut;
            out_result.m_presented_coverage_revision = source.m_coverage_revision;
            out_result.m_presented_lighting_matches_request = source.m_key.m_lighting ==
                                                              PostProcessPass::PictureLighting{
                                                                  request.m_lighting, request.m_sky_hour};
        }

        if (inspection_active and present_stage.m_settlement == FrameSettlement::kSubmitted) {
            m_grid_pass->notifyWorldLightingReadSubmitted(present_stage.m_submission);
            out_result.m_inspection = LightingInspectionStamp{
                .m_settings = request.m_inspection,
                .m_world = source.m_content.m_grid,
                .m_camera_revision = source.m_camera_revision,
                .m_submission = present_stage.m_submission,
            };
        }

        if (present_stage.m_settlement != FrameSettlement::kSubmitFailed) {
            m_post_process->settlePictureRead(picture, present_stage.m_submission);
        }
    }

    void ApplicationEditor::presentNoWorld(NoWorldScreen, RenderAttempt &attempt) {
        SurfaceRenderPass ui_pass{};
        submitPresentPasses_(attempt, {&ui_pass, 1u}, false);

        if (auto *const trace = frameTrace()) {
            const auto &request = attempt.m_request;
            const auto &result = attempt.m_result;
            auto event = tracePacket(request, "presentC", "return", request.m_packet->m_framebuffer_size);
            event.m_mode = "no_world";
            traceStageSettlement(event, result.m_stages[kRenderStagePresent]);
            trace->lane(event);
        }
    }

    void ApplicationEditor::submitPresentPasses_(
        RenderAttempt &attempt, const std::span<SurfaceRenderPass> passes, const bool capture) {
        const auto &request = attempt.m_request;
        auto &out_result = attempt.m_result;
        const FramePacket &packet = *request.m_packet;
        Renderer &renderer = getRenderer();
        const SurfaceIdentity packet_surface{packet.m_surface_identity, out_result.m_surface_generation};
        const auto window_snapshot = windowSnapshot_(packet);

        const auto ui_encode = [&](const DrawContext &context) {
            const CpuObservationScope cpu_ui{attempt.m_clock, attempt.m_cpu.m_ui_draw};
            PPR_ASSERT(m_ui_service != nullptr);
            return m_ui_service->renderDetachedUiFrame(request.m_ui, context);
        };
        const std::initializer_list<const DrawSubmission> ui_draws{
            DrawSubmission{string_literal{std::in_place, "Present.UI"}, ui_encode}};
        passes.back().m_draws = ui_draws;

        PPR_DEFER {
            passes.back().m_draws = {};
        };

        if (capture) {
            m_frame_capture_attempted_sequence = request.m_surface_capture_sequence;
            out_result.m_surface_capture_attempted = true;
            out_result.m_surface_capture_sequence = request.m_surface_capture_sequence;
        }

        if (attempt.m_injected_stage == kRenderStagePresent) {
            renderer.setInjectedSubmitFailure(true);
        }

        std::error_code frame_error{};
        const FenceCompletionValue before = renderer.lastSubmittedFenceValue();
        {
            const CpuObservationScope cpu_surface{attempt.m_clock, attempt.m_cpu.m_surface};
            try {
                frame_error = renderer.renderAndPresent(
                    window_snapshot, passes, packet_surface, &out_result.m_presented,
                    capture ? &out_result.m_surface_pixels : nullptr, nullptr,
                    capture ? &out_result.m_surface_capture_error : nullptr,
                    GpuStageIdentity{packet.m_frame_id, out_result.m_surface_generation, kRenderStagePresent});
            } catch (const std::bad_alloc &) {
                throw; // The run boundary drains accepted work before fatal propagation.
            } catch (...) {
                frame_error = std::make_error_code(std::errc::state_not_recoverable);
            }
        }
        settlePresentStage_(out_result, before, frame_error);

        // Capture runs only with a fresh accepted B, so the attempt is spent
        // even if the surface rejects acquisition.
        if (capture and frame_error) {
            out_result.m_surface_capture_error = frame_error;
        } else if (capture and
                   not out_result.m_surface_capture_error and
                   (not out_result.m_presented or not out_result.m_surface_pixels)) {
            out_result.m_surface_capture_error = std::make_error_code(std::errc::io_error);
        }
    }

    // ------------------------------------------------------------------
    // result aggregation
    // ------------------------------------------------------------------

    std::error_code ApplicationEditor::finishRenderAttempt_(const RenderAttempt &attempt) {
        const auto &request = attempt.m_request;
        auto &out_result = attempt.m_result;
        const auto &packet = *request.m_packet;

        // The aggregate accepted value is the latest accepted stage, retained
        // across a later rejection. A never-attempted or rejected frame keeps
        // kFenceValueNone.
        out_result.m_submit_value = aggregateAcceptedSubmission(out_result.m_stages);
        out_result.m_surface_handle = packet.m_surface_identity;
        out_result.m_surface_generation = getRenderer().surfaceGenerationFor(packet.m_surface_identity);
        if (m_ui_service) {
            out_result.m_ui_font_version_applied = m_ui_service->installedFontVersion();
        }

        // The first failing stage/error remains explicit. Ordinary capacity
        // backpressure is a dropped presentation, never an app failure, and a
        // replaced stage is never retried or committed in place.
        std::error_code stage_failure{};
        for (const RenderStageResult &stage: out_result.m_stages) {
            if (stage.m_error and not stage_failure) {
                stage_failure = stage.m_error;
            }
        }
        if (stage_failure == std::errc::resource_unavailable_try_again or
            stage_failure == std::errc::device_or_resource_busy or
            stage_failure == std::errc::operation_would_block) {
            // A later stage was definitely rejected by ordinary backpressure:
            // earlier accepted stages stand and the frame is not presented.
            // This is a dropped submission stage, distinct from a frame that
            // never had a render target or an obsolete surface claim.
            out_result.m_drop_reason = ERenderFrameDrop::stage_capacity;
            [[maybe_unused]] u32 dropped_stage = kRenderStageCount;
            for (u32 stage = 0u; stage < kRenderStageCount; ++stage) {
                if (out_result.m_stages[stage].m_error == stage_failure) {
                    dropped_stage = stage;
                    break;
                }
            }
            if (auto *const trace = frameTrace()) {
                constexpr std::array phases{"stageA", "stageB", "presentC"};
                auto event = tracePacket(
                    request, "admission", dropped_stage < phases.size() ? phases[dropped_stage] : "execute");
                event.m_reason = "stage_capacity";
                event.m_error = stage_failure.value();
                trace->lane(event);
            }

            PPR_LOG(
                Editor, info, "dropped frame at stage rejection",
                {
                    {"frame", packet.m_frame_id},
                    {"stage", dropped_stage},
                    {"accepted", out_result.m_submit_value},
                    {"error", stage_failure.message()},
                });
            return default_value_v;
        }
        PPR_RETURN_ERROR_ON_FAIL(Editor, stage_failure);

        return default_value_v;
    }
}
