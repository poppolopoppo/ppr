module;

export module engine.app:ui.widgets.performance;

import :scene.camera;
import engine.core;
import std;

export namespace pP::ui {
    // ------------------------------------------------------------------
    // visual reproduction metadata
    // ------------------------------------------------------------------

    /// The profile and camera borrow the caller's active frame data for the
    /// synchronous draw. Zero edge or cells-per-metre means unavailable.
    struct ReproductionInfo final {
        std::string_view m_world{};
        std::optional<u64> m_seed{};
        const CameraSnapshot *m_camera{};
        u32 m_edge_cells{};
        u32 m_cells_per_metre{};
    };

    [[nodiscard]] std::string formatReproduction(const ReproductionInfo &reproduction);

    enum class EScreenshotState : u8 {
        unavailable,
        ready,
        pending,
        failed
    };

    // ------------------------------------------------------------------
    // timing statistics
    // ------------------------------------------------------------------

    struct TimingStatistics {
        float m_average{};
        float m_p50{};
        float m_p95{};
        float m_p99{};
        float m_minimum{};
        float m_maximum{};
        u64 m_over_budget{};
    };

    // ------------------------------------------------------------------
    // performance widget
    // ------------------------------------------------------------------

    struct GpuPassSample {
        std::string m_label{};
        float m_milliseconds{};
    };

    /// Which picture the presented frame showed. Retained frames reuse the
    /// latched picture and execute no scene work.
    enum class EFramePicture : u8 {
        live,
        retained,
        absent,
    };

    /// One presented frame: what it showed and, once all submitted
    /// stages retired, their per-stage GPU cost. Missing aggregates are
    /// gaps, never carried-forward values. Members carry no initializers so
    /// the type stays trivial for RingBuffer; construct records with `{}`.
    struct FrameExecutionRecord {
        u64 m_frame;
        EFramePicture m_picture;
        bool m_has_aggregate;
        float m_stage_ms[3];
    };

    /// Per-stage GPU cost of one retired frame, in stage order
    /// (scene, resolve, present).
    struct FrameGpuBreakdown {
        float m_scene{};
        float m_resolve{};
        float m_present{};
    };

    /// One main-thread update: total wall time plus the fixed update-phase
    /// split (UI observation, selection/input, sim/admission, panel/UI).
    /// Phases a frame skipped stay zero. No initializers so the type stays
    /// trivial for RingBuffer; construct samples with `{}`.
    struct MainTickSample {
        float m_total;
        float m_phases[4];
    };

    /// Client-owned CPU and asynchronously completed GPU timing telemetry. Sampling never drives frame admission.
    class PerformanceWidget {
    public:
        static constexpr std::size_t kWindow = 240u;
        static constexpr std::size_t kGpuPassCapacity = 16u;
        static constexpr std::size_t kMainTickPhaseCount = 4u;
        static constexpr std::array<const char *, kMainTickPhaseCount> kMainTickPhaseNames{
            "UI observation", "Selection/input", "Sim/admit", "Panel"};
        static constexpr float kBudgetMs = 1000.0f / 60.0f;

        void observe(float frame_ms, float render_ms) noexcept;
        void observeFrameInterval(float milliseconds) noexcept;
        void observeRenderExecution(float milliseconds) noexcept;
        void observeGpu(u64 submission, float milliseconds) noexcept;
        void observeGpuPasses(u64 submission, std::span<const GpuPassSample> passes) noexcept;
        void noteFrameExecution(u64 frame, EFramePicture picture) noexcept;
        void observeFrameAggregate(u64 frame, const FrameGpuBreakdown &stages) noexcept;
        void observeMainTick(u64 frame, const MainTickSample &sample) noexcept;
        void setGpuPasses(std::span<const GpuPassSample> passes) noexcept;
        void draw(float bottom_inset) const;

        [[nodiscard]] std::span<const GpuPassSample> gpuPasses() const noexcept {
            return std::span{m_gpu_passes}.first(m_gpu_pass_count);
        }

        /// Draw the existing histories in the caller's current window; no window ownership or positioning.
        void drawContents() const;

        [[nodiscard]] std::size_t gpuSampleCount() const noexcept;
        [[nodiscard]] const TimingStatistics &gpuStatistics() const noexcept;
        [[nodiscard]] std::size_t sampleCount() const noexcept;
        [[nodiscard]] const TimingStatistics &frameStatistics() const noexcept;
        [[nodiscard]] const TimingStatistics &renderStatistics() const noexcept;
        [[nodiscard]] std::size_t frameExecutionCount() const noexcept;
        [[nodiscard]] const FrameExecutionRecord &frameExecutionAt(std::size_t index) const noexcept;
        [[nodiscard]] std::size_t frameAggregateCount() const noexcept;
        [[nodiscard]] const TimingStatistics &frameAggregateStatistics() const noexcept;
        [[nodiscard]] std::size_t mainTickCount() const noexcept;
        [[nodiscard]] const TimingStatistics &mainTickStatistics() const noexcept;
        [[nodiscard]] const TimingStatistics &mainPhaseStatistics(std::size_t phase) const noexcept;
        [[nodiscard]] float framesPerSecond() const noexcept;

    private:
        struct CpuHistory {
            RingBuffer<float, kWindow> m_samples{};
            TimingStatistics m_statistics{};
            u32 m_until_refresh{};

            void observe(float milliseconds) noexcept;
        };
        CpuHistory m_frame{}, m_render{};
        RingBuffer<FrameExecutionRecord, kWindow> m_frame_executions{};
        u64 m_last_execution_frame{};
        u64 m_last_main_tick_frame{};
        RingBuffer<MainTickSample, kWindow> m_main_ticks{};
        TimingStatistics m_aggregates{};
        TimingStatistics m_main_tick{};
        std::array<TimingStatistics, kMainTickPhaseCount> m_main_phases{};
        RingBuffer<float, kWindow> m_gpu_samples{};
        TimingStatistics m_gpu{};
        u64 m_gpu_submission{};
        std::array<GpuPassSample, kGpuPassCapacity> m_gpu_passes{};
        u32 m_gpu_pass_count{};
        u64 m_gpu_pass_submission{};
    };
}
