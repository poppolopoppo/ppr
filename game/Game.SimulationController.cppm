module;

export module game.application:simulation_controller;

import engine.core;
import game.colony.driver;
import std;

export namespace pP::game {
    // ------------------------------------------------------------------
    // live session pacing
    // ------------------------------------------------------------------

    /// Main-owner wall clock. The driver owns fixed slices and the joint
    /// collision/matter commit; rendering never earns simulation time.
    class SimulationController {
        std::optional<TimePoint> m_scheduled{};
        std::optional<TimePoint> m_anchor{};
        std::optional<TimePoint> m_sample{};
        u64 m_world{}, m_tick{};
        double m_hz{};
        bool m_measured{};

        [[nodiscard]] static TimeSpan wallPeriod(const colony::ColonyDriver &driver) noexcept;
        void observe(const colony::ColonyDriver &driver, TimePoint now) noexcept;

    public:
        u32 m_initial_speed{2u};

        void start() noexcept {
            suspend();
            m_scheduled = TimePoint{};
        }

        void stop() noexcept {
            suspend();
            m_scheduled.reset();
        }

        [[nodiscard]] std::optional<TimePoint> scheduled() const noexcept {
            return m_scheduled;
        }

        void schedule(const colony::ColonyDriver *playable, TimePoint now, bool pending) noexcept;
        void togglePause(colony::ColonyDriver &driver) noexcept;
        [[nodiscard]] std::error_code step(colony::ColonyDriver &driver);
        void suspend() noexcept;
        [[nodiscard]] std::error_code select(
            colony::ColonyDriver &driver, u32 speed, std::optional<TimePoint> now) noexcept;
        [[nodiscard]] Expected<TimeSpan> admit(const colony::ColonyDriver &driver, TimePoint now) noexcept;
        [[nodiscard]] TimePoint deadline(const colony::ColonyDriver &driver, TimePoint now) const noexcept;

        [[nodiscard]] double deferredTicks(const colony::ColonyDriver &driver, TimePoint now) const noexcept;
        [[nodiscard]] bool canYieldToScene(const colony::ColonyDriver &driver, TimePoint now) const noexcept;
        [[nodiscard]] bool measured() const noexcept {
            return m_measured;
        }

        [[nodiscard]] double measuredHz() const noexcept {
            return m_hz;
        }
    };
}
