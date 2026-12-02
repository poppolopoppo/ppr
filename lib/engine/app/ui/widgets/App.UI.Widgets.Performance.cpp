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

    void PerformanceWidget::setGpuStageTimings(
        const u64 frame, const std::array<EGpuCommandTiming, kGpuStageCount> &stages) noexcept {
        m_gpu_stage_frame = frame;
        m_gpu_stage_timings = stages;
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
        const auto plot_cpu = [&](const char *label, const char *description, const CpuHistory &history) {
            // ImGui borrows mutable void*, but the callback only reads.
            drawGraph(
                label, description, read_sample, const_cast<RingBuffer<float, kWindow> *>(&history.m_samples),
                checked_cast<int>(history.m_samples.size()), history.m_statistics, width);
        };

        plot_cpu("Frame cadence", "Main-loop interval between updates, ms.", m_frame);
        plot_cpu("Render CPU", "Lane execution per executed frame, ms.", m_render);

        if (m_gpu_samples.isEmpty()) {
            ImGui::TextDisabled("GPU C command work: no retired samples");
            ImGui::Dummy(ImVec2{width, 44.0f});
        } else {
            drawGraph(
                "GPU C command work", "Retired stage-C GPU timestamps only. Excludes display latency.", read_sample,
                const_cast<RingBuffer<float, kWindow> *>(&m_gpu_samples), checked_cast<int>(m_gpu_samples.size()),
                m_gpu, width, 3, 0.01f);
        }

        if (m_gpu_stage_frame) {
            const auto label = [](const EGpuCommandTiming state) {
                switch (state) {
                    case EGpuCommandTiming::not_executed: return "not executed";
                    case EGpuCommandTiming::not_instrumented: return "not instrumented";
                    case EGpuCommandTiming::pending: return "pending";
                    case EGpuCommandTiming::retired: return "retired";
                    case EGpuCommandTiming::unsupported: return "unsupported";
                }
                std::unreachable();
            };

            ImGui::Text("GPU timing for frame %llu", static_cast<unsigned long long>(*m_gpu_stage_frame));
            ImGui::TextDisabled(
                "A: %s · B: %s · C: %s", label(m_gpu_stage_timings[0]), label(m_gpu_stage_timings[1]),
                label(m_gpu_stage_timings[2]));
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
