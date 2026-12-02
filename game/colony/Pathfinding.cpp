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

        void emitResult(
            sim::Registry &registry, Pathfinder &finder, const sim::Entity entity, const PathComp &comp,
            const PathProbeBounds &bounds = {}) {
            const auto *const req = registry.get<PathReq>(entity);
            if (not req or registry.get<PathComp>(entity)) {
                return;
            }

            storeRoute(finder, {.m_owner = entity, .m_request = *req, .m_probed = bounds});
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

            emitResult(registry, finder, entity, comp, finder.m_probed);
            clearSearch(finder);
        }

        // ------------------------------------------------------------------
        // released topology lookup and repair
        // ------------------------------------------------------------------

        [[nodiscard]] bool opens(const NavigationWrite &write) noexcept {
            return write.m_old_id != kElementVacuum and write.m_new_id == kElementVacuum;
        }

        [[nodiscard]] bool closes(const NavigationWrite &write) noexcept {
            return write.m_old_id == kElementVacuum and write.m_new_id != kElementVacuum;
        }

        [[nodiscard]] const NavigationWrite *writeAt(
            const std::span<const NavigationWrite> writes, const sim::GlobalCellPos pos) noexcept {
            const auto row = std::ranges::lower_bound(
                writes, packPos(pos), {}, [](const NavigationWrite &write) { return packPos(write.m_pos); });
            return row != writes.end() and row->m_pos == pos ? &*row : nullptr;
        }

        [[nodiscard]] bool withinColumns(const PathProbeBounds &bounds, const sim::GlobalCellPos pos) noexcept {
            return pos.m_x >= bounds.m_min.m_x and pos.m_x <= bounds.m_max.m_x;
        }

        [[nodiscard]] std::span<const NavigationWrite> writesInRows(
            const std::span<const NavigationWrite> writes, const PathProbeBounds &bounds) noexcept {
            if (bounds.m_min.m_y > bounds.m_max.m_y) {
                return {};
            }

            const auto row = [](const NavigationWrite &write) { return write.m_pos.m_y; };
            const auto first = std::ranges::lower_bound(writes, bounds.m_min.m_y, {}, row);
            const auto last = std::ranges::upper_bound(first, writes.end(), bounds.m_max.m_y, {}, row);
            return {first, last};
        }

        [[nodiscard]] bool affectsActiveSearch(
            const Pathfinder &finder, const std::span<const NavigationWrite> writes, const u32 world_edge) {
            for (const NavigationWrite &write: writesInRows(writes, finder.m_probed)) {
                if (not withinColumns(finder.m_probed, write.m_pos)) {
                    continue;
                }

                if (closes(write) and markedCell(finder.m_bits, packPos(write.m_pos))) {
                    return true;
                }

                if (opens(write) and std::ranges::any_of(neighbours(write.m_pos), [&](const sim::GlobalCellPos pos) {
                        return pos.m_x < world_edge and
                               pos.m_y < world_edge and
                               markedCell(finder.m_bits, packPos(pos));
                    })) {
                    return true;
                }
            }

            return false;
        }

        void repairSearch(Pathfinder &finder, const std::span<const NavigationWrite> writes, const u32 world_edge) {
            // Parents precede children in discovery order. Compact in that
            // order so a closed parent invalidates its entire dependent branch.
            std::array<u32, kMaxSearchNodes> remap;
            Array<u32> disconnected;
            u32 retained = 0u;

            for (u32 index = 0u; index < finder.m_nodes.size(); ++index) {
                SearchNode node = finder.m_nodes[index];
                const auto *const write = writeAt(writes, unpackCell(node.m_packed));
                const bool closed = write and closes(*write);
                const bool orphaned = node.m_parent != none_v and remap[node.m_parent] == none_v;
                if (closed or orphaned) {
                    remap[index] = none_v;
                    unmarkCell(finder.m_bits, node.m_packed);
                    if (not closed) {
                        disconnected.push_back(node.m_packed);
                    }
                    continue;
                }

                if (node.m_parent != none_v) {
                    node.m_parent = remap[node.m_parent];
                }
                remap[index] = retained;
                finder.m_nodes[retained++] = node;
            }

            finder.m_nodes.resize(retained);
            std::ranges::sort(disconnected);

            // Keep the surviving frontier, and requeue expanded nodes only
            // where the new topology exposes a four-neighbour edge to explore.
            finder.m_frontier.clear();
            finder.m_head = 0u;
            finder.m_closest_dist = none_v;
            finder.m_probed = {};

            for (u32 index = 0u; index < retained; ++index) {
                auto &node = finder.m_nodes[index];
                const auto cell = unpackCell(node.m_packed);
                includeProbe(finder.m_probed, cell);
                trackClosest(finder, index);

                if (node.m_expanded) {
                    for (const auto next: neighbours(cell)) {
                        if (next.m_x >= world_edge or next.m_y >= world_edge) {
                            continue;
                        }

                        includeProbe(finder.m_probed, next);
                        const auto *const write = writeAt(writes, next);
                        if ((write and opens(*write)) or std::ranges::binary_search(disconnected, packPos(next))) {
                            node.m_expanded = false;
                        }
                    }
                }

                if (not node.m_expanded) {
                    finder.m_frontier.push_back(index);
                }
            }
        }

        [[nodiscard]] bool opensBeside(const std::span<const NavigationWrite> writes, const sim::GlobalCellPos cell) {
            return std::ranges::any_of(neighbours(cell), [&](const sim::GlobalCellPos next) {
                const auto *const write = writeAt(writes, next);
                return write and opens(*write);
            });
        }

        [[nodiscard]] bool invalidatesPath(
            const PathReq &req, const PathComp &path, const CachedRoute *const cached,
            const std::span<const NavigationWrite> writes) {
            const auto *const goal = writeAt(writes, req.m_to);
            if (goal and (closes(*goal) or (path.m_partial and opens(*goal)))) {
                return true;
            }

            const auto local_writes = cached ? writesInRows(writes, cached->m_probed) : writes;
            const auto in_bounds = [&](const NavigationWrite &write) {
                return not cached or withinColumns(cached->m_probed, write.m_pos);
            };

            if (path.m_partial) {
                const auto *const origin = writeAt(writes, req.m_from);
                if (origin and opens(*origin)) {
                    return true;
                }

                if (cached and std::ranges::any_of(local_writes, [&](const NavigationWrite &write) {
                        return in_bounds(write) and opens(write);
                    })) {
                    return true;
                }
            }

            // A raw simulation snapshot can supply a path without its probes.
            // Its origin and known waypoints still identify adjacent openings.
            const bool cold_partial = not cached and path.m_partial;
            if (cold_partial and opensBeside(writes, req.m_from)) {
                return true;
            }

            const bool inspect_waypoints = std::ranges::any_of(local_writes, [&](const NavigationWrite &write) {
                return in_bounds(write) and (closes(write) or (cold_partial and opens(write)));
            });
            if (not inspect_waypoints) {
                return false;
            }

            // Check pending waypoints only on a released topology change. A
            // closure farther along the route must not be missed as the cursor
            // advances later, when the delta is no longer available.
            for (u32 point = path.m_cursor; point < path.m_count; ++point) {
                const auto pos = path.m_pts[point];
                const auto *const write = writeAt(writes, pos);
                if ((write and closes(*write)) or (cold_partial and opensBeside(writes, pos))) {
                    return true;
                }
            }

            return false;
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

            finder.m_nodes[current_node].m_expanded = true;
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

        for (auto &&[entity, req]: registry.view<PathReq>()) {
            if (entity == controlled) {
                continue;
            }

            const auto *const path = registry.get<PathComp>(entity);
            if (not path) {
                const auto *const goal = writeAt(writes, req.m_to);
                if (goal and closes(*goal)) {
                    storeRoute(finder, {.m_owner = entity, .m_request = req, .m_wait_for_replacement = true});
                }
                continue;
            }

            const auto *const route = cachedRoute(finder, entity, req);
            const auto *const cached_result = route and not route->m_wait_for_replacement ? route : nullptr;
            if (not invalidatesPath(req, *path, cached_result, writes)) {
                continue;
            }

            retryFromCurrent(registry, finder, entity, req, cells_per_metre, world_edge);
            (void) registry.remove<PathComp>(entity);
        }

        if (not finder.m_has_search or finder.m_entity == controlled or not matchesActiveRequest(registry, finder)) {
            return;
        }

        const auto *const origin = writeAt(writes, finder.m_from);
        if (origin and closes(*origin)) {
            const auto entity = finder.m_entity;
            retryFromCurrent(registry, finder, entity, *registry.get<PathReq>(entity), cells_per_metre, world_edge);
            clearSearch(finder);
            return;
        }

        if (affectsActiveSearch(finder, writes, world_edge)) {
            repairSearch(finder, writes, world_edge);
        }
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
