module;

#include "Colony.Elements.h"
#include "pP/Macros.h"

module game.colony.sim_packet;

import engine.core;
import engine.app;
import engine.sim;
import engine.asset;
import engine.image;
import game.colony.content;
import std;

namespace pP::colony {
    PPR_DEFINE_LOG_CATEGORY(SimPresentation, info, none)

    // ------------------------------------------------------------------
    // presentation capture
    // ------------------------------------------------------------------

    namespace {
        thread_local std::size_t g_copied_simulation_cells{};

        [[nodiscard]] std::error_code validateBoundaryMaterial_(const SimFramePacket &packet) {
            const u32 id = packet.boundaryMaterial();
            const bool known = std::ranges::find(packet.m_terrain_visuals, id, &GridTerrainVisual::m_material_id) !=
                               packet.m_terrain_visuals.end();
            const bool particle_only = std::ranges::find(packet.m_particle_material_ids, id) !=
                                       packet.m_particle_material_ids.end();

            if (not known or particle_only) {
                PPR_RETURN_ERROR_ON_FAIL(SimPresentation, std::errc::invalid_argument);
            }

            return {};
        }

        std::error_code captureCatalogPresentation_(
            SimFramePacket &packet, const ContentPresentation &presentation, const std::string_view profile_key,
            const u32 boundary_material, const u32 cells_per_metre, const double reference_thickness) {
            const hal::ProfileScope scope{"Game.SimPacket.Catalog"};

            PPR_RETURN_ERROR_ON_FAIL(
                SimPresentation,
                not presentation.catalog() or not presentation.catalog()->contentFingerprint() or cells_per_metre == 0u
                    ? std::make_error_code(std::errc::invalid_argument)
                    : std::error_code{});

            const auto &content = *presentation.catalog();
            packet.m_cell_size_m = 1.0f / static_cast<float>(cells_per_metre);
            packet.m_has_catalog = true;
            packet.m_boundary_material_id = boundary_material;
            packet.m_content_fingerprint = presentation.fingerprint();

            const auto textures = presentation.textures();
            for (const auto &texture: textures) {
                packet.m_terrain_images.push_back(texture.m_image);
            }

            const auto texture_index = [&](const std::string_view name,
                                           const image::ETextureRole required) -> Expected<u32> {
                const auto found = std::ranges::find_if(textures, [&](const ContentTexture &texture) {
                    return texture.m_path == name and texture.m_role == required;
                });
                PPR_RETURN_UNEXPECTED_ON_FAIL(
                    SimPresentation,
                    found != textures.end() ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
                return static_cast<u32>(found - textures.begin());
            };

            for (const MaterialDefinition &material: content.materials()) {
                if (material.m_numeric_id == 0u) {
                    continue;
                }

                const u8 coverage = content.staticCoverage(material.m_numeric_id);
                if (coverage != 1u and coverage != 2u) {
                    PPR_RETURN_ERROR_ON_FAIL(SimPresentation, std::errc::invalid_argument);
                }

                if (material.m_representation == EMaterialRepresentation::particle) {
                    packet.m_particle_material_ids.push_back(material.m_numeric_id);
                }

                GridTerrainVisual visual{};
                visual.m_material_id = material.m_numeric_id;
                visual.m_color_rgba = material.m_color_rgba;
                visual.m_texture_period_m = static_cast<float>(material.m_texture_period_m.value_or(1.0));
                visual.m_metallic = static_cast<float>(material.m_metallic);
                visual.m_roughness = static_cast<float>(material.m_roughness);
                visual.m_opacity = 1.0f;
                for (u32 c = 0u; c < 3u; ++c) {
                    visual.m_emissive_rgb[c] = static_cast<float>(material.m_emissive_rgb[c]);
                }
                visual.m_emissive_strength = static_cast<float>(material.m_emissive_strength);
                if (material.m_transport) {
                    const auto &transport = *material.m_transport;
                    PPR_RETURN_ERROR_ON_FAIL(
                        SimPresentation, transport.m_contract_version == kMaterialTransportContractVersion and
                                                 (transport.m_model == EMaterialOpticalModel::vacuum or
                                                     transport.m_model == EMaterialOpticalModel::opaque or
                                                     transport.m_model == EMaterialOpticalModel::absorbing)
                                             ? std::error_code{}
                                             : std::make_error_code(std::errc::invalid_argument));

                    visual.m_transport_model = transport.m_model == EMaterialOpticalModel::vacuum
                                                   ? kGridTransportVacuumV1
                                               : transport.m_model == EMaterialOpticalModel::opaque
                                                   ? kGridTransportOpaqueV1
                                                   : kGridTransportAbsorbingV1;
                    visual.m_sigma_per_m[0] = static_cast<float>(transport.m_sigma_r_per_m);
                    visual.m_sigma_per_m[1] = static_cast<float>(transport.m_sigma_g_per_m);
                    visual.m_sigma_per_m[2] = static_cast<float>(transport.m_sigma_b_per_m);
                }

                visual.m_ior = static_cast<float>(material.m_ior);
                visual.m_normal_scale = static_cast<float>(material.m_normal_scale);
                visual.m_refraction_depth_m = static_cast<float>(material.m_refraction_depth_m);
                const bool optical = coverage == 2u;
                visual.m_surface_flags = (optical ? kGridSurfaceOpticalBlend : 0u) |
                                         (material.m_texture_sampling == EMaterialTextureSampling::repeat
                                                 ? kGridSurfaceTextureRepeat
                                                 : 0u);
                // Terrain can become particles after digging while retaining its
                // element ID. Presentation follows physical phase, not storage role.
                if (material.m_phase == EMaterialPhase::solid) {
                    visual.m_surface_flags |= kGridSurfaceParticleSolid;
                } else if (material.m_phase == EMaterialPhase::liquid) {
                    visual.m_surface_flags |= kGridSurfaceParticleLiquid;
                }

                // A diggable terrain material keeps its opaque terrain optics
                // and publishes a separate translucent form for the particle it
                // becomes after digging. The flag authorizes the substitution;
                // particle-representation materials already carry their own form.
                if (material.m_particle_optics) {
                    const auto &optics = *material.m_particle_optics;
                    visual.m_surface_flags |= kGridSurfaceParticleForm;
                    visual.m_particle_opacity = static_cast<float>(optics.m_opacity);
                    visual.m_particle_sigma_per_m[0] = static_cast<float>(optics.m_sigma_r_per_m);
                    visual.m_particle_sigma_per_m[1] = static_cast<float>(optics.m_sigma_g_per_m);
                    visual.m_particle_sigma_per_m[2] = static_cast<float>(optics.m_sigma_b_per_m);
                }

                if (material.m_albedo_texture) {
                    const auto index = texture_index(*material.m_albedo_texture, image::ETextureRole::colour);
                    PPR_RETURN_ERROR_ON_FAIL(SimPresentation, index);
                    visual.m_texture_index = *index;
                }

                if (material.m_normal_texture) {
                    const auto index = texture_index(*material.m_normal_texture, image::ETextureRole::normal);
                    PPR_RETURN_ERROR_ON_FAIL(SimPresentation, index);
                    visual.m_normal_texture_index = *index;
                    if (textures[*index].m_image.m_format == image::ENativeImageFormat::bc5_linear) {
                        visual.m_surface_flags |= kGridSurfaceOctNormal;
                    }
                }

                if (material.m_surface_texture) {
                    const auto index = texture_index(*material.m_surface_texture, image::ETextureRole::surface);
                    PPR_RETURN_ERROR_ON_FAIL(SimPresentation, index);
                    visual.m_surface_texture_index = *index;
                }
                visual.m_height_scale_m = static_cast<float>(material.m_height_scale_m);

                const bool palette_optical = (visual.m_surface_flags & kGridSurfaceOpticalBlend) != 0u;
                if (visual.m_material_id != material.m_numeric_id or palette_optical != optical) {
                    PPR_RETURN_ERROR_ON_FAIL(SimPresentation, std::errc::invalid_argument);
                }

                PPR_RETURN_ERROR_ON_FAIL(SimPresentation, validateGridMaterialOptics(visual));
                PPR_RETURN_ERROR_ON_FAIL(SimPresentation, validateGridMaterialSurface(visual, packet.m_terrain_images));
                packet.m_terrain_visuals.push_back(visual);
            }

            PPR_RETURN_ERROR_ON_FAIL(SimPresentation, validateBoundaryMaterial_(packet));

            packet.m_reference_thickness_m = static_cast<float>(reference_thickness);
            const auto *const profile = content.findWorld(profile_key);
            PPR_RETURN_ERROR_ON_FAIL(
                SimPresentation, not profile ? std::make_error_code(std::errc::invalid_argument) : std::error_code{});
            const auto stack = std::ranges::find(
                content.backgrounds(), profile->m_background_stack, &BackgroundStackDefinition::m_key);
            PPR_RETURN_ERROR_ON_FAIL(
                SimPresentation, stack == content.backgrounds().end()
                                     ? std::make_error_code(std::errc::invalid_argument)
                                     : std::error_code{});

            packet.m_has_background = true;
            for (const auto &layer: stack->m_layers) {
                auto &target = packet.m_background_layers[layer.m_order];
                target.m_order = layer.m_order;
                target.m_color_rgba = layer.m_color_rgba;
                target.m_repeat_period_m = static_cast<float>(layer.m_repeat_period_m);
                target.m_parallax_factor = static_cast<float>(layer.m_parallax_factor);

                const auto index = texture_index(layer.m_texture, image::ETextureRole::colour);
                PPR_RETURN_ERROR_ON_FAIL(SimPresentation, index);
                target.m_texture_index = *index;
            }

            return {};
        }

        std::error_code capturePresentation_(
            SimFramePacket &packet, const ColonyDriver &driver,
            ParticlePresentationCache *const particle_cache = nullptr,
            const std::optional<std::span<const GridParticleBatch>> seeds = std::nullopt) {
            const hal::ProfileScope scope{"Game.SimPacket.Presentation"};

            const auto boundary = driver.captureBoundary();
            PPR_RETURN_ERROR_ON_FAIL(SimPresentation, boundary);
            packet.m_world_boundary = *boundary;

            packet.m_initial_matter_valid = driver.initialMatterBaselineValid();
            packet.m_cell_size_m = 1.0f / static_cast<float>(driver.cellsPerMetre());
            const ContentCatalog *const catalog = driver.contentCatalog();
            if (catalog == nullptr) {
                return {};
            }

            const auto *world = driver.preparedWorld();
            PPR_RETURN_ERROR_ON_FAIL(
                SimPresentation,
                not world or
                        not world->presentation() or
                        world->presentation()->catalog().get() != catalog or
                        world->presentation()->generation() != asset::RequestGeneration{driver.worldGeneration()}
                    ? std::make_error_code(std::errc::invalid_argument)
                    : std::error_code{});

            PPR_RETURN_ERROR_ON_FAIL(
                SimPresentation, captureCatalogPresentation_(
                                     packet, *world->presentation(), driver.profileKey(), driver.boundaryMaterial(),
                                     driver.cellsPerMetre(), driver.referenceThicknessMetres()));

            if (world->lightingShowcase()) {
                const auto *const lamp = catalog->findMaterial("showcase_amber_lamp");
                PPR_RETURN_ERROR_ON_FAIL(
                    SimPresentation, lamp ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

                const auto visual = std::ranges::find(
                    packet.m_terrain_visuals, u32(lamp->m_numeric_id), &GridTerrainVisual::m_material_id);
                PPR_RETURN_ERROR_ON_FAIL(
                    SimPresentation, visual != packet.m_terrain_visuals.end()
                                         ? std::error_code{}
                                         : std::make_error_code(std::errc::invalid_argument));

                visual->m_emissive_strength = driver.serviceLampEnabled()
                                                  ? static_cast<float>(lamp->m_emissive_strength)
                                                  : 0.0f;
            }

            ParticlePresentationCache temporary;
            auto &cache = particle_cache ? *particle_cache : temporary;
            packet.m_gpu_particles = driver.particleView();
            const auto presentation = classifyParticlePresentation(
                packet.m_gpu_particles.has_value(), packet.m_gpu_particles and packet.m_gpu_particles->current(),
                driver.matterAttached());
            // Matter attached with no view at all is the only hard failure here:
            // a broken source, not the transient a dig publishes (finding D12).
            PPR_RETURN_ERROR_ON_FAIL(
                SimPresentation,
                presentation ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));
            packet.m_particle_presentation = *presentation;
            if (*presentation == EParticlePresentation::held) {
                // A committed view whose live epoch moved on is alive but not
                // owned, so the packet drops it (finding D11). No buffers travel
                // in this state and the renderer presents its retained pack.
                packet.m_gpu_particles.reset();
            } else if (*presentation == EParticlePresentation::seeds) {
                // Only a pre-runtime CPU owner may provide initial admission
                // seeds. An attached source must never become a CPU fallback.
                if (seeds) {
                    packet.m_particle_batches.assign(seeds->begin(), seeds->end());
                } else {
                    auto particles = cache.capture(driver);
                    PPR_RETURN_ERROR_ON_FAIL(SimPresentation, particles);
                    packet.m_particle_batches = std::move(*particles);
                }
            }

            return {};
        }

        [[nodiscard]] std::error_code validatePresentation_(const SimFramePacket &packet) {
            PPR_RETURN_ERROR_ON_FAIL(
                SimPresentation, (packet.m_cell_size_m == 1.0f or packet.m_cell_size_m == 1.0f / 3.0f)
                                     ? std::error_code{}
                                     : std::make_error_code(std::errc::invalid_argument));

            // Publication-state invariants (plan §3): `held` carries no payload at
            // all and `current` always carries its view. Anything else could only
            // hand a superseded epoch to a layer below (finding D11).
            const bool payload_matches_state =
                (packet.m_particle_presentation != EParticlePresentation::held or
                    (not packet.m_gpu_particles and packet.m_particle_batches.empty())) and
                (packet.m_particle_presentation != EParticlePresentation::current or packet.m_gpu_particles);
            PPR_RETURN_ERROR_ON_FAIL(
                SimPresentation,
                payload_matches_state ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

            if (not packet.m_has_catalog) {
                PPR_RETURN_ERROR_ON_FAIL(
                    SimPresentation, packet.m_terrain_visuals.empty() and
                                             packet.m_terrain_images.empty() and
                                             packet.m_content_fingerprint == 0u
                                         ? std::error_code{}
                                         : std::make_error_code(std::errc::invalid_argument));
                return {};
            }

            PPR_RETURN_ERROR_ON_FAIL(
                SimPresentation, packet.m_terrain_visuals.size() <= kMaxContentMaterials
                                     ? std::error_code{}
                                     : std::make_error_code(std::errc::invalid_argument));

            for (std::size_t index = 0u; index < packet.m_terrain_visuals.size(); ++index) {
                const auto &visual = packet.m_terrain_visuals[index];
                PPR_RETURN_ERROR_ON_FAIL(SimPresentation, validateGridMaterialOptics(visual));
                PPR_RETURN_ERROR_ON_FAIL(SimPresentation, validateGridMaterialSurface(visual, packet.m_terrain_images));


                PPR_RETURN_ERROR_ON_FAIL(
                    SimPresentation, visual.m_material_id > 0u and
                                             visual.m_material_id < 0xffffu and
                                             std::isfinite(visual.m_texture_period_m) and
                                             visual.m_texture_period_m >= 4096.0f / (std::numeric_limits<float>::max)()
                                         ? std::error_code{}
                                         : std::make_error_code(std::errc::invalid_argument));
                PPR_RETURN_ERROR_ON_FAIL(
                    SimPresentation, (visual.m_texture_index == 0xffffffffu or
                                         visual.m_texture_index < packet.m_terrain_images.size()) and
                                             (visual.m_normal_texture_index == 0xffffffffu or
                                                 visual.m_normal_texture_index < packet.m_terrain_images.size())
                                         ? std::error_code{}
                                         : std::make_error_code(std::errc::invalid_argument));

                if (visual.m_surface_texture_index != 0xffffffffu and
                    (visual.m_surface_flags & kGridSurfaceParticleLiquid) == 0u) {
                    PPR_RETURN_ERROR_ON_FAIL(
                        SimPresentation, std::ranges::find(packet.m_particle_material_ids, visual.m_material_id) ==
                                                 packet.m_particle_material_ids.end()
                                             ? std::error_code{}
                                             : std::make_error_code(std::errc::invalid_argument));
                }

                for (std::size_t previous = 0u; previous < index; ++previous) {
                    PPR_RETURN_ERROR_ON_FAIL(
                        SimPresentation, packet.m_terrain_visuals[previous].m_material_id != visual.m_material_id
                                             ? std::error_code{}
                                             : std::make_error_code(std::errc::invalid_argument));
                }
            }

            PPR_RETURN_ERROR_ON_FAIL(SimPresentation, validateBoundaryMaterial_(packet));
            return {};
        }
        [[nodiscard]] GridTileRange tileRange(const sim::ChunkPos pos) noexcept {
            const i32 min_x = static_cast<i32>(pos.m_x * sim::kChunkEdge);
            const i32 min_y = static_cast<i32>(pos.m_y * sim::kChunkEdge);
            return {min_x, min_y, min_x + static_cast<i32>(sim::kChunkEdge), min_y + static_cast<i32>(sim::kChunkEdge)};
        }

        [[nodiscard]] bool containsChunk(const Array<sim::ChunkPos> &chunks, const sim::ChunkPos pos) noexcept {
            for (const sim::ChunkPos chunk: chunks) {
                if (chunk == pos) {
                    return true;
                }
            }
            return false;
        }

        [[nodiscard]] const Array<sim::Cell> *findCells(
            const Array<SimChunkCells> &payloads, const sim::ChunkPos pos) noexcept {
            for (const SimChunkCells &payload: payloads) {
                if (payload.m_pos == pos) {
                    return &payload.m_cells;
                }
            }
            return nullptr;
        }

        // Prepared worlds retain catalog IDs, including vacuum zero. Explicit
        // numeric fixtures retain the translator's transparent sentinel.
        [[nodiscard]] std::error_code convertCells(
            const std::span<const sim::Cell> cells, const SimFramePacket &packet, Array<u16> &scratch,
            Array<u32> &words) {
            std::bitset<65536u> terrain_ids{};

            if (packet.m_has_catalog) {
                for (const GridTerrainVisual &visual: packet.m_terrain_visuals) {
                    if (std::ranges::find(packet.m_particle_material_ids, visual.m_material_id) ==
                        packet.m_particle_material_ids.end()) {
                        terrain_ids.set(visual.m_material_id);
                    }
                }
            }

            scratch.resize(sim::kCellsPerChunk);
            words.resize(sim::kCellsPerChunk);

            for (std::size_t cell = 0u; cell < sim::kCellsPerChunk; ++cell) {
                const u16 element = cells[cell].m_element;
                if (element != kElementVacuum) {
                    const bool known = packet.m_has_catalog ? terrain_ids.test(element) : element <= kElementVent;
                    PPR_RETURN_ERROR_ON_FAIL(
                        SimPresentation, known ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
                }
                scratch[cell] = not packet.m_has_catalog and element == kElementVacuum ? u16{0xffffu} : element;
                const u16 material = not packet.m_has_catalog and element == kElementVacuum ? u16{0u} : element;
                const auto packed = lighting::packCell(material, static_cast<double>(cells[cell].m_temperature));
                PPR_RETURN_ERROR_ON_FAIL(SimPresentation, packed);
                words[cell] = *packed;
            }
            return {};
        }
    }

    // ------------------------------------------------------------------
    // packet assembly
    // ------------------------------------------------------------------

    std::size_t copiedSimulationCells() noexcept {
        return g_copied_simulation_cells;
    }

    Expected<SimFramePacket> captureCatalogPresentation(
        const ContentPresentation &presentation, const std::string_view profile, const u32 boundary_material,
        const u32 cells_per_metre, const double reference_thickness) {
        SimFramePacket packet{};
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            SimPresentation,
            captureCatalogPresentation_(
                packet, presentation, profile, boundary_material, cells_per_metre, reference_thickness));
        return packet;
    }
    Expected<Array<GridParticleBatch>> ParticlePresentationCache::capture(const ColonyDriver &driver) {
        if (m_generation != driver.worldGeneration()) {
            m_chunks = {};
            m_generation = driver.worldGeneration();
        }

        std::array<std::shared_ptr<const Array<sim::MatterParticle>>, sim::kChunkCount> sources{};
        const auto snapshot = driver.captureParticles();
        PPR_RETURN_UNEXPECTED_ON_FAIL(SimPresentation, snapshot);

        for (const auto &batch: snapshot->m_chunks) {
            sources[sim::chunkIndexOf(batch.m_position)] = batch.m_particles;
        }

        Array<GridParticleBatch> result;

        for (u32 index = 0u; index < sim::kChunkCount; ++index) {
            auto &entry = m_chunks[index];
            if (entry.m_source != sources[index]) {
                Array<GridParticleInstance> particles;
                if (sources[index]) {
                    particles.reserve(sources[index]->size());
                    for (const auto &particle: *sources[index]) {
                        particles.push_back(
                            {particle.m_id, particle.m_x_m, particle.m_y_m, particle.m_volume_m3, particle.m_mass_kg,
                                particle.m_temperature_k, particle.m_material});
                    }
                }
                entry.m_target = std::make_shared<const Array<GridParticleInstance>>(std::move(particles));
                entry.m_source = sources[index];
            }
            if (entry.m_target) {
                result.push_back({index, entry.m_target});
            }
        }
        return result;
    }

    static std::error_code captureFrame_(
        SimFramePacket &packet, const u64 frame_id, const ColonyDriver &driver, const bool full_refresh,
        ParticlePresentationCache *const particles, const ETerrainPresentation terrain,
        const std::optional<std::span<const GridParticleBatch>> seeds = std::nullopt) {
        PPR_RETURN_ERROR_ON_FAIL(SimPresentation, capturePresentation_(packet, driver, particles, seeds));

        packet.m_frame_id = frame_id;
        packet.m_seed = driver.seed();
        packet.m_world_generation = driver.worldGeneration();
        packet.m_tick = driver.tickCount();
        packet.m_dig_total = driver.digTotal();
        packet.m_agent_count = static_cast<u32>(driver.agentSummaries().size());
        packet.m_path_counts = driver.pathCounts();
        packet.m_errands = driver.errandCount();
        packet.m_full_refresh = full_refresh;
        packet.m_world_edge = driver.grid().edge();
        packet.m_terrain_presentation = packet.m_world_boundary ? terrain : ETerrainPresentation::tiles;

        for (const ColonyDriver::DirtyChunk &row: driver.presentEditsCapture()) {
            packet.m_present_chunks.push_back(row.m_pos);
            packet.m_present_revisions.push_back(row.m_revision);
        }

        if (packet.m_terrain_presentation == ETerrainPresentation::tiles) {
            const auto &grid = driver.grid();
            for (u32 y = 0u; y < grid.chunksPerEdge(); ++y) {
                for (u32 x = 0u; x < grid.chunksPerEdge(); ++x) {
                    if (const sim::ChunkPos pos{x, y}; grid.contains(pos) and grid.isResident(pos)) {
                        packet.m_resident_chunks.push_back(pos);
                    }
                }
            }
        }

        return {};
    }

    Expected<SimFramePacket> makeSimFramePacket(
        const u64 frame_id, const ColonyDriver &driver, const bool full_refresh,
        ParticlePresentationCache *const particles, const ETerrainPresentation terrain) {
        SimFramePacket packet{};
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            SimPresentation, captureFrame_(packet, frame_id, driver, full_refresh, particles, terrain));

        if (packet.m_terrain_presentation == ETerrainPresentation::slab) {
            packet.m_slab = driver.captureSlab(*packet.m_world_boundary, false);
            return packet;
        }

        const sim::ChunkGrid &grid = driver.grid();
        for (const sim::ChunkPos pos: packet.m_resident_chunks) {
            if (not full_refresh and not containsChunk(packet.m_present_chunks, pos)) {
                continue;
            }
            const auto cells = grid.residentCells(pos);
            if (not cells or cells->size() != sim::kCellsPerChunk) [[unlikely]] {
                continue;
            }

            SimChunkCells payload{};
            payload.m_pos = pos;
            payload.m_cells.assign(cells->begin(), cells->end());
            g_copied_simulation_cells += cells->size();
            packet.m_chunk_cells.push_back(std::move(payload));
        }

        return packet;
    }

    bool isSimPacketCoherent(const SimFramePacket &packet, const std::optional<WorldBoundary> live_boundary) noexcept {
        return live_boundary and live_boundary->isBound() and packet.m_world_boundary == live_boundary;
    }

    static Expected<SimFramePacket> captureInitialBatch_(
        const u64 frame_id, const ColonyDriver &driver, const u32 first_chunk, const u32 chunk_count,
        ParticlePresentationCache *const particles, const bool copy_cells) {
        if (chunk_count == 0u or
            chunk_count > kInitialPresentationBatchChunks or
            first_chunk >= driver.grid().chunkCount() or
            chunk_count > driver.grid().chunkCount() - first_chunk) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(SimPresentation, std::errc::invalid_argument);
        }
        SimFramePacket packet{};
        PPR_RETURN_UNEXPECTED_ON_FAIL(SimPresentation, capturePresentation_(packet, driver, particles));

        packet.m_frame_id = frame_id;
        packet.m_seed = driver.seed();
        packet.m_world_generation = driver.worldGeneration();
        packet.m_tick = driver.tickCount();
        packet.m_agent_count = static_cast<u32>(driver.agentSummaries().size());
        packet.m_world_edge = driver.grid().edge();

        const auto dirty = driver.presentEditsCapture();
        const auto &grid = driver.grid();
        const u32 end = first_chunk + chunk_count;

        for (u32 index = 0u; index < end; ++index) {
            const sim::ChunkPos pos{index % grid.chunksPerEdge(), index / grid.chunksPerEdge()};
            if (not grid.contains(pos) or not grid.isResident(pos)) {
                continue;
            }
            packet.m_resident_chunks.push_back(pos);
            if (index < first_chunk) {
                continue;
            }
            const auto cells = grid.residentCells(pos);
            if (not cells or cells->size() != sim::kCellsPerChunk) {
                PPR_RETURN_UNEXPECTED_ON_FAIL(SimPresentation, std::errc::state_not_recoverable);
            }
            u64 revision{};
            for (const auto &row: dirty) {
                if (row.m_pos == pos) {
                    revision = row.m_revision;
                    break;
                }
            }
            packet.m_present_chunks.push_back(pos);
            packet.m_present_revisions.push_back(revision);
            if (copy_cells) {
                SimChunkCells payload{.m_pos = pos};
                payload.m_cells.assign(cells->begin(), cells->end());
                g_copied_simulation_cells += cells->size();
                packet.m_chunk_cells.push_back(std::move(payload));
            }
        }
        return packet;
    }

    Expected<SimFramePacket> makeInitialPresentationBatch(
        const u64 frame_id, const ColonyDriver &driver, const u32 first_chunk, const u32 chunk_count,
        ParticlePresentationCache *const particles) {
        return captureInitialBatch_(frame_id, driver, first_chunk, chunk_count, particles, true);
    }

    static std::error_code buildGridStagedFrame_(
        const SimFramePacket &packet, GridStagedFrame &stage, const sim::ChunkGrid *source_grid);

    Expected<GridStagedFrame> captureWorldPresentation(
        const ColonyDriver &driver, const IContext *const context, const ETerrainPresentation terrain) {
        SimFramePacket presentation{};
        PPR_RETURN_UNEXPECTED_ON_FAIL(SimPresentation, capturePresentation_(presentation, driver));
        PPR_RETURN_UNEXPECTED_ON_FAIL(SimPresentation, validatePresentation_(presentation));

        const auto dirty = driver.presentEditsCapture();
        const auto &grid = driver.grid();

        GridStagedFrame stage{};
        stage.m_ack_seed = driver.worldGeneration();
        stage.m_full_refresh = true;
        stage.m_world_edge = grid.edge();
        if (presentation.m_world_boundary) {
            stage.m_offer = WorldOffer::live(*presentation.m_world_boundary);
        }

        if (terrain == ETerrainPresentation::slab and presentation.m_world_boundary) {
            if (context != nullptr) {
                PPR_RETURN_UNEXPECTED_ON_FAIL(SimPresentation, context->error());
            }

            stage.m_slab = driver.captureSlab(*presentation.m_world_boundary, true);
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                SimPresentation,
                stage.m_slab ? std::error_code{} : std::make_error_code(std::errc::state_not_recoverable));
            for (const auto &row: dirty) {
                stage.m_ack_chunk_ids.push_back(sim::chunkIndexOf(row.m_pos));
                stage.m_ack_revisions.push_back(row.m_revision);
            }
        }

        for (u32 index = 0u; not stage.m_slab and index < sim::kChunkCount; ++index) {
            if (context != nullptr) {
                PPR_RETURN_UNEXPECTED_ON_FAIL(SimPresentation, context->error());
            }
            const sim::ChunkPos pos{index % sim::kChunksPerEdge, index / sim::kChunksPerEdge};
            if (not grid.contains(pos) or not grid.isResident(pos)) {
                continue;
            }

            const auto cells = grid.residentCells(pos);
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                SimPresentation, cells and cells->size() == sim::kCellsPerChunk
                                     ? std::error_code{}
                                     : std::make_error_code(std::errc::state_not_recoverable));
            const auto range = tileRange(pos);
            stage.m_tiles.push_back(GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = range, .m_chunk_id = index});
            GridStagedUpload upload{};
            upload.m_chunk_id = index;
            upload.m_payload.m_rect[0] = static_cast<float>(range.m_min_x);
            upload.m_payload.m_rect[1] = static_cast<float>(range.m_min_y);
            upload.m_payload.m_rect[2] = static_cast<float>(range.m_max_x);
            upload.m_payload.m_rect[3] = static_cast<float>(range.m_max_y);
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                SimPresentation, convertCells(*cells, presentation, upload.m_cell_materials, upload.m_cell_words));
            stage.m_uploads.push_back(std::move(upload));
            for (const auto &row: dirty) {
                if (row.m_pos == pos) {
                    stage.m_ack_chunk_ids.push_back(index);
                    stage.m_ack_revisions.push_back(row.m_revision);
                    break;
                }
            }
        }

        if (context != nullptr) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(SimPresentation, context->error());
        }

        stage.m_cell_size_m = presentation.m_cell_size_m;
        stage.m_has_catalog = presentation.m_has_catalog;
        stage.m_initial_matter_valid = presentation.m_initial_matter_valid;
        stage.m_boundary_material_id = presentation.boundaryMaterial();
        stage.m_content_fingerprint = presentation.m_content_fingerprint;
        stage.m_terrain_visuals = std::move(presentation.m_terrain_visuals);
        stage.m_terrain_images = std::move(presentation.m_terrain_images);
        stage.m_reference_thickness_m = presentation.m_reference_thickness_m;
        stage.m_has_background = presentation.m_has_background;
        stage.m_background_layers = presentation.m_background_layers;
        stage.m_particle_batches = presentation.m_particle_batches;
        stage.m_gpu_particles = presentation.m_gpu_particles;
        stage.m_particle_presentation = presentation.m_particle_presentation;

        return stage;
    }

    GridStagedFrame makeWorldCandidateHeader(const GridStagedFrame &source, const GridWorldIdentity &identity) {
        GridStagedFrame header{};
        header.m_cell_size_m = source.m_cell_size_m;
        header.m_world_edge = source.m_world_edge;
        header.m_has_catalog = source.m_has_catalog;
        header.m_boundary_material_id = source.m_boundary_material_id;
        header.m_content_fingerprint = source.m_content_fingerprint;
        header.m_terrain_visuals = source.m_terrain_visuals;
        header.m_terrain_images = source.m_terrain_images;
        header.m_reference_thickness_m = source.m_reference_thickness_m;
        header.m_has_background = source.m_has_background;
        header.m_background_layers = source.m_background_layers;

        header.m_particle_batches = source.m_particle_batches;
        header.m_gpu_particles = source.m_gpu_particles;
        if (header.m_gpu_particles) {
            header.m_gpu_particles->m_world = identity;
        }

        header.m_tiles = source.m_tiles;
        header.m_slab = source.m_slab;
        header.m_ack_seed = source.m_ack_seed;
        header.m_offer = source.m_offer;
        header.m_diagnostic_mode = source.m_diagnostic_mode;
        header.m_diagnostic_revision = source.m_diagnostic_revision;
        header.m_diagnostic_palette = source.m_diagnostic_palette;
        header.m_initial_matter_valid = source.m_initial_matter_valid;
        return header;
    }

    // ------------------------------------------------------------------
    // initial presentation
    // ------------------------------------------------------------------

    u32 InitialPresentation::completedChunks() const noexcept {
        return m_next_chunk;
    }

    Expected<GridStagedFrame> InitialPresentation::stage(const u64 frame_id, const ColonyDriver &driver) {
        if (m_next_chunk == 0u and not m_frame) {
            m_chunk_count = driver.grid().chunkCount();
        }

        if (m_chunk_count != driver.grid().chunkCount()) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(SimPresentation, std::errc::invalid_argument);
        }

        GridStagedFrame stage{};
        SimFramePacket presentation{};
        PPR_RETURN_UNEXPECTED_ON_FAIL(SimPresentation, capturePresentation_(presentation, driver, &m_particle_cache));
        presentation.m_world_edge = driver.grid().edge();

        if (presentation.m_world_boundary) {
            if (m_frame or m_next_chunk == m_chunk_count) {
                stage.m_offer = WorldOffer::live(*presentation.m_world_boundary);
                stage.m_retain_content = true;
                return stage;
            }

            auto initial = captureWorldPresentation(driver);
            PPR_RETURN_UNEXPECTED_ON_FAIL(SimPresentation, initial);
            m_frame = frame_id;
            m_inflight_chunks = m_chunk_count;
            return initial;
        }

        stage.m_cell_size_m = presentation.m_cell_size_m;
        stage.m_world_edge = presentation.m_world_edge;
        stage.m_has_catalog = presentation.m_has_catalog;
        stage.m_initial_matter_valid = presentation.m_initial_matter_valid;
        stage.m_boundary_material_id = presentation.boundaryMaterial();
        stage.m_content_fingerprint = presentation.m_content_fingerprint;
        stage.m_terrain_visuals = std::move(presentation.m_terrain_visuals);
        stage.m_terrain_images = std::move(presentation.m_terrain_images);
        stage.m_reference_thickness_m = presentation.m_reference_thickness_m;
        stage.m_has_background = presentation.m_has_background;
        stage.m_background_layers = presentation.m_background_layers;
        stage.m_particle_batches = presentation.m_particle_batches;
        stage.m_gpu_particles = presentation.m_gpu_particles;
        stage.m_particle_presentation = presentation.m_particle_presentation;

        if (m_frame or m_next_chunk == m_chunk_count) {
            stage.m_tiles = m_visible;
            return stage;
        }

        const u32 count = std::min(kInitialPresentationBatchChunks, m_chunk_count - m_next_chunk);
        auto packet = captureInitialBatch_(frame_id, driver, m_next_chunk, count, &m_particle_cache, false);
        PPR_RETURN_UNEXPECTED_ON_FAIL(SimPresentation, packet);
        PPR_RETURN_UNEXPECTED_ON_FAIL(SimPresentation, buildGridStagedFrame_(*packet, stage, &driver.grid()));

        stage.m_reset_caches = m_next_chunk == 0u and not m_reset_applied;
        m_pending = stage.m_tiles;
        for (auto &tile: m_pending) {
            tile.m_dirty_mask = 0u;
        }
        m_frame = frame_id;
        m_inflight_chunks = count;
        return stage;
    }

    bool InitialPresentation::consume(const RenderFrameResult &result, const u64 world_generation) {
        if (m_frame != result.m_frame_id or result.m_grid_ack_seed != world_generation) {
            return false;
        }
        m_frame.reset();
        if (result.m_grid_staging_applied and result.m_grid_reset_caches) {
            m_reset_applied = true;
        }
        if (not result.m_presented or not result.m_grid_stage_applied or result.m_error or result.m_dropped) {
            return false;
        }
        m_visible = std::move(m_pending);
        m_next_chunk = std::min(m_next_chunk + m_inflight_chunks, m_chunk_count);
        return m_next_chunk == m_chunk_count;
    }

    // ------------------------------------------------------------------
    // grid staging
    // ------------------------------------------------------------------

    static std::error_code buildGridStagedFrame_(
        const SimFramePacket &packet, GridStagedFrame &stage, const sim::ChunkGrid *const source_grid) {
        if (const std::error_code error = validatePresentation_(packet)) {
            stage = {};
            PPR_RETURN_ERROR_ON_FAIL(SimPresentation, error);
        }

        stage.m_cell_size_m = packet.m_cell_size_m;
        stage.m_world_edge = packet.m_world_edge;
        if (packet.m_world_boundary) {
            stage.m_offer = WorldOffer::live(*packet.m_world_boundary);
        }
        stage.m_has_catalog = packet.m_has_catalog;
        stage.m_initial_matter_valid = packet.m_initial_matter_valid;
        stage.m_boundary_material_id = packet.boundaryMaterial();
        stage.m_content_fingerprint = packet.m_content_fingerprint;
        stage.m_terrain_visuals = packet.m_terrain_visuals;
        stage.m_terrain_images = packet.m_terrain_images;
        stage.m_reference_thickness_m = packet.m_reference_thickness_m;
        stage.m_has_background = packet.m_has_background;
        stage.m_background_layers = packet.m_background_layers;
        stage.m_particle_batches = packet.m_particle_batches;
        stage.m_gpu_particles = packet.m_gpu_particles;
        stage.m_particle_presentation = packet.m_particle_presentation;

        // Owned payload only: no driver ack, no translator contact, and no
        // pass mutation happen on the client. The pass-side contact runs
        // on the pass's owner lane via GridPass::applyStagedFrame.
        // The consumption-ack manifest rides inside the owned stage: the
        // lane only round-trips it into the RenderFrameResult, and the
        // derived owner consumes it at settlement. Derived from the owned
        // packet only — never the live driver state.
        stage.m_full_refresh = packet.m_full_refresh;
        stage.m_ack_seed = packet.m_world_generation;
        if (packet.m_present_chunks.size() != packet.m_present_revisions.size()) [[unlikely]] {
            stage.m_ack_chunk_ids.clear();
            stage.m_ack_revisions.clear();
            return std::make_error_code(std::errc::invalid_argument);
        }
        stage.m_ack_chunk_ids.clear();
        stage.m_ack_chunk_ids.reserve(packet.m_present_chunks.size());
        stage.m_ack_revisions.clear();
        stage.m_ack_revisions.reserve(packet.m_present_revisions.size());
        for (u64 i = 0u; i < packet.m_present_chunks.size(); ++i) {
            stage.m_ack_chunk_ids.push_back(sim::chunkIndexOf(packet.m_present_chunks[i]));
            stage.m_ack_revisions.push_back(packet.m_present_revisions[i]);
        }

        stage.m_slab = packet.m_slab;
        stage.m_tiles.clear();
        if (source_grid) {
            stage.m_live_upload_count = 0u;
        } else {
            stage.m_live_upload_count.reset();
            stage.m_uploads.clear();
        }
        if (packet.m_terrain_presentation == ETerrainPresentation::slab) {
            return {};
        }

        // Stage exactly the capture-time residency. Dirty marks come from
        // the packet (or the full-refresh flag), never from translator or
        // live state, so post-capture mutation cannot alter the frame.
        stage.m_tiles.reserve(packet.m_resident_chunks.size());
        for (const sim::ChunkPos pos: packet.m_resident_chunks) {
            const bool dirty = packet.m_full_refresh or containsChunk(packet.m_present_chunks, pos);
            stage.m_tiles.push_back(
                GridTileSubmission{
                    .m_dirty_mask = dirty ? 1u : 0u,
                    .m_tile_range = tileRange(pos),
                    .m_chunk_id = sim::chunkIndexOf(pos),
                    .m_material_id = 0u,
                });
        }

        // The live producer converts directly into the reusable upload
        // backing. Offline packets still use their earlier owned snapshot.
        std::size_t upload_count{};
        for (const GridTileSubmission &tile: stage.m_tiles) {
            if (tile.m_dirty_mask == 0u) {
                continue;
            }
            const sim::ChunkPos pos{tile.m_chunk_id % sim::kChunksPerEdge, tile.m_chunk_id / sim::kChunksPerEdge};
            std::span<const sim::Cell> cells;
            if (source_grid) {
                cells = source_grid->residentCells(pos).value_or(std::span<const sim::Cell>{});
            } else if (const auto *const captured = findCells(packet.m_chunk_cells, pos)) {
                cells = *captured;
            }

            if (cells.size() != sim::kCellsPerChunk) [[unlikely]] {
                stage.m_tiles.clear();
                stage.m_uploads.clear();
                stage.m_full_refresh = false;
                stage.m_ack_seed = 0u;
                stage.m_ack_chunk_ids.clear();
                stage.m_ack_revisions.clear();
                return std::make_error_code(std::errc::invalid_argument);
            }
            if (upload_count == stage.m_uploads.size()) {
                stage.m_uploads.emplace_back();
            }
            auto &upload = stage.m_uploads[upload_count++];
            if (const std::error_code error = convertCells(cells, packet, upload.m_cell_materials, upload.m_cell_words))
                [[unlikely]] {
                stage.m_tiles.clear();
                stage.m_uploads.clear();
                stage.m_full_refresh = false;
                stage.m_ack_seed = 0u;
                stage.m_ack_chunk_ids.clear();
                stage.m_ack_revisions.clear();
                return error;
            }
            upload.m_chunk_id = tile.m_chunk_id;
            upload.m_payload.m_rect[0] = static_cast<float>(tile.m_tile_range.m_min_x);
            upload.m_payload.m_rect[1] = static_cast<float>(tile.m_tile_range.m_min_y);
            upload.m_payload.m_rect[2] = static_cast<float>(tile.m_tile_range.m_max_x);
            upload.m_payload.m_rect[3] = static_cast<float>(tile.m_tile_range.m_max_y);
            upload.m_payload.m_material = 0u;
            upload.m_diagnostic_indices.clear();
        }

        if (source_grid) {
            stage.m_live_upload_count = upload_count;
        }
        return {};
    }

    std::error_code buildGridStagedFrame(const SimFramePacket &packet, GridStagedFrame &stage) {
        return buildGridStagedFrame_(packet, stage, nullptr);
    }

    // ------------------------------------------------------------------
    // bounded live staging
    // ------------------------------------------------------------------

    struct LiveGridCapacity {
        std::size_t m_materials{}, m_images{}, m_dirty{}, m_resident{}, m_uploads{};
    };

    static LiveGridCapacity liveGridCapacity_(
        const ColonyDriver &driver, const bool full_refresh, const ETerrainPresentation terrain) {
        LiveGridCapacity capacity{};
        if (const auto *const world = driver.preparedWorld(); world and world->presentation()) {
            capacity.m_materials = world->catalog().materials().size();
            capacity.m_images = world->presentation()->textures().size();
        }

        capacity.m_dirty = driver.presentEditsCapture().size();
        if (terrain == ETerrainPresentation::tiles) {
            capacity.m_resident = driver.grid().residentChunkCount();
            capacity.m_uploads = full_refresh ? capacity.m_resident : std::min(capacity.m_resident, capacity.m_dirty);
        }

        return capacity;
    }

    void provisionLiveGridStage(
        const ColonyDriver &driver, const bool full_refresh, const ETerrainPresentation terrain,
        const std::size_t seed_count, SimFramePacket &scratch, GridStagedFrame &stage) {
        const auto capacity = liveGridCapacity_(driver, full_refresh, terrain);
        scratch.m_terrain_visuals.reserve(capacity.m_materials);
        scratch.m_particle_material_ids.reserve(capacity.m_materials);
        scratch.m_terrain_images.reserve(capacity.m_images);
        scratch.m_particle_batches.reserve(seed_count);
        scratch.m_present_chunks.reserve(capacity.m_dirty);
        scratch.m_present_revisions.reserve(capacity.m_dirty);
        scratch.m_resident_chunks.reserve(capacity.m_resident);

        stage.m_terrain_visuals.reserve(capacity.m_materials);
        stage.m_terrain_images.reserve(capacity.m_images);
        stage.m_particle_batches.reserve(seed_count);
        stage.m_ack_chunk_ids.reserve(capacity.m_dirty);
        stage.m_ack_revisions.reserve(capacity.m_dirty);
        stage.m_tiles.reserve(capacity.m_resident);
        if (stage.m_uploads.size() < capacity.m_uploads) {
            stage.m_uploads.resize(capacity.m_uploads);
        }

        if (terrain == ETerrainPresentation::tiles) {
            // Provisioning can revisit a published stage before the client
            // takes it. Only resetForReuse may discard captured uploads.
            if (not stage.m_live_upload_count) {
                stage.m_live_upload_count = 0u;
            }

            for (auto &upload: std::span{stage.m_uploads}.first(capacity.m_uploads)) {
                upload.m_cell_materials.reserve(sim::kCellsPerChunk);
                upload.m_cell_words.reserve(sim::kCellsPerChunk);
            }
        } else {
            driver.provisionSlabDelta(stage.m_slab_delta);
        }
    }

    std::error_code captureLiveGridStage(
        const u64 frame_id, const ColonyDriver &driver, const bool full_refresh, const ETerrainPresentation terrain,
        const std::optional<std::span<const GridParticleBatch>> seeds, SimFramePacket &scratch,
        GridStagedFrame &stage) {
        const auto capacity = liveGridCapacity_(driver, full_refresh, terrain);
        const std::size_t seed_count = seeds ? seeds->size() : 0u;
        if ((not seeds and driver.contentCatalog() and not driver.matterAttached() and not driver.particleView()) or
            capacity.m_materials > scratch.m_terrain_visuals.capacity() or
            capacity.m_materials > scratch.m_particle_material_ids.capacity() or
            capacity.m_materials > stage.m_terrain_visuals.capacity() or
            capacity.m_images > scratch.m_terrain_images.capacity() or
            capacity.m_images > stage.m_terrain_images.capacity() or
            capacity.m_dirty > scratch.m_present_chunks.capacity() or
            capacity.m_dirty > scratch.m_present_revisions.capacity() or
            capacity.m_dirty > stage.m_ack_chunk_ids.capacity() or
            capacity.m_dirty > stage.m_ack_revisions.capacity() or
            capacity.m_resident > scratch.m_resident_chunks.capacity() or
            capacity.m_resident > stage.m_tiles.capacity() or
            seed_count > scratch.m_particle_batches.capacity() or
            seed_count > stage.m_particle_batches.capacity() or
            capacity.m_uploads > stage.m_uploads.size()) {
            return std::make_error_code(std::errc::no_buffer_space);
        }

        const auto uploads = std::span{stage.m_uploads}.first(capacity.m_uploads);
        if (std::ranges::any_of(
                uploads,
                [](const GridStagedUpload &upload) {
                    return upload.m_cell_materials.capacity() < sim::kCellsPerChunk or
                           upload.m_cell_words.capacity() < sim::kCellsPerChunk;
                }) or
            (terrain == ETerrainPresentation::slab and not driver.slabDeltaFits(stage.m_slab_delta))) {
            return std::make_error_code(std::errc::no_buffer_space);
        }

        scratch.m_terrain_visuals.clear();
        scratch.m_terrain_images.clear();
        scratch.m_particle_material_ids.clear();
        scratch.m_present_chunks.clear();
        scratch.m_present_revisions.clear();
        scratch.m_resident_chunks.clear();
        scratch.m_particle_batches.clear();
        scratch = SimFramePacket{
            .m_terrain_visuals = std::move(scratch.m_terrain_visuals),
            .m_terrain_images = std::move(scratch.m_terrain_images),
            .m_particle_material_ids = std::move(scratch.m_particle_material_ids),
            .m_particle_batches = std::move(scratch.m_particle_batches),
            .m_present_chunks = std::move(scratch.m_present_chunks),
            .m_present_revisions = std::move(scratch.m_present_revisions),
            .m_resident_chunks = std::move(scratch.m_resident_chunks),
        };

        PPR_DEFER {
            scratch.m_gpu_particles.reset();
            scratch.m_terrain_images.clear();
            scratch.m_particle_batches.clear();
        };
        PPR_RETURN_ERROR_ON_FAIL(
            SimPresentation, captureFrame_(scratch, frame_id, driver, full_refresh, nullptr, terrain, seeds));
        PPR_RETURN_ERROR_ON_FAIL(
            SimPresentation, isSimPacketCoherent(scratch, driver.presentationBoundary())
                                 ? std::error_code{}
                                 : std::make_error_code(std::errc::state_not_recoverable));

        PPR_RETURN_ERROR_ON_FAIL(SimPresentation, buildGridStagedFrame_(scratch, stage, &driver.grid()));
        if (scratch.m_terrain_presentation == ETerrainPresentation::slab) {
            stage.m_has_slab_delta = driver.captureSlabDelta(*scratch.m_world_boundary, stage.m_slab_delta);
        }
        return {};
    }
}
