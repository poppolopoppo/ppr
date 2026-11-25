module;

export module engine.app:ui.widgets.display;

import :display;
import :display.settings;
import :renderer.world_lighting_pass;
import :scene.camera;
import :service.window;
import engine.core;
import std;

export namespace pP::ui {
    // ------------------------------------------------------------------
    // read-only display snapshot
    // ------------------------------------------------------------------

    /// One monitor's reported identity for the Display window. Assembled by
    /// the caller from the window service; a zero refresh means the service did not report
    /// one, and the panel prints "unknown" instead of guessing.
    struct DisplayWidgetMonitor final {
        std::string m_name{};
        int m_width{};
        int m_height{};
        int m_refresh_hz{};
        bool m_primary{false};
        std::string m_identity{};
    };

    /// The profile and camera borrow the caller's active frame data for the
    /// synchronous draw. Zero edge or cells-per-metre means unavailable.
    struct DisplayWidgetReproduction final {
        std::string_view m_world{};
        std::optional<u64> m_seed{};
        const CameraSnapshot *m_camera{};
        u32 m_edge_cells{};
        u32 m_cells_per_metre{};
    };

    [[nodiscard]] std::string formatDisplayReproduction(const DisplayWidgetReproduction &reproduction);

    enum class EDisplayScreenshot : u8 {
        unavailable,
        ready,
        pending,
        failed
    };

    /// Everything the Display window renders: the copied controller
    /// view (requested policy, computed targets, throttle reason), the
    /// acknowledged device report, the pending transaction plus the last
    /// failure, and the monitor telemetry. Requested policy and reported
    /// outcomes stay in separate sections; unavailable measurements read as
    /// unavailable, never as zero. The monitor list borrows the caller's
    /// cache for the frame. The
    /// capability and geometry views are owned by the caller (handle-free
    /// snapshots from displayCapabilities/displayWindowGeometry); null
    /// means the query failed, and the switching controls render disabled
    /// with the stored reason while telemetry stays visible.
    struct DisplayWidgetSnapshot final {
        DisplayView m_view{};
        DisplayAppliedState m_applied{};
        EDisplayTransaction m_transaction{EDisplayTransaction::idle};
        std::error_code m_error{};
        bool m_has_pending{false};
        u64 m_pending_id{0u};
        u64 m_revision{0u};
        /// True when committed state carries runtime-layer assignments:
        /// Reset has something to remove even when the draft matches
        /// committed (the post-acknowledgement state), so it gates
        /// independently of the Apply dirty state.
        bool m_has_runtime_overrides{false};
        std::span<const DisplayWidgetMonitor> m_monitors{};
        bool m_fullscreen{false};
        EDisplayScreenshot m_screenshot{};
        std::string_view m_fullscreen_monitor{};
        const DisplayCapabilities *m_capabilities{nullptr};
        std::error_code m_capabilities_error{};
        const WindowDisplayGeometry *m_geometry{nullptr};
        DisplayWidgetReproduction m_reproduction{};
    };

    // ------------------------------------------------------------------
    // editable display controls and actions
    // ------------------------------------------------------------------

    /// Borrowed editable fields; caller retains ownership and validates emitted actions.
    struct DisplayWidgetDraft {
        EFramePacing &m_pacing;
        u32 &m_cap_hz;
        bool &m_paced_vsync;
        bool &m_throttle_unfocused;
        EDisplayWindowMode &m_window_mode;
        std::string &m_monitor;
        u32 &m_width;
        u32 &m_height;
        u32 &m_refresh_hz;
    };

    /// Borrowed live resolution control; the caller owns the value for the
    /// session. The widget edits it immediately and never folds it into the
    /// display draft, its validation, or a transaction.
    struct PixelizationWidgetDraft {
        u32 &m_pixel_scale;
        bool &m_msaa_upsampling;
    };

    /// Borrowed live sky and post fields; caller owns the values for the
    /// session. The widget edits them immediately (like the pixelization field)
    /// and never folds them into the display draft or its transaction. Reset
    /// emits a widget action the caller maps to restoring factory defaults.
    struct LightingPostWidgetDraft {
        i32 &m_sky_hour;
        ELightingDiagnostic &m_diagnostic;
        bool &m_auto_exposure;
        float &m_exposure_ev;
        float &m_adaptation_tau;
        float &m_ev_min;
        float &m_ev_max;
        bool &m_bloom;
        float &m_bloom_intensity;
        float &m_bloom_threshold;
        bool &m_sharpen;
        float &m_sharpen_strength;
    };

    /// Stable ids for the live "Lighting & Post" section that tests resolve
    /// through the body window's navigation rects. The table owns the override id
    /// that seeds its rows' item ids.
    inline constexpr char kLightingPostTableId[]{"##display_lighting_post"};
    inline constexpr char kSharpenToggleId[]{"##post_sharpen"};
    inline constexpr char kSharpenStrengthId[]{"##post_sharpen_strength"};

    /// Reconciles the two live EV-clamp sliders after one was edited. Both
    /// values stay in [-8,8]; editing the lower bound above the upper raises the
    /// upper (and vice versa), so the emitted post tuple is always ordered.
    void reconcileEvLimits(float &ev_min, float &ev_max, bool edited_min) noexcept;

    struct DisplayWidgetAvailability {
        bool m_supported{};
        const char *m_reason{};
    };
    /// Read-only policy/confirmation projection; widget does not tick or commit trials.
    struct DisplayWidgetState {
        DisplayWidgetDraft m_draft;
        PixelizationWidgetDraft m_pixelization;
        LightingPostWidgetDraft m_lighting_post;
        bool m_matches{};
        DisplayWidgetAvailability m_availability{};
        bool m_trial_open{};
        bool m_confirm_armed{};
        bool m_revert_pending{};
        bool m_countdown_active{};
        float m_seconds_left{};
        bool m_revert_failed{};
        std::string_view m_last_error{};
    };
    enum class EDisplayWidgetAction : u8 {
        apply,
        reset_overrides,
        save,
        close,
        keep,
        revert,
        use_monitor_cap,
        reset_lighting_post,
        save_screenshot
    };
    [[nodiscard]] std::optional<EDisplayWidgetAction> drawDisplayWidget(
        const DisplayWidgetSnapshot &snapshot, DisplayWidgetState state, bool &open);
    [[nodiscard]] std::optional<EDisplayWidgetAction> drawDisplayConfirmation(
        bool trial_open, bool confirm_armed, bool revert_pending, bool countdown_active, float seconds_left,
        bool revert_failed, std::string_view last_error);
}
