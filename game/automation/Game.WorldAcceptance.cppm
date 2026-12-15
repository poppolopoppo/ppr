module;

export module game.application:world_acceptance;

import engine.app;
import engine.core;
import engine.math;
import engine.sim;
import game.colony.driver;
import game.colony.panel;
import :terrain_exercise;
import game.config;
import game.display_exercise;
import std;

namespace pP::game {
    // ------------------------------------------------------------------
    // Pinned Lighting Lab release
    // ------------------------------------------------------------------

    struct ReproTarget {
        WorldBoundary m_boundary{};
        GridParticlePresentationIdentity m_particles{};
        TimePoint m_deadline{};

        [[nodiscard]] std::error_code checkSource(const colony::ColonyDriver *driver, TimePoint now) const;
    };

    // ------------------------------------------------------------------
    // Joint world generation and presentation acceptance
    // ------------------------------------------------------------------

    class WorldAcceptance {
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

        struct Turn;

    public:
        enum class Action : u8 {
            none,
            biome,
            textured,
            reload_one,
            reload_initial,
            exit
        };
        [[nodiscard]] bool complete() const noexcept {
            return m_acceptance_phase == AcceptancePhase::done;
        }
        [[nodiscard]] bool stationary() const noexcept {
            return m_acceptance_phase == AcceptancePhase::stationary;
        }
        [[nodiscard]] u32 pixelScale(u32 requested) const noexcept {
            return m_transition_pixel_scale_override ? kTransitionPixelScale : requested;
        }
        void observe(const RenderFrameResult &result) noexcept;
        void noteApplied(const colony::ColonyDriver &driver) noexcept;
        [[nodiscard]] Expected<Action> advance(
            const ITimerClock &clock, TimePoint started, colony::ColonyDriver *ready,
            safe_ptr<PanCameraController> camera, const std::optional<GridPassObservations> &observations,
            u32 requested_scale, EGridDiagnosticMode committed_mode);
    };

    // ------------------------------------------------------------------
    // Acceptance, replay and display exercise evidence
    // ------------------------------------------------------------------

    struct GameAutomation final {
        game::WorldAcceptance m_acceptance{};
        std::optional<u64> m_acceptance_initial_seed{};
        std::optional<TimeDuration> m_auto_exit_seconds{};
        std::optional<game::DisplayExercise> m_display_exercise{};
        game::TerrainExercise m_terrain_exercise{};
        game::DisplayExerciseObservation m_evidence{.m_live_revision = 1u};

    private:
        game::ExerciseFrames m_exercise_frames{};
        std::filesystem::path m_exercise_capture_target{};
        std::optional<u64> m_exercise_capture_sequence{};

    public:
        std::optional<u64> m_repro_ticks{};
        std::optional<ReproTarget> m_repro_target{};

        [[nodiscard]] std::error_code beginDisplayExercise(const GameInvocation &invocation, TimePoint now);
        [[nodiscard]] DisplayExerciseObservation displayObservation(
            const TerrainExercise::Inputs &inputs, bool stopping);
        [[nodiscard]] Expected<std::optional<DisplayExerciseAction>> advanceDisplay(
            const TerrainExercise::Inputs &inputs, const DisplayExerciseObservation &observation, TimePoint now,
            colony::ColonyUiState &state);
        void recordDisplayFrame(u64 frame);
        void noteDisplaySave(std::error_code error) noexcept {
            m_evidence.m_save_complete = true;
            m_evidence.m_save_error = error;
        }
        void noteLivePicture() noexcept {
            ++m_evidence.m_live_revision;
        }
        void noteDisplaySubmission(const colony::ColonyUiState &state);
        void reloadExerciseOverlay(const std::filesystem::path &path);
        void noteExerciseCapture(const std::string &image, std::error_code error, u64 sequence);
        void settleDisplayFrame(const RenderFrameResult &result, std23::function_ref<std::error_code()> rearm);
    };
}
