module;

#include "pP/Macros.h"
#include "colony/Colony.Elements.h"

module game.application;

import engine.app;
import engine.core;
import engine.asset;
import engine.image;
import engine.math;
import engine.matter;
import engine.mesh;
import engine.rhi;
import engine.shader;
import engine.sim;
import std;

import game.colony.buildings;
import game.colony.checkpoint;
import game.colony.driver;
import game.colony.matter;
import game.colony.content;
import game.colony.metric;
import game.colony.tools;
import game.colony.content.authoring;
import game.colony.worldgen_panel;
import game.colony.worldgen_preview;
import game.colony.worldgen;

import game.colony.sim_packet;
import game.colony.translator;
import game.colony.panel;
import game.colony.asset_browser_panel;
import game.colony.pathfinding;
import game.colony.smoke;
import game.config;
import game.display;
import game.display_exercise;
import game.profile_capture;
import game.ui;
import game.ui.model;
import game.colony.agents;

namespace demo {
    using namespace pP;
    PPR_DEFINE_LOG_CATEGORY(Demo, info, none)

    // ------------------------------------------------------------------
    // headless worldgen validation
    // ------------------------------------------------------------------

    // ------------------------------------------------------------------
    // diagnostic matter snapshot
    // ------------------------------------------------------------------

    // Test-only companion to the final-frame capture. The live rows are the
    // only evidence that can reproduce a solver-side defect at the same state
    // the renderer presented, so keep the format deliberately trivial.
    struct LiveMatterHeader {
        std::array<char, 8u> m_magic{{'P', 'P', 'R', 'M', 'A', 'T', 'T', 'R'}};
        u32 m_version{2u};
        u32 m_gpu_count{};
        u32 m_record_count{};
        u32 m_gpu_row_size{};
        u32 m_record_row_size{};
        u32 m_world_edge{};
        double m_cell_metres{};
    };

    [[nodiscard]] std::error_code writeLiveMatterSnapshot(
        const std::filesystem::path &path, const colony::MatterState &state) {
        std::ofstream stream{path, std::ios::binary | std::ios::trunc};
        if (not stream)
            return std::make_error_code(std::errc::no_such_file_or_directory);

        // The GPU row mirror can be empty between readbacks; the physical
        // records are the retained solver inventory and are always available.
        const LiveMatterHeader header{
            .m_gpu_count = static_cast<u32>(state.m_particles.size()),
            .m_record_count = static_cast<u32>(state.m_records.size()),
            .m_gpu_row_size = static_cast<u32>(sizeof(matter::GpuParticle)),
            .m_record_row_size = static_cast<u32>(sizeof(sim::MatterParticle)),
            .m_world_edge = state.m_world_edge,
            .m_cell_metres = state.m_cell_metres};
        stream.write(reinterpret_cast<const char *>(&header), sizeof(header));
        stream.write(
            reinterpret_cast<const char *>(state.m_particles.data()),
            static_cast<std::streamsize>(state.m_particles.size() * sizeof(matter::GpuParticle)));
        stream.write(
            reinterpret_cast<const char *>(state.m_records.data()),
            static_cast<std::streamsize>(state.m_records.size() * sizeof(sim::MatterParticle)));
        if (not stream)
            return std::make_error_code(std::errc::io_error);
        return {};
    }

    int reportWorldgenFailure(
        const std::string_view operation, const std::error_code error, const config::Diagnostics &diagnostics) {
        std::cerr << "[worldgen] " << operation << error.message() << '\n';
        for (const auto &entry: diagnostics.entries()) {
            std::cerr << std::string_view{entry.m_location}.substr(0u, 1024u) << ": "
                      << std::string_view{entry.m_property}.substr(0u, 256u) << ": "
                      << std::string_view{entry.m_message}.substr(0u, 1024u) << '\n';
        }

        if (diagnostics.omittedCount() != 0u) {
            std::cerr << "[worldgen] " << diagnostics.omittedCount() << " further diagnostics omitted\n";
        }

        return 1;
    }

    [[nodiscard]] Expected<std::shared_ptr<const colony::ContentPresentation>> prepareWorldgenPresentation(
        const std::shared_ptr<const colony::ContentCatalog> &catalog, const asset::RequestGeneration generation,
        config::Diagnostics &diagnostics) {
        auto request = colony::ContentPresentationRequest::start(
            catalog, generation, context::background(), diagnostics);
        PPR_RETURN_UNEXPECTED_ON_FAIL(Demo, request);

        auto presentation = request->finish(diagnostics);
        PPR_RETURN_UNEXPECTED_ON_FAIL(Demo, presentation);
        return presentation;
    }

    int runWorldgenValidation(const game::GameSettings &settings) {
        pP::config::Diagnostics content_diagnostics{64u};
        auto catalog = [&]() -> Expected<colony::ContentDraftValidation> {
            auto roots = game::loadWorldgenRoots(settings, content_diagnostics);
            PPR_RETURN_UNEXPECTED_ON_FAIL(Demo, roots);
            auto source = colony::loadContentSourceSet(*roots, content_diagnostics);
            PPR_RETURN_UNEXPECTED_ON_FAIL(Demo, source);

            return colony::validateContentDraft(
                *source, colony::worldCompileParameters(settings.m_map_size), content_diagnostics, nullptr,
                settings.m_worldgen_profile);
        }();
        if (not catalog) {
            return reportWorldgenFailure({}, catalog.error(), content_diagnostics);
        }

        const auto selected = catalog->m_selected;
        const auto profile = selected->worlds().front().m_key;
        const asset::RequestGeneration generation{1u};

        if (settings.m_command == game::EGameCommand::validate_worldgen and not settings.m_worldgen_output) {
            const auto plan = colony::compileWorldPlan(*selected, profile, settings.m_worldgen_seed);
            if (not plan) {
                std::cerr << "[worldgen] Compilation failed: " << plan.error().message() << '\n';
                return 1;
            }

            const auto presentation = prepareWorldgenPresentation(selected, generation, content_diagnostics);
            if (not presentation) {
                return reportWorldgenFailure("Image preparation failed: ", presentation.error(), content_diagnostics);
            }

            std::println(
                "Worldgen definitions validated across {} packs; selected World {} numeric fingerprint {:016x}; prepared {} textures",
                catalog->m_definitions->packs().packs().size(), profile, *selected->contentFingerprint(),
                (*presentation)->textures().size());
            return 0;
        }

        auto &chunks = parallel::backgroundPool();
        auto prepared = colony::prepareWorld(
            selected, profile, settings.m_worldgen_seed, ITimerClock::steady(), {.m_scheduler = &chunks});
        if (not prepared) {
            std::cerr << "[worldgen] Generation failed: " << prepared.error().message() << '\n';
            return 1;
        }
        const auto &content = prepared->catalog();
        const auto &world = prepared->generated();
        std::println(
            "Worldgen pack {} validated: {} materials, {} biomes, {} features, {} selected World, {} texture definitions; numeric fingerprint {:016x}",
            content.packId(), content.materials().size(), content.biomes().size(), content.features().size(),
            content.worlds().size(), content.textureDefinitions().size(), prepared->descriptor().m_content_fingerprint);
        std::println(
            "Seed {:016x}; terrain {:016x}; output {:016x}; {} sites, {} features, {} matter regions, {} spans; grid payload {} bytes",
            settings.m_worldgen_seed, world.m_report.m_terrain_checksum, world.m_report.m_output_checksum,
            world.m_layout.sites().size(), world.m_geometry.m_instances.size(), world.m_matter.m_regions.size(),
            world.m_matter.m_span_count, world.m_report.m_grid_payload_bytes);
        for (u32 phase = 0u; phase < world.m_report.m_phase_times.size(); ++phase) {
            std::println("Phase {}: {:.6f} seconds", phase + 1u, time::seconds(world.m_report.m_phase_times[phase]));
        }
        if (settings.m_worldgen_output) {
            const auto error = colony::exportWorldDiagnostics(
                content, world, prepared->descriptor(), *settings.m_worldgen_output);
            if (error) {
                std::cerr << "[worldgen] Diagnostic export failed: " << error.message() << '\n';
                return 1;
            }
            std::println("Flat world diagnostics exported to {}", *settings.m_worldgen_output);
        }
        if (settings.m_worldgen_gpu_output) {
            auto presentation = prepareWorldgenPresentation(prepared->catalogOwner(), generation, content_diagnostics);
            if (not presentation) {
                return reportWorldgenFailure("Image preparation failed: ", presentation.error(), content_diagnostics);
            }

            if (const auto error = prepared->attachPresentation(std::move(*presentation), generation)) {
                std::cerr << "[worldgen] Presentation identity mismatch: " << error.message() << '\n';
                return 1;
            }

            const auto &descriptor = prepared->descriptor();
            const auto start = world.m_start;
            const auto identity = std::format(
                "profile={} seed={:016x} numeric_fingerprint={:016x} presentation_fingerprint={:016x}\n",
                descriptor.m_profile, descriptor.m_seed, descriptor.m_content_fingerprint,
                prepared->presentation()->fingerprint());
            auto driver = std::make_unique<colony::ColonyDriver>();
            const auto init_error = driver->initPrepared(
                {.m_seed = descriptor.m_seed,
                    .m_agent_count = 1u,
                    .m_world_generation = 1u,
                    .m_world_edge = descriptor.m_world_edge},
                std::move(*prepared));
            if (init_error) {
                // Preserve initialization failure while attempting partial driver cleanup.
                PPR_LOG_WARNING_ON_FAIL(Demo, driver->shutdown());
                std::cerr << "[worldgen] Capture session failed: " << init_error.message() << '\n';
                return 1;
            }
            const auto error = colony::captureWorldGpuCloseups(
                std::move(driver), start.m_spawn_x_m, start.m_floor_y_m, identity, *settings.m_worldgen_gpu_output);
            if (error) {
                std::cerr << "[worldgen] GPU capture failed: " << error.message() << '\n';
                return 1;
            }
            std::println("GPU closeups exported to {}", *settings.m_worldgen_gpu_output);
        }
        return 0;
    }

    // ------------------------------------------------------------------
    // published profiling scopes
    // ------------------------------------------------------------------

    inline constexpr std::string_view kMainLaneId{"main"};
    inline constexpr std::string_view kRenderLaneId{"render"};
    inline constexpr std::string_view kGpuLaneId{"gpu"};

    inline constexpr std::size_t kMainTickPhaseCount{4u};
    inline constexpr std::array<const char *, kMainTickPhaseCount> kMainTickPhaseNames{
        "UI observation", "Selection/input", "Sim/admit", "Panel"};

    /// Fixed-capacity writer for the scopes one producer knows about this
    /// frame. The panel copies every string during the publish call, so
    /// labels may borrow stack storage owned by the caller.
    struct ProfileScopeBatch {
        std::array<ui::ProfileLane, 8u> m_lanes{};
        std::array<ui::ProfileScopeSample, 48u> m_scopes{};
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

        [[nodiscard]] ui::ProfileFrame frame() const noexcept {
            return {
                .m_lanes = std::span{m_lanes}.first(m_lane_count),
                .m_scopes = std::span{m_scopes}.first(m_scope_count)};
        }
    };

    // ------------------------------------------------------------------
    // interactive editor
    // ------------------------------------------------------------------

    class TurboLarbin final : public ApplicationEditor {
        // ------------------------------------------------------------------
        // interactive world-generation observations
        // ------------------------------------------------------------------

        struct WorldgenPhaseObservation {
            u64 m_updates{}, m_presentations{};
            TimeSpan m_max_update_gap{}, m_max_update_work{}, m_max_presentation_gap{};
            TimeSpan m_gap_previous_update_work{};
            u32 m_gap_previous_phase{};
            std::optional<RenderExecutionSample> m_gap_last_execution{};
            TimeSpan m_max_lane_execution{}, m_max_queue_delay{};
            u64 m_executions{};
            FrameAdmissionInterval m_gap_admission{};
            std::optional<RenderCpuObservations> m_max_cpu_frame{};
            TimePoint m_gap_start{}, m_gap_end{};
        };
        static constexpr u32 kLiveWorldObservation = static_cast<u32>(colony::EWorldJobStage::staging) + 1u;
        std::array<WorldgenPhaseObservation, kLiveWorldObservation + 1u> m_worldgen_observations{};
        const ITimerClock *m_observation_clock{};
        bool m_worldgen_report{};
        bool m_worldgen_acceptance{};
        bool m_acceptance_trace{};
        bool m_acceptance_trace_initialized{};
        bool m_acceptance_trace_activated{};
        bool m_acceptance_trace_started{};
        enum class AcceptancePhase : u8 {
            initial,
            stationary,
            pan,
            seam,
            biome,
            textured,
            reload_one,
            reload_two,
            settling,
            done
        };
        AcceptancePhase m_acceptance_phase{AcceptancePhase::initial};
        TimePoint m_acceptance_phase_start{};
        u64 m_acceptance_presentations{};
        u64 m_acceptance_phase_presentations{};
        u64 m_acceptance_initial_seed{};
        u32 m_acceptance_dig_before{};
        sim::GlobalCellPos m_acceptance_seam{};
        GridPassObservations m_acceptance_baseline{};
        u32 m_acceptance_peak_atlases{};
        u64 m_acceptance_peak_textures{};
        bool m_acceptance_warming{};
        bool m_acceptance_seam_presented{};
        /// A temporary, acceptance-only display scale. The user's requested
        /// PixelDisplaySettings is never mutated; the effective scale is used
        /// only while rendering the seam/preview transition.
        static constexpr u32 kTransitionPixelScale = 2u;
        bool m_transition_pixel_scale_override{};
        bool m_acceptance_p2_requested{};
        bool m_acceptance_p1_requested{};
        bool m_acceptance_p1_restored{};
        u32 m_acceptance_presented_pixel_scale{};
        u64 m_acceptance_presented_picture_serial{};
        u64 m_acceptance_scale_witness_serial{};
        u64 m_acceptance_initial_texture_entries{};
        u64 m_acceptance_initial_texture_slots{};
        float m_acceptance_plane_height{};
        float2 m_acceptance_center{zero_v};
        TimePoint m_observation_start{};
        std::optional<TimePoint> m_last_update_observed{}, m_last_presentation_observed{};
        u32 m_last_update_phase{};
        u32 m_map_size{1024u}, m_requested_map_size{1024u};
        TimeSpan m_last_update_work{};
        std::optional<TimePoint> m_first_loading_observed{}, m_first_world_observed{};
        TimeSpan m_max_control_work{};
        TimeSpan m_max_control_gap{};
        TimeSpan m_max_render_work{};
        std::optional<TimePoint> m_last_control_observed{};
        u64 m_control_polls{}, m_world_commands_observed{}, m_peak_background_outstanding{};

        [[nodiscard]] u32 observationPhase_() const noexcept {
            return m_world_modal ? static_cast<u32>(m_world_view.m_stage) : kLiveWorldObservation;
        }

        void observeUpdateStart_(const TimePoint now, const u32 phase) noexcept {
            if (not m_worldgen_report) {
                return;
            }
            auto &sample = m_worldgen_observations[phase];
            ++sample.m_updates;
            if (m_last_update_observed) {
                const auto gap = now - *m_last_update_observed;
                if (gap > sample.m_max_update_gap) {
                    sample.m_max_update_gap = gap;
                    sample.m_gap_previous_phase = m_last_update_phase;
                    sample.m_gap_previous_update_work = m_last_update_work;
                    sample.m_gap_last_execution = m_last_execution;
                    sample.m_gap_admission = frameAdmissionObservations().m_last_interval;
                    sample.m_gap_start = *m_last_update_observed;
                    sample.m_gap_end = now;
                }
            }
            m_last_update_observed = now;
            m_last_update_phase = phase;
            m_peak_background_outstanding = std::max(
                m_peak_background_outstanding, static_cast<u64>(parallel::backgroundPool().getNumOutstandingTasks()));
        }

        void reportWorldgenObservations_() {
            if (not m_worldgen_report) {
                return;
            }
            std::println(
                "[worldgen-observation] profile={} last_requested_seed={:016x} cell_size_bytes={} control_polls={} max_control_ms={:.6f} candidate_commands={} peak_background_outstanding={}",
                m_worldgen_profile, m_requested_seed, sizeof(sim::Cell), m_control_polls,
                time::seconds(m_max_control_work) * 1000.0, m_world_commands_observed, m_peak_background_outstanding);
            if (m_first_loading_observed) {
                std::println(
                    "[worldgen-observation] startup_to_loading_ack_ms={:.6f}",
                    time::seconds(*m_first_loading_observed - m_observation_start) * 1000.0);
            }
            const auto &admission = frameAdmissionObservations();
            const auto diagnostics = renderDiagnostics();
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

            std::println(
                "[worldgen-observation] max_render_build_ms={:.6f}", time::seconds(m_max_render_work) * 1000.0);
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
                "queued", "layout", "terrain", "caves", "initial_matter", "validation", "physics", "publishing",
                "retiring", "capturing", "staging", "live"};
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
                    names[phase], sample.m_updates, sample.m_presentations,
                    time::seconds(sample.m_max_update_gap) * 1000.0, time::seconds(sample.m_max_update_work) * 1000.0,
                    time::seconds(sample.m_max_presentation_gap) * 1000.0);
                if (sample.m_max_update_gap > TimeSpan{}) {
                    std::println(
                        "[worldgen-gap-context] phase={} previous_phase={} previous_update_work_ms={:.6f} last_execution_frame={} last_execution_ms={:.6f}",
                        names[phase], names[sample.m_gap_previous_phase],
                        time::seconds(sample.m_gap_previous_update_work) * 1000.0,
                        sample.m_gap_last_execution.value_or(RenderExecutionSample{}).m_frame_id,
                        time::seconds(sample.m_gap_last_execution.value_or(RenderExecutionSample{}).m_execution) *
                            1000.0);
                    const auto &interval = sample.m_gap_admission;
                    std::println(
                        "[worldgen-gap-admission] phase={} skipped={} suspended_skips={} credit_skips={} other_skips={} sampled_peak_outstanding={} admission_ms={:.6f} busy_wait_ms={:.6f} busy_service_ms={:.6f}",
                        names[phase], interval.m_skipped, interval.m_suspended_skips, interval.m_credit_skips,
                        interval.m_other_skips, interval.m_sampled_peak_outstanding,
                        time::seconds(interval.m_admission) * 1000.0, time::seconds(interval.m_busy_wait) * 1000.0,
                        time::seconds(interval.m_busy_service) * 1000.0);
                }
                std::println(
                    "[worldgen-lane-cpu] phase={} executions={} max_queue_ms={:.6f} max_execute_ms={:.6f}",
                    names[phase], sample.m_executions, time::seconds(sample.m_max_queue_delay) * 1000.0,
                    time::seconds(sample.m_max_lane_execution) * 1000.0);
            }
            std::println(
                "[worldgen-observation] Observations aggregate all jobs in this application run; startup milestones describe the first world. Presentation times are CPU acknowledgment observations, not GPU timestamps or native input latency; background outstanding includes running work, not queue depth.");
            std::println(
                "[worldgen-frame-cpu] Phase is observed at completion delivery. Each phase maximum CPU frame and maximum update gap are selected independently; endpoints permit overlap checks. Surface time includes grid preparation and draw callbacks, so nested durations must not be added to surface time. All durations are CPU wall time, including blocking/descheduling, rather than GPU timestamps.");
            std::println(
                "[worldgen-gap-context] Gaps span successive update starts and can cross phases. The last execution describes the latest result delivered at the gap endpoint; queue delay and lane execution are recorded separately.");
        }

        std::unique_ptr<colony::ColonyDriver> m_driver{};
        std::unique_ptr<colony::ColonyDriver> m_retiring_driver{};
        colony::MatterRuntime m_matter_runtime{};
        std::optional<colony::MatterRequest> m_runtime_request{};
        Array<game::SessionDelivery> m_retained_deliveries{};
        Array<game::SessionDelivery> m_frame_acknowledgments{};
        std::size_t m_delivery_cursor{};
        game::SessionWorldTransition m_world_transition{};
        game::SessionWorldFacts m_workshop_game_facts{};
        std::optional<GridParticleGpuView> m_workshop_game_particles{};
        std::optional<TimePoint> m_simulation_deadline{};
        std::optional<TimePoint> m_simulation_anchor{};

        struct PresentationCaptureWindow {
            WorldBoundary m_boundary{};
            TimePoint m_deadline{};
            std::optional<u64> m_frame{};
        };

        std::optional<PresentationCaptureWindow> m_presentation_capture{};
        TimePoint m_next_capture_opportunity{};
        std::optional<TimePoint> m_last_client_update{};
        std::optional<TimePoint> m_rate_start{};
        u64 m_rate_world{}, m_rate_tick{};
        double m_observed_tick_hz{};

        game::SessionService m_session_service{};
        std::unique_ptr<colony::WorldJob> m_world_job{};
        std::shared_ptr<colony::WorldCheckpointSlot> m_checkpoint_slot{};
        u64 m_checkpoint_job_id{};
        std::unique_ptr<colony::WorldgenWorkshop> m_workshop{};
        colony::WorldgenPanelState m_workshop_ui{};
        game::ui::ChromeBounds m_ui_chrome{};
        std::array<colony::ColonyToolChrome, 2u> m_terrain_chrome{};
        std::shared_ptr<const colony::AuthoredGameSource> m_authored_game_source{}, m_pending_authored_game_source{};
        colony::ContentSourceEpochToken m_workshop_load_prior_epoch{};
        enum class WorkshopGamePhase : u8 {
            none,
            draining_preview,
            generating
        };
        WorkshopGamePhase m_workshop_game_phase{};
        bool m_workshop_edit_terrain{};
        std::filesystem::path m_workshop_root{};
        std::filesystem::path m_workshop_pending_load_root{};
        std::unique_ptr<GridStagedFrame> m_workshop_restore{}, m_workshop_stage{}, m_workshop_queued{};
        std::shared_ptr<const colony::WorldgenPreviewResult> m_workshop_staged_preview{}, m_workshop_queued_preview{},
            m_workshop_displayed_preview{};
        std::filesystem::path m_workshop_staged_root{}, m_workshop_queued_root{}, m_workshop_displayed_root{};
        enum class WorkshopTransition : u8 {
            none,
            open,
            exit
        };
        WorkshopTransition m_workshop_transition{};
        std::filesystem::path m_workshop_transition_root{};
        Array<std::filesystem::path> m_workshop_transition_roots{};
        u64 m_workshop_transition_revision{};
        bool m_workshop_transition_saving{};
        bool m_workshop_exit_authorized{};
        bool m_workshop_startup{}, m_workshop_pending{}, m_workshop_open{}, m_workshop_capturing{},
            m_workshop_closing{}, m_workshop_restoring{};
        bool m_workshop_pause{}, m_workshop_focused{}, m_workshop_displayed{}, m_workshop_load_pending{};
        EGridDiagnosticMode m_workshop_displayed_mode{EGridDiagnosticMode::textured};
        std::optional<float2> m_workshop_game_follow{};
        float2 m_workshop_game_centre{zero_v};
        float m_workshop_game_plane_height{};
        u64 m_workshop_epoch{1ull << 63u};
        std::string m_workshop_error{};
        std::string m_workshop_loaded_root_text{};
        config::Diagnostics m_workshop_edit_diagnostics{32u};
        u64 m_workshop_edit_diagnostics_revision{};
        std::filesystem::path m_workshop_edit_diagnostics_root{};
        mutable std::atomic<bool> m_close_requested{};
        std::atomic<bool> m_defer_close{};
        bool m_loading_presented{};
        bool m_world_modal{true};
        bool m_world_published{};
        bool m_world_frame_presented{};
        bool m_initial_presentation{};
        colony::InitialPresentation m_initial_graphics{};
        bool m_pause_before_job{};
        colony::WorldJobView m_world_view{};
        u64 m_consumed_terminal_job{};
        u64 m_requested_seed{42u};
        Array<std::filesystem::path> m_worldgen_roots{};
        std::string m_worldgen_profile{"frontier"};
        std::shared_ptr<const GridWorldCommand> m_world_command{};
        std::optional<GridWorldResult> m_world_result{};

        u64 m_world_sequence{};
        u64 m_candidate_generation{};
        u64 m_candidate_fingerprint{};

        std::size_t m_candidate_next_chunk{};
        bool m_world_command_waiting{};
        bool m_candidate_begun{};
        bool m_candidate_ready{};
        bool m_candidate_activated{};
        bool m_candidate_cancel_needed{};
        bool m_world_cancel_requested{};
        TriangleBagHandle m_quad_bag{};
        MaterialHandle m_agent_material{};
        MaterialHandle m_path_material{};
        // Action slots: colony key rows first (one per shortcut in the
        // binding table below), then both tool buttons and the tool cursor. The tool
        // slots derive from the colony count, so adding a binding row
        // never collides with them.
        static constexpr std::size_t kColonyKeyActions = 16u;
        static constexpr std::size_t kToolActions = 3u;
        static constexpr std::size_t kActionCount = kColonyKeyActions + kToolActions;
        static constexpr std::size_t kToolPressAction = kColonyKeyActions;
        static constexpr std::size_t kToolCursorAction = kColonyKeyActions + 1u;
        static constexpr std::size_t kToolSecondaryAction = kColonyKeyActions + 2u;

        /// One row of the colony binding table: the intent every source
        /// dispatches, the physical key, the input-action name, and the
        /// player-facing key label + tip. The same row builds the key action
        /// AND the shortcut row the panel shows (button tooltips, the colony
        /// hint line, the Help window), so visible shortcut text can never
        /// drift from what is actually bound - there is no second key map.
        struct Binding final {
            colony::EColonyIntent m_kind;
            u32 m_arg;
            InputKey m_key;
            string_literal m_description;
            const char *m_label;
            const char *m_tip;
        };

        std::array<std::unique_ptr<InputAction>, kActionCount> m_actions{};
        std::unique_ptr<InputMapping> m_colony_mapping{};
        std::unique_ptr<InputMapping> m_tool_mapping{};
        std::unique_ptr<InputMapping> m_control_mapping{};
        std::array<std::unique_ptr<InputAction>, 4u> m_control_actions{};
        std::array<bool, 4u> m_control_held{};
        bool m_control_enabled{false};
        bool m_window_focused{true};
        std::array<colony::ColonyShortcut, kColonyKeyActions> m_shortcut_rows{};
        std::error_code m_input_error{};
        bool m_driver_ready{false};
        bool m_resume_matter{};
        bool m_workshop_finish_pending{};
        bool m_owned_device_settled{};
        bool m_debug_draw_ready{false};
        // Bounded-run fixture: `--auto-exit S` (alias `--exit-after S`) exits
        // gracefully after S wall-clock seconds from the first update();
        // the start stamps lazily to avoid pre-initialize issues.
        std::optional<TimeDuration> m_auto_exit_seconds{};
        // One-shot final-frame capture (`--capture-frame`). The path being set
        // enables surface readback at startup; the first graceful exit request
        // arms exactly one capture, then the completed frame writes it and
        // finally requests the real exit.
        std::optional<std::filesystem::path> m_capture_frame_path{};
        u64 m_capture_frame_sequence{};
        bool m_capture_frame_armed{};
        bool m_capture_exit_pending{};
        std::atomic<bool> m_capture_frame_complete{};
        mutable std::atomic<bool> m_capture_deferred{};

        struct PendingScreenshot {
            std::filesystem::path m_destination{};
            std::string m_reproduction{};
            std::optional<u64> m_frame{};
            std::chrono::sys_seconds m_utc{};
            u64 m_sequence{};
        };

        std::optional<PendingScreenshot> m_screenshot{};
        std::string m_saved_screenshot_path{};
        bool m_screenshot_failed{};
        // Borrowed from the editor; released before editor shutdown.
        safe_ptr<PanCameraController> m_pan_controller{};
        // Tool gesture ownership (interaction contract items 2+5). Press
        // snapshots ownership (world vs UI/camera) with the active tool and
        // client position; only a world-origin press acquires ownership.
        // Release completes the owned gesture exactly once. Terrain sends
        // ordered begin/move/release or cancel records to the main owner.
        enum class EToolGestureOwner : u8 {
            none = 0,
            world,
        };

        struct ToolGesture {
            std::optional<colony::TerrainStrokeCommand> m_terrain{};
            std::optional<sim::GlobalCellPos> m_footprint_anchor{};
            u64 m_world_generation{};
            float2 m_cursor_client{zero_v};
            EMouseButton m_button{EMouseButton::left};
            EToolGestureOwner m_owner{EToolGestureOwner::none};
            bool m_held{false};
            bool m_terrain_continuous{};
        };

        ToolGesture m_tool{};
        u64 m_next_terrain_stroke{}, m_refused_terrain_stroke{}, m_observed_terrain_refusals{};

        /// Slice 5 footprint preview: logic fills it while a build_wall,
        /// build_lamp or demolish press is held (anchor to current, inclusive,
        /// normalized to min/max, clamped per-axis); the designer lane draws
        /// it. The existing hover outline stays dig-only. Every rect tool uses
        /// the same raw-cell rectangle; nothing snaps to construction tiles.
        /// `m_reason` is "" while the rect is committable, otherwise it names
        /// why release will not commit ("press outside the world", "drag
        /// outside the world").
        struct BuildPreview {
            bool m_active{false};
            sim::GlobalCellPos m_anchor{};
            sim::GlobalCellPos m_min{};
            sim::GlobalCellPos m_max{};
            bool m_clamped{false};
            const char *m_reason{""};
            // Per-axis clamp flags beside m_clamped (trailing fields only,
            // so the aggregate order above is untouched): m_clamped stays
            // the OR of the two for existing readers.
            bool m_clamped_x{false};
            bool m_clamped_y{false};
        };

        BuildPreview m_build_preview{};
        bool m_show_highlight{true};
        IWindowService::WindowFocusedCallback::Handle m_focus_handle{};
        IWindowService::WindowIconifiedCallback::Handle m_iconified_handle{};
        // Lifetime rule: the broadcast stores a non-owning function_ref
        // view, so this member owns the callable and the handle is reset
        // in shutdown() before member destruction.
        std23::move_only_function<std::error_code(const Window &, bool)> m_on_window_focused{};
        std23::move_only_function<std::error_code(const Window &, bool)> m_on_window_iconified{};

        // Slice 3 UI session state: one owned block the panel reads and the
        // intent dispatch writes, the pointer hover shared by the preview
        // outline/status line/Inspector, cumulative inter-frame timing for
        // the Performance section, and the client extent last pushed to the
        // camera controller (Slice 2 resize-deviation fix).
        colony::ColonyUiState m_ui_state{};
        colony::ColonyPresentation m_ui_presentation{};
        Array<colony::AgentSummary> m_panel_agents{};
        u64 m_panel_agent_world{}, m_panel_agent_revision{};
        std::shared_ptr<const colony::ContentCatalog> m_panel_catalog{};
        std::string m_panel_profile{};

        struct PanelWorldSnapshot {
            u64 m_generation{}, m_tick{};
            double m_sim_ms{};
            colony::PathCounts m_paths{};
            u32 m_edge{}, m_visible{}, m_total_chunks{}, m_dirty_chunks{}, m_errands{}, m_dug{};
            u32 m_cells_per_metre{1u};
        };
        PanelWorldSnapshot m_panel_world{};
        Array<game::ui::FeedbackRect> m_ui_feedback{};
        Array<colony::ToolMaterialChoice> m_ui_tool_materials{}, m_ui_terrain_materials{};
        colony::ColonyHover m_hover{};
        // Phase 5 display session, all game-owned. The startup baseline is
        // the "Back to startup" reset target (captured once from the
        // resolved invocation with values and provenance; runtime edits
        // never touch it). The monitor cache refreshes about once a second
        // while the Display window stands; the acknowledgement watch and
        // trial countdown live in m_ui_state.m_display and are polled once
        // a frame.
        config::Resolved<DisplaySettings> m_display_baseline{};
        Array<colony::ColonyMonitorView> m_display_monitors{};
        std::string m_display_fullscreen_monitor{};
        bool m_display_fullscreen{false};
        float m_display_monitor_age{3600.0f};
        // Owned handle-free capability and geometry views for the Display
        // window's switching controls and observed-geometry telemetry.
        // Refreshed with the monitor cache above; a failed query keeps the
        // flags clear so the panel reads "unavailable", never stale data.
        DisplayCapabilities m_display_capabilities{};
        bool m_display_has_capabilities{false};
        std::error_code m_display_capabilities_error{};
        WindowDisplayGeometry m_display_geometry{};
        bool m_display_has_geometry{false};
        // Isolated picture-settings location selected at the executable
        // boundary. The exercise writes its own overlay here; ordinary runs
        // keep the executable-adjacent file. Empty falls back to resolution.
        std::filesystem::path m_display_overlay_path{};

        // ------------------------------------------------------------------
        // permanent display exercise
        // ------------------------------------------------------------------
        static constexpr u32 kTerrainIntentWaitFrames{16u};
        static constexpr u32 kTerrainSelectionWaitFrames{16u};
        static constexpr u32 kTerrainWorldSettleFrames{16u};
        static constexpr u32 kTerrainAdmissionWaitFrames{16u};

        enum class ETerrainToolbarStep : u8 {
            rail,
            delete_tool,
            workspace,
            edit_terrain,
            presented,
            complete,
            failed,
        };

        enum class EExercisePointerStep : u8 {
            move,
            down,
            up,
            settle,
            acknowledge,
        };

        struct TerrainToolbarProbe {
            std::string m_evidence{};
            GridWorldIdentity m_world{};
            std::optional<WorldBoundary> m_boundary{};
            u64 m_c_frame{}, m_b_serial{};
            u64 m_intent_before{}, m_intent_seen_serial{};
            FenceCompletionValue m_c_fence{}, m_b_fence{};
            u32 m_rail_id{}, m_item_id{}, m_ui_frame{}, m_hover_retries{}, m_active_waits{};
            u32 m_release_ui{}, m_release_seen_ui{}, m_settle_waits{}, m_expected_arg{};
            u32 m_intent_seen_ui{}, m_selection_waits{};
            std::array<u32, 3u> m_tool_ids{};
            ETerrainToolbarStep m_step{};
            EExercisePointerStep m_pointer{};
            bool m_disabled_observed{};
        };

        std::optional<game::DisplayExercise> m_display_exercise{};
        std::optional<TerrainToolbarProbe> m_exercise_terrain_toolbar{};

        enum class ETerrainSurfaceAction : u8 {
            click,
            number,
            paint,
            erode,
            heat,
            chrome,
        };

        struct TerrainSurfaceAction {
            std::string m_item{}, m_text{};
            colony::TerrainBrushPoint m_from{}, m_to{};
            double m_radius{}, m_kelvin{};
            u16 m_material{};
            ETerrainSurfaceAction m_kind{};
            EExerciseMouseButton m_button{EExerciseMouseButton::left};
            bool m_spawn_debris{true};
        };

        enum class EExerciseWorldPress : u8 {
            clear_before_move,
            clear_before_press,
            synchronize_cursor,
            await_admission,
            clear_for_retry,
            admitted,
        };

        struct TerrainWorldPress {
            u64 m_stroke{}, m_pick_before{};
            u32 m_waits{}, m_attempts{}, m_clear_frames{}, m_move_ui{}, m_press_ui{}, m_release_ui{};
            EExerciseWorldPress m_phase{};
        };

        struct TerrainSurfaceProbe {
            std::vector<TerrainSurfaceAction> m_actions{};
            std::vector<sim::Cell> m_before{};
            std::string m_evidence{};
            TerrainWorldPress m_world_press{};
            colony::TerrainBrushPoint m_from{}, m_mid{}, m_to{};
            u64 m_stroke{}, m_slices{}, m_coverage{}, m_next_particle{}, m_settled_updates{}, m_particle_epoch{};
            u64 m_intent_before{}, m_intent_seen_serial{}, m_refused_before{};
            std::size_t m_action{}, m_history_begin{}, m_settled_records{}, m_small_count{};
            sim::GlobalCellPos m_origin{}, m_fixture_origin{};
            u32 m_ui_frame{}, m_phase{}, m_settled_frame{}, m_particle_count{};
            u32 m_item_id{}, m_hover_retries{}, m_active_waits{}, m_release_ui{}, m_release_seen_ui{}, m_settle_waits{};
            u32 m_expected_arg{}, m_intent_seen_ui{}, m_selection_waits{};
            bool m_complete{}, m_failed{}, m_fixture_unavailable{};
        };

        std::optional<TerrainSurfaceProbe> m_exercise_terrain_surface{};
        u64 m_exercise_driver_updates{};

        struct TerrainReplayProbe {
            TerrainSurfaceProbe m_input{};
            std::array<colony::TerrainBrushPoint, 4u> m_path{};
            u64 m_world{}, m_cancel_stroke{}, m_before_slices{}, m_hold_updates{}, m_tail{}, m_wave_end{};
            std::size_t m_logged_records{}, m_gap_begin{}, m_cancel_begin{};
            u32 m_stage{}, m_seam{}, m_hold_frame{}, m_gap_frame{}, m_pressure_samples{};
            u16 m_material{};
            bool m_horizontal{}, m_prepared{}, m_fixture_unavailable{};
        };

        std::optional<TerrainReplayProbe> m_exercise_terrain_replay{};

        struct TerrainPressPick {
            std::optional<colony::TerrainBrushPoint> m_point{};
            u64 m_serial{};
            float2 m_client{zero_v};
            u32 m_ui_frame{};
        };

        TerrainPressPick m_exercise_press_pick{};
        u64 m_exercise_intent_serial{}, m_exercise_edit_terrain_intents{};
        colony::ColonyIntent m_exercise_last_intent{};
        colony::UiExerciseFrame m_exercise_ui{};
        std::filesystem::path m_exercise_output{};
        u64 m_exercise_live_revision{1u};
        Array<std::pair<u64, u64>> m_exercise_frame_revisions{};
        u64 m_exercise_presented_frame{};
        u64 m_exercise_presented_generation{};
        u64 m_exercise_presented_live_revision{};
        GridWorldIdentity m_exercise_presented_world{};
        bool m_exercise_history_available{};
        bool m_exercise_history_established{};
        u64 m_exercise_history_reset_count{};
        ReconstructionHistoryStamp m_exercise_history_last_reset{};
        bool m_exercise_presented_inspection{};
        LightingInspectionSettings m_exercise_presented_inspection_settings{};
        u64 m_exercise_focus_losses{};
        u64 m_exercise_iconify_events{};
        bool m_exercise_iconified{};
        bool m_exercise_action_submitted{};
        std::error_code m_exercise_action_error{};
        std::string m_exercise_action_message{};
        bool m_exercise_capture_armed{};
        bool m_exercise_capture_complete{};
        u64 m_exercise_capture_sequence{};
        std::error_code m_exercise_capture_error{};
        std::string m_exercise_capture_path{};
        std::filesystem::path m_exercise_capture_target{};
        bool m_exercise_save_complete{};
        std::error_code m_exercise_save_error{};
        bool m_exercise_reload_complete{};
        std::error_code m_exercise_reload_error{};
        DisplaySettings m_exercise_reload_display{};
        game::WorldLightDisplaySettings m_exercise_reload_world_light{};
        game::PixelDisplaySettings m_exercise_reload_pixel{};
        game::PostDisplaySettings m_exercise_reload_post{};
        game::WorldLightDisplaySettings m_exercise_startup_world_light{};
        game::PixelDisplaySettings m_exercise_startup_pixel{};
        game::PostDisplaySettings m_exercise_startup_post{};
        Array<std::string> m_exercise_cli_assignments{};
        bool m_exercise_capabilities_valid{};
        DisplayCapabilities m_exercise_capabilities{};
        std::error_code m_exercise_capabilities_error{};
        // Cold-world lighting transport committed from the display draft when a
        // new world generation becomes active. The live world keeps the
        // transport it was created with; the panel is a next-world selector.
        bool m_exercise_identity_queried{};
        std::string m_exercise_backend{};
        std::string m_exercise_gpu{};
        std::string m_exercise_executable_path{};
        u64 m_exercise_executable_bytes{};

        // ------------------------------------------------------------------
        // bounded profiling capture
        // ------------------------------------------------------------------
        std::unique_ptr<game::ProfileCapture> m_profile_capture{};
        std::unique_ptr<game::IProfileCaptureSdk> m_profile_sdk{};
        std::filesystem::path m_profile_output{};
        std::optional<RenderLaneOperationTicket> m_profile_sdk_ticket{};
        std::optional<game::EProfileCaptureSdkOperation> m_profile_sdk_requested{};
        std::optional<game::EProfileCaptureSdkOperation> m_profile_sdk_inflight{};
        std::optional<game::EProfileCaptureSdkOperation> m_profile_sdk_completed_operation{};
        bool m_profile_backend_noted{};
        game::ProfileCaptureSdkStatus m_profile_sdk_status{};
        std::error_code m_profile_sdk_result{};
        u32 m_profile_accepted_frames{};
        u32 m_profile_ui_only_frames{};
        u32 m_profile_rejected_frames{};
        double m_profile_active_seconds{};
        double m_profile_last_active_seconds{};
        bool m_profile_active_baseline_seeded{};
        u64 m_profile_last_scene_frame{};
        u64 m_profile_last_screen_frame{};
        u64 m_profile_last_tick{};
        GridWorldIdentity m_profile_presented_world{};
        // Slice 4 selection: the stable agent key (NEVER a row index) plus
        // scratch naming the selection on the status line. The hovered key
        // is the marker under the pointer (same pick a click runs), and the
        // needs rows are the per-frame O2/rest read keyed by that same
        // stable key - the view borrows them for one frame only.
        std::optional<u64> m_selected_agent{};
        std::optional<u64> m_hovered_agent{};
        std::vector<colony::AgentNeedsRow> m_agent_needs_rows{};
        std::string m_status_scratch{};
        float m_frame_ms_last{0.0f};
        float m_frame_avg{0.0f};
        float m_frame_max{0.0f};
        u64 m_frame_count{0u};
        float m_main_ms_last{0.0f};

        std::optional<RenderExecutionSample> m_last_execution{};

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

        [[nodiscard]] float laneExecuteMs_() const noexcept {
            return m_last_execution ? std::chrono::duration<float, std::milli>(m_last_execution->m_execution).count()
                                    : 0.0f;
        }

        ui::PerformanceWidget m_performance_widget{};
        // Slice 6 work-queue counters (game-side; no driver change): cells
        // handed to requestDig since launch/regen. The driver's digTotal
        // resets on the same regen path (clearToolState), so issued minus
        // applied estimates pending; the driver FIFO sheds under overflow,
        // so the estimate is an upper bound. View state only.
        u64 m_dig_issued{0u};
        // P0 serial-explicit owned sim packet (same-thread build/consume;
        // engine.app must not link sim, so the sim-carrying packet lives
        // here). Single-use per frame; cleared after the overlay phase.
        colony::SimFramePacket m_sim_presentation_scratch{};
        Array<GridParticleBatch> m_live_seeds{};
        std::optional<WorldBoundary> m_live_seed_boundary{};
        colony::ParticlePresentationCache m_particle_presentation{};
        // A present failure or world regeneration invalidates the pass cache, so
        // the next frame's packet must carry every resident chunk's cells.
        bool m_present_full_refresh{false};
        // A pass cache drop requested on main rides the next staged
        // payload's m_reset_caches onto the lane; the returned settlement
        // re-arms this on any non-applied outcome. No side-array ack book:
        // the per-slot RenderFrameResult carries the ack manifest.
        bool m_grid_reset_pending{false};
        // Grid overlay flag (V, off by default), mirroring the H highlight
        // path: this member holds the state only, and submitDebugInstances_
        // draws the chunk-boundary bands while it stands.
        bool m_show_grid{false};
        /// Confirmed regeneration waiting for the next update() head (see
        /// the regenerate case in dispatchIntent_ for why it defers).
        std::optional<EGridDiagnosticMode> m_preview_pending{};
        bool m_preview_job{};
        bool m_inspection_capture_requested{};
        std::optional<u64> m_repro_ticks{};
        bool m_repro_capture_pending{};
        EGridDiagnosticMode m_committed_preview_mode{EGridDiagnosticMode::textured};
        float m_committed_temperature_min_k{200.0f};
        float m_committed_temperature_max_k{400.0f};
        bool m_capture_access{};
        u64 m_capture_generation{};
        u64 m_capture_slab_revision{};
        std::array<u64, sim::kChunkCount> m_capture_ack_revisions{};

        void beginAcceptancePhase_(const AcceptancePhase phase) {
            m_acceptance_phase = phase;
            m_acceptance_phase_start = m_observation_clock->now();
            m_acceptance_phase_presentations = m_acceptance_presentations;
            m_acceptance_baseline = renderDiagnostics().m_grid_observations.value_or(GridPassObservations{});
            std::println("[worldgen-acceptance] begin_phase={}", static_cast<u32>(phase));
        }

        [[nodiscard]] std::error_code reportAcceptancePhase_() {
            const auto snapshot = renderDiagnostics().m_grid_observations;
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, snapshot ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));
            const auto &now = *snapshot;
            std::println(
                "[worldgen-acceptance] phase={} elapsed_ms={:.6f} presented_acks={} draws={} dispatches={} atlas_bytes={} atlas_writes={} serializations={} deferrals={} growth_waits={} table_builds={} table_uploads={} retained_atlases={} texture_entries={} texture_slots={}",
                static_cast<u32>(m_acceptance_phase),
                time::seconds(m_observation_clock->now() - m_acceptance_phase_start) * 1000.0,
                m_acceptance_presentations - m_acceptance_phase_presentations,
                now.m_draw_commands - m_acceptance_baseline.m_draw_commands,
                now.m_dispatch_commands - m_acceptance_baseline.m_dispatch_commands,
                now.m_atlas_uploaded_bytes - m_acceptance_baseline.m_atlas_uploaded_bytes,
                now.m_atlas_writes - m_acceptance_baseline.m_atlas_writes,
                now.m_atlas_serializations - m_acceptance_baseline.m_atlas_serializations,
                now.m_atlas_deferrals - m_acceptance_baseline.m_atlas_deferrals,
                now.m_growth_waits - m_acceptance_baseline.m_growth_waits,
                now.m_table_builds - m_acceptance_baseline.m_table_builds,
                now.m_table_uploads - m_acceptance_baseline.m_table_uploads, now.m_retained_atlases,
                now.m_texture_entries, now.m_texture_slots);
            if (m_acceptance_phase == AcceptancePhase::stationary or m_acceptance_phase == AcceptancePhase::pan) {
                PPR_RETURN_ERROR_ON_FAIL(
                    Demo, now.m_atlas_uploaded_bytes == m_acceptance_baseline.m_atlas_uploaded_bytes and
                                  now.m_atlas_writes == m_acceptance_baseline.m_atlas_writes and
                                  now.m_atlas_serializations == m_acceptance_baseline.m_atlas_serializations and
                                  now.m_table_builds == m_acceptance_baseline.m_table_builds and
                                  now.m_table_uploads == m_acceptance_baseline.m_table_uploads and
                                  now.m_draw_commands > m_acceptance_baseline.m_draw_commands and
                                  now.m_dispatch_commands > m_acceptance_baseline.m_dispatch_commands
                              ? std::error_code{}
                              : std::make_error_code(std::errc::state_not_recoverable));
            }
            return {};
        }

        [[nodiscard]] std::error_code startAcceptanceSeam_() {
            const auto *const prepared = m_driver->preparedWorld();
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, prepared ? std::error_code{} : std::make_error_code(std::errc::not_connected));
            const auto begin = [&](const sim::GlobalCellPos target) -> std::error_code {
                PPR_LOG(Demo, info, "acceptance seam target", {{"x", target.m_x}, {"y", target.m_y}});
                m_acceptance_seam = target;
                m_acceptance_dig_before = m_driver->digTotal();
                m_driver->setPaused(true);
                m_pan_controller->focusOn(
                    float2{
                        static_cast<float>(target.m_x + 1u) / static_cast<float>(m_driver->cellsPerMetre()),
                        static_cast<float>(target.m_y) / static_cast<float>(m_driver->cellsPerMetre())});
                PPR_RETURN_ERROR_ON_FAIL(Demo, m_driver->requestDig(target, 2u, 1u));
                beginAcceptancePhase_(AcceptancePhase::seam);
                return {};
            };

            // The authored lab's specified barrier straddles x=128 at y=344.
            // Exercise that exact byte-scale seam rather than a generic floor cell.
            if (colony::isLightingLabWorld(prepared->catalog(), prepared->descriptor().m_profile)) {
                constexpr sim::GlobalCellPos lab_seam{127u, 344u};
                const auto a = m_driver->grid().getCell(lab_seam);
                const auto b = m_driver->grid().getCell({lab_seam.m_x + 1u, lab_seam.m_y});
                PPR_RETURN_ERROR_ON_FAIL(Demo, a ? std::error_code{} : a.error());
                PPR_RETURN_ERROR_ON_FAIL(Demo, b ? std::error_code{} : b.error());
                const auto *const ma = prepared->catalog().findMaterial(a->m_element);
                const auto *const mb = prepared->catalog().findMaterial(b->m_element);
                PPR_RETURN_ERROR_ON_FAIL(
                    Demo, ma and mb and ma->m_diggable.value_or(false) and mb->m_diggable.value_or(false)
                              ? std::error_code{}
                              : std::make_error_code(std::errc::state_not_recoverable));
                return begin(lab_seam);
            }

            const auto &start = prepared->generated().m_start;
            const auto start_x = static_cast<u32>(start.m_spawn_x_m * m_driver->cellsPerMetre());
            const auto floor_y = static_cast<u32>(start.m_floor_y_m * m_driver->cellsPerMetre());
            // Search a bounded neighborhood below the start for two diggable
            // cells on opposite sides of one real chunk seam. Never edit the grid directly.
            for (u32 offset = 0u; offset < 4u; ++offset) {
                const u32 seam = (start_x / sim::kChunkEdge + 1u + offset) * sim::kChunkEdge;
                if (seam >= m_driver->grid().edge()) {
                    break;
                }
                for (u32 depth = 1u; depth <= 256u and depth < floor_y; ++depth) {
                    const sim::GlobalCellPos target{seam - 1u, floor_y - depth};
                    const auto a = m_driver->grid().getCell(target);
                    const auto b = m_driver->grid().getCell({seam, target.m_y});
                    PPR_RETURN_ERROR_ON_FAIL(Demo, a ? std::error_code{} : a.error());
                    PPR_RETURN_ERROR_ON_FAIL(Demo, b ? std::error_code{} : b.error());
                    const auto *const ma = prepared->catalog().findMaterial(a->m_element);
                    const auto *const mb = prepared->catalog().findMaterial(b->m_element);
                    if (ma and mb and ma->m_diggable.value_or(false) and mb->m_diggable.value_or(false)) {
                        return begin(target);
                    }
                }
            }
            PPR_RETURN_ERROR_ON_FAIL(Demo, std::make_error_code(std::errc::state_not_recoverable));
            return {}; // The propagation macro above returns for this nonzero error.
        }

        /// The effective pixel scale for this render: the user's requested
        /// scale, or the temporary transition override during acceptance.
        [[nodiscard]] u32 effectivePixelScale_() const noexcept {
            return m_worldgen_acceptance and m_transition_pixel_scale_override ? kTransitionPixelScale
                                                                               : m_ui_state.m_pixel_scale;
        }

        [[nodiscard]] std::error_code advanceAcceptance_() {
            if (not m_worldgen_acceptance or m_acceptance_phase == AcceptancePhase::done) {
                return {};
            }
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, m_observation_clock->now() - m_observation_start < std::chrono::seconds{600}
                          ? std::error_code{}
                          : std::make_error_code(std::errc::timed_out));

            const bool ready = m_driver and
                               m_driver_ready and
                               m_driver->captureReady() and
                               not m_world_modal and
                               m_world_published and
                               m_world_frame_presented and
                               not m_world_job->busy() and
                               not m_world_command and
                               not m_world_result;
            if (not ready) {
                return {};
            }

            const bool window_complete = m_observation_clock->now() - m_acceptance_phase_start >=
                                             std::chrono::seconds{2} and
                                         m_acceptance_presentations - m_acceptance_phase_presentations >= 64u;

            switch (m_acceptance_phase) {
                case AcceptancePhase::initial: {
                    // Warm every completion-selected slot before measuring a quiet camera.
                    if (not m_acceptance_warming) {
                        m_acceptance_warming = true;
                        m_acceptance_phase_presentations = m_acceptance_presentations;
                        return {};
                    }
                    if (m_acceptance_presentations - m_acceptance_phase_presentations < 96u) {
                        return {};
                    }

                    m_driver->setPaused(true);
                    PPR_RETURN_ERROR_ON_FAIL(
                        Demo,
                        m_driver->preparedWorld() ? std::error_code{} : std::make_error_code(std::errc::not_supported));
                    const auto initial_resources = renderDiagnostics().m_grid_observations;
                    PPR_RETURN_ERROR_ON_FAIL(
                        Demo,
                        initial_resources ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));
                    m_acceptance_initial_texture_entries = initial_resources->m_texture_entries;
                    m_acceptance_initial_texture_slots = initial_resources->m_texture_slots;
                    m_acceptance_plane_height = m_pan_controller->getPlaneHeight();
                    m_acceptance_center = float2{
                        static_cast<float>(m_driver->preparedWorld()->generated().m_start.m_spawn_x_m),
                        static_cast<float>(m_driver->preparedWorld()->generated().m_start.m_spawn_y_m)};

                    beginAcceptancePhase_(AcceptancePhase::stationary);
                    break;
                }
                case AcceptancePhase::stationary:
                    if (window_complete) {
                        PPR_RETURN_ERROR_ON_FAIL(Demo, reportAcceptancePhase_());
                        beginAcceptancePhase_(AcceptancePhase::pan);
                    }
                    break;
                case AcceptancePhase::pan: {
                    const float t = static_cast<float>(
                        time::seconds(m_observation_clock->now() - m_acceptance_phase_start));
                    m_pan_controller->focusOn(
                        m_acceptance_center + float2{20.0f * std::sin(t * 3.0f), 10.0f * std::sin(t * 2.0f)});
                    PPR_RETURN_ERROR_ON_FAIL(
                        Demo, m_pan_controller->setPlaneHeight(
                                  m_acceptance_plane_height * (1.0f + 0.25f * std::sin(t * 4.0f))));

                    if (window_complete) {
                        if (not m_acceptance_p2_requested) {
                            // Enter the transition at P2 before the seam edit is
                            // issued, and wait for a matching presented picture.
                            m_acceptance_p2_requested = true;
                            m_transition_pixel_scale_override = true;
                            m_acceptance_scale_witness_serial = m_acceptance_presented_picture_serial;
                            return {};
                        }
                        if (m_acceptance_presented_pixel_scale != kTransitionPixelScale or
                            m_acceptance_presented_picture_serial <= m_acceptance_scale_witness_serial) {
                            return {};
                        }
                        PPR_RETURN_ERROR_ON_FAIL(Demo, reportAcceptancePhase_());
                        PPR_RETURN_ERROR_ON_FAIL(Demo, startAcceptanceSeam_());
                    }
                    break;
                }
                case AcceptancePhase::seam:
                    if (not m_acceptance_seam_presented or
                        m_driver->editPending() or
                        m_driver->digTotal() == m_acceptance_dig_before) {
                        return {};
                    }
                    PPR_RETURN_ERROR_ON_FAIL(
                        Demo, m_driver->digTotal() == m_acceptance_dig_before + 2u and
                                      m_driver->grid().getCell(m_acceptance_seam)->m_element == 0u and
                                      m_driver->grid()
                                              .getCell({m_acceptance_seam.m_x + 1u, m_acceptance_seam.m_y})
                                              ->m_element == 0u
                                  ? std::error_code{}
                                  : std::make_error_code(std::errc::state_not_recoverable));
                    PPR_RETURN_ERROR_ON_FAIL(Demo, reportAcceptancePhase_());
                    beginAcceptancePhase_(AcceptancePhase::biome);
                    PPR_RETURN_ERROR_ON_FAIL(Demo, requestPreview_(EGridDiagnosticMode::biome));
                    break;
                case AcceptancePhase::biome:
                    PPR_RETURN_ERROR_ON_FAIL(Demo, reportAcceptancePhase_());
                    beginAcceptancePhase_(AcceptancePhase::textured);
                    PPR_RETURN_ERROR_ON_FAIL(Demo, requestPreview_(EGridDiagnosticMode::textured));
                    break;
                case AcceptancePhase::textured:
                    if (not m_acceptance_p1_requested) {
                        // Restore the user's scale only after the textured
                        // preview has been drawn; witness a matching P1 picture
                        // before moving to the reload.
                        m_acceptance_p1_requested = true;
                        m_transition_pixel_scale_override = false;
                        m_acceptance_scale_witness_serial = m_acceptance_presented_picture_serial;
                        return {};
                    }
                    if (not m_acceptance_p1_restored) {
                        if (m_acceptance_presented_pixel_scale != effectivePixelScale_() or
                            m_acceptance_presented_picture_serial <= m_acceptance_scale_witness_serial) {
                            return {};
                        }
                        m_acceptance_p1_restored = true;
                    }
                    PPR_RETURN_ERROR_ON_FAIL(Demo, reportAcceptancePhase_());
                    beginAcceptancePhase_(AcceptancePhase::reload_one);
                    PPR_RETURN_ERROR_ON_FAIL(Demo, requestWorld_(1u));
                    break;
                case AcceptancePhase::reload_one:
                    PPR_RETURN_ERROR_ON_FAIL(Demo, reportAcceptancePhase_());
                    beginAcceptancePhase_(AcceptancePhase::reload_two);
                    PPR_RETURN_ERROR_ON_FAIL(Demo, requestWorld_(m_acceptance_initial_seed));
                    break;
                case AcceptancePhase::reload_two:
                    PPR_RETURN_ERROR_ON_FAIL(Demo, reportAcceptancePhase_());
                    PPR_RETURN_ERROR_ON_FAIL(
                        Demo, m_driver->digTotal() == 0u and m_driver->controlledEntity().has_value()
                                  ? std::error_code{}
                                  : std::make_error_code(std::errc::state_not_recoverable));
                    beginAcceptancePhase_(AcceptancePhase::settling);
                    break;
                case AcceptancePhase::settling:
                    if (window_complete) {
                        const auto observations = renderDiagnostics().m_grid_observations;
                        PPR_RETURN_ERROR_ON_FAIL(
                            Demo,
                            observations ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));

                        // Two seconds is the minimum observation window, not a
                        // disposal deadline. Bounded retirement must reach the
                        // original resource baseline before the overall timeout.
                        if (observations->m_retained_atlases != 1u or
                            observations->m_texture_entries != m_acceptance_initial_texture_entries or
                            observations->m_texture_slots != m_acceptance_initial_texture_slots) {
                            return {};
                        }

                        PPR_RETURN_ERROR_ON_FAIL(Demo, reportAcceptancePhase_());
                        beginAcceptancePhase_(AcceptancePhase::done);
                        std::println(
                            "[worldgen-acceptance] PASS observed_peak_retained_atlases={} observed_peak_texture_entries={} native_input_latency_unmeasured=true gpu_timestamps_unavailable=true",
                            m_acceptance_peak_atlases, m_acceptance_peak_textures);
                        requestExit();
                    }
                    break;
                case AcceptancePhase::done: m_transition_pixel_scale_override = false; break;
            }
            return {};
        }

        [[nodiscard]] std::error_code requestPreview_(const EGridDiagnosticMode mode) {
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, m_driver and not m_world_job->busy() and not m_world_command
                          ? std::error_code{}
                          : std::make_error_code(std::errc::device_or_resource_busy));
            clearControlInput_();
            cancelToolGesture_();
            m_pause_before_job = m_driver->paused();
            m_driver->setPaused(true);
            m_capture_generation = m_driver->worldGeneration();
            const auto error = m_world_job->requestPreview(
                m_driver, mode, m_ui_state.m_temperature_min_k, m_ui_state.m_temperature_max_k);
            if (error) {
                m_driver->setPaused(m_pause_before_job);
                PPR_RETURN_ERROR_ON_FAIL(Demo, error);
            }
            m_world_transition = {};
            m_world_cancel_requested = false;
            m_capture_access = true;
            m_driver_ready = false;
            m_capture_slab_revision = 0u;
            m_capture_ack_revisions.fill(0u);
            m_preview_job = true;
            m_world_modal = true;
            m_world_published = false;
            m_world_frame_presented = false;
            m_candidate_generation = m_capture_generation;
            m_candidate_fingerprint = 0u;
            m_candidate_next_chunk = 0u;
            m_candidate_begun = false;
            m_candidate_ready = false;
            m_candidate_activated = false;
            m_world_view = m_world_job->view();
            return {};
        }

        colony::WorldJob::Prepare authoredGamePrepare_(std::shared_ptr<const colony::AuthoredGameSource> source) {
            const ITimerClock *const clock = m_observation_clock;
            return [source = std::move(source), clock](
                       const colony::ColonyDriverDesc &request, const sim::GenerationExecution &execution,
                       config::Diagnostics &diagnostics) {
                return colony::prepareAuthoredGame(*source, request, *clock, execution, diagnostics);
            };
        }

        // ------------------------------------------------------------------
        // world checkpoint requests
        // ------------------------------------------------------------------

        [[nodiscard]] std::error_code ensureCheckpointSlot_() {
            if (not m_checkpoint_slot) {
                const auto directory = m_display_exercise ? m_exercise_output
                                                          : hal::process::currentExecutablePath().parent_path();
                PPR_RETURN_ERROR_ON_FAIL(
                    Demo,
                    directory.empty() ? std::make_error_code(std::errc::no_such_file_or_directory) : std::error_code{});

                m_checkpoint_slot = std::make_shared<colony::WorldCheckpointSlot>(directory / "world.checkpoint");
            }

            return {};
        }

        [[nodiscard]] std::error_code requestWorldSave_() {
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, m_driver and
                              m_driver->preparedWorld() and
                              m_world_job and
                              not m_world_job->busy() and
                              not m_world_command and
                              not m_world_result and
                              not m_capture_access
                          ? std::error_code{}
                          : std::make_error_code(std::errc::device_or_resource_busy));
            PPR_RETURN_ERROR_ON_FAIL(Demo, ensureCheckpointSlot_());

            clearControlInput_();
            // Checkpoint drain owns the accepted bends, including a cursor
            // that cannot advance. End input without discarding that work.
            endTerrainGesture_(game::ESessionTerrainInput::release);
            clearToolGesture_();
            m_pause_before_job = m_driver->paused();
            m_capture_generation = m_driver->worldGeneration();
            m_driver->setPaused(true);

            const auto admitted = m_world_job->requestCheckpoint(m_driver, m_checkpoint_slot);
            if (admitted) {
                m_driver->setPaused(m_pause_before_job);
                PPR_RETURN_ERROR_ON_FAIL(Demo, admitted);
            }

            m_checkpoint_job_id = m_world_job->view().m_id;
            m_capture_slab_revision = 0u;
            m_capture_ack_revisions.fill(0u);
            m_capture_access = true;
            m_driver_ready = false;
            m_world_modal = true;
            return {};
        }

        [[nodiscard]] std::error_code requestWorldOpen_() {
            const auto *const prepared = m_driver ? m_driver->preparedWorld() : nullptr;
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, prepared ? std::error_code{} : std::make_error_code(std::errc::operation_not_permitted));
            PPR_RETURN_ERROR_ON_FAIL(Demo, ensureCheckpointSlot_());

            auto recover = [slot = m_checkpoint_slot, catalog = prepared->catalogOwner()](
                               const colony::ColonyDriverDesc &request, const sim::GenerationExecution &execution,
                               config::Diagnostics &diagnostics) -> Expected<std::unique_ptr<colony::ColonyDriver>> {
                auto checkpoint = slot->recover(*catalog, execution.m_context);
                PPR_RETURN_UNEXPECTED_ON_FAIL(Demo, checkpoint);
                PPR_RETURN_UNEXPECTED_ON_FAIL(Demo, colony::admitRenderedWorldCheckpoint(*checkpoint));

                const asset::RequestGeneration generation{request.m_world_generation};
                auto images = colony::ContentPresentationRequest::start(
                    catalog, generation, execution.m_context, diagnostics);
                PPR_RETURN_UNEXPECTED_ON_FAIL(Demo, images);
                auto ready = images->finish(diagnostics);
                PPR_RETURN_UNEXPECTED_ON_FAIL(Demo, ready);

                auto restored = colony::restoreRenderedWorldCheckpoint(
                    catalog, std::move(*checkpoint), request.m_world_generation, execution, std::move(*ready));
                PPR_RETURN_UNEXPECTED_ON_FAIL(Demo, restored);
                return restored;
            };

            PPR_RETURN_ERROR_ON_FAIL(
                Demo, requestWorld_(m_driver->seed(), std::move(recover), colony::kRenderedWorldEdge));
            return {};
        }

        // ------------------------------------------------------------------
        // game camera framing
        // ------------------------------------------------------------------

        [[nodiscard]] std::error_code configureGameCameraWorld_() {
            const float cell_metres = 1.0f / static_cast<float>(m_driver->cellsPerMetre());
            return m_pan_controller->setWorldGeometry(
                static_cast<float>(m_driver->grid().edge()) * cell_metres, cell_metres,
                static_cast<float>(m_driver->referenceThicknessMetres()));
        }

        /// Apply the authored lab framing, subject to the live camera bounds.
        [[nodiscard]] std::error_code frameRenderedOverview_() {
            const float cell_metres = 1.0f / static_cast<float>(m_driver->cellsPerMetre());

            // The diagnostic repro profile focuses the two liquid basins so a
            // capture shows the falling split streams and the resulting pool,
            // not the whole lab overview where the basin interiors are dark.
            const auto *const prepared = m_driver->preparedWorld();
            if (prepared != nullptr and colony::isLightingLabProfile(prepared->descriptor().m_profile)) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, m_pan_controller->setPlaneHeight(220.0f * cell_metres));
                m_pan_controller->focusOn(float2{260.0f * cell_metres, 72.0f * cell_metres});
                m_pan_controller->resetInputState();
                m_driver->setPaused(false);
                return {};
            }

            PPR_RETURN_ERROR_ON_FAIL(
                Demo, m_pan_controller->setPlaneHeight(colony::kLightingLabOverviewVerticalSpanCells * cell_metres));

            const float centre = colony::kLightingLabOverviewCentreCell * cell_metres;
            m_pan_controller->focusOn(float2{centre, centre});
            m_pan_controller->resetInputState();
            return {};
        }

        [[nodiscard]] std::error_code frameWorkshopPreview_(const colony::WorldgenPreviewResult &preview) {
            const auto &recipe = preview.m_plan.recipe();
            const auto cell_metres = static_cast<float>(recipe.m_cell_size_m);
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, m_pan_controller->setWorldGeometry(
                          static_cast<float>(recipe.m_world_edge) * cell_metres, cell_metres,
                          static_cast<float>(recipe.m_reference_thickness_m)));
            if (m_workshop_focused) {
                return {};
            }

            const float logical_height = std::max(1.0f, m_pan_controller->getViewport().m_client_size.y);
            const float preview_height = static_cast<float>(colony::kWorldgenPreviewEdge) * cell_metres;
            const float plane_height = std::max(
                0.05f * logical_height, preview_height * logical_height / std::max(200.0f, logical_height * 0.75f));
            PPR_RETURN_ERROR_ON_FAIL(Demo, m_pan_controller->setPlaneHeight(plane_height));

            const auto &bounds = preview.m_visible;
            m_pan_controller->focusOn(
                float2{
                    static_cast<float>(bounds.m_left + bounds.m_right) * 0.5f * cell_metres,
                    static_cast<float>(bounds.m_bottom + bounds.m_top) * 0.5f * cell_metres});
            m_pan_controller->resetInputState();
            m_workshop_focused = true;
            return {};
        }

        [[nodiscard]] std::error_code requestWorld_(
            const u64 seed, colony::WorldJob::Prepare prepare = {}, std::optional<u32> world_edge = {}) {
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, not m_world_command and not m_world_result and not m_candidate_cancel_needed
                          ? std::error_code{}
                          : std::make_error_code(std::errc::device_or_resource_busy));
            if (not prepare and m_authored_game_source) {
                prepare = authoredGamePrepare_(m_authored_game_source);
                world_edge = m_authored_game_source->m_snapshot.m_parameters.m_world_edge;
            }

            const u32 selected_edge = world_edge.value_or(m_map_size);
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, sim::isSupportedWorldEdge(selected_edge) ? std::error_code{}
                                                               : std::make_error_code(std::errc::invalid_argument));
            PPR_RETURN_ERROR_ON_FAIL(Demo, colony::validateRenderedWorldEdge(selected_edge));
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, m_world_job->request(
                          colony::ColonyDriverDesc{
                              .m_seed = seed,
                              .m_agent_count = 1u,
                              .m_world_generation = m_driver ? m_driver->worldGeneration() + 1u : 1u,
                              .m_world_edge = selected_edge},
                          std::move(prepare)));

            m_requested_map_size = selected_edge;
            m_workshop_game_particles.reset();

            m_world_transition = {};
            m_world_transition.m_previous = m_workshop_open ? m_workshop_game_facts : currentWorldFacts_();
            m_world_transition.m_phase = game::ESessionWorldPhase::detaching;
            m_world_transition.m_reservation_epoch = reservationEpoch_();
            m_world_cancel_requested = false;

            m_requested_seed = seed;
            m_candidate_generation = m_driver ? m_driver->worldGeneration() + 1u : 1u;
            m_candidate_fingerprint = 0u;
            m_candidate_next_chunk = 0u;
            m_candidate_begun = false;
            m_candidate_cancel_needed = false;
            m_candidate_ready = false;
            m_candidate_activated = false;
            clearControlInput_();
            m_pause_before_job = m_driver and m_driver->paused();
            if (m_driver) {
                m_driver->setPaused(true);
            }
            m_world_modal = true;
            m_world_view = m_world_job->view();
            m_world_published = false;
            m_world_frame_presented = false;
            cancelToolGesture_();
            clearAgentSelection_();
            m_ui_state.m_pinned.reset();
            return {};
        }

        [[nodiscard]] game::SessionWorldFacts currentWorldFacts_() const noexcept {
            return {
                {m_world_view.m_id, m_candidate_generation, m_candidate_fingerprint}, m_world_published,
                m_candidate_activated, m_world_frame_presented, m_driver_ready, m_driver and m_driver->paused()};
        }

        void restoreWorldFacts_(const game::SessionWorldFacts &facts) {
            m_world_view.m_id = facts.m_world.m_job_id;
            m_candidate_generation = facts.m_world.m_world_generation;
            m_candidate_fingerprint = facts.m_world.m_content_fingerprint;
            m_world_published = facts.m_published;
            m_candidate_activated = facts.m_activated;
            m_world_frame_presented = facts.m_presented;
            m_driver_ready = facts.m_ready;

            if (m_driver) {
                m_driver->bindParticlePresentation(facts.m_world);
                m_driver->setPaused(facts.m_paused);
            }

            m_simulation_anchor.reset();
            clearControlInput_();
        }

        [[nodiscard]] bool replacementCommitted_() const noexcept {
            using Phase = game::ESessionWorldPhase;
            return m_world_transition.m_phase == Phase::activating or
                   m_world_transition.m_phase == Phase::attaching or
                   m_world_transition.m_phase == Phase::awaiting_presentation or
                   m_world_transition.m_phase == Phase::complete;
        }

        [[nodiscard]] bool activationPending_() const noexcept {
            return (m_world_command_waiting and
                       m_world_command and
                       m_world_command->m_kind == EGridWorldCommand::activate) or
                   (not m_preview_job and (m_world_transition.m_phase == game::ESessionWorldPhase::activating or
                                              m_world_transition.m_phase == game::ESessionWorldPhase::attaching));
        }

        void submitSessionGridStage_(GridStagedFrame stage) {
            const auto boundary = m_driver ? m_driver->presentationBoundary() : std::nullopt;
            const bool particle_held = stage.m_particle_presentation == EParticlePresentation::held;
            const bool returning = m_workshop_finish_pending and
                                   m_world_transition.m_returning and
                                   m_world_transition.m_phase == game::ESessionWorldPhase::awaiting_presentation;
            if (m_workshop_open and m_workshop_game_phase != WorkshopGamePhase::generating and not returning) {
                if (activationPending_() or m_workshop_finish_pending) {
                    stage.m_offer = NoWorldScreen{ENoWorldReason::ui_screen};
                } else if (m_workshop_displayed and (not m_driver or not m_driver->matterAttached())) {
                    // Preview activation follows capture and detachment of
                    // the game driver. The renderer now owns this world.
                    stage.m_offer = WorldOffer::live(editorBoundary_());
                } else if (not m_workshop_displayed and boundary and m_driver->matterAttached()) {
                    stage.m_offer = WorldOffer::live(*boundary);
                    if (not particle_held) {
                        stage.m_gpu_particles = game::selectWorkshopRetainedParticles(
                            m_workshop_game_particles, m_workshop_game_facts.m_world, stage.m_retain_content,
                            m_workshop_open, m_workshop_displayed, m_workshop_finish_pending, activationPending_());
                    }
                } else {
                    stage.m_offer = NoWorldScreen{ENoWorldReason::ui_screen};
                }

                super_t::submitGridStage(std::move(stage));
                return;
            }

            // An admitted activation may already have changed the bundle before
            // its ACK arrives. Never feed the old world's view into that bundle.
            if (not game::canSelectSessionWorldView(m_world_transition) or
                not m_driver or
                (m_workshop_open and (activationPending_() or not m_driver->matterAttached()))) {
                super_t::submitGridStage(GridStagedFrame{.m_offer = NoWorldScreen{ENoWorldReason::loading}});
                return;
            }

            if (m_driver and not boundary) {
                FrameOffer offer{NoWorldScreen{ENoWorldReason::loading}};
                if (const auto writer = m_matter_runtime.worldWriterTicket()) {
                    const auto world = m_driver->matterStalled()
                                           ? WorldOffer{writer->m_source.scope(), PictureReadOnly{}}
                                           : sealedWorldOffer(*writer);
                    if (m_world_frame_presented or std::holds_alternative<ReleasedRedrawPermit>(world.m_access)) {
                        offer = world;
                    }
                }

                super_t::submitGridStage(GridStagedFrame{.m_offer = offer});
                return;
            }

            // A held packet carries no particle lease. Keep the driver's
            // current lease out of those stages.
            if (stage.m_retain_content and not particle_held) {
                if (m_driver->matterAttached()) {
                    stage.m_offer = WorldOffer::live(*boundary);
                }

                if ((m_world_published and m_candidate_activated) or m_world_view.m_id == 0u) {
                    m_driver->bindParticlePresentation(
                        {m_world_view.m_id, m_candidate_generation, m_candidate_fingerprint});
                }

                if (not m_workshop_open or returning or (m_world_published and m_candidate_activated)) {
                    stage.m_gpu_particles = m_driver->particleView();
                }
            }

            std::optional<u64> coverage_revision;
            const auto *const live = liveInput(stage.m_offer);
            if (not stage.m_retain_content and
                stage.m_ack_seed == m_driver->worldGeneration() and
                live and
                live->m_boundary == m_driver->releasedBoundary()) {
                coverage_revision = m_driver->lastCoverageRevision();
            }

            super_t::submitGridStage(std::move(stage), coverage_revision);
        }

        [[nodiscard]] std::optional<GridParticlePresentationIdentity> expectedResidentPresentation_() const noexcept {
            const auto view = m_driver ? m_driver->particleView() : std::nullopt;
            if (not view) {
                return std::nullopt;
            }

            return GridParticlePresentationIdentity{
                {m_world_view.m_id, m_candidate_generation, m_candidate_fingerprint}, view->m_publication,
                view->m_terrain_revision, view->m_joint_tick};
        }

        // ------------------------------------------------------------------
        // owned world command admission
        // ------------------------------------------------------------------

        [[nodiscard]] std::error_code queueWorldCommand_(const EGridWorldCommand kind) {
            PPR_ASSERT(not m_world_command);
            PPR_ASSERT(m_world_sequence != std::numeric_limits<u64>::max());
            auto command = std::make_shared<GridWorldCommand>();
            command->m_kind = kind;
            command->m_sequence = ++m_world_sequence;
            command->m_job_id = m_world_view.m_id;
            command->m_world_generation = m_candidate_generation;
            command->m_content_fingerprint = m_candidate_fingerprint;
            if (kind == EGridWorldCommand::begin) {
                auto &source = m_workshop_stage ? *m_workshop_stage : m_world_job->presentation();
                command->m_stage = colony::makeWorldCandidateHeader(
                    source, {command->m_job_id, command->m_world_generation, command->m_content_fingerprint});
                command->m_final_batch = source.m_uploads.empty();
            } else if (kind == EGridWorldCommand::append) {
                auto &source = m_workshop_stage ? *m_workshop_stage : m_world_job->presentation();
                const auto end = std::min(source.m_uploads.size(), m_candidate_next_chunk + 8u);
                command->m_stage.m_uploads.reserve(end - m_candidate_next_chunk);
                while (m_candidate_next_chunk < end) {
                    command->m_stage.m_uploads.push_back(std::move(source.m_uploads[m_candidate_next_chunk++]));
                }
                command->m_final_batch = end == source.m_uploads.size();
            }
            m_world_command = std::move(command);
            return {};
        }

        [[nodiscard]] std::error_code submitWorldCommand_() {
            if (not m_world_command or m_world_command_waiting) {
                return {};
            }

            // Recheck at admission, including close that arrived while an
            // inline preparation was executing. An unaccepted activation is
            // still reversible and must not become commit intent accidentally.
            if (m_world_command->m_kind == EGridWorldCommand::activate and
                not m_preview_job and
                not m_workshop_stage and
                not replacementCommitted_() and
                (m_world_cancel_requested or m_close_requested.load(std::memory_order_acquire))) {
                m_world_command.reset();
                m_world_cancel_requested = true;
                return {};
            }

            // Set before dispatch: inline execution can synchronously return an acknowledgment.
            m_world_command_waiting = true;
            const auto error = submitGridWorld(m_world_command);
            if (error) {
                m_world_command_waiting = false;
                if (error == std::errc::device_or_resource_busy) {
                    return {}; // Retain the owned batch for non-waiting admission retry.
                }
                PPR_RETURN_ERROR_ON_FAIL(Demo, error);
            }

            if (m_world_command->m_kind == EGridWorldCommand::activate) {
                // Admission can switch the lane's active bundle before its ACK.
                // An old game's retained lease loses selection authority here.
                m_workshop_game_particles.reset();
            }

            if (m_world_command->m_kind == EGridWorldCommand::activate and not m_preview_job and not m_workshop_stage) {
                const auto step = game::advanceSessionWorldTransition(
                    m_world_transition, m_driver.get(), m_world_job->preparedDriver(), m_matter_runtime,
                    {.m_activation_admitted = true});
                PPR_RETURN_ERROR_ON_FAIL(Demo, step);
            }

            return {};
        }

        void resumeCapturedWorld_(const bool retain_presentation) {
            m_driver = m_world_job->takeCaptured(retain_presentation);
            m_driver_ready = true;
            m_capture_access = false;
            m_resume_matter = not m_driver->matterAttached();
            m_simulation_anchor.reset();

            Array<colony::ColonyDriver::DirtyChunk> ack{};
            for (u32 chunk = 0u; chunk < sim::kChunkCount; ++chunk) {
                if (m_capture_ack_revisions[chunk] != 0u) {
                    ack.push_back(
                        {{chunk % sim::kChunksPerEdge, chunk / sim::kChunksPerEdge}, m_capture_ack_revisions[chunk]});
                }
            }

            m_driver->ackPresentChunks(ack);
            m_driver->ackSlabRevision(std::exchange(m_capture_slab_revision, 0u));
            m_capture_ack_revisions.fill(0u);
            clearControlInput_();
        }

        [[nodiscard]] std::error_code advanceWorldJob_(const bool allow_preparation = true) {
            const bool checkpoint_job = m_checkpoint_job_id != 0u and m_world_job->view().m_id == m_checkpoint_job_id;
            if (checkpoint_job and m_world_job->busy()) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, m_world_job->update(true, true, true));

                const auto captured = m_world_job->view();
                if (m_capture_access && captured.m_state == colony::EWorldJobState::prepared) {
                    resumeCapturedWorld_(false);
                    m_driver->setPaused(m_pause_before_job);
                    m_world_modal = false;
                    if (captured.m_error) {
                        postDisplayNotice_("World save was not confirmed.", captured.m_error);
                    } else {
                        setStatus_("World saved.");
                    }
                }

                return {};
            }

            if (m_world_result) {
                const auto result = *std::exchange(m_world_result, std::nullopt);
                m_world_command_waiting = false;
                if (result.m_kind == EGridWorldCommand::begin and
                    result.m_error == std::errc::device_or_resource_busy) {
                    // Retirement is expected absence of admission, not failed generation.
                } else {
                    m_world_command.reset();
                    if (result.m_error) {
                        if (result.m_kind == EGridWorldCommand::activate or
                            result.m_kind == EGridWorldCommand::cancel) {
                            PPR_RETURN_ERROR_ON_FAIL(Demo, result.m_error);
                        }
                        m_candidate_cancel_needed = true;
                        if (not m_preview_job) {
                            PPR_RETAIN_ERROR_ON_FAIL(Demo, m_world_transition.m_error, result.m_error);
                            m_world_transition.m_phase = game::ESessionWorldPhase::cancelling;
                        } else if (m_world_job->view().m_state == colony::EWorldJobState::prepared) {
                            PPR_RETURN_ERROR_ON_FAIL(Demo, m_world_job->presentationFailed(result.m_error));
                        }
                    } else {
                        switch (result.m_kind) {
                            case EGridWorldCommand::begin: m_candidate_begun = true; break;
                            case EGridWorldCommand::append:
                            case EGridWorldCommand::advance: m_candidate_ready = result.m_ready; break;
                            case EGridWorldCommand::activate:
                                m_candidate_activated = true;
                                m_candidate_begun = false;
                                break;
                            case EGridWorldCommand::cancel:
                                m_candidate_begun = false;
                                m_candidate_cancel_needed = false;
                                break;
                        }
                    }
                }
            }

            // Admission is commit intent. Later close/cancel waits for activation
            // and acknowledged attachment rather than discarding either owner.
            const bool cancelling = not m_preview_job and
                                    m_world_transition.m_phase != game::ESessionWorldPhase::restored and
                                    not replacementCommitted_() and
                                    (m_world_cancel_requested or
                                        m_close_requested.load(std::memory_order_acquire) or
                                        m_world_transition.m_phase == game::ESessionWorldPhase::cancelling or
                                        m_world_job->view().m_state == colony::EWorldJobState::failed or
                                        m_world_job->view().m_state == colony::EWorldJobState::cancelled);
            if (cancelling) {
                m_world_cancel_requested = true;
                m_preview_pending.reset();
                if (m_world_command and
                    not m_world_command_waiting and
                    m_world_command->m_kind != EGridWorldCommand::cancel) {
                    m_world_command.reset();
                }

                m_candidate_cancel_needed = m_candidate_cancel_needed or m_candidate_begun;
                if (not m_world_job->preparedDriver()) {
                    m_world_job->cancel();
                }
            }

            // Device preparation never lends a candidate to worker cleanup.
            if (not m_preview_job and
                m_world_job->preparedDriver() and
                m_world_transition.m_phase != game::ESessionWorldPhase::resuming and
                m_world_transition.m_phase != game::ESessionWorldPhase::restored) {
                m_world_job->holdPreparedDeviceOwner(true);
            }

            const bool header_retained = m_world_command and m_world_command->m_kind == EGridWorldCommand::begin;
            PPR_RETURN_ERROR_ON_FAIL(Demo, m_world_job->update(m_loading_presented, not header_retained, true));

            if (m_capture_access and m_world_job->view().m_state == colony::EWorldJobState::prepared) {
                resumeCapturedWorld_(true);
            }

            if (m_preview_job and
                m_world_job->view().m_state == colony::EWorldJobState::prepared and
                m_world_job->view().m_error) {
                m_world_job->discardPrepared(m_world_job->view().m_error);
            }

            const auto view = m_world_job->view();
            if (not checkpoint_job and
                not m_world_transition.m_returning and
                m_world_transition.m_phase != game::ESessionWorldPhase::restored) {
                m_world_view = view;
                if (view.m_state == colony::EWorldJobState::prepared and
                    view.m_stage == colony::EWorldJobStage::publishing and
                    not m_candidate_ready and
                    not m_world_published) {
                    m_world_view.m_stage = colony::EWorldJobStage::staging;
                }
            }

            // Snapshot/detach the old joint state before preparing a candidate.
            // Its active Runtime owner stays intact until graphics activation
            // acknowledges and the new attachment actually publishes.
            if (not m_preview_job and
                (not m_world_published or m_world_transition.m_phase == game::ESessionWorldPhase::resuming) and
                (m_world_job->preparedDriver() or
                    cancelling or
                    m_world_transition.m_phase == game::ESessionWorldPhase::resuming)) {
                auto *const candidate = m_world_job->preparedDriver();
                const auto step = game::advanceSessionWorldTransition(
                    m_world_transition, m_driver.get(), candidate, m_matter_runtime,
                    {.m_world = {view.m_id, m_candidate_generation, m_candidate_fingerprint},
                        .m_cancel = cancelling,
                        .m_renderer_idle = not m_world_command and
                                           not m_candidate_begun and
                                           not m_candidate_cancel_needed,
                        .m_activated = m_candidate_activated});
                PPR_RETURN_ERROR_ON_FAIL(Demo, step);

                if (*step == game::ESessionWorldStep::release_candidate) {
                    m_world_job->holdPreparedDeviceOwner(false);
                    if (candidate and m_world_transition.m_error) {
                        m_world_job->discardPrepared(m_world_transition.m_error);
                    } else {
                        m_world_job->cancel();
                    }
                } else if (*step == game::ESessionWorldStep::restore) {
                    restoreWorldFacts_(m_world_transition.m_previous);
                } else if (*step == game::ESessionWorldStep::publish) {
                    m_world_job->commitPublication();
                    m_retiring_driver = std::move(m_driver);
                    m_driver = m_world_job->publish();
                    m_driver->setPaused(true);
                    m_driver_ready = true;
                    m_world_published = true;
                    m_initial_presentation = false;
                    m_simulation_anchor.reset();
                    m_present_full_refresh = true;

                    // Ownership transfer is mandatory even when its successful
                    // operation also reports an independent transport failure.
                    PPR_RETURN_ERROR_ON_FAIL(Demo, m_world_transition.m_error);
                }
            }

            if (m_candidate_activated and
                (m_preview_job or m_world_published) and
                (not m_world_published or
                    m_retiring_driver or
                    (view.m_state == colony::EWorldJobState::prepared and not m_preview_job))) {
                if (m_preview_job) {
                    m_world_job->commitPublication();
                    m_committed_preview_mode = m_ui_state.m_preview_mode;
                    m_committed_temperature_min_k = m_ui_state.m_temperature_min_k;
                    m_committed_temperature_max_k = m_ui_state.m_temperature_max_k;
                    m_world_job->retire({});
                    m_world_published = true;
                } else {
                    auto &presentation = m_world_job->presentation();

                    if (const auto *const prepared = m_driver->preparedWorld(); prepared and m_pan_controller) {
                        PPR_RETURN_ERROR_ON_FAIL(Demo, configureGameCameraWorld_());

                        if (colony::isLightingLabWorld(prepared->catalog(), prepared->descriptor().m_profile)) {
                            PPR_RETURN_ERROR_ON_FAIL(Demo, frameRenderedOverview_());
                        } else {
                            const auto &start = prepared->generated().m_start;
                            m_pan_controller->focusOn(
                                float2{static_cast<float>(start.m_spawn_x_m), static_cast<float>(start.m_spawn_y_m)});
                            m_pan_controller->resetInputState();
                        }
                    }

                    PPR_LOG(
                        Demo, info, "new game published",
                        {{"seed", m_driver->seed()}, {"generation", m_driver->worldGeneration()},
                            {"content_fingerprint", m_candidate_fingerprint}});

                    m_driver_ready = true;
                    m_world_published = true;
                    m_initial_presentation = false;

                    Array<colony::ColonyDriver::DirtyChunk> acknowledged{};
                    acknowledged.reserve(presentation.m_ack_chunk_ids.size());
                    for (std::size_t index = 0u; index < presentation.m_ack_chunk_ids.size(); ++index) {
                        const u32 id = presentation.m_ack_chunk_ids[index];
                        acknowledged.push_back(
                            {sim::ChunkPos{id % sim::kChunksPerEdge, id / sim::kChunksPerEdge},
                                presentation.m_ack_revisions[index]});
                    }
                    m_driver->ackPresentChunks(acknowledged);
                    m_world_job->retire(std::move(m_retiring_driver));
                    m_initial_graphics = {};

                    // A successful request starts a fresh session. Display settings
                    // belong to the application; gameplay tools and inspection do not.
                    m_ui_state.m_tool = colony::EColonyTool::none;
                    m_ui_state.m_colony_open = false;
                    m_ui_state.m_pinned.reset();
                    m_ui_state.m_build_menu_open = false;
                    m_ui_state.m_notice = {};
                    m_ui_state.m_preview_mode = EGridDiagnosticMode::textured;
                    m_committed_preview_mode = EGridDiagnosticMode::textured;
                    m_ui_state.m_instruction = "Inspect: click a cell to pin it in the Inspector.";
                    m_hover = {};
                    m_grid_reset_pending = false;
                    m_dig_issued = 0u;
                    m_observed_terrain_refusals = 0u;
                    m_ui_state.m_terrain_refusal.clear();
                    if (m_workshop_game_phase == WorkshopGamePhase::generating and
                        std::exchange(m_workshop_edit_terrain, false)) {
                        selectTool_(m_ui_state.m_terrain_tool);
                    }
                }
            }

            const bool prepared = view.m_state == colony::EWorldJobState::prepared;
            if (not prepared and not m_world_published and not activationPending_()) {
                if (m_world_command and
                    not m_world_command_waiting and
                    m_world_command->m_kind != EGridWorldCommand::cancel) {
                    m_world_command.reset();
                }
                m_candidate_cancel_needed = m_candidate_cancel_needed or m_candidate_begun;
            }

            if (not m_world_command) {
                if (m_candidate_cancel_needed) {
                    PPR_RETURN_ERROR_ON_FAIL(Demo, queueWorldCommand_(EGridWorldCommand::cancel));
                } else if (prepared and
                           not m_candidate_activated and
                           allow_preparation and
                           not m_world_cancel_requested and
                           m_world_transition.m_phase != game::ESessionWorldPhase::cancelling and
                           m_world_transition.m_phase != game::ESessionWorldPhase::resuming) {
                    auto &source = m_world_job->presentation();
                    m_candidate_fingerprint = source.m_content_fingerprint;
                    if (not m_candidate_begun) {
                        PPR_RETURN_ERROR_ON_FAIL(Demo, queueWorldCommand_(EGridWorldCommand::begin));
                    } else if (m_candidate_next_chunk < source.m_uploads.size()) {
                        PPR_RETURN_ERROR_ON_FAIL(Demo, queueWorldCommand_(EGridWorldCommand::append));
                    } else {
                        if (not m_candidate_ready) {
                            PPR_RETURN_ERROR_ON_FAIL(Demo, queueWorldCommand_(EGridWorldCommand::advance));
                        } else if (m_preview_job or m_world_transition.m_phase == game::ESessionWorldPhase::prepared) {
                            PPR_RETURN_ERROR_ON_FAIL(Demo, queueWorldCommand_(EGridWorldCommand::activate));
                        }
                    }
                }
            }

            PPR_RETURN_ERROR_ON_FAIL(Demo, submitWorldCommand_());

            if (not m_world_job->busy() and not m_world_command and not m_candidate_cancel_needed) {
                if (m_close_requested.load(std::memory_order_acquire) and not m_workshop_open) {
                    if (m_driver) {
                        cancelToolGesture_();
                        clearAgentSelection_();
                        m_driver_ready = false;
                        const auto detached = m_driver->advanceDetachMatter();
                        PPR_RETURN_ERROR_ON_FAIL(Demo, detached);
                        if (not *detached) {
                            return {};
                        }
                        m_world_job->dispose(std::move(m_driver));
                    } else {
                        m_defer_close.store(false, std::memory_order_release);
                        requestExit();
                    }
                } else if (m_world_published and
                           m_world_frame_presented and
                           view.m_state != colony::EWorldJobState::failed and
                           view.m_state != colony::EWorldJobState::cancelled) {
                    m_world_modal = false;
                    if (m_preview_job) {
                        m_driver->setPaused(m_pause_before_job);
                        clearControlInput_();
                        m_preview_job = false;
                    }
                } else if (not checkpoint_job and
                           m_driver and
                           view.m_id != m_consumed_terminal_job and
                           (view.m_state == colony::EWorldJobState::failed or
                               view.m_state == colony::EWorldJobState::cancelled) and
                           (m_preview_job or m_world_transition.m_phase == game::ESessionWorldPhase::restored)) {
                    m_consumed_terminal_job = view.m_id;
                    if (m_preview_job) {
                        m_ui_state.m_preview_mode = m_committed_preview_mode;
                        m_ui_state.m_temperature_min_k = m_committed_temperature_min_k;
                        m_ui_state.m_temperature_max_k = m_committed_temperature_max_k;
                    }
                    if (m_preview_job) {
                        m_driver->setPaused(m_pause_before_job);
                    }

                    m_world_cancel_requested = false;
                    m_preview_job = false;
                    m_world_modal = false;
                    if (view.m_error == std::errc::operation_canceled) {
                        setStatus_("World preparation cancelled; current world retained.");
                    } else if (view.m_error) {
                        postDisplayNotice_("World generation failed; current world retained", view.m_error);
                    }
                }
            }
            return {};
        }

        [[nodiscard]] bool drawWorldModal_() {
            const bool closing = m_close_requested.load(std::memory_order_acquire);
            const bool open = m_world_modal or closing;
            const auto job = m_world_job and m_capture_access and m_world_job->view().m_id == m_checkpoint_job_id
                                 ? m_world_job->view()
                                 : m_world_view;
            const bool terminal = not m_world_command and
                                  not m_world_result and
                                  not m_candidate_cancel_needed and
                                  (job.m_state == colony::EWorldJobState::failed or
                                      job.m_state == colony::EWorldJobState::cancelled);
            const auto pending_chunks = m_world_command and m_world_command->m_kind == EGridWorldCommand::append
                                            ? m_world_command->m_stage.m_uploads.size()
                                            : 0u;
            const game::ui::WorldProgressView view{
                .m_job = job,
                .m_diagnostic = job.m_error and m_world_job ? m_world_job->diagnosticText() : std::string_view{},
                .m_animation_seconds = open ? time::seconds(m_observation_clock->now() - TimePoint{}) : 0.0,
                .m_staged_chunks = static_cast<u32>(m_candidate_next_chunk - pending_chunks),
                .m_total_chunks = job.m_state == colony::EWorldJobState::prepared ? job.m_total : 0u,
                .m_open = open,
                .m_closing = closing,
                .m_terminal = terminal,
                .m_published = m_world_published,
                .m_activation_pending = activationPending_(),
                .m_candidate_ready = m_candidate_ready};

            const auto drawn = game::ui::drawWorldProgress(view);
            if (drawn.m_action != game::ui::EWorldAction::none) {
                postSessionDelivery_(game::SessionWorldAction{job.m_id, drawn.m_action});
            }

            return drawn.m_popup_began;
        }

        void bindAction_(
            const std::size_t index, const string_literal description, const InputKey &key,
            InputTriggerEvent callback) {
            m_actions[index] = std::make_unique<InputAction>(description, EInputValueType::digital);
            m_actions[index]->setStarted(std::move(callback));
            m_colony_mapping->mapInputKey(SharedInputAction(m_actions[index].get()), key);
        }

        void endTerrainGesture_(const game::ESessionTerrainInput kind) noexcept {
            auto command = std::exchange(m_tool.m_terrain, std::nullopt);
            if (not command or command->m_stroke == 0u) {
                return;
            }

            try {
                const game::SessionTerrainInput input{*command, kind};
                if (m_session_service.active()) {
                    // Finish the old world's gesture before the exclusive
                    // service can detach or transfer its driver.
                    applyTerrainInput_(input);
                } else {
                    postSessionDelivery_(input);
                }
            } catch (...) {
                retainInputError_(currentException_());
            }
        }

        void cancelToolGesture_() noexcept {
            endTerrainGesture_(game::ESessionTerrainInput::cancel);
            clearToolGesture_();
        }

        void clearToolGesture_() noexcept {
            if (m_driver) {
                retainInputError_(m_driver->setRadialForce({}));
            }

            // Release consume FIRST, then relinquish ownership; the accepted
            // queue survives (the update() drain owns it after accept).
            if (m_actions[kToolPressAction]) {
                m_actions[kToolPressAction]->setConsumeInput(false);
            }
            if (m_actions[kToolSecondaryAction]) {
                m_actions[kToolSecondaryAction]->setConsumeInput(false);
            }

            if (m_actions[kToolCursorAction]) {
                m_actions[kToolCursorAction]->setConsumeInput(false);
            }
            m_tool.m_owner = EToolGestureOwner::none;
            m_tool.m_held = false;
            m_tool.m_footprint_anchor.reset();
            m_build_preview = BuildPreview{};
        }

        [[nodiscard]] std::string_view terrainUnavailable_() const noexcept {
            if (m_workshop_open or
                m_workshop_pending or
                m_world_modal or
                not m_driver_ready or
                not m_world_frame_presented) {
                return "Wait for the game world to be presented.";
            }

            if (m_capture_access or m_inspection_capture_requested) {
                return "Wait for the world capture.";
            }

            if (m_driver and m_driver->serviceDoorPublication()) {
                return "Wait for the service-bay change.";
            }

            return {};
        }

        void captureTerrainGesture_() {
            const auto &brush = m_ui_state.m_terrain;
            const auto tool = m_ui_state.m_tool;
            colony::TerrainStrokeCommand command{
                .m_world = m_driver->terrainBrushObservation().m_world,
                .m_first_wave = 1u,
                .m_radius = static_cast<double>(brush.m_radius_cells),
                .m_kelvin = static_cast<double>(brush.m_kelvin),
                .m_spawn_debris = brush.m_spawn_debris};
            switch (tool) {
                case colony::EColonyTool::terrain_add: {
                    if (m_tool.m_button == EMouseButton::right) {
                        command.m_tool = colony::ETerrainBrush::erode;
                        break;
                    }

                    const auto *const catalog = m_driver->contentCatalog();
                    const auto *const material = catalog ? catalog->findMaterial(brush.m_material) : nullptr;
                    if (not material) {
                        m_ui_state.m_terrain_refusal = "Choose a solid terrain material.";
                        return;
                    }

                    command.m_element = material->m_numeric_id;
                    // The writer's paint mode fills eligible vacuum and
                    // replaces editable solid IDs while retaining Kelvin.
                    command.m_tool = colony::ETerrainBrush::paint;
                    break;
                }
                case colony::EColonyTool::terrain_delete: command.m_tool = colony::ETerrainBrush::erase; break;
                case colony::EColonyTool::terrain_heat:
                    command.m_tool = colony::ETerrainBrush::heat;
                    if (m_tool.m_button == EMouseButton::right) {
                        command.m_kelvin = -command.m_kelvin;
                    }
                    break;
                default: return;
            }

            m_tool.m_terrain = command;
            m_tool.m_terrain_continuous = brush.m_continuous;
            trackTerrainStroke_(m_tool.m_cursor_client);
            if (m_tool.m_terrain->m_stroke == 0u) {
                m_tool.m_terrain.reset();
            }
        }

        void trackTerrainStroke_(const float2 cursor) {
            auto &command = *m_tool.m_terrain;
            const auto point = pickTerrainPoint_(cursor);
            if (m_display_exercise and command.m_stroke == 0u) {
                // Observe the actual production begin pick without changing
                // its result, gesture ownership, or command admission.
                ++m_exercise_press_pick.m_serial;
                m_exercise_press_pick.m_client = cursor;
                m_exercise_press_pick.m_point = point;
                m_exercise_press_pick.m_ui_frame = m_exercise_ui.m_frame;
            }

            if (not point) {
                if (command.m_stroke != 0u) {
                    postSessionDelivery_(game::SessionTerrainInput{command, game::ESessionTerrainInput::release});
                    command.m_stroke = 0u;
                }

                return;
            }

            if (command.m_stroke != 0u and command.m_point.m_x == point->m_x and command.m_point.m_y == point->m_y) {
                return;
            }

            const auto kind = command.m_stroke == 0u ? game::ESessionTerrainInput::begin
                                                     : game::ESessionTerrainInput::move;
            if (kind == game::ESessionTerrainInput::begin) {
                command.m_stroke = ++m_next_terrain_stroke;
            }

            command.m_point = *point;
            postSessionDelivery_(game::SessionTerrainInput{command, kind});
        }

        void acquireToolGesture_(const EMouseButton button) noexcept {
            if (not m_driver or m_world_modal) {
                return;
            }
            try {
                const bool terrain_tool = colony::isTerrainTool(m_ui_state.m_tool) and terrainUnavailable_().empty();
                if (button == EMouseButton::right and
                    (not terrain_tool or m_ui_state.m_tool == colony::EColonyTool::terrain_delete)) {
                    return;
                }

                const bool footprint_tool = m_ui_state.m_tool == colony::EColonyTool::build_wall or
                                            m_ui_state.m_tool == colony::EColonyTool::build_lamp or
                                            m_ui_state.m_tool == colony::EColonyTool::demolish;
                const bool simulation_tool = m_ui_state.m_tool == colony::EColonyTool::push or
                                             m_ui_state.m_tool == colony::EColonyTool::pull or
                                             m_ui_state.m_tool == colony::EColonyTool::spawn or
                                             m_ui_state.m_tool == colony::EColonyTool::destroy;
                const bool armed = (terrain_tool or footprint_tool or simulation_tool) and
                                   not m_tool.m_held and
                                   not m_input_error;
                if (not armed) {
                    return;
                }

                // A press starting over UI never acquires world ownership.
                const safe_ptr<IUIService> ui = getServices().tryGet<IUIService>();
                const bool ui_captured = ui and ui->hasMouseCaptureUnlessPopupClose();
                if (ui_captured) {
                    return;
                }

                m_tool.m_held = true;
                m_tool.m_owner = EToolGestureOwner::world;
                m_tool.m_button = button;
                m_tool.m_world_generation = m_driver->worldGeneration();
                m_actions[button == EMouseButton::left ? kToolPressAction : kToolSecondaryAction]->setConsumeInput(
                    true);
                m_actions[kToolCursorAction]->setConsumeInput(true);

                if (simulation_tool) {
                    if (m_ui_state.m_tool == colony::EColonyTool::spawn or
                        m_ui_state.m_tool == colony::EColonyTool::destroy) {
                        queueParticleGesture_();
                    }

                    return;
                }

                if (terrain_tool) {
                    captureTerrainGesture_();
                    return;
                }

                m_tool.m_footprint_anchor = pickCell_(m_tool.m_cursor_client);
                m_build_preview = BuildPreview{};
                m_build_preview.m_active = true;
                if (not m_tool.m_footprint_anchor.has_value()) {
                    m_build_preview.m_reason = "press outside the world";
                    return;
                }
                m_build_preview.m_anchor = *m_tool.m_footprint_anchor;
                m_build_preview.m_min = *m_tool.m_footprint_anchor;
                m_build_preview.m_max = *m_tool.m_footprint_anchor;
            } catch (...) {
                retainInputError_(currentException_());
                cancelToolGesture_();
            }
        }

        void trackToolCursor_(const float2 cursor_absolute) noexcept {
            try {
                m_tool.m_cursor_client = cursor_absolute;

                // World-origin drags stay world-owned across panels (no UI
                // re-check here); UI-origin drags never set held, so this gate
                // also stops them becoming world-owned mid-gesture.
                const bool track_drag = m_tool.m_held and
                                        m_tool.m_owner == EToolGestureOwner::world and
                                        not m_input_error;
                if (not track_drag) {
                    return;
                }

                if (m_tool.m_terrain and m_tool.m_terrain_continuous) {
                    trackTerrainStroke_(cursor_absolute);
                    return;
                }

                if (m_build_preview.m_active) {
                    updateBuildPreview_();
                }
            } catch (...) {
                retainInputError_(currentException_());
                cancelToolGesture_();
            }
        }

        /// Preview update for every rect tool: press cell to cursor cell,
        /// inclusive, normalized to min/max, then clamped per-axis to
        /// kMaxFootprintEdge with the press cell held fixed (the cursor side
        /// gives). Wall, lamp and demolish share this cell-exact rectangle, so
        /// no tool floors to construction tiles. A nullopt anchor or cursor
        /// pick marks the preview invalid with a reason; release then posts
        /// that reason instead of committing.
        void updateBuildPreview_() noexcept {
            if (not m_build_preview.m_active) {
                return;
            }
            if (not m_tool.m_footprint_anchor.has_value()) {
                m_build_preview.m_reason = "press outside the world";
                return;
            }
            const std::optional<sim::GlobalCellPos> cell = pickCell_(m_tool.m_cursor_client);
            if (not cell.has_value()) {
                m_build_preview.m_reason = "drag outside the world";
                return;
            }

            const i64 anchor_x = static_cast<i64>(m_tool.m_footprint_anchor->m_x);
            const i64 anchor_y = static_cast<i64>(m_tool.m_footprint_anchor->m_y);
            const i64 cursor_x = static_cast<i64>(cell->m_x);
            const i64 cursor_y = static_cast<i64>(cell->m_y);
            i64 lo_x = anchor_x < cursor_x ? anchor_x : cursor_x;
            i64 hi_x = anchor_x < cursor_x ? cursor_x : anchor_x;
            i64 lo_y = anchor_y < cursor_y ? anchor_y : cursor_y;
            i64 hi_y = anchor_y < cursor_y ? cursor_y : anchor_y;
            const i64 max_edge = static_cast<i64>(colony::kMaxFootprintEdge);
            bool clamped_x = false;
            bool clamped_y = false;
            if (hi_x - lo_x >= max_edge) {
                clamped_x = true;
                if (cursor_x >= anchor_x) {
                    hi_x = anchor_x + max_edge - 1;
                } else {
                    lo_x = anchor_x - max_edge + 1;
                }
            }
            if (hi_y - lo_y >= max_edge) {
                clamped_y = true;
                if (cursor_y >= anchor_y) {
                    hi_y = anchor_y + max_edge - 1;
                } else {
                    lo_y = anchor_y - max_edge + 1;
                }
            }

            m_build_preview.m_anchor = *m_tool.m_footprint_anchor;
            m_build_preview.m_min = sim::GlobalCellPos{static_cast<u32>(lo_x), static_cast<u32>(lo_y)};
            m_build_preview.m_max = sim::GlobalCellPos{static_cast<u32>(hi_x), static_cast<u32>(hi_y)};
            m_build_preview.m_clamped = clamped_x or clamped_y;
            m_build_preview.m_clamped_x = clamped_x;
            m_build_preview.m_clamped_y = clamped_y;
            m_build_preview.m_reason = "";
        }

        /// Release captures one owned, world-tagged order for main service,
        /// never through the dig FIFO. Invalid previews post
        /// their reason; driver rejections post with the driver error code;
        /// success names the rect and its queue state. No cells mutate on any
        /// failure path; the caller always clears the gesture after this.
        void commitBuildGesture_() noexcept {
            if (not m_build_preview.m_active) {
                return;
            }
            const bool is_wall = m_ui_state.m_tool == colony::EColonyTool::build_wall;
            const bool is_lamp = m_ui_state.m_tool == colony::EColonyTool::build_lamp;
            if (m_build_preview.m_reason[0] != '\0' or not m_tool.m_footprint_anchor.has_value()) {
                postNotice_(
                    m_build_preview.m_reason[0] != '\0' ? m_build_preview.m_reason : "no placement to commit",
                    std::errc::invalid_argument);
                return;
            }

            const sim::GlobalCellPos min = m_build_preview.m_min;
            const u32 width = m_build_preview.m_max.m_x - min.m_x + 1u;
            const u32 height = m_build_preview.m_max.m_y - min.m_y + 1u;
            try {
                postSessionDelivery_(
                    game::SessionBuildOrder{
                        m_tool.m_world_generation,
                        colony::Footprint{
                            .m_min = min,
                            .m_width = width,
                            .m_height = height,
                            .m_element = m_driver->boundaryMaterial()},
                        is_wall   ? colony::EColonyTool::build_wall
                        : is_lamp ? colony::EColonyTool::build_lamp
                                  : colony::EColonyTool::demolish});
            } catch (...) {
                retainInputError_(currentException_());
            }
        }

        void applyBuildOrder_(const game::SessionBuildOrder &order, const TimePoint now) {
            if (not m_driver or not m_driver_ready) {
                return;
            }

            const u64 displayed_world = m_world_frame_presented and not m_world_modal ? m_driver->worldGeneration()
                                                                                      : 0u;
            const auto placed = game::applySessionBuildOrder(*m_driver, order, displayed_world);
            if (not placed and placed.error() == std::errc::device_or_resource_busy) {
                deferSessionTool_(order, now);
                return;
            }

            if (placed and not placed->has_value()) {
                return; // This order belongs to a stale or undisplayed world.
            }

            const bool is_wall = order.m_tool == colony::EColonyTool::build_wall;
            const bool is_lamp = order.m_tool == colony::EColonyTool::build_lamp;
            const u32 width = order.m_footprint.m_width, height = order.m_footprint.m_height;
            if (not placed) {
                const std::error_code error = placed.error();
                PPR_LOG(
                    Demo, warning, "build order rejected",
                    {
                        {"w", width},
                        {"h", height},
                        {"error", error.value()},
                        {"category", error.category().name()},
                    });
                postDisplayNotice_(
                    is_wall   ? "Wall order rejected"
                    : is_lamp ? "Lamp order rejected"
                              : "Demolish order rejected",
                    error);
                return;
            }

            // Success carries no error code: name the rect and whether it
            // waits on Step/Resume (paused) or progresses on its own.
            // Progress after this is driver-side; this never polls errands.
            try {
                m_status_scratch = std::string(
                                       is_wall   ? "Wall "
                                       : is_lamp ? "Lamp "
                                                 : "Demolish ") +
                                   std::to_string(width) +
                                   "x" +
                                   std::to_string(height) +
                                   (m_driver->paused() ? " queued (paused - Step or Resume to progress)"
                                                       : " queued - progressing");
                m_ui_state.m_notice.m_text = m_status_scratch;
                m_ui_state.m_notice.m_error = std::error_code{};
                m_ui_state.m_notice.m_seconds_left = colony::kNoticeSeconds;
            } catch (...) {
                retainInputError_(currentException_());
                m_ui_state.m_notice.m_text.clear();
                m_ui_state.m_notice.m_seconds_left = 0.0f;
            }
        }

        void completeToolGesture_(const EMouseButton button) noexcept {
            // An owned release finalizes exactly once; stray releases no-op.
            const bool owned = m_tool.m_held and
                               m_tool.m_owner == EToolGestureOwner::world and
                               m_tool.m_button == button;
            if (not owned) {
                return;
            }
            endTerrainGesture_(game::ESessionTerrainInput::release);
            if (m_ui_state.m_tool == colony::EColonyTool::build_wall or
                m_ui_state.m_tool == colony::EColonyTool::build_lamp or
                m_ui_state.m_tool == colony::EColonyTool::demolish) {
                updateBuildPreview_();
                commitBuildGesture_();
            }
            clearToolGesture_();
        }

        // ------------------------------------------------------------------
        // plane picking and overlay projection
        // ------------------------------------------------------------------

        /// Both input and feedback use the same unjittered picture geometry.
        struct ScreenMap {
            CameraSnapshot m_snapshot{};
            PlaneCameraViewport m_viewport{};
            u32 m_cells_per_metre{1u};
            u32 m_world_edge{sim::kWorldEdge};
            bool m_valid{false};

            [[nodiscard]] std::optional<sim::GlobalCellPos> pickCell(const float2 cursor_client) const noexcept {
                if (not m_valid) {
                    return std::nullopt;
                }

                const auto world = pickCameraPlane(m_snapshot, m_viewport, cursor_client);
                if (not world) {
                    return std::nullopt;
                }

                const colony::MetrePoint point{static_cast<double>(world->x), static_cast<double>(world->y)};
                const double edge_metres = static_cast<double>(m_world_edge) / m_cells_per_metre;
                if (point.m_x < 0.0 or point.m_y < 0.0 or point.m_x >= edge_metres or point.m_y >= edge_metres) {
                    return std::nullopt;
                }

                const auto cell = colony::metreToFineCell(point, m_cells_per_metre, m_world_edge);
                return cell ? std::optional{*cell} : std::nullopt;
            }

            /// Project on z=0. The overlay clip trims off-screen XY.
            [[nodiscard]] std::optional<float2> worldToClient(const float2 world) const noexcept {
                if (not m_valid) {
                    return std::nullopt;
                }

                const float4 clip = float4{world.x, world.y, 0.0f, 1.0f} * m_snapshot.m_view_projection;
                if (not std::isfinite(clip.w) or clip.w <= 0.0f) {
                    return std::nullopt;
                }

                const float rcp_w = 1.0f / clip.w;
                const float ndc_x = clip.x * rcp_w;
                const float ndc_y = clip.y * rcp_w;
                const float ndc_z = clip.z * rcp_w;
                if (not std::isfinite(ndc_x) or not std::isfinite(ndc_y) or not (ndc_z >= 0.0f and ndc_z <= 1.0f)) {
                    return std::nullopt;
                }

                return m_viewport.clientAt(float2{ndc_x, ndc_y});
            }
        };

        [[nodiscard]] PlaneCameraViewport cameraViewport_() const noexcept {
            const safe_ptr<const WindowViewport> viewport = getMainViewport();
            if (not viewport) {
                return {};
            }

            const Window &window = viewport->getWindow();
            const int2 native = window.m_framebuffer_size;
            PlaneCameraViewport result{
                .m_client_size = toFloat<int, 2u>(window.m_window_size),
                .m_native_size = native,
                .m_picture_size = native};

            // Reconstruction undoes its raster guard offset and preserves
            // the native viewport. Direct resolved rendering fills all R
            // texels; presentation crops its enlarged right/bottom excess.
            if (not m_ui_state.m_msaa_upsampling and result.isDrawable()) {
                const auto grid = makePresentationGrid(native, m_ui_state.m_pixel_scale);
                if (grid) {
                    const int scale = safe_narrowing{grid->m_pixel_scale};
                    result.m_picture_size = int2{grid->m_resolved.x * scale, grid->m_resolved.y * scale};
                }
            }

            return result;
        }

        /// Use the mapping that produced the camera snapshot; input can
        /// arrive before the next snapshot is built after a resize.
        [[nodiscard]] ScreenMap screenMap_() const noexcept {
            ScreenMap map{};
            const safe_ptr<const Camera> camera = getMainCamera();
            if (not m_pan_controller or not camera) {
                return map;
            }

            map.m_snapshot = camera->getSnapshot();
            map.m_viewport = m_pan_controller->getViewport();
            if (m_workshop_open) {
                map.m_world_edge = m_workshop_ui.m_world_edge;
                map.m_cells_per_metre = colony::kFineCellsPerMetre;
            } else if (m_driver and m_driver->presentationBoundary()) {
                map.m_world_edge = m_driver->grid().edge();
                map.m_cells_per_metre = m_driver->cellsPerMetre();
            } else if (m_driver and m_panel_world.m_generation == m_driver->worldGeneration()) {
                map.m_world_edge = m_panel_world.m_edge;
                map.m_cells_per_metre = m_panel_world.m_cells_per_metre;
            } else {
                map.m_world_edge = m_map_size;
                map.m_cells_per_metre = 1u;
            }

            map.m_valid = map.m_viewport.isDrawable() and map.m_snapshot.m_viewport_size.y > 0.0f;
            return map;
        }

        [[nodiscard]] std::optional<sim::GlobalCellPos> pickCell_(const float2 cursor_client) const noexcept {
            const auto map = screenMap_();
            if (not m_workshop_open and
                not game::ui::isWorldPoint(cursor_client, map.m_viewport.m_client_size, m_ui_chrome)) {
                return std::nullopt;
            }

            return map.pickCell(cursor_client);
        }

        [[nodiscard]] std::optional<colony::TerrainBrushPoint> pickTerrainPoint_(const float2 cursor) const noexcept {
            const auto map = screenMap_();
            if (not map.m_valid or not game::ui::isWorldPoint(cursor, map.m_viewport.m_client_size, m_ui_chrome)) {
                return std::nullopt;
            }

            if (std::ranges::any_of(
                    m_terrain_chrome, [cursor](const auto &chrome) { return chrome.contains(cursor); })) {
                return std::nullopt;
            }

            const auto world = pickCameraPlane(map.m_snapshot, map.m_viewport, cursor);
            if (not world) {
                return std::nullopt;
            }

            const colony::TerrainBrushPoint cell{
                static_cast<double>(world->x) * map.m_cells_per_metre,
                static_cast<double>(world->y) * map.m_cells_per_metre};
            if (cell.m_x < 0.0 or cell.m_y < 0.0 or cell.m_x >= map.m_world_edge or cell.m_y >= map.m_world_edge) {
                return std::nullopt;
            }

            return cell;
        }

        [[nodiscard]] float2 cellCentreWorld_(const sim::GlobalCellPos cell) const noexcept {
            const float scale = static_cast<float>(m_driver->cellsPerMetre());
            return float2{(static_cast<float>(cell.m_x) + 0.5f) / scale, (static_cast<float>(cell.m_y) + 0.5f) / scale};
        }

        void clearControlInput_() noexcept {
            m_control_held.fill(false);
        }

        void refreshControlInput_() noexcept {
            const bool was_enabled = m_control_enabled;
            m_control_enabled = m_driver and
                                m_driver->controlledEntity().has_value() and
                                not m_driver->paused() and
                                not m_world_modal and
                                m_window_focused and
                                not game::ui::frontendInput().m_keyboard_captured;
            if (m_control_enabled and not was_enabled and m_pan_controller) {
                // A key released after this ownership handoff is consumed here;
                // retire camera rates established while gameplay was paused.
                // Keyboard ownership changes do not cancel an Inspector follow.
                const auto follow = m_pan_controller->getFollowTarget();
                m_pan_controller->resetInputState();
                m_pan_controller->setFollowTarget(follow);
            }
            if (not m_control_enabled) {
                clearControlInput_();
            }

            const bool consume_native = m_control_enabled;
            for (auto &action: m_control_actions) {
                if (action) {
                    action->setConsumeInput(consume_native);
                }
            }
        }

        void controlKey_(const std::size_t index, const bool held) noexcept {
            // A pause shortcut and direction press can share one native poll.
            refreshControlInput_();
            if (not m_control_enabled) {
                clearControlInput_();
                return;
            }
            m_control_held[index] = held;
        }

        [[nodiscard]] std::error_code applyControlInput_() {
            if (not m_driver->controlledEntity() or m_driver->paused() or m_world_modal) {
                m_driver->clearPlayerCommand();
                return {};
            }

            if (not m_control_enabled) {
                m_driver->clearPlayerCommand();
                return {};
            }

            const colony::PlayerCommand command{
                static_cast<i8>(static_cast<int>(m_control_held[1u]) - static_cast<int>(m_control_held[0u])),
                static_cast<i8>(static_cast<int>(m_control_held[2u]) - static_cast<int>(m_control_held[3u]))};
            PPR_RETURN_ERROR_ON_FAIL(Demo, m_driver->setPlayerCommand(command));
            return {};
        }

        void initializeInput_() {
            m_colony_mapping = std::make_unique<InputMapping>("colony_input_mapping");

            // Chord-free keys: the colony set (Space, N, 1-4, R, G, H, V, F,
            // Esc plus I, B, F1, F3) stays disjoint from the camera set
            // (WASD/QE, arrows, page keys, MMB/RMB/wheel, gamepad); every
            // key here was checked repo-wide and is bound nowhere else (F
            // confirmed free: only the key/ImGui mappings define it, and
            // Tab stays off-limits to ImGui navigation). UI still gets
            // first refusal (ImGui capture consumes before this map).
            // One table, three consumers: the key actions bound below, the
            // shortcut rows the panel renders, and (through those rows) every
            // tooltip and Help line - so no second key map can drift.
            const std::array<Binding, kColonyKeyActions> bindings{{
                {.m_kind = colony::EColonyIntent::pause_toggle,
                    .m_arg = 0u,
                    .m_key = InputKey::space_bar,
                    .m_description = "ColonyPause",
                    .m_label = "Space",
                    .m_tip = "Pause or resume the simulation"},
                {.m_kind = colony::EColonyIntent::step,
                    .m_arg = 0u,
                    .m_key = InputKey::n,
                    .m_description = "ColonyStep",
                    .m_label = "N",
                    .m_tip = "Advance one tick (while paused)"},
                {.m_kind = colony::EColonyIntent::set_speed,
                    .m_arg = 1u,
                    .m_key = InputKey::one,
                    .m_description = "ColonySpeed1",
                    .m_label = "1",
                    .m_tip = "Run at 1x speed"},
                {.m_kind = colony::EColonyIntent::set_speed,
                    .m_arg = 2u,
                    .m_key = InputKey::two,
                    .m_description = "ColonySpeed2",
                    .m_label = "2",
                    .m_tip = "Run at 2x speed"},
                {.m_kind = colony::EColonyIntent::set_speed,
                    .m_arg = 3u,
                    .m_key = InputKey::three,
                    .m_description = "ColonySpeed3",
                    .m_label = "3",
                    .m_tip = "Run at 3x speed"},
                {.m_kind = colony::EColonyIntent::set_speed,
                    .m_arg = 4u,
                    .m_key = InputKey::four,
                    .m_description = "ColonySpeed4",
                    .m_label = "4",
                    .m_tip = "Run at 4x speed"},
                {.m_kind = colony::EColonyIntent::regenerate,
                    .m_arg = 0u,
                    .m_key = InputKey::r,
                    .m_description = "ColonyRegenerate",
                    .m_label = "R",
                    .m_tip = "Start a new game and reset the colony (confirm first)"},
                {.m_kind = colony::EColonyIntent::select_tool,
                    .m_arg = static_cast<u32>(colony::EColonyTool::terrain_delete),
                    .m_key = InputKey::g,
                    .m_description = "ColonyDigMode",
                    .m_label = "G",
                    .m_tip = "Select Terrain Delete"},
                {.m_kind = colony::EColonyIntent::toggle_edit_highlight,
                    .m_arg = 0u,
                    .m_key = InputKey::h,
                    .m_description = "ColonyHighlight",
                    .m_label = "H",
                    .m_tip = "Toggle the edit highlight"},
                {// V is free repo-wide: no game, camera (WASD/QE,
                 // arrows, page keys, mouse/wheel, gamepad, modifiers),
                 // or engine mapping binds it (definition only).
                    .m_kind = colony::EColonyIntent::toggle_grid_overlay,
                    .m_arg = 0u,
                    .m_key = InputKey::v,
                    .m_description = "ColonyGridOverlay",
                    .m_label = "V",
                    .m_tip = "Toggle the chunk grid overlay"},
                {.m_kind = colony::EColonyIntent::cancel,
                    .m_arg = 0u,
                    .m_key = InputKey::escape,
                    .m_description = "ColonyCancelGesture",
                    .m_label = "Esc",
                    .m_tip = "Stop following, or cancel the gesture, tool, pin, or Help"},
                {.m_kind = colony::EColonyIntent::select_tool,
                    .m_arg = static_cast<u32>(colony::EColonyTool::inspect),
                    .m_key = InputKey::i,
                    .m_description = "ColonyInspect",
                    .m_label = "I",
                    .m_tip = "Select the inspect tool"},
                {.m_kind = colony::EColonyIntent::open_build_menu,
                    .m_arg = 0u,
                    .m_key = InputKey::b,
                    .m_description = "ColonyBuildMenu",
                    .m_label = "B",
                    .m_tip = "Open the build menu (no placement yet)"},
                {.m_kind = colony::EColonyIntent::find_next,
                    .m_arg = 0u,
                    .m_key = InputKey::f,
                    .m_description = "ColonyFindColonist",
                    .m_label = "F",
                    .m_tip = "Select the next colonist in stable-key order"},
                {.m_kind = colony::EColonyIntent::help,
                    .m_arg = 0u,
                    .m_key = InputKey::f1,
                    .m_description = "ColonyHelp",
                    .m_label = "F1",
                    .m_tip = "Toggle this help window"},
                {.m_kind = colony::EColonyIntent::toggle_performance,
                    .m_arg = 0u,
                    .m_key = InputKey::f3,
                    .m_description = "ColonyPerformance",
                    .m_label = "F3",
                    .m_tip = "Show or hide Performance independently of the tool panel"},
            }};

            for (std::size_t index = 0u; index < bindings.size(); ++index) {
                const Binding &row = bindings[index];
                m_shortcut_rows[index] = colony::ColonyShortcut{
                    .m_kind = row.m_kind, .m_arg = row.m_arg, .m_key = row.m_label, .m_tip = row.m_tip};
                // Keys and buttons share this one dispatch: the callback
                // only translates a physical press into the typed intent.
                bindAction_(
                    index, row.m_description, row.m_key,
                    [this, kind = row.m_kind, arg = row.m_arg](const InputActionEvent &, const InputKey &) {
                        dispatchIntent_(colony::ColonyIntent{.m_arg = arg, .m_kind = kind});
                    });
            }

            // These keys do not overlap the camera mapping; UI still gets first refusal.
            getMainPlayer()->getListener().addInputMapping(
                m_colony_mapping, static_cast<int>(EInputMappingPriority::camera));

            // Arbitration: ImGui capture first (foreground listener consumes),
            // then tool > camera > selection. The tool mapping dispatches before
            // the camera mapping (lower priority number runs first); all tool
            // actions start transparent and only consume while the tool owns the
            // button gesture, retaining suppression through release. Eating
            // mouse_2d freezes camera pan/rotate (mouse_2d rotate included) until
            // the completed event or a dig-mode cancel.
            m_tool_mapping = std::make_unique<InputMapping>("colony_tool_mapping");
            m_actions[kToolPressAction] = std::make_unique<InputAction>(
                "ColonyToolPress", EInputValueType::digital, EInputActionFlags::none);
            m_actions[kToolPressAction]->setStarted([this](const InputActionEvent &, const InputKey &) noexcept {
                acquireToolGesture_(EMouseButton::left);
                // Same press, inspect tool: pin/unpin the picked cell
                // (no-op for dig, which owns the gesture instead).
                observeInspectPress_();
            });
            m_actions[kToolPressAction]->setCompleted([this](const InputActionEvent &, const InputKey &) noexcept {
                completeToolGesture_(EMouseButton::left);
            });
            m_tool_mapping->mapInputKey(
                SharedInputAction(m_actions[kToolPressAction].get()), InputKey::left_mouse_button);

            m_actions[kToolSecondaryAction] = std::make_unique<InputAction>(
                "ColonyToolSecondary", EInputValueType::digital, EInputActionFlags::none);
            m_actions[kToolSecondaryAction]->setStarted([this](const InputActionEvent &, const InputKey &) noexcept {
                acquireToolGesture_(EMouseButton::right);
            });
            m_actions[kToolSecondaryAction]->setCompleted([this](const InputActionEvent &, const InputKey &) noexcept {
                completeToolGesture_(EMouseButton::right);
            });
            m_tool_mapping->mapInputKey(
                SharedInputAction(m_actions[kToolSecondaryAction].get()), InputKey::right_mouse_button);

            m_actions[kToolCursorAction] = std::make_unique<InputAction>(
                "ColonyToolCursor", EInputValueType::axis_2d, EInputActionFlags::none);
            m_actions[kToolCursorAction]->setTriggered(
                [this](const InputActionEvent &event, const InputKey &) noexcept {
                    trackToolCursor_(event.getAxis2DValue().m_absolute);
                });
            m_tool_mapping->mapInputKey(SharedInputAction(m_actions[kToolCursorAction].get()), InputKey::mouse_2d);

            getMainPlayer()->getListener().addInputMapping(
                m_tool_mapping, static_cast<int>(EInputMappingPriority::camera) - 1);

            // The controlled actor owns WASD while gameplay accepts commands.
            // Arrow keys and mouse retain camera navigation. Opposing held keys
            // cancel; completed events remove only their own direction.
            m_control_mapping = std::make_unique<InputMapping>("colony_control_mapping");
            const std::array keys{InputKey::a, InputKey::d, InputKey::w, InputKey::s};
            for (std::size_t index = 0u; index < keys.size(); ++index) {
                auto &action = m_control_actions[index];
                action = std::make_unique<InputAction>("ColonyMove", EInputValueType::digital, EInputActionFlags::none);
                action->setStarted(
                    [this, index](const InputActionEvent &, const InputKey &) noexcept { controlKey_(index, true); });
                action->setCompleted(
                    [this, index](const InputActionEvent &, const InputKey &) noexcept { controlKey_(index, false); });
                m_control_mapping->mapInputKey(SharedInputAction(action.get()), keys[index]);
            }
            getMainPlayer()->getListener().addInputMapping(
                m_control_mapping, static_cast<int>(EInputMappingPriority::camera) - 1);

            // Focus loss cancels the transient gesture only (the accepted
            // queue survives). Ownership: the member owns the callable, the
            // broadcast holds only a view, the handle is reset first in
            // shutdown(). Absent service leaves it unwired.
            if (const safe_ptr<IWindowService> windows = getServices().tryGet<IWindowService>(); windows.isValid()) {
                m_on_window_focused = [this](const Window &, const bool focused) noexcept -> std::error_code {
                    m_window_focused = focused;
                    if (not focused) {
                        ++m_exercise_focus_losses;
                        cancelToolGesture_();
                        clearControlInput_();
                    }
                    return default_value_v;
                };
                m_focus_handle = windows->whenWindowFocused(m_on_window_focused);
                m_on_window_iconified = [this](const Window &, const bool iconified) noexcept -> std::error_code {
                    m_exercise_iconified = iconified;
                    ++m_exercise_iconify_events;
                    return default_value_v;
                };
                m_iconified_handle = windows->whenWindowIconified(m_on_window_iconified);
            }
        }

        [[nodiscard]] bool allowWorkshopEntry_() {
            if (not displayController().pending() and
                not game::displayTrialUnresolved(m_ui_state.m_display.m_confirm)) {
                return true;
            }

            postNotice_("Resolve the display change before opening New Game.", std::errc::operation_in_progress);
            return false;
        }

        /// The single intent dispatch: every keyboard shortcut (the binding
        /// table above) and every panel button, menu item, and section tab
        /// lands here, so button/shortcut parity holds by construction. Not
        /// noexcept: a confirmed regenerate propagates driver failures the
        /// way the old R binding did (sticky, aborting at the next frame's
        /// error check before any further driver use).
        void dispatchIntent_(const colony::ColonyIntent intent) {
            if (intent.m_kind == colony::EColonyIntent::cancel and
                m_tool.m_terrain and
                not (m_pan_controller and m_pan_controller->getFollowTarget())) {
                cancelToolGesture_();
                return;
            }

            if (m_driver) {
                postSessionDelivery_(game::SessionColonyIntent{m_driver->worldGeneration(), intent});
            }
        }

        void applyIntent_(const colony::ColonyIntent intent, const std::optional<TimePoint> delivered = {}) {
            if (not m_driver or m_world_modal) {
                return;
            }

            if (m_display_exercise) {
                ++m_exercise_intent_serial;
                m_exercise_last_intent = intent;
            }

            switch (intent.m_kind) {
                case colony::EColonyIntent::save_world:
                    if (const auto error = requestWorldSave_()) {
                        postDisplayNotice_("World save could not start.", error);
                    }
                    break;

                case colony::EColonyIntent::open_world:
                    if (const auto error = requestWorldOpen_()) {
                        postDisplayNotice_("Saved world could not open.", error);
                    }
                    break;

                case colony::EColonyIntent::open_workshop:
                    if (allowWorkshopEntry_()) {
                        m_workshop_pending = true;
                    }
                    break;
                case colony::EColonyIntent::pause_toggle:
                    clearControlInput_();
                    m_driver->togglePaused();
                    m_simulation_anchor.reset();
                    break;

                case colony::EColonyIntent::step:
                    if (not m_driver->paused()) {
                        postNotice_("Pause to use Step", std::errc::invalid_argument);
                        break;
                    }
                    if (not m_input_error) {
                        m_input_error = m_driver->stepOne();
                    }
                    break;

                case colony::EColonyIntent::set_speed:
                    if (intent.m_arg < 1u or intent.m_arg > 4u) {
                        postNotice_("Speed must be 1x, 2x, 3x, or 4x", std::errc::invalid_argument);
                        break;
                    }
                    if (not m_input_error) {
                        const bool running = delivered and m_simulation_anchor and not m_driver->paused();
                        const TimeSpan elapsed = running ? *delivered - *m_simulation_anchor : TimeSpan{};
                        m_input_error = m_driver->setSpeed(intent.m_arg, elapsed);
                        if (running and not m_input_error) {
                            m_simulation_anchor = delivered;
                        }
                    }
                    break;

                case colony::EColonyIntent::regenerate:
                    if (allowWorkshopEntry_()) {
                        m_workshop_pending = true;
                    }
                    break;

                case colony::EColonyIntent::select_preview:
                    if (intent.m_arg <= static_cast<u32>(EGridDiagnosticMode::initial_matter)) {
                        m_preview_pending = static_cast<EGridDiagnosticMode>(intent.m_arg);
                    }
                    break;

                case colony::EColonyIntent::select_tool:
                    // `none` is a valid dismissal target, not a tool action.
                    if (intent.m_arg <= static_cast<u32>(colony::EColonyTool::terrain_heat)) {
                        selectTool_(static_cast<colony::EColonyTool>(intent.m_arg));
                    }
                    break;

                case colony::EColonyIntent::toggle_edit_highlight: m_show_highlight = not m_show_highlight; break;

                case colony::EColonyIntent::toggle_grid_overlay:
                    // Mirrors the H highlight toggle: a flag flip only. The
                    // debug submission (submitDebugInstances_) reads
                    // m_show_grid and draws the chunk-boundary bands while
                    // it stands; default off.
                    m_show_grid = not m_show_grid;
                    break;

                case colony::EColonyIntent::cancel:
                    // While a popup stood open last frame, Esc belongs to it
                    // (ImGui's NavUpdateCancelRequest closes non-modal
                    // popups; the modal handles its own). A non-modal popup
                    // does NOT raise WantCaptureKeyboard (only an active
                    // widget or a modal does), so without this gate the chain
                    // would also advance - clearing a pin the player never
                    // touched - on the very Esc that just dismissed the menu.
                    if (not m_ui_state.m_popup_visible_last_frame) {
                        cancelIntent_();
                    }
                    break;

                case colony::EColonyIntent::focus_selection:
                    // Two-step from a colonist row's Focus button: the
                    // button parks the row key in the UI state first (the
                    // intent carries no argument), so adopt it through the
                    // same selection path a world click uses, then focus.
                    // The Inspector's Focus button parks no key, so it
                    // keeps focusing whatever is already selected.
                    if (const std::optional<u64> requested = m_ui_state.m_focus_agent) {
                        m_ui_state.m_focus_agent.reset();
                        if (const std::optional<colony::AgentSummary> row = findAgent_(*requested)) {
                            selectAgent_(*row);
                        }
                    }
                    focusSelectedAgent_();
                    break;

                case colony::EColonyIntent::find_next:
                    // F and the panel's Find colonist button: one intent,
                    // one handler. Selection only - it never arms a follow;
                    // the status line names the agent through the same
                    // selectAgent_ path a world click uses.
                    selectNextAgent_();
                    break;

                case colony::EColonyIntent::toggle_performance:
                    m_ui_state.m_performance_open = not m_ui_state.m_performance_open;
                    break;

                case colony::EColonyIntent::open_colony_management:
                    // The management view belongs to Inspect; the menu action
                    // selects that tool instead of showing a tool-less panel.
                    selectTool_(colony::EColonyTool::inspect);
                    m_ui_state.m_colony_open = true;
                    break;

                case colony::EColonyIntent::quit: m_close_requested.store(true, std::memory_order_release); break;

                case colony::EColonyIntent::help: m_ui_state.m_help_open = not m_ui_state.m_help_open; break;

                case colony::EColonyIntent::open_build_menu:
                    // Opens the menu only; the menu rows select the tool and
                    // placement commits on release, so B never places by itself.
                    m_ui_state.m_build_menu_open = true;
                    break;

                case colony::EColonyIntent::toggle_pin: togglePin_(); break;

                case colony::EColonyIntent::dismiss_notice: m_ui_state.m_notice = {}; break;

                case colony::EColonyIntent::toggle_display:
                    // The window's draft is uncommitted scratch: closing
                    // discards it (resynced on the next open). An armed trial
                    // keeps counting while closed; expiry reverts to the
                    // known-good values, which is the safe direction.
                    m_ui_state.m_display_open = not m_ui_state.m_display_open;
                    if (not m_ui_state.m_display_open) {
                        m_ui_state.m_display.m_synced = false;
                    }
                    break;

                case colony::EColonyIntent::display_apply: submitDisplayDraft_(); break;

                case colony::EColonyIntent::display_reset_overrides: submitDisplayReset_(); break;

                case colony::EColonyIntent::display_save: saveDisplayOverlay_(); break;

                case colony::EColonyIntent::display_keep:
                    game::disarmDisplayConfirm(m_ui_state.m_display.m_confirm);
                    m_ui_state.m_display.m_revert_failed = false;
                    postDisplayNotice_("Keeping the new picture settings.", std::error_code{});
                    break;

                case colony::EColonyIntent::display_revert: revertDisplayNow_(); break;

                case colony::EColonyIntent::display_use_monitor_cap: useMonitorCapAsDraft_(); break;

                case colony::EColonyIntent::reset_lighting_post:
                    m_ui_state.m_world_light = game::WorldLightDisplaySettings{};
                    m_ui_state.m_post = game::PostDisplaySettings{};
                    break;

                default:
                    // Future intents get a handler here; never silent.
                    break;
            }
        }

        /// Standing instruction on the status line (shown when no notice is
        /// visible); rewritten only on an actual tool change so a repeated
        /// selection cannot stomp a fresh notice's window.
        [[nodiscard]] static std::error_code currentException_() noexcept {
            try {
                throw;
            } catch (const std::bad_alloc &) {
                hal::fatalExit("allocation-failure");
            } catch (const std::system_error &error) {
                return error.code() ? error.code() : std::make_error_code(std::errc::state_not_recoverable);
            } catch (...) {
                return std::make_error_code(std::errc::state_not_recoverable);
            }
        }

        void retainInputError_(const std::error_code error) noexcept {
            try {
                PPR_RETAIN_ERROR_ON_FAIL(Demo, m_input_error, error);
            } catch (...) {
                // Best-effort diagnostic formatting must not replace the originating
                // failure or terminate this caller-thread reporting boundary.
                if (error and not m_input_error) {
                    m_input_error = error;
                }
                PPR_LOG(
                    Demo, error, "game input failed; diagnostic details unavailable",
                    {{"category", error.category().name()}, {"code", error.value()}});
            }
        }

        void setStatus_(const char *const text) noexcept {
            try {
                m_ui_state.m_instruction = text;
            } catch (...) {
                retainInputError_(currentException_());
                m_ui_state.m_instruction.clear();
            }
        }

        /// Bounded status-line notice: keeps the originating error code for
        /// the muted suffix and expires after colony::kNoticeSeconds. It
        /// never routes through the per-frame frame-message channel (that
        /// one is cleared every frame, so it cannot hold an error the
        /// player has time to read).
        void postNotice_(const char *const text, const std::errc error) noexcept {
            postDisplayNotice_(text, std::make_error_code(error));
        }

        /// Status notice from owned text (dynamic display messages). Same
        /// bounded lifetime as postNotice_; failures carry their code for
        /// the muted suffix, successes state their result.
        void postDisplayNotice_(const std::string_view text, const std::error_code error) noexcept {
            // A rejected user action leaves the game usable. Operational failures
            // that prevent further updates are retained explicitly by the caller.
            m_ui_state.m_notice.m_error = error;
            if (error) {
                try {
                    PPR_LOG(
                        Demo, error, "game action rejected",
                        {{"reason", text}, {"category", error.category().name()}, {"code", error.value()},
                            {"message", error.message()}});
                } catch (...) {
                    // Diagnostic text is best effort; the rejected action's code
                    // and borrowed context remain reportable without allocation.
                    PPR_LOG(
                        Demo, error, "game action rejected; diagnostic details unavailable",
                        {{"reason", text}, {"category", error.category().name()}, {"code", error.value()}});
                }
            }
            try {
                m_ui_state.m_notice.m_text = text;
                m_ui_state.m_notice.m_seconds_left = colony::kNoticeSeconds;
            } catch (...) {
                retainInputError_(currentException_());
                m_ui_state.m_notice.m_text.clear();
                m_ui_state.m_notice.m_seconds_left = 0.0f;
            }
        }

        /// First resolution diagnostic as one bounded notice line. May
        /// allocate; every caller runs inside a try block.
        [[nodiscard]] std::string displayRejectionText_(const config::Diagnostics &diagnostics) {
            std::string text{"Picture change rejected."};
            if (not diagnostics.entries().empty()) {
                const auto &first = diagnostics.entries().front();
                text = first.m_property + ": " + first.m_message;
                if (text.size() > 180u) {
                    text.resize(180u);
                }
            }
            return text;
        }

        /// Apply: validate the draft as one runtime layer, then submit
        /// through requestDisplaySettings. Commit happens on acknowledgement
        /// only; the poll below watches for it. A queued candidate is never
        /// labeled applied. While a trial confirmation is unresolved the
        /// intent is rejected (Keep or Revert first), never silently
        /// dropped and never stacked onto the trial baseline.
        void submitDisplayDraft_() noexcept {
            try {
                colony::ColonyDisplaySession &session = m_ui_state.m_display;
                if (game::displayTrialUnresolved(session.m_confirm)) {
                    postDisplayNotice_(
                        "Confirm the trial picture settings (Keep or Revert) before applying more changes.",
                        std::make_error_code(std::errc::device_or_resource_busy));
                    return;
                }
                if (displayController().pending()) {
                    postDisplayNotice_(
                        "A picture change is already in flight.",
                        std::make_error_code(std::errc::device_or_resource_busy));
                    return;
                }

                const game::DisplayDraft draft = session.m_draft;
                config::Diagnostics diagnostics{};
                // Early rejection against the cached snapshot (stale cache
                // reads as no support, never as a pass); the transaction
                // itself re-enumerates and gates again on submit.
                const DisplayCapabilities no_capabilities{};
                const DisplayCapabilities &capabilities = m_display_has_capabilities ? m_display_capabilities
                                                                                     : no_capabilities;
                auto candidate = game::validateDisplayDraft(
                    displayController().resolved(), draft, capabilities, diagnostics);
                if (not candidate) {
                    // Validation rejected the draft before any native mutation.
                    // Keep the committed picture and let the user correct it.
                    const std::string reason = displayRejectionText_(diagnostics);
                    session.m_last_error = reason;
                    postDisplayNotice_(reason, candidate.error());
                    return;
                }

                const bool vsync_affecting = presentationVsync(candidate->m_value) !=
                                             presentationVsync(displayController().committed());
                const bool window_change = displayWindowChange(candidate->m_value, displayController().committed());
                auto geometry = game::captureDisplayTrialGeometry(
                    window_change, [this] { return displayWindowGeometry(); });
                if (not geometry) {
                    retainInputError_(geometry.error());
                    session.m_last_error = "Picture change failed: cannot capture the current window for Revert.";
                    postDisplayNotice_(session.m_last_error, geometry.error());
                    return;
                }
                session.m_watch_prior = displayController().committed();
                session.m_watch_geometry = std::move(*geometry);

                if (const std::error_code error = requestDisplaySettings(std::move(*candidate), diagnostics)) {
                    retainInputError_(error);
                    const std::string reason = diagnostics.entries().empty() ? error.message()
                                                                             : displayRejectionText_(diagnostics);
                    session.m_last_error = "Picture change failed: " + reason + ".";
                    postDisplayNotice_(session.m_last_error, error);
                    return;
                }

                session.m_watch_ack = true;
                session.m_watch_revert = false;
                session.m_watch_revision = displayController().resolved().m_revision;
                session.m_watch_vsync_affecting = vsync_affecting;
                session.m_watch_window_change = displayWindowChange(
                    displayController().pending()->m_resolved.m_value, session.m_watch_prior);
                session.m_revert_failed = false;
            } catch (...) {
                postDisplayNotice_("Picture change failed.", currentException_());
            }
        }

        /// Reset to startup: submit the lower-precedence baseline (values
        /// and provenance from the resolved invocation) as the candidate,
        /// so acknowledgement removes the runtime assignments instead of
        /// stacking another runtime layer. Gated like Apply while a trial
        /// or transaction is open, but independently of the draft: after an
        /// acknowledgement the draft matches while overrides remain.
        void submitDisplayReset_() noexcept {
            try {
                colony::ColonyDisplaySession &session = m_ui_state.m_display;
                if (game::displayTrialUnresolved(session.m_confirm)) {
                    postDisplayNotice_(
                        "Confirm the trial picture settings (Keep or Revert) before applying more changes.",
                        std::make_error_code(std::errc::device_or_resource_busy));
                    return;
                }
                if (displayController().pending()) {
                    postDisplayNotice_(
                        "A picture change is already in flight.",
                        std::make_error_code(std::errc::device_or_resource_busy));
                    return;
                }
                if (not game::displayHasRuntimeOverrides(displayController().resolved())) {
                    postDisplayNotice_("Picture settings already match the startup values.", std::error_code{});
                    return;
                }

                config::Resolved<DisplaySettings> candidate = game::displayResetCandidate(m_display_baseline);
                auto draft = game::displayDraftFrom(candidate.m_value);
                if (not draft) {
                    postDisplayNotice_("Picture change failed.", draft.error());
                    return;
                }
                const bool vsync_affecting = presentationVsync(candidate.m_value) !=
                                             presentationVsync(displayController().committed());
                const bool window_change = displayWindowChange(candidate.m_value, displayController().committed());
                auto geometry = game::captureDisplayTrialGeometry(
                    window_change, [this] { return displayWindowGeometry(); });
                if (not geometry) {
                    retainInputError_(geometry.error());
                    session.m_last_error = "Picture change failed: cannot capture the current window for Revert.";
                    postDisplayNotice_(session.m_last_error, geometry.error());
                    return;
                }
                session.m_watch_prior = displayController().committed();
                session.m_watch_geometry = std::move(*geometry);

                config::Diagnostics diagnostics{};
                if (const std::error_code error = requestDisplaySettings(std::move(candidate), diagnostics)) {
                    retainInputError_(error);
                    const std::string reason = diagnostics.entries().empty() ? error.message()
                                                                             : displayRejectionText_(diagnostics);
                    session.m_last_error = "Picture change failed: " + reason + ".";
                    postDisplayNotice_(session.m_last_error, error);
                    return;
                }

                session.m_watch_ack = true;
                session.m_watch_revert = false;
                session.m_watch_revision = displayController().resolved().m_revision;
                session.m_watch_vsync_affecting = vsync_affecting;
                session.m_watch_window_change = displayWindowChange(
                    displayController().pending()->m_resolved.m_value, session.m_watch_prior);
                session.m_revert_failed = false;
                session.m_draft = std::move(*draft);
                session.m_synced = true;
            } catch (...) {
                postDisplayNotice_("Picture change failed.", currentException_());
            }
        }

        /// Keep/Revert intent and trial-expiry path: submit the pre-trial
        /// requested policy pinned to the observed pre-trial geometry
        /// through the same transaction path, so explicit sizes restore the
        /// previous window instead of re-requesting "keep current size".
        /// A failed revert is an operational error: sticky notice plus the
        /// persistent window line, never a dismissed notification.
        void revertDisplayNow_() noexcept {
            try {
                colony::ColonyDisplaySession &session = m_ui_state.m_display;
                // Stop time, not the trial: failure retains the submission gate
                // and baseline until Keep or a successful explicit retry.
                session.m_confirm.m_countdown_active = false;
                if (displayController().pending()) {
                    postDisplayNotice_(
                        "A picture change is already in flight.",
                        std::make_error_code(std::errc::device_or_resource_busy));
                    return;
                }
                auto revert = game::displayRevertSettings(session.m_confirm);
                if (not revert) {
                    session.m_revert_failed = true;
                    postDisplayNotice_("Revert failed.", revert.error());
                    return;
                }
                if (game::displaySettingsEqual(*revert, displayController().committed())) {
                    game::disarmDisplayConfirm(session.m_confirm);
                    session.m_revert_failed = false;
                    postDisplayNotice_("Picture settings already match the previous values.", std::error_code{});
                    return;
                }
                config::Diagnostics diagnostics{};
                const DisplayCapabilities no_capabilities{};
                const DisplayCapabilities &capabilities = m_display_has_capabilities ? m_display_capabilities
                                                                                     : no_capabilities;
                auto draft = game::displayDraftFrom(*revert);
                if (not draft) {
                    session.m_revert_failed = true;
                    postDisplayNotice_("Revert failed.", draft.error());
                    return;
                }
                auto candidate = game::validateDisplayDraft(
                    displayController().resolved(), *draft, capabilities, diagnostics);
                if (not candidate) {
                    retainInputError_(candidate.error());
                    session.m_revert_failed = true;
                    session.m_confirm.m_revert_pending = false;
                    const std::string reason = displayRejectionText_(diagnostics);
                    session.m_last_error = reason;
                    session.m_revert_failed = true;
                    session.m_confirm.m_revert_pending = false;
                    postDisplayNotice_(reason, candidate.error());
                    return;
                }
                session.m_watch_prior = displayController().committed();
                session.m_watch_geometry = m_display_has_geometry
                                               ? std::optional<WindowDisplayGeometry>{m_display_geometry}
                                               : std::nullopt;
                if (const std::error_code error = requestDisplaySettings(std::move(*candidate), diagnostics)) {
                    retainInputError_(error);
                    session.m_revert_failed = true;
                    session.m_confirm.m_revert_pending = false;
                    const std::string reason = diagnostics.entries().empty() ? error.message()
                                                                             : displayRejectionText_(diagnostics);
                    session.m_last_error = "Revert failed: " +
                                           reason +
                                           ". The previous picture settings may still be active.";
                    session.m_revert_failed = true;
                    session.m_confirm.m_revert_pending = false;
                    postDisplayNotice_(session.m_last_error, error);
                    return;
                }
                session.m_watch_ack = true;
                session.m_watch_revert = true;
                session.m_watch_revision = displayController().resolved().m_revision;
                session.m_watch_vsync_affecting = false;
                session.m_watch_window_change = false;
                session.m_confirm.m_revert_pending = true;
            } catch (...) {
                m_ui_state.m_display.m_revert_failed = true;
                m_ui_state.m_display.m_confirm.m_revert_pending = false;
                postDisplayNotice_("Revert failed.", currentException_());
            }
        }

        /// "Use N Hz as cap" intent: draft paced mode with the reported
        /// monitor refresh, narrowed to the schema domain edge. Apply still
        /// rejects anything outside [1, 1000] with diagnostics.
        void useMonitorCapAsDraft_() noexcept {
            try {
                const colony::ColonyMonitorView *monitor = nullptr;
                for (const colony::ColonyMonitorView &entry: m_display_monitors) {
                    if (entry.m_primary) {
                        monitor = &entry;
                        break;
                    }
                }
                if (monitor == nullptr and not m_display_monitors.empty()) {
                    monitor = &m_display_monitors.front();
                }
                if (monitor == nullptr or monitor->m_refresh_hz <= 0) {
                    postDisplayNotice_("No monitor refresh reported.", std::make_error_code(std::errc::not_supported));
                    return;
                }
                colony::ColonyDisplaySession &session = m_ui_state.m_display;
                session.m_draft.m_pacing = EFramePacing::paced;
                session.m_draft.m_cap_hz = static_cast<u32>(
                    monitor->m_refresh_hz > 1000 ? 1000 : monitor->m_refresh_hz);
            } catch (...) {
                postDisplayNotice_("Monitor cap failed.", currentException_());
            }
        }

        /// Save intent: write the acknowledged values only. Committed state
        /// publishes on acknowledgement, so it always reflects successful
        /// application — never the draft. Merges over the existing overlay
        /// (unrelated entries preserved; an unreadable file is never
        /// overwritten) through a same-directory temp file plus atomic
        /// replace. Success is claimed only after the rename lands.
        void saveDisplayOverlay_() noexcept {
            try {
                colony::ColonyDisplaySession &session = m_ui_state.m_display;
                std::filesystem::path overlay_path = m_display_overlay_path;
                if (overlay_path.empty()) {
                    auto resolved = game::resolveDisplayOverlayPath();
                    if (not resolved) {
                        session.m_last_error = "Picture settings NOT saved: the program folder is unavailable.";
                        postDisplayNotice_(session.m_last_error, resolved.error());
                        return;
                    }
                    overlay_path = std::move(*resolved);
                }
                // Persistence failure rejects this action without invalidating
                // the live picture or stopping further game updates.
                PPR_LOG(Demo, info, "saving display overlay", {{"path", overlay_path.string()}});
                config::Diagnostics diagnostics{};
                config::Document existing{};
                {
                    auto prior = game::readOverlayBytes(overlay_path, diagnostics);
                    if (not prior) {
                        session.m_last_error = "Picture settings NOT saved: the existing file is unreadable, "
                                               "refusing to overwrite it.";
                        postDisplayNotice_(session.m_last_error, prior.error());
                        return;
                    }
                    if (prior->has_value()) {
                        auto decoded = config::decode(**prior, overlay_path.string(), diagnostics);
                        if (not decoded) {
                            session.m_last_error = "Picture settings NOT saved: the existing file is unreadable, "
                                                   "refusing to overwrite it.";
                            postDisplayNotice_(session.m_last_error, decoded.error());
                            return;
                        }
                        existing = std::move(*decoded);
                    }
                }
                auto merged = game::buildDisplayOverlayDocument(existing, displayController().committed());
                if (not merged) {
                    session.m_last_error = "Picture settings NOT saved: " + merged.error().message() + ".";
                    postDisplayNotice_(session.m_last_error, merged.error());
                    return;
                }
                auto merged_lighting = game::buildLightingPostOverlayDocument(
                    *merged, m_ui_state.m_world_light, game::PixelDisplaySettings{m_ui_state.m_pixel_scale},
                    m_ui_state.m_post);
                if (not merged_lighting) {
                    session.m_last_error = "Picture settings NOT saved: " + merged_lighting.error().message() + ".";
                    postDisplayNotice_(session.m_last_error, merged_lighting.error());
                    return;
                }
                auto bytes = game::encodeDisplayOverlay(*merged_lighting);
                if (not bytes) {
                    session.m_last_error = "Picture settings NOT saved: " + bytes.error().message() + ".";
                    postDisplayNotice_(session.m_last_error, bytes.error());
                    return;
                }
                if (const std::error_code error = game::writeFileAtomically(overlay_path, *bytes)) {
                    session.m_last_error = "Picture settings NOT saved: " + error.message() + ".";
                    postDisplayNotice_(session.m_last_error, error);
                    return;
                }
                session.m_last_error.clear();
                if (game::displayDraftMatches(session.m_draft, displayController().committed())) {
                    postDisplayNotice_(
                        "Picture settings saved. "
                        "Command line and environment entries still take priority on next launch.",
                        std::error_code{});
                } else {
                    postDisplayNotice_(
                        "Saved the applied picture settings; open edits were not included. "
                        "Command line and environment entries still take priority.",
                        std::error_code{});
                }
            } catch (...) {
                postDisplayNotice_("Picture settings NOT saved.", currentException_());
            }
        }

        /// Monitor telemetry cache for the Display window (primary name,
        /// mode, refresh; fullscreen state). Publish only complete replacements.
        [[nodiscard]] std::error_code refreshDisplayMonitors_() noexcept {
            m_display_monitor_age = 0.0f;
            const auto unavailable = [this](const std::error_code error) noexcept {
                m_display_has_capabilities = false;
                m_display_has_geometry = false;
                m_display_capabilities_error = error;
                m_display_monitors.clear();
                m_display_fullscreen = false;
                m_display_fullscreen_monitor.clear();
                return error;
            };
            try {
                const safe_ptr<IWindowService> windows = getServices().tryGet<IWindowService>();
                if (not windows.isValid()) {
                    return unavailable(std::make_error_code(std::errc::not_connected));
                }
                Array<colony::ColonyMonitorView> fresh{};
                const std::error_code enumeration_error = windows->enumerateMonitors(
                    [&](const SharedMonitor &monitor) -> std::error_code {
                        if (not monitor.isValid() or fresh.size() >= 8u) {
                            return {};
                        }
                        const VideoMode &mode = monitor->m_video_mode;
                        fresh.push_back(
                            colony::ColonyMonitorView{
                                .m_name = monitor->m_name,
                                .m_width = mode.m_resolution.x,
                                .m_height = mode.m_resolution.y,
                                .m_refresh_hz = mode.m_refresh_rate,
                                .m_primary = monitor->m_primary_monitor,
                                .m_identity = monitor->m_identity,
                            });
                        return {};
                    });
                if (enumeration_error) {
                    return unavailable(enumeration_error);
                }
                auto capabilities = displayCapabilities();
                if (not capabilities) {
                    return unavailable(capabilities.error());
                }
                auto geometry = displayWindowGeometry();
                bool is_fullscreen = false;
                std::string fullscreen_monitor{};
                const SharedWindow &main_window = windows->getMainWindow();
                if (main_window.isValid()) {
                    const SharedMonitor fullscreen = windows->getWindowFullscreenMonitor(*main_window);
                    if (fullscreen.isValid()) {
                        fullscreen_monitor = fullscreen->m_name;
                        is_fullscreen = true;
                    }
                }
                m_display_monitors = std::move(fresh);
                m_display_capabilities = std::move(*capabilities);
                m_display_has_capabilities = true;
                m_display_capabilities_error = {};
                m_display_has_geometry = geometry.has_value();
                if (geometry) {
                    m_display_geometry = std::move(*geometry);
                }
                m_display_fullscreen_monitor = std::move(fullscreen_monitor);
                m_display_fullscreen = is_fullscreen;
                return {};
            } catch (...) {
                return unavailable(currentException_());
            }
        }

        /// Once-a-frame display watch: detect the acknowledgement of one
        /// submitted change (the resolved revision moves on ack only),
        /// surface failures with their code, arm the Keep/Revert trial after
        /// an acknowledged presentation change, tick the trial by this
        /// frame's post-acknowledgement delta only (the arming poll holds
        /// its delta, so a delayed acknowledgement cannot expire instantly),
        /// and expire it into a revert through the same path. Operational
        /// failures return through update without consuming unfinished watches.
        [[nodiscard]] std::error_code pollDisplaySession_(const float dt_seconds) noexcept {
            try {
                if (m_ui_state.m_display_open) {
                    m_display_monitor_age += dt_seconds;
                    if (m_display_monitor_age >= game::kDisplayMonitorRefreshSeconds) {
                        if (const std::error_code error = refreshDisplayMonitors_()) {
                            retainInputError_(error);
                            return m_input_error;
                        }
                    }
                }
                colony::ColonyDisplaySession &session = m_ui_state.m_display;
                bool armed_this_poll = false;
                if (session.m_watch_ack and not displayController().pending()) {
                    if (displayController().resolved().m_revision != session.m_watch_revision) {
                        auto draft = game::displayDraftFrom(displayController().committed());
                        if (not draft) {
                            retainInputError_(draft.error());
                            return m_input_error;
                        }
                        session.m_last_error.clear();
                        session.m_draft = std::move(*draft);
                        session.m_synced = true;
                        if (session.m_watch_revert) {
                            session.m_watch_revert = false;
                            session.m_revert_failed = false;
                            game::disarmDisplayConfirm(session.m_confirm);
                            postDisplayNotice_("Picture settings reverted.", std::error_code{});
                        } else if (session.m_watch_vsync_affecting or session.m_watch_window_change) {
                            game::armDisplayConfirmOwned(
                                session.m_confirm, std::move(session.m_watch_prior),
                                std::move(session.m_watch_geometry));
                            armed_this_poll = true;
                            postDisplayNotice_(
                                "Picture settings applied. Keep or Revert them in the Display window.",
                                std::error_code{});
                        } else {
                            postDisplayNotice_("Picture settings applied.", std::error_code{});
                        }
                    } else {
                        session.m_last_error.clear();
                        std::error_code error = displayController().transactionError();
                        if (not error) {
                            error = std::make_error_code(std::errc::operation_canceled);
                        }
                        retainInputError_(error);
                        if (session.m_watch_revert) {
                            session.m_confirm.m_revert_pending = false;
                            session.m_revert_failed = true;
                            session.m_last_error = "Revert failed: " +
                                                   error.message() +
                                                   ". The previous picture settings may still be active.";
                        } else {
                            session.m_last_error = "Picture change failed: " + error.message() + ".";
                        }
                        postDisplayNotice_(session.m_last_error, error);
                    }
                    session.m_watch_ack = false;
                    session.m_watch_revert = false;
                }
                if (game::tickDisplayConfirmPoll(session.m_confirm, dt_seconds, armed_this_poll)) {
                    revertDisplayNow_();
                }
                return m_input_error;
            } catch (...) {
                retainInputError_(currentException_());
                m_ui_state.m_notice.m_text.clear();
                m_ui_state.m_notice.m_seconds_left = 0.0f;
                return m_input_error;
            }
        }

        /// Display teardown: disarm the trial and drop the watch. A
        /// submitted-but-unacked change settles through the normal lane
        /// drain in super shutdown; this session starts nothing new here.
        void cancelDisplaySession_() noexcept {
            game::disarmDisplayConfirm(m_ui_state.m_display.m_confirm);
            m_ui_state.m_display.m_watch_ack = false;
            m_ui_state.m_display.m_watch_revert = false;
            m_ui_state.m_display_open = false;
        }

        // ------------------------------------------------------------------
        // permanent display exercise host
        // ------------------------------------------------------------------

        /// One production-action turn: copy a value-only observation, advance
        /// the driver, then dispatch the returned typed intent through the same
        /// handler the panel uses. No callback borrowing the observation leaves
        /// this call.
        [[nodiscard]] std::error_code advanceDisplayExercise_(const TimePoint now) {
            if (not m_display_exercise) {
                return {};
            }

            if (m_exercise_terrain_toolbar and
                not isExitRequested() and
                not m_close_requested.load(std::memory_order_acquire)) {
                advanceTerrainToolbarProbe_(*m_exercise_terrain_toolbar);
            }

            if (m_exercise_terrain_surface and
                not isExitRequested() and
                not m_close_requested.load(std::memory_order_acquire)) {
                advanceTerrainSurfaceProbe_(*m_exercise_terrain_surface);
            }

            if (m_exercise_terrain_replay and
                not isExitRequested() and
                not m_close_requested.load(std::memory_order_acquire)) {
                advanceTerrainReplayProbe_(*m_exercise_terrain_replay);
            }

            refreshExerciseIdentity_();
            const game::DisplayExerciseObservation observation = buildDisplayExerciseObservation_();
            auto action = m_display_exercise->advance(observation, now);
            PPR_RETURN_ERROR_ON_FAIL(Demo, action);
            if (action and action->has_value()) {
                executeDisplayExerciseAction_(**action);
            }
            return {};
        }

        [[nodiscard]] const colony::UiExerciseItem *exerciseItem_(const std::string_view name) const {
            const auto &items = m_exercise_ui.m_items;
            const auto item = std::ranges::find(items, name, &colony::UiExerciseItem::m_name);
            return item == items.end() ? nullptr : std::addressof(*item);
        }

        void failTerrainToolbarProbe_(TerrainToolbarProbe &probe, std::string reason) {
            probe.m_step = ETerrainToolbarStep::failed;
            m_exercise_action_error = std::make_error_code(std::errc::state_not_recoverable);
            m_exercise_action_message = std::move(reason);
        }

        void advanceTerrainToolbarProbe_(TerrainToolbarProbe &probe) {
            if (m_exercise_ui.m_frame <= probe.m_ui_frame or probe.m_step >= ETerrainToolbarStep::complete) {
                return;
            }

            if (probe.m_pointer >= EExercisePointerStep::settle) {
                settleTerrainToolbarClick_(probe);
                return;
            }

            const auto *const rail = exerciseItem_("terrain_rail");
            const auto *const delete_tool = exerciseItem_("terrain_tool_delete");
            if (rail and rail->m_selected and not m_workshop_open) {
                constexpr std::array names{"terrain_tool_add", "terrain_tool_delete", "terrain_tool_heat"};
                for (std::size_t index = 0u; index < names.size(); ++index) {
                    if (const auto *const item = exerciseItem_(names[index])) {
                        if (probe.m_tool_ids[index] != 0u and probe.m_tool_ids[index] != item->m_id) {
                            failTerrainToolbarProbe_(probe, "terrain tool ID changed");
                            return;
                        }

                        if (probe.m_tool_ids[index] == 0u) {
                            probe.m_evidence += std::format(
                                "tool item={} id={} selected={} enabled={} hover={} active={}\n", item->m_name,
                                item->m_id, item->m_selected, item->m_enabled, item->m_hovered, item->m_active);
                        }

                        probe.m_tool_ids[index] = item->m_id;
                    }
                }
            }

            if (probe.m_step == ETerrainToolbarStep::presented) {
                if (m_workshop_open or not m_world_frame_presented or not probe.m_c_frame or not rail) {
                    return;
                }

                if (std::ranges::any_of(probe.m_tool_ids, [](const u32 id) { return id == 0u; }) or
                    not probe.m_disabled_observed or
                    rail->m_id != probe.m_rail_id or
                    not rail->m_selected or
                    not delete_tool or
                    not delete_tool->m_selected) {
                    failTerrainToolbarProbe_(
                        probe, "missing disabled transition or Terrain selection was not restored");
                    return;
                }

                probe.m_evidence += std::format(
                    "returned rail={} delete={} ui={} world={} C_frame={} C_fence={} B_serial={} B_fence={} boundary={}\n",
                    rail->m_id, delete_tool->m_id, m_exercise_ui.m_frame, probe.m_world.m_world_generation,
                    probe.m_c_frame, probe.m_c_fence, probe.m_b_serial, probe.m_b_fence,
                    probe.m_boundary ? probe.m_boundary->m_released_sequence : 0u);
                probe.m_step = ETerrainToolbarStep::complete;
                return;
            }

            const colony::UiExerciseItem *target = nullptr;
            switch (probe.m_step) {
                case ETerrainToolbarStep::rail:
                    if (not m_world_frame_presented or m_exercise_presented_world.m_world_generation == 0u) {
                        return;
                    }

                    if (not rail) {
                        failTerrainToolbarProbe_(probe, "toolbar item absent");
                        return;
                    }

                    probe.m_rail_id = rail->m_id;
                    probe.m_world = m_exercise_presented_world;
                    target = rail;
                    break;

                case ETerrainToolbarStep::delete_tool:
                    if (rail and rail->m_selected) {
                        target = delete_tool;
                    }
                    break;

                case ETerrainToolbarStep::workspace:
                    if (delete_tool and delete_tool->m_selected) {
                        target = exerciseItem_("game_workspace");
                    }
                    break;

                case ETerrainToolbarStep::edit_terrain:
                    target = exerciseItem_("workspace_edit_terrain");
                    if (target and not target->m_enabled and not probe.m_disabled_observed) {
                        if (target->m_disabled_reason.empty()) {
                            failTerrainToolbarProbe_(probe, "disabled Workspace action had no reason");
                            return;
                        }

                        probe.m_disabled_observed = true;
                        probe.m_evidence += std::format(
                            "disabled item={} id={} ui={} rect=({},{})-({},{}) reason={}\n", target->m_name,
                            target->m_id, target->m_frame, target->m_min.x, target->m_min.y, target->m_max.x,
                            target->m_max.y, target->m_disabled_reason);
                    }
                    break;

                case ETerrainToolbarStep::presented:
                case ETerrainToolbarStep::complete:
                case ETerrainToolbarStep::failed: return;
            }

            if (target and target->m_enabled) {
                advanceTerrainToolbarClick_(probe, *target);
            }
        }

        void settleTerrainToolbarClick_(TerrainToolbarProbe &probe) {
            const u32 frame = m_exercise_ui.m_frame;
            if (probe.m_pointer == EExercisePointerStep::settle) {
                if (m_exercise_ui.m_primary_down) {
                    if (++probe.m_settle_waits > 3u) {
                        failTerrainToolbarProbe_(probe, "native toolbar mouse-up did not settle");
                    }

                    probe.m_ui_frame = frame;
                    return;
                }

                probe.m_release_seen_ui = frame;
                probe.m_pointer = EExercisePointerStep::acknowledge;
                probe.m_ui_frame = frame;
                probe.m_settle_waits = 0u;
                probe.m_evidence += std::format(
                    "click_release_seen id={} release_queued_ui={} release_seen_ui={} extra_ui_frame_required=true\n",
                    probe.m_item_id, probe.m_release_ui, frame);
                return;
            }

            const auto &intent = m_exercise_last_intent;
            const bool workshop = probe.m_step == ETerrainToolbarStep::edit_terrain;
            const bool tool = probe.m_step == ETerrainToolbarStep::rail or
                              probe.m_step == ETerrainToolbarStep::delete_tool;
            const u64 serial = workshop ? m_exercise_edit_terrain_intents : m_exercise_intent_serial;
            if (probe.m_intent_seen_ui == 0u) {
                ++probe.m_settle_waits;
                const bool matched = serial > probe.m_intent_before and
                                     (workshop or
                                         (tool and
                                             intent.m_kind == colony::EColonyIntent::select_tool and
                                             intent.m_arg == probe.m_expected_arg) or
                                         (not tool and intent.m_kind == colony::EColonyIntent::open_workshop));
                if (matched) {
                    probe.m_intent_seen_ui = frame;
                    probe.m_intent_seen_serial = serial;
                    probe.m_selection_waits = 0u;
                }

                probe.m_evidence += std::format(
                    "click_ack id={} release_queued_ui={} release_seen_ui={} ack_ui={} intent_before={} "
                    "intent_after={} intent_source={} intent_kind={} intent_arg={} expected_arg={} "
                    "intent_matched={} settle_waits={} intent_wait_limit={} intent_seen_ui={} "
                    "extra_ui_frame_required=true acknowledged=false\n",
                    probe.m_item_id, probe.m_release_ui, probe.m_release_seen_ui, frame, probe.m_intent_before, serial,
                    workshop ? "workshop" : "colony",
                    workshop ? static_cast<u32>(colony::EWorkshopIntent::edit_terrain)
                             : static_cast<u32>(intent.m_kind),
                    workshop ? 0u : intent.m_arg, probe.m_expected_arg, matched, probe.m_settle_waits,
                    kTerrainIntentWaitFrames, probe.m_intent_seen_ui);
                if (not matched and probe.m_settle_waits >= kTerrainIntentWaitFrames) {
                    failTerrainToolbarProbe_(probe, "native toolbar click did not produce its settled intent");
                }

                probe.m_ui_frame = frame;
                return;
            }

            const auto *const item = tool ? exerciseItem_(
                                                probe.m_step == ETerrainToolbarStep::rail ? "terrain_rail"
                                                                                          : "terrain_tool_delete")
                                          : nullptr;
            const bool acknowledged = frame > probe.m_intent_seen_ui and
                                      (not tool or (item and
                                                       item->m_id == probe.m_item_id and
                                                       item->m_selected and
                                                       static_cast<u32>(m_ui_state.m_tool) == probe.m_expected_arg));
            ++probe.m_selection_waits;
            probe.m_evidence += std::format(
                "click_selection_ack id={} intent_before={} intent_seen_serial={} intent_after={} "
                "intent_seen_ui={} selection_ui={} settle_waits={} selection_waits={} selection_wait_limit={} "
                "selected={} acknowledged={}\n",
                probe.m_item_id, probe.m_intent_before, probe.m_intent_seen_serial, serial, probe.m_intent_seen_ui,
                frame, probe.m_settle_waits, probe.m_selection_waits, kTerrainSelectionWaitFrames,
                item and item->m_selected, acknowledged);
            if (not acknowledged) {
                if (probe.m_selection_waits >= kTerrainSelectionWaitFrames) {
                    failTerrainToolbarProbe_(probe, "matching native toolbar intent did not settle into selection");
                }

                probe.m_ui_frame = frame;
                return;
            }

            probe.m_pointer = EExercisePointerStep::move;
            probe.m_step = static_cast<ETerrainToolbarStep>(static_cast<u8>(probe.m_step) + 1u);
            probe.m_ui_frame = frame;
        }

        void advanceTerrainToolbarClick_(TerrainToolbarProbe &probe, const colony::UiExerciseItem &target) {
            probe.m_ui_frame = m_exercise_ui.m_frame;
            const auto viewport = getMainViewport();
            const auto context = getMainInputContext();
            const auto inputs = getPlatform().getInputService();
            if (not viewport or not context or not inputs) {
                failTerrainToolbarProbe_(probe, "main window input service unavailable");
                return;
            }

            const Window &window = viewport->getWindow();
            if (not window.m_focused or window.m_iconified) {
                return;
            }

            const float2 point = (target.m_min + target.m_max) * 0.5f;
            const char *event_name{};
            ExerciseWindowInput event{};
            switch (probe.m_pointer) {
                case EExercisePointerStep::move:
                    probe.m_hover_retries = 0u;
                    probe.m_active_waits = 0u;
                    probe.m_settle_waits = 0u;
                    probe.m_release_seen_ui = 0u;
                    probe.m_intent_seen_ui = 0u;
                    probe.m_intent_seen_serial = 0u;
                    probe.m_selection_waits = 0u;
                    probe.m_intent_before = probe.m_step == ETerrainToolbarStep::edit_terrain
                                                ? m_exercise_edit_terrain_intents
                                                : m_exercise_intent_serial;
                    probe.m_expected_arg = probe.m_step == ETerrainToolbarStep::rail
                                               ? static_cast<u32>(m_ui_state.m_terrain_tool)
                                           : probe.m_step == ETerrainToolbarStep::delete_tool
                                               ? static_cast<u32>(colony::EColonyTool::terrain_delete)
                                               : 0u;
                    event = ExercisePointerMove{point};
                    event_name = "move";
                    break;

                case EExercisePointerStep::down:
                    if (target.m_id != probe.m_item_id) {
                        failTerrainToolbarProbe_(probe, "native toolbar item ID changed before mouse-down");
                        return;
                    }

                    if (m_exercise_ui.m_hovered != target.m_id) {
                        if (++probe.m_hover_retries > 3u) {
                            failTerrainToolbarProbe_(probe, "native hover did not reach " + target.m_name);
                            return;
                        }

                        event = ExercisePointerMove{point};
                        event_name = "hover_retry";
                        break;
                    }

                    event = ExercisePrimaryButton{true};
                    event_name = "down";
                    break;

                case EExercisePointerStep::up:
                    if (not m_exercise_ui.m_primary_down or
                        m_exercise_ui.m_active != probe.m_item_id or
                        target.m_id != probe.m_item_id) {
                        if (target.m_id == probe.m_item_id and ++probe.m_active_waits <= 3u) {
                            probe.m_evidence += std::format(
                                "mouse_down_wait item={} ui={} active={} expected_id={} primary_down={} wait={}\n",
                                target.m_name, m_exercise_ui.m_frame, m_exercise_ui.m_active, probe.m_item_id,
                                m_exercise_ui.m_primary_down, probe.m_active_waits);
                            probe.m_ui_frame = m_exercise_ui.m_frame;
                            return;
                        }

                        // Balance the native button even if the click failed.
                        const std::array release{ExerciseWindowInput{ExercisePrimaryButton{false}}};
                        const auto error = inputs->queueExerciseWindowInput(window, *context, release);
                        failTerrainToolbarProbe_(
                            probe, error ? error.message() : "native active ID did not reach " + target.m_name);
                        return;
                    }

                    event = ExercisePrimaryButton{false};
                    event_name = "up";
                    break;

                case EExercisePointerStep::settle:
                case EExercisePointerStep::acknowledge: return;
            }

            const std::array events{event};
            const auto error = inputs->queueExerciseWindowInput(window, *context, events);
            if (error == std::errc::resource_unavailable_try_again) {
                return;
            }

            if (error) {
                failTerrainToolbarProbe_(probe, "could not queue native exercise input: " + error.message());
                return;
            }

            probe.m_evidence += std::format(
                "{} item={} id={} ui={} rect=({},{})-({},{}) hover={} active={} nav={} popup={} hover_retries={}\n",
                event_name, target.m_name, target.m_id, target.m_frame, target.m_min.x, target.m_min.y, target.m_max.x,
                target.m_max.y, m_exercise_ui.m_hovered, m_exercise_ui.m_active, m_exercise_ui.m_nav,
                m_exercise_ui.m_popup, probe.m_hover_retries);
            probe.m_ui_frame = target.m_frame;
            probe.m_item_id = target.m_id;
            if (probe.m_pointer == EExercisePointerStep::up) {
                probe.m_release_ui = target.m_frame;
                probe.m_pointer = EExercisePointerStep::settle;
            } else if (probe.m_pointer == EExercisePointerStep::move or m_exercise_ui.m_hovered == target.m_id) {
                probe.m_pointer = static_cast<EExercisePointerStep>(static_cast<u8>(probe.m_pointer) + 1u);
            }
        }

        // ------------------------------------------------------------------
        // native terrain surface exercise
        // ------------------------------------------------------------------

        void failTerrainSurface_(TerrainSurfaceProbe &probe, const std::string_view reason) {
            probe.m_failed = true;
            m_exercise_action_error = std::make_error_code(std::errc::state_not_recoverable);
            m_exercise_action_message = std::string{reason};

            // Balance every input this probe can hold, including a failed
            // numeric edit. This is native input, not a driver-side release.
            const auto viewport = getMainViewport();
            const auto context = getMainInputContext();
            const auto inputs = getPlatform().getInputService();
            if (viewport and context and inputs) {
                const std::array<ExerciseWindowInput, 6u> events{
                    ExerciseMouseButton{false, EExerciseMouseButton::left},
                    ExerciseMouseButton{false, EExerciseMouseButton::right},
                    ExerciseKey{EKeyboardKey::left_control, false}, ExerciseKey{EKeyboardKey::a, false},
                    ExerciseKey{EKeyboardKey::enter, false}, ExerciseKey{EKeyboardKey::escape, false}};
                const auto error = inputs->queueExerciseWindowInput(viewport->getWindow(), *context, events);
                if (error) {
                    probe.m_evidence += "input cleanup failed: " + error.message() + "\n";
                }
            }
        }

        [[nodiscard]] bool queueTerrainSurface_(
            TerrainSurfaceProbe &probe, const std::span<const ExerciseWindowInput> events) {
            const auto viewport = getMainViewport();
            const auto context = getMainInputContext();
            const auto inputs = getPlatform().getInputService();
            if (not viewport or not context or not inputs) {
                failTerrainSurface_(probe, "main window input service unavailable");
                return false;
            }

            const auto error = inputs->queueExerciseWindowInput(viewport->getWindow(), *context, events);
            if (error == std::errc::resource_unavailable_try_again) {
                return false;
            }

            if (error) {
                failTerrainSurface_(probe, "native surface input: " + error.message());
                return false;
            }

            probe.m_ui_frame = m_exercise_ui.m_frame;
            for (const auto &event: events) {
                std::visit(
                    [&](const auto &input) {
                        using T = std::remove_cvref_t<decltype(input)>;
                        if constexpr (std::is_same_v<T, ExercisePointerMove>) {
                            probe.m_evidence += std::format(
                                "input ui={} move=({},{})\n", probe.m_ui_frame, input.m_client.x, input.m_client.y);
                        } else if constexpr (std::is_same_v<T, ExerciseMouseButton>) {
                            probe.m_evidence += std::format(
                                "input ui={} button={} pressed={}\n", probe.m_ui_frame,
                                static_cast<u32>(input.m_button), input.m_pressed);
                        } else if constexpr (std::is_same_v<T, ExerciseKey>) {
                            probe.m_evidence += std::format(
                                "input ui={} key={} pressed={}\n", probe.m_ui_frame, static_cast<u32>(input.m_key),
                                input.m_pressed);
                        } else {
                            probe.m_evidence += std::format(
                                "input ui={} character={}\n", probe.m_ui_frame, static_cast<u32>(input.m_codepoint));
                        }
                    },
                    event);
            }

            return true;
        }

        [[nodiscard]] bool advanceTerrainWorldPress_(
            TerrainSurfaceProbe &probe, const float2 client, const EExerciseMouseButton button,
            const std::string_view name) {
            auto &start = probe.m_world_press;
            const u32 frame = m_exercise_ui.m_frame;
            probe.m_ui_frame = frame;
            const auto ui = getServices().tryGet<IUIService>();
            if (not ui) {
                failTerrainSurface_(probe, "world press UI capture service unavailable");
                return false;
            }

            const bool captured = ui->hasMouseCaptureUnlessPopupClose();
            const bool clear = m_exercise_ui.m_active == 0u and
                               m_exercise_ui.m_popup == 0u and
                               not m_exercise_ui.m_primary_down;
            const auto writer = m_driver->terrainBrushObservation();
            const auto target_pick = pickTerrainPoint_(client);
            const auto cursor_pick = pickTerrainPoint_(m_tool.m_cursor_client);
            const bool same_pick = target_pick and
                                   cursor_pick and
                                   std::nearbyint(target_pick->m_x * 256.0) ==
                                       std::nearbyint(cursor_pick->m_x * 256.0) and
                                   std::nearbyint(target_pick->m_y * 256.0) == std::nearbyint(cursor_pick->m_y * 256.0);

            const auto record = [&](const std::string_view phase, const u32 limit) {
                const auto describe = [](const std::optional<colony::TerrainBrushPoint> &point) {
                    return point ? std::format("({},{})", point->m_x, point->m_y) : std::string{"null"};
                };
                const bool press_observed = start.m_attempts != 0u and
                                            m_exercise_press_pick.m_serial > start.m_pick_before;
                probe.m_evidence += std::format(
                    "world_press name={} phase={} ui={} active={} popup={} primary_down={} ui_mouse_capture={} "
                    "game_held={} waits={} wait_limit={} clear_frames={} attempts={} max_attempts=2 "
                    "held_stroke={} queued_bends={} move_ui={} press_ui={} retry_release_ui={} "
                    "target_client=({},{}) target_pick_valid={} target_pick_native={} "
                    "game_cursor=({},{}) cursor_pick_valid={} cursor_pick_native={} cursor_pick_matches_target={} "
                    "press_pick_before={} press_pick_serial={} press_pick_observed={} press_pick_valid={} "
                    "picked_native={} actual_press_client={} actual_press_pick_ui={}\n",
                    name, phase, frame, m_exercise_ui.m_active, m_exercise_ui.m_popup, m_exercise_ui.m_primary_down,
                    captured, m_tool.m_held, start.m_waits, limit, start.m_clear_frames, start.m_attempts,
                    writer.m_held_stroke, writer.m_queued_bends, start.m_move_ui, start.m_press_ui, start.m_release_ui,
                    client.x, client.y, target_pick.has_value(), describe(target_pick), m_tool.m_cursor_client.x,
                    m_tool.m_cursor_client.y, cursor_pick.has_value(), describe(cursor_pick), same_pick,
                    start.m_pick_before, m_exercise_press_pick.m_serial, press_observed,
                    press_observed and m_exercise_press_pick.m_point.has_value(),
                    press_observed ? describe(m_exercise_press_pick.m_point) : "unobserved",
                    press_observed
                        ? std::format("({},{})", m_exercise_press_pick.m_client.x, m_exercise_press_pick.m_client.y)
                        : "unobserved",
                    press_observed ? m_exercise_press_pick.m_ui_frame : 0u);
            };

            const auto move = [&] {
                const std::array events{ExerciseWindowInput{ExercisePointerMove{client}}};
                if (queueTerrainSurface_(probe, events)) {
                    start.m_move_ui = frame;
                    start.m_phase = EExerciseWorldPress::clear_before_press;
                    start.m_waits = 0u;
                    start.m_clear_frames = 0u;
                }
            };

            switch (start.m_phase) {
                case EExerciseWorldPress::clear_before_move:
                    ++start.m_waits;
                    record("clear_before_move", kTerrainWorldSettleFrames);

                    if (not target_pick) {
                        failTerrainSurface_(
                            probe, "fixture_precondition_unmet=production pick failed at the world target");
                    } else if (clear and not m_tool.m_held) {
                        move();
                    } else if (start.m_waits >= kTerrainWorldSettleFrames) {
                        probe.m_evidence += terrainWriterObservation_();
                        failTerrainSurface_(probe, "world move blocked by uncleared UI active/popup/button state");
                    }
                    return false;

                case EExerciseWorldPress::clear_before_press: {
                    ++start.m_waits;
                    start.m_clear_frames = clear and not captured and not m_tool.m_held ? start.m_clear_frames + 1u
                                                                                        : 0u;
                    record("clear_before_press", kTerrainWorldSettleFrames);

                    if (start.m_clear_frames >= 2u) {
                        const auto size = getMainViewport()->getWindow().m_window_size;
                        const float2 extent{static_cast<float>(size.x), static_cast<float>(size.y)};
                        const std::array offsets{
                            float2{4.0f, 0.0f}, float2{-4.0f, 0.0f}, float2{0.0f, 4.0f}, float2{0.0f, -4.0f}};
                        std::optional<float2> auxiliary{};
                        for (const auto &offset: offsets) {
                            const float2 candidate = client + offset;
                            if (candidate.x >= 0.0f and
                                candidate.y >= 0.0f and
                                candidate.x < extent.x and
                                candidate.y < extent.y and
                                game::ui::isWorldPoint(candidate, extent, m_ui_chrome) and
                                pickTerrainPoint_(candidate)) {
                                auxiliary = candidate;
                                break;
                            }
                        }

                        if (not auxiliary) {
                            failTerrainSurface_(
                                probe,
                                "fixture_precondition_unmet=no pickable client point for cursor synchronization");
                            return false;
                        }

                        // The first world move can be consumed by the UI. A
                        // distinct, unheld move and return produces real axis
                        // events after capture has cleared (duplicates do not).
                        const std::array<ExerciseWindowInput, 2u> events{
                            ExercisePointerMove{*auxiliary}, ExercisePointerMove{client}};
                        if (queueTerrainSurface_(probe, events)) {
                            probe.m_evidence += std::format(
                                "world_cursor_sync name={} ui={} auxiliary_client=({},{}) target_client=({},{}) "
                                "game_held=false\n",
                                name, frame, auxiliary->x, auxiliary->y, client.x, client.y);
                            start.m_phase = EExerciseWorldPress::synchronize_cursor;
                            start.m_waits = 0u;
                            start.m_clear_frames = 0u;
                        }
                    } else if (start.m_waits >= kTerrainWorldSettleFrames) {
                        probe.m_evidence += terrainWriterObservation_();
                        failTerrainSurface_(probe, "world press blocked by lingering UI mouse capture");
                    }
                    return false;
                }

                case EExerciseWorldPress::synchronize_cursor: {
                    ++start.m_waits;
                    start.m_clear_frames = clear and not captured and not m_tool.m_held and same_pick
                                               ? start.m_clear_frames + 1u
                                               : 0u;
                    record("synchronize_cursor", kTerrainWorldSettleFrames);
                    if (start.m_clear_frames >= 2u) {
                        const std::array events{ExerciseWindowInput{ExerciseMouseButton{true, button}}};
                        if (queueTerrainSurface_(probe, events)) {
                            ++start.m_attempts;
                            start.m_pick_before = m_exercise_press_pick.m_serial;
                            start.m_press_ui = frame;
                            start.m_phase = EExerciseWorldPress::await_admission;
                            start.m_waits = 0u;
                            record("press_queued", kTerrainAdmissionWaitFrames);
                        }
                    } else if (start.m_waits >= kTerrainWorldSettleFrames) {
                        probe.m_evidence += terrainWriterObservation_();
                        failTerrainSurface_(
                            probe,
                            "fixture_precondition_unmet=game cursor did not acquire the target production terrain pick while unheld");
                    }
                    return false;
                }

                case EExerciseWorldPress::await_admission: {
                    ++start.m_waits;
                    record("await_admission", kTerrainAdmissionWaitFrames);

                    if (writer.m_held_stroke != 0u or writer.m_queued_bends != 0u) {
                        start.m_stroke = writer.m_held_stroke != 0u ? writer.m_held_stroke
                                         : m_tool.m_terrain         ? m_tool.m_terrain->m_stroke
                                                                    : 0u;
                        if (start.m_stroke == 0u) {
                            probe.m_evidence += terrainWriterObservation_();
                            failTerrainSurface_(probe, "world press has queued bends but no captured stroke identity");
                            return false;
                        }

                        start.m_phase = EExerciseWorldPress::admitted;
                        probe.m_evidence += std::format(
                            "world_press_admitted name={} stroke={} attempt={} press_ui={} admitted_ui={} waits={} "
                            "held_stroke={} queued_bends={} active={} popup={} primary_down={} ui_mouse_capture={}\n",
                            name, start.m_stroke, start.m_attempts, start.m_press_ui, frame, start.m_waits,
                            writer.m_held_stroke, writer.m_queued_bends, m_exercise_ui.m_active, m_exercise_ui.m_popup,
                            m_exercise_ui.m_primary_down, captured);
                        return true;
                    }

                    if (start.m_waits < kTerrainAdmissionWaitFrames) {
                        return false;
                    }

                    probe.m_evidence += terrainWriterObservation_();
                    if (start.m_attempts >= 2u) {
                        // failTerrainSurface_ balances both native buttons.
                        failTerrainSurface_(
                            probe, "world press never reached the writer after two bounded attempts; " +
                                       terrainWriterObservation_());
                        return false;
                    }

                    const std::array events{ExerciseWindowInput{ExerciseMouseButton{false, button}}};
                    if (queueTerrainSurface_(probe, events)) {
                        start.m_release_ui = frame;
                        record("release_for_retry", kTerrainAdmissionWaitFrames);
                        start.m_phase = EExerciseWorldPress::clear_for_retry;
                        start.m_waits = 0u;
                        start.m_clear_frames = 0u;
                    }
                    return false;
                }

                case EExerciseWorldPress::clear_for_retry:
                    ++start.m_waits;
                    start.m_clear_frames = clear and not captured and not m_tool.m_held ? start.m_clear_frames + 1u
                                                                                        : 0u;
                    record("clear_for_retry", kTerrainWorldSettleFrames);

                    if (start.m_clear_frames >= 2u) {
                        probe.m_evidence += std::format(
                            "world_retry_gesture_clear name={} attempts={} next_attempt={} retry_release_ui={} "
                            "clear_ui={} game_held={} active={} popup={} primary_down={} ui_mouse_capture={}\n",
                            name, start.m_attempts, start.m_attempts + 1u, start.m_release_ui, frame, m_tool.m_held,
                            m_exercise_ui.m_active, m_exercise_ui.m_popup, m_exercise_ui.m_primary_down, captured);
                        move();
                    } else if (start.m_waits >= kTerrainWorldSettleFrames) {
                        probe.m_evidence += terrainWriterObservation_();
                        failTerrainSurface_(
                            probe, "world press retry blocked by uncleared UI state after native release");
                    }
                    return false;

                case EExerciseWorldPress::admitted: return true;
            }

            return false;
        }

        [[nodiscard]] std::optional<float2> terrainSurfaceClient_(const colony::TerrainBrushPoint point) const {
            const auto map = screenMap_();
            const auto viewport = getMainViewport();
            if (not viewport or
                not m_driver or
                not map.m_valid or
                map.m_cells_per_metre == 0u or
                not std::isfinite(point.m_x) or
                not std::isfinite(point.m_y) or
                point.m_x < 0.0 or
                point.m_y < 0.0 or
                point.m_x >= m_driver->grid().edge() or
                point.m_y >= m_driver->grid().edge()) {
                return std::nullopt;
            }

            const float scale = static_cast<float>(map.m_cells_per_metre);
            const auto client = map.worldToClient(
                float2{static_cast<float>(point.m_x) / scale, static_cast<float>(point.m_y) / scale});
            const auto size = viewport->getWindow().m_window_size;
            const float2 extent{static_cast<float>(size.x), static_cast<float>(size.y)};
            if (not client or
                not std::isfinite(client->x) or
                not std::isfinite(client->y) or
                client->x < 0.0f or
                client->y < 0.0f or
                client->x >= extent.x or
                client->y >= extent.y or
                not game::ui::isWorldPoint(*client, extent, m_ui_chrome)) {
                return std::nullopt;
            }

            return client and pickTerrainPoint_(*client) ? client : std::nullopt;
        }

        [[nodiscard]] std::vector<colony::TerrainBrushPoint> terrainFixtureSeeds_(
            TerrainSurfaceProbe &probe, const std::string_view name) const {
            std::vector<colony::TerrainBrushPoint> seeds{};
            const auto viewport = getMainViewport();
            if (not viewport or not m_driver) {
                return seeds;
            }

            const auto size = viewport->getWindow().m_window_size;
            const float2 extent{static_cast<float>(size.x), static_cast<float>(size.y)};
            constexpr std::array fractions{0.5f, 0.65f, 0.35f, 0.8f, 0.2f};
            u32 candidate = 0u;
            for (const float fy: fractions) {
                for (const float fx: fractions) {
                    const float2 client{std::floor(extent.x * fx), std::floor(extent.y * fy)};
                    const bool inside = client.x >= 0.0f and
                                        client.y >= 0.0f and
                                        client.x < extent.x and
                                        client.y < extent.y and
                                        game::ui::isWorldPoint(client, extent, m_ui_chrome);
                    const auto picked = inside ? pickTerrainPoint_(client) : std::nullopt;
                    const bool valid = picked and
                                       picked->m_x >= 0.0 and
                                       picked->m_y >= 0.0 and
                                       picked->m_x < m_driver->grid().edge() and
                                       picked->m_y < m_driver->grid().edge();
                    probe.m_evidence += std::format(
                        "fixture_seed name={} candidate={} seed_index={} client=({},{}) live_client_extent=({},{}) "
                        "production_pick_valid={} picked_native={} ui={}\n",
                        name, candidate++, valid ? static_cast<i64>(seeds.size()) : -1, client.x, client.y, size.x,
                        size.y, valid, picked ? std::format("({},{})", picked->m_x, picked->m_y) : "null",
                        m_exercise_ui.m_frame);
                    if (valid) {
                        seeds.push_back(*picked);
                    }
                }
            }

            return seeds;
        }

        [[nodiscard]] std::optional<colony::ColonyToolChrome> terrainFixtureRegion_(
            const sim::GlobalCellPos origin) const {
            constexpr u32 edge = 48u;
            if (not m_driver or
                origin.m_x + edge >= m_driver->grid().edge() or
                origin.m_y + edge >= m_driver->grid().edge()) {
                return std::nullopt;
            }

            colony::ColonyToolChrome bounds{
                .m_min = float2{std::numeric_limits<float>::max(), std::numeric_limits<float>::max()},
                .m_max = float2{std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest()}};
            for (const u32 dy: {0u, edge}) {
                for (const u32 dx: {0u, edge}) {
                    const auto client = terrainSurfaceClient_(
                        {static_cast<double>(origin.m_x + dx), static_cast<double>(origin.m_y + dy)});
                    if (not client) {
                        return std::nullopt;
                    }

                    bounds.m_min.x = std::min(bounds.m_min.x, client->x);
                    bounds.m_min.y = std::min(bounds.m_min.y, client->y);
                    bounds.m_max.x = std::max(bounds.m_max.x, client->x);
                    bounds.m_max.y = std::max(bounds.m_max.y, client->y);
                }
            }

            // Conservatively reject any panel intersecting the projected
            // region's bounding box, not merely panels covering its corners.
            for (const auto &chrome: m_terrain_chrome) {
                if (bounds.m_min.x < chrome.m_max.x and
                    bounds.m_max.x > chrome.m_min.x and
                    bounds.m_min.y < chrome.m_max.y and
                    bounds.m_max.y > chrome.m_min.y) {
                    return std::nullopt;
                }
            }

            return bounds;
        }

        [[nodiscard]] bool recordTerrainFixturePoint_(
            TerrainSurfaceProbe &probe, const std::string_view name, const u32 index,
            const colony::TerrainBrushPoint point) const {
            const auto viewport = getMainViewport();
            const auto map = screenMap_();
            const auto client = terrainSurfaceClient_(point);
            const auto size = viewport ? viewport->getWindow().m_window_size : int2{0, 0};
            const bool inside_world = m_driver and
                                      point.m_x >= 0.0 and
                                      point.m_y >= 0.0 and
                                      point.m_x < m_driver->grid().edge() and
                                      point.m_y < m_driver->grid().edge();
            if (client) {
                probe.m_evidence += std::format(
                    "fixture_point name={} index={} native=({},{}) client=({},{}) live_client_extent=({},{}) "
                    "map_client_extent=({},{}) inside_world={} inside_viewport=true outside_chrome=true ui={}\n",
                    name, index, point.m_x, point.m_y, client->x, client->y, size.x, size.y,
                    map.m_viewport.m_client_size.x, map.m_viewport.m_client_size.y, inside_world,
                    m_exercise_ui.m_frame);
            } else {
                probe.m_evidence += std::format(
                    "fixture_point name={} index={} native=({},{}) live_client_extent=({},{}) "
                    "map_client_extent=({},{}) inside_world={} visible=false ui={}\n",
                    name, index, point.m_x, point.m_y, size.x, size.y, map.m_viewport.m_client_size.x,
                    map.m_viewport.m_client_size.y, inside_world, m_exercise_ui.m_frame);
                if (map.m_cells_per_metre != 0u) {
                    const float scale = static_cast<float>(map.m_cells_per_metre);
                    if (const auto projected = map.worldToClient(
                            float2{static_cast<float>(point.m_x) / scale, static_cast<float>(point.m_y) / scale})) {
                        probe.m_evidence += std::format(
                            "fixture_point_rejected name={} index={} projected_client=({},{}) live_client_extent=({},{})\n",
                            name, index, projected->x, projected->y, size.x, size.y);
                    }
                }
            }

            return client.has_value();
        }

        void recordTerrainFixtureRegion_(
            TerrainSurfaceProbe &probe, const std::string_view name, const sim::GlobalCellPos origin,
            const colony::ColonyToolChrome &bounds) const {
            const auto size = getMainViewport()->getWindow().m_window_size;
            const auto map = screenMap_();
            probe.m_evidence += std::format(
                "fixture_region name={} origin=({},{}) edge=48 client_min=({},{}) client_max=({},{}) "
                "live_client_extent=({},{}) map_client_extent=({},{}) world_edge={} "
                "inside_world=true inside_viewport=true outside_chrome=true ui={}\n",
                name, origin.m_x, origin.m_y, bounds.m_min.x, bounds.m_min.y, bounds.m_max.x, bounds.m_max.y, size.x,
                size.y, map.m_viewport.m_client_size.x, map.m_viewport.m_client_size.y, m_driver->grid().edge(),
                m_exercise_ui.m_frame);
        }

        void unavailableTerrainSurface_(TerrainSurfaceProbe &probe, const std::string_view reason) {
            probe.m_fixture_unavailable = true;
            probe.m_complete = true;
            m_exercise_action_message = std::string{reason};
            probe.m_evidence += std::format("fixture_precondition_unmet={}\n", reason);
        }

        [[nodiscard]] bool terrainFixtureMaterialAllowed_(const std::string_view key) const {
            const auto *const catalog = m_driver ? m_driver->contentCatalog() : nullptr;
            const auto *const material = catalog ? catalog->findMaterial(key) : nullptr;
            if (not material or
                material->m_representation != colony::EMaterialRepresentation::terrain or
                material->m_phase != colony::EMaterialPhase::solid) {
                return false;
            }

            // Match beginTerrainStroke's catalog-backed material check,
            // including the showcase's protected service-lamp identity.
            const auto *const world = m_driver->preparedWorld();
            const auto *const lamp = world and world->lightingShowcase() ? catalog->findMaterial("showcase_amber_lamp")
                                                                         : nullptr;
            return not lamp or material->m_numeric_id != lamp->m_numeric_id;
        }

        [[nodiscard]] bool prepareTerrainSurface_(TerrainSurfaceProbe &probe) {
            if (not m_driver or
                not m_driver_ready or
                not m_world_frame_presented or
                not terrainUnavailable_().empty()) {
                return false;
            }

            const auto error = m_driver->setTerrainBrushHistoryEnabled(true);
            if (error == std::errc::device_or_resource_busy) {
                return false;
            }

            if (error) {
                failTerrainSurface_(probe, "surface fixture could not enable writer history: " + error.message());
                return false;
            }

            if (m_ui_terrain_materials.size() < 2u) {
                unavailableTerrainSurface_(
                    probe, "surface fixture needs two solid terrain materials accepted by the writer");
                return false;
            }

            // Find an entirely empty, visible fixture; never mutate the grid
            // to arrange a test. All later fixture construction uses LMB.
            constexpr u32 edge = 48u;
            const auto seeds = terrainFixtureSeeds_(probe, "surface");
            if (seeds.empty()) {
                unavailableTerrainSurface_(probe, "no visible client sample has a usable production terrain pick");
                return false;
            }

            bool found = false;
            for (u32 seed = 0u; seed < seeds.size() and not found; ++seed) {
                const auto picked = seeds[seed];
                const sim::GlobalCellPos cell{static_cast<u32>(picked.m_x), static_cast<u32>(picked.m_y)};
                if (cell.m_x < edge / 2u or cell.m_y < edge / 2u) {
                    continue;
                }

                const sim::GlobalCellPos origin{cell.m_x - edge / 2u, cell.m_y - edge / 2u};
                if (origin.m_x + edge >= m_driver->grid().edge() or origin.m_y + edge >= m_driver->grid().edge()) {
                    continue;
                }

                const auto bounds = terrainFixtureRegion_(origin);
                if (not bounds) {
                    continue;
                }

                bool available = true;
                for (u32 dy = 0u; dy < edge and available; ++dy) {
                    for (u32 dx = 0u; dx < edge and available; ++dx) {
                        const auto value = m_driver->grid().getCell({origin.m_x + dx, origin.m_y + dy});
                        available = value.has_value() and value->m_element == 0u;
                    }
                }

                if (available) {
                    probe.m_origin = origin;
                    probe.m_fixture_origin = origin;
                    probe.m_evidence += std::format(
                        "fixture_seed_selected name=surface seed_index={} picked_native=({},{}) "
                        "picked_cell=({},{}) origin=({},{})\n",
                        seed, picked.m_x, picked.m_y, cell.m_x, cell.m_y, origin.m_x, origin.m_y);
                    found = true;
                }
            }

            if (not found) {
                unavailableTerrainSurface_(
                    probe, "no empty 48x48 native region wholly inside the live client viewport and outside chrome");
                return false;
            }

            const auto *const catalog = m_driver->contentCatalog();
            const auto editable = [this, catalog](const colony::ToolMaterialChoice &choice) {
                const auto *const material = catalog ? catalog->findMaterial(choice.m_key) : nullptr;
                return material and
                       terrainFixtureMaterialAllowed_(choice.m_key) and
                       material->m_diggable.value_or(false);
            };
            const auto first_choice = std::ranges::find_if(m_ui_terrain_materials, editable);
            const auto second_choice = first_choice == m_ui_terrain_materials.end()
                                           ? m_ui_terrain_materials.end()
                                           : std::find_if(
                                                 std::next(first_choice), m_ui_terrain_materials.end(), editable);
            if (first_choice == m_ui_terrain_materials.end() or second_choice == m_ui_terrain_materials.end()) {
                unavailableTerrainSurface_(
                    probe,
                    "surface fixture needs two diggable solid terrain materials accepted by the writer, excluding the service lamp");
                return false;
            }

            const auto &first = *first_choice;
            const auto &second = *second_choice;
            const auto *const a = catalog ? catalog->findMaterial(first.m_key) : nullptr;
            const auto *const b = catalog ? catalog->findMaterial(second.m_key) : nullptr;
            if (not a or not b or a->m_numeric_id == b->m_numeric_id) {
                failTerrainSurface_(probe, "terrain choices did not resolve to distinct solid IDs");
                return false;
            }

            for (const auto *const material: {a, b}) {
                probe.m_evidence += std::format(
                    "fixture_material key={} id={} representation=terrain phase=solid service_lamp=false "
                    "diggable={} writer_valid=true\n",
                    material->m_key, material->m_numeric_id, material->m_diggable.value_or(false));
            }

            const auto click = [&](std::string item) {
                TerrainSurfaceAction action{};
                action.m_item = std::move(item);
                action.m_kind = ETerrainSurfaceAction::click;
                probe.m_actions.push_back(std::move(action));
            };
            const auto number = [&](std::string item, std::string text) {
                TerrainSurfaceAction action{};
                action.m_item = std::move(item);
                action.m_text = std::move(text);
                action.m_kind = ETerrainSurfaceAction::number;
                probe.m_actions.push_back(std::move(action));
            };
            const auto stroke = [&](const ETerrainSurfaceAction kind, const colony::TerrainBrushPoint from,
                                    const colony::TerrainBrushPoint to, const double radius, const u16 material,
                                    const double kelvin = 0.0,
                                    const EExerciseMouseButton button = EExerciseMouseButton::left,
                                    const bool spawn_debris = true) {
                TerrainSurfaceAction action{};
                action.m_from = from;
                action.m_to = to;
                action.m_radius = radius;
                action.m_kelvin = kelvin;
                action.m_material = material;
                action.m_kind = kind;
                action.m_button = button;
                action.m_spawn_debris = spawn_debris;
                probe.m_actions.push_back(std::move(action));
            };

            const auto point = [&](const double x, const double y) {
                return colony::TerrainBrushPoint{probe.m_origin.m_x + x, probe.m_origin.m_y + y};
            };
            const auto p = point(9.5, 10.5), end = point(15.5, 10.5);
            const auto erosion = point(32.5, 12.5), thermal = point(30.5, 32.5);
            std::optional<colony::TerrainBrushPoint> undiggable{};
            const auto client_size = getMainViewport()->getWindow().m_window_size;
            for (float y = 32.0f; y < static_cast<float>(client_size.y) and not undiggable; y += 8.0f) {
                for (float x = 32.0f; x < static_cast<float>(client_size.x) and not undiggable; x += 8.0f) {
                    const auto picked = pickTerrainPoint_(float2{x, y});
                    if (not picked or
                        picked->m_x < 16.0 or
                        picked->m_y < 16.0 or
                        picked->m_x + 32.0 >= m_driver->grid().edge() or
                        picked->m_y + 32.0 >= m_driver->grid().edge()) {
                        continue;
                    }

                    const sim::GlobalCellPos cell{static_cast<u32>(picked->m_x), static_cast<u32>(picked->m_y)};
                    const auto value = m_driver->grid().getCell(cell);
                    const auto *const material = value ? catalog->findMaterial(value->m_element) : nullptr;
                    if (material and
                        value->m_element != 0u and
                        not material->m_diggable.value_or(false) and
                        terrainSurfaceClient_(*picked)) {
                        undiggable = *picked;
                        probe.m_evidence += std::format(
                            "fixture_seed_selected name=undiggable client=({},{}) picked_native=({},{}) "
                            "picked_cell=({},{}) production_pick_valid=true\n",
                            x, y, picked->m_x, picked->m_y, cell.m_x, cell.m_y);
                    }
                }
            }

            if (not undiggable) {
                failTerrainSurface_(
                    probe, "surface fixture has no visible undiggable cell; protection coverage unavailable");
                return false;
            }

            click("terrain_rail");
            click("terrain_tool_add");
            click("terrain_material");
            click(std::format("terrain_material:{}", first.m_key));
            click("terrain_mode");
            click("terrain_continuous");
            number("terrain_radius", "4");
            stroke(ETerrainSurfaceAction::paint, p, end, 4.0, a->m_numeric_id);
            stroke(ETerrainSurfaceAction::paint, erosion, erosion, 4.0, a->m_numeric_id);
            stroke(ETerrainSurfaceAction::erode, erosion, erosion, 4.0, 0u, 0.0, EExerciseMouseButton::right);
            click("terrain_erode_debris");
            probe.m_actions.back().m_text = "off";
            const auto without_debris = point(10.5, 31.5);
            stroke(ETerrainSurfaceAction::paint, without_debris, without_debris, 4.0, a->m_numeric_id);
            stroke(
                ETerrainSurfaceAction::erode, without_debris, without_debris, 4.0, 0u, 0.0, EExerciseMouseButton::right,
                false);
            click("terrain_erode_debris");
            probe.m_actions.back().m_text = "on";
            stroke(ETerrainSurfaceAction::erode, *undiggable, *undiggable, 4.0, 0u, 0.0, EExerciseMouseButton::right);
            probe.m_actions.back().m_text = "undiggable";

            number("terrain_radius", "8");
            stroke(ETerrainSurfaceAction::paint, thermal, thermal, 8.0, a->m_numeric_id);
            click("terrain_tool_heat");
            number("terrain_radius", "4");
            number("terrain_kelvin", "128");
            stroke(ETerrainSurfaceAction::heat, thermal, thermal, 4.0, a->m_numeric_id, 128.0);
            stroke(
                ETerrainSurfaceAction::heat, thermal, thermal, 4.0, a->m_numeric_id, -128.0,
                EExerciseMouseButton::right);

            click("terrain_tool_delete");
            click("terrain_tool_add");
            click("terrain_material");
            click(std::format("terrain_material:{}", second.m_key));
            number("terrain_radius", "0.5");
            stroke(ETerrainSurfaceAction::paint, thermal, thermal, 0.5, b->m_numeric_id);
            click("terrain_material");
            click(std::format("terrain_material:{}", first.m_key));
            stroke(ETerrainSurfaceAction::paint, thermal, thermal, 0.5, a->m_numeric_id);
            click("terrain_material");
            click(std::format("terrain_material:{}", second.m_key));
            number("terrain_radius", "8");
            stroke(ETerrainSurfaceAction::paint, thermal, thermal, 8.0, b->m_numeric_id);
            stroke(ETerrainSurfaceAction::chrome, p, end, 8.0, b->m_numeric_id);

            const auto bounds = terrainFixtureRegion_(probe.m_fixture_origin);
            if (not bounds) {
                unavailableTerrainSurface_(
                    probe, "surface 48x48 fixture is outside the live client viewport or chrome");
                return false;
            }

            recordTerrainFixtureRegion_(probe, "surface", probe.m_fixture_origin, *bounds);
            for (u32 index = 0u; index < probe.m_actions.size(); ++index) {
                const auto &action = probe.m_actions[index];
                if (action.m_kind == ETerrainSurfaceAction::click or action.m_kind == ETerrainSurfaceAction::number) {
                    continue;
                }

                if (not recordTerrainFixturePoint_(probe, "surface_from", index, action.m_from) or
                    not recordTerrainFixturePoint_(probe, "surface_to", index, action.m_to)) {
                    unavailableTerrainSurface_(
                        probe, "surface path point is outside the world, live viewport or chrome");
                    return false;
                }
            }

            probe.m_evidence += std::format(
                "fixture origin=({},{}), edge=48 materials={}({}),{}({}); "
                "all fixture edits use native window input; Gaussian tolerance=max(0.001K,abs(expected)/1024+0.01K)\n",
                probe.m_origin.m_x, probe.m_origin.m_y, first.m_key, a->m_numeric_id, second.m_key, b->m_numeric_id);
            return true;
        }

        [[nodiscard]] bool advanceTerrainSurfaceWidget_(
            TerrainSurfaceProbe &probe, const TerrainSurfaceAction &action) {
            probe.m_ui_frame = m_exercise_ui.m_frame;
            if (probe.m_phase >= 3u and action.m_kind == ETerrainSurfaceAction::click) {
                if (probe.m_phase == 3u) {
                    if (m_exercise_ui.m_primary_down) {
                        if (++probe.m_settle_waits > 3u) {
                            failTerrainSurface_(probe, "native mouse-up did not settle for " + action.m_item);
                        }

                        probe.m_ui_frame = m_exercise_ui.m_frame;
                        return false;
                    }

                    probe.m_release_seen_ui = m_exercise_ui.m_frame;
                    probe.m_phase = 4u;
                    probe.m_settle_waits = 0u;
                    probe.m_ui_frame = m_exercise_ui.m_frame;
                    probe.m_evidence += std::format(
                        "click_release_seen item={} release_queued_ui={} release_seen_ui={} extra_ui_frame_required=true\n",
                        action.m_item, probe.m_release_ui, probe.m_release_seen_ui);
                    return false;
                }

                // Popup choices disappear on mouse-up. Assert their committed
                // selection rather than requiring a stale rectangle to survive.
                const auto *const selected = exerciseItem_(action.m_item);
                const bool intent_required = action.m_item.starts_with("terrain_tool_") or
                                             action.m_item == "terrain_rail";
                if (intent_required) {
                    if (probe.m_intent_seen_ui == 0u) {
                        ++probe.m_settle_waits;
                        const bool matched = m_exercise_intent_serial > probe.m_intent_before and
                                             m_exercise_last_intent.m_kind == colony::EColonyIntent::select_tool and
                                             m_exercise_last_intent.m_arg == probe.m_expected_arg;
                        probe.m_evidence += std::format(
                            "click_intent_wait item={} id={} intent_before={} intent_after={} ack_ui={} "
                            "intent_kind={} intent_arg={} expected_arg={} intent_matched={} settle_waits={} intent_wait_limit={}\n",
                            action.m_item, probe.m_item_id, probe.m_intent_before, m_exercise_intent_serial,
                            m_exercise_ui.m_frame, static_cast<u32>(m_exercise_last_intent.m_kind),
                            m_exercise_last_intent.m_arg, probe.m_expected_arg, matched, probe.m_settle_waits,
                            kTerrainIntentWaitFrames);
                        if (matched) {
                            probe.m_intent_seen_ui = m_exercise_ui.m_frame;
                            probe.m_intent_seen_serial = m_exercise_intent_serial;
                            probe.m_selection_waits = 0u;
                            probe.m_phase = 5u;
                            probe.m_evidence += std::format(
                                "click_intent_ack item={} id={} intent_before={} intent_seen_serial={} "
                                "intent_seen_ui={} intent_kind={} intent_arg={} selected={} settle_waits={} "
                                "intent_wait_limit={} extra_ui_frame_required=true\n",
                                action.m_item, probe.m_item_id, probe.m_intent_before, probe.m_intent_seen_serial,
                                probe.m_intent_seen_ui, static_cast<u32>(m_exercise_last_intent.m_kind),
                                m_exercise_last_intent.m_arg, selected and selected->m_selected, probe.m_settle_waits,
                                kTerrainIntentWaitFrames);
                        } else if (probe.m_settle_waits >= kTerrainIntentWaitFrames) {
                            failTerrainSurface_(
                                probe, "native button did not produce its matching intent: " + action.m_item);
                        }

                        return false;
                    } else {
                        const bool committed = m_exercise_ui.m_frame > probe.m_intent_seen_ui and
                                               selected and
                                               selected->m_id == probe.m_item_id and
                                               selected->m_selected and
                                               static_cast<u32>(m_ui_state.m_tool) == probe.m_expected_arg;
                        ++probe.m_selection_waits;
                        probe.m_evidence += std::format(
                            "click_selection_ack item={} id={} intent_before={} intent_seen_serial={} intent_after={} "
                            "intent_seen_ui={} selection_ui={} selected={} expected_arg={} settle_waits={} "
                            "selection_waits={} selection_wait_limit={} committed={}\n",
                            action.m_item, probe.m_item_id, probe.m_intent_before, probe.m_intent_seen_serial,
                            m_exercise_intent_serial, probe.m_intent_seen_ui, m_exercise_ui.m_frame,
                            selected and selected->m_selected, probe.m_expected_arg, probe.m_settle_waits,
                            probe.m_selection_waits, kTerrainSelectionWaitFrames, committed);
                        if (not committed and probe.m_selection_waits >= kTerrainSelectionWaitFrames) {
                            failTerrainSurface_(
                                probe, "matching native intent did not settle into selection: " + action.m_item);
                        }

                        return committed;
                    }
                }

                bool committed = true;
                if (action.m_item == "terrain_erode_debris") {
                    const bool expected = action.m_text == "on";
                    probe.m_evidence += std::format(
                        "native checkbox item={} expected={} selected={} state={} ui={}\n", action.m_item, expected,
                        selected and selected->m_selected, m_ui_state.m_terrain.m_spawn_debris, m_exercise_ui.m_frame);
                    committed = selected and
                                selected->m_selected == expected and
                                m_ui_state.m_terrain.m_spawn_debris == expected;
                }

                if (action.m_item == "terrain_continuous") {
                    committed = m_ui_state.m_terrain.m_continuous and m_exercise_ui.m_popup == 0u;
                } else if (action.m_item.starts_with("terrain_material:")) {
                    committed = m_ui_state.m_terrain.m_material ==
                                    action.m_item.substr(std::string_view{"terrain_material:"}.size()) and
                                m_exercise_ui.m_popup == 0u;
                } else if (action.m_item == "terrain_material" or action.m_item == "terrain_mode") {
                    committed = m_exercise_ui.m_popup != 0u;
                }

                probe.m_evidence += std::format(
                    "click_ack item={} id={} release_queued_ui={} release_seen_ui={} ack_ui={} selected={} "
                    "intent_before={} intent_after={} intent_kind={} intent_arg={} expected_arg={} intent_required={} committed={} settle_waits={}\n",
                    action.m_item, probe.m_item_id, probe.m_release_ui, probe.m_release_seen_ui, m_exercise_ui.m_frame,
                    selected and selected->m_selected, probe.m_intent_before, m_exercise_intent_serial,
                    static_cast<u32>(m_exercise_last_intent.m_kind), m_exercise_last_intent.m_arg, probe.m_expected_arg,
                    action.m_item.starts_with("terrain_tool_") or action.m_item == "terrain_rail", committed,
                    probe.m_settle_waits);
                if (not committed) {
                    if (++probe.m_settle_waits > 3u) {
                        failTerrainSurface_(
                            probe, "native button did not produce its settled intent/state: " + action.m_item);
                    }

                    probe.m_ui_frame = m_exercise_ui.m_frame;
                    return false;
                }

                return true;
            }

            const auto *const item = exerciseItem_(action.m_item);
            if (not item or not item->m_enabled) {
                failTerrainSurface_(probe, "missing or disabled native widget " + action.m_item);
                return false;
            }

            if (probe.m_phase == 0u and action.m_item == "terrain_rail" and item->m_selected) {
                return true; // The preceding roundtrip already opened Terrain.
            }

            std::vector<ExerciseWindowInput> events{};
            const bool number = action.m_kind == ETerrainSurfaceAction::number;
            switch (probe.m_phase) {
                case 0u:
                    probe.m_item_id = item->m_id;
                    probe.m_hover_retries = 0u;
                    probe.m_active_waits = 0u;
                    probe.m_settle_waits = 0u;
                    probe.m_release_seen_ui = 0u;
                    probe.m_intent_seen_ui = 0u;
                    probe.m_intent_seen_serial = 0u;
                    probe.m_selection_waits = 0u;
                    probe.m_intent_before = m_exercise_intent_serial;
                    probe.m_expected_arg = static_cast<u32>(
                        action.m_item == "terrain_tool_add"      ? colony::EColonyTool::terrain_add
                        : action.m_item == "terrain_tool_delete" ? colony::EColonyTool::terrain_delete
                        : action.m_item == "terrain_tool_heat"   ? colony::EColonyTool::terrain_heat
                                                                 : m_ui_state.m_terrain_tool);
                    events.emplace_back(ExercisePointerMove{
                        number ? float2{
                                     item->m_min.x + (item->m_max.x - item->m_min.x) * 0.2f,
                                     (item->m_min.y + item->m_max.y) * 0.5f}
                               : (item->m_min + item->m_max) * 0.5f});
                    break;
                case 1u:
                    if (m_exercise_ui.m_hovered != item->m_id) {
                        if (++probe.m_hover_retries > 3u) {
                            failTerrainSurface_(probe, "native hover missed " + action.m_item);
                            return false;
                        }

                        const float2 point = number
                            ? float2{item->m_min.x + (item->m_max.x - item->m_min.x) * 0.2f,
                                     (item->m_min.y + item->m_max.y) * 0.5f}
                            : (item->m_min + item->m_max) * 0.5f;
                        const std::array retry{ExerciseWindowInput{ExercisePointerMove{point}}};
                        if (queueTerrainSurface_(probe, retry)) {
                            probe.m_evidence += std::format(
                                "hover_retry item={} id={} observed_hover={} ui={} retry={} limit=3\n", action.m_item,
                                item->m_id, m_exercise_ui.m_hovered, m_exercise_ui.m_frame, probe.m_hover_retries);
                        }

                        return false;
                    }

                    events.emplace_back(ExerciseMouseButton{true});
                    break;
                case 2u:
                    if (not m_exercise_ui.m_primary_down or m_exercise_ui.m_active != probe.m_item_id) {
                        if (++probe.m_active_waits > 3u) {
                            failTerrainSurface_(probe, "native mouse-down did not activate " + action.m_item);
                        }

                        probe.m_ui_frame = m_exercise_ui.m_frame;
                        return false;
                    }

                    probe.m_active_waits = 0u;
                    probe.m_release_ui = m_exercise_ui.m_frame;
                    events.emplace_back(ExerciseMouseButton{false});
                    break;
                case 3u:
                    if (m_exercise_ui.m_primary_down or m_exercise_ui.m_active != probe.m_item_id) {
                        probe.m_evidence += std::format(
                            "numeric_focus_wait item={} id={} ui={} active={} primary_down={} wait={} limit=3\n",
                            action.m_item, probe.m_item_id, m_exercise_ui.m_frame, m_exercise_ui.m_active,
                            m_exercise_ui.m_primary_down, probe.m_active_waits);
                        if (++probe.m_active_waits > 3u) {
                            failTerrainSurface_(
                                probe, "native InputFloat editor did not retain focus: " + action.m_item);
                        }
                        return false;
                    }

                    if (probe.m_release_seen_ui == 0u) {
                        probe.m_release_seen_ui = m_exercise_ui.m_frame;
                        probe.m_evidence += std::format(
                            "numeric_focus item={} id={} release_queued_ui={} release_seen_ui={} "
                            "active={} text_active=true extra_ui_frame_required=true\n",
                            action.m_item, probe.m_item_id, probe.m_release_ui, probe.m_release_seen_ui,
                            m_exercise_ui.m_active);
                        return false;
                    }

                    events.emplace_back(ExerciseKey{EKeyboardKey::left_control, true});
                    events.emplace_back(ExerciseKey{EKeyboardKey::a, true});
                    break;
                case 4u:
                    events.emplace_back(ExerciseKey{EKeyboardKey::a, false});
                    events.emplace_back(ExerciseKey{EKeyboardKey::left_control, false});
                    break;
                case 5u:
                    if (m_exercise_ui.m_active != probe.m_item_id) {
                        failTerrainSurface_(
                            probe, "native InputFloat lost text focus before characters: " + action.m_item);
                        return false;
                    }

                    for (const char character: action.m_text) {
                        events.emplace_back(ExerciseCharacter{static_cast<hal::native::char_t>(character)});
                    }
                    break;
                case 6u: events.emplace_back(ExerciseKey{EKeyboardKey::enter, true}); break;
                case 7u: events.emplace_back(ExerciseKey{EKeyboardKey::enter, false}); break;
                default:
                    probe.m_evidence += std::format(
                        "native_numeric item={} widget=InputFloat expected={} observed_radius={} observed_kelvin={} "
                        "tolerance=0.001 release_queued_ui={} release_seen_ui={} ack_ui={} active={}\n",
                        action.m_item, action.m_text, m_ui_state.m_terrain.m_radius_cells,
                        m_ui_state.m_terrain.m_kelvin, probe.m_release_ui, probe.m_release_seen_ui,
                        m_exercise_ui.m_frame, m_exercise_ui.m_active);
                    if ((action.m_item == "terrain_radius" and
                            std::abs(m_ui_state.m_terrain.m_radius_cells - std::stof(action.m_text)) > 0.001f) or
                        (action.m_item == "terrain_kelvin" and
                            std::abs(m_ui_state.m_terrain.m_kelvin - std::stof(action.m_text)) > 0.001f)) {
                        if (++probe.m_settle_waits > 3u) {
                            failTerrainSurface_(probe, "native numeric edit did not commit " + action.m_item);
                        }
                        return false;
                    }

                    return not probe.m_failed;
            }

            if (queueTerrainSurface_(probe, events)) {
                probe.m_evidence += std::format(
                    "widget item={} id={} phase={} rect=({},{})-({},{}) selected={} ui={}\n", item->m_name, item->m_id,
                    probe.m_phase, item->m_min.x, item->m_min.y, item->m_max.x, item->m_max.y, item->m_selected,
                    item->m_frame);
                ++probe.m_phase;
            }

            return false;
        }

        [[nodiscard]] bool checkTerrainSurfaceStroke_(
            TerrainSurfaceProbe &probe, const TerrainSurfaceAction &action, const bool mid_hold) {
            constexpr u32 edge = 48u;
            const auto history = m_driver->terrainBrushHistory();
            if (history.m_dropped != 0u) {
                failTerrainSurface_(probe, "terrain history overflowed; outside-capsule proof is unavailable");
                return false;
            }

            const auto end = mid_hold ? probe.m_mid : probe.m_to;
            const auto distance_squared = [&](const sim::GlobalCellPos pos) {
                const double dx = end.m_x - probe.m_from.m_x, dy = end.m_y - probe.m_from.m_y;
                const double px = pos.m_x + 0.5 - probe.m_from.m_x, py = pos.m_y + 0.5 - probe.m_from.m_y;
                const double length = dx * dx + dy * dy;
                const double t = length == 0.0 ? 0.0 : std::clamp((px * dx + py * dy) / length, 0.0, 1.0);
                return (px - t * dx) * (px - t * dx) + (py - t * dy) * (py - t * dy);
            };

            const auto heat_temperature = [&](const sim::GlobalCellPos pos, const float before) {
                const double q = distance_squared(pos) / (action.m_radius * action.m_radius);
                const double weight = std::max(0.0, (std::exp(-0.5 * q) - std::exp(-0.5)) / (1.0 - std::exp(-0.5)));
                return std::clamp(static_cast<double>(before) + action.m_kelvin * weight, 1.0, 65'504.0);
            };

            const auto heat_half_temperature = [&](const sim::GlobalCellPos pos, const float before) {
                // No-op classification needs the writer's float arithmetic at
                // binary16 rounding ties, not the double Gaussian tolerance.
                const float px = static_cast<float>((pos.m_x + 0.5 - probe.m_from.m_x) * 256.0);
                const float py = static_cast<float>((pos.m_y + 0.5 - probe.m_from.m_y) * 256.0);
                const float dx = static_cast<float>((end.m_x - probe.m_from.m_x) * 256.0);
                const float dy = static_cast<float>((end.m_y - probe.m_from.m_y) * 256.0);

                const float length = dx * dx + dy * dy;
                const float t = length > 0.0f ? std::clamp((px * dx + py * dy) / length, 0.0f, 1.0f) : 0.0f;
                const float x = px - t * dx, y = py - t * dy;
                const float radius = static_cast<float>(action.m_radius * 256.0);
                const float q = (x * x + y * y) / (radius * radius);
                const float rim = std::exp(-0.5f);
                const float weight = std::max(0.0f, (std::exp(-0.5f * q) - rim) / (1.0f - rim));
                return std::clamp(before + static_cast<float>(action.m_kelvin) * weight, 1.0f, 65'504.0f);
            };

            std::size_t writes = 0u, births = 0u, refusals = 0u;
            std::array<bool, edge * edge> heat_written{}, heat_refused{};
            std::array<double, edge * edge> heat_deltas{};
            std::array<u64, edge * edge> heat_waves{};
            std::size_t heat_written_cells = 0u, heat_refused_cells = 0u, heat_noop_cells = 0u;
            std::size_t heat_half_noop_cells = 0u, heat_vacuum_noop_cells = 0u;
            u64 tail = 0u, wave_end = 0u, last_wave = 0u;
            auto frozen = probe.m_before;
            auto replay = probe.m_before;
            for (const auto &record: history.m_records.subspan(probe.m_history_begin)) {
                if ((action.m_kind != ETerrainSurfaceAction::chrome and record.m_stroke != probe.m_stroke) or
                    record.m_stroke == 0u) {
                    continue;
                }

                if (const auto *const release = std::get_if<colony::TerrainBrushStrokeRelease>(&record.m_event)) {
                    tail = release->m_tail_segment;
                    wave_end = release->m_wave_end;
                }

                if (std::holds_alternative<colony::TerrainBrushCellRefusal>(record.m_event) or
                    std::holds_alternative<colony::TerrainBrushSegmentRefusal>(record.m_event)) {
                    ++refusals;
                }

                if (action.m_kind == ETerrainSurfaceAction::heat) {
                    if (const auto *const refusal = std::get_if<colony::TerrainBrushCellRefusal>(&record.m_event)) {
                        const auto pos = refusal->m_cell;
                        if (pos.m_x < probe.m_origin.m_x or
                            pos.m_y < probe.m_origin.m_y or
                            pos.m_x >= probe.m_origin.m_x + edge or
                            pos.m_y >= probe.m_origin.m_y + edge or
                            distance_squared(pos) > action.m_radius * action.m_radius) {
                            failTerrainSurface_(probe, "heat refusal lies outside its capsule");
                            return false;
                        }

                        heat_refused[(pos.m_y - probe.m_origin.m_y) * edge + pos.m_x - probe.m_origin.m_x] = true;
                    }
                }

                const auto *const write = std::get_if<colony::TerrainBrushWrite>(&record.m_event);
                if (not write) {
                    continue;
                }

                ++writes;
                births += write->m_birth_reserved ? 1u : 0u;
                const auto pos = write->m_cell;
                if (pos.m_x < probe.m_origin.m_x or
                    pos.m_y < probe.m_origin.m_y or
                    pos.m_x >= probe.m_origin.m_x + edge or
                    pos.m_y >= probe.m_origin.m_y + edge or
                    distance_squared(pos) > action.m_radius * action.m_radius) {
                    failTerrainSurface_(probe, "brush wrote outside its capsule");
                    return false;
                }

                const u32 index = (pos.m_y - probe.m_origin.m_y) * edge + pos.m_x - probe.m_origin.m_x;
                if (action.m_kind == ETerrainSurfaceAction::heat) {
                    const auto previous = lighting::packCell(
                        replay[index].m_element, static_cast<double>(replay[index].m_temperature));
                    const auto old = lighting::packCell(write->m_old_id, static_cast<double>(write->m_old_k));
                    const auto next = lighting::packCell(write->m_new_id, static_cast<double>(write->m_new_k));
                    const auto expected_half = lighting::packCell(
                        write->m_old_id, static_cast<double>(heat_half_temperature(pos, write->m_old_k)));
                    const double expected = heat_temperature(pos, write->m_old_k);
                    const double tolerance = std::max(0.001, std::abs(expected) / 1024.0 + 0.01);
                    if (not previous or
                        not old or
                        not next or
                        not expected_half or
                        *previous != *old or
                        *next == *old or
                        *next != *expected_half or
                        write->m_old_id == 0u or
                        write->m_new_id != write->m_old_id or
                        std::abs(static_cast<double>(write->m_new_k) - expected) > tolerance) {
                        probe.m_evidence += std::format(
                            "heat_write_mismatch stroke={} wave={} cell=({},{}) old_k={} new_k={} expected_k={}\n",
                            probe.m_stroke, record.m_wave, pos.m_x, pos.m_y, write->m_old_k, write->m_new_k, expected);
                        failTerrainSurface_(probe, "ordered heat write differs from rim-normalized Gaussian");
                        return false;
                    }

                    // Compare the signed increment of an actual wave write,
                    // not an assumed grid index or a sum over repeated waves.
                    heat_written[index] = true;
                    heat_waves[index] = record.m_wave;
                    heat_deltas[index] = static_cast<double>(write->m_new_k - write->m_old_k) *
                                         (action.m_kelvin < 0.0 ? -1.0 : 1.0);
                    replay[index].m_temperature = write->m_new_k;
                }

                if (action.m_kind == ETerrainSurfaceAction::erode) {
                    if (record.m_wave != last_wave) {
                        frozen = replay;
                        last_wave = record.m_wave;
                    }

                    u32 neighbours = 0u;
                    for (i32 dy = -1; dy <= 1; ++dy) {
                        for (i32 dx = -1; dx <= 1; ++dx) {
                            if (dx != 0 or dy != 0) {
                                const auto neighbour = static_cast<std::size_t>(
                                    static_cast<i64>(index) + dy * static_cast<i32>(edge) + dx);
                                neighbours += frozen[neighbour].m_element != 0u ? 1u : 0u;
                            }
                        }
                    }

                    const auto *const material = m_driver->contentCatalog()->findMaterial(write->m_old_id);
                    if (neighbours == 8u or
                        write->m_new_id != 0u or
                        not material or
                        not material->m_diggable.value_or(false)) {
                        failTerrainSurface_(probe, "erosion removed a frozen surrounded/unknown cell");
                        return false;
                    }
                }

                replay[index].m_element = write->m_new_id;
            }

            if (action.m_kind == ETerrainSurfaceAction::chrome) {
                if (writes != 0u or m_driver->terrainBrushObservation().m_held_stroke != 0u) {
                    failTerrainSurface_(probe, "UI-origin drag created a terrain stroke");
                    return false;
                }
            } else if (action.m_kind != ETerrainSurfaceAction::heat and
                       writes == 0u and
                       (action.m_text != "undiggable" or refusals == 0u)) {
                return false; // Wait for a released driver slice, never pass on input alone.
            }

            std::size_t changed = 0u;
            std::size_t undiggable = 0u, initially_surrounded = 0u;
            for (u32 y = 0u; y < edge; ++y) {
                for (u32 x = 0u; x < edge; ++x) {
                    const sim::GlobalCellPos pos{probe.m_origin.m_x + x, probe.m_origin.m_y + y};
                    const auto cell = m_driver->grid().getCell(pos);
                    if (not cell) {
                        failTerrainSurface_(probe, "surface grid read failed");
                        return false;
                    }

                    const auto before = probe.m_before[y * edge + x];
                    const double distance = distance_squared(pos);
                    const bool inside = distance <= action.m_radius * action.m_radius;
                    const bool outside = not inside;
                    changed += cell->m_element != before.m_element ? 1u : 0u;
                    if ((outside or action.m_kind == ETerrainSurfaceAction::chrome) and
                        (cell->m_element != before.m_element or cell->m_temperature != before.m_temperature)) {
                        failTerrainSurface_(probe, "grid changed outside the stroke capsule");
                        return false;
                    }

                    if (action.m_kind == ETerrainSurfaceAction::paint and
                        inside and
                        cell->m_element != action.m_material) {
                        return false; // An admitted tail can still be draining.
                    }

                    if (action.m_kind == ETerrainSurfaceAction::erode and inside and before.m_element != 0u) {
                        const auto *const material = m_driver->contentCatalog()->findMaterial(before.m_element);
                        if (material and not material->m_diggable.value_or(false)) {
                            ++undiggable;
                            if (cell->m_element != before.m_element or cell->m_temperature != before.m_temperature) {
                                failTerrainSurface_(probe, "erosion changed an undiggable cell");
                                return false;
                            }
                        }

                        bool surrounded = true;
                        for (i32 dy = -1; dy <= 1; ++dy) {
                            for (i32 dx = -1; dx <= 1; ++dx) {
                                const auto index = static_cast<std::size_t>(
                                    (static_cast<i32>(y) + dy) * static_cast<i32>(edge) + static_cast<i32>(x) + dx);
                                surrounded = surrounded and probe.m_before[index].m_element != 0u;
                            }
                        }

                        initially_surrounded += surrounded ? 1u : 0u;
                    }

                    if (action.m_kind == ETerrainSurfaceAction::heat) {
                        const u32 index = y * edge + x;
                        const bool unchanged = cell->m_element == before.m_element and
                                               cell->m_temperature == before.m_temperature;
                        if (heat_refused[index]) {
                            ++heat_refused_cells;
                            if (heat_written[index] or not unchanged) {
                                failTerrainSurface_(probe, "refused heat cell was written or changed");
                                return false;
                            }
                        } else if (heat_written[index]) {
                            ++heat_written_cells;

                            const auto expected = lighting::packCell(
                                replay[index].m_element, static_cast<double>(replay[index].m_temperature));
                            const auto actual = lighting::packCell(
                                cell->m_element, static_cast<double>(cell->m_temperature));
                            if (not expected or not actual or *expected != *actual) {
                                failTerrainSurface_(probe, "published heat cell differs from ordered history writes");
                                return false;
                            }
                        } else if (inside) {
                            const auto previous = lighting::packCell(
                                before.m_element, static_cast<double>(before.m_temperature));
                            const auto expected = lighting::packCell(
                                before.m_element,
                                static_cast<double>(heat_half_temperature(pos, before.m_temperature)));
                            if (not previous or not expected or *previous != *expected) {
                                if (mid_hold) {
                                    return false; // A released slice can leave the wave partially visited.
                                }

                                failTerrainSurface_(
                                    probe, "heat cell has no write, refusal or binary16 no-op explanation");
                                return false;
                            }

                            ++heat_noop_cells;
                            heat_half_noop_cells += before.m_element != 0u ? 1u : 0u;
                            heat_vacuum_noop_cells += before.m_element == 0u ? 1u : 0u;
                            if (not unchanged) {
                                failTerrainSurface_(probe, "heat no-op cell changed");
                                return false;
                            }
                        } else if (not unchanged) {
                            failTerrainSurface_(probe, "heat changed an unwritten outside cell");
                            return false;
                        }
                    }
                }
            }

            if (action.m_kind == ETerrainSurfaceAction::erode and
                ((action.m_text == "undiggable" and (undiggable == 0u or refusals == 0u)) or
                    (action.m_text.empty() and initially_surrounded == 0u))) {
                failTerrainSurface_(probe, "erosion fixture did not exercise surrounded/undiggable protection");
                return false;
            }

            if (action.m_kind == ETerrainSurfaceAction::erode and action.m_text != "undiggable") {
                if ((not action.m_spawn_debris and
                        (births != 0u or m_driver->particleCount() != probe.m_particle_count)) or
                    (action.m_spawn_debris and (births == 0u or m_driver->particleCount() <= probe.m_particle_count))) {
                    failTerrainSurface_(
                        probe, "erosion debris setting disagrees with reserved and published particles");
                    return false;
                }

                probe.m_evidence += std::format(
                    "erode_debris spawn_debris={} writes={} births_reserved={} particle_count_before={} "
                    "particle_count_after={} particle_epoch_before={} particle_epoch_after={}\n",
                    action.m_spawn_debris, writes, births, probe.m_particle_count, m_driver->particleCount(),
                    probe.m_particle_epoch, m_driver->particleEpoch());
            }

            if (action.m_kind == ETerrainSurfaceAction::heat) {
                constexpr std::size_t minimum_written_cells = 8u;
                const u64 writer_refusals = m_driver->terrainBrushObservation().m_refused - probe.m_refused_before;
                probe.m_evidence += std::format(
                    "heat_accounting stroke={} mid_hold={} written_cells={} refused_cells={} noop_cells={} "
                    "half_float_noop_cells={} vacuum_noop_cells={} write_events={} refusal_events={} "
                    "writer_refusals={} minimum_written_cells={}\n",
                    probe.m_stroke, mid_hold, heat_written_cells, heat_refused_cells, heat_noop_cells,
                    heat_half_noop_cells, heat_vacuum_noop_cells, writes, refusals, writer_refusals,
                    minimum_written_cells);
                if (heat_written_cells < minimum_written_cells or
                    (writer_refusals != 0u and heat_refused_cells == 0u)) {
                    if (mid_hold) {
                        return false;
                    }

                    failTerrainSurface_(probe, "heat lacks a written cohort or fails to account for writer refusals");
                    return false;
                }

                // Select real writes in increasing radial order. Exact rim
                // cells may be half-float no-ops and cannot be profile samples.
                std::vector<std::pair<double, u32>> profile{};
                for (u32 index = 0u; index < heat_written.size(); ++index) {
                    if (heat_written[index]) {
                        const sim::GlobalCellPos pos{
                            probe.m_origin.m_x + index % edge, probe.m_origin.m_y + index / edge};
                        profile.emplace_back(std::sqrt(distance_squared(pos)) / action.m_radius, index);
                    }
                }

                std::ranges::sort(profile);

                for (std::size_t index = 1u; index < profile.size(); ++index) {
                    const auto inner = profile[index - 1u].second, outer = profile[index].second;
                    if (heat_deltas[inner] + 0.02 < heat_deltas[outer]) {
                        failTerrainSurface_(probe, "written heat cells are not monotonic from centre to rim");
                        return false;
                    }
                }

                const auto centre = profile.front(), rim = profile.back();
                const auto middle = *std::ranges::min_element(
                    profile, {}, [](const auto &sample) { return std::abs(sample.first - 0.5); });
                if (centre.first > 0.25 or std::abs(middle.first - 0.5) > 0.2 or rim.first < 0.85) {
                    if (mid_hold) {
                        return false;
                    }

                    failTerrainSurface_(probe, "written heat cells do not cover centre, mid-radius and near-rim");
                    return false;
                }

                const std::array samples{centre, middle, rim};
                std::array<double, 3u> deltas{};
                for (u32 index = 0u; index < samples.size(); ++index) {
                    deltas[index] = heat_deltas[samples[index].second];
                    probe.m_evidence += std::format(
                        "heat_profile_sample stroke={} wave={} sample={} written=true cell=({},{}) radius_fraction={} signed_delta={}K\n",
                        probe.m_stroke, heat_waves[samples[index].second], index,
                        probe.m_origin.m_x + samples[index].second % edge,
                        probe.m_origin.m_y + samples[index].second / edge, samples[index].first, deltas[index]);
                }

                const auto *const matter = m_driver->matterState();
                if (m_driver->lastCoverageRevision() != probe.m_coverage or
                    births != 0u or
                    (matter and matter->m_next_id != probe.m_next_particle)) {
                    failTerrainSurface_(probe, "heat changed coverage or birthed a particle");
                    return false;
                }

                if (not (deltas[0u] > deltas[1u] and deltas[1u] > deltas[2u] and deltas[2u] > 0.0)) {
                    failTerrainSurface_(probe, "written heat centre/mid-radius/rim coverage or ordering failed");
                    return false;
                }

                probe.m_evidence += std::format(
                    "Gaussian written signed deltas centre={}K half-radius={}K near-rim={}K monotonic_tolerance=0.02K\n",
                    deltas[0u], deltas[1u], deltas[2u]);
            }

            if (not mid_hold and action.m_kind != ETerrainSurfaceAction::chrome) {
                if (tail == 0u) {
                    return false;
                }

                for (const auto &record: history.m_records.subspan(probe.m_history_begin)) {
                    if (record.m_stroke == probe.m_stroke and
                        std::holds_alternative<colony::TerrainBrushWrite>(record.m_event) and
                        (record.m_segment > tail or record.m_wave >= wave_end)) {
                        failTerrainSurface_(probe, "release wrote beyond its admitted tail");
                        return false;
                    }
                }

                if (action.m_kind == ETerrainSurfaceAction::paint and action.m_radius == 0.5) {
                    probe.m_small_count = changed;
                }

                if (action.m_kind == ETerrainSurfaceAction::paint and
                    action.m_radius == 8.0 and
                    probe.m_small_count != 0u and
                    changed <= probe.m_small_count) {
                    failTerrainSurface_(probe, "radius 8 did not change more cells than radius 0.5 at the same point");
                    return false;
                }
            }

            probe.m_evidence += std::format(
                "{} action={} stroke={} from=({},{}) to=({},{}) radius={} kelvin={} writes={} "
                "net_cells={} births={} refusals={} tail={} wave_end={} slices={} coverage={} "
                "frozen-surrounded={} undiggable-unchanged={}\n",
                mid_hold ? "mid-hold grid" : "released grid", static_cast<u32>(action.m_kind), probe.m_stroke,
                probe.m_from.m_x, probe.m_from.m_y, end.m_x, end.m_y, action.m_radius, action.m_kelvin, writes, changed,
                births, refusals, tail, wave_end, m_driver->terrainBrushObservation().m_released_slices,
                m_driver->lastCoverageRevision(), initially_surrounded, undiggable);
            return true;
        }

        void advanceTerrainSurfaceProbe_(TerrainSurfaceProbe &probe) {
            if (probe.m_complete or probe.m_failed or m_exercise_ui.m_frame <= probe.m_ui_frame) {
                return;
            }

            if (probe.m_actions.empty() and not prepareTerrainSurface_(probe)) {
                return;
            }

            if (probe.m_action == probe.m_actions.size()) {
                probe.m_complete = true;
                return;
            }

            const auto &action = probe.m_actions[probe.m_action];
            if (action.m_kind == ETerrainSurfaceAction::click or action.m_kind == ETerrainSurfaceAction::number) {
                if (advanceTerrainSurfaceWidget_(probe, action)) {
                    ++probe.m_action;
                    probe.m_phase = 0u;
                    probe.m_ui_frame = m_exercise_ui.m_frame;
                }

                return;
            }

            const auto from = terrainSurfaceClient_(action.m_from);
            const auto to = terrainSurfaceClient_(action.m_to);
            if (not from or not to) {
                std::ignore = recordTerrainFixturePoint_(
                    probe, "surface_from", static_cast<u32>(probe.m_action), action.m_from);
                std::ignore = recordTerrainFixturePoint_(
                    probe, "surface_to", static_cast<u32>(probe.m_action), action.m_to);
                if (probe.m_phase <= 1u) {
                    unavailableTerrainSurface_(
                        probe, "surface path is outside the world, live viewport or chrome before mouse-down");
                } else {
                    failTerrainSurface_(
                        probe, "fixture_precondition_unmet=surface path is outside the world, live viewport or chrome");
                }
                return;
            }

            const bool chrome = action.m_kind == ETerrainSurfaceAction::chrome;
            const auto quantize = [](const colony::TerrainBrushPoint point) {
                // Authored centres are half-cell points, away from rounding
                // ties. Compare against the writer's 1/256-cell lattice.
                return colony::TerrainBrushPoint{
                    std::nearbyint(point.m_x * 256.0) / 256.0, std::nearbyint(point.m_y * 256.0) / 256.0};
            };

            const auto queue = [&](const std::span<const ExerciseWindowInput> events) {
                if (queueTerrainSurface_(probe, events)) {
                    ++probe.m_phase;
                }
            };
            switch (probe.m_phase) {
                case 0u: {
                    const auto bounds = terrainFixtureRegion_(probe.m_fixture_origin);
                    if (not bounds) {
                        unavailableTerrainSurface_(
                            probe, "surface 48x48 fixture no longer fits the live viewport outside chrome");
                        return;
                    }

                    recordTerrainFixtureRegion_(probe, "surface_stroke", probe.m_fixture_origin, *bounds);
                    if (not recordTerrainFixturePoint_(
                            probe, "stroke_from", static_cast<u32>(probe.m_action), action.m_from) or
                        not recordTerrainFixturePoint_(
                            probe, "stroke_to", static_cast<u32>(probe.m_action), action.m_to)) {
                        unavailableTerrainSurface_(
                            probe, "surface stroke endpoints do not fit the live client viewport");
                        return;
                    }

                    // Capture a halo around this action, including the natural
                    // undiggable fixture, without changing its authored path.
                    probe.m_origin = {
                        static_cast<u32>(std::clamp<i64>(
                            static_cast<i64>(std::min(action.m_from.m_x, action.m_to.m_x)) - 16, 0,
                            m_driver->grid().edge() - 48u)),
                        static_cast<u32>(std::clamp<i64>(
                            static_cast<i64>(std::min(action.m_from.m_y, action.m_to.m_y)) - 16, 0,
                            m_driver->grid().edge() - 48u))};

                    constexpr std::array names{"terrain_tool_add", "terrain_tool_delete", "terrain_tool_heat"};
                    std::array<u32, 3u> ids{};
                    u32 selected = 0u;
                    for (u32 index = 0u; index < names.size(); ++index) {
                        const auto *const item = exerciseItem_(names[index]);
                        if (not item) {
                            failTerrainSurface_(probe, "per-tool terrain button absent");
                            return;
                        }

                        ids[index] = item->m_id;
                        selected += item->m_selected ? 1u : 0u;
                    }

                    if (selected != 1u or ids[0u] == ids[1u] or ids[0u] == ids[2u] or ids[1u] == ids[2u]) {
                        failTerrainSurface_(probe, "terrain buttons need distinct IDs and exactly one selection");
                        return;
                    }

                    if (action.m_kind == ETerrainSurfaceAction::erode) {
                        const auto *const debris = exerciseItem_("terrain_erode_debris");
                        if (not debris or
                            not debris->m_enabled or
                            debris->m_selected != action.m_spawn_debris or
                            m_ui_state.m_terrain.m_spawn_debris != action.m_spawn_debris) {
                            failTerrainSurface_(probe, "erosion did not capture the expected native debris selection");
                            return;
                        }
                    }

                    probe.m_before.clear();
                    for (u32 y = 0u; y < 48u; ++y) {
                        for (u32 x = 0u; x < 48u; ++x) {
                            const auto cell = m_driver->grid().getCell(
                                {probe.m_origin.m_x + x, probe.m_origin.m_y + y});
                            if (not cell) {
                                failTerrainSurface_(probe, "could not capture pre-stroke cells");
                                return;
                            }

                            probe.m_before.push_back(*cell);
                        }
                    }

                    probe.m_history_begin = m_driver->terrainBrushHistory().m_records.size();
                    probe.m_slices = m_driver->terrainBrushObservation().m_released_slices;
                    probe.m_refused_before = m_driver->terrainBrushObservation().m_refused;
                    probe.m_coverage = m_driver->lastCoverageRevision();
                    probe.m_particle_count = m_driver->particleCount();
                    probe.m_particle_epoch = m_driver->particleEpoch();
                    const auto *const matter = m_driver->matterState();
                    probe.m_next_particle = matter ? matter->m_next_id : 0u;
                    probe.m_stroke = 0u;
                    probe.m_from = quantize(*pickTerrainPoint_(*from));
                    probe.m_to = quantize(*pickTerrainPoint_(*to));
                    probe.m_mid = probe.m_from;
                    if (chrome) {
                        const auto *const item = exerciseItem_("terrain_tool_add");
                        const std::array events{
                            ExerciseWindowInput{ExercisePointerMove{(item->m_min + item->m_max) * 0.5f}}};
                        queue(events);
                    } else {
                        probe.m_world_press = {};
                        probe.m_phase = 1u;
                        probe.m_ui_frame = m_exercise_ui.m_frame;
                    }
                    break;
                }
                case 1u: {
                    if (chrome) {
                        const auto *const item = exerciseItem_("terrain_tool_add");
                        if (not item or m_exercise_ui.m_hovered != item->m_id) {
                            failTerrainSurface_(probe, "UI-origin ownership test did not hover the real Add button");
                            return;
                        }
                    } else {
                        std::ignore = advanceTerrainWorldPress_(probe, *from, action.m_button, "surface");
                        if (probe.m_world_press.m_phase == EExerciseWorldPress::await_admission or
                            probe.m_world_press.m_phase == EExerciseWorldPress::admitted) {
                            probe.m_phase = 2u;
                        }
                        return;
                    }

                    const std::array events{ExerciseWindowInput{ExerciseMouseButton{true, action.m_button}}};
                    queue(events);
                    break;
                }
                case 2u: {
                    if (not chrome) {
                        if (not advanceTerrainWorldPress_(probe, *from, action.m_button, "surface")) {
                            return;
                        }

                        probe.m_stroke = probe.m_world_press.m_stroke;
                    }

                    const float2 mid = (*from + *to) * 0.5f;
                    const auto picked = pickTerrainPoint_(mid);
                    if (not picked or not recordTerrainFixturePoint_(
                                          probe, "stroke_mid", static_cast<u32>(probe.m_action), *picked)) {
                        failTerrainSurface_(
                            probe, "fixture_precondition_unmet=surface midpoint is not visible in the live viewport");
                        return;
                    }

                    probe.m_mid = quantize(*picked);
                    const std::array events{ExerciseWindowInput{ExercisePointerMove{chrome ? *to : mid}}};
                    queue(events);
                    break;
                }
                case 3u:
                    if (not chrome and (m_driver->terrainBrushObservation().m_released_slices <= probe.m_slices or
                                           m_driver->terrainBrushObservation().m_held_stroke != probe.m_stroke)) {
                        return;
                    }

                    if (checkTerrainSurfaceStroke_(probe, action, true)) {
                        ++probe.m_phase;
                        probe.m_ui_frame = m_exercise_ui.m_frame;
                    }
                    break;
                case 4u: {
                    // The last half of the drag is admitted in the SAME native
                    // batch as mouse-up. It must drain after that release.
                    const std::array<ExerciseWindowInput, 2u> events{
                        ExercisePointerMove{*to}, ExerciseMouseButton{false, action.m_button}};
                    queue(events);
                    break;
                }
                case 5u:
                    if (m_driver->terrainBrushObservation().m_held_stroke != 0u or m_driver->editPending()) {
                        return;
                    }

                    if (checkTerrainSurfaceStroke_(probe, action, false)) {
                        probe.m_settled_records = m_driver->terrainBrushHistory().m_records.size();
                        probe.m_settled_frame = m_exercise_ui.m_frame;
                        probe.m_settled_updates = m_exercise_driver_updates;
                        ++probe.m_phase;
                    }
                    break;
                default:
                    if (m_exercise_ui.m_frame < probe.m_settled_frame + 3u or
                        m_exercise_driver_updates <= probe.m_settled_updates) {
                        return;
                    }

                    for (const auto &record:
                        m_driver->terrainBrushHistory().m_records.subspan(probe.m_settled_records)) {
                        if ((chrome or record.m_stroke == probe.m_stroke) and
                            std::holds_alternative<colony::TerrainBrushWrite>(record.m_event)) {
                            failTerrainSurface_(probe, "stroke wrote after release-tail drain");
                            return;
                        }
                    }

                    probe.m_evidence += std::format(
                        "quiescent stroke={} no-later-writes ui={}..{} driver_updates={}..{}\n", probe.m_stroke,
                        probe.m_settled_frame, m_exercise_ui.m_frame, probe.m_settled_updates,
                        m_exercise_driver_updates);
                    ++probe.m_action;
                    probe.m_phase = 0u;
                    probe.m_ui_frame = m_exercise_ui.m_frame;
                    break;
            }
        }

        // ------------------------------------------------------------------
        // single-run native terrain replay
        // ------------------------------------------------------------------

        void unavailableTerrainReplay_(TerrainReplayProbe &probe, const std::string_view reason) {
            probe.m_fixture_unavailable = true;
            probe.m_input.m_complete = true;
            m_exercise_action_message = std::string{reason};
            probe.m_input.m_evidence += std::format("fixture_precondition_unmet={}\n", reason);
        }

        [[nodiscard]] bool prepareTerrainReplay_(TerrainReplayProbe &probe) {
            auto &input = probe.m_input;
            if (not m_driver or
                not m_driver_ready or
                not m_world_frame_presented or
                not terrainUnavailable_().empty() or
                m_driver->editPending() or
                m_driver->terrainBrushObservation().m_held_stroke != 0u) {
                return false;
            }

            input.m_evidence =
                "replay_mode=single_native_run; multi_cadence_identity_owner=GPU whole-state differential; "
                "no live 30/60/120-Hz identity claim\n";
            const auto error = m_driver->setTerrainBrushHistoryEnabled(true);
            if (error == std::errc::device_or_resource_busy) {
                return false;
            }

            if (error) {
                failTerrainSurface_(input, "could not enable replay writer history: " + error.message());
                return false;
            }

            if (m_ui_terrain_materials.empty()) {
                unavailableTerrainReplay_(probe, "no editable solid material for the native replay");
                return false;
            }

            const auto *const catalog = m_driver->contentCatalog();
            const auto selected_choice = std::ranges::find_if(
                m_ui_terrain_materials, [this, catalog](const auto &choice) {
                    const auto *const material = catalog ? catalog->findMaterial(choice.m_key) : nullptr;
                    return material and
                           terrainFixtureMaterialAllowed_(choice.m_key) and
                           material->m_diggable.value_or(false);
                });
            if (selected_choice == m_ui_terrain_materials.end()) {
                unavailableTerrainReplay_(
                    probe, "no diggable solid terrain material accepted by the writer, excluding the service lamp");
                return false;
            }

            const auto &choice = *selected_choice;
            const auto *const material = catalog ? catalog->findMaterial(choice.m_key) : nullptr;
            if (not material) {
                failTerrainSurface_(input, "replay toolbar material does not resolve in the presented catalog");
                return false;
            }

            input.m_evidence += std::format(
                "fixture_material key={} id={} representation=terrain phase=solid service_lamp=false "
                "diggable={} writer_valid=true\n",
                material->m_key, material->m_numeric_id, material->m_diggable.value_or(false));

            // Start from real client picks, then test only their neighbouring
            // native seams. No projected native point seeds this search.
            const u32 edge = m_driver->grid().edge();
            const auto seeds = terrainFixtureSeeds_(input, "replay");
            if (seeds.empty()) {
                unavailableTerrainReplay_(probe, "no visible client sample has a usable production terrain pick");
                return false;
            }

            bool found = false;
            for (u32 seed = 0u; seed < seeds.size() and not found; ++seed) {
                const auto picked = seeds[seed];
                for (const bool horizontal: {false, true}) {
                    if (found) {
                        break;
                    }

                    const u32 across_cell = static_cast<u32>(horizontal ? picked.m_y : picked.m_x);
                    const i64 along_cell = static_cast<i64>(horizontal ? picked.m_x : picked.m_y);
                    const u32 lower = across_cell / sim::kChunkEdge * sim::kChunkEdge;
                    for (const u32 offset: {0u, sim::kChunkEdge}) {
                        if (found) {
                            break;
                        }

                        const u32 seam = lower + offset;
                        if (seam == 0u or seam >= edge) {
                            continue;
                        }

                        for (const i64 shift: {0, -8, 8}) {
                            if (found) {
                                break;
                            }

                            const i64 ordinate = along_cell - 4 + shift;
                            if (ordinate < 16 or ordinate + 16 >= edge) {
                                continue;
                            }

                            const auto point = [horizontal](const double across, const double along) {
                                return horizontal ? colony::TerrainBrushPoint{along, across}
                                                  : colony::TerrainBrushPoint{across, along};
                            };
                            const std::array path{
                                point(seam - 4.5, ordinate + 0.5), point(seam + 4.5, ordinate + 0.5),
                                point(seam + 4.5, ordinate + 8.5), point(seam - 4.5, ordinate + 8.5)};
                            const sim::GlobalCellPos origin{
                                static_cast<u32>(std::min(path[0u].m_x, path[3u].m_x)) - 16u,
                                static_cast<u32>(std::min(path[0u].m_y, path[3u].m_y)) - 16u};
                            const auto bounds = terrainFixtureRegion_(origin);
                            if (not bounds) {
                                continue;
                            }

                            bool available = true;
                            for (const auto candidate: path) {
                                const auto client = terrainSurfaceClient_(candidate);
                                const auto cell = m_driver->grid().getCell(
                                    {static_cast<u32>(candidate.m_x), static_cast<u32>(candidate.m_y)});
                                const auto *const old = cell ? catalog->findMaterial(cell->m_element) : nullptr;
                                if (not client or
                                    not cell or
                                    cell->m_element == material->m_numeric_id or
                                    (cell->m_element != 0u and (not old or not old->m_diggable.value_or(false)))) {
                                    available = false;
                                    break;
                                }
                            }

                            if (available) {
                                probe.m_path = path;
                                probe.m_seam = seam;
                                probe.m_horizontal = horizontal;
                                input.m_fixture_origin = origin;
                                input.m_evidence += std::format(
                                    "fixture_seed_selected name=replay seed_index={} picked_native=({},{}) "
                                    "seam_axis={} seam_cell={} origin=({},{})\n",
                                    seed, picked.m_x, picked.m_y, horizontal ? "y" : "x", seam, origin.m_x, origin.m_y);
                                found = true;
                            }
                        }
                    }
                }
            }

            if (not found) {
                unavailableTerrainReplay_(
                    probe,
                    "no 48x48 native seam fixture wholly inside the live viewport outside chrome with four editable path centres");
                return false;
            }

            const auto click = [&](std::string item) {
                TerrainSurfaceAction action{};
                action.m_item = std::move(item);
                action.m_kind = ETerrainSurfaceAction::click;
                input.m_actions.push_back(std::move(action));
            };
            click("terrain_rail");
            click("terrain_tool_heat");
            click("terrain_tool_add");
            click("terrain_material");
            click(std::format("terrain_material:{}", choice.m_key));
            click("terrain_mode");
            click("terrain_continuous");
            TerrainSurfaceAction radius{};
            radius.m_item = "terrain_radius";
            radius.m_text = "4";
            radius.m_kind = ETerrainSurfaceAction::number;
            input.m_actions.push_back(std::move(radius));

            probe.m_world = m_driver->terrainBrushObservation().m_world;
            probe.m_material = material->m_numeric_id;
            probe.m_prepared = true;
            input.m_evidence += std::format(
                "fixture world={} seam_axis={} seam_cell={} chunk_edge={} material={}({}) "
                "radius_cells=4 cancel_radius_cells=32\n",
                probe.m_world, probe.m_horizontal ? "y" : "x", probe.m_seam, sim::kChunkEdge, choice.m_key,
                probe.m_material);
            const auto bounds = terrainFixtureRegion_(input.m_fixture_origin);
            if (not bounds) {
                unavailableTerrainReplay_(probe, "chosen 48x48 seam fixture is outside the live viewport or chrome");
                return false;
            }

            recordTerrainFixtureRegion_(input, "replay", input.m_fixture_origin, *bounds);
            for (u32 index = 0u; index < probe.m_path.size(); ++index) {
                if (not recordTerrainFixturePoint_(input, "replay_path", index, probe.m_path[index])) {
                    unavailableTerrainReplay_(
                        probe, "replay path is outside the world, live client viewport or chrome");
                    return false;
                }
            }

            return true;
        }

        [[nodiscard]] bool observeTerrainReplayHistory_(TerrainReplayProbe &probe, const bool include_cancel) {
            auto &input = probe.m_input;
            const auto history = m_driver->terrainBrushHistory();
            if (history.m_dropped != 0u) {
                failTerrainSurface_(input, "replay history overflowed; ordered evidence is incomplete");
                return false;
            }

            u64 sequence = 0u, segment = 0u, wave = 0u;
            u64 cancel_tail = 0u, cancel_wave_end = 0u, cancel_segment = 0u, cancel_wave = 0u;
            std::size_t writes = 0u, left = 0u, right = 0u, births = 0u, refusals = 0u;
            std::size_t partial = 0u, discarded = 0u, cancel_writes = 0u;
            for (const auto &record: history.m_records.subspan(input.m_history_begin)) {
                if (record.m_stroke != input.m_stroke and
                    (not include_cancel or record.m_stroke != probe.m_cancel_stroke)) {
                    continue;
                }

                if (record.m_world != probe.m_world or record.m_released_sequence < sequence) {
                    failTerrainSurface_(input, "replay history changed world or regressed its released sequence");
                    return false;
                }

                sequence = record.m_released_sequence;
                if (const auto *const release = std::get_if<colony::TerrainBrushStrokeRelease>(&record.m_event)) {
                    if (record.m_stroke == input.m_stroke) {
                        probe.m_tail = release->m_tail_segment;
                        probe.m_wave_end = release->m_wave_end;
                    } else {
                        cancel_tail = release->m_tail_segment;
                        cancel_wave_end = release->m_wave_end;
                    }
                }

                if (const auto *const release = std::get_if<colony::TerrainBrushWaveRelease>(&record.m_event)) {
                    if (release->m_apply_begin > release->m_apply_end or
                        release->m_apply_end > release->m_width * release->m_height or
                        release->m_selected_through > release->m_width * release->m_height) {
                        failTerrainSurface_(input, "replay partial-wave release has an invalid cursor range");
                        return false;
                    }

                    partial += release->m_remainder == colony::ETerrainWaveRemainder::retained ? 1u : 0u;
                    discarded += release->m_remainder == colony::ETerrainWaveRemainder::discarded ? 1u : 0u;
                }

                refusals += std::holds_alternative<colony::TerrainBrushCellRefusal>(record.m_event) or
                                    std::holds_alternative<colony::TerrainBrushSegmentRefusal>(record.m_event)
                                ? 1u
                                : 0u;
                const auto *const write = std::get_if<colony::TerrainBrushWrite>(&record.m_event);
                if (not write) {
                    continue;
                }

                births += write->m_birth_reserved ? 1u : 0u;
                if (record.m_stroke == probe.m_cancel_stroke) {
                    if (record.m_segment == 0u or
                        record.m_segment < cancel_segment or
                        record.m_wave < cancel_wave or
                        write->m_new_id != 0u) {
                        failTerrainSurface_(input, "cancelled erosion writes are not in admitted segment/wave order");
                        return false;
                    }

                    cancel_segment = record.m_segment;
                    cancel_wave = record.m_wave;
                    ++cancel_writes;
                    continue;
                }

                if (record.m_segment == 0u or
                    record.m_segment < segment or
                    record.m_wave < wave or
                    write->m_new_id != probe.m_material) {
                    failTerrainSurface_(input, "native replay write order or selected paint material is incorrect");
                    return false;
                }

                segment = record.m_segment;
                wave = record.m_wave;
                ++writes;
                const u32 across = probe.m_horizontal ? write->m_cell.m_y : write->m_cell.m_x;
                left += across < probe.m_seam ? 1u : 0u;
                right += across >= probe.m_seam ? 1u : 0u;
            }

            if (writes == 0u or
                left == 0u or
                right == 0u or
                probe.m_tail == 0u or
                segment > probe.m_tail or
                wave >= probe.m_wave_end or
                (refusals == 0u and partial == 0u) or
                (include_cancel and cancel_tail == 0u)) {
                failTerrainSurface_(
                    input, "replay is missing seam writes, pressure evidence or an admitted release tail");
                return false;
            }

            for (const auto &record: history.m_records.subspan(probe.m_cancel_begin)) {
                if (include_cancel and
                    record.m_stroke == probe.m_cancel_stroke and
                    std::holds_alternative<colony::TerrainBrushWrite>(record.m_event) and
                    (record.m_segment > cancel_tail or record.m_wave >= cancel_wave_end)) {
                    failTerrainSurface_(input, "cancelled stroke wrote beyond its admitted tail");
                    return false;
                }
            }

            // Preserve each record in append order, with its native payload.
            for (std::size_t index = probe.m_logged_records; index < history.m_records.size(); ++index) {
                const auto &record = history.m_records[index];
                input.m_evidence += std::format(
                    "history index={} world={} stroke={} wave={} segment={} released_sequence={} ", index,
                    record.m_world, record.m_stroke, record.m_wave, record.m_segment, record.m_released_sequence);
                std::visit(
                    [&](const auto &event) {
                        using T = std::remove_cvref_t<decltype(event)>;
                        if constexpr (std::is_same_v<T, colony::TerrainBrushWrite>) {
                            input.m_evidence += std::format(
                                "event=write cell=({},{}) old_id={} new_id={} birth_reserved={} old_k={} new_k={}\n",
                                event.m_cell.m_x, event.m_cell.m_y, event.m_old_id, event.m_new_id,
                                event.m_birth_reserved, event.m_old_k, event.m_new_k);
                        } else if constexpr (std::is_same_v<T, colony::TerrainBrushCellRefusal>) {
                            input.m_evidence += std::format(
                                "event=cell_refusal cell=({},{}) reason={}\n", event.m_cell.m_x, event.m_cell.m_y,
                                static_cast<int>(event.m_reason));
                        } else if constexpr (std::is_same_v<T, colony::TerrainBrushSegmentRefusal>) {
                            input.m_evidence += std::format(
                                "event=segment_refusal from=({},{}) to=({},{}) reason={}\n", event.m_from.m_x,
                                event.m_from.m_y, event.m_to.m_x, event.m_to.m_y, static_cast<int>(event.m_reason));
                        } else if constexpr (std::is_same_v<T, colony::TerrainBrushWaveRelease>) {
                            input.m_evidence += std::format(
                                "event=wave_release min=({},{}) width={} height={} apply_begin={} apply_end={} "
                                "selected_through={} remainder={} resumed={}\n",
                                event.m_min.m_x, event.m_min.m_y, event.m_width, event.m_height, event.m_apply_begin,
                                event.m_apply_end, event.m_selected_through, static_cast<u32>(event.m_remainder),
                                event.m_resumed);
                        } else {
                            input.m_evidence += std::format(
                                "event=stroke_release tail_segment={} wave_end={}\n", event.m_tail_segment,
                                event.m_wave_end);
                        }
                    },
                    record.m_event);
            }

            probe.m_logged_records = history.m_records.size();
            input.m_evidence += std::format(
                "history_summary writes={} seam_left_writes={} seam_right_writes={} births={} refusals={} "
                "partial_releases={} discarded_releases={} release_tail={} release_wave_end={} "
                "max_write_segment={} max_write_wave={} cancel_stroke={} cancel_writes={} cancel_tail={} "
                "cancel_wave_end={} cancel_max_write_segment={} cancel_max_write_wave={} dropped={} "
                "ordered=true no_write_beyond_tail=true\n",
                writes, left, right, births, refusals, partial, discarded, probe.m_tail, probe.m_wave_end, segment,
                wave, probe.m_cancel_stroke, cancel_writes, cancel_tail, cancel_wave_end, cancel_segment, cancel_wave,
                history.m_dropped);
            return true;
        }

        void advanceTerrainReplayProbe_(TerrainReplayProbe &probe) {
            auto &input = probe.m_input;
            if (input.m_complete or input.m_failed or m_exercise_ui.m_frame <= input.m_ui_frame) {
                return;
            }

            if (not probe.m_prepared and not prepareTerrainReplay_(probe)) {
                return;
            }

            if (m_driver->terrainBrushObservation().m_world != probe.m_world) {
                failTerrainSurface_(input, "presented world changed during the native replay");
                return;
            }

            if (input.m_action < input.m_actions.size()) {
                if (advanceTerrainSurfaceWidget_(input, input.m_actions[input.m_action])) {
                    ++input.m_action;
                    input.m_phase = 0u;
                    input.m_ui_frame = m_exercise_ui.m_frame;
                }

                return;
            }

            std::array<float2, 4u> clients;
            for (u32 index = 0u; index < clients.size(); ++index) {
                const auto client = terrainSurfaceClient_(probe.m_path[index]);
                if (not client) {
                    std::ignore = recordTerrainFixturePoint_(input, "replay_path", index, probe.m_path[index]);
                    if (probe.m_stage <= 1u) {
                        unavailableTerrainReplay_(
                            probe, "replay path is outside the world, live viewport or chrome before mouse-down");
                    } else {
                        failTerrainSurface_(
                            input,
                            "fixture_precondition_unmet=replay path is outside the world, live viewport or chrome");
                    }
                    return;
                }

                clients[index] = *client;
            }

            const auto queue = [&](const std::span<const ExerciseWindowInput> events) {
                if (queueTerrainSurface_(input, events)) {
                    ++probe.m_stage;
                }
            };
            const auto quiet = [&] {
                return m_exercise_ui.m_frame >= input.m_settled_frame + 3u and
                       m_exercise_driver_updates > input.m_settled_updates;
            };
            const auto no_later_writes = [&](const u64 stroke) {
                for (const auto &record: m_driver->terrainBrushHistory().m_records.subspan(input.m_settled_records)) {
                    if (record.m_stroke == stroke and
                        std::holds_alternative<colony::TerrainBrushWrite>(record.m_event)) {
                        failTerrainSurface_(input, "replay stroke wrote after its settled release/cancel");
                        return false;
                    }
                }

                return true;
            };

            switch (probe.m_stage) {
                case 0u: {
                    const auto bounds = terrainFixtureRegion_(input.m_fixture_origin);
                    if (not bounds) {
                        unavailableTerrainReplay_(
                            probe, "replay 48x48 fixture no longer fits the live client viewport outside chrome");
                        return;
                    }

                    recordTerrainFixtureRegion_(input, "replay_start", input.m_fixture_origin, *bounds);
                    for (u32 index = 0u; index < probe.m_path.size(); ++index) {
                        if (not recordTerrainFixturePoint_(input, "replay_start_path", index, probe.m_path[index])) {
                            unavailableTerrainReplay_(probe, "replay start point is outside the live client viewport");
                            return;
                        }
                    }

                    input.m_history_begin = m_driver->terrainBrushHistory().m_records.size();
                    probe.m_logged_records = input.m_history_begin;
                    probe.m_before_slices = m_driver->terrainBrushObservation().m_released_slices;
                    input.m_world_press = {};
                    ++probe.m_stage;
                    input.m_ui_frame = m_exercise_ui.m_frame;
                    break;
                }
                case 1u: {
                    std::ignore = advanceTerrainWorldPress_(
                        input, clients[0u], EExerciseMouseButton::left, "replay_paint");
                    if (input.m_world_press.m_phase == EExerciseWorldPress::await_admission or
                        input.m_world_press.m_phase == EExerciseWorldPress::admitted) {
                        ++probe.m_stage;
                    }
                    break;
                }
                case 2u: {
                    if (not advanceTerrainWorldPress_(input, clients[0u], EExerciseMouseButton::left, "replay_paint")) {
                        return;
                    }

                    input.m_stroke = input.m_world_press.m_stroke;
                    const std::array<ExerciseWindowInput, 2u> events{
                        ExercisePointerMove{clients[1u]}, ExercisePointerMove{clients[2u]}};
                    queue(events);
                    break;
                }
                case 3u: {
                    const auto observed = m_driver->terrainBrushObservation();
                    if (observed.m_held_stroke != input.m_stroke) {
                        failTerrainSurface_(input, "replay stroke closed before its stationary hold");
                        return;
                    }

                    if (observed.m_released_slices <= probe.m_before_slices) {
                        return;
                    }

                    std::size_t writes = 0u;
                    for (const auto &record: m_driver->terrainBrushHistory().m_records.subspan(input.m_history_begin)) {
                        writes += record.m_stroke == input.m_stroke and
                                          std::holds_alternative<colony::TerrainBrushWrite>(record.m_event)
                                      ? 1u
                                      : 0u;
                    }

                    for (u32 index = 0u; index < 3u; ++index) {
                        const auto point = probe.m_path[index];
                        const auto cell = m_driver->grid().getCell(
                            {static_cast<u32>(point.m_x), static_cast<u32>(point.m_y)});
                        if (not cell or cell->m_element != probe.m_material or writes == 0u) {
                            return;
                        }
                    }

                    probe.m_hold_frame = m_exercise_ui.m_frame;
                    probe.m_hold_updates = m_exercise_driver_updates;
                    input.m_evidence += std::format(
                        "mid_hold_progress=true stroke={} held_stroke={} writes={} released_slices={} "
                        "released_sequence={} ui={} driver_updates={} grid_centres_match_material=true mouse_up_sent=false\n",
                        input.m_stroke, observed.m_held_stroke, writes, observed.m_released_slices,
                        observed.m_released_sequence, probe.m_hold_frame, probe.m_hold_updates);
                    ++probe.m_stage;
                    break;
                }
                case 4u: {
                    if (m_exercise_ui.m_frame < probe.m_hold_frame + 3u or
                        m_exercise_driver_updates <= probe.m_hold_updates) {
                        return;
                    }

                    if (m_driver->terrainBrushObservation().m_held_stroke != input.m_stroke) {
                        failTerrainSurface_(input, "stationary hold lost its writer stroke before pressure");
                        return;
                    }

                    // More distinct bends than the bounded writer admits in
                    // one dispatch. No driver update is interleaved into this batch.
                    std::vector<ExerciseWindowInput> events{};
                    events.emplace_back(ExercisePointerMove{clients[3u]});
                    probe.m_pressure_samples = 256u;
                    for (u32 index = 0u; index < probe.m_pressure_samples; ++index) {
                        events.emplace_back(ExercisePointerMove{clients[index % 2u == 0u ? 0u : 3u]});
                    }

                    input.m_evidence += std::format(
                        "stationary_hold ui_begin={} ui_end={} driver_updates_begin={} driver_updates_end={} "
                        "pressure_samples={} pressure_batch_bends={}\n",
                        probe.m_hold_frame, m_exercise_ui.m_frame, probe.m_hold_updates, m_exercise_driver_updates,
                        probe.m_pressure_samples, events.size());
                    queue(events);
                    break;
                }
                case 5u: {
                    bool pressure_refused = false;
                    for (const auto &record: m_driver->terrainBrushHistory().m_records.subspan(input.m_history_begin)) {
                        if (record.m_stroke != input.m_stroke) {
                            continue;
                        }

                        const auto *const refusal = std::get_if<colony::TerrainBrushSegmentRefusal>(&record.m_event);
                        pressure_refused = pressure_refused or
                                           (refusal and refusal->m_reason == std::errc::no_buffer_space);
                        if (const auto *const release = std::get_if<colony::TerrainBrushStrokeRelease>(
                                &record.m_event)) {
                            probe.m_tail = release->m_tail_segment;
                            probe.m_wave_end = release->m_wave_end;
                        }
                    }

                    if (not pressure_refused or probe.m_tail == 0u) {
                        return;
                    }

                    probe.m_gap_begin = m_driver->terrainBrushHistory().m_records.size();
                    probe.m_gap_frame = m_exercise_ui.m_frame;
                    probe.m_hold_updates = m_exercise_driver_updates;
                    input.m_evidence += std::format(
                        "pressure_refused=true reason=no_buffer_space gap_begin_index={} gap_ui={} "
                        "admitted_tail={} wave_end={} queued_bends={} mouse_up_sent=false "
                        "release_tail_source=pressure_refusal_then_native_mouse_up\n",
                        probe.m_gap_begin, probe.m_gap_frame, probe.m_tail, probe.m_wave_end,
                        m_driver->terrainBrushObservation().m_queued_bends);
                    const std::array events{ExerciseWindowInput{ExercisePointerMove{clients[1u]}}};
                    queue(events);
                    break;
                }
                case 6u: {
                    if (m_exercise_ui.m_frame < probe.m_gap_frame + 3u or
                        m_exercise_driver_updates <= probe.m_hold_updates) {
                        return;
                    }

                    for (const auto &record: m_driver->terrainBrushHistory().m_records.subspan(probe.m_gap_begin)) {
                        if (record.m_stroke == input.m_stroke and
                            (record.m_segment > probe.m_tail or
                                std::holds_alternative<colony::TerrainBrushSegmentRefusal>(record.m_event))) {
                            failTerrainSurface_(input, "refused stroke bridged its queue-pressure input gap");
                            return;
                        }
                    }

                    input.m_evidence += std::format(
                        "gap_not_bridged=true gap_ui_begin={} gap_ui_end={} mouse_up_ui={}\n", probe.m_gap_frame,
                        m_exercise_ui.m_frame, m_exercise_ui.m_frame);
                    const std::array events{ExerciseWindowInput{ExerciseMouseButton{false}}};
                    queue(events);
                    break;
                }
                case 7u:
                    if (m_driver->editPending() or
                        m_driver->terrainBrushObservation().m_queued_bends != 0u or
                        m_driver->terrainBrushObservation().m_held_stroke != 0u) {
                        return;
                    }

                    if (observeTerrainReplayHistory_(probe, false)) {
                        input.m_settled_records = m_driver->terrainBrushHistory().m_records.size();
                        input.m_settled_frame = m_exercise_ui.m_frame;
                        input.m_settled_updates = m_exercise_driver_updates;
                        ++probe.m_stage;
                    }
                    break;
                case 8u: {
                    if (not quiet() or not no_later_writes(input.m_stroke)) {
                        return;
                    }

                    TerrainSurfaceAction radius{};
                    radius.m_item = "terrain_radius";
                    radius.m_text = "32";
                    radius.m_kind = ETerrainSurfaceAction::number;
                    if (advanceTerrainSurfaceWidget_(input, radius)) {
                        input.m_phase = 0u;
                        input.m_evidence += std::format(
                            "release_tail_drained=true no_later_writes=true settled_ui={} observed_ui={} "
                            "settled_driver_updates={} observed_driver_updates={}\n",
                            input.m_settled_frame, m_exercise_ui.m_frame, input.m_settled_updates,
                            m_exercise_driver_updates);
                        ++probe.m_stage;
                    }
                    break;
                }
                case 9u: {
                    probe.m_cancel_begin = m_driver->terrainBrushHistory().m_records.size();
                    input.m_world_press = {};
                    ++probe.m_stage;
                    input.m_ui_frame = m_exercise_ui.m_frame;
                    break;
                }
                case 10u: {
                    std::ignore = advanceTerrainWorldPress_(
                        input, clients[1u], EExerciseMouseButton::right, "replay_cancel");
                    if (input.m_world_press.m_phase == EExerciseWorldPress::await_admission or
                        input.m_world_press.m_phase == EExerciseWorldPress::admitted) {
                        ++probe.m_stage;
                    }
                    break;
                }
                case 11u: {
                    if (not advanceTerrainWorldPress_(
                            input, clients[1u], EExerciseMouseButton::right, "replay_cancel")) {
                        return;
                    }

                    probe.m_cancel_stroke = input.m_world_press.m_stroke;
                    if (probe.m_cancel_stroke <= input.m_stroke) {
                        failTerrainSurface_(input, "second replay stroke did not acquire a new writer identity");
                        return;
                    }

                    // Escape must cancel before the secondary mouse-up below.
                    const std::array<ExerciseWindowInput, 3u> events{
                        ExercisePointerMove{clients[0u]}, ExercisePointerMove{clients[3u]},
                        ExerciseKey{EKeyboardKey::escape, true}};
                    queue(events);
                    break;
                }
                case 12u: {
                    if (m_tool.m_held or m_tool.m_terrain or m_driver->terrainBrushObservation().m_held_stroke != 0u) {
                        return;
                    }

                    input.m_evidence += std::format(
                        "cancel_confirmed_before_mouse_up=true cancel_stroke={} ui={} "
                        "gesture_held=false writer_held_stroke=0\n",
                        probe.m_cancel_stroke, m_exercise_ui.m_frame);
                    const std::array<ExerciseWindowInput, 2u> events{
                        ExerciseKey{EKeyboardKey::escape, false},
                        ExerciseMouseButton{false, EExerciseMouseButton::right}};
                    queue(events);
                    break;
                }
                case 13u:
                    if (m_driver->editPending() or m_driver->terrainBrushObservation().m_queued_bends != 0u) {
                        return;
                    }

                    if (observeTerrainReplayHistory_(probe, true)) {
                        input.m_settled_records = m_driver->terrainBrushHistory().m_records.size();
                        input.m_settled_frame = m_exercise_ui.m_frame;
                        input.m_settled_updates = m_exercise_driver_updates;
                        ++probe.m_stage;
                    }
                    break;
                default:
                    if (not quiet() or
                        not no_later_writes(input.m_stroke) or
                        not no_later_writes(probe.m_cancel_stroke)) {
                        return;
                    }

                    input.m_evidence += std::format(
                        "cancel_settled=true no_later_writes=true settled_ui={} observed_ui={} "
                        "settled_driver_updates={} observed_driver_updates={} "
                        "multi_cadence_identity_owner=GPU whole-state differential\n",
                        input.m_settled_frame, m_exercise_ui.m_frame, input.m_settled_updates,
                        m_exercise_driver_updates);
                    input.m_complete = true;
                    break;
            }
        }

        [[nodiscard]] std::string terrainWriterObservation_() const {
            if (not m_driver) {
                return "writer_observation driver_available=false\n";
            }

            const auto writer = m_driver->terrainBrushObservation();
            const bool surface = m_exercise_terrain_surface.has_value();
            const auto action = surface ? m_exercise_terrain_surface->m_action
                                        : m_exercise_terrain_replay->m_input.m_action;
            const auto phase = surface ? m_exercise_terrain_surface->m_phase : m_exercise_terrain_replay->m_stage;
            const auto &start = surface ? m_exercise_terrain_surface->m_world_press
                                        : m_exercise_terrain_replay->m_input.m_world_press;
            const auto ui = getServices().tryGet<IUIService>();
            const bool captured = ui and ui->hasMouseCaptureUnlessPopupClose();
            const auto cursor_pick = pickTerrainPoint_(m_tool.m_cursor_client);
            const bool press_observed = start.m_attempts != 0u and m_exercise_press_pick.m_serial > start.m_pick_before;
            return std::format(
                "writer_observation probe={} action={} phase={} ui={} driver_available=true world={} "
                "queued_bends={} refused_count={} last_refusal={} last_refusal_category={} last_refusal_message=\"{}\" "
                "held_stroke={} released_stroke={} released_sequence={} released_wave={} released_slices={} "
                "paused={} edit_pending={} erosion_frozen={} last_slice_visits={} last_slice_writes={} last_slice_owners={} "
                "ui_active={} ui_popup={} ui_primary_down={} ui_mouse_capture={} game_held={} "
                "world_press_phase={} world_press_attempts={} world_press_waits={} game_cursor=({},{}) "
                "game_cursor_pick_valid={} game_cursor_picked_native={} press_pick_observed={} "
                "press_pick_serial={} press_pick_valid={} press_picked_native={} actual_press_client=({},{}) "
                "actual_press_pick_ui={}\n",
                surface ? "surface" : "replay", action, phase, m_exercise_ui.m_frame, writer.m_world,
                writer.m_queued_bends, writer.m_refused, writer.m_last_refusal.value(),
                writer.m_last_refusal.category().name(), writer.m_last_refusal.message(), writer.m_held_stroke,
                writer.m_released_stroke, writer.m_released_sequence, writer.m_released_wave, writer.m_released_slices,
                m_driver->paused(), m_driver->editPending(), writer.m_erosion_frozen, writer.m_last_slice.m_visits,
                writer.m_last_slice.m_writes, writer.m_last_slice.m_owners, m_exercise_ui.m_active,
                m_exercise_ui.m_popup, m_exercise_ui.m_primary_down, captured, m_tool.m_held,
                static_cast<u32>(start.m_phase), start.m_attempts, start.m_waits, m_tool.m_cursor_client.x,
                m_tool.m_cursor_client.y, cursor_pick.has_value(),
                cursor_pick ? std::format("({},{})", cursor_pick->m_x, cursor_pick->m_y) : "null", press_observed,
                m_exercise_press_pick.m_serial, press_observed and m_exercise_press_pick.m_point.has_value(),
                not press_observed ? std::string{"unobserved"}
                : m_exercise_press_pick.m_point
                    ? std::format("({},{})", m_exercise_press_pick.m_point->m_x, m_exercise_press_pick.m_point->m_y)
                    : std::string{"null"},
                m_exercise_press_pick.m_client.x, m_exercise_press_pick.m_client.y,
                press_observed ? m_exercise_press_pick.m_ui_frame : 0u);
        }

        [[nodiscard]] game::DisplayExerciseObservation buildDisplayExerciseObservation_() {
            game::DisplayExerciseObservation observation{};

            if (m_display_exercise->needsCapabilities()) {
                if (auto capabilities = displayCapabilities()) {
                    m_exercise_capabilities = std::move(*capabilities);
                    m_exercise_capabilities_valid = true;
                    m_exercise_capabilities_error = {};
                } else {
                    m_exercise_capabilities = {};
                    m_exercise_capabilities_valid = false;
                    m_exercise_capabilities_error = capabilities.error();
                }
            }
            if (m_display_exercise->needsCapabilities()) {
                observation.m_capabilities = m_exercise_capabilities;
                observation.m_capabilities_available = m_exercise_capabilities_valid;
                observation.m_capabilities_error = m_exercise_capabilities_error;
            }

            observation.m_committed = displayController().committed();
            observation.m_frame_trace = frameTrace();
            observation.m_settings_revision = displayController().resolved().m_revision;
            observation.m_surface_generation = displayController().applied().m_generation;
            observation.m_transaction_pending = displayController().pending().has_value();
            observation.m_ack_settled = not m_ui_state.m_display.m_watch_ack;
            observation.m_confirm_armed = m_ui_state.m_display.m_confirm.m_armed;
            observation.m_confirm_seconds_left = m_ui_state.m_display.m_confirm.m_seconds_left;

            observation.m_action_submitted = m_exercise_action_submitted;
            observation.m_action_error = m_exercise_action_error;
            observation.m_action_message = m_exercise_action_message;
            if (not observation.m_action_error and m_ui_state.m_notice.m_error) {
                observation.m_action_error = m_ui_state.m_notice.m_error;
                observation.m_action_message = m_ui_state.m_display.m_last_error.empty()
                                                   ? m_ui_state.m_notice.m_text
                                                   : m_ui_state.m_display.m_last_error;
            }

            if (auto geometry = displayWindowGeometry()) {
                observation.m_logical_extent = geometry->m_size;
                observation.m_framebuffer_extent = geometry->m_framebuffer_size;
                observation.m_fullscreen = geometry->m_fullscreen;
                observation.m_monitor = std::move(geometry->m_monitor);
                observation.m_refresh_hz = geometry->m_refresh_hz;
            } else if (not observation.m_action_error) {
                observation.m_action_error = geometry.error();
                observation.m_action_message = "window geometry unavailable";
            }

            observation.m_focused = m_window_focused;
            observation.m_iconified = m_exercise_iconified;
            observation.m_focus_losses = m_exercise_focus_losses;
            observation.m_iconify_events = m_exercise_iconify_events;
            const DisplayView display_view = displayView();
            observation.m_background_priority = display_view.m_background_priority;
            observation.m_throttle_active = display_view.m_throttle_active;

            observation.m_world_ready = m_driver and m_driver_ready and not m_world_modal and m_world_published;
            observation.m_presented_frame = m_exercise_presented_frame;
            observation.m_presented_generation = m_exercise_presented_generation;
            observation.m_presented_world = m_exercise_presented_world;
            observation.m_presented_inspection = m_exercise_presented_inspection;
            observation.m_presented_inspection_settings = m_exercise_presented_inspection_settings;
            observation.m_live_revision = m_exercise_live_revision;
            observation.m_presented_live_revision = m_exercise_presented_live_revision;
            observation.m_history_available = m_exercise_history_available;
            observation.m_history_established = m_exercise_history_established;
            observation.m_history_reset_count = m_exercise_history_reset_count;
            observation.m_history_last_reset = m_exercise_history_last_reset;

            observation.m_live_world_light = m_ui_state.m_world_light;
            observation.m_live_pixel = game::PixelDisplaySettings{m_ui_state.m_pixel_scale};
            observation.m_live_post = m_ui_state.m_post;

            observation.m_capture_complete = m_exercise_capture_complete;
            observation.m_capture_error = m_exercise_capture_error;
            observation.m_capture_path = m_exercise_capture_path;
            if (m_exercise_terrain_toolbar) {
                observation.m_terrain_toolbar_complete = m_exercise_terrain_toolbar->m_step ==
                                                         ETerrainToolbarStep::complete;
                observation.m_terrain_toolbar_evidence = m_exercise_terrain_toolbar->m_evidence;
            }
            if (m_exercise_terrain_surface) {
                observation.m_terrain_toolbar_complete = m_exercise_terrain_surface->m_complete;
                observation.m_terrain_toolbar_evidence = m_exercise_terrain_surface->m_evidence;
                observation.m_terrain_fixture_unavailable = m_exercise_terrain_surface->m_fixture_unavailable;
            }
            if (m_exercise_terrain_replay) {
                observation.m_terrain_toolbar_complete = m_exercise_terrain_replay->m_input.m_complete;
                observation.m_terrain_toolbar_evidence = m_exercise_terrain_replay->m_input.m_evidence;
                observation.m_terrain_fixture_unavailable = m_exercise_terrain_replay->m_fixture_unavailable;
            }

            if (m_exercise_terrain_surface or m_exercise_terrain_replay) {
                // completeStep_ retains this final live snapshot on timeout
                // as well as on success/failure, without growing probe history.
                observation.m_terrain_toolbar_evidence += terrainWriterObservation_();
            }

            observation.m_save_complete = m_exercise_save_complete;
            observation.m_save_error = m_exercise_save_error;
            observation.m_reload_complete = m_exercise_reload_complete;
            observation.m_reload_error = m_exercise_reload_error;
            observation.m_reload_display = m_exercise_reload_display;
            observation.m_reload_world_light = m_exercise_reload_world_light;
            observation.m_reload_pixel = m_exercise_reload_pixel;
            observation.m_reload_post = m_exercise_reload_post;

            observation.m_close_requested = m_close_requested.load(std::memory_order_acquire);
            observation.m_shutdown_error = m_input_error;

            observation.m_startup_display = m_display_baseline.m_value;
            observation.m_startup_world_light = m_exercise_startup_world_light;
            observation.m_startup_pixel = m_exercise_startup_pixel;
            observation.m_startup_post = m_exercise_startup_post;
            observation.m_cli_assignments = m_exercise_cli_assignments;

            observation.m_backend = m_exercise_backend;
            observation.m_gpu = m_exercise_gpu;
            observation.m_executable_path = m_exercise_executable_path;
            observation.m_executable_bytes = m_exercise_executable_bytes;
            return observation;
        }

        void executeDisplayExerciseAction_(const game::DisplayExerciseAction &action) {
            m_exercise_terrain_toolbar.reset();
            if (m_exercise_terrain_surface and
                not m_exercise_terrain_surface->m_complete and
                not m_exercise_terrain_surface->m_failed) {
                failTerrainSurface_(*m_exercise_terrain_surface, "surface probe ended before input settlement");
            }

            m_exercise_terrain_surface.reset();
            if (m_exercise_terrain_replay and
                not m_exercise_terrain_replay->m_input.m_complete and
                not m_exercise_terrain_replay->m_input.m_failed) {
                failTerrainSurface_(m_exercise_terrain_replay->m_input, "native replay ended before input settlement");
            }

            m_exercise_terrain_replay.reset();
            m_exercise_action_submitted = false;
            m_exercise_action_error = {};
            m_exercise_action_message.clear();
            m_ui_state.m_notice = {};
            m_ui_state.m_display.m_last_error.clear();

            // The panel's Apply/Reset/Revert use the same once-a-second
            // capability/geometry telemetry cache. With the Display window
            // closed nothing refreshes it, so refresh through that exact
            // production path before a transactional dispatch rather than
            // substituting an exercise-only policy or private setter.
            if (action.m_kind == game::EDisplayExerciseActionKind::apply_display or
                action.m_kind == game::EDisplayExerciseActionKind::invalid_draft or
                action.m_kind == game::EDisplayExerciseActionKind::revert_display or
                action.m_kind == game::EDisplayExerciseActionKind::reset_display) {
                std::ignore = refreshDisplayMonitors_();
            }

            const auto captureResult = [this]() {
                m_exercise_action_submitted = m_ui_state.m_display.m_watch_ack;
                if (m_ui_state.m_notice.m_error) {
                    m_exercise_action_error = m_ui_state.m_notice.m_error;
                    m_exercise_action_message = m_ui_state.m_display.m_last_error.empty()
                                                    ? m_ui_state.m_notice.m_text
                                                    : m_ui_state.m_display.m_last_error;
                }
            };

            switch (action.m_kind) {
                case game::EDisplayExerciseActionKind::apply_display:
                case game::EDisplayExerciseActionKind::invalid_draft:
                    m_ui_state.m_display.m_draft = action.m_draft;
                    m_ui_state.m_display.m_synced = true;
                    applyIntent_(colony::ColonyIntent{0u, colony::EColonyIntent::display_apply, false});
                    captureResult();
                    break;
                case game::EDisplayExerciseActionKind::keep_display:
                    applyIntent_(colony::ColonyIntent{0u, colony::EColonyIntent::display_keep, false});
                    break;
                case game::EDisplayExerciseActionKind::revert_display:
                    applyIntent_(colony::ColonyIntent{0u, colony::EColonyIntent::display_revert, false});
                    captureResult();
                    break;
                case game::EDisplayExerciseActionKind::reset_display:
                    applyIntent_(colony::ColonyIntent{0u, colony::EColonyIntent::display_reset_overrides, false});
                    captureResult();
                    break;
                case game::EDisplayExerciseActionKind::save_display:
                    applyIntent_(colony::ColonyIntent{0u, colony::EColonyIntent::display_save, false});
                    m_exercise_save_complete = true;
                    m_exercise_save_error = m_ui_state.m_notice.m_error;
                    break;
                case game::EDisplayExerciseActionKind::live_picture:
                    m_ui_state.m_world_light = action.m_world_light;
                    m_ui_state.m_pixel_scale = action.m_pixel.m_pixel_scale;
                    m_ui_state.m_post = action.m_post;
                    ++m_exercise_live_revision;
                    break;
                case game::EDisplayExerciseActionKind::reset_live_picture:
                    applyIntent_(colony::ColonyIntent{0u, colony::EColonyIntent::reset_lighting_post, false});
                    ++m_exercise_live_revision;
                    break;
                case game::EDisplayExerciseActionKind::restore_live_baseline:
                    m_ui_state.m_world_light = m_exercise_startup_world_light;
                    m_ui_state.m_pixel_scale = m_exercise_startup_pixel.m_pixel_scale;
                    m_ui_state.m_post = m_exercise_startup_post;
                    ++m_exercise_live_revision;
                    break;
                case game::EDisplayExerciseActionKind::minimize_window:
                    if (const safe_ptr<IWindowService> windows = getServices().tryGet<IWindowService>();
                        windows.isValid()) {
                        const SharedWindow &main = windows->getMainWindow();
                        if (main.isValid()) {
                            windows->iconifyWindow(*main);
                        }
                    }
                    break;
                case game::EDisplayExerciseActionKind::restore_window:
                    if (const safe_ptr<IWindowService> windows = getServices().tryGet<IWindowService>();
                        windows.isValid()) {
                        const SharedWindow &main = windows->getMainWindow();
                        if (main.isValid()) {
                            windows->restoreWindow(*main);
                            windows->focusWindow(*main);
                        }
                    }
                    break;
                case game::EDisplayExerciseActionKind::reload_overlay: reloadExerciseOverlay_(); break;
                case game::EDisplayExerciseActionKind::capture_image: armExerciseCapture_(action.m_image); break;
                case game::EDisplayExerciseActionKind::terrain_toolbar_roundtrip:
                    m_exercise_terrain_toolbar.emplace();
                    break;
                case game::EDisplayExerciseActionKind::terrain_brush_surface:
                    m_exercise_terrain_surface.emplace();
                    break;
                case game::EDisplayExerciseActionKind::terrain_continuous_replay:
                    m_exercise_terrain_replay.emplace();
                    break;
                case game::EDisplayExerciseActionKind::wait_suspension: break;
                case game::EDisplayExerciseActionKind::quit:
                    applyIntent_(colony::ColonyIntent{0u, colony::EColonyIntent::quit, false});
                    break;
            }
        }

        void armExerciseCapture_(const std::string_view image) {
            m_exercise_capture_complete = false;
            m_exercise_capture_error = {};
            m_exercise_capture_path.clear();
            m_exercise_capture_target = m_exercise_output / std::string{image};
            if (const std::error_code error = requestFrameCapture()) {
                m_exercise_capture_complete = true;
                m_exercise_capture_error = error;
                return;
            }
            m_exercise_capture_sequence = currentFrameCaptureSequence();
            m_exercise_capture_armed = true;
        }

        void settleExerciseCapture_(const RenderFrameResult &result) {
            if (not m_exercise_capture_armed or
                not result.m_surface_capture_attempted or
                result.m_surface_capture_sequence != m_exercise_capture_sequence) {
                return;
            }
            m_exercise_capture_armed = false;

            std::error_code error = result.m_surface_capture_error;
            if (not error and
                (not result.m_presented or result.m_dropped or result.m_error or not result.m_surface_pixels)) {
                error = std::make_error_code(std::errc::state_not_recoverable);
            }
            if (not error) {
                error = writeSurfacePng(*result.m_surface_pixels, m_exercise_capture_target);
            }
            m_exercise_capture_error = error;
            m_exercise_capture_complete = true;
            if (not error) {
                m_exercise_capture_path = m_exercise_capture_target.string();
            }
            // Only a clean completed capture re-arms the base one-shot; a
            // failed capture leaves later attempts reportable as failures
            // rather than fabricating an image.
            if (not error) {
                const std::error_code rearm = rearmFrameCapture();
                if (rearm) {
                    m_exercise_capture_error = rearm;
                }
            }
        }

        void reloadExerciseOverlay_() {
            m_exercise_reload_complete = true;
            m_exercise_reload_error = {};
            if (m_display_overlay_path.empty()) {
                m_exercise_reload_error = std::make_error_code(std::errc::no_such_file_or_directory);
                return;
            }

            config::Diagnostics diagnostics{};
            const char *reload_argv[]{"ppr"};
            auto invocation = game::resolveGameInvocationWithOverlay(
                1, const_cast<char **>(reload_argv), m_display_overlay_path, diagnostics);
            if (not invocation) {
                m_exercise_reload_error = std::make_error_code(std::errc::invalid_argument);
                return;
            }
            m_exercise_reload_display = invocation->m_display.m_value;
            m_exercise_reload_world_light = invocation->m_world_light.m_value;
            m_exercise_reload_pixel = invocation->m_pixel.m_value;
            m_exercise_reload_post = invocation->m_post.m_value;
        }

        void refreshExerciseIdentity_() {
            if (not m_display_exercise or m_exercise_identity_queried) {
                return;
            }
            m_exercise_identity_queried = true;
            if (const safe_ptr<IRhiService> rhi = getServices().tryGet<IRhiService>(); rhi.isValid()) {
                const rhi::DeviceInfo &info = rhi->getDevice().getInfo();
                if (info.apiName != nullptr) {
                    m_exercise_backend = info.apiName;
                }
                if (info.adapterName != nullptr) {
                    m_exercise_gpu = info.adapterName;
                }
            }
        }

        /// Tool selection keeps the dig invariant (armed == tool == dig).
        /// Build/lamp/demolish arm the footprint gesture the release commits.
        /// The Colony management view belongs to Inspect, so any other tool
        /// (or no tool) closes it. Switching tools cancels any held transient
        /// gesture. The terrain panel remembers its last selected action.
        void selectTool_(const colony::EColonyTool requested) noexcept {
            // Erosion is the secondary brush of Add / Erode, never a selection.
            const auto tool = requested == colony::EColonyTool::terrain_erode ? colony::EColonyTool::terrain_add
                                                                              : requested;
            if (tool == m_ui_state.m_tool) {
                return;
            }

            m_ui_state.m_tool = tool;
            if (tool != colony::EColonyTool::inspect) {
                m_ui_state.m_colony_open = false;
            }

            if (colony::isTerrainTool(tool)) {
                m_ui_state.m_terrain_tool = tool;
            }

            if (m_tool.m_held) {
                cancelToolGesture_();
            }

            switch (tool) {
                case colony::EColonyTool::push:
                    setStatus_("Push: hold LMB to push particles away from the brush centre.");
                    break;
                case colony::EColonyTool::pull:
                    setStatus_("Pull: hold LMB to pull particles toward the brush centre.");
                    break;
                case colony::EColonyTool::spawn: setStatus_("Spawn: click to add particles in clear terrain."); break;
                case colony::EColonyTool::destroy:
                    setStatus_("Destroy: click to remove particles inside the brush.");
                    break;
                case colony::EColonyTool::terrain_add: setStatus_("Terrain: left paints, right erodes."); break;
                case colony::EColonyTool::terrain_delete: setStatus_("Terrain: Delete"); break;
                case colony::EColonyTool::terrain_heat: setStatus_("Terrain: Heat"); break;
                case colony::EColonyTool::build_wall:
                    setStatus_("Wall: press and drag a rect, release to order.");
                    break;
                case colony::EColonyTool::build_lamp:
                    setStatus_("Lamp: click or drag a rect, release to order.");
                    break;
                case colony::EColonyTool::demolish:
                    setStatus_("Demolish: press and drag a rect, release to order.");
                    break;
                case colony::EColonyTool::none: setStatus_("Select a tool from the rail."); break;
                case colony::EColonyTool::inspect:
                default: setStatus_("Inspect: click a cell to pin it in the Inspector."); break;
            }
        }

        /// Esc chain - one honest action per press: stop follow first
        /// (hands the camera back before touching tools or selection),
        /// then a held world gesture, an active non-Inspect tool, the cell
        /// pin, the agent selection, Help, the Inspect tool, and otherwise
        /// no transient state.
        void cancelIntent_() noexcept {
            if (m_pan_controller and m_pan_controller->getFollowTarget().has_value()) {
                stopFollow_();
                return;
            }

            const bool holding_world = m_tool.m_held and m_tool.m_owner == EToolGestureOwner::world;
            if (holding_world) {
                cancelToolGesture_();
                return;
            }

            if (m_ui_state.m_tool != colony::EColonyTool::none and m_ui_state.m_tool != colony::EColonyTool::inspect) {
                selectTool_(colony::EColonyTool::none);
                return;
            }

            if (m_ui_state.m_pinned.has_value()) {
                m_ui_state.m_pinned.reset();
                return;
            }

            if (m_selected_agent.has_value()) {
                clearAgentSelection_();
                return;
            }

            if (m_ui_state.m_help_open) {
                m_ui_state.m_help_open = false;
                return;
            }

            if (m_ui_state.m_tool == colony::EColonyTool::inspect) {
                selectTool_(colony::EColonyTool::none);
                return;
            }

            cancelToolGesture_();
        }

        /// Inspector pin button: a pure toggle when a target exists, an
        /// honest notice when the pointer is not over the world. An agent
        /// selection consumes the press first (single selection model).
        void togglePin_() noexcept {
            if (m_ui_state.m_pinned.has_value()) {
                m_ui_state.m_pinned.reset();
                return;
            }
            if (m_selected_agent.has_value()) {
                clearAgentSelection_();
                return;
            }
            if (m_hover.m_world) {
                m_ui_state.m_pinned = m_hover.m_target;
                m_inspection_capture_requested = true;
                return;
            }
            postNotice_("Nothing under the pointer to pin", std::errc::invalid_argument);
        }

        /// Inspect click: runs right after acquireToolGesture_ on the same
        /// press, so it reuses that function's capture rule (a press over UI
        /// never touches the world selection). Colonists win over wall
        /// cells: an agent hit pins the agent key, a wall cell pins the
        /// cell (releasing any agent), and re-clicking the active selection
        /// releases it; a click off-world says so instead of silently
        /// doing nothing.
        void observeInspectPress_() noexcept {
            if (m_ui_state.m_tool != colony::EColonyTool::inspect) {
                return;
            }

            const safe_ptr<IUIService> ui = getServices().tryGet<IUIService>();
            if (ui and ui->hasMouseCaptureUnlessPopupClose()) {
                return;
            }

            const std::optional<sim::GlobalCellPos> cell = pickCell_(m_tool.m_cursor_client);
            if (not cell.has_value()) {
                postNotice_("Nothing under the pointer to pin", std::errc::invalid_argument);
                return;
            }

            // Cell-center world point against the submitted marker quads.
            const float2 pointer = cellCentreWorld_(*cell);
            if (const std::optional<u64> agent = pickAgent_(pointer)) {
                if (m_selected_agent == agent) {
                    clearAgentSelection_();
                } else if (const std::optional<colony::AgentSummary> row = findAgent_(*agent)) {
                    selectAgent_(*row);
                }
                return;
            }

            if (m_ui_state.m_pinned == cell) {
                m_ui_state.m_pinned.reset();
            } else {
                clearAgentSelection_();
                m_ui_state.m_pinned = cell;
                m_inspection_capture_requested = true;
            }
        }

        [[nodiscard]] std::span<const colony::AgentSummary> panelAgents_() const noexcept {
            if (not m_driver) {
                return {};
            }

            if (m_driver->presentationBoundary()) {
                return m_driver->agentSummaries();
            }

            return m_panel_world.m_generation == m_driver->worldGeneration()
                       ? std::span<const colony::AgentSummary>{m_panel_agents}
                       : std::span<const colony::AgentSummary>{};
        }

        /// Copy the matching row: even the readable summaries rebuild every tick.
        [[nodiscard]] std::optional<colony::AgentSummary> findAgent_(const u64 key) const noexcept {
            for (const colony::AgentSummary &row: panelAgents_()) {
                if (row.m_key == key) {
                    return row;
                }
            }
            return std::nullopt;
        }

        /// Agent hit-test against the submitted marker quads: same center
        /// (raw m_x/m_y) and same half-size as submitDebugInstances_
        /// (0.8 x 1.8 submitted, matching the 0.4/0.9 body halves),
        /// expanded by the scale-aware pick radius floored at
        /// kAgentPickMinWorld so the selected outer ring stays covered at
        /// the closest zoom. Nearest center wins, ties go to the lower key.
        static constexpr float kAgentPickPx = 8.0f;
        /// Minimum pick-halo radius in world units: the selected outer ring
        /// overhangs the body by gap + 1.5 * band + outer_gap, which sits at
        /// its clamps (0.10 + 1.5 * 0.25 + 0.30 = 0.775) at the closest zoom
        /// while the pixel-derived halo (kAgentPickPx * scale) keeps
        /// shrinking, so the halo keeps this floor and the outer ring stays
        /// clickable there. The inside-test only grows, so body and
        /// inner-ring clicks still land everywhere; nearest-center wins and
        /// ties still go to the lower key, and no marker moves.
        static constexpr float kAgentPickMinWorld = 0.775f;

        [[nodiscard]] std::optional<u64> pickAgent_(const float2 world_xy) const noexcept {
            if (not m_pan_controller) {
                return std::nullopt;
            }
            const float radius = std::max(
                kAgentPickPx * m_pan_controller->getLogicalMetresPerPixel(), kAgentPickMinWorld);
            std::optional<u64> best{};
            float best_d2 = std::numeric_limits<float>::max();
            for (const colony::AgentSummary &row: panelAgents_()) {
                const float dx = world_xy.x - row.m_x;
                const float dy = world_xy.y - row.m_y;
                const bool inside = std::abs(dx) <= 0.4f + radius and std::abs(dy) <= 0.9f + radius;
                if (not inside) {
                    continue;
                }
                const float d2 = dx * dx + dy * dy;
                if (not best.has_value() or d2 < best_d2 or (d2 == best_d2 and row.m_key < *best)) {
                    best = row.m_key;
                    best_d2 = d2;
                }
            }
            return best;
        }

        /// Name a selected agent on the status line (stable key + live cell).
        void setAgentStatus_(const char *const verb, const colony::AgentSummary &row) noexcept {
            try {
                m_status_scratch = std::string(verb) +
                                   " colonist #" +
                                   std::to_string(row.m_key) +
                                   " at (" +
                                   std::to_string(static_cast<int>(row.m_x)) +
                                   ", " +
                                   std::to_string(static_cast<int>(row.m_y)) +
                                   ")";
                setStatus_(m_status_scratch.c_str());
            } catch (...) {
                retainInputError_(currentException_());
                m_ui_state.m_instruction.clear();
            }
        }

        /// Pin an agent key: releases any cell pin (single selection) and
        /// names the agent. Follow is NOT armed here; the focus intent arms
        /// it, and a live follow retargets through refreshSelection_.
        void selectAgent_(const colony::AgentSummary &row) noexcept {
            m_selected_agent = row.m_key;
            m_ui_state.m_pinned.reset();
            setAgentStatus_("Inspecting", row);
        }

        /// Release agent selection and stop follow (Esc step, regen,
        /// shutdown, deletion share it).
        void clearAgentSelection_() noexcept {
            m_selected_agent.reset();
            stopFollow_();
        }

        /// Stop follow without touching selection; the controller target is
        /// the single source of follow state.
        void stopFollow_() noexcept {
            if (m_pan_controller) {
                m_pan_controller->setFollowTarget(std::nullopt);
            }
        }

        /// focus_selection: teleport to the selected agent's live position
        /// at inspection zoom, then arm follow (refreshed every frame).
        /// Moves no agent entity; view only.
        void focusSelectedAgent_() noexcept {
            if (not m_selected_agent.has_value()) {
                postNotice_("Select a colonist first", std::errc::invalid_argument);
                return;
            }
            const std::optional<colony::AgentSummary> row = findAgent_(*m_selected_agent);
            if (not row.has_value()) {
                m_selected_agent.reset();
                stopFollow_();
                setStatus_("Selected colonist is gone.");
                return;
            }
            if (not m_pan_controller) {
                return;
            }

            // Convert the inspection scale range to plane heights.
            const float logical_height = m_pan_controller->getViewport().m_client_size.y;
            if (logical_height > 0.0f) {
                const float height = std::clamp(
                    m_pan_controller->getPlaneHeight(), 0.01f * logical_height, 0.05f * logical_height);
                std::ignore = m_pan_controller->setPlaneHeight(height);
            }

            const float2 target{row->m_x, row->m_y};
            m_pan_controller->focusOn(target);
            m_pan_controller->setFollowTarget(target);
            setAgentStatus_("Following", *row);
        }

        /// find_next (F and the panel's Find colonist button): cycle the
        /// selection through live agents in stable-key order, wrapping, and
        /// name the result through the same selectAgent_ path a world click
        /// uses. Selection only - it never arms a follow.
        void selectNextAgent_() noexcept {
            const std::span<const colony::AgentSummary> rows = panelAgents_();
            if (rows.empty()) {
                postNotice_("No colonists to select", std::errc::invalid_argument);
                return;
            }
            u64 first = std::numeric_limits<u64>::max();
            u64 next = std::numeric_limits<u64>::max();
            for (const colony::AgentSummary &row: rows) {
                first = std::min(first, row.m_key);
                const bool after_current = not m_selected_agent.has_value() or row.m_key > *m_selected_agent;
                if (after_current) {
                    next = std::min(next, row.m_key);
                }
            }
            const u64 key = next != std::numeric_limits<u64>::max() ? next : first;
            if (const std::optional<colony::AgentSummary> row = findAgent_(key)) {
                selectAgent_(*row);
            }
        }

        /// Per-frame selection validation + follow refresh, ahead of the
        /// controller update in super: a key that no longer resolves means
        /// deletion or regeneration — clear selection and follow with a
        /// status note. A live follow target refreshes from the live
        /// position; a null controller target means cancelled (manual, Esc,
        /// or focus reset) and is never re-armed here.
        void refreshSelection_() noexcept {
            if (not m_selected_agent.has_value()) {
                return;
            }
            const std::optional<colony::AgentSummary> row = findAgent_(*m_selected_agent);
            if (not row.has_value()) {
                m_selected_agent.reset();
                stopFollow_();
                setStatus_("Selected colonist is gone.");
                return;
            }
            if (m_pan_controller and m_pan_controller->getFollowTarget().has_value()) {
                m_pan_controller->setFollowTarget(float2{row->m_x, row->m_y});
            }
        }

        /// One hover resolution per frame feeding the dig preview outline,
        /// the status line, and the Inspector: exactly the cell a click
        /// would act on right now. A world-owned drag keeps hovering across
        /// panels (gesture contract); any other pointer over chrome
        /// suppresses the world read so a cell hidden behind a panel is
        /// never reported as hover.
        void refreshHover_() noexcept {
            m_hover = colony::ColonyHover{};
            // Slice 4 marker hover: cleared first, then re-resolved below.
            // A pointer over chrome or off-world leaves it empty, so a row
            // never mirrors a marker the pointer is no longer on.
            m_hovered_agent.reset();

            const bool world_drag = m_tool.m_held and m_tool.m_owner == EToolGestureOwner::world;
            const safe_ptr<IUIService> ui = getServices().tryGet<IUIService>();
            m_hover.m_over_ui = not world_drag and ui and ui->hasMouseCaptureUnlessPopupClose();
            if (m_hover.m_over_ui) {
                m_hover.m_reason = "pointer over the panel";
                return;
            }

            const std::optional<sim::GlobalCellPos> cell = pickCell_(m_tool.m_cursor_client);
            if (not cell.has_value()) {
                m_hover.m_reason = "outside the world";
                return;
            }
            m_hover.m_world = true;
            m_hover.m_target = *cell;

            // The marker under the pointer is the same pick a click runs
            // (cell centre first, agent beats wall cell, nearest, ties to
            // the lower key), so the hovered row and the row a click would
            // select can never disagree. Read-only: the summaries are
            // queried, never written.
            const float2 marker_pointer = cellCentreWorld_(*cell);
            m_hovered_agent = pickAgent_(marker_pointer);

            // getCell reads a non-resident chunk back as vacuum, so the dig
            // reason needs a separate residency probe.
            const bool resident = m_driver->grid().isResident(sim::chunkOf(*cell));
            u16 element = colony::kElementVacuum;
            if (const Expected<sim::Cell> read = m_driver->grid().getCell(*cell); read) {
                element = read->m_element;
            }
            m_hover.m_diggable = resident and element != colony::kElementVacuum;
            if (const auto *const prepared = m_driver->preparedWorld(); prepared and element != 0u) {
                const auto *const material = prepared->catalog().findMaterial(element);
                m_hover.m_diggable = resident and
                                     material and
                                     material->m_representation == colony::EMaterialRepresentation::terrain and
                                     material->m_phase == colony::EMaterialPhase::solid and
                                     material->m_diggable.value_or(false);
            }
            if (m_ui_state.m_tool != colony::EColonyTool::terrain_delete and
                m_ui_state.m_tool != colony::EColonyTool::terrain_erode) {
                return;
            }
            if (not resident) {
                m_hover.m_reason = "chunk not resident";
            } else if (not m_hover.m_diggable) {
                m_hover.m_reason = element == 0u ? "vacuum: nothing to dig" : "protected terrain: cannot dig";
            }
        }

        // Publish display rows at their producer's revision, before building
        // a frame. The cached values remain readable while the world is sealed.
        void publishPanelRows_() {
            const u64 world = m_driver->worldGeneration();
            const u64 revision = m_driver->agentSummaryRevision();
            if (m_panel_agent_world != world or m_panel_agent_revision != revision) {
                const auto rows = m_driver->agentSummaries();
                m_panel_agents.assign(rows.begin(), rows.end());
                // At most two rings per agent and 48 circle segments.
                m_ui_feedback.reserve(2u * rows.size() + 48u);
                m_agent_needs_rows.clear();
                m_agent_needs_rows.reserve(rows.size());
                for (const auto &row: rows) {
                    if (row.m_needs) {
                        m_agent_needs_rows.push_back({row.m_key, row.m_needs->m_o2, row.m_needs->m_rest});
                    }
                }

                m_panel_agent_world = world;
                m_panel_agent_revision = revision;
            }

            const auto *const prepared = m_driver->preparedWorld();
            if (prepared) {
                m_ui_presentation.m_inspected.m_features.reserve(prepared->generated().m_geometry.m_instances.size());
            }

            if (m_panel_profile != m_driver->profileKey()) {
                m_panel_profile = m_driver->profileKey();
            }

            if ((prepared ? &prepared->catalog() : nullptr) != m_panel_catalog.get()) {
                m_ui_tool_materials.clear();
                m_ui_terrain_materials.clear();
                m_panel_catalog = prepared ? prepared->catalogOwner() : nullptr;
                if (m_panel_catalog) {
                    m_ui_tool_materials.reserve(m_panel_catalog->materials().size());
                    m_ui_terrain_materials.reserve(m_panel_catalog->materials().size());
                    for (const auto &material: m_panel_catalog->materials()) {
                        if (material.m_representation == colony::EMaterialRepresentation::particle and
                            material.m_phase != colony::EMaterialPhase::gas) {
                            m_ui_tool_materials.push_back({material.m_key, material.m_key});
                        } else if (material.m_representation == colony::EMaterialRepresentation::terrain and
                                   material.m_numeric_id != colony::kElementVacuum and
                                   material.m_phase == colony::EMaterialPhase::solid and
                                   not (prepared->lightingShowcase() and material.m_key == "showcase_amber_lamp")) {
                            m_ui_terrain_materials.push_back({material.m_key, material.m_key});
                        }
                    }
                }

                if (std::ranges::find(
                        m_ui_terrain_materials, m_ui_state.m_terrain.m_material, &colony::ToolMaterialChoice::m_key) ==
                    m_ui_terrain_materials.end()) {
                    m_ui_state.m_terrain.m_material = m_ui_terrain_materials.empty()
                                                          ? std::string_view{}
                                                          : m_ui_terrain_materials.front().m_key;
                }
            }
        }

        /// Per-frame UI observation: the bounded notice countdown plus
        /// honest inter-frame timing (dt between update() calls) for the
        /// Performance section - never GPU time, labelled as such there.
        /// A notice keeps its remaining time while the tool panel is hidden,
        /// so it is still available (and dismissible) when the panel opens.
        void observeFrame_(const TimeSpan dt) noexcept {
            const float seconds = std::chrono::duration<float>(dt).count();
            if (colony::colonyContextPanelVisible(m_ui_state) and m_ui_state.m_notice.m_seconds_left > 0.0f) {
                m_ui_state.m_notice.m_seconds_left -= seconds;
                if (m_ui_state.m_notice.m_seconds_left < 0.0f) {
                    m_ui_state.m_notice.m_seconds_left = 0.0f;
                }
            }

            const float frame_ms = seconds * 1000.0f;
            ++m_frame_count;
            m_frame_ms_last = frame_ms;
            m_frame_avg += (frame_ms - m_frame_avg) / static_cast<float>(m_frame_count);
            if (frame_ms > m_frame_max) {
                m_frame_max = frame_ms;
            }

            m_performance_widget.observeFrameInterval(getFrameIndex(), frame_ms);
        }

        void publishPanelWorld_() {
            PPR_ASSERT(m_driver->presentationBoundary().has_value());
            const sim::ChunkGrid &grid = m_driver->grid();
            const u64 generation = m_driver->worldGeneration();
            m_panel_world = {
                .m_generation = generation,
                .m_tick = m_driver->tickCount(),
                .m_sim_ms = m_driver->simMs(),
                .m_paths = m_driver->pathCounts(),
                .m_edge = grid.edge(),
                .m_visible = m_panel_world.m_generation == generation ? m_panel_world.m_visible : 0u,
                .m_total_chunks = safe_narrowing(grid.chunkCount()),
                .m_dirty_chunks = safe_narrowing(grid.dirtyChunkCount()),
                .m_errands = m_driver->errandCount(),
                .m_dug = m_driver->digTotal(),
                .m_cells_per_metre = m_driver->cellsPerMetre(),
            };

            const std::optional<sim::GlobalCellPos> hovered_cell =
                m_hover.m_world ? std::optional<sim::GlobalCellPos>{m_hover.m_target} : std::nullopt;
            std::optional<sim::GlobalCellPos> inspected_cell = m_ui_state.m_pinned;
            if (not inspected_cell and not m_selected_agent and m_ui_state.m_tool == colony::EColonyTool::inspect) {
                inspected_cell = hovered_cell;
            }

            game::ui::captureColonyPresentation(m_ui_presentation, *m_driver, hovered_cell, inspected_cell);
            m_ui_presentation.m_agents = m_panel_agents;
            m_ui_presentation.m_world.m_profile = m_panel_profile;
        }

        [[nodiscard]] std::error_code drawPanel_(
            const std::span<const sim::ChunkPos> edits, const bool readable = true) {
            const CameraSnapshot &camera = getMainCamera()->getSnapshot();
            if (readable) {
                publishPanelWorld_();

                const sim::ChunkGrid &grid = m_driver->grid();
                const float cell_size = 1.0f / static_cast<float>(m_panel_world.m_cells_per_metre);
                u32 visible{};
                for (u32 y = 0u; y < grid.chunksPerEdge(); ++y) {
                    for (u32 x = 0u; x < grid.chunksPerEdge(); ++x) {
                        const sim::ChunkPos pos{x, y};
                        if (not grid.isResident(pos)) {
                            continue;
                        }

                        const i32 min_x = static_cast<i32>(x * sim::kChunkEdge);
                        const i32 min_y = static_cast<i32>(y * sim::kChunkEdge);
                        const auto edge = static_cast<i32>(sim::kChunkEdge);
                        visible += GridPass::tileVisible(camera, {min_x, min_y, min_x + edge, min_y + edge}, cell_size)
                                       ? 1u
                                       : 0u;
                    }
                }

                m_panel_world.m_visible = visible;
            } else if (m_panel_world.m_generation != m_driver->worldGeneration()) {
                m_panel_world = {};
                auto features = std::move(m_ui_presentation.m_inspected.m_features);
                features.clear();
                m_ui_presentation = {};
                m_ui_presentation.m_inspected.m_features.swap(features);
                m_ui_tool_materials.clear();
                m_ui_terrain_materials.clear();
                m_agent_needs_rows.clear();
                m_panel_agents.clear();
                m_panel_agent_world = 0u;
                m_panel_agent_revision = 0u;
                m_panel_profile.clear();
                m_panel_catalog.reset();
            }

            // These controls are main-owned; the matter writer does not
            // mutate them. Reflect a control change even before the next release.
            m_ui_presentation.m_speed = m_driver->speed();
            m_ui_presentation.m_paused = m_driver->paused();

            const auto &world = m_panel_world;
            const bool following = m_pan_controller and m_pan_controller->getFollowTarget().has_value();

            // Slice 5 preview read-out for the tool strip: only a rect that
            // would actually commit reports a size - a press outside the
            // world never produced one, and its stored corners are a
            // placeholder that would lie about the footprint.
            const bool preview_rect = m_build_preview.m_active and m_build_preview.m_reason[0] == '\0';
            const u32 preview_w = preview_rect ? m_build_preview.m_max.m_x - m_build_preview.m_min.m_x + 1u : 0u;
            const u32 preview_h = preview_rect ? m_build_preview.m_max.m_y - m_build_preview.m_min.m_y + 1u : 0u;

            // Use wall time between published samples. Dividing by simulated
            // time would report the fixed integrator rate at every speed.
            const u64 tick_count = world.m_tick;
            const u64 particle_ticks = m_driver->particleTicks();
            const double sim_ms = world.m_sim_ms;
            if (not m_rate_start or world.m_generation != m_rate_world or particle_ticks < m_rate_tick) {
                m_rate_world = world.m_generation;
                m_rate_tick = particle_ticks;
                m_rate_start = m_last_client_update;
                m_observed_tick_hz = 0.0;
            } else if (m_last_client_update and *m_last_client_update - *m_rate_start >= std::chrono::seconds{1}) {
                const double seconds = time::seconds(*m_last_client_update - *m_rate_start);
                m_observed_tick_hz = static_cast<double>(particle_ticks - m_rate_tick) / seconds;
                m_rate_start = m_last_client_update;
                m_rate_tick = particle_ticks;
            }

            // A rate the GPU pipeline cannot deliver is a shortfall even while
            // the driver still has room to admit: report the achieved rate
            // against the selected one instead of a "Running" that hides it.
            const u32 requested_hz = m_driver->tickHz() * m_driver->speed();
            const bool rate_unmet = m_observed_tick_hz > 0.0 and m_observed_tick_hz + 1.0 < requested_hz;

            const auto &frame_statistics = m_performance_widget.frameStatistics();
            const u64 dig_applied = world.m_dug;
            const u64 dig_pending_est = m_dig_issued >= dig_applied ? m_dig_issued - dig_applied : 0u;

            // Screen anchor for the pinned Inspector: the same camera snapshot
            // the world rendered with, so the read-out sits on the pinned cell
            // across pan/zoom and disappears when that cell leaves the frame.
            // The cell centre uses the mapping's own scale (the workshop
            // preview maps to fine cells), so the anchor matches the marker
            // ring drawn for that same cell.
            const auto pinned_screen = [&]() -> std::optional<colony::ColonyScreenPoint> {
                if (not m_ui_state.m_pinned or
                    not m_ui_presentation.m_has_inspected or
                    m_ui_presentation.m_inspected.m_position != *m_ui_state.m_pinned) {
                    return std::nullopt;
                }

                const ScreenMap map = screenMap_();
                const float metres = 1.0f / static_cast<float>(map.m_cells_per_metre);
                const float2 centre{
                    (static_cast<float>(m_ui_state.m_pinned->m_x) + 0.5f) * metres,
                    (static_cast<float>(m_ui_state.m_pinned->m_y) + 0.5f) * metres};
                const std::optional<float2> client = map.worldToClient(centre);
                if (not client.has_value()) {
                    return std::nullopt;
                }

                return colony::ColonyScreenPoint{.m_x = client->x, .m_y = client->y};
            }();

            const ui::ReproductionInfo reproduction{
                .m_world = m_ui_presentation.m_world.m_profile,
                .m_seed = m_ui_presentation.m_seed,
                .m_camera = &camera,
                .m_edge_cells = world.m_edge,
                .m_cells_per_metre = world.m_cells_per_metre,
            };
            const std::string reproduction_text = ui::formatReproduction(reproduction);

            const colony::ColonyUiView view{
                .m_tool_materials = m_ui_tool_materials,
                .m_terrain_materials = m_ui_terrain_materials,
                .m_terrain_unavailable = terrainUnavailable_(),
                .m_exercise = m_display_exercise ? &m_exercise_ui : nullptr,
                .m_colony = &m_ui_presentation,
                .m_performance = &m_performance_widget,
                .m_counts =
                    colony::ColonyPanelCounts{
                        .m_visible_chunks = world.m_visible,
                        .m_visible_tiles = world.m_visible,
                        .m_paths = world.m_paths.m_paths,
                        .m_partials = world.m_paths.m_partials,
                        .m_blocked = world.m_paths.m_blocked,
                        .m_errands = world.m_errands,
                        .m_dug_total = world.m_dug,
                        .m_wake_radius = colony::kDigWakeCells,
                        .m_affected_chunks = safe_narrowing(edits.size()),
                        .m_dig_mode = m_ui_state.m_tool == colony::EColonyTool::terrain_delete,
                        .m_show_highlight = m_show_highlight,
                    },
                .m_hover = m_hover,
                .m_perf =
                    colony::ColonyPerfView{
                        .m_frame_ms = m_frame_ms_last,
                        .m_avg_frame_ms = m_frame_avg,
                        .m_max_frame_ms = m_frame_max,
                        .m_frames = m_frame_count,
                        // The latest independently delivered execution sample.
                        .m_main_ms = m_main_ms_last,
                        .m_render_ms = laneExecuteMs_(),
                        .m_p50_ms = frame_statistics.m_p50,
                        .m_p95_ms = frame_statistics.m_p95,
                        .m_min_ms = frame_statistics.m_minimum,
                        .m_window_max_ms = frame_statistics.m_maximum,
                        .m_over_budget = frame_statistics.m_over_budget,
                        .m_window_samples = m_performance_widget.sampleCount(),
                        .m_window_def = static_cast<u32>(ui::PerformanceWidget::kWindow),
                        .m_statistics_stale = false,
                        .m_tick_hz = m_observed_tick_hz,
                        .m_deferred_ticks = m_driver->deferredTicks(),
                        .m_held_slices = m_driver->heldSlices(),
                        .m_requested_hz = requested_hz,
                        .m_tick_count = tick_count,
                        .m_sim_ms = sim_ms,
                        .m_rate_limited = m_driver->rateLimited() or rate_unmet,
                        .m_paused = m_ui_presentation.m_paused,
                        .m_speed = m_ui_presentation.m_speed,
                        // Read render-owned counts from completed lane results.
                        .m_submitted_chunks = renderDiagnostics().m_grid_staged_tiles,
                        .m_total_chunks = world.m_total_chunks,
                        .m_staged_tiles = renderDiagnostics().m_grid_staged_tiles,
                        .m_cached_tiles = renderDiagnostics().m_grid_cached_tiles,
                        .m_last_edit_chunks = safe_narrowing(edits.size()),
                        .m_dirty_chunks = world.m_dirty_chunks,
                        .m_live_errands = world.m_errands,
                        .m_dig_issued = m_dig_issued,
                        .m_dig_pending_est = dig_pending_est,
                        .m_gpu_validation = IRhiService::get()->isGpuAssistedValidationEnabled(),
                    },
                .m_preview =
                    colony::ColonyPreviewView{
                        .m_active = m_build_preview.m_active,
                        .m_clamped = m_build_preview.m_clamped,
                        .m_width = preview_w,
                        .m_height = preview_h,
                        .m_max_edge = colony::kMaxFootprintEdge,
                        .m_reason = m_build_preview.m_reason,
                        .m_clamped_x = m_build_preview.m_clamped_x,
                        .m_clamped_y = m_build_preview.m_clamped_y,
                    },
                .m_selected_agent = m_selected_agent,
                .m_hovered_agent = m_hovered_agent,
                .m_following = following,

                .m_agent_needs = m_agent_needs_rows,
                .m_pinned_screen = pinned_screen,
                .m_reproduction_text = reproduction_text,
                .m_screenshot = screenshotStatus_(),
                .m_saved_screenshot_path = m_saved_screenshot_path,
            };

            // Display snapshot: the copied controller view (§5.1 requested
            // policy, targets, throttle reason) plus the acknowledged device
            // report, pending transaction, last failure, and the monitor
            // cache. The panel renders it read-only; applied changes return
            // as intents through dispatchIntent_ above.
            const DisplayView display_view = displayView();
            const DisplayController &display_controller = displayController();
            const std::optional<DisplayCandidate> &display_pending = display_controller.pending();
            const colony::ColonyDisplaySnapshot display_snapshot{
                .m_view = display_view,
                .m_applied = display_controller.applied(),
                .m_transaction = display_controller.transactionState(),
                .m_error = display_controller.transactionError(),
                .m_has_pending = display_pending.has_value(),
                .m_pending_id = display_pending ? display_pending->m_transaction_id : 0u,
                .m_revision = display_controller.resolved().m_revision,
                .m_has_runtime_overrides = game::displayHasRuntimeOverrides(display_controller.resolved()),
                .m_monitors =
                    std::span<const colony::ColonyMonitorView>{m_display_monitors.data(), m_display_monitors.size()},
                .m_fullscreen = m_display_fullscreen,
                .m_fullscreen_monitor = m_display_fullscreen_monitor,
                .m_capabilities = m_display_has_capabilities ? &m_display_capabilities : nullptr,
                .m_capabilities_error = m_display_capabilities_error,
                .m_geometry = m_display_has_geometry ? &m_display_geometry : nullptr,
            };

            const colony::ColonyUiFrame frame = colony::drawColonyUi(
                view, display_snapshot, m_shortcut_rows, m_ui_state);
            m_terrain_chrome = frame.m_tool_chrome;
            m_ui_chrome = {
                .m_top = frame.m_chrome_top,
                .m_bottom = frame.m_chrome_bottom,
                .m_right = frame.m_chrome_right,
                .m_left = frame.m_chrome_left};

            const bool screenshot = frame.m_intent and frame.m_intent->m_kind == colony::EColonyIntent::save_screenshot;
            if (screenshot) {
                requestScreenshot_(reproduction);
            }
            bindScreenshotFrame_(reproduction);

            if (frame.m_intent and not screenshot) {
                dispatchIntent_(*frame.m_intent);
            }
            if (m_input_error) {
                return m_input_error;
            }
            // Hand the keyboard back after a completed chrome click so the
            // colony shortcuts regain capture (mirrors the engine's
            // background-click deselect). The panel never asks while a
            // popup is open: a null focus request closes every popup.
            if (frame.m_focus_release) {
                if (const safe_ptr<IUIService> ui = getServices().tryGet<IUIService>(); ui) {
                    if (const std::error_code error = ui->clearWindowFocus()) {
                        return error;
                    }
                }
            }
            // Screen-space feedback (rings/outlines/preview) draws on the
            // non-consuming background list behind chrome, clipped to the
            // world region; opaque native overlays cover it.
            drawFeedbackOverlay_(frame);

            return {};
        }

    public:
        using super_t = ApplicationEditor;
        using super_t::super_t;

        [[nodiscard]] std::error_code setWorldgenSettings(
            const game::GameSettings &settings, const ITimerClock &clock, config::Diagnostics &diagnostics) {
            auto roots = game::loadWorldgenRoots(settings, diagnostics);
            PPR_RETURN_ERROR_ON_FAIL(Demo, roots);

            m_worldgen_roots = std::move(*roots);

            m_observation_clock = &clock;
            m_observation_start = clock.now();
            m_worldgen_acceptance = settings.m_worldgen_acceptance;
            m_acceptance_trace = settings.m_acceptance_trace;
            if (m_acceptance_trace and not m_profile_sdk) {
                m_profile_sdk = game::createProfileCaptureSdk();
                if (not m_profile_sdk) {
                    PPR_LOG(Demo, warning, "acceptance trace requested but the Nsight Graphics SDK is unavailable", {});
                    m_acceptance_trace = false;
                }
            }
            m_acceptance_initial_seed = settings.m_worldgen_seed;
            m_worldgen_report = settings.m_worldgen_report or m_worldgen_acceptance;
            enableGridObservations(m_worldgen_report);
            enableFrameAdmissionObservations(m_worldgen_report);
            m_workshop_startup = settings.m_command == game::EGameCommand::worldgen_workshop;
            m_workshop_root = m_worldgen_roots.empty()
                                  ? hal::process::currentExecutablePath().parent_path() / "worldgen" / "default"
                                  : m_worldgen_roots.front();
            m_workshop_loaded_root_text = m_workshop_root.lexically_normal().string();
            std::snprintf(
                m_workshop_ui.m_root.data(), m_workshop_ui.m_root.size(), "%s", m_workshop_root.string().c_str());
            std::snprintf(
                m_workshop_ui.m_profile.data(), m_workshop_ui.m_profile.size(), "%s",
                settings.m_worldgen_profile.c_str());
            std::snprintf(m_workshop_ui.m_biome.data(), m_workshop_ui.m_biome.size(), "%s", "hearth");
            m_workshop_ui.m_seed = settings.m_worldgen_seed;
            m_worldgen_profile = settings.m_worldgen_profile;
            // The post display settings drive bloom, eye adaptation and manual
            // exposure on the independent post owner.
            game::applyPostProcessSettings(m_ui_state.m_post_process, m_ui_state.m_post);
            m_requested_seed = settings.m_worldgen_seed;
            m_ui_state.m_experimental_contact = settings.m_experimental_contact;
            m_ui_state.m_tools = {
                settings.m_tool_spawn_material, settings.m_tool_radius_m, settings.m_tool_acceleration_m_s2,
                settings.m_tool_spawn_count};
            PPR_RETURN_ERROR_ON_FAIL(Demo, colony::validateToolSettings(m_ui_state.m_tools));

            m_map_size = settings.m_map_size;
            if (settings.m_command == game::EGameCommand::interactive) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, colony::validateRenderedWorldEdge(m_map_size));
            }
            m_workshop_ui.m_world_edge = m_map_size;
            m_workshop_ui.m_origin[0] = static_cast<int>(m_map_size / 2u - 128u);
            m_workshop_ui.m_origin[1] = static_cast<int>(m_map_size / 2u - 128u);
            return {};
        }

        [[nodiscard]] bool acceptanceComplete() const noexcept {
            return not m_worldgen_acceptance or m_acceptance_phase == AcceptancePhase::done;
        }

        /// Bounded run: exit gracefully after the given wall-clock seconds
        /// from the first update() (lazy start). Non-positive, NaN, and
        /// infinite values are rejected at the CLI; the setter stores as-is.
        void setAutoExitSeconds(const TimeDuration seconds) noexcept {
            m_auto_exit_seconds = seconds;
        }

        /// One-shot final-frame PNG destination. Enables the startup surface
        /// readback capability, so it must run before initialize()/run(). The
        /// first graceful exit captures one presented frame to this path before
        /// the process actually exits; an unset path leaves the run unchanged.
        void setReproTicks(const u64 ticks) noexcept {
            m_repro_ticks = ticks;
        }

        [[nodiscard]] std::error_code setCaptureFramePath(std::filesystem::path path) {
            PPR_RETURN_ERROR_ON_FAIL(Demo, enableSurfaceReadbackAtStartup());
            m_capture_frame_path = std::move(path);
            return {};
        }

        /// Focus-throttle opt-out: forwards to Application so profiling and
        /// bounded runs keep full frame rate when the window loses focus.
        void setNoFocusThrottle(const bool enabled) noexcept {
            Application::setNoFocusThrottle(enabled);
        }

        /// Startup picture baseline: the lower-precedence reset target with
        /// values and provenance from the resolved invocation. Captured
        /// once in main(); runtime edits never touch it.
        void noteDisplayStartup(const config::Resolved<DisplaySettings> &baseline) {
            m_display_baseline = baseline;
        }

        /// Startup world-light/pixel/post baseline: seeds the live session
        /// settings (edited in the Display window's "Lighting & Post" and
        /// "Rendering" sections) from the resolved invocation. Runtime edits
        /// never touch these seeds.
        void noteLightingPostStartup(
            const game::WorldLightDisplaySettings &world_light, const game::PixelDisplaySettings &pixel,
            const game::PostDisplaySettings &post) {
            m_ui_state.m_world_light = world_light;
            m_ui_state.m_pixel_scale = pixel.m_pixel_scale;
            m_ui_state.m_post = post;
            setLightingInspectionSettings(
                game::lightingInspectionFrom(world_light), world_light.m_sky_hour, 1.0f,
                game::lightingControlsFrom(world_light));
        }

        /// Isolated persistence location selected at the executable boundary.
        void setDisplayOverlayPath(std::filesystem::path path) {
            m_display_overlay_path = std::move(path);
        }

        /// Startup live values the exercise restores between groups and
        /// compares against its isolated overlay reload.
        void noteDisplayExerciseStartup(
            const game::WorldLightDisplaySettings &world_light, const game::PixelDisplaySettings &pixel,
            const game::PostDisplaySettings &post) {
            m_exercise_startup_world_light = world_light;
            m_exercise_startup_pixel = pixel;
            m_exercise_startup_post = post;
        }

        /// Starts the permanent exercise driver. Must run before initialize()/run():
        /// it enables surface readback and writes the initial atomic report.
        [[nodiscard]] std::error_code setDisplayExercise(std::filesystem::path output) {
            PPR_RETURN_ERROR_ON_FAIL(Demo, enableSurfaceReadbackAtStartup());
            m_exercise_output = std::move(output);
            game::DisplayExercise exercise{};
            if (const std::error_code error = exercise.begin(m_exercise_output, ITimerClock::steady().now())) {
                return error;
            }
            m_display_exercise.emplace(std::move(exercise));

            // Binary identity and explicit CLI display assignments for the
            // report. Origins come from the resolved startup baseline.
            if (const auto executable = hal::process::currentExecutablePath(); not executable.empty()) {
                m_exercise_executable_path = executable.string();
                std::error_code size_error{};
                const auto bytes = std::filesystem::file_size(executable, size_error);
                m_exercise_executable_bytes = size_error ? 0u : static_cast<u64>(bytes);
            }
            for (const config::PropertyOrigin &origin: m_display_baseline.m_origins) {
                if (origin.m_source == config::ESource::cli) {
                    m_exercise_cli_assignments.push_back(origin.m_name);
                }
            }
            return {};
        }

        /// Persists the final report and maps the precise state to the
        /// documented exit codes (0 passed, 1 failed, 3 incomplete/unsupported).
        [[nodiscard]] int finishDisplayExercise(const std::error_code cleanup_error) {
            if (not m_display_exercise) {
                return 1;
            }
            const std::error_code result = m_display_exercise->finish(cleanup_error);
            const game::EDisplayExerciseStatus status = m_display_exercise->status();
            std::size_t passed = 0u;
            std::size_t unsupported = 0u;
            std::size_t incomplete = 0u;
            std::size_t failed = 0u;
            for (const game::DisplayExerciseCase &entry: m_display_exercise->cases()) {
                switch (entry.m_status) {
                    case game::EDisplayExerciseStatus::passed: ++passed; break;
                    case game::EDisplayExerciseStatus::unsupported: ++unsupported; break;
                    case game::EDisplayExerciseStatus::incomplete:
                    case game::EDisplayExerciseStatus::pending: ++incomplete; break;
                    case game::EDisplayExerciseStatus::failed: ++failed; break;
                }
            }
            std::println(
                "[display-exercise] status={} passed={} failed={} unsupported={} incomplete={} report={}",
                game::displayExerciseStatusName(status), passed, failed, unsupported, incomplete,
                (m_exercise_output / "display-exercise.json").string());
            if (result and cleanup_error) {
                std::cerr << "[display-exercise] cleanup: " << cleanup_error.message() << '\n';
            }
            return game::displayExerciseExitCode(status);
        }

        // ------------------------------------------------------------------
        // bounded profiling capture host
        // ------------------------------------------------------------------

        /// Starts the maintained capture. Must run before initialize()/run():
        /// the driver opens its fresh artifact directory and the adapter is
        /// constructed only for this requested capture.
        [[nodiscard]] std::error_code setProfileCapture(
            const game::EProfileCaptureTool tool, const game::EProfileCaptureWorkload workload,
            std::filesystem::path output) {
            m_profile_output = std::move(output);
            m_profile_sdk = game::createProfileCaptureSdk();

            m_profile_capture = std::make_unique<game::ProfileCapture>();
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, m_profile_capture->begin(
                          m_profile_output, tool, workload, std::string_view{}, 0u, m_profile_sdk.get(),
                          ITimerClock::steady().now()));
            return {};
        }

        /// Production pause action through the ordinary driver pause, called by
        /// the simulation admission hook before the first tick of the admitted
        /// world. Returns true when this turn must not tick.
        [[nodiscard]] bool pauseProfileCaptureBeforeTick_() {
            if (not m_profile_capture or not m_driver or not m_profile_capture->freezeActive()) {
                return false;
            }

            const bool pending = m_profile_capture->pauseBeforeFirstTickPending();
            if (m_driver->paused()) {
                if (pending) {
                    m_profile_capture->notePauseApplied(m_driver->tickCount());
                }
                return false;
            }

            // Production pause action. A world transition can restore a
            // retained unpaused fact, so the freeze is re-asserted until the
            // capture completes.
            m_driver->setPaused(true);
            clearControlInput_();
            if (pending) {
                m_profile_capture->notePauseApplied(m_driver->tickCount());
            }
            return true;
        }

        /// One production turn: admit a pending lane-bound vendor operation,
        /// collect a finished one, copy a value-only observation, advance the
        /// driver and dispatch the returned typed action.
        /// Profiling-only acceptance trace: initialize/activate the injected
        /// Nsight GPU Trace activity, then start it when the acceptance reaches
        /// the sustained episode. The tool owns collection and finalization.
        [[nodiscard]] std::error_code advanceAcceptanceTrace_() {
            if (not m_acceptance_trace or not m_profile_sdk) {
                return {};
            }

            PPR_RETURN_ERROR_ON_FAIL(Demo, pollProfileSdkOperation_());
            admitProfileSdkOperation_();

            if (m_profile_sdk_completed_operation) {
                const game::EProfileCaptureSdkOperation operation = *m_profile_sdk_completed_operation;
                const std::error_code error = m_profile_sdk_result;
                m_profile_sdk_completed_operation.reset();
                if (error and error != std::errc::not_connected) {
                    PPR_LOG(
                        Demo, warning, "acceptance trace SDK operation failed",
                        {{"operation", static_cast<u32>(operation)}, {"error", error.message()}});
                    m_acceptance_trace = false;
                    return {};
                }

                if (not error and operation == game::EProfileCaptureSdkOperation::initialize) {
                    m_acceptance_trace_initialized = true;
                } else if (not error and operation == game::EProfileCaptureSdkOperation::activate) {
                    m_acceptance_trace_activated = true;
                } else if (not error and operation == game::EProfileCaptureSdkOperation::start_trace) {
                    m_acceptance_trace_started = true;
                }
            }

            if (m_profile_sdk_requested or m_profile_sdk_inflight) {
                return {};
            }

            if (not m_acceptance_trace_initialized) {
                m_profile_sdk_requested = game::EProfileCaptureSdkOperation::initialize;
            } else if (not m_acceptance_trace_activated) {
                m_profile_sdk_requested = game::EProfileCaptureSdkOperation::activate;
            } else if (not m_acceptance_trace_started and m_acceptance_phase == AcceptancePhase::stationary) {
                m_profile_sdk_requested = game::EProfileCaptureSdkOperation::start_trace;
            }
            return {};
        }

        [[nodiscard]] std::error_code advanceProfileCapture_(const TimePoint now) {
            if (not m_profile_capture) {
                return {};
            }

            if (not m_profile_backend_noted) {
                m_profile_backend_noted = true;
                m_profile_capture->noteBackend(profileCaptureBackend_(), now);
            }
            PPR_RETURN_ERROR_ON_FAIL(Demo, pollProfileSdkOperation_());
            admitProfileSdkOperation_();

            const game::ProfileCaptureObservation observation = buildProfileCaptureObservation_();
            auto action = m_profile_capture->advance(observation, now);
            PPR_RETURN_ERROR_ON_FAIL(Demo, action);
            if (action and action->has_value()) {
                executeProfileCaptureAction_(**action);
            }
            return {};
        }

        [[nodiscard]] game::EProfileCaptureBackend profileCaptureBackend_() {
            const safe_ptr<IRhiService> rhi_service = getServices().tryGet<IRhiService>();
            if (not rhi_service.isValid()) {
                return game::EProfileCaptureBackend::unsupported;
            }
            switch (rhi_service->getDevice().getDeviceType()) {
                case rhi::DeviceType::Vulkan: return game::EProfileCaptureBackend::vulkan;
                case rhi::DeviceType::D3D12: return game::EProfileCaptureBackend::d3d12;
                default: return game::EProfileCaptureBackend::unsupported;
            }
        }

        game::ProfileCaptureObservation buildProfileCaptureObservation_() {
            game::ProfileCaptureObservation observation{};

            observation.m_accepted_scene_frames = std::exchange(m_profile_accepted_frames, 0u);
            observation.m_ui_only_frames = std::exchange(m_profile_ui_only_frames, 0u);
            observation.m_rejected_frames = std::exchange(m_profile_rejected_frames, 0u);
            observation.m_active_presentation_seconds = std::exchange(m_profile_active_seconds, 0.0);

            observation.m_world_admitted = m_driver and m_driver_ready and not m_world_modal and m_world_published;
            observation.m_simulation_paused = m_driver and m_driver->paused();
            observation.m_tick = m_driver ? m_driver->tickCount() : m_profile_last_tick;
            m_profile_last_tick = observation.m_tick;
            observation.m_scene_frame_index = m_profile_last_scene_frame;
            observation.m_screen_frame_index = m_profile_last_screen_frame;
            observation.m_world_id = m_profile_presented_world.m_world_generation;
            observation.m_publication_id = m_profile_presented_world.m_job_id;

            if (const safe_ptr<Camera> camera = getMainCamera(); camera.isValid()) {
                observation.m_camera_origin = camera->getOrigin();
                observation.m_camera_forward = camera->getForward();
            }
            if (auto geometry = displayWindowGeometry()) {
                observation.m_logical_extent = geometry->m_size;
                observation.m_framebuffer_extent = geometry->m_framebuffer_size;
            }

            observation.m_settings = profileCaptureSettings_();

            if (m_profile_sdk_completed_operation) {
                observation.m_sdk_operation_completed = true;
                observation.m_sdk_operation = *m_profile_sdk_completed_operation;
                observation.m_sdk_operation_error = m_profile_sdk_result;
                observation.m_sdk_status = m_profile_sdk_status;
                m_profile_sdk_completed_operation.reset();
            }

            observation.m_close_requested = m_close_requested.load(std::memory_order_acquire);
            observation.m_shutdown_error = m_input_error;
            return observation;
        }

        Array<game::ProfileCaptureSetting> profileCaptureSettings_() const {
            Array<game::ProfileCaptureSetting> settings{};
            const auto add = [&settings](std::string name, std::string value) {
                settings.push_back(game::ProfileCaptureSetting{std::move(name), std::move(value)});
            };

            add("tool", std::string{game::profileCaptureToolName(m_profile_capture->tool())});
            add("workload", std::string{game::profileCaptureWorkloadName(m_profile_capture->workload())});
            add("worldgen_profile", "lighting_lab");
            add("map_size", "1024");
            add("worldgen_seed", "42");
            add("world_lighting", "field");
            add("pixel.scale", std::to_string(m_ui_state.m_pixel_scale));
            add("msaa.upsampling", msaaUpsamplingEffective() ? "on" : "off");
            add("world_light.sky_hour", std::to_string(m_ui_state.m_world_light.m_sky_hour));
            add("world_light.diagnostic", "off");
            add("world_light.transport", "hrc");
            add("post.auto_exposure", m_ui_state.m_post.m_auto_exposure ? "true" : "false");
            add("post.exposure_ev", std::format("{:.6f}", m_ui_state.m_post.m_exposure_ev));
            add("post.adaptation_tau", std::format("{:.6f}", m_ui_state.m_post.m_adaptation_tau));
            add("post.bloom", m_ui_state.m_post.m_bloom ? "true" : "false");
            add("post.bloom_intensity", std::format("{:.6f}", m_ui_state.m_post.m_bloom_intensity));
            add("post.bloom_threshold", std::format("{:.6f}", m_ui_state.m_post.m_bloom_threshold));
            add("display.pacing", "uncapped");
            add("display.paced_vsync", "false");
            add("display.throttle_unfocused", "false");
            add("display.logical_extent", "1280x720");
            return settings;
        }

        /// Admits the driver's requested vendor operation on the render lane.
        /// Rejection is retried on a later turn; the driver is never blocked
        /// waiting for lane capacity.
        void admitProfileSdkOperation_() {
            if (not m_profile_sdk_requested or m_profile_sdk_inflight or not m_profile_sdk) {
                return;
            }

            const game::EProfileCaptureSdkOperation operation = *m_profile_sdk_requested;
            auto work = std::make_unique<RenderLaneOperation>([this, operation]() -> std::error_code {
                rhi::ICommandQueue *const queue = getRenderer().graphicsQueue();
                if (queue == nullptr) {
                    return std::make_error_code(std::errc::not_connected);
                }

                switch (operation) {
                    case game::EProfileCaptureSdkOperation::initialize: return m_profile_sdk->initialize();
                    case game::EProfileCaptureSdkOperation::activate:
                        return m_profile_sdk->activate(rhi::getNativeQueueObject(*queue), profileCaptureBackend_());
                    case game::EProfileCaptureSdkOperation::start_trace: return m_profile_sdk->startTrace();
                    case game::EProfileCaptureSdkOperation::poll: {
                        game::ProfileCaptureSdkStatus status{};
                        const std::error_code result = m_profile_sdk->poll(status);
                        m_profile_sdk_status = std::move(status);
                        return result;
                    }
                    case game::EProfileCaptureSdkOperation::none:
                        return std::make_error_code(std::errc::invalid_argument);
                }
                return {};
            });

            RenderLane *const lane = renderLane();
            if (lane == nullptr) {
                m_profile_sdk_requested.reset();
                m_profile_sdk_result = std::make_error_code(std::errc::not_connected);
                m_profile_sdk_completed_operation = operation;
                return;
            }

            auto ticket = lane->tryBeginOperation(work);
            if (not ticket) {
                if (ticket.error() == std::errc::device_or_resource_busy) {
                    return;
                }

                m_profile_sdk_requested.reset();
                m_profile_sdk_result = ticket.error();
                m_profile_sdk_completed_operation = operation;
                return;
            }

            m_profile_sdk_ticket = *ticket;
            m_profile_sdk_inflight = operation;
            m_profile_sdk_requested.reset();
        }

        [[nodiscard]] std::error_code pollProfileSdkOperation_() {
            if (not m_profile_sdk_ticket or not m_profile_sdk_inflight) {
                return {};
            }

            auto completion = renderLane()->takeOperation(*m_profile_sdk_ticket);
            if (not completion) {
                m_profile_sdk_ticket.reset();
                m_profile_sdk_inflight.reset();
                return completion.error();
            }
            if (not *completion) {
                return {};
            }

            m_profile_sdk_result = (**completion).m_operation_error;
            if (not (**completion).m_ran and not m_profile_sdk_result) {
                m_profile_sdk_result = std::make_error_code(std::errc::operation_canceled);
            }
            if ((**completion).m_transport_error and not m_profile_sdk_result) {
                m_profile_sdk_result = (**completion).m_transport_error;
            }

            m_profile_sdk_completed_operation = m_profile_sdk_inflight;
            m_profile_sdk_ticket.reset();
            m_profile_sdk_inflight.reset();
            return {};
        }

        void executeProfileCaptureAction_(const game::ProfileCaptureAction &action) {
            switch (action.m_kind) {
                case game::EProfileCaptureActionKind::pause_simulation:
                    std::ignore = pauseProfileCaptureBeforeTick_();
                    break;
                case game::EProfileCaptureActionKind::sdk_operation:
                    m_profile_sdk_requested = action.m_operation;
                    admitProfileSdkOperation_();
                    break;
                case game::EProfileCaptureActionKind::quit:
                    // Ordinary graceful application quit, the same path used by
                    // --exit-after and the final frame capture.
                    requestExit();
                    break;
            }
        }

        /// Persists the final capture evidence and maps the precise state to
        /// the documented exit classes (0 complete, 1 failed, 3 incomplete or
        /// unsupported). A launcher exit alone never establishes success.
        [[nodiscard]] int finishProfileCapture(const std::error_code cleanup_error) {
            if (not m_profile_capture) {
                return 1;
            }

            const std::error_code result = m_profile_capture->finish(cleanup_error);
            const game::EProfileCaptureStatus status = m_profile_capture->status();
            std::println(
                "[profile-capture] status={} ready={} accepted={} active_s={:.3f} report={}",
                game::profileCaptureStatusName(status), m_profile_capture->readyWritten(),
                m_profile_capture->acceptedFrames(), m_profile_capture->activePresentationSeconds(),
                (m_profile_output / "final-state.json").string());
            if (result and not m_profile_capture->reason().empty()) {
                std::cerr << "[profile-capture] reason: " << m_profile_capture->reason() << '\n';
            }
            if (result and cleanup_error) {
                std::cerr << "[profile-capture] cleanup: " << cleanup_error.message() << '\n';
            }

            switch (status) {
                case game::EProfileCaptureStatus::complete: return 0;
                case game::EProfileCaptureStatus::failed: return 1;
                case game::EProfileCaptureStatus::incomplete:
                case game::EProfileCaptureStatus::unsupported:
                case game::EProfileCaptureStatus::pending:
                case game::EProfileCaptureStatus::ready: return 3;
            }
            return 3;
        }

        [[nodiscard]] colony::WorldgenPreviewSpec workshopSpec_() const {
            return {
                std::string{m_workshop_ui.m_profile.data()}, std::string{m_workshop_ui.m_biome.data()},
                m_workshop_ui.m_seed, 0u,
                {static_cast<u32>(m_workshop_ui.m_origin[0]), static_cast<u32>(m_workshop_ui.m_origin[1])},
                m_workshop_ui.m_preview_mode};
        }

        [[nodiscard]] bool workshopPreviewMatches_(
            const colony::WorldgenPreviewResult &preview, const std::filesystem::path &root,
            const EGridDiagnosticMode mode) const {
            const auto *const session = m_workshop->session();
            if (not session or
                root != session->root() or
                preview.m_spec.m_revision != session->revision() or
                mode != m_workshop_ui.m_mode or
                not preview.m_catalog or
                not preview.m_catalog->selectedRecipe() or
                preview.m_catalog->selectedRecipe()->m_recipe.m_world_edge != m_workshop_ui.m_world_edge) {
                return false;
            }
            const auto desired = workshopSpec_();
            const std::string_view qualified = preview.m_spec.m_profile;
            const std::string_view requested = desired.m_profile;
            const bool world_matches = requested.find(':') != std::string_view::npos
                                           ? requested == qualified
                                           : session->draftSource().m_packs.size() == 1u and
                                                 requested == qualified.substr(qualified.find(':') + 1u);

            if (not world_matches or
                preview.m_spec.m_seed != desired.m_seed or
                preview.m_spec.m_origin != desired.m_origin or
                preview.m_spec.m_mode != desired.m_mode or
                (desired.m_mode == colony::EWorldgenPreviewMode::biome_sample and
                    preview.m_spec.m_biome != desired.m_biome)) {
                return false;
            }
            if (session->validatedRevision() != session->revision()) {
                return true;
            }
            if (not session->validatedCatalog()) {
                return false;
            }
            return preview.m_catalog and
                   preview.m_catalog->contentFingerprint() and
                   preview.m_catalog->descriptorOwner() and
                   session->draftSource().sameMounts(preview.m_catalog->descriptorOwner()->packs());
        }

        [[nodiscard]] std::error_code completeWorkshopTransition_() {
            auto *const session = m_workshop->session();
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, not session or not session->dirty() or session->revision() == m_workshop_transition_revision
                          ? std::error_code{}
                          : std::make_error_code(std::errc::operation_not_permitted));
            if (m_workshop_transition == WorkshopTransition::open) {
                const std::filesystem::path requested_root =
                    m_workshop_transition_root.empty()
                        ? (m_workshop_transition_roots.empty() ? std::filesystem::path{m_workshop_ui.m_root.data()}
                              : m_workshop_loaded_root_text.empty()
                                  ? m_workshop_transition_roots.front()
                                  : std::filesystem::path{m_workshop_loaded_root_text})
                        : m_workshop_transition_root;
                const auto error = m_workshop_transition_roots.empty()
                                       ? m_workshop->open(m_workshop_transition_root, m_workshop_transition_revision)
                                       : m_workshop->open(m_workshop_transition_roots, m_workshop_transition_revision);
                PPR_RETURN_ERROR_ON_FAIL(Demo, error);

                beginWorkshopSourceLoad_(requested_root);
            } else if (m_workshop_transition == WorkshopTransition::exit) {
                m_workshop_exit_authorized = true;
                m_close_requested.store(true, std::memory_order_release);
                m_workshop_closing = true;
            }
            m_workshop_transition = WorkshopTransition::none;
            m_workshop_transition_roots.clear();
            return {};
        }

        void beginWorkshopSourceLoad_(std::filesystem::path requested_root) {
            const auto *const session = m_workshop->session();
            m_workshop_load_prior_epoch = session ? session->sourceEpoch() : colony::ContentSourceEpochToken{};
            m_workshop_pending_load_root = requested_root.lexically_normal();
            m_workshop_load_pending = true;
        }

        void settleWorkshopSourceLoad_() {
            if (not m_workshop_load_pending or m_workshop->busy()) {
                return;
            }

            const auto *const session = m_workshop->session();
            if (session and session->sourceEpoch() != m_workshop_load_prior_epoch) {
                m_workshop_loaded_root_text = m_workshop_pending_load_root.string();
                const std::filesystem::path typed_root{m_workshop_ui.m_root.data()};
                if (typed_root.lexically_normal() == m_workshop_pending_load_root) {
                    std::snprintf(
                        m_workshop_ui.m_root.data(), m_workshop_ui.m_root.size(), "%s",
                        m_workshop_loaded_root_text.c_str());
                }
            }

            m_workshop_pending_load_root.clear();
            m_workshop_load_prior_epoch.reset();
            m_workshop_load_pending = false;
        }

        [[nodiscard]] std::error_code requestWorkshopTransition_(
            const WorkshopTransition transition, std::filesystem::path root = {},
            Array<std::filesystem::path> roots = {}) {
            if (m_workshop_transition != WorkshopTransition::none) {
                return {};
            }
            // Reject invalid input before entering a transition that would keep
            // reopening the unsaved-edits modal on each attempted Open.
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, transition != WorkshopTransition::open or not root.empty() or not roots.empty()
                          ? std::error_code{}
                          : std::make_error_code(std::errc::invalid_argument));
            m_workshop_transition = transition;
            m_workshop_transition_root = std::move(root);
            m_workshop_transition_roots = std::move(roots);
            auto *const session = m_workshop->session();
            m_workshop_transition_revision = session ? session->revision() : 0u;
            if (session and session->dirty()) {
                return {};
            }
            return completeWorkshopTransition_();
        }

        [[nodiscard]] std::error_code openWorkshop_() {
            if (not allowWorkshopEntry_()) {
                m_workshop_pending = false;
                return {};
            }

            PPR_RETURN_ERROR_ON_FAIL(
                Demo, not m_world_job->busy() and not m_world_command
                          ? std::error_code{}
                          : std::make_error_code(std::errc::device_or_resource_busy));
            clearControlInput_();
            cancelToolGesture_();
            m_preview_pending.reset();
            m_workshop_game_facts = currentWorldFacts_();
            m_world_transition = {};

            m_workshop_pause = m_driver and m_driver->paused();
            const auto final_particles = m_driver ? m_driver->particleView() : std::nullopt;
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, not m_driver or (final_particles and final_particles->current())
                          ? std::error_code{}
                          : std::make_error_code(std::errc::state_not_recoverable));

            if (m_pan_controller) {
                m_workshop_game_centre = m_pan_controller->getCentre();
                m_workshop_game_plane_height = m_pan_controller->getPlaneHeight();
                m_workshop_game_follow = m_pan_controller->getFollowTarget();
                m_pan_controller->resetInputState();
            }
            if (m_driver and m_workshop_transition != WorkshopTransition::exit) {
                m_driver->setPaused(true);
                const auto error = m_world_job->requestPreview(
                    m_driver, m_committed_preview_mode, m_committed_temperature_min_k, m_committed_temperature_max_k);
                if (error) {
                    m_driver->setPaused(m_workshop_pause);
                    PPR_RETURN_ERROR_ON_FAIL(Demo, error);
                }
                m_workshop_capturing = true;
                m_driver_ready = false;
            }

            m_workshop_game_particles = final_particles;
            m_workshop_open = true;
            m_workshop_edit_terrain = false;
            m_workshop_pending = false;
            m_workshop_closing = false;
            m_workshop_restoring = false;
            m_workshop_focused = false;
            m_workshop_displayed = false;
            m_world_modal = true;
            if (not m_workshop->session() and not m_workshop_root.empty()) {
                const std::filesystem::path requested_root = m_worldgen_roots.empty() ? m_workshop_root
                                                                                      : m_worldgen_roots.front();
                const auto error = m_worldgen_roots.empty() ? m_workshop->open(m_workshop_root)
                                                            : m_workshop->open(m_worldgen_roots);
                if (error) {
                    m_workshop_error = error.message();
                } else {
                    beginWorkshopSourceLoad_(requested_root);
                }
            }
            return {};
        }

        [[nodiscard]] std::error_code restoreWorkshopCamera_() {
            if (m_pan_controller) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, configureGameCameraWorld_());
                PPR_RETURN_ERROR_ON_FAIL(Demo, m_pan_controller->setPlaneHeight(m_workshop_game_plane_height));

                m_pan_controller->focusOn(m_workshop_game_centre);
                m_pan_controller->resetInputState();
                m_pan_controller->setFollowTarget(m_workshop_game_follow);
            }

            return {};
        }

        [[nodiscard]] std::error_code finishWorkshop_() {
            m_workshop_finish_pending = true;
            if (m_driver and not m_world_transition.m_returning) {
                m_world_transition = {};
                m_world_transition.m_previous = m_workshop_game_facts;
                m_world_transition.m_reservation_epoch = reservationEpoch_();
                m_world_transition.m_returning = true;
                m_world_transition.m_phase = game::ESessionWorldPhase::resuming;
                if (not m_workshop_restoring) {
                    restoreWorldFacts_(m_workshop_game_facts);
                }

                m_driver->setPaused(true);
                m_world_frame_presented = false;
            }

            if (m_driver and m_world_transition.m_phase != game::ESessionWorldPhase::complete) {
                const auto step = game::advanceSessionWorldTransition(
                    m_world_transition, m_driver.get(), nullptr, m_matter_runtime,
                    {.m_world = {m_world_view.m_id, m_candidate_generation, m_candidate_fingerprint}});
                PPR_RETURN_ERROR_ON_FAIL(Demo, step);
                if (*step == game::ESessionWorldStep::render_return) {
                    m_world_published = true;
                    m_candidate_activated = true;
                    m_driver_ready = true;
                    m_world_modal = true;
                    PPR_RETURN_ERROR_ON_FAIL(Demo, restoreWorkshopCamera_());
                }

                // Close may abandon visibility, but never an admitted owner
                // operation. It proceeds through the same terminal detach/drain.
                if (m_world_transition.m_phase != game::ESessionWorldPhase::awaiting_presentation or
                    not m_close_requested.load(std::memory_order_acquire)) {
                    return {};
                }
            }

            m_workshop_finish_pending = false;
            m_workshop_game_particles.reset();
            m_workshop_open = false;
            m_workshop_closing = false;
            m_workshop_restoring = false;
            m_workshop_stage.reset();
            m_workshop_queued.reset();
            m_workshop_restore.reset();
            m_workshop_staged_preview.reset();
            m_workshop_queued_preview.reset();
            m_workshop_displayed_preview.reset();
            m_world_modal = false;
            m_world_published = true;
            m_candidate_begun = false;
            m_candidate_cancel_needed = false;
            const bool edit_terrain = std::exchange(m_workshop_edit_terrain, false);
            if (m_driver) {
                if (not m_driver->matterAttached() and m_driver->matterState() != nullptr) {
                    m_resume_matter = true;
                }

                m_driver->setPaused(m_workshop_pause);
                m_simulation_anchor.reset();
                clearControlInput_();
                if (edit_terrain and m_world_transition.m_phase == game::ESessionWorldPhase::complete) {
                    selectTool_(m_ui_state.m_terrain_tool);
                }
            } else {
                m_close_requested.store(true, std::memory_order_release);
            }
            return {};
        }

        [[nodiscard]] std::error_code requestWorkshopGame_(config::Diagnostics &diagnostics) {
            const auto *const session = m_workshop->session();
            const std::filesystem::path typed_root{m_workshop_ui.m_root.data()};
            const bool loaded_source_selected = not m_workshop_loaded_root_text.empty() and
                                                typed_root.lexically_normal().string() == m_workshop_loaded_root_text;
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, session and
                              loaded_source_selected and
                              not m_workshop_capturing and
                              not m_workshop->busy() and
                              m_workshop_game_phase == WorkshopGamePhase::none and
                              session->validatedRevision() == session->revision() and
                              session->validatedCatalog() and
                              not m_workshop->draftInvalid()
                          ? std::error_code{}
                          : std::make_error_code(std::errc::operation_not_permitted));

            const std::string profile{m_workshop_ui.m_profile.data()};
            const auto world = colony::resolveContentWorld(*session->validatedCatalog(), profile, diagnostics);
            PPR_RETURN_ERROR_ON_FAIL(Demo, world);

            const auto packs = session->sourceIndex().packs();
            auto qualified = asset::qualifyName(profile, packs.front().m_manifest.m_value.m_pack_id);
            PPR_RETURN_ERROR_ON_FAIL(Demo, qualified);

            m_pending_authored_game_source = std::make_shared<const colony::AuthoredGameSource>(
                colony::AuthoredGameSource{session->draftSnapshot(), qualified->string()});
            m_workshop->configureLivePreview(false, {}, m_workshop_ui.m_mode);
            m_workshop->cancel();
            m_workshop_queued.reset();
            m_workshop_queued_preview.reset();
            m_workshop_game_phase = WorkshopGamePhase::draining_preview;
            return {};
        }

        [[nodiscard]] std::string_view workshopTerrainUnavailable_() const {
            if (m_workshop_capturing) {
                return "Wait for the captured game.";
            }

            if (m_workshop_closing or
                m_workshop_transition != WorkshopTransition::none or
                m_workshop_game_phase != WorkshopGamePhase::none) {
                return "Wait for the current transition.";
            }

            if (m_workshop->busy() or m_workshop_stage or m_workshop_load_pending) {
                return "Wait for validation and current work.";
            }

            if (m_driver) {
                return {};
            }

            const auto *const session = m_workshop->session();
            if (not session) {
                return "Load a pack first.";
            }

            if (std::filesystem::path{m_workshop_ui.m_root.data()}.lexically_normal().string() !=
                m_workshop_loaded_root_text) {
                return "Load the selected source first.";
            }

            if (m_workshop_ui.m_world_edge != colony::kRenderedWorldEdge) {
                return "Rendered games use 1024-square maps.";
            }

            if (not session->validatedCatalog() or
                session->validatedRevision() != session->revision() or
                m_workshop->draftInvalid() or
                std::ranges::find(m_workshop_ui.m_record_keys[4u], std::string_view{m_workshop_ui.m_profile.data()}) ==
                    m_workshop_ui.m_record_keys[4u].end()) {
                return "Select a world and validate the current draft.";
            }

            return {};
        }

        [[nodiscard]] std::error_code advanceWorkshop_() {
            if (m_workshop_game_phase == WorkshopGamePhase::generating) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, advanceWorldJob_());
                if (m_driver and m_world_published) {
                    m_authored_game_source = std::move(m_pending_authored_game_source);
                    m_workshop_game_phase = WorkshopGamePhase::none;
                    m_workshop_open = false;
                    m_workshop_stage.reset();
                    m_workshop_queued.reset();
                    m_workshop_displayed_preview.reset();
                    m_workshop_restore.reset();
                    m_workshop_displayed = false;
                } else if (not m_world_job->busy() and not m_world_command and not m_candidate_cancel_needed) {
                    const auto job = m_world_job->view();
                    if (job.m_state == colony::EWorldJobState::failed or
                        job.m_state == colony::EWorldJobState::cancelled) {
                        m_workshop_error = job.m_error ? job.m_error.message() +
                                                             "\n" +
                                                             std::string{m_world_job->diagnosticText()}
                                                       : "Game preparation cancelled; authoring draft retained.";
                        m_pending_authored_game_source.reset();
                        m_workshop_edit_terrain = false;
                        m_workshop_game_phase = WorkshopGamePhase::none;
                        m_world_modal = false;
                    }
                }

                return {};
            }

            if (m_close_requested.load(std::memory_order_acquire) and not m_workshop_closing) {
                m_close_requested.store(false, std::memory_order_release);
                PPR_RETURN_ERROR_ON_FAIL(Demo, requestWorkshopTransition_(WorkshopTransition::exit));
            }
            if (m_workshop_closing) {
                if (m_workshop_game_phase == WorkshopGamePhase::draining_preview) {
                    m_workshop_game_phase = WorkshopGamePhase::none;
                    m_pending_authored_game_source.reset();
                    m_workshop_edit_terrain = false;
                }

                m_workshop->configureLivePreview(false, {}, m_workshop_ui.m_mode);
                m_workshop->cancel();
                m_workshop_queued.reset();
                m_workshop_queued_preview.reset();
            }

            PPR_RETURN_ERROR_ON_FAIL(Demo, m_workshop->update());
            settleWorkshopSourceLoad_();

            if (m_workshop_transition_saving and not m_workshop->busy()) {
                m_workshop_transition_saving = false;
                if (m_workshop->session() and not m_workshop->session()->dirty()) {
                    if (const auto error = completeWorkshopTransition_()) {
                        m_workshop_error = error.message();
                    }
                }
            }

            if (m_workshop_capturing) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, m_world_job->update(true));
                if (m_world_job->view().m_state == colony::EWorldJobState::prepared) {
                    if (not m_world_job->view().m_error) {
                        m_workshop_restore = std::make_unique<GridStagedFrame>(std::move(m_world_job->presentation()));
                    } else {
                        m_workshop_error = m_world_job->view().m_error.message();
                    }
                    m_driver = m_world_job->takeCaptured();
                    m_driver_ready = true;
                    m_workshop_capturing = false;
                    // Entry requires a restorable game picture before replacing it.
                    if (not m_workshop_restore) {
                        PPR_LOG(
                            Demo, warning, "Workshop entry failed; retaining game presentation",
                            {{"error", m_workshop_error}});
                        return finishWorkshop_();
                    }
                }
            } else {
                PPR_RETURN_ERROR_ON_FAIL(Demo, m_world_job->update(true));
            }

            if (auto prepared = m_workshop->takePresentation();
                prepared and not m_workshop_closing and m_workshop_game_phase == WorkshopGamePhase::none) {
                m_workshop_queued = std::move(prepared);
                m_workshop_queued_preview = m_workshop->previewHandle();
                m_workshop_queued_root = m_workshop->session()->root();
            }

            if (m_world_result) {
                const auto result = *std::exchange(m_world_result, std::nullopt);
                m_world_command_waiting = false;
                if (result.m_kind == EGridWorldCommand::begin and
                    result.m_error == std::errc::device_or_resource_busy) {
                    return {};
                }
                m_world_command.reset();
                if (result.m_error) {
                    if (m_workshop_restoring or
                        result.m_kind == EGridWorldCommand::activate or
                        result.m_kind == EGridWorldCommand::cancel) {
                        PPR_RETURN_ERROR_ON_FAIL(Demo, result.m_error);
                    }
                    m_workshop_error = "Preview publication failed: " + result.m_error.message();
                    m_candidate_cancel_needed = true;
                } else {
                    switch (result.m_kind) {
                        case EGridWorldCommand::begin: m_candidate_begun = true; break;
                        case EGridWorldCommand::append:
                        case EGridWorldCommand::advance: m_candidate_ready = result.m_ready; break;
                        case EGridWorldCommand::activate:
                            m_candidate_begun = false;
                            m_candidate_ready = false;
                            m_workshop_displayed = true;
                            m_workshop_displayed_preview = std::move(m_workshop_staged_preview);
                            m_workshop_displayed_root = std::move(m_workshop_staged_root);
                            m_workshop_displayed_mode = m_workshop_stage->m_diagnostic_mode;
                            m_workshop_stage.reset();
                            m_workshop_staged_preview.reset();
                            if (m_workshop_restoring) {
                                return finishWorkshop_();
                            }
                            break;
                        case EGridWorldCommand::cancel:
                            m_candidate_begun = false;
                            m_candidate_cancel_needed = false;
                            m_workshop_stage.reset();
                            m_workshop_staged_preview.reset();
                            break;
                    }
                }
            }

            if ((m_workshop_closing or m_workshop_game_phase == WorkshopGamePhase::draining_preview) and
                m_workshop_stage and
                not m_workshop_restoring and
                not activationPending_()) {
                m_candidate_cancel_needed = true;
            }
            if (m_workshop_stage and
                not m_workshop_restoring and
                m_workshop_staged_preview and
                not workshopPreviewMatches_(
                    *m_workshop_staged_preview, m_workshop_staged_root, m_workshop_stage->m_diagnostic_mode) and
                not activationPending_()) {
                m_candidate_cancel_needed = true;
            }

            if (m_world_command) {
                return submitWorldCommand_();
            }

            if (m_candidate_cancel_needed) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, queueWorldCommand_(EGridWorldCommand::cancel));
                return submitWorldCommand_();
            }

            if (m_workshop_game_phase == WorkshopGamePhase::draining_preview and
                not m_workshop_stage and
                not m_workshop_capturing and
                not m_workshop->busy() and
                not m_world_job->busy()) {
                m_loading_presented = false;
                const auto error = requestWorld_(
                    m_workshop_ui.m_seed, authoredGamePrepare_(m_pending_authored_game_source),
                    m_pending_authored_game_source->m_snapshot.m_parameters.m_world_edge);
                if (error) {
                    // Failed admission is a recoverable authoring operation; keep the workspace and its draft.
                    m_workshop_error = "Could not start the game: " + error.message();
                    m_pending_authored_game_source.reset();
                    m_workshop_edit_terrain = false;
                    m_workshop_game_phase = WorkshopGamePhase::none;
                    return {};
                }

                m_workshop_game_phase = WorkshopGamePhase::generating;
                return {};
            }

            if (m_workshop_closing and not m_workshop_stage and not m_workshop_capturing and not m_workshop->busy()) {
                if (m_workshop_restore and
                    m_workshop_displayed and
                    not m_close_requested.load(std::memory_order_acquire)) {
                    m_workshop_queued = std::move(m_workshop_restore);
                    m_workshop_restoring = true;
                } else {
                    return finishWorkshop_();
                }
            }
            if (not m_workshop_stage and m_workshop_queued and not m_workshop_capturing) {
                m_workshop_stage = std::move(m_workshop_queued);
                m_workshop_staged_preview = std::move(m_workshop_queued_preview);
                m_workshop_staged_root = std::move(m_workshop_queued_root);
                m_world_view.m_id = ++m_workshop_epoch;
                m_workshop_stage->m_diagnostic_revision = m_world_view.m_id;
                m_candidate_generation = m_workshop_restoring and m_driver ? m_driver->worldGeneration()
                                                                           : m_workshop_epoch;
                m_candidate_fingerprint = m_workshop_stage->m_content_fingerprint;
                m_candidate_next_chunk = 0u;
                m_candidate_begun = false;
                m_candidate_ready = false;
                if (not m_workshop_restoring and m_pan_controller and m_workshop_staged_preview) {
                    PPR_RETURN_ERROR_ON_FAIL(Demo, frameWorkshopPreview_(*m_workshop_staged_preview));
                }
            }

            if (m_workshop_stage) {
                if (not m_candidate_begun) {
                    PPR_RETURN_ERROR_ON_FAIL(Demo, queueWorldCommand_(EGridWorldCommand::begin));
                } else if (m_candidate_next_chunk < m_workshop_stage->m_uploads.size()) {
                    PPR_RETURN_ERROR_ON_FAIL(Demo, queueWorldCommand_(EGridWorldCommand::append));
                } else {
                    PPR_RETURN_ERROR_ON_FAIL(
                        Demo, queueWorldCommand_(
                                  m_candidate_ready ? EGridWorldCommand::activate : EGridWorldCommand::advance));
                }
                PPR_RETURN_ERROR_ON_FAIL(Demo, submitWorldCommand_());
            }
            return {};
        }

        [[nodiscard]] static bool mutatesWorkshopDraft_(const colony::WorkshopIntent &intent) {
            return intent.m_kind == colony::EWorkshopIntent::edit_definition or
                   intent.m_kind == colony::EWorkshopIntent::edit_biome or
                   intent.m_kind == colony::EWorkshopIntent::clear_property or
                   intent.m_kind == colony::EWorkshopIntent::clone_definition or
                   intent.m_kind == colony::EWorkshopIntent::delete_definition;
        }

        void applyWorkshopIntent_(const colony::WorkshopIntent &intent, bool &edit_rejected) {
            auto *const session = m_workshop->session();

            std::error_code error{};
            config::Diagnostics diagnostics{32u};
            switch (intent.m_kind) {
                case colony::EWorkshopIntent::open:
                    error = requestWorkshopTransition_(
                        WorkshopTransition::open, std::filesystem::path{m_workshop_ui.m_root.data()});
                    break;
                case colony::EWorkshopIntent::preview:
                    error = m_workshop->requestPreview(workshopSpec_(), m_workshop_ui.m_mode);
                    break;
                case colony::EWorkshopIntent::preview_settings_changed:
                    error = m_workshop->setWorldEdge(m_workshop_ui.m_world_edge);
                    break;
                case colony::EWorkshopIntent::cancel:
                    m_workshop->cancel();
                    m_workshop_queued.reset();
                    m_workshop_queued_preview.reset();
                    if (m_workshop_stage and not activationPending_()) {
                        m_candidate_cancel_needed = true;
                    }
                    break;
                case colony::EWorkshopIntent::save: error = m_workshop->save(); break;
                case colony::EWorkshopIntent::reload:
                    if (session) {
                        Array<std::filesystem::path> roots;
                        roots.reserve(session->draftSource().m_packs.size());
                        for (const auto &pack: session->draftSource().m_packs) {
                            roots.push_back(pack.m_root);
                        }

                        error = requestWorkshopTransition_(WorkshopTransition::open, {}, std::move(roots));
                    }
                    break;
                case colony::EWorkshopIntent::revert:
                    if (session) {
                        error = session->revert();
                        if (not error) {
                            error = m_workshop->validate();
                        }
                    }
                    break;
                case colony::EWorkshopIntent::undo:
                case colony::EWorkshopIntent::redo:
                    if (session) {
                        const auto changed = intent.m_kind == colony::EWorkshopIntent::undo ? session->undo()
                                                                                            : session->redo();
                        if (not changed) {
                            error = changed.error();
                        } else if (*changed) {
                            error = m_workshop->validate();
                        }
                    }
                    break;
                case colony::EWorkshopIntent::edit_biome:
                    if (session) {
                        error = session->editBiome(intent.m_biome, intent.m_property, intent.m_value, diagnostics);
                        if (not error) {
                            error = m_workshop->validate();
                        }
                    }
                    break;
                case colony::EWorkshopIntent::edit_definition:
                case colony::EWorkshopIntent::clear_property:
                case colony::EWorkshopIntent::clone_definition:
                case colony::EWorkshopIntent::delete_definition:
                    if (session) {
                        if (intent.m_kind == colony::EWorkshopIntent::edit_definition) {
                            error = session->editDefinition(
                                intent.m_document, intent.m_key, intent.m_property, intent.m_value, diagnostics);
                        } else if (intent.m_kind == colony::EWorkshopIntent::clear_property) {
                            error = session->clearDefinitionProperty(
                                intent.m_document, intent.m_key, intent.m_property, diagnostics);
                        } else if (intent.m_kind == colony::EWorkshopIntent::clone_definition) {
                            error = session->cloneDefinition(
                                intent.m_document, intent.m_source_key, intent.m_key, diagnostics);
                        } else {
                            error = session->deleteDefinition(intent.m_document, intent.m_key, diagnostics);
                        }
                        if (not error) {
                            error = m_workshop->validate();
                        }
                    }
                    break;
                case colony::EWorkshopIntent::export_preview: {
                    const float2 centre = m_pan_controller->getCentre();
                    error = m_workshop->exportPreview(
                        std::filesystem::path{m_workshop_ui.m_export_path.data()},
                        {.m_center_x_m = static_cast<double>(centre.x),
                            .m_center_y_m = static_cast<double>(centre.y),
                            .m_zoom = static_cast<double>(m_pan_controller->getPlaneHeight()),
                            .m_view_mode = static_cast<u32>(m_workshop_ui.m_mode)});
                    break;
                }
                case colony::EWorkshopIntent::return_to_game:
                    if (m_driver or m_workshop_capturing) {
                        m_workshop->configureLivePreview(false, {}, m_workshop_ui.m_mode);
                        m_workshop_closing = true;
                    }
                    break;
                case colony::EWorkshopIntent::start_game:
                    error = edit_rejected ? std::make_error_code(std::errc::operation_not_permitted)
                                          : requestWorkshopGame_(diagnostics);
                    break;

                case colony::EWorkshopIntent::edit_terrain:
                    if (m_display_exercise) {
                        ++m_exercise_edit_terrain_intents;
                    }

                    if (const auto reason = workshopTerrainUnavailable_(); not reason.empty()) {
                        m_workshop_error = reason;
                        return;
                    }

                    if (m_driver) {
                        m_workshop->configureLivePreview(false, {}, m_workshop_ui.m_mode);
                        m_workshop_closing = true;
                    } else {
                        error = edit_rejected ? std::make_error_code(std::errc::operation_not_permitted)
                                              : requestWorkshopGame_(diagnostics);
                    }

                    m_workshop_edit_terrain = not error;
                    break;
                case colony::EWorkshopIntent::close:
                    error = requestWorkshopTransition_(WorkshopTransition::exit);
                    break;
            }

            if (error) {
                edit_rejected = edit_rejected or mutatesWorkshopDraft_(intent);
                if (diagnostics.hasErrors() and session) {
                    m_workshop_edit_diagnostics = diagnostics;
                    m_workshop_edit_diagnostics_revision = session->revision();
                    m_workshop_edit_diagnostics_root = session->root();
                    m_workshop_error = "Edit rejected. Select its diagnostic to find the property that needs fixing.";
                } else if (intent.m_kind == colony::EWorkshopIntent::open) {
                    m_workshop_error = "Could not open the pack. Check the pack root path: " + error.message();
                } else if (intent.m_kind == colony::EWorkshopIntent::save) {
                    m_workshop_error = "Could not save. Wait for current work to finish and check Diagnostics: " +
                                       error.message();
                } else {
                    m_workshop_error = error.message() + "\n" + diagnostics.format();
                }
            } else {
                if (intent.m_kind != colony::EWorkshopIntent::preview_settings_changed) {
                    m_workshop_error.clear();
                }
                if (intent.m_kind == colony::EWorkshopIntent::edit_definition or
                    intent.m_kind == colony::EWorkshopIntent::clear_property or
                    intent.m_kind == colony::EWorkshopIntent::edit_biome or
                    intent.m_kind == colony::EWorkshopIntent::undo or
                    intent.m_kind == colony::EWorkshopIntent::redo or
                    intent.m_kind == colony::EWorkshopIntent::revert) {
                    m_workshop_edit_diagnostics.clear();
                }
            }
        }

        void configureWorkshopPreview_() {
            m_workshop->configureLivePreview(
                m_workshop_ui.m_automatic_live and
                    not m_workshop_closing and
                    m_workshop_game_phase == WorkshopGamePhase::none and
                    m_workshop_transition == WorkshopTransition::none,
                workshopSpec_(), m_workshop_ui.m_mode);
        }

        void applyUnsavedAction_(const game::ui::EUnsavedAction action) {
            switch (action) {
                case game::ui::EUnsavedAction::save:
                    if (const auto error = m_workshop->save()) {
                        m_workshop_error = error.message();
                    } else {
                        m_workshop_transition_saving = true;
                    }
                    break;

                case game::ui::EUnsavedAction::discard:
                    if (const auto error = completeWorkshopTransition_()) {
                        m_workshop_error = error.message();
                    }
                    break;

                case game::ui::EUnsavedAction::cancel:
                    if (m_workshop_transition == WorkshopTransition::exit and
                        m_driver and
                        not m_workshop_restore and
                        not m_workshop_displayed) {
                        m_workshop_closing = true;
                    }

                    m_workshop_transition = WorkshopTransition::none;
                    m_workshop_transition_saving = false;
                    m_close_requested.store(false, std::memory_order_release);
                    break;

                case game::ui::EUnsavedAction::none: break;
            }
        }

        void drawWorkshop_() {
            auto *const session = m_workshop->session();
            Array<config::Diagnostic> property_diagnostics;
            const colony::WorldgenPanelView view = [&]() {
                const hal::ProfileScope scope{"Workshop.UI.Model"};

                const auto worker_diagnostics = m_workshop->propertyDiagnostics();
                property_diagnostics.assign(worker_diagnostics.begin(), worker_diagnostics.end());

                if (session and
                    m_workshop_edit_diagnostics_root == session->root() and
                    m_workshop_edit_diagnostics_revision == session->revision()) {
                    property_diagnostics.insert(
                        property_diagnostics.end(), m_workshop_edit_diagnostics.entries().begin(),
                        m_workshop_edit_diagnostics.entries().end());
                }

                return colony::WorldgenPanelView{
                    .m_source = session ? &session->draftSource() : nullptr,
                    .m_catalog = session ? session->validatedCatalog().get() : nullptr,
                    .m_preview = m_workshop_displayed_preview.get(),
                    .m_revision = session ? session->revision() : 0u,
                    .m_validated_revision = session ? session->validatedRevision() : 0u,
                    .m_status = m_workshop_error.empty() ? m_workshop->status() : std::string_view{m_workshop_error},
                    .m_diagnostics = m_workshop->diagnostics(),
                    .m_loaded_root = m_workshop_loaded_root_text,
                    .m_terrain_unavailable = workshopTerrainUnavailable_(),
                    .m_property_diagnostics = property_diagnostics,
                    .m_diagnostics_revision = session ? session->revision() : 0u,
                    .m_index = session ? &session->sourceIndex() : nullptr,
                    .m_exercise = m_display_exercise ? &m_exercise_ui : nullptr,
                    .m_dirty = session and session->dirty(),
                    .m_busy = m_workshop->busy(),
                    .m_can_undo = session and session->canUndo(),
                    .m_can_redo = session and session->canRedo(),
                    .m_publishing = m_workshop_stage != nullptr,
                    .m_closing = m_workshop_closing or
                                 m_workshop_transition != WorkshopTransition::none or
                                 m_workshop_game_phase != WorkshopGamePhase::none,
                    .m_preview_current = m_workshop_displayed_preview and
                                         workshopPreviewMatches_(
                                             *m_workshop_displayed_preview, m_workshop_displayed_root,
                                             m_workshop_displayed_mode),
                    .m_can_export = m_workshop_displayed_preview and
                                    m_workshop_displayed_preview.get() == m_workshop->preview(),
                    .m_draft_invalid = m_workshop->draftInvalid(),
                    .m_has_game = m_driver != nullptr or m_workshop_capturing,
                    .m_starting = m_workshop_game_phase != WorkshopGamePhase::none,
                    .m_can_start_game = session and
                                        m_workshop_ui.m_world_edge == colony::kRenderedWorldEdge and
                                        not m_workshop_capturing and
                                        not m_workshop->busy() and
                                        session->validatedCatalog() and
                                        session->validatedRevision() == session->revision() and
                                        not m_workshop->draftInvalid() and
                                        std::ranges::find(
                                            m_workshop_ui.m_record_keys[4u],
                                            std::string_view{m_workshop_ui.m_profile.data()}) !=
                                            m_workshop_ui.m_record_keys[4u].end()};
            }();

            auto workshop_intents = [&]() {
                const hal::ProfileScope scope{"Workshop.UI.Worldgen"};

                return colony::drawWorldgenPanel(m_workshop_ui, view);
            }();

            std::stable_partition(workshop_intents.begin(), workshop_intents.end(), mutatesWorkshopDraft_);
            for (auto &intent: workshop_intents) {
                postSessionDelivery_(std::move(intent));
            }

            const game::ui::UnsavedEditsView transition_view{
                .m_status = m_workshop->status(),
                .m_open = m_workshop_transition != WorkshopTransition::none,
                .m_busy = m_workshop->busy(),
                .m_saving = m_workshop_transition_saving};
            const auto action = game::ui::drawUnsavedEdits(transition_view);
            if (action != game::ui::EUnsavedAction::none) {
                postSessionDelivery_(action);
            }

            if (const auto *const preview = m_workshop_displayed_preview.get(); preview and m_workshop_displayed) {
                const auto map = screenMap_();
                const auto &bounds = preview->m_visible;
                const auto a = map.worldToClient(
                    float2{static_cast<float>(bounds.m_left) / 3.0f, static_cast<float>(bounds.m_bottom) / 3.0f});
                const auto b = map.worldToClient(
                    float2{static_cast<float>(bounds.m_right) / 3.0f, static_cast<float>(bounds.m_top) / 3.0f});
                if (a and b) {
                    const std::array marks{game::ui::FeedbackRect{
                        .m_min = float2{a->x, b->y},
                        .m_max = float2{b->x, a->y},
                        .m_thickness = 2.0f,
                        .m_role = game::ui::EFeedbackRole::preview}};
                    game::ui::drawFeedback(marks, map.m_viewport.m_client_size, {});
                }

                const auto input = game::ui::frontendInput();
                if (not input.m_mouse_captured and
                    input.m_primary_pressed and
                    not m_workshop_stage and
                    not m_workshop_queued) {
                    const auto cell = map.pickCell(input.m_pointer);
                    if (cell and
                        cell->m_x >= bounds.m_left and
                        cell->m_x < bounds.m_right and
                        cell->m_y >= bounds.m_bottom and
                        cell->m_y < bounds.m_top) {
                        const auto value = preview->m_grid.getCell(*cell);
                        if (value) {
                            std::string selected_key{};
                            if (value->m_element == 0u) {
                                selected_key = "vacuum";
                            } else {
                                config::Diagnostics diagnostics;
                                auto name = preview->m_catalog->materialAssetName(value->m_element, diagnostics);
                                if (name) {
                                    selected_key = name->string();
                                } else {
                                    m_workshop_error = name.error().message() + "\n" + diagnostics.format();
                                }
                            }

                            if (not selected_key.empty()) {
                                m_workshop_ui.m_pending_category = "materials";
                                m_workshop_ui.m_pending_key = std::move(selected_key);
                                m_workshop_ui.m_pending_property.clear();
                                m_workshop_ui.m_selection_pending = true;
                                m_workshop_ui.m_show_properties = true;
                            }
                        }
                    }
                }
            }
        }

    protected:
        [[nodiscard]] std::error_code render() override {
            const auto begin = m_worldgen_report ? m_observation_clock->now() : TimePoint{};
            PPR_DEFER {
                if (m_worldgen_report) {
                    m_max_render_work = std::max(m_max_render_work, m_observation_clock->now() - begin);
                }
            };
            // Live post and pixelization controls ride every rendered frame:
            // the game-owned session values are pushed before the render work
            // reads them, with no display transaction and no wait.
            game::applyPostProcessSettings(m_ui_state.m_post_process, m_ui_state.m_post);
            setPostProcessSettings(m_ui_state.m_post_process, effectivePixelScale_());
            setMsaaUpsampling(m_ui_state.m_msaa_upsampling);
            const float cell_size_m = m_driver ? 1.0f / static_cast<float>(m_driver->cellsPerMetre()) : 1.0f;
            setLightingInspectionSettings(
                game::lightingInspectionFrom(m_ui_state.m_world_light), m_ui_state.m_world_light.m_sky_hour,
                cell_size_m, game::lightingControlsFrom(m_ui_state.m_world_light));
            setGridRenderTuning(m_ui_state.m_grid_tuning);
            setSceneRenderSettings(m_ui_state.m_scene_render_settings);

            return super_t::render();
        }
        [[nodiscard]] colony::ETerrainPresentation liveTerrainMode_() const noexcept {
            return m_committed_preview_mode == EGridDiagnosticMode::textured ? colony::ETerrainPresentation::slab
                                                                             : colony::ETerrainPresentation::tiles;
        }

        [[nodiscard]] std::error_code serviceControls_() override {
            const auto begin = m_worldgen_report ? m_observation_clock->now() : TimePoint{};
            if (m_worldgen_report) {
                if (m_last_control_observed) {
                    m_max_control_gap = std::max(m_max_control_gap, begin - *m_last_control_observed);
                }
                m_last_control_observed = begin;
            }
            PPR_DEFER {
                if (m_worldgen_report) {
                    ++m_control_polls;
                    m_max_control_work = std::max(m_max_control_work, m_observation_clock->now() - begin);
                }
            };
            // Pumped control slices observe/latch only. World/driver mutation
            // belongs to serviceSimulation, outside render admission and waits.
            PPR_RETURN_ERROR_ON_FAIL(Demo, super_t::serviceControls_());
            if (m_presentation_capture and m_presentation_capture->m_frame and renderLaneOwnsRenderer_()) {
                // Drain during pacing too: the next display deadline can be
                // much farther away than the owner taking this frame.
                const auto completion = pumpRenderCompletions_();
                if (completion and completion != std::errc::operation_canceled) {
                    requestExit(completion);
                    PPR_RETURN_ERROR_ON_FAIL(Demo, completion);
                }
            }

            const auto boundary = m_driver ? m_driver->presentationBoundary() : std::nullopt;
            if (boundary) {
                publishPanelRows_();
            }

            if (not boundary or m_initial_presentation or m_world_modal or m_workshop_open) {
                return {};
            }

            if (m_driver->contentCatalog() and not m_driver->matterAttached() and not m_driver->particleView()) {
                if (m_live_seed_boundary != boundary) {
                    auto seeds = m_particle_presentation.capture(*m_driver);
                    PPR_RETURN_ERROR_ON_FAIL(Demo, seeds);
                    m_live_seeds = std::move(*seeds);
                    m_live_seed_boundary = boundary;
                }
            } else {
                m_live_seeds.clear();
                m_live_seed_boundary.reset();
            }

            colony::provisionLiveGridStage(
                *m_driver, m_present_full_refresh, liveTerrainMode_(), m_live_seeds.size(), m_sim_presentation_scratch,
                gridStageForProvisioning());
            const auto agents = m_driver->agentSummaries().size();
            provisionTriangleStage(
                agents * (1u + colony::kMaxPathPts) +
                2u * (m_driver->grid().chunksPerEdge() + 1u) +
                8u * sim::kChunkCount);
            return {};
        }

        [[nodiscard]] std::optional<TimePoint> nextSimulationDeadline() const noexcept override {
            if (not m_simulation_deadline or m_session_service.active()) {
                return std::nullopt;
            }

            if (m_session_service.acknowledgmentsPending()) {
                return TimePoint{};
            }

            if (m_matter_runtime.requestPending()) {
                return m_matter_runtime.serviceReady() ? std::optional{TimePoint{}} : std::nullopt;
            }

            if (m_presentation_capture) {
                return m_presentation_capture->m_frame ? std::nullopt
                                                       : std::optional{m_presentation_capture->m_deadline};
            }

            const bool exclusive = m_driver and m_driver->matterServicePending();
            const bool retained_ready = m_delivery_cursor < m_retained_deliveries.size() and
                                        (not m_driver or (not m_driver->growthTailHeld() and m_driver->captureReady()));
            return not exclusive and (m_session_service.pending() or retained_ready) ? std::optional{TimePoint{}}
                                                                                     : m_simulation_deadline;
        }

        [[nodiscard]] std::error_code updateDriver_(const TimeSpan elapsed, const TimePoint now) {
            const auto before = m_driver->presentationBoundary();
            PPR_RETURN_ERROR_ON_FAIL(Demo, m_driver->update(elapsed));
            if (m_display_exercise) {
                ++m_exercise_driver_updates;
            }

            if (const auto released = m_driver->releasedBoundary(); released and released != before) {
                publishPanelRows_();
                publishPanelWorld_();

                // Open a capture window near a drawable frame, leaving the
                // other releases available for catch-up slices. A skipped
                // client frame must never stop simulation indefinitely.
                const auto viewport = getMainViewport();
                const TimeSpan slice = TimeSpan{std::chrono::seconds{1}} / m_driver->tickHz();
                const auto target = getTargetFrameTime().value_or(TimeSpan{});
                const auto next_frame = m_last_client_update.value_or(now) + target;
                // Keep the release visible to control and capture requests,
                // but reserve a render only at the end of the admitted batch.
                if (m_world_frame_presented and
                    (m_driver->heldSlices() == 0u or m_driver->paused()) and
                    not m_world_modal and
                    not m_workshop_open and
                    not displayController().admissionSuspended() and
                    viewport and
                    not viewport->getWindow().m_iconified and
                    cameraViewport_().isDrawable() and
                    now >= m_next_capture_opportunity and
                    next_frame <= now + slice) {
                    m_presentation_capture = PresentationCaptureWindow{*released, now + 2 * slice};
                    m_next_capture_opportunity = now + std::max(slice, target);
                }
            }

            if (const auto rejected = m_driver->takeEditRejection()) {
                postDisplayNotice_("Terrain edit blocked: matter too close", rejected);
            }

            return {};
        }

        [[nodiscard]] std::error_code serviceSimulation(const TimePoint now) override {
            if (m_session_service.active()) {
                return {};
            }

            bool edit_rejected = false;
            {
                auto &acknowledgments = m_frame_acknowledgments;
                PPR_DEFER {
                    acknowledgments.clear();
                };
                m_session_service.takeAcknowledgments(acknowledgments);
                auto current = m_retained_deliveries.begin() + static_cast<std::ptrdiff_t>(m_delivery_cursor);
                while (current != m_retained_deliveries.end()) {
                    if (std::holds_alternative<RenderFrameResult>(*current) or
                        std::holds_alternative<GridWorldResult>(*current)) {
                        acknowledgments.push_back(std::move(*current));
                        current = m_retained_deliveries.erase(current);
                    } else {
                        ++current;
                    }
                }

                for (const auto &acknowledgment: acknowledgments) {
                    PPR_RETURN_ERROR_ON_FAIL(Demo, applySessionDelivery_(acknowledgment, now, edit_rejected));
                }
            }

            if (m_session_service.takeClose()) {
                m_close_requested.store(true, std::memory_order_release);
            }

            PPR_DEFER {
                const bool pending = (m_driver and (m_driver->matterServicePending() or m_driver->editPending())) or
                                     (m_world_job and m_world_job->busy()) or
                                     m_world_command or
                                     m_workshop_open or
                                     m_session_service.retriesPending();
                const bool running = m_driver and
                                     m_driver_ready and
                                     not m_driver->paused() and
                                     not m_driver->matterStalled() and
                                     m_world_frame_presented and
                                     not m_world_modal;
                if (pending) {
                    // The lane's readiness signal supersedes this retry for GPU work.
                    m_simulation_deadline = now + std::chrono::milliseconds{1};
                } else if (running and
                           m_simulation_anchor and
                           (m_driver->admitsElapsed() or m_driver->heldSlices() != 0u)) {
                    // Only fresh admission moves the anchor. A release must
                    // not charge the time spent waiting for the GPU twice.
                    m_simulation_deadline = *m_simulation_anchor + m_driver->nextTickDelay();
                } else {
                    const auto interval = running ? TimeSpan{std::chrono::seconds{1}} /
                                                        m_driver->tickHz() /
                                                        m_driver->speed()
                                                  : TimeSpan{std::chrono::seconds{1}} / 60;
                    m_simulation_deadline = now + std::max(TimeSpan{1}, interval);
                }
            };

            if (m_runtime_request) {
                auto completion = m_matter_runtime.advance(*m_runtime_request);
                PPR_RETURN_ERROR_ON_FAIL(Demo, completion);
                if (not *completion) {
                    return {};
                }

                m_runtime_request.reset();
                PPR_RETURN_ERROR_ON_FAIL(Demo, (**completion).m_execution.m_operation_error);
                PPR_RETURN_ERROR_ON_FAIL(Demo, (**completion).m_execution.m_transport_error);
                if (not (**completion).m_execution.m_ran) {
                    PPR_RETURN_ERROR_ON_FAIL(Demo, std::errc::operation_canceled);
                }
            }

            if (m_matter_runtime.requestPending() and not m_matter_runtime.serviceReady()) {
                return {};
            }

            if (m_workshop_finish_pending) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, finishWorkshop_());
                return {};
            }

            // The rollback's owned resume may still be queued/running while
            // the old durable driver is detached. Service that exact protocol
            // before ordinary update, including a latched close request.
            if (game::sessionTransitionOwnsDriverService(m_world_transition)) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, advanceWorldJob_());

                m_simulation_anchor = now;
                return {};
            }

            if (m_resume_matter and m_driver) {
                auto resumed = m_driver->advanceResumeMatter(m_matter_runtime);
                PPR_RETURN_ERROR_ON_FAIL(Demo, resumed);
                if (not *resumed) {
                    return {};
                }

                m_resume_matter = false;
            }

            // The owner revalidates the live permit at dequeue. Hold the
            // exact release through CPU consumption once a frame uses it.
            if (m_presentation_capture) {
                const auto &capture = *m_presentation_capture;
                if (m_driver and
                    m_driver->presentationBoundary() == capture.m_boundary and
                    (capture.m_frame or now < capture.m_deadline)) {
                    return {};
                }

                m_presentation_capture.reset();
            }

            // An owned door must reach its coordinator below: ordinary update
            // deliberately does nothing while that transaction quiesces Driver.
            if (m_driver and (m_driver->matterServicePending() or m_driver->editPending())) {
                const bool completing_tick = m_driver->physicsPending();
                PPR_RETURN_ERROR_ON_FAIL(Demo, updateDriver_({}, now));

                // A completed tick yields to the presentation decision above.
                // With no reservation, keep processing this service turn so
                // deliveries and repro stops still precede the next slice.
                if (not completing_tick or m_driver->physicsPending() or m_presentation_capture or m_driver->paused()) {
                    return {};
                }

                if (m_driver->heldSlices() == 0u and
                    (not m_simulation_anchor or now < *m_simulation_anchor + m_driver->nextTickDelay())) {
                    return {};
                }
            }

            auto batch = m_session_service.beginService(now);
            if (not batch) {
                return {};
            }

            PPR_DEFER {
                m_session_service.endService();
            };

            // A retry the service abandoned for exceeding its budget stays a
            // visible outcome: one warning and one bounded notice, exactly like
            // the permanent one-shot rejection above.
            for (const auto &expired: m_session_service.takeExpiredTools()) {
                reportExpiredToolOrder_(expired);
            }

            if (batch->m_close) {
                m_close_requested.store(true, std::memory_order_release);
            }

            if (m_delivery_cursor == m_retained_deliveries.size()) {
                m_retained_deliveries = std::move(batch->m_deliveries);
                m_delivery_cursor = 0u;
            } else {
                for (auto &delivery: batch->m_deliveries) {
                    m_retained_deliveries.push_back(std::move(delivery));
                }
            }

            const auto writes_world = [](const game::SessionDelivery &delivery) {
                return std::holds_alternative<game::SessionBuildOrder>(delivery) or
                       std::holds_alternative<game::SessionDigOrder>(delivery) or
                       std::holds_alternative<game::SessionParticleOrder>(delivery);
            };

            while (m_delivery_cursor < m_retained_deliveries.size()) {
                const auto &delivery = m_retained_deliveries[m_delivery_cursor];
                if (writes_world(delivery) and
                    m_driver and
                    (m_driver->growthTailHeld() or not m_driver->captureReady())) {
                    break;
                }

                PPR_RETURN_ERROR_ON_FAIL(Demo, applySessionDelivery_(delivery, now, edit_rejected));
                ++m_delivery_cursor;
                if (m_matter_runtime.requestPending()) {
                    return {};
                }
            }

            if (m_delivery_cursor == m_retained_deliveries.size()) {
                m_retained_deliveries.clear();
                m_delivery_cursor = 0u;
            } else {
                // A write behind the held head stays queued; Pause and Step
                // still reach the driver and can release a paused slice.
                auto delivery = m_retained_deliveries.begin() + static_cast<std::ptrdiff_t>(m_delivery_cursor + 1u);
                while (delivery != m_retained_deliveries.end()) {
                    if (writes_world(*delivery)) {
                        ++delivery;
                        continue;
                    }

                    PPR_RETURN_ERROR_ON_FAIL(Demo, applySessionDelivery_(*delivery, now, edit_rejected));
                    delivery = m_retained_deliveries.erase(delivery);
                    if (m_matter_runtime.requestPending()) {
                        return {};
                    }
                }
            }

            if (not m_workshop_open and
                not m_workshop_exit_authorized and
                m_workshop and
                m_workshop->session() and
                m_workshop->session()->dirty() and
                m_close_requested.exchange(false, std::memory_order_acq_rel)) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, requestWorkshopTransition_(WorkshopTransition::exit));
                m_workshop_pending = true;
            }

            if (m_workshop_open) {
                configureWorkshopPreview_();
                PPR_RETURN_ERROR_ON_FAIL(Demo, advanceWorkshop_());
                m_simulation_anchor = now;
                return {};
            }

            if (m_world_job) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, advanceWorldJob_());
                if (m_matter_runtime.requestPending() or m_resume_matter) {
                    clearControlInput_();
                    m_simulation_anchor = now;
                    return {};
                }
            }

            if (m_workshop_pending and
                m_driver and
                m_driver->captureReady() and
                not m_world_job->busy() and
                not m_world_command) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, openWorkshop_());
                m_simulation_anchor = now;
                return {};
            }

            PPR_RETURN_ERROR_ON_FAIL(Demo, advanceAcceptance_());

            if (m_preview_pending and (not m_driver or m_driver->captureReady())) {
                const auto mode = *std::exchange(m_preview_pending, std::nullopt);
                PPR_RETURN_ERROR_ON_FAIL(Demo, requestPreview_(mode));
            }

            if (m_driver and m_driver_ready) {
                const auto *const repro_world = m_driver->preparedWorld();
                if (m_repro_ticks and
                    repro_world != nullptr and
                    colony::isLightingLabProfile(repro_world->descriptor().m_profile) and
                    not m_repro_capture_pending and
                    m_driver->tickCount() >= *m_repro_ticks) {
                    m_repro_capture_pending = true;
                    m_driver->setPaused(true);
                    m_inspection_capture_requested = true;
                    getTimerManager().scheduleAfter(TimeDuration{8.0}, [&](const TimePoint) -> std::error_code {
                        requestExit();
                        return default_value_v;
                    });
                    m_simulation_anchor = now;
                    return {};
                }

                if (m_world_modal and not m_driver->physicsPending() and not m_driver->editPending()) {
                    // Keep the expected initial joint publication stable until
                    // its actual resident presentation acknowledges the modal.
                    m_simulation_anchor = now;
                    return {};
                }

                if (m_inspection_capture_requested and not m_driver->physicsPending() and not m_driver->editPending()) {
                    const auto captured = m_driver->advanceMatterSnapshot();
                    PPR_RETURN_ERROR_ON_FAIL(Demo, captured);
                    if (*captured) {
                        m_inspection_capture_requested = false;
                    }

                    m_simulation_anchor = now;
                    return {};
                }

                PPR_RETURN_ERROR_ON_FAIL(Demo, refreshRadialForce_());
                PPR_RETURN_ERROR_ON_FAIL(Demo, applyControlInput_());
                // Frozen profiling capture pauses through the ordinary driver
                // action at the admission boundary, before the first tick of
                // the published world and again after any transition restore.
                if (pauseProfileCaptureBeforeTick_()) {
                    m_simulation_anchor = now;
                    return {};
                }

                if (not m_simulation_anchor or m_driver->paused()) {
                    m_simulation_anchor = now;
                }

                const bool fresh = m_driver->admitsElapsed();
                const TimeSpan elapsed = fresh ? now - *m_simulation_anchor : TimeSpan{};
                PPR_RETURN_ERROR_ON_FAIL(Demo, updateDriver_(elapsed, now));

                if (fresh) {
                    m_simulation_anchor = now;
                }
            } else {
                m_simulation_anchor = now;
            }
            return {};
        }

        [[nodiscard]] std::error_code applySessionDelivery_(
            const game::SessionDelivery &delivery, const TimePoint now, bool &edit_rejected) {
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, std::visit(
                          [&](const auto &value) -> std::error_code {
                              using T = std::remove_cvref_t<decltype(value)>;
                              if constexpr (std::is_same_v<T, RenderFrameResult>) {
                                  settleGameFrame_(value);
                              } else if constexpr (std::is_same_v<T, GridWorldResult>) {
                                  applyGridWorldResult_(value);
                              } else if constexpr (std::is_same_v<T, game::SessionColonyIntent>) {
                                  if (m_driver and
                                      value.m_world == m_driver->worldGeneration() and
                                      m_world_frame_presented and
                                      not m_world_modal) {
                                      applyIntent_(value.m_intent, now);
                                  }
                              } else if constexpr (std::is_same_v<T, colony::WorkshopIntent>) {
                                  applyWorkshopIntent_(value, edit_rejected);
                              } else if constexpr (std::is_same_v<T, game::ui::EUnsavedAction>) {
                                  applyUnsavedAction_(value);
                              } else if constexpr (std::is_same_v<T, game::SessionBuildOrder>) {
                                  applyBuildOrder_(value, now);
                              } else if constexpr (std::is_same_v<T, game::SessionDigOrder>) {
                                  PPR_RETURN_ERROR_ON_FAIL(Demo, applyDigOrder_(value, now));
                              } else if constexpr (std::is_same_v<T, game::SessionParticleOrder>) {
                                  PPR_RETURN_ERROR_ON_FAIL(Demo, applyParticleOrder_(value, now));
                              } else if constexpr (std::is_same_v<T, game::SessionTerrainInput>) {
                                  applyTerrainInput_(value);
                              } else {
                                  if (not m_world_job or value.m_job != m_world_job->view().m_id) {
                                      return {}; // A modal action must not affect a later job.
                                  }

                                  switch (value.m_action) {
                                      case game::ui::EWorldAction::retry:
                                          PPR_RETURN_ERROR_ON_FAIL(Demo, requestWorld_(m_requested_seed));
                                          break;
                                      case game::ui::EWorldAction::quit:
                                          m_close_requested.store(true, std::memory_order_release);
                                          break;
                                      case game::ui::EWorldAction::cancel:
                                          if (m_preview_job) {
                                              m_world_job->cancel();
                                          } else {
                                              m_world_cancel_requested = true;
                                          }
                                          break;
                                      case game::ui::EWorldAction::none: break;
                                  }
                              }

                              PPR_RETURN_ERROR_ON_FAIL(Demo, m_input_error);
                              return {};
                          },
                          delivery));
            return {};
        }

        // ------------------------------------------------------------------
        // closed-session delivery admission
        // ------------------------------------------------------------------

        /// Late lane and world-completion acknowledgments can arrive after
        /// stopControls() or close() during teardown. Closed-session
        /// cancellation is expected and stays silent; every other admission
        /// failure remains a visible input error.
        void postSessionDelivery_(game::SessionDelivery delivery) {
            const auto posted = m_session_service.post(std::move(delivery));
            if (posted and posted != std::errc::operation_canceled) {
                retainInputError_(posted);
            }
        }

        void deferSessionTool_(game::SessionToolOrder order, const TimePoint now) {
            const auto deferred = m_session_service.deferTool(std::move(order), now);
            if (deferred and deferred != std::errc::operation_canceled) {
                retainInputError_(deferred);
            }
        }

        /// The service abandoned a genuinely transient order because its budget
        /// ran out. Like a one-shot rejection this stays a visible outcome: one
        /// warning and one bounded notice name the tool, and nothing is retained.
        void reportExpiredToolOrder_(const game::SessionToolOrder &order) noexcept {
            const std::string_view label = std::visit(
                [](const auto &value) -> std::string_view {
                    using T = std::remove_cvref_t<decltype(value)>;
                    if constexpr (std::is_same_v<T, game::SessionBuildOrder>) {
                        return value.m_tool == colony::EColonyTool::build_wall   ? "wall order expired"
                               : value.m_tool == colony::EColonyTool::build_lamp ? "lamp order expired"
                                                                                 : "demolish order expired";
                    } else if constexpr (std::is_same_v<T, game::SessionDigOrder>) {
                        return "dig order expired";
                    } else {
                        return "particle stroke expired";
                    }
                },
                order);

            PPR_LOG(Demo, warning, "tool order retry expired", {{"tool", label}});
            postDisplayNotice_(label, std::make_error_code(std::errc::timed_out));
        }

        void onGridWorldCompleted_(const GridWorldResult &result) override {
            postSessionDelivery_(result);
        }

        void applyGridWorldResult_(const GridWorldResult &result) {
            if (m_world_command and
                m_world_command_waiting and
                result.m_sequence == m_world_command->m_sequence and
                result.m_job_id == m_world_command->m_job_id and
                result.m_world_generation == m_candidate_generation and
                result.m_content_fingerprint == m_world_command->m_content_fingerprint) {
                if (m_worldgen_report) {
                    ++m_world_commands_observed;
                }
                m_world_result = result;
            }
        }

        [[nodiscard]] bool deferGracefulExit_() const noexcept override {
            // A pending capture owns the next update: defer the exit so one
            // more interactive frame can be presented and written, then the
            // settled capture requests the real exit.
            if (m_capture_frame_path and not m_capture_frame_complete.load(std::memory_order_acquire)) {
                m_capture_deferred.store(true, std::memory_order_release);
                return true;
            }
            if (not m_defer_close.load(std::memory_order_acquire)) {
                return false;
            }
            m_session_service.requestClose();
            return true;
        }

        [[nodiscard]] std::error_code initialize() override {
            PPR_RETURN_ERROR_ON_FAIL(Demo, enableSurfaceReadbackAtStartup());
            PPR_RETURN_ERROR_ON_FAIL(Demo, super_t::initialize());
            m_frame_acknowledgments.reserve(FrameRequestSlots::kCapacity + 2u);
            m_session_service.provisionInbox(FrameRequestSlots::kCapacity + 2u);
            m_ui_feedback.reserve(48u);
            m_owned_device_settled = false;
            auto rhi_service = getServices().get<IRhiService>();
            auto shader_service = getServices().get<IShaderService>();
            // A compile failure is a build error, never a retryable load state:
            // log the diagnostic chain and terminate instead of loading forever.
            shader::setFatalOnCompileError(true);
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, rhi_service.isValid() and shader_service.isValid()
                          ? std::error_code{}
                          : std::make_error_code(std::errc::not_connected));
            rhi::ICommandQueue *const graphics_queue = getRenderer().graphicsQueue();
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, graphics_queue != nullptr ? std::error_code{} : std::make_error_code(std::errc::not_connected));
            auto request = m_matter_runtime.beginInitialize(
                renderLane(), rhi_service->getDevice(), *graphics_queue, *shader_service, getContentDir().path(),
                *m_observation_clock, m_worldgen_report ? m_observation_clock : nullptr,
                m_ui_state.m_experimental_contact);
            PPR_RETURN_ERROR_ON_FAIL(Demo, request);
            m_runtime_request = *request;
            m_simulation_deadline = TimePoint{};
            m_simulation_anchor.reset();
            m_presentation_capture.reset();
            m_next_capture_opportunity = TimePoint{};
            m_last_client_update.reset();

            const auto &clock = ITimerClock::steady();
            m_world_job = std::make_unique<colony::WorldJob>(
                parallel::backgroundPool(),
                [roots = m_worldgen_roots, profile = m_worldgen_profile, &clock](
                    const colony::ColonyDriverDesc &request, const sim::GenerationExecution &execution,
                    config::Diagnostics &diagnostics) -> Expected<std::unique_ptr<colony::ColonyDriver>> {
                    auto prepared = colony::prepareWorld(
                        roots, profile, request.m_seed, clock, diagnostics, execution, request.m_world_edge);
                    PPR_RETURN_UNEXPECTED_ON_FAIL(Demo, prepared);
                    PPR_RETURN_UNEXPECTED_ON_FAIL(Demo, execution.m_context->error());

                    const asset::RequestGeneration generation{request.m_world_generation};
                    auto images = colony::ContentPresentationRequest::start(
                        prepared->catalogOwner(), generation, execution.m_context, diagnostics);
                    PPR_RETURN_UNEXPECTED_ON_FAIL(Demo, images);
                    auto ready = images->finish(diagnostics);
                    PPR_RETURN_UNEXPECTED_ON_FAIL(Demo, ready);
                    PPR_RETURN_UNEXPECTED_ON_FAIL(Demo, prepared->attachPresentation(std::move(*ready), generation));
                    PPR_RETURN_UNEXPECTED_ON_FAIL(Demo, execution.m_context->error());
                    auto driver = std::make_unique<colony::ColonyDriver>();
                    PPR_RETURN_UNEXPECTED_ON_FAIL(
                        Demo, driver->initPrepared(request, std::move(*prepared), &execution));
                    return driver;
                });

            m_close_requested.store(false, std::memory_order_release);
            m_defer_close.store(true, std::memory_order_release);
            m_loading_presented = false;
            // Separate existing pools keep exact generation off its chunk workers;
            // the production raster falls back to serial execution on its own pool.
            m_workshop = std::make_unique<colony::WorldgenWorkshop>(
                parallel::backgroundPool(), *m_observation_clock, &parallel::foregroundPool(), m_map_size);
            if (not m_workshop_startup) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, requestWorld_(m_requested_seed));
            }

            const PanCameraController::ViewportSource source{std23::nontype<&TurboLarbin::cameraViewport_>, this};
            auto camera_controller = std::make_unique<PanCameraController>(source);
            const auto viewport = cameraViewport_();
            camera_controller->setViewport(viewport);

            const auto cell_metres = static_cast<float>(colony::kFineCellMetres);
            const float map_extent = static_cast<float>(m_map_size) * cell_metres;
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, camera_controller->setWorldGeometry(
                          map_extent, cell_metres, static_cast<float>(colony::kReferenceThicknessMetres)));

            // Convert the former default of 0.5 metres per logical pixel at
            // startup once. Subsequent window resizes retain this height.
            const bool rendered_overview = m_map_size == colony::kRenderedWorldEdge;
            const float plane_height = rendered_overview ? colony::kLightingLabOverviewVerticalSpanCells * cell_metres
                                                         : std::max(viewport.m_client_size.y, 1.0f) * 0.5f;
            PPR_RETURN_ERROR_ON_FAIL(Demo, camera_controller->setPlaneHeight(plane_height));

            const float centre = rendered_overview ? colony::kLightingLabOverviewCentreCell * cell_metres
                                                   : map_extent * 0.5f;
            camera_controller->focusOn(float2{centre, centre});

            // Borrow the controller for selection and follow controls.
            m_pan_controller.reset(camera_controller.get());
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, replaceMainCameraController(std::move(camera_controller), ECameraProjection::perspective));

            initializeInput_();
            PPR_RETURN_ERROR_ON_FAIL(Demo, uploadDebugDraw_());

            if (m_workshop_startup) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, openWorkshop_());
            }

            // Bounded runs request normal shutdown through the application timer.
            if (m_auto_exit_seconds.has_value()) {
                PPR_LOG(Demo, warning, "auto-exit timeout setup", {{"timeout_s", m_auto_exit_seconds->count()}});

                getTimerManager().scheduleAfter(m_auto_exit_seconds.value(), [&](const TimePoint) -> std::error_code {
                    const auto *const prepared = m_driver ? m_driver->preparedWorld() : nullptr;
                    if (prepared != nullptr and colony::isLightingLabProfile(prepared->descriptor().m_profile)) {
                        // Take one demand snapshot so the live-matter companion
                        // records the presented state rather than the last
                        // CPU mirror, then exit after the readback settles.
                        m_driver->setPaused(true);
                        m_inspection_capture_requested = true;
                        getTimerManager().scheduleAfter(TimeDuration{8.0}, [&](const TimePoint) -> std::error_code {
                            requestExit();
                            return default_value_v;
                        });
                        return default_value_v;
                    }

                    requestExit();
                    return default_value_v;
                });
            }
            return {};
        }

        [[nodiscard]] std::error_code uploadDebugDraw_() {
            // Explicit affinity-and-quiescence contract: this direct
            // upload (and the Editor's direct scene release) is legal
            // ONLY at startup before the lane owns the pass, or after
            // lane quiescence during shutdown. Mid-run it must go
            // through the staged payload transported to the owner lane.
            // Clockwise unit quad in XY facing +Z (this pipeline culls the
            // other winding); shared by capsules and path polylines.
            const mesh::StaticMeshVertex quad[4] = {
                {{-0.5f, -0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f},
                    {1.0f, 1.0f, 1.0f, 1.0f}},
                {{0.5f, -0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f},
                    {1.0f, 1.0f, 1.0f, 1.0f}},
                {{0.5f, 0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {1.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f},
                    {1.0f, 1.0f, 1.0f, 1.0f}},
                {{-0.5f, 0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f},
                    {1.0f, 1.0f, 1.0f, 1.0f}},
            };
            const u32 quad_indices[6] = {0u, 3u, 2u, 0u, 2u, 1u};

            TrianglePass &pass = getTrianglePass();
            const auto bag = pass.uploadMesh(
                std::span<const mesh::StaticMeshVertex>{quad, 4u}, std::span<const u32>{quad_indices, 6u});
            if (not bag) {
                return bag.error();
            }

            const TextureHandle no_textures[4] = {{}, {}, {}, {}};
            mesh::MaterialAsset agent_asset{};
            agent_asset.m_base_color = float4{1.0f, 0.55f, 0.15f, 1.0f};
            agent_asset.m_metallic = 0.0f;
            agent_asset.m_roughness = 1.0f;
            const auto agent_material = pass.packMaterial(agent_asset, std::span<const TextureHandle>{no_textures, 4u});
            if (not agent_material) {
                return agent_material.error();
            }

            mesh::MaterialAsset path_asset{};
            path_asset.m_base_color = float4{0.2f, 0.9f, 0.9f, 1.0f};
            path_asset.m_metallic = 0.0f;
            path_asset.m_roughness = 1.0f;
            const auto path_material = pass.packMaterial(path_asset, std::span<const TextureHandle>{no_textures, 4u});
            if (not path_material) {
                return path_material.error();
            }

            m_quad_bag = *bag;
            m_agent_material = *agent_material;
            m_path_material = *path_material;
            m_debug_draw_ready = true;
            return {};
        }

        [[nodiscard]] float4x4 debugModel_(
            const float x, const float y, const float angle, const float sx, const float sy) noexcept {
            const float c = std::cos(angle);
            const float s = std::sin(angle);
            return float4x4{
                float4{sx * c, sx * s, 0.0f, 0.0f},
                float4{-sy * s, sy * c, 0.0f, 0.0f},
                float4{0.0f, 0.0f, 1.0f, 0.0f},
                float4{x, y, -0.25f, 1.0f},
            };
        }

        [[nodiscard]] std::error_code submitChunkBorder_(
            TrianglePass::TriangleStagedFrame &stage, const sim::ChunkPos chunk, const u32 expand,
            const MaterialHandle material) {
            const float cell_metres = 1.0f / static_cast<float>(m_driver->cellsPerMetre());
            const float origin_x = static_cast<float>(chunk.m_x * sim::kChunkEdge) * cell_metres;
            const float origin_y = static_cast<float>(chunk.m_y * sim::kChunkEdge) * cell_metres;
            const float expand_f = static_cast<float>(expand) * cell_metres;
            const float min_x = origin_x - expand_f;
            const float min_y = origin_y - expand_f;
            const float edge = static_cast<float>(sim::kChunkEdge) * cell_metres + expand_f * 2.0f;

            // Four one-cell borders; staged snapshots are replayed by the
            // lane onto the pass (m_instances replaces any editor
            // scene-staged entries, like the old pass.clearInstances).
            const float4x4 edges[4] = {
                debugModel_(min_x + edge * 0.5f, min_y + cell_metres * 0.5f, 0.0f, edge, cell_metres),
                debugModel_(min_x + edge * 0.5f, min_y + edge - cell_metres * 0.5f, 0.0f, edge, cell_metres),
                debugModel_(min_x + cell_metres * 0.5f, min_y + edge * 0.5f, 0.0f, cell_metres, edge),
                debugModel_(min_x + edge - cell_metres * 0.5f, min_y + edge * 0.5f, 0.0f, cell_metres, edge),
            };

            if (stage.m_instances.capacity() - stage.m_instances.size() < std::size(edges)) {
                return std::make_error_code(std::errc::no_buffer_space);
            }

            for (const float4x4 &model: edges) {
                stage.m_instances.push_back(
                    TrianglePass::SubmittedInstance{.m_bag = m_quad_bag, .m_material = material, .m_model = model});
            }
            return {};
        }

        /// One band (a single quad) through the shared bag and an existing
        /// material. Serves the grid overlay and the edit/wake chunk
        /// outlines that remain in the pass (no new GPU handles).
        [[nodiscard]] std::error_code submitBand_(
            TrianglePass::TriangleStagedFrame &stage, const float cx, const float cy, const float sx, const float sy,
            const MaterialHandle material) {
            if (stage.m_instances.size() == stage.m_instances.capacity()) {
                return std::make_error_code(std::errc::no_buffer_space);
            }

            stage.m_instances.push_back(
                TrianglePass::SubmittedInstance{
                    .m_bag = m_quad_bag, .m_material = material, .m_model = debugModel_(cx, cy, 0.0f, sx, sy)});
            return {};
        }

        /// Screen-space feedback palette: the same cyan/orange the debug-draw
        /// materials use, so overlay, chrome, and (remaining) world outlines
        /// agree. Cyan marks selection and diggable/pinned structure; orange
        /// marks hover and the footprint preview.
        inline static constexpr auto kFeedbackCyan = game::ui::EFeedbackRole::selection;
        inline static constexpr auto kFeedbackOrange = game::ui::EFeedbackRole::hover;

        /// Projection-derived pixels per world unit at a world point: two
        /// unit-separated points through the same forward formula the pick
        /// inverts, so screen-space line weights match the old
        /// pixel-derived band at every zoom with no second mapping.
        [[nodiscard]] static std::optional<float> overlayPixelsPerWorld_(
            const ScreenMap &map, const float2 at) noexcept {
            const std::optional<float2> origin = map.worldToClient(at);
            const std::optional<float2> unit_x = map.worldToClient(float2{at.x + 1.0f, at.y});
            if (not origin.has_value() or not unit_x.has_value()) {
                return std::nullopt;
            }

            const float ppw = std::abs(unit_x->x - origin->x);
            if (not (ppw > 0.0f) or not std::isfinite(ppw)) {
                return std::nullopt;
            }
            return ppw;
        }

        /// The fixed-facing camera projects the z=0 rectangle axis-aligned,
        /// so two opposite corners determine the screen rectangle.
        [[nodiscard]] static bool overlayProjectRect_(
            const ScreenMap &map, const float x0, const float y0, const float x1, const float y1, float2 &min_out,
            float2 &max_out) noexcept {
            const std::optional<float2> a = map.worldToClient(float2{x0, y0});
            const std::optional<float2> b = map.worldToClient(float2{x1, y1});
            if (not a.has_value() or not b.has_value()) {
                return false;
            }
            min_out = float2{std::min(a->x, b->x), std::min(a->y, b->y)};
            max_out = float2{std::max(a->x, b->x), std::max(a->y, b->y)};
            return true;
        }

        /// One rectangular outline in screen space: an ImGui rect border
        /// whose thickness centres on the edge, matching the old bands that
        /// straddled the rect edges half in and half out.
        static void overlayRectBorder_(
            Array<game::ui::FeedbackRect> &marks, const ScreenMap &map, const float cx, const float cy, const float hx,
            const float hy, const float band_world, const game::ui::EFeedbackRole color) {
            float2 min{};
            float2 max{};
            if (not overlayProjectRect_(map, cx - hx, cy - hy, cx + hx, cy + hy, min, max)) {
                return;
            }
            const std::optional<float> ppw = overlayPixelsPerWorld_(map, float2{cx, cy});
            if (not ppw.has_value()) {
                return;
            }
            marks.push_back({.m_min = min, .m_max = max, .m_thickness = band_world * *ppw, .m_role = color});
        }

        /// One hovered/pinned cell outline: the shared rect-border helper at
        /// the cell centre with half extents 0.5 and the standing 0.5-cell
        /// band, exactly as before.
        static void overlayCellBorder_(
            Array<game::ui::FeedbackRect> &marks, const ScreenMap &map, const sim::GlobalCellPos cell,
            const game::ui::EFeedbackRole color) {
            const float h = 1.0f / static_cast<float>(map.m_cells_per_metre);
            overlayRectBorder_(
                marks, map, (static_cast<float>(cell.m_x) + 0.5f) * h, (static_cast<float>(cell.m_y) + 0.5f) * h,
                0.5f * h, 0.5f * h, 0.5f * h, color);
        }

        /// Footprint preview in screen space: the inclusive min/max corners
        /// become one rect outlined at the same pixel-derived band the
        /// marker rings use, in the build palette's orange, with the same
        /// three states as before (valid solid, clamped with badges on the
        /// capped sides, invalid broken with corner gaps). The reason stays
        /// text in the tool strip, never drawn into the world.
        void overlayFootprintPreview_(Array<game::ui::FeedbackRect> &marks, const ScreenMap &map) {
            const bool committable = m_build_preview.m_reason[0] == '\0';
            if (not committable and not m_tool.m_footprint_anchor.has_value()) {
                return;
            }

            const float cell_metres = 1.0f / static_cast<float>(map.m_cells_per_metre);
            const float x0 = static_cast<float>(m_build_preview.m_min.m_x) * cell_metres;
            const float y0 = static_cast<float>(m_build_preview.m_min.m_y) * cell_metres;
            const float x1 = (static_cast<float>(m_build_preview.m_max.m_x) + 1.0f) * cell_metres;
            const float y1 = (static_cast<float>(m_build_preview.m_max.m_y) + 1.0f) * cell_metres;
            const float cx = (x0 + x1) * 0.5f;
            const float cy = (y0 + y1) * 0.5f;
            const float w = x1 - x0;
            const float h = y1 - y0;

            const float scale = m_pan_controller ? m_pan_controller->getLogicalMetresPerPixel() : 0.5f;
            const float band = std::clamp(scale * 1.5f, 0.25f, 0.75f);
            const float gap = std::clamp(scale * 1.0f, 0.10f, 0.50f);

            if (not committable) {
                // Broken outline: each side at 62% length leaves visible
                // gaps at the corners, and the thinner band sits below the
                // solid weight without ever vanishing at any zoom.
                constexpr float kSpan = 0.62f;
                const float thin = std::max(band * 0.55f, 0.15f);
                const std::optional<float> ppw = overlayPixelsPerWorld_(map, float2{cx, cy});
                if (not ppw.has_value()) {
                    return;
                }
                const float thickness = thin * *ppw;
                const std::optional<float2> top_a = map.worldToClient(float2{cx - w * kSpan * 0.5f, y0});
                const std::optional<float2> top_b = map.worldToClient(float2{cx + w * kSpan * 0.5f, y0});
                const std::optional<float2> bottom_a = map.worldToClient(float2{cx - w * kSpan * 0.5f, y1});
                const std::optional<float2> bottom_b = map.worldToClient(float2{cx + w * kSpan * 0.5f, y1});
                const std::optional<float2> left_a = map.worldToClient(float2{x0, cy - h * kSpan * 0.5f});
                const std::optional<float2> left_b = map.worldToClient(float2{x0, cy + h * kSpan * 0.5f});
                const std::optional<float2> right_a = map.worldToClient(float2{x1, cy - h * kSpan * 0.5f});
                const std::optional<float2> right_b = map.worldToClient(float2{x1, cy + h * kSpan * 0.5f});
                const bool complete = top_a.has_value() and
                                      top_b.has_value() and
                                      bottom_a.has_value() and
                                      bottom_b.has_value() and
                                      left_a.has_value() and
                                      left_b.has_value() and
                                      right_a.has_value() and
                                      right_b.has_value();
                if (not complete) {
                    return;
                }
                marks.push_back(
                    {.m_min = float2{top_a->x, top_a->y},
                        .m_max = float2{top_b->x, top_b->y},
                        .m_thickness = thickness,
                        .m_role = kFeedbackOrange,
                        .m_kind = game::ui::EFeedbackKind::line});
                marks.push_back(
                    {.m_min = float2{bottom_a->x, bottom_a->y},
                        .m_max = float2{bottom_b->x, bottom_b->y},
                        .m_thickness = thickness,
                        .m_role = kFeedbackOrange,
                        .m_kind = game::ui::EFeedbackKind::line});
                marks.push_back(
                    {.m_min = float2{left_a->x, left_a->y},
                        .m_max = float2{left_b->x, left_b->y},
                        .m_thickness = thickness,
                        .m_role = kFeedbackOrange,
                        .m_kind = game::ui::EFeedbackKind::line});
                marks.push_back(
                    {.m_min = float2{right_a->x, right_a->y},
                        .m_max = float2{right_b->x, right_b->y},
                        .m_thickness = thickness,
                        .m_role = kFeedbackOrange,
                        .m_kind = game::ui::EFeedbackKind::line});
                return;
            }

            overlayRectBorder_(marks, map, cx, cy, w * 0.5f, h * 0.5f, band, kFeedbackOrange);
            if (not m_build_preview.m_clamped) {
                return;
            }

            // Clamp badges: a 1.8x stroke laid one gap outside each cap
            // edge (outside = the direction the drag kept wanting to go),
            // flush with the outline's own ends. An axis is only badged
            // when it was actually cut back (its own clamped flag) and sits
            // at the cap, so a naturally full-width axis is never badged;
            // the badged side is the one away from the anchored corner -
            // the side the clamp gave back. The strip reports the same cap
            // in words, so the badge never carries the meaning alone.
            const bool cap_x = m_build_preview.m_clamped_x;
            const bool cap_y = m_build_preview.m_clamped_y;
            if (not cap_x and not cap_y) {
                return;
            }

            const float badge = band * 1.8f;
            const float offset = band * 0.5f + gap + badge * 0.5f;
            if (cap_x) {
                const bool cut_max_x = m_build_preview.m_anchor.m_x < m_build_preview.m_min.m_x + 3u;
                const float edge = cut_max_x ? x1 : x0;
                const float dir = cut_max_x ? offset : -offset;
                float2 min{};
                float2 max{};
                if (overlayProjectRect_(
                        map, edge + dir - badge * 0.5f, cy - (h + band) * 0.5f, edge + dir + badge * 0.5f,
                        cy + (h + band) * 0.5f, min, max)) {
                    marks.push_back(
                        {.m_min = min,
                            .m_max = max,
                            .m_role = kFeedbackOrange,
                            .m_kind = game::ui::EFeedbackKind::fill});
                }
            }
            if (cap_y) {
                const bool cut_max_y = m_build_preview.m_anchor.m_y < m_build_preview.m_min.m_y + 3u;
                const float edge = cut_max_y ? y1 : y0;
                const float dir = cut_max_y ? offset : -offset;
                float2 min{};
                float2 max{};
                if (overlayProjectRect_(
                        map, cx - (w + band) * 0.5f, edge + dir - badge * 0.5f, cx + (w + band) * 0.5f,
                        edge + dir + badge * 0.5f, min, max)) {
                    marks.push_back(
                        {.m_min = min,
                            .m_max = max,
                            .m_role = kFeedbackOrange,
                            .m_kind = game::ui::EFeedbackKind::fill});
                }
            }
        }

        /// Screen-space feedback on the non-consuming ImGui background draw
        /// list: no window, no capture, input routing untouched. Bound to
        /// committed agents plus hover, selection, and the active preview.
        /// Chrome-occlusion policy: feedback is CLIPPED to the world region
        /// and never drawn over panels. The clip rect outer bounds come from
        /// the real framebuffer-space viewport rect (client extent times the
        /// content scale) converted to ImGui coords through
        /// DisplayFramebufferScale — verified against the ImGui service
        /// setup, which sets DisplaySize from the client extent and
        /// DisplayFramebufferScale from the content scale — outward-rounded
        /// so the clip stays conservative, then inset by this frame's panel
        /// chrome (top bar, status line, side panel). A viewport/IO mismatch
        /// skips the overlay rather than misplacing feedback.
        void drawFeedbackOverlay_(const colony::ColonyUiFrame &frame) {
            const ScreenMap map = screenMap_();
            if (not map.m_valid) {
                return;
            }
            const hal::ProfileScope scope{"Game.UI.ProjectFeedback"};
            const auto agents = m_ui_presentation.m_agents;
            if (m_ui_feedback.capacity() < 2u * agents.size() + 48u) {
                deferClientFrame();
                return;
            }

            m_ui_feedback.clear();
            auto &marks = m_ui_feedback;

            // Colonist outlines, one treatment per agent — a persistent
            // selection outranks a transient hover, so the two never draw
            // on top of each other. Band and gaps keep the standing
            // pixel-derived formulas, so the weights match at every zoom;
            // the ring centre sits one gap outside the body plus half a
            // band, derived from the same 0.4 x 0.9 halves the hit-test
            // uses. The bolder hover band grows inward no further than
            // the body edge (gap >= 0.4 * band at every clamped zoom), so
            // it never covers the marker it outlines.
            const float scale = m_pan_controller ? m_pan_controller->getLogicalMetresPerPixel() : 0.5f;
            const float band = std::clamp(scale * 1.5f, 0.25f, 0.75f);
            const float gap = std::clamp(scale * 1.0f, 0.10f, 0.50f);
            const float outer_gap = std::clamp(scale * 3.0f, 0.30f, 1.50f);
            for (const colony::AgentSummary &agent: agents) {
                // Ring centre sits one gap outside the body, plus half a band.
                const float ring_x = 0.4f + gap + band * 0.5f;
                const float ring_y = 0.9f + gap + band * 0.5f;

                if (agent.m_key == m_selected_agent) {
                    overlayRectBorder_(marks, map, agent.m_x, agent.m_y, ring_x, ring_y, band, kFeedbackCyan);
                    // Outer ring: one outer_gap clear of the inner ring's
                    // outer edge, same band width.
                    const float outer_x = ring_x + outer_gap + band;
                    const float outer_y = ring_y + outer_gap + band;
                    overlayRectBorder_(marks, map, agent.m_x, agent.m_y, outer_x, outer_y, band, kFeedbackCyan);
                } else if (agent.m_key == m_hovered_agent) {
                    overlayRectBorder_(marks, map, agent.m_x, agent.m_y, ring_x, ring_y, band * 1.8f, kFeedbackOrange);
                } else {
                    overlayRectBorder_(marks, map, agent.m_x, agent.m_y, ring_x, ring_y, band, kFeedbackCyan);
                }
            }

            // Pointer preview in the same order the pass submission used:
            // a held footprint drag outlines the rect being sized (most
            // specific state first, dig stays out while a footprint tool
            // is active); the pinned outline stays independent of the
            // drag preview (both draw, the preview on top), so a held
            // drag never hides the pin; while dig is armed, the cell a
            // click would dig draws (cyan when diggable, agent orange
            // when it would not land); otherwise the pinned cell draws.
            const bool footprint_tool = m_ui_state.m_tool == colony::EColonyTool::build_wall or
                                        m_ui_state.m_tool == colony::EColonyTool::build_lamp or
                                        m_ui_state.m_tool == colony::EColonyTool::demolish;
            if (m_build_preview.m_active and footprint_tool) {
                if (m_ui_state.m_pinned.has_value()) {
                    overlayCellBorder_(marks, map, *m_ui_state.m_pinned, kFeedbackCyan);
                }
                overlayFootprintPreview_(marks, map);
            } else if (m_hover.m_world and (m_ui_state.m_tool == colony::EColonyTool::push or
                                               m_ui_state.m_tool == colony::EColonyTool::pull or
                                               m_ui_state.m_tool == colony::EColonyTool::spawn or
                                               m_ui_state.m_tool == colony::EColonyTool::destroy)) {
                const float cell_metres = 1.0f / static_cast<float>(map.m_cells_per_metre);
                const float2 centre{
                    (static_cast<float>(m_hover.m_target.m_x) + 0.5f) * cell_metres,
                    (static_cast<float>(m_hover.m_target.m_y) + 0.5f) * cell_metres};
                const float radius = static_cast<float>(m_ui_state.m_tools.m_radius_m);
                constexpr u32 segments = 48u;

                for (u32 index = 0u; index < segments; ++index) {
                    const float a = static_cast<float>(index) * (2.0f * std::numbers::pi_v<float> / segments);
                    const float b = static_cast<float>(index + 1u) * (2.0f * std::numbers::pi_v<float> / segments);
                    const auto from = map.worldToClient(
                        float2{centre.x + std::cos(a) * radius, centre.y + std::sin(a) * radius});
                    const auto to = map.worldToClient(
                        float2{centre.x + std::cos(b) * radius, centre.y + std::sin(b) * radius});

                    if (from and to) {
                        marks.push_back(
                            {.m_min = *from,
                                .m_max = *to,
                                .m_thickness = 1.5f,
                                .m_role = game::ui::EFeedbackRole::preview,
                                .m_kind = game::ui::EFeedbackKind::line});
                    }
                }
            } else if ((m_ui_state.m_tool == colony::EColonyTool::terrain_delete or
                           m_ui_state.m_tool == colony::EColonyTool::terrain_erode) and
                       m_hover.m_world) {
                const game::ui::EFeedbackRole color = m_hover.m_diggable ? kFeedbackCyan : kFeedbackOrange;
                overlayCellBorder_(marks, map, m_hover.m_target, color);
            } else if (m_ui_state.m_pinned.has_value()) {
                overlayCellBorder_(marks, map, *m_ui_state.m_pinned, kFeedbackCyan);
            }

            game::ui::drawFeedback(
                marks, map.m_viewport.m_client_size,
                {.m_top = frame.m_chrome_top,
                    .m_bottom = frame.m_chrome_bottom,
                    .m_right = frame.m_chrome_right,
                    .m_left = frame.m_chrome_left});
        }

        [[nodiscard]] std::error_code submitDebugInstances_(const std::span<const sim::ChunkPos> present_chunks) {
            // P2 pass-affinity: build the staged payload (owned snapshot of
            // {bag, material, model}); the lane's triangle-pass replay
            // CLEARS and re-submits all instances from it. This replaces the
            // old pass.clearInstances()/submitInstance() loop that ran on
            // main and raced the render lane's reads of the same pass state.
            auto &stage = beginTriangleStage();
            const float cell_metres = 1.0f / static_cast<float>(m_driver->cellsPerMetre());
            if (not m_debug_draw_ready) {
                return {};
            }

            // Slice 6 chunk grid overlay (V, off by default): one band
            // straddling every chunk boundary across the live world, and it
            // is submitted first so every body, path, and edit outline below
            // draws on top of it. The weight is half the old marker band's
            // while still coming from the same pixel-derived clamp, so the
            // grid stays a quiet reference at
            // every zoom (it never bloats close-in, never vanishes
            // zoomed-out, and never outshines a marker), and
            // cyan keeps it in the structural language shared by paths and
            // markers. Where it meets an edited
            // chunk's own outline (H) the two are the same line: that
            // outline is the fixed 0.5-cell stroke, always the heavier of
            // the pair, so the edit still reads as the marked one. The
            // band helper and the shared quad bag/materials are reused -
            // no new GPU handles.
            if (m_show_grid) {
                const float grid_scale = m_pan_controller ? m_pan_controller->getLogicalMetresPerPixel() : 0.5f;
                const float grid_band = std::max(std::clamp(grid_scale * 1.5f, 0.25f, 0.75f) * 0.5f, 0.10f);
                const float world_half = static_cast<float>(m_driver->grid().edge()) * cell_metres * 0.5f;
                const float stroke = grid_band * 0.5f;
                for (u32 line = 0u; line <= m_driver->grid().chunksPerEdge(); ++line) {
                    const float at = static_cast<float>(line * sim::kChunkEdge) * cell_metres;

                    // Horizontal (y = at) and vertical (x = at) lines, each
                    // centred on the boundary and spanning the whole world.
                    if (const std::error_code error = submitBand_(
                            stage, world_half, at, world_half, stroke, m_path_material)) {
                        return error;
                    }
                    if (const std::error_code error = submitBand_(
                            stage, at, world_half, stroke, world_half, m_path_material)) {
                        return error;
                    }
                }
            }

            for (const colony::AgentSummary &agent: m_driver->agentSummaries()) {
                if (stage.m_instances.size() == stage.m_instances.capacity()) {
                    return std::make_error_code(std::errc::no_buffer_space);
                }

                stage.m_instances.push_back(
                    TrianglePass::SubmittedInstance{
                        .m_bag = m_quad_bag,
                        .m_material = m_agent_material,
                        .m_model = debugModel_(agent.m_x, agent.m_y, 0.0f, 0.8f, 1.8f)});
            }

            // Agent rings, hover/selection outlines, and the pointer
            // preview now draw in the screen-space feedback overlay
            // (drawFeedbackOverlay_); the pass keeps bodies, paths, the grid
            // overlay, and the edit/wake outlines below.
            sim::Registry &registry = m_driver->registry();
            for (const auto &[entity, agent]: registry.view<colony::Agent>()) {
                (void) agent;
                const colony::PathComp *path = registry.get<colony::PathComp>(entity);
                if (path == nullptr or path->m_partial or path->m_count == 0u) {
                    continue;
                }
                float px = 0.0f;
                float py = 0.0f;
                const sim::BodyState *pose = registry.get<sim::BodyState>(entity);
                if (pose != nullptr) {
                    px = pose->m_x;
                    py = pose->m_y;
                }

                for (u32 point = 0u; point < path->m_count; ++point) {
                    const float qx = (static_cast<float>(path->m_pts[point].m_x) + 0.5f) * cell_metres;
                    const float qy = (static_cast<float>(path->m_pts[point].m_y) + 0.5f) * cell_metres;
                    const float dx = qx - px;
                    const float dy = qy - py;
                    const float length = std::sqrt(dx * dx + dy * dy);
                    if (length > 0.01f) {
                        if (stage.m_instances.size() == stage.m_instances.capacity()) {
                            return std::make_error_code(std::errc::no_buffer_space);
                        }

                        stage.m_instances.push_back(
                            TrianglePass::SubmittedInstance{
                                .m_bag = m_quad_bag,
                                .m_material = m_path_material,
                                .m_model = debugModel_(
                                    (px + qx) * 0.5f, (py + qy) * 0.5f, std::atan2(dy, dx), length, 0.3f)});
                    }
                    px = qx;
                    py = qy;
                }
            }

            // Overlay phase: last-edit chunk outlines plus the wake extent. The
            // quad bag and both materials are reused (no new GPU handles); the
            // world-space instances encode with the same camera snapshot as the
            // agent/path instances above in render(). Chunks come from the
            // same capture as the terrain upload and edit receipt.
            if (m_show_highlight) {
                for (const sim::ChunkPos chunk: present_chunks) {
                    if (const std::error_code error = submitChunkBorder_(stage, chunk, 0u, m_path_material)) {
                        return error;
                    }
                    if (const std::error_code error = submitChunkBorder_(
                            stage, chunk, colony::kDigWakeCells, m_agent_material)) {
                        return error;
                    }
                }
            }

            // Pointer preview (dig/pinned outlines, footprint preview) now
            // draws in the screen-space feedback overlay; the pass keeps the
            // edit/wake outlines above.
            return {};
        }

        // P2 consumption-deferred ack: fired once per frame result (lane
        // pump or inline execute). Only an applied grid frame acks the
        // driver's dirty set; a dropped or failed frame leaves its chunks
        // pending so the next buildable packet re-stages them. Full-refresh
        // + cache-reset armed flags consumed here; re-armed for replay on
        // drop/rail so recovery never goes through the wrong thread.
        // Durable slot settlement: applies to every recorded grid slot —
        // applied success acks the driver's captured dirty set (only when
        // the seed + per-chunk revisions still match the live dirty set,
        // matched clearing in ColonyDriver), and clears armed full-refresh;
        // any non-applied outcome re-arms the same armed flags for the
        // retry without touching the ack. GPU retirement stay distinct:
        // it lives in the fence/ledger; this hook owns only CPU-consumption.
        void onLaneFrameConsumed_(const RenderFrameResult &result) override {
            ApplicationEditor::onLaneFrameConsumed_(result);

            // Base credit settlement is immediate; game mutation waits for an
            // exclusive main service, including callbacks pumped by laneSync.
            postSessionDelivery_(result);
        }

        // ------------------------------------------------------------------
        // actual frame settlement
        // ------------------------------------------------------------------

        [[nodiscard]] ui::EScreenshotState screenshotStatus_() const noexcept {
            if (m_screenshot or m_capture_exit_pending) {
                return ui::EScreenshotState::pending;
            }
            // Automated capture modes reserve the same one-shot admission.
            if (m_display_exercise or m_capture_frame_path or not surfaceReadbackEnabled()) {
                return ui::EScreenshotState::unavailable;
            }
            return m_screenshot_failed ? ui::EScreenshotState::failed : ui::EScreenshotState::ready;
        }

        void requestScreenshot_(const ui::ReproductionInfo &reproduction) {
            const auto status = screenshotStatus_();
            if (status != ui::EScreenshotState::ready and status != ui::EScreenshotState::failed) {
                return;
            }

            const auto utc = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
            const auto executable = hal::process::currentExecutablePath();
            auto path = game::makeScreenshotPath(executable.parent_path() / "captures", utc, reproduction);
            std::error_code error{};
            if (executable.empty()) {
                error = std::make_error_code(std::errc::not_connected);
            } else {
                auto absolute = std::filesystem::absolute(path, error);
                if (not error) {
                    path = std::move(absolute);
                }
            }
            if (not error) {
                error = requestFrameCapture();
            }

            m_saved_screenshot_path.clear();
            m_screenshot_failed = static_cast<bool>(error);
            if (error) {
                game::logScreenshotFailure(path, error);
                return;
            }

            m_screenshot.emplace(
                PendingScreenshot{
                    .m_destination = std::move(path), .m_utc = utc, .m_sequence = currentFrameCaptureSequence()});
        }

        void bindScreenshotFrame_(const ui::ReproductionInfo &reproduction) {
            if (not m_screenshot or m_screenshot->m_frame) {
                return;
            }

            // Exactly one frame may carry this request at a time. A
            // never-attempted frame can be retried with its replacement's
            // metadata; later frames cannot overwrite the in-flight stamp.
            auto &capture = *m_screenshot;
            capture.m_destination = game::makeScreenshotPath(
                capture.m_destination.parent_path(), capture.m_utc, reproduction);
            capture.m_reproduction = ui::formatReproduction(reproduction);
            capture.m_frame = getFrameIndex();
            setFrameCaptureEligible(true);
        }

        void settleScreenshot_(const RenderFrameResult &result) {
            if (not m_screenshot or m_screenshot->m_frame != result.m_frame_id) {
                return;
            }

            auto &capture = *m_screenshot;
            if (not result.m_surface_capture_attempted) {
                capture.m_frame.reset();
                return;
            }
            if (result.m_surface_capture_sequence != capture.m_sequence) {
                return;
            }

            const auto saved = game::writeScreenshotResult(result, capture.m_destination, capture.m_reproduction);
            m_screenshot_failed = not saved;
            if (saved) {
                m_saved_screenshot_path = game::screenshotPathText(*saved);
            }

            if (const auto error = rearmSettledFrameCapture(capture.m_sequence)) {
                game::logScreenshotFailure(saved ? *saved : capture.m_destination, error);
                m_screenshot_failed = true;
            }
            m_screenshot.reset();
        }

        /// Arms the one-shot capture request exactly once. The base request
        /// owns the pending bit and the sequence; this side only remembers the
        /// sequence it must settle.
        [[nodiscard]] std::error_code armCaptureFrame_() {
            if (m_capture_frame_armed) {
                return {};
            }

            PPR_RETURN_ERROR_ON_FAIL(Demo, requestFrameCapture());
            m_capture_frame_sequence = currentFrameCaptureSequence();
            m_capture_frame_armed = true;
            return {};
        }

        /// Writes the captured frame and finishes a deferred exit. Runs on
        /// main; the result is the session-delivered copy of the lane frame.
        void settleCaptureFrame_(const RenderFrameResult &result) {
            if (not m_capture_frame_path or
                m_capture_frame_complete.load(std::memory_order_acquire) or
                not m_capture_frame_armed or
                not result.m_surface_capture_attempted or
                result.m_surface_capture_sequence != m_capture_frame_sequence) {
                return;
            }

            m_capture_frame_complete.store(true, std::memory_order_release);

            std::error_code capture_error = result.m_surface_capture_error;
            if (not capture_error and
                (not result.m_presented or result.m_dropped or result.m_error or not result.m_surface_pixels)) {
                capture_error = std::make_error_code(std::errc::state_not_recoverable);
            }
            if (not capture_error) {
                capture_error = writeSurfacePng(*result.m_surface_pixels, *m_capture_frame_path);

                // Best-effort companion snapshot: a capture failure still
                // reports the PNG, but a live-matter failure is diagnostics only.
                if (const auto *const matter = m_driver->liveMatterState(); matter != nullptr) {
                    auto matter_path = *m_capture_frame_path;
                    matter_path.replace_extension(".pprbasin");
                    if (const auto matter_error = writeLiveMatterSnapshot(matter_path, *matter); matter_error) {
                        PPR_LOG(
                            Demo, warning, "live matter snapshot failed",
                            {{"path", matter_path.string()}, {"error", matter_error.message()}});
                    }
                }
            }

            if (capture_error) {
                PPR_LOG(
                    Demo, error, "final frame capture failed",
                    {{"frame", result.m_frame_id}, {"error", capture_error.message()}});
            } else {
                PPR_LOG(
                    Demo, info, "final frame captured",
                    {{"path", m_capture_frame_path->string()}, {"frame", result.m_frame_id},
                        {"width", result.m_surface_pixels->m_extent.x}, {"height", result.m_surface_pixels->m_extent.y},
                        {"format", rhi::getFormatInfo(result.m_surface_pixels->m_format).name}});
            }

            if (std::exchange(m_capture_exit_pending, false)) {
                if (capture_error) {
                    requestExit(capture_error);
                } else {
                    requestExit();
                }
            }
        }

        /// Accepted fresh scene frames are A/B submitted and presented with the
        /// active world identity; retained UI-only frames and rejected frames
        /// never contribute to profiling readiness.
        void settleProfileCaptureFrame_(const RenderFrameResult &result) {
            if (not result.m_presented) {
                ++m_profile_rejected_frames;
                return;
            }
            if (result.m_error or result.m_dropped) {
                ++m_profile_rejected_frames;
                return;
            }

            const bool scene_submitted = result.m_stages[kRenderStageScene].m_settlement == FrameSettlement::kSubmitted;
            const bool resolve_submitted = result.m_stages[kRenderStageResolve].m_settlement ==
                                           FrameSettlement::kSubmitted;
            if (not scene_submitted or not resolve_submitted or result.m_presented_grid.m_world_generation == 0u) {
                ++m_profile_ui_only_frames;
                return;
            }

            ++m_profile_accepted_frames;
            const double active = time::seconds(result.m_active_elapsed);
            const bool new_world = m_profile_presented_world.m_world_generation !=
                                   result.m_presented_grid.m_world_generation;
            if (not m_profile_active_baseline_seeded or new_world) {
                // The packet's active elapsed is cumulative from packet capture:
                // seed the baseline at the first accepted frame of this world so
                // readiness measures presentation time rather than load time.
                m_profile_last_active_seconds = active;
                m_profile_active_baseline_seeded = true;
            } else if (active < m_profile_last_active_seconds) {
                m_profile_last_active_seconds = active;
            }
            m_profile_active_seconds += std::max(0.0, active - m_profile_last_active_seconds);
            m_profile_last_active_seconds = active;
            m_profile_last_scene_frame = result.m_frame_id;
            m_profile_last_screen_frame = result.m_frame_id;
            m_profile_presented_world = result.m_presented_grid;
        }

        void settleGameFrame_(const RenderFrameResult &result) {
            const bool surface_presented = result.m_presented and not result.m_error and not result.m_dropped;
            if (m_presentation_capture and
                m_presentation_capture->m_frame == result.m_frame_id and
                result.m_reservation_epoch == reservationEpoch_()) {
                if (surface_presented and
                    result.m_scene_source == EFrameSceneSource::live_ab and
                    result.m_world_boundary == m_presentation_capture->m_boundary) {
                    m_presentation_capture.reset();
                } else {
                    m_presentation_capture->m_frame.reset();
                }
            }

            const auto &picture = result.m_presented_reconstruction;
            if (m_profile_capture) {
                settleProfileCaptureFrame_(result);
            }
            if (m_display_exercise) {
                settleExerciseCapture_(result);
                if (result.m_reconstruction) {
                    m_exercise_history_available = true;
                    m_exercise_history_established = result.m_reconstruction->m_established;
                    if (result.m_reconstruction->m_reset) {
                        ++m_exercise_history_reset_count;
                        m_exercise_history_last_reset = *result.m_reconstruction;
                    }
                }
                if (surface_presented and picture and result.m_presented_grid.m_world_generation != 0u) {
                    if (m_exercise_terrain_toolbar and
                        m_exercise_terrain_toolbar->m_step == ETerrainToolbarStep::presented and
                        result.m_presented_grid == m_exercise_terrain_toolbar->m_world) {
                        auto &probe = *m_exercise_terrain_toolbar;
                        probe.m_c_frame = result.m_frame_id;
                        probe.m_c_fence = result.m_stages[kRenderStagePresent].m_submission;
                        probe.m_b_serial = picture->m_presentation_serial;
                        probe.m_b_fence = result.m_presented_picture_generation;
                        probe.m_boundary = result.m_world_boundary;
                    }

                    m_exercise_presented_frame = picture->m_frame;
                    m_exercise_presented_generation = result.m_surface_generation;
                    m_exercise_presented_world = result.m_presented_grid;
                    m_exercise_presented_inspection = result.m_inspection.has_value();
                    if (result.m_inspection) {
                        m_exercise_presented_inspection_settings = result.m_inspection->m_settings;
                    }
                    if (result.m_presented_lighting_matches_request) {
                        for (const auto &[frame, revision]: m_exercise_frame_revisions) {
                            if (frame == picture->m_frame) {
                                m_exercise_presented_live_revision = revision;
                                break;
                            }
                        }
                    }
                }
            }
            settleScreenshot_(result);
            settleCaptureFrame_(result);
            // Record the presented frame (and its present timing) before the
            // render observation so the per-frame record exists for the id.
            observeGpuTimings_(result);
            if (result.m_hrc_timing) {
                publishLightingScopes_(*result.m_hrc_timing);
            }
            publishRenderScopes_(result);
            if (result.m_execution_sample) {
                if (m_worldgen_report) {
                    auto &phase = m_worldgen_observations[observationPhase_()];
                    ++phase.m_executions;
                    phase.m_max_queue_delay = std::max(phase.m_max_queue_delay, m_last_execution->m_queue_delay);
                    phase.m_max_lane_execution = std::max(phase.m_max_lane_execution, m_last_execution->m_execution);
                }
            }

            if (m_worldgen_acceptance and surface_presented and picture) {
                ++m_acceptance_presentations;
                m_acceptance_presented_pixel_scale = picture->m_grid.m_pixel_scale;
                m_acceptance_presented_picture_serial = picture->m_presentation_serial;
            }
            if (m_worldgen_report and result.m_cpu_observations) {
                auto &sample = m_worldgen_observations[observationPhase_()];
                const auto &cpu = *result.m_cpu_observations;
                if (not sample.m_max_cpu_frame or
                    cpu.m_end - cpu.m_start > sample.m_max_cpu_frame->m_end - sample.m_max_cpu_frame->m_start) {
                    sample.m_max_cpu_frame = cpu;
                }
            }
            if (result.m_grid_observations) {
                m_acceptance_peak_atlases = std::max(
                    m_acceptance_peak_atlases, result.m_grid_observations->m_retained_atlases);
                m_acceptance_peak_textures = std::max(
                    m_acceptance_peak_textures, result.m_grid_observations->m_texture_entries);
            }
            if (m_worldgen_report and surface_presented) {
                const auto now = m_observation_clock->now();
                auto &sample = m_worldgen_observations[observationPhase_()];
                ++sample.m_presentations;
                if (m_last_presentation_observed) {
                    sample.m_max_presentation_gap = std::max(
                        sample.m_max_presentation_gap, now - *m_last_presentation_observed);
                }
                m_last_presentation_observed = now;
                if (not m_driver and not m_first_loading_observed) {
                    m_first_loading_observed = now;
                }
            }
            if (result.m_scene_source == EFrameSceneSource::live_ab and
                m_driver and
                m_initial_presentation and
                m_initial_graphics.consume(result, m_driver->worldGeneration())) {
                m_initial_presentation = false;
                m_world_frame_presented = true;
                m_present_full_refresh = false;
                m_grid_reset_pending = false;
            }
            if (surface_presented) {
                // Arm the loading latch once a frame was presented with the progress
                // modal up. A workshop -> game request keeps a live (paused) driver, so
                // a driverless-only predicate would leave the queued job gated forever.
                if (not m_driver or m_world_modal) {
                    m_loading_presented = true;
                }
            }

            if (surface_presented and
                picture and
                result.m_scene_source == EFrameSceneSource::live_ab and
                result.m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kSubmitted) {
                if (m_world_transition.m_phase == game::ESessionWorldPhase::awaiting_presentation) {
                    const auto step = game::advanceSessionWorldTransition(
                        m_world_transition, m_driver.get(), nullptr, m_matter_runtime, {.m_frame = &result});
                    if (not step) {
                        retainInputError_(step.error());
                    } else if (*step == game::ESessionWorldStep::finish) {
                        m_world_frame_presented = true;
                    }
                } else if (m_driver and
                           not m_initial_presentation and
                           game::hasSessionWorldPresentation(
                               result, reservationEpoch_(),
                               {m_world_view.m_id, m_candidate_generation, m_candidate_fingerprint}, m_world_published,
                               m_candidate_activated, expectedResidentPresentation_())) {
                    m_world_frame_presented = true;
                }
            }

            if (m_worldgen_report and m_world_frame_presented and not m_first_world_observed) {
                m_first_world_observed = m_observation_clock->now();
            }
            if (not m_driver) {
                if (m_capture_access and result.m_grid_ack_seed == m_capture_generation) {
                    m_capture_slab_revision = std::max(m_capture_slab_revision, result.m_grid_slab_revision);
                    if (result.m_grid_stage_applied and not result.m_dropped and not result.m_error) {
                        const auto ids = result.gridAckChunkIds();
                        const auto revisions = result.gridAckRevisions();
                        const auto count = std::min(ids.size(), revisions.size());
                        for (std::size_t row = 0u; row < count; ++row) {
                            const u32 chunk = ids[row];
                            if (chunk < sim::kChunkCount) {
                                m_capture_ack_revisions[chunk] = std::max(
                                    m_capture_ack_revisions[chunk], revisions[row]);
                            }
                        }
                        if (result.m_grid_full_refresh) {
                            m_present_full_refresh = false;
                        }
                    } else {
                        m_grid_reset_pending = m_grid_reset_pending or result.m_grid_reset_caches;
                        m_present_full_refresh = m_present_full_refresh or result.m_grid_full_refresh;
                    }
                }
                return;
            }
            const bool generations_match = result.m_grid_ack_seed == m_driver->worldGeneration();
            if (generations_match and result.m_grid_slab_revision != 0u) {
                m_driver->ackSlabRevision(result.m_grid_slab_revision);
            }

            if (result.m_grid_stage_applied and not result.m_dropped and not result.m_error) {
                // Ack + full-refresh clear ride ONLY the genuine world
                // generation: a stale result (previous world) can never
                // clear or ack current state.
                if (generations_match) {
                    m_driver->ackPresentChunks(result.gridAckChunkIds(), result.gridAckRevisions());
                    if (m_worldgen_acceptance and
                        m_acceptance_phase == AcceptancePhase::seam and
                        result.m_presented and
                        not m_driver->editPending() and
                        m_driver->digTotal() == m_acceptance_dig_before + 2u) {
                        m_acceptance_seam_presented = true;
                    }
                    if (result.m_grid_full_refresh) {
                        m_present_full_refresh = false;
                    }
                }
                return;
            }
            if (generations_match) {
                // Non-applied outcome re-arms this world's flags for the
                // retry; a stale (foreign-generation) result must never
                // resurrect flags the current world never had armed.
                if (result.m_grid_reset_caches and not result.m_grid_staging_applied) {
                    m_grid_reset_pending = true;
                }
                if (result.m_grid_full_refresh) {
                    m_present_full_refresh = true;
                }
            }
        }

        void observeGpuTimings_(const RenderFrameResult &frame) {
            const auto &batch = frame.m_gpu_timings;

            // Execution history is independent of GPU retirement: record what
            // this frame presented so the panel can show live/retained runs.
            const ui::EFramePicture picture = [&] {
                if (frame.m_dropped) {
                    return ui::EFramePicture::rejected;
                }
                if (not frame.m_scene_source) {
                    return ui::EFramePicture::absent;
                }
                return *frame.m_scene_source == EFrameSceneSource::retained_c ? ui::EFramePicture::retained
                                                                              : ui::EFramePicture::live;
            }();
            const ui::EFrameReason reason = [&] {
                if (frame.m_dropped) {
                    switch (frame.m_drop_reason) {
                        case ERenderFrameDrop::writer_sealed: return ui::EFrameReason::rejected_writer_sealed;
                        case ERenderFrameDrop::stale_boundary: return ui::EFrameReason::rejected_stale_boundary;
                        case ERenderFrameDrop::obsolete_surface: return ui::EFrameReason::rejected_obsolete_surface;
                        case ERenderFrameDrop::queue_full: return ui::EFrameReason::rejected_queue_full;
                        case ERenderFrameDrop::stage_capacity: return ui::EFrameReason::rejected_stage_capacity;
                        case ERenderFrameDrop::client_capacity: return ui::EFrameReason::rejected_client_capacity;
                        case ERenderFrameDrop::none:
                        case ERenderFrameDrop::count: return ui::EFrameReason::rejected_unknown;
                    }
                    return ui::EFrameReason::rejected_unknown;
                }
                if (not frame.m_scene_source) {
                    return ui::EFrameReason::absent_no_world;
                }
                return *frame.m_scene_source == EFrameSceneSource::retained_c ? ui::EFrameReason::retained_latched
                                                                              : ui::EFrameReason::none;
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
                collectPendingGpuStage_(identity.m_frame_id, identity.m_stage, timing.m_submission, timing);
            }
        }

        void registerPendingGpuFrame_(const RenderFrameResult &frame) noexcept {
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

        void collectPendingGpuStage_(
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

        void publishPendingGpuFrame_(const PendingGpuFrame &entry) noexcept {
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

        void appendGpuStageScopes_(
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
                    "gpu.scene.other", "Scene other", kGpuLaneId, kStageIds[index], 30u,
                    stage.m_milliseconds - covered);
            }
        }

        void recordSceneSubmission_(const FenceCompletionValue submission, const u64 frame) noexcept {
            if (submission == kFenceValueNone) {
                return;
            }

            SceneSubmissionFrame &slot =
                m_scene_submission_frames[m_scene_submission_frame_cursor++ % kSceneSubmissionFrameCapacity];
            slot = {.m_submission = submission, .m_frame = frame, .m_valid = true};
        }

        [[nodiscard]] std::optional<u64> frameForSceneSubmission_(
            const FenceCompletionValue submission) const noexcept {
            for (const SceneSubmissionFrame &slot: m_scene_submission_frames) {
                if (slot.m_valid and slot.m_submission == submission) {
                    return slot.m_frame;
                }
            }
            return std::nullopt;
        }

        [[nodiscard]] bool gpuAggregateKnown_(const u64 frame) const noexcept {
            for (const PendingGpuFrame &entry: m_pending_gpu_frames) {
                if (entry.m_active and entry.m_frame_id == frame) {
                    return true;
                }
            }
            const std::size_t known = std::min<std::size_t>(m_published_gpu_frame_cursor, kPublishedGpuFrameCapacity);
            const auto recent = std::span{m_published_gpu_frames}.first(known);
            return std::ranges::find(recent, frame) != recent.end();
        }

        void publishLightingScopes_(const RenderFrameResult::HrcTimingSample &timing) noexcept {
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
                    kStageIds[stage], kStageLabels[stage], kGpuLaneId, "gpu.scene.lighting",
                    static_cast<u32>(100u + stage), timing.m_stages[stage]);
            }
            m_performance_widget.observeProfileScopes(*frame_id, scopes.frame());
        }

        void publishRenderScopes_(const RenderFrameResult &result) noexcept {
            if (not result.m_execution_sample) {
                return;
            }
            m_last_execution = result.m_execution_sample;

            const auto milliseconds = [](const TimeSpan span) {
                return std::chrono::duration<float, std::milli>(span).count();
            };

            ProfileScopeBatch scopes;
            scopes.lane(kRenderLaneId, "Render CPU", 1u);
            scopes.scope("render.execute", "Execute", kRenderLaneId, {}, 0u, laneExecuteMs_());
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
                    cpu.m_staging, cpu.m_uploads, cpu.m_grid_prepare, cpu.m_grid_draw, cpu.m_triangle_draw,
                    cpu.m_ui_draw, cpu.m_surface};
                for (std::size_t phase = 0u; phase < phases.size(); ++phase) {
                    scopes.scope(
                        kPhaseIds[phase], kPhaseLabels[phase], kRenderLaneId, "render.execute",
                        static_cast<u32>(2u + phase), milliseconds(phases[phase]));
                }
            }
            m_performance_widget.observeProfileScopes(result.m_frame_id, scopes.frame());
        }

        void publishMainScopes_(const u64 frame, const float total, const std::span<const float> phases) noexcept {
            static constexpr std::array<std::string_view, kMainTickPhaseCount> kPhaseIds{
                "main.phase.ui", "main.phase.input", "main.phase.sim", "main.phase.panel"};

            ProfileScopeBatch scopes;
            scopes.lane(kMainLaneId, "Main Tick", 0u);
            scopes.scope("main.total", "Main Tick", kMainLaneId, {}, 0u, total);
            for (std::size_t phase = 0u; phase < phases.size(); ++phase) {
                scopes.scope(
                    kPhaseIds[phase], kMainTickPhaseNames[phase], kMainLaneId, "main.total",
                    static_cast<u32>(1u + phase), phases[phase]);
            }
            m_performance_widget.observeProfileScopes(frame, scopes.frame());
        }

        [[nodiscard]] std::error_code applyDigOrder_(const game::SessionDigOrder &order, const TimePoint now) {
            if (not m_driver or not m_driver_ready) {
                return {};
            }

            const u64 displayed_world = m_world_frame_presented and not m_world_modal ? m_driver->worldGeneration()
                                                                                      : 0u;
            const auto accepted = game::applySessionDigOrder(*m_driver, order, displayed_world);
            if (not accepted and accepted.error() == std::errc::device_or_resource_busy) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, m_session_service.deferTool(order, now));
                return {};
            }

            PPR_RETURN_ERROR_ON_FAIL(Demo, accepted);
            if (*accepted) {
                ++m_dig_issued;
            }
            return {};
        }

        // ------------------------------------------------------------------
        // simulation brushes
        // ------------------------------------------------------------------

        void queueParticleGesture_() {
            const auto cell = pickCell_(m_tool.m_cursor_client);
            if (not cell) {
                return;
            }

            const auto &settings = m_ui_state.m_tools;
            const bool spawn = m_ui_state.m_tool == colony::EColonyTool::spawn;
            u16 material_id{};
            if (spawn) {
                const auto *const prepared = m_driver->preparedWorld();
                const auto *const material = prepared ? prepared->catalog().findMaterial(settings.m_spawn_material)
                                                      : nullptr;
                if (not material or
                    material->m_representation != colony::EMaterialRepresentation::particle or
                    material->m_phase == colony::EMaterialPhase::gas) {
                    postNotice_("Choose a solid or liquid particle material to spawn", std::errc::invalid_argument);
                    return;
                }

                material_id = material->m_numeric_id;
            }

            const double cell_metres = 1.0 / m_driver->cellsPerMetre();
            colony::ParticleToolCommand command{
                (cell->m_x + 0.5) * cell_metres, (cell->m_y + 0.5) * cell_metres, settings.m_radius_m,
                settings.m_spawn_count, material_id,
                spawn ? colony::EParticleToolKind::spawn : colony::EParticleToolKind::destroy};
            postSessionDelivery_(game::SessionParticleOrder{m_tool.m_world_generation, command});
        }

        [[nodiscard]] std::error_code refreshRadialForce_() {
            m_driver->setParticleTuning(m_ui_state.m_particle_tuning);

            colony::RadialForce force{};
            const bool radial_tool = m_ui_state.m_tool == colony::EColonyTool::push or
                                     m_ui_state.m_tool == colony::EColonyTool::pull;
            if (radial_tool and
                m_tool.m_held and
                m_tool.m_owner == EToolGestureOwner::world and
                m_tool.m_world_generation == m_driver->worldGeneration() and
                m_world_frame_presented and
                not m_world_modal) {
                if (const auto cell = pickCell_(m_tool.m_cursor_client)) {
                    const auto &settings = m_ui_state.m_tools;
                    const double cell_metres = 1.0 / m_driver->cellsPerMetre();
                    force = {
                        (cell->m_x + 0.5) * cell_metres, (cell->m_y + 0.5) * cell_metres, settings.m_radius_m,
                        settings.m_acceleration_m_s2 * (m_ui_state.m_tool == colony::EColonyTool::push ? 1.0 : -1.0)};
                }
            }

            PPR_RETURN_ERROR_ON_FAIL(Demo, m_driver->setRadialForce(force));
            return {};
        }

        [[nodiscard]] std::error_code applyParticleOrder_(
            const game::SessionParticleOrder &order, const TimePoint now) {
            if (not m_driver or not m_driver_ready) {
                return {};
            }

            const u64 displayed_world = m_world_frame_presented and not m_world_modal ? m_driver->worldGeneration()
                                                                                      : 0u;
            const auto accepted = game::applySessionParticleOrder(*m_driver, order, displayed_world);
            if (not accepted and accepted.error() == std::errc::device_or_resource_busy) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, m_session_service.deferTool(order, now));
                return {};
            }

            if (not accepted) {
                postDisplayNotice_("Particle stroke rejected", accepted.error());
                return {};
            }

            if (*accepted) {
                setStatus_(
                    order.m_command.m_kind == colony::EParticleToolKind::spawn ? "Spawn stroke queued."
                                                                               : "Destroy stroke queued.");
            }

            return {};
        }

        void observeTerrainRefusal_() {
            const auto stats = m_driver->terrainBrushObservation();
            if (stats.m_refused == m_observed_terrain_refusals) {
                return;
            }

            m_observed_terrain_refusals = stats.m_refused;
            if (stats.m_last_refusal == std::errc::no_buffer_space) {
                m_ui_state.m_terrain_refusal = "Terrain stroke queue full.";
            } else if (stats.m_last_refusal == std::errc::permission_denied) {
                m_ui_state.m_terrain_refusal = "Protected terrain.";
            } else if (stats.m_last_refusal) {
                m_ui_state.m_terrain_refusal = stats.m_last_refusal.message();
            }
        }

        void applyTerrainInput_(const game::SessionTerrainInput &input) {
            if (not m_driver or not m_driver_ready) {
                return;
            }

            if (input.m_kind == game::ESessionTerrainInput::move and
                input.m_command.m_stroke == m_refused_terrain_stroke) {
                return;
            }

            const u64 displayed_world = terrainUnavailable_().empty() ? m_driver->terrainBrushObservation().m_world
                                                                      : 0u;
            const auto accepted = game::applySessionTerrainInput(*m_driver, input, displayed_world);
            if (not accepted or not *accepted) {
                m_refused_terrain_stroke = input.m_command.m_stroke;
            }

            observeTerrainRefusal_();
        }

        [[nodiscard]] std::error_code update(const TimeSpan dt) override {
            // A deferred graceful exit means one final frame must capture.
            // Arm the existing one-shot request here on main; the settlement
            // writes the file and completes the exit.
            if (m_capture_deferred.exchange(false, std::memory_order_acq_rel) and
                not m_capture_frame_complete.load(std::memory_order_acquire)) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, armCaptureFrame_());
                m_capture_exit_pending = true;
            }
            setFrameCaptureEligible(not m_screenshot);
            PPR_RETURN_ERROR_ON_FAIL(Demo, advanceAcceptanceTrace_());

            if (m_display_exercise) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, advanceDisplayExercise_(ITimerClock::steady().now()));
                m_exercise_ui.m_items.clear();
                m_exercise_frame_revisions.push_back({getFrameIndex(), m_exercise_live_revision});
                if (m_exercise_frame_revisions.size() > 512u) {
                    m_exercise_frame_revisions.erase(
                        m_exercise_frame_revisions.begin(), m_exercise_frame_revisions.begin() + 256);
                }
            }

            PPR_DEFER {
                if (m_display_exercise) {
                    colony::observeUiExerciseFrame(&m_exercise_ui);
                }
            };

            if (m_profile_capture) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, advanceProfileCapture_(ITimerClock::steady().now()));
            }

            const auto observation_begin = m_observation_clock->now();
            m_last_client_update = observation_begin;
            const auto observation_phase = observationPhase_();
            observeUpdateStart_(observation_begin, observation_phase);

            // Main-thread tick split. The wall-clock total is the update work
            // between observation start and return, distinct from frame cadence;
            // the four phase spans accumulate into it and a phase this frame
            // skips stays zero. The span lives past the recording defer so the
            // last phase is finalized before the sample is stored.
            std::array<TimeSpan, kMainTickPhaseCount> tick_phases{};
            float tick_total{};
            PPR_DEFER {
                const auto elapsed = m_observation_clock->now() - observation_begin;
                tick_total = static_cast<float>(time::seconds(elapsed) * 1000.0);
                std::array<float, kMainTickPhaseCount> phase_milliseconds{};
                for (std::size_t phase = 0u; phase < tick_phases.size(); ++phase) {
                    phase_milliseconds[phase] = static_cast<float>(time::seconds(tick_phases[phase]) * 1000.0);
                }
                m_main_ms_last = tick_total;
                publishMainScopes_(getFrameIndex(), tick_total, phase_milliseconds);
                if (m_worldgen_report) {
                    auto &sample = m_worldgen_observations[observation_phase];
                    sample.m_max_update_work = std::max(sample.m_max_update_work, elapsed);
                    m_last_update_work = elapsed;
                }
            };
            std::optional<CpuSpan> tick_phase{};
            if (m_workshop_open) {
                if (m_workshop_open) {
                    clearControlInput_();
                    PPR_RETURN_ERROR_ON_FAIL(Demo, super_t::update(dt));
                    GridStagedFrame retained{};
                    retained.m_retain_content = true;
                    submitSessionGridStage_(std::move(retained));
                    submitTriangleStage(TrianglePass::TriangleStagedFrame{});
                    if (m_workshop_finish_pending) {
                        std::ignore = drawWorldModal_();
                    } else {
                        drawWorkshop_();
                    }

                    if (m_workshop_game_phase == WorkshopGamePhase::generating) {
                        std::ignore = drawWorldModal_();
                    }

                    return {};
                }
            }
            // Phase: UI observation. Notice countdown + honest inter-frame
            // timing first, so this frame's Performance section reports the
            // dt this frame is about to run with.
            tick_phase.emplace(m_observation_clock, tick_phases[0]);
            observeFrame_(dt);
            tick_phase.reset();

            // Phase: selection/input. Validate the agent key and refresh an
            // active follow target from the live position, ahead of the
            // controller update in super so this frame already tracks.
            tick_phase.emplace(m_observation_clock, tick_phases[1]);
            if (not m_driver or m_driver->presentationBoundary()) {
                refreshSelection_();
            }

            // Input poll, camera, pass updates, and UI run in super; pass encode
            // and present run in render(), after this body, so the submits below
            // still land in the same frame's render.
            refreshControlInput_();
            PPR_RETURN_ERROR_ON_FAIL(Demo, super_t::update(dt));
            refreshControlInput_();
            PPR_RETURN_ERROR_ON_FAIL(Demo, m_input_error);
            tick_phase.reset();

            // Phase: sim/admit. Build the frame's sim staging and let the
            // driver admit the snapshot; retained or gated frames return here.
            tick_phase.emplace(m_observation_clock, tick_phases[2]);
            if (not m_driver) {
                submitSessionGridStage_({});
                submitTriangleStage(TrianglePass::TriangleStagedFrame{});
                std::ignore = drawWorldModal_();
                return {};
            }

            observeTerrainRefusal_();
            if (m_world_modal) {
                GridStagedFrame retained{};
                retained.m_retain_content = true;
                submitSessionGridStage_(std::move(retained));
                submitTriangleStage(TrianglePass::TriangleStagedFrame{});
                std::ignore = drawWorldModal_();
                return {};
            }

            if (not m_driver->presentationBoundary()) {
                GridStagedFrame frozen{};
                frozen.m_retain_content = true;
                frozen.m_ack_seed = m_driver->worldGeneration();
                frozen.m_particle_presentation = EParticlePresentation::held;
                submitSessionGridStage_(std::move(frozen));
                PPR_RETURN_ERROR_ON_FAIL(Demo, pollDisplaySession_(std::chrono::duration<float>(dt).count()));
                PPR_RETURN_ERROR_ON_FAIL(Demo, drawPanel_({}, false));
                return {};
            }

            if (m_initial_presentation) {
                auto stage = m_initial_graphics.stage(getFrameIndex(), *m_driver);
                PPR_RETURN_ERROR_ON_FAIL(Demo, stage);
                submitSessionGridStage_(std::move(*stage));
                submitTriangleStage(TrianglePass::TriangleStagedFrame{});
                PPR_RETURN_ERROR_ON_FAIL(Demo, pollDisplaySession_(std::chrono::duration<float>(dt).count()));
                std::ignore = drawWorldModal_();
                return {};
            }

            // Capture the readable initial install or latest release, with its
            // world generation as the upload acknowledgement seed.
            auto &frame_stage = beginGridStage();
            const auto seeds = m_live_seed_boundary and m_live_seed_boundary == m_driver->presentationBoundary()
                                   ? std::optional{std::span<const GridParticleBatch>{m_live_seeds}}
                                   : std::nullopt;
            // Reset intent and revision acknowledgments belong only to
            // actual terrain captures, never the retained static stage.
            const auto captured = colony::captureLiveGridStage(
                getFrameIndex(), *m_driver, m_present_full_refresh, liveTerrainMode_(), seeds,
                m_sim_presentation_scratch, frame_stage);
            std::span<const sim::ChunkPos> present_chunks;
            if (captured == std::errc::no_buffer_space) {
                deferClientFrame();
            } else if (captured) {
                m_present_full_refresh = true;
                PPR_RETURN_ERROR_ON_FAIL(Demo, captured);
            } else {
                frame_stage.m_reset_caches = std::exchange(m_grid_reset_pending, false);
                submitSessionGridStage_(std::move(frame_stage));
                present_chunks = m_sim_presentation_scratch.m_present_chunks;
            }
            tick_phase.reset();

            // Phase: overlay + panel. Hover resolves first so the preview
            // outline, status line, and Inspector all describe the cell a
            // click would act on this frame. The 3D debug submission keeps
            // bodies, paths, grid, and edit outlines; drawPanel_ draws
            // chrome plus the screen-space feedback overlay. The display poll
            // runs ahead of the draw so acknowledgements, the trial
            // countdown, and monitor telemetry land in this same frame's
            // Display window.
            tick_phase.emplace(m_observation_clock, tick_phases[3]);
            if (not m_world_modal) {
                refreshHover_();
            }
            PPR_RETURN_ERROR_ON_FAIL(Demo, pollDisplaySession_(std::chrono::duration<float>(dt).count()));
            if (not captured) {
                const auto debug_staged = submitDebugInstances_(present_chunks);
                if (debug_staged == std::errc::no_buffer_space) {
                    deferClientFrame();
                } else {
                    PPR_RETURN_ERROR_ON_FAIL(Demo, debug_staged);
                    if (m_presentation_capture and
                        not m_presentation_capture->m_frame and
                        m_driver->presentationBoundary() == m_presentation_capture->m_boundary) {
                        m_presentation_capture->m_frame = getFrameIndex();
                    }
                }
            }

            // Even a dropped packet must submit the widgets for this ImGui
            // frame so active IDs and held controls survive capacity deferral.
            std::ignore = drawWorldModal_();

            if (not m_world_modal) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, drawPanel_(present_chunks));
            }

            return {};
        }

        [[nodiscard]] GpuQuiescenceResult settleOwnedDeviceWorkBeforeTeardown_() override {
            if (m_owned_device_settled) {
                return {.m_disposition = GpuQuiescence::kIdleProven};
            }

            std::error_code first{};
            m_simulation_deadline.reset();
            m_presentation_capture.reset();
            m_session_service.stopControls();

            m_workshop_game_particles.reset();
            m_defer_close.store(false, std::memory_order_release);

            const auto wait = [&] { PPR_RETAIN_ERROR_ON_FAIL(Demo, first, collectOwnedDeviceWait_()); };

            if (m_runtime_request) {
                for (;;) {
                    auto completion = m_matter_runtime.advance(*m_runtime_request);
                    if (not completion) {
                        return {.m_disposition = GpuQuiescence::kUnknown, .m_error = completion.error()};
                    }

                    if (*completion) {
                        if (not (**completion).m_execution.m_ran) {
                            return {
                                .m_disposition = GpuQuiescence::kUnknown,
                                .m_error = std::make_error_code(std::errc::operation_canceled)};
                        }

                        m_runtime_request.reset();
                        PPR_RETAIN_ERROR_ON_FAIL(Demo, first, (**completion).m_execution.m_operation_error);
                        PPR_RETAIN_ERROR_ON_FAIL(Demo, first, (**completion).m_execution.m_transport_error);
                        break;
                    }

                    wait();
                }
            }

            const auto detach = [&](colony::ColonyDriver *const driver) -> std::error_code {
                if (not driver) {
                    return {};
                }

                for (;;) {
                    auto detached = driver->advanceTerminalDetachMatter(first);
                    PPR_RETURN_ERROR_ON_FAIL(Demo, detached);
                    if (*detached) {
                        return {};
                    }

                    wait();
                }
            };

            // Each owner remains alive on main until its exact callback has
            // acknowledged and any irreversible publication has settled.
            std::error_code detach_error{};
            PPR_RETAIN_ERROR_ON_FAIL(Demo, detach_error, detach(m_driver.get()));
            PPR_RETAIN_ERROR_ON_FAIL(Demo, detach_error, detach(m_retiring_driver.get()));
            if (m_world_job) {
                PPR_RETAIN_ERROR_ON_FAIL(Demo, detach_error, detach(m_world_job->captureDriverForTeardown()));
                PPR_RETAIN_ERROR_ON_FAIL(Demo, detach_error, detach(m_world_job->preparedDriver()));
            }

            if (detach_error) {
                return {.m_disposition = GpuQuiescence::kUnknown, .m_error = first ? first : detach_error};
            }

            auto request = m_matter_runtime.beginShutdown();
            if (not request) {
                return {.m_disposition = GpuQuiescence::kUnknown, .m_error = first ? first : request.error()};
            }

            for (;;) {
                auto completion = m_matter_runtime.advance(*request);
                if (not completion) {
                    return {.m_disposition = GpuQuiescence::kUnknown, .m_error = first ? first : completion.error()};
                }

                if (*completion) {
                    const auto &execution = (**completion).m_execution;
                    if (not execution.m_ran or execution.m_operation_error) {
                        return {
                            .m_disposition = GpuQuiescence::kUnknown,
                            .m_error = first ? first
                                       : execution.m_operation_error
                                           ? execution.m_operation_error
                                           : std::make_error_code(std::errc::operation_canceled)};
                    }

                    PPR_RETAIN_ERROR_ON_FAIL(Demo, first, execution.m_transport_error);
                    break;
                }

                wait();
            }

            if (m_world_job) {
                m_world_job->holdPreparedDeviceOwner(false);
            }

            m_owned_device_settled = true;
            return {.m_disposition = GpuQuiescence::kIdleProven, .m_error = first};
        }

        [[nodiscard]] std::error_code shutdown() override {
            std::error_code first_error{};
            // Direct and partial-initialization shutdown shares the same proof
            // boundary as normal finishRun and exception cleanup.
            const auto owned = settleOwnedDeviceWorkBeforeTeardown_();
            if (owned.m_disposition == GpuQuiescence::kUnknown) {
                failStopOnUnknownGpuTeardown_(owned.m_error);
            }

            PPR_RETAIN_ERROR_ON_FAIL(Demo, first_error, owned.m_error);

            // Retain all CPU presentation/header owners while outstanding
            // device controls and frames establish their real completion.
            if (m_world_job) {
                m_world_job->cancel();
            }
            if (m_workshop) {
                m_workshop->cancel();
            }

            const auto quiescence_error = prepareGpuTeardown_();
            if (gpuTeardownDisposition() == GpuQuiescence::kUnknown) {
                failStopOnUnknownGpuTeardown_(quiescence_error);
            }
            PPR_RETAIN_ERROR_ON_FAIL(Demo, first_error, quiescence_error);

            // The lane is now stopped/drained. Finite owned acknowledgments
            // no longer drive gameplay during terminal cleanup; base credit
            // settlement already occurred in their receiver hook. Drain the
            // session inbox so close() sees no pending deliveries.
            // Retries were already cleared by stopControls(), so this drain
            // needs no service time.
            if (auto batch = m_session_service.beginService(TimePoint{})) {
                PPR_DEFER {
                    m_session_service.endService();
                };
                batch->m_deliveries.clear();
            }

            PPR_RETAIN_ERROR_ON_FAIL(Demo, first_error, m_session_service.close());
            m_retained_deliveries.clear();
            m_delivery_cursor = 0u;
            m_world_command.reset();
            m_world_result.reset();
            // A failed update can skip the normal frame-final packet reset.
            // Release its GPU-view headers only after the proof/drain above.
            m_sim_presentation_scratch = {};
            m_live_seeds = {};
            m_live_seed_boundary.reset();

            if (m_workshop) {
                PPR_RETAIN_ERROR_ON_FAIL(Demo, first_error, m_workshop->shutdown());
            }

            // Every transferred driver is detached, and no header command can
            // still borrow the coordinator's catalog/presentation storage.
            if (m_world_job) {
                PPR_RETAIN_ERROR_ON_FAIL(Demo, first_error, m_world_job->shutdown());
                m_world_job.reset();
            }

            if (m_retiring_driver) {
                PPR_RETAIN_ERROR_ON_FAIL(Demo, first_error, m_retiring_driver->shutdown());
                m_retiring_driver.reset();
            }

            try {
                reportWorldgenObservations_();
            } catch (...) {
                // A reporting failure must not skip independent resource cleanup.
                PPR_RETAIN_ERROR_ON_FAIL(Demo, first_error, currentException_());
            }

            // Detach the tool gesture first: cancel ownership so the camera
            // mapping below never observes a half-torn suppressor, drop the
            // focus subscription, then drop the higher-priority tool mapping
            // before the colony one.
            cancelToolGesture_();
            clearAgentSelection_();
            PPR_RETAIN_ERROR_ON_FAIL(Demo, first_error, m_input_error);
            // Display teardown first among UI state: disarm the trial and
            // drop the acknowledgement watch. A submitted-but-unacked change
            // settles through the lane drain in super shutdown below.
            cancelDisplaySession_();
            m_iconified_handle.reset();
            m_focus_handle.reset();
            clearControlInput_();
            if (m_control_mapping) {
                if (not getMainPlayer()->getListener().removeInputMapping(*m_control_mapping)) {
                    PPR_RETAIN_ERROR_ON_FAIL(Demo, first_error, std::errc::not_connected);
                }
                m_control_mapping.reset();
            }
            for (auto &action: m_control_actions) {
                action.reset();
            }
            if (m_tool_mapping) {
                if (not getMainPlayer()->getListener().removeInputMapping(*m_tool_mapping) and not first_error) {
                    first_error = make_error_code(std::errc::not_connected);
                }
                m_tool_mapping.reset();
            }
            // Unregister borrowed action pointers and callbacks before releasing owners.
            if (m_colony_mapping) {
                if (not getMainPlayer()->getListener().removeInputMapping(*m_colony_mapping) and not first_error) {
                    first_error = make_error_code(std::errc::not_connected);
                }
                m_colony_mapping.reset();
            }
            for (auto &action: m_actions) {
                action.reset();
            }
            if (m_driver_ready) {
                PPR_RETAIN_ERROR_ON_FAIL(Demo, first_error, m_driver->shutdown());
                m_driver_ready = false;
            }
            m_driver.reset();

            // Release the camera view before the editor destroys the controller.
            m_pan_controller.reset();
            PPR_RETAIN_ERROR_ON_FAIL(Demo, first_error, super_t::shutdown());
            return first_error;
        }
    };
}

// ------------------------------------------------------------------
// game entry
// ------------------------------------------------------------------

int runGame(const int argc, char *argv[]) try {
    [[maybe_unused]] const pP::hal::process::Context process_context{};
    const std::span<const char *const> args{argv, pP::checked_cast<std::size_t>(argc)};

    pP::config::Diagnostics diagnostics{};
    // Resolve once without an overlay to select the command; help never reads
    // files or settings. The display exercise then reloads through an isolated
    // overlay inside its own output directory, never the user's picture file.
    auto base_invocation = pP::game::resolveGameInvocation(argc, argv, diagnostics);
    if (not base_invocation) {
        std::cerr << diagnostics.format() << '\n';
        return pP::config::kExitInvalidUsage;
    }
    if (base_invocation->m_help_requested) {
        std::println("{}", pP::game::gameHelpText());
        return 0;
    }

    const pP::game::EGameCommand command = base_invocation->m_game.m_value.m_command;
    const bool exercise_command = command == pP::game::EGameCommand::exercise_display;
    const bool profile_command = base_invocation->m_game.m_value.m_profile_capture.has_value();
    std::filesystem::path overlay_path{};
    if (profile_command) {
        // Profiling settings are explicit and isolated from user persistence:
        // the overlay lives inside the fresh artifact directory.
        overlay_path = std::filesystem::path{*base_invocation->m_game.m_value.m_profile_output} /
                       pP::game::kDisplayOverlayFileName;
    } else if (exercise_command) {
        overlay_path = std::filesystem::path{*base_invocation->m_game.m_value.m_exercise_output} /
                       pP::game::kDisplayOverlayFileName;
    } else {
        // Generated picture-settings overlay: resolved through the executable
        // folder (explicit platform boundary, no working-directory search) and
        // loaded between the base files and the environment. A missing file
        // means first launch and loads nothing; an undecodable file is invalid
        // usage like a bad base file. An unavailable program folder simply
        // skips the overlay; the Display window reports it on Save.
        if (auto overlay = pP::game::resolveDisplayOverlayPath()) {
            overlay_path = std::move(*overlay);
        } else {
            std::cerr << std::format("[display] picture-settings file unavailable: {}\n", overlay.error().message());
        }
    }
    auto invocation = pP::game::resolveGameInvocationWithOverlay(argc, argv, overlay_path, diagnostics);
    if (not invocation) {
        std::cerr << diagnostics.format() << '\n';
        return pP::config::kExitInvalidUsage;
    }

    const pP::game::GameSettings &settings = invocation->m_game.m_value;
    const pP::DisplaySettings &display = invocation->m_display.m_value;
    const pP::StartupSettings &startup = invocation->m_startup.m_value;

    // Profiling uses a fixed windowed presentation baseline: uncapped pacing,
    // no VSync and a 1280x720 logical window. These are capture settings, not
    // persisted user defaults.
    pP::DisplaySettings profile_display = display;
    if (profile_command) {
        profile_display.m_pacing = pP::EFramePacing::uncapped;
        profile_display.m_paced_vsync = false;
        profile_display.m_throttle_unfocused = false;
        profile_display.m_window_mode = pP::EDisplayWindowMode::windowed;
        profile_display.m_width = 1280u;
        profile_display.m_height = 720u;
    }
    const pP::DisplaySettings &effective_display = profile_command ? profile_display : display;

    const bool worldgen_command = settings.m_command == pP::game::EGameCommand::validate_worldgen or
                                  settings.m_command == pP::game::EGameCommand::worldgen_preview;
    if (worldgen_command and not settings.m_worldgen_gpu_output) {
        return demo::runWorldgenValidation(settings);
    }

    // Single GPU-runner boundary for startup validation: explicitly supplied
    // true/false values (CLI/file/environment) reach the RHI before any
    // command constructs GPU work; defaults leave the RHI build defaults
    // (core validation in debug, GPU-assisted under ASan) untouched.
    if (const auto *origin = invocation->m_startup.find("startup.core_validation");
        origin != nullptr and origin->m_source != pP::config::ESource::none) {
        pP::IRhiService::get()->setCoreValidation(startup.m_core_validation);
    }
    if (const auto *origin = invocation->m_startup.find("startup.gpu_validation");
        origin != nullptr and origin->m_source != pP::config::ESource::none) {
        pP::IRhiService::get()->setGpuAssistedValidation(startup.m_gpu_validation);
    }

    if (worldgen_command) {
        return demo::runWorldgenValidation(settings);
    }

    if (settings.m_command == pP::game::EGameCommand::smoke) {
        return pP::colony::runColonySmoke(pP::colony::SmokeOptions{startup.m_gpu_validation}).value();
    }
    demo::TurboLarbin app("ppr", args);
    app.noteLightingPostStartup(
        invocation->m_world_light.m_value, invocation->m_pixel.m_value, invocation->m_post.m_value);
    // The permanent exercise always runs the ordinary Lighting Lab at 1024.
    pP::game::GameSettings run_settings = settings;
    if (exercise_command or profile_command) {
        run_settings.m_worldgen_profile = "lighting_lab";
        run_settings.m_map_size = 1024u;
        run_settings.m_worldgen_seed = 42u;
    }
    if (profile_command) {
        // Explicit profiling baseline, never a new user default: default
        // overview camera, P1, manual EV0, bloom on at defaults, sky12,
        // diagnostics off, uncapped pacing and no VSync at 1280x720 logical.
        app.noteLightingPostStartup(
            pP::game::WorldLightDisplaySettings{.m_sky_hour = 12, .m_diagnostic = pP::ELightingDiagnostic::off},
            pP::game::PixelDisplaySettings{.m_pixel_scale = 1u},
            pP::game::PostDisplaySettings{
                .m_auto_exposure = false,
                .m_exposure_ev = 0.0f,
                .m_adaptation_tau = 0.7f,
                .m_ev_min = -4.0f,
                .m_ev_max = 4.0f,
                .m_bloom = true,
                .m_bloom_intensity = 0.125f,
                .m_bloom_threshold = 1.0f});
    }
    if (const auto error = app.setWorldgenSettings(run_settings, pP::ITimerClock::steady(), diagnostics)) {
        std::cerr << "[worldgen] " << error.message() << '\n' << diagnostics.format();
        return pP::config::kExitInvalidUsage;
    }
    if (settings.m_exit_after.has_value()) {
        app.setAutoExitSeconds(pP::TimeDuration{*settings.m_exit_after});
    }
    if (settings.m_repro_ticks.has_value()) {
        app.setReproTicks(*settings.m_repro_ticks);
    }
    if (settings.m_capture_frame.has_value()) {
        if (const auto error = app.setCaptureFramePath(*settings.m_capture_frame)) {
            std::cerr << "[capture] " << error.message() << '\n';
            return pP::config::kExitInvalidUsage;
        }
    }
    app.setDisplaySettings(effective_display);
    app.setDisplayOverlayPath(overlay_path);
    // Startup picture baseline for "Back to startup": the lower-precedence
    // values the reset intent exposes with their provenance. Runtime edits
    // never touch it.
    app.noteDisplayStartup(invocation->m_display);
    app.noteDisplayExerciseStartup(
        invocation->m_world_light.m_value, invocation->m_pixel.m_value, invocation->m_post.m_value);
    if (exercise_command) {
        if (const auto error = app.setDisplayExercise(*settings.m_exercise_output)) {
            std::cerr << "[display-exercise] could not start: " << error.message() << '\n';
            return 1;
        }
    }
    if (profile_command) {
        const auto tool = *settings.m_profile_capture == pP::game::EGameProfileCapture::graphics
                              ? pP::game::EProfileCaptureTool::graphics
                              : pP::game::EProfileCaptureTool::systems;
        const auto workload = settings.m_profile_workload == pP::game::EGameProfileWorkload::live
                                  ? pP::game::EProfileCaptureWorkload::live
                                  : pP::game::EProfileCaptureWorkload::frozen;
        if (const auto error = app.setProfileCapture(tool, workload, *settings.m_profile_output)) {
            std::cerr << "[profile-capture] could not start: " << error.message() << '\n';
            return 1;
        }
    }
    // Report operational failures and preserve their exit status.
    try {
        const std::error_code run_error = app.run();
        if (run_error) {
            std::cerr << std::format(
                "[fatal] app.run: {} (category={} value={})\n", run_error.message(), run_error.category().name(),
                run_error.value());
        }
        if (exercise_command) {
            return app.finishDisplayExercise(run_error);
        }
        if (profile_command) {
            return app.finishProfileCapture(run_error);
        }
        if (not run_error and not app.acceptanceComplete()) {
            std::cerr << "[worldgen-acceptance] INCOMPLETE: shutdown preceded sequence completion\n";
            return 1;
        }
        return run_error.value();
    } catch (const std::exception &error) {
        std::cerr << "[fatal-ex] " << error.what() << '\n';
        // Unexpected: anything escaping the app run that is not an ordinary
        // reported operational error enters the fail-fast endpoint so a WER
        // dump is captured instead of an unexplained exit code.
        pP::hal::fatalExit("unexpected-std-exception");
    } catch (...) {
        std::cerr << "[fatal-ex] unknown non-std exception\n";
        pP::hal::fatalExit("unexpected-unknown-exception");
    }
} catch (const std::bad_alloc &) {
    pP::hal::fatalExit("out-of-memory");
}
