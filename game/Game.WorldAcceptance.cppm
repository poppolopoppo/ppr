module;

export module game.application:world_acceptance;

import engine.app;
import engine.core;
import engine.math;
import engine.sim;
import game.colony.driver;
import std;

export namespace pP::game {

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
            u32 requested_scale);
    };
}
