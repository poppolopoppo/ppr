module;
#include "pP/Macros.h"
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

module game.colony.checkpoint;
import engine.asset;
import game.colony.agents;
import game.colony.buildings;
import game.colony.pathfinding;
import std;

#include "Checkpoint.Sha256.h"
#include "Checkpoint.Storage.h"

namespace pP::colony {
    PPR_DEFINE_LOG_CATEGORY(WorldCheckpointLog, info, none)

    // ------------------------------------------------------------------
    // helpers
    // ------------------------------------------------------------------

    namespace {
        std::error_code canceled(const IContext *const context) noexcept {
            return context ? context->error() : std::error_code{};
        }
        Array<CheckpointMaterial> materialManifest(const ContentCatalog &catalog) {
            Array<CheckpointMaterial> result{{0u, "vacuum"}};

            for (const auto &material: catalog.materials()) {
                result.push_back({material.m_numeric_id, material.m_key});
            }

            std::ranges::sort(result, {}, &CheckpointMaterial::m_id);
            return result;
        }
    }

    // ------------------------------------------------------------------
    // capture
    // ------------------------------------------------------------------

    Expected<WorldCheckpoint> captureWorldCheckpoint(
        const ColonyDriver &driver, const sim::GeneratedWorld &generated, const IContext *const context) {
        const auto *const prepared = driver.preparedWorld();
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            WorldCheckpointLog, prepared and driver.captureReady()
                                    ? std::error_code{}
                                    : std::make_error_code(std::errc::operation_not_permitted));
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldCheckpointLog, canceled(context));

        WorldCheckpoint checkpoint;
        checkpoint.m_descriptor = prepared->descriptor();
        checkpoint.m_materials = materialManifest(*driver.contentCatalog());
        checkpoint.m_sites.assign(generated.m_layout.sites().begin(), generated.m_layout.sites().end());
        checkpoint.m_geometry = generated.m_geometry;
        checkpoint.m_matter = generated.m_matter;
        auto particles = driver.captureParticles();
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldCheckpointLog, particles);
        checkpoint.m_particles = std::move(*particles);

        auto matter = driver.captureMatterState();
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldCheckpointLog, matter);
        checkpoint.m_current_matter = std::move(*matter);

        checkpoint.m_start = generated.m_start;
        checkpoint.m_report = generated.m_report;
        checkpoint.m_service = driver.captureServiceCheckpoint();
        checkpoint.m_controlled = driver.controlledEntity();
        checkpoint.m_initial_matter_valid = driver.initialMatterBaselineValid();
        checkpoint.m_tick = driver.tickCount();
        checkpoint.m_tick_hz = driver.tickHz();

        auto snapshot = driver.captureFullWithBodies(context);
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldCheckpointLog, snapshot);
        checkpoint.m_snapshot = std::move(*snapshot);

        // Keep the registered layouts and IDs; normal ticks regenerate these rows.
        for (const auto id:
            {driver.registry().componentId<Plan>(), driver.registry().componentId<PathReq>(),
                driver.registry().componentId<PathComp>()}) {
            PPR_ASSERT(id.has_value());
            auto &column = checkpoint.m_snapshot.m_ecs.m_columns[*id];
            column.m_owners.clear();
            column.m_bytes.clear();
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldCheckpointLog, canceled(context));
        return checkpoint;
    }

    // ------------------------------------------------------------------
    // restore
    // ------------------------------------------------------------------

    Expected<std::unique_ptr<ColonyDriver>> restoreWorldCheckpoint(
        ContentCatalog catalog, WorldCheckpoint checkpoint, const u64 world_generation,
        const sim::GenerationExecution &execution) {
        auto restored = restoreWorldCheckpoint(
            std::make_shared<const ContentCatalog>(std::move(catalog)), std::move(checkpoint), world_generation,
            execution);
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldCheckpointLog, restored);
        return restored;
    }

    Expected<std::unique_ptr<ColonyDriver>> restoreWorldCheckpoint(
        std::shared_ptr<const ContentCatalog> catalog, WorldCheckpoint checkpoint, const u64 world_generation,
        const sim::GenerationExecution &execution, std::shared_ptr<const ContentPresentation> presentation) {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            WorldCheckpointLog,
            catalog and world_generation != 0u ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            WorldCheckpointLog, validateWorldCheckpoint(checkpoint, *catalog, execution.m_context));

        auto plan = compileWorldPlan(*catalog, checkpoint.m_descriptor.m_profile, checkpoint.m_descriptor.m_seed);
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldCheckpointLog, plan);

        auto layout = sim::restoreBiomeLayout(*plan, checkpoint.m_sites);
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldCheckpointLog, layout);

        sim::ChunkGrid grid{checkpoint.m_descriptor.m_world_edge};
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldCheckpointLog, sim::apply(grid, checkpoint.m_snapshot));

        sim::GeneratedWorld world{
            std::move(*plan), std::move(*layout), std::move(checkpoint.m_geometry), std::move(grid),
            std::move(checkpoint.m_matter), std::move(checkpoint.m_start), std::move(checkpoint.m_report)};

        auto prepared = restorePreparedWorld(std::move(catalog), checkpoint.m_descriptor, std::move(world));
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldCheckpointLog, prepared);

        if (presentation) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                WorldCheckpointLog,
                prepared->attachPresentation(std::move(presentation), asset::RequestGeneration{world_generation}));
        }

        auto driver = std::make_unique<ColonyDriver>();
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            WorldCheckpointLog,
            driver->initRestored(
                {.m_seed = checkpoint.m_descriptor.m_seed,
                    .m_tick_hz = checkpoint.m_tick_hz,
                    .m_agent_count = 1u,
                    .m_world_generation = world_generation,
                    .m_world_edge = checkpoint.m_descriptor.m_world_edge},
                std::move(*prepared), checkpoint.m_snapshot, checkpoint.m_particles,
                std::move(checkpoint.m_current_matter), checkpoint.m_tick, checkpoint.m_initial_matter_valid,
                checkpoint.m_controlled, &execution, checkpoint.m_service));
        return driver;
    }

    std::error_code admitRenderedWorldCheckpoint(const WorldCheckpoint &checkpoint) noexcept {
        return validateRenderedWorldEdge(checkpoint.m_descriptor.m_world_edge);
    }

    Expected<std::unique_ptr<ColonyDriver>> restoreRenderedWorldCheckpoint(
        std::shared_ptr<const ContentCatalog> catalog, WorldCheckpoint checkpoint, const u64 world_generation,
        const sim::GenerationExecution &execution, std::shared_ptr<const ContentPresentation> presentation) {
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldCheckpointLog, admitRenderedWorldCheckpoint(checkpoint));
        return restoreWorldCheckpoint(
            std::move(catalog), std::move(checkpoint), world_generation, execution, std::move(presentation));
    }

    // ------------------------------------------------------------------
    // durable two-generation checkpoint slot
    // ------------------------------------------------------------------

    WorldCheckpointSlot::WorldCheckpointSlot(std::filesystem::path logical_path) : m_path(std::move(logical_path)) {
    }

    Expected<WorldCheckpointSlot::Candidate> WorldCheckpointSlot::readCandidate(
        const std::filesystem::path &path, const u32 index, const ContentCatalog &catalog, const SharedContext &context,
        Array<u8> *const payload_out) {
        CheckpointFile file;
        const auto opened = file.open(path, ECheckpointOpen::read);
        if (opened == std::errc::no_such_file_or_directory) {
            return std::unexpected{opened}; // A slot need not have both generations yet.
        }
        PPR_RETURN_UNEXPECTED_ON_FAIL(CheckpointStorage, opened);

        GenerationHeader header{};
        Array<u8> payload;
        Generation generation{.m_index = index};
        auto error = [&]() -> std::error_code {
            const auto disk_length = file.size();
            PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, disk_length);
            PPR_RETURN_ERROR_ON_FAIL(
                CheckpointStorage,
                *disk_length >= header.size() ? std::error_code{} : std::make_error_code(std::errc::bad_message));

            PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, file.read(header));
            generation.m_number = loadGenerationWord(header, 0u);
            generation.m_length = loadGenerationWord(header, 8u);
            std::ranges::copy(std::span{header}.subspan(16u), generation.m_digest.begin());

            PPR_RETURN_ERROR_ON_FAIL(
                CheckpointStorage, generation.m_number != 0u and
                                           generation.m_length <= kMaxWorldCheckpointBytes and
                                           generation.m_length == *disk_length - header.size()
                                       ? std::error_code{}
                                       : std::make_error_code(std::errc::bad_message));
            PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, canceled(context.get()));

            payload.resize(static_cast<std::size_t>(generation.m_length));
            PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, file.read(payload));
            return {};
        }();
        PPR_RETAIN_ERROR_ON_FAIL(CheckpointStorage, error, file.close());
        PPR_RETURN_UNEXPECTED_ON_FAIL(CheckpointStorage, error);

        PPR_RETURN_UNEXPECTED_ON_FAIL(
            CheckpointStorage, checkpointSha256(payload) == generation.m_digest
                                   ? std::error_code{}
                                   : std::make_error_code(std::errc::bad_message));
        auto checkpoint = decodeWorldCheckpoint(payload, catalog, context);
        if (not checkpoint) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(CheckpointStorage, canceled(context.get()));

            const auto decode_error = checkpoint.error() == std::errc::protocol_not_supported
                                          ? checkpoint.error()
                                          : std::make_error_code(std::errc::bad_message);
            PPR_RETURN_UNEXPECTED_ON_FAIL(CheckpointStorage, decode_error);
        }

        if (payload_out) {
            *payload_out = std::move(payload);
        }
        return Candidate{std::move(*checkpoint), generation};
    }

    Expected<std::optional<WorldCheckpointSlot::Receipt>> WorldCheckpointSlot::readReceipt(
        const std::filesystem::path &slot, const u32 index) {
        CheckpointFile file;
        const auto opened = file.open(receiptFile(slot, index), ECheckpointOpen::read);
        if (opened == std::errc::no_such_file_or_directory) {
            return std::nullopt;
        }
        PPR_RETURN_UNEXPECTED_ON_FAIL(CheckpointStorage, opened);

        GenerationHeader header{};
        std::array<u8, 33u> tail{};
        auto error = [&]() -> std::error_code {
            const auto length = file.size();
            PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, length);
            PPR_RETURN_ERROR_ON_FAIL(
                CheckpointStorage, *length == header.size() + tail.size()
                                       ? std::error_code{}
                                       : std::make_error_code(std::errc::bad_message));
            PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, file.read(header));
            PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, file.read(tail));
            return {};
        }();
        PPR_RETAIN_ERROR_ON_FAIL(CheckpointStorage, error, file.close());
        PPR_RETURN_UNEXPECTED_ON_FAIL(CheckpointStorage, error);

        Generation generation{
            .m_number = loadGenerationWord(header, 0u), .m_length = loadGenerationWord(header, 8u), .m_index = index};
        std::ranges::copy(std::span{header}.subspan(16u), generation.m_digest.begin());
        const bool proven = tail[0u] == 1u;
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            CheckpointStorage, tail == receiptTail(header, proven) and
                                       generation.m_number != 0u and
                                       generation.m_length <= kMaxWorldCheckpointBytes
                                   ? std::error_code{}
                                   : std::make_error_code(std::errc::bad_message));
        return Receipt{generation, proven};
    }

    Expected<WorldCheckpoint> WorldCheckpointSlot::recover(
        const ContentCatalog &catalog, const SharedContext &context) const {
        PPR_RETURN_UNEXPECTED_ON_FAIL(CheckpointStorage, canceled(context.get()));
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            CheckpointStorage,
            m_path.has_filename() ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

        CheckpointFile slot_lock;
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            CheckpointStorage, slot_lock.open(slotFile(m_path, ".lock"), ECheckpointOpen::read));
        auto result = [&]() -> Expected<WorldCheckpoint> {
            PPR_RETURN_UNEXPECTED_ON_FAIL(CheckpointStorage, slot_lock.lock(false));
            std::optional<Candidate> latest;
            auto rejected = std::make_error_code(std::errc::no_such_file_or_directory);
            for (u32 index = 0u; index < 2u; ++index) {
                const auto receipt = readReceipt(m_path, index);
                if (not receipt and receipt.error() == std::errc::bad_message) {
                    rejected = receipt.error();
                    continue;
                }
                PPR_RETURN_UNEXPECTED_ON_FAIL(CheckpointStorage, receipt);
                if (not *receipt or not (**receipt).m_proven) {
                    continue;
                }

                auto candidate = readCandidate(generationFile(m_path, index), index, catalog, context);
                if (not candidate and (candidate.error() == std::errc::bad_message or
                                          candidate.error() == std::errc::protocol_not_supported or
                                          candidate.error() == std::errc::no_such_file_or_directory)) {
                    rejected = candidate.error();
                    continue;
                }
                PPR_RETURN_UNEXPECTED_ON_FAIL(CheckpointStorage, candidate);
                if (candidate->m_generation != (**receipt).m_generation) {
                    rejected = std::make_error_code(std::errc::bad_message);
                    continue;
                }

                if (not latest or latest->m_generation.m_number < candidate->m_generation.m_number) {
                    latest.emplace(std::move(*candidate));
                }
            }

            PPR_RETURN_UNEXPECTED_ON_FAIL(CheckpointStorage, canceled(context.get()));
            PPR_RETURN_UNEXPECTED_ON_FAIL(CheckpointStorage, latest ? std::error_code{} : rejected);
            return std::move(latest->m_checkpoint);
        }();
        auto error = make_error_code(result);
        PPR_RETAIN_ERROR_ON_FAIL(CheckpointStorage, error, slot_lock.close());
        PPR_RETURN_UNEXPECTED_ON_FAIL(CheckpointStorage, error);
        return result;
    }

    std::error_code WorldCheckpointSlot::publish(
        const WorldCheckpoint &checkpoint, const ContentCatalog &catalog, const SharedContext &context,
        const ECheckpointWriteFault fault) {
        PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, canceled(context.get()));
        PPR_RETURN_ERROR_ON_FAIL(
            CheckpointStorage,
            m_path.has_filename() ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, checkpointFault(fault, ECheckpointWriteFault::validation));
        const auto payload = encodeWorldCheckpoint(checkpoint, catalog, context);
        PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, payload);
        const auto digest = checkpointSha256(*payload);

        std::error_code path_error;
        const auto parent = m_path.has_parent_path() ? m_path.parent_path() : std::filesystem::path{"."};
        const auto directory = std::filesystem::canonical(parent, path_error);
        PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, path_error);
        const auto slot = directory / m_path.filename();
        const auto temporary = slotFile(slot, ".tmp");

        const auto header_for = [](const Generation &generation) {
            GenerationHeader header{};
            storeGenerationWord(header, 0u, generation.m_number);
            storeGenerationWord(header, 8u, generation.m_length);
            std::ranges::copy(generation.m_digest, header.begin() + 16u);
            return header;
        };

        CheckpointFile writer_lock;
        PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, writer_lock.open(slotFile(slot, ".lock"), ECheckpointOpen::lock));
        CheckpointFile durability;
        auto result = [&]() -> std::error_code {
            PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, writer_lock.lock());
            PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, canceled(context.get()));
            PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, durability.openDurabilityScope(directory));

            std::optional<Generation> active, pending;
            u64 highwater{};
            for (u32 index = 0u; index < 2u; ++index) {
                const auto receipt = readReceipt(slot, index);
                PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, receipt);
                const auto path = generationFile(slot, index);
                if (not *receipt) {
                    std::error_code exists_error;
                    const bool exists = std::filesystem::exists(path, exists_error);
                    PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, exists_error);
                    PPR_RETURN_ERROR_ON_FAIL(
                        CheckpointStorage,
                        exists ? std::make_error_code(std::errc::state_not_recoverable) : std::error_code{});
                    continue;
                }

                const auto &generation = (**receipt).m_generation;
                highwater = std::max(highwater, generation.m_number);
                if (not (**receipt).m_proven) {
                    PPR_RETURN_ERROR_ON_FAIL(
                        CheckpointStorage, pending ? std::make_error_code(std::errc::bad_message) : std::error_code{});
                    pending = generation;
                    continue;
                }

                const auto candidate = readCandidate(path, index, catalog, context);
                if (not candidate and (candidate.error() == std::errc::no_such_file_or_directory or
                                          candidate.error() == std::errc::bad_message)) {
                    continue;
                }
                PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, candidate);
                PPR_RETURN_ERROR_ON_FAIL(
                    CheckpointStorage, candidate->m_generation == generation
                                           ? std::error_code{}
                                           : std::make_error_code(std::errc::state_not_recoverable));
                if (not active or active->m_number < generation.m_number) {
                    active = generation;
                }
            }

            if (pending) {
                PPR_RETURN_ERROR_ON_FAIL(
                    CheckpointStorage, pending->m_number == highwater and (not active or active->m_number < highwater)
                                           ? std::error_code{}
                                           : std::make_error_code(std::errc::bad_message));
                const auto final = generationFile(slot, pending->m_index);
                const auto header = header_for(*pending);
#if defined(_WIN32)
                Array<u8> pending_payload;
                auto observed = readCandidate(final, pending->m_index, catalog, context, &pending_payload);
#else
                auto observed = readCandidate(final, pending->m_index, catalog, context);
#endif
                const bool final_matches = observed and observed->m_generation == *pending;
                if (not final_matches) {
                    if (not observed and
                        observed.error() != std::errc::bad_message and
                        observed.error() != std::errc::no_such_file_or_directory) {
                        PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, observed);
                    }

                    const auto staged = readCandidate(temporary, pending->m_index, catalog, context);
                    PPR_RETURN_ERROR_ON_FAIL(
                        CheckpointStorage, staged and staged->m_generation == *pending
                                               ? std::error_code{}
                                               : std::make_error_code(std::errc::state_not_recoverable));
                }

                PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, canceled(context.get()));
                PPR_RETURN_ERROR_ON_FAIL(
                    CheckpointStorage, checkpointFault(fault, ECheckpointWriteFault::publication_barrier));
#if defined(_WIN32)
                if (final_matches) {
                    // Reissue write-through replacement for this exact generation and name.
                    PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, removeStaged(temporary));
                    PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, writeStaged(temporary, header, pending_payload));
                }
                PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, replaceGeneration(temporary, final));
#else
                CheckpointFile verified;
                PPR_RETURN_ERROR_ON_FAIL(
                    CheckpointStorage, verified.open(final_matches ? final : temporary, ECheckpointOpen::synchronize));
                auto sync_error = verified.sync();
                PPR_RETAIN_ERROR_ON_FAIL(CheckpointStorage, sync_error, verified.close());
                PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, sync_error);

                if (not final_matches) {
                    PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, replaceGeneration(temporary, final));
                }
                PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, syncDirectory(durability));
#endif
                PPR_RETURN_ERROR_ON_FAIL(
                    CheckpointStorage, writeReceipt(receiptFile(slot, pending->m_index), header, true, durability));
                active = pending;
            } else if (active) {
                // A receipt that was readable after an interrupted receipt replacement
                // must itself be durable before its sibling may be reused.
                PPR_RETURN_ERROR_ON_FAIL(
                    CheckpointStorage,
                    writeReceipt(receiptFile(slot, active->m_index), header_for(*active), true, durability));
            }

            PPR_RETURN_ERROR_ON_FAIL(
                CheckpointStorage, highwater != std::numeric_limits<u64>::max()
                                       ? std::error_code{}
                                       : std::make_error_code(std::errc::value_too_large));
            const Generation generation{
                .m_number = highwater + 1u,
                .m_length = payload->size(),
                .m_digest = digest,
                .m_index = active ? 1u - active->m_index : 0u};
            const auto header = header_for(generation);
            const auto final = generationFile(slot, generation.m_index);
            const auto receipt = receiptFile(slot, generation.m_index);

            PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, removeStaged(temporary));
            PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, writeStaged(temporary, header, *payload, fault));
            auto before_rename = canceled(context.get());
            PPR_RETAIN_ERROR_ON_FAIL(
                CheckpointStorage, before_rename, checkpointFault(fault, ECheckpointWriteFault::replace));
            if (before_rename) {
                PPR_RETAIN_ERROR_ON_FAIL(CheckpointStorage, before_rename, removeStaged(temporary));
                PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, before_rename);
            }

            // Persist the exact intent before the namespace change. After this
            // point only this same generation may be finished on a retry.
            PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, writeReceipt(receipt, header, false, durability));
            PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, replaceGeneration(temporary, final, fault));
            PPR_RETURN_ERROR_ON_FAIL(
                CheckpointStorage, checkpointFault(fault, ECheckpointWriteFault::publication_barrier));
            PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, syncDirectory(durability));
            PPR_RETURN_ERROR_ON_FAIL(
                CheckpointStorage, checkpointFault(fault, ECheckpointWriteFault::post_replace_ack));

            PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, writeReceipt(receipt, header, true, durability));
            return {};
        }();
        PPR_RETAIN_ERROR_ON_FAIL(CheckpointStorage, result, durability.close());
        PPR_RETAIN_ERROR_ON_FAIL(CheckpointStorage, result, writer_lock.close());
        return result;
    }
}
