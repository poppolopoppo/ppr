module;
#include "pP/Macros.h"
export module engine.app:renderer.grid_pass;

import :renderer.types;
import :renderer.presentation;
import :renderer.frame_fence;
import :renderer.gpu_caches;
import :renderer.world_lighting;
import :renderer.world_lighting_pass;
import :scene.camera;

import engine.core;
import engine.image;
import engine.math;
import engine.rhi;
import engine.shader;
import std;

export namespace pP {
    PPR_DECLARE_LOG_CATEGORY(GridPass)

    class ApplicationEditor;

    // ------------------------------------------------------------------
    // per-frame terrain and optical tuning
    // ------------------------------------------------------------------

    struct alignas(16) GridRenderTuning {
        static constexpr float kMaxHeadlightStrength{2.0f};
        static constexpr float kMinHeadlightRadius{0.25f};
        static constexpr float kMaxHeadlightRadius{1.20f};
        static constexpr float kMinHeadlightFalloff{4.0f};
        static constexpr float kMaxHeadlightFalloff{32.0f};
        static constexpr float kMaxReliefDepth{6.0f};
        static constexpr float kMaxRimReach{3.0f};
        static constexpr float kMaxBackdropOcclusion{0.75f};
        static constexpr float kMaxRefractionStrength{12.0f};
        static constexpr float kMaxSubsurfaceStrength{4.0f};
        static constexpr float kMaxDispersionStrength{4.0f};

        float m_headlight_strength{1.0f};
        float m_headlight_radius{0.85f}; // Fraction of the visible window width.
        float m_headlight_falloff{16.0f};
        float m_relief_depth{4.0f};
        float m_rim_reach{2.0f};
        float m_backdrop_occlusion{0.60f};
        float m_refraction_strength{6.0f};
        float m_subsurface_strength{1.0f};
        float m_dispersion_strength{2.5f};
        float m_particle_radius{1.0f};
        float m_particle_threshold{5.0f / 28.0f};
        u32 m_padding2{};
    };
    static_assert(std::is_standard_layout_v<GridRenderTuning> and std::is_trivially_copyable_v<GridRenderTuning>);
    static_assert(sizeof(GridRenderTuning) == 48u and alignof(GridRenderTuning) == 16u);
    static_assert(PPR_OFFSETOF(GridRenderTuning, m_headlight_strength) == 0u);
    static_assert(PPR_OFFSETOF(GridRenderTuning, m_headlight_radius) == 4u);
    static_assert(PPR_OFFSETOF(GridRenderTuning, m_headlight_falloff) == 8u);
    static_assert(PPR_OFFSETOF(GridRenderTuning, m_relief_depth) == 12u);
    static_assert(PPR_OFFSETOF(GridRenderTuning, m_rim_reach) == 16u);
    static_assert(PPR_OFFSETOF(GridRenderTuning, m_backdrop_occlusion) == 20u);
    static_assert(PPR_OFFSETOF(GridRenderTuning, m_refraction_strength) == 24u);
    static_assert(PPR_OFFSETOF(GridRenderTuning, m_subsurface_strength) == 28u);
    static_assert(PPR_OFFSETOF(GridRenderTuning, m_dispersion_strength) == 32u);
    static_assert(PPR_OFFSETOF(GridRenderTuning, m_particle_radius) == 36u);
    static_assert(PPR_OFFSETOF(GridRenderTuning, m_particle_threshold) == 40u);
    static_assert(PPR_OFFSETOF(GridRenderTuning, m_padding2) == 44u);

    [[nodiscard]] std::error_code validateGridRenderTuning(const GridRenderTuning &tuning) noexcept;

    // ------------------------------------------------------------------
    // grid pass: chunk-sized tile quads over the cell world
    // ------------------------------------------------------------------
    // Content-specific pass owning its shader/pipeline/buffers/GPU tile
    // cache; Renderer stays content-free. Consumes CameraSnapshot (never a
    // mutable Camera while drawing); viewport and scissor travel per-draw on
    // DrawSubmission; row-major row-vector LH +Z-forward +Y-up, [0,1] depth,
    // mul(float4,matrix), view*projection, no backend transpose/Y-flip.
    // Content-owned immutable lighting leases are optional explicit inputs.
    //
    // Tiles reuse the single 32x32-chunk x 128x128-cell geometry as
    // CHUNK-SIZED tiles (kTilesPerChunk == 1): one tile per chunk, never a
    // second tiling system. Finer tiling is unjustified: 1024 frustum tests
    // per frame are trivially cheap next to a second tile hierarchy.
    // Frustum/visibility runs per tile from the snapshot bounds; quiescent
    // (clean) and off-screen tiles are skipped by the plan.
    //
    // Graph note: game/colony (which owns the engine.sim link) translates
    // grid state into these plain structs; engine.app gains NO engine.sim
    // dependency and no sim type crosses this boundary.

    // Tile rect in world-cell units. Signed so camera-centred test layouts
    // stay representable; production submissions always land in [0, edge).
    struct GridTileRange {
        i32 m_min_x = 0;
        i32 m_min_y = 0;
        i32 m_max_x = 0;
        i32 m_max_y = 0;
    };

    // Owned numeric catalog visuals. Texture indices name the immutable world
    // bundle's source images; they are distinct from terrain material IDs.
    inline constexpr u32 kGridSurfaceOpticalBlend = 1u;
    inline constexpr u32 kGridSurfaceTextureRepeat = 2u;
    inline constexpr u32 kGridSurfaceParticleSolid = 4u;
    inline constexpr u32 kGridSurfaceParticleLiquid = 8u;
    // The material publishes a separate translucent particle form. It is a
    // terrain-form flag: only a particle-owned cell substitutes the particle
    // opacity/sigma, so intact terrain keeps its authored opaque optics.
    inline constexpr u32 kGridSurfaceParticleForm = 16u;
    inline constexpr u32 kGridSurfaceOctNormal = 0x20u;

    // Tagged version1 authored transport, independent of visual alpha/IOR/phase.
    inline constexpr u32 kGridTransportUnavailable = 0u;
    inline constexpr u32 kGridTransportVacuumV1 = 0x101u;
    inline constexpr u32 kGridTransportOpaqueV1 = 0x102u;
    inline constexpr u32 kGridTransportAbsorbingV1 = 0x103u;

    struct alignas(16) GridTerrainVisual {
        u32 m_material_id{};
        u32 m_color_rgba{};
        u32 m_texture_index{0xffffffffu};
        float m_texture_period_m{1.0f};
        // Zero reserve preserves the shared palette ABI; shape is not material-authored.
        u32 m_reserved_geometry{};
        // Derived from admitted albedo bytes when the immutable GPU palette is built.
        float m_filtered_mean_rgb[3]{1.0f, 1.0f, 1.0f};
        u32 m_normal_texture_index{0xffffffffu};
        float m_metallic{};
        float m_roughness{1.0f};
        float m_opacity{1.0f};
        float m_emissive_rgb[3]{};
        float m_emissive_strength{};
        float m_ior{1.0f};
        float m_normal_scale{1.0f};
        float m_refraction_depth_m{};
        u32 m_surface_flags{};
        u32 m_transport_model{kGridTransportUnavailable};
        float m_sigma_per_m[3]{};
        // Meaningful only with kGridSurfaceParticleForm: the particle form's
        // tint-alpha substitution and per-metre absorbing extinction.
        float m_particle_opacity{1.0f};
        float m_particle_sigma_per_m[3]{};

        u32 m_surface_texture_index{0xffffffffu};
        float m_height_scale_m{};
        // Derived from the filtered linear G channel when sealing the palette.
        float m_roughness_reference{1.0f};
        u32 m_reserved_surface{};
    };
    static_assert(sizeof(GridTerrainVisual) == 128u);
    static_assert(std::is_standard_layout_v<GridTerrainVisual> and std::is_trivially_copyable_v<GridTerrainVisual>);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_transport_model) == 80u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_sigma_per_m) == 84u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_normal_texture_index) == 32u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_metallic) == 36u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_roughness) == 40u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_opacity) == 44u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_emissive_rgb) == 48u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_emissive_strength) == 60u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_ior) == 64u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_normal_scale) == 68u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_refraction_depth_m) == 72u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_surface_flags) == 76u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_particle_opacity) == 96u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_particle_sigma_per_m) == 100u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_reserved_geometry) == 16u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_filtered_mean_rgb) == 20u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_surface_texture_index) == 112u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_height_scale_m) == 116u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_roughness_reference) == 120u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_reserved_surface) == 124u);
    static_assert(alignof(GridTerrainVisual) == 16u);

    // Visual-only unavailable rows remain admissible with zero sigma.
    [[nodiscard]] std::error_code validateGridMaterialOptics(const GridTerrainVisual &visual);
    [[nodiscard]] std::error_code validateGridMaterialSurface(
        const GridTerrainVisual &visual, std::span<const image::ImageAsset> images);

    // ------------------------------------------------------------------
    // packed particle presentation row
    // ------------------------------------------------------------------

    // Material ids ride the presentation row in 12 bits, so the particle domain
    // is capped at 4096 (16x the authored 256) even though the palette and the
    // resolved-cell word address 16 bits. A larger id is rejected rather than
    // truncated into a different valid material.
    inline constexpr u32 kGridParticleMaterialLimit{4096u};

    // Renderer-owned, packed 24-byte presentation row; staging traffic only, not
    // part of the solver ABI or any packet. The shader mirrors are
    // `PresentationRow` in grid_particle_prepare.slang (writer) and `ParticleGpu`
    // in grid_tiles.slang (reader).
    //
    // Position and radius stay binary32 in world metres: the float32 ulp at the
    // 1365 m map corner is 4.1e-3 px at span64, where an absolute half2 position
    // would be 8.44 px. The quantised fields are the material/class/temperature
    // word, the stable-identity material-UV seed and the binary16 motion pair.
    struct alignas(8) ParticleGpu {
        float m_position[2]{};
        float m_radius_m{};
        // material 12 bits | class flags 4 bits << 12 | binary16 Kelvin << 16.
        // The material is not stored in its canonical packCell position; shading
        // reconstructs `material | (temperature << 16)`.
        u32 m_material_flags_temperature{};
        // Stable-identity material-UV seed, hashed at pack time from the row's
        // 64-bit metadata id. The pinned palette tint is no longer copied into the
        // row: shading decodes it from the row's own palette element instead.
        u32 m_uv_seed{};
        // binary16 pair: native cells per solver step, x low word / y high word.
        u16 m_motion[2]{};
    };
    static_assert(sizeof(ParticleGpu) == 24u and alignof(ParticleGpu) == 8u);
    static_assert(PPR_OFFSETOF(ParticleGpu, m_position) == 0u);
    static_assert(PPR_OFFSETOF(ParticleGpu, m_radius_m) == 8u);
    static_assert(PPR_OFFSETOF(ParticleGpu, m_material_flags_temperature) == 12u);
    static_assert(PPR_OFFSETOF(ParticleGpu, m_uv_seed) == 16u);
    static_assert(PPR_OFFSETOF(ParticleGpu, m_motion) == 20u);
    static_assert(std::is_standard_layout_v<ParticleGpu> and std::is_trivially_copyable_v<ParticleGpu>);

    // ------------------------------------------------------------------
    // per-particle presentation orientation history
    // ------------------------------------------------------------------

    // Renderer-owned 4-byte per-particle orientation record: presentation history
    // only, not part of the solver ABI, the presentation row or any packet. Two
    // transactional roles (accepted and candidate) cost 8 B per capacity row, or
    // 32 KiB / 512 KiB / 8 MiB at 4096 / 65536 / 1048576 rows. The record holds
    // canonical angle16 (bits 0..15), bias strength B (16..23) and stretch excess S
    // (24..31). The angle is the history; the vertex stage decodes it to (cos, sin)
    // for drawing and never writes that decoded pair back. The 4-byte stride is
    // asserted here and reflected at program creation. The shader twin is
    // `OrientationRow` in grid_particle_native.slang.
    struct alignas(4) ParticleOrientationGpu {
        u32 m_angle_bias_stretch{};
    };
    static_assert(sizeof(ParticleOrientationGpu) == 4u and alignof(ParticleOrientationGpu) == 4u);
    static_assert(PPR_OFFSETOF(ParticleOrientationGpu, m_angle_bias_stretch) == 0u);
    static_assert(
        std::is_standard_layout_v<ParticleOrientationGpu> and std::is_trivially_copyable_v<ParticleOrientationGpu>);

    // ------------------------------------------------------------------
    // six-byte conic draw record
    // ------------------------------------------------------------------
    // Derived draw cache, not additional temporal state: the 4-byte canonical
    // history above remains the only history, and each record is a pure function
    // of one canonical word. Six logical bytes per packed row (binary16 a, b, c
    // at byte offsets 0, 2, 4), pair-packed into three uints per two rows by the
    // prepare rank. The record is camera-independent world XY: a camera change
    // rerasterises the field, never the history.
    //
    // One buffer per prepared slot at 12 * ceil(capacity / 2) bytes, so a single
    // slot is 24 KiB / 384 KiB / 6 MiB at 4096 / 65536 / 1048576 rows and three
    // slots are 18 MiB at the 1,048,576-row admitted capacity. The shader twin is
    // `ParticleConicBits` / `ParticleConicMetric` in grid_particle_native.slang.
    inline constexpr u32 kGridParticleConicStride{6u};
    // The decoded record's smaller eigenvalue is 1/k^2 >= 4/9 for every admitted
    // cue (k <= 1.5); the upward floor covers binary16 rounding and FP32
    // evaluation, so the decoded support never exceeds 3r.
    inline constexpr float kGridParticleConicLambdaFloor{4.0f / 9.0f + 1.0f / 262144.0f};
    // Decoded conic support: 1.5 R = 3.0 r at the stretch cap, inside the
    // retained 3.0625 r cull margin. Mirrors the shader's bound.
    inline constexpr float kGridParticleConicSupportMaximum{2.0f * 1.5f};
    static_assert(kGridParticleConicSupportMaximum < 3.0625f);

    // Bytes of one prepared slot's pair-packed conic buffer. An odd final record
    // is neutral and still allocated.
    [[nodiscard]] constexpr u64 gridParticleConicBytes(const u32 capacity) noexcept {
        return static_cast<u64>(12u) * ((static_cast<u64>(capacity) + 1u) / 2u);
    }

    // ------------------------------------------------------------------
    // particle presentation shapes
    // ------------------------------------------------------------------
    // One constant set, mirrored by grid_particle_native.slang (the prepare cull
    // and the draw geometry read it there). r is the packed physical radius
    // h*sqrt(V/pi); R = 2.0 r is the support radius both phases share (the P1
    // decision); the cull margin in the prepare `visible()` test is 3.0625 r,
    // which also covers the retained 1.5x flow stretch at 3.000 r.
    inline constexpr float kGridParticleSupportScale{2.0f};
    inline constexpr float kGridParticleCullRadiusScale{3.0625f};
    inline constexpr float kGridParticleStretchCap{1.5f};
    // Magnitude reference of the retained flow cue, in native cells per solver
    // step. Fixed and illustrative, not a physical speed: the cue reads a per-cell
    // motion and introduces no dt. 0.06 makes ordinary flow saturate the cap. The
    // cue's input is the bilinearly sampled per-cell winner-motion field
    // (grid_particle_prepare.slang particleFlowMotion), not one row's own
    // displacement, so a neighbour's stretch changes continuously in position
    // (Task 4 continuity fix); the prepare pass resolves it once per accepted
    // publication and this twin carries only the mapping.
    inline constexpr float kGridParticleMotionReference{0.06f};

    // The conic preparation's maximum tangent bias.
    inline constexpr float kGridParticleTangentContourBias{0.3999f};
    // A gradient magnitude at or below this is "no surface": the numerical guard
    // against dividing by zero, not a confidence threshold. One particle-sized
    // fill quantum (0.25 cell of volume) changes one stencil cell and moves the
    // gradient by at most 0.5 in these units, far above it; a flat field is
    // exactly 0.
    inline constexpr float kGridParticleTangentGradientEpsilon{1.0e-4f};
    // Energy gate on that gradient, in the unnormalised Sobel units of
    // grid_tiles.slang particleSurfaceTangent: a full-fill step is |grad| = 4, a
    // quarter-fill step 1 and a shallow 1/32 ramp 0.25. The cue strength is
    // smoothstep(1, 3, |grad|), scaling b toward 0. These are *proposed* values
    // for P2 appearance calibration, not measured thresholds.
    inline constexpr float kGridParticleTangentConfidenceLow{1.0f};
    inline constexpr float kGridParticleTangentConfidenceHigh{3.0f};
    // Solid: the axis half-extent is the shared surface radius R, so an isolated
    // solid's apparent width matches the liquid disk; the diagonal reaches
    // kGridParticleRoundedSquareSupport * R. The quad extent multiplies by that
    // diagonal factor for solids.
    inline constexpr float kGridParticleRoundedSquareSupport{1.3106f};
    inline constexpr float kGridParticleSurfaceRadiusScale{1.5259485586443693f};
    inline constexpr float kGridParticleSolidHalfExtentScale{
        kGridParticleSupportScale / kGridParticleRoundedSquareSupport};
    inline constexpr float kGridParticleSolidCornerFraction{0.25f};
    inline constexpr float kGridParticleSolidCornerScale{
        kGridParticleSolidCornerFraction * kGridParticleSolidHalfExtentScale};
    inline constexpr float kGridParticleSolidHalfExtentQ{
        kGridParticleSolidHalfExtentScale / kGridParticleSurfaceRadiusScale};
    inline constexpr float kGridParticleSolidCornerQ{kGridParticleSolidCornerScale / kGridParticleSurfaceRadiusScale};

    // Support radius of a rounded square of half-extent `half_extent` and corner
    // radius `corner`, in units of r.
    [[nodiscard]] constexpr float gridParticleRoundedSquareSupport(
        const float half_extent, const float corner) noexcept {
        constexpr float root_two = 1.41421356237309505f;
        return root_two * half_extent - corner * (root_two - 1.0f);
    }

    static_assert(
        gridParticleRoundedSquareSupport(kGridParticleSolidHalfExtentQ, kGridParticleSolidCornerQ) >=
            kGridParticleRoundedSquareSupport - 5.0e-4f and
        gridParticleRoundedSquareSupport(kGridParticleSolidHalfExtentQ, kGridParticleSolidCornerQ) <=
            kGridParticleRoundedSquareSupport + 5.0e-4f);

    // Every shape's support must stay inside the 3.0625 r cull margin, including
    // the retained stretch, and the rounded square must be inscribed exactly in
    // the disk's support circle. A future shape that outgrows the bound fails here
    // instead of clipping silently at the frustum edge:
    //   max(support, kStretchCap * support) = 3.000 r <= 3.0625 r (2.08% headroom).
    //
    // Rejected variants, recorded so they cannot return unnoticed: a rounded
    // square with half-extent a = R has support 2.621 r, the unrounded square with
    // a = R has 2.828 r and the earlier 0.5-cell half-extent square has 2.507 r.
    // All three are larger than the adopted 2.0 r support, so they remain rejected
    // as appearance (a bigger silhouette and more fill); the raised margin no
    // longer makes them cull-infeasible, so they are recorded rather than gated.
    static_assert(
        gridParticleRoundedSquareSupport(kGridParticleSolidHalfExtentScale, kGridParticleSolidCornerScale) <=
            kGridParticleSupportScale + 1.0e-4f,
        "the solid rounded square is inscribed in the R support circle");
    static_assert(
        gridParticleRoundedSquareSupport(kGridParticleSolidHalfExtentScale, kGridParticleSolidCornerScale) *
                kGridParticleStretchCap <=
            kGridParticleCullRadiusScale,
        "the stretched support must fit the 3.0625 r cull margin");
    static_assert(
        gridParticleRoundedSquareSupport(
            kGridParticleSupportScale, kGridParticleSolidCornerFraction *kGridParticleSupportScale) >
            kGridParticleSupportScale,
        "the rejected rounded a = R variant (2.621 r) is larger than the adopted support; keep it rejected");
    static_assert(
        1.41421356237309505f * kGridParticleSupportScale > kGridParticleSupportScale,
        "the rejected unrounded a = R variant (2.828 r) is larger than the adopted support; keep it rejected");
    static_assert(
        2.5066f > kGridParticleSupportScale,
        "the rejected 0.5-cell half-extent square (2.507 r) is larger than the adopted support; keep it rejected");

    static_assert(
        kGridParticleTangentConfidenceLow > 0.0f and
            kGridParticleTangentConfidenceLow < kGridParticleTangentConfidenceHigh,
        "the tangent energy gate needs a positive, increasing strength band");

    // ------------------------------------------------------------------
    // particle publication state
    // ------------------------------------------------------------------

    // Three-state contract of one frame's particle publication (plan §3, Task
    // 5). It is shared by the packet, the staged frame and this pass so the
    // layers cannot disagree about who owns liveness:
    //   seeds   - no committed view and no attached matter: the pre-runtime CPU
    //             admission path; carries CPU batches and no GPU view.
    //   current - a committed view exists and `GridParticleGpuView::current()`
    //             is true: pack from the solver rows and draw.
    //   held    - matter is attached and a committed view exists, but its live
    //             epoch has moved on: the packet carries no view and no buffer at
    //             all, and the renderer presents its own retained packed rows.
    // Matter attached with *no* view is not a state: it is a broken source and
    // stays `state_not_recoverable` at capture.
    enum class EParticlePresentation : u8 {
        seeds,
        current,
        held
    };

    // Why this frame's screen-space particle surface is or is not readable.
    // Admission is per frame: a definitely-unprepared lane is a caller error, a
    // skip is the optional lane's intentional absence (target budget/backoff),
    // and only `ready` authorizes a composite.
    enum class EParticleSurfacePreparation : u8 {
        unprepared,
        skipped,
        ready
    };

    enum class EParticleSurfaceUnavailable : u8 {
        none,
        readers_in_flight,
        capacity_unavailable,
        budget_exhausted,
        allocation_failed
    };

    // ------------------------------------------------------------------
    // per-instance particle descriptions
    // ------------------------------------------------------------------
    // Draw class of one instanced particle draw. It is a per-draw depth/blend
    // state, not a description family: gas keeps the mask disk lane, and the
    // other two both composite their edge coverage premultiplied and differ only
    // in depth ownership and in whether authored opacity participates (optical)
    // or not (opaque). The material's own phase flags choose the description,
    // independently of this class.
    enum class EGridParticleDrawClass : u32 {
        gas = 0u,
        opaque = 1u,
        optical = 2u
    };

    // The palette record for a row's own material, or nullptr when the palette
    // does not carry that id (finding D9). Never a fallback entry.
    [[nodiscard]] const GridTerrainVisual *particleMaterialVisual(
        std::span<const GridTerrainVisual> visuals, u32 material_flags_temperature) noexcept;

    // Derived eight-byte transport source for one admitted visible row. Linear
    // texture_mean is the existing filtered albedo mean; missing albedo passes
    // white. Receive-only transparent rows and the empty entry are all zero.
    [[nodiscard]] Expected<lighting::SourceMaterial> gridSourceMaterial(
        const GridTerrainVisual &visual, float3 texture_mean);

    // ------------------------------------------------------------------
    // coarse material projection
    // ------------------------------------------------------------------

    // One canonical coarsest admitted linear-image mean; no texture data is
    // retained.
    [[nodiscard]] Expected<std::array<float, 3u>> gridFilteredAlbedoMean(const image::ImageAsset &source);

    struct alignas(16) GridBackgroundLayer {
        u32 m_texture_index{0xffffffffu};
        u32 m_order{};
        u32 m_color_rgba{0xffffffffu};
        float m_repeat_period_m{256.0f};
        float m_parallax_factor{};
        float m_linear_tint_r{};
        float m_linear_tint_g{};
        float m_linear_tint_b{};
    };
    static_assert(sizeof(GridBackgroundLayer) == 32u);
    static_assert(PPR_OFFSETOF(GridBackgroundLayer, m_repeat_period_m) == 12u);
    static_assert(PPR_OFFSETOF(GridBackgroundLayer, m_parallax_factor) == 16u);
    static_assert(alignof(GridBackgroundLayer) == 16u);
    static_assert(PPR_OFFSETOF(GridBackgroundLayer, m_linear_tint_r) == 20u);
    static_assert(PPR_OFFSETOF(GridBackgroundLayer, m_linear_tint_g) == 24u);
    static_assert(PPR_OFFSETOF(GridBackgroundLayer, m_linear_tint_b) == 28u);

    // Initial-state admission seeds in physical units, before a resident solver
    // view exists. Uploaded once per changed inventory; never CPU draw geometry.
    struct GridParticleInstance {
        u64 m_id{};
        double m_position_x_m{};
        double m_position_y_m{};
        double m_volume_m3{};
        double m_mass_kg{};
        double m_temperature_k{};
        u32 m_material_id{};
    };
    struct GridParticleBatch {
        u32 m_chunk_id{};
        std::shared_ptr<const Array<GridParticleInstance>> m_particles{};
    };

    // ------------------------------------------------------------------
    // versioned resident-particle presentation input
    // ------------------------------------------------------------------

    [[nodiscard]] Expected<std::shared_ptr<const GridParticleMetadataResource>> prepareGridParticleMetadata(
        rhi::IDevice &device, std::span<const GridParticleMetadataRow> rows, u32 moving_count, double cell_metres,
        u64 version);

    // ------------------------------------------------------------------
    // capture-only committed particle projection
    // ------------------------------------------------------------------

    // Capture-only all-row projection. Zero means a valid half-open native
    // cell; flags preserve invalid/outside/inactive/vacuum rows without culling.
    enum EGridParticleCensusStatus : u32 {
        kGridParticleCensusInvalid = 1u,
        kGridParticleCensusOutside = 2u,
        kGridParticleCensusInactive = 4u,
        kGridParticleCensusVacuum = 8u,
    };

    struct GridParticleCensusRow {
        u32 m_id_low{}, m_id_high{}, m_material{}, m_status{};
        u32 m_cell_x{0xffff'ffffu}, m_cell_y{0xffff'ffffu};
    };
    static_assert(sizeof(GridParticleCensusRow) == 24u and alignof(GridParticleCensusRow) == 4u);
    static_assert(
        std::is_standard_layout_v<GridParticleCensusRow> and std::is_trivially_copyable_v<GridParticleCensusRow>);
    static_assert(PPR_OFFSETOF(GridParticleCensusRow, m_cell_x) == 16u);

    struct GridParticleCensus {
        std::vector<GridParticleCensusRow> m_rows{};
        // Weak identity; the selected view/capture owns the metadata resource.
        std::weak_ptr<const GridParticleMetadataResource> m_metadata_owner{};
        GridParticlePresentationIdentity m_identity{};
        FenceCompletionValue m_submission{kFenceValueNone};
        u64 m_device_epoch{}, m_device_bytes{}, m_readback_bytes{}, m_cpu_bytes{};
        u32 m_world_edge{};
    };

    enum class EGridDiagnosticMode : u32 {
        textured,
        material,
        biome,
        temperature,
        initial_matter,
        particle_coverage
    };
    // The shader twins (kParticleCoverageDebugMode in grid_tiles.slang) key on
    // this ordinal; reordering the enum must fail here, not silently there.
    static_assert(static_cast<u32>(EGridDiagnosticMode::particle_coverage) == 5u);
    struct alignas(16) GridDiagnosticColor {
        u32 m_color_rgba{};
        float m_fill_height_fine{4096.0f};
        u32 m_reserved[2]{};
    };
    static_assert(sizeof(GridDiagnosticColor) == 16u);
    static_assert(alignof(GridDiagnosticColor) == 16u);
    static_assert(PPR_OFFSETOF(GridDiagnosticColor, m_color_rgba) == 0u);
    static_assert(PPR_OFFSETOF(GridDiagnosticColor, m_fill_height_fine) == 4u);
    static_assert(PPR_OFFSETOF(GridDiagnosticColor, m_reserved) == 8u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_material_id) == 0u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_color_rgba) == 4u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_texture_index) == 8u);
    static_assert(PPR_OFFSETOF(GridTerrainVisual, m_texture_period_m) == 12u);

    // Frozen boundary struct (plain data): one chunk-sized tile submission.
    // m_chunk_id is the row-major chunk index (the sim chunkIndexOf domain,
    // carried here as a plain u32). m_dirty_mask bit i marks tile i dirty;
    // chunk-sized tiles use bit 0 only and every higher bit is rejected.
    // m_material_id is the element/material tint index.
    struct GridTileSubmission {
        u64 m_dirty_mask = 0u;
        GridTileRange m_tile_range{};
        u32 m_chunk_id = 0u;
        u32 m_material_id = 0u;
    };

    // Tile-quad GPU payload mirror. m_rect is min_x, min_y, max_x, max_y
    // in world-cell units on the z = 0 plane. Bit 0 selects the cell atlas;
    // otherwise the original flat m_material tint is unchanged.
    struct alignas(16) GridTilePayload {
        float m_rect[4]{};
        u32 m_material = 0u;
        u32 m_cell_word_base = 0u;
        u32 m_flags = 0u;
        u32 m_pad = 0u;
    };

    static_assert(std::is_trivially_copyable_v<GridTilePayload>);
    static_assert(std::is_standard_layout_v<GridTilePayload>);
    static_assert(sizeof(GridTilePayload) == 32u);
    static_assert(alignof(GridTilePayload) == 16u);
    static_assert(PPR_OFFSETOF(GridTilePayload, m_rect) == 0u);
    static_assert(PPR_OFFSETOF(GridTilePayload, m_material) == 16u);
    static_assert(PPR_OFFSETOF(GridTilePayload, m_cell_word_base) == 20u);
    static_assert(PPR_OFFSETOF(GridTilePayload, m_flags) == 24u);
    static_assert(PPR_OFFSETOF(GridTilePayload, m_pad) == 28u);

    // Frozen boundary struct (plain data): dirty-chunk tile upload. The view
    // is read-only and carries one payload per dirty tile in tile-index
    // order; only dirty tiles are uploaded, quiescent tiles are served from
    // the pass-owned cache.
    struct GridUploadRequest {
        u32 m_chunk_id = 0u;
        std::span<const GridTilePayload> m_tile_data_view{};
        // Optional, borrowed row-major 128x128 u16 material IDs. Empty means
        // flat tile; 0xffff denotes transparent. Copied before return.
        std::span<const u16> m_cell_materials{};
        // Optional, borrowed row-major 128x128 packed material+temperature
        // words for the full-domain terrain input. Empty retains the previous
        // packed cells; a temperature-only change uploads like a material one.
        std::span<const u32> m_cell_words{};
    };

    // One visible tile: the submission index it planned from plus the
    // resolved draw inputs. The plan preserves submission order.
    struct GridPlannedTile {
        u32 m_submission_index = 0u;
        u32 m_chunk_id = 0u;
        GridTileRange m_tile_range{};
        u32 m_material_id = 0u;
    };

    struct GridTilePlan {
        Array<GridPlannedTile> m_tiles{};
    };

    // ------------------------------------------------------------------
    // slab extraction and owned upload payloads
    // ------------------------------------------------------------------

    inline constexpr u32 kSlabBlockEdge{16u};
    inline constexpr u32 kSlabBlockCapacity{kSlabBlockEdge * kSlabBlockEdge};

    struct SlabInstance {
        u32 m_origin{}; // biased dual x16, y16
        u32 m_shape{}; // width8, height8, case8, zero8

        [[nodiscard]] bool operator==(const SlabInstance &) const noexcept = default;
    };
    static_assert(std::is_standard_layout_v<SlabInstance> and std::is_trivially_copyable_v<SlabInstance>);
    static_assert(sizeof(SlabInstance) == 8u and alignof(SlabInstance) == 4u);
    static_assert(PPR_OFFSETOF(SlabInstance, m_origin) == 0u);
    static_assert(PPR_OFFSETOF(SlabInstance, m_shape) == 4u);

    // Groups 16 and 17 are render-only bridges of canonical masks 5 and 10.
    using SlabGroupCounts = std::array<u16, 18u>;
    static_assert(sizeof(SlabGroupCounts) == 36u and alignof(SlabGroupCounts) == 2u);

    struct SlabBlock {
        std::array<SlabInstance, kSlabBlockCapacity> m_records{};
        SlabGroupCounts m_group_counts{};
    };
    static_assert(std::is_standard_layout_v<SlabBlock> and std::is_trivially_copyable_v<SlabBlock>);
    static_assert(sizeof(SlabBlock) == 2084u and alignof(SlabBlock) == 4u);
    static_assert(PPR_OFFSETOF(SlabBlock, m_records) == 0u);
    static_assert(PPR_OFFSETOF(SlabBlock, m_group_counts) == 2048u);

    struct SlabCellWrite {
        u32 m_xy{};
        u16 m_old_id{}, m_new_id{};
        float m_old_k{}, m_new_k{};
    };
    static_assert(std::is_standard_layout_v<SlabCellWrite> and std::is_trivially_copyable_v<SlabCellWrite>);
    static_assert(sizeof(SlabCellWrite) == 16u and alignof(SlabCellWrite) == 4u);
    static_assert(PPR_OFFSETOF(SlabCellWrite, m_xy) == 0u);
    static_assert(PPR_OFFSETOF(SlabCellWrite, m_old_id) == 4u);
    static_assert(PPR_OFFSETOF(SlabCellWrite, m_new_id) == 6u);
    static_assert(PPR_OFFSETOF(SlabCellWrite, m_old_k) == 8u);
    static_assert(PPR_OFFSETOF(SlabCellWrite, m_new_k) == 12u);

    struct SlabWordRange {
        u32 m_first_word{}, m_count{};
    };
    static_assert(std::is_standard_layout_v<SlabWordRange> and std::is_trivially_copyable_v<SlabWordRange>);
    static_assert(sizeof(SlabWordRange) == 8u and alignof(SlabWordRange) == 4u);
    static_assert(PPR_OFFSETOF(SlabWordRange, m_first_word) == 0u);
    static_assert(PPR_OFFSETOF(SlabWordRange, m_count) == 4u);

    struct SlabBlockUpload {
        Array<SlabInstance> m_records{}; // group-ordered live prefix only
        SlabGroupCounts m_group_counts{};
        u32 m_block_id{};
    };

    struct SlabEdits {
        Array<SlabWordRange> m_static_ranges{};
        Array<u32> m_static_words{};
        Array<SlabBlockUpload> m_blocks{};
        std::optional<std::size_t> m_live_block_count{};

        [[nodiscard]] std::span<const SlabBlockUpload> blockUploads() const noexcept {
            return std::span<const SlabBlockUpload>{m_blocks}.first(m_live_block_count.value_or(m_blocks.size()));
        }
    };

    struct SlabPublication {
        SlabEdits m_edits{};
        u64 m_revision{}, m_ticket{};
        bool m_initial{};
    };

    struct SlabWordWrites {
        Array<SlabWordRange> m_ranges{};
        Array<u32> m_words{};
    };

    struct SlabTerrainEdit {
        SlabWordWrites m_static{}, m_masks{}, m_tiles{};
        Array<u32> m_changed_duals{}, m_blocks{};
        u32 m_nonempty_tiles{};
    };

    class SlabTerrain {
    public:
        // Full row-major native input uses lighting::packCell. Omitted native
        // chunks have word zero; virtual samples outside the input are solid.
        [[nodiscard]] static Expected<SlabTerrain> create(u32 edge, Array<u32> static_words);

        // Writes are coalesced and strictly increasing in packed (y,x) order.
        // Reject malformed or stale inputs before mutating any of the mirrors.
        [[nodiscard]] Expected<SlabEdits> apply(std::span<const SlabCellWrite> writes);
        /// Stage against the packed mirror (initial vacuum temperatures need
        /// not match the native grid). The owner keeps the mirror sealed until
        /// it installs these writes or abandons them.
        [[nodiscard]] Expected<SlabTerrainEdit> prepareFromMirror(std::span<const SlabCellWrite> writes) const;
        void applyPrepared(const SlabTerrainEdit &edit) noexcept;

        [[nodiscard]] std::span<const u32> staticWords() const noexcept {
            return m_static_words;
        }
        [[nodiscard]] std::span<const u32> caseWords() const noexcept {
            return m_case_words;
        }
        [[nodiscard]] std::span<const u32> tileWords() const noexcept {
            return m_tile_words;
        }
        [[nodiscard]] u32 nonemptyTiles() const noexcept {
            return m_nonempty_tiles;
        }
        [[nodiscard]] const SlabBlock &block(const u32 id) const noexcept {
            return m_blocks[id];
        }
        [[nodiscard]] Array<SlabBlockUpload> initialBlocks() const;
        [[nodiscard]] SlabBlockUpload captureBlock(u32 id) const;

    private:
        SlabTerrain() = default;

        [[nodiscard]] Expected<SlabTerrainEdit> prepare_(std::span<const SlabCellWrite> writes, bool check_old) const;
        [[nodiscard]] u32 caseAt_(u32 x, u32 y) const noexcept;
        void refreshDual_(u32 index) noexcept;
        void refreshTile_(u32 tile) noexcept;
        void refreshBlock_(u32 id) noexcept;

        Array<u32> m_static_words{}, m_case_words{}, m_tile_words{};
        Array<SlabBlock> m_blocks{};
        u32 m_edge{}, m_dual_edge{}, m_tile_edge{}, m_block_edge{}, m_nonempty_tiles{};
    };

    // ------------------------------------------------------------------
    // grid pass observations
    // ------------------------------------------------------------------

    // Owner-lane snapshot. Counts describe encoded commands and retained terrain
    // resources, not GPU completion, driver allocation size or total VRAM.
    struct SlabWorkCounts {
        u64 m_upload_bytes{};
        u64 m_upload_ranges{};
        u64 m_content_upload_bytes{}; // excludes view-dependent indirect arguments
        u64 m_visible_blocks{};
        u64 m_visible_groups{};
        u64 m_indirect_records{};
        u64 m_triangles{};

        SlabWorkCounts &operator+=(const SlabWorkCounts &rhs) noexcept {
            m_upload_bytes += rhs.m_upload_bytes;
            m_upload_ranges += rhs.m_upload_ranges;
            m_content_upload_bytes += rhs.m_content_upload_bytes;
            m_visible_blocks += rhs.m_visible_blocks;
            m_visible_groups += rhs.m_visible_groups;
            m_indirect_records += rhs.m_indirect_records;
            m_triangles += rhs.m_triangles;
            return *this;
        }
    };

    struct GridPassObservations {
        u64 m_draw_commands{};
        u64 m_dispatch_commands{};
        u64 m_atlas_uploaded_bytes{};
        u64 m_atlas_writes{};
        u64 m_atlas_serializations{};
        u64 m_atlas_deferrals{};
        u64 m_growth_waits{};
        u64 m_table_builds{};
        u64 m_table_uploads{};
        u64 m_retirement_steps{};
        u64 m_retired_chunk_blocks{};
        u64 m_texture_entries{};
        u64 m_texture_slots{};
        u64 m_texture_inventory_comparisons{};
        u64 m_texture_inventory_reuses{};
        // Successful new cache entries and their source mip bytes; excludes
        // dedup hits, descriptors, palettes and driver allocation overhead.
        u64 m_texture_uploads{};
        u64 m_texture_uploaded_bytes{};
        u64 m_candidate_advances{};
        u32 m_retained_atlases{}; // Unique cell atlases and slab terrain backings.
        u64 m_particle_uploads{};
        u64 m_particle_uploaded_bytes{};
        u64 m_particle_instances{};
        u64 m_particle_buffer_bytes{};
        // Unique orientation allocations owned by this world: both transactional
        // roles plus any retained pre-growth history/draw source (4 B per capacity
        // row each). Included in m_particle_buffer_bytes as well, and reported
        // separately so the steady orientation share is visible.
        u64 m_particle_orientation_bytes{};
        // A metadata owner retained beside history when the renderer has not yet
        // replaced it (32 B per row); also included in m_particle_buffer_bytes.
        u64 m_particle_retained_metadata_bytes{};
        // Distinct published materials the palette does not carry. Those rows
        // discard at shading time (identity guard D9); nothing falls back to
        // palette entry 0. Counted once per successful pack.
        u64 m_particle_description_rejections{};
        u64 m_background_target_bytes{};
        u32 m_background_targets{};
        u32 m_particle_root_bindings{};
        u64 m_texture_decoded_bytes{};
        u64 m_particle_surface_image_bytes{};
        std::optional<rhi::DeviceLocalMemoryBudget> m_particle_surface_failure_memory{};
        EParticleSurfaceUnavailable m_particle_surface_unavailable{EParticleSurfaceUnavailable::none};
    };

    // ------------------------------------------------------------------
    // staged frame
    // ------------------------------------------------------------------
    // Namespace scope, not nested GridPass types: a module interface or type
    // definition outside engine.app that names a nested type of an imported
    // class makes the MSVC front end unable to materialize unrelated class
    // definitions in that translation unit (C1001, function-signature.cpp:213).
    // GridPass keeps the established nested spellings as aliases.
    struct GridStagedUpload;

    struct GridStagedFrame;
    struct GpuSceneRange;

    class GridPass {
    public:
        // Chunk-sized tiles: one tile per chunk over the 32x32-chunk grid of
        // 128x128-cell chunks (plain values here; no sim include).
        static constexpr u32 kTilesPerChunk{1u};
        static constexpr u32 kGridTileEdge{128u};
        static constexpr i32 kGridWorldEdge{4096};

        // Boundary rule: tile boxes are expanded by this epsilon (in
        // world-cell units) before the frustum test, so edge-touching tiles
        // are VISIBLE by construction while strictly-outside tiles stay
        // culled regardless of the frustum plane-test inclusivity.
        static constexpr float kGridCullEpsilon{0.5f};

        // Upload-cache capacity, clamped per bindless policy: one entry per
        // chunk of the whole world, bump-allocated with deterministic
        // fail-closed (no_buffer_space) overflow, never partial upload.
        static constexpr u32 kGridTileCacheCapacity{1024u};
        static constexpr u32 kCellsPerChunk{kGridTileEdge * kGridTileEdge};
        static constexpr u32 kCellWordsPerChunk{kCellsPerChunk / 2u};
        static constexpr u32 kCellAtlasSlots{2u * kGridTileCacheCapacity};
        static constexpr u32 kCellAtlasWords{kCellAtlasSlots * kCellWordsPerChunk};
        // Dense material palette capacity; the visible and derived source
        // palettes share this one sizing rule.
        static constexpr u32 kGridMaterialPaletteCapacity{65536u};

        // Per-frame raster view-projection and visibility lookup mode. The
        // render owner may supply temporal jitter; it never enters pipeline keys.
        struct GridFrame {
            float4x4 m_view_projection{identity_v};
            u32 m_use_visible_ids{};
            float m_cell_size_m{1.0f};
            u32 m_surface_mode{};
            u32 m_boundary_material_id{1u};
            float4x4 m_inverse_view_projection{identity_v};
            float m_viewport[4]{};
            float m_camera_spot_center[2]{};
            u32 m_has_background{};
            // Reconstruction sampling key, mirrored by
            // `g_grid_frame.m_reserved_sampling0` in grid_tiles.slang and
            // consumed by the display-field readers.
            // Bits 0-1: the committed reconstruction phase (0..3). Bit 2: that
            // frame reconstructed from usable temporal history, which lets the
            // readers replace the deterministic B-spline footprint with one joint
            // dither draw. Bits 8-15: the accepted-cycle counter, which keeps the
            // draw's temporal sequence moving. Bits 3-7 and 16-31 stay zero. A word
            // without bit 2 keeps every reader deterministic: the 1x path, a reset
            // frame, or a frame without history. The grid never advances this word
            // itself; packSamplingKey below is the only producer.
            u32 m_reserved_sampling0{};
            std::array<GridBackgroundLayer, 4u> m_layers{};
            float m_camera_world_x{};
            float m_camera_world_y{};
            float m_camera_world_z{};
            float m_camera_forward_x{};
            float m_camera_forward_y{};
            float m_camera_forward_z{};
            u32 m_camera_ortho{};
            // Availability word for the categorical publication, mirrored by
            // `g_grid_frame.m_has_resolved_cells` in grid_tiles.slang. Bit 0:
            // the resolved-cell and fine-CH publication is bound. Bit 1: the
            // committed per-cell winner grid (`g_best_row`) written by that same
            // projection attempt is bound, so the terrain fragment may retire
            // particle-owned cells and the particle draw may occlude. The
            // prepare pass's Q16-fill target reads that attempt's grids through
            // the same ownership authority and carries its own bit in the
            // prepare constants. Bit 1 is never set without bit 0 and never while
            // the zero fallback is bound.
            u32 m_has_resolved_cells{};
            float m_material_gradient_scale_x{1.0f};
            float m_material_gradient_scale_y{1.0f};
            u32 m_reserved_sampling1{};
            u32 m_reserved_sampling2{};
            // RGB is ambient irradiance; W admits the independent camera beam.
            float m_ambient_irradiance[4]{};
            GridRenderTuning m_tuning{};
        };

        // Reconstruction sampling key layout. The phase and cycle are the
        // reconstruction owner's committed counters and the history bit means that
        // same frame reconstructed from usable history, so a rejected or held frame
        // reuses the identical word on the next attempt. The cycle is the accepted
        // update count, never the frame number, so a replayed update sequence draws
        // the same sequence.
        static constexpr u32 kFrameSamplingPhaseMask{3u};
        static constexpr u32 kFrameSamplingHasHistory{4u};
        static constexpr u32 kFrameSamplingCycleShift{8u};
        static constexpr u32 kFrameSamplingCycleMask{0xffu};

        // Packs the reconstruction owner's committed sampling state into the frame
        // word. A frame without usable history packs zero, which keeps the display
        // readers on the deterministic cubic B-spline regardless of the cycle.
        [[nodiscard]] static constexpr u32 packSamplingKey(
            const u32 phase, const bool history_usable, const u32 cycle) noexcept {
            return history_usable ? ((cycle & kFrameSamplingCycleMask) << kFrameSamplingCycleShift) |
                                        (phase & kFrameSamplingPhaseMask) |
                                        kFrameSamplingHasHistory
                                  : 0u;
        }

        // Shared two-bit availability word, mirrored by the shader's
        // `m_has_resolved_cells` field. Bit 1 requires the same attempt's grids:
        // it is derived from the actual committed-grid binding outcome.
        static constexpr u32 kFrameHasResolvedCells{1u};
        static constexpr u32 kFrameHasParticleOwnership{2u};
        // The per-cell role publication (empty/terrain/particle) is available.
        static constexpr u32 kFrameHasCellRoles{8u};

        static_assert(sizeof(GridFrame) == 416u);
        static_assert(alignof(GridFrame) == 16u);
        // Mango matrices have non-trivial copy/destruction; their established
        // row-major wire representation is pinned by these size/offset checks.
        static_assert(PPR_OFFSETOF(GridFrame, m_inverse_view_projection) == 80u);
        static_assert(PPR_OFFSETOF(GridFrame, m_viewport) == 144u);
        static_assert(PPR_OFFSETOF(GridFrame, m_camera_spot_center) == 160u);
        static_assert(PPR_OFFSETOF(GridFrame, m_reserved_sampling0) == 172u);
        static_assert(PPR_OFFSETOF(GridFrame, m_layers) == 176u);
        static_assert(PPR_OFFSETOF(GridFrame, m_camera_world_x) == 304u);
        static_assert(PPR_OFFSETOF(GridFrame, m_camera_forward_x) == 316u);
        static_assert(PPR_OFFSETOF(GridFrame, m_camera_ortho) == 328u);
        static_assert(PPR_OFFSETOF(GridFrame, m_has_resolved_cells) == 332u);
        static_assert(PPR_OFFSETOF(GridFrame, m_material_gradient_scale_x) == 336u);
        static_assert(PPR_OFFSETOF(GridFrame, m_material_gradient_scale_y) == 340u);
        static_assert(PPR_OFFSETOF(GridFrame, m_reserved_sampling1) == 344u);
        static_assert(PPR_OFFSETOF(GridFrame, m_reserved_sampling2) == 348u);
        static_assert(PPR_OFFSETOF(GridFrame, m_ambient_irradiance) == 352u);
        static_assert(PPR_OFFSETOF(GridFrame, m_tuning) == 368u);

        // Background prerequisites (seeds, visuals/palette, camera/viewport,
        // ring slot) separate from the cached-backdrop encoding. The Editor
        // arms world lighting between them so the cache samples this attempt's
        // fine CH; legacy callers invoke both halves in order.
        [[nodiscard]] std::error_code prepareBackgroundInputs(
            const PreRenderContext &context, const CameraSnapshot &camera, const rhi::Viewport &viewport,
            const rhi::ScissorRect &scissor, bool released_scene = false);
        [[nodiscard]] std::error_code prepareBackground(
            const PreRenderContext &context, const CameraSnapshot &camera, const rhi::Viewport &viewport,
            const rhi::ScissorRect &scissor);
        [[nodiscard]] std::error_code renderBackground(const DrawContext &context);

        // Layer order is back to front; the default is the receiver used by reconstruction.
        [[nodiscard]] float backdropReceiverZ(u32 layer_order = 3u) const noexcept;


        // After the slab and opaque actors: composite the prepared field's
        // depth-writing class, then its optical class. Phase selects material
        // response independently of the depth/blend class.
        [[nodiscard]] std::error_code renderSolidLiquidParticles(const DrawContext &context);

        // After the field composite: gas tests at the front plane, with no
        // depth write. Its vertex entry rejects moving rows.
        [[nodiscard]] std::error_code renderGasParticles(
            const DrawContext &context, const GridParticleMotionFrame *motion = nullptr);

        // ------------------------------------------------------------------
        // screen-space particle surface (label + deferred attributes)
        // ------------------------------------------------------------------
        // One reconstruction method for the admitted phases over the same
        // prepared rows and indirect arguments the direct classes use:
        // a minimum-presence marker pass (nearest centre + material), a label
        // selection pass (L + Z), an attribute accumulation pass (Q + G) and one
        // per-scene-sample deferred composite per admitted class, all at the lane's
        // existing depth class slot.
        //
        // Admission is the publication's phase mask, not one material id: EVERY
        // valid liquid material present in the publication (visible or not) is
        // routed together, and each row is routed by its own palette phase. Zero
        // liquid materials admit nothing. The field has no filter, no history, no
        // dirty tiles and no partial clear; every target clears exactly every
        // rendered frame.
        // Unavailable targets are a successful skip; particleSurfaceUnavailable()
        // carries the reason. Errors still reject the submission.
        [[nodiscard]] std::error_code prepareParticleSurface(
            const PreRenderContext &context, const CameraSnapshot &camera, const rhi::Viewport &viewport,
            const rhi::ScissorRect &scissor);
        [[nodiscard]] std::error_code renderParticleSurface(
            const DrawContext &context, EGridParticleDrawClass draw_class);

        // Draw into a cleared premultiplied layer without a depth attachment.
        // The visibility SRV must be rendered with the field's camera, raster,
        // and sampling pattern and transitioned before this draw.
        struct ParticleLayerRaster {
            CameraSnapshot m_camera{};
            int2 m_extent{zero_v};
            int2 m_crop_origin{zero_v};
            float m_pixel_world{};
        };

        [[nodiscard]] Expected<ParticleLayerRaster> particleLayerRaster(
            const CameraSnapshot &camera, const PresentationGrid &grid) const;
        // Extend an existing scene raster without moving its sample lattice.
        [[nodiscard]] Expected<ParticleLayerRaster> guardParticleRaster(const CameraSnapshot &camera) const;
        // Update and cull against the guarded camera before preparing this field.
        [[nodiscard]] std::error_code prepareParticleSurfaceLayer(
            const PreRenderContext &context, const ParticleLayerRaster &raster);
        [[nodiscard]] std::error_code renderParticleSurfaceLayer(
            const DrawContext &context, rhi::ITextureView &visibility);

        // The independent snapshot matches the live D32 samples before particles draw.
        [[nodiscard]] std::error_code renderParticlesBeforeHable(
            const DrawContext &context, rhi::ITextureView &opaque_depth, const ParticleLayerRaster &raster,
            bool stationary = false, const GridParticleMotionFrame *motion = nullptr);
        [[nodiscard]] EParticleSurfaceUnavailable particleSurfaceUnavailable() const noexcept {
            return m_particle_surface_preparation == EParticleSurfacePreparation::skipped
                       ? m_particle_surface_unavailable
                       : EParticleSurfaceUnavailable::none;
        }

        // True when the phase is admitted for the rows this frame draws. Admission
        // is world-scoped: it is derived from the accepted packed metadata owner,
        // so a rejected incoming inventory cannot change it, and it is independent
        // of whether THIS frame encoded the field (a caller that draws particles
        // without prepareParticleSurface keeps every row direct and composites
        // nothing). Routing that also needs an encoded field uses
        // particleSurfaceClassAdmitted().
        [[nodiscard]] bool particleSurfaceAdmitted() const noexcept {
            return m_world.m_particle_surface.admitted();
        }
        // True when this frame encoded the field AND at least one admitted
        // material belongs to `draw_class`; only then is that class's composite
        // drawn. A mixed-class publication draws both, each rejecting the other
        // class's label.
        [[nodiscard]] bool particleSurfaceClassAdmitted(const EGridParticleDrawClass draw_class) const noexcept {
            return m_particle_surface_preparation == EParticleSurfacePreparation::ready and
                   m_world.m_particle_surface.admits(draw_class);
        }
        // The class mask of the admitted liquid materials (bit 1 opaque, bit 2
        // optical), for routing tests.
        [[nodiscard]] u32 particleSurfaceClassMask() const noexcept {
            return m_world.m_particle_surface.m_class_mask;
        }

        // Test-only surface target readback after the caller proves completion.
        // The splat outputs and the filtered field let probes compare before and
        // after smoothing. The marker is the separate minimum-presence record.
        struct ParticleSurfaceTargetsForTest {
            rhi::ITexture *m_label{};
            rhi::ITexture *m_depth{};
            rhi::ITexture *m_front_depth{};
            rhi::ITexture *m_base{};
            rhi::ITexture *m_normal{};
            rhi::ITexture *m_thermal{};
            rhi::ITexture *m_filtered_label{};
            rhi::ITexture *m_filtered_front_depth{};
            rhi::ITexture *m_filtered_base{};
            rhi::ITexture *m_filtered_normal{};
            rhi::ITexture *m_filtered_thermal{};
            rhi::ITexture *m_marker{};
            u32 m_class_mask{};
            float m_pixel_world{};
            // Raster samples per world native cell and the loaded halo of the last
            // encoded frame, so a probe can pin the tap count it is exercising.
            float m_samples_per_cell{};
            u32 m_halo{};
            u32 m_required_halo{};
        };
        [[nodiscard]] ParticleSurfaceTargetsForTest particleSurfaceTargetsForTest() const noexcept {
            if (m_particle_surface_preparation == EParticleSurfacePreparation::skipped) {
                return {};
            }

            const ParticleSurfaceSlot &slot = m_particle_surface_slots[m_particle_surface_slot];
            const auto &raw = slot.m_field;
            const auto &filtered = slot.filtered();
            return {
                raw.m_label.get(), slot.m_depth.get(), raw.m_front_depth.get(), raw.m_base.get(), raw.m_normal.get(),
                raw.m_thermal.get(), filtered.m_label.get(), filtered.m_front_depth.get(), filtered.m_base.get(),
                filtered.m_normal.get(), filtered.m_thermal.get(), slot.m_marker.get(),
                m_world.m_particle_surface.m_class_mask, m_particle_surface_pixel_world,
                m_particle_surface_filter_samples_per_cell, m_particle_surface_filter_halo,
                m_particle_surface_filter_required_halo};
        }

        // Test-only readiness and allocation observations.
        struct ParticleSurfacePreparationForTest {
            u64 m_allocation_attempts{};
            u64 m_budget_samples{};
            u32 m_slot{};
            EParticleSurfacePreparation m_preparation{EParticleSurfacePreparation::unprepared};
            EParticleSurfaceUnavailable m_unavailable{EParticleSurfaceUnavailable::none};
            bool m_encoded{};
        };

        [[nodiscard]] ParticleSurfacePreparationForTest particleSurfacePreparationForTest() const noexcept {
            return {
                m_particle_surface_allocation_attempts, m_particle_surface_budget_samples, m_particle_surface_slot,
                m_particle_surface_preparation, particleSurfaceUnavailable(), m_particle_surface_encoded};
        }

        // Test-only extent and reader fence of one surface ring slot, independent
        // of which slot the next prepare selects.
        struct ParticleSurfaceSlotForTest {
            rhi::ITexture *m_label{};
            u64 m_image_bytes{};
            FenceCompletionValue m_last_use{kFenceValueNone};
            u32 m_width{};
            u32 m_height{};
        };
        [[nodiscard]] ParticleSurfaceSlotForTest particleSurfaceSlotForTest(const u32 slot) const noexcept {
            if (slot >= kTileRingSize) {
                return {};
            }

            const ParticleSurfaceSlot &target = m_particle_surface_slots[slot];
            return {
                target.m_field.m_label.get(), target.m_image_bytes, target.m_last_use, target.m_width, target.m_height};
        }

        void preserveUnfilteredParticleFieldForTest() noexcept;

        // Override the static ceiling after reserve; nullopt restores the
        // device's boot-time value. Never sample native pressure for this seam.
        void setParticleSurfaceHeadroomForTest(const std::optional<u64> bytes) noexcept {
            m_particle_surface_test_ceiling = bytes;
        }

        // One-shot target-texture allocation failure seam. Only the particle
        // surface bundle's target creation consumes it; pipeline, view, sampler
        // and unrelated texture creation are unaffected.
        void setParticleTargetAllocationFailureForTest(
            u32 successful_creates_before_failure, std::error_code error) noexcept;

        // Call before the first surface preparation. Only fixtures retain D32
        // and request copy-source usage on the surface targets for readback.
        void preserveParticleSelectionDepthForTest() noexcept;

        // Convenience for single-pass callers (capture and fixtures): all three
        // classes in the same order, gas last.
        [[nodiscard]] std::error_code renderParticles(const DrawContext &context);

        // A host selects this view only after joint CPU/GPU commit. Old packets
        // are rejected on the owner lane before any upload/encoding touches it.
        //
        // "Current" is the frame's right to proceed, not the view's liveness: no
        // offered view means the frame carries seeds or a hold, neither of which
        // reads solver storage, so neither rejects the frame. An offered view
        // must belong to this world; `applyGpuParticleView` maps a not-current
        // view to the hold skip instead of failing (findings D10-D12).
        [[nodiscard]] bool gpuParticleFrameCurrent(const std::optional<GridParticleGpuView> &view) const noexcept;
        [[nodiscard]] std::optional<GridParticlePresentationIdentity> activeParticlePresentation() const noexcept;
        [[nodiscard]] std::optional<GridParticlePresentationIdentity> drawnParticleIdentity(
            bool released_scene) const noexcept;
        [[nodiscard]] std::optional<GridParticlePresentationIdentity> omittedParticleIdentity(
            bool particles_enabled) const noexcept;
        [[nodiscard]] std::error_code applyGpuParticleView(const GridParticleGpuView &view);
        [[nodiscard]] std::error_code prepareGpuParticles(const PreRenderContext &context, u32 census_world_edge = 0u);
        [[nodiscard]] std::error_code prepareParticleMotion(
            const PreRenderContext &context, GridParticleMotionFrame &motion);
        [[nodiscard]] Expected<GridParticleCensus> readParticleCensus(
            FenceCompletionValue completed, FenceCompletionValue capture_submission);

        // Strong immutable publication owners for the world-lighting consumer.
        // The visible/source palettes and full-domain terrain buffer are built
        // together from one admitted catalog version; the thermal table is the
        // pass device's single uploaded copy. The pass never resolves a hidden
        // service for these owners.
        [[nodiscard]] Expected<lighting::WorldLightingInputs> lightingInputs() const;

        // Normal (non-logging) availability query for production branching:
        // true when the admitted world supplies every publication owner for
        // the projector's fixed domain. Other extents use the flat fallback.
        [[nodiscard]] bool lightingInputsAvailable() const noexcept {
            return m_world.m_world_edge == WorldLightingPass::kWorldEdge and
                   m_thermal_lut and
                   m_world.m_terrain_cells and
                   m_world.m_terrain_palette and
                   m_world.m_source_materials;
        }

        /// A slab in the projector's domain must publish lighting in stage A.
        /// Missing inputs are a preparation error, even on its first frame.
        [[nodiscard]] bool worldLightingRequired() const noexcept {
            return (m_world.m_slab and m_world.m_world_edge == WorldLightingPass::kWorldEdge) or
                   lightingInputsAvailable();
        }

        // Numeric slab install/edit staging on the GridPass owner lane. The
        // install takes its fixed metric and boundary material from this world.
        // The ticket is the operation sequence within this world. The owner
        // supplies only the accepted world's payloads, with increasing tickets.
        [[nodiscard]] std::error_code stageSlabInitial(
            u32 edge, u64 revision, Array<u32> initial_words, Array<SlabBlockUpload> blocks, u64 seed = 0u);
        [[nodiscard]] std::error_code stageSlabEdits(
            u64 ticket, u64 revision, Array<SlabWordRange> static_word_ranges, Array<u32> static_words,
            Array<SlabBlockUpload> blocks);
        /// A retained or unrelated frame cannot submit an earlier edit offer.
        /// The activated world's initial upload remains pending.
        void discardPendingSlabEdit() noexcept;
        [[nodiscard]] std::error_code prepareSlabUploads(const PreRenderContext &context);
        void discardUnsubmittedSlab() noexcept;
        [[nodiscard]] bool slabActive() const noexcept {
            return m_world.m_slab != nullptr;
        }

        [[nodiscard]] u64 slabRevision() const noexcept;
        [[nodiscard]] u64 slabEditCountForTest() const noexcept;
        [[nodiscard]] rhi::IBuffer *slabInstancesForTest() const noexcept;
        [[nodiscard]] std::pair<rhi::IBuffer *, std::size_t> slabIndirectBufferForTest() const noexcept;

        [[nodiscard]] SlabWorkCounts takeSlabWorkCounts() noexcept {
            return std::exchange(m_slab_work, SlabWorkCounts{});
        }

        [[nodiscard]] u64 encodedCommandCount() const noexcept {
            return m_draw_commands + m_dispatch_commands;
        }

        // ------------------------------------------------------------------
        // world-lighting owner
        // ------------------------------------------------------------------
        // The projection owner lives in the active WorldResources value with
        // its resolved cells, scratch and status tickets. These operations
        // delegate to it on the owner lane; no renderer or global service owns
        // world-lighting state.

        [[nodiscard]] std::error_code prepareWorldLighting(
            const PreRenderContext &context, const WorldLightingFrame &frame);

        struct SceneStaging {
            bool m_applied{};
            bool m_uploaded{};
            bool m_ready{};
        };

        struct ReleasedSceneFacts {
            ReleasedSceneStamp m_stamp{};
            GridWorldIdentity m_world{};
            u64 m_coverage_revision{};
            FenceCompletionValue m_actors{kFenceValueNone};
            WorldLightingFrame m_lighting{};
        };

        void discardLiveScene() noexcept;
        [[nodiscard]] Expected<ERenderPreparation> prepareScene(
            const PreRenderContext &context, const CameraSnapshot &camera, const rhi::Viewport &viewport,
            const rhi::ScissorRect &scissor, const WorldLightingFrame &lighting, const GpuSceneRange &lighting_timing,
            const GpuSceneRange &particle_timing, const GridStagedFrame *live, SceneStaging staging,
            const ReleasedSceneStamp *released, bool &lighting_armed, ParticleLayerRaster &particle_raster,
            GridParticleMotionFrame *motion = nullptr);
        void installReleasedScene(
            const GridStagedFrame &stage, const WorldBoundary &boundary, SceneStaging staging,
            const WorldLightingFrame &lighting, u64 coverage, FenceCompletionValue actors,
            FenceCompletionValue submission) noexcept;
        [[nodiscard]] std::optional<ReleasedSceneFacts> releasedScene(ReleasedSceneStamp expected) const noexcept;
        [[nodiscard]] std::optional<ReleasedSceneStamp> releasedSceneStamp() const noexcept;
        [[nodiscard]] bool hasParticleEndpoint() const noexcept {
            return m_world.m_gpu_particles and
                   m_world.m_gpu_particles->m_packed_owner and
                   m_world.m_gpu_particles->m_interpolation < 1.0f;
        }
        void invalidateReleasedScene() noexcept;

        [[nodiscard]] std::optional<GridParticlePresentationIdentity> releasedParticleIdentity() const noexcept;
        [[nodiscard]] std::optional<WorldLightingPass::HrcGpuTiming> lastWorldLightingHrcGpuTiming() const noexcept;
        [[nodiscard]] bool worldLightingHeld() const noexcept {
            return m_world.m_lighting and m_world.m_lighting->heldAttempt();
        }

        [[nodiscard]] std::error_code finalizeWorldLighting(const PreRenderContext &context);
        [[nodiscard]] std::error_code bindWorldLighting(rhi::ShaderCursor &cursor) const;
        // C-stage retained inspection overlay. The active world owns the
        // published data; the caller's submission fence extends its readers
        // through notifyWorldLightingReadSubmitted.
        [[nodiscard]] bool inspectionAvailable() const noexcept;
        [[nodiscard]] std::error_code renderWorldLightingInspection(
            const DrawContext &context, const CameraSnapshot &camera, const LightingInspectionSettings &settings);
        void notifyWorldLightingSubmitted(FenceCompletionValue value) noexcept;
        void notifyWorldLightingReadSubmitted(FenceCompletionValue value) noexcept;
        void discardWorldLightingUnsubmitted() noexcept;
        // Settles a definitely-unsubmitted particle preparation: clears the pending
        // pack and orientation tokens and restores the accepted draw source. The
        // editor's definite pre-submit rejection calls this beside the lighting
        // discard; the ambiguous-submission quarantine is untouched.
        void discardUnsubmittedParticles() noexcept;
        [[nodiscard]] std::error_code collectWorldLightingCompleted(
            FenceCompletionValue completed,
            std::optional<WorldLightingPass::HrcTimingObserver> observer = std::nullopt);
        [[nodiscard]] WorldLightingPass *activeWorldLightingForTest() const noexcept {
            return m_world.m_lighting.get();
        }

        // Tests-only observation of the retiring world bundle. The lighting
        // owner is borrowed and valid only while m_present is true.
        struct RetiringWorldForTest {
            bool m_present{};
            u64 m_job_id{};
            u64 m_world_generation{};
            FenceCompletionValue m_last_reader{kFenceValueNone};
            WorldLightingPass *m_lighting{};
        };

        [[nodiscard]] RetiringWorldForTest retiringWorldForTest() const noexcept {
            RetiringWorldForTest value{};
            if (m_retiring_world) {
                value.m_present = true;
                value.m_job_id = m_retiring_world->m_job_id;
                value.m_world_generation = m_retiring_world->m_world_generation;
                value.m_last_reader = m_retiring_world->m_last_reader;
                value.m_lighting = m_retiring_world->m_lighting.get();
            }

            return value;
        }

        // Pure CPU planner: keeps the submissions whose tile boxes (expanded
        // by kGridCullEpsilon) intersect the snapshot frustum. Renders
        // nothing, so it is unit-testable without a device.
        [[nodiscard]] static Expected<GridTilePlan> planTiles(
            const CameraSnapshot &snapshot, std::span<const GridTileSubmission> submissions, float cell_size_m = 1.0f);
        [[nodiscard]] static bool tileVisible(
            const CameraSnapshot &snapshot, const GridTileRange &range, float cell_size_m) noexcept;

        [[nodiscard]] std::error_code initialize(
            IRhiService &rhi_service, IShaderService &shader_service, const std::filesystem::path &content_dir);

        // Explicit owned-frame sampling policy.
        // `sampling_key` is the reconstruction owner's packSamplingKey output for
        // the frame being prepared; zero keeps every display-field reader on the
        // deterministic cubic B-spline.
        // `camera_spot_window` is the visible window in jittered scene raster
        // coordinates; absence disables direct camera lighting.
        [[nodiscard]] std::error_code update(
            TimeSpan dt, const CameraSnapshot &camera_view, bool spatial_msaa = false,
            float2 material_gradient_scale = float2{1.0f, 1.0f}, u32 sampling_key = 0u,
            float3 ambient_irradiance = float3{0.0f, 0.0f, 0.0f},
            std::optional<rhi::Viewport> camera_spot_window = std::nullopt, const GridRenderTuning &tuning = {});
        [[nodiscard]] std::error_code validateSpatialContent() const noexcept;

        // CPU reference draw path: plan (cull) -> resolve payloads (cache hit, or
        // stage cold from the submission) -> upload the tile payload ring ->
        // one instanced draw (6 verts per quad, startInstanceLocation 0).
        [[nodiscard]] std::error_code render(const DrawContext &draw_context);

        // Production lane: prepare the installed slab's indirect list, or reset
        // and cull the debug tiles on the GPU. Draws consume the prepared list.
        [[nodiscard]] std::error_code prepareGpuVisibility(
            const PreRenderContext &context, bool released_scene = false);
        [[nodiscard]] std::error_code prepareReleasedParticles(const PreRenderContext &context);
        [[nodiscard]] std::error_code renderGpuIndirect(
            const DrawContext &context, bool hable_eligibility = false, bool bicubic_hrc_probes = true);

        // Translucent terrain second pass (Task 9). Draws the same chunk quad
        // geometry as renderGpuIndirect but discards opaque cells and uses a
        // depth-test / no-depth-write blended pipeline, ordered after the
        // particle/fluid pass so transparent cells composite over them.
        [[nodiscard]] std::error_code renderTranslucent(const DrawContext &context);

        // Test readback after the caller proves completion. Borrowed current-slot
        // buffers remain owned by this pass; production never reads them on CPU.
        [[nodiscard]] std::pair<rhi::IBuffer *, rhi::IBuffer *> visibilityBuffersForTest() const noexcept {
            const VisibilitySlot &slot = m_visibility_slots[m_tile_ring_cursor];
            return {slot.m_args.get(), slot.m_ids.get()};
        }

        // The one device-lifetime immutable BRDF integration table. Readers keep
        // their strong references through the frame fence; teardown releases it
        // after renderer completion and before RHI shutdown.
        [[nodiscard]] rhi::ITexture *brdfLutForTest() const noexcept {
            return m_brdf_lut.get();
        }

        // Read-only owners used by material probes that exercise the real
        // palette/descriptor heap. They borrow the pass's active world.
        [[nodiscard]] rhi::IBuffer *terrainPaletteForTest() const noexcept {
            return m_world.m_terrain_palette.get();
        }
        [[nodiscard]] rhi::IBuffer *textureDescriptorsForTest() const noexcept {
            return m_world.m_texture_inventory and m_world.m_texture_inventory->m_cache
                       ? m_world.m_texture_inventory->m_cache->descriptorBuffer()
                       : nullptr;
        }
        [[nodiscard]] rhi::DescriptorHandle terrainSamplerHandleForTest() const noexcept {
            return m_terrain_sampler_handle;
        }
        // The word the next frame upload will carry in GridFrame::m_reserved_sampling0.
        [[nodiscard]] u32 samplingKeyForTest() const noexcept {
            return m_sampling_key;
        }

        // Tests-only: binds externally prepared categorical state (resolved
        // cells + display fine CH) to the real material/gas program without
        // driving the full cascade transport. The pass retains strong owners
        // until shutdown/device loss. Production never calls these.
        [[nodiscard]] std::error_code setLightingBuffersForTest(
            rhi::ComPtr<rhi::IBuffer> resolved, rhi::ComPtr<rhi::ITexture> dc, rhi::ComPtr<rhi::IBuffer> ac);
        // Tests-only: publishes the committed per-native-cell winner grid that
        // carries particle ownership, the second half of the resolved-cell
        // publication. Resolved cells and the winner grid are one publication
        // authority, so neither seam flips the ownership bit alone: the bit is
        // reported only once both are present.
        [[nodiscard]] std::error_code setParticleOwnershipForTest(rhi::ComPtr<rhi::IBuffer> best_row);

        // Tests-only: runs the same terrain ownership authority the draw path
        // uses (bit derivation + `g_best_row` binding) and reports the
        // availability word the terrain frame would carry. `availability` bit 1
        // is set only when the current attempt's committed grid was actually
        // bound; the zero fallback leaves it clear.
        [[nodiscard]] std::error_code bindTerrainLightingForTest(
            rhi::IDevice &device, rhi::ShaderCursor &cursor, u32 &availability);

        // Tests-only: true when the last terrain ownership authority call bound
        // the zero fallback instead of the current attempt's committed grid.
        [[nodiscard]] bool terrainOwnershipFallbackUsedForTest() const noexcept {
            return m_terrain_ownership_fallback_used;
        }

        // Test-only ownership observations for the terrain staging lifetime.
        [[nodiscard]] rhi::IBuffer *terrainStagingForTest() const noexcept {
            return m_world.m_terrain_staging.get();
        }
        // Tests-only: the zero resolved-cell/CH fallback bound when no current
        // field exists. It is created on first background/material binding.
        [[nodiscard]] rhi::IBuffer *lightingFallbackForTest() const noexcept {
            return m_lighting_fallback.get();
        }
        [[nodiscard]] u32 pendingDeferredReleaseCountForTest() const noexcept {
            return m_deferred_releases.pendingCount();
        }

        [[nodiscard]] std::array<rhi::IBuffer *, 3u> particleBuffersForTest() const noexcept {
            if (not m_world.m_gpu_particles) {
                return {};
            }
            const auto &particles = *m_world.m_gpu_particles;
            const auto &slot = particles.m_slots[particles.m_selected_slot];
            return {particles.m_packed.get(), slot.m_args.get(), slot.m_ids.get()};
        }

        // The selected slot's pair-packed six-byte conic records: probe owner for
        // the capacity sizing and for a CPU-mirror comparison of the GPU packing.
        [[nodiscard]] rhi::IBuffer *particleConicForTest() const noexcept {
            if (not m_world.m_gpu_particles) {
                return nullptr;
            }
            const auto &particles = *m_world.m_gpu_particles;
            return particles.m_slots[particles.m_selected_slot].m_conic.get();
        }

        // Rows of the accepted packed publication a held frame culls.
        [[nodiscard]] u32 particlePackedCountForTest() const noexcept {
            return m_world.m_gpu_particles ? m_world.m_gpu_particles->m_packed_count : 0u;
        }

        // Test-only orientation history roles: {accepted, candidate}. The accepted
        // role is what the next update slews from and what a repeated publication
        // binds; the candidate is this publication's uncommitted write. Both are
        // null before the first prepared publication.
        [[nodiscard]] std::array<rhi::IBuffer *, 2u> particleOrientationRolesForTest() const noexcept {
            if (not m_world.m_gpu_particles) {
                return {};
            }
            const auto &particles = *m_world.m_gpu_particles;
            return {particles.m_orientation[0u].get(), particles.m_orientation[1u].get()};
        }
        [[nodiscard]] u32 particleOrientationAcceptedRoleForTest() const noexcept {
            return m_world.m_gpu_particles ? m_world.m_gpu_particles->m_orientation_accepted_role : 0u;
        }
        [[nodiscard]] bool particleOrientationValidForTest() const noexcept {
            return m_world.m_gpu_particles ? m_world.m_gpu_particles->m_orientation_valid : false;
        }
        // Rows the accepted history covers (the metadata count at acceptance).
        [[nodiscard]] u32 particleOrientationCountForTest() const noexcept {
            return m_world.m_gpu_particles ? m_world.m_gpu_particles->m_orientation_count : 0u;
        }
        // The buffer this frame's particle draw reads: the candidate when the frame
        // encoded an update, otherwise the accepted role or the retained history.
        [[nodiscard]] rhi::IBuffer *particleOrientationDrawForTest() const noexcept {
            return m_world.m_gpu_particles ? m_world.m_gpu_particles->m_orientation_draw.get() : nullptr;
        }
        // The complete accepted history between publications: roles[accepted] when
        // that role is valid, otherwise the retained pre-growth allocation.
        [[nodiscard]] rhi::IBuffer *particleOrientationAcceptedForTest() const noexcept {
            if (not m_world.m_gpu_particles) {
                return nullptr;
            }
            const auto &particles = *m_world.m_gpu_particles;
            return particles.m_orientation_role_valid
                       ? particles.m_orientation[particles.m_orientation_accepted_role].get()
                       : particles.m_orientation_history.get();
        }
        [[nodiscard]] rhi::IBuffer *particleOrientationHistoryForTest() const noexcept {
            return m_world.m_gpu_particles ? m_world.m_gpu_particles->m_orientation_history.get() : nullptr;
        }

        // Test-only publication observations: the state the last applied stage
        // carried, the consecutive held preparations since the last current
        // publication, and the source epoch of the last completed pack.
        [[nodiscard]] EParticlePresentation particlePresentationForTest() const noexcept {
            return m_world.m_particle_presentation;
        }
        [[nodiscard]] u64 particleHoldAttemptsForTest() const noexcept {
            return m_world.m_particle_hold_attempts;
        }
        [[nodiscard]] u64 particlePackedEpochForTest() const noexcept {
            return m_world.m_gpu_particles ? m_world.m_gpu_particles->m_packed_epoch : std::numeric_limits<u64>::max();
        }

        // Pack dispatches encoded so far. A held preparation encodes none, so a
        // hold can never be confused with a re-pack by another lane's counters.
        [[nodiscard]] u64 particlePackEncodesForTest() const noexcept {
            return m_particle_pack_encodes;
        }

        // Test-only: the cached pipeline of one particle draw class, or nullptr
        // before that class first drew in this pass. Its reflected description
        // carries the declaration order and depth/blend state.
        [[nodiscard]] rhi::IRenderPipeline *particlePipelineForTest(EGridParticleDrawClass draw_class) const noexcept;

        // Diagnostic-only timestamp pairs: pack/cull, element splat, density
        // splat, filter, composite, and the particle draw interval (10 opens at
        // the first particle class, 11 closes after the last, so it spans the
        // opaque, optical and gas class draws). The caller permits one
        // instrumented frame in flight and resets/reads after its exact fence.
        [[nodiscard]] std::error_code setParticleTimingQueriesForTest(
            rhi::ComPtr<rhi::IQueryPool> queries, FenceCompletionValue completed);

        // Infallible teardown: clears staged submissions, tile cache, and
        // counters, then releases GPU objects; always returns success.
        [[nodiscard]] std::error_code shutdown();

        // Device-loss hook: drops GPU objects (pipeline root, payload ring),
        // parks uploads, and drops staged submissions while RETAINING the
        // tile cache and counters so resolveCached keeps serving while
        // GPU-touching calls fail closed. Restart is shutdown + initialize.
        [[nodiscard]] std::error_code notifyDeviceLost() noexcept;

        // Staged submissions (copied): fail-closed (invalid_argument) on a
        // malformed range or a reserved dirty-mask bit. Pure CPU: needs no
        // device, so device-free tests and the colony translator can stage
        // before (or without) initialize; only render touches the GPU.
        [[nodiscard]] std::error_code submitTiles(std::span<const GridTileSubmission> submissions);

        void clearTiles() noexcept;

        // Invalidates CPU tile/cell caches without discarding staged tiles.
        // Render-thread confined; keeps the GPU atlas alive until teardown,
        // and slot rewrites require completed reader-fence proof.
        void clearCache() noexcept;

        // Dirty-chunk upload lane: writes the request view into the
        // pass-owned cache for exactly the dirty tiles of the staged
        // submission, and returns the uploaded tile count. Quiescent (clean)
        // chunks upload nothing and keep serving from the cache. Pure CPU
        // like submitTiles: needs no device. Render-thread confined like
        // every other mutator.
        [[nodiscard]] Expected<u32> requestUpload(const GridUploadRequest &request);

        /// Staged upload row carried by a staged frame; the type itself lives at
        /// namespace scope (see below) and keeps the established nested spelling.
        using GridStagedUpload = ::pP::GridStagedUpload;

        /// Staged frame applied by this pass; the type itself lives at namespace
        /// scope (see below) and keeps the established nested spelling here.
        using GridStagedFrame = ::pP::GridStagedFrame;

        // Applies one owned staging payload on the pass's owner lane:
        // optional cache drop, then staged tiles, then dirty uploads (the
        // same validation the translator's synchronous path used). On an
        // upload failure the pass clears its staged tiles + cache and
        // returns the error; the client must full-refresh on recovery.
        [[nodiscard]] std::error_code applyStagedFrame(const GridStagedFrame &stage);

        // Interactive publication never waits. False retains the previous GPU
        // table and edit acknowledgments while a bounded cohort is prepared.
        [[nodiscard]] Expected<bool> tryPrepareCellUploads(
            rhi::IDevice &device, FenceCompletionValue completed, u32 chunk_budget = 8u);

        // Owner-lane candidate preparation retains the active world. Identity
        // must match at activation; at most active+candidate or active+retiring
        // resource bundles exist. Readiness alone never activates a candidate.
        [[nodiscard]] std::error_code stageWorldCandidate(
            u64 job_id, u64 world_generation, const GridStagedFrame &stage, bool uploads_complete = true);
        [[nodiscard]] std::error_code appendWorldCandidate(
            u64 job_id, u64 world_generation, std::span<const GridStagedUpload> uploads, bool final_batch);
        [[nodiscard]] Expected<bool> advanceWorldCandidate(
            rhi::IDevice &device, FenceCompletionValue completed, u32 chunk_budget = 8u);
        [[nodiscard]] std::error_code activateWorldCandidate(u64 job_id, u64 world_generation, u64 fingerprint);
        void cancelWorldCandidate(u64 job_id) noexcept;
        [[nodiscard]] bool worldCandidateAdmissionReady(FenceCompletionValue completed) noexcept;
        [[nodiscard]] bool worldCandidateMatches(u64 job_id, u64 world_generation, u64 fingerprint) const noexcept;
        [[nodiscard]] u64 worldGeneration() const noexcept {
            return m_world.m_world_generation;
        }

        [[nodiscard]] GridWorldIdentity activeWorldIdentity() const noexcept {
            return {m_world.m_job_id, m_world.m_world_generation, m_world.m_content_fingerprint};
        }

        [[nodiscard]] u32 retainedAtlasCountForTest() const noexcept;
        [[nodiscard]] GridPassObservations observations() const noexcept;
        [[nodiscard]] u64 atlasDeferredCount() const noexcept {
            return m_atlas_deferred_count;
        }
        [[nodiscard]] u64 atlasUploadedBytes() const noexcept {
            return m_atlas_uploaded_bytes;
        }

        // Cache probe: the cached payload for a live entry. Quiescent tiles
        // are served here without touching the GPU. Stale or never-uploaded
        // chunk → invalid_argument.
        [[nodiscard]] Expected<GridTilePayload> resolveCached(u32 chunk_id) noexcept;

        // P1 fence settlement: records the fence value signalled by the
        // frame's SUBMIT for the ring slot this frame rotated onto. Called
        // by the frame owner after a successful submit; never called when
        // the submit failed (the slot keeps its older value, which is
        // conservative and safe: unwritten-or-stale contents are always
        // overwritten before any later use).
        void notifyFrameSubmitted(FenceCompletionValue submit_value, bool released_scene = false) noexcept;

        // The retired queue-idle preparation path leaves zero serializations.
        // Keep that historical telemetry query alongside actual writes/growth waits.
        [[nodiscard]] u64 atlasSerializationCount() const noexcept {
            return 0u;
        }
        [[nodiscard]] u64 atlasWriteCount() const noexcept {
            return m_atlas_write_count;
        }

        [[nodiscard]] u64 residentTableBuildCount() const noexcept {
            return m_resident_table_build_count;
        }
        [[nodiscard]] u64 residentTableUploadCount() const noexcept {
            return m_resident_table_upload_count;
        }
        [[nodiscard]] u64 growthWaitCount() const noexcept {
            return m_growth_wait_count;
        }
        // Last-use completion per shared render slot.
        [[nodiscard]] std::array<FenceCompletionValue, 3u> slotCompletionValues() const noexcept {
            return m_tile_slot_values;
        }

        [[nodiscard]] u64 uploadCount() const noexcept {
            return m_upload_count;
        }
        [[nodiscard]] u64 cacheHitCount() const noexcept {
            return m_cache_hit_count;
        }
        [[nodiscard]] u32 stagedTileCount() const noexcept {
            return safe_narrowing(m_world.m_submitted_tiles.size());
        }
        [[nodiscard]] u32 cachedTileCount() const noexcept {
            return safe_narrowing(m_world.m_tile_cache.size());
        }

    private:
        friend class ApplicationEditor;

        // The editor's synchronous owner execution holds the request slot
        // until stage A settles and releases any embedded slab borrow.
        [[nodiscard]] Expected<SceneStaging> stageLiveScene(
            const GridStagedFrame &stage, rhi::IDevice &device, FenceCompletionValue completed);
        void releaseLiveSceneInputs() noexcept;

        // ------------------------------------------------------------------
        // validation and planning
        // ------------------------------------------------------------------

        [[nodiscard]] static std::error_code validateSubmission_(const GridTileSubmission &submission) noexcept;

        // True when this frame may read the cached backdrop: a visible planned
        // terrain tile contains an optical-blend cell, or an optical particle
        // chunk intersects the current camera. Current-frame content and camera
        // only; the non-spatial copy path is handled by prepareBackgroundInputs
        // because it samples the whole bake regardless of these draws.
        [[nodiscard]] bool backdropConsumerVisible_() const;

        struct GridCachedPipeline;

        // ------------------------------------------------------------------
        // resolve, upload, and encode
        // ------------------------------------------------------------------

        // Payload-ring depth: 3 slots > 2 frame credits, so the selected
        // slot is complete without waiting whenever submissions retired in
        // order; the wait fallback covers the rest. Declared before the
        // pipeline entry below, whose per-slot roots are sized by it.
        static constexpr u32 kTileRingSize{3u};
        static_assert(kTileRingSize == kFrameRingSlots);

        // Dense material palette capacity and terrain upload staging bound.
        // Both the visible palette and the derived source palette use the same
        // size rule; chunk uploads are bounded like the existing cell cohort.
        static constexpr u32 kTerrainUploadChunks{8u};

        [[nodiscard]] static constexpr u32 materialPaletteSize(const bool has_visuals) noexcept {
            return has_visuals ? kGridMaterialPaletteCapacity : 1u;
        }

        std::error_code createShaderProgram_(
            IShaderService &shader_service, rhi::IDevice &device, const std::filesystem::path &content_dir);
        std::error_code createVisibilityPrograms_(
            IShaderService &shader_service, rhi::IDevice &device, const std::filesystem::path &content_dir);
        std::error_code ensureVisibilityBuffers_(rhi::IDevice &device);
        std::error_code ensureSurfaceBuffers_(rhi::IDevice &device);
        [[nodiscard]] std::error_code bindMaterialBuffers_(
            rhi::IDevice &device, rhi::ShaderCursor &cursor, u32 &availability);
        std::error_code bindSurfaceBuffers_(
            rhi::IDevice &device, rhi::ShaderCursor &cursor, bool retained_table, u32 &availability,
            GridCachedPipeline *pipeline = nullptr, std::optional<u32> owner_slot = {});
        [[nodiscard]] Expected<bool> prepareTerrainVisuals_(rhi::IDevice &device, u32 image_budget);
        [[nodiscard]] std::error_code ensureTerrainSampler_(rhi::IDevice &device);
        [[nodiscard]] std::error_code stageDiagnostic_(const GridStagedFrame &stage);
        [[nodiscard]] std::error_code appendDiagnostic_(const GridStagedUpload &upload);
        [[nodiscard]] Expected<bool> prepareDiagnostic_(rhi::IDevice &device, u32 chunk_budget);

        struct GridCachedPipeline {
            rhi::ComPtr<rhi::IRenderPipeline> m_pipeline{};
            // Per-slot ROOT shader objects (one per ring slot), each with
            // its own resolved g_grid_frame cursor. The frame writes only
            // its selected slot's cursor and binds only that slot's root,
            // so no submission ever observes another frame's constants —
            // the persistent-root mutation pattern is gone. A signature
            // change defers the whole entry (pipeline + all roots) through
            // m_deferred_releases instead of dropping it mid-flight.
            std::array<rhi::ComPtr<rhi::IShaderObject>, kTileRingSize> m_slot_roots{};
            std::array<rhi::ShaderCursor, kTileRingSize> m_slot_frame_cursors{};
            std::array<std::vector<rhi::ComPtr<rhi::ITextureView>>, kTileRingSize> m_slot_backdrop_owners{};
            std::array<rhi::IBuffer *, kTileRingSize> m_slot_atlases{};
            std::array<FenceCompletionValue, kTileRingSize> m_slot_last_use{};
            std::array<u64, kTileRingSize> m_slot_world_generation{};
            std::array<u64, kTileRingSize> m_slot_world_job_id{};
            std::array<bool, kTileRingSize> m_slot_encoded{};
            std::array<rhi::IBuffer *, kTileRingSize> m_slot_particle_buffers{};
            std::array<rhi::ITextureView *, kTileRingSize> m_slot_backdrop_views{};
            std::array<bool, kTileRingSize> m_slot_stale_bindings{};
        };

        [[nodiscard]] std::error_code ensurePipelineRoots_(rhi::IDevice &device, GridCachedPipeline &pipeline);

        // Every signature-keyed render pipeline cache this pass owns. Update,
        // submission accounting, retirement and backdrop release walk this one
        // list so a new lane cannot be missed by one of them.
        [[nodiscard]] std::array<std::optional<GridCachedPipeline> *, 14u> cachedPipelines_() noexcept {
            return {
                &m_cached_pipeline, &m_particle_gas_pipeline, &m_background_pipeline, &m_background_copy_pipeline,
                &m_background_spatial_pipeline, &m_particle_surface_marker_pipeline,
                &m_particle_surface_select_pipeline, &m_particle_surface_accumulate_pipeline,
                &m_particle_surface_composite_opaque_pipeline, &m_particle_surface_composite_optical_pipeline,
                &m_particle_surface_layer_pipeline, &m_particle_scene_pipelines[0u], &m_particle_scene_pipelines[1u],
                &m_particle_scene_pipelines[2u]};
        }
        [[nodiscard]] std::array<const std::optional<GridCachedPipeline> *, 14u> cachedPipelines_() const noexcept {
            return {
                &m_cached_pipeline, &m_particle_gas_pipeline, &m_background_pipeline, &m_background_copy_pipeline,
                &m_background_spatial_pipeline, &m_particle_surface_marker_pipeline,
                &m_particle_surface_select_pipeline, &m_particle_surface_accumulate_pipeline,
                &m_particle_surface_composite_opaque_pipeline, &m_particle_surface_composite_optical_pipeline,
                &m_particle_surface_layer_pipeline, &m_particle_scene_pipelines[0u], &m_particle_scene_pipelines[1u],
                &m_particle_scene_pipelines[2u]};
        }

        struct ParticleChunk {
            std::shared_ptr<const Array<GridParticleInstance>> m_source{};
            // Current accepted particle bounds and optical presence, maintained
            // when the source changes. The bake-elision rule uses them as its
            // current-frame particle authority; there is no previous-frame state.
            float2 m_bounds_min{zero_v};
            float2 m_bounds_max{zero_v};
            bool m_dirty{};
            bool m_has_optical{};
        };

        // Each completed particle slot owns its completion-selected compaction
        // buffers and optional capture storage; gas disks share the one packed
        // source and draw resources.
        struct ParticleCensusStorage {
            rhi::ComPtr<rhi::IBuffer> m_projected{}, m_readback{};
            rhi::ComPtr<rhi::IShaderObject> m_root{};
            rhi::IDevice *m_device{}; // Actual allocator; device outlives pass slots.
            GridParticlePresentationIdentity m_identity{};
            FenceCompletionValue m_submission{kFenceValueNone};
            u64 m_device_epoch{};
            u32 m_count{}, m_world_edge{};
            bool m_encoded{};
        };

        struct GpuParticleSlot {
            rhi::ComPtr<rhi::IBuffer> m_ids{}, m_args{}, m_conic{};
            std::optional<GridParticleGpuView> m_reader{};
            std::unique_ptr<ParticleCensusStorage> m_census{};
        };

        // Inputs of the retained visibility compaction. A held frame recomputes
        // them from the current camera and the retained rows; when they are
        // unchanged, rank/scan/scatter would reproduce the retained ids,
        // arguments and conic exactly, so the hold reuses them instead of
        // re-encoding. This is why a repeated publication with an unchanged
        // camera stays bit-identical and costs no dispatch.
        struct ParticleCullKey {
            std::array<std::array<float, 4u>, 6u> m_planes{};
            std::array<std::array<float, 4u>, 6u> m_surface_planes{};
            float m_guard{};
            float m_centre_layer{};
            u32 m_count{};

            [[nodiscard]] bool operator==(const ParticleCullKey &) const = default;
        };

        struct GpuParticleStorage {
            std::array<std::array<rhi::ComPtr<rhi::IShaderObject>, kTileRingSize>, 4u> m_roots{};
            std::array<GpuParticleSlot, kTileRingSize> m_slots{};
            rhi::ComPtr<rhi::IBuffer> m_packed{}, m_ranks{}, m_counts{}, m_prefix{};
            rhi::ComPtr<rhi::IBuffer> m_position_history{};

            // Two transactional orientation roles, indexed by role, 4 B per
            // capacity row each. `m_orientation_history` is the complete accepted
            // history the next update reads and a hold draws; it usually aliases
            // one role, but after a capacity growth it is the retained old
            // allocation until the first post-growth candidate submission succeeds.
            // The fresh growth roles are never read before that acceptance.
            // `m_orientation_draw` is resolved per frame: the candidate when this
            // frame encoded an update, otherwise the accepted role or the retained
            // history.
            std::array<rhi::ComPtr<rhi::IBuffer>, 2u> m_orientation{};
            rhi::ComPtr<rhi::IBuffer> m_orientation_history{};
            rhi::ComPtr<rhi::IBuffer> m_orientation_draw{};
            std::shared_ptr<const GridParticleMetadataResource> m_orientation_metadata{};
            std::shared_ptr<const GridParticleMetadataResource> m_pending_orientation_metadata{};
            GridWorldIdentity m_orientation_world{};
            GridWorldIdentity m_pending_orientation_world{};
            // Accepted and pending presentation identities: the design's acceptance
            // clock (publication, terrain revision, joint tick) plus the world.
            GridParticlePresentationIdentity m_orientation_identity{};
            GridParticlePresentationIdentity m_pending_orientation_identity{};
            u64 m_orientation_version{};
            u64 m_pending_orientation_version{};
            u32 m_orientation_accepted_role{};
            u32 m_orientation_count{};
            u32 m_pending_orientation_count{};
            // True when roles[accepted_role] holds the complete accepted history;
            // false after growth until the first new candidate is accepted.
            bool m_orientation_role_valid{};
            bool m_orientation_valid{};
            bool m_orientation_pending{};

            GridParticleGpuView m_view{};
            std::shared_ptr<const std::atomic<u64>> m_packed_owner{}, m_pending_owner{};

            u64 m_packed_epoch{std::numeric_limits<u64>::max()}, m_pending_epoch{};
            // The metadata owner of the accepted packed rows. Admission and any
            // held recull must describe the rows actually drawn, never the latest
            // incoming view: a rejected attempt can leave a current-but-rejected
            // owner installed in `m_view` while the packed rows are still the
            // previous accepted publication's.
            std::shared_ptr<const GridParticleMetadataResource> m_packed_metadata_owner{},
                m_pending_packed_metadata_owner{};
            std::shared_ptr<const GridParticleMotionSnapshot> m_motion_snapshot{}, m_pending_motion_snapshot{};
            // Row count of the accepted packed publication. The hold recull culls
            // exactly these retained rows; it never derives a count from the
            // incoming view, which a hold does not install.
            u32 m_packed_count{}, m_pending_count{};
            double m_packed_origin{};
            GridParticlePresentationIdentity m_packed_identity{};
            u64 m_previous_tick{}, m_pending_previous_tick{};
            float m_interpolation{1.0f}, m_pending_interpolation{1.0f};
            u32 m_capacity{}, m_selected_slot{};
            // The compaction inputs the selected slot's ids/arguments/conic were
            // encoded from. The key is committed with the submission, never when
            // it is encoded, so a definitely-unsubmitted attempt cannot describe
            // the retained slot; `m_cull_slot` names the slot it belongs to, which
            // is what lets an unsubmitted slot rotation be undone.
            ParticleCullKey m_cull{}, m_pending_cull{};
            u32 m_cull_slot{};
            bool m_cull_valid{};
            bool m_pending_cull_valid{};
            bool m_pending_endpoint{};
            bool m_pending_pack{}, m_prepared{}, m_slot_encoded{};
        };

        struct BackgroundSlot {
            rhi::ComPtr<rhi::ITexture> m_texture{};
            rhi::ComPtr<rhi::ITextureView> m_view{};
            FenceCompletionValue m_last_use{kFenceValueNone};
            u32 m_width{};
            u32 m_height{};
        };

        [[nodiscard]] std::error_code validateParticles_(const GridStagedFrame &stage) const;
        void stageParticles_(const GridStagedFrame &stage);
        void markPipelineUse_(GridCachedPipeline &pipeline, u32 slot) noexcept;
        [[nodiscard]] std::error_code admitParticleSeeds_(rhi::IDevice &device);
        // Liveness of the retained committed view and the world it belongs to.
        [[nodiscard]] bool retainedGpuParticleCurrent_() const noexcept;
        [[nodiscard]] bool liveSceneParticlesReady_(const GridStagedFrame &stage) const noexcept;
        // Counts this frame's liveness outcome in the hold window and reports the
        // two transitions the window can prove: saturation, and recovery from it.
        // Neither the ordinary alternating lag nor its end prints a line.
        void noteParticleHold_(bool held);
        // The held preparation: no pack, no solver buffer read, and the retained
        // packed rows and stable IDs stay drawable. A never-packed hold presents no
        // particles. A contiguous hold past `kParticleHoldWarnFrames` warns exactly
        // once per episode, and a saturated window warns once more.
        [[nodiscard]] std::error_code holdGpuParticles_(const PreRenderContext &context);
        // Held-view recull: reruns the existing rank/scan/scatter against the
        // retained packed rows and their retained count with the current camera
        // and viewport, into a completion-safe prepared slot. It advances no cue
        // slew, writes no orientation history and reads no solver buffer. The
        // caller has already proved the retained publication is drawable.
        [[nodiscard]] std::error_code recullGpuParticles_(const PreRenderContext &context, bool released);
        [[nodiscard]] std::error_code preparePackedParticleHold_(const PreRenderContext &context, bool released);
        // The compaction inputs of the current camera and retained rows.
        [[nodiscard]] ParticleCullKey particleCullKey_(u32 count) const noexcept;
        [[nodiscard]] std::error_code createGpuParticlePrograms_(
            IShaderService &service, rhi::IDevice &device, const std::filesystem::path &content_dir);
        [[nodiscard]] std::error_code ensureParticleMask_(rhi::IDevice &device);
        [[nodiscard]] std::error_code ensureGpuParticleStorage_(const PreRenderContext &context, u32 count);
        // Drops the accepted/candidate orientation roles, the retained history and
        // the accepted metadata owner. Replaced allocations are deferred through the
        // reader-fence owner. Called on world/reset lineage and device
        // discontinuity, never per frame.
        void resetParticleOrientation_() noexcept;
        // Clears bookkeeping for a particle attempt that was definitely not
        // submitted: the pending pack token, the pending orientation token and the
        // per-frame draw source. Called before any next-frame prepare early return
        // (including a hold) and on the editor's definite pre-submit rejection, so
        // a rejected candidate can never be drawn or committed later. An ambiguous
        // submission never reaches these paths; it stays quarantined.
        void settleParticleAttempt_() noexcept;
        [[nodiscard]] std::error_code renderGpuGasParticles_(
            const DrawContext &context, const GridParticleMotionFrame *motion);
        [[nodiscard]] static std::error_code bindParticleMotion_(
            rhi::ShaderCursor &cursor, const GridParticleMotionFrame &motion);
        [[nodiscard]] std::error_code createOpticalPrograms_(
            IShaderService &service, rhi::IDevice &device, const std::filesystem::path &content_dir,
            bool motion_only = false);
        [[nodiscard]] std::error_code ensureMotionDrawPrograms_(rhi::IDevice &device);

        // Blend and depth state of one signature-keyed render pipeline. The
        // terrain and background lanes keep the depth-disabled defaults; the
        // restored particle classes declare their own.
        struct GridPipelineState {
            const char *m_label{"grid optical content pipeline"};
            bool m_blend{false};
            bool m_premultiplied{false};
            bool m_depth_test{false};
            bool m_depth_write{false};
            bool m_dynamic_alpha{false};
            bool m_write_motion{false};
        };

        // Every caller supplies the state explicitly: a `= {}` default would
        // need this nested type's default member initializers while GridPass is
        // still incomplete at this declaration. `reactive_program` names the MRT
        // entry point for an MRT signature; it is a program *slot* because the
        // program is created by ensureSpatialPrograms_ inside this call, after
        // the caller's arguments were evaluated.
        [[nodiscard]] Expected<GridCachedPipeline *> opticalPipeline_(
            rhi::IDevice &device, const RenderPipelineSignature &signature, rhi::IShaderProgram *program,
            std::optional<RenderPipelineKey> &key, std::optional<GridCachedPipeline> &cache, GridPipelineState state,
            rhi::ComPtr<rhi::IShaderProgram> *reactive_program = nullptr);
        [[nodiscard]] Expected<GridCachedPipeline *> particlePipeline_(
            rhi::IDevice &device, const RenderPipelineSignature &signature, bool write_motion);
        void fillOpticalFrame_(GridFrame &frame) const noexcept;
        void fillTerrainSamplingFrame_(GridFrame &frame) const noexcept;
        // Ensures the zero resolved-cell/CH fallback used by the material roots
        // and the unlit background. Idempotent.
        [[nodiscard]] std::error_code ensureLightingFallback_(rhi::IDevice &device);
        [[nodiscard]] std::error_code ensureProbeMediumFallback_(rhi::IDevice &device);
        // Keeps static g_best_row/g_cell_fill bindings valid on roots that declare
        // them when no current projection attempt owns the committed grids. The
        // shader's ownership bit is clear in that case, so they are never read.
        [[nodiscard]] std::error_code bindOwnershipFallback_(rhi::ShaderCursor &cursor) const;
        // ------------------------------------------------------------------
        // backdrop receiver and immutable artwork
        // ------------------------------------------------------------------

        static constexpr float kVisualSlabThicknessScale{0.5f};
        [[nodiscard]] float visualSlabThickness_() const noexcept;

        struct alignas(16) BackgroundFrame {
            static constexpr u32 kHasFineCH{1u};
            static constexpr u32 kHasProbeExclusion{2u};

            float4x4 m_inverse_view_projection{identity_v};
            std::array<GridBackgroundLayer, 4u> m_layers{};
            float m_camera_origin[2]{};
            float m_raster_extent[2]{};
            float m_cell_size_m{};
            float m_receiver_z{};
            u32 m_sampling{};
            u32 m_lighting_flags{};
            float m_far_artwork_z{};
            u32 m_terrain_edge{};
            float m_camera_spot_center[2]{};
            float m_camera_spot_inverse_width{};
            u32 m_terrain_visual_count{};
            u32 m_reserved[2]{};

            float m_ambient_irradiance[3]{};
            float m_slab_rear_z{};
            GridRenderTuning m_tuning{};
        };
        static_assert(sizeof(BackgroundFrame) == 320u and alignof(BackgroundFrame) == 16u);
        static_assert(PPR_OFFSETOF(BackgroundFrame, m_inverse_view_projection) == 0u);
        static_assert(PPR_OFFSETOF(BackgroundFrame, m_layers) == 64u);
        static_assert(PPR_OFFSETOF(BackgroundFrame, m_camera_origin) == 192u);
        static_assert(PPR_OFFSETOF(BackgroundFrame, m_raster_extent) == 200u);
        static_assert(PPR_OFFSETOF(BackgroundFrame, m_cell_size_m) == 208u);
        static_assert(PPR_OFFSETOF(BackgroundFrame, m_receiver_z) == 212u);
        static_assert(PPR_OFFSETOF(BackgroundFrame, m_sampling) == 216u);
        static_assert(PPR_OFFSETOF(BackgroundFrame, m_lighting_flags) == 220u);
        static_assert(PPR_OFFSETOF(BackgroundFrame, m_far_artwork_z) == 224u);
        static_assert(PPR_OFFSETOF(BackgroundFrame, m_terrain_edge) == 228u);
        static_assert(PPR_OFFSETOF(BackgroundFrame, m_camera_spot_center) == 232u);
        static_assert(PPR_OFFSETOF(BackgroundFrame, m_camera_spot_inverse_width) == 240u);
        static_assert(PPR_OFFSETOF(BackgroundFrame, m_terrain_visual_count) == 244u);
        static_assert(PPR_OFFSETOF(BackgroundFrame, m_ambient_irradiance) == 256u);
        static_assert(PPR_OFFSETOF(BackgroundFrame, m_slab_rear_z) == 268u);
        static_assert(PPR_OFFSETOF(BackgroundFrame, m_tuning) == 272u);

        void fillBackgroundFrame_(BackgroundFrame &frame) const noexcept;
        [[nodiscard]] std::error_code bindBackgroundLighting_(
            rhi::IDevice &device, rhi::ShaderCursor &cursor, BackgroundFrame &frame);
        void clearOpticalResources_() noexcept;
        [[nodiscard]] std::error_code ensureSpatialPrograms_(rhi::IDevice &device, bool reactive = false);

        [[nodiscard]] std::error_code encodeTerrainIndirect_(
            const DrawContext &context, GridCachedPipeline &pipeline, rhi::IQueryPool *queries = nullptr,
            u32 first_query = 0u, u32 pass = 0u);

        [[nodiscard]] Expected<GridCachedPipeline *> pipelineFor_(
            rhi::IDevice &device, const RenderPipelineSignature &signature);

        // Translucent terrain pipeline: same program/geometry as pipelineFor_ but
        // depth-test with no depth write (the opaque pass already wrote depth).
        [[nodiscard]] Expected<GridCachedPipeline *> translucentPipelineFor_(
            rhi::IDevice &device, const RenderPipelineSignature &signature);

        // Binds the terrain pass selector into a shader cursor.
        [[nodiscard]] std::error_code bindGridPass_(
            rhi::ShaderCursor &cursor, u32 pass, EGridParticleDrawClass particle_class = EGridParticleDrawClass::gas);

        // One authority for the terrain availability word and the committed
        // ownership grids: bit 0 is the categorical publication, bit 1 is set only
        // when this call actually bound every committed grid the root declares (the
        // winner grid for base retirement and particle occlusion; a root that also
        // declares the Q16 fill, such as the particle prepare rank invocation,
        // binds that through the same authority). A stale attempt or no
        // publication binds the zero fallbacks and leaves bit 1 clear; a fixture
        // publication reaches bit 1 only through the tests-only winner-grid seam,
        // and only while the fixture resolved cells are the publication in force.
        [[nodiscard]] std::error_code bindTerrainLighting_(rhi::ShaderCursor &cursor, u32 &availability);

        // Reclaims deferred pipelines/roots at or below `completed`.
        void reclaimCompleted_(FenceCompletionValue completed) noexcept;

        // Rotates onto a completion-selected slot and waits it out when
        // stale. Records m_last_used_slot for notifyFrameSubmitted.
        [[nodiscard]] std::error_code selectSlot_(FenceCompletionValue completed, FenceWaitHook &wait_for_fence);

        [[nodiscard]] std::error_code uploadFrameConstants_(rhi::ShaderCursor &frame_cursor, u32 availability);

        [[nodiscard]] std::error_code ensureTilePayloads_(
            rhi::IDevice &device, u32 tile_count, FenceCompletionValue completed, FenceWaitHook &wait_for_fence);

        [[nodiscard]] std::error_code ensureCellBuffer_(rhi::IDevice &device, bool atlas_required);

        // Loads the generated thermal table and creates its single device copy.
        [[nodiscard]] std::error_code createThermalLut_(rhi::IDevice &device, const std::filesystem::path &content_dir);
        // Generates the device's one immutable 64x128 RG16F isotropic VNDF/Smith
        // BRDF integration table with the real shader entry and waits once at
        // initialization. It is never reallocated or rewritten per frame.
        [[nodiscard]] std::error_code createBrdfLut_(
            IRhiService &rhi_service, IShaderService &shader_service, const std::filesystem::path &content_dir);
        // Ensures the world-owned full-domain packed terrain buffer and its
        // completion-selected upload staging ring for `edge`. `recreate` forces
        // a zero-filled replacement for reset/recovery paths.
        [[nodiscard]] std::error_code ensureTerrainCells_(rhi::IDevice &device, u32 edge, bool recreate = false);
        // Encodes pending chunk copies into the current frame command buffer.
        [[nodiscard]] std::error_code flushTerrainCells_(const PreRenderContext &context);

        [[nodiscard]] std::error_code validateCellDraw_(const GridTilePlan &plan) const noexcept;

        void applyCellPayload_(GridTilePayload &payload, u32 chunk_id) const noexcept;

        [[nodiscard]] std::error_code rebuildResidentTable_();
        [[nodiscard]] Expected<bool> prepareCellCohort_(
            rhi::IDevice &device, std::span<const u32> chunks, FenceCompletionValue completed, u32 chunk_budget);
        void cancelCellCohort_() noexcept;

        // Drops the whole payload ring without touching a device: unmap only
        // runs when one is supplied (the growth/replacement path), while
        // shutdown and device loss release still-mapped buffers as-is.
        void releaseTilePayloads_(rhi::IDevice *device) noexcept;

        // ------------------------------------------------------------------
        // pass-owned GPU resources
        // ------------------------------------------------------------------

        // The one render program: grid_tiles's tile-indexed vertex entry plus
        // the tint fragment entry. A signature change drops the cached
        // pipeline (and its persistent root object) alike.
        rhi::ComPtr<rhi::IShaderProgram> m_shader_program{};
        rhi::ComPtr<rhi::IShaderProgram> m_spatial_shader_program{};

        // Optional native MRT variants share the same fenced roots and caches.
        rhi::ComPtr<rhi::IShaderProgram> m_reactive_shader_program{}, m_reactive_background_program{};
        safe_ptr<IShaderService> m_shader_service{};
        std::filesystem::path m_content_dir{};
        rhi::IDevice *m_device{}; // Actual allocator; device outlives the pass.
        // Generated thermal lookup uploaded once per GridPass device.
        rhi::ComPtr<rhi::IBuffer> m_thermal_lut{};
        // One immutable 64x128 RG16F BRDF integration table per GridPass device,
        // plus its clamp/linear sampler. The one-shot generation program and
        // pipeline are released immediately after the boot dispatch.
        rhi::ComPtr<rhi::ITexture> m_brdf_lut{};
        rhi::ComPtr<rhi::ITextureView> m_brdf_lut_view{};
        rhi::ComPtr<rhi::ISampler> m_brdf_sampler{};
        // Zero-valued fallback for worlds whose lighting owner has not published
        // resolved cells/CH yet, so binding stays valid while the scene is black.
        rhi::ComPtr<rhi::IBuffer> m_lighting_fallback{};
        rhi::ComPtr<rhi::ITexture> m_lighting_fallback_dc{};
        rhi::ComPtr<rhi::IBuffer> m_lighting_fallback_ac{};
        // Single-record descriptor placeholders before exclusion is published.
        rhi::ComPtr<rhi::IBuffer> m_probe_medium_fallback{};
        rhi::ComPtr<rhi::IBuffer> m_probe_exclusion_fallback{};
        // Tests-only external categorical state; empty in production. Resolved
        // cells and the winner grid travel together as one publication, so the
        // ownership bit requires both.
        rhi::ComPtr<rhi::IBuffer> m_test_resolved{};
        rhi::ComPtr<rhi::ITexture> m_test_fine_ch_dc{};
        rhi::ComPtr<rhi::IBuffer> m_test_fine_ch{};
        rhi::ComPtr<rhi::IBuffer> m_test_best_row{};
        struct VisibilityProgram {
            rhi::ComPtr<rhi::IShaderProgram> m_program{};
            rhi::ComPtr<rhi::IComputePipeline> m_pipeline{};
            std::array<rhi::ComPtr<rhi::IShaderObject>, kTileRingSize> m_roots{};
        };
        struct VisibilitySlot {
            rhi::ComPtr<rhi::IBuffer> m_ids{};
            rhi::ComPtr<rhi::IBuffer> m_args{};
        };
        std::array<VisibilitySlot, kTileRingSize> m_visibility_slots{};
        std::array<VisibilityProgram, 2u> m_visibility_programs{};

        struct GpuParticleProgram {
            rhi::ComPtr<rhi::IShaderProgram> m_program{};
            rhi::ComPtr<rhi::IComputePipeline> m_pipeline{};
        };
        std::array<GpuParticleProgram, 4u> m_particle_prepare_programs{};
        std::array<GpuParticleProgram, 2u> m_particle_motion_programs{};
        GpuParticleProgram m_particle_census_program{};
        // Particle programs: the gas lane and the restored solid/liquid lane.
        // The opaque and optical draw classes share one solid/liquid program
        // because the phase and the class are read from the draw constants; only
        // their pipeline depth/blend state differs.
        rhi::ComPtr<rhi::IShaderProgram> m_gpu_particle_gas_program{};
        rhi::ComPtr<rhi::IShaderProgram> m_gpu_particle_gas_spatial_program{};
        rhi::ComPtr<rhi::IShaderProgram> m_gpu_particle_gas_motion_program{};
        rhi::ComPtr<rhi::IShaderProgram> m_reactive_particle_gas_program{};
        rhi::ComPtr<rhi::IShaderProgram> m_translucent_motion_program{};
        std::optional<RenderPipelineKey> m_particle_gas_key{};
        std::optional<GridCachedPipeline> m_particle_gas_pipeline{};

        // ------------------------------------------------------------------
        // screen-space particle surface resources
        // ------------------------------------------------------------------

        // grid_particle_density.slang kParticleMarkerQuadRadius, in raster
        // samples: the marker's 1.0-raster-sample (2-content-pixel) coverage
        // radius plus the half-pixel diagonal that keeps every sample with F > 0
        // represented. The particle cull margin uses it so a marker whose quad
        // reaches into the viewport is never compacted away, and the marker vertex
        // derives the same world extent from the frame's own pixel size.
        static constexpr float kParticleMarkerQuadRadiusPixels{1.70710678f};

        // The admitted surface classes. Derived from the palette and
        // the publication's material inventory, never from a user selector or a
        // GPU readback, and it lives with the world so a world exchange cannot
        // inherit another world's admission.
        struct ParticleSurfaceLane {
            // Bit (1u << static_cast<u32>(class)) for each admitted class.
            u32 m_class_mask{0u};
            bool m_admitted{};
            bool m_transmissive_liquid{};

            [[nodiscard]] bool admitted() const noexcept {
                return m_admitted;
            }

            [[nodiscard]] bool admits(const EGridParticleDrawClass draw_class) const noexcept {
                return (m_class_mask & (1u << static_cast<u32>(draw_class))) != 0u;
            }

            [[nodiscard]] bool operator==(const ParticleSurfaceLane &) const noexcept = default;
        };

        // One L/Q/G/T bundle: the categorical label word plus three weighted
        // attribute sums, 28 bytes per raster texel. The composite reads the
        // vertical filter's output bundle.
        struct ParticleSurfaceBundle {
            rhi::ComPtr<rhi::ITexture> m_label{};
            rhi::ComPtr<rhi::ITextureView> m_label_view{};
            rhi::ComPtr<rhi::ITexture> m_front_depth{};
            rhi::ComPtr<rhi::ITextureView> m_front_depth_view{};
            rhi::ComPtr<rhi::ITexture> m_base{};
            rhi::ComPtr<rhi::ITextureView> m_base_view{};
            rhi::ComPtr<rhi::ITexture> m_normal{};
            rhi::ComPtr<rhi::ITextureView> m_normal_view{};
            rhi::ComPtr<rhi::ITexture> m_thermal{};
            rhi::ComPtr<rhi::ITextureView> m_thermal_view{};

            [[nodiscard]] bool complete() const noexcept {
                return m_label and
                       m_label_view and
                       m_front_depth and
                       m_front_depth_view and
                       m_base and
                       m_base_view and
                       m_normal and
                       m_normal_view and
                       m_thermal and
                       m_thermal_view;
            }
        };

        // A -> B -> A field, plus the 1x selection depth used serially by each
        // marker layer and the label pass. The slot is completion-selected.
        struct ParticleSurfaceSlot {
            ParticleSurfaceBundle m_field{};
            ParticleSurfaceBundle m_horizontal{};
            ParticleSurfaceBundle m_reference_for_test{};

            rhi::ComPtr<rhi::ITexture> m_depth{};
            rhi::ComPtr<rhi::ITextureView> m_depth_view{};
            rhi::ComPtr<rhi::ITexture> m_marker{};
            rhi::ComPtr<rhi::ITextureView> m_marker_view{};
            std::array<rhi::ComPtr<rhi::ITextureView>, 4u> m_marker_layers{};
            // Sample zero uses the cached pipeline's ordinary slot root.
            std::array<rhi::ComPtr<rhi::IShaderObject>, 3u> m_additional_marker_roots{};

            u64 m_image_bytes{};
            FenceCompletionValue m_last_use{kFenceValueNone};
            u32 m_width{}, m_height{};
            bool m_spatial_msaa{};

            [[nodiscard]] ParticleSurfaceBundle &filtered() noexcept {
                return m_reference_for_test.m_label ? m_reference_for_test : m_field;
            }

            [[nodiscard]] const ParticleSurfaceBundle &filtered() const noexcept {
                return m_reference_for_test.m_label ? m_reference_for_test : m_field;
            }

            [[nodiscard]] bool matches(u32 width, u32 height, bool spatial_msaa) const noexcept {
                return m_field.m_label and m_width == width and m_height == height and m_spatial_msaa == spatial_msaa;
            }
        };

        struct ParticleSurfaceAllocationDenial {
            u64 m_static_headroom_bucket{};
            u64 m_reported_generation{};
            u32 m_width{}, m_height{};
            EParticleSurfaceUnavailable m_reason{};
            bool m_spatial_msaa{};
        };

        struct ParticleSurfaceFailurePressure {
            std::optional<rhi::DeviceLocalMemoryBudget> m_memory{};
            u32 m_prepares_before_refresh{};
        };

        // Derives the phase and class admission from the retained palette and
        // metadata. Called once per particle preparation, before any hold early
        // return, so a held frame's direct draws exclude the same phases the
        // surface passes reconstruct.
        void deriveParticleSurfaceLane_(bool released_scene = false) noexcept;
        [[nodiscard]] std::error_code prepareSceneParticleGuard_();
        void retireParticleSurfaceSlot_(u32 index) noexcept;
        [[nodiscard]] Expected<EParticleSurfaceUnavailable> allocateParticleSurfaceTarget_(
            rhi::IDevice &device, ParticleSurfaceSlot &slot, u32 width, u32 height, u64 image_bytes);
        // One density pixel in world-plane metres at the camera's z = 0 plane.
        // The quad padding and the cull-plane guard both use it, so the raster
        // footprint and the visibility margin agree.
        [[nodiscard]] float particleSurfacePixelWorld_(const CameraSnapshot &camera) const noexcept;
        [[nodiscard]] std::error_code createParticleSurfacePrograms_(
            IShaderService &service, rhi::IDevice &device, const std::filesystem::path &content_dir);
        // The selection and accumulation passes rasterise the same prepared rows;
        // this encodes both, in order, then the two separable smoothing dispatches,
        // into the completion-selected slot.
        [[nodiscard]] std::error_code encodeParticleSurfacePasses_(
            const PreRenderContext &context, ParticleSurfaceSlot &slot, u32 slot_index, const rhi::Viewport &viewport,
            const rhi::ScissorRect &scissor);
        // One separable smoothing pass: its own program, compute pipeline and
        // per-slot root objects, because a root's bindings are authored once per
        // frame and the two passes bind different source/target bundles.
        struct ParticleSurfaceFilterProgram {
            rhi::ComPtr<rhi::IShaderProgram> m_program{};
            rhi::ComPtr<rhi::IComputePipeline> m_pipeline{};
            std::array<rhi::ComPtr<rhi::IShaderObject>, kTileRingSize> m_roots{};
        };
        // Encodes one smoothing dispatch over the whole field extent: the group
        // count covers every texel of `target`, and the pipeline's own tile halo is
        // a constant of the program.
        [[nodiscard]] std::error_code encodeParticleSurfaceFilter_(
            const PreRenderContext &context, ParticleSurfaceFilterProgram &program, const u32 slot_index,
            const ParticleSurfaceBundle &source, ParticleSurfaceBundle &target, const u32 width, const u32 height,
            const float samples_per_cell, const u32 halo);
        // Ensures every shared owner the surface set can bind (contour/chunk-slot
        // maps, palette + source palette + texture inventory + boundary noise,
        // lighting fallback). Idempotent; the surface passes never depend on the
        // scene pass having prepared these first.
        [[nodiscard]] std::error_code ensureParticleSurfaceOwners_(rhi::IDevice &device);
        // THE surface input binder, shared by the selection/accumulation roots and
        // by the composite root: the palette, sources, categorical publication, the
        // ownership authority, the texture inventory/sampler and the backdrop.
        // Every field is validity-guarded (a program that folded a resource away is
        // skipped instead of dereferencing a null cursor) and every resource is
        // ensured first, so a missing input is a reported error, never a null
        // binding. The composite root also retains the backdrop it samples; the
        // accumulation root never samples it.
        [[nodiscard]] std::error_code bindParticleSurfaceInputs_(
            rhi::IDevice &device, rhi::ShaderCursor &cursor, u32 &availability);
        [[nodiscard]] std::error_code uploadParticleSurfaceFrame_(rhi::ShaderCursor &frame_cursor, u32 availability);
        [[nodiscard]] std::error_code prepareParticleSurface_(
            const PreRenderContext &context, const CameraSnapshot &camera, const rhi::Viewport &viewport,
            const rhi::ScissorRect &scissor, std::optional<float> fixed_pixel_world);

        // Selection (the label pass and the
        // marker pass) is an integer/no-blend strict-Less depth-writing pass,
        // attributes are additive One/One on every channel with no depth, and the
        // composite is premultiplied One/InvSrcAlpha against the scene plane depth.
        enum class EParticleSurfacePipelineState : u8 {
            selection,
            attributes,
            composite,
            layer,
            scene_preserve,
            scene_dynamic,
            scene_opaque_depth,
        };
        [[nodiscard]] Expected<GridCachedPipeline *> particleSurfacePipeline_(
            rhi::IDevice &device, const RenderPipelineSignature &signature, rhi::IShaderProgram *program,
            std::optional<RenderPipelineKey> &key, std::optional<GridCachedPipeline> &cache,
            EParticleSurfacePipelineState state, bool depth_write, const char *label, bool write_motion = false);
        [[nodiscard]] std::error_code drawParticleSurface_(
            const DrawContext &context, GridCachedPipeline &pipeline, EGridParticleDrawClass draw_class,
            rhi::ITextureView *visibility, const ParticleLayerRaster *scene = nullptr, bool depth_only = false,
            const GridParticleMotionFrame *motion = nullptr);

        rhi::ComPtr<rhi::IShaderProgram> m_particle_surface_select_program{};
        rhi::ComPtr<rhi::IShaderProgram> m_particle_surface_accumulate_program{};
        // The minimum-presence candidate program: the same prepared instances as
        // the splat passes, a kParticleMarkerQuadRadius quad and a winner record
        // instead of a label.
        rhi::ComPtr<rhi::IShaderProgram> m_particle_surface_marker_program{};
        // One composite program for both liquid classes: only the pipeline's
        // depth state and the lane's composite-class constant differ.
        rhi::ComPtr<rhi::IShaderProgram> m_particle_surface_composite_program{};
        std::array<rhi::ComPtr<rhi::IShaderProgram>, 2u> m_particle_surface_layer_programs{};
        std::optional<RenderPipelineKey> m_particle_surface_select_key{};
        std::optional<GridCachedPipeline> m_particle_surface_select_pipeline{};
        std::optional<RenderPipelineKey> m_particle_surface_marker_key{};
        std::optional<GridCachedPipeline> m_particle_surface_marker_pipeline{};
        std::optional<RenderPipelineKey> m_particle_surface_accumulate_key{};
        std::optional<GridCachedPipeline> m_particle_surface_accumulate_pipeline{};
        std::optional<RenderPipelineKey> m_particle_surface_composite_opaque_key{};
        std::optional<GridCachedPipeline> m_particle_surface_composite_opaque_pipeline{};
        std::optional<RenderPipelineKey> m_particle_surface_composite_optical_key{};
        std::optional<GridCachedPipeline> m_particle_surface_composite_optical_pipeline{};
        std::optional<RenderPipelineKey> m_particle_surface_layer_key{};
        std::optional<GridCachedPipeline> m_particle_surface_layer_pipeline{};
        std::array<rhi::ComPtr<rhi::IShaderProgram>, 4u> m_particle_scene_programs{};
        std::array<std::optional<RenderPipelineKey>, 3u> m_particle_scene_keys{};
        std::array<std::optional<GridCachedPipeline>, 3u> m_particle_scene_pipelines{};
        // The separable smoothing pair. The horizontal pass reads the accumulation
        // targets and writes m_horizontal; the vertical pass reads that and
        // overwrites m_field before the composite reads it.
        ParticleSurfaceFilterProgram m_particle_surface_filter_horizontal{};
        ParticleSurfaceFilterProgram m_particle_surface_filter_vertical{};
        // The requested ceil(3*sigma*samples_per_cell), for the cost fixture.
        u32 m_particle_surface_filter_required_halo{};
        std::array<ParticleSurfaceSlot, kTileRingSize> m_particle_surface_slots{};
        // The slot this frame encoded. Recorded by notifyFrameSubmitted; a
        // definitely-unsubmitted frame never fences it.
        u32 m_particle_surface_slot{0u};
        float m_particle_surface_pixel_world{};
        // This frame's smoothing scale, derived once in the preparation from the
        // camera's pixel size and the world's cell size, and mirrored into the
        // filter constant block: raster samples per native cell and the tap halo.
        float m_particle_surface_filter_samples_per_cell{};
        u32 m_particle_surface_filter_halo{};
        bool m_particle_surface_encoded{};
        bool m_particle_surface_readback{};
        bool m_particle_surface_preserve_unfiltered_for_test{};
        EParticleSurfacePreparation m_particle_surface_preparation{EParticleSurfacePreparation::unprepared};
        EParticleSurfaceUnavailable m_particle_surface_unavailable{EParticleSurfaceUnavailable::none};
        // Records are device-scoped and keyed by raster extent and mode.
        Array<ParticleSurfaceAllocationDenial> m_particle_surface_denials{};
        ParticleSurfaceFailurePressure m_particle_surface_pressure{};
        std::optional<u64> m_particle_surface_startup_budget{};
        u64 m_particle_surface_allocation_attempts{};
        u64 m_particle_surface_budget_samples{};
        std::optional<u64> m_particle_surface_test_ceiling{};
        // One-shot tests-only fault consumed only by target texture creation.
        std::optional<u32> m_particle_target_failure_remaining{};
        std::error_code m_particle_target_failure_error{};

        rhi::ComPtr<rhi::IQueryPool> m_particle_timing_queries{};
        bool m_visibility_prepared{false};
        // Last terrain ownership authority outcome: true when it bound the zero
        // fallback and therefore left the frame ownership bit clear. Tests-only
        // observation.
        bool m_terrain_ownership_fallback_used{true};


        rhi::ComPtr<rhi::ITexture> m_particle_mask{};
        rhi::ComPtr<rhi::ITextureView> m_particle_mask_view{};
        rhi::ComPtr<rhi::ISampler> m_particle_mask_sampler{};
        rhi::ComPtr<rhi::ITexture> m_terrain_fallback{};
        rhi::ComPtr<rhi::ITextureView> m_terrain_fallback_view{};
        rhi::ComPtr<rhi::ISampler> m_terrain_sampler{};
        rhi::DescriptorHandle m_terrain_fallback_handle{};
        rhi::DescriptorHandle m_terrain_sampler_handle{};


        std::array<bool, kTileRingSize> m_resident_table_uploaded{};
        u64 m_draw_commands{};
        u64 m_dispatch_commands{};
        u64 m_retirement_steps{};
        u64 m_retired_chunk_blocks{};
        u64 m_texture_inventory_comparisons{};
        u64 m_texture_inventory_reuses{};
        u64 m_texture_uploads{};
        u64 m_texture_uploaded_bytes{};
        u64 m_candidate_advances{};
        u64 m_resident_table_build_count{};
        u64 m_resident_table_upload_count{};
        std::optional<RenderPipelineKey> m_render_pipeline_key;
        std::optional<GridCachedPipeline> m_cached_pipeline;
        std::optional<RenderPipelineKey> m_translucent_pipeline_key;
        std::optional<GridCachedPipeline> m_translucent_pipeline;

        // The payload ring: kTileRingSize upload buffers at GridTilePayload
        // (32 B) stride, each created and mapped ONCE and kept mapped for its
        // whole life. The frame selects its slot by per-slot completion
        // values (m_tile_slot_values), never by blind cursor parity: with 3
        // slots and at most 2 outstanding submissions the selected slot is
        // complete without waiting, and the wait fallback below covers the
        // rest (including artificially delayed completion). Pass-owned,
        // released in shutdown before waitOnHost.
        std::array<rhi::ComPtr<rhi::IBuffer>, kTileRingSize> m_tile_payloads{};
        std::array<void *, kTileRingSize> m_tile_payload_mapped{};
        u32 m_tile_ring_cursor{0u};
        u64 m_tile_payload_capacity = 0u;
        // Completion for the payload ring and resources indexed by its cursor.
        std::array<FenceCompletionValue, kTileRingSize> m_tile_slot_values{};
        u32 m_last_used_slot{0u};

        // Retired pipelines/roots that in-flight submissions may still
        // reference, keyed by last-use fence value. Reclaimed at every
        // render entry from the frame's completion value; drained
        // unconditionally at shutdown/device-loss.
        DeferredReleaseQueue m_deferred_releases{};
        FenceCompletionValue m_last_submitted_value{kFenceValueNone};

        // Gate 1 telemetry (see accessors above).
        u64 m_atlas_write_count{0u};
        u64 m_growth_wait_count{0u};

        // Bounded 64 MiB Upload atlas: 2048 physical slots for 1024 logical
        // chunks. Published and retained-table slots stay pinned; retired slots
        // are reusable only after their last reader fence completes. A 4-byte
        // dummy serves flat-only rendering without allocating the atlas.


        u64 m_atlas_deferred_count{};
        u64 m_atlas_uploaded_bytes{};

        struct GridCachedCells {
            std::unique_ptr<std::array<u32, kCellWordsPerChunk>> m_words{};
            Array<u32> m_cells{};
            u64 m_generation{1u};
            bool m_pending = true;
            bool m_full_pending = true;
            // Any cell in this chunk resolves to an optical-blend terrain
            // material. Maintained with the accepted cells, so the frame's bake
            // rule reads current content rather than a previous demand. The
            // optical cells' local bounds keep the per-frame visibility test
            // tighter than the whole 128-cell chunk.
            bool m_has_optical = false;
            float2 m_optical_min{float2{0.0f, 0.0f}};
            float2 m_optical_max{float2{0.0f, 0.0f}};
        };


        // Pass-owned CPU tile cache + staged submissions. Render-thread
        // confined: no internal mutex; concurrent upload is a caller bug.
        struct GridCachedTile {
            GridTilePayload m_payload{};
            u32 m_material_id = 0u;
        };


        u64 m_upload_count = 0u;
        // Mutable so the const resolve probe can record hits; still
        // render-thread confined, never atomic.
        mutable u64 m_cache_hit_count = 0u;


        // ------------------------------------------------------------------
        // sealed ordered terrain texture inventory
        // ------------------------------------------------------------------

        // Private while uploading; shared only after sealing. The cache owns
        // descriptor storage and pinned GPU images, and these handles/slots
        // are meaningful only with that cache. No slots are added after seal.
        struct TerrainTextureInventory {
            Array<image::ImageAsset> m_images{};
            Array<u32> m_slots{};
            Array<TextureHandle> m_handles{};
            std::unique_ptr<BindlessTextureCache> m_cache{};
            rhi::IDevice *m_device{}; // Identity only; device outlives every world.

            u32 m_cursor{};
            bool m_sealed{};
            bool m_reuse_checked{};
        };

        struct SceneCatalogBacking {
            Array<GridTerrainVisual> m_terrain_visuals{};
            std::shared_ptr<TerrainTextureInventory> m_texture_inventory{};
            rhi::ComPtr<rhi::IBuffer> m_terrain_palette{}, m_source_materials{};
            std::array<GridBackgroundLayer, 4u> m_background_layers{};
            bool m_has_background{};
            bool m_upload_submission_pending{};
        };

        [[nodiscard]] std::error_code applyStagedFrame_(const GridStagedFrame &stage, bool live_attempt);
        [[nodiscard]] std::error_code stageSceneCatalog_(const GridStagedFrame &stage, bool live_attempt);
        void swapSceneCatalog_(SceneCatalogBacking &backing) noexcept;
        void commitSceneCatalog_(FenceCompletionValue submission) noexcept;

        struct ReleasedSceneRecord {
            ReleasedSceneFacts m_facts{};
            const TerrainTextureInventory *m_backdrop{};
            rhi::IBuffer *m_terrain{}, *m_instances{}, *m_palette{}, *m_source_materials{};
            rhi::IBuffer *m_packed{}, *m_orientation{};
            const GridParticleMetadataResource *m_metadata{};
            std::optional<GridParticlePresentationIdentity> m_particles{};
            FenceCompletionValue m_lighting{kFenceValueNone};
            u64 m_slab_revision{};
        };

        [[nodiscard]] bool compatibleSlabStage_(const GridStagedFrame &stage) const noexcept;
        [[nodiscard]] bool appliesLiveTerrain_(const GridStagedFrame &stage) const noexcept;
        [[nodiscard]] bool liveSceneReady_(const GridStagedFrame &stage, const WorldBoundary &boundary) const noexcept;
        [[nodiscard]] bool hasReleasedBacking_(const ReleasedSceneRecord &record) const noexcept;
        [[nodiscard]] bool capturesScene_(
            const GridStagedFrame &stage, const WorldBoundary &boundary, SceneStaging staging) const noexcept;
        [[nodiscard]] bool matchesSceneParticles_(const GridStagedFrame &stage, bool preparing) const noexcept;
        [[nodiscard]] bool releasedSceneReady_() const noexcept;

        // ------------------------------------------------------------------
        // independently published world resources
        // ------------------------------------------------------------------

        // One world owns its palette, atlas mappings and retained draw
        // state. Candidate preparation can exchange this value on the owner
        // lane without moving pass programs, completion rings or the camera.
        // ------------------------------------------------------------------
        // slab upload and draw state
        // ------------------------------------------------------------------

        struct SlabPendingUpload {
            SlabEdits m_edits{};
            Array<SlabInstance> m_initial_instances{};
            u64 m_ticket{}, m_revision{};
            const SlabEdits *m_live_edits{};

            [[nodiscard]] const SlabEdits &edits() const noexcept {
                return m_live_edits ? *m_live_edits : m_edits;
            }
        };

        struct SlabArgsSlot {
            Array<rhi::IndirectDrawArguments> m_args{};
            rhi::ComPtr<rhi::IBuffer> m_buffer{};
            FenceCompletionValue m_last_use{kFenceValueNone};
        };

        struct SlabUploadState {
            std::array<SlabArgsSlot, 2u> m_args_slots{};
            std::optional<SlabPendingUpload> m_pending{};
            Array<SlabGroupCounts> m_groups{};
            Array<rhi::IndirectDrawArguments> m_args_scratch{};
            rhi::ComPtr<rhi::IBuffer> m_instances{}, m_template_vertices{};
            u64 m_ticket{}, m_revision{}, m_seed{}, m_accepted_edits{};
            std::optional<u32> m_draw_slot{};
            float m_cell_size_m{}, m_thickness_m{};
            u32 m_boundary_material_id{};
            bool m_encoded{};
            bool m_draw_prepared{}, m_args_uploaded{}, m_args_read{};
        };

        [[nodiscard]] std::error_code prepareSlabDraw_(const PreRenderContext &context, bool released_scene);
        [[nodiscard]] std::error_code applySlabPublication_(const GridStagedFrame &stage);
        [[nodiscard]] std::error_code renderSlab_(
            const DrawContext &context, bool hable_eligibility, bool bicubic_hrc_probes);
        [[nodiscard]] std::error_code ensureSlabPipeline_(
            rhi::IDevice &device, const RenderPipelineSignature &signature, bool apron);

        void commitSlabUploads_() noexcept;
        void settleSlabDraw_(FenceCompletionValue submitted) noexcept;

        rhi::ComPtr<rhi::IShaderProgram> m_slab_program{};
        rhi::ComPtr<rhi::IShaderProgram> m_slab_motion_program{};
        rhi::ComPtr<rhi::IBuffer> m_slab_contours{};
        rhi::ComPtr<rhi::IRenderPipeline> m_slab_pipeline{};
        std::array<rhi::ComPtr<rhi::IRenderPipeline>, 3u> m_slab_apron_pipelines{};
        std::optional<RenderPipelineSignature> m_slab_signature{};
        SlabWorkCounts m_slab_work{};
        u32 m_slab_indirect_draw_limit{1u};

        // ------------------------------------------------------------------
        // per-world resources
        // ------------------------------------------------------------------

        struct WorldResources {
            std::optional<ReleasedSceneRecord> m_released{};
            // While an attempt binds the candidate, this holds displaced
            // accepted backing. Otherwise it holds a private partial upload.
            std::optional<SceneCatalogBacking> m_live_catalog{};
            std::unique_ptr<GpuParticleStorage> m_gpu_particles{};
            std::unique_ptr<GpuParticleStorage> m_displaced_gpu_particles{};
            std::shared_ptr<std::atomic<u64>> m_initial_particle_epoch{};
            u64 m_particle_seed_version{};
            // Publication state the last applied stage reported (plan §3). It is
            // world-scoped so a world swap cannot inherit another world's hold.
            EParticlePresentation m_particle_presentation{EParticlePresentation::seeds};
            // Consecutive held preparations since the last current publication.
            // While the solver runs this is normally a one-frame lag, so the streak
            // only catches a contiguous stall; `kParticleHoldWindowFrames` judges
            // the lag that never grows a streak. Expiry is a publication, a world
            // event or matter detach (no timeout).
            u64 m_particle_hold_attempts{};
            // Rolling liveness window: frames observed, of those held, and whether
            // the last complete window was saturated. World-scoped like the streak,
            // so a world swap cannot inherit another world's verdict.
            u64 m_particle_hold_window_frames{};
            u64 m_particle_hold_window_held{};
            bool m_particle_hold_saturated{};
            // The one admitted density lane, derived from this world's palette and
            // the published metadata at every particle preparation.
            ParticleSurfaceLane m_particle_surface{};
            bool m_particle_seeds_dirty{};
            bool m_has_background{};
            std::array<GridBackgroundLayer, 4u> m_background_layers{};
            float m_reference_thickness_m{1.0f};
            std::array<ParticleChunk, kGridTileCacheCapacity> m_particles{};
            EGridDiagnosticMode m_diagnostic_mode{EGridDiagnosticMode::textured};
            u64 m_diagnostic_revision{};
            Array<GridDiagnosticColor> m_diagnostic_palette{};
            std::array<Array<u32>, kGridTileCacheCapacity> m_diagnostic_words{};
            u32 m_diagnostic_cursor{};
            bool m_initial_matter_valid{true};
            bool m_initial_matter_invalidation_pending{};
            rhi::ComPtr<rhi::IBuffer> m_diagnostic_atlas{};
            void *m_diagnostic_mapped{};
            rhi::ComPtr<rhi::IBuffer> m_diagnostic_colors{};
            bool m_candidate_uploads_complete{true};
            bool m_upload_submission_pending{false};
            bool m_visuals_set{false};
            bool m_catalog_candidate_active{};
            Array<GridTerrainVisual> m_terrain_visuals{};
            std::shared_ptr<TerrainTextureInventory> m_texture_inventory{};

            u32 m_retirement_diagnostic_cursor{};
            u32 m_retirement_particle_cursor{};
            bool m_retirement_roots_detached{};
            rhi::ComPtr<rhi::IBuffer> m_terrain_palette{};
            // Derived eight-byte source palette, built with the visible palette
            // from the same admitted catalog version.
            rhi::ComPtr<rhi::IBuffer> m_source_materials{};
            // This world's categorical projection owner: resolved cells,
            // reusable winner scratch and numeric status tickets.
            std::unique_ptr<WorldLightingPass> m_lighting{};
            // World-owned full-domain packed terrain input (material16 + half Kelvin).
            // GPU copies from the fenced staging ring below target this buffer;
            // CPU code never writes GPU-readable device memory directly.
            rhi::ComPtr<rhi::IBuffer> m_terrain_cells{};
            rhi::ComPtr<rhi::IBuffer> m_terrain_staging{};
            std::unique_ptr<SlabUploadState> m_slab{};
            void *m_terrain_staging_mapped{};
            std::array<FenceCompletionValue, kTileRingSize> m_terrain_staging_values{};
            Array<u32> m_terrain_encoded_chunks{};
            Array<u64> m_terrain_encoded_generations{};
            u32 m_terrain_staging_slot{};
            bool m_terrain_staging_encoded{};
            u32 m_world_edge{};
            u64 m_job_id{};
            u64 m_world_generation{};
            u64 m_content_fingerprint{};
            FenceCompletionValue m_last_reader{kFenceValueNone};
            bool m_prepared{false};
            bool m_visibility_has_cells{false};
            bool m_contours_enabled{false};
            bool m_resident_contours_enabled{false};
            float m_resident_cell_size_m{1.0f};
            u32 m_boundary_material_id{1u};
            u32 m_resident_boundary_material_id{1u};
            std::array<u32, kGridTileCacheCapacity> m_resident_chunk_slots{};
            float m_cell_size_m{1.0f};
            Array<GridTilePayload> m_resident_table{};
            bool m_resident_table_stale{true};
            rhi::ComPtr<rhi::IBuffer> m_cell_atlas{};
            void *m_cell_atlas_mapped = nullptr;
            rhi::ComPtr<rhi::IBuffer> m_cell_dummy{};
            std::array<std::optional<u32>, kGridTileCacheCapacity> m_cell_slots{};
            std::array<FenceCompletionValue, kCellAtlasSlots> m_cell_slot_values{};
            std::bitset<kCellAtlasSlots> m_cell_slots_current{};
            std::bitset<kCellAtlasSlots> m_resident_cell_slots{};
            std::bitset<kCellAtlasSlots> m_cell_slots_reserved{};
            Array<u32> m_cell_cohort_chunks{};
            Array<u32> m_cell_cohort_slots{};
            u32 m_cell_cohort_cursor{};
            bool m_cell_publication_deferred{false};
            FlatMap<u32, GridCachedCells> m_cell_cache{};
            FlatMap<u32, GridCachedTile> m_tile_cache{};
            Array<GridTileSubmission> m_submitted_tiles{};
        };
        WorldResources m_world{};
        std::unique_ptr<WorldResources> m_candidate_world{};
        std::unique_ptr<WorldResources> m_retiring_world{};

        CameraSnapshot m_camera_view;
        // Borrowed while scene row preparation qualifies and culls the surface lane.
        ParticleLayerRaster *m_scene_particle_raster{};
        GridRenderTuning m_render_tuning{};
        float2 m_material_gradient_scale{1.0f, 1.0f};
        float2 m_camera_spot_center_raster{zero_v};
        float3 m_ambient_irradiance{0.0f, 0.0f, 0.0f};
        float m_camera_spot_inverse_width{};
        // This frame's reconstruction sampling key; zero on the deterministic path.
        u32 m_sampling_key{};
        std::array<BackgroundSlot, kTileRingSize> m_background_slots{};
        u32 m_background_cursor{};
        bool m_background_ready{};
        bool m_surface_retained_table{};
        rhi::Viewport m_background_viewport{};
        rhi::ScissorRect m_background_scissor{};
        CameraSnapshot m_background_camera{};
        // Split background preparation: inputs admit prerequisites and select
        // the backdrop slot; the cache half encodes it after lighting.
        FenceCompletionValue m_background_inputs_completed{kFenceValueNone};
        bool m_background_needs_backdrop{};
        bool m_background_inputs_prepared{};
        rhi::ComPtr<rhi::IShaderProgram> m_background_program{};
        rhi::ComPtr<rhi::IShaderProgram> m_background_copy_program{};
        rhi::ComPtr<rhi::IShaderProgram> m_background_spatial_program{};
        std::optional<RenderPipelineKey> m_background_key{}, m_background_copy_key{};
        std::optional<GridCachedPipeline> m_background_pipeline{}, m_background_copy_pipeline{};
        std::optional<RenderPipelineKey> m_background_spatial_key{};
        std::optional<GridCachedPipeline> m_background_spatial_pipeline{};

        u64 m_particle_uploads{};
        u64 m_particle_uploaded_bytes{};
        // Pack dispatches encoded (one per frame whose source epoch, device epoch
        // or metadata version differs from the last completed pack). A held
        // preparation encodes none and must leave this unchanged.
        u64 m_particle_pack_encodes{};
        // Distinct published materials the palette does not carry; those rows
        // discard at shading time (identity guard D9). Counted once per pack.
        u64 m_particle_description_rejections{};
        bool m_cached_spatial_msaa{};
        bool m_spatial_msaa{};
        bool m_spatial_supported{};
        bool m_ready = false;
    };

    // ------------------------------------------------------------------
    // staged frame
    // ------------------------------------------------------------------

    /// One staged tile upload carried by a staged frame.
    struct GridStagedUpload {
        u32 m_chunk_id = 0u;
        GridTilePayload m_payload{};
        Array<u16> m_cell_materials{};
        // Row-major packed material+temperature words for the full-domain
        // terrain input; empty keeps the previous cells.
        Array<u32> m_cell_words{};
        Array<u16> m_diagnostic_indices{};
    };

    /// Owned per-frame staging payload, built on the CLIENT lane and applied on
    /// the pass's owner lane (encoded pass-affinity: the client never touches
    /// pass CPU state directly anymore). Plain values + owned storage only —
    /// never a live grid or pass view.
    struct GridStagedFrame {
        // An unbound draft live offer is for renderer-only staging. The
        // Editor assigns its local boundary and reservation when building.
        FrameOffer m_offer{WorldOffer{}};

        // Render the retained grid and actors while the client session is frozen.
        bool m_retain_content{false};
        // Static terrain can retain its checked cohort while the ordinary game
        // actor overlay advances; frozen-session callers keep the default false.
        bool m_update_actors_on_retained_terrain{};
        float m_cell_size_m{1.0f};
        // Full-domain edge for the packed terrain input. A stage that carries
        // m_cell_words must set this to the owning world edge; zero means no
        // full-domain input is published (per-chunk visible atlas only).
        u32 m_world_edge{};
        bool m_has_catalog{false};
        u32 m_boundary_material_id{1u};
        u64 m_content_fingerprint{};

        Array<GridTerrainVisual> m_terrain_visuals{};
        Array<image::ImageAsset> m_terrain_images{};
        bool m_has_background{false};
        std::array<GridBackgroundLayer, 4u> m_background_layers{};
        float m_reference_thickness_m{1.0f};
        Array<GridParticleBatch> m_particle_batches{};
        std::optional<GridParticleGpuView> m_gpu_particles{};
        // Publication state this stage carries (plan §3). `held` never carries a
        // view or a CPU batch: the renderer keeps presenting its own last pack.
        EParticlePresentation m_particle_presentation{EParticlePresentation::seeds};
        Array<GridTileSubmission> m_tiles{};
        Array<GridStagedUpload> m_uploads{};
        std::shared_ptr<const SlabPublication> m_slab{};
        // The live producer writes compact deltas directly into its stage.
        // Full installs still share a separately prepared publication.
        SlabPublication m_slab_delta{};
        std::optional<std::size_t> m_live_upload_count{};
        bool m_has_slab_delta{};
        EGridDiagnosticMode m_diagnostic_mode{EGridDiagnosticMode::textured};
        u64 m_diagnostic_revision{};
        Array<GridDiagnosticColor> m_diagnostic_palette{};
        bool m_initial_matter_valid{true};
        // Dropped before staging: translator reset / regeneration / fail-closed
        // recovery. The client sets this; the lane applies the clear so
        // regeneration recovery never edits pass state from main.
        bool m_reset_caches = false;
        // The client's single armed full-refresh flag at capture: if this stage
        // exits on the non-applied path (rejected, minimized, cancelled,
        // absorb-and-drop, worker error), the derived host must re-arm its
        // full-refresh flag so the retry re-stages the world. The true value
        // clears it at settlement.
        bool m_full_refresh{false};
        // Consumption-ack manifest for the driver dirty-set covered by this
        // frame's staging payload: (seed, chunk ids, revisions) captured at the
        // capture point. The lane round-trips it into RenderFrameResult; the
        // derived owner consumes it there so the ack rides the reliable per-slot
        // settlement path (applied, not dropped, not errored) rather than staging.
        u64 m_ack_seed{};
        Array<u32> m_ack_chunk_ids{};
        Array<u64> m_ack_revisions{};

        [[nodiscard]] const SlabPublication *slabPublication() const noexcept {
            return m_has_slab_delta ? &m_slab_delta : m_slab.get();
        }

        [[nodiscard]] std::span<const GridStagedUpload> uploads() const noexcept {
            return std::span<const GridStagedUpload>{m_uploads}.first(m_live_upload_count.value_or(m_uploads.size()));
        }

        void resetForReuse() noexcept;
    };
}
