module;
#include "pP/UnitTest.h"

module engine.tests.sim;

import engine.core;
import engine.physics;
import engine.sim;
import std;

namespace pP::tests::detail {
    // ------------------------------------------------------------------
    // physics
    // ------------------------------------------------------------------

    namespace PhysicsSuite {
        // ------------------------------------------------------------------
        // particle reaction admission and once-only publication
        // ------------------------------------------------------------------

        PPR_UNIT_TEST (particle_impulse_batch_rejects_atomically_and_retries_once) {
            physics::Scene scene;
            PPR_TEST_ASSERT(not scene.initialize({0.0f, 0.0f}));
            PPR_DEFER {
                PPR_TEST_ASSERT(not scene.shutdown());
            };
            const std::array<u64, 2u> entities{101u, 102u};
            std::array<physics::BodyDefinition, 2u> definitions{};
            for (auto &definition: definitions)
                definition.m_motion = physics::EMotion::dynamic;

            definitions[1u].m_x = 10.0f;
            std::array<physics::BodyHandle, 2u> handles{};
            PPR_TEST_ASSERT(not scene.createBodies(entities, definitions, handles));
            PPR_TEST_ASSERT(not scene.setAwake(handles[0u], false));
            const auto first = scene.boundarySnapshot(handles[0u]);
            const auto second = scene.boundarySnapshot(handles[1u]);
            PPR_TEST_ASSERT(first and second and first->m_mass > 0.0f and first->m_inertia > 0.0f);

            const physics::ParticleCouplingEpoch epoch{1u, 7u, 3u};
            std::array<physics::ParticleImpulse, 2u> impulses{
                physics::ParticleImpulse{handles[0u], first->m_state, first->m_mass * 2.0f, 0.0f, first->m_inertia},
                physics::ParticleImpulse{handles[1u], second->m_state, 0.0f, second->m_mass, 0.0f}};

            PPR_TEST_ASSERT(not scene.beginParticleCoupling(epoch));
            PPR_TEST_ASSERT(scene.step() == std::errc::device_or_resource_busy);
            ++impulses[1u].m_handle.m_serial;
            PPR_TEST_ASSERT(scene.applyParticleImpulses(epoch, impulses) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(scene.state(handles[0u]) == first->m_state);
            PPR_TEST_ASSERT(not *scene.isAwake(handles[0u]));

            impulses[1u].m_handle = handles[1u];
            impulses[1u].m_source.m_x += 1.0f;
            PPR_TEST_ASSERT(scene.validateParticleImpulses(epoch, impulses) == std::errc::state_not_recoverable);
            PPR_TEST_ASSERT(scene.applyParticleImpulses(epoch, impulses) == std::errc::state_not_recoverable);
            PPR_TEST_ASSERT(scene.state(handles[0u]) == first->m_state);

            impulses[1u].m_source = second->m_state;
            const physics::Scene &preflight = scene;
            PPR_TEST_ASSERT(not preflight.validateParticleImpulses(epoch, impulses));
            PPR_TEST_ASSERT(scene.state(handles[0u]) == first->m_state);
            PPR_TEST_ASSERT(not *scene.isAwake(handles[0u]));

            PPR_TEST_ASSERT(not scene.applyParticleImpulses(epoch, impulses));
            const auto applied = scene.state(handles[0u]);
            PPR_TEST_ASSERT(applied and applied->m_velocity_x == 2.0f and applied->m_angular_velocity == 1.0f);
            PPR_TEST_ASSERT(*scene.isAwake(handles[0u]));

            PPR_TEST_ASSERT(scene.applyParticleImpulses(epoch, impulses) == std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(scene.beginParticleCoupling(epoch) == std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(scene.beginParticleCoupling({1u, 7u, 4u}) == std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(scene.beginParticleCoupling({1u, 6u, 3u}) == std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(scene.beginParticleCoupling({2u, 8u, 3u}) == std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(scene.state(handles[0u]) == applied);

            const physics::ParticleCouplingEpoch next{1u, 8u, 3u};
            PPR_TEST_ASSERT(not scene.beginParticleCoupling(next));
            PPR_TEST_ASSERT(not scene.cancelParticleCoupling(next));
            PPR_TEST_ASSERT(not scene.beginParticleCoupling(next));
            PPR_TEST_ASSERT(not scene.cancelParticleCoupling(next));
            PPR_TEST_ASSERT(not scene.step());

            PPR_TEST_ASSERT(not scene.clear());
            PPR_TEST_ASSERT(not scene.state(handles[0u]));
            const physics::ParticleCouplingEpoch rebound{2u, 0u, 1u};
            PPR_TEST_ASSERT(not scene.beginParticleCoupling(rebound));
            PPR_TEST_ASSERT(not scene.applyParticleImpulses(rebound, {}));
            PPR_TEST_ASSERT(scene.beginParticleCoupling(rebound) == std::errc::operation_not_permitted);

            // One-way publication advances the same frontier while leaving
            // sleeping bodies and their velocity/pose completely untouched.
            PPR_TEST_ASSERT(not scene.clear());
            PPR_TEST_ASSERT(not scene.createBodies(entities, definitions, handles));
            PPR_TEST_ASSERT(not scene.setAwake(handles[0u], false));
            const auto before_one_way = scene.state(handles[0u]);
            PPR_TEST_ASSERT(before_one_way.has_value());

            const physics::ParticleCouplingEpoch one_way{3u, 4u, 2u};
            PPR_TEST_ASSERT(not scene.beginParticleCoupling(one_way));
            PPR_TEST_ASSERT(scene.commitParticleCoupling({3u, 3u, 2u}) == std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(scene.step() == std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(not scene.cancelParticleCoupling(one_way));
            PPR_TEST_ASSERT(not scene.beginParticleCoupling(one_way));

            PPR_TEST_ASSERT(not scene.commitParticleCoupling(one_way));
            PPR_TEST_ASSERT(scene.state(handles[0u]) == before_one_way);
            PPR_TEST_ASSERT(not *scene.isAwake(handles[0u]));
            PPR_TEST_ASSERT(scene.commitParticleCoupling(one_way) == std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(scene.beginParticleCoupling(one_way) == std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(not scene.step());
            PPR_TEST_ASSERT(scene.state(handles[0u]) == before_one_way);
            PPR_TEST_ASSERT(not *scene.isAwake(handles[0u]));
        };

        // ------------------------------------------------------------------
        // shared contour topology and body behavior
        // ------------------------------------------------------------------

        template<i32 Extent = 32>
        struct ContourFixture {
            static constexpr i32 kExtent = Extent;
            static constexpr u32 kChunkEdge = 16u;
            static constexpr i32 kStride = kExtent + 1;
            static constexpr std::size_t kWordCount = (kStride * kStride + 7) / 8;

            std::array<u32, kWordCount> words{};
            std::array<bool, kExtent * kExtent> cells{};

            [[nodiscard]] static physics::ColliderGridGeometry geometry(
                const float cell_size = 1.0f, const float origin_x = 0.0f, const float origin_y = 0.0f) {
                return {cell_size, origin_x, origin_y, kExtent, kExtent};
            }

            void solid(const i32 x, const i32 y, const bool value) {
                cells[static_cast<std::size_t>(y * kExtent + x)] = value;
            }

            [[nodiscard]] std::vector<physics::ColliderDualChange> update() {
                const auto solidAt = [&](const i32 x, const i32 y) {
                    if (x < 0 or y < 0 or x >= kExtent or y >= kExtent) {
                        return true;
                    }
                    return cells[static_cast<std::size_t>(y * kExtent + x)];
                };

                std::vector<physics::ColliderDualChange> dirty;
                for (i32 y = -1; y < kExtent; ++y) {
                    for (i32 x = -1; x < kExtent; ++x) {
                        const u32 mask = static_cast<u32>(solidAt(x, y)) |
                                         (static_cast<u32>(solidAt(x + 1, y)) << 1u) |
                                         (static_cast<u32>(solidAt(x + 1, y + 1)) << 2u) |
                                         (static_cast<u32>(solidAt(x, y + 1)) << 3u);
                        const u32 index = static_cast<u32>((y + 1) * kStride + x + 1);
                        const u32 shift = 4u * (index % 8u);
                        u32 &word = words[index / 8u];
                        const u32 previous = (word >> shift) & 15u;
                        if (previous != mask) {
                            dirty.push_back({x, y});
                            word = (word & ~(15u << shift)) | (mask << shift);
                        }
                    }
                }
                return dirty;
            }

            [[nodiscard]] std::error_code refresh(
                physics::Scene &scene, physics::ChunkColliders &colliders,
                const std::span<const physics::ColliderChunkPos> interest) {
                const auto dirty = update();
                return colliders.refreshBlocks(scene, words, dirty, interest, kChunkEdge);
            }
        };

        [[nodiscard]] bool samePoint(const physics::ChainPoint a, const physics::ChainPoint b) {
            return a.m_x == b.m_x and a.m_y == b.m_y;
        }

        [[nodiscard]] std::optional<physics::ChainDefinition> closedChain(
            const physics::ChunkColliders &colliders, std::size_t ordinal) {
            for (std::size_t index = 0u; auto chain = colliders.blockChain({0, 0}, index); ++index) {
                if (chain->m_loop) {
                    if (ordinal == 0u) {
                        return chain;
                    }
                    --ordinal;
                }
            }
            return std::nullopt;
        }

        PPR_UNIT_TEST (block_chains_preserve_directed_facets_and_disjoint_saddles) {
            physics::Scene scene;
            PPR_TEST_ASSERT(not scene.initialize({}));
            auto colliders = physics::ChunkColliders::install({1.0f, 0.0f, 0.0f, 32u, 32u});
            PPR_TEST_ASSERT(colliders.has_value());

            ContourFixture<> fixture;
            const std::array needed{physics::ColliderChunkPos{0, 0}};
            const auto update = [&] { return fixture.refresh(scene, *colliders, needed); };
            const auto follows = [](std::span<const physics::ChainPoint> line, physics::ChainPoint from,
                                     physics::ChainPoint to) {
                const auto start = std::ranges::find_if(line, [&](const auto point) { return samePoint(point, from); });
                return start != line.end() and samePoint(start + 1 == line.end() ? line.front() : *(start + 1), to);
            };

            fixture.solid(6, 6, true);
            PPR_TEST_ASSERT(not update());
            const auto corner = closedChain(*colliders, 0u);
            PPR_TEST_ASSERT(corner and corner->m_points.size() == 16u and not closedChain(*colliders, 1u));
            const std::array<physics::ChainPoint, 5u> arc{{
                {7.0f, 6.5f},
                {6.5f + 15.0f / 32.0f, 6.5f + 7.0f / 32.0f},
                {6.5f + 12.0f / 32.0f, 6.5f + 12.0f / 32.0f},
                {6.5f + 7.0f / 32.0f, 6.5f + 15.0f / 32.0f},
                {6.5f, 7.0f},
            }};
            for (std::size_t i = 1u; i < arc.size(); ++i) {
                PPR_TEST_ASSERT(follows(corner->m_points, arc[i - 1u], arc[i]));
            }

            fixture.solid(7, 6, true);
            PPR_TEST_ASSERT(not update());
            const auto adjacent = closedChain(*colliders, 0u);
            PPR_TEST_ASSERT(adjacent and adjacent->m_points.size() == 18u and not closedChain(*colliders, 1u));
            PPR_TEST_ASSERT(follows(adjacent->m_points, {7.5f, 7.0f}, {6.5f, 7.0f}));

            fixture.solid(7, 6, false);
            fixture.solid(7, 7, true);
            PPR_TEST_ASSERT(not update());
            const auto first = closedChain(*colliders, 0u);
            const auto second = closedChain(*colliders, 1u);
            PPR_TEST_ASSERT(first and second and not closedChain(*colliders, 2u));
            PPR_TEST_ASSERT(first->m_points.size() == 16u and second->m_points.size() == 16u);
            for (const auto point: first->m_points) {
                PPR_TEST_ASSERT(
                    std::ranges::none_of(second->m_points, [&](const auto other) { return samePoint(point, other); }));
            }

            PPR_TEST_ASSERT(not scene.shutdown());
        };

        PPR_UNIT_TEST (block_ghosts_follow_incident_chords_across_interest_and_edits) {
            physics::Scene scene;
            PPR_TEST_ASSERT(not scene.initialize({}));
            auto colliders = physics::ChunkColliders::install({1.0f, 0.0f, 0.0f, 32u, 32u});
            PPR_TEST_ASSERT(colliders.has_value());
            ContourFixture<> fixture;
            const std::array needed{physics::ColliderChunkPos{1, 0}, physics::ColliderChunkPos{0, 0}};
            const auto update = [&](const std::size_t interest) {
                return fixture.refresh(scene, *colliders, std::span{needed}.first(interest));
            };
            const auto seamLine =
                [&](const physics::ColliderBlockPos block) -> std::optional<physics::ChainDefinition> {
                for (std::size_t i = 0u; auto line = colliders->blockChain(block, i); ++i) {
                    if (samePoint(line->m_points.front(), {15.5f, 6.0f}) or
                        samePoint(line->m_points.front(), {15.5f, 7.0f})) {
                        return line;
                    }
                }
                return std::nullopt;
            };

            fixture.solid(15, 6, true);
            PPR_TEST_ASSERT(not update(1u));
            PPR_TEST_ASSERT(not colliders->blockChain({0, 0}, 0u));
            const auto solo = seamLine({1, 0});
            PPR_TEST_ASSERT(solo and not solo->m_loop);
            const auto original_ghost = solo->m_ghost_after;

            PPR_TEST_ASSERT(not update(2u));
            const auto left = seamLine({0, 0});
            const auto right = seamLine({1, 0});
            PPR_TEST_ASSERT(left and right and not left->m_loop and not right->m_loop);
            PPR_TEST_ASSERT(samePoint(left->m_points.back(), right->m_points.front()));
            PPR_TEST_ASSERT(samePoint(right->m_points.back(), left->m_points.front()));
            PPR_TEST_ASSERT(samePoint(left->m_ghost_after, right->m_points[1u]));
            PPR_TEST_ASSERT(samePoint(right->m_ghost_after, left->m_points[1u]));
            PPR_TEST_ASSERT(samePoint(left->m_ghost_before, right->m_points[right->m_points.size() - 2u]));
            PPR_TEST_ASSERT(samePoint(right->m_ghost_before, left->m_points[left->m_points.size() - 2u]));
            PPR_TEST_ASSERT(samePoint(right->m_ghost_after, original_ghost));

            fixture.solid(14, 6, true);
            PPR_TEST_ASSERT(not update(1u));
            PPR_TEST_ASSERT(not colliders->blockChain({0, 0}, 0u));
            const auto edited = seamLine({1, 0});
            PPR_TEST_ASSERT(edited and samePoint(edited->m_points.back(), {15.5f, 7.0f}));
            PPR_TEST_ASSERT(samePoint(edited->m_ghost_after, {14.5f, 7.0f}));

            PPR_TEST_ASSERT(not scene.step());
            PPR_TEST_ASSERT(not scene.shutdown());
        };

        PPR_UNIT_TEST (swept_interest_materializes_a_distant_wall_before_the_step) {
            physics::Scene scene;
            const physics::Scene::Desc desc{0.0f, 0.0f, 0.5f, 4u, false};
            PPR_TEST_ASSERT(not scene.initialize(desc));
            auto fixture = std::make_unique<ContourFixture<768>>();
            auto colliders = physics::ChunkColliders::install(fixture->geometry(0.0625f));
            PPR_TEST_ASSERT(colliders.has_value());

            for (i32 y = 304; y <= 335; ++y) {
                fixture->solid(520, y, true);
            }

            const std::array padded{
                physics::ColliderChunkPos{0, 1}, physics::ColliderChunkPos{1, 1}, physics::ColliderChunkPos{2, 1},
                physics::ColliderChunkPos{0, 2}, physics::ColliderChunkPos{1, 2}, physics::ColliderChunkPos{2, 2},
                physics::ColliderChunkPos{0, 3}, physics::ColliderChunkPos{1, 3}, physics::ColliderChunkPos{2, 3}};
            constexpr u32 chunk_edge = 128u;
            const auto dirty = fixture->update();
            PPR_TEST_ASSERT(not colliders->refreshBlocks(scene, fixture->words, dirty, padded, chunk_edge));
            constexpr physics::ColliderBlockPos wall_block{32, 20};
            PPR_TEST_ASSERT(colliders->chainCount(wall_block) == 0u);
            const auto initial = colliders->activeBlocks();
            const std::vector<physics::ColliderBlockPos> stationary(initial.begin(), initial.end());

            const std::array<u64, 1u> keys{1u};
            const std::array bodies{physics::BodyDefinition{
                .m_motion = physics::EMotion::dynamic,
                .m_x = 14.0f,
                .m_y = 20.25f,
                .m_half_width = 0.25f,
                .m_half_height = 0.25f,
                .m_is_bullet = true}};
            std::array<physics::BodyHandle, 1u> handles{};
            PPR_TEST_ASSERT(not scene.createBodies(keys, bodies, handles));

            std::vector<physics::ColliderChunkPos> interest(padded.begin(), padded.end());
            PPR_TEST_ASSERT(not colliders->appendSweptInterest(scene, handles[0], chunk_edge, interest));
            PPR_TEST_ASSERT(not colliders->refreshBlocks(scene, fixture->words, {}, interest, chunk_edge));
            PPR_TEST_ASSERT(std::ranges::equal(colliders->activeBlocks(), stationary));

            PPR_TEST_ASSERT(not scene.setLinearVelocity(handles[0], 60.0f, 0.0f));
            PPR_TEST_ASSERT(not colliders->appendSweptInterest(scene, handles[0], chunk_edge, interest));
            PPR_TEST_ASSERT(std::ranges::find(interest, physics::ColliderChunkPos{3, 2}) != interest.end());
            PPR_TEST_ASSERT(std::ranges::find(interest, physics::ColliderChunkPos{4, 2}) != interest.end());
            PPR_TEST_ASSERT(std::ranges::find(interest, physics::ColliderChunkPos{5, 2}) != interest.end());

            PPR_TEST_ASSERT(not colliders->refreshBlocks(scene, fixture->words, {}, interest, chunk_edge));
            PPR_TEST_ASSERT(colliders->chainCount(wall_block) > 0u);
            PPR_TEST_ASSERT(std::ranges::binary_search(colliders->activeBlocks(), physics::ColliderBlockPos{44, 20}));
            PPR_TEST_ASSERT(scene.state(handles[0])->m_x == 14.0f);

            PPR_TEST_ASSERT(not scene.step());
            const auto stopped = scene.state(handles[0]);
            PPR_TEST_ASSERT(stopped and stopped->m_x > 31.0f and stopped->m_x < 32.5f);
            PPR_TEST_ASSERT(not scene.shutdown());

            physics::Scene unobstructed;
            PPR_TEST_ASSERT(not unobstructed.initialize(desc));
            PPR_TEST_ASSERT(not unobstructed.createBodies(keys, bodies, handles));
            PPR_TEST_ASSERT(not unobstructed.setLinearVelocity(handles[0], 60.0f, 0.0f));
            PPR_TEST_ASSERT(not unobstructed.step());
            const auto free = unobstructed.state(handles[0]);
            PPR_TEST_ASSERT(free and free->m_x > 40.0f);
            PPR_TEST_ASSERT(not unobstructed.shutdown());
        };

        PPR_UNIT_TEST (swept_interest_covers_rotation_and_exact_native_seam_contact) {
            physics::Scene scene;
            PPR_TEST_ASSERT(not scene.initialize({0.0f, 0.0f}));
            auto colliders = physics::ChunkColliders::install({0.0625f, 0.0f, 0.0f, 512u, 512u});
            PPR_TEST_ASSERT(colliders.has_value());

            const std::array<u64, 2u> keys{1u, 2u};
            const std::array bodies{
                physics::BodyDefinition{
                    .m_motion = physics::EMotion::dynamic,
                    .m_x = 15.625f,
                    .m_y = 12.0f,
                    .m_angular_velocity = 90.0f,
                    .m_half_width = 0.125f,
                    .m_half_height = 0.5f},
                physics::BodyDefinition{
                    .m_motion = physics::EMotion::dynamic,
                    .m_geometry = physics::EGeometry::circle,
                    .m_x = 8.25f,
                    .m_y = 12.0f,
                    .m_half_width = 0.25f,
                    .m_half_height = 0.25f}};
            std::array<physics::BodyHandle, 2u> handles{};
            PPR_TEST_ASSERT(not scene.createBodies(keys, bodies, handles));

            std::vector<physics::ColliderChunkPos> interest;
            PPR_TEST_ASSERT(not colliders->appendSweptInterest(scene, handles[0], 128u, interest));
            const std::array rotating{physics::ColliderChunkPos{1, 1}, physics::ColliderChunkPos{2, 1}};
            PPR_TEST_ASSERT(std::ranges::equal(interest, rotating));

            interest.clear();
            PPR_TEST_ASSERT(not colliders->appendSweptInterest(scene, handles[1], 128u, interest));
            const std::array touching{physics::ColliderChunkPos{0, 1}, physics::ColliderChunkPos{1, 1}};
            PPR_TEST_ASSERT(std::ranges::equal(interest, touching));
            PPR_TEST_ASSERT(not scene.shutdown());
        };

        PPR_UNIT_TEST (collider_interest_enumerates_inclusive_blocks_once_at_1024_edge) {
            physics::Scene scene;
            PPR_TEST_ASSERT(not scene.initialize({}));
            constexpr u32 extent = 1024u;
            constexpr u32 chunk_edge = 128u;
            auto colliders = physics::ChunkColliders::install({1.0f / 3.0f, 0.0f, 0.0f, extent, extent});
            PPR_TEST_ASSERT(colliders.has_value());
            const std::vector<u32> words(((extent + 1u) * (extent + 1u) + 7u) / 8u, 0xffffffffu);
            const std::array chunks{
                physics::ColliderChunkPos{3, 3}, physics::ColliderChunkPos{2, 3}, physics::ColliderChunkPos{3, 3}};

            PPR_TEST_ASSERT(not colliders->refreshBlocks(scene, words, {}, chunks, chunk_edge));
            // x duals [255,511] -> blocks [16,32]; y duals [383,511] -> [24,32].
            const auto blocks = colliders->activeBlocks();
            PPR_TEST_ASSERT(blocks.size() == 17u * 9u);
            std::size_t ordinal = 0u;
            for (i32 y = 24; y <= 32; ++y) {
                for (i32 x = 16; x <= 32; ++x) {
                    PPR_TEST_ASSERT(blocks[ordinal++] == (physics::ColliderBlockPos{x, y}));
                }
            }

            const std::array rim{physics::ColliderChunkPos{7, 7}};
            PPR_TEST_ASSERT(not colliders->refreshBlocks(scene, words, {}, rim, chunk_edge));
            const auto rim_blocks = colliders->activeBlocks();
            PPR_TEST_ASSERT(rim_blocks.size() == 9u * 9u);
            PPR_TEST_ASSERT(rim_blocks.front() == (physics::ColliderBlockPos{56, 56}));
            PPR_TEST_ASSERT(rim_blocks.back() == (physics::ColliderBlockPos{64, 64}));
            PPR_TEST_ASSERT(not scene.shutdown());
        };

        PPR_UNIT_TEST (collider_install_rejects_cells_shorter_than_the_minimum_chord) {
            const auto too_small = physics::ChunkColliders::install({0.0548f, 0.0f, 0.0f, 32u, 32u});
            const auto supported = physics::ChunkColliders::install({0.055f, 0.0f, 0.0f, 32u, 32u});

            PPR_TEST_ASSERT(not too_small and too_small.error() == std::errc::invalid_argument);
            PPR_TEST_ASSERT(supported.has_value());
        };

        PPR_UNIT_TEST (shared_contours_preserve_all_binary_topologies) {
            for (u32 bits = 0u; bits < 16u; ++bits) {
                physics::Scene scene;
                PPR_TEST_ASSERT(not scene.initialize({}));
                ContourFixture<> fixture;
                auto colliders = physics::ChunkColliders::install(fixture.geometry());
                PPR_TEST_ASSERT(colliders.has_value());

                fixture.solid(5, 5, (bits & 1u) != 0u);
                fixture.solid(6, 5, (bits & 2u) != 0u);
                fixture.solid(6, 6, (bits & 4u) != 0u);
                fixture.solid(5, 6, (bits & 8u) != 0u);
                const std::array interest{physics::ColliderChunkPos{0, 0}};
                PPR_TEST_ASSERT(not fixture.refresh(scene, *colliders, interest));

                const std::size_t expected = bits == 0u ? 0u : (bits == 5u or bits == 10u ? 2u : 1u);
                PPR_TEST_ASSERT(expected == 0u or closedChain(*colliders, expected - 1u));
                PPR_TEST_ASSERT(not closedChain(*colliders, expected));
                PPR_TEST_ASSERT(not scene.shutdown());
            }
        };

        PPR_UNIT_TEST (four_block_corner_edits_refresh_every_contour_owner) {
            physics::Scene scene;
            PPR_TEST_ASSERT(not scene.initialize({}));
            ContourFixture<64> fixture;
            auto colliders = physics::ChunkColliders::install(fixture.geometry());
            PPR_TEST_ASSERT(colliders.has_value());
            const std::array interest{physics::ColliderChunkPos{1, 1}, physics::ColliderChunkPos{1, 1}};
            const std::array owners{
                physics::ColliderBlockPos{1, 1}, physics::ColliderBlockPos{2, 1}, physics::ColliderBlockPos{1, 2},
                physics::ColliderBlockPos{2, 2}};

            PPR_TEST_ASSERT(not fixture.refresh(scene, *colliders, interest));
            for (const auto block: owners) {
                PPR_TEST_ASSERT(colliders->chainCount(block) == 0u);
            }

            fixture.solid(31, 31, true);
            PPR_TEST_ASSERT(not fixture.refresh(scene, *colliders, interest));
            for (const auto block: owners) {
                PPR_TEST_ASSERT(colliders->chainCount(block) == 1u);
            }
            PPR_TEST_ASSERT(not scene.step());

            fixture.solid(31, 31, false);
            PPR_TEST_ASSERT(not fixture.refresh(scene, *colliders, interest));
            for (const auto block: owners) {
                PPR_TEST_ASSERT(colliders->chainCount(block) == 0u);
            }
            PPR_TEST_ASSERT(not scene.step());
            PPR_TEST_ASSERT(not scene.shutdown());
        };

        PPR_UNIT_TEST (contour_metric_transform_and_protected_exterior_match_physics) {
            physics::Scene scene;
            PPR_TEST_ASSERT(not scene.initialize({}));
            ContourFixture<8> fixture;
            const auto geometry = fixture.geometry(1.0f / 3.0f, 10.0f, -2.0f);
            auto colliders = physics::ChunkColliders::install(geometry);
            PPR_TEST_ASSERT(colliders.has_value());
            const std::array interest{physics::ColliderChunkPos{0, 0}};
            PPR_TEST_ASSERT(not fixture.refresh(scene, *colliders, interest));

            const std::array<u64, 1u> keys{1u};
            std::array<physics::BodyDefinition, 1u> definitions{};
            definitions[0u].m_motion = physics::EMotion::dynamic;
            definitions[0u].m_x = 11.5f;
            definitions[0u].m_y = -1.0f;
            definitions[0u].m_half_width = 0.1f;
            definitions[0u].m_half_height = 0.1f;
            definitions[0u].m_fixed_rotation = true;
            std::array<physics::BodyHandle, 1u> handles{};
            PPR_TEST_ASSERT(not scene.createBodies(keys, definitions, handles));
            for (u32 tick = 0u; tick < 120u; ++tick) {
                PPR_TEST_ASSERT(not scene.step());
            }
            PPR_TEST_ASSERT(std::abs(scene.state(handles[0u])->m_y - (-1.9f)) < 0.03f);
            const auto invalid = physics::ChunkColliders::install(fixture.geometry(0.0f));
            PPR_TEST_ASSERT(not invalid and invalid.error() == std::errc::invalid_argument);
            PPR_TEST_ASSERT(not scene.shutdown());
        };

        PPR_UNIT_TEST (checked_locomotion_preserves_body_identity_and_controls_gravity) {
            physics::Scene scene;
            PPR_TEST_ASSERT(scene.setLinearVelocity({}, 1.0f, 0.0f) == std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(scene.setGravityEnabled({}, false) == std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(not scene.initialize({}));
            const std::array<u64, 2u> entities{17u, 18u};
            std::array<physics::BodyDefinition, 2u> definitions{};
            definitions[0u].m_motion = physics::EMotion::dynamic;
            definitions[0u].m_y = 10.0f;
            definitions[1u].m_x = 100.0f;
            std::array<physics::BodyHandle, 2u> handles{};
            PPR_TEST_ASSERT(not scene.createBodies(entities, definitions, handles));
            const auto original = handles[0u];
            PPR_TEST_ASSERT(not scene.setLinearVelocity(original, 2.0f, 3.0f));
            auto state = scene.state(original);
            PPR_TEST_ASSERT(state and state->m_velocity_x == 2.0f and state->m_velocity_y == 3.0f);
            PPR_TEST_ASSERT(
                scene.setLinearVelocity(original, std::numeric_limits<float>::quiet_NaN(), 0.0f) ==
                std::errc::invalid_argument);
            PPR_TEST_ASSERT(scene.state(original) == state);
            PPR_TEST_ASSERT(
                scene.setLinearVelocity(original, 0.0f, std::numeric_limits<float>::infinity()) ==
                std::errc::invalid_argument);
            PPR_TEST_ASSERT(scene.state(original) == state);
            PPR_TEST_ASSERT(scene.setLinearVelocity(handles[1u], 1.0f, 0.0f) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(scene.setGravityEnabled(handles[1u], false) == std::errc::invalid_argument);

            PPR_TEST_ASSERT(not scene.setLinearVelocity(original, -2.0f, 0.0f));
            PPR_TEST_ASSERT(not scene.setGravityEnabled(original, false));
            PPR_TEST_ASSERT(not scene.step());
            state = scene.state(original);
            PPR_TEST_ASSERT(state and state->m_velocity_x == -2.0f and state->m_velocity_y == 0.0f);
            PPR_TEST_ASSERT(state->m_y == 10.0f);
            PPR_TEST_ASSERT(not scene.setLinearVelocity(original, 0.0f, 0.0f));
            for (u32 tick = 0u; tick < 180u; ++tick) {
                PPR_TEST_ASSERT(not scene.step());
            }
            PPR_TEST_ASSERT(scene.isAwake(original).has_value() and not *scene.isAwake(original));
            PPR_TEST_ASSERT(not scene.setGravityEnabled(original, false));
            PPR_TEST_ASSERT(not *scene.isAwake(original));
            PPR_TEST_ASSERT(not scene.setLinearVelocity(original, 1.0e-30f, 0.0f));
            PPR_TEST_ASSERT(*scene.isAwake(original));
            PPR_TEST_ASSERT(scene.state(original)->m_velocity_x == 1.0e-30f);
            PPR_TEST_ASSERT(not scene.setAwake(original, false));
            PPR_TEST_ASSERT(not scene.setGravityEnabled(original, true));
            PPR_TEST_ASSERT(scene.isAwake(original).has_value() and *scene.isAwake(original));
            PPR_TEST_ASSERT(not scene.step());
            state = scene.state(original);
            PPR_TEST_ASSERT(state and state->m_y < 10.0f and state->m_velocity_y < 0.0f);

            PPR_TEST_ASSERT(not scene.destroyBody(original));
            PPR_TEST_ASSERT(not scene.createBodies(
                std::span{entities}.first(1u), std::span{definitions}.first(1u), std::span{handles}.first(1u)));
            PPR_TEST_ASSERT(handles[0u] != original);
            PPR_TEST_ASSERT(scene.setLinearVelocity(original, 0.0f, 0.0f) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(scene.setGravityEnabled(original, false) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(not scene.shutdown());
            PPR_TEST_ASSERT(scene.setLinearVelocity(handles[0u], 0.0f, 0.0f) == std::errc::operation_not_permitted);
        };

        PPR_UNIT_TEST (fixed_replay_produces_identical_body_states) {
            physics::Scene first;
            physics::Scene second;
            const physics::Scene::Desc desc{0.0f, -9.8f, 1.0f / 60.0f, 4u, true};
            PPR_TEST_ASSERT(not first.initialize(desc));
            PPR_TEST_ASSERT(not second.initialize(desc));

            const std::array<u64, 2> entities{1u, 2u};
            std::array<physics::BodyDefinition, 2> definitions{};
            definitions[0].m_motion = physics::EMotion::static_body;
            definitions[0].m_y = -2.0f;
            definitions[1].m_motion = physics::EMotion::dynamic;
            definitions[1].m_y = 4.0f;
            definitions[1].m_velocity_x = 0.5f;
            std::array<physics::BodyHandle, 2> a{};
            std::array<physics::BodyHandle, 2> b{};
            PPR_TEST_ASSERT(not first.createBodies(entities, definitions, a));
            PPR_TEST_ASSERT(not second.createBodies(entities, definitions, b));

            for (int i = 0; i < 120; ++i) {
                PPR_TEST_ASSERT(not first.step());
                PPR_TEST_ASSERT(not second.step());
                PPR_TEST_ASSERT(first.state(a[0]) == second.state(b[0]));
                PPR_TEST_ASSERT(first.state(a[1]) == second.state(b[1]));
            }
            PPR_TEST_ASSERT(not first.shutdown());
            PPR_TEST_ASSERT(not second.shutdown());
        };

        PPR_UNIT_TEST (quiescent_dynamic_body_sleeps_and_explicitly_wakes) {
            physics::Scene scene;
            PPR_TEST_ASSERT(not scene.initialize({0.0f, 0.0f, 1.0f / 60.0f, 4u, true}));
            const std::array<u64, 1> entities{19u};
            std::array<physics::BodyDefinition, 1> definitions{};
            definitions[0].m_motion = physics::EMotion::dynamic;
            std::array<physics::BodyHandle, 1> handles{};
            PPR_TEST_ASSERT(not scene.createBodies(entities, definitions, handles));
            for (int i = 0; i < 180; ++i) {
                PPR_TEST_ASSERT(not scene.step());
            }
            PPR_TEST_ASSERT(scene.isAwake(handles[0]).has_value());
            PPR_TEST_ASSERT(not *scene.isAwake(handles[0]));
            PPR_TEST_ASSERT(not scene.setAwake(handles[0], true));
            PPR_TEST_ASSERT(*scene.isAwake(handles[0]));
            PPR_TEST_ASSERT(not scene.enableSleep(handles[0], false));
            PPR_TEST_ASSERT(not scene.shutdown());
        };

        PPR_UNIT_TEST (destroy_and_reset_invalidate_handles_without_aliasing) {
            physics::Scene scene;
            PPR_TEST_ASSERT(not scene.initialize({}));
            const std::array<u64, 1> entities{7u};
            const std::array<physics::BodyDefinition, 1> definitions{};
            std::array<physics::BodyHandle, 1> handles{};
            PPR_TEST_ASSERT(not scene.createBodies(entities, definitions, handles));
            const physics::BodyHandle destroyed = handles[0];
            PPR_TEST_ASSERT(not scene.destroyBody(destroyed));
            PPR_TEST_ASSERT(scene.destroyBody(destroyed) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(not scene.state(destroyed).has_value());
            PPR_TEST_ASSERT(not scene.createBodies(entities, definitions, handles));
            PPR_TEST_ASSERT(handles[0] != destroyed);
            PPR_TEST_ASSERT(scene.setAwake(destroyed, true) == std::errc::invalid_argument);
            const physics::BodyHandle cleared = handles[0];
            PPR_TEST_ASSERT(not scene.clear());
            PPR_TEST_ASSERT(not scene.isAwake(cleared).has_value());
            PPR_TEST_ASSERT(not scene.createBodies(entities, definitions, handles));
            PPR_TEST_ASSERT(handles[0] != cleared);
            PPR_TEST_ASSERT(scene.attachSensor(cleared, {}) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(not scene.shutdown());
            PPR_TEST_ASSERT(scene.step() == std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(not scene.initialize({}));
            PPR_TEST_ASSERT(not scene.createBodies(entities, definitions, handles));
            PPR_TEST_ASSERT(handles[0] != cleared);
            PPR_TEST_ASSERT(not scene.shutdown());
        };

        PPR_UNIT_TEST (dig_and_build_replace_chunk_boundaries) {
            physics::Scene scene;
            PPR_TEST_ASSERT(not scene.initialize({}));
            ContourFixture<> fixture;
            auto colliders = physics::ChunkColliders::install(fixture.geometry(1.0f, 0.0f, -8.0f));
            PPR_TEST_ASSERT(colliders.has_value());
            const std::array interest{physics::ColliderChunkPos{0, 0}};
            for (i32 x = 1; x < 9; ++x) {
                fixture.solid(x, 8, true);
            }

            PPR_TEST_ASSERT(not fixture.refresh(scene, *colliders, interest));
            PPR_TEST_ASSERT(closedChain(*colliders, 0u).has_value());

            const std::array<u64, 1> entities{101u};
            std::array<physics::BodyDefinition, 1> bodies{};
            bodies[0].m_motion = physics::EMotion::dynamic;
            bodies[0].m_x = 3.5f;
            bodies[0].m_y = 3.0f;
            bodies[0].m_half_width = 0.3f;
            bodies[0].m_half_height = 0.3f;
            std::array<physics::BodyHandle, 1> handles{};
            PPR_TEST_ASSERT(not scene.createBodies(entities, bodies, handles));
            for (int i = 0; i < 120; ++i) {
                PPR_TEST_ASSERT(not scene.step());
            }
            PPR_TEST_ASSERT(scene.state(handles[0])->m_y > 1.2f);

            fixture.solid(3, 8, false);
            fixture.solid(4, 8, false);
            PPR_TEST_ASSERT(not fixture.refresh(scene, *colliders, interest));
            PPR_TEST_ASSERT(closedChain(*colliders, 1u).has_value());
            PPR_TEST_ASSERT(not scene.setAwake(handles[0], true));
            for (int i = 0; i < 120; ++i) {
                PPR_TEST_ASSERT(not scene.step());
            }
            PPR_TEST_ASSERT(scene.state(handles[0])->m_y < 0.0f);

            fixture.solid(3, 8, true);
            fixture.solid(4, 8, true);
            PPR_TEST_ASSERT(not fixture.refresh(scene, *colliders, interest));
            PPR_TEST_ASSERT(closedChain(*colliders, 0u) and not closedChain(*colliders, 1u));
            PPR_TEST_ASSERT(not scene.shutdown());
        };

        PPR_UNIT_TEST (collider_refresh_publishes_current_cells_and_keeps_unchanged_handles) {
            physics::Scene scene;
            PPR_TEST_ASSERT(not scene.initialize({}));
            ContourFixture<48> fixture;
            auto colliders = physics::ChunkColliders::install(fixture.geometry());
            PPR_TEST_ASSERT(colliders.has_value());
            constexpr physics::ColliderBlockPos left{1, 1};
            constexpr physics::ColliderBlockPos right{2, 1};
            const std::array interest{physics::ColliderChunkPos{1, 1}, physics::ColliderChunkPos{2, 1}};
            fixture.solid(22, 20, true);
            fixture.solid(38, 20, true);

            PPR_TEST_ASSERT(not fixture.refresh(scene, *colliders, interest));
            PPR_TEST_ASSERT(colliders->chainCount(left) == 1u);
            PPR_TEST_ASSERT(colliders->chainCount(right) == 1u);
            const auto original_left = colliders->blockChainHandle(left, 0u);
            const auto original_right = colliders->blockChainHandle(right, 0u);
            PPR_TEST_ASSERT(original_left and original_right);
            PPR_TEST_ASSERT(colliders->blockChain(left, 0u)->m_loop);
            PPR_TEST_ASSERT(colliders->blockChain(right, 0u)->m_loop);

            fixture.solid(22, 20, false);
            const auto dirty = fixture.update();
            const auto token = scene.beginChunkChainUpdate();
            PPR_TEST_ASSERT(token.has_value());
            PPR_TEST_ASSERT(
                colliders->refreshBlocks(scene, fixture.words, dirty, interest, decltype(fixture)::kChunkEdge) ==
                std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(scene.step() == std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(colliders->blockChainHandle(left, 0u) == original_left);
            PPR_TEST_ASSERT(colliders->blockChainHandle(right, 0u) == original_right);
            PPR_TEST_ASSERT(not scene.finishChunkChainUpdate(*token));

            PPR_TEST_ASSERT(
                not colliders->refreshBlocks(scene, fixture.words, dirty, interest, decltype(fixture)::kChunkEdge));
            PPR_TEST_ASSERT(colliders->chainCount(left) == 0u);
            PPR_TEST_ASSERT(not colliders->blockChain(left, 0u));
            PPR_TEST_ASSERT(scene.destroyChunkChain(*original_left) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(colliders->chainCount(right) == 1u);
            PPR_TEST_ASSERT(colliders->blockChainHandle(right, 0u) == original_right);
            PPR_TEST_ASSERT(not scene.step());

            fixture.solid(22, 20, true);
            physics::ChunkColliders moved{std::move(*colliders)};
            PPR_TEST_ASSERT(not fixture.refresh(scene, moved, interest));
            const auto new_left = moved.blockChainHandle(left, 0u);
            PPR_TEST_ASSERT(new_left.has_value() and new_left != original_left);
            PPR_TEST_ASSERT(moved.blockChainHandle(right, 0u) == original_right);
            PPR_TEST_ASSERT(moved.blockChain(left, 0u)->m_points.size() == 16u);
            PPR_TEST_ASSERT(not scene.step());
            PPR_TEST_ASSERT(not scene.shutdown());
        };

        PPR_UNIT_TEST (collider_interest_exit_retires_geometry_and_releases_handles) {
            physics::Scene scene;
            PPR_TEST_ASSERT(not scene.initialize({}));
            ContourFixture<> fixture;
            auto colliders = physics::ChunkColliders::install(fixture.geometry());
            PPR_TEST_ASSERT(colliders.has_value());
            for (i32 x = 18; x < 28; ++x) {
                fixture.solid(x, 20, true);
            }

            const std::array interest{physics::ColliderChunkPos{1, 1}};
            constexpr physics::ColliderBlockPos floor{1, 1};
            PPR_TEST_ASSERT(not fixture.refresh(scene, *colliders, interest));
            PPR_TEST_ASSERT(colliders->chainCount(floor) == 1u);
            const auto original = colliders->blockChainHandle(floor, 0u);
            PPR_TEST_ASSERT(original.has_value());

            PPR_TEST_ASSERT(not fixture.refresh(scene, *colliders, {}));
            PPR_TEST_ASSERT(colliders->chainCount(floor) == 0u);
            PPR_TEST_ASSERT(not colliders->blockChain(floor, 0u));
            PPR_TEST_ASSERT(scene.destroyChunkChain(*original) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(not scene.step());

            const std::array<u64, 1u> entities{101u};
            std::array<physics::BodyDefinition, 1u> bodies{};
            bodies[0].m_motion = physics::EMotion::dynamic;
            bodies[0].m_x = 22.5f;
            bodies[0].m_y = 24.0f;
            bodies[0].m_half_width = 0.3f;
            bodies[0].m_half_height = 0.3f;
            std::array<physics::BodyHandle, 1u> handles{};
            PPR_TEST_ASSERT(not scene.createBodies(entities, bodies, handles));
            for (u32 tick = 0u; tick < 120u; ++tick) {
                PPR_TEST_ASSERT(not scene.step());
            }
            PPR_TEST_ASSERT(scene.state(handles[0])->m_y < 20.0f);

            PPR_TEST_ASSERT(not fixture.refresh(scene, *colliders, interest));
            const auto reentered = colliders->blockChainHandle(floor, 0u);
            PPR_TEST_ASSERT(reentered.has_value() and reentered != original);
            PPR_TEST_ASSERT(not scene.shutdown());
        };

        PPR_UNIT_TEST (chunk_chain_update_tokens_reject_stale_completion) {
            physics::Scene scene;
            PPR_TEST_ASSERT(not scene.initialize({}));
            const auto old = scene.beginChunkChainUpdate();
            PPR_TEST_ASSERT(old.has_value());
            PPR_TEST_ASSERT(scene.finishChunkChainUpdate(*old + 1u) == std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(scene.step() == std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(not scene.shutdown());
            PPR_TEST_ASSERT(not scene.initialize({}));
            const auto current = scene.beginChunkChainUpdate();
            PPR_TEST_ASSERT(current.has_value() and *current > *old);
            PPR_TEST_ASSERT(scene.finishChunkChainUpdate(*old) == std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(scene.step() == std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(not scene.finishChunkChainUpdate(*current));
            PPR_TEST_ASSERT(not scene.step());
            PPR_TEST_ASSERT(not scene.shutdown());
        };

        PPR_UNIT_TEST (cross_block_seam_slide_uses_ghost_vertices) {
            physics::Scene scene;
            PPR_TEST_ASSERT(not scene.initialize({}));
            ContourFixture<> fixture;
            auto colliders = physics::ChunkColliders::install(fixture.geometry());
            PPR_TEST_ASSERT(colliders.has_value());
            for (i32 x = 0; x < fixture.kExtent; ++x) {
                fixture.solid(x, 0, true);
            }

            const std::array interest{physics::ColliderChunkPos{0, 0}, physics::ColliderChunkPos{1, 0}};
            PPR_TEST_ASSERT(not fixture.refresh(scene, *colliders, interest));
            PPR_TEST_ASSERT(colliders->chainCount({1, 0}) != 0u);

            const std::array<u64, 1> entities{102u};
            std::array<physics::BodyDefinition, 1> bodies{};
            bodies[0].m_motion = physics::EMotion::dynamic;
            bodies[0].m_x = 14.0f;
            bodies[0].m_y = 1.4f;
            bodies[0].m_velocity_x = 5.0f;
            bodies[0].m_half_width = 0.3f;
            bodies[0].m_half_height = 0.3f;
            std::array<physics::BodyHandle, 1> handles{};
            PPR_TEST_ASSERT(not scene.createBodies(entities, bodies, handles));
            for (int i = 0; i < 120; ++i) {
                PPR_TEST_ASSERT(not scene.step());
            }
            const auto state = scene.state(handles[0]);
            PPR_TEST_ASSERT(state.has_value() and state->m_x > 15.5f and state->m_y > 1.1f);
            PPR_TEST_ASSERT(not scene.shutdown());
        };

        PPR_UNIT_TEST (inactive_blocks_materialize_latest_cells_on_interest_entry) {
            physics::Scene scene;
            PPR_TEST_ASSERT(not scene.initialize({}));
            ContourFixture<64> fixture;
            auto colliders = physics::ChunkColliders::install(fixture.geometry());
            PPR_TEST_ASSERT(colliders.has_value());
            constexpr physics::ColliderBlockPos near_block{1, 1};
            constexpr physics::ColliderBlockPos far_block{3, 1};
            const std::array near_interest{physics::ColliderChunkPos{1, 1}};
            const std::array far_interest{physics::ColliderChunkPos{3, 1}};

            fixture.solid(22, 20, true);
            fixture.solid(54, 20, true);
            PPR_TEST_ASSERT(not fixture.refresh(scene, *colliders, {}));
            PPR_TEST_ASSERT(colliders->chainCount(near_block) == 0u);
            PPR_TEST_ASSERT(colliders->chainCount(far_block) == 0u);

            PPR_TEST_ASSERT(not fixture.refresh(scene, *colliders, near_interest));
            PPR_TEST_ASSERT(colliders->chainCount(near_block) == 1u);
            PPR_TEST_ASSERT(colliders->chainCount(far_block) == 0u);

            fixture.solid(55, 20, true);
            PPR_TEST_ASSERT(not fixture.refresh(scene, *colliders, near_interest));
            PPR_TEST_ASSERT(colliders->chainCount(far_block) == 0u);

            PPR_TEST_ASSERT(not fixture.refresh(scene, *colliders, far_interest));
            PPR_TEST_ASSERT(colliders->chainCount(near_block) == 0u);
            const auto joined = colliders->blockChain(far_block, 0u);
            PPR_TEST_ASSERT(joined and joined->m_loop and joined->m_points.size() == 18u);
            PPR_TEST_ASSERT(not scene.step());
            PPR_TEST_ASSERT(not scene.shutdown());
        };

        PPR_UNIT_TEST (ladder_door_vent_sensor_begin_end_are_published) {
            physics::Scene scene;
            physics::Coupling coupling;
            PPR_TEST_ASSERT(not scene.initialize({0.0f, 0.0f, 1.0f / 60.0f, 4u, true}));
            const std::array<u64, 4> entities{11u, 12u, 13u, 99u};
            std::array<physics::BodyDefinition, 4> definitions{};

            for (std::size_t i = 0u; i < 3u; ++i) {
                definitions[i].m_x = static_cast<float>(i) * 2.0f;
                definitions[i].m_y = 0.0f;
                definitions[i].m_half_width = 0.1f;
                definitions[i].m_half_height = 0.1f;
                definitions[i].m_mask_bits = 0u;
            }
            definitions[3].m_motion = physics::EMotion::dynamic;
            definitions[3].m_x = -2.0f;
            definitions[3].m_velocity_x = 4.0f;
            definitions[3].m_half_width = 0.2f;
            definitions[3].m_half_height = 0.2f;
            definitions[3].m_enable_sleep = false;
            std::array<physics::BodyHandle, 4> handles{};
            PPR_TEST_ASSERT(not scene.createBodies(entities, definitions, handles));

            for (u32 i = 0u; i < 3u; ++i) {
                physics::SensorDefinition sensor{};
                sensor.m_half_width = 0.4f;
                sensor.m_half_height = 0.5f;
                sensor.m_kind = i + 1u;
                PPR_TEST_ASSERT(not scene.attachSensor(handles[i], sensor));
            }
            std::array<std::array<bool, 2>, 3> observed{};

            for (u32 tick = 0u; tick < 125u; ++tick) {
                PPR_TEST_ASSERT(not scene.step());
                std::array<physics::BodyState, 4> states{};
                std::array<physics::SensorEvent, 16> sensors{};
                std::array<physics::Coupling::WakeRecord, 4> wakes{};
                std::size_t sensor_count{};
                std::size_t wake_count{};
                std::size_t contact_count{};
                PPR_TEST_ASSERT(not coupling.publishUpdates(
                    scene, handles, states, sensors, sensor_count, wakes, wake_count, {}, contact_count));
                for (std::size_t index = 0u; index < sensor_count; ++index) {
                    const physics::SensorEvent &event = sensors[index];
                    PPR_TEST_ASSERT(event.m_visitor_entity == 99u);
                    PPR_TEST_ASSERT(event.m_sensor_entity == entities[event.m_kind - 1u]);
                    observed[event.m_kind - 1u][event.m_begin ? 0u : 1u] = true;
                }
            }
            for (const auto &kind: observed) {
                PPR_TEST_ASSERT(kind[0] and kind[1]);
            }

            PPR_TEST_ASSERT(not scene.shutdown());
        };

        PPR_UNIT_TEST (v3_active_contact_continues_by_deterministic_replay) {
            sim::Registry source;
            sim::Registry restored;
            PPR_TEST_ASSERT(source.registerComponent<sim::BodyState>().has_value());
            PPR_TEST_ASSERT(restored.registerComponent<sim::BodyState>().has_value());
            PPR_TEST_ASSERT(source.registerComponent<sim::BodyDefinition>().has_value());
            PPR_TEST_ASSERT(restored.registerComponent<sim::BodyDefinition>().has_value());
            std::array<sim::Entity, 3> entities{};
            for (sim::Entity &entity: entities) {
                entity = source.create();
                source.emplace(entity, sim::BodyState{});
            }
            const sim::Entity dead_a = source.create();
            const sim::Entity dead_b = source.create();
            source.destroy(dead_a);
            source.destroy(dead_b);
            physics::Scene original;
            physics::Scene resumed;
            const physics::Scene::Desc desc{0.0f, -9.8f, 1.0f / 60.0f, 4u, true};
            PPR_TEST_ASSERT(not original.initialize(desc));
            PPR_TEST_ASSERT(not resumed.initialize(desc));
            const std::array<physics::ChainPoint, 2> floor{{{-5.0f, 0.0f}, {5.0f, 0.0f}}};
            const physics::ChainDefinition chain{floor, {-6.0f, 0.0f}, {6.0f, 0.0f}, 0u, 1u, false};
            PPR_TEST_ASSERT(original.createChunkChain(chain).has_value());
            PPR_TEST_ASSERT(resumed.createChunkChain(chain).has_value());
            const std::array<u64, 3> keys{1u, 2u, 3u};
            std::array<physics::BodyDefinition, 3> definitions{};
            for (auto &definition: definitions) {
                definition.m_motion = physics::EMotion::dynamic;
            }
            definitions[0].m_y = 2.0f;
            definitions[1].m_y = 3.1f;
            definitions[2].m_x = 20.0f;
            definitions[2].m_y = 10.0f;
            definitions[2].m_is_awake = false;
            for (std::size_t index = 0u; index < entities.size(); ++index) {
                const physics::BodyDefinition &spawn = definitions[index];
                sim::BodyDefinition footprint{};
                footprint.m_motion = static_cast<sim::EMotionKind>(spawn.m_motion);
                footprint.m_geometry = static_cast<sim::EBodyGeometry>(spawn.m_geometry);
                footprint.m_half_width = spawn.m_half_width;
                footprint.m_half_height = spawn.m_half_height;
                footprint.m_density = spawn.m_density;
                footprint.m_friction = spawn.m_friction;
                footprint.m_restitution = spawn.m_restitution;
                footprint.m_category_bits = spawn.m_category_bits;
                footprint.m_mask_bits = spawn.m_mask_bits;
                footprint.m_group_index = spawn.m_group_index;
                footprint.m_enable_sleep = spawn.m_enable_sleep;
                footprint.m_is_awake = spawn.m_is_awake;
                footprint.m_is_bullet = spawn.m_is_bullet;
                footprint.m_fixed_rotation = spawn.m_fixed_rotation;
                source.emplace(entities[index], footprint);
            }
            std::array<physics::BodyHandle, 3> old_handles{};
            std::array<physics::BodyHandle, 3> new_handles{};
            PPR_TEST_ASSERT(not original.createBodies(keys, definitions, old_handles));
            for (u32 tick = 0u; tick < 180u; ++tick) {
                PPR_TEST_ASSERT(not original.step());
            }
            for (std::size_t index = 0u; index < entities.size(); ++index) {
                const auto state = original.state(old_handles[index]);
                PPR_TEST_ASSERT(state.has_value());
                *source.get<sim::BodyState>(entities[index]) = {
                    state->m_x, state->m_y, state->m_angle, state->m_velocity_x, state->m_velocity_y,
                    state->m_angular_velocity};
            }
            PPR_TEST_ASSERT(not *original.isAwake(old_handles[2]));
            sim::ChunkGrid grid;
            sim::Snapshot checkpoint = sim::capture(grid, source, 77u);
            checkpoint.m_bodies.m_replay_ticks = 180u;
            for (std::size_t index = 0u; index < entities.size(); ++index) {
                checkpoint.m_bodies.m_records[index].m_awake = *original.isAwake(old_handles[index]);
            }
            const auto saved = sim::save(checkpoint);
            PPR_TEST_ASSERT(saved.has_value());
            const auto loaded = sim::load(std::span<const u8>{*saved});
            PPR_TEST_ASSERT(loaded.has_value());
            PPR_TEST_ASSERT(*loaded == checkpoint);
            PPR_TEST_ASSERT(not sim::restore(restored, *loaded));
            const auto footprints_match = [](const sim::BodyDefinition &left,
                                              const sim::BodyDefinition &right) noexcept -> bool {
                return left.m_motion == right.m_motion and
                       left.m_geometry == right.m_geometry and
                       left.m_half_width == right.m_half_width and
                       left.m_half_height == right.m_half_height and
                       left.m_density == right.m_density and
                       left.m_friction == right.m_friction and
                       left.m_restitution == right.m_restitution and
                       left.m_category_bits == right.m_category_bits and
                       left.m_mask_bits == right.m_mask_bits and
                       left.m_group_index == right.m_group_index and
                       left.m_enable_sleep == right.m_enable_sleep and
                       left.m_is_awake == right.m_is_awake and
                       left.m_is_bullet == right.m_is_bullet and
                       left.m_fixed_rotation == right.m_fixed_rotation;
            };
            for (std::size_t index = 0u; index < entities.size(); ++index) {
                const sim::BodyDefinition *expected = source.get<sim::BodyDefinition>(entities[index]);
                const sim::BodyDefinition *actual = restored.get<sim::BodyDefinition>(entities[index]);
                PPR_TEST_ASSERT(expected and actual and footprints_match(*expected, *actual));
            }

            // Replay reconstructs the original insertion order and Box2D's
            // contact/sleep solver caches; body values alone cannot restore them.
            // Placement-agnostic spawn params are reconstructed from the
            // snapshot-restored footprints and checked against the hand-written
            // oracle before creating bodies. Spawn placement itself is not
            // retained by the snapshot — the restored BodyState holds post-sim
            // poses (asserted against post-replay state below) — so placement
            // stays oracle-sourced by construction.
            std::array<physics::BodyDefinition, 3> replay_definitions{};
            for (std::size_t index = 0u; index < entities.size(); ++index) {
                const sim::BodyDefinition *footprint = restored.get<sim::BodyDefinition>(entities[index]);
                PPR_TEST_ASSERT(footprint);
                const physics::BodyDefinition &spawn = definitions[index];
                physics::BodyDefinition &replay = replay_definitions[index];
                replay.m_motion = static_cast<physics::EMotion>(footprint->m_motion);
                replay.m_geometry = static_cast<physics::EGeometry>(footprint->m_geometry);
                replay.m_half_width = footprint->m_half_width;
                replay.m_half_height = footprint->m_half_height;
                replay.m_density = footprint->m_density;
                replay.m_friction = footprint->m_friction;
                replay.m_restitution = footprint->m_restitution;
                replay.m_category_bits = footprint->m_category_bits;
                replay.m_mask_bits = footprint->m_mask_bits;
                replay.m_group_index = footprint->m_group_index;
                replay.m_enable_sleep = footprint->m_enable_sleep;
                replay.m_is_awake = footprint->m_is_awake;
                replay.m_is_bullet = footprint->m_is_bullet;
                replay.m_fixed_rotation = footprint->m_fixed_rotation;
                replay.m_x = spawn.m_x;
                replay.m_y = spawn.m_y;
                replay.m_angle = spawn.m_angle;
                replay.m_velocity_x = spawn.m_velocity_x;
                replay.m_velocity_y = spawn.m_velocity_y;
                replay.m_angular_velocity = spawn.m_angular_velocity;
                PPR_TEST_ASSERT(
                    replay.m_motion == spawn.m_motion and
                    replay.m_geometry == spawn.m_geometry and
                    replay.m_half_width == spawn.m_half_width and
                    replay.m_half_height == spawn.m_half_height and
                    replay.m_density == spawn.m_density and
                    replay.m_friction == spawn.m_friction and
                    replay.m_restitution == spawn.m_restitution and
                    replay.m_category_bits == spawn.m_category_bits and
                    replay.m_mask_bits == spawn.m_mask_bits and
                    replay.m_group_index == spawn.m_group_index and
                    replay.m_enable_sleep == spawn.m_enable_sleep and
                    replay.m_is_awake == spawn.m_is_awake and
                    replay.m_is_bullet == spawn.m_is_bullet and
                    replay.m_fixed_rotation == spawn.m_fixed_rotation);
            }
            PPR_TEST_ASSERT(not resumed.createBodies(keys, replay_definitions, new_handles));
            for (u64 tick = 0u; tick < loaded->m_bodies.m_replay_ticks; ++tick) {
                PPR_TEST_ASSERT(not resumed.step());
            }
            for (std::size_t index = 0u; index < entities.size(); ++index) {
                const auto old_state = original.state(old_handles[index]);
                const auto new_state = resumed.state(new_handles[index]);
                PPR_TEST_ASSERT(old_state == new_state);
                PPR_TEST_ASSERT(*original.isAwake(old_handles[index]) == *resumed.isAwake(new_handles[index]));
                const sim::BodyState *value = restored.get<sim::BodyState>(entities[index]);
                PPR_TEST_ASSERT(value and value->m_x == new_state->m_x and value->m_y == new_state->m_y);
            }
            for (u32 tick = 0u; tick < 60u; ++tick) {
                PPR_TEST_ASSERT(not original.step());
                PPR_TEST_ASSERT(not resumed.step());
                for (std::size_t index = 0u; index < entities.size(); ++index) {
                    PPR_TEST_ASSERT(original.state(old_handles[index]) == resumed.state(new_handles[index]));
                    PPR_TEST_ASSERT(original.isAwake(old_handles[index]) == resumed.isAwake(new_handles[index]));
                }
            }
            for (u32 allocation = 0u; allocation < 3u; ++allocation) {
                PPR_TEST_ASSERT(source.create() == restored.create());
            }
            PPR_TEST_ASSERT(not original.shutdown());
            PPR_TEST_ASSERT(not resumed.shutdown());
        };

        PPR_UNIT_TEST (kept_chains_match_fresh_rebuild) {
            constexpr physics::ColliderBlockPos left{0, 0};
            constexpr physics::ColliderBlockPos right{1, 0};
            constexpr u64 rider{201u};

            ContourFixture<> fixture;
            for (i32 x = 0; x < fixture.kExtent; ++x) {
                fixture.solid(x, 0, true);
            }
            const std::array both{physics::ColliderChunkPos{0, 0}, physics::ColliderChunkPos{1, 0}};

            const auto noteContacts = [&](physics::Scene &target, bool &began, bool &ended) {
                std::array<physics::ContactEvent, 64> events{};
                std::size_t written{};
                PPR_TEST_ASSERT(not target.drainContactEvents(events, written));
                for (std::size_t i = 0u; i < written; ++i) {
                    const bool involves = events[i].m_entity_a == rider or events[i].m_entity_b == rider;
                    began = began or (involves and events[i].m_begin);
                    ended = ended or (involves and not events[i].m_begin and not events[i].m_hit);
                }
            };

            physics::Scene kept;
            PPR_TEST_ASSERT(not kept.initialize({}));
            auto kept_colliders = physics::ChunkColliders::install(fixture.geometry());
            PPR_TEST_ASSERT(kept_colliders.has_value());
            PPR_TEST_ASSERT(not fixture.refresh(kept, *kept_colliders, both));
            const std::size_t left_chains = kept_colliders->chainCount(left);
            const std::size_t right_chains = kept_colliders->chainCount(right);
            PPR_TEST_ASSERT(left_chains != 0u and right_chains != 0u);
            const auto left_handle = kept_colliders->blockChainHandle(left, 0u);
            const auto right_handle = kept_colliders->blockChainHandle(right, 0u);
            PPR_TEST_ASSERT(left_handle and right_handle);

            const std::array<u64, 1> entities{rider};
            std::array<physics::BodyDefinition, 1> definitions{};
            definitions[0].m_motion = physics::EMotion::dynamic;
            definitions[0].m_x = 3.5f;
            definitions[0].m_y = 3.0f;
            definitions[0].m_half_width = 0.3f;
            definitions[0].m_half_height = 0.3f;
            definitions[0].m_enable_sleep = false;
            std::array<physics::BodyHandle, 1> kept_handle{};
            PPR_TEST_ASSERT(not kept.createBodies(entities, definitions, kept_handle));
            bool kept_began{false};
            bool kept_ended{false};
            for (int i = 0; i < 120; ++i) {
                PPR_TEST_ASSERT(not kept.step());
                noteContacts(kept, kept_began, kept_ended);
            }
            const auto kept_pose = kept.state(kept_handle[0]);
            PPR_TEST_ASSERT(kept_pose.has_value() and kept_pose->m_y > 1.2f);
            PPR_TEST_ASSERT(kept_began and not kept_ended);

            // Conservatively request both owners again, but supply identical geometry.
            const std::array unchanged{physics::ColliderDualChange{3, 0}, physics::ColliderDualChange{19, 0}};
            PPR_TEST_ASSERT(
                not kept_colliders->refreshBlocks(kept, fixture.words, unchanged, both, decltype(fixture)::kChunkEdge));
            PPR_TEST_ASSERT(kept_colliders->blockChainHandle(left, 0u) == left_handle);
            PPR_TEST_ASSERT(
                not kept_colliders->refreshBlocks(kept, fixture.words, unchanged, both, decltype(fixture)::kChunkEdge));
            PPR_TEST_ASSERT(kept_colliders->blockChainHandle(right, 0u) == right_handle);
            PPR_TEST_ASSERT(kept_colliders->chainCount(left) == left_chains);
            PPR_TEST_ASSERT(kept_colliders->chainCount(right) == right_chains);

            bool kept_after_began{false};
            bool kept_after_ended{false};
            for (int i = 0; i < 30; ++i) {
                PPR_TEST_ASSERT(not kept.step());
                noteContacts(kept, kept_after_began, kept_after_ended);
            }
            PPR_TEST_ASSERT(not kept_after_began and not kept_after_ended);
            const auto kept_resting = kept.state(kept_handle[0]);
            PPR_TEST_ASSERT(kept_resting.has_value() and kept_resting->m_y > 1.2f);

            physics::Scene fresh;
            PPR_TEST_ASSERT(not fresh.initialize({}));
            auto fresh_colliders = physics::ChunkColliders::install(fixture.geometry());
            PPR_TEST_ASSERT(fresh_colliders.has_value());
            PPR_TEST_ASSERT(not fixture.refresh(fresh, *fresh_colliders, both));
            PPR_TEST_ASSERT(fresh_colliders->chainCount(left) == left_chains);
            PPR_TEST_ASSERT(fresh_colliders->chainCount(right) == right_chains);
            std::array<physics::BodyHandle, 1> fresh_handle{};
            PPR_TEST_ASSERT(not fresh.createBodies(entities, definitions, fresh_handle));
            bool fresh_began{false};
            bool fresh_ended{false};
            for (int i = 0; i < 120; ++i) {
                PPR_TEST_ASSERT(not fresh.step());
                noteContacts(fresh, fresh_began, fresh_ended);
            }
            PPR_TEST_ASSERT(kept_pose == fresh.state(fresh_handle[0]));
            PPR_TEST_ASSERT(kept.isAwake(kept_handle[0]) == fresh.isAwake(fresh_handle[0]));
            PPR_TEST_ASSERT(fresh_began and not fresh_ended);
            PPR_TEST_ASSERT(kept_began == fresh_began and kept_ended == fresh_ended);

            fixture.solid(19, 0, false);
            fixture.solid(20, 0, false);
            PPR_TEST_ASSERT(not fixture.refresh(kept, *kept_colliders, both));
            PPR_TEST_ASSERT(kept_colliders->chainCount(left) == left_chains);
            PPR_TEST_ASSERT(kept_colliders->blockChainHandle(left, 0u) == left_handle);
            PPR_TEST_ASSERT(kept_colliders->blockChainHandle(right, 0u) != right_handle);
            bool edit_began{false};
            bool edit_ended{false};
            for (int i = 0; i < 60; ++i) {
                PPR_TEST_ASSERT(not kept.step());
                noteContacts(kept, edit_began, edit_ended);
            }
            PPR_TEST_ASSERT(not edit_began and not edit_ended);
            const auto kept_edited = kept.state(kept_handle[0]);
            PPR_TEST_ASSERT(kept_edited.has_value() and kept_edited->m_y > 1.2f);
            PPR_TEST_ASSERT(not kept.shutdown());
            PPR_TEST_ASSERT(not fresh.shutdown());
        };
    }
}

namespace pP::tests {
    const UnitTest physics = UnitTest::Named("physics") / [](UnitTest::IRun &_) -> void {
        _.recurse(
            {detail::PhysicsSuite::particle_impulse_batch_rejects_atomically_and_retries_once,
                detail::PhysicsSuite::block_chains_preserve_directed_facets_and_disjoint_saddles,
                detail::PhysicsSuite::block_ghosts_follow_incident_chords_across_interest_and_edits,
                detail::PhysicsSuite::swept_interest_materializes_a_distant_wall_before_the_step,
                detail::PhysicsSuite::swept_interest_covers_rotation_and_exact_native_seam_contact,
                detail::PhysicsSuite::collider_interest_enumerates_inclusive_blocks_once_at_1024_edge,
                detail::PhysicsSuite::collider_install_rejects_cells_shorter_than_the_minimum_chord,
                detail::PhysicsSuite::shared_contours_preserve_all_binary_topologies,
                detail::PhysicsSuite::four_block_corner_edits_refresh_every_contour_owner,
                detail::PhysicsSuite::contour_metric_transform_and_protected_exterior_match_physics,
                detail::PhysicsSuite::fixed_replay_produces_identical_body_states,
                detail::PhysicsSuite::checked_locomotion_preserves_body_identity_and_controls_gravity,
                detail::PhysicsSuite::quiescent_dynamic_body_sleeps_and_explicitly_wakes,
                detail::PhysicsSuite::destroy_and_reset_invalidate_handles_without_aliasing,
                detail::PhysicsSuite::dig_and_build_replace_chunk_boundaries,
                detail::PhysicsSuite::collider_refresh_publishes_current_cells_and_keeps_unchanged_handles,
                detail::PhysicsSuite::collider_interest_exit_retires_geometry_and_releases_handles,
                detail::PhysicsSuite::chunk_chain_update_tokens_reject_stale_completion,
                detail::PhysicsSuite::cross_block_seam_slide_uses_ghost_vertices,
                detail::PhysicsSuite::inactive_blocks_materialize_latest_cells_on_interest_entry,
                detail::PhysicsSuite::ladder_door_vent_sensor_begin_end_are_published,
                detail::PhysicsSuite::v3_active_contact_continues_by_deterministic_replay,
                detail::PhysicsSuite::kept_chains_match_fresh_rebuild});
    };

    const UnitTest &physicsTests() noexcept {
        return physics;
    }
}
