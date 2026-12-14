module;
#include "pP/Macros.h"

export module engine.matter:gpu.types;

import std;
import engine.core;
import engine.math;

export namespace pP::matter {
    // ------------------------------------------------------------------
    // source material identities and fixed solver profile
    // ------------------------------------------------------------------

    enum class ESourceMaterial : u32 {
        liquid = 0,
        elastic = 1,
        sand = 2,
        visco = 3,
        cohesive = 4,
        compacting = 5,
    };

    enum class EStaticShape : u32 {
        box = 0,
        circle = 1,
    };

    inline constexpr u32 kParticleDispatchSize = 64u;
    inline constexpr u32 kGridDispatchSize = 8u;
    inline constexpr u32 kSourceIterations = 2u;
    /// New-world policy follows the reference baseline at dt = 1/480.
    inline constexpr u32 kDefaultIterations = 5u;
    inline constexpr u32 kGameSubsteps = 8u;
    inline constexpr std::array<u32, 3u> kAdmittedIterations{2u, 5u, 10u};

    [[nodiscard]] constexpr bool isSupportedIterations(const u32 iterations) noexcept {
        return std::ranges::find(kAdmittedIterations, iterations) != kAdmittedIterations.end();
    }

    // ------------------------------------------------------------------
    // explicit GPU storage protocol
    // ------------------------------------------------------------------

    /// Source WGSL column components, with no implicit engine/Slang matrix ABI.
    /// A source product A*v is (c0x*x+c1x*y, c0y*x+c1y*y).
    struct SourceMatrix {
        float m_c0x{1.0f};
        float m_c0y{};
        float m_c1x{};
        float m_c1y{1.0f};
    };

    /// All source semantic particle fields, in cell/displacement units. This is
    /// the engine's 96-byte semantic record (CPU rows, snapshots and v9 checkpoints);
    /// it is not the device storage layout, which is split
    /// into ParticleWrite and ParticleReadonly below.
    /// Stable ID, original material and physical inventory live in owned metadata.
    struct GpuParticle {
        float m_position_x{};
        float m_position_y{};
        float m_displacement_x{};
        float m_displacement_y{};
        SourceMatrix m_deformation_gradient{};
        SourceMatrix m_deformation_displacement{0.0f, 0.0f, 0.0f, 0.0f};
        float m_liquid_density{1.0f};
        float m_mass{1.0f};
        float m_material{};
        float m_volume{1.0f};
        float m_lambda{};
        float m_log_jp{1.0f};
        float m_color_r{};
        float m_color_g{};
        float m_color_b{};
        float m_enabled{1.0f};
        float m_compaction{};
        float m_solid_fraction{0.3f};
    };

    // ------------------------------------------------------------------
    // device hot and cold row layout
    // ------------------------------------------------------------------

    /// Mutable 72-byte device row: exactly the fields the solver may advance in
    /// a dispatch. Deliberately reordered against the semantic record so the
    /// liquid scalars stay in the hot write set.
    struct ParticleWrite {
        float m_position_x{};
        float m_position_y{};
        float m_displacement_x{};
        float m_displacement_y{};
        SourceMatrix m_deformation_gradient{};
        SourceMatrix m_deformation_displacement{0.0f, 0.0f, 0.0f, 0.0f};
        float m_liquid_density{1.0f};
        float m_log_jp{1.0f};
        float m_lambda{};
        float m_enabled{1.0f};
        float m_compaction{};
        float m_solid_fraction{0.3f};
    };

    /// Immutable 28-byte device row. The last word is a transient table index,
    /// never a persisted substance identity. UINT_MAX selects the global profile.
    struct ParticleReadonly {
        float m_mass{1.0f};
        float m_volume{1.0f};
        float m_material{};
        float m_color_r{};
        float m_color_g{};
        float m_color_b{};
        u32 m_property_row{std::numeric_limits<u32>::max()};
    };

    /// Named-field device pack. Never a byte copy: hot and cold reorder the record.
    [[nodiscard]] inline ParticleWrite packWrite(const GpuParticle &particle) noexcept {
        ParticleWrite row{};
        row.m_position_x = particle.m_position_x;
        row.m_position_y = particle.m_position_y;
        row.m_displacement_x = particle.m_displacement_x;
        row.m_displacement_y = particle.m_displacement_y;
        row.m_deformation_gradient = particle.m_deformation_gradient;
        row.m_deformation_displacement = particle.m_deformation_displacement;
        row.m_liquid_density = particle.m_liquid_density;
        row.m_log_jp = particle.m_log_jp;
        row.m_lambda = particle.m_lambda;
        row.m_enabled = particle.m_enabled;
        row.m_compaction = particle.m_compaction;
        row.m_solid_fraction = particle.m_solid_fraction;
        return row;
    }

    /// Named-field cold pack without device-only padding words.
    [[nodiscard]] inline ParticleReadonly packReadonly(const GpuParticle &particle) noexcept {
        ParticleReadonly row{};
        row.m_mass = particle.m_mass;
        row.m_volume = particle.m_volume;
        row.m_material = particle.m_material;
        row.m_color_r = particle.m_color_r;
        row.m_color_g = particle.m_color_g;
        row.m_color_b = particle.m_color_b;
        return row;
    }

    /// Reconstruction of the sole semantic record from one device row pair.
    [[nodiscard]] inline GpuParticle unpack(const ParticleWrite &write, const ParticleReadonly &readonly) noexcept {
        GpuParticle particle{};
        particle.m_position_x = write.m_position_x;
        particle.m_position_y = write.m_position_y;
        particle.m_displacement_x = write.m_displacement_x;
        particle.m_displacement_y = write.m_displacement_y;
        particle.m_deformation_gradient = write.m_deformation_gradient;
        particle.m_deformation_displacement = write.m_deformation_displacement;
        particle.m_liquid_density = write.m_liquid_density;
        particle.m_mass = readonly.m_mass;
        particle.m_material = readonly.m_material;
        particle.m_volume = readonly.m_volume;
        particle.m_lambda = write.m_lambda;
        particle.m_log_jp = write.m_log_jp;
        particle.m_color_r = readonly.m_color_r;
        particle.m_color_g = readonly.m_color_g;
        particle.m_color_b = readonly.m_color_b;
        particle.m_enabled = write.m_enabled;
        particle.m_compaction = write.m_compaction;
        particle.m_solid_fraction = write.m_solid_fraction;
        return particle;
    }

    /// Ordered static source collider. Only box/circle collider functionality
    /// is admitted; browser emission, mouse forces and drains are excluded.
    struct GpuStaticShape {
        float m_position_x{};
        float m_position_y{};
        float m_half_size_x{};
        float m_half_size_y{};
        float m_radius{};
        float m_rotation_degrees{};
        EStaticShape m_shape{EStaticShape::box};
        u32 m_reserved{};
    };

    /// Four full constant-buffer rows, mirrored by shader Parameters. Defaults
    /// follow the pin except for unit liquid relaxation: the pinned fork
    /// defaults to 1.5, and unit relaxation departs from that because a larger
    /// value amplifies density error with the admitted K2 gather/integration
    /// schedule. Re-derivation for new-world K5 remains pending; this tuning is
    /// unchanged. The game explicitly configures shared gravity.
    struct GpuParameters {
        u32 m_grid_width{};
        u32 m_grid_height{};
        u32 m_particle_count{};
        u32 m_shape_count{};
        float m_delta_time{1.0f / 480.0f};
        float m_elasticity_ratio{1.0f};
        float m_gravity_strength{2.5f};
        float m_liquid_relaxation{1.0f};
        float m_elastic_relaxation{1.5f};
        float m_liquid_viscosity{0.01f};
        u32 m_fixed_point_multiplier{10'000'000u};
        u32 m_use_grid_volume_for_liquid{1u};
        float m_friction_angle{30.0f};
        float m_plasticity{};
        u32 m_reserved0{};
        u32 m_reserved1{};
    };

    // ------------------------------------------------------------------
    // immutable substance properties
    // ------------------------------------------------------------------

    /// Scalar structured-buffer ABI. Coefficients are dimensionless except for
    /// friction (degrees) and reference density (rho / 1000 kg/m^3). Density is
    /// inventory metadata, not an extra factor in the normalized liquid law.
    struct GpuMaterialProperties {
        u32 m_substance_id{};
        ESourceMaterial m_family{ESourceMaterial::sand};
        float m_elasticity_ratio{1.0f};
        float m_elastic_relaxation{1.5f};
        float m_liquid_relaxation{1.0f};
        float m_liquid_viscosity{0.01f};
        float m_friction_angle{30.0f};
        float m_plasticity{};
        float m_reference_density{1.0f};
        /// Legacy sand calibration, NOT a modulus ratio.
        float m_sand_yield_ratio{1.0f};
        /// Calibration-space strengths/slopes: finite and nonnegative; cap > 0.
        float m_cohesion{0.05f};
        float m_cap{0.2f};
        float m_tension{0.02f};
        float m_cohesion_hardening{0.2f};
        float m_cap_hardening{0.5f};
        /// 0 < phi0 <= 1-epsilon; beta,kappa >= 0; 0 < epsilon < 1.
        float m_solid_fraction0{0.3f};
        float m_compaction_rate{0.5f};
        float m_solid_exponent{2.0f};
        float m_dense_epsilon{0.01f};
    };

    /// Borrowed only during preparation; the solver owns an immutable copy and
    /// device buffer through publication, cancellation and every tick fence.
    /// Indices correspond to the supplied particle suffix on append.
    struct GpuMaterialTableView {
        std::span<const GpuMaterialProperties> m_rows{};
        std::span<const u32> m_particle_rows{};
    };

    /// Stamp a fresh particle only; never use on restored or evolved history.
    void initializeMaterialState(GpuParticle &particle, const GpuMaterialProperties &row) noexcept;

    [[nodiscard]] bool validMaterialProperties(const GpuMaterialProperties &row) noexcept;
    [[nodiscard]] bool validMaterialState(const GpuParticle &particle, const GpuMaterialProperties &row) noexcept;
    [[nodiscard]] std::error_code validateMaterialTable(std::span<const GpuMaterialProperties> rows);

    static_assert(
        std::is_standard_layout_v<GpuMaterialProperties> and std::is_trivially_copyable_v<GpuMaterialProperties>);
    static_assert(sizeof(GpuMaterialProperties) == 76u and alignof(GpuMaterialProperties) == 4u);
    static_assert(PPR_OFFSETOF(GpuMaterialProperties, m_cohesion) == 40u);
    static_assert(PPR_OFFSETOF(GpuMaterialProperties, m_dense_epsilon) == 72u);
    static_assert(PPR_OFFSETOF(GpuMaterialProperties, m_elasticity_ratio) == 8u);
    static_assert(PPR_OFFSETOF(GpuMaterialProperties, m_reference_density) == 32u);
    static_assert(PPR_OFFSETOF(GpuMaterialProperties, m_sand_yield_ratio) == 36u);

    // ------------------------------------------------------------------
    // per-tick radial acceleration
    // ------------------------------------------------------------------

    /// Half the production sampling pitch (sqrt(0.25) cells).
    inline constexpr float kMaxTransport = 0.25f;

    /// Immutable solver-cell brush: positive acceleration pushes outward,
    /// negative pulls inward. Zero acceleration disables it without arithmetic.
    /// Radius and centre use cells; acceleration uses cells per second squared.
    struct GpuRadialForce {
        float m_center_x{};
        float m_center_y{};
        float m_radius{};
        float m_acceleration{};
        float m_gravity_scale{1.0f};
        float m_viscosity_scale{1.0f};
        float m_step_limit{kMaxTransport};
        u32 m_padding{};
    };

    // ------------------------------------------------------------------
    // contour terrain and predicted-body extension protocol
    // ------------------------------------------------------------------

    /// Origin is the lower-left sample centre in solver cells. The caller
    /// supplies the complete contour halo, including world edges. With no
    /// packed tile words, masks are unpacked (one per dual); otherwise masks
    /// and tiles are the already packed, canonical terrain mirror.
    struct TerrainView {
        std::span<const u32> m_masks{};
        u32 m_width{};
        u32 m_height{};
        float m_origin_x{};
        float m_origin_y{};
        std::span<const u32> m_packed_tiles{};
    };

    // ------------------------------------------------------------------
    // lossless device terrain protocol
    // ------------------------------------------------------------------

    struct TerrainWordRange {
        u32 m_first_word{};
        u32 m_count{};
    };

    static_assert(std::is_standard_layout_v<TerrainWordRange> and std::is_trivially_copyable_v<TerrainWordRange>);
    static_assert(sizeof(TerrainWordRange) == 8u and alignof(TerrainWordRange) == 4u);
    static_assert(PPR_OFFSETOF(TerrainWordRange, m_first_word) == 0u);
    static_assert(PPR_OFFSETOF(TerrainWordRange, m_count) == 4u);

    /// Word payload for each range follows the previous range's payload.
    struct TerrainWordPatch {
        std::span<const TerrainWordRange> m_ranges{};
        std::span<const u32> m_words{};
    };

    [[nodiscard]] float terrainContactEpsilon(float origin_x, float origin_y, u32 width, u32 height) noexcept;

    /// Eight validated row-major masks per word and 32 boundary-tile bits per
    /// word. Writes new output arrays only after validating the whole install.
    [[nodiscard]] std::error_code packTerrain(TerrainView terrain, Array<u32> &mask_words, Array<u32> &tile_words);

    // ------------------------------------------------------------------
    // predicted boundaries and environment constants
    // ------------------------------------------------------------------

    /// Predicted END-pose boundary for one substep. Shape angles follow the
    /// source's world-to-local rotation convention (negative Box2D angle).
    /// COM and velocity use solver cells and cells/second; omega uses radians/s.
    struct GpuBodyBoundary {
        GpuStaticShape m_shape{};
        float m_com_x{};
        float m_com_y{};
        float m_velocity_x{};
        float m_velocity_y{};
        float m_angular_velocity{};
        u32 m_reserved0{};
        u32 m_reserved1{};
        u32 m_reserved2{};
    };

    /// Separate constant-buffer rows keep the upstream solver profile unchanged.
    struct GpuEnvironment {
        u32 m_terrain_width{};
        u32 m_terrain_height{};
        u32 m_body_count{};
        u32 m_body_base{};
        float m_terrain_origin_x{};
        float m_terrain_origin_y{};
        u32 m_has_terrain{};
        // Bit 0: validated canonical terrain contains at least one boundary chord.
        u32 m_reserved{};
    };

    // Structured-buffer and constant-buffer contracts are separate. Every field
    // uses scalar four-byte alignment; no C++ bool, Mango vector, or float3 padding.
    static_assert(std::is_standard_layout_v<SourceMatrix> and std::is_trivially_copyable_v<SourceMatrix>);
    static_assert(sizeof(SourceMatrix) == 16u and alignof(SourceMatrix) == 4u);
    static_assert(PPR_OFFSETOF(SourceMatrix, m_c0y) == 4u and PPR_OFFSETOF(SourceMatrix, m_c1x) == 8u);
    static_assert(std::is_standard_layout_v<GpuParticle> and std::is_trivially_copyable_v<GpuParticle>);
    static_assert(sizeof(GpuParticle) == 96u and alignof(GpuParticle) == 4u);
    static_assert(PPR_OFFSETOF(GpuParticle, m_compaction) == 88u);
    static_assert(PPR_OFFSETOF(GpuParticle, m_solid_fraction) == 92u);
    static_assert(PPR_OFFSETOF(GpuParticle, m_deformation_gradient) == 16u);
    static_assert(PPR_OFFSETOF(GpuParticle, m_deformation_displacement) == 32u);
    static_assert(PPR_OFFSETOF(GpuParticle, m_liquid_density) == 48u);
    static_assert(PPR_OFFSETOF(GpuParticle, m_lambda) == 64u);
    static_assert(PPR_OFFSETOF(GpuParticle, m_color_r) == 72u);
    static_assert(PPR_OFFSETOF(GpuParticle, m_enabled) == 84u);
    static_assert(std::is_standard_layout_v<ParticleWrite> and std::is_trivially_copyable_v<ParticleWrite>);
    static_assert(sizeof(ParticleWrite) == 72u and alignof(ParticleWrite) == 4u);
    static_assert(PPR_OFFSETOF(ParticleWrite, m_compaction) == 64u);
    static_assert(PPR_OFFSETOF(ParticleWrite, m_solid_fraction) == 68u);
    static_assert(PPR_OFFSETOF(ParticleWrite, m_position_x) == 0u);
    static_assert(PPR_OFFSETOF(ParticleWrite, m_position_y) == 4u);
    static_assert(PPR_OFFSETOF(ParticleWrite, m_displacement_x) == 8u);
    static_assert(PPR_OFFSETOF(ParticleWrite, m_displacement_y) == 12u);
    static_assert(PPR_OFFSETOF(ParticleWrite, m_deformation_gradient) == 16u);
    static_assert(PPR_OFFSETOF(ParticleWrite, m_deformation_displacement) == 32u);
    static_assert(PPR_OFFSETOF(ParticleWrite, m_liquid_density) == 48u);
    static_assert(PPR_OFFSETOF(ParticleWrite, m_log_jp) == 52u);
    static_assert(PPR_OFFSETOF(ParticleWrite, m_lambda) == 56u);
    static_assert(PPR_OFFSETOF(ParticleWrite, m_enabled) == 60u);
    static_assert(std::is_standard_layout_v<ParticleReadonly> and std::is_trivially_copyable_v<ParticleReadonly>);
    static_assert(sizeof(ParticleReadonly) == 28u and alignof(ParticleReadonly) == 4u);
    static_assert(PPR_OFFSETOF(ParticleReadonly, m_property_row) == 24u);
    static_assert(PPR_OFFSETOF(ParticleReadonly, m_mass) == 0u);
    static_assert(PPR_OFFSETOF(ParticleReadonly, m_volume) == 4u);
    static_assert(PPR_OFFSETOF(ParticleReadonly, m_material) == 8u);
    static_assert(PPR_OFFSETOF(ParticleReadonly, m_color_r) == 12u);
    static_assert(PPR_OFFSETOF(ParticleReadonly, m_color_g) == 16u);
    static_assert(PPR_OFFSETOF(ParticleReadonly, m_color_b) == 20u);
    static_assert(std::is_standard_layout_v<GpuStaticShape> and std::is_trivially_copyable_v<GpuStaticShape>);
    static_assert(sizeof(GpuStaticShape) == 32u and alignof(GpuStaticShape) == 4u);
    static_assert(PPR_OFFSETOF(GpuStaticShape, m_radius) == 16u and PPR_OFFSETOF(GpuStaticShape, m_shape) == 24u);
    static_assert(std::is_standard_layout_v<GpuParameters> and std::is_trivially_copyable_v<GpuParameters>);
    static_assert(sizeof(GpuParameters) == 64u and alignof(GpuParameters) == 4u);
    static_assert(PPR_OFFSETOF(GpuParameters, m_delta_time) == 16u);
    static_assert(PPR_OFFSETOF(GpuParameters, m_elastic_relaxation) == 32u);
    static_assert(PPR_OFFSETOF(GpuParameters, m_fixed_point_multiplier) == 40u);
    static_assert(PPR_OFFSETOF(GpuParameters, m_friction_angle) == 48u);

    static_assert(std::is_standard_layout_v<GpuRadialForce> and std::is_trivially_copyable_v<GpuRadialForce>);
    static_assert(sizeof(GpuRadialForce) == 32u and alignof(GpuRadialForce) == 4u);
    static_assert(PPR_OFFSETOF(GpuRadialForce, m_gravity_scale) == 16u);
    static_assert(PPR_OFFSETOF(GpuRadialForce, m_viscosity_scale) == 20u);
    static_assert(PPR_OFFSETOF(GpuRadialForce, m_step_limit) == 24u);
    static_assert(PPR_OFFSETOF(GpuRadialForce, m_center_x) == 0u);
    static_assert(PPR_OFFSETOF(GpuRadialForce, m_center_y) == 4u);
    static_assert(PPR_OFFSETOF(GpuRadialForce, m_radius) == 8u);
    static_assert(PPR_OFFSETOF(GpuRadialForce, m_acceleration) == 12u);

    static_assert(std::is_standard_layout_v<GpuBodyBoundary> and std::is_trivially_copyable_v<GpuBodyBoundary>);
    static_assert(sizeof(GpuBodyBoundary) == 64u and alignof(GpuBodyBoundary) == 4u);
    static_assert(PPR_OFFSETOF(GpuBodyBoundary, m_com_x) == 32u);
    static_assert(PPR_OFFSETOF(GpuBodyBoundary, m_angular_velocity) == 48u);
    static_assert(PPR_OFFSETOF(GpuEnvironment, m_reserved) == 28u);
    static_assert(std::is_standard_layout_v<GpuEnvironment> and std::is_trivially_copyable_v<GpuEnvironment>);
    static_assert(sizeof(GpuEnvironment) == 32u and alignof(GpuEnvironment) == 4u);
    static_assert(PPR_OFFSETOF(GpuEnvironment, m_terrain_width) == 0u);
    static_assert(PPR_OFFSETOF(GpuEnvironment, m_terrain_height) == 4u);
    static_assert(PPR_OFFSETOF(GpuEnvironment, m_body_count) == 8u);
    static_assert(PPR_OFFSETOF(GpuEnvironment, m_body_base) == 12u);
    static_assert(PPR_OFFSETOF(GpuEnvironment, m_terrain_origin_x) == 16u);
    static_assert(PPR_OFFSETOF(GpuEnvironment, m_terrain_origin_y) == 20u);
    static_assert(PPR_OFFSETOF(GpuEnvironment, m_has_terrain) == 24u);
}
