module;

export module game.application:diagnostics;

import :world_job;
import engine.core;
import engine.app;
import engine.sim;
import game.profile_capture;
import std;

namespace pP::game {
    // ------------------------------------------------------------------
    // profile capture readiness
    // ------------------------------------------------------------------

    struct ProfileFrames {
        GridWorldIdentity m_world{};
        u64 m_frame{};
        double m_last_seconds{}, m_active_seconds{};
        u32 m_accepted{}, m_ui_only{}, m_rejected{};

        void observe(const RenderFrameResult &result) noexcept;
    };
}

export namespace pP::game {
    // ------------------------------------------------------------------
    // Frame telemetry and asynchronous GPU stage correlation
    // ------------------------------------------------------------------

    struct PresentationStatistics {
        u64 m_frames{};
        float m_last_ms{}, m_average_ms{}, m_max_ms{};
        float m_live_hz{}, m_redraw_hz{}, m_repeat_hz{}, m_drop_hz{}, m_client_hz{}, m_world_hz{};
        u32 m_matches{}, m_fences{};
        float m_latency_ms{}, m_latency_p95_ms{}, m_admit_ms{}, m_queue_ms{}, m_prepare_ms{}, m_present_ms{},
            m_acquire_ms{};
        SurfaceFenceTiming m_fence{};
    };

    class GameTelemetry {
        struct ProfileScopeBatch;
        std::optional<RenderExecutionSample> m_last_execution{};
        std::optional<TimePoint> m_last_present{};
        std::optional<WorldBoundary> m_last_boundary{};
        TimePoint m_window_start{};
        PresentationStatistics m_presentation{};
        u32 m_live{}, m_redraw{}, m_repeat{}, m_dropped{}, m_updates{}, m_world_changes{};
        void observePresentation_(const RenderFrameResult &result) noexcept;

        // A superseded commit can go unseen. Only match the exact first
        // successful presentation, never a later world or a repeated picture.
        struct Commit {
            WorldBoundary m_boundary{};
            TimePoint m_time{};
        };
        std::array<Commit, 8> m_commits{};
        struct LatencyWindow {
            std::array<float, 128> m_totals{};
            u32 m_count{}, m_fences{};
            float m_admit{}, m_queue{}, m_prepare{}, m_present{}, m_acquire{};
            SurfaceFenceTiming m_fence{};
        };
        LatencyWindow m_latency{};
        void matchCommit_(const RenderFrameResult &result) noexcept;
        void finishLatencyWindow_() noexcept;

        // Newest accepted scene submissions, used to attach the asynchronous
        // HRC lighting solve to the frame that produced it.
        struct SceneSubmissionFrame {
            FenceCompletionValue m_submission{};
            u64 m_frame{};
            bool m_valid{};
        };
        static constexpr std::size_t kSceneSubmissionFrameCapacity = 8u;
        std::array<SceneSubmissionFrame, kSceneSubmissionFrameCapacity> m_scene_submission_frames{};
        u32 m_scene_submission_frame_cursor{};
        FenceCompletionValue m_last_published_hrc_submission{kFenceValueNone};

        // A live or retained frame's submitted GPU stages retire across editor
        // drains. Publish its aggregate only when every expected stage has a
        // measurement so the panel never shows partial A+B or A+B+C work.
        struct PendingGpuFrame {
            struct Stage {
                FenceCompletionValue m_submission{};
                float m_milliseconds{};
                std::array<std::optional<float>, kGpuSceneRangeCount> m_scene_ranges{};
                bool m_expected{};
                bool m_retired{};
            };
            std::array<Stage, kRenderStageCount> m_stages{};
            u64 m_frame_id{};
            u32 m_expected{};
            u32 m_retired{};
            bool m_active{};
        };
        static constexpr std::size_t kPendingGpuFrameCapacity = 8u;
        std::array<PendingGpuFrame, kPendingGpuFrameCapacity> m_pending_gpu_frames{};

        // Recent frames whose GPU aggregate was published. The HRC solve may
        // arrive before or after that aggregate; this prevents orphaned
        // Lighting children when the aggregate was never published at all.
        static constexpr std::size_t kPublishedGpuFrameCapacity = 8u;
        std::array<u64, kPublishedGpuFrameCapacity> m_published_gpu_frames{};
        u32 m_published_gpu_frame_cursor{};

        pP::ui::PerformanceWidget m_performance_widget{};
        void observeGpuTimings_(const RenderFrameResult &frame);
        void registerPendingGpuFrame_(const RenderFrameResult &frame) noexcept;
        void collectPendingGpuStage_(
            const u64 frame_id, const u32 stage, const FenceCompletionValue submission,
            const GpuFrameTiming &timing) noexcept;
        void publishPendingGpuFrame_(const PendingGpuFrame &entry) noexcept;
        void appendGpuStageScopes_(
            ProfileScopeBatch &scopes, const PendingGpuFrame::Stage &stage, const u32 index) noexcept;
        void recordSceneSubmission_(const FenceCompletionValue submission, const u64 frame) noexcept;
        [[nodiscard]] std::optional<u64> frameForSceneSubmission_(const FenceCompletionValue submission) const noexcept;
        [[nodiscard]] bool gpuAggregateKnown_(const u64 frame) const noexcept;
        void publishLightingScopes_(const RenderFrameResult::HrcTimingSample &timing) noexcept;
        void publishRenderScopes_(const RenderFrameResult &result) noexcept;

    public:
        void noteCommit(WorldBoundary boundary, TimePoint now) noexcept;
        [[nodiscard]] const PresentationStatistics &presentation() const noexcept {
            return m_presentation;
        }

        [[nodiscard]] float laneExecuteMs() const noexcept {
            return m_last_execution ? std::chrono::duration<float, std::milli>(m_last_execution->m_execution).count()
                                    : 0.0f;
        }


        [[nodiscard]] pP::ui::PerformanceWidget &widget() noexcept {
            return m_performance_widget;
        }
        [[nodiscard]] const std::optional<RenderExecutionSample> &lastExecution() const noexcept {
            return m_last_execution;
        }
        static constexpr std::size_t kMainTickPhaseCount = 4u;
        void observe(const RenderFrameResult &result);
        void publishMain(const u64 frame, const float total, const std::span<const float> phases) noexcept;
    };
}

namespace pP::game {
    // ------------------------------------------------------------------
    // Runtime observations and capture ownership
    // ------------------------------------------------------------------

    /// Only a matching attempted readback consumes an automated capture.
    [[nodiscard]] std::optional<std::error_code> takeFrameCapture(
        std::optional<u64> &sequence, const RenderFrameResult &frame) noexcept;

    struct GameDiagnostics {
    private:
        struct PendingScreenshot {
            std::filesystem::path m_destination{};
            std::string m_reproduction{};
            std::optional<u64> m_frame{};
            std::chrono::sys_seconds m_utc{};
            u64 m_sequence{};
        };

        std::optional<PendingScreenshot> m_screenshot{};
        std::string m_saved_screenshot_path{};

    public:
        game::GameTelemetry m_telemetry{};
        std::optional<std::filesystem::path> m_capture_frame_path{};
        std::optional<u64> m_capture_frame_sequence{};
        std::unique_ptr<game::IProfileCaptureSdk> m_profile_sdk{};
        std::unique_ptr<game::ProfileCapture> m_profile_capture{};
        float m_main_ms_last{0.0f};
        bool m_worldgen_report{};
        std::atomic<bool> m_capture_frame_complete{};
        bool m_inspection_capture_requested{};

        [[nodiscard]] bool capturePending() const noexcept {
            return screenshotPending() or m_capture_frame_sequence;
        }
        [[nodiscard]] bool screenshotPending() const noexcept {
            return m_screenshot.has_value();
        }
        [[nodiscard]] const std::string &savedScreenshotPath() const noexcept {
            return m_saved_screenshot_path;
        }
        [[nodiscard]] pP::ui::EScreenshotState screenshotStatus(bool readback, bool exercising) const noexcept;
        [[nodiscard]] bool bindScreenshot(
            pP::ui::EScreenshotState status, std::optional<std::chrono::sys_seconds> requested, u64 frame,
            const pP::ui::ReproductionInfo &reproduction, std::string_view text,
            std23::function_ref<Expected<u64>()> admit);
        void settleScreenshot(const RenderFrameResult &result, std23::function_ref<std::error_code(u64)> rearm);
        [[nodiscard]] bool deferCaptureExit() const noexcept;
        [[nodiscard]] bool takeCaptureRequest() noexcept {
            return m_capture_deferred.exchange(false, std::memory_order_acq_rel) and
                   not m_capture_frame_sequence and
                   not m_capture_frame_complete.load(std::memory_order_acquire);
        }

        void observeProfileFrame(const RenderFrameResult &result) noexcept {
            if (m_profile_capture) {
                m_profile_frames.observe(result);
            }
        }
        [[nodiscard]] Expected<ProfileCaptureObservation> profileObservation(
            RenderLane *lane, std::optional<u64> tick, TimePoint now,
            std23::function_ref<EProfileCaptureBackend()> backend);

        [[nodiscard]] bool beginAcceptanceTrace();
        [[nodiscard]] Expected<EProfileCaptureSdkOperation> advanceAcceptanceTrace(RenderLane *lane, bool stationary);
        void requestSdk(EProfileCaptureSdkOperation operation, Renderer &renderer, EProfileCaptureBackend backend);
        void admitSdk(RenderLane *lane);
        /// A still-pending ticket after settlement means callback access is unproven.
        [[nodiscard]] std::error_code settleSdk(RenderLane *lane);
        [[nodiscard]] bool sdkPending() const noexcept {
            return m_sdk_result.m_operation != EProfileCaptureSdkOperation::none;
        }

    private:
        struct SdkResult {
            ProfileCaptureSdkStatus m_status{};
            std::error_code m_error{};
            EProfileCaptureSdkOperation m_operation{EProfileCaptureSdkOperation::none};
        };
        [[nodiscard]] Expected<std::optional<SdkResult>> advanceSdk(RenderLane *lane);

        bool m_screenshot_failed{};
        bool m_profile_backend_noted{};
        EProfileCaptureSdkOperation m_acceptance_trace{EProfileCaptureSdkOperation::none};
        mutable std::atomic<bool> m_capture_deferred{};
        ProfileFrames m_profile_frames{};
        u64 m_profile_last_tick{};
        SdkResult m_sdk_result{};
        std::unique_ptr<RenderLaneOperation> m_sdk_work{};
        std::optional<RenderLaneOperationTicket> m_sdk_ticket{};

        struct WorldgenPhaseObservation {
            u64 m_updates{}, m_presentations{};
            TimeSpan m_max_update_gap{}, m_max_update_work{}, m_max_presentation_gap{};
            TimeSpan m_gap_previous_update_work{};
            std::optional<RenderExecutionSample> m_gap_last_execution{};
            TimeSpan m_max_lane_execution{}, m_max_queue_delay{};
            u64 m_executions{};
            FrameAdmissionInterval m_gap_admission{};
            std::optional<RenderCpuObservations> m_max_cpu_frame{};
            TimePoint m_gap_start{}, m_gap_end{};
            u32 m_gap_previous_phase{};
        };

    public:
        static constexpr u32 kLiveWorldObservation = static_cast<u32>(colony::EWorldJobStage::staging) + 1u;

    private:
        std::array<WorldgenPhaseObservation, kLiveWorldObservation + 1u> m_worldgen_observations{};
        std::optional<TimePoint> m_last_update_observed{}, m_last_presentation_observed{};
        TimeSpan m_last_update_work{};
        std::optional<TimePoint> m_first_loading_observed{}, m_first_world_observed{};
        TimeSpan m_max_control_work{};
        TimeSpan m_max_control_gap{};
        TimeSpan m_max_render_work{};
        std::optional<TimePoint> m_last_control_observed{};
        u64 m_control_polls{}, m_world_commands_observed{}, m_peak_background_outstanding{};
        TimePoint m_observation_start{};
        u32 m_last_update_phase{};

    public:
        void start(TimePoint now) noexcept {
            m_observation_start = now;
        }

        [[nodiscard]] TimePoint startedAt() const noexcept {
            return m_observation_start;
        }

        void noteCommand() noexcept {
            ++m_world_commands_observed;
        }

        void beginControls(TimePoint now) noexcept;
        void endControls(TimeSpan elapsed) noexcept;
        void endRender(TimeSpan elapsed) noexcept;
        void endUpdate(u32 phase, TimeSpan elapsed) noexcept;
        void observeFrame(u32 phase, const RenderFrameResult &result, bool loading, TimePoint now) noexcept;
        void observeWorld(TimePoint now) noexcept;


        void beginUpdate(
            TimePoint now, u32 phase, const FrameAdmissionInterval &admission,
            const std::optional<RenderExecutionSample> &last) noexcept;
        void report(
            std::string_view profile, u64 seed, const FrameAdmissionObservations &admission,
            const ApplicationEditor::RenderDiagnostics &diagnostics) const;
    };
}
