module;

export module game.application:session_service;

import :world_job;
import game.colony.checkpoint;
import engine.app;
import engine.core;
import engine.sim;
import game.colony.driver;
import game.colony.matter;
import game.colony.buildings;
import game.colony.digtool;
import game.colony.tools;
import game.colony.panel;
import game.colony.worldgen_panel;
import game.ui;
import std;

export namespace pP::game {
    // ------------------------------------------------------------------
    // Exclusive main-owner session delivery
    // ------------------------------------------------------------------

    struct SessionColonyIntent {
        u64 m_world{};
        colony::ColonyIntent m_intent{};
    };

    struct SessionBuildOrder {
        u64 m_world{};
        colony::Footprint m_footprint{};
        colony::EColonyTool m_tool{};
    };

    struct SessionDigOrder {
        u64 m_world{};
        colony::DigRect m_rect{};
    };

    struct SessionParticleOrder {
        u64 m_world{};
        colony::ParticleToolCommand m_command{};
    };

    enum class ESessionTerrainInput : u8 {
        begin,
        move,
        release,
        cancel
    };

    /// Ordered, captured input. A refused bend terminates its stroke; terrain
    /// input never enters the deferred tool retry queue.
    struct SessionTerrainInput {
        colony::TerrainStrokeCommand m_command{};
        ESessionTerrainInput m_kind{};
    };

    struct SessionWorldAction {
        u64 m_job{};
        ui::EWorldAction m_action{};
    };

    using SessionDelivery = std::variant<
        RenderFrameResult, GridWorldResult, SessionColonyIntent, colony::WorkshopIntent, SessionWorldAction,
        ui::EUnsavedAction, SessionBuildOrder, SessionDigOrder, SessionParticleOrder, SessionTerrainInput>;
    using SessionToolOrder = std::variant<SessionBuildOrder, SessionDigOrder, SessionParticleOrder>;

    /// Stale displayed-world orders are expected absence. A busy live driver
    /// returns device_or_resource_busy so the host can retain the exact order.
    /// A permanent rejection (an occupied destination) returns another code and
    /// is acknowledged once, never retained.
    [[nodiscard]] Expected<std::optional<sim::Entity>> applySessionBuildOrder(
        colony::ColonyDriver &driver, const SessionBuildOrder &order, u64 displayed_world);
    [[nodiscard]] Expected<bool> applySessionDigOrder(
        colony::ColonyDriver &driver, const SessionDigOrder &order, u64 displayed_world);

    [[nodiscard]] Expected<bool> applySessionParticleOrder(
        colony::ColonyDriver &driver, const SessionParticleOrder &order, u64 displayed_world);

    [[nodiscard]] Expected<bool> applySessionTerrainInput(
        colony::ColonyDriver &driver, const SessionTerrainInput &input, u64 displayed_world);

    struct SessionServiceBatch {
        Array<SessionDelivery> m_deliveries{};
        // Native close is an unordered safe-point latch, not a FIFO control.
        bool m_close{};
    };

    /// A genuine transient (an actor or a live errand leaving the destination)
    /// clears within this window at normal cadence. Past it the service drops
    /// the order, so the 1 ms retry deadline is bounded rather than perpetual.
    inline constexpr TimeSpan kToolRetryExpiry{std::chrono::milliseconds{1500}};

    /// Backstop for a clock that does not advance while the deadline keeps
    /// waking the pump: a stuck order is still abandoned after this many
    /// attempts instead of retrying forever.
    inline constexpr u32 kToolRetryAttemptLimit{4096u};

    /// Main owns the inbox. Only the native-close latch permits cross-thread
    /// posting. A detached batch remains exclusive through device publication
    /// and dependent Scene mutation; arrivals wait for the next service.
    class SessionService final {
        enum class ECloseState : u8 {
            idle,
            pending,
            stopped
        };

        /// One deferred tool order plus its budget stamp. The service stores the
        /// stamp opaquely: it compares age and attempt count only, and knows no
        /// error codes or tool policy. A retry survives the service that
        /// injected it only when the host defers that exact order again; a
        /// success, a permanent rejection or a stale world resolves it.
        struct ToolRetry {
            SessionToolOrder m_order{};
            TimePoint m_first_deferred{};
            u32 m_attempts{};
            bool m_redeferred{};
        };

        Array<SessionDelivery> m_pending{};
        Array<ToolRetry> m_retries{};
        Array<SessionToolOrder> m_expired{};
        mutable std::atomic<ECloseState> m_close{ECloseState::idle};
        bool m_active{};
        bool m_controls_open{true};
        bool m_receiver_open{true};

    public:
        [[nodiscard]] std::error_code post(SessionDelivery delivery);

        /// Busy tools wait for a scheduled service. They do not make fresh
        /// pending() immediately due; new controls can still wake that service.
        /// The budget stamps the first deferral of an order, so a retried
        /// gesture cannot postpone its own expiry.
        [[nodiscard]] std::error_code deferTool(SessionToolOrder order, TimePoint now);
        void requestClose() const noexcept;
        [[nodiscard]] bool takeClose() noexcept;
        [[nodiscard]] bool acknowledgmentsPending() const noexcept;
        void takeAcknowledgments(Array<SessionDelivery> &out);
        void provisionInbox(std::size_t count);

        /// Empty batches still acquire exclusivity. Reentry consumes nothing.
        /// Retries past the budget are dropped here, not injected.
        [[nodiscard]] std::optional<SessionServiceBatch> beginService(TimePoint now);
        void endService() noexcept;

        /// Cancel queued controls and reject new ones, retaining finite result
        /// acknowledgments until the live lane has been drained.
        void stopControls();
        [[nodiscard]] std::error_code close();

        [[nodiscard]] bool active() const noexcept;
        [[nodiscard]] bool pending() const noexcept;
        [[nodiscard]] bool retriesPending() const noexcept;

        /// Orders the budget dropped since the last call. The host owns the
        /// response: one diagnostic and one bounded notice per entry.
        [[nodiscard]] Array<SessionToolOrder> takeExpiredTools();
    };

    // ------------------------------------------------------------------
    // Exclusive driver ownership through publication and worker capture
    // ------------------------------------------------------------------

    class GameSession {
        friend struct WorldSession;

        std::unique_ptr<colony::ColonyDriver> m_active{};
        Array<SessionDelivery> m_retained_deliveries{}, m_frame_acknowledgments{};
        std::size_t m_delivery_cursor{};
        std::optional<colony::MatterRequest> m_startup{};
        colony::MatterRuntime m_matter_runtime{};

        [[nodiscard]] std::error_code capture_(std23::function_ref<std::error_code()> admit);

    public:
        game::SessionService m_service{};

        /// The host supplies device dependencies synchronously. Only the session
        /// retains the resulting request, including through partial startup.
        [[nodiscard]] std::error_code startRuntime(
            std23::function_ref<Expected<colony::MatterRequest>(colony::MatterRuntime &)> begin);
        /// Collect startup once. Later requests are collected by their own coordinators.
        [[nodiscard]] Expected<bool> advanceRuntime();

        void provisionInbox(std::size_t count);
        /// Snapshot both queues before applying results. Pumped arrivals wait for the next turn.
        [[nodiscard]] std::error_code settleAcknowledgments(
            std23::function_ref<std::error_code(const SessionDelivery &)> apply);
        void retain(Array<SessionDelivery> deliveries);
        void clearDeliveries() noexcept {
            m_retained_deliveries.clear();
            m_delivery_cursor = 0u;
        }

        /// Yield only after a delivery leaves runtime work pending. An empty
        /// batch must let the world coordinator collect its own ready request.
        enum class Dispatch {
            proceed,
            yield
        };

        template<class Apply>
        [[nodiscard]] Expected<Dispatch> dispatch(Apply &&apply) {
            const auto writes_world = [](const game::SessionDelivery &delivery) {
                return std::holds_alternative<game::SessionBuildOrder>(delivery) or
                       std::holds_alternative<game::SessionDigOrder>(delivery) or
                       std::holds_alternative<game::SessionParticleOrder>(delivery);
            };

            while (m_delivery_cursor < m_retained_deliveries.size()) {
                const auto &delivery = m_retained_deliveries[m_delivery_cursor];
                if (writes_world(delivery) and
                    driver() and
                    (driver()->growthTailHeld() or not driver()->captureReady())) {
                    break;
                }

                if (const auto error = apply(delivery)) {
                    return std::unexpected{error};
                }

                ++m_delivery_cursor;
                if (m_matter_runtime.requestPending()) {
                    return Dispatch::yield;
                }
            }

            if (m_delivery_cursor == m_retained_deliveries.size()) {
                clearDeliveries();
            } else {
                // A write behind the held head stays queued; Pause and Step
                // still reach the driver and can release a paused slice.
                auto delivery = m_retained_deliveries.begin() + static_cast<std::ptrdiff_t>(m_delivery_cursor + 1u);
                while (delivery != m_retained_deliveries.end()) {
                    if (writes_world(*delivery)) {
                        ++delivery;
                        continue;
                    }

                    if (const auto error = apply(*delivery)) {
                        return std::unexpected{error};
                    }

                    delivery = m_retained_deliveries.erase(delivery);
                    if (m_matter_runtime.requestPending()) {
                        return Dispatch::yield;
                    }
                }
            }

            return Dispatch::proceed;
        }

        [[nodiscard]] std::optional<TimePoint> serviceDeadline(const std::optional<TimePoint> scheduled) const noexcept;

        [[nodiscard]] colony::ColonyDriver *driver() const noexcept {
            return m_active.get();
        }

        [[nodiscard]] bool driverReady() const noexcept {
            return m_active and not m_disposing;
        }

        /// After activation and attachment, exchange the detached owner for the
        /// candidate and hand retirement to the job before returning.
        void publish(colony::WorldJob &job);
        [[nodiscard]] Expected<bool> advanceDisposal(colony::WorldJob &job);
        /// Workshop owns its own return transition. Ordinary preview retains
        /// staging until publication; checkpoint releases it immediately.
        void restoreWorkshop(colony::WorldJob &job);
        void restoreCapture(colony::WorldJob &job);
        void restoreCapturePause() noexcept;
        [[nodiscard]] Expected<bool> advanceCaptureResume();
        [[nodiscard]] bool runtimePending() const noexcept {
            return m_resume_matter or m_matter_runtime.requestPending();
        }
        [[nodiscard]] auto worldWriterTicket() const noexcept {
            return m_matter_runtime.worldWriterTicket();
        }
        [[nodiscard]] std::error_code preview(
            colony::WorldJob &job, EGridDiagnosticMode mode, float minimum, float maximum);
        [[nodiscard]] std::error_code checkpoint(
            colony::WorldJob &job, std::optional<colony::WorldCheckpointSlot> slot);

        /// Pump the host while outstanding callbacks still own driver and device storage.
        [[nodiscard]] GpuQuiescenceResult settleDeviceWork(
            colony::WorldJob *job, std23::function_ref<std::error_code()> pump);
        [[nodiscard]] std::error_code shutdownActive();

    private:
        bool m_disposing{};
        bool m_capture_paused{}, m_resume_matter{};
    };
}
