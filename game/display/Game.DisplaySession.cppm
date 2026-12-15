module;

export module game.application:display_session;

import engine.app;
import engine.core;
import game.colony.panel;
import game.display;
import std;

export namespace pP::game {

    // ------------------------------------------------------------------
    // Display transactions, monitor observations and persistence
    // ------------------------------------------------------------------

    class GameNotices {
        colony::ColonyUiState &m_ui_state;
        std::error_code &m_input_error;

    public:
        GameNotices(colony::ColonyUiState &state, std::error_code &error) noexcept
            : m_ui_state(state), m_input_error(error) {
        }
        [[nodiscard]] std::error_code error() const noexcept {
            return m_input_error;
        }
        [[nodiscard]] static std::error_code currentException() noexcept;
        void retainError(const std::error_code error) noexcept;
        void notice(const std::string_view text, const std::error_code error) noexcept;
    };

    class DisplaySession {
        Application &m_app;
        colony::ColonyUiState &m_ui_state;
        GameNotices &m_notices;

        // Phase 5 display session, all game-owned. The startup baseline is
        // the "Back to startup" reset target (captured once from the
        // resolved invocation with values and provenance; runtime edits
        // never touch it). The monitor cache refreshes about once a second
        // while the Display window stands; the acknowledgement watch and
        // trial countdown live in m_ui_state.m_display and are polled once
        // a frame.
        config::Resolved<DisplaySettings> m_display_baseline{};
        Array<colony::ColonyMonitorView> m_display_monitors{};
        std::string m_display_fullscreen_monitor{};
        bool m_display_fullscreen{false};
        float m_display_monitor_age{3600.0f};
        // Owned handle-free capability and geometry views for the Display
        // window's switching controls and observed-geometry telemetry.
        // Refreshed with the monitor cache above; a failed query keeps the
        // flags clear so the panel reads "unavailable", never stale data.
        DisplayCapabilities m_display_capabilities{};
        bool m_display_has_capabilities{false};
        std::error_code m_display_capabilities_error{};
        WindowDisplayGeometry m_display_geometry{};
        bool m_display_has_geometry{false};
        // Isolated picture-settings location selected at the executable
        // boundary. The exercise writes its own overlay here; ordinary runs
        // keep the executable-adjacent file. Empty falls back to resolution.
        std::filesystem::path m_display_overlay_path{};

        [[nodiscard]] std::string displayRejectionText_(const config::Diagnostics &diagnostics);

    public:
        DisplaySession(Application &app, colony::ColonyUiState &state, GameNotices &notices) noexcept
            : m_app(app), m_ui_state(state), m_notices(notices) {
        }

        void setBaseline(const config::Resolved<DisplaySettings> &value) {
            m_display_baseline = value;
        }
        void setOverlayPath(std::filesystem::path path) {
            m_display_overlay_path = std::move(path);
        }
        [[nodiscard]] const auto &baseline() const noexcept {
            return m_display_baseline;
        }
        [[nodiscard]] const auto &overlayPath() const noexcept {
            return m_display_overlay_path;
        }
        void apply() noexcept;
        void reset() noexcept;
        void revert() noexcept;
        void useMonitorCap() noexcept;
        void save() noexcept;
        [[nodiscard]] std::error_code refreshMonitors() noexcept;
        [[nodiscard]] std::error_code poll(const float dt_seconds) noexcept;
        void cancel() noexcept;
        [[nodiscard]] colony::ColonyDisplaySnapshot snapshot() const;
    };
}
