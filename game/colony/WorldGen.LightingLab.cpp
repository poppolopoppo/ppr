module;
#include "pP/Macros.h"
module game.colony.worldgen;

import engine.core;
import engine.sim;
import game.colony.content;
import game.colony.metric;

import std;

namespace pP::colony {
    PPR_DECLARE_LOG_CATEGORY(WorldPreparation)

    // ------------------------------------------------------------------
    // fixed Lighting Lab recipe
    // ------------------------------------------------------------------

    namespace {
        constexpr u32 kLabEdge = kLightingLabEdge;
        constexpr float kNormalTemperatureK = 300.0f;
        constexpr float kMagmaTemperatureK = 1800.0f;
        constexpr float kSnowTemperatureK = 260.0f;
        constexpr float kSteamTemperatureK = 450.0f;
        constexpr u32 kBasinHeightCells = 16u;
        constexpr u32 kBasinSubdivision = 2u;
        constexpr u32 kGasColumns = 8u;
        constexpr u32 kGasRows = 8u;

        struct CellRect {
            u32 m_x{}, m_y{}, m_width{}, m_height{};
        };

        struct ShellRoom {
            u32 m_x{}, m_y{}, m_width{}, m_height{}, m_thickness{};
        };

        constexpr CellRect floorRect{0u, 0u, kLabEdge, 2u};

        // Two-cell shells except the explicitly identified one-cell enclosure.
        constexpr ShellRoom shellRooms[]{
            {32u, 768u, 144u, 112u, 2u}, // dark control
            {232u, 768u, 144u, 112u, 2u}, // aperture
            {432u, 768u, 144u, 112u, 2u}, // warm emitter
            {832u, 768u, 144u, 112u, 2u}, // spectral panes
            {32u, 512u, 144u, 112u, 2u},
            {232u, 512u, 144u, 112u, 2u},
            {432u, 512u, 144u, 112u, 2u},
            {632u, 512u, 144u, 112u, 1u}, // thin seal
            {832u, 512u, 144u, 112u, 2u}, // pillar ring
            {32u, 256u, 320u, 160u, 2u}, // chunk seam
            {800u, 256u, 48u, 48u, 2u}, // Cornell's continuous outer shell
            {876u, 256u, 88u, 56u, 2u}, // translucent pile
            {32u, 32u, 96u, 80u, 2u},
            {152u, 32u, 96u, 80u, 2u},
            {272u, 32u, 96u, 80u, 2u},
            {392u, 32u, 96u, 80u, 2u},
            {512u, 32u, 96u, 80u, 2u},
            {752u, 32u, 96u, 80u, 2u},
            {872u, 32u, 96u, 80u, 2u},
        };

        // The colored L owns a separate shell identity and carve union.
        constexpr CellRect coloredLShell{632u, 768u, 144u, 112u};
        constexpr CellRect coloredLHorizontalCorridor{634u, 770u, 140u, 36u};
        constexpr CellRect coloredLVerticalCorridor{738u, 770u, 36u, 108u};
        constexpr CellRect coloredLRedWall{680u, 806u, 58u, 2u};
        constexpr CellRect coloredLGreenWall{736u, 808u, 2u, 60u};

        // The colored liners and light are inside the continuous neutral seal.
        constexpr CellRect cornellRedWall{802u, 258u, 2u, 44u};
        constexpr CellRect cornellGreenWall{844u, 258u, 2u, 44u};
        constexpr CellRect cornellCeilingEmitter{812u, 300u, 24u, 2u};
        constexpr CellRect cornellFloorBlock{815u, 258u, 6u, 6u};
        constexpr CellRect cornellFloatingBlock{830u, 277u, 5u, 5u};

        constexpr CellRect matchedDoors[]{
            {32u, 512u, 144u, 112u},
            {232u, 512u, 144u, 112u},
            {432u, 512u, 144u, 112u},
        };
        constexpr u32 kDoorXOffset = 71u;
        constexpr u32 kDoorYOffset = 40u;
        constexpr u32 kDoorHeight = 24u;

        constexpr u32 kRainbowBandCount = 6u;
        constexpr u32 kGlassBandHeight = 4u;
        constexpr u32 kLampBandHeight = 8u;
        constexpr CellRect apertureLamp{34u, 540u, 8u, kRainbowBandCount * kLampBandHeight};
        static_assert(kRainbowBandCount * kGlassBandHeight == kDoorHeight);

        constexpr CellRect basinShells[]{
            {32u, 32u, 96u, 80u},
            {152u, 32u, 96u, 80u},
            {272u, 32u, 96u, 80u},
            {392u, 32u, 96u, 80u},
            {512u, 32u, 96u, 80u},
        };

        constexpr CellRect chunkSeamBarrierVertical{127u, 280u, 2u, 120u};
        constexpr CellRect chunkSeamBarrierHorizontal{224u, 383u, 112u, 2u};
        constexpr CellRect chunkSeamSource{64u, 328u, 8u, 8u};

        constexpr CellRect oneCellExteriorEmitter{620u, 556u, 4u, 16u};
        constexpr CellRect thermalSlab{432u, 256u, 320u, 2u};
        constexpr CellRect digCoupon{724u, 40u, 2u, 16u};
        constexpr u32 kHotMetalTemperatureCount = 5u;
        constexpr u32 kPbrSquareCount = 4u;

        // The panes are free-standing below the three ceiling emitters.
        constexpr CellRect warmPane{880u, 848u, 48u, 6u};
        constexpr CellRect coolPane{880u, 794u, 48u, 6u};

        // Off-axis lamps inside one opaque ring and one absorbing ring.
        constexpr CellRect pillarLamp{904u, 569u, 5u, 5u};
        constexpr CellRect pillarTeal{897u, 564u, 3u, 3u};
        constexpr CellRect pillarViolet{909u, 560u, 3u, 3u};
        constexpr std::array pillarCentres{
            std::pair{876u, 568u}, std::pair{884u, 548u}, std::pair{904u, 540u}, std::pair{924u, 548u},
            std::pair{932u, 568u}, std::pair{924u, 588u}, std::pair{904u, 596u}, std::pair{884u, 588u}};

        constexpr CellRect pileLamp{918u, 296u, 5u, 5u};
        constexpr std::array pileLayerWidths{7u, 5u, 3u};

        [[nodiscard]] std::error_code fillRect(
            sim::ChunkGrid &grid, const CellRect &rect, const u16 material, const float temperature) {
            for (u32 y = rect.m_y; y < rect.m_y + rect.m_height; ++y) {
                for (u32 x = rect.m_x; x < rect.m_x + rect.m_width; ++x) {
                    PPR_RETURN_ERROR_ON_FAIL(WorldPreparation, grid.setCell({x, y}, {material, temperature}));
                }
            }
            return {};
        }

        [[nodiscard]] std::error_code clearRect(sim::ChunkGrid &grid, const CellRect &rect) {
            return fillRect(grid, rect, 0u, kNormalTemperatureK);
        }

        [[nodiscard]] const MaterialDefinition *terrainMaterial(
            const ContentCatalog &catalog, const std::string_view key) noexcept {
            const auto *const material = catalog.findMaterial(key);
            return material and material->m_representation == EMaterialRepresentation::terrain ? material : nullptr;
        }

        [[nodiscard]] const MaterialDefinition *particleMaterial(
            const ContentCatalog &catalog, const std::string_view key) noexcept {
            const auto *const material = catalog.findMaterial(key);
            return material and material->m_representation == EMaterialRepresentation::particle ? material : nullptr;
        }

        struct RainbowBand {
            const MaterialDefinition *m_lamp{};
            const MaterialDefinition *m_glass{};
        };

        struct LabPalette {
            const MaterialDefinition *m_seal{}, *m_dig_wall{}, *m_red{}, *m_green{}, *m_emitter{};
            const MaterialDefinition *m_amber_lamp{}, *m_teal_lamp{}, *m_violet_lamp{};
            const MaterialDefinition *m_quartz{}, *m_ice{}, *m_polluted_ice{}, *m_crystal{};
            const MaterialDefinition *m_red_glass{}, *m_amber_glass{}, *m_pile_lamp{};
            const MaterialDefinition *m_warm_pane{}, *m_cool_pane{};
            const MaterialDefinition *m_hot_metal{}, *m_pbr_0{}, *m_pbr_1{}, *m_pbr_2{}, *m_pbr_3{};
            const MaterialDefinition *m_magma{}, *m_sand{}, *m_water{}, *m_oxygen{}, *m_clay{}, *m_snow{}, *m_steam{};
            std::array<RainbowBand, kRainbowBandCount> m_rainbow{};

            [[nodiscard]] bool complete() const noexcept {
                const bool rainbow_complete = std::ranges::all_of(
                    m_rainbow, [](const RainbowBand &band) { return band.m_lamp and band.m_glass; });

                return m_seal and
                       m_seal->m_diggable == false and
                       m_seal->m_alpha_mode == EMaterialAlphaMode::opaque and
                       not m_seal->m_particle_optics and
                       m_seal->m_transport and
                       m_seal->m_transport->m_model == EMaterialOpticalModel::opaque and
                       m_dig_wall and
                       m_red and
                       m_green and
                       m_emitter and
                       m_amber_lamp and
                       m_teal_lamp and
                       m_violet_lamp and
                       m_quartz and
                       m_ice and
                       m_polluted_ice and
                       m_crystal and
                       m_red_glass and
                       m_amber_glass and
                       m_pile_lamp and
                       m_warm_pane and
                       m_cool_pane and
                       m_hot_metal and
                       m_pbr_0 and
                       m_pbr_1 and
                       m_pbr_2 and
                       m_pbr_3 and
                       m_magma and
                       m_sand and
                       m_water and
                       m_oxygen and
                       m_clay and
                       m_snow and
                       m_steam and
                       rainbow_complete;
            }
        };

        [[nodiscard]] LabPalette findLabPalette(const ContentCatalog &catalog) noexcept {
            return {
                .m_seal = terrainMaterial(catalog, "lab_seal"),
                .m_dig_wall = terrainMaterial(catalog, "lab_wall"),
                .m_red = terrainMaterial(catalog, "lab_red"),
                .m_green = terrainMaterial(catalog, "lab_green"),
                .m_emitter = terrainMaterial(catalog, "lab_emitter"),
                .m_amber_lamp = terrainMaterial(catalog, "lab_spectrum_lamp"),
                .m_teal_lamp = terrainMaterial(catalog, "lab_pillar_lamp_teal"),
                .m_violet_lamp = terrainMaterial(catalog, "lab_pillar_lamp_violet"),
                .m_quartz = terrainMaterial(catalog, "clear_quartz"),
                .m_ice = terrainMaterial(catalog, "ice"),
                .m_polluted_ice = terrainMaterial(catalog, "polluted_ice"),
                .m_crystal = terrainMaterial(catalog, "crystal"),
                .m_red_glass = terrainMaterial(catalog, "lab_red_glass"),
                .m_amber_glass = terrainMaterial(catalog, "lab_amber_glass"),
                .m_pile_lamp = terrainMaterial(catalog, "lab_pile_lamp"),
                .m_warm_pane = terrainMaterial(catalog, "lab_pane_warm"),
                .m_cool_pane = terrainMaterial(catalog, "lab_pane_cool"),
                .m_hot_metal = terrainMaterial(catalog, "lab_hot_metal"),
                .m_pbr_0 = terrainMaterial(catalog, "lab_pbr_0"),
                .m_pbr_1 = terrainMaterial(catalog, "lab_pbr_1"),
                .m_pbr_2 = terrainMaterial(catalog, "lab_pbr_2"),
                .m_pbr_3 = terrainMaterial(catalog, "lab_pbr_3"),
                .m_magma = particleMaterial(catalog, "lab_magma"),
                .m_sand = particleMaterial(catalog, "sand"),
                .m_water = particleMaterial(catalog, "water"),
                .m_oxygen = particleMaterial(catalog, "oxygen"),
                .m_clay = particleMaterial(catalog, "lab_clay"),
                .m_snow = particleMaterial(catalog, "snow"),
                .m_steam = particleMaterial(catalog, "steam"),
                .m_rainbow = {{
                    {terrainMaterial(catalog, "lab_lamp_red"), terrainMaterial(catalog, "lab_glass_red")},
                    {terrainMaterial(catalog, "lab_lamp_orange"), terrainMaterial(catalog, "lab_glass_orange")},
                    {terrainMaterial(catalog, "lab_lamp_yellow"), terrainMaterial(catalog, "lab_glass_yellow")},
                    {terrainMaterial(catalog, "lab_lamp_green"), terrainMaterial(catalog, "lab_glass_green")},
                    {terrainMaterial(catalog, "lab_lamp_blue"), terrainMaterial(catalog, "lab_glass_blue")},
                    {terrainMaterial(catalog, "lab_lamp_violet"), terrainMaterial(catalog, "lab_glass_violet")},
                }}};
        }

        // ------------------------------------------------------------------
        // deterministic starting matter
        // ------------------------------------------------------------------

        std::error_code addBasinMatter(
            sim::InitialMatter &matter, const sim::ChunkGrid &grid, const sim::GenerationRecipe &recipe,
            const CellRect &basin, const u32 width, const MaterialDefinition &material, const float temperature,
            const u64 identity, const u32 y_offset) {
            sim::InitialMatterRegion region{
                .m_identity = identity,
                .m_material = material.m_numeric_id,
                .m_temperature_k = static_cast<double>(temperature),
                .m_bulk_density_kg_m3 = material.m_reference_density_kg_m3,
                .m_spans = {},
                .m_subdivision = kBasinSubdivision};
            const u32 origin_x = basin.m_x + (basin.m_width - width) / 2u;
            const u32 origin_y = basin.m_y + y_offset;

            sim::GenerationAreaSampler sampler{grid};
            for (u32 row = 0u; row < kBasinHeightCells; ++row) {
                const u32 y = origin_y + row;
                region.m_spans.push_back({y, origin_x, origin_x + width});
                ++matter.m_span_count;
                for (u32 column = 0u; column < width; ++column) {
                    const auto area = sampler.emptyArea({origin_x + column, y}, recipe.m_cell_size_m);
                    PPR_RETURN_ERROR_ON_FAIL(WorldPreparation, area ? std::error_code{} : area.error());
                    region.m_volume_m3 += *area * recipe.m_reference_thickness_m;
                }
            }

            region.m_mass_kg = region.m_volume_m3 * region.m_bulk_density_kg_m3;
            matter.m_regions.push_back(std::move(region));
            return {};
        }

        std::error_code addGasMatter(
            sim::InitialMatter &matter, const sim::ChunkGrid &grid, const sim::GenerationRecipe &recipe,
            const u32 origin_x, const MaterialDefinition &material, const float temperature, const u64 identity) {
            sim::InitialMatterRegion region{
                .m_identity = identity,
                .m_material = material.m_numeric_id,
                .m_temperature_k = static_cast<double>(temperature),
                .m_bulk_density_kg_m3 = material.m_reference_density_kg_m3,
                .m_spans = {}};

            sim::GenerationAreaSampler sampler{grid};
            for (u32 row = 0u; row < kGasRows; ++row) {
                const u32 y = 80u + 2u * row;
                for (u32 column = 0u; column < kGasColumns; ++column) {
                    const u32 x = origin_x + 2u * column;
                    region.m_spans.push_back({y, x, x + 1u});
                    ++matter.m_span_count;
                    const auto area = sampler.emptyArea({x, y}, recipe.m_cell_size_m);
                    PPR_RETURN_ERROR_ON_FAIL(WorldPreparation, area ? std::error_code{} : area.error());
                    region.m_volume_m3 += *area * recipe.m_reference_thickness_m;
                }
            }

            region.m_mass_kg = region.m_volume_m3 * region.m_bulk_density_kg_m3;
            matter.m_regions.push_back(std::move(region));
            return {};
        }

        [[nodiscard]] sim::GenerationReport summarizeLab(
            const ContentCatalog &catalog, const sim::ChunkGrid &grid, const sim::GenerationStart &start,
            const u64 seed) {
            sim::GenerationReport report{};
            Array<u64> counts(65536u, 0ull);
            sim::definition::SemanticFingerprint terrain{catalog.definition()};
            terrain.string("ppr.authored-lighting-lab.grid.v1");
            terrain.integer(kLabEdge);
            for (u32 cy = 0u; cy < grid.chunksPerEdge(); ++cy) {
                for (u32 cx = 0u; cx < grid.chunksPerEdge(); ++cx) {
                    const auto payload = grid.residentCells({cx, cy});
                    for (u32 index = 0u; index < sim::kCellsPerChunk; ++index) {
                        const auto cell = payload ? (*payload)[index] : sim::Cell{};
                        ++counts[cell.m_element];
                        terrain.integer(cell.m_element);
                        terrain.integer(std::bit_cast<u32>(cell.m_temperature));
                    }
                }
            }

            for (u32 id = 0u; id < counts.size(); ++id) {
                if (counts[id] != 0u) {
                    report.m_material_counts.push_back({static_cast<u16>(id), counts[id]});
                }
            }

            report.m_terrain_checksum = terrain.hash();
            terrain.string("ppr.authored-lighting-lab.output.v1");
            terrain.integer(seed);
            terrain.integer(std::bit_cast<u64>(start.m_spawn_x_m));
            terrain.integer(std::bit_cast<u64>(start.m_spawn_y_m));
            report.m_output_checksum = terrain.hash();
            report.m_grid_payload_bytes = u64(grid.residentChunkCount()) * sim::kCellsPerChunk * sizeof(sim::Cell);
            report.m_retained_known_payload_bytes = grid.retainedPayloadBytes();
            return report;
        }
    }

    // ------------------------------------------------------------------
    // rendered admission
    // ------------------------------------------------------------------

    bool isLightingLabProfile(const std::string_view profile) noexcept {
        const auto separator = profile.find_last_of("/:");
        const auto local = separator == std::string_view::npos ? profile : profile.substr(separator + 1u);
        return local == "lighting_lab" or local == "lighting_lab_repro";
    }

    bool isLightingLabReproProfile(const std::string_view profile) noexcept {
        const auto separator = profile.find_last_of("/:");
        const auto local = separator == std::string_view::npos ? profile : profile.substr(separator + 1u);
        return local == "lighting_lab_repro";
    }

    bool isLightingLabWorld(const ContentCatalog &catalog, const std::string_view profile) noexcept {
        return isLightingLabProfile(profile) and findLabPalette(catalog).complete();
    }

    std::error_code validateRenderedWorldEdge(const u32 world_edge) noexcept {
        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation,
            world_edge == kRenderedWorldEdge ? std::error_code{} : std::make_error_code(std::errc::not_supported));
        return {};
    }

    // ------------------------------------------------------------------
    // recipe
    // ------------------------------------------------------------------

    std::error_code populateLightingLab(sim::GeneratedWorld &world, const ContentCatalog &catalog, const bool repro) {
        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation,
            world.m_grid.edge() == kLabEdge ? std::error_code{} : std::make_error_code(std::errc::not_supported));

        const auto materials = findLabPalette(catalog);
        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation,
            materials.complete() ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        const u16 seal = materials.m_seal->m_numeric_id;

        const auto &recipe = world.m_plan.recipe();
        const double cell = recipe.m_cell_size_m;

        sim::ChunkGrid grid{kLabEdge};

        // ------------------------------------------------------------------
        // shells
        // ------------------------------------------------------------------
        PPR_RETURN_ERROR_ON_FAIL(WorldPreparation, fillRect(grid, floorRect, seal, kNormalTemperatureK));
        for (const auto &room: shellRooms) {
            PPR_RETURN_ERROR_ON_FAIL(
                WorldPreparation,
                fillRect(grid, {room.m_x, room.m_y, room.m_width, room.m_height}, seal, kNormalTemperatureK));
        }

        PPR_RETURN_ERROR_ON_FAIL(WorldPreparation, fillRect(grid, coloredLShell, seal, kNormalTemperatureK));

        // ------------------------------------------------------------------
        // carve
        // ------------------------------------------------------------------
        for (const auto &room: shellRooms) {
            PPR_RETURN_ERROR_ON_FAIL(
                WorldPreparation,
                clearRect(
                    grid, {room.m_x + room.m_thickness, room.m_y + room.m_thickness,
                              room.m_width - 2u * room.m_thickness, room.m_height - 2u * room.m_thickness}));
        }

        PPR_RETURN_ERROR_ON_FAIL(WorldPreparation, clearRect(grid, coloredLHorizontalCorridor));
        PPR_RETURN_ERROR_ON_FAIL(WorldPreparation, clearRect(grid, coloredLVerticalCorridor));

        // ------------------------------------------------------------------
        // divider
        // ------------------------------------------------------------------
        for (const auto &origin: matchedDoors) {
            PPR_RETURN_ERROR_ON_FAIL(
                WorldPreparation, fillRect(
                                      grid, {origin.m_x + kDoorXOffset, origin.m_y + 2u, 2u, origin.m_height - 4u},
                                      seal, kNormalTemperatureK));
        }

        PPR_RETURN_ERROR_ON_FAIL(WorldPreparation, fillRect(grid, chunkSeamBarrierVertical, seal, kNormalTemperatureK));
        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation, fillRect(grid, chunkSeamBarrierHorizontal, seal, kNormalTemperatureK));

        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation, fillRect(grid, coloredLRedWall, materials.m_red->m_numeric_id, kNormalTemperatureK));
        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation, fillRect(grid, coloredLGreenWall, materials.m_green->m_numeric_id, kNormalTemperatureK));
        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation, fillRect(grid, cornellRedWall, materials.m_red->m_numeric_id, kNormalTemperatureK));
        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation, fillRect(grid, cornellGreenWall, materials.m_green->m_numeric_id, kNormalTemperatureK));

        // ------------------------------------------------------------------
        // aperture
        // ------------------------------------------------------------------
        const auto doorway = [](const CellRect &room) {
            return CellRect{room.m_x + kDoorXOffset, room.m_y + kDoorYOffset, 2u, kDoorHeight};
        };

        PPR_RETURN_ERROR_ON_FAIL(WorldPreparation, clearRect(grid, {296u, 878u, 16u, 2u}));
        PPR_RETURN_ERROR_ON_FAIL(WorldPreparation, clearRect(grid, doorway(matchedDoors[0u])));

        // A ray crossing a band meets the same filter in both wall columns.
        const CellRect stainedDoor = doorway(matchedDoors[2u]);
        for (u32 band = 0u; band < materials.m_rainbow.size(); ++band) {
            const u32 y = stainedDoor.m_y + stainedDoor.m_height - (band + 1u) * kGlassBandHeight;
            PPR_RETURN_ERROR_ON_FAIL(
                WorldPreparation, fillRect(
                                      grid, {stainedDoor.m_x, y, stainedDoor.m_width, kGlassBandHeight},
                                      materials.m_rainbow[band].m_glass->m_numeric_id, kNormalTemperatureK));
        }

        for (const auto &basin: basinShells) {
            PPR_RETURN_ERROR_ON_FAIL(
                WorldPreparation,
                clearRect(grid, {basin.m_x + 2u, basin.m_y + basin.m_height - 2u, basin.m_width - 4u, 2u}));
        }

        // The repro profile drops the liquid basins from the top of the shell
        // onto a small solid splitter. The splitter is inside the cleared
        // interior, below the raised block, so the falling stream divides
        // before it reaches the pool instead of starting calm on the floor.
        if (repro) {
            // Pachinko bed: every basin's block drops through four alternating
            // splitter stories centred on the lamp above the basin. A centred
            // bar and a staggered pair of bars alternate, so a falling column
            // is split, rejoined and split again the way a pachinko field does.
            // The stories sit eight cells higher than the original layout with
            // the seeded block four cells above the top story.
            for (const u32 index: {0u, 1u, 2u, 3u, 4u}) {
                const auto &basin = basinShells[index];
                const u32 centre = basin.m_x + basin.m_width / 2u;
                const auto centred = [&](const u32 y) {
                    PPR_RETURN_ERROR_ON_FAIL(
                        WorldPreparation,
                        fillRect(grid, {centre - 4u, basin.m_y + y, 8u, 2u}, seal, kNormalTemperatureK));
                    return std::error_code{};
                };
                const auto staggered = [&](const u32 y) {
                    PPR_RETURN_ERROR_ON_FAIL(
                        WorldPreparation,
                        fillRect(grid, {centre - 15u, basin.m_y + y, 6u, 2u}, seal, kNormalTemperatureK));
                    PPR_RETURN_ERROR_ON_FAIL(
                        WorldPreparation,
                        fillRect(grid, {centre + 9u, basin.m_y + y, 6u, 2u}, seal, kNormalTemperatureK));
                    return std::error_code{};
                };
                PPR_RETURN_ERROR_ON_FAIL(WorldPreparation, centred(60u));
                PPR_RETURN_ERROR_ON_FAIL(WorldPreparation, staggered(48u));
                PPR_RETURN_ERROR_ON_FAIL(WorldPreparation, centred(36u));
                PPR_RETURN_ERROR_ON_FAIL(WorldPreparation, staggered(24u));
                // Keep the basin open: a wide free-standing lamp above it, no cover.
                PPR_RETURN_ERROR_ON_FAIL(
                    WorldPreparation,
                    fillRect(
                        grid, {basin.m_x + basin.m_width / 2u - 16u, basin.m_y + basin.m_height + 4u, 32u, 4u},
                        materials.m_emitter->m_numeric_id, kNormalTemperatureK));
            }
        }

        // ------------------------------------------------------------------
        // emitter and special station blocks
        // ------------------------------------------------------------------
        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation,
            fillRect(grid, {456u, 816u, 8u, 8u}, materials.m_emitter->m_numeric_id, kNormalTemperatureK));
        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation,
            fillRect(grid, {652u, 788u, 8u, 8u}, materials.m_emitter->m_numeric_id, kNormalTemperatureK));

        for (u32 band = 0u; band < materials.m_rainbow.size(); ++band) {
            const u32 y = apertureLamp.m_y + apertureLamp.m_height - (band + 1u) * kLampBandHeight;
            PPR_RETURN_ERROR_ON_FAIL(
                WorldPreparation, fillRect(
                                      grid, {apertureLamp.m_x, y, apertureLamp.m_width, kLampBandHeight},
                                      materials.m_rainbow[band].m_lamp->m_numeric_id, kNormalTemperatureK));
        }

        const auto &sealedRoom = matchedDoors[1u];
        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation, fillRect(
                                  grid, {sealedRoom.m_x + 20u, sealedRoom.m_y + 48u, 8u, 8u},
                                  materials.m_emitter->m_numeric_id, kNormalTemperatureK));
        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation, fillRect(
                                  grid, {matchedDoors[2u].m_x + 20u, stainedDoor.m_y, 8u, stainedDoor.m_height},
                                  materials.m_pile_lamp->m_numeric_id, kNormalTemperatureK));

        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation,
            fillRect(grid, oneCellExteriorEmitter, materials.m_emitter->m_numeric_id, kNormalTemperatureK));
        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation, fillRect(grid, chunkSeamSource, materials.m_emitter->m_numeric_id, kNormalTemperatureK));
        PPR_RETURN_ERROR_ON_FAIL(WorldPreparation, fillRect(grid, thermalSlab, seal, kNormalTemperatureK));
        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation, fillRect(grid, digCoupon, materials.m_dig_wall->m_numeric_id, kNormalTemperatureK));

        // The ceiling emitter and both blocks are entirely inside the neutral casing.
        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation,
            fillRect(grid, cornellCeilingEmitter, materials.m_emitter->m_numeric_id, kNormalTemperatureK));
        PPR_RETURN_ERROR_ON_FAIL(WorldPreparation, fillRect(grid, cornellFloorBlock, seal, kNormalTemperatureK));
        PPR_RETURN_ERROR_ON_FAIL(WorldPreparation, fillRect(grid, cornellFloatingBlock, seal, kNormalTemperatureK));

        const std::array paneLamps{
            std::pair{CellRect{872u, 876u, 12u, 2u}, materials.m_amber_lamp},
            std::pair{CellRect{898u, 876u, 12u, 2u}, materials.m_teal_lamp},
            std::pair{CellRect{924u, 876u, 12u, 2u}, materials.m_violet_lamp}};

        for (const auto &[rect, material]: paneLamps) {
            PPR_RETURN_ERROR_ON_FAIL(
                WorldPreparation, fillRect(grid, rect, material->m_numeric_id, kNormalTemperatureK));
        }

        const u16 warm = materials.m_warm_pane->m_numeric_id;
        const u16 cool = materials.m_cool_pane->m_numeric_id;
        PPR_RETURN_ERROR_ON_FAIL(WorldPreparation, fillRect(grid, warmPane, warm, kNormalTemperatureK));
        PPR_RETURN_ERROR_ON_FAIL(WorldPreparation, fillRect(grid, coolPane, cool, kNormalTemperatureK));

        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation, fillRect(grid, pillarLamp, materials.m_amber_lamp->m_numeric_id, kNormalTemperatureK));
        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation, fillRect(grid, pillarTeal, materials.m_teal_lamp->m_numeric_id, kNormalTemperatureK));
        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation, fillRect(grid, pillarViolet, materials.m_violet_lamp->m_numeric_id, kNormalTemperatureK));

        for (const auto &[x, y]: pillarCentres) {
            PPR_RETURN_ERROR_ON_FAIL(
                WorldPreparation, fillRect(grid, {x - 4u, y - 4u, 9u, 9u}, seal, kNormalTemperatureK));
        }

        // Offset the translucent ring by half a pillar spacing so filtered
        // light can travel through the gaps between the opaque pillars.
        const std::array innerPillars{
            std::tuple{890u, 562u, materials.m_polluted_ice}, std::tuple{898u, 554u, materials.m_ice},
            std::tuple{910u, 554u, materials.m_crystal}, std::tuple{918u, 562u, materials.m_red_glass},
            std::tuple{918u, 574u, materials.m_polluted_ice}, std::tuple{910u, 582u, materials.m_quartz},
            std::tuple{898u, 582u, materials.m_crystal}, std::tuple{890u, 574u, materials.m_amber_glass}};

        for (const auto &[x, y, material]: innerPillars) {
            PPR_RETURN_ERROR_ON_FAIL(
                WorldPreparation,
                fillRect(grid, {x - 2u, y - 2u, 5u, 5u}, material->m_numeric_id, kNormalTemperatureK));
        }

        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation, fillRect(grid, pileLamp, materials.m_pile_lamp->m_numeric_id, kNormalTemperatureK));

        // Alternate the pane media across each tier so neighboring blocks contrast under white light.
        constexpr u32 block_edge = 6u;
        for (u32 layer = 0u; layer < pileLayerWidths.size(); ++layer) {
            const u32 left = 899u + block_edge * layer;
            const u32 y = 264u + block_edge * layer;
            for (u32 block = 0u; block < pileLayerWidths[layer]; ++block) {
                const u32 x = left + block_edge * block;
                const u16 material = (layer + block) % 2u == 0u ? warm : cool;
                PPR_RETURN_ERROR_ON_FAIL(
                    WorldPreparation, fillRect(grid, {x, y, block_edge, block_edge}, material, kNormalTemperatureK));
            }
        }

        constexpr std::array<float, kHotMetalTemperatureCount> hot_temperatures{
            300.0f, 1500.0f, 3000.0f, 6500.0f, 10000.0f};
        for (u32 index = 0u; index < hot_temperatures.size(); ++index) {
            PPR_RETURN_ERROR_ON_FAIL(
                WorldPreparation, fillRect(
                                      grid, {448u + 56u * index, 276u, 12u, 12u}, materials.m_hot_metal->m_numeric_id,
                                      hot_temperatures[index]));
        }

        const std::array<const MaterialDefinition *, kPbrSquareCount> pbr_materials{
            materials.m_pbr_0, materials.m_pbr_1, materials.m_pbr_2, materials.m_pbr_3};
        for (u32 index = 0u; index < pbr_materials.size(); ++index) {
            PPR_RETURN_ERROR_ON_FAIL(
                WorldPreparation, fillRect(
                                      grid, {448u + 72u * index, 336u, 20u, 20u}, pbr_materials[index]->m_numeric_id,
                                      kNormalTemperatureK));
        }

        // ------------------------------------------------------------------
        // particles
        // ------------------------------------------------------------------
        sim::InitialMatter matter;
        constexpr u64 identity = 0x6c696768746c6162ull;
        const std::array basin_materials{materials.m_sand, materials.m_water, materials.m_magma};
        const std::array basin_temperatures{kNormalTemperatureK, kNormalTemperatureK, kMagmaTemperatureK};
        for (u32 index = 0u; index < basin_materials.size(); ++index) {
            PPR_RETURN_ERROR_ON_FAIL(
                WorldPreparation, addBasinMatter(
                                      matter, grid, recipe, basinShells[index], 48u, *basin_materials[index],
                                      basin_temperatures[index], identity + index, repro ? 64u : 2u));
        }

        // Keep the original sand, water, magma and oxygen stable ID ranges.
        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation,
            addGasMatter(matter, grid, recipe, 776u, *materials.m_oxygen, kNormalTemperatureK, identity + 0x10u));
        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation, addBasinMatter(
                                  matter, grid, recipe, basinShells[3u], 24u, *materials.m_clay, kNormalTemperatureK,
                                  identity + 0x11u, repro ? 64u : 2u));
        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation, addBasinMatter(
                                  matter, grid, recipe, basinShells[4u], 24u, *materials.m_snow, kSnowTemperatureK,
                                  identity + 0x12u, repro ? 64u : 2u));
        PPR_RETURN_ERROR_ON_FAIL(
            WorldPreparation,
            addGasMatter(matter, grid, recipe, 896u, *materials.m_steam, kSteamTemperatureK, identity + 0x13u));

        // ------------------------------------------------------------------
        // start and report
        // ------------------------------------------------------------------
        const sim::GenerationStart start{(744.0 + 0.5) * cell, (16.0 + 0.5) * cell, 2.0 * cell, {}};
        auto report = summarizeLab(catalog, grid, start, world.m_plan.seed());
        report.m_retained_known_payload_bytes += matter.m_regions.capacity() * sizeof(sim::InitialMatterRegion);
        for (const auto &region: matter.m_regions) {
            report.m_retained_known_payload_bytes += region.m_spans.capacity() * sizeof(sim::InitialMatterSpan);
        }

        world.m_grid = std::move(grid);
        world.m_geometry = {};
        world.m_matter = std::move(matter);
        world.m_start = start;
        world.m_report = std::move(report);
        return {};
    }

    Expected<sim::GeneratedWorld> buildLightingLabWorld(
        sim::GenerationPlan plan, const ContentCatalog &catalog, const bool repro) {
        const auto &recipe = plan.recipe();
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            WorldPreparation,
            recipe.m_world_edge == kLabEdge ? std::error_code{} : std::make_error_code(std::errc::not_supported));
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            WorldPreparation, recipe.m_start_biome < recipe.m_biomes.size()
                                  ? std::error_code{}
                                  : std::make_error_code(std::errc::invalid_argument));

        const double cell = recipe.m_cell_size_m;
        const std::array<sim::GenerationSite, 1u> sites{{{744.5 * cell, 16.5 * cell, recipe.m_start_biome}}};
        auto layout = sim::restoreBiomeLayout(plan, sites);
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldPreparation, layout);

        sim::GeneratedWorld world{std::move(plan), std::move(*layout), {}, sim::ChunkGrid{kLabEdge}, {}, {}, {}};
        PPR_RETURN_UNEXPECTED_ON_FAIL(WorldPreparation, populateLightingLab(world, catalog, repro));
        return world;
    }
}
