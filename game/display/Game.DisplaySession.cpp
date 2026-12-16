module;
#include "pP/Macros.h"

module game.application;
import :display_session;
import game.config;
import std;

namespace pP::game {
    PPR_DEFINE_LOG_CATEGORY(DisplaySessionLog, info, none)

    // ------------------------------------------------------------------
    // Display transactions, monitor observations and persistence
    // ------------------------------------------------------------------

    std::error_code GameNotices::currentException() noexcept {
        try {
            throw;
        } catch (const std::bad_alloc &) {
            hal::fatalExit("allocation-failure");
        } catch (const std::system_error &error) {
            return error.code() ? error.code() : std::make_error_code(std::errc::state_not_recoverable);
        } catch (...) {
            return std::make_error_code(std::errc::state_not_recoverable);
        }
    }

    void GameNotices::retainError(const std::error_code error) noexcept {
        try {
            PPR_RETAIN_ERROR_ON_FAIL(DisplaySessionLog, m_input_error, error);
        } catch (...) {
            // Best-effort diagnostic formatting must not replace the originating
            // failure or terminate this caller-thread reporting boundary.
            if (error and not m_input_error) {
                m_input_error = error;
            }
            PPR_LOG(
                DisplaySessionLog, error, "game input failed; diagnostic details unavailable",
                {{"category", error.category().name()}, {"code", error.value()}});
        }
    }

    /// Status notice from owned text (dynamic display messages). Same
    /// bounded lifetime as postNotice_; failures carry their code for
    /// the muted suffix, successes state their result.
    void GameNotices::notice(const std::string_view text, const std::error_code error) noexcept {
        // A rejected user action leaves the game usable. Operational failures
        // that prevent further updates are retained explicitly by the caller.
        auto &notice = m_ui_state.m_notice;
        notice.m_pending_world = 0u;
        notice.m_pending_interaction = 0u;
        notice.m_error = error;
        if (error) {
            try {
                PPR_LOG(
                    DisplaySessionLog, error, "game action rejected",
                    {{"reason", text}, {"category", error.category().name()}, {"code", error.value()},
                        {"message", error.message()}});
            } catch (...) {
                // Diagnostic text is best effort; the rejected action's code
                // and borrowed context remain reportable without allocation.
                PPR_LOG(
                    DisplaySessionLog, error, "game action rejected; diagnostic details unavailable",
                    {{"reason", text}, {"category", error.category().name()}, {"code", error.value()}});
            }
        }
        try {
            notice.m_text = text;
            notice.m_seconds_left = colony::kNoticeSeconds;
        } catch (...) {
            retainError(currentException());
            notice = {};
        }
    }

    /// First resolution diagnostic as one bounded notice line. May
    /// allocate; every caller runs inside a try block.

    // ------------------------------------------------------------------
    // Display draft, acknowledgement and rollback
    // ------------------------------------------------------------------

    std::string DisplaySession::displayRejectionText_(const config::Diagnostics &diagnostics) {
        std::string text{"Picture change rejected."};
        if (not diagnostics.entries().empty()) {
            const auto &first = diagnostics.entries().front();
            text = first.m_property + ": " + first.m_message;
            if (text.size() > 180u) {
                text.resize(180u);
            }
        }
        return text;
    }

    /// Apply: validate the draft as one runtime layer, then submit
    /// through requestDisplaySettings. Commit happens on acknowledgement
    /// only; the poll below watches for it. A queued candidate is never
    /// labeled applied. While a trial confirmation is unresolved the
    /// intent is rejected (Keep or Revert first), never silently
    /// dropped and never stacked onto the trial baseline.
    void DisplaySession::apply() noexcept {
        try {
            colony::ColonyDisplaySession &session = m_ui_state.m_display;
            if (game::displayTrialUnresolved(session.m_confirm)) {
                m_notices.notice(
                    "Confirm the trial picture settings (Keep or Revert) before applying more changes.",
                    std::make_error_code(std::errc::device_or_resource_busy));
                return;
            }
            if (m_app.displayController().pending()) {
                m_notices.notice(
                    "A picture change is already in flight.", std::make_error_code(std::errc::device_or_resource_busy));
                return;
            }

            const game::DisplayDraft draft = session.m_draft;
            config::Diagnostics diagnostics{};
            // Early rejection against the cached snapshot (stale cache
            // reads as no support, never as a pass); the transaction
            // itself re-enumerates and gates again on submit.
            const DisplayCapabilities no_capabilities{};
            const DisplayCapabilities &capabilities = m_display_has_capabilities ? m_display_capabilities
                                                                                 : no_capabilities;
            auto candidate = game::validateDisplayDraft(
                m_app.displayController().resolved(), draft, capabilities, diagnostics);
            if (not candidate) {
                // Validation rejected the draft before any native mutation.
                // Keep the committed picture and let the user correct it.
                const std::string reason = displayRejectionText_(diagnostics);
                session.m_last_error = reason;
                m_notices.notice(reason, candidate.error());
                return;
            }

            const bool vsync_affecting = presentationVsync(candidate->m_value) !=
                                         presentationVsync(m_app.displayController().committed());
            const bool window_change = displayWindowChange(candidate->m_value, m_app.displayController().committed());
            auto geometry = game::captureDisplayTrialGeometry(
                window_change, [this] { return m_app.displayWindowGeometry(); });
            if (not geometry) {
                m_notices.retainError(geometry.error());
                session.m_last_error = "Picture change failed: cannot capture the current window for Revert.";
                m_notices.notice(session.m_last_error, geometry.error());
                return;
            }
            session.m_watch_prior = m_app.displayController().committed();
            session.m_watch_geometry = std::move(*geometry);

            if (const std::error_code error = m_app.requestDisplaySettings(std::move(*candidate), diagnostics)) {
                m_notices.retainError(error);
                const std::string reason = diagnostics.entries().empty() ? error.message()
                                                                         : displayRejectionText_(diagnostics);
                session.m_last_error = "Picture change failed: " + reason + ".";
                m_notices.notice(session.m_last_error, error);
                return;
            }

            session.m_watch_ack = true;
            session.m_watch_revert = false;
            session.m_watch_revision = m_app.displayController().resolved().m_revision;
            session.m_watch_vsync_affecting = vsync_affecting;
            session.m_watch_window_change = displayWindowChange(
                m_app.displayController().pending()->m_resolved.m_value, session.m_watch_prior);
            session.m_revert_failed = false;
        } catch (...) {
            m_notices.notice("Picture change failed.", GameNotices::currentException());
        }
    }

    /// Reset to startup: submit the lower-precedence baseline (values
    /// and provenance from the resolved invocation) as the candidate,
    /// so acknowledgement removes the runtime assignments instead of
    /// stacking another runtime layer. Gated like Apply while a trial
    /// or transaction is open, but independently of the draft: after an
    /// acknowledgement the draft matches while overrides remain.
    void DisplaySession::reset() noexcept {
        try {
            colony::ColonyDisplaySession &session = m_ui_state.m_display;
            if (game::displayTrialUnresolved(session.m_confirm)) {
                m_notices.notice(
                    "Confirm the trial picture settings (Keep or Revert) before applying more changes.",
                    std::make_error_code(std::errc::device_or_resource_busy));
                return;
            }
            if (m_app.displayController().pending()) {
                m_notices.notice(
                    "A picture change is already in flight.", std::make_error_code(std::errc::device_or_resource_busy));
                return;
            }
            if (not game::displayHasRuntimeOverrides(m_app.displayController().resolved())) {
                m_notices.notice("Picture settings already match the startup values.", std::error_code{});
                return;
            }

            config::Resolved<DisplaySettings> candidate = game::displayResetCandidate(m_display_baseline);
            auto draft = game::displayDraftFrom(candidate.m_value);
            if (not draft) {
                m_notices.notice("Picture change failed.", draft.error());
                return;
            }
            const bool vsync_affecting = presentationVsync(candidate.m_value) !=
                                         presentationVsync(m_app.displayController().committed());
            const bool window_change = displayWindowChange(candidate.m_value, m_app.displayController().committed());
            auto geometry = game::captureDisplayTrialGeometry(
                window_change, [this] { return m_app.displayWindowGeometry(); });
            if (not geometry) {
                m_notices.retainError(geometry.error());
                session.m_last_error = "Picture change failed: cannot capture the current window for Revert.";
                m_notices.notice(session.m_last_error, geometry.error());
                return;
            }
            session.m_watch_prior = m_app.displayController().committed();
            session.m_watch_geometry = std::move(*geometry);

            config::Diagnostics diagnostics{};
            if (const std::error_code error = m_app.requestDisplaySettings(std::move(candidate), diagnostics)) {
                m_notices.retainError(error);
                const std::string reason = diagnostics.entries().empty() ? error.message()
                                                                         : displayRejectionText_(diagnostics);
                session.m_last_error = "Picture change failed: " + reason + ".";
                m_notices.notice(session.m_last_error, error);
                return;
            }

            session.m_watch_ack = true;
            session.m_watch_revert = false;
            session.m_watch_revision = m_app.displayController().resolved().m_revision;
            session.m_watch_vsync_affecting = vsync_affecting;
            session.m_watch_window_change = displayWindowChange(
                m_app.displayController().pending()->m_resolved.m_value, session.m_watch_prior);
            session.m_revert_failed = false;
            session.m_draft = std::move(*draft);
            session.m_synced = true;
        } catch (...) {
            m_notices.notice("Picture change failed.", GameNotices::currentException());
        }
    }

    /// Keep/Revert intent and trial-expiry path: submit the pre-trial
    /// requested policy pinned to the observed pre-trial geometry
    /// through the same transaction path, so explicit sizes restore the
    /// previous window instead of re-requesting "keep current size".
    /// A failed revert is an operational error: sticky notice plus the
    /// persistent window line, never a dismissed notification.
    void DisplaySession::revert() noexcept {
        try {
            colony::ColonyDisplaySession &session = m_ui_state.m_display;
            // Stop time, not the trial: failure retains the submission gate
            // and baseline until Keep or a successful explicit retry.
            session.m_confirm.m_countdown_active = false;
            if (m_app.displayController().pending()) {
                m_notices.notice(
                    "A picture change is already in flight.", std::make_error_code(std::errc::device_or_resource_busy));
                return;
            }
            auto revert = game::displayRevertSettings(session.m_confirm);
            if (not revert) {
                session.m_revert_failed = true;
                m_notices.notice("Revert failed.", revert.error());
                return;
            }
            if (game::displaySettingsEqual(*revert, m_app.displayController().committed())) {
                game::disarmDisplayConfirm(session.m_confirm);
                session.m_revert_failed = false;
                m_notices.notice("Picture settings already match the previous values.", std::error_code{});
                return;
            }
            config::Diagnostics diagnostics{};
            const DisplayCapabilities no_capabilities{};
            const DisplayCapabilities &capabilities = m_display_has_capabilities ? m_display_capabilities
                                                                                 : no_capabilities;
            auto draft = game::displayDraftFrom(*revert);
            if (not draft) {
                session.m_revert_failed = true;
                m_notices.notice("Revert failed.", draft.error());
                return;
            }
            auto candidate = game::validateDisplayDraft(
                m_app.displayController().resolved(), *draft, capabilities, diagnostics);
            if (not candidate) {
                m_notices.retainError(candidate.error());
                session.m_revert_failed = true;
                session.m_confirm.m_revert_pending = false;
                const std::string reason = displayRejectionText_(diagnostics);
                session.m_last_error = reason;
                session.m_revert_failed = true;
                session.m_confirm.m_revert_pending = false;
                m_notices.notice(reason, candidate.error());
                return;
            }
            session.m_watch_prior = m_app.displayController().committed();
            session.m_watch_geometry = m_display_has_geometry ? std::optional<WindowDisplayGeometry>{m_display_geometry}
                                                              : std::nullopt;
            if (const std::error_code error = m_app.requestDisplaySettings(std::move(*candidate), diagnostics)) {
                m_notices.retainError(error);
                session.m_revert_failed = true;
                session.m_confirm.m_revert_pending = false;
                const std::string reason = diagnostics.entries().empty() ? error.message()
                                                                         : displayRejectionText_(diagnostics);
                session.m_last_error = "Revert failed: " +
                                       reason +
                                       ". The previous picture settings may still be active.";
                session.m_revert_failed = true;
                session.m_confirm.m_revert_pending = false;
                m_notices.notice(session.m_last_error, error);
                return;
            }
            session.m_watch_ack = true;
            session.m_watch_revert = true;
            session.m_watch_revision = m_app.displayController().resolved().m_revision;
            session.m_watch_vsync_affecting = false;
            session.m_watch_window_change = false;
            session.m_confirm.m_revert_pending = true;
        } catch (...) {
            m_ui_state.m_display.m_revert_failed = true;
            m_ui_state.m_display.m_confirm.m_revert_pending = false;
            m_notices.notice("Revert failed.", GameNotices::currentException());
        }
    }

    /// "Use N Hz as cap" intent: draft paced mode with the reported
    /// monitor refresh, narrowed to the schema domain edge. Apply still
    /// rejects anything outside [1, 1000] with diagnostics.
    void DisplaySession::useMonitorCap() noexcept {
        try {
            const colony::ColonyMonitorView *monitor = nullptr;
            for (const colony::ColonyMonitorView &entry: m_display_monitors) {
                if (entry.m_primary) {
                    monitor = &entry;
                    break;
                }
            }
            if (monitor == nullptr and not m_display_monitors.empty()) {
                monitor = &m_display_monitors.front();
            }
            if (monitor == nullptr or monitor->m_refresh_hz <= 0) {
                m_notices.notice("No monitor refresh reported.", std::make_error_code(std::errc::not_supported));
                return;
            }
            colony::ColonyDisplaySession &session = m_ui_state.m_display;
            session.m_draft.m_pacing = EFramePacing::paced;
            session.m_draft.m_cap_hz = static_cast<u32>(monitor->m_refresh_hz > 1000 ? 1000 : monitor->m_refresh_hz);
        } catch (...) {
            m_notices.notice("Monitor cap failed.", GameNotices::currentException());
        }
    }

    /// Save intent: write the acknowledged values only. Committed state
    /// publishes on acknowledgement, so it always reflects successful
    /// application — never the draft. Merges over the existing overlay
    /// (unrelated entries preserved; an unreadable file is never
    /// overwritten) through a same-directory temp file plus atomic
    /// replace. Success is claimed only after the rename lands.
    void DisplaySession::save() noexcept {
        try {
            colony::ColonyDisplaySession &session = m_ui_state.m_display;
            std::filesystem::path overlay_path = m_display_overlay_path;
            if (overlay_path.empty()) {
                auto resolved = game::resolveDisplayOverlayPath();
                if (not resolved) {
                    session.m_last_error = "Picture settings NOT saved: the program folder is unavailable.";
                    m_notices.notice(session.m_last_error, resolved.error());
                    return;
                }
                overlay_path = std::move(*resolved);
            }
            // Persistence failure rejects this action without invalidating
            // the live picture or stopping further game updates.
            PPR_LOG(DisplaySessionLog, info, "saving display overlay", {{"path", overlay_path.string()}});
            config::Diagnostics diagnostics{};
            config::Document existing{};
            {
                auto prior = game::readOverlayBytes(overlay_path, diagnostics);
                if (not prior) {
                    session.m_last_error = "Picture settings NOT saved: the existing file is unreadable, "
                                           "refusing to overwrite it.";
                    m_notices.notice(session.m_last_error, prior.error());
                    return;
                }
                if (prior->has_value()) {
                    auto decoded = config::decode(**prior, overlay_path.string(), diagnostics);
                    if (not decoded) {
                        session.m_last_error = "Picture settings NOT saved: the existing file is unreadable, "
                                               "refusing to overwrite it.";
                        m_notices.notice(session.m_last_error, decoded.error());
                        return;
                    }
                    existing = std::move(*decoded);
                }
            }
            auto merged = game::buildDisplayOverlayDocument(existing, m_app.displayController().committed());
            if (not merged) {
                session.m_last_error = "Picture settings NOT saved: " + merged.error().message() + ".";
                m_notices.notice(session.m_last_error, merged.error());
                return;
            }
            auto merged_lighting = game::buildLightingPostOverlayDocument(
                *merged, m_ui_state.m_world_light, game::PixelDisplaySettings{m_ui_state.m_pixel_scale},
                m_ui_state.m_post);
            if (not merged_lighting) {
                session.m_last_error = "Picture settings NOT saved: " + merged_lighting.error().message() + ".";
                m_notices.notice(session.m_last_error, merged_lighting.error());
                return;
            }
            auto bytes = game::encodeDisplayOverlay(*merged_lighting);
            if (not bytes) {
                session.m_last_error = "Picture settings NOT saved: " + bytes.error().message() + ".";
                m_notices.notice(session.m_last_error, bytes.error());
                return;
            }
            if (const std::error_code error = game::writeFileAtomically(overlay_path, *bytes)) {
                session.m_last_error = "Picture settings NOT saved: " + error.message() + ".";
                m_notices.notice(session.m_last_error, error);
                return;
            }
            session.m_last_error.clear();
            if (game::displayDraftMatches(session.m_draft, m_app.displayController().committed())) {
                m_notices.notice(
                    "Picture settings saved. "
                    "Command line and environment entries still take priority on next launch.",
                    std::error_code{});
            } else {
                m_notices.notice(
                    "Saved the applied picture settings; open edits were not included. "
                    "Command line and environment entries still take priority.",
                    std::error_code{});
            }
        } catch (...) {
            m_notices.notice("Picture settings NOT saved.", GameNotices::currentException());
        }
    }

    /// Monitor telemetry cache for the Display window (primary name,
    /// mode, refresh; fullscreen state). Publish only complete replacements.
    std::error_code DisplaySession::refreshMonitors() noexcept {
        m_display_monitor_age = 0.0f;
        const auto unavailable = [this](const std::error_code error) noexcept {
            m_display_has_capabilities = false;
            m_display_has_geometry = false;
            m_display_capabilities_error = error;
            m_display_monitors.clear();
            m_display_fullscreen = false;
            m_display_fullscreen_monitor.clear();
            return error;
        };
        try {
            const safe_ptr<IWindowService> windows = m_app.getServices().tryGet<IWindowService>();
            if (not windows.isValid()) {
                return unavailable(std::make_error_code(std::errc::not_connected));
            }
            Array<colony::ColonyMonitorView> fresh{};
            const std::error_code enumeration_error = windows->enumerateMonitors(
                [&](const SharedMonitor &monitor) -> std::error_code {
                    if (not monitor.isValid() or fresh.size() >= 8u) {
                        return {};
                    }
                    const VideoMode &mode = monitor->m_video_mode;
                    fresh.push_back(
                        colony::ColonyMonitorView{
                            .m_name = monitor->m_name,
                            .m_width = mode.m_resolution.x,
                            .m_height = mode.m_resolution.y,
                            .m_refresh_hz = mode.m_refresh_rate,
                            .m_primary = monitor->m_primary_monitor,
                            .m_identity = monitor->m_identity,
                        });
                    return {};
                });
            if (enumeration_error) {
                return unavailable(enumeration_error);
            }
            auto capabilities = m_app.displayCapabilities();
            if (not capabilities) {
                return unavailable(capabilities.error());
            }
            auto geometry = m_app.displayWindowGeometry();
            bool is_fullscreen = false;
            std::string fullscreen_monitor{};
            const SharedWindow &main_window = windows->getMainWindow();
            if (main_window.isValid()) {
                const SharedMonitor fullscreen = windows->getWindowFullscreenMonitor(*main_window);
                if (fullscreen.isValid()) {
                    fullscreen_monitor = fullscreen->m_name;
                    is_fullscreen = true;
                }
            }
            m_display_monitors = std::move(fresh);
            m_display_capabilities = std::move(*capabilities);
            m_display_has_capabilities = true;
            m_display_capabilities_error = {};
            m_display_has_geometry = geometry.has_value();
            if (geometry) {
                m_display_geometry = std::move(*geometry);
            }
            m_display_fullscreen_monitor = std::move(fullscreen_monitor);
            m_display_fullscreen = is_fullscreen;
            return {};
        } catch (...) {
            return unavailable(GameNotices::currentException());
        }
    }

    /// Once-a-frame display watch: detect the acknowledgement of one
    /// submitted change (the resolved revision moves on ack only),
    /// surface failures with their code, arm the Keep/Revert trial after
    /// an acknowledged presentation change, tick the trial by this
    /// frame's post-acknowledgement delta only (the arming poll holds
    /// its delta, so a delayed acknowledgement cannot expire instantly),
    /// and expire it into a revert through the same path. Operational
    /// failures return through update without consuming unfinished watches.
    std::error_code DisplaySession::poll(const float dt_seconds) noexcept {
        try {
            if (m_ui_state.m_display_open or m_ui_state.m_performance_open) {
                m_display_monitor_age += dt_seconds;
                if (m_display_monitor_age >= game::kDisplayMonitorRefreshSeconds) {
                    if (const std::error_code error = refreshMonitors()) {
                        m_notices.retainError(error);
                        return m_notices.error();
                    }
                }
            }
            colony::ColonyDisplaySession &session = m_ui_state.m_display;
            bool armed_this_poll = false;
            if (session.m_watch_ack and not m_app.displayController().pending()) {
                if (m_app.displayController().resolved().m_revision != session.m_watch_revision) {
                    auto draft = game::displayDraftFrom(m_app.displayController().committed());
                    if (not draft) {
                        m_notices.retainError(draft.error());
                        return m_notices.error();
                    }
                    session.m_last_error.clear();
                    session.m_draft = std::move(*draft);
                    session.m_synced = true;
                    if (session.m_watch_revert) {
                        session.m_watch_revert = false;
                        session.m_revert_failed = false;
                        game::disarmDisplayConfirm(session.m_confirm);
                        m_notices.notice("Picture settings reverted.", std::error_code{});
                    } else if (session.m_watch_vsync_affecting or session.m_watch_window_change) {
                        game::armDisplayConfirmOwned(
                            session.m_confirm, std::move(session.m_watch_prior), std::move(session.m_watch_geometry));
                        armed_this_poll = true;
                        m_notices.notice(
                            "Picture settings applied. Keep or Revert them in the Display window.", std::error_code{});
                    } else {
                        m_notices.notice("Picture settings applied.", std::error_code{});
                    }
                } else {
                    session.m_last_error.clear();
                    std::error_code error = m_app.displayController().transactionError();
                    if (not error) {
                        error = std::make_error_code(std::errc::operation_canceled);
                    }
                    m_notices.retainError(error);
                    if (session.m_watch_revert) {
                        session.m_confirm.m_revert_pending = false;
                        session.m_revert_failed = true;
                        session.m_last_error = "Revert failed: " +
                                               error.message() +
                                               ". The previous picture settings may still be active.";
                    } else {
                        session.m_last_error = "Picture change failed: " + error.message() + ".";
                    }
                    m_notices.notice(session.m_last_error, error);
                }
                session.m_watch_ack = false;
                session.m_watch_revert = false;
            }
            if (game::tickDisplayConfirmPoll(session.m_confirm, dt_seconds, armed_this_poll)) {
                revert();
            }
            return m_notices.error();
        } catch (...) {
            m_notices.retainError(GameNotices::currentException());
            m_ui_state.m_notice.m_text.clear();
            m_ui_state.m_notice.m_seconds_left = 0.0f;
            return m_notices.error();
        }
    }

    /// Display teardown: disarm the trial and drop the watch. A
    /// submitted-but-unacked change settles through the normal lane
    /// drain in super shutdown; this session starts nothing new here.
    void DisplaySession::cancel() noexcept {
        game::disarmDisplayConfirm(m_ui_state.m_display.m_confirm);
        m_ui_state.m_display.m_watch_ack = false;
        m_ui_state.m_display.m_watch_revert = false;
        m_ui_state.m_display_open = false;
    }

    colony::ColonyDisplaySnapshot DisplaySession::snapshot() const {
        const DisplayView display_view = m_app.displayView();
        const DisplayController &display_controller = m_app.displayController();
        const std::optional<DisplayCandidate> &display_pending = display_controller.pending();
        return {
            .m_view = display_view,
            .m_applied = display_controller.applied(),
            .m_transaction = display_controller.transactionState(),
            .m_error = display_controller.transactionError(),
            .m_has_pending = display_pending.has_value(),
            .m_pending_id = display_pending ? display_pending->m_transaction_id : 0u,
            .m_revision = display_controller.resolved().m_revision,
            .m_has_runtime_overrides = game::displayHasRuntimeOverrides(display_controller.resolved()),
            .m_monitors =
                std::span<const colony::ColonyMonitorView>{m_display_monitors.data(), m_display_monitors.size()},
            .m_fullscreen = m_display_fullscreen,
            .m_fullscreen_monitor = m_display_fullscreen_monitor,
            .m_capabilities = m_display_has_capabilities ? &m_display_capabilities : nullptr,
            .m_capabilities_error = m_display_capabilities_error,
            .m_geometry = m_display_has_geometry ? &m_display_geometry : nullptr,
        };
    }
}
