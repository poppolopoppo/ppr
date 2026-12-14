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
    // offline and diagnostic capture entry points
    // ------------------------------------------------------------------

    [[nodiscard]] int runWorldgenValidation(const game::GameSettings &settings);
    [[nodiscard]] std::error_code writeLiveMatterSnapshot(
        const std::filesystem::path &path, const colony::MatterState &state);

    // ------------------------------------------------------------------
    // interactive editor
    // ------------------------------------------------------------------

    class GameApplication final : public ApplicationEditor {
        // ------------------------------------------------------------------
        // interactive world-generation observations
        // ------------------------------------------------------------------

        const ITimerClock *m_observation_clock{};
        bool m_worldgen_report{};
        bool m_worldgen_acceptance{};
        bool m_acceptance_trace{};
        bool m_acceptance_trace_initialized{};
        bool m_acceptance_trace_activated{};
        bool m_acceptance_trace_started{};
        game::WorldAcceptance m_acceptance{};
        u64 m_acceptance_initial_seed{};
        u32 m_map_size{1024u}, m_requested_map_size{1024u};
        game::GameDiagnostics m_diagnostics{};
        game::GameTelemetry m_telemetry{};

        [[nodiscard]] u32 observationPhase_() const noexcept {
            return m_world_modal ? static_cast<u32>(m_world_view.m_stage) : m_diagnostics.kLiveWorldObservation;
        }

        game::GameSession m_session{};
        colony::MatterRuntime m_matter_runtime{};
        std::optional<colony::MatterRequest> m_runtime_request{};
        Array<game::SessionDelivery> m_retained_deliveries{};
        Array<game::SessionDelivery> m_frame_acknowledgments{};
        std::size_t m_delivery_cursor{};
        game::SessionWorldTransition m_world_transition{};
        game::SessionWorldFacts m_workshop_game_facts{};
        std::optional<GridParticleGpuView> m_workshop_game_particles{};
        game::SimulationController m_simulation{};

        game::GamePresentation m_presentation{};
        game::GameActors m_actors{};

        game::SessionService m_session_service{};
        std::unique_ptr<colony::WorldJob> m_world_job{};
        std::shared_ptr<colony::WorldCheckpointSlot> m_checkpoint_slot{};
        u64 m_checkpoint_job_id{};
        std::unique_ptr<colony::WorldgenWorkshop> m_workshop{};
        colony::WorldgenPanelState m_workshop_ui{};
        game::ui::ChromeBounds m_ui_chrome{};
        std::array<colony::ColonyToolChrome, 2u> m_terrain_chrome{};
        std::shared_ptr<const colony::AuthoredGameSource> m_authored_game_source{}, m_pending_authored_game_source{};
        game::WorkshopDocuments m_documents{m_workshop_ui};
        enum class WorkshopGamePhase : u8 {
            none,
            draining_preview,
            generating
        };
        WorkshopGamePhase m_workshop_game_phase{};
        bool m_workshop_edit_terrain{};
        std::filesystem::path m_workshop_root{};
        std::unique_ptr<GridStagedFrame> m_workshop_restore{}, m_workshop_stage{}, m_workshop_queued{};
        std::shared_ptr<const colony::WorldgenPreviewResult> m_workshop_staged_preview{}, m_workshop_queued_preview{},
            m_workshop_displayed_preview{};
        std::filesystem::path m_workshop_staged_root{}, m_workshop_queued_root{}, m_workshop_displayed_root{};
        bool m_workshop_startup{}, m_workshop_pending{}, m_workshop_open{}, m_workshop_capturing{},
            m_workshop_closing{}, m_workshop_restoring{};
        bool m_workshop_pause{}, m_workshop_focused{}, m_workshop_displayed{};
        EGridDiagnosticMode m_workshop_displayed_mode{EGridDiagnosticMode::textured};
        std::optional<float2> m_workshop_game_follow{};
        float2 m_workshop_game_centre{zero_v};
        float m_workshop_game_plane_height{};
        u64 m_workshop_epoch{1ull << 63u};
        std::string m_workshop_error{};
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
        // Action slots: colony key rows first (one per shortcut in the
        // binding table below), then both tool buttons and the tool cursor. The tool
        // slots derive from the colony count, so adding a binding row
        // never collides with them.
        static constexpr std::size_t kColonyKeyActions = 15u;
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

        game::BuildPreview m_build_preview{};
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
        game::ToolFeedback m_ui_feedback{};
        Array<colony::ToolMaterialChoice> m_ui_tool_materials{}, m_ui_terrain_materials{};
        colony::ColonyHover m_hover{};
        game::GameNotices m_notices{m_ui_state, m_input_error};
        game::DisplaySession m_display_session{*this, m_ui_state, m_notices};

        // ------------------------------------------------------------------
        // permanent display exercise
        // ------------------------------------------------------------------
        std::optional<game::DisplayExercise> m_display_exercise{};
        game::TerrainExercise m_terrain_exercise{};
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
        float m_main_ms_last{0.0f};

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
        // path: this member holds the state only, and GameActors::stageActors
        // draws the chunk-boundary bands while it stands.
        bool m_show_grid{false};
        /// Confirmed regeneration waiting for the next update() head (see
        /// the regenerate case in dispatchIntent_ for why it defers).
        std::optional<EGridDiagnosticMode> m_preview_pending{};
        bool m_preview_job{};
        bool m_inspection_capture_requested{};
        std::optional<u64> m_repro_ticks{};
        u32 m_initial_speed{2u};
        bool m_repro_capture_pending{};
        EGridDiagnosticMode m_committed_preview_mode{EGridDiagnosticMode::textured};
        float m_committed_temperature_min_k{200.0f};
        float m_committed_temperature_max_k{400.0f};
        bool m_capture_access{};
        u64 m_capture_generation{};
        u64 m_capture_slab_revision{};
        std::array<u64, sim::kChunkCount> m_capture_ack_revisions{};

        [[nodiscard]] std::error_code advanceAcceptance_() {
            if (not m_worldgen_acceptance or m_acceptance.complete()) {
                return {};
            }
            const bool ready = m_session.driver() and
                               m_driver_ready and
                               m_session.driver()->captureReady() and
                               not m_world_modal and
                               m_world_published and
                               m_world_frame_presented and
                               not m_world_job->busy() and
                               not m_world_command and
                               not m_world_result;
            const auto action = m_acceptance.advance(
                *m_observation_clock, m_diagnostics.startedAt(), ready ? m_session.driver() : nullptr, m_pan_controller,
                renderDiagnostics().m_grid_observations, m_ui_state.m_pixel_scale);
            PPR_RETURN_ERROR_ON_FAIL(Demo, action);

            using Action = game::WorldAcceptance::Action;
            switch (*action) {
                case Action::none: return {};
                case Action::biome: return requestPreview_(EGridDiagnosticMode::biome);
                case Action::textured: return requestPreview_(EGridDiagnosticMode::textured);
                case Action::reload_one: return requestWorld_(1u);
                case Action::reload_initial: return requestWorld_(m_acceptance_initial_seed);
                case Action::exit: requestExit(); return {};
            }
            std::unreachable();
        }

        [[nodiscard]] std::error_code requestPreview_(const EGridDiagnosticMode mode) {
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, m_session.driver() and not m_world_job->busy() and not m_world_command
                          ? std::error_code{}
                          : std::make_error_code(std::errc::device_or_resource_busy));
            clearControlInput_();
            cancelToolGesture_();
            m_pause_before_job = m_session.driver()->paused();
            m_session.driver()->setPaused(true);
            m_capture_generation = m_session.driver()->worldGeneration();
            const auto error = m_session.preview(
                *m_world_job, mode, m_ui_state.m_temperature_min_k, m_ui_state.m_temperature_max_k);
            if (error) {
                m_session.driver()->setPaused(m_pause_before_job);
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
                Demo, m_session.driver() and
                              m_session.driver()->preparedWorld() and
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
            m_pause_before_job = m_session.driver()->paused();
            m_capture_generation = m_session.driver()->worldGeneration();
            m_session.driver()->setPaused(true);

            const auto admitted = m_session.checkpoint(*m_world_job, m_checkpoint_slot);
            if (admitted) {
                m_session.driver()->setPaused(m_pause_before_job);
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
            const auto *const prepared = m_session.driver() ? m_session.driver()->preparedWorld() : nullptr;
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
                Demo, requestWorld_(m_session.driver()->seed(), std::move(recover), colony::kRenderedWorldEdge));
            return {};
        }

        // ------------------------------------------------------------------
        // game camera framing
        // ------------------------------------------------------------------

        [[nodiscard]] std::error_code configureGameCameraWorld_() {
            const float cell_metres = 1.0f / static_cast<float>(m_session.driver()->cellsPerMetre());
            return m_pan_controller->setWorldGeometry(
                static_cast<float>(m_session.driver()->grid().edge()) * cell_metres, cell_metres,
                static_cast<float>(m_session.driver()->referenceThicknessMetres()));
        }

        /// Apply the authored lab framing, subject to the live camera bounds.
        [[nodiscard]] std::error_code frameRenderedOverview_() {
            const float cell_metres = 1.0f / static_cast<float>(m_session.driver()->cellsPerMetre());

            // The diagnostic repro profile focuses the two liquid basins so a
            // capture shows the falling split streams and the resulting pool,
            // not the whole lab overview where the basin interiors are dark.
            const auto *const prepared = m_session.driver()->preparedWorld();
            if (m_repro_ticks and prepared and colony::isLightingLabProfile(prepared->descriptor().m_profile)) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, m_pan_controller->setPlaneHeight(220.0f * cell_metres));
                m_pan_controller->focusOn(float2{260.0f * cell_metres, 72.0f * cell_metres});
                m_pan_controller->resetInputState();
                m_session.driver()->setPaused(false);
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
                Demo,
                m_world_job->request(
                    colony::ColonyDriverDesc{
                        .m_seed = seed,
                        .m_agent_count = 1u,
                        .m_world_generation = m_session.driver() ? m_session.driver()->worldGeneration() + 1u : 1u,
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
            m_candidate_generation = m_session.driver() ? m_session.driver()->worldGeneration() + 1u : 1u;
            m_candidate_fingerprint = 0u;
            m_candidate_next_chunk = 0u;
            m_candidate_begun = false;
            m_candidate_cancel_needed = false;
            m_candidate_ready = false;
            m_candidate_activated = false;
            clearControlInput_();
            m_pause_before_job = m_session.driver() and m_session.driver()->paused();
            if (m_session.driver()) {
                m_session.driver()->setPaused(true);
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
                m_candidate_activated, m_world_frame_presented, m_driver_ready,
                m_session.driver() and m_session.driver()->paused()};
        }

        void restoreWorldFacts_(const game::SessionWorldFacts &facts) {
            m_world_view.m_id = facts.m_world.m_job_id;
            m_candidate_generation = facts.m_world.m_world_generation;
            m_candidate_fingerprint = facts.m_world.m_content_fingerprint;
            m_world_published = facts.m_published;
            m_candidate_activated = facts.m_activated;
            m_world_frame_presented = facts.m_presented;
            m_driver_ready = facts.m_ready;

            if (m_session.driver()) {
                m_session.driver()->bindParticlePresentation(facts.m_world);
                m_session.driver()->setPaused(facts.m_paused);
            }

            m_simulation.suspend();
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

        [[nodiscard]] bool awaitingWorkshopPicture_() const noexcept {
            return m_workshop_finish_pending and
                   m_world_transition.m_returning and
                   m_world_transition.m_phase == game::ESessionWorldPhase::awaiting_presentation;
        }

        void submitSessionGridStage_(GridStagedFrame stage) {
            const auto boundary = m_session.driver() ? m_session.driver()->presentationBoundary() : std::nullopt;
            const bool particle_held = stage.m_particle_presentation == EParticlePresentation::held;
            const bool returning = awaitingWorkshopPicture_();
            if (m_workshop_open and m_workshop_game_phase != WorkshopGamePhase::generating and not returning) {
                if (activationPending_() or m_workshop_finish_pending) {
                    stage.m_offer = NoWorldScreen{ENoWorldReason::ui_screen};
                } else if (m_workshop_displayed and
                           (not m_session.driver() or not m_session.driver()->matterAttached())) {
                    // Preview activation follows capture and detachment of
                    // the game driver. The renderer now owns this world.
                    stage.m_offer = WorldOffer::live(editorBoundary_());
                } else if (not m_workshop_displayed and boundary and m_session.driver()->matterAttached()) {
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
                not m_session.driver() or
                (m_workshop_open and (activationPending_() or not m_session.driver()->matterAttached()))) {
                super_t::submitGridStage(GridStagedFrame{.m_offer = NoWorldScreen{ENoWorldReason::loading}});
                return;
            }

            if (m_session.driver() and not boundary) {
                FrameOffer offer{NoWorldScreen{ENoWorldReason::loading}};
                if (const auto writer = m_matter_runtime.worldWriterTicket()) {
                    const auto world = m_session.driver()->matterStalled()
                                           ? WorldOffer{writer->m_source.scope(), PictureReadOnly{}}
                                           : sealedWorldOffer(*writer);

                    if (m_world_frame_presented or std::holds_alternative<ReleasedRedrawPermit>(world.m_access)) {
                        offer = world;
                    }
                }

                auto &retained = beginGridStage();
                retained.m_offer = offer;
                super_t::submitGridStage(std::move(retained));
                return;
            }

            // A held packet carries no particle lease. Keep the driver's
            // current lease out of those stages.
            if (stage.m_retain_content and not particle_held) {
                if (m_session.driver()->matterAttached()) {
                    stage.m_offer = WorldOffer::live(*boundary);
                }

                if ((m_world_published and m_candidate_activated) or m_world_view.m_id == 0u) {
                    m_session.driver()->bindParticlePresentation(
                        {m_world_view.m_id, m_candidate_generation, m_candidate_fingerprint});
                }

                if (not m_workshop_open or returning or (m_world_published and m_candidate_activated)) {
                    stage.m_gpu_particles = m_session.driver()->particleView();
                }
            }

            std::optional<u64> coverage_revision;
            const auto *const live = liveInput(stage.m_offer);
            if (not stage.m_retain_content and
                stage.m_ack_seed == m_session.driver()->worldGeneration() and
                live and
                live->m_boundary == m_session.driver()->releasedBoundary()) {
                coverage_revision = m_session.driver()->lastCoverageRevision();
            }

            super_t::submitGridStage(std::move(stage), coverage_revision);
        }

        [[nodiscard]] std::optional<GridParticlePresentationIdentity> expectedResidentPresentation_() const noexcept {
            const auto view = m_session.driver() ? m_session.driver()->particleView() : std::nullopt;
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
                    m_world_transition, m_session.driver(), m_world_job->preparedDriver(), m_matter_runtime,
                    {.m_activation_admitted = true});
                PPR_RETURN_ERROR_ON_FAIL(Demo, step);
            }

            return {};
        }

        void resumeCapturedWorld_(const bool retain_presentation) {
            m_session.restore(*m_world_job, retain_presentation);
            m_driver_ready = true;
            m_capture_access = false;
            m_resume_matter = not m_session.driver()->matterAttached();
            m_simulation.suspend();

            Array<colony::ColonyDriver::DirtyChunk> ack{};
            for (u32 chunk = 0u; chunk < sim::kChunkCount; ++chunk) {
                if (m_capture_ack_revisions[chunk] != 0u) {
                    ack.push_back(
                        {{chunk % sim::kChunksPerEdge, chunk / sim::kChunksPerEdge}, m_capture_ack_revisions[chunk]});
                }
            }

            m_session.driver()->ackPresentChunks(ack);
            m_session.driver()->ackSlabRevision(std::exchange(m_capture_slab_revision, 0u));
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
                    m_session.driver()->setPaused(m_pause_before_job);
                    m_world_modal = false;
                    if (captured.m_error) {
                        m_notices.notice("World save was not confirmed.", captured.m_error);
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
                    m_world_transition, m_session.driver(), candidate, m_matter_runtime,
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
                    m_session.publish(*m_world_job);
                    m_presentation = {};
                    m_driver_ready = true;
                    m_world_published = true;
                    m_initial_presentation = false;
                    m_simulation.suspend();
                    m_present_full_refresh = true;

                    // Ownership transfer is mandatory even when its successful
                    // operation also reports an independent transport failure.
                    PPR_RETURN_ERROR_ON_FAIL(Demo, m_world_transition.m_error);
                    PPR_RETURN_ERROR_ON_FAIL(Demo, m_session.driver()->setSpeed(m_initial_speed));
                }
            }

            if (m_candidate_activated and
                (m_preview_job or m_world_published) and
                (not m_world_published or
                    m_session.retiring() or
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

                    if (const auto *const prepared = m_session.driver()->preparedWorld();
                        prepared and m_pan_controller) {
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
                        {{"seed", m_session.driver()->seed()}, {"generation", m_session.driver()->worldGeneration()},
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
                    m_session.driver()->ackPresentChunks(acknowledged);
                    m_session.retire(*m_world_job);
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
                    if (m_session.driver()) {
                        cancelToolGesture_();
                        clearAgentSelection_();
                        m_driver_ready = false;
                        const auto detached = m_session.driver()->advanceDetachMatter();
                        PPR_RETURN_ERROR_ON_FAIL(Demo, detached);
                        if (not *detached) {
                            return {};
                        }
                        m_session.dispose(*m_world_job);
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
                        m_session.driver()->setPaused(m_pause_before_job);
                        clearControlInput_();
                        m_preview_job = false;
                    }
                } else if (not checkpoint_job and
                           m_session.driver() and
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
                        m_session.driver()->setPaused(m_pause_before_job);
                    }

                    m_world_cancel_requested = false;
                    m_preview_job = false;
                    m_world_modal = false;
                    if (view.m_error == std::errc::operation_canceled) {
                        setStatus_("World preparation cancelled; current world retained.");
                    } else if (view.m_error) {
                        m_notices.notice("World generation failed; current world retained", view.m_error);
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
                m_notices.retainError(game::GameNotices::currentException());
            }
        }

        void cancelToolGesture_() noexcept {
            endTerrainGesture_(game::ESessionTerrainInput::cancel);
            clearToolGesture_();
        }

        void clearToolGesture_() noexcept {
            if (m_session.driver()) {
                m_notices.retainError(m_session.driver()->setRadialForce({}));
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
            m_build_preview = game::BuildPreview{};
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

            if (m_session.driver() and m_session.driver()->serviceDoorPublication()) {
                return "Wait for the service-bay change.";
            }

            return {};
        }

        void captureTerrainGesture_() {
            const auto &brush = m_ui_state.m_terrain;
            const auto tool = m_ui_state.m_tool;
            colony::TerrainStrokeCommand command{
                .m_world = m_session.driver()->terrainBrushObservation().m_world,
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

                    const auto *const catalog = m_session.driver()->contentCatalog();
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
                m_terrain_exercise.notePress(cursor, point);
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
            if (not m_session.driver() or m_world_modal) {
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
                m_tool.m_world_generation = m_session.driver()->worldGeneration();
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
                m_build_preview = game::BuildPreview{};
                m_build_preview.m_active = true;
                if (not m_tool.m_footprint_anchor.has_value()) {
                    m_build_preview.m_reason = "press outside the world";
                    return;
                }
                m_build_preview.m_anchor = *m_tool.m_footprint_anchor;
                m_build_preview.m_min = *m_tool.m_footprint_anchor;
                m_build_preview.m_max = *m_tool.m_footprint_anchor;
            } catch (...) {
                m_notices.retainError(game::GameNotices::currentException());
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
                m_notices.retainError(game::GameNotices::currentException());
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
                            .m_element = m_session.driver()->boundaryMaterial()},
                        is_wall   ? colony::EColonyTool::build_wall
                        : is_lamp ? colony::EColonyTool::build_lamp
                                  : colony::EColonyTool::demolish});
            } catch (...) {
                m_notices.retainError(game::GameNotices::currentException());
            }
        }

        void applyBuildOrder_(const game::SessionBuildOrder &order, const TimePoint now) {
            if (not m_session.driver() or not m_driver_ready) {
                return;
            }

            const u64 displayed_world = m_world_frame_presented and not m_world_modal
                                            ? m_session.driver()->worldGeneration()
                                            : 0u;
            const auto placed = game::applySessionBuildOrder(*m_session.driver(), order, displayed_world);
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
                m_notices.notice(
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
                                   (m_session.driver()->paused() ? " queued (paused - Step or Resume to progress)"
                                                                 : " queued - progressing");
                m_ui_state.m_notice.m_text = m_status_scratch;
                m_ui_state.m_notice.m_error = std::error_code{};
                m_ui_state.m_notice.m_seconds_left = colony::kNoticeSeconds;
            } catch (...) {
                m_notices.retainError(game::GameNotices::currentException());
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
        [[nodiscard]] game::ScreenMap screenMap_() const noexcept {
            game::ScreenMap map{};
            const safe_ptr<const Camera> camera = getMainCamera();
            if (not m_pan_controller or not camera) {
                return map;
            }

            map.m_snapshot = camera->getSnapshot();
            map.m_viewport = m_pan_controller->getViewport();
            if (m_workshop_open) {
                map.m_world_edge = m_workshop_ui.m_world_edge;
                map.m_cells_per_metre = colony::kFineCellsPerMetre;
            } else if (m_session.driver() and m_session.driver()->presentationBoundary()) {
                map.m_world_edge = m_session.driver()->grid().edge();
                map.m_cells_per_metre = m_session.driver()->cellsPerMetre();
            } else if (m_session.driver() and m_panel_world.m_generation == m_session.driver()->worldGeneration()) {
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
            return screenMap_().pickTerrain(cursor, m_ui_chrome, m_terrain_chrome);
        }

        [[nodiscard]] float2 cellCentreWorld_(const sim::GlobalCellPos cell) const noexcept {
            const float scale = static_cast<float>(m_session.driver()->cellsPerMetre());
            return float2{(static_cast<float>(cell.m_x) + 0.5f) / scale, (static_cast<float>(cell.m_y) + 0.5f) / scale};
        }

        void clearControlInput_() noexcept {
            m_control_held.fill(false);
        }

        void refreshControlInput_() noexcept {
            const bool was_enabled = m_control_enabled;
            m_control_enabled = m_session.driver() and
                                m_session.driver()->controlledEntity().has_value() and
                                not m_session.driver()->paused() and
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
            if (not m_session.driver()->controlledEntity() or m_session.driver()->paused() or m_world_modal) {
                m_session.driver()->clearPlayerCommand();
                return {};
            }

            if (not m_control_enabled) {
                m_session.driver()->clearPlayerCommand();
                return {};
            }

            const colony::PlayerCommand command{
                static_cast<i8>(static_cast<int>(m_control_held[1u]) - static_cast<int>(m_control_held[0u])),
                static_cast<i8>(static_cast<int>(m_control_held[2u]) - static_cast<int>(m_control_held[3u]))};
            PPR_RETURN_ERROR_ON_FAIL(Demo, m_session.driver()->setPlayerCommand(command));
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

            if (m_session.driver()) {
                postSessionDelivery_(game::SessionColonyIntent{m_session.driver()->worldGeneration(), intent});
            }
        }

        void applyIntent_(const colony::ColonyIntent intent, const std::optional<TimePoint> delivered = {}) {
            if (not m_session.driver() or m_world_modal) {
                return;
            }

            if (m_display_exercise) {
                m_terrain_exercise.noteIntent(intent);
            }

            switch (intent.m_kind) {
                case colony::EColonyIntent::save_world:
                    if (const auto error = requestWorldSave_()) {
                        m_notices.notice("World save could not start.", error);
                    }
                    break;

                case colony::EColonyIntent::open_world:
                    if (const auto error = requestWorldOpen_()) {
                        m_notices.notice("Saved world could not open.", error);
                    }
                    break;

                case colony::EColonyIntent::open_workshop:
                    if (allowWorkshopEntry_()) {
                        m_workshop_pending = true;
                    }
                    break;
                case colony::EColonyIntent::pause_toggle:
                    clearControlInput_();
                    m_simulation.togglePause(*m_session.driver());
                    break;

                case colony::EColonyIntent::step:
                    if (not m_session.driver()->paused()) {
                        postNotice_("Pause to use Step", std::errc::invalid_argument);
                        break;
                    }
                    if (not m_input_error) {
                        m_input_error = m_simulation.step(*m_session.driver());
                    }
                    break;

                case colony::EColonyIntent::set_speed:
                    if (intent.m_arg < 1u or intent.m_arg > 3u) {
                        postNotice_("Speed must be 1x, 2x, or 3x", std::errc::invalid_argument);
                        break;
                    }
                    if (not m_input_error) {
                        m_input_error = m_simulation.select(*m_session.driver(), intent.m_arg, delivered);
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
                    // debug submission (GameActors::stageActors) reads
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

                case colony::EColonyIntent::display_apply: m_display_session.apply(); break;

                case colony::EColonyIntent::display_reset_overrides: m_display_session.reset(); break;

                case colony::EColonyIntent::display_save: m_display_session.save(); break;

                case colony::EColonyIntent::display_keep:
                    game::disarmDisplayConfirm(m_ui_state.m_display.m_confirm);
                    m_ui_state.m_display.m_revert_failed = false;
                    m_notices.notice("Keeping the new picture settings.", std::error_code{});
                    break;

                case colony::EColonyIntent::display_revert: m_display_session.revert(); break;

                case colony::EColonyIntent::display_use_monitor_cap: m_display_session.useMonitorCap(); break;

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
        void setStatus_(const char *const text) noexcept {
            try {
                m_ui_state.m_instruction = text;
            } catch (...) {
                m_notices.retainError(game::GameNotices::currentException());
                m_ui_state.m_instruction.clear();
            }
        }

        /// Bounded status-line notice: keeps the originating error code for
        /// the muted suffix and expires after colony::kNoticeSeconds. It
        /// never routes through the per-frame frame-message channel (that
        /// one is cleared every frame, so it cannot hold an error the
        /// player has time to read).
        void postNotice_(const char *const text, const std::errc error) noexcept {
            m_notices.notice(text, std::make_error_code(error));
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

            const auto ui = getServices().tryGet<IUIService>();
            const game::TerrainExercise::Inputs inputs{
                .m_map = screenMap_(),
                .m_driver = m_session.driver(),
                .m_viewport = getMainViewport(),
                .m_context = getMainInputContext(),
                .m_inputs = getPlatform().getInputService(),
                .m_ui_state = m_ui_state,
                .m_ui_chrome = m_ui_chrome,
                .m_terrain_chrome = m_terrain_chrome,
                .m_materials = m_ui_terrain_materials,
                .m_presented_world = m_exercise_presented_world,
                .m_cursor = m_tool.m_cursor_client,
                .m_stroke = m_tool.m_terrain ? std::optional{m_tool.m_terrain->m_stroke} : std::nullopt,
                .m_mouse_capture = ui ? std::optional{ui->hasMouseCaptureUnlessPopupClose()} : std::nullopt,
                .m_held = m_tool.m_held,
                .m_driver_ready = m_driver_ready,
                .m_world_frame_presented = m_world_frame_presented,
                .m_workshop_open = m_workshop_open,
                .m_available = terrainUnavailable_().empty()};
            if (not isExitRequested() and not m_close_requested.load(std::memory_order_acquire)) {
                m_terrain_exercise.advance(inputs);
            }

            refreshExerciseIdentity_();
            const auto observation = buildDisplayExerciseObservation_(inputs);
            auto action = m_display_exercise->advance(observation, now);
            PPR_RETURN_ERROR_ON_FAIL(Demo, action);
            if (action and action->has_value()) {
                executeDisplayExerciseAction_(**action, inputs);
            }
            return {};
        }

        [[nodiscard]] game::DisplayExerciseObservation buildDisplayExerciseObservation_(
            const game::TerrainExercise::Inputs &inputs) {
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
            m_terrain_exercise.observe(inputs, observation);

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

            observation.m_world_ready = m_session.driver() and
                                        m_driver_ready and
                                        not m_world_modal and
                                        m_world_published;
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

            observation.m_startup_display = m_display_session.baseline().m_value;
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

        void executeDisplayExerciseAction_(
            const game::DisplayExerciseAction &action, const game::TerrainExercise::Inputs &inputs) {
            m_terrain_exercise.reset(inputs);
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
                std::ignore = m_display_session.refreshMonitors();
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
                    m_terrain_exercise.startToolbar();
                    break;
                case game::EDisplayExerciseActionKind::terrain_brush_surface: m_terrain_exercise.startSurface(); break;
                case game::EDisplayExerciseActionKind::terrain_continuous_replay:
                    m_terrain_exercise.startReplay();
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
            if (m_display_session.overlayPath().empty()) {
                m_exercise_reload_error = std::make_error_code(std::errc::no_such_file_or_directory);
                return;
            }

            config::Diagnostics diagnostics{};
            const char *reload_argv[]{"ppr"};
            auto invocation = game::resolveGameInvocationWithOverlay(
                1, const_cast<char **>(reload_argv), m_display_session.overlayPath(), diagnostics);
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
            if (not m_session.driver()) {
                return {};
            }

            if (m_session.driver()->presentationBoundary()) {
                return m_session.driver()->agentSummaries();
            }

            return m_panel_world.m_generation == m_session.driver()->worldGeneration()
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
        /// (raw m_x/m_y) and same half-size as GameActors::stageActors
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
                const auto body = m_presentation.pose(row.m_key, row.m_x, row.m_y);
                const float dx = world_xy.x - body.m_x;
                const float dy = world_xy.y - body.m_y;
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
                m_notices.retainError(game::GameNotices::currentException());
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
                const auto body = m_presentation.pose(row->m_key, row->m_x, row->m_y);
                m_pan_controller->setFollowTarget(float2{body.m_x, body.m_y});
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
            const bool resident = m_session.driver()->grid().isResident(sim::chunkOf(*cell));
            u16 element = colony::kElementVacuum;
            if (const Expected<sim::Cell> read = m_session.driver()->grid().getCell(*cell); read) {
                element = read->m_element;
            }
            m_hover.m_diggable = resident and element != colony::kElementVacuum;
            if (const auto *const prepared = m_session.driver()->preparedWorld(); prepared and element != 0u) {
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
            const u64 world = m_session.driver()->worldGeneration();
            const u64 revision = m_session.driver()->agentSummaryRevision();
            if (m_panel_agent_world != world or m_panel_agent_revision != revision) {
                const auto rows = m_session.driver()->agentSummaries();
                m_panel_agents.assign(rows.begin(), rows.end());
                // At most two rings per agent and 48 circle segments.
                m_ui_feedback.provision(rows.size());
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

            const auto *const prepared = m_session.driver()->preparedWorld();
            if (prepared) {
                m_ui_presentation.m_inspected.m_features.reserve(prepared->generated().m_geometry.m_instances.size());
            }

            if (m_panel_profile != m_session.driver()->profileKey()) {
                m_panel_profile = m_session.driver()->profileKey();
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
        void advanceNotice_(const TimeSpan dt) noexcept {
            const float seconds = std::chrono::duration<float>(dt).count();
            if (colony::colonyContextPanelVisible(m_ui_state) and m_ui_state.m_notice.m_seconds_left > 0.0f) {
                m_ui_state.m_notice.m_seconds_left -= seconds;
                if (m_ui_state.m_notice.m_seconds_left < 0.0f) {
                    m_ui_state.m_notice.m_seconds_left = 0.0f;
                }
            }
        }

        void publishPanelWorld_() {
            PPR_ASSERT(m_session.driver()->presentationBoundary().has_value());
            const sim::ChunkGrid &grid = m_session.driver()->grid();
            const u64 generation = m_session.driver()->worldGeneration();
            m_panel_world = {
                .m_generation = generation,
                .m_tick = m_session.driver()->tickCount(),
                .m_sim_ms = m_session.driver()->simMs(),
                .m_paths = m_session.driver()->pathCounts(),
                .m_edge = grid.edge(),
                .m_visible = m_panel_world.m_generation == generation ? m_panel_world.m_visible : 0u,
                .m_total_chunks = safe_narrowing(grid.chunkCount()),
                .m_dirty_chunks = safe_narrowing(grid.dirtyChunkCount()),
                .m_errands = m_session.driver()->errandCount(),
                .m_dug = m_session.driver()->digTotal(),
                .m_cells_per_metre = m_session.driver()->cellsPerMetre(),
            };

            const std::optional<sim::GlobalCellPos> hovered_cell =
                m_hover.m_world ? std::optional<sim::GlobalCellPos>{m_hover.m_target} : std::nullopt;
            std::optional<sim::GlobalCellPos> inspected_cell = m_ui_state.m_pinned;
            if (not inspected_cell and not m_selected_agent and m_ui_state.m_tool == colony::EColonyTool::inspect) {
                inspected_cell = hovered_cell;
            }

            game::ui::captureColonyPresentation(m_ui_presentation, *m_session.driver(), hovered_cell, inspected_cell);
            m_ui_presentation.m_agents = m_panel_agents;
            m_ui_presentation.m_world.m_profile = m_panel_profile;
        }

        [[nodiscard]] std::error_code drawPanel_(
            const std::span<const sim::ChunkPos> edits, const bool readable = true) {
            const CameraSnapshot &camera = getMainCamera()->getSnapshot();
            if (readable) {
                publishPanelWorld_();

                const sim::ChunkGrid &grid = m_session.driver()->grid();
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
            } else if (m_panel_world.m_generation != m_session.driver()->worldGeneration()) {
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
            m_ui_presentation.m_speed = m_session.driver()->speed();
            m_ui_presentation.m_paused = m_session.driver()->paused();

            const auto &world = m_panel_world;
            const bool following = m_pan_controller and m_pan_controller->getFollowTarget().has_value();

            // Slice 5 preview read-out for the tool strip: only a rect that
            // would actually commit reports a size - a press outside the
            // world never produced one, and its stored corners are a
            // placeholder that would lie about the footprint.
            const bool preview_rect = m_build_preview.m_active and m_build_preview.m_reason[0] == '\0';
            const u32 preview_w = preview_rect ? m_build_preview.m_max.m_x - m_build_preview.m_min.m_x + 1u : 0u;
            const u32 preview_h = preview_rect ? m_build_preview.m_max.m_y - m_build_preview.m_min.m_y + 1u : 0u;

            const u64 tick_count = world.m_tick;
            const double sim_ms = world.m_sim_ms;
            const u32 requested_hz = m_session.driver()->tickHz() * m_session.driver()->speed() / 2u;
            const auto now = m_observation_clock->now();
            const auto measured = m_simulation.measuredHz();
            const bool rate_unmet = m_simulation.measured() and measured + 1.0 < requested_hz;

            const auto display_snapshot = m_display_session.snapshot();
            const auto &display = display_snapshot.m_view;
            const auto refresh = display.m_vsync and display_snapshot.m_geometry
                                     ? display_snapshot.m_geometry->m_refresh_hz.value_or(0u)
                                     : 0u;
            const float period =
                std::chrono::duration<float, std::milli>(display.m_effective.value_or(TimeSpan{})).count();
            const float budget = std::max(period, refresh ? 1000.0f / static_cast<float>(refresh) : 0.0f);
            m_telemetry.widget().setFrameBudget(budget > 0.0f ? budget : ui::PerformanceWidget::kBudgetMs);

            const auto &presentation = m_telemetry.presentation();
            const auto &frame_statistics = m_telemetry.widget().frameStatistics();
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

                const game::ScreenMap map = screenMap_();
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
                .m_exercise = m_display_exercise ? &m_terrain_exercise.uiFrame() : nullptr,
                .m_colony = &m_ui_presentation,
                .m_performance = &m_telemetry.widget(),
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
                        .m_frame_ms = presentation.m_last_ms,
                        .m_avg_frame_ms = presentation.m_average_ms,
                        .m_max_frame_ms = presentation.m_max_ms,
                        .m_budget_ms = budget,
                        .m_frames = presentation.m_frames,
                        .m_live_hz = presentation.m_live_hz,
                        .m_redraw_hz = presentation.m_redraw_hz,
                        .m_repeat_hz = presentation.m_repeat_hz,
                        .m_drop_hz = presentation.m_drop_hz,
                        .m_client_hz = presentation.m_client_hz,
                        .m_world_hz = presentation.m_world_hz,
                        .m_game_rate = measured / m_session.driver()->tickHz(),
                        .m_matches = presentation.m_matches,
                        .m_fences = presentation.m_fences,
                        .m_latency_ms = presentation.m_latency_ms,
                        .m_latency_p95_ms = presentation.m_latency_p95_ms,
                        .m_admit_ms = presentation.m_admit_ms,
                        .m_queue_ms = presentation.m_queue_ms,
                        .m_prepare_ms = presentation.m_prepare_ms,
                        .m_present_ms = presentation.m_present_ms,
                        .m_acquire_ms = presentation.m_acquire_ms,
                        .m_fence = presentation.m_fence,
                        // The latest independently delivered execution sample.
                        .m_main_ms = m_main_ms_last,
                        .m_render_ms = m_telemetry.laneExecuteMs(),
                        .m_p50_ms = frame_statistics.m_p50,
                        .m_p95_ms = frame_statistics.m_p95,
                        .m_p99_ms = frame_statistics.m_p99,
                        .m_min_ms = frame_statistics.m_minimum,
                        .m_window_max_ms = frame_statistics.m_maximum,
                        .m_over_budget = frame_statistics.m_over_budget,
                        .m_window_samples = m_telemetry.widget().sampleCount(),
                        .m_window_def = static_cast<u32>(ui::PerformanceWidget::kWindow),
                        .m_statistics_stale = not m_simulation.measured(),
                        .m_stalled = m_session.driver()->matterStalled(),
                        .m_tick_hz = measured,
                        .m_deferred_ticks = m_simulation.deferredTicks(*m_session.driver(), now),
                        .m_held_slices = m_session.driver()->heldSlices(),
                        .m_requested_hz = requested_hz,
                        .m_tick_count = tick_count,
                        .m_sim_ms = sim_ms,
                        .m_rate_limited = m_session.driver()->rateLimited() or rate_unmet,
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
            const auto map = screenMap_();
            if (map.m_valid) {
                const auto marks = m_ui_feedback.project(
                    map, m_presentation, m_ui_presentation.m_agents, m_ui_state, m_hover, m_build_preview,
                    m_selected_agent, m_hovered_agent,
                    m_pan_controller ? m_pan_controller->getLogicalMetresPerPixel() : 0.5f,
                    m_tool.m_footprint_anchor.has_value());
                if (not marks) {
                    deferClientFrame();
                } else {
                    game::ui::drawFeedback(
                        *marks, map.m_viewport.m_client_size,
                        {.m_top = frame.m_chrome_top,
                            .m_bottom = frame.m_chrome_bottom,
                            .m_right = frame.m_chrome_right,
                            .m_left = frame.m_chrome_left});
                }
            }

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
            m_diagnostics.start(clock.now());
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
            m_documents.setRoot(m_workshop_root);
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
            m_initial_speed = settings.m_game_speed;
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
            return not m_worldgen_acceptance or m_acceptance.complete();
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
            m_display_session.setBaseline(baseline);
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
            m_display_session.setOverlayPath(std::move(path));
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
            for (const config::PropertyOrigin &origin: m_display_session.baseline().m_origins) {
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
            if (not m_profile_capture or not m_session.driver() or not m_profile_capture->freezeActive()) {
                return false;
            }

            const bool pending = m_profile_capture->pauseBeforeFirstTickPending();
            if (m_session.driver()->paused()) {
                if (pending) {
                    m_profile_capture->notePauseApplied(m_session.driver()->tickCount());
                }
                return false;
            }

            // Production pause action. A world transition can restore a
            // retained unpaused fact, so the freeze is re-asserted until the
            // capture completes.
            m_session.driver()->setPaused(true);
            clearControlInput_();
            if (pending) {
                m_profile_capture->notePauseApplied(m_session.driver()->tickCount());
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
            } else if (not m_acceptance_trace_started and m_acceptance.stationary()) {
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

            observation.m_world_admitted = m_session.driver() and
                                           m_driver_ready and
                                           not m_world_modal and
                                           m_world_published;
            observation.m_simulation_paused = m_session.driver() and m_session.driver()->paused();
            observation.m_tick = m_session.driver() ? m_session.driver()->tickCount() : m_profile_last_tick;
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

        void acceptWorkshopExit_() noexcept {
            if (m_documents.exitAuthorized()) {
                m_close_requested.store(true, std::memory_order_release);
                m_workshop_closing = true;
            }
        }

        [[nodiscard]] std::error_code requestWorkshopExit_() {
            PPR_RETURN_ERROR_ON_FAIL(Demo, m_documents.requestExit(*m_workshop));
            acceptWorkshopExit_();
            return {};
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

            m_workshop_pause = m_session.driver() and m_session.driver()->paused();
            const auto final_particles = m_session.driver() ? m_session.driver()->particleView() : std::nullopt;
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, not m_session.driver() or (final_particles and final_particles->current())
                          ? std::error_code{}
                          : std::make_error_code(std::errc::state_not_recoverable));

            if (m_pan_controller) {
                m_workshop_game_centre = m_pan_controller->getCentre();
                m_workshop_game_plane_height = m_pan_controller->getPlaneHeight();
                m_workshop_game_follow = m_pan_controller->getFollowTarget();
                m_pan_controller->resetInputState();
            }
            if (m_session.driver() and not m_documents.exiting()) {
                m_session.driver()->setPaused(true);
                const auto error = m_session.preview(
                    *m_world_job, m_committed_preview_mode, m_committed_temperature_min_k,
                    m_committed_temperature_max_k);
                if (error) {
                    m_session.driver()->setPaused(m_workshop_pause);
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
                    m_documents.beginLoad(*m_workshop, requested_root);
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
            if (m_session.driver() and not m_world_transition.m_returning) {
                m_world_transition = {};
                m_world_transition.m_previous = m_workshop_game_facts;
                m_world_transition.m_reservation_epoch = reservationEpoch_();
                m_world_transition.m_returning = true;
                m_world_transition.m_phase = game::ESessionWorldPhase::resuming;
                if (not m_workshop_restoring) {
                    restoreWorldFacts_(m_workshop_game_facts);
                }

                m_session.driver()->setPaused(true);
                m_world_frame_presented = false;
            }

            if (m_session.driver() and m_world_transition.m_phase != game::ESessionWorldPhase::complete) {
                const auto step = game::advanceSessionWorldTransition(
                    m_world_transition, m_session.driver(), nullptr, m_matter_runtime,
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
            if (m_session.driver()) {
                if (not m_session.driver()->matterAttached() and m_session.driver()->matterState() != nullptr) {
                    m_resume_matter = true;
                }

                m_session.driver()->setPaused(m_workshop_pause);
                m_simulation.suspend();
                clearControlInput_();
                if (edit_terrain and m_world_transition.m_phase == game::ESessionWorldPhase::complete) {
                    // The next client update can already overlap a resident
                    // tick. Arm the exercise recorder while the writer is idle.
                    if (m_display_exercise) {
                        PPR_RETURN_ERROR_ON_FAIL(Demo, m_session.driver()->setTerrainBrushHistoryEnabled(true));
                    }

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
            const bool loaded_source_selected = not m_documents.loadedRoot().empty() and
                                                typed_root.lexically_normal().string() == m_documents.loadedRoot();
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

            if (m_workshop_closing or m_documents.pending() or m_workshop_game_phase != WorkshopGamePhase::none) {
                return "Wait for the current transition.";
            }

            if (m_workshop->busy() or m_workshop_stage or m_documents.loading()) {
                return "Wait for validation and current work.";
            }

            if (m_session.driver()) {
                return {};
            }

            const auto *const session = m_workshop->session();
            if (not session) {
                return "Load a pack first.";
            }

            if (std::filesystem::path{m_workshop_ui.m_root.data()}.lexically_normal().string() !=
                m_documents.loadedRoot()) {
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
                if (m_session.driver() and m_world_published) {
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
                PPR_RETURN_ERROR_ON_FAIL(Demo, requestWorkshopExit_());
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
            const bool awaiting_exit = m_documents.exiting();
            if (const auto error = m_documents.settle(*m_workshop)) {
                m_workshop_error = error.message();
            } else if (awaiting_exit) {
                acceptWorkshopExit_();
            }

            if (m_workshop_capturing) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, m_world_job->update(true));
                if (m_world_job->view().m_state == colony::EWorldJobState::prepared) {
                    if (not m_world_job->view().m_error) {
                        m_workshop_restore = std::make_unique<GridStagedFrame>(std::move(m_world_job->presentation()));
                    } else {
                        m_workshop_error = m_world_job->view().m_error.message();
                    }
                    m_session.restore(*m_world_job, false);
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
                not m_documents.matches(
                    *m_workshop, *m_workshop_staged_preview, m_workshop_staged_root,
                    m_workshop_stage->m_diagnostic_mode) and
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
                m_candidate_generation = m_workshop_restoring and m_session.driver()
                                             ? m_session.driver()->worldGeneration()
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
                case colony::EWorkshopIntent::open: error = m_documents.open(*m_workshop); break;
                case colony::EWorkshopIntent::preview:
                    error = m_workshop->requestPreview(m_documents.previewSpec(), m_workshop_ui.m_mode);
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
                case colony::EWorkshopIntent::reload: error = m_documents.reload(*m_workshop); break;
                case colony::EWorkshopIntent::revert:
                case colony::EWorkshopIntent::undo:
                case colony::EWorkshopIntent::redo:
                case colony::EWorkshopIntent::edit_biome:
                case colony::EWorkshopIntent::edit_definition:
                case colony::EWorkshopIntent::clear_property:
                case colony::EWorkshopIntent::clone_definition:
                case colony::EWorkshopIntent::delete_definition:
                    error = m_documents.edit(*m_workshop, intent, diagnostics);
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
                    if (m_session.driver() or m_workshop_capturing) {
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
                        m_terrain_exercise.noteWorkshopEdit();
                    }

                    if (const auto reason = workshopTerrainUnavailable_(); not reason.empty()) {
                        m_workshop_error = reason;
                        return;
                    }

                    if (m_session.driver()) {
                        m_workshop->configureLivePreview(false, {}, m_workshop_ui.m_mode);
                        m_workshop_closing = true;
                    } else {
                        error = edit_rejected ? std::make_error_code(std::errc::operation_not_permitted)
                                              : requestWorkshopGame_(diagnostics);
                    }

                    m_workshop_edit_terrain = not error;
                    break;
                case colony::EWorkshopIntent::close: error = requestWorkshopExit_(); break;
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
                    not m_documents.pending(),
                m_documents.previewSpec(), m_workshop_ui.m_mode);
        }

        void applyUnsavedAction_(const game::ui::EUnsavedAction action) {
            const bool cancel_exit = m_documents.exiting() and action == game::ui::EUnsavedAction::cancel;
            if (const auto error = m_documents.resolve(*m_workshop, action)) {
                m_workshop_error = error.message();
            }

            if (action == game::ui::EUnsavedAction::cancel) {
                if (cancel_exit and m_session.driver() and not m_workshop_restore and not m_workshop_displayed) {
                    m_workshop_closing = true;
                }
                m_close_requested.store(false, std::memory_order_release);
            } else {
                acceptWorkshopExit_();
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
                    .m_loaded_root = m_documents.loadedRoot(),
                    .m_terrain_unavailable = workshopTerrainUnavailable_(),
                    .m_property_diagnostics = property_diagnostics,
                    .m_diagnostics_revision = session ? session->revision() : 0u,
                    .m_index = session ? &session->sourceIndex() : nullptr,
                    .m_exercise = m_display_exercise ? &m_terrain_exercise.uiFrame() : nullptr,
                    .m_dirty = session and session->dirty(),
                    .m_busy = m_workshop->busy(),
                    .m_can_undo = session and session->canUndo(),
                    .m_can_redo = session and session->canRedo(),
                    .m_publishing = m_workshop_stage != nullptr,
                    .m_closing = m_workshop_closing or
                                 m_documents.pending() or
                                 m_workshop_game_phase != WorkshopGamePhase::none,
                    .m_preview_current = m_workshop_displayed_preview and
                                         m_documents.matches(
                                             *m_workshop, *m_workshop_displayed_preview, m_workshop_displayed_root,
                                             m_workshop_displayed_mode),
                    .m_can_export = m_workshop_displayed_preview and
                                    m_workshop_displayed_preview.get() == m_workshop->preview(),
                    .m_draft_invalid = m_workshop->draftInvalid(),
                    .m_has_game = m_session.driver() != nullptr or m_workshop_capturing,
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
                .m_open = m_documents.pending(),
                .m_busy = m_workshop->busy(),
                .m_saving = m_documents.saving()};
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
                    m_diagnostics.endRender(m_observation_clock->now() - begin);
                }
            };
            // Live post and pixelization controls ride every rendered frame:
            // the game-owned session values are pushed before the render work
            // reads them, with no display transaction and no wait.
            game::applyPostProcessSettings(m_ui_state.m_post_process, m_ui_state.m_post);
            setPostProcessSettings(m_ui_state.m_post_process, m_acceptance.pixelScale(m_ui_state.m_pixel_scale));
            setMsaaUpsampling(m_ui_state.m_msaa_upsampling);
            const float cell_size_m = m_session.driver()
                                          ? 1.0f / static_cast<float>(m_session.driver()->cellsPerMetre())
                                          : 1.0f;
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
                m_diagnostics.beginControls(begin);
            }
            PPR_DEFER {
                if (m_worldgen_report) {
                    m_diagnostics.endControls(m_observation_clock->now() - begin);
                }
            };
            // Pumped control slices observe/latch only. World/driver mutation
            // belongs to serviceSimulation, outside render admission and waits.
            PPR_RETURN_ERROR_ON_FAIL(Demo, super_t::serviceControls_());

            const auto boundary = m_session.driver() ? m_session.driver()->presentationBoundary() : std::nullopt;
            if (boundary) {
                publishPanelRows_();
            }

            if (not boundary or
                m_initial_presentation or
                ((m_world_modal or m_workshop_open) and not awaitingWorkshopPicture_())) {
                return {};
            }

            if (m_session.driver()->contentCatalog() and
                not m_session.driver()->matterAttached() and
                not m_session.driver()->particleView()) {
                if (m_live_seed_boundary != boundary) {
                    auto seeds = m_particle_presentation.capture(*m_session.driver());
                    PPR_RETURN_ERROR_ON_FAIL(Demo, seeds);
                    m_live_seeds = std::move(*seeds);
                    m_live_seed_boundary = boundary;
                }
            } else {
                m_live_seeds.clear();
                m_live_seed_boundary.reset();
            }

            colony::provisionLiveGridStage(
                *m_session.driver(), m_present_full_refresh, liveTerrainMode_(), m_live_seeds.size(),
                m_sim_presentation_scratch, gridStageForProvisioning());
            const auto agents = m_session.driver()->agentSummaries().size();
            provisionTriangleStage(
                agents * (1u + colony::kMaxPathPts) +
                2u * (m_session.driver()->grid().chunksPerEdge() + 1u) +
                8u * sim::kChunkCount);
            return {};
        }

        [[nodiscard]] std::optional<TimePoint> nextSimulationDeadline() const noexcept override {
            if (not m_simulation.scheduled() or m_session_service.active()) {
                return std::nullopt;
            }

            if (m_session_service.acknowledgmentsPending()) {
                return TimePoint{};
            }

            if (m_matter_runtime.requestPending()) {
                return m_matter_runtime.serviceReady() ? std::optional{TimePoint{}} : std::nullopt;
            }

            const bool exclusive = m_session.driver() and m_session.driver()->matterServicePending();
            const bool retained_ready = m_delivery_cursor < m_retained_deliveries.size() and
                                        (not m_session.driver() or (not m_session.driver()->growthTailHeld() and
                                                                       m_session.driver()->captureReady()));
            return not exclusive and (m_session_service.pending() or retained_ready) ? std::optional{TimePoint{}}
                                                                                     : m_simulation.scheduled();
        }

        // ------------------------------------------------------------------
        // Stage the latest joint release before the next tick can seal it
        // ------------------------------------------------------------------

        [[nodiscard]] std::error_code publishScene_(const WorldBoundary boundary, const TimePoint now) {
            auto &driver = *m_session.driver();
            if (not m_world_frame_presented or
                m_initial_presentation or
                m_world_modal or
                m_workshop_open or
                driver.paused() or
                not driver.matterAttached() or
                not driver.particleView() or
                m_grid_reset_pending or
                m_inspection_capture_requested or
                m_repro_capture_pending or
                (m_repro_ticks and driver.tickCount() >= *m_repro_ticks) or
                not game::canSelectSessionWorldView(m_world_transition) or
                displayController().admissionSuspended()) {
                return {};
            }

            auto &actors = m_presentation.beginActors();
            auto &grid = beginGridStage();
            colony::provisionLiveGridStage(
                driver, m_present_full_refresh, liveTerrainMode_(), 0u, m_sim_presentation_scratch, grid);
            const auto captured = colony::captureLiveGridStage(
                getFrameIndex(), driver, m_present_full_refresh, liveTerrainMode_(), std::nullopt,
                m_sim_presentation_scratch, grid);
            if (captured == std::errc::no_buffer_space) {
                return {}; // Keep the accepted picture and all unacknowledged edits.
            }
            PPR_RETURN_ERROR_ON_FAIL(Demo, captured);
            if (not grid.m_gpu_particles) {
                return {};
            }

            const auto delay = TimeSpan{std::chrono::seconds{1}} / (driver.tickHz() * driver.speed());
            m_presentation.sample(
                boundary, driver.tickCount(), driver.lastCoverageRevision(), now, delay, driver.agentSummaries());
            m_presentation.apply(*grid.m_gpu_particles);

            actors.m_instances.reserve(
                driver.agentSummaries().size() * (1u + colony::kMaxPathPts) +
                2u * (driver.grid().chunksPerEdge() + 1u) +
                8u * sim::kChunkCount);
            const auto staged = m_actors.stageActors(
                actors, driver, m_presentation, m_sim_presentation_scratch.m_present_chunks,
                m_pan_controller ? m_pan_controller->getLogicalMetresPerPixel() : 0.5f, m_show_grid, m_show_highlight);
            if (staged == std::errc::no_buffer_space) {
                return {};
            }
            PPR_RETURN_ERROR_ON_FAIL(Demo, staged);

            m_presentation.publish(boundary);
            super_t::submitGridStage(std::move(grid), driver.lastCoverageRevision());
            return {};
        }

        [[nodiscard]] std::error_code updateDriver_(const TimeSpan elapsed, const TimePoint now) {
            const auto before = m_session.driver()->presentationBoundary();
            const auto prior_tick = m_session.driver()->tickCount();
            PPR_RETURN_ERROR_ON_FAIL(Demo, m_session.driver()->update(elapsed));
            const bool committed = m_session.driver()->tickCount() != prior_tick;
            if (const auto boundary = m_session.driver()->releasedBoundary(); committed and boundary) {
                m_telemetry.noteCommit(*boundary, m_observation_clock->now());
            }

            if (auto *const trace = frameTrace(); trace and committed) {
                trace->main(
                    {.m_event = "simulation",
                        .m_phase = "commit",
                        .m_reason = "joint",
                        .m_frame = getFrameIndex(),
                        .m_generation = m_session.driver()->worldGeneration(),
                        .m_revision = m_session.driver()->tickCount(),
                        .m_boundary = m_session.driver()->releasedBoundary().value_or(WorldBoundary{})});
            }

            if (m_display_exercise) {
                m_terrain_exercise.noteDriverUpdate();
            }

            if (const auto released = m_session.driver()->releasedBoundary(); released and released != before) {
                publishPanelRows_();
                PPR_RETURN_ERROR_ON_FAIL(Demo, publishScene_(*released, now));
                if (m_world_frame_presented and not m_world_modal and not m_workshop_open) {
                    refreshHover_();
                }
                publishPanelWorld_();
            }

            if (const auto rejected = m_session.driver()->takeEditRejection()) {
                m_notices.notice("Terrain edit blocked: matter too close", rejected);
            }

            return {};
        }

        [[nodiscard]] std::error_code settleSessionFrames_(const TimePoint now, bool &edit_rejected) {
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
            return {};
        }

        void scheduleSession_(const TimePoint now) noexcept {
            const bool pending = (m_session.driver() and (m_session.driver()->matterServicePending() or
                                                             m_session.driver()->editPending())) or
                                 (m_world_job and m_world_job->busy()) or
                                 m_world_command or
                                 m_workshop_open or
                                 m_session_service.retriesPending();
            const bool playable = m_driver_ready and m_world_frame_presented and not m_world_modal;
            m_simulation.schedule(playable ? m_session.driver() : nullptr, now, pending);
        }

        [[nodiscard]] std::error_code serviceSimulation(const TimePoint now) override {
            if (m_session_service.active()) {
                return {};
            }

            bool edit_rejected = false;
            PPR_RETURN_ERROR_ON_FAIL(Demo, settleSessionFrames_(now, edit_rejected));
            if (m_session_service.takeClose()) {
                m_close_requested.store(true, std::memory_order_release);
            }

            PPR_DEFER {
                scheduleSession_(now);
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

                m_simulation.suspend();
                return {};
            }

            if (m_resume_matter and m_session.driver()) {
                auto resumed = m_session.driver()->advanceResumeMatter(m_matter_runtime);
                PPR_RETURN_ERROR_ON_FAIL(Demo, resumed);
                if (not *resumed) {
                    return {};
                }

                m_resume_matter = false;
            }

            // An owned door must reach its coordinator below: ordinary update
            // deliberately does nothing while that transaction quiesces Driver.
            if (m_session.driver() and
                (m_session.driver()->matterServicePending() or m_session.driver()->editPending())) {
                const bool completing_tick = m_session.driver()->physicsPending();
                const auto before = m_session.driver()->tickCount();
                PPR_RETURN_ERROR_ON_FAIL(Demo, updateDriver_({}, now));

                // Compare equal tick intervals within one repro run, excluding
                // world setup, the final readback and the shutdown timer.
                if (m_repro_ticks and completing_tick and not m_session.driver()->physicsPending()) {
                    const auto tick = m_session.driver()->tickCount();
                    if (tick / 500u != before / 500u or tick == *m_repro_ticks) {
                        PPR_LOG(
                            Demo, info, "Repro tick committed",
                            {{"tick", tick}, {"speed", m_session.driver()->speed()},
                                {"measured_hz", m_simulation.measuredHz()}});
                    }
                }

                // Deliveries and repro stops precede the next eligible tick.
                if (not completing_tick or
                    m_session.driver()->physicsPending() or
                    m_session.driver()->paused()) {
                    return {};
                }

                if (now < m_simulation.deadline(*m_session.driver(), now)) {
                    return {};
                }
            }

            return serviceSession_(now, edit_rejected);
        }

        [[nodiscard]] std::error_code serviceSession_(const TimePoint now, bool edit_rejected) {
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
                    m_session.driver() and
                    (m_session.driver()->growthTailHeld() or not m_session.driver()->captureReady())) {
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
                not m_documents.exitAuthorized() and
                m_workshop and
                m_workshop->session() and
                m_workshop->session()->dirty() and
                m_close_requested.exchange(false, std::memory_order_acq_rel)) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, requestWorkshopExit_());
                m_workshop_pending = true;
            }

            if (m_workshop_open) {
                configureWorkshopPreview_();
                PPR_RETURN_ERROR_ON_FAIL(Demo, advanceWorkshop_());
                m_simulation.suspend();
                return {};
            }

            if (m_world_job) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, advanceWorldJob_());
                if (m_matter_runtime.requestPending() or m_resume_matter) {
                    clearControlInput_();
                    m_simulation.suspend();
                    return {};
                }
            }

            if (m_workshop_pending and
                m_session.driver() and
                m_session.driver()->captureReady() and
                not m_world_job->busy() and
                not m_world_command) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, openWorkshop_());
                m_simulation.suspend();
                return {};
            }

            PPR_RETURN_ERROR_ON_FAIL(Demo, advanceAcceptance_());

            if (m_preview_pending and (not m_session.driver() or m_session.driver()->captureReady())) {
                const auto mode = *std::exchange(m_preview_pending, std::nullopt);
                PPR_RETURN_ERROR_ON_FAIL(Demo, requestPreview_(mode));
            }

            if (not m_session.driver() or not m_driver_ready) {
                m_simulation.suspend();
                return {};
            }

            return advancePlayableWorld_(now);
        }

        [[nodiscard]] std::error_code advancePlayableWorld_(const TimePoint now) {
            const auto *const repro_world = m_session.driver()->preparedWorld();
            if (m_repro_ticks and
                repro_world != nullptr and
                colony::isLightingLabProfile(repro_world->descriptor().m_profile) and
                not m_repro_capture_pending and
                m_session.driver()->tickCount() >= *m_repro_ticks) {
                m_repro_capture_pending = true;
                m_session.driver()->setPaused(true);
                m_inspection_capture_requested = true;
                getTimerManager().scheduleAfter(TimeDuration{8.0}, [&](const TimePoint) -> std::error_code {
                    requestExit();
                    return default_value_v;
                });
                m_simulation.suspend();
                return {};
            }

            if (m_world_modal and not m_session.driver()->physicsPending() and not m_session.driver()->editPending()) {
                // Keep the expected initial joint publication stable until
                // its actual resident presentation acknowledges the modal.
                m_simulation.suspend();
                return {};
            }

            if (m_inspection_capture_requested and
                not m_session.driver()->physicsPending() and
                not m_session.driver()->editPending()) {
                const auto captured = m_session.driver()->advanceMatterSnapshot();
                PPR_RETURN_ERROR_ON_FAIL(Demo, captured);
                if (*captured) {
                    m_inspection_capture_requested = false;
                }

                m_simulation.suspend();
                return {};
            }

            PPR_RETURN_ERROR_ON_FAIL(Demo, refreshRadialForce_());
            PPR_RETURN_ERROR_ON_FAIL(Demo, applyControlInput_());

            // Frozen profiling capture pauses through the ordinary driver
            // action at the admission boundary, before the first tick of
            // the published world and again after any transition restore.
            if (pauseProfileCaptureBeforeTick_()) {
                m_simulation.suspend();
                return {};
            }

            const auto elapsed = m_simulation.admit(*m_session.driver(), now);
            PPR_RETURN_ERROR_ON_FAIL(Demo, elapsed);

            return updateDriver_(*elapsed, now);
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
                                  if (m_session.driver() and
                                      value.m_world == m_session.driver()->worldGeneration() and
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
                m_notices.retainError(posted);
            }
        }

        void deferSessionTool_(game::SessionToolOrder order, const TimePoint now) {
            const auto deferred = m_session_service.deferTool(std::move(order), now);
            if (deferred and deferred != std::errc::operation_canceled) {
                m_notices.retainError(deferred);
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
            m_notices.notice(label, std::make_error_code(std::errc::timed_out));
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
                    m_diagnostics.noteCommand();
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
            m_ui_feedback.provision(0u);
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
            m_simulation.start();
            m_presentation = {};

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

            const PanCameraController::ViewportSource source{std23::nontype<&GameApplication::cameraViewport_>, this};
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
            PPR_RETURN_ERROR_ON_FAIL(Demo, m_actors.upload(getTrianglePass()));

            if (m_workshop_startup) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, openWorkshop_());
            }

            // Bounded runs request normal shutdown through the application timer.
            if (m_auto_exit_seconds.has_value()) {
                PPR_LOG(Demo, warning, "auto-exit timeout setup", {{"timeout_s", m_auto_exit_seconds->count()}});

                getTimerManager().scheduleAfter(m_auto_exit_seconds.value(), [&](const TimePoint) -> std::error_code {
                    const auto *const prepared = m_session.driver() ? m_session.driver()->preparedWorld() : nullptr;
                    if (prepared != nullptr and colony::isLightingLabProfile(prepared->descriptor().m_profile)) {
                        // Take one demand snapshot so the live-matter companion
                        // records the presented state rather than the last
                        // CPU mirror, then exit after the readback settles.
                        m_session.driver()->setPaused(true);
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
                if (const auto *const matter = m_session.driver()->liveMatterState(); matter != nullptr) {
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
            m_presentation.settle(result, reservationEpoch_());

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
                    m_terrain_exercise.presented(result);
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
            m_telemetry.observe(result);
            if (m_worldgen_report) {
                m_diagnostics.observeFrame(
                    observationPhase_(), result, not m_session.driver(), m_observation_clock->now());
            }

            if (m_worldgen_acceptance) {
                m_acceptance.observe(result);
            }

            if (result.m_scene_source == EFrameSceneSource::live_ab and
                m_session.driver() and
                m_initial_presentation and
                m_initial_graphics.consume(result, m_session.driver()->worldGeneration())) {
                m_initial_presentation = false;
                m_world_frame_presented = true;
                m_present_full_refresh = false;
                m_grid_reset_pending = false;
            }
            if (surface_presented) {
                // Arm the loading latch once a frame was presented with the progress
                // modal up. A workshop -> game request keeps a live (paused) driver, so
                // a driverless-only predicate would leave the queued job gated forever.
                if (not m_session.driver() or m_world_modal) {
                    m_loading_presented = true;
                }
            }

            if (surface_presented and
                picture and
                result.m_scene_source == EFrameSceneSource::live_ab and
                result.m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kSubmitted) {
                if (m_world_transition.m_phase == game::ESessionWorldPhase::awaiting_presentation) {
                    const auto step = game::advanceSessionWorldTransition(
                        m_world_transition, m_session.driver(), nullptr, m_matter_runtime, {.m_frame = &result});
                    if (not step) {
                        m_notices.retainError(step.error());
                    } else if (*step == game::ESessionWorldStep::finish) {
                        m_world_frame_presented = true;
                    }
                } else if (m_session.driver() and
                           not m_initial_presentation and
                           game::hasSessionWorldPresentation(
                               result, reservationEpoch_(),
                               {m_world_view.m_id, m_candidate_generation, m_candidate_fingerprint}, m_world_published,
                               m_candidate_activated, expectedResidentPresentation_())) {
                    m_world_frame_presented = true;
                }
            }

            if (m_worldgen_report and m_world_frame_presented) {
                m_diagnostics.observeWorld(m_observation_clock->now());
            }
            if (not m_session.driver()) {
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
            const bool generations_match = result.m_grid_ack_seed == m_session.driver()->worldGeneration();
            if (generations_match and result.m_grid_slab_revision != 0u) {
                m_session.driver()->ackSlabRevision(result.m_grid_slab_revision);
            }

            if (result.m_grid_stage_applied and not result.m_dropped and not result.m_error) {
                // Ack + full-refresh clear ride ONLY the genuine world
                // generation: a stale result (previous world) can never
                // clear or ack current state.
                if (generations_match) {
                    m_session.driver()->ackPresentChunks(result.gridAckChunkIds(), result.gridAckRevisions());
                    if (m_worldgen_acceptance and result.m_presented) {
                        m_acceptance.noteApplied(*m_session.driver());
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

        [[nodiscard]] std::error_code applyDigOrder_(const game::SessionDigOrder &order, const TimePoint now) {
            if (not m_session.driver() or not m_driver_ready) {
                return {};
            }

            const u64 displayed_world = m_world_frame_presented and not m_world_modal
                                            ? m_session.driver()->worldGeneration()
                                            : 0u;
            const auto accepted = game::applySessionDigOrder(*m_session.driver(), order, displayed_world);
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
                const auto *const prepared = m_session.driver()->preparedWorld();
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

            const double cell_metres = 1.0 / m_session.driver()->cellsPerMetre();
            colony::ParticleToolCommand command{
                (cell->m_x + 0.5) * cell_metres, (cell->m_y + 0.5) * cell_metres, settings.m_radius_m,
                settings.m_spawn_count, material_id,
                spawn ? colony::EParticleToolKind::spawn : colony::EParticleToolKind::destroy};
            postSessionDelivery_(game::SessionParticleOrder{m_tool.m_world_generation, command});
        }

        [[nodiscard]] std::error_code refreshRadialForce_() {
            m_session.driver()->setParticleTuning(m_ui_state.m_particle_tuning);

            colony::RadialForce force{};
            const bool radial_tool = m_ui_state.m_tool == colony::EColonyTool::push or
                                     m_ui_state.m_tool == colony::EColonyTool::pull;
            if (radial_tool and
                m_tool.m_held and
                m_tool.m_owner == EToolGestureOwner::world and
                m_tool.m_world_generation == m_session.driver()->worldGeneration() and
                m_world_frame_presented and
                not m_world_modal) {
                if (const auto cell = pickCell_(m_tool.m_cursor_client)) {
                    const auto &settings = m_ui_state.m_tools;
                    const double cell_metres = 1.0 / m_session.driver()->cellsPerMetre();
                    force = {
                        (cell->m_x + 0.5) * cell_metres, (cell->m_y + 0.5) * cell_metres, settings.m_radius_m,
                        settings.m_acceleration_m_s2 * (m_ui_state.m_tool == colony::EColonyTool::push ? 1.0 : -1.0)};
                }
            }

            PPR_RETURN_ERROR_ON_FAIL(Demo, m_session.driver()->setRadialForce(force));
            return {};
        }

        [[nodiscard]] std::error_code applyParticleOrder_(
            const game::SessionParticleOrder &order, const TimePoint now) {
            if (not m_session.driver() or not m_driver_ready) {
                return {};
            }

            const u64 displayed_world = m_world_frame_presented and not m_world_modal
                                            ? m_session.driver()->worldGeneration()
                                            : 0u;
            const auto accepted = game::applySessionParticleOrder(*m_session.driver(), order, displayed_world);
            if (not accepted and accepted.error() == std::errc::device_or_resource_busy) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, m_session_service.deferTool(order, now));
                return {};
            }

            if (not accepted) {
                m_notices.notice("Particle stroke rejected", accepted.error());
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
            const auto stats = m_session.driver()->terrainBrushObservation();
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
            if (not m_session.driver() or not m_driver_ready) {
                return;
            }

            if (input.m_kind == game::ESessionTerrainInput::move and
                input.m_command.m_stroke == m_refused_terrain_stroke) {
                return;
            }

            const u64 displayed_world = terrainUnavailable_().empty()
                                            ? m_session.driver()->terrainBrushObservation().m_world
                                            : 0u;
            const auto accepted = game::applySessionTerrainInput(*m_session.driver(), input, displayed_world);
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
                m_terrain_exercise.uiFrame().m_items.clear();
                m_exercise_frame_revisions.push_back({getFrameIndex(), m_exercise_live_revision});
                if (m_exercise_frame_revisions.size() > 512u) {
                    m_exercise_frame_revisions.erase(
                        m_exercise_frame_revisions.begin(), m_exercise_frame_revisions.begin() + 256);
                }
            }

            PPR_DEFER {
                if (m_display_exercise) {
                    colony::observeUiExerciseFrame(&m_terrain_exercise.uiFrame());
                }
            };

            if (m_profile_capture) {
                PPR_RETURN_ERROR_ON_FAIL(Demo, advanceProfileCapture_(ITimerClock::steady().now()));
            }

            const auto observation_begin = m_observation_clock->now();
            const auto observation_phase = observationPhase_();
            if (m_worldgen_report) {
                m_diagnostics.beginUpdate(
                    observation_begin, observation_phase, frameAdmissionObservations().m_last_interval,
                    m_telemetry.lastExecution());
            }

            // Main-thread tick split. The wall-clock total is the update work
            // between observation start and return, distinct from frame cadence;
            // the four phase spans accumulate into it and a phase this frame
            // skips stays zero. The span lives past the recording defer so the
            // last phase is finalized before the sample is stored.
            std::array<TimeSpan, game::GameTelemetry::kMainTickPhaseCount> tick_phases{};
            float tick_total{};
            PPR_DEFER {
                const auto elapsed = m_observation_clock->now() - observation_begin;
                tick_total = static_cast<float>(time::seconds(elapsed) * 1000.0);
                std::array<float, game::GameTelemetry::kMainTickPhaseCount> phase_milliseconds{};
                for (std::size_t phase = 0u; phase < tick_phases.size(); ++phase) {
                    phase_milliseconds[phase] = static_cast<float>(time::seconds(tick_phases[phase]) * 1000.0);
                }
                m_main_ms_last = tick_total;
                m_telemetry.publishMain(getFrameIndex(), tick_total, phase_milliseconds);
                if (m_worldgen_report) {
                    m_diagnostics.endUpdate(observation_phase, elapsed);
                }
            };
            std::optional<CpuSpan> tick_phase{};
            if (m_workshop_open) {
                clearControlInput_();
                PPR_RETURN_ERROR_ON_FAIL(Demo, super_t::update(dt));
                if (awaitingWorkshopPicture_()) {
                    // The last tick before detachment may never have reached
                    // the screen. Retained terrain cannot prove that boundary.
                    auto &stage = beginGridStage();
                    const auto captured = colony::captureLiveGridStage(
                        getFrameIndex(), *m_session.driver(), m_present_full_refresh, liveTerrainMode_(), std::nullopt,
                        m_sim_presentation_scratch, stage);
                    if (captured == std::errc::no_buffer_space) {
                        deferClientFrame();
                    } else {
                        PPR_RETURN_ERROR_ON_FAIL(Demo, captured);
                        submitSessionGridStage_(std::move(stage));
                    }
                } else {
                    GridStagedFrame retained{};
                    retained.m_retain_content = true;
                    submitSessionGridStage_(std::move(retained));
                }

                submitTriangleStage(TrianglePass::TriangleStagedFrame{});
                if (not m_workshop_finish_pending) {
                    drawWorkshop_();
                }
                if (m_workshop_finish_pending or m_workshop_game_phase == WorkshopGamePhase::generating) {
                    std::ignore = drawWorldModal_();
                }

                return {};
            }

            // Notices use client time. Frame statistics use successful surface returns.
            tick_phase.emplace(m_observation_clock, tick_phases[0]);
            advanceNotice_(dt);
            tick_phase.reset();

            // Phase: selection/input. Validate the agent key and refresh an
            // active follow target from the live position, ahead of the
            // controller update in super so this frame already tracks.
            tick_phase.emplace(m_observation_clock, tick_phases[1]);
            const auto *const driver = m_session.driver();
            const auto readable = driver ? driver->presentationBoundary() : std::nullopt;
            if (readable and not m_world_modal and not m_initial_presentation) {
                const bool exact = driver->paused() or
                                   driver->matterStalled() or
                                   m_grid_reset_pending or
                                   m_inspection_capture_requested or
                                   m_repro_capture_pending or
                                   (m_repro_ticks and driver->tickCount() >= *m_repro_ticks);
                const auto delay = exact ? TimeSpan{}
                                         : TimeSpan{std::chrono::seconds{1}} / (driver->tickHz() * driver->speed());
                m_presentation.sample(
                    *readable, driver->tickCount(), driver->lastCoverageRevision(), observation_begin, delay,
                    driver->agentSummaries());
            }

            if (not driver or readable or m_panel_world.m_generation == driver->worldGeneration()) {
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
            if (not m_session.driver()) {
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

            const auto boundary = m_session.driver()->presentationBoundary();
            if (not boundary) {
                const auto writer = m_matter_runtime.worldWriterTicket();
                auto &grid = gridStageForProvisioning();
                if (not writer or
                    not driver->physicsPending() or
                    driver->matterStalled() or
                    not m_presentation.take(*writer, grid, beginTriangleStage())) {
                    submitSessionGridStage_({});
                }

                PPR_RETURN_ERROR_ON_FAIL(Demo, m_display_session.poll(std::chrono::duration<float>(dt).count()));
                PPR_RETURN_ERROR_ON_FAIL(Demo, drawPanel_({}, false));
                return {};
            }

            if (m_initial_presentation) {
                auto stage = m_initial_graphics.stage(getFrameIndex(), *m_session.driver());
                PPR_RETURN_ERROR_ON_FAIL(Demo, stage);
                submitSessionGridStage_(std::move(*stage));
                submitTriangleStage(TrianglePass::TriangleStagedFrame{});
                PPR_RETURN_ERROR_ON_FAIL(Demo, m_display_session.poll(std::chrono::duration<float>(dt).count()));
                std::ignore = drawWorldModal_();
                return {};
            }

            // Capture the readable initial install or latest release, with its
            // world generation as the upload acknowledgement seed.
            m_presentation.discardPending();
            auto &frame_stage = beginGridStage();
            const auto seeds = m_live_seed_boundary and
                                       m_live_seed_boundary == m_session.driver()->presentationBoundary()
                                   ? std::optional{std::span<const GridParticleBatch>{m_live_seeds}}
                                   : std::nullopt;
            // Reset intent and revision acknowledgments belong only to
            // actual terrain captures, never the retained static stage.
            const auto captured = colony::captureLiveGridStage(
                getFrameIndex(), *m_session.driver(), m_present_full_refresh, liveTerrainMode_(), seeds,
                m_sim_presentation_scratch, frame_stage);
            std::span<const sim::ChunkPos> present_chunks;
            if (captured == std::errc::no_buffer_space) {
                deferClientFrame();
            } else if (captured) {
                m_present_full_refresh = true;
                PPR_RETURN_ERROR_ON_FAIL(Demo, captured);
            } else {
                frame_stage.m_reset_caches = std::exchange(m_grid_reset_pending, false);
                if (frame_stage.m_gpu_particles and boundary == readable) {
                    m_presentation.apply(*frame_stage.m_gpu_particles);
                }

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
            PPR_RETURN_ERROR_ON_FAIL(Demo, m_display_session.poll(std::chrono::duration<float>(dt).count()));
            if (not captured) {
                const auto debug_staged = m_actors.stageActors(
                    beginTriangleStage(), *m_session.driver(), m_presentation, present_chunks,
                    m_pan_controller ? m_pan_controller->getLogicalMetresPerPixel() : 0.5f, m_show_grid,
                    m_show_highlight);
                if (debug_staged == std::errc::no_buffer_space) {
                    deferClientFrame();
                } else {
                    PPR_RETURN_ERROR_ON_FAIL(Demo, debug_staged);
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
            m_simulation.stop();
            m_presentation = {};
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
            PPR_RETAIN_ERROR_ON_FAIL(Demo, detach_error, detach(m_session.driver()));
            PPR_RETAIN_ERROR_ON_FAIL(Demo, detach_error, detach(m_session.retiring()));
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

            PPR_RETAIN_ERROR_ON_FAIL(Demo, first_error, m_session.shutdownRetiring());

            try {
                if (m_worldgen_report) {
                    m_diagnostics.report(
                        m_worldgen_profile, m_requested_seed, frameAdmissionObservations(), renderDiagnostics());
                }
            } catch (...) {
                // A reporting failure must not skip independent resource cleanup.
                PPR_RETAIN_ERROR_ON_FAIL(Demo, first_error, game::GameNotices::currentException());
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
            m_display_session.cancel();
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
            PPR_RETAIN_ERROR_ON_FAIL(Demo, first_error, m_session.shutdownActive());
            m_driver_ready = false;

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
    demo::GameApplication app("ppr", args);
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
