module;

export module game.colony.driver;

import engine.core;
import engine.physics;
import engine.matter;
import engine.sim;
import engine.app;
import game.colony;
import game.colony.agents;
import game.colony.buildings;
import game.colony.pathfinding;
import game.colony.translator;
import game.colony.worldgen;
import game.colony.content;
import game.colony.matter;
import game.colony.tools;

import std;

export namespace pP::colony {
    /// Wake radius around dug chunks in cells (one physics world unit covers
    /// one cell, so the wake predicate compares cell-space distances directly).
    inline constexpr u32 kDigWakeCells = 8u;

    // ------------------------------------------------------------------
    // dig statistics
    // ------------------------------------------------------------------

    /// Cached dig outcomes for panel/smoke reads. Reset on regenerate,
    /// restore, replay rebuild, and shutdown. `m_wake_radius` is fixed.
    struct DigStats {
        u32 m_dug_total{};
        const u32 m_wake_radius{kDigWakeCells};
        Array<sim::ChunkPos> m_last_chunks{};
    };

    struct OccupancyStats {
        std::optional<u64> m_last_grant_tick{};
        u64 m_grants{}, m_credit_deferrals{}, m_refusals{};
        TimeSpan m_transport_time{}, m_fence_time{};
    };

    // ------------------------------------------------------------------
    // terrain brush input and observations
    // ------------------------------------------------------------------

    enum class ETerrainBrush : u8 {
        add,
        paint,
        erase,
        erode,
        heat
    };

    /// Unjittered front-plane pick, in native cells before flooring.
    struct TerrainBrushPoint {
        double m_x{}, m_y{};
    };

    struct TerrainStrokeCommand {
        u64 m_world{}, m_stroke{}, m_first_wave{};
        TerrainBrushPoint m_point{};
        double m_radius{};
        /// Signed peak temperature delta at the capsule axis; positive heats.
        double m_kelvin{};
        u16 m_element{};
        ETerrainBrush m_tool{ETerrainBrush::erase};
        /// Erosion-only policy; Delete and dig orders always retain debris.
        bool m_spawn_debris{true};
    };

    struct TerrainEditSlice {
        u32 m_visits{}, m_writes{}, m_owners{};
    };

    struct TerrainBrushObservation {
        /// The last settled cursor advance, including a no-op or selection
        /// slice. The sequence identifies the corresponding released world.
        u64 m_world{}, m_held_stroke{}, m_released_stroke{}, m_released_wave{}, m_released_sequence{};
        u64 m_refused{}, m_released_slices{};
        std::error_code m_last_refusal{};
        TerrainEditSlice m_last_slice{};
        u32 m_queued_bends{};
        bool m_erosion_frozen{};
    };

    // ------------------------------------------------------------------
    // terrain brush exercise history
    // ------------------------------------------------------------------

    struct TerrainBrushWrite {
        sim::GlobalCellPos m_cell{};
        u16 m_old_id{}, m_new_id{};
        bool m_birth_reserved{};
        // Native scene-linear Kelvin before and after the write. Exercise-only
        // history, so the extra storage buys an exact heat/net-patch oracle.
        float m_old_k{}, m_new_k{};
    };

    struct TerrainBrushCellRefusal {
        sim::GlobalCellPos m_cell{};
        std::errc m_reason{};
    };

    struct TerrainBrushSegmentRefusal {
        TerrainBrushPoint m_from{}, m_to{};
        std::errc m_reason{};
    };

    enum class ETerrainWaveRemainder : u8 {
        retained,
        completed,
        discarded
    };

    struct TerrainBrushWaveRelease {
        /// Half-open row-major apply range, relative to the clipped AABB.
        sim::GlobalCellPos m_min{};
        u32 m_width{}, m_height{}, m_apply_begin{}, m_apply_end{}, m_selected_through{};
        ETerrainWaveRemainder m_remainder{};
        bool m_resumed{};
    };

    struct TerrainBrushStrokeRelease {
        u64 m_tail_segment{}; // Inclusive admission sequence for this stroke.
        u64 m_wave_end{}; // Exclusive.
    };

    struct TerrainBrushHistoryRecord {
        /// Stroke zero identifies non-brush terrain writes. Segment is the
        /// admitted terrain-work sequence, or zero for unadmitted input.
        u64 m_world{}, m_stroke{}, m_wave{}, m_segment{}, m_released_sequence{};
        std::variant<
            TerrainBrushWrite, TerrainBrushCellRefusal, TerrainBrushSegmentRefusal, TerrainBrushWaveRelease,
            TerrainBrushStrokeRelease>
            m_event{};
    };

    inline constexpr u32 kTerrainBrushHistoryCapacity = 32'768u;

    struct TerrainBrushHistoryView {
        std::span<const TerrainBrushHistoryRecord> m_records{};
        u64 m_dropped{};
    };

    // ------------------------------------------------------------------
    // driver description
    // ------------------------------------------------------------------

    struct ColonyDriverDesc {
        u64 m_seed{1234567u};
        u32 m_tick_hz{60u};
        /// Authored initialization requires exactly one actor.
        u32 m_agent_count{1u};
        /// Explicit publication identity for isolated candidates. Zero derives
        /// the next identity when adopting a newly prepared owner.
        u64 m_world_generation{};
        u32 m_world_edge{sim::kWorldEdge};
    };

    // ------------------------------------------------------------------
    // agent body
    // ------------------------------------------------------------------

    /// Owns a single generated colony and its fixed-step clock. Rendering and
    /// input remain with the caller; elapsed time and regeneration seeds are
    /// supplied explicitly at the boundary.
    /// Transient physics handle (rebuilt on spawn/load; never snapshotted).
    struct AgentBody {
        sim::Entity m_entity{};
        u64 m_key{};
        physics::BodyHandle m_handle{};
        float m_velocity_x{};
        float m_velocity_y{};
    };

    // ------------------------------------------------------------------
    // colony driver
    // ------------------------------------------------------------------

    class ColonyDriver {
        static constexpr float kGravityY = kMatterGravityY;

    public:
        /// Revision-tagged dirty-set row used for capture and ack.
        struct DirtyChunk {
            sim::ChunkPos m_pos{};
            u64 m_revision{};
        };

        enum class EServiceLampPosition : u8 {
            original,
            alternate
        };

        enum class EServiceBayTarget : u8 {
            door,
            amber_lamp,
            amber_lamp_position
        };

        struct ServiceCheckpointState {
            u64 m_service_revision{}, m_lighting_revision{};
            EServiceLampPosition m_lamp_position{EServiceLampPosition::original};
            bool m_door_closed{}, m_lamp_enabled{true};
        };

        /// A service request carries its input and result independently of rendering.
        struct ServiceDoorPublication {
            u64 m_revision{};
            EServiceBayTarget m_target{EServiceBayTarget::door};
            EServiceLampPosition m_lamp_position{EServiceLampPosition::original};
            bool m_closed{}, m_lamp_enabled{true};
            bool m_committed{};
        };

    private:
        std::optional<ServiceDoorPublication> m_service_door{};
        u64 m_door_revision_highwater{1u};
        u64 m_lighting_revision{1u};
        std::optional<std::array<u32, 2u>> m_door_backlog{}; // held slices, queued single steps
        bool m_service_door_closed{};
        EServiceLampPosition m_service_lamp_position{EServiceLampPosition::original};
        bool m_service_lamp_enabled{true};
        bool m_door_quiescing{};

        [[nodiscard]] Expected<u64> requestServiceBay_(EServiceBayTarget target, bool value, u64 expected_revision);

        struct PendingDig {
            sim::GlobalCellPos m_min{};
            u32 m_width{};
            u32 m_height{};
        };

        struct BrushPoint {
            i32 m_x{}, m_y{};
            [[nodiscard]] bool operator==(const BrushPoint &) const noexcept = default;
        };

        struct BrushCapture {
            u64 m_stroke{}, m_wave{};
            u32 m_radius{};
            float m_kelvin{};
            u16 m_element{};
            ETerrainBrush m_tool{};
            bool m_spawn_debris{true};
        };

        struct HeldBrush {
            BrushCapture m_capture{};
            BrushPoint m_point{};
        };

        struct EditRect {
            u32 m_left{}, m_bottom{}, m_width{}, m_height{};
        };

        struct EditCursor {
            u32 m_index{};
            bool m_row_charged{};
        };

        struct BrushSegment {
            BrushCapture m_capture{};
            BrushPoint m_start{}, m_end{}, m_micro_start{}, m_micro_end{};
            EditRect m_bounds{};
            EditCursor m_select{};
            u32 m_index{}, m_count{};
            bool m_micro_ready{}, m_frozen{};
        };

        struct TerrainWork {
            u64 m_sequence{};
            std::variant<PendingDig, BrushSegment> m_command{PendingDig{}};
            EditCursor m_apply{};
            bool m_growth_wait{};
        };

        enum class EBirthPolicy : u8 {
            none,
            debris
        };
        enum class ECellEdit : u8 {
            skipped,
            changed,
            occupied,
            budget,
            blocked,
            credit,
            pending
        };
        struct TerrainSlice;
        static constexpr u32 kTerrainVisits = 1024u;

        struct TerrainBrushHistory {
            std::array<TerrainBrushHistoryRecord, kTerrainBrushHistoryCapacity> m_records{};
            // A visit yields at most one cell event; allow two wave markers
            // for a resumed completion and the slice's partial tail.
            std::array<TerrainBrushHistoryRecord, kTerrainVisits + 2u> m_staged{};
            u64 m_dropped{}, m_staged_dropped{}, m_held_tail{}, m_discarded_segment{};
            u32 m_count{}, m_staged_count{};

            void append(const TerrainBrushHistoryRecord &record) noexcept;
        };

        struct ErrandProgress {
            sim::Entity m_entity{};
            u32 m_progress{};
        };

        struct EditCandidate {
            std::optional<MatterState> m_matter{};
            sim::MatterParticleState m_moving_particles{};
            MatterTerrainBirths m_births{};
            std::shared_ptr<const SlabTerrainEdit> m_terrain{};
            Array<sim::ChunkPos> m_touched{};
            Array<DirtyChunk> m_manifest{};
            Array<ErrandProgress> m_errands{};
            Array<SlabCellWrite> m_writes{};
            std::optional<TerrainWork> m_work{};
            TerrainEditSlice m_slice{};
            u64 m_brush_stroke{}, m_brush_wave{};
            u32 m_brush_refused{};
            std::error_code m_brush_refusal{};
            u32 m_dug{};
            bool m_work_done{};
            bool m_work_progress{};
            bool m_observes_terrain{};
            bool m_replace_inventory{};
            bool m_coverage_changed{};
            bool m_rows_changed{};
            bool m_gas_changed{};
        };

        enum class EGrowth : u8 {
            clear,
            actor,
            occupied,
            deferred,
            pending
        };

        struct GasOccupancy {
            Array<u32> m_words{};
            u64 m_world{}, m_token{};
            u32 m_edge{};
        };

        std::optional<matter::GpuOccupancyMap> m_numerical_occupancy{};
        std::optional<matter::GpuOccupancyTicket> m_occupancy_query{};
        OccupancyStats m_occupancy_stats{};
        std::optional<u64> m_running_occupancy_grant{};
        std::optional<u64> m_occupancy_deferral_tick{};
        GasOccupancy m_gas_occupancy{};
        u64 m_gas_token{};
        bool m_cpu_occupancy_eligible{true};
        bool m_held_errand_tail{};
        std::optional<EditCandidate> m_edit{};
        std::optional<ParticleToolCommand> m_pending_particle_tool{};
        RadialForce m_radial_force{};
        ParticleTuning m_particle_tuning{};
        u32 m_held_slices{};
        // Accepted single steps belong to this world's driver and survive waits.
        u32 m_pending_single_steps{};
        bool m_resume_edit_tick{};

        Colony m_colony{};
        std::optional<sim::FixedTimestep> m_timestep{};
        TimeSpan m_earned_time{};
        u64 m_particle_ticks{};
        u64 m_seed{};
        // Publication identity of each adopted authored world. A replacement
        // reusing the seed cannot match the retired world's acknowledgment.
        u64 m_world_generation{0u};
        u64 m_tick_count{};
        u32 m_tick_hz{60u};
        static constexpr u32 kDefaultSpeed = 3u;
        u32 m_speed{kDefaultSpeed};
        bool m_paused{false};
        bool m_rate_limited{};
        bool m_earned_limited{};
        bool m_initial_matter_baseline_valid{true};
        std::optional<sim::Entity> m_controlled{};
        PlayerCommand m_player_command{};
        sim::Registry m_registry{};
        sim::StepRegistry m_steps{};
        Pathfinder m_finder{};
        Array<DirtyChunk> m_present_dirty{};
        // Last revision issued per chunk position, surviving row removal:
        // a chunk re-dirtied after its ack continues from this revision
        // instead of restarting at 1, so a stale in-flight ack can never
        // clear the new edit (revision ABA). Cleared only on worldgen.
        Array<DirtyChunk> m_present_revision_history{};
        DigStats m_dig_stats{};
        // Bounded FIFO of accepted rectangles and brush bends. Only the front
        // work item has a live cursor; the erosion mask belongs to that wave.
        static constexpr std::size_t kMaxPendingDigs = 256u;
        static constexpr u32 kMaxBrushBends = 128u;
        static constexpr u32 kErosionMaskEdge = 69u;
        static constexpr u32 kErosionMaskBytes = (kErosionMaskEdge * kErosionMaskEdge + 7u) / 8u;
        static_assert(kErosionMaskBytes == 596u);

        std::deque<TerrainWork> m_terrain_work{};
        std::optional<HeldBrush> m_held_brush{};
        std::optional<u64> m_stationary_erosion_tick{};
        std::unique_ptr<TerrainBrushHistory> m_brush_history{};
        TerrainBrushObservation m_brush_observation{};
        std::array<u8, kErosionMaskBytes> m_erosion_mask{};
        u64 m_terrain_work_sequence{}, m_stroke_highwater{}, m_terrain_progress{};
        u32 m_queued_bends{};
        bool m_checkpoint_draining{};

        std::optional<SlabTerrain> m_terrain_slab{};
        // Latest unacknowledged revision per native word/block. Repeated edits
        // coalesce at the mirror; a late receipt cannot erase a newer value.
        std::map<u32, u64> m_slab_dirty_words{}, m_slab_dirty_blocks{};
        Array<sim::ChunkPos> m_collider_interest{};

        PathCounts m_counts{};
        u32 m_errands{};
        physics::Scene m_scene{};
        physics::ChunkColliders m_colliders{};
        Array<AgentBody> m_bodies{};
        /// Slot-indexed row lookup for m_bodies (none_v = no body). Rebuilt
        /// wholesale by createAgentBodies/restoreBodies; extended in
        /// moveAgents when a new body row is appended. DERIVED state only:
        /// never snapshotted, never compared. Invariant: agents are never
        /// destroyed mid-run in this slice so rows are never removed; a
        /// future destroy path must rebuild the map.
        Array<u32> m_body_by_slot{};
        Array<AgentSummary> m_agents{};
        Array<AgentSummary> m_next_agents{};
        u64 m_agent_summary_revision{};

        // ------------------------------------------------------------------
        // resident authority and exact demand capture
        // ------------------------------------------------------------------

        enum class EMatterOperation : u8 {
            idle,
            prepare,
            attach,
            resume,
            tick,
            occupancy,
            cancel,
            edit,
            snapshot_begin,
            snapshot_poll,
            snapshot_end,
            terminal_discard
        };

        enum class EUpdatePhase : u8 {
            preflight,
            writer,
            pending,
            installed,
            terminal
        };

        enum class EUpdateMode : u8 {
            tick,
            edit_only
        };

        enum class EDeviceWork : u8 {
            solve,
            upload_only,
            append_in_place,
            no_gpu_work
        };

        struct WorldUpdateRecord {
            WorldUpdateTicket m_ticket{};
            MatterIdentity m_numerical_source{};
            u64 m_source_tick{};
            EUpdatePhase m_phase{EUpdatePhase::preflight};
            EUpdateMode m_mode{EUpdateMode::tick};
            EDeviceWork m_device_work{EDeviceWork::no_gpu_work};
            bool m_single_step{};
            bool m_paused_edit{};
            bool m_running_edit{};
            u64 m_terrain_prefix{};
        };

        WorldBoundary m_released_boundary{};
        u64 m_update_sequence{};
        u64 m_terrain_revision{1u};
        u64 m_last_coverage_revision{1u};
        u64 m_particle_epoch{};
        std::optional<WorldUpdateRecord> m_update{};

        struct DemandSnapshot {
            MatterState m_matter{};
            sim::MatterParticleState m_particles{};
        };

        enum class ESnapshotPhase : u8 {
            idle,
            begin,
            poll,
            reconstruct,
            end
        };

        std::optional<MatterState> m_matter{};
        std::optional<GridParticleGpuView> m_particle_view{};
        std::shared_ptr<const MatterPhysicalLedger> m_particle_ledger{};
        std::shared_ptr<DemandSnapshot> m_snapshot_work{};
        std::future<Expected<DemandSnapshot>> m_snapshot_task{};
        std::optional<DemandSnapshot> m_snapshot_ready{};
        Array<std::pair<sim::Entity, bool>> m_capture_awake{};
        std::optional<MatterRequest> m_matter_request{};
        Array<physics::BodyBoundarySnapshot> m_matter_bodies{};
        MatterRuntime *m_matter_runtime{};
        MatterRuntime *m_preparing_runtime{};
        // Injected generation/capture pool; its application owner outlives this
        // driver and every demand task. No worker callback borrows the driver.
        ParallelScheduler *m_snapshot_workers{};
        u64 m_snapshot_tick{};
        std::error_code m_snapshot_error{};
        std::error_code m_step_error{};
        std::error_code m_edit_rejection{};
        const char *m_step_stage{""};
        bool m_steps_bound{false};
        bool m_physics_ready{false};
        bool m_matter_pending{};
        bool m_coupling_open{};
        // Recoverable terrain-position verdict: matter is frozen at the last
        // committed epoch until a state mutation can change it.
        bool m_matter_stalled{};
        bool m_cpu_particles_current{true};
        bool m_capture_awake_valid{};
        // Irreversible admission latch; grouped with the existing byte-aligned state.
        bool m_matter_terminal{};
        bool m_stopping{};
        ESnapshotPhase m_snapshot_phase{ESnapshotPhase::idle};
        EMatterOperation m_matter_operation{EMatterOperation::idle};

    private:
        std::error_code initPhysics(const IContext *context = nullptr);

        [[nodiscard]] std::error_code initializeRuntime(
            const ColonyDriverDesc &desc, TimeSpan period, const sim::GenerationExecution *execution,
            const sim::Snapshot *restored = nullptr);

        void shutdownPhysics() noexcept;
        [[nodiscard]] std::error_code collectColliderInterest(std::vector<physics::ColliderChunkPos> &needed);
        [[nodiscard]] std::error_code prepareEdit(bool advance_build);
        [[nodiscard]] bool captureOwnerIdle() const noexcept;
        [[nodiscard]] Expected<BrushPoint> quantizeBrushPoint(TerrainBrushPoint point) const;
        [[nodiscard]] std::error_code enqueueBrush(BrushPoint point);
        [[nodiscard]] std::error_code refuseBrushSegment(
            std::errc error, u64 world, u64 stroke, u64 wave, TerrainBrushPoint from, TerrainBrushPoint to) noexcept;
        void closeTerrainStroke() noexcept;
        [[nodiscard]] std::optional<u16> serviceLampElement() const noexcept;
        void resetTerrainInput() noexcept;
        void commitTerrainWork(const EditCandidate &edit) noexcept;
        [[nodiscard]] bool protectedTerrain(sim::GlobalCellPos pos) const;
        [[nodiscard]] Expected<ECellEdit> applyCell(
            TerrainSlice &slice, sim::GlobalCellPos pos, sim::Cell expected_old, sim::Cell replacement,
            EBirthPolicy birth, u32 write_limit);
        void prepareBrushMicrosegment(BrushSegment &brush) const noexcept;
        [[nodiscard]] std::error_code selectErosionWave(TerrainSlice &slice, BrushSegment &brush, u32 visit_limit);
        [[nodiscard]] std::error_code consumeTerrainWork(TerrainSlice &slice, u32 visit_limit, u32 write_limit);
        [[nodiscard]] std::error_code planBuildEdits(TerrainSlice &slice);
        [[nodiscard]] std::error_code stageServiceWrites(EditCandidate &edit);
        [[nodiscard]] std::error_code prepareParticleTool();
        [[nodiscard]] std::error_code prepareEditColliders();
        [[nodiscard]] std::error_code describeTerrainEdit(EditCandidate &edit) const;
        [[nodiscard]] Expected<EGrowth> preflightGrowth(
            std::span<const SlabCellWrite> writes, std::span<const sim::GlobalCellPos> reserved_births = {});
        [[nodiscard]] Expected<EGrowth> ensureOccupancy();
        [[nodiscard]] Expected<bool> advanceOccupancyQuery(bool cancel = false);
        [[nodiscard]] matter::GpuOccupancySource occupancySource() const noexcept;
        void commitEditRevisions(const EditCandidate &candidate) noexcept;

        void commitDoorBinding_() noexcept;
        [[nodiscard]] std::error_code runHeldTicks();
        [[nodiscard]] std::error_code admitUpdate(EUpdateMode mode);
        [[nodiscard]] std::error_code sealUpdate();
        [[nodiscard]] std::error_code releaseUpdate();
        [[nodiscard]] std::error_code failUpdate(std::error_code error);
        [[nodiscard]] std::error_code finishTick();


        std::error_code spawnColonyAgents(const IContext *context = nullptr);

        std::error_code createAgentBodies(const IContext *context = nullptr);

        void refreshAgents();

        void moveAgents() noexcept;

        [[nodiscard]] std::error_code moveAgent(sim::Entity entity) noexcept;

        void stepPhysics();
        [[nodiscard]] Expected<bool> finishMatterPhysics();
        [[nodiscard]] Expected<std::optional<MatterCompletion>> advanceMatterRequest(
            MatterRuntime &runtime, EMatterOperation operation, std23::function_ref<Expected<MatterRequest>()> begin);

        void mirrorBodyStates() noexcept;

        [[nodiscard]] Expected<SlabTerrain> bakeTerrainSlab(const IContext *context = nullptr) const;
        [[nodiscard]] std::error_code refreshBlockColliders(std::span<const u32> changed_duals = {});
        [[nodiscard]] std::error_code applyTerrainWrites(const EditCandidate &edit);

        /// Rejects a build footprint whose cells hold a live matter particle.
        /// Uses the CPU inventory's native-cell bins only; no GPU readback.
        [[nodiscard]] std::error_code validateMatterClearance(const Footprint &print) const;

        [[nodiscard]] std::error_code wakeBodiesNearEdit(std::span<const sim::ChunkPos> touched) noexcept;

        void clearToolState() noexcept;

        /// Releases the recoverable stall after an admitted state mutation.
        void clearMatterStall();

    public:
        [[nodiscard]] Expected<bool> advancePrepareMatter(MatterRuntime &runtime);
        [[nodiscard]] Expected<bool> advanceAttachMatter(MatterRuntime &runtime);
        [[nodiscard]] Expected<bool> advanceResumeMatter(MatterRuntime &runtime);
        [[nodiscard]] Expected<bool> advanceDetachMatter();
        /// Terminal teardown only: abandons the joint tick after owned drain/discard.
        /// Confirmed operation/transport errors accumulate without undoing cleanup.
        /// Failure/absence of its matching cleanup acknowledgement retains owners.
        [[nodiscard]] Expected<bool> advanceTerminalDetachMatter(std::error_code &first_error);
        [[nodiscard]] bool matterServicePending() const noexcept;
        [[nodiscard]] bool matterAttachmentPending() const noexcept;
        [[nodiscard]] bool matterDeviceOwned() const noexcept;

        /// Preparation does not attach a device owner to a worker-owned driver.
        [[nodiscard]] std::error_code prepareMatter(MatterRuntime &runtime);
        [[nodiscard]] std::error_code attachMatter(MatterRuntime &runtime);
        [[nodiscard]] std::error_code resumeMatter(MatterRuntime &runtime);
        [[nodiscard]] std::error_code detachMatter();

        [[nodiscard]] bool matterAttached() const noexcept;
        [[nodiscard]] bool physicsPending() const noexcept;
        [[nodiscard]] bool admitsElapsed() const noexcept;

        /// Readable committed release. The initial install is not a release.
        [[nodiscard]] std::optional<WorldBoundary> releasedBoundary() const noexcept;
        /// Probe the readable initial or released offer identity without reporting busy.
        [[nodiscard]] std::optional<WorldBoundary> presentationBoundary() const noexcept;
        /// An uninstalled driver has no boundary; an unreadable installed world is busy.
        [[nodiscard]] Expected<std::optional<WorldBoundary>> captureBoundary() const;
        [[nodiscard]] std::shared_ptr<const SlabPublication> captureSlab(
            const WorldBoundary &boundary, bool initial) const;
        [[nodiscard]] bool captureSlabDelta(const WorldBoundary &boundary, SlabPublication &publication) const;
        void provisionSlabDelta(SlabPublication &publication) const;
        [[nodiscard]] bool slabDeltaFits(const SlabPublication &publication) const noexcept;
        void ackSlabRevision(u64 revision) noexcept;

        [[nodiscard]] u64 terrainRevision() const noexcept;
        [[nodiscard]] u64 lastCoverageRevision() const noexcept;
        [[nodiscard]] u64 particleEpoch() const noexcept;
        [[nodiscard]] u64 particleTicks() const noexcept {
            return m_particle_ticks;
        }

        [[nodiscard]] u32 heldSlices() const noexcept {
            return m_held_slices;
        }

        [[nodiscard]] bool rateLimited() const noexcept {
            return m_rate_limited or m_earned_limited;
        }

        [[nodiscard]] double deferredTicks() const noexcept;
        [[nodiscard]] TimeSpan nextTickDelay() const noexcept;

        [[nodiscard]] const OccupancyStats &occupancyStats() const noexcept;

        // Borrowed diagnostics for the released-state differential fixture.
        // Read only at an offer boundary, before admitting the next update.
        struct ReleasedStateForTest {
            const SlabTerrain &m_slab;
            const physics::ChunkColliders &m_colliders;
            const physics::Scene &m_scene;
            std::span<const sim::ChunkPos> m_collider_interest;
            const std::optional<matter::GpuOccupancyMap> &m_numerical;
            std::span<const u32> m_gas_words;
            u64 m_gas_token{};
        };

        [[nodiscard]] ReleasedStateForTest releasedStateForTest() const noexcept;

        /// A construction tail is waiting for its ordered admission. The host
        /// retains new edit deliveries without starting their retry budgets.
        [[nodiscard]] bool growthTailHeld() const noexcept;

        /// A rejected terrain-position certificate froze matter at the last
        /// committed epoch. Only a committed edit, regeneration, restore or an
        /// explicit tool action can change the verdict and release it.
        [[nodiscard]] bool matterStalled() const noexcept;
        /// Consecutive recoverable rejections in the current frozen interval.
        [[nodiscard]] u32 matterStallCount() const noexcept;
        [[nodiscard]] const MatterState *matterState() const noexcept;

        /// Diagnostic-only view of the live GPU row state. Unlike matterState()
        /// this does not require the CPU reconstruction snapshot to be current;
        /// the rows are the exact state the renderer last received.
        [[nodiscard]] const MatterState *liveMatterState() const noexcept {
            return m_matter ? &*m_matter : nullptr;
        }
        [[nodiscard]] std::optional<GridParticleGpuView> particleView() const noexcept;
        [[nodiscard]] std::shared_ptr<const MatterPhysicalLedger> particlePhysicalLedger() const noexcept;
        /// Game adapter binds the acknowledged presentation bundle to the
        /// existing value view; numerical ownership and epoch do not change.
        void bindParticlePresentation(GridWorldIdentity world) noexcept;
        [[nodiscard]] bool particleSnapshotCurrent() const noexcept;
        [[nodiscard]] u64 particleSnapshotTick() const noexcept;
        /// Freezes the current joint tick until its owning readback has been
        /// reconstructed and validated on the injected existing worker pool.
        /// An explicitly supplied pool must outlive this driver and its tasks.
        [[nodiscard]] Expected<bool> advanceMatterSnapshot(ParallelScheduler *workers = nullptr);

        /// Current owned columns, or explicit unavailable after resident evolution.
        /// A never-attached owner initializes from its exact physical ledger.
        [[nodiscard]] Expected<MatterState> captureMatterState() const;

        /// Consumes only the copied expected coverage-deferral notice.
        [[nodiscard]] std::error_code takeEditRejection() noexcept;

        /// Adopts a complete generated owner at this driver's stable address.
        /// Prepared sessions start one controlled actor at the validated start.
        [[nodiscard]] std::error_code initPrepared(
            const ColonyDriverDesc &desc, PreparedWorld world, const sim::GenerationExecution *execution = nullptr);
        /// Initializes an unpublished checkpoint candidate without spawning actors.
        [[nodiscard]] std::error_code initRestored(
            const ColonyDriverDesc &desc, PreparedWorld world, const sim::Snapshot &snapshot,
            const sim::MatterParticleSnapshot &particles, MatterState matter, u64 tick, bool initial_matter_valid,
            std::optional<sim::Entity> controlled, const sim::GenerationExecution *execution = nullptr,
            const std::optional<ServiceCheckpointState> &service = {});
        [[nodiscard]] Expected<sim::Snapshot> captureFullWithBodies(const IContext *context = nullptr) const;
        [[nodiscard]] Expected<bool> advanceCheckpointBoundary();
        [[nodiscard]] std::optional<ServiceCheckpointState> captureServiceCheckpoint() const noexcept;
        [[nodiscard]] u32 tickHz() const noexcept;
        [[nodiscard]] bool captureReady() const noexcept;
        [[nodiscard]] const PreparedWorld *preparedWorld() const noexcept;
        [[nodiscard]] bool initialMatterBaselineValid() const noexcept;
        [[nodiscard]] Expected<sim::MatterParticleSnapshot> captureParticles() const;
        [[nodiscard]] Expected<std::span<const sim::MatterParticle>> particleChunk(sim::ChunkPos position) const;
        [[nodiscard]] u32 particleCount() const noexcept;
        // Borrowed immutable catalog; absent for explicit numeric fixtures.
        [[nodiscard]] const ContentCatalog *contentCatalog() const noexcept;
        [[nodiscard]] u16 boundaryMaterial() const noexcept;
        [[nodiscard]] u32 cellsPerMetre() const noexcept;
        // Exactly grid().edge() column-centre heights. False denotes a numeric fixture
        // or closed world and leaves the caller's output untouched.
        [[nodiscard]] bool sampleSurfaceHeights(std::span<float> heights) const noexcept;
        [[nodiscard]] double referenceThicknessMetres() const noexcept;
        [[nodiscard]] std::string_view profileKey() const noexcept;

        [[nodiscard]] bool editPending() const noexcept;

        // bounded service-bay publication (door wrappers preserve their existing semantics):
        [[nodiscard]] Expected<bool> prepareServiceDoorSnapshot();
        [[nodiscard]] std::error_code releaseServiceDoorSnapshot();
        [[nodiscard]] Expected<u64> requestServiceDoor(bool closed, u64 expected_revision);
        [[nodiscard]] Expected<u64> requestServiceLamp(bool enabled, u64 expected_revision);
        [[nodiscard]] Expected<u64> requestServiceLampPosition(EServiceLampPosition position, u64 expected_revision);
        [[nodiscard]] Expected<bool> advanceServiceDoor(u64 revision);
        [[nodiscard]] Expected<bool> cancelServiceDoor(u64 revision);
        [[nodiscard]] std::error_code finishServiceDoor(u64 revision);

        [[nodiscard]] const std::optional<ServiceDoorPublication> &serviceDoorPublication() const noexcept {
            return m_service_door;
        }

        [[nodiscard]] u64 lightingRevision() const noexcept {
            return m_lighting_revision;
        }

        [[nodiscard]] bool serviceDoorClosed() const noexcept {
            return m_service_door_closed;
        }

        [[nodiscard]] EServiceLampPosition serviceLampPosition() const noexcept {
            return m_service_lamp_position;
        }

        [[nodiscard]] bool serviceLampEnabled() const noexcept {
            return m_service_lamp_enabled;
        }

        [[nodiscard]] std::error_code shutdown();

        /// Advances at most five fixed ticks; excess whole slices are deferred.
        /// A completed Matter tick resumes the next held slice in the same call,
        /// so a caller that polls once per frame keeps one tick in flight instead
        /// of paying a second frame per slice.
        [[nodiscard]] std::error_code update(TimeSpan elapsed);

        void setPaused(bool paused) noexcept;

        void togglePaused() noexcept;

        [[nodiscard]] std::error_code assignControl(std::optional<sim::Entity> entity);
        [[nodiscard]] std::optional<sim::Entity> controlledEntity() const noexcept;
        [[nodiscard]] std::error_code setPlayerCommand(PlayerCommand command) noexcept;
        void clearPlayerCommand() noexcept;

        /// Only valid while initialized and paused; runs exactly one tick.
        [[nodiscard]] std::error_code stepOne();

        /// Accepts real-time multipliers 1 through 4.
        /// Preserve the elapsed interval before a menu change at the old rate.
        [[nodiscard]] std::error_code setSpeed(u32 speed, TimeSpan previous_elapsed = {}) noexcept;

        [[nodiscard]] const sim::ChunkGrid &grid() const noexcept;

        /// Mutable grid for the explicit edit functions below; all edits
        /// must flow through them so presentation and search invalidation
        /// stay coherent.
        [[nodiscard]] sim::ChunkGrid &grid() noexcept;

        [[nodiscard]] u64 seed() const noexcept;

        /// Monotonic world generation: every successful init/regenerate
        /// advances it. Identity for ack matching — never the user seed.
        [[nodiscard]] u64 worldGeneration() const noexcept;

        [[nodiscard]] u64 tickCount() const noexcept;

        [[nodiscard]] double simMs() const noexcept;

        [[nodiscard]] bool paused() const noexcept;

        [[nodiscard]] u32 speed() const noexcept;

        [[nodiscard]] sim::Registry &registry() noexcept;

        [[nodiscard]] const sim::Registry &registry() const noexcept;

        /// Failing system of the last sticky step error ("" when clean).
        [[nodiscard]] const char *stepStage() const noexcept {
            return m_step_stage;
        }


        /// Cached counters from the last committed tick or edit (panel-safe).
        [[nodiscard]] PathCounts pathCounts() const noexcept;

        /// Live (incomplete) errands at the last committed tick or edit.
        [[nodiscard]] u32 errandCount() const noexcept;

        /// Validates and records a wall/floor/ladder placement as a
        /// progressive errand; cells apply through the `build` step.
        [[nodiscard]] Expected<sim::Entity> buildWall(const Footprint &print);

        /// Validates and records a raw-cell lamp placement: every cell takes
        /// the world's authored `showcase_amber_lamp` material. Missing lamp
        /// content is a non-retryable rejection.
        [[nodiscard]] Expected<sim::Entity> buildLamp(const Footprint &print);

        /// Records a rectangular demolition (writes vacuum) as an errand.
        [[nodiscard]] Expected<sim::Entity> demolish(sim::GlobalCellPos min, u32 width, u32 height);

        /// Records a durable path request served by the `pathfind` step.
        [[nodiscard]] Expected<sim::Entity> requestPath(sim::GlobalCellPos from, sim::GlobalCellPos to, u32 caps);

        /// A zero acceleration clears the current brush even before initialization.
        [[nodiscard]] std::error_code setRadialForce(RadialForce force);

        void setParticleTuning(const ParticleTuning tuning) noexcept {
            m_particle_tuning = tuning;
        }

        /// Admits one discrete inventory edit, including while simulation is paused.
        [[nodiscard]] std::error_code requestParticleTool(ParticleToolCommand command);

        /// Records a rectangular dig intent served by the `tool` step on the
        /// next committed tick, stepOne, or paused update; the latest intent
        /// wins. Never routes through demolish errands; UI/smoke call this only.
        [[nodiscard]] std::error_code requestDig(sim::GlobalCellPos min, u32 width, u32 height);

        /// A press enqueues a disc. Stroke IDs are nonzero and increasing per
        /// incarnation. Appends use the captured tool/radius and last accepted pick.
        [[nodiscard]] std::error_code beginTerrainStroke(const TerrainStrokeCommand &command);
        [[nodiscard]] std::error_code appendTerrainStroke(u64 world, u64 stroke, TerrainBrushPoint point);

        /// Release also handles focus loss and popup capture. Cancel discards
        /// the named stroke's queued tail; a sealed slice still settles.
        /// Stale input cannot close a new hold.
        void releaseTerrainStroke(u64 world, u64 stroke) noexcept;
        void cancelTerrainStroke(u64 world, u64 stroke) noexcept;
        [[nodiscard]] TerrainBrushObservation terrainBrushObservation() const noexcept;

        /// Exercise-only, driver-lane API. Enable before submitting input.
        /// Changing capture mode requires idle input and no in-flight writer.
        /// World reset and disabling discard the retained history.
        /// The view is borrowed until the next driver mutation or destruction.
        [[nodiscard]] std::error_code setTerrainBrushHistoryEnabled(bool enabled);
        [[nodiscard]] TerrainBrushHistoryView terrainBrushHistory() const noexcept;

        /// Total dug cells cached from applied intents (panel-safe).
        [[nodiscard]] u32 digTotal() const noexcept;

        /// Chunks touched by the most recent edit, for the overlay (panel-safe).
        [[nodiscard]] std::span<const sim::ChunkPos> lastEditChunks() const noexcept;

        /// Complete pending presentation-dirty set, accumulated across every
        /// edit since the last acknowledgement (panel-safe). Each awaited
        /// row carries the edit revision at the time the entry was last
        /// bumped — so revision-aware ackPresentChunks can clear only the
        /// matching generation: a re-edit to the same chunk after capture
        /// (same chunk, newer revision) is distinct and stays pending.
        /// Capture reads this — not lastEditChunks, which reports only the
        /// most recent edit — so a multi-edit frame snapshots every touched
        /// chunk.
        [[nodiscard]] std::span<const DirtyChunk> presentEditsCapture() const noexcept;

        /// Pushes edit-touched chunks into presentation (`markChunkChanged`).
        /// Call after `update`/`stepOne` and before the translator submit.
        /// Drains the presentation set only; collider sets drain in
        /// stepPhysics, never here.
        [[nodiscard]] std::error_code presentEdits(ColonyTranslator &translator) noexcept;

        /// Removes exactly the listed chunks from the pending
        /// presentation-dirty set, matching the captured revision per
        /// chunk: a re-edit to the same chunk after capture is a different
        /// generation and keeps its current entry (never cleared by a
        /// stale ack). Consumption acknowledges only what it presented;
        /// dirt that arrived after capture stays pending for the next
        /// frame.
        void ackPresentChunks(std::span<const DirtyChunk> acked) noexcept;
        void ackPresentChunks(std::span<const u32> ids, std::span<const u64> revisions) noexcept;

        /// Cached per-agent rows from the last committed tick (panel-safe).
        [[nodiscard]] std::span<const AgentSummary> agentSummaries() const noexcept;
        [[nodiscard]] u64 agentSummaryRevision() const noexcept {
            return m_agent_summary_revision;
        }

        /// Rebuilds transient bodies from current components in slot order
        /// (after an external registry restore). Colliders rematerialize.
        [[nodiscard]] std::error_code restoreBodies();

        /// Replay readiness after an external grid+registry restore: rebuilds
        /// static colliders over the snapshot deltas plus the agent
        /// neighbourhood, synchronously with no budget remainder.
        [[nodiscard]] std::error_code rebuildReplayColliders(const sim::Snapshot &snapshot);

        /// Writes live body states into components, captures, and patches
        /// awake flags + replay ticks (mirror of the sim test precedent).
        [[nodiscard]] sim::Snapshot snapshotWithBodies();

        /// Collider chains over a chunk (smoke evidence).
        [[nodiscard]] std::size_t chainCount(sim::ChunkPos pos) const noexcept;
    };
}
