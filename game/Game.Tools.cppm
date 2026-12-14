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
import :display_session;
import game.colony.tools;
import game.colony.pathfinding;
import game.colony.content;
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

    // ------------------------------------------------------------------
    // Tool gestures, inspection and selection
    // ------------------------------------------------------------------

    struct GameTools final {
        GameTools() = default;
        GameTools(const GameTools &) = delete;
        GameTools &operator=(const GameTools &) = delete;

        static constexpr std::size_t kColonyKeyActions = 15u;
        static constexpr std::size_t kToolActions = 3u;
        static constexpr std::size_t kActionCount = kColonyKeyActions + kToolActions;
        static constexpr std::size_t kToolPressAction = kColonyKeyActions;
        static constexpr std::size_t kToolCursorAction = kColonyKeyActions + 1u;
        static constexpr std::size_t kToolSecondaryAction = kColonyKeyActions + 2u;

        enum class EToolGestureOwner : u8 {
            none = 0,
            world,
        };

        struct ToolGesture {
            std::optional<colony::TerrainStrokeCommand> m_terrain{};
            std::optional<sim::GlobalCellPos> m_footprint_anchor{};
            u64 m_world_generation{};
            float2 m_cursor_client{zero_v};
            EMouseButton m_button{EMouseButton::left};
            EToolGestureOwner m_owner{EToolGestureOwner::none};
            bool m_held{false};
            bool m_terrain_continuous{};
        };

        struct PanelWorldSnapshot {
            u64 m_generation{}, m_tick{};
            double m_sim_ms{};
            colony::PathCounts m_paths{};
            u32 m_edge{}, m_visible{}, m_total_chunks{}, m_dirty_chunks{}, m_errands{}, m_dug{};
            u32 m_cells_per_metre{1u};
        };

        colony::ColonyUiState m_ui_state{};
        std::error_code m_input_error{};
        game::GameNotices m_notices{m_ui_state, m_input_error};
        safe_ptr<PanCameraController> m_pan_controller{};
        std::array<std::unique_ptr<InputAction>, kActionCount> m_actions{};
        std::unique_ptr<InputMapping> m_colony_mapping{};
        std::unique_ptr<InputMapping> m_tool_mapping{};
        std::unique_ptr<InputMapping> m_control_mapping{};
        std::array<std::unique_ptr<InputAction>, 4u> m_control_actions{};
        std::array<colony::ColonyShortcut, kColonyKeyActions> m_shortcut_rows{};
        game::ui::ChromeBounds m_ui_chrome{};
        std::array<colony::ColonyToolChrome, 2u> m_terrain_chrome{};
        ToolGesture m_tool{};
        u64 m_next_terrain_stroke{}, m_refused_terrain_stroke{}, m_observed_terrain_refusals{};
        game::BuildPreview m_build_preview{};
        colony::ColonyPresentation m_ui_presentation{};
        Array<colony::AgentSummary> m_panel_agents{};
        u64 m_panel_agent_world{}, m_panel_agent_revision{};
        std::shared_ptr<const colony::ContentCatalog> m_panel_catalog{};
        std::string m_panel_profile{};
        PanelWorldSnapshot m_panel_world{};
        game::ToolFeedback m_ui_feedback{};
        Array<colony::ToolMaterialChoice> m_ui_tool_materials{}, m_ui_terrain_materials{};
        colony::ColonyHover m_hover{};
        std::optional<u64> m_selected_agent{};
        std::optional<u64> m_hovered_agent{};
        std::vector<colony::AgentNeedsRow> m_agent_needs_rows{};
        std::string m_status_scratch{};
        u64 m_dig_issued{0u};
        bool m_window_focused{true};
        bool m_show_highlight{true};
        bool m_show_grid{false};

        void setStatus(const char *const text) noexcept;
        void postNotice(const char *const text, const std::errc error) noexcept;
        [[nodiscard]] std::optional<colony::AgentSummary> findAgent(
            const std::span<const colony::AgentSummary> rows, const u64 key) const noexcept;
        [[nodiscard]] std::optional<u64> pickAgent(
            const std::span<const colony::AgentSummary> rows, const GamePresentation &presentation,
            const float2 world_xy) const noexcept;
        void setAgentStatus(const char *const verb, const colony::AgentSummary &row) noexcept;
        void selectAgent(const colony::AgentSummary &row) noexcept;
        void clearAgentSelection() noexcept;
        void stopFollow() noexcept;
        void focusSelectedAgent(const std::span<const colony::AgentSummary> rows) noexcept;
        void selectNextAgent(const std::span<const colony::AgentSummary> rows) noexcept;
        void refreshSelection(
            const std::span<const colony::AgentSummary> rows, const GamePresentation &presentation) noexcept;

        void clearControlInput() noexcept {
            m_control_held.fill(false);
        }
        void refreshControlInput(const colony::ColonyDriver *driver, bool blocked) noexcept;
        void controlKey(std::size_t index, bool held) noexcept;
        [[nodiscard]] std::error_code applyControlInput(colony::ColonyDriver &driver, bool modal) noexcept;

    private:
        std::array<bool, 4u> m_control_held{};
        bool m_control_enabled{};
    };
}
