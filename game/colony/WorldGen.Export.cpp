module;
#include "pP/Macros.h"
module game.colony.worldgen;
import std;

namespace pP::colony {
    // ------------------------------------------------------------------
    // world export
    // ------------------------------------------------------------------

    PPR_DEFINE_LOG_CATEGORY(WorldExport, info, none)
    namespace {
        constexpr u32 kPreviewEdge = 1024u;
        using Color = std::array<double, 3u>;
        Color rgb(const u32 rgba) noexcept {
            return {
                static_cast<double>((rgba >> 24u) & 255u), static_cast<double>((rgba >> 16u) & 255u),
                static_cast<double>((rgba >> 8u) & 255u)};
        }
        Color temperatureColor(const double kelvin) noexcept {
            const double value = std::clamp((kelvin - 200.0) / 800.0, 0.0, 1.0);
            return {255.0 * value, 255.0 * (1.0 - std::abs(2.0 * value - 1.0)), 255.0 * (1.0 - value)};
        }
        void add(Color &target, const Color &value, const double weight = 1.0) noexcept {
            for (u32 channel = 0u; channel < 3u; ++channel) {
                target[channel] += value[channel] * weight;
            }
        }
        std::error_code matterRow(
            const ContentCatalog &catalog, const sim::GeneratedWorld &world, sim::GenerationAreaSampler &sampler,
            const u32 y, Array<Color> &row) {
            std::ranges::fill(row, Color{});

            for (const auto &region: world.m_matter.m_regions) {
                const auto *const material = catalog.findMaterial(region.m_material);
                PPR_RETURN_ERROR_ON_FAIL(
                    WorldExport, material ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
                auto span = std::ranges::lower_bound(region.m_spans, y, {}, &sim::InitialMatterSpan::m_y);
                for (; span != region.m_spans.end() and span->m_y == y; ++span) {
                    for (u32 x = span->m_begin_x; x < span->m_end_x; ++x) {
                        const auto area = sampler.emptyArea({x, y}, kFineCellMetres, region.m_fill_height_m);
                        PPR_RETURN_ERROR_ON_FAIL(WorldExport, area);
                        add(row[x], rgb(material->m_color_rgba), *area / (kFineCellMetres * kFineCellMetres));
                    }
                }
            }
            return {};
        }

        void appendGeometryReport(
            std::string &result, const ContentCatalog &catalog, const sim::GeneratedWorld &world,
            const WorldDescriptor &descriptor) {
            const auto &recipe = world.m_plan.recipe();
            const auto &geometry = world.m_geometry;
            const auto *const profile = catalog.findWorld(descriptor.m_profile);

            struct PlacementCount {
                u32 m_placed{}, m_omitted{};
            };
            Array<PlacementCount> placements(recipe.m_rules.size());
            for (const auto &instance: geometry.m_instances) {
                if (instance.m_rule != sim::kGenerationStartRule) {
                    ++placements[instance.m_rule].m_placed;
                }
            }

            for (const u32 rule: geometry.m_omitted_instances) {
                ++placements[rule].m_omitted;
            }

            Array<u32> sites(recipe.m_biomes.size(), 0u);
            for (const auto &site: world.m_layout.sites()) {
                ++sites[site.m_biome];
            }

            u32 backbone_segments{};
            double backbone_length_m{};
            for (const auto &segment: geometry.m_segments) {
                if (std::holds_alternative<sim::GenerationConnection>(recipe.m_rules[segment.m_rule].m_parameters)) {
                    ++backbone_segments;
                    backbone_length_m += std::hypot(segment.m_x1_m - segment.m_x0_m, segment.m_y1_m - segment.m_y0_m);
                }
            }

            result += std::format(
                "\"backbone_segments\":{},\"backbone_length_m\":{},\n\"feature_rules\":[", backbone_segments,
                backbone_length_m);
            bool first = true;
            for (std::size_t i = 0u; i < recipe.m_rules.size(); ++i) {
                const auto *const placement = std::get_if<sim::GenerationPlacement>(&recipe.m_rules[i].m_parameters);
                if (placement == nullptr) {
                    continue;
                }

                const auto name = profile != nullptr and i < profile->m_rule_keys.size()
                                      ? profile->m_rule_keys[i]
                                      : std::format("{:016x}", recipe.m_rules[i].m_key);
                const auto &bounds = recipe.m_features[placement->m_feature].m_bounds;
                const double width_m = (bounds.m_max_x - bounds.m_min_x) * recipe.m_cell_size_m;
                const double height_m = (bounds.m_max_y - bounds.m_min_y) * recipe.m_cell_size_m;
                const auto biome = placement->m_biome < catalog.biomes().size()
                                       ? std::string_view{catalog.biomes()[placement->m_biome].m_key}
                                       : std::string_view{};
                result += std::format(
                    "{}{{\"key\":\"{}\",\"min_count\":{},\"max_count\":{},\"placed\":{},\"omitted\":{},"
                    "\"biome\":\"{}\",\"biome_sites\":{},\"width_m\":{},\"height_m\":{},\"spacing_m\":{}}}",
                    first ? "" : ",", name, placement->m_min_count, placement->m_max_count, placements[i].m_placed,
                    placements[i].m_omitted, biome, sites[placement->m_biome], width_m, height_m,
                    placement->m_spacing_m);
                first = false;
            }

            result += "],\n";
        }

        std::string report(
            const ContentCatalog &catalog, const sim::GeneratedWorld &world, const WorldDescriptor &descriptor) {
            std::string result = std::format(
                "{{\n\"schema_version\":1,\"profile\":\"{}\",\"seed_hex\":\"{:016x}\",\"content_fingerprint\":\"{:016x}\","
                "\"generator_version\":{},\"world_edge\":{},\"cells_per_metre\":{},\"cells_per_tile\":{},\"reference_thickness_m\":{},"
                "\"terrain_checksum\":\"{:016x}\",\"output_checksum\":\"{:016x}\",\"grid_payload_bytes\":{},"
                "\"preview_edge\":{},\"temperature_min_k\":200,\"temperature_max_k\":1000,\"initial_matter_is_unsimulated_baseline\":true,"
                "\"site_count\":{},\"feature_count\":{},\"segment_count\":{},\"blob_count\":{},\"omitted_count\":{},\"worst_placement_attempts\":{},\n\"phase_seconds\":[",
                descriptor.m_profile, descriptor.m_seed, descriptor.m_content_fingerprint,
                descriptor.m_generator_version, descriptor.m_world_edge, descriptor.m_metric.m_cells_per_metre,
                descriptor.m_metric.m_cells_per_tile, descriptor.m_metric.m_reference_thickness_m,
                world.m_report.m_terrain_checksum, world.m_report.m_output_checksum,
                world.m_report.m_grid_payload_bytes, kPreviewEdge, world.m_layout.sites().size(),
                world.m_geometry.m_instances.size(), world.m_geometry.m_segments.size(),
                world.m_geometry.m_blobs.size(), world.m_geometry.m_omitted_instances.size(),
                world.m_geometry.m_worst_placement_attempts);

            for (u32 phase = 0u; phase < world.m_report.m_phase_times.size(); ++phase) {
                result += std::format("{}{:.9f}", phase ? "," : "", time::seconds(world.m_report.m_phase_times[phase]));
            }

            result += std::format(
                "],\n\"memory_accounting_available\":{},\"retained_known_payload_bytes\":{},\"known_phase_scratch_bytes\":[",
                world.m_report.m_retained_known_payload_bytes != 0u, world.m_report.m_retained_known_payload_bytes);

            for (u32 phase = 0u; phase < world.m_report.m_known_phase_scratch_bytes.size(); ++phase) {
                result += std::format("{}{}", phase ? "," : "", world.m_report.m_known_phase_scratch_bytes[phase]);
            }

            result +=
                "],\n\"memory_scope\":\"Known vector payload capacities and inline spatial heads; raster chunk buffers use a live-task requested-payload bound. Excludes allocator/reallocation overhead, opaque noise/task allocations and stacks. Not process peak memory.\",\n";

            appendGeometryReport(result, catalog, world, descriptor);
            result += "\"materials\":[";

            bool first = true;

            for (const auto count: world.m_report.m_material_counts) {
                const auto *const material = catalog.findMaterial(count.m_material);
                result += std::format(
                    "{}{{\"id\":{},\"key\":\"{}\",\"cells\":{}}}", first ? "" : ",", count.m_material,
                    material ? material->m_key : "vacuum", count.m_cells);
                first = false;
            }

            result += "],\n\"biomes\":[";
            first = true;

            for (const auto &biome: catalog.biomes()) {
                const auto color = rgb(biome.m_preview_color_rgba);
                result += std::format(
                    "{}{{\"key\":\"{}\",\"rgb\":[{},{},{}]}}", first ? "" : ",", biome.m_key,
                    static_cast<u32>(color[0u]), static_cast<u32>(color[1u]), static_cast<u32>(color[2u]));
                first = false;
            }

            result += "],\n\"initial_matter\":[";
            first = true;

            for (const auto &region: world.m_matter.m_regions) {
                result += std::format(
                    "{}{{\"identity\":\"{:016x}\",\"material\":{},\"temperature_k\":{},\"bulk_density_kg_m3\":{},"
                    "\"volume_m3\":{},\"mass_kg\":{},\"fill_height_m\":{},\"span_count\":{}}}",
                    first ? "" : ",", region.m_identity, region.m_material, region.m_temperature_k,
                    region.m_bulk_density_kg_m3, region.m_volume_m3, region.m_mass_kg,
                    region.m_fill_height_m ? std::format("{}", *region.m_fill_height_m) : "null",
                    region.m_spans.size());
                first = false;
            }

            result += "]\n}\n";
            return result;
        }
        std::error_code writeText(const std::filesystem::path &path, const std::string &text) {
            std::ofstream file{path, std::ios::binary | std::ios::trunc};
            PPR_RETURN_ERROR_ON_FAIL(WorldExport, file ? std::error_code{} : std::make_error_code(std::errc::io_error));
            file.write(text.data(), static_cast<std::streamsize>(text.size()));
            file.close();
            PPR_RETURN_ERROR_ON_FAIL(WorldExport, file ? std::error_code{} : std::make_error_code(std::errc::io_error));
            return {};
        }
    }

    // ------------------------------------------------------------------
    // region image export
    // ------------------------------------------------------------------

    std::error_code exportWorldgenRegionImages(
        const ContentCatalog &catalog, const sim::ChunkGrid &grid, const sim::GenerationCellBounds bounds,
        const u32 biome_index, const std::filesystem::path &directory, const IContext *const context) {
        if (bounds.m_left >= bounds.m_right or
            bounds.m_bottom >= bounds.m_top or
            bounds.m_right > grid.edge() or
            bounds.m_top > grid.edge() or
            biome_index >= catalog.biomes().size()) {
            PPR_RETURN_ERROR_ON_FAIL(WorldExport, std::errc::invalid_argument);
        }

        const u32 width = bounds.m_right - bounds.m_left, height = bounds.m_top - bounds.m_bottom;
        constexpr std::array<std::string_view, 3u> names{"material.ppm", "biome.ppm", "temperature.ppm"};
        std::array<std::ofstream, 3u> files;
        for (u32 mode = 0u; mode < files.size(); ++mode) {
            files[mode].open(directory / names[mode], std::ios::binary | std::ios::trunc);
            PPR_RETURN_ERROR_ON_FAIL(
                WorldExport, files[mode] ? std::error_code{} : std::make_error_code(std::errc::io_error));
            files[mode] << "P6\n" << width << ' ' << height << "\n255\n";
        }

        std::array<Array<u8>, 3u> rows;
        for (auto &row: rows) {
            row.resize(width * 3u);
        }

        const auto biome_color = rgb(catalog.biomes()[biome_index].m_preview_color_rgba);

        for (u32 image_y = 0u; image_y < height; ++image_y) {
            PPR_RETURN_ERROR_ON_FAIL(WorldExport, context ? context->error() : std::error_code{});
            const u32 y = bounds.m_top - 1u - image_y;
            for (u32 image_x = 0u; image_x < width; ++image_x) {
                const u32 x = bounds.m_left + image_x;
                if (not grid.residentCells(sim::chunkOf({x, y}))) {
                    PPR_RETURN_ERROR_ON_FAIL(WorldExport, std::errc::invalid_argument);
                }
                const auto cell = grid.getCell({x, y});
                PPR_RETURN_ERROR_ON_FAIL(WorldExport, cell);
                const auto *const material = catalog.findMaterial(cell->m_element);
                if (cell->m_element != 0u and material == nullptr) {
                    PPR_RETURN_ERROR_ON_FAIL(WorldExport, std::errc::invalid_argument);
                }
                const std::array colors{
                    material ? rgb(material->m_color_rgba) : Color{}, biome_color,
                    cell->m_element != 0u ? temperatureColor(static_cast<double>(cell->m_temperature)) : Color{}};
                for (u32 mode = 0u; mode < files.size(); ++mode) {
                    for (u32 channel = 0u; channel < 3u; ++channel) {
                        rows[mode][image_x * 3u + channel] = static_cast<u8>(
                            std::clamp(std::lround(colors[mode][channel]), 0l, 255l));
                    }
                }
            }
            for (u32 mode = 0u; mode < files.size(); ++mode) {
                files[mode].write(
                    reinterpret_cast<const char *>(rows[mode].data()), static_cast<std::streamsize>(rows[mode].size()));
                PPR_RETURN_ERROR_ON_FAIL(
                    WorldExport, files[mode] ? std::error_code{} : std::make_error_code(std::errc::io_error));
            }
        }

        for (auto &file: files) {
            file.close();
            PPR_RETURN_ERROR_ON_FAIL(WorldExport, file ? std::error_code{} : std::make_error_code(std::errc::io_error));
        }
        return {};
    }

    // ------------------------------------------------------------------
    // world diagnostics export
    // ------------------------------------------------------------------

    std::error_code exportWorldDiagnostics(
        const ContentCatalog &catalog, const sim::GeneratedWorld &world, const WorldDescriptor &descriptor,
        const std::filesystem::path &directory, const IContext *const context) {
        PPR_RETURN_ERROR_ON_FAIL(WorldExport, context ? context->error() : std::error_code{});
        PPR_RETURN_ERROR_ON_FAIL(WorldExport, validateWorldMetric(descriptor.m_metric));
        const u32 world_edge = world.m_grid.edge();
        PPR_RETURN_ERROR_ON_FAIL(
            WorldExport, descriptor.m_world_edge == world_edge and world.m_plan.recipe().m_world_edge == world_edge
                             ? std::error_code{}
                             : std::make_error_code(std::errc::invalid_argument));
        const u32 samples_per_edge = world_edge / kPreviewEdge;
        const auto machine_report = report(catalog, world, descriptor);
        PPR_RETURN_ERROR_ON_FAIL(
            WorldExport, machine_report.size() <= 1024u * 1024u ? std::error_code{}
                                                                : std::make_error_code(std::errc::value_too_large));
        std::error_code error;
        std::filesystem::create_directories(directory, error);
        PPR_RETURN_ERROR_ON_FAIL(WorldExport, error);

        constexpr std::array<std::string_view, 4u> names{
            "material.ppm", "biome.ppm", "temperature.ppm", "initial-matter.ppm"};
        std::array<std::ofstream, 4u> files;
        for (u32 mode = 0u; mode < files.size(); ++mode) {
            files[mode].open(directory / names[mode], std::ios::binary | std::ios::trunc);
            PPR_RETURN_ERROR_ON_FAIL(
                WorldExport, files[mode] ? std::error_code{} : std::make_error_code(std::errc::io_error));
            files[mode] << "P6\n" << kPreviewEdge << ' ' << kPreviewEdge << "\n255\n";
        }

        Array<Color> material_colors(65536u);
        for (const auto &material: catalog.materials()) {
            material_colors[material.m_numeric_id] = rgb(material.m_color_rgba);
        }
        Array<Color> matter_row(world_edge);
        sim::GenerationAreaSampler sampler{world.m_grid};
        std::array<Array<Color>, 4u> rows;
        for (auto &row: rows) {
            row.resize(kPreviewEdge);
        }
        Array<u8> bytes(kPreviewEdge * 3u);

        for (u32 image_y = 0u; image_y < kPreviewEdge; ++image_y) {
            PPR_RETURN_ERROR_ON_FAIL(WorldExport, context ? context->error() : std::error_code{});
            for (auto &row: rows) {
                std::ranges::fill(row, Color{});
            }
            for (u32 dy = 0u; dy < samples_per_edge; ++dy) {
                const u32 y = world_edge - 1u - (image_y * samples_per_edge + dy);
                PPR_RETURN_ERROR_ON_FAIL(WorldExport, matterRow(catalog, world, sampler, y, matter_row));
                for (u32 x = 0u; x < world_edge; ++x) {
                    const u32 pixel = x / samples_per_edge;
                    const auto cell = world.m_grid.getCell({x, y});
                    PPR_RETURN_ERROR_ON_FAIL(WorldExport, cell);
                    add(rows[0u][pixel], material_colors[cell->m_element]);
                    const u32 biome = sim::generationBiomeAt(
                        world.m_plan, world.m_layout, (x + 0.5) * kFineCellMetres, (y + 0.5) * kFineCellMetres);
                    add(rows[1u][pixel], rgb(catalog.biomes()[biome].m_preview_color_rgba));
                    if (cell->m_element != 0u) {
                        add(rows[2u][pixel], temperatureColor(static_cast<double>(cell->m_temperature)));
                    }
                    add(rows[3u][pixel], matter_row[x]);
                }
            }
            for (u32 mode = 0u; mode < files.size(); ++mode) {
                for (u32 x = 0u; x < kPreviewEdge; ++x) {
                    for (u32 channel = 0u; channel < 3u; ++channel) {
                        bytes[3u * x + channel] = static_cast<u8>(std::clamp(
                            std::lround(rows[mode][x][channel] / (samples_per_edge * samples_per_edge)), 0l, 255l));
                    }
                }
                files[mode].write(
                    reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
                PPR_RETURN_ERROR_ON_FAIL(
                    WorldExport, files[mode] ? std::error_code{} : std::make_error_code(std::errc::io_error));
            }
        }

        for (auto &file: files) {
            file.close();
            PPR_RETURN_ERROR_ON_FAIL(WorldExport, file ? std::error_code{} : std::make_error_code(std::errc::io_error));
        }

        PPR_RETURN_ERROR_ON_FAIL(WorldExport, context ? context->error() : std::error_code{});
        PPR_RETURN_ERROR_ON_FAIL(WorldExport, writeText(directory / "report.json", machine_report));
        PPR_RETURN_ERROR_ON_FAIL(
            WorldExport,
            writeText(
                directory / "reproduce.txt",
                std::format(
                    "Flat diagnostic overview; not GPU surface/texture acceptance.\nProfile: {}\nSeed: 0x{:016x}\nContent: {:016x}\n"
                    "P6 RGB, top row is +Y world top. Each pixel averages 4x4 fine-cell samples.\n"
                    "Temperature ramp clamps 200..1000 K. Initial matter is an unsimulated contour/fill-height clipped baseline.\n",
                    descriptor.m_profile, descriptor.m_seed, descriptor.m_content_fingerprint)));
        return {};
    }
}
