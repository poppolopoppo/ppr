module;

export module game.application:terrain_exercise;

import :tools;
import engine.app;
import engine.core;
import engine.math;
import engine.sim;
import game.colony.driver;
import game.colony.panel;
import game.colony.tools;
import game.display_exercise;
import game.ui;
import std;

export namespace pP::game {

    // ------------------------------------------------------------------
    // Native terrain automation and presentation evidence
    // ------------------------------------------------------------------

    class TerrainExercise {
        struct Turn;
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
        std::error_code m_exercise_action_error{};
        std::string m_exercise_action_message{};

    public:
        // Borrowed for a single turn; no window, driver or UI reference is retained.
        struct Inputs {
            ScreenMap m_map;
            colony::ColonyDriver *m_driver{};
            safe_ptr<WindowViewport> m_viewport{};
            safe_ptr<InputContext> m_context{};
            safe_ptr<IInputService> m_inputs{};
            const colony::ColonyUiState &m_ui_state;
            const ui::ChromeBounds &m_ui_chrome;
            std::span<const colony::ColonyToolChrome> m_terrain_chrome{};
            std::span<const colony::ToolMaterialChoice> m_materials{};
            GridWorldIdentity m_presented_world{};
            float2 m_cursor{zero_v};
            std::optional<u64> m_stroke{};
            std::optional<bool> m_mouse_capture{};
            bool m_held{}, m_driver_ready{}, m_world_frame_presented{}, m_workshop_open{}, m_available{};
        };

        [[nodiscard]] colony::UiExerciseFrame &uiFrame() noexcept {
            return m_exercise_ui;
        }
        void noteWorkshopEdit() noexcept {
            ++m_exercise_edit_terrain_intents;
        }
        void noteDriverUpdate() noexcept {
            ++m_exercise_driver_updates;
        }
        void notePress(float2 cursor, std::optional<colony::TerrainBrushPoint> point) noexcept;
        void noteIntent(const colony::ColonyIntent &intent);
        void presented(const RenderFrameResult &result) noexcept;
        void startToolbar() {
            m_exercise_terrain_toolbar.emplace();
        }
        void startSurface() {
            m_exercise_terrain_surface.emplace();
        }
        void startReplay() {
            m_exercise_terrain_replay.emplace();
        }
        void advance(const Inputs &inputs);
        void observe(const Inputs &inputs, DisplayExerciseObservation &observation);
        void reset(const Inputs &inputs);
    };
}
