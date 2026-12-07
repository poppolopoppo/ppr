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

    struct WorldLightingControls {
        static constexpr u32 kDefaultAmbientColor{0x808c99u}; // Cool grey, linear RGB.
        static constexpr float kDefaultAmbientIntensity{0.01f};
        static constexpr float kDefaultDiffuseBoost{0.33f};

        static constexpr float kMaxSkyIntensity{16.0f};
        static constexpr float kMaxDiffuseBoost{2.0f};

        float m_sky_intensity{1.0f};
        u32 m_ambient_color{kDefaultAmbientColor}; // Packed RRGGBB, linear RGB.
        float m_ambient_intensity{kDefaultAmbientIntensity};
        float m_diffuse_boost{kDefaultDiffuseBoost};

        [[nodiscard]] bool operator==(const WorldLightingControls &) const noexcept = default;
    };

    [[nodiscard]] inline float3 unpackLightingColor(const u32 rgb) noexcept {
        return float3{
            static_cast<float>((rgb >> 16u) & 0xffu) / 255.0f, static_cast<float>((rgb >> 8u) & 0xffu) / 255.0f,
            static_cast<float>(rgb & 0xffu) / 255.0f};
    }

    [[nodiscard]] std::error_code validateWorldLightingControls(const WorldLightingControls &controls) noexcept;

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
        // Native-cell physical size in metres. HRC media use it to convert
        // authored sigma-per-metre into inverse native-cell extinction.
        float m_cell_size_m{1.0f};
        WorldLightingControls m_lighting{};
    };

    // ------------------------------------------------------------------
    // retained inspection views
    // ------------------------------------------------------------------

    // The completed application has one lighting/reconstruction pipeline.
    // These views inspect its published data; they never select an alternative
    // lighting algorithm. Values are the retained configuration domain, and
    // unknown values are configuration errors.
    enum class ELightingDiagnostic : u8 {
        off = 0u,
        probes = 1u,
        source = 2u,
        scatter = 3u,
        transport = 4u,
        sigma = 5u,
        ownership = 6u,
        occupancy = 7u,
        ch_ac = 8u,
        radiance = 9u,
    };

    inline constexpr config::EnumDomain<ELightingDiagnostic, 10u> lighting_diagnostic_domain{{
        config::EnumEntry<ELightingDiagnostic>{ELightingDiagnostic::off, "off"},
        config::EnumEntry<ELightingDiagnostic>{ELightingDiagnostic::probes, "probes"},
        config::EnumEntry<ELightingDiagnostic>{ELightingDiagnostic::source, "source"},
        config::EnumEntry<ELightingDiagnostic>{ELightingDiagnostic::scatter, "scatter"},
        config::EnumEntry<ELightingDiagnostic>{ELightingDiagnostic::transport, "transport"},
        config::EnumEntry<ELightingDiagnostic>{ELightingDiagnostic::sigma, "sigma"},
        config::EnumEntry<ELightingDiagnostic>{ELightingDiagnostic::ownership, "ownership"},
        config::EnumEntry<ELightingDiagnostic>{ELightingDiagnostic::occupancy, "occupancy"},
        config::EnumEntry<ELightingDiagnostic>{ELightingDiagnostic::ch_ac, "ch_ac"},
        config::EnumEntry<ELightingDiagnostic>{ELightingDiagnostic::radiance, "radiance"},
    }};

    // One read-only inspection selection.
    struct LightingInspectionSettings {
        ELightingDiagnostic m_diagnostic{ELightingDiagnostic::off};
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
    // (source preparation, terminal L9, lower cascades) and fine reconstruction.
    inline constexpr u32 kNumericStatusRecords = 8u;
    inline constexpr u32 kNoNumericIndex = 0xffff'ffffu;
    // Bit 31 tags a fine-bridge probe failure; the low bits are the flattened
    // probe index. Native draw/face failures stay untagged, so the shared atomic
    // minimum keeps a native failure over a tagged one in the same record.
    inline constexpr u32 kNumericBridgeProbeIndexTag = 0x8000'0000u;

    [[nodiscard]] constexpr bool numericIndexIsBridgeProbe(const u32 index) noexcept {
        return (index & kNumericBridgeProbeIndexTag) != 0u;
    }

    [[nodiscard]] constexpr u32 numericIndexValue(const u32 index) noexcept {
        return index & ~kNumericBridgeProbeIndexTag;
    }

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

        // Two 8 MiB CH fields.
        static constexpr u32 kFineCHEdge{lighting::kFineCHEdge};
        static constexpr u32 kProbeExclusionStride{8u * sizeof(u32)};
        static constexpr u32 kFineCHRecordCount{lighting::kFineCHRecordCount};
        static constexpr u64 kFineCHBytes{lighting::kFineCHBytes};

        // Pilot-only owner-authorized allowance for the RHI's retained
        // descriptor and bindless pools. The backend exposes descriptor counts
        // but not their backing bytes; the observed inventory is two pools.
        // This is a bounded pilot risk, not a production accounting result.
        static constexpr u64 kHrcSharedBindingAllowanceBytes{2u * 1024u * 1024u};

        // One pipeline per scalar-HRC stage. Sharing one entry point forced every
        // dispatch to reserve the tracer's registers.
        static constexpr u32 kHrcEntryCount{10u};
        // Scalar-HRC pyramid top level. Levels 0..kHrcTop exist; the trace runs
        // on 0-1, the upsweep on 2..kHrcTop and the down-sweep on kHrcTop-1..0.
        static constexpr u32 kHrcTop{9u};
        // Timestamp pair order inside one accepted attempt: source, trace L0,
        // trace L1, upsweep L2..kHrcTop, sky, down kHrcTop-1..L0, draw, bridge.
        // Setup ranges and the enclosing range are stored after the scalar pairs.
        static constexpr u32 kHrcTimingSource{0u};
        static constexpr u32 kHrcTimingTraceFirst{1u};
        static constexpr u32 kHrcTimingUpsweepFirst{3u};
        static constexpr u32 kHrcTimingSky{kHrcTimingUpsweepFirst + kHrcTop - 1u};
        static constexpr u32 kHrcTimingDownFirst{kHrcTimingSky + 1u};
        static constexpr u32 kHrcTimingDraw{kHrcTimingDownFirst + kHrcTop};
        static constexpr u32 kHrcTimingBridge{kHrcTimingDraw + 1u};
        static constexpr u32 kHrcTimingProjection{kHrcTimingBridge + 1u};
        static constexpr u32 kHrcTimingExposure{kHrcTimingProjection + 1u};
        static constexpr u32 kHrcTimingTotal{kHrcTimingExposure + 1u};
        static constexpr u32 kHrcTimingPairCount{kHrcTimingTotal + 1u};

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

        // Loads the projection entries and creates their compute pipelines.
        // HRC programs and resources are prepared on first use. Idempotent for
        // one device/shader generation.
        [[nodiscard]] std::error_code initialize(IShaderService &shaders, const std::filesystem::path &root);

        // Retains the exact input owners for this attempt, allocates the
        // world's resolved cells, and encodes projection, HRC medium/source,
        // the HRC solve, and the fine-CH bridge in that order. Ring exhaustion is ordinary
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

        // Binds the accepted per-cell medium alone. The medium ring rotates with
        // the fine-CH publication: `m_fine_read` is the accepted slot and
        // `m_fine_read ^ 1` is the tentative slot written by the next prepare.
        // A reader that consumes the accepted CH must bind this slot, never the
        // tentative one. Fails closed when nothing has been accepted.
        [[nodiscard]] std::error_code bindAcceptedMedium(rhi::ShaderCursor &cursor) const;

        // Binds side selectors, colours and receiver medium from the same
        // display publication as the background's CH.
        [[nodiscard]] std::error_code bindProbeExclusion(rhi::ShaderCursor &cursor, bool &bound) const;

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
        // Bind the per-cell role publication where the root declares it. The
        // caller sets its frame availability bit only on success.
        [[nodiscard]] std::error_code bindCellRoles(rhi::ShaderCursor &cursor, bool &roles_bound) const;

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
        // it writes no world, CH, source or history state. The caller
        // extends this pass's reader fences with the accepted submission through
        // notifyReadSubmitted. Off is a no-op. Invalid selections, a non-finite
        // or non-positive `cells_per_metre`, or a world with no published data
        // fail closed (invalid_argument / not_connected).
        [[nodiscard]] std::error_code renderInspection(
            const DrawContext &context, const CameraSnapshot &camera, const LightingInspectionSettings &settings,
            float cells_per_metre);

        // Normal availability query for production branching. True only after at
        // least one confirmed acceptance for this world: allocation alone does
        // not publish cells, and a discarded first prepare must stay unavailable.
        [[nodiscard]] bool hasPublishedCells() const noexcept {
            return m_resources and
                   m_resources->m_accepted_attempts > 0u and
                   m_resources->m_resolved and
                   acceptedFineCH_() != nullptr;
        }

        [[nodiscard]] FenceCompletionValue acceptedPublication() const noexcept {
            return m_resources ? m_resources->m_accepted_publication : kFenceValueNone;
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
        // best_row/ownership, source, medium and fine CH) for this submission
        // without starting a projection/transport attempt. A held particle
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

        // ------------------------------------------------------------------
        // completed-attempt timing and settlement
        // ------------------------------------------------------------------

        static constexpr u32 kHrcStageGroupCount{7u};

        struct HrcGpuTiming {
            u64 m_submission{};
            float m_milliseconds{};
            // Source, trace L0-L1, upsweep L2-L9, sky, down L8-L0, draw, bridge.
            std::array<float, kHrcStageGroupCount> m_stages{};
            // Scalar pairs followed by projection, exposure and enclosing time.
            std::array<float, kHrcTimingPairCount> m_pairs{};
            bool m_full_solve{};
        };

        using HrcTimingObserver = std23::function_ref<void(const HrcGpuTiming &) noexcept>;

        [[nodiscard]] std::optional<HrcGpuTiming> lastHrcGpuTiming() const noexcept;

        // Inspects every attempt whose submission completed at or below
        // `completed`. A completed failure stops further admission by returning
        // result_out_of_range (representational overflow) or
        // state_not_recoverable (invalid GPU arithmetic/state) after recording
        // category/index/frame diagnostics. The optional borrowed callback
        // observes each resolved timing synchronously, in slot order. It must
        // not re-enter the pass.
        [[nodiscard]] std::error_code collectCompleted(
            FenceCompletionValue completed, std::optional<HrcTimingObserver> observer = std::nullopt);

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
        // Ordered winner row rank of the last submitted projection, one word per
        // native cell. Tests distinguish terrain precedence from a particle
        // nomination that the identity guard rejected.
        [[nodiscard]] rhi::IBuffer *bestRowsForTest() const noexcept;
        // Mapped fixed-record status readback of the last armed attempt, or
        // empty when no attempt was armed. Used to observe minima and inject
        // faults.
        [[nodiscard]] std::span<u32> pendingStatusWordsForTest() noexcept;
        [[nodiscard]] bool statusSlotPendingForTest(u32 slot) const noexcept;
        [[nodiscard]] bool statusSlotSubmittedForTest(u32 slot) const noexcept;
        // Accepted publication owners retained for a held frame. They are the
        // last accepted attempt's source palette, thermal table and visible
        // palette; tests compare them with the attempt that produced them.
        [[nodiscard]] rhi::IBuffer *acceptedSourceMaterialsForTest() const noexcept;
        [[nodiscard]] rhi::IBuffer *acceptedThermalLutForTest() const noexcept;
        [[nodiscard]] rhi::IBuffer *heldVisibleMaterialsForTest() const noexcept;
        // Held status slot and the reader fence its actual inspection submission
        // recorded. kStatusRingSize/kFenceValueNone mean no held publication.
        [[nodiscard]] u32 heldSlotForTest() const noexcept;
        [[nodiscard]] FenceCompletionValue heldReadSubmissionForTest() const noexcept;
        // Fail once after the first status mapping, before creating its roots.
        void failProjectionSetupOnceForTest() noexcept;
        // Accepted per-cell medium (sigma, intrinsic source, scatter, flags) of
        // the last accepted attempt. The ring rotates with the fine-CH
        // publication; this accessor never returns the tentative slot.
        [[nodiscard]] rhi::IBuffer *mediumForTest() const noexcept;
        [[nodiscard]] rhi::IBuffer *acceptedMediumForTest() const noexcept;
        [[nodiscard]] rhi::IBuffer *tentativeMediumForTest() const noexcept;
        [[nodiscard]] rhi::IBuffer *cellRolesForTest() const noexcept;
        [[nodiscard]] rhi::ITexture *fineCHDcForTest() const noexcept;
        [[nodiscard]] rhi::IBuffer *fineCHAcForTest() const noexcept;
        // Accepted lighting-frame index this world is currently on. The seam
        // exercises schedule identity far beyond 2^32 and counter exhaustion.
        [[nodiscard]] u64 acceptedFrameForTest() const noexcept;
        void setAcceptedFrameForTest(u64 frame) noexcept;
        // Last validated prepare sky selection, independent of submission.
        [[nodiscard]] i32 lastPreparedSkyHourForTest() const noexcept;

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
            bool m_hrc_full_solve{};
        };

        struct DisplayField {
            rhi::ComPtr<rhi::ITexture> m_dc{};
            rhi::ComPtr<rhi::IBuffer> m_ac{};
            rhi::ComPtr<rhi::IBuffer> m_probe_exclusion{};
        };

        struct ProjectionResources {
            // best_key, best_row and the Q16 cell-fill accumulation. All three
            // are cleared by clearWinners and reused in place per world.
            std::array<rhi::ComPtr<rhi::IBuffer>, kScratchGridCount> m_scratch{};
            rhi::ComPtr<rhi::IBuffer> m_resolved{};
            // One role word per native cell: 0 empty, 1 terrain, 2 particle.
            // ResolveCells overwrites every cell, so no clear is needed.
            rhi::ComPtr<rhi::IBuffer> m_cell_role{};
            // HRC per-cell medium (sigma/source/scatter/flags), 16 bytes per cell.
            // Two slots rotate with the fine-CH publication: m_fine_read is the
            // accepted slot, m_fine_read ^ 1 the tentative slot.
            std::array<rhi::ComPtr<rhi::IBuffer>, 2u> m_hrc_medium{};
            // One zero metadata row keeps the constant resolve binding valid for
            // a zero-particle world without inventing a publication.
            rhi::ComPtr<rhi::IBuffer> m_empty_metadata{};
            std::array<ProjectionProgram, kNumericDispatchCount> m_programs{};
            std::array<std::array<rhi::ComPtr<rhi::IShaderObject>, kStatusRingSize>, kNumericDispatchCount> m_roots{};

            InspectionProgram m_inspection{};
            std::array<rhi::ComPtr<rhi::IShaderObject>, kStatusRingSize> m_inspection_roots{};

            // Feedback and display use separate CH pairs. They rotate together
            // on acceptance; the feedback pair never contains display fill.
            std::array<DisplayField, 2u> m_fine_ch{};
            std::array<rhi::ComPtr<rhi::IBuffer>, 2u> m_hrc_feedback_ch{};

            rhi::ComPtr<rhi::IBuffer> m_hrc_exposed{};
            rhi::ComPtr<rhi::IBuffer> m_hrc_exposure_args{};
            rhi::ComPtr<rhi::IBuffer> m_hrc_display_incident{};

            // Eight native draw sectors (two per quadrant) that feed the CH4
            // bridge. Written by the draw, read by the bridge.
            rhi::ComPtr<rhi::IBuffer> m_hrc_octants{};
            std::array<ProjectionProgram, kHrcEntryCount> m_hrc_programs{};
            // Time slicing: an accepted attempt solves one quadrant, rotating
            // 0-3. m_hrc_quadrant_cold keeps the first accepted solve full so
            // all four planes are seeded before the rotation starts.
            u32 m_hrc_quadrant{};
            u32 m_hrc_quadrant_cold{1u};
            rhi::ComPtr<rhi::IBuffer> m_hrc_intervals{};
            rhi::ComPtr<rhi::IBuffer> m_hrc_cones{};
            std::array<rhi::ComPtr<rhi::IBuffer>, 2u> m_hrc_radiance{};
            // Immutable binding owners that must outlive a consumed attempt
            // ticket: the armed attempt's derived source palette and thermal
            // table, plus the accepted publication's pair for held frames.
            rhi::ComPtr<rhi::IBuffer> m_bound_source_materials{};
            rhi::ComPtr<rhi::IBuffer> m_bound_thermal_lut{};
            rhi::ComPtr<rhi::IBuffer> m_accepted_source_materials{};
            rhi::ComPtr<rhi::IBuffer> m_accepted_thermal_lut{};
            std::array<ProjectionStatusSlot, kStatusRingSize> m_status{};
            GridWorldIdentity m_world{};
            u64 m_accepted_attempts{};
            FenceCompletionValue m_accepted_publication{kFenceValueNone};
            // Cumulative active presentation time committed by the last accepted
            // submission. Rejected/unsubmitted work advances neither this
            // baseline nor m_accepted_attempts.
            TimeSpan m_accepted_active_elapsed{};
            u64 m_attempt_sequence{};
            // Last successfully validated prepare input; tests-only positive
            // control that the retained sky selection reached this pass.
            i32 m_last_sky_hour{-1};
            u32 m_status_cursor{};
            u32 m_attempt_slot{};
            u32 m_fine_read{};
            u32 m_held_slot{kStatusRingSize};
            bool m_fail_projection_setup_for_test{};
            bool m_armed{};
            bool m_hrc_exposure_valid{};
            // A device that rejected the optional timestamp pool, or a pool that
            // failed to reset, disables HRC timing for this resource generation
            // rather than retrying and warning on every accepted attempt.
            bool m_hrc_timing_disabled{};
            // This submission serves the last accepted attempt instead of running
            // a new one (a held particle publication). Cleared by the next
            // prepare and by the per-frame reset.
            bool m_held{};
            // The last accepted overlay palette must outlive its cleared slot.
            rhi::ComPtr<rhi::IBuffer> m_held_visible_materials{};
        };

        [[nodiscard]] const DisplayField *acceptedFineCH_() const noexcept;
        [[nodiscard]] const DisplayField *candidateFineCH_() const noexcept;
        [[nodiscard]] rhi::IBuffer *publishedHrcBins_() const noexcept;
        [[nodiscard]] const DisplayField *publishedFineCH_() const noexcept;

        [[nodiscard]] std::error_code ensureResources_(rhi::IDevice &device);
        [[nodiscard]] std::error_code ensureScalarResources_(rhi::IDevice &device);
        [[nodiscard]] std::error_code ensureInspectionPipeline_(
            const DrawContext &context, const RenderPipelineSignature &signature, bool encode_srgb);
        [[nodiscard]] std::error_code encodeInspection_(
            const DrawContext &context, const CameraSnapshot &camera, const LightingInspectionSettings &settings,
            bool encode_srgb, float cells_per_metre);
        [[nodiscard]] std::error_code selectStatusSlot_(FenceCompletionValue completed) noexcept;
        [[nodiscard]] std::error_code encodeProjection_(const PreRenderContext &context);
        [[nodiscard]] std::error_code encodeExposure_(const PreRenderContext &context, float cell_size);
        [[nodiscard]] std::error_code encodeScalar_(const PreRenderContext &context, const WorldLightingFrame &frame);
        [[nodiscard]] std::error_code inspectAttempt_(ProjectionStatusSlot &slot);
        void collectHrcTiming_(ProjectionStatusSlot &slot, std::optional<HrcTimingObserver> observer) noexcept;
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
