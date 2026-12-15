module;
#include "pP/Macros.h"

module game.application;
import :world_session;
import engine.asset;
import game.colony.content;
import game.colony.worldgen;
import game.colony.sim_packet;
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

    namespace {
        [[nodiscard]] std::optional<GridParticlePresentationIdentity> residentIdentity(
            const colony::ColonyDriver &driver, const GridWorldIdentity world) noexcept {
            const auto view = driver.particleView();
            if (not view) {
                return std::nullopt;
            }

            return GridParticlePresentationIdentity{
                world, view->m_publication, view->m_terrain_revision, view->m_joint_tick};
        }

        Expected<ESessionWorldStep> awaitPresentation(
            SessionWorldTransition &transition, colony::ColonyDriver &driver, const GridWorldIdentity world,
            const ESessionWorldStep step) {
            driver.bindParticlePresentation(world);
            const auto resident = residentIdentity(driver, world);
            const auto boundary = driver.presentationBoundary();
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                WorldSessionLog,
                resident and boundary ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));

            transition.m_expected = resident;
            transition.m_expected_boundary = boundary;
            transition.m_phase = ESessionWorldPhase::awaiting_presentation;
            return step;
        }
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

        // A graphics rejection can arrive while the old snapshot prefix is
        // still pending. Both paths must finish detaching the same owner.
        const bool detaching = transition.m_phase == Phase::detaching;
        if (input.m_cancel and (transition.m_phase == Phase::preparing or transition.m_phase == Phase::prepared)) {
            transition.m_phase = Phase::cancelling;
        }

        if ((detaching or transition.m_phase == Phase::cancelling) and current and current->matterAttached()) {
            if (detaching) {
                current->setPaused(true);
            }

            const auto detached = current->advanceDetachMatter();
            PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, detached);
            if (not *detached) {
                return Step::wait;
            }
        }

        if (detaching) {
            transition.m_phase = input.m_cancel ? Phase::cancelling : Phase::preparing;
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

            return awaitPresentation(transition, *candidate, input.m_world, Step::publish);
        }

        if (transition.m_phase == Phase::cancelling) {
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
            return awaitPresentation(transition, *current, input.m_world, Step::render_return);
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

    void WorldSession::startJobs(ParallelScheduler &chunks, const ITimerClock &clock) {
        m_job = std::make_unique<colony::WorldJob>(
            chunks,
            [roots = m_worldgen_roots, profile = m_worldgen_profile, &clock](
                const colony::ColonyDriverDesc &request, const sim::GenerationExecution &execution,
                config::Diagnostics &diagnostics) -> Expected<std::unique_ptr<colony::ColonyDriver>> {
                auto prepared = colony::prepareWorld(
                    roots, profile, request.m_seed, clock, diagnostics, execution, request.m_world_edge);
                PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, prepared);
                return colony::prepareGameDriver(std::move(*prepared), request, execution, diagnostics);
            });
    }

    ui::WorldProgressView WorldSession::progress(const bool closing, const bool deferring_grid) const {
        // Rollback restores the resident identity. Retry addresses the failed worker.
        const bool startup = m_modal and
                             not m_workshop_open and
                             m_transition.m_phase == ESessionWorldPhase::restored and
                             not m_transition.m_previous.m_ready and
                             jobSettled();
        const bool checkpoint = deferring_grid and m_job and m_job->checkpointJob();
        const auto job = startup or checkpoint ? m_job->view() : m_view;

        return {
            .m_job = job,
            .m_diagnostic = job.m_error and m_job ? m_job->diagnosticText() : std::string_view{},
            .m_staged_chunks = m_upload.stagedChunks(),
            .m_total_chunks = job.m_state == colony::EWorldJobState::prepared ? job.m_total : 0u,
            .m_open = m_modal or closing,
            .m_closing = closing,
            .m_terminal = startup and job.unsuccessful(),
            .m_published = m_published,
            .m_activation_pending = activationPending(),
            .m_candidate_ready = m_upload.ready() or m_candidate_activated};
    }

    [[nodiscard]] bool WorldSession::replacementCommitted() const noexcept {
        using Phase = game::ESessionWorldPhase;
        return not canSelectView() or
               m_transition.m_phase == Phase::awaiting_presentation or
               m_transition.m_phase == Phase::complete;
    }

    [[nodiscard]] bool WorldSession::activationPending() const noexcept {
        return m_upload.activationPending() or (not m_preview_job and not canSelectView());
    }

    [[nodiscard]] bool WorldSession::awaitingWorkshopPicture() const noexcept {
        return returningFromWorkshop() and m_transition.m_phase == game::ESessionWorldPhase::awaiting_presentation;
    }

    SessionWorldFacts WorldSession::facts(const GameSession &session) const noexcept {
        return {
            identity(), m_published, m_candidate_activated, m_frame_presented, session.driverReady(),
            session.driver() and session.driver()->paused()};
    }

    std::optional<u64> WorldSession::bindGrid(
        colony::ColonyDriver &driver, const WorldBoundary boundary, GridStagedFrame &stage) const noexcept {
        if (not stage.m_retain_content) {
            const auto *const live = liveInput(stage.m_offer);
            if (live and
                stage.m_ack_seed == driver.worldGeneration() and
                live->m_boundary == driver.releasedBoundary()) {
                return driver.lastCoverageRevision();
            }
            return std::nullopt;
        }

        // A held picture carries no lease from the current driver.
        if (stage.m_particle_presentation == EParticlePresentation::held) {
            return std::nullopt;
        }
        if (driver.matterAttached()) {
            stage.m_offer = WorldOffer::live(boundary);
        }

        const auto world = identity();
        const bool resident = m_published and m_candidate_activated;
        if (resident or world.m_job_id == 0u) {
            driver.bindParticlePresentation(world);
        }
        if (resident or not m_workshop_open or awaitingWorkshopPicture()) {
            stage.m_gpu_particles = driver.particleView();
        }
        return std::nullopt;
    }

    std::error_code WorldSession::settlePresentation(
        const RenderFrameResult &frame, const u64 reservation_epoch, GameSession &session) {
        if (not frame.m_presented or
            frame.m_error or
            frame.m_dropped or
            not frame.m_presented_reconstruction or
            frame.m_scene_source != EFrameSceneSource::live_ab or
            frame.m_stages[kRenderStageResolve].m_settlement != FrameSettlement::kSubmitted) {
            return {};
        }

        auto *const current = session.driver();
        if (m_transition.m_phase == ESessionWorldPhase::awaiting_presentation) {
            const auto step = advanceSessionWorldTransition(
                m_transition, current, nullptr, session.m_matter_runtime, {.m_frame = &frame});
            PPR_RETURN_ERROR_ON_FAIL(WorldSessionLog, step);
            if (*step == ESessionWorldStep::finish) {
                m_frame_presented = true;
            }
        } else if (current and not m_frame_presented) {
            const auto world = identity();
            m_frame_presented = hasSessionWorldPresentation(
                frame, reservation_epoch, world, m_published, m_candidate_activated, residentIdentity(*current, world));
        }

        return {};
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

    std::error_code WorldSession::requestPreview(GameSession &session, const Preview preview) {
        const auto previous = facts(session);
        PPR_RETURN_ERROR_ON_FAIL(
            WorldSessionLog, session.preview(*m_job, preview.m_mode, preview.m_minimum, preview.m_maximum));

        beginCandidate(previous.m_world.m_world_generation);
        m_transition.m_previous = previous;
        m_preview_job = preview;
        return {};
    }

    std::error_code WorldSession::requestCheckpoint(GameSession &session, colony::WorldCheckpointSlot slot) {
        PPR_RETURN_ERROR_ON_FAIL(WorldSessionLog, session.checkpoint(*m_job, std::move(slot)));
        m_modal = true;
        return {};
    }

    std::error_code WorldSession::requestReplacement(
        Replacement replacement, GameSession &session, const u64 reservation_epoch, const ITimerClock &clock) {
        auto *const slot = std::get_if<colony::WorldCheckpointSlot>(&replacement);
        auto *const current = session.driver();
        if (slot and (not current or not current->preparedWorld())) {
            PPR_RETURN_ERROR_ON_FAIL(WorldSessionLog, std::errc::operation_not_permitted);
        }
        if (not uploadSettled() or (slot and m_pending_authored_game_source)) {
            PPR_RETURN_ERROR_ON_FAIL(WorldSessionLog, std::errc::device_or_resource_busy);
        }

        const auto &source = m_pending_authored_game_source ? m_pending_authored_game_source : m_authored_game_source;
        const auto seed = slot ? current->seed() : std::get<u64>(replacement);
        u32 edge = m_map_size;
        colony::WorldJob::Prepare prepare;
        if (slot) {
            edge = colony::kRenderedWorldEdge;
            prepare = [slot = std::move(*slot), catalog = current->preparedWorld()->catalogOwner()](
                          const colony::ColonyDriverDesc &request, const sim::GenerationExecution &execution,
                          config::Diagnostics &diagnostics) -> Expected<std::unique_ptr<colony::ColonyDriver>> {
                auto checkpoint = slot.recover(*catalog, execution.m_context);
                PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, checkpoint);
                PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, colony::admitRenderedWorldCheckpoint(*checkpoint));

                const asset::RequestGeneration generation{request.m_world_generation};
                auto ready = colony::prepareWorldgenPresentation(catalog, generation, execution.m_context, diagnostics);
                PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, ready);
                return colony::restoreWorldCheckpoint(
                    catalog, std::move(*checkpoint), request.m_world_generation, execution, std::move(*ready));
            };
        } else if (source) {
            edge = source->m_snapshot.m_parameters.m_world_edge;
            prepare = [source, &clock](
                          const colony::ColonyDriverDesc &request, const sim::GenerationExecution &execution,
                          config::Diagnostics &diagnostics) {
                return colony::prepareAuthoredGame(*source, request, clock, execution, diagnostics);
            };
        }

        if (not sim::isSupportedWorldEdge(edge)) {
            PPR_RETURN_ERROR_ON_FAIL(WorldSessionLog, std::errc::invalid_argument);
        }
        PPR_RETURN_ERROR_ON_FAIL(WorldSessionLog, colony::validateRenderedWorldEdge(edge));

        const auto generation = current ? current->worldGeneration() + 1u : 1u;
        PPR_RETURN_ERROR_ON_FAIL(
            WorldSessionLog,
            m_job->request(
                {.m_seed = seed, .m_agent_count = 1u, .m_world_generation = generation, .m_world_edge = edge},
                std::move(prepare)));

        const auto previous = facts(session);
        beginCandidate(generation);
        m_workshop_game_particles.reset();
        m_requested_seed = seed;

        m_transition.m_previous = previous;
        m_transition.m_phase = ESessionWorldPhase::detaching;
        m_transition.m_reservation_epoch = reservation_epoch;
        if (current) {
            current->setPaused(true);
        }

        return {};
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

    void WorldSession::cancelCandidate() noexcept {
        if (m_preview_job) {
            // A queued control can outlive the button that issued it. Once
            // admitted, activation must settle before staging can be retired.
            if (not m_upload.activationPending()) {
                m_job->cancel();
            }
        } else {
            m_cancel_requested = true;
        }
    }

    Expected<WorldSession::CandidateFinish> WorldSession::finishCandidate(
        const colony::WorldJobView &view, GameSession &session, const std::atomic<bool> &closing,
        const WorldUpload::Submit send) {
        queueCandidate(view.m_state == colony::EWorldJobState::prepared);
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            WorldSessionLog, submitCommand(closing.load(std::memory_order_acquire), session, send));

        if (not jobSettled()) {
            return CandidateFinish::none;
        }
        // Submission can pump events. A newly latched close takes precedence over resuming play.
        if (closing.load(std::memory_order_acquire) and not m_workshop_open) {
            return CandidateFinish::close;
        }

        if (not m_modal or (not session.driver() and not m_workshop_open)) {
            return CandidateFinish::none;
        }

        if (view.unsuccessful()) {
            if (m_preview_job) {
                // The resident bundle never switched. Keep its identity through
                // subsequent turns that still observe the failed job.
                restoreFacts(m_transition.m_previous);
                m_transition.m_phase = ESessionWorldPhase::restored;
            } else if (m_transition.m_phase != ESessionWorldPhase::restored) {
                return CandidateFinish::none;
            }

            m_cancel_requested = false;
            if (startingWorkshopGame()) {
                m_workshop_error = view.m_error ? view.m_error.message() + "\n" + std::string{m_job->diagnosticText()}
                                                : "Game preparation cancelled; authoring draft retained.";
                abandonWorkshopGame();
            }
        } else if (not m_published or not m_frame_presented) {
            return CandidateFinish::none;
        }

        m_modal = false;
        if (std::exchange(m_preview_job, std::nullopt)) {
            session.restoreCapturePause();
            return CandidateFinish::preview;
        }

        return view.unsuccessful() and m_transition.m_previous.m_ready ? CandidateFinish::retained
                                                                       : CandidateFinish::none;
    }

    Expected<bool> WorldSession::pollCandidate(const bool closing) {
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, settleCandidate());

        // After activation admission even close must wait for attachment.
        using Phase = ESessionWorldPhase;
        const auto phase = m_transition.m_phase;
        const bool cancelling =
            not m_preview_job and
            phase != Phase::restored and
            not replacementCommitted() and
            (m_cancel_requested or closing or phase == Phase::cancelling or m_job->view().unsuccessful());
        const bool prepared = not m_preview_job and m_job->preparedDriver() != nullptr;
        if (cancelling) {
            m_cancel_requested = true;
            m_preview_pending.reset();
            m_upload.cancelPending();
            if (not prepared) {
                m_job->cancel();
            }
        }

        // Prepared device owners and retained begin headers block worker cleanup.
        if (prepared and phase != Phase::resuming and phase != Phase::restored) {
            m_job->holdPreparedDeviceOwner(true);
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(
            WorldSessionLog, m_job->update(true, not m_upload.pending(EGridWorldCommand::begin)));
        return cancelling;
    }

    Expected<WorldSession::CandidateTurn> WorldSession::advanceCandidate(const bool closing, GameSession &session) {
        // Checkpoint retirement has no candidate bundle or renderer rollback.
        if (m_job->checkpointJob()) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, m_job->update(true));
            const auto view = m_job->view();
            if (view.m_state == colony::EWorldJobState::prepared) {
                session.restoreCapture(*m_job);
                session.restoreCapturePause();
                m_modal = false;
                return CandidateTurn{.m_job = view, .m_capture = CaptureStep::checkpoint_complete};
            }

            return CandidateTurn{view};
        }

        const auto cancelling = pollCandidate(closing);
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, cancelling);

        auto view = m_job->view();
        if (m_preview_job and view.m_state == colony::EWorldJobState::prepared) {
            // Staging stays prepared across upload retries, but the driver
            // returns to the session on the first prepared turn only.
            if (not session.driver()) {
                session.restoreCapture(*m_job);
            }

            if (view.m_error) {
                m_job->discardPrepared(view.m_error);
                view = m_job->view();
            }
        }

        // A retired job must not overwrite the identity restored by rollback.
        if (not m_transition.m_returning and m_transition.m_phase != ESessionWorldPhase::restored) {
            m_view = view;
            if (view.m_state == colony::EWorldJobState::prepared and
                view.m_stage == colony::EWorldJobStage::publishing and
                not m_upload.ready() and
                not m_candidate_activated and
                not m_published) {
                m_view.m_stage = colony::EWorldJobStage::staging;
            }
        }

        if (m_preview_job) {
            if (m_candidate_activated and not m_published) {
                m_job->commitPublication();
                m_committed_preview = *m_preview_job;
                m_job->retire({});
                m_published = true;
                return CandidateTurn{.m_job = view, .m_capture = CaptureStep::preview_published};
            }

            return CandidateTurn{view};
        }

        const auto step = advanceReplacement(view.m_id, *cancelling, session.driver(), session.m_matter_runtime);
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, step);
        return CandidateTurn{view, *step};
    }

    Expected<ESessionWorldStep> WorldSession::advanceReplacement(
        const u64 job, const bool cancelling, colony::ColonyDriver *const current, colony::MatterRuntime &runtime) {
        auto *const candidate = m_job->preparedDriver();
        if (m_transition.m_phase != ESessionWorldPhase::resuming and
            (m_published or (not candidate and not cancelling))) {
            return ESessionWorldStep::wait;
        }

        // Workshop owns the detached game until Return. Rolling back a failed
        // start restores the Workshop picture, not an attachment to that game.
        const bool resume_workshop = m_workshop_open and m_transition.m_phase == ESessionWorldPhase::resuming;
        const auto step = advanceSessionWorldTransition(
            m_transition, resume_workshop ? nullptr : current, candidate, runtime,
            {.m_world = identity(job),
                .m_cancel = cancelling,
                .m_renderer_idle = m_upload.idle(),
                .m_activated = m_candidate_activated});
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, step);

        if (*step == ESessionWorldStep::release_candidate) {
            m_job->holdPreparedDeviceOwner(false);
            if (candidate and m_transition.m_error) {
                m_job->discardPrepared(m_transition.m_error);
            } else {
                m_job->cancel();
            }
        } else if (*step == ESessionWorldStep::restore) {
            restoreFacts(m_transition.m_previous);
        }

        return *step;
    }

    void WorldSession::queueCandidate(const bool prepared) {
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
            not m_cancel_requested and
            phase != ESessionWorldPhase::cancelling and
            phase != ESessionWorldPhase::resuming) {
            source = &m_job->presentation();
            m_candidate_fingerprint = source->m_content_fingerprint;
        }

        m_upload.queue(identity(), source, m_preview_job or phase == ESessionWorldPhase::prepared);
    }

    std::error_code WorldSession::submitCommand(
        const bool closing, GameSession &session, const WorldUpload::Submit send) {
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
                m_transition, session.driver(), m_job->preparedDriver(), session.m_matter_runtime,
                {.m_activation_admitted = true});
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

    std::error_code WorldSession::enterWorkshop(GameSession &session) {
        PPR_RETURN_ERROR_ON_FAIL(
            WorldSessionLog,
            jobSettled() ? std::error_code{} : std::make_error_code(std::errc::device_or_resource_busy));

        const auto *const driver = session.driver();
        const auto particles = driver ? driver->particleView() : std::nullopt;
        PPR_RETURN_ERROR_ON_FAIL(
            WorldSessionLog, not driver or (particles and particles->current())
                                 ? std::error_code{}
                                 : std::make_error_code(std::errc::state_not_recoverable));

        const auto previous = facts(session);
        const bool capture = driver and not m_documents.exiting();
        if (capture) {
            PPR_RETURN_ERROR_ON_FAIL(
                WorldSessionLog,
                session.preview(
                    *m_job, m_committed_preview.m_mode, m_committed_preview.m_minimum, m_committed_preview.m_maximum));
        }

        m_preview_pending.reset();
        m_transition = {};
        m_workshop_game_facts = previous;
        m_workshop_game_particles = particles;
        m_workshop_capturing = capture;
        m_workshop_open = true;
        m_workshop_edit_terrain = false;
        m_workshop_pending = false;
        m_workshop_closing = false;
        m_workshop_focused = false;
        m_workshop_displayed = false;
        m_modal = true;

        if (not m_workshop->session()) {
            if (const auto error = m_workshop->open(m_worldgen_roots)) {
                m_workshop_error = error.message();
            } else {
                m_documents.beginLoad(*m_workshop, m_worldgen_roots.front());
            }
        }

        return {};
    }

    Expected<WorldSession::WorkshopStep> WorldSession::advanceWorkshop(
        const bool closing, GameSession &session, const FramePreview frame) {
        // Document settlement can authorize exit after the worker update.
        // A superseded start must not run when the user dismisses the prompt.
        if (startingWorkshopGame() and (m_workshop_closing or m_documents.pending())) {
            abandonWorkshopGame();
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, m_job->update(true));
        if (m_workshop_capturing) {
            const auto view = m_job->view();
            if (view.m_state == colony::EWorldJobState::prepared) {
                if (not view.m_error) {
                    m_workshop_restore = std::make_unique<GridStagedFrame>(std::move(m_job->presentation()));
                }

                session.restoreWorkshop(*m_job);
                m_workshop_capturing = false;
                if (view.m_error) {
                    m_workshop_error = view.m_error.message();
                    PPR_LOG(
                        WorldSessionLog, warning, "Workshop entry failed; retaining game presentation",
                        {{"error", m_workshop_error}});
                    return WorkshopStep::finish;
                }
            }
        }

        return advanceWorkshopUpload(closing, session.driver(), frame);
    }

    void WorldSession::clearWorkshopPictures() noexcept {
        m_staged = {};
        m_queued = {};
        m_workshop_displayed_preview.reset();
        m_workshop_restore.reset();
    }

    std::error_code WorldSession::updateWorkshopPreview() {
        m_workshop->configureLivePreview(
            m_workshop_ui.m_automatic_live and not workshopTransitionPending(), m_documents.previewSpec(),
            m_workshop_ui.m_mode);
        if (m_workshop_closing) {
            cancelWorkshopPreview();
        }

        return m_workshop->update();
    }

    void WorldSession::cancelWorkshopPreview() {
        m_workshop->cancel();
        m_queued = {};
        if (canCancelWorkshopUpload()) {
            m_upload.cancel();
        }
    }

    const colony::ContentAuthoringSession *WorldSession::validatedWorkshopDraft() const {
        const auto *const session = m_workshop->session();
        return session and
                       session->validatedCatalog() and
                       session->validatedRevision() == session->revision() and
                       not m_workshop->draftInvalid()
                   ? session
                   : nullptr;
    }

    bool WorldSession::workshopProfileSelected() const {
        const auto &profiles = m_workshop_ui.m_record_keys[static_cast<std::size_t>(colony::EContentDocument::worlds)];
        return validatedWorkshopDraft() and
               std::ranges::contains(profiles, std::string_view{m_workshop_ui.m_profile.data()});
    }

    std::error_code WorldSession::requestWorkshopGame(config::Diagnostics &diagnostics) {
        const auto *const session = validatedWorkshopDraft();
        PPR_RETURN_ERROR_ON_FAIL(
            WorldSessionLog, session and
                                     m_documents.loadedSourceSelected() and
                                     not m_workshop_capturing and
                                     not m_workshop->busy() and
                                     not workshopTransitionPending()
                                 ? std::error_code{}
                                 : std::make_error_code(std::errc::operation_not_permitted));

        // The panel's cached profile list is only a hint. Resolve the delivered
        // selection against the current validated mounts before taking ownership.
        const std::string_view profile{m_workshop_ui.m_profile.data()};
        const auto world = colony::resolveContentWorld(*session->validatedCatalog(), profile, diagnostics);
        PPR_RETURN_ERROR_ON_FAIL(WorldSessionLog, world);

        const auto packs = session->sourceIndex().packs();
        const auto qualified = asset::qualifyName(profile, packs.front().m_manifest.m_value.m_pack_id);
        PPR_RETURN_ERROR_ON_FAIL(WorldSessionLog, qualified);

        m_pending_authored_game_source = std::make_shared<const colony::AuthoredGameSource>(
            session->draftSnapshot(), qualified->string());
        m_workshop->configureLivePreview(false, {}, m_workshop_ui.m_mode);
        cancelWorkshopPreview();

        // A retry can follow a restored transition. Only admission starts a new one.
        m_transition = {};
        return {};
    }

    Expected<bool> WorldSession::publishDriver(GameSession &session) {
        session.publish(*m_job);
        m_published = true;
        m_committed_preview.m_mode = EGridDiagnosticMode::textured;

        bool edit{};
        if (generatingWorkshopGame()) {
            m_authored_game_source = std::move(m_pending_authored_game_source);
            m_workshop_open = false;
            clearWorkshopPictures();
            m_workshop_displayed = false;
            edit = std::exchange(m_workshop_edit_terrain, false);
        }

        // Transfer and publication must precede any independent transport failure.
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, m_transition.m_error);
        return edit;
    }

    void WorldSession::abandonWorkshopGame() noexcept {
        m_pending_authored_game_source.reset();
        m_workshop_edit_terrain = false;
    }

    void WorldSession::beginWorkshopReturn(colony::ColonyDriver &driver, const u64 reservation_epoch) {
        m_transition = {};
        m_transition.m_previous = m_workshop_game_facts;
        m_transition.m_reservation_epoch = reservation_epoch;
        m_transition.m_returning = true;
        m_transition.m_phase = ESessionWorldPhase::resuming;

        // An activated restoration has its own identity. Otherwise the
        // renderer still holds the original game bundle.
        if (not m_workshop_restoring) {
            restoreFacts(m_workshop_game_facts);
            driver.bindParticlePresentation(identity());
        }

        driver.setPaused(true);
        m_frame_presented = false;
    }

    Expected<WorldSession::WorkshopReturn> WorldSession::advanceWorkshopReturn(
        GameSession &session, const bool closing, const std23::function_ref<std::error_code()> restore_camera) {
        auto *const current = session.driver();
        if (current and m_transition.m_phase != ESessionWorldPhase::complete) {
            const auto step = advanceSessionWorldTransition(
                m_transition, current, nullptr, session.m_matter_runtime, {.m_world = identity()});
            PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, step);
            if (*step == ESessionWorldStep::render_return) {
                m_published = true;
                m_candidate_activated = true;
                m_modal = true;
                PPR_RETURN_UNEXPECTED_ON_FAIL(WorldSessionLog, restore_camera());
            }

            // Close can skip the picture that restores pause, never an admitted resume.
            if (not closing or not awaitingWorkshopPicture()) {
                return WorkshopReturn::wait;
            }

            current->setPaused(m_workshop_game_facts.m_paused);
        }

        m_workshop_game_particles.reset();
        m_workshop_open = false;
        m_workshop_closing = false;
        m_workshop_restoring = false;
        clearWorkshopPictures();
        m_modal = false;
        m_published = true;
        m_upload.reset();

        const bool edit = std::exchange(m_workshop_edit_terrain, false);
        return edit and m_transition.m_phase == ESessionWorldPhase::complete ? WorkshopReturn::edit
                                                                             : WorkshopReturn::play;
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
        const bool accepting = not m_workshop_closing and not startingWorkshopGame();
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

        if (canCancelWorkshopUpload()) {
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
        if (startingWorkshopGame() and idle and not m_job->busy()) {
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

    // ------------------------------------------------------------------
    // Driver disposal and terminal world storage
    // ------------------------------------------------------------------

    std::error_code WorldSession::disposeDriver(GameSession &session) {
        // A pending detach and a newly admitted disposal both need another service turn.
        PPR_RETURN_ERROR_ON_FAIL(WorldSessionLog, session.advanceDisposal(*m_job));
        return {};
    }

    GpuQuiescenceResult WorldSession::settleDeviceWork(
        GameSession &session, const std23::function_ref<std::error_code()> pump) {
        m_workshop_game_particles.reset();
        return session.settleDeviceWork(m_job.get(), pump);
    }

    void WorldSession::cancelJobs() noexcept {
        if (m_job) {
            m_job->cancel();
        }
        if (m_workshop) {
            m_workshop->cancel();
        }
    }

    std::error_code WorldSession::shutdown() {
        // Release borrowed command headers before their catalog and staging owners.
        m_upload.reset();

        std::error_code first_error;
        if (m_workshop) {
            PPR_RETAIN_ERROR_ON_FAIL(WorldSessionLog, first_error, m_workshop->shutdown());
        }

        if (m_job) {
            PPR_RETAIN_ERROR_ON_FAIL(WorldSessionLog, first_error, m_job->shutdown());
            m_job.reset();
        }

        return first_error;
    }
}
