module;
#include "pP/Macros.h"
#include "pP/UnitTest.h"
#include <cstdio>

module game.tests;

import engine.asset;
import engine.app;
import engine.core;
import engine.physics;
import engine.sim;
import engine.image;
import game.colony.content;
import game.colony.content.authoring;
import game.colony.driver;
import game.colony.worldgen;
import game.colony.worldgen_preview;
import game.colony.worldgen_panel;
import game.ui;
import game.colony.digtool;
import game.colony.buildings;
import game.colony.agents;
import game.colony.pathfinding;
import game.colony.sim_packet;
import game.application;
import std;

#include "pP/TestImageDdsFixture.h"

namespace pP::game::tests::detail::pack {
    using namespace colony;

    PPR_DEFINE_LOG_CATEGORY(PackContentTests, debug, none)

    // ------------------------------------------------------------------
    // small owned descriptor pack
    // ------------------------------------------------------------------

    constexpr std::string_view kWorld = "ppr.test:frontier";

    struct Fixture {
        std::filesystem::path m_root;
        std::string m_manifest{"schema_version = 1\npack_id = \"ppr.test\"\n"};

        Fixture() {
            static std::atomic<u32> ordinal{};
            const auto parent = hal::process::currentExecutablePath().parent_path();

            for (u32 attempt = 0u; attempt < 4096u; ++attempt) {
                const auto candidate = parent / ("worldgen-pack-test-" + std::to_string(ordinal.fetch_add(1u)));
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
            add("solid", sim::asset::kElementKind, element);

            element.m_phase = sim::EGenerationMatter::liquid;
            element.m_density = 1000.0;
            add("liquid", sim::asset::kElementKind, element);

            image::TextureDescriptor texture;
            texture.m_schema_version = 1u;
            texture.m_source = "images/color.dds";
            texture.m_role = image::ETextureRole::colour;
            add("albedo", image::kTextureAssetKind, texture);

            texture.m_source = "images/normal.dds";
            texture.m_role = image::ETextureRole::normal;
            add("normal", image::kTextureAssetKind, texture);

            MaterialAssetDescriptor material;
            material.m_schema_version = 1u;
            material.m_element = "solid";
            material.m_diggable = true;
            material.m_appearance.m_display_name = "Basalt";
            material.m_appearance.m_color_rgba = "808080ff";
            material.m_appearance.m_albedo_texture = "albedo";
            material.m_appearance.m_normal_texture = "normal";
            material.m_appearance.m_texture_period_m = 1.0;
            add("basalt", sim::asset::kMaterialKind, material);

            material.m_diggable = false;
            material.m_appearance.m_display_name = "Masonry";
            add("masonry", sim::asset::kMaterialKind, material);

            material.m_diggable = true;
            material.m_appearance.m_display_name = "Sandstone";
            add("sandstone", sim::asset::kMaterialKind, material);
            add("spare", sim::asset::kMaterialKind, material, "Odd-Original.TOML");

            material.m_element = "liquid";
            material.m_diggable.reset();
            material.m_representation = sim::definition::EMaterialRepresentation::particle;
            material.m_appearance.m_display_name = "Water";
            add("water", sim::asset::kMaterialKind, material);

            sim::asset::FieldDescriptor field;
            field.m_schema_version = 1u;
            field.m_definition.m_frequency_per_metre = 0.01;
            add("composition", sim::asset::kFieldKind, field);

            BiomeAssetDescriptor biome;
            biome.m_schema_version = 1u;
            biome.m_appearance.m_display_name = "Hearth";
            biome.m_appearance.m_preview_color_rgba = "808080ff";
            biome.m_definition.m_temperature = {{"composition"}, 300.0, 1.0};
            sim::definition::CompositionBand band;
            band.m_field.m_key = "composition";
            band.m_materials.m_entries.push_back({"stone", {{"basalt"}, 1.0}});
            biome.m_definition.m_composition.m_entries.push_back({"cover", std::move(band)});
            add("hearth", sim::asset::kBiomeKind, biome);

            FeatureAssetDescriptor feature;
            feature.m_schema_version = 1u;
            feature.m_appearance.m_display_name = "Landing";
            feature.m_definition.m_reservation = {0, 0, 16, 16};
            sim::definition::Operation operation;
            operation.m_action = sim::definition::Carve{sim::definition::Rectangle{16u, 16u}};
            feature.m_definition.m_operations.m_entries.push_back({"op_01", std::move(operation)});
            feature.m_definition.m_markers.m_entries.push_back({"spawn", {sim::EGenerationMarker::start, 8, 8}});
            add("landing", sim::asset::kFeatureKind, feature);

            sim::asset::RuleDescriptor rule;
            rule.m_schema_version = 1u;
            sim::definition::Cave cave;
            cave.m_biome.m_key = "hearth";
            cave.m_field.m_key = "composition";
            cave.m_threshold = {0.95, 1.0};
            rule.m_definition.m_payload = cave;
            add("caves", sim::asset::kRuleKind, rule);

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

            add("skies", kBackgroundAssetKind, background);

            WorldAssetDescriptor world;
            world.m_schema_version = 1u;
            world.m_semantic_key = "frontier";
            world.m_appearance.m_display_name = "Frontier";
            world.m_appearance.m_background_stack = "skies";
            world.m_palette.m_materials.m_entries = {
                {"basalt", {"basalt", 1u}}, {"masonry", {"masonry", 2u}}, {"sandstone", {"sandstone", 3u}},
                {"water", {"water", 4u}}};
            world.m_palette.m_fields.m_entries.push_back({"composition", {"composition", 0u}});
            world.m_palette.m_biomes.m_entries.push_back({"hearth", {"hearth", 0u}});
            world.m_palette.m_features.m_entries.push_back({"landing", {"landing", 0u}});
            world.m_palette.m_rules.m_entries.push_back({"caves", {"caves"}});
            world.m_profile.m_layout = {1u, 1u, 16u, 1.0};
            world.m_profile.m_boundaries = {{"basalt"}, 1u, 0.0, {"composition"}, {"composition"}};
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
            add("frontier", sim::asset::kWorldKind, world);

            world.m_semantic_key = "hollows";
            world.m_appearance.m_display_name = "Hollows";
            add("hollows", sim::asset::kWorldKind, world);
            write("pack.toml", m_manifest);
        }

        ~Fixture() {
            // Best-effort fixture cleanup; retained catalogs and snapshots own their bytes.
            std::error_code error;
            std::filesystem::remove_all(m_root, error);
            PPR_LOG_WARNING_ON_FAIL(PackContentTests, error);
        }

        Fixture(const Fixture &) = delete;
        Fixture &operator=(const Fixture &) = delete;

        std::string read(const std::string_view name) const {
            std::ifstream file{m_root / name, std::ios::binary};
            PPR_TEST_ASSERT(file.good());
            return {std::istreambuf_iterator<char>{file}, {}};
        }

        void write(const std::string_view name, const std::string_view bytes) const {
            const auto path = m_root / name;
            std::filesystem::create_directories(path.parent_path());
            std::ofstream file{path, std::ios::binary | std::ios::trunc};
            file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            file.close();
            PPR_TEST_ASSERT(not file.fail());
        }

        template<typename T>
            requires requires { T::describe(); }
        void write(const std::string_view name, const T &value) const {
            const auto document = config::documentFrom(value);
            PPR_TEST_ASSERT(document.has_value());
            const auto encoded = config::encode(*document);
            PPR_TEST_ASSERT(encoded.has_value());

            write(name, std::string_view{*encoded});
        }

        template<typename T>
        void add(
            const std::string_view key, const std::string_view kind, const T &value,
            const std::string_view existing = {}) {
            const auto file = existing.empty() ? std::string{key} + ".toml" : std::string{existing};
            m_manifest += "\n[assets." +
                          std::string{key} +
                          "]\nkind = \"" +
                          std::string{kind} +
                          "\"\ndescriptor = \"" +
                          file +
                          "\"\n";

            write(file, value);
        }

        Expected<ContentCatalog> load(config::Diagnostics &diagnostics) const {
            auto definitions = loadContentCatalog(m_root, diagnostics);
            PPR_RETURN_UNEXPECTED_ON_FAIL(PackContentTests, definitions);

            auto owner = std::make_shared<const ContentDescriptorCatalog>(std::move(*definitions));
            const auto id = resolveContentWorld(*owner, kWorld, diagnostics);
            PPR_RETURN_UNEXPECTED_ON_FAIL(PackContentTests, id);

            return selectWorldCatalog(owner, *id, kWorldCompileParameters, diagnostics);
        }

        ContentAuthoringSession open(config::Diagnostics &diagnostics) const {
            auto opened = ContentAuthoringSession::open(m_root, diagnostics);
            PPR_TEST_ASSERT(opened.has_value());
            return std::move(*opened);
        }
    };

    const asset::DescriptorSource &descriptor(const ContentSourceSet &source, const std::filesystem::path &path) {
        const auto found = std::ranges::find(source.m_descriptors, path, &asset::DescriptorSource::m_path);
        PPR_TEST_ASSERT(found != source.m_descriptors.end());
        return *found;
    }

    const ContentDiskRecord &ledger(const ContentDiskBaseline &baseline, const std::filesystem::path &path) {
        const auto found = std::ranges::find_if(baseline.m_descriptors, [&](const auto &record) {
            return record.m_target and record.m_target->path() == path;
        });
        PPR_TEST_ASSERT(found != baseline.m_descriptors.end());
        return *found;
    }

    std::filesystem::path target(
        const ContentAuthoringSession &session, const std::string_view key, const std::string_view kind,
        config::Diagnostics &diagnostics) {
        const auto entry = session.sourceIndex().resolve("ppr.test", key, kind, diagnostics);
        PPR_TEST_ASSERT(entry.has_value());
        return (*entry)->m_descriptor;
    }

    void save(ContentAuthoringSession &session, config::Diagnostics &diagnostics) {
        auto result = saveContentDraft(session.draftSnapshot(), diagnostics);
        PPR_TEST_ASSERT(result.has_value() and not result->m_error);
        PPR_TEST_ASSERT(session.acceptSave(std::move(*result)));
        PPR_TEST_ASSERT(not session.dirty());
    }

    std::string reverseTables(const std::string &text) {
        const auto first = text.find("\n[");
        PPR_TEST_ASSERT(first != std::string::npos);

        Array<std::string_view> tables;
        auto position = first;

        while (position != std::string::npos) {
            const auto next = text.find("\n[", position + 2u);
            tables.push_back(
                std::string_view{text}.substr(
                    position, next == std::string::npos ? std::string::npos : next - position));
            position = next;
        }

        std::string result = text.substr(0u, first);
        for (const auto table: tables | std::views::reverse) {
            result += table;
        }

        return result;
    }

    void useSmallIdentityImages(const Fixture &fixture, const bool alternate = false) {
        // Real 4x4 PNGs with different pixel values, both valid for mip generation.
        for (const auto &[name, dxgi]:
            {std::pair{"images/color.dds", 99u}, std::pair{"images/normal.dds", 83u},
                std::pair{"images/arh.dds", 98u}}) {
            const auto bytes = pP::tests::makeDdsFixture(4u, 4u, dxgi, alternate);
            fixture.write(name, {reinterpret_cast<const char *>(bytes.data()), bytes.size()});
        }
    }

    std::shared_ptr<const ContentPresentation> present(
        std::shared_ptr<const ContentCatalog> catalog, config::Diagnostics &diagnostics,
        const asset::RequestGeneration generation = asset::RequestGeneration{1u}, ContentSourceEpochToken epoch = {},
        const std::shared_ptr<const ContentPresentation> &previous = {}) {
        auto request = ContentPresentationRequest::start(
            std::move(catalog), generation, context::background(), diagnostics, std::move(epoch), previous);
        PPR_TEST_ASSERT(request.has_value());
        auto result = request->finish(diagnostics);
        PPR_TEST_ASSERT(result.has_value());
        return *result;
    }

    // ------------------------------------------------------------------
    // headless worldgen validation
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (worldgen_cli_validates_the_selected_dds_payloads) {
        Fixture fixture;
        useSmallIdentityImages(fixture);
        const auto validate = [&](const int expected_exit) {
            const std::array args{
                std::format("-DAPP_GAME={}", PPR_TEST_APP_GAME),
                std::format("-DPACK_ROOT={}", fixture.m_root.string()),
                std::format("-DPROFILE={}", kWorld),
                std::format("-DEXPECTED_EXIT={}", expected_exit),
                std::string{"-P"},
                std::string{PPR_TEST_WORLDGEN_VALIDATOR},
            };
            return hal::process::spawnAndWait(PPR_TEST_CMAKE_COMMAND, args);
        };

        PPR_TEST_ASSERT(validate(0) == 0);

        auto color = fixture.read("images/color.dds");
        color.pop_back();
        fixture.write("images/color.dds", std::string_view{color});

        PPR_TEST_ASSERT(validate(1) == 0);
    };

    // ------------------------------------------------------------------
    // catalog tools and small numeric plans
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (catalog_dig_respects_protected_material_and_preflights_the_complete_rectangle) {
        Fixture fixture;
        config::Diagnostics diagnostics;
        const auto catalog = fixture.load(diagnostics);
        PPR_TEST_ASSERT(catalog.has_value());
        sim::ChunkGrid grid;
        PPR_TEST_ASSERT(not grid.setCell({127u, 20u}, {catalog->findMaterial("basalt")->m_numeric_id, 301.0f}));
        PPR_TEST_ASSERT(not grid.setCell({128u, 20u}, {catalog->findMaterial("masonry")->m_numeric_id, 302.0f}));
        PPR_TEST_ASSERT(not grid.setCell({129u, 20u}, {catalog->findMaterial("water")->m_numeric_id, 303.0f}));
        grid.clearAllDirty();

        const DigRect rect{{127u, 20u}, 3u, 1u};
        const auto particle = digCells(grid, rect, &*catalog);
        PPR_TEST_ASSERT(not particle and particle.error() == std::errc::invalid_argument);
        PPR_TEST_ASSERT(grid.getCell({127u, 20u})->m_element == catalog->findMaterial("basalt")->m_numeric_id);

        PPR_TEST_ASSERT(not grid.setCell({129u, 20u}, {60000u, 303.0f}));
        const auto unknown = digCells(grid, rect, &*catalog);
        PPR_TEST_ASSERT(not unknown and unknown.error() == std::errc::invalid_argument);
        PPR_TEST_ASSERT(grid.getCell({127u, 20u})->m_element == catalog->findMaterial("basalt")->m_numeric_id);

        PPR_TEST_ASSERT(not grid.setCell({129u, 20u}, {catalog->findMaterial("sandstone")->m_numeric_id, 303.0f}));
        const auto result = digCells(grid, rect, &*catalog);
        PPR_TEST_ASSERT(result.has_value() and result->m_dug == 2u and result->m_touched.size() == 2u);
        PPR_TEST_ASSERT(grid.getCell({127u, 20u})->m_element == 0u);
        PPR_TEST_ASSERT(grid.getCell({127u, 20u})->m_temperature == 301.0f);
        PPR_TEST_ASSERT(grid.getCell({128u, 20u})->m_element == catalog->findMaterial("masonry")->m_numeric_id);
        PPR_TEST_ASSERT(grid.getCell({129u, 20u})->m_element == 0u);

        const auto repeated = digCells(grid, rect, &*catalog);
        PPR_TEST_ASSERT(repeated.has_value() and repeated->m_dug == 0u and repeated->m_touched.empty());
    };

    PPR_UNIT_TEST (construction_accepts_any_cell_rect_and_keeps_occupancy_rules) {
        Fixture fixture;
        config::Diagnostics diagnostics;
        const auto catalog = fixture.load(diagnostics);
        PPR_TEST_ASSERT(catalog.has_value());
        sim::ChunkGrid grid;
        sim::Registry registry;
        PPR_TEST_ASSERT(not registerColonyComponents(registry));
        const Footprint print{{126u, 21u}, 3u, 3u, catalog->findMaterial("masonry")->m_numeric_id};
        PPR_TEST_ASSERT(not validateConstruction(grid, registry, print, *catalog));

        // Cell granularity: an arbitrary offset and edge is a valid rectangle.
        // Neither the anchor nor the extent has to be a construction-tile multiple.
        const Footprint offset{{127u, 22u}, 2u, 5u, catalog->findMaterial("masonry")->m_numeric_id};
        PPR_TEST_ASSERT(not validateConstruction(grid, registry, offset, *catalog));

        auto invalid = print;
        invalid.m_element = catalog->findMaterial("water")->m_numeric_id;
        PPR_TEST_ASSERT(validateConstruction(grid, registry, invalid, *catalog) == std::errc::invalid_argument);
        invalid = offset;
        invalid.m_min.m_x = 4095u;
        PPR_TEST_ASSERT(validateConstruction(grid, registry, invalid, *catalog) == std::errc::invalid_argument);

        PPR_TEST_ASSERT(not grid.setCell({128u, 23u}, {catalog->findMaterial("basalt")->m_numeric_id, 299.0f}));
        // An occupied destination is permanent: terrain cannot become vacuum by
        // waiting, so it is never reported as a retainable transient. The rule
        // is unchanged and applies to any rectangle, aligned or not.
        PPR_TEST_ASSERT(validateConstruction(grid, registry, print, *catalog) == std::errc::file_exists);
        PPR_TEST_ASSERT(validateConstruction(grid, registry, offset, *catalog) == std::errc::file_exists);
        PPR_TEST_ASSERT(not grid.setCell({128u, 23u}, {0u, 299.0f}));

        const auto actor = registry.create();
        registry.emplace<Agent>(actor, Agent{});
        registry.emplace<sim::BodyState>(actor, sim::BodyState{42.5f, 7.5f});
        registry.emplace<sim::BodyDefinition>(actor, sim::BodyDefinition{.m_half_width = 0.4f, .m_half_height = 0.9f});
        PPR_TEST_ASSERT(validateConstruction(grid, registry, print, *catalog) == std::errc::device_or_resource_busy);
        registry.get<sim::BodyState>(actor)->m_x = 10.0f;
        PPR_TEST_ASSERT(not validateConstruction(grid, registry, print, *catalog));

        const auto entity = registry.create();
        registry.emplace<BuildErrand>(entity, BuildErrand{print, 0u, 9u});
        PPR_TEST_ASSERT(validateConstruction(grid, registry, print, *catalog) == std::errc::device_or_resource_busy);
        Pathfinder finder;
        Array<sim::ChunkPos> touched;
        registry.get<sim::BodyState>(actor)->m_x = 42.5f;
        PPR_TEST_ASSERT(not advanceErrands(grid, registry, finder, touched, 64u, &*catalog));
        PPR_TEST_ASSERT(registry.get<BuildErrand>(entity)->m_progress == 0u and touched.empty());

        registry.get<sim::BodyState>(actor)->m_x = 10.0f;
        PPR_TEST_ASSERT(not advanceErrands(grid, registry, finder, touched, 4u, &*catalog));
        PPR_TEST_ASSERT(registry.get<BuildErrand>(entity)->m_progress == 4u and touched.size() == 2u);
        PPR_TEST_ASSERT(not advanceErrands(grid, registry, finder, touched, 64u, &*catalog));
        PPR_TEST_ASSERT(registry.get<BuildErrand>(entity)->m_progress == 9u);

        registry.get<BuildErrand>(entity)->m_print.m_solid = false;
        registry.get<BuildErrand>(entity)->m_print.m_element = 0u;
        registry.get<BuildErrand>(entity)->m_progress = 0u;
        PPR_TEST_ASSERT(not advanceErrands(grid, registry, finder, touched, 64u, &*catalog));
        PPR_TEST_ASSERT(grid.getCell({128u, 23u})->m_element == catalog->findMaterial("masonry")->m_numeric_id);
    };

    PPR_UNIT_TEST (errand_preflight_rejects_invalid_actor_before_any_demolition_writes) {
        Fixture fixture;
        config::Diagnostics diagnostics;
        const auto catalog = fixture.load(diagnostics);
        PPR_TEST_ASSERT(catalog.has_value());
        sim::ChunkGrid grid;
        sim::Registry registry;
        PPR_TEST_ASSERT(not registerColonyComponents(registry));
        PPR_TEST_ASSERT(not grid.setCell({30u, 30u}, {catalog->findMaterial("basalt")->m_numeric_id, 293.0f}));
        const auto demolition = registry.create();
        registry.emplace<BuildErrand>(demolition, BuildErrand{Footprint{{30u, 30u}, 3u, 3u, 0u, false}, 0u, 9u});
        const auto build = registry.create();
        registry.emplace<BuildErrand>(
            build, BuildErrand{Footprint{{60u, 30u}, 3u, 3u, catalog->findMaterial("masonry")->m_numeric_id}, 0u, 9u});
        const auto actor = registry.create();
        registry.emplace<Agent>(actor, Agent{});
        registry.emplace<sim::BodyState>(actor, sim::BodyState{10.0f, 10.0f});

        Pathfinder finder;
        Array<sim::ChunkPos> touched;
        PPR_TEST_ASSERT(advanceErrands(grid, registry, finder, touched, 64u, &*catalog) == std::errc::invalid_argument);
        PPR_TEST_ASSERT(grid.getCell({30u, 30u})->m_element == catalog->findMaterial("basalt")->m_numeric_id);
        PPR_TEST_ASSERT(touched.empty());
        PPR_TEST_ASSERT(registry.get<BuildErrand>(demolition)->m_progress == 0u);
        PPR_TEST_ASSERT(registry.get<BuildErrand>(build)->m_progress == 0u);
    };

    PPR_UNIT_TEST (data_only_material_extension_reaches_raster_tools_and_colliders) {
        Fixture fixture;
        config::Diagnostics diagnostics;
        auto session = fixture.open(diagnostics);
        PPR_TEST_ASSERT(not session.cloneDefinition(EContentDocument::materials, "basalt", "violet_ore", diagnostics));
        PPR_TEST_ASSERT(not session.editDefinition(
            EContentDocument::materials, "violet_ore", "appearance.display_name", config::FileValue::text("Violet ore"),
            diagnostics));
        PPR_TEST_ASSERT(not session.editDefinition(
            EContentDocument::materials, "violet_ore", "appearance.color_rgba", config::FileValue::text("c07cffff"),
            diagnostics));

        const auto palette = config::decode(
            "asset = 'violet_ore'\nid = 5\n", "palette", diagnostics, config::EDecodeMode::tree);
        PPR_TEST_ASSERT(palette.has_value());
        auto draft = session.draftSnapshot();

        for (const auto name: {"frontier.toml", "hollows.toml"}) {
            auto &worlds = draft.m_source.m_descriptors;
            const auto found = std::ranges::find(worlds, fixture.m_root / name, &asset::DescriptorSource::m_path);
            PPR_TEST_ASSERT(found != worlds.end());
            const auto insertion = config::patchTree(
                found->m_bytes, "palette.materials.violet_ore", config::ETreeSourceEdit::insert, *palette,
                found->m_path.string(), diagnostics);
            PPR_TEST_ASSERT(insertion.has_value());
            const auto bytes = config::applySourcePatch(found->m_bytes, *insertion);
            PPR_TEST_ASSERT(bytes.has_value());

            found->m_bytes = *bytes;
        }

        const auto cover = config::decode(
            "material = 'violet_ore'\nweight = 1.0\n", "cover", diagnostics, config::EDecodeMode::tree);
        PPR_TEST_ASSERT(cover.has_value());
        PPR_TEST_ASSERT(not session.replaceDefinitionSubtree(
            EContentDocument::biomes, "hearth", "definition.composition.cover.materials.stone", *cover, diagnostics));
        const auto biome_path = fixture.m_root / "hearth.toml";
        const auto biome = std::ranges::find(
            draft.m_source.m_descriptors, biome_path, &asset::DescriptorSource::m_path);
        PPR_TEST_ASSERT(biome != draft.m_source.m_descriptors.end());

        biome->m_bytes = descriptor(session.draftSource(), biome_path).m_bytes;

        const auto validated = validateContentDraft(draft, diagnostics, nullptr, kWorld);
        PPR_TEST_ASSERT(validated.has_value() and validated->m_selected);
        const auto &catalog = *validated->m_selected;

        const auto *material = catalog.findMaterial("violet_ore");
        PPR_TEST_ASSERT(material != nullptr and material->m_color_rgba == 0xc07cffffu);

        const auto plan = compileWorldPlan(catalog, kWorld, 42u);
        PPR_TEST_ASSERT(plan.has_value());

        const auto layout = sim::compileBiomeLayout(*plan);
        PPR_TEST_ASSERT(layout.has_value());

        const auto geometry = sim::compileGenerationGeometry(*plan, *layout);
        PPR_TEST_ASSERT(geometry.has_value());

        const auto raster = sim::compileGenerationRaster(*plan, *layout, *geometry);
        PPR_TEST_ASSERT(raster.has_value());
        const auto cells = raster->chunk({0u, 0u});
        PPR_TEST_ASSERT(cells.has_value());
        const auto generated = std::ranges::find(*cells, material->m_numeric_id, &sim::Cell::m_element);
        PPR_TEST_ASSERT(generated != cells->end());

        sim::ChunkGrid grid;
        PPR_TEST_ASSERT(not grid.setCell({1u, 1u}, *generated));
        physics::Scene scene;
        PPR_TEST_ASSERT(not scene.initialize({}));
        auto colliders = physics::ChunkColliders::install({1.0f / 3.0f, 0.0f, 0.0f, 4u, 4u});
        PPR_TEST_ASSERT(colliders.has_value());

        const auto packed = lighting::packCell(generated->m_element, static_cast<double>(generated->m_temperature));
        PPR_TEST_ASSERT(packed.has_value());
        Array<u32> words(16u, 0u);
        words[5u] = *packed;
        auto terrain = SlabTerrain::create(4u, std::move(words));
        PPR_TEST_ASSERT(terrain.has_value());
        const std::array interest{physics::ColliderChunkPos{0, 0}};
        PPR_TEST_ASSERT(not colliders->refreshBlocks(scene, terrain->caseWords(), {}, interest, 4u));
        PPR_TEST_ASSERT(colliders->chainCount({0, 0}) == 2u); // Protected rim and generated solid.

        const auto dug = digCells(grid, DigRect{{1u, 1u}, 1u, 1u}, &catalog);
        PPR_TEST_ASSERT(dug.has_value() and dug->m_dug == 1u);
        const auto empty = grid.getCell({1u, 1u});
        PPR_TEST_ASSERT(empty.has_value() and empty->m_element == 0u);
        const std::array writes{SlabCellWrite{
            1u | (1u << 16u), generated->m_element, empty->m_element, generated->m_temperature, empty->m_temperature}};
        PPR_TEST_ASSERT(terrain->apply(writes).has_value());
        const std::array dirty{
            physics::ColliderDualChange{0, 0}, physics::ColliderDualChange{1, 0}, physics::ColliderDualChange{0, 1},
            physics::ColliderDualChange{1, 1}};
        PPR_TEST_ASSERT(not colliders->refreshBlocks(scene, terrain->caseWords(), dirty, interest, 4u));
        PPR_TEST_ASSERT(colliders->chainCount({0, 0}) == 1u);
        PPR_TEST_ASSERT(not scene.shutdown());
    };

    PPR_UNIT_TEST (prepared_world_rejects_invalid_inputs_and_cancellation_before_generation) {
        struct Clock final : ITimerClock {
            mutable u32 m_calls{};

            TimePoint now() const noexcept override {
                ++m_calls;
                return {};
            }
        } clock;

        Fixture fixture;
        config::Diagnostics diagnostics;
        auto catalog = fixture.load(diagnostics);
        PPR_TEST_ASSERT(catalog.has_value());
        const auto unknown = prepareWorld(*catalog, "ppr.test:unknown", 42u, clock);
        PPR_TEST_ASSERT(not unknown and clock.m_calls == 0u);

        const auto incomplete = prepareWorld(ContentCatalog{zero_v}, kWorld, 42u, clock);
        PPR_TEST_ASSERT(not incomplete and incomplete.error() == std::errc::invalid_argument);

        auto [job_context, cancel] = context::withCancelClause(context::background());
        cancel(std::make_error_code(std::errc::operation_canceled));
        const auto cancelled = prepareWorld(std::move(*catalog), kWorld, 42u, clock, {.m_context = job_context});
        PPR_TEST_ASSERT(not cancelled and cancelled.error() == std::errc::operation_canceled);
        const auto cancelled_load = prepareWorld(
            fixture.m_root, kWorld, 42u, clock, diagnostics, {.m_context = job_context});
        PPR_TEST_ASSERT(not cancelled_load and cancelled_load.error() == std::errc::operation_canceled);
        PPR_TEST_ASSERT(clock.m_calls == 0u);
    };

    // ------------------------------------------------------------------
    // split identity and explicit presentation ownership
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (numeric_streams_ignore_manifest_order_comments_and_unused_assets) {
        Fixture fixture;
        config::Diagnostics diagnostics;
        const auto baseline = fixture.load(diagnostics);
        PPR_TEST_ASSERT(baseline.has_value());
        const auto first = compileWorldPlan(*baseline, kWorld, 42u);
        PPR_TEST_ASSERT(first.has_value());

        auto source = loadContentSourceSet(std::array{fixture.m_root}, diagnostics);
        PPR_TEST_ASSERT(source.has_value());
        auto changed = source->source();
        std::ranges::reverse(changed.m_descriptors);
        changed.m_packs.front().m_manifest.m_bytes = reverseTables(changed.m_packs.front().m_manifest.m_bytes);
        changed.m_packs.front().m_manifest.m_bytes += "\n# provenance only\n";

        for (auto &entry: changed.m_descriptors) {
            entry.m_bytes += "\n# provenance only\n";
        }

        auto &manifest = changed.m_packs.front().m_manifest.m_bytes;
        manifest += "\n[assets.aaa_unused]\nkind = 'sim.material'\ndescriptor = 'materials/asset-aaa_unused.toml'\n";
        changed.m_descriptors.push_back(
            {fixture.m_root / "materials/asset-aaa_unused.toml",
                descriptor(changed, fixture.m_root / "basalt.toml").m_bytes});

        const auto moved_path = fixture.m_root / "renamed.toml";
        const auto renamed = std::ranges::find(
            changed.m_descriptors, fixture.m_root / "basalt.toml", &asset::DescriptorSource::m_path);
        PPR_TEST_ASSERT(renamed != changed.m_descriptors.end());
        std::filesystem::rename(renamed->m_path, moved_path);
        renamed->m_path = moved_path;
        const auto location = config::patchScalar(
            manifest, "assets.basalt.descriptor", config::FileValue::text("renamed.toml"), "manifest", diagnostics);
        PPR_TEST_ASSERT(location.has_value());
        const auto relocated = config::applySourcePatch(manifest, *location);
        PPR_TEST_ASSERT(relocated.has_value());
        manifest = *relocated;

        auto imported = loadContentCatalog(changed, diagnostics);
        PPR_TEST_ASSERT(imported.has_value());
        auto owner = std::make_shared<const ContentDescriptorCatalog>(std::move(*imported));
        const auto selected = selectWorldCatalog(owner, baseline->worldId(), kWorldCompileParameters, diagnostics);
        PPR_TEST_ASSERT(selected.has_value());
        PPR_TEST_ASSERT(selected->contentFingerprint() == baseline->contentFingerprint());
        PPR_TEST_ASSERT(selected->presentationDescriptorFingerprint() == baseline->presentationDescriptorFingerprint());
        const auto second = compileWorldPlan(*selected, kWorld, 42u);
        PPR_TEST_ASSERT(second.has_value());

        for (u32 sample = 0u; sample < 32u; ++sample) {
            PPR_TEST_ASSERT(
                first->fields().front().sample(sample * 13.25, 123.75) ==
                second->fields().front().sample(sample * 13.25, 123.75));
        }
    };

    PPR_UNIT_TEST (identity_separates_numeric_appearance_descriptor_and_binary_changes) {
        Fixture fixture;
        useSmallIdentityImages(fixture);
        config::Diagnostics diagnostics;
        auto baseline_value = fixture.load(diagnostics);
        PPR_TEST_ASSERT(baseline_value.has_value());
        auto baseline = std::make_shared<const ContentCatalog>(std::move(*baseline_value));
        const auto baseline_images = present(baseline, diagnostics);
        auto session = fixture.open(diagnostics);
        const auto original = session.draftSnapshot();

        struct Change {
            config::FileValue m_value;
            std::string_view m_key, m_property;
            EContentDocument m_category;
            bool m_numeric;

            Change(
                config::FileValue value, const EContentDocument category, const std::string_view key,
                const std::string_view property, const bool numeric)
                : m_value{std::move(value)}, m_key{key}, m_property{property}, m_category{category},
                  m_numeric{numeric} {
            }
        };

        const Change changes[] = {
            {config::FileValue::floating(2100.0), EContentDocument::elements, "solid", "density", true},
            {config::FileValue::floating(0.02), EContentDocument::fields, "composition",
                "definition.frequency_per_metre", true},
            {config::FileValue::floating(301.0), EContentDocument::biomes, "hearth", "definition.temperature.base_k",
                true},
            {config::FileValue::integer(15), EContentDocument::features, "landing",
                "definition.operations.op_01.action.carve.shape.rectangle.width_fine", true},
            {config::FileValue::floating(0.2), EContentDocument::rules, "caves",
                "definition.payload.cave.threshold.min", true},
            {config::FileValue::integer(129), EContentDocument::worlds, "frontier", "profile.start.x_fine", true},
            {config::FileValue::floating(0.1), EContentDocument::materials, "basalt", "appearance.metallic", false},
            {config::FileValue::floating(0.9), EContentDocument::materials, "basalt", "appearance.roughness", false},
            {config::FileValue::floating(0.1), EContentDocument::materials, "basalt", "appearance.emissive_r", false},
            {config::FileValue::floating(1.1), EContentDocument::materials, "basalt", "appearance.emissive_strength",
                false},
            {config::FileValue::floating(1.6), EContentDocument::materials, "basalt", "appearance.ior", false},
            {config::FileValue::floating(0.9), EContentDocument::materials, "basalt", "appearance.normal_scale", false},
            {config::FileValue::floating(0.1), EContentDocument::materials, "basalt", "appearance.refraction_depth_m",
                false},
            {config::FileValue::text("blend"), EContentDocument::materials, "basalt", "appearance.alpha_mode", false},
            {config::FileValue::text("repeat"), EContentDocument::materials, "basalt", "appearance.texture_sampling",
                false},
            {config::FileValue::floating(0.1), EContentDocument::backgrounds, "skies",
                "definition.layers.layer_0.parallax_factor", false},
            {config::FileValue::text("images/alternate.dds"), EContentDocument::textures, "albedo", "source", false},
        };

        for (const auto &change: changes) {
            PPR_TEST_ASSERT(not session.editDefinition(
                change.m_category, change.m_key, change.m_property, change.m_value, diagnostics));
            const auto candidate = validateContentDraft(session.draftSnapshot(), diagnostics, nullptr, kWorld);
            PPR_TEST_ASSERT(candidate.has_value() and candidate->m_selected);
            const auto &catalog = *candidate->m_selected;
            PPR_TEST_ASSERT((catalog.contentFingerprint() != baseline->contentFingerprint()) == change.m_numeric);
            if (not change.m_numeric) {
                PPR_TEST_ASSERT(
                    catalog.presentationDescriptorFingerprint() != baseline->presentationDescriptorFingerprint());
            }

            PPR_TEST_ASSERT(session.undo().value());
        }

        PPR_TEST_ASSERT(not session.dirty());
        PPR_TEST_ASSERT(session.draftSource().m_descriptors.size() == original.m_source.m_descriptors.size());
        useSmallIdentityImages(fixture, true);
        auto unchanged_value = fixture.load(diagnostics);
        PPR_TEST_ASSERT(unchanged_value.has_value());
        auto unchanged = std::make_shared<const ContentCatalog>(std::move(*unchanged_value));
        PPR_TEST_ASSERT(unchanged->contentFingerprint() == baseline->contentFingerprint());
        PPR_TEST_ASSERT(
            unchanged->presentationDescriptorFingerprint() == baseline->presentationDescriptorFingerprint());
        const auto different_images = present(unchanged, diagnostics);
        PPR_TEST_ASSERT(different_images->fingerprint() != baseline_images->fingerprint());
    };

    // ------------------------------------------------------------------
    // static coverage and palette validation
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (static_coverage_tracks_alpha_mode_and_drives_the_palette) {
        Fixture fixture;
        useSmallIdentityImages(fixture);
        config::Diagnostics diagnostics;

        auto glass = asset::importDescriptor<MaterialAssetDescriptor>(
            {"sandstone.toml", fixture.read("sandstone.toml")}, diagnostics);
        PPR_TEST_ASSERT(glass.has_value());
        glass->m_value.m_appearance.m_alpha_mode = EMaterialAlphaMode::blend;
        glass->m_value.m_appearance.m_color_rgba = "80b0d080";
        fixture.write("sandstone.toml", glass->m_value);

        auto lamp = asset::importDescriptor<MaterialAssetDescriptor>(
            {"masonry.toml", fixture.read("masonry.toml")}, diagnostics);
        PPR_TEST_ASSERT(lamp.has_value());
        lamp->m_value.m_appearance.m_emissive_r = 1.0;
        fixture.write("masonry.toml", lamp->m_value);

        auto selected = fixture.load(diagnostics);
        PPR_TEST_ASSERT(selected.has_value() and not diagnostics.hasErrors());
        auto catalog = std::make_shared<const ContentCatalog>(std::move(*selected));
        const auto *const stone = catalog->findMaterial("basalt");
        const auto *const transparent_solid = catalog->findMaterial("sandstone");
        const auto *const opaque_emissive = catalog->findMaterial("masonry");
        PPR_TEST_ASSERT(stone != nullptr and transparent_solid != nullptr and opaque_emissive != nullptr);
        PPR_TEST_ASSERT(transparent_solid->m_phase == EMaterialPhase::solid);
        PPR_TEST_ASSERT(opaque_emissive->m_emissive_rgb[0u] > 0.0);

        constexpr u16 vacuum_id = 0u;
        const u16 stone_id = stone->m_numeric_id;
        const u16 glass_id = transparent_solid->m_numeric_id;
        const u16 lamp_id = opaque_emissive->m_numeric_id;
        PPR_TEST_ASSERT(catalog->staticCoverage(vacuum_id) == 0u);
        PPR_TEST_ASSERT(catalog->staticCoverage(stone_id) == 1u);
        PPR_TEST_ASSERT(catalog->staticCoverage(glass_id) == 2u);
        PPR_TEST_ASSERT(catalog->staticCoverage(lamp_id) == 1u);

        const std::tuple<u16, u16, bool> transitions[] = {
            {stone_id, glass_id, true},
            {stone_id, lamp_id, false},
            {glass_id, glass_id, false},
            {vacuum_id, stone_id, true},
            {stone_id, vacuum_id, true},
        };
        for (const auto &[before, after, changed]: transitions) {
            PPR_TEST_ASSERT((catalog->staticCoverage(before) != catalog->staticCoverage(after)) == changed);
        }

        const auto prepared = present(catalog, diagnostics);
        const auto packet = captureCatalogPresentation(*prepared, kWorld, stone_id, 3u, 1.0);
        PPR_TEST_ASSERT(packet.has_value() and packet->boundaryMaterial() == stone_id);

        GridStagedFrame stage{};
        PPR_TEST_ASSERT(not buildGridStagedFrame(*packet, stage));
        PPR_TEST_ASSERT(
            std::ranges::find(stage.m_terrain_visuals, glass_id, &GridTerrainVisual::m_material_id) !=
            stage.m_terrain_visuals.end());

        for (const auto &visual: stage.m_terrain_visuals) {
            const bool optical = (visual.m_surface_flags & kGridSurfaceOpticalBlend) != 0u;
            PPR_TEST_ASSERT(optical == (visual.m_material_id == glass_id));
        }
    };

    PPR_UNIT_TEST (catalog_palette_install_rejects_invalid_boundary_ids) {
        Fixture fixture;
        useSmallIdentityImages(fixture);
        config::Diagnostics diagnostics;
        auto selected = fixture.load(diagnostics);
        PPR_TEST_ASSERT(selected.has_value());

        auto catalog = std::make_shared<const ContentCatalog>(std::move(*selected));
        const auto prepared = present(catalog, diagnostics);
        const auto *const water = catalog->findMaterial("water");
        PPR_TEST_ASSERT(water != nullptr and water->m_representation == EMaterialRepresentation::particle);

        constexpr u16 unknown_id = 5u;
        PPR_TEST_ASSERT(catalog->findMaterial(unknown_id) == nullptr);
        for (const u32 id: {0u, u32{unknown_id}, u32{water->m_numeric_id}, 0x10001u}) {
            const auto packet = captureCatalogPresentation(*prepared, kWorld, id, 3u, 1.0);
            PPR_TEST_ASSERT(not packet and packet.error() == std::errc::invalid_argument);
        }
    };

    // ------------------------------------------------------------------
    // same-ID optics projection without numeric world identity changes
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (surface_maps_extend_only_presentation_and_share_prepared_rows) {
        Fixture fixture;
        useSmallIdentityImages(fixture);
        config::Diagnostics diagnostics;
        const auto original = fixture.load(diagnostics);
        PPR_TEST_ASSERT(original.has_value());
        PPR_TEST_ASSERT(original->textureDefinitions().size() == 2u);

        image::TextureDescriptor data;
        data.m_schema_version = 1u;
        data.m_source = "images/arh.dds";
        data.m_role = image::ETextureRole::surface;
        fixture.add("arh", image::kTextureAssetKind, data);
        fixture.write("pack.toml", fixture.m_manifest);

        const auto basalt = fixture.read("basalt.toml");
        const auto sandstone = fixture.read("sandstone.toml");
        const auto water = fixture.read("water.toml") + "\nsurface_texture = 'arh'\n";
        const auto basalt_map = [&](const std::string_view reference, const std::string_view height) {
            auto mapped = basalt;
            const auto start = mapped.find("height_scale_m = ");
            PPR_TEST_ASSERT(start != std::string::npos);
            const auto end = mapped.find('\n', start);
            PPR_TEST_ASSERT(end != std::string::npos);

            mapped.replace(start, end - start, "height_scale_m = " + std::string{height});
            return mapped + "\nsurface_texture = '" + std::string{reference} + "'\n";
        };

        fixture.write("basalt.toml", basalt_map("ppr.test:arh", "0.01"));
        fixture.write("sandstone.toml", sandstone + "\nsurface_texture = 'arh'\n");
        fixture.write("water.toml", water);

        auto selected = fixture.load(diagnostics);
        PPR_TEST_ASSERT(selected.has_value());
        PPR_TEST_ASSERT(selected->contentFingerprint() == original->contentFingerprint());
        PPR_TEST_ASSERT(selected->presentationDescriptorFingerprint() != original->presentationDescriptorFingerprint());
        PPR_TEST_ASSERT(selected->textureDefinitions().size() == 3u);
        PPR_TEST_ASSERT(selected->findMaterial("basalt")->m_surface_texture == "ppr.test:arh");
        PPR_TEST_ASSERT(selected->findMaterial("sandstone")->m_surface_texture == "ppr.test:arh");
        PPR_TEST_ASSERT(selected->findMaterial("water")->m_surface_texture == "ppr.test:arh");

        auto owner = std::make_shared<const ContentCatalog>(std::move(*selected));
        const auto prepared = present(owner, diagnostics);
        const auto basalt_id = owner->findMaterial("basalt")->m_numeric_id;
        const auto packet = captureCatalogPresentation(*prepared, kWorld, basalt_id, 3u, 1.0);
        PPR_TEST_ASSERT(packet.has_value());

        GridStagedFrame stage{};
        PPR_TEST_ASSERT(not buildGridStagedFrame(*packet, stage));
        GridPass pass;
        PPR_TEST_ASSERT(not pass.applyStagedFrame(stage));

        const auto visual = [&](const std::string_view key) -> const GridTerrainVisual & {
            const auto id = owner->findMaterial(key)->m_numeric_id;
            const auto found = std::ranges::find(packet->m_terrain_visuals, id, &GridTerrainVisual::m_material_id);
            PPR_TEST_ASSERT(found != packet->m_terrain_visuals.end());
            return *found;
        };

        const auto index = visual("basalt").m_surface_texture_index;
        PPR_TEST_ASSERT(index < prepared->textures().size());
        PPR_TEST_ASSERT(visual("sandstone").m_surface_texture_index == index);
        PPR_TEST_ASSERT(visual("masonry").m_surface_texture_index == 0xffffffffu);
        PPR_TEST_ASSERT(visual("water").m_surface_texture_index == index and visual("water").m_height_scale_m == 0.0f);
        PPR_TEST_ASSERT(visual("basalt").m_height_scale_m == 0.01f and visual("sandstone").m_height_scale_m == 0.0f);
        PPR_TEST_ASSERT(visual("basalt").m_roughness_reference == 1.0f);

        const auto &texture = prepared->textures()[index];
        PPR_TEST_ASSERT(texture.m_role == image::ETextureRole::surface);
        PPR_TEST_ASSERT(texture.m_image.m_format == image::ENativeImageFormat::bc7_linear);
        PPR_TEST_ASSERT(texture.m_image.m_mip_count == 3u);

        fixture.write("basalt.toml", basalt_map("arh", "0.02"));
        const auto raised = fixture.load(diagnostics);
        PPR_TEST_ASSERT(raised.has_value() and raised->contentFingerprint() == owner->contentFingerprint());
        PPR_TEST_ASSERT(raised->presentationDescriptorFingerprint() != owner->presentationDescriptorFingerprint());

        for (const std::string_view reference: {"albedo", "normal", "hearth", "missing"}) {
            fixture.write("basalt.toml", basalt_map(reference, "0.0"));
            config::Diagnostics errors;
            PPR_TEST_ASSERT(not fixture.load(errors));
            PPR_TEST_ASSERT(errors.hasErrors() and errors.entries().front().m_property == "appearance.surface_texture");
        }
    };

    PPR_UNIT_TEST (material_transport_changes_only_presentation_and_captures_selected_ids) {
        Fixture fixture;
        useSmallIdentityImages(fixture);
        config::Diagnostics diagnostics;
        auto original = fixture.load(diagnostics);
        PPR_TEST_ASSERT(original.has_value());
        const auto numeric = original->contentFingerprint();
        const auto presentation = original->presentationDescriptorFingerprint();
        PPR_TEST_ASSERT(not original->findMaterial("water")->m_transport);

        const auto bytes = fixture.read("water.toml");
        const std::string transport = "\n[appearance.transport]\ncontract_version=1\nmodel='absorbing'\n"
                                      "sigma_r_per_m=0.5\nsigma_g_per_m=1.0\nsigma_b_per_m=0.0\n";
        fixture.write("water.toml", bytes + transport);
        auto changed = fixture.load(diagnostics);
        PPR_TEST_ASSERT(changed.has_value() and changed->contentFingerprint() == numeric);
        PPR_TEST_ASSERT(changed->presentationDescriptorFingerprint() != presentation);
        const auto *const water = changed->findMaterial("water");
        PPR_TEST_ASSERT(
            water != nullptr and
            water->m_transport and
            water->m_transport->m_model == EMaterialOpticalModel::absorbing);

        const u16 water_id = water->m_numeric_id;
        auto owner = std::make_shared<const ContentCatalog>(std::move(*changed));
        const auto prepared = present(owner, diagnostics);
        const auto packet = captureCatalogPresentation(
            *prepared, kWorld, owner->findMaterial("basalt")->m_numeric_id, 3u, 1.0);
        PPR_TEST_ASSERT(packet.has_value());
        const auto visual = std::ranges::find(packet->m_terrain_visuals, water_id, &GridTerrainVisual::m_material_id);
        PPR_TEST_ASSERT(
            visual != packet->m_terrain_visuals.end() and visual->m_transport_model == kGridTransportAbsorbingV1);
        PPR_TEST_ASSERT(visual->m_sigma_per_m[0] == 0.5f and visual->m_sigma_per_m[1] == 1.0f);
        const auto legacy = std::ranges::find(
            packet->m_terrain_visuals, owner->findMaterial("basalt")->m_numeric_id, &GridTerrainVisual::m_material_id);
        PPR_TEST_ASSERT(
            legacy != packet->m_terrain_visuals.end() and legacy->m_transport_model == kGridTransportUnavailable);

        auto adjusted_transport = transport;
        const auto coefficient = adjusted_transport.find("sigma_r_per_m=0.5");
        PPR_TEST_ASSERT(coefficient != std::string::npos);
        adjusted_transport.replace(coefficient, std::string_view{"sigma_r_per_m=0.5"}.size(), "sigma_r_per_m=0.75");
        fixture.write("water.toml", bytes + adjusted_transport);
        const auto adjusted = fixture.load(diagnostics);
        PPR_TEST_ASSERT(adjusted.has_value() and adjusted->contentFingerprint() == numeric);
        PPR_TEST_ASSERT(adjusted->presentationDescriptorFingerprint() != owner->presentationDescriptorFingerprint());

        // Import cross-field validation rejects a declared but incoherent model.
        fixture.write(
            "water.toml", bytes + "\n[appearance.transport]\ncontract_version=1\nmodel='opaque'\nsigma_r_per_m=0.5\n");
        config::Diagnostics errors;
        PPR_TEST_ASSERT(not fixture.load(errors) and errors.hasErrors());
    };

    PPR_UNIT_TEST (explicit_presentation_owns_distinct_usages_and_survives_source_removal) {
        config::Diagnostics diagnostics;
        std::shared_ptr<const ContentPresentation> retained;

        {
            Fixture fixture;
            useSmallIdentityImages(fixture);
            auto value = fixture.load(diagnostics);
            PPR_TEST_ASSERT(value.has_value());
            auto catalog = std::make_shared<const ContentCatalog>(std::move(*value));
            retained = present(catalog, diagnostics, asset::RequestGeneration{7u});
            PPR_TEST_ASSERT(retained->catalog() == catalog and retained->generation() == asset::RequestGeneration{7u});
            PPR_TEST_ASSERT(retained->textures().size() == 2u);

            const auto *const sandstone = catalog->findMaterial("sandstone");
            const auto *const water = catalog->findMaterial("water");
            PPR_TEST_ASSERT(sandstone != nullptr and water != nullptr);
            PPR_TEST_ASSERT(
                sandstone->m_phase == EMaterialPhase::solid and
                sandstone->m_representation == EMaterialRepresentation::terrain);
            PPR_TEST_ASSERT(water->m_phase == EMaterialPhase::liquid);

            const auto packet = captureCatalogPresentation(
                *retained, kWorld, catalog->findMaterial("basalt")->m_numeric_id, 3u, 1.0);
            PPR_TEST_ASSERT(packet.has_value());
            GridStagedFrame stage{};
            PPR_TEST_ASSERT(not buildGridStagedFrame(*packet, stage));

            // Dug terrain retains the original element ID when it becomes
            // particles, so its shading flag follows phase rather than storage.
            const auto solid_visual = std::ranges::find(
                stage.m_terrain_visuals, sandstone->m_numeric_id, &GridTerrainVisual::m_material_id);
            const auto liquid_visual = std::ranges::find(
                stage.m_terrain_visuals, water->m_numeric_id, &GridTerrainVisual::m_material_id);
            PPR_TEST_ASSERT(solid_visual != stage.m_terrain_visuals.end());
            PPR_TEST_ASSERT(liquid_visual != stage.m_terrain_visuals.end());
            PPR_TEST_ASSERT(
                (solid_visual->m_surface_flags & kGridSurfaceParticleSolid) != 0u and
                (solid_visual->m_surface_flags & kGridSurfaceParticleLiquid) == 0u);
            PPR_TEST_ASSERT(
                (liquid_visual->m_surface_flags & kGridSurfaceParticleLiquid) != 0u and
                (liquid_visual->m_surface_flags & kGridSurfaceParticleSolid) == 0u);

            PPR_TEST_ASSERT(solid_visual->m_normal_texture_index < stage.m_terrain_images.size());
            PPR_TEST_ASSERT(
                stage.m_terrain_images[solid_visual->m_normal_texture_index].m_format ==
                image::ENativeImageFormat::bc5_linear);
            PPR_TEST_ASSERT((solid_visual->m_surface_flags & kGridSurfaceOctNormal) != 0u);

            for (const auto &texture: retained->textures()) {
                PPR_TEST_ASSERT(texture.m_image.m_width == 4u and texture.m_image.m_height == 4u);
                PPR_TEST_ASSERT(texture.m_image.m_mip_count == 3u and texture.m_image.m_storage.isOwned());
                PPR_TEST_ASSERT(texture.m_image.m_is_srgb == (texture.m_role == image::ETextureRole::colour));
            }

            const auto before = retained->textures().front().m_image.m_storage.getBufferData().front();
            auto shared = retained->textures().front().m_image.m_storage;
            auto mutable_copy = shared.moveToUnique();
            const auto mutable_bytes = mutable_copy.getMutableData();
            PPR_TEST_ASSERT(mutable_bytes.has_value());
            mutable_bytes->front() ^= std::byte{1u};
            PPR_TEST_ASSERT(retained->textures().front().m_image.m_storage.getBufferData().front() == before);

            fixture.write("images/color.dds", "corrupt");
            PPR_TEST_ASSERT(fixture.load(diagnostics).has_value());
            auto request = ContentPresentationRequest::start(
                catalog, asset::RequestGeneration{8u}, context::background(), diagnostics);
            PPR_TEST_ASSERT(request.has_value());
            PPR_TEST_ASSERT(not request->finish(diagnostics));
        }

        const auto scratch = mem::ScratchPad::open();
        Array<std::string, mem::ScratchPad> reuse(64u, std::string(128u, 'x'));
        PPR_TEST_ASSERT(retained->textures().front().m_image.m_storage.isOwned());
        PPR_TEST_ASSERT(not retained->textures().front().m_image.m_storage.getBufferData().empty());
    };

    // ------------------------------------------------------------------
    // source epochs and independently owned image reuse
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (definition_edits_recompose_current_presentation_with_unchanged_owned_images) {
        Fixture fixture;
        useSmallIdentityImages(fixture);
        config::Diagnostics diagnostics;
        auto session = fixture.open(diagnostics);
        const auto epoch = session.sourceEpoch();
        PPR_TEST_ASSERT(epoch != nullptr);

        const auto original = validateContentDraft(session.draftSnapshot(), diagnostics, nullptr, kWorld);
        PPR_TEST_ASSERT(original.has_value() and original->m_selected);

        auto previous = present(original->m_selected, diagnostics, asset::RequestGeneration{1u}, epoch);
        const auto pixels = previous->textures().front().m_image.m_storage.getBufferData().data();
        const auto source_path = previous->textures().front().m_source_path;

        auto comment = session.draftSnapshot();
        const auto comment_source = std::ranges::find(
            comment.m_source.m_descriptors, fixture.m_root / "solid.toml", &asset::DescriptorSource::m_path);
        PPR_TEST_ASSERT(comment_source != comment.m_source.m_descriptors.end());

        comment_source->m_bytes += "\n# author comment\n";

        const auto commented = validateContentDraft(comment, diagnostics, nullptr, kWorld);
        PPR_TEST_ASSERT(commented.has_value() and commented->m_selected);

        const auto unchanged = present(
            commented->m_selected, diagnostics, asset::RequestGeneration{2u}, comment.m_source_epoch, previous);
        PPR_TEST_ASSERT(unchanged->catalog() == commented->m_selected and unchanged->catalog() != previous->catalog());
        PPR_TEST_ASSERT(unchanged->generation() == asset::RequestGeneration{2u} and unchanged->sourceEpoch() == epoch);
        PPR_TEST_ASSERT(
            unchanged->work().m_read_count == 0u and
            unchanged->work().m_prepared_count == 0u and
            unchanged->work().m_reused_count == 2u);
        PPR_TEST_ASSERT(unchanged->fingerprint() == previous->fingerprint());

        PPR_TEST_ASSERT(not session.editDefinition(
            EContentDocument::elements, "solid", "density", config::FileValue::floating(2100.0), diagnostics));
        PPR_TEST_ASSERT(session.sourceEpoch() == epoch and session.draftSnapshot().m_source_epoch == epoch);

        const auto density = validateContentDraft(session.draftSnapshot(), diagnostics, nullptr, kWorld);
        PPR_TEST_ASSERT(density.has_value() and density->m_selected);

        const auto recomposed = present(
            density->m_selected, diagnostics, asset::RequestGeneration{3u}, epoch, unchanged);
        PPR_TEST_ASSERT(recomposed->catalog()->contentFingerprint() != previous->catalog()->contentFingerprint());
        PPR_TEST_ASSERT(recomposed->fingerprint() != previous->fingerprint());
        PPR_TEST_ASSERT(recomposed->work().m_read_count == 0u and recomposed->work().m_reused_count == 2u);

        const std::weak_ptr<const ContentPresentation> previous_owner = previous;
        previous.reset();
        PPR_TEST_ASSERT(previous_owner.expired());
        PPR_TEST_ASSERT(recomposed->textures().front().m_image.m_storage.getBufferData().data() == pixels);
        PPR_TEST_ASSERT(recomposed->textures().front().m_source_path == source_path);

        PPR_TEST_ASSERT(session.undo().value());
        PPR_TEST_ASSERT(session.sourceEpoch() == epoch);
    };

    PPR_UNIT_TEST (texture_source_edit_prepares_one_image_while_null_epoch_disables_reuse) {
        Fixture fixture;
        useSmallIdentityImages(fixture);
        config::Diagnostics diagnostics;
        auto session = fixture.open(diagnostics);
        const auto original = validateContentDraft(session.draftSnapshot(), diagnostics, nullptr, kWorld);
        PPR_TEST_ASSERT(original.has_value() and original->m_selected);

        const auto previous = present(
            original->m_selected, diagnostics, asset::RequestGeneration{1u}, session.sourceEpoch());

        fixture.write("images/alternate.dds", fixture.read("images/color.dds"));
        PPR_TEST_ASSERT(not session.editDefinition(
            EContentDocument::textures, "albedo", "source", config::FileValue::text("images/alternate.dds"),
            diagnostics));

        const auto edited = validateContentDraft(session.draftSnapshot(), diagnostics, nullptr, kWorld);
        PPR_TEST_ASSERT(edited.has_value() and edited->m_selected);

        const auto changed = present(
            edited->m_selected, diagnostics, asset::RequestGeneration{2u}, session.sourceEpoch(), previous);
        PPR_TEST_ASSERT(
            changed->work().m_read_count == 1u and
            changed->work().m_prepared_count == 1u and
            changed->work().m_reused_count == 1u);
        PPR_TEST_ASSERT(changed->fingerprint() != previous->fingerprint());

        const auto fresh = present(edited->m_selected, diagnostics, asset::RequestGeneration{3u}, {}, changed);
        PPR_TEST_ASSERT(not fresh->sourceEpoch());
        PPR_TEST_ASSERT(fresh->work().m_read_count == 2u and fresh->work().m_reused_count == 0u);
    };

    PPR_UNIT_TEST (independent_open_epochs_force_binary_reread_even_with_equal_size_and_time) {
        Fixture fixture;
        useSmallIdentityImages(fixture);
        config::Diagnostics diagnostics;
        auto first = fixture.open(diagnostics);
        const auto original = validateContentDraft(first.draftSnapshot(), diagnostics, nullptr, kWorld);
        PPR_TEST_ASSERT(original.has_value() and original->m_selected);

        const auto previous = present(
            original->m_selected, diagnostics, asset::RequestGeneration{1u}, first.sourceEpoch());
        const auto path = fixture.m_root / "images/color.dds";
        const auto size = std::filesystem::file_size(path);
        const auto time = std::filesystem::last_write_time(path);

        useSmallIdentityImages(fixture, true);
        std::filesystem::last_write_time(path, time);
        PPR_TEST_ASSERT(std::filesystem::file_size(path) == size and std::filesystem::last_write_time(path) == time);

        auto reloaded = fixture.open(diagnostics);
        PPR_TEST_ASSERT(reloaded.sourceEpoch() and reloaded.sourceEpoch() != first.sourceEpoch());

        const auto selected = validateContentDraft(reloaded.draftSnapshot(), diagnostics, nullptr, kWorld);
        PPR_TEST_ASSERT(selected.has_value() and selected->m_selected);

        const auto fresh = present(
            selected->m_selected, diagnostics, asset::RequestGeneration{2u}, reloaded.sourceEpoch(), previous);
        PPR_TEST_ASSERT(fresh->work().m_read_count == 2u and fresh->work().m_reused_count == 0u);
        PPR_TEST_ASSERT(fresh->fingerprint() != previous->fingerprint());
        const auto colourFingerprint = [](const ContentPresentation &presentation) {
            const auto textures = presentation.textures();
            const auto colour = std::ranges::find(textures, image::ETextureRole::colour, &ContentTexture::m_role);
            PPR_TEST_ASSERT(colour != textures.end());
            return colour->m_source_fingerprint;
        };
        PPR_TEST_ASSERT(colourFingerprint(*fresh) != colourFingerprint(*previous));
    };

    PPR_UNIT_TEST (required_texture_limits_missing_and_cancel_are_errors) {
        Fixture fixture;
        useSmallIdentityImages(fixture);
        config::Diagnostics diagnostics;
        auto value = fixture.load(diagnostics);
        PPR_TEST_ASSERT(value.has_value());
        auto catalog = std::make_shared<const ContentCatalog>(std::move(*value));
        const auto original = fixture.read("images/color.dds");

        std::filesystem::resize_file(fixture.m_root / "images/color.dds", kMaxTextureInputBytes + 1u);
        const auto oversized = ContentPresentationRequest::start(
            catalog, asset::RequestGeneration{1u}, context::background(), diagnostics);
        PPR_TEST_ASSERT(not oversized and oversized.error() == config::EConfigErrc::out_of_range);

        fixture.write("images/color.dds", original);
        PPR_TEST_ASSERT(std::filesystem::remove(fixture.m_root / "images/color.dds"));
        const auto before_absence = diagnostics.size();
        const auto absent = ContentPresentationRequest::start(
            catalog, asset::RequestGeneration{2u}, context::background(), diagnostics);
        PPR_TEST_ASSERT(not absent and absent.error() == std::errc::no_such_file_or_directory);
        PPR_TEST_ASSERT(diagnostics.size() == before_absence + 1u);
        PPR_TEST_ASSERT(diagnostics.entries().back().m_property == "source");
        const auto definitions = catalog->textureDefinitions();
        const auto colour = std::ranges::find_if(definitions, [](const auto &definition) {
            return definition.m_descriptor.m_value.m_role == image::ETextureRole::colour;
        });
        PPR_TEST_ASSERT(colour != definitions.end());
        PPR_TEST_ASSERT(diagnostics.entries().back().m_location == colour->m_descriptor.m_source.m_path.string());

        auto [job_context, cancel] = context::withCancelClause(context::background());
        cancel(std::make_error_code(std::errc::operation_canceled));
        const auto cancelled = loadContentCatalog(fixture.m_root, diagnostics, job_context.get());
        PPR_TEST_ASSERT(not cancelled and cancelled.error() == std::errc::operation_canceled);
        const auto cancelled_images = ContentPresentationRequest::start(
            catalog, asset::RequestGeneration{3u}, job_context, diagnostics);
        PPR_TEST_ASSERT(not cancelled_images and cancelled_images.error() == std::errc::operation_canceled);

        fixture.write("images/color.dds", original);
        auto admitted = ContentPresentationRequest::start(
            catalog, asset::RequestGeneration{4u}, context::background(), diagnostics);
        PPR_TEST_ASSERT(admitted.has_value());
        admitted->cancel();
        const auto stopped = admitted->finish(diagnostics);
        PPR_TEST_ASSERT(not stopped and stopped.error() == std::errc::operation_canceled);
    };

    PPR_UNIT_TEST (earlier_dds_inspection_failure_precedes_later_texture_failure) {
        Fixture fixture;
        const auto unsupported = pP::tests::makeDdsFixture(4u, 4u, 28u);
        fixture.write(
            "images/unsupported.dds", {reinterpret_cast<const char *>(unsupported.data()), unsupported.size()});
        fixture.write("images/broken.dds", "corrupt");
        config::Diagnostics diagnostics;
        const auto original = fixture.load(diagnostics);
        PPR_TEST_ASSERT(original.has_value() and original->textureDefinitions().size() == 2u);

        const auto first = original->textureDefinitions().front();
        const auto second = original->textureDefinitions().back();

        // Assign the failure roles in the selected closure's actual ID order;
        // lexical descriptor names do not determine preparation precedence.
        auto first_descriptor = first.m_descriptor.m_value;
        first_descriptor.m_source = "images/unsupported.dds";
        fixture.write(first.m_descriptor.m_source.m_path.filename().string(), first_descriptor);

        auto broken = second.m_descriptor.m_value;
        broken.m_source = "images/broken.dds";
        fixture.write(second.m_descriptor.m_source.m_path.filename().string(), broken);

        auto value = fixture.load(diagnostics);
        PPR_TEST_ASSERT(value.has_value());
        auto catalog = std::make_shared<const ContentCatalog>(std::move(*value));
        PPR_TEST_ASSERT(catalog->textureDefinitions().front().m_id == first.m_id);

        auto request = ContentPresentationRequest::start(
            catalog, asset::RequestGeneration{1u}, context::background(), diagnostics);
        PPR_TEST_ASSERT(request.has_value());

        const auto result = request->finish(diagnostics);
        PPR_TEST_ASSERT(not result and result.error() == std::errc::function_not_supported);
        PPR_TEST_ASSERT(diagnostics.entries().size() == 2u);
        PPR_TEST_ASSERT(diagnostics.entries().front().m_location == first.m_descriptor.m_source.m_path.string());
        PPR_TEST_ASSERT(diagnostics.entries().front().m_code == std::errc::function_not_supported);
        PPR_TEST_ASSERT(diagnostics.entries().back().m_location == second.m_descriptor.m_source.m_path.string());
        PPR_TEST_ASSERT(diagnostics.entries().back().m_code == std::errc::invalid_argument);
    };

    // ------------------------------------------------------------------
    // descriptor schema and complete candidate validation
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (old_formats_ranges_references_and_versions_reject_without_binary_work) {
        Fixture fixture;
        config::Diagnostics diagnostics;
        auto session = fixture.open(diagnostics);
        const auto original = fixture.read("hearth.toml");
        PPR_TEST_ASSERT(not session.editBiome(
            "hearth", "definition.composition.cover.bed_dip", config::FileValue::floating(1.0), diagnostics));
        const auto range = validateContentDraft(session.draftSnapshot(), diagnostics);
        PPR_TEST_ASSERT(not range and range.error() == config::EConfigErrc::out_of_range);
        PPR_TEST_ASSERT(not saveContentDraft(session.draftSnapshot(), diagnostics));
        PPR_TEST_ASSERT(fixture.read("hearth.toml") == original);
        PPR_TEST_ASSERT(session.undo().value());

        PPR_TEST_ASSERT(not session.editBiome(
            "hearth", "definition.temperature.field", config::FileValue::text("missing"), diagnostics));
        PPR_TEST_ASSERT(not validateContentDraft(session.draftSnapshot(), diagnostics));
        PPR_TEST_ASSERT(session.undo().value());
        PPR_TEST_ASSERT(not session.editDefinition(
            EContentDocument::elements, "solid", "schema_version", config::FileValue::integer(99), diagnostics));
        const auto version = validateContentDraft(session.draftSnapshot(), diagnostics);
        PPR_TEST_ASSERT(not version and version.error() == config::EConfigErrc::out_of_range);
        PPR_TEST_ASSERT(session.undo().value());

        fixture.write("pack.toml", "schema_version = 1\npack_id = 'old'\n[files]\nmaterials = 'materials.toml'\n");
        PPR_TEST_ASSERT(not loadContentCatalog(fixture.m_root, diagnostics));
        PPR_TEST_ASSERT(not std::filesystem::exists(fixture.m_root / "images/color.dds"));
    };

    PPR_UNIT_TEST (valid_selected_world_does_not_hide_broken_unselected_world) {
        Fixture fixture;
        config::Diagnostics diagnostics;
        auto session = fixture.open(diagnostics);
        PPR_TEST_ASSERT(not session.editDefinition(
            EContentDocument::worlds, "hollows", "profile.start.marker", config::FileValue::text("missing"),
            diagnostics));
        const auto draft = session.draftSnapshot();
        auto definitions = loadContentCatalog(draft.m_source, diagnostics);
        PPR_TEST_ASSERT(definitions.has_value());
        auto owner = std::make_shared<const ContentDescriptorCatalog>(std::move(*definitions));
        const auto selected = resolveContentWorld(*owner, kWorld, diagnostics);
        PPR_TEST_ASSERT(selected.has_value());
        PPR_TEST_ASSERT(selectWorldCatalog(owner, *selected, draft.m_parameters, diagnostics).has_value());

        PPR_TEST_ASSERT(not validateContentDraft(draft, diagnostics, nullptr, kWorld));
        PPR_TEST_ASSERT(not saveContentDraft(draft, diagnostics));
        PPR_TEST_ASSERT(
            fixture.read("hollows.toml") != descriptor(draft.m_source, fixture.m_root / "hollows.toml").m_bytes);
    };

    PPR_UNIT_TEST (public_snapshots_reject_null_and_duplicate_ownership_records) {
        Fixture fixture;
        config::Diagnostics diagnostics;
        auto session = fixture.open(diagnostics);
        auto missing = session.draftSnapshot();
        missing.m_baseline.m_descriptors.front().m_target.reset();
        const auto null_validation = validateContentDraft(missing, diagnostics);
        PPR_TEST_ASSERT(not null_validation and null_validation.error() == std::errc::invalid_argument);
        const auto null_save = saveContentDraft(std::move(missing), diagnostics);
        PPR_TEST_ASSERT(not null_save and null_save.error() == std::errc::invalid_argument);

        auto duplicate = session.draftSnapshot();
        duplicate.m_baseline.m_descriptors.push_back(duplicate.m_baseline.m_descriptors.front());
        const auto duplicate_validation = validateContentDraft(duplicate, diagnostics);
        PPR_TEST_ASSERT(not duplicate_validation and duplicate_validation.error() == std::errc::invalid_argument);
        const auto duplicate_save = saveContentDraft(std::move(duplicate), diagnostics);
        PPR_TEST_ASSERT(not duplicate_save and duplicate_save.error() == std::errc::invalid_argument);
        PPR_TEST_ASSERT(not session.dirty());
    };

    PPR_UNIT_TEST (multi_pack_authoring_requires_qualified_names_and_checks_untouched_packs) {
        Fixture fixture;
        fixture.write(
            "addon/pack.toml", "schema_version = 1\npack_id = 'ppr.addon'\n"
                               "[assets.noise]\nkind = 'sim.field'\ndescriptor = 'noise.toml'\n");
        sim::asset::FieldDescriptor field;
        field.m_schema_version = 1u;
        field.m_definition.m_frequency_per_metre = 0.01;
        fixture.write("addon/noise.toml", field);
        const std::filesystem::path roots[] = {fixture.m_root, fixture.m_root / "addon"};
        config::Diagnostics diagnostics;
        auto opened = ContentAuthoringSession::open(roots, diagnostics);
        PPR_TEST_ASSERT(opened.has_value());
        auto session = std::move(*opened);
        const auto revision = session.revision();

        PPR_TEST_ASSERT(
            session.editBiome(
                "hearth", "definition.temperature.base_k", config::FileValue::floating(301.0), diagnostics) ==
            config::EConfigErrc::cross_field_invalid);
        PPR_TEST_ASSERT(session.revision() == revision and not session.dirty());
        PPR_TEST_ASSERT(not session.editBiome(
            "ppr.test:hearth", "definition.temperature.base_k", config::FileValue::floating(301.0), diagnostics));
        PPR_TEST_ASSERT(
            session.cloneDefinition(EContentDocument::fields, "ppr.test:composition", "ppr.addon:copy", diagnostics) ==
            std::errc::file_exists);

        const auto external = fixture.read("addon/noise.toml");
        fixture.write("addon/noise.toml", external + "\n# external pack edit\n");
        const auto rejected = saveContentDraft(session.draftSnapshot(), diagnostics);
        PPR_TEST_ASSERT(not rejected and rejected.error() == config::EConfigErrc::cross_field_invalid);
        PPR_TEST_ASSERT(
            fixture.read("hearth.toml") == *ledger(session.baselineSource(), fixture.m_root / "hearth.toml").m_bytes);

        fixture.write("addon/noise.toml", external);
        save(session, diagnostics);
    };

    PPR_UNIT_TEST (workshop_property_metadata_tracks_descriptor_schemas_and_reference_categories) {
        const config::Document document;
        const auto metadata = [&](const EContentDocument category, const std::string_view property) {
            return contentPropertyDescriptor(category, property, document, "selected");
        };

        const auto probability = metadata(EContentDocument::biomes, "definition.formation.probability");
        PPR_TEST_ASSERT(probability and probability->m_min == 0.0 and probability->m_max == 0.2);

        const auto phase = metadata(EContentDocument::elements, "phase");
        PPR_TEST_ASSERT(phase and phase->m_choices.size() == sim::asset::Element::phase_domain.m_entries.size());
        PPR_TEST_ASSERT(std::ranges::find(phase->m_choices, "liquid") != phase->m_choices.end());

        const auto octaves = metadata(EContentDocument::fields, "definition.octaves");
        PPR_TEST_ASSERT(octaves and octaves->m_min == 1.0 and octaves->m_max == 16.0);

        const auto frequency = metadata(EContentDocument::fields, "definition.frequency_per_metre");
        PPR_TEST_ASSERT(frequency and frequency->m_exclusive_min and std::isfinite(frequency->m_slider_max));

        const auto band = metadata(EContentDocument::biomes, "definition.composition.cover.bed_dip");
        PPR_TEST_ASSERT(band and band->m_min == -0.5 and band->m_max == 0.5);

        const auto weight = metadata(EContentDocument::biomes, "definition.composition.cover.materials.stone.weight");
        PPR_TEST_ASSERT(weight and weight->m_exclusive_min and weight->m_min == 0.0);

        const auto operation = metadata(
            EContentDocument::features, "definition.operations.op_01.action.carve.shape.tag");
        PPR_TEST_ASSERT(operation and operation->m_choices.size() == 3u);

        const auto element = metadata(EContentDocument::materials, "element");
        PPR_TEST_ASSERT(element and not element->m_optional);

        const auto material = metadata(EContentDocument::biomes, "definition.surface_layers.soil.material");
        PPR_TEST_ASSERT(material and material->m_reference_category == EContentDocument::materials);

        const auto kind = metadata(EContentDocument::rules, "definition.payload.tag");
        PPR_TEST_ASSERT(kind and not kind->m_read_only and kind->m_choices.size() == 6u);
        PPR_TEST_ASSERT(not metadata(EContentDocument::rules, "definition.payload.cave.unknown"));

        const auto lifetime = operation->m_choices;
        PPR_TEST_ASSERT(lifetime.front() == "rectangle");
    };

    // ------------------------------------------------------------------
    // authoring history and independent definition edits
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (authoring_all_descriptor_categories_clone_delete_and_round_trip) {
        Fixture fixture;
        config::Diagnostics diagnostics;
        auto session = fixture.open(diagnostics);
        const auto original = session.draftSnapshot();
        constexpr std::array<std::string_view, kContentDocumentCount> keys{
            "basalt", "hearth", "composition", "landing", "frontier", "caves", "solid", "albedo", "skies"};
        PPR_TEST_ASSERT(not session.dirty());

        for (std::size_t index = 0u; index < keys.size(); ++index) {
            const auto category = static_cast<EContentDocument>(index);
            const auto copy = "copy_" + std::to_string(index);
            PPR_TEST_ASSERT(not session.cloneDefinition(category, keys[index], copy, diagnostics));
            const auto copied_path = target(session, copy, contentAssetKind(category), diagnostics);
            const auto cloned = session.draftSnapshot();
            PPR_TEST_ASSERT(cloned.m_source.m_descriptors.size() == original.m_source.m_descriptors.size() + 1u);
            PPR_TEST_ASSERT(not std::filesystem::exists(copied_path));
            PPR_TEST_ASSERT(session.dirty());

            PPR_TEST_ASSERT(session.undo().value());
            PPR_TEST_ASSERT(not session.dirty());

            PPR_TEST_ASSERT(session.redo().value());
            PPR_TEST_ASSERT(session.dirty());
            PPR_TEST_ASSERT(
                descriptor(session.draftSource(), copied_path).m_bytes ==
                descriptor(cloned.m_source, copied_path).m_bytes);

            PPR_TEST_ASSERT(not session.deleteDefinition(category, copy, diagnostics));

            PPR_TEST_ASSERT(session.undo().value());
            PPR_TEST_ASSERT(
                descriptor(session.draftSource(), copied_path).m_bytes ==
                descriptor(cloned.m_source, copied_path).m_bytes);

            PPR_TEST_ASSERT(session.redo().value());

            PPR_TEST_ASSERT(not session.revert());
            PPR_TEST_ASSERT(not session.dirty());
        }

        PPR_TEST_ASSERT(
            session.cloneDefinition(EContentDocument::materials, "basalt", "basalt", diagnostics) ==
            std::errc::file_exists);

        const auto revision = session.revision();
        const auto unrelated = fixture.read("basalt.toml");
        fixture.write("materials/asset-taken.toml", unrelated);
        PPR_TEST_ASSERT(
            session.cloneDefinition(EContentDocument::materials, "basalt", "taken", diagnostics) ==
            config::EConfigErrc::cross_field_invalid);
        PPR_TEST_ASSERT(session.revision() == revision and not session.dirty());
        PPR_TEST_ASSERT(fixture.read("materials/asset-taken.toml") == unrelated);

        PPR_TEST_ASSERT(not session.deleteDefinition(EContentDocument::fields, "composition", diagnostics));
        PPR_TEST_ASSERT(not validateContentDraft(session.draftSnapshot(), diagnostics));
        PPR_TEST_ASSERT(not saveContentDraft(session.draftSnapshot(), diagnostics));
        PPR_TEST_ASSERT(session.undo().value() and not session.dirty());
    };

    PPR_UNIT_TEST (authoring_optional_group_and_variant_transactions_are_atomic) {
        Fixture fixture;
        config::Diagnostics diagnostics;
        auto session = fixture.open(diagnostics);
        const auto original = session.draftSnapshot();
        const auto material_path = fixture.m_root / "basalt.toml";
        const auto feature_path = fixture.m_root / "landing.toml";
        PPR_TEST_ASSERT(not session.dirty());

        PPR_TEST_ASSERT(not session.clearDefinitionProperty(
            EContentDocument::materials, "basalt", "appearance.normal_texture", diagnostics));
        const auto cleared = descriptor(session.draftSource(), material_path).m_bytes;
        PPR_TEST_ASSERT(cleared != descriptor(original.m_source, material_path).m_bytes);
        PPR_TEST_ASSERT(session.dirty());

        const auto revision = session.revision();
        PPR_TEST_ASSERT(not session.clearDefinitionProperty(
            EContentDocument::materials, "basalt", "appearance.normal_texture", diagnostics));
        PPR_TEST_ASSERT(session.revision() == revision);
        PPR_TEST_ASSERT(session.dirty());

        PPR_TEST_ASSERT(
            session.clearDefinitionProperty(
                EContentDocument::materials, "basalt", "appearance.display_name", diagnostics) ==
            config::EConfigErrc::cross_field_invalid);
        PPR_TEST_ASSERT(session.revision() == revision and session.dirty());

        PPR_TEST_ASSERT(session.undo().value() and not session.dirty());

        PPR_TEST_ASSERT(session.redo().value());
        PPR_TEST_ASSERT(session.dirty());
        PPR_TEST_ASSERT(descriptor(session.draftSource(), material_path).m_bytes == cleared);

        PPR_TEST_ASSERT(session.undo().value());
        PPR_TEST_ASSERT(not session.dirty());

        const auto before_same_tag = session.revision();
        PPR_TEST_ASSERT(not session.editDefinition(
            EContentDocument::features, "landing", "definition.operations.op_01.action.tag",
            config::FileValue::text("carve"), diagnostics));
        PPR_TEST_ASSERT(not session.editDefinition(
            EContentDocument::features, "landing", "definition.operations.op_01.action.carve.shape.tag",
            config::FileValue::text("rectangle"), diagnostics));
        PPR_TEST_ASSERT(session.revision() == before_same_tag and not session.dirty());

        PPR_TEST_ASSERT(not session.editDefinition(
            EContentDocument::features, "landing", "definition.operations.op_01.action.carve.shape.tag",
            config::FileValue::text("capsule"), diagnostics));
        const auto invalid = session.draftSnapshot();
        PPR_TEST_ASSERT(not validateContentDraft(invalid, diagnostics));

        PPR_TEST_ASSERT(session.undo().value());
        PPR_TEST_ASSERT(
            descriptor(session.draftSource(), feature_path).m_bytes ==
            descriptor(original.m_source, feature_path).m_bytes);

        PPR_TEST_ASSERT(session.redo().value());
        PPR_TEST_ASSERT(
            descriptor(session.draftSource(), feature_path).m_bytes ==
            descriptor(invalid.m_source, feature_path).m_bytes);

        PPR_TEST_ASSERT(session.undo().value());

        const auto ellipse = config::decode(
            "tag = 'ellipse'\n[ellipse]\nwidth_fine = 16\nheight_fine = 16\n", "replacement", diagnostics,
            config::EDecodeMode::tree);
        PPR_TEST_ASSERT(ellipse.has_value());
        PPR_TEST_ASSERT(not session.replaceDefinitionSubtree(
            EContentDocument::features, "landing", "definition.operations.op_01.action.carve.shape", *ellipse,
            diagnostics));
        const auto variant = session.draftSnapshot();
        PPR_TEST_ASSERT(validateContentDraft(variant, diagnostics).has_value());

        PPR_TEST_ASSERT(session.undo().value());

        PPR_TEST_ASSERT(session.redo().value());
        PPR_TEST_ASSERT(
            descriptor(session.draftSource(), feature_path).m_bytes ==
            descriptor(variant.m_source, feature_path).m_bytes);

        const auto temperature = config::decode(
            "field = 'composition'\nbase_k = 301.0\nvariation_k = 2.0\n", "replacement", diagnostics,
            config::EDecodeMode::tree);
        PPR_TEST_ASSERT(temperature.has_value());
        PPR_TEST_ASSERT(not session.replaceDefinitionSubtree(
            EContentDocument::biomes, "hearth", "definition.temperature", *temperature, diagnostics));
        const auto grouped = session.draftSnapshot();
        PPR_TEST_ASSERT(validateContentDraft(grouped, diagnostics).has_value());

        PPR_TEST_ASSERT(session.undo().value());

        PPR_TEST_ASSERT(session.redo().value());
        PPR_TEST_ASSERT(
            descriptor(session.draftSource(), fixture.m_root / "hearth.toml").m_bytes ==
            descriptor(grouped.m_source, fixture.m_root / "hearth.toml").m_bytes);
        PPR_TEST_ASSERT(
            descriptor(session.draftSource(), material_path).m_bytes ==
            descriptor(original.m_source, material_path).m_bytes);
    };

    PPR_UNIT_TEST (authoring_validation_and_save_preserve_newer_drafts_and_revision_history) {
        Fixture fixture;
        config::Diagnostics diagnostics;
        auto session = fixture.open(diagnostics);
        const auto catalog = session.validatedCatalog();
        const auto baseline_revision = session.validatedRevision();
        PPR_TEST_ASSERT(not session.dirty() and not session.canUndo());

        PPR_TEST_ASSERT(not session.editBiome(
            "hearth", "definition.temperature.base_k", config::FileValue::floating(301.0), diagnostics));
        PPR_TEST_ASSERT(session.dirty());

        const auto submitted = session.draftSnapshot();
        auto validated = validateContentDraft(submitted, diagnostics, nullptr, kWorld);
        PPR_TEST_ASSERT(validated.has_value());
        PPR_TEST_ASSERT(session.acceptValidation(submitted.m_revision, validated->m_definitions));
        PPR_TEST_ASSERT(session.dirty());

        PPR_TEST_ASSERT(not session.editBiome(
            "hearth", "definition.temperature.base_k", config::FileValue::floating(302.0), diagnostics));
        const auto newer = session.draftSnapshot();
        PPR_TEST_ASSERT(not session.acceptValidation(submitted.m_revision, catalog));
        PPR_TEST_ASSERT(session.dirty());

        auto saved = saveContentDraft(submitted, diagnostics);
        PPR_TEST_ASSERT(saved.has_value() and not saved->m_error);
        PPR_TEST_ASSERT(not session.acceptSave(std::move(*saved)) and session.dirty());
        PPR_TEST_ASSERT(
            descriptor(session.draftSource(), fixture.m_root / "hearth.toml").m_bytes ==
            descriptor(newer.m_source, fixture.m_root / "hearth.toml").m_bytes);
        PPR_TEST_ASSERT(session.validatedRevision() != baseline_revision);
        save(session, diagnostics);

        auto reopened = fixture.open(diagnostics);
        PPR_TEST_ASSERT(not reopened.dirty());

        auto moved = std::move(reopened);
        PPR_TEST_ASSERT(not moved.dirty());

        reopened = std::move(moved);
        PPR_TEST_ASSERT(not reopened.dirty());
        PPR_TEST_ASSERT(
            descriptor(reopened.draftSource(), fixture.m_root / "hearth.toml").m_bytes ==
            descriptor(session.draftSource(), fixture.m_root / "hearth.toml").m_bytes);

        PPR_TEST_ASSERT(session.undo().value() and session.dirty());

        PPR_TEST_ASSERT(not session.revert());
        PPR_TEST_ASSERT(not session.dirty() and not session.canUndo() and not session.canRedo());
    };

    // ------------------------------------------------------------------
    // partial saves, ownership conflicts and history restoration
    // ------------------------------------------------------------------

    class CancelAfterDiskCommit final : public IContext {
        std::string m_path, m_expected;
        SharedContext m_parent{context::background()};

    public:
        CancelAfterDiskCommit(const std::filesystem::path &path, std::string expected)
            : m_path{path.string()}, m_expected{std::move(expected)} {
        }

        std::error_code error() const noexcept override {
            // Nonthrowing C I/O observes a physical result, independent of query count.
            std::FILE *file{};
#ifdef _WIN32
            if (::fopen_s(&file, m_path.c_str(), "rb") != 0) {
                return {};
            }
#else
            file = std::fopen(m_path.c_str(), "rb");
#endif

            if (file == nullptr) {
                return {};
            }

            bool matches = true;
            for (const char byte: m_expected) {
                if (std::fgetc(file) != byte) {
                    matches = false;
                    break;
                }
            }

            const auto ending = std::fgetc(file);
            matches = matches and ending < 0 and std::feof(file) != 0 and std::ferror(file) == 0;
            std::fclose(file);
            return matches ? std::make_error_code(std::errc::operation_canceled) : std::error_code{};
        }

        std::optional<const opaque::Block::Value *> value(const string_literal key) const noexcept override {
            return m_parent->value(key);
        }

        TagPtr<ISignal> subscribeEvent(TagPtr<ISignal> signal) noexcept override {
            return m_parent->subscribeEvent(std::move(signal));
        }

        void unsubscribeEvent(TagPtr<ISignal> signal, TagPtr<ISignal> restore) noexcept override {
            m_parent->unsubscribeEvent(std::move(signal), std::move(restore));
        }

        bool pollEvent() noexcept override {
            return error() != std::error_code{};
        }

        void resetEvent() noexcept override {
            m_parent->resetEvent();
        }
    };

    PPR_UNIT_TEST (cancellation_after_physical_success_retains_every_observed_disk_outcome) {
        Fixture fixture;
        config::Diagnostics diagnostics;
        auto session = fixture.open(diagnostics);
        const auto catalog = session.validatedCatalog();
        PPR_TEST_ASSERT(not session.editBiome(
            "hearth", "definition.temperature.base_k", config::FileValue::floating(301.0), diagnostics));
        PPR_TEST_ASSERT(not session.editDefinition(
            EContentDocument::fields, "composition", "definition.frequency_per_metre",
            config::FileValue::floating(0.02), diagnostics));
        const auto submitted = session.draftSnapshot();
        const auto field_path = fixture.m_root / "composition.toml";
        const auto biome_path = fixture.m_root / "hearth.toml";
        CancelAfterDiskCommit cancellation{field_path, descriptor(submitted.m_source, field_path).m_bytes};
        PPR_TEST_ASSERT(not cancellation.error());

        auto result = saveContentDraft(submitted, diagnostics, std::addressof(cancellation));
        PPR_TEST_ASSERT(
            result.has_value() and result->m_error == std::errc::operation_canceled and not result->m_catalog);
        PPR_TEST_ASSERT(fixture.read("composition.toml") == descriptor(submitted.m_source, field_path).m_bytes);
        PPR_TEST_ASSERT(fixture.read("hearth.toml") == descriptor(submitted.m_source, biome_path).m_bytes);
        PPR_TEST_ASSERT(ledger(result->m_snapshot.m_baseline, field_path).m_bytes == fixture.read("composition.toml"));
        PPR_TEST_ASSERT(ledger(result->m_snapshot.m_baseline, biome_path).m_bytes == fixture.read("hearth.toml"));

        PPR_TEST_ASSERT(not session.editBiome(
            "hearth", "definition.temperature.base_k", config::FileValue::floating(302.0), diagnostics));
        const auto newer = session.draftSnapshot();
        PPR_TEST_ASSERT(session.dirty());

        PPR_TEST_ASSERT(not session.acceptSave(std::move(*result)) and session.validatedCatalog() == catalog);
        PPR_TEST_ASSERT(
            descriptor(session.draftSource(), biome_path).m_bytes == descriptor(newer.m_source, biome_path).m_bytes);
        PPR_TEST_ASSERT(session.dirty());
        save(session, diagnostics);
    };

    PPR_UNIT_TEST (canceled_save_adoption_clears_dirty_when_all_current_bytes_reached_disk) {
        Fixture fixture;
        config::Diagnostics diagnostics;
        auto session = fixture.open(diagnostics);
        const auto catalog = session.validatedCatalog();
        PPR_TEST_ASSERT(not session.dirty());

        PPR_TEST_ASSERT(not session.editBiome(
            "hearth", "definition.temperature.base_k", config::FileValue::floating(301.0), diagnostics));
        PPR_TEST_ASSERT(not session.editDefinition(
            EContentDocument::fields, "composition", "definition.frequency_per_metre",
            config::FileValue::floating(0.02), diagnostics));
        PPR_TEST_ASSERT(session.dirty());

        const auto submitted = session.draftSnapshot();
        const auto field_path = fixture.m_root / "composition.toml";
        const auto biome_path = fixture.m_root / "hearth.toml";
        CancelAfterDiskCommit cancellation{field_path, descriptor(submitted.m_source, field_path).m_bytes};
        PPR_TEST_ASSERT(not cancellation.error());

        auto result = saveContentDraft(submitted, diagnostics, std::addressof(cancellation));
        PPR_TEST_ASSERT(
            result.has_value() and result->m_error == std::errc::operation_canceled and not result->m_catalog);
        PPR_TEST_ASSERT(fixture.read("composition.toml") == descriptor(submitted.m_source, field_path).m_bytes);
        PPR_TEST_ASSERT(fixture.read("hearth.toml") == descriptor(submitted.m_source, biome_path).m_bytes);

        PPR_TEST_ASSERT(not session.acceptSave(std::move(*result)));
        PPR_TEST_ASSERT(session.validatedCatalog() == catalog);
        PPR_TEST_ASSERT(not session.dirty());
        PPR_TEST_ASSERT(session.canUndo());

        PPR_TEST_ASSERT(session.undo().value());
        PPR_TEST_ASSERT(session.dirty());

        PPR_TEST_ASSERT(session.redo().value());
        PPR_TEST_ASSERT(not session.dirty());
    };

    PPR_UNIT_TEST (save_checks_all_owned_sources_and_never_adopts_external_bytes) {
        Fixture fixture;
        config::Diagnostics diagnostics;
        auto session = fixture.open(diagnostics);
        PPR_TEST_ASSERT(not session.editBiome(
            "hearth", "definition.temperature.base_k", config::FileValue::floating(301.0), diagnostics));
        const auto before = session.draftSnapshot();
        const auto field = fixture.read("composition.toml");
        fixture.write("composition.toml", field + "\n# external untouched descriptor\n");
        const auto conflict = saveContentDraft(before, diagnostics);
        PPR_TEST_ASSERT(not conflict and conflict.error() == config::EConfigErrc::cross_field_invalid);
        PPR_TEST_ASSERT(session.revision() == before.m_revision and session.dirty());
        PPR_TEST_ASSERT(
            fixture.read("hearth.toml") == *ledger(before.m_baseline, fixture.m_root / "hearth.toml").m_bytes);
        PPR_TEST_ASSERT(descriptor(session.draftSource(), fixture.m_root / "composition.toml").m_bytes == field);

        fixture.write("composition.toml", field);
        fixture.write("pack.toml", fixture.m_manifest + "\n# external manifest\n");
        const auto manifest_conflict = saveContentDraft(before, diagnostics);
        PPR_TEST_ASSERT(
            not manifest_conflict and manifest_conflict.error() == config::EConfigErrc::cross_field_invalid);

        fixture.write("pack.toml", fixture.m_manifest);
        auto [job_context, cancel] = context::withCancelClause(context::background());
        cancel(std::make_error_code(std::errc::operation_canceled));
        const auto cancelled = saveContentDraft(before, diagnostics, job_context.get());
        PPR_TEST_ASSERT(not cancelled and cancelled.error() == std::errc::operation_canceled);
        PPR_TEST_ASSERT(
            fixture.read("hearth.toml") == *ledger(before.m_baseline, fixture.m_root / "hearth.toml").m_bytes);
    };

    PPR_UNIT_TEST (descriptor_failure_blocks_manifest_and_obsolete_removal) {
        Fixture fixture;
        config::Diagnostics diagnostics;
        auto session = fixture.open(diagnostics);
        PPR_TEST_ASSERT(not session.cloneDefinition(EContentDocument::fields, "composition", "x", diagnostics));
        PPR_TEST_ASSERT(not session.cloneDefinition(EContentDocument::fields, "composition", "y", diagnostics));
        PPR_TEST_ASSERT(not session.deleteDefinition(EContentDocument::materials, "spare", diagnostics));
        const auto x = target(session, "x", sim::asset::kFieldKind, diagnostics);
        const auto y = target(session, "y", sim::asset::kFieldKind, diagnostics);
        const auto y_temporary = y.lexically_relative(fixture.m_root).generic_string() + ".workshop.tmp";
        fixture.write(y_temporary, "another owner");
        const auto before = session.draftSnapshot();
        const auto catalog = session.validatedCatalog();
        auto result = saveContentDraft(before, diagnostics);
        PPR_TEST_ASSERT(result.has_value() and result->m_error == std::errc::io_error and not result->m_catalog);
        PPR_TEST_ASSERT(std::filesystem::exists(x) and not std::filesystem::exists(y));
        PPR_TEST_ASSERT(fixture.read("pack.toml") == fixture.m_manifest);
        PPR_TEST_ASSERT(std::filesystem::exists(fixture.m_root / "Odd-Original.TOML"));
        PPR_TEST_ASSERT(ledger(result->m_snapshot.m_baseline, x).m_bytes.has_value());
        PPR_TEST_ASSERT(not ledger(result->m_snapshot.m_baseline, y).m_bytes.has_value());
        PPR_TEST_ASSERT(not session.acceptSave(std::move(*result)));
        PPR_TEST_ASSERT(session.validatedCatalog() == catalog and session.dirty());
        PPR_TEST_ASSERT(fixture.read(y_temporary) == "another owner");
        PPR_TEST_ASSERT(std::filesystem::remove(fixture.m_root / y_temporary));
        save(session, diagnostics);
        PPR_TEST_ASSERT(not std::filesystem::exists(fixture.m_root / "Odd-Original.TOML"));
    };

    PPR_UNIT_TEST (manifest_failure_retains_orphan_ledger_and_newer_x_and_y_intent) {
        Fixture fixture;
        config::Diagnostics diagnostics;
        auto session = fixture.open(diagnostics);
        PPR_TEST_ASSERT(not session.cloneDefinition(EContentDocument::fields, "composition", "x", diagnostics));
        const auto x = target(session, "x", sim::asset::kFieldKind, diagnostics);
        const auto submitted = session.draftSnapshot();
        fixture.write("pack.toml.workshop.tmp", "another owner");
        auto partial = saveContentDraft(submitted, diagnostics);
        PPR_TEST_ASSERT(partial.has_value() and partial->m_error == std::errc::io_error);
        PPR_TEST_ASSERT(std::filesystem::exists(x));
        PPR_TEST_ASSERT(fixture.read("pack.toml") == fixture.m_manifest);

        PPR_TEST_ASSERT(not session.editDefinition(
            EContentDocument::fields, "x", "definition.frequency_per_metre", config::FileValue::floating(0.02),
            diagnostics));
        PPR_TEST_ASSERT(not session.cloneDefinition(EContentDocument::fields, "composition", "y", diagnostics));
        const auto y = target(session, "y", sim::asset::kFieldKind, diagnostics);
        const auto newer = session.draftSnapshot();
        PPR_TEST_ASSERT(session.dirty());

        PPR_TEST_ASSERT(not session.acceptSave(std::move(*partial)));
        PPR_TEST_ASSERT(session.dirty());
        PPR_TEST_ASSERT(ledger(session.baselineSource(), x).m_bytes == descriptor(submitted.m_source, x).m_bytes);
        PPR_TEST_ASSERT(not ledger(session.baselineSource(), y).m_bytes);
        PPR_TEST_ASSERT(descriptor(session.draftSource(), x).m_bytes == descriptor(newer.m_source, x).m_bytes);
        PPR_TEST_ASSERT(descriptor(session.draftSource(), y).m_bytes == descriptor(newer.m_source, y).m_bytes);

        PPR_TEST_ASSERT(std::filesystem::remove(fixture.m_root / "pack.toml.workshop.tmp"));
        save(session, diagnostics);
        PPR_TEST_ASSERT(
            fixture.read(x.lexically_relative(fixture.m_root).generic_string()) ==
            descriptor(newer.m_source, x).m_bytes);
        PPR_TEST_ASSERT(std::filesystem::exists(y));
        PPR_TEST_ASSERT(session.undo().value());
        PPR_TEST_ASSERT(session.undo().value());
        PPR_TEST_ASSERT(descriptor(session.draftSource(), x).m_bytes == descriptor(submitted.m_source, x).m_bytes);
        PPR_TEST_ASSERT(session.dirty());
        save(session, diagnostics);
        PPR_TEST_ASSERT(not std::filesystem::exists(y));
    };

    PPR_UNIT_TEST (saved_delete_undo_restores_exact_arbitrary_path_and_reappearance_conflicts) {
        Fixture fixture;
        config::Diagnostics diagnostics;
        auto session = fixture.open(diagnostics);
        const auto path = fixture.m_root / "Odd-Original.TOML";
        const auto original = fixture.read("Odd-Original.TOML");
        PPR_TEST_ASSERT(not session.deleteDefinition(EContentDocument::materials, "spare", diagnostics));
        save(session, diagnostics);
        PPR_TEST_ASSERT(not std::filesystem::exists(path));
        PPR_TEST_ASSERT(not ledger(session.baselineSource(), path).m_bytes);
        PPR_TEST_ASSERT(session.undo().value());
        PPR_TEST_ASSERT(target(session, "spare", sim::asset::kMaterialKind, diagnostics) == path);
        save(session, diagnostics);
        PPR_TEST_ASSERT(fixture.read("Odd-Original.TOML") == original);

        PPR_TEST_ASSERT(session.redo().value());
        save(session, diagnostics);
        PPR_TEST_ASSERT(session.undo().value());
        fixture.write("Odd-Original.TOML", original);
        const auto reappeared = saveContentDraft(session.draftSnapshot(), diagnostics);
        PPR_TEST_ASSERT(not reappeared and reappeared.error() == config::EConfigErrc::cross_field_invalid);
        PPR_TEST_ASSERT(session.dirty() and fixture.read("Odd-Original.TOML") == original);
    };

    PPR_UNIT_TEST (obsolete_orphan_cleanup_blocks_fresh_growth_but_desired_orphans_are_reusable) {
#ifdef _WIN32
        Fixture fixture;
        config::Diagnostics diagnostics;
        auto session = fixture.open(diagnostics);
        PPR_TEST_ASSERT(not session.cloneDefinition(EContentDocument::fields, "composition", "x", diagnostics));
        const auto x = target(session, "x", sim::asset::kFieldKind, diagnostics);
        fixture.write("pack.toml.workshop.tmp", "another owner");
        auto orphaned = saveContentDraft(session.draftSnapshot(), diagnostics);
        PPR_TEST_ASSERT(orphaned.has_value() and orphaned->m_error == std::errc::io_error);
        PPR_TEST_ASSERT(not session.acceptSave(std::move(*orphaned)));
        PPR_TEST_ASSERT(std::filesystem::remove(fixture.m_root / "pack.toml.workshop.tmp"));

        // MSVC streams allow reading but deny deletion/replacement of this file.
        std::ifstream locked{x, std::ios::binary};
        PPR_TEST_ASSERT(locked.good());
        save(session, diagnostics);
        PPR_TEST_ASSERT(ledger(session.baselineSource(), x).m_bytes.has_value());
        locked.close();

        PPR_TEST_ASSERT(session.undo().value());
        fixture.write("pack.toml.workshop.tmp", "another owner");
        auto removed_manifest = saveContentDraft(session.draftSnapshot(), diagnostics);
        PPR_TEST_ASSERT(removed_manifest.has_value() and removed_manifest->m_error == std::errc::io_error);
        PPR_TEST_ASSERT(not session.acceptSave(std::move(*removed_manifest)));
        PPR_TEST_ASSERT(std::filesystem::remove(fixture.m_root / "pack.toml.workshop.tmp"));
        save(session, diagnostics);
        PPR_TEST_ASSERT(not std::filesystem::exists(x));

        PPR_TEST_ASSERT(session.redo().value());
        fixture.write("pack.toml.workshop.tmp", "another owner");
        auto unpublished = saveContentDraft(session.draftSnapshot(), diagnostics);
        PPR_TEST_ASSERT(unpublished.has_value() and unpublished->m_error == std::errc::io_error);
        PPR_TEST_ASSERT(not session.acceptSave(std::move(*unpublished)));
        PPR_TEST_ASSERT(std::filesystem::remove(fixture.m_root / "pack.toml.workshop.tmp"));
        PPR_TEST_ASSERT(session.undo().value());
        PPR_TEST_ASSERT(not session.cloneDefinition(EContentDocument::fields, "composition", "y", diagnostics));
        const auto y = target(session, "y", sim::asset::kFieldKind, diagnostics);
        locked.open(x, std::ios::binary);
        PPR_TEST_ASSERT(locked.good());
        auto blocked = saveContentDraft(session.draftSnapshot(), diagnostics);
        PPR_TEST_ASSERT(blocked.has_value() and blocked->m_error != std::error_code{});
        PPR_TEST_ASSERT(not std::filesystem::exists(y) and std::filesystem::exists(x));
        PPR_TEST_ASSERT(not session.acceptSave(std::move(*blocked)));

        locked.close();
        save(session, diagnostics);
        PPR_TEST_ASSERT(not std::filesystem::exists(x) and std::filesystem::exists(y));
#endif
    };

    // ------------------------------------------------------------------
    // queued workshop requests and external-owner teardown
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (authored_start_attaches_the_requested_presentation_to_the_playable_world) {
        Fixture fixture;
        useSmallIdentityImages(fixture);
        config::Diagnostics diagnostics;
        auto session = fixture.open(diagnostics);
        PPR_TEST_ASSERT(not session.setWorldEdge(1024u));

        const ColonyDriverDesc request{.m_seed = 42u, .m_world_generation = 37u, .m_world_edge = 1024u};
        auto driver = prepareAuthoredGame(
            {session.draftSnapshot(), std::string{kWorld}}, request, ITimerClock::steady(),
            {.m_context = context::background()}, diagnostics);
        PPR_TEST_ASSERT(driver and *driver);

        const auto *const world = (*driver)->preparedWorld();
        PPR_TEST_ASSERT(world and world->presentation());
        PPR_TEST_ASSERT(world->presentation()->catalog() == world->catalogOwner());
        PPR_TEST_ASSERT(world->presentation()->generation() == asset::RequestGeneration{request.m_world_generation});
        PPR_TEST_ASSERT((*driver)->worldGeneration() == request.m_world_generation);
        PPR_TEST_ASSERT((*driver)->grid().edge() == request.m_world_edge);
        PPR_TEST_ASSERT(not (*driver)->shutdown());
    };

    PPR_UNIT_TEST (authored_start_uses_owned_draft_and_restoration_proofs_before_generation_cancellation) {
        Fixture fixture;
        useSmallIdentityImages(fixture);
        config::Diagnostics diagnostics;
        auto session = fixture.open(diagnostics);
        PPR_TEST_ASSERT(not session.cloneDefinition(
            EContentDocument::materials, "ppr.test:basalt", "ppr.test:authored_clone", diagnostics));

        const AuthoredGameSource source{session.draftSnapshot(), std::string{kWorld}};
        const auto disk_path = target(session, "ppr.test:basalt", sim::asset::kMaterialKind, diagnostics);
        fixture.write(disk_path.string(), "this is not a descriptor");
        PPR_TEST_ASSERT(not std::filesystem::exists(
            target(session, "ppr.test:authored_clone", sim::asset::kMaterialKind, diagnostics)));

        auto [work_context, cancel] = context::withCancelClause(context::background());
        struct CancelAtGeneration final : ITimerClock {
            context::CancelClauseFunc &m_cancel;
            mutable bool m_generation_entered{};

            explicit CancelAtGeneration(context::CancelClauseFunc &cancel) : m_cancel(cancel) {
            }

            TimePoint now() const noexcept override {
                m_generation_entered = true;
                m_cancel(std::make_error_code(std::errc::operation_canceled));
                return {};
            }
        } clock{cancel};

        // Generation receives an explicit clock only after the owned descriptors validate and compile.
        // The on-disk descriptor is invalid and the unsaved clone has no file; neither may replace the snapshot.
        auto prepared = prepareAuthoredGame(
            source, {.m_seed = 42u, .m_world_generation = 1u}, clock, {.m_context = work_context}, diagnostics);
        PPR_TEST_ASSERT(not prepared and prepared.error() == std::errc::operation_canceled);
        PPR_TEST_ASSERT(clock.m_generation_entered);

        auto invalid_profile = source;
        invalid_profile.m_profile = "ppr.test:missing";
        diagnostics.clear();
        auto rejected = prepareAuthoredGame(
            invalid_profile, {.m_seed = 42u, .m_world_generation = 1u}, clock, {.m_context = context::background()},
            diagnostics);
        PPR_TEST_ASSERT(not rejected and rejected.error() != std::errc::operation_canceled);
        PPR_TEST_ASSERT(diagnostics.hasErrors());

        clock.m_generation_entered = false;
        auto cancelled = prepareAuthoredGame(
            source, {.m_seed = 42u, .m_world_generation = 1u}, clock, {.m_context = work_context}, diagnostics);
        PPR_TEST_ASSERT(not cancelled and cancelled.error() == std::errc::operation_canceled);
        PPR_TEST_ASSERT(not clock.m_generation_entered);
    };

    PPR_UNIT_TEST (workshop_open_and_reload_preserve_edits_to_the_selected_path) {
        Fixture fixture;
        ParallelScheduler pool{"Document roots", 1u, static_cast<std::size_t>(hal::page_granularity)};
        WorldgenWorkshop workshop{pool, ITimerClock::steady()};
        WorldgenPanelState panel{};
        WorkshopDocuments documents{panel};
        const auto settle = [&] {
            while (workshop.busy()) {
                PPR_TEST_ASSERT(not workshop.update());
                std::this_thread::yield();
            }

            PPR_TEST_ASSERT(not documents.settle(workshop));
            PPR_TEST_ASSERT(not documents.loading() and not documents.pending());
        };

        PPR_TEST_ASSERT(documents.open(workshop) == std::errc::invalid_argument);
        PPR_TEST_ASSERT(not documents.pending() and not documents.loading());

        documents.setRoot(fixture.m_root);
        PPR_TEST_ASSERT(documents.loadedSourceSelected());
        PPR_TEST_ASSERT(not documents.open(workshop) and documents.loading());
        panel.m_root.front() = '\0';
        settle();
        PPR_TEST_ASSERT(workshop.session() and not documents.loadedSourceSelected());
        const auto epoch = workshop.session()->sourceEpoch();

        PPR_TEST_ASSERT(not documents.reload(workshop) and documents.loading());
        settle();
        PPR_TEST_ASSERT(workshop.session() and workshop.session()->sourceEpoch() != epoch);
        PPR_TEST_ASSERT(documents.loadedRoot() == fixture.m_root.lexically_normal().string());
        PPR_TEST_ASSERT(panel.m_root.front() == '\0' and not documents.loadedSourceSelected());
        PPR_TEST_ASSERT(not workshop.shutdown());
    };

    PPR_UNIT_TEST (workshop_queued_requests_preserve_newer_drafts_and_require_current_discard_authority) {
        struct Clock final : ITimerClock {
            TimePoint m_now{};

            TimePoint now() const noexcept override {
                return m_now;
            }
        } clock;

        Fixture fixture;
        useSmallIdentityImages(fixture);
        ParallelScheduler pool{"Workshop request contracts", 1u, static_cast<std::size_t>(hal::page_granularity)};
        WorldgenWorkshop workshop{pool, clock};
        const auto settle = [&]() {
            while (workshop.busy()) {
                PPR_TEST_ASSERT(not workshop.update());
                std::this_thread::yield();
            }
        };

        const std::filesystem::path missing[]{fixture.m_root / "missing"};
        const std::filesystem::path roots[]{fixture.m_root};
        PPR_TEST_ASSERT(not workshop.open(missing));
        PPR_TEST_ASSERT(not workshop.open(roots));
        PPR_TEST_ASSERT(workshop.busy() and workshop.session() == nullptr);
        workshop.cancel();
        PPR_TEST_ASSERT(not workshop.busy());
        PPR_TEST_ASSERT(not workshop.update() and workshop.session() == nullptr);
        PPR_TEST_ASSERT(not workshop.open(roots));
        settle();
        auto *const session = workshop.session();
        PPR_TEST_ASSERT(session != nullptr and not session->dirty());
        const auto initial_epoch = session->sourceEpoch();
        const auto initial_source = session->draftSnapshot().m_source;
        PPR_TEST_ASSERT(workshop.setWorldEdge(1536u) == std::errc::invalid_argument);
        for (const u32 edge: {1024u, 2048u, 4096u}) {
            const auto previous = session->draftSnapshot();
            const auto old_catalog = session->validatedCatalog();
            PPR_TEST_ASSERT(not workshop.setWorldEdge(edge));
            PPR_TEST_ASSERT(session->draftSnapshot().m_parameters.m_world_edge == edge);
            PPR_TEST_ASSERT(session->revision() == previous.m_revision + 1u);
            PPR_TEST_ASSERT(session->validatedRevision() != session->revision());
            PPR_TEST_ASSERT(not session->acceptValidation(previous.m_revision, old_catalog));
            PPR_TEST_ASSERT(
                not session->dirty() and not session->canUndo() and session->sourceEpoch() == initial_epoch);
            PPR_TEST_ASSERT(session->draftSource().sameMounts(initial_source));

            const auto selected_revision = session->revision();
            PPR_TEST_ASSERT(not workshop.setWorldEdge(edge));
            PPR_TEST_ASSERT(session->revision() == selected_revision);
            PPR_TEST_ASSERT(workshop.setWorldEdge(edge == 1024u ? 2048u : 1024u) == std::errc::device_or_resource_busy);
            settle();
            PPR_TEST_ASSERT(session->validatedRevision() == session->revision() and not workshop.draftInvalid());
        }

        const auto original = session->draftSnapshot();
        const auto catalog = session->validatedCatalog();
        const auto validated_revision = session->validatedRevision();
        config::Diagnostics diagnostics;
        PPR_TEST_ASSERT(not session->editBiome(
            "hearth", "definition.temperature.base_k", config::FileValue::floating(301.0), diagnostics));
        const auto submitted = session->draftSnapshot();
        WorldgenPanelState panel{};
        WorkshopDocuments documents{panel};
        PPR_TEST_ASSERT(not documents.requestExit(workshop));
        PPR_TEST_ASSERT(documents.exiting() and not documents.exitAuthorized());

        PPR_TEST_ASSERT(not workshop.validate());
        PPR_TEST_ASSERT(not session->editBiome(
            "hearth", "definition.temperature.base_k", config::FileValue::floating(302.0), diagnostics));
        const auto newer = session->draftSnapshot();
        settle();
        // Discard authorization belongs to the revision shown in the modal.
        PPR_TEST_ASSERT(documents.resolve(workshop, ui::EUnsavedAction::discard) == std::errc::operation_not_permitted);
        PPR_TEST_ASSERT(documents.pending() and not documents.exitAuthorized());
        PPR_TEST_ASSERT(not documents.resolve(workshop, ui::EUnsavedAction::cancel));
        PPR_TEST_ASSERT(not documents.pending() and not documents.exitAuthorized());

        PPR_TEST_ASSERT(workshop.session() == session and session->revision() == newer.m_revision);
        PPR_TEST_ASSERT(session->validatedRevision() == validated_revision and session->validatedCatalog() == catalog);
        PPR_TEST_ASSERT(
            descriptor(session->draftSource(), fixture.m_root / "hearth.toml").m_bytes ==
            descriptor(newer.m_source, fixture.m_root / "hearth.toml").m_bytes);

        PPR_TEST_ASSERT(workshop.open(roots) == std::errc::operation_not_permitted);
        PPR_TEST_ASSERT(session->undo().value());
        PPR_TEST_ASSERT(
            descriptor(session->draftSource(), fixture.m_root / "hearth.toml").m_bytes ==
            descriptor(submitted.m_source, fixture.m_root / "hearth.toml").m_bytes);
        PPR_TEST_ASSERT(session->redo().value());

        const auto discard = session->revision();
        PPR_TEST_ASSERT(not workshop.open(roots, discard));
        PPR_TEST_ASSERT(not session->editBiome(
            "hearth", "definition.temperature.base_k", config::FileValue::floating(303.0), diagnostics));
        const auto after_authorization = session->revision();
        settle();
        PPR_TEST_ASSERT(workshop.session() == session and session->revision() == after_authorization);
        PPR_TEST_ASSERT(session->dirty() and session->canUndo());

        PPR_TEST_ASSERT(not workshop.open(roots, session->revision()));
        settle();
        auto *const reopened = workshop.session();
        PPR_TEST_ASSERT(reopened != nullptr and not reopened->dirty());
        PPR_TEST_ASSERT(not reopened->canUndo() and not reopened->canRedo());
        PPR_TEST_ASSERT(
            descriptor(reopened->draftSource(), fixture.m_root / "hearth.toml").m_bytes ==
            descriptor(original.m_source, fixture.m_root / "hearth.toml").m_bytes);

        WorldgenPreviewSpec spec{std::string{kWorld}, "hearth", 42u, reopened->revision()};
        workshop.configureLivePreview(true, spec, EGridDiagnosticMode::material);
        clock.m_now += std::chrono::milliseconds{349};
        PPR_TEST_ASSERT(not workshop.update() and not workshop.busy());
        clock.m_now += std::chrono::milliseconds{1};
        PPR_TEST_ASSERT(not workshop.update() and workshop.busy());
        workshop.cancel();
        settle();
        PPR_TEST_ASSERT(workshop.preview() == nullptr);
        clock.m_now += std::chrono::seconds{1};
        workshop.configureLivePreview(true, spec, EGridDiagnosticMode::material);
        PPR_TEST_ASSERT(not workshop.update() and not workshop.busy());

        workshop.configureLivePreview(false, spec, EGridDiagnosticMode::material);
        workshop.configureLivePreview(true, spec, EGridDiagnosticMode::material);
        PPR_TEST_ASSERT(not workshop.requestPreview(spec, EGridDiagnosticMode::material));
        clock.m_now += std::chrono::seconds{1};
        PPR_TEST_ASSERT(not workshop.update() and workshop.busy());
        settle();
        const auto preview = workshop.previewHandle();
        PPR_TEST_ASSERT(preview and preview->m_spec.m_seed == spec.m_seed and preview->m_presentation);
        PPR_TEST_ASSERT(preview->m_presentation_generation == preview->m_presentation->generation());
        PPR_TEST_ASSERT(*preview->m_presentation_generation != preview->m_spec.m_revision);

        const auto stage = workshop.takePresentation();
        PPR_TEST_ASSERT(stage and stage->m_ack_seed == *preview->m_presentation_generation);
        PPR_TEST_ASSERT(stage->m_content_fingerprint == preview->m_presentation->fingerprint());
        PPR_TEST_ASSERT(
            not exportWorldgenPreview(*preview, reopened->draftSource(), {}, fixture.m_root / "workshop-export"));

        PPR_TEST_ASSERT(not workshop.update() and not workshop.busy());
        PPR_TEST_ASSERT(workshop.previewHandle() == preview);

        const auto opened_epoch = reopened->sourceEpoch();
        PPR_TEST_ASSERT(preview->m_presentation->sourceEpoch() == opened_epoch);
        PPR_TEST_ASSERT(preview->m_presentation->work().m_read_count == 2u);
        PPR_TEST_ASSERT(not workshop.requestPreview(spec, EGridDiagnosticMode::material));
        PPR_TEST_ASSERT(not workshop.update());
        PPR_TEST_ASSERT(not workshop.requestPreview(spec, EGridDiagnosticMode::material));
        settle();
        const auto reused_preview = workshop.previewHandle();
        PPR_TEST_ASSERT(reused_preview and reused_preview != preview);
        PPR_TEST_ASSERT(reused_preview->m_presentation_generation != preview->m_presentation_generation);
        PPR_TEST_ASSERT(reused_preview->m_presentation->sourceEpoch() == opened_epoch);
        PPR_TEST_ASSERT(
            reused_preview->m_presentation->work().m_read_count == 0u and
            reused_preview->m_presentation->work().m_reused_count == 2u);
        PPR_TEST_ASSERT(reused_preview->m_presentation->catalog() == reused_preview->m_catalog);
        PPR_TEST_ASSERT(
            reused_preview->m_presentation->textures().front().m_image.m_storage.getBufferData().data() ==
            preview->m_presentation->textures().front().m_image.m_storage.getBufferData().data());

        const auto before_resize = reopened->draftSnapshot();
        const bool dirty_before_resize = reopened->dirty();
        const bool undo_before_resize = reopened->canUndo();
        PPR_TEST_ASSERT(not workshop.setWorldEdge(2048u));
        PPR_TEST_ASSERT(workshop.preview() == nullptr and not workshop.previewHandle());
        PPR_TEST_ASSERT(reopened->dirty() == dirty_before_resize and reopened->canUndo() == undo_before_resize);
        PPR_TEST_ASSERT(reopened->sourceEpoch() == before_resize.m_source_epoch);
        PPR_TEST_ASSERT(reopened->draftSnapshot().m_parameters.m_world_edge == 2048u);
        settle();
        PPR_TEST_ASSERT(reopened->validatedRevision() == reopened->revision());
        auto resized_spec = spec;
        resized_spec.m_origin = {0u, 0u};
        PPR_TEST_ASSERT(not workshop.requestPreview(resized_spec, EGridDiagnosticMode::material));
        settle();
        const auto resized_preview = workshop.previewHandle();
        PPR_TEST_ASSERT(resized_preview and resized_preview->m_catalog->selectedRecipe());
        PPR_TEST_ASSERT(resized_preview->m_catalog->selectedRecipe()->m_recipe.m_world_edge == 2048u);

        PPR_TEST_ASSERT(not workshop.setWorldEdge(4096u));
        settle();
        PPR_TEST_ASSERT(not workshop.requestPreview(spec, EGridDiagnosticMode::material));
        settle();

        workshop.configureLivePreview(false, spec, EGridDiagnosticMode::material);
        PPR_TEST_ASSERT(not reopened->editBiome(
            "hearth", "definition.composition.cover.bed_dip", config::FileValue::floating(1.0), diagnostics));
        PPR_TEST_ASSERT(not workshop.validate());
        settle();
        PPR_TEST_ASSERT(workshop.draftInvalid() and not workshop.propertyDiagnostics().empty());
        PPR_TEST_ASSERT(std::ranges::any_of(workshop.propertyDiagnostics(), [&](const auto &diagnostic) {
            return diagnostic.m_property == "definition.composition.cover.bed_dip" and
                   diagnostic.m_location.starts_with((fixture.m_root / "hearth.toml").string()) and
                   not diagnostic.m_message.empty();
        }));

        PPR_TEST_ASSERT(reopened->undo().value());
        PPR_TEST_ASSERT(workshop.propertyDiagnostics().empty());

        PPR_TEST_ASSERT(not workshop.open(roots, reopened->revision()));
        settle();
        auto *const reloaded = workshop.session();
        PPR_TEST_ASSERT(reloaded and reloaded->sourceEpoch() != opened_epoch);
        spec.m_revision = reloaded->revision();
        PPR_TEST_ASSERT(not workshop.requestPreview(spec, EGridDiagnosticMode::material));
        settle();
        const auto fresh_preview = workshop.previewHandle();
        PPR_TEST_ASSERT(fresh_preview and fresh_preview->m_presentation->sourceEpoch() == reloaded->sourceEpoch());
        PPR_TEST_ASSERT(
            fresh_preview->m_presentation->work().m_read_count == 2u and
            fresh_preview->m_presentation->work().m_reused_count == 0u);

        PPR_TEST_ASSERT(not workshop.validate());
        // Shutdown drains an admitted request while the explicit scheduler still lives.
        PPR_TEST_ASSERT(not workshop.update());
        PPR_TEST_ASSERT(not workshop.shutdown());
        PPR_TEST_ASSERT(not workshop.busy());
        PPR_TEST_ASSERT(preview->m_presentation->textures().front().m_image.m_storage.isOwned());
    };
}

namespace pP::game::tests {
    // ------------------------------------------------------------------
    // descriptor pack and authoring suite
    // ------------------------------------------------------------------

    const UnitTest pack_content = UnitTest::Named("pack_content") / [](UnitTest::IRun &_) -> void {
        _.recurse({
            detail::pack::catalog_dig_respects_protected_material_and_preflights_the_complete_rectangle,
            detail::pack::construction_accepts_any_cell_rect_and_keeps_occupancy_rules,
            detail::pack::errand_preflight_rejects_invalid_actor_before_any_demolition_writes,
            detail::pack::data_only_material_extension_reaches_raster_tools_and_colliders,
            detail::pack::prepared_world_rejects_invalid_inputs_and_cancellation_before_generation,
            detail::pack::numeric_streams_ignore_manifest_order_comments_and_unused_assets,
            detail::pack::identity_separates_numeric_appearance_descriptor_and_binary_changes,
            detail::pack::static_coverage_tracks_alpha_mode_and_drives_the_palette,
            detail::pack::catalog_palette_install_rejects_invalid_boundary_ids,
            detail::pack::material_transport_changes_only_presentation_and_captures_selected_ids,
            detail::pack::surface_maps_extend_only_presentation_and_share_prepared_rows,
            detail::pack::explicit_presentation_owns_distinct_usages_and_survives_source_removal,
            detail::pack::worldgen_cli_validates_the_selected_dds_payloads,
            detail::pack::definition_edits_recompose_current_presentation_with_unchanged_owned_images,
            detail::pack::texture_source_edit_prepares_one_image_while_null_epoch_disables_reuse,
            detail::pack::independent_open_epochs_force_binary_reread_even_with_equal_size_and_time,
            detail::pack::required_texture_limits_missing_and_cancel_are_errors,
            detail::pack::earlier_dds_inspection_failure_precedes_later_texture_failure,
            detail::pack::old_formats_ranges_references_and_versions_reject_without_binary_work,
            detail::pack::valid_selected_world_does_not_hide_broken_unselected_world,
            detail::pack::public_snapshots_reject_null_and_duplicate_ownership_records,
            detail::pack::multi_pack_authoring_requires_qualified_names_and_checks_untouched_packs,
            detail::pack::workshop_property_metadata_tracks_descriptor_schemas_and_reference_categories,
            detail::pack::authoring_all_descriptor_categories_clone_delete_and_round_trip,
            detail::pack::authoring_optional_group_and_variant_transactions_are_atomic,
            detail::pack::authoring_validation_and_save_preserve_newer_drafts_and_revision_history,
            detail::pack::cancellation_after_physical_success_retains_every_observed_disk_outcome,
            detail::pack::canceled_save_adoption_clears_dirty_when_all_current_bytes_reached_disk,
            detail::pack::save_checks_all_owned_sources_and_never_adopts_external_bytes,
            detail::pack::descriptor_failure_blocks_manifest_and_obsolete_removal,
            detail::pack::manifest_failure_retains_orphan_ledger_and_newer_x_and_y_intent,
            detail::pack::saved_delete_undo_restores_exact_arbitrary_path_and_reappearance_conflicts,
            detail::pack::obsolete_orphan_cleanup_blocks_fresh_growth_but_desired_orphans_are_reusable,
            detail::pack::workshop_open_and_reload_preserve_edits_to_the_selected_path,
            detail::pack::workshop_queued_requests_preserve_newer_drafts_and_require_current_discard_authority,
            detail::pack::authored_start_attaches_the_requested_presentation_to_the_playable_world,
            detail::pack::authored_start_uses_owned_draft_and_restoration_proofs_before_generation_cancellation,
        });
    };

    const UnitTest &gamePackContentTests() noexcept {
        return pack_content;
    }
}
