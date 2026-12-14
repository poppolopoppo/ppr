module;

export module game.application:presentation;

import engine.app;
import engine.core;
import game.colony.agents;
import engine.sim;
import engine.math;
import game.colony.driver;
import game.colony.sim_packet;
import std;

export namespace pP::game {
    // ------------------------------------------------------------------
    // Main-owner presentation of committed world samples
    // ------------------------------------------------------------------

    struct PresentedPose {
        u64 m_key{};
        float m_x{}, m_y{};
    };

    // ------------------------------------------------------------------
    // World-space actor and overlay staging
    // ------------------------------------------------------------------

    class GamePresentation;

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

    // ------------------------------------------------------------------
    // Committed samples and render staging
    // ------------------------------------------------------------------

    class GamePresentation {
        struct Sample {
            std::vector<PresentedPose> m_agents{};
            WorldBoundary m_boundary{};
            TimePoint m_time{};
            u64 m_tick{}, m_terrain{};
        };

        Sample m_previous{}, m_current{};
        TrianglePass::TriangleStagedFrame m_actors{};
        std::optional<WorldBoundary> m_pending{};
        float m_alpha{1.0f};

    public:
        game::GameActors m_actor_stage{};
        // P0 serial-explicit owned sim packet (same-thread build/consume;
        // engine.app must not link sim, so the sim-carrying packet lives
        // here). Single-use per frame; cleared after the overlay phase.
        colony::SimFramePacket m_packet{};
        Array<GridParticleBatch> m_live_seeds{};
        std::optional<WorldBoundary> m_live_seed_boundary{};
        colony::ParticlePresentationCache m_particles{};
        // A present failure or world regeneration invalidates the pass cache, so
        // the next frame's packet must carry every resident chunk's cells.
        bool m_present_full_refresh{false};
        // A pass cache drop requested on main rides the next staged
        // payload's m_reset_caches onto the lane; the returned settlement
        // re-arms this on any non-applied outcome. No side-array ack book:
        // the per-slot RenderFrameResult carries the ack manifest.
        bool m_grid_reset_pending{false};

        void resetSamples() noexcept {
            m_previous = {};
            m_current = {};
            m_actors = {};
            m_pending.reset();
            m_alpha = 1.0f;
        }

        [[nodiscard]] Expected<bool> stageScene(
            colony::ColonyDriver &driver, GridStagedFrame &grid, const u64 frame, const WorldBoundary boundary,
            const TimePoint now, const colony::ETerrainPresentation terrain, const float scale, const bool show_grid,
            const bool show_highlight);

        // Grid data uses the editor's existing staging slot. Actors survive
        // the editor's per-view reset until that same snapshot is consumed.
        [[nodiscard]] TrianglePass::TriangleStagedFrame &beginActors() noexcept {
            m_pending.reset();
            m_actors.m_instances.clear();
            return m_actors;
        }
        void publish(WorldBoundary boundary) noexcept {
            m_pending = boundary;
        }
        void discardPending() noexcept {
            m_pending.reset();
        }
        [[nodiscard]] bool take(
            WorldUpdateTicket writer, GridStagedFrame &grid, TrianglePass::TriangleStagedFrame &actors) noexcept;
        void settle(const RenderFrameResult &result, u64 epoch) noexcept;

        void sample(
            WorldBoundary boundary, u64 tick, u64 terrain, TimePoint now, TimeSpan delay,
            std::span<const colony::AgentSummary> agents);
        void apply(GridParticleGpuView &particles) const noexcept;
        [[nodiscard]] PresentedPose pose(u64 key, float x, float y) const noexcept;
    };
}
