module;
#include "pP/Macros.h"
#include "pP/UnitTest.h"
#include <cstdio>
#include <slang.h>

module game.tests;

import engine.asset;
import engine.core;
import engine.math;
import engine.sim;
import engine.app;
import engine.image;
import engine.matter;
import engine.physics;
import engine.shader;
import engine.rhi;
import game.colony.matter;
import game.colony.metric;
import game.colony.agents;
import game.colony.buildings;
import game.colony.pathfinding;
import game.colony.checkpoint;
import game.colony.content;
import game.colony.driver;
import game.colony.tools;
import game.colony.digtool;
import game.colony.worldgen;
import game.colony.sim_packet;
import game.application;
import game.colony.panel;
import game.ui.model;
import std;

#include "Checkpoint.Tests.Support.h"

namespace pP::game::tests::detail::checkpoint {
    // ------------------------------------------------------------------
    // attached GPU edit and cold restore continuation
    // ------------------------------------------------------------------

    class GpuOwner {
        decltype(IShaderService::get()) m_shaders{IShaderService::get()};
        decltype(IRhiService::get()) m_rhi{IRhiService::get()};
        rhi::ComPtr<rhi::ICommandQueue> m_queue;
        std::shared_ptr<const ContentCatalog> m_catalog;
        std::optional<WorldCheckpoint> m_before_admission;

        void rememberAdmission() {
            const auto before = captureWorldCheckpoint(*m_driver, m_driver->preparedWorld()->generated());
            PPR_TEST_ASSERT(before.has_value());

            m_before_admission = *before;
        }

    public:
        void reportFailure(const std::error_code error, const char *const operation) {
            if (not error or m_failure_reported)
                return;

            m_failure_reported = true;

            // Failure-only evidence precedes all fixture teardown. These are
            // reported fields, not a chronological stage or failed intermediates.
            const auto reported = m_runtime.failure();
            std::fprintf(
                stderr,
                "[checkpoint-gpu-failure] operation=%s error=%s:%d raw_claim=unavailable predicted_rows=unavailable failed_candidate=unavailable\n",
                operation, error.category().name(), error.value());
            if (reported) {
                std::fprintf(
                    stderr,
                    "[checkpoint-gpu-reported] cause=%s:%d flags=%08x node=%08x field=%08x particle=%08x body=%08x\n",
                    reported->m_cause.category().name(), reported->m_cause.value(),
                    static_cast<unsigned>(reported->m_flags), static_cast<unsigned>(reported->m_node),
                    static_cast<unsigned>(reported->m_field), static_cast<unsigned>(reported->m_particle),
                    static_cast<unsigned>(reported->m_body));
            } else {
                std::fprintf(
                    stderr, "[checkpoint-gpu-reported] accessor_error=%s:%d\n", reported.error().category().name(),
                    reported.error().value());
            }

            if (m_before_admission) {
                const auto &before = *m_before_admission;
                const auto &state = before.m_current_matter;
                std::fprintf(
                    stderr,
                    "[checkpoint-gpu-before-prefix] world=%llu publication=%llu terrain_revision=%llu tick=%llu next_id=%llu h=%.17g thickness=%.17g profile_words=",
                    static_cast<unsigned long long>(state.m_identity.m_world),
                    static_cast<unsigned long long>(state.m_identity.m_publication),
                    static_cast<unsigned long long>(state.m_identity.m_terrain_revision),
                    static_cast<unsigned long long>(before.m_tick), static_cast<unsigned long long>(state.m_next_id),
                    state.m_cell_metres, state.m_thickness_metres);
                for (const u32 word: std::bit_cast<std::array<u32, 16u>>(state.m_profile))
                    std::fprintf(stderr, "%08x ", static_cast<unsigned>(word));
                std::fprintf(stderr, "\n");

                for (std::size_t row = 0u; row < state.m_particles.size(); ++row) {
                    std::fprintf(
                        stderr, "[checkpoint-gpu-before-prefix-particle] id=%llu words=",
                        static_cast<unsigned long long>(state.m_records[row].m_id));
                    for (const u32 word: std::bit_cast<std::array<u32, 24u>>(state.m_particles[row]))
                        std::fprintf(stderr, "%08x ", static_cast<unsigned>(word));
                    std::fprintf(stderr, "\n");
                }

                // The current checkpoint includes exact physical ledger/gas, complete cells,
                // ECS body definitions/state, content identity and carried columns.
                // It is the before-prefix checkpoint, not a GPU candidate dump.
                const auto bytes = encodeWorldCheckpoint(before, *m_catalog);
                std::error_code artifact_error;
                const auto parent = std::filesystem::current_path(artifact_error);
                std::filesystem::path directory;
                if (bytes and not artifact_error) {
                    for (u32 ordinal = 0u; ordinal < 4096u; ++ordinal) {
                        auto candidate = parent / ("checkpoint-gpu-failure-" + std::to_string(ordinal));
                        if (std::filesystem::create_directory(candidate, artifact_error)) {
                            directory = std::move(candidate);
                            break;
                        }

                        if (artifact_error)
                            break;
                    }
                }

                if (not directory.empty()) {
                    std::ofstream stream{directory / "before-prefix-current.bin", std::ios::binary};
                    stream.write(
                        reinterpret_cast<const char *>(bytes->data()), static_cast<std::streamsize>(bytes->size()));
                    stream.close();
                    std::fprintf(
                        stderr,
                        "[checkpoint-gpu-artifact] fixture=checkpoint::Fixture path=%s bytes=%zu write_ok=%u terrain=before-prefix-current-cells bodies=before-prefix-current-ECS\n",
                        directory.string().c_str(), bytes->size(), static_cast<unsigned>(not stream.fail()));
                } else {
                    const auto cause = bytes ? artifact_error : bytes.error();
                    std::fprintf(
                        stderr, "[checkpoint-gpu-artifact] unavailable error=%s:%d directory_slots_exhausted=%u\n",
                        cause.category().name(), cause.value(), static_cast<unsigned>(bytes and not artifact_error));
                }
            }

            if (m_driver and m_driver->matterState() != nullptr) {
                const auto &published = *m_driver->matterState();
                std::fprintf(
                    stderr,
                    "[checkpoint-gpu-published] publication=%llu terrain_revision=%llu rows=%zu records=%zu gas=%zu next_id=%llu; "
                    "current published state, not a failed candidate or original intermediate; profile_words=",
                    static_cast<unsigned long long>(published.m_identity.m_publication),
                    static_cast<unsigned long long>(published.m_identity.m_terrain_revision),
                    published.m_particles.size(), published.m_records.size(), published.m_gas.size(),
                    static_cast<unsigned long long>(published.m_next_id));
                for (const u32 word: std::bit_cast<std::array<u32, 16u>>(published.m_profile))
                    std::fprintf(stderr, "%08x ", static_cast<unsigned>(word));
                std::fprintf(stderr, "\n");

                for (std::size_t row = 0u; row < published.m_particles.size(); ++row) {
                    const auto *const record = row < published.m_records.size() ? &published.m_records[row] : nullptr;
                    std::fprintf(
                        stderr, "[checkpoint-gpu-published-row] row=%zu id=%llu metadata_available=%u words=", row,
                        static_cast<unsigned long long>(record ? record->m_id : 0u),
                        static_cast<unsigned>(record != nullptr));
                    for (const u32 word: std::bit_cast<std::array<u32, 24u>>(published.m_particles[row]))
                        std::fprintf(stderr, "%08x ", static_cast<unsigned>(word));

                    std::fprintf(stderr, "\n");
                    if (record != nullptr) {
                        std::fprintf(
                            stderr,
                            "[checkpoint-gpu-published-ledger] row=%zu position_m=(%.17g,%.17g) V_m3=%.17g "
                            "mass_kg=%.17g temperature_K=%.17g density=%.17g material=%u phase=%u\n",
                            row, record->m_x_m, record->m_y_m, record->m_volume_m3, record->m_mass_kg,
                            record->m_temperature_k, record->m_bulk_density_kg_m3,
                            static_cast<unsigned>(record->m_material), static_cast<unsigned>(record->m_phase));
                    }
                }
            }

            const auto accounting = m_runtime.accounting();
            if (accounting) {
                std::fprintf(
                    stderr,
                    "[checkpoint-gpu-accounting] epoch=%llu dispatches=%llu device_bytes=%llu readback_capacity=%llu "
                    "last_readback=%llu particles=%u shapes=%u bodies=%u substeps=%u\n",
                    static_cast<unsigned long long>(accounting->m_epoch),
                    static_cast<unsigned long long>(accounting->m_dispatches),
                    static_cast<unsigned long long>(accounting->m_device_bytes),
                    static_cast<unsigned long long>(accounting->m_readback_capacity_bytes),
                    static_cast<unsigned long long>(accounting->m_last_readback_bytes),
                    static_cast<unsigned>(accounting->m_particle_count),
                    static_cast<unsigned>(accounting->m_shape_count), static_cast<unsigned>(accounting->m_body_count),
                    static_cast<unsigned>(accounting->m_substeps));
            } else {
                std::fprintf(
                    stderr, "[checkpoint-gpu-accounting] unavailable=%s:%d\n", accounting.error().category().name(),
                    accounting.error().value());
            }

            std::fflush(stderr);
        }

    public:
        // owned requests on the injected inline or dedicated lane:
        std::error_code completeOwned(Expected<MatterRequest> request) {
            PPR_RETURN_ERROR_ON_FAIL(CheckpointTests, request);

            for (;;) {
                auto completion = m_runtime.advance(*request);
                PPR_RETURN_ERROR_ON_FAIL(CheckpointTests, completion);
                if (not *completion) {
                    std::this_thread::yield();
                    continue;
                }

                PPR_TEST_ASSERT((**completion).m_execution.m_ran);
                PPR_RETURN_ERROR_ON_FAIL(CheckpointTests, (**completion).m_execution.m_operation_error);
                PPR_RETURN_ERROR_ON_FAIL(CheckpointTests, (**completion).m_execution.m_transport_error);
                return {};
            }
        }

    private:
        void requireSuccess(const std::error_code error, const char *const operation) {
            if (not error)
                return;

            reportFailure(error, operation);
            PPR_TEST_ASSERT(not error);
        }

    public:
        MatterRuntime m_runtime;
        std::unique_ptr<ColonyDriver> m_driver;

    private:
        // Borrowed execution dependency outlives inverse GPU fixture teardown.
        RenderLane *m_lane{};
        bool m_shaders_attempted{}, m_rhi_attempted{}, m_failure_reported{};

    public:
        ~GpuOwner() {
            if (m_driver) {
                for (;;) {
                    const auto detached = m_driver->advanceDetachMatter();
                    if (not detached) {
                        reportFailure(detached.error(), "advanceDetachMatter");
                    }

                    PPR_TEST_ASSERT(detached.has_value());
                    if (*detached) {
                        break;
                    }

                    std::this_thread::yield();
                }
            }

            const auto driver_error = m_driver ? m_driver->shutdown() : std::error_code{};
            const auto runtime_error = completeOwned(m_runtime.beginShutdown());
            if (runtime_error)
                hal::fatalExit("checkpoint-test-gpu-completion-unknown");

            // Solver fences prove execution; the queue must also retire its
            // retained command buffers before releasing the device dependency.
            std::error_code queue_error{};
            if (m_queue) {
                const hal::ProfileScope queue_wait{
                    "Checkpoint.GpuOwner.QueueRetirement", hal::profile_blocking_category};
                PPR_RETAIN_ERROR_ON_FAIL(CheckpointTests, queue_error, make_error_code(m_queue->waitOnHost()));
            }

            if (queue_error)
                hal::fatalExit("checkpoint-test-queue-completion-unknown");

            m_queue.setNull();

            const auto rhi_error = m_rhi_attempted ? m_rhi->shutdown() : std::error_code{};
            const auto shader_error = m_shaders_attempted ? m_shaders->shutdown() : std::error_code{};
            if (driver_error or rhi_error or shader_error)
                hal::fatalExit("checkpoint-test-dependent-cleanup-failure");
        }

        void initialize(RenderLane *const lane = nullptr, const bool validation = true) {
            m_lane = lane;

            m_shaders_attempted = true;
            PPR_TEST_ASSERT(not m_shaders->initialize());

            m_rhi->setCoreValidation(validation);
            m_rhi->setGpuAssistedValidation(validation);
            PPR_TEST_ASSERT(m_rhi->isCoreValidationEnabled() == validation);
            PPR_TEST_ASSERT(m_rhi->isGpuAssistedValidationEnabled() == validation);

#ifdef _WIN32
            constexpr auto backend = rhi::DeviceType::D3D12;
#else
            constexpr auto backend = rhi::DeviceType::Vulkan;
#endif

            m_rhi_attempted = true;
            PPR_TEST_ASSERT(not m_rhi->initialize(backend, *m_shaders));
            PPR_TEST_ASSERT(m_rhi->getDevice().getDeviceType() == backend);
            PPR_TEST_ASSERT(
                not make_error_code(m_rhi->getDevice().getQueue(rhi::QueueType::Graphics, m_queue.writeRef())));

            PPR_TEST_ASSERT(not completeOwned(m_runtime.beginInitialize(
                lane, m_rhi->getDevice(), *m_queue, *m_shaders, std::filesystem::current_path(),
                ITimerClock::steady())));
        }

        void admitPrepared(PreparedWorld prepared, const sim::GenerationExecution &execution) {
            m_catalog = prepared.catalogOwner();
            m_driver = std::make_unique<ColonyDriver>();
            const auto edge = prepared.grid().edge();
            PPR_TEST_ASSERT(
                not m_driver->initPrepared({.m_seed = 0x2aull, .m_world_edge = edge}, std::move(prepared), &execution));

            for (;;) {
                const auto ready = m_driver->advancePrepareMatter(m_runtime);
                PPR_TEST_ASSERT(ready.has_value());
                if (*ready)
                    break;

                std::this_thread::yield();
            }

            for (;;) {
                const auto ready = m_driver->advanceAttachMatter(m_runtime);
                PPR_TEST_ASSERT(ready.has_value());
                if (*ready)
                    break;

                std::this_thread::yield();
            }

            captureCurrent();
            rememberAdmission();
        }

        void initializeOccupancyReference(matter::GpuSolver &solver) {
            matter::GpuParameters profile{};
            // Only census dispatches run here; this bounded numerical domain
            // includes every scripted seam/coupon centre plus the matter origin.
            profile.m_grid_width = profile.m_grid_height = 256u;
            PPR_TEST_ASSERT(not solver.initialize(
                m_rhi->getDevice(), *m_queue, *m_shaders, std::filesystem::current_path(), profile));
        }

        rhi::IDevice &device() const noexcept {
            return m_rhi->getDevice();
        }

        void initializeTerrainObserver(::pP::Renderer &renderer, ::pP::GridPass &grid) {
            PPR_TEST_ASSERT(not renderer.initialize(*m_rhi));
            PPR_TEST_ASSERT(not grid.initialize(*m_rhi, *m_shaders, std::filesystem::current_path()));
        }

        // Identical gravity-loaded columns; report late height/speed, early speed,
        // normalized compression and physical density from committed GPU snapshots.
        std::array<double, 5u> liquidResponse(
            const matter::GpuMaterialProperties &row, const u32 fixed_point_multiplier = 10'000'000u) {
            matter::GpuParameters profile{};
            profile.m_grid_width = profile.m_grid_height = 32u;
            profile.m_gravity_strength = 0.3f;
            profile.m_fixed_point_multiplier = fixed_point_multiplier;
            matter::GpuSolver solver;
            PPR_TEST_ASSERT(not solver.initialize(
                m_rhi->getDevice(), *m_queue, *m_shaders, std::filesystem::current_path(), profile));
            PPR_DEFER {
                PPR_TEST_ASSERT(not solver.shutdown());
            };

            Array<matter::GpuParticle> particles;
            for (u32 y = 0u; y < 8u; ++y) {
                for (u32 x = 0u; x < 8u; ++x) {
                    matter::GpuParticle particle{};
                    particle.m_position_x = 12.25f + static_cast<float>(x) * 0.5f;
                    particle.m_position_y = 6.25f + static_cast<float>(y) * 0.5f;
                    particle.m_volume = 0.25f;
                    particle.m_mass = row.m_reference_density * particle.m_volume;
                    matter::initializeMaterialState(particle, row);
                    particles.push_back(particle);
                }
            }

            const std::array rows{row};
            const Array<u32> indices(particles.size(), 0u);
            PPR_TEST_ASSERT(not solver.prepareReplacement(
                particles, {}, solver.accounting().m_epoch, {}, matter::ETerrainUpdate::replace, {rows, indices}));
            solver.publishReplacement();

            std::array<double, 5u> metrics{};
            constexpr u32 ticks = 240u, window = 30u;
            for (u32 tick = 0u; tick < ticks; ++tick) {
                PPR_TEST_ASSERT(
                    not solver.submitResidentTick(solver.accounting().m_epoch, 8u, matter::kDefaultIterations));
                PPR_TEST_ASSERT(not solver.drain());
                const auto completed = solver.pollTick();
                PPR_TEST_ASSERT(completed and *completed);
                solver.publishTick();

                if (tick >= window and tick < ticks - window)
                    continue;

                PPR_TEST_ASSERT(not solver.beginSnapshot(solver.accounting().m_epoch));
                PPR_TEST_ASSERT(not solver.drain());
                const auto captured = solver.pollSnapshot();
                PPR_TEST_ASSERT(captured and captured->has_value());
                for (const auto &particle: (**captured).m_particles) {
                    const double speed = static_cast<double>(
                        std::hypot(particle.m_displacement_x, particle.m_displacement_y) / profile.m_delta_time);
                    const double weight = 1.0 / static_cast<double>(window * particles.size());
                    if (tick < window) {
                        metrics[2u] += speed * weight;
                    } else {
                        metrics[0u] += static_cast<double>(particle.m_position_y) * weight;
                        metrics[1u] += speed * weight;
                        metrics[3u] += static_cast<double>(particle.m_liquid_density) * weight;
                        // liquidDensity evolves multiplicatively with volume change (J).
                        metrics[4u] += static_cast<double>(row.m_reference_density / particle.m_liquid_density) *
                                       weight;
                    }
                }
            }

            for (const double value: metrics)
                PPR_TEST_ASSERT(std::isfinite(value));

            return metrics;
        }

        void restore(
            const std::shared_ptr<const ContentCatalog> &catalog, const WorldCheckpoint &checkpoint, const u64 world,
            std::shared_ptr<const ContentPresentation> presentation = {}) {
            if (m_driver)
                PPR_TEST_ASSERT(not m_driver->shutdown());

            auto restored = restoreWorldCheckpoint(catalog, checkpoint, world, {}, std::move(presentation));
            PPR_TEST_ASSERT(restored.has_value());
            m_driver = std::move(*restored);
            m_catalog = catalog;
            rememberAdmission();

            Array<std::array<u32, 24u>> words;
            words.reserve(m_driver->matterState()->m_particles.size());

            for (const auto &particle: m_driver->matterState()->m_particles)
                words.push_back(std::bit_cast<std::array<u32, 24u>>(particle));

            const auto identity = m_driver->matterState()->m_identity;

            for (;;) {
                const auto prepared = m_driver->advancePrepareMatter(m_runtime);
                PPR_TEST_ASSERT(prepared.has_value());
                if (*prepared) {
                    break;
                }

                std::this_thread::yield();
            }

            for (;;) {
                const auto attached = m_driver->advanceAttachMatter(m_runtime);
                PPR_TEST_ASSERT(attached.has_value());
                if (*attached) {
                    break;
                }

                std::this_thread::yield();
            }

            PPR_TEST_ASSERT(m_driver->matterState()->m_identity == identity);
            PPR_TEST_ASSERT(m_driver->matterState()->m_particles.size() == words.size());

            for (std::size_t row = 0u; row < words.size(); ++row)
                PPR_TEST_ASSERT(
                    std::bit_cast<std::array<u32, 24u>>(m_driver->matterState()->m_particles[row]) == words[row]);

            // Restored temperatures publish through the same packed metadata
            // path as the initial seed; compare the actual GPU words to the
            // authoritative restored records and gas.
            const auto view = m_driver->particleView();
            PPR_TEST_ASSERT(view and view->m_metadata and view->m_metadata->m_version > 0u);
            Array<GridParticleMetadataRow> published(view->m_metadata->m_count);
            PPR_TEST_ASSERT(not make_error_code(m_queue->waitOnHost()));
            // An empty restored world publishes a valid zero-row set; a
            // zero-byte read with a null destination is rejected by the device.
            if (not published.empty()) {
                PPR_TEST_ASSERT(not make_error_code(m_rhi->getDevice().readBuffer(
                    view->m_metadata->m_rows, 0u, published.size() * sizeof(GridParticleMetadataRow),
                    published.data())));
            }
            for (const auto &row: published) {
                const u64 id = u64{row.m_id_high} << 32u | row.m_id_low;
                const auto record = std::ranges::find_if(
                    m_driver->matterState()->m_records, [&](const auto &value) { return value.m_id == id; });
                const auto gas = std::ranges::find_if(
                    m_driver->matterState()->m_gas, [&](const auto &value) { return value.m_id == id; });
                const sim::MatterParticle *const source = record != m_driver->matterState()->m_records.end() ? &*record
                                                          : gas != m_driver->matterState()->m_gas.end()      ? &*gas
                                                                                                             : nullptr;
                PPR_TEST_ASSERT(source != nullptr);
                PPR_TEST_ASSERT(
                    row.m_material_temperature ==
                    *lighting::packCell(static_cast<u16>(source->m_material), source->m_temperature_k));
            }

            const auto accounting = m_runtime.accounting();
            PPR_TEST_ASSERT(accounting.has_value());
            std::fprintf(
                stderr,
                "[checkpoint-gpu] G=%u substeps=8 K=%u device_bytes=%llu readback_capacity=%llu owner=%zu/%zu\n",
                checkpoint.m_current_matter.m_profile.m_grid_width, checkpoint.m_current_matter.m_iterations,
                static_cast<unsigned long long>(accounting->m_device_bytes),
                static_cast<unsigned long long>(accounting->m_readback_capacity_bytes), sizeof(GpuOwner),
                alignof(GpuOwner));
        }

        void completeTick() {
            PPR_TEST_ASSERT(m_driver->physicsPending());
            drain();
            update(TimeSpan{});
            PPR_TEST_ASSERT(not m_driver->physicsPending());

            const auto accounting = m_runtime.accounting();
            PPR_TEST_ASSERT(accounting and accounting->m_last_readback_bytes == 24u);
            PPR_TEST_ASSERT(accounting->m_last_particle_upload_bytes == 0u);
            PPR_TEST_ASSERT(not m_driver->particleSnapshotCurrent() and m_driver->matterState() == nullptr);
            const auto unavailable = m_driver->captureParticles();
            PPR_TEST_ASSERT(not unavailable and unavailable.error() == std::errc::resource_unavailable_try_again);

            captureCurrent();

            for (const auto &particle: m_driver->matterState()->m_particles) {
                for (const float field: std::bit_cast<std::array<float, 24u>>(particle))
                    PPR_TEST_ASSERT(std::isfinite(field));

                PPR_TEST_ASSERT(particle.m_liquid_density > 0.0f);
            }
        }

        void captureCurrent() {
            const auto tick = m_driver->tickCount();

            for (;;) {
                const auto ready = m_driver->advanceMatterSnapshot();
                PPR_TEST_ASSERT(ready.has_value());
                if (*ready) {
                    break;
                }

                drain();
                std::this_thread::yield();
            }

            PPR_TEST_ASSERT(m_driver->particleSnapshotCurrent());
            PPR_TEST_ASSERT(m_driver->particleSnapshotTick() == tick and m_driver->tickCount() == tick);
        }

        void update(const TimeSpan elapsed) {
            if (m_driver->captureReady() and m_driver->particleSnapshotCurrent())
                rememberAdmission();

            requireSuccess(m_driver->update(elapsed), "update/poll");

            while (not m_driver->physicsPending() and (m_driver->editPending() or m_driver->matterServicePending())) {
                if (not m_runtime.requestPending()) {
                    drain();
                }

                requireSuccess(m_driver->update(TimeSpan{}), "update/edit-snapshot");
                std::this_thread::yield();
            }

            // After the fixture has drained GPU work, zero elapsed time still
            // needs the dedicated publish ACK before the old assertion point.
            if (m_lane and elapsed == TimeSpan{}) {
                while (m_driver->physicsPending()) {
                    if (not m_runtime.requestPending()) {
                        drain();
                    }

                    requireSuccess(m_driver->update(TimeSpan{}), "update/owned-physics-ack");
                    std::this_thread::yield();
                }
            }
        }

        void step() {
            if (m_driver->captureReady() and m_driver->particleSnapshotCurrent())
                rememberAdmission();

            requireSuccess(m_driver->stepOne(), "stepOne");
        }

        void waitForSubmission() {
            PPR_TEST_ASSERT(not make_error_code(m_queue->waitOnHost()));
        }

        void drain() {
            // Attached tick/snapshot requests can use ordinary Driver service.
            // Detached transition requests must be taken by their exact advance.
            while (m_runtime.requestPending()) {
                if (not m_driver or not m_driver->matterAttached()) {
                    std::this_thread::yield();
                    return;
                }

                requireSuccess(m_driver->update(TimeSpan{}), "update/pending-owned-request");
                std::this_thread::yield();
            }

            requireSuccess(completeOwned(m_runtime.beginDrain()), "drain");
        }
    };

    // ------------------------------------------------------------------
    // attached GPU edit and cold restore continuation
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (service_door_cancel_reused_matter_target_rejects_stale_outer_activation) {
        const std::array roots{hal::process::currentExecutablePath().parent_path() / "worldgen/default"};
        config::Diagnostics diagnostics;
        ParallelScheduler workers{"Service door snapshot", 1u, 4u * static_cast<std::size_t>(hal::page_granularity)};
        const sim::GenerationExecution execution{.m_scheduler = &workers};
        auto world = prepareLightingShowcase(roots, 42u, ITimerClock::steady(), diagnostics, execution, 1024u);
        PPR_TEST_ASSERT(world.has_value());

        GpuOwner owner;
        owner.initialize();
        owner.admitPrepared(std::move(*world), execution);
        auto &driver = *owner.m_driver;
        const auto before_tick = driver.tickCount();
        PPR_TEST_ASSERT(not driver.update(TimeSpan{std::chrono::seconds{1}} / 60u * 5u));
        PPR_TEST_ASSERT(driver.physicsPending());

        for (;;) {
            const auto ready = driver.prepareServiceDoorSnapshot();
            PPR_TEST_ASSERT(ready.has_value());
            if (*ready) {
                break;
            }

            std::this_thread::yield();
        }

        PPR_TEST_ASSERT(driver.tickCount() == before_tick + 1u);
        const auto source = driver.matterState()->m_identity;
        const auto old_view = driver.particleView();
        PPR_TEST_ASSERT(old_view and old_view->current());

        const auto prepare = [&](const bool lamp = false, const bool enabled = false) {
            for (;;) {
                const auto ready = driver.prepareServiceDoorSnapshot();
                PPR_TEST_ASSERT(ready.has_value());
                if (*ready) {
                    break;
                }

                std::this_thread::yield();
            }

            PPR_TEST_ASSERT(driver.tickCount() == before_tick + 1u);
            const auto revision = lamp ? driver.requestServiceLamp(enabled, driver.lightingRevision())
                                       : driver.requestServiceDoor(true, driver.lightingRevision());
            PPR_TEST_ASSERT(revision.has_value());
            return *revision;
        };

        const auto attempt_a = prepare();
        PPR_TEST_ASSERT(driver.matterState()->m_identity == source and old_view->current());

        for (;;) {
            const auto canceled = driver.cancelServiceDoor(attempt_a);
            PPR_TEST_ASSERT(canceled.has_value());
            if (*canceled) {
                break;
            }

            std::this_thread::yield();
        }

        PPR_TEST_ASSERT(driver.matterState()->m_identity == source and old_view->current());
        PPR_TEST_ASSERT(driver.grid().getCell({36u, 7u})->m_element == 0u);

        const auto attempt_b = prepare();
        PPR_TEST_ASSERT(attempt_b > attempt_a);
        const auto stale_door = driver.advanceServiceDoor(attempt_a);
        PPR_TEST_ASSERT(not stale_door and stale_door.error() == std::errc::operation_not_permitted);
        PPR_TEST_ASSERT(driver.matterState()->m_identity == source and old_view->current());

        const auto settle = [&](const u64 revision) {
            for (;;) {
                const auto committed = driver.advanceServiceDoor(revision);
                PPR_TEST_ASSERT(committed.has_value());
                if (*committed) {
                    break;
                }

                std::this_thread::yield();
            }

            const auto boundary = driver.releasedBoundary();
            const auto duplicate = driver.advanceServiceDoor(revision);
            PPR_TEST_ASSERT(duplicate and *duplicate and driver.releasedBoundary() == boundary);
            PPR_TEST_ASSERT(not driver.finishServiceDoor(revision));
            return boundary;
        };
        const auto door_boundary = settle(attempt_b);
        PPR_TEST_ASSERT(door_boundary.has_value());
        PPR_TEST_ASSERT(driver.matterState()->m_identity.m_terrain_revision == source.m_terrain_revision + 1u);
        PPR_TEST_ASSERT(driver.lightingRevision() == attempt_b and driver.serviceDoorClosed());
        PPR_TEST_ASSERT(not old_view->current() and driver.particleView()->current());
        PPR_TEST_ASSERT(
            driver.grid().getCell({36u, 7u})->m_element ==
            driver.contentCatalog()->findMaterial("showcase_housing")->m_numeric_id);

        // The payload is unchanged by switching the lamp. Only the released
        // sequence and the separate lighting state distinguish the outcomes.
        const auto lamp_source = driver.matterState()->m_identity;
        const auto lamp_old_view = driver.particleView();
        const auto lamp_cell = *driver.grid().getCell({30u, 16u});
        const auto stamps = [&] {
            return std::array{
                driver.tickCount(), driver.terrainRevision(), driver.lastCoverageRevision(), driver.particleEpoch()};
        };
        const auto original_stamps = stamps();
        driver.setPaused(true);
        const auto lamp_a = prepare(true);
        const auto lamp_binding_a = *driver.serviceDoorPublication();
        PPR_TEST_ASSERT(
            driver.serviceLampEnabled() and lamp_binding_a.m_target == ColonyDriver::EServiceBayTarget::amber_lamp);

        for (;;) {
            const auto canceled = driver.cancelServiceDoor(lamp_a);
            PPR_TEST_ASSERT(canceled.has_value());
            if (*canceled) {
                break;
            }

            std::this_thread::yield();
        }

        PPR_TEST_ASSERT(driver.serviceLampEnabled() and driver.matterState()->m_identity == lamp_source);
        PPR_TEST_ASSERT(lamp_old_view->current());

        const auto lamp_b = prepare(true);
        PPR_TEST_ASSERT(lamp_b > lamp_a);
        const auto stale_lamp = driver.advanceServiceDoor(lamp_a);
        PPR_TEST_ASSERT(not stale_lamp and stale_lamp.error() == std::errc::operation_not_permitted);
        const auto lamp_off_boundary = settle(lamp_b);
        PPR_TEST_ASSERT(lamp_off_boundary and not driver.serviceLampEnabled() and stamps() == original_stamps);
        PPR_TEST_ASSERT(lamp_off_boundary->m_released_sequence > door_boundary->m_released_sequence + 1u);

        const auto lamp_on_boundary = settle(prepare(true, true));
        PPR_TEST_ASSERT(lamp_on_boundary and driver.serviceLampEnabled() and stamps() == original_stamps);
        PPR_TEST_ASSERT(lamp_on_boundary->m_released_sequence == lamp_off_boundary->m_released_sequence + 1u);
        PPR_TEST_ASSERT(driver.matterState()->m_identity == lamp_source and lamp_old_view->current());
        PPR_TEST_ASSERT(*driver.grid().getCell({30u, 16u}) == lamp_cell);

        using LampPosition = ColonyDriver::EServiceLampPosition;
        const auto prepare_move = [&] {
            for (;;) {
                const auto ready = driver.prepareServiceDoorSnapshot();
                PPR_TEST_ASSERT(ready.has_value());
                if (*ready) {
                    break;
                }

                std::this_thread::yield();
            }

            const auto revision = driver.requestServiceLampPosition(LampPosition::alternate, driver.lightingRevision());
            PPR_TEST_ASSERT(revision.has_value());
            return *revision;
        };

        const auto move_a = prepare_move();
        for (;;) {
            const auto canceled = driver.cancelServiceDoor(move_a);
            PPR_TEST_ASSERT(canceled.has_value());
            if (*canceled) {
                break;
            }

            std::this_thread::yield();
        }

        PPR_TEST_ASSERT(driver.serviceLampPosition() == LampPosition::original);
        const auto move_b = prepare_move();
        PPR_TEST_ASSERT(move_b > move_a);
        const auto stale_move = driver.advanceServiceDoor(move_a);
        PPR_TEST_ASSERT(not stale_move and stale_move.error() == std::errc::operation_not_permitted);
        PPR_TEST_ASSERT(driver.serviceLampPosition() == LampPosition::original);
        PPR_TEST_ASSERT(settle(move_b).has_value());

        PPR_TEST_ASSERT(driver.serviceLampPosition() == LampPosition::alternate and driver.serviceLampEnabled());
        PPR_TEST_ASSERT(driver.grid().getCell({30u, 16u})->m_element == 0u);
        const auto relocated_cell = driver.grid().getCell({37u, 16u});
        PPR_TEST_ASSERT(relocated_cell and relocated_cell->m_element == lamp_cell.m_element);
        PPR_TEST_ASSERT(relocated_cell->m_temperature == lamp_cell.m_temperature);
    };

    // ------------------------------------------------------------------
    // released terrain and occupancy differential
    // ------------------------------------------------------------------

    struct ObservedChain {
        std::vector<std::array<u32, 2u>> m_points;
        std::array<u32, 2u> m_before{}, m_after{};
        bool m_loop{};

        [[nodiscard]] bool operator==(const ObservedChain &) const = default;
        [[nodiscard]] auto operator<=>(const ObservedChain &) const = default;
    };

    struct ObservedChainSlot {
        std::size_t m_ordinal{};
        physics::ChainHandle m_handle{};
    };

    using ObservedChains = std::map<physics::ColliderBlockPos, std::map<ObservedChain, ObservedChainSlot>>;

    [[nodiscard]] ObservedChains observeChains(const physics::ChunkColliders &colliders, const u32 block_edge) {
        const auto point_bits = [](const physics::ChainPoint point) {
            return std::array{std::bit_cast<u32>(point.m_x), std::bit_cast<u32>(point.m_y)};
        };

        ObservedChains result;
        for (u32 y = 0u; y < block_edge; ++y) {
            for (u32 x = 0u; x < block_edge; ++x) {
                const physics::ColliderBlockPos block{static_cast<i32>(x), static_cast<i32>(y)};
                for (std::size_t n = 0u; n < colliders.chainCount(block); ++n) {
                    const auto chain = colliders.blockChain(block, n);
                    const auto handle = colliders.blockChainHandle(block, n);
                    PPR_TEST_ASSERT(chain and handle);

                    ObservedChain geometry{
                        .m_points = {},
                        .m_before = point_bits(chain->m_ghost_before),
                        .m_after = point_bits(chain->m_ghost_after),
                        .m_loop = chain->m_loop};
                    std::ranges::transform(chain->m_points, std::back_inserter(geometry.m_points), point_bits);
                    PPR_TEST_ASSERT(result[block].emplace(std::move(geometry), ObservedChainSlot{n, *handle}).second);
                }
            }
        }

        return result;
    }

    void compareReplayTerrain(
        const sim::ChunkGrid &reference, const sim::ChunkGrid &actual, std::span<u32> words,
        std::span<u64> native_words) {
        const u32 edge = reference.edge();
        PPR_TEST_ASSERT(actual.edge() == edge and words.size() == std::size_t{edge} * edge);
        PPR_TEST_ASSERT(native_words.size() == words.size());

        // Inspect both directories, independent of dirty flags. Only mutually absent
        // chunks are known to match the zero-initialized native and packed images.
        const u32 across = reference.chunksPerEdge();
        for (u32 index = 0u; index < reference.chunkCount(); ++index) {
            const sim::ChunkPos pos{index % across, index / across};
            const auto expected = reference.residentCells(pos);
            const auto observed = actual.residentCells(pos);
            if (not expected and not observed) {
                continue;
            }

            PPR_TEST_ASSERT(not expected or expected->size() == sim::kCellsPerChunk);
            PPR_TEST_ASSERT(not observed or observed->size() == sim::kCellsPerChunk);
            for (u32 i = 0u; i < sim::kCellsPerChunk; ++i) {
                const auto cell = expected ? (*expected)[i] : sim::Cell{};
                const auto native = observed ? (*observed)[i] : sim::Cell{};
                const auto temperature = std::bit_cast<u32>(cell.m_temperature);
                PPR_TEST_ASSERT(native.m_element == cell.m_element);
                PPR_TEST_ASSERT(std::bit_cast<u32>(native.m_temperature) == temperature);

                const auto global = sim::globalOf(pos, {i % sim::kChunkEdge, i / sim::kChunkEdge});
                const std::size_t offset = std::size_t{global.m_y} * edge + global.m_x;
                native_words[offset] = (u64{temperature} << 16u) | cell.m_element;

                const auto packed = lighting::packCell(cell.m_element, static_cast<double>(cell.m_temperature));
                PPR_TEST_ASSERT(packed.has_value());
                words[offset] = *packed;
            }
        }
    }

    PPR_UNIT_TEST (released_terrain_matches_independent_showcase_replay) {
        struct PreparationClock final : ITimerClock {
            [[nodiscard]] TimePoint now() const noexcept override {
                return TimePoint{};
            }
        };

        const PreparationClock preparation_clock;
        using Evidence = std::array<u64, 12u>;
        Array<Evidence> baseline;
        Array<Array<sim::MatterParticle>> baseline_ledgers;
        Array<u8> baseline_save;
        std::optional<WorldCheckpoint> baseline_checkpoint;
        std::array<u64, 4u> baseline_stamps{};
        u32 baseline_backend{};
        const auto replay = [&](const u32 speed) {
            Array<Evidence> evidence;
            Array<Array<sim::MatterParticle>> ledgers;
            const std::array roots{hal::process::currentExecutablePath().parent_path() / "worldgen/default"};
            config::Diagnostics diagnostics;
            ParallelScheduler workers{
                "Released terrain replay", 1u, 4u * static_cast<std::size_t>(hal::page_granularity)};
            const sim::GenerationExecution execution{.m_scheduler = &workers};
            constexpr u32 edge = 1024u;
            constexpr u64 seed = 42u;
            // Generation phase durations are persisted by the checkpoint codec.
            // Measure this fixture's deterministic preparation on its injected
            // clock, not on two unrelated steady-clock generation intervals.
            auto world = prepareLightingShowcase(roots, seed, preparation_clock, diagnostics, execution, edge);
            PPR_TEST_ASSERT(world.has_value());

            GpuOwner owner;
            owner.initialize();
            owner.admitPrepared(std::move(*world), execution);
            auto *const bootstrap = owner.m_driver.get();
            const auto catalog_owner = bootstrap->preparedWorld()->catalogOwner();
            const auto *const oxygen = catalog_owner->findMaterial("oxygen");
            const auto *const water = catalog_owner->findMaterial("water");
            PPR_TEST_ASSERT(oxygen != nullptr and water != nullptr);
            bootstrap->setPaused(true);
            PPR_TEST_ASSERT(not bootstrap->requestParticleTool(
                {.m_x_m = 128.5 / 3.0,
                    .m_y_m = 80.5 / 3.0,
                    .m_radius_m = 0.75,
                    .m_count = 4u,
                    .m_material = water->m_numeric_id,
                    .m_kind = EParticleToolKind::spawn}));
            owner.update(TimeSpan{});

            auto gas_save = captureWorldCheckpoint(*bootstrap, bootstrap->preparedWorld()->generated());
            PPR_TEST_ASSERT(gas_save.has_value());

            // Sparse erosion coupons exceed the ordinary visit/write caps without
            // changing production budgets. Both cross the x=128 native chunk seam.
            const auto *const stone = catalog_owner->findMaterial("basalt");
            PPR_TEST_ASSERT(stone != nullptr);
            sim::ChunkGrid authored{edge};
            PPR_TEST_ASSERT(not sim::apply(authored, gas_save->m_snapshot));
            for (const u32 centre_y: {128u, 192u}) {
                for (u32 y = centre_y - 24u; y <= centre_y + 24u; y += 3u) {
                    for (u32 x = 104u; x <= 152u; ++x) {
                        PPR_TEST_ASSERT(not authored.setCell({x, y}, {stone->m_numeric_id, 300.0f}));
                    }
                }
            }

            PPR_TEST_ASSERT(not authored.setCell({200u, 80u}, {stone->m_numeric_id, 300.0f}));
            const auto authored_save = sim::captureFull(authored, seed);
            PPR_TEST_ASSERT(authored_save.has_value());
            gas_save->m_snapshot.m_deltas = authored_save->m_deltas;

            auto &gas_state = gas_save->m_current_matter;
            PPR_TEST_ASSERT(gas_state.m_particles.size() == 4u and gas_state.m_records.size() == 4u);
            constexpr std::array centres{
                std::array{125.5f, 80.75f}, std::array{140.5f, 78.5f}, std::array{140.5f, 80.5f},
                std::array{140.5f, 82.5f}};
            for (std::size_t row = 0u; row < centres.size(); ++row) {
                auto &particle = gas_state.m_particles[row];
                particle.m_position_x = centres[row][0u] + kMatterOrigin;
                particle.m_position_y = centres[row][1u] + kMatterOrigin;
                particle.m_displacement_x = 0.0f;
                particle.m_displacement_y = row == 0u ? -12.0f * gas_state.m_profile.m_delta_time : 0.0f;
                auto &record = gas_state.m_records[row];
                record.m_x_m = static_cast<double>(centres[row][0u]) * gas_state.m_cell_metres;
                record.m_y_m = static_cast<double>(centres[row][1u]) * gas_state.m_cell_metres;
            }

            const sim::MatterParticle gas_seed{
                gas_state.m_next_id++, 15.125, 15.125, 0.1, 0.1, 300.0, 1.0, oxygen->m_numeric_id,
                sim::EGenerationMatter::gas};
            gas_state.m_gas.push_back(gas_seed);
            auto inventory = captureMovingMatter(gas_state, gas_state.m_particles);
            PPR_TEST_ASSERT(inventory.has_value());
            gas_save->m_particles = std::move(*inventory);
            gas_save->m_initial_matter_valid = false;
            owner.restore(catalog_owner, *gas_save, 3u);

            auto &driver = *owner.m_driver;
            const auto &catalog = *driver.contentCatalog();
            driver.setPaused(true);

            matter::GpuSolver occupancy_reference;
            owner.initializeOccupancyReference(occupancy_reference);
            PPR_DEFER {
                PPR_TEST_ASSERT(not occupancy_reference.shutdown());
            };

            ::pP::Renderer renderer;
            ::pP::GridPass grid;
            owner.initializeTerrainObserver(renderer, grid);
            PPR_DEFER {
                PPR_TEST_ASSERT(not renderer.waitOnHost());
                PPR_TEST_ASSERT(not grid.shutdown());
                PPR_TEST_ASSERT(not renderer.shutdown());
            };

            // The save owns the crossing row. A normal paused append establishes
            // the production old-OR-births map before the differential starts.
            PPR_TEST_ASSERT(not driver.requestParticleTool(
                {.m_x_m = 140.5 / 3.0,
                    .m_y_m = 78.5 / 3.0,
                    .m_radius_m = 1.0 / 3.0,
                    .m_count = 1u,
                    .m_material = water->m_numeric_id,
                    .m_kind = EParticleToolKind::spawn}));
            owner.update(TimeSpan{});
            PPR_TEST_ASSERT(driver.matterState() and driver.matterState()->m_records.size() == 5u);

            PPR_TEST_ASSERT(driver.releasedBoundary() and driver.captureReady());
            const auto saved = captureWorldCheckpoint(driver, driver.preparedWorld()->generated());
            PPR_TEST_ASSERT(saved.has_value());
            PPR_TEST_ASSERT((saved->m_current_matter.m_gas == Array<sim::MatterParticle>{gas_seed}));
            const auto save_bytes = encodeWorldCheckpoint(*saved, catalog);
            PPR_TEST_ASSERT(save_bytes.has_value());
            const auto preparation_stamps = std::array{
                driver.tickCount(), driver.terrainRevision(), driver.lastCoverageRevision(), driver.particleEpoch()};
            const auto backend = static_cast<u32>(owner.device().getDeviceType());
            std::fprintf(
                stderr,
                "[whole-state-save] speed=%u paused=%u tick=%llu next_id=%llu rows=%zu gas=%zu deltas=%zu terrain_revision=%llu coverage_revision=%llu particle_epoch=%llu backend=%u bytes=%zu\n",
                speed, static_cast<unsigned>(driver.paused()), static_cast<unsigned long long>(saved->m_tick),
                static_cast<unsigned long long>(saved->m_current_matter.m_next_id),
                saved->m_current_matter.m_particles.size(), saved->m_current_matter.m_gas.size(),
                saved->m_snapshot.m_deltas.size(), static_cast<unsigned long long>(preparation_stamps[1u]),
                static_cast<unsigned long long>(preparation_stamps[2u]),
                static_cast<unsigned long long>(preparation_stamps[3u]), backend, save_bytes->size());
            std::fflush(stderr);
            if (speed == 1u) {
                baseline_save = *save_bytes;
                baseline_checkpoint = *saved;
                baseline_stamps = preparation_stamps;
                baseline_backend = backend;
            } else {
                PPR_TEST_ASSERT(baseline_checkpoint.has_value());
                if (*save_bytes != baseline_save or
                    preparation_stamps != baseline_stamps or
                    backend != baseline_backend) {
                    const auto &a = *baseline_checkpoint;
                    const auto &b = *saved;
                    const auto &am = a.m_current_matter;
                    const auto &bm = b.m_current_matter;
                    std::fprintf(
                        stderr,
                        "[whole-state-save-diff] baseline_tick=%llu current_tick=%llu baseline_next_id=%llu current_next_id=%llu baseline_rows=%zu current_rows=%zu baseline_ledger=%zu current_ledger=%zu baseline_gas=%zu current_gas=%zu baseline_backend=%u current_backend=%u descriptor_equal=%u materials_equal=%u sites_equal=%u initial_matter_valid=%u/%u controlled_equal=%u tick_hz=%u/%u\n",
                        static_cast<unsigned long long>(a.m_tick), static_cast<unsigned long long>(b.m_tick),
                        static_cast<unsigned long long>(am.m_next_id), static_cast<unsigned long long>(bm.m_next_id),
                        am.m_particles.size(), bm.m_particles.size(), am.m_records.size(), bm.m_records.size(),
                        am.m_gas.size(), bm.m_gas.size(), baseline_backend, backend,
                        static_cast<unsigned>(a.m_descriptor == b.m_descriptor),
                        static_cast<unsigned>(a.m_materials == b.m_materials),
                        static_cast<unsigned>(a.m_sites == b.m_sites), static_cast<unsigned>(a.m_initial_matter_valid),
                        static_cast<unsigned>(b.m_initial_matter_valid),
                        static_cast<unsigned>(a.m_controlled == b.m_controlled), a.m_tick_hz, b.m_tick_hz);
                    for (std::size_t stamp = 0u; stamp < preparation_stamps.size(); ++stamp) {
                        std::fprintf(
                            stderr, "[whole-state-save-stamp] field=%s baseline=%llu current=%llu\n",
                            std::array{"tick", "terrainRevision", "lastCoverageRevision", "particleEpoch"}[stamp],
                            static_cast<unsigned long long>(baseline_stamps[stamp]),
                            static_cast<unsigned long long>(preparation_stamps[stamp]));
                    }

                    std::fprintf(
                        stderr,
                        "[whole-state-save-matter] identity_world=%llu/%llu publication=%llu/%llu terrain_revision=%llu/%llu iterations=%u/%u cell_metres=%.17g/%.17g thickness=%.17g/%.17g\n",
                        static_cast<unsigned long long>(am.m_identity.m_world),
                        static_cast<unsigned long long>(bm.m_identity.m_world),
                        static_cast<unsigned long long>(am.m_identity.m_publication),
                        static_cast<unsigned long long>(bm.m_identity.m_publication),
                        static_cast<unsigned long long>(am.m_identity.m_terrain_revision),
                        static_cast<unsigned long long>(bm.m_identity.m_terrain_revision), am.m_iterations,
                        bm.m_iterations, am.m_cell_metres, bm.m_cell_metres, am.m_thickness_metres,
                        bm.m_thickness_metres);
                    const auto profile_a = std::bit_cast<std::array<u32, 16u>>(am.m_profile);
                    const auto profile_b = std::bit_cast<std::array<u32, 16u>>(bm.m_profile);
                    for (std::size_t word = 0u; word < profile_a.size(); ++word) {
                        if (profile_a[word] != profile_b[word]) {
                            std::fprintf(
                                stderr, "[whole-state-save-profile] word=%zu baseline=%08x current=%08x\n", word,
                                static_cast<unsigned>(profile_a[word]), static_cast<unsigned>(profile_b[word]));
                        }
                    }

                    for (std::size_t row = 0u; row < std::min(am.m_particles.size(), bm.m_particles.size()); ++row) {
                        const auto words_a = std::bit_cast<std::array<u32, 24u>>(am.m_particles[row]);
                        const auto words_b = std::bit_cast<std::array<u32, 24u>>(bm.m_particles[row]);
                        for (std::size_t word = 0u; word < words_a.size(); ++word) {
                            if (words_a[word] != words_b[word]) {
                                std::fprintf(
                                    stderr,
                                    "[whole-state-save-particle] row=%zu word=%zu baseline=%08x current=%08x baseline_float=%.9g current_float=%.9g\n",
                                    row, word, static_cast<unsigned>(words_a[word]),
                                    static_cast<unsigned>(words_b[word]),
                                    static_cast<double>(std::bit_cast<float>(words_a[word])),
                                    static_cast<double>(std::bit_cast<float>(words_b[word])));
                            }
                        }
                    }

                    const auto report_records = [](const char *const kind, const auto &left, const auto &right) {
                        for (std::size_t row = 0u; row < std::max(left.size(), right.size()); ++row) {
                            if (row < left.size() and row < right.size() and left[row] == right[row]) {
                                continue;
                            }

                            for (const bool current: {false, true}) {
                                const auto &records = current ? right : left;
                                if (row >= records.size()) {
                                    continue;
                                }

                                const auto &record = records[row];
                                std::fprintf(
                                    stderr,
                                    "[whole-state-save-record] kind=%s side=%s row=%zu id=%llu x=%.17g y=%.17g volume=%.17g mass=%.17g kelvin=%.17g density=%.17g material=%u phase=%u\n",
                                    kind, current ? "current" : "baseline", row,
                                    static_cast<unsigned long long>(record.m_id), record.m_x_m, record.m_y_m,
                                    record.m_volume_m3, record.m_mass_kg, record.m_temperature_k,
                                    record.m_bulk_density_kg_m3, static_cast<unsigned>(record.m_material),
                                    static_cast<unsigned>(record.m_phase));
                            }
                        }
                    };
                    report_records("ledger", am.m_records, bm.m_records);
                    report_records("gas", am.m_gas, bm.m_gas);

                    for (std::size_t phase = 0u; phase < a.m_report.m_phase_times.size(); ++phase) {
                        if (a.m_report.m_phase_times[phase] != b.m_report.m_phase_times[phase]) {
                            std::fprintf(
                                stderr, "[whole-state-save-phase-time] phase=%zu baseline=%lld current=%lld\n", phase,
                                static_cast<long long>(a.m_report.m_phase_times[phase].count()),
                                static_cast<long long>(b.m_report.m_phase_times[phase].count()));
                        }
                    }

                    for (const bool current: {false, true}) {
                        const auto &checkpoint = current ? b : a;
                        const auto &service = checkpoint.m_service;
                        std::fprintf(
                            stderr,
                            "[whole-state-save-service] side=%s present=%u door_closed=%u lamp_enabled=%u lamp_position=%u service_revision=%llu lighting_revision=%llu\n",
                            current ? "current" : "baseline", static_cast<unsigned>(service.has_value()),
                            static_cast<unsigned>(service and service->m_door_closed),
                            static_cast<unsigned>(service and service->m_lamp_enabled),
                            service ? static_cast<unsigned>(service->m_lamp_position) : 0u,
                            static_cast<unsigned long long>(service ? service->m_service_revision : 0u),
                            static_cast<unsigned long long>(service ? service->m_lighting_revision : 0u));
                    }

                    const auto &as = a.m_snapshot;
                    const auto &bs = b.m_snapshot;
                    std::fprintf(
                        stderr,
                        "[whole-state-save-snapshot] deltas=%zu/%zu ecs_equal=%u bodies_equal=%u rng_equal=%u particle_chunks=%zu/%zu particle_next_id=%llu/%llu\n",
                        as.m_deltas.size(), bs.m_deltas.size(), static_cast<unsigned>(as.m_ecs == bs.m_ecs),
                        static_cast<unsigned>(as.m_bodies == bs.m_bodies),
                        static_cast<unsigned>(as.m_streams == bs.m_streams), a.m_particles.m_chunks.size(),
                        b.m_particles.m_chunks.size(), static_cast<unsigned long long>(a.m_particles.m_next_id),
                        static_cast<unsigned long long>(b.m_particles.m_next_id));
                    for (std::size_t delta = 0u; delta < std::min(as.m_deltas.size(), bs.m_deltas.size()); ++delta) {
                        const auto &left = as.m_deltas[delta];
                        const auto &right = bs.m_deltas[delta];
                        if (left == right) {
                            continue;
                        }

                        std::fprintf(
                            stderr,
                            "[whole-state-save-delta] index=%zu chunk=%u/%u x=%u/%u y=%u/%u width=%u/%u height=%u/%u cells=%zu/%zu\n",
                            delta, left.m_chunk, right.m_chunk, left.m_x, right.m_x, left.m_y, right.m_y, left.m_width,
                            right.m_width, left.m_height, right.m_height, left.m_cells.size(), right.m_cells.size());
                        std::size_t differences{};
                        for (std::size_t cell = 0u; cell < std::min(left.m_cells.size(), right.m_cells.size());
                            ++cell) {
                            const auto &lc = left.m_cells[cell];
                            const auto &rc = right.m_cells[cell];
                            if (lc.m_element == rc.m_element and
                                std::bit_cast<u32>(lc.m_temperature) == std::bit_cast<u32>(rc.m_temperature)) {
                                continue;
                            }

                            if (++differences <= 16u) {
                                std::fprintf(
                                    stderr,
                                    "[whole-state-save-cell] delta=%zu cell=%zu id=%u/%u kelvin_bits=%08x/%08x\n",
                                    delta, cell, static_cast<unsigned>(lc.m_element),
                                    static_cast<unsigned>(rc.m_element),
                                    static_cast<unsigned>(std::bit_cast<u32>(lc.m_temperature)),
                                    static_cast<unsigned>(std::bit_cast<u32>(rc.m_temperature)));
                            }
                        }

                        std::fprintf(
                            stderr, "[whole-state-save-delta-total] index=%zu differing_cells=%zu\n", delta,
                            differences);
                    }

                    std::size_t byte_differences{};
                    for (std::size_t byte = 0u; byte < std::min(baseline_save.size(), save_bytes->size()); ++byte) {
                        if (baseline_save[byte] == (*save_bytes)[byte]) {
                            continue;
                        }

                        if (++byte_differences <= 16u) {
                            std::fprintf(
                                stderr, "[whole-state-save-byte] offset=%zu baseline=%02x current=%02x\n", byte,
                                static_cast<unsigned>(baseline_save[byte]), static_cast<unsigned>((*save_bytes)[byte]));
                        }
                    }

                    std::fprintf(
                        stderr,
                        "[whole-state-save-byte-total] baseline_size=%zu current_size=%zu differing_overlap_bytes=%zu\n",
                        baseline_save.size(), save_bytes->size(), byte_differences);
                    std::fflush(stderr);
                }

                PPR_TEST_ASSERT(*save_bytes == baseline_save);
                PPR_TEST_ASSERT(preparation_stamps == baseline_stamps and backend == baseline_backend);
            }

            // Both saved inputs are captured at simulated tick zero, with all
            // preparation edits paused. Speed applies only to the later script.
            PPR_TEST_ASSERT(driver.paused() and saved->m_tick == 0u and driver.tickCount() == 0u);
            PPR_TEST_ASSERT(not driver.physicsPending() and not owner.m_runtime.worldWriterTicket());
            PPR_TEST_ASSERT(not driver.setSpeed(speed));

            const auto &terrain_save = saved->m_snapshot;
            _.log(
                std::format(
                    "Showcase replay snapshot: version={} edge={} chunk_deltas={} initial_matter_valid={}",
                    terrain_save.m_version, terrain_save.m_world_edge, terrain_save.m_deltas.size(),
                    saved->m_initial_matter_valid));
            PPR_TEST_ASSERT(terrain_save.m_version == sim::kSnapshotVersion and terrain_save.m_world_edge == edge);
            PPR_TEST_ASSERT(terrain_save.m_deltas.size() > 1u);
            const auto &chunk = terrain_save.m_deltas.front();
            PPR_TEST_ASSERT(chunk.m_chunk == 0u and chunk.m_x == 0u and chunk.m_y == 0u);
            PPR_TEST_ASSERT(chunk.m_width == sim::kChunkEdge and chunk.m_height == sim::kChunkEdge);
            PPR_TEST_ASSERT(chunk.m_cells.size() == sim::kCellsPerChunk);

            sim::ChunkGrid reference{terrain_save.m_world_edge};
            PPR_TEST_ASSERT(not sim::apply(reference, terrain_save));
            PPR_TEST_ASSERT(not driver.setTerrainBrushHistoryEnabled(true));

            // The same valid payload must be rejected at a different supported edge.
            {
                sim::ChunkGrid mismatched{2048u};
                PPR_TEST_ASSERT(
                    sim::apply(mismatched, terrain_save) == sim::make_error_code(sim::errc::invalid_payload));
            }

            u64 terrain_revision = driver.terrainRevision();
            u64 coverage_revision = driver.lastCoverageRevision();
            u64 particle_epoch = driver.particleEpoch();
            u64 tick = saved->m_tick;
            auto previous = driver.releasedBoundary();
            PPR_TEST_ASSERT(previous.has_value());
            u64 admitted_sequence = previous->m_released_sequence;
            std::deque<std::pair<u64, std::string>> expected_releases;
            const auto admit = [&](const std::string_view step, const bool releases) {
                ++admitted_sequence;
                evidence.push_back({9u, admitted_sequence, static_cast<u64>(releases), tick});
                if (releases) {
                    expected_releases.emplace_back(admitted_sequence, std::string{step});
                }
            };
            Array<u32> previous_words;
            Array<u64> previous_native;
            ObservedChains previous_chains;
            const u32 block_edge = edge / kSlabBlockEdge + 1u;
            const double cell_m = 1.0 / driver.cellsPerMetre();
            std::size_t history_cursor{};
            std::map<std::pair<u64, u64>, TerrainBrushWaveRelease> wave_cursors;
            auto prior_records = saved->m_current_matter.m_records;
            auto prior_particles = saved->m_current_matter.m_particles;
            u64 next_id = saved->m_current_matter.m_next_id;
            auto actor_poses = sim::capture(driver.grid(), driver.registry(), seed).m_bodies;
            u64 actor_tick = tick;
            u64 total_refusals{}, retained_ranges{}, resumed_ranges{};
            std::function<void()> verify_occupancy;

            PPR_TEST_ASSERT(previous.has_value());
            const auto initial = driver.captureSlab(*previous, true);
            PPR_TEST_ASSERT(initial != nullptr);
            GridStagedFrame grid_stage{};
            grid_stage.m_world_edge = edge;
            grid_stage.m_cell_size_m = static_cast<float>(cell_m);
            grid_stage.m_reference_thickness_m = static_cast<float>(driver.referenceThicknessMetres());
            grid_stage.m_offer = WorldOffer::live(*previous);
            grid_stage.m_ack_seed = driver.worldGeneration();
            grid_stage.m_slab = initial;
            PPR_TEST_ASSERT(not grid.applyStagedFrame(grid_stage));

            Camera camera{ECameraProjection::orthographic};
            CameraModel model{};
            model.m_camera_mode = ECameraProjection::orthographic;
            model.m_origin = float3{0.0f, 0.0f, -0.5f};
            camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, 72, 72}});
            const auto snapshot = camera.getSnapshot();
            rhi::TextureDesc dummy{};
            dummy.size = {.width = 1u, .height = 1u, .depth = 1u};
            dummy.format = rhi::Format::RGBA16Float;
            dummy.usage = rhi::TextureUsage::RenderTarget;
            dummy.defaultState = rhi::ResourceState::RenderTarget;
            rhi::ComPtr<rhi::ITexture> target;
            PPR_TEST_ASSERT(not make_error_code(owner.device().createTexture(dummy, nullptr, target.writeRef())));

            const auto compare_indirect = [&](const SlabTerrain &expected, const WorldBoundary &boundary,
                                              const bool drop) {
                const auto update = driver.captureSlab(boundary, false);
                if (update and update->m_revision > grid.slabRevision()) {
                    const auto &edits = update->m_edits;
                    PPR_TEST_ASSERT(not grid.stageSlabEdits(
                        update->m_ticket, update->m_revision, edits.m_static_ranges, edits.m_static_words,
                        edits.m_blocks));
                }

                static_assert(sizeof(rhi::IndirectDrawArguments) == 4u * sizeof(u32));
                std::vector<std::array<u32, 4u>> commands;
                // [0,72] metres intersects precisely the first fourteen biased
                // 16-cell owners along either axis at three cells per metre.
                PPR_TEST_ASSERT(driver.cellsPerMetre() == 3u);
                for (u32 y = 0u; y < 14u; ++y) {
                    for (u32 x = 0u; x < 14u; ++x) {
                        const u32 block = y * block_edge + x;
                        const auto &counts = expected.block(block).m_group_counts;
                        u32 first = block * kSlabBlockCapacity;
                        for (std::size_t group = 1u; group < counts.size(); ++group) {
                            if (counts[group] != 0u) {
                                const auto shape = math::contourCase(static_cast<u32>(group));
                                commands.push_back({shape.vertexCount(), counts[group], shape.startVertex(), first});
                                first += counts[group];
                            }
                        }
                    }
                }

                PPR_TEST_ASSERT(not commands.empty());
                rhi::ComPtr<rhi::IBuffer> indirect;
                const auto submit = [&](const bool reject) {
                    PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot));
                    const auto prepare = [&](const PreRenderContext &context) -> std::error_code {
                        PPR_RETURN_ERROR_ON_FAIL(CheckpointTests, grid.prepareSlabUploads(context));
                        PPR_RETURN_ERROR_ON_FAIL(CheckpointTests, grid.prepareGpuVisibility(context));
                        const auto [buffer, count] = grid.slabIndirectBufferForTest();
                        PPR_TEST_ASSERT(buffer != nullptr and count == commands.size());
                        indirect = buffer;
                        return {};
                    };
                    const auto finalize = [&](const PreRenderContext &) {
                        return reject ? std::make_error_code(std::errc::operation_canceled) : std::error_code{};
                    };
                    return renderer.renderToTexture(
                        *target, {}, {}, PreRenderCallback{prepare}, PostRenderCallback{finalize});
                };

                if (drop) {
                    const auto last = renderer.lastSubmittedFenceValue();
                    const auto revision = grid.slabRevision();
                    PPR_TEST_ASSERT(submit(true) == std::errc::operation_canceled);
                    PPR_TEST_ASSERT(renderer.lastSubmittedFenceValue() == last and grid.slabRevision() == revision);
                    PPR_TEST_ASSERT(renderer.lastSubmitSettlement() == FrameSettlement::kRejected);
                    grid.discardUnsubmittedSlab();
                    const auto pending = driver.captureSlab(boundary, false);
                    PPR_TEST_ASSERT(pending and pending->m_revision == terrain_revision);
                    PPR_TEST_ASSERT(driver.releasedBoundary() == boundary);
                }

                PPR_TEST_ASSERT(not submit(false));
                const auto fence = renderer.lastSubmittedFenceValue();
                grid.notifyFrameSubmitted(fence);
                PPR_TEST_ASSERT(grid.slabRevision() == terrain_revision);
                PPR_TEST_ASSERT(not renderer.waitForFenceValue(fence));
                PPR_TEST_ASSERT(not renderer.retireCompletedFrames());

                std::vector<std::array<u32, 4u>> uploaded(commands.size());
                PPR_TEST_ASSERT(not make_error_code(owner.device().readBuffer(
                    indirect, 0u, uploaded.size() * sizeof(uploaded.front()), uploaded.data())));
                PPR_TEST_ASSERT(uploaded == commands);

                const auto lighting = grid.lightingInputs();
                PPR_TEST_ASSERT(lighting.has_value());
                Array<u32> static_words(expected.staticWords().size());
                PPR_TEST_ASSERT(not make_error_code(owner.device().readBuffer(
                    lighting->m_terrain.get(), 0u, static_words.size() * sizeof(u32), static_words.data())));
                PPR_TEST_ASSERT(std::ranges::equal(static_words, expected.staticWords()));

                std::vector<SlabInstance> instances(std::size_t{block_edge} * block_edge * kSlabBlockCapacity);
                PPR_TEST_ASSERT(not make_error_code(owner.device().readBuffer(
                    grid.slabInstancesForTest(), 0u, instances.size() * sizeof(instances.front()), instances.data())));
                for (u32 block = 0u; block < block_edge * block_edge; ++block) {
                    PPR_TEST_ASSERT(
                        std::ranges::equal(
                            std::span{instances}.subspan(std::size_t{block} * kSlabBlockCapacity, kSlabBlockCapacity),
                            expected.block(block).m_records));
                }
            };

            const auto replay_native_write = [&](const TerrainBrushWrite &write) {
                const auto old = reference.getCell(write.m_cell);
                PPR_TEST_ASSERT(old and old->m_element == write.m_old_id);
                PPR_TEST_ASSERT(std::bit_cast<u32>(old->m_temperature) == std::bit_cast<u32>(write.m_old_k));
                PPR_TEST_ASSERT(not reference.setCell(write.m_cell, {write.m_new_id, write.m_new_k}));
            };

            const auto compare = [&](const std::string_view step, const bool particles_changed,
                                     const bool drop = false) {
                const auto boundary = driver.releasedBoundary();
                PPR_TEST_ASSERT(boundary and previous);
                const auto source_boundary = *previous;
                PPR_TEST_ASSERT(boundary->m_device_owner_id == source_boundary.m_device_owner_id);
                PPR_TEST_ASSERT(boundary->m_world_incarnation == source_boundary.m_world_incarnation);
                const auto &claimed_map = driver.releasedStateForTest().m_numerical;
                if (claimed_map) {
                    PPR_TEST_ASSERT(claimed_map->m_source.m_epoch == driver.particleEpoch());
                    PPR_TEST_ASSERT(claimed_map->m_source.m_world == boundary->m_world_incarnation);
                }

                // Tickets count admissions, not releases. Credit misses and
                // selection-only slices retire preflight tickets without
                // publishing a world. Their gaps remain in the next release.
                const u64 expected_sequence = expected_releases.empty() ? previous->m_released_sequence
                                                                        : expected_releases.front().first;
                if (boundary->m_released_sequence != expected_sequence) {
                    std::fprintf(
                        stderr,
                        "[whole-state-boundary] step=%.*s speed=%u previous=%llu current=%llu expected=%llu script_ticket_highwater=%llu pending_releases=%zu next_release=%s tick=%llu history_cursor=%zu history_size=%zu slices=%llu queued_bends=%u\n",
                        static_cast<int>(step.size()), step.data(), speed,
                        static_cast<unsigned long long>(previous->m_released_sequence),
                        static_cast<unsigned long long>(boundary->m_released_sequence),
                        static_cast<unsigned long long>(expected_sequence),
                        static_cast<unsigned long long>(admitted_sequence), expected_releases.size(),
                        expected_releases.empty() ? "none" : expected_releases.front().second.c_str(),
                        static_cast<unsigned long long>(driver.tickCount()), history_cursor,
                        driver.terrainBrushHistory().m_records.size(),
                        static_cast<unsigned long long>(driver.terrainBrushObservation().m_released_slices),
                        driver.terrainBrushObservation().m_queued_bends);
                    std::fflush(stderr);
                }

                PPR_TEST_ASSERT(boundary->m_released_sequence == expected_sequence);
                if (boundary->m_released_sequence != previous->m_released_sequence) {
                    PPR_TEST_ASSERT(not expected_releases.empty());
                    expected_releases.pop_front();
                }

                previous = boundary;

                // Replay ordered native transitions, not a copy of the incremental
                // slab or final driver cells. Intermediate paint-back writes remain
                // in this stream even when the released net patch is empty.
                Array<TerrainBrushWrite> births;
                const auto history = driver.terrainBrushHistory();
                PPR_TEST_ASSERT(history.m_dropped == 0u and history_cursor <= history.m_records.size());
                for (const auto &record: history.m_records.subspan(history_cursor)) {
                    PPR_TEST_ASSERT(record.m_world == boundary->m_world_incarnation);
                    PPR_TEST_ASSERT(record.m_released_sequence <= boundary->m_released_sequence);
                    if (const auto *const write = std::get_if<TerrainBrushWrite>(&record.m_event)) {
                        replay_native_write(*write);
                        if (write->m_birth_reserved) {
                            births.push_back(*write);
                        }

                        evidence.push_back(
                            {1u, record.m_stroke, record.m_wave, record.m_segment, record.m_released_sequence,
                                write->m_cell.m_x, write->m_cell.m_y, write->m_old_id, write->m_new_id,
                                std::bit_cast<u32>(write->m_old_k), std::bit_cast<u32>(write->m_new_k),
                                static_cast<u64>(write->m_birth_reserved)});
                    } else if (const auto *const refusal = std::get_if<TerrainBrushCellRefusal>(&record.m_event)) {
                        ++total_refusals;
                        evidence.push_back(
                            {2u, record.m_stroke, record.m_wave, record.m_segment, record.m_released_sequence,
                                refusal->m_cell.m_x, refusal->m_cell.m_y, static_cast<u64>(refusal->m_reason)});
                    } else if (const auto *const range = std::get_if<TerrainBrushWaveRelease>(&record.m_event)) {
                        const auto key = std::pair{record.m_stroke, record.m_wave};
                        const auto found = wave_cursors.find(key);
                        PPR_TEST_ASSERT(range->m_apply_begin <= range->m_apply_end);
                        const u32 area = range->m_width * range->m_height;
                        PPR_TEST_ASSERT(range->m_apply_end <= area and range->m_selected_through <= area);
                        if (found == wave_cursors.end()) {
                            PPR_TEST_ASSERT(not range->m_resumed and range->m_apply_begin == 0u);
                        } else {
                            const auto &last = found->second;
                            PPR_TEST_ASSERT(last.m_remainder == ETerrainWaveRemainder::retained and range->m_resumed);
                            PPR_TEST_ASSERT(range->m_min == last.m_min);
                            PPR_TEST_ASSERT(range->m_width == last.m_width and range->m_height == last.m_height);
                            PPR_TEST_ASSERT(range->m_apply_begin == last.m_apply_end);
                            PPR_TEST_ASSERT(range->m_selected_through >= last.m_selected_through);
                        }

                        if (range->m_remainder == ETerrainWaveRemainder::completed) {
                            PPR_TEST_ASSERT(range->m_apply_end == area);
                        }

                        retained_ranges += range->m_remainder == ETerrainWaveRemainder::retained ? 1u : 0u;
                        resumed_ranges += range->m_resumed ? 1u : 0u;
                        wave_cursors.insert_or_assign(key, *range);
                        evidence.push_back(
                            {3u, record.m_stroke, record.m_wave, record.m_segment, record.m_released_sequence,
                                range->m_apply_begin, range->m_apply_end, range->m_selected_through,
                                static_cast<u64>(range->m_remainder), static_cast<u64>(range->m_resumed),
                                range->m_width, range->m_height});
                    } else if (const auto *const release = std::get_if<TerrainBrushStrokeRelease>(&record.m_event)) {
                        PPR_TEST_ASSERT(release->m_tail_segment != 0u and release->m_wave_end != 0u);
                        evidence.push_back(
                            {5u, record.m_stroke, record.m_released_sequence, release->m_tail_segment,
                                release->m_wave_end});
                    } else {
                        PPR_TEST_ASSERT(false); // No segment refusal is expected for this admitted script.
                    }
                }

                history_cursor = history.m_records.size();
                const auto poses = sim::capture(driver.grid(), driver.registry(), seed).m_bodies;
                if (tick == actor_tick) {
                    PPR_TEST_ASSERT(poses == actor_poses);
                }

                actor_tick = tick;
                actor_poses = poses;

                Array<u32> words(std::size_t{edge} * edge, 0u);
                Array<u64> native_words(words.size(), 0u);
                compareReplayTerrain(reference, driver.grid(), words, native_words);

                if (not previous_native.empty() and native_words != previous_native) {
                    ++terrain_revision;
                    const bool coverage_changed = not std::ranges::equal(
                        words, previous_words, [&](const u32 a, const u32 b) {
                            return catalog.staticCoverage(static_cast<u16>(a)) ==
                                   catalog.staticCoverage(static_cast<u16>(b));
                        });
                    if (coverage_changed) {
                        coverage_revision = terrain_revision;
                    }
                }

                particle_epoch += static_cast<u64>(particles_changed);
                PPR_TEST_ASSERT(driver.terrainRevision() == terrain_revision);
                PPR_TEST_ASSERT(driver.lastCoverageRevision() == coverage_revision);
                PPR_TEST_ASSERT(driver.particleEpoch() == particle_epoch and driver.tickCount() == tick);
                previous_words = words;
                previous_native = std::move(native_words);

                owner.captureCurrent();
                const auto &state = *driver.matterState();
                if (not particles_changed) {
                    PPR_TEST_ASSERT(state.m_records == prior_records and state.m_next_id == next_id);
                    PPR_TEST_ASSERT(state.m_particles.size() == prior_particles.size());
                    for (std::size_t row = 0u; row < prior_particles.size(); ++row) {
                        PPR_TEST_ASSERT(
                            std::bit_cast<std::array<u32, 24u>>(state.m_particles[row]) ==
                            std::bit_cast<std::array<u32, 24u>>(prior_particles[row]));
                    }
                }

                if (not births.empty()) {
                    PPR_TEST_ASSERT(particles_changed);
                    PPR_TEST_ASSERT(state.m_records.size() == prior_records.size() + births.size());
                    PPR_TEST_ASSERT(state.m_next_id == next_id + births.size());
                    PPR_TEST_ASSERT(
                        std::ranges::equal(prior_records, std::span{state.m_records}.first(prior_records.size())));
                    for (std::size_t row = 0u; row < prior_particles.size(); ++row) {
                        PPR_TEST_ASSERT(
                            std::bit_cast<std::array<u32, 24u>>(state.m_particles[row]) ==
                            std::bit_cast<std::array<u32, 24u>>(prior_particles[row]));
                    }

                    for (std::size_t row = 0u; row < births.size(); ++row) {
                        const auto &birth = state.m_records[prior_records.size() + row];
                        const auto &write = births[row];
                        PPR_TEST_ASSERT(birth.m_id == next_id + row and birth.m_material == write.m_old_id);
                        PPR_TEST_ASSERT(birth.m_temperature_k == static_cast<double>(write.m_old_k));
                        PPR_TEST_ASSERT(birth.m_x_m == (write.m_cell.m_x + 0.5) * cell_m);
                        PPR_TEST_ASSERT(birth.m_y_m == (write.m_cell.m_y + 0.5) * cell_m);
                        const auto *const material = catalog.findMaterial(write.m_old_id);
                        PPR_TEST_ASSERT(material != nullptr);
                        const double volume = cell_m * cell_m * driver.referenceThicknessMetres();
                        PPR_TEST_ASSERT(birth.m_volume_m3 == volume);
                        PPR_TEST_ASSERT(birth.m_mass_kg == volume * material->m_reference_density_kg_m3);
                        PPR_TEST_ASSERT(birth.m_bulk_density_kg_m3 == material->m_reference_density_kg_m3);
                        PPR_TEST_ASSERT(birth.m_phase == sim::EGenerationMatter::solid);
                    }
                }

                prior_records = state.m_records;
                prior_particles = state.m_particles;
                next_id = state.m_next_id;
                ledgers.push_back(state.m_records);
                const auto occupancy = driver.occupancyStats();
                evidence.push_back(
                    {4u, tick, terrain_revision, coverage_revision, particle_epoch, boundary->m_released_sequence,
                        occupancy.m_grants, occupancy.m_last_grant_tick.value_or(~u64{0}), state.m_next_id,
                        state.m_records.size(), driver.terrainBrushObservation().m_queued_bends,
                        driver.terrainBrushObservation().m_released_slices});
                evidence.push_back(
                    {6u, source_boundary.m_released_sequence, boundary->m_released_sequence, state.m_identity.m_world,
                        state.m_identity.m_publication, state.m_identity.m_terrain_revision});

                const auto expected = SlabTerrain::create(edge, std::move(words));
                PPR_TEST_ASSERT(expected.has_value());
                const auto actual = driver.releasedStateForTest();
                PPR_TEST_ASSERT(std::ranges::equal(actual.m_slab.staticWords(), expected->staticWords()));
                PPR_TEST_ASSERT(std::ranges::equal(actual.m_slab.caseWords(), expected->caseWords()));
                PPR_TEST_ASSERT(std::ranges::equal(actual.m_slab.tileWords(), expected->tileWords()));
                PPR_TEST_ASSERT(actual.m_slab.nonemptyTiles() == expected->nonemptyTiles());
                for (u32 block = 0u; block < block_edge * block_edge; ++block) {
                    PPR_TEST_ASSERT(actual.m_slab.block(block).m_group_counts == expected->block(block).m_group_counts);
                    PPR_TEST_ASSERT(actual.m_slab.block(block).m_records == expected->block(block).m_records);
                }

                compare_indirect(*expected, *boundary, drop);

                physics::Scene scene;
                PPR_TEST_ASSERT(not scene.initialize({}));
                PPR_DEFER {
                    PPR_TEST_ASSERT(not scene.shutdown());
                };
                auto regenerated = physics::ChunkColliders::install(
                    {static_cast<float>(cell_m), 0.0f, 0.0f, edge, edge});
                PPR_TEST_ASSERT(regenerated.has_value());
                Array<physics::ColliderChunkPos> interest;
                for (const auto chunk: actual.m_collider_interest) {
                    interest.push_back({static_cast<i32>(chunk.m_x), static_cast<i32>(chunk.m_y)});
                }

                PPR_TEST_ASSERT(
                    not regenerated->refreshBlocks(scene, expected->caseWords(), {}, interest, sim::kChunkEdge));
                const auto expected_chains = observeChains(*regenerated, block_edge);
                auto chains = observeChains(actual.m_colliders, block_edge);
                PPR_TEST_ASSERT(not chains.empty() and chains.size() == expected_chains.size());
                for (const auto &[block, geometry]: chains) {
                    PPR_TEST_ASSERT(expected_chains.contains(block));
                    PPR_TEST_ASSERT(
                        std::ranges::equal(geometry | std::views::keys, expected_chains.at(block) | std::views::keys));
                    for (const auto slot: geometry | std::views::values) {
                        PPR_TEST_ASSERT(actual.m_scene.isChunkChainValid(slot.m_handle));
                    }
                }

                for (const auto &[block, geometry]: previous_chains) {
                    const auto current = chains.find(block);
                    for (const auto &[shape, slot]: geometry) {
                        const bool unchanged = current != chains.end() and
                                               current->second.contains(shape) and
                                               current->second.at(shape).m_ordinal == slot.m_ordinal;
                        if (unchanged) {
                            PPR_TEST_ASSERT(current->second.at(shape).m_handle == slot.m_handle);
                        } else {
                            PPR_TEST_ASSERT(not actual.m_scene.isChunkChainValid(slot.m_handle));
                        }
                    }
                }

                previous_chains = std::move(chains);
                if (verify_occupancy) {
                    verify_occupancy();
                }
            };

            const auto compare_occupancy = [&](const matter::EGpuOccupancyProvenance provenance,
                                               const std::span<const sim::MatterParticle> expected_gas) {
                owner.captureCurrent();
                const auto &state = *driver.matterState();
                const auto actual = driver.releasedStateForTest();
                PPR_TEST_ASSERT(actual.m_numerical and actual.m_numerical->m_provenance == provenance);
                PPR_TEST_ASSERT(
                    (actual.m_numerical->m_query_sequence != 0u) ==
                    (provenance == matter::EGpuOccupancyProvenance::fresh_gpu));
                PPR_TEST_ASSERT(actual.m_numerical->m_source.m_epoch == particle_epoch);
                PPR_TEST_ASSERT(actual.m_numerical->m_source.m_count == state.m_particles.size());

                const auto bin = []<typename Coordinate>(Array<u32> &words, const Coordinate x, const Coordinate y) {
                    constexpr auto extent = static_cast<Coordinate>(edge);
                    PPR_TEST_ASSERT(x >= Coordinate{} and y >= Coordinate{} and x <= extent and y <= extent);

                    constexpr std::size_t last_cell = edge - 1u;
                    const auto ix = std::min(static_cast<std::size_t>(x), last_cell);
                    const auto iy = std::min(static_cast<std::size_t>(y), last_cell);
                    const std::size_t bit = iy * edge + ix;
                    words[bit / 32u] |= u32{1} << (bit % 32u);
                };

                Array<u32> numerical((std::size_t{edge} * edge + 31u) / 32u, 0u);
                for (const auto &row: state.m_particles) {
                    bin(numerical, row.m_position_x - kMatterOrigin, row.m_position_y - kMatterOrigin);
                }

                Array<u32> gas(numerical.size(), 0u);
                for (const auto &row: expected_gas) {
                    bin(gas, row.m_x_m / cell_m, row.m_y_m / cell_m);
                }

                PPR_TEST_ASSERT(std::ranges::equal(state.m_gas, expected_gas));
                PPR_TEST_ASSERT(actual.m_numerical->m_words == numerical);
                if (not actual.m_gas_words.empty()) {
                    PPR_TEST_ASSERT(std::ranges::equal(actual.m_gas_words, gas));
                } else {
                    // Gas-only edits invalidate the cached gas scan independently
                    // of a still-valid numerical map. Absence is not a valid map.
                    PPR_TEST_ASSERT(expected_gas.empty());
                }

                // Re-bin an independent upload of the committed numerical centres.
                // The reference solver never consumes the driver's cached bitset.
                const auto indices = matterPropertyIndices(state);
                PPR_TEST_ASSERT(indices.has_value());
                PPR_TEST_ASSERT(not occupancy_reference.prepareReplacement(
                    state.m_particles, {}, occupancy_reference.accounting().m_epoch, {},
                    matter::ETerrainUpdate::replace, {state.m_properties, *indices}));
                occupancy_reference.publishReplacement();

                const auto boundary = *driver.releasedBoundary();
                const matter::GpuOccupancyTicket ticket{
                    {boundary.m_device_owner_id, boundary.m_world_incarnation, particle_epoch,
                        static_cast<u32>(state.m_particles.size()), edge, kMatterOrigin, kMatterOrigin},
                    boundary.m_released_sequence};
                PPR_TEST_ASSERT(not occupancy_reference.bindOccupancySource(
                    occupancy_reference.accounting().m_epoch, ticket.m_source));
                PPR_TEST_ASSERT(not occupancy_reference.beginOccupancy(ticket));
                PPR_TEST_ASSERT(not occupancy_reference.drain());
                const auto binned = occupancy_reference.pollOccupancy(ticket);
                PPR_TEST_ASSERT(binned and binned->m_verdict == matter::EGpuOccupancyVerdict::ready);
                const auto reference_provenance = state.m_particles.empty()
                                                      ? matter::EGpuOccupancyProvenance::validated_cpu
                                                      : matter::EGpuOccupancyProvenance::fresh_gpu;
                PPR_TEST_ASSERT(binned->m_map.m_provenance == reference_provenance);
                PPR_TEST_ASSERT(binned->m_map.m_words == actual.m_numerical->m_words);
            };

            verify_occupancy = [&] {
                const auto actual = driver.releasedStateForTest();
                if (actual.m_numerical) {
                    const auto gas = driver.matterState()->m_gas;
                    compare_occupancy(actual.m_numerical->m_provenance, gas);
                }
            };

            const auto compare_brush = [&](const std::string_view step) {
                const auto history = driver.terrainBrushHistory();
                const bool births = std::ranges::any_of(
                    history.m_records.subspan(history_cursor), [](const auto &record) {
                        const auto *const write = std::get_if<TerrainBrushWrite>(&record.m_event);
                        return write and write->m_birth_reserved;
                    });
                compare(step, births);
            };

            const auto enqueue = [&](const TerrainStrokeCommand &command) {
                PPR_TEST_ASSERT(not driver.beginTerrainStroke(command));
                driver.releaseTerrainStroke(command.m_world, command.m_stroke);
            };

            const auto settle_brush = [&](const std::string_view step) {
                // These scripted half-cell paint/heat/erase commands and the
                // queued one-cell repaint each fit exactly one writer slice.
                PPR_TEST_ASSERT(driver.terrainBrushObservation().m_queued_bends == 1u);
                admit(step, true);
                owner.update(TimeSpan{});
                compare_brush(step);
                PPR_TEST_ASSERT(driver.terrainBrushObservation().m_queued_bends == 0u);
            };

            const auto dig = [&](const std::string_view name, const sim::GlobalCellPos target,
                                 const std::string_view expected_material, const bool drop) {
                const auto step = std::format("{} target=({},{})", name, target.m_x, target.m_y);
                const auto before = reference.getCell(target);
                const auto *const expected = catalog.findMaterial(expected_material);
                const auto *const material = before ? catalog.findMaterial(before->m_element) : nullptr;
                if (not before or
                    not expected or
                    before->m_element != expected->m_numeric_id or
                    not material or
                    not material->m_diggable.value_or(false)) {
                    std::fprintf(
                        stderr,
                        "[whole-state-dig-target] step=%s speed=%u target=%u,%u readable=%u actual_id=%u expected_material=%.*s expected_id=%u diggable=%u tick=%llu terrain_revision=%llu\n",
                        step.c_str(), speed, target.m_x, target.m_y, static_cast<unsigned>(before.has_value()),
                        static_cast<unsigned>(before ? before->m_element : 0u),
                        static_cast<int>(expected_material.size()), expected_material.data(),
                        static_cast<unsigned>(expected ? expected->m_numeric_id : 0u),
                        static_cast<unsigned>(material and material->m_diggable.value_or(false)),
                        static_cast<unsigned long long>(tick), static_cast<unsigned long long>(terrain_revision));
                    std::fflush(stderr);
                }

                PPR_TEST_ASSERT(before and before->m_element != 0u);
                PPR_TEST_ASSERT(expected and before->m_element == expected->m_numeric_id);
                PPR_TEST_ASSERT(material and material->m_diggable.value_or(false));

                const auto &source = *driver.matterState();
                const auto prefix = source.m_records;
                const auto numerical_prefix = source.m_particles;
                const u64 birth_id = source.m_next_id;
                const auto grants_before = driver.occupancyStats().m_grants;

                PPR_TEST_ASSERT(not driver.requestDig(target, 1u, 1u));
                admit(step, true);
                owner.update(TimeSpan{});

                // Snapshot the matching acknowledged edit before compare() can
                // run demand snapshots or any subsequent service operation.
                const auto append_accounting = owner.m_runtime.accounting();
                PPR_TEST_ASSERT(append_accounting.has_value());
                const auto *const acknowledged_state = driver.matterState();
                PPR_TEST_ASSERT(acknowledged_state != nullptr);
                const auto &acknowledged = *acknowledged_state;
                const i64 emitted_rows = static_cast<i64>(acknowledged.m_records.size()) -
                                         static_cast<i64>(prefix.size());
                const auto reserved_births = std::ranges::count_if(
                    driver.terrainBrushHistory().m_records.subspan(history_cursor), [](const auto &record) {
                        const auto *const write = std::get_if<TerrainBrushWrite>(&record.m_event);
                        return write and write->m_birth_reserved;
                    });
                const auto acknowledged_view = driver.particleView();
                const auto acknowledged_boundary = driver.releasedBoundary();
                std::fprintf(
                    stderr,
                    "[whole-state-dig-append] step=%s speed=%u source=acknowledged-paused-edit upload_bytes=%llu copy_bytes=%llu records_before=%zu records_after=%zu next_id_before=%llu next_id_after=%llu emitted_rows=%lld reserved_births=%lld gpu_rows=%u semantic_row_bytes=%zu device_row_bytes=%zu grants_before=%llu grants_after=%llu tick=%llu sequence=%llu accounting_epoch=%llu view_epoch=%llu\n",
                    step.c_str(), speed,
                    static_cast<unsigned long long>(append_accounting->m_last_particle_upload_bytes),
                    static_cast<unsigned long long>(append_accounting->m_last_particle_copy_bytes), prefix.size(),
                    acknowledged.m_records.size(), static_cast<unsigned long long>(birth_id),
                    static_cast<unsigned long long>(acknowledged.m_next_id), static_cast<long long>(emitted_rows),
                    static_cast<long long>(reserved_births), append_accounting->m_particle_count,
                    sizeof(matter::GpuParticle), sizeof(matter::ParticleWrite) + sizeof(matter::ParticleReadonly),
                    static_cast<unsigned long long>(grants_before),
                    static_cast<unsigned long long>(driver.occupancyStats().m_grants),
                    static_cast<unsigned long long>(driver.tickCount()),
                    static_cast<unsigned long long>(
                        acknowledged_boundary ? acknowledged_boundary->m_released_sequence : 0u),
                    static_cast<unsigned long long>(append_accounting->m_epoch),
                    static_cast<unsigned long long>(acknowledged_view ? acknowledged_view->m_device_epoch : 0u));
                std::fflush(stderr);

                PPR_TEST_ASSERT(
                    driver.paused() and not driver.physicsPending() and not owner.m_runtime.requestPending());
                PPR_TEST_ASSERT(acknowledged_boundary.has_value() and not owner.m_runtime.worldWriterTicket());
                PPR_TEST_ASSERT(
                    not expected_releases.empty() and
                    acknowledged_boundary->m_released_sequence == expected_releases.front().first);
                PPR_TEST_ASSERT(acknowledged_view and acknowledged_view->m_device_epoch == append_accounting->m_epoch);
                PPR_TEST_ASSERT(append_accounting->m_particle_count == acknowledged.m_records.size());
                PPR_TEST_ASSERT(emitted_rows == 1 and reserved_births == 1);
                compare(step, true, drop);

                owner.captureCurrent();
                const auto &published = *driver.matterState();
                PPR_TEST_ASSERT(
                    published.m_records.size() == prefix.size() + 1u and published.m_next_id == birth_id + 1u);
                PPR_TEST_ASSERT(std::ranges::equal(prefix, std::span{published.m_records}.first(prefix.size())));
                PPR_TEST_ASSERT(published.m_particles.size() == numerical_prefix.size() + 1u);
                PPR_TEST_ASSERT(
                    std::ranges::equal(
                        numerical_prefix, std::span{published.m_particles}.first(numerical_prefix.size()),
                        [](const auto &before, const auto &after) {
                            return std::bit_cast<std::array<u32, 24u>>(before) ==
                                   std::bit_cast<std::array<u32, 24u>>(after);
                        }));

                const auto &birth = published.m_records.back();
                PPR_TEST_ASSERT(birth.m_id == birth_id and birth.m_material == before->m_element);
                PPR_TEST_ASSERT(birth.m_x_m == (target.m_x + 0.5) * published.m_cell_metres);
                PPR_TEST_ASSERT(birth.m_y_m == (target.m_y + 0.5) * published.m_cell_metres);
                return std::pair{*append_accounting, emitted_rows};
            };

            compare("initial restored state", false);
            compare_occupancy(matter::EGpuOccupancyProvenance::paused_union, saved->m_current_matter.m_gas);
            const auto initial_grants = driver.occupancyStats().m_grants;
            dig("initial gas/moving-row dig", {4u, 12u}, "sandstone", true);
            PPR_TEST_ASSERT(driver.occupancyStats().m_grants == initial_grants);
            compare_occupancy(matter::EGpuOccupancyProvenance::paused_union, saved->m_current_matter.m_gas);

            // Motion invalidates the map. A paused dig publishes debris without
            // fetching a replacement map. Leave the first dig unacknowledged.
            const auto dig_revision = terrain_revision;
            admit("initial motion tick", true);
            owner.step();
            owner.completeTick();
            ++tick;
            compare("initial motion tick", true);
            PPR_TEST_ASSERT(not driver.releasedStateForTest().m_numerical);

            const auto before_dig_occupancy = driver.occupancyStats();
            const auto before_append = driver.particleView();
            PPR_TEST_ASSERT(before_append and driver.paused());
            dig("invalidated-map paused dig", {6u, 12u}, "sandstone", false);

            const auto after_dig_occupancy = driver.occupancyStats();
            PPR_TEST_ASSERT(after_dig_occupancy.m_grants == before_dig_occupancy.m_grants);
            PPR_TEST_ASSERT(after_dig_occupancy.m_last_grant_tick == before_dig_occupancy.m_last_grant_tick);
            PPR_TEST_ASSERT(not driver.releasedStateForTest().m_numerical);
            const auto after_append = driver.particleView();
            PPR_TEST_ASSERT(after_append and after_append->current() and not before_append->current());

            driver.ackSlabRevision(dig_revision);
            const auto pending = driver.captureSlab(*previous, false);
            PPR_TEST_ASSERT(
                pending and pending->m_revision == terrain_revision and not pending->m_edits.m_blocks.empty());
            compare("old slab acknowledgement", false);

            // A running cache miss at source tick 1 must wait for tick 8. The
            // independent repaint is already queued, but cannot pass the head.
            const auto *const sandstone = catalog.findMaterial("sandstone");
            const auto *const glass = catalog.findMaterial("glass");
            PPR_TEST_ASSERT(sandstone and glass);
            PPR_TEST_ASSERT(
                catalog.staticCoverage(stone->m_numeric_id) == catalog.staticCoverage(sandstone->m_numeric_id));
            PPR_TEST_ASSERT(catalog.staticCoverage(stone->m_numeric_id) != catalog.staticCoverage(glass->m_numeric_id));
            PPR_TEST_ASSERT(tick == 1u and not driver.releasedStateForTest().m_numerical);
            const auto head_grants = driver.occupancyStats().m_grants;
            const auto head_refusals = total_refusals;
            const auto head_history = history_cursor;
            constexpr sim::GlobalCellPos crossing_candidate{125u, 81u};
            const auto centre_bin = [](const matter::GpuParticle &particle) {
                return sim::GlobalCellPos{
                    static_cast<u32>(std::floor(particle.m_position_x - kMatterOrigin)),
                    static_cast<u32>(std::floor(particle.m_position_y - kMatterOrigin))};
            };
            const auto blocks_candidate = [&](const matter::GpuParticle &particle) {
                const auto bin = centre_bin(particle);
                return bin.m_x + 1u >= crossing_candidate.m_x and
                       bin.m_x <= crossing_candidate.m_x + 1u and
                       bin.m_y + 1u >= crossing_candidate.m_y and
                       bin.m_y <= crossing_candidate.m_y + 1u;
            };
            const auto requested_bin = centre_bin(driver.matterState()->m_particles.front());
            const auto crossing_id = driver.matterState()->m_records.front().m_id;
            PPR_TEST_ASSERT(blocks_candidate(driver.matterState()->m_particles.front()));
            enqueue(
                {.m_world = previous->m_world_incarnation,
                    .m_stroke = 1u,
                    .m_first_wave = 1u,
                    .m_point = {128.5, 80.5},
                    .m_radius = 4.0,
                    .m_element = sandstone->m_numeric_id,
                    .m_tool = ETerrainBrush::add});
            enqueue(
                {.m_world = previous->m_world_incarnation,
                    .m_stroke = 2u,
                    .m_first_wave = 1u,
                    .m_point = {8.5, 12.5},
                    .m_radius = 0.5,
                    .m_element = stone->m_numeric_id,
                    .m_tool = ETerrainBrush::paint});

            driver.setPaused(false);
            const auto period = TimeSpan{std::chrono::seconds{1}} / 60u;
            const auto elapsed = period * 2 / speed + TimeSpan{1};
            bool checked_query_yield{};
            for (u64 source_tick = 1u; source_tick <= 8u; ++source_tick) {
                PPR_TEST_ASSERT(tick == source_tick);
                if (source_tick == 8u) {
                    const auto &state = *driver.matterState();
                    const auto granted_bin = centre_bin(state.m_particles.front());
                    PPR_TEST_ASSERT(state.m_records.front().m_id == crossing_id);
                    PPR_TEST_ASSERT(requested_bin != granted_bin);
                    PPR_TEST_ASSERT(not std::ranges::any_of(state.m_particles, blocks_candidate));
                    _.log(
                        std::format(
                            "whole-state-crossing speed={} id={} request_tick=1 request_bin={},{} grant_tick=8 grant_bin={},{} candidate={},{} blocked_before=true blocked_at_grant=false",
                            speed, crossing_id, requested_bin.m_x, requested_bin.m_y, granted_bin.m_x, granted_bin.m_y,
                            crossing_candidate.m_x, crossing_candidate.m_y));
                    evidence.push_back(
                        {8u, crossing_id, 1u, requested_bin.m_x, requested_bin.m_y, 8u, granted_bin.m_x,
                            granted_bin.m_y, crossing_candidate.m_x, crossing_candidate.m_y});
                }

                // One growth preflight is admitted at every source tick. At
                // 1..7 it has no net writes and is abandoned for lack of credit.
                // At 8 it releases separately, before the physical tick ticket.
                const auto step = std::format("growth source tick {}", source_tick);
                admit(step, source_tick == 8u);
                admit(std::format("physical tick from {}", source_tick), true);
                PPR_TEST_ASSERT(not driver.update(elapsed));
                for (;;) {
                    const auto current_tick = driver.tickCount();
                    PPR_TEST_ASSERT(current_tick == source_tick or current_tick == source_tick + 1u);
                    const auto boundary = driver.releasedBoundary();
                    if (boundary and
                        (boundary != previous or driver.terrainBrushHistory().m_records.size() != history_cursor)) {
                        const bool solved = current_tick != tick;
                        tick = current_tick;
                        compare(step, solved);
                    }

                    if (source_tick < 8u) {
                        PPR_TEST_ASSERT(driver.occupancyStats().m_grants == head_grants);
                        PPR_TEST_ASSERT(total_refusals == head_refusals);
                        PPR_TEST_ASSERT(driver.grid().getCell({8u, 12u})->m_element != stone->m_numeric_id);
                        PPR_TEST_ASSERT(driver.grid().getCell({124u, 80u})->m_element == 0u);
                        for (const auto &record: driver.terrainBrushHistory().m_records.subspan(head_history)) {
                            PPR_TEST_ASSERT(not std::holds_alternative<TerrainBrushWrite>(record.m_event));
                            PPR_TEST_ASSERT(not std::holds_alternative<TerrainBrushCellRefusal>(record.m_event));
                        }
                    }

                    if (current_tick == source_tick + 1u) {
                        break;
                    }

                    // Duplicate service wakes while the granted census is late
                    // cannot advance the sealed source or publish refusals.
                    if (boundary and
                        source_tick == 8u and
                        not checked_query_yield and
                        driver.occupancyStats().m_grants == head_grants + 1u and
                        not driver.releasedStateForTest().m_numerical) {
                        const auto refused = driver.terrainBrushObservation().m_refused;
                        const auto released = driver.releasedBoundary();
                        PPR_TEST_ASSERT(not driver.update(TimeSpan{}));
                        PPR_TEST_ASSERT(driver.tickCount() == source_tick);
                        PPR_TEST_ASSERT(driver.terrainBrushObservation().m_refused == refused);
                        const auto writer = owner.m_runtime.worldWriterTicket();
                        PPR_TEST_ASSERT(
                            driver.releasedBoundary() == released or (writer and writer->m_source == *released));
                        checked_query_yield = true;
                    } else {
                        PPR_TEST_ASSERT(not driver.update(TimeSpan{}));
                    }

                    std::this_thread::yield();
                }
            }

            driver.setPaused(true);
            PPR_TEST_ASSERT(checked_query_yield and tick == 9u);
            PPR_TEST_ASSERT(driver.occupancyStats().m_last_grant_tick == 8u);
            PPR_TEST_ASSERT(driver.occupancyStats().m_credit_deferrals >= 7u);
            PPR_TEST_ASSERT(total_refusals > head_refusals);
            PPR_TEST_ASSERT(driver.grid().getCell({128u, 84u})->m_element == sandstone->m_numeric_id);
            PPR_TEST_ASSERT(driver.grid().getCell({132u, 80u})->m_element == sandstone->m_numeric_id);
            PPR_TEST_ASSERT(driver.grid().getCell(crossing_candidate)->m_element == sandstone->m_numeric_id);
            PPR_TEST_ASSERT(driver.terrainBrushObservation().m_queued_bends == 1u);
            const auto seam_chains = observeChains(driver.releasedStateForTest().m_colliders, block_edge);
            for (const i32 x: {7, 8}) {
                PPR_TEST_ASSERT(std::ranges::any_of(seam_chains | std::views::keys, [x](const auto block) {
                    return block.m_x == x and (block.m_y == 4 or block.m_y == 5);
                }));
            }

            settle_brush("queued opaque repaint after growth");
            PPR_TEST_ASSERT(driver.grid().getCell({8u, 12u})->m_element == stone->m_numeric_id);

            // Growth needs exact clearance against the current resident rows.
            const auto *const housing = catalog.findMaterial("showcase_housing");
            PPR_TEST_ASSERT(housing != nullptr);
            constexpr sim::GlobalCellPos growth{kLightingSceneWidth + 4u, kLightingSceneHeight + 28u};
            const auto before_growth = reference.getCell(growth);
            PPR_TEST_ASSERT(before_growth and before_growth->m_element == 0u);

            const TerrainStrokeCommand add{
                .m_world = previous->m_world_incarnation,
                .m_stroke = 3u,
                .m_point = {growth.m_x + 0.5, growth.m_y + 0.5},
                .m_radius = 0.5,
                .m_element = housing->m_numeric_id,
                .m_tool = ETerrainBrush::add};
            PPR_TEST_ASSERT(not driver.beginTerrainStroke(add));
            driver.releaseTerrainStroke(add.m_world, add.m_stroke);
            admit("paused clearance growth", true);
            owner.update(TimeSpan{});

            const auto occupancy = driver.occupancyStats();
            PPR_TEST_ASSERT(
                occupancy.m_grants == after_dig_occupancy.m_grants + 2u and occupancy.m_last_grant_tick == tick);
            const auto accounting = owner.m_runtime.accounting();
            PPR_TEST_ASSERT(
                accounting and accounting->m_last_occupancy_copy_bytes ==
                                   sizeof(matter::GpuOccupancyStatus) + (std::size_t{edge} * edge / 32u) * sizeof(u32));
            compare("paused clearance growth", false);
            compare_occupancy(matter::EGpuOccupancyProvenance::fresh_gpu, saved->m_current_matter.m_gas);

            // Opaque repaint, optical transition, and a representable Kelvin delta
            // have deliberately different coverage/version effects.
            TerrainStrokeCommand repaint{
                .m_world = previous->m_world_incarnation,
                .m_stroke = 4u,
                .m_first_wave = 1u,
                .m_point = {132.5, 80.5},
                .m_radius = 0.5,
                .m_element = stone->m_numeric_id,
                .m_tool = ETerrainBrush::paint};
            auto old_terrain = terrain_revision;
            auto old_coverage = coverage_revision;
            enqueue(repaint);
            settle_brush("same-class opaque repaint");
            PPR_TEST_ASSERT(terrain_revision == old_terrain + 1u and coverage_revision == old_coverage);

            ++repaint.m_stroke;
            repaint.m_element = glass->m_numeric_id;
            enqueue(repaint);
            settle_brush("stone to optical glass");
            PPR_TEST_ASSERT(terrain_revision == old_terrain + 2u and coverage_revision == terrain_revision);

            ++repaint.m_stroke;
            repaint.m_tool = ETerrainBrush::heat;
            repaint.m_kelvin = 100.0;
            old_terrain = terrain_revision;
            old_coverage = coverage_revision;
            enqueue(repaint);
            settle_brush("representable Kelvin heat");
            PPR_TEST_ASSERT(terrain_revision == old_terrain + 1u and coverage_revision == old_coverage);

            // Reference ordered-stream batch, not two normal driver commands:
            // the public driver admits only its FIFO head per writer batch.
            // Keep both transitions, coalesce once, and compare the resulting
            // empty native patch against the unchanged released CPU/device state.
            {
                constexpr sim::GlobalCellPos cell{132u, 80u};
                const auto old = reference.getCell(cell);
                PPR_TEST_ASSERT(old and old->m_element == glass->m_numeric_id);
                const auto before_history = driver.terrainBrushHistory().m_records.size();
                const std::array<TerrainBrushWrite, 2u> batch{
                    TerrainBrushWrite{
                        cell, old->m_element, stone->m_numeric_id, false, old->m_temperature, old->m_temperature},
                    TerrainBrushWrite{
                        cell, stone->m_numeric_id, old->m_element, false, old->m_temperature, old->m_temperature}};
                std::map<u32, SlabCellWrite> net;
                for (const auto &write: batch) {
                    replay_native_write(write);
                    const u32 key = (write.m_cell.m_y << 16u) | write.m_cell.m_x;
                    auto &merged = net.try_emplace(
                                          key,
                                          SlabCellWrite{
                                              key, write.m_old_id, write.m_new_id, write.m_old_k, write.m_new_k})
                                       .first->second;
                    merged.m_new_id = write.m_new_id;
                    merged.m_new_k = write.m_new_k;
                    if (merged.m_old_id == merged.m_new_id and merged.m_old_k == merged.m_new_k) {
                        net.erase(key);
                    }

                    evidence.push_back(
                        {7u, 1u, cell.m_x, cell.m_y, write.m_old_id, write.m_new_id, std::bit_cast<u32>(write.m_old_k),
                            std::bit_cast<u32>(write.m_new_k)});
                }

                PPR_TEST_ASSERT(net.empty());
                const Array<SlabCellWrite> net_writes;
                const auto prepared = driver.releasedStateForTest().m_slab.prepareFromMirror(net_writes);
                PPR_TEST_ASSERT(prepared.has_value());
                PPR_TEST_ASSERT(prepared->m_static.m_words.empty() and prepared->m_static.m_ranges.empty());
                PPR_TEST_ASSERT(prepared->m_masks.m_words.empty() and prepared->m_masks.m_ranges.empty());
                PPR_TEST_ASSERT(prepared->m_tiles.m_words.empty() and prepared->m_tiles.m_ranges.empty());
                PPR_TEST_ASSERT(prepared->m_changed_duals.empty() and prepared->m_blocks.empty());
                PPR_TEST_ASSERT(prepared->m_nonempty_tiles == driver.releasedStateForTest().m_slab.nonemptyTiles());
                PPR_TEST_ASSERT(driver.terrainBrushHistory().m_records.size() == before_history);
                compare("reference ordered-stream paint/back batch (no driver input)", false);
                _.log(
                    "whole-state-paint-back source=reference-ordered-stream transitions=2 net_writes=0 driver_commands=0");
            }

            const auto before_gas = driver.releasedStateForTest();
            const auto numerical = before_gas.m_numerical;
            const auto gas_token = before_gas.m_gas_token;
            PPR_TEST_ASSERT(numerical.has_value() and not before_gas.m_gas_words.empty());
            PPR_TEST_ASSERT(not driver.requestParticleTool(
                {.m_x_m = gas_seed.m_x_m,
                    .m_y_m = gas_seed.m_y_m,
                    .m_radius_m = 0.5,
                    .m_kind = EParticleToolKind::destroy}));
            admit("gas-only destruction", true);
            owner.update(TimeSpan{});
            compare("gas-only destruction", false);
            PPR_TEST_ASSERT(driver.matterState() and driver.matterState()->m_gas.empty());
            const auto after_gas = driver.releasedStateForTest();
            PPR_TEST_ASSERT(after_gas.m_gas_token == gas_token + 1u and after_gas.m_gas_words.empty());
            PPR_TEST_ASSERT(after_gas.m_numerical and after_gas.m_numerical->m_source == numerical->m_source);
            PPR_TEST_ASSERT(after_gas.m_numerical->m_words == numerical->m_words);

            // The showcase door supports an empty inventory. Remove the moving
            // rows only after verifying the dig and gas edits with them present.
            const auto empty_next_id = driver.matterState()->m_next_id;
            PPR_TEST_ASSERT(not driver.requestParticleTool({24.0, 20.0, 32.0, 0u, 0u, EParticleToolKind::destroy}));
            admit("moving inventory destruction", true);
            owner.update(TimeSpan{});
            compare("moving inventory destruction", true);

            const auto *const empty = driver.matterState();
            PPR_TEST_ASSERT(empty and empty->m_records.empty() and empty->m_gas.empty());
            PPR_TEST_ASSERT(empty->m_profile.m_particle_count == 0u and empty->m_next_id == empty_next_id);

            const auto door_snapshot = driver.prepareServiceDoorSnapshot();
            PPR_TEST_ASSERT(door_snapshot and *door_snapshot);
            const auto door = driver.requestServiceDoor(true, driver.lightingRevision());
            PPR_TEST_ASSERT(door.has_value());
            admit("service door lock", true);
            for (;;) {
                const auto committed = driver.advanceServiceDoor(*door);
                PPR_TEST_ASSERT(committed.has_value());
                if (*committed) {
                    break;
                }

                std::this_thread::yield();
            }

            const auto duplicate = driver.advanceServiceDoor(*door);
            PPR_TEST_ASSERT(duplicate and *duplicate);
            PPR_TEST_ASSERT(not driver.finishServiceDoor(*door));
            const auto stale = driver.advanceServiceDoor(*door);
            PPR_TEST_ASSERT(not stale and stale.error() == std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(driver.serviceDoorClosed());

            compare("service door lock and duplicate completion", false);
            compare_occupancy(matter::EGpuOccupancyProvenance::validated_cpu, {});

            const auto service = [&](const std::string_view step, const auto request) {
                const auto ready = driver.prepareServiceDoorSnapshot();
                PPR_TEST_ASSERT(ready and *ready);
                const auto revision = request();
                PPR_TEST_ASSERT(revision.has_value());
                admit(step, true);
                for (;;) {
                    const auto committed = driver.advanceServiceDoor(*revision);
                    PPR_TEST_ASSERT(committed.has_value());
                    if (*committed) {
                        break;
                    }

                    std::this_thread::yield();
                }

                const auto released = driver.releasedBoundary();
                const auto count = driver.terrainBrushHistory().m_records.size();
                const auto duplicate = driver.advanceServiceDoor(*revision);
                PPR_TEST_ASSERT(duplicate and *duplicate and driver.releasedBoundary() == released);
                PPR_TEST_ASSERT(driver.terrainBrushHistory().m_records.size() == count);
                PPR_TEST_ASSERT(not driver.finishServiceDoor(*revision));
                const auto stale = driver.advanceServiceDoor(*revision);
                PPR_TEST_ASSERT(not stale and stale.error() == std::errc::operation_not_permitted);
                compare(step, false);
            };

            service("service lamp off", [&] { return driver.requestServiceLamp(false, driver.lightingRevision()); });
            PPR_TEST_ASSERT(not driver.serviceLampEnabled());
            service("service lamp relocation", [&] {
                return driver.requestServiceLampPosition(
                    ColonyDriver::EServiceLampPosition::alternate, driver.lightingRevision());
            });
            PPR_TEST_ASSERT(driver.serviceLampPosition() == ColonyDriver::EServiceLampPosition::alternate);
            service("service lamp on", [&] { return driver.requestServiceLamp(true, driver.lightingRevision()); });
            PPR_TEST_ASSERT(driver.serviceLampEnabled() and driver.serviceDoorClosed());

            // The reference freezes its selection before any slice is admitted.
            // It models only the documented row/cell visit and write caps, never
            // reads a production erosion mask, and checks every released range.
            const auto erosion = [&](const u64 stroke, const u32 centre_y, const bool debris) {
                constexpr u32 width = 49u, area = width * width;
                std::array<bool, area> selected{};
                Array<sim::GlobalCellPos> removals;
                for (u32 index = 0u; index < area; ++index) {
                    const sim::GlobalCellPos pos{104u + index % width, centre_y - 24u + index / width};
                    const i32 dx = static_cast<i32>(pos.m_x) - 128;
                    const i32 dy = static_cast<i32>(pos.m_y) - static_cast<i32>(centre_y);
                    const auto old = reference.getCell(pos);
                    PPR_TEST_ASSERT(old.has_value());
                    if (dx * dx + dy * dy > 24 * 24 or old->m_element == 0u) {
                        continue;
                    }

                    u32 neighbours{};
                    for (i32 oy = -1; oy <= 1; ++oy) {
                        for (i32 ox = -1; ox <= 1; ++ox) {
                            if (ox == 0 and oy == 0) {
                                continue;
                            }

                            const auto neighbour = reference.getCell(
                                {static_cast<u32>(static_cast<i32>(pos.m_x) + ox),
                                    static_cast<u32>(static_cast<i32>(pos.m_y) + oy)});
                            PPR_TEST_ASSERT(neighbour.has_value());
                            neighbours += neighbour->m_element != 0u ? 1u : 0u;
                        }
                    }

                    u32 hash = 2166136261u;
                    for (const u32 word: std::array{
                             static_cast<u32>(seed), 0u, static_cast<u32>(stroke), 0u, 1u, 0u, pos.m_x, pos.m_y}) {
                        for (u32 shift = 0u; shift != 32u; shift += 8u) {
                            hash ^= (word >> shift) & 255u;
                            hash *= 16777619u;
                        }
                    }

                    selected[index] = neighbours != 8u and
                                      (neighbours < 4u or (hash & 255u) < (dx * dx + dy * dy <= 12 * 12 ? 192u : 96u));
                    if (selected[index]) {
                        removals.push_back(pos);
                    }
                }

                PPR_TEST_ASSERT(removals.size() > 256u);
                Array<TerrainBrushWaveRelease> ranges;
                Array<std::array<u32, 2u>> usages;
                u32 select{}, apply{};
                bool select_row{}, apply_row{}, resumed{};
                do {
                    u32 visits = resumed ? 0u : 1u;
                    u32 writes{};
                    const auto begin = apply;
                    const auto visit = [&](const u32 index, bool &row) {
                        if (index % width == 0u and not row) {
                            if (visits == 1024u) {
                                return false;
                            }

                            ++visits;
                            row = true;
                        }

                        if (visits == 1024u) {
                            return false;
                        }

                        ++visits;
                        return true;
                    };
                    while (select < area and visit(select, select_row)) {
                        ++select;
                        select_row = select % width != 0u;
                    }

                    if (select == area) {
                        while (apply < area and visit(apply, apply_row)) {
                            if (selected[apply] and writes == 256u) {
                                break;
                            }

                            writes += selected[apply] ? 1u : 0u;
                            ++apply;
                            apply_row = apply % width != 0u;
                        }
                    }

                    ranges.push_back(
                        {{104u, centre_y - 24u}, width, width, begin, apply, select,
                            apply == area ? ETerrainWaveRemainder::completed : ETerrainWaveRemainder::retained,
                            resumed});
                    usages.push_back({visits, writes});
                    resumed = true;
                    PPR_TEST_ASSERT(ranges.size() <= 8u);
                } while (apply != area);

                PPR_TEST_ASSERT(ranges.size() > 1u);
                const auto epoch = particle_epoch;
                const auto ledger = driver.matterState()->m_records;
                const auto birth_id = driver.matterState()->m_next_id;
                enqueue(
                    {.m_world = previous->m_world_incarnation,
                        .m_stroke = stroke,
                        .m_first_wave = 1u,
                        .m_point = {128.5, centre_y + 0.5},
                        .m_radius = 24.0,
                        .m_tool = ETerrainBrush::erode,
                        .m_spawn_debris = debris});

                std::size_t removal{}, range_index{};
                u64 birth_slices{};
                bool hit_visit_cap{}, hit_write_cap{};
                do {
                    PPR_TEST_ASSERT(range_index < ranges.size());
                    const auto first = history_cursor;
                    const auto previous_range = range_index;
                    const auto step = std::format("erosion stroke {} slice {}", stroke, previous_range);
                    admit(step, usages[previous_range][1u] != 0u);
                    owner.update(TimeSpan{});

                    bool emitted{};
                    for (const auto &record: driver.terrainBrushHistory().m_records.subspan(first)) {
                        if (const auto *const write = std::get_if<TerrainBrushWrite>(&record.m_event)) {
                            PPR_TEST_ASSERT(record.m_stroke == stroke and record.m_wave == 1u);
                            PPR_TEST_ASSERT(removal < removals.size() and write->m_cell == removals[removal++]);
                            PPR_TEST_ASSERT(write->m_old_id == stone->m_numeric_id and write->m_new_id == 0u);
                            PPR_TEST_ASSERT(write->m_birth_reserved == debris);
                            emitted = emitted or write->m_birth_reserved;
                        } else if (const auto *const range = std::get_if<TerrainBrushWaveRelease>(&record.m_event)) {
                            PPR_TEST_ASSERT(range_index < ranges.size());
                            const auto &expected = ranges[range_index++];
                            PPR_TEST_ASSERT(range->m_min == expected.m_min);
                            PPR_TEST_ASSERT(
                                range->m_width == expected.m_width and range->m_height == expected.m_height);
                            PPR_TEST_ASSERT(range->m_apply_begin == expected.m_apply_begin);
                            PPR_TEST_ASSERT(range->m_apply_end == expected.m_apply_end);
                            PPR_TEST_ASSERT(range->m_selected_through == expected.m_selected_through);
                            PPR_TEST_ASSERT(
                                range->m_remainder == expected.m_remainder and range->m_resumed == expected.m_resumed);
                        }
                    }

                    birth_slices += emitted ? 1u : 0u;
                    const auto usage = driver.terrainBrushObservation().m_last_slice;
                    PPR_TEST_ASSERT(usage.m_visits <= 1024u and usage.m_writes <= 256u);
                    PPR_TEST_ASSERT(usage.m_visits == usages[previous_range][0u]);
                    PPR_TEST_ASSERT(usage.m_writes == usages[previous_range][1u]);
                    hit_visit_cap = hit_visit_cap or usage.m_visits == 1024u;
                    hit_write_cap = hit_write_cap or usage.m_writes == 256u;
                    compare_brush(step);
                    PPR_TEST_ASSERT(range_index == previous_range + 1u and range_index <= ranges.size());
                } while (driver.terrainBrushObservation().m_queued_bends != 0u);

                PPR_TEST_ASSERT(removal == removals.size() and range_index == ranges.size());
                PPR_TEST_ASSERT(hit_visit_cap and hit_write_cap);
                PPR_TEST_ASSERT(particle_epoch == epoch + birth_slices);
                const auto &state = *driver.matterState();
                PPR_TEST_ASSERT(state.m_next_id == birth_id + (debris ? removals.size() : 0u));
                if (not debris) {
                    PPR_TEST_ASSERT(state.m_records == ledger and birth_slices == 0u);
                }
            };

            erosion(7u, 128u, true);
            erosion(8u, 192u, false);

            // Removing the isolated final cell empties its complete instance owner;
            // compare() checks the full zero tail on CPU and in device memory.
            constexpr u32 empty_owner = (80u / kSlabBlockEdge) * block_edge + 200u / kSlabBlockEdge;
            const auto &before_empty = driver.releasedStateForTest().m_slab.block(empty_owner);
            PPR_TEST_ASSERT(
                std::ranges::any_of(before_empty.m_group_counts, [](const auto count) { return count != 0u; }));
            enqueue(
                {.m_world = previous->m_world_incarnation,
                    .m_stroke = 9u,
                    .m_first_wave = 1u,
                    .m_point = {200.5, 80.5},
                    .m_radius = 0.5,
                    .m_tool = ETerrainBrush::erode,
                    .m_spawn_debris = false});
            settle_brush("last instance removal");
            const auto &empty_block = driver.releasedStateForTest().m_slab.block(empty_owner);
            PPR_TEST_ASSERT(
                std::ranges::all_of(empty_block.m_group_counts, [](const auto count) { return count == 0u; }));

            const auto before_suffix = driver.particleView();
            const auto suffix_grants = driver.occupancyStats().m_grants;
            PPR_TEST_ASSERT(before_suffix.has_value());
            PPR_TEST_ASSERT(
                before_suffix->m_numerical->getDesc().size / kGridParticleNumericalStride >
                driver.matterState()->m_records.size());
            // Growth filled this cell, then repaint/heat left diggable glass.
            // Both erosion coupons and service edits are disjoint from it.
            const auto suffix_acknowledgement = dig("reserved suffix append dig", {132u, 80u}, "glass", false);
            const auto after_suffix = driver.particleView();
            PPR_TEST_ASSERT(before_suffix.has_value() and after_suffix.has_value());
            PPR_TEST_ASSERT(before_suffix->m_numerical.get() == after_suffix->m_numerical.get());
            PPR_TEST_ASSERT(before_suffix->m_readonly.get() == after_suffix->m_readonly.get());
            PPR_TEST_ASSERT(not before_suffix->current() and after_suffix->current());
            const auto &suffix_accounting = suffix_acknowledgement.first;
            PPR_TEST_ASSERT(suffix_acknowledgement.second == 1);
            PPR_TEST_ASSERT(suffix_accounting.m_last_particle_copy_bytes == 0u);
            // The immutable device row adds a material-table index absent from
            // the semantic GpuParticle. Count one hot+cold row, not sizeof(GpuParticle).
            constexpr u64 suffix_row_bytes = sizeof(matter::ParticleWrite) + sizeof(matter::ParticleReadonly);
            PPR_TEST_ASSERT(suffix_accounting.m_last_particle_upload_bytes == suffix_row_bytes);
            PPR_TEST_ASSERT(driver.occupancyStats().m_grants == suffix_grants);
            compare_occupancy(matter::EGpuOccupancyProvenance::paused_union, {});

            owner.update(TimeSpan{});
            compare("final idle update", false);
            PPR_TEST_ASSERT(expected_releases.empty());
            PPR_TEST_ASSERT(retained_ranges > 0u and resumed_ranges > 0u);
            for (const auto &range: wave_cursors | std::views::values) {
                PPR_TEST_ASSERT(range.m_remainder == ETerrainWaveRemainder::completed);
            }

            _.log(
                std::format(
                    "whole-state replay speed={} tick={} grants={} refusals={} retained={} resumed={} ledger_rows={}",
                    speed, tick, driver.occupancyStats().m_grants, total_refusals, retained_ranges, resumed_ranges,
                    driver.matterState()->m_records.size()));
            if (speed == 1u) {
                baseline = std::move(evidence);
                baseline_ledgers = std::move(ledgers);
            } else {
                PPR_TEST_ASSERT(evidence == baseline and ledgers == baseline_ledgers);
            }
        };

        replay(1u);
        replay(2u);
        replay(3u);
    };

    // ------------------------------------------------------------------
    // terrain brush falloff and frozen erosion
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (terrain_heat_and_cooling_use_gaussian_delta_without_coverage_or_births) {
        Fixture fixture{"terrain_heat", "frontier", 1024u};
        auto checkpoint = editedCheckpoint(*fixture.m_catalog);
        const auto material = fixture.m_catalog->findMaterial("basalt")->m_numeric_id;
        sim::ChunkGrid grid{checkpoint.m_snapshot.m_world_edge};
        PPR_TEST_ASSERT(not sim::apply(grid, checkpoint.m_snapshot));

        for (u32 x = 76u; x <= 84u; ++x) {
            PPR_TEST_ASSERT(not grid.setCell({x, 80u}, {material, 300.0f}));
        }

        const auto terrain = sim::captureFull(grid, checkpoint.m_descriptor.m_seed);
        PPR_TEST_ASSERT(terrain.has_value());
        checkpoint.m_snapshot.m_deltas = terrain->m_deltas;

        GpuOwner owner;
        owner.initialize();
        owner.restore(fixture.m_catalog, checkpoint, 3u);
        auto &driver = *owner.m_driver;
        driver.setPaused(true);
        const auto original = *driver.matterState();
        const auto before_revision = driver.terrainRevision();
        const auto before_coverage = driver.lastCoverageRevision();
        const auto vacuum = driver.grid().getCell({80u, 81u});
        PPR_TEST_ASSERT(vacuum.has_value() and vacuum->m_element == 0u);

        TerrainStrokeCommand command{
            .m_world = driver.terrainBrushObservation().m_world,
            .m_stroke = 1u,
            .m_first_wave = 1u,
            .m_point = {80.5, 80.5},
            .m_radius = 4.0,
            .m_kelvin = 100.0,
            .m_tool = ETerrainBrush::heat};
        const auto stroke = [&] {
            PPR_TEST_ASSERT(not driver.beginTerrainStroke(command));
            driver.releaseTerrainStroke(command.m_world, command.m_stroke);
            owner.update(TimeSpan{});
            PPR_TEST_ASSERT(not driver.editPending());
            ++command.m_stroke;
        };
        stroke();

        std::array<float, 5u> heated{};
        for (u32 distance = 0u; distance <= 4u; ++distance) {
            const auto cell = driver.grid().getCell({80u + distance, 80u});
            PPR_TEST_ASSERT(cell.has_value() and cell->m_element == material);
            heated[distance] = cell->m_temperature;

            const double q = static_cast<double>(distance * distance) / 16.0;
            const double weight = std::max(0.0, (std::exp(-0.5 * q) - std::exp(-0.5)) / (1.0 - std::exp(-0.5)));
            PPR_TEST_ASSERT(std::abs(static_cast<double>(heated[distance]) - (300.0 + 100.0 * weight)) < 0.001);

            if (distance != 0u) {
                PPR_TEST_ASSERT(heated[distance - 1u] > heated[distance]);
            }
        }

        PPR_TEST_ASSERT(heated[0u] == 400.0f and heated[4u] == 300.0f);
        PPR_TEST_ASSERT(driver.terrainRevision() > before_revision);
        PPR_TEST_ASSERT(driver.lastCoverageRevision() == before_coverage);
        PPR_TEST_ASSERT(driver.matterState()->m_records == original.m_records);
        PPR_TEST_ASSERT(driver.matterState()->m_next_id == original.m_next_id);
        const auto untouched = driver.grid().getCell({80u, 81u});
        PPR_TEST_ASSERT(untouched.has_value() and untouched->m_element == 0u);
        PPR_TEST_ASSERT(untouched->m_temperature == vacuum->m_temperature);

        command.m_kelvin = -100.0;
        stroke();

        float previous_drop = std::numeric_limits<float>::max();
        for (u32 distance = 0u; distance <= 4u; ++distance) {
            const auto cell = driver.grid().getCell({80u + distance, 80u});
            PPR_TEST_ASSERT(cell.has_value());
            const float drop = heated[distance] - cell->m_temperature;
            PPR_TEST_ASSERT(drop < previous_drop);
            PPR_TEST_ASSERT(std::abs(cell->m_temperature - 300.0f) < 0.001f);
            previous_drop = drop;
        }

        command.m_kelvin = 0.001;
        const auto no_op = driver.terrainRevision();
        stroke();
        PPR_TEST_ASSERT(driver.terrainRevision() == no_op);

        command.m_kelvin = 65'504.0;
        stroke();
        PPR_TEST_ASSERT(driver.grid().getCell({80u, 80u})->m_temperature == 65'504.0f);

        command.m_kelvin = -65'504.0;
        stroke();
        PPR_TEST_ASSERT(driver.grid().getCell({80u, 80u})->m_temperature == 1.0f);
        PPR_TEST_ASSERT(driver.lastCoverageRevision() == before_coverage);
        PPR_TEST_ASSERT(driver.matterState()->m_records == original.m_records);
        PPR_TEST_ASSERT(driver.matterState()->m_next_id == original.m_next_id);

        command.m_kelvin = std::numeric_limits<double>::quiet_NaN();
        PPR_TEST_ASSERT(driver.beginTerrainStroke(command) == std::errc::invalid_argument);

        command.m_kelvin = -65'505.0;
        PPR_TEST_ASSERT(driver.beginTerrainStroke(command) == std::errc::result_out_of_range);
    };

    PPR_UNIT_TEST (terrain_paint_then_erode_removes_only_frozen_exposed_cells_inside_radius) {
        Fixture fixture{"terrain_paint_erode", "frontier", 1024u};
        const auto checkpoint = editedCheckpoint(*fixture.m_catalog);
        const auto material = fixture.m_catalog->findMaterial("sandstone")->m_numeric_id;
        GpuOwner owner;
        owner.initialize();
        owner.restore(fixture.m_catalog, checkpoint, 3u);
        auto &driver = *owner.m_driver;
        driver.setPaused(true);

        TerrainStrokeCommand command{
            .m_world = driver.terrainBrushObservation().m_world,
            .m_stroke = 1u,
            .m_first_wave = 1u,
            .m_point = {80.5, 80.5},
            .m_radius = 3.0,
            .m_element = material,
            .m_tool = ETerrainBrush::paint};
        PPR_TEST_ASSERT(not driver.beginTerrainStroke(command));
        driver.releaseTerrainStroke(command.m_world, command.m_stroke);
        owner.update(TimeSpan{});
        PPR_TEST_ASSERT(not driver.editPending());

        std::array<u16, 81u> painted{};
        for (u32 y = 0u; y < 9u; ++y) {
            for (u32 x = 0u; x < 9u; ++x) {
                const i32 dx = static_cast<i32>(x) - 4, dy = static_cast<i32>(y) - 4;
                const auto cell = driver.grid().getCell({76u + x, 76u + y});
                PPR_TEST_ASSERT(cell.has_value());
                painted[y * 9u + x] = cell->m_element;
                PPR_TEST_ASSERT(cell->m_element == (dx * dx + dy * dy <= 9 ? material : u16{0u}));
            }
        }

        command.m_stroke = 2u;
        command.m_tool = ETerrainBrush::erode;
        PPR_TEST_ASSERT(not driver.beginTerrainStroke(command));
        driver.releaseTerrainStroke(command.m_world, command.m_stroke);
        owner.update(TimeSpan{});
        PPR_TEST_ASSERT(not driver.editPending());

        u32 removed{};
        for (u32 y = 0u; y < 9u; ++y) {
            for (u32 x = 0u; x < 9u; ++x) {
                const auto cell = driver.grid().getCell({76u + x, 76u + y});
                PPR_TEST_ASSERT(cell.has_value());
                const auto old = painted[y * 9u + x];
                if (old == 0u) {
                    PPR_TEST_ASSERT(cell->m_element == 0u);
                    continue;
                }

                u32 neighbours{};
                for (i32 dy = -1; dy <= 1; ++dy) {
                    for (i32 dx = -1; dx <= 1; ++dx) {
                        if (dx != 0 or dy != 0) {
                            const auto index = static_cast<u32>(static_cast<i32>(y) + dy) * 9u +
                                               static_cast<u32>(static_cast<i32>(x) + dx);
                            neighbours += painted[index] != 0u ? 1u : 0u;
                        }
                    }
                }

                if (neighbours == 8u) {
                    PPR_TEST_ASSERT(cell->m_element == material);
                }

                if (cell->m_element == 0u) {
                    PPR_TEST_ASSERT(neighbours < 8u);
                    ++removed;
                }
            }
        }

        PPR_TEST_ASSERT(removed > 0u);
        PPR_TEST_ASSERT(driver.grid().getCell({80u, 80u})->m_element == material);
        PPR_TEST_ASSERT(driver.grid().getCell({83u, 80u})->m_element == 0u);
    };

    PPR_UNIT_TEST (terrain_erode_debris_toggle_preserves_removals_without_particle_mutation_when_off) {
        Fixture fixture{"terrain_erode_debris", "frontier", 1024u};
        auto checkpoint = editedCheckpoint(*fixture.m_catalog);
        const auto material = fixture.m_catalog->findMaterial("sandstone")->m_numeric_id;
        sim::ChunkGrid baseline{checkpoint.m_snapshot.m_world_edge};
        PPR_TEST_ASSERT(not sim::apply(baseline, checkpoint.m_snapshot));

        constexpr std::array cells{
            sim::GlobalCellPos{80u, 80u}, sim::GlobalCellPos{82u, 80u}, sim::GlobalCellPos{80u, 82u},
            sim::GlobalCellPos{82u, 82u}};
        for (const auto cell: cells) {
            PPR_TEST_ASSERT(not baseline.setCell(cell, {material, 300.0f}));
        }

        const auto terrain = sim::captureFull(baseline, checkpoint.m_descriptor.m_seed);
        PPR_TEST_ASSERT(terrain.has_value());
        checkpoint.m_snapshot.m_deltas = terrain->m_deltas;

        struct Variant {
            ETerrainBrush m_tool{};
            bool m_spawn_debris{}, m_expect_debris{};
        };
        constexpr std::array variants{
            Variant{ETerrainBrush::erode, true, true}, Variant{ETerrainBrush::erode, false, false},
            Variant{ETerrainBrush::erase, false, true}};

        for (const auto variant: variants) {
            GpuOwner owner;
            owner.initialize();
            owner.restore(fixture.m_catalog, checkpoint, 3u);
            auto &driver = *owner.m_driver;
            driver.setPaused(true);

            PPR_TEST_ASSERT(not driver.setTerrainBrushHistoryEnabled(true));

            const auto *const original = driver.matterState();
            PPR_TEST_ASSERT(original != nullptr);
            const auto before = *original;
            const auto epoch = driver.particleEpoch();
            const auto revision = driver.terrainRevision();

            const TerrainStrokeCommand command{
                .m_world = driver.terrainBrushObservation().m_world,
                .m_stroke = 77u,
                .m_first_wave = 1u,
                .m_point = {81.5, 81.5},
                .m_radius = 4.0,
                .m_tool = variant.m_tool,
                .m_spawn_debris = variant.m_spawn_debris};

            PPR_TEST_ASSERT(not driver.beginTerrainStroke(command));
            driver.releaseTerrainStroke(command.m_world, command.m_stroke);
            owner.update(TimeSpan{});

            PPR_TEST_ASSERT(not driver.editPending() and driver.terrainBrushObservation().m_queued_bends == 0u);

            std::size_t writes = 0u, births = 0u;
            const auto history = driver.terrainBrushHistory();
            PPR_TEST_ASSERT(history.m_dropped == 0u);
            for (const auto &record: history.m_records) {
                if (const auto *const write = std::get_if<TerrainBrushWrite>(&record.m_event)) {
                    PPR_TEST_ASSERT(record.m_stroke == command.m_stroke);
                    PPR_TEST_ASSERT(write->m_old_id == material and write->m_new_id == 0u);
                    ++writes;
                    births += write->m_birth_reserved ? 1u : 0u;
                }
            }

            PPR_TEST_ASSERT(writes == cells.size());
            PPR_TEST_ASSERT(births == (variant.m_expect_debris ? cells.size() : 0u));
            for (u32 y = 76u; y <= 86u; ++y) {
                for (u32 x = 76u; x <= 86u; ++x) {
                    const sim::GlobalCellPos pos{x, y};
                    const auto cell = driver.grid().getCell(pos);
                    const auto old = baseline.getCell(pos);
                    PPR_TEST_ASSERT(cell.has_value() and old.has_value());
                    const bool removed = std::ranges::any_of(cells, [pos](const auto expected) {
                        return expected.m_x == pos.m_x and expected.m_y == pos.m_y;
                    });
                    PPR_TEST_ASSERT(cell->m_element == (removed ? 0u : old->m_element));
                    PPR_TEST_ASSERT(cell->m_temperature == old->m_temperature);
                }
            }

            const auto *const after = driver.matterState();
            PPR_TEST_ASSERT(after != nullptr);
            PPR_TEST_ASSERT(driver.terrainRevision() == revision + 1u);
            PPR_TEST_ASSERT(driver.lastCoverageRevision() == driver.terrainRevision());
            if (variant.m_expect_debris) {
                PPR_TEST_ASSERT(after->m_records.size() == before.m_records.size() + cells.size());
                PPR_TEST_ASSERT(after->m_next_id == before.m_next_id + cells.size());
                PPR_TEST_ASSERT(driver.particleEpoch() > epoch);
            } else {
                PPR_TEST_ASSERT(after->m_records == before.m_records);
                PPR_TEST_ASSERT(after->m_particles.size() == before.m_particles.size());
                PPR_TEST_ASSERT(after->m_next_id == before.m_next_id and driver.particleEpoch() == epoch);
            }
        }
    };

    // ------------------------------------------------------------------
    // authored liquid response
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (shipped_liquids_have_distinct_loaded_gpu_responses) {
        config::Diagnostics diagnostics{32u};
        auto imported = loadContentCatalog(
            hal::process::currentExecutablePath().parent_path() / "worldgen/default", diagnostics);
        PPR_TEST_ASSERT(imported.has_value());
        auto definitions = std::make_shared<const ContentDescriptorCatalog>(std::move(*imported));
        const auto world = resolveContentWorld(*definitions, "lighting_lab", diagnostics);
        PPR_TEST_ASSERT(world.has_value());
        const auto catalog = selectWorldCatalog(definitions, *world, worldCompileParameters(1024u), diagnostics);
        PPR_TEST_ASSERT(catalog.has_value());

        const auto property = [&](const char *const key) {
            const auto *const material = catalog->findMaterial(key);
            PPR_TEST_ASSERT(material != nullptr);
            const auto row = defaultMatterProperties(*material, {});
            PPR_TEST_ASSERT(matter::validMaterialProperties(row));
            return row;
        };

        const auto water = property("water"), magma = property("magma"), oil = property("crude_oil");
        auto alias = property("lab_magma");
        PPR_TEST_ASSERT(alias.m_substance_id != magma.m_substance_id);
        alias.m_substance_id = magma.m_substance_id;
        PPR_TEST_ASSERT((std::bit_cast<std::array<u32, 19u>>(alias) == std::bit_cast<std::array<u32, 19u>>(magma)));
        PPR_TEST_ASSERT(water.m_liquid_viscosity == 0.01f and magma.m_liquid_viscosity == 2.0f);
        PPR_TEST_ASSERT(water.m_liquid_relaxation == 1.0f and magma.m_liquid_relaxation == 0.5f);

        GpuOwner owner;
        owner.initialize();
        const auto water_result = owner.liquidResponse(water);
        // Change transfer precision, not load or coefficients: a deterministic
        // same-precision repeat alone cannot expose fixed-point transfer noise.
        const auto refined = owner.liquidResponse(water, 20'000'000u);
        const auto magma_result = owner.liquidResponse(alias);
        const auto oil_result = owner.liquidResponse(oil);

        // One refinement spread is the observed transfer-precision sensitivity,
        // not a statistical confidence interval. Retain a 1e-4 quantisation floor
        // in each observable's units so identical rounded results imply no zero tolerance.
        constexpr double quantisation_floor = 1.0e-4;
        std::array<double, 5u> noise{};
        for (u32 index = 0u; index < noise.size(); ++index)
            noise[index] = std::max(quantisation_floor, std::abs(water_result[index] - refined[index]));

        for (const auto &[name, result]:
            {std::pair{"water", water_result}, std::pair{"water-refined-transfer", refined},
                std::pair{"lab_magma", magma_result}, std::pair{"crude_oil", oil_result}, std::pair{"noise", noise}}) {
            std::fprintf(
                stderr,
                "[element-calibration] %s late-height=%.9g late-speed=%.9g early-speed=%.9g compression=%.9g density=%.9g\n",
                name, result[0u], result[1u], result[2u], result[3u], result[4u]);
        }

        // Magma's late height and speed separate beyond the refinement spread;
        // compression and density separate beyond the quantisation floor.
        // Early speed is a transfer-sensitive transient, so keep it diagnostic-only.
        PPR_TEST_ASSERT(std::abs(water_result[0u] - magma_result[0u]) > noise[0u]);
        PPR_TEST_ASSERT(std::abs(water_result[1u] - magma_result[1u]) > noise[1u]);
        PPR_TEST_ASSERT(std::abs(water_result[3u] - magma_result[3u]) > noise[3u]);
        PPR_TEST_ASSERT(magma_result[4u] - water_result[4u] > noise[4u]);

        // Oil's height, late speed and density exceed their refined noise;
        // its compression difference remains below the quantisation floor.
        PPR_TEST_ASSERT(std::abs(water_result[0u] - oil_result[0u]) > noise[0u]);
        PPR_TEST_ASSERT(std::abs(water_result[1u] - oil_result[1u]) > noise[1u]);
        PPR_TEST_ASSERT(water_result[4u] - oil_result[4u] > noise[4u]);
    };

    PPR_UNIT_TEST (particle_tool_initializes_material_families_and_preserves_restored_history) {
        Fixture fixture{"tool_families", "frontier", 1024u, true};
        auto checkpoint = editedCheckpoint(*fixture.m_catalog);
        {
            GpuOwner owner;
            owner.initialize();
            owner.restore(fixture.m_catalog, checkpoint, 3u);
            auto &driver = *owner.m_driver;
            driver.setPaused(true);

            using Family = matter::ESourceMaterial;
            const std::pair<const char *, Family> cases[]{
                {"snow", Family::compacting}, {"clay", Family::cohesive}, {"sand", Family::sand},
                {"water", Family::liquid}};
            for (const auto &[key, family]: cases) {
                const auto *const material = fixture.m_catalog->findMaterial(key);
                PPR_TEST_ASSERT(material != nullptr);
                const auto before = driver.matterState()->m_particles.size();
                PPR_TEST_ASSERT(not driver.requestParticleTool(
                    {20.0, 20.0, 2.0, 1u, material->m_numeric_id, EParticleToolKind::spawn}));
                owner.update(TimeSpan{});

                auto state = *driver.matterState();
                PPR_TEST_ASSERT(state.m_particles.size() == before + 1u);
                PPR_TEST_ASSERT(not completeMatterProperties(state, fixture.m_catalog.get()));
                const auto indices = matterPropertyIndices(state);
                PPR_TEST_ASSERT(indices.has_value());
                const auto &row = state.m_properties[indices->back()];
                const auto &particle = state.m_particles.back();
                const bool new_family = family == Family::compacting or family == Family::cohesive;
                PPR_TEST_ASSERT(particle.m_log_jp == (new_family ? 0.0f : 1.0f));
                PPR_TEST_ASSERT(particle.m_compaction == 0.0f);
                PPR_TEST_ASSERT(particle.m_solid_fraction == (new_family ? row.m_solid_fraction0 : 0.3f));
                PPR_TEST_ASSERT(row.m_family == family and particle.m_material == static_cast<float>(family));
                PPR_TEST_ASSERT(particle.m_solid_fraction == 0.3f);
                PPR_TEST_ASSERT(particle.m_liquid_density == 1.0f);
                PPR_TEST_ASSERT(particle.m_displacement_x == 0.0f and particle.m_displacement_y == 0.0f);
                PPR_TEST_ASSERT(particle.m_deformation_gradient.m_c0x == 1.0f);
                PPR_TEST_ASSERT(particle.m_deformation_gradient.m_c1y == 1.0f);
                PPR_TEST_ASSERT(particle.m_deformation_gradient.m_c0y == 0.0f);
                PPR_TEST_ASSERT(particle.m_deformation_gradient.m_c1x == 0.0f);
            }

            const auto gas = fixture.m_catalog->findMaterial("oxygen")->m_numeric_id;
            PPR_TEST_ASSERT(
                driver.requestParticleTool({20.0, 20.0, 2.0, 1u, gas, EParticleToolKind::spawn}) ==
                std::errc::invalid_argument);

            for (const char *const key: {"obsidian", "slime", "pumice", "bedrock"}) {
                const auto *const material = fixture.m_catalog->findMaterial(key);
                PPR_TEST_ASSERT(material->m_representation == EMaterialRepresentation::terrain);
                const auto before = driver.matterState()->m_next_id;
                PPR_TEST_ASSERT(
                    driver.requestParticleTool(
                        {20.0, 20.0, 2.0, 1u, material->m_numeric_id, EParticleToolKind::spawn}) ==
                    std::errc::invalid_argument);
                PPR_TEST_ASSERT(driver.matterState()->m_next_id == before and not driver.editPending());
            }

            const auto captured = captureWorldCheckpoint(driver, driver.preparedWorld()->generated());
            PPR_TEST_ASSERT(captured.has_value());
            checkpoint = *captured;
        }

        // Evolved history and a nondefault saved phi0 must survive restore;
        // another fresh append uses phi0 without resetting the retained prefix.
        for (std::size_t index = 1u; index <= 2u; ++index) {
            checkpoint.m_current_matter.m_particles[index].m_compaction = 0.25f;
            checkpoint.m_current_matter.m_particles[index].m_solid_fraction = 0.6f;
        }

        const auto snow = fixture.m_catalog->findMaterial("snow")->m_numeric_id;
        auto &properties = checkpoint.m_current_matter.m_properties;
        std::ranges::find(properties, snow, &matter::GpuMaterialProperties::m_substance_id)->m_solid_fraction0 = 0.45f;
        const auto bytes = encodeWorldCheckpoint(checkpoint, *fixture.m_catalog);
        PPR_TEST_ASSERT(bytes.has_value());
        const auto decoded = decodeWorldCheckpoint(*bytes, *fixture.m_catalog);
        PPR_TEST_ASSERT(decoded.has_value());

        GpuOwner restored;
        restored.initialize();
        restored.restore(fixture.m_catalog, *decoded, 4u);
        auto &driver = *restored.m_driver;
        driver.setPaused(true);
        PPR_TEST_ASSERT(not driver.requestParticleTool({20.0, 20.0, 2.0, 1u, snow, EParticleToolKind::spawn}));
        restored.update(TimeSpan{});

        const auto &state = *driver.matterState();
        PPR_TEST_ASSERT(state.m_particles.size() == checkpoint.m_current_matter.m_particles.size() + 1u);
        for (std::size_t index = 0u; index < checkpoint.m_current_matter.m_particles.size(); ++index) {
            PPR_TEST_ASSERT(
                std::bit_cast<std::array<u32, 24u>>(state.m_particles[index]) ==
                std::bit_cast<std::array<u32, 24u>>(checkpoint.m_current_matter.m_particles[index]));
        }

        PPR_TEST_ASSERT(state.m_particles.back().m_log_jp == 0.0f);
        PPR_TEST_ASSERT(state.m_particles.back().m_compaction == 0.0f);
        PPR_TEST_ASSERT(state.m_particles.back().m_solid_fraction == 0.45f);
    };

    PPR_UNIT_TEST (paused_particle_tools_preserve_prefix_ids_and_terrain_then_destroy_to_zero) {
        Fixture fixture{"tool_inventory", "frontier", 1024u};
        const auto checkpoint = editedCheckpoint(*fixture.m_catalog);
        const auto water = fixture.m_catalog->findMaterial("water")->m_numeric_id;

        GpuOwner owner;
        owner.initialize();
        owner.restore(fixture.m_catalog, checkpoint, 3u);
        auto &driver = *owner.m_driver;
        driver.setPaused(true);
        const auto original = *driver.matterState();
        PPR_TEST_ASSERT(driver.presentationBoundary() and not owner.m_runtime.worldWriterTicket());
        const auto tick = driver.tickCount();
        PPR_TEST_ASSERT(original.m_records.size() == 1u);

        PPR_TEST_ASSERT(driver.setRadialForce({20.0, 20.0, 1.0, -20.0}) == std::error_code{});
        PPR_TEST_ASSERT(driver.setRadialForce({20.0, 20.0, 1.0, 20.0}) == std::error_code{});
        PPR_TEST_ASSERT(driver.setRadialForce({20.0, 20.0, 0.0, 20.0}) == std::errc::invalid_argument);
        PPR_TEST_ASSERT(not driver.setRadialForce({}));

        const ParticleToolCommand spawn{20.0, 20.0, 1.0, 3u, water, EParticleToolKind::spawn};
        PPR_TEST_ASSERT(not driver.requestParticleTool(spawn));
        PPR_TEST_ASSERT(not driver.captureReady() and driver.editPending() and not driver.admitsElapsed());
        PPR_TEST_ASSERT(driver.requestParticleTool(spawn) == std::errc::device_or_resource_busy);
        owner.update(TimeSpan{});

        const auto spawned = *driver.matterState();
        PPR_TEST_ASSERT(driver.captureReady() and driver.tickCount() == tick);
        PPR_TEST_ASSERT(spawned.m_records.size() == original.m_records.size() + 3u);
        PPR_TEST_ASSERT(spawned.m_next_id == original.m_next_id + 3u);
        PPR_TEST_ASSERT(spawned.m_identity.m_publication == original.m_identity.m_publication + 1u);
        PPR_TEST_ASSERT(spawned.m_identity.m_terrain_revision == original.m_identity.m_terrain_revision);
        PPR_TEST_ASSERT(spawned.m_records.front() == original.m_records.front());
        PPR_TEST_ASSERT(
            std::bit_cast<std::array<u32, 24u>>(spawned.m_particles.front()) ==
            std::bit_cast<std::array<u32, 24u>>(original.m_particles.front()));
        for (std::size_t row = 1u; row < spawned.m_records.size(); ++row) {
            PPR_TEST_ASSERT(spawned.m_records[row].m_id == original.m_next_id + row - 1u);
            PPR_TEST_ASSERT(spawned.m_records[row].m_material == water);
        }

        PPR_TEST_ASSERT(not driver.requestParticleTool({100.0, 100.0, 1.0, 0u, 0u, EParticleToolKind::destroy}));
        owner.update(TimeSpan{});
        PPR_TEST_ASSERT(driver.matterState()->m_identity == spawned.m_identity);
        PPR_TEST_ASSERT(driver.matterState()->m_next_id == spawned.m_next_id);

        const auto &old = original.m_records.front();
        PPR_TEST_ASSERT(
            not driver.requestParticleTool({old.m_x_m, old.m_y_m, 0.5, 0u, 0u, EParticleToolKind::destroy}));
        owner.update(TimeSpan{});
        const auto survivors = *driver.matterState();
        PPR_TEST_ASSERT(survivors.m_records.size() == 3u and survivors.m_next_id == spawned.m_next_id);
        PPR_TEST_ASSERT(survivors.m_identity.m_publication == spawned.m_identity.m_publication + 1u);
        for (std::size_t row = 0u; row < survivors.m_records.size(); ++row) {
            PPR_TEST_ASSERT(survivors.m_records[row] == spawned.m_records[row + 1u]);
            PPR_TEST_ASSERT(
                std::bit_cast<std::array<u32, 24u>>(survivors.m_particles[row]) ==
                std::bit_cast<std::array<u32, 24u>>(spawned.m_particles[row + 1u]));
        }

        PPR_TEST_ASSERT(not driver.requestParticleTool({20.0, 20.0, 1.0, 0u, 0u, EParticleToolKind::destroy}));
        owner.update(TimeSpan{});
        const auto &empty = *driver.matterState();
        PPR_TEST_ASSERT(empty.m_records.empty() and empty.m_particles.empty() and empty.m_gas.empty());
        PPR_TEST_ASSERT(empty.m_next_id == spawned.m_next_id and empty.m_profile.m_particle_count == 0u);
        PPR_TEST_ASSERT(empty.m_identity.m_publication == survivors.m_identity.m_publication + 1u);
        PPR_TEST_ASSERT(empty.m_identity.m_terrain_revision == original.m_identity.m_terrain_revision);
        PPR_TEST_ASSERT(driver.captureReady() and driver.tickCount() == tick and driver.particleCount() == 0u);

        // Demand the actual committed replacement buffer: an empty CPU candidate
        // alone cannot prove GPU count/metadata replacement was published.
        const auto identity = empty.m_identity;
        PPR_TEST_ASSERT(not owner.completeOwned(owner.m_runtime.beginSnapshot(identity)));
        for (;;) {
            auto request = owner.m_runtime.beginPollSnapshot(identity);
            PPR_TEST_ASSERT(request.has_value());
            auto completion = owner.m_runtime.advance(*request);
            PPR_TEST_ASSERT(completion.has_value() and completion->has_value());
            PPR_TEST_ASSERT(not (**completion).m_execution.m_operation_error);
            if ((**completion).m_readback) {
                PPR_TEST_ASSERT((**completion).m_readback->m_particles.empty());
                break;
            }

            owner.drain();
        }

        PPR_TEST_ASSERT(not owner.completeOwned(owner.m_runtime.beginEndSnapshot(identity)));

        // The second spawn seals a writer. Settle it before observing the
        // append, then check that terminal detach preserves its publication.
        const auto boundary = driver.releasedBoundary();
        PPR_TEST_ASSERT(boundary.has_value());

        PPR_TEST_ASSERT(not driver.requestParticleTool(spawn));
        PPR_TEST_ASSERT(not driver.update(TimeSpan{}));

        const auto writer = owner.m_runtime.worldWriterTicket();
        PPR_TEST_ASSERT(writer and writer->m_source == *boundary);
        PPR_TEST_ASSERT(driver.editPending() and not driver.presentationBoundary() and not driver.releasedBoundary());

        owner.update(TimeSpan{});

        const auto released = driver.releasedBoundary();
        PPR_TEST_ASSERT(released and released->m_released_sequence == writer->m_sequence);
        PPR_TEST_ASSERT(
            not owner.m_runtime.worldWriterTicket() and driver.captureReady() and driver.tickCount() == tick);

        const auto *const appended = driver.matterState();
        PPR_TEST_ASSERT(appended != nullptr);
        PPR_TEST_ASSERT(appended->m_records.size() == spawn.m_count and appended->m_particles.size() == spawn.m_count);
        PPR_TEST_ASSERT(appended->m_next_id == spawned.m_next_id + spawn.m_count);
        PPR_TEST_ASSERT(appended->m_identity.m_publication == identity.m_publication + 1u);
        PPR_TEST_ASSERT(appended->m_identity.m_terrain_revision == identity.m_terrain_revision);

        for (std::size_t row = 0u; row < appended->m_records.size(); ++row) {
            PPR_TEST_ASSERT(appended->m_records[row].m_id == spawned.m_next_id + row);
            PPR_TEST_ASSERT(appended->m_records[row].m_material == water);
        }

        const auto committed = driver.particleView();
        PPR_TEST_ASSERT(committed and committed->current() and committed->m_metadata);
        PPR_TEST_ASSERT(committed->m_metadata->m_moving_count == spawn.m_count);
        PPR_TEST_ASSERT(committed->m_publication == appended->m_identity.m_publication);

        std::error_code cleanup{};
        const auto detached = driver.advanceTerminalDetachMatter(cleanup);
        PPR_TEST_ASSERT(detached and *detached);
        PPR_TEST_ASSERT(not cleanup and not driver.editPending() and not driver.captureReady());
        PPR_TEST_ASSERT(not driver.matterAttached() and not driver.presentationBoundary());
        PPR_TEST_ASSERT(committed->current() and driver.particleCount() == spawn.m_count);

        PPR_TEST_ASSERT(driver.requestParticleTool(spawn) == std::errc::operation_not_permitted);
        PPR_TEST_ASSERT(not driver.setRadialForce({}));
    };

    PPR_UNIT_TEST (terminal_detach_releases_inflight_snapshot) {
        Fixture fixture;
        const auto checkpoint = editedCheckpoint(*fixture.m_catalog);
        GpuOwner owner;
        owner.initialize();
        owner.restore(fixture.m_catalog, checkpoint, 5u);

        auto &driver = *owner.m_driver;
        driver.setPaused(true);
        owner.step();
        owner.drain();
        owner.update(TimeSpan{});
        PPR_TEST_ASSERT(not driver.physicsPending() and not driver.particleSnapshotCurrent());

        const auto view = driver.particleView();
        PPR_TEST_ASSERT(view.has_value());
        const MatterIdentity source{driver.worldGeneration(), view->m_publication, view->m_terrain_revision};
        const auto started = driver.advanceMatterSnapshot();
        PPR_TEST_ASSERT(started and not *started);

        std::error_code cleanup{};
        auto detached = driver.advanceTerminalDetachMatter(cleanup);
        while (detached and not *detached) {
            std::this_thread::yield();
            detached = driver.advanceTerminalDetachMatter(cleanup);
        }

        PPR_TEST_ASSERT(detached and *detached and not cleanup);
        PPR_TEST_ASSERT(not driver.matterAttached() and not owner.m_runtime.requestPending());

        // A surviving freeze rejects a second readback of this exact publication.
        PPR_TEST_ASSERT(not owner.completeOwned(owner.m_runtime.beginSnapshot(source)));
        PPR_TEST_ASSERT(not owner.completeOwned(owner.m_runtime.beginEndSnapshot(source)));
    };

    PPR_UNIT_TEST (terminal_detach_discards_queued_particle_tool) {
        Fixture fixture{"tool_discard", "frontier", 1024u};
        const auto checkpoint = editedCheckpoint(*fixture.m_catalog);
        const auto water = fixture.m_catalog->findMaterial("water")->m_numeric_id;

        GpuOwner owner;
        owner.initialize();
        owner.restore(fixture.m_catalog, checkpoint, 3u);
        auto &driver = *owner.m_driver;
        driver.setPaused(true);

        const auto original = driver.particleView();
        PPR_TEST_ASSERT(original and original->current() and original->m_metadata);
        const u32 original_count = driver.particleCount();
        const auto original_epoch = driver.particleEpoch();
        const auto *const state = driver.matterState();
        PPR_TEST_ASSERT(state != nullptr);
        const auto next_id = state->m_next_id;

        const ParticleToolCommand spawn{20.0, 20.0, 1.0, 3u, water, EParticleToolKind::spawn};
        PPR_TEST_ASSERT(not driver.requestParticleTool(spawn));

        PPR_TEST_ASSERT(driver.editPending() and not driver.captureReady() and driver.presentationBoundary());
        PPR_TEST_ASSERT(not owner.m_runtime.worldWriterTicket() and not owner.m_runtime.requestPending());

        const auto *const queued = driver.matterState();
        PPR_TEST_ASSERT(queued and queued->m_next_id == next_id);

        // Shutdown before servicing the queue: no writer owns this command.
        std::error_code cleanup{};
        const auto detached = driver.advanceTerminalDetachMatter(cleanup);
        PPR_TEST_ASSERT(detached and *detached and not cleanup);
        PPR_TEST_ASSERT(not driver.editPending() and not driver.captureReady() and not driver.matterAttached());
        PPR_TEST_ASSERT(not owner.m_runtime.worldWriterTicket() and not owner.m_runtime.requestPending());
        PPR_TEST_ASSERT(original->current() and driver.particleCount() == original_count);
        PPR_TEST_ASSERT(driver.particleEpoch() == original_epoch);

        PPR_TEST_ASSERT(driver.requestParticleTool(spawn) == std::errc::operation_not_permitted);
    };

    // ------------------------------------------------------------------
    // recoverable terrain-position stall
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (terrain_position_rejection_freezes_matter_until_a_committed_mutation) {
        Fixture fixture;
        const auto checkpoint = editedCheckpoint(*fixture.m_catalog);

        GpuOwner owner;
        owner.initialize();
        owner.restore(fixture.m_catalog, checkpoint, 5u);

        constexpr std::array<u32, 6u> verdict{256u, 1u, 0xffff'ffffu, 6u, 4455u, 0xffff'ffffu};
        const TimeSpan period = TimeSpan{std::chrono::seconds{1}} / owner.m_driver->tickHz();

        const u64 epoch = owner.m_runtime.accounting()->m_epoch;
        const u64 tick = owner.m_driver->tickCount();
        const auto committed_view = owner.m_driver->particleView();
        PPR_TEST_ASSERT(committed_view and committed_view->current());
        PPR_TEST_ASSERT(not owner.completeOwned(owner.m_runtime.beginInjectTickVerdictForTest(verdict)));

        PPR_TEST_ASSERT(not owner.m_driver->update(period));
        PPR_TEST_ASSERT(owner.m_driver->physicsPending());
        std::error_code outcome;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{30};
        while (not outcome and std::chrono::steady_clock::now() < deadline) {
            outcome = owner.m_driver->update(TimeSpan{});
            std::this_thread::yield();
        }

        PPR_TEST_ASSERT(outcome == std::errc::result_out_of_range);
        PPR_TEST_ASSERT(owner.m_driver->matterStalled());
        PPR_TEST_ASSERT(owner.m_driver->matterStallCount() == 1u);
        PPR_TEST_ASSERT(owner.m_runtime.stalled() and owner.m_runtime.stallCount() == 1u);
        PPR_TEST_ASSERT(not owner.m_driver->admitsElapsed());
        PPR_TEST_ASSERT(owner.m_driver->tickCount() == tick);
        PPR_TEST_ASSERT(not owner.m_driver->releasedBoundary() and not owner.m_driver->matterState());
        PPR_TEST_ASSERT(owner.m_runtime.accounting()->m_epoch == epoch);
        PPR_TEST_ASSERT(committed_view->current());
        PPR_TEST_ASSERT(owner.m_runtime.failure()->m_flags == 256u);
        PPR_TEST_ASSERT(owner.m_runtime.failure()->m_field == 6u);
        PPR_TEST_ASSERT(owner.m_runtime.failure()->m_particle == 4455u);

        owner.m_driver->setPaused(true);
        PPR_TEST_ASSERT(owner.m_driver->stepOne() == std::errc::operation_not_permitted);
        PPR_TEST_ASSERT(owner.m_driver->update(TimeSpan{}) == std::errc::operation_not_permitted);
        PPR_TEST_ASSERT(not owner.m_driver->captureReady() and owner.m_driver->tickCount() == tick);

        std::error_code first;
        auto detached = owner.m_driver->advanceTerminalDetachMatter(first);
        while (detached and not *detached and std::chrono::steady_clock::now() < deadline) {
            detached = owner.m_driver->advanceTerminalDetachMatter(first);
            std::this_thread::yield();
        }

        PPR_TEST_ASSERT(detached and *detached and first == outcome);
    };

    PPR_UNIT_TEST (attached_dig_preparation_retry_publishes_inventory_once_without_render_ack) {
        constexpr DigRect second_dig{{255u, 127u}, 2u, 2u};
        static_assert(second_dig.m_width > 0u and second_dig.m_width <= kMaxDigEdge);
        static_assert(second_dig.m_height > 0u and second_dig.m_height <= kMaxDigEdge);
        static_assert(second_dig.m_width * second_dig.m_height <= kMaxDigCells);
        constexpr std::array<sim::GlobalCellPos, 3u> second_dig_cells{{{255u, 127u}, {256u, 127u}, {255u, 128u}}};

        PPR_TEST_ASSERT(sim::chunkOf(second_dig_cells[0u]) != sim::chunkOf(second_dig_cells[1u]));
        PPR_TEST_ASSERT(sim::chunkOf(second_dig_cells[0u]) != sim::chunkOf(second_dig_cells[2u]));
        PPR_TEST_ASSERT(sim::chunkOf(second_dig_cells[1u]) != sim::chunkOf(second_dig_cells[2u]));

        Fixture fixture;
        auto checkpoint = editedCheckpoint(*fixture.m_catalog);
        checkpoint.m_current_matter.m_particles[0u].m_displacement_x = 0.125f;
        checkpoint.m_current_matter.m_particles[0u].m_deformation_gradient = {1.0f, 0.125f, 0.0f, 1.0f};

        auto physical = *checkpoint.m_particles.m_chunks[0u].m_particles;
        physical[0u].m_x_m = std::nextafter(physical[0u].m_x_m, std::numeric_limits<double>::infinity());
        checkpoint.m_current_matter.m_records[0u] = physical[0u];
        checkpoint.m_particles.m_chunks[0u].m_particles = std::make_shared<const Array<sim::MatterParticle>>(
            std::move(physical));

        // A second unblocked edit spans three work chunks and must finish
        // without a render acknowledgment for the first edit.
        sim::ChunkGrid terrain_grid{checkpoint.m_snapshot.m_world_edge};
        PPR_TEST_ASSERT(not sim::apply(terrain_grid, checkpoint.m_snapshot));

        for (const auto position: second_dig_cells)
            PPR_TEST_ASSERT(
                not terrain_grid.setCell(position, {fixture.m_catalog->findMaterial("basalt")->m_numeric_id, 310.0f}));

        PPR_TEST_ASSERT(terrain_grid.getCell({256u, 128u})->m_element == 0u);

        auto terrain_snapshot = sim::captureFull(terrain_grid, checkpoint.m_descriptor.m_seed);
        PPR_TEST_ASSERT(terrain_snapshot.has_value());
        checkpoint.m_snapshot.m_deltas = std::move(terrain_snapshot->m_deltas);

        GpuOwner owner;
        owner.initialize();
        owner.restore(fixture.m_catalog, checkpoint, 3u);
        auto &driver = *owner.m_driver;
        driver.setPaused(true);
        const auto original = *driver.matterState();

        PPR_TEST_ASSERT(driver.grid().getCell({127u, 40u})->m_element != 0u);
        PPR_TEST_ASSERT(driver.grid().getCell({128u, 40u})->m_element != 0u);

        Array<u16> solids;
        for (const auto &material: fixture.m_catalog->materials()) {
            if (material.m_representation == EMaterialRepresentation::terrain and
                material.m_phase == EMaterialPhase::solid)
                solids.push_back(material.m_numeric_id);
        }

        auto terrain = makeMatterTerrain(driver.grid(), solids);
        PPR_TEST_ASSERT(terrain.has_value());
        PPR_TEST_ASSERT(
            not owner.completeOwned(owner.m_runtime.beginPrepareResidentWorld(original, std::move(*terrain))));

        const auto original_accounting = owner.m_runtime.accounting();
        PPR_TEST_ASSERT(original_accounting.has_value());

        PPR_TEST_ASSERT(not driver.requestDig({127u, 40u}, 2u, 1u));
        std::error_code rejected{};
        for (u32 attempt = 0u; attempt < 32u and not rejected; ++attempt)
            rejected = driver.update(TimeSpan{});

        PPR_TEST_ASSERT(rejected == std::errc::device_or_resource_busy);
        PPR_TEST_ASSERT(driver.editPending() and not driver.presentationBoundary() and not driver.releasedBoundary());
        PPR_TEST_ASSERT(not driver.particleView() and driver.digTotal() == 0u);
        PPR_TEST_ASSERT(driver.grid().getCell({127u, 40u})->m_element != 0u);
        PPR_TEST_ASSERT(driver.grid().getCell({128u, 40u})->m_element != 0u);

        const auto blocked_capture = driver.captureBoundary();
        PPR_TEST_ASSERT(not blocked_capture and blocked_capture.error() == std::errc::device_or_resource_busy);

        const auto blocked_accounting = owner.m_runtime.accounting();
        PPR_TEST_ASSERT(blocked_accounting and blocked_accounting->m_epoch == original_accounting->m_epoch);

        PPR_TEST_ASSERT(not owner.completeOwned(owner.m_runtime.beginCancelWorld()));

        for (u32 attempt = 0u; attempt < 32u and driver.editPending(); ++attempt)
            owner.update(TimeSpan{});

        PPR_TEST_ASSERT(not driver.editPending() and driver.tickCount() == checkpoint.m_tick);
        PPR_TEST_ASSERT(driver.releasedBoundary() and driver.captureReady());
        {
            const auto edited_view = driver.particleView();
            PPR_TEST_ASSERT(edited_view and edited_view->m_joint_tick == checkpoint.m_tick);
        }

        PPR_TEST_ASSERT(driver.digTotal() == 2u);
        PPR_TEST_ASSERT(driver.grid().getCell({127u, 40u})->m_element == 0u);
        PPR_TEST_ASSERT(driver.grid().getCell({128u, 40u})->m_element == 0u);

        const auto *const applied = driver.matterState();
        PPR_TEST_ASSERT(applied != nullptr and applied->m_records.size() == 3u and applied->m_particles.size() == 3u);
        PPR_TEST_ASSERT(driver.particleCount() == 3u and applied->m_next_id == original.m_next_id + 2u);
        PPR_TEST_ASSERT(applied->m_identity.m_publication == original.m_identity.m_publication + 1u);
        PPR_TEST_ASSERT(applied->m_identity.m_terrain_revision == original.m_identity.m_terrain_revision + 1u);
        PPR_TEST_ASSERT(applied->m_records[1u].m_id == original.m_next_id);
        PPR_TEST_ASSERT(applied->m_records[2u].m_id == original.m_next_id + 1u);

        const auto append_accounting = owner.m_runtime.accounting();
        PPR_TEST_ASSERT(append_accounting.has_value());
        PPR_TEST_ASSERT(
            append_accounting->m_last_particle_upload_bytes ==
            2u * (sizeof(matter::ParticleWrite) + sizeof(matter::ParticleReadonly)));
        PPR_TEST_ASSERT(
            append_accounting->m_last_particle_copy_bytes ==
            sizeof(matter::ParticleWrite) + sizeof(matter::ParticleReadonly));

        PPR_TEST_ASSERT(
            std::bit_cast<std::array<u32, 24u>>(applied->m_particles[0u]) ==
            std::bit_cast<std::array<u32, 24u>>(original.m_particles[0u]));

        const auto edited_capture = captureWorldCheckpoint(driver, driver.preparedWorld()->generated());
        PPR_TEST_ASSERT(edited_capture.has_value());
        PPR_TEST_ASSERT(not validateWorldCheckpoint(*edited_capture, *fixture.m_catalog));
        PPR_TEST_ASSERT(applied->m_records[0u] == original.m_records[0u]);

        const auto committed_id = applied->m_next_id;
        owner.update(TimeSpan{});
        PPR_TEST_ASSERT(driver.matterState()->m_next_id == committed_id and driver.particleCount() == 3u);

        PPR_TEST_ASSERT(not driver.requestDig(second_dig.m_min, second_dig.m_width, second_dig.m_height));
        owner.update(TimeSpan{});
        PPR_TEST_ASSERT(not driver.editPending() and driver.tickCount() == checkpoint.m_tick);
        PPR_TEST_ASSERT(driver.digTotal() == 5u and driver.particleCount() == 6u);
        PPR_TEST_ASSERT(driver.matterState()->m_next_id == committed_id + 3u);

        for (const auto position: second_dig_cells)
            PPR_TEST_ASSERT(driver.grid().getCell(position)->m_element == 0u);

        driver.setPaused(false);
        PPR_TEST_ASSERT(not driver.setSpeed(2u));
        owner.update(TimeSpan{std::chrono::seconds{1}} / 60u);
        owner.completeTick();
        PPR_TEST_ASSERT(driver.tickCount() == checkpoint.m_tick + 1u and driver.particleCount() == 6u);
        PPR_TEST_ASSERT(driver.matterState()->m_next_id == committed_id + 3u);

        const auto tick_view = driver.particleView();
        PPR_TEST_ASSERT(tick_view and tick_view->m_joint_tick == driver.tickCount());
    };

    PPR_UNIT_TEST (resident_particle_rates_preserve_ticks_across_releases) {
        Fixture fixture;
        const auto checkpoint = editedCheckpoint(*fixture.m_catalog);
        GpuOwner owner;
        owner.initialize();
        owner.restore(fixture.m_catalog, checkpoint, 3u, fixture.presentation(3u));
        auto &driver = *owner.m_driver;
        driver.setPaused(false);

        const auto period = TimeSpan{std::chrono::seconds{1}} / 60;
        const auto start = driver.tickCount();

        // Settle exactly one joint boundary without advancing wall time.
        const auto release = [&]() {
            const u64 before = driver.particleTicks();
            for (u32 attempt = 0u; driver.physicsPending() and driver.particleTicks() == before and attempt < 64u;
                ++attempt) {
                owner.waitForSubmission();
                PPR_TEST_ASSERT(not driver.update({}));
            }

            PPR_TEST_ASSERT(driver.particleTicks() - before <= 1u);
            PPR_TEST_ASSERT(not driver.physicsPending());
            PPR_TEST_ASSERT(driver.tickCount() == start + driver.particleTicks());
        };

        for (const auto mode: {1u, 2u, 3u}) {
            PPR_TEST_ASSERT(not driver.setSpeed(mode));
            const auto before = driver.particleTicks();
            const auto epoch_before = driver.particleEpoch();
            const auto time_before = driver.simMs();
            // Inject a 300 Hz frame clock, completing each real GPU request
            // before advancing the clock. This tests scheduling, not GPU speed.
            TimeSpan previous{};
            for (u32 frame = 1u; frame <= 300u; ++frame) {
                const auto now = period * static_cast<TimeSpan::rep>(frame) / 5;
                PPR_TEST_ASSERT(not driver.update(now - previous));
                previous = now;
                release();

                PPR_TEST_ASSERT(driver.particleTicks() - before == static_cast<u64>(now * mode / (2 * period)));
                PPR_TEST_ASSERT(driver.particleEpoch() - epoch_before == driver.particleTicks() - before);
            }

            PPR_TEST_ASSERT(driver.particleTicks() - before == mode * 30u);
            PPR_TEST_ASSERT(std::abs(driver.simMs() - time_before - 500.0 * mode) < 1e-8);
            PPR_TEST_ASSERT(driver.heldSlices() == 0u and not driver.rateLimited());
        }

        // Two old-rate intervals earn three ticks each, the new one earns one.
        const auto prior = driver.tickCount();
        const auto boundary = driver.releasedBoundary();
        PPR_TEST_ASSERT(boundary and driver.particleView());
        GamePresentation presentation;
        GridStagedFrame grid{};
        colony::SimFramePacket scratch{};
        constexpr auto tiles = colony::ETerrainPresentation::tiles;
        colony::provisionLiveGridStage(driver, true, tiles, 0u, scratch, grid);
        PPR_TEST_ASSERT(not colony::captureLiveGridStage(1u, driver, true, tiles, std::nullopt, scratch, grid));
        const auto uploads = grid.uploads().size();
        PPR_TEST_ASSERT(uploads != 0u);

        TrianglePass::TriangleStagedFrame actors{};
        const WorldUpdateTicket writer{*boundary, boundary->m_released_sequence + 1u};
        auto previous = *boundary;
        --previous.m_released_sequence;
        const ReleasedRedrawPermit redraw{{previous, 1u}, writer};
        presentation.sample(previous, prior - 1u, 1u, TimePoint{}, period, {});
        presentation.sample(*boundary, prior, 1u, TimePoint{} + period, period, {});

        // Even a matching redraw cannot replace a pending terrain upload.
        presentation.publish(*boundary, 1u);
        colony::provisionLiveGridStage(driver, false, tiles, 0u, scratch, grid);
        PPR_TEST_ASSERT(presentation.take(writer, grid, actors, redraw));
        PPR_TEST_ASSERT(grid.uploads().size() == uploads);
        PPR_TEST_ASSERT(not presentation.take(writer, grid, actors, std::nullopt));

        // A clean snapshot can yield to the previous scene once. A scene
        // two releases behind must get a fresh particle snapshot instead.
        GridStagedFrame clean{};
        clean.m_offer = WorldOffer::live(*boundary);
        clean.m_gpu_particles = driver.particleView();
        presentation.publish(*boundary, 2u);
        PPR_TEST_ASSERT(not presentation.take(writer, clean, actors, redraw));
        PPR_TEST_ASSERT(liveInput(clean.m_offer)->m_snapshot_writer_sequence == 0u);

        auto older = redraw;
        --older.m_scene.m_content.m_released_sequence;
        presentation.publish(*boundary, 3u);
        PPR_TEST_ASSERT(presentation.take(writer, clean, actors, older));
        PPR_TEST_ASSERT(liveInput(clean.m_offer)->m_snapshot_writer_sequence == writer.m_sequence);

        // A queued sample that misses its epoch cannot read recycled solver rows.
        grid.m_offer = WorldOffer::live(*boundary);
        presentation.publish(*boundary, 4u);
        PPR_TEST_ASSERT(not driver.update(2 * period));
        PPR_TEST_ASSERT(not driver.setSpeed(1u, 2 * period));
        for (u32 i = 0; i < 7u; ++i) {
            if (i != 0u) {
                PPR_TEST_ASSERT(driver.nextTickDelay() == TimeSpan{});
                PPR_TEST_ASSERT(not driver.update(i == 3u ? 2 * period : TimeSpan{}));
            }

            release();
            PPR_TEST_ASSERT(driver.tickCount() == prior + i + 1u);
            if (i == 0u) {
                PPR_TEST_ASSERT(not presentation.take(writer, grid, actors, std::nullopt));
            }
        }

        PPR_TEST_ASSERT(driver.admitsElapsed() and driver.deferredTicks() == 0.0);
    };

    PPR_UNIT_TEST (particle_occupied_wall_order_is_rejected_then_succeeds_after_evolution) {
        Fixture fixture;
        auto checkpoint = editedCheckpoint(*fixture.m_catalog);
        // Explicit admitted carried motion takes this isolated particle below
        // the proposed wall during the first eight-substep tick.
        checkpoint.m_current_matter.m_particles[0u].m_displacement_y = -1.0f;

        const Footprint wall{{129u, 39u}, 9u, 3u, fixture.m_catalog->findMaterial("basalt")->m_numeric_id};
        {
            sim::ChunkGrid grid;
            PPR_TEST_ASSERT(not sim::apply(grid, checkpoint.m_snapshot));

            sim::Registry registry;
            PPR_TEST_ASSERT(not registerColonyComponents(registry));
            PPR_TEST_ASSERT(not sim::restore(registry, checkpoint.m_snapshot));

            PPR_TEST_ASSERT(not validateConstruction(grid, registry, wall, *fixture.m_catalog));
        }

        const auto &particle = checkpoint.m_current_matter.m_particles[0u];
        const float particle_x = particle.m_position_x - kMatterOrigin;
        const float particle_y = particle.m_position_y - kMatterOrigin;
        PPR_TEST_ASSERT(
            particle_x > static_cast<float>(wall.m_min.m_x) and
            particle_x < static_cast<float>(wall.m_min.m_x + wall.m_width));
        PPR_TEST_ASSERT(
            particle_y > static_cast<float>(wall.m_min.m_y) and
            particle_y < static_cast<float>(wall.m_min.m_y + wall.m_height));

        GpuOwner owner;
        owner.initialize();
        owner.restore(fixture.m_catalog, checkpoint, 3u);
        auto &driver = *owner.m_driver;
        driver.setPaused(true);
        PPR_TEST_ASSERT(driver.matterState() != nullptr);
        const auto original = *driver.matterState();

        const auto rejected = driver.placeBuild(EBuildAction::wall, wall);
        PPR_TEST_ASSERT(not rejected);
        PPR_TEST_ASSERT(rejected.error() == std::errc::file_exists);
        PPR_TEST_ASSERT(driver.errandCount() == 0u);
        PPR_TEST_ASSERT(not driver.takeEditRejection());
        PPR_TEST_ASSERT(driver.grid().getCell({130u, 40u})->m_element == 0u);
        PPR_TEST_ASSERT(driver.matterState() and driver.matterState()->m_identity == original.m_identity);
        PPR_TEST_ASSERT(driver.matterState()->m_next_id == original.m_next_id);

        // Physics is independent of the rejected order, so the carried motion
        // still takes the particle below the proposed footprint.
        owner.step();
        PPR_TEST_ASSERT(driver.physicsPending() and not driver.editPending());
        PPR_TEST_ASSERT(not driver.takeEditRejection());
        PPR_TEST_ASSERT(not driver.presentationBoundary() and not driver.matterState());

        owner.completeTick();
        PPR_TEST_ASSERT(driver.tickCount() == checkpoint.m_tick + 1u);
        PPR_TEST_ASSERT(driver.matterState()->m_records.size() == 1u);
        PPR_TEST_ASSERT(driver.matterState()->m_records[0u].m_y_m < wall.m_min.m_y * original.m_cell_metres);

        // Leave a full cell of clearance before the terrain edit.
        owner.step();
        owner.completeTick();
        PPR_TEST_ASSERT(driver.tickCount() == checkpoint.m_tick + 2u);
        PPR_TEST_ASSERT(driver.matterState()->m_records.size() == 1u);
        PPR_TEST_ASSERT(driver.matterState()->m_records[0u].m_y_m < 38.0 * original.m_cell_metres);

        // Resident occupancy is checked again when the errand writes its first cell.
        const auto errand = driver.placeBuild(EBuildAction::wall, wall);
        PPR_TEST_ASSERT(errand.has_value());

        // The restored source starts at tick 19. Running growth next gets
        // resident occupancy credit at 24, even after a CPU snapshot.
        constexpr u64 grant_tick = 24u;
        const auto grants = driver.occupancyStats().m_grants;
        for (u64 tick = checkpoint.m_tick + 2u; tick < grant_tick; ++tick) {
            owner.step();
            owner.completeTick();
            PPR_TEST_ASSERT(driver.tickCount() == tick + 1u and driver.growthTailHeld());
            PPR_TEST_ASSERT(driver.occupancyStats().m_grants == grants);
            PPR_TEST_ASSERT(driver.registry().get<BuildErrand>(*errand)->m_progress == 0u);
            PPR_TEST_ASSERT(driver.grid().getCell({130u, 40u})->m_element == 0u);
        }

        owner.step();
        owner.update(TimeSpan{});
        PPR_TEST_ASSERT(driver.tickCount() == grant_tick and not driver.editPending());
        PPR_TEST_ASSERT(driver.registry().get<BuildErrand>(*errand)->m_progress == 27u);

        // Resume the held physics slice only after the edit has published.
        owner.update(TimeSpan{});
        owner.completeTick();

        PPR_TEST_ASSERT(driver.tickCount() == grant_tick + 1u and not driver.growthTailHeld());
        PPR_TEST_ASSERT(driver.occupancyStats().m_grants == grants + 1u);
        PPR_TEST_ASSERT(driver.occupancyStats().m_last_grant_tick == grant_tick);

        PPR_TEST_ASSERT(not driver.editPending() and driver.captureReady());
        PPR_TEST_ASSERT(driver.grid().getCell({130u, 40u})->m_element == driver.boundaryMaterial());
        PPR_TEST_ASSERT(driver.registry().get<BuildErrand>(*errand)->m_progress == 27u);
        PPR_TEST_ASSERT(driver.particleCount() == 1u and driver.matterState()->m_next_id == original.m_next_id);
        PPR_TEST_ASSERT(
            driver.matterState()->m_identity.m_terrain_revision == original.m_identity.m_terrain_revision + 1u);
        PPR_TEST_ASSERT(not driver.takeEditRejection());
    };

    PPR_UNIT_TEST (saved_schedule_controls_restored_ticks_after_append_and_replacement) {
        Fixture fixture{"schedule", "frontier", 1024u};
        const auto &catalog = *fixture.m_catalog;

        // A matterless world cannot supply tick evidence: sparse discovery publishes zero groups.
        {
            // This fixture calls makeMatterState with particles; no checkpoint decoding supplies its default.
            const auto fresh = editedCheckpoint(catalog);
            PPR_TEST_ASSERT(matter::kDefaultIterations == 5u);
            PPR_TEST_ASSERT(fresh.m_current_matter.m_iterations == matter::kDefaultIterations);
            PPR_TEST_ASSERT(not fresh.m_current_matter.m_particles.empty());

            GpuOwner owner;
            owner.initialize();
            owner.restore(fixture.m_catalog, fresh, 30u);
            auto &driver = *owner.m_driver;
            PPR_TEST_ASSERT(driver.matterState()->m_iterations == matter::kDefaultIterations);
            const auto before = owner.m_runtime.accounting();
            PPR_TEST_ASSERT(before.has_value());

            driver.setPaused(false);
            PPR_TEST_ASSERT(not driver.setSpeed(2u));
            owner.update(TimeSpan{std::chrono::seconds{1}} / 60u);
            owner.completeTick();
            driver.setPaused(true);

            const auto after = owner.m_runtime.accounting();
            PPR_TEST_ASSERT(after.has_value());
            PPR_TEST_ASSERT(
                after->m_dispatches - before->m_dispatches ==
                matter::kGameSubsteps * (7u + 2u * matter::kDefaultIterations));
            PPR_TEST_ASSERT(driver.matterState()->m_iterations == matter::kDefaultIterations);
        }

        for (const u32 iterations: {2u, 10u}) {
            auto checkpoint = editedCheckpoint(catalog);
            checkpoint.m_current_matter.m_iterations = iterations;
            const auto encoded = encodeWorldCheckpoint(checkpoint, catalog);
            PPR_TEST_ASSERT(encoded.has_value());

            const auto saved = decodeWorldCheckpoint(*encoded, catalog);
            PPR_TEST_ASSERT(saved and saved->m_current_matter.m_iterations == iterations);
            PPR_TEST_ASSERT(saved->m_current_matter.m_records == checkpoint.m_current_matter.m_records);
            PPR_TEST_ASSERT(
                saved->m_current_matter.m_particles.size() == checkpoint.m_current_matter.m_particles.size());
            for (std::size_t row = 0u; row < saved->m_current_matter.m_particles.size(); ++row) {
                PPR_TEST_ASSERT(
                    std::bit_cast<std::array<u32, 24u>>(saved->m_current_matter.m_particles[row]) ==
                    std::bit_cast<std::array<u32, 24u>>(checkpoint.m_current_matter.m_particles[row]));
            }

            GpuOwner owner;
            owner.initialize();
            owner.restore(fixture.m_catalog, *saved, 30u);
            auto &driver = *owner.m_driver;
            const auto actor = *driver.controlledEntity();
            PPR_TEST_ASSERT(not driver.assignControl(std::nullopt));
            PPR_TEST_ASSERT(driver.registry().get<Plan>(actor) == nullptr);
            PPR_TEST_ASSERT(driver.registry().get<PathReq>(actor) == nullptr);
            PPR_TEST_ASSERT(driver.registry().get<PathComp>(actor) == nullptr);

            const auto tick = [&] {
                PPR_TEST_ASSERT(driver.matterState()->m_iterations == iterations);
                const auto before = owner.m_runtime.accounting();
                PPR_TEST_ASSERT(before.has_value());

                driver.setPaused(false);
                PPR_TEST_ASSERT(not driver.setSpeed(2u));
                owner.update(TimeSpan{std::chrono::seconds{1}} / 60u);
                owner.completeTick();
                driver.setPaused(true);

                const auto after = owner.m_runtime.accounting();
                PPR_TEST_ASSERT(after.has_value());
                // Seven discovery dispatches per substep, then initialization
                // and one fused dispatch per admitted iteration.
                PPR_TEST_ASSERT(
                    after->m_dispatches - before->m_dispatches == matter::kGameSubsteps * (7u + 2u * iterations));
                PPR_TEST_ASSERT(driver.matterState()->m_iterations == iterations);
            };

            tick();
            PPR_TEST_ASSERT(driver.registry().get<Plan>(actor) != nullptr);
            PPR_TEST_ASSERT(driver.registry().get<PathReq>(actor) != nullptr);
            PPR_TEST_ASSERT(driver.registry().get<PathComp>(actor) == nullptr);

            tick();
            PPR_TEST_ASSERT(driver.registry().get<PathComp>(actor) != nullptr);

            const auto original_id = driver.matterState()->m_records.front().m_id;
            const auto water = catalog.findMaterial("water")->m_numeric_id;
            PPR_TEST_ASSERT(not driver.requestParticleTool({20.0, 20.0, 1.0, 1u, water, EParticleToolKind::spawn}));
            owner.update(TimeSpan{});
            PPR_TEST_ASSERT(not driver.editPending() and driver.particleCount() == 2u);
            tick();

            PPR_TEST_ASSERT(not driver.requestParticleTool({20.0, 20.0, 1.0, 0u, 0u, EParticleToolKind::destroy}));
            owner.update(TimeSpan{});
            PPR_TEST_ASSERT(not driver.editPending() and driver.particleCount() == 1u);
            PPR_TEST_ASSERT(driver.matterState()->m_records.front().m_id == original_id);
            tick();

            PPR_TEST_ASSERT(not driver.requestDig({127u, 40u}, 2u, 1u));
            owner.update(TimeSpan{});
            PPR_TEST_ASSERT(not driver.editPending() and driver.particleCount() == 3u);
            tick();

            const auto captured = captureWorldCheckpoint(driver, driver.preparedWorld()->generated());
            PPR_TEST_ASSERT(captured and captured->m_current_matter.m_iterations == iterations);
            const auto recoded = encodeWorldCheckpoint(*captured, catalog);
            PPR_TEST_ASSERT(recoded.has_value());
            const auto decoded = decodeWorldCheckpoint(*recoded, catalog);
            PPR_TEST_ASSERT(decoded and decoded->m_current_matter.m_iterations == iterations);
            PPR_TEST_ASSERT(decoded->m_current_matter.m_records == captured->m_current_matter.m_records);
        }
    };

    PPR_UNIT_TEST (identically_restored_attached_owners_preserve_columns_and_resume_the_same_tick) {
        Fixture fixture;
        auto checkpoint = editedCheckpoint(*fixture.m_catalog);
        auto &carried = checkpoint.m_current_matter;
        carried.m_identity = {17u, 8u, 4u};
        carried.m_particles[0u].m_displacement_x = 0.125f;
        carried.m_particles[0u].m_deformation_gradient = {1.0f, 0.125f, 0.0f, 1.0f};
        carried.m_particles[0u].m_log_jp = 0.75f;

        const auto bytes = encodeWorldCheckpoint(checkpoint, *fixture.m_catalog);
        PPR_TEST_ASSERT(bytes.has_value());
        const auto saved = decodeWorldCheckpoint(*bytes, *fixture.m_catalog);
        PPR_TEST_ASSERT(saved.has_value());

        sim::Registry saved_registry;
        PPR_TEST_ASSERT(not registerColonyComponents(saved_registry));
        PPR_TEST_ASSERT(not sim::restore(saved_registry, saved->m_snapshot));
        PPR_TEST_ASSERT(saved->m_controlled.has_value());
        const auto *const saved_definition = saved_registry.get<sim::BodyDefinition>(*saved->m_controlled);
        PPR_TEST_ASSERT(saved_definition != nullptr);

        const auto definition_values = [](const sim::BodyDefinition &value) {
            return std::tuple{
                value.m_motion, value.m_geometry, value.m_half_width, value.m_half_height, value.m_density,
                value.m_friction, value.m_restitution, value.m_category_bits, value.m_mask_bits, value.m_group_index,
                value.m_enable_sleep, value.m_is_awake, value.m_is_bullet, value.m_fixed_rotation};
        };

        std::binary_semaphore frame_entered{0}, release_frame{0};
        RenderLane lane;
        PPR_TEST_ASSERT(not lane.start(
            {},
            [&](const RenderFrameRequest &, RenderFrameResult &) {
                frame_entered.release();
                release_frame.acquire();
                return std::error_code{};
            },
            {}, {}));
        PPR_DEFER {
            lane.requestStop();
            PPR_TEST_ASSERT(not lane.join());
        };

        // The lane and semaphore owners outlive GpuOwner's inverse teardown.
        GpuOwner owner;
        owner.initialize(&lane);

        Array<std::array<u32, 24u>> first;
        std::optional<sim::BodiesSection> first_bodies;
        PPR_TEST_ASSERT(not saved->m_snapshot.m_bodies.m_records.empty());
        PPR_TEST_ASSERT(saved->m_snapshot.m_bodies.m_records[0u].m_state.m_velocity_y != 0.0f);

        std::unique_ptr<ColonyDriver> replacement;
        PPR_DEFER {
            if (replacement) {
                for (;;) {
                    const auto detached = replacement->advanceDetachMatter();
                    PPR_TEST_ASSERT(detached.has_value());
                    if (*detached) {
                        break;
                    }

                    std::this_thread::yield();
                }

                PPR_TEST_ASSERT(not replacement->shutdown());
            }
        };

        game::SessionWorldTransition transition{};

        const auto advance_transition = [&](const game::SessionWorldTransitionInput &input) {
            const auto step = game::advanceSessionWorldTransition(
                transition, owner.m_driver.get(), replacement.get(), owner.m_runtime, input);
            PPR_TEST_ASSERT(step.has_value());
            return *step;
        };

        for (u64 replay = 0u; replay < 2u; ++replay) {
            if (replay == 0u) {
                owner.restore(fixture.m_catalog, *saved, 30u);
            } else {
                // Reuse the cancelled CPU candidate. GPU preparation leaves
                // the exact old active owner valid until admitted activation.
                transition = {};
                transition.m_phase = game::ESessionWorldPhase::detaching;
                transition.m_reservation_epoch = 77u;
                const GridWorldIdentity requested{502u, 31u, saved->m_descriptor.m_content_fingerprint};
                auto old_view = owner.m_driver->particleView();
                PPR_TEST_ASSERT(old_view and old_view->current());

                while (advance_transition({.m_world = requested}) != game::ESessionWorldStep::activate) {
                    owner.drain();
                    std::this_thread::yield();
                }

                PPR_TEST_ASSERT(old_view->current() and not owner.m_driver->matterAttached());
                PPR_TEST_ASSERT(not replacement->matterAttached() and not transition.m_expected);
                PPR_TEST_ASSERT(game::canSelectSessionWorldView(transition));
                PPR_TEST_ASSERT(advance_transition({.m_activation_admitted = true}) == game::ESessionWorldStep::wait);
                PPR_TEST_ASSERT(not game::canSelectSessionWorldView(transition));
                PPR_TEST_ASSERT(advance_transition({.m_cancel = true}) == game::ESessionWorldStep::wait);
                PPR_TEST_ASSERT(transition.m_phase == game::ESessionWorldPhase::activating and old_view->current());

                // The same production advance settles the actual attachment;
                // cancel after commit intent cannot resurrect the old bundle.
                while (advance_transition({.m_world = requested, .m_cancel = true, .m_activated = true}) !=
                       game::ESessionWorldStep::publish) {
                    owner.drain();
                    std::this_thread::yield();
                }

                PPR_TEST_ASSERT(not old_view->current() and replacement->matterAttached());
                PPR_TEST_ASSERT(transition.m_expected and game::canSelectSessionWorldView(transition));
                owner.m_driver.swap(replacement);
                PPR_TEST_ASSERT(not replacement->shutdown());
                replacement.reset();
                PPR_TEST_ASSERT(advance_transition({.m_activated = true}) == game::ESessionWorldStep::wait);

                RenderFrameResult presented{};
                presented.m_presented = true;
                presented.m_reservation_epoch = 77u;
                presented.m_presented_grid = requested;
                presented.m_presented_particles = transition.m_expected;
                presented.m_world_boundary = transition.m_expected_boundary;
                PPR_TEST_ASSERT(advance_transition({.m_frame = &presented}) == game::ESessionWorldStep::finish);
                PPR_TEST_ASSERT(advance_transition({.m_frame = &presented}) == game::ESessionWorldStep::wait);
                old_view.reset();
            }

            auto &driver = *owner.m_driver;
            PPR_TEST_ASSERT(driver.matterState()->m_identity == MatterIdentity{30u + replay, 8u, 4u});

            // Hold the real owner lane across admission, so pause cannot race
            // ahead of the admitted writer or behind a fast GPU completion.
            const auto readable = driver.presentationBoundary();
            PPR_TEST_ASSERT(readable and not driver.editPending() and not driver.paused());
            {
                bool resumed = false;
                PPR_DEFER {
                    if (not resumed) {
                        release_frame.release();
                    }
                };

                RenderFrameRequest frame{};
                auto &packet = frame.m_packet.emplace();
                packet.m_frame_id = 10u + replay;
                packet.m_framebuffer_size = int2{64, 64};
                frame.m_reservation_frame_id = packet.m_frame_id;
                frame.m_grid_stage.m_offer = WorldOffer::live(*readable, {0u, frame.m_reservation_frame_id});
                PPR_TEST_ASSERT(not lane.submitFrame(std::move(frame)));
                PPR_TEST_ASSERT(frame_entered.try_acquire_for(std::chrono::seconds{30}));

                PPR_TEST_ASSERT(not driver.setSpeed(2u));
                owner.update(TimeSpan{std::chrono::seconds{1}} / driver.tickHz());
                const auto writer = owner.m_runtime.worldWriterTicket();
                PPR_TEST_ASSERT(writer and driver.physicsPending() and not driver.editPending());
                driver.setPaused(true);
                PPR_TEST_ASSERT(driver.paused() and not driver.presentationBoundary());
                PPR_TEST_ASSERT(owner.m_runtime.worldWriterTicket() == writer);

                release_frame.release();
                resumed = true;
            }

            owner.drain();
            owner.update(TimeSpan{});
            const auto drained = driver.releasedBoundary();
            PPR_TEST_ASSERT(drained and drained->m_released_sequence > readable->m_released_sequence);
            PPR_TEST_ASSERT(driver.paused() and not driver.physicsPending() and not driver.editPending());
            PPR_TEST_ASSERT(not owner.m_runtime.worldWriterTicket() and not driver.particleSnapshotCurrent());
            PPR_TEST_ASSERT(driver.tickCount() == checkpoint.m_tick + 1u);
            PPR_TEST_ASSERT(driver.matterState() == nullptr);
            driver.setPaused(false);

            if (replay == 0u) {
                const GridWorldIdentity previous{501u, 30u, saved->m_descriptor.m_content_fingerprint};
                driver.bindParticlePresentation(previous);
                auto old_view = driver.particleView();
                PPR_TEST_ASSERT(old_view and old_view->current());

                auto candidate = restoreWorldCheckpoint(fixture.m_catalog, *saved, 31u);
                PPR_TEST_ASSERT(candidate.has_value());
                replacement = std::move(*candidate);
                transition = {};
                transition.m_previous = {previous, true, true, true, true, false};
                transition.m_phase = game::ESessionWorldPhase::detaching;

                // This begins with genuinely stale CPU coordinates after the
                // resident tick. Snapshot/detach must precede candidate prepare.
                while (advance_transition({}) != game::ESessionWorldStep::activate) {
                    owner.drain();
                    std::this_thread::yield();
                }

                PPR_TEST_ASSERT(driver.particleSnapshotCurrent() and not driver.matterAttached());
                PPR_TEST_ASSERT(driver.particleSnapshotTick() == checkpoint.m_tick + 1u);
                PPR_TEST_ASSERT(old_view->current() and old_view->m_world == previous);
                PPR_TEST_ASSERT(not replacement->matterAttached() and driver.paused());

                // GPU candidate cleanup alone cannot resume old ownership while
                // graphics still holds an unacknowledged reversible candidate.
                PPR_TEST_ASSERT(advance_transition({.m_cancel = true}) == game::ESessionWorldStep::wait);
                PPR_TEST_ASSERT(transition.m_phase == game::ESessionWorldPhase::cancelling);
                PPR_TEST_ASSERT(not driver.matterAttached() and old_view->current());
                while (advance_transition({.m_cancel = true, .m_renderer_idle = true}) !=
                       game::ESessionWorldStep::release_candidate) {
                    owner.drain();
                }

                PPR_TEST_ASSERT(not replacement->matterDeviceOwned());

                // A real executing frame delays an ADMITTED resume in the same
                // owned slot. This is not an admission-busy-only witness.
                bool frame_released = false;
                PPR_DEFER {
                    if (not frame_released) {
                        release_frame.release();
                    }
                };

                RenderFrameRequest frame_request{};
                auto &packet = frame_request.m_packet.emplace();
                packet.m_frame_id = 1u;
                packet.m_framebuffer_size = int2{64, 64};

                PPR_TEST_ASSERT(not lane.submitFrame(std::move(frame_request)));
                PPR_TEST_ASSERT(frame_entered.try_acquire_for(std::chrono::seconds{30}));
                PPR_TEST_ASSERT(lane.operationAvailability().m_available);

                bool close_requested = false;
                u32 transition_turns = 0u, ordinary_updates = 0u;

                const auto service_turn = [&](const bool close) {
                    close_requested = close_requested or close;

                    if (game::sessionTransitionOwnsDriverService(transition)) {
                        ++transition_turns;
                        return advance_transition({.m_cancel = close_requested});
                    }

                    ++ordinary_updates;
                    PPR_TEST_ASSERT(not driver.update({}));
                    return game::ESessionWorldStep::wait;
                };

                PPR_TEST_ASSERT(service_turn(false) == game::ESessionWorldStep::wait);
                PPR_TEST_ASSERT(owner.m_runtime.requestPending() and not owner.m_runtime.serviceReady());
                PPR_TEST_ASSERT(not lane.operationAvailability().m_available);
                PPR_TEST_ASSERT(not driver.matterAttached() and driver.matterServicePending());
                PPR_TEST_ASSERT(transition.m_phase == game::ESessionWorldPhase::resuming);

                PPR_TEST_ASSERT(service_turn(true) == game::ESessionWorldStep::wait);
                PPR_TEST_ASSERT(close_requested and transition_turns == 2u and ordinary_updates == 0u);
                PPR_TEST_ASSERT(not driver.matterAttached() and driver.matterServicePending());
                PPR_TEST_ASSERT(driver.tickCount() == checkpoint.m_tick + 1u and old_view->current());

                release_frame.release();
                frame_released = true;

                while (not owner.m_runtime.serviceReady()) {
                    std::this_thread::yield();
                }

                // Completed but unconsumed is exactly the next-service R3
                // trigger: ordinary service would still see the detached owner.
                PPR_TEST_ASSERT(owner.m_runtime.requestPending() and not driver.matterAttached());
                PPR_TEST_ASSERT(driver.matterServicePending() and not lane.operationAvailability().m_available);
                PPR_TEST_ASSERT(game::sessionTransitionOwnsDriverService(transition));
                PPR_TEST_ASSERT(service_turn(false) == game::ESessionWorldStep::restore);
                PPR_TEST_ASSERT(transition_turns == 3u and ordinary_updates == 0u and close_requested);
                PPR_TEST_ASSERT(not game::sessionTransitionOwnsDriverService(transition));
                PPR_TEST_ASSERT(transition.m_previous.m_world == previous and transition.m_previous.m_ready);
                PPR_TEST_ASSERT(transition.m_previous.m_presented and not transition.m_previous.m_paused);

                // The host may now handle its latched close. Without close,
                // subsequent ordinary service is eligible again and adds no tick.
                close_requested = false;
                PPR_TEST_ASSERT(service_turn(false) == game::ESessionWorldStep::wait);
                PPR_TEST_ASSERT(ordinary_updates == 1u and driver.tickCount() == checkpoint.m_tick + 1u);
                PPR_TEST_ASSERT(driver.matterAttached() and not driver.paused());
                PPR_TEST_ASSERT(driver.particleView()->m_world == previous and old_view->current());
                PPR_TEST_ASSERT(driver.tickCount() == checkpoint.m_tick + 1u);
                old_view.reset();
            }

            // Main retains the source through copy/reconstruction and captures
            // body awake values before the existing worker receives the driver.
            WorldJob capture{
                parallel::backgroundPool(),
                [](const ColonyDriverDesc &, const sim::GenerationExecution &,
                    config::Diagnostics &) -> Expected<std::unique_ptr<ColonyDriver>> {
                    // Capture/override-only fixtures must never admit a default generation.
                    return std::unexpected{std::make_error_code(std::errc::operation_not_permitted)};
                }};
            PPR_TEST_ASSERT(not capture.requestCheckpoint(owner.m_driver));
            PPR_TEST_ASSERT(not owner.m_driver);

            PPR_TEST_ASSERT(not capture.update(false));

            if (replay != 0u) {
                capture.cancel(); // The admitted copy must drain before return.
            }

            while (capture.view().m_state != EWorldJobState::prepared) {
                PPR_TEST_ASSERT(not capture.update(true));
                std::this_thread::yield();
            }

            if (replay == 0u) {
                PPR_TEST_ASSERT(not capture.view().m_error);

                const auto frozen = capture.takeCheckpoint();
                PPR_TEST_ASSERT(frozen.m_tick == checkpoint.m_tick + 1u);
                PPR_TEST_ASSERT(not validateWorldCheckpoint(frozen, *fixture.m_catalog));
            } else {
                PPR_TEST_ASSERT(capture.view().m_error == std::errc::operation_canceled);
            }

            owner.m_driver = capture.takeCaptured();
            PPR_TEST_ASSERT(owner.m_driver.get() == &driver and driver.particleSnapshotCurrent());
            PPR_TEST_ASSERT(driver.particleSnapshotTick() == checkpoint.m_tick + 1u);

            while (capture.busy()) {
                PPR_TEST_ASSERT(not capture.update(true));
                std::this_thread::yield();
            }

            transition = {};
            transition.m_phase = game::ESessionWorldPhase::resuming;
            transition.m_returning = true;
            transition.m_previous.m_paused = false;
            transition.m_reservation_epoch = 78u;
            const GridWorldIdentity restored{
                503u + replay, driver.worldGeneration(), saved->m_descriptor.m_content_fingerprint};
            while (advance_transition({.m_world = restored}) != game::ESessionWorldStep::render_return) {
                owner.drain();
            }

            PPR_TEST_ASSERT(driver.paused() and driver.matterAttached());
            PPR_TEST_ASSERT(transition.m_phase == game::ESessionWorldPhase::awaiting_presentation);
            PPR_TEST_ASSERT(advance_transition({.m_activated = true}) == game::ESessionWorldStep::wait);

            RenderFrameResult returned{};
            returned.m_reservation_epoch = 78u;
            returned.m_presented = true;
            returned.m_presented_grid = restored;
            returned.m_presented_particles = transition.m_expected;
            returned.m_world_boundary = transition.m_expected_boundary;
            returned.m_dropped = true;
            PPR_TEST_ASSERT(advance_transition({.m_frame = &returned}) == game::ESessionWorldStep::wait);
            PPR_TEST_ASSERT(driver.paused() and driver.tickCount() == checkpoint.m_tick + 1u);
            returned.m_dropped = false;
            PPR_TEST_ASSERT(advance_transition({.m_frame = &returned}) == game::ESessionWorldStep::finish);
            PPR_TEST_ASSERT(not driver.paused());
            PPR_TEST_ASSERT(advance_transition({.m_frame = &returned}) == game::ESessionWorldStep::wait);

            PPR_TEST_ASSERT(driver.tickCount() == checkpoint.m_tick + 1u);
            PPR_TEST_ASSERT(driver.matterState()->m_identity.m_publication == 9u);
            PPR_TEST_ASSERT(driver.matterState()->m_identity.m_terrain_revision == 4u);
            PPR_TEST_ASSERT(driver.matterState()->m_next_id == saved->m_current_matter.m_next_id);

            for (std::size_t row = 0u; row < driver.matterState()->m_particles.size(); ++row) {
                const auto words = std::bit_cast<std::array<u32, 24u>>(driver.matterState()->m_particles[row]);
                if (replay == 0u)
                    first.push_back(words);
                else
                    PPR_TEST_ASSERT(words == first[row]);
            }

            const auto recaptured = captureWorldCheckpoint(driver, driver.preparedWorld()->generated());
            PPR_TEST_ASSERT(recaptured.has_value());
            PPR_TEST_ASSERT(recaptured->m_current_matter.m_identity == driver.matterState()->m_identity);

            const auto &bodies = recaptured->m_snapshot.m_bodies;
            PPR_TEST_ASSERT(not bodies.m_records.empty());
            PPR_TEST_ASSERT(bodies.m_records[0u].m_state.m_y != saved->m_snapshot.m_bodies.m_records[0u].m_state.m_y);
            if (replay == 0u)
                first_bodies = bodies;
            else
                PPR_TEST_ASSERT(bodies == *first_bodies);

            const auto *const definition = driver.registry().get<sim::BodyDefinition>(*saved->m_controlled);
            PPR_TEST_ASSERT(definition != nullptr);
            PPR_TEST_ASSERT(definition_values(*definition) == definition_values(*saved_definition));

            for (;;) {
                const auto detached = driver.advanceDetachMatter();
                PPR_TEST_ASSERT(detached.has_value());
                if (*detached) {
                    break;
                }

                owner.drain();
                std::this_thread::yield();
            }
        }
    };

    // ------------------------------------------------------------------
    // sustained actual dug-sand integration
    // ------------------------------------------------------------------

    void observeActualDugRendering(
        UnitTest::IRun &_, const MatterState &state, ColonyDriver &driver, const WorldCheckpoint &checkpoint,
        const ContentCatalog &catalog, const ContentPresentation &presentation, const u32 tick, const DigRect dig,
        const bool long_diagnostic = false, const bool long_focus = false, const bool seed_reference = false) {
        PPR_TEST_ASSERT(not seed_reference or long_diagnostic);
        PPR_TEST_ASSERT(not long_focus or long_diagnostic);
        // A restored driver has resident runtime without PreparedWorld-backed
        // catalog/profile/metric accessors. Take those explicit owned inputs from
        // its validated checkpoint and fixture catalog, preserving normal staging.
        const auto &descriptor = checkpoint.m_descriptor;
        const auto *const profile = catalog.findWorld(descriptor.m_profile);
        PPR_TEST_ASSERT(profile != nullptr and catalog.contentFingerprint().has_value());
        PPR_TEST_ASSERT(*catalog.contentFingerprint() == descriptor.m_content_fingerprint);
        PPR_TEST_ASSERT(presentation.catalog().get() == &catalog);
        PPR_TEST_ASSERT(presentation.generation() == asset::RequestGeneration{driver.worldGeneration()});
        PPR_TEST_ASSERT(state.m_cell_metres == 1.0 / double(descriptor.m_metric.m_cells_per_metre));
        PPR_TEST_ASSERT(state.m_thickness_metres == descriptor.m_metric.m_reference_thickness_m);
        // Client-owned presentation job stamp; numerical/source epochs and
        // metadata remain the runtime's unmodified committed values.
        const GridWorldIdentity render_world{1u, driver.worldGeneration(), presentation.fingerprint()};
        if (not seed_reference) {
            driver.bindParticlePresentation(render_world);
        }
        auto packet = captureCatalogPresentation(
            presentation, descriptor.m_profile, profile->m_default_wall_material_id,
            descriptor.m_metric.m_cells_per_metre, descriptor.m_metric.m_reference_thickness_m);
        PPR_TEST_ASSERT(packet.has_value());
        packet->m_world_generation = driver.worldGeneration();
        packet->m_seed = driver.seed();
        packet->m_tick = driver.tickCount();
        packet->m_frame_id = tick;
        packet->m_full_refresh = true;
        packet->m_initial_matter_valid = checkpoint.m_initial_matter_valid;
        const char *const source_name = seed_reference ? "frozen_rows_seed_reference" : "resident_gpu";
        if (seed_reference) {
            const auto physical = captureMovingMatter(state, state.m_particles);
            PPR_TEST_ASSERT(physical.has_value());
            for (const auto &batch: physical->m_chunks) {
                auto rows = std::make_shared<Array<GridParticleInstance>>();
                for (const auto &record: batch.records()) {
                    // Authored element IDs and physical properties come from
                    // actual emitted metadata, never the solver's material class.
                    rows->push_back(
                        {record.m_id, record.m_x_m, record.m_y_m, record.m_volume_m3, record.m_mass_kg,
                            record.m_temperature_k, record.m_material});
                }

                packet->m_particle_batches.push_back({sim::chunkIndexOf(batch.m_position), std::move(rows)});
            }

            packet->m_gpu_particles.reset();
            _.log(
                std::format(
                    "DUG-REFERENCE-SOURCE source=frozen_rows_seed_reference endpoint={} rows={} driver_tick={} authored_material_first={} source_class_first={} physical_steps_after_dig=0",
                    tick, state.m_particles.size(), driver.tickCount(), state.m_records.front().m_material,
                    state.m_particles.front().m_material));
        } else {
            packet->m_gpu_particles = driver.particleView();
            PPR_TEST_ASSERT(packet->m_gpu_particles and packet->m_gpu_particles->current());
            const auto &view = *packet->m_gpu_particles;
            _.log(
                std::format(
                    "ACTUAL-DUG-SOURCE tick={} state_rows={} metadata_count={} moving_count={} cell_m={} origin={} metadata_version={} device_epoch={} publication={} world_job={} world_generation={} catalog_fp={} render_fp={} view_fp={}",
                    tick, state.m_particles.size(), view.m_metadata->m_count, view.m_metadata->m_moving_count,
                    view.m_metadata->m_cell_metres, view.m_origin, view.m_metadata->m_version, view.m_device_epoch,
                    view.m_publication, view.m_world.m_job_id, view.m_world.m_world_generation,
                    descriptor.m_content_fingerprint, render_world.m_content_fingerprint,
                    view.m_world.m_content_fingerprint));
            PPR_TEST_ASSERT(view.m_metadata->m_count == state.m_particles.size());
            PPR_TEST_ASSERT(view.m_metadata->m_moving_count == state.m_particles.size());
            _.log(
                std::format(
                    "ACTUAL-DUG-VIEW current={} metadata_rows={} layout={} stride={} readonly_stride={} hot_element={} hot_bytes={} cold_element={} cold_bytes={}",
                    view.current(), view.m_metadata->m_rows.get() != nullptr, view.m_layout, view.m_stride,
                    view.m_readonly_stride, view.m_numerical->getDesc().elementSize, view.m_numerical->getDesc().size,
                    view.m_readonly->getDesc().elementSize, view.m_readonly->getDesc().size));
            PPR_TEST_ASSERT(view.m_world == render_world);
            PPR_TEST_ASSERT(view.m_metadata->m_rows.get() != nullptr and view.m_origin == 3.0);
            PPR_TEST_ASSERT(
                view.m_layout == kGridParticleNumericalLayout and view.m_stride == kGridParticleNumericalStride);
            PPR_TEST_ASSERT(view.m_readonly_stride == kGridParticleReadonlyStride);
            PPR_TEST_ASSERT(view.m_metadata->m_cell_metres == state.m_cell_metres);
            PPR_TEST_ASSERT(view.m_numerical->getDesc().elementSize == kGridParticleNumericalStride);
            PPR_TEST_ASSERT(view.m_readonly->getDesc().elementSize == kGridParticleReadonlyStride);
            PPR_TEST_ASSERT(
                view.m_numerical->getDesc().size >=
                std::max(1u, view.m_metadata->m_moving_count) * u64(kGridParticleNumericalStride));
            PPR_TEST_ASSERT(
                view.m_readonly->getDesc().size >=
                std::max(1u, view.m_metadata->m_moving_count) * u64(kGridParticleReadonlyStride));
        }

        const auto &source_grid = driver.grid();
        for (u32 index = 0u; index < source_grid.chunkCount(); ++index) {
            const sim::ChunkPos pos{index % source_grid.chunksPerEdge(), index / source_grid.chunksPerEdge()};
            if (not source_grid.contains(pos) or not source_grid.isResident(pos)) {
                continue;
            }

            const auto cells = source_grid.residentCells(pos);
            PPR_TEST_ASSERT(cells and cells->size() == sim::kCellsPerChunk);
            packet->m_resident_chunks.push_back(pos);
            SimChunkCells payload{.m_pos = pos};
            payload.m_cells.assign(cells->begin(), cells->end());
            packet->m_chunk_cells.push_back(std::move(payload));
        }

        GridStagedFrame captured;
        PPR_TEST_ASSERT(not buildGridStagedFrame(*packet, captured));
        PPR_TEST_ASSERT(captured.m_content_fingerprint == render_world.m_content_fingerprint);
        if (not seed_reference) {
            PPR_TEST_ASSERT(captured.m_gpu_particles->m_world.m_content_fingerprint == captured.m_content_fingerprint);
        }

        PPR_TEST_ASSERT(captured.m_terrain_images.size() == presentation.textures().size());

        const auto rhi = IRhiService::get();
        const auto shaders = IShaderService::get();
        Renderer renderer;
        PPR_TEST_ASSERT(not renderer.initialize(*rhi));
        PPR_DEFER {
            PPR_TEST_ASSERT(not renderer.shutdown());
        };
        auto &device = rhi->getDevice();
        struct Point {
            double x, y, radius;
        };
        Array<Point> points;
        u64 hash = 14695981039346656037ull;
        for (const auto &particle: state.m_particles) {
            if (not long_diagnostic) {
                PPR_TEST_ASSERT(particle.m_volume == 1.0f);
            }

            points.push_back(
                {(double(particle.m_position_x) - 3.0) * state.m_cell_metres,
                    (double(particle.m_position_y) - 3.0) * state.m_cell_metres,
                    std::sqrt(
                        double(particle.m_volume) * state.m_cell_metres * state.m_cell_metres / std::numbers::pi)});
            for (const auto byte: std::as_bytes(std::span{&particle, 1u})) {
                hash = (hash ^ std::to_integer<u8>(byte)) * 1099511628211ull;
            }
        }

        // Derive close-contact interstices from the actual frozen positions.
        // Four nearby convex corners (all turns >=25 degrees, sides <=1.25h)
        // enclose the test point. Wide granular pores and free edges are excluded.
        const double spacing = state.m_cell_metres;
        const auto distance = [](const Point &a, const Point &b) { return std::hypot(a.x - b.x, a.y - b.y); };
        Array<Point> interstices;
        const double floor_top = double(dig.m_min.m_y - 4u) * spacing;
        if (not long_diagnostic) {
            for (const auto &a: points) {
                for (const auto &b: points) {
                    if (b.x - a.x < 0.5 * spacing or b.x - a.x > 1.4 * spacing or std::abs(b.y - a.y) > 0.4 * spacing) {
                        continue;
                    }

                    for (const auto &d: points) {
                        if (d.y - a.y < 0.5 * spacing or
                            d.y - a.y > 1.4 * spacing or
                            std::abs(d.x - a.x) > 0.4 * spacing) {
                            continue;
                        }

                        const Point target{b.x + d.x - a.x, b.y + d.y - a.y, 0.0};
                        const auto corner = std::ranges::min_element(
                            points, {}, [&](const Point &p) { return distance(p, target); });
                        if (corner == points.end() or distance(*corner, target) > 0.35 * spacing) {
                            continue;
                        }

                        const std::array<Point, 4u> quad{a, b, *corner, d};
                        bool enclosed = true;
                        for (u32 i = 0u; i < 4u; ++i) {
                            const auto &p = quad[i];
                            const auto &q = quad[(i + 1u) % 4u];
                            const auto &r = quad[(i + 2u) % 4u];
                            const double first = distance(p, q);
                            const double second = distance(q, r);
                            const double cross = (q.x - p.x) * (r.y - q.y) - (q.y - p.y) * (r.x - q.x);
                            enclosed = enclosed and
                                       first >= 0.5 * spacing and
                                       first <= 1.25 * spacing and
                                       second >= 0.5 * spacing and
                                       second <= 1.25 * spacing and
                                       cross >= 0.4226182617 * first * second;
                        }

                        const Point centre{
                            (a.x + b.x + corner->x + d.x) * 0.25, (a.y + b.y + corner->y + d.y) * 0.25, 0.0};
                        if (enclosed and centre.y > floor_top + 2.0 * a.radius) {
                            interstices.push_back(centre);
                        }
                    }
                }
            }
        }

        const char *const qa = std::getenv("PPR_GRID_QA_DIR");
        if (qa != nullptr and *qa != '\0' and not long_focus and not seed_reference) {
            std::filesystem::create_directories(qa);
            std::ofstream raw{
                std::filesystem::path{qa} / std::format("actual-dug-tick-{}-{}.gpu-rows.bin", tick, hash),
                std::ios::binary};
            raw.write(
                reinterpret_cast<const char *>(state.m_particles.data()),
                std::streamsize(state.m_particles.size() * sizeof(matter::GpuParticle)));
            PPR_TEST_ASSERT(raw.good());
        }

        rhi::TextureDesc desc{};
        desc.type = rhi::TextureType::Texture2D;
        desc.size = {512u, 512u, 1u};
        desc.format = rhi::Format::RGBA8Unorm;
        desc.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::CopySource));
        desc.defaultState = rhi::ResourceState::RenderTarget;
        rhi::ComPtr<rhi::ITexture> target;
        PPR_TEST_ASSERT(not make_error_code(device.createTexture(desc, nullptr, target.writeRef())));
        double origin_x = double(dig.m_min.m_x) * spacing - 4.0;
        double origin_y = double(dig.m_min.m_y) * spacing - 5.0;
        double width_m = 12.0;
        if (long_diagnostic) {
            double min_x = std::numeric_limits<double>::infinity(), min_y = min_x;
            double max_x = -min_x, max_y = -min_x, max_radius = 0.0;
            for (const auto &point: points) {
                min_x = std::min(min_x, point.x);
                min_y = std::min(min_y, point.y);
                max_x = std::max(max_x, point.x);
                max_y = std::max(max_y, point.y);
                max_radius = std::max(max_radius, point.radius);
            }

            const double margin = std::max(2.0 * spacing, 2.0 * max_radius);
            // Include the actual floor top while fitting every particle and a
            // finite grain margin. Only this explicit diagnostic changes camera.
            min_y = std::min(min_y, floor_top);
            width_m = std::max(max_x - min_x, max_y - min_y) + 2.0 * margin;
            origin_x = (min_x + max_x - width_m) * 0.5;
            origin_y = (min_y + max_y - width_m) * 0.5;
            u32 window_centres = 0u;
            if (long_focus) {
                Array<double> sorted_x;
                sorted_x.reserve(points.size());
                for (const auto &point: points) {
                    sorted_x.push_back(point.x);
                }

                std::ranges::sort(sorted_x);
                std::size_t right = 0u, best_left = 0u, best_right = 0u;
                for (std::size_t left = 0u; left < sorted_x.size(); ++left) {
                    while (right < sorted_x.size() and sorted_x[right] - sorted_x[left] <= 12.0) {
                        ++right;
                    }

                    if (right - left > best_right - best_left) {
                        best_left = left;
                        best_right = right;
                    }
                }

                width_m = 12.0;
                origin_x = (sorted_x[best_left] + sorted_x[best_right - 1u]) * 0.5 - 6.0;
                origin_y = floor_top - 2.0;
                window_centres = static_cast<u32>(best_right - best_left);
            }

            u32 visible_centres = 0u;
            for (const auto &point: points) {
                visible_centres += point.x >= origin_x and
                                           point.x <= origin_x + width_m and
                                           point.y >= origin_y and
                                           point.y <= origin_y + width_m
                                       ? 1u
                                       : 0u;
            }

            _.log(
                std::format(
                    "ACTUAL-DUG-DIAGNOSTIC-VIEW tick={} origin={},{} width_m={} grain_margin_m={} quad_coverage_oracle=not_run raw_rows={} focus={} visible_centres={} total_centres={} focus_window_centres={} source={}",
                    tick, origin_x, origin_y, width_m, long_focus ? 0.0 : margin, not long_focus and not seed_reference,
                    long_focus, visible_centres, points.size(), window_centres, source_name));
        }
        CameraModel model{};
        model.m_camera_mode = ECameraProjection::orthographic;
        model.m_ortho_scale = float(width_m) / 512.0f;
        model.m_origin = float3{float(origin_x), float(origin_y), -0.5f};
        Camera camera{ECameraProjection::orthographic};
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, 512, 512}});
        const float3 centre{float(origin_x + width_m * 0.5), float(origin_y + width_m * 0.5), -0.5f};
        model.m_origin = centre - camera.getRight() * float(width_m * 0.5) - camera.getUp() * float(width_m * 0.5);
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, 512, 512}});
        auto snapshot = camera.getSnapshot();
        snapshot.m_has_camera_cut = false;
        const auto viewport = rhi::Viewport::fromSize(512.0f, 512.0f);
        const auto scissor = rhi::ScissorRect::fromSize(512u, 512u);
        // Neutral solid body reference before raster filtering. Only close
        // contacts inside this threshold are required to paint; the smoothed
        // boundary and marker may legitimately fill more of the void.
        const auto authoredSolidBody = [](const Point &centre, const Point &sample) {
            constexpr double support_scale = 1.5259485586443693;
            constexpr double threshold_inset = 0.09316753739;
            constexpr double corner = static_cast<double>(kGridParticleSolidCornerQ);
            constexpr double inner = static_cast<double>(kGridParticleSolidHalfExtentQ) - corner;
            const double support = centre.radius * support_scale;
            const double x = std::abs(sample.x - centre.x) / support - inner;
            const double y = std::abs(sample.y - centre.y) / support - inner;
            const double distance = std::hypot(std::max(x, 0.0), std::max(y, 0.0)) +
                                    std::min(std::max(x, y), 0.0) -
                                    corner;
            return distance <= -threshold_inset;
        };

        const auto authoredPaint = [&](const Point &sample) {
            for (const Point &centre: points) {
                if (authoredSolidBody(centre, sample)) {
                    return true;
                }
            }

            return false;
        };

        std::array<u64, 1u> core_samples{}, core_holes{}, packed_samples{}, packed_holes{}, open_pores{};
        for (u32 appearance = 0u; appearance < (qa != nullptr and *qa != '\0' ? 2u : 1u); ++appearance) {
            {
                GridPass grid;
                PPR_TEST_ASSERT(not grid.initialize(*rhi, *shaders, std::filesystem::current_path()));
                PPR_DEFER {
                    const auto submitted = renderer.lastSubmittedFenceValue();
                    if (submitted != kFenceValueNone) {
                        PPR_TEST_ASSERT(not renderer.waitForFenceValue(submitted));
                    }

                    PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
                    PPR_TEST_ASSERT(not grid.shutdown());
                };
                auto stage = captured;
                if (appearance == 0u) {
                    stage.m_has_background = false;
                    for (auto &visual: stage.m_terrain_visuals) {
                        visual.m_color_rgba = 0x0000ffffu;
                        visual.m_texture_index = 0xffffffffu;
                        visual.m_normal_texture_index = 0xffffffffu;
                        visual.m_opacity = 1.0f;
                        visual.m_ior = 1.0f;
                        std::ranges::fill(visual.m_emissive_rgb, 0.0f);
                        visual.m_emissive_strength = 0.0f;
                    }
                }

                const auto observe = [&](const char *const phase, const bool admitted = true) {
                    const auto observations = grid.observations();
                    _.log(
                        std::format(
                            "ACTUAL-DUG-GRID tick={} authored={} phase={} instances={} dispatches={} draws={} particle_bytes={} source={}",
                            tick, appearance != 0u, phase, observations.m_particle_instances,
                            observations.m_dispatch_commands, observations.m_draw_commands,
                            observations.m_particle_buffer_bytes, source_name));
                    if (admitted) {
                        PPR_TEST_ASSERT(observations.m_particle_instances == state.m_particles.size());
                    }
                };

                PPR_TEST_ASSERT(
                    not grid.stageWorldCandidate(render_world.m_job_id, render_world.m_world_generation, stage, true));
                observe("staged", not seed_reference);
                for (;;) {
                    const auto prepared = grid.advanceWorldCandidate(device, renderer.completedFenceValue());
                    PPR_TEST_ASSERT(prepared.has_value());
                    if (*prepared) {
                        break;
                    }

                    const auto submitted = renderer.lastSubmittedFenceValue();
                    if (submitted != kFenceValueNone) {
                        PPR_TEST_ASSERT(not renderer.waitForFenceValue(submitted));
                    }

                    PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
                }

                PPR_TEST_ASSERT(not grid.activateWorldCandidate(
                    render_world.m_job_id, render_world.m_world_generation, render_world.m_content_fingerprint));
                PPR_TEST_ASSERT(grid.activeWorldIdentity() == render_world);

                // The solver's live epoch is not the fixture's to move. Install the
                // same published buffers behind an epoch the fixture owns, so
                // advancing it reproduces "the publisher released a newer epoch
                // after this view was captured" exactly (the same seam the
                // workshop lease gate uses).
                auto live = std::make_shared<std::atomic<u64>>(1u);
                GridParticleGpuView installed{};
                if (not seed_reference) {
                    live->store(stage.m_gpu_particles->m_device_epoch, std::memory_order_release);
                    installed = *stage.m_gpu_particles;
                    installed.m_live_epoch = live;
                    PPR_TEST_ASSERT(installed.current());
                    PPR_TEST_ASSERT(not grid.applyGpuParticleView(installed));
                }
                observe("activated");

                PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot));
                const auto draw = [&](const DrawContext &context) -> std::error_code {
                    PPR_RETURN_ERROR_ON_FAIL(CheckpointTests, grid.renderBackground(context));
                    PPR_RETURN_ERROR_ON_FAIL(CheckpointTests, grid.render(context));
                    return grid.renderParticles(context);
                };

                const auto prepare = [&](const PreRenderContext &context) -> std::error_code {
                    PPR_RETURN_ERROR_ON_FAIL(
                        CheckpointTests, grid.prepareBackgroundInputs(context, snapshot, viewport, scissor));
                    PPR_RETURN_ERROR_ON_FAIL(
                        CheckpointTests, grid.prepareBackground(context, snapshot, viewport, scissor));
                    PPR_RETURN_ERROR_ON_FAIL(CheckpointTests, grid.prepareGpuParticles(context));
                    observe("prepared");
                    return grid.prepareParticleSurface(context, snapshot, viewport, scissor);
                };

                DrawSubmission submission{"actual dug solid frozen source", draw};
                submission.m_viewport = viewport;
                submission.m_scissor = scissor;

                // One frame, settled and read back. The colour target clears per
                // frame, so two frames that draw the same retained rows produce
                // byte-identical images: that is the held-row evidence.
                const auto render_frame = [&](const PreRenderCallback prepare_callback) {
                    PPR_TEST_ASSERT(not renderer.renderToTexture(*target.get(), {submission}, {}, prepare_callback));
                    const auto value = renderer.lastSubmittedFenceValue();
                    grid.notifyFrameSubmitted(value);
                    PPR_TEST_ASSERT(not renderer.waitForFenceValue(value));
                    PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
                    return value;
                };
                const auto read_target = [&]() {
                    shader::ComPtr<ISlangBlob> blob{};
                    rhi::SubresourceLayout read_layout{};
                    PPR_TEST_ASSERT(
                        not make_error_code(device.readTexture(target.get(), 0u, 0u, blob.writeRef(), &read_layout)));
                    const auto *const data = static_cast<const std::byte *>(blob->getBufferPointer());
                    return Array<std::byte>(data, data + blob->getBufferSize());
                };
                const u32 orientation_rows = installed.m_metadata ? installed.m_metadata->m_count : 0u;
                const auto read_orientation = [&]() {
                    Array<std::byte> bytes(static_cast<std::size_t>(orientation_rows) * sizeof(ParticleOrientationGpu));
                    rhi::IBuffer *const accepted = grid.particleOrientationAcceptedForTest();
                    if (accepted == nullptr or bytes.empty()) {
                        return bytes;
                    }

                    PPR_TEST_ASSERT(not make_error_code(device.readBuffer(accepted, 0u, bytes.size(), bytes.data())));
                    return bytes;
                };

                // A hold before the renderer ever packed presents no particles and
                // errors nowhere (plan §3): the epoch moved on and there are no
                // retained rows, so the particle entries simply draw nothing.
                if (not seed_reference) {
                    live->store(installed.m_device_epoch + 1u, std::memory_order_release);
                    PPR_TEST_ASSERT(not installed.current());
                    PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot));

                    const auto prepare_never_packed = [&](const PreRenderContext &context) -> std::error_code {
                        PPR_RETURN_ERROR_ON_FAIL(
                            CheckpointTests, grid.prepareBackgroundInputs(context, snapshot, viewport, scissor));
                        PPR_RETURN_ERROR_ON_FAIL(
                            CheckpointTests, grid.prepareBackground(context, snapshot, viewport, scissor));
                        return grid.prepareGpuParticles(context);
                    };

                    std::ignore = render_frame(PreRenderCallback{prepare_never_packed});
                    PPR_TEST_ASSERT(grid.particleHoldAttemptsForTest() == 1u);
                    PPR_TEST_ASSERT(grid.particlePackEncodesForTest() == 0u);
                    PPR_TEST_ASSERT(grid.particleBuffersForTest() == std::array<rhi::IBuffer *, 3u>{});
                    PPR_TEST_ASSERT(grid.particlePresentationForTest() == EParticlePresentation::held);
                    _.log(
                        std::format(
                            "ACTUAL-DUG-FIRST-HOLD tick={} source={} held_attempts={} packs={}", tick, source_name,
                            grid.particleHoldAttemptsForTest(), grid.particlePackEncodesForTest()));

                    // The first real publication ends the hold and packs.
                    installed.m_device_epoch += 1u;
                    PPR_TEST_ASSERT(installed.current());
                    PPR_TEST_ASSERT(not grid.applyGpuParticleView(installed));
                    PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot));
                }

                std::ignore = render_frame(PreRenderCallback{prepare});
                observe("rendered");

                // Publication liveness (plan §3, Task 5). A dig publishes the
                // next tick between capture and presentation; the committed view
                // then keeps its allocation but its contents become the next
                // tick's working pair. This is the recorded trace: advance the
                // installed epoch and present the frame without offering a view,
                // exactly as the production held packet does. The renderer must
                // hold: draw the retained packed rows and stable IDs, encode no
                // pack and read no solver buffer.
                if (not seed_reference) {
                    const auto retained_buffers = grid.particleBuffersForTest();
                    const auto retained_epoch = grid.particlePackedEpochForTest();
                    const auto retained_packs = grid.particlePackEncodesForTest();
                    const auto retained_orientation_role = grid.particleOrientationAcceptedRoleForTest();
                    const auto retained_orientation = read_orientation();
                    const auto before_hold_draws = grid.observations().m_draw_commands;
                    const auto packed_image = read_target();

                    live->store(installed.m_device_epoch + 1u, std::memory_order_release);
                    PPR_TEST_ASSERT(not installed.current());
                    PPR_TEST_ASSERT(grid.gpuParticleFrameCurrent(installed));

                    PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot));
                    std::ignore = render_frame(PreRenderCallback{prepare});

                    const auto held = grid.observations();
                    PPR_TEST_ASSERT(grid.particleHoldAttemptsForTest() == 1u);
                    PPR_TEST_ASSERT(grid.particlePresentationForTest() == EParticlePresentation::held);
                    PPR_TEST_ASSERT(grid.particlePackEncodesForTest() == retained_packs);
                    PPR_TEST_ASSERT(grid.particlePackedEpochForTest() == retained_epoch);
                    PPR_TEST_ASSERT(grid.particleBuffersForTest() == retained_buffers);
                    PPR_TEST_ASSERT(held.m_draw_commands > before_hold_draws);

                    // The held frame drew the retained rows: same camera, same
                    // retained ids/arguments, so the frame is pixel-identical to
                    // the packed frame before the epoch moved. Its accepted
                    // orientation history is untouched too.
                    PPR_TEST_ASSERT(read_target() == packed_image);
                    PPR_TEST_ASSERT(grid.particleOrientationAcceptedRoleForTest() == retained_orientation_role);
                    PPR_TEST_ASSERT(read_orientation() == retained_orientation);

                    // A paused frame during the hold (nothing publishes): the same
                    // retained rows draw again and still without a pack. A
                    // presentation-cache invalidation is deliberately NOT
                    // exercised here: this fixture re-stages no cell payloads, so
                    // `clearCache()` would drop the per-cell terrain words for
                    // every later frame and change the image for a reason
                    // unrelated to the hold (the settlement editor leaf covers a
                    // mid-frame invalidation instead).
                    PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot));
                    std::ignore = render_frame(PreRenderCallback{prepare});
                    PPR_TEST_ASSERT(grid.particleHoldAttemptsForTest() == 2u);
                    PPR_TEST_ASSERT(grid.particlePackEncodesForTest() == retained_packs);
                    PPR_TEST_ASSERT(grid.particleBuffersForTest() == retained_buffers);
                    PPR_TEST_ASSERT(read_target() == packed_image);
                    PPR_TEST_ASSERT(grid.particleOrientationAcceptedRoleForTest() == retained_orientation_role);
                    PPR_TEST_ASSERT(read_orientation() == retained_orientation);

                    _.log(
                        std::format(
                            "ACTUAL-DUG-HELD tick={} source={} held_attempts={} retained_packs={} retained_epoch={} draws={} dispatches={}",
                            tick, source_name, grid.particleHoldAttemptsForTest(), retained_packs, retained_epoch,
                            held.m_draw_commands, held.m_dispatch_commands));

                    // The next current publication re-packs from the new epoch
                    // and resets the hold counter.
                    installed.m_device_epoch += 2u;
                    live->store(installed.m_device_epoch, std::memory_order_release);
                    PPR_TEST_ASSERT(installed.current());
                    PPR_TEST_ASSERT(not grid.applyGpuParticleView(installed));
                    PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot));
                    std::ignore = render_frame(PreRenderCallback{prepare});
                    PPR_TEST_ASSERT(grid.particleHoldAttemptsForTest() == 0u);
                    PPR_TEST_ASSERT(grid.particlePresentationForTest() == EParticlePresentation::current);
                    PPR_TEST_ASSERT(grid.particlePackEncodesForTest() == retained_packs + 1u);

                    // The recovery publication is a new accepted publication (and it
                    // advances the orientation ramp), so the second hold belongs to
                    // that image, not to the first hold's baseline.
                    const auto recovered_image = read_target();
                    const auto recovered_orientation_role = grid.particleOrientationAcceptedRoleForTest();
                    const auto recovered_orientation = read_orientation();

                    // A repeated dig alternates again: the second hold presents
                    // the rows packed by that recovery frame.
                    const auto second_buffers = grid.particleBuffersForTest();
                    const auto second_packs = grid.particlePackEncodesForTest();
                    live->store(installed.m_device_epoch + 1u, std::memory_order_release);
                    PPR_TEST_ASSERT(not installed.current());
                    PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot));
                    std::ignore = render_frame(PreRenderCallback{prepare});
                    PPR_TEST_ASSERT(grid.particleHoldAttemptsForTest() == 1u);
                    PPR_TEST_ASSERT(grid.particlePackEncodesForTest() == second_packs);
                    PPR_TEST_ASSERT(grid.particleBuffersForTest() == second_buffers);
                    PPR_TEST_ASSERT(read_target() == recovered_image);
                    PPR_TEST_ASSERT(grid.particleOrientationAcceptedRoleForTest() == recovered_orientation_role);
                    PPR_TEST_ASSERT(read_orientation() == recovered_orientation);

                    installed.m_device_epoch += 2u;
                    live->store(installed.m_device_epoch, std::memory_order_release);
                    PPR_TEST_ASSERT(installed.current());
                    PPR_TEST_ASSERT(not grid.applyGpuParticleView(installed));
                    PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot));
                    std::ignore = render_frame(PreRenderCallback{prepare});
                    PPR_TEST_ASSERT(grid.particleHoldAttemptsForTest() == 0u);
                    PPR_TEST_ASSERT(grid.particlePackEncodesForTest() == second_packs + 1u);
                    observe("recovered");
                }

                shader::ComPtr<ISlangBlob> pixels;
                rhi::SubresourceLayout layout{};
                PPR_TEST_ASSERT(
                    not make_error_code(device.readTexture(target.get(), 0u, 0u, pixels.writeRef(), &layout)));
                const auto *const bytes = static_cast<const u8 *>(pixels->getBufferPointer());
                // Appearance 0 disables the background and the dug cavity cells
                // are vacuum, so inside the accepted silhouette a sample pixel
                // can only show a particle or the opaque terrain that
                // legitimately hides it (plan §3 occlusion). The exact clear
                // colour therefore means "nothing was drawn", independent of how
                // the material-driven shading happens to brighten the tint.
                const ColorAttachmentOps clear_ops{};
                const std::array<u8, 3u> clear_color{
                    static_cast<u8>(std::lround(clear_ops.m_clear_color.x * 255.0f)),
                    static_cast<u8>(std::lround(clear_ops.m_clear_color.y * 255.0f)),
                    static_cast<u8>(std::lround(clear_ops.m_clear_color.z * 255.0f))};
                const auto pixelAt = [&](const Point &point) {
                    const double x = (point.x - origin_x) * 512.0 / width_m;
                    const double y = (origin_y + width_m - point.y) * 512.0 / width_m;
                    PPR_TEST_ASSERT(x >= 0.0 and x < 512.0 and y >= 0.0 and y < 512.0);
                    const u64 offset = u64(y) * layout.rowPitch + u64(x) * 4u;
                    return std::array<u8, 3u>{bytes[offset], bytes[offset + 1u], bytes[offset + 2u]};
                };
                const auto nothingDrawn = [&](const Point &point) {
                    const std::array<u8, 3u> pixel = pixelAt(point);
                    return std::abs(int(pixel[0]) - int(clear_color[0])) <= 1 and
                           std::abs(int(pixel[1]) - int(clear_color[1])) <= 1 and
                           std::abs(int(pixel[2]) - int(clear_color[2])) <= 1;
                };
                if (appearance == 0u and not long_diagnostic) {
                    for (const auto &point: points) {
                        if (point.y <= floor_top + 2.0 * point.radius) {
                            continue;
                        }

                        for (const Point offset:
                            {Point{0.0, 0.0, 0.0}, Point{0.5, 0.0, 0.0}, Point{-0.5, 0.0, 0.0}, Point{0.0, 0.5, 0.0},
                                Point{0.0, -0.5, 0.0}}) {
                            const Point sample{
                                point.x + offset.x * point.radius, point.y + offset.y * point.radius, 0.0};
                            PPR_TEST_ASSERT(authoredSolidBody(point, sample));
                            ++core_samples[0u];
                            if (nothingDrawn(sample)) {
                                ++core_holes[0u];
                                if (core_holes[0u] <= 4u) {
                                    _.log(
                                        std::format(
                                            "ACTUAL-DUG-CORE-HOLE world=({},{}) radius={} holes={}", sample.x, sample.y,
                                            point.radius, core_holes[0u]));
                                }
                            }
                        }
                    }

                    for (const auto &point: interstices) {
                        // Only an interstice the accepted silhouette actually
                        // paints can be a close-contact hole. Wider pores are a
                        // distribution property, not a render defect.
                        if (not authoredPaint(point)) {
                            ++open_pores[0u];
                            continue;
                        }

                        ++packed_samples[0u];
                        if (nothingDrawn(point)) {
                            ++packed_holes[0u];
                            if (packed_holes[0u] <= 4u) {
                                _.log(
                                    std::format(
                                        "ACTUAL-DUG-PORE-HOLE world=({},{}) holes={}", point.x, point.y,
                                        packed_holes[0u]));
                            }
                        }
                    }
                }

                if (qa != nullptr and *qa != '\0') {
                    std::ofstream ppm{
                        std::filesystem::path{qa} /
                            std::format(
                                "{}-tick-{}-{}-native{}.ppm", seed_reference ? "frozen-dug-reference" : "actual-dug",
                                tick, appearance == 0u ? "coverage" : "authored", long_focus ? "-focus" : ""),
                        std::ios::binary};
                    ppm << "P6\n512 512\n255\n";
                    for (u32 y = 0u; y < 512u; ++y) {
                        for (u32 x = 0u; x < 512u; ++x) {
                            ppm.write(reinterpret_cast<const char *>(bytes + y * layout.rowPitch + x * 4u), 3);
                        }
                    }

                    PPR_TEST_ASSERT(ppm.good());
                }

                _.log(
                    std::format(
                        "ACTUAL-DUG tick={} hash={} rows={} authored={} core_samples={} core_holes={} packed_samples={} packed_holes={} open_pores={} oracle={} max_side_h=1.25 diagnostic={} oracle_run={} focus={} source={}",
                        tick, hash, points.size(), appearance != 0u, core_samples[0u], core_holes[0u],
                        packed_samples[0u], packed_holes[0u], open_pores[0u],
                        long_diagnostic ? "not_run" : "convex-close-contact-quads-not-all-pores", long_diagnostic,
                        not long_diagnostic, long_focus, source_name));
            }
        }

        if (not long_diagnostic) {
            for (u32 mode = 0u; mode < core_samples.size(); ++mode) {
                // The sampled region always holds particles. A dense late pile may
                // legitimately expose no close-contact interstice at all: that is a
                // valid no-gap result, not a missing oracle, so emptiness of the
                // pore set is reported rather than asserted.
                PPR_TEST_ASSERT(core_samples[mode] > 0u);
                PPR_TEST_ASSERT(core_holes[mode] == 0u and packed_holes[mode] == 0u);
            }

            // `packed_samples == 0` with `interstices == 0` is the no-gap case;
            // every detected interstice must still be covered where the accepted
            // silhouette paints.
            _.log(
                std::format(
                    "DUG-CONTACT-GATE core_samples={} core_holes={} packed_samples={} packed_holes={} open_pores={} interstices={} verdict={}",
                    core_samples[0u], core_holes[0u], packed_samples[0u], packed_holes[0u], open_pores[0u],
                    interstices.size(), interstices.empty() ? "no_gap_in_probe_region" : "pores_sampled"));
        }
    }

    void exerciseDenseDigDiagnostic(
        UnitTest::IRun &_, const DigRect dig, const bool confined, const bool observe_rendering = false,
        const u32 end_tick = 120u, const std::span<const u32> capture_checkpoints = {},
        const bool long_diagnostic = false, const std::filesystem::path &reference_directory = {},
        const bool compression_diagnostic = false) {
        PPR_TEST_ASSERT(dig.m_width > 0u and dig.m_width <= 16u);
        PPR_TEST_ASSERT(dig.m_height > 0u and dig.m_height <= 16u);

        PPR_TEST_ASSERT(end_tick > 0u and (not long_diagnostic or observe_rendering or compression_diagnostic));
        for (const u32 checkpoint: capture_checkpoints) {
            PPR_TEST_ASSERT(checkpoint > 0u and checkpoint <= end_tick);
        }

        const u32 particle_count = dig.m_width * dig.m_height;

        Fixture fixture;
        const auto *const basalt = fixture.m_catalog->findMaterial("basalt");
        PPR_TEST_ASSERT(basalt != nullptr and basalt->m_reference_density_kg_m3 == 2000.0);

        auto checkpoint = editedCheckpoint(*fixture.m_catalog);
        checkpoint.m_matter = {};
        checkpoint.m_particles = {.m_next_id = 12u};
        auto empty = makeMatterState(
            checkpoint.m_particles, kFineCellMetres, checkpoint.m_descriptor.m_metric.m_reference_thickness_m,
            kMatterGravityY, 1u);
        PPR_TEST_ASSERT(empty.has_value());

        empty->m_identity.m_terrain_revision = 1u;
        checkpoint.m_current_matter = std::move(*empty);
        PPR_TEST_ASSERT(checkpoint.m_current_matter.m_records.empty() and checkpoint.m_current_matter.m_gas.empty());

        sim::ChunkGrid terrain_grid;
        PPR_TEST_ASSERT(not sim::apply(terrain_grid, checkpoint.m_snapshot));
        PPR_TEST_ASSERT(dig.m_min.m_x >= 8u and dig.m_min.m_y >= 8u);
        PPR_TEST_ASSERT(dig.m_min.m_x + dig.m_width + 8u <= sim::kWorldEdge);
        PPR_TEST_ASSERT(dig.m_min.m_y + dig.m_height + 4u <= sim::kWorldEdge);

        if (confined) {
            // Four solid cells enclose every edge of the actual dug cavity.
            for (u32 y = dig.m_min.m_y - 4u; y < dig.m_min.m_y + dig.m_height + 4u; ++y) {
                for (u32 x = dig.m_min.m_x - 4u; x < dig.m_min.m_x + dig.m_width + 4u; ++x)
                    PPR_TEST_ASSERT(not terrain_grid.setCell({x, y}, {basalt->m_numeric_id, 300.0f}));
            }
        } else {
            // The emitted block falls through four empty cell rows onto a
            // four-cell-thick floor, without containing side walls or a roof.
            for (u32 y = dig.m_min.m_y - 8u; y < dig.m_min.m_y - 4u; ++y) {
                const u32 floor_min_x = long_diagnostic ? 0u : dig.m_min.m_x - 8u;
                const u32 floor_max_x = long_diagnostic ? checkpoint.m_descriptor.m_world_edge
                                                        : dig.m_min.m_x + dig.m_width + 8u;
                for (u32 x = floor_min_x; x < floor_max_x; ++x)
                    PPR_TEST_ASSERT(not terrain_grid.setCell({x, y}, {basalt->m_numeric_id, 300.0f}));
            }

            for (u32 y = dig.m_min.m_y; y < dig.m_min.m_y + dig.m_height; ++y) {
                for (u32 x = dig.m_min.m_x; x < dig.m_min.m_x + dig.m_width; ++x)
                    PPR_TEST_ASSERT(not terrain_grid.setCell({x, y}, {basalt->m_numeric_id, 300.0f}));
            }
        }

        if (long_diagnostic) {
            _.log(
                std::format(
                    "ACTUAL-DUG-LONG-FLOOR fine_x=[0,{}) fine_y=[{},{}) thickness_cells=4 sidewalls=false diagnostic_only=true",
                    checkpoint.m_descriptor.m_world_edge, dig.m_min.m_y - 8u, dig.m_min.m_y - 4u));
        }

        auto terrain_snapshot = sim::captureFull(terrain_grid, checkpoint.m_descriptor.m_seed);
        PPR_TEST_ASSERT(terrain_snapshot.has_value());

        checkpoint.m_snapshot.m_deltas = std::move(terrain_snapshot->m_deltas);
        PPR_TEST_ASSERT(not validateWorldCheckpoint(checkpoint, *fixture.m_catalog));

        GpuOwner owner;
        owner.initialize();
        owner.restore(fixture.m_catalog, checkpoint, 61u);
        std::shared_ptr<const ContentPresentation> render_presentation;
        if (observe_rendering) {
            const char *const qa = std::getenv("PPR_GRID_QA_DIR");
            const char *const content_root = std::getenv("PPR_GRID_QA_CONTENT_ROOT");
            if (qa != nullptr and *qa != '\0' and content_root != nullptr and *content_root != '\0') {
                // Keep the fixture's authored texture descriptor and material
                // values. Prepare the shipped rock bytes through the normal
                // owned presentation request so its fingerprint covers them.
                const auto rock = mem::SharedBuffer::mapFile(
                    std::filesystem::path{content_root} / "textures" / "basalt.dds");
                PPR_TEST_ASSERT(rock.has_value());
                const auto bytes = rock->getBufferData();
                fixture.write(
                    "pixel.dds", std::string_view{reinterpret_cast<const char *>(bytes.data()), bytes.size()});
                config::Diagnostics diagnostics;
                auto request = ContentPresentationRequest::start(
                    fixture.m_catalog, asset::RequestGeneration{owner.m_driver->worldGeneration()},
                    context::background(), diagnostics);
                PPR_TEST_ASSERT(request.has_value());
                auto prepared = request->finish(diagnostics);
                PPR_TEST_ASSERT(prepared.has_value());
                render_presentation = std::move(*prepared);
            } else {
                render_presentation = fixture.presentation(owner.m_driver->worldGeneration());
            }
        }

        auto &driver = *owner.m_driver;
        driver.setPaused(true);
        PPR_TEST_ASSERT(driver.particleCount() == 0u);
        PPR_TEST_ASSERT(not driver.requestDig(dig.m_min, dig.m_width, dig.m_height));

        owner.update(TimeSpan{});
        PPR_TEST_ASSERT(not driver.editPending() and driver.captureReady());
        PPR_TEST_ASSERT(driver.digTotal() == particle_count and driver.tickCount() == checkpoint.m_tick);

        const auto emitted = *driver.matterState();
        PPR_TEST_ASSERT(emitted.m_particles.size() == particle_count and emitted.m_records.size() == particle_count);
        PPR_TEST_ASSERT(emitted.m_gas.empty() and emitted.m_next_id == 12u + particle_count);

        if (not reference_directory.empty()) {
            static_assert(sizeof(matter::GpuParticle) == 96u);
            PPR_TEST_ASSERT(long_diagnostic and observe_rendering and particle_count == 256u);
            PPR_TEST_ASSERT(std::filesystem::is_directory(reference_directory));
            for (const u32 endpoint: {120u, 600u, 1800u}) {
                std::filesystem::path source;
                const auto prefix = std::format("actual-dug-tick-{}-", endpoint);
                for (const auto &entry: std::filesystem::directory_iterator(reference_directory)) {
                    const auto name = entry.path().filename().string();
                    if (entry.is_regular_file() and name.starts_with(prefix) and name.ends_with(".gpu-rows.bin")) {
                        PPR_TEST_ASSERT(source.empty());
                        source = entry.path();
                    }
                }

                PPR_TEST_ASSERT(not source.empty());
                const auto mapped = mem::SharedBuffer::mapFile(source);
                PPR_TEST_ASSERT(mapped.has_value());
                const auto bytes = mapped->getBufferData();
                constexpr std::size_t historical_stride = 22u * sizeof(u32);
                const bool historical = bytes.size() == emitted.m_particles.size() * historical_stride;
                PPR_TEST_ASSERT(historical or bytes.size() == emitted.m_particles.size() * sizeof(matter::GpuParticle));
                MatterState reference = emitted;
                u64 hash = 14695981039346656037ull;
                for (const auto byte: bytes) {
                    hash = (hash ^ std::to_integer<u8>(byte)) * 1099511628211ull;
                }

                PPR_TEST_ASSERT(
                    source.filename().string() == std::format("actual-dug-tick-{}-{}.gpu-rows.bin", endpoint, hash));

                // Verify the original capture bytes before extending its same-host
                // 22-word ABI. Never hash a migrated row in place of the evidence.
                for (std::size_t row = 0u; row < reference.m_particles.size(); ++row) {
                    auto words = std::bit_cast<std::array<u32, 24u>>(matter::GpuParticle{});
                    const auto stride = historical ? historical_stride : sizeof(matter::GpuParticle);
                    std::memcpy(words.data(), bytes.data() + row * stride, stride);
                    reference.m_particles[row] = std::bit_cast<matter::GpuParticle>(words);
                }

                const auto physical = captureMovingMatter(reference, reference.m_particles);
                PPR_TEST_ASSERT(physical.has_value());
                reference.m_records.clear();
                for (const auto &batch: physical->m_chunks) {
                    reference.m_records.insert(
                        reference.m_records.end(), batch.records().begin(), batch.records().end());
                }

                std::ranges::sort(reference.m_records, {}, &sim::MatterParticle::m_id);
                PPR_TEST_ASSERT(reference.m_records.size() == emitted.m_records.size());
                const double h = reference.m_cell_metres;
                const double volume_unit = h * h * reference.m_thickness_metres;
                for (std::size_t row = 0u; row < reference.m_records.size(); ++row) {
                    const auto &record = reference.m_records[row];
                    const auto &original = emitted.m_records[row];
                    const auto &particle = reference.m_particles[row];
                    PPR_TEST_ASSERT(record.m_id == original.m_id and record.m_material == original.m_material);
                    PPR_TEST_ASSERT(
                        record.m_volume_m3 == original.m_volume_m3 and record.m_mass_kg == original.m_mass_kg);
                    PPR_TEST_ASSERT(
                        record.m_temperature_k == original.m_temperature_k and record.m_phase == original.m_phase);
                    PPR_TEST_ASSERT(
                        std::bit_cast<u32>(static_cast<float>(record.m_x_m / h + 3.0)) ==
                        std::bit_cast<u32>(particle.m_position_x));
                    PPR_TEST_ASSERT(
                        std::bit_cast<u32>(static_cast<float>(record.m_y_m / h + 3.0)) ==
                        std::bit_cast<u32>(particle.m_position_y));
                    PPR_TEST_ASSERT(
                        std::bit_cast<u32>(static_cast<float>(record.m_volume_m3 / volume_unit)) ==
                        std::bit_cast<u32>(particle.m_volume));
                }

                PPR_TEST_ASSERT(not validateMatterState(
                    reference, driver.preparedWorld()->generated().m_plan.recipe().m_materials, h,
                    reference.m_thickness_metres, kMatterGravityY));
                _.log(
                    std::format(
                        "DUG-FROZEN-REFERENCE source=frozen_rows_seed_reference endpoint={} raw_hash={} bytes={} rows={} source_file={} abi={} renderer_only=true physical_steps_after_dig=0",
                        endpoint, hash, bytes.size(), reference.m_particles.size(), source.string(),
                        historical ? "GpuParticle88_same_host" : "GpuParticle96_same_host"));
                observeActualDugRendering(
                    _, reference, driver, checkpoint, *fixture.m_catalog, *render_presentation, endpoint, dig, true,
                    false, true);
                observeActualDugRendering(
                    _, reference, driver, checkpoint, *fixture.m_catalog, *render_presentation, endpoint, dig, true,
                    true, true);
            }

            PPR_TEST_ASSERT(driver.tickCount() == checkpoint.m_tick and driver.digTotal() == particle_count);
            return;
        }

        std::fprintf(
            stderr,
            "[dense-dug-sand-input] dig=(%u,%u,%u,%u) confined=%u rows=%u endpoints=%u "
            "source_substeps_per_tick=%u density=2000 h=%.17g thickness=%.17g; "
            "bounded dig reproducer, not full-world parity\n",
            static_cast<unsigned>(dig.m_min.m_x), static_cast<unsigned>(dig.m_min.m_y),
            static_cast<unsigned>(dig.m_width), static_cast<unsigned>(dig.m_height), static_cast<unsigned>(confined),
            static_cast<unsigned>(particle_count), static_cast<unsigned>(end_tick),
            static_cast<unsigned>(matter::kGameSubsteps), emitted.m_cell_metres, emitted.m_thickness_metres);
        std::fflush(stderr);

        for (u32 tick = 1u; tick <= end_tick; ++tick) {
            const bool capture_tick = capture_checkpoints.empty()
                                          ? tick == 1u or tick == 120u
                                          : std::ranges::find(capture_checkpoints, tick) != capture_checkpoints.end();
            if (not long_diagnostic or capture_tick) {
                std::fprintf(stderr, "[dense-dug-sand-begin] endpoint=%u\n", static_cast<unsigned>(tick));
                std::fflush(stderr);
            }

            owner.step();
            owner.drain();
            owner.update(TimeSpan{});
            if (long_diagnostic and not capture_tick and tick != end_tick) {
                continue;
            }

            owner.captureCurrent();

            const auto &state = *driver.matterState();
            PPR_TEST_ASSERT(state.m_particles.size() == particle_count and state.m_records.size() == particle_count);
            PPR_TEST_ASSERT(driver.tickCount() == checkpoint.m_tick + tick and driver.captureReady());

            float min_x = std::numeric_limits<float>::max(), min_y = min_x;
            float max_x = std::numeric_limits<float>::lowest(), max_y = max_x;
            float max_displacement{}, max_deformation{}, max_gradient{};

            for (const auto &particle: state.m_particles) {
                min_x = std::min(min_x, particle.m_position_x);
                min_y = std::min(min_y, particle.m_position_y);
                max_x = std::max(max_x, particle.m_position_x);
                max_y = std::max(max_y, particle.m_position_y);

                max_displacement = std::max(
                    {max_displacement, std::abs(particle.m_displacement_x), std::abs(particle.m_displacement_y)});

                for (const float field: std::bit_cast<std::array<float, 4u>>(particle.m_deformation_displacement))
                    max_deformation = std::max(max_deformation, std::abs(field));

                for (const float field: std::bit_cast<std::array<float, 4u>>(particle.m_deformation_gradient))
                    max_gradient = std::max(max_gradient, std::abs(field));
            }

            std::fprintf(
                stderr,
                "[dense-dug-sand-collected] endpoint=%u tick=%llu publication=%llu rows=%zu "
                "solver_x=[%.9g,%.9g] solver_y=[%.9g,%.9g] max_abs_d=%.9g max_abs_D=%.9g max_abs_F=%.9g\n",
                static_cast<unsigned>(tick), static_cast<unsigned long long>(driver.tickCount()),
                static_cast<unsigned long long>(state.m_identity.m_publication), state.m_particles.size(),
                static_cast<double>(min_x), static_cast<double>(max_x), static_cast<double>(min_y),
                static_cast<double>(max_y), static_cast<double>(max_displacement), static_cast<double>(max_deformation),
                static_cast<double>(max_gradient));
            std::fflush(stderr);

            if (long_diagnostic) {
                const auto count = state.m_particles.size();
                Array<double> nearest(count, std::numeric_limits<double>::infinity());
                u64 pairs_quarter = 0u, pairs_half = 0u;
                // Source positions count fine cells, so these distances are d/h.
                for (std::size_t i = 0u; i < count; ++i) {
                    const auto &first = state.m_particles[i];
                    for (std::size_t j = i + 1u; j < count; ++j) {
                        const auto &second = state.m_particles[j];
                        const double distance_h = std::hypot(
                            static_cast<double>(first.m_position_x) - static_cast<double>(second.m_position_x),
                            static_cast<double>(first.m_position_y) - static_cast<double>(second.m_position_y));
                        nearest[i] = std::min(nearest[i], distance_h);
                        nearest[j] = std::min(nearest[j], distance_h);
                        pairs_quarter += distance_h < 0.25 ? 1u : 0u;
                        pairs_half += distance_h < 0.5 ? 1u : 0u;
                    }
                }

                std::ranges::sort(nearest);
                const auto percentile = [&](const double fraction) {
                    const auto rank = static_cast<std::size_t>(std::ceil(fraction * static_cast<double>(count)));
                    return nearest[rank - 1u];
                };
                double sum_speed_squared = 0.0, max_speed = 0.0, mass_kg = 0.0, solver_mass_sum = 0.0;
                double sum_det = 0.0, min_det = std::numeric_limits<double>::infinity(), max_det = -min_det;
                double sum_volume = 0.0, min_volume = std::numeric_limits<double>::infinity(), max_volume = 0.0;
                const double volume_unit = state.m_cell_metres * state.m_cell_metres * state.m_thickness_metres;
                for (const auto &record: state.m_records) {
                    mass_kg += record.m_mass_kg;
                }

                for (const auto &particle: state.m_particles) {
                    const double speed = std::hypot(
                                             static_cast<double>(particle.m_displacement_x),
                                             static_cast<double>(particle.m_displacement_y)) *
                                         state.m_cell_metres /
                                         static_cast<double>(state.m_profile.m_delta_time);
                    sum_speed_squared += speed * speed;
                    max_speed = std::max(max_speed, speed);
                    solver_mass_sum += static_cast<double>(particle.m_mass);
                    const auto &f = particle.m_deformation_gradient;
                    const double determinant = static_cast<double>(f.m_c0x) * static_cast<double>(f.m_c1y) -
                                               static_cast<double>(f.m_c1x) * static_cast<double>(f.m_c0y);
                    sum_det += determinant;
                    min_det = std::min(min_det, determinant);
                    max_det = std::max(max_det, determinant);
                    const double volume = static_cast<double>(particle.m_volume) * volume_unit;
                    sum_volume += volume;
                    min_volume = std::min(min_volume, volume);
                    max_volume = std::max(max_volume, volume);
                }

                // Diagnostic reconstruction of reference nodal occupancy, using
                // the source quadratic stencil (node centres are index+.5).
                // This is cold reference volume, never elastic det(F) density.
                std::map<std::pair<int, int>, double> node_volume;
                Array<double> plastic_logs;
                plastic_logs.reserve(count);
                double translational_ke = 0.0, apic_ke = 0.0;
                double momentum_x = 0.0, momentum_y = 0.0, com_x = 0.0, com_y = 0.0;
                u32 zero_plastic_logs = 0u, negative_trace_count = 0u;
                double trace_min = std::numeric_limits<double>::infinity(), trace_max = -trace_min, trace_sum = 0.0;
                const double dt = static_cast<double>(state.m_profile.m_delta_time);
                const double h = state.m_cell_metres;
                for (std::size_t row = 0u; row < count; ++row) {
                    const auto &particle = state.m_particles[row];
                    const auto &record = state.m_records[row];
                    const float down_x = std::floor(particle.m_position_x);
                    const float down_y = std::floor(particle.m_position_y);
                    const float offset_x = (particle.m_position_x - down_x) - 0.5f;
                    const float offset_y = (particle.m_position_y - down_y) - 0.5f;
                    const std::array<float, 3u> wx{
                        0.5f * (0.5f - offset_x) * (0.5f - offset_x), 0.75f - offset_x * offset_x,
                        0.5f * (0.5f + offset_x) * (0.5f + offset_x)};
                    const std::array<float, 3u> wy{
                        0.5f * (0.5f - offset_y) * (0.5f - offset_y), 0.75f - offset_y * offset_y,
                        0.5f * (0.5f + offset_y) * (0.5f + offset_y)};
                    for (u32 y = 0u; y < 3u; ++y) {
                        for (u32 x = 0u; x < 3u; ++x) {
                            node_volume[{int(down_x) - 1 + int(x), int(down_y) - 1 + int(y)}] +=
                                static_cast<double>(particle.m_volume) * static_cast<double>(wx[x] * wy[y]);
                        }
                    }

                    const double vx = static_cast<double>(particle.m_displacement_x) * h / dt;
                    const double vy = static_cast<double>(particle.m_displacement_y) * h / dt;
                    const double kinetic = 0.5 * record.m_mass_kg * (vx * vx + vy * vy);
                    double affine_squared = 0.0;
                    for (const float component:
                        std::bit_cast<std::array<float, 4u>>(particle.m_deformation_displacement)) {
                        const double value = static_cast<double>(component);
                        affine_squared += value * value;
                    }

                    const double trace = static_cast<double>(particle.m_deformation_displacement.m_c0x) +
                                         static_cast<double>(particle.m_deformation_displacement.m_c1y);
                    trace_min = std::min(trace_min, trace);
                    trace_max = std::max(trace_max, trace);
                    trace_sum += trace;
                    negative_trace_count += trace < 0.0 ? 1u : 0u;
                    translational_ke += kinetic;
                    apic_ke += kinetic + 0.5 * record.m_mass_kg * h * h / (dt * dt) * 0.25 * affine_squared;
                    momentum_x += record.m_mass_kg * vx;
                    momentum_y += record.m_mass_kg * vy;
                    com_x += record.m_mass_kg * record.m_x_m;
                    com_y += record.m_mass_kg * record.m_y_m;
                    plastic_logs.push_back(static_cast<double>(particle.m_log_jp));
                    zero_plastic_logs += particle.m_log_jp == 0.0f ? 1u : 0u;
                }

                Array<double> occupancy, excess;
                double excess_sum = 0.0, excess_squared_sum = 0.0;
                occupancy.reserve(node_volume.size());
                excess.reserve(node_volume.size());
                for (const auto &[node, value]: node_volume) {
                    static_cast<void>(node);
                    occupancy.push_back(value);
                    const double positive_excess = std::max(value - 1.0, 0.0);
                    excess.push_back(positive_excess);
                    excess_sum += positive_excess;
                    excess_squared_sum += positive_excess * positive_excess;
                }

                std::ranges::sort(occupancy);
                std::ranges::sort(excess);
                std::ranges::sort(plastic_logs);
                const auto p99_index = static_cast<std::size_t>(std::ceil(0.99 * double(occupancy.size()))) - 1u;
                const auto median_index = (plastic_logs.size() - 1u) / 2u;
                _.log(
                    std::format(
                        "ACTUAL-DUG-COMPRESSION endpoint={} elapsed_since_dig_s={} dt_substep_s={} rows={} occupied_stencil_nodes={} nodal_reference_V_max={} nodal_reference_V_p99={} positive_excess_max={} positive_excess_p99={} positive_excess_sum={} positive_excess_squared_sum={} translational_KE_J={} APIC_KE_J={} momentum_kg_m_s={},{} COM_m={},{} logJp_min={} logJp_median={} logJp_max={} logJp_exact_zero={} retainedD_trace_min={} retainedD_trace_mean={} retainedD_trace_max={} retainedD_trace_negative_fraction={} nodal_unit=source_cell_area_1 percentile=nearest_rank_over_all_stencil_nodes detF_interpretation=elastic_only CPU_reference_weights=true",
                        tick, double(tick) / 60.0, dt, count, occupancy.size(), occupancy.back(), occupancy[p99_index],
                        excess.back(), excess[p99_index], excess_sum, excess_squared_sum, translational_ke, apic_ke,
                        momentum_x, momentum_y, com_x / mass_kg, com_y / mass_kg, plastic_logs.front(),
                        plastic_logs[median_index], plastic_logs.back(), zero_plastic_logs, trace_min,
                        trace_sum / double(count), trace_max, double(negative_trace_count) / double(count)));

                _.log(
                    std::format(
                        "ACTUAL-DUG-LONG-STATS endpoint={} elapsed_since_dig_s={} substeps_per_tick=8 rows={} physical_mass_kg={} solver_mass_sum={} nn_min_h={} nn_p10_h={} nn_p50_h={} nn_p90_h={} nn_p99_h={} nn_max_h={} pairs_lt_0_25h={} pairs_lt_0_5h={} detF_min={} detF_mean={} detF_max={} reference_volume_m3_min={} reference_volume_m3_mean={} reference_volume_m3_max={} bbox_source_x=[{},{}] bbox_source_y=[{},{}] speed_max_m_s={} speed_rms_m_s={} percentile=nearest_rank quad_coverage_oracle=not_run detF_interpretation=elastic_only",
                        tick, static_cast<double>(tick) / 60.0, count, mass_kg, solver_mass_sum, nearest.front(),
                        percentile(0.1), percentile(0.5), percentile(0.9), percentile(0.99), nearest.back(),
                        pairs_quarter, pairs_half, min_det, sum_det / static_cast<double>(count), max_det, min_volume,
                        sum_volume / static_cast<double>(count), max_volume, min_x, max_x, min_y, max_y, max_speed,
                        std::sqrt(sum_speed_squared / static_cast<double>(count))));
            }

            const auto validity = validateMatterState(
                state, driver.preparedWorld()->generated().m_plan.recipe().m_materials, kFineCellMetres,
                checkpoint.m_descriptor.m_metric.m_reference_thickness_m, kMatterGravityY);
            if (validity)
                owner.reportFailure(validity, "dense-dug-sand-published-state");

            PPR_TEST_ASSERT(not validity);
            PPR_TEST_ASSERT(state.m_identity.m_publication == emitted.m_identity.m_publication + tick);
            PPR_TEST_ASSERT(state.m_identity.m_terrain_revision == emitted.m_identity.m_terrain_revision);
            if (compression_diagnostic) {
                const char *const qa = std::getenv("PPR_GRID_QA_DIR");
                if (qa != nullptr and *qa != '\0') {
                    std::filesystem::create_directories(qa);
                    const auto bytes = std::as_bytes(
                        std::span<const matter::GpuParticle>{state.m_particles.data(), state.m_particles.size()});
                    u64 hash = 14695981039346656037ull;
                    for (const auto byte: bytes) {
                        hash = (hash ^ std::to_integer<u8>(byte)) * 1099511628211ull;
                    }

                    std::ofstream output{
                        std::filesystem::path{qa} / std::format("actual-dug-tick-{}-{}.gpu-rows.bin", tick, hash),
                        std::ios::binary};
                    output.write(
                        reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
                    output.close();
                    PPR_TEST_ASSERT(not output.fail());
                    _.log(
                        std::format(
                            "ACTUAL-DUG-COMPRESSION-RAW endpoint={} hash={} bytes={}", tick, hash, bytes.size()));
                }
            }

            if (observe_rendering and capture_tick and (not compression_diagnostic or tick >= 120u)) {
                observeActualDugRendering(
                    _, state, driver, checkpoint, *fixture.m_catalog, *render_presentation, tick, dig, long_diagnostic);
                if (long_diagnostic and
                    (tick == 120u or tick == 600u or tick == 1800u or (compression_diagnostic and tick == 240u))) {
                    observeActualDugRendering(
                        _, state, driver, checkpoint, *fixture.m_catalog, *render_presentation, tick, dig, true, true);
                }
            }
        }

        PPR_TEST_ASSERT(driver.digTotal() == particle_count and driver.matterState()->m_next_id == emitted.m_next_id);
    }

    // ------------------------------------------------------------------
    // authored frontier pressure stability
    // ------------------------------------------------------------------

    void exerciseFrontierPressureStability(const bool onset_only) {
        struct Clock final : ITimerClock {
            TimePoint now() const noexcept override {
                return time::now();
            }
        } clock;

        ParallelScheduler workers{
            "Frontier pressure regression preparation", std::max(1u, std::min(8u, std::thread::hardware_concurrency())),
            4u * static_cast<std::size_t>(hal::page_granularity)};
        const sim::GenerationExecution execution{.m_scheduler = &workers};
        config::Diagnostics diagnostics;
        auto prepared = prepareWorld(
            std::filesystem::current_path() / "worldgen/default", "frontier", 0x2aull, clock, diagnostics, execution);
        PPR_TEST_ASSERT(prepared.has_value());

        GpuOwner owner;
        owner.initialize();
        owner.admitPrepared(std::move(*prepared), execution);
        auto &driver = *owner.m_driver;
        driver.setPaused(true);
        PPR_TEST_ASSERT(driver.matterState() != nullptr);
        const auto initial = *driver.matterState();
        // The imported seed-42 layout seeds 21,708 solver particles and no passive gas.
        PPR_TEST_ASSERT(initial.m_particles.size() == 21708u);
        PPR_TEST_ASSERT(initial.m_gas.empty());
        PPR_TEST_ASSERT(std::ranges::any_of(initial.m_records, [](const auto &record) {
            return record.m_phase == sim::EGenerationMatter::liquid;
        }));
        const double thickness = initial.m_thickness_metres;
        PPR_TEST_ASSERT(initial.m_profile.m_liquid_relaxation == 1.0f);

        u32 endpoint{}, removed_cells{};
        bool dig_requested{}, passed{};
        PPR_DEFER {
            if (not passed) {
                std::fprintf(
                    stderr, "[frontier-late-dig-failed] endpoint=%u phase=%s\n", static_cast<unsigned>(endpoint),
                    dig_requested ? "after-dig-request" : "before-dig");
                std::fflush(stderr);
                owner.reportFailure(std::make_error_code(std::errc::state_not_recoverable), "frontier-late-dig");
            }
        };

        const auto observe = [&] {
            owner.captureCurrent();
            const auto &state = *driver.matterState();
            PPR_TEST_ASSERT(state.m_particles.size() == initial.m_particles.size() + removed_cells);
            PPR_TEST_ASSERT(state.m_particles.size() == state.m_records.size());
            PPR_TEST_ASSERT(state.m_next_id == initial.m_next_id + removed_cells);
            PPR_TEST_ASSERT(state.m_gas == initial.m_gas);
            PPR_TEST_ASSERT(
                state.m_identity.m_publication ==
                initial.m_identity.m_publication + driver.tickCount() + static_cast<u64>(dig_requested));
            PPR_TEST_ASSERT(
                state.m_identity.m_terrain_revision ==
                initial.m_identity.m_terrain_revision + static_cast<u64>(dig_requested));

            for (std::size_t row = 0u; row < initial.m_particles.size(); ++row) {
                const auto &particle = state.m_particles[row];
                const auto &source = initial.m_particles[row];
                PPR_TEST_ASSERT(particle.m_mass == source.m_mass and particle.m_volume == source.m_volume);
                PPR_TEST_ASSERT(particle.m_material == source.m_material);
                PPR_TEST_ASSERT(state.m_records[row].m_id == initial.m_records[row].m_id);
            }

            float max_d{}, max_D{}, max_F{};
            std::size_t worst_row{};

            for (std::size_t row = 0u; row < state.m_particles.size(); ++row) {
                const auto &particle = state.m_particles[row];
                const float displacement = std::max(
                    std::abs(particle.m_displacement_x), std::abs(particle.m_displacement_y));
                if (displacement > max_d) {
                    max_d = displacement;
                    worst_row = row;
                }

                for (const float field: std::bit_cast<std::array<float, 4u>>(particle.m_deformation_displacement)) {
                    max_D = std::max(max_D, std::abs(field));
                }

                for (const float field: std::bit_cast<std::array<float, 4u>>(particle.m_deformation_gradient))
                    max_F = std::max(max_F, std::abs(field));
            }

            std::fprintf(
                stderr,
                "[frontier-late-dig-collected] endpoint=%u tick=%llu phase=%s rows=%zu max_abs_d=%.9g max_abs_D=%.9g max_abs_F=%.9g worst_d_row=%zu",
                static_cast<unsigned>(endpoint), static_cast<unsigned long long>(driver.tickCount()),
                dig_requested ? "after-dig-request" : "before-dig", state.m_particles.size(),
                static_cast<double>(max_d), static_cast<double>(max_D), static_cast<double>(max_F), worst_row);
            if (not state.m_particles.empty()) {
                const auto &particle = state.m_particles[worst_row];
                std::fprintf(
                    stderr, " material=%u solver_position=(%.9g,%.9g)",
                    static_cast<unsigned>(state.m_records[worst_row].m_material),
                    static_cast<double>(particle.m_position_x), static_cast<double>(particle.m_position_y));
            }

            std::fprintf(stderr, "\n");
            std::fflush(stderr);

            const auto validity = validateMatterState(
                state, driver.preparedWorld()->generated().m_plan.recipe().m_materials, kFineCellMetres, thickness,
                kMatterGravityY);
            if (validity)
                owner.reportFailure(validity, "frontier-late-dig-published-state");

            PPR_TEST_ASSERT(not validity);
            // Healthy default-world motion is about 0.003 cells/substep. These
            // scene-specific bounds leave room for impacts while detecting the
            // former pressure runaway (displacement > 5 and affine D > 16).
            PPR_TEST_ASSERT(max_d < 0.1f and max_D < 0.1f);
        };

        observe();
        const u32 last_endpoint = onset_only ? 320u : 3700u;
        for (endpoint = 1u; endpoint <= last_endpoint; ++endpoint) {
            if (not onset_only and endpoint == 3601u) {
                // Choose a nearby 5x7 selection with the same 23 emitted cells
                // as the reported failure, using only the authored terrain.
                std::optional<DigRect> selected;
                for (u32 y = 458u; y <= 498u and not selected; ++y) {
                    for (u32 x = 3256u; x <= 3296u and not selected; ++x) {
                        u32 diggable{};
                        bool valid = true;
                        for (u32 row = 0u; row < 7u; ++row) {
                            for (u32 col = 0u; col < 5u; ++col) {
                                const auto cell = driver.grid().getCell({x + col, y + row});
                                PPR_TEST_ASSERT(cell.has_value());
                                if (cell->m_element == 0u)
                                    continue;

                                const auto *const material = driver.contentCatalog()->findMaterial(cell->m_element);
                                PPR_TEST_ASSERT(material != nullptr);
                                if (material->m_representation != EMaterialRepresentation::terrain or
                                    material->m_phase != EMaterialPhase::solid) {
                                    valid = false;
                                    continue;
                                }

                                diggable += material->m_diggable.value_or(false) ? 1u : 0u;
                            }
                        }

                        if (valid and diggable == 23u)
                            selected = DigRect{{x, y}, 5u, 7u};
                    }
                }

                PPR_TEST_ASSERT(selected.has_value());
                const DigRect dig = *selected;
                const auto before = driver.digTotal();
                dig_requested = true;
                PPR_TEST_ASSERT(not driver.requestDig(dig.m_min, dig.m_width, dig.m_height));

                owner.update(TimeSpan{});
                PPR_TEST_ASSERT(not driver.editPending());
                removed_cells = static_cast<u32>(driver.digTotal() - before);
                PPR_TEST_ASSERT(removed_cells == 23u);
                std::fprintf(
                    stderr, "[frontier-late-dig-edit] tick=%llu dig=(%u,%u,5,7) removed=%u total=%llu\n",
                    static_cast<unsigned long long>(driver.tickCount()), static_cast<unsigned>(dig.m_min.m_x),
                    static_cast<unsigned>(dig.m_min.m_y), static_cast<unsigned>(removed_cells),
                    static_cast<unsigned long long>(driver.digTotal()));
                std::fflush(stderr);
                observe();
            }

            owner.step();
            owner.drain();
            owner.update(TimeSpan{});
            PPR_TEST_ASSERT(driver.tickCount() == endpoint);

            if (endpoint % 60u == 0u or
                endpoint == 320u or
                (dig_requested and endpoint % 10u == 0u) or
                endpoint == last_endpoint)
                observe();
        }

        passed = true;
    }

    PPR_UNIT_TEST (frontier_seed_42_five_by_seven_dig_stays_stable_for_3700_ticks) {
        exerciseFrontierPressureStability(false);
    };

    PPR_UNIT_TEST (frontier_seed_42_liquids_stay_stable_past_prior_explosion) {
        exerciseFrontierPressureStability(true);
    };

    // ------------------------------------------------------------------
    // sustained actual dug-sand integration
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (dense_dug_sand_cavity_preserves_valid_resident_state_for_120_ticks) {
        exerciseDenseDigDiagnostic(_, {{120u, 40u}, 16u, 16u}, true);
    };

    PPR_UNIT_TEST (dense_dug_sand_drop_preserves_valid_resident_state_for_120_ticks) {
        exerciseDenseDigDiagnostic(_, {{3274u, 482u}, 16u, 16u}, false);
    };

    PPR_UNIT_TEST (actual_dug_solids_render_falling_and_late_pile_without_close_contact_holes) {
        exerciseDenseDigDiagnostic(_, {{120u, 40u}, 16u, 16u}, false, true);
    };

    PPR_UNIT_TEST (actual_dug_solids_long_settle_diagnostic) {
        const char *const setting = std::getenv("PPR_LONG_SETTLE_DIAGNOSTIC");
        const std::string_view enabled = setting != nullptr ? setting : "0";
        PPR_TEST_ASSERT(enabled == "0" or enabled == "1");
        if (enabled != "1") {
            _.log(
                std::format(
                    "ACTUAL-DUG-LONG skipped: set PPR_LONG_SETTLE_DIAGNOSTIC=1 and PPR_GRID_QA_DIR for explicit diagnostic capture"));
            return;
        }

        const char *const qa = std::getenv("PPR_GRID_QA_DIR");
        PPR_TEST_ASSERT(qa != nullptr and *qa != '\0');
        constexpr std::array<u32, 5u> checkpoints{1u, 120u, 240u, 600u, 1800u};
        exerciseDenseDigDiagnostic(_, {{120u, 40u}, 16u, 16u}, false, true, 1800u, checkpoints, true);
    };

    PPR_UNIT_TEST (actual_dug_solids_short_compression_diagnostic) {
        const char *const setting = std::getenv("PPR_PBMPM_COMPRESSION_DIAGNOSTIC");
        const std::string_view enabled = setting != nullptr ? setting : "0";
        PPR_TEST_ASSERT(enabled == "0" or enabled == "1");
        if (enabled != "1") {
            _.log(std::format("ACTUAL-DUG-COMPRESSION skipped: set PPR_PBMPM_COMPRESSION_DIAGNOSTIC=1"));
            return;
        }

        const char *const qa = std::getenv("PPR_GRID_QA_DIR");
        const bool render = qa != nullptr and *qa != '\0';
        constexpr std::array<u32, 4u> checkpoints{1u, 30u, 120u, 240u};
        exerciseDenseDigDiagnostic(_, {{120u, 40u}, 16u, 16u}, false, render, 240u, checkpoints, true, {}, true);
    };

    PPR_UNIT_TEST (render_frozen_actual_dug_solids_reference) {
        const char *const reference = std::getenv("PPR_FROZEN_DUG_REFERENCE_DIR");
        if (reference == nullptr or *reference == '\0') {
            _.log(
                std::format(
                    "DUG-FROZEN-REFERENCE skipped: set PPR_FROZEN_DUG_REFERENCE_DIR and PPR_GRID_QA_DIR for explicit renderer-only capture"));
            return;
        }

        const char *const qa = std::getenv("PPR_GRID_QA_DIR");
        PPR_TEST_ASSERT(qa != nullptr and *qa != '\0');
        exerciseDenseDigDiagnostic(
            _, {{120u, 40u}, 16u, 16u}, false, true, 1800u, {}, true, std::filesystem::path{reference});
    };

    PPR_UNIT_TEST (dug_sand_sustains_sixty_runtime_ticks_on_shared_terrain) {
        constexpr DigRect dig{{127u, 40u}, 2u, 1u};
        static_assert(dig.m_width <= kMaxDigEdge and dig.m_height <= kMaxDigEdge);
        static_assert(dig.m_width * dig.m_height <= kMaxDigCells);

        Fixture fixture;
        const auto *const basalt = fixture.m_catalog->findMaterial("basalt");
        const auto *const sandstone = fixture.m_catalog->findMaterial("sandstone");
        PPR_TEST_ASSERT(basalt != nullptr and sandstone != nullptr);
        PPR_TEST_ASSERT(basalt->m_reference_density_kg_m3 == 2000.0 and sandstone->m_reference_density_kg_m3 == 2000.0);

        auto checkpoint = editedCheckpoint(*fixture.m_catalog);
        checkpoint.m_matter = {};
        checkpoint.m_particles = {.m_next_id = 12u};
        auto empty = makeMatterState(
            checkpoint.m_particles, kFineCellMetres, checkpoint.m_descriptor.m_metric.m_reference_thickness_m,
            kMatterGravityY, 1u);
        PPR_TEST_ASSERT(empty.has_value());

        empty->m_identity.m_terrain_revision = 1u;
        checkpoint.m_current_matter = std::move(*empty);
        PPR_TEST_ASSERT(checkpoint.m_current_matter.m_records.empty() and checkpoint.m_current_matter.m_gas.empty());

        sim::ChunkGrid terrain_grid;
        PPR_TEST_ASSERT(not sim::apply(terrain_grid, checkpoint.m_snapshot));

        for (u32 y = 32u; y <= 35u; ++y) {
            for (u32 x = 120u; x <= 135u; ++x)
                PPR_TEST_ASSERT(not terrain_grid.setCell({x, y}, {basalt->m_numeric_id, 300.0f}));
        }

        auto terrain_snapshot = sim::captureFull(terrain_grid, checkpoint.m_descriptor.m_seed);
        PPR_TEST_ASSERT(terrain_snapshot.has_value());

        checkpoint.m_snapshot.m_deltas = std::move(terrain_snapshot->m_deltas);
        PPR_TEST_ASSERT(not validateWorldCheckpoint(checkpoint, *fixture.m_catalog));

        // The actual lower-left mask samples and origin2.5 give top36/bottom32
        // in world fine cells (solver39/35), with flat top x120.5..135.5.
        // No nearest-boundary solver or hidden contact count is reconstructed.
        const std::array<u16, 2u> materials{basalt->m_numeric_id, sandstone->m_numeric_id};
        const std::array<double, 2u> temperatures{321.0, 345.0};
        const double h = checkpoint.m_current_matter.m_cell_metres;
        const double volume = h * h * checkpoint.m_current_matter.m_thickness_metres;
        const double mass = 2000.0 * volume;

        std::array<u32, 2u> top_overlap_endpoints{}, top_overlap_runs{}, longest_top_overlap_runs{},
            span_exit_endpoints{};
        u32 observed{};
        bool passed = false;

        GpuOwner owner;
        PPR_DEFER {
            if (not passed)
                owner.reportFailure(
                    std::make_error_code(std::errc::state_not_recoverable), "sand-first-failed-boundary");

            std::fprintf(
                stderr,
                "[dug-sand-summary] observed_game_tick_endpoints=%u expected_executed_source_substeps=%u "
                "fixed_row_top_overlap_endpoints=[%u,%u] longest_runs=[%u,%u] span_exit_endpoints=[%u,%u]; "
                "late_particle_contact=%s internal_grid_guardian=UNAVAILABLE SVD_plastic_safeguard_counts=UNAVAILABLE "
                "first_internal_substep_divergence=UNAVAILABLE; no sand/body-impact or settled-quality claim\n",
                static_cast<unsigned>(observed), static_cast<unsigned>(observed * matter::kGameSubsteps),
                static_cast<unsigned>(top_overlap_endpoints[0u]), static_cast<unsigned>(top_overlap_endpoints[1u]),
                static_cast<unsigned>(longest_top_overlap_runs[0u]),
                static_cast<unsigned>(longest_top_overlap_runs[1u]), static_cast<unsigned>(span_exit_endpoints[0u]),
                static_cast<unsigned>(span_exit_endpoints[1u]),
                top_overlap_endpoints[0u] + top_overlap_endpoints[1u] == 0u ? "UNPROVEN"
                                                                            : "geometric_endpoint_overlap_only");
            std::fflush(stderr);
        };

        owner.initialize();

        owner.restore(fixture.m_catalog, checkpoint, 60u);

        auto &driver = *owner.m_driver;
        driver.setPaused(true);
        PPR_TEST_ASSERT(driver.matterState()->m_particles.empty() and driver.particleCount() == 0u);

        const auto original_identity = driver.matterState()->m_identity;

        PPR_TEST_ASSERT(not driver.requestDig(dig.m_min, dig.m_width, dig.m_height));

        owner.update(TimeSpan{});
        PPR_TEST_ASSERT(not driver.editPending() and driver.captureReady());
        PPR_TEST_ASSERT(driver.tickCount() == checkpoint.m_tick and driver.digTotal() == 2u);
        PPR_TEST_ASSERT(
            driver.grid().getCell({127u, 40u})->m_element == 0u and
            driver.grid().getCell({128u, 40u})->m_element == 0u);
        PPR_TEST_ASSERT(driver.matterState()->m_identity.m_publication == original_identity.m_publication + 1u);
        PPR_TEST_ASSERT(
            driver.matterState()->m_identity.m_terrain_revision == original_identity.m_terrain_revision + 1u);

        const auto emitted = *driver.matterState();
        PPR_TEST_ASSERT(
            emitted.m_next_id == 14u and emitted.m_records.size() == 2u and emitted.m_particles.size() == 2u);
        PPR_TEST_ASSERT(emitted.m_gas.empty());

        for (std::size_t row = 0u; row < 2u; ++row) {
            const auto &record = emitted.m_records[row];
            PPR_TEST_ASSERT(record.m_id == 12u + row and record.m_material == materials[row]);
            PPR_TEST_ASSERT(
                record.m_phase == sim::EGenerationMatter::solid and record.m_temperature_k == temperatures[row]);
            PPR_TEST_ASSERT(
                record.m_bulk_density_kg_m3 == 2000.0 and record.m_mass_kg == mass and record.m_volume_m3 == volume);
            PPR_TEST_ASSERT(record.m_x_m == (127.5 + static_cast<double>(row)) * h and record.m_y_m == 40.5 * h);

            matter::GpuParticle seed{};
            seed.m_position_x = 130.5f + static_cast<float>(row);
            seed.m_position_y = 43.5f;
            seed.m_mass = 2.0f;
            seed.m_material = static_cast<float>(matter::ESourceMaterial::sand);
            PPR_TEST_ASSERT(
                std::bit_cast<std::array<u32, 24u>>(emitted.m_particles[row]) ==
                std::bit_cast<std::array<u32, 24u>>(seed));
        }

        std::fprintf(
            stderr,
            "[dug-sand-input] G=4103 K=%u source_substeps_per_game_tick=8 endpoints=60 "
            "dig=(127,40,2,1) IDs=[12,13] temperatures_K=[321,345] density=2000 h=%.17g thickness=%.17g "
            "physical_volume_each=%.17g physical_mass_each=%.17g kernel_mass_each=2 kernel_volume_each=1 "
            "flat_top_world_fine=36 bottom=32 flat_x=[120.5,135.5] actor=distant; no sand/body-impact claim\n",
            emitted.m_iterations, h, emitted.m_thickness_metres, volume, mass);
        std::fflush(stderr);

        Array<matter::GpuParticle> previous = emitted.m_particles;

        for (u32 tick = 1u; tick <= 60u; ++tick) {
            owner.step();
            PPR_TEST_ASSERT(driver.physicsPending());

            owner.drain();

            owner.update(TimeSpan{});

            owner.captureCurrent();

            const auto &state = *driver.matterState();
            std::fprintf(
                stderr, "[dug-sand-collected] endpoint=%u tick=%llu publication=%llu terrain=%llu rows=%zu\n",
                static_cast<unsigned>(tick), static_cast<unsigned long long>(driver.tickCount()),
                static_cast<unsigned long long>(state.m_identity.m_publication),
                static_cast<unsigned long long>(state.m_identity.m_terrain_revision), state.m_particles.size());
            std::fflush(stderr);
            PPR_TEST_ASSERT(state.m_particles.size() == 2u and state.m_records.size() == 2u);

            double kernel_mass{}, nominal_volume{}, physical_mass{}, elastic_volume_proxy{}, mass_y{};
            bool finite = true, metadata = true, guardian = true, bottom = true;

            for (std::size_t row = 0u; row < 2u; ++row) {
                const auto &particle = state.m_particles[row];
                const auto &record = state.m_records[row];
                const auto &original = emitted.m_records[row];

                for (const float field: std::bit_cast<std::array<float, 24u>>(particle))
                    finite = finite and std::isfinite(field);

                metadata = metadata and
                           record.m_id == original.m_id and
                           record.m_material == original.m_material and
                           record.m_phase == original.m_phase and
                           record.m_temperature_k == original.m_temperature_k and
                           record.m_bulk_density_kg_m3 == original.m_bulk_density_kg_m3 and
                           record.m_mass_kg == original.m_mass_kg and
                           record.m_volume_m3 == original.m_volume_m3;

                const auto words = std::bit_cast<std::array<u32, 24u>>(particle);
                const auto original_words = std::bit_cast<std::array<u32, 24u>>(emitted.m_particles[row]);
                for (const u32 word: {13u, 14u, 15u, 18u, 19u, 20u, 21u})
                    metadata = metadata and words[word] == original_words[word];

                const double x = static_cast<double>(particle.m_position_x) - static_cast<double>(kMatterOrigin);
                const double y = static_cast<double>(particle.m_position_y) - static_cast<double>(kMatterOrigin);
                const bool in_span = x >= 120.5 and x <= 135.5;
                const bool overlap = in_span and y < 36.0 and y > 32.0;
                top_overlap_endpoints[row] += static_cast<u32>(overlap);
                top_overlap_runs[row] = overlap ? top_overlap_runs[row] + 1u : 0u;
                longest_top_overlap_runs[row] = std::max(longest_top_overlap_runs[row], top_overlap_runs[row]);
                span_exit_endpoints[row] += static_cast<u32>(not in_span);

                bottom = bottom and (not in_span or y >= 32.0);
                guardian = guardian and
                           particle.m_position_x > 3.0f and
                           particle.m_position_y > 3.0f and
                           particle.m_position_x < static_cast<float>(kMatterGridEdge - 4u) and
                           particle.m_position_y < static_cast<float>(kMatterGridEdge - 4u);

                const auto f = std::bit_cast<std::array<float, 4u>>(particle.m_deformation_gradient);
                const auto d = std::bit_cast<std::array<float, 4u>>(particle.m_deformation_displacement);
                const double det_f = static_cast<double>(f[0u]) * static_cast<double>(f[3u]) -
                                     static_cast<double>(f[2u]) * static_cast<double>(f[1u]);
                const double dx = static_cast<double>(particle.m_position_x) -
                                  static_cast<double>(previous[row].m_position_x);
                const double dy = static_cast<double>(particle.m_position_y) -
                                  static_cast<double>(previous[row].m_position_y);
                const double applied = std::sqrt(dx * dx + dy * dy);
                const double carried = std::sqrt(
                    static_cast<double>(particle.m_displacement_x) * static_cast<double>(particle.m_displacement_x) +
                    static_cast<double>(particle.m_displacement_y) * static_cast<double>(particle.m_displacement_y));

                kernel_mass += static_cast<double>(particle.m_mass);
                nominal_volume += static_cast<double>(particle.m_volume);
                physical_mass += record.m_mass_kg;
                mass_y += record.m_mass_kg * y;
                elastic_volume_proxy += record.m_volume_m3 * det_f;

                std::fprintf(
                    stderr,
                    "[dug-sand-row] endpoint=%u row=%zu id=%llu world_fine=(%.9g,%.9g) applied_delta_cells=%.9g "
                    "carried_d_cells=%.9g F_columns=[%.9g,%.9g,%.9g,%.9g] detF=%.9g "
                    "D_columns=[%.9g,%.9g,%.9g,%.9g] logJp=%.9g unused_liquid_J=%.9g "
                    "in_flat_span=%u flat_top_depth=%.9g geometric_overlap_endpoint=%u words=",
                    static_cast<unsigned>(tick), row, static_cast<unsigned long long>(record.m_id), x, y, applied,
                    carried, static_cast<double>(f[0u]), static_cast<double>(f[1u]), static_cast<double>(f[2u]),
                    static_cast<double>(f[3u]), det_f, static_cast<double>(d[0u]), static_cast<double>(d[1u]),
                    static_cast<double>(d[2u]), static_cast<double>(d[3u]), static_cast<double>(particle.m_log_jp),
                    static_cast<double>(particle.m_liquid_density), static_cast<unsigned>(in_span),
                    in_span ? std::max(36.0 - y, 0.0) : 0.0, static_cast<unsigned>(overlap));
                for (const u32 word: words)
                    std::fprintf(stderr, "%08x ", static_cast<unsigned>(word));

                std::fprintf(stderr, "\n");
            }

            PPR_TEST_ASSERT(checkpoint.m_controlled.has_value());
            const auto *const body = driver.registry().get<sim::BodyState>(*checkpoint.m_controlled);
            PPR_TEST_ASSERT(body != nullptr);

            std::fprintf(stderr, "[dug-sand-body] endpoint=%u fields=", static_cast<unsigned>(tick));
            for (const float field: std::bit_cast<std::array<float, 6u>>(*body)) {
                std::fprintf(stderr, "%.9g ", static_cast<double>(field));
                finite = finite and std::isfinite(field);
            }

            const double com_y = mass_y / physical_mass;
            const auto accounting = owner.m_runtime.accounting();
            std::fprintf(
                stderr,
                "\n[dug-sand-observation] endpoint=%u COM_y_world_fine=%.9g kernel_mass=%.9g nominal_volume=%.9g "
                "physical_mass=%.17g elastic_deformation_only_volume_proxy_m3=%.17g; "
                "proxy_excludes_plastic_volume_and_is_not_occupied_volume sand_J_is_not_volume\n",
                static_cast<unsigned>(tick), com_y, kernel_mass, nominal_volume, physical_mass, elastic_volume_proxy);
            std::fflush(stderr);

            ++observed;

            PPR_TEST_ASSERT(finite and metadata and guardian and bottom);
            PPR_TEST_ASSERT(kernel_mass == 4.0 and nominal_volume == 2.0 and physical_mass == 2.0 * mass);
            PPR_TEST_ASSERT(state.m_gas.empty() and state.m_next_id == 14u and driver.particleCount() == 2u);
            PPR_TEST_ASSERT(driver.tickCount() == checkpoint.m_tick + tick and driver.captureReady());
            PPR_TEST_ASSERT(state.m_identity.m_publication == emitted.m_identity.m_publication + tick);
            PPR_TEST_ASSERT(state.m_identity.m_terrain_revision == emitted.m_identity.m_terrain_revision);
            PPR_TEST_ASSERT(
                std::bit_cast<std::array<u32, 16u>>(state.m_profile) ==
                std::bit_cast<std::array<u32, 16u>>(emitted.m_profile));
            PPR_TEST_ASSERT(accounting.has_value() and accounting->m_substeps == matter::kGameSubsteps);

            if (tick == 1u or tick == 60u)
                PPR_TEST_ASSERT(com_y < 40.5);

            previous = state.m_particles;
        }

        owner.update(TimeSpan{});
        owner.update(TimeSpan{});
        PPR_TEST_ASSERT(observed == 60u and driver.tickCount() == checkpoint.m_tick + 60u and driver.captureReady());
        PPR_TEST_ASSERT(driver.digTotal() == 2u and driver.matterState()->m_next_id == 14u);

        passed = true;
    };

    // ------------------------------------------------------------------
    // publication state, transport and storage layout
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (held_publication_carries_no_buffers_and_keeps_the_rest_of_the_payload) {
        // The three-state contract as capturePresentation_ applies it (plan §3,
        // Task 5): a live view is current, a superseded view is held, no view
        // with attached matter is the one fatal case, and no view without matter
        // is the pre-runtime seed path.
        PPR_TEST_ASSERT(classifyParticlePresentation(true, true, true) == EParticlePresentation::current);
        PPR_TEST_ASSERT(classifyParticlePresentation(true, false, true) == EParticlePresentation::held);
        PPR_TEST_ASSERT(classifyParticlePresentation(true, false, false) == EParticlePresentation::held);
        PPR_TEST_ASSERT(not classifyParticlePresentation(false, false, true).has_value());
        PPR_TEST_ASSERT(classifyParticlePresentation(false, false, false) == EParticlePresentation::seeds);

        // A held packet keeps every other payload intact and carries no particle
        // buffer at all, so no layer below can read a superseded epoch.
        SimFramePacket held{};
        held.m_cell_size_m = 1.0f;
        held.m_world_edge = sim::kWorldEdge;
        held.m_world_generation = 3u;
        held.m_tick = 9u;
        held.m_dig_total = 7u;
        held.m_particle_presentation = EParticlePresentation::held;
        held.m_present_chunks.push_back(sim::ChunkPos{1u, 2u});
        held.m_present_revisions.push_back(11u);
        held.m_resident_chunks.push_back(sim::ChunkPos{1u, 2u});
        SimChunkCells cells{};
        cells.m_pos = sim::ChunkPos{1u, 2u};
        cells.m_cells.assign(sim::kCellsPerChunk, sim::Cell{});
        held.m_chunk_cells.push_back(std::move(cells));

        GridStagedFrame stage{};
        PPR_TEST_ASSERT(not buildGridStagedFrame(held, stage));
        PPR_TEST_ASSERT(stage.m_particle_presentation == EParticlePresentation::held);
        PPR_TEST_ASSERT(not stage.m_gpu_particles and stage.m_particle_batches.empty());
        PPR_TEST_ASSERT(stage.m_ack_seed == 3u and stage.m_ack_chunk_ids.size() == 1u);
        PPR_TEST_ASSERT(stage.m_ack_chunk_ids.front() == sim::chunkIndexOf(sim::ChunkPos{1u, 2u}));
        PPR_TEST_ASSERT(stage.m_ack_revisions.size() == 1u and stage.m_ack_revisions.front() == 11u);
        PPR_TEST_ASSERT(stage.m_tiles.size() == 1u and stage.m_uploads.size() == 1u);

        // A held packet that still carried a view is a producer defect: it fails
        // closed instead of handing the buffer to a draw.
        SimFramePacket inconsistent = held;
        inconsistent.m_gpu_particles = GridParticleGpuView{};
        GridStagedFrame rejected{};
        PPR_TEST_ASSERT(buildGridStagedFrame(inconsistent, rejected) == std::errc::invalid_argument);
        PPR_TEST_ASSERT(rejected.m_particle_presentation == EParticlePresentation::seeds);

        // A current packet without its view is the same class of defect.
        SimFramePacket missing_view = held;
        missing_view.m_particle_presentation = EParticlePresentation::current;
        PPR_TEST_ASSERT(buildGridStagedFrame(missing_view, rejected) == std::errc::invalid_argument);
    };

    PPR_UNIT_TEST (publication_hold_does_not_change_solver_or_presentation_storage) {
        // Publication holds preserve the current B1 layout: semantic96,
        // hot72/cold28, metadata32 and 24 raw words in a checkpoint row.
        static_assert(sizeof(matter::GpuParticle) == 96u);
        static_assert(sizeof(matter::GpuParticle) == 24u * sizeof(u32));
        static_assert(sizeof(matter::ParticleWrite) == 72u);
        // Six FP32 semantic cold fields + one transient u32 property index = 28 bytes.
        static_assert(sizeof(matter::ParticleReadonly) == 28u);
        static_assert(sizeof(GridParticleMetadataRow) == 32u);
        static_assert(
            kGridParticleNumericalStride == sizeof(matter::ParticleWrite) and
            kGridParticleReadonlyStride == sizeof(matter::ParticleReadonly));

        // The presentation row stays the 24-byte packed layout of Task 1.
        static_assert(sizeof(ParticleGpu) == 24u and alignof(ParticleGpu) == 8u);
        static_assert(PPR_OFFSETOF(ParticleGpu, m_position) == 0u);
        static_assert(PPR_OFFSETOF(ParticleGpu, m_radius_m) == 8u);
        static_assert(PPR_OFFSETOF(ParticleGpu, m_material_flags_temperature) == 12u);
        static_assert(PPR_OFFSETOF(ParticleGpu, m_uv_seed) == 16u);
        static_assert(PPR_OFFSETOF(ParticleGpu, m_motion) == 20u);
    };
}

namespace pP::game::tests {
    const UnitTest checkpoint_gpu = UnitTest::Named("checkpoint_gpu") / [](UnitTest::IRun &_) {
        _.recurse({
            detail::checkpoint::service_door_cancel_reused_matter_target_rejects_stale_outer_activation,
            detail::checkpoint::released_terrain_matches_independent_showcase_replay,
            detail::checkpoint::terrain_heat_and_cooling_use_gaussian_delta_without_coverage_or_births,
            detail::checkpoint::terrain_paint_then_erode_removes_only_frozen_exposed_cells_inside_radius,
            detail::checkpoint::terrain_erode_debris_toggle_preserves_removals_without_particle_mutation_when_off,
            detail::checkpoint::paused_particle_tools_preserve_prefix_ids_and_terrain_then_destroy_to_zero,
            detail::checkpoint::terminal_detach_discards_queued_particle_tool,
            detail::checkpoint::terminal_detach_releases_inflight_snapshot,
            detail::checkpoint::particle_tool_initializes_material_families_and_preserves_restored_history,
            detail::checkpoint::shipped_liquids_have_distinct_loaded_gpu_responses,
            detail::checkpoint::terrain_position_rejection_freezes_matter_until_a_committed_mutation,
            detail::checkpoint::attached_dig_preparation_retry_publishes_inventory_once_without_render_ack,
            detail::checkpoint::resident_particle_rates_preserve_ticks_across_releases,
            detail::checkpoint::particle_occupied_wall_order_is_rejected_then_succeeds_after_evolution,
            detail::checkpoint::identically_restored_attached_owners_preserve_columns_and_resume_the_same_tick,
            detail::checkpoint::saved_schedule_controls_restored_ticks_after_append_and_replacement,
            detail::checkpoint::dug_sand_sustains_sixty_runtime_ticks_on_shared_terrain,
            detail::checkpoint::frontier_seed_42_five_by_seven_dig_stays_stable_for_3700_ticks,
            detail::checkpoint::frontier_seed_42_liquids_stay_stable_past_prior_explosion,
            detail::checkpoint::dense_dug_sand_cavity_preserves_valid_resident_state_for_120_ticks,
            detail::checkpoint::dense_dug_sand_drop_preserves_valid_resident_state_for_120_ticks,
            detail::checkpoint::actual_dug_solids_render_falling_and_late_pile_without_close_contact_holes,
            detail::checkpoint::actual_dug_solids_long_settle_diagnostic,
            detail::checkpoint::actual_dug_solids_short_compression_diagnostic,
            detail::checkpoint::render_frozen_actual_dug_solids_reference,
            detail::checkpoint::held_publication_carries_no_buffers_and_keeps_the_rest_of_the_payload,
            detail::checkpoint::publication_hold_does_not_change_solver_or_presentation_storage,
        });
    };

    const UnitTest &gameCheckpointGpuTests() noexcept {
        return checkpoint_gpu;
    }
}
