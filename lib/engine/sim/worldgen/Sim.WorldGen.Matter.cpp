module;
#include "pP/Macros.h"
module engine.sim;

import :worldgen.matter;
import engine.math;
import engine.core;
import std;

namespace pP::sim {
    using pP::make_error_code;
    PPR_DEFINE_LOG_CATEGORY(WorldMatter, info, none)

    // ------------------------------------------------------------------
    // matter helpers
    // ------------------------------------------------------------------

    namespace {
        struct Point {
            double m_x{}, m_y{};
        };

        struct Polygon {
            std::array<Point, 8u> m_points{};
            u32 m_size{};
        };

        [[nodiscard]] double coordinate(const Point point, const bool vertical) noexcept {
            return vertical ? point.m_y : point.m_x;
        }

        [[nodiscard]] Polygon clip(
            const Polygon &input, const bool vertical, const double boundary, const bool keep_greater) noexcept {
            Polygon output;
            if (input.m_size == 0u) {
                return output;
            }

            Point previous = input.m_points[input.m_size - 1u];
            const auto inside = [&](const Point point) {
                return keep_greater ? coordinate(point, vertical) >= boundary : coordinate(point, vertical) <= boundary;
            };

            bool previous_inside = inside(previous);
            for (u32 i = 0u; i < input.m_size; ++i) {
                const Point current = input.m_points[i];
                const bool current_inside = inside(current);
                if (previous_inside != current_inside) {
                    const double t = (boundary - coordinate(previous, vertical)) /
                                     (coordinate(current, vertical) - coordinate(previous, vertical));
                    PPR_ASSERT(output.m_size < output.m_points.size());
                    output.m_points[output.m_size++] = {
                        previous.m_x + t * (current.m_x - previous.m_x),
                        previous.m_y + t * (current.m_y - previous.m_y)};
                }

                if (current_inside) {
                    PPR_ASSERT(output.m_size < output.m_points.size());
                    output.m_points[output.m_size++] = current;
                }

                previous = current;
                previous_inside = current_inside;
            }
            return output;
        }

        [[nodiscard]] double area(const Polygon &polygon) noexcept {
            double twice = 0.0;
            for (u32 i = 0u; i < polygon.m_size; ++i) {
                const auto a = polygon.m_points[i], b = polygon.m_points[(i + 1u) % polygon.m_size];
                twice += a.m_x * b.m_y - a.m_y * b.m_x;
            }
            return std::abs(twice) * 0.5;
        }

        struct QuarterAreas {
            std::array<double, 8> m_terms{};
            u32 m_count{};
        };

        [[nodiscard]] Polygon clippedQuarter(
            const math::ContourTriangle triangle, const i32 dx, const i32 dy) noexcept {
            const auto points = math::contourPoints();
            Polygon polygon;
            for (const u32 index: {triangle.m_a, triangle.m_b, triangle.m_c}) {
                const auto point = points[index];
                polygon.m_points[polygon.m_size++] = {dx + point.m_x32 / 32.0, dy + point.m_y32 / 32.0};
            }

            polygon = clip(polygon, false, -0.5, true);
            polygon = clip(polygon, false, 0.5, false);
            polygon = clip(polygon, true, -0.5, true);
            return clip(polygon, true, 0.5, false);
        }

        // A native cell overlaps four dual quadrants. Keep the triangle
        // contributions in order: summing each quadrant first regroups adds
        // with non-dyadic intersections and changes the saved volume bits.
        [[nodiscard]] auto makeQuarterAreas() noexcept {
            std::array<std::array<QuarterAreas, 4>, 16> table{};
            for (u32 mask = 0u; mask < table.size(); ++mask) {
                const auto triangles = math::contourTriangles(math::contourCase(mask));
                for (u32 quarter = 0u; quarter < table[mask].size(); ++quarter) {
                    const i32 dx = static_cast<i32>(quarter % 2u) - 1;
                    const i32 dy = static_cast<i32>(quarter / 2u) - 1;
                    auto &entry = table[mask][quarter];
                    for (const auto triangle: triangles) {
                        const double contribution = area(clippedQuarter(triangle, dx, dy));
                        if (contribution != 0.0) {
                            PPR_ASSERT(entry.m_count < entry.m_terms.size());
                            entry.m_terms[entry.m_count++] = contribution;
                        }
                    }
                }
            }

            return table;
        }

        // ------------------------------------------------------------------
        // pocket search and emission
        // ------------------------------------------------------------------

        [[nodiscard]] std::error_code canceled(const SharedContext &context) noexcept {
            return context != nullptr ? context->error() : std::error_code{};
        }

        [[nodiscard]] bool testBit(const Array<u64> &bits, const u32 index) noexcept {
            return (bits[index / 64u] & (1ull << (index % 64u))) != 0u;
        }

        void setBit(Array<u64> &bits, const u32 index) noexcept {
            bits[index / 64u] |= 1ull << (index % 64u);
        }

        [[nodiscard]] Expected<Array<u32>> component(
            GenerationAreaSampler &sampler, const GenerationBounds bounds, const GlobalCellPos seed,
            InitialMatter &result, const SharedContext &context, const u64 assigned_bytes,
            u64 *const known_scratch_peak) {
            const auto width = static_cast<u32>(bounds.m_max_x - bounds.m_min_x);
            const auto height = static_cast<u32>(bounds.m_max_y - bounds.m_min_y);
            Array<u64> visited((width * height + 63u) / 64u, 0ull);
            const auto local = [&](const i32 x, const i32 y) {
                return static_cast<u32>(y - bounds.m_min_y) * width + static_cast<u32>(x - bounds.m_min_x);
            };

            if (sampler.solid(static_cast<i32>(seed.m_x), static_cast<i32>(seed.m_y))) {
                PPR_RETURN_UNEXPECTED_ON_FAIL(WorldMatter, make_error_code(EGenerationErrc::matter_anchor_solid));
            }

            Array<u32> queue;
            const auto append = [&](const i32 x, const i32 y) -> std::error_code {
                if (queue.size() >= kMaxMatterComponentCells) {
                    PPR_RETURN_ERROR_ON_FAIL(WorldMatter, make_error_code(EGenerationErrc::matter_component_limit));
                }
                if (result.m_searched_cells >= kMaxMatterSearchCells) {
                    PPR_RETURN_ERROR_ON_FAIL(WorldMatter, make_error_code(EGenerationErrc::matter_search_limit));
                }

                setBit(visited, local(x, y));

                queue.push_back(static_cast<u32>(y) * kWorldEdge + static_cast<u32>(x));
                ++result.m_searched_cells;
                return {};
            };

            PPR_RETURN_UNEXPECTED_ON_FAIL(WorldMatter, append(static_cast<i32>(seed.m_x), static_cast<i32>(seed.m_y)));

            for (std::size_t q = 0u; q < queue.size(); ++q) {
                PPR_RETURN_UNEXPECTED_ON_FAIL(WorldMatter, canceled(context));
                const auto x = static_cast<i32>(queue[q] % kWorldEdge), y = static_cast<i32>(queue[q] / kWorldEdge);
                // Shared midpoint contours join every adjacent empty sample.
                // In cases 5/10 the SOLIDS are disconnected, so the two empty
                // diagonal samples also share a positive-width opening. Other
                // diagonal empty pairs have an empty orthogonal intermediary.
                // Thus eight-neighbour sample connectivity matches the empty
                // complement of all sixteen contour cases. At the reservation
                // boundary, solid outside samples put the contour on or inside
                // its half-cell boundary; an adjacent outside empty sample leaks.
                for (i32 dy = -1; dy <= 1; ++dy) {
                    for (i32 dx = -1; dx <= 1; ++dx) {
                        if ((dx == 0 and dy == 0) or sampler.solid(x + dx, y + dy)) {
                            continue;
                        }
                        const i32 nx = x + dx, ny = y + dy;
                        if (nx < bounds.m_min_x or
                            ny < bounds.m_min_y or
                            nx >= bounds.m_max_x or
                            ny >= bounds.m_max_y) {
                            PPR_RETURN_UNEXPECTED_ON_FAIL(
                                WorldMatter, make_error_code(EGenerationErrc::matter_not_sealed));
                        }
                        if (not testBit(visited, local(nx, ny))) {
                            PPR_RETURN_UNEXPECTED_ON_FAIL(WorldMatter, append(nx, ny));
                        }
                    }
                }
            }
            result.m_largest_component = std::max(result.m_largest_component, static_cast<u32>(queue.size()));
            std::ranges::sort(queue);

            if (known_scratch_peak != nullptr) {
                *known_scratch_peak = std::max(
                    *known_scratch_peak,
                    assigned_bytes + visited.capacity() * sizeof(u64) + queue.capacity() * sizeof(u32));
            }
            return queue;
        }

        [[nodiscard]] std::error_code emit(
            const GenerationPlan &plan, const GenerationRule &rule, const GenerationFill &fill,
            const GenerationInstance &instance, const std::span<const u32> cells, GenerationAreaSampler &sampler,
            Array<u64> &assigned, InitialMatter &result, const SharedContext &context) {
            const double scale = 1.0 / plan.recipe().m_cell_size_m;
            InitialMatterRegion region{
                .m_identity = generationStreamSeed(plan.seed(), rule.m_key, instance.m_ordinal),
                .m_material = fill.m_material,
                .m_temperature_k = fill.m_temperature_k,
                .m_bulk_density_kg_m3 = fill.m_bulk_density_kg_m3,
                .m_spans = {}};
            const std::optional<i64> boundary =
                fill.m_fill_height_m
                    ? std::optional<
                          i64>{static_cast<i64>(instance.m_origin_y) + static_cast<i64>(std::round(*fill.m_fill_height_m * scale))}
                    : std::nullopt;
            if (boundary) {
                region.m_fill_height_m = static_cast<double>(*boundary) / scale;
            }

            for (const u32 index: cells) {
                PPR_RETURN_ERROR_ON_FAIL(WorldMatter, canceled(context));

                if (testBit(assigned, index)) {
                    continue;
                }

                const GlobalCellPos cell{index % kWorldEdge, index / kWorldEdge};
                if (boundary and cell.m_y >= *boundary) {
                    continue;
                }

                // Integer boundaries select whole nominal cells; contour
                // intrusion still clips their eligible volume exactly.
                const auto cell_area = sampler.emptyArea(cell, plan.recipe().m_cell_size_m);
                PPR_RETURN_ERROR_ON_FAIL(WorldMatter, cell_area);
                if (*cell_area == 0.0) {
                    continue;
                }

                const bool extend = not region.m_spans.empty() and
                                    region.m_spans.back().m_y == cell.m_y and
                                    region.m_spans.back().m_end_x == cell.m_x;
                if (extend) {
                    ++region.m_spans.back().m_end_x;
                } else {
                    if (result.m_span_count >= kMaxInitialMatterSpans) {
                        PPR_RETURN_ERROR_ON_FAIL(WorldMatter, make_error_code(EGenerationErrc::matter_span_limit));
                    }

                    region.m_spans.push_back({cell.m_y, cell.m_x, cell.m_x + 1u});
                    ++result.m_span_count;
                }

                setBit(assigned, index);
                region.m_volume_m3 += *cell_area * plan.recipe().m_reference_thickness_m;
            }

            if (region.m_spans.empty()) {
                return {};
            } // Expected absence after explicit fill precedence.

            if (result.m_regions.size() >= kMaxInitialMatterRegions) {
                PPR_RETURN_ERROR_ON_FAIL(WorldMatter, make_error_code(EGenerationErrc::matter_region_limit));
            }

            if (std::ranges::any_of(
                    result.m_regions, [&](const auto &prior) { return prior.m_identity == region.m_identity; })) {
                PPR_RETURN_ERROR_ON_FAIL(WorldMatter, std::errc::invalid_argument);
            }

            region.m_mass_kg = region.m_volume_m3 * region.m_bulk_density_kg_m3;
            if (not std::isfinite(region.m_mass_kg) or not std::isfinite(region.m_volume_m3)) {
                PPR_RETURN_ERROR_ON_FAIL(WorldMatter, std::errc::result_out_of_range);
            }

            result.m_regions.push_back(std::move(region));
            return {};
        }
    }

    // ------------------------------------------------------------------
    // cached free-area sampling
    // ------------------------------------------------------------------

    GenerationAreaSampler::GenerationAreaSampler(const ChunkGrid &grid) noexcept : m_grid(grid) {
    }

    const Cell *GenerationAreaSampler::chunk_(const u32 x, const u32 y) noexcept {
        const u32 chunk_y = y / kChunkEdge;
        auto &row = m_rows[chunk_y % m_rows.size()];
        if (row.m_chunk_y_plus_one != chunk_y + 1u) {
            row.m_chunk_y_plus_one = chunk_y + 1u;
            row.m_fetched = 0u;
        }

        const u32 chunk_x = x / kChunkEdge;
        const u32 bit = 1u << chunk_x;
        if ((row.m_fetched & bit) == 0u) {
            const auto payload = m_grid.residentCells({chunk_x, chunk_y});
            row.m_payloads[chunk_x] = payload ? payload->data() : nullptr;
            row.m_fetched |= bit;
        }

        return row.m_payloads[chunk_x];
    }

    bool GenerationAreaSampler::solid(const i32 x, const i32 y) noexcept {
        const auto ux = static_cast<u32>(x);
        const auto uy = static_cast<u32>(y);
        const u32 extent = m_grid.edge();
        if (ux >= extent or uy >= extent) {
            return true;
        }

        const Cell *const cells = chunk_(ux, uy);
        return cells != nullptr and cells[(uy % kChunkEdge) * kChunkEdge + ux % kChunkEdge].m_element != 0u;
    }

    u32 GenerationAreaSampler::neighbourhood_(const GlobalCellPos cell) noexcept {
        const u32 local_x = cell.m_x % kChunkEdge;
        const u32 local_y = cell.m_y % kChunkEdge;
        u32 samples = 0u;
        if (local_x > 0u and local_x + 1u < kChunkEdge and local_y > 0u and local_y + 1u < kChunkEdge) {
            const Cell *const cells = chunk_(cell.m_x, cell.m_y);
            if (cells == nullptr) {
                return 0u;
            }

            const Cell *const first = cells + (local_y - 1u) * kChunkEdge + local_x - 1u;
            for (u32 row = 0u; row < 3u; ++row) {
                const Cell *const source = first + row * kChunkEdge;
                const u32 left = source[0].m_element != 0u;
                const u32 middle = source[1].m_element != 0u;
                const u32 right = source[2].m_element != 0u;
                samples |= (left | (middle << 1u) | (right << 2u)) << (3u * row);
            }

            return samples;
        }

        const i32 x = static_cast<i32>(cell.m_x) - 1;
        const i32 y = static_cast<i32>(cell.m_y) - 1;
        for (u32 index = 0u; index < 9u; ++index) {
            const u32 occupied = solid(x + static_cast<i32>(index % 3u), y + static_cast<i32>(index / 3u));
            samples |= occupied << index;
        }

        return samples;
    }

    double GenerationAreaSampler::emptyArea_(
        const GlobalCellPos cell, const double scale, const std::optional<double> fill_height) noexcept {
        double fine_height = 0.0;
        if (fill_height) {
            fine_height = *fill_height * scale;
            const double lattice = std::round(fine_height);
            if (*fill_height == lattice / scale) {
                fine_height = lattice;
            }
        }

        const double top = fill_height ? std::clamp(fine_height - (cell.m_y + 0.5), -0.5, 0.5) : 0.5;
        if (top == -0.5) {
            return 0.0;
        }

        const u32 samples = neighbourhood_(cell);
        const double strip_area = top + 0.5;
        if (samples == 0u) {
            return strip_area / scale / scale;
        }
        if (samples == 511u) {
            return 0.0;
        }

        static const auto areas = makeQuarterAreas();
        const auto sample = [samples](const i32 x, const i32 y) { return ((samples >> (3 * y + x)) & 1u) != 0u; };
        double occupied = 0.0;
        double submerged = 0.0;
        for (u32 quarter = 0u; quarter < 4u; ++quarter) {
            const i32 x = static_cast<i32>(quarter % 2u);
            const i32 y = static_cast<i32>(quarter / 2u);
            const u32 mask = math::contourMask(x, y, sample);
            const auto &entry = areas[mask][quarter];
            for (u32 i = 0u; i < entry.m_count; ++i) {
                occupied += entry.m_terms[i];
            }

            const double quarter_top = y * 0.5;
            if (top >= 0.5 or top <= quarter_top - 0.5) {
                continue;
            }
            if (top >= quarter_top) {
                for (u32 i = 0u; i < entry.m_count; ++i) {
                    submerged += entry.m_terms[i];
                }
            } else {
                for (const auto triangle: math::contourTriangles(math::contourCase(mask))) {
                    submerged += area(clip(clippedQuarter(triangle, x - 1, y - 1), true, top, false));
                }
            }
        }

        const double whole_free = std::clamp(1.0 - occupied, 0.0, 1.0);
        if (top == 0.5) {
            return whole_free / scale / scale;
        }

        // A clipped strip cannot contain more free area than the whole cell.
        const double free_below_fill = std::clamp(strip_area - submerged, 0.0, std::min(strip_area, whole_free));
        return free_below_fill / scale / scale;
    }

    Expected<double> GenerationAreaSampler::emptyArea(
        const GlobalCellPos cell, const double cell_size_m, const std::optional<double> fill_height_m) {
        if (not m_grid.contains(cell) or
            not std::isfinite(cell_size_m) or
            cell_size_m <= 0.0 or
            not std::isfinite(cell_size_m * cell_size_m) or
            cell_size_m * cell_size_m == 0.0 or
            not std::isfinite(1.0 / cell_size_m) or
            (fill_height_m and (not std::isfinite(*fill_height_m) or
                                   *fill_height_m < 0.0 or
                                   *fill_height_m > m_grid.edge() * cell_size_m))) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(WorldMatter, std::errc::invalid_argument);
        }

        const double result = emptyArea_(cell, 1.0 / cell_size_m, fill_height_m);
        if (not std::isfinite(result)) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(WorldMatter, std::errc::result_out_of_range);
        }

        return result;
    }

    Expected<double> generationEmptyArea(
        const ChunkGrid &grid, const GlobalCellPos cell, const double cell_size_m,
        const std::optional<double> fill_height_m) {
        GenerationAreaSampler sampler{grid};
        return sampler.emptyArea(cell, cell_size_m, fill_height_m);
    }

    // ------------------------------------------------------------------
    // initial matter resolution
    // ------------------------------------------------------------------

    Expected<InitialMatter> resolveInitialMatter(
        const GenerationPlan &plan, const GenerationGeometry &geometry, const ChunkGrid &grid,
        const SharedContext &context, u64 *const known_scratch_peak) {
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldMatter, canceled(context));
        InitialMatter result;
        const auto &recipe = plan.recipe();
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            WorldMatter,
            grid.edge() == recipe.m_world_edge ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

        Array<u64> assigned(kWorldEdge * kWorldEdge / 64u, 0ull);
        GenerationAreaSampler sampler{grid};
        if (known_scratch_peak != nullptr) {
            *known_scratch_peak = std::max(*known_scratch_peak, assigned.capacity() * sizeof(u64));
        }

        // Non-gas rules resolve their authored precedence first. Gas is the
        // remainder of those assignments, retaining authored order among gases.
        for (const bool gas: {false, true}) {
            for (const auto &rule: recipe.m_rules) {
                const auto *const fill = std::get_if<GenerationFill>(&rule.m_parameters);
                if (fill == nullptr or fill->m_gas != gas) {
                    continue;
                }

                for (const auto &instance: geometry.m_instances) {
                    PPR_RETURN_UNEXPECTED_ON_FAIL(WorldMatter, canceled(context));

                    if (instance.m_rule != fill->m_placement_rule) {
                        continue;
                    }
                    if (instance.m_feature >= recipe.m_features.size()) {
                        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldMatter, std::errc::invalid_argument);
                    }
                    const auto &feature = recipe.m_features[instance.m_feature];
                    if (fill->m_marker >= feature.m_markers.size()) {
                        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldMatter, std::errc::invalid_argument);
                    }

                    const auto &local = feature.m_bounds;
                    const i64 left = static_cast<i64>(instance.m_origin_x) + local.m_min_x;
                    const i64 bottom = static_cast<i64>(instance.m_origin_y) + local.m_min_y;
                    const i64 right = static_cast<i64>(instance.m_origin_x) + local.m_max_x;
                    const i64 top = static_cast<i64>(instance.m_origin_y) + local.m_max_y;
                    if (left < 0 or bottom < 0 or right > recipe.m_world_edge or top > recipe.m_world_edge) {
                        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldMatter, std::errc::invalid_argument);
                    }

                    const auto &marker = feature.m_markers[fill->m_marker];
                    const i32 marker_x = instance.m_reflected ? local.m_min_x + local.m_max_x - marker.m_x - 1
                                                              : marker.m_x;
                    const GlobalCellPos seed{
                        static_cast<u32>(instance.m_origin_x + marker_x),
                        static_cast<u32>(instance.m_origin_y + marker.m_y)};

                    auto cells = component(
                        sampler,
                        {static_cast<i32>(left), static_cast<i32>(bottom), static_cast<i32>(right),
                            static_cast<i32>(top)},
                        seed, result, context, assigned.capacity() * sizeof(u64), known_scratch_peak);

                    PPR_RETURN_UNEXPECTED_ON_FAIL(WorldMatter, cells);
                    PPR_RETURN_UNEXPECTED_ON_FAIL(
                        WorldMatter, emit(plan, rule, *fill, instance, *cells, sampler, assigned, result, context));
                }
            }
        }
        return result;
    }
}
