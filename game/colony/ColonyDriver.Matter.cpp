module;
#include "pP/Macros.h"

module game.colony.driver;

import engine.matter;
import std;

namespace pP::colony {
    PPR_DEFINE_LOG_CATEGORY(ColonyMatter, info, none)

    // ------------------------------------------------------------------
    // device attachment and durable ownership
    // ------------------------------------------------------------------

    Expected<std::optional<MatterCompletion>> ColonyDriver::advanceMatterRequest(
        MatterRuntime &runtime, const EMatterOperation operation,
        const std23::function_ref<Expected<MatterRequest>()> begin) {
        if (not m_matter_request) {
            auto request = begin();
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, request);
            m_matter_request = *request;
            m_matter_operation = operation;
        }

        if (m_matter_operation != operation) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, std::errc::operation_not_permitted);
        }

        auto result = runtime.advance(*m_matter_request);
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, result);
        if (*result) {
            m_matter_request.reset();
            m_matter_operation = EMatterOperation::idle;
            if (not (**result).m_execution.m_ran) {
                PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, std::errc::operation_canceled);
            }
        }

        return result;
    }

    Expected<bool> ColonyDriver::advancePrepareMatter(MatterRuntime &runtime) {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyMatter,
            not m_matter_terminal ? std::error_code{} : std::make_error_code(std::errc::operation_not_permitted));

        if (m_matter_request) {
            auto completion = advanceMatterRequest(
                runtime, EMatterOperation::prepare, [&] { return runtime.beginCancelWorld(); });
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, completion);
            if (not *completion) {
                return false;
            }

            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, (**completion).m_execution.m_operation_error);
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, (**completion).m_execution.m_transport_error);
            return true;
        }

        const hal::ProfileScope scope{"Colony.Matter.Prepare"};
        if (m_matter_runtime != nullptr or not captureReady() or tickHz() != 60u) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, std::errc::operation_not_permitted);
        }

        if (not m_matter) {
            auto particles = captureParticles();
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, particles);

            auto state = makeMatterState(
                *particles, 1.0 / cellsPerMetre(), referenceThicknessMetres(), kGravityY, worldGeneration(),
                grid().edge(), contentCatalog());
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, state);
            state->m_identity.m_terrain_revision = m_terrain_revision;
            m_matter = std::move(*state);
        }

        PPR_ASSERT(m_terrain_slab.has_value());
        const auto masks = m_terrain_slab->caseWords();
        const auto tiles = m_terrain_slab->tileWords();
        m_preparing_runtime = &runtime;
        auto completion = advanceMatterRequest(runtime, EMatterOperation::prepare, [&] {
            return runtime.beginPrepareResidentWorld(
                *m_matter, Array<u32>(masks.begin(), masks.end()), Array<u32>(tiles.begin(), tiles.end()));
        });
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, completion);
        if (not *completion) {
            return false;
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, (**completion).m_execution.m_operation_error);
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, (**completion).m_execution.m_transport_error);
        // A new prepared owner is a regeneration/restore candidate: its verdict is
        // evaluated from fresh state, so any prior stall belongs to the old owner.
        clearMatterStall();
        return true;
    }

    Expected<bool> ColonyDriver::advanceAttachMatter(MatterRuntime &runtime) {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyMatter,
            not m_matter_terminal ? std::error_code{} : std::make_error_code(std::errc::operation_not_permitted));

        if (not m_matter or m_matter_runtime != nullptr or (not m_matter_request and not captureReady())) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, std::errc::operation_not_permitted);
        }

        m_preparing_runtime = &runtime;
        auto completion = advanceMatterRequest(
            runtime, EMatterOperation::attach, [&] { return runtime.beginPublishWorld(m_matter->m_identity); });
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, completion);
        if (not *completion) {
            return false;
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, (**completion).m_execution.m_operation_error);

        // Publication/validation already ran. Settle CPU attachment before
        // reporting an independent terminal transport failure.
        m_matter_runtime = &runtime;
        m_preparing_runtime = nullptr;
        const auto presentation_world = m_particle_view ? std::optional{m_particle_view->m_world} : std::nullopt;
        m_particle_view = (**completion).m_view;
        if (m_particle_view and presentation_world) {
            m_particle_view->m_world = *presentation_world;
        }

        PPR_ASSERT(m_particle_view.has_value());
        m_particle_view->m_joint_tick = m_tick_count;
        m_particle_ledger = (**completion).m_physical_ledger;
        m_released_boundary.m_device_owner_id = (**completion).m_device_owner_id;
        m_numerical_occupancy.reset();
        m_terrain_revision = m_matter->m_identity.m_terrain_revision;
        m_last_coverage_revision = m_terrain_revision;
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, runtime.bindWorldBoundary(m_released_boundary));
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, (**completion).m_execution.m_transport_error);
        return true;
    }

    Expected<bool> ColonyDriver::advanceResumeMatter(MatterRuntime &runtime) {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyMatter,
            not m_matter_terminal ? std::error_code{} : std::make_error_code(std::errc::operation_not_permitted));

        const bool released = m_cpu_particles_current and
                              not m_update and
                              not m_edit and
                              m_snapshot_phase == ESnapshotPhase::idle;
        if (not m_matter or m_matter_runtime != nullptr or (not m_matter_request and not released)) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, std::errc::operation_not_permitted);
        }

        m_preparing_runtime = &runtime;
        auto completion = advanceMatterRequest(
            runtime, EMatterOperation::resume, [&] { return runtime.beginResumeWorld(m_matter->m_identity); });
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, completion);
        if (not *completion) {
            return false;
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, (**completion).m_execution.m_operation_error);

        // Publication/validation already ran. Settle CPU attachment before
        // reporting an independent terminal transport failure.
        m_matter_runtime = &runtime;
        m_preparing_runtime = nullptr;
        const auto presentation_world = m_particle_view ? std::optional{m_particle_view->m_world} : std::nullopt;
        m_particle_view = (**completion).m_view;
        if (m_particle_view and presentation_world) {
            m_particle_view->m_world = *presentation_world;
        }

        PPR_ASSERT(m_particle_view.has_value());
        m_particle_view->m_joint_tick = m_tick_count;
        m_particle_ledger = (**completion).m_physical_ledger;
        m_released_boundary.m_device_owner_id = (**completion).m_device_owner_id;
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, runtime.bindWorldBoundary(m_released_boundary));
        // A resumed owner re-evaluates its verdict from the committed rows.
        clearMatterStall();
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, (**completion).m_execution.m_transport_error);
        return true;
    }

    Expected<bool> ColonyDriver::advanceDetachMatter() {
        if (m_matter_runtime and m_update) {
            m_matter_runtime->revokeReleasedScene(m_update->m_ticket);
        }

        if (m_matter_terminal) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                ColonyMatter, not matterDeviceOwned() and not m_matter_request and not m_matter_pending
                                  ? std::error_code{}
                                  : std::make_error_code(std::errc::operation_not_permitted));
            return true;
        }

        if (m_occupancy_query and not m_service_door) {
            const auto settled = advanceOccupancyQuery(true);
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, settled);
            if (not *settled) {
                return false;
            }
        }

        // Complete the already-mutated prefix. No newly admitted tick or tool
        // work may cross this state-preserving ownership boundary.
        if (m_matter_pending) {
            auto finished = finishMatterPhysics();
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, finished);
            if (not *finished) {
                return false;
            }

        }

        if (m_service_door) {
            if ((m_update and m_update->m_phase != EUpdatePhase::preflight) or m_service_door->m_committed) {
                const u64 revision = m_service_door->m_revision;
                const auto committed = advanceServiceDoor(revision);
                PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, committed);
                if (not *committed) {
                    return false;
                }

                PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, finishServiceDoor(revision));
            } else {
                auto canceled = cancelServiceDoor(m_service_door->m_revision);
                PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, canceled);
                if (not *canceled) {
                    return false;
                }
            }
        }

        if (m_edit) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, advanceEdit());
            if (m_edit) {
                return false;
            }
        }

        // A preparation or irreversible attachment already accepted must first
        // acknowledge against the original owner before any cancellation.
        if (m_preparing_runtime and m_matter_request and m_matter_operation != EMatterOperation::cancel) {
            auto *const runtime = m_preparing_runtime;
            Expected<bool> settled = m_matter_operation == EMatterOperation::prepare  ? advancePrepareMatter(*runtime)
                                     : m_matter_operation == EMatterOperation::attach ? advanceAttachMatter(*runtime)
                                                                                      : advanceResumeMatter(*runtime);
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, settled);
            if (not *settled) {
                return false;
            }
        }

        if (m_preparing_runtime) {
            auto &runtime = *m_preparing_runtime;
            auto completion = advanceMatterRequest(
                runtime, EMatterOperation::cancel, [&] { return runtime.beginCancelWorld(); });
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, completion);
            if (not *completion) {
                return false;
            }

            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, (**completion).m_execution.m_operation_error);
            m_preparing_runtime = nullptr;
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, (**completion).m_execution.m_transport_error);
        }

        if (m_matter_runtime != nullptr) {
            const auto captured = advanceMatterSnapshot();
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, captured);
            if (not *captured) {
                return false;
            }
        }

        if (not m_capture_awake_valid and m_physics_ready) {
            m_capture_awake.clear();
            for (const auto &body: m_bodies) {
                const auto awake = m_scene.isAwake(body.m_handle);
                PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, awake);
                m_capture_awake.emplace_back(body.m_entity, *awake);
            }

            m_capture_awake_valid = true;
        }

        // Detaching retires the verdict with the owner it was evaluated against.
        m_matter_stalled = false;
        if (m_matter_runtime != nullptr) {
            m_matter_runtime->clearStall();
            m_matter_runtime->retireWorldBoundary(m_released_boundary);
        }

        m_matter_runtime = nullptr;
        return true;
    }

    Expected<bool> ColonyDriver::advanceTerminalDetachMatter(std::error_code &first_error) {
        m_stopping = true;
        m_radial_force = {};
        m_pending_particle_tool.reset();
        if (m_matter_runtime and m_update) {
            m_matter_runtime->revokeReleasedScene(m_update->m_ticket);
        }

        // Stop closes admission first. A healthy writer that already changed
        // the world owns its numerical installation and rigid continuation.
        if (m_occupancy_query and m_matter_request) {
            PPR_RETAIN_ERROR_ON_FAIL(ColonyMatter, first_error, m_matter_runtime->cancel(*m_matter_request));
        }

        if (not m_matter_terminal and m_matter_pending) {
            const auto finished = finishMatterPhysics();
            if (not finished) {
                PPR_RETAIN_ERROR_ON_FAIL(ColonyMatter, first_error, finished.error());
            } else if (not *finished) {
                return false;
            }
        }

        if (not m_matter_terminal and m_edit and m_update and m_update->m_phase != EUpdatePhase::preflight) {
            PPR_RETAIN_ERROR_ON_FAIL(ColonyMatter, first_error, advanceEdit());
            if (m_edit and not m_matter_terminal) {
                return false;
            }
        }

        // The snapshot owns both its worker and the runtime freeze. Generic
        // terminal discard only settles writers and cannot release either.
        if (m_snapshot_phase != ESnapshotPhase::idle) {
            const auto drained = advanceMatterSnapshot();
            if (not drained) {
                PPR_RETAIN_ERROR_ON_FAIL(ColonyMatter, first_error, drained.error());
                PPR_RETURN_UNEXPECTED_ON_FAIL(
                    ColonyMatter, m_snapshot_phase == ESnapshotPhase::idle ? std::error_code{} : drained.error());
            } else if (not *drained) {
                return false;
            }
        }

        m_matter_terminal = true;
        PPR_RETAIN_ERROR_ON_FAIL(ColonyMatter, first_error, m_step_error);

        if (m_coupling_open) {
            const physics::ParticleCouplingEpoch epoch{
                m_world_generation, m_tick_count, m_update->m_numerical_source.m_terrain_revision};
            const auto cancelled = m_scene.cancelParticleCoupling(epoch);
            PPR_RETAIN_ERROR_ON_FAIL(ColonyMatter, first_error, cancelled);
            m_coupling_open = false;
        }

        // A retained request must settle on its exact original owner, including
        // publication callbacks already admitted before terminal admission stopped.
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyMatter, not m_preparing_runtime or not m_matter_runtime or m_preparing_runtime == m_matter_runtime
                              ? std::error_code{}
                              : std::make_error_code(std::errc::state_not_recoverable));
        auto *const runtime = m_preparing_runtime ? m_preparing_runtime : m_matter_runtime;
        if (not runtime) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                ColonyMatter, not m_matter_request and not m_matter_pending
                                  ? std::error_code{}
                                  : std::make_error_code(std::errc::state_not_recoverable));
            m_edit.reset();
            m_update.reset();
            return true;
        }

        const auto failure = runtime->failure();
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, failure);
        PPR_RETAIN_ERROR_ON_FAIL(ColonyMatter, first_error, failure->m_cause);

        if (m_matter_request and m_matter_operation != EMatterOperation::terminal_discard) {
            auto completion = runtime->advance(*m_matter_request);
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, completion);
            if (not *completion) {
                return false;
            }

            const auto &execution = (**completion).m_execution;
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                ColonyMatter,
                execution.m_ran ? std::error_code{} : std::make_error_code(std::errc::operation_canceled));
            PPR_RETAIN_ERROR_ON_FAIL(ColonyMatter, first_error, execution.m_operation_error);
            PPR_RETAIN_ERROR_ON_FAIL(ColonyMatter, first_error, execution.m_transport_error);
            m_matter_request.reset();
            m_matter_operation = EMatterOperation::idle;
        }

        if (not m_matter_request) {
            auto request = runtime->beginDiscard();
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, request);
            m_matter_request = *request;
            m_matter_operation = EMatterOperation::terminal_discard;
        }

        auto completion = runtime->advance(*m_matter_request);
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, completion);
        if (not *completion) {
            return false;
        }

        const auto &execution = (**completion).m_execution;
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyMatter, execution.m_ran ? std::error_code{} : std::make_error_code(std::errc::operation_canceled));
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, execution.m_operation_error);
        PPR_RETAIN_ERROR_ON_FAIL(ColonyMatter, first_error, execution.m_transport_error);

        // Only successful drain/discard plus its matching acknowledgement release
        // readers and publication state. The abandoned Scene never commits/steps.
        m_edit.reset();
        m_matter_request.reset();
        m_matter_operation = EMatterOperation::idle;
        m_occupancy_query.reset();
        runtime->retireWorldBoundary(m_released_boundary);
        m_update.reset();
        m_matter_bodies.clear();
        m_particle_view.reset();
        m_particle_ledger.reset();
        m_matter_pending = false;
        m_matter_stalled = false;
        m_held_slices = 0u;
        m_pending_single_steps = 0u;
        m_preparing_runtime = nullptr;
        m_matter_runtime = nullptr;
        return true;
    }

    bool ColonyDriver::matterServicePending() const noexcept {
        return m_matter_request.has_value() or
               (m_update and m_update->m_phase == EUpdatePhase::preflight and not m_service_door) or
               m_matter_pending or
               (m_pending_particle_tool and not m_held_errand_tail) or
               m_snapshot_phase != ESnapshotPhase::idle;
    }

    bool ColonyDriver::matterAttachmentPending() const noexcept {
        return m_matter_operation == EMatterOperation::attach;
    }

    bool ColonyDriver::matterDeviceOwned() const noexcept {
        return m_matter_runtime != nullptr or m_preparing_runtime != nullptr;
    }

    std::error_code ColonyDriver::prepareMatter(MatterRuntime &runtime) {
        const auto ready = advancePrepareMatter(runtime);
        PPR_RETURN_ERROR_ON_FAIL(ColonyMatter, ready);
        if (not *ready) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyMatter, std::errc::operation_in_progress);
        }

        return {};
    }

    std::error_code ColonyDriver::attachMatter(MatterRuntime &runtime) {
        const auto ready = advanceAttachMatter(runtime);
        PPR_RETURN_ERROR_ON_FAIL(ColonyMatter, ready);
        if (not *ready) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyMatter, std::errc::operation_in_progress);
        }

        return {};
    }

    std::error_code ColonyDriver::resumeMatter(MatterRuntime &runtime) {
        const auto ready = advanceResumeMatter(runtime);
        PPR_RETURN_ERROR_ON_FAIL(ColonyMatter, ready);
        if (not *ready) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyMatter, std::errc::operation_in_progress);
        }

        return {};
    }

    std::error_code ColonyDriver::detachMatter() {
        const auto ready = advanceDetachMatter();
        PPR_RETURN_ERROR_ON_FAIL(ColonyMatter, ready);
        if (not *ready) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyMatter, std::errc::operation_in_progress);
        }

        return {};
    }

    bool ColonyDriver::matterAttached() const noexcept {
        return m_matter_runtime != nullptr;
    }

    bool ColonyDriver::physicsPending() const noexcept {
        return m_matter_pending;
    }

    bool ColonyDriver::admitsElapsed() const noexcept {
        return not m_matter_terminal and
               not m_stopping and
               not m_update and
               m_timestep.has_value() and
               not m_paused and
               not m_edit and
               (not m_pending_particle_tool or m_held_errand_tail) and
               not m_matter_pending and
               // A frozen verdict leaves the committed rows unchanged, so the
               // identical tick would reproduce it. Only a state mutation may
               // release the stall and submit again.
               not m_matter_stalled and
               m_snapshot_phase == ESnapshotPhase::idle and
               m_held_slices == 0u and
               m_pending_single_steps == 0u;
    }

    bool ColonyDriver::matterStalled() const noexcept {
        return m_matter_stalled;
    }

    u32 ColonyDriver::matterStallCount() const noexcept {
        return m_matter_runtime != nullptr ? m_matter_runtime->stallCount() : 0u;
    }

    void ColonyDriver::clearMatterStall() {
        if (not m_matter_stalled) {
            return;
        }

        m_matter_stalled = false;
        if (m_matter_runtime != nullptr) {
            m_matter_runtime->clearStall();
        }
    }

    const MatterState *ColonyDriver::matterState() const noexcept {
        return presentationBoundary() and m_matter and m_cpu_particles_current ? &*m_matter : nullptr;
    }

    std::optional<GridParticleGpuView> ColonyDriver::particleView() const noexcept {
        return presentationBoundary() ? m_particle_view : std::nullopt;
    }

    std::shared_ptr<const MatterPhysicalLedger> ColonyDriver::particlePhysicalLedger() const noexcept {
        return presentationBoundary() and m_particle_view ? m_particle_ledger : nullptr;
    }

    void ColonyDriver::bindParticlePresentation(const GridWorldIdentity world) noexcept {
        if (presentationBoundary() and m_particle_view) {
            m_particle_view->m_world = world;
        }
    }

    bool ColonyDriver::particleSnapshotCurrent() const noexcept {
        return m_cpu_particles_current;
    }

    u64 ColonyDriver::particleSnapshotTick() const noexcept {
        return m_cpu_particles_current ? m_tick_count : m_snapshot_tick;
    }

    Expected<MatterState> ColonyDriver::captureMatterState() const {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyMatter,
            not m_matter_terminal ? std::error_code{} : std::make_error_code(std::errc::operation_not_permitted));

        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyMatter, m_cpu_particles_current ? std::error_code{}
                                                  : std::make_error_code(std::errc::resource_unavailable_try_again));

        if (m_matter)
            return *m_matter;

        auto particles = captureParticles();
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, particles);

        auto initialized = makeMatterState(
            *particles, 1.0 / cellsPerMetre(), referenceThicknessMetres(), kGravityY, worldGeneration(), grid().edge(),
            contentCatalog());
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, initialized);
        initialized->m_identity.m_terrain_revision = m_terrain_revision;
        return initialized;
    }

    std::error_code ColonyDriver::takeEditRejection() noexcept {
        return std::exchange(m_edit_rejection, std::error_code{});
    }

    // ------------------------------------------------------------------
    // exact joint-tick demand snapshots
    // ------------------------------------------------------------------

    Expected<bool> ColonyDriver::advanceMatterSnapshot(ParallelScheduler *const workers) {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyMatter,
            not m_matter_terminal ? std::error_code{} : std::make_error_code(std::errc::operation_not_permitted));

        if (workers != nullptr) {
            m_snapshot_workers = workers;
        }

        if (m_snapshot_phase == ESnapshotPhase::idle) {
            if (m_cpu_particles_current) {
                m_snapshot_tick = m_tick_count;
                return true;
            }

            PPR_RETURN_UNEXPECTED_ON_FAIL(
                ColonyMatter, m_matter_runtime != nullptr and
                                      m_snapshot_workers != nullptr and
                                      not m_matter_pending and
                                      not m_edit and
                                      not m_matter_request
                                  ? std::error_code{}
                                  : std::make_error_code(std::errc::device_or_resource_busy));

            m_snapshot_error = {};
            m_snapshot_phase = ESnapshotPhase::begin;
        }

        if (m_snapshot_phase == ESnapshotPhase::begin or m_snapshot_phase == ESnapshotPhase::poll) {
            const bool begin = m_snapshot_phase == ESnapshotPhase::begin;
            auto completion = advanceMatterRequest(
                *m_matter_runtime, begin ? EMatterOperation::snapshot_begin : EMatterOperation::snapshot_poll, [&] {
                    return begin ? m_matter_runtime->beginSnapshot(m_matter->m_identity)
                                 : m_matter_runtime->beginPollSnapshot(m_matter->m_identity);
                });
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, completion);
            if (not *completion) {
                return false;
            }

            // A failed admitted copy still owns its source. Release that freeze
            // through the same lane before exposing the first terminal error.
            PPR_RETAIN_ERROR_ON_FAIL(ColonyMatter, m_snapshot_error, (**completion).m_execution.m_operation_error);
            PPR_RETAIN_ERROR_ON_FAIL(ColonyMatter, m_snapshot_error, (**completion).m_execution.m_transport_error);
            if (m_snapshot_error or m_stopping) {
                m_snapshot_phase = ESnapshotPhase::end;
            } else if (begin) {
                m_snapshot_phase = ESnapshotPhase::poll;
                return false;
            } else if (not (**completion).m_readback) {
                return false;
            } else {
                m_snapshot_work = std::make_shared<DemandSnapshot>();
                m_snapshot_work->m_matter = *m_matter;
                m_snapshot_work->m_matter.m_particles = std::move((**completion).m_readback->m_particles);
                m_snapshot_phase = ESnapshotPhase::reconstruct;
            }
        }

        // An admitted reconstruction must settle before releasing its source.
        // During teardown never enqueue a new worker just to discard its result.
        if (m_stopping and m_snapshot_phase == ESnapshotPhase::reconstruct and not m_snapshot_task.valid()) {
            m_snapshot_phase = ESnapshotPhase::end;
        }

        if (m_snapshot_phase == ESnapshotPhase::reconstruct) {
            if (not m_snapshot_task.valid()) {
                const auto work = m_snapshot_work;
                Array<sim::GenerationMaterial> materials;
                if (const auto *const prepared = preparedWorld()) {
                    const auto &source = prepared->generated().m_plan.recipe().m_materials;
                    materials.assign(source.begin(), source.end());
                }

                auto task = m_snapshot_workers->schedule(
                    [work, materials = std::move(materials)](const IContext &context) -> Expected<DemandSnapshot> {
                        const hal::ProfileScope scope{"Colony.Matter.Snapshot.Reconstruct"};
                        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, context.error());

                        auto &source = work->m_matter;
                        PPR_RETURN_UNEXPECTED_ON_FAIL(
                            ColonyMatter, source.m_particles.size() == source.m_records.size()
                                              ? std::error_code{}
                                              : std::make_error_code(std::errc::invalid_argument));

                        for (std::size_t row = 0u; row < source.m_records.size(); ++row) {
                            source.m_records[row].m_x_m = (static_cast<double>(source.m_particles[row].m_position_x) -
                                                              static_cast<double>(kMatterOrigin)) *
                                                          source.m_cell_metres;
                            source.m_records[row].m_y_m = (static_cast<double>(source.m_particles[row].m_position_y) -
                                                              static_cast<double>(kMatterOrigin)) *
                                                          source.m_cell_metres;
                        }

                        PPR_RETURN_UNEXPECTED_ON_FAIL(
                            ColonyMatter,
                            validateMatterState(
                                source, materials, source.m_cell_metres, source.m_thickness_metres, kGravityY));

                        auto particles = captureMovingMatter(source, source.m_particles);
                        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, particles);

                        PPR_RETURN_UNEXPECTED_ON_FAIL(
                            ColonyMatter, work->m_particles.restoreMoving(
                                              *particles, materials, source.m_cell_metres, source.m_thickness_metres,
                                              source.m_world_edge));

                        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, context.error());
                        return std::move(*work);
                    },
                    std::nullopt, ParallelScheduler::drop_if_full);
                if (not task and task.error() == make_error_code(RawChannel::error_full)) {
                    return false;
                }

                if (not task) {
                    m_snapshot_error = task.error();
                    m_snapshot_phase = ESnapshotPhase::end;
                } else {
                    m_snapshot_task = std::move(*task);
                }
            }

            if (m_snapshot_task.valid()) {
                if (m_snapshot_task.wait_for(std::chrono::seconds{0}) != std::future_status::ready) {
                    return false;
                }

                auto reconstructed = m_snapshot_task.get();
                if (reconstructed) {
                    m_snapshot_ready = std::move(*reconstructed);
                } else {
                    m_snapshot_error = reconstructed.error();
                }

                m_snapshot_work.reset();
                m_snapshot_phase = ESnapshotPhase::end;
            }
        }

        auto completion = advanceMatterRequest(*m_matter_runtime, EMatterOperation::snapshot_end, [&] {
            return m_matter_runtime->beginEndSnapshot(m_matter->m_identity);
        });
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, completion);
        if (not *completion) {
            return false;
        }

        PPR_RETAIN_ERROR_ON_FAIL(ColonyMatter, m_snapshot_error, (**completion).m_execution.m_operation_error);
        PPR_RETAIN_ERROR_ON_FAIL(ColonyMatter, m_snapshot_error, (**completion).m_execution.m_transport_error);
        m_snapshot_phase = ESnapshotPhase::idle;
        m_snapshot_work.reset();
        if (m_snapshot_error) {
            m_snapshot_ready.reset();
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, std::exchange(m_snapshot_error, std::error_code{}));
        }

        if (m_stopping) {
            m_snapshot_ready.reset();
            return true;
        }

        PPR_ASSERT(m_snapshot_ready.has_value());
        m_matter = std::move(m_snapshot_ready->m_matter);
        m_colony.particles() = std::move(m_snapshot_ready->m_particles);
        m_snapshot_ready.reset();
        m_cpu_particles_current = true;
        m_snapshot_tick = m_tick_count;
        return true;
    }

    // ------------------------------------------------------------------
    // world operation admission and settlement
    // ------------------------------------------------------------------

    Expected<bool> ColonyDriver::advanceOccupancyQuery(const bool cancel) {
        PPR_ASSERT(m_update and m_occupancy_query and m_matter_request and m_matter_runtime);
        auto &runtime = *m_matter_runtime;
        if (cancel) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, runtime.cancel(*m_matter_request));
        }

        auto completion = runtime.advance(*m_matter_request);
        if (not completion) {
            m_update->m_phase = EUpdatePhase::terminal;
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, failUpdate(completion.error()));
        }
        if (not *completion) {
            return false;
        }

        const auto query = *m_occupancy_query;
        m_occupancy_query.reset();
        m_matter_request.reset();
        m_matter_operation = EMatterOperation::idle;

        auto &result = **completion;
        m_occupancy_stats.m_transport_time += result.m_occupancy_transport_time;
        m_occupancy_stats.m_fence_time += result.m_occupancy_fence_time;
        std::error_code error = result.m_execution.m_operation_error;
        PPR_RETAIN_ERROR_ON_FAIL(ColonyMatter, error, result.m_execution.m_transport_error);
        if (not error and (not result.m_execution.m_ran or result.m_update_ticket != m_update->m_ticket)) {
            error = std::make_error_code(std::errc::state_not_recoverable);
        }

        if (not cancel and
            not error and
            (not result.m_occupancy or
                result.m_occupancy->m_source != query.m_source or
                result.m_occupancy->m_query_sequence != query.m_sequence or
                query.m_source != occupancySource())) {
            error = std::make_error_code(std::errc::invalid_argument);
        }

        if (error and result.m_quarantined) {
            m_update->m_phase = EUpdatePhase::terminal;
        }
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, failUpdate(error));

        if (cancel) {
            m_update.reset();
            return true;
        }

        m_numerical_occupancy = std::move(result.m_occupancy);
        return true;
    }

    std::error_code ColonyDriver::admitUpdate(const EUpdateMode mode) {
        PPR_RETURN_ERROR_ON_FAIL(
            ColonyMatter, not m_update and not m_matter_terminal and not m_stopping
                              ? std::error_code{}
                              : std::make_error_code(std::errc::operation_not_permitted));
        PPR_RETURN_ERROR_ON_FAIL(
            ColonyMatter, m_update_sequence != std::numeric_limits<u64>::max()
                              ? std::error_code{}
                              : std::make_error_code(std::errc::value_too_large));

        m_update.emplace(
            WorldUpdateRecord{
                .m_ticket = {m_released_boundary, ++m_update_sequence},
                .m_numerical_source = m_matter ? m_matter->m_identity : MatterIdentity{},
                .m_source_tick = m_tick_count,
                .m_mode = mode,
                .m_single_step = mode == EUpdateMode::tick and m_pending_single_steps != 0u,
                .m_paused_edit = mode == EUpdateMode::edit_only and m_paused,
            });
        return {};
    }

    std::error_code ColonyDriver::sealUpdate() {
        PPR_ASSERT(m_update and m_update->m_phase == EUpdatePhase::preflight);
        if (m_matter_runtime) {
            PPR_RETURN_ERROR_ON_FAIL(
                ColonyMatter,
                m_matter_runtime->sealWorldBoundary(m_update->m_ticket, m_update->m_mode == EUpdateMode::tick));
        }

        m_update->m_phase = EUpdatePhase::writer;
        return {};
    }

    std::error_code ColonyDriver::releaseUpdate() {
        PPR_ASSERT(m_update and m_update->m_phase == EUpdatePhase::installed);
        const auto ticket = m_update->m_ticket;
        if (m_matter_runtime) {
            const auto released = m_matter_runtime->releaseWorldBoundary(ticket);
            PPR_RETURN_ERROR_ON_FAIL(ColonyMatter, failUpdate(released));
        }

        m_released_boundary.m_released_sequence = ticket.m_sequence;
        m_released_boundary.m_phase = EWorldBoundaryPhase::released;
        m_update.reset();
        return {};
    }

    std::error_code ColonyDriver::failUpdate(const std::error_code error) {
        if (error and m_update) {
            if (m_update->m_phase == EUpdatePhase::preflight) {
                m_edit.reset();
                m_update.reset();
            } else {
                m_update->m_phase = EUpdatePhase::terminal;
                m_matter_terminal = true;
                if (m_matter_runtime) {
                    m_matter_runtime->revokeReleasedScene(m_update->m_ticket);
                }

                PPR_RETAIN_ERROR_ON_FAIL(ColonyMatter, m_step_error, error);
            }
        }

        return error;
    }

    std::error_code ColonyDriver::finishTick() {
        PPR_ASSERT(m_update and m_update->m_mode == EUpdateMode::tick and m_held_slices != 0u);

        m_resume_edit_tick = false;
        --m_held_slices;
        ++m_tick_count;
        if (m_update->m_single_step) {
            PPR_ASSERT(m_pending_single_steps != 0u);
            --m_pending_single_steps;
        }

        m_counts = pP::colony::pathCounts(m_registry);
        m_errands = liveErrandCount(m_registry);
        refreshAgents();

        m_update->m_phase = EUpdatePhase::installed;
        return releaseUpdate();
    }

    // ------------------------------------------------------------------
    // resident writer settlement
    // ------------------------------------------------------------------

    Expected<std::optional<MatterCompletion>> ColonyDriver::pollWorldWriter() {
        PPR_ASSERT(m_update and m_update->m_phase == EUpdatePhase::pending and m_matter_request);
        const bool tick = m_update->m_mode == EUpdateMode::tick;
        PPR_ASSERT(m_matter_operation == (tick ? EMatterOperation::tick : EMatterOperation::edit));

        auto completion = m_matter_runtime->advance(*m_matter_request);
        if (not completion) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, failUpdate(completion.error()));
        }

        if (not *completion) {
            return completion;
        }

        m_matter_request.reset();
        m_matter_operation = EMatterOperation::idle;
        auto &installed = **completion;
        const bool matched = installed.m_execution.m_ran and installed.m_update_ticket == m_update->m_ticket;
        if (not tick and
            matched and
            not installed.m_execution.m_transport_error and
            not installed.m_quarantined and
            installed.m_execution.m_operation_error == std::errc::device_or_resource_busy) {
            // Only a refused edit can reuse the sealed ticket and prepared slab.
            if (m_edit->m_extend_occupancy) {
                m_numerical_occupancy = std::move(installed.m_occupancy);
                PPR_ASSERT(m_numerical_occupancy and m_numerical_occupancy->m_source == occupancySource());
            }

            m_update->m_phase = EUpdatePhase::writer;
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, installed.m_execution.m_operation_error);
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, failUpdate(installed.m_execution.m_operation_error));
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, failUpdate(installed.m_execution.m_transport_error));
        if (tick and installed.m_stall) {
            m_matter_stalled = true;
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                ColonyMatter, failUpdate(std::make_error_code(std::errc::result_out_of_range)));
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyMatter, failUpdate(
                              matched and
                                      installed.m_readback and
                                      installed.m_readback->m_source == m_update->m_numerical_source and
                                      installed.m_view
                                  ? std::error_code{}
                                  : std::make_error_code(std::errc::state_not_recoverable)));

        return completion;
    }

    void ColonyDriver::installParticleView(MatterCompletion &installed, const u64 joint_tick) {
        if (m_particle_view) {
            installed.m_view->m_world = m_particle_view->m_world;
        }

        installed.m_view->m_joint_tick = joint_tick;
        m_particle_view = std::move(installed.m_view);
        m_particle_ledger = std::move(installed.m_physical_ledger);
        m_initial_matter_baseline_valid = false;
    }

    Expected<bool> ColonyDriver::finishMatterPhysics() {
        const hal::ProfileScope scope{"Colony.Matter.Complete"};
        PPR_ASSERT(m_update and m_update->m_mode == EUpdateMode::tick);
        auto completion = pollWorldWriter();
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, completion);
        if (not *completion) {
            return false;
        }

        m_update->m_phase = EUpdatePhase::installed;
        for (const auto &body: m_matter_bodies) {
            const auto current = m_scene.state(body.m_handle);
            if (not current or *current != body.m_state) {
                PPR_RETURN_UNEXPECTED_ON_FAIL(
                    ColonyMatter, failUpdate(std::make_error_code(std::errc::state_not_recoverable)));
            }
        }

        const physics::ParticleCouplingEpoch epoch{
            m_world_generation, m_tick_count, m_update->m_numerical_source.m_terrain_revision};
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, failUpdate(m_scene.validateParticleImpulses(epoch, {})));
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, failUpdate(m_scene.commitParticleCoupling(epoch)));
        m_coupling_open = false;

        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, failUpdate(m_scene.step()));
        mirrorBodyStates();
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, failUpdate(m_step_error));

        ++m_matter->m_identity.m_publication;
        ++m_particle_ticks;
        if (m_matter->m_profile.m_particle_count != 0u) {
            ++m_particle_epoch;
            m_numerical_occupancy.reset();
            m_cpu_occupancy_eligible = false;
        }

        installParticleView(**completion, m_tick_count + 1u);

        // A checked zero moving inventory has no dynamic coordinates to become
        // stale; unsimulated gas remains exact without any particle readback.
        m_cpu_particles_current = m_matter->m_profile.m_particle_count == 0u;
        if (m_cpu_particles_current) {
            m_snapshot_tick = m_tick_count + 1u;
        }
        m_capture_awake_valid = false;
        // Release the old demand snapshot once. Ordinary resident ticks retain
        // immutable inventory metadata and perform no particle traversal.
        m_matter->m_particles = {};
        m_matter_pending = false;
        m_matter_bodies.clear();
        // A published tick proves the verdict changed, so any freeze ends here.
        clearMatterStall();
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyMatter, finishTick());
        return true;
    }
}
