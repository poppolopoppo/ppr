module;

export module game.application:presentation;

import engine.app;
import engine.core;
import game.colony.agents;
import engine.sim;
import engine.math;
import game.colony.driver;
import std;

export namespace pP::game {
    // ------------------------------------------------------------------
    // Main-owner presentation of committed world samples
    // ------------------------------------------------------------------

    struct PresentedPose {
        u64 m_key{};
        float m_x{}, m_y{};
    };

    class GamePresentation {
        struct Sample {
            std::vector<PresentedPose> m_agents{};
            WorldBoundary m_boundary{};
            TimePoint m_time{};
            u64 m_tick{}, m_terrain{};
        };

        struct Capture {
            WorldBoundary m_boundary{};
            TimePoint m_deadline{};
            std::optional<u64> m_frame{};
        };

        Sample m_previous{}, m_current{};
        std::optional<Capture> m_capture{};
        std::optional<TimePoint> m_last_frame{};
        TimePoint m_next_capture{};
        TimePoint m_budget_review{}, m_next_redraw{};
        WorldScope m_scope{};
        u32 m_target_hz{}, m_redraw_hz{};
        float m_alpha{1.0f};

    public:
        void reserve(WorldBoundary boundary, TimePoint now, TimeSpan target) noexcept;
        void submitted(WorldBoundary boundary, u64 frame) noexcept;
        void settle(const RenderFrameResult &result, u64 epoch) noexcept;
        [[nodiscard]] bool allowRedraw(TimePoint now, u32 target_hz, double achieved_hz) noexcept;
        [[nodiscard]] bool holding(std::optional<WorldBoundary> boundary, TimePoint now) noexcept;

        [[nodiscard]] bool reserved() const noexcept {
            return m_capture.has_value();
        }

        [[nodiscard]] bool submitted() const noexcept {
            return m_capture and m_capture->m_frame;
        }

        [[nodiscard]] std::optional<TimePoint> deadline() const noexcept;
        void noteFrame(TimePoint now) noexcept {
            m_last_frame = now;
        }

        void sample(
            WorldBoundary boundary, u64 tick, u64 terrain, TimePoint now, TimeSpan delay,
            std::span<const colony::AgentSummary> agents);
        void apply(GridParticleGpuView &particles) const noexcept;
        [[nodiscard]] PresentedPose pose(u64 key, float x, float y) const noexcept;
    };

    // ------------------------------------------------------------------
    // World-space actor and overlay staging
    // ------------------------------------------------------------------

    class GameActors {
        TriangleBagHandle m_quad_bag{};
        MaterialHandle m_agent_material{};
        MaterialHandle m_path_material{};
        bool m_debug_draw_ready{false};
        [[nodiscard]] float4x4 debugModel_(
            const float x, const float y, const float angle, const float sx, const float sy) noexcept;
        [[nodiscard]] std::error_code submitChunkBorder_(
            TrianglePass::TriangleStagedFrame &stage, const sim::ChunkPos chunk, const float cell_metres,
            const u32 expand, const MaterialHandle material);
        [[nodiscard]] std::error_code submitBand_(
            TrianglePass::TriangleStagedFrame &stage, const float cx, const float cy, const float sx, const float sy,
            const MaterialHandle material);

    public:
        [[nodiscard]] std::error_code upload(TrianglePass &pass);
        [[nodiscard]] std::error_code stageActors(
            TrianglePass::TriangleStagedFrame &stage, colony::ColonyDriver &driver,
            const GamePresentation &presentation, const std::span<const sim::ChunkPos> present_chunks,
            const float grid_scale, const bool show_grid, const bool show_highlight);
    };
}
