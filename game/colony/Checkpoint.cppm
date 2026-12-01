module;
export module game.colony.checkpoint;
import engine.core;
import engine.sim;
import game.colony.content;
import game.colony.driver;
import game.colony.matter;
import game.colony.worldgen;
import std;

export namespace pP::colony {
    // ------------------------------------------------------------------
    // world checkpoint
    // ------------------------------------------------------------------

    inline constexpr u32 kWorldCheckpointVersion = 10u;
    inline constexpr u64 kMaxWorldCheckpointBytes = 256u * 1024u * 1024u;

    // ------------------------------------------------------------------
    // checkpoint material
    // ------------------------------------------------------------------

    struct CheckpointMaterial {
        u16 m_id{};
        std::string m_key{};
        [[nodiscard]] bool operator==(const CheckpointMaterial &) const = default;
    };

    /// Owned full checkpoint; no live session, held input or derived cache is borrowed.
    struct WorldCheckpoint {
        WorldDescriptor m_descriptor{};
        Array<CheckpointMaterial> m_materials{};
        Array<sim::GenerationSite> m_sites{};
        sim::GenerationGeometry m_geometry{};
        sim::InitialMatter m_matter{}; // Historical generation metadata only; sub-cell seed subdivision is not encoded.
        sim::MatterParticleSnapshot m_particles{};
        MatterState m_current_matter{};
        sim::GenerationStart m_start{};
        sim::GenerationReport m_report{};
        sim::Snapshot m_snapshot{};
        std::optional<ColonyDriver::ServiceCheckpointState> m_service{};
        std::optional<sim::Entity> m_controlled{};
        u64 m_tick{};
        u32 m_tick_hz{60u};
        bool m_initial_matter_valid{true};
    };

    // ------------------------------------------------------------------
    // checkpoint operations
    // ------------------------------------------------------------------

    /// Coordinator-only: driver and generated metadata are exclusively frozen at
    /// one completed tick. Return the session owner before encoding/writing this value.
    [[nodiscard]] Expected<WorldCheckpoint> captureWorldCheckpoint(
        const ColonyDriver &driver, const sim::GeneratedWorld &generated, const IContext *context = nullptr);
    [[nodiscard]] std::error_code validateWorldCheckpoint(
        const WorldCheckpoint &checkpoint, const ContentCatalog &catalog, const SharedContext &context = {});
    [[nodiscard]] Expected<Array<u8>> encodeWorldCheckpoint(
        const WorldCheckpoint &checkpoint, const ContentCatalog &catalog, const SharedContext &context = {});
    /// Only the current envelope version is accepted.
    [[nodiscard]] Expected<WorldCheckpoint> decodeWorldCheckpoint(
        std::span<const u8> bytes, const ContentCatalog &catalog, const SharedContext &context = {});
    /// Builds a fresh unpublished owner from saved cells; no terrain regeneration.
    [[nodiscard]] Expected<std::unique_ptr<ColonyDriver>> restoreWorldCheckpoint(
        ContentCatalog catalog, WorldCheckpoint checkpoint, u64 world_generation,
        const sim::GenerationExecution &execution = {});
    /// A supplied presentation must belong to this exact catalog and carry the
    /// explicitly requested world_generation stamp. Absence is numeric/headless.
    [[nodiscard]] Expected<std::unique_ptr<ColonyDriver>> restoreWorldCheckpoint(
        std::shared_ptr<const ContentCatalog> catalog, WorldCheckpoint checkpoint, u64 world_generation,
        const sim::GenerationExecution &execution = {}, std::shared_ptr<const ContentPresentation> presentation = {});

    /// Rendered-host admission. Rejects unsupported checkpoint bounds before
    /// any driver restoration or GPU preparation. Generic sim-size restore
    /// remains available through `restoreWorldCheckpoint`.
    [[nodiscard]] std::error_code admitRenderedWorldCheckpoint(const WorldCheckpoint &checkpoint) noexcept;
    [[nodiscard]] Expected<std::unique_ptr<ColonyDriver>> restoreRenderedWorldCheckpoint(
        std::shared_ptr<const ContentCatalog> catalog, WorldCheckpoint checkpoint, u64 world_generation,
        const sim::GenerationExecution &execution = {}, std::shared_ptr<const ContentPresentation> presentation = {});

    // ------------------------------------------------------------------
    // durable checkpoint slot
    // ------------------------------------------------------------------

    /// Deterministic failure injection at the native publication boundaries.
    enum class ECheckpointWriteFault : u8 {
        none,
        validation,
        partial_write,
        file_flush,
        replace,
        post_replace_ack,
        publication_barrier
    };

    /// Owns the logical slot. Publication is serialized across owners and
    /// processes; it may block and belongs on a storage worker.
    class WorldCheckpointSlot final {
        struct Generation {
            u64 m_number{};
            u64 m_length{};
            std::array<u8, 32u> m_digest{};
            u32 m_index{};

            [[nodiscard]] bool operator==(const Generation &) const noexcept = default;
        };

        struct Candidate {
            WorldCheckpoint m_checkpoint;
            Generation m_generation;
        };

        std::filesystem::path m_path;
        std::mutex m_mutex;
        std::optional<Generation> m_durable{};
        std::optional<Generation> m_pending{};

        [[nodiscard]] static Expected<Candidate> readCandidate(
            const std::filesystem::path &slot, u32 index, const ContentCatalog &catalog, const SharedContext &context);
        [[nodiscard]] static Expected<std::optional<Candidate>> findLatest(
            const std::filesystem::path &slot, const ContentCatalog &catalog, const SharedContext &context,
            bool publishing);

    public:
        explicit WorldCheckpointSlot(std::filesystem::path logical_path);

        [[nodiscard]] std::error_code publish(
            const WorldCheckpoint &checkpoint, const ContentCatalog &catalog, const SharedContext &context = {},
            ECheckpointWriteFault fault = ECheckpointWriteFault::none);

        /// Recovery is read-only. The next publication must independently
        /// prove durability before it may reuse an older generation's name.
        [[nodiscard]] Expected<WorldCheckpoint> recover(
            const ContentCatalog &catalog, const SharedContext &context = {}) const;
    };
}
