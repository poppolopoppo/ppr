module;
#include "pP/Macros.h"
export module engine.app:renderer.world_lighting_pass;

import :renderer.frame_fence;
import :renderer.types;
import :renderer.world_lighting;
import :scene.camera;

import engine.core;
import engine.math;
import engine.rhi;
import engine.shader;
import std;

export namespace pP {
    PPR_DECLARE_LOG_CATEGORY(WorldLighting)

    // ------------------------------------------------------------------
    // owned world-lighting owner values
    // ------------------------------------------------------------------

    // Select once per cold world; a live mode change is not admitted.
    enum class EWorldLightingTransport : u8 {
        radiance_cascades,
        scalar_hrc_pilot
    };

    inline constexpr config::EnumDomain<EWorldLightingTransport, 2u> world_lighting_transport_domain{{
        config::EnumEntry<EWorldLightingTransport>{EWorldLightingTransport::radiance_cascades, "rc"},
        config::EnumEntry<EWorldLightingTransport>{EWorldLightingTransport::scalar_hrc_pilot, "hrc"},
    }};

    // One accepted lighting attempt's input values. The projection is
    // camera-free and time-independent; the transport stage consumes the
    // selected sky hour. m_active_elapsed is the application's cumulative
    // active presentation time at this attempt, injected at the existing frame
    // boundary. Suspended/minimized intervals are excluded by the caller. The
    // pass commits this baseline only on accepted submission, so dropped
    // attempts contribute their elapsed active time to the next accepted
    // lighting update. The application supplies the retained `-1..23` sky
    // selection; `-1` is the black boundary sky and `0..23` rotate it.
    struct WorldLightingFrame {
        TimeSpan m_active_elapsed{};
        i32 m_sky_hour{-1};
        EWorldLightingTransport m_transport{EWorldLightingTransport::radiance_cascades};
        // Native-cell physical size in metres. HRC media use it to convert
        // authored sigma-per-metre into inverse native-cell extinction.
        float m_cell_size_m{1.0f};
        // Scalar bridge arm: 0 = four-quadrant DC + first harmonic, 1 = eight
        // sector CH4 projection. Production ships arm 1; arm 0 remains the
        // selectable control for the rendered/timed comparison.
        u32 m_bridge_arm{1u};
    };

    // ------------------------------------------------------------------
    // retained inspection views
    // ------------------------------------------------------------------

    // The completed application has one lighting/reconstruction pipeline.
    // These views inspect its published data; they never select an alternative
    // lighting algorithm. Values are the retained configuration domain, and
    // unknown values are configuration errors.
    enum class ELightingDiagnostic : u8 {
        off,
        probes,
        source,
        occupancy,
        jump,
        cascade,
    };

    inline constexpr config::EnumDomain<ELightingDiagnostic, 6u> lighting_diagnostic_domain{{
        config::EnumEntry<ELightingDiagnostic>{ELightingDiagnostic::off, "off"},
        config::EnumEntry<ELightingDiagnostic>{ELightingDiagnostic::probes, "probes"},
        config::EnumEntry<ELightingDiagnostic>{ELightingDiagnostic::source, "source"},
        config::EnumEntry<ELightingDiagnostic>{ELightingDiagnostic::occupancy, "occupancy"},
        config::EnumEntry<ELightingDiagnostic>{ELightingDiagnostic::jump, "jump"},
        config::EnumEntry<ELightingDiagnostic>{ELightingDiagnostic::cascade, "cascade"},
    }};

    // One inspection selection. m_cascade is an inspection-only atlas level in
    // L1..L5; it never changes the allocated/updated cascade count.
    struct LightingInspectionSettings {
        ELightingDiagnostic m_diagnostic{ELightingDiagnostic::off};
        u32 m_cascade{1u};
    };

    [[nodiscard]] std::error_code validateLightingInspectionSettings(
        const LightingInspectionSettings &settings) noexcept;

    // ------------------------------------------------------------------
    // numeric status records
    // ------------------------------------------------------------------
    // Byte-identical to assets/shaders/numeric_status.slang. One record per
    // numeric-producing dispatch/draw in its in-flight attempt's status buffer.
    // UINT32_MAX means "no failure"; the engine never writes a failure through
    // a compound payload or a nondeterministic first-error-thread choice.
    inline constexpr u32 kNumericStatusWords = 8u;
    // Four projection records (clear/keys/rows/cells), three transport records
    // (source preparation, terminal L5, lower cascades) and fine reconstruction.
    inline constexpr u32 kNumericStatusRecords = 8u;
    inline constexpr u32 kNoNumericIndex = 0xffff'ffffu;

    // Fixed numeric-stage order shared by the GPU records and the CPU ticket.
    inline constexpr u32 kNumericStageClearWinners = 0u;
    inline constexpr u32 kNumericStageReduceKeys = 1u;
    inline constexpr u32 kNumericStageReduceRows = 2u;
    inline constexpr u32 kNumericStageResolveCells = 3u;
    inline constexpr u32 kNumericStageSource = 4u;
    inline constexpr u32 kNumericStageTerminal = 5u;
    inline constexpr u32 kNumericStageCascade = 6u;
    inline constexpr u32 kNumericStageFine = 7u;

    struct NumericStatusRecord {
        u32 m_invalid_index{kNoNumericIndex};
        u32 m_range_index{kNoNumericIndex};
        u32 m_reserved[6]{};
    };

    static_assert(sizeof(NumericStatusRecord) == 32u and alignof(NumericStatusRecord) == 4u);
    static_assert(
        PPR_OFFSETOF(NumericStatusRecord, m_invalid_index) == 0u and
        PPR_OFFSETOF(NumericStatusRecord, m_range_index) == 4u and
        PPR_OFFSETOF(NumericStatusRecord, m_reserved) == 8u);
    static_assert(std::is_standard_layout_v<NumericStatusRecord> and std::is_trivially_copyable_v<NumericStatusRecord>);

    class WorldLightingPass {
    public:
        // Native projection domain: one resolved u32 per cell, row-major. Three
        // scratch grids back the reduction: the ordered key, the stable-ID row
        // rank and the Q16 physical-fill accumulation, one 4 MiB grid each.
        static constexpr u32 kWorldEdge{1024u};
        static constexpr u32 kCellCount{kWorldEdge * kWorldEdge};
        static constexpr u32 kResolvedCellBytes{kCellCount * sizeof(u32)};
        static constexpr u32 kScratchGridCount{3u};
        static constexpr u32 kScratchGridBytes{kResolvedCellBytes};

        // Full-domain acceleration: three visibility levels in one structured
        // uint2 buffer (stride 8) and one R8_UINT jump texel per native cell.
        static constexpr u32 kVisibilityRecordCount{lighting::kVisibilityRecordCount};
        static constexpr u64 kVisibilityBufferBytes{lighting::kVisibilityBufferBytes};
        static constexpr u32 kTransportEntryCount{2u};

        // Coarse cascade transport: one persistent 40 MiB interval store, one
        // 4 MiB RGB9E5 source cache and two 8 MiB fine CH fields.
        static constexpr u32 kCascadeLevels{lighting::kCascadeLevels};
        static constexpr u32 kCascadeRecordCount{lighting::kCascadeRecordCount};
        static constexpr u64 kCascadeBufferBytes{lighting::kCascadeBufferBytes};
        static constexpr u32 kSourceCellBytes{lighting::kSourceCellBytes};
        static constexpr u32 kFineCHEdge{lighting::kFineCHEdge};
        static constexpr u32 kFineCHRecordCount{lighting::kFineCHRecordCount};

        // Pilot-only owner-authorized allowance for the RHI's retained
        // descriptor and bindless pools. The backend exposes descriptor counts
        // but not their backing bytes; the observed inventory is two pools.
        // This is a bounded pilot risk, not a production accounting result.
        static constexpr u64 kHrcSharedBindingAllowanceBytes{2u * 1024u * 1024u};
        static constexpr u64 kFineCHBytes{lighting::kFineCHBytes};
        static constexpr u32 kCascadeEntryCount{3u};
        static constexpr u32 kFineEntryCount{1u};
        static constexpr u32 kFineDispatchThreads{8u};
        // One pipeline per scalar-HRC stage. Sharing one entry point forced every
        // dispatch to reserve the tracer's registers.
        static constexpr u32 kHrcEntryCount{9u};
        // Scalar-HRC pyramid top level. Levels 0..kHrcTop exist; the trace runs
        // on 0-1, the upsweep on 2..kHrcTop and the down-sweep on kHrcTop-1..0.
        static constexpr u32 kHrcTop{9u};
        // Timestamp pair order inside one accepted attempt: source, trace L0,
        // trace L1, upsweep L2..kHrcTop, sky, down kHrcTop-1..L0, draw,
        // accumulate, filter, bridge.
        static constexpr u32 kHrcTimingSource{0u};
        static constexpr u32 kHrcTimingTraceFirst{1u};
        static constexpr u32 kHrcTimingUpsweepFirst{3u};
        static constexpr u32 kHrcTimingSky{kHrcTimingUpsweepFirst + kHrcTop - 1u};
        static constexpr u32 kHrcTimingDownFirst{kHrcTimingSky + 1u};
        static constexpr u32 kHrcTimingDraw{kHrcTimingDownFirst + kHrcTop};
        static constexpr u32 kHrcTimingAccumulate{kHrcTimingDraw + 1u};
        static constexpr u32 kHrcTimingFilter{kHrcTimingAccumulate + 1u};
        static constexpr u32 kHrcTimingBridge{kHrcTimingFilter + 1u};
        static constexpr u32 kHrcTimingOctants{kHrcTimingBridge + 1u};
        static constexpr u32 kHrcTimingPairCount{kHrcTimingOctants + 1u};

        // Retained inspection: one fullscreen diagnostic draw in the C stage.
        // The cascade selection is an atlas level, never an active count.
        static constexpr u32 kInspectionCascadeLevels{lighting::kCascadeLevels};
        static constexpr u32 kInspectionCascadeMin{1u};
        static constexpr u32 kInspectionCascadeMax{kInspectionCascadeLevels};

        // Fixed projection dispatch order. The status record index is the
        // numeric stage constant, not this count: the transport and fine stages
        // own the additional records.
        static constexpr u32 kNumericDispatchCount{4u};
        static constexpr u32 kStatusRingSize{kFrameRingSlots};
        static constexpr u32 kStatusAttemptBytes{kNumericStatusRecords * sizeof(NumericStatusRecord)};
        static_assert(kNumericDispatchCount == 4u);
        static_assert(
            kNumericDispatchCount == kNumericStageResolveCells + 1u and
            kNumericStatusRecords == kNumericStageFine + 1u);
        static_assert(kFineCHEdge * kFineCHEdge == kFineCHRecordCount);

        WorldLightingPass() = default;
        WorldLightingPass(const WorldLightingPass &) = delete;
        WorldLightingPass &operator=(const WorldLightingPass &) = delete;
        ~WorldLightingPass();

        // Loads the projection, acceleration, source, cascade and fine
        // reconstruction shader entries and creates their compute pipelines.
        // Idempotent for one device/shader generation.
        [[nodiscard]] std::error_code initialize(IShaderService &shaders, const std::filesystem::path &root);

        // Retains the exact input owners for this attempt, allocates the
        // world's resolved cells, and encodes clearWinners, reduceKeys,
        // reduceRows, resolveCells, the full-domain acceleration rebuild, the
        // intrinsic source, the scheduled L5-L1 cascade transport and then the
        // fine CH reconstruction in that order. Ring exhaustion is ordinary
        // non-admission: no pending status slot is overwritten. A second prepare
        // before the armed attempt is submitted or discarded is rejected
        // (operation_not_permitted) without touching that attempt.
        [[nodiscard]] std::error_code prepare(
            const PreRenderContext &context, const lighting::WorldLightingInputs &inputs,
            const WorldLightingFrame &frame);

        // Binds the current resolved cells, fine CH, source-material palette,
        // thermal table and numeric status for material and inspection shaders.
        // The source/thermal owners persist after a consumed attempt ticket.
        // The cursor names are owner-private.
        [[nodiscard]] std::error_code bind(rhi::ShaderCursor &cursor) const;

        // Binds the current fine CH field alone. The background receiver root
        // carries no material/source/thermal resources, so it must not call the
        // full `bind`. Fails closed unless this attempt's reconstruction is
        // armed; binding errors propagate.
        [[nodiscard]] std::error_code bindFineCH(rhi::ShaderCursor &cursor) const;

        // Binds the committed resolved-cell word alone. The particle-density
        // composite root reads that one publication field for its authoritative
        // opaque-terrain exclusion and carries no material/source/thermal
        // resources, so it must not call the full `bind`. Same attempt authority
        // and fail-closed contract as `bindFineCH`.
        [[nodiscard]] std::error_code bindResolvedCells(rhi::ShaderCursor &cursor) const;

        // Binds the committed per-native-cell grids: the winner grid that decides
        // categorical base retirement (plan §3) and particle occlusion, and the
        // Q16 physical-fill accumulation the particle prepare pass's fused
        // orientation target reads. Both come from this attempt's scratch. Each is
        // bound only when the root declares it; a program that declares neither
        // succeeds without a binding. The reader follows the projection in the
        // same submission, so the projection writes are ordered before these reads,
        // and both grids belong to the same attempt (the fill accumulates in the
        // key reduction, the winner in the row reduction). Fails closed with
        // resource_unavailable_try_again unless this submission's projection
        // attempt is armed; a stale or unavailable attempt is rejected instead of
        // binding last attempt's grids. `ownership_bound` reports whether every
        // field the root declared was actually bound, so the caller derives its
        // availability bit from the real binding outcome and can never authorize
        // a read of a fallback grid.
        [[nodiscard]] std::error_code bindTerrainOwnership(rhi::ShaderCursor &cursor, bool &ownership_bound) const;

        // True when this submission's armed projection attempt owns the scratch
        // winner grid, so terrain may retire particle-owned cells from it. A held
        // publication serves the last accepted attempt's scratch instead: no new
        // attempt runs, and the retained renderer-owned winners stay valid.
        [[nodiscard]] bool ownershipAvailable() const noexcept {
            return m_resources and
                   m_resources->m_scratch[1u] and
                   m_resources->m_resolved and
                   (m_resources->m_held or
                       (m_resources->m_armed and m_resources->m_status[m_resources->m_attempt_slot].m_pending));
        }

        // Read-only C-stage inspection overlay. Draws the retained view selected
        // by `settings` from this pass's published data with the captured camera;
        // it writes no world, CH, cascade, source or history state. The caller
        // extends this pass's reader fences with the accepted submission through
        // notifyReadSubmitted. Off is a no-op. Invalid selections, a non-finite
        // or non-positive `cells_per_metre`, or a world with no published data
        // fail closed (invalid_argument / not_connected).
        [[nodiscard]] std::error_code renderInspection(
            const DrawContext &context, const CameraSnapshot &camera, const LightingInspectionSettings &settings,
            float cells_per_metre);

        // Normal availability query for production branching. True once the
        // world's resolved-cell/CH storage exists.
        [[nodiscard]] bool hasPublishedCells() const noexcept {
            return m_resources and m_resources->m_resolved and acceptedFineCH_() != nullptr;
        }

        // True when this attempt's fine CH reconstruction is armed for readers
        // in the current submission. Background receivers use it to decide
        // whether to sample the field or keep the authored unlit fallback. A held
        // publication keeps the last accepted field scorable.
        [[nodiscard]] bool currentFineCHAvailable() const noexcept {
            return m_resources and
                   publishedFineCH_() != nullptr and
                   (m_resources->m_held or
                       (m_resources->m_armed and m_resources->m_status[m_resources->m_attempt_slot].m_pending));
        }

        // True when the current attempt actually submitted the published data
        // an inspection overlay would decode. A world whose stage A did not arm
        // lighting this frame has no matching state to stamp. A held publication
        // keeps the last accepted attempt's overlay inputs available.
        [[nodiscard]] bool inspectionAvailable() const noexcept;

        // Serves the last accepted attempt's outputs (resolved cells, fill,
        // best_row/ownership, source, cascades and fine CH) for this submission
        // without starting a projection/source/cascade attempt. A held particle
        // publication uses this so transport stays stable instead of alternating
        // between zero-particle and particle frames. Reads no solver row: every
        // resource is renderer-owned and was accepted earlier. Returns false when
        // nothing has been accepted yet (no retained output to serve).
        [[nodiscard]] bool holdAcceptedAttempt() noexcept;

        // True while this submission serves the held last-accepted attempt.
        [[nodiscard]] bool heldAttempt() const noexcept {
            return m_resources and m_resources->m_held;
        }

        // Per-frame reset: the hold lasts exactly one submission and must not
        // leak into a frame that prepares or skips lighting entirely.
        void clearHeldAttempt() noexcept {
            if (m_resources) {
                m_resources->m_held = false;
            }
        }

        // Encodes the stage-end copy of this attempt's status records into its
        // completion-fenced readback storage. Called in the same submission
        // after the prepared dispatches.
        [[nodiscard]] std::error_code finalize(const PreRenderContext &context);

        // Accepted submission: the attempt's write and status-copy fences.
        void notifySubmitted(FenceCompletionValue value) noexcept;
        // Stage-C diagnostic readers extend the attempt's retention.
        void notifyReadSubmitted(FenceCompletionValue value) noexcept;

        // Definitely-unsubmitted attempts release their slot; a submission
        // whose completion is unknown stays quarantined (never released).
        void discardUnsubmitted() noexcept;

        // Inspects every attempt whose submission completed at or below
        // `completed`. A completed failure stops further admission by returning
        // result_out_of_range (representational overflow) or
        // state_not_recoverable (invalid GPU arithmetic/state) after recording
        // category/index/frame diagnostics.
        [[nodiscard]] std::error_code collectCompleted(FenceCompletionValue completed);

        // Teardown: drains and inspects outstanding tickets. A pending or
        // failed attempt is reported instead of a successful teardown.
        [[nodiscard]] std::error_code shutdown();
        void notifyDeviceLost() noexcept;

        // ------------------------------------------------------------------
        // tests-only observations
        // ------------------------------------------------------------------

        [[nodiscard]] rhi::IBuffer *resolvedCellsForTest() const noexcept;
        // Current-attempt ownership predicate the terrain binder uses. Lets the
        // fixture assert the availability state directly instead of inferring it.
        [[nodiscard]] bool ownershipAvailableForTest() const noexcept {
            return ownershipAvailable();
        }
        // Q16 physical-fill accumulation of the last submitted projection, one
        // word per native cell. The transport source reads it; tests observe it
        // directly instead of inferring the sum from a source magnitude.
        [[nodiscard]] rhi::IBuffer *fillCellsForTest() const noexcept;
        // Current attempt slot's visibility masks and jump table. They are
        // allocated per slot, so a snapshot stays readable after a later
        // attempt selects another slot.
        [[nodiscard]] rhi::IBuffer *accelerationVisibilityForTest() const noexcept;
        [[nodiscard]] rhi::ITexture *accelerationJumpForTest() const noexcept;
        // Mapped fixed-record status readback of the last armed attempt, or
        // empty when no attempt was armed. Used to observe minima and inject
        // faults.
        [[nodiscard]] std::span<u32> pendingStatusWordsForTest() noexcept;
        [[nodiscard]] bool statusSlotPendingForTest(u32 slot) const noexcept;
        [[nodiscard]] bool statusSlotSubmittedForTest(u32 slot) const noexcept;
        // Persistent coarse cascades (5x1,048,576 uint2), the RGB9E5 source
        // cache and the accepted fine CH field.
        [[nodiscard]] rhi::IBuffer *cascadeIntervalsForTest() const noexcept;
        [[nodiscard]] rhi::IBuffer *sourceCellsForTest() const noexcept;
        [[nodiscard]] rhi::IBuffer *fineCHForTest() const noexcept;
        // Accepted lighting-frame index this world is currently on. The seam
        // exercises schedule identity far beyond 2^32 and counter exhaustion.
        [[nodiscard]] u64 acceptedFrameForTest() const noexcept;
        void setAcceptedFrameForTest(u64 frame) noexcept;
        // Last validated prepare sky selection, independent of submission.
        [[nodiscard]] i32 lastPreparedSkyHourForTest() const noexcept;

        struct ScalarSample {
            rhi::IBuffer *m_field{};
            u64 m_world_generation{};
            u64 m_accepted_attempt{};
        };

        // One timestamp pair per scalar stage/level, grouped for display.
        static constexpr u32 kHrcStageGroupCount{9u};

        struct HrcGpuTiming {
            u64 m_submission{};
            float m_milliseconds{};
            // Source, trace L0-L1, upsweep L2-L9, sky, down L8-L0, draw,
            // accumulate, filter, bridge.
            std::array<float, kHrcStageGroupCount> m_stages{};
            // Per-pair values in submission order: source, trace L0/L1,
            // upsweep L2..L9, sky, down L8..L0, draw, accumulate, filter, bridge.
            std::array<float, kHrcTimingPairCount> m_pairs{};
        };

        [[nodiscard]] ScalarSample scalarForTest() const noexcept;
        // Published four-bin HRC field, for the representation capture.
        [[nodiscard]] rhi::IBuffer *hrcBinsForTest() const noexcept;
        [[nodiscard]] rhi::IBuffer *hrcOctantBinsForTest() const noexcept;
        [[nodiscard]] rhi::IBuffer *hrcL6RadianceForTest() const noexcept;
        // True when the published fine field is the four-bin HRC representation
        // rather than the RC circular-harmonic field.
        [[nodiscard]] bool usesFineBins() const noexcept;
        [[nodiscard]] std::optional<HrcGpuTiming> lastHrcGpuTiming() const noexcept;

    private:
        // ------------------------------------------------------------------
        // projection ownership
        // ------------------------------------------------------------------

        struct ProjectionProgram {
            rhi::ComPtr<rhi::IShaderProgram> m_program{};
            rhi::ComPtr<rhi::IComputePipeline> m_pipeline{};
        };

        // One surface-targeted fullscreen program. The pipeline is keyed by the
        // surface signature; a signature change defers the previous pipeline
        // until the submission that used it completed.
        struct InspectionProgram {
            rhi::ComPtr<rhi::IShaderProgram> m_program{};
            rhi::ComPtr<rhi::IRenderPipeline> m_pipeline{};
            std::optional<RenderPipelineKey> m_key{};
            FenceCompletionValue m_last_use{kFenceValueNone};
        };

        // One in-flight attempt's status storage and exact input owners. The
        // slot is reusable only after its submission completed AND collection
        // consumed it; m_pending is that single occupancy fact.
        struct ProjectionStatusSlot {
            rhi::ComPtr<rhi::IBuffer> m_status{};
            rhi::ComPtr<rhi::IBuffer> m_readback{};
            // Per-slot acceleration storage. A slot is reused only after its
            // submission (and any read) completed, so the previous trace readers
            // precede these next writers without a host wait.
            rhi::ComPtr<rhi::IBuffer> m_visibility{};
            rhi::ComPtr<rhi::ITexture> m_jump{};
            rhi::ComPtr<rhi::IQueryPool> m_hrc_timing{};
            lighting::WorldLightingInputs m_inputs{};
            void *m_readback_mapped{};
            FenceCompletionValue m_submission{kFenceValueNone};
            FenceCompletionValue m_read_submission{kFenceValueNone};
            TimeSpan m_active_elapsed{};
            u64 m_world_generation{};
            u64 m_accepted_frame{};
            bool m_pending{};
            bool m_copy_encoded{};
        };

        struct ProjectionResources {
            // best_key, best_row and the Q16 cell-fill accumulation. All three
            // are cleared by clearWinners and reused in place per world.
            std::array<rhi::ComPtr<rhi::IBuffer>, kScratchGridCount> m_scratch{};
            rhi::ComPtr<rhi::IBuffer> m_resolved{};
            // One zero metadata row keeps the constant resolve binding valid for
            // a zero-particle world without inventing a publication.
            rhi::ComPtr<rhi::IBuffer> m_empty_metadata{};
            std::array<ProjectionProgram, kNumericDispatchCount> m_programs{};
            std::array<std::array<rhi::ComPtr<rhi::IShaderObject>, kStatusRingSize>, kNumericDispatchCount> m_roots{};
            std::array<ProjectionProgram, kTransportEntryCount> m_transport_programs{};
            std::array<std::array<rhi::ComPtr<rhi::IShaderObject>, kStatusRingSize>, kTransportEntryCount>
                m_transport_roots{};
            std::array<ProjectionProgram, kCascadeEntryCount> m_cascade_programs{};
            std::array<std::array<rhi::ComPtr<rhi::IShaderObject>, kStatusRingSize>, kCascadeEntryCount>
                m_cascade_roots{};
            std::array<ProjectionProgram, kFineEntryCount> m_fine_programs{};
            std::array<std::array<rhi::ComPtr<rhi::IShaderObject>, kStatusRingSize>, kFineEntryCount> m_fine_roots{};
            // Slang-RHI snapshots these CPU roots into Vulkan/D3D12 command
            // binding data at draw. The acceleration allocation, not the CPU
            // root, needs its own GPU reader fence.
            InspectionProgram m_inspection{};
            std::array<rhi::ComPtr<rhi::IShaderObject>, kStatusRingSize> m_inspection_roots{};
            // The persistent interval store and intrinsic source cache update in place.
            rhi::ComPtr<rhi::IBuffer> m_cascades{};
            rhi::ComPtr<rhi::IBuffer> m_source{};
            // Transport and EMA read the accepted field, while Fine writes the
            // other field. The roles rotate only on accepted submission.
            std::array<rhi::ComPtr<rhi::IBuffer>, 2u> m_fine_ch{};
            // Four RGB9E5 sector bins per fine probe, published alongside the CH
            // record while the bin path is validated. Index follows m_fine_read.
            std::array<rhi::ComPtr<rhi::IBuffer>, 2u> m_hrc_bins{};
            // Diagnostic capture: eight native sector planes (four quadrants x
            // two draw cones) and their per-probe RGB9E5 publication.
            rhi::ComPtr<rhi::IBuffer> m_hrc_octants{};
            rhi::ComPtr<rhi::IBuffer> m_hrc_probe_octants{};
            // Diagnostic capture: level-6 directional radiance per quadrant.
            rhi::ComPtr<rhi::IBuffer> m_hrc_l6{};
            // The scalar candidate never aliases the last accepted output.
            std::array<ProjectionProgram, kHrcEntryCount> m_hrc_programs{};
            // Time slicing: an accepted attempt solves one quadrant, rotating
            // 0-3. m_hrc_quadrant_cold keeps the first accepted solve full so
            // all four planes are seeded before the rotation starts.
            u32 m_hrc_quadrant{};
            u32 m_hrc_quadrant_cold{1u};
            // Converts the scalar field to the DC-only fine-CH records visible
            // materials and backgrounds already consume.
            ProjectionProgram m_hrc_bridge_program{};
            rhi::ComPtr<rhi::IBuffer> m_hrc_intervals{};
            rhi::ComPtr<rhi::IBuffer> m_hrc_cones{};
            rhi::ComPtr<rhi::IBuffer> m_hrc_draw{};
            std::array<rhi::ComPtr<rhi::IBuffer>, 2u> m_hrc_radiance{};
            std::array<rhi::ComPtr<rhi::IBuffer>, 2u> m_hrc_outputs{};
            // Immutable binding owners that must outlive a consumed attempt
            // ticket: the derived source palette and the device thermal table.
            rhi::ComPtr<rhi::IBuffer> m_bound_source_materials{};
            rhi::ComPtr<rhi::IBuffer> m_bound_thermal_lut{};
            std::array<ProjectionStatusSlot, kStatusRingSize> m_status{};
            GridWorldIdentity m_world{};
            u64 m_accepted_attempts{};
            // Cumulative active presentation time committed by the last accepted
            // submission. Rejected/unsubmitted work advances neither this
            // baseline nor m_accepted_attempts.
            TimeSpan m_accepted_active_elapsed{};
            u64 m_attempt_sequence{};
            u64 m_hrc_accepted_world{};
            // Last successfully validated prepare input; tests-only positive
            // control that the retained sky selection reached this pass.
            i32 m_last_sky_hour{-1};
            u32 m_status_cursor{};
            u32 m_attempt_slot{};
            u32 m_fine_read{};
            u32 m_held_slot{kStatusRingSize};
            u32 m_hrc_read{};
            std::optional<EWorldLightingTransport> m_transport{};
            bool m_armed{};
            // This submission serves the last accepted attempt instead of running
            // a new one (a held particle publication). Cleared by the next
            // prepare and by the per-frame reset.
            bool m_held{};
            // Overlay inputs of the last accepted attempt, retained because
            // collection clears the attempt slot. Both are references to
            // already-created world resources; no buffer is added.
            rhi::ComPtr<rhi::ITexture> m_held_jump{};
            rhi::ComPtr<rhi::IBuffer> m_held_visible_materials{};
        };

        [[nodiscard]] rhi::IBuffer *acceptedFineCH_() const noexcept;
        [[nodiscard]] rhi::IBuffer *candidateFineCH_() const noexcept;
        [[nodiscard]] rhi::IBuffer *acceptedHrcBins_() const noexcept;
        [[nodiscard]] rhi::IBuffer *candidateHrcBins_() const noexcept;
        [[nodiscard]] rhi::IBuffer *publishedHrcBins_() const noexcept;
        [[nodiscard]] rhi::IBuffer *publishedFineCH_() const noexcept;

        [[nodiscard]] std::error_code ensureResources_(rhi::IDevice &device);
        [[nodiscard]] std::error_code ensureTransportResources_(rhi::IDevice &device);
        [[nodiscard]] std::error_code ensureCascadeResources_(rhi::IDevice &device);
        [[nodiscard]] std::error_code preflightScalarPilot_(rhi::IDevice &device) const;
        [[nodiscard]] std::error_code ensureScalarResources_(rhi::IDevice &device);
        [[nodiscard]] std::error_code ensureInspectionPipeline_(
            const DrawContext &context, const RenderPipelineSignature &signature, bool encode_srgb);
        [[nodiscard]] std::error_code encodeInspection_(
            const DrawContext &context, const CameraSnapshot &camera, const LightingInspectionSettings &settings,
            bool encode_srgb, float cells_per_metre);
        [[nodiscard]] std::error_code selectStatusSlot_(FenceCompletionValue completed) noexcept;
        [[nodiscard]] std::error_code encodeProjection_(const PreRenderContext &context);
        [[nodiscard]] std::error_code encodeAcceleration_(const PreRenderContext &context);
        [[nodiscard]] std::error_code encodeCascades_(const PreRenderContext &context, const WorldLightingFrame &frame);
        [[nodiscard]] std::error_code encodeScalar_(const PreRenderContext &context, const WorldLightingFrame &frame);
        [[nodiscard]] std::error_code encodeFine_(const PreRenderContext &context);
        [[nodiscard]] std::error_code inspectAttempt_(ProjectionStatusSlot &slot);
        void collectHrcTiming_(ProjectionStatusSlot &slot) noexcept;
        void clearAttempt_(ProjectionStatusSlot &slot) noexcept;
        std::optional<HrcGpuTiming> m_last_hrc_timing{};
        void releaseResources_() noexcept;

        safe_ptr<IShaderService> m_shaders{};
        std::filesystem::path m_root{};
        rhi::IDevice *m_device{};
        std::unique_ptr<ProjectionResources> m_resources{};
        // Surface-targeted inspection pipelines retired after their last
        // submission completed. Reclaimed at the existing status collection
        // boundary.
        DeferredReleaseQueue m_inspection_releases{};
        bool m_ready{};
    };
}
