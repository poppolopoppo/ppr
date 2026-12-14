module;

#include "Colony.Elements.h"
#include "pP/Macros.h"

module game.colony.driver;

import engine.app;
import engine.core;
import engine.physics;
import engine.sim;
import game.colony;
import game.colony.agents;
import game.colony.buildings;
import game.colony.digtool;
import game.colony.pathfinding;
import game.colony.translator;
import game.colony.worldgen;
import game.colony.metric;
import game.colony.content;

import std;

namespace pP::colony {
    PPR_DEFINE_LOG_CATEGORY(ColonyPreparation, info, none)

    // ------------------------------------------------------------------
    // driver helpers
    // ------------------------------------------------------------------

    namespace {
        constexpr u32 kMaxSlices = 5u;

        // One active batch and one reserve. Only unadmitted wall time can
        // be refused; never shorten a held slice or an earlier rate's credit.
        TimeSpan admissionRoom(const sim::FixedTimestep &clock, const u32 held, const TimeSpan earned) noexcept {
            const auto capacity = clock.period() * static_cast<TimeSpan::rep>(2u * kMaxSlices - held);
            return std::max(TimeSpan{}, capacity - clock.backlog() - earned);
        }

        constexpr std::string_view kPathfindStep = "pathfind";
        constexpr std::string_view kAiPlanStep = "aiplan";
        constexpr std::string_view kMoveStep = "movestep";
        constexpr std::string_view kPhysicsStep = "physics";

        [[nodiscard]] Expected<sim::Entity> recordErrand(sim::Registry &registry, const Footprint &print) {
            const sim::Entity entity = registry.create();
            registry.emplace<Footprint>(entity, print);
            registry.emplace<BuildErrand>(
                entity, BuildErrand{.m_print = print, .m_total = print.m_width * print.m_height});
            return entity;
        }

        [[nodiscard]] physics::BodyDefinition mirrorDefinition(
            const sim::BodyState &pose, const sim::BodyDefinition &def, const float vx, const float vy) noexcept {
            physics::BodyDefinition out{};
            out.m_motion = def.m_motion == sim::EMotionKind::dynamic     ? physics::EMotion::dynamic
                           : def.m_motion == sim::EMotionKind::kinematic ? physics::EMotion::kinematic
                                                                         : physics::EMotion::static_body;
            out.m_geometry = def.m_geometry == sim::EBodyGeometry::circle ? physics::EGeometry::circle
                                                                          : physics::EGeometry::box;
            out.m_x = pose.m_x;
            out.m_y = pose.m_y;
            out.m_angle = pose.m_angle;
            out.m_velocity_x = vx;
            out.m_velocity_y = vy;
            out.m_half_width = def.m_half_width;
            out.m_half_height = def.m_half_height;
            out.m_density = def.m_density;
            out.m_friction = def.m_friction;
            out.m_restitution = def.m_restitution;
            out.m_category_bits = def.m_category_bits;
            out.m_mask_bits = def.m_mask_bits;
            out.m_group_index = def.m_group_index;
            out.m_enable_sleep = def.m_enable_sleep;
            out.m_is_awake = def.m_is_awake;
            out.m_is_bullet = def.m_is_bullet;
            out.m_fixed_rotation = def.m_fixed_rotation;
            return out;
        }

        void agentNeighbourhood(
            sim::Registry &registry, std::vector<physics::ColliderChunkPos> &out, const u32 cells_per_metre,
            const sim::ChunkGrid &grid) {
            for (const auto &[entity, agent]: registry.view<Agent>()) {
                (void) agent;
                const sim::BodyState *pose = registry.get<sim::BodyState>(entity);
                if (pose == nullptr) {
                    continue;
                }
                const auto cell = metreToFineCell(
                    {static_cast<double>(pose->m_x), static_cast<double>(pose->m_y)}, cells_per_metre, grid.edge());
                if (not cell) {
                    continue;
                }
                const sim::ChunkPos home{cell->m_x / sim::kChunkEdge, cell->m_y / sim::kChunkEdge};
                if (not grid.contains(home)) {
                    continue;
                }

                for (i32 dy = -1; dy <= 1; ++dy) {
                    for (i32 dx = -1; dx <= 1; ++dx) {
                        const i32 nx = static_cast<i32>(home.m_x) + dx;
                        const i32 ny = static_cast<i32>(home.m_y) + dy;
                        if (nx < 0 or
                            ny < 0 or
                            static_cast<u32>(nx) >= grid.chunksPerEdge() or
                            static_cast<u32>(ny) >= grid.chunksPerEdge()) {
                            continue;
                        }

                        out.push_back({nx, ny});
                    }
                }
            }
        }

        [[nodiscard]] u64 cellChunkDistanceSquared(
            const u32 cell_x, const u32 cell_y, const sim::ChunkPos chunk) noexcept {
            const i64 min_x = static_cast<i64>(chunk.m_x) * static_cast<i64>(sim::kChunkEdge);
            const i64 min_y = static_cast<i64>(chunk.m_y) * static_cast<i64>(sim::kChunkEdge);
            const i64 max_x = min_x + static_cast<i64>(sim::kChunkEdge) - 1;
            const i64 max_y = min_y + static_cast<i64>(sim::kChunkEdge) - 1;
            const i64 ix = static_cast<i64>(cell_x);
            const i64 iy = static_cast<i64>(cell_y);

            i64 dx = 0;
            if (ix < min_x) {
                dx = min_x - ix;
            } else if (ix > max_x) {
                dx = ix - max_x;
            }
            i64 dy = 0;
            if (iy < min_y) {
                dy = min_y - iy;
            } else if (iy > max_y) {
                dy = iy - max_y;
            }
            return static_cast<u64>(dx * dx + dy * dy);
        }
    }

    // ------------------------------------------------------------------
    // driver initialization
    // ------------------------------------------------------------------

    std::error_code ColonyDriver::initPrepared(
        const ColonyDriverDesc &desc, PreparedWorld world, const sim::GenerationExecution *const execution) {
        if (desc.m_tick_hz == 0u or
            desc.m_seed != world.descriptor().m_seed or
            desc.m_agent_count != 1u or
            desc.m_world_edge != world.generated().m_grid.edge() or
            desc.m_world_edge != world.descriptor().m_world_edge) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, std::errc::invalid_argument);
        }
        const TimeSpan period = TimeSpan{std::chrono::seconds{1}} / desc.m_tick_hz;
        if (period <= TimeSpan{}) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, std::errc::invalid_argument);
        }

        PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, shutdown());
        PPR_RETURN_ERROR_ON_FAIL(
            ColonyPreparation, m_colony.install(std::move(world), nullptr, execution ? execution->m_context : nullptr));

        std::error_code result = initializeRuntime(desc, period, execution);
        if (result) {
            PPR_RETAIN_ERROR_ON_FAIL(ColonyPreparation, result, shutdown());
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, result);
        }
        return {};
    }

    // ------------------------------------------------------------------
    // driver metadata
    // ------------------------------------------------------------------

    const PreparedWorld *ColonyDriver::preparedWorld() const noexcept {
        return m_colony.preparedWorld();
    }

    Expected<sim::MatterParticleSnapshot> ColonyDriver::captureParticles() const {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyPreparation, m_cpu_particles_current
                                   ? std::error_code{}
                                   : std::make_error_code(std::errc::resource_unavailable_try_again));

        return m_colony.particles().capture();
    }

    Expected<std::span<const sim::MatterParticle>> ColonyDriver::particleChunk(const sim::ChunkPos position) const {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyPreparation, m_cpu_particles_current
                                   ? std::error_code{}
                                   : std::make_error_code(std::errc::resource_unavailable_try_again));

        return m_colony.particles().chunk(position);
    }

    u32 ColonyDriver::particleCount() const noexcept {
        return m_matter ? static_cast<u32>(m_matter->m_records.size() + m_matter->m_gas.size())
                        : m_colony.particles().count();
    }

    bool ColonyDriver::initialMatterBaselineValid() const noexcept {
        return m_initial_matter_baseline_valid;
    }

    const ContentCatalog *ColonyDriver::contentCatalog() const noexcept {
        const auto *const prepared = preparedWorld();
        return prepared ? &prepared->catalog() : nullptr;
    }

    u16 ColonyDriver::boundaryMaterial() const noexcept {
        const auto *const prepared = preparedWorld();
        if (prepared == nullptr) {
            return 1u;
        }
        const auto *const profile = prepared->catalog().findWorld(prepared->descriptor().m_profile);
        PPR_ASSERT(profile != nullptr);
        return profile->m_default_wall_material_id;
    }

    u32 ColonyDriver::cellsPerMetre() const noexcept {
        return preparedWorld() ? kFineCellsPerMetre : 1u;
    }

    bool ColonyDriver::sampleSurfaceHeights(const std::span<float> heights) const noexcept {
        PPR_ASSERT(heights.size() == sim::kWorldEdge);
        const auto *const prepared = preparedWorld();
        if (prepared == nullptr) {
            return false;
        }
        const auto &plan = prepared->generated().m_plan;
        const auto &recipe = plan.recipe();
        if (not recipe.m_open_surface) {
            return false;
        }

        // The fixed GPU profile retains its maximum column capacity; unused
        // columns repeat the active edge without sampling another world region.
        for (u32 column = 0u; column < sim::kWorldEdge; ++column) {
            const double x_m = (static_cast<double>(std::min(column, grid().edge() - 1u)) + 0.5) * recipe.m_cell_size_m;
            heights[column] = static_cast<float>(sim::generationSurfaceHeight(plan, x_m));
        }
        return true;
    }

    double ColonyDriver::referenceThicknessMetres() const noexcept {
        const auto *const prepared = preparedWorld();
        return prepared ? prepared->descriptor().m_metric.m_reference_thickness_m : 1.0;
    }

    std::string_view ColonyDriver::profileKey() const noexcept {
        const auto *const prepared = preparedWorld();
        return prepared ? std::string_view{prepared->descriptor().m_profile} : std::string_view{};
    }

    // ------------------------------------------------------------------
    // runtime setup
    // ------------------------------------------------------------------

    std::error_code ColonyDriver::initializeRuntime(
        const ColonyDriverDesc &desc, const TimeSpan period, const sim::GenerationExecution *const execution,
        const sim::Snapshot *const restored) {
        PPR_RETURN_ERROR_ON_FAIL(
            ColonyPreparation, not m_matter_terminal and not m_stopping
                                   ? std::error_code{}
                                   : std::make_error_code(std::errc::operation_not_permitted));

        PPR_RETURN_ERROR_ON_FAIL(
            ColonyPreparation,
            desc.m_world_edge == grid().edge() ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

        PPR_RETURN_ERROR_ON_FAIL(
            ColonyPreparation, desc.m_world_generation != 0u or m_world_generation != std::numeric_limits<u64>::max()
                                   ? std::error_code{}
                                   : std::make_error_code(std::errc::value_too_large));
        const auto lifetime = allocateWorldLifetimeId();
        PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, lifetime);

        // Count half-units of game time so odd wall intervals at 1x and
        // 3x retain their fraction across updates and speed changes.
        m_timestep.emplace(period * 2, kMaxSlices, sim::EOverrunPolicy::defer);
        if (const std::error_code error = registerColonyComponents(m_registry)) [[unlikely]] {
            (void) m_colony.shutdown();
            m_timestep.reset();
            return error;
        }

        if (not m_steps_bound) {
            // Edits settle between ticks. Inside a tick, search, plan and
            // movement precede coupling and physics integration.
            const Expected<u32> declared = m_steps.declare(kPathfindStep);
            if (not declared) [[unlikely]] {
                (void) m_colony.shutdown();
                m_timestep.reset();
                return declared.error();
            }
            const Expected<u32> aiplan = m_steps.declare(kAiPlanStep);
            if (not aiplan) [[unlikely]] {
                (void) m_colony.shutdown();
                m_timestep.reset();
                return aiplan.error();
            }
            const Expected<u32> movestep = m_steps.declare(kMoveStep);
            if (not movestep) [[unlikely]] {
                (void) m_colony.shutdown();
                m_timestep.reset();
                return movestep.error();
            }
            const Expected<u32> physics = m_steps.declare(kPhysicsStep);
            if (not physics) [[unlikely]] {
                (void) m_colony.shutdown();
                m_timestep.reset();
                return physics.error();
            }
            const Expected<void> bound = m_steps.addSystem(*declared, [this](sim::Registry &registry) {
                if (m_edit or m_step_error or m_snapshot_phase != ESnapshotPhase::idle) {
                    return;
                }
                const hal::ProfileScope scope_pathfind{"Colony.Pathfind"};
                if (not m_step_error) {
                    m_step_stage = "pathfind";
                }
                stepPathfinding(m_colony.grid(), registry, m_finder, kExpansionsPerTick);
            });
            if (not bound) [[unlikely]] {
                (void) m_colony.shutdown();
                m_timestep.reset();
                return bound.error();
            }
            const Expected<void> bound_plan = m_steps.addSystem(*aiplan, [this](sim::Registry &registry) {
                if (m_edit or m_step_error or m_snapshot_phase != ESnapshotPhase::idle) {
                    return;
                }
                const hal::ProfileScope scope_plan{"Colony.Plan"};
                if (not m_step_error) {
                    m_step_stage = "aiplan";
                }
                planAgent(m_colony.grid(), registry, m_controlled, cellsPerMetre());
            });
            if (not bound_plan) [[unlikely]] {
                (void) m_colony.shutdown();
                m_timestep.reset();
                return bound_plan.error();
            }
            const Expected<void> bound_move = m_steps.addSystem(*movestep, [this](sim::Registry &) {
                if (m_edit or m_step_error or m_snapshot_phase != ESnapshotPhase::idle) {
                    return;
                }
                if (not m_step_error) {
                    m_step_stage = "movestep";
                }
                moveAgents();
            });
            if (not bound_move) [[unlikely]] {
                (void) m_colony.shutdown();
                m_timestep.reset();
                return bound_move.error();
            }
            const Expected<void> bound_physics = m_steps.addSystem(*physics, [this](sim::Registry &) {
                if (m_edit or m_step_error or m_snapshot_phase != ESnapshotPhase::idle) {
                    return;
                }
                if (not m_step_error) {
                    m_step_stage = "physics";
                }
                stepPhysics();
            });
            if (not bound_physics) [[unlikely]] {
                (void) m_colony.shutdown();
                m_timestep.reset();
                return bound_physics.error();
            }
            m_steps_bound = true;
        }

        const IContext *const context = execution ? execution->m_context.get() : nullptr;
        if (context) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, context->error());
        }

        if (execution and execution->m_stage) {
            execution->m_stage->store(sim::EGenerationStage::complete, std::memory_order_release);
        }

        if (const std::error_code error = initPhysics(context)) [[unlikely]] {
            (void) shutdown();
            return error;
        }

        m_seed = desc.m_seed;
        m_tick_hz = desc.m_tick_hz;

        if (restored) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, sim::restore(m_registry, *restored));
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, createAgentBodies(context));
            for (const auto &record: restored->m_bodies.m_records) {
                const auto body = std::ranges::find(m_bodies, record.m_entity, &AgentBody::m_entity);
                PPR_RETURN_ERROR_ON_FAIL(
                    ColonyPreparation,
                    body != m_bodies.end() ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
                PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, m_scene.setAwake(body->m_handle, record.m_awake));
            }
            refreshAgents();
        } else if (const std::error_code error = spawnColonyAgents(context)) [[unlikely]] {
            (void) shutdown();
            return error;
        }
        m_seed = desc.m_seed;
        m_world_generation = desc.m_world_generation != 0u ? desc.m_world_generation : m_world_generation + 1u;
        m_released_boundary = {*lifetime, *lifetime, 0u, EWorldBoundaryPhase::initial};
        m_snapshot_workers = execution ? execution->m_scheduler : nullptr;
        return {};
    }

    std::error_code ColonyDriver::shutdown() {
        m_held_brush.reset();
        PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, detachMatter());
        m_matter.reset();
        m_particle_view.reset();
        m_particle_ledger.reset();
        m_snapshot_workers = nullptr;
        m_snapshot_ready.reset();
        m_capture_awake.clear();
        m_capture_awake_valid = false;
        m_cpu_particles_current = true;
        m_snapshot_tick = 0u;

        m_controlled.reset();
        clearPlayerCommand();
        m_timestep.reset();
        m_held_slices = 0u;
        m_resume_edit_tick = false;
        m_pending_single_steps = 0u;
        m_released_boundary = {};
        m_update.reset();
        m_update_sequence = 0u;
        m_terrain_revision = 1u;
        m_last_coverage_revision = 1u;
        m_particle_epoch = 0u;
        m_numerical_occupancy.reset();
        m_occupancy_query.reset();
        m_running_occupancy_grant.reset();
        m_occupancy_deferral_tick.reset();
        m_occupancy_stats = {};
        m_held_errand_tail = false;
        m_gas_occupancy = {};
        m_gas_token = 0u;
        m_cpu_occupancy_eligible = true;
        shutdownPhysics();
        m_edit.reset();
        m_service_door.reset();
        m_door_backlog.reset();
        m_door_quiescing = false;
        m_door_revision_highwater = m_lighting_revision = 1u;
        m_service_door_closed = false;
        m_service_lamp_position = EServiceLampPosition::original;
        m_service_lamp_enabled = true;
        m_registry.clear();
        m_finder = Pathfinder{};
        clearToolState();
        m_counts = PathCounts{};
        m_errands = 0u;
        m_agents = Array<AgentSummary>{};
        m_step_error = std::error_code{};
        m_edit_rejection = {};
        m_step_stage = "";
        const std::error_code error = m_colony.shutdown();
        m_seed = 0u;
        m_tick_count = 0u;
        m_particle_ticks = 0u;
        m_rate_limited = false;
        m_earned_limited = false;
        m_speed = kDefaultSpeed;
        m_earned_time = {};
        m_particle_tuning = {};
        m_paused = false;
        m_initial_matter_baseline_valid = true;
        return error;
    }

    // ------------------------------------------------------------------
    // tick control
    // ------------------------------------------------------------------

    std::error_code ColonyDriver::update(const TimeSpan elapsed) {
        PPR_RETURN_ERROR_ON_FAIL(
            ColonyPreparation, not m_matter_terminal and not m_stopping
                                   ? std::error_code{}
                                   : std::make_error_code(std::errc::operation_not_permitted));

        PPR_RETURN_ERROR_ON_FAIL(
            ColonyPreparation,
            not m_checkpoint_draining ? std::error_code{} : std::make_error_code(std::errc::device_or_resource_busy));

        if (m_door_quiescing) {
            // Door coordination services its prepared candidate explicitly. No
            // simulation slice/input may cross activation, commit or present wait.
            return {};
        }

        if (m_snapshot_phase != ESnapshotPhase::idle) {
            const auto ready = advanceMatterSnapshot();
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, ready);
            return {};
        }

        if (m_occupancy_query) {
            const auto ready = advanceOccupancyQuery();
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, ready);
            if (not *ready) {
                return {};
            }
        }

        if (m_update and m_update->m_phase == EUpdatePhase::preflight and not m_edit) {
            const bool running = m_update->m_running_edit;
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, prepareEdit(running));
            if (running and not m_occupancy_query and m_snapshot_phase == ESnapshotPhase::idle) {
                m_resume_edit_tick = true;
            }

            return {};
        }

        if (m_matter and m_matter_runtime == nullptr) {
            // Detached durable sessions are frozen CPU owners, never an implicit
            // Box2D-only fallback while GPU state remains unchanged.
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, std::errc::operation_not_permitted);
        }

        if (not m_timestep) [[unlikely]] {
            return std::make_error_code(std::errc::operation_not_permitted);
        }
        if (elapsed < TimeSpan{}) [[unlikely]] {
            return std::make_error_code(std::errc::invalid_argument);
        }
        if (m_edit) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, prepareEditColliders());
            return {};
        }

        if (m_pending_particle_tool and not m_held_errand_tail) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, prepareParticleTool());
            return {};
        }

        if (m_pending_single_steps != 0u and m_held_slices == 0u) {
            m_held_slices = 1u;
        }

        if (m_held_slices != 0u) {
            if (m_paused and m_pending_single_steps == 0u and not m_matter_pending) {
                // Hold simulation slices, while preserving paused tool edits.
                PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, prepareEdit(false));
                return {};
            }
            return runHeldTicks();
        }

        if (m_paused) {
            return prepareEdit(false);
        }

        const hal::ProfileScope scope_update{"Colony.Update"};

        // Only new elapsed time is scaled; both fractional and deferred ticks survive.
        const auto rate = static_cast<TimeSpan::rep>(m_speed);
        PPR_RETURN_ERROR_ON_FAIL(
            ColonyPreparation,
            elapsed >= TimeSpan{} and elapsed <= (TimeSpan::max() - m_timestep->backlog() - m_earned_time) / rate
                ? std::error_code{}
                : std::make_error_code(std::errc::value_too_large));

        const auto room = admissionRoom(*m_timestep, m_held_slices, m_earned_time);
        const auto requested = elapsed * rate;
        const auto report = m_timestep->advance(m_earned_time + std::min(requested, room));
        PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, report);

        m_rate_limited = m_earned_limited or requested > room;
        m_earned_limited = false;
        m_earned_time = {};
        m_held_slices = report->m_slices;
        return runHeldTicks();
    }

    void ColonyDriver::setPaused(const bool paused) noexcept {
        m_paused = paused;
        clearPlayerCommand();
    }

    void ColonyDriver::togglePaused() noexcept {
        setPaused(not m_paused);
    }

    std::error_code ColonyDriver::assignControl(const std::optional<sim::Entity> entity) {
        if (not m_timestep or m_update or m_matter_terminal) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, std::errc::operation_not_permitted);
        }

        if (entity) {
            Intent intent{};
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, playerIntent(m_registry, *entity, {}, intent, cellsPerMetre()));
            const auto slot = entity->m_index;
            if (slot >= m_body_by_slot.size() or
                m_body_by_slot[slot] == none_v or
                m_body_by_slot[slot] >= m_bodies.size() or
                m_bodies[m_body_by_slot[slot]].m_entity != *entity) {
                PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, std::errc::invalid_argument);
            }
            (void) m_registry.remove<Plan>(*entity);
            (void) m_registry.remove<PathReq>(*entity);
            (void) m_registry.remove<PathComp>(*entity);
        }
        m_controlled = entity;
        clearPlayerCommand();
        return {};
    }

    std::optional<sim::Entity> ColonyDriver::controlledEntity() const noexcept {
        return m_controlled;
    }

    std::error_code ColonyDriver::setPlayerCommand(const PlayerCommand command) noexcept {
        if (not m_timestep or not m_controlled) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, std::errc::operation_not_permitted);
        }
        if (command.m_horizontal < -1 or
            command.m_horizontal > 1 or
            command.m_vertical < -1 or
            command.m_vertical > 1) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, std::errc::invalid_argument);
        }

        m_player_command = m_paused ? PlayerCommand{} : command;
        return {};
    }

    void ColonyDriver::clearPlayerCommand() noexcept {
        m_player_command = {};
    }

    std::error_code ColonyDriver::stepOne() {
        PPR_RETURN_ERROR_ON_FAIL(
            ColonyPreparation, not m_door_quiescing and not m_checkpoint_draining
                                   ? std::error_code{}
                                   : std::make_error_code(std::errc::device_or_resource_busy));
        PPR_RETURN_ERROR_ON_FAIL(
            ColonyPreparation, not m_stopping and not m_matter_terminal
                                   ? std::error_code{}
                                   : std::make_error_code(std::errc::operation_not_permitted));

        if (m_matter and m_matter_runtime == nullptr) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, std::errc::operation_not_permitted);
        }

        if (not m_timestep) [[unlikely]] {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, std::errc::operation_not_permitted);
        }

        if (not m_paused) [[unlikely]] {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, std::errc::invalid_argument);
        }

        if (m_pending_single_steps == std::numeric_limits<u32>::max()) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, std::errc::value_too_large);
        }

        ++m_pending_single_steps;
        if (m_edit) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, prepareEditColliders());
            return {};
        }

        if (m_held_slices == 0u) {
            m_held_slices = 1u;
        }

        PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, runHeldTicks());
        return {};
    }

    std::error_code ColonyDriver::setSpeed(const u32 speed, const TimeSpan previous_elapsed) noexcept {
        if (speed < 1u or speed > 3u or previous_elapsed < TimeSpan{}) [[unlikely]] {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, std::errc::invalid_argument);
        }

        const auto rate = static_cast<TimeSpan::rep>(m_speed);
        const auto backlog = m_timestep ? m_timestep->backlog() : TimeSpan{};
        if (previous_elapsed > (TimeSpan::max() - backlog - m_earned_time) / rate) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, std::errc::value_too_large);
        }

        const auto requested = previous_elapsed * rate;
        const auto room = m_timestep ? admissionRoom(*m_timestep, m_held_slices, m_earned_time) : TimeSpan{};
        m_earned_limited = m_earned_limited or requested > room;
        m_earned_time += std::min(requested, room);
        m_speed = speed;
        return {};
    }

    // ------------------------------------------------------------------
    // driver queries
    // ------------------------------------------------------------------

    double ColonyDriver::deferredTicks() const noexcept {
        if (not m_timestep) {
            return 0.0;
        }

        return static_cast<double>((m_timestep->backlog() + m_earned_time).count()) /
               static_cast<double>(m_timestep->period().count());
    }

    TimeSpan ColonyDriver::nextTickDelay() const noexcept {
        if (not m_timestep or m_paused or m_matter_stalled) {
            return TimeSpan{std::chrono::seconds{1}} / 60;
        }

        const auto remaining = m_timestep->period() - m_timestep->backlog() - m_earned_time;
        if (m_held_slices != 0u or remaining <= TimeSpan{}) {
            return {};
        }

        // Round up so an early wake cannot repeatedly earn zero ticks.
        return TimeSpan{1 + (remaining.count() - 1) / static_cast<TimeSpan::rep>(m_speed)};
    }

    sim::ChunkGrid &ColonyDriver::grid() noexcept {
        return m_colony.grid();
    }

    const sim::ChunkGrid &ColonyDriver::grid() const noexcept {
        return m_colony.grid();
    }

    u64 ColonyDriver::seed() const noexcept {
        return m_seed;
    }

    u64 ColonyDriver::worldGeneration() const noexcept {
        return m_world_generation;
    }

    std::optional<WorldBoundary> ColonyDriver::releasedBoundary() const noexcept {
        return m_released_boundary.m_phase == EWorldBoundaryPhase::released ? presentationBoundary() : std::nullopt;
    }

    std::optional<WorldBoundary> ColonyDriver::presentationBoundary() const noexcept {
        if ((m_update and m_update->m_phase != EUpdatePhase::preflight) or
            m_matter_terminal or
            not m_timestep or
            not m_released_boundary.isBound()) {
            return {};
        }

        return m_released_boundary;
    }

    Expected<std::optional<WorldBoundary>> ColonyDriver::captureBoundary() const {
        const auto boundary = presentationBoundary();
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyPreparation, boundary or (not m_timestep and not m_matter_terminal)
                                   ? std::error_code{}
                                   : std::make_error_code(std::errc::device_or_resource_busy));
        return boundary;
    }

    std::shared_ptr<const SlabPublication> ColonyDriver::captureSlab(
        const WorldBoundary &boundary, const bool initial) const {
        PPR_ASSERT(presentationBoundary() == boundary);
        if (not initial) {
            if (not m_terrain_slab or m_slab_dirty_words.empty()) {
                return {};
            }

            auto publication = std::make_shared<SlabPublication>();
            provisionSlabDelta(*publication);
            std::ignore = captureSlabDelta(boundary, *publication);
            return publication;
        }

        if (not m_terrain_slab) {
            return {};
        }
        auto publication = std::make_shared<SlabPublication>();
        publication->m_initial = true;
        publication->m_revision = m_terrain_revision;
        const auto words = m_terrain_slab->staticWords();
        publication->m_edits.m_static_words.assign(words.begin(), words.end());
        publication->m_edits.m_blocks = m_terrain_slab->initialBlocks();
        return publication;
    }

    void ColonyDriver::provisionSlabDelta(SlabPublication &publication) const {
        if (not m_terrain_slab) {
            return;
        }

        auto &edits = publication.m_edits;
        edits.m_static_words.reserve(m_slab_dirty_words.size());
        edits.m_static_ranges.reserve(m_slab_dirty_words.size());
        if (edits.m_blocks.size() < m_slab_dirty_blocks.size()) {
            edits.m_blocks.resize(m_slab_dirty_blocks.size());
        }

        std::size_t index{};
        for (const auto &row: m_slab_dirty_blocks) {
            const auto &block = m_terrain_slab->block(row.first);
            const auto count = std::ranges::fold_left(block.m_group_counts, u32{0u}, std::plus{});
            edits.m_blocks[index++].m_records.reserve(count);
        }
    }

    bool ColonyDriver::slabDeltaFits(const SlabPublication &publication) const noexcept {
        if (not m_terrain_slab) {
            return true;
        }

        const auto &edits = publication.m_edits;
        if (m_slab_dirty_words.size() > edits.m_static_words.capacity() or
            m_slab_dirty_words.size() > edits.m_static_ranges.capacity() or
            m_slab_dirty_blocks.size() > edits.m_blocks.size()) {
            return false;
        }

        std::size_t index{};
        for (const auto &row: m_slab_dirty_blocks) {
            const auto &block = m_terrain_slab->block(row.first);
            const auto count = std::ranges::fold_left(block.m_group_counts, u32{0u}, std::plus{});
            if (count > edits.m_blocks[index++].m_records.capacity()) {
                return false;
            }
        }

        return true;
    }

    bool ColonyDriver::captureSlabDelta(const WorldBoundary &boundary, SlabPublication &publication) const {
        PPR_ASSERT(presentationBoundary() == boundary);
        PPR_ASSERT(slabDeltaFits(publication));
        if (not m_terrain_slab or m_slab_dirty_words.empty()) {
            return false;
        }

        publication.m_initial = false;
        publication.m_revision = m_terrain_revision;
        publication.m_ticket = boundary.m_released_sequence;
        auto &edits = publication.m_edits;
        const auto words = m_terrain_slab->staticWords();

        edits.m_static_words.clear();
        edits.m_static_ranges.clear();
        edits.m_live_block_count = m_slab_dirty_blocks.size();

        for (const auto &row: m_slab_dirty_words) {
            const u32 word = row.first;
            if (edits.m_static_ranges.empty() or
                edits.m_static_ranges.back().m_first_word + edits.m_static_ranges.back().m_count != word) {
                edits.m_static_ranges.push_back({word, 0u});
            }

            ++edits.m_static_ranges.back().m_count;
            edits.m_static_words.push_back(words[word]);
        }

        std::size_t index{};
        for (const auto &row: m_slab_dirty_blocks) {
            const auto &source = m_terrain_slab->block(row.first);
            const auto count = std::ranges::fold_left(source.m_group_counts, u32{0u}, std::plus{});
            auto &block = edits.m_blocks[index++];
            block.m_block_id = row.first;
            block.m_group_counts = source.m_group_counts;
            block.m_records.assign(source.m_records.begin(), source.m_records.begin() + count);
        }

        return true;
    }

    void ColonyDriver::ackSlabRevision(const u64 revision) noexcept {
        const auto acknowledged = [revision](const auto &row) { return row.second <= revision; };
        std::erase_if(m_slab_dirty_words, acknowledged);
        std::erase_if(m_slab_dirty_blocks, acknowledged);
    }

    u64 ColonyDriver::terrainRevision() const noexcept {
        return m_terrain_revision;
    }

    u64 ColonyDriver::lastCoverageRevision() const noexcept {
        return m_last_coverage_revision;
    }

    u64 ColonyDriver::particleEpoch() const noexcept {
        return m_particle_epoch;
    }

    const OccupancyStats &ColonyDriver::occupancyStats() const noexcept {
        return m_occupancy_stats;
    }

    ColonyDriver::ReleasedStateForTest ColonyDriver::releasedStateForTest() const noexcept {
        PPR_ASSERT(presentationBoundary() and m_terrain_slab);

        return {
            *m_terrain_slab, m_colliders, m_scene, m_collider_interest, m_numerical_occupancy, m_gas_occupancy.m_words,
            m_gas_token};
    }

    bool ColonyDriver::growthTailHeld() const noexcept {
        return m_held_errand_tail;
    }

    u64 ColonyDriver::tickCount() const noexcept {
        return m_tick_count;
    }

    double ColonyDriver::simMs() const noexcept {
        if (not m_timestep) {
            return 0.0;
        }

        return static_cast<double>(m_tick_count) * 1000.0 / m_tick_hz;
    }


    bool ColonyDriver::paused() const noexcept {
        return m_paused;
    }

    u32 ColonyDriver::speed() const noexcept {
        return m_speed;
    }

    sim::Registry &ColonyDriver::registry() noexcept {
        return m_registry;
    }

    const sim::Registry &ColonyDriver::registry() const noexcept {
        return m_registry;
    }

    PathCounts ColonyDriver::pathCounts() const noexcept {
        return m_counts;
    }

    u32 ColonyDriver::errandCount() const noexcept {
        return m_errands;
    }

    // ------------------------------------------------------------------
    // construction tools
    // ------------------------------------------------------------------

    std::error_code ColonyDriver::validateMatterClearance(const Footprint &print) const {
        if (m_matter_runtime and not m_cpu_occupancy_eligible) {
            // Resident positions will be checked against the exact released
            // source before this errand writes its first cell.
            return {};
        }

        const sim::MatterParticleState &particles = m_colony.particles();
        if (particles.count() == 0u) {
            return {};
        }

        // Predicate: a particle blocks the footprint when its native cell,
        // floor(centre / cell size), lies in [m_min, m_min + extent). The
        // inventory bins each particle under that same native cell, so the
        // overlapping chunks are sufficient and no GPU readback is needed.
        // Sub-cell contour overlap stays the terrain edit's responsibility.
        const double cell_metres = 1.0 / static_cast<double>(cellsPerMetre());
        const u32 far_x = print.m_min.m_x + print.m_width - 1u;
        const u32 far_y = print.m_min.m_y + print.m_height - 1u;
        const sim::ChunkPos first = sim::chunkOf(print.m_min);
        const sim::ChunkPos last = sim::chunkOf({far_x, far_y});
        for (u32 y = first.m_y; y <= last.m_y; ++y) {
            for (u32 x = first.m_x; x <= last.m_x; ++x) {
                for (const sim::MatterParticle &particle: particles.chunk({x, y})) {
                    if (not std::isfinite(particle.m_x_m) or not std::isfinite(particle.m_y_m)) {
                        continue;
                    }

                    const i64 px = static_cast<i64>(std::floor(particle.m_x_m / cell_metres));
                    const i64 py = static_cast<i64>(std::floor(particle.m_y_m / cell_metres));
                    if (px >= static_cast<i64>(print.m_min.m_x) and
                        px <= static_cast<i64>(far_x) and
                        py >= static_cast<i64>(print.m_min.m_y) and
                        py <= static_cast<i64>(far_y)) {
                        // Matter residency does not clear by waiting: the
                        // terrain edit would defer every tick, so reject once
                        // on the host's permanent (non-busy) class.
                        PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, std::errc::file_exists);
                    }
                }
            }
        }
        return {};
    }

    Expected<sim::Entity> ColonyDriver::buildWall(const Footprint &print) {
        if (not m_timestep or m_update or m_matter_terminal or m_checkpoint_draining or m_door_quiescing) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyPreparation, std::errc::operation_not_permitted);
        }

        Footprint resolved = print;
        if (const auto *const prepared = preparedWorld()) {
            const auto *const profile = prepared->catalog().findWorld(prepared->descriptor().m_profile);
            PPR_ASSERT(profile != nullptr);
            resolved.m_element = resolved.m_solid ? profile->m_default_wall_material_id : u16{};
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                ColonyPreparation, validateConstruction(m_colony.grid(), m_registry, resolved, prepared->catalog()));
        } else {
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyPreparation, validateFootprint(resolved, nullptr, grid().edge()));
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyPreparation, validateMatterClearance(resolved));

        const auto entity = recordErrand(m_registry, resolved);
        if (not entity) {
            return std::unexpected{entity.error()};
        }

        m_errands = liveErrandCount(m_registry);
        return entity;
    }

    Expected<sim::Entity> ColonyDriver::buildLamp(const Footprint &print) {
        if (not m_timestep or m_update or m_matter_terminal or m_checkpoint_draining or m_door_quiescing) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyPreparation, std::errc::operation_not_permitted);
        }

        // A lamp is content-resolved, not a fixed numeric element: both shipped
        // packs bind this key, and a missing binding is a permanent rejection
        // (no retry can create the material).
        const auto *const prepared = preparedWorld();
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyPreparation,
            not serviceLampElement() ? std::error_code{} : std::make_error_code(std::errc::permission_denied));
        const auto *const lamp = prepared ? prepared->catalog().findMaterial("showcase_amber_lamp") : nullptr;
        if (lamp == nullptr) {
            return std::unexpected{std::make_error_code(std::errc::no_such_file_or_directory)};
        }

        Footprint resolved = print;
        resolved.m_element = lamp->m_numeric_id;
        resolved.m_solid = true;
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyPreparation, validatePlacement(m_colony.grid(), m_registry, resolved, prepared->catalog()));

        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyPreparation, validateMatterClearance(resolved));

        const auto entity = recordErrand(m_registry, resolved);
        if (not entity) {
            return std::unexpected{entity.error()};
        }

        m_errands = liveErrandCount(m_registry);
        return entity;
    }

    Expected<sim::Entity> ColonyDriver::demolish(const sim::GlobalCellPos min, const u32 width, const u32 height) {
        if (not m_timestep or m_update or m_matter_terminal or m_checkpoint_draining or m_door_quiescing) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyPreparation, std::errc::operation_not_permitted);
        }

        // Demolition writes vacuum explicitly (never rely on the default).
        const Footprint print{
            .m_min = min, .m_width = width, .m_height = height, .m_element = kElementVacuum, .m_solid = false};
        const auto *const prepared = preparedWorld();

        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyPreparation, validateFootprint(print, prepared ? &prepared->catalog() : nullptr, grid().edge()));

        const auto entity = recordErrand(m_registry, print);
        if (not entity) {
            return std::unexpected{entity.error()};
        }

        m_errands = liveErrandCount(m_registry);
        return entity;
    }

    std::error_code ColonyDriver::requestDig(const sim::GlobalCellPos min, const u32 width, const u32 height) {
        if (not m_timestep or m_matter_terminal or m_stopping or m_checkpoint_draining or m_door_quiescing) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, std::errc::operation_not_permitted);
        }
        if (width == 0u or height == 0u or width > kMaxDigEdge or height > kMaxDigEdge) {
            return std::make_error_code(std::errc::invalid_argument);
        }
        const u64 far_x = static_cast<u64>(min.m_x) + width;
        const u64 far_y = static_cast<u64>(min.m_y) + height;
        if (far_x > grid().edge() or far_y > grid().edge()) {
            return std::make_error_code(std::errc::invalid_argument);
        }

        if (m_terrain_work.size() - m_queued_bends >= kMaxPendingDigs) {
            const TerrainBrushPoint from{static_cast<double>(min.m_x), static_cast<double>(min.m_y)};
            const TerrainBrushPoint to{static_cast<double>(far_x), static_cast<double>(far_y)};
            PPR_RETURN_ERROR_ON_FAIL(
                ColonyPreparation,
                refuseBrushSegment(
                    std::errc::no_buffer_space, m_released_boundary.m_world_incarnation, 0u, 0u, from, to));
        }

        PPR_RETURN_ERROR_ON_FAIL(
            ColonyPreparation, m_terrain_work_sequence != std::numeric_limits<u64>::max()
                                   ? std::error_code{}
                                   : std::make_error_code(std::errc::value_too_large));
        m_terrain_work.push_back({++m_terrain_work_sequence, PendingDig{min, width, height}});
        // A queued terrain mutation is a state mutation that can change a frozen
        // verdict, so it re-admits one evaluated tick. The tool step runs before
        // physics in that slice, so the dig becomes an edit instead of a replay;
        // if the edit is deferred the tick simply re-stalls (counted, no loop).
        clearMatterStall();
        return {};
    }

    u32 ColonyDriver::digTotal() const noexcept {
        return m_dig_stats.m_dug_total;
    }

    std::span<const sim::ChunkPos> ColonyDriver::lastEditChunks() const noexcept {
        return std::span<const sim::ChunkPos>{m_dig_stats.m_last_chunks.data(), m_dig_stats.m_last_chunks.size()};
    }

    std::span<const ColonyDriver::DirtyChunk> ColonyDriver::presentEditsCapture() const noexcept {
        return std::span<const ColonyDriver::DirtyChunk>{m_present_dirty.data(), m_present_dirty.size()};
    }

    Expected<sim::Entity> ColonyDriver::requestPath(
        const sim::GlobalCellPos from, const sim::GlobalCellPos to, const u32 caps) {
        if (not m_timestep) {
            return std::unexpected{std::make_error_code(std::errc::operation_not_permitted)};
        }
        if (not grid().contains(from) or
            not grid().contains(to) or
            (caps & kPathCapsWalk) == 0u or
            (caps & ~kPathCapsWalk) != 0u) {
            return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
        }

        const sim::Entity entity = m_registry.create();
        m_registry.emplace<PathReq>(entity, PathReq{.m_entity = entity, .m_from = from, .m_to = to, .m_caps = caps});
        return entity;
    }

    std::error_code ColonyDriver::presentEdits(ColonyTranslator &translator) noexcept {
        const hal::ProfileScope scope_invalidate{"Colony.Presentation.Invalidate"};
        // Presentation owns m_present_dirty only; the collider sets drain in
        // stepPhysics so cleared collider entries always reach a rebuild.
        std::error_code first_error{};

        for (const DirtyChunk &row: m_present_dirty) {
            if (const std::error_code error = translator.markChunkChanged(row.m_pos)) {
                if (not first_error) {
                    first_error = error;
                }
            }
        }

        m_present_dirty = Array<DirtyChunk>{};
        return first_error;
    }

    void ColonyDriver::ackPresentChunks(const std::span<const DirtyChunk> acked) noexcept {
        if (m_edit or acked.empty() or m_present_dirty.empty()) {
            return;
        }

        std::erase_if(m_present_dirty, [acked](const DirtyChunk &pending) {
            return std::ranges::any_of(acked, [&](const DirtyChunk &done) {
                return done.m_pos == pending.m_pos and done.m_revision == pending.m_revision;
            });
        });
    }

    void ColonyDriver::ackPresentChunks(const std::span<const u32> ids, const std::span<const u64> revisions) noexcept {
        if (m_edit or ids.empty() or ids.size() != revisions.size()) {
            return;
        }

        std::erase_if(m_present_dirty, [ids, revisions](const DirtyChunk &pending) {
            const u32 pending_id = sim::chunkIndexOf(pending.m_pos);
            for (std::size_t row = 0u; row < ids.size(); ++row) {
                if (ids[row] == pending_id and revisions[row] == pending.m_revision) {
                    return true;
                }
            }

            return false;
        });
    }

    // ------------------------------------------------------------------
    // tool application
    // ------------------------------------------------------------------

    std::error_code ColonyDriver::wakeBodiesNearEdit(const std::span<const sim::ChunkPos> touched) noexcept {
        if (touched.empty()) {
            return {};
        }

        // Units: one physics world unit covers one cell, so the cell-space
        // point-to-chunk distance compares directly against kDigWakeCells.
        const u64 radius_squared = static_cast<u64>(kDigWakeCells) * static_cast<u64>(kDigWakeCells);
        std::error_code first_error{};
        for (const AgentBody &entry: m_bodies) {
            const sim::BodyState *pose = m_registry.get<sim::BodyState>(entry.m_entity);
            if (pose == nullptr) {
                continue;
            }
            const auto position = metreToFineCell(
                {static_cast<double>(pose->m_x), static_cast<double>(pose->m_y)}, cellsPerMetre(), grid().edge());
            if (not position) {
                continue;
            }
            const u32 cell_x = position->m_x;
            const u32 cell_y = position->m_y;
            bool within_wake = false;
            for (const sim::ChunkPos chunk: touched) {
                if (cellChunkDistanceSquared(cell_x, cell_y, chunk) <= radius_squared) {
                    within_wake = true;
                    break;
                }
            }
            if (not within_wake) {
                continue;
            }

            if (const std::error_code error = m_scene.setAwake(entry.m_handle, true)) {
                if (not first_error) {
                    first_error = error;
                }
            }
        }
        return first_error;
    }

    void ColonyDriver::clearToolState() noexcept {
        m_present_dirty = Array<DirtyChunk>{};
        m_present_revision_history = Array<DirtyChunk>{};
        resetTerrainInput();
        m_pending_particle_tool.reset();
        m_radial_force = {};
        m_dig_stats.m_dug_total = 0u;
        m_dig_stats.m_last_chunks = Array<sim::ChunkPos>{};
        m_slab_dirty_words.clear();
        m_slab_dirty_blocks.clear();
    }

    // ------------------------------------------------------------------
    // physics lifecycle
    // ------------------------------------------------------------------

    std::error_code ColonyDriver::initPhysics(const IContext *const context) {
        if (m_physics_ready) {
            return {};
        }

        auto terrain = bakeTerrainSlab(context);
        PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, terrain);
        if (context) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, context->error());
        }

        auto colliders = physics::ChunkColliders::install(
            {1.0f / static_cast<float>(cellsPerMetre()), 0.0f, 0.0f, grid().edge(), grid().edge()});
        PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, colliders);

        constexpr physics::Scene::Desc desc{
            .m_gravity_x = 0.0f,
            .m_gravity_y = kGravityY,
            .m_fixed_dt = 1.0f / 60.0f,
            .m_substeps = 4u,
            .m_enable_sleep = false};
        if (const std::error_code error = m_scene.initialize(desc)) {
            return error;
        }

        m_colliders = std::move(*colliders);
        m_terrain_slab.emplace(std::move(*terrain));
        m_physics_ready = true;
        return {};
    }

    void ColonyDriver::shutdownPhysics() noexcept {
        if (not m_physics_ready) {
            return;
        }
        m_bodies = Array<AgentBody>{};
        (void) m_scene.clear();
        (void) m_scene.shutdown();
        (void) m_scene.dispose();
        m_colliders = physics::ChunkColliders{};
        m_collider_interest.clear();
        m_terrain_slab.reset();
        m_physics_ready = false;
    }

    std::error_code ColonyDriver::spawnColonyAgents(const IContext *const context) {
        std::optional<sim::Entity> controlled;

        if (const auto *const prepared = preparedWorld()) {
            if (context) {
                PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, context->error());
            }
            const auto &start = prepared->generated().m_start;
            const auto cell = metreToFineCell(
                {start.m_spawn_x_m, start.m_spawn_y_m}, kFineCellsPerMetre, grid().edge());
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, cell);
            const auto entity = m_registry.create();
            const u64 key = (static_cast<u64>(entity.m_generation) << 32u) | entity.m_index;
            m_registry.emplace<Agent>(entity, Agent{.m_key = key, .m_spawn = *cell});
            m_registry.emplace<Needs>(entity, Needs{});
            m_registry.emplace<sim::BodyState>(
                entity, sim::BodyState{static_cast<float>(start.m_spawn_x_m), static_cast<float>(start.m_spawn_y_m)});
            m_registry.emplace<sim::BodyDefinition>(
                entity, sim::BodyDefinition{
                            .m_motion = sim::EMotionKind::dynamic,
                            .m_geometry = sim::EBodyGeometry::box,
                            .m_half_width = static_cast<float>(kWorldCompileParameters.m_actor_half_width_m),
                            .m_half_height = static_cast<float>(kWorldCompileParameters.m_actor_half_height_m),
                            .m_fixed_rotation = true});
            controlled = entity;
        } else {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, std::errc::operation_not_permitted);
        }

        if (const std::error_code error = createAgentBodies(context)) {
            return error;
        }
        if (controlled) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, assignControl(controlled));
        }
        refreshAgents();
        return {};
    }

    std::error_code ColonyDriver::createAgentBodies(const IContext *const context) {
        m_bodies = Array<AgentBody>{};
        Array<u64> keys{};
        Array<physics::BodyDefinition> definitions{};
        Array<sim::Entity> owners{};

        for (const auto &[entity, agent]: m_registry.view<Agent>()) {
            if (context) {
                PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, context->error());
            }
            (void) agent;
            const sim::BodyState *pose = m_registry.get<sim::BodyState>(entity);
            const sim::BodyDefinition *definition = m_registry.get<sim::BodyDefinition>(entity);
            const Agent *identity = m_registry.get<Agent>(entity);
            if (pose == nullptr or definition == nullptr or identity == nullptr) {
                return std::make_error_code(std::errc::invalid_argument);
            }
            keys.push_back(identity->m_key);
            definitions.push_back(mirrorDefinition(*pose, *definition, pose->m_velocity_x, pose->m_velocity_y));
            owners.push_back(entity);
        }

        if (not keys.empty()) {
            Array<physics::BodyHandle> handles{};
            handles.resize(keys.size());
            if (const std::error_code error = m_scene.createBodies(
                    std::span<const u64>{keys.data(), keys.size()},
                    std::span<const physics::BodyDefinition>{definitions.data(), definitions.size()},
                    std::span<physics::BodyHandle>{handles.data(), handles.size()})) {
                return error;
            }
            for (std::size_t index = 0u; index < owners.size(); ++index) {
                const Agent *identity = m_registry.get<Agent>(owners[index]);
                const sim::BodyState *restored = m_registry.get<sim::BodyState>(owners[index]);
                m_bodies.push_back(
                    AgentBody{
                        .m_entity = owners[index],
                        .m_key = identity != nullptr ? identity->m_key : 0u,
                        .m_handle = handles[index],
                        .m_velocity_x = restored != nullptr ? restored->m_velocity_x : 0.0f,
                        .m_velocity_y = restored != nullptr ? restored->m_velocity_y : 0.0f});
            }
        }
        // Materialize the spawn neighbourhood synchronously so agents never
        // free-fall through unbuilt chains on their first ticks.
        // Rebuild the slot-indexed body lookup wholesale (restoreBodies
        // inherits this via createAgentBodies).
        m_body_by_slot.assign(m_registry.slotCount(), none_v);
        for (u32 index = 0u; index < m_bodies.size(); ++index) {
            m_body_by_slot[m_bodies[index].m_entity.m_index] = index;
        }

        if (context) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, context->error());
        }

        return refreshBlockColliders();
    }

    void ColonyDriver::refreshAgents() {
        m_next_agents.clear();

        for (const auto &[entity, agent]: m_registry.view<Agent>()) {
            const sim::BodyState *pose = m_registry.get<sim::BodyState>(entity);
            if (pose == nullptr) {
                continue;
            }
            const Plan *plan = m_registry.get<Plan>(entity);
            AgentSummary row{};
            row.m_key = agent.m_key;
            row.m_x = pose->m_x;
            row.m_y = pose->m_y;
            row.m_has_plan = plan != nullptr;
            if (const auto *const needs = m_registry.get<Needs>(entity)) {
                row.m_needs = *needs;
            }

            if (plan != nullptr) {
                row.m_goal = static_cast<u32>(plan->m_goal);
                row.m_pc = plan->m_pc;
                row.m_replans = plan->m_replans;
            }
            m_next_agents.push_back(row);
        }

        if (m_agents != m_next_agents) {
            std::swap(m_agents, m_next_agents);
            ++m_agent_summary_revision;
        }
    }

    std::error_code ColonyDriver::moveAgent(const sim::Entity entity) noexcept {
        Intent intent{};
        const auto resolved = m_controlled == entity
                                  ? playerIntent(m_registry, entity, m_player_command, intent, cellsPerMetre())
                                  : agentIntent(m_colony.grid(), m_registry, m_finder, entity, intent, cellsPerMetre());
        PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, resolved);

        const u32 slot = entity.m_index;
        const bool indexed = slot < m_body_by_slot.size() and m_body_by_slot[slot] != none_v;
        const u32 entry = indexed ? m_body_by_slot[slot] : 0u;
        if (not indexed or entry >= m_bodies.size() or m_bodies[entry].m_entity != entity) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, std::errc::invalid_argument);
        }

        AgentBody &body = m_bodies[entry];
        const auto state = m_scene.state(body.m_handle);
        if (not state) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, state.error());
        }

        // Horizontal locomotion preserves falling momentum. Ladder intent
        // owns vertical speed only while gravity is explicitly disabled.
        const float velocity_y = intent.m_climbing ? intent.m_velocity_y : state->m_velocity_y;
        PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, m_scene.setGravityEnabled(body.m_handle, not intent.m_climbing));
        PPR_RETURN_ERROR_ON_FAIL(
            ColonyPreparation, m_scene.setLinearVelocity(body.m_handle, intent.m_velocity_x, velocity_y));
        body.m_velocity_x = intent.m_velocity_x;
        body.m_velocity_y = velocity_y;
        return {};
    }

    void ColonyDriver::moveAgents() noexcept {
        const hal::ProfileScope scope_move{"Colony.Move"};
        // Finish independent actors while retaining the first tick failure.
        for (const auto &[entity, agent]: m_registry.view<Agent>()) {
            (void) agent;
            PPR_RETAIN_ERROR_ON_FAIL(ColonyPreparation, m_step_error, moveAgent(entity));
        }
    }

    void ColonyDriver::mirrorBodyStates() noexcept {
        for (const AgentBody &entry: m_bodies) {
            const auto state = m_scene.state(entry.m_handle);
            sim::BodyState *pose = m_registry.get<sim::BodyState>(entry.m_entity);
            if (not state or pose == nullptr) {
                if (not m_step_error) {
                    m_step_error = state ? std::make_error_code(std::errc::invalid_argument) : state.error();
                }
                continue;
            }
            pose->m_x = state->m_x;
            pose->m_y = state->m_y;
            pose->m_angle = state->m_angle;
            pose->m_velocity_x = state->m_velocity_x;
            pose->m_velocity_y = state->m_velocity_y;
            pose->m_angular_velocity = state->m_angular_velocity;
        }
    }

    std::error_code ColonyDriver::collectColliderInterest(std::vector<physics::ColliderChunkPos> &needed) {
        agentNeighbourhood(m_registry, needed, cellsPerMetre(), grid());
        for (const auto &body: m_bodies) {
            PPR_RETURN_ERROR_ON_FAIL(
                ColonyPreparation, m_colliders.appendSweptInterest(m_scene, body.m_handle, sim::kChunkEdge, needed));
        }

        std::ranges::sort(needed);
        needed.erase(std::ranges::unique(needed).begin(), needed.end());
        return {};
    }

    void ColonyDriver::stepPhysics() {
        const hal::ProfileScope scope_physics{"Colony.Physics"};
        if (not m_physics_ready or m_step_error) {
            return;
        }
        if (not m_step_error) {
            m_step_stage = "colliders";
        }
        if (const std::error_code error = refreshBlockColliders()) {
            if (not m_step_error) {
                m_step_error = error;
            }
            return;
        }

        if (m_matter_runtime != nullptr) {
            m_step_stage = "matter-submit";
            m_matter_bodies.clear();
            for (const auto &body: m_bodies) {
                const auto snapshot = m_scene.boundarySnapshot(body.m_handle);
                if (not snapshot) {
                    PPR_RETAIN_ERROR_ON_FAIL(ColonyPreparation, m_step_error, snapshot.error());
                    return;
                }

                m_matter_bodies.push_back(*snapshot);
            }

            std::ranges::sort(m_matter_bodies, [](const auto &a, const auto &b) {
                return a.m_handle.m_entity < b.m_handle.m_entity;
            });
            auto predicted = predictMatterBodies(m_matter_bodies, m_matter->m_cell_metres, m_matter->m_profile);
            if (not predicted) {
                PPR_RETAIN_ERROR_ON_FAIL(ColonyPreparation, m_step_error, predicted.error());
                return;
            }

            const physics::ParticleCouplingEpoch epoch{
                m_world_generation, m_tick_count, m_matter->m_identity.m_terrain_revision};
            PPR_RETAIN_ERROR_ON_FAIL(ColonyPreparation, m_step_error, m_scene.beginParticleCoupling(epoch));
            if (m_step_error) {
                return;
            }
            m_coupling_open = true;

            matter::GpuRadialForce force{};
            force.m_gravity_scale = m_particle_tuning.m_gravity_scale;
            force.m_viscosity_scale = m_particle_tuning.m_viscosity_scale;
            force.m_step_limit = m_particle_tuning.m_step_limit;

            if (m_radial_force.m_acceleration_m_s2 != 0.0) {
                const double cell = m_matter->m_cell_metres;
                force.m_center_x = static_cast<float>(m_radial_force.m_x_m / cell + static_cast<double>(kMatterOrigin));
                force.m_center_y = static_cast<float>(m_radial_force.m_y_m / cell + static_cast<double>(kMatterOrigin));
                force.m_radius = static_cast<float>(m_radial_force.m_radius_m / cell);
                force.m_acceleration = static_cast<float>(m_radial_force.m_acceleration_m_s2 / cell);
            }

            PPR_ASSERT(
                m_update and m_update->m_mode == EUpdateMode::tick and m_update->m_phase == EUpdatePhase::writer);
            auto request = m_matter_runtime->beginResidentTick(
                m_update->m_ticket, m_update->m_numerical_source, std::move(*predicted),
                static_cast<u32>(m_matter_bodies.size()), force);
            if (not request) {
                PPR_RETAIN_ERROR_ON_FAIL(ColonyPreparation, m_step_error, request.error());
                return;
            }

            m_matter_request = *request;
            m_matter_operation = EMatterOperation::tick;
            m_update->m_phase = EUpdatePhase::pending;
            m_matter_pending = true;

            const auto admitted = finishMatterPhysics();
            if (not admitted) {
                PPR_RETAIN_ERROR_ON_FAIL(ColonyPreparation, m_step_error, admitted.error());
            }

            return;
        }

        if (not m_step_error) {
            m_step_stage = "scene-step";
        }
        {
            const hal::ProfileScope scope_step{"Colony.Physics.Step"};
            if (const std::error_code error = m_scene.step()) {
                if (not m_step_error) {
                    m_step_error = error;
                }
                return;
            }
        }

        if (not m_step_error) {
            m_step_stage = "mirror";
        }
        {
            const hal::ProfileScope scope_mirror{"Colony.Physics.Mirror"};
            mirrorBodyStates();
        }
    }

    // ------------------------------------------------------------------
    // packed terrain and block collider preparation
    // ------------------------------------------------------------------

    Expected<SlabTerrain> ColonyDriver::bakeTerrainSlab(const IContext *const context) const {
        const hal::ProfileScope scope{"Colony.Terrain.BakeSlab"};
        const u32 edge = grid().edge();
        Array<u32> words(static_cast<std::size_t>(edge) * edge, 0u);
        const auto *const catalog = contentCatalog();
        const auto lamp = serviceLampElement();
        const u32 lamp_x = m_service_lamp_position == EServiceLampPosition::original ? 30u : 37u;
        u32 lamp_cells{};
        std::bitset<65536u> solids;
        if (catalog) {
            for (const auto &material: catalog->materials()) {
                if (material.m_representation == EMaterialRepresentation::terrain and
                    material.m_phase == EMaterialPhase::solid) {
                    solids.set(material.m_numeric_id);
                }
            }
        }

        for (u32 cy = 0u; cy < grid().chunksPerEdge(); ++cy) {
            for (u32 cx = 0u; cx < grid().chunksPerEdge(); ++cx) {
                if (context) {
                    PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyPreparation, context->error());
                }

                const auto cells = grid().residentCells({cx, cy});
                if (not cells) {
                    continue;
                }

                for (u32 y = 0u; y < sim::kChunkEdge; ++y) {
                    u32 *const row = words.data() + (cy * sim::kChunkEdge + y) * edge + cx * sim::kChunkEdge;
                    for (u32 x = 0u; x < sim::kChunkEdge; ++x) {
                        const auto cell = (*cells)[y * sim::kChunkEdge + x];
                        if (cell.m_element == 0u) {
                            continue;
                        }

                        PPR_RETURN_UNEXPECTED_ON_FAIL(
                            ColonyPreparation, cell.m_element < 0xffffu and (not catalog or solids.test(cell.m_element))
                                                   ? std::error_code{}
                                                   : std::make_error_code(std::errc::invalid_argument));

                        if (lamp == cell.m_element) {
                            PPR_RETURN_UNEXPECTED_ON_FAIL(
                                ColonyPreparation,
                                cx == 0u and cy == 0u and x >= lamp_x and x < lamp_x + 2u and y >= 16u and y <= 17u
                                    ? std::error_code{}
                                    : std::make_error_code(std::errc::invalid_argument));
                            ++lamp_cells;
                        }

                        const auto word = lighting::packCell(cell.m_element, static_cast<double>(cell.m_temperature));
                        PPR_RETURN_UNEXPECTED_ON_FAIL(ColonyPreparation, word);
                        row[x] = *word;
                    }
                }
            }
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(
            ColonyPreparation,
            not lamp or lamp_cells == 4u ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        return SlabTerrain::create(edge, std::move(words));
    }

    std::error_code ColonyDriver::refreshBlockColliders(const std::span<const u32> changed_duals) {
        PPR_ASSERT(m_terrain_slab.has_value());
        const auto &terrain = *m_terrain_slab;

        std::vector<physics::ColliderChunkPos> needed;
        PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, collectColliderInterest(needed));
        const auto asNativeChunk = [](const physics::ColliderChunkPos pos) {
            return sim::ChunkPos{static_cast<u32>(pos.m_x), static_cast<u32>(pos.m_y)};
        };
        if (changed_duals.empty() and std::ranges::equal(needed, m_collider_interest, {}, asNativeChunk)) {
            return {};
        }

        Array<sim::ChunkPos> next_interest;
        next_interest.reserve(needed.size());
        for (const auto pos: needed) {
            next_interest.push_back(asNativeChunk(pos));
        }

        const u32 dual_edge = grid().edge() + 1u;
        Array<physics::ColliderDualChange> changes;
        changes.reserve(changed_duals.size());
        for (const u32 index: changed_duals) {
            changes.push_back({static_cast<i32>(index % dual_edge) - 1, static_cast<i32>(index / dual_edge) - 1});
        }

        PPR_RETURN_ERROR_ON_FAIL(
            ColonyPreparation,
            m_colliders.refreshBlocks(m_scene, terrain.caseWords(), changes, needed, sim::kChunkEdge));
        m_collider_interest = std::move(next_interest);
        return {};
    }

    // ------------------------------------------------------------------
    // driver diagnostics
    // ------------------------------------------------------------------

    std::span<const AgentSummary> ColonyDriver::agentSummaries() const noexcept {
        return std::span<const AgentSummary>{m_agents.data(), m_agents.size()};
    }

    std::error_code ColonyDriver::restoreBodies() {
        if (m_matter_runtime != nullptr) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, std::errc::operation_not_permitted);
        }

        PPR_RETURN_ERROR_ON_FAIL(
            ColonyPreparation,
            not m_edit ? std::error_code{} : std::make_error_code(std::errc::device_or_resource_busy));
        clearPlayerCommand();

        if (not m_physics_ready or m_step_error) {
            return std::make_error_code(std::errc::operation_not_permitted);
        }

        // Scene::clear preserves terrain chains. Recreate the disposable
        // physics world before releasing its collider handle owner.
        shutdownPhysics();
        PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, initPhysics());
        clearToolState();

        if (const std::error_code error = createAgentBodies()) {
            return error;
        }

        m_finder = Pathfinder{};
        refreshAgents();
        m_counts = pP::colony::pathCounts(m_registry);
        m_errands = liveErrandCount(m_registry);
        return {};
    }

    std::error_code ColonyDriver::rebuildReplayColliders(const sim::Snapshot &snapshot) {
        PPR_RETURN_ERROR_ON_FAIL(
            ColonyPreparation, snapshot.m_world_edge == grid().edge()
                                   ? std::error_code{}
                                   : std::make_error_code(std::errc::invalid_argument));

        PPR_RETURN_ERROR_ON_FAIL(
            ColonyPreparation,
            not m_edit ? std::error_code{} : std::make_error_code(std::errc::device_or_resource_busy));
        clearToolState();

        PPR_RETURN_ERROR_ON_FAIL(
            ColonyPreparation, m_terrain_slab and not matterAttached()
                                   ? std::error_code{}
                                   : std::make_error_code(std::errc::operation_not_permitted));
        auto current = bakeTerrainSlab();
        PPR_RETURN_ERROR_ON_FAIL(ColonyPreparation, current);

        const auto before = m_terrain_slab->caseWords();
        const auto after = current->caseWords();
        Array<u32> dirty;
        for (u32 index = 0u; index < after.size(); ++index) {
            const u32 difference = before[index] ^ after[index];
            if (difference == 0u) {
                continue;
            }

            for (u32 nibble = 0u; nibble < 8u; ++nibble) {
                if (((difference >> (nibble * 4u)) & 15u) != 0u) {
                    dirty.push_back(index * 8u + nibble);
                }
            }
        }

        m_terrain_slab.emplace(std::move(*current));
        return refreshBlockColliders(dirty);
    }

    sim::Snapshot ColonyDriver::snapshotWithBodies() {
        mirrorBodyStates();

        sim::Snapshot snap = sim::capture(m_colony.grid(), m_registry, m_seed);

        for (auto &record: snap.m_bodies.m_records) {
            for (const AgentBody &entry: m_bodies) {
                if (entry.m_entity == record.m_entity) {
                    const auto awake = m_scene.isAwake(entry.m_handle);
                    if (awake) {
                        record.m_awake = *awake;
                    }
                    break;
                }
            }
        }

        snap.m_bodies.m_replay_ticks = m_tick_count;
        return snap;
    }

    std::size_t ColonyDriver::chainCount(const sim::ChunkPos pos) const noexcept {
        if (not grid().contains(pos)) {
            return 0u;
        }

        constexpr u32 blocks_per_chunk = sim::kChunkEdge / kSlabBlockEdge;
        const u32 first_x = pos.m_x * blocks_per_chunk, first_y = pos.m_y * blocks_per_chunk;
        std::size_t count = 0u;
        for (u32 y = first_y; y < first_y + blocks_per_chunk; ++y) {
            for (u32 x = first_x; x < first_x + blocks_per_chunk; ++x) {
                count += m_colliders.chainCount({static_cast<i32>(x), static_cast<i32>(y)});
            }
        }

        return count;
    }
}
