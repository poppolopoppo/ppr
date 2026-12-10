module;
#include "pP/Macros.h"
#include "pP/UnitTest.h"
#include "../../app/renderer/App.Renderer.Binary16.h"
#include <slang.h>

module engine.tests.app;

import engine.core;
import engine.app;
import engine.image;
import engine.math;
import engine.rhi;
import engine.shader;
import std;

#include "pP/TestImageMipFixture.h"
#include "pP/TestImageDdsFixture.h"

namespace pP::tests::detail {
    // ------------------------------------------------------------------
    // grid pass
    // ------------------------------------------------------------------

    namespace GridTiles {
        [[nodiscard]] CameraSnapshot orthoSnapshot800x600() {
            Camera cam;
            CameraModel model{};
            model.m_camera_mode = ECameraProjection::orthographic;
            cam.updateModel(
                std::chrono::milliseconds{16}, model,
                Viewport{PixelRect{int2{0, 0}, int2{800, 600}}, ViewportLayout{}});
            return cam.getSnapshot();
        }

        // GPU payload layout, shared with grid_tiles.slang: 32 B = 16 rect +
        // four 4-byte fields, 16-aligned. A field-width or order change on
        // either side silently reinterprets every draw, so the contract is
        // pinned here rather than left to a draw that would look plausible.
        PPR_UNIT_TEST (grid_tile_payload_layout_matches_the_shader) {
            PPR_TEST_ASSERT(sizeof(GridTilePayload) == 32u);
            PPR_TEST_ASSERT(alignof(GridTilePayload) == 16u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridTilePayload, m_rect) == 0u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridTilePayload, m_material) == 16u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridTilePayload, m_cell_word_base) == 20u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridTilePayload, m_flags) == 24u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridTilePayload, m_pad) == 28u);
            PPR_TEST_ASSERT(std::is_trivially_copyable_v<GridTilePayload>);
            PPR_TEST_ASSERT(std::is_standard_layout_v<GridTilePayload>);

            // The rest of GridFrame's ABI is checked by static assertions in its declaration.
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridPass::GridFrame, m_view_projection) == 0u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridPass::GridFrame, m_use_visible_ids) == 64u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridPass::GridFrame, m_cell_size_m) == 68u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridPass::GridFrame, m_surface_mode) == 72u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridPass::GridFrame, m_boundary_material_id) == 76u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridPass::GridFrame, m_has_background) == 168u);

            PPR_TEST_ASSERT(sizeof(GridBackgroundLayer) == 32u);
            PPR_TEST_ASSERT(alignof(GridBackgroundLayer) == 16u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridBackgroundLayer, m_texture_index) == 0u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridBackgroundLayer, m_order) == 4u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridBackgroundLayer, m_color_rgba) == 8u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridBackgroundLayer, m_repeat_period_m) == 12u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridBackgroundLayer, m_parallax_factor) == 16u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridBackgroundLayer, m_linear_tint_r) == 20u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridBackgroundLayer, m_linear_tint_g) == 24u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridBackgroundLayer, m_linear_tint_b) == 28u);

            PPR_TEST_ASSERT(sizeof(GridTerrainVisual) == 128u);
            PPR_TEST_ASSERT(alignof(GridTerrainVisual) == 16u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridTerrainVisual, m_reserved_geometry) == 16u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridTerrainVisual, m_filtered_mean_rgb) == 20u);
            PPR_TEST_ASSERT(sizeof(GridTerrainVisual::m_filtered_mean_rgb) == 12u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridTerrainVisual, m_normal_texture_index) == 32u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridTerrainVisual, m_metallic) == 36u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridTerrainVisual, m_emissive_rgb) == 48u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridTerrainVisual, m_surface_flags) == 76u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridTerrainVisual, m_transport_model) == 80u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridTerrainVisual, m_sigma_per_m) == 84u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridTerrainVisual, m_particle_opacity) == 96u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridTerrainVisual, m_particle_sigma_per_m) == 100u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridTerrainVisual, m_surface_texture_index) == 112u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridTerrainVisual, m_height_scale_m) == 116u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridTerrainVisual, m_roughness_reference) == 120u);
            PPR_TEST_ASSERT(PPR_OFFSETOF(GridTerrainVisual, m_reserved_surface) == 124u);
            constexpr GridTerrainVisual absent_surface{};
            PPR_TEST_ASSERT(absent_surface.m_reserved_geometry == 0u);
            PPR_TEST_ASSERT(absent_surface.m_surface_texture_index == 0xffffffffu);
            PPR_TEST_ASSERT(absent_surface.m_height_scale_m == 0.0f and absent_surface.m_roughness_reference == 1.0f);
            PPR_TEST_ASSERT(absent_surface.m_reserved_surface == 0u);

            PPR_TEST_ASSERT(sizeof(math::ContourPoint) == 4u);
            PPR_TEST_ASSERT(sizeof(math::ContourTriangle) == 4u);
            PPR_TEST_ASSERT(sizeof(math::ContourCase) == 16u);
            PPR_TEST_ASSERT(math::contourWords().size_bytes() == 808u);

            // Chunk-sized granularity: one tile per chunk, never a second
            // tiling system; the cache clamps at one entry per world chunk.
            PPR_TEST_ASSERT(GridPass::kTilesPerChunk == 1u);
            PPR_TEST_ASSERT(GridPass::kGridTileCacheCapacity == 1024u);
            PPR_TEST_ASSERT(GridPass::kCellsPerChunk == 16384u);
            PPR_TEST_ASSERT(GridPass::kCellWordsPerChunk == 8192u);
        };

        // ------------------------------------------------------------------
        // slab extraction and copy payloads
        // ------------------------------------------------------------------

        PPR_UNIT_TEST (slab_blocks_merge_only_full_rectangles_and_horizontal_runs) {
            constexpr u32 edge = 32u;
            const u32 stone = *lighting::packCell(1u, 300.0);
            Array<u32> words(edge * edge, 0u);
            const auto empty = SlabTerrain::create(edge, words);
            PPR_TEST_ASSERT(empty.has_value());
            PPR_TEST_ASSERT(empty->block(4u).m_group_counts == SlabGroupCounts{});
            PPR_TEST_ASSERT(empty->nonemptyTiles() == 16u); // virtual-solid rim
            PPR_TEST_ASSERT(std::ranges::all_of(empty->block(4u).m_records, [](const SlabInstance &row) {
                return row == SlabInstance{};
            }));

            std::ranges::fill(words, stone);
            const auto full = SlabTerrain::create(edge, words);
            PPR_TEST_ASSERT(full.has_value());
            const SlabInstance whole{0x0010'0010u, 0x000f'1010u};
            const SlabInstance rim{0x0020'0020u, 0x000f'0101u};
            PPR_TEST_ASSERT(full->block(4u).m_group_counts[15] == 1u);
            PPR_TEST_ASSERT(full->block(4u).m_records.front() == whole);
            PPR_TEST_ASSERT(full->block(8u).m_records.front() == rim);
            PPR_TEST_ASSERT(full->nonemptyTiles() == 0u);

            std::ranges::fill(words, 0u);
            for (u32 y = 17u; y <= 19u; ++y) {
                for (u32 x = 14u; x <= 19u; ++x) {
                    words[y * edge + x] = stone;
                }
            }

            const auto runs = SlabTerrain::create(edge, words);
            PPR_TEST_ASSERT(runs.has_value());
            const auto &west = runs->block(3u);
            const auto &east = runs->block(4u);
            const std::array west_runs{
                SlabInstance{0x0012'000fu, 0x000f'0101u}, SlabInstance{0x0013'000fu, 0x000f'0101u}};
            const std::array east_runs{
                SlabInstance{0x0012'0010u, 0x000f'0104u}, SlabInstance{0x0013'0010u, 0x000f'0104u}};
            const auto full_runs = [](const SlabBlock &block) {
                const u32 count = block.m_group_counts[15];
                const u32 prefix = std::accumulate(block.m_group_counts.begin(), block.m_group_counts.end(), 0u);
                return std::span{block.m_records}.subspan(prefix - count, count);
            };
            PPR_TEST_ASSERT(std::ranges::equal(full_runs(west), west_runs));
            PPR_TEST_ASSERT(std::ranges::equal(full_runs(east), east_runs));
            PPR_TEST_ASSERT(east.m_group_counts[3] == 4u and east.m_group_counts[12] == 4u);
            PPR_TEST_ASSERT(runs->nonemptyTiles() == 18u);
        };

        PPR_UNIT_TEST (slab_incremental_words_and_padded_blocks_match_fresh_extraction) {
            constexpr u32 edge = 35u;
            Array<u32> words(edge * edge, 0u);
            auto incremental = SlabTerrain::create(edge, words);
            PPR_TEST_ASSERT(incremental.has_value());

            const auto batch = [&](const std::span<const SlabCellWrite> writes) {
                for (const auto write: writes) {
                    const u32 x = write.m_xy & 0xffffu;
                    const u32 y = write.m_xy >> 16u;
                    const auto packed = lighting::packCell(write.m_new_id, static_cast<double>(write.m_new_k));
                    PPR_TEST_ASSERT(packed.has_value());
                    words[y * edge + x] = *packed;
                }

                auto result = incremental->apply(writes);
                PPR_TEST_ASSERT(result.has_value());
                const auto fresh = SlabTerrain::create(edge, words);
                PPR_TEST_ASSERT(fresh.has_value());
                PPR_TEST_ASSERT(std::ranges::equal(incremental->staticWords(), fresh->staticWords()));
                PPR_TEST_ASSERT(std::ranges::equal(incremental->caseWords(), fresh->caseWords()));
                PPR_TEST_ASSERT(std::ranges::equal(incremental->tileWords(), fresh->tileWords()));
                PPR_TEST_ASSERT(incremental->nonemptyTiles() == fresh->nonemptyTiles());

                for (u32 block = 0u; block < 9u; ++block) {
                    const auto &actual = incremental->block(block);
                    const auto &expected = fresh->block(block);
                    PPR_TEST_ASSERT(std::memcmp(&actual, &expected, sizeof(SlabBlock)) == 0);
                }

                return std::move(*result);
            };

            const auto edit = [&](const SlabCellWrite write) { return batch(std::span{&write, 1u}); };

            // These four incident duals straddle both block axes.
            constexpr u32 seam = 0x000f'000fu;
            const auto grown = edit({seam, 0u, 1u, 0.0f, 300.0f});
            PPR_TEST_ASSERT(grown.m_blocks.size() == 4u);
            PPR_TEST_ASSERT(grown.m_static_ranges.size() == 1u);
            PPR_TEST_ASSERT(grown.m_static_ranges.front().m_first_word == 15u * edge + 15u);
            PPR_TEST_ASSERT(grown.m_static_ranges.front().m_count == 1u);
            const auto case_at = [&](const u32 x, const u32 y) {
                const u32 k = y * 36u + x;
                return (incremental->caseWords()[k / 8u] >> (4u * (k % 8u))) & 15u;
            };
            PPR_TEST_ASSERT(case_at(15u, 15u) == 4u and case_at(16u, 15u) == 8u);
            PPR_TEST_ASSERT(case_at(15u, 16u) == 2u and case_at(16u, 16u) == 1u);

            const auto heated = edit({seam, 1u, 1u, 300.0f, 450.0f});
            PPR_TEST_ASSERT(heated.m_blocks.empty() and heated.m_static_words.size() == 1u);
            PPR_TEST_ASSERT(heated.m_static_words.front() == *lighting::packCell(1u, 450.0));

            const auto dug = edit({seam, 1u, 0u, 450.0f, 0.0f});
            const auto empty_block = std::ranges::find(dug.m_blocks, 4u, &SlabBlockUpload::m_block_id);
            PPR_TEST_ASSERT(empty_block != dug.m_blocks.end() and empty_block->m_records.empty());
            PPR_TEST_ASSERT(incremental->block(4u).m_records.front() == SlabInstance{});

            // Adjacent writes share two dirty duals and one contiguous static range.
            constexpr std::array grow_pair{
                SlabCellWrite{seam, 0u, 1u, 0.0f, 300.0f}, SlabCellWrite{seam + 1u, 0u, 1u, 0.0f, 300.0f}};
            const auto pair = batch(grow_pair);
            PPR_TEST_ASSERT(pair.m_blocks.size() == 4u);
            PPR_TEST_ASSERT(pair.m_static_ranges.size() == 1u and pair.m_static_ranges.front().m_count == 2u);

            const auto quantized_unchanged = edit({seam, 1u, 1u, 300.0f, 300.01f});
            PPR_TEST_ASSERT(quantized_unchanged.m_blocks.empty() and quantized_unchanged.m_static_ranges.empty());

            std::mt19937 flips{23489u};
            for (u32 i = 0u; i < 80u; ++i) {
                const u32 x = static_cast<u32>(flips() % edge);
                const u32 y = static_cast<u32>(flips() % edge);
                const bool occupied = words[y * edge + x] != 0u;
                edit(
                    {x | (y << 16u), static_cast<u16>(occupied), static_cast<u16>(not occupied),
                        occupied ? 300.0f : 0.0f, occupied ? 0.0f : 300.0f});
            }
        };

        // ------------------------------------------------------------------
        // terrain sampling frame
        // ------------------------------------------------------------------

        PPR_UNIT_TEST (grid_material_footprint_requires_positive_gradient_scales) {
            CameraSnapshot camera{};
            GridPass grid{};

            PPR_TEST_ASSERT(not grid.update(TimeSpan{}, camera));
            PPR_TEST_ASSERT(grid.update(TimeSpan{}, camera, false, float2{1.0f, 0.0f}) == std::errc::invalid_argument);
        };

        PPR_UNIT_TEST (grid_render_tuning_accepts_off_and_rejects_invalid_values) {
            PPR_TEST_ASSERT(not validateGridRenderTuning({}));
            PPR_TEST_ASSERT(not validateGridRenderTuning(
                {.m_headlight_strength = 0.0f,
                    .m_relief_depth = 0.0f,
                    .m_rim_reach = 0.0f,
                    .m_backdrop_occlusion = 0.0f,
                    .m_refraction_strength = 0.0f,
                    .m_subsurface_strength = 0.0f,
                    .m_dispersion_strength = 0.0f}));
            PPR_TEST_ASSERT(
                not validateGridRenderTuning({.m_subsurface_strength = GridRenderTuning::kMaxSubsurfaceStrength}));

            const auto nan = std::numeric_limits<float>::quiet_NaN();
            PPR_TEST_ASSERT(validateGridRenderTuning({.m_headlight_radius = 0.0f}) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(validateGridRenderTuning({.m_headlight_falloff = nan}) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(validateGridRenderTuning({.m_backdrop_occlusion = 1.0f}) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(validateGridRenderTuning({.m_subsurface_strength = nan}) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(validateGridRenderTuning({.m_subsurface_strength = -1.0f}) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(
                validateGridRenderTuning({.m_subsurface_strength = GridRenderTuning::kMaxSubsurfaceStrength + 1.0f}) ==
                std::errc::invalid_argument);
            PPR_TEST_ASSERT(validateGridRenderTuning({.m_dispersion_strength = nan}) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(validateGridRenderTuning({.m_dispersion_strength = -1.0f}) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(
                validateGridRenderTuning({.m_dispersion_strength = GridRenderTuning::kMaxDispersionStrength + 1.0f}) ==
                std::errc::invalid_argument);
        };

        // ------------------------------------------------------------------
        // scalar material validation
        // ------------------------------------------------------------------

        PPR_UNIT_TEST (grid_material_validation_rejects_invalid_values) {
            GridTerrainVisual visual{};
            visual.m_emissive_rgb[0] = 0.5f;
            visual.m_emissive_rgb[1] = 0.25f;
            visual.m_emissive_rgb[2] = 0.125f;
            visual.m_emissive_strength = 4.0f;
            PPR_TEST_ASSERT(not validateGridMaterialOptics(visual));

            visual.m_transport_model = kGridTransportOpaqueV1;
            visual.m_surface_flags = kGridSurfaceOpticalBlend;
            visual.m_opacity = 0.25f;
            PPR_TEST_ASSERT(not validateGridMaterialOptics(visual));

            visual.m_transport_model = kGridTransportAbsorbingV1;
            visual.m_sigma_per_m[0] = 0.5f;
            visual.m_sigma_per_m[1] = 1.0f;
            PPR_TEST_ASSERT(not validateGridMaterialOptics(visual));

            // A vacuum row may not emit: emission has no surface to leave from.
            visual.m_transport_model = kGridTransportVacuumV1;
            PPR_TEST_ASSERT(validateGridMaterialOptics(visual) == std::errc::invalid_argument);
            std::ranges::fill(visual.m_sigma_per_m, 0.0f);
            visual.m_emissive_strength = 0.0f;
            PPR_TEST_ASSERT(not validateGridMaterialOptics(visual));

            visual.m_transport_model = 0x201u;
            PPR_TEST_ASSERT(validateGridMaterialOptics(visual) == std::errc::invalid_argument);
            visual.m_transport_model = kGridTransportAbsorbingV1;
            visual.m_sigma_per_m[0] = (std::numeric_limits<float>::max)();
            visual.m_emissive_strength = (std::numeric_limits<float>::max)();
            PPR_TEST_ASSERT(validateGridMaterialOptics(visual) == std::errc::invalid_argument);
        };

        // ------------------------------------------------------------------
        // normal admission and coarse texture means
        // ------------------------------------------------------------------

        PPR_UNIT_TEST (grid_normal_flag_matches_the_admitted_texture) {
            using Format = image::ENativeImageFormat;
            static_assert(kGridSurfaceOctNormal == 0x20u);
            const auto bytes = makeDdsFixture(4u, 4u, 83u);
            const auto info = image::inspectEmbeddedChain(bytes, Format::bc5_linear, {});
            PPR_TEST_ASSERT(info.has_value());
            const auto cooked = image::decodeEmbeddedChain(bytes, *info, *context::background());
            PPR_TEST_ASSERT(cooked.has_value());

            constexpr std::array flat{std::byte{128}, std::byte{128}, std::byte{255}, std::byte{255}};
            const auto rgba = makeConstantRgbaMipFixture(4u, 4u, flat, 1u);
            const auto admit = [](const image::ImageAsset &normal, const u32 index, const u32 flags) {
                GridPass::GridStagedFrame stage{};
                stage.m_has_catalog = true;
                stage.m_terrain_images.push_back(normal);
                stage.m_terrain_visuals.push_back(
                    GridTerrainVisual{.m_material_id = 1u, .m_normal_texture_index = index, .m_surface_flags = flags});

                GridPass pass;
                return pass.applyStagedFrame(stage);
            };

            PPR_TEST_ASSERT(not admit(rgba, 0u, 0u));
            PPR_TEST_ASSERT(not admit(*cooked, 0u, kGridSurfaceOctNormal));
            PPR_TEST_ASSERT(admit(*cooked, 0u, 0u) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(admit(rgba, 0u, kGridSurfaceOctNormal) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(admit(rgba, 0xffffffffu, kGridSurfaceOctNormal) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(admit(rgba, 0u, 0x40u) == std::errc::invalid_argument);
        };

        PPR_UNIT_TEST (grid_filtered_albedo_mean_accepts_full_and_truncated_chains) {
            constexpr std::array pixel{std::byte{255}, std::byte{128}, std::byte{0}, std::byte{255}};
            auto full = makeConstantRgbaMipFixture(8u, 8u, pixel, 4u);
            PPR_TEST_ASSERT(full.m_mip_count == 4u and full.m_subresources.size() == 4u);

            const auto full_mean = gridFilteredAlbedoMean(full);
            PPR_TEST_ASSERT(full_mean.has_value());
            PPR_TEST_ASSERT((*full_mean)[0] == 1.0f and (*full_mean)[2] == 0.0f);
            PPR_TEST_ASSERT(std::abs((*full_mean)[1] - 128.0f / 255.0f) <= 1e-6f);

            const auto truncated = makeConstantRgbaMipFixture(8u, 8u, pixel, 2u);
            PPR_TEST_ASSERT(truncated.m_mip_count == 2u and truncated.m_subresources.size() == 2u);

            const auto truncated_mean = gridFilteredAlbedoMean(truncated);
            PPR_TEST_ASSERT(truncated_mean.has_value() and *truncated_mean == *full_mean);

            auto overlong = full;
            ++overlong.m_mip_count;
            overlong.m_subresources.push_back(overlong.m_subresources.back());
            const auto rejected_overlong = gridFilteredAlbedoMean(overlong);
            PPR_TEST_ASSERT(not rejected_overlong and rejected_overlong.error() == std::errc::invalid_argument);

            auto missing_level = full;
            missing_level.m_subresources.pop_back();
            const auto rejected_missing = gridFilteredAlbedoMean(missing_level);
            PPR_TEST_ASSERT(not rejected_missing and rejected_missing.error() == std::errc::invalid_argument);
        };

        [[nodiscard]] image::ImageAsset makeBc7TailFixture(
            const image::ENativeImageFormat format, const bool opaque_tail = false) {
            const u32 dxgi = format == image::ENativeImageFormat::bc7_srgb ? 99u : 98u;
            const auto bytes = makeDdsFixtureWithBc7Tail(dxgi, opaque_tail);
            const auto info = image::inspectEmbeddedChain(bytes, format, {});
            PPR_TEST_ASSERT(info.has_value());
            auto chain = image::decodeEmbeddedChain(bytes, *info, *context::background());
            PPR_TEST_ASSERT(chain.has_value());
            return std::move(*chain);
        }

        PPR_UNIT_TEST (grid_texture_slots_admit_their_formats_and_require_tight_layout) {
            using Format = image::ENativeImageFormat;
            constexpr std::array flat{std::byte{128}, std::byte{128}, std::byte{255}, std::byte{255}};
            const auto rgba = makeConstantRgbaMipFixture(4u, 4u, flat, 1u);
            auto rgba_srgb = rgba;
            rgba_srgb.m_format = Format::rgba8_srgb;
            rgba_srgb.m_is_srgb = true;

            const auto bc5_bytes = makeDdsFixture(4u, 4u, 83u);
            const auto bc5_info = image::inspectEmbeddedChain(bc5_bytes, Format::bc5_linear, {});
            PPR_TEST_ASSERT(bc5_info.has_value());
            const auto bc5 = image::decodeEmbeddedChain(bc5_bytes, *bc5_info, *context::background());
            PPR_TEST_ASSERT(bc5.has_value());

            const auto bc7_linear = makeBc7TailFixture(Format::bc7_linear);
            const auto bc7_srgb = makeBc7TailFixture(Format::bc7_srgb);
            enum class Slot {
                albedo,
                background,
                normal,
                surface
            };
            const auto admit = [](const Slot slot, const image::ImageAsset &texture, const u32 flags = 0u) {
                GridPass::GridStagedFrame stage{};
                stage.m_has_catalog = true;
                GridTerrainVisual visual{.m_material_id = 1u, .m_surface_flags = flags};
                stage.m_terrain_images.push_back(texture);

                switch (slot) {
                    case Slot::albedo: visual.m_texture_index = 0u; break;
                    case Slot::normal: visual.m_normal_texture_index = 0u; break;
                    case Slot::surface: visual.m_surface_texture_index = 0u; break;
                    case Slot::background:
                        stage.m_has_background = true;
                        for (u32 order = 0u; order < stage.m_background_layers.size(); ++order) {
                            stage.m_background_layers[order] = {.m_texture_index = 0u, .m_order = order};
                        }
                        break;
                }

                stage.m_terrain_visuals.push_back(visual);
                GridPass pass;
                return pass.applyStagedFrame(stage);
            };

            const image::ImageAsset *const colors[]{&rgba, &rgba_srgb, &bc7_linear, &bc7_srgb};
            for (const auto *const color: colors) {
                PPR_TEST_ASSERT(not admit(Slot::albedo, *color));
                PPR_TEST_ASSERT(not admit(Slot::background, *color));
            }
            PPR_TEST_ASSERT(admit(Slot::albedo, *bc5) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(admit(Slot::background, *bc5) == std::errc::invalid_argument);

            PPR_TEST_ASSERT(not admit(Slot::normal, rgba));
            PPR_TEST_ASSERT(not admit(Slot::normal, *bc5, kGridSurfaceOctNormal));
            PPR_TEST_ASSERT(admit(Slot::normal, rgba_srgb) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(admit(Slot::normal, bc7_linear, kGridSurfaceOctNormal) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(admit(Slot::normal, bc7_srgb) == std::errc::invalid_argument);

            PPR_TEST_ASSERT(not admit(Slot::surface, rgba));
            PPR_TEST_ASSERT(not admit(Slot::surface, bc7_linear));
            PPR_TEST_ASSERT(admit(Slot::surface, rgba_srgb) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(admit(Slot::surface, bc7_srgb) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(admit(Slot::surface, *bc5) == std::errc::invalid_argument);

            auto wrong_view = bc7_linear;
            wrong_view.m_subresources.back().m_view = wrong_view.m_subresources[1u].m_view;
            PPR_TEST_ASSERT(admit(Slot::albedo, wrong_view) == std::errc::invalid_argument);

            auto wrong_count = bc7_linear;
            --wrong_count.m_mip_count;
            PPR_TEST_ASSERT(admit(Slot::albedo, wrong_count) == std::errc::invalid_argument);

            auto wrong_pitch = bc7_linear;
            ++wrong_pitch.m_subresources.back().m_row_pitch;
            PPR_TEST_ASSERT(admit(Slot::albedo, wrong_pitch) == std::errc::invalid_argument);

            auto partial = bc7_linear;
            --partial.m_mip_count;
            partial.m_subresources.pop_back();
            partial.m_storage = partial.m_storage.subspan(0u, partial.m_storage.getBufferData().size() - 16u);
            PPR_TEST_ASSERT(admit(Slot::albedo, partial) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(admit(Slot::surface, partial) == std::errc::invalid_argument);
        };

        PPR_UNIT_TEST (grid_bc7_tail_means_distinguish_linear_arh_and_srgb_albedo) {
            using Format = image::ENativeImageFormat;
            const auto linear = gridFilteredAlbedoMean(makeBc7TailFixture(Format::bc7_linear));
            const auto different_alpha = gridFilteredAlbedoMean(makeBc7TailFixture(Format::bc7_linear, true));
            const auto srgb = gridFilteredAlbedoMean(makeBc7TailFixture(Format::bc7_srgb));
            PPR_TEST_ASSERT(linear.has_value() and different_alpha.has_value() and srgb.has_value());

            constexpr std::array expected_linear{64.0f / 255.0f, 128.0f / 255.0f, 192.0f / 255.0f};
            constexpr std::array expected_srgb{0.051269458f, 0.215860500f, 0.527115125f};
            for (std::size_t channel = 0u; channel < expected_linear.size(); ++channel) {
                PPR_TEST_ASSERT(std::abs((*linear)[channel] - expected_linear[channel]) < 1.0e-6f);
                PPR_TEST_ASSERT(std::abs((*srgb)[channel] - expected_srgb[channel]) < 1.0e-6f);
            }
            PPR_TEST_ASSERT(*linear == *different_alpha);
        };

        PPR_UNIT_TEST (grid_plan_converts_fine_bounds_to_metres) {
            const CameraSnapshot snapshot = orthoSnapshot800x600();
            const GridTileSubmission tiles[] = {
                {.m_tile_range = {2304, 0, 2432, 128}, .m_chunk_id = 0u},
                {.m_tile_range = {2432, 0, 2560, 128}, .m_chunk_id = 1u},
            };
            const auto legacy = GridPass::planTiles(snapshot, tiles);
            PPR_TEST_ASSERT(legacy and legacy->m_tiles.empty());
            const auto metric = GridPass::planTiles(snapshot, tiles, 1.0f / 3.0f);
            PPR_TEST_ASSERT(metric and metric->m_tiles.size() == 1u);
            PPR_TEST_ASSERT(metric->m_tiles[0u].m_chunk_id == 0u);
            for (const float invalid:
                {0.0f, -1.0f, (std::numeric_limits<float>::max)(), (std::numeric_limits<float>::denorm_min)(), 0.5f,
                    std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
                const auto rejected = GridPass::planTiles(snapshot, tiles, invalid);
                PPR_TEST_ASSERT(not rejected and rejected.error() == std::errc::invalid_argument);
                GridPass pass{};
                GridPass::GridStagedFrame stage{};
                stage.m_cell_size_m = invalid;
                PPR_TEST_ASSERT(pass.applyStagedFrame(stage) == std::errc::invalid_argument);
            }
        };

        // Ortho 800x600 at the identity pose sees world x in [0, 800] and y
        // in [0, 600]: tile A sits inside, tile B is far off-screen, tile C
        // touches the x = 800 edge (visible per the boundary rule), and tile
        // D starts one cell past it (culled). The plan preserves submission
        // order over the visible set.
        PPR_UNIT_TEST (grid_plan_culls_offscreen_tiles) {
            const CameraSnapshot snapshot = orthoSnapshot800x600();

            const GridTileSubmission submissions[] = {
                {.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 0u, .m_material_id = 3u},
                {.m_dirty_mask = 1u, .m_tile_range = {2000, 2000, 2128, 2128}, .m_chunk_id = 1u, .m_material_id = 4u},
                {.m_dirty_mask = 0u, .m_tile_range = {800, 0, 928, 128}, .m_chunk_id = 2u, .m_material_id = 5u},
                {.m_dirty_mask = 0u, .m_tile_range = {801, 0, 929, 128}, .m_chunk_id = 3u, .m_material_id = 6u},
            };
            const Expected<GridTilePlan> plan = GridPass::planTiles(snapshot, submissions);
            PPR_TEST_ASSERT(plan.has_value());
            PPR_TEST_ASSERT(plan->m_tiles.size() == 2u);
            PPR_TEST_ASSERT(plan->m_tiles[0].m_chunk_id == 0u);
            PPR_TEST_ASSERT(plan->m_tiles[0].m_submission_index == 0u);
            PPR_TEST_ASSERT(plan->m_tiles[0].m_material_id == 3u);
            PPR_TEST_ASSERT(plan->m_tiles[1].m_chunk_id == 2u);
            PPR_TEST_ASSERT(plan->m_tiles[1].m_submission_index == 2u);
            PPR_TEST_ASSERT(plan->m_tiles[1].m_material_id == 5u);

            // Degenerate inputs stay valid: an empty span plans no tiles.
            const Expected<GridTilePlan> empty_plan = GridPass::planTiles(
                snapshot, std::span<const GridTileSubmission>{});
            PPR_TEST_ASSERT(empty_plan.has_value());
            PPR_TEST_ASSERT(empty_plan->m_tiles.empty());

            // Malformed ranges fail closed instead of planning garbage.
            const GridTileSubmission malformed[] = {
                {.m_dirty_mask = 1u, .m_tile_range = {128, 0, 0, 128}, .m_chunk_id = 9u},
            };
            const Expected<GridTilePlan> malformed_plan = GridPass::planTiles(snapshot, malformed);
            PPR_TEST_ASSERT(not malformed_plan.has_value());
            PPR_TEST_ASSERT(malformed_plan.error() == std::make_error_code(std::errc::invalid_argument));

            // Reserved dirty-mask bits name tiles that do not exist (chunk-sized
            // tiles use bit 0 only), so they fail closed as well.
            const GridTileSubmission reserved[] = {
                {.m_dirty_mask = 2u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 7u},
            };
            const Expected<GridTilePlan> reserved_plan = GridPass::planTiles(snapshot, reserved);
            PPR_TEST_ASSERT(not reserved_plan.has_value());
            PPR_TEST_ASSERT(reserved_plan.error() == std::make_error_code(std::errc::invalid_argument));
        };

        // Dirty-chunk upload lane: exactly the touched tiles upload (asserted
        // as counts, not pixels); quiescent chunks upload nothing and keep
        // serving from the cache. Staging and upload are pure CPU, so the
        // whole lane runs device-free; only render needs a device.
        PPR_UNIT_TEST (grid_dirty_upload_serves_quiescent_from_cache) {
            GridPass pass{};
            PPR_TEST_ASSERT(pass.uploadCount() == 0u);
            PPR_TEST_ASSERT(pass.cacheHitCount() == 0u);
            PPR_TEST_ASSERT(pass.stagedTileCount() == 0u);
            PPR_TEST_ASSERT(pass.cachedTileCount() == 0u);

            const GridTileSubmission staged[] = {
                {.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 7u, .m_material_id = 2u},
                {.m_dirty_mask = 1u, .m_tile_range = {128, 0, 256, 128}, .m_chunk_id = 9u, .m_material_id = 5u},
            };
            PPR_TEST_ASSERT(not pass.submitTiles(staged));
            PPR_TEST_ASSERT(pass.stagedTileCount() == 2u);

            const GridTilePayload payload_a{.m_rect = {0.0f, 0.0f, 128.0f, 128.0f}, .m_material = 2u};
            const GridTilePayload views_a[] = {payload_a};
            const Expected<u32> uploaded_a = pass.requestUpload({.m_chunk_id = 7u, .m_tile_data_view = views_a});
            PPR_TEST_ASSERT(uploaded_a.has_value());
            PPR_TEST_ASSERT(*uploaded_a == 1u);

            const GridTilePayload payload_b{.m_rect = {128.0f, 0.0f, 256.0f, 128.0f}, .m_material = 5u};
            const GridTilePayload views_b[] = {payload_b};
            const Expected<u32> uploaded_b = pass.requestUpload({.m_chunk_id = 9u, .m_tile_data_view = views_b});
            PPR_TEST_ASSERT(uploaded_b.has_value());
            PPR_TEST_ASSERT(*uploaded_b == 1u);
            PPR_TEST_ASSERT(pass.uploadCount() == 2u);
            PPR_TEST_ASSERT(pass.cachedTileCount() == 2u);

            // The edit moves on: both chunks resubmit clean, so their uploads
            // must be no-ops while the cache keeps serving them.
            const GridTileSubmission quiescent[] = {
                {.m_dirty_mask = 0u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 7u, .m_material_id = 2u},
                {.m_dirty_mask = 0u, .m_tile_range = {128, 0, 256, 128}, .m_chunk_id = 9u, .m_material_id = 5u},
            };
            PPR_TEST_ASSERT(not pass.submitTiles(quiescent));
            const Expected<u32> reuploaded_a = pass.requestUpload({.m_chunk_id = 7u});
            PPR_TEST_ASSERT(reuploaded_a.has_value());
            PPR_TEST_ASSERT(*reuploaded_a == 0u);
            PPR_TEST_ASSERT(pass.uploadCount() == 2u);

            const Expected<GridTilePayload> cached_a = pass.resolveCached(7u);
            PPR_TEST_ASSERT(cached_a.has_value());
            PPR_TEST_ASSERT(cached_a->m_material == 2u);
            PPR_TEST_ASSERT(cached_a->m_rect[0] == 0.0f && cached_a->m_rect[2] == 128.0f);
            const Expected<GridTilePayload> cached_b = pass.resolveCached(9u);
            PPR_TEST_ASSERT(cached_b.has_value());
            PPR_TEST_ASSERT(cached_b->m_material == 5u);
            PPR_TEST_ASSERT(pass.cacheHitCount() == 2u);

            // A dirty restage without view data fails closed: the lane never
            // uploads a partial tile.
            PPR_TEST_ASSERT(not pass.submitTiles(staged));
            const Expected<u32> starved = pass.requestUpload({.m_chunk_id = 7u});
            PPR_TEST_ASSERT(not starved.has_value());
            PPR_TEST_ASSERT(starved.error() == std::make_error_code(std::errc::invalid_argument));

            // Unknown chunks fail closed: there is no cache entry to serve.
            PPR_TEST_ASSERT(pass.resolveCached(99u).error() == std::make_error_code(std::errc::invalid_argument));
            PPR_TEST_ASSERT(
                pass.requestUpload({.m_chunk_id = 99u}).error() == std::make_error_code(std::errc::invalid_argument));
        };

        // Reject malformed optional cell views and mismatched chunk geometry
        // before changing the existing cached tile. Flat-only callers retain
        // the original freedom to stage arbitrary tile rectangles/chunk IDs.
        PPR_UNIT_TEST (grid_cell_upload_rejects_invalid_requests_without_mutation) {
            GridPass pass{};
            const GridTileSubmission staged[] = {
                {.m_dirty_mask = 1u, .m_tile_range = {128, 0, 256, 128}, .m_chunk_id = 1u},
            };
            PPR_TEST_ASSERT(not pass.submitTiles(staged));
            const GridTilePayload original{.m_rect = {128.0f, 0.0f, 256.0f, 128.0f}, .m_material = 3u};
            const GridTilePayload replacement{.m_rect = {128.0f, 0.0f, 256.0f, 128.0f}, .m_material = 9u};
            const GridTilePayload original_view[] = {original};
            const GridTilePayload replacement_view[] = {replacement};
            const Expected<u32> first = pass.requestUpload({.m_chunk_id = 1u, .m_tile_data_view = original_view});
            PPR_TEST_ASSERT(first.has_value() and *first == 1u);

            std::vector<u16> cells(GridPass::kCellsPerChunk, 0xffffu);
            const auto rejects = [&pass, &replacement_view](const u32 chunk_id, std::span<const u16> input) {
                const Expected<u32> result = pass.requestUpload(
                    {.m_chunk_id = chunk_id, .m_tile_data_view = replacement_view, .m_cell_materials = input});
                PPR_TEST_ASSERT(not result.has_value());
                PPR_TEST_ASSERT(result.error() == std::make_error_code(std::errc::invalid_argument));
            };
            rejects(1u, std::span<const u16>{cells.data(), 1u});
            rejects(1u, std::span<const u16>{cells.data(), cells.size() - 1u});
            cells.push_back(7u);
            rejects(1u, cells);
            cells.pop_back();
            rejects(1024u, cells); // unknown/out-of-domain chunk

            const GridTileSubmission wrong_range[] = {
                {.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 1u},
                {.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 1024u},
            };
            PPR_TEST_ASSERT(not pass.submitTiles(wrong_range));
            rejects(1u, cells);
            rejects(1024u, cells);
            PPR_TEST_ASSERT(pass.uploadCount() == 1u);
            PPR_TEST_ASSERT(pass.cachedTileCount() == 1u);
            const Expected<GridTilePayload> retained = pass.resolveCached(1u);
            PPR_TEST_ASSERT(retained.has_value() and retained->m_material == 3u);

            // The same wrong range is still legal in the legacy flat lane.
            const Expected<u32> flat = pass.requestUpload({.m_chunk_id = 1u, .m_tile_data_view = replacement_view});
            PPR_TEST_ASSERT(flat.has_value() and *flat == 1u);
            PPR_TEST_ASSERT(pass.resolveCached(1u)->m_material == 9u);

            const GridTileSubmission clean_wrong_range[] = {
                {.m_dirty_mask = 0u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 1u},
            };
            PPR_TEST_ASSERT(not pass.submitTiles(clean_wrong_range));
            rejects(1u, cells); // valid-length cells still check geometry on a clean request
            PPR_TEST_ASSERT(pass.uploadCount() == 2u);
            PPR_TEST_ASSERT(pass.resolveCached(1u)->m_material == 9u);
        };

        // A valid 16384-cell view is accepted; the tile payload is observably
        // copied. The cell copy itself requires a GPU readback to verify.
        // A later clean request, including a
        // supplied valid cell span, does not replace the cached tile.
        PPR_UNIT_TEST (grid_cell_upload_replaces_dirty_and_clean_requests_are_no_ops) {
            GridPass pass{};
            const GridTileSubmission dirty[] = {
                {.m_dirty_mask = 1u, .m_tile_range = {128, 128, 256, 256}, .m_chunk_id = 33u},
            };
            PPR_TEST_ASSERT(not pass.submitTiles(dirty));
            std::vector<u16> cells(GridPass::kCellsPerChunk, 0xffffu);
            cells[0] = 4u;
            cells[GridPass::kCellsPerChunk - 1u] = 7u;
            GridTilePayload payload{.m_rect = {128.0f, 128.0f, 256.0f, 256.0f}, .m_material = 4u};
            const Expected<u32> uploaded = pass.requestUpload(
                {.m_chunk_id = 33u, .m_tile_data_view = std::span{&payload, 1u}, .m_cell_materials = cells});
            PPR_TEST_ASSERT(uploaded.has_value() and *uploaded == 1u);
            cells.clear(); // borrowed input must not be required after return
            payload.m_material = 99u;
            PPR_TEST_ASSERT(pass.resolveCached(33u)->m_material == 4u);

            const GridTilePayload replacement{.m_rect = {128.0f, 128.0f, 256.0f, 256.0f}, .m_material = 8u};
            const GridTilePayload replacement_view[] = {replacement};
            const Expected<u32> replaced = pass.requestUpload(
                {.m_chunk_id = 33u, .m_tile_data_view = replacement_view});
            PPR_TEST_ASSERT(replaced.has_value() and *replaced == 1u);
            PPR_TEST_ASSERT(pass.cachedTileCount() == 1u);
            PPR_TEST_ASSERT(pass.resolveCached(33u)->m_material == 8u);

            const GridTileSubmission clean[] = {
                {.m_dirty_mask = 0u, .m_tile_range = {128, 128, 256, 256}, .m_chunk_id = 33u},
            };
            PPR_TEST_ASSERT(not pass.submitTiles(clean));
            cells.resize(GridPass::kCellsPerChunk, 12u);
            const Expected<u32> no_op = pass.requestUpload({.m_chunk_id = 33u, .m_cell_materials = cells});
            PPR_TEST_ASSERT(no_op.has_value() and *no_op == 0u);
            PPR_TEST_ASSERT(pass.uploadCount() == 2u);
            PPR_TEST_ASSERT(pass.resolveCached(33u)->m_material == 8u);

            // Even though clean requests do not write, supplied spans must
            // still be validated before returning the zero-upload result.
            const Expected<u32> malformed_clean = pass.requestUpload(
                {.m_chunk_id = 33u, .m_cell_materials = std::span<const u16>{cells.data(), 1u}});
            PPR_TEST_ASSERT(not malformed_clean.has_value());
            PPR_TEST_ASSERT(malformed_clean.error() == std::make_error_code(std::errc::invalid_argument));
            PPR_TEST_ASSERT(pass.resolveCached(33u)->m_material == 8u);
        };

        PPR_UNIT_TEST (grid_clear_cache_preserves_staging_but_clear_tiles_does_not_invalidate_cache) {
            GridPass pass{};
            const GridTileSubmission staged[] = {
                {.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 0u},
            };
            const GridTilePayload payload{.m_rect = {0.0f, 0.0f, 128.0f, 128.0f}, .m_material = 5u};
            const GridTilePayload view[] = {payload};
            PPR_TEST_ASSERT(not pass.submitTiles(staged));
            std::vector<u16> cells(GridPass::kCellsPerChunk, 5u);
            const Expected<u32> initial = pass.requestUpload(
                {.m_chunk_id = 0u, .m_tile_data_view = view, .m_cell_materials = cells});
            PPR_TEST_ASSERT(initial.has_value() and *initial == 1u);

            pass.clearTiles();
            PPR_TEST_ASSERT(pass.stagedTileCount() == 0u);
            PPR_TEST_ASSERT(pass.cachedTileCount() == 1u);
            PPR_TEST_ASSERT(pass.resolveCached(0u)->m_material == 5u);
            PPR_TEST_ASSERT(
                pass.requestUpload({.m_chunk_id = 0u, .m_tile_data_view = view}).error() ==
                std::make_error_code(std::errc::invalid_argument));

            PPR_TEST_ASSERT(not pass.submitTiles(staged));
            pass.clearCache(); // regeneration: remove old cache but retain staged tiles
            PPR_TEST_ASSERT(pass.stagedTileCount() == 1u);
            PPR_TEST_ASSERT(pass.cachedTileCount() == 0u);
            PPR_TEST_ASSERT(pass.resolveCached(0u).error() == std::make_error_code(std::errc::invalid_argument));
            const Expected<u32> regenerated = pass.requestUpload({.m_chunk_id = 0u, .m_tile_data_view = view});
            PPR_TEST_ASSERT(regenerated.has_value() and *regenerated == 1u);
            PPR_TEST_ASSERT(pass.resolveCached(0u)->m_material == 5u);
        };

        // The upload cache clamps at one entry per world chunk: filling all
        // 1024 chunk slots succeeds, re-uploading a live entry still succeeds
        // (overwrite, no new slot), and the 1025th distinct chunk fails
        // closed with no_buffer_space instead of a partial upload.
        PPR_UNIT_TEST (grid_tile_cache_capacity_clamps) {
            PPR_TEST_ASSERT(GridPass::kGridTileCacheCapacity == 32u * 32u);

            GridPass pass{};
            Array<GridTileSubmission> staged{};
            staged.reserve(GridPass::kGridTileCacheCapacity);
            for (u32 chunk_y = 0u; chunk_y < 32u; ++chunk_y) {
                for (u32 chunk_x = 0u; chunk_x < 32u; ++chunk_x) {
                    const i32 min_x = static_cast<i32>(chunk_x * GridPass::kGridTileEdge);
                    const i32 min_y = static_cast<i32>(chunk_y * GridPass::kGridTileEdge);
                    staged.push_back(
                        GridTileSubmission{
                            .m_dirty_mask = 1u,
                            .m_tile_range =
                                {min_x, min_y, min_x + static_cast<i32>(GridPass::kGridTileEdge),
                                    min_y + static_cast<i32>(GridPass::kGridTileEdge)},
                            .m_chunk_id = chunk_y * 32u + chunk_x,
                        });
                }
            }
            PPR_TEST_ASSERT(not pass.submitTiles({staged.data(), staged.size()}));

            for (u32 chunk_id = 0u; chunk_id < GridPass::kGridTileCacheCapacity; ++chunk_id) {
                const GridTilePayload payload{.m_rect = {0.0f, 0.0f, 128.0f, 128.0f}};
                const GridTilePayload views[] = {payload};
                const Expected<u32> uploaded = pass.requestUpload({.m_chunk_id = chunk_id, .m_tile_data_view = views});
                PPR_TEST_ASSERT(uploaded.has_value());
                PPR_TEST_ASSERT(*uploaded == 1u);
            }
            PPR_TEST_ASSERT(pass.uploadCount() == GridPass::kGridTileCacheCapacity);
            PPR_TEST_ASSERT(pass.cachedTileCount() == GridPass::kGridTileCacheCapacity);

            // Overwriting a live entry reuses its slot: still exactly one tile.
            const GridTilePayload refill{.m_rect = {0.0f, 0.0f, 128.0f, 128.0f}};
            const GridTilePayload refill_views[] = {refill};
            const Expected<u32> overwrite = pass.requestUpload({.m_chunk_id = 0u, .m_tile_data_view = refill_views});
            PPR_TEST_ASSERT(overwrite.has_value());
            PPR_TEST_ASSERT(*overwrite == 1u);
            PPR_TEST_ASSERT(pass.cachedTileCount() == GridPass::kGridTileCacheCapacity);

            // A 1025th distinct chunk has no slot left: fail closed.
            const GridTileSubmission overflow[] = {
                {.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = GridPass::kGridTileCacheCapacity},
            };
            PPR_TEST_ASSERT(not pass.submitTiles(overflow));
            const Expected<u32> clamped = pass.requestUpload(
                {.m_chunk_id = GridPass::kGridTileCacheCapacity, .m_tile_data_view = refill_views});
            PPR_TEST_ASSERT(not clamped.has_value());
            PPR_TEST_ASSERT(clamped.error() == std::make_error_code(std::errc::no_buffer_space));
            PPR_TEST_ASSERT(pass.cachedTileCount() == GridPass::kGridTileCacheCapacity);
        };

        // A diggable terrain row may publish the separate translucent particle
        // form without changing its opaque terrain optics.
        PPR_UNIT_TEST (grid_staged_visual_accepts_a_translucent_particle_form) {
            GridPass pass{};
            GridPass::GridStagedFrame stage{};
            stage.m_has_catalog = true;
            GridTerrainVisual visual{};
            visual.m_material_id = 1u;
            visual.m_surface_flags = kGridSurfaceParticleSolid | kGridSurfaceParticleForm;
            visual.m_transport_model = kGridTransportOpaqueV1;
            visual.m_particle_opacity = 0.752941f;
            visual.m_particle_sigma_per_m[0] = 0.5f;
            visual.m_particle_sigma_per_m[1] = 0.5f;
            visual.m_particle_sigma_per_m[2] = 0.5f;
            stage.m_terrain_visuals.push_back(visual);
            PPR_TEST_ASSERT(not pass.applyStagedFrame(stage));

            stage.m_terrain_visuals.front().m_reserved_geometry = 1u;
            PPR_TEST_ASSERT(pass.applyStagedFrame(stage) == std::errc::invalid_argument);
        };

        PPR_UNIT_TEST (grid_particle_rejection_preserves_the_retained_stage) {
            GridPass pass{};
            GridPass::GridStagedFrame original{};
            original.m_has_catalog = true;
            original.m_terrain_visuals.push_back(GridTerrainVisual{.m_material_id = 1u});
            original.m_tiles.push_back(
                GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 0u});
            GridPass::GridStagedUpload upload{};
            upload.m_payload.m_material = 1u;
            upload.m_payload.m_rect[2] = 128.0f;
            upload.m_payload.m_rect[3] = 128.0f;
            original.m_uploads.push_back(upload);
            PPR_TEST_ASSERT(not pass.applyStagedFrame(original));
            const u64 uploads = pass.uploadCount();

            GridParticleInstance particle{};
            particle.m_id = 1u;
            particle.m_position_x_m = 32.01;
            particle.m_position_y_m = 32.99;
            particle.m_volume_m3 = 1.0;
            particle.m_mass_kg = 1.0;
            particle.m_temperature_k = 300.0;
            particle.m_material_id = 1u;
            const auto rejects = [&](const Array<GridParticleInstance> &records) {
                auto rejected = original;
                rejected.m_reset_caches = true;
                rejected.m_uploads[0].m_payload.m_material = 9u;
                rejected.m_particle_batches.push_back(
                    GridParticleBatch{0u, std::make_shared<const Array<GridParticleInstance>>(records)});
                PPR_TEST_ASSERT(pass.applyStagedFrame(rejected) == std::make_error_code(std::errc::invalid_argument));
                PPR_TEST_ASSERT(pass.uploadCount() == uploads);
                PPR_TEST_ASSERT(pass.cachedTileCount() == 1u and pass.stagedTileCount() == 1u);
                const auto retained = pass.resolveCached(0u);
                PPR_TEST_ASSERT(retained.has_value() and retained->m_material == 1u);
            };
            auto invalid = particle;
            invalid.m_volume_m3 = 0.0;
            rejects(Array<GridParticleInstance>{invalid});
            invalid = particle;
            invalid.m_position_x_m = 128.0;
            rejects(Array<GridParticleInstance>{invalid});
            invalid = particle;
            invalid.m_temperature_k = (std::numeric_limits<double>::quiet_NaN)();
            rejects(Array<GridParticleInstance>{invalid});
            invalid = particle;
            invalid.m_material_id = 2u;
            rejects(Array<GridParticleInstance>{invalid});

            auto accepted = original;
            accepted.m_tiles[0].m_dirty_mask = 0u;
            accepted.m_uploads.clear();
            accepted.m_particle_batches.push_back(
                GridParticleBatch{
                    0u, std::make_shared<const Array<GridParticleInstance>>(Array<GridParticleInstance>{particle})});
            PPR_TEST_ASSERT(not pass.applyStagedFrame(accepted));

            auto coincident = accepted;
            auto overlapping = particle;
            overlapping.m_id = 2u;
            coincident.m_particle_batches[0].m_particles = std::make_shared<const Array<GridParticleInstance>>(
                Array<GridParticleInstance>{particle, overlapping});
            PPR_TEST_ASSERT(not pass.applyStagedFrame(coincident));

            auto changed_thickness = accepted;
            changed_thickness.m_reference_thickness_m = 2.0f;
            PPR_TEST_ASSERT(
                pass.applyStagedFrame(changed_thickness) == std::make_error_code(std::errc::invalid_argument));
            auto changed_optics = accepted;
            changed_optics.m_terrain_visuals[0].m_surface_flags = 4u;
            PPR_TEST_ASSERT(pass.applyStagedFrame(changed_optics) == std::make_error_code(std::errc::invalid_argument));
            changed_optics.m_terrain_visuals[0].m_surface_flags = kGridSurfaceTextureRepeat;
            PPR_TEST_ASSERT(pass.applyStagedFrame(changed_optics) == std::make_error_code(std::errc::invalid_argument));
            changed_optics = accepted;
            changed_optics.m_terrain_visuals[0].m_ior = 1.5f;
            PPR_TEST_ASSERT(pass.applyStagedFrame(changed_optics) == std::make_error_code(std::errc::invalid_argument));
            PPR_TEST_ASSERT(not pass.applyStagedFrame(accepted));
            PPR_TEST_ASSERT(pass.uploadCount() == uploads);
        };

        PPR_UNIT_TEST (grid_moving_particles_allow_dense_chunks_and_closed_endpoints) {
            for (const double cell: {1.0, 1.0 / 3.0}) {
                GridPass pass{};
                GridPass::GridStagedFrame stage{};
                stage.m_cell_size_m = static_cast<float>(cell);
                stage.m_has_catalog = true;
                stage.m_terrain_visuals.push_back(GridTerrainVisual{.m_material_id = 1u});
                Array<GridParticleInstance> dense;
                dense.reserve(GridPass::kCellsPerChunk + 1u);
                for (u32 index = 0u; index <= GridPass::kCellsPerChunk; ++index) {
                    dense.push_back({index + 1u, 10.5 * cell, 10.5 * cell, cell * cell, 1.0, 300.0, 1u});
                }

                stage.m_particle_batches.push_back(
                    {0u, std::make_shared<const Array<GridParticleInstance>>(std::move(dense))});
                PPR_TEST_ASSERT(not pass.applyStagedFrame(stage));

                GridParticleInstance endpoint{
                    GridPass::kCellsPerChunk + 2u, 4096.0 * cell, 4096.0 * cell, cell * cell, 1.0, 300.0, 1u};
                stage.m_particle_batches.clear();
                stage.m_particle_batches.push_back(
                    {1023u,
                        std::make_shared<const Array<GridParticleInstance>>(Array<GridParticleInstance>{endpoint})});
                PPR_TEST_ASSERT(not pass.applyStagedFrame(stage));

                // The coordinate stays exact while only its owner bin is bounded.
                PPR_TEST_ASSERT((*stage.m_particle_batches[0u].m_particles)[0u].m_position_x_m == 4096.0 * cell);
                stage.m_particle_batches[0u].m_chunk_id = 1022u;
                PPR_TEST_ASSERT(pass.applyStagedFrame(stage) == std::errc::invalid_argument);
            }
        };

        // ------------------------------------------------------------------
        // particle conic record
        // ------------------------------------------------------------------
        // CPU mirror of the shader's six-byte conic draw record
        // (grid_particle_native.slang particleConicBits / particleConicMetric and
        // the pair-packed layout). It pins the arithmetic, the packing and the
        // decoded support bound without a device; the GPU path is probed against
        // the same contract in the material leaf.

        // IEEE binary16 encode with round-to-nearest, ties-to-even: the rounding
        // the GPU f32tof16 conversion performs.
        [[nodiscard]] u16 conicHalfBits(const float value) {
            const u32 bits = std::bit_cast<u32>(value);
            const u32 sign = (bits >> 16u) & 0x8000u;
            const u32 magnitude = bits & 0x7fffffffu;
            if (magnitude > 0x7f800000u) {
                return static_cast<u16>(sign | 0x7e00u);
            }

            if (magnitude == 0x7f800000u) {
                return static_cast<u16>(sign | 0x7c00u);
            }

            if (magnitude == 0u) {
                return static_cast<u16>(sign);
            }

            const u32 exponent = magnitude >> 23u;
            u32 mantissa = magnitude & 0x7fffffu;
            const i32 half_exponent = static_cast<i32>(exponent) - 127 + 15;
            if (half_exponent >= 0x1f) {
                return static_cast<u16>(sign | 0x7c00u);
            }

            if (half_exponent <= 0) {
                // Subnormal half: the implicit-one mantissa on the 2^-24 unit
                // grid, with the same ties-to-even rounding.
                mantissa |= 0x800000u;
                const u32 shift = static_cast<u32>(14 - half_exponent);
                if (shift >= 32u) {
                    // The 24-bit mantissa is below halfway (at least 2^31),
                    // so rounding on the 2^-24 grid gives zero, never a tie.
                    return 0u;
                }

                // half_exponent <= 0 gives shift >= 14; the guard caps it at 31.
                const u32 halfway = 1u << (shift - 1u);
                const u32 remainder = mantissa & ((1u << shift) - 1u);
                u32 result = mantissa >> shift;
                if (remainder > halfway or (remainder == halfway and (result & 1u) != 0u)) {
                    ++result;
                }

                return static_cast<u16>(sign | result);
            }

            const u32 rounded = (mantissa + 0xfffu + ((mantissa >> 13u) & 1u)) >> 13u;
            u32 next_exponent = static_cast<u32>(half_exponent);
            u32 half_mantissa = rounded;
            if (half_mantissa == 0x400u) {
                half_mantissa = 0u;
                ++next_exponent;
            }

            if (next_exponent >= 0x1f) {
                return static_cast<u16>(sign | 0x7c00u);
            }

            return static_cast<u16>(sign | (next_exponent << 10u) | half_mantissa);
        }

        // IEEE binary16 decode: exact, so a round trip isolates the encode.
        [[nodiscard]] float conicHalfValue(const u16 bits) {
            constexpr float subnormal_unit = std::bit_cast<float>(0x33800000u); // 2^-24
            const u32 sign = (bits & 0x8000u) != 0u ? 0x80000000u : 0u;
            const u32 exponent = (bits >> 10u) & 0x1fu;
            const u32 mantissa = bits & 0x3ffu;
            if (exponent == 0u) {
                const float magnitude = static_cast<float>(mantissa) * subnormal_unit;
                return std::bit_cast<float>(sign) * magnitude;
            }

            if (exponent == 0x1fu) {
                return std::bit_cast<float>(sign | 0x7f800000u | (mantissa << 13u));
            }

            return std::bit_cast<float>(sign | ((exponent + 112u) << 23u) | (mantissa << 13u));
        }

        // The retained cue mapping and the record's coefficients in FP32, exactly
        // as grid_particle_native.slang particleConicBits derives them.
        struct ConicCoefficients {
            float m_a{}, m_b{}, m_c{};
            bool m_neutral{};
        };

        [[nodiscard]] ConicCoefficients conicCoefficients(const u32 angle_bias_stretch) {
            ConicCoefficients result{.m_a = 1.0f, .m_b = 0.0f, .m_c = 1.0f, .m_neutral = true};
            const u32 angle = angle_bias_stretch & 0xffffu;
            const u32 bias = (angle_bias_stretch >> 16u) & 0xffu;
            const u32 stretch = (angle_bias_stretch >> 24u) & 0xffu;
            if (bias == 0u and stretch == 0u) {
                return result;
            }

            constexpr float pi = 3.141592653589793f;
            const float radians = static_cast<float>(angle) * pi / 65536.0f;
            const float cosine = std::cos(radians);
            const float sine = std::sin(radians);
            const float anisotropy = kGridParticleTangentContourBias * (static_cast<float>(bias) / 255.0f);
            const float stretch_scale = 1.0f +
                                        (kGridParticleStretchCap - 1.0f) * (static_cast<float>(stretch) / 255.0f);
            const float along = 1.0f / (stretch_scale * stretch_scale);
            const float across_ratio = (1.0f + 0.5f * anisotropy) / (1.0f - 0.5f * anisotropy);
            const float across = across_ratio * across_ratio;

            result.m_a = cosine * cosine * along + sine * sine * across;
            result.m_b = cosine * sine * (along - across);
            result.m_c = sine * sine * along + cosine * cosine * across;
            result.m_neutral = false;
            return result;
        }

        [[nodiscard]] std::array<u16, 3u> conicBits(const u32 angle_bias_stretch) {
            const ConicCoefficients coefficients = conicCoefficients(angle_bias_stretch);
            return {conicHalfBits(coefficients.m_a), conicHalfBits(coefficients.m_b), conicHalfBits(coefficients.m_c)};
        }

        // Decoded, eigenvalue-corrected metric exactly as the vertex computes it.
        struct ConicMetric {
            float m_a{}, m_b{}, m_c{}, m_sqrt_determinant{}, m_support{};
        };

        [[nodiscard]] ConicMetric conicMetric(const std::array<u16, 3u> &bits) {
            ConicMetric result{};
            float a = conicHalfValue(bits[0u]);
            const float b = conicHalfValue(bits[1u]);
            float c = conicHalfValue(bits[2u]);
            const float difference = a - c;
            const float lambda_min = 0.5f * (a + c - std::sqrt(difference * difference + 4.0f * b * b));
            const float correction = std::max(0.0f, kGridParticleConicLambdaFloor - lambda_min);
            a += correction;
            c += correction;
            result.m_a = a;
            result.m_b = b;
            result.m_c = c;
            result.m_sqrt_determinant = std::sqrt(a * c - b * b);
            result.m_support = 1.0f / std::sqrt(std::max(lambda_min, kGridParticleConicLambdaFloor));
            return result;
        }

        // Pair-packed slot words: 12 bytes per two rows, three uints per pair.
        [[nodiscard]] Array<u32> packConicSlot(const std::span<const u32> words) {
            Array<u32> packed((words.size() + 1u) / 2u * 3u, 0u);
            for (std::size_t row = 0u; row < words.size(); row += 2u) {
                const std::array<u16, 3u> even = conicBits(words[row]);
                const std::array<u16, 3u> odd = row + 1u < words.size() ? conicBits(words[row + 1u])
                                                                        : std::array<u16, 3u>{0x3c00u, 0u, 0x3c00u};
                const std::size_t pair = row / 2u * 3u;
                packed[pair + 0u] = static_cast<u32>(even[0u]) | (static_cast<u32>(even[1u]) << 16u);
                packed[pair + 1u] = static_cast<u32>(even[2u]) | (static_cast<u32>(odd[0u]) << 16u);
                packed[pair + 2u] = static_cast<u32>(odd[1u]) | (static_cast<u32>(odd[2u]) << 16u);
            }

            return packed;
        }

        // The decoder's two aligned loads; the row parity selects the halfword.
        [[nodiscard]] std::array<u16, 3u> unpackConicRow(const std::span<const u32> packed, const std::size_t row) {
            const std::size_t base = 3u * (row / 2u) + row % 2u;
            const u32 low = packed[base];
            const u32 high = packed[base + 1u];
            if (row % 2u == 0u) {
                return {
                    static_cast<u16>(low & 0xffffu), static_cast<u16>(low >> 16u), static_cast<u16>(high & 0xffffu)};
            }

            return {static_cast<u16>(low >> 16u), static_cast<u16>(high & 0xffffu), static_cast<u16>(high >> 16u)};
        }

        // Admitted cue extremes plus rotated cases; a word is angle16 | B << 16 |
        // S << 24, and angle 0 with B = S = 0 is the canonical neutral.
        [[nodiscard]] Array<u32> conicProbeWords() {
            constexpr std::array<u32, 8u> angles{0u, 1u, 23170u, 32768u, 45000u, 49152u, 65535u, 12345u};
            constexpr std::array<u32, 6u> biases{0u, 1u, 64u, 128u, 200u, 255u};
            constexpr std::array<u32, 5u> stretches{0u, 1u, 32u, 128u, 255u};
            Array<u32> words{};
            words.push_back(0u);
            for (const u32 angle: angles) {
                for (const u32 bias: biases) {
                    for (const u32 stretch: stretches) {
                        words.push_back(angle | (bias << 16u) | (stretch << 24u));
                    }
                }
            }

            return words;
        }

        PPR_UNIT_TEST (grid_particle_conic_quantisation_and_support_bound) {
            // The record is exact at neutral, within the design's half-rounding
            // bounds per component, and its decoded support never reaches the
            // 3 r cull boundary.
            const Array<u32> words = conicProbeWords();
            float worst_a{};
            float worst_b{};
            float worst_c{};
            float worst_support{};
            float worst_radius{};
            for (const u32 word: words) {
                const ConicCoefficients exact = conicCoefficients(word);
                const std::array<u16, 3u> bits = conicBits(word);
                if (exact.m_neutral) {
                    PPR_TEST_ASSERT(bits[0u] == 0x3c00u and bits[1u] == 0u and bits[2u] == 0x3c00u);
                }

                const ConicMetric metric = conicMetric(bits);
                worst_a = std::max(worst_a, std::abs(metric.m_a - exact.m_a));
                worst_b = std::max(worst_b, std::abs(metric.m_b - exact.m_b));
                worst_c = std::max(worst_c, std::abs(metric.m_c - exact.m_c));
                worst_support = std::max(worst_support, metric.m_support);
                PPR_TEST_ASSERT(metric.m_sqrt_determinant > 0.0f);

                // Directional radius of the decoded ellipse against the exact one,
                // both in units of R: rho(u) = 1/sqrt(u^T M u).
                for (u32 step = 0u; step < 64u; ++step) {
                    const float angle = static_cast<float>(step) * 2.0f * std::numbers::pi_v<float> / 64.0f;
                    const float x = std::cos(angle);
                    const float y = std::sin(angle);
                    const float exact_quadratic = exact.m_a * x * x + 2.0f * exact.m_b * x * y + exact.m_c * y * y;
                    const float decoded_quadratic = metric.m_a * x * x + 2.0f * metric.m_b * x * y + metric.m_c * y * y;
                    PPR_TEST_ASSERT(exact_quadratic > 0.0f and decoded_quadratic > 0.0f);
                    const float radius = std::sqrt(exact_quadratic / decoded_quadratic) - 1.0f;
                    worst_radius = std::max(worst_radius, std::abs(radius));
                }
            }

            // Conservative half-rounding bounds of the design: |da|, |dc| <= 2^-10
            // and |db| <= 2^-12. The correction only ever raises the diagonal, so
            // it cannot exceed the decode error.
            PPR_TEST_ASSERT(worst_a <= 1.0f / 1024.0f + 1.0f / 262144.0f);
            PPR_TEST_ASSERT(worst_c <= 1.0f / 1024.0f + 1.0f / 262144.0f);
            PPR_TEST_ASSERT(worst_b <= 1.0f / 4096.0f);
            // Support semiaxis in units of R: 1.5 R = 3 r exactly at the k cap, and
            // the decoded side stays inside it.
            PPR_TEST_ASSERT(worst_support <= kGridParticleStretchCap);
            PPR_TEST_ASSERT(2.0f * worst_support <= kGridParticleCullRadiusScale);
            // The design's metric envelope is under 0.28 % in radius.
            PPR_TEST_ASSERT(worst_radius <= 0.0028f);

            _.log(
                std::format(
                    "GRID_CONIC quantise a={:.3e} b={:.3e} c={:.3e} support_R={:.9f} radius_error={:.3e} words={}",
                    worst_a, worst_b, worst_c, worst_support, worst_radius, words.size()));
        };

        PPR_UNIT_TEST (grid_particle_conic_pair_packing_round_trips_every_row) {
            // Odd/even/group-tail ABI: two aligned uint loads recover exactly the
            // record that was packed, including an odd final row whose partner is
            // the neutral record.
            for (const std::size_t count: {1u, 2u, 3u, 7u, 256u, 257u}) {
                Array<u32> words{};
                words.reserve(count);
                for (std::size_t row = 0u; row < count; ++row) {
                    words.push_back(
                        ((static_cast<u32>(row) * 7919u) & 0x00ff'ffffu) |
                        (((static_cast<u32>(row) * 37u) % 256u) << 16u) |
                        (((static_cast<u32>(row) * 53u) % 256u) << 24u));
                }

                const Array<u32> packed = packConicSlot(words);
                PPR_TEST_ASSERT(packed.size() == (count + 1u) / 2u * 3u);
                PPR_TEST_ASSERT(packed.size() * sizeof(u32) == gridParticleConicBytes(static_cast<u32>(count)));
                for (std::size_t row = 0u; row < count; ++row) {
                    PPR_TEST_ASSERT(unpackConicRow(packed, row) == conicBits(words[row]));
                }
            }
        };

        PPR_UNIT_TEST (grid_particle_conic_slot_sizing_matches_the_peer_review) {
            // 12 * ceil(capacity / 2) bytes per prepared slot; three slots are the
            // peer review's 18 MiB at the admitted 1,048,576-row capacity.
            PPR_TEST_ASSERT(gridParticleConicBytes(1u) == 12u);
            PPR_TEST_ASSERT(gridParticleConicBytes(2u) == 12u);
            PPR_TEST_ASSERT(gridParticleConicBytes(3u) == 24u);
            PPR_TEST_ASSERT(gridParticleConicBytes(4096u) == 24u * 1024u);
            PPR_TEST_ASSERT(gridParticleConicBytes(65'536u) == 384u * 1024u);
            PPR_TEST_ASSERT(gridParticleConicBytes(1'048'576u) == 6u * 1024u * 1024u);
            PPR_TEST_ASSERT(3u * gridParticleConicBytes(1'048'576u) == 18u * 1024u * 1024u);
            // The logical record stays six bytes: approximately 6 N.
            PPR_TEST_ASSERT(gridParticleConicBytes(1'048'576u) == 6u * 1'048'576u);
        };

        // ------------------------------------------------------------------
        // particle surface depth and optical path length
        // ------------------------------------------------------------------

        struct ParticleFieldFixture {
            safe_ptr<IShaderService> m_shaders{IShaderService::get()};
            safe_ptr<IRhiService> m_rhi{IRhiService::get()};
            rhi::ComPtr<rhi::ICommandQueue> m_queue{};

            void initialize() {
                PPR_TEST_ASSERT(not m_shaders->initialize());
                const auto validation = config::getenvLookup("PPR_TEST_GPU_VALIDATION");
                if (validation and *validation == "1") {
                    m_rhi->setCoreValidation(true);
                    m_rhi->setGpuAssistedValidation(true);
                }
#ifdef _WIN32
                constexpr auto backend = rhi::DeviceType::D3D12;
#else
                constexpr auto backend = rhi::DeviceType::Vulkan;
#endif
                PPR_TEST_ASSERT(not m_rhi->initialize(backend, *m_shaders));
                PPR_TEST_ASSERT(not make_error_code(device().getQueue(rhi::QueueType::Graphics, m_queue.writeRef())));
            }

            void shutdown() {
                m_queue.setNull();
                const auto rhi_shutdown = m_rhi->shutdown();
                const auto shader_shutdown = m_shaders->shutdown();

                if (std::uncaught_exceptions() == 0) {
                    PPR_TEST_ASSERT(not rhi_shutdown);
                    PPR_TEST_ASSERT(not shader_shutdown);
                }
            }

            [[nodiscard]] rhi::IDevice &device() const {
                return m_rhi->getDevice();
            }

            [[nodiscard]] rhi::ComPtr<rhi::ICommandEncoder> encoder() const {
                rhi::ComPtr<rhi::ICommandEncoder> command_encoder{};
                PPR_TEST_ASSERT(not make_error_code(m_queue->createCommandEncoder(command_encoder.writeRef())));
                return command_encoder;
            }

            void submitAndWait(rhi::ICommandEncoder &command_encoder) const {
                rhi::ComPtr<rhi::ICommandBuffer> commands{};
                PPR_TEST_ASSERT(not make_error_code(command_encoder.finish(commands.writeRef())));
                PPR_TEST_ASSERT(not make_error_code(m_queue->submit(commands)));
                PPR_TEST_ASSERT(not make_error_code(m_queue->waitOnHost()));
            }

            template<typename T>
            [[nodiscard]] Array<T> readRow(rhi::ITexture *const texture, const u32 y, const u32 layer = 0u) const {
                PPR_TEST_ASSERT(texture != nullptr);
                shader::ComPtr<ISlangBlob> blob{};
                rhi::SubresourceLayout layout{};
                PPR_TEST_ASSERT(
                    not make_error_code(device().readTexture(texture, layer, 0u, blob.writeRef(), &layout)));

                Array<T> row(static_cast<std::size_t>(texture->getDesc().size.width));
                PPR_TEST_ASSERT(y < texture->getDesc().size.height and row.size() * sizeof(T) <= layout.rowPitch);
                const auto *const pixels = static_cast<const std::byte *>(blob->getBufferPointer());
                std::memcpy(row.data(), pixels + y * layout.rowPitch, row.size() * sizeof(T));
                return row;
            }
        };

        PPR_UNIT_TEST (particle_field_publishes_nearest_sphere_depth_and_additive_same_label_chords) {
            constexpr u32 extent = 65u;
            constexpr u32 centre = extent / 2u;
            constexpr double large_radius = 0.375;
            constexpr double small_radius = 0.25;
            constexpr double centre_distance = 4.0;
            constexpr double thickness = 1.0;
            constexpr double reference_thickness = 2.0;

            ParticleFieldFixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            GridPass grid{};
            PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not grid.shutdown());
            };
            grid.preserveParticleSelectionDepthForTest();
            grid.preserveUnfilteredParticleFieldForTest();

            CameraModel model{};
            model.m_origin = float3{8.0f, 8.0f, -3.5f};
            model.m_fov = std::numbers::pi_v<float> / 2.0f;
            model.m_z_near = 0.125f;
            model.m_z_far = 16.0f;
            Camera camera{ECameraProjection::perspective};
            camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, extent, extent}});
            const auto snapshot = camera.getSnapshot();
            const auto viewport = rhi::Viewport::fromSize(static_cast<float>(extent), static_cast<float>(extent));
            const auto scissor = rhi::ScissorRect::fromSize(extent, extent);

            GridTerrainVisual liquid{};
            liquid.m_material_id = 1u;
            liquid.m_color_rgba = 0xffffffffu;
            liquid.m_surface_flags = kGridSurfaceParticleLiquid;
            GridTerrainVisual foreign = liquid;
            foreign.m_material_id = 2u;
            GridTerrainVisual solid = liquid;
            solid.m_material_id = 3u;
            solid.m_surface_flags = kGridSurfaceParticleSolid;

            const auto sphere = [&](const u64 id, const double radius, const u32 material) {
                GridParticleInstance row{};
                row.m_id = id;
                row.m_position_x_m = 8.0;
                row.m_position_y_m = 8.0;
                // The seed radius comes from the full physical thickness,
                // although the rendered sphere and chord use the visual slab.
                row.m_volume_m3 = std::numbers::pi * radius * radius * reference_thickness;
                row.m_mass_kg = 1.0;
                row.m_temperature_k = 300.0;
                row.m_material_id = material;
                return row;
            };
            const auto encode = [&](const Array<GridParticleInstance> &rows, const FenceCompletionValue fence) {
                GridStagedFrame stage{};
                stage.m_cell_size_m = 1.0f;
                stage.m_reference_thickness_m = static_cast<float>(reference_thickness);
                stage.m_boundary_material_id = liquid.m_material_id;
                stage.m_terrain_visuals = {liquid, foreign, solid};
                stage.m_particle_batches.push_back({0u, std::make_shared<const Array<GridParticleInstance>>(rows)});
                PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));
                PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot));

                const auto encoder = fixture.encoder();
                const PreRenderContext context{fixture.device(), *encoder, fence - 1u};
                PPR_TEST_ASSERT(not grid.prepareGpuParticles(context));
                PPR_TEST_ASSERT(not grid.prepareParticleSurface(context, snapshot, viewport, scissor));
                PPR_TEST_ASSERT(grid.particleSurfacePreparationForTest().m_budget_samples == 0u);
                fixture.submitAndWait(*encoder);
                grid.notifyFrameSubmitted(fence);

                const auto targets = grid.particleSurfaceTargetsForTest();
                PPR_TEST_ASSERT(targets.m_label != nullptr and targets.m_depth != nullptr);
                PPR_TEST_ASSERT(targets.m_label->getDesc().format == rhi::Format::R32Uint);
                PPR_TEST_ASSERT(targets.m_depth->getDesc().format == rhi::Format::D32Float);
                PPR_TEST_ASSERT(targets.m_label->getDesc().size.width == extent);
                PPR_TEST_ASSERT(targets.m_label->getDesc().size.height == extent);
                return targets;
            };

            using HalfRgba = std::array<u16, 4>;
            const auto single = encode({sphere(3u, large_radius, 1u)}, 1u);
            const auto labels = fixture.readRow<u32>(single.m_label, centre);
            const auto depths = fixture.readRow<float>(single.m_depth, centre);
            const auto fronts = fixture.readRow<float>(single.m_front_depth, centre);
            const auto chords = fixture.readRow<HalfRgba>(single.m_normal, centre);
            const auto filtered_chords = fixture.readRow<HalfRgba>(single.m_filtered_normal, centre);

            const double near_clip = static_cast<double>(model.m_z_near);
            const double far_clip = static_cast<double>(model.m_z_far);
            const double eye_z = static_cast<double>(model.m_origin.z);
            for (const u32 offset: {0u, 1u, 3u, 4u}) {
                // For this axis-aligned camera with a 90° FOV, the ray's
                // transverse/forward ratio is exactly the horizontal NDC.
                const double ndc = 2.0 * offset / extent;
                const double u_z = 1.0 / std::sqrt(1.0 + ndc * ndc);
                const double distance_sq = centre_distance * centre_distance * ndc * ndc / (1.0 + ndc * ndc);
                const double discriminant = large_radius * large_radius - distance_sq;
                PPR_TEST_ASSERT((discriminant < 0.0) == (offset == 4u));

                const double half_chord = std::sqrt(std::max(0.0, discriminant));
                const double view_z = discriminant >= 0.0 ? (centre_distance * u_z - half_chord) * u_z
                                                          : centre_distance;
                const double device_z = far_clip / (far_clip - near_clip) * (1.0 - near_clip / view_z);

                const u32 x = centre + offset;
                const double stored_z = static_cast<double>(fronts[x]);
                const double stored_chord = static_cast<double>(details::decodeHalf(chords[x][0]));
                PPR_TEST_ASSERT((labels[x] & 0xffffu) == 1u);
                PPR_TEST_ASSERT(std::abs(stored_z - (view_z + eye_z)) < 0.00025);
                PPR_TEST_ASSERT(std::abs(static_cast<double>(depths[x]) - device_z) < 0.000002);
                PPR_TEST_ASSERT(std::abs(stored_chord - 2.0 * half_chord / thickness) < 0.001);
            }

            PPR_TEST_ASSERT(labels[centre + 8u] == 0u);
            PPR_TEST_ASSERT(depths[centre + 8u] == 1.0f);

            // Farther spheres are first in stable order; only the same-label
            // farther sphere may add path length after the nearer sphere wins.
            const auto overlap = encode(
                {sphere(1u, small_radius, 2u), sphere(2u, small_radius, 1u), sphere(3u, large_radius, 1u)}, 2u);
            // The high bits name a row in this publication and change when rows are added.
            constexpr u32 material_mask = 0xfffu;
            PPR_TEST_ASSERT(
                (fixture.readRow<u32>(overlap.m_label, centre)[centre] & material_mask) == liquid.m_material_id);
            PPR_TEST_ASSERT(fixture.readRow<float>(overlap.m_depth, centre)[centre] == depths[centre]);
            const auto overlap_chords = fixture.readRow<HalfRgba>(overlap.m_normal, centre);
            PPR_TEST_ASSERT(details::decodeHalf(overlap_chords[centre][0]) == 1.25f);

            const auto doubled = encode({sphere(2u, large_radius, 1u), sphere(3u, large_radius, 1u)}, 3u);
            const auto double_chords = fixture.readRow<HalfRgba>(doubled.m_normal, centre);
            PPR_TEST_ASSERT(
                details::decodeHalf(double_chords[centre][0]) == 2.0f * details::decodeHalf(chords[centre][0]));
            PPR_TEST_ASSERT(
                (fixture.readRow<u32>(doubled.m_label, centre)[centre] & material_mask) == liquid.m_material_id);
            const auto filtered_double_chords = fixture.readRow<HalfRgba>(doubled.m_filtered_normal, centre);
            PPR_TEST_ASSERT(
                std::abs(
                    details::decodeHalf(filtered_double_chords[centre][0]) -
                    2.0f * details::decodeHalf(filtered_chords[centre][0])) < 0.001f);

            const auto rounded = encode({sphere(4u, large_radius, 3u)}, 4u);
            const auto solid_labels = fixture.readRow<u32>(rounded.m_label, centre);
            const auto solid_depths = fixture.readRow<float>(rounded.m_depth, centre);
            const auto solid_fronts = fixture.readRow<float>(rounded.m_front_depth, centre);

            // Independent ray/shape reference: at y = 0 the rounded box's section
            // is a rounded rectangle. Its XY calibration is unchanged and its Z
            // half-extent is the radius confined to the slab. The off-axis ray
            // meets the rounded shoulder behind the flat front face.
            constexpr double half_x = 2.0 * large_radius / 1.3106;
            constexpr double inner_q = 0.75;
            constexpr double corner_q = 0.25;
            for (const u32 offset: {0u, 4u}) {
                const double ndc = 2.0 * offset / extent;
                double lower = eye_z + near_clip;
                double upper = thickness * 0.5;
                for (u32 iteration = 0u; iteration < 48u; ++iteration) {
                    const double z = (lower + upper) * 0.5;
                    const double x = ndc * (z - eye_z);
                    const double qx = std::max(x / half_x - inner_q, 0.0);
                    const double qz = std::max((thickness * 0.5 - z) / large_radius - inner_q, 0.0);
                    if (std::hypot(qx, qz) > corner_q) {
                        lower = z;
                    } else {
                        upper = z;
                    }
                }

                const double device_z = far_clip / (far_clip - near_clip) * (1.0 - near_clip / (upper - eye_z));
                const u32 word = solid_labels[centre + offset];
                PPR_TEST_ASSERT((word & 0xffffu) == 3u);
                PPR_TEST_ASSERT(std::abs(double(solid_fronts[centre + offset]) - upper) < 0.000025);
                PPR_TEST_ASSERT(std::abs(double(solid_depths[centre + offset]) - device_z) < 0.000002);
            }
        };

        PPR_UNIT_TEST (particle_marker_integral_is_continuous_as_body_coverage_appears) {
            ParticleFieldFixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            shader::SharedModule module{};
            const auto shader_path = std::filesystem::current_path() /
                                     "shaders" /
                                     "tests" /
                                     "grid_particle_footprint_probe.slang";
            PPR_TEST_ASSERT(not fixture.m_shaders->loadModuleFromFile(
                shader_path, "grid_particle_footprint_probe", module.writeRef()));
            shader::ComPtr<slang::IEntryPoint> entry{};
            PPR_TEST_ASSERT(
                not make_error_code(module->findEntryPointByName("sweepParticleThreshold", entry.writeRef())));
            slang::IComponentType *entries[]{entry.get()};
            rhi::ShaderProgramDesc desc{};
            desc.linkingStyle = rhi::LinkingStyle::SingleProgram;
            desc.slangGlobalScope = module.get();
            desc.slangEntryPoints = entries;
            desc.slangEntryPointCount = 1u;
            rhi::ComPtr<rhi::IShaderProgram> program{};
            PPR_TEST_ASSERT(not make_error_code(fixture.device().createShaderProgram(desc, program.writeRef())));

            rhi::ComputePipelineDesc compute{};
            compute.program = program;
            rhi::ComPtr<rhi::IComputePipeline> pipeline{};
            PPR_TEST_ASSERT(not make_error_code(fixture.device().createComputePipeline(compute, pipeline.writeRef())));

            std::array<std::array<float, 2u>, 9u> coverage{};
            rhi::BufferDesc output_desc{};
            output_desc.size = sizeof(coverage);
            output_desc.elementSize = sizeof(coverage.front());
            output_desc.usage = static_cast<rhi::BufferUsage>(
                static_cast<u32>(rhi::BufferUsage::UnorderedAccess) | static_cast<u32>(rhi::BufferUsage::CopySource));
            output_desc.defaultState = rhi::ResourceState::UnorderedAccess;
            rhi::ComPtr<rhi::IBuffer> output{};
            PPR_TEST_ASSERT(
                not make_error_code(fixture.device().createBuffer(output_desc, nullptr, output.writeRef())));

            const auto encoder = fixture.encoder();
            auto *const pass = encoder->beginComputePass();
            PPR_TEST_ASSERT(pass != nullptr);
            rhi::ShaderCursor cursor{pass->bindPipeline(pipeline)};
            PPR_TEST_ASSERT(not make_error_code(
                cursor["g_coverage"].setBinding(rhi::Binding(output.get(), {.offset = 0u, .size = sizeof(coverage)}))));
            pass->dispatchCompute(static_cast<u32>(coverage.size()), 1u, 1u);
            pass->end();
            fixture.submitAndWait(*encoder);
            PPR_TEST_ASSERT(
                not make_error_code(fixture.device().readBuffer(output, 0u, sizeof(coverage), coverage.data())));

            // The first half is entirely air and the largest body covers less
            // than a millionth of the footprint. Its birth must not change the
            // integrated marker by unrelated quadrature error.
            PPR_TEST_ASSERT(coverage.front()[0u] == 0.0f);
            PPR_TEST_ASSERT(coverage.front()[1u] > 0.1f and coverage.front()[1u] < 0.12f);
            PPR_TEST_ASSERT(coverage.back()[0u] > 0.0f and coverage.back()[0u] < 0.000001f);
            for (std::size_t sample = 1u; sample < coverage.size(); ++sample) {
                PPR_TEST_ASSERT(std::abs(coverage[sample][1u] - coverage[sample - 1u][1u]) < 0.00001f);
            }
        };

        PPR_UNIT_TEST (particle_field_filters_a_depth_ramp_without_air_or_foreign_depth) {
            constexpr u32 extent = 7u;
            constexpr u32 row = 3u;
            constexpr std::array<u32, extent> materials{0u, 1u, 1u, 1u, 1u, 2u, 2u};
            constexpr std::array<float, extent> depths{0.0f, 0.25f, 0.375f, 0.5f, 0.25f, 0.875f, 0.875f};
            using HalfRgba = std::array<u16, 4>;

            ParticleFieldFixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            shader::SharedModule module{};
            PPR_TEST_ASSERT(not fixture.m_shaders->loadModuleFromFile(
                std::filesystem::current_path() / "shaders" / "grid_tiles.slang", "grid_tiles", module.writeRef()));
            const auto create_pipeline = [&](const char *const name) {
                shader::ComPtr<slang::IEntryPoint> entry{};
                PPR_TEST_ASSERT(not make_error_code(module->findEntryPointByName(name, entry.writeRef())));
                slang::IComponentType *entries[]{entry.get()};
                rhi::ShaderProgramDesc desc{};
                desc.linkingStyle = rhi::LinkingStyle::SingleProgram;
                desc.slangGlobalScope = module.get();
                desc.slangEntryPoints = entries;
                desc.slangEntryPointCount = 1u;
                rhi::ComPtr<rhi::IShaderProgram> program{};
                PPR_TEST_ASSERT(not make_error_code(fixture.device().createShaderProgram(desc, program.writeRef())));

                rhi::ComputePipelineDesc compute{};
                compute.program = program;
                rhi::ComPtr<rhi::IComputePipeline> pipeline{};
                PPR_TEST_ASSERT(
                    not make_error_code(fixture.device().createComputePipeline(compute, pipeline.writeRef())));
                return pipeline;
            };

            std::array<u32, extent * extent> label_pixels{};
            std::array<float, extent * extent> front_pixels{};
            std::array<HalfRgba, extent * extent> geometry_pixels{}, zeros{};
            for (u32 y = 0u; y < extent; ++y) {
                for (u32 x = 0u; x < extent; ++x) {
                    label_pixels[y * extent + x] = materials[x];
                    front_pixels[y * extent + x] = depths[x];
                    geometry_pixels[y * extent + x][0] = materials[x] == 1u ? 0x3400u : 0x0000u;
                }

                // Emulate an additive FP16 overlap overflow on the last tap.
                geometry_pixels[y * extent + 6u][0] = 0x7c00u;
            }

            struct Image {
                rhi::ComPtr<rhi::ITexture> m_texture{};
                rhi::ComPtr<rhi::ITextureView> m_view{};
            };
            const auto image = [&](const rhi::Format format, const rhi::SubresourceData *const initial) {
                rhi::TextureDesc desc{};
                desc.size = {extent, extent, 1u};
                desc.format = format;
                desc.usage = static_cast<rhi::TextureUsage>(
                    static_cast<u32>(rhi::TextureUsage::ShaderResource) |
                    static_cast<u32>(rhi::TextureUsage::UnorderedAccess) |
                    static_cast<u32>(rhi::TextureUsage::CopySource) |
                    static_cast<u32>(rhi::TextureUsage::CopyDestination));
                desc.defaultState = rhi::ResourceState::ShaderResource;
                Image result{};
                PPR_TEST_ASSERT(
                    not make_error_code(fixture.device().createTexture(desc, initial, result.m_texture.writeRef())));
                PPR_TEST_ASSERT(not make_error_code(result.m_texture->getDefaultView(result.m_view.writeRef())));
                return result;
            };
            const rhi::SubresourceData label_data{label_pixels.data(), extent * sizeof(u32), sizeof(label_pixels)};
            const rhi::SubresourceData front_data{front_pixels.data(), extent * sizeof(float), sizeof(front_pixels)};
            const rhi::SubresourceData geometry_data{
                geometry_pixels.data(), extent * sizeof(HalfRgba), sizeof(geometry_pixels)};
            const rhi::SubresourceData zero_data{zeros.data(), extent * sizeof(HalfRgba), sizeof(zeros)};
            const auto bundle = [&](const bool initialized) {
                return std::array{
                    image(rhi::Format::R32Uint, initialized ? &label_data : nullptr),
                    image(rhi::Format::R32Float, initialized ? &front_data : nullptr),
                    image(rhi::Format::RGBA16Float, initialized ? &zero_data : nullptr),
                    image(rhi::Format::RGBA16Float, initialized ? &geometry_data : nullptr),
                    image(rhi::Format::RGBA16Float, initialized ? &zero_data : nullptr)};
            };
            const auto raw = bundle(true);
            const auto horizontal = bundle(false);
            const auto vertical = bundle(false);
            const auto aliased = bundle(true);
            const auto aliased_scratch = bundle(false);

            std::array<GridTerrainVisual, 3u> visuals{};
            for (u32 id = 1u; id < visuals.size(); ++id) {
                visuals[id].m_material_id = id;
                visuals[id].m_surface_flags = kGridSurfaceParticleLiquid;
            }

            rhi::BufferDesc palette_desc{};
            palette_desc.size = sizeof(visuals);
            palette_desc.elementSize = sizeof(GridTerrainVisual);
            palette_desc.usage = rhi::BufferUsage::ShaderResource;
            palette_desc.defaultState = rhi::ResourceState::ShaderResource;
            rhi::ComPtr<rhi::IBuffer> palette{};
            PPR_TEST_ASSERT(
                not make_error_code(fixture.device().createBuffer(palette_desc, visuals.data(), palette.writeRef())));

            const auto h_pipeline = create_pipeline("smoothParticleSurfaceHorizontal");
            const auto v_pipeline = create_pipeline("smoothParticleSurfaceVertical");
            const auto normal_pipeline = create_pipeline("probeParticleSurfaceDepth");
            const auto encoder = fixture.encoder();
            const auto encode_axis = [&](rhi::IComputePipeline *const pipeline, const auto &source,
                                         const auto &target) {
                for (u32 index = 0u; index < source.size(); ++index) {
                    encoder->setTextureState(source[index].m_texture.get(), rhi::ResourceState::ShaderResource);
                    encoder->setTextureState(target[index].m_texture.get(), rhi::ResourceState::UnorderedAccess);
                }

                auto *const pass = encoder->beginComputePass();
                PPR_TEST_ASSERT(pass != nullptr);
                rhi::ShaderCursor cursor{pass->bindPipeline(pipeline)};

                struct FilterFrame {
                    float m_samples_per_cell{1.0f / 0.15f};
                    float m_sigma_cell{0.15f};
                    u32 m_halo{1u};
                    u32 m_pad{};
                    u32 m_width{extent};
                    u32 m_height{extent};
                    u32 m_pad2{};
                    u32 m_pad3{};
                };
                const FilterFrame frame{};
                static_assert(sizeof(frame) == 32u);
                rhi::ShaderCursor constants{};
                PPR_TEST_ASSERT(not make_error_code(cursor["g_particle_filter"].getDereferenced(constants)));
                PPR_TEST_ASSERT(not make_error_code(constants.setData(&frame, sizeof(frame))));
                PPR_TEST_ASSERT(not make_error_code(
                    cursor["g_terrain_visuals"].setBinding(
                        rhi::Binding(palette.get(), rhi::BufferRange{.offset = 0u, .size = sizeof(visuals)}))));

                constexpr std::array inputs{
                    "g_particle_filter_source_label", "g_particle_filter_source_front_depth",
                    "g_particle_filter_source_base", "g_particle_filter_source_normal",
                    "g_particle_filter_source_thermal"};
                constexpr std::array outputs{
                    "g_particle_filter_target_label", "g_particle_filter_target_front_depth",
                    "g_particle_filter_target_base", "g_particle_filter_target_normal",
                    "g_particle_filter_target_thermal"};
                for (u32 index = 0u; index < inputs.size(); ++index) {
                    PPR_TEST_ASSERT(
                        not make_error_code(cursor[inputs[index]].setBinding(rhi::Binding(source[index].m_view))));
                    PPR_TEST_ASSERT(
                        not make_error_code(cursor[outputs[index]].setBinding(rhi::Binding(target[index].m_view))));
                }

                pass->dispatchCompute(1u, 1u, 1u);
                pass->end();
                encoder->globalBarrier();
            };
            encode_axis(h_pipeline, raw, horizontal);
            encode_axis(v_pipeline, horizontal, vertical);
            encode_axis(h_pipeline, aliased, aliased_scratch);
            encode_axis(v_pipeline, aliased_scratch, aliased);

            CameraModel model{};
            model.m_camera_mode = ECameraProjection::orthographic;
            model.m_origin = float3{0.0f, 0.0f, -2.0f};
            model.m_z_far = 16.0f;
            Camera camera{ECameraProjection::orthographic};
            camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, extent, extent}});
            const auto snapshot = camera.getSnapshot();
            GridPass::GridFrame frame{};
            frame.m_inverse_view_projection = snapshot.m_invert_jittered_view_projection;
            frame.m_camera_ortho = 1u;
            frame.m_camera_world_z = model.m_origin.z;
            frame.m_camera_forward_z = 1.0f;

            std::array<std::array<float, 4u>, extent *(extent - 1u)> samples{};
            rhi::BufferDesc result_desc{};
            result_desc.size = sizeof(samples);
            result_desc.elementSize = sizeof(samples[0]);
            result_desc.usage = static_cast<rhi::BufferUsage>(
                static_cast<u32>(rhi::BufferUsage::UnorderedAccess) | static_cast<u32>(rhi::BufferUsage::CopySource));
            result_desc.defaultState = rhi::ResourceState::UnorderedAccess;
            rhi::ComPtr<rhi::IBuffer> results{};
            PPR_TEST_ASSERT(
                not make_error_code(fixture.device().createBuffer(result_desc, nullptr, results.writeRef())));

            encoder->setTextureState(vertical[0].m_texture.get(), rhi::ResourceState::ShaderResource);
            encoder->setTextureState(vertical[1].m_texture.get(), rhi::ResourceState::ShaderResource);
            auto *const pass = encoder->beginComputePass();
            PPR_TEST_ASSERT(pass != nullptr);
            rhi::ShaderCursor probe{pass->bindPipeline(normal_pipeline)};
            rhi::ShaderCursor frame_cursor{};
            PPR_TEST_ASSERT(not make_error_code(probe["g_grid_frame"].getDereferenced(frame_cursor)));
            PPR_TEST_ASSERT(not make_error_code(frame_cursor.setData(&frame, sizeof(frame))));
            PPR_TEST_ASSERT(not make_error_code(
                probe["g_particle_filter_source_label"].setBinding(rhi::Binding(vertical[0].m_view))));
            PPR_TEST_ASSERT(not make_error_code(
                probe["g_particle_filter_source_front_depth"].setBinding(rhi::Binding(vertical[1].m_view))));
            PPR_TEST_ASSERT(not make_error_code(
                probe["g_particle_depth_probe_out"].setBinding(
                    rhi::Binding(results.get(), rhi::BufferRange{.offset = 0u, .size = sizeof(samples)}))));
            pass->dispatchCompute(extent - 1u, extent - 1u, 1u);
            pass->end();
            fixture.submitAndWait(*encoder);
            PPR_TEST_ASSERT(
                not make_error_code(fixture.device().readBuffer(results, 0u, sizeof(samples), samples.data())));

            // V is the identity on this interior row of the repeated ramp.
            // At x=0 air must not pull depth toward zero. At x=4 the foreign
            // .875 tap does not enter the depth sum or its denominator.
            const double side = std::exp(-0.5);
            const std::array expected{
                0.25, (0.25 + 0.375 * side) / (1.0 + side), 0.375, (0.5 + (0.375 + 0.25) * side) / (1.0 + 2.0 * side),
                (0.25 + 0.5 * side) / (1.0 + side), 0.875, 0.875};
            const double edge_chord = 0.25 * side / (1.0 + 2.0 * side);
            const double saturated_chord = 64.0 * side / (1.0 + side);

            using ::pP::details::encodeHalf;
            for (const auto *const filtered: {&horizontal, &vertical, &aliased}) {
                const auto words = fixture.readRow<u32>((*filtered)[0].m_texture.get(), row);
                const auto fronts = fixture.readRow<float>((*filtered)[1].m_texture.get(), row);
                for (u32 x = 0u; x < extent; ++x) {
                    PPR_TEST_ASSERT(words[x] == (x < 5u ? 1u : 2u));
                    PPR_TEST_ASSERT(std::abs(double(fronts[x]) - expected[x]) < 0.000001);
                }

                const auto chord_row = fixture.readRow<HalfRgba>((*filtered)[3].m_texture.get(), row);
                PPR_TEST_ASSERT(chord_row[0][0] == encodeHalf(edge_chord));
                PPR_TEST_ASSERT(chord_row[4][0] == encodeHalf(0.25));
                PPR_TEST_ASSERT(chord_row[5][0] == encodeHalf(saturated_chord));
            }

            for (const u32 x: {1u, 3u, 4u, 5u}) {
                const float left = static_cast<float>(expected[x]);
                const float right = x == 4u ? left : static_cast<float>(expected[x + 1u]);
                const float slope = right - left; // one metre per pixel
                const float inv_length = 1.0f / std::sqrt(1.0f + slope * slope);
                const auto sample = samples[row * (extent - 1u) + x];
                PPR_TEST_ASSERT(std::abs(sample[0] - 0.5f * (left + right)) < 0.00001f);
                PPR_TEST_ASSERT(std::abs(sample[1] - slope * inv_length) < 0.00001f);
                PPR_TEST_ASSERT(std::abs(sample[2]) < 0.00001f);
                PPR_TEST_ASSERT(std::abs(sample[3] + inv_length) < 0.00001f);
            }
        };

        // ------------------------------------------------------------------
        // optical particle scene samples
        // ------------------------------------------------------------------

        // A test-only depth writer for the wall/hole and actor cases. Reading
        // individual samples avoids a resolve masking an incorrect depth tie.
        constexpr auto kOpticsProbeSource = R"slang(
            struct Probe {
                float4 depths;
                float4 color;
            };
            ConstantBuffer<Probe> g_probe;
            Texture2DMS<float4, 4> g_color;
            Texture2DMS<float, 4> g_depth;
            Texture2D<float4> g_single_color;
            RWStructuredBuffer<float4> g_samples;

            RWTexture2D<uint> g_body_label;
            RWTexture2D<float> g_body_front;
            RWTexture2D<float4> g_body_base;
            RWTexture2D<float4> g_body_normal;
            RWTexture2D<float4> g_body_thermal;

            [shader("compute")][numthreads(1, 1, 1)]
            void probeMixedRim(uint3 thread : SV_DispatchThreadID) {
                uint2 texel = thread.xy + uint2(31, 31);
                bool far_body = texel.x < 32u && g_probe.color.x > 0.0;
                float density = texel.x < 32u && !far_body ? 0.05357143 : g_probe.depths.y;
                texel += uint2(g_probe.depths.zw);
                g_body_label[texel] = far_body ? 3u : 1u;
                g_body_front[texel] = far_body ? g_probe.color.x : g_probe.depths.x;
                g_body_base[texel] = far_body ? float4(0.0, density, 0.0, density) : float4(density, 0.0, 0.0, density);
                g_body_normal[texel] = float4(0.0, 0.0, density, density);
                g_body_thermal[texel] = float4(0.0, 0.0, 0.0, density);
            }

            [shader("vertex")]
            float4 probeVertex(uint vertex : SV_VertexID) : SV_Position {
                float2 uv = float2((vertex << 1u) & 2u, vertex & 2u);
                return float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
            }

            struct ProbeFragment {
                float4 color : SV_Target;
                float depth : SV_Depth;
            };

            [shader("fragment")]
            ProbeFragment probeOccluders(uint sample : SV_SampleIndex) {
                ProbeFragment output = {g_probe.color, g_probe.depths[sample]};
                if (output.depth == 1.0) discard;
                return output;
            }

            [shader("compute")]
            [numthreads(1, 1, 1)]
            void probeSceneSamples(uint3 thread : SV_DispatchThreadID) {
                for (uint sample = 0u; sample < 4u; ++sample) {
                    int2 pixel = int2(thread.xy) + int2(32, 32) + int2(g_probe.depths.zw);
                    uint target = (thread.x * 4u + sample) * 2u;
                    g_samples[target] = g_color.Load(pixel, sample);
                    g_samples[target + 1u] = float4(g_depth.Load(pixel, sample), 0.0, 0.0, 0.0);
                }
            }

            [shader("compute")][numthreads(1, 1, 1)]
            void probeSingleSceneSample(uint3 thread : SV_DispatchThreadID) {
                g_samples[0] = g_single_color.Load(int3(int2(32, 32) + int2(g_probe.depths.zw), 0));
            }
        )slang";

        struct ParticleOpticsFixture {
            static constexpr u32 kExtent{65u};
            static constexpr u32 kProbedPixels{4u};
            using SceneSamples = std::array<std::array<float, 4u>, kProbedPixels * 8u>;

            struct LayerProbe {
                float m_body_z{};
                float m_body_density{};
                float m_far_body_z{};
                bool m_single_sample{};
            };

            ParticleFieldFixture &m_gpu;
            GridPass m_grid{};
            shader::SharedModule m_probe{};
            rhi::ComPtr<rhi::IRenderPipeline> m_occluder{};
            rhi::ComPtr<rhi::IComputePipeline> m_dump{};
            rhi::ComPtr<rhi::ITexture> m_color{}, m_depth{};
            rhi::ComPtr<rhi::ITextureView> m_color_view{}, m_depth_view{};
            rhi::ComPtr<rhi::IBuffer> m_samples{};
            CameraSnapshot m_camera{};
            FenceCompletionValue m_frame{};

            explicit ParticleOpticsFixture(ParticleFieldFixture &gpu) noexcept : m_gpu{gpu} {
            }

            [[nodiscard]] rhi::ComPtr<rhi::IShaderProgram> program(
                const std::initializer_list<const char *> names) const {
                std::array<shader::ComPtr<slang::IEntryPoint>, 2> owners{};
                std::array<slang::IComponentType *, 2> entries{};
                u32 index{};
                for (const char *const name: names) {
                    PPR_TEST_ASSERT(not make_error_code(m_probe->findEntryPointByName(name, owners[index].writeRef())));
                    entries[index] = owners[index].get();
                    ++index;
                }

                rhi::ShaderProgramDesc desc{};
                desc.linkingStyle = rhi::LinkingStyle::SingleProgram;
                desc.slangGlobalScope = m_probe.get();
                desc.slangEntryPoints = entries.data();
                desc.slangEntryPointCount = index;
                rhi::ComPtr<rhi::IShaderProgram> result{};
                PPR_TEST_ASSERT(not make_error_code(m_gpu.device().createShaderProgram(desc, result.writeRef())));
                return result;
            }

            void prepareScene() {
                PPR_TEST_ASSERT(not m_grid.initialize(*m_gpu.m_rhi, *m_gpu.m_shaders, std::filesystem::current_path()));
                m_grid.preserveParticleSelectionDepthForTest();
                PPR_TEST_ASSERT(not m_gpu.m_shaders->loadModuleFromSource(
                    "particle_optics_probe", "particle_optics_probe.slang",
                    string_literal{std::in_place, kOpticsProbeSource}, m_probe.writeRef()));

                auto &device = m_gpu.device();
                constexpr rhi::ColorTargetDesc target{.format = rhi::Format::RGBA16Float, .color = {}, .alpha = {}};
                const auto graphics_program = program({"probeVertex", "probeOccluders"});
                rhi::RenderPipelineDesc graphics{};
                graphics.program = graphics_program;
                graphics.targets = &target;
                graphics.targetCount = 1u;
                graphics.multisample.sampleCount = 4u;
                graphics.multisample.sampleQuality = m_gpu.m_rhi->sceneMsaa4Capabilities().m_sample_quality;
                graphics.depthStencil.format = rhi::Format::D32Float;
                graphics.depthStencil.depthTestEnable = true;
                graphics.depthStencil.depthWriteEnable = true;
                graphics.depthStencil.depthFunc = rhi::ComparisonFunc::Less;
                graphics.rasterizer.cullMode = rhi::CullMode::None;
                PPR_TEST_ASSERT(not make_error_code(device.createRenderPipeline(graphics, m_occluder.writeRef())));

                const auto compute_program = program({"probeSceneSamples"});
                rhi::ComputePipelineDesc compute{};
                compute.program = compute_program;
                PPR_TEST_ASSERT(not make_error_code(device.createComputePipeline(compute, m_dump.writeRef())));

                rhi::BufferDesc buffer{};
                buffer.size = sizeof(SceneSamples);
                buffer.elementSize = sizeof(SceneSamples::value_type);
                buffer.usage = static_cast<rhi::BufferUsage>(
                    static_cast<u32>(rhi::BufferUsage::UnorderedAccess) |
                    static_cast<u32>(rhi::BufferUsage::CopySource));
                buffer.defaultState = rhi::ResourceState::UnorderedAccess;
                PPR_TEST_ASSERT(not make_error_code(device.createBuffer(buffer, nullptr, m_samples.writeRef())));

                CameraModel model{};
                model.m_origin = float3{8.0f, 8.0f, -3.5f};
                model.m_fov = 0.872664626f;
                model.m_z_near = 0.125f;
                model.m_z_far = 16.0f;
                Camera camera{ECameraProjection::perspective};
                camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, kExtent, kExtent}});
                m_camera = camera.getSnapshot();
            }

            void resizeSceneTargets(const u32 extent) {
                if (m_color and m_color->getDesc().size.width == extent) {
                    return;
                }

                auto &device = m_gpu.device();
                rhi::TextureDesc texture{};
                texture.type = rhi::TextureType::Texture2DMS;
                texture.size = {extent, extent, 1u};
                texture.sampleCount = 4u;
                texture.sampleQuality = m_gpu.m_rhi->sceneMsaa4Capabilities().m_sample_quality;
                texture.format = rhi::Format::RGBA16Float;
                texture.defaultState = rhi::ResourceState::RenderTarget;
                texture.usage = static_cast<rhi::TextureUsage>(
                    static_cast<u32>(rhi::TextureUsage::RenderTarget) |
                    static_cast<u32>(rhi::TextureUsage::ShaderResource));
                PPR_TEST_ASSERT(not make_error_code(device.createTexture(texture, nullptr, m_color.writeRef())));
                PPR_TEST_ASSERT(not make_error_code(m_color->getDefaultView(m_color_view.writeRef())));

                texture.format = rhi::Format::D32Float;
                texture.defaultState = rhi::ResourceState::DepthWrite;
                texture.usage = static_cast<rhi::TextureUsage>(
                    static_cast<u32>(rhi::TextureUsage::DepthStencil) |
                    static_cast<u32>(rhi::TextureUsage::ShaderResource));
                PPR_TEST_ASSERT(not make_error_code(device.createTexture(texture, nullptr, m_depth.writeRef())));
                PPR_TEST_ASSERT(not make_error_code(m_depth->getDefaultView(m_depth_view.writeRef())));
            }

            void replaceCatalog() {
                // Authored material and artwork are immutable within one
                // installed world. The fixture has waited for every submission.
                PPR_TEST_ASSERT(not m_grid.shutdown());
                PPR_TEST_ASSERT(not m_grid.initialize(*m_gpu.m_rhi, *m_gpu.m_shaders, std::filesystem::current_path()));
                m_grid.preserveParticleSelectionDepthForTest();
            }

            void finishScene() {
                const auto wait = make_error_code(m_gpu.m_queue->waitOnHost());
                const auto shutdown = m_grid.shutdown();

                // Preserve the original test exception. Scene members are
                // destroyed next, before the outer device shutdown guard.
                if (std::uncaught_exceptions() == 0) {
                    PPR_TEST_ASSERT(not wait);
                    PPR_TEST_ASSERT(not shutdown);
                }
            }

            [[nodiscard]] float depthAt(const float z) const {
                const float4 clip = float4{8.0f, 8.0f, z, 1.0f} * m_camera.m_jittered_view_projection;
                return clip.z / clip.w;
            }

            [[nodiscard]] rhi::ComPtr<rhi::IBuffer> inputRows(
                const void *const rows, const u32 stride, const u32 count) const {
                rhi::BufferDesc desc{};
                desc.size = u64{stride} * count;
                desc.elementSize = stride;
                desc.usage = rhi::BufferUsage::ShaderResource;
                desc.defaultState = rhi::ResourceState::ShaderResource;
                rhi::ComPtr<rhi::IBuffer> result{};
                PPR_TEST_ASSERT(not make_error_code(m_gpu.device().createBuffer(desc, rows, result.writeRef())));
                return result;
            }

            void seedMixedRim(rhi::ICommandEncoder &commands, const LayerProbe &probe, const int2 origin) {
                auto &device = m_gpu.device();
                const auto probe_program = program({"probeMixedRim"});
                rhi::ComputePipelineDesc desc{};
                desc.program = probe_program;
                rhi::ComPtr<rhi::IComputePipeline> pipeline{};
                PPR_TEST_ASSERT(not make_error_code(device.createComputePipeline(desc, pipeline.writeRef())));

                const auto field = m_grid.particleSurfaceTargetsForTest();
                const std::array<std::pair<const char *, rhi::ITexture *>, 5u> fields{
                    {{"g_body_label", field.m_filtered_label}, {"g_body_front", field.m_filtered_front_depth},
                        {"g_body_base", field.m_filtered_base}, {"g_body_normal", field.m_filtered_normal},
                        {"g_body_thermal", field.m_filtered_thermal}}};
                for (const auto &[name, texture]: fields) {
                    std::ignore = name;
                    commands.setTextureState(texture, rhi::ResourceState::UnorderedAccess);
                }

                auto *const pass = commands.beginComputePass();
                PPR_TEST_ASSERT(pass != nullptr);
                rhi::ShaderCursor cursor{pass->bindPipeline(pipeline)};
                for (const auto &[name, texture]: fields) {
                    PPR_TEST_ASSERT(
                        not make_error_code(cursor[name].setBinding(rhi::Binding(texture->getDefaultView()))));
                }
                rhi::ShaderCursor frame{};
                PPR_TEST_ASSERT(not make_error_code(cursor["g_probe"].getDereferenced(frame)));
                const std::array values{probe.m_body_z, probe.m_body_density, float(origin.x), float(origin.y)};
                PPR_TEST_ASSERT(not make_error_code(frame["depths"].setData(values.data(), sizeof(values))));
                const std::array secondary{probe.m_far_body_z, 0.0f, 0.0f, 0.0f};
                PPR_TEST_ASSERT(not make_error_code(frame["color"].setData(secondary.data(), sizeof(secondary))));

                pass->dispatchCompute(3u, 3u, 1u);
                pass->end();
                for (const auto &[name, texture]: fields) {
                    std::ignore = name;
                    commands.setTextureState(texture, rhi::ResourceState::ShaderResource);
                }
            }

            [[nodiscard]] SceneSamples render(
                const GridPass::GridStagedFrame &stage, const std::array<float, 4u> &depths,
                const std::array<float, 4u> &occluder_color, const bool particles = true, const bool gas = false,
                const LayerProbe *const layer = nullptr, const GridRenderTuning &tuning = {}) {
                PPR_TEST_ASSERT(not m_grid.applyStagedFrame(stage));
                if (stage.m_gpu_particles) {
                    PPR_TEST_ASSERT(not m_grid.applyGpuParticleView(*stage.m_gpu_particles));
                }

                // Match the Editor's pre-frame publication. These stages have
                // no cell uploads, and each call can admit one catalog image.
                auto &device = m_gpu.device();
                const auto upload_attempts = std::max(std::size_t{1u}, stage.m_terrain_images.size());
                bool published = false;
                for (std::size_t attempt = 0u; attempt < upload_attempts; ++attempt) {
                    const auto ready = m_grid.tryPrepareCellUploads(device, m_frame);
                    PPR_TEST_ASSERT(ready.has_value());
                    if (*ready) {
                        published = true;
                        break;
                    }
                }

                PPR_TEST_ASSERT(published);

                CameraSnapshot camera = m_camera;
                std::optional<GridPass::ParticleLayerRaster> raster;
                if (layer) {
                    constexpr int logical_extent = int(kExtent) * 6;
                    const auto grid = makePresentationGrid(int2{logical_extent, logical_extent}, 3u);
                    PPR_TEST_ASSERT(grid.has_value());
                    camera.m_viewport_size = float2{float(logical_extent), float(logical_extent)};
                    // Incoming temporal scene matrices must never move the
                    // particles or the visibility input on the fixed lattice.
                    const float phase = (m_frame & 1u) == 0u ? 1.0f : -1.0f;
                    camera.m_jitter = phase * float2{0.013f, -0.02f};
                    camera.m_jittered_view_projection = camera.m_view_projection *
                                                        float4x4::translate(camera.m_jitter.x, camera.m_jitter.y, 0.0f);
                    camera.m_invert_jittered_view_projection = inverse(camera.m_jittered_view_projection);
                    const auto guarded = m_grid.particleLayerRaster(camera, *grid);
                    PPR_TEST_ASSERT(guarded.has_value());
                    raster = *guarded;
                    camera = raster->m_camera;
                }

                const int2 origin = raster ? raster->m_crop_origin : int2{0, 0};
                const u32 extent = raster ? u32(raster->m_extent.x) : kExtent;
                resizeSceneTargets(extent);

                PPR_TEST_ASSERT(not m_grid.update(
                    TimeSpan{}, camera, true, float2{1.0f, 1.0f}, 0u, float3{1.0f, 1.0f, 1.0f}, std::nullopt, tuning));

                const auto viewport = rhi::Viewport::fromSize(float(extent), float(extent));
                const auto scissor = rhi::ScissorRect::fromSize(extent, extent);
                const auto commands = m_gpu.encoder();
                const PreRenderContext prepare{device, *commands, m_frame};
                PPR_TEST_ASSERT(not m_grid.prepareBackgroundInputs(prepare, camera, viewport, scissor));
                PPR_TEST_ASSERT(not m_grid.prepareBackground(prepare, camera, viewport, scissor));
                if (particles or gas) {
                    PPR_TEST_ASSERT(not m_grid.prepareGpuParticles(prepare));
                    PPR_TEST_ASSERT(not (
                        raster ? m_grid.prepareParticleSurfaceLayer(prepare, *raster)
                               : m_grid.prepareParticleSurface(prepare, camera, viewport, scissor)));
                }

                if (layer and layer->m_body_density > 0.0f) {
                    seedMixedRim(*commands, *layer, origin);
                }

                commands->setTextureState(m_color, rhi::ResourceState::RenderTarget);
                commands->setTextureState(m_depth, rhi::ResourceState::DepthWrite);
                const rhi::RenderPassColorAttachment color{.view = m_color_view, .clearValue = {1, 1, 1, 1}};
                rhi::RenderPassDepthStencilAttachment depth{};
                depth.view = m_depth_view;
                depth.depthClearValue = 1.0f;
                rhi::RenderPassDesc scene{};
                scene.colorAttachments = &color;
                scene.colorAttachmentCount = 1u;
                scene.depthStencilAttachment = &depth;
                auto *const pass = commands->beginRenderPass(scene);
                PPR_TEST_ASSERT(pass != nullptr);

                RenderPipelineSignature signature{};
                signature.m_color_formats[0u] = rhi::Format::RGBA16Float;
                signature.m_color_format_count = 1u;
                signature.m_depth_stencil_format = rhi::Format::D32Float;
                signature.m_sample_count = SampleCount::x4;
                signature.m_sample_quality = m_color->getDesc().sampleQuality;
                const RenderPipelineKey key{signature};
                const DrawContext draw{device, *pass, key, viewport, scissor, int2{i32(extent), i32(extent)}, m_frame};
                if (stage.m_has_background) {
                    PPR_TEST_ASSERT(not m_grid.renderBackground(draw));
                }

                pass->setRenderState(
                    {.viewports = {viewport},
                        .viewportCount = 1u,
                        .scissorRects = {scissor},
                        .scissorRectCount = 1u,
                        .vertexBuffers = {},
                        .indexBuffer = {}});
                rhi::ShaderCursor occluder{pass->bindPipeline(m_occluder)};
                rhi::ShaderCursor constants{};
                PPR_TEST_ASSERT(not make_error_code(occluder["g_probe"].getDereferenced(constants)));
                const std::array parameters{depths, occluder_color};
                PPR_TEST_ASSERT(not make_error_code(constants.setData(parameters.data(), sizeof(parameters))));
                pass->draw({.vertexCount = 3u});

                if (particles and not layer) {
                    PPR_TEST_ASSERT(not m_grid.renderSolidLiquidParticles(draw));
                }
                if (gas) {
                    PPR_TEST_ASSERT(not m_grid.renderGasParticles(draw));
                }
                pass->end();

                rhi::ComPtr<rhi::ITexture> single_color{}, single_depth{}, resolved_layer{};
                rhi::ComPtr<rhi::ITextureView> resolved_view{};
                auto result_view = m_color_view;
                auto visibility = m_depth_view;
                const bool single = layer and layer->m_single_sample;
                if (single) {
                    rhi::TextureDesc texture{};
                    texture.size = {extent, extent, 1u};
                    texture.format = rhi::Format::R32Float;
                    texture.usage = rhi::TextureUsage::ShaderResource;
                    texture.defaultState = rhi::ResourceState::ShaderResource;
                    const std::vector<float> clear(std::size_t{extent} * extent, depths[0u]);
                    const rhi::SubresourceData data{
                        .data = clear.data(),
                        .rowPitch = extent * sizeof(float),
                        .slicePitch = clear.size() * sizeof(float)};
                    PPR_TEST_ASSERT(not make_error_code(device.createTexture(texture, &data, single_depth.writeRef())));
                    visibility = single_depth->getDefaultView();

                    texture.format = rhi::Format::RGBA16Float;
                    texture.usage = static_cast<rhi::TextureUsage>(
                        static_cast<u32>(rhi::TextureUsage::RenderTarget) |
                        static_cast<u32>(rhi::TextureUsage::ShaderResource));
                    texture.defaultState = rhi::ResourceState::RenderTarget;
                    PPR_TEST_ASSERT(
                        not make_error_code(device.createTexture(texture, nullptr, single_color.writeRef())));
                    result_view = single_color->getDefaultView();
                    signature.m_sample_count = SampleCount::x1;
                    signature.m_sample_quality = 0u;
                } else if (layer) {
                    rhi::TextureDesc texture{};
                    texture.size = {extent, extent, 1u};
                    texture.format = rhi::Format::RGBA16Float;
                    texture.usage = static_cast<rhi::TextureUsage>(
                        static_cast<u32>(rhi::TextureUsage::RenderTarget) |
                        static_cast<u32>(rhi::TextureUsage::CopySource));
                    texture.defaultState = rhi::ResourceState::RenderTarget;
                    PPR_TEST_ASSERT(
                        not make_error_code(device.createTexture(texture, nullptr, resolved_layer.writeRef())));
                    resolved_view = resolved_layer->getDefaultView();
                }

                if (layer) {
                    commands->setTextureState(m_depth, rhi::ResourceState::ShaderResource);
                    rhi::RenderPassColorAttachment layer_color{};
                    layer_color.view = result_view;
                    layer_color.resolveTarget = resolved_view.get();
                    layer_color.loadOp = rhi::LoadOp::Clear;
                    layer_color.storeOp = rhi::StoreOp::Store;
                    std::ranges::fill(layer_color.clearValue, 0.0f);
                    auto *const layer_pass = commands->beginRenderPass(
                        {.colorAttachments = &layer_color, .colorAttachmentCount = 1u});
                    PPR_TEST_ASSERT(layer_pass != nullptr);

                    signature.m_depth_stencil_format.reset();
                    const RenderPipelineKey layer_key{signature};
                    const DrawContext layer_draw{
                        device, *layer_pass, layer_key, viewport, scissor, int2{i32(extent), i32(extent)}, m_frame};
                    PPR_TEST_ASSERT(not m_grid.renderParticleSurfaceLayer(layer_draw, *visibility));
                    layer_pass->end();
                }

                commands->setTextureState(result_view->getTexture(), rhi::ResourceState::ShaderResource);
                commands->setTextureState(m_depth, rhi::ResourceState::ShaderResource);
                commands->setBufferState(m_samples, rhi::ResourceState::UnorderedAccess);
                auto dump_pipeline = m_dump;
                if (single) {
                    const auto compute_program = program({"probeSingleSceneSample"});
                    rhi::ComputePipelineDesc compute{};
                    compute.program = compute_program;
                    dump_pipeline.setNull();
                    PPR_TEST_ASSERT(
                        not make_error_code(device.createComputePipeline(compute, dump_pipeline.writeRef())));
                }

                auto *const dump = commands->beginComputePass();
                PPR_TEST_ASSERT(dump != nullptr);
                rhi::ShaderCursor reader{dump->bindPipeline(dump_pipeline)};
                rhi::ShaderCursor probe{};
                PPR_TEST_ASSERT(not make_error_code(reader["g_probe"].getDereferenced(probe)));
                const std::array crop{0.0f, 0.0f, float(origin.x), float(origin.y)};
                PPR_TEST_ASSERT(not make_error_code(probe["depths"].setData(crop.data(), sizeof(crop))));
                if (single) {
                    PPR_TEST_ASSERT(
                        not make_error_code(reader["g_single_color"].setBinding(rhi::Binding(result_view))));
                } else {
                    PPR_TEST_ASSERT(not make_error_code(reader["g_color"].setBinding(rhi::Binding(result_view))));
                    PPR_TEST_ASSERT(not make_error_code(reader["g_depth"].setBinding(rhi::Binding(m_depth_view))));
                }
                PPR_TEST_ASSERT(not make_error_code(
                    reader["g_samples"].setBinding(
                        rhi::Binding(m_samples.get(), rhi::BufferRange{.offset = 0u, .size = sizeof(SceneSamples)}))));
                dump->dispatchCompute(single ? 1u : kProbedPixels, 1u, 1u);
                dump->end();
                m_gpu.submitAndWait(*commands);
                m_grid.notifyFrameSubmitted(++m_frame);

                SceneSamples samples{};
                PPR_TEST_ASSERT(not make_error_code(device.readBuffer(m_samples, 0u, sizeof(samples), samples.data())));
                if (resolved_layer) {
                    constexpr u32 centre = kExtent / 2u;
                    const auto row = m_gpu.readRow<std::array<u16, 4u>>(resolved_layer.get(), centre + u32(origin.y));
                    for (u32 channel = 0u; channel < 4u; ++channel) {
                        const float mean = (samples[0u][channel] +
                                               samples[2u][channel] +
                                               samples[4u][channel] +
                                               samples[6u][channel]) *
                                           0.25f;
                        PPR_TEST_ASSERT(
                            std::abs(details::decodeHalf(row[centre + u32(origin.x)][channel]) - mean) < 0.002f);
                    }
                }

                return samples;
            }
        };

        // The fixed D32 occluders and chord oracles use a 1 m visual slab.
        constexpr double kOpticsReferenceThickness{2.0};

        [[nodiscard]] GridPass::GridStagedFrame opticsStage(const std::initializer_list<GridTerrainVisual> materials) {
            constexpr GridTerrainVisual rim{
                .m_material_id = 4u, .m_color_rgba = 0x404040ffu, .m_transport_model = kGridTransportOpaqueV1};
            GridPass::GridStagedFrame stage{};
            stage.m_reference_thickness_m = static_cast<float>(kOpticsReferenceThickness);
            stage.m_boundary_material_id = rim.m_material_id;
            stage.m_terrain_visuals = materials;
            stage.m_terrain_visuals.push_back(rim);
            return stage;
        }

        [[nodiscard]] GridParticleInstance opticsParticle(
            const u64 id, const double radius, const u32 material, const double x = 8.0) {
            return {
                .m_id = id,
                .m_position_x_m = x,
                .m_position_y_m = 8.0,
                .m_volume_m3 = std::numbers::pi * radius * radius * kOpticsReferenceThickness,
                .m_mass_kg = 1.0,
                .m_temperature_k = 300.0,
                .m_material_id = material};
        }

        void setOpticsParticles(GridPass::GridStagedFrame &stage, const Array<GridParticleInstance> &rows) {
            stage.m_particle_batches = {{0u, std::make_shared<const Array<GridParticleInstance>>(rows)}};
        }

        void setOpticsArtwork(GridPass::GridStagedFrame &stage, const bool reverse, const bool pattern) {
            constexpr std::array white{std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255}};
            stage.m_terrain_images = {makeConstantRgbaMipFixture(4u, 4u, white, 1u)};
            stage.m_has_background = true;
            for (u32 layer = 0u; layer < stage.m_background_layers.size(); ++layer) {
                stage.m_background_layers[layer] = {
                    .m_texture_index = 0u,
                    .m_order = layer,
                    .m_color_rgba = layer == 0u or layer == 3u ? 0xffffffffu : 0u,
                    .m_repeat_period_m = 16.0f,
                    .m_parallax_factor = 1.0f};
            }

            if (not pattern) {
                return;
            }

            // Artwork textures carry grayscale plus alpha. Two tinted layers
            // put a red / blue boundary through the camera's centre.
            constexpr u32 width = 32u;
            std::array<std::byte, width * 4u> rgba{};
            rgba.fill(std::byte{255});
            for (u32 x = 0u; x < width; ++x) {
                const bool red = (x < width / 2u) != reverse;
                rgba[x * 4u + 3u] = std::byte{static_cast<u8>(red ? 0u : 255u)};
            }

            const std::array levels{std::span<const std::byte>{rgba}};
            stage.m_terrain_images.push_back(
                makeRgbaMipFixture(width, 1u, image::ENativeImageFormat::rgba8_linear, levels));
            stage.m_background_layers[0u].m_color_rgba = 0xff0000ffu;
            stage.m_background_layers[3u].m_texture_index = 1u;
            stage.m_background_layers[3u].m_color_rgba = 0x0000ffffu;
        }

        PPR_UNIT_TEST (particle_optics_refracts_only_artwork_and_absorbs_the_additive_view_chord) {
            ParticleFieldFixture gpu{};
            PPR_DEFER {
                gpu.shutdown();
            };
            gpu.initialize();

            ParticleOpticsFixture fixture{gpu};
            PPR_DEFER {
                fixture.finishScene();
            };
            fixture.prepareScene();

            constexpr std::array no_occluder{1.0f, 1.0f, 1.0f, 1.0f};
            constexpr std::array wall_color{0.0f, 1.0f, 0.0f, 1.0f};
            constexpr std::array alternate_wall{1.0f, 1.0f, 0.0f, 1.0f};
            GridTerrainVisual water{.m_material_id = 1u, .m_color_rgba = 0x000000ffu};
            water.m_surface_flags = kGridSurfaceParticleLiquid | kGridSurfaceOpticalBlend;
            water.m_opacity = 0.25f; // Use the full artwork interface without making the body opaque.
            water.m_ior = 1.0f;
            water.m_roughness = 0.0f; // Isolate absorption from bulk scattering.
            water.m_transport_model = kGridTransportAbsorbingV1;
            std::ranges::fill(water.m_sigma_per_m, 2.0f);

            auto stage = opticsStage({water});
            setOpticsArtwork(stage, false, false);
            const auto one = opticsParticle(1u, 0.375, 1u);
            const auto two = opticsParticle(2u, 0.375, 1u);
            setOpticsParticles(stage, {one});

            const auto background = fixture.render(stage, no_occluder, wall_color, false);
            PPR_TEST_ASSERT(background[0u][0u] == 1.0f and background[0u][3u] == 1.0f);

            const auto thin = fixture.render(stage, no_occluder, wall_color);
            using HalfRgba = std::array<u16, 4>;
            auto *const chord = fixture.m_grid.particleSurfaceTargetsForTest().m_filtered_normal;
            const auto top = gpu.readRow<HalfRgba>(chord, 31u);
            const auto middle = gpu.readRow<HalfRgba>(chord, 32u);
            // Sample 0 at (.375,.125) interpolates four chord values around
            // (32,32) with fractional position (.875,.625).
            const auto span = [](const HalfRgba &left, const HalfRgba &right) {
                return std::lerp(details::decodeHalf(left[0u]), details::decodeHalf(right[0u]), 0.875f);
            };
            const float length = std::lerp(span(top[31u], top[32u]), span(middle[31u], middle[32u]), 0.625f);
            PPR_TEST_ASSERT(length > 0.5f and length < 0.75f);
            // The display volume uses a 2.5× optical-depth scale on the authored 2 m⁻¹ absorption.
            PPR_TEST_ASSERT(std::abs(thin[0u][0u] - (1.0f - water.m_opacity) * std::exp(-5.0f * length)) < 0.003f);
            PPR_TEST_ASSERT(thin[0u][3u] == 0.0f and thin[1u][0u] == 1.0f);

            setOpticsParticles(stage, {one, two});
            const auto doubled = fixture.render(stage, no_occluder, wall_color);
            PPR_TEST_ASSERT(std::abs(doubled[0u][0u] - (1.0f - water.m_opacity) * std::exp(-10.0f * length)) < 0.003f);

            fixture.replaceCatalog();
            // Zero coefficients select palette-derived absorption; use a clear authored volume.
            std::ranges::fill(stage.m_terrain_visuals[0u].m_sigma_per_m, 0.0001f);
            const auto lossless = fixture.render(stage, no_occluder, wall_color);
            PPR_TEST_ASSERT(std::abs(lossless[0u][0u] - (1.0f - water.m_opacity)) < 0.001f);

            fixture.replaceCatalog();
            stage.m_terrain_visuals[0u].m_opacity = 0.0f;
            const auto invisible = fixture.render(stage, no_occluder, wall_color);
            PPR_TEST_ASSERT(invisible[0u][0u] == 1.0f and invisible[0u][3u] == 1.0f);

            fixture.replaceCatalog();
            stage.m_terrain_visuals[0u].m_opacity = water.m_opacity;
            stage.m_terrain_visuals[0u].m_ior = 2.0f;
            stage.m_terrain_visuals[0u].m_refraction_depth_m = 1.0f;
            setOpticsArtwork(stage, false, true);
            const std::array wall_behind{
                fixture.depthAt(0.75f), fixture.depthAt(0.75f), fixture.depthAt(0.75f), fixture.depthAt(0.75f)};
            const auto refracted = fixture.render(stage, wall_behind, wall_color);
            const auto changed_wall = fixture.render(stage, wall_behind, alternate_wall);
            constexpr u32 off_axis = 3u * 8u + 2u;
            PPR_TEST_ASSERT(refracted[off_axis] == changed_wall[off_axis]);
            PPR_TEST_ASSERT(refracted[off_axis][1u] < 0.001f and refracted[off_axis][3u] == 0.0f);

            const auto distortion_off = fixture.render(
                stage, wall_behind, wall_color, true, false, nullptr, {.m_refraction_strength = 0.0f});

            fixture.replaceCatalog();
            // A zero displacement cap keeps the IOR-dependent reflection and transmission unchanged.
            stage.m_terrain_visuals[0u].m_refraction_depth_m = 0.0f;
            const auto unshifted = fixture.render(stage, wall_behind, wall_color);
            PPR_TEST_ASSERT(std::abs(refracted[off_axis][0u] - unshifted[off_axis][0u]) > 0.01f);
            PPR_TEST_ASSERT(distortion_off[off_axis] == unshifted[off_axis]);

            fixture.replaceCatalog();
            stage.m_terrain_visuals[0u].m_refraction_depth_m = 0.0625f;
            const auto shallow = fixture.render(stage, wall_behind, wall_color);
            const float shallow_shift = std::abs(shallow[off_axis][0u] - unshifted[off_axis][0u]);
            _.log(std::format("Shallow artwork displacement witness: red change {}", shallow_shift));
            PPR_TEST_ASSERT(shallow_shift > 0.025f);

            fixture.replaceCatalog();
            stage.m_terrain_visuals[0u].m_refraction_depth_m = 1.0f;
            setOpticsArtwork(stage, true, true);
            const auto changed_artwork = fixture.render(stage, wall_behind, wall_color);
            PPR_TEST_ASSERT(std::abs(refracted[off_axis][0u] - changed_artwork[off_axis][0u]) > 0.05f);
        };

        PPR_UNIT_TEST (particle_optics_respects_per_sample_scene_depth_and_gas_loses_a_coplanar_tie) {
            ParticleFieldFixture gpu{};
            PPR_DEFER {
                gpu.shutdown();
            };
            gpu.initialize();

            ParticleOpticsFixture fixture{gpu};
            PPR_DEFER {
                fixture.finishScene();
            };
            fixture.prepareScene();

            GridTerrainVisual water{.m_material_id = 1u, .m_color_rgba = 0xff0000ffu};
            water.m_surface_flags = kGridSurfaceParticleLiquid | kGridSurfaceOpticalBlend;
            water.m_opacity = 0.75f;
            constexpr GridTerrainVisual solid{.m_material_id = 2u, .m_color_rgba = 0x0000ffffu};
            constexpr GridTerrainVisual steam{.m_material_id = 3u, .m_color_rgba = 0xffffffffu};
            constexpr std::array blocker{0.0f, 1.0f, 0.0f, 1.0f};
            const std::array depths{fixture.depthAt(0.0f), fixture.depthAt(0.0625f), fixture.depthAt(0.25f), 1.0f};

            auto stage = opticsStage({water, solid, steam});
            setOpticsParticles(stage, {opticsParticle(2u, 0.375, 2u)});
            const auto splat = fixture.render(stage, depths, blocker);
            for (const u32 sample: {0u, 1u}) {
                PPR_TEST_ASSERT(splat[2u * sample] == blocker);
            }

            for (const u32 sample: {2u, 3u}) {
                PPR_TEST_ASSERT(splat[2u * sample][2u] > splat[2u * sample][0u] and splat[2u * sample][3u] == 0.0f);
                PPR_TEST_ASSERT(splat[2u * sample + 1u][0u] >= fixture.depthAt(0.125f) - 0.000001f);
                PPR_TEST_ASSERT(splat[2u * sample + 1u][0u] < fixture.depthAt(0.15f));
            }

            // Both rows overlap at the probe, with the smaller solid's front
            // behind the sphere entry. Occluders represent the slab front, an
            // actor in front of the liquid, a wall inside it and a hole.
            constexpr float solid_radius = 0.25f;
            setOpticsParticles(stage, {opticsParticle(1u, 0.375, 1u), opticsParticle(2u, double(solid_radius), 2u)});
            const auto with_water = fixture.render(stage, depths, blocker);
            PPR_TEST_ASSERT(with_water[0u] == blocker and with_water[2u] == blocker);
            PPR_TEST_ASSERT(with_water[4u][0u] > 0.02f and with_water[4u][0u] > with_water[4u][2u]);
            PPR_TEST_ASSERT(with_water[4u][3u] == 0.0f);
            PPR_TEST_ASSERT(with_water[6u][0u] > with_water[6u][2u] and with_water[6u][3u] == 0.0f);
            for (u32 sample = 0u; sample < depths.size(); ++sample) {
                PPR_TEST_ASSERT(with_water[2u * sample + 1u][0u] == depths[sample]);
            }

            // A depth between two evaluations of the same filtered surface
            // must divide this pixel itself, even with no geometric occluder
            // edge or change of nearest categorical texel inside the pixel.
            setOpticsParticles(stage, {opticsParticle(1u, 0.375, 1u, 7.9375)});
            std::ignore = fixture.render(stage, depths, blocker);
            auto *const front = fixture.m_grid.particleSurfaceTargetsForTest().m_filtered_front_depth;
            const auto middle = gpu.readRow<float>(front, 32u);
            const auto above = gpu.readRow<float>(front, 31u);
            const float near = std::lerp(
                std::lerp(above[31u], above[32u], 0.875f), std::lerp(middle[31u], middle[32u], 0.875f), 0.625f);
            const float far = std::lerp(
                std::lerp(above[32u], above[33u], 0.375f), std::lerp(middle[32u], middle[33u], 0.375f), 0.875f);
            PPR_TEST_ASSERT(far > near);
            const float divide = fixture.depthAt(std::midpoint(near, far));
            const auto split = fixture.render(stage, {divide, divide, divide, divide}, blocker);
            PPR_TEST_ASSERT(split[0u][3u] == 0.0f and split[2u] == blocker);

            // Use the ordinary resident view to put a gas disk in the same
            // scene. Uniform zero incident light makes its blend measurable
            // as dimming; changing depth cannot be hidden by that blend.
            fixture.replaceCatalog();
            std::array<float, 18u> moving{};
            moving[0u] = 11.0f;
            moving[1u] = 11.0f;
            moving[4u] = 1.0f;
            moving[7u] = 1.0f;
            moving[15u] = 1.0f;
            const std::array hot{moving, moving};
            constexpr float volume = std::numbers::pi_v<float> * 0.375f * 0.375f;
            constexpr float solid_volume = std::numbers::pi_v<float> * solid_radius * solid_radius;
            const std::array cold{
                std::array{1.0f, volume, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f},
                std::array{1.0f, solid_volume, 2.0f, 0.0f, 0.0f, 1.0f, 0.0f}};
            const std::array metadata{
                GridParticleMetadataRow{
                    .m_id_low = 1u, .m_source_row = 0u, .m_material_temperature = 1u, .m_radius = 0.375f},
                GridParticleMetadataRow{
                    .m_id_low = 2u, .m_source_row = 1u, .m_material_temperature = 2u, .m_radius = solid_radius},
                GridParticleMetadataRow{
                    .m_id_low = 3u,
                    .m_material_temperature = 3u,
                    .m_gas_x = 8.0f,
                    .m_gas_y = 8.0f,
                    .m_radius = 0.375f}};
            constexpr u64 publication = 1u;
            constexpr u32 moving_count = 2u;
            const auto prepared = prepareGridParticleMetadata(gpu.device(), metadata, moving_count, 1.0, publication);
            PPR_TEST_ASSERT(prepared.has_value());

            GridParticleGpuView view{};
            static_assert(sizeof(hot[0u]) == kGridParticleNumericalStride);
            static_assert(sizeof(cold[0u]) == kGridParticleReadonlyStride);
            view.m_numerical = fixture.inputRows(hot.data(), kGridParticleNumericalStride, moving_count);
            view.m_readonly = fixture.inputRows(cold.data(), kGridParticleReadonlyStride, moving_count);
            view.m_metadata = *prepared;
            view.m_live_epoch = std::make_shared<std::atomic<u64>>(publication);
            view.m_world = fixture.m_grid.activeWorldIdentity();
            view.m_device_epoch = publication;
            view.m_publication = publication;
            stage.m_particle_batches.clear();
            stage.m_particle_presentation = EParticlePresentation::current;
            stage.m_gpu_particles = view;

            const auto before_gas = fixture.render(stage, depths, blocker);
            const auto after_gas = fixture.render(stage, depths, blocker, true, true);
            PPR_TEST_ASSERT(after_gas[0u] == before_gas[0u] and after_gas[0u] == blocker);
            PPR_TEST_ASSERT(after_gas[2u][1u] < before_gas[2u][1u] and after_gas[2u][3u] == 0.0f);
            PPR_TEST_ASSERT(after_gas[6u][0u] < before_gas[6u][0u]);
            for (u32 sample = 0u; sample < depths.size(); ++sample) {
                PPR_TEST_ASSERT(after_gas[2u * sample + 1u][0u] == depths[sample]);
            }
        };

        PPR_UNIT_TEST (particle_optics_marker_only_film_reveals_bright_static_samples_when_it_moves) {
            ParticleFieldFixture gpu{};
            PPR_DEFER {
                gpu.shutdown();
            };
            gpu.initialize();

            ParticleOpticsFixture fixture{gpu};
            PPR_DEFER {
                fixture.finishScene();
            };
            fixture.prepareScene();

            GridTerrainVisual water{.m_material_id = 1u, .m_color_rgba = 0x000000ffu};
            water.m_surface_flags = kGridSurfaceParticleLiquid | kGridSurfaceOpticalBlend;
            water.m_opacity = 0.5f;
            water.m_ior = 1.0f;
            water.m_transport_model = kGridTransportAbsorbingV1;
            std::ranges::fill(water.m_sigma_per_m, 20.0f);
            const float terrain = fixture.depthAt(0.75f);
            const std::array depths{terrain, terrain, terrain, terrain};
            constexpr std::array bright{1.0f, 1.0f, 1.0f, 1.0f};

            auto stage = opticsStage({water});
            setOpticsArtwork(stage, false, false);
            setOpticsParticles(stage, {opticsParticle(1u, 0.004, 1u)});
            const auto film = fixture.render(stage, depths, bright);
            PPR_TEST_ASSERT(film[0u][0u] < 0.998f and film[0u][0u] > 0.95f);
            PPR_TEST_ASSERT(film[0u][3u] == 0.0f and film[1u][0u] == terrain);

            setOpticsParticles(stage, {opticsParticle(1u, 0.004, 1u, 9.0)});
            const auto revealed = fixture.render(stage, depths, bright);
            for (u32 sample = 0u; sample < depths.size(); ++sample) {
                PPR_TEST_ASSERT(revealed[2u * sample] == bright);
                PPR_TEST_ASSERT(revealed[2u * sample + 1u][0u] == terrain);
            }
        };

        PPR_UNIT_TEST (particle_surface_budget_recovery_rebuilds_the_filtered_content) {
            ParticleFieldFixture gpu{};
            PPR_DEFER {
                gpu.shutdown();
            };
            gpu.initialize();

            ParticleOpticsFixture fixture{gpu};
            PPR_DEFER {
                fixture.finishScene();
            };
            fixture.prepareScene();

            constexpr GridTerrainVisual solid{.m_material_id = 1u, .m_color_rgba = 0xff0000ffu};
            auto stage = opticsStage({solid});
            setOpticsParticles(stage, {opticsParticle(1u, 0.375, 1u)});
            constexpr std::array no_occluder{1.0f, 1.0f, 1.0f, 1.0f};
            constexpr u64 headroom = u64{ParticleOpticsFixture::kExtent} * ParticleOpticsFixture::kExtent * 84u;

            fixture.m_grid.setParticleSurfaceHeadroomForTest(headroom - 1u);
            const auto unavailable = fixture.render(stage, no_occluder, no_occluder);
            PPR_TEST_ASSERT(
                fixture.m_grid.particleSurfaceUnavailable() == EParticleSurfaceUnavailable::budget_exhausted);
            PPR_TEST_ASSERT(fixture.m_grid.particleSurfacePreparationForTest().m_allocation_attempts == 0u);
            PPR_TEST_ASSERT(unavailable[0u] == no_occluder and unavailable[1u][0u] == 1.0f);

            fixture.m_grid.setParticleSurfaceHeadroomForTest(headroom);
            const auto recovered = fixture.render(stage, no_occluder, no_occluder);
            PPR_TEST_ASSERT(fixture.m_grid.particleSurfaceUnavailable() == EParticleSurfaceUnavailable::none);
            const auto preparation = fixture.m_grid.particleSurfacePreparationForTest();
            PPR_TEST_ASSERT(preparation.m_allocation_attempts == 1u);
            PPR_TEST_ASSERT(fixture.m_grid.particleSurfaceSlotForTest(preparation.m_slot).m_image_bytes == headroom);
            PPR_TEST_ASSERT(recovered[0u][3u] == 0.0f and recovered[0u][0u] > recovered[0u][1u]);
            PPR_TEST_ASSERT(recovered[1u][0u] >= fixture.depthAt(0.125f) - 0.000001f);
            PPR_TEST_ASSERT(recovered[1u][0u] < fixture.depthAt(0.15f));

            auto *const label = fixture.m_grid.particleSurfaceTargetsForTest().m_filtered_label;
            constexpr u32 centre = ParticleOpticsFixture::kExtent / 2u;
            PPR_TEST_ASSERT((gpu.readRow<u32>(label, centre)[centre] & 0xffffu) == solid.m_material_id);
        };

        PPR_UNIT_TEST (particle_marker_selects_each_footprint_winner_from_published_rows) {
            ParticleFieldFixture gpu{};
            PPR_DEFER {
                gpu.shutdown();
            };
            gpu.initialize();

            ParticleOpticsFixture fixture{gpu};
            PPR_DEFER {
                fixture.finishScene();
            };
            fixture.prepareScene();

            constexpr GridTerrainVisual liquid{
                .m_material_id = 1u, .m_color_rgba = 0xff0000ffu, .m_surface_flags = kGridSurfaceParticleLiquid};
            auto blue = liquid;
            blue.m_material_id = 2u;
            blue.m_color_rgba = 0x0000ffffu;
            auto stage = opticsStage({liquid, blue});
            setOpticsParticles(stage, {opticsParticle(1u, 0.020, 1u, 7.98), opticsParticle(2u, 0.020, 2u, 8.02)});
            constexpr std::array no_occluder{1.0f, 1.0f, 1.0f, 1.0f};
            constexpr ParticleOpticsFixture::LayerProbe msaa_probe{};
            const auto msaa = fixture.render(stage, no_occluder, no_occluder, true, false, &msaa_probe);

            // Both markers reach the centre pixel, but the left and right
            // footprints receive more energy from different source rows.
            auto *const marker = fixture.m_grid.particleSurfaceTargetsForTest().m_marker;
            PPR_TEST_ASSERT(marker != nullptr);
            PPR_TEST_ASSERT(marker->getDesc().format == rhi::Format::R32Uint);
            PPR_TEST_ASSERT(marker->getDesc().arrayLength == 4u);
            const u32 centre = marker->getDesc().size.width / 2u;

            for (u32 sample = 0u; sample < 4u; ++sample) {
                const auto row = gpu.readRow<u32>(marker, centre, sample);
                PPR_TEST_ASSERT(row[centre] == 1u + (sample & 1u)); // One-based row, zero is empty.
            }

            constexpr ParticleOpticsFixture::LayerProbe single_probe{.m_single_sample = true};
            const auto pixel = fixture.render(stage, no_occluder, no_occluder, true, false, &single_probe)[0u];
            PPR_TEST_ASSERT(pixel[0u] > 0.01f and pixel[2u] > 0.01f);
            for (const u32 channel: {0u, 2u, 3u}) {
                const float mean = (msaa[0u][channel] + msaa[2u][channel] + msaa[4u][channel] + msaa[6u][channel]) *
                                   0.25f;
                PPR_TEST_ASSERT(std::abs(pixel[channel] - mean) < 0.002f);
            }
        };

        PPR_UNIT_TEST (particle_layer_tests_each_mixed_rim_piece_against_the_occluder) {
            ParticleFieldFixture gpu{};
            gpu.initialize();
            PPR_DEFER {
                gpu.shutdown();
            };

            ParticleOpticsFixture fixture{gpu};
            PPR_DEFER {
                fixture.finishScene();
            };
            fixture.prepareScene();

            constexpr GridTerrainVisual opaque{.m_material_id = 1u, .m_color_rgba = 0xff0000ffu};
            constexpr GridTerrainVisual liquid{
                .m_material_id = 2u,
                .m_color_rgba = 0x0000ffffu,
                .m_opacity = 0.5f,
                .m_surface_flags = kGridSurfaceParticleLiquid | kGridSurfaceOpticalBlend};
            constexpr GridTerrainVisual far_solid{.m_material_id = 3u, .m_color_rgba = 0x00ff00ffu};
            auto stage = opticsStage({opaque, liquid, far_solid});
            setOpticsParticles(
                stage,
                {opticsParticle(1u, 0.027, liquid.m_material_id), opticsParticle(2u, 0.10, opaque.m_material_id, 9.5)});

            constexpr std::array no_occluder{1.0f, 1.0f, 1.0f, 1.0f};
            constexpr std::array wall_color{0.0f, 1.0f, 0.0f, 1.0f};
            const auto render_layer = [&](const ParticleOpticsFixture::LayerProbe &probe, const float world_z) {
                std::array<float, 4u> occluder;
                occluder.fill(fixture.depthAt(world_z));
                const auto samples = fixture.render(stage, occluder, wall_color, true, false, &probe);
                PPR_TEST_ASSERT(samples[1u][0u] == occluder[0u]);
                return samples[0u];
            };

            // The seeded density crosses the left quarter-pixel, which also
            // has a blue liquid marker. Force both orders around an opaque
            // occluder while holding area and material fixed.
            constexpr float density = 0.215f;
            const ParticleOpticsFixture::LayerProbe near_body{0.15f, density};
            const ParticleOpticsFixture::LayerProbe far_body{0.65f, density};
            const auto open = fixture.render(stage, no_occluder, wall_color, true, false, &far_body)[0u];
            const auto marker = render_layer(far_body, 0.56f);
            const auto body = render_layer(near_body, 0.40f);
            PPR_TEST_ASSERT(marker[2u] > 0.01f and marker[0u] < 0.01f);
            PPR_TEST_ASSERT(body[0u] > 0.02f and body[2u] < 0.002f);
            PPR_TEST_ASSERT(std::abs(open[0u] - body[0u]) < 0.002f);
            PPR_TEST_ASSERT(open[2u] > 0.0f and open[2u] < marker[2u]);

            // A rejected body cannot reduce the visible marker's coverage,
            // either at the contour threshold or well above it.
            const auto no_body = render_layer({}, 0.56f);
            const auto tiny_body = render_layer({0.65f, 0.178711f}, 0.56f);
            for (const u32 channel: {2u, 3u}) {
                PPR_TEST_ASSERT(std::abs(no_body[channel] - marker[channel]) < 0.002f);
                PPR_TEST_ASSERT(std::abs(no_body[channel] - tiny_body[channel]) < 0.002f);
            }

            // Both labels fill the footprint. A near wall rejects the green share
            // while the red share survives, freeing part of the blue marker.
            constexpr ParticleOpticsFixture::LayerProbe mixed_body{0.15f, 0.6f, 0.65f};
            const auto open_mixed = fixture.render(stage, no_occluder, wall_color, true, false, &mixed_body)[0u];
            const auto clipped_mixed = render_layer(mixed_body, 0.56f);
            PPR_TEST_ASSERT(open_mixed[0u] > 0.02f and open_mixed[1u] > 0.02f and open_mixed[2u] < 0.002f);
            PPR_TEST_ASSERT(std::abs(clipped_mixed[0u] - open_mixed[0u]) < 0.002f);
            PPR_TEST_ASSERT(clipped_mixed[2u] > 0.1f * marker[2u] and clipped_mixed[2u] < 0.9f * marker[2u]);
        };

        PPR_UNIT_TEST (particle_optics_uses_authored_normals_without_moving_depth) {
            ParticleFieldFixture gpu{};
            PPR_DEFER {
                gpu.shutdown();
            };
            gpu.initialize();

            ParticleOpticsFixture fixture{gpu};
            PPR_DEFER {
                fixture.finishScene();
            };
            fixture.prepareScene();

            constexpr std::array clear_depth{1.0f, 1.0f, 1.0f, 1.0f};
            constexpr std::array unused{0.0f, 0.0f, 0.0f, 0.0f};
            constexpr std::array flat{std::byte{128}, std::byte{128}, std::byte{255}, std::byte{255}};
            constexpr std::array tilted{std::byte{255}, std::byte{128}, std::byte{138}, std::byte{255}};
            auto stage = opticsStage({GridTerrainVisual{
                .m_material_id = 1u, .m_color_rgba = 0xff0000ffu, .m_normal_texture_index = 0u, .m_roughness = 0.25f}});
            stage.m_terrain_images = {
                makeConstantRgbaMipFixture(4u, 4u, flat, 1u), makeConstantRgbaMipFixture(4u, 4u, tilted, 1u)};
            setOpticsParticles(stage, {opticsParticle(1u, 0.375, 1u)});

            const auto solid_flat = fixture.render(stage, clear_depth, unused);
            fixture.replaceCatalog();
            stage.m_terrain_visuals[0u].m_normal_texture_index = 1u;
            const auto solid_tilt = fixture.render(stage, clear_depth, unused);
            PPR_TEST_ASSERT(std::abs(solid_flat[0u][0u] - solid_tilt[0u][0u]) > 0.02f);
            PPR_TEST_ASSERT(solid_flat[1u] == solid_tilt[1u]);
            PPR_TEST_ASSERT(solid_flat[1u][0u] < fixture.depthAt(0.25f));

            fixture.replaceCatalog();
            stage.m_terrain_visuals[0u].m_surface_flags = kGridSurfaceParticleLiquid;
            const auto liquid_tilt = fixture.render(stage, clear_depth, unused);
            fixture.replaceCatalog();
            stage.m_terrain_visuals[0u].m_normal_texture_index = 0u;
            const auto liquid_flat = fixture.render(stage, clear_depth, unused);
            PPR_TEST_ASSERT(liquid_flat[0u][3u] == 0.0f and liquid_flat[0u][0u] > 0.5f);
            PPR_TEST_ASSERT(std::abs(liquid_flat[0u][0u] - liquid_tilt[0u][0u]) > 0.002f);
            PPR_TEST_ASSERT(liquid_flat[1u] == liquid_tilt[1u]);
        };
    }

} // namespace pP::tests::detail

namespace pP::tests {
    const UnitTest grid_pass = UnitTest::Named("grid_pass") / [](UnitTest::IRun &_) -> void {
        _.recurse({
            detail::GridTiles::grid_tile_payload_layout_matches_the_shader,
            detail::GridTiles::slab_blocks_merge_only_full_rectangles_and_horizontal_runs,
            detail::GridTiles::slab_incremental_words_and_padded_blocks_match_fresh_extraction,
            detail::GridTiles::grid_material_footprint_requires_positive_gradient_scales,
            detail::GridTiles::grid_render_tuning_accepts_off_and_rejects_invalid_values,
            detail::GridTiles::grid_material_validation_rejects_invalid_values,
            detail::GridTiles::grid_normal_flag_matches_the_admitted_texture,
            detail::GridTiles::grid_filtered_albedo_mean_accepts_full_and_truncated_chains,
            detail::GridTiles::grid_texture_slots_admit_their_formats_and_require_tight_layout,
            detail::GridTiles::grid_bc7_tail_means_distinguish_linear_arh_and_srgb_albedo,
            detail::GridTiles::grid_plan_converts_fine_bounds_to_metres,
            detail::GridTiles::grid_plan_culls_offscreen_tiles,
            detail::GridTiles::grid_dirty_upload_serves_quiescent_from_cache,
            detail::GridTiles::grid_cell_upload_rejects_invalid_requests_without_mutation,
            detail::GridTiles::grid_cell_upload_replaces_dirty_and_clean_requests_are_no_ops,
            detail::GridTiles::grid_clear_cache_preserves_staging_but_clear_tiles_does_not_invalidate_cache,
            detail::GridTiles::grid_tile_cache_capacity_clamps,
            detail::GridTiles::grid_staged_visual_accepts_a_translucent_particle_form,
            detail::GridTiles::grid_particle_rejection_preserves_the_retained_stage,
            detail::GridTiles::grid_moving_particles_allow_dense_chunks_and_closed_endpoints,
            detail::GridTiles::grid_particle_conic_quantisation_and_support_bound,
            detail::GridTiles::grid_particle_conic_pair_packing_round_trips_every_row,
            detail::GridTiles::grid_particle_conic_slot_sizing_matches_the_peer_review,
            detail::GridTiles::particle_field_publishes_nearest_sphere_depth_and_additive_same_label_chords,
            detail::GridTiles::particle_field_filters_a_depth_ramp_without_air_or_foreign_depth,
            detail::GridTiles::particle_marker_integral_is_continuous_as_body_coverage_appears,
            detail::GridTiles::particle_optics_refracts_only_artwork_and_absorbs_the_additive_view_chord,
            detail::GridTiles::particle_optics_respects_per_sample_scene_depth_and_gas_loses_a_coplanar_tie,
            detail::GridTiles::particle_optics_marker_only_film_reveals_bright_static_samples_when_it_moves,
            detail::GridTiles::particle_surface_budget_recovery_rebuilds_the_filtered_content,
            detail::GridTiles::particle_marker_selects_each_footprint_winner_from_published_rows,
            detail::GridTiles::particle_layer_tests_each_mixed_rim_piece_against_the_occluder,
            detail::GridTiles::particle_optics_uses_authored_normals_without_moving_depth,
        });
    };

    const UnitTest &grid_passTests() noexcept {
        return grid_pass;
    }
} // namespace pP::tests
