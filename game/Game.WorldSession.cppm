module;

export module game.application:world_session;

import engine.core;
import engine.app;
import game.colony.driver;
import game.colony.matter;
import std;

export namespace pP::game {
    // ------------------------------------------------------------------
    // activated-world presentation acknowledgment
    // ------------------------------------------------------------------

    /// Presentation proves visibility only; it never consumes staged edits.
    [[nodiscard]] bool hasSessionWorldPresentation(
        const RenderFrameResult &result, u64 reservation_epoch, GridWorldIdentity requested, bool published,
        bool activated, std::optional<GridParticlePresentationIdentity> resident = std::nullopt) noexcept;

    /// Selects the final game lease only while Workshop retains that same bundle.
    /// Current epoch/layout validation remains at the renderer's existing boundary.
    [[nodiscard]] std::optional<GridParticleGpuView> selectWorkshopRetainedParticles(
        const std::optional<GridParticleGpuView> &held, GridWorldIdentity game_world, bool retain_content,
        bool workshop_open, bool preview_displayed, bool finishing, bool activation_pending) noexcept;

    // ------------------------------------------------------------------
    // main-owner world transition
    // ------------------------------------------------------------------

    struct SessionWorldFacts {
        GridWorldIdentity m_world{};
        bool m_published{}, m_activated{}, m_presented{}, m_ready{}, m_paused{};
    };

    /// Caller has completed the actual playable panel for this frame. A loaded
    /// field/publication alone is insufficient while the first-present ACK or
    /// progress/workshop/closing transition still owns the UI, or its popup
    /// began drawing before being closed in this same frame.
    [[nodiscard]] bool canCapturePlayableSessionFrame(
        const SessionWorldFacts &facts, bool progress_open, bool progress_popup_began) noexcept;

    enum class ESessionWorldPhase : u8 {
        idle,
        detaching,
        preparing,
        prepared,
        activating,
        attaching,
        cancelling,
        resuming,
        awaiting_presentation,
        restored,
        complete
    };

    enum class ESessionWorldStep : u8 {
        wait,
        activate,
        release_candidate,
        publish,
        restore,
        render_return,
        finish
    };

    /// Value-only main-lane facts; Runtime/WorldJob retain all resource owners.
    struct SessionWorldTransition {
        SessionWorldFacts m_previous{};
        std::optional<GridParticlePresentationIdentity> m_expected{};
        std::optional<WorldBoundary> m_expected_boundary{};
        u64 m_reservation_epoch{};
        std::error_code m_error{};
        ESessionWorldPhase m_phase{};
        bool m_returning{};
    };

    /// The old view is invalid for selection from activation admission until
    /// the new Runtime attachment and host ownership transfer acknowledge.
    [[nodiscard]] bool canSelectSessionWorldView(const SessionWorldTransition &transition) noexcept;

    /// Rollback resume owns Driver service until its exact acknowledgement;
    /// ordinary update cannot service a logically detached durable driver.
    [[nodiscard]] bool sessionTransitionOwnsDriverService(const SessionWorldTransition &transition) noexcept;

    struct SessionWorldTransitionInput {
        GridWorldIdentity m_world{};
        const RenderFrameResult *m_frame{};
        bool m_cancel{}, m_renderer_idle{}, m_activation_admitted{}, m_activated{};
    };

    /// Runs the real snapshot/prepare/attach/resume prefix through the existing
    /// owned Runtime slot. Activation events are exact host-correlated ACKs.
    /// publish must transfer the acknowledged owner before reporting m_error.
    [[nodiscard]] Expected<ESessionWorldStep> advanceSessionWorldTransition(
        SessionWorldTransition &transition, colony::ColonyDriver *current, colony::ColonyDriver *candidate,
        colony::MatterRuntime &runtime, const SessionWorldTransitionInput &input);
}
