export module game.colony.pathfinding;

import engine.core;
import engine.sim;

import std;

export namespace pP::colony {
    // ------------------------------------------------------------------
    // constants
    // ------------------------------------------------------------------

    /// Capability bits for `PathReq::m_caps`. Only plain walking exists;
    /// doors/permissions and flying are non-goals (plan §5).
    inline constexpr u32 kPathCapsWalk = 1u;

    /// Search expansions charged per fixed tick; remainder slices next tick.
    inline constexpr u32 kExpansionsPerTick = 256u;

    /// Waypoint capacity of one `PathComp`. Longer routes truncate from the
    /// goal side and report partial.
    inline constexpr u32 kMaxPathPts = 256u;

    /// Cap on visited cells per search; keeps transient scratch bounded.
    inline constexpr u32 kMaxSearchNodes = 4096u;

    /// Words of the membership bitset covering every world cell exactly once.
    inline constexpr u32 kSearchBitWords = (sim::kWorldEdge * sim::kWorldEdge + 63u) / 64u;

    // ------------------------------------------------------------------
    // types
    // ------------------------------------------------------------------

    /// Path request stored in the ECS columns with fixed component order.
    struct PathReq {
        sim::Entity m_entity{};
        sim::GlobalCellPos m_from{};
        sim::GlobalCellPos m_to{};
        u32 m_caps{kPathCapsWalk};

        [[nodiscard]] constexpr bool operator==(const PathReq &) const noexcept = default;
    };

    /// Durable path result. Bounded inline waypoints only — no vector, no
    /// heap — so the component stays trivially copyable and snapshot-safe.
    /// `m_pts[0]` is the first step away from the request origin (the origin
    /// itself is excluded); `m_cursor` indexes the next waypoint.
    /// `m_partial` with `m_count > 0` is a best-effort prefix; `m_partial`
    /// with `m_count == 0` is blocked.
    struct PathComp {
        sim::GlobalCellPos m_pts[kMaxPathPts]{};
        u32 m_count{};
        u32 m_cursor{};
        bool m_partial{false};

        [[nodiscard]] constexpr bool operator==(const PathComp &) const noexcept = default;
    };

    /// Honest counters for the debug panel (which cannot import this module).
    struct PathCounts {
        u32 m_paths{};
        u32 m_partials{};
        u32 m_blocked{};
    };

    // ------------------------------------------------------------------
    // transient pathfinding state
    // ------------------------------------------------------------------

    /// Inclusive bounds of cell probes, including blocked neighbours.
    struct PathProbeBounds {
        sim::GlobalCellPos m_min{sim::kWorldEdge, sim::kWorldEdge};
        sim::GlobalCellPos m_max{};
    };

    struct CachedRoute {
        sim::Entity m_owner{};
        PathReq m_request{};
        bool m_wait_for_replacement{false};
    };

    /// One visited cell: packed world index plus the node index of the cell
    /// it was generated from (`none_v` for the search origin).
    struct SearchNode {
        u32 m_packed{};
        u32 m_parent{none_v};
    };

    /// Driver-owned search scratch and route metadata. Neither is snapshotted.
    struct Pathfinder {
        Array<SearchNode> m_nodes{};
        Array<u32> m_frontier{};
        Array<u64> m_bits{};

        /// Ordered by owner (slot and generation); each row matches one request.
        Array<CachedRoute> m_routes{};

        sim::Entity m_entity{};
        sim::GlobalCellPos m_from{};
        sim::GlobalCellPos m_to{};
        PathProbeBounds m_probed{};
        u32 m_caps{kPathCapsWalk};
        u32 m_head{};
        u32 m_closest{};
        u32 m_closest_dist{};
        bool m_has_search{false};
    };

    /// One released terrain write. Vacuum (ID 0) is walkable.
    struct NavigationWrite {
        sim::GlobalCellPos m_pos{};
        u16 m_old_id{};
        u16 m_new_id{};
    };

    static_assert(std::is_standard_layout_v<PathReq> and std::is_trivially_copyable_v<PathReq>);
    static_assert(std::is_standard_layout_v<PathComp> and std::is_trivially_copyable_v<PathComp>);
    static_assert(sizeof(PathReq) == 28u);
    static_assert(sizeof(PathComp) == 2060u);

    // ------------------------------------------------------------------
    // operations
    // ------------------------------------------------------------------

    /// Walkable means vacuum element. A never-written chunk reads back as
    /// `Cell{}` (all vacuum), so non-resident space is walkable by convention.
    /// Outside the world reads false.
    [[nodiscard]] bool isWalkable(const sim::ChunkGrid &grid, sim::GlobalCellPos pos) noexcept;

    /// Registers `PathReq` then `PathComp` in fixed order. Never call alone:
    /// use `registerColonyComponents` (game.colony.buildings) so ids stay
    /// append-only and central. Kept for the buildings module only.
    [[nodiscard]] std::error_code registerPathfindingComponents(sim::Registry &registry);

    /// Advances at most one pending request by up to `budget` expansions,
    /// capped at `kExpansionsPerTick`, resuming the in-progress search.
    /// Emplaces `PathComp` on completion; budget exhaustion resumes next tick.
    /// Requests serve in entity slot order.
    void stepPathfinding(const sim::ChunkGrid &grid, sim::Registry &registry, Pathfinder &finder, u32 budget);

    /// Consume the unique, row-major net writes at the released boundary,
    /// after terrain and actor poses are committed and before the next search
    /// or movement step. Only vacuum transitions change navigation.
    void applyReleasedNavigationWrites(
        sim::Registry &registry, Pathfinder &finder, std::span<const NavigationWrite> writes,
        std::optional<sim::Entity> controlled = std::nullopt, u32 cells_per_metre = 1u,
        u32 world_edge = sim::kWorldEdge);

    /// Check only the current waypoint and goal before AI movement. A newly
    /// blocked result is withdrawn and requeued from the actual pose; false
    /// requires neutral intent for this step.
    [[nodiscard]] bool validatePathForIntent(
        const sim::ChunkGrid &grid, sim::Registry &registry, Pathfinder &finder, sim::Entity entity,
        u32 cells_per_metre);

    /// Whether a topology change withdrew this request's previous route.
    [[nodiscard]] bool waitsForReplacement(
        const sim::Registry &registry, const Pathfinder &finder, sim::Entity entity) noexcept;

    /// Classifies every `PathComp` row: complete (or trivially satisfied)
    /// versus partial prefix versus blocked. Unregistered module reads zero.
    [[nodiscard]] PathCounts pathCounts(sim::Registry &registry);
}
