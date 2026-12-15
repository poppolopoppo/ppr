module;
#include "pP/Macros.h"

module game.application;
import :simulation_controller;
import std;

namespace pP::game {
    PPR_DEFINE_LOG_CATEGORY(SimulationLog, info, none)

    // ------------------------------------------------------------------
    // live session pacing
    // ------------------------------------------------------------------

    void SimulationController::schedule(
        const colony::ColonyDriver *const playable, const TimePoint now, const bool pending) noexcept {
        if (playable) {
            observe(*playable, now);
        }

        if (pending) {
            // GPU readiness supersedes this retry.
            m_scheduled = now + std::chrono::milliseconds{1};
            return;
        }

        const bool running = playable and not playable->paused() and not playable->matterStalled();
        m_scheduled = running ? deadline(*playable, now) : now + TimeSpan{std::chrono::seconds{1}} / 60;
    }

    void SimulationController::togglePause(colony::ColonyDriver &driver) noexcept {
        driver.togglePaused();
        suspend();
    }

    std::error_code SimulationController::step(colony::ColonyDriver &driver) {
        if (not driver.paused()) {
            return std::make_error_code(std::errc::invalid_argument);
        }

        return driver.stepOne();
    }

    void SimulationController::suspend() noexcept {
        m_anchor.reset();
        m_sample.reset();
        m_tick = 0u;
        m_hz = 0.0;
        m_measured = false;
    }

    std::error_code SimulationController::select(
        colony::ColonyDriver &driver, const u32 speed, const std::optional<TimePoint> now) noexcept {
        const bool active = not driver.paused() and not driver.matterStalled();
        const bool running = active and now and m_anchor and m_world == driver.worldGeneration();
        const auto elapsed = running ? std::min(*now - *m_anchor, driver.nextTickDelay() + wallPeriod(driver))
                                     : TimeSpan{};
        PPR_RETURN_ERROR_ON_FAIL(SimulationLog, driver.setSpeed(speed, elapsed));

        suspend();
        m_world = driver.worldGeneration();
        if (active) {
            m_anchor = now;
        }
        return {};
    }

    TimeSpan SimulationController::wallPeriod(const colony::ColonyDriver &driver) noexcept {
        const auto period = TimeSpan{std::chrono::seconds{1}} / driver.tickHz();
        return TimeSpan{1 + (2 * period.count() - 1) / static_cast<TimeSpan::rep>(driver.speed())};
    }

    void SimulationController::observe(const colony::ColonyDriver &driver, const TimePoint now) noexcept {
        const auto tick = driver.tickCount();
        if (m_world != driver.worldGeneration() or tick < m_tick) {
            suspend();
            m_world = driver.worldGeneration();
        }

        if (driver.paused() or driver.matterStalled()) {
            suspend();
            return;
        }

        if (not m_sample) {
            m_sample = now;
            m_tick = tick;
        }

        const auto window = now - *m_sample;
        if (window >= std::chrono::seconds{1}) {
            m_hz = static_cast<double>(tick - m_tick) / time::seconds(window);
            m_measured = true;
            m_sample = now;
            m_tick = tick;
        }
    }

    double SimulationController::deferredTicks(const colony::ColonyDriver &driver, const TimePoint now) const noexcept {
        const auto period = wallPeriod(driver);
        const auto pending = m_anchor and
                                     m_world == driver.worldGeneration() and
                                     not driver.paused() and
                                     not driver.matterStalled()
                                 ? std::clamp(now - *m_anchor, TimeSpan{}, driver.nextTickDelay() + period)
                                 : TimeSpan{};
        return driver.deferredTicks() + time::seconds(pending) / time::seconds(period);
    }

    bool SimulationController::canYieldToScene(const colony::ColonyDriver &driver, const TimePoint now) const noexcept {
        // Use the same one-period carry limit as admit(). After that,
        // more waiting would discard wall time. Edits and steps never wait.
        return m_anchor and
               m_world == driver.worldGeneration() and
               driver.admitsElapsed() and
               now >= *m_anchor and
               now - *m_anchor < driver.nextTickDelay() + wallPeriod(driver);
    }

    Expected<TimeSpan> SimulationController::admit(const colony::ColonyDriver &driver, const TimePoint now) noexcept {
        observe(driver, now);
        if (not driver.admitsElapsed()) {
            return TimeSpan{};
        }

        if (not m_anchor) {
            m_anchor = now;
        }

        const auto elapsed = now - *m_anchor;
        if (elapsed < TimeSpan{}) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(SimulationLog, std::errc::invalid_argument);
        }

        // Spend at most one tick per admission. The driver owns fractional
        // credit. Keep at most one more wall interval after a long stall.
        const auto spent = std::min(elapsed, driver.nextTickDelay());
        m_anchor = now - std::min(elapsed - spent, wallPeriod(driver));
        return spent;
    }

    TimePoint SimulationController::deadline(const colony::ColonyDriver &driver, const TimePoint now) const noexcept {
        if (driver.heldSlices() != 0u or driver.deferredTicks() >= 1.0) {
            return now;
        }

        return m_anchor.value_or(now) + driver.nextTickDelay();
    }
}
