module;
#include "pP/Macros.h"

module game.application;
import :presentation;
import engine.mesh;
import game.colony.pathfinding;
import game.colony.tools;
import std;

namespace pP::game {
    // ------------------------------------------------------------------
    // Bounded live capture and repeat presentation
    // ------------------------------------------------------------------

    void GamePresentation::reserve(const WorldBoundary boundary, const TimePoint now, const TimeSpan target) noexcept {
        if (m_scope != boundary.scope()) {
            m_scope = boundary.scope();
            m_next_capture = now;
            m_target_hz = 0u;
        }

        constexpr auto slice = TimeSpan{std::chrono::seconds{1}} / 60;
        if (m_capture or now < m_next_capture or m_last_frame.value_or(now) + target > now + slice) {
            return;
        }

        // Keep phase across late releases without replaying missed frames.
        const auto cadence = std::max(TimeSpan{std::chrono::milliseconds{30}}, target);
        m_capture = Capture{boundary, now + 2 * slice};
        m_next_capture = now + cadence - (now - m_next_capture) % cadence;
    }

    void GamePresentation::submitted(const WorldBoundary boundary, const u64 frame) noexcept {
        if (m_capture and m_capture->m_boundary == boundary and not submitted()) {
            m_capture->m_frame = frame;
        }
    }

    void GamePresentation::settle(const RenderFrameResult &result, const u64 epoch) noexcept {
        if (result.m_reservation_epoch == epoch and
            result.m_presented and
            not result.m_error and
            not result.m_dropped and
            result.m_scene_source == EFrameSceneSource::released_ab and
            result.m_world_boundary == m_current.m_boundary) {
            m_alpha = 1.0f;
        }

        if (not submitted() or m_capture->m_frame != result.m_frame_id or result.m_reservation_epoch != epoch) {
            return;
        }

        if (result.m_presented and
            not result.m_error and
            not result.m_dropped and
            result.m_scene_source == EFrameSceneSource::live_ab and
            result.m_world_boundary == m_capture->m_boundary) {
            m_capture.reset();
        } else {
            m_capture->m_frame.reset();
        }
    }

    bool GamePresentation::allowRedraw(const TimePoint now, const u32 target_hz, const double achieved_hz) noexcept {
        // Probe spare capacity gradually. A missed simulation budget withdraws
        // optional redraws immediately; camera changes still redraw normally.
        if (target_hz != m_target_hz or achieved_hz + 1.0 < target_hz) {
            m_target_hz = target_hz;
            m_redraw_hz = 0u;
            m_budget_review = now;
            m_next_redraw = now;
        }

        if (target_hz == 0u or achieved_hz + 1.0 < target_hz or now < m_next_redraw or m_alpha >= 1.0f) {
            return false;
        }

        if (now >= m_budget_review) {
            m_redraw_hz = std::min(60u, m_redraw_hz + 5u);
            m_budget_review = now + std::chrono::seconds{1};
        }

        m_next_redraw = now + TimeSpan{std::chrono::seconds{1}} / m_redraw_hz;
        return true;
    }

    bool GamePresentation::holding(const std::optional<WorldBoundary> boundary, const TimePoint now) noexcept {
        if (m_capture and (boundary != m_capture->m_boundary or (not submitted() and now >= m_capture->m_deadline))) {
            m_capture.reset();
        }

        return reserved();
    }

    std::optional<TimePoint> GamePresentation::deadline() const noexcept {
        return m_capture and not submitted() ? std::optional{m_capture->m_deadline} : std::nullopt;
    }

    // ------------------------------------------------------------------
    // World-space history, independent of solver and temporal AA storage
    // ------------------------------------------------------------------

    void GamePresentation::sample(
        const WorldBoundary boundary, const u64 tick, const u64 terrain, const TimePoint now, const TimeSpan delay,
        const std::span<const colony::AgentSummary> agents) {
        if (m_current.m_boundary != boundary or m_current.m_tick != tick or m_current.m_terrain != terrain) {
            std::swap(m_previous, m_current);
            m_current.m_boundary = boundary;
            m_current.m_tick = tick;
            m_current.m_terrain = terrain;
            m_current.m_time = now;

            auto &rows = m_current.m_agents;
            rows.clear();
            rows.reserve(agents.size());
            for (const auto &agent: agents) {
                rows.push_back({agent.m_key, agent.m_x, agent.m_y});
            }

            std::ranges::sort(rows, {}, &PresentedPose::m_key);
        }

        const auto interval = m_current.m_time - m_previous.m_time;
        m_alpha = 1.0f;
        if (delay > TimeSpan{} and
            interval > TimeSpan{} and
            interval <= std::chrono::milliseconds{100} and
            m_previous.m_boundary.scope() == boundary.scope() and
            m_previous.m_terrain == terrain and
            m_previous.m_tick < tick and
            tick - m_previous.m_tick <= 4u) {
            const auto offset = now - m_previous.m_time - std::min(delay, interval / 2);
            m_alpha = static_cast<float>(std::clamp(time::seconds(offset) / time::seconds(interval), 0.0, 1.0));
        }
    }

    void GamePresentation::apply(GridParticleGpuView &particles) const noexcept {
        particles.m_previous_tick = m_previous.m_tick;
        particles.m_interpolation = particles.m_joint_tick == m_current.m_tick ? m_alpha : 1.0f;
    }

    PresentedPose GamePresentation::pose(const u64 key, const float x, const float y) const noexcept {
        if (m_alpha < 1.0f) {
            const auto &rows = m_previous.m_agents;
            const auto it = std::ranges::lower_bound(rows, key, {}, &PresentedPose::m_key);
            if (it != rows.end() and it->m_key == key) {
                return {key, std::lerp(it->m_x, x, m_alpha), std::lerp(it->m_y, y, m_alpha)};
            }
        }

        return {key, x, y};
    }

    // ------------------------------------------------------------------
    // World-space actor and overlay staging
    // ------------------------------------------------------------------

    std::error_code GameActors::upload(TrianglePass &pass) {
        // Explicit affinity-and-quiescence contract: this direct
        // upload (and the Editor's direct scene release) is legal
        // ONLY at startup before the lane owns the pass, or after
        // lane quiescence during shutdown. Mid-run it must go
        // through the staged payload transported to the owner lane.
        // Clockwise unit quad in XY facing +Z (this pipeline culls the
        // other winding); shared by capsules and path polylines.
        const mesh::StaticMeshVertex quad[4] = {
            {{-0.5f, -0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f},
                {1.0f, 1.0f, 1.0f, 1.0f}},
            {{0.5f, -0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, {1.0f, 1.0f, 1.0f, 1.0f}},
            {{0.5f, 0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {1.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, {1.0f, 1.0f, 1.0f, 1.0f}},
            {{-0.5f, 0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, {1.0f, 1.0f, 1.0f, 1.0f}},
        };
        const u32 quad_indices[6] = {0u, 3u, 2u, 0u, 2u, 1u};


        const auto bag = pass.uploadMesh(
            std::span<const mesh::StaticMeshVertex>{quad, 4u}, std::span<const u32>{quad_indices, 6u});
        if (not bag) {
            return bag.error();
        }

        const TextureHandle no_textures[4] = {{}, {}, {}, {}};
        mesh::MaterialAsset agent_asset{};
        agent_asset.m_base_color = float4{1.0f, 0.55f, 0.15f, 1.0f};
        agent_asset.m_metallic = 0.0f;
        agent_asset.m_roughness = 1.0f;
        const auto agent_material = pass.packMaterial(agent_asset, std::span<const TextureHandle>{no_textures, 4u});
        if (not agent_material) {
            return agent_material.error();
        }

        mesh::MaterialAsset path_asset{};
        path_asset.m_base_color = float4{0.2f, 0.9f, 0.9f, 1.0f};
        path_asset.m_metallic = 0.0f;
        path_asset.m_roughness = 1.0f;
        const auto path_material = pass.packMaterial(path_asset, std::span<const TextureHandle>{no_textures, 4u});
        if (not path_material) {
            return path_material.error();
        }

        m_quad_bag = *bag;
        m_agent_material = *agent_material;
        m_path_material = *path_material;
        m_debug_draw_ready = true;
        return {};
    }

    float4x4 GameActors::debugModel_(
        const float x, const float y, const float angle, const float sx, const float sy) noexcept {
        const float c = std::cos(angle);
        const float s = std::sin(angle);
        return float4x4{
            float4{sx * c, sx * s, 0.0f, 0.0f},
            float4{-sy * s, sy * c, 0.0f, 0.0f},
            float4{0.0f, 0.0f, 1.0f, 0.0f},
            float4{x, y, -0.25f, 1.0f},
        };
    }

    std::error_code GameActors::submitChunkBorder_(
        TrianglePass::TriangleStagedFrame &stage, const sim::ChunkPos chunk, const float cell_metres, const u32 expand,
        const MaterialHandle material) {

        const float origin_x = static_cast<float>(chunk.m_x * sim::kChunkEdge) * cell_metres;
        const float origin_y = static_cast<float>(chunk.m_y * sim::kChunkEdge) * cell_metres;
        const float expand_f = static_cast<float>(expand) * cell_metres;
        const float min_x = origin_x - expand_f;
        const float min_y = origin_y - expand_f;
        const float edge = static_cast<float>(sim::kChunkEdge) * cell_metres + expand_f * 2.0f;

        // Four one-cell borders; staged snapshots are replayed by the
        // lane onto the pass (m_instances replaces any editor
        // scene-staged entries, like the old pass.clearInstances).
        const float4x4 edges[4] = {
            debugModel_(min_x + edge * 0.5f, min_y + cell_metres * 0.5f, 0.0f, edge, cell_metres),
            debugModel_(min_x + edge * 0.5f, min_y + edge - cell_metres * 0.5f, 0.0f, edge, cell_metres),
            debugModel_(min_x + cell_metres * 0.5f, min_y + edge * 0.5f, 0.0f, cell_metres, edge),
            debugModel_(min_x + edge - cell_metres * 0.5f, min_y + edge * 0.5f, 0.0f, cell_metres, edge),
        };

        if (stage.m_instances.capacity() - stage.m_instances.size() < std::size(edges)) {
            return std::make_error_code(std::errc::no_buffer_space);
        }

        for (const float4x4 &model: edges) {
            stage.m_instances.push_back(
                TrianglePass::SubmittedInstance{.m_bag = m_quad_bag, .m_material = material, .m_model = model});
        }
        return {};
    }

    /// One band (a single quad) through the shared bag and an existing
    /// material. Serves the grid overlay and the edit/wake chunk
    /// outlines that remain in the pass (no new GPU handles).
    std::error_code GameActors::submitBand_(
        TrianglePass::TriangleStagedFrame &stage, const float cx, const float cy, const float sx, const float sy,
        const MaterialHandle material) {
        if (stage.m_instances.size() == stage.m_instances.capacity()) {
            return std::make_error_code(std::errc::no_buffer_space);
        }

        stage.m_instances.push_back(
            TrianglePass::SubmittedInstance{
                .m_bag = m_quad_bag, .m_material = material, .m_model = debugModel_(cx, cy, 0.0f, sx, sy)});
        return {};
    }

    std::error_code GameActors::stageActors(
        TrianglePass::TriangleStagedFrame &stage, colony::ColonyDriver &driver, const GamePresentation &presentation,
        const std::span<const sim::ChunkPos> present_chunks, const float grid_scale, const bool show_grid,
        const bool show_highlight) {
        // P2 pass-affinity: build the staged payload (owned snapshot of
        // {bag, material, model}); the lane's triangle-pass replay
        // CLEARS and re-submits all instances from it. This replaces the
        // old pass.clearInstances()/submitInstance() loop that ran on
        // main and raced the render lane's reads of the same pass state.

        const float cell_metres = 1.0f / static_cast<float>(driver.cellsPerMetre());
        if (not m_debug_draw_ready) {
            return {};
        }

        // Slice 6 chunk grid overlay (V, off by default): one band
        // straddling every chunk boundary across the live world, and it
        // is submitted first so every body, path, and edit outline below
        // draws on top of it. The weight is half the old marker band's
        // while still coming from the same pixel-derived clamp, so the
        // grid stays a quiet reference at
        // every zoom (it never bloats close-in, never vanishes
        // zoomed-out, and never outshines a marker), and
        // cyan keeps it in the structural language shared by paths and
        // markers. Where it meets an edited
        // chunk's own outline (H) the two are the same line: that
        // outline is the fixed 0.5-cell stroke, always the heavier of
        // the pair, so the edit still reads as the marked one. The
        // band helper and the shared quad bag/materials are reused -
        // no new GPU handles.
        if (show_grid) {

            const float grid_band = std::max(std::clamp(grid_scale * 1.5f, 0.25f, 0.75f) * 0.5f, 0.10f);
            const float world_half = static_cast<float>(driver.grid().edge()) * cell_metres * 0.5f;
            const float stroke = grid_band * 0.5f;
            for (u32 line = 0u; line <= driver.grid().chunksPerEdge(); ++line) {
                const float at = static_cast<float>(line * sim::kChunkEdge) * cell_metres;

                // Horizontal (y = at) and vertical (x = at) lines, each
                // centred on the boundary and spanning the whole world.
                if (const std::error_code error = submitBand_(
                        stage, world_half, at, world_half, stroke, m_path_material)) {
                    return error;
                }
                if (const std::error_code error = submitBand_(
                        stage, at, world_half, stroke, world_half, m_path_material)) {
                    return error;
                }
            }
        }

        for (const colony::AgentSummary &agent: driver.agentSummaries()) {
            if (stage.m_instances.size() == stage.m_instances.capacity()) {
                return std::make_error_code(std::errc::no_buffer_space);
            }

            const auto body = presentation.pose(agent.m_key, agent.m_x, agent.m_y);
            stage.m_instances.push_back(
                TrianglePass::SubmittedInstance{
                    .m_bag = m_quad_bag,
                    .m_material = m_agent_material,
                    .m_model = debugModel_(body.m_x, body.m_y, 0.0f, 0.8f, 1.8f),
                    .m_finish_x = agent.m_x - body.m_x,
                    .m_finish_y = agent.m_y - body.m_y});
        }

        // Agent rings, hover/selection outlines, and the pointer
        // preview now draw in the screen-space feedback overlay
        // (drawFeedbackOverlay_); the pass keeps bodies, paths, the grid
        // overlay, and the edit/wake outlines below.
        sim::Registry &registry = driver.registry();
        for (const auto &[entity, agent]: registry.view<colony::Agent>()) {
            const colony::PathComp *path = registry.get<colony::PathComp>(entity);
            if (path == nullptr or path->m_partial or path->m_count == 0u) {
                continue;
            }
            float px = 0.0f;
            float py = 0.0f;
            const sim::BodyState *pose = registry.get<sim::BodyState>(entity);
            if (pose != nullptr) {
                const auto body = presentation.pose(agent.m_key, pose->m_x, pose->m_y);
                px = body.m_x;
                py = body.m_y;
            }

            for (u32 point = 0u; point < path->m_count; ++point) {
                const float qx = (static_cast<float>(path->m_pts[point].m_x) + 0.5f) * cell_metres;
                const float qy = (static_cast<float>(path->m_pts[point].m_y) + 0.5f) * cell_metres;
                const float dx = qx - px;
                const float dy = qy - py;
                const float length = std::sqrt(dx * dx + dy * dy);
                if (length > 0.01f) {
                    if (stage.m_instances.size() == stage.m_instances.capacity()) {
                        return std::make_error_code(std::errc::no_buffer_space);
                    }

                    stage.m_instances.push_back(
                        TrianglePass::SubmittedInstance{
                            .m_bag = m_quad_bag,
                            .m_material = m_path_material,
                            .m_model = debugModel_(
                                (px + qx) * 0.5f, (py + qy) * 0.5f, std::atan2(dy, dx), length, 0.3f),
                            .m_finish_x = point == 0u and pose ? pose->m_x - px : 0.0f,
                            .m_finish_y = point == 0u and pose ? pose->m_y - py : 0.0f,
                            .m_anchor_end = point == 0u});
                }
                px = qx;
                py = qy;
            }
        }

        // Overlay phase: last-edit chunk outlines plus the wake extent. The
        // quad bag and both materials are reused (no new GPU handles); the
        // world-space instances encode with the same camera snapshot as the
        // agent/path instances above in render(). Chunks come from the
        // same capture as the terrain upload and edit receipt.
        if (show_highlight) {
            for (const sim::ChunkPos chunk: present_chunks) {
                if (const std::error_code error = submitChunkBorder_(stage, chunk, cell_metres, 0u, m_path_material)) {
                    return error;
                }
                if (const std::error_code error = submitChunkBorder_(
                        stage, chunk, cell_metres, colony::kDigWakeCells, m_agent_material)) {
                    return error;
                }
            }
        }

        // Pointer preview (dig/pinned outlines, footprint preview) now
        // draws in the screen-space feedback overlay; the pass keeps the
        // edit/wake outlines above.
        return {};
    }


}
