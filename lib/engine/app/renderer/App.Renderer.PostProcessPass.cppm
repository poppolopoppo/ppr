module;

export module engine.app:renderer.post_process_pass;

import :renderer;
import :renderer.frame_fence;
import :renderer.presentation;
import :renderer.reconstruction_pass;
import :renderer.types;
import :renderer.world_lighting_pass;
import :window.viewport;

import engine.core;
import engine.math;
import engine.rhi;
import engine.shader;
import std;

export namespace pP {
    // ------------------------------------------------------------------
    // independent post-processing owner
    // ------------------------------------------------------------------
    // Consumes an immutable resolved scene-linear HDR view and owns exposure
    // adaptation, bloom, exposure fusion and the AgX display treatment. It has no scene
    // callback, AA mode or reconstruction-history policy: reconstruction owns
    // its samples/history and supplies the resolved image. The caller renders
    // content through its own stage A, evaluates outputTexture() for stage B's
    // own R-sized attachment, then presents the display-linear result at fixed
    // pixelization through stage C. Native UI follows presentation.

    class PostProcessPass final {
    public:
        // Mirrored field-for-field by luminance_histogram.slang / auto_exposure.slang;
        // the CPU functions below are the exact oracle for the GPU reduction.
        static constexpr u32 kHistogramBins{64u};
        static constexpr u32 kMaxLuminanceExtent{256u};
        static constexpr float kLog2LuminanceMin{-8.0f};
        static constexpr float kLog2LuminanceMax{8.0f};
        static constexpr float kLowPercentile{0.10f};
        static constexpr float kHighPercentile{0.90f};
        static constexpr float kMiddleGrayLuminance{0.18f};

        // Bloom level geometry and level weights. Bloom level 0 is ceil(R/2);
        // each later level is ceil(previous/2), stopping at 1x1 or six levels.
        static constexpr u32 kMaxBloomLevels{6u};
        static constexpr float kBloomSoftKnee{0.5f};
        // Mirrored by spd_bloom.slang. The descent multiplies each unweighted
        // level by its weight exactly once.
        static constexpr std::array<float, kMaxBloomLevels> kBloomLevelWeights{1.0f, 0.5f, 0.25f, 0.15f, 0.1f, 0.05f};

        // Mirrored by present_scene.slang: the cross-tap coefficient magnitude at
        // the low and high ends of the strength ramp, the local-contrast
        // reciprocal's floor, and the bound that keeps the 5-tap kernel well
        // conditioned on black input.
        static constexpr float kSharpenPeakMin{0.125f};
        static constexpr float kSharpenPeakMax{0.25f};
        static constexpr float kSharpenContrastEps{1.0e-3f};
        static constexpr float kSharpenMaxWeight{2.0f};

        [[nodiscard]] static float luminance(float r, float g, float b) noexcept;
        [[nodiscard]] static float log2Luminance(float lum) noexcept;
        [[nodiscard]] static u32 luminanceBin(float log2_lum) noexcept;
        [[nodiscard]] static float histogramBinCenterLog2(u32 bin) noexcept;
        // Fraction of the total texel count retained by the 10-90% trim. Counts
        // stay fractional; a one-texel histogram retains exactly 0.8.
        [[nodiscard]] static float retainedMass(std::span<const u32> histogram, u32 total_texels) noexcept;
        [[nodiscard]] static float averageLog2Luminance(std::span<const u32> histogram, u32 total_texels) noexcept;
        [[nodiscard]] static float targetEv(float average_log2_lum, float ev_min, float ev_max) noexcept;
        [[nodiscard]] static float adaptationAlpha(TimeSpan dt, float tau) noexcept;

        [[nodiscard]] static int2 bloomLevelExtent(int2 resolved_extent, u32 level) noexcept;
        [[nodiscard]] static u32 bloomLevelCount(int2 resolved_extent) noexcept;
        // Full six-entry chain; entries after bloomLevelCount are the final
        // clamped 1x1 level so callers can size a fixed cohort.
        [[nodiscard]] static std::array<int2, kMaxBloomLevels> bloomLevelExtents(int2 resolved_extent) noexcept;

        // Per-channel oracle for the presentation-resolution CAS in
        // present_scene.slang. The shader applies exactly these expressions to
        // R, G and B independently on five resolved taps: `center` plus the four
        // resolved neighbours one texel apart (extent-clamped). strength <= 0 is
        // the identity.
        [[nodiscard]] static int2 resolvedPixelForWindowPixel(
            int2 window_pixel, int2 resolved_extent, u32 pixel_scale) noexcept;
        [[nodiscard]] static float sharpenWeight(float cross_min, float cross_max) noexcept;
        [[nodiscard]] static float sharpenChannel(
            float center, float left, float right, float up, float down, float strength) noexcept;

        [[nodiscard]] std::error_code initialize(
            IShaderService &shader_service, const std::filesystem::path &content_dir);
        [[nodiscard]] std::error_code shutdown();
        [[nodiscard]] std::error_code notifyDeviceLost() noexcept;

        // Owner-lane frame entry. Selects and allocates the output cohort before
        // the caller evaluates outputTexture(); commits no exposure state.
        // Pending output-slot exhaustion reports transient capacity without a
        // steady-state CPU wait. Pass the same settings to provisioning and prepare.
        [[nodiscard]] std::error_code beginFrame(
            rhi::IDevice &device, int2 resolved_extent, GridWorldIdentity world, FenceCompletionValue completed,
            const PostProcessSettings &settings, bool provisioned = false);
        [[nodiscard]] std::error_code provisionFrame(
            rhi::IDevice &device, int2 resolved_extent, FenceCompletionValue completed,
            const PostProcessSettings &settings);

        // Validates the resolved binding against the selected output, retains it
        // through B completion, and encodes metering, adaptation, bloom and fusion. The view
        // may carry backing larger than its valid content rectangle.
        [[nodiscard]] std::error_code prepare(
            const PreRenderContext &context, const ResolvedHdrView &view, const PostProcessSettings &settings,
            TimeSpan active_elapsed);

        [[nodiscard]] rhi::ITexture &outputTexture() const;

        // Encodes the display treatment into this pass's own R-sized output
        // attachment (one RGBA16F color attachment, no depth).
        [[nodiscard]] std::error_code render(const DrawContext &context);

        // Status-to-readback seam; the cleanup path exposes no numeric status.
        [[nodiscard]] std::error_code finalize(const PreRenderContext &context);

        // ------------------------------------------------------------------
        // produced pictures and presentation reads
        // ------------------------------------------------------------------

        struct ReleasedContentIdentity {
            std::optional<WorldBoundary> m_boundary{};
            GridWorldIdentity m_grid{};
        };

        struct PictureLighting {
            WorldLightingControls m_controls{};
            i32 m_sky_hour{-1};

            [[nodiscard]] bool operator==(const PictureLighting &) const noexcept = default;
        };

        struct AppliedPictureKey {
            SurfaceIdentity m_surface{};
            std::array<float, 32u> m_matrices{};
            // Compare appearance, so restoring tuning can reuse an existing picture.
            std::array<float, 11u> m_grid_tuning{};
            Viewport m_viewport{};
            PresentationGrid m_grid{};
            u64 m_cut{};
            PostProcessSettings m_post{};
            std::optional<PictureLighting> m_lighting{};
            SceneRenderSettings m_scene{};
            bool m_upsampling{};

            [[nodiscard]] bool operator==(const AppliedPictureKey &) const noexcept = default;
        };

        struct PictureSource {
            ReleasedContentIdentity m_content{};
            AppliedPictureKey m_key{};
            std::optional<GridParticlePresentationIdentity> m_particles{};
            std::optional<GridParticlePresentationIdentity> m_omitted_particles{};
            ReconstructionHistoryStamp m_history{};
            // Writer of the transport actually used by A. The key compares
            // the controls/sky; a request cannot predict the transport fence.
            FenceCompletionValue m_lighting_publication{kFenceValueNone};
            u64 m_presentation_serial{}, m_coverage_revision{}, m_camera_revision{};
            int2 m_extent{zero_v};
            std::optional<ReleasedSceneStamp> m_released_scene{};
            bool m_motion_pending{};
        };

        [[nodiscard]] u32 outputSlotForTrace() const noexcept {
            return m_selected;
        }

        // Names one owner-lane slot/generation. Once latched, the slot
        // cannot be rewritten until settlement; accepted C extends its fence.
        class PictureReadLease {
        public:
            [[nodiscard]] FenceCompletionValue generation() const noexcept {
                return m_generation;
            }

            [[nodiscard]] u32 slot() const noexcept {
                return m_slot;
            }

            [[nodiscard]] bool operator==(const PictureReadLease &) const noexcept = default;

        private:
            friend class PostProcessPass;

            PictureReadLease(const PostProcessPass *owner, FenceCompletionValue generation, u32 slot) noexcept
                : m_owner{owner}, m_generation{generation}, m_slot{slot} {
            }

            const PostProcessPass *m_owner;
            FenceCompletionValue m_generation;
            u32 m_slot;
        };

        struct AcceptedPicture {
            PictureReadLease m_picture;
            PictureSource m_source;
        };

        // Accepted B commits the slot, exposure role and active-time baseline.
        void notifySubmitted(FenceCompletionValue submit_value, PictureSource source) noexcept;

        [[nodiscard]] std::optional<PictureReadLease> latchProducedPicture(FenceCompletionValue generation) noexcept;

        // Reports the one accepted, retainable B without pinning a slot.
        [[nodiscard]] std::optional<AcceptedPicture> acceptedPicture() const noexcept;
        [[nodiscard]] bool latchPicture(PictureReadLease picture) noexcept;
        void invalidateRetainedPicture() noexcept;

        [[nodiscard]] const PictureSource &pictureSource(const PictureReadLease &lease) const noexcept;

        [[nodiscard]] std::array<FenceCompletionValue, kFrameRingSlots> pictureUseFencesForTest() const noexcept {
            std::array<FenceCompletionValue, kFrameRingSlots> fences{};
            for (u32 slot = 0u; slot < fences.size(); ++slot) {
                fences[slot] = m_slots[slot].m_last_use;
            }

            return fences;
        }

        // Fixed-P nearest enlargement/crop using the supplied slot's pixels
        // and sharpening settings, followed by a single sRGB transfer.
        [[nodiscard]] std::error_code present(const DrawContext &context, const PictureReadLease &lease);
        // A rejected C supplies no fence; an ambiguous C keeps the pin.
        void settlePictureRead(const PictureReadLease &lease, FenceCompletionValue present_value) noexcept;

        // Definitely unsubmitted work commits nothing; the retained view and
        // pending exposure are dropped.
        void discardUnsubmitted() noexcept;
        [[nodiscard]] std::error_code collectCompleted(FenceCompletionValue completed);

        // Tests-only observation of the committed exposure role. It moves only
        // on an accepted stage B, so an accepted resolve followed by a rejected
        // one must leave it unchanged.
        struct ExposureRoleForTest {
            GridWorldIdentity m_world{};
            TimeSpan m_active_baseline{};
            u32 m_slot{};
            bool m_valid{};
        };
        [[nodiscard]] ExposureRoleForTest exposureRoleForTest() const noexcept {
            return ExposureRoleForTest{
                .m_world = m_slots[m_exposure_slot].m_picture_source.m_content.m_grid,
                .m_active_baseline = m_active_baseline,
                .m_slot = m_exposure_slot,
                .m_valid = m_exposure_valid,
            };
        }

        // Read-only committed 1x1 adapted-exposure offset slot. The caller must
        // prove GPU completion before reading.
        [[nodiscard]] rhi::ITexture *exposureTextureForTest() const noexcept {
            return m_exposure_valid and m_exposure_slot < kFrameRingSlots ? m_slots[m_exposure_slot].m_exposure.get()
                                                                          : nullptr;
        }

        // Settings retained by the most recent successful prepare. A value-only
        // positive control that an edit actually reached this pass, independent
        // of auto-exposure adaptation noise.
        [[nodiscard]] PostProcessSettings lastPreparedSettingsForTest() const noexcept {
            return m_pending_settings;
        }

    private:
        // ------------------------------------------------------------------
        // per-output-slot cohort
        // ------------------------------------------------------------------
        // One completion-governed output cohort. The output, bloom chain,
        // metering storage and root objects are replaced together on extent
        // change; the 1x1 exposure state survives resize so adaptation is
        // independent of sample/history grid changes.
        static constexpr u32 kMaxFusionLevels{4u};

        struct FusionScratch {
            rhi::ComPtr<rhi::ITexture> m_pyramid{};
            rhi::ComPtr<rhi::ITextureView> m_pyramid_view{};
            std::array<rhi::ComPtr<rhi::ITextureView>, kMaxFusionLevels> m_levels{};
            rhi::ComPtr<rhi::ITexture> m_reconstructed{};
            rhi::ComPtr<rhi::ITextureView> m_reconstructed_view{};
            std::array<rhi::ComPtr<rhi::IShaderObject>, 3u> m_roots{};
        };

        struct OutputSlot {
            rhi::ComPtr<rhi::ITexture> m_output{};
            rhi::ComPtr<rhi::ITextureView> m_output_view{};
            rhi::ComPtr<rhi::ITexture> m_luminance{};
            rhi::ComPtr<rhi::ITextureView> m_luminance_view{};
            rhi::ComPtr<rhi::IBuffer> m_histogram{};
            rhi::ComPtr<rhi::IBuffer> m_target_ev{};
            std::array<rhi::ComPtr<rhi::ITexture>, kMaxBloomLevels> m_bloom{};
            std::array<rhi::ComPtr<rhi::ITextureView>, kMaxBloomLevels> m_bloom_views{};
            rhi::ComPtr<rhi::ITexture> m_exposure{};
            rhi::ComPtr<rhi::ITextureView> m_exposure_view{};
            rhi::ComPtr<rhi::IShaderObject> m_post_root{};
            rhi::ComPtr<rhi::IShaderObject> m_present_root{};
            std::array<rhi::ComPtr<rhi::IShaderObject>, 2> m_histogram_roots{};
            std::array<rhi::ComPtr<rhi::IShaderObject>, 3> m_bloom_roots{};
            rhi::ComPtr<rhi::IShaderObject> m_auto_exposure_root{};
            FusionScratch m_fusion{};
            ResolvedHdrView m_retained_view{};
            PictureSource m_picture_source{};
            FenceCompletionValue m_picture_generation{kFenceValueNone};
            FenceCompletionValue m_retained_submission{kFenceValueNone};
            FenceCompletionValue m_last_use{kFenceValueNone};
            int2 m_extent{zero_v};
            u32 m_bloom_levels{};
            bool m_retainable{};
        };

        // ------------------------------------------------------------------
        // program and cohort creation
        // ------------------------------------------------------------------
        [[nodiscard]] std::error_code createPrograms_(
            IShaderService &shader_service, rhi::IDevice &device, const std::filesystem::path &content_dir);
        [[nodiscard]] std::error_code createSlot_(
            rhi::IDevice &device, OutputSlot &slot, int2 resolved_extent, bool fusion_required);
        [[nodiscard]] std::error_code createExposure_(rhi::IDevice &device, OutputSlot &slot);
        [[nodiscard]] std::error_code createFusionScratch_(
            rhi::IDevice &device, int2 resolved_extent, FusionScratch &scratch);
        [[nodiscard]] bool outputWritable_(u32 index, FenceCompletionValue completed) const noexcept;
        [[nodiscard]] static bool outputMatches_(const OutputSlot &slot, int2 extent) noexcept;
        [[nodiscard]] std::error_code ensurePresentPipeline_(
            rhi::IDevice &device, const RenderPipelineKey &surface_key);

        [[nodiscard]] std::error_code encodeMetering_(const PreRenderContext &context, OutputSlot &slot);
        [[nodiscard]] std::error_code encodeBloom_(const PreRenderContext &context, OutputSlot &slot);
        [[nodiscard]] std::error_code encodeFusion_(const PreRenderContext &context, OutputSlot &slot);

        void releaseGpuResources_() noexcept;

        // ------------------------------------------------------------------
        // program, sampler and pipeline state
        // ------------------------------------------------------------------

        rhi::ComPtr<rhi::IShaderProgram> m_post_program{};
        rhi::ComPtr<rhi::IRenderPipeline> m_post_pipeline{};
        rhi::ComPtr<rhi::IShaderProgram> m_present_program{};
        std::array<rhi::ComPtr<rhi::IShaderProgram>, 2> m_histogram_programs{};
        std::array<rhi::ComPtr<rhi::IComputePipeline>, 2> m_histogram_pipelines{};
        rhi::ComPtr<rhi::IShaderProgram> m_auto_exposure_program{};
        rhi::ComPtr<rhi::IComputePipeline> m_auto_exposure_pipeline{};
        std::array<rhi::ComPtr<rhi::IShaderProgram>, 3> m_bloom_programs{};
        std::array<rhi::ComPtr<rhi::IComputePipeline>, 3> m_bloom_pipelines{};
        std::array<rhi::ComPtr<rhi::IShaderProgram>, 3u> m_fusion_programs{};
        std::array<rhi::ComPtr<rhi::IComputePipeline>, 3u> m_fusion_pipelines{};
        rhi::ComPtr<rhi::ISampler> m_linear_sampler{};
        rhi::DescriptorHandle m_linear_sampler_handle{};
        rhi::ComPtr<rhi::ITexture> m_empty_exposure{};
        rhi::ComPtr<rhi::ITextureView> m_empty_exposure_view{};

        // Surface presentation pipeline keyed by the acquired target signature.
        // A signature change defers the old pipeline instead of dropping it
        // mid-flight.
        std::optional<RenderPipelineKey> m_present_key{};
        rhi::ComPtr<rhi::IRenderPipeline> m_present_pipeline{};

        // ------------------------------------------------------------------
        // pass state
        // ------------------------------------------------------------------

        // Injected service outlives this pass, including lazy first-use work.
        safe_ptr<IShaderService> m_shader_service{};
        std::filesystem::path m_content_dir{};
        DeferredReleaseQueue m_deferred_releases{};
        FenceCompletionValue m_last_submitted_value{kFenceValueNone};

        std::array<OutputSlot, kFrameRingSlots> m_slots{};
        u32 m_cursor{0u};
        u32 m_selected{0u};
        int2 m_resolved_extent{zero_v};
        GridWorldIdentity m_frame_world{};
        std::optional<PictureReadLease> m_picture_read{};

        // Committed exposure role: the last accepted slot's 1x1 offset and the
        // world/active-time baseline it belongs to. Rejected attempts never
        // replace these.
        u32 m_exposure_slot{0u};
        bool m_exposure_valid{};
        TimeSpan m_active_baseline{};
        bool m_active_baseline_valid{};

        // Pending settlement for the current prepared frame.
        PostProcessSettings m_pending_settings{};
        TimeSpan m_pending_active_elapsed{};
        bool m_pending_exposure_read{};
        u32 m_pending_exposure_read_slot{0u};
        bool m_prepared{};
        bool m_rendered{};
        bool m_ready{};
    };
}
