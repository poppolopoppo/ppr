module;

export module game.colony.matter;

import engine.core;
import engine.sim;
import engine.physics;
import engine.matter;
import engine.app;
import engine.shader;
import engine.rhi;
import game.colony.content;
import std;

export namespace pP::colony {
    // ------------------------------------------------------------------
    // durable game state and physical adapters
    // ------------------------------------------------------------------

    inline constexpr u32 kMatterGridEdge = sim::kWorldEdge + 7u;
    inline constexpr float kMatterOrigin = 3.0f;
    inline constexpr u32 kMatterTerrainEdge = sim::kWorldEdge + 1u;
    inline constexpr float kMatterGravityY = -9.8f;

    struct MatterIdentity {
        u64 m_world{};
        /// Durable publication count, independent of a live solver's resource epoch.
        u64 m_publication{};
        u64 m_terrain_revision{};

        [[nodiscard]] bool operator==(const MatterIdentity &) const noexcept = default;
    };

    // ------------------------------------------------------------------
    // occupancy source and device status
    // ------------------------------------------------------------------

    struct NumericalOccupancySource {
        u64 m_world{}, m_epoch{};
        u32 m_count{}, m_edge{};

        [[nodiscard]] bool operator==(const NumericalOccupancySource &) const noexcept = default;
    };

    enum class EOccupancyProvenance : u8 {
        fresh_gpu,
        validated_cpu,
        paused_union
    };

    struct NumericalOccupancyKey {
        NumericalOccupancySource m_source{};
        u64 m_owner_id{};
        EOccupancyProvenance m_provenance{};
    };

    struct OccupancyStatus {
        u64 m_owner_id{}, m_world{}, m_epoch{}, m_query_sequence{};
        u32 m_count{}, m_edge{}, m_error_bits{}, m_reserved_zero{};
    };

    /// Validate the copied status against the retained query before reading bits.
    [[nodiscard]] std::error_code validateOccupancyStatus(
        const OccupancyStatus &status, const NumericalOccupancyKey &expected, u64 query_sequence) noexcept;

    /// Owned admission or exact demand-snapshot state. Ordinary resident ticks
    /// keep only immutable physical/ID/gas metadata in the driver; CPU coordinate
    /// queries are unavailable until an explicitly reconstructed current snapshot.
    /// Physical records match solver rows in stable-ID order; gas is unsimulated.
    struct MatterState {
        Array<matter::GpuParticle> m_particles{};
        Array<sim::MatterParticle> m_records{};
        Array<sim::MatterParticle> m_gas{};
        Array<matter::GpuMaterialProperties> m_properties{};
        MatterIdentity m_identity{};
        u64 m_next_id{1u};
        double m_cell_metres{};
        double m_thickness_metres{};
        matter::GpuParameters m_profile{};
        u32 m_world_edge{sim::kWorldEdge};
        /// World-owned schedule, outside the sixteen-word shader profile ABI.
        u32 m_iterations{matter::kDefaultIterations};
    };

    [[nodiscard]] Expected<MatterState> makeMatterState(
        const sim::MatterParticleSnapshot &particles, double cell_metres, double thickness_metres, float gravity_y,
        u64 world, u32 world_edge = sim::kWorldEdge, const ContentCatalog *catalog = nullptr);

    /// Stable policy plus canonical row values form the persisted table identity.
    inline constexpr u32 kMatterMaterialTablePolicy = 2u;
    [[nodiscard]] matter::ESourceMaterial matterFamily(const MaterialDefinition &material);
    /// Fresh catalog calibration; saved property rows remain authoritative.
    [[nodiscard]] matter::GpuMaterialProperties defaultMatterProperties(
        const MaterialDefinition &material, const matter::GpuParameters &profile);
    [[nodiscard]] u64 matterMaterialTableIdentity(
        std::span<const matter::GpuMaterialProperties> rows, u32 policy = kMatterMaterialTablePolicy);
    [[nodiscard]] Expected<Array<u32>> matterPropertyIndices(const MatterState &state, u32 retained_prefix = 0u);

    /// Candidate-only default construction/migration. Existing rows are retained;
    /// missing substances use catalog density (or explicit fixture inventory).
    [[nodiscard]] std::error_code completeMatterProperties(
        MatterState &state, const ContentCatalog *catalog = nullptr, bool legacy = false, u32 retained_prefix = 0u);
    /// Validate before changing the candidate; live runtime publication remains a
    /// separate prepared transaction. Family/history conversion is not supported.
    [[nodiscard]] std::error_code setMatterProperties(
        MatterState &state, std::span<const matter::GpuMaterialProperties> rows, const ContentCatalog &catalog,
        u32 retained_prefix = 0u);
    [[nodiscard]] Expected<sim::MatterParticleSnapshot> captureMovingMatter(
        const MatterState &state, std::span<const matter::GpuParticle> particles);

    [[nodiscard]] std::error_code validateMatterState(
        const MatterState &state, std::span<const sim::GenerationMaterial> materials, double cell_metres,
        double thickness_metres, float gravity_y);
    [[nodiscard]] std::error_code validateMatterProfile(
        const matter::GpuParameters &profile, double cell_metres, double thickness_metres, float gravity_y,
        u32 world_edge = sim::kWorldEdge);

    /// Ordered emissions from the admitted native write list. The retained
    /// physical and numerical prefixes remain owned by the released state.
    struct MatterTerrainBirths {
        Array<sim::MatterParticle> m_records{};
        Array<matter::GpuParticle> m_particles{};
        Array<matter::GpuMaterialProperties> m_properties{};
        Array<u32> m_property_indices{};
    };

    [[nodiscard]] bool matterTerrainBirthFits(const MatterState &source, std::size_t reserved) noexcept;
    [[nodiscard]] Expected<MatterTerrainBirths> prepareMatterTerrainBirths(
        const MatterState &source, std::span<const SlabCellWrite> removals, const ContentCatalog &catalog);

    [[nodiscard]] Expected<Array<u32>> makeMatterTerrain(
        const sim::ChunkGrid &grid, std::span<const u16> solid_materials);
    [[nodiscard]] Expected<Array<matter::GpuBodyBoundary>> predictMatterBodies(
        std::span<const physics::BodyBoundarySnapshot> bodies, double cell_metres,
        const matter::GpuParameters &profile);

    // Immutable physical inventory: positions come only from the selected GPU
    // reader; volume is never reconstructed from a display radius or the device cold row.
    struct MatterPhysicalLedgerRow {
        u64 m_id{};
        double m_volume_m3{};
        u32 m_material{};
    };

    struct MatterPhysicalLedger {
        Array<MatterPhysicalLedgerRow> m_rows{};
        // Identity only: selected presentation/capture owns the actual resource.
        std::weak_ptr<const GridParticleMetadataResource> m_metadata_owner{};
    };

    struct MatterCensusCell {
        double m_volume_m3{};
        u64 m_count{};
        u32 m_cell_x{}, m_cell_y{}, m_material{}, m_status{};
    };

    struct MatterCensus {
        std::vector<MatterCensusCell> m_cells{};
        double m_total_volume_m3{};
        u64 m_particle_count{};
    };

    [[nodiscard]] Expected<MatterCensus> aggregateMatterCensus(
        const MatterPhysicalLedger &ledger, const GridParticleCensus &projected,
        const std::shared_ptr<const GridParticleMetadataResource> &metadata,
        const GridParticlePresentationIdentity &expected, u64 device_epoch, u32 world_edge);

    // ------------------------------------------------------------------
    // lane-affine device owner
    // ------------------------------------------------------------------

    struct MatterReadback {
        Array<matter::GpuParticle> m_particles{};
        matter::GpuAccounting m_accounting{};
        MatterIdentity m_source{};
    };

    /// Correlates one request to one facade instance, including repeated polls.
    class MatterRequest {
        friend class MatterRuntime;

        std::weak_ptr<const u8> m_instance{};
        u64 m_generation{};
    };

    struct MatterCompletion {
        std::optional<MatterReadback> m_readback{};
        std::optional<GridParticleGpuView> m_view{};
        std::optional<matter::GpuOccupancyMap> m_occupancy{};
        std::shared_ptr<const MatterPhysicalLedger> m_physical_ledger{};
        /// Decoded recoverable verdict: the polled candidate was discarded, so no
        /// readback exists and the committed epoch stays published.
        std::optional<matter::GpuFailure> m_stall{};
        std::optional<WorldUpdateTicket> m_update_ticket{};
        TimeSpan m_occupancy_transport_time{}, m_occupancy_fence_time{};
        u64 m_device_owner_id{};
        RenderLaneOperationCompletion m_execution{};
        bool m_quarantined{};
    };

    enum class EMatterEditKind : u8 {
        terrain_append,
        terrain_births,
        particle_append,
        particle_replace,
    };

    /// Application owns this facade. Every solver/RHI/shader operation, including
    /// release, runs on the injected device lane; nullptr denotes an inline owner.
    /// Requests/results own their storage. No GPU span crosses the lane boundary.
    /// Facade calls belong to main; lane operations never recursively call it.
    class MatterRuntime {
        struct State;
        struct Pending;
        struct OccupancyTransfer;
        std::shared_ptr<State> m_state{};
        std::shared_ptr<const u8> m_instance{};
        std::unique_ptr<Pending> m_pending{};
        std::optional<WorldBoundary> m_world_boundary{};
        std::optional<WorldUpdateTicket> m_world_writer{};
        RenderLane *m_lane{};
        u64 m_generation{};
        u64 m_device_owner_id{};
        matter::GpuAccounting m_last_accounting{};
        matter::GpuFailure m_last_failure{};
        /// Recoverable verdict that froze matter at the last committed epoch.
        /// A runtime verdict, never checkpointed state.
        std::optional<matter::GpuFailure> m_last_stall{};
        u32 m_stall_count{};
        bool m_quarantined{};

        [[nodiscard]] Expected<MatterRequest> enqueue(
            RenderLaneOperation operation, std::shared_ptr<std::optional<MatterReadback>> readback = {},
            bool shutdown = false, bool discard = false, std::shared_ptr<std::optional<matter::GpuFailure>> stall = {});
        [[nodiscard]] Expected<MatterRequest> enqueue(
            RenderLaneContinuation continuation, std::shared_ptr<std::optional<MatterReadback>> readback, bool shutdown,
            bool discard, std::shared_ptr<std::optional<matter::GpuFailure>> stall,
            std::optional<WorldUpdateTicket> update, std::shared_ptr<OccupancyTransfer> occupancy = {});

        /// One entry diagnostic per armed stall, with all six decoded words.
        void reportStall_(const matter::GpuFailure &verdict);

    public:
        MatterRuntime();
        ~MatterRuntime();

        MatterRuntime(const MatterRuntime &) = delete;
        MatterRuntime &operator=(const MatterRuntime &) = delete;

        // Every begin owns its inputs once. Advance alone admits/takes the
        // existing lane slot; absence is transport pending, never GPU readiness.
        [[nodiscard]] Expected<MatterRequest> beginInitialize(
            RenderLane *lane, rhi::IDevice &device, rhi::ICommandQueue &queue, IShaderService &shaders,
            std::filesystem::path content_root, const ITimerClock &occupancy_clock,
            const ITimerClock *observation_clock = nullptr, bool experimental_contact = false);
        [[nodiscard]] Expected<MatterRequest> beginPrepareResidentWorld(
            const MatterState &state, Array<u32> terrain, Array<u32> packed_tiles = {});
        [[nodiscard]] Expected<MatterRequest> beginPublishWorld(MatterIdentity identity);
        [[nodiscard]] Expected<MatterRequest> beginCancelWorld();
        [[nodiscard]] Expected<MatterRequest> beginResumeWorld(MatterIdentity identity);
        [[nodiscard]] Expected<MatterRequest> beginResidentTick(
            WorldUpdateTicket ticket, MatterIdentity source, Array<matter::GpuBodyBoundary> predicted_bodies,
            u32 body_count, matter::GpuRadialForce force = {});
        [[nodiscard]] Expected<MatterRequest> beginDiscard();

        [[nodiscard]] Expected<MatterRequest> beginOccupancyQuery(
            WorldUpdateTicket update, MatterIdentity source, matter::GpuOccupancyTicket query);

        /// Routes the solver's existing post-completion failure seam through its owner.
        [[nodiscard]] Expected<MatterRequest> beginInjectCollectionFailureForTest(std::error_code cause);
        [[nodiscard]] Expected<MatterRequest> beginInjectAmbiguousSubmitForTest(std::error_code cause);

        /// Routes the solver's verdict seam so a synthetic rejection is classified
        /// by the production rule. std::nullopt restores real device verdicts.
        [[nodiscard]] Expected<MatterRequest> beginInjectTickVerdictForTest(std::optional<std::array<u32, 6u>> words);

        // Explicit demand capture remains frozen through CPU reconstruction.
        [[nodiscard]] Expected<MatterRequest> beginSnapshot(MatterIdentity source);
        [[nodiscard]] Expected<MatterRequest> beginPollSnapshot(MatterIdentity source);
        [[nodiscard]] Expected<MatterRequest> beginEndSnapshot(MatterIdentity source);

        // Inventory edits share the active solver and retain its current rows.
        [[nodiscard]] Expected<MatterRequest> beginResidentEdit(
            WorldUpdateTicket ticket, MatterIdentity source, const MatterState &candidate, u32 retained_count,
            std::shared_ptr<const SlabTerrainEdit> terrain, EMatterEditKind kind,
            std::optional<matter::GpuOccupancyMap> paused_append_map = {}, const MatterTerrainBirths *births = nullptr);
        [[nodiscard]] Expected<MatterRequest> beginDrain();
        [[nodiscard]] Expected<MatterRequest> beginShutdown();

        [[nodiscard]] Expected<std::optional<MatterCompletion>> advance(const MatterRequest &request);
        [[nodiscard]] std::error_code cancel(const MatterRequest &request);
        [[nodiscard]] bool serviceReady() const noexcept;
        [[nodiscard]] bool requestPending() const noexcept;
        [[nodiscard]] u64 deviceOwnerId() const noexcept;
        [[nodiscard]] bool quarantined() const noexcept;
        [[nodiscard]] std::error_code bindWorldBoundary(WorldBoundary boundary);
        [[nodiscard]] std::error_code sealWorldBoundary(const WorldUpdateTicket &ticket, bool resident_tick);
        [[nodiscard]] std::error_code releaseWorldBoundary(const WorldUpdateTicket &ticket);
        [[nodiscard]] std::optional<WorldUpdateTicket> worldWriterTicket() const noexcept {
            return m_world_writer;
        }

        void revokeReleasedScene(const WorldUpdateTicket &ticket) noexcept;
        void retireWorldBoundary(WorldBoundary boundary) noexcept;

        /// Copies of last acknowledged device state, including during pending work.
        [[nodiscard]] Expected<matter::GpuAccounting> accounting();
        [[nodiscard]] Expected<matter::GpuFailure> failure();

        // ------------------------------------------------------------------
        // recoverable terrain-position stall
        // ------------------------------------------------------------------

        /// True after a terrain-position certificate rejection discarded a
        /// candidate and froze matter at the last committed epoch.
        [[nodiscard]] bool stalled() const noexcept;

        /// Consecutive recoverable rejections since the stall was last released.
        [[nodiscard]] u32 stallCount() const noexcept;

        /// Releases the verdict. The caller admits a state mutation that can change
        /// it: a committed terrain edit, regeneration, restore or a tool action.
        void clearStall();
    };
}
