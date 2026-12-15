module;
#include "pP/Macros.h"

module game.application;
import :world_session;
import std;

namespace pP::game {
    PPR_DEFINE_LOG_CATEGORY(WorldSessionLog, info, none)

    // ------------------------------------------------------------------
    // incremental renderer publication
    // ------------------------------------------------------------------

    std::optional<EGridWorldCommand> WorldUpload::next(
        const std::size_t chunks, const bool can_activate) const noexcept {
        if (cancelling()) {
            return EGridWorldCommand::cancel;
        }
        if (idle()) {
            return EGridWorldCommand::begin;
        }
        if (m_cursor < chunks) {
            return EGridWorldCommand::append;
        }
        if (not ready()) {
            return EGridWorldCommand::advance;
        }
        if (can_activate) {
            return EGridWorldCommand::activate;
        }
        return std::nullopt;
    }

    void WorldUpload::append(GridStagedFrame &source, GridWorldCommand &command) {
        const auto end = std::min(source.m_uploads.size(), m_cursor + 8u);
        auto &batch = command.m_stage.m_uploads;
        batch.reserve(end - m_cursor);
        while (m_cursor < end) {
            batch.push_back(std::move(source.m_uploads[m_cursor++]));
        }
        command.m_final_batch = end == source.m_uploads.size();
    }

    void WorldUpload::cancelPending() noexcept {
        // A busy transport retains the exact batch but has not committed
        // activation. Only an admitted activation must run to completion.
        if (activationPending()) {
            return;
        }

        if (not m_waiting and not pending(EGridWorldCommand::cancel)) {
            m_command.reset();
        }

        if (m_phase != Phase::initial) {
            cancel();
        }
    }

    void WorldUpload::reset() noexcept {
        // Sequence numbers span jobs, previews and workshop restoration.
        m_command.reset();
        m_result.reset();
        m_cursor = 0u;
        m_phase = Phase::initial;
        m_waiting = false;
    }

    void WorldUpload::acknowledge(const GridWorldResult &result) noexcept {
        if (result.m_kind == EGridWorldCommand::cancel or result.m_kind == EGridWorldCommand::activate) {
            m_phase = Phase::initial;
        } else if (not cancelling()) {
            m_phase = result.m_kind != EGridWorldCommand::begin and result.m_ready ? Phase::ready : Phase::staging;
        }
    }

    // ------------------------------------------------------------------
    // presentation acknowledgments while a worker owns the driver
    // ------------------------------------------------------------------

    void CapturedWorldAcks::observe(const RenderFrameResult &result, bool &full_refresh, bool &reset_pending) noexcept {
        if (result.m_grid_ack_seed != m_generation) {
            return;
        }

        m_slab = std::max(m_slab, result.m_grid_slab_revision);
        if (not result.m_grid_stage_applied or result.m_dropped or result.m_error) {
            reset_pending = reset_pending or result.m_grid_reset_caches;
            full_refresh = full_refresh or result.m_grid_full_refresh;
            return;
        }

        const auto ids = result.gridAckChunkIds();
        const auto revisions = result.gridAckRevisions();
        const auto count = std::min(ids.size(), revisions.size());
        for (std::size_t row = 0u; row < count; ++row) {
            const u32 chunk = ids[row];
            if (chunk < m_revisions.size()) {
                m_revisions[chunk] = std::max(m_revisions[chunk], revisions[row]);
            }
        }

        if (result.m_grid_full_refresh) {
            full_refresh = false;
        }
    }

    void CapturedWorldAcks::apply(colony::ColonyDriver &driver) const {
        Array<colony::ColonyDriver::DirtyChunk> ack{};
        for (u32 chunk = 0u; chunk < m_revisions.size(); ++chunk) {
            if (m_revisions[chunk] != 0u) {
                ack.push_back({{chunk % sim::kChunksPerEdge, chunk / sim::kChunksPerEdge}, m_revisions[chunk]});
            }
        }

        driver.ackPresentChunks(ack);
        driver.ackSlabRevision(m_slab);
    }

    // ------------------------------------------------------------------
    // activated-world presentation acknowledgment
    // ------------------------------------------------------------------

    bool hasSessionWorldPresentation(
        const RenderFrameResult &result, const u64 reservation_epoch, const GridWorldIdentity requested,
        const bool published, const bool activated,
        const std::optional<GridParticlePresentationIdentity> resident) noexcept {
        if (not published or not activated or requested.m_job_id == 0u or requested.m_world_generation == 0u) {
            return false;
        }

        if (resident and result.m_presented_particles != resident) {
            return false;
        }

        const auto &presented = result.m_presented_grid;
        return result.m_reservation_epoch == reservation_epoch and
               result.m_presented and
               not result.m_error and
               not result.m_dropped and
               presented.m_job_id == requested.m_job_id and
               presented.m_world_generation == requested.m_world_generation and
               presented.m_content_fingerprint == requested.m_content_fingerprint;
    }

    std::optional<GridParticleGpuView> selectWorkshopRetainedParticles(
        const std::optional<GridParticleGpuView> &held, const GridWorldIdentity game_world, const bool retain_content,
        const bool workshop_open, const bool preview_displayed, const bool finishing,
        const bool activation_pending) noexcept {
        if (not retain_content or
            not workshop_open or
            preview_displayed or
            finishing or
            activation_pending or
            not held or
            held->m_world != game_world) {
            return std::nullopt;
        }

        return held;
    }

    // ------------------------------------------------------------------
    // main-owner world transition
    // ------------------------------------------------------------------

    bool canCapturePlayableSessionFrame(
        const SessionWorldFacts &facts, const bool progress_open, const bool progress_popup_began) noexcept {
        return not progress_open and
               not progress_popup_began and
               facts.m_world.m_job_id != 0u and
               facts.m_world.m_world_generation != 0u and
               facts.m_published and
               facts.m_activated and
               facts.m_presented and
               facts.m_ready;
    }

    bool canSelectSessionWorldView(const SessionWorldTransition &transition) noexcept {
        return transition.m_phase != ESessionWorldPhase::activating and
               transition.m_phase != ESessionWorldPhase::attaching;
    }

    bool sessionTransitionOwnsDriverService(const SessionWorldTransition &transition) noexcept {
        return transition.m_phase == ESessionWorldPhase::resuming and not transition.m_returning;
    }

    Expected<ESessionWorldStep> advanceSessionWorldTransition(
        SessionWorldTransition &transition, colony::ColonyDriver *const current, colony::ColonyDriver *const candidate,
        colony::MatterRuntime &runtime, const SessionWorldTransitionInput &input) {
        using Phase = ESessionWorldPhase;
        using Step = ESessionWorldStep;

        // A quarantined numerical owner is transferable only to terminal
        // teardown. Resuming the old world or installing its replacement here
        // would reuse device storage whose execution is still uncertain.
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            WorldSessionLog,
            not runtime.quarantined() ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));

        if (transition.m_phase == Phase::detaching) {
            if (current and current->matterAttached()) {
                current->setPaused(true);
                const auto detached = current->advanceDetachMatter();
                PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, detached);
                if (not *detached) {
                    return Step::wait;
                }
            }

            transition.m_phase = Phase::preparing;
        }

        // Cancellation remains reversible only before activation admission.
        if (input.m_cancel and (transition.m_phase == Phase::preparing or transition.m_phase == Phase::prepared)) {
            transition.m_phase = Phase::cancelling;
        }

        if (transition.m_phase == Phase::preparing) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                WorldSessionLog, candidate ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

            const auto prepared = candidate->advancePrepareMatter(runtime);
            if (not prepared) {
                // Drain even a failed preparation against its original owner.
                transition.m_error = prepared.error();
                transition.m_phase = Phase::cancelling;
                return Step::wait;
            }

            if (not *prepared) {
                return Step::wait;
            }

            transition.m_phase = Phase::prepared;
        }

        if (transition.m_phase == Phase::prepared) {
            if (input.m_activation_admitted) {
                transition.m_phase = Phase::activating;
            } else {
                return Step::activate;
            }
        }

        if (transition.m_phase == Phase::activating) {
            if (not input.m_activated) {
                return Step::wait;
            }

            transition.m_phase = Phase::attaching;
        }

        if (transition.m_phase == Phase::attaching) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                WorldSessionLog, candidate ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

            candidate->setPaused(true);
            const auto attached = candidate->advanceAttachMatter(runtime);
            if (not attached and not candidate->matterAttached()) {
                // The renderer already switched: this is terminal, never rollback.
                PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, attached);
            }

            if (attached and not *attached) {
                return Step::wait;
            }

            if (not attached) {
                transition.m_error = attached.error();
            }

            candidate->bindParticlePresentation(input.m_world);
            const auto view = candidate->particleView();
            const auto boundary = candidate->presentationBoundary();
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                WorldSessionLog,
                view and boundary ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));

            transition.m_expected = GridParticlePresentationIdentity{
                input.m_world, view->m_publication, view->m_terrain_revision, view->m_joint_tick};
            transition.m_expected_boundary = boundary;
            transition.m_phase = Phase::awaiting_presentation;
            return Step::publish;
        }

        if (transition.m_phase == Phase::cancelling) {
            // A graphics rejection can arrive while the old snapshot prefix is
            // still pending. Finish that owner before cancellation/resumption.
            if (current and current->matterAttached()) {
                const auto detached = current->advanceDetachMatter();
                PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, detached);
                if (not *detached) {
                    return Step::wait;
                }
            }

            if (candidate) {
                const auto detached = candidate->advanceDetachMatter();
                if (not detached) {
                    auto first = transition.m_error;
                    PPR_RETAIN_ERROR_ON_FAIL(WorldSessionLog, first, detached.error());
                    PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, first);
                }

                // A pending acknowledgement still retains its exact owner.
                if (not *detached) {
                    return Step::wait;
                }
            }

            if (not input.m_renderer_idle) {
                return Step::wait;
            }

            transition.m_phase = Phase::resuming;
            return Step::release_candidate;
        }

        if (transition.m_phase == Phase::resuming) {
            if (current and not current->matterAttached() and current->matterState()) {
                const auto resumed = current->advanceResumeMatter(runtime);
                PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, resumed);
                if (not *resumed) {
                    return Step::wait;
                }
            }

            if (not transition.m_returning) {
                if (current) {
                    current->bindParticlePresentation(transition.m_previous.m_world);
                    current->setPaused(transition.m_previous.m_paused);
                }

                transition.m_phase = Phase::restored;
                return Step::restore;
            }

            PPR_RETURN_UNEXPECTED_ON_FAIL(
                WorldSessionLog, current ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

            current->setPaused(true);
            current->clearPlayerCommand();
            current->bindParticlePresentation(input.m_world);
            const auto view = current->particleView();
            const auto boundary = current->presentationBoundary();
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                WorldSessionLog,
                view and boundary ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));

            transition.m_expected = GridParticlePresentationIdentity{
                input.m_world, view->m_publication, view->m_terrain_revision, view->m_joint_tick};
            transition.m_expected_boundary = boundary;
            transition.m_phase = Phase::awaiting_presentation;
            return Step::render_return;
        }

        if (transition.m_phase == Phase::awaiting_presentation and
            input.m_frame and
            transition.m_expected and
            transition.m_expected_boundary and
            input.m_frame->m_world_boundary == transition.m_expected_boundary) {
            const auto &frame = *input.m_frame;
            const bool omitted = not frame.m_presented_particles and frame.m_omitted_particles == transition.m_expected;
            if (not hasSessionWorldPresentation(
                    frame, transition.m_reservation_epoch, transition.m_expected->m_world, true, true,
                    omitted ? std::nullopt : transition.m_expected)) {
                return Step::wait;
            }

            if (current) {
                current->setPaused(transition.m_returning ? transition.m_previous.m_paused : false);
            }

            transition.m_phase = Phase::complete;
            return Step::finish;
        }

        return Step::wait;
    }

    // ------------------------------------------------------------------
    // Replacement jobs and workshop restoration
    // ------------------------------------------------------------------

    [[nodiscard]] bool WorldSession::replacementCommitted() const noexcept {
        using Phase = game::ESessionWorldPhase;
        return m_transition.m_phase == Phase::activating or
               m_transition.m_phase == Phase::attaching or
               m_transition.m_phase == Phase::awaiting_presentation or
               m_transition.m_phase == Phase::complete;
    }

    [[nodiscard]] bool WorldSession::activationPending() const noexcept {
        return m_upload.activationPending() or
               (not m_preview_job and (m_transition.m_phase == game::ESessionWorldPhase::activating or
                                          m_transition.m_phase == game::ESessionWorldPhase::attaching));
    }

    [[nodiscard]] bool WorldSession::awaitingWorkshopPicture() const noexcept {
        return m_workshop_finish_pending and
               m_transition.m_returning and
               m_transition.m_phase == game::ESessionWorldPhase::awaiting_presentation;
    }

    SessionWorldFacts WorldSession::facts(const bool ready, const bool paused) const noexcept {
        return {identity(), m_published, m_candidate_activated, m_frame_presented, ready, paused};
    }

    void WorldSession::restoreFacts(const SessionWorldFacts &facts) noexcept {
        m_view.m_id = facts.m_world.m_job_id;
        m_candidate_generation = facts.m_world.m_world_generation;
        m_candidate_fingerprint = facts.m_world.m_content_fingerprint;
        m_published = facts.m_published;
        m_candidate_activated = facts.m_activated;
        m_frame_presented = facts.m_presented;
    }

    void WorldSession::beginCandidate(const u64 generation) {
        m_transition = {};
        m_cancel_requested = false;
        m_candidate_generation = generation;
        m_candidate_fingerprint = 0u;
        m_upload.reset();
        m_candidate_activated = false;

        m_modal = true;
        m_view = m_job->view();
        m_published = false;
        m_frame_presented = false;
    }

    void WorldSession::beginPreview(const u64 generation) {
        beginCandidate(generation);
        m_capture_acks.emplace(generation);
        m_preview_job = true;
    }

    void WorldSession::beginReplacement(
        const u64 seed, const u64 generation, const u64 reservation_epoch, const SessionWorldFacts &previous) {
        beginCandidate(generation);
        m_workshop_game_particles.reset();
        m_requested_seed = seed;
        m_pause_before_job = previous.m_paused;

        m_transition.m_previous = m_workshop_open ? m_workshop_game_facts : previous;
        m_transition.m_phase = ESessionWorldPhase::detaching;
        m_transition.m_reservation_epoch = reservation_epoch;
    }

    // ------------------------------------------------------------------
    // World command admission and asynchronous acknowledgment
    // ------------------------------------------------------------------

    void WorldUpload::queue(const GridWorldIdentity world, GridStagedFrame *const source, const bool can_activate) {
        if (pending() or (not source and not cancelling())) {
            return;
        }

        const auto kind = next(source ? source->m_uploads.size() : 0u, can_activate);
        if (not kind) {
            return;
        }

        PPR_ASSERT(m_sequence != std::numeric_limits<u64>::max());
        auto command = std::make_shared<GridWorldCommand>();
        command->m_kind = *kind;
        command->m_sequence = ++m_sequence;
        command->m_job_id = world.m_job_id;
        command->m_world_generation = world.m_world_generation;
        command->m_content_fingerprint = world.m_content_fingerprint;

        if (kind == EGridWorldCommand::begin) {
            command->m_stage = colony::makeWorldCandidateHeader(*source, world);
            command->m_final_batch = source->m_uploads.empty();
        } else if (kind == EGridWorldCommand::append) {
            append(*source, *command);
        }

        m_command = std::move(command);
    }

    Expected<bool> WorldUpload::submit(const Submit send) {
        if (not m_command or m_waiting) {
            return false;
        }

        // An inline renderer can deliver its result inside send.
        m_waiting = true;
        if (const auto error = send(m_command)) {
            m_waiting = false;
            if (error == std::errc::device_or_resource_busy) {
                return false;
            }

            PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, error);
        }

        return activationPending();
    }

    bool WorldUpload::acceptResult(const GridWorldResult &result) noexcept {
        if (not m_waiting or
            m_result or
            not pending(result.m_kind) or
            result.m_sequence != m_command->m_sequence or
            result.m_job_id != m_command->m_job_id or
            result.m_world_generation != m_command->m_world_generation or
            result.m_content_fingerprint != m_command->m_content_fingerprint) {
            return false;
        }

        m_result = result;
        return true;
    }

    std::error_code WorldUpload::takeResult(std::optional<GridWorldResult> &settled) {
        settled.reset();
        if (not m_result) {
            return {};
        }

        const auto result = *std::exchange(m_result, std::nullopt);
        m_waiting = false;
        if (result.m_kind == EGridWorldCommand::begin and result.m_error == std::errc::device_or_resource_busy) {
            // Retirement deferred admission. Keep the exact header for retry.
            return {};
        }

        m_command.reset();
        if (result.m_error) {
            if (result.m_kind == EGridWorldCommand::activate or result.m_kind == EGridWorldCommand::cancel) {
                PPR_RETURN_ERROR_ON_FAIL(WorldSessionLog, result.m_error);
            }
            cancel();
        } else {
            acknowledge(result);
        }

        settled = result;
        return {};
    }

    // ------------------------------------------------------------------
    // Candidate publication policy
    // ------------------------------------------------------------------

    void WorldSession::queueCandidate(const bool prepared, const bool allow_preparation) {
        if (not prepared and not m_published and not activationPending()) {
            m_upload.cancelPending();
        }

        if (m_upload.pending()) {
            return;
        }

        const auto phase = m_transition.m_phase;
        GridStagedFrame *source{};
        if (not m_upload.cancelling() and
            prepared and
            not m_candidate_activated and
            allow_preparation and
            not m_cancel_requested and
            phase != ESessionWorldPhase::cancelling and
            phase != ESessionWorldPhase::resuming) {
            source = &m_job->presentation();
            m_candidate_fingerprint = source->m_content_fingerprint;
        }

        m_upload.queue(identity(), source, m_preview_job or phase == ESessionWorldPhase::prepared);
    }

    std::error_code WorldSession::submitCommand(
        const bool closing, colony::ColonyDriver *const current, colony::MatterRuntime &runtime,
        const WorldUpload::Submit send) {
        const bool replacement = not m_preview_job and not m_staged.m_frame;
        if (replacement and
            m_upload.pending(EGridWorldCommand::activate) and
            not replacementCommitted() and
            (m_cancel_requested or closing)) {
            m_upload.cancelPending();
            m_cancel_requested = true;
            return {};
        }

        const auto activated = m_upload.submit(send);
        PPR_RETURN_ERROR_ON_FAIL(WorldSessionLog, activated);
        if (not *activated) {
            return {};
        }

        // The lane may already have switched bundles before the result arrives.
        m_workshop_game_particles.reset();
        if (replacement) {
            const auto step = advanceSessionWorldTransition(
                m_transition, current, m_job->preparedDriver(), runtime, {.m_activation_admitted = true});
            PPR_RETURN_ERROR_ON_FAIL(WorldSessionLog, step);
        }

        return {};
    }

    std::error_code WorldSession::settleCandidate() {
        std::optional<GridWorldResult> result;
        PPR_RETURN_ERROR_ON_FAIL(WorldSessionLog, m_upload.takeResult(result));
        if (not result) {
            return {};
        }

        if (result->m_error) {
            if (not m_preview_job) {
                PPR_RETAIN_ERROR_ON_FAIL(WorldSessionLog, m_transition.m_error, result->m_error);
                m_transition.m_phase = ESessionWorldPhase::cancelling;
            } else if (m_job->view().m_state == colony::EWorldJobState::prepared) {
                PPR_RETURN_ERROR_ON_FAIL(WorldSessionLog, m_job->presentationFailed(result->m_error));
            }
        } else if (result->m_kind == EGridWorldCommand::activate) {
            m_candidate_activated = true;
        }

        return {};
    }

    // ------------------------------------------------------------------
    // Workshop preview publication and game picture restoration
    // ------------------------------------------------------------------

    void WorldSession::clearWorkshopPictures() noexcept {
        m_staged = {};
        m_queued = {};
        m_workshop_displayed_preview.reset();
        m_workshop_restore.reset();
    }

    void WorldSession::cancelWorkshopPreview() {
        m_workshop->cancel();
        m_queued = {};
    }

    void WorldSession::abandonWorkshopGame() noexcept {
        m_pending_authored_game_source.reset();
        m_workshop_edit_terrain = false;
        m_workshop_game_phase = WorkshopGamePhase::none;
    }

    std::error_code WorldSession::settleWorkshopUpload(const GridWorldResult &result) {
        if (result.m_error) {
            if (m_workshop_restoring) {
                PPR_RETURN_ERROR_ON_FAIL(WorldSessionLog, result.m_error);
            }

            m_workshop_error = "Preview publication failed: " + result.m_error.message();
        } else if (result.m_kind == EGridWorldCommand::activate) {
            m_workshop_displayed = true;
            m_workshop_displayed_preview = std::move(m_staged.m_preview);
            m_workshop_displayed_root = std::move(m_staged.m_root);
            m_workshop_displayed_mode = m_staged.m_frame->m_diagnostic_mode;
            m_staged = {};
        } else if (result.m_kind == EGridWorldCommand::cancel) {
            m_staged = {};
        }

        return {};
    }

    Expected<WorldSession::WorkshopStep> WorldSession::advanceWorkshopUpload(
        const bool closing, const colony::ColonyDriver *const current, const FramePreview frame) {
        const bool accepting = not m_workshop_closing and m_workshop_game_phase == WorkshopGamePhase::none;
        if (auto prepared = m_workshop->takePresentation(); prepared and accepting) {
            m_queued = {std::move(prepared), m_workshop->previewHandle(), m_workshop->session()->root()};
        }

        if (m_upload.hasResult()) {
            std::optional<GridWorldResult> result;
            PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, m_upload.takeResult(result));
            if (not result) {
                return WorkshopStep::wait;
            }

            PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, settleWorkshopUpload(*result));
            if (m_workshop_restoring and result->m_kind == EGridWorldCommand::activate) {
                return WorkshopStep::finish;
            }
        }

        if (publishingWorkshop() and not m_workshop_restoring and not activationPending()) {
            const bool stale = m_staged.m_preview and not m_documents.matches(
                                                          *m_workshop, *m_staged.m_preview, m_staged.m_root,
                                                          m_staged.m_frame->m_diagnostic_mode);
            if (not accepting or stale) {
                m_upload.cancel();
            }
        }

        if (m_upload.cancelling()) {
            m_upload.cancelPending();
            m_upload.queue(identity(), nullptr, false);
        }

        if (m_upload.pending()) {
            return WorkshopStep::submit;
        }

        if (not publishingWorkshop()) {
            const auto next = beginWorkshopUpload(closing, current, frame);
            if (not next or *next != WorkshopStep::submit) {
                return next;
            }
        }

        m_upload.queue(identity(), m_staged.m_frame.get(), true);
        return WorkshopStep::submit;
    }

    Expected<WorldSession::WorkshopStep> WorldSession::beginWorkshopUpload(
        const bool closing, const colony::ColonyDriver *const current, const FramePreview frame) {
        if (m_workshop_capturing) {
            return WorkshopStep::wait;
        }

        const bool idle = not m_workshop->busy();
        if (m_workshop_game_phase == WorkshopGamePhase::draining_preview and idle and not m_job->busy()) {
            return WorkshopStep::start_game;
        }

        if (m_workshop_closing and idle) {
            if (not m_workshop_restore or not m_workshop_displayed or closing) {
                return WorkshopStep::finish;
            }

            m_queued = {std::move(m_workshop_restore)};
            m_workshop_restoring = true;
        }

        if (not m_queued.m_frame) {
            return WorkshopStep::wait;
        }

        m_staged = std::exchange(m_queued, {});
        m_view.m_id = ++m_workshop_epoch;
        m_staged.m_frame->m_diagnostic_revision = m_view.m_id;
        m_candidate_generation = m_workshop_restoring and current ? current->worldGeneration() : m_workshop_epoch;
        m_candidate_fingerprint = m_staged.m_frame->m_content_fingerprint;
        m_upload.reset();

        if (m_staged.m_preview) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, frame(*m_staged.m_preview));
        }

        return WorkshopStep::submit;
    }
}
