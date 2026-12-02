module;
#include "pP/Macros.h"
#include "Colony.Elements.h"
module game.colony.driver;
import std;

namespace pP::colony {
    PPR_DEFINE_LOG_CATEGORY(ColonyEdits, info, none)

    namespace {
        [[nodiscard]] u32 cellKey(const sim::GlobalCellPos pos) noexcept {
            return (pos.m_y << 16u) | pos.m_x;
        }

        [[nodiscard]] sim::GlobalCellPos cellPosition(const SlabCellWrite &write) noexcept {
            return {write.m_xy & 0xffffu, write.m_xy >> 16u};
        }

        [[nodiscard]] SlabCellWrite cellWrite(
            const sim::GlobalCellPos pos, const sim::Cell before, const sim::Cell after) noexcept {
            return {cellKey(pos), before.m_element, after.m_element, before.m_temperature, after.m_temperature};
        }
    }

    // ------------------------------------------------------------------
    // pending edit work
    // ------------------------------------------------------------------

    bool ColonyDriver::editPending() const noexcept {
        return m_edit.has_value() or (m_pending_particle_tool and not m_held_errand_tail);
    }

    // ------------------------------------------------------------------
    // terrain brush input
    // ------------------------------------------------------------------

    namespace {
        constexpr i64 kBrushUnit = 256;
        constexpr i64 kBrushHalf = kBrushUnit / 2;
        constexpr i64 kMicrosegmentEdge = 4 * kBrushUnit;
        constexpr u32 kTerrainWrites = 256u;
        constexpr u32 kTerrainOwners = 8u;

        [[nodiscard]] i64 roundEven(const double value) noexcept {
            const auto lower = static_cast<i64>(std::floor(value));
            const double remainder = value - static_cast<double>(lower);
            return lower + static_cast<i64>(remainder > 0.5 or (remainder == 0.5 and lower % 2 != 0));
        }

        [[nodiscard]] i64 floorDiv(const i64 value, const i64 divisor) noexcept {
            return value / divisor - static_cast<i64>(value % divisor < 0);
        }

        [[nodiscard]] i32 sampleSegment(const i32 a, const i32 b, const u32 index, const u32 count) noexcept {
            const i64 numerator = static_cast<i64>(a) * (count - index) + static_cast<i64>(b) * index;
            const i64 lower = floorDiv(numerator, count);
            const i64 twice_remainder = 2 * (numerator - lower * count);
            return static_cast<i32>(
                lower + static_cast<i64>(twice_remainder > count or (twice_remainder == count and lower % 2 != 0)));
        }

        [[nodiscard]] bool validBrushMaterial(const ContentCatalog *const catalog, const u16 id) noexcept {
            if (catalog == nullptr) {
                return id != kElementVacuum and id <= kElementVent;
            }

            const auto *const material = catalog->findMaterial(id);
            return material and
                   material->m_representation == EMaterialRepresentation::terrain and
                   material->m_phase == EMaterialPhase::solid;
        }
    }

    Expected<ColonyDriver::BrushPoint> ColonyDriver::quantizeBrushPoint(const TerrainBrushPoint point) const {
        // Keep room for signed deltas and exact 64-bit interpolation even for
        // off-grid picks. The bounds of each capsule are clipped separately.
        constexpr double limit = static_cast<double>(std::numeric_limits<i32>::max() / 2) / kBrushUnit;
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyEdits, std::abs(point.m_x) <= limit and std::abs(point.m_y) <= limit
                             ? std::error_code{}
                             : std::make_error_code(std::errc::invalid_argument));

        return BrushPoint{
            static_cast<i32>(roundEven(point.m_x * kBrushUnit)), static_cast<i32>(roundEven(point.m_y * kBrushUnit))};
    }

    std::error_code ColonyDriver::refuseBrushSegment(
        const std::errc error, const u64 world, const u64 stroke, const u64 wave, const TerrainBrushPoint from,
        const TerrainBrushPoint to) noexcept {
        if (m_brush_history) {
            m_brush_history->append(
                {.m_world = world,
                    .m_stroke = stroke,
                    .m_wave = wave,
                    .m_released_sequence = m_released_boundary.m_released_sequence,
                    .m_event = TerrainBrushSegmentRefusal{from, to, error}});
        }

        ++m_brush_observation.m_refused;
        m_brush_observation.m_last_refusal = std::make_error_code(error);
        return m_brush_observation.m_last_refusal;
    }

    std::error_code ColonyDriver::beginTerrainStroke(const TerrainStrokeCommand &command) {
        const auto refuse = [&](const std::errc error) {
            return refuseBrushSegment(
                error, command.m_world, command.m_stroke, command.m_first_wave, command.m_point, command.m_point);
        };
        if (not m_timestep or
            m_stopping or
            m_matter_terminal or
            m_door_quiescing or
            m_service_door or
            m_checkpoint_draining or
            command.m_world != m_released_boundary.m_world_incarnation) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, refuse(std::errc::operation_not_permitted));
        }

        const auto point = quantizeBrushPoint(command.m_point);
        if (not point or
            command.m_stroke <= m_stroke_highwater or
            not (command.m_radius >= 0.5) or
            not (command.m_radius <= 32.0) or
            command.m_tool > ETerrainBrush::heat) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, refuse(std::errc::invalid_argument));
        }

        const auto *const catalog = contentCatalog();
        if (command.m_tool == ETerrainBrush::add or command.m_tool == ETerrainBrush::paint) {
            if (not validBrushMaterial(catalog, command.m_element) or serviceLampElement() == command.m_element) {
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, refuse(std::errc::invalid_argument));
            }
        }

        float kelvin{};
        if (command.m_tool == ETerrainBrush::heat) {
            if (not std::isfinite(command.m_kelvin)) {
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, refuse(std::errc::invalid_argument));
            }

            if (std::abs(command.m_kelvin) > 65'504.0) {
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, refuse(std::errc::result_out_of_range));
            }

            kelvin = static_cast<float>(command.m_kelvin);
        }

        closeTerrainStroke();
        m_held_brush = HeldBrush{
            {command.m_stroke, command.m_first_wave, static_cast<u32>(roundEven(command.m_radius * kBrushUnit)), kelvin,
                command.m_element, command.m_tool, command.m_spawn_debris},
            *point};
        PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, enqueueBrush(*point));
        m_stroke_highwater = command.m_stroke;
        return {};
    }

    std::error_code ColonyDriver::appendTerrainStroke(
        const u64 world, const u64 stroke, const TerrainBrushPoint point) {
        if (world != m_released_boundary.m_world_incarnation or
            not m_held_brush or
            stroke != m_held_brush->m_capture.m_stroke or
            m_stopping or
            m_matter_terminal or
            m_checkpoint_draining) {
            PPR_RETURN_ERROR_ON_FAIL(
                ColonyEdits, refuseBrushSegment(std::errc::operation_not_permitted, world, stroke, 0u, point, point));
        }

        const auto quantized = quantizeBrushPoint(point);
        if (not quantized) {
            const auto &held = *m_held_brush;
            const TerrainBrushPoint from{
                held.m_point.m_x / static_cast<double>(kBrushUnit), held.m_point.m_y / static_cast<double>(kBrushUnit)};
            const auto refusal = refuseBrushSegment(
                std::errc::invalid_argument, world, stroke, held.m_capture.m_wave, from, point);
            closeTerrainStroke();
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, refusal);
        }

        if (*quantized != m_held_brush->m_point) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, enqueueBrush(*quantized));
        }

        return {};
    }

    std::error_code ColonyDriver::enqueueBrush(const BrushPoint point) {
        auto &held = *m_held_brush;
        const auto refuse = [&](const std::errc reason) {
            const auto as_cells = [](const BrushPoint fixed) {
                return TerrainBrushPoint{
                    fixed.m_x / static_cast<double>(kBrushUnit), fixed.m_y / static_cast<double>(kBrushUnit)};
            };
            const auto refusal = refuseBrushSegment(
                reason, m_released_boundary.m_world_incarnation, held.m_capture.m_stroke, held.m_capture.m_wave,
                as_cells(held.m_point), as_cells(point));
            closeTerrainStroke();
            return refusal;
        };
        if (m_queued_bends == kMaxBrushBends) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, refuse(std::errc::no_buffer_space));
        }

        const auto dx = std::abs(static_cast<i64>(point.m_x) - held.m_point.m_x);
        const auto dy = std::abs(static_cast<i64>(point.m_y) - held.m_point.m_y);
        const auto count = static_cast<u32>(
            std::max<i64>(1, (std::max(dx, dy) + kMicrosegmentEdge - 1) / kMicrosegmentEdge));
        const auto limit = std::numeric_limits<u64>::max();
        if (held.m_capture.m_wave > limit - count or m_terrain_work_sequence == limit) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, refuse(std::errc::value_too_large));
        }

        const BrushSegment segment{
            .m_capture = held.m_capture, .m_start = held.m_point, .m_end = point, .m_count = count};
        m_terrain_work.push_back({++m_terrain_work_sequence, segment});
        ++m_queued_bends;
        held.m_point = point;
        held.m_capture.m_wave += count;
        if (m_brush_history) {
            m_brush_history->m_held_tail = m_terrain_work_sequence;
        }

        clearMatterStall();
        return {};
    }

    void ColonyDriver::closeTerrainStroke() noexcept {
        if (m_brush_history and m_held_brush and m_brush_history->m_held_tail != 0u) {
            m_brush_history->append(
                {.m_world = m_released_boundary.m_world_incarnation,
                    .m_stroke = m_held_brush->m_capture.m_stroke,
                    .m_released_sequence = m_released_boundary.m_released_sequence,
                    .m_event = TerrainBrushStrokeRelease{
                        m_brush_history->m_held_tail, m_held_brush->m_capture.m_wave}});
            m_brush_history->m_held_tail = 0u;
        }

        m_held_brush.reset();
    }

    void ColonyDriver::releaseTerrainStroke(const u64 world, const u64 stroke) noexcept {
        if (world == m_released_boundary.m_world_incarnation and
            m_held_brush and
            stroke == m_held_brush->m_capture.m_stroke) {
            closeTerrainStroke();
        }
    }

    void ColonyDriver::cancelTerrainStroke(const u64 world, const u64 stroke) noexcept {
        if (world != m_released_boundary.m_world_incarnation or m_checkpoint_draining) {
            return;
        }

        releaseTerrainStroke(world, stroke);
        if (m_brush_history and not m_terrain_work.empty()) {
            const auto &work = m_terrain_work.front();
            const auto *const brush = std::get_if<BrushSegment>(&work.m_command);
            if (brush and brush->m_capture.m_stroke == stroke) {
                if (m_edit and m_edit->m_work and m_edit->m_work->m_sequence == work.m_sequence) {
                    // This slice is still entitled to commit. Mark only its
                    // remaining cursor as discarded when that happens.
                    m_brush_history->m_discarded_segment = work.m_sequence;
                } else if (brush->m_micro_ready) {
                    const auto &bounds = brush->m_bounds;
                    m_brush_history->append(
                        {.m_world = world,
                            .m_stroke = stroke,
                            .m_wave = brush->m_capture.m_wave + brush->m_index,
                            .m_segment = work.m_sequence,
                            .m_released_sequence = m_released_boundary.m_released_sequence,
                            .m_event = TerrainBrushWaveRelease{
                                {bounds.m_left, bounds.m_bottom}, bounds.m_width, bounds.m_height, work.m_apply.m_index,
                                work.m_apply.m_index, brush->m_select.m_index, ETerrainWaveRemainder::discarded}});
                }
            }
        }

        const auto removed = std::erase_if(m_terrain_work, [stroke](const TerrainWork &work) {
            const auto *const segment = std::get_if<BrushSegment>(&work.m_command);
            return segment and segment->m_capture.m_stroke == stroke;
        });
        m_queued_bends -= static_cast<u32>(removed);
    }

    TerrainBrushObservation ColonyDriver::terrainBrushObservation() const noexcept {
        auto result = m_brush_observation;
        result.m_world = m_released_boundary.m_world_incarnation;
        result.m_held_stroke = m_held_brush ? m_held_brush->m_capture.m_stroke : 0u;
        result.m_queued_bends = m_queued_bends;
        const auto *const front = m_terrain_work.empty() ? nullptr
                                                         : std::get_if<BrushSegment>(&m_terrain_work.front().m_command);
        result.m_erosion_frozen = front and front->m_frozen;
        return result;
    }

    // ------------------------------------------------------------------
    // terrain brush exercise history
    // ------------------------------------------------------------------

    void ColonyDriver::TerrainBrushHistory::append(const TerrainBrushHistoryRecord &record) noexcept {
        if (m_count == m_records.size()) {
            ++m_dropped;
            return;
        }

        m_records[m_count++] = record;
    }

    std::error_code ColonyDriver::setTerrainBrushHistoryEnabled(const bool enabled) {
        if (enabled == static_cast<bool>(m_brush_history)) {
            return {};
        }

        PPR_RETURN_ERROR_ON_FAIL(
            ColonyEdits, not m_update and not m_edit and not m_held_brush and m_terrain_work.empty()
                             ? std::error_code{}
                             : std::make_error_code(std::errc::device_or_resource_busy));

        if (enabled) {
            m_brush_history = std::make_unique<TerrainBrushHistory>();
        } else {
            m_brush_history.reset();
        }

        return {};
    }

    TerrainBrushHistoryView ColonyDriver::terrainBrushHistory() const noexcept {
        if (not m_brush_history) {
            return {};
        }

        const auto &history = *m_brush_history;
        return {std::span{history.m_records}.first(history.m_count), history.m_dropped};
    }

    void ColonyDriver::resetTerrainInput() noexcept {
        m_terrain_work.clear();
        m_held_brush.reset();
        m_brush_history.reset();
        m_brush_observation = {};
        m_stationary_erosion_tick.reset();
        m_terrain_work_sequence = 0u;
        m_stroke_highwater = 0u;
        m_terrain_progress = 0u;
        m_queued_bends = 0u;
        m_checkpoint_draining = false;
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
                                 m_terrain_work.empty() and
                                 not m_matter_terminal
                             ? std::error_code{}
                             : std::make_error_code(std::errc::operation_not_permitted));

        m_door_quiescing = true;
        clearPlayerCommand();
        closeTerrainStroke();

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
                                 m_terrain_work.empty() and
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

        if (target == EServiceBayTarget::door) {
            for (u32 y = 7u; y <= 13u; ++y) {
                const auto original = grid().getCell({36u, y});
                PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, original);
                PPR_RETURN_UNEXPECTED_ON_FAIL(
                    ColonyEdits, original->m_element == (m_service_door_closed ? material->m_numeric_id : 0u)
                                     ? std::error_code{}
                                     : std::make_error_code(std::errc::state_not_recoverable));
                candidate.m_writes.push_back(cellWrite(
                    {36u, y}, *original, {value ? material->m_numeric_id : u16{0u}, original->m_temperature}));
            }
        } else {
            // Both switching and relocation require the dedicated row to
            // represent exactly the four cells at the committed slot.
            const auto *const lamp = contentCatalog()->findMaterial("showcase_amber_lamp");
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                ColonyEdits, lamp and lamp->m_representation == EMaterialRepresentation::terrain
                                 ? std::error_code{}
                                 : std::make_error_code(std::errc::invalid_argument));

            const u32 source_x = m_service_lamp_position == EServiceLampPosition::original ? 30u : 37u;
            for (u32 y = 16u; y <= 17u; ++y) {
                for (u32 dx = 0u; dx < 2u; ++dx) {
                    const auto source = grid().getCell({source_x + dx, y});
                    PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, source);
                    PPR_RETURN_UNEXPECTED_ON_FAIL(
                        ColonyEdits, source->m_element == lamp->m_numeric_id
                                         ? std::error_code{}
                                         : std::make_error_code(std::errc::state_not_recoverable));
                }
            }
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

                    candidate.m_writes.push_back(cellWrite({source_x + dx, y}, *source, *destination));
                    candidate.m_writes.push_back(cellWrite({destination_x + dx, y}, *destination, *source));
                }
            }
        }

        std::ranges::sort(candidate.m_writes, {}, &SlabCellWrite::m_xy);
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, describeTerrainEdit(candidate));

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
        }

        if (not m_door_backlog) {
            m_door_backlog = std::array{std::exchange(m_held_slices, 0u), std::exchange(m_pending_single_steps, 0u)};
        }
        m_door_quiescing = true;

        m_edit.emplace(std::move(candidate));
        m_service_door.emplace(std::move(binding));
        clearPlayerCommand();
        closeTerrainStroke();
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
                if (*clear != EGrowth::clear) {
                    ++m_occupancy_stats.m_refusals;
                    const auto rejected = cancelServiceDoor(revision);
                    PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, rejected);
                    PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, std::errc::device_or_resource_busy);
                }

                PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, stageServiceWrites(*m_edit));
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

        // Destroy can free debris capacity without changing any cell in a
        // frozen wave. Spawn remains ordered behind existing terrain input.
        if (not captureOwnerIdle() or
            m_checkpoint_draining or
            m_door_quiescing or
            (spawn and (not m_terrain_work.empty() or m_held_brush)) or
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

    std::error_code ColonyDriver::runHeldTicks(const bool yield_after_matter_release) {
        while (m_held_slices != 0u) {
            const bool single_step = m_update ? m_update->m_single_step : m_pending_single_steps != 0u;
            if (m_matter_pending) {
                const auto finished = finishMatterPhysics();
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, finished);
                if (not *finished or yield_after_matter_release) {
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

    std::error_code ColonyDriver::describeTerrainEdit(EditCandidate &edit) const {
        if (edit.m_writes.empty()) {
            return {};
        }

        const auto limit = std::numeric_limits<u64>::max();
        PPR_RETURN_ERROR_ON_FAIL(
            ColonyEdits, m_terrain_revision != limit and
                                 (not m_matter_runtime or (m_matter->m_identity.m_terrain_revision != limit and
                                                              m_matter->m_identity.m_publication != limit))
                             ? std::error_code{}
                             : std::make_error_code(std::errc::value_too_large));

        const auto *const catalog = contentCatalog();
        std::bitset<sim::kChunkCount> touched;
        for (const auto &write: edit.m_writes) {
            const auto pos = sim::chunkOf(cellPosition(write));
            const auto index = sim::chunkIndexOf(pos);
            if (not touched.test(index)) {
                touched.set(index);
                edit.m_touched.push_back(pos);
            }

            const bool changed = catalog ? catalog->staticCoverage(write.m_old_id) !=
                                               catalog->staticCoverage(write.m_new_id)
                                         : (write.m_old_id == 0u) != (write.m_new_id == 0u);
            edit.m_coverage_changed = edit.m_coverage_changed or changed;
        }

        for (const auto pos: edit.m_touched) {
            const auto found = std::ranges::find(m_present_revision_history, pos, &DirtyChunk::m_pos);
            const u64 previous = found == m_present_revision_history.end() ? 0u : found->m_revision;
            PPR_RETURN_ERROR_ON_FAIL(
                ColonyEdits, previous != limit ? std::error_code{} : std::make_error_code(std::errc::value_too_large));
            edit.m_manifest.push_back({pos, previous + 1u});
        }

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
            } else if (m_colony.particles().count() != 0u) {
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
                return EGrowth::actor;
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

    // ------------------------------------------------------------------
    // bounded terrain writer
    // ------------------------------------------------------------------

    struct ColonyDriver::TerrainSlice {
        struct Transition {
            SlabCellWrite m_write;
            EBirthPolicy m_birth;
        };

        EditCandidate &m_edit;
        TerrainBrushHistory *const m_history;
        u64 m_observed_segment{};
        std::map<u32, SlabCellWrite> m_net{};
        Array<Transition> m_transitions{};
        Array<sim::GlobalCellPos> m_birth_positions{};
        std::array<u32, kTerrainOwners> m_owners{};
        EGrowth m_build_growth{EGrowth::clear};

        TerrainSlice(EditCandidate &edit, TerrainBrushHistory *const history) : m_edit(edit), m_history(history) {
            if (m_history) {
                m_history->m_staged_count = 0u;
                m_history->m_staged_dropped = 0u;
                m_history->m_discarded_segment = 0u;
                m_edit.m_observes_terrain = true;
            }
        }

        void observe(const auto &event) noexcept {
            if (m_history->m_staged_count == m_history->m_staged.size()) {
                ++m_history->m_staged_dropped;
                return;
            }

            m_history->m_staged[m_history->m_staged_count++] = {
                .m_stroke = m_observed_segment != 0u ? m_edit.m_brush_stroke : 0u,
                .m_wave = m_observed_segment != 0u ? m_edit.m_brush_wave : 0u,
                .m_segment = m_observed_segment,
                .m_event = event};
        }

        [[nodiscard]] Expected<sim::Cell> read(const sim::ChunkGrid &grid, const sim::GlobalCellPos pos) const {
            const auto found = m_net.find(cellKey(pos));
            if (found != m_net.end()) {
                return sim::Cell{found->second.m_new_id, found->second.m_new_k};
            }

            return grid.getCell(pos);
        }

        [[nodiscard]] bool chargeVisit(const u32 limit) noexcept {
            if (m_edit.m_slice.m_visits >= limit) {
                return false;
            }

            ++m_edit.m_slice.m_visits;
            return true;
        }

        [[nodiscard]] bool chargeCell(EditCursor &cursor, const u32 width, const u32 limit) noexcept {
            if (cursor.m_index % width == 0u and not cursor.m_row_charged) {
                if (not chargeVisit(limit)) {
                    return false;
                }

                cursor.m_row_charged = true;
            }

            return chargeVisit(limit);
        }

        void advanceCell(EditCursor &cursor, const u32 width) noexcept {
            ++cursor.m_index;
            cursor.m_row_charged = cursor.m_index % width != 0u;
        }

        void refuse(const std::errc error, const sim::GlobalCellPos pos) noexcept {
            ++m_edit.m_brush_refused;
            m_edit.m_brush_refusal = std::make_error_code(error);
            if (m_history) {
                observe(TerrainBrushCellRefusal{pos, error});
            }
        }
    };

    namespace {
        [[nodiscard]] bool diggable(const ContentCatalog *const catalog, const u16 id) noexcept {
            if (id == kElementVacuum) {
                return false;
            }

            const auto *const material = catalog ? catalog->findMaterial(id) : nullptr;
            return catalog == nullptr or (material and
                                             material->m_representation == EMaterialRepresentation::terrain and
                                             material->m_phase == EMaterialPhase::solid and
                                             material->m_diggable.value_or(false));
        }

        template<class Rect>
        [[nodiscard]] bool inHalo(const Rect &rect, const sim::GlobalCellPos pos) noexcept {
            return rect.m_width != 0u and
                   rect.m_height != 0u and
                   pos.m_x + 1u >= rect.m_left and
                   pos.m_y + 1u >= rect.m_bottom and
                   pos.m_x <= rect.m_left + rect.m_width and
                   pos.m_y <= rect.m_bottom + rect.m_height;
        }

        template<class Point>
        [[nodiscard]] bool capsuleContains(
            const Point a, const Point b, const sim::GlobalCellPos pos, const i64 radius_twice) noexcept {
            const i64 px = static_cast<i64>(pos.m_x) * kBrushUnit + kBrushHalf - a.m_x;
            const i64 py = static_cast<i64>(pos.m_y) * kBrushUnit + kBrushHalf - a.m_y;
            const i64 dx = static_cast<i64>(b.m_x) - a.m_x;
            const i64 dy = static_cast<i64>(b.m_y) - a.m_y;
            const i64 projection = px * dx + py * dy;
            const i64 length = dx * dx + dy * dy;
            const i64 radius_squared = radius_twice * radius_twice;
            if (projection <= 0) {
                return 4 * (px * px + py * py) <= radius_squared;
            }

            if (projection >= length) {
                return 4 * ((px - dx) * (px - dx) + (py - dy) * (py - dy)) <= radius_squared;
            }

            // Endpoints differ by at most 1024 units per axis; clipped centre
            // offsets are bounded by that extent plus the 8192-unit radius.
            const i64 cross = px * dy - py * dx;
            return 4 * cross * cross <= radius_squared * length;
        }

        template<class Point>
        [[nodiscard]] float capsuleHeatWeight(
            const Point a, const Point b, const sim::GlobalCellPos pos, const u32 radius) noexcept {
            const float px = static_cast<float>(static_cast<i64>(pos.m_x) * kBrushUnit + kBrushHalf - a.m_x);
            const float py = static_cast<float>(static_cast<i64>(pos.m_y) * kBrushUnit + kBrushHalf - a.m_y);
            const float dx = static_cast<float>(b.m_x - a.m_x);
            const float dy = static_cast<float>(b.m_y - a.m_y);
            const float length_squared = dx * dx + dy * dy;
            const float t = length_squared > 0.0f ? std::clamp((px * dx + py * dy) / length_squared, 0.0f, 1.0f) : 0.0f;
            const float x = px - t * dx, y = py - t * dy;
            const float r = static_cast<float>(radius);
            const float q = (x * x + y * y) / (r * r);

            const float rim = std::exp(-0.5f);
            return std::max(0.0f, (std::exp(-0.5f * q) - rim) / (1.0f - rim));
        }

        [[nodiscard]] u8 erosionHash(const u64 seed, const u64 stroke, const u64 wave, const sim::GlobalCellPos pos) {
            const std::array words{
                static_cast<u32>(seed), static_cast<u32>(seed >> 32u), static_cast<u32>(stroke),
                static_cast<u32>(stroke >> 32u), static_cast<u32>(wave), static_cast<u32>(wave >> 32u), pos.m_x,
                pos.m_y};
            u32 hash = 2166136261u;
            for (const u32 word: words) {
                for (u32 shift = 0u; shift < 32u; shift += 8u) {
                    hash = (hash ^ ((word >> shift) & 0xffu)) * 16777619u;
                }
            }

            return static_cast<u8>(hash);
        }
    }

    bool ColonyDriver::protectedTerrain(const sim::GlobalCellPos pos) const {
        if (const auto *const world = preparedWorld(); world and world->lightingShowcase()) {
            const bool door = pos.m_x == 36u and pos.m_y >= 7u and pos.m_y <= 13u;
            const bool lamp_slots = (pos.m_x == 30u or pos.m_x == 31u or pos.m_x == 37u or pos.m_x == 38u) and
                                    (pos.m_y == 16u or pos.m_y == 17u);
            if (door or lamp_slots) {
                return true;
            }
        }

        return false;
    }

    std::optional<u16> ColonyDriver::serviceLampElement() const noexcept {
        const auto *const world = preparedWorld();
        if (world and world->lightingShowcase()) {
            if (const auto *const lamp = world->catalog().findMaterial("showcase_amber_lamp")) {
                return lamp->m_numeric_id;
            }
        }

        return std::nullopt;
    }

    Expected<ColonyDriver::ECellEdit> ColonyDriver::applyCell(
        TerrainSlice &slice, const sim::GlobalCellPos pos, const sim::Cell expected_old, const sim::Cell replacement,
        const EBirthPolicy birth, const u32 write_limit) {
        const auto old = slice.read(grid(), pos);
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, old);
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyEdits, old->m_element == expected_old.m_element and old->m_temperature == expected_old.m_temperature
                             ? std::error_code{}
                             : std::make_error_code(std::errc::state_not_recoverable));

        const auto write = cellWrite(pos, *old, replacement);
        if (write.m_old_id == write.m_new_id and write.m_old_k == write.m_new_k) {
            return ECellEdit::skipped;
        }

        auto &usage = slice.m_edit.m_slice;
        if (usage.m_writes >= write_limit) {
            return ECellEdit::budget;
        }

        auto owners = slice.m_owners;
        u32 owner_count = usage.m_owners;
        if ((write.m_old_id == 0u) != (write.m_new_id == 0u)) {
            const auto edge = static_cast<i32>(grid().edge());
            const auto block_edge = static_cast<i32>(kSlabBlockEdge);
            const auto owner_at = [&](const i32 x, const i32 y) {
                return static_cast<u32>(y / block_edge * (edge / block_edge + 1) + x / block_edge);
            };
            const auto add_owner = [&](const u32 owner) {
                const auto charged = std::span{owners}.first(owner_count);
                if (std::ranges::find(charged, owner) != charged.end()) {
                    return true;
                }

                if (owner_count == owners.size()) {
                    return false;
                }

                owners[owner_count++] = owner;
                return true;
            };

            const auto solid = [&](const i32 x, const i32 y) {
                const sim::GlobalCellPos sample{static_cast<u32>(x), static_cast<u32>(y)};
                if (not grid().contains(sample)) {
                    return false;
                }
                if (sample.m_x == pos.m_x and sample.m_y == pos.m_y) {
                    return write.m_new_id != 0u;
                }

                const auto cell = slice.read(grid(), sample);
                PPR_ASSERT(cell.has_value());
                return cell->m_element != 0u;
            };
            const auto charge_ghost = [&](const i32 x, const i32 y, const i32 dx, const i32 dy) {
                const i32 nx = x + dx, ny = y + dy;
                if (nx < 0 or ny < 0 or nx > edge or ny > edge or owner_at(nx, ny) == owner_at(x, y)) {
                    return true;
                }

                const i32 corner_x = x - static_cast<i32>(dx <= 0);
                const i32 corner_y = y - static_cast<i32>(dy <= 0);
                const bool crossing = solid(corner_x, corner_y) !=
                                      solid(corner_x + static_cast<i32>(dy != 0), corner_y + static_cast<i32>(dx != 0));
                return not crossing or add_owner(owner_at(nx, ny));
            };

            // The four biased duals are rendered by their own blocks. An
            // orthogonal neighbour needs a ghost only at a shared crossing.
            for (i32 dy = 0; dy <= 1; ++dy) {
                for (i32 dx = 0; dx <= 1; ++dx) {
                    const i32 x = static_cast<i32>(pos.m_x) + dx;
                    const i32 y = static_cast<i32>(pos.m_y) + dy;
                    if (not add_owner(owner_at(x, y)) or
                        not charge_ghost(x, y, -1, 0) or
                        not charge_ghost(x, y, 1, 0) or
                        not charge_ghost(x, y, 0, -1) or
                        not charge_ghost(x, y, 0, 1)) {
                        return ECellEdit::budget;
                    }
                }
            }
        }

        const bool emits = birth == EBirthPolicy::debris and write.m_old_id != 0u and write.m_new_id == 0u;
        if (emits and m_matter_runtime and not matterTerrainBirthFits(*m_matter, slice.m_birth_positions.size())) {
            return ECellEdit::blocked;
        }

        const auto growth = preflightGrowth(std::span{&write, 1u}, slice.m_birth_positions);
        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, growth);
        switch (*growth) {
            case EGrowth::pending: return ECellEdit::pending;
            case EGrowth::deferred: return ECellEdit::credit;
            case EGrowth::actor: return ECellEdit::blocked;
            case EGrowth::occupied: return ECellEdit::occupied;
            case EGrowth::clear: break;
        }

        auto &net = slice.m_net.try_emplace(write.m_xy, write).first->second;
        net.m_new_id = write.m_new_id;
        net.m_new_k = write.m_new_k;
        if (net.m_old_id == net.m_new_id and net.m_old_k == net.m_new_k) {
            slice.m_net.erase(write.m_xy);
        }

        slice.m_transitions.push_back({write, emits ? EBirthPolicy::debris : EBirthPolicy::none});
        if (emits and m_matter_runtime) {
            slice.m_birth_positions.push_back(pos);
        }

        slice.m_owners = owners;
        usage.m_owners = owner_count;
        ++usage.m_writes;
        if (slice.m_history) {
            slice.observe(
                TerrainBrushWrite{
                    pos, write.m_old_id, write.m_new_id, emits and m_matter_runtime, write.m_old_k, write.m_new_k});
        }

        return ECellEdit::changed;
    }

    std::error_code ColonyDriver::stageServiceWrites(EditCandidate &edit) {
        TerrainSlice slice{edit, m_brush_history.get()};
        std::optional<u32> previous_row;
        for (const auto &write: edit.m_writes) {
            const auto pos = cellPosition(write);
            const bool row_fits = previous_row == pos.m_y or slice.chargeVisit(kTerrainVisits);
            PPR_RETURN_ERROR_ON_FAIL(
                ColonyEdits, row_fits and slice.chargeVisit(kTerrainVisits)
                                 ? std::error_code{}
                                 : std::make_error_code(std::errc::value_too_large));
            previous_row = pos.m_y;

            const auto result = applyCell(
                slice, pos, {write.m_old_id, write.m_old_k}, {write.m_new_id, write.m_new_k}, EBirthPolicy::none,
                kTerrainWrites);
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, result);
            PPR_RETURN_ERROR_ON_FAIL(
                ColonyEdits, *result == ECellEdit::changed
                                 ? std::error_code{}
                                 : std::make_error_code(
                                       *result == ECellEdit::budget ? std::errc::value_too_large
                                                                    : std::errc::device_or_resource_busy));
        }

        return {};
    }

    // ------------------------------------------------------------------
    // capsule enumeration and frozen erosion
    // ------------------------------------------------------------------

    void ColonyDriver::prepareBrushMicrosegment(BrushSegment &brush) const noexcept {
        brush.m_micro_end = {
            sampleSegment(brush.m_start.m_x, brush.m_end.m_x, brush.m_index + 1u, brush.m_count),
            sampleSegment(brush.m_start.m_y, brush.m_end.m_y, brush.m_index + 1u, brush.m_count)};
        if (brush.m_index == 0u) {
            brush.m_micro_start = brush.m_start;
        }

        const auto range = [edge = grid().edge(), radius = static_cast<i64>(brush.m_capture.m_radius)](
                               const i32 a, const i32 b) {
            const i64 lower = static_cast<i64>(std::min(a, b)) - radius - kBrushHalf;
            const i64 upper = static_cast<i64>(std::max(a, b)) + radius - kBrushHalf;
            const auto begin = static_cast<u32>(std::clamp<i64>(-floorDiv(-lower, kBrushUnit), 0, edge));
            const auto end = static_cast<u32>(std::clamp<i64>(floorDiv(upper, kBrushUnit) + 1, 0, edge));
            return std::pair{begin, end - begin};
        };
        const auto [left, width] = range(brush.m_micro_start.m_x, brush.m_micro_end.m_x);
        const auto [bottom, height] = range(brush.m_micro_start.m_y, brush.m_micro_end.m_y);

        PPR_ASSERT(width <= kErosionMaskEdge and height <= kErosionMaskEdge);
        brush.m_bounds = {left, bottom, width, height};
        brush.m_micro_ready = true;
    }

    std::error_code ColonyDriver::selectErosionWave(TerrainSlice &slice, BrushSegment &brush, const u32 visit_limit) {
        const auto *const catalog = contentCatalog();
        const auto &bounds = brush.m_bounds;
        const u32 area = bounds.m_width * bounds.m_height;
        const u64 wave = brush.m_capture.m_wave + brush.m_index;
        auto &select = brush.m_select;
        while (select.m_index < area and slice.chargeCell(select, bounds.m_width, visit_limit)) {
            const u32 x = select.m_index % bounds.m_width, y = select.m_index / bounds.m_width;
            const sim::GlobalCellPos pos{bounds.m_left + x, bounds.m_bottom + y};
            slice.advanceCell(select, bounds.m_width);
            slice.m_edit.m_work_progress = true;

            if (not capsuleContains(brush.m_micro_start, brush.m_micro_end, pos, 2 * brush.m_capture.m_radius)) {
                continue;
            }

            const auto old = slice.read(grid(), pos);
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, old);
            if (old->m_element == kElementVacuum) {
                continue;
            }
            if (not diggable(catalog, old->m_element) or protectedTerrain(pos)) {
                slice.refuse(std::errc::permission_denied, pos);
                continue;
            }

            u32 neighbours{};
            for (i32 dy = -1; dy <= 1; ++dy) {
                for (i32 dx = -1; dx <= 1; ++dx) {
                    if (dx == 0 and dy == 0) {
                        continue;
                    }

                    const sim::GlobalCellPos sample{
                        static_cast<u32>(static_cast<i32>(pos.m_x) + dx),
                        static_cast<u32>(static_cast<i32>(pos.m_y) + dy)};
                    if (not grid().contains(sample)) {
                        ++neighbours;
                        continue;
                    }

                    const auto neighbour = slice.read(grid(), sample);
                    PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, neighbour);
                    neighbours += neighbour->m_element != kElementVacuum ? 1u : 0u;
                }
            }

            if (neighbours == 8u) {
                continue;
            }

            const bool inner = capsuleContains(brush.m_micro_start, brush.m_micro_end, pos, brush.m_capture.m_radius);
            if (neighbours < 4u or erosionHash(m_seed, brush.m_capture.m_stroke, wave, pos) < (inner ? 192u : 96u)) {
                const u32 bit = y * kErosionMaskEdge + x;
                m_erosion_mask[bit / 8u] |= static_cast<u8>(1u << (bit % 8u));
            }
        }

        return {};
    }

    std::error_code ColonyDriver::consumeTerrainWork(
        TerrainSlice &slice, const u32 visit_limit, const u32 write_limit) {
        if (m_terrain_work.empty() or m_terrain_work.front().m_sequence != m_update->m_terrain_prefix) {
            return {};
        }

        auto &edit = slice.m_edit;
        auto &work = edit.m_work.emplace(m_terrain_work.front());
        work.m_growth_wait = false;
        auto *const brush = std::get_if<BrushSegment>(&work.m_command);
        const auto *const catalog = contentCatalog();
        const auto tool = brush ? brush->m_capture.m_tool : ETerrainBrush::erase;
        const bool eroding = tool == ETerrainBrush::erode;

        if (brush) {
            edit.m_brush_stroke = brush->m_capture.m_stroke;
            edit.m_brush_wave = brush->m_capture.m_wave + brush->m_index;
        }

        if (slice.m_history) {
            slice.m_observed_segment = work.m_sequence;
        }
        PPR_DEFER {
            slice.m_observed_segment = 0u;
        };

        // A rectangle and a clipped capsule share the same row-major cursor.
        // Completing a frozen wave ends its slice, so a retried preflight
        // never needs two masks and cannot overwrite a retained wave's bits.
        for (;;) {
            EditRect bounds{};
            const bool resumed = slice.m_history and brush and brush->m_micro_ready;
            if (not brush) {
                const auto &dig = std::get<PendingDig>(work.m_command);
                bounds = {dig.m_min.m_x, dig.m_min.m_y, dig.m_width, dig.m_height};
            } else {
                if (not brush->m_micro_ready) {
                    if (not slice.chargeVisit(visit_limit)) {
                        return {};
                    }

                    prepareBrushMicrosegment(*brush);
                    edit.m_work_progress = true;

                    if (eroding) {
                        m_erosion_mask.fill(0u);
                        brush->m_frozen = true;
                    }
                }

                bounds = brush->m_bounds;
                edit.m_brush_wave = brush->m_capture.m_wave + brush->m_index;
            }

            const auto position = [&bounds](const u32 index) {
                return sim::GlobalCellPos{
                    bounds.m_left + index % bounds.m_width, bounds.m_bottom + index / bounds.m_width};
            };
            const u32 area = bounds.m_width * bounds.m_height;
            auto &apply = work.m_apply;
            const u32 apply_begin = apply.m_index;
            bool completed = false;
            PPR_DEFER {
                if (slice.m_history and brush and (resumed or not completed)) {
                    slice.observe(
                        TerrainBrushWaveRelease{
                            {bounds.m_left, bounds.m_bottom}, bounds.m_width, bounds.m_height, apply_begin,
                            completed ? area : apply.m_index, completed and eroding ? area : brush->m_select.m_index,
                            completed ? ETerrainWaveRemainder::completed : ETerrainWaveRemainder::retained, resumed});
                }
            };

            if (eroding) {
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, selectErosionWave(slice, *brush, visit_limit));
                if (brush->m_select.m_index != area) {
                    return {};
                }
            }

            while (apply.m_index < area and slice.chargeCell(apply, bounds.m_width, visit_limit)) {
                const u32 index = apply.m_index;
                const auto pos = position(index);
                const auto advance = [&] {
                    slice.advanceCell(apply, bounds.m_width);
                    edit.m_work_progress = true;
                };
                const u32 bit = (index / bounds.m_width) * kErosionMaskEdge + index % bounds.m_width;
                if (eroding
                        ? (m_erosion_mask[bit / 8u] & (1u << (bit % 8u))) == 0u
                        : brush and not capsuleContains(
                                        brush->m_micro_start, brush->m_micro_end, pos, 2 * brush->m_capture.m_radius)) {
                    advance();
                    continue;
                }

                const auto old = slice.read(grid(), pos);
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, old);
                auto replacement = *old;
                switch (tool) {
                    case ETerrainBrush::erase:
                    case ETerrainBrush::erode: replacement.m_element = kElementVacuum; break;
                    case ETerrainBrush::add:
                        if (old->m_element == kElementVacuum) {
                            replacement.m_element = brush->m_capture.m_element;
                        }
                        break;
                    case ETerrainBrush::paint: replacement.m_element = brush->m_capture.m_element; break;
                    case ETerrainBrush::heat:
                        if (old->m_element != kElementVacuum) {
                            const float weight = capsuleHeatWeight(
                                brush->m_micro_start, brush->m_micro_end, pos, brush->m_capture.m_radius);
                            const float temperature = std::clamp(
                                old->m_temperature + brush->m_capture.m_kelvin * weight, 1.0f, 65'504.0f);

                            // Compare the published binary16 value, not an
                            // unrepresentable sub-half increment.
                            const auto packed = lighting::packCell(old->m_element, static_cast<double>(temperature));
                            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, packed);
                            const auto previous = lighting::packCell(
                                old->m_element, static_cast<double>(old->m_temperature));
                            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, previous);

                            if (*packed != *previous) {
                                replacement.m_temperature = temperature;
                            }
                        }
                        break;
                }

                if (old->m_element == replacement.m_element and old->m_temperature == replacement.m_temperature) {
                    advance();
                    continue;
                }

                const bool editable = old->m_element == kElementVacuum or diggable(catalog, old->m_element);
                if (not editable or protectedTerrain(pos) or reservedForErrand(m_registry, pos)) {
                    slice.refuse(std::errc::permission_denied, pos);
                    advance();
                    continue;
                }

                // Only erosion offers a debris toggle. Erase/dig keep their
                // established birth policy, including commands with flag=false.
                const auto birth = eroding and not brush->m_capture.m_spawn_debris ? EBirthPolicy::none
                                                                                   : EBirthPolicy::debris;
                const auto result = applyCell(slice, pos, *old, replacement, birth, write_limit);
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, result);
                switch (*result) {
                    case ECellEdit::budget:
                    case ECellEdit::pending: return {};
                    case ECellEdit::credit: work.m_growth_wait = true; return {};
                    case ECellEdit::blocked: slice.refuse(std::errc::device_or_resource_busy, pos); return {};
                    case ECellEdit::occupied:
                        slice.refuse(std::errc::device_or_resource_busy, pos);
                        if (m_checkpoint_draining) {
                            return {};
                        }
                        break;
                    case ECellEdit::changed:
                        edit.m_dug += replacement.m_element == kElementVacuum and old->m_element != kElementVacuum ? 1u
                                                                                                                   : 0u;
                        break;
                    case ECellEdit::skipped: break;
                }

                advance();
            }

            if (apply.m_index != area) {
                return {};
            }

            completed = true;
            edit.m_work_progress = true;
            if (not brush or ++brush->m_index == brush->m_count) {
                edit.m_work_done = true;
                return {};
            }

            brush->m_micro_start = brush->m_micro_end;
            brush->m_micro_ready = false;
            brush->m_frozen = false;
            brush->m_select = {};
            apply = {};
            if (eroding) {
                return {};
            }
        }
    }

    std::error_code ColonyDriver::planBuildEdits(TerrainSlice &slice) {
        const u32 write_limit = std::min(kTerrainWrites, slice.m_edit.m_slice.m_writes + kErrandCellsPerTick);
        const auto lamp = serviceLampElement();
        const auto visit = [&](const bool row_setup) {
            return (not row_setup or slice.chargeVisit(kTerrainVisits)) and slice.chargeVisit(kTerrainVisits);
        };
        const auto read = [&](const sim::GlobalCellPos pos) { return slice.read(grid(), pos); };
        const auto write = [&](const sim::GlobalCellPos pos, const sim::Cell old_cell,
                               const sim::Cell new_cell) -> Expected<EErrandCell> {
            const auto *const work = slice.m_edit.m_work          ? &*slice.m_edit.m_work
                                     : not m_terrain_work.empty() ? &m_terrain_work.front()
                                                                  : nullptr;
            const auto *const brush = work ? std::get_if<BrushSegment>(&work->m_command) : nullptr;
            if (brush and brush->m_frozen and not slice.m_edit.m_work_done and inHalo(brush->m_bounds, pos)) {
                return EErrandCell::defer_errand;
            }

            if (protectedTerrain(pos) or lamp == new_cell.m_element) {
                return EErrandCell::skip;
            }

            const auto result = applyCell(slice, pos, old_cell, new_cell, EBirthPolicy::debris, write_limit);
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyEdits, result);
            switch (*result) {
                case ECellEdit::changed: return EErrandCell::changed;
                case ECellEdit::skipped: return EErrandCell::skip;
                case ECellEdit::credit: slice.m_build_growth = EGrowth::deferred; break;
                case ECellEdit::occupied:
                    slice.m_build_growth = EGrowth::occupied;
                    if (slice.m_history) {
                        slice.observe(TerrainBrushCellRefusal{pos, std::errc::device_or_resource_busy});
                    }
                    break;
                case ECellEdit::pending: slice.m_build_growth = EGrowth::pending; break;
                case ECellEdit::blocked: return EErrandCell::defer_errand;
                case ECellEdit::budget: break;
            }

            return EErrandCell::wait;
        };
        const auto save = [&](const sim::Entity entity, const u32 progress) {
            slice.m_edit.m_errands.push_back({entity, progress});
        };
        return planErrands(m_registry, grid().edge(), kErrandCellsPerTick, contentCatalog(), visit, read, write, save);
    }

    std::error_code ColonyDriver::prepareEdit(const bool advance_build) {
        PPR_DEFER {
            if (not m_edit and
                not m_occupancy_query and
                m_snapshot_phase == ESnapshotPhase::idle and
                m_update and
                m_update->m_phase == EUpdatePhase::preflight) {
                m_update.reset();
            }
        };

        if (m_held_errand_tail and liveErrandCount(m_registry) == 0u) {
            m_held_errand_tail = false;
        }

        const auto *const front = m_terrain_work.empty() ? nullptr
                                                         : std::get_if<BrushSegment>(&m_terrain_work.front().m_command);
        const bool frozen = front and front->m_frozen;
        if (m_pending_particle_tool and not m_held_errand_tail) {
            return prepareParticleTool();
        }

        if (advance_build and
            not m_update and
            m_terrain_work.empty() and
            m_held_brush and
            m_held_brush->m_capture.m_tool == ETerrainBrush::erode and
            m_stationary_erosion_tick != m_tick_count) {
            m_stationary_erosion_tick = m_tick_count;
            const auto admitted = enqueueBrush(m_held_brush->m_point);
            if (admitted) {
                // Input admission already recorded the refusal and closed the hold.
                m_edit_rejection = admitted;
            }
        }

        const bool has_build = advance_build and liveErrandCount(m_registry) != 0u;
        if (not has_build and m_terrain_work.empty()) {
            return {};
        }

        PPR_RETURN_ERROR_ON_FAIL(
            ColonyEdits, not m_matter or m_matter_runtime ? std::error_code{}
                                                          : std::make_error_code(std::errc::operation_not_permitted));

        if (not m_update) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, admitUpdate(EUpdateMode::edit_only));
            m_update->m_running_edit = advance_build;
            const bool waits_for_growth = front and (front->m_capture.m_tool == ETerrainBrush::add or
                                                        front->m_capture.m_tool == ETerrainBrush::paint);
            if (not m_terrain_work.empty() and
                (not m_held_errand_tail or frozen or (not advance_build and not waits_for_growth))) {
                m_update->m_terrain_prefix = m_terrain_work.front().m_sequence;
            }
        }

        const hal::ProfileScope scope{"Colony.Edits.PlanSlice"};
        EditCandidate candidate{};
        TerrainSlice slice{candidate, m_brush_history.get()};
        const bool brush_waiting = not m_terrain_work.empty() and m_terrain_work.front().m_growth_wait;
        const bool build_first = has_build and (m_held_errand_tail or (not brush_waiting and m_tick_count % 2u != 0u));
        if (build_first) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, planBuildEdits(slice));
        }

        if (not m_occupancy_query) {
            const bool reserve = has_build and not build_first;
            PPR_RETURN_ERROR_ON_FAIL(
                ColonyEdits, consumeTerrainWork(
                                 slice, reserve ? kTerrainVisits - 2u * kErrandCellsPerTick : kTerrainVisits,
                                 reserve ? kTerrainWrites - kErrandCellsPerTick : kTerrainWrites));
        }

        if (has_build and not build_first and not m_occupancy_query) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, planBuildEdits(slice));
        }

        if (m_occupancy_query) {
            return {};
        }

        candidate.m_writes.reserve(slice.m_net.size());
        for (const auto &entry: slice.m_net) {
            candidate.m_writes.push_back(entry.second);
        }

        PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, describeTerrainEdit(candidate));
        if (m_matter_runtime and not slice.m_birth_positions.empty()) {
            const auto *const catalog = contentCatalog();
            PPR_RETURN_ERROR_ON_FAIL(
                ColonyEdits,
                catalog and m_matter->m_identity.m_publication != std::numeric_limits<u64>::max()
                    ? std::error_code{}
                    : std::make_error_code(catalog ? std::errc::value_too_large : std::errc::not_supported));

            Array<SlabCellWrite> removals;
            removals.reserve(slice.m_birth_positions.size());
            for (const auto &transition: slice.m_transitions) {
                if (transition.m_birth == EBirthPolicy::debris) {
                    removals.push_back(transition.m_write);
                }
            }

            auto births = prepareMatterTerrainBirths(*m_matter, removals, *catalog);
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, births);

            candidate.m_rows_changed = not births->m_records.empty();

            // Resident-only edits retain the stale CPU mirror and upload only
            // their suffix. A current mirror can also install the exact births.
            if (m_cpu_particles_current and candidate.m_rows_changed) {
                const auto &working = *m_matter;
                std::array<Array<sim::MatterParticle>, sim::kChunkCount> rows{};
                for (const auto records:
                    {std::span<const sim::MatterParticle>{working.m_records},
                        std::span<const sim::MatterParticle>{working.m_gas},
                        std::span<const sim::MatterParticle>{births->m_records}}) {
                    for (const auto &record: records) {
                        const sim::GlobalCellPos position{
                            std::min(static_cast<u32>(record.m_x_m / working.m_cell_metres), working.m_world_edge - 1u),
                            std::min(
                                static_cast<u32>(record.m_y_m / working.m_cell_metres), working.m_world_edge - 1u)};
                        rows[sim::chunkIndexOf(sim::chunkOf(position))].push_back(record);
                    }
                }

                sim::MatterParticleSnapshot snapshot{.m_next_id = working.m_next_id + births->m_records.size()};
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

            candidate.m_births = std::move(*births);
        }

        if (has_build) {
            const bool earlier_brush_waiting = candidate.m_work and candidate.m_work->m_growth_wait;
            m_held_errand_tail = slice.m_build_growth == EGrowth::deferred and not earlier_brush_waiting;
        }
        if (slice.m_build_growth == EGrowth::occupied) {
            ++m_occupancy_stats.m_refusals;
            m_edit_rejection = std::make_error_code(std::errc::device_or_resource_busy);
        }

        if (candidate.m_writes.empty() and candidate.m_errands.empty() and not candidate.m_rows_changed) {
            commitTerrainWork(candidate);
            return {};
        }

        m_edit.emplace(std::move(candidate));
        PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, prepareEditColliders());

        if (not m_matter_runtime) {
            while (m_edit) {
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, prepareEditColliders());
            }
        }

        return {};
    }

    void ColonyDriver::commitTerrainWork(const EditCandidate &edit) noexcept {
        if (edit.m_observes_terrain) {
            auto &history = *m_brush_history;
            history.m_dropped += history.m_staged_dropped;
            for (auto &record: std::span{history.m_staged}.first(history.m_staged_count)) {
                record.m_world = m_released_boundary.m_world_incarnation;
                record.m_released_sequence = m_released_boundary.m_released_sequence;
                if (record.m_segment != 0u and record.m_segment == history.m_discarded_segment) {
                    auto *const wave = std::get_if<TerrainBrushWaveRelease>(&record.m_event);
                    if (wave and wave->m_remainder == ETerrainWaveRemainder::retained) {
                        wave->m_remainder = ETerrainWaveRemainder::discarded;
                    }
                }

                history.append(record);
            }
        }

        m_brush_observation.m_last_slice = edit.m_slice;
        if (edit.m_brush_refused != 0u) {
            m_brush_observation.m_refused += edit.m_brush_refused;
            m_brush_observation.m_last_refusal = edit.m_brush_refusal;
        }

        if (edit.m_work_progress) {
            ++m_terrain_progress;
        }

        if (edit.m_brush_stroke != 0u and edit.m_work_progress) {
            m_brush_observation.m_released_stroke = edit.m_brush_stroke;
            m_brush_observation.m_released_wave = edit.m_brush_wave;
            m_brush_observation.m_released_sequence = m_released_boundary.m_released_sequence;
            ++m_brush_observation.m_released_slices;
        }

        if (not edit.m_work or m_terrain_work.empty() or edit.m_work->m_sequence != m_terrain_work.front().m_sequence) {
            return;
        }

        if (edit.m_work_done) {
            m_queued_bends -= std::holds_alternative<BrushSegment>(edit.m_work->m_command) ? 1u : 0u;
            m_terrain_work.pop_front();
        } else {
            m_terrain_work.front() = *edit.m_work;
        }
    }

    // ------------------------------------------------------------------
    // edit colliders
    // ------------------------------------------------------------------

    std::error_code ColonyDriver::applyTerrainWrites(const EditCandidate &edit) {
        PPR_ASSERT(m_terrain_slab and edit.m_terrain and m_update and m_update->m_phase != EUpdatePhase::preflight);
        for (const auto &write: edit.m_writes) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, grid().setCell(cellPosition(write), {write.m_new_id, write.m_new_k}));
        }

        const auto &terrain = *edit.m_terrain;
        m_terrain_slab->applyPrepared(terrain);
        PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, refreshBlockColliders(terrain.m_changed_duals));
        PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, wakeBodiesNearEdit(edit.m_touched));

        const u64 revision = m_terrain_revision + 1u;
        for (const auto range: terrain.m_static.m_ranges) {
            for (u32 word = range.m_first_word; word < range.m_first_word + range.m_count; ++word) {
                m_slab_dirty_words.insert_or_assign(word, revision);
            }
        }

        for (const u32 block: terrain.m_blocks) {
            m_slab_dirty_blocks.insert_or_assign(block, revision);
        }

        return {};
    }

    std::error_code ColonyDriver::prepareEditColliders() {
        PPR_ASSERT(m_edit.has_value());
        auto &edit = *m_edit;
        PPR_ASSERT(m_update and m_update->m_mode == EUpdateMode::edit_only);
        const bool terrain_edit = not edit.m_writes.empty();
        const bool terrain_batch = terrain_edit or not edit.m_births.m_records.empty();
        const bool gpu_edit = edit.m_matter or (terrain_batch and m_matter_runtime);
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
                                       not edit.m_replace_inventory and
                                       m_numerical_occupancy and
                                       m_numerical_occupancy->m_source == occupancySource();
            m_update->m_device_work = not gpu_edit    ? EDeviceWork::no_gpu_work
                                      : paused_append ? EDeviceWork::append_in_place
                                                      : EDeviceWork::upload_only;

            m_present_dirty.reserve(m_present_dirty.size() + edit.m_manifest.size());
            m_present_revision_history.reserve(m_present_revision_history.size() + edit.m_manifest.size());
            if (terrain_edit) {
                for (const auto &write: edit.m_writes) {
                    const auto old = grid().getCell(cellPosition(write));
                    PPR_RETURN_ERROR_ON_FAIL(
                        ColonyEdits,
                        failUpdate(
                            old and old->m_element == write.m_old_id and old->m_temperature == write.m_old_k
                                ? std::error_code{}
                                : std::make_error_code(std::errc::state_not_recoverable)));
                }

                auto prepared = m_terrain_slab->prepareFromMirror(edit.m_writes);
                if (not prepared) {
                    PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, failUpdate(prepared.error()));
                }

                edit.m_terrain = std::make_shared<const SlabTerrainEdit>(std::move(*prepared));
            }

            if (terrain_batch and edit.m_rows_changed) {
                const auto births = edit.m_births.m_records.size();
                m_matter->m_records.reserve(m_matter->m_records.size() + births);
                if (m_cpu_particles_current) {
                    m_matter->m_particles.reserve(m_matter->m_particles.size() + births);
                }
            }

            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, failUpdate(sealUpdate()));
        }

        if (m_update->m_phase == EUpdatePhase::writer and gpu_edit) {
            const auto kind = terrain_edit               ? EMatterEditKind::terrain_append
                              : terrain_batch            ? EMatterEditKind::terrain_births
                              : edit.m_replace_inventory ? EMatterEditKind::particle_replace
                                                         : EMatterEditKind::particle_append;
            std::optional<matter::GpuOccupancyMap> prior;
            if (m_update->m_device_work == EDeviceWork::append_in_place) {
                PPR_ASSERT(m_numerical_occupancy and m_numerical_occupancy->m_source == occupancySource());
                prior = std::exchange(m_numerical_occupancy, std::nullopt);
            }

            auto request = m_matter_runtime->beginResidentEdit(
                m_update->m_ticket, m_update->m_numerical_source, terrain_batch ? *m_matter : *edit.m_matter,
                m_matter->m_profile.m_particle_count, edit.m_terrain, kind, std::move(prior),
                terrain_batch ? &edit.m_births : nullptr);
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
            if (installed.m_execution.m_ran and
                installed.m_update_ticket == m_update->m_ticket and
                not installed.m_execution.m_transport_error and
                not installed.m_quarantined and
                installed.m_execution.m_operation_error == std::errc::device_or_resource_busy) {
                // The lane refused admission before taking the sealed ticket.
                // Hold its prepared words and retry without restoring or
                // repeating any native write.
                if (m_update->m_device_work == EDeviceWork::append_in_place) {
                    m_numerical_occupancy = std::move(installed.m_occupancy);
                    PPR_ASSERT(m_numerical_occupancy and m_numerical_occupancy->m_source == occupancySource());
                }

                m_update->m_phase = EUpdatePhase::writer;
                PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, installed.m_execution.m_operation_error);
            }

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
                successor.m_count = terrain_batch ? m_matter->m_profile.m_particle_count +
                                                        static_cast<u32>(edit.m_births.m_records.size())
                                                  : edit.m_matter->m_profile.m_particle_count;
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
            if (terrain_batch) {
                auto &births = edit.m_births;
                ++m_matter->m_identity.m_publication;
                m_matter->m_identity.m_terrain_revision += terrain_edit ? 1u : 0u;
                if (edit.m_rows_changed) {
                    m_matter->m_next_id += births.m_records.size();
                    m_matter->m_profile.m_particle_count += static_cast<u32>(births.m_records.size());
                    m_matter->m_properties = std::move(births.m_properties);
                    m_matter->m_records.insert(
                        m_matter->m_records.end(), births.m_records.begin(), births.m_records.end());
                    if (m_cpu_particles_current) {
                        m_matter->m_particles.insert(
                            m_matter->m_particles.end(), births.m_particles.begin(), births.m_particles.end());
                    }
                }
            } else {
                m_matter = std::move(edit.m_matter);
            }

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
        }

        if (terrain_edit) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, failUpdate(applyTerrainWrites(edit)));
        }

        for (const auto &row: edit.m_errands) {
            m_registry.get<BuildErrand>(row.m_entity)->m_progress = row.m_progress;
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
            m_dig_stats.m_last_chunks = std::move(edit.m_touched);
        }

        m_dig_stats.m_dug_total += edit.m_dug;
        if (not edit.m_writes.empty() or edit.m_rows_changed) {
            m_initial_matter_baseline_valid = false;
        }

        m_capture_awake_valid = false;
        commitEditRevisions(edit);
        commitDoorBinding_();
        clearMatterStall();

        m_update->m_phase = EUpdatePhase::installed;
        PPR_RETURN_ERROR_ON_FAIL(ColonyEdits, releaseUpdate());

        Array<NavigationWrite> navigation;
        for (const auto &write: edit.m_writes) {
            if ((write.m_old_id == kElementVacuum) != (write.m_new_id == kElementVacuum)) {
                navigation.push_back({cellPosition(write), write.m_old_id, write.m_new_id});
            }
        }

        if (not navigation.empty()) {
            applyReleasedNavigationWrites(
                m_registry, m_finder, navigation, m_controlled, cellsPerMetre(), grid().edge());
            m_counts = pP::colony::pathCounts(m_registry);
        }

        commitTerrainWork(edit);
        m_edit.reset();
        return {};
    }
}
