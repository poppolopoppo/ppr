export module game.colony.buildings;

import engine.core;
import engine.sim;
import game.colony.pathfinding;
import game.colony.content;

import std;

export namespace pP::colony {
    // ------------------------------------------------------------------
    // building constants
    // ------------------------------------------------------------------

    /// Max footprint edge in cells; bounds one errand's total work.
    inline constexpr u32 kMaxFootprintEdge = 32u;

    /// Grid cells written per BuildStep tick across all live errands.
    inline constexpr u32 kErrandCellsPerTick = 64u;

    // ------------------------------------------------------------------
    // building types
    // ------------------------------------------------------------------

    /// Edit-domain rectangle. Game-local state (NOT sim snapshot vocabulary):
    /// solid writes `m_element`, non-solid writes vacuum; ladders are
    /// non-solid passages recorded for future climber logic (v1: no behavior).
    struct Footprint {
        sim::GlobalCellPos m_min{};
        u32 m_width{};
        u32 m_height{};
        u16 m_element{};
        bool m_solid{true};
        bool m_ladder{false};

        [[nodiscard]] constexpr bool operator==(const Footprint &) const noexcept = default;
    };

    enum class EBuildAction : u8 {
        wall,
        lamp,
        demolish,
    };

    struct BuildOrder {
        u64 m_world{};
        Footprint m_footprint{};
        EBuildAction m_action{};
        // Assigned once on delivery. Repeated placements can have identical footprints.
        u64 m_interaction{};

        [[nodiscard]] constexpr bool operator==(const BuildOrder &) const noexcept = default;
    };

    /// Picks are already bounded by the displayed world. Keep the last valid
    /// rectangle for feedback while outside, but never release it from there.
    class BuildGesture {
        enum class State : u8 {
            idle,
            missed,
            inside,
            outside,
        };

        BuildOrder m_order{};
        sim::GlobalCellPos m_anchor{};
        State m_state{};
        bool m_clamped_x{}, m_clamped_y{};

    public:
        void begin(u64 world, EBuildAction action, u16 material, std::optional<sim::GlobalCellPos> cell) noexcept;
        void track(std::optional<sim::GlobalCellPos> cell) noexcept;
        [[nodiscard]] std::optional<BuildOrder> release(u64 world) noexcept;
        void cancel() noexcept;

        [[nodiscard]] bool active() const noexcept {
            return m_state != State::idle;
        }

        [[nodiscard]] bool inside() const noexcept {
            return m_state == State::inside;
        }

        [[nodiscard]] bool anchored() const noexcept {
            return inside() or m_state == State::outside;
        }

        [[nodiscard]] const Footprint &footprint() const noexcept {
            return m_order.m_footprint;
        }

        [[nodiscard]] sim::GlobalCellPos anchor() const noexcept {
            return m_anchor;
        }

        [[nodiscard]] bool clampedX() const noexcept {
            return m_clamped_x;
        }

        [[nodiscard]] bool clampedY() const noexcept {
            return m_clamped_y;
        }
    };

    /// One validated placement. Cells apply progressively in row-major order;
    /// `m_progress == m_total` is a done record kept for counts and debugging.
    struct BuildErrand {
        Footprint m_print{};
        u32 m_progress{};
        u32 m_total{};

        [[nodiscard]] constexpr bool operator==(const BuildErrand &) const noexcept = default;
    };

    static_assert(std::is_standard_layout_v<Footprint> and std::is_trivially_copyable_v<Footprint>);
    static_assert(std::is_standard_layout_v<BuildErrand> and std::is_trivially_copyable_v<BuildErrand>);
    static_assert(sizeof(Footprint) == 20u);
    static_assert(sizeof(BuildErrand) == 28u);

    // ------------------------------------------------------------------
    // building api
    // ------------------------------------------------------------------

    /// Registers Footprint then BuildErrand. Never call alone: use
    /// `registerColonyComponents` so ids stay append-only and central.
    [[nodiscard]] std::error_code registerBuildingComponents(sim::Registry &registry);

    /// Single central registration in fixed order: PathReq, PathComp,
    /// Footprint, BuildErrand. Call on every live and restored registry
    /// before use; idempotent. Never insert before these entries.
    [[nodiscard]] std::error_code registerColonyComponents(sim::Registry &registry);

    /// Validates a footprint: in-world rect, edges in [1, kMaxFootprintEdge],
    /// known element, ladders non-solid.
    [[nodiscard]] std::error_code validateFootprint(
        const Footprint &print, const ContentCatalog *catalog = nullptr, u32 world_edge = sim::kWorldEdge) noexcept;

    /// Validates a solid construction rectangle: any cell-aligned size and offset
    /// inside the world. Destination occupancy is unchanged — any cell that is
    /// not vacuum, plus actor overlap and an incomplete errand reservation,
    /// rejects the whole rectangle.
    [[nodiscard]] std::error_code validateConstruction(
        const sim::ChunkGrid &grid, sim::Registry &registry, const Footprint &print, const ContentCatalog &catalog);

    /// Validates the destination cells of a raw-cell placement: in-world rect,
    /// known solid terrain material, no occupied destination (a permanent
    /// rejection), no actor overlap, and no overlapping live errand.
    [[nodiscard]] std::error_code validatePlacement(
        const sim::ChunkGrid &grid, sim::Registry &registry, const Footprint &print, const ContentCatalog &catalog);

    /// Advances every incomplete errand row-major up to `cell_budget` cells
    /// total: setCell (temperature preserved) + sim markDirty + touched-chunk
    /// record for presentation sync + Pathfinder scratch reset on any write.
    /// Structural mutation of errand rows happens only between view passes.
    [[nodiscard]] std::error_code advanceErrands(
        sim::ChunkGrid &grid, sim::Registry &registry, Pathfinder &finder, Array<sim::ChunkPos> &touched,
        u32 cell_budget, const ContentCatalog *catalog = nullptr);

    enum class EErrandCell : u8 {
        changed,
        skip,
        defer_errand,
        wait
    };

    [[nodiscard]] std::error_code planErrands(
        sim::Registry &registry, u32 edge, u32 cell_budget, const ContentCatalog *catalog,
        std23::function_ref<bool(bool row_setup)> visit,
        std23::function_ref<Expected<sim::Cell>(sim::GlobalCellPos)> read,
        std23::function_ref<Expected<EErrandCell>(sim::GlobalCellPos, sim::Cell, sim::Cell)> write,
        std23::function_ref<void(sim::Entity, u32)> save_progress);

    [[nodiscard]] bool reservedForErrand(sim::Registry &registry, sim::GlobalCellPos pos);

    /// Live (incomplete) errand rows.
    [[nodiscard]] u32 liveErrandCount(sim::Registry &registry);
}
