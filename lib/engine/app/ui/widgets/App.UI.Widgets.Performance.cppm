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

    enum class EGpuCommandTiming : u8 {
        not_executed,
        not_instrumented,
        pending,
        retired,
        unsupported,
    };

    /// Client-owned CPU and asynchronously completed GPU timing telemetry. Sampling never drives frame admission.
    class PerformanceWidget {
    public:
        static constexpr std::size_t kWindow = 240u;
        static constexpr std::size_t kGpuPassCapacity = 16u;
        static constexpr std::size_t kGpuStageCount = 3u;
        static constexpr float kBudgetMs = 1000.0f / 60.0f;

        void observe(float frame_ms, float render_ms) noexcept;
        void observeFrameInterval(float milliseconds) noexcept;
        void observeRenderExecution(float milliseconds) noexcept;
        void observeGpu(u64 submission, float milliseconds) noexcept;
        void observeGpuPasses(u64 submission, std::span<const GpuPassSample> passes) noexcept;
        void setGpuPasses(std::span<const GpuPassSample> passes) noexcept;
        void setGpuStageTimings(u64 frame, const std::array<EGpuCommandTiming, kGpuStageCount> &stages) noexcept;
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

    private:
        struct CpuHistory {
            RingBuffer<float, kWindow> m_samples{};
            TimingStatistics m_statistics{};
            u32 m_until_refresh{};

            void observe(float milliseconds) noexcept;
        };
        CpuHistory m_frame{}, m_render{};
        RingBuffer<float, kWindow> m_gpu_samples{};
        TimingStatistics m_gpu{};
        u64 m_gpu_submission{};
        std::array<GpuPassSample, kGpuPassCapacity> m_gpu_passes{};
        std::optional<u64> m_gpu_stage_frame{};
        std::array<EGpuCommandTiming, kGpuStageCount> m_gpu_stage_timings{};
        u32 m_gpu_pass_count{};
        u64 m_gpu_pass_submission{};
    };
}
