module;

export module game.application:world_session;

import engine.core;
import engine.app;
import engine.sim;
import game.colony.driver;
import game.colony.checkpoint;
import game.colony.matter;
import :world_job;
import :session_service;
import :worldgen_workshop;
import :workshop_documents;
import engine.math;
import game.colony.worldgen_panel;
import game.colony.worldgen_preview;
import game.colony.content.authoring;
import game.config;
import game.ui;
import std;

export namespace pP::game {
    // ------------------------------------------------------------------
    // incremental renderer publication
    // ------------------------------------------------------------------

    /// One command at a time, retained through admission and result delivery.
    class WorldUpload final {
        enum class Phase : u8 {
            initial,
            staging,
            ready,
            cancelling
        };

        std::shared_ptr<const GridWorldCommand> m_command{};
        std::optional<GridWorldResult> m_result{};
        u64 m_sequence{};
        std::size_t m_cursor{};
        Phase m_phase{};
        bool m_waiting{};

        [[nodiscard]] std::optional<EGridWorldCommand> next(std::size_t chunks, bool can_activate) const noexcept;
        void append(GridStagedFrame &source, GridWorldCommand &command);
        void acknowledge(const GridWorldResult &result) noexcept;

    public:
        using Submit = std23::function_ref<std::error_code(const std::shared_ptr<const GridWorldCommand> &)>;

        /// A null source permits only a cancellation command.
        void queue(GridWorldIdentity world, GridStagedFrame *source, bool can_activate);
        /// Returns true only for newly admitted activation. Busy retains the batch.
        [[nodiscard]] Expected<bool> submit(Submit send);
        [[nodiscard]] bool acceptResult(const GridWorldResult &result) noexcept;
        [[nodiscard]] std::error_code takeResult(std::optional<GridWorldResult> &settled);
        void cancelPending() noexcept;
        void reset() noexcept;

        void cancel() noexcept {
            m_phase = Phase::cancelling;
        }

        [[nodiscard]] bool pending() const noexcept {
            return m_command != nullptr;
        }
        [[nodiscard]] bool pending(EGridWorldCommand kind) const noexcept {
            return m_command and m_command->m_kind == kind;
        }
        [[nodiscard]] bool activationPending() const noexcept {
            return m_waiting and pending(EGridWorldCommand::activate);
        }
        [[nodiscard]] bool hasResult() const noexcept {
            return m_result.has_value();
        }
        [[nodiscard]] bool idle() const noexcept {
            return not pending() and m_phase == Phase::initial;
        }
        [[nodiscard]] bool ready() const noexcept {
            return m_phase == Phase::ready;
        }
        [[nodiscard]] bool cancelling() const noexcept {
            return m_phase == Phase::cancelling;
        }
        [[nodiscard]] u32 stagedChunks() const noexcept {
            const auto sent = pending(EGridWorldCommand::append) ? m_command->m_stage.m_uploads.size() : 0u;
            return static_cast<u32>(m_cursor - sent);
        }
    };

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

namespace pP::game {
    // ------------------------------------------------------------------
    // Replacement jobs and workshop restoration
    // ------------------------------------------------------------------

    struct WorldSession final {
        WorldSession() = default;
        WorldSession(const WorldSession &) = delete;
        WorldSession &operator=(const WorldSession &) = delete;

        enum class WorkshopStep : u8 {
            wait,
            submit,
            start_game,
            finish
        };

    private:
        struct PreviewPublication {
            std::unique_ptr<GridStagedFrame> m_frame{};
            std::shared_ptr<const colony::WorldgenPreviewResult> m_preview{};
            std::filesystem::path m_root{};
        };

        game::SessionWorldTransition m_transition{};
        std::unique_ptr<colony::WorldJob> m_job{};
        colony::WorldJobView m_view{};

    public:
        game::SessionWorldFacts m_workshop_game_facts{};
        std::optional<GridParticleGpuView> m_workshop_game_particles{};
        u64 m_requested_seed{42u};
        Array<std::filesystem::path> m_worldgen_roots{};
        std::string m_worldgen_profile{"frontier"};
        std::optional<EGridDiagnosticMode> m_preview_pending{};
        u32 m_map_size{1024u};
        struct Preview {
            EGridDiagnosticMode m_mode{EGridDiagnosticMode::textured};
            float m_minimum{200.0f};
            float m_maximum{400.0f};
        };
        Preview m_committed_preview{};

        std::unique_ptr<colony::WorldgenWorkshop> m_workshop{};
        colony::WorldgenPanelState m_workshop_ui{};
        game::WorkshopDocuments m_documents{m_workshop_ui};
        std::unique_ptr<GridStagedFrame> m_workshop_restore{};
        std::shared_ptr<const colony::WorldgenPreviewResult> m_workshop_displayed_preview{};
        std::filesystem::path m_workshop_displayed_root{};
        std::optional<float2> m_workshop_game_follow{};
        float2 m_workshop_game_centre{zero_v};
        std::string m_workshop_error{};
        config::Diagnostics m_workshop_edit_diagnostics{32u};
        u64 m_workshop_edit_diagnostics_revision{};
        std::filesystem::path m_workshop_edit_diagnostics_root{};
        float m_workshop_game_plane_height{};
        EGridDiagnosticMode m_workshop_displayed_mode{EGridDiagnosticMode::textured};

        bool m_workshop_edit_terrain{};
        bool m_workshop_startup{}, m_workshop_pending{}, m_workshop_open{}, m_workshop_capturing{},
            m_workshop_closing{};
        bool m_workshop_focused{}, m_workshop_displayed{};

    private:
        bool m_modal{true};
        bool m_published{}, m_frame_presented{};
        bool m_workshop_restoring{}, m_cancel_requested{}, m_candidate_activated{};

        [[nodiscard]] bool uploadSettled() const noexcept {
            return not m_upload.pending() and not m_upload.cancelling();
        }

    public:
        void startJobs(ParallelScheduler &chunks, const ITimerClock &clock);
        [[nodiscard]] bool hasJob() const noexcept {
            return m_job != nullptr;
        }
        [[nodiscard]] bool jobSettled() const noexcept {
            return m_job and not m_job->busy() and uploadSettled();
        }
        [[nodiscard]] bool modal() const noexcept {
            return m_modal;
        }
        [[nodiscard]] bool visible() const noexcept {
            return m_frame_presented;
        }
        [[nodiscard]] bool playable() const noexcept {
            return m_frame_presented and not m_modal;
        }
        [[nodiscard]] u64 displayedGeneration(const colony::ColonyDriver &driver) const noexcept {
            return playable() ? driver.worldGeneration() : 0u;
        }
        [[nodiscard]] bool admitted() const noexcept {
            return m_published and not m_modal;
        }
        [[nodiscard]] colony::EWorldJobStage stage() const noexcept {
            return m_view.m_stage;
        }
        [[nodiscard]] bool canSelectView() const noexcept {
            return canSelectSessionWorldView(m_transition);
        }
        [[nodiscard]] bool ownsDriverService() const noexcept {
            return sessionTransitionOwnsDriverService(m_transition);
        }
        /// Bind resident particles for retained stages; only a matching live release carries coverage.
        [[nodiscard]] std::optional<u64> bindGrid(
            colony::ColonyDriver &driver, WorldBoundary boundary, GridStagedFrame &stage) const noexcept;
        [[nodiscard]] ui::WorldProgressView progress(bool closing, bool deferring_grid) const;
        [[nodiscard]] bool matchesJob(u64 id) const noexcept {
            return m_job and m_job->view().m_id == id;
        }
        [[nodiscard]] bool acceptResult(const GridWorldResult &result) noexcept {
            return m_upload.acceptResult(result);
        }
        [[nodiscard]] GpuQuiescenceResult settleDeviceWork(
            GameSession &session, std23::function_ref<std::error_code()> pump);
        void cancelJobs() noexcept;
        [[nodiscard]] std::error_code shutdown();
        [[nodiscard]] std::error_code disposeDriver(GameSession &session);
        [[nodiscard]] bool activationPending() const noexcept;
        [[nodiscard]] bool returningFromWorkshop() const noexcept {
            return m_workshop_open and m_transition.m_returning;
        }
        [[nodiscard]] bool awaitingWorkshopPicture() const noexcept;
        [[nodiscard]] GridWorldIdentity identity(u64 job) const noexcept {
            return {job, m_candidate_generation, m_candidate_fingerprint};
        }
        [[nodiscard]] GridWorldIdentity identity() const noexcept {
            return identity(m_view.m_id);
        }
        [[nodiscard]] std::error_code settlePresentation(
            const RenderFrameResult &frame, u64 reservation_epoch, GameSession &session);
        [[nodiscard]] std::error_code requestPreview(GameSession &session, Preview preview);
        [[nodiscard]] std::error_code requestCheckpoint(GameSession &session, colony::WorldCheckpointSlot slot);
        using Replacement = std::variant<u64, colony::WorldCheckpointSlot>;
        [[nodiscard]] std::error_code requestReplacement(
            Replacement replacement, GameSession &session, u64 reservation_epoch, const ITimerClock &clock);

        enum class CaptureStep : u8 {
            none,
            checkpoint_complete,
            preview_published
        };

        /// Job progress before transition side effects, paired with the immediate
        /// host action. Rollback may already have restored a different visible job.
        struct CandidateTurn {
            colony::WorldJobView m_job{};
            ESessionWorldStep m_step{};
            CaptureStep m_capture{};
        };

        void cancelCandidate() noexcept;
        enum class CandidateFinish : u8 {
            none,
            close,
            preview,
            retained
        };
        [[nodiscard]] Expected<CandidateTurn> advanceCandidate(bool closing, GameSession &session);
        /// After publication effects, submit outstanding work and resolve close before modal settlement.
        [[nodiscard]] Expected<CandidateFinish> finishCandidate(
            const colony::WorldJobView &view, GameSession &session, const std::atomic<bool> &closing,
            WorldUpload::Submit send);
        [[nodiscard]] std::error_code submitCommand(bool closing, GameSession &session, WorldUpload::Submit send);

        // ------------------------------------------------------------------
        // Workshop preview publication and game picture restoration
        // ------------------------------------------------------------------

        using FramePreview = std23::function_ref<std::error_code(const colony::WorldgenPreviewResult &)>;

        [[nodiscard]] std::error_code enterWorkshop(GameSession &session);
        [[nodiscard]] Expected<WorkshopStep> advanceWorkshop(bool closing, GameSession &session, FramePreview frame);
        [[nodiscard]] bool publishingWorkshop() const noexcept {
            return m_staged.m_frame != nullptr;
        }
        [[nodiscard]] bool workshopPicturePending() const noexcept {
            return publishingWorkshop() or m_queued.m_frame;
        }
        void clearWorkshopPictures() noexcept;
        [[nodiscard]] std::error_code updateWorkshopPreview();
        void cancelWorkshopPreview();
        [[nodiscard]] bool startingWorkshopGame() const noexcept {
            return m_pending_authored_game_source != nullptr;
        }
        [[nodiscard]] bool generatingWorkshopGame() const noexcept {
            return startingWorkshopGame() and m_transition.m_phase != ESessionWorldPhase::idle;
        }
        [[nodiscard]] bool workshopTransitionPending() const noexcept {
            return m_workshop_closing or m_documents.pending() or startingWorkshopGame();
        }
        [[nodiscard]] bool workshopProfileSelected() const;
        [[nodiscard]] std::error_code requestWorkshopGame(config::Diagnostics &diagnostics);
        /// Only a new driver transfer commits a draft. Rollback may also restore a published world.
        [[nodiscard]] Expected<bool> publishDriver(GameSession &session);
        void abandonWorkshopGame() noexcept;
        void beginWorkshopReturn(colony::ColonyDriver &driver, u64 reservation_epoch);
        enum class WorkshopReturn : u8 {
            wait,
            play,
            edit
        };
        [[nodiscard]] Expected<WorkshopReturn> advanceWorkshopReturn(
            GameSession &session, bool closing, std23::function_ref<std::error_code()> restore_camera);

    private:
        std::shared_ptr<const colony::AuthoredGameSource> m_authored_game_source{}, m_pending_authored_game_source{};
        PreviewPublication m_staged{}, m_queued{};
        game::WorldUpload m_upload{};
        u64 m_workshop_epoch{1ull << 63u};
        u64 m_candidate_generation{};
        u64 m_candidate_fingerprint{};
        std::optional<Preview> m_preview_job{};

        [[nodiscard]] const colony::ContentAuthoringSession *validatedWorkshopDraft() const;
        [[nodiscard]] bool canCancelWorkshopUpload() const noexcept {
            return publishingWorkshop() and not m_workshop_restoring and not activationPending();
        }
        [[nodiscard]] Expected<WorkshopStep> advanceWorkshopUpload(
            bool closing, const colony::ColonyDriver *current, FramePreview frame);

        [[nodiscard]] SessionWorldFacts facts(const GameSession &session) const noexcept;
        void beginCandidate(u64 generation);
        [[nodiscard]] bool replacementCommitted() const noexcept;
        void restoreFacts(const SessionWorldFacts &facts) noexcept;
        [[nodiscard]] std::error_code settleCandidate();
        void queueCandidate(bool prepared);
        [[nodiscard]] Expected<bool> pollCandidate(bool closing);
        [[nodiscard]] Expected<ESessionWorldStep> advanceReplacement(
            u64 job, bool cancelling, colony::ColonyDriver *current, colony::MatterRuntime &runtime);
        [[nodiscard]] std::error_code settleWorkshopUpload(const GridWorldResult &result);
        [[nodiscard]] Expected<WorkshopStep> beginWorkshopUpload(
            bool closing, const colony::ColonyDriver *current, FramePreview frame);
    };
}
