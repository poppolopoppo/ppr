module;
#include "pP/Macros.h"

module game.application;
import :world_acceptance;
import :diagnostics;
import game.colony.content;
import game.colony.worldgen;
import game.colony.worldgen_preview;
import std;

namespace pP::game {
    PPR_DEFINE_LOG_CATEGORY(WorldAcceptanceLog, info, none)

    // ------------------------------------------------------------------
    // Repro source lifetime
    // ------------------------------------------------------------------

    std::error_code ReproTarget::checkSource(const colony::ColonyDriver *const driver, const TimePoint now) const {
        PPR_RETURN_ERROR_ON_FAIL(
            WorldAcceptanceLog, now < m_deadline ? std::error_code{} : std::make_error_code(std::errc::timed_out));

        const bool current = driver and
                             driver->releasedBoundary() == m_boundary and
                             driver->worldGeneration() == m_particles.m_world.m_world_generation and
                             driver->tickCount() == m_particles.m_joint_tick;
        PPR_RETURN_ERROR_ON_FAIL(
            WorldAcceptanceLog, current ? std::error_code{} : std::make_error_code(std::errc::operation_canceled));
        return {};
    }

    // ------------------------------------------------------------------
    // Joint world generation and presentation acceptance
    // ------------------------------------------------------------------

    void WorldAcceptance::observe(const RenderFrameResult &result) noexcept {
        const auto &picture = result.m_presented_reconstruction;
        if (result.m_presented and not result.m_error and not result.m_dropped and picture) {
            ++m_acceptance_presentations;
            m_acceptance_presented_pixel_scale = picture->m_grid.m_pixel_scale;
            m_acceptance_presented_picture_serial = picture->m_presentation_serial;
        }
        if (result.m_grid_observations) {
            m_acceptance_peak_atlases = std::max(
                m_acceptance_peak_atlases, result.m_grid_observations->m_retained_atlases);
            m_acceptance_peak_textures = std::max(
                m_acceptance_peak_textures, result.m_grid_observations->m_texture_entries);
        }
    }

    void WorldAcceptance::noteApplied(const colony::ColonyDriver &driver) noexcept {
        if (m_acceptance_phase == AcceptancePhase::seam and
            not driver.editPending() and
            driver.digTotal() == m_acceptance_dig_before + 2u) {
            m_acceptance_seam_presented = true;
        }
    }

    struct WorldAcceptance::Turn {
        WorldAcceptance &state;
        const ITimerClock &clock;
        colony::ColonyDriver &driver;
        PanCameraController &camera;
        const std::optional<GridPassObservations> &observations;
        u32 requested_scale;

        void beginAcceptancePhase_(AcceptancePhase phase);
        [[nodiscard]] std::error_code reportAcceptancePhase_();
        [[nodiscard]] std::error_code startAcceptanceSeam_();
        [[nodiscard]] Expected<Action> run();
    };

    Expected<WorldAcceptance::Action> WorldAcceptance::advance(
        const ITimerClock &clock, const TimePoint started, colony::ColonyDriver *const ready,
        const safe_ptr<PanCameraController> camera, const std::optional<GridPassObservations> &observations,
        const u32 requested_scale, const EGridDiagnosticMode committed_mode) {
        if (complete()) {
            return Action::none;
        }
        if (clock.now() - started >= std::chrono::seconds{600}) {
            return std::unexpected{std::make_error_code(std::errc::timed_out)};
        }
        if (not ready) {
            return Action::none;
        }
        if (not camera) {
            return std::unexpected{std::make_error_code(std::errc::not_connected)};
        }

        if ((m_acceptance_phase == AcceptancePhase::biome and committed_mode != EGridDiagnosticMode::biome) or
            (m_acceptance_phase == AcceptancePhase::textured and committed_mode != EGridDiagnosticMode::textured)) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(WorldAcceptanceLog, std::errc::state_not_recoverable);
        }

        return Turn{*this, clock, *ready, *camera, observations, requested_scale}.run();
    }

    // ------------------------------------------------------------------
    // Phase measurements, seam selection and progression
    // ------------------------------------------------------------------

    void WorldAcceptance::Turn::beginAcceptancePhase_(const AcceptancePhase phase) {
        state.m_acceptance_phase = phase;
        state.m_acceptance_phase_start = clock.now();
        state.m_acceptance_phase_presentations = state.m_acceptance_presentations;
        state.m_acceptance_baseline = observations.value_or(GridPassObservations{});
        std::println("[worldgen-acceptance] begin_phase={}", static_cast<u32>(phase));
    }

    std::error_code WorldAcceptance::Turn::reportAcceptancePhase_() {
        const auto snapshot = observations;
        PPR_RETURN_ERROR_ON_FAIL(
            WorldAcceptanceLog, snapshot ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));
        const auto &now = *snapshot;
        std::println(
            "[worldgen-acceptance] phase={} elapsed_ms={:.6f} presented_acks={} draws={} dispatches={} atlas_bytes={} atlas_writes={} deferrals={} growth_waits={} table_builds={} table_uploads={} retained_atlases={} texture_entries={} texture_slots={}",
            static_cast<u32>(state.m_acceptance_phase),
            time::seconds(clock.now() - state.m_acceptance_phase_start) * 1000.0,
            state.m_acceptance_presentations - state.m_acceptance_phase_presentations,
            now.m_draw_commands - state.m_acceptance_baseline.m_draw_commands,
            now.m_dispatch_commands - state.m_acceptance_baseline.m_dispatch_commands,
            now.m_atlas_uploaded_bytes - state.m_acceptance_baseline.m_atlas_uploaded_bytes,
            now.m_atlas_writes - state.m_acceptance_baseline.m_atlas_writes,
            now.m_atlas_deferrals - state.m_acceptance_baseline.m_atlas_deferrals,
            now.m_growth_waits - state.m_acceptance_baseline.m_growth_waits,
            now.m_table_builds - state.m_acceptance_baseline.m_table_builds,
            now.m_table_uploads - state.m_acceptance_baseline.m_table_uploads, now.m_retained_atlases,
            now.m_texture_entries, now.m_texture_slots);
        if (state.m_acceptance_phase == AcceptancePhase::stationary or
            state.m_acceptance_phase == AcceptancePhase::pan) {
            PPR_RETURN_ERROR_ON_FAIL(
                WorldAcceptanceLog, now.m_atlas_uploaded_bytes == state.m_acceptance_baseline.m_atlas_uploaded_bytes and
                                            now.m_atlas_writes == state.m_acceptance_baseline.m_atlas_writes and
                                            now.m_table_builds == state.m_acceptance_baseline.m_table_builds and
                                            now.m_table_uploads == state.m_acceptance_baseline.m_table_uploads and
                                            now.m_draw_commands > state.m_acceptance_baseline.m_draw_commands and
                                            now.m_dispatch_commands > state.m_acceptance_baseline.m_dispatch_commands
                                        ? std::error_code{}
                                        : std::make_error_code(std::errc::state_not_recoverable));
        }
        return {};
    }

    std::error_code WorldAcceptance::Turn::startAcceptanceSeam_() {
        const auto *const prepared = driver.preparedWorld();
        PPR_RETURN_ERROR_ON_FAIL(
            WorldAcceptanceLog, prepared ? std::error_code{} : std::make_error_code(std::errc::not_connected));
        const auto begin = [&](const sim::GlobalCellPos target) -> std::error_code {
            PPR_LOG(WorldAcceptanceLog, info, "acceptance seam target", {{"x", target.m_x}, {"y", target.m_y}});
            state.m_acceptance_seam = target;
            state.m_acceptance_dig_before = driver.digTotal();
            driver.setPaused(true);
            camera.focusOn(
                float2{
                    static_cast<float>(target.m_x + 1u) / static_cast<float>(driver.cellsPerMetre()),
                    static_cast<float>(target.m_y) / static_cast<float>(driver.cellsPerMetre())});
            PPR_RETURN_ERROR_ON_FAIL(WorldAcceptanceLog, driver.requestDig(target, 2u, 1u));
            beginAcceptancePhase_(AcceptancePhase::seam);
            return {};
        };

        // The lab's room barriers are permanent. Its second metal swatch crosses x=512.
        if (colony::isLightingLabWorld(prepared->catalog(), prepared->descriptor().m_profile)) {
            constexpr sim::GlobalCellPos lab_seam{511u, 276u};
            static_assert((lab_seam.m_x + 1u) % sim::kChunkEdge == 0u);
            const auto a = driver.grid().getCell(lab_seam);
            const auto b = driver.grid().getCell({lab_seam.m_x + 1u, lab_seam.m_y});
            PPR_RETURN_ERROR_ON_FAIL(WorldAcceptanceLog, a ? std::error_code{} : a.error());
            PPR_RETURN_ERROR_ON_FAIL(WorldAcceptanceLog, b ? std::error_code{} : b.error());
            const auto *const ma = prepared->catalog().findMaterial(a->m_element);
            const auto *const mb = prepared->catalog().findMaterial(b->m_element);
            PPR_RETURN_ERROR_ON_FAIL(
                WorldAcceptanceLog, ma and mb and ma->m_diggable.value_or(false) and mb->m_diggable.value_or(false)
                                        ? std::error_code{}
                                        : std::make_error_code(std::errc::state_not_recoverable));
            return begin(lab_seam);
        }

        const auto &start = prepared->generated().m_start;
        const auto start_x = static_cast<u32>(start.m_spawn_x_m * driver.cellsPerMetre());
        const auto floor_y = static_cast<u32>(start.m_floor_y_m * driver.cellsPerMetre());
        // Search a bounded neighborhood below the start for two diggable
        // cells on opposite sides of one real chunk seam. Never edit the grid directly.
        for (u32 offset = 0u; offset < 4u; ++offset) {
            const u32 seam = (start_x / sim::kChunkEdge + 1u + offset) * sim::kChunkEdge;
            if (seam >= driver.grid().edge()) {
                break;
            }
            for (u32 depth = 1u; depth <= 256u and depth < floor_y; ++depth) {
                const sim::GlobalCellPos target{seam - 1u, floor_y - depth};
                const auto a = driver.grid().getCell(target);
                const auto b = driver.grid().getCell({seam, target.m_y});
                PPR_RETURN_ERROR_ON_FAIL(WorldAcceptanceLog, a ? std::error_code{} : a.error());
                PPR_RETURN_ERROR_ON_FAIL(WorldAcceptanceLog, b ? std::error_code{} : b.error());
                const auto *const ma = prepared->catalog().findMaterial(a->m_element);
                const auto *const mb = prepared->catalog().findMaterial(b->m_element);
                if (ma and mb and ma->m_diggable.value_or(false) and mb->m_diggable.value_or(false)) {
                    return begin(target);
                }
            }
        }
        PPR_RETURN_ERROR_ON_FAIL(WorldAcceptanceLog, std::make_error_code(std::errc::state_not_recoverable));
        return {}; // The propagation macro above returns for this nonzero error.
    }

    Expected<WorldAcceptance::Action> WorldAcceptance::Turn::run() {
        const bool window_complete = clock.now() - state.m_acceptance_phase_start >= std::chrono::seconds{2} and
                                     state.m_acceptance_presentations - state.m_acceptance_phase_presentations >= 64u;

        switch (state.m_acceptance_phase) {
            case AcceptancePhase::initial: {
                // Warm every completion-selected slot before measuring a quiet camera.
                if (not state.m_acceptance_warming) {
                    state.m_acceptance_warming = true;
                    state.m_acceptance_phase_presentations = state.m_acceptance_presentations;
                    return Action::none;
                }
                if (state.m_acceptance_presentations - state.m_acceptance_phase_presentations < 96u) {
                    return Action::none;
                }

                driver.setPaused(true);
                PPR_RETURN_UNEXPECTED_ON_FAIL(
                    WorldAcceptanceLog,
                    driver.preparedWorld() ? std::error_code{} : std::make_error_code(std::errc::not_supported));
                const auto initial_resources = observations;
                PPR_RETURN_UNEXPECTED_ON_FAIL(
                    WorldAcceptanceLog,
                    initial_resources ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));
                state.m_acceptance_initial_texture_entries = initial_resources->m_texture_entries;
                state.m_acceptance_initial_texture_slots = initial_resources->m_texture_slots;
                state.m_acceptance_plane_height = camera.getPlaneHeight();
                state.m_acceptance_center = float2{
                    static_cast<float>(driver.preparedWorld()->generated().m_start.m_spawn_x_m),
                    static_cast<float>(driver.preparedWorld()->generated().m_start.m_spawn_y_m)};

                beginAcceptancePhase_(AcceptancePhase::stationary);
                break;
            }
            case AcceptancePhase::stationary:
                if (window_complete) {
                    PPR_RETURN_UNEXPECTED_ON_FAIL(WorldAcceptanceLog, reportAcceptancePhase_());
                    beginAcceptancePhase_(AcceptancePhase::pan);
                }
                break;
            case AcceptancePhase::pan: {
                const float t = static_cast<float>(time::seconds(clock.now() - state.m_acceptance_phase_start));
                camera.focusOn(
                    state.m_acceptance_center + float2{20.0f * std::sin(t * 3.0f), 10.0f * std::sin(t * 2.0f)});
                PPR_RETURN_UNEXPECTED_ON_FAIL(
                    WorldAcceptanceLog,
                    camera.setPlaneHeight(state.m_acceptance_plane_height * (1.0f + 0.25f * std::sin(t * 4.0f))));

                if (window_complete) {
                    if (not state.m_acceptance_p2_requested) {
                        // Enter the transition at P2 before the seam edit is
                        // issued, and wait for a matching presented picture.
                        state.m_acceptance_p2_requested = true;
                        state.m_transition_pixel_scale_override = true;
                        state.m_acceptance_scale_witness_serial = state.m_acceptance_presented_picture_serial;
                        return Action::none;
                    }
                    if (state.m_acceptance_presented_pixel_scale != kTransitionPixelScale or
                        state.m_acceptance_presented_picture_serial <= state.m_acceptance_scale_witness_serial) {
                        return Action::none;
                    }
                    PPR_RETURN_UNEXPECTED_ON_FAIL(WorldAcceptanceLog, reportAcceptancePhase_());
                    PPR_RETURN_UNEXPECTED_ON_FAIL(WorldAcceptanceLog, startAcceptanceSeam_());
                }
                break;
            }
            case AcceptancePhase::seam:
                if (not state.m_acceptance_seam_presented or
                    driver.editPending() or
                    driver.digTotal() == state.m_acceptance_dig_before) {
                    return Action::none;
                }
                PPR_RETURN_UNEXPECTED_ON_FAIL(
                    WorldAcceptanceLog,
                    driver.digTotal() == state.m_acceptance_dig_before + 2u and
                            driver.grid().getCell(state.m_acceptance_seam)->m_element == 0u and
                            driver.grid()
                                    .getCell({state.m_acceptance_seam.m_x + 1u, state.m_acceptance_seam.m_y})
                                    ->m_element == 0u
                        ? std::error_code{}
                        : std::make_error_code(std::errc::state_not_recoverable));
                PPR_RETURN_UNEXPECTED_ON_FAIL(WorldAcceptanceLog, reportAcceptancePhase_());
                beginAcceptancePhase_(AcceptancePhase::biome);
                return Action::biome;
            case AcceptancePhase::biome:
                PPR_RETURN_UNEXPECTED_ON_FAIL(WorldAcceptanceLog, reportAcceptancePhase_());
                beginAcceptancePhase_(AcceptancePhase::textured);
                return Action::textured;
            case AcceptancePhase::textured:
                if (not state.m_acceptance_p1_requested) {
                    // Restore the user's scale only after the textured
                    // preview has been drawn; witness a matching P1 picture
                    // before moving to the reload.
                    state.m_acceptance_p1_requested = true;
                    state.m_transition_pixel_scale_override = false;
                    state.m_acceptance_scale_witness_serial = state.m_acceptance_presented_picture_serial;
                    return Action::none;
                }
                if (not state.m_acceptance_p1_restored) {
                    if (state.m_acceptance_presented_pixel_scale != requested_scale or
                        state.m_acceptance_presented_picture_serial <= state.m_acceptance_scale_witness_serial) {
                        return Action::none;
                    }
                    state.m_acceptance_p1_restored = true;
                }
                PPR_RETURN_UNEXPECTED_ON_FAIL(WorldAcceptanceLog, reportAcceptancePhase_());
                beginAcceptancePhase_(AcceptancePhase::reload_one);
                return Action::reload_one;
            case AcceptancePhase::reload_one:
                PPR_RETURN_UNEXPECTED_ON_FAIL(WorldAcceptanceLog, reportAcceptancePhase_());
                beginAcceptancePhase_(AcceptancePhase::reload_two);
                return Action::reload_initial;
            case AcceptancePhase::reload_two:
                PPR_RETURN_UNEXPECTED_ON_FAIL(WorldAcceptanceLog, reportAcceptancePhase_());
                PPR_RETURN_UNEXPECTED_ON_FAIL(
                    WorldAcceptanceLog, driver.digTotal() == 0u and driver.controlledEntity().has_value()
                                            ? std::error_code{}
                                            : std::make_error_code(std::errc::state_not_recoverable));
                beginAcceptancePhase_(AcceptancePhase::settling);
                break;
            case AcceptancePhase::settling:
                if (window_complete) {

                    PPR_RETURN_UNEXPECTED_ON_FAIL(
                        WorldAcceptanceLog,
                        observations ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));

                    // Two seconds is the minimum observation window, not a
                    // disposal deadline. Bounded retirement must reach the
                    // original resource baseline before the overall timeout.
                    if (observations->m_retained_atlases != 1u or
                        observations->m_texture_entries != state.m_acceptance_initial_texture_entries or
                        observations->m_texture_slots != state.m_acceptance_initial_texture_slots) {
                        return Action::none;
                    }

                    PPR_RETURN_UNEXPECTED_ON_FAIL(WorldAcceptanceLog, reportAcceptancePhase_());
                    beginAcceptancePhase_(AcceptancePhase::done);
                    std::println(
                        "[worldgen-acceptance] PASS observed_peak_retained_atlases={} observed_peak_texture_entries={} native_input_latency_unmeasured=true gpu_timestamps_unavailable=true",
                        state.m_acceptance_peak_atlases, state.m_acceptance_peak_textures);
                    return Action::exit;
                }
                break;
            case AcceptancePhase::done: state.m_transition_pixel_scale_override = false; break;
        }
        return Action::none;
    }

    // ------------------------------------------------------------------
    // Acceptance, replay and display exercise evidence
    // ------------------------------------------------------------------

    std::error_code GameAutomation::beginDisplayExercise(const GameInvocation &invocation, const TimePoint now) {
        DisplayExercise exercise{};
        PPR_RETURN_ERROR_ON_FAIL(WorldAcceptanceLog, exercise.begin(*invocation.m_game.m_value.m_exercise_output, now));
        m_display_exercise.emplace(std::move(exercise));

        if (const auto executable = hal::process::currentExecutablePath(); not executable.empty()) {
            m_evidence.m_executable_path = executable.string();
            std::error_code size_error{};
            const auto bytes = std::filesystem::file_size(executable, size_error);
            m_evidence.m_executable_bytes = size_error ? 0u : static_cast<u64>(bytes);
        }
        for (const config::PropertyOrigin &origin: invocation.m_display.m_origins) {
            if (origin.m_source == config::ESource::cli) {
                m_evidence.m_cli_assignments.push_back(origin.m_name);
            }
        }
        return {};
    }

    static void observeDisplayError(DisplayExerciseObservation &observation, const colony::ColonyUiState &state) {
        if (not observation.m_action_error and state.m_notice.m_error) {
            observation.m_action_error = state.m_notice.m_error;
            observation.m_action_message = state.m_display.m_last_error.empty() ? state.m_notice.m_text
                                                                                : state.m_display.m_last_error;
        }
    }

    DisplayExerciseObservation GameAutomation::displayObservation(
        const TerrainExercise::Inputs &inputs, const bool stopping) {
        if (not stopping) {
            m_terrain_exercise.advance(inputs);
        }

        auto observation = m_evidence;
        const auto &state = inputs.m_ui_state;
        observation.m_ack_settled = not state.m_display.m_watch_ack;
        observation.m_confirm_armed = state.m_display.m_confirm.m_armed;
        observation.m_confirm_seconds_left = state.m_display.m_confirm.m_seconds_left;

        observation.m_live_world_light = state.m_world_light;
        observation.m_live_pixel = PixelDisplaySettings{state.m_pixel_scale};
        observation.m_live_post = state.m_post;

        m_terrain_exercise.observe(inputs, observation);
        observeDisplayError(observation, state);
        return observation;
    }

    Expected<std::optional<DisplayExerciseAction>> GameAutomation::advanceDisplay(
        const TerrainExercise::Inputs &inputs, const DisplayExerciseObservation &observation, const TimePoint now,
        colony::ColonyUiState &state) {
        auto action = m_display_exercise->advance(observation, now);
        if (not action or not *action) {
            return action;
        }

        m_terrain_exercise.reset(inputs);
        m_evidence.m_action_submitted = false;
        m_evidence.m_action_error = {};
        m_evidence.m_action_message.clear();
        state.m_notice = {};
        state.m_display.m_last_error.clear();

        using Action = EDisplayExerciseActionKind;
        switch ((**action).m_kind) {
            case Action::terrain_toolbar_roundtrip: m_terrain_exercise.startToolbar(); break;
            case Action::terrain_brush_surface: m_terrain_exercise.startSurface(); break;
            case Action::terrain_continuous_replay: m_terrain_exercise.startReplay(); break;
            case Action::wait_suspension: break;
            default: return action;
        }
        return std::nullopt;
    }

    void GameAutomation::recordDisplayFrame(const u64 frame) {
        m_terrain_exercise.uiFrame().m_items.clear();
        m_exercise_frames.record(frame, m_evidence.m_live_revision);
    }

    void GameAutomation::noteDisplaySubmission(const colony::ColonyUiState &state) {
        m_evidence.m_action_submitted = state.m_display.m_watch_ack;
        observeDisplayError(m_evidence, state);
    }

    void GameAutomation::reloadExerciseOverlay(const std::filesystem::path &path) {
        m_evidence.m_reload_complete = true;
        if (path.empty()) {
            m_evidence.m_reload_error = std::make_error_code(std::errc::no_such_file_or_directory);
            return;
        }

        config::Diagnostics diagnostics{};
        char program[]{"ppr"};
        char *argv[]{program};
        const auto invocation = resolveGameInvocationWithOverlay(1, argv, path, diagnostics);
        if (not invocation) {
            m_evidence.m_reload_error = std::make_error_code(std::errc::invalid_argument);
            return;
        }

        m_evidence.m_reload_error = {};
        m_evidence.m_reload_display = invocation->m_display.m_value;
        m_evidence.m_reload_world_light = invocation->m_world_light.m_value;
        m_evidence.m_reload_pixel = invocation->m_pixel.m_value;
        m_evidence.m_reload_post = invocation->m_post.m_value;
    }

    void GameAutomation::noteExerciseCapture(
        const std::string &image, const std::error_code error, const u64 sequence) {
        m_evidence.m_capture_complete = static_cast<bool>(error);
        m_evidence.m_capture_error = error;
        m_evidence.m_capture_path.clear();
        if (not error) {
            m_exercise_capture_target = m_display_exercise->output() / image;
            m_exercise_capture_sequence = sequence;
        }
    }

    void GameAutomation::settleDisplayFrame(
        const RenderFrameResult &result, const std23::function_ref<std::error_code()> rearm) {
        const auto capture = takeFrameCapture(m_exercise_capture_sequence, result);
        if (capture) {
            const auto error = *capture ? *capture
                                        : writeSurfacePng(*result.m_surface_pixels, m_exercise_capture_target);
            const auto settled = error ? error : rearm();

            // A timed-out readback can outlive a subsequent rejected request.
            if (not m_evidence.m_capture_complete) {
                m_evidence.m_capture_complete = true;
                m_evidence.m_capture_error = settled;
                if (not error) {
                    m_evidence.m_capture_path = m_exercise_capture_target.string();
                }
            } else if (settled) {
                PPR_LOG(WorldAcceptanceLog, warning, "late exercise capture failed", {{"error", settled.message()}});
            }
        }

        if (m_exercise_frames.settle(result, m_evidence)) {
            m_terrain_exercise.presented(result);
        }
    }
}
