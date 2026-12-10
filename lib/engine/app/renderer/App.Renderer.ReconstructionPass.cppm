export module engine.app:renderer.reconstruction_pass;

import :renderer.frame_fence;
import :renderer.presentation;
import :renderer.types;
import :renderer.world_lighting_pass;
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
    /// resolve used fresh history (first frame, world/camera cut, extent or
    /// coverage revision change, or return from 1x); it transfers no GPU storage.
    struct ReconstructionHistoryStamp {
        GridWorldIdentity m_world{};
        u64 m_frame{};
        u64 m_presentation_serial{};
        PresentationGrid m_grid{};
        u32 m_index{};
        u32 m_phase{};
        bool m_established{};
        bool m_reset{};
    };
    static_assert(sizeof(ReconstructionHistoryStamp) == 88u and alignof(ReconstructionHistoryStamp) == 8u);

    // ------------------------------------------------------------------
    // always-on temporal Hable reconstruction
    // ------------------------------------------------------------------
    // The owner lane stages A into a fenced color/depth slot, then gives the
    // accepted scene a serial. B may bind the sole history pair only for the
    // oldest unresolved serial. Acceptance commits the history role, camera
    // and phase; decline removes the serial; ambiguous submission stops admission.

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

        struct SceneInputs {
            struct Shading {
                float m_refraction_strength{};
                float m_subsurface_strength{};
                float m_dispersion_strength{};
                float m_rim_reach{};
                SceneRenderSettings m_scene{};

                [[nodiscard]] bool operator==(const Shading &) const noexcept = default;
            };

            // The caller supplies this only when it can identify the opaque
            // content being sampled. Live actor replacement has no such key.
            struct RepeatableInterface {
                FenceCompletionValue m_actors{kFenceValueNone};
                WorldLightingControls m_lighting{};
                std::array<u32, 12u> m_grid_tuning{};
                i32 m_sky_hour{-1};

                [[nodiscard]] bool operator==(const RepeatableInterface &) const noexcept = default;
            };

            // Confirmed by the scene draw. This affects history reuse, not raster jitter.
            std::optional<GridParticlePresentationIdentity> m_stationary_particles{};
            std::optional<RepeatableInterface> m_repeatable_interface{};
            // The held interface mean belongs to this exact published scene.
            ReleasedSceneStamp m_released_scene{};
            u64 m_coverage_revision{};
            float m_cell_size_m{1.0f};
            float m_backdrop_world_z{};
            Shading m_shading{};
        };

        // Chooses the frame extents/resources and proposes the next phase
        // without committing history. `camera` is the unjittered snapshot
        // whose framing describes the window. Zero framebuffer extents are
        // caller suspension and are rejected rather than fabricated.
        [[nodiscard]] std::error_code beginFrame(
            rhi::IDevice &device, const CameraSnapshot &camera, const PresentationGrid &grid, GridWorldIdentity world,
            u64 camera_cut, FenceCompletionValue completed, bool pixel_debug = false);
        [[nodiscard]] std::error_code beginFrame(
            rhi::IDevice &device, const CameraSnapshot &camera, const PresentationGrid &grid, GridWorldIdentity world,
            u64 camera_cut, FenceCompletionValue completed, bool pixel_debug, SceneInputs inputs,
            bool provisioned = false);

        [[nodiscard]] std::error_code provisionFrame(
            rhi::IDevice &device, const PresentationGrid &grid, FenceCompletionValue completed, bool pixel_debug);

        // At 4x the scene camera and raster include the physical guard, while
        // window/resolved/backing stay logical. At 1x only the resolved raster
        // is rendered, with original framing. Valid after beginFrame.
        [[nodiscard]] const CameraSnapshot &sceneCamera() const noexcept;
        [[nodiscard]] float2 materialGradientScale() const noexcept;
        /// The visible window in jittered scene raster coordinates, excluding padding.
        [[nodiscard]] rhi::Viewport sceneWindowViewport() const noexcept;
        [[nodiscard]] PresentationGrid effectiveGrid() const noexcept;
        [[nodiscard]] rhi::ITexture &sceneTexture() const noexcept;
        [[nodiscard]] rhi::ITextureView &sceneDepthView() const noexcept;
        // Borrowed from the staged scene. Pixel debug has no temporal attachments.
        [[nodiscard]] rhi::ITextureView *sceneMotionView() const noexcept;
        // Enable the staged scene's motion attachment and name the history its vectors read.
        void stageMotionBaseline(u64 serial) noexcept;

        struct SceneMotionReference {
            SceneMotionProjection m_projection{};
            u64 m_serial{};
        };

        [[nodiscard]] SceneMotionReference stagedMotionReference() const noexcept;
        [[nodiscard]] GridParticleMotionFrame &stagedParticleMotionFrame() noexcept;
        [[nodiscard]] const GridParticleMotionAcceptance &acceptedParticleMotion() const noexcept;
        void stageParticleDrawnClasses(u32 classes) noexcept;

        // After the opaque pass has ended, copy all native samples into the
        // staged scene slot. The live attachment returns to DepthWrite.
        [[nodiscard]] Expected<rhi::ITextureView *> snapshotOpaqueDepth(const PreRenderContext &context);
        // Empty when the optional targets are unsupported or cannot be admitted.
        [[nodiscard]] Expected<std::optional<std::array<rhi::ITextureView *, 2u>>> prepareParticleLayers(
            const PreRenderContext &context);

        // Resolves into Hable history at 4x, or exposes the 1x scene as-is.
        // Only the oldest accepted scene is eligible; a newer scene can retry.
        // `resolved()` is readable in that same stage B on the graphics queue.
        [[nodiscard]] std::error_code prepare(const PreRenderContext &context, u64 serial);
        [[nodiscard]] ResolvedHdrView resolved() const;
        // Returns the written history and scene target to their reader/writer
        // states for post-processing and the next stage A.
        [[nodiscard]] std::error_code finalize(const PreRenderContext &context);

        // Pins the stage-A scene writer and returns its distinct producer serial.
        [[nodiscard]] u64 notifySceneSubmitted(FenceCompletionValue submit_value) noexcept;
        // Corrects tentative history inputs after A declines the particle draw.
        // The already selected raster jitter remains the one sampled by B.
        void omitStagedStationaryParticles() noexcept;
        // Accepted stage-B settlement: commits camera, padded grid, camera
        // cut, history role and phase. Definitely unsubmitted work commits
        // nothing.
        void notifySubmitted(FenceCompletionValue submit_value, u64 serial) noexcept;
        // Discard a definitely unsubmitted A, or irrevocably decline B for serial.
        void discardUnsubmitted() noexcept;
        void discardUnsubmitted(u64 serial) noexcept;
        void stopAdmission() noexcept;
        [[nodiscard]] std::error_code collectCompleted(FenceCompletionValue completed);

        // Read only after stage B has accepted a scene.
        [[nodiscard]] bool committedUpsampling() const noexcept {
            return m_history_established;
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
            if (not m_history_established) {
                grid.m_raster = grid.m_resolved;
                grid.m_backing = grid.m_resolved;
            }

            return ReconstructionHistoryStamp{
                .m_world = m_history_world,
                .m_presentation_serial = m_history_serial,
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
            return m_committed_scene_texture.get();
        }
        [[nodiscard]] rhi::ITexture *historyTextureForTest() const noexcept {
            return m_history_established ? m_committed.m_history[m_history_index].get() : nullptr;
        }

        void setParticleLayerHeadroomForTest(
            std::optional<u64> headroom, std::optional<u32> fail_after_allocations = std::nullopt) noexcept;
        [[nodiscard]] bool hasParticleLayerBackingForTest() const noexcept;

    private:
        // ------------------------------------------------------------------
        // frame allocations and pending/committed history
        // ------------------------------------------------------------------
        using ParticleViews = std::array<rhi::ComPtr<rhi::ITextureView>, 2u>;

        struct SceneSlot {
            rhi::ComPtr<rhi::ITexture> m_color{};
            rhi::ComPtr<rhi::ITextureView> m_color_view{};
            rhi::ComPtr<rhi::ITexture> m_depth{};
            rhi::ComPtr<rhi::ITextureView> m_depth_view{};
            rhi::ComPtr<rhi::ITexture> m_motion{};
            rhi::ComPtr<rhi::ITextureView> m_motion_view{};
            rhi::ComPtr<rhi::ITextureView> m_opaque_depth_snapshot{};
            rhi::ComPtr<rhi::ITextureView> m_particle_underlay{};
            ParticleViews m_particle_layers{};
            ParticleViews m_particle_history{};
            GridParticleMotionFrame m_particle_motion{};
            CameraSnapshot m_scene_camera{};
            CameraSnapshot m_camera{};
            GridWorldIdentity m_world{};
            SceneInputs m_inputs{};
            u64 m_camera_cut{};
            u64 m_serial{};
            u64 m_motion_baseline{};
            FenceCompletionValue m_last_use{kFenceValueNone};
            FenceCompletionValue m_scene_submit{kFenceValueNone};
            PresentationGrid m_grid{};
            PresentationGrid m_effective_grid{};
            u32 m_raster_phase{};
            bool m_pixel_debug{};
            bool m_provisioned{};
            bool m_motion_enabled{};
            bool m_particle_layers_written{};
        };

        struct HistoryResources {
            std::array<rhi::ComPtr<rhi::ITexture>, 2> m_history{};
            std::array<rhi::ComPtr<rhi::ITextureView>, 2> m_history_views{};
            std::array<rhi::ComPtr<rhi::ITexture>, 2> m_visibility{};
            std::array<rhi::ComPtr<rhi::ITextureView>, 2> m_visibility_views{};
            FenceCompletionValue m_history_use{kFenceValueNone};
            int2 m_backing_extent{zero_v};
        };

        // Only the admitted B writer can select history roles and a shader root.
        struct PendingWriter {
            u32 m_scene{kFrameRingSlots};
            u32 m_root{};
            u32 m_write_index{};
            u32 m_phase{};
            bool m_history_valid{};
            bool m_prepared{};
        };

        [[nodiscard]] static CameraSnapshot makeSceneCamera_(
            const CameraSnapshot &camera, const PresentationGrid &grid, float2 jitter, bool pixel_debug) noexcept;
        [[nodiscard]] static float2 phaseJitter_(u32 phase) noexcept;
        [[nodiscard]] bool historyMatches_(const SceneSlot &scene) const noexcept;
        [[nodiscard]] u32 oldestScene_() const noexcept;

        [[nodiscard]] std::error_code createPrograms_(
            IShaderService &shader_service, rhi::IDevice &device, const std::filesystem::path &content_dir);
        [[nodiscard]] static Expected<PresentationGrid> effectiveGrid_(
            rhi::IDevice &device, const PresentationGrid &grid, bool pixel_debug);
        [[nodiscard]] static bool sceneTexturesMatch_(const SceneSlot &slot, int2 extent, bool pixel_debug) noexcept;
        [[nodiscard]] std::error_code ensureSceneTextures_(
            rhi::IDevice &device, SceneSlot &slot, int2 extent, bool pixel_debug);
        [[nodiscard]] Expected<bool> provisionParticleLayers_(
            rhi::IDevice &device, SceneSlot &slot, ParticleViews &history);
        [[nodiscard]] static Expected<HistoryResources> createHistory_(rhi::IDevice &device, int2 extent);
        void deferHistory_(HistoryResources &&resources) noexcept;
        [[nodiscard]] const HistoryResources &writerHistory_() const noexcept;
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
        ResolveKernel m_layered_resolve{};

        DeferredReleaseQueue m_deferred_releases{};

        // Accepted committed pair. A pending frame with different extents uses
        // a tentative pair instead; the committed pair is retired only after
        // acceptance, and a definite discard retires only the tentative pair.
        HistoryResources m_committed{};
        std::optional<HistoryResources> m_provisioned_history{};
        std::optional<HistoryResources> m_tentative{};

        // float4 records preserve a 16-byte constant-buffer array stride on
        // both backends; zw are reserved zero.
        std::array<float4, kSampleCount> m_sample_positions{
            float4{zero_v}, float4{zero_v}, float4{zero_v}, float4{zero_v}};
        std::array<SceneSlot, kFrameRingSlots> m_scenes{};
        rhi::ComPtr<rhi::ITexture> m_committed_scene_texture{};
        u64 m_last_scene_serial{};
        u32 m_staged_scene{kFrameRingSlots};
        u32 m_scene_cursor{};
        u32 m_scene_sample_quality{};

        // Committed accepted state. The phase and previous camera only move on
        // an accepted stage-B submission.
        float4x4 m_history_view_projection{identity_v};
        float4x4 m_history_jittered_view_projection{identity_v};
        PresentationGrid m_history_grid{};
        GridWorldIdentity m_history_world{};
        std::optional<GridParticlePresentationIdentity> m_history_stationary_particles{};
        std::optional<SceneInputs::RepeatableInterface> m_history_repeatable_interface{};
        ReleasedSceneStamp m_history_released_scene{};
        GridParticleMotionAcceptance m_history_particles{};
        ParticleViews m_committed_particle_history{};
        u64 m_history_camera_cut{};
        u64 m_history_coverage_revision{};
        u64 m_history_serial{};
        float m_history_eye_z{};
        SceneInputs::Shading m_history_shading{};
        u32 m_history_index{};
        u32 m_phase{};
        u32 m_history_raster_phase{};
        // Accepted updates only; steps once per committed frame and wraps at
        // kCommittedCycleMask.
        u32 m_cycle{};
        bool m_history_established{};
        bool m_history_reset{};

        // Per-frame root objects and the retirement cursor. Nothing is
        // destroyed before its readers complete.
        std::array<FenceCompletionValue, kFrameRingSlots> m_root_use{};
        std::array<FenceCompletionValue, kFrameRingSlots> m_layered_root_use{};
        std::array<rhi::ComPtr<rhi::ITextureView>, kFrameRingSlots> m_layered_root_history{};
        u32 m_root_cursor{};

        struct LayerDenial {
            u64 m_scene_serial{};
            PresentationGrid m_grid{};
        };

        std::optional<LayerDenial> m_layer_denial{};
        std::optional<u64> m_layer_headroom_for_test{};
        std::optional<u32> m_layer_failure_after_for_test{};
        PendingWriter m_writer{};
        bool m_admission_stopped{};
        bool m_ready{};
    };
} // namespace pP
