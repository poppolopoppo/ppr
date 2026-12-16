export module game.colony.tools;

import engine.core;
import std;

export namespace pP::colony {
    // ------------------------------------------------------------------
    // physical brush settings and commands
    // ------------------------------------------------------------------

    struct ParticleTuning {
        float m_gravity_scale{1.0f};
        float m_viscosity_scale{1.0f};
        float m_step_limit{0.25f};
    };

    struct ToolSettings {
        std::string m_spawn_material{"water"};
        double m_radius_m{2.0};
        double m_acceleration_m_s2{100.0};
        u32 m_spawn_count{64u};
    };

    enum class EParticleToolKind : u8 {
        spawn,
        destroy,
    };

    struct ParticleToolCommand {
        double m_x_m{};
        double m_y_m{};
        double m_radius_m{};
        u32 m_count{};
        u16 m_material{};
        EParticleToolKind m_kind{EParticleToolKind::spawn};

        [[nodiscard]] constexpr bool operator==(const ParticleToolCommand &) const noexcept = default;
    };

    /// Signed radial acceleration: positive pushes away, negative pulls inward.
    /// A zero acceleration disables the brush without retaining a gesture.
    struct RadialForce {
        double m_x_m{};
        double m_y_m{};
        double m_radius_m{};
        double m_acceleration_m_s2{};
    };

    [[nodiscard]] std::error_code validateToolSettings(const ToolSettings &settings);

    // ------------------------------------------------------------------
    // Terrain brush input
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

        [[nodiscard]] constexpr bool operator==(const TerrainBrushPoint &) const noexcept = default;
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

    enum class ETerrainInput : u8 {
        begin,
        move,
        release,
        cancel
    };

    /// Ordered captured input. A refused bend terminates its stroke.
    struct TerrainInput {
        TerrainStrokeCommand m_command{};
        ETerrainInput m_kind{};
    };

    class TerrainGesture final {
    public:
        [[nodiscard]] TerrainInput begin(TerrainStrokeCommand command, bool continuous) noexcept;
        [[nodiscard]] std::optional<TerrainInput> track(std::optional<TerrainBrushPoint> point) noexcept;
        [[nodiscard]] std::optional<TerrainStrokeCommand> finish() noexcept;

        [[nodiscard]] bool continuous() const noexcept {
            return m_continuous;
        }

        [[nodiscard]] std::optional<u64> stroke() const noexcept {
            return m_command ? std::optional{m_command->m_stroke} : std::nullopt;
        }

    private:
        std::optional<TerrainStrokeCommand> m_command{};
        u64 m_next{};
        bool m_continuous{};
    };
}
