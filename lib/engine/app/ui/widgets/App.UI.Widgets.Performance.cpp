module;
#include "pP/Macros.h"

module engine.app;
import :scene.camera;
import :ui.imgui;
import :ui.widgets.performance;
import engine.core;
import imgui;
import std;

namespace pP::ui {
    // ------------------------------------------------------------------
    // reproduction text shared by the panel and the capture sidecar
    // ------------------------------------------------------------------

    std::string formatReproduction(const ReproductionInfo &reproduction) {
        constexpr std::string_view unavailable{"unavailable"};
        std::string text;
        text.reserve(192u + reproduction.m_world.size());
        const auto out = std::back_inserter(text);
        std::format_to(out, "world   = {}", reproduction.m_world.empty() ? unavailable : reproduction.m_world);

        if (reproduction.m_seed) {
            std::format_to(out, "\nseed    = {} (0x{:016x})", *reproduction.m_seed, *reproduction.m_seed);
        } else {
            std::format_to(out, "\nseed    = {}", unavailable);
        }

        text += "\nedge    = ";
        if (reproduction.m_edge_cells != 0u) {
            std::format_to(out, "{} cells", reproduction.m_edge_cells);
        } else {
            text += unavailable;
        }
        if (reproduction.m_cells_per_metre != 0u) {
            std::format_to(out, " @ {:.6f} m", 1.0 / static_cast<double>(reproduction.m_cells_per_metre));
        } else if (reproduction.m_edge_cells != 0u) {
            std::format_to(out, " @ {}", unavailable);
        }

        const CameraSnapshot *const camera = reproduction.m_camera;
        if (camera != nullptr and std::isfinite(camera->m_origin.x) and std::isfinite(camera->m_origin.y)) {
            std::format_to(out, "\ncamera  = ({:.3f}, {:.3f}) m", float(camera->m_origin.x), float(camera->m_origin.y));
        } else {
            std::format_to(out, "\ncamera  = {}", unavailable);
        }

        const float half_height = camera != nullptr and camera->m_camera_mode == ECameraProjection::orthographic
                                      ? 0.5f * camera->m_viewport_size.y * camera->m_ortho_scale
                                      : 0.0f;
        if (std::isfinite(half_height) and half_height > 0.0f) {
            std::format_to(out, "\nzoom    = {:.3f} m half-height", half_height);
        } else {
            std::format_to(out, "\nzoom    = {}", unavailable);
        }

        return text;
    }

    namespace {
        // ------------------------------------------------------------------
        // timing summaries, palette and shared presentation helpers
        // ------------------------------------------------------------------

        [[nodiscard]] TimingStatistics summarize(const std::span<const float> samples, const float budget) noexcept {
            std::array<float, PerformanceWidget::kWindow> scratch{};
            const auto p50 = percentile_nearest_rank(samples, scratch, 0.50f);
            const auto p95 = percentile_nearest_rank(samples, scratch, 0.95f);
            const auto p99 = percentile_nearest_rank(samples, scratch, 0.99f);
            PPR_ASSERT(p50.has_value() and p95.has_value() and p99.has_value());
            return {
                .m_average = std::accumulate(samples.begin(), samples.end(), 0.0f) / static_cast<float>(samples.size()),
                .m_p50 = *p50,
                .m_p95 = *p95,
                .m_p99 = *p99,
                .m_minimum = scratch.front(),
                .m_maximum = scratch[samples.size() - 1u],
                .m_over_budget = static_cast<u64>(
                    std::ranges::count_if(samples, [budget](const float value) { return value > budget; }))};
        }

        [[nodiscard]] std::string_view trimLeadingSpaces(std::string_view text) noexcept {
            while (not text.empty() and text.front() == ' ') {
                text.remove_prefix(1u);
            }
            return text;
        }

        [[nodiscard]] constexpr ImU32 rgba(const u32 r, const u32 g, const u32 b, const u32 a) noexcept {
            return (a << 24u) | (b << 16u) | (g << 8u) | r;
        }

        // Deterministic scope palette; the panel assigns by first appearance so
        // a producer never has to know anything about presentation colors.
        inline constexpr std::array<ImU32, 16u> kScopePalette{
            rgba(80u, 170u, 240u, 235u), rgba(70u, 200u, 130u, 235u), rgba(240u, 140u, 50u, 235u),
            rgba(205u, 85u, 255u, 235u), rgba(90u, 200u, 220u, 235u), rgba(235u, 170u, 90u, 235u),
            rgba(150u, 210u, 225u, 235u), rgba(180u, 140u, 90u, 235u), rgba(90u, 210u, 190u, 235u),
            rgba(235u, 120u, 140u, 235u), rgba(160u, 130u, 235u, 235u), rgba(120u, 195u, 230u, 235u),
            rgba(215u, 160u, 200u, 235u), rgba(100u, 180u, 240u, 235u), rgba(140u, 220u, 180u, 235u),
            rgba(230u, 200u, 120u, 235u)};
        inline constexpr ImU32 kFrameColor = rgba(80u, 170u, 240u, 235u);
        inline constexpr ImU32 kBudgetColor = rgba(240u, 85u, 90u, 210u);

        // Curated summary roles. Generic layout and traversal never consult
        // these ids; only the compact cards, the status line, and the curated
        // display-frame selection do.
        inline constexpr std::string_view kRenderLaneId{"render"};
        inline constexpr std::string_view kGpuLaneId{"gpu"};
        inline constexpr std::string_view kRenderWaitScopeId{"render.wait"};
        // The GPU aggregate retires after the frame is posted. Prefer a live
        // frame's full A+B+C breakdown over the newer retained frames that
        // measure only Present. Both bounds stop the view freezing if timing
        // stops; the live window is wider because retained frames are common.
        inline constexpr std::size_t kMaxLiveDisplayLag = 16u;
        inline constexpr std::size_t kMaxDisplayLag = 3u;

        void addDashedLine(
            ImDrawList *const list, const ImVec2 start, const ImVec2 end, const ImU32 color, const float dash = 4.0f,
            const float thickness = 1.0f) {
            const float dx = end.x - start.x;
            const float dy = end.y - start.y;
            const float length = std::sqrt(dx * dx + dy * dy);
            if (length <= 0.0f) {
                return;
            }
            const float step_x = dx / length;
            const float step_y = dy / length;
            for (float offset = 0.0f; offset < length; offset += dash * 2.0f) {
                const float tail = std::min(offset + dash, length);
                list->AddLine(
                    ImVec2{start.x + step_x * offset, start.y + step_y * offset},
                    ImVec2{start.x + step_x * tail, start.y + step_y * tail}, color, thickness);
            }
        }

        [[nodiscard]] const char *frameReasonText(const EFrameReason reason) noexcept {
            switch (reason) {
                case EFrameReason::none: return "executed live scene";
                case EFrameReason::retained_latched: return "retained: reused the latched picture";
                case EFrameReason::rejected_writer_sealed: return "rejected: world writer sealed";
                case EFrameReason::rejected_stale_boundary: return "rejected: stale frame boundary";
                case EFrameReason::rejected_obsolete_surface: return "rejected: obsolete surface";
                case EFrameReason::rejected_queue_full: return "rejected: queue full";
                case EFrameReason::rejected_stage_capacity: return "rejected: stage capacity";
                case EFrameReason::rejected_client_capacity: return "rejected: client capacity";
                case EFrameReason::rejected_unknown: return "rejected: unknown reason";
                case EFrameReason::absent_no_world: return "absent: no world to present";
            }
            return "unknown";
        }

        [[nodiscard]] const char *framePictureText(const EFramePicture picture) noexcept {
            switch (picture) {
                case EFramePicture::live: return "live (A+B+C)";
                case EFramePicture::retained: return "retained (present only)";
                case EFramePicture::absent: return "absent / no world";
                case EFramePicture::rejected: return "rejected";
            }
            return "unknown";
        }

        [[nodiscard]] const char *classifyStatus(
            const float frame, const float render, const float wait, const float gpu, const float budget) noexcept {
            if (frame <= 0.0f and render <= 0.0f and gpu <= 0.0f) {
                return "no data";
            }
            if (wait > 0.30f * render and wait > 0.4f) {
                return "wait-bound";
            }
            if (gpu > budget * 0.90f) {
                return "GPU-bound";
            }
            if (render > budget * 0.85f) {
                return "CPU-bound";
            }
            if (frame > budget) {
                return "frame-bound";
            }
            return "steady";
        }
    }

    // ------------------------------------------------------------------
    // generic scope history and publication
    // ------------------------------------------------------------------

    PerformanceWidget::PerformanceWidget() {
        m_scopes.reserve(64u);
        m_lanes.reserve(8u);
    }

    void PerformanceWidget::ScopeHistory::observe(
        const u64 frame, const float milliseconds, const float budget) noexcept {
        PPR_ASSERT(std::isfinite(milliseconds) and milliseconds >= 0.0f);
        if (not std::isfinite(milliseconds) or milliseconds < 0.0f) {
            return;
        }
        for (std::size_t index = 0u; index < m_frames.size(); ++index) {
            if (m_frames[index] == frame) {
                m_samples[index] = milliseconds;
                return;
            }
        }

        if (m_samples.isFull()) {
            std::ignore = m_samples.popFrontAssumeNotEmpty();
            std::ignore = m_frames.popFrontAssumeNotEmpty();
        }
        m_samples.pushBackAssumeNotFull(milliseconds);
        m_frames.pushBackAssumeNotFull(frame);

        if (m_until_refresh == 0u or m_samples.size() <= 16u) {
            refresh(budget);
        } else {
            --m_until_refresh;
        }
    }

    void PerformanceWidget::ScopeHistory::refresh(const float budget) noexcept {
        if (m_samples.size() == 0u) {
            return;
        }

        std::array<float, kWindow> values{};
        for (std::size_t index = 0u; index < m_samples.size(); ++index) {
            values[index] = m_samples[index];
        }

        m_statistics = summarize(std::span{values}.first(m_samples.size()), budget);
        m_until_refresh = 14u;
    }

    std::optional<float> PerformanceWidget::ScopeHistory::valueIfPresent(const u64 frame) const noexcept {
        for (std::size_t index = 0u; index < m_frames.size(); ++index) {
            if (m_frames[index] == frame) {
                return m_samples[index];
            }
        }
        return std::nullopt;
    }

    float PerformanceWidget::ScopeHistory::valueFor(const u64 frame) const noexcept {
        for (std::size_t index = 0u; index < m_frames.size(); ++index) {
            if (m_frames[index] == frame) {
                return m_samples[index];
            }
        }
        return 0.0f;
    }

    void PerformanceWidget::setFrameBudget(const float milliseconds) noexcept {
        if (milliseconds > 0.0f and std::isfinite(milliseconds) and milliseconds != m_budget_ms) {
            m_budget_ms = milliseconds;
            m_frame.refresh(milliseconds);
        }
    }

    void PerformanceWidget::observeFrameInterval(const u64 frame, const float milliseconds) noexcept {
        if (m_paused) {
            return;
        }
        m_frame.observe(frame, milliseconds, m_budget_ms);
    }

    PerformanceWidget::ScopeEntry *PerformanceWidget::findScope(const std::string_view id) noexcept {
        for (ScopeEntry &scope: m_scopes) {
            if (scope.m_id == id) {
                return &scope;
            }
        }
        return nullptr;
    }

    const PerformanceWidget::ScopeEntry *PerformanceWidget::findScope(const std::string_view id) const noexcept {
        for (const ScopeEntry &scope: m_scopes) {
            if (scope.m_id == id) {
                return &scope;
            }
        }
        return nullptr;
    }

    PerformanceWidget::ScopeEntry *PerformanceWidget::ensureScope(const ProfileScopeSample &sample) noexcept {
        if (ScopeEntry *const existing = findScope(sample.m_id); existing != nullptr) {
            if (not sample.m_label.empty() and existing->m_label != sample.m_label) {
                existing->m_label = std::string{sample.m_label};
            }
            if (existing->m_lane != sample.m_lane) {
                existing->m_lane = std::string{sample.m_lane};
            }
            if (existing->m_parent != sample.m_parent) {
                existing->m_parent = std::string{sample.m_parent};
            }
            existing->m_order = sample.m_order;
            existing->m_partitions_parent = sample.m_partitions_parent;
            return existing;
        }

        ScopeEntry entry{};
        entry.m_id = std::string{sample.m_id};
        entry.m_label = std::string{sample.m_label};
        entry.m_lane = std::string{sample.m_lane};
        entry.m_parent = std::string{sample.m_parent};
        entry.m_order = sample.m_order;
        entry.m_partitions_parent = sample.m_partitions_parent;
        entry.m_color = kScopePalette[m_next_color++ % kScopePalette.size()];
        m_scopes.push_back(std::move(entry));
        return &m_scopes.back();
    }

    PerformanceWidget::LaneEntry *PerformanceWidget::ensureLane(const ProfileLane &lane) noexcept {
        for (LaneEntry &entry: m_lanes) {
            if (entry.m_id == lane.m_id) {
                if (entry.m_label != lane.m_label) {
                    entry.m_label = std::string{lane.m_label};
                }
                entry.m_order = lane.m_order;
                return &entry;
            }
        }

        LaneEntry entry{};
        entry.m_id = std::string{lane.m_id};
        entry.m_label = std::string{lane.m_label};
        entry.m_order = lane.m_order;
        entry.m_color = kScopePalette[m_next_color++ % kScopePalette.size()];
        m_lanes.push_back(std::move(entry));
        return &m_lanes.back();
    }

    void PerformanceWidget::sortLanes() noexcept {
        std::ranges::sort(
            m_lanes, [](const LaneEntry &lhs, const LaneEntry &rhs) { return lhs.m_order < rhs.m_order; });
    }

    const PerformanceWidget::LaneEntry *PerformanceWidget::findLane(const std::string_view id) const noexcept {
        for (const LaneEntry &lane: m_lanes) {
            if (lane.m_id == id) {
                return &lane;
            }
        }
        return nullptr;
    }

    void PerformanceWidget::observeProfileScopes(const u64 frame, const ProfileFrame &profile) noexcept {
        if (m_paused) {
            return;
        }
        for (const ProfileLane &lane: profile.m_lanes) {
            std::ignore = ensureLane(lane);
        }
        sortLanes();

        for (const ProfileScopeSample &sample: profile.m_scopes) {
            ScopeEntry *const scope = ensureScope(sample);
            scope->m_last = sample.m_milliseconds;
            scope->m_history.observe(frame, sample.m_milliseconds, m_budget_ms);
        }
    }

    void PerformanceWidget::noteFrameExecution(
        const u64 frame, const EFramePicture picture, const EFrameReason reason) noexcept {
        if (m_paused) {
            return;
        }
        for (FrameExecutionRecord &record: m_frame_executions) {
            if (record.m_frame == frame) {
                record.m_picture = picture;
                record.m_reason = reason;
                return;
            }
        }

        if (m_frame_executions.isFull()) {
            std::ignore = m_frame_executions.popFrontAssumeNotEmpty();
        }
        FrameExecutionRecord record{};
        record.m_frame = frame;
        record.m_picture = picture;
        record.m_reason = reason;
        m_frame_executions.pushBackAssumeNotFull(record);
    }

    std::size_t PerformanceWidget::collectChildren(
        const std::span<const ScopeEntry *> out, const std::string_view parent, const std::string_view lane,
        const bool partitioning_only) const noexcept {
        std::size_t count = 0u;
        for (const ScopeEntry &scope: m_scopes) {
            if (scope.m_parent == parent and
                std::string_view{scope.m_lane} == lane and
                (not partitioning_only or scope.m_partitions_parent) and
                count < out.size()) {
                out[count++] = &scope;
            }
        }
        std::ranges::sort(out.first(count), [](const ScopeEntry *const lhs, const ScopeEntry *const rhs) {
            return lhs->m_order < rhs->m_order;
        });
        return count;
    }

    u64 PerformanceWidget::displayedFrame() const noexcept {
        if (m_frame_executions.isEmpty()) {
            return 0u;
        }
        const std::size_t shown = std::min(kWindowSizes[m_window_choice], m_frame_executions.size());
        const std::size_t first = m_frame_executions.size() - shown;
        if (m_selected_frame) {
            for (std::size_t index = first; index < m_frame_executions.size(); ++index) {
                if (m_frame_executions[index].m_frame == *m_selected_frame) {
                    return *m_selected_frame;
                }
            }
            // The selected frame left the visible window; stop pinning it.
            m_selected_frame.reset();
        }

        const std::size_t newest = m_frame_executions.size() - 1u;

        // A retained frame measures only Present. Showing its C-only row makes
        // every Scene/Lighting pass read zero, so prefer the newest live frame
        // with a full aggregate even when retained frames are newer.
        //
        // A retained/rejected newest frame means the scene simply was not
        // re-executed; keep the last live A+B+C anywhere in the window. Only a
        // live newest frame that has no sample (timing stopped or still
        // pending) needs the bounded search, so the view cannot freeze on a
        // permanently disabled lane.
        const bool newest_is_live = m_frame_executions[newest].m_picture == EFramePicture::live;
        const std::size_t live_limit = newest_is_live ? std::min(newest, kMaxLiveDisplayLag) : newest;
        for (std::size_t back = 0u; back <= live_limit; ++back) {
            const FrameExecutionRecord &record = m_frame_executions[newest - back];
            if (record.m_picture == EFramePicture::live and laneValueFor(kGpuLaneId, record.m_frame)) {
                return record.m_frame;
            }
        }

        // No live A+B+C data in range: a retained frame still has useful
        // Present timing, but keep the fallback short so repeated retained
        // frames cannot pin the view indefinitely.
        const std::size_t limit = std::min(newest, kMaxDisplayLag);
        for (std::size_t back = 0u; back <= limit; ++back) {
            const FrameExecutionRecord &record = m_frame_executions[newest - back];
            if (laneValueFor(kGpuLaneId, record.m_frame)) {
                return record.m_frame;
            }
        }
        return m_frame_executions[newest].m_frame;
    }

    std::optional<float> PerformanceWidget::laneValueFor(const std::string_view lane, const u64 frame) const noexcept {
        float total = 0.0f;
        bool found = false;
        for (const ScopeEntry &scope: m_scopes) {
            if (scope.m_lane != lane or not scope.m_parent.empty()) {
                continue;
            }
            if (const std::optional<float> value = scope.m_history.valueIfPresent(frame)) {
                total += *value;
                found = true;
            }
        }
        return found ? std::optional<float>{total} : std::nullopt;
    }

    float PerformanceWidget::laneTotalFor(const std::string_view lane, const u64 frame) const noexcept {
        return laneValueFor(lane, frame).value_or(0.0f);
    }

    TimingStatistics PerformanceWidget::laneStatistics(const std::string_view lane) const noexcept {
        std::array<float, kWindow> values{};
        std::size_t count = 0u;
        for (const FrameExecutionRecord &record: m_frame_executions) {
            if (count < values.size()) {
                if (const std::optional<float> value = laneValueFor(lane, record.m_frame)) {
                    values[count++] = *value;
                }
            }
        }
        return count == 0u ? TimingStatistics{} : summarize(std::span{values}.first(count), m_budget_ms);
    }

    float PerformanceWidget::lastScopeValue(const std::string_view id) const noexcept {
        const ScopeEntry *const scope = findScope(id);
        return scope == nullptr ? 0.0f : scope->m_last;
    }

    float PerformanceWidget::scopeValueFor(const std::string_view id, const u64 frame) const noexcept {
        const ScopeEntry *const scope = findScope(id);
        return scope == nullptr ? 0.0f : scope->m_history.valueFor(frame);
    }

    std::size_t PerformanceWidget::executionCount(const EFramePicture picture) const noexcept {
        std::size_t count = 0u;
        for (const FrameExecutionRecord &record: m_frame_executions) {
            if (record.m_picture == picture) {
                ++count;
            }
        }
        return count;
    }

    std::size_t PerformanceWidget::sampleCount() const noexcept {
        return m_frame.m_samples.size();
    }

    const TimingStatistics &PerformanceWidget::frameStatistics() const noexcept {
        return m_frame.m_statistics;
    }

    std::size_t PerformanceWidget::scopeCount() const noexcept {
        return m_scopes.size();
    }

    std::size_t PerformanceWidget::laneCount() const noexcept {
        return m_lanes.size();
    }

    TimingStatistics PerformanceWidget::scopeStatistics(const std::string_view id) const noexcept {
        const ScopeEntry *const scope = findScope(id);
        return scope == nullptr ? TimingStatistics{} : scope->m_history.m_statistics;
    }

    float PerformanceWidget::scopeValue(const std::string_view id) const noexcept {
        return lastScopeValue(id);
    }

    float PerformanceWidget::framesPerSecond() const noexcept {
        const float average = m_frame.m_statistics.m_average;
        return average > 0.0f ? 1000.0f / average : 0.0f;
    }

    // ------------------------------------------------------------------
    // generic table rows
    // ------------------------------------------------------------------

    void PerformanceWidget::appendScopeRows(
        const std::span<MetricRow> rows, std::size_t &count, const std::string_view parent, const u8 depth,
        const u64 frame, const std::string_view lane_id, const char *const category) const noexcept {
        std::array<const ScopeEntry *, 64u> children{};
        const std::size_t child_count = collectChildren(children, parent, lane_id, false);
        for (std::size_t index = 0u; index < child_count; ++index) {
            const ScopeEntry &scope = *children[index];
            if (count == rows.size()) {
                return;
            }
            rows[count++] = MetricRow{
                .m_label = scope.m_label,
                .m_category = category,
                .m_depth = depth,
                .m_color = scope.m_color,
                .m_current = scope.m_history.valueFor(frame),
                .m_statistics = scope.m_history.m_statistics};
            appendScopeRows(rows, count, scope.m_id, static_cast<u8>(depth + 1u), frame, lane_id, category);
        }
    }

    std::size_t PerformanceWidget::collectMetricRows(const std::span<MetricRow> rows, const u64 frame) const noexcept {
        std::size_t count = 0u;
        if (count < rows.size()) {
            rows[count++] = MetricRow{
                .m_label = "Frame Cadence",
                .m_category = "Frame",
                .m_depth = 0u,
                .m_color = kFrameColor,
                .m_current = m_frame.valueFor(frame),
                .m_statistics = m_frame.m_statistics};
        }

        for (const LaneEntry &lane: m_lanes) {
            appendScopeRows(rows, count, std::string_view{}, 0u, frame, lane.m_id, lane.m_label.c_str());
        }
        return count;
    }

    // ------------------------------------------------------------------
    // performance presentation
    // ------------------------------------------------------------------

    void PerformanceWidget::draw(const float bottom_inset) const {
        const ImGuiIO &io = ImGui::GetIO();
        if (io.DisplaySize.x <= 32.0f or io.DisplaySize.y <= bottom_inset + 32.0f) {
            return;
        }

        const float width = std::min(920.0f, io.DisplaySize.x - 24.0f);
        ImGui::SetNextWindowPos(
            ImVec2{12.0f, io.DisplaySize.y - bottom_inset - 12.0f}, ImGuiCond_Always, ImVec2{0.0f, 1.0f});
        ImGui::SetNextWindowSize(ImVec2{width + ImGui::GetStyle().WindowPadding.x * 2.0f, 0.0f}, ImGuiCond_Always);
        constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar |
                                           ImGuiWindowFlags_NoSavedSettings |
                                           ImGuiWindowFlags_NoFocusOnAppearing |
                                           ImGuiWindowFlags_NoMove |
                                           ImGuiWindowFlags_NoCollapse |
                                           ImGuiWindowFlags_AlwaysAutoResize;
        const bool visible = ImGui::Begin("##performance_widget", nullptr, flags);
        struct WindowScope {
            ~WindowScope() noexcept {
                ImGui::End();
            }
        } window_scope;
        if (not visible) {
            return;
        }

        drawContents();
    }

    void PerformanceWidget::drawContents(
        const PanelCallback details, void *const details_context, const PanelCallback toolbar_tail,
        void *const toolbar_context) const {
        const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x);

        drawToolbar(width, toolbar_tail, toolbar_context);

        const float body_height = std::max(1.0f, ImGui::GetContentRegionAvail().y);
        const bool body_open = ImGui::BeginChild("##perf_body", ImVec2{0.0f, body_height}, ImGuiChildFlags_None);
        if (body_open) {
            const float body_width = std::max(1.0f, ImGui::GetContentRegionAvail().x);
            switch (m_mode) {
                case EPerformanceMode::compact: drawCompactHud(body_width); break;
                case EPerformanceMode::raw: drawRawTables(body_width); break;
                case EPerformanceMode::details: {
                    if (details != nullptr) {
                        details(details_context);
                    } else {
                        ImGui::TextDisabled("Details unavailable.");
                    }

                    ImGui::SeparatorText("Recent retained / rejected frames");
                    std::size_t listed = 0u;
                    for (std::size_t index = m_frame_executions.size(); index-- > 0u and listed < 8u;) {
                        const FrameExecutionRecord &record = m_frame_executions[index];
                        if (record.m_picture == EFramePicture::live) {
                            continue;
                        }
                        ImGui::Text(
                            "Frame %llu  %s  %s", static_cast<unsigned long long>(record.m_frame),
                            framePictureText(record.m_picture), frameReasonText(record.m_reason));
                        ++listed;
                    }
                    if (listed == 0u) {
                        ImGui::TextDisabled("No retained or rejected frames in the window.");
                    }
                    break;
                }
            }
        }
        ImGui::EndChild();

        if (m_export_requested) {
            m_export_requested = false;
            m_export_ok = exportTelemetryCsv();
        }
    }

    void PerformanceWidget::drawToolbar(
        const float width, const PanelCallback toolbar_tail, void *const toolbar_context) const {
        constexpr std::array<std::string_view, 3u> mode_labels{
            "\uf201 Compact HUD###perf_mode_compact", "\uf15b Raw Tables###perf_mode_raw",
            "\uf013 Details###perf_mode_details"};

        const auto modeButton = [&](const EPerformanceMode mode, const std::string_view label) {
            const bool active = m_mode == mode;
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, theme::kAccentActive.vec4());
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::kAccentHover.vec4());
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme::kAccentActive.vec4());
            }
            if (ImGui::Button(label.data())) {
                m_mode = mode;
            }
            if (active) {
                ImGui::PopStyleColor(3);
            }
        };

        modeButton(EPerformanceMode::compact, mode_labels[0]);
        ImGui::SameLine();
        modeButton(EPerformanceMode::raw, mode_labels[1]);
        ImGui::SameLine();
        modeButton(EPerformanceMode::details, mode_labels[2]);

        ImGui::SameLine();
        if (ImGui::Button(m_paused ? "\uf04b Resume###perf_pause" : "\uf04c Pause###perf_pause")) {
            m_paused = not m_paused;
        }

        ImGui::SameLine();
        char window_label[32];
        std::snprintf(window_label, sizeof(window_label), "\uf1de %zuf###perf_window", kWindowSizes[m_window_choice]);
        if (ImGui::Button(window_label)) {
            m_window_choice = (m_window_choice + 1u) % kWindowSizes.size();
        }

        ImGui::SameLine();
        const std::size_t total = m_frame_executions.size();
        const std::size_t shown = std::min(kWindowSizes[m_window_choice], total);
        const std::size_t first = total - shown;
        const float threshold = m_frame.m_statistics.m_p95;
        const auto frameInterval = [&](const u64 frame) { return m_frame.valueFor(frame); };
        i64 selected_index{-1};
        if (m_selected_frame) {
            for (std::size_t index = first; index < total; ++index) {
                if (m_frame_executions[index].m_frame == *m_selected_frame) {
                    selected_index = static_cast<i64>(index);
                    break;
                }
            }
        }
        if (ImGui::Button("\uf2ea Prev###perf_prev")) {
            const i64 start = selected_index < 0 ? static_cast<i64>(total) : selected_index;
            for (i64 index = start - 1; index >= static_cast<i64>(first); --index) {
                const u64 frame = m_frame_executions[static_cast<std::size_t>(index)].m_frame;
                if (frameInterval(frame) > threshold) {
                    m_selected_frame = frame;
                    break;
                }
            }
        }
        ImGui::SetItemTooltip("Previous spike");
        ImGui::SameLine();
        if (ImGui::Button("\uf2f9 Next###perf_next")) {
            const i64 start = selected_index < 0 ? static_cast<i64>(first) - 1 : selected_index;
            for (i64 index = start + 1; index < static_cast<i64>(total); ++index) {
                const u64 frame = m_frame_executions[static_cast<std::size_t>(index)].m_frame;
                if (frameInterval(frame) > threshold) {
                    m_selected_frame = frame;
                    break;
                }
            }
        }
        ImGui::SetItemTooltip("Next spike");

        ImGui::SameLine();
        if (toolbar_tail != nullptr) {
            toolbar_tail(toolbar_context);
        }

        const u64 frame_id = displayedFrame();
        const float frame = m_frame.valueFor(frame_id);
        const float render = laneTotalFor(kRenderLaneId, frame_id);
        const float wait = scopeValueFor(kRenderWaitScopeId, frame_id);
        const float gpu = laneTotalFor(kGpuLaneId, frame_id);
        ImGui::TextColored(
            theme::kAccent.vec4(), "%d FPS · #%llu %s (render CPU %5.2fms)",
            static_cast<int>(std::lround(framesPerSecond())), static_cast<unsigned long long>(frame_id),
            classifyStatus(frame, render, wait, gpu, m_budget_ms), static_cast<double>(render));
        ImGui::SameLine();
        ImGui::TextDisabled("%5.2f ms", static_cast<double>(frame));

        ImGui::Dummy(ImVec2{width, 0.0f});
    }

    void PerformanceWidget::drawCompactHud(const float width) const {
        const u64 frame_id = displayedFrame();
        const float frame = m_frame.valueFor(frame_id);
        const int columns = 1 + static_cast<int>(m_lanes.size());

        char sub[64];
        if (ImGui::BeginTable(
                "##perf_cards", columns,
                ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg)) {
            ImGui::TableNextRow();

            ImGui::TableNextColumn();
            ImGui::TextDisabled("FRAME");
            ImGui::Text("%5.2f ms", static_cast<double>(frame));
            std::snprintf(sub, sizeof(sub), "p95 %5.2f", static_cast<double>(m_frame.m_statistics.m_p95));
            ImGui::TextDisabled("%s", sub);

            // One card per published lane. Adding a lane adds a card; the
            // compact summary has no lane-specific code.
            for (const LaneEntry &lane: m_lanes) {
                ImGui::TableNextColumn();
                const float current = laneTotalFor(lane.m_id, frame_id);
                const TimingStatistics statistics = laneStatistics(lane.m_id);
                ImGui::TextDisabled("%s", lane.m_label.c_str());
                ImGui::TextColored(
                    current > m_budget_ms ? theme::kError.vec4() : theme::kTextSecondary.vec4(), "%5.2f ms",
                    static_cast<double>(current));
                std::snprintf(
                    sub, sizeof(sub), "p95 %5.2f (%3.0f%%)", static_cast<double>(statistics.m_p95),
                    static_cast<double>(statistics.m_p95 / m_budget_ms * 100.0f));
                ImGui::TextDisabled("%s", sub);
            }

            ImGui::EndTable();
        }

        drawHistory(width, true);
        drawWaterfall(width, true);
    }

    void PerformanceWidget::drawRawTables(const float width) const {
        const float top_height = 220.0f;
        if (ImGui::BeginChild("##perf_history", ImVec2{width * 0.56f, top_height}, ImGuiChildFlags_Borders)) {
            drawHistory(std::max(1.0f, ImGui::GetContentRegionAvail().x), false);
            ImGui::EndChild();
        } else {
            ImGui::EndChild();
        }
        ImGui::SameLine();
        if (ImGui::BeginChild("##perf_waterfall", ImVec2{0.0f, top_height}, ImGuiChildFlags_Borders)) {
            drawWaterfall(std::max(1.0f, ImGui::GetContentRegionAvail().x), false);
            ImGui::EndChild();
        } else {
            ImGui::EndChild();
        }

        drawTelemetryTable(width);
        drawRootCause(width);
    }

    void PerformanceWidget::drawHistory(const float width, const bool header) const {
        if (header) {
            char history_label[64];
            std::snprintf(
                history_label, sizeof(history_label), "Frame History + p95 Envelope (%zuf)",
                kWindowSizes[m_window_choice]);
            ImGui::TextUnformatted(history_label);
            ImGui::SameLine();
            ImGui::TextDisabled(
                "avg %5.2f - p95 %5.2f ms", static_cast<double>(m_frame.m_statistics.m_average),
                static_cast<double>(m_frame.m_statistics.m_p95));
        }

        const std::size_t total = m_frame_executions.size();
        const std::size_t shown = std::min(kWindowSizes[m_window_choice], total);
        if (shown == 0u) {
            ImGui::TextDisabled("No presented frames yet.");
            return;
        }

        std::array<float, kWindow> frame_values{};
        const std::size_t first = total - shown;
        for (std::size_t index = 0u; index < shown; ++index) {
            const FrameExecutionRecord &record = m_frame_executions[first + index];
            frame_values[index] = m_frame.valueFor(record.m_frame);
        }

        const auto legend = [&](const char *const text, const ImU32 color, const bool first_item) {
            if (not first_item) {
                ImGui::SameLine();
            }
            const float size = std::max(6.0f, ImGui::GetFontSize() * 0.65f);
            const ImVec2 start = ImGui::GetCursorScreenPos();
            ImGui::GetWindowDrawList()->AddRectFilled(start, ImVec2{start.x + size, start.y + size}, color, 2.0f);
            ImGui::Dummy(ImVec2{size, size});
            ImGui::SameLine();
            ImGui::TextUnformatted(text);
        };
        legend("Frame", kFrameColor, true);
        for (const LaneEntry &lane: m_lanes) {
            legend(lane.m_label.c_str(), static_cast<ImU32>(lane.m_color), false);
        }

        const float ceiling = std::max(
            m_budget_ms * 1.05f, std::min(m_frame.m_statistics.m_p95 * 1.25f, m_budget_ms * 1.6f));
        constexpr float plot_height = 110.0f;
        constexpr float axis_gutter = 40.0f;
        ImGui::Dummy(ImVec2{width, plot_height});
        const ImVec2 minimum = ImGui::GetItemRectMin();
        const ImVec2 maximum = ImGui::GetItemRectMax();
        ImDrawList *const list = ImGui::GetWindowDrawList();
        list->AddRectFilled(minimum, maximum, ImGui::GetColorU32(theme::kCanvas.vec4()), 3.0f);

        const float plot_left = minimum.x + axis_gutter;
        const float plot_right = maximum.x - 4.0f;
        const float plot_top = minimum.y + 4.0f;
        const float plot_bottom = maximum.y - 6.0f;
        const auto x_for = [&](const std::size_t index) {
            const float fraction = shown > 1u ? static_cast<float>(index) / static_cast<float>(shown - 1u) : 0.0f;
            return plot_left + fraction * (plot_right - plot_left);
        };
        const auto y_for = [&](const float value) {
            return plot_bottom - std::clamp(value / ceiling, 0.0f, 1.0f) * (plot_bottom - plot_top);
        };

        const ImU32 grid = ImGui::GetColorU32(theme::kBorder.vec4(0.55f));
        const ImU32 axis_text = ImGui::GetColorU32(theme::kTextSecondary.vec4());
        const std::array<float, 3u> ticks{0.0f, ceiling * 0.5f, ceiling};
        for (const float tick: ticks) {
            const float y = y_for(tick);
            list->AddLine(ImVec2{plot_left, y}, ImVec2{plot_right, y}, grid);
            char axis_label[16];
            std::snprintf(axis_label, sizeof(axis_label), "%5.1f", static_cast<double>(tick));
            list->AddText(ImVec2{minimum.x + 3.0f, y - 5.0f}, axis_text, axis_label);
        }

        const float step = shown > 1u ? (plot_right - plot_left) / static_cast<float>(shown - 1u) : 1.0f;
        for (std::size_t index = 0u; index < shown; ++index) {
            const float x = x_for(index);
            list->AddRectFilled(
                ImVec2{x, y_for(frame_values[index])}, ImVec2{x + std::max(1.0f, step), plot_bottom},
                rgba(80u, 170u, 240u, 44u));
        }

        const float p95_y = y_for(m_frame.m_statistics.m_p95);
        addDashedLine(list, ImVec2{plot_left, p95_y}, ImVec2{plot_right, p95_y}, kBudgetColor, 5.0f, 1.0f);
        const float average_y = y_for(m_frame.m_statistics.m_average);
        addDashedLine(
            list, ImVec2{plot_left, average_y}, ImVec2{plot_right, average_y},
            ImGui::GetColorU32(theme::kAccent.vec4(0.70f)), 5.0f, 1.0f);

        // A missing sample is a gap, not a zero dip. Draw a polyline per
        // contiguous run so an asynchronous lane simply ends where its data
        // ends instead of dropping to the axis every frame.
        const auto draw_series = [&](const auto &value_for, const ImU32 color, const float thickness) {
            std::array<ImVec2, kWindow> points{};
            int count = 0;
            const auto flush = [&] {
                if (count > 1) {
                    list->AddPolyline(points.data(), count, color, thickness, 0);
                }
                count = 0;
            };
            for (std::size_t index = 0u; index < shown; ++index) {
                const std::optional<float> value = value_for(index);
                if (not value) {
                    flush();
                    continue;
                }
                points[static_cast<std::size_t>(count++)] = ImVec2{x_for(index), y_for(*value)};
            }
            flush();
        };
        draw_series(
            [&](const std::size_t index) -> std::optional<float> {
                const FrameExecutionRecord &record = m_frame_executions[first + index];
                return m_frame.valueIfPresent(record.m_frame);
            },
            kFrameColor, 1.6f);
        for (const LaneEntry &lane: m_lanes) {
            const ImU32 color = static_cast<ImU32>(lane.m_color);
            draw_series(
                [&](const std::size_t index) -> std::optional<float> {
                    const FrameExecutionRecord &record = m_frame_executions[first + index];
                    return laneValueFor(lane.m_id, record.m_frame);
                },
                color, 1.3f);
        }

        if (m_selected_frame) {
            for (std::size_t index = first; index < total; ++index) {
                if (m_frame_executions[index].m_frame != *m_selected_frame) {
                    continue;
                }
                const float fraction = static_cast<float>(index - first) / static_cast<float>(shown);
                const float x = plot_left + fraction * (plot_right - plot_left);
                list->AddLine(ImVec2{x, plot_top}, ImVec2{x, plot_bottom}, kBudgetColor, 1.5f);
                break;
            }
        }

        constexpr float strip_height = 14.0f;
        const ImVec2 strip_origin = ImGui::GetCursorScreenPos();
        for (std::size_t index = 0u; index < shown; ++index) {
            const FrameExecutionRecord &record = m_frame_executions[first + index];
            ImU32 color = rgba(120u, 120u, 130u, 200u);
            switch (record.m_picture) {
                case EFramePicture::live: color = rgba(64u, 200u, 120u, 220u); break;
                case EFramePicture::retained: color = rgba(240u, 180u, 60u, 220u); break;
                case EFramePicture::rejected: color = rgba(240u, 85u, 90u, 220u); break;
                case EFramePicture::absent: color = rgba(120u, 120u, 130u, 200u); break;
            }
            const float stride = width / static_cast<float>(shown);
            const float bar = std::max(1.0f, stride - 0.5f);
            const float x0 = strip_origin.x + stride * static_cast<float>(index);
            const ImVec2 tick_min{x0, strip_origin.y};
            const ImVec2 tick_max{x0 + bar, strip_origin.y + strip_height};
            list->AddRectFilled(tick_min, tick_max, color);
            if (ImGui::IsMouseHoveringRect(tick_min, tick_max, false)) {
                ImGui::SetTooltip(
                    "Frame %llu\n%s\n%s", static_cast<unsigned long long>(record.m_frame),
                    framePictureText(record.m_picture), frameReasonText(record.m_reason));
            }
        }
        ImGui::Dummy(ImVec2{width, strip_height});

        ImGui::TextDisabled("live (A+B+C)");
        ImGui::SameLine();
        ImGui::TextDisabled("retained (present only)");
        ImGui::SameLine();
        ImGui::TextDisabled("rejected");
        ImGui::SameLine();
        ImGui::TextDisabled("absent / no world");
        ImGui::SameLine();
        ImGui::TextDisabled("(hover a tick for the frame reason)");
    }

    void PerformanceWidget::drawWaterfall(const float width, const bool header) const {
        const u64 frame_id = displayedFrame();
        float axis_max = m_budget_ms;
        for (const LaneEntry &lane: m_lanes) {
            axis_max = std::max(axis_max, laneTotalFor(lane.m_id, frame_id));
        }
        const float scale = axis_max * 1.02f;

        if (header) {
            char title[96];
            std::snprintf(
                title, sizeof(title), "Frame #%llu Concurrency Waterfall", static_cast<unsigned long long>(frame_id));
            ImGui::TextUnformatted(title);
        }

        struct ScopeHit {
            ImVec2 m_min;
            ImVec2 m_max;
            const char *m_name;
            float m_ms;
        };
        std::array<ScopeHit, 96u> hits{};
        std::size_t hit_count = 0u;

        constexpr float axis_height = 16.0f;
        constexpr float bar_height = 22.0f;
        constexpr float legend_height = 15.0f;
        constexpr float row_height = bar_height + legend_height + 6.0f;
        constexpr float label_width = 130.0f;
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const float height = axis_height + row_height * static_cast<float>(m_lanes.size()) + 8.0f;
        ImDrawList *const list = ImGui::GetWindowDrawList();
        list->AddRectFilled(
            origin, ImVec2{origin.x + width, origin.y + height}, ImGui::GetColorU32(theme::kCanvas.vec4()), 3.0f);

        const ImU32 dark = rgba(18u, 18u, 22u, 230u);
        const ImU32 text_dim = ImGui::GetColorU32(theme::kTextSecondary.vec4());
        const ImU32 grid = ImGui::GetColorU32(theme::kBorder.vec4(0.55f));
        const ImU32 background = rgba(60u, 70u, 85u, 110u);

        ImFont *const tiny_font = theme::font(theme::EFont::tiny);
        ImGui::PushFont(tiny_font, tiny_font->LegacySize);

        const float x0 = origin.x + label_width;
        const float span = std::max(1.0f, width - label_width - 10.0f);
        const auto x_for = [&](const float ms) { return x0 + std::clamp(ms / scale, 0.0f, 1.0f) * span; };

        const std::array<float, 5u> ticks{0.0f, axis_max * 0.25f, axis_max * 0.5f, axis_max * 0.75f, axis_max};
        for (const float tick: ticks) {
            const float x = x_for(tick);
            list->AddLine(ImVec2{x, origin.y + axis_height - 4.0f}, ImVec2{x, origin.y + height - 4.0f}, grid);
            char axis_label[16];
            std::snprintf(axis_label, sizeof(axis_label), "%5.1f", static_cast<double>(tick));
            list->AddText(ImVec2{x + 2.0f, origin.y}, text_dim, axis_label);
        }

        const auto segment = [&](const float y, const float start, const float length, const ImU32 color,
                                 const char *const label, const float milliseconds, const bool hover = true) {
            if (length <= 0.0f) {
                return;
            }
            const float left = x_for(start);
            const float right = x_for(start + length);
            list->AddRectFilled(ImVec2{left, y}, ImVec2{right, y + bar_height}, color, 1.0f);
            list->AddRect(ImVec2{left, y}, ImVec2{right, y + bar_height}, dark, 1.0f);
            if (label != nullptr and right - left > 40.0f) {
                list->AddText(ImVec2{left + 3.0f, y + 4.0f}, dark, label);
            }
            if (hover and label != nullptr and hit_count < hits.size()) {
                hits[hit_count++] = {ImVec2{left, y}, ImVec2{right, y + bar_height}, label, milliseconds};
            }
        };

        // Overlapping samples (a fence wait already counted inside CPU phase
        // spans) do not subdivide the parent; they draw as a thin stripe so
        // their magnitude stays visible without inflating the partition.
        const auto stripe = [&](const float y, const float start, const float length, const ImU32 color,
                                const char *const label, const float milliseconds) {
            if (length <= 0.0f) {
                return;
            }
            const float left = x_for(start);
            const float right = x_for(start + length);
            list->AddRectFilled(ImVec2{left, y + bar_height - 4.0f}, ImVec2{right, y + bar_height}, color, 1.0f);
            if (label != nullptr and hit_count < hits.size()) {
                hits[hit_count++] = {
                    ImVec2{left, y + bar_height - 4.0f}, ImVec2{right, y + bar_height}, label, milliseconds};
            }
        };

        // One lane row per published lane. Lanes are concurrent, so every row
        // starts at zero. Top-level scopes lay out sequentially; a scope with
        // partitioning children is subdivided by them, and the parent's own
        // color remains visible for any residual. No thread or scope name is
        // known to the panel.
        float row = 0.0f;
        for (const LaneEntry &lane: m_lanes) {
            const float total = laneTotalFor(lane.m_id, frame_id);
            const float y = origin.y + axis_height + 4.0f + row * row_height;
            char label[64];
            std::snprintf(label, sizeof(label), "%s %5.2fms", lane.m_label.c_str(), static_cast<double>(total));
            list->AddText(ImVec2{origin.x + 4.0f, y + 4.0f}, text_dim, label);
            list->AddRectFilled(ImVec2{x0, y}, ImVec2{x0 + span, y + bar_height}, background, 2.0f);

            const auto draw_scope = [&](const auto &self, const ScopeEntry &scope, const float start,
                                        const float value) -> void {
                std::array<const ScopeEntry *, 64u> children{};
                const std::size_t child_count = collectChildren(children, scope.m_id, lane.m_id, false);
                float child_sum = 0.0f;
                std::size_t partition_count = 0u;
                for (std::size_t index = 0u; index < child_count; ++index) {
                    if (children[index]->m_partitions_parent) {
                        child_sum += scopeValueFor(children[index]->m_id, frame_id);
                        ++partition_count;
                    }
                }
                if (partition_count == 0u or child_sum <= 0.0f) {
                    segment(y, start, value, scope.m_color, scope.m_label.c_str(), value);
                } else {
                    segment(y, start, value, scope.m_color, nullptr, value, false);
                    const float factor = value > 0.0f and child_sum > value ? value / child_sum : 1.0f;
                    float child_cursor = start;
                    for (std::size_t index = 0u; index < child_count; ++index) {
                        const ScopeEntry &child = *children[index];
                        if (not child.m_partitions_parent) {
                            continue;
                        }
                        const float child_value = scopeValueFor(child.m_id, frame_id) * factor;
                        self(self, child, child_cursor, child_value);
                        child_cursor += child_value;
                    }
                }

                for (std::size_t index = 0u; index < child_count; ++index) {
                    const ScopeEntry &child = *children[index];
                    if (child.m_partitions_parent) {
                        continue;
                    }
                    const float child_value = scopeValueFor(child.m_id, frame_id);
                    stripe(
                        y, start, std::min(child_value, value > 0.0f ? value : child_value), child.m_color,
                        child.m_label.c_str(), child_value);
                }
            };

            std::array<const ScopeEntry *, 64u> roots{};
            const std::size_t root_count = collectChildren(roots, std::string_view{}, lane.m_id, true);
            float cursor = 0.0f;
            for (std::size_t index = 0u; index < root_count; ++index) {
                const ScopeEntry &scope = *roots[index];
                const float value = scopeValueFor(scope.m_id, frame_id);
                draw_scope(draw_scope, scope, cursor, value);
                cursor += value;
            }

            // Stable lane legend: every top-level scope of the lane.
            float legend_x = x0;
            const float legend_y = y + bar_height + 2.0f;
            for (std::size_t index = 0u; index < root_count; ++index) {
                const ScopeEntry &scope = *roots[index];
                const float value = scopeValueFor(scope.m_id, frame_id);
                char text[64];
                std::snprintf(text, sizeof(text), "%s %4.1f", scope.m_label.c_str(), static_cast<double>(value));
                const float text_width = ImGui::CalcTextSize(text).x;
                if (legend_x + 11.0f + text_width > origin.x + width - 4.0f) {
                    break;
                }
                list->AddRectFilled(
                    ImVec2{legend_x, legend_y + 3.0f}, ImVec2{legend_x + 8.0f, legend_y + 11.0f}, scope.m_color, 1.5f);
                list->AddText(ImVec2{legend_x + 11.0f, legend_y}, text_dim, text);
                legend_x += 11.0f + text_width + 10.0f;
            }
            row += 1.0f;
        }

        const float deadline = x_for(m_budget_ms);
        addDashedLine(
            list, ImVec2{deadline, origin.y + 2.0f}, ImVec2{deadline, origin.y + height - 2.0f}, kBudgetColor, 5.0f,
            1.0f);

        ImGui::Dummy(ImVec2{width, height});
        for (std::size_t index = 0u; index < hit_count; ++index) {
            const ScopeHit &hit = hits[index];
            if (ImGui::IsMouseHoveringRect(hit.m_min, hit.m_max, false)) {
                ImGui::SetTooltip("%s %.2f ms", hit.m_name, static_cast<double>(hit.m_ms));
                break;
            }
        }

        ImGui::PopFont();
    }

    void PerformanceWidget::drawRootCause(const float width) const {
        const u64 frame_id = displayedFrame();
        std::array<MetricRow, 96u> rows{};
        const std::size_t count = collectMetricRows(rows, frame_id);
        const MetricRow *worst = nullptr;
        float worst_delta = 0.0f;
        float positive_total = 0.0f;
        for (std::size_t index = 0u; index < count; ++index) {
            const float delta = rows[index].m_current - rows[index].m_statistics.m_p50;
            if (delta > 0.0f) {
                positive_total += delta;
            }
            if (delta > worst_delta) {
                worst_delta = delta;
                worst = &rows[index];
            }
        }

        ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::kWarning.vec4(0.10f));
        const bool root_open = ImGui::BeginChild(
            "##perf_root_cause", ImVec2{width, 0.0f}, ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
        if (root_open) {
            if (worst != nullptr) {
                const float share = positive_total > 0.0f ? worst_delta / positive_total * 100.0f : 0.0f;
                ImGui::TextColored(
                    theme::kWarning.vec4(), "Root Cause: %s %7.3f ms (%+7.3f ms over baseline)",
                    std::string{worst->m_label}.c_str(), static_cast<double>(worst->m_current),
                    static_cast<double>(worst_delta));
                ImGui::Text(
                    "%3.0f%% of the summed positive delta belongs to this contributor.", static_cast<double>(share));
            } else {
                ImGui::TextColored(theme::kAccent.vec4(), "Root Cause: no positive delta over the rolling baseline.");
            }

            const std::size_t live = executionCount(EFramePicture::live);
            const std::size_t retained = executionCount(EFramePicture::retained);
            const std::size_t rejected = executionCount(EFramePicture::rejected);
            const std::size_t absent = executionCount(EFramePicture::absent);
            ImGui::TextDisabled(
                "%zuff Exec: %zu live - %zu retained - %zu rejected - %zu no world - budget %.2f ms",
                std::min(kWindowSizes[m_window_choice], m_frame_executions.size()), live, retained, rejected, absent,
                static_cast<double>(m_budget_ms));

            if (m_mode == EPerformanceMode::compact) {
                ImGui::TextDisabled("Click [Raw Tables] above to inspect all passes, baselines & subsystems.");
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }

    void PerformanceWidget::drawTelemetryTable(const float width) const {
        ImGui::SeparatorText("Raw Telemetry & Spike Diff Table");

        ImGui::SetNextItemWidth(std::min(260.0f, width * 0.35f));
        ImGui::InputTextWithHint("##perf_filter", "Filter metrics...", m_filter.data(), m_filter.size());
        ImGui::SameLine();

        // Tabs are derived from the published lanes, not a hardcoded list.
        if (m_table_tab < 0 or m_table_tab > static_cast<i32>(m_lanes.size() + 1u)) {
            m_table_tab = 0;
        }
        const auto tab = [&](const i32 index, const char *const label) {
            const bool active = m_table_tab == index;
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, theme::kAccentActive.vec4());
            }
            if (ImGui::Button(label)) {
                m_table_tab = index;
            }
            if (active) {
                ImGui::PopStyleColor();
            }
            ImGui::SameLine();
        };
        tab(0, "All");
        tab(1, "Frame");
        for (std::size_t index = 0u; index < m_lanes.size(); ++index) {
            tab(static_cast<i32>(index + 2u), m_lanes[index].m_label.c_str());
        }
        if (ImGui::Button("Export CSV")) {
            m_export_requested = true;
        }
        if (m_export_ok) {
            ImGui::SameLine();
            ImGui::TextColored(theme::kAccent.vec4(), "Exported performance-telemetry.csv");
        }

        std::array<MetricRow, 96u> rows{};
        const u64 frame_id = displayedFrame();
        const std::size_t count = collectMetricRows(rows, frame_id);
        const std::string needle{trimLeadingSpaces(m_filter.data())};

        char current_header[32];
        std::snprintf(current_header, sizeof(current_header), "f%llu", static_cast<unsigned long long>(frame_id));

        const char *const selected_category = m_table_tab < 2
                                                  ? nullptr
                                                  : m_lanes[static_cast<std::size_t>(m_table_tab - 2)].m_label.c_str();
        const bool frame_only = m_table_tab == 1;

        constexpr ImGuiTableFlags flags = ImGuiTableFlags_RowBg |
                                          ImGuiTableFlags_BordersInnerH |
                                          ImGuiTableFlags_SizingStretchProp;
        if (ImGui::BeginTable("##perf_metrics", 7, flags)) {
            ImGui::TableSetupColumn("Subsystem / Metric", ImGuiTableColumnFlags_WidthStretch, 3.0f);
            ImGui::TableSetupColumn("Baseline", ImGuiTableColumnFlags_WidthStretch, 1.1f);
            ImGui::TableSetupColumn(current_header, ImGuiTableColumnFlags_WidthStretch, 1.1f);
            ImGui::TableSetupColumn("Delta v", ImGuiTableColumnFlags_WidthStretch, 1.1f);
            ImGui::TableSetupColumn("p95", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn("Max", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn("Budget Share", ImGuiTableColumnFlags_WidthStretch, 2.0f);
            ImGui::TableHeadersRow();

            for (std::size_t index = 0u; index < count; ++index) {
                const MetricRow &row = rows[index];
                if (frame_only and std::string_view{row.m_category} != "Frame") {
                    continue;
                }
                if (selected_category != nullptr and std::string_view{row.m_category} != selected_category) {
                    continue;
                }
                if (not needle.empty() and std::string_view{row.m_label}.find(needle) == std::string_view::npos) {
                    continue;
                }

                const float delta = row.m_current - row.m_statistics.m_p50;
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                char display_label[96];
                if (row.m_depth == 0u) {
                    std::snprintf(display_label, sizeof(display_label), "%s", std::string{row.m_label}.c_str());
                } else {
                    std::snprintf(
                        display_label, sizeof(display_label), "%*s- %s", static_cast<int>(row.m_depth) * 2, "",
                        std::string{row.m_label}.c_str());
                }
                const ImVec2 badge = ImGui::GetCursorScreenPos();
                ImGui::GetWindowDrawList()->AddRectFilled(
                    badge, ImVec2{badge.x + 8.0f, badge.y + 8.0f}, row.m_color, 1.5f);
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 12.0f);
                ImGui::TextUnformatted(display_label);
                ImGui::TableNextColumn();
                ImGui::Text("%7.3f ms", static_cast<double>(row.m_statistics.m_p50));
                ImGui::TableNextColumn();
                ImGui::Text("%7.3f ms", static_cast<double>(row.m_current));
                ImGui::TableNextColumn();
                ImGui::TextColored(
                    delta > 0.0f ? theme::kError.vec4() : theme::kTextSecondary.vec4(), "%+7.3f ms",
                    static_cast<double>(delta));
                ImGui::TableNextColumn();
                ImGui::Text("%7.3f ms", static_cast<double>(row.m_statistics.m_p95));
                ImGui::TableNextColumn();
                ImGui::Text("%7.3f ms", static_cast<double>(row.m_statistics.m_maximum));
                ImGui::TableNextColumn();
                const float share = std::clamp(row.m_current / m_budget_ms, 0.0f, 1.0f);
                ImGui::ProgressBar(share, ImVec2{70.0f, 8.0f}, "");
                ImGui::SameLine();
                ImGui::Text("%5.1f%%", static_cast<double>(share * 100.0f));
            }

            ImGui::EndTable();
        }
    }

    bool PerformanceWidget::exportTelemetryCsv() const {
        const u64 frame_id = displayedFrame();
        std::array<MetricRow, 96u> rows{};
        const std::size_t count = collectMetricRows(rows, frame_id);

        std::ofstream file{std::filesystem::current_path() / "performance-telemetry.csv"};
        if (not file) {
            return false;
        }
        file << "metric,category,baseline_ms,current_ms,delta_ms,p95_ms,max_ms,budget_share\n";
        for (std::size_t index = 0u; index < count; ++index) {
            const MetricRow &row = rows[index];
            const float delta = row.m_current - row.m_statistics.m_p50;
            file << '"' << row.m_label << "\"," << row.m_category << ',' << row.m_statistics.m_p50 << ','
                 << row.m_current << ',' << delta << ',' << row.m_statistics.m_p95 << ',' << row.m_statistics.m_maximum
                 << ',' << (row.m_current / m_budget_ms) << '\n';
        }
        return static_cast<bool>(file);
    }
}
