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
        // timing summaries and history plots
        // ------------------------------------------------------------------

        TimingStatistics summarize(const std::span<const float> samples) noexcept {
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
                .m_over_budget = static_cast<u64>(std::ranges::count_if(
                    samples, [](const float value) { return value > PerformanceWidget::kBudgetMs; }))};
        }

        /// Sum one frame's retired stage costs in double so the stored total
        /// matches the exact per-stage values the callers observe.
        [[nodiscard]] float stageTotalMs(const FrameExecutionRecord &record) noexcept {
            return static_cast<float>(
                static_cast<double>(record.m_stage_ms[0]) +
                static_cast<double>(record.m_stage_ms[1]) +
                static_cast<double>(record.m_stage_ms[2]));
        }

        /// One labeled history plot, compact: the label carries the live
        /// average and p95 inline, the caption and the full percentile set live
        /// in a hover tooltip, and the short trace keeps its average and p95
        /// reference lines.
        void drawGraph(
            const char *label, const char *caption, float (*getter)(void *, int), void *data, const int count,
            const TimingStatistics &statistics, const float width, const int precision = 1,
            const float minimum_ceiling = 1.0f) {
            ImGui::TextUnformatted(label);
            ImGui::SameLine();
            ImGui::TextDisabled(
                "avg %.*f · p95 %.*f ms", precision, static_cast<double>(statistics.m_average), precision,
                static_cast<double>(statistics.m_p95));
            ImGui::SameLine();

            char caption_body[192];
            std::snprintf(
                caption_body, sizeof(caption_body), "%s\navg %.*f · p50 %.*f · p95 %.*f · p99 %.*f · max %.*f ms",
                caption, precision, static_cast<double>(statistics.m_average), precision,
                static_cast<double>(statistics.m_p50), precision, static_cast<double>(statistics.m_p95), precision,
                static_cast<double>(statistics.m_p99), precision, static_cast<double>(statistics.m_maximum));
            ui::helpMarker(caption_body);

            const float ceiling = std::max(minimum_ceiling, statistics.m_maximum * 1.1f);
            ImGui::PushID(label);
            ImGui::PushStyleColor(ImGuiCol_PlotLines, theme::kTextSecondary.vec4());

            ImGui::PlotLines("##history", getter, data, count, 0, nullptr, 0.0f, ceiling, ImVec2{width, 44.0f});
            ImGui::PopStyleColor();

            const ImVec2 minimum = ImGui::GetItemRectMin();
            const ImVec2 maximum = ImGui::GetItemRectMax();

            const auto reference = [&](const float value, const ImVec4 color) {
                const float y = maximum.y - 3.0f - (value / ceiling) * (maximum.y - minimum.y - 6.0f);
                ImGui::GetWindowDrawList()->AddLine(
                    ImVec2{minimum.x + 3.0f, y}, ImVec2{maximum.x - 3.0f, y}, ImGui::GetColorU32(color));
            };

            reference(statistics.m_average, theme::kAccent.vec4(0.86f));
            reference(statistics.m_p95, theme::kWarning.vec4(0.86f));

            ImGui::PopID();
        }
    }

    // ------------------------------------------------------------------
    // timing history
    // ------------------------------------------------------------------

    void PerformanceWidget::observe(const float frame_ms, const float render_ms) noexcept {
        observeFrameInterval(frame_ms);
        observeRenderExecution(render_ms);
    }

    void PerformanceWidget::observeFrameInterval(const float milliseconds) noexcept {
        m_frame.observe(milliseconds);
    }

    void PerformanceWidget::observeRenderExecution(const float milliseconds) noexcept {
        m_render.observe(milliseconds);
    }

    void PerformanceWidget::CpuHistory::observe(const float milliseconds) noexcept {
        PPR_ASSERT(std::isfinite(milliseconds) and milliseconds >= 0.0f);
        if (m_samples.isFull()) {
            std::ignore = m_samples.popFrontAssumeNotEmpty();
        }

        m_samples.pushBackAssumeNotFull(milliseconds);

        if (m_until_refresh == 0u) {
            std::array<float, kWindow> values{};
            for (std::size_t index = 0u; index < m_samples.size(); ++index) {
                values[index] = m_samples[index];
            }

            m_statistics = summarize(std::span{values}.first(m_samples.size()));
            m_until_refresh = 14u;
        } else {
            --m_until_refresh;
        }
    }

    void PerformanceWidget::observeGpu(const u64 submission, const float milliseconds) noexcept {
        PPR_ASSERT(std::isfinite(milliseconds) and milliseconds >= 0.0f);
        if (submission <= m_gpu_submission) {
            return;
        }
        m_gpu_submission = submission;
        if (m_gpu_samples.isFull()) {
            std::ignore = m_gpu_samples.popFrontAssumeNotEmpty();
        }
        m_gpu_samples.pushBackAssumeNotFull(milliseconds);

        std::array<float, kWindow> values{};
        for (std::size_t index = 0u; index < m_gpu_samples.size(); ++index) {
            values[index] = m_gpu_samples[index];
        }

        m_gpu = summarize(std::span{values}.first(m_gpu_samples.size()));
    }

    void PerformanceWidget::observeGpuPasses(
        const u64 submission, const std::span<const GpuPassSample> passes) noexcept {
        if (submission <= m_gpu_pass_submission) {
            return;
        }
        m_gpu_pass_submission = submission;
        setGpuPasses(passes);
    }

    void PerformanceWidget::setGpuPasses(const std::span<const GpuPassSample> passes) noexcept {
        m_gpu_pass_count = 0u;
        for (const GpuPassSample &pass: passes) {
            if (m_gpu_pass_count == m_gpu_passes.size()) {
                break;
            }
            m_gpu_passes[m_gpu_pass_count++] = pass;
        }
    }

    void PerformanceWidget::noteFrameExecution(const u64 frame, const EFramePicture picture) noexcept {
        if (not m_frame_executions.isEmpty() and frame <= m_last_execution_frame) {
            return;
        }

        m_last_execution_frame = frame;
        if (m_frame_executions.isFull()) {
            std::ignore = m_frame_executions.popFrontAssumeNotEmpty();
        }

        FrameExecutionRecord record{};
        record.m_frame = frame;
        record.m_picture = picture;
        m_frame_executions.pushBackAssumeNotFull(record);
    }

    void PerformanceWidget::observeFrameAggregate(const u64 frame, const FrameGpuBreakdown &stages) noexcept {
        bool recorded = false;
        for (std::size_t index = 0u; index < m_frame_executions.size(); ++index) {
            FrameExecutionRecord &record = m_frame_executions[index];
            if (record.m_frame != frame) {
                continue;
            }
            // Only executed frames carry an A+B+C aggregate; retained frames
            // present the latched picture and have nothing to stack.
            if (record.m_has_aggregate or record.m_picture != EFramePicture::live) {
                return;
            }

            record.m_has_aggregate = true;
            record.m_stage_ms[0] = stages.m_scene;
            record.m_stage_ms[1] = stages.m_resolve;
            record.m_stage_ms[2] = stages.m_present;
            recorded = true;
            break;
        }
        if (not recorded) {
            return;
        }

        std::array<float, kWindow> totals{};
        std::size_t count = 0u;
        for (std::size_t index = 0u; index < m_frame_executions.size(); ++index) {
            const FrameExecutionRecord &record = m_frame_executions[index];
            if (record.m_has_aggregate) {
                totals[count++] = stageTotalMs(record);
            }
        }
        m_aggregates = summarize(std::span{totals}.first(count));
    }

    void PerformanceWidget::observeMainTick(const u64 frame, const MainTickSample &sample) noexcept {
        if (not m_main_ticks.isEmpty() and frame <= m_last_main_tick_frame) {
            return;
        }

        m_last_main_tick_frame = frame;
        if (m_main_ticks.isFull()) {
            std::ignore = m_main_ticks.popFrontAssumeNotEmpty();
        }

        m_main_ticks.pushBackAssumeNotFull(sample);

        std::array<float, kWindow> totals{};
        std::array<float, kWindow> phase_values{};
        for (std::size_t index = 0u; index < m_main_ticks.size(); ++index) {
            totals[index] = m_main_ticks[index].m_total;
        }
        m_main_tick = summarize(std::span{totals}.first(m_main_ticks.size()));

        for (std::size_t phase = 0u; phase < kMainTickPhaseCount; ++phase) {
            for (std::size_t index = 0u; index < m_main_ticks.size(); ++index) {
                phase_values[index] = m_main_ticks[index].m_phases[phase];
            }
            m_main_phases[phase] = summarize(std::span{phase_values}.first(m_main_ticks.size()));
        }
    }

    std::size_t PerformanceWidget::frameExecutionCount() const noexcept {
        return m_frame_executions.size();
    }

    const FrameExecutionRecord &PerformanceWidget::frameExecutionAt(const std::size_t index) const noexcept {
        return m_frame_executions[index];
    }

    std::size_t PerformanceWidget::frameAggregateCount() const noexcept {
        std::size_t count = 0u;
        for (std::size_t index = 0u; index < m_frame_executions.size(); ++index) {
            if (m_frame_executions[index].m_has_aggregate) {
                ++count;
            }
        }
        return count;
    }

    const TimingStatistics &PerformanceWidget::frameAggregateStatistics() const noexcept {
        return m_aggregates;
    }

    std::size_t PerformanceWidget::mainTickCount() const noexcept {
        return m_main_ticks.size();
    }

    const TimingStatistics &PerformanceWidget::mainTickStatistics() const noexcept {
        return m_main_tick;
    }

    const TimingStatistics &PerformanceWidget::mainPhaseStatistics(const std::size_t phase) const noexcept {
        PPR_ASSERT(phase < kMainTickPhaseCount);
        return m_main_phases[phase];
    }

    float PerformanceWidget::framesPerSecond() const noexcept {
        const float average = m_frame.m_statistics.m_average;
        return average > 0.0f ? 1000.0f / average : 0.0f;
    }

    std::size_t PerformanceWidget::gpuSampleCount() const noexcept {
        return m_gpu_samples.size();
    }
    const TimingStatistics &PerformanceWidget::gpuStatistics() const noexcept {
        return m_gpu;
    }

    std::size_t PerformanceWidget::sampleCount() const noexcept {
        return m_frame.m_samples.size();
    }
    const TimingStatistics &PerformanceWidget::frameStatistics() const noexcept {
        return m_frame.m_statistics;
    }
    const TimingStatistics &PerformanceWidget::renderStatistics() const noexcept {
        return m_render.m_statistics;
    }

    // ------------------------------------------------------------------
    // performance presentation
    // ------------------------------------------------------------------

    void PerformanceWidget::draw(const float bottom_inset) const {
        const ImGuiIO &io = ImGui::GetIO();
        if (io.DisplaySize.x <= 32.0f or io.DisplaySize.y <= bottom_inset + 32.0f) {
            return;
        }

        ImGui::SetNextWindowPos(
            ImVec2{8.0f, io.DisplaySize.y - bottom_inset - 8.0f}, ImGuiCond_Always, ImVec2{0.0f, 1.0f});
        const float width = std::min(440.0f, io.DisplaySize.x - 32.0f);
        ImGui::SetNextWindowSize(ImVec2{width + ImGui::GetStyle().WindowPadding.x * 2.0f, 0.0f}, ImGuiCond_Always);
        constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration |
                                           ImGuiWindowFlags_NoInputs |
                                           ImGuiWindowFlags_NoSavedSettings |
                                           ImGuiWindowFlags_NoFocusOnAppearing |
                                           ImGuiWindowFlags_NoNav |
                                           ImGuiWindowFlags_NoMove |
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

    void PerformanceWidget::drawContents() const {
        // The trace owns the full content width instead of a fixed ceiling, so
        // widening the window spreads the same samples across a longer plot
        // rather than adding samples to it.
        const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x);
        const auto read_sample = [](void *data, const int index) {
            return (*static_cast<const RingBuffer<float, kWindow> *>(data))[static_cast<std::size_t>(index)];
        };
        const auto read_tick = [](void *data, const int index) {
            return (*static_cast<const RingBuffer<MainTickSample, kWindow> *>(data))[static_cast<std::size_t>(index)]
                .m_total;
        };
        const auto read_aggregate = [](void *data, const int index) {
            return (*static_cast<const std::array<float, kWindow> *>(data))[static_cast<std::size_t>(index)];
        };
        const auto plot_cpu = [&](const char *label, const char *description, const CpuHistory &history) {
            // ImGui borrows mutable void*, but the callback only reads.
            drawGraph(
                label, description, read_sample, const_cast<RingBuffer<float, kWindow> *>(&history.m_samples),
                checked_cast<int>(history.m_samples.size()), history.m_statistics, width);
        };

        // FPS is derived from the measured main-loop cadence, not a fixed timer.
        ImGui::Text("FPS %.1f", static_cast<double>(framesPerSecond()));
        ImGui::SameLine();
        ImGui::TextDisabled(
            "· %.2f ms/frame · budget %.2f ms", static_cast<double>(m_frame.m_statistics.m_average),
            static_cast<double>(kBudgetMs));

        plot_cpu("Frame cadence", "Main-loop interval between updates, ms.", m_frame);

        if (m_main_ticks.isEmpty()) {
            ImGui::TextDisabled("Main tick: no update samples");
            ImGui::Dummy(ImVec2{width, 44.0f});
        } else {
            drawGraph(
                "Main tick", "Main-thread update work per frame, ms. Excludes inter-lane sync and GPU waits.",
                read_tick, const_cast<RingBuffer<MainTickSample, kWindow> *>(&m_main_ticks),
                checked_cast<int>(m_main_ticks.size()), m_main_tick, width, 2, 0.1f);
        }

        plot_cpu("Render CPU", "Lane execution per executed frame, ms.", m_render);

        std::array<float, kWindow> aggregate_totals{};
        std::size_t aggregate_count = 0u;
        for (std::size_t index = 0u; index < m_frame_executions.size(); ++index) {
            const FrameExecutionRecord &record = m_frame_executions[index];
            if (record.m_has_aggregate) {
                aggregate_totals[aggregate_count++] = stageTotalMs(record);
            }
        }
        if (aggregate_count == 0u) {
            ImGui::TextDisabled("retired A+B+C: no retired frames");
            ImGui::Dummy(ImVec2{width, 44.0f});
        } else {
            drawGraph(
                "retired A+B+C", "Retired scene+resolve+present GPU per executed frame, ms.", read_aggregate,
                &aggregate_totals, checked_cast<int>(aggregate_count), m_aggregates, width, 3, 0.01f);
        }

        // ------------------------------------------------------------------
        // per-frame execution history
        // ------------------------------------------------------------------

        const std::size_t executions = m_frame_executions.size();
        const float stride = width / static_cast<float>(kWindow);
        const float bar_width = std::max(1.0f, stride - 0.5f);
        const std::array<ImU32, 3> stage_colors{
            ImGui::GetColorU32(theme::kAccent.vec4(0.90f)), ImGui::GetColorU32(theme::kWarning.vec4(0.90f)),
            ImGui::GetColorU32(theme::kTextSecondary.vec4(0.90f))};

        if (executions == 0u) {
            ImGui::TextDisabled("Per-frame execution: no processed frames");
        } else {
            // Stacked A+B+C bars: one column per processed frame, gaps where a
            // frame never retired its stages.
            ImGui::TextUnformatted("Retired A+B+C per frame");
            constexpr float bars_height = 46.0f;
            const ImVec2 bars_origin = ImGui::GetCursorScreenPos();
            float peak = 1.0f;
            for (std::size_t index = 0u; index < executions; ++index) {
                if (m_frame_executions[index].m_has_aggregate) {
                    peak = std::max(peak, stageTotalMs(m_frame_executions[index]));
                }
            }

            ImDrawList *const bars = ImGui::GetWindowDrawList();
            for (std::size_t index = 0u; index < executions; ++index) {
                const FrameExecutionRecord &record = m_frame_executions[index];
                if (not record.m_has_aggregate) {
                    continue;
                }

                const float x0 = bars_origin.x + stride * static_cast<float>(index);
                const float x1 = x0 + bar_width;
                float y = bars_origin.y + bars_height;
                for (std::size_t stage = 0u; stage < 3u; ++stage) {
                    const float slice = record.m_stage_ms[stage] / peak * bars_height;
                    y -= slice;
                    bars->AddRectFilled(ImVec2{x0, y}, ImVec2{x1, y + slice}, stage_colors[stage]);
                }
            }
            ImGui::Dummy(ImVec2{width, bars_height});

            ImGui::TextColored(theme::kAccent.vec4(0.90f), "A scene");
            ImGui::SameLine();
            ImGui::TextColored(theme::kWarning.vec4(0.90f), "B resolve");
            ImGui::SameLine();
            ImGui::TextColored(theme::kTextSecondary.vec4(0.90f), "C present");

            // Execution strip: what each processed frame actually did.
            ImGui::TextUnformatted("Per-frame execution");
            constexpr float strip_height = 10.0f;
            const ImVec2 strip_origin = ImGui::GetCursorScreenPos();
            ImDrawList *const strip = ImGui::GetWindowDrawList();
            for (std::size_t index = 0u; index < executions; ++index) {
                ImU32 color = 0u;
                switch (m_frame_executions[index].m_picture) {
                    case EFramePicture::live: color = ImGui::GetColorU32(theme::kAccent.vec4(0.90f)); break;
                    case EFramePicture::retained: color = ImGui::GetColorU32(theme::kWarning.vec4(0.90f)); break;
                    case EFramePicture::absent: color = ImGui::GetColorU32(theme::kBorder.vec4(0.90f)); break;
                }

                const float x0 = strip_origin.x + stride * static_cast<float>(index);
                strip->AddRectFilled(
                    ImVec2{x0, strip_origin.y}, ImVec2{x0 + bar_width, strip_origin.y + strip_height}, color);
            }
            ImGui::Dummy(ImVec2{width, strip_height});

            ImGui::TextDisabled("live (A+B+C)");
            ImGui::SameLine();
            ImGui::TextDisabled("retained (present only)");
            ImGui::SameLine();
            ImGui::TextDisabled("absent");
        }

        // ------------------------------------------------------------------
        // main tick phase split and GPU passes
        // ------------------------------------------------------------------

        if (not m_main_ticks.isEmpty()) {
            ImGui::SeparatorText("Main tick phases");
            for (std::size_t phase = 0u; phase < kMainTickPhaseCount; ++phase) {
                ImGui::TextUnformatted(kMainTickPhaseNames[phase]);
                ImGui::SameLine();
                ImGui::Text("%6.3f ms avg", static_cast<double>(m_main_phases[phase].m_average));
            }
        }

        const auto passes = gpuPasses();
        if (not passes.empty()) {
            ImGui::SeparatorText("Last measured GPU command work by pass");
            for (const GpuPassSample &pass: passes) {
                ImGui::TextUnformatted(pass.m_label.c_str());
                ImGui::SameLine();
                ImGui::Text("%6.3f ms", static_cast<double>(pass.m_milliseconds));
            }
        }
    }
}
