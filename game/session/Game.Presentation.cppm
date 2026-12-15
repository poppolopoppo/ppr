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

    class GamePresentation;
}

namespace pP::game {
    // ------------------------------------------------------------------
    // World-space actor and overlay staging
    // ------------------------------------------------------------------

    void sampleReleasedScene(
        GamePresentation &presentation, const colony::ColonyDriver &driver, WorldBoundary boundary, TimePoint now,
        bool exact);

    class GameActors {
        TriangleBagHandle m_quad_bag{};
        MaterialHandle m_agent_material{};
        MaterialHandle m_path_material{};
        bool m_debug_draw_ready{false};
        [[nodiscard]] float4x4 debugModel_(
            const float x, const float y, const float angle, const float sx, const float sy) noexcept;
        [[nodiscard]] bool submitChunkBorder_(
            TrianglePass::TriangleStagedFrame &stage, const sim::ChunkPos chunk, const float cell_metres,
            const u32 expand, const MaterialHandle material);
        [[nodiscard]] bool submitBand_(
            TrianglePass::TriangleStagedFrame &stage, const float cx, const float cy, const float sx, const float sy,
            const MaterialHandle material);

    public:
        [[nodiscard]] static std::size_t capacity(const colony::ColonyDriver &driver) noexcept;
        [[nodiscard]] std::error_code upload(TrianglePass &pass);
        [[nodiscard]] bool tryStage(
            TrianglePass::TriangleStagedFrame &stage, colony::ColonyDriver &driver,
            const GamePresentation &presentation, const std::span<const sim::ChunkPos> present_chunks,
            const float grid_scale, const bool show_grid, const bool show_highlight);
    };
}

export namespace pP::game {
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
        u64 m_offer_frame{};
        float m_alpha{1.0f};
        bool m_captured{};

        // Scratch belongs to the publisher. Only owned stages reach the lane.
        colony::SimFramePacket m_packet{};
        Array<GridParticleBatch> m_live_seeds{};
        std::optional<WorldBoundary> m_live_seed_boundary{};
        colony::ParticlePresentationCache m_particles{};

        struct DeferredAcks {
            u64 m_generation{}, m_slab{};
            std::array<u64, sim::kChunkCount> m_revisions{};

            void retain(const RenderFrameResult &result) noexcept;
            void apply(colony::ColonyDriver &driver) const;
        };

        std::optional<DeferredAcks> m_deferred{};
        GameActors m_actor_stage{};
        bool m_present_full_refresh{false};
        bool m_grid_reset_pending{false};

    public:
        void worldPublished() noexcept {
            resetSamples();
            m_present_full_refresh = true;
            m_grid_reset_pending = false;
        }
        [[nodiscard]] bool requiresRefresh() const noexcept {
            return m_present_full_refresh;
        }
        [[nodiscard]] bool resetPending() const noexcept {
            return m_grid_reset_pending;
        }

        void deferGridAcks(u64 generation);
        [[nodiscard]] bool deferringGridAcks() const noexcept {
            return m_deferred.has_value();
        }
        void resumeGridAcks(colony::ColonyDriver &driver);
        /// True only when a matching grid was applied to the live owner.
        [[nodiscard]] bool settleGrid(const RenderFrameResult &result, colony::ColonyDriver *driver) noexcept;

        [[nodiscard]] std::error_code uploadActors(TrianglePass &pass) {
            return m_actor_stage.upload(pass);
        }

        /// Provision the live grid and return the required editor triangle capacity.
        [[nodiscard]] Expected<std::size_t> provision(
            const colony::ColonyDriver &driver, WorldBoundary boundary, colony::ETerrainPresentation terrain,
            GridStagedFrame &grid);
        [[nodiscard]] Expected<std::span<const sim::ChunkPos>> capture(
            const colony::ColonyDriver &driver, u64 frame, colony::ETerrainPresentation terrain, GridStagedFrame &grid,
            bool sampled);
        [[nodiscard]] std::error_code captureResumed(
            const colony::ColonyDriver &driver, u64 frame, colony::ETerrainPresentation terrain, GridStagedFrame &grid);
        void releaseStaging() noexcept;

        void resetSamples() noexcept {
            m_previous = {};
            m_current = {};
            m_actors = {};
            m_pending.reset();
            m_alpha = 1.0f;
        }

        /// Use the same packet's edit outlines and sampled poses for both publication paths.
        /// On insufficient capacity discard the partial stage and defer the frame.
        [[nodiscard]] bool tryStageActors(
            TrianglePass::TriangleStagedFrame &stage, colony::ColonyDriver &driver, float scale, bool show_grid,
            bool show_highlight);
        [[nodiscard]] Expected<bool> stageScene(
            colony::ColonyDriver &driver, GridStagedFrame &grid, const u64 frame, const WorldBoundary boundary,
            const TimePoint now, const colony::ETerrainPresentation terrain, const float scale, const bool show_grid,
            const bool show_highlight);

        // Grid data uses the editor's existing staging slot. Actors survive
        // the editor's per-view reset until that same snapshot is consumed.
        void publish(WorldBoundary boundary, u64 frame) noexcept {
            m_pending = boundary;
            m_offer_frame = frame;
            m_captured = false;
        }
        [[nodiscard]] bool offerTurn(u64 frame, bool queued) const noexcept;
        [[nodiscard]] bool stageOverlap(
            u64 frame, WorldBoundary boundary, GridStagedFrame &grid, bool exact, const Camera &camera) noexcept;
        [[nodiscard]] bool take(
            WorldUpdateTicket writer, GridStagedFrame &grid, TrianglePass::TriangleStagedFrame &actors,
            const std::optional<ReleasedRedrawPermit> &redraw) noexcept;
        void settle(const RenderFrameResult &result, u64 epoch) noexcept;

        void sample(
            WorldBoundary boundary, u64 tick, u64 terrain, TimePoint now, TimeSpan delay,
            std::span<const colony::AgentSummary> agents);
        void apply(GridParticleGpuView &particles) const noexcept;
        [[nodiscard]] PresentedPose pose(u64 key, float x, float y) const noexcept;
    };
}
