module;

#include "Colony.Elements.h"

module game.colony.pathfinding;

import engine.core;
import engine.sim;
import game.colony.metric;

import std;

namespace pP::colony {
    // ------------------------------------------------------------------
    // helpers
    // ------------------------------------------------------------------

    namespace {
        [[nodiscard]] u32 packCell(const u32 x, const u32 y) noexcept {
            return y * sim::kWorldEdge + x;
        }

        [[nodiscard]] u32 packPos(const sim::GlobalCellPos pos) noexcept {
            return packCell(pos.m_x, pos.m_y);
        }

        [[nodiscard]] sim::GlobalCellPos unpackCell(const u32 packed) noexcept {
            return {packed % sim::kWorldEdge, packed / sim::kWorldEdge};
        }

        [[nodiscard]] std::array<sim::GlobalCellPos, 4u> neighbours(const sim::GlobalCellPos cell) noexcept {
            // Fixed x-major order: deterministic across runs.
            return {
                {{cell.m_x + 1u, cell.m_y}, {cell.m_x - 1u, cell.m_y}, {cell.m_x, cell.m_y + 1u},
                    {cell.m_x, cell.m_y - 1u}}};
        }

        [[nodiscard]] u32 manhattan(const u32 packed, const sim::GlobalCellPos goal) noexcept {
            const sim::GlobalCellPos cell = unpackCell(packed);
            const u32 dx = cell.m_x >= goal.m_x ? cell.m_x - goal.m_x : goal.m_x - cell.m_x;
            const u32 dy = cell.m_y >= goal.m_y ? cell.m_y - goal.m_y : goal.m_y - cell.m_y;
            return dx + dy;
        }

        [[nodiscard]] bool elementAt(const sim::ChunkGrid &grid, const u32 x, const u32 y, u16 &element) noexcept {
            const sim::ChunkPos chunk{x / sim::kChunkEdge, y / sim::kChunkEdge};
            const std::optional<std::span<const sim::Cell>> cells = grid.residentCells(chunk);
            if (not cells) {
                element = kElementVacuum;
                return true;
            }
            if (cells->size() != sim::kCellsPerChunk) {
                return false;
            }
            const u32 local_x = x % sim::kChunkEdge;
            const u32 local_y = y % sim::kChunkEdge;
            element = (*cells)[local_y * sim::kChunkEdge + local_x].m_element;
            return true;
        }

        [[nodiscard]] bool markedCell(const Array<u64> &bits, const u32 packed) noexcept {
            return (bits[packed / 64u] & (u64{1u} << (packed % 64u))) != 0u;
        }

        void markCell(Array<u64> &bits, const u32 packed) noexcept {
            bits[packed / 64u] |= u64{1u} << (packed % 64u);
        }

        void unmarkCell(Array<u64> &bits, const u32 packed) noexcept {
            bits[packed / 64u] &= ~(u64{1u} << (packed % 64u));
        }

        void includeProbe(PathProbeBounds &bounds, const sim::GlobalCellPos pos) noexcept {
            bounds.m_min.m_x = std::min(bounds.m_min.m_x, pos.m_x);
            bounds.m_min.m_y = std::min(bounds.m_min.m_y, pos.m_y);
            bounds.m_max.m_x = std::max(bounds.m_max.m_x, pos.m_x);
            bounds.m_max.m_y = std::max(bounds.m_max.m_y, pos.m_y);
        }

        void trackClosest(Pathfinder &finder, const u32 node) noexcept {
            const u32 distance = manhattan(finder.m_nodes[node].m_packed, finder.m_to);
            if (distance < finder.m_closest_dist) {
                finder.m_closest_dist = distance;
                finder.m_closest = node;
            }
        }

        void clearSearch(Pathfinder &finder) noexcept {
            for (const SearchNode &node: finder.m_nodes) {
                unmarkCell(finder.m_bits, node.m_packed);
            }

            finder.m_nodes.clear();
            finder.m_frontier.clear();
            finder.m_probed = {};
            finder.m_head = 0u;
            finder.m_closest = 0u;
            finder.m_closest_dist = 0u;
            finder.m_has_search = false;
        }

        [[nodiscard]] bool matchesActiveRequest(const sim::Registry &registry, const Pathfinder &finder) noexcept {
            const auto *const req = registry.get<PathReq>(finder.m_entity);
            return req and
                   req->m_from == finder.m_from and
                   req->m_to == finder.m_to and
                   req->m_caps == finder.m_caps and
                   not registry.get<PathComp>(finder.m_entity);
        }

        [[nodiscard]] auto routePosition(auto &routes, const sim::Entity entity) noexcept {
            return std::ranges::lower_bound(routes, entity, {}, &CachedRoute::m_owner);
        }

        [[nodiscard]] const CachedRoute *cachedRoute(
            const Pathfinder &finder, const sim::Entity entity, const PathReq &req) noexcept {
            const auto row = routePosition(finder.m_routes, entity);
            return row != finder.m_routes.end() and row->m_owner == entity and row->m_request == req ? &*row : nullptr;
        }

        void storeRoute(Pathfinder &finder, const CachedRoute &route) {
            const auto row = routePosition(finder.m_routes, route.m_owner);
            if (row != finder.m_routes.end() and row->m_owner == route.m_owner) {
                *row = route;
            } else {
                finder.m_routes.insert(row, route);
            }
        }

        void pruneRoutes(const sim::Registry &registry, Pathfinder &finder) {
            std::erase_if(finder.m_routes, [&](const CachedRoute &route) {
                const auto *const req = registry.get<PathReq>(route.m_owner);
                return not req or
                       *req != route.m_request or
                       route.m_wait_for_replacement == (registry.get<PathComp>(route.m_owner) != nullptr);
            });
        }

        void emitResult(sim::Registry &registry, Pathfinder &finder, const sim::Entity entity, const PathComp &comp) {
            const auto *const req = registry.get<PathReq>(entity);
            if (not req or registry.get<PathComp>(entity)) {
                return;
            }

            storeRoute(finder, {.m_owner = entity, .m_request = *req});
            registry.emplace<PathComp>(entity, comp);
        }

        void finishSearch(sim::Registry &registry, Pathfinder &finder, const u32 end_node, const bool partial) {
            const sim::Entity entity = finder.m_entity;
            Array<u32> chain{};
            u32 node = end_node;

            while (node != none_v and node < finder.m_nodes.size()) {
                chain.push_back(finder.m_nodes[node].m_packed);
                node = finder.m_nodes[node].m_parent;
            }

            PathComp comp{};
            comp.m_partial = partial;
            if (chain.size() > 1u) {
                u32 total = 0u;
                if (chain.size() - 1u <= static_cast<std::size_t>(kMaxPathPts)) {
                    total = static_cast<u32>(chain.size() - 1u);
                } else {
                    total = kMaxPathPts;
                    comp.m_partial = true;
                }
                for (u32 point = 0u; point < total; ++point) {
                    comp.m_pts[point] = unpackCell(chain[chain.size() - 2u - point]);
                }
                comp.m_count = total;
            }

            emitResult(registry, finder, entity, comp);
            clearSearch(finder);
        }

        // ------------------------------------------------------------------
        // released topology changes
        // ------------------------------------------------------------------

        [[nodiscard]] bool opens(const NavigationWrite &write) noexcept {
            return write.m_old_id != kElementVacuum and write.m_new_id == kElementVacuum;
        }

        [[nodiscard]] bool closes(const NavigationWrite &write) noexcept {
            return write.m_old_id == kElementVacuum and write.m_new_id != kElementVacuum;
        }

        [[nodiscard]] bool containsProbe(const PathProbeBounds &bounds, const sim::GlobalCellPos pos) noexcept {
            return pos.m_x >= bounds.m_min.m_x and
                   pos.m_x <= bounds.m_max.m_x and
                   pos.m_y >= bounds.m_min.m_y and
                   pos.m_y <= bounds.m_max.m_y;
        }

        void retryFromCurrent(
            const sim::Registry &registry, Pathfinder &finder, const sim::Entity entity, PathReq &req,
            const u32 cells_per_metre, const u32 world_edge) {
            if (const auto *const pose = registry.get<sim::BodyState>(entity)) {
                const auto current = metreToFineCell(
                    {static_cast<double>(pose->m_x), static_cast<double>(pose->m_y)}, cells_per_metre, world_edge);
                if (current) {
                    req.m_from = *current;
                }
            }

            storeRoute(finder, {.m_owner = entity, .m_request = req, .m_wait_for_replacement = true});
        }
    }

    // ------------------------------------------------------------------
    // pathfinding
    // ------------------------------------------------------------------

    bool isWalkable(const sim::ChunkGrid &grid, const sim::GlobalCellPos pos) noexcept {
        if (not grid.contains(pos)) {
            return false;
        }
        u16 element = kElementVacuum;
        if (not elementAt(grid, pos.m_x, pos.m_y, element)) {
            return false;
        }
        return element == kElementVacuum;
    }

    std::error_code registerPathfindingComponents(sim::Registry &registry) {
        const auto req = registry.registerComponent<PathReq>();
        if (not req) {
            return req.error();
        }
        const auto comp = registry.registerComponent<PathComp>();
        if (not comp) {
            return comp.error();
        }
        return {};
    }

    void stepPathfinding(const sim::ChunkGrid &grid, sim::Registry &registry, Pathfinder &finder, const u32 budget) {
        pruneRoutes(registry, finder);

        if (finder.m_has_search and not matchesActiveRequest(registry, finder)) {
            clearSearch(finder);
        }

        if (not finder.m_has_search) {
            sim::Entity pending{};
            bool found = false;
            for (const auto &[entity, req]: registry.view<PathReq>()) {
                (void) req;
                if (registry.get<PathComp>(entity) == nullptr) {
                    pending = entity;
                    found = true;
                    break;
                }
            }

            if (not found) {
                return;
            }

            const PathReq *req = registry.get<PathReq>(pending);
            if (req == nullptr or not registry.isAlive(pending)) {
                return;
            }

            const bool usable = grid.contains(req->m_from) and
                                grid.contains(req->m_to) and
                                (req->m_caps & kPathCapsWalk) != 0u and
                                (req->m_caps & ~kPathCapsWalk) == 0u;
            const bool endpoints_open = usable and isWalkable(grid, req->m_from) and isWalkable(grid, req->m_to);
            if (not endpoints_open) {
                emitResult(registry, finder, pending, PathComp{.m_partial = true});
                return;
            }

            if (req->m_from == req->m_to) {
                emitResult(registry, finder, pending, PathComp{});
                return;
            }

            finder.m_has_search = true;
            finder.m_entity = pending;
            finder.m_from = req->m_from;
            finder.m_to = req->m_to;
            finder.m_caps = req->m_caps;
            if (finder.m_bits.empty()) {
                finder.m_bits.resize(kSearchBitWords);
                std::ranges::fill(finder.m_bits, u64{});
            }

            finder.m_nodes.push_back(SearchNode{.m_packed = packPos(req->m_from), .m_parent = none_v});
            finder.m_frontier.push_back(0u);
            markCell(finder.m_bits, packPos(req->m_from));
            includeProbe(finder.m_probed, req->m_from);
            finder.m_closest = 0u;
            finder.m_closest_dist = manhattan(packPos(req->m_from), req->m_to);
        }

        const u32 expansions = std::min(budget, kExpansionsPerTick);
        u32 used = 0u;
        while (used < expansions and finder.m_head < finder.m_frontier.size()) {
            const u32 current_node = finder.m_frontier[finder.m_head];
            ++finder.m_head;
            ++used;

            const u32 current = finder.m_nodes[current_node].m_packed;
            if (current == packPos(finder.m_to)) {
                finishSearch(registry, finder, current_node, false);
                return;
            }

            for (const auto pos: neighbours(unpackCell(current))) {
                if (not grid.contains(pos)) {
                    continue;
                }

                includeProbe(finder.m_probed, pos);
                const u32 next = packPos(pos);
                if (markedCell(finder.m_bits, next) or not isWalkable(grid, pos)) {
                    continue;
                }

                if (finder.m_nodes.size() >= kMaxSearchNodes) {
                    finishSearch(registry, finder, finder.m_closest, true);
                    return;
                }

                const u32 node = static_cast<u32>(finder.m_nodes.size());
                markCell(finder.m_bits, next);
                finder.m_frontier.push_back(node);
                finder.m_nodes.push_back(SearchNode{.m_packed = next, .m_parent = current_node});
                trackClosest(finder, node);
            }
        }

        if (finder.m_head < finder.m_frontier.size()) {
            return;
        }

        finishSearch(registry, finder, finder.m_closest, true);
    }

    void applyReleasedNavigationWrites(
        sim::Registry &registry, Pathfinder &finder, const std::span<const NavigationWrite> writes,
        const std::optional<sim::Entity> controlled, const u32 cells_per_metre, const u32 world_edge) {
        if (writes.empty()) {
            return;
        }

        bool has_opening = false;
        bool reset_search = false;
        for (const NavigationWrite &write: writes) {
            const bool opening = opens(write);
            if (not opening and not closes(write)) {
                continue;
            }

            has_opening = has_opening or opening;
            reset_search = reset_search or containsProbe(finder.m_probed, write.m_pos);
        }

        if (finder.m_has_search and finder.m_entity != controlled and reset_search) {
            clearSearch(finder);
        }

        if (has_opening) {
            Array<sim::Entity> partial_paths;
            for (auto &&[entity, path]: registry.view<PathComp>()) {
                if (entity != controlled and path.m_partial) {
                    partial_paths.push_back(entity);
                }
            }

            for (const auto entity: partial_paths) {
                if (auto *const req = registry.get<PathReq>(entity)) {
                    retryFromCurrent(registry, finder, entity, *req, cells_per_metre, world_edge);
                }

                (void) registry.remove<PathComp>(entity);
            }
        }
    }

    bool validatePathForIntent(
        const sim::ChunkGrid &grid, sim::Registry &registry, Pathfinder &finder, const sim::Entity entity,
        const u32 cells_per_metre) {
        auto *const req = registry.get<PathReq>(entity);
        const auto *const path = registry.get<PathComp>(entity);
        if (not req or not path) {
            return true;
        }

        if (isWalkable(grid, req->m_to) and
            (path->m_cursor >= path->m_count or isWalkable(grid, path->m_pts[path->m_cursor]))) {
            return true;
        }

        retryFromCurrent(registry, finder, entity, *req, cells_per_metre, grid.edge());
        (void) registry.remove<PathComp>(entity);
        return false;
    }

    bool waitsForReplacement(
        const sim::Registry &registry, const Pathfinder &finder, const sim::Entity entity) noexcept {
        const auto *const req = registry.get<PathReq>(entity);
        const auto *const route = req ? cachedRoute(finder, entity, *req) : nullptr;
        return route and route->m_wait_for_replacement;
    }

    PathCounts pathCounts(sim::Registry &registry) {
        PathCounts counts{};
        for (const auto &[entity, comp]: registry.view<PathComp>()) {
            (void) entity;
            if (not comp.m_partial) {
                ++counts.m_paths;
            } else if (comp.m_count > 0u) {
                ++counts.m_partials;
            } else {
                ++counts.m_blocked;
            }
        }
        return counts;
    }
}
