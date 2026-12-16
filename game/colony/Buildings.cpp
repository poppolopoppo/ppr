module;

#include "pP/Macros.h"
#include "Colony.Elements.h"

module game.colony.buildings;

import engine.core;
import engine.sim;
import game.colony.agents;
import game.colony.pathfinding;
import game.colony.content;

import std;

namespace pP::colony {
    PPR_DEFINE_LOG_CATEGORY(ColonyBuilding, info, none)

    // ------------------------------------------------------------------
    // building helpers
    // ------------------------------------------------------------------

    namespace {
        [[nodiscard]] bool validActorBounds(
            const sim::BodyState *const pose, const sim::BodyDefinition *const body) noexcept {
            return pose != nullptr and
                   body != nullptr and
                   std::isfinite(pose->m_x) and
                   std::isfinite(pose->m_y) and
                   std::isfinite(body->m_half_width) and
                   std::isfinite(body->m_half_height) and
                   body->m_half_width > 0.0f and
                   body->m_half_height > 0.0f;
        }

        [[nodiscard]] Expected<bool> actorOverlaps(sim::Registry &registry, const Footprint &print) {
            const double left = static_cast<double>(print.m_min.m_x) / 3.0;
            const double bottom = static_cast<double>(print.m_min.m_y) / 3.0;
            const double right = static_cast<double>(print.m_min.m_x + print.m_width) / 3.0;
            const double top = static_cast<double>(print.m_min.m_y + print.m_height) / 3.0;

            for (const auto &[entity, agent]: registry.view<Agent>()) {
                (void) agent;
                const auto *const pose = registry.get<sim::BodyState>(entity);
                const auto *const body = registry.get<sim::BodyDefinition>(entity);
                if (not validActorBounds(pose, body)) {
                    PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyBuilding, std::errc::invalid_argument);
                }

                if (static_cast<double>(pose->m_x + body->m_half_width) > left and
                    static_cast<double>(pose->m_x - body->m_half_width) < right and
                    static_cast<double>(pose->m_y + body->m_half_height) > bottom and
                    static_cast<double>(pose->m_y - body->m_half_height) < top) {
                    return true;
                }
            }
            return false;
        }

        [[nodiscard]] bool chunkListed(const Array<sim::ChunkPos> &touched, const sim::ChunkPos pos) noexcept {
            for (const sim::ChunkPos listed: touched) {
                if (listed == pos) {
                    return true;
                }
            }
            return false;
        }
    }

    // ------------------------------------------------------------------
    // building registration
    // ------------------------------------------------------------------

    std::error_code registerBuildingComponents(sim::Registry &registry) {
        const auto print = registry.registerComponent<Footprint>();
        if (not print) {
            return print.error();
        }
        const auto errand = registry.registerComponent<BuildErrand>();
        if (not errand) {
            return errand.error();
        }
        return {};
    }

    // ------------------------------------------------------------------
    // colony registration
    // ------------------------------------------------------------------

    std::error_code registerColonyComponents(sim::Registry &registry) {
        if (const std::error_code error = registerPathfindingComponents(registry)) {
            return error;
        }
        if (const std::error_code error = registerBuildingComponents(registry)) {
            return error;
        }
        if (const std::error_code error = registerAgentComponents(registry)) {
            return error;
        }
        const auto pose = registry.registerComponent<sim::BodyState>();
        if (not pose) {
            return pose.error();
        }
        const auto definition = registry.registerComponent<sim::BodyDefinition>();
        if (not definition) {
            return definition.error();
        }
        return {};
    }

    // ------------------------------------------------------------------
    // construction gesture
    // ------------------------------------------------------------------

    void BuildGesture::begin(
        const u64 world, const EBuildAction action, const u16 material,
        const std::optional<sim::GlobalCellPos> cell) noexcept {
        *this = {};
        m_order = {world, {.m_element = material}, action};
        if (not cell) {
            m_state = State::missed;
            return;
        }

        m_anchor = *cell;
        m_state = State::inside;
        track(cell);
    }

    void BuildGesture::track(const std::optional<sim::GlobalCellPos> cell) noexcept {
        if (not anchored()) {
            return;
        }

        if (not cell) {
            m_state = State::outside;
            return;
        }

        // Inclusive span, keeping the press end fixed in either direction.
        const auto axis = [](const u32 start, const u32 end, u32 &low, u32 &size) {
            const u32 distance = std::max(start, end) - std::min(start, end);
            const u32 span = std::min(distance, kMaxFootprintEdge - 1u);

            low = end < start ? start - span : start;
            size = span + 1u;
            return span != distance;
        };

        auto &rect = m_order.m_footprint;
        m_state = State::inside;
        m_clamped_x = axis(m_anchor.m_x, cell->m_x, rect.m_min.m_x, rect.m_width);
        m_clamped_y = axis(m_anchor.m_y, cell->m_y, rect.m_min.m_y, rect.m_height);
    }

    std::optional<BuildOrder> BuildGesture::release(const u64 world) noexcept {
        const auto finished = std::exchange(*this, {});
        if (not finished.inside() or finished.m_order.m_world != world) {
            return std::nullopt;
        }

        return finished.m_order;
    }

    void BuildGesture::cancel() noexcept {
        *this = {};
    }

    // ------------------------------------------------------------------
    // footprint validation
    // ------------------------------------------------------------------

    std::error_code validateFootprint(
        const Footprint &print, const ContentCatalog *const catalog, const u32 world_edge) noexcept {
        if (not sim::isSupportedWorldEdge(world_edge) or
            print.m_width == 0u or
            print.m_height == 0u or
            print.m_width > kMaxFootprintEdge or
            print.m_height > kMaxFootprintEdge) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyBuilding, std::errc::invalid_argument);
        }
        if (catalog == nullptr) {
            if (print.m_element > kElementVent) {
                PPR_RETURN_ERROR_ON_FAIL(ColonyBuilding, std::errc::invalid_argument);
            }
        } else if (print.m_solid or print.m_element != kElementVacuum) {
            const auto *const material = catalog->findMaterial(print.m_element);
            if (material == nullptr or
                material->m_representation != EMaterialRepresentation::terrain or
                material->m_phase != EMaterialPhase::solid) {
                PPR_RETURN_ERROR_ON_FAIL(ColonyBuilding, std::errc::invalid_argument);
            }
        }
        if (print.m_ladder and print.m_solid) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyBuilding, std::errc::invalid_argument);
        }
        const u64 far_x = static_cast<u64>(print.m_min.m_x) + print.m_width;
        const u64 far_y = static_cast<u64>(print.m_min.m_y) + print.m_height;
        if (far_x > world_edge or far_y > world_edge) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyBuilding, std::errc::invalid_argument);
        }
        return {};
    }

    // ------------------------------------------------------------------
    // construction validation
    // ------------------------------------------------------------------

    std::error_code validateConstruction(
        const sim::ChunkGrid &grid, sim::Registry &registry, const Footprint &print, const ContentCatalog &catalog) {
        // Any cell-aligned rectangle is a wall request. Placement is still
        // decided by the unchanged occupancy rules: footprint and material
        // validity, an empty destination, actor overlap, and the live-errand
        // reservation are the same checks a raw-cell lamp placement applies.
        return validatePlacement(grid, registry, print, catalog);
    }

    std::error_code validatePlacement(
        const sim::ChunkGrid &grid, sim::Registry &registry, const Footprint &print, const ContentCatalog &catalog) {
        PPR_RETURN_ERROR_ON_FAIL(ColonyBuilding, validateFootprint(print, &catalog, grid.edge()));

        const u32 far_x = print.m_min.m_x + print.m_width;
        const u32 far_y = print.m_min.m_y + print.m_height;
        for (u32 y = print.m_min.m_y; y < far_y; ++y) {
            for (u32 x = print.m_min.m_x; x < far_x; ++x) {
                const auto cell = grid.getCell({x, y});
                PPR_RETURN_ERROR_ON_FAIL(ColonyBuilding, cell);
                if (cell->m_element != kElementVacuum) {
                    // Terrain and completed walls never become vacuum by
                    // waiting, so an occupied destination is a permanent
                    // rejection. The host acks and reports it once instead of
                    // retaining the order for an endless retry.
                    PPR_RETURN_ERROR_ON_FAIL(ColonyBuilding, std::errc::file_exists);
                }
            }
        }

        const auto overlap = actorOverlaps(registry, print);
        PPR_RETURN_ERROR_ON_FAIL(ColonyBuilding, overlap);
        if (*overlap) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyBuilding, std::errc::device_or_resource_busy);
        }

        for (const auto &[entity, errand]: registry.view<BuildErrand>()) {
            (void) entity;
            const auto &other = errand.m_print;
            if (errand.m_progress < errand.m_total and
                print.m_min.m_x < other.m_min.m_x + other.m_width and
                other.m_min.m_x < print.m_min.m_x + print.m_width and
                print.m_min.m_y < other.m_min.m_y + other.m_height and
                other.m_min.m_y < print.m_min.m_y + print.m_height) {
                PPR_RETURN_ERROR_ON_FAIL(ColonyBuilding, std::errc::device_or_resource_busy);
            }
        }
        return {};
    }

    // ------------------------------------------------------------------
    // errand advancement
    // ------------------------------------------------------------------

    std::error_code planErrands(
        sim::Registry &registry, const u32 edge, const u32 cell_budget, const ContentCatalog *const catalog,
        const std23::function_ref<bool(bool)> visit,
        const std23::function_ref<Expected<sim::Cell>(sim::GlobalCellPos)> read,
        const std23::function_ref<Expected<EErrandCell>(sim::GlobalCellPos, sim::Cell, sim::Cell)> write,
        const std23::function_ref<void(sim::Entity, u32)> save_progress) {
        Array<sim::Entity> live{};
        bool has_solid = false;

        for (const auto &[entity, errand]: registry.view<BuildErrand>()) {
            if (errand.m_total != errand.m_print.m_width * errand.m_print.m_height or
                errand.m_progress > errand.m_total) {
                PPR_RETURN_ERROR_ON_FAIL(ColonyBuilding, std::errc::invalid_argument);
            }

            if (errand.m_progress < errand.m_total) {
                PPR_RETURN_ERROR_ON_FAIL(ColonyBuilding, validateFootprint(errand.m_print, catalog, edge));
                live.push_back(entity);
                has_solid = has_solid or errand.m_print.m_solid;
            }
        }

        // Validate actor bounds before any errand writes or advances progress.
        // Actual overlap is still checked at each cell that would grow terrain.
        if (catalog != nullptr and has_solid) {
            for (const auto &[entity, agent]: registry.view<Agent>()) {
                (void) agent;
                const auto *const pose = registry.get<sim::BodyState>(entity);
                const auto *const body = registry.get<sim::BodyDefinition>(entity);
                if (not validActorBounds(pose, body)) {
                    PPR_RETURN_ERROR_ON_FAIL(ColonyBuilding, std::errc::invalid_argument);
                }
            }
        }

        std::ranges::sort(live, {}, &sim::Entity::m_index);

        u32 left = cell_budget;
        bool held = false;

        for (const sim::Entity entity: live) {
            const auto *const errand = registry.get<BuildErrand>(entity);
            if (errand == nullptr) {
                continue;
            }

            u32 step = errand->m_progress;
            while (left > 0u and step < errand->m_total) {
                if (not visit(step == errand->m_progress or step % errand->m_print.m_width == 0u)) {
                    held = true;
                    break;
                }

                const sim::GlobalCellPos pos{
                    errand->m_print.m_min.m_x + step % errand->m_print.m_width,
                    errand->m_print.m_min.m_y + step / errand->m_print.m_width};
                const auto current = read(pos);
                PPR_RETURN_ERROR_ON_FAIL(ColonyBuilding, current);

                const u16 element = errand->m_print.m_solid ? errand->m_print.m_element : kElementVacuum;
                if (current->m_element == element) {
                    // Already the target: count progress without a write so
                    // markDirty's changed-content contract is never violated.
                    ++step;
                    continue;
                }

                if (catalog != nullptr and current->m_element != kElementVacuum) {
                    const auto *const material = catalog->findMaterial(current->m_element);
                    if (material == nullptr or
                        material->m_representation != EMaterialRepresentation::terrain or
                        material->m_phase != EMaterialPhase::solid) {
                        ++step;
                        continue;
                    }

                    // Recheck live cells: a pending build cannot overwrite terrain,
                    // and demolition cannot remove protected material.
                    if (errand->m_print.m_solid or not material->m_diggable.value_or(false)) {
                        ++step;
                        continue;
                    }
                }

                const sim::Cell replacement{element, current->m_temperature};
                const auto admitted = write(pos, *current, replacement);
                PPR_RETURN_ERROR_ON_FAIL(ColonyBuilding, admitted);
                if (*admitted == EErrandCell::wait) {
                    held = true;
                    break;
                }
                if (*admitted == EErrandCell::defer_errand) {
                    break;
                }

                ++step;
                left -= *admitted == EErrandCell::changed ? 1u : 0u;
            }

            if (step != errand->m_progress) {
                save_progress(entity, step);
            }

            if (held or left == 0u) {
                break;
            }
        }

        return {};
    }

    bool reservedForErrand(sim::Registry &registry, const sim::GlobalCellPos pos) {
        for (const auto &[entity, errand]: registry.view<BuildErrand>()) {
            (void) entity;
            const auto &print = errand.m_print;
            if (errand.m_progress < errand.m_total and
                pos.m_x >= print.m_min.m_x and
                pos.m_y >= print.m_min.m_y and
                pos.m_x - print.m_min.m_x < print.m_width and
                pos.m_y - print.m_min.m_y < print.m_height) {
                return true;
            }
        }

        return false;
    }

    std::error_code advanceErrands(
        sim::ChunkGrid &grid, sim::Registry &registry, Pathfinder &finder, Array<sim::ChunkPos> &touched,
        const u32 cell_budget, const ContentCatalog *const catalog) {
        bool wrote = false;
        const auto visit = [](const bool) { return true; };
        const auto read = [&](const sim::GlobalCellPos pos) { return grid.getCell(pos); };
        const auto write = [&](const sim::GlobalCellPos pos, const sim::Cell old,
                               const sim::Cell cell) -> Expected<EErrandCell> {
            if (catalog and old.m_element == kElementVacuum and cell.m_element != kElementVacuum) {
                const auto overlap = actorOverlaps(registry, {pos, 1u, 1u, cell.m_element});
                PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyBuilding, overlap);
                if (*overlap) {
                    return EErrandCell::defer_errand;
                }
            }

            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyBuilding, grid.setCell(pos, cell));
            const auto chunk = sim::chunkOf(pos);
            grid.markDirty(chunk);
            if (not chunkListed(touched, chunk)) {
                touched.push_back(chunk);
            }

            wrote = true;
            return EErrandCell::changed;
        };
        const auto save = [&](const sim::Entity entity, const u32 progress) {
            registry.get<BuildErrand>(entity)->m_progress = progress;
        };
        PPR_RETURN_ERROR_ON_FAIL(
            ColonyBuilding, planErrands(registry, grid.edge(), cell_budget, catalog, visit, read, write, save));

        if (wrote) {
            finder = Pathfinder{};
        }
        return {};
    }

    // ------------------------------------------------------------------
    // live errand count
    // ------------------------------------------------------------------

    u32 liveErrandCount(sim::Registry &registry) {
        u32 live = 0u;
        for (const auto &[entity, errand]: registry.view<BuildErrand>()) {
            (void) entity;
            if (errand.m_progress < errand.m_total) {
                ++live;
            }
        }
        return live;
    }
}
