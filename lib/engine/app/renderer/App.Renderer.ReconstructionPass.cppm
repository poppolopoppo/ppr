export module engine.app:renderer.reconstruction_pass;

import :renderer.frame_fence;
import :renderer.presentation;
import :renderer.types;
import :scene.camera;

import engine.core;
import engine.math;
import engine.rhi;
import engine.shader;
import std;

export namespace pP {
    // ------------------------------------------------------------------
    // value-only accepted-history observation
    // ------------------------------------------------------------------

    /// Copyable proof of the reconstruction history role committed by one
    /// accepted stage-B submission. `m_reset` is true only when that frame's
    /// beginFrame chose a fresh history (first frame, world/camera cut or any
    /// W/P/R/S/B change, or a return from the 1x history bypass); it never
    /// transfers GPU storage.
    struct ReconstructionHistoryStamp {
        GridWorldIdentity m_world{};
        u64 m_frame{};
        PresentationGrid m_grid{};
        u32 m_index{};
        u32 m_phase{};
        bool m_established{};
        bool m_reset{};
    };
    static_assert(sizeof(ReconstructionHistoryStamp) == 80u and alignof(ReconstructionHistoryStamp) == 8u);

    // ------------------------------------------------------------------
    // always-on temporal Hable reconstruction
    // ------------------------------------------------------------------
    // Owns the padded 4x scene target and the single-sample resolved history
    // pair. `beginFrame` proposes the next phase and the resources for one
    // frame; `prepare` reconstructs into the proposed write history in the
    // same stage-B command buffer post-processing reads. Only an accepted
    // stage-B `notifySubmitted` commits the camera, padded grid, camera-cut
    // generation, history role and phase. Ordinary pan/zoom reprojects;
    // world replacement, an explicit camera cut or any W/P/R/S/B change
    // resets. Exposure, bloom and sky-hour live outside this pass and never
    // reset history.

    class ReconstructionPass final {
    public:
        // Standard 4x sample pattern in raster top-left pixel coordinates.
        // Mirrored by hable_temporal.slang.
        static constexpr u32 kSampleCount{4u};
        static constexpr u32 kPhaseCount{4u};
        // Width of the probe key's accepted-cycle field. The pass owns the counter
        // and wraps it to exactly this many bits, so the packed word is never
        // truncated; GridPass::kFrameSamplingCycleMask mirrors it.
        static constexpr u32 kCommittedCycleMask{0xffu};
        static constexpr float kMotionFloorPixels{0.1f};
        static constexpr float kMotionRangePixels{0.4f};
        static constexpr float kMinCurrentWeight{0.05f};
        static constexpr float kMaxCurrentWeight{0.25f};

        [[nodiscard]] std::error_code initialize(
            IShaderService &shader_service, const std::filesystem::path &content_dir);
        [[nodiscard]] std::error_code shutdown();
        [[nodiscard]] std::error_code notifyDeviceLost() noexcept;

        // Chooses the frame extents/resources and proposes the next phase
        // without committing history. `camera` is the unjittered snapshot
        // whose framing describes the window. Zero framebuffer extents are
        // caller suspension and are rejected rather than fabricated.
        [[nodiscard]] std::error_code beginFrame(
            rhi::IDevice &device, const CameraSnapshot &camera, const PresentationGrid &grid, GridWorldIdentity world,
            u64 camera_cut, FenceCompletionValue completed, bool pixel_debug = false);

        // At 4x the scene camera and raster include the physical guard, while
        // window/resolved/backing stay logical. At 1x only the resolved raster
        // is rendered, with original framing. Valid after beginFrame.
        [[nodiscard]] const CameraSnapshot &sceneCamera() const noexcept;
        [[nodiscard]] float2 materialGradientScale() const noexcept;
        [[nodiscard]] PresentationGrid effectiveGrid() const noexcept;
        [[nodiscard]] rhi::ITexture &sceneTexture() const noexcept;

        // Resolves into Hable history at 4x, or exposes the 1x scene as-is.
        // `resolved()` is readable by post-processing in the same stage B.
        [[nodiscard]] std::error_code prepare(const PreRenderContext &context);
        [[nodiscard]] ResolvedHdrView resolved() const;
        // Returns the written history and scene target to their reader/writer
        // states for post-processing and the next stage A.
        [[nodiscard]] std::error_code finalize(const PreRenderContext &context);

        // Pins the stage-A scene writer even when stage B is rejected.
        void notifySceneSubmitted(FenceCompletionValue submit_value) noexcept;
        // Accepted stage-B settlement: commits camera, padded grid, camera
        // cut, history role and phase. Definitely unsubmitted work commits
        // nothing.
        void notifySubmitted(FenceCompletionValue submit_value) noexcept;
        void discardUnsubmitted() noexcept;
        [[nodiscard]] std::error_code collectCompleted(FenceCompletionValue completed);

        // Read only after stage B has accepted a scene.
        [[nodiscard]] bool committedUpsampling() const noexcept {
            return not m_committed.m_pixel_debug;
        }

        // ------------------------------------------------------------------
        // committed sampling state
        // ------------------------------------------------------------------
        // Sampling state of the last accepted stage-B frame, for passes that
        // reconstruct the display field. `m_history_usable` is false at 1x, on a
        // reset frame and before the first acceptance, so a consumer packs a zero
        // key and stays on the deterministic reader. Rejecting or holding a frame
        // commits nothing, so the state a rejected attempt would have used never
        // reaches a reader.
        //
        // `m_cycle` counts accepted updates only, wraps at eight bits and is the
        // only temporal state the probe draw may use: it is never seeded from the
        // frame number, the wall clock or a submission count, so a replayed frame
        // sequence reproduces the same draws.
        struct CommittedSamplingState {
            u32 m_phase{};
            u32 m_cycle{};
            bool m_history_usable{};
        };
        [[nodiscard]] CommittedSamplingState committedSamplingState() const noexcept {
            return {m_phase, m_cycle, m_history_established and not m_history_reset};
        }

        // ------------------------------------------------------------------
        // tests-only committed-state observations
        // ------------------------------------------------------------------
        // Accepted stage-B state. It moves only on notifySubmitted, so a test
        // can prove an accepted resolve commits exactly once and a later
        // rejected attempt commits nothing.
        /// Value-only committed history observation for the frame result.
        /// Must be called after `notifySubmitted`/`discardUnsubmitted` has
        /// settled the frame; it reads no GPU resource.
        [[nodiscard]] ReconstructionHistoryStamp historyStamp() const noexcept {
            PresentationGrid grid = m_history_grid;
            if (m_committed.m_pixel_debug) {
                grid.m_raster = grid.m_resolved;
                grid.m_backing = grid.m_resolved;
            }

            return ReconstructionHistoryStamp{
                .m_world = m_history_world,
                .m_grid = grid,
                .m_index = m_history_index,
                .m_phase = m_phase,
                .m_established = m_history_established,
                .m_reset = m_history_reset};
        }
        [[nodiscard]] bool historyEstablishedForTest() const noexcept {
            return m_history_established;
        }
        [[nodiscard]] u32 acceptedPhaseForTest() const noexcept {
            return m_phase;
        }
        [[nodiscard]] u32 historyIndexForTest() const noexcept {
            return m_history_index;
        }
        [[nodiscard]] GridWorldIdentity historyWorldForTest() const noexcept {
            return m_history_world;
        }
        [[nodiscard]] FenceCompletionValue historyUseForTest() const noexcept {
            return m_committed.m_history_use;
        }
        // Read-only committed textures for non-contamination evidence. The
        // caller must prove GPU completion (renderer/host wait) before reading.
        // The accepted scene target exists even in 1x mode without history.
        [[nodiscard]] rhi::ITexture *sceneTextureForTest() const noexcept {
            return m_committed.m_scene.get();
        }
        [[nodiscard]] rhi::ITexture *historyTextureForTest() const noexcept {
            return m_history_established ? m_committed.m_history[m_history_index].get() : nullptr;
        }

    private:
        // ------------------------------------------------------------------
        // frame allocations and pending/committed history
        // ------------------------------------------------------------------
        struct FrameResources {
            rhi::ComPtr<rhi::ITexture> m_scene{};
            rhi::ComPtr<rhi::ITextureView> m_scene_view{};
            std::array<rhi::ComPtr<rhi::ITexture>, 2> m_history{};
            std::array<rhi::ComPtr<rhi::ITextureView>, 2> m_history_views{};
            int2 m_scene_extent{zero_v};
            int2 m_backing_extent{zero_v};
            FenceCompletionValue m_scene_use{kFenceValueNone};
            FenceCompletionValue m_history_use{kFenceValueNone};
            bool m_pixel_debug{};
        };

        // beginFrame proposes these values; prepare consumes them. Nothing here
        // changes the committed history until notifySubmitted.
        struct PendingFrame {
            CameraSnapshot m_scene_camera{};
            CameraSnapshot m_camera{};
            PresentationGrid m_grid{};
            GridWorldIdentity m_world{};
            u64 m_camera_cut{};
            u32 m_root{};
            u32 m_write_index{};
            u32 m_previous_index{1u};
            u32 m_phase{};
            bool m_history_valid{};
            bool m_tentative{};
            bool m_active{};
            bool m_prepared{};
        };

        [[nodiscard]] static CameraSnapshot makeSceneCamera_(
            const CameraSnapshot &camera, const PresentationGrid &grid, float2 jitter, bool pixel_debug) noexcept;
        [[nodiscard]] static float2 phaseJitter_(u32 phase) noexcept;
        [[nodiscard]] static bool matchesExtents_(
            const FrameResources &resources, const PresentationGrid &grid, bool pixel_debug) noexcept;

        [[nodiscard]] std::error_code createPrograms_(
            IShaderService &shader_service, rhi::IDevice &device, const std::filesystem::path &content_dir);
        [[nodiscard]] Expected<FrameResources> createResources_(
            rhi::IDevice &device, const PresentationGrid &grid, bool pixel_debug) const;
        void deferResources_(FrameResources &&resources) noexcept;
        [[nodiscard]] FrameResources &pendingResources_() noexcept;
        [[nodiscard]] const FrameResources &pendingResources_() const noexcept;
        void releaseGpuResources_() noexcept;

        // ------------------------------------------------------------------
        // program and pass state
        // ------------------------------------------------------------------
        struct ResolveKernel {
            rhi::ComPtr<rhi::IShaderProgram> m_program{};
            rhi::ComPtr<rhi::IComputePipeline> m_pipeline{};
            // One root per fence-protected frame slot, never mutated in flight.
            std::array<rhi::ComPtr<rhi::IShaderObject>, kFrameRingSlots> m_roots{};
        };

        [[nodiscard]] static std::error_code encodeDispatch_(
            const ResolveKernel &kernel, u32 root, int2 extent, const PreRenderContext &context);

        ResolveKernel m_resolve{};

        DeferredReleaseQueue m_deferred_releases{};

        // Accepted committed pair. A pending frame with different extents uses
        // a tentative pair instead; the committed pair is retired only after
        // acceptance, and a definite discard retires only the tentative pair.
        FrameResources m_committed{};
        std::optional<FrameResources> m_tentative{};

        // Committed accepted state. The phase and previous camera only move on
        // an accepted stage-B submission.
        PresentationGrid m_history_grid{};
        CameraSnapshot m_history_camera{};
        GridWorldIdentity m_history_world{};
        u64 m_history_camera_cut{};
        u32 m_history_index{};
        u32 m_phase{};
        // Accepted updates only; steps once per committed frame and wraps at
        // kCommittedCycleMask.
        u32 m_cycle{};
        bool m_history_established{};
        bool m_history_reset{};

        // Per-frame root objects and the retirement cursor. Nothing is
        // destroyed before its readers complete.
        std::array<FenceCompletionValue, kFrameRingSlots> m_root_use{};
        u32 m_root_cursor{};

        PendingFrame m_pending{};
        bool m_ready{};
    };
} // namespace pP
