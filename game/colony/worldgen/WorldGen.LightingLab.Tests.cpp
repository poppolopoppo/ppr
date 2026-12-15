module;
#include "pP/Macros.h"
#include "pP/UnitTest.h"
#include <cstdio>

module game.tests;

import engine.app;
import engine.asset;
import engine.core;
import engine.math;
import engine.matter;
import engine.sim;
import game.colony.checkpoint;
import game.colony.content;
import game.colony.driver;
import game.colony.matter;
import game.colony.metric;
import game.colony.sim_packet;
import game.colony.worldgen;
import game.config;
import std;

namespace pP::game::tests::detail::lighting_lab {
    // ------------------------------------------------------------------
    // production lab preparation
    // ------------------------------------------------------------------

    using namespace colony;

    [[nodiscard]] std::filesystem::path productionRoot() {
        return hal::process::currentExecutablePath().parent_path() / "worldgen" / "default";
    }

    [[nodiscard]] Expected<PreparedWorld> prepareLab(const u64 seed = 42u) {
        config::Diagnostics diagnostics{64u};
        return prepareWorld(
            productionRoot(), "lighting_lab", seed, ITimerClock::steady(), diagnostics, {}, kLightingLabEdge);
    }

    [[nodiscard]] u16 materialId(const PreparedWorld &world, const std::string_view key) {
        const auto *const material = world.catalog().findMaterial(key);
        PPR_TEST_ASSERT(material != nullptr);
        return material->m_numeric_id;
    }

    [[nodiscard]] sim::Cell cellAt(const PreparedWorld &world, const u32 x, const u32 y) {
        const auto cell = world.generated().m_grid.getCell({x, y});
        PPR_TEST_ASSERT(cell.has_value());
        return *cell;
    }

    [[nodiscard]] double decodeSrgbChannel(const u32 byte) noexcept {
        const double encoded = static_cast<double>(byte & 0xffu) / 255.0;
        return encoded <= 0.04045 ? encoded / 12.92 : std::pow((encoded + 0.055) / 1.055, 2.4);
    }

    void expectLinearColor(
        const u32 rgba, const double red, const double green, const double blue, const double tolerance = 0.005) {
        PPR_TEST_ASSERT(std::abs(decodeSrgbChannel(rgba >> 24u) - red) <= tolerance);
        PPR_TEST_ASSERT(std::abs(decodeSrgbChannel(rgba >> 16u) - green) <= tolerance);
        PPR_TEST_ASSERT(std::abs(decodeSrgbChannel(rgba >> 8u) - blue) <= tolerance);
    }

    void expectCell(const PreparedWorld &world, const u32 x, const u32 y, const u16 material, const float temperature) {
        const auto cell = cellAt(world, x, y);
        PPR_TEST_ASSERT(cell.m_element == material);
        PPR_TEST_ASSERT(std::abs(cell.m_temperature - temperature) < 1.0e-3f);
    }

    void expectVacuum(const PreparedWorld &world, const u32 x, const u32 y) {
        PPR_TEST_ASSERT(cellAt(world, x, y).m_element == 0u);
    }

    void expectRoomSeal(
        const PreparedWorld &world, const u16 seal, const u32 left, const u32 bottom, const u32 thickness = 2u,
        const std::optional<u32> roof_aperture = {}) {
        constexpr u32 width = 144u;
        constexpr u32 height = 112u;
        for (u32 y = bottom; y < bottom + height; ++y) {
            for (u32 x = left; x < left + width; ++x) {
                const bool roof = y >= bottom + height - thickness;
                const bool aperture = roof and roof_aperture and x >= *roof_aperture and x < *roof_aperture + 16u;
                if (aperture) {
                    expectVacuum(world, x, y);
                } else if (roof or x < left + thickness or x >= left + width - thickness or y < bottom + thickness) {
                    expectCell(world, x, y, seal, 300.0f);
                }
            }
        }
    }

    [[nodiscard]] std::vector<sim::MatterParticle> sortedParticles(const sim::MatterParticleSnapshot &snapshot) {
        std::vector<sim::MatterParticle> result;
        for (const auto &batch: snapshot.m_chunks) {
            for (const auto &particle: batch.records()) {
                result.push_back(particle);
            }
        }
        std::ranges::sort(result, {}, &sim::MatterParticle::m_id);
        return result;
    }

    // ------------------------------------------------------------------
    // exact recipe and material authoring
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (recipe_rooms_apertures_swatches_and_material_values_are_exact) {
        auto prepared = prepareLab();
        PPR_TEST_ASSERT(prepared.has_value());
        const auto &world = *prepared;
        PPR_TEST_ASSERT(isLightingLabProfile(world.descriptor().m_profile));
        PPR_TEST_ASSERT(isLightingLabWorld(world.catalog(), world.descriptor().m_profile));
        PPR_TEST_ASSERT(not isLightingLabWorld(world.catalog(), "ppr_frontier:frontier"));
        PPR_TEST_ASSERT(
            world.descriptor().m_profile.ends_with(":lighting_lab") or world.descriptor().m_profile == "lighting_lab");
        PPR_TEST_ASSERT(world.descriptor().m_world_edge == kLightingLabEdge);
        PPR_TEST_ASSERT(world.descriptor().m_metric.m_cells_per_metre == kFineCellsPerMetre);

        const u16 wall = materialId(world, "lab_seal");
        const u16 red = materialId(world, "lab_red");
        const u16 green = materialId(world, "lab_green");
        const u16 emitter = materialId(world, "lab_emitter");
        const u16 hot = materialId(world, "lab_hot_metal");
        const u16 pbr[4]{
            materialId(world, "lab_pbr_0"), materialId(world, "lab_pbr_1"), materialId(world, "lab_pbr_2"),
            materialId(world, "lab_pbr_3")};

        // Sealed dark room: two-cell shell, empty interior.
        expectCell(world, 32u, 768u, wall, 300.0f);
        expectCell(world, 33u, 879u, wall, 300.0f);
        expectCell(world, 175u, 768u, wall, 300.0f);
        expectVacuum(world, 34u, 770u);
        expectVacuum(world, 173u, 877u);
        expectRoomSeal(world, wall, 32u, 768u);

        // Matching roof aperture: 16 x 2 cells removed from the roof only.
        expectVacuum(world, 296u, 878u);
        expectVacuum(world, 311u, 879u);
        expectCell(world, 295u, 878u, wall, 300.0f);
        expectCell(world, 312u, 878u, wall, 300.0f);
        expectVacuum(world, 296u, 877u);
        expectRoomSeal(world, wall, 232u, 768u, 2u, 296u);

        // Emitter room: one authored 8 x 8 emitter block.
        expectCell(world, 456u, 816u, emitter, 300.0f);
        expectCell(world, 463u, 823u, emitter, 300.0f);
        expectVacuum(world, 464u, 823u);
        expectVacuum(world, 456u, 824u);
        expectRoomSeal(world, wall, 432u, 768u);

        // Colored L: lower corridor, vertical leg, corner mass and colored walls.
        expectVacuum(world, 634u, 770u);
        expectVacuum(world, 773u, 805u);
        expectVacuum(world, 738u, 877u);
        expectCell(world, 737u, 877u, wall, 300.0f);
        expectCell(world, 680u, 860u, wall, 300.0f);
        expectCell(world, 680u, 806u, red, 300.0f);
        expectCell(world, 736u, 807u, red, 300.0f);
        expectCell(world, 736u, 808u, green, 300.0f);
        expectCell(world, 737u, 867u, green, 300.0f);
        expectCell(world, 652u, 788u, emitter, 300.0f);
        expectCell(world, 659u, 795u, emitter, 300.0f);
        expectRoomSeal(world, wall, 632u, 768u);

        // The three rooms retain the same shells and divider dimensions.
        for (const auto &origin: {std::pair{32u, 512u}, std::pair{232u, 512u}, std::pair{432u, 512u}}) {
            const u32 x = origin.first;
            const u32 y = origin.second;
            expectCell(world, x + 71u, y + 2u, wall, 300.0f);
            expectCell(world, x + 72u, y + 109u, wall, 300.0f);
            expectVacuum(world, x + 70u, y + 52u);
            expectVacuum(world, x + 73u, y + 52u);
            expectRoomSeal(world, wall, x, y);
        }
        expectVacuum(world, 103u, 552u);
        expectVacuum(world, 104u, 575u);
        expectCell(world, 303u, 552u, wall, 300.0f);
        expectCell(world, 304u, 575u, wall, 300.0f);
        expectCell(world, 252u, 560u, emitter, 300.0f);
        expectCell(world, 259u, 567u, emitter, 300.0f);

        expectCell(world, 503u, 551u, wall, 300.0f);
        expectCell(world, 504u, 576u, wall, 300.0f);

        // Separate one-cell enclosure with an exterior emitter.
        expectCell(world, 632u, 512u, wall, 300.0f);
        expectVacuum(world, 633u, 513u);
        expectCell(world, 632u, 623u, wall, 300.0f);
        expectCell(world, 775u, 623u, wall, 300.0f);
        expectCell(world, 620u, 556u, emitter, 300.0f);
        expectCell(world, 623u, 571u, emitter, 300.0f);
        expectVacuum(world, 631u, 556u);
        expectRoomSeal(world, wall, 632u, 512u, 1u);

        // Chunk-crossing barrier cells and the local source.
        expectCell(world, 127u, 300u, wall, 300.0f);
        expectCell(world, 128u, 399u, wall, 300.0f);
        expectCell(world, 224u, 383u, wall, 300.0f);
        expectCell(world, 335u, 384u, wall, 300.0f);
        expectCell(world, 64u, 328u, emitter, 300.0f);

        // Basins: two-cell U shells with no roof.
        for (const u32 x: {32u, 152u, 272u, 392u, 512u}) {
            expectCell(world, x, 32u, wall, 300.0f);
            expectVacuum(world, x + 2u, 34u);
            expectCell(world, x, 111u, wall, 300.0f);
            expectVacuum(world, x + 48u, 110u);
            expectVacuum(world, x + 48u, 111u);
        }

        for (const u32 x: {752u, 872u}) {
            expectCell(world, x, 32u, wall, 300.0f);
            expectVacuum(world, x + 2u, 34u);
            expectCell(world, x + 95u, 111u, wall, 300.0f);
            expectCell(world, x + 48u, 110u, wall, 300.0f);
            expectCell(world, x + 48u, 111u, wall, 300.0f);
        }

        // Thermal and PBR swatches, slab and floor.
        expectCell(world, 432u, 256u, wall, 300.0f);
        expectCell(world, 751u, 257u, wall, 300.0f);
        expectVacuum(world, 432u, 258u);
        constexpr std::array<float, 5u> hot_temperatures{300.0f, 1500.0f, 3000.0f, 6500.0f, 10000.0f};
        for (u32 index = 0u; index < hot_temperatures.size(); ++index) {
            expectCell(world, 448u + 56u * index, 276u, hot, hot_temperatures[index]);
            expectCell(world, 459u + 56u * index, 287u, hot, hot_temperatures[index]);
            expectVacuum(world, 460u + 56u * index, 287u);
        }
        for (u32 index = 0u; index < 4u; ++index) {
            expectCell(world, 448u + 72u * index, 336u, pbr[index], 300.0f);
            expectCell(world, 467u + 72u * index, 355u, pbr[index], 300.0f);
            expectVacuum(world, 468u + 72u * index, 355u);
        }
        expectCell(world, 0u, 0u, wall, 300.0f);
        expectCell(world, 1023u, 1u, wall, 300.0f);
        expectVacuum(world, 0u, 2u);
        expectVacuum(world, 512u, 1023u);

        // Normal controlled-actor start above the floor in the open passage.
        const double cell_metres = kFineCellMetres;
        PPR_TEST_ASSERT(std::abs(world.generated().m_start.m_spawn_x_m - 744.5 * cell_metres) < 1.0e-9);
        PPR_TEST_ASSERT(std::abs(world.generated().m_start.m_spawn_y_m - 16.5 * cell_metres) < 1.0e-9);
        PPR_TEST_ASSERT(std::abs(world.generated().m_start.m_floor_y_m - 2.0 * cell_metres) < 1.0e-9);

        // Material authoring values from the design specification.
        const auto &catalog = world.catalog();
        const auto *const seal = catalog.findMaterial("lab_seal");
        const auto *const wall_material = catalog.findMaterial("lab_wall");
        const auto *const red_material = catalog.findMaterial("lab_red");
        const auto *const green_material = catalog.findMaterial("lab_green");
        const auto *const emitter_material = catalog.findMaterial("lab_emitter");
        const auto *const glass_material = catalog.findMaterial("glass");
        const auto *const hot_material = catalog.findMaterial("lab_hot_metal");
        const auto *const magma_material = catalog.findMaterial("lab_magma");
        const auto *const water_material = catalog.findMaterial("water");
        PPR_TEST_ASSERT(
            seal and
            wall_material and
            red_material and
            green_material and
            emitter_material and
            glass_material and
            hot_material and
            magma_material and
            water_material);

        expectLinearColor(seal->m_color_rgba, 0.6, 0.6, 0.6);
        PPR_TEST_ASSERT(seal->m_numeric_id == wall and seal->m_representation == EMaterialRepresentation::terrain);
        PPR_TEST_ASSERT(seal->m_phase == EMaterialPhase::solid and seal->m_diggable == false);
        PPR_TEST_ASSERT(seal->m_alpha_mode == EMaterialAlphaMode::opaque and not seal->m_particle_optics);
        PPR_TEST_ASSERT(seal->m_transport and seal->m_transport->m_model == EMaterialOpticalModel::opaque);
        // Keep the seal in the authored opaque representation. HRC supplies
        // its equivalent extinction; only absorbing rows author a sigma.
        PPR_TEST_ASSERT(seal->m_transport->m_sigma_r_per_m == 0.0);
        PPR_TEST_ASSERT(seal->m_transport->m_sigma_g_per_m == 0.0);
        PPR_TEST_ASSERT(seal->m_transport->m_sigma_b_per_m == 0.0);
        PPR_TEST_ASSERT(seal->m_emissive_rgb == std::array{0.0, 0.0, 0.0});

        for (const std::string_view name: {"bedrock", "masonry"}) {
            const auto *const sink = catalog.findMaterial(name);
            PPR_TEST_ASSERT(sink and not sink->m_particle_optics and sink->m_transport);
            PPR_TEST_ASSERT(sink->m_transport->m_model == EMaterialOpticalModel::absorbing);
            PPR_TEST_ASSERT(sink->m_transport->m_sigma_r_per_m * cell_metres >= 8.0);
            PPR_TEST_ASSERT(sink->m_transport->m_sigma_g_per_m * cell_metres >= 8.0);
            PPR_TEST_ASSERT(sink->m_transport->m_sigma_b_per_m * cell_metres >= 8.0);
        }

        expectLinearColor(wall_material->m_color_rgba, 0.6, 0.6, 0.6);
        PPR_TEST_ASSERT(wall_material->m_metallic == 0.0 and wall_material->m_roughness == 0.8);
        PPR_TEST_ASSERT(wall_material->m_ior == 1.5 and wall_material->m_alpha_mode == EMaterialAlphaMode::opaque);
        // The terrain form stays opaque and publishes a translucent dug-particle form.
        PPR_TEST_ASSERT(wall_material->m_transport.has_value());
        PPR_TEST_ASSERT(wall_material->m_transport->m_model == EMaterialOpticalModel::opaque);
        PPR_TEST_ASSERT(wall_material->m_particle_optics.has_value());
        PPR_TEST_ASSERT(wall_material->m_particle_optics->m_opacity > 0.0);
        PPR_TEST_ASSERT(wall_material->m_particle_optics->m_opacity < 1.0);
        PPR_TEST_ASSERT(wall_material->m_particle_optics->m_sigma_r_per_m > 0.0);
        PPR_TEST_ASSERT(wall_material->m_particle_optics->m_sigma_r_per_m * cell_metres < 8.0);
        PPR_TEST_ASSERT(wall_material->m_particle_optics->m_sigma_g_per_m * cell_metres < 8.0);
        PPR_TEST_ASSERT(wall_material->m_particle_optics->m_sigma_b_per_m * cell_metres < 8.0);
        PPR_TEST_ASSERT(wall_material->m_albedo_texture and wall_material->m_albedo_texture->ends_with(":lab_white"));
        PPR_TEST_ASSERT(
            wall_material->m_normal_texture and wall_material->m_normal_texture->ends_with(":lab_flat_normal"));
        PPR_TEST_ASSERT(wall_material->m_emissive_strength == 1.0 and wall_material->m_emissive_rgb[0u] == 0.0);
        PPR_TEST_ASSERT(wall_material->m_emissive_rgb[1u] == 0.0 and wall_material->m_emissive_rgb[2u] == 0.0);

        expectLinearColor(red_material->m_color_rgba, 0.7, 0.05, 0.05);
        expectLinearColor(green_material->m_color_rgba, 0.05, 0.7, 0.05);
        expectLinearColor(emitter_material->m_color_rgba, 0.6, 0.6, 0.6);

        PPR_TEST_ASSERT(emitter_material->m_emissive_rgb == std::array{1.0, 0.7, 0.35});
        PPR_TEST_ASSERT(emitter_material->m_emissive_strength == 8.0);
        PPR_TEST_ASSERT(
            emitter_material->m_numeric_id == emitter and
            wall_material->m_numeric_id != wall and
            red_material->m_numeric_id == red and
            green_material->m_numeric_id == green);
        PPR_TEST_ASSERT(wall_material->m_diggable == true);
        expectCell(world, 127u, 344u, wall, 300.0f);
        expectCell(world, 128u, 344u, wall, 300.0f);
        expectCell(world, 724u, 40u, wall_material->m_numeric_id, 300.0f);
        expectCell(world, 725u, 55u, wall_material->m_numeric_id, 300.0f);
        expectVacuum(world, 726u, 55u);

        PPR_TEST_ASSERT(glass_material->m_alpha_mode == EMaterialAlphaMode::blend);
        PPR_TEST_ASSERT(glass_material->m_surface_texture and glass_material->m_albedo_texture);
        PPR_TEST_ASSERT(glass_material->m_normal_texture and glass_material->m_refraction_depth_m > 0.0);
        PPR_TEST_ASSERT(
            glass_material->m_transport and glass_material->m_transport->m_model == EMaterialOpticalModel::absorbing);
        PPR_TEST_ASSERT(glass_material->m_transport->m_sigma_r_per_m > 0.0);

        // Ordinary clear glass retains its receive-only lighting behavior.
        PPR_TEST_ASSERT(glass_material->m_emissive_strength == 0.0);
        PPR_TEST_ASSERT(
            lighting::receiveOnlyCell(
                kGridSurfaceOpticalBlend, static_cast<float>(glass_material->m_emissive_strength)));

        // Ordinary basin water transmits and absorbs light without emitting it.
        PPR_TEST_ASSERT(water_material->m_representation == EMaterialRepresentation::particle);
        PPR_TEST_ASSERT(water_material->m_phase == EMaterialPhase::liquid);
        PPR_TEST_ASSERT(water_material->m_alpha_mode == EMaterialAlphaMode::blend);
        PPR_TEST_ASSERT(water_material->m_ior > 1.0 and water_material->m_refraction_depth_m > 0.0);
        PPR_TEST_ASSERT(
            water_material->m_transport and water_material->m_transport->m_model == EMaterialOpticalModel::absorbing);
        PPR_TEST_ASSERT(water_material->m_emissive_rgb == std::array{0.0, 0.0, 0.0});
        PPR_TEST_ASSERT(
            lighting::receiveOnlyCell(
                kGridSurfaceOpticalBlend, static_cast<float>(water_material->m_emissive_strength)));

        PPR_TEST_ASSERT(hot_material->m_diggable == true);
        expectCell(world, 511u, 276u, hot, 1500.0f);
        expectCell(world, 512u, 276u, hot, 1500.0f);
        expectLinearColor(hot_material->m_color_rgba, 0.7, 0.7, 0.7);
        PPR_TEST_ASSERT(hot_material->m_metallic == 1.0 and hot_material->m_roughness == 0.4);

        constexpr std::array<std::pair<double, double>, 4u> pbr_values{
            std::pair{0.2, 0.0}, std::pair{0.8, 0.0}, std::pair{0.2, 1.0}, std::pair{0.8, 1.0}};
        for (u32 index = 0u; index < pbr_values.size(); ++index) {
            const auto *const material = catalog.findMaterial("lab_pbr_" + std::to_string(index));
            PPR_TEST_ASSERT(material != nullptr);
            PPR_TEST_ASSERT(std::abs(material->m_roughness - pbr_values[index].first) < 1.0e-12);
            PPR_TEST_ASSERT(std::abs(material->m_metallic - pbr_values[index].second) < 1.0e-12);
            PPR_TEST_ASSERT(material->m_albedo_texture and material->m_albedo_texture->ends_with(":bay_tread_albedo"));
            PPR_TEST_ASSERT(material->m_normal_texture and material->m_normal_texture->ends_with(":bay_tread_normal"));
            PPR_TEST_ASSERT(material->m_texture_period_m == 2.0 and material->m_normal_scale == 1.0);
            expectLinearColor(material->m_color_rgba, 1.0, 1.0, 1.0);
        }

        PPR_TEST_ASSERT(magma_material->m_representation == EMaterialRepresentation::particle);
        PPR_TEST_ASSERT(magma_material->m_phase == EMaterialPhase::liquid);
        PPR_TEST_ASSERT(magma_material->m_emissive_rgb == std::array{1.0, 0.25, 0.02});
        PPR_TEST_ASSERT(magma_material->m_emissive_strength == 8.0);
        PPR_TEST_ASSERT(magma_material->m_transport.has_value());
        PPR_TEST_ASSERT(magma_material->m_transport->m_model == EMaterialOpticalModel::absorbing);
        PPR_TEST_ASSERT(magma_material->m_alpha_mode == EMaterialAlphaMode::blend);
        PPR_TEST_ASSERT((magma_material->m_color_rgba & 0xffu) == 0xC0u);
        PPR_TEST_ASSERT(magma_material->m_transport->m_sigma_r_per_m > 0.0);

        const auto *const oxygen_material = catalog.findMaterial("oxygen");
        PPR_TEST_ASSERT(oxygen_material != nullptr);
        PPR_TEST_ASSERT(
            oxygen_material->m_emissive_rgb[0u] == 0.0 and
            oxygen_material->m_emissive_rgb[1u] == 0.0 and
            oxygen_material->m_emissive_rgb[2u] == 0.0);
    };

    // ------------------------------------------------------------------
    // Cornell proof room
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (cornell_proof_room_is_a_closed_shell_with_a_vacuum_interior) {
        auto prepared = prepareLab();
        PPR_TEST_ASSERT(prepared.has_value());
        const auto &world = *prepared;

        const u16 wall = materialId(world, "lab_seal");
        const u16 red = materialId(world, "lab_red");
        const u16 green = materialId(world, "lab_green");
        const u16 emitter = materialId(world, "lab_emitter");

        // Outer shell corners and both colored inner liners.
        expectCell(world, 800u, 256u, wall, 300.0f);
        expectCell(world, 847u, 256u, wall, 300.0f);
        expectCell(world, 800u, 303u, wall, 300.0f);
        expectCell(world, 847u, 303u, wall, 300.0f);
        expectCell(world, 802u, 258u, red, 300.0f);
        expectCell(world, 803u, 301u, red, 300.0f);
        expectCell(world, 844u, 258u, green, 300.0f);
        expectCell(world, 845u, 301u, green, 300.0f);

        // The neutral floor and ceiling stay continuous behind the liners.
        expectCell(world, 802u, 256u, wall, 300.0f);
        expectCell(world, 845u, 257u, wall, 300.0f);
        expectCell(world, 802u, 302u, wall, 300.0f);
        expectCell(world, 845u, 303u, wall, 300.0f);

        // The 24×2 ceiling emitter band is inside the neutral ceiling.
        expectCell(world, 812u, 300u, emitter, 300.0f);
        expectCell(world, 835u, 300u, emitter, 300.0f);
        expectCell(world, 812u, 301u, emitter, 300.0f);
        expectCell(world, 835u, 301u, emitter, 300.0f);
        expectVacuum(world, 811u, 300u);
        expectVacuum(world, 836u, 301u);

        // The floor block and the floating cube.
        expectCell(world, 815u, 258u, wall, 300.0f);
        expectCell(world, 820u, 263u, wall, 300.0f);
        expectCell(world, 830u, 277u, wall, 300.0f);
        expectCell(world, 834u, 281u, wall, 300.0f);
        expectVacuum(world, 821u, 263u);
        expectVacuum(world, 835u, 281u);

        // The interior stays vacuum around and between the blocks.
        expectVacuum(world, 804u, 258u);
        expectVacuum(world, 843u, 301u);
        expectVacuum(world, 810u, 290u);
        expectVacuum(world, 828u, 270u);

        // The two-cell shell ring is a closed solid set of lab materials: no
        // vacuum and no particle-owned cell can leak the enclosure.
        u32 ring_cells = 0u;
        for (u32 y = 256u; y < 304u; ++y) {
            for (u32 x = 800u; x < 848u; ++x) {
                const bool ring = x < 802u or x >= 846u or y < 258u or y >= 302u;
                if (not ring) {
                    continue;
                }

                expectCell(world, x, y, wall, 300.0f);
                ++ring_cells;
            }
        }
        PPR_TEST_ASSERT(ring_cells == 48u * 48u - 44u * 44u);

        _.log(
            std::format("LIGHTING_LAB cornell shell=48x48 interior=44x44 ring_cells={} emitter_band=24x2", ring_cells));
    };

    // ------------------------------------------------------------------
    // HRC transmission and shadow stations
    // ------------------------------------------------------------------

    const MaterialDefinition &expectLabLamp(
        const ContentCatalog &catalog, const u16 id, const std::array<double, 3u> rgb, const double strength = 8.0) {
        const auto *const lamp = catalog.findMaterial(id);
        PPR_TEST_ASSERT(lamp != nullptr);
        PPR_TEST_ASSERT(lamp->m_representation == EMaterialRepresentation::terrain and lamp->m_diggable == false);
        PPR_TEST_ASSERT(lamp->m_alpha_mode == EMaterialAlphaMode::opaque and not lamp->m_particle_optics);
        PPR_TEST_ASSERT(lamp->m_emissive_rgb == rgb and lamp->m_emissive_strength == strength);
        PPR_TEST_ASSERT(lamp->m_transport and lamp->m_transport->m_model == EMaterialOpticalModel::opaque);
        return *lamp;
    }

    PPR_UNIT_TEST (aperture_rooms_have_rainbow_lighting_and_glass_bands) {
        auto prepared = prepareLab();
        PPR_TEST_ASSERT(prepared.has_value());
        const auto &world = *prepared;
        const auto &catalog = world.catalog();

        expectVacuum(world, 52u, 560u);
        expectVacuum(world, 59u, 567u);
        const u16 seal = materialId(world, "lab_seal");
        const u16 white = materialId(world, "lab_pile_lamp");
        expectLabLamp(catalog, white, {1.0, 1.0, 1.0});

        constexpr std::array<std::string_view, 6u> hues{"red", "orange", "yellow", "green", "blue", "violet"};
        constexpr std::array lamp_rgb{
            std::array{1.0, 0.02, 0.01}, std::array{1.0, 0.24, 0.015}, std::array{1.0, 0.86, 0.02},
            std::array{0.035, 1.0, 0.07}, std::array{0.025, 0.14, 1.0}, std::array{0.48, 0.045, 1.0}};
        constexpr std::array glass_sigma{
            std::array{0.08, 2.4, 2.7}, std::array{0.07, 0.9, 2.8}, std::array{0.08, 0.15, 2.5},
            std::array{2.1, 0.08, 2.1}, std::array{2.45, 1.75, 0.08}, std::array{0.70, 2.5, 0.10}};

        for (u32 band = 0u; band < hues.size(); ++band) {
            const u16 lamp = materialId(world, std::format("lab_lamp_{}", hues[band]));
            const u16 glass = materialId(world, std::format("lab_glass_{}", hues[band]));
            expectLabLamp(catalog, lamp, lamp_rgb[band], 4.0);

            const auto *const pane = catalog.findMaterial(glass);
            PPR_TEST_ASSERT(pane != nullptr and pane->m_representation == EMaterialRepresentation::terrain);
            PPR_TEST_ASSERT(pane->m_alpha_mode == EMaterialAlphaMode::blend and not pane->m_particle_optics);
            PPR_TEST_ASSERT(pane->m_emissive_rgb == std::array{0.0, 0.0, 0.0});
            PPR_TEST_ASSERT(
                not lighting::receiveOnlyCell(kGridSurfaceOpticalBlend, static_cast<float>(pane->m_emissive_strength)));
            PPR_TEST_ASSERT(pane->m_transport and pane->m_transport->m_model == EMaterialOpticalModel::absorbing);
            const auto &transport = *pane->m_transport;
            PPR_TEST_ASSERT(
                std::array{transport.m_sigma_r_per_m, transport.m_sigma_g_per_m, transport.m_sigma_b_per_m} ==
                glass_sigma[band]);

            // The sequence is red at the top and violet at the bottom.
            for (u32 y = 580u - 8u * band; y < 588u - 8u * band; ++y) {
                expectCell(world, 33u, y, seal, 300.0f);
                for (u32 x = 34u; x < 42u; ++x) {
                    expectCell(world, x, y, lamp, 300.0f);
                }

                expectVacuum(world, 42u, y);
            }

            for (u32 y = 572u - 4u * band; y < 576u - 4u * band; ++y) {
                expectCell(world, 503u, y, glass, 300.0f);
                expectCell(world, 504u, y, glass, 300.0f);
                expectVacuum(world, 502u, y);
                expectVacuum(world, 505u, y);
            }
        }

        for (u32 y = 552u; y < 576u; ++y) {
            expectVacuum(world, 451u, y);
            for (u32 x = 452u; x < 460u; ++x) {
                expectCell(world, x, y, white, 300.0f);
            }

            expectVacuum(world, 460u, y);
        }

        for (u32 x = 34u; x < 42u; ++x) {
            expectVacuum(world, x, 539u);
            expectVacuum(world, x, 588u);
        }

        for (u32 x = 452u; x < 460u; ++x) {
            expectVacuum(world, x, 551u);
            expectVacuum(world, x, 576u);
        }
    };

    PPR_UNIT_TEST (colored_panes_participate_without_emitting_and_preserve_distinct_channels) {
        auto prepared = prepareLab();
        PPR_TEST_ASSERT(prepared.has_value());
        const auto &world = *prepared;
        const auto &catalog = world.catalog();
        const u16 amber = materialId(world, "lab_spectrum_lamp");
        const u16 teal = materialId(world, "lab_pillar_lamp_teal");
        const u16 violet = materialId(world, "lab_pillar_lamp_violet");
        const u16 seal = materialId(world, "lab_seal");
        const u16 warm = materialId(world, "lab_pane_warm");
        const u16 cool = materialId(world, "lab_pane_cool");

        expectCell(world, 832u, 768u, seal, 300.0f);
        expectCell(world, 975u, 879u, seal, 300.0f);
        expectRoomSeal(world, seal, 832u, 768u);
        expectVacuum(world, 902u, 822u);
        expectVacuum(world, 906u, 826u);
        expectVacuum(world, 910u, 824u);
        expectVacuum(world, 944u, 824u);
        expectVacuum(world, 904u, 854u);
        expectVacuum(world, 904u, 793u);

        for (u32 row = 0u; row < 6u; ++row) {
            expectCell(world, 880u, 848u + row, warm, 300.0f);
            expectCell(world, 927u, 848u + row, warm, 300.0f);
            expectCell(world, 904u, 848u + row, warm, 300.0f);
            expectCell(world, 880u, 794u + row, cool, 300.0f);
            expectCell(world, 927u, 794u + row, cool, 300.0f);
            expectCell(world, 904u, 794u + row, cool, 300.0f);
        }

        // Three separated emitters below the roof give the panes distinct
        // incident spectra. Everywhere else outside the panes is open volume.
        for (u32 y = 770u; y < 878u; ++y) {
            for (u32 x = 834u; x < 974u; ++x) {
                const bool pane_span = x >= 880u and x < 928u;
                if (y >= 876u and x >= 872u and x < 884u) {
                    expectCell(world, x, y, amber, 300.0f);
                } else if (y >= 876u and x >= 898u and x < 910u) {
                    expectCell(world, x, y, teal, 300.0f);
                } else if (y >= 876u and x >= 924u and x < 936u) {
                    expectCell(world, x, y, violet, 300.0f);
                } else if (pane_span and y >= 848u and y < 854u) {
                    expectCell(world, x, y, warm, 300.0f);
                } else if (pane_span and y >= 794u and y < 800u) {
                    expectCell(world, x, y, cool, 300.0f);
                } else {
                    expectVacuum(world, x, y);
                }
            }
        }

        const auto &source = expectLabLamp(catalog, amber, {1.0, 0.68, 0.35});
        expectLabLamp(catalog, teal, {0.12, 1.0, 0.70});
        expectLabLamp(catalog, violet, {0.50, 0.18, 1.0});

        const auto *const profile = catalog.findWorld(world.descriptor().m_profile);
        PPR_TEST_ASSERT(profile != nullptr and profile->m_default_wall_material_id == seal);
        config::Diagnostics diagnostics;
        auto request = ContentPresentationRequest::start(
            world.catalogOwner(), asset::RequestGeneration{1u}, context::background(), diagnostics);
        PPR_TEST_ASSERT(request.has_value());
        const auto presentation = request->finish(diagnostics);
        PPR_TEST_ASSERT(presentation.has_value());

        const auto packet = captureCatalogPresentation(
            **presentation, world.descriptor().m_profile, profile->m_default_wall_material_id,
            world.descriptor().m_metric.m_cells_per_metre, world.descriptor().m_metric.m_reference_thickness_m);
        PPR_TEST_ASSERT(packet.has_value());
        const auto visual_for = [&](const u16 material) -> const GridTerrainVisual & {
            const auto it = std::ranges::find(packet->m_terrain_visuals, material, &GridTerrainVisual::m_material_id);
            PPR_TEST_ASSERT(it != packet->m_terrain_visuals.end());
            return *it;
        };
        const auto &seal_visual = visual_for(seal);
        PPR_TEST_ASSERT(seal_visual.m_transport_model == kGridTransportOpaqueV1);
        PPR_TEST_ASSERT((seal_visual.m_surface_flags & (kGridSurfaceParticleForm | kGridSurfaceOpticalBlend)) == 0u);

        const auto transmission = [&](const u16 id, const std::array<double, 3u> sigma) {
            const auto *const pane = catalog.findMaterial(id);
            PPR_TEST_ASSERT(pane != nullptr);
            PPR_TEST_ASSERT(pane->m_representation == EMaterialRepresentation::terrain and pane->m_diggable == false);
            PPR_TEST_ASSERT(pane->m_alpha_mode == EMaterialAlphaMode::blend and not pane->m_particle_optics);
            PPR_TEST_ASSERT(pane->m_emissive_rgb == std::array{0.0, 0.0, 0.0});
            PPR_TEST_ASSERT(pane->m_emissive_strength == 1.0);
            PPR_TEST_ASSERT(pane->m_transport and pane->m_transport->m_model == EMaterialOpticalModel::absorbing);
            const auto &transport = *pane->m_transport;
            PPR_TEST_ASSERT(
                std::array{transport.m_sigma_r_per_m, transport.m_sigma_g_per_m, transport.m_sigma_b_per_m} == sigma);

            const auto &visual = visual_for(id);
            PPR_TEST_ASSERT(visual.m_transport_model == kGridTransportAbsorbingV1);
            PPR_TEST_ASSERT((visual.m_surface_flags & kGridSurfaceOpticalBlend) != 0u);
            PPR_TEST_ASSERT((visual.m_surface_flags & kGridSurfaceParticleForm) == 0u);
            PPR_TEST_ASSERT(not lighting::receiveOnlyCell(visual.m_surface_flags, visual.m_emissive_strength));
            for (u32 channel = 0u; channel < sigma.size(); ++channel) {
                PPR_TEST_ASSERT(visual.m_sigma_per_m[channel] == static_cast<float>(sigma[channel]));
            }

            const auto emission = gridSourceMaterial(visual, float3{1.0f, 1.0f, 1.0f});
            PPR_TEST_ASSERT(emission and emission->m_emission == 0u);

            const double metres = 6.0 * world.generated().m_plan.recipe().m_cell_size_m;
            return std::array{
                std::exp(-metres * transport.m_sigma_r_per_m), std::exp(-metres * transport.m_sigma_g_per_m),
                std::exp(-metres * transport.m_sigma_b_per_m)};
        };
        const auto north = transmission(warm, {0.02, 0.32, 0.70});
        const auto south = transmission(cool, {0.56, 0.12, 0.025});
        PPR_TEST_ASSERT(north[0u] > north[1u] and north[1u] > north[2u]);
        PPR_TEST_ASSERT(south[2u] > south[1u] and south[1u] > south[0u]);

        // In isolation the panes shift the same amber spectrum in opposite
        // directions. The open side paths can illuminate the lower pane
        // without first crossing the upper one.
        const auto &rgb = source.m_emissive_rgb;
        PPR_TEST_ASSERT(rgb[0u] * north[0u] > rgb[1u] * north[1u]);
        PPR_TEST_ASSERT(rgb[0u] * south[0u] < rgb[1u] * south[1u]);
        PPR_TEST_ASSERT(rgb[2u] * north[2u] < rgb[2u] * south[2u]);
    };

    PPR_UNIT_TEST (colored_lamps_have_concentric_transparent_and_opaque_pillar_rings) {
        auto prepared = prepareLab();
        PPR_TEST_ASSERT(prepared.has_value());
        const auto &world = *prepared;
        const auto &catalog = world.catalog();
        const u16 lamp = materialId(world, "lab_spectrum_lamp");
        const u16 teal = materialId(world, "lab_pillar_lamp_teal");
        const u16 violet = materialId(world, "lab_pillar_lamp_violet");
        const u16 seal = materialId(world, "lab_seal");
        const u16 quartz = materialId(world, "clear_quartz");
        const u16 ice = materialId(world, "ice");
        const u16 polluted_ice = materialId(world, "polluted_ice");
        const u16 crystal = materialId(world, "crystal");
        const u16 red_glass = materialId(world, "lab_red_glass");
        const u16 amber_glass = materialId(world, "lab_amber_glass");

        expectLabLamp(catalog, lamp, {1.0, 0.68, 0.35});
        expectLabLamp(catalog, teal, {0.12, 1.0, 0.70});
        expectLabLamp(catalog, violet, {0.50, 0.18, 1.0});
        PPR_TEST_ASSERT(lamp != teal and teal != violet and lamp != violet);

        const auto *const outer = catalog.findMaterial(seal);
        PPR_TEST_ASSERT(outer != nullptr and not outer->m_particle_optics);
        PPR_TEST_ASSERT(outer->m_alpha_mode == EMaterialAlphaMode::opaque);
        PPR_TEST_ASSERT(outer->m_transport and outer->m_transport->m_model == EMaterialOpticalModel::opaque);

        const double width_m = 5.0 * world.generated().m_plan.recipe().m_cell_size_m;
        const auto transmission = [&](const u16 id) {
            const auto *const inner = catalog.findMaterial(id);
            PPR_TEST_ASSERT(inner != nullptr and inner->m_representation == EMaterialRepresentation::terrain);
            PPR_TEST_ASSERT(inner->m_alpha_mode == EMaterialAlphaMode::blend);
            PPR_TEST_ASSERT(inner->m_surface_texture and inner->m_albedo_texture);
            PPR_TEST_ASSERT(inner->m_normal_texture and inner->m_refraction_depth_m > 0.0);

            PPR_TEST_ASSERT(not lighting::receiveOnlyCell(
                kGridSurfaceOpticalBlend, static_cast<float>(inner->m_emissive_strength)));
            PPR_TEST_ASSERT(inner->m_transport and inner->m_transport->m_model == EMaterialOpticalModel::absorbing);

            const auto &sigma = *inner->m_transport;
            return std::array{
                std::exp(-width_m * sigma.m_sigma_r_per_m), std::exp(-width_m * sigma.m_sigma_g_per_m),
                std::exp(-width_m * sigma.m_sigma_b_per_m)};
        };

        const auto clear = transmission(quartz);
        const auto cool = transmission(ice);
        const auto green = transmission(polluted_ice);
        const auto violet_filter = transmission(crystal);
        const auto red_filter = transmission(red_glass);
        const auto amber_filter = transmission(amber_glass);
        PPR_TEST_ASSERT(std::ranges::min(clear) > 0.9 and std::ranges::max(clear) - std::ranges::min(clear) < 0.05);
        PPR_TEST_ASSERT(cool[2u] > cool[1u] and cool[1u] > cool[0u]);
        PPR_TEST_ASSERT(green[1u] > std::max(green[0u], green[2u]) + 0.2);
        PPR_TEST_ASSERT(violet_filter[2u] > violet_filter[0u] and violet_filter[0u] > violet_filter[1u]);
        PPR_TEST_ASSERT(red_filter[0u] > 0.8 and std::max(red_filter[1u], red_filter[2u]) < 0.2);
        PPR_TEST_ASSERT(amber_filter[0u] > 0.8 and amber_filter[1u] > 0.5 and amber_filter[2u] < 0.2);

        expectCell(world, 832u, 512u, seal, 300.0f);
        expectCell(world, 975u, 623u, seal, 300.0f);
        expectRoomSeal(world, seal, 832u, 512u);
        expectVacuum(world, 904u, 566u);

        constexpr std::array centres{
            std::pair{876u, 568u}, std::pair{884u, 548u}, std::pair{904u, 540u}, std::pair{924u, 548u},
            std::pair{932u, 568u}, std::pair{924u, 588u}, std::pair{904u, 596u}, std::pair{884u, 588u}};
        for (const auto &[cx, cy]: centres) {
            for (u32 y = cy - 4u; y <= cy + 4u; ++y) {
                for (u32 x = cx - 4u; x <= cx + 4u; ++x) {
                    expectCell(world, x, y, seal, 300.0f);
                }
            }

            expectVacuum(world, cx - 5u, cy);
            expectVacuum(world, cx + 5u, cy);
            expectVacuum(world, cx, cy - 5u);
            expectVacuum(world, cx, cy + 5u);
        }

        const std::array inner_pillars{
            std::tuple{890u, 562u, polluted_ice}, std::tuple{898u, 554u, ice}, std::tuple{910u, 554u, crystal},
            std::tuple{918u, 562u, red_glass}, std::tuple{918u, 574u, polluted_ice}, std::tuple{910u, 582u, quartz},
            std::tuple{898u, 582u, crystal}, std::tuple{890u, 574u, amber_glass}};

        // Check both ring footprints, the material placements, the lamps and the vacuum gaps.
        const auto within = [](const u32 x, const u32 y, const u32 cx, const u32 cy, const u32 radius) {
            return x + radius >= cx and x <= cx + radius and y + radius >= cy and y <= cy + radius;
        };

        for (u32 y = 514u; y < 622u; ++y) {
            for (u32 x = 834u; x < 974u; ++x) {
                const auto in_outer_ring = [&](const auto &centre) {
                    return within(x, y, centre.first, centre.second, 4u);
                };
                const auto inner = std::ranges::find_if(inner_pillars, [&](const auto &pillar) {
                    const auto &[cx, cy, material] = pillar;
                    return within(x, y, cx, cy, 2u);
                });

                if (within(x, y, 906u, 571u, 2u)) {
                    expectCell(world, x, y, lamp, 300.0f);
                } else if (within(x, y, 898u, 565u, 1u)) {
                    expectCell(world, x, y, teal, 300.0f);
                } else if (within(x, y, 910u, 561u, 1u)) {
                    expectCell(world, x, y, violet, 300.0f);
                } else if (inner != inner_pillars.end()) {
                    expectCell(world, x, y, std::get<2u>(*inner), 300.0f);
                } else if (std::ranges::any_of(centres, in_outer_ring)) {
                    expectCell(world, x, y, seal, 300.0f);
                } else {
                    expectVacuum(world, x, y);
                }
            }
        }
    };

    PPR_UNIT_TEST (white_lamp_illuminates_a_fixed_pile_of_occupied_translucent_cells) {
        auto prepared = prepareLab();
        PPR_TEST_ASSERT(prepared.has_value());
        const auto &world = *prepared;
        const auto &catalog = world.catalog();
        const u16 lamp = materialId(world, "lab_pile_lamp");
        const u16 seal = materialId(world, "lab_seal");
        const u16 warm = materialId(world, "lab_pane_warm");
        const u16 cool = materialId(world, "lab_pane_cool");

        expectLabLamp(catalog, lamp, {1.0, 1.0, 1.0});
        PPR_TEST_ASSERT(lamp != materialId(world, "lab_spectrum_lamp"));
        for (const auto &[id, rgba]: {std::pair{warm, 0xF8BE5A70u}, std::pair{cool, 0x62CFEC70u}}) {
            const auto *const material = catalog.findMaterial(id);
            PPR_TEST_ASSERT(material != nullptr);
            PPR_TEST_ASSERT(material->m_color_rgba == rgba and material->m_alpha_mode == EMaterialAlphaMode::blend);
            PPR_TEST_ASSERT(material->m_emissive_rgb == std::array{0.0, 0.0, 0.0});
            PPR_TEST_ASSERT(material->m_emissive_strength == 1.0);
            PPR_TEST_ASSERT(
                material->m_transport and material->m_transport->m_model == EMaterialOpticalModel::absorbing);
        }

        constexpr std::array<std::string_view, 3u> layers{"wcwcwcw", "cwcwc", "wcw"};
        for (u32 y = 256u; y < 312u; ++y) {
            for (u32 x = 876u; x < 964u; ++x) {
                if (x < 878u or x >= 962u or y < 258u or y >= 310u) {
                    expectCell(world, x, y, seal, 300.0f);
                } else if (x >= 918u and x <= 922u and y >= 296u and y <= 300u) {
                    expectCell(world, x, y, lamp, 300.0f);
                } else if (y >= 264u and y < 282u) {
                    const u32 layer = (y - 264u) / 6u;
                    const u32 left = 899u + 6u * layer;
                    if (x < left or x >= left + 6u * layers[layer].size()) {
                        expectVacuum(world, x, y);
                    } else {
                        const auto color = layers[layer][(x - left) / 6u];
                        expectCell(world, x, y, color == 'w' ? warm : cool, 300.0f);
                    }
                } else {
                    expectVacuum(world, x, y);
                }
            }
        }
    };

    // ------------------------------------------------------------------
    // particle seeds
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (basins_and_gas_seed_exact_particle_columns) {
        auto prepared = prepareLab();
        PPR_TEST_ASSERT(prepared.has_value());
        const auto &world = *prepared;
        const auto &recipe = world.generated().m_plan.recipe();
        auto seeded = sim::seedMatterParticles(world.generated().m_matter, world.generated().m_grid, recipe);
        PPR_TEST_ASSERT(seeded.has_value());

        const auto particles = sortedParticles(*seeded);
        PPR_TEST_ASSERT(particles.size() == 3u * 3072u + 2u * 1536u + 2u * 64u);
        PPR_TEST_ASSERT(seeded->m_chunks.size() > 0u);

        const u16 sand = materialId(world, "sand");
        const u16 water = materialId(world, "water");
        const u16 magma = materialId(world, "lab_magma");
        const u16 oxygen = materialId(world, "oxygen");
        const u16 steam = materialId(world, "steam");
        const u16 clay = materialId(world, "lab_clay");
        const u16 snow = materialId(world, "snow");
        const double cell = recipe.m_cell_size_m;
        const double sub_volume = cell * cell * recipe.m_reference_thickness_m / 4.0;
        constexpr std::array<double, 4u> offsets_x{0.25, 0.75, 0.25, 0.75};
        constexpr std::array<double, 4u> offsets_y{0.25, 0.25, 0.75, 0.75};

        std::size_t cursor = 0u;
        u64 expected_id = 1u;
        const auto expect_basin = [&](const u32 origin_x, const u32 width, const u16 material, const double temperature,
                                      const sim::EGenerationMatter phase) {
            for (u32 row = 0u; row < 16u; ++row) {
                for (u32 column = 0u; column < width; ++column) {
                    for (u32 sub = 0u; sub < 4u; ++sub) {
                        const auto &particle = particles[cursor++];
                        PPR_TEST_ASSERT(particle.m_id == expected_id++);
                        PPR_TEST_ASSERT(particle.m_material == material);
                        PPR_TEST_ASSERT(std::abs(particle.m_temperature_k - temperature) < 1.0e-9);
                        PPR_TEST_ASSERT(std::abs(particle.m_volume_m3 - sub_volume) < 1.0e-9);
                        const double expected_x = (static_cast<double>(origin_x + column) + offsets_x[sub]) * cell;
                        const double expected_y = (static_cast<double>(96u + row) + offsets_y[sub]) * cell;
                        PPR_TEST_ASSERT(std::abs(particle.m_x_m - expected_x) < 1.0e-12);
                        PPR_TEST_ASSERT(std::abs(particle.m_y_m - expected_y) < 1.0e-12);
                        PPR_TEST_ASSERT(particle.m_phase == phase);
                    }
                }
            }
        };
        expect_basin(56u, 48u, sand, 300.0, sim::EGenerationMatter::solid);
        expect_basin(176u, 48u, water, 300.0, sim::EGenerationMatter::liquid);
        expect_basin(296u, 48u, magma, 1800.0, sim::EGenerationMatter::liquid);

        const double gas_volume = cell * cell * recipe.m_reference_thickness_m;
        const auto expect_gas = [&](const double origin_x, const u16 material, const double temperature) {
            for (u32 row = 0u; row < 8u; ++row) {
                for (u32 column = 0u; column < 8u; ++column) {
                    const auto &particle = particles[cursor++];
                    PPR_TEST_ASSERT(particle.m_id == expected_id++);
                    PPR_TEST_ASSERT(particle.m_material == material);
                    PPR_TEST_ASSERT(particle.m_phase == sim::EGenerationMatter::gas);
                    PPR_TEST_ASSERT(std::abs(particle.m_temperature_k - temperature) < 1.0e-9);
                    PPR_TEST_ASSERT(std::abs(particle.m_volume_m3 - gas_volume) < 1.0e-12);
                    PPR_TEST_ASSERT(std::abs(particle.m_x_m - (origin_x + 2.0 * column + 0.5) * cell) < 1.0e-12);
                    PPR_TEST_ASSERT(std::abs(particle.m_y_m - (80.0 + 2.0 * row + 0.5) * cell) < 1.0e-12);
                }
            }
        };
        expect_gas(776.0, oxygen, 300.0);
        expect_basin(428u, 24u, clay, 300.0, sim::EGenerationMatter::solid);
        expect_basin(548u, 24u, snow, 260.0, sim::EGenerationMatter::solid);
        expect_gas(896.0, steam, 450.0);
        PPR_TEST_ASSERT(cursor == particles.size());

        // The recorded solver rejection (flag 256 / field 6) names row 4455. In
        // this deterministic sorted seeding that row is the second basin's water,
        // so the recoverable verdict is a transport-position condition and not a
        // magma or temperature one.
        constexpr std::size_t kRecordedRejectionRow = 4455u;
        constexpr double water_temperature = 300.0;
        PPR_TEST_ASSERT(kRecordedRejectionRow < particles.size());
        PPR_TEST_ASSERT(particles[kRecordedRejectionRow].m_material == water);
        PPR_TEST_ASSERT(std::abs(particles[kRecordedRejectionRow].m_temperature_k - water_temperature) < 1.0e-9);

        std::vector<u64> ids;
        ids.reserve(particles.size());
        for (const auto &particle: particles) {
            ids.push_back(particle.m_id);
        }
        PPR_TEST_ASSERT(std::ranges::adjacent_find(ids) == ids.end());

        // The ordinary one-cell guard rejects the four-fold basin cells;
        // admitted moving inventory accepts them.
        PPR_TEST_ASSERT(
            sim::validateMovingMatterParticles(
                *seeded, recipe.m_materials, recipe.m_cell_size_m, nullptr, recipe.m_reference_thickness_m,
                recipe.m_world_edge) == std::error_code{});
        PPR_TEST_ASSERT(
            sim::validateMatterParticles(
                *seeded, recipe.m_materials, recipe.m_cell_size_m, nullptr, recipe.m_reference_thickness_m,
                recipe.m_world_edge) != std::error_code{});

        auto state = makeMatterState(
            *seeded, recipe.m_cell_size_m, recipe.m_reference_thickness_m, kMatterGravityY, 1u, recipe.m_world_edge,
            &world.catalog());
        PPR_TEST_ASSERT(state.has_value());
        using Family = matter::ESourceMaterial;
        for (const auto &[material, family]:
            {std::pair{sand, Family::sand}, std::pair{water, Family::liquid}, std::pair{magma, Family::liquid},
                std::pair{clay, Family::cohesive}, std::pair{snow, Family::compacting}}) {
            const auto row = std::ranges::find(
                state->m_properties, material, &matter::GpuMaterialProperties::m_substance_id);
            PPR_TEST_ASSERT(row != state->m_properties.end());
            PPR_TEST_ASSERT(row->m_family == family);
            if (material == clay) {
                PPR_TEST_ASSERT(row->m_cohesion == 0.12f and row->m_cap == 0.5f and row->m_cohesion_hardening == 0.4f);
            }
        }

        PPR_TEST_ASSERT(state->m_gas.size() == 128u);
        for (const auto &particle: state->m_particles) {
            // The initial solver state carries zero displacement, which is the
            // zero-velocity starting condition; no velocity sidecar is seeded.
            PPR_TEST_ASSERT(particle.m_displacement_x == 0.0f and particle.m_displacement_y == 0.0f);
            PPR_TEST_ASSERT(particle.m_enabled == 1.0f);
        }
    };

    // ------------------------------------------------------------------
    // determinism
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (grid_matter_and_start_are_deterministic_across_seeds) {
        auto first = prepareLab(42u);
        auto second = prepareLab(7u);
        PPR_TEST_ASSERT(first.has_value() and second.has_value());
        const auto &a = *first;
        const auto &b = *second;
        PPR_TEST_ASSERT(a.descriptor().m_seed == 42u and b.descriptor().m_seed == 7u);

        const auto &grid_a = a.generated().m_grid;
        const auto &grid_b = b.generated().m_grid;
        for (u32 cy = 0u; cy < grid_a.chunksPerEdge(); ++cy) {
            for (u32 cx = 0u; cx < grid_a.chunksPerEdge(); ++cx) {
                const auto cells_a = grid_a.residentCells({cx, cy});
                const auto cells_b = grid_b.residentCells({cx, cy});
                PPR_TEST_ASSERT(cells_a.has_value() == cells_b.has_value());
                if (cells_a) {
                    PPR_TEST_ASSERT(std::ranges::equal(*cells_a, *cells_b));
                }
            }
        }

        PPR_TEST_ASSERT(a.generated().m_matter.m_regions.size() == b.generated().m_matter.m_regions.size());
        PPR_TEST_ASSERT(a.generated().m_matter.m_span_count == b.generated().m_matter.m_span_count);
        for (std::size_t index = 0u; index < a.generated().m_matter.m_regions.size(); ++index) {
            const auto &region_a = a.generated().m_matter.m_regions[index];
            const auto &region_b = b.generated().m_matter.m_regions[index];
            PPR_TEST_ASSERT(region_a.m_identity == region_b.m_identity);
            PPR_TEST_ASSERT(region_a.m_material == region_b.m_material);
            PPR_TEST_ASSERT(region_a.m_temperature_k == region_b.m_temperature_k);
            PPR_TEST_ASSERT(region_a.m_subdivision == region_b.m_subdivision);
            PPR_TEST_ASSERT(std::ranges::equal(region_a.m_spans, region_b.m_spans));
            PPR_TEST_ASSERT(region_a.m_volume_m3 == region_b.m_volume_m3);
            PPR_TEST_ASSERT(region_a.m_mass_kg == region_b.m_mass_kg);
        }

        PPR_TEST_ASSERT(
            a.generated().m_start.m_spawn_x_m == b.generated().m_start.m_spawn_x_m and
            a.generated().m_start.m_spawn_y_m == b.generated().m_start.m_spawn_y_m and
            a.generated().m_start.m_floor_y_m == b.generated().m_start.m_floor_y_m);
        PPR_TEST_ASSERT(a.generated().m_report.m_terrain_checksum == b.generated().m_report.m_terrain_checksum);
        // The output checksum records the explicitly requested seed identity.
        PPR_TEST_ASSERT(a.generated().m_report.m_output_checksum != b.generated().m_report.m_output_checksum);
        PPR_TEST_ASSERT(a.generated().m_plan.seed() == 42u and b.generated().m_plan.seed() == 7u);
    };

    // ------------------------------------------------------------------
    // checkpoint roundtrip
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (checkpoint_roundtrip_preserves_dug_rebuilt_and_evolved_state) {
        auto prepared = prepareLab();
        PPR_TEST_ASSERT(prepared.has_value());
        const auto catalog = prepared->catalogOwner();
        const u16 wall = materialId(*prepared, "lab_wall");

        auto driver = std::make_unique<ColonyDriver>();
        PPR_TEST_ASSERT(not driver->initPrepared(
            {.m_seed = 42u, .m_agent_count = 1u, .m_world_generation = 1u, .m_world_edge = kLightingLabEdge},
            std::move(*prepared)));
        PPR_DEFER {
            PPR_TEST_ASSERT(not driver->shutdown());
        };
        PPR_TEST_ASSERT(driver->particleCount() == 3u * 3072u + 2u * 1536u + 2u * 64u);
        PPR_TEST_ASSERT(driver->initialMatterBaselineValid());

        // The dig coupon exercises the ordinary edit without breaching a permanent room seal.
        constexpr sim::GlobalCellPos coupon_min{724u, 40u};
        PPR_TEST_ASSERT(driver->grid().getCell(coupon_min)->m_element == wall);
        PPR_TEST_ASSERT(not driver->requestDig(coupon_min, 2u, 16u));
        const auto period = TimeSpan{std::chrono::seconds{1}} / 60u;
        PPR_TEST_ASSERT(not driver->update(period * 3u));
        for (u32 slice = 0u; slice < 64u and not driver->captureReady(); ++slice) {
            PPR_TEST_ASSERT(not driver->update(period));
        }
        PPR_TEST_ASSERT(driver->captureReady());
        PPR_TEST_ASSERT(driver->grid().getCell(coupon_min)->m_element == 0u);
        PPR_TEST_ASSERT(driver->grid().getCell({725u, 55u})->m_element == 0u);

        auto checkpoint = captureWorldCheckpoint(*driver, driver->preparedWorld()->generated());
        PPR_TEST_ASSERT(checkpoint.has_value());
        const auto initial_particles = sortedParticles(checkpoint->m_particles);

        auto bytes = encodeWorldCheckpoint(*checkpoint, *catalog);
        PPR_TEST_ASSERT(bytes.has_value());
        auto decoded = decodeWorldCheckpoint(*bytes, *catalog);
        PPR_TEST_ASSERT(decoded.has_value());
        PPR_TEST_ASSERT(admitRenderedWorldCheckpoint(*decoded) == std::error_code{});
        auto unsupported = *decoded;
        unsupported.m_descriptor.m_world_edge = 2048u;
        PPR_TEST_ASSERT(admitRenderedWorldCheckpoint(unsupported) == std::errc::not_supported);
        const auto rejected = restoreRenderedWorldCheckpoint(catalog, std::move(unsupported), 2u);
        PPR_TEST_ASSERT(not rejected and rejected.error() == std::errc::not_supported);

        auto restored = restoreRenderedWorldCheckpoint(catalog, std::move(*decoded), 2u);
        PPR_TEST_ASSERT(restored.has_value());
        auto &dug = **restored;
        PPR_DEFER {
            PPR_TEST_ASSERT(not dug.shutdown());
        };
        PPR_TEST_ASSERT(dug.grid().getCell(coupon_min)->m_element == 0u);
        PPR_TEST_ASSERT(dug.grid().getCell({725u, 55u})->m_element == 0u);
        const auto restored_particles = sortedParticles(*dug.captureParticles());
        PPR_TEST_ASSERT(restored_particles.size() == initial_particles.size());
        for (std::size_t index = 0u; index < restored_particles.size(); ++index) {
            PPR_TEST_ASSERT(
                restored_particles[index].m_id == initial_particles[index].m_id and
                restored_particles[index].m_x_m == initial_particles[index].m_x_m and
                restored_particles[index].m_y_m == initial_particles[index].m_y_m and
                restored_particles[index].m_temperature_k == initial_particles[index].m_temperature_k);
        }

        // Rebuild the coupon through the ordinary grid edit primitive.
        for (u32 y = coupon_min.m_y; y < coupon_min.m_y + 16u; ++y) {
            for (u32 x = coupon_min.m_x; x < coupon_min.m_x + 2u; ++x) {
                PPR_TEST_ASSERT(not dug.grid().setCell({x, y}, {wall, 300.0f}));
            }
        }
        PPR_TEST_ASSERT(dug.grid().getCell(coupon_min)->m_element == wall);

        auto rebuilt = captureWorldCheckpoint(dug, dug.preparedWorld()->generated());
        PPR_TEST_ASSERT(rebuilt.has_value());

        // Stored evolved state: displace and heat a deterministic subset through
        // the same moving-particle columns a settled tick would publish.
        sim::MatterParticleSnapshot evolved{.m_next_id = rebuilt->m_particles.m_next_id};
        for (const auto &batch: rebuilt->m_particles.m_chunks) {
            Array<sim::MatterParticle> records;
            records.reserve(batch.records().size());
            for (auto particle: batch.records()) {
                if (particle.m_id % 257u == 0u) {
                    particle.m_x_m += 0.05;
                    particle.m_y_m += 0.02;
                    particle.m_temperature_k = 450.0;
                }
                records.push_back(particle);
            }
            evolved.m_chunks.push_back(
                {batch.m_position, std::make_shared<const Array<sim::MatterParticle>>(std::move(records))});
        }
        auto evolved_matter = makeMatterState(
            evolved, kFineCellMetres, kReferenceThicknessMetres, kMatterGravityY, 2u, kLightingLabEdge, catalog.get());
        PPR_TEST_ASSERT(evolved_matter.has_value());
        evolved_matter->m_identity.m_terrain_revision = 1u;
        auto expected = sortedParticles(evolved);
        rebuilt->m_particles = evolved;
        rebuilt->m_current_matter = std::move(*evolved_matter);

        auto rebuilt_bytes = encodeWorldCheckpoint(*rebuilt, *catalog);
        PPR_TEST_ASSERT(rebuilt_bytes.has_value());
        auto rebuilt_decoded = decodeWorldCheckpoint(*rebuilt_bytes, *catalog);
        PPR_TEST_ASSERT(rebuilt_decoded.has_value());
        auto evolved_restored = restoreWorldCheckpoint(catalog, std::move(*rebuilt_decoded), 3u);
        PPR_TEST_ASSERT(evolved_restored.has_value());
        auto &evolved_driver = **evolved_restored;
        PPR_DEFER {
            PPR_TEST_ASSERT(not evolved_driver.shutdown());
        };
        PPR_TEST_ASSERT(evolved_driver.grid().getCell(coupon_min)->m_element == wall);
        PPR_TEST_ASSERT(evolved_driver.grid().getCell({725u, 55u})->m_element == wall);

        auto current = evolved_driver.captureParticles();
        PPR_TEST_ASSERT(current.has_value());
        const auto current_particles = sortedParticles(*current);
        PPR_TEST_ASSERT(current_particles.size() == expected.size());
        for (std::size_t index = 0u; index < expected.size(); ++index) {
            PPR_TEST_ASSERT(current_particles[index].m_id == expected[index].m_id);
            PPR_TEST_ASSERT(current_particles[index].m_x_m == expected[index].m_x_m);
            PPR_TEST_ASSERT(current_particles[index].m_y_m == expected[index].m_y_m);
            PPR_TEST_ASSERT(current_particles[index].m_temperature_k == expected[index].m_temperature_k);
        }
        PPR_TEST_ASSERT(std::ranges::find_if(current_particles, [](const sim::MatterParticle &particle) {
            return particle.m_temperature_k == 450.0;
        }) != current_particles.end());
        PPR_TEST_ASSERT(std::ranges::find_if(current_particles, [](const sim::MatterParticle &particle) {
            return particle.m_temperature_k == 1800.0;
        }) != current_particles.end());
    };

    // ------------------------------------------------------------------
    // rendered admission
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (rendered_admission_rejects_unsupported_extents_before_preparation) {
        PPR_TEST_ASSERT(game::GameSettings{}.m_map_size == kRenderedWorldEdge);
        PPR_TEST_ASSERT(validateRenderedWorldEdge(kRenderedWorldEdge) == std::error_code{});
        PPR_TEST_ASSERT(validateRenderedWorldEdge(2048u) == std::errc::not_supported);
        PPR_TEST_ASSERT(validateRenderedWorldEdge(4096u) == std::errc::not_supported);
        // General sim/authoring extents stay available.
        PPR_TEST_ASSERT(sim::isSupportedWorldEdge(1024u));
        PPR_TEST_ASSERT(sim::isSupportedWorldEdge(2048u));
        PPR_TEST_ASSERT(sim::isSupportedWorldEdge(4096u));

        // A checkpoint descriptor carries the same rendered bound.
        PPR_TEST_ASSERT(
            validateRenderedWorldEdge(WorldDescriptor{.m_profile = "frontier", .m_world_edge = 4096u}.m_world_edge) ==
            std::errc::not_supported);
    };

    // ------------------------------------------------------------------
    // group
    // ------------------------------------------------------------------

} // namespace pP::game::tests::detail::lighting_lab

namespace pP::game::tests {
    const UnitTest lighting_lab = UnitTest::Named("lighting_lab") / [](UnitTest::IRun &_) -> void {
        _.recurse(
            {detail::lighting_lab::recipe_rooms_apertures_swatches_and_material_values_are_exact,
                detail::lighting_lab::cornell_proof_room_is_a_closed_shell_with_a_vacuum_interior,
                detail::lighting_lab::colored_panes_participate_without_emitting_and_preserve_distinct_channels,
                detail::lighting_lab::aperture_rooms_have_rainbow_lighting_and_glass_bands,
                detail::lighting_lab::colored_lamps_have_concentric_transparent_and_opaque_pillar_rings,
                detail::lighting_lab::white_lamp_illuminates_a_fixed_pile_of_occupied_translucent_cells,
                detail::lighting_lab::basins_and_gas_seed_exact_particle_columns,
                detail::lighting_lab::grid_matter_and_start_are_deterministic_across_seeds,
                detail::lighting_lab::checkpoint_roundtrip_preserves_dug_rebuilt_and_evolved_state,
                detail::lighting_lab::rendered_admission_rejects_unsupported_extents_before_preparation});
    };

    const UnitTest &gameLightingLabTests() noexcept {
        return lighting_lab;
    }
} // namespace pP::game::tests
