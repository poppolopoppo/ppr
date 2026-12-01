module;
#include "pP/Macros.h"
module game.colony.driver;
import game.colony.digtool;
import std;

namespace pP::colony {
    PPR_DEFINE_LOG_CATEGORY(ColonyEdits, info, none)

    // ------------------------------------------------------------------
    // pending edit work
    // ------------------------------------------------------------------

    bool ColonyDriver::editPending() const noexcept {
        return m_edit.has_value() or (m_pending_particle_tool and not m_held_errand_tail);
    }

    // ------------------------------------------------------------------
    // bounded service-bay publication
    // ------------------------------------------------------------------

    Expected<bool> ColonyDriver::prepareServiceDoorSnapshot() {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyEdits, preparedWorld() and
                                 preparedWorld()->lightingShowcase() and
                                 not m_service_door and
                                 not m_edit and
                                 not m_held_errand_tail and
                                 not m_occupancy_query and
                                 not m_pending_particle_tool and
                                 not m_matter_terminal
                             ? std::error_code{}
                             : std::make_error_code(std::errc::operation_not_permitted));

        m_door_quiescing = true;
        clearPlayerCommand();

        if (not m_door_backlog) {
            // Only the submitted slice has execution authority. Completing it
            // must not run cached elapsed-time slices as update(0) would do.
            if (m_matter_pending) {
                const auto finished = finishMatterPhysics();
                PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, finished);
                if (not *finished) {
                    return false;
                }
            }

            m_door_backlog = std::array{std::exchange(m_held_slices, 0u), std::exchange(m_pending_single_steps, 0u)};
        }

        const auto captured = advanceMatterSnapshot();
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, captured);
        return *captured;
    }

    std::error_code ColonyDriver::releaseServiceDoorSnapshot() {
        PPR_RETURN_ERROR_ON_FAIL(
            ColonyEdits, not m_service_door and
                                 m_door_quiescing and
                                 m_door_backlog and
                                 m_snapshot_phase == ESnapshotPhase::idle and
                                 not m_matter_request and
                                 not m_matter_pending
                             ? std::error_code{}
                             : std::make_error_code(std::errc::operation_not_permitted));

        PPR_ASSERT(m_held_slices == 0u and m_pending_single_steps == 0u);
        m_held_slices = (*m_door_backlog)[0u];
        m_pending_single_steps = (*m_door_backlog)[1u];
        m_door_backlog.reset();
        m_door_quiescing = false;
        return {};
    }

    Expected<u64> ColonyDriver::requestServiceDoor(const bool closed, const u64 expected_revision) {
        return requestServiceBay_(EServiceBayTarget::door, closed, expected_revision);
    }

    Expected<u64> ColonyDriver::requestServiceLamp(const bool enabled, const u64 expected_revision) {
        return requestServiceBay_(EServiceBayTarget::amber_lamp, enabled, expected_revision);
    }

    Expected<u64> ColonyDriver::requestServiceLampPosition(
        const EServiceLampPosition position, const u64 expected_revision) {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyEdits, position == EServiceLampPosition::original or position == EServiceLampPosition::alternate
                             ? std::error_code{}
                             : std::make_error_code(std::errc::invalid_argument));

        return requestServiceBay_(
            EServiceBayTarget::amber_lamp_position, position == EServiceLampPosition::alternate, expected_revision);
    }

    Expected<u64> ColonyDriver::requestServiceBay_(
        const EServiceBayTarget target, const bool value, const u64 expected_revision) {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyEdits,
            preparedWorld() and preparedWorld()->lightingShowcase() and m_timestep and not m_matter_terminal
                ? std::error_code{}
                : std::make_error_code(std::errc::operation_not_permitted));
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyEdits, not m_service_door and
                                 not m_edit and
                                 not m_pending_particle_tool and
                                 m_pending_digs.empty() and
                                 captureReady() and
                                 not m_matter_request and
                                 not m_matter_pending
                             ? std::error_code{}
                             : std::make_error_code(std::errc::device_or_resource_busy));
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyEdits, expected_revision == m_lighting_revision and
                                 value != (target == EServiceBayTarget::door ? m_service_door_closed
                                              : target == EServiceBayTarget::amber_lamp
                                                  ? m_service_lamp_enabled
                                                  : m_service_lamp_position == EServiceLampPosition::alternate)
                             ? std::error_code{}
                             : std::make_error_code(std::errc::operation_not_permitted));

        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, admitUpdate(EUpdateMode::edit_only));
        PPR_DEFER {
            if (not m_edit) {
                m_update.reset();
            }
        };

        const auto *const material = contentCatalog()->findMaterial("showcase_housing");
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyEdits, material and material->m_representation == EMaterialRepresentation::terrain
                             ? std::error_code{}
                             : std::make_error_code(std::errc::invalid_argument));

        const bool moving = target == EServiceBayTarget::amber_lamp_position;
        const u32 destination_x = value ? 37u : 30u;

        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyEdits, m_door_revision_highwater != std::numeric_limits<u64>::max()
                             ? std::error_code{}
                             : std::make_error_code(std::errc::value_too_large));

        const hal::ProfileScope scope{"Colony.ServiceDoor.Prepare"};
        ServiceDoorPublication binding{};
        binding.m_revision = ++m_door_revision_highwater;
        binding.m_target = target;
        binding.m_closed = target == EServiceBayTarget::door ? value : m_service_door_closed;
        binding.m_lamp_enabled = target == EServiceBayTarget::amber_lamp ? value : m_service_lamp_enabled;
        binding.m_lamp_position = moving ? (value ? EServiceLampPosition::alternate : EServiceLampPosition::original)
                                         : m_service_lamp_position;

        EditCandidate candidate{};
        auto chunk = grid().captureChunk({0u, 0u});
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, chunk);

        grid().exchangeChunk(*chunk);
        bool restore = true;
        PPR_DEFER {
            if (restore) {
                grid().exchangeChunk(*chunk);
            }
        };

        if (target == EServiceBayTarget::door) {
            for (u32 y = 7u; y <= 13u; ++y) {
                const auto original = grid().getCell({36u, y});
                PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, original);
                PPR_RETURN_UNEXPECTED_ON_FAIL(
                    ColonyEdits, original->m_element == (m_service_door_closed ? material->m_numeric_id : 0u)
                                     ? std::error_code{}
                                     : std::make_error_code(std::errc::state_not_recoverable));
                PPR_RETURN_UNEXPECTED_ON_FAIL(
                    ColonyEdits,
                    grid().setCell({36u, y}, {value ? material->m_numeric_id : u16{0u}, original->m_temperature}));
            }
        } else {
            // Both switching and relocation require the dedicated row to
            // represent exactly the four cells at the committed slot.
            const auto *const lamp = contentCatalog()->findMaterial("showcase_amber_lamp");
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                ColonyEdits, lamp and lamp->m_representation == EMaterialRepresentation::terrain
                                 ? std::error_code{}
                                 : std::make_error_code(std::errc::invalid_argument));

            const auto cells = grid().residentCells({0u, 0u});
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                ColonyEdits, grid().residentChunkCount() == 1u and cells and cells->size() == sim::kCellsPerChunk
                                 ? std::error_code{}
                                 : std::make_error_code(std::errc::not_supported));

            const u32 source_x = m_service_lamp_position == EServiceLampPosition::original ? 30u : 37u;
            u32 count{};
            for (u32 y = 0u; y < sim::kChunkEdge; ++y) {
                for (u32 x = 0u; x < sim::kChunkEdge; ++x) {
                    if ((*cells)[y * sim::kChunkEdge + x].m_element != lamp->m_numeric_id) {
                        continue;
                    }

                    PPR_RETURN_UNEXPECTED_ON_FAIL(
                        ColonyEdits, x >= source_x and x < source_x + 2u and y >= 16u and y <= 17u
                                         ? std::error_code{}
                                         : std::make_error_code(std::errc::not_supported));

                    ++count;
                }
            }

            PPR_RETURN_UNEXPECTED_ON_FAIL(
                ColonyEdits, count == 4u ? std::error_code{} : std::make_error_code(std::errc::not_supported));
        }

        if (moving) {
            const u32 source_x = m_service_lamp_position == EServiceLampPosition::original ? 30u : 37u;
            for (u32 y = 16u; y <= 17u; ++y) {
                for (u32 dx = 0u; dx < 2u; ++dx) {
                    const auto source = grid().getCell({source_x + dx, y});
                    const auto destination = grid().getCell({destination_x + dx, y});
                    PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, source);
                    PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, destination);
                    PPR_RETURN_UNEXPECTED_ON_FAIL(
                        ColonyEdits, destination->m_element == 0u
                                         ? std::error_code{}
                                         : std::make_error_code(std::errc::device_or_resource_busy));

                    PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, grid().setCell({source_x + dx, y}, *destination));
                    PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, grid().setCell({destination_x + dx, y}, *source));
                }
            }
        }

        grid().exchangeChunk(*chunk);
        restore = false;
        candidate.m_chunks.push_back(std::move(*chunk));
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, collectNetWrites(candidate));
        u64 chunk_revision = 1u;
        for (const auto &row: m_present_revision_history) {
            if (row.m_pos == sim::ChunkPos{0u, 0u}) {
                PPR_RETURN_UNEXPECTED_ON_FAIL(
                    ColonyEdits, row.m_revision != std::numeric_limits<u64>::max()
                                     ? std::error_code{}
                                     : std::make_error_code(std::errc::value_too_large));
                chunk_revision = row.m_revision + 1u;
                break;
            }
        }

        if (not candidate.m_writes.empty()) {
            candidate.m_manifest.push_back({{0u, 0u}, chunk_revision});
        }

        if (m_matter_runtime and not candidate.m_writes.empty()) {
            // Supported bay changes belong to the opaque/vacuum showcase.
            // These edits create no particles and discard no moving inventory.
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                ColonyEdits, m_matter and
                                     m_cpu_particles_current and
                                     m_matter->m_records.empty() and
                                     m_matter->m_gas.empty() and
                                     m_matter->m_profile.m_particle_count == 0u
                                 ? std::error_code{}
                                 : std::make_error_code(std::errc::not_supported));

            const auto source = m_matter->m_identity;
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                ColonyEdits, source.m_publication != std::numeric_limits<u64>::max() and
                                     source.m_terrain_revision != std::numeric_limits<u64>::max()
                                 ? std::error_code{}
                                 : std::make_error_code(std::errc::value_too_large));

            candidate.m_matter = *m_matter;
            ++candidate.m_matter->m_identity.m_publication;
            ++candidate.m_matter->m_identity.m_terrain_revision;
        }

        if (not m_door_backlog) {
            m_door_backlog = std::array{std::exchange(m_held_slices, 0u), std::exchange(m_pending_single_steps, 0u)};
        }
        m_door_quiescing = true;

        m_edit.emplace(std::move(candidate));
        m_service_door.emplace(std::move(binding));
        clearPlayerCommand();
        return m_service_door->m_revision;
    }

    Expected<bool> ColonyDriver::advanceServiceDoor(const u64 revision) {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyEdits, m_service_door and m_service_door->m_revision == revision and not m_matter_terminal
                             ? std::error_code{}
                             : std::make_error_code(std::errc::operation_not_permitted));

        if (m_edit) {
            if (m_update->m_phase == EUpdatePhase::preflight) {
                if (m_occupancy_query) {
                    const auto settled = advanceOccupancyQuery();
                    PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, settled);
                    if (not *settled) {
                        return false;
                    }
                }

                const auto clear = preflightGrowth(m_edit->m_writes);
                PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, clear);
                if (*clear == EGrowth::pending) {
                    return false;
                }
                if (*clear == EGrowth::occupied) {
                    ++m_occupancy_stats.m_refusals;
                    const auto rejected = cancelServiceDoor(revision);
                    PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, rejected);
                    PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, std::errc::device_or_resource_busy);
                }
            }

            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, prepareEditColliders());
        }

        return m_service_door->m_committed;
    }

    Expected<bool> ColonyDriver::cancelServiceDoor(const u64 revision) {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyEdits, m_service_door and
                                 m_service_door->m_revision == revision and
                                 not m_service_door->m_committed and
                                 m_update and
                                 m_update->m_phase == EUpdatePhase::preflight
                             ? std::error_code{}
                             : std::make_error_code(std::errc::operation_not_permitted));

        if (m_occupancy_query) {
            const auto settled = advanceOccupancyQuery(true);
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, settled);
            if (not *settled) {
                return false;
            }
        }

        m_edit.reset();
        m_update.reset();
        m_service_door.reset();
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, releaseServiceDoorSnapshot());
        return true;
    }

    std::error_code ColonyDriver::finishServiceDoor(const u64 revision) {
        PPR_RETURN_ERROR_ON_FAIL(
            ColonyEdits, m_service_door and
                                 m_service_door->m_revision == revision and
                                 m_service_door->m_committed and
                                 m_lighting_revision == revision
                             ? std::error_code{}
                             : std::make_error_code(std::errc::operation_not_permitted));

        m_service_door.reset();
        clearPlayerCommand();
        PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, releaseServiceDoorSnapshot());
        return {};
    }

    void ColonyDriver::commitDoorBinding_() noexcept {
        if (m_service_door) {
            m_service_door_closed = m_service_door->m_closed;
            m_service_lamp_enabled = m_service_door->m_lamp_enabled;
            m_service_lamp_position = m_service_door->m_lamp_position;
            m_lighting_revision = m_service_door->m_revision;
            m_service_door->m_committed = true;
        }
    }

    // ------------------------------------------------------------------
    // physical tool admission
    // ------------------------------------------------------------------

    std::error_code ColonyDriver::setRadialForce(const RadialForce force) {
        if (force.m_acceleration_m_s2 == 0.0) {
            m_radial_force = {};
            return {};
        }

        if (m_matter_terminal or not m_timestep or not m_matter_runtime or not m_matter) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, std::errc::operation_not_permitted);
        }

        const double extent = static_cast<double>(grid().edge()) / cellsPerMetre();
        if (not std::isfinite(force.m_x_m) or
            not std::isfinite(force.m_y_m) or
            not std::isfinite(force.m_radius_m) or
            not std::isfinite(force.m_acceleration_m_s2) or
            force.m_x_m < 0.0 or
            force.m_y_m < 0.0 or
            force.m_x_m >= extent or
            force.m_y_m >= extent or
            force.m_radius_m < 1.0 / 3.0 or
            force.m_radius_m > 32.0 or
            std::abs(force.m_acceleration_m_s2) > 1000.0) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, std::errc::invalid_argument);
        }

        m_radial_force = force;
        return {};
    }

    std::error_code ColonyDriver::requestParticleTool(const ParticleToolCommand command) {
        if (m_matter_terminal or not m_timestep or not m_matter_runtime or not m_matter or not preparedWorld()) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, std::errc::operation_not_permitted);
        }

        const double extent = static_cast<double>(grid().edge()) / cellsPerMetre();
        const bool spawn = command.m_kind == EParticleToolKind::spawn;
        if ((not spawn and command.m_kind != EParticleToolKind::destroy) or
            not std::isfinite(command.m_x_m) or
            not std::isfinite(command.m_y_m) or
            not std::isfinite(command.m_radius_m) or
            command.m_x_m < 0.0 or
            command.m_y_m < 0.0 or
            command.m_x_m >= extent or
            command.m_y_m >= extent or
            command.m_radius_m < 1.0 / 3.0 or
            command.m_radius_m > 32.0 or
            (spawn and (command.m_count == 0u or command.m_count > 4096u))) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, std::errc::invalid_argument);
        }

        if (m_matter->m_identity.m_publication == std::numeric_limits<u64>::max()) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, std::errc::value_too_large);
        }

        if (spawn) {
            const auto count = m_matter->m_records.size() + m_matter->m_gas.size();
            if (command.m_count > sim::kMaxMatterParticles - count or
                m_matter->m_next_id == 0u or
                command.m_count > std::numeric_limits<u64>::max() - m_matter->m_next_id) {
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, std::errc::value_too_large);
            }

            const auto *const material = contentCatalog()->findMaterial(command.m_material);
            if (material == nullptr or
                material->m_representation != EMaterialRepresentation::particle or
                (material->m_phase != EMaterialPhase::solid and material->m_phase != EMaterialPhase::liquid)) {
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, std::errc::invalid_argument);
            }
        }

        if (not captureReady() or
            m_pending_particle_tool or
            not m_pending_digs.empty() or
            (not m_cpu_particles_current and m_snapshot_workers == nullptr)) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, std::errc::device_or_resource_busy);
        }

        m_pending_particle_tool = command;
        // An explicit tool action is a state mutation that can change the frozen
        // verdict, so the next admitted tick is evaluated from the new inventory.
        clearMatterStall();
        return {};
    }

    std::error_code ColonyDriver::prepareParticleTool() {
        PPR_ASSERT(m_pending_particle_tool and m_matter_runtime and m_matter and preparedWorld());
        if (not m_update) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, admitUpdate(EUpdateMode::edit_only));
        }
        PPR_DEFER {
            if (not m_edit and
                not m_occupancy_query and
                m_snapshot_phase == ESnapshotPhase::idle and
                m_update and
                m_update->m_phase == EUpdatePhase::preflight) {
                m_update.reset();
            }
        };

        const auto command = *m_pending_particle_tool;
        const bool paused_spawn = m_update->m_paused_edit and command.m_kind == EParticleToolKind::spawn;
        if (paused_spawn) {
            const auto prior = ensureOccupancy();
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, prior);
            if (*prior == EGrowth::pending) {
                return {};
            }
        } else if (not m_cpu_particles_current) {
            const auto captured = advanceMatterSnapshot();
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, captured);
            if (not *captured) {
                return {};
            }
        }

        const hal::ProfileScope scope{"Colony.Tools.PrepareInventory"};
        MatterState working = *m_matter;
        const double radius_squared = command.m_radius_m * command.m_radius_m;
        const auto inside = [&](const double x, const double y) {
            const double dx = x - command.m_x_m, dy = y - command.m_y_m;
            return dx * dx + dy * dy <= radius_squared;
        };

        const auto before_count = working.m_records.size() + working.m_gas.size();
        if (command.m_kind == EParticleToolKind::destroy) {
            Array<sim::MatterParticle> records;
            Array<matter::GpuParticle> particles;
            records.reserve(working.m_records.size());
            particles.reserve(working.m_particles.size());

            for (std::size_t row = 0u; row < working.m_records.size(); ++row) {
                const auto &record = working.m_records[row];
                if (inside(record.m_x_m, record.m_y_m)) {
                    continue;
                }

                records.push_back(record);
                particles.push_back(working.m_particles[row]);
            }

            working.m_records = std::move(records);
            working.m_particles = std::move(particles);
            std::erase_if(
                working.m_gas, [&](const sim::MatterParticle &record) { return inside(record.m_x_m, record.m_y_m); });
        } else {
            const auto *const material = contentCatalog()->findMaterial(command.m_material);
            PPR_ASSERT(material != nullptr);
            const auto defaults = defaultMatterProperties(*material, working.m_profile);
            const auto saved_property = std::ranges::find(
                working.m_properties, command.m_material, &matter::GpuMaterialProperties::m_substance_id);
            const auto &property = saved_property != working.m_properties.end() ? *saved_property : defaults;

            const double cell = working.m_cell_metres;
            const auto first_x = static_cast<u32>(
                std::max(0.0, std::floor((command.m_x_m - command.m_radius_m) / cell)));
            const auto first_y = static_cast<u32>(
                std::max(0.0, std::floor((command.m_y_m - command.m_radius_m) / cell)));
            const auto end_x = static_cast<u32>(std::min(
                static_cast<double>(grid().edge()), std::floor((command.m_x_m + command.m_radius_m) / cell) + 1.0));
            const auto end_y = static_cast<u32>(std::min(
                static_cast<double>(grid().edge()), std::floor((command.m_y_m + command.m_radius_m) / cell) + 1.0));
            const u32 width = end_x - first_x, height = end_y - first_y;
            Array<u8> occupied(static_cast<std::size_t>(width) * height, u8{});

            if (paused_spawn) {
                const auto &words = m_numerical_occupancy->m_words;
                for (u32 y = first_y; y < end_y; ++y) {
                    for (u32 x = first_x; x < end_x; ++x) {
                        const u32 bit = y * grid().edge() + x;
                        occupied[static_cast<std::size_t>(y - first_y) * width + x - first_x] = static_cast<u8>(
                            (words[bit / 32u] >> (bit % 32u)) & 1u);
                    }
                }
            } else {
                for (const auto &record: working.m_records) {
                    const auto x = std::min(static_cast<u32>(record.m_x_m / cell), grid().edge() - 1u);
                    const auto y = std::min(static_cast<u32>(record.m_y_m / cell), grid().edge() - 1u);
                    if (x >= first_x and y >= first_y and x < end_x and y < end_y) {
                        occupied[static_cast<std::size_t>(y - first_y) * width + x - first_x] = 1u;
                    }
                }
            }

            const double volume = cell * cell * working.m_thickness_metres;
            const double mass = material->m_reference_density_kg_m3 * volume;
            if (not std::isfinite(mass) or mass <= 0.0) {
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, std::errc::invalid_argument);
            }

            u32 spawned{};
            for (u32 y = first_y; y < end_y and spawned < command.m_count; ++y) {
                for (u32 x = first_x; x < end_x and spawned < command.m_count; ++x) {
                    if (occupied[static_cast<std::size_t>(y - first_y) * width + x - first_x] != 0u or
                        not inside((x + 0.5) * cell, (y + 0.5) * cell)) {
                        continue;
                    }

                    // Marching terrain interpolates neighboring samples. Keep
                    // spawned centres and their cell support clear of that contour.
                    bool terrain_clear = true;
                    for (u32 sy = y == 0u ? 0u : y - 1u; sy <= std::min(y + 1u, grid().edge() - 1u); ++sy) {
                        for (u32 sx = x == 0u ? 0u : x - 1u; sx <= std::min(x + 1u, grid().edge() - 1u); ++sx) {
                            const auto terrain = grid().getCell({sx, sy});
                            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, terrain);
                            terrain_clear = terrain_clear and terrain->m_element == 0u;
                        }
                    }

                    if (not terrain_clear) {
                        continue;
                    }

                    if (working.m_next_id == 0u or
                        working.m_next_id == std::numeric_limits<u64>::max() or
                        working.m_records.size() + working.m_gas.size() == sim::kMaxMatterParticles) {
                        PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, std::errc::value_too_large);
                    }

                    sim::MatterParticle record{
                        working.m_next_id++, (x + 0.5) * cell, (y + 0.5) * cell, volume, mass, 300.0,
                        material->m_reference_density_kg_m3, command.m_material,
                        material->m_phase == EMaterialPhase::liquid ? sim::EGenerationMatter::liquid
                                                                    : sim::EGenerationMatter::solid};
                    matter::GpuParticle particle{};
                    particle.m_position_x = static_cast<float>(x) + 0.5f + kMatterOrigin;
                    particle.m_position_y = static_cast<float>(y) + 0.5f + kMatterOrigin;
                    particle.m_mass = static_cast<float>(mass / (1000.0 * volume));
                    matter::initializeMaterialState(particle, property);
                    working.m_records.push_back(record);
                    working.m_particles.push_back(particle);
                    ++spawned;
                }
            }
        }

        if (working.m_records.size() + working.m_gas.size() == before_count) {
            m_pending_particle_tool.reset();
            return {};
        }

        if (working.m_identity.m_publication == std::numeric_limits<u64>::max()) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, std::errc::value_too_large);
        }

        ++working.m_identity.m_publication;
        working.m_profile.m_particle_count = static_cast<u32>(working.m_records.size());
        const u32 retained_prefix = m_cpu_particles_current ? 0u : m_matter->m_profile.m_particle_count;
        PPR_RETURN_ERROR_ON_FAIL(
            ColonyEdits, completeMatterProperties(working, contentCatalog(), false, retained_prefix));

        EditCandidate candidate{};
        if (m_cpu_particles_current) {
            const auto materials = preparedWorld()->generated().m_plan.recipe().m_materials;
            PPR_RETURN_ERROR_ON_FAIL(
                ColonyEdits,
                validateMatterState(working, materials, working.m_cell_metres, working.m_thickness_metres, kGravityY));

            auto snapshot = captureMovingMatter(working, working.m_particles);
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, snapshot);
            PPR_RETURN_ERROR_ON_FAIL(
                ColonyEdits,
                candidate.m_moving_particles.restoreMoving(
                    *snapshot, materials, working.m_cell_metres, working.m_thickness_metres, working.m_world_edge));
        }

        candidate.m_matter = std::move(working);
        candidate.m_inventory_only = true;
        candidate.m_replace_inventory = command.m_kind == EParticleToolKind::destroy;
        candidate.m_rows_changed = candidate.m_matter->m_profile.m_particle_count !=
                                   m_matter->m_profile.m_particle_count;
        candidate.m_gas_changed = candidate.m_matter->m_gas.size() != m_matter->m_gas.size();

        m_edit.emplace(std::move(candidate));
        m_pending_particle_tool.reset();
        PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, prepareEditColliders());
        return {};
    }

    // ------------------------------------------------------------------
    // held ticks
    // ------------------------------------------------------------------

    std::error_code ColonyDriver::runHeldTicks() {
        while (m_held_slices != 0u) {
            const bool single_step = m_update ? m_update->m_single_step : m_pending_single_steps != 0u;
            if (m_matter_pending) {
                const auto finished = finishMatterPhysics();
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, finished);
                if (not *finished) {
                    return {};
                }
            } else {
                if (not m_resume_edit_tick) {
                    m_step_stage = "tool";
                    PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, prepareEdit(true));
                    if (m_snapshot_phase != ESnapshotPhase::idle or m_occupancy_query) {
                        return {};
                    }

                    m_resume_edit_tick = true;
                    if (m_edit) {
                        return {};
                    }
                }

                PPR_RETURN_ERROR_ON_FAIL(
                    ColonyEdits, m_tick_count != std::numeric_limits<u64>::max() and
                                         m_particle_epoch != std::numeric_limits<u64>::max()
                                     ? std::error_code{}
                                     : std::make_error_code(std::errc::value_too_large));
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, admitUpdate(EUpdateMode::tick));
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, failUpdate(sealUpdate()));
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, failUpdate(m_steps.runSystems(m_registry)));
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, failUpdate(m_step_error));
                if (m_matter_pending) {
                    return {};
                }

                if (m_update) {
                    PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, finishTick());
                }
            }

            if (m_paused or single_step) {
                return {};
            }
        }
        return {};
    }

    // ------------------------------------------------------------------
    // edit preparation
    // ------------------------------------------------------------------

    std::error_code ColonyDriver::collectNetWrites(EditCandidate &candidate) {
        candidate.m_touched.clear();
        const auto *const catalog = contentCatalog();
        for (const auto &chunk: candidate.m_chunks) {
            const auto position = chunk.position();
            const auto before = grid().residentCells(position);
            const auto after = chunk.residentCells();
            const auto first = candidate.m_writes.size();
            for (u32 index = 0u; index < sim::kCellsPerChunk; ++index) {
                const auto old_cell = before ? (*before)[index] : sim::Cell{};
                const auto new_cell = after ? (*after)[index] : sim::Cell{};
                if (old_cell == new_cell) {
                    continue;
                }

                const u32 x = position.m_x * sim::kChunkEdge + index % sim::kChunkEdge;
                const u32 y = position.m_y * sim::kChunkEdge + index / sim::kChunkEdge;
                candidate.m_writes.push_back(
                    {(y << 16u) | x, old_cell.m_element, new_cell.m_element, old_cell.m_temperature,
                        new_cell.m_temperature});
                const bool changed = catalog ? catalog->staticCoverage(old_cell.m_element) !=
                                                   catalog->staticCoverage(new_cell.m_element)
                                             : (old_cell.m_element == 0u) != (new_cell.m_element == 0u);
                candidate.m_coverage_changed = candidate.m_coverage_changed or changed;
            }

            if (candidate.m_writes.size() != first) {
                candidate.m_touched.push_back(position);
            }
        }

        std::ranges::sort(candidate.m_writes, {}, &SlabCellWrite::m_xy);
        std::erase_if(candidate.m_chunks, [&](const auto &chunk) {
            return std::ranges::find(candidate.m_touched, chunk.position()) == candidate.m_touched.end();
        });

        PPR_RETURN_ERROR_ON_FAIL(
            ColonyEdits, candidate.m_writes.empty() or m_terrain_revision != std::numeric_limits<u64>::max()
                             ? std::error_code{}
                             : std::make_error_code(std::errc::value_too_large));
        return {};
    }

    void ColonyDriver::commitEditRevisions(const EditCandidate &candidate) noexcept {
        if (not candidate.m_writes.empty()) {
            ++m_terrain_revision;
            if (candidate.m_coverage_changed) {
                m_last_coverage_revision = m_terrain_revision;
            }
        }

        if (candidate.m_rows_changed) {
            ++m_particle_epoch;
            if (m_update->m_device_work != EDeviceWork::append_in_place) {
                m_numerical_occupancy.reset();
            }
        }

        if (candidate.m_gas_changed) {
            ++m_gas_token;
            m_gas_occupancy = {};
        }
    }

    // ------------------------------------------------------------------
    // released-source occupancy
    // ------------------------------------------------------------------

    matter::GpuOccupancySource ColonyDriver::occupancySource() const noexcept {
        return {
            m_released_boundary.m_device_owner_id,
            m_released_boundary.m_world_incarnation,
            m_particle_epoch,
            m_matter_runtime ? m_matter->m_profile.m_particle_count : 0u,
            grid().edge(),
            kMatterOrigin,
            kMatterOrigin,
        };
    }

    Expected<ColonyDriver::EGrowth> ColonyDriver::ensureOccupancy() {
        const u32 edge = grid().edge();
        auto source = occupancySource();
        const auto world = source.m_world;
        const u32 moving = source.m_count;
        if (not m_matter_runtime and m_numerical_occupancy) {
            source.m_count = m_numerical_occupancy->m_source.m_count;
        }

        const bool rebuild_numerical = not m_numerical_occupancy or m_numerical_occupancy->m_source != source;
        const bool rebuild_gas = m_gas_occupancy.m_world != world or
                                 m_gas_occupancy.m_token != m_gas_token or
                                 m_gas_occupancy.m_edge != edge;
        if (rebuild_numerical and m_matter_runtime and moving != 0u and not m_cpu_occupancy_eligible) {
            PPR_ASSERT(m_update and m_update->m_phase == EUpdatePhase::preflight);
            if (m_occupancy_query) {
                return EGrowth::pending;
            }

            const u64 source_tick = m_update->m_source_tick;
            if (m_update->m_running_edit and (source_tick % 8u != 0u or m_running_occupancy_grant == source_tick)) {
                if (m_occupancy_deferral_tick != source_tick) {
                    ++m_occupancy_stats.m_credit_deferrals;
                    m_occupancy_deferral_tick = source_tick;
                }

                return EGrowth::deferred;
            }

            const matter::GpuOccupancyTicket query{source, m_update->m_ticket.m_sequence};
            const auto request = m_matter_runtime->beginOccupancyQuery(
                m_update->m_ticket, m_update->m_numerical_source, query);
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, request);

            m_occupancy_query = query;
            m_matter_request = *request;
            m_matter_operation = EMatterOperation::occupancy;
            ++m_occupancy_stats.m_grants;
            m_occupancy_stats.m_last_grant_tick = source_tick;
            if (m_update->m_running_edit) {
                m_running_occupancy_grant = source_tick;
            }

            return EGrowth::pending;
        }

        if (rebuild_numerical or rebuild_gas) {
            const auto words = (static_cast<std::size_t>(edge) * edge + 31u) / 32u;
            Array<u32> numerical(rebuild_numerical ? words : 0u, 0u);
            Array<u32> gas(rebuild_gas ? words : 0u, 0u);
            const auto bin = [&](const double x, const double y, Array<u32> &map) -> std::error_code {
                if (map.empty()) {
                    return {};
                }

                PPR_RETURN_ERROR_ON_FAIL(
                    ColonyEdits,
                    std::isfinite(x) and std::isfinite(y) and x >= 0.0 and y >= 0.0 and x <= edge and y <= edge
                        ? std::error_code{}
                        : std::make_error_code(std::errc::invalid_argument));

                const auto bit = std::min(static_cast<u32>(y), edge - 1u) * edge +
                                 std::min(static_cast<u32>(x), edge - 1u);
                map[bit / 32u] |= u32{1} << (bit % 32u);
                return {};
            };

            u32 count{};
            if (m_matter_runtime) {
                if (rebuild_numerical) {
                    for (const auto &row: m_matter->m_particles) {
                        PPR_RETURN_UNEXPECTED_ON_FAIL(
                            ColonyEdits, bin(static_cast<double>(row.m_position_x - source.m_origin_x),
                                             static_cast<double>(row.m_position_y - source.m_origin_y), numerical));
                        ++count;
                    }

                    PPR_RETURN_UNEXPECTED_ON_FAIL(
                        ColonyEdits,
                        count == moving ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
                }

                if (rebuild_gas) {
                    for (const auto &row: m_matter->m_gas) {
                        PPR_RETURN_UNEXPECTED_ON_FAIL(
                            ColonyEdits, bin(row.m_x_m * cellsPerMetre(), row.m_y_m * cellsPerMetre(), gas));
                    }
                }
            } else {
                u32 total{};
                for (u32 cy = 0u; cy < grid().chunksPerEdge(); ++cy) {
                    for (u32 cx = 0u; cx < grid().chunksPerEdge(); ++cx) {
                        for (const auto &row: m_colony.particles().chunk({cx, cy})) {
                            const bool is_gas = row.m_phase == sim::EGenerationMatter::gas;
                            PPR_RETURN_UNEXPECTED_ON_FAIL(
                                ColonyEdits, bin(row.m_x_m * cellsPerMetre(), row.m_y_m * cellsPerMetre(),
                                                 is_gas ? gas : numerical));
                            count += not is_gas;
                            ++total;
                        }
                    }
                }

                PPR_RETURN_UNEXPECTED_ON_FAIL(
                    ColonyEdits, total == m_colony.particles().count()
                                     ? std::error_code{}
                                     : std::make_error_code(std::errc::invalid_argument));
            }

            if (rebuild_numerical) {
                source.m_count = count;
                m_numerical_occupancy.emplace(
                    matter::GpuOccupancyMap{
                        std::move(numerical), source, 0u, matter::EGpuOccupancyProvenance::validated_cpu});
            }

            if (rebuild_gas) {
                m_gas_occupancy = {std::move(gas), world, m_gas_token, edge};
            }
        }

        return EGrowth::clear;
    }

    Expected<ColonyDriver::EGrowth> ColonyDriver::preflightGrowth(
        const std::span<const SlabCellWrite> writes, const std::span<const sim::GlobalCellPos> reserved_births) {
        const auto *const catalog = contentCatalog();
        const auto solid = [catalog](const u16 id) {
            const auto *const material = catalog ? catalog->findMaterial(id) : nullptr;
            return catalog ? material and
                                 material->m_representation == EMaterialRepresentation::terrain and
                                 material->m_phase == EMaterialPhase::solid
                           : id != 0u;
        };
        const auto grows = [&](const SlabCellWrite &write) {
            return not solid(write.m_old_id) and solid(write.m_new_id);
        };
        if (not std::ranges::any_of(writes, grows)) {
            return EGrowth::clear;
        }

        const auto ready = ensureOccupancy();
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, ready);
        if (*ready != EGrowth::clear) {
            return *ready;
        }

        const u32 edge = grid().edge();
        struct BodyBounds {
            float m_min_x{}, m_max_x{}, m_min_y{}, m_max_y{};
        };
        Array<BodyBounds> body_bounds;
        const float cell = 1.0f / static_cast<float>(cellsPerMetre());
        for (const auto &body: m_bodies) {
            const auto pose = m_scene.state(body.m_handle);
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, pose);
            const auto *const shape = m_registry.get<sim::BodyDefinition>(body.m_entity);
            PPR_ASSERT(shape != nullptr);

            const float cosine = std::abs(std::cos(pose->m_angle));
            const float sine = std::abs(std::sin(pose->m_angle));
            const float half_x = cosine * shape->m_half_width + sine * shape->m_half_height;
            const float half_y = sine * shape->m_half_width + cosine * shape->m_half_height;
            body_bounds.push_back({pose->m_x - half_x, pose->m_x + half_x, pose->m_y - half_y, pose->m_y + half_y});
        }

        for (const auto &write: writes) {
            if (not grows(write)) {
                continue;
            }

            const u32 x = write.m_xy & 0xffffu, y = write.m_xy >> 16u;
            const u32 lo_x = x == 0u ? 0u : x - 1u, hi_x = std::min(x + 1u, edge - 1u);
            const u32 lo_y = y == 0u ? 0u : y - 1u, hi_y = std::min(y + 1u, edge - 1u);
            if (std::ranges::any_of(reserved_births, [&](const sim::GlobalCellPos birth) {
                    return birth.m_x >= lo_x and birth.m_x <= hi_x and birth.m_y >= lo_y and birth.m_y <= hi_y;
                })) {
                return EGrowth::occupied;
            }

            const float cell_x = static_cast<float>(x), cell_y = static_cast<float>(y);
            const float min_x = (cell_x - 0.5f) * cell, max_x = (cell_x + 1.5f) * cell;
            const float min_y = (cell_y - 0.5f) * cell, max_y = (cell_y + 1.5f) * cell;
            if (std::ranges::any_of(body_bounds, [&](const BodyBounds &body) {
                    return body.m_max_x >= min_x and
                           body.m_min_x <= max_x and
                           body.m_max_y >= min_y and
                           body.m_min_y <= max_y;
                })) {
                return EGrowth::occupied;
            }

            for (u32 sy = lo_y; sy <= hi_y; ++sy) {
                for (u32 sx = lo_x; sx <= hi_x; ++sx) {
                    const u32 bit = sy * edge + sx;
                    const u32 occupancy = m_numerical_occupancy->m_words[bit / 32u] |
                                          m_gas_occupancy.m_words[bit / 32u];
                    if ((occupancy & (u32{1} << (bit % 32u))) != 0u) {
                        return EGrowth::occupied;
                    }
                }
            }
        }

        return EGrowth::clear;
    }

    std::error_code ColonyDriver::prepareEdit(const bool advance_build) {
        if (m_held_errand_tail and liveErrandCount(m_registry) == 0u) {
            m_held_errand_tail = false;
        }

        if (m_pending_particle_tool and not m_held_errand_tail) {
            return prepareParticleTool();
        }

        if (m_held_errand_tail and not advance_build) {
            return {};
        }

        const bool has_build = advance_build and liveErrandCount(m_registry) != 0u;
        if (not has_build and m_pending_digs.empty()) {
            m_held_errand_tail = false;
            return {};
        }

        if (m_matter_runtime != nullptr and contentCatalog() == nullptr) {
            // Numeric fixtures have no authoritative emission density.
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, std::errc::not_supported);
        }

        if (not m_update) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, admitUpdate(EUpdateMode::edit_only));
            m_update->m_running_edit = advance_build;
            m_update->m_dig_in_prefix = not m_held_errand_tail and not m_pending_digs.empty();
        }
        PPR_DEFER {
            if (not m_edit and
                not m_occupancy_query and
                m_snapshot_phase == ESnapshotPhase::idle and
                m_update and
                m_update->m_phase == EUpdatePhase::preflight) {
                m_update.reset();
            }
        };

        EditCandidate candidate{};
        auto capture = [&](const sim::ChunkPos pos) -> std::error_code {
            if (std::ranges::any_of(candidate.m_chunks, [pos](const auto &chunk) { return chunk.position() == pos; })) {
                return {};
            }
            auto chunk = grid().captureChunk(pos);
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, chunk);
            candidate.m_chunks.push_back(std::move(*chunk));
            return {};
        };

        if (has_build) {
            for (const auto &[entity, errand]: m_registry.view<BuildErrand>()) {
                if (errand.m_progress < errand.m_total) {
                    candidate.m_errands.push_back({entity, errand.m_progress, errand.m_progress});
                }
            }
        }

        bool restore = true;
        PPR_DEFER {
            // Includes errors and fatal allocation unwinding. No partially
            // prepared CPU cells or errand progress escape this exclusive call.
            if (restore) {
                for (auto &chunk: candidate.m_chunks) {
                    grid().exchangeChunk(chunk);
                }
                for (const auto &row: candidate.m_errands) {
                    m_registry.get<BuildErrand>(row.m_entity)->m_progress = row.m_original;
                }
            }
        };

        Array<sim::GlobalCellPos> reserved_births;
        if (m_update->m_dig_in_prefix) {
            const auto &dig = m_pending_digs.front();
            candidate.m_has_dig = true;
            for (u32 y = dig.m_min.m_y / sim::kChunkEdge; y <= (dig.m_min.m_y + dig.m_height - 1u) / sim::kChunkEdge;
                ++y) {
                for (u32 x = dig.m_min.m_x / sim::kChunkEdge; x <= (dig.m_min.m_x + dig.m_width - 1u) / sim::kChunkEdge;
                    ++x) {
                    PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, capture({x, y}));
                }
            }
            const auto dug = digCells(grid(), {dig.m_min, dig.m_width, dig.m_height}, contentCatalog());
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, dug);
            candidate.m_dug = dug->m_dug;
            candidate.m_touched = dug->m_touched;

            if (m_matter_runtime and has_build and dug->m_dug != 0u) {
                reserved_births.reserve(dug->m_dug);
                for (u32 y = dig.m_min.m_y; y < dig.m_min.m_y + dig.m_height; ++y) {
                    for (u32 x = dig.m_min.m_x; x < dig.m_min.m_x + dig.m_width; ++x) {
                        const auto position = sim::chunkOf({x, y});
                        const auto original = std::ranges::find(
                            candidate.m_chunks, position, &sim::ChunkGrid::CapturedChunk::position);
                        const auto before = original->residentCells();
                        const auto after = grid().getCell({x, y});
                        PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, after);

                        if (before and
                            (*before)[(y % sim::kChunkEdge) * sim::kChunkEdge + x % sim::kChunkEdge].m_element != 0u and
                            after->m_element == 0u) {
                            reserved_births.push_back({x, y});
                        }
                    }
                }
            }
        }

        EGrowth growth = EGrowth::clear;
        if (has_build) {
            Pathfinder scratch{};
            const auto admit = [&](const sim::GlobalCellPos pos, const sim::Cell old_cell,
                                   const sim::Cell new_cell) -> Expected<bool> {
                const SlabCellWrite write{
                    (pos.m_y << 16u) | pos.m_x, old_cell.m_element, new_cell.m_element, old_cell.m_temperature,
                    new_cell.m_temperature};
                const auto check = preflightGrowth(std::span{&write, 1u}, reserved_births);
                PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, check);
                growth = *check;
                if (growth == EGrowth::clear and m_matter_runtime and new_cell.m_element == 0u) {
                    reserved_births.push_back(pos);
                }

                return growth == EGrowth::clear;
            };
            // Capture only chunks actually written, bounded by this tick's
            // 64-cell budget, regardless of the number of queued errands.
            PPR_RETURN_ERROR_ON_FAIL(
                ColonyEdits, advanceErrands(
                                 grid(), m_registry, scratch, candidate.m_touched, kErrandCellsPerTick,
                                 contentCatalog(), std23::function_ref<std::error_code(sim::ChunkPos)>{capture},
                                 std23::function_ref<Expected<bool>(sim::GlobalCellPos, sim::Cell, sim::Cell)>{admit}));
            if (growth == EGrowth::pending) {
                return {};
            }
        }

        for (auto &row: candidate.m_errands) {
            row.m_candidate = m_registry.get<BuildErrand>(row.m_entity)->m_progress;
            m_registry.get<BuildErrand>(row.m_entity)->m_progress = row.m_original;
        }

        for (auto &chunk: candidate.m_chunks) {
            grid().exchangeChunk(chunk);
        }

        restore = false;
        PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, collectNetWrites(candidate));
        const bool progress_changed = std::ranges::any_of(
            candidate.m_errands, [](const ErrandProgress &row) { return row.m_original != row.m_candidate; });
        if (candidate.m_writes.empty() and not progress_changed and candidate.m_dug == 0u) {
            m_held_errand_tail = growth == EGrowth::deferred or (m_held_errand_tail and growth != EGrowth::occupied);
            if (growth == EGrowth::occupied) {
                ++m_occupancy_stats.m_refusals;
                m_edit_rejection = std::make_error_code(std::errc::device_or_resource_busy);
            }

            if (candidate.m_has_dig) {
                m_pending_digs.erase(m_pending_digs.begin());
            }

            return {};
        }

        if (m_matter_runtime != nullptr and not candidate.m_writes.empty()) {
            auto matter = prepareMatterTerrainEdit(*m_matter, grid(), candidate.m_chunks, *contentCatalog(), true);
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, matter);
            PPR_ASSERT(matter->has_value());

            auto &working = **matter;
            candidate.m_rows_changed = working.m_next_id != m_matter->m_next_id;
            if (candidate.m_rows_changed and m_update->m_paused_edit and not m_update->m_running_edit) {
                const auto prior = ensureOccupancy();
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, prior);
                if (*prior == EGrowth::pending) {
                    return {};
                }
            }

            // Resident-only edits retain the stale CPU mirror and upload only
            // their suffix. A current mirror can also install the exact births.
            if (m_cpu_particles_current and candidate.m_rows_changed) {
                std::array<Array<sim::MatterParticle>, sim::kChunkCount> rows{};
                for (const auto records:
                    {std::span<const sim::MatterParticle>{working.m_records},
                        std::span<const sim::MatterParticle>{working.m_gas}}) {
                    for (const auto &record: records) {
                        const sim::GlobalCellPos position{
                            std::min(static_cast<u32>(record.m_x_m / working.m_cell_metres), working.m_world_edge - 1u),
                            std::min(
                                static_cast<u32>(record.m_y_m / working.m_cell_metres), working.m_world_edge - 1u)};
                        rows[sim::chunkIndexOf(sim::chunkOf(position))].push_back(record);
                    }
                }

                sim::MatterParticleSnapshot snapshot{.m_next_id = working.m_next_id};
                for (u32 index = 0u; index < sim::kChunkCount; ++index) {
                    if (rows[index].empty()) {
                        continue;
                    }

                    std::ranges::sort(rows[index], {}, &sim::MatterParticle::m_id);
                    snapshot.m_chunks.push_back(
                        {{index % sim::kChunksPerEdge, index / sim::kChunksPerEdge},
                            std::make_shared<const Array<sim::MatterParticle>>(std::move(rows[index]))});
                }

                PPR_RETURN_ERROR_ON_FAIL(
                    ColonyEdits, candidate.m_moving_particles.restoreMoving(
                                     snapshot, preparedWorld()->generated().m_plan.recipe().m_materials,
                                     working.m_cell_metres, working.m_thickness_metres, working.m_world_edge));
            }

            candidate.m_matter = std::move(working);
        } else if (not candidate.m_chunks.empty()) {
            auto particles = m_colony.particles().prepareTerrainEdit(grid(), candidate.m_chunks, 1.0 / cellsPerMetre());
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, particles);
            candidate.m_particles = std::move(*particles);
            candidate.m_rows_changed = not candidate.m_particles.empty();
        }

        for (const auto pos: candidate.m_touched) {
            u64 revision = 1u;
            for (const auto &row: m_present_revision_history) {
                if (row.m_pos == pos) {
                    revision = row.m_revision + 1u;
                    break;
                }
            }
            PPR_RETURN_ERROR_ON_FAIL(
                ColonyEdits, revision != 0u ? std::error_code{} : std::make_error_code(std::errc::value_too_large));
            candidate.m_manifest.push_back({pos, revision});
        }

        m_held_errand_tail = growth == EGrowth::deferred or (m_held_errand_tail and growth != EGrowth::occupied);
        if (growth == EGrowth::occupied) {
            ++m_occupancy_stats.m_refusals;
            m_edit_rejection = std::make_error_code(std::errc::device_or_resource_busy);
        }

        m_edit.emplace(std::move(candidate));
        // The admitted command belongs to the candidate, so later bounded
        // FIFO overflow cannot evict it or make settlement pop another dig.
        if (m_edit->m_has_dig) {
            m_pending_digs.erase(m_pending_digs.begin());
        }

        PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, prepareEditColliders());

        if (not m_matter_runtime) {
            while (m_edit) {
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, prepareEditColliders());
            }
        }

        return {};
    }

    // ------------------------------------------------------------------
    // edit colliders
    // ------------------------------------------------------------------

    std::error_code ColonyDriver::applyTerrainWrites(const std::span<const SlabCellWrite> writes) {
        PPR_ASSERT(m_terrain_slab and m_update and m_update->m_phase == EUpdatePhase::writer);
        Array<u32> changed_duals;
        const auto edits = m_terrain_slab->applyFromMirror(writes, changed_duals);
        PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, edits);
        PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, refreshBlockColliders(changed_duals));

        const u64 revision = m_terrain_revision + 1u;
        for (const auto range: edits->m_static_ranges) {
            for (u32 word = range.m_first_word; word < range.m_first_word + range.m_count; ++word) {
                m_slab_dirty_words.insert_or_assign(word, revision);
            }
        }

        for (const auto &block: edits->m_blocks) {
            m_slab_dirty_blocks.insert_or_assign(block.m_block_id, revision);
        }

        return {};
    }

    std::error_code ColonyDriver::prepareEditColliders() {
        PPR_ASSERT(m_edit.has_value());
        auto &edit = *m_edit;
        PPR_ASSERT(m_update and m_update->m_mode == EUpdateMode::edit_only);
        if (m_update->m_phase == EUpdatePhase::preflight) {
            const hal::ProfileScope scope{"Colony.Edits.ApplyBatch"};
            const bool revision_available = (not edit.m_rows_changed or
                                                m_particle_epoch != std::numeric_limits<u64>::max()) and
                                            (not edit.m_gas_changed or m_gas_token != std::numeric_limits<u64>::max());
            PPR_RETURN_ERROR_ON_FAIL(
                ColonyEdits,
                failUpdate(revision_available ? std::error_code{} : std::make_error_code(std::errc::value_too_large)));
            const bool paused_append = m_update->m_paused_edit and
                                       not m_update->m_running_edit and
                                       edit.m_rows_changed and
                                       not edit.m_replace_inventory;
            m_update->m_device_work = not edit.m_matter ? EDeviceWork::no_gpu_work
                                      : paused_append   ? EDeviceWork::append_in_place
                                                        : EDeviceWork::upload_only;

            m_present_dirty.reserve(m_present_dirty.size() + edit.m_manifest.size());
            m_present_revision_history.reserve(m_present_revision_history.size() + edit.m_manifest.size());
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, failUpdate(sealUpdate()));

            for (auto &chunk: edit.m_chunks) {
                grid().exchangeChunk(chunk);
            }

            for (const auto &row: edit.m_errands) {
                m_registry.get<BuildErrand>(row.m_entity)->m_progress = row.m_candidate;
            }

            if (not edit.m_writes.empty()) {
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, failUpdate(applyTerrainWrites(edit.m_writes)));
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, failUpdate(wakeBodiesNearEdit(edit.m_touched)));
            }
        }

        if (m_update->m_phase == EUpdatePhase::writer and edit.m_matter) {
            Array<u32> words;
            EMatterEditKind kind = edit.m_replace_inventory ? EMatterEditKind::particle_replace
                                                            : EMatterEditKind::particle_append;
            if (not edit.m_inventory_only) {
                Array<u16> solids;
                for (const auto &material: contentCatalog()->materials()) {
                    if (material.m_representation == EMaterialRepresentation::terrain and
                        material.m_phase == EMaterialPhase::solid) {
                        solids.push_back(material.m_numeric_id);
                    }
                }

                auto terrain = makeMatterTerrain(grid(), solids);
                if (not terrain) {
                    PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, failUpdate(terrain.error()));
                }

                words = std::move(*terrain);
                kind = EMatterEditKind::terrain_append;
            }

            std::optional<matter::GpuOccupancyMap> prior;
            if (m_update->m_device_work == EDeviceWork::append_in_place) {
                PPR_ASSERT(m_numerical_occupancy and m_numerical_occupancy->m_source == occupancySource());
                prior = std::exchange(m_numerical_occupancy, std::nullopt);
            }

            auto request = m_matter_runtime->beginResidentEdit(
                m_update->m_ticket, m_update->m_numerical_source, *edit.m_matter, m_matter->m_profile.m_particle_count,
                std::move(words), kind, std::move(prior));
            if (not request) {
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, failUpdate(request.error()));
            }

            m_matter_request = *request;
            m_matter_operation = EMatterOperation::edit;
            m_update->m_phase = EUpdatePhase::pending;
        }

        if (m_update->m_phase == EUpdatePhase::pending) {
            auto completion = m_matter_runtime->advance(*m_matter_request);
            if (not completion) {
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, failUpdate(completion.error()));
            }
            if (not *completion) {
                return {};
            }

            m_matter_request.reset();
            m_matter_operation = EMatterOperation::idle;
            auto &installed = **completion;
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, failUpdate(installed.m_execution.m_operation_error));
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, failUpdate(installed.m_execution.m_transport_error));
            PPR_RETURN_ERROR_ON_FAIL(
                ColonyEdits, failUpdate(
                                 installed.m_execution.m_ran and
                                         installed.m_update_ticket == m_update->m_ticket and
                                         installed.m_readback and
                                         installed.m_readback->m_source == m_update->m_numerical_source and
                                         installed.m_view
                                     ? std::error_code{}
                                     : std::make_error_code(std::errc::state_not_recoverable)));

            if (m_update->m_device_work == EDeviceWork::append_in_place) {
                auto successor = occupancySource();
                ++successor.m_epoch;
                successor.m_count = edit.m_matter->m_profile.m_particle_count;
                PPR_RETURN_ERROR_ON_FAIL(
                    ColonyEdits,
                    failUpdate(
                        installed.m_occupancy and
                                installed.m_occupancy->m_source == successor and
                                installed.m_occupancy->m_query_sequence == 0u and
                                installed.m_occupancy->m_provenance == matter::EGpuOccupancyProvenance::paused_union
                            ? std::error_code{}
                            : std::make_error_code(std::errc::state_not_recoverable)));
                m_numerical_occupancy = std::move(installed.m_occupancy);
            }

            const auto presentation_world = m_particle_view->m_world;
            m_particle_view = std::move(installed.m_view);
            m_particle_view->m_world = presentation_world;
            m_particle_view->m_joint_tick = m_tick_count;
            m_particle_ledger = std::move(installed.m_physical_ledger);
            m_matter = std::move(edit.m_matter);
            if (m_cpu_particles_current) {
                if (edit.m_rows_changed or edit.m_gas_changed) {
                    m_colony.particles() = std::move(edit.m_moving_particles);
                }

                m_snapshot_tick = m_tick_count;
            } else {
                m_matter->m_particles.clear();
            }
            m_initial_matter_baseline_valid = false;
            if (edit.m_replace_inventory) {
                m_cpu_occupancy_eligible = true;
            }
        } else {
            // An edit with no GPU work installs an empty receipt; no device
            // fence or frame acknowledgement can authorize this transition.
            m_colony.particles().commitTerrainEdit(edit.m_particles);
        }

        for (const auto &row: edit.m_manifest) {
            auto present = std::ranges::find(m_present_dirty, row.m_pos, &DirtyChunk::m_pos);
            if (present == m_present_dirty.end()) {
                m_present_dirty.push_back(row);
            } else {
                *present = row;
            }

            auto history = std::ranges::find(m_present_revision_history, row.m_pos, &DirtyChunk::m_pos);
            if (history == m_present_revision_history.end()) {
                m_present_revision_history.push_back(row);
            } else {
                *history = row;
            }
        }

        if (not edit.m_touched.empty()) {
            m_finder = Pathfinder{};
            m_dig_stats.m_last_chunks = std::move(edit.m_touched);
        }

        m_dig_stats.m_dug_total += edit.m_dug;
        if (not edit.m_writes.empty() or edit.m_rows_changed) {
            m_initial_matter_baseline_valid = false;
        }

        m_capture_awake_valid = false;
        commitEditRevisions(edit);
        commitDoorBinding_();
        m_edit.reset();
        clearMatterStall();

        m_update->m_phase = EUpdatePhase::installed;
        return releaseUpdate();
    }
}
