module;
#include "pP/Macros.h"

module game.application;
import :world_session;
import std;

namespace pP::game {
    PPR_DEFINE_LOG_CATEGORY(WorldSessionLog, info, none)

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
}
