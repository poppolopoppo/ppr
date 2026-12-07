module;

export module engine.app:application_editor;

import :application;
import :frame.packet;
import :frame.picture_source;
import :frame.render_lane;
import :scene.camera;
import :renderer.frame_fence;
import :renderer.grid_pass;
import :renderer.post_process_pass;
import :renderer.presentation;
import :renderer.reconstruction_pass;
import :renderer.triangle_pass;
import :renderer.types;
import :renderer.world_lighting_pass;
import :service.client;
import :service.input;
import :ui.imgui;

import engine.core;
import engine.image;
import engine.math;
import engine.mesh;
import engine.rhi;
import engine.shader;
import std;

export namespace pP {
    class GridPass;
    class ICameraController;
    class IInputDevice;
    class InputBackgroundLatch;
    class InputMapping;
    class IUIService;
    class ReconstructionPass;
    class TrianglePass;
    class Window;
    class WindowInputContext;

    class ApplicationEditor : public Application, protected IClientService {
    public:
        ApplicationEditor(std::string_view name, std::span<const char *const> argv);

        // B1' fail-stop injection passthrough (see Application).
        explicit ApplicationEditor(
            std::string_view name, std::span<const char *const> argv,
            GpuTeardownFailureHandler on_gpu_teardown_failure);

        ~ApplicationEditor() noexcept override;

        // IClientService
        [[nodiscard]] safe_ptr<const Camera> getMainCamera() const noexcept override;

        [[nodiscard]] safe_ptr<const Player> getMainPlayer() const noexcept override;

        [[nodiscard]] safe_ptr<const WindowViewport> getMainViewport() const noexcept override;

        [[nodiscard]] safe_ptr<Camera> getMainCamera() noexcept override;

        [[nodiscard]] safe_ptr<Player> getMainPlayer() noexcept override;

        [[nodiscard]] safe_ptr<WindowViewport> getMainViewport() noexcept override;

        [[nodiscard]] safe_ptr<const InputContext> getMainInputContext() const noexcept override;

        [[nodiscard]] safe_ptr<InputContext> getMainInputContext() noexcept override;

    public:
        // §7 scene flow: editor-owned SceneAsset + decoded ImageAssets +
        // pass-uploaded GPU handles. loadScene imports, decodes (mapFile for
        // file refs, embedded bytes otherwise) and uploads with partial
        // rollback; update() submits one instance per (scene instance, prim)
        // with the node world matrix; unloadScene releases in reverse order.
        [[nodiscard]] std::error_code loadScene(const std::filesystem::path &dir, std::string_view file);

        [[nodiscard]] std::error_code setLoadedScene(const std::filesystem::path &dir, mesh::SceneAsset &&loaded_scene);

        [[nodiscard]] std::error_code unloadScene();

        // Main-side one-shot request. Loading/held pictures are never captured.
        // A transient rejection before acquisition leaves the request pending.
        [[nodiscard]] std::error_code requestFrameCapture();

        [[nodiscard]] TrianglePass &getTrianglePass() noexcept {
            return *m_triangle_pass;
        }
        [[nodiscard]] GridPass &getGridPass() noexcept {
            return *m_grid_pass;
        }

        // TESTS ONLY: owner-thread probes of the independent resolve/post owners.
        [[nodiscard]] ReconstructionPass &getReconstructionPassForTest() noexcept {
            return *m_reconstruction;
        }
        [[nodiscard]] PostProcessPass &getPostProcessPassForTest() noexcept {
            return *m_post_process;
        }

        // Independent post-processing policy: values are validated before
        // backend work; the pixel scale is clamped to P1..8 here so every owned
        // frame request carries a valid resolution control. CPU-only: no GPU
        // work and no frame drain; the next submit picks the stored values up.
        void setPostProcessSettings(const PostProcessSettings &settings, u32 pixel_scale) noexcept;

        // Retained inspection selection and sky hour. CPU-only policy set like
        // setPostProcessSettings; invalid diagnostics and sky
        // hours are rejected by the frame request before backend work.
        void setLightingInspectionSettings(
            const LightingInspectionSettings &settings, i32 sky_hour, float cell_size_m = 1.0f,
            const WorldLightingControls &lighting = {}) noexcept;

        // Session diagnostics; changes are snapshotted in the next request.
        void setGridRenderTuning(const GridRenderTuning &tuning) noexcept;
        void setSceneRenderSettings(const SceneRenderSettings &settings) noexcept;
        void setMsaaUpsampling(bool enabled) noexcept;

        [[nodiscard]] bool msaaUpsamplingEffective() const noexcept {
            return m_msaa_committed;
        }

        // Post-initialize only. Rebuilds the camera input mapping before
        // releasing the previous controller; the editor keeps camera ownership.
        [[nodiscard]] std::error_code replaceMainCameraController(
            std::unique_ptr<ICameraController> controller, ECameraProjection projection);

        // TESTS ONLY: arm the renderer's possibly-executed submit failure for
        // exactly one stage (kRenderStageScene/Resolve/Present) of the next
        // executed frame. The seam is consumed by that stage and forwards to
        // the Renderer's existing injected-submit-failure contract; production
        // never arms it. std::nullopt disarms.
        void setInjectedStageSubmitFailureForTest(const std::optional<u32> stage) noexcept {
            m_test_stage_failure = stage;
        }

        void rejectPreparedSceneForTest() noexcept {
            m_test_reject_prepared_scene = true;
        }

    protected:
        // Explicit diagnostic sequence extension. Only a clean, completed owned
        // pixel result can rearm; ordinary requestFrameCapture remains one-shot.
        [[nodiscard]] std::error_code rearmFrameCapture();

        // Reset admission after a matching terminal attempt, even if its
        // readback failed. The ordinary one-shot API does not rearm itself.
        [[nodiscard]] std::error_code rearmSettledFrameCapture(u64 sequence);
        [[nodiscard]] u64 currentFrameCaptureSequence() const noexcept {
            return m_frame_capture_sequence;
        }

        // Main-side semantic eligibility for the frame being built. The armed
        // one-shot remains pending while false; only the existing request bit
        // crosses the lane. Other Editor callers retain their default true.
        void setFrameCaptureEligible(const bool eligible) noexcept {
            m_frame_capture_eligible = eligible;
        }

        // ReSharper disable once CppOverrideWithDifferentVisibility
        [[nodiscard]] safe_ptr<const Application> getApplication() const noexcept override {
            return this;
        }

        // Test-seam construction: scripted platform + injected clock (see
        // Application). The Editor domain is fixed; windowed stages stay
        // null unless the derived fixture builds them.
        ApplicationEditor(
            std::string_view name, std::span<const char *const> argv, std::unique_ptr<IPlatform> platform,
            const ITimerClock &clock, GpuTeardownFailureHandler on_gpu_teardown_failure = nullptr);

        // Application:
        [[nodiscard]] std::error_code initialize() override;

        [[nodiscard]] std::error_code update(TimeSpan dt) override;

        [[nodiscard]] std::error_code render() override;

        [[nodiscard]] std::error_code shutdown() override;
        [[nodiscard]] std::error_code serviceControls_() override;

        // Durable slot outcome settlement: the diagnostics mirror that
        // clients (Game HUD) read is stamped here and shared by both
        // inline and threaded execution. Derived classes that override
        // must chain this override inline (e.g. super_t::...) to keep the
        // mirror consistent.
        void onLaneFrameConsumed_(const RenderFrameResult &result) override;

    private:
        void onMainWindowFocused_(const Window &window, bool focused);

        // Phase 3 focus policy: preserves raw focus loss; the legacy
        // opt-out and display.throttle_unfocused apply centrally in
        // Application::getTargetFrameTime/displayView, so enabling
        // throttling while already blurred takes effect without another
        // focus event. Focus detection and input routing are unchanged.
        [[nodiscard]] bool backgroundThrottleWanted_(bool focused) const noexcept;

        [[nodiscard]] std::error_code submitSceneInstances_();

        // P2 client/lane split (explicit hooks, no wholesale virtual move):
        // submitRenderWork_ runs on the CLIENT lane (main): it detaches the
        // UI frame and either enqueues the owned packet (worker) or runs it
        // inline (reference). executeRenderWork_ runs on ANY lane (worker
        // or inline): render preparation, translator-adjacent pass GPU
        // work, encode/submit/present. Derived hosts (TurboLarbin) extend
        // executeRenderWork_ for lane-side work instead of moving virtuals.
        [[nodiscard]] std::error_code submitRenderWork_(FramePacket packet);

        // Owned per-frame pass staging payloads, built on main (scene
        // instances by the editor, world tiles by the game's present
        // phase, debug instances by the game). Transported to the lane
        // inside RenderFrameRequest and applied there — the client never
        // touches pass state directly.
        TrianglePass::TriangleStagedFrame m_triangle_stage{};
        GridPass::GridStagedFrame m_grid_stage{};

    public:
        // Pass staging diagnostics published by the shared inline/threaded
        // settlement handler: every result (honouring applied, drop,
        // obsolescence, and human-surface settling) can be distinguished.
        // The derived client reads this mirror — never the live pass
        // counters once the lane owns them.
        struct RenderDiagnostics {
            std::array<u64, static_cast<std::size_t>(ERenderFrameDrop::count)> m_drops{};
            SlabWorkCounts m_attempted_slab_work{}, m_submitted_slab_work{}, m_retired_slab_work{};
            u64 m_slab_attempts{}, m_slab_submits{}, m_slab_retirements{};
            std::optional<GridPassObservations> m_grid_observations{};
            u32 m_grid_staged_tiles{0u};
            u32 m_grid_cached_tiles{0u};
            // Frame's retirement sweep outcome (CPU-side retirement
            // milestone; distinct from the fence's GPU completion).
            std::error_code m_last_sweep_error{};
            // Font atlas version this frame's encode applied (ownership
            // acknowledgement for the client-published atlas).
            u64 m_ui_font_version_applied{0u};
            // Submit fence value this frame rode (submission acceptance,
            // independent of present verdict).
            FenceCompletionValue m_last_submit_value{kFenceValueNone};
        };
        void enableGridObservations(const bool enabled) noexcept {
            m_observe_grid = enabled;
        }

        void enableFrameWorkObservations(const bool enabled) noexcept {
            m_observe_work = enabled;
        }

        void failOwnerProvisionForTest(const std::error_code error) noexcept {
            m_test_provision_failure = error;
        }

        void setABProvisionFrontierForTest(const std::optional<FenceCompletionValue> completed) noexcept {
            m_test_ab_provision_frontier = completed;
        }

        [[nodiscard]] RenderDiagnostics renderDiagnostics() const noexcept {
            return m_diagnostics;
        }

        // Single handoff point for derived hosts: replaces the pending
        // staged payloads for this frame. The game's present/submit phases
        // must run between super_t::update()/render() to structurally
        // minimize the lifetime of the editor's private staging buffer.
        void submitGridStage(GridPass::GridStagedFrame stage, std::optional<u64> coverage_revision = {}) noexcept {
            m_grid_stage = std::move(stage);
            m_grid_coverage_revision = coverage_revision;
        }
        [[nodiscard]] GridPass::GridStagedFrame &beginGridStage() noexcept {
            m_grid_stage.resetForReuse();
            return m_grid_stage;
        }

        [[nodiscard]] GridPass::GridStagedFrame &gridStageForProvisioning() noexcept {
            return m_grid_stage;
        }

        void provisionTriangleStage(std::size_t count);
        void deferClientFrame() noexcept;

        [[nodiscard]] TrianglePass::TriangleStagedFrame &beginTriangleStage() noexcept {
            m_triangle_stage.m_instances.clear();
            return m_triangle_stage;
        }
        [[nodiscard]] WorldOffer sealedWorldOffer(const WorldUpdateTicket &writer) noexcept;
        [[nodiscard]] WorldBoundary editorBoundary_() const noexcept;
        [[nodiscard]] std::error_code submitGridWorld(std::shared_ptr<const GridWorldCommand> command);
        void submitTriangleStage(TrianglePass::TriangleStagedFrame stage) noexcept {
            m_triangle_stage = std::move(stage);
        }

    private:
        void buildRenderRequest_(RenderFrameRequest &request, FramePacket packet);
        [[nodiscard]] std::error_code provisionRenderWork_(
            const RenderFrameRequest &request, const PresentationGrid &grid, const PictureDecision &decision);
        [[nodiscard]] SurfaceWindowSnapshot windowSnapshot_(const FramePacket &packet) const noexcept;
        u64 m_frame_capture_sequence{}; // Main-side monotonically reserved identity.
        u64 m_frame_capture_success_sequence{}; // Main-side completed clean result.
        u64 m_frame_capture_attempted_sequence{}; // Worker-side duplicate suppression.
        bool m_observe_grid{false};
        bool m_observe_work{};
        std::error_code m_test_provision_failure{};
        std::optional<FenceCompletionValue> m_test_ab_provision_frontier{};
        std::optional<FrameWorkCounts> m_client_work_start{};
        bool m_frame_capture_requested{}; // Main-side request transport.
        bool m_frame_capture_eligible{true}; // Main-side current-frame UI readiness.
        bool m_frame_capture_armed{}; // Main-side once-per-owner admission.

        [[nodiscard]] std::error_code executeGridWorld_(const GridWorldCommand &command, GridWorldResult &result);

        RenderDiagnostics m_diagnostics{};

    private:
        // Lane-side execution. Never touches the live Window, camera,
        // input, services (resolved at install), or the live ImGui
        // frontend — only the owned packet, the detached UI data, and
        // lane-confined GPU state. Ownership never transfers: passes stay
        // editor-owned, the scene stays client-owned, snapshots stay game-owned.
        [[nodiscard]] virtual std::error_code executeRenderWork_(
            const RenderFrameRequest &request, RenderFrameResult &out_result);

        // ------------------------------------------------------------------
        // presentation and stage settlement
        // ------------------------------------------------------------------

        struct RenderAttempt {
            const RenderFrameRequest &m_request;
            RenderFrameResult &m_result;
            const ITimerClock *m_clock;
            RenderCpuObservations &m_cpu;
            SurfaceGeneration m_prepared_surface_generation;
            std::optional<u32> m_injected_stage;
            bool m_reject_prepared_scene{};
            bool m_scene_inputs_active{};
            bool m_slab_work_armed{};
            bool m_lighting_armed{};
        };

        struct PreparedPicture {
            DesiredPicture m_desired;
            PictureDecision m_decision;
        };

        struct SceneAttempt {
            const CameraSnapshot &m_camera;
            const PresentationGrid &m_grid;
            std::variant<LiveAB, GridPass::ReleasedSceneFacts> m_source;
            WorldLightingFrame m_lighting{};
            GridWorldIdentity m_world{};
            std::optional<GridParticlePresentationIdentity> m_stationary_particles{};
            u64 m_coverage{};
            u64 m_serial{};
            GridPass::SceneStaging m_staging{};
        };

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

        [[nodiscard]] Expected<std::optional<PresentationGrid>> claimRenderWork_(
            const RenderFrameRequest &request, RenderFrameResult &result);
        [[nodiscard]] Expected<std::optional<PreparedPicture>> selectRenderWork_(
            const RenderFrameRequest &request, RenderFrameResult &result, const PresentationGrid &grid);
        [[nodiscard]] OwnerAvailability pictureAvailability_(const RenderFrameRequest &request);
        void beginRenderAttempt_(RenderAttempt &attempt);
        void collectRenderAttempt_(const RenderAttempt &attempt);
        void releaseSceneInputs_(const RenderAttempt &attempt) noexcept;
        [[nodiscard]] Expected<std::optional<SceneAttempt>> prepareSelectedScene_(
            RenderAttempt &attempt, const PreparedPicture &picture);

        [[nodiscard]] std::error_code validateSceneInputs_(const RenderFrameRequest &request);
        [[nodiscard]] Expected<bool> prepareScene_(RenderAttempt &attempt, SceneAttempt &scene);
        [[nodiscard]] Expected<bool> stageLiveInputs_(
            RenderAttempt &attempt, GridPass::SceneStaging &staging, rhi::IDevice &device);
        [[nodiscard]] Expected<bool> beginSceneTargets_(
            RenderAttempt &attempt, const SceneAttempt &scene, rhi::IDevice &device, float cell_size);
        [[nodiscard]] std::error_code updateScenePasses_(
            const RenderFrameRequest &request, const WorldLightingControls &lighting);
        [[nodiscard]] std::error_code drawSceneContent_(
            const DrawContext &context, const RenderAttempt &attempt, const GridPass::ReleasedSceneFacts *released);

        [[nodiscard]] std::error_code drawSceneTransparency_(
            const DrawContext &context, const RenderAttempt &attempt, const GridPass::ParticleLayerRaster &raster,
            rhi::ITextureView *opaque_depth, bool stationary_particles = false);
        void executeSceneStage_(RenderAttempt &attempt, SceneAttempt &scene);
        void submitSceneStage_(
            RenderAttempt &attempt, SceneAttempt &scene, const rhi::RenderPassDesc &desc, const DrawSubmission &draw,
            PreRenderCallback prepare, PostRenderCallback finalize, const ERenderPreparation &preparation);
        void publishSceneReceipt_(const RenderAttempt &attempt, const SceneAttempt &scene);

        [[nodiscard]] PostProcessPass::PictureSource resolvePictureSource_(
            const RenderAttempt &attempt, const SceneAttempt &scene, PostProcessPass::AppliedPictureKey key);
        void executeResolveStage_(
            RenderAttempt &attempt, const SceneAttempt &scene, const PostProcessPass::AppliedPictureKey &key);

        [[nodiscard]] std::error_code executePresentStage_(RenderAttempt &attempt, const PictureDecision &decision);
        void presentPicture(PictureReadLease picture, RenderAttempt &attempt);
        void presentNoWorld_(RenderAttempt &attempt);
        void submitPresentPasses_(RenderAttempt &attempt, std::span<SurfaceRenderPass> passes, bool capture);
        void settlePicturePresent_(
            RenderAttempt &attempt, PictureReadLease picture, const PostProcessPass::PictureSource &source,
            bool inspection_active);
        [[nodiscard]] std::error_code finishRenderAttempt_(const RenderAttempt &attempt);

        [[nodiscard]] static FrameWorkCounts frameWorkCounts_() noexcept;
        [[nodiscard]] static FrameTraceEvent tracePacket_(
            const RenderFrameRequest &request, const char *event, const char *phase, int2 target = zero_v) noexcept;
        static void traceStageSettlement_(FrameTraceEvent &event, const RenderStageResult &stage) noexcept;
        void traceObsoleteSurface_(const RenderFrameRequest &request);
        void tracePictureSelection_(const RenderAttempt &attempt, const PreparedPicture &picture);
        [[nodiscard]] FrameTraceEvent traceScene_(
            const RenderAttempt &attempt, const SceneAttempt &scene, const char *stage, const char *phase, int2 extent);
        void traceSceneCapacity_(
            const RenderAttempt &attempt, const SceneAttempt &scene, const char *phase, int2 extent,
            std::error_code error);
        void traceSceneSubmit_(const RenderAttempt &attempt, const SceneAttempt &scene, ERenderPreparation preparation);
        void traceResolveStage_(
            const RenderAttempt &attempt, const SceneAttempt &scene, const RenderStageResult *settled);
        void tracePresent_(
            const RenderAttempt &attempt, PictureReadLease picture, const PostProcessPass::PictureSource &source,
            const RenderStageResult *settled);
        void traceNoWorld_(const RenderAttempt &attempt);
        void traceStageCapacity_(const RenderFrameRequest &request, u32 dropped_stage, std::error_code error);

        // Submission acceptance is independent of present: every participant
        // stamps off the accepted SUBMIT value (lastSubmitted advancement),
        // never off the present verdict.
        // Lane-side stage settlement. Every stage records its own submit fate
        // and accepted value; acceptance commits the stage's owned state once,
        // a definite rejection commits nothing, and a possibly-executed submit
        // quarantines dependent resources (never a retry or in-place rollback).
        [[nodiscard]] u64 settleSceneStage_(
            RenderFrameResult &out, FenceCompletionValue before, std::error_code error) noexcept;
        void settleResolveStage_(
            RenderFrameResult &out, FenceCompletionValue before, std::error_code error,
            PostProcessPass::PictureSource source) noexcept;
        void settlePresentStage_(RenderFrameResult &out, FenceCompletionValue before, std::error_code error) noexcept;
        // Definitely-unsubmitted release for A's armed owners (lighting
        // attempt, reconstruction pending frame, post pending frame).
        void discardUnsubmittedStages_() noexcept;

        // Owned packet staged by update() for render(); cleared on consume.
        std::optional<FramePacket> m_frame_packet{};
        FrameRequestSlots m_inline_frame_slots{};
        DetachedUiDrawData m_discarded_ui{};
        DetachedUiCapacity m_ui_capacity{16'384u, 32'768u, 512u, 0u};
        bool m_ui_capacity_pending{true};
        bool m_client_frame_deferred{};

        // Startup-boundary service captures for the lane executor (resolved
        // once at initialize, never mid-frame on the worker).
        safe_ptr<IRhiService> m_lane_rhi_service{};
        safe_ptr<IShaderService> m_lane_shader_service{};
        u64 m_lane_dropped_frames{0u};
        u64 m_active_coverage_revision{};
        GridWorldIdentity m_active_coverage_world{};
        std::optional<u64> m_grid_coverage_revision{};
        u64 m_editor_device_owner{};
        std::atomic<u64> m_editor_world_incarnation{};

        [[nodiscard]] static PostProcessPass::AppliedPictureKey pictureKey_(
            const RenderFrameRequest &request, const PresentationGrid &grid, SurfaceIdentity surface) noexcept;
        void mirrorReleasedScene_() noexcept;
        void invalidateReleasedScene_() noexcept;

        std::optional<mesh::SceneAsset> m_scene{};
        Array<image::ImageAsset> m_images{};
        TrianglePass::UploadedScene m_uploaded_scene{};

        // Resolves the stage-A/B attachment views for this frame (scene color
        // and post output), recreating a cached view only when its texture
        // identity changed.
        [[nodiscard]] std::error_code resolveStageAttachments_();
        void releaseStageTargets_() noexcept;

        std::unique_ptr<Player> m_player{};
        std::unique_ptr<Camera> m_camera{};
        std::unique_ptr<ICameraController> m_camera_controller{};
        std::unique_ptr<WindowInputContext> m_main_input_context{};
        std::unique_ptr<InputMapping> m_camera_input_mapping{};
        std::unique_ptr<IUIService> m_ui_service{};
        std::unique_ptr<WindowViewport> m_main_viewport{};
        std::unique_ptr<TrianglePass> m_triangle_pass{};
        std::unique_ptr<GridPass> m_grid_pass{};
        std::unique_ptr<PostProcessPass> m_post_process{};
        std::unique_ptr<ReconstructionPass> m_reconstruction{};
        GridRenderTuning m_grid_tuning{};
        PostProcessSettings m_post_settings{};
        u32 m_pixel_scale{3u};
        LightingInspectionSettings m_inspection{};
        i32 m_sky_hour{-1};
        float m_cell_size_m{1.0f};
        WorldLightingControls m_lighting{};
        rhi::ComPtr<rhi::ITextureView> m_scene_color_view{};
        rhi::ComPtr<rhi::ITextureView> m_post_output_view{};
        std::array<std::optional<SlabWorkSample>, kSlabRetirementCapacity> m_pending_slab_work{};
        const rhi::ITexture *m_scene_color_texture{};
        const rhi::ITexture *m_post_output_texture{};
        // Main-boundary active-presentation clock (suspension excluded) and the
        // camera-cut generation that resets screen history.
        TimeSpan m_active_elapsed{};
        u64 m_camera_cut_generation{};
        SceneRenderSettings m_scene_render_settings{};
        bool m_msaa_upsampling{true};
        bool m_msaa_committed{true};
        // TESTS ONLY: arm the renderer's possibly-executed submit failure for
        // one stage (kRenderStage*) of the next executed frame. Production
        // never sets it; see setInjectedStageSubmitFailureForTest.
        std::optional<u32> m_test_stage_failure{};
        bool m_test_reject_prepared_scene{};

        // Background-drag actuator @ detector priority; registrar == owner.
        // Routing-owned latch; actuator borrows it (detach-before-destroy).
        std::unique_ptr<InputBackgroundLatch> m_input_background_latch{};

        IInputService::DeviceCallback::Handle m_device_disconnected_handle{};
        // Lifetime rule: the device-disconnected broadcast stores a
        // non-owning function_ref view, so this member owns the callable;
        // initialize() assigns it before subscribing a view of it, and
        // shutdown() resets the handle before member destruction.
        std23::move_only_function<std::error_code(const IInputDevice &)> m_on_device_disconnected{};
        bool m_input_latch_initialized{false};
    };
}
