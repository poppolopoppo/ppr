module;
#include "pP/Macros.h"

module game.application;
import :diagnostics;
import engine.rhi;
import game.display;
import std;

namespace pP::game {
    PPR_DEFINE_LOG_CATEGORY(GameDiagnosticsLog, info, none)

    // ------------------------------------------------------------------
    // profile capture readiness
    // ------------------------------------------------------------------

    void ProfileFrames::observe(const RenderFrameResult &result) noexcept {
        if (not result.m_presented or result.m_error or result.m_dropped) {
            ++m_rejected;
            return;
        }

        if (result.m_stages[kRenderStageScene].m_settlement != FrameSettlement::kSubmitted or
            result.m_stages[kRenderStageResolve].m_settlement != FrameSettlement::kSubmitted or
            result.m_presented_grid.m_world_generation == 0u) {
            ++m_ui_only;
            return;
        }

        // The first accepted frame in each world establishes its baseline.
        const double active = time::seconds(result.m_active_elapsed);
        if (m_world.m_world_generation == result.m_presented_grid.m_world_generation) {
            m_active_seconds += std::max(0.0, active - m_last_seconds);
        }

        ++m_accepted;
        m_last_seconds = active;
        m_frame = result.m_frame_id;
        m_world = result.m_presented_grid;
    }

    // ------------------------------------------------------------------
    // Update gap and phase reporting
    // ------------------------------------------------------------------

    void GameDiagnostics::beginControls(const TimePoint now) noexcept {
        if (m_last_control_observed) {
            m_max_control_gap = std::max(m_max_control_gap, now - *m_last_control_observed);
        }

        m_last_control_observed = now;
    }

    void GameDiagnostics::endControls(const TimeSpan elapsed) noexcept {
        ++m_control_polls;
        m_max_control_work = std::max(m_max_control_work, elapsed);
    }

    void GameDiagnostics::endRender(const TimeSpan elapsed) noexcept {
        m_max_render_work = std::max(m_max_render_work, elapsed);
    }

    void GameDiagnostics::endUpdate(const u32 phase, const TimeSpan elapsed) noexcept {
        auto &sample = m_worldgen_observations[phase];
        sample.m_max_update_work = std::max(sample.m_max_update_work, elapsed);
        m_last_update_work = elapsed;
    }

    void GameDiagnostics::observeFrame(
        const u32 phase, const RenderFrameResult &result, const bool loading, const TimePoint now) noexcept {
        auto &sample = m_worldgen_observations[phase];
        if (const auto &execution = result.m_execution_sample) {
            ++sample.m_executions;
            sample.m_max_queue_delay = std::max(sample.m_max_queue_delay, execution->m_queue_delay);
            sample.m_max_lane_execution = std::max(sample.m_max_lane_execution, execution->m_execution);
        }

        if (const auto &cpu = result.m_cpu_observations) {
            const auto &peak = sample.m_max_cpu_frame;
            if (not peak or cpu->m_end - cpu->m_start > peak->m_end - peak->m_start) {
                sample.m_max_cpu_frame = *cpu;
            }
        }

        if (not result.m_presented or result.m_error or result.m_dropped) {
            return;
        }

        ++sample.m_presentations;
        if (m_last_presentation_observed) {
            sample.m_max_presentation_gap = std::max(
                sample.m_max_presentation_gap, now - *m_last_presentation_observed);
        }

        m_last_presentation_observed = now;
        if (loading and not m_first_loading_observed) {
            m_first_loading_observed = now;
        }
    }

    void GameDiagnostics::observeWorld(const TimePoint now) noexcept {
        if (not m_first_world_observed) {
            m_first_world_observed = now;
        }
    }

    void GameDiagnostics::beginUpdate(
        const TimePoint now, const u32 phase, const FrameAdmissionInterval &admission,
        const std::optional<RenderExecutionSample> &last) noexcept {
        auto &sample = m_worldgen_observations[phase];
        ++sample.m_updates;

        if (m_last_update_observed) {
            const auto gap = now - *m_last_update_observed;
            if (gap > sample.m_max_update_gap) {
                sample.m_max_update_gap = gap;
                sample.m_gap_previous_phase = m_last_update_phase;
                sample.m_gap_previous_update_work = m_last_update_work;
                sample.m_gap_last_execution = last;
                sample.m_gap_admission = admission;
                sample.m_gap_start = *m_last_update_observed;
                sample.m_gap_end = now;
            }
        }

        m_last_update_observed = now;
        m_last_update_phase = phase;
        m_peak_background_outstanding = std::max(
            m_peak_background_outstanding, static_cast<u64>(parallel::backgroundPool().getNumOutstandingTasks()));
    }

    void GameDiagnostics::report(
        const std::string_view m_worldgen_profile, const u64 m_requested_seed,
        const FrameAdmissionObservations &admission, const ApplicationEditor::RenderDiagnostics &diagnostics) const {
        std::println(
            "[worldgen-observation] profile={} last_requested_seed={:016x} cell_size_bytes={} control_polls={} max_control_ms={:.6f} candidate_commands={} peak_background_outstanding={}",
            m_worldgen_profile, m_requested_seed, sizeof(sim::Cell), m_control_polls,
            time::seconds(m_max_control_work) * 1000.0, m_world_commands_observed, m_peak_background_outstanding);
        if (m_first_loading_observed) {
            std::println(
                "[worldgen-observation] startup_to_loading_ack_ms={:.6f}",
                time::seconds(*m_first_loading_observed - m_observation_start) * 1000.0);
        }
        const auto drops = [&](const ERenderFrameDrop reason) {
            return diagnostics.m_drops[static_cast<std::size_t>(reason)];
        };
        const auto print_slab = [](const char *milestone, const u64 samples, const SlabWorkCounts &work) {
            std::println(
                "[slab-work] milestone={} samples={} upload_bytes={} upload_ranges={} visible_blocks={} visible_groups={} indirect_records={} triangles={}",
                milestone, samples, work.m_upload_bytes, work.m_upload_ranges, work.m_visible_blocks,
                work.m_visible_groups, work.m_indirect_records, work.m_triangles);
        };
        std::println(
            "[render-drops] writer_sealed={} stale_boundary={} obsolete_surface={} queue_full={} stage_capacity={}",
            drops(ERenderFrameDrop::writer_sealed), drops(ERenderFrameDrop::stale_boundary),
            drops(ERenderFrameDrop::obsolete_surface), drops(ERenderFrameDrop::queue_full),
            drops(ERenderFrameDrop::stage_capacity));
        print_slab("attempted", diagnostics.m_slab_attempts, diagnostics.m_attempted_slab_work);
        print_slab("submitted", diagnostics.m_slab_submits, diagnostics.m_submitted_slab_work);
        print_slab("retired", diagnostics.m_slab_retirements, diagnostics.m_retired_slab_work);

        std::println("[worldgen-observation] max_render_build_ms={:.6f}", time::seconds(m_max_render_work) * 1000.0);
        std::println(
            "[worldgen-admission] attempts={} skipped={} max_consecutive_skips={} max_controls_ms={:.6f} max_clock_ms={:.6f} max_probe_ms={:.6f} max_total_ms={:.6f} max_sleep_slice_ms={:.6f} max_sleep_overshoot_ms={:.6f} max_control_poll_gap_ms={:.6f}",
            admission.m_attempts, admission.m_skipped, admission.m_max_consecutive_skips,
            time::seconds(admission.m_max_controls) * 1000.0, time::seconds(admission.m_max_clock) * 1000.0,
            time::seconds(admission.m_max_probe) * 1000.0, time::seconds(admission.m_max_total) * 1000.0,
            time::seconds(admission.m_max_sleep_slice) * 1000.0,
            time::seconds(admission.m_max_sleep_overshoot) * 1000.0, time::seconds(m_max_control_gap) * 1000.0);
        if (m_first_loading_observed and m_first_world_observed) {
            std::println(
                "[worldgen-observation] loading_ack_to_world_ack_ms={:.6f}",
                time::seconds(*m_first_world_observed - *m_first_loading_observed) * 1000.0);
        }
        constexpr std::array names{
            "queued", "layout", "terrain", "caves", "initial_matter", "validation", "physics", "publishing", "retiring",
            "capturing", "staging", "live"};
        static_assert(names.size() == kLiveWorldObservation + 1u);
        for (u32 phase = 0u; phase < names.size(); ++phase) {
            const auto &sample = m_worldgen_observations[phase];
            if (sample.m_max_cpu_frame) {
                const auto &cpu = *sample.m_max_cpu_frame;
                std::println(
                    "[worldgen-frame-cpu] observed_phase={} frame={} start_ms={:.6f} end_ms={:.6f} total_ms={:.6f} staging_ms={:.6f} uploads_ms={:.6f} grid_prepare_ms={:.6f} grid_draw_ms={:.6f} triangle_draw_ms={:.6f} ui_draw_ms={:.6f} surface_ms={:.6f} gap_start_ms={:.6f} gap_end_ms={:.6f}",
                    names[phase], cpu.m_frame_id, time::seconds(cpu.m_start - m_observation_start) * 1000.0,
                    time::seconds(cpu.m_end - m_observation_start) * 1000.0,
                    time::seconds(cpu.m_end - cpu.m_start) * 1000.0, time::seconds(cpu.m_staging) * 1000.0,
                    time::seconds(cpu.m_uploads) * 1000.0, time::seconds(cpu.m_grid_prepare) * 1000.0,
                    time::seconds(cpu.m_grid_draw) * 1000.0, time::seconds(cpu.m_triangle_draw) * 1000.0,
                    time::seconds(cpu.m_ui_draw) * 1000.0, time::seconds(cpu.m_surface) * 1000.0,
                    time::seconds(sample.m_gap_start - m_observation_start) * 1000.0,
                    time::seconds(sample.m_gap_end - m_observation_start) * 1000.0);
            }
            std::println(
                "[worldgen-observation] phase={} updates={} presented_acks={} max_update_gap_ms={:.6f} max_update_work_ms={:.6f} max_presented_ack_gap_ms={:.6f}",
                names[phase], sample.m_updates, sample.m_presentations, time::seconds(sample.m_max_update_gap) * 1000.0,
                time::seconds(sample.m_max_update_work) * 1000.0,
                time::seconds(sample.m_max_presentation_gap) * 1000.0);
            if (sample.m_max_update_gap > TimeSpan{}) {
                std::println(
                    "[worldgen-gap-context] phase={} previous_phase={} previous_update_work_ms={:.6f} last_execution_frame={} last_execution_ms={:.6f}",
                    names[phase], names[sample.m_gap_previous_phase],
                    time::seconds(sample.m_gap_previous_update_work) * 1000.0,
                    sample.m_gap_last_execution.value_or(RenderExecutionSample{}).m_frame_id,
                    time::seconds(sample.m_gap_last_execution.value_or(RenderExecutionSample{}).m_execution) * 1000.0);
                const auto &interval = sample.m_gap_admission;
                std::println(
                    "[worldgen-gap-admission] phase={} skipped={} suspended_skips={} credit_skips={} other_skips={} sampled_peak_outstanding={} admission_ms={:.6f} busy_wait_ms={:.6f} busy_service_ms={:.6f}",
                    names[phase], interval.m_skipped, interval.m_suspended_skips, interval.m_credit_skips,
                    interval.m_other_skips, interval.m_sampled_peak_outstanding,
                    time::seconds(interval.m_admission) * 1000.0, time::seconds(interval.m_busy_wait) * 1000.0,
                    time::seconds(interval.m_busy_service) * 1000.0);
            }
            std::println(
                "[worldgen-lane-cpu] phase={} executions={} max_queue_ms={:.6f} max_execute_ms={:.6f}", names[phase],
                sample.m_executions, time::seconds(sample.m_max_queue_delay) * 1000.0,
                time::seconds(sample.m_max_lane_execution) * 1000.0);
        }
        std::println(
            "[worldgen-observation] Observations aggregate all jobs in this application run; startup milestones describe the first world. Presentation times are CPU acknowledgment observations, not GPU timestamps or native input latency; background outstanding includes running work, not queue depth.");
        std::println(
            "[worldgen-frame-cpu] Phase is observed at completion delivery. Each phase maximum CPU frame and maximum update gap are selected independently; endpoints permit overlap checks. Surface time includes grid preparation and draw callbacks, so nested durations must not be added to surface time. All durations are CPU wall time, including blocking/descheduling, rather than GPU timestamps.");
        std::println(
            "[worldgen-gap-context] Gaps span successive update starts and can cross phases. The last execution describes the latest result delivered at the gap endpoint; queue delay and lane execution are recorded separately.");
    }


    // ------------------------------------------------------------------
    // Frame telemetry and asynchronous GPU stage correlation
    // ------------------------------------------------------------------

    inline constexpr std::string_view kMainLaneId{"main"};
    inline constexpr std::string_view kRenderLaneId{"render"};
    inline constexpr std::string_view kGpuLaneId{"gpu"};


    inline constexpr std::array<const char *, GameTelemetry::kMainTickPhaseCount> kMainTickPhaseNames{
        "UI observation", "Selection/input", "Sim/admit", "Panel"};

    /// Fixed-capacity writer for the scopes one producer knows about this
    /// frame. The panel copies every string during the publish call, so
    /// labels may borrow stack storage owned by the caller.
    struct GameTelemetry::ProfileScopeBatch {
        std::array<pP::ui::ProfileLane, 8u> m_lanes{};
        std::array<pP::ui::ProfileScopeSample, 48u> m_scopes{};
        std::size_t m_lane_count{};
        std::size_t m_scope_count{};

        void lane(const std::string_view id, const std::string_view label, const u32 order) noexcept {
            PPR_ASSERT(m_lane_count < m_lanes.size());
            if (m_lane_count == m_lanes.size()) {
                return;
            }
            m_lanes[m_lane_count++] = {.m_id = id, .m_label = label, .m_order = order};
        }

        void scope(
            const std::string_view id, const std::string_view label, const std::string_view lane_id,
            const std::string_view parent, const u32 order, const float milliseconds,
            const bool partitions_parent = true) noexcept {
            PPR_ASSERT(m_scope_count < m_scopes.size());
            if (m_scope_count == m_scopes.size()) {
                return;
            }
            m_scopes[m_scope_count++] = {
                .m_id = id,
                .m_label = label,
                .m_lane = lane_id,
                .m_parent = parent,
                .m_milliseconds = milliseconds,
                .m_order = order,
                .m_partitions_parent = partitions_parent};
        }

        [[nodiscard]] pP::ui::ProfileFrame frame() const noexcept {
            return {
                .m_lanes = std::span{m_lanes}.first(m_lane_count),
                .m_scopes = std::span{m_scopes}.first(m_scope_count)};
        }
    };

    // ------------------------------------------------------------------
    // Commit to first native present, independent of return cadence
    // ------------------------------------------------------------------

    void GameTelemetry::noteCommit(const WorldBoundary boundary, const TimePoint now) noexcept {
        if (boundary.isBound() and boundary.m_phase == EWorldBoundaryPhase::released) {
            m_commits[boundary.m_released_sequence % m_commits.size()] = {boundary, now};
        }
    }

    void GameTelemetry::matchCommit_(const RenderFrameResult &result) noexcept {
        if (not result.m_world_boundary or not result.m_world_boundary->isBound()) {
            return;
        }

        const auto &boundary = *result.m_world_boundary;
        auto &slot = m_commits[boundary.m_released_sequence % m_commits.size()];
        if (slot.m_boundary != boundary) {
            return;
        }

        const auto committed = slot.m_time;
        slot = {};
        const auto &cpu = result.m_cpu_observations;
        const auto &execution = result.m_execution_sample;
        if (not cpu or
            not execution or
            cpu->m_frame_id != result.m_frame_id or
            execution->m_frame_id != result.m_frame_id or
            m_latency.m_count == m_latency.m_totals.size()) {
            return;
        }

        const auto started = cpu->m_queued + execution->m_queue_delay;
        if (cpu->m_queued < committed or
            started < cpu->m_queued or
            cpu->m_present_start < started or
            result.m_present_return < cpu->m_present_start) {
            return;
        }

        const auto ms = [](const TimeSpan span) { return std::chrono::duration<float, std::milli>(span).count(); };
        m_latency.m_totals[m_latency.m_count++] = ms(result.m_present_return - committed);
        m_latency.m_admit += ms(cpu->m_queued - committed);
        m_latency.m_queue += ms(execution->m_queue_delay);
        m_latency.m_prepare += ms(cpu->m_present_start - started);
        m_latency.m_present += ms(result.m_present_return - cpu->m_present_start);
        m_latency.m_acquire += ms(cpu->m_acquire);
    }

    void GameTelemetry::finishLatencyWindow_() noexcept {
        auto &stats = m_presentation;
        stats.m_matches = m_latency.m_count;
        if (stats.m_matches != 0u) {
            const auto samples = std::span{m_latency.m_totals}.first(stats.m_matches);
            decltype(m_latency.m_totals) scratch{};
            const float count = static_cast<float>(stats.m_matches);
            stats.m_latency_ms = std::accumulate(samples.begin(), samples.end(), 0.0f) / count;
            stats.m_latency_p95_ms = percentile_nearest_rank(samples, scratch, 0.95f).value();
            stats.m_admit_ms = m_latency.m_admit / count;
            stats.m_queue_ms = m_latency.m_queue / count;
            stats.m_prepare_ms = m_latency.m_prepare / count;
            stats.m_present_ms = m_latency.m_present / count;
            stats.m_acquire_ms = m_latency.m_acquire / count;
        }

        stats.m_fences = m_latency.m_fences;
        if (stats.m_fences != 0u) {
            const float count = static_cast<float>(stats.m_fences);
            stats.m_fence = {m_latency.m_fence.m_lower_ms / count, m_latency.m_fence.m_observed_ms / count};
        }

        m_latency = {};
    }

    void GameTelemetry::observePresentation_(const RenderFrameResult &result) noexcept {
        if (result.m_dropped or result.m_error) {
            ++m_dropped;
            return;
        }
        if (not result.m_presented) {
            return;
        }

        const auto now = result.m_present_return;
        auto &stats = m_presentation;
        if (m_last_present and now <= *m_last_present) {
            return;
        }

        matchCommit_(result);
        if (not m_last_present) {
            m_last_present = now;
            m_last_boundary = result.m_world_boundary;
            m_window_start = now;
            stats.m_frames = 1u;
            m_updates = m_dropped = 0u;
            return;
        }

        const auto interval = now - *m_last_present;
        m_last_present = now;
        stats.m_last_ms = std::chrono::duration<float, std::milli>(interval).count();
        stats.m_max_ms = std::max(stats.m_max_ms, stats.m_last_ms);
        stats.m_average_ms += (stats.m_last_ms - stats.m_average_ms) / static_cast<float>(stats.m_frames);
        ++stats.m_frames;
        m_performance_widget.observeFrameInterval(result.m_frame_id, stats.m_last_ms);

        if (result.m_world_boundary and result.m_world_boundary != m_last_boundary) {
            ++m_world_changes;
        }
        m_last_boundary = result.m_world_boundary;

        if (result.m_scene_source == EFrameSceneSource::live_ab) {
            ++m_live;
        } else if (result.m_scene_source == EFrameSceneSource::released_ab) {
            ++m_redraw;
        } else if (result.m_scene_source == EFrameSceneSource::retained_c) {
            ++m_repeat;
        }

        const auto window = now - m_window_start;
        if (window >= std::chrono::seconds{1}) {
            finishLatencyWindow_();

            const auto rate = [seconds = std::chrono::duration<float>(window).count()](
                                  u32 &count) { return static_cast<float>(std::exchange(count, 0u)) / seconds; };
            stats.m_live_hz = rate(m_live);
            stats.m_redraw_hz = rate(m_redraw);
            stats.m_repeat_hz = rate(m_repeat);
            stats.m_drop_hz = rate(m_dropped);
            stats.m_client_hz = rate(m_updates);
            stats.m_world_hz = rate(m_world_changes);
            m_window_start = now;
        }
    }

    void GameTelemetry::observe(const RenderFrameResult &result) {
        observeGpuTimings_(result);
        observePresentation_(result);
        if (result.m_hrc_timing) {
            publishLightingScopes_(*result.m_hrc_timing);
        }

        publishRenderScopes_(result);
    }

    void GameTelemetry::observeGpuTimings_(const RenderFrameResult &frame) {
        const auto &batch = frame.m_gpu_timings;

        // Execution history is independent of GPU retirement: record what
        // this frame presented so the panel can show live/retained runs.
        const pP::ui::EFramePicture picture = [&] {
            if (frame.m_dropped) {
                return pP::ui::EFramePicture::rejected;
            }
            if (not frame.m_scene_source) {
                return pP::ui::EFramePicture::absent;
            }
            return *frame.m_scene_source == EFrameSceneSource::retained_c ? pP::ui::EFramePicture::retained
                                                                          : pP::ui::EFramePicture::live;
        }();
        const pP::ui::EFrameReason reason = [&] {
            if (frame.m_dropped) {
                switch (frame.m_drop_reason) {
                    case ERenderFrameDrop::writer_sealed: return pP::ui::EFrameReason::rejected_writer_sealed;
                    case ERenderFrameDrop::stale_boundary: return pP::ui::EFrameReason::rejected_stale_boundary;
                    case ERenderFrameDrop::obsolete_surface: return pP::ui::EFrameReason::rejected_obsolete_surface;
                    case ERenderFrameDrop::queue_full: return pP::ui::EFrameReason::rejected_queue_full;
                    case ERenderFrameDrop::stage_capacity: return pP::ui::EFrameReason::rejected_stage_capacity;
                    case ERenderFrameDrop::client_capacity: return pP::ui::EFrameReason::rejected_client_capacity;
                    case ERenderFrameDrop::none:
                    case ERenderFrameDrop::count: return pP::ui::EFrameReason::rejected_unknown;
                }
                return pP::ui::EFrameReason::rejected_unknown;
            }
            if (not frame.m_scene_source) {
                return pP::ui::EFrameReason::absent_no_world;
            }
            return *frame.m_scene_source == EFrameSceneSource::retained_c ? pP::ui::EFrameReason::retained_latched
                                                                          : pP::ui::EFrameReason::none;
        }();
        m_performance_widget.noteFrameExecution(frame.m_frame_id, picture, reason);

        const RenderStageResult &scene_stage = frame.m_stages[kRenderStageScene];
        if (scene_stage.m_settlement == FrameSettlement::kSubmitted) {
            recordSceneSubmission_(scene_stage.m_submission, frame.m_frame_id);
        }

        if (not batch.m_supported.has_value() or not *batch.m_supported) {
            return;
        }

        // Every stage this frame submitted is expected to retire with a
        // measurement. A retained frame submits only C, so its aggregate is
        // the present-only cost.
        registerPendingGpuFrame_(frame);
        for (const GpuFrameTiming &timing: std::span{batch.m_samples}.first(batch.m_count)) {
            if (not timing.m_stage) {
                continue;
            }
            const GpuStageIdentity &identity = *timing.m_stage;
            if (identity.m_stage >= kRenderStageCount) {
                continue;
            }

            if (identity.m_stage == kRenderStagePresent and timing.m_surface_fence) {
                ++m_latency.m_fences;
                m_latency.m_fence.m_lower_ms += timing.m_surface_fence->m_lower_ms;
                m_latency.m_fence.m_observed_ms += timing.m_surface_fence->m_observed_ms;
            }

            collectPendingGpuStage_(identity.m_frame_id, identity.m_stage, timing.m_submission, timing);
        }
    }

    void GameTelemetry::registerPendingGpuFrame_(const RenderFrameResult &frame) noexcept {
        for (const PendingGpuFrame &existing: m_pending_gpu_frames) {
            if (existing.m_active and existing.m_frame_id == frame.m_frame_id) {
                return;
            }
        }

        PendingGpuFrame entry{};
        entry.m_frame_id = frame.m_frame_id;
        for (u32 stage = 0u; stage < kRenderStageCount; ++stage) {
            const RenderStageResult &result = frame.m_stages[stage];
            if (result.m_settlement != FrameSettlement::kSubmitted or result.m_submission == kFenceValueNone) {
                continue;
            }
            // A submit that got no query slot never produces a measurement.
            // Publishing only the timed subset would misstate A+B+C, so the
            // frame is a gap instead of a permanently stalled aggregate.
            if (not result.m_timing_acquired) {
                return;
            }
            entry.m_stages[stage].m_expected = true;
            entry.m_stages[stage].m_submission = result.m_submission;
            ++entry.m_expected;
        }
        if (entry.m_expected == 0u) {
            return;
        }

        PendingGpuFrame *slot = nullptr;
        for (PendingGpuFrame &candidate: m_pending_gpu_frames) {
            if (not candidate.m_active) {
                slot = &candidate;
                break;
            }
        }
        if (slot == nullptr) {
            slot = &m_pending_gpu_frames.front();
            for (PendingGpuFrame &candidate: m_pending_gpu_frames) {
                if (candidate.m_frame_id < slot->m_frame_id) {
                    slot = &candidate;
                }
            }
        }

        entry.m_active = true;
        *slot = entry;
    }

    void GameTelemetry::collectPendingGpuStage_(
        const u64 frame_id, const u32 stage, const FenceCompletionValue submission,
        const GpuFrameTiming &timing) noexcept {
        for (PendingGpuFrame &entry: m_pending_gpu_frames) {
            if (not entry.m_active or entry.m_frame_id != frame_id) {
                continue;
            }

            PendingGpuFrame::Stage &slot = entry.m_stages[stage];
            if (not slot.m_expected or slot.m_retired or slot.m_submission != submission) {
                return;
            }

            slot.m_retired = true;
            slot.m_milliseconds = timing.m_milliseconds;
            slot.m_scene_ranges = timing.m_scene_ranges;
            ++entry.m_retired;
            if (entry.m_retired == entry.m_expected) {
                publishPendingGpuFrame_(entry);
                entry.m_active = false;
            }
            return;
        }
    }

    void GameTelemetry::publishPendingGpuFrame_(const PendingGpuFrame &entry) noexcept {
        ProfileScopeBatch scopes;
        scopes.lane(kGpuLaneId, "GPU A+B+C", 2u);
        for (u32 stage = 0u; stage < kRenderStageCount; ++stage) {
            if (entry.m_stages[stage].m_retired) {
                appendGpuStageScopes_(scopes, entry.m_stages[stage], stage);
            }
        }
        if (scopes.m_scope_count != 0u) {
            m_performance_widget.observeProfileScopes(entry.m_frame_id, scopes.frame());
        }
        m_published_gpu_frames[m_published_gpu_frame_cursor++ % kPublishedGpuFrameCapacity] = entry.m_frame_id;
    }

    void GameTelemetry::appendGpuStageScopes_(
        ProfileScopeBatch &scopes, const PendingGpuFrame::Stage &stage, const u32 index) noexcept {
        static constexpr std::array<std::string_view, kRenderStageCount> kStageIds{
            "gpu.scene", "gpu.resolve", "gpu.present"};
        static constexpr std::array<const char *, kRenderStageCount> kStageLabels{"Scene", "Resolve", "Present"};
        static constexpr std::array<std::string_view, kGpuSceneRangeCount> kSceneRangeIds{
            "gpu.scene.lighting", "gpu.scene.particles", "gpu.scene.solid_liquid", "gpu.scene.gas",
            "gpu.scene.background", "gpu.scene.actors", "gpu.scene.terrain", "gpu.scene.transparency"};
        static constexpr std::array<const char *, kGpuSceneRangeCount> kSceneRangeLabels{
            "Lighting", "Particles", "Solid/liquid", "Gas", "Background", "Actors", "Terrain", "Transparency"};

        scopes.scope(kStageIds[index], kStageLabels[index], kGpuLaneId, {}, index, stage.m_milliseconds);
        if (index != kRenderStageScene) {
            return;
        }

        float covered = 0.0f;
        for (u32 range = 0u; range < kGpuSceneRangeCount; ++range) {
            const auto milliseconds = stage.m_scene_ranges[range];
            if (not milliseconds) {
                continue;
            }
            covered += *milliseconds;
            scopes.scope(
                kSceneRangeIds[range], kSceneRangeLabels[range], kGpuLaneId, kStageIds[index], 10u + range,
                *milliseconds);
        }
        if (stage.m_milliseconds > covered) {
            scopes.scope(
                "gpu.scene.other", "Scene other", kGpuLaneId, kStageIds[index], 30u, stage.m_milliseconds - covered);
        }
    }

    void GameTelemetry::recordSceneSubmission_(const FenceCompletionValue submission, const u64 frame) noexcept {
        if (submission == kFenceValueNone) {
            return;
        }

        SceneSubmissionFrame &slot =
            m_scene_submission_frames[m_scene_submission_frame_cursor++ % kSceneSubmissionFrameCapacity];
        slot = {.m_submission = submission, .m_frame = frame, .m_valid = true};
    }

    std::optional<u64> GameTelemetry::frameForSceneSubmission_(const FenceCompletionValue submission) const noexcept {
        for (const SceneSubmissionFrame &slot: m_scene_submission_frames) {
            if (slot.m_valid and slot.m_submission == submission) {
                return slot.m_frame;
            }
        }
        return std::nullopt;
    }

    bool GameTelemetry::gpuAggregateKnown_(const u64 frame) const noexcept {
        for (const PendingGpuFrame &entry: m_pending_gpu_frames) {
            if (entry.m_active and entry.m_frame_id == frame) {
                return true;
            }
        }
        const std::size_t known = std::min<std::size_t>(m_published_gpu_frame_cursor, kPublishedGpuFrameCapacity);
        const auto recent = std::span{m_published_gpu_frames}.first(known);
        return std::ranges::find(recent, frame) != recent.end();
    }

    void GameTelemetry::publishLightingScopes_(const RenderFrameResult::HrcTimingSample &timing) noexcept {
        // The renderer exposes the newest completed solve sticky; publish
        // each solve exactly once. Advance the marker even when the scene
        // frame has already left the small submission ring.
        if (timing.m_submission <= m_last_published_hrc_submission) {
            return;
        }
        m_last_published_hrc_submission = timing.m_submission;

        const std::optional<u64> frame_id = frameForSceneSubmission_(timing.m_submission);
        if (not frame_id or not gpuAggregateKnown_(*frame_id)) {
            return;
        }

        static constexpr std::array<std::string_view, 7u> kStageIds{
            "gpu.scene.lighting.source", "gpu.scene.lighting.trace", "gpu.scene.lighting.upsweep",
            "gpu.scene.lighting.sky", "gpu.scene.lighting.down", "gpu.scene.lighting.draw",
            "gpu.scene.lighting.bridge"};
        static constexpr std::array<const char *, 7u> kStageLabels{
            "Source", "Trace", "Upsweep", "Sky", "Down", "Draw", "Bridge"};

        // The stage-A lighting range owns the parent value; the HRC solve
        // only breaks that interval down. Publishing a second parent value
        // here would make Scene's children order-dependent.
        ProfileScopeBatch scopes;
        scopes.lane(kGpuLaneId, "GPU A+B+C", 2u);
        for (std::size_t stage = 0u; stage < timing.m_stages.size(); ++stage) {
            scopes.scope(
                kStageIds[stage], kStageLabels[stage], kGpuLaneId, "gpu.scene.lighting", static_cast<u32>(100u + stage),
                timing.m_stages[stage]);
        }
        m_performance_widget.observeProfileScopes(*frame_id, scopes.frame());
    }

    void GameTelemetry::publishRenderScopes_(const RenderFrameResult &result) noexcept {
        if (not result.m_execution_sample) {
            return;
        }
        m_last_execution = result.m_execution_sample;

        const auto milliseconds = [](const TimeSpan span) {
            return std::chrono::duration<float, std::milli>(span).count();
        };

        ProfileScopeBatch scopes;
        scopes.lane(kRenderLaneId, "Render CPU", 1u);
        scopes.scope("render.execute", "Execute", kRenderLaneId, {}, 0u, laneExecuteMs());
        // The wait is already inside the CPU phase spans that block; it is
        // a curated overlapping metric, not a partition of Execute.
        scopes.scope(
            "render.wait", "Wait for GPU", kRenderLaneId, "render.execute", 1u,
            milliseconds(m_last_execution->m_gpu_wait), false);
        if (result.m_cpu_observations) {
            const RenderCpuObservations &cpu = *result.m_cpu_observations;
            static constexpr std::array<std::string_view, 7u> kPhaseIds{
                "render.cpu.staging", "render.cpu.uploads", "render.cpu.grid_prepare", "render.cpu.grid_draw",
                "render.cpu.triangle_draw", "render.cpu.ui_draw", "render.cpu.surface"};
            static constexpr std::array<const char *, 7u> kPhaseLabels{
                "Staging", "Uploads", "Grid prepare", "Grid draw", "Triangle draw", "UI draw", "Surface"};
            const std::array<TimeSpan, 7u> phases{
                cpu.m_staging, cpu.m_uploads, cpu.m_grid_prepare, cpu.m_grid_draw, cpu.m_triangle_draw, cpu.m_ui_draw,
                cpu.m_surface};
            for (std::size_t phase = 0u; phase < phases.size(); ++phase) {
                scopes.scope(
                    kPhaseIds[phase], kPhaseLabels[phase], kRenderLaneId, "render.execute",
                    static_cast<u32>(2u + phase), milliseconds(phases[phase]));
            }
        }
        m_performance_widget.observeProfileScopes(result.m_frame_id, scopes.frame());
    }

    void GameTelemetry::publishMain(const u64 frame, const float total, const std::span<const float> phases) noexcept {
        ++m_updates;

        static constexpr std::array<std::string_view, kMainTickPhaseCount> kPhaseIds{
            "main.phase.ui", "main.phase.input", "main.phase.sim", "main.phase.panel"};

        ProfileScopeBatch scopes;
        scopes.lane(kMainLaneId, "Main Tick", 0u);
        scopes.scope("main.total", "Main Tick", kMainLaneId, {}, 0u, total);
        for (std::size_t phase = 0u; phase < phases.size(); ++phase) {
            scopes.scope(
                kPhaseIds[phase], kMainTickPhaseNames[phase], kMainLaneId, "main.total", static_cast<u32>(1u + phase),
                phases[phase]);
        }
        m_performance_widget.observeProfileScopes(frame, scopes.frame());
    }

    // ------------------------------------------------------------------
    // Interactive screenshots
    // ------------------------------------------------------------------

    pP::ui::EScreenshotState GameDiagnostics::screenshotStatus(
        const bool readback, const bool exercising) const noexcept {
        using State = pP::ui::EScreenshotState;
        if (capturePending()) {
            return State::pending;
        }
        if (not readback or exercising or m_capture_frame_path) {
            return State::unavailable;
        }
        return m_screenshot_failed ? State::failed : State::ready;
    }

    bool GameDiagnostics::bindScreenshot(
        const pP::ui::EScreenshotState status, const std::optional<std::chrono::sys_seconds> requested, const u64 frame,
        const pP::ui::ReproductionInfo &reproduction, const std::string_view text,
        const std23::function_ref<Expected<u64>()> admit) {
        if (m_screenshot) {
            // Only a never-attempted frame can be replaced. Keep the original
            // request time, but label the image with the new frame's metadata.
            if (m_screenshot->m_frame) {
                return false;
            }
            m_screenshot->m_destination = makeScreenshotPath(
                m_screenshot->m_destination.parent_path(), m_screenshot->m_utc, reproduction);
        } else {
            using State = pP::ui::EScreenshotState;
            if (not requested or (status != State::ready and status != State::failed)) {
                return false;
            }

            m_saved_screenshot_path.clear();
            const auto executable = hal::process::currentExecutablePath();
            const auto destination = makeScreenshotPath(
                executable.parent_path() / "captures", *requested, reproduction);
            std::error_code error{};
            if (executable.empty()) {
                error = std::make_error_code(std::errc::not_connected);
            }
            auto path = error ? std::filesystem::path{} : std::filesystem::absolute(destination, error);

            const Expected<u64> sequence = error ? std::unexpected{error} : admit();
            m_screenshot_failed = not sequence;
            if (not sequence) {
                logScreenshotFailure(error ? destination : path, sequence.error());
                return false;
            }
            m_screenshot.emplace(
                PendingScreenshot{.m_destination = std::move(path), .m_utc = *requested, .m_sequence = *sequence});
        }

        m_screenshot->m_reproduction = text;
        m_screenshot->m_frame = frame;
        return true;
    }

    void GameDiagnostics::settleScreenshot(
        const RenderFrameResult &result, const std23::function_ref<std::error_code(u64)> rearm) {
        if (not m_screenshot or m_screenshot->m_frame != result.m_frame_id) {
            return;
        }
        if (not result.m_surface_capture_attempted) {
            m_screenshot->m_frame.reset();
            return;
        }
        if (result.m_surface_capture_sequence != m_screenshot->m_sequence) {
            return;
        }

        const auto saved = writeScreenshotResult(result, m_screenshot->m_destination, m_screenshot->m_reproduction);
        m_screenshot_failed = not saved;
        if (saved) {
            m_saved_screenshot_path = screenshotPathText(*saved);
        }

        if (const auto error = rearm(m_screenshot->m_sequence)) {
            logScreenshotFailure(saved ? *saved : m_screenshot->m_destination, error);
            m_screenshot_failed = true;
        }
        m_screenshot.reset();
    }

    // ------------------------------------------------------------------
    // Automated frame capture
    // ------------------------------------------------------------------

    std::optional<std::error_code> takeFrameCapture(
        std::optional<u64> &sequence, const RenderFrameResult &frame) noexcept {
        if (not sequence or not frame.m_surface_capture_attempted or frame.m_surface_capture_sequence != sequence) {
            return std::nullopt;
        }

        sequence.reset();
        if (frame.m_surface_capture_error) {
            return frame.m_surface_capture_error;
        }
        if (not frame.m_presented or frame.m_dropped or frame.m_error or not frame.m_surface_pixels) {
            return std::make_error_code(std::errc::state_not_recoverable);
        }
        return std::error_code{};
    }

    bool GameDiagnostics::deferCaptureExit() const noexcept {
        if (not m_capture_frame_path or m_capture_frame_complete.load(std::memory_order_acquire)) {
            return false;
        }
        m_capture_deferred.store(true, std::memory_order_release);
        return true;
    }

    // ------------------------------------------------------------------
    // Profile SDK admission and completion
    // ------------------------------------------------------------------

    Expected<ProfileCaptureObservation> GameDiagnostics::profileObservation(
        RenderLane *const lane, const std::optional<u64> tick, const TimePoint now,
        const std23::function_ref<EProfileCaptureBackend()> backend) {
        if (not std::exchange(m_profile_backend_noted, true)) {
            m_profile_capture->noteBackend(backend(), now);
        }

        auto result = advanceSdk(lane);
        PPR_RETURN_UNEXPECTED_ON_FAIL(GameDiagnosticsLog, result);

        ProfileCaptureObservation observation{};
        if (*result) {
            observation.m_sdk_operation_completed = true;
            observation.m_sdk_operation = (**result).m_operation;
            observation.m_sdk_operation_error = (**result).m_error;
            observation.m_sdk_status = std::move((**result).m_status);
        }

        observation.m_accepted_scene_frames = std::exchange(m_profile_frames.m_accepted, 0u);
        observation.m_ui_only_frames = std::exchange(m_profile_frames.m_ui_only, 0u);
        observation.m_rejected_frames = std::exchange(m_profile_frames.m_rejected, 0u);
        observation.m_active_presentation_seconds = std::exchange(m_profile_frames.m_active_seconds, 0.0);

        m_profile_last_tick = tick.value_or(m_profile_last_tick);
        observation.m_tick = m_profile_last_tick;
        observation.m_scene_frame_index = m_profile_frames.m_frame;
        observation.m_screen_frame_index = m_profile_frames.m_frame;
        observation.m_world_id = m_profile_frames.m_world.m_world_generation;
        observation.m_publication_id = m_profile_frames.m_world.m_job_id;
        return observation;
    }

    bool GameDiagnostics::beginAcceptanceTrace() {
        if (not m_profile_sdk) {
            m_profile_sdk = createProfileCaptureSdk();
        }
        m_acceptance_trace = m_profile_sdk ? EProfileCaptureSdkOperation::initialize
                                           : EProfileCaptureSdkOperation::none;
        return m_profile_sdk != nullptr;
    }

    Expected<EProfileCaptureSdkOperation> GameDiagnostics::advanceAcceptanceTrace(
        RenderLane *const lane, const bool stationary) {
        using Operation = EProfileCaptureSdkOperation;
        // A busy lane retains the callable. Retry a start only in the stationary
        // window, but always collect a ticket that already owns the lane slot.
        if (m_acceptance_trace == Operation::none or
            (m_sdk_work and m_acceptance_trace == Operation::start_trace and not stationary)) {
            return Operation::none;
        }

        const auto result = advanceSdk(lane);
        PPR_RETURN_UNEXPECTED_ON_FAIL(GameDiagnosticsLog, result);
        if (*result) {
            const auto operation = (**result).m_operation;
            const auto error = (**result).m_error;
            if (not error) {
                m_acceptance_trace = operation == Operation::initialize ? Operation::activate
                                     : operation == Operation::activate ? Operation::start_trace
                                                                        : Operation::none;
            } else if (error != std::errc::not_connected) {
                PPR_LOG(
                    GameDiagnosticsLog, warning, "acceptance trace SDK operation failed",
                    {{"operation", static_cast<u32>(operation)}, {"error", error.message()}});
                m_acceptance_trace = Operation::none;
            }
        }

        // The profiler owns collection. Only start it during the sustained episode.
        if (sdkPending() or (m_acceptance_trace == Operation::start_trace and not stationary)) {
            return Operation::none;
        }
        return m_acceptance_trace;
    }

    void GameDiagnostics::requestSdk(
        const EProfileCaptureSdkOperation operation, Renderer &renderer, const EProfileCaptureBackend backend) {
        using Operation = EProfileCaptureSdkOperation;
        PPR_ASSERT(m_profile_sdk and not sdkPending() and operation != Operation::none);

        m_sdk_result.m_operation = operation;
        m_sdk_work = std::make_unique<RenderLaneOperation>([this, &renderer, operation, backend]() -> std::error_code {
            auto *const queue = renderer.graphicsQueue();
            if (not queue) {
                return std::make_error_code(std::errc::not_connected);
            }

            switch (operation) {
                case Operation::initialize: return m_profile_sdk->initialize();
                case Operation::activate: return m_profile_sdk->activate(rhi::getNativeQueueObject(*queue), backend);
                case Operation::start_trace: return m_profile_sdk->startTrace();
                case Operation::poll: return m_profile_sdk->poll(m_sdk_result.m_status);
                case Operation::none: return std::make_error_code(std::errc::invalid_argument);
            }
            std::unreachable();
        });
    }

    void GameDiagnostics::admitSdk(RenderLane *const lane) {
        if (not m_sdk_work) {
            return;
        }

        auto ticket = lane ? lane->tryBeginOperation(m_sdk_work)
                           : Expected<RenderLaneOperationTicket>{
                                 std::unexpected{std::make_error_code(std::errc::not_connected)}};
        if (ticket) {
            m_sdk_ticket = std::move(*ticket);
        } else if (ticket.error() != std::errc::device_or_resource_busy) {
            m_sdk_work.reset();
            m_sdk_result.m_error = ticket.error();
        }
    }

    Expected<std::optional<GameDiagnostics::SdkResult>> GameDiagnostics::advanceSdk(RenderLane *const lane) {
        if (not sdkPending()) {
            return std::nullopt;
        }

        if (m_sdk_ticket) {
            const auto completion = lane->takeOperation(*m_sdk_ticket);
            if (not completion) {
                return std::unexpected{completion.error()};
            }
            if (not *completion) {
                return std::nullopt;
            }

            m_sdk_ticket.reset();
            const auto &done = **completion;
            m_sdk_result.m_error = done.m_operation_error;
            if (not m_sdk_result.m_error) {
                m_sdk_result.m_error = done.m_ran ? done.m_transport_error
                                                  : std::make_error_code(std::errc::operation_canceled);
            }
        } else {
            admitSdk(lane);
            if (m_sdk_work or m_sdk_ticket) {
                return std::nullopt;
            }
        }

        return std::exchange(m_sdk_result, {});
    }

    std::error_code GameDiagnostics::settleSdk(RenderLane *const lane) {
        m_sdk_work.reset();
        if (not m_sdk_ticket) {
            return std::exchange(m_sdk_result, {}).m_error;
        }

        // Even a completed operation occupies the only lane slot until collected.
        if (not lane) {
            return std::make_error_code(std::errc::not_connected);
        }
        const auto cancelled = lane->cancelOperation(*m_sdk_ticket);
        if (not cancelled) {
            return cancelled.error();
        }

        const auto done = lane->waitOperation(*m_sdk_ticket);
        if (not done) {
            return done.error();
        }

        m_sdk_ticket.reset();
        m_sdk_result = {};
        if (*cancelled == ERenderLaneCancelDisposition::cancelled_before_run) {
            return done->m_transport_error;
        }
        return done->m_operation_error ? done->m_operation_error : done->m_transport_error;
    }
}
