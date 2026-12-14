module;
#include "pP/Macros.h"

export module engine.app:frame.render_lane;

import :frame.packet;
import :renderer;
import :renderer.frame_fence;
import :renderer.grid_pass;
import :renderer.presentation;
import :renderer.reconstruction_pass;
import :renderer.triangle_pass;
import :renderer.types;
import :renderer.world_lighting_pass;
import :ui.imgui;
import :window.handle;

import engine.core;
import std;

export namespace pP {
    // ------------------------------------------------------------------
    // P2 dedicated render lane: platform/client stays on main, render
    // preparation + encode/submit/present runs on one fixed worker.
    //
    // Transports (one logical consumer each, all bounded):
    // - frame requests forward (main produces, lane consumes, drop_if_full);
    // - frame results back (lane produces, main consumes, reliable:
    //   a full channel overflows to an in-lane stash, never dropped);
    // - control/wake independent of frame capacity (either side signals).
    //
    // Outcomes stay distinguishable: transport-full maps to
    // device_or_resource_busy (transient backpressure, drop the frame),
    // closed transport to operation_canceled, lane-recorded failures keep
    // their own codes. The signalling path NEVER uses wait_if_full/flush/
    // close: a full frame queue cannot block exit, and a failed worker
    // cannot strand the producer in channel cleanup.
    //
    // Thread rules: the lane executes ONLY the injected executor/sweep/init
    // callbacks. It never pumps native events, touches windows, ticks the
    // clock, advances input, or resolves services mid-frame (services are
    // captured at the startup boundary by whoever installs the callbacks).
    // Its only cross-thread signal is the wake callback, which must stay a
    // pure hint (PulseEvent + postEmptyEvent) for the same reason.
    //
    // Ownership != affinity: content owners (passes, translator, UI
    // backend) keep ownership of their objects; the lane is only the fixed
    // execution affinity. Running an editor-owned pass on this lane does
    // NOT transfer scene ownership into Renderer.
    // ------------------------------------------------------------------

    enum class EGridWorldCommand : u8 {
        begin,
        append,
        advance,
        activate,
        cancel
    };

    struct GridWorldCommand {
        GridPass::GridStagedFrame m_stage{};
        u64 m_sequence{};
        u64 m_job_id{};
        u64 m_world_generation{};
        u64 m_content_fingerprint{};
        EGridWorldCommand m_kind{EGridWorldCommand::begin};
        bool m_final_batch{false};
    };

    struct GridWorldResult {
        u64 m_sequence{};
        u64 m_job_id{};
        u64 m_world_generation{};
        u64 m_content_fingerprint{};
        std::error_code m_error{};
        EGridWorldCommand m_kind{EGridWorldCommand::begin};
        bool m_applied{false};
        bool m_ready{false};
    };

    using GridWorldExecutor = std23::move_only_function<void(const GridWorldCommand &, GridWorldResult &)>;

    // ------------------------------------------------------------------
    // world reader admission
    // ------------------------------------------------------------------

    enum class EFrameSceneSource : u8 {
        live_ab,
        released_ab,
        retained_c
    };

    enum class ERenderFrameDrop : u8 {
        none,
        writer_sealed,
        stale_boundary,
        obsolete_surface,
        queue_full,
        stage_capacity,
        client_capacity,
        count
    };

    // ------------------------------------------------------------------
    // frame-work telemetry
    // ------------------------------------------------------------------

    // Successful GPA allocations and explicitly instrumented RHI calls on the
    // sampled thread. Standard heap, ImGui and backend internals are excluded.
    struct FrameWorkCounts {
        std::size_t m_gpa_allocations{};
        std::size_t m_rhi_resources{};
        std::size_t m_command_encoders{};
        std::size_t m_completion_waits{};

        [[nodiscard]] constexpr FrameWorkCounts operator+(const FrameWorkCounts &other) const noexcept {
            return {
                m_gpa_allocations + other.m_gpa_allocations, m_rhi_resources + other.m_rhi_resources,
                m_command_encoders + other.m_command_encoders, m_completion_waits + other.m_completion_waits};
        }

        [[nodiscard]] constexpr FrameWorkCounts operator-(const FrameWorkCounts &before) const noexcept {
            return {
                m_gpa_allocations - before.m_gpa_allocations, m_rhi_resources - before.m_rhi_resources,
                m_command_encoders - before.m_command_encoders, m_completion_waits - before.m_completion_waits};
        }
    };

    // ------------------------------------------------------------------
    // frame request storage
    // ------------------------------------------------------------------

    // Slot-owned render inputs, immutable after publication. The owner uses
    // the packet, detached UI and staged pass inputs without reading live
    // client state.
    struct RenderFrameRequest {
        RenderFrameRequest() = default;
        RenderFrameRequest(RenderFrameRequest &&) = default;
        RenderFrameRequest &operator=(RenderFrameRequest &&) = default;

        RenderFrameRequest(const RenderFrameRequest &) = delete;
        RenderFrameRequest &operator=(const RenderFrameRequest &) = delete;

        bool m_observe_grid{false};
        bool m_capture_final_frame{false};
        bool m_observe_work{};

        // Session shading overrides copied with fresh scene work.
        GridRenderTuning m_grid_tuning{};

        // Independent post-processing settings for this frame: value-only,
        // clamped by the client before publication. Pixelization is the
        // rendering-resolution control; the lane never reads live client state.
        PostProcessSettings m_post{};
        u32 m_pixel_scale{3u};
        // Retained inspection selection and sky hour for this frame. Both are
        // value-only inspection/presentation inputs; they never select another
        // lighting algorithm or alter the allocated cascade count.
        LightingInspectionSettings m_inspection{};
        i32 m_sky_hour{-1};
        float m_cell_size_m{1.0f};
        WorldLightingControls m_lighting{};
        SceneRenderSettings m_scene{};
        bool m_msaa_upsampling{true};

        std::optional<FramePacket> m_packet{};
        DetachedUiDrawData m_ui{};
        GridPass::GridStagedFrame m_grid_stage{.m_offer = NoWorldScreen{}};
        TrianglePass::TriangleStagedFrame m_triangle_stage{};
        // Identifies the construction reservation this frame settles;
        // parity with RenderFrameResult so the owner pairs a result with
        // exactly one record (see Application::onLaneFrameConsumed_).
        u64 m_reservation_epoch{0u};
        u64 m_reservation_frame_id{0u};
        u64 m_surface_capture_sequence{}; // Snapshot of the main-side diagnostic request.
        std::optional<u64> m_coverage_revision{};
        FrameWorkCounts m_client_work{};
        TimePoint m_queued_at{};

        [[nodiscard]] const FrameOffer &offer() const noexcept {
            return m_grid_stage.m_offer;
        }

        void stampOfferForTrace(FrameTraceEvent &event) const noexcept;
    };

    using FrameRequest = RenderFrameRequest;

    // ------------------------------------------------------------------
    // request slots and immutable result receipts
    // ------------------------------------------------------------------

    struct FrameSlotId {
        u64 m_generation{};
        u32 m_index{};

        constexpr bool operator==(const FrameSlotId &) const noexcept = default;
    };

    class FrameRequestHandle;
    class FrameRequestSlots;

    class FrameReceipt {
    public:
        FrameReceipt() = default;
        FrameReceipt(const FrameReceipt &other) noexcept;
        FrameReceipt &operator=(const FrameReceipt &other) noexcept;
        FrameReceipt(FrameReceipt &&other) noexcept = default;
        FrameReceipt &operator=(FrameReceipt &&other) noexcept;
        ~FrameReceipt() noexcept;

        [[nodiscard]] FrameSlotId id() const noexcept {
            return m_slot;
        }
        [[nodiscard]] std::span<const u32> chunkIds() const noexcept;
        [[nodiscard]] std::span<const u64> revisions() const noexcept;

    private:
        friend class FrameRequestHandle;
        friend class FrameRequestSlots;
        friend class RenderLane;
        struct Storage;

        FrameReceipt(const std::shared_ptr<Storage> &storage, FrameSlotId slot) noexcept;
        void release_() noexcept;

        std::shared_ptr<Storage> m_storage{};
        FrameSlotId m_slot{};
    };

    class FrameRequestHandle {
    public:
        FrameRequestHandle(FrameRequestHandle &&) noexcept = default;
        FrameRequestHandle &operator=(FrameRequestHandle &&) = delete;
        FrameRequestHandle(const FrameRequestHandle &) = delete;
        FrameRequestHandle &operator=(const FrameRequestHandle &) = delete;
        ~FrameRequestHandle() noexcept;

        [[nodiscard]] RenderFrameRequest &request() const noexcept;
        [[nodiscard]] FrameReceipt finish() && noexcept;

    private:
        friend class RenderLane;
        friend class FrameRequestSlots;

        explicit FrameRequestHandle(FrameReceipt receipt) noexcept;
        [[nodiscard]] FrameSlotId publish_() && noexcept;
        void clearPayload_() noexcept;

        FrameReceipt m_lease;
    };

    class FrameRequestSlots {
    public:
        // Includes producer construction, queue, execution and delivered
        // results whose readers have not released the immutable receipt.
        static constexpr u32 kCapacity{8u};

        FrameRequestSlots();
        // Reports client capacity if a free slot still needs UI provisioning.
        [[nodiscard]] std::optional<FrameRequestHandle> reserve(ERenderFrameDrop *drop_reason = nullptr) noexcept;
        // Client-only configuration boundary. Busy slots keep their backing;
        // provision the remaining slots once their owners release them.
        [[nodiscard]] bool provisionUi(const DetachedUiCapacity &capacity);

    private:
        friend class RenderLane;
        [[nodiscard]] FrameRequestHandle claim_(FrameSlotId slot) noexcept;

        std::shared_ptr<FrameReceipt::Storage> m_storage;
        std::optional<DetachedUiCapacity> m_pending_ui_capacity{};
    };

    struct RenderSurfaceRequest {
        u64 m_transaction_id{0u};
        SurfaceIdentity m_identity{};
        SurfaceSettings m_settings{};
    };

    struct RenderSurfaceResult {
        u64 m_transaction_id{0u};
        SurfaceIdentity m_identity{}; // Echoes the request, NOT the new generation.
        AppliedSurfaceSettings m_applied{};
        std::error_code m_error{};
    };

    // Executes on the lane. Fill actual state even on error (including failed
    // restoration); generation validation belongs to Renderer. Bind before
    // the first request. Captured owners must outlive lane join.
    using RenderSurfaceExecutor = std23::move_only_function<void(const RenderSurfaceRequest &, RenderSurfaceResult &)>;

    // Opt-in CPU wall durations include blocking/descheduling. Identity and
    // endpoints travel with the result, rather than a last-value lane gauge.
    struct RenderCpuObservations {
        u64 m_frame_id{};
        TimePoint m_start{}, m_end{};
        TimePoint m_queued{}, m_present_start{};
        TimeSpan m_acquire{};
        TimeSpan m_staging{}, m_uploads{}, m_grid_prepare{}, m_grid_draw{}, m_triangle_draw{}, m_ui_draw{}, m_surface{};
    };

    struct RenderExecutionSample {
        u64 m_frame_id{};
        TimeSpan m_queue_delay{}, m_execution{};
        // Exact time the lane spent blocked in frame-fence retirement while
        // executing this frame (a subset of m_execution), or zero.
        TimeSpan m_gpu_wait{};
    };

    // ------------------------------------------------------------------
    // independently settled render stages (A scene, B resolve, C present)
    // ------------------------------------------------------------------

    // Fixed stage order of RenderFrameResult::m_stages. A logical frame is
    // three ordered submissions on the one graphics queue: A publishes/uploads
    // and draws the scene, B reconstructs and post-processes it, C presents.
    inline constexpr u32 kRenderStageScene{0u};
    inline constexpr u32 kRenderStageResolve{1u};
    inline constexpr u32 kRenderStagePresent{2u};
    inline constexpr u32 kRenderStageCount{3u};

    // Value-only outcome of one ordered submission. No borrowed shader or
    // device owner crosses this boundary: m_submission is the accepted fence
    // value, m_settlement the submit fate, m_error the stage's own error.
    // A stage that was never attempted carries kFenceValueNone / kRejected /
    // success, so an attempted-but-unaccepted stage is distinguishable from a
    // stage the frame never reached.
    //
    // Layout: u64 (8) + std::error_code (16) + FrameSettlement (1) +
    // bool (1) = 32 bytes with natural alignment 8. The trailing 6 bytes are
    // unavoidable padding after the flags; they keep the array stride at 32
    // without packing.
    struct RenderStageResult {
        FenceCompletionValue m_submission{kFenceValueNone};
        std::error_code m_error{};
        FrameSettlement m_settlement{FrameSettlement::kRejected};
        // True only when this submit acquired a GPU timestamp pair. A stage
        // submitted without a query slot will never retire a measurement.
        bool m_timing_acquired{false};
    };

    static_assert(sizeof(RenderStageResult) == 32u and alignof(RenderStageResult) == 8u);
    static_assert(PPR_OFFSETOF(RenderStageResult, m_submission) == 0u);
    static_assert(PPR_OFFSETOF(RenderStageResult, m_error) == 8u);
    static_assert(PPR_OFFSETOF(RenderStageResult, m_settlement) == 24u);
    static_assert(PPR_OFFSETOF(RenderStageResult, m_timing_acquired) == 25u);
    static_assert(std::is_standard_layout_v<RenderStageResult> and std::is_trivially_copyable_v<RenderStageResult>);

    // The frame's aggregate accepted value: the latest accepted stage. A
    // rejected or never-attempted later stage never erases an earlier
    // acceptance, and no acceptance yields kFenceValueNone.
    [[nodiscard]] inline FenceCompletionValue aggregateAcceptedSubmission(
        const std::span<const RenderStageResult> stages) noexcept {
        FenceCompletionValue accepted = kFenceValueNone;
        for (const RenderStageResult &stage: stages) {
            accepted = std::max(accepted, stage.m_submission);
        }
        return accepted;
    }

    // ------------------------------------------------------------------
    // frame result values and incorporated optical source receipts
    // ------------------------------------------------------------------

    // Value-only proof that the C-stage overlay decoded the world state this
    // frame submitted, using the captured camera. A frame that drew no overlay
    // (off, dropped, retained picture, unpublished world) is absent rather than
    // stamped with a fabricated identity.
    struct LightingInspectionStamp {
        LightingInspectionSettings m_settings{};
        GridWorldIdentity m_world{};
        std::size_t m_camera_revision{};
        FenceCompletionValue m_submission{kFenceValueNone};
    };

    static_assert(
        std::is_standard_layout_v<LightingInspectionStamp> and std::is_trivially_copyable_v<LightingInspectionStamp>);

    struct SlabWorkSample {
        GpuStageIdentity m_stage{};
        SlabWorkCounts m_work{};
        FenceCompletionValue m_submission{kFenceValueNone};
    };

    // At most six GPU submissions can be outstanding, only some of which
    // encode slab work. Retirement never depends on timestamp availability.
    inline constexpr u32 kSlabRetirementCapacity{6u};

    // Per-frame completion posted back to main: submission acceptance is
    // independent of present (a submitted value travels with the fence
    // until completion; a dropped frame carries m_dropped and no value).
    struct RenderFrameResult {
        struct ExecutionWork {
            FrameWorkCounts m_client{};
            FrameWorkCounts m_provision{};
            FrameWorkCounts m_encode{};

            [[nodiscard]] constexpr FrameWorkCounts total() const noexcept {
                return m_client + m_provision + m_encode;
            }
        };

        // CPU-only immutable pixels, published after clean present and actual
        // submission completion. No device object crosses this result boundary.
        std::shared_ptr<const SurfaceFramePixels> m_surface_pixels{};
        std::optional<GridParticleCensus> m_particle_census{};

        std::optional<RenderCpuObservations> m_cpu_observations{};
        std::optional<RenderExecutionSample> m_execution_sample{};
        std::optional<ExecutionWork> m_execution_work{};
        RetiredGpuTimings m_gpu_timings{};
        // Latest completed HRC lighting solve split (Source, Trace, Upsweep,
        // Sky, Down, Draw, Bridge), borrowed from the grid pass this frame.
        struct HrcTimingSample {
            u64 m_submission{};
            std::array<float, 7u> m_stages{};
        };
        std::optional<HrcTimingSample> m_hrc_timing{};
        std::optional<SlabWorkSample> m_slab_attempt{};
        std::array<SlabWorkSample, kSlabRetirementCapacity> m_retired_slabs{};
        u32 m_retired_slab_count{};
        std::optional<GridPassObservations> m_grid_observations{};

        // Distinct control completion on the existing reliable result stream.
        // When set, this record has NO frame/reservation/staging settlement.
        // Main must dispatch it before frame accounting, even while admission
        // is suspended; validate transaction ID + echoed handle/generation
        // against the pending candidate before committing m_applied.
        std::optional<RenderSurfaceResult> m_surface_result{};
        // Independent world preparation has no frame reservation or dirty ack.
        std::optional<GridWorldResult> m_world_result{};
        // Actual active bundle rendered by a successful surface presentation.
        // Independent of staging/edit acknowledgments; empty on every other fate.
        GridWorldIdentity m_presented_grid{};
        // Value-only accepted reconstruction history role for this frame.
        // Absent when stage B was never attempted.
        std::optional<ReconstructionHistoryStamp> m_reconstruction{};
        // Producer of the pixels presented by C. Retained C carries the
        // original accepted B stamp, including its serial and resolved extent.
        std::optional<ReconstructionHistoryStamp> m_presented_reconstruction{};
        FenceCompletionValue m_presented_picture_generation{kFenceValueNone};
        u32 m_presented_picture_slot{std::numeric_limits<u32>::max()};
        u64 m_presented_camera_revision{}, m_presented_camera_cut{}, m_presented_coverage_revision{};
        // Present only when stage B accepts the mode carried by the request.
        std::optional<bool> m_accepted_upsampling{};

        // Same actual-present proof for the selected jointly committed resident
        // state. CPU preparation frames and every non-present fate leave it empty.
        std::optional<GridParticlePresentationIdentity> m_presented_particles{};
        // The accepted live picture omitted the matching resident particles
        // because they were hidden or the field targets could not be allocated.
        std::optional<GridParticlePresentationIdentity> m_omitted_particles{};
        // C-stage inspection proof: the diagnostic actually drawn, the
        // matching submitted world identity, the captured camera revision and
        // the accepted C submission. Absent when no overlay was drawn.
        std::optional<LightingInspectionStamp> m_inspection{};
        u64 m_frame_id{0u};
        u64 m_surface_capture_sequence{}; // Nonzero only for an actual capture attempt.
        // Latest ACCEPTED submission value across A/B/C, independent of a
        // later stage's rejection and of presentation. A rejected resolve or
        // present leaves this at the scene submission's value.
        FenceCompletionValue m_submit_value{kFenceValueNone};
        // Ordered stage settlement. Every stage is present in the array;
        // un-attempted stages keep the rejected/none/success defaults.
        std::array<RenderStageResult, kRenderStageCount> m_stages{};
        // Active-presentation elapsed value this attempt consumed (echo of the
        // packet capture value, never a lane clock read).
        TimeSpan m_active_elapsed{};
        // Surface return on the owner clock, independent of later result delivery.
        TimePoint m_present_return{};
        // Exact frame-fence retirement wait accumulated while executing this
        // frame (subset of the execution sample, zero when nothing blocked).
        TimeSpan m_gpu_wait{};
        std::error_code m_error{};
        std::error_code m_surface_capture_error{};
        bool m_dropped{false};
        ERenderFrameDrop m_drop_reason{ERenderFrameDrop::none};
        std::optional<EFrameSceneSource> m_scene_source{};
        bool m_surface_capture_attempted{};
        // Surface disposition, including loading UI. A selected B picture
        // has its own proof in m_presented_reconstruction.
        bool m_presented{false};
        // The selected B used the lighting settings of its producer request.
        bool m_presented_lighting_matches_request{};
        // Echoed from the request's reservation identity so the owner can
        // match/reserve exactly once; stale results never release another
        // run's credit (owner validates against its live epoch).
        u64 m_reservation_epoch{0u};
        u64 m_reservation_frame_id{0u};
        // Set when the lane's submit fate is FrameSettlement::kSubmitFailed
        // (possibly-executed submit): the frame is ambiguous, its credit is
        // quarantined, admission stops — never a silent normal release.
        bool m_submit_possibly_executed{false};
        // Font texture generation applied by this frame's encode (explicit
        // ownership acknowledgement for the client-published atlas).
        u64 m_ui_font_version_applied{0u};
        // Surface generation observed on the lane for this frame (feeds
        // the main-side capture mirror; the lane re-verifies every claim).
        WindowHandle m_surface_handle{};
        SurfaceGeneration m_surface_generation{kSurfaceGenerationNone};
        // Outstanding-settlement sweep outcome for this frame. Frame
        // success (no error) and sweep failure are distinguishable, so a
        // retirement failure never masquerades as a clean frame and a
        // failed frame never masks a retirement failure.
        std::error_code m_sweep_error{};
        // Lane-published GridPass staging outcome for the settled packet.
        // GPU retirement and CPU-consumption ack are distinct milestones:
        // this is the CPU-side milestone. The response channel treats every
        // rejected/cancelled/failed slot the same way — m_grid_stage_applied
        // stays false, and the per-slot ack manifest below round-trips
        // verbatim so the owner can classify the slot without consulting
        // the side state the William lane owns.
        bool m_grid_stage_applied{false};
        // CPU staging succeeded, even when bounded atlas publication is pending.
        // A reset already performed must not be replayed during that deferral.
        bool m_grid_staging_applied{false};
        u32 m_grid_staged_tiles{0u};
        u32 m_grid_cached_tiles{0u};
        // Per-slot consumption ack manifest, echoed from the request's
        // staged payload. The Game/colony side owns collection of the set;
        // the lane only round-trips it so every settlement outcome
        // (applied, obsolescence, minimized, cancellation, absorb-and-drop,
        // worker error) carries the same metadata.
        bool m_grid_reset_caches{false};
        bool m_grid_full_refresh{false};
        u64 m_grid_slab_revision{}; // confirmed stage-A acceptance; zero has no receipt
        u64 m_grid_ack_seed{0u};
        FrameReceipt m_receipt{};
        std::optional<WorldBoundary> m_world_boundary{};

        [[nodiscard]] std::span<const u32> gridAckChunkIds() const noexcept {
            return m_receipt.chunkIds();
        }
        [[nodiscard]] std::span<const u64> gridAckRevisions() const noexcept {
            return m_receipt.revisions();
        }
    };

    // Seed and intent are echoed before execution; the range becomes immutable
    // when the slot handle settles into a receipt.
    void stampFrameGridIntent(const RenderFrameRequest &request, RenderFrameResult &result) noexcept;

    // Independent control/wake path. Hints never wait; transactions explicitly
    // report full. Exit is additionally latched so it survives a full queue.
    struct RenderControl {
        enum class Kind : u8 {
            kWake,
            kExit,
            kConfigChanged,
            kReconfigureSurface,
            kGridWorld,
        };

        Kind m_kind{Kind::kWake};
        RenderSurfaceRequest m_surface_request{};
        std::shared_ptr<const GridWorldCommand> m_world_command{};
    };

    // Lane work: consumes one owned request, fills the result (submit
    // value, error, font ack). Runs exclusively on the lane. Must not
    // migrate Renderer ownership, resolve services, or touch platform.
    using RenderFrameExecutor =
        std23::move_only_function<std::error_code(const RenderFrameRequest &, RenderFrameResult &)>;

    // Completion sweep: retires fence work and reports the outstanding
    // count feeding the main-side admission hint. Runs on the lane.
    using RenderLaneSweep = std23::move_only_function<std::error_code(u32 &out_outstanding)>;

    // Owned operation executed ON the lane (startup/teardown or an explicitly
    // admitted device-owner action). No frame or draw target is required.
    using RenderLaneOperation = std23::move_only_function<std::error_code()>;

    /// False leaves the same admitted record pending; true or error settles it.
    using RenderLaneContinuation = std23::move_only_function<Expected<bool>()>;

    // ------------------------------------------------------------------
    // correlated owned lane operations
    // ------------------------------------------------------------------

    /// Opaque operation identity. Weak ownership retains only the admission's
    /// control block, never the lane or its resources. Caller-held stale tickets
    /// may therefore retain a control block after take. Copying a ticket does not
    /// grant a second consume; only its matching occupied slot may be taken.
    class RenderLaneOperationTicket {
    public:
        RenderLaneOperationTicket() noexcept;

    private:
        friend class RenderLane;

        struct Record;
        std::weak_ptr<Record> m_record{};
        u64 m_sequence{};
    };

    struct RenderLaneOperationCompletion {
        std::error_code m_operation_error{};
        /// Terminal transport status observed at take, separate from the
        /// original callback error/category. Neither status proves GPU completion.
        std::error_code m_transport_error{};
        bool m_ran{};
        bool m_cancel_requested{};
    };

    enum class ERenderLaneOperationStatus : u8 {
        invalid,
        pending,
        completed
    };

    struct RenderLaneOperationAvailability {
        bool m_live{};
        bool m_available{};
    };

    enum class ERenderLaneCancelDisposition : u8 {
        cancelled_before_run,
        running,
        /// The callback has returned, or queued cancellation has claimed it,
        /// but capture destruction has not yet granted no-further-access proof.
        settling,
        completed,
    };

    // Pure wake hint toward main (credit returned, operation settled, terminal
    // latched, exit acknowledged). May also run on the cancelling caller;
    // must only signal, never block.
    using RenderLaneWake = std23::move_only_function<void()>;

    // Main-side pump slice: native event collection + a bounded wait.
    // Runs on MAIN during sync handoffs / lane quiescence polling so the
    // platform stays serviced while a lane-owned resource retires.
    using RenderLanePumpSlice = std23::move_only_function<void()>;

    class RenderLane final {
    public:
        // Transport depths: 2 in-flight frames bound the backlog (pairwise
        // overlap with the 2-credit ledger), 4 results absorb completion
        // bursts, 8 controls absorb wake storms without ever blocking.
        static constexpr std::size_t kFrameDepth{2u};
        static constexpr std::size_t kResultDepth{4u};
        static constexpr std::size_t kControlDepth{8u};

        explicit RenderLane(const ITimerClock &clock = ITimerClock::steady(), FrameTrace *trace = nullptr);

        RenderLane(const RenderLane &) = delete;

        RenderLane &operator=(const RenderLane &) = delete;

        // Destructor stops, joins, then destroys any record still aboard
        // the transports (RawChannel runs no element dtors): every teardown
        // path — normal stop, join, or destruction with live work — leaves
        // no live record behind. The drain runs only after the worker is
        // proven gone, so it never races a live emitter, and it never
        // blocks on queue capacity (close() is never used on the
        // signalling path). A bounded-join timeout fail-stops (log +
        // terminate, consistent with the Application UNKNOWN policy)
        // instead of falling through into member teardown behind live
        // work.
        ~RenderLane() noexcept;

        [[nodiscard]] bool isRunning() const noexcept {
            return m_running.load(std::memory_order_acquire);
        }

        // Lane instance is single-use: start() succeeds once per instance
        // (already_connected while running, operation_not_permitted on
        // same-instance restart). A fresh instance is the restart path;
        // transports are drained/recreated, not recycled.
        // Returns the init error, if any (the worker is parked then).
        // Starts the worker and runs `init` on it synchronously (Renderer
        // init happens ON the lane, so its owner id is never migrated).
        [[nodiscard]] std::error_code start(
            RenderLaneOperation init, RenderFrameExecutor executor, RenderLaneSweep sweep, RenderLaneWake wake);

        // Late executor bind for owners constructed after start (derived
        // passes exist only after the base initialize). Must precede the
        // first submit; safe under the lane mutex.
        void setExecutor(RenderFrameExecutor executor, RenderFrameExecutor provision = {});

        void setSurfaceExecutor(RenderSurfaceExecutor executor);
        void setWorldExecutor(GridWorldExecutor executor);
        [[nodiscard]] std::error_code requestGridWorld(std::shared_ptr<const GridWorldCommand> command) noexcept;

        // One outstanding transaction, including its undrained ack. No frame
        // credit is charged. Full/busy -> bounded caller retry; stopped ->
        // operation_canceled. Success means queued, NEVER applied. Payload is
        // owned; no panel/scratch borrow. Ack uses drainResults + wakeMain.
        [[nodiscard]] std::error_code requestSurfaceReconfigure(RenderSurfaceRequest request) noexcept;

        // Nonblocking submit. Full -> device_or_resource_busy (drop the
        // frame, never fail the app); closed -> operation_canceled.
        [[nodiscard]] std::error_code submitFrame(
            FrameRequestHandle &handle, ERenderFrameDrop *drop_reason = nullptr) noexcept;

        [[nodiscard]] std::optional<FrameRequestHandle> reserveFrame(ERenderFrameDrop *drop_reason = nullptr) noexcept;
        [[nodiscard]] bool provisionFrameUi(const DetachedUiCapacity &capacity);

        // Convenience for producers with an already-built request.
        [[nodiscard]] std::error_code submitFrame(RenderFrameRequest request) noexcept;

        // An owner-lane operation cannot overlap an executing frame. With the
        // client suspended at the handoff, this also proves no queued frame
        // can still resolve the scene handles being detached.
        [[nodiscard]] bool hasQueuedFrames() const noexcept {
            return m_queued_frames.load(std::memory_order_acquire) != 0u;
        }

        // Nonblocking hint post (wake/exit/config only; surface requests must
        // use requestSurfaceReconfigure). Never blocks, never fails on capacity:
        // kExit additionally latches the exit atomic, so signalling exit
        // behind a full queue still terminates promptly.
        void postControl(RenderControl::Kind kind) noexcept;

        // One shared operation slot, including completed-but-unconsumed work.
        // Construct the callable's unique owner before entry. Non-admission
        // leaves that handle/callable intact; only the fixed owning handle moves
        // under the slot lock. Admission adds one record/control-block allocation,
        // in addition to the caller's callable allocation. Sequence exhaustion rejects
        // before wrap. There is no queue or frame credit and no new deadline.
        [[nodiscard]] Expected<RenderLaneOperationTicket> tryBeginOperation(
            std::unique_ptr<RenderLaneOperation> &operation);

        /// Same slot and take contract as a one-shot operation. The lane drives
        /// fence checks on idle/control wakes, including during stop.
        [[nodiscard]] Expected<RenderLaneOperationTicket> tryBeginContinuation(
            std::unique_ptr<RenderLaneContinuation> &operation);

        [[nodiscard]] std::error_code bindWorldBoundary(WorldBoundary boundary);
        [[nodiscard]] std::error_code sealWorldBoundary(const WorldUpdateTicket &ticket, bool resident_tick = false);
        // The committed solver rows have changed, but main has not yet
        // released the joint boundary. Retire offers for the old ticket.
        void noteTickPublication(const WorldUpdateTicket &ticket) noexcept;
        [[nodiscard]] std::error_code releaseWorldBoundary(const WorldUpdateTicket &ticket);
        void setEditorBoundary(WorldBoundary boundary) noexcept;
        [[nodiscard]] std::optional<ReleasedRedrawPermit> releasedRedrawPermit(
            const WorldUpdateTicket &writer) noexcept;
        [[nodiscard]] std::optional<ReleasedSceneStamp> releasedSceneForLive(const WorldBoundary &live) noexcept;
        void publishReleasedScene(std::optional<ReleasedSceneStamp> scene) noexcept;
        void revokeReleasedScene(const WorldUpdateTicket &ticket) noexcept;
        void retireWorldBoundary(WorldBoundary boundary) noexcept;

        // Expected absence means only this exact accepted ticket is pending.
        // Wrong, expired or consumed tickets fail without touching another slot.
        // Completion is published after callback/capture access ends, before
        // wakeMain; take releases the slot. Still available after lane stop.
        [[nodiscard]] Expected<std::optional<RenderLaneOperationCompletion>> takeOperation(
            const RenderLaneOperationTicket &ticket);

        // Blocking lifecycle boundary for an already admitted owned ticket.
        // Uses the existing pump slices and 30-second deadline. Completion keeps
        // actual invocation, operation result and terminal transport separate.
        // Timeout cancels/takes queued work; running/settling work is abandoned
        // and retains captures until actual settlement. A wait error is never
        // permission to destroy dependent resources or read callback outputs.
        // Ordinary frame/simulation service uses nonblocking take instead.
        [[nodiscard]] Expected<RenderLaneOperationCompletion> waitOperation(const RenderLaneOperationTicket &ticket);

        // Queued cancellation wins atomically, destroys captures outside locks,
        // then leaves a not-run completion requiring take. Running cancellation
        // records intent only; settling is not running or safe-to-release proof.
        // The original running result is retained. Stop does not cancel accepted
        // work by itself, and take/cancel remain available after stop.
        // Queued cancellation destroys captures on the cancelling caller; invoked
        // work destroys them on the lane. Captures must support either thread.
        [[nodiscard]] Expected<ERenderLaneCancelDisposition> cancelOperation(const RenderLaneOperationTicket &ticket);

        // Allocation/log-free eligibility observations. Neither consumes a result,
        // releases a slot nor proves GPU completion. Accepted tickets remain
        // observable after stop; completed-but-unconsumed slots stay unavailable.
        [[nodiscard]] ERenderLaneOperationStatus operationStatus(
            const RenderLaneOperationTicket &ticket) const noexcept;
        [[nodiscard]] RenderLaneOperationAvailability operationAvailability() const noexcept;

        // Install the main-side pump slice used while the caller waits for
        // a sync handoff or a parked worker to settle (oracle P2 teardown
        // protocol: keep required platform servicing alive while the render
        // lane quiesces; never block the pump in join-class waits).
        void setWaitPump(RenderLanePumpSlice pump);

        // Outcome of the lane's final post-exit sweep: the sweep that
        // retires submitted work after the frame loop stops. Completes the
        // lane report chain: per-frame m_error / m_sweep_error plus this
        // one final value summarises the retirement flood the steady
        // per-frame path may have missed.
        [[nodiscard]] std::error_code finalSweepError() const noexcept;

        // Teardown settle step (runs a sync handoff internally): nulls the
        // frame executor and drops every queued-but-unexecuted frame,
        // posting dropped results best-effort. Also disables surface-control
        // admission and settles queued controls as canceled acknowledgements
        // before returning; call before releasing callback-captured resources.
        // After this, no lane frame
        // can start, so surface/pass release may proceed. Idempotent.
        // Returns the handoff error (never swallows): `out_operation_ran`
        // distinguishes acknowledged completion from handoff failure; the
        // teardown caller retains/escalates via first-error discipline.
        [[nodiscard]] std::error_code drainQueuedFrames(bool *out_operation_ran = nullptr) noexcept;

        // Drains posted results into `out` (best effort, nonblocking).
        // Returns the first drained error, if any; empty drain is success.
        [[nodiscard]] std::error_code drainResults(Array<RenderFrameResult> &out) noexcept;

        // Main-side admission hint (ledger stays the truth on the lane):
        // outstanding submitted-but-uncompleted frames as last swept. Hint
        // only — never drives lane park or retirement decisions.
        [[nodiscard]] u32 inflightEstimate() const noexcept {
            return m_inflight_estimate.load(std::memory_order_acquire);
        }

        // Latched terminal failure (quarantine/device-loss class), if any.
        // Hints only: the caller rechecks persistent state, never trusts
        // this alone for lifetime decisions.
        [[nodiscard]] std::error_code terminalError() const noexcept;

        [[nodiscard]] u64 submittedCount() const noexcept {
            return m_submitted_count.load(std::memory_order_acquire);
        }

        [[nodiscard]] u64 droppedCount() const noexcept {
            return m_dropped_count.load(std::memory_order_acquire);
        }

        // Teardown protocol step: stop admission + signal exit + wake, then
        // join. Never blocks on queue capacity. The lane settles admitted
        // packets on its way out (discards unsubmitted, posts dropped
        // results best-effort); submitted work retires through the finish
        // operation below or the later Renderer shutdown.
        void requestStop() noexcept;

        // Pump-compatible join: bounded wait slices invoke the installed
        // wait pump so the platform stays serviced while the worker
        // quiesces. Escalation is bounded: on the deadline the first
        // error (and the terminal class) is latched, pumping stops, and
        // no live resource is freed on timeout — the caller keeps
        // ownership of the lane and must not release behind it.
        std::error_code join() noexcept;

    private:
        // Invokes the installed pump slice after moving it out from
        // under the pump mutex and restoring it before returning, so a
        // later wait slice still finds the slice installed (no lock is
        // held across the pump call itself).
        void invokePumpSlice_() noexcept;

        void runLane_() noexcept;

        void handleFrameEvent_() noexcept;
        [[nodiscard]] FrameRequestHandle takeFrame_(const RawChannel::Record &record) noexcept;
        void dropFrame_(FrameRequestHandle handle) noexcept;

        // Returns true when any control message was serviced.
        bool handleControlEvent_() noexcept;

        [[nodiscard]] Expected<RenderLaneOperationTicket> admitOperation_(
            std::unique_ptr<RenderLaneOperation> *operation, std::unique_ptr<RenderLaneContinuation> *continuation);

        // Caller holds m_sync_mutex and an independent owning record reference.
        [[nodiscard]] std::optional<RenderLaneOperationCompletion> consumeOperationLocked_(
            const std::shared_ptr<RenderLaneOperationTicket::Record> &record) noexcept;

        // Capture destruction has already finished outside every internal lock.
        void completeOperation_(const std::shared_ptr<RenderLaneOperationTicket::Record> &record) noexcept;

        /// Returns true while a retained continuation still owns an unfinished phase.
        bool runOperationIfPending_() noexcept;

        // One logical retirement sweep for the current moment: retires
        // fence work ON the lane and refreshes the main-side admission
        // estimate as (queued + executing + outstanding-swept). Runs from
        // the frame, control, and idle wake paths so retirement never
        // depends on new frame arrival.
        void sweepEstimateOnLane_() noexcept;

        // Recompute the admission estimate from the live reservation
        // window (queued + executing + outstanding-swept). Lane thread only:
        // single writer; the producer charges the queued counter but never
        // publishes the aggregate.
        void refreshEstimate_() noexcept;

        void noteFirstError_(std::error_code error) noexcept;

        void setTerminal_(std::error_code error) noexcept;

        // Durable settlement path: results never shed on capacity. When the
        // bounded result channel is full they overflow into this stash
        // (preserving order) and drainResults surfaces them — the owner's
        // per-slot acks, reset re-arms, and diagnostics stay exactly-once.
        std::mutex m_result_stash_mutex{};
        Array<RenderFrameResult> m_result_stash{};
        std::atomic<u64> m_results_stashed{0u};

        void wakeMain_() noexcept;

        // Reliable result post: channel first, stash on capacity, flush the
        // stash before every post. Never drops a settlement. Takes the
        // record by rvalue reference: results carry owned arrays, so every
        // caller moves (never copies) into the post.
        void postResult_(RenderFrameResult &&result) noexcept;

        // Consumer-side destroy pass over all three transports: pops every
        // remaining record and runs its dtor (queued requests, undrained
        // results, control hints). Nonblocking and allocation-free; runs
        // only with no live emitter (worker joined), so it never races
        // production or consumption.
        void drainTransportsDestroy_() noexcept;

        // Channels precede the thread so reverse-destruction joins the
        // worker BEFORE its transports die (emitters joined first).
        SharedRawChannelPtr m_frames{};
        SharedRawChannelPtr m_results{};
        SharedRawChannelPtr m_controls{};
        FrameRequestSlots m_frame_slots{};

        std::atomic<bool> m_running{false};
        // A lane instance is single-use: queued frames and results survive
        // as transport bytes, so a restart on the same instance would replay
        // or skip them invisibly. Epoch filtering cannot fix this — the
        // transports are recycled rather than recreated. A fresh lane must
        // be constructed (Application does); restart fails closed.
        std::atomic<bool> m_started_once{false};
        // Set once the worker has left runLane_(); lets join() poll for
        // completion across bounded slices without timed-join support.
        std::atomic<bool> m_worker_finished{false};
        std::atomic<bool> m_exit_requested{false};

        std::mutex m_callback_mutex{};
        RenderFrameExecutor m_executor{};
        RenderFrameExecutor m_provision{};
        RenderSurfaceExecutor m_surface_executor{};
        GridWorldExecutor m_world_executor{};
        bool m_world_command_pending{false};
        // Protected by the existing result-stash mutex. Released only when
        // main consumes the control ack; therefore ack storage stays bounded.
        bool m_surface_transaction_pending{false};
        RenderLaneSweep m_sweep{};
        RenderLaneWake m_wake{};

        // All admissions share exactly one occupied operation record.
        // The mutex publishes inputs to the lane and completed values to take.
        mutable std::mutex m_sync_mutex{};
        std::condition_variable m_sync_condition{};
        std::shared_ptr<RenderLaneOperationTicket::Record> m_operation_record{};
        std::optional<WorldBoundary> m_world_boundary{};
        std::optional<WorldUpdateTicket> m_world_writer{};
        WorldBoundary m_editor_boundary{};
        std::optional<ReleasedSceneStamp> m_released_scene_admission{};
        SurfaceIdentity m_scene_surface{};
        bool m_released_scene_revoked{};
        enum class ETickPhase : u8 {
            none,
            pending,
            published
        };
        ETickPhase m_tick_phase{};
        [[nodiscard]] std::optional<ReleasedRedrawPermit> releasedRedrawPermitLocked_(
            const WorldUpdateTicket &writer) const noexcept;
        [[nodiscard]] ERenderFrameDrop frameAdmission_(const RenderFrameRequest &request) const noexcept;
        void traceFrameAdmission_(
            const RenderFrameRequest &request, const char *phase, const char *reason, bool writer_sealed, bool worker,
            std::optional<TimePoint> enqueue_time = {}) const noexcept;
        u64 m_operation_sequence{};
        // Set by requestStop: no new owned operation is accepted afterwards,
        // so a release can never be posted behind the exit it precedes.
        std::atomic<bool> m_stop_initiated{false};
        std::atomic<bool> m_surface_admission_closed{false};

        std::atomic<u32> m_inflight_estimate{0u};
        std::atomic<u32> m_last_sweep_outstanding{0u};
        // Reservation-before-construction: submitted-but-not-started and
        // executing-but-not-retired windows folded into the admission
        // estimate so main never admits a frame under a stale stale slot.
        std::atomic<u64> m_queued_frames{0u};
        std::atomic<u64> m_executing_frames{0u};
        std::atomic<u64> m_submitted_count{0u};
        std::atomic<u64> m_dropped_count{0u};
        const ITimerClock &m_execution_clock;
        FrameTrace *const m_frame_trace;
        // First lane error + terminal class as generic errc values (0 =
        // none); reconstructed with the generic category on read.
        std::atomic<int> m_first_error{0};
        std::atomic<int> m_terminal_error{0};
        std::atomic<int> m_final_sweep_error{0};

        // Main-side pump slice (see setWaitPump).
        std::mutex m_pump_mutex{};
        RenderLanePumpSlice m_pump_slice{};

        // Declared LAST so reverse destruction destroys the join FIRST: the
        // worker is joined while every mutex/cv/callback/atomic it may
        // touch is still alive (previously the join happened after those
        // members died — a use-after-destroy on the worst path).
        std::jthread m_thread{};
    };
}
