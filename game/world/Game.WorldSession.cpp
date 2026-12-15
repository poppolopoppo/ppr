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

    void WorldUpload::cancelPending(std::shared_ptr<const GridWorldCommand> &command, const bool admitted) noexcept {
        // A busy transport retains the exact batch but has not committed
        // activation. Only an admitted activation must run to completion.
        if (command and command->m_kind != EGridWorldCommand::cancel) {
            if (not admitted) {
                command.reset();
            } else if (command->m_kind == EGridWorldCommand::activate) {
                return;
            }
        }

        if (not idle()) {
            cancel();
        }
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
        return (m_world_command_waiting and
                   m_world_command and
                   m_world_command->m_kind == EGridWorldCommand::activate) or
               (not m_preview_job and (m_transition.m_phase == game::ESessionWorldPhase::activating or
                                          m_transition.m_phase == game::ESessionWorldPhase::attaching));
    }

    [[nodiscard]] bool WorldSession::awaitingWorkshopPicture() const noexcept {
        return m_workshop_finish_pending and
               m_transition.m_returning and
               m_transition.m_phase == game::ESessionWorldPhase::awaiting_presentation;
    }

    SessionWorldFacts WorldSession::facts(const bool ready, const bool paused) const noexcept {
        return {
            {m_view.m_id, m_candidate_generation, m_candidate_fingerprint}, m_published, m_candidate_activated,
            m_frame_presented, ready, paused};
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
        m_upload = {};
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

    [[nodiscard]] std::error_code WorldSession::queueCommand(const EGridWorldCommand kind) {
        PPR_ASSERT(not m_world_command);
        PPR_ASSERT(m_world_sequence != std::numeric_limits<u64>::max());

        auto command = std::make_shared<GridWorldCommand>();
        command->m_kind = kind;
        command->m_sequence = ++m_world_sequence;
        command->m_job_id = m_view.m_id;
        command->m_world_generation = m_candidate_generation;
        command->m_content_fingerprint = m_candidate_fingerprint;

        if (kind == EGridWorldCommand::begin) {
            auto &source = m_staged.m_frame ? *m_staged.m_frame : m_job->presentation();
            command->m_stage = colony::makeWorldCandidateHeader(
                source, {command->m_job_id, command->m_world_generation, command->m_content_fingerprint});
            command->m_final_batch = source.m_uploads.empty();
        } else if (kind == EGridWorldCommand::append) {
            auto &source = m_staged.m_frame ? *m_staged.m_frame : m_job->presentation();
            m_upload.append(source, *command);
        }

        m_world_command = std::move(command);
        return {};
    }

    [[nodiscard]] std::error_code WorldSession::takeResult(std::optional<GridWorldResult> &settled) {
        const auto result = *std::exchange(m_world_result, std::nullopt);
        m_world_command_waiting = false;
        if (result.m_kind == EGridWorldCommand::begin and result.m_error == std::errc::device_or_resource_busy) {
            // Retirement deferred admission. Keep the exact header for retry.
            return {};
        }

        m_world_command.reset();
        if (result.m_error) {
            if (result.m_kind == EGridWorldCommand::activate or result.m_kind == EGridWorldCommand::cancel) {
                PPR_RETURN_ERROR_ON_FAIL(WorldSessionLog, result.m_error);
            }
            m_upload.cancel();
        } else {
            m_upload.acknowledge(result);
        }

        settled = result;
        return {};
    }

    bool WorldSession::acceptResult(const GridWorldResult &result) noexcept {
        if (m_world_command and
            m_world_command_waiting and
            result.m_sequence == m_world_command->m_sequence and
            result.m_job_id == m_world_command->m_job_id and
            result.m_world_generation == m_candidate_generation and
            result.m_content_fingerprint == m_world_command->m_content_fingerprint) {
            m_world_result = result;
            return true;
        }

        return false;
    }
}
