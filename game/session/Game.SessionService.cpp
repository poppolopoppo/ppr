module;
#include "pP/Macros.h"

module game.application;
import :session_service;
import game.colony.matter;
import std;

namespace pP::game {
    PPR_DEFINE_LOG_CATEGORY(SessionDeliveryLog, info, none)

    // ------------------------------------------------------------------
    // Runtime startup and ordinary service admission
    // ------------------------------------------------------------------

    std::error_code GameSession::startRuntime(
        const std23::function_ref<Expected<colony::MatterRequest>(colony::MatterRuntime &)> begin) {
        if (m_startup or m_matter_runtime.requestPending()) {
            PPR_RETURN_ERROR_ON_FAIL(SessionDeliveryLog, std::errc::device_or_resource_busy);
        }

        auto request = begin(m_matter_runtime);
        PPR_RETURN_ERROR_ON_FAIL(SessionDeliveryLog, request);
        m_startup = std::move(*request);
        return {};
    }

    Expected<bool> GameSession::advanceRuntime() {
        if (not m_startup) {
            return m_matter_runtime.serviceReady();
        }

        const auto completion = m_matter_runtime.advance(*m_startup);
        PPR_RETURN_UNEXPECTED_ON_FAIL(SessionDeliveryLog, completion);
        if (not *completion) {
            return false;
        }

        m_startup.reset();
        const auto &execution = (**completion).m_execution;
        PPR_RETURN_UNEXPECTED_ON_FAIL(SessionDeliveryLog, execution.m_operation_error);
        PPR_RETURN_UNEXPECTED_ON_FAIL(SessionDeliveryLog, execution.m_transport_error);
        if (not execution.m_ran) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(SessionDeliveryLog, std::errc::operation_canceled);
        }
        return true;
    }

    // ------------------------------------------------------------------
    // Exclusive driver ownership through publication and worker capture
    // ------------------------------------------------------------------

    void GameSession::publish(colony::WorldJob &job) {
        PPR_ASSERT(not m_retiring);
        job.commitPublication();
        m_retiring = std::move(m_active);
        m_active = job.publish();
        m_active->setPaused(true);
    }

    void GameSession::retire(colony::WorldJob &job) {
        job.retire(std::move(m_retiring));
    }

    Expected<bool> GameSession::advanceDisposal(colony::WorldJob &job) {
        PPR_ASSERT(m_active != nullptr);
        m_disposing = true;
        const auto detached = m_active->advanceDetachMatter();
        PPR_RETURN_UNEXPECTED_ON_FAIL(SessionDeliveryLog, detached);
        if (not *detached) {
            return false;
        }

        job.dispose(std::move(m_active));
        m_resume_matter = false;
        m_disposing = false;
        return true;
    }

    void GameSession::restoreWorkshop(colony::WorldJob &job) {
        PPR_ASSERT(not m_active);
        m_active = job.takeCaptured();
    }

    void GameSession::restoreCapture(colony::WorldJob &job) {
        PPR_ASSERT(not m_active);
        m_active = job.takeCaptured(not job.checkpointJob());
        m_resume_matter = not m_active->matterAttached();
    }

    void GameSession::restoreCapturePause() noexcept {
        m_active->setPaused(m_capture_paused);
    }

    Expected<bool> GameSession::advanceCaptureResume() {
        if (not m_resume_matter or not m_active) {
            return true;
        }

        const auto resumed = m_active->advanceResumeMatter(m_matter_runtime);
        PPR_RETURN_UNEXPECTED_ON_FAIL(SessionDeliveryLog, resumed);
        m_resume_matter = not *resumed;
        return *resumed;
    }

    std::error_code GameSession::capture_(const std23::function_ref<std::error_code()> admit) {
        PPR_RETURN_ERROR_ON_FAIL(
            SessionDeliveryLog,
            driverReady() ? std::error_code{} : std::make_error_code(std::errc::device_or_resource_busy));

        const bool paused = m_active->paused();
        m_active->setPaused(true);
        const auto error = admit();
        if (error) {
            m_active->setPaused(paused);
        } else {
            m_capture_paused = paused;
        }

        return error;
    }

    std::error_code GameSession::preview(
        colony::WorldJob &job, const EGridDiagnosticMode mode, const float minimum, const float maximum) {
        return capture_([&] { return job.requestPreview(m_active, mode, minimum, maximum); });
    }

    std::error_code GameSession::checkpoint(colony::WorldJob &job, std::optional<colony::WorldCheckpointSlot> slot) {
        return capture_([&] { return job.requestCheckpoint(m_active, std::move(slot)); });
    }

    // ------------------------------------------------------------------
    // Terminal driver detach and device quiescence
    // ------------------------------------------------------------------

    GpuQuiescenceResult GameSession::settleDeviceWork(
        colony::WorldJob *const job, const std23::function_ref<std::error_code()> pump) {
        std::error_code first{};
        const auto wait = [&] { PPR_RETAIN_ERROR_ON_FAIL(SessionDeliveryLog, first, pump()); };
        const auto collect = [&](const colony::MatterRequest &request) -> Expected<RenderLaneOperationCompletion> {
            for (;;) {
                const auto completion = m_matter_runtime.advance(request);
                PPR_RETURN_UNEXPECTED_ON_FAIL(SessionDeliveryLog, completion);
                if (*completion) {
                    return (**completion).m_execution;
                }

                wait();
            }
        };

        if (m_startup) {
            const auto startup = collect(*m_startup);
            if (not startup or not startup->m_ran) {
                return {.m_error = startup ? std::make_error_code(std::errc::operation_canceled) : startup.error()};
            }

            m_startup.reset();
            PPR_RETAIN_ERROR_ON_FAIL(SessionDeliveryLog, first, startup->m_operation_error);
            PPR_RETAIN_ERROR_ON_FAIL(SessionDeliveryLog, first, startup->m_transport_error);
        }

        // Keep every owner alive through its final callback, even if an earlier detach failed.
        const auto detach = [&](colony::ColonyDriver *const owner) -> std::error_code {
            while (owner) {
                const auto detached = owner->advanceTerminalDetachMatter(first);
                PPR_RETURN_ERROR_ON_FAIL(SessionDeliveryLog, detached);
                if (*detached) {
                    break;
                }

                wait();
            }

            return {};
        };

        std::error_code detach_error{};
        PPR_RETAIN_ERROR_ON_FAIL(SessionDeliveryLog, detach_error, detach(driver()));
        PPR_RETAIN_ERROR_ON_FAIL(SessionDeliveryLog, detach_error, detach(m_retiring.get()));
        if (job) {
            PPR_RETAIN_ERROR_ON_FAIL(SessionDeliveryLog, detach_error, detach(job->captureDriverForTeardown()));
            PPR_RETAIN_ERROR_ON_FAIL(SessionDeliveryLog, detach_error, detach(job->preparedDriver()));
        }

        const auto unknown = [&](const std::error_code error) {
            return GpuQuiescenceResult{.m_disposition = GpuQuiescence::kUnknown, .m_error = first ? first : error};
        };
        if (detach_error) {
            return unknown(detach_error);
        }

        const auto request = m_matter_runtime.beginShutdown();
        if (not request) {
            return unknown(request.error());
        }

        const auto stopped = collect(*request);
        if (not stopped) {
            return unknown(stopped.error());
        }

        if (not stopped->m_ran or stopped->m_operation_error) {
            const auto failure = stopped->m_operation_error ? stopped->m_operation_error
                                                            : std::make_error_code(std::errc::operation_canceled);
            return unknown(failure);
        }

        PPR_RETAIN_ERROR_ON_FAIL(SessionDeliveryLog, first, stopped->m_transport_error);
        if (job) {
            job->holdPreparedDeviceOwner(false);
        }

        return {.m_disposition = GpuQuiescence::kIdleProven, .m_error = first};
    }

    std::error_code GameSession::shutdownRetiring() {
        auto retiring = std::move(m_retiring);
        return retiring ? retiring->shutdown() : std::error_code{};
    }

    std::error_code GameSession::shutdownActive() {
        auto active = std::move(m_active);
        m_resume_matter = false;
        return active ? active->shutdown() : std::error_code{};
    }

    // ------------------------------------------------------------------
    // displayed-world tool delivery
    // ------------------------------------------------------------------

    Expected<std::optional<sim::Entity>> applySessionBuildOrder(
        colony::ColonyDriver &driver, const SessionBuildOrder &order, const u64 displayed_world) {
        if (order.m_world != driver.worldGeneration() or order.m_world != displayed_world) {
            return std::optional<sim::Entity>{};
        }

        if (not driver.captureReady()) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(SessionDeliveryLog, std::errc::device_or_resource_busy);
        }

        Expected<sim::Entity> placed{std::unexpect, std::make_error_code(std::errc::invalid_argument)};
        if (order.m_tool == colony::EColonyTool::build_wall) {
            placed = driver.buildWall(order.m_footprint);
        } else if (order.m_tool == colony::EColonyTool::build_lamp) {
            placed = driver.buildLamp(order.m_footprint);
        } else if (order.m_tool == colony::EColonyTool::demolish) {
            const auto &rect = order.m_footprint;
            placed = driver.demolish(rect.m_min, rect.m_width, rect.m_height);
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(SessionDeliveryLog, placed);
        return std::optional{*placed};
    }

    Expected<bool> applySessionDigOrder(
        colony::ColonyDriver &driver, const SessionDigOrder &order, const u64 displayed_world) {
        if (order.m_world != driver.worldGeneration() or order.m_world != displayed_world) {
            return false;
        }

        if (not driver.captureReady()) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(SessionDeliveryLog, std::errc::device_or_resource_busy);
        }

        const auto &rect = order.m_rect;
        PPR_RETURN_UNEXPECTED_ON_FAIL(SessionDeliveryLog, driver.requestDig(rect.m_min, rect.m_width, rect.m_height));
        return true;
    }

    Expected<bool> applySessionParticleOrder(
        colony::ColonyDriver &driver, const SessionParticleOrder &order, const u64 displayed_world) {
        if (order.m_world != driver.worldGeneration() or order.m_world != displayed_world) {
            return false;
        }

        if (not driver.captureReady()) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(SessionDeliveryLog, std::errc::device_or_resource_busy);
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(SessionDeliveryLog, driver.requestParticleTool(order.m_command));
        return true;
    }

    Expected<bool> applySessionTerrainInput(
        colony::ColonyDriver &driver, const SessionTerrainInput &input, const u64 displayed_world) {
        const auto &command = input.m_command;
        if (command.m_world != driver.terrainBrushObservation().m_world) {
            return false;
        }

        switch (input.m_kind) {
            case ESessionTerrainInput::begin:
            case ESessionTerrainInput::move:
                if (command.m_world != displayed_world) {
                    return false;
                }

                if (input.m_kind == ESessionTerrainInput::begin) {
                    PPR_RETURN_UNEXPECTED_ON_FAIL(SessionDeliveryLog, driver.beginTerrainStroke(command));
                } else {
                    PPR_RETURN_UNEXPECTED_ON_FAIL(
                        SessionDeliveryLog,
                        driver.appendTerrainStroke(command.m_world, command.m_stroke, command.m_point));
                }
                break;

            case ESessionTerrainInput::release: driver.releaseTerrainStroke(command.m_world, command.m_stroke); break;
            case ESessionTerrainInput::cancel: driver.cancelTerrainStroke(command.m_world, command.m_stroke); break;
        }

        return true;
    }

    // ------------------------------------------------------------------
    // admission and owned inbox
    // ------------------------------------------------------------------

    namespace {
        /// Retry identity is exact: a re-issued order updates only the same
        /// blocked gesture, so distinct orders keep their own budget.
        [[nodiscard]] bool sameToolOrder(const SessionToolOrder &left, const SessionToolOrder &right) noexcept {
            if (left.index() != right.index()) {
                return false;
            }

            return std::visit(
                [](const auto &lhs, const auto &rhs) -> bool {
                    using L = std::remove_cvref_t<decltype(lhs)>;
                    using R = std::remove_cvref_t<decltype(rhs)>;
                    if constexpr (not std::is_same_v<L, R>) {
                        return false;
                    } else if constexpr (std::is_same_v<L, SessionBuildOrder>) {
                        return lhs.m_world == rhs.m_world and
                               lhs.m_footprint == rhs.m_footprint and
                               lhs.m_tool == rhs.m_tool;
                    } else if constexpr (std::is_same_v<L, SessionDigOrder>) {
                        return lhs.m_world == rhs.m_world and lhs.m_rect == rhs.m_rect;
                    } else {
                        // The particle command carries no equality operator.
                        return lhs.m_world == rhs.m_world and
                               lhs.m_command.m_x_m == rhs.m_command.m_x_m and
                               lhs.m_command.m_y_m == rhs.m_command.m_y_m and
                               lhs.m_command.m_radius_m == rhs.m_command.m_radius_m and
                               lhs.m_command.m_count == rhs.m_command.m_count and
                               lhs.m_command.m_material == rhs.m_command.m_material and
                               lhs.m_command.m_kind == rhs.m_command.m_kind;
                    }
                },
                left, right);
        }
    }

    std::error_code SessionService::post(SessionDelivery delivery) {
        const bool acknowledgment = std::holds_alternative<RenderFrameResult>(delivery) or
                                    std::holds_alternative<GridWorldResult>(delivery);
        if (not m_receiver_open or (not m_controls_open and not acknowledgment)) {
            // Teardown closes admission before the lane and world-completion
            // hooks deliver their final acknowledgments. Cancellation is the
            // expected outcome there, so return it without an error-severity
            // diagnostic; callers still distinguish it from success.
            return std::make_error_code(std::errc::operation_canceled);
        }

        m_pending.push_back(std::move(delivery));
        return {};
    }

    std::error_code SessionService::deferTool(SessionToolOrder order, const TimePoint now) {
        if (not m_controls_open or not m_receiver_open) {
            // Same expected teardown cancellation as post(): once controls or
            // the receiver close, a retried tool order has no session owner.
            return std::make_error_code(std::errc::operation_canceled);
        }

        const auto existing = std::ranges::find_if(
            m_retries, [&](const ToolRetry &retry) { return sameToolOrder(retry.m_order, order); });
        if (existing != m_retries.end()) {
            // First deferral keeps its stamp: retrying a blocked gesture may not
            // postpone the budget that exists to end the retrying.
            ++existing->m_attempts;
            existing->m_redeferred = true;
            return {};
        }

        m_retries.push_back(
            ToolRetry{.m_order = std::move(order), .m_first_deferred = now, .m_attempts = 1u, .m_redeferred = true});
        return {};
    }

    void SessionService::requestClose() const noexcept {
        auto expected = ECloseState::idle;
        m_close.compare_exchange_strong(expected, ECloseState::pending, std::memory_order_release);
    }

    std::optional<SessionServiceBatch> SessionService::beginService(const TimePoint now) {
        if (m_active or not m_receiver_open) {
            return std::nullopt;
        }

        SessionServiceBatch batch{};
        if (not m_pending.empty()) {
            batch.m_deliveries.swap(m_pending);
        }

        // A retry that exhausted its opaque budget is retired here instead of
        // injected: it is the only place the service stops retrying.
        Array<ToolRetry> waiting{};
        for (auto &retry: m_retries) {
            if (retry.m_attempts >= kToolRetryAttemptLimit or now - retry.m_first_deferred > kToolRetryExpiry) {
                m_expired.push_back(std::move(retry.m_order));
                continue;
            }

            // The entry stays owned by the inbox while its order is in flight;
            // only a re-deferral by the host keeps it past this service.
            retry.m_redeferred = false;
            std::visit([&](const auto &value) { batch.m_deliveries.emplace_back(value); }, retry.m_order);
            waiting.push_back(std::move(retry));
        }

        m_retries = std::move(waiting);

        auto expected = ECloseState::pending;
        batch.m_close = m_close.compare_exchange_strong(expected, ECloseState::idle, std::memory_order_acq_rel);
        m_active = true;
        return batch;
    }

    bool SessionService::takeClose() noexcept {
        auto expected = ECloseState::pending;
        return m_close.compare_exchange_strong(expected, ECloseState::idle, std::memory_order_acq_rel);
    }

    bool SessionService::acknowledgmentsPending() const noexcept {
        return m_close.load(std::memory_order_acquire) == ECloseState::pending or
               std::ranges::any_of(m_pending, [](const SessionDelivery &delivery) {
                   return std::holds_alternative<RenderFrameResult>(delivery) or
                          std::holds_alternative<GridWorldResult>(delivery);
               });
    }

    Array<SessionDelivery> SessionService::takeAcknowledgments() {
        Array<SessionDelivery> results;
        takeAcknowledgments(results);
        return results;
    }

    void SessionService::takeAcknowledgments(Array<SessionDelivery> &out) {
        auto current = m_pending.begin();
        while (current != m_pending.end()) {
            if (std::holds_alternative<RenderFrameResult>(*current) or
                std::holds_alternative<GridWorldResult>(*current)) {
                out.push_back(std::move(*current));
                current = m_pending.erase(current);
            } else {
                ++current;
            }
        }
    }

    void SessionService::provisionInbox(const std::size_t count) {
        m_pending.reserve(count);
    }

    void SessionService::endService() noexcept {
        PPR_ASSERT(m_active);

        // An order the host did not defer again resolved during that service:
        // it was applied, permanently rejected, or no longer belongs to the
        // displayed world. Only a repeated deferral keeps a budget running.
        std::erase_if(m_retries, [](const ToolRetry &retry) { return not retry.m_redeferred; });
        m_active = false;
    }

    // ------------------------------------------------------------------
    // terminal admission and queries
    // ------------------------------------------------------------------

    void SessionService::stopControls() {
        m_controls_open = false;
        m_close.store(ECloseState::stopped, std::memory_order_release);
        m_retries.clear();
        m_expired.clear();
        std::erase_if(m_pending, [](const SessionDelivery &delivery) {
            return not std::holds_alternative<RenderFrameResult>(delivery) and
                   not std::holds_alternative<GridWorldResult>(delivery);
        });
    }

    std::error_code SessionService::close() {
        if (m_active or not m_pending.empty() or not m_retries.empty()) {
            PPR_RETURN_ERROR_ON_FAIL(SessionDeliveryLog, std::errc::device_or_resource_busy);
        }

        m_controls_open = false;
        m_receiver_open = false;
        m_close.store(ECloseState::stopped, std::memory_order_release);
        return {};
    }

    bool SessionService::active() const noexcept {
        return m_active;
    }

    bool SessionService::pending() const noexcept {
        return not m_pending.empty() or m_close.load(std::memory_order_acquire) == ECloseState::pending;
    }

    bool SessionService::retriesPending() const noexcept {
        return not m_retries.empty();
    }

    Array<SessionToolOrder> SessionService::takeExpiredTools() {
        Array<SessionToolOrder> expired{};
        expired.swap(m_expired);
        return expired;
    }

    // ------------------------------------------------------------------
    // Session service readiness
    // ------------------------------------------------------------------

    [[nodiscard]] std::optional<TimePoint> GameSession::serviceDeadline(
        const std::optional<TimePoint> scheduled) const noexcept {
        if (not scheduled or m_service.active()) {
            return std::nullopt;
        }

        if (m_service.acknowledgmentsPending()) {
            return TimePoint{};
        }

        if (m_matter_runtime.requestPending()) {
            return m_matter_runtime.serviceReady() ? std::optional{TimePoint{}} : std::nullopt;
        }

        const bool exclusive = driver() and driver()->matterServicePending();
        const bool retained_ready = m_delivery_cursor < m_retained_deliveries.size() and
                                    (not driver() or (not driver()->growthTailHeld() and driver()->captureReady()));
        return not exclusive and (m_service.pending() or retained_ready) ? std::optional{TimePoint{}} : scheduled;
    }

    void GameSession::collectAcknowledgments() {
        auto &acknowledgments = m_frame_acknowledgments;
        m_service.takeAcknowledgments(acknowledgments);

        auto current = m_retained_deliveries.begin() + static_cast<std::ptrdiff_t>(m_delivery_cursor);
        while (current != m_retained_deliveries.end()) {
            if (std::holds_alternative<RenderFrameResult>(*current) or
                std::holds_alternative<GridWorldResult>(*current)) {
                acknowledgments.push_back(std::move(*current));
                current = m_retained_deliveries.erase(current);
            } else {
                ++current;
            }
        }
    }

    void GameSession::retain(Array<SessionDelivery> deliveries) {
        if (m_delivery_cursor == m_retained_deliveries.size()) {
            m_retained_deliveries = std::move(deliveries);
            m_delivery_cursor = 0u;
        } else {
            for (auto &delivery: deliveries) {
                m_retained_deliveries.push_back(std::move(delivery));
            }
        }
    }
}
