module;

export module game.application:tools;

import :presentation;
import game.colony.panel;
import game.colony.driver;
import game.colony.agents;
import engine.app;
import engine.core;
import engine.math;
import engine.sim;
import game.colony.metric;
import game.ui;
import game.ui.model;
import std;

export namespace pP::game {
    // ------------------------------------------------------------------
    // Tool picking and feedback projection
    // ------------------------------------------------------------------

    struct ScreenMap {
        CameraSnapshot m_snapshot{};
        PlaneCameraViewport m_viewport{};
        u32 m_cells_per_metre{1u};
        u32 m_world_edge{sim::kWorldEdge};
        bool m_valid{false};

        [[nodiscard]] std::optional<colony::TerrainBrushPoint> pickTerrain(
            float2 cursor, const ui::ChromeBounds &chrome_bounds,
            std::span<const colony::ColonyToolChrome> terrain_chrome) const noexcept;
        [[nodiscard]] std::optional<sim::GlobalCellPos> pickCell(const float2 cursor_client) const noexcept;
        [[nodiscard]] std::optional<float2> worldToClient(const float2 world) const noexcept;
    };

    struct ToolOverlay {
        [[nodiscard]] static std::optional<float> pixelsPerWorld(const ScreenMap &map, const float2 at) noexcept;
        [[nodiscard]] static bool projectRect(
            const ScreenMap &map, const float x0, const float y0, const float x1, const float y1, float2 &min_out,
            float2 &max_out) noexcept;
        static void rectBorder(
            Array<game::ui::FeedbackRect> &marks, const ScreenMap &map, const float cx, const float cy, const float hx,
            const float hy, const float band_world, const game::ui::EFeedbackRole color);
        static void cellBorder(
            Array<game::ui::FeedbackRect> &marks, const ScreenMap &map, const sim::GlobalCellPos cell,
            const game::ui::EFeedbackRole color);
    };

    // ------------------------------------------------------------------
    // Screen-space tool and agent feedback
    // ------------------------------------------------------------------


    /// Inclusive normalized cell rectangle. An empty reason permits commit.
    struct BuildPreview {
        const char *m_reason{""};
        sim::GlobalCellPos m_anchor{}, m_min{}, m_max{};
        bool m_active{}, m_clamped{}, m_clamped_x{}, m_clamped_y{};
    };

    class ToolFeedback {
        Array<ui::FeedbackRect> m_marks{};

    public:
        void provision(std::size_t agents);

        /// Borrowed until the next project or provision. No value means the
        /// provisioned capacity is insufficient for this frame.
        [[nodiscard]] std::optional<std::span<const ui::FeedbackRect>> project(
            const ScreenMap &map, const GamePresentation &presentation,
            const std::span<const colony::AgentSummary> agents, const colony::ColonyUiState &state,
            const colony::ColonyHover &hover, const BuildPreview &preview, const std::optional<u64> selected,
            const std::optional<u64> hovered, const float scale, const bool anchored);
    };
}
