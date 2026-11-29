#pragma once

// Shared fixtures for the checkpoint test implementation units.
// Include this after the game.tests module imports; it uses their exported types.

namespace pP::game::tests::detail::checkpoint {
    // ------------------------------------------------------------------
    // explicit owned descriptor fixtures
    // ------------------------------------------------------------------

    using namespace colony;

    PPR_DECLARE_LOG_CATEGORY(CheckpointTests)

    // ------------------------------------------------------------------
    // historical checkpoint wire reconstruction
    // ------------------------------------------------------------------

    struct CheckpointWireOffsets {
        std::size_t m_properties, m_particles, m_schedule;
    };

    inline CheckpointWireOffsets checkpointWireOffsets(
        const std::size_t length, const std::size_t snapshot_bytes, const MatterState &state) {
        // L is the v9 envelope size, S the raw snapshot size, M the material
        // count and N the particle count. The suffix is table + u64 size + S.
        // property offset = L - S - 8 - (16 + 76*M).
        const std::size_t table_bytes = 16u + 76u * state.m_properties.size();
        PPR_TEST_ASSERT(length >= snapshot_bytes + 8u + table_bytes);
        const std::size_t properties = length - snapshot_bytes - 8u - table_bytes;

        // particle offset = property offset - 96*N; schedule offset =
        // particle offset - (4 + 64 + 4): K, profile, particle count.
        const std::size_t particle_bytes = 96u * state.m_particles.size();
        PPR_TEST_ASSERT(properties >= particle_bytes + 4u + 64u + 4u);
        const std::size_t particles = properties - particle_bytes;
        return {properties, particles, particles - (4u + 64u + 4u)};
    }

    inline Array<u8> historicalCheckpointBytes(
        const Array<u8> &encoded, const std::size_t snapshot_bytes, const MatterState &state, const u32 version) {
        PPR_TEST_ASSERT(version >= 6u and version <= 9u);
        const auto offsets = checkpointWireOffsets(encoded.size(), snapshot_bytes, state);
        auto bytes = encoded;
        std::size_t table_bytes = 16u + 76u * state.m_properties.size();
        std::size_t particle_stride = 96u;

        if (version < 9u) {
            bytes.erase(
                bytes.begin() + static_cast<std::ptrdiff_t>(offsets.m_properties),
                bytes.begin() + static_cast<std::ptrdiff_t>(offsets.m_properties + table_bytes));
            table_bytes = 0u;

            // Drop the two v9-only particle words at [88,96), last record
            // first so removal never shifts an earlier record's 96-byte offset.
            for (std::size_t row = state.m_particles.size(); row > 0u; --row) {
                const auto tail = bytes.begin() +
                                  static_cast<std::ptrdiff_t>(offsets.m_particles + (row - 1u) * 96u + 88u);
                bytes.erase(tail, tail + 8);
            }
            particle_stride = 88u;

            if (version == 8u) {
                Array<u8> table;
                const auto append_word = [&](const u32 word) {
                    for (u32 byte = 0u; byte < 4u; ++byte)
                        table.push_back(static_cast<u8>(word >> (8u * byte)));
                };

                // v8's policy word is 1, not v9's policy. Its identity is
                // FNV-1a over little-endian policy=1, count=M, then ten-word
                // rows sorted by substance ID (offset basis 14695981039346656037,
                // prime 1099511628211), excluding all nine v9-only row words.
                append_word(1u);
                const u64 identity = matterMaterialTableIdentity(state.m_properties, 1u);
                append_word(static_cast<u32>(identity));
                append_word(static_cast<u32>(identity >> 32u));
                append_word(static_cast<u32>(state.m_properties.size()));
                for (const auto &row: state.m_properties) {
                    const auto words = std::bit_cast<std::array<u32, 19u>>(row);
                    for (u32 index = 0u; index < 10u; ++index)
                        append_word(words[index]);
                }

                table_bytes = 16u + 40u * state.m_properties.size();
                PPR_TEST_ASSERT(table.size() == table_bytes);
                bytes.insert(
                    bytes.begin() +
                        static_cast<std::ptrdiff_t>(offsets.m_particles + particle_stride * state.m_particles.size()),
                    table.begin(), table.end());
            }
        }

        // v6 predates K; v7/v8 retain the exact saved schedule word.
        const std::size_t schedule_bytes = version == 6u ? 0u : 4u;
        if (version == 6u) {
            const auto schedule = bytes.begin() + static_cast<std::ptrdiff_t>(offsets.m_schedule);
            bytes.erase(schedule, schedule + 4);
        }
        bytes[8u] = static_cast<u8>(version);

        // Guard the forged envelope before any decoder sees it: prefix + K +
        // profile + count + records + table + snapshot length + snapshot.
        PPR_TEST_ASSERT(
            bytes.size() == offsets.m_schedule +
                                schedule_bytes +
                                64u +
                                4u +
                                particle_stride * state.m_particles.size() +
                                table_bytes +
                                8u +
                                snapshot_bytes);
        return bytes;
    }

    // ------------------------------------------------------------------
    // explicit owned descriptor fixtures
    // ------------------------------------------------------------------

    struct Fixture {
        std::filesystem::path m_root;
        std::string m_namespace, m_world_key, m_manifest;
        std::shared_ptr<const ContentCatalog> m_catalog;

        explicit inline Fixture(
            std::string name_space = "checkpoint", std::string world_key = "frontier",
            const u32 world_edge = sim::kWorldEdge, const bool material_families = false,
            const bool terrain_families = false)
            : m_namespace{std::move(name_space)}, m_world_key{std::move(world_key)},
              m_manifest{"schema_version = 1\npack_id = '" + m_namespace + "'\n"} {
            static std::atomic<u32> ordinal{};
            const auto parent = hal::process::currentExecutablePath().parent_path();

            for (u32 attempt = 0u; attempt < 4096u; ++attempt) {
                const auto candidate = parent / ("checkpoint-pack-test-" + std::to_string(ordinal.fetch_add(1u)));
                if (std::filesystem::create_directory(candidate)) {
                    m_root = std::filesystem::canonical(candidate);
                    break;
                }
            }

            PPR_TEST_ASSERT(not m_root.empty());

            sim::asset::ElementDescriptor element;
            element.m_schema_version = 1u;
            element.m_density = 2000.0;
            element.m_phase = sim::EGenerationMatter::solid;
            add("solid", sim::asset::kElementKind, "solid.toml", element);

            element.m_density = 1.0;
            element.m_phase = sim::EGenerationMatter::liquid;
            add("liquid", sim::asset::kElementKind, "liquid.toml", element);

            element.m_phase = sim::EGenerationMatter::gas;
            add("gas", sim::asset::kElementKind, "gas.toml", element);

            image::TextureDescriptor texture;
            texture.m_schema_version = 1u;
            texture.m_source = "pixel.dds";
            texture.m_role = image::ETextureRole::colour;
            add("albedo", image::kTextureAssetKind, "albedo.toml", texture);

            MaterialAssetDescriptor material;
            material.m_schema_version = 1u;
            material.m_element = "solid";
            material.m_diggable = true;
            material.m_appearance.m_display_name = "Basalt";
            material.m_appearance.m_color_rgba = "808080ff";
            material.m_appearance.m_albedo_texture = "albedo";
            material.m_appearance.m_texture_period_m = 1.0;
            add("basalt", sim::asset::kMaterialKind, "basalt.toml", material);

            material.m_appearance.m_display_name = "Sandstone";
            material.m_appearance.m_alpha_mode = EMaterialAlphaMode::blend;
            material.m_appearance.m_texture_sampling = EMaterialTextureSampling::repeat;
            add("sandstone", sim::asset::kMaterialKind, "sandstone.toml", material);

            if (material_families) {
                auto family_material = material;
                if (not terrain_families) {
                    family_material.m_representation = sim::definition::EMaterialRepresentation::particle;
                    family_material.m_diggable.reset();
                }

                for (const char *const key: {"snow", "clay", "sand", "obsidian", "slime", "pumice", "bedrock"}) {
                    if (std::string_view{key} == "obsidian" or
                        std::string_view{key} == "slime" or
                        std::string_view{key} == "pumice" or
                        std::string_view{key} == "bedrock") {
                        family_material.m_representation = sim::definition::EMaterialRepresentation::terrain;
                        family_material.m_diggable = true;
                    }

                    family_material.m_appearance.m_display_name = key;
                    add(key, sim::asset::kMaterialKind, std::string{key} + ".toml", family_material);
                }
            }

            material.m_element = "liquid";
            material.m_diggable.reset();
            material.m_representation = sim::definition::EMaterialRepresentation::particle;
            material.m_appearance.m_display_name = "Water";
            add("water", sim::asset::kMaterialKind, "water.toml", material);

            material.m_element = "gas";
            material.m_appearance.m_display_name = "Oxygen";
            add("oxygen", sim::asset::kMaterialKind, "oxygen.toml", material);

            sim::asset::FieldDescriptor field;
            field.m_schema_version = 1u;
            field.m_definition.m_frequency_per_metre = 0.01;
            add("noise", sim::asset::kFieldKind, "noise.toml", field);

            BiomeAssetDescriptor biome;
            biome.m_schema_version = 1u;
            biome.m_appearance.m_display_name = "Hearth";
            biome.m_appearance.m_preview_color_rgba = "808080ff";
            biome.m_definition.m_temperature = {{"noise"}, 300.0, 1.0};
            sim::definition::CompositionBand band;
            band.m_field.m_key = "noise";
            band.m_materials.m_entries.push_back({"stone", {{"basalt"}, 1.0}});
            biome.m_definition.m_composition.m_entries.push_back({"cover", std::move(band)});

            sim::definition::Deposit deposit;
            deposit.m_field.m_key = "noise";
            deposit.m_material.m_key = "sandstone";
            deposit.m_host_material.m_key = "basalt";
            deposit.m_blob.emplace();
            deposit.m_blob->m_count = 2u;
            deposit.m_blob->m_radius = {1.0, 2.0};
            deposit.m_blob->m_stretch = {1.0, 2.0};
            deposit.m_blob->m_orientation = {30.0, 180.0};
            biome.m_definition.m_deposits.m_entries.push_back({"lens", std::move(deposit)});
            add("hearth", sim::asset::kBiomeKind, "hearth.toml", biome);

            FeatureAssetDescriptor feature;
            feature.m_schema_version = 1u;
            feature.m_appearance.m_display_name = "Landing";
            feature.m_definition.m_reservation = {0, 0, 16, 16};
            sim::definition::Operation operation;
            operation.m_action = sim::definition::Carve{sim::definition::Rectangle{16u, 16u}};
            feature.m_definition.m_operations.m_entries.push_back({"clear", std::move(operation)});
            feature.m_definition.m_markers.m_entries.push_back({"spawn", {sim::EGenerationMarker::start, 8, 8}});
            add("landing", sim::asset::kFeatureKind, "landing.toml", feature);

            BackgroundAssetDescriptor background;
            background.m_schema_version = 1u;

            for (u32 index = 0u; index < 4u; ++index) {
                BackgroundAppearanceLayer layer;
                layer.m_order = index;
                layer.m_texture = "albedo";
                layer.m_color_rgba = "ffffffff";
                layer.m_repeat_period_m = 1.0;
                background.m_definition.m_layers.m_entries.push_back(
                    {"layer_" + std::to_string(index), std::move(layer)});
            }

            add("skies", kBackgroundAssetKind, "skies.toml", background);

            WorldAssetDescriptor world;
            world.m_schema_version = 1u;
            world.m_semantic_key = "frontier";
            world.m_appearance.m_display_name = "Frontier";
            world.m_appearance.m_background_stack = "skies";
            world.m_palette.m_materials.m_entries = {
                {"basalt", {"basalt", 1u}}, {"sandstone", {"sandstone", 2u}}, {"water", {"water", 3u}},
                {"oxygen", {"oxygen", 4u}}};
            if (material_families) {
                world.m_palette.m_materials.m_entries.push_back({"snow", {"snow", 5u}});
                world.m_palette.m_materials.m_entries.push_back({"clay", {"clay", 6u}});
                world.m_palette.m_materials.m_entries.push_back({"sand", {"sand", 7u}});
                world.m_palette.m_materials.m_entries.push_back({"obsidian", {"obsidian", 8u}});
                world.m_palette.m_materials.m_entries.push_back({"slime", {"slime", 9u}});
                world.m_palette.m_materials.m_entries.push_back({"pumice", {"pumice", 10u}});
                world.m_palette.m_materials.m_entries.push_back({"bedrock", {"bedrock", 11u}});
            }

            world.m_palette.m_fields.m_entries.push_back({"noise", {"noise", 0u}});
            world.m_palette.m_biomes.m_entries.push_back({"hearth", {"hearth", 0u}});
            world.m_palette.m_features.m_entries.push_back({"landing", {"landing", 0u}});
            world.m_profile.m_layout = {1u, 1u, 16u, 1.0};
            world.m_profile.m_boundaries = {{"basalt"}, 1u, 0.0, {"noise"}, {"noise"}};
            world.m_profile.m_start.m_biome.m_key = "hearth";
            world.m_profile.m_start.m_feature.m_key = "landing";
            world.m_profile.m_start.m_marker.m_key = "spawn";
            world.m_profile.m_start.m_x_fine = 128u;
            world.m_profile.m_start.m_y_fine = 128u;
            world.m_profile.m_start.m_clearance_m = 2.0;
            world.m_profile.m_start.m_route_width_m = 1.0;
            sim::definition::BiomeChoice choice;
            choice.m_biome.m_key = "hearth";
            choice.m_required_count = 1u;
            choice.m_distance_max_m = 1024.0;
            world.m_profile.m_biomes.m_entries.push_back({"hearth", std::move(choice)});
            add(m_world_key, sim::asset::kWorldKind, "world.toml", world);
            write("pack.toml", m_manifest);

            config::Diagnostics diagnostics;
            auto imported = loadContentCatalog(m_root, diagnostics);
            PPR_TEST_ASSERT(imported.has_value());

            auto definitions = std::make_shared<const ContentDescriptorCatalog>(std::move(*imported));
            const auto id = resolveContentWorld(*definitions, m_namespace + ":" + m_world_key, diagnostics);
            PPR_TEST_ASSERT(id.has_value());

            auto selected = selectWorldCatalog(definitions, *id, worldCompileParameters(world_edge), diagnostics);
            PPR_TEST_ASSERT(selected.has_value());

            m_catalog = std::make_shared<const ContentCatalog>(std::move(*selected));

            PPR_TEST_ASSERT(m_catalog->materials().size() == (material_families ? 11u : 4u));
            const auto *const oxygen = m_catalog->findMaterial("oxygen");
            PPR_TEST_ASSERT(oxygen != nullptr);
            PPR_TEST_ASSERT(oxygen->m_numeric_id == 4u and oxygen->m_phase == EMaterialPhase::gas);
        }

        inline ~Fixture() {
            // Best-effort fixture cleanup; retained catalog and sidecar owners are independent of disk.
            std::error_code error;
            std::filesystem::remove_all(m_root, error);
            PPR_LOG_WARNING_ON_FAIL(CheckpointTests, error);
        }

        Fixture(const Fixture &) = delete;
        Fixture &operator=(const Fixture &) = delete;

        inline void write(const std::string_view file, const std::string_view bytes) const {
            std::ofstream stream{m_root / file, std::ios::binary | std::ios::trunc};
            stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            stream.close();
            PPR_TEST_ASSERT(not stream.fail());
        }

        template<typename T>
            requires requires { T::describe(); }
        void write(const std::string_view file, const T &value) const {
            const auto document = config::documentFrom(value);
            PPR_TEST_ASSERT(document.has_value());

            const auto bytes = config::encode(*document);
            PPR_TEST_ASSERT(bytes.has_value());

            write(file, std::string_view{*bytes});
        }

        template<typename T>
        void add(const std::string_view key, const std::string_view kind, const std::string_view file, const T &value) {
            m_manifest += "\n[assets." +
                          std::string{key} +
                          "]\nkind = '" +
                          std::string{kind} +
                          "'\ndescriptor = '" +
                          std::string{file} +
                          "'\n";

            write(file, value);
        }

        inline std::shared_ptr<const ContentPresentation> presentation(
            const u64 generation, std::shared_ptr<const ContentCatalog> catalog = {}) const {
            constexpr std::array<u8, 75u> pixel{
                0x89u, 0x50u, 0x4eu, 0x47u, 0x0du, 0x0au, 0x1au, 0x0au, 0x00u, 0x00u, 0x00u, 0x0du, 0x49u, 0x48u, 0x44u,
                0x52u, 0x00u, 0x00u, 0x00u, 0x04u, 0x00u, 0x00u, 0x00u, 0x04u, 0x08u, 0x06u, 0x00u, 0x00u, 0x00u, 0xa9u,
                0xf1u, 0x9eu, 0x7eu, 0x00u, 0x00u, 0x00u, 0x12u, 0x49u, 0x44u, 0x41u, 0x54u, 0x78u, 0x9cu, 0x63u, 0x68u,
                0x68u, 0xf8u, 0xffu, 0x1fu, 0x19u, 0x33u, 0x90u, 0x2eu, 0x00u, 0x00u, 0x4cu, 0x7eu, 0x2fu, 0xe1u, 0x74u,
                0xdcu, 0xdau, 0x7cu, 0x00u, 0x00u, 0x00u, 0x00u, 0x49u, 0x45u, 0x4eu, 0x44u, 0xaeu, 0x42u, 0x60u,
                0x82u};
            write("pixel.dds", {reinterpret_cast<const char *>(pixel.data()), pixel.size()});

            config::Diagnostics diagnostics;
            auto request = ContentPresentationRequest::start(
                catalog ? std::move(catalog) : m_catalog, asset::RequestGeneration{generation}, context::background(),
                diagnostics);
            PPR_TEST_ASSERT(request.has_value());

            auto prepared = request->finish(diagnostics);
            PPR_TEST_ASSERT(prepared.has_value());
            return *prepared;
        }
    };

    // ------------------------------------------------------------------
    // edited numeric checkpoint values
    // ------------------------------------------------------------------

    // An explicitly edited world: its old authored starting area and reservoir
    // no longer have to satisfy generation-time containment or route guarantees.
    inline WorldCheckpoint editedCheckpoint(const ContentCatalog &catalog) {
        WorldCheckpoint checkpoint;
        checkpoint.m_descriptor.m_profile = catalog.worlds().front().m_key;
        checkpoint.m_descriptor.m_seed = 42u;
        PPR_TEST_ASSERT(catalog.selectedRecipe() != nullptr);
        checkpoint.m_descriptor.m_world_edge = catalog.selectedRecipe()->m_recipe.m_world_edge;
        checkpoint.m_descriptor.m_content_fingerprint = *catalog.contentFingerprint();
        checkpoint.m_materials.push_back({0u, "vacuum"});
        for (const auto &material: catalog.materials()) {
            checkpoint.m_materials.push_back({material.m_numeric_id, material.m_key});
        }

        std::ranges::sort(checkpoint.m_materials, {}, &CheckpointMaterial::m_id);

        auto plan = compileWorldPlan(catalog, checkpoint.m_descriptor.m_profile, 42u);
        PPR_TEST_ASSERT(plan.has_value());

        auto layout = sim::compileBiomeLayout(*plan);
        PPR_TEST_ASSERT(layout.has_value());
        checkpoint.m_sites.assign(layout->sites().begin(), layout->sites().end());

        for (u32 b = 0u; b < plan->recipe().m_biomes.size() and checkpoint.m_geometry.m_blobs.empty(); ++b) {
            const auto &deposits = plan->recipe().m_biomes[b].m_deposits;
            for (u32 d = 0u; d < deposits.size(); ++d) {
                const auto &deposit = deposits[d];
                if (deposit.m_shape == sim::EGenerationDepositShape::blob and deposit.m_blob_count != 0u) {
                    checkpoint.m_geometry.m_blobs.push_back(
                        {b, d, 0u, 12.3456789, 45.125, deposit.m_radius_min_m, deposit.m_stretch_min,
                            2.0 * std::numbers::pi * (deposit.m_orientation_min_degrees / 360.0), 100.0, 200.0});

                    if (deposit.m_blob_count >= 2u) {
                        checkpoint.m_geometry.m_blobs.push_back(
                            {b, d, 1u, 90.25, 75.5, deposit.m_radius_max_m, deposit.m_stretch_max,
                                2.0 * std::numbers::pi * (deposit.m_orientation_max_degrees / 360.0), 500.0, 900.0});
                    }

                    break;
                }
            }
        }

        PPR_TEST_ASSERT(
            checkpoint.m_geometry.m_blobs.size() ==
            (checkpoint.m_descriptor.m_world_edge == sim::kWorldEdge ? 2u : 1u));

        checkpoint.m_start.m_resource_fine_cells.resize(plan->recipe().m_resources.size());
        checkpoint.m_start.m_spawn_x_m = 10.0;
        checkpoint.m_start.m_spawn_y_m = 15.0;
        checkpoint.m_start.m_floor_y_m = 14.0;
        checkpoint.m_initial_matter_valid = false;
        checkpoint.m_tick = 19u;
        checkpoint.m_report.m_material_counts.push_back({0u, 100u});

        sim::ChunkGrid grid{checkpoint.m_descriptor.m_world_edge};
        PPR_TEST_ASSERT(not grid.setCell({127u, 40u}, {catalog.findMaterial("basalt")->m_numeric_id, 321.0f}));
        grid.clearAllDirty();
        PPR_TEST_ASSERT(not grid.setCell({128u, 40u}, {catalog.findMaterial("sandstone")->m_numeric_id, 345.0f}));

        sim::Registry registry;
        PPR_TEST_ASSERT(not registerColonyComponents(registry));
        const auto actor = registry.create();
        registry.emplace<Agent>(actor, {.m_key = 100u, .m_spawn = {30u, 45u}});
        registry.emplace<Needs>(actor, {85.0f, 73.0f});
        registry.emplace<sim::BodyState>(actor, {10.0f, 15.0f, 0.0f, 1.25f, -0.5f});
        registry.emplace<sim::BodyDefinition>(
            actor, {.m_motion = sim::EMotionKind::dynamic,
                       .m_half_width = 0.4f,
                       .m_half_height = 0.9f,
                       .m_fixed_rotation = true});

        auto snapshot = sim::captureFull(grid, registry, 42u);
        PPR_TEST_ASSERT(snapshot.has_value());
        checkpoint.m_snapshot = std::move(*snapshot);
        checkpoint.m_snapshot.m_bodies.m_replay_ticks = checkpoint.m_tick;
        checkpoint.m_controlled = actor;

        checkpoint.m_matter.m_regions.push_back(
            {.m_identity = 3u,
                .m_material = catalog.findMaterial("water")->m_numeric_id,
                .m_temperature_k = 293.0,
                .m_bulk_density_kg_m3 = 1.0,
                .m_volume_m3 = 0.1,
                .m_mass_kg = 0.1,
                .m_spans = {{40u, 127u, 129u}}});
        checkpoint.m_matter.m_span_count = 1u;

        checkpoint.m_particles.m_next_id = 12u;
        checkpoint.m_particles.m_chunks.push_back(
            {{1u, 0u}, std::make_shared<const Array<sim::MatterParticle>>(Array<sim::MatterParticle>{
                           {11u, 130.5 / 3.0, 40.5 / 3.0, 0.1, 0.1, 293.0, 1.0,
                               catalog.findMaterial("water")->m_numeric_id, sim::EGenerationMatter::liquid}})});

        auto current = makeMatterState(
            checkpoint.m_particles, kFineCellMetres, checkpoint.m_descriptor.m_metric.m_reference_thickness_m,
            kMatterGravityY, 1u, checkpoint.m_descriptor.m_world_edge);
        PPR_TEST_ASSERT(current.has_value());
        current->m_identity.m_terrain_revision = 1u;
        checkpoint.m_current_matter = std::move(*current);
        return checkpoint;
    }

}
