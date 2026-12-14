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
    // generic profiling scopes
    // ------------------------------------------------------------------

    /// Which picture the presented frame showed. Retained frames reuse the
    /// latched picture and execute no scene work; rejected frames executed
    /// nothing at all.
    enum class EFramePicture : u8 {
        live,
        retained,
        absent,
        rejected,
    };

    /// Why a presented frame had its picture. Retained frames reuse the
    /// latched picture; rejected frames name the admission/drop reason.
    enum class EFrameReason : u8 {
        none,
        retained_latched,
        rejected_writer_sealed,
        rejected_stale_boundary,
        rejected_obsolete_surface,
        rejected_queue_full,
        rejected_stage_capacity,
        rejected_client_capacity,
        rejected_unknown,
        absent_no_world,
    };

    /// One measured scope published by a producer. `m_id` is the stable
    /// identity and history key; `m_parent` (empty for a lane root) and
    /// `m_lane` place it in the tree and timeline. `m_order` orders siblings.
    /// Producers own the strings for the duration of the publish call; the
    /// widget copies them on first sight.
    struct ProfileScopeSample {
        std::string_view m_id{};
        std::string_view m_label{};
        std::string_view m_lane{};
        std::string_view m_parent{};
        float m_milliseconds{};
        u32 m_order{};
        /// False for a sample that overlaps its parent instead of partitioning
        /// it (for example a fence wait already included in CPU phase spans).
        /// Such a scope still appears in the table and statistics, but it does
        /// not subdivide the parent bar.
        bool m_partitions_parent{true};
    };

    /// One ordered thread/lane. A new lane appears by publishing it; the panel
    /// builds its timeline row and table branch automatically.
    struct ProfileLane {
        std::string_view m_id{};
        std::string_view m_label{};
        u32 m_order{};
    };

    /// Scopes published for one frame. Producers may publish partial sets (for
    /// example the main lane during update, then render/GPU when the result
    /// drains); the widget merges by frame id.
    struct ProfileFrame {
        std::span<const ProfileLane> m_lanes{};
        std::span<const ProfileScopeSample> m_scopes{};
    };

    /// One presented frame for the execution strip.
    /// Members carry no initializers so the type stays trivial for RingBuffer;
    /// construct records with `{}`.
    struct FrameExecutionRecord {
        u64 m_frame;
        EFramePicture m_picture;
        EFrameReason m_reason;
    };

    /// Top-level presentation mode of the panel.
    enum class EPerformanceMode : u8 {
        compact,
        raw,
        details,
    };

    /// Client-owned CPU and asynchronously completed GPU timing telemetry.
    /// Sampling never drives frame admission.
    class PerformanceWidget {
    public:
        static constexpr std::size_t kWindow = 240u;
        static constexpr float kBudgetMs = 1000.0f / 60.0f;
        static constexpr std::size_t kWindowChoices = 2u;
        static constexpr std::array<std::size_t, kWindowChoices> kWindowSizes{120u, 240u};

        PerformanceWidget();

        void setFrameBudget(float milliseconds) noexcept;
        void observeFrameInterval(u64 frame, float milliseconds) noexcept;
        void observeProfileScopes(u64 frame, const ProfileFrame &profile) noexcept;
        void noteFrameExecution(u64 frame, EFramePicture picture, EFrameReason reason = EFrameReason::none) noexcept;
        void draw(float bottom_inset) const;

        /// Draw the panel body in the caller's current window; no window ownership or positioning.
        /// The Details body is game-owned, so the host supplies it (and an
        /// optional toolbar-tail action such as the screenshot button).
        using PanelCallback = void (*)(void *context);
        void drawContents(
            PanelCallback details = nullptr, void *details_context = nullptr, PanelCallback toolbar_tail = nullptr,
            void *toolbar_context = nullptr) const;

        [[nodiscard]] std::size_t sampleCount() const noexcept;
        [[nodiscard]] const TimingStatistics &frameStatistics() const noexcept;
        [[nodiscard]] std::size_t scopeCount() const noexcept;
        [[nodiscard]] std::size_t laneCount() const noexcept;
        /// Statistics for a scope by stable id; zeroed when unknown. Lets a
        /// producer or test query any scope without the panel naming it.
        [[nodiscard]] TimingStatistics scopeStatistics(std::string_view id) const noexcept;
        /// Most recently observed value for a scope, regardless of frame order.
        [[nodiscard]] float scopeValue(std::string_view id) const noexcept;
        [[nodiscard]] float framesPerSecond() const noexcept;
        [[nodiscard]] EPerformanceMode mode() const noexcept {
            return m_mode;
        }
        [[nodiscard]] bool paused() const noexcept {
            return m_paused;
        }
        void setMode(EPerformanceMode mode) noexcept {
            m_mode = mode;
        }
        void setPaused(bool paused) noexcept {
            m_paused = paused;
        }

    private:
        // A rolling history keyed by presented frame id so a skipped frame
        // cannot shift one series against another.
        struct ScopeHistory {
            RingBuffer<float, kWindow> m_samples{};
            RingBuffer<u64, kWindow> m_frames{};
            TimingStatistics m_statistics{};
            u32 m_until_refresh{};

            void observe(u64 frame, float milliseconds, float budget) noexcept;
            void refresh(float budget) noexcept;
            [[nodiscard]] std::optional<float> valueIfPresent(u64 frame) const noexcept;
            [[nodiscard]] float valueFor(u64 frame) const noexcept;
        };

        struct ScopeEntry {
            std::string m_id{};
            std::string m_label{};
            std::string m_lane{};
            std::string m_parent{};
            u32 m_order{};
            u32 m_color{};
            bool m_partitions_parent{true};
            float m_last{};
            ScopeHistory m_history{};
        };

        struct LaneEntry {
            std::string m_id{};
            std::string m_label{};
            u32 m_order{};
            u32 m_color{};
        };

        // Timing summary of one raw-table row. Rows are built from the scope
        // tree, never from a hardcoded list of scopes.
        struct MetricRow {
            std::string_view m_label{};
            const char *m_category{};
            u8 m_depth{};
            u32 m_color{};
            float m_current{};
            TimingStatistics m_statistics{};
        };

        [[nodiscard]] ScopeEntry *findScope(std::string_view id) noexcept;
        [[nodiscard]] const ScopeEntry *findScope(std::string_view id) const noexcept;
        ScopeEntry *ensureScope(const ProfileScopeSample &sample) noexcept;
        LaneEntry *ensureLane(const ProfileLane &lane) noexcept;
        void sortLanes() noexcept;
        [[nodiscard]] const LaneEntry *findLane(std::string_view id) const noexcept;
        [[nodiscard]] std::size_t collectChildren(
            std::span<const ScopeEntry *> out, std::string_view parent, std::string_view lane,
            bool partitioning_only) const noexcept;
        [[nodiscard]] u64 displayedFrame() const noexcept;
        [[nodiscard]] std::size_t collectMetricRows(std::span<MetricRow> rows, u64 frame) const noexcept;
        void appendScopeRows(
            std::span<MetricRow> rows, std::size_t &count, std::string_view parent, u8 depth, u64 frame,
            std::string_view lane_id, const char *category) const noexcept;
        [[nodiscard]] std::optional<float> laneValueFor(std::string_view lane, u64 frame) const noexcept;
        [[nodiscard]] float laneTotalFor(std::string_view lane, u64 frame) const noexcept;
        [[nodiscard]] TimingStatistics laneStatistics(std::string_view lane) const noexcept;
        [[nodiscard]] float lastScopeValue(std::string_view id) const noexcept;
        [[nodiscard]] float scopeValueFor(std::string_view id, u64 frame) const noexcept;
        [[nodiscard]] std::size_t executionCount(EFramePicture picture) const noexcept;

        void drawToolbar(float width, PanelCallback toolbar_tail, void *toolbar_context) const;
        void drawCompactHud(float width) const;
        void drawRawTables(float width) const;
        void drawHistory(float width, bool header) const;
        void drawWaterfall(float width, bool header) const;
        void drawRootCause(float width) const;
        void drawTelemetryTable(float width) const;
        [[nodiscard]] bool exportTelemetryCsv() const;

        ScopeHistory m_frame{};
        std::vector<ScopeEntry> m_scopes{};
        std::vector<LaneEntry> m_lanes{};
        RingBuffer<FrameExecutionRecord, kWindow> m_frame_executions{};
        u32 m_next_color{};
        float m_budget_ms{kBudgetMs};

        // Panel-local presentation state. Mutable because drawContents() is a
        // const view of the sampled data but owns its own interaction state.
        mutable EPerformanceMode m_mode{EPerformanceMode::compact};
        mutable bool m_paused{};
        mutable bool m_export_requested{};
        mutable bool m_export_ok{};
        mutable std::array<char, 64> m_filter{};
        mutable i32 m_table_tab{};
        mutable std::optional<u64> m_selected_frame{};
        mutable std::size_t m_window_choice{1u};
    };
}
