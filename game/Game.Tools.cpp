module;

module game.application;
import :tools;
import std;

namespace pP::game {
    // ------------------------------------------------------------------
    // World and client coordinates
    // ------------------------------------------------------------------

    std::optional<colony::TerrainBrushPoint> ScreenMap::pickTerrain(
        const float2 cursor, const ui::ChromeBounds &chrome_bounds,
        const std::span<const colony::ColonyToolChrome> terrain_chrome) const noexcept {
        if (not m_valid or not game::ui::isWorldPoint(cursor, m_viewport.m_client_size, chrome_bounds)) {
            return std::nullopt;
        }

        if (std::ranges::any_of(terrain_chrome, [cursor](const auto &chrome) { return chrome.contains(cursor); })) {
            return std::nullopt;
        }

        const auto world = pickCameraPlane(m_snapshot, m_viewport, cursor);
        if (not world) {
            return std::nullopt;
        }

        const colony::TerrainBrushPoint cell{
            static_cast<double>(world->x) * m_cells_per_metre, static_cast<double>(world->y) * m_cells_per_metre};
        if (cell.m_x < 0.0 or cell.m_y < 0.0 or cell.m_x >= m_world_edge or cell.m_y >= m_world_edge) {
            return std::nullopt;
        }

        return cell;
    }

    std::optional<sim::GlobalCellPos> ScreenMap::pickCell(const float2 cursor_client) const noexcept {
        if (not m_valid) {
            return std::nullopt;
        }

        const auto world = pickCameraPlane(m_snapshot, m_viewport, cursor_client);
        if (not world) {
            return std::nullopt;
        }

        const colony::MetrePoint point{static_cast<double>(world->x), static_cast<double>(world->y)};
        const double edge_metres = static_cast<double>(m_world_edge) / m_cells_per_metre;
        if (point.m_x < 0.0 or point.m_y < 0.0 or point.m_x >= edge_metres or point.m_y >= edge_metres) {
            return std::nullopt;
        }

        const auto cell = colony::metreToFineCell(point, m_cells_per_metre, m_world_edge);
        return cell ? std::optional{*cell} : std::nullopt;
    }

    std::optional<float2> ScreenMap::worldToClient(const float2 world) const noexcept {
        if (not m_valid) {
            return std::nullopt;
        }

        const float4 clip = float4{world.x, world.y, 0.0f, 1.0f} * m_snapshot.m_view_projection;
        if (not std::isfinite(clip.w) or clip.w <= 0.0f) {
            return std::nullopt;
        }

        const float rcp_w = 1.0f / clip.w;
        const float ndc_x = clip.x * rcp_w;
        const float ndc_y = clip.y * rcp_w;
        const float ndc_z = clip.z * rcp_w;
        if (not std::isfinite(ndc_x) or not std::isfinite(ndc_y) or not (ndc_z >= 0.0f and ndc_z <= 1.0f)) {
            return std::nullopt;
        }

        return m_viewport.clientAt(float2{ndc_x, ndc_y});
    }

    std::optional<float> ToolOverlay::pixelsPerWorld(const ScreenMap &map, const float2 at) noexcept {
        const std::optional<float2> origin = map.worldToClient(at);
        const std::optional<float2> unit_x = map.worldToClient(float2{at.x + 1.0f, at.y});
        if (not origin.has_value() or not unit_x.has_value()) {
            return std::nullopt;
        }

        const float ppw = std::abs(unit_x->x - origin->x);
        if (not (ppw > 0.0f) or not std::isfinite(ppw)) {
            return std::nullopt;
        }
        return ppw;
    }

    bool ToolOverlay::projectRect(
        const ScreenMap &map, const float x0, const float y0, const float x1, const float y1, float2 &min_out,
        float2 &max_out) noexcept {
        const std::optional<float2> a = map.worldToClient(float2{x0, y0});
        const std::optional<float2> b = map.worldToClient(float2{x1, y1});
        if (not a.has_value() or not b.has_value()) {
            return false;
        }
        min_out = float2{std::min(a->x, b->x), std::min(a->y, b->y)};
        max_out = float2{std::max(a->x, b->x), std::max(a->y, b->y)};
        return true;
    }

    void ToolOverlay::rectBorder(
        Array<game::ui::FeedbackRect> &marks, const ScreenMap &map, const float cx, const float cy, const float hx,
        const float hy, const float band_world, const game::ui::EFeedbackRole color) {
        float2 min{zero_v};
        float2 max{zero_v};
        if (not projectRect(map, cx - hx, cy - hy, cx + hx, cy + hy, min, max)) {
            return;
        }
        const std::optional<float> ppw = pixelsPerWorld(map, float2{cx, cy});
        if (not ppw.has_value()) {
            return;
        }
        marks.push_back({.m_min = min, .m_max = max, .m_thickness = band_world * *ppw, .m_role = color});
    }

    void ToolOverlay::cellBorder(
        Array<game::ui::FeedbackRect> &marks, const ScreenMap &map, const sim::GlobalCellPos cell,
        const game::ui::EFeedbackRole color) {
        const float h = 1.0f / static_cast<float>(map.m_cells_per_metre);
        rectBorder(
            marks, map, (static_cast<float>(cell.m_x) + 0.5f) * h, (static_cast<float>(cell.m_y) + 0.5f) * h, 0.5f * h,
            0.5f * h, 0.5f * h, color);
    }


    // ------------------------------------------------------------------
    // Screen-space tool and agent feedback
    // ------------------------------------------------------------------

    /// Screen-space feedback palette: the same cyan/orange the debug-draw
    /// materials use, so overlay, chrome, and (remaining) world outlines
    /// agree. Cyan marks selection and diggable/pinned structure; orange
    /// marks hover and the footprint preview.
    inline static constexpr auto kFeedbackCyan = game::ui::EFeedbackRole::selection;
    inline static constexpr auto kFeedbackOrange = game::ui::EFeedbackRole::hover;

    /// Footprint preview in screen space: the inclusive min/max corners
    /// become one rect outlined at the same pixel-derived band the
    /// marker rings use, in the build palette's orange, with the same
    /// three states as before (valid solid, clamped with badges on the
    /// capped sides, invalid broken with corner gaps). The reason stays
    /// text in the tool strip, never drawn into the world.
    static void overlayFootprintPreview_(
        Array<game::ui::FeedbackRect> &marks, const game::ScreenMap &map, const colony::BuildGesture &preview,
        const float scale) {
        const auto &rect = preview.footprint();
        if (not preview.anchored()) {
            return;
        }

        const float cell_metres = 1.0f / static_cast<float>(map.m_cells_per_metre);
        const float x0 = static_cast<float>(rect.m_min.m_x) * cell_metres;
        const float y0 = static_cast<float>(rect.m_min.m_y) * cell_metres;
        const float x1 = static_cast<float>(rect.m_min.m_x + rect.m_width) * cell_metres;
        const float y1 = static_cast<float>(rect.m_min.m_y + rect.m_height) * cell_metres;
        const float cx = (x0 + x1) * 0.5f;
        const float cy = (y0 + y1) * 0.5f;
        const float w = x1 - x0;
        const float h = y1 - y0;

        const float band = std::clamp(scale * 1.5f, 0.25f, 0.75f);
        const float gap = std::clamp(scale * 1.0f, 0.10f, 0.50f);

        if (not preview.inside()) {
            // Broken outline: each side at 62% length leaves visible
            // gaps at the corners, and the thinner band sits below the
            // solid weight without ever vanishing at any zoom.
            constexpr float kSpan = 0.62f;
            const float thin = std::max(band * 0.55f, 0.15f);
            const std::optional<float> ppw = game::ToolOverlay::pixelsPerWorld(map, float2{cx, cy});
            if (not ppw.has_value()) {
                return;
            }
            const float thickness = thin * *ppw;
            const std::optional<float2> top_a = map.worldToClient(float2{cx - w * kSpan * 0.5f, y0});
            const std::optional<float2> top_b = map.worldToClient(float2{cx + w * kSpan * 0.5f, y0});
            const std::optional<float2> bottom_a = map.worldToClient(float2{cx - w * kSpan * 0.5f, y1});
            const std::optional<float2> bottom_b = map.worldToClient(float2{cx + w * kSpan * 0.5f, y1});
            const std::optional<float2> left_a = map.worldToClient(float2{x0, cy - h * kSpan * 0.5f});
            const std::optional<float2> left_b = map.worldToClient(float2{x0, cy + h * kSpan * 0.5f});
            const std::optional<float2> right_a = map.worldToClient(float2{x1, cy - h * kSpan * 0.5f});
            const std::optional<float2> right_b = map.worldToClient(float2{x1, cy + h * kSpan * 0.5f});
            const bool complete = top_a.has_value() and
                                  top_b.has_value() and
                                  bottom_a.has_value() and
                                  bottom_b.has_value() and
                                  left_a.has_value() and
                                  left_b.has_value() and
                                  right_a.has_value() and
                                  right_b.has_value();
            if (not complete) {
                return;
            }
            marks.push_back(
                {.m_min = float2{top_a->x, top_a->y},
                    .m_max = float2{top_b->x, top_b->y},
                    .m_thickness = thickness,
                    .m_role = kFeedbackOrange,
                    .m_kind = game::ui::EFeedbackKind::line});
            marks.push_back(
                {.m_min = float2{bottom_a->x, bottom_a->y},
                    .m_max = float2{bottom_b->x, bottom_b->y},
                    .m_thickness = thickness,
                    .m_role = kFeedbackOrange,
                    .m_kind = game::ui::EFeedbackKind::line});
            marks.push_back(
                {.m_min = float2{left_a->x, left_a->y},
                    .m_max = float2{left_b->x, left_b->y},
                    .m_thickness = thickness,
                    .m_role = kFeedbackOrange,
                    .m_kind = game::ui::EFeedbackKind::line});
            marks.push_back(
                {.m_min = float2{right_a->x, right_a->y},
                    .m_max = float2{right_b->x, right_b->y},
                    .m_thickness = thickness,
                    .m_role = kFeedbackOrange,
                    .m_kind = game::ui::EFeedbackKind::line});
            return;
        }

        game::ToolOverlay::rectBorder(marks, map, cx, cy, w * 0.5f, h * 0.5f, band, kFeedbackOrange);

        // Clamp badges: a 1.8x stroke laid one gap outside each cap
        // edge (outside = the direction the drag kept wanting to go),
        // flush with the outline's own ends. An axis is only badged
        // when it was actually cut back (its own clamped flag) and sits
        // at the cap, so a naturally full-width axis is never badged;
        // the badged side is the one away from the anchored corner -
        // the side the clamp gave back. The strip reports the same cap
        // in words, so the badge never carries the meaning alone.
        const bool cap_x = preview.clampedX();
        const bool cap_y = preview.clampedY();
        if (not cap_x and not cap_y) {
            return;
        }

        const float badge = band * 1.8f;
        const float offset = band * 0.5f + gap + badge * 0.5f;
        if (cap_x) {
            const bool cut_max_x = preview.anchor().m_x == rect.m_min.m_x;
            const float edge = cut_max_x ? x1 : x0;
            const float dir = cut_max_x ? offset : -offset;
            float2 min{};
            float2 max{};
            if (game::ToolOverlay::projectRect(
                    map, edge + dir - badge * 0.5f, cy - (h + band) * 0.5f, edge + dir + badge * 0.5f,
                    cy + (h + band) * 0.5f, min, max)) {
                marks.push_back(
                    {.m_min = min, .m_max = max, .m_role = kFeedbackOrange, .m_kind = game::ui::EFeedbackKind::fill});
            }
        }
        if (cap_y) {
            const bool cut_max_y = preview.anchor().m_y == rect.m_min.m_y;
            const float edge = cut_max_y ? y1 : y0;
            const float dir = cut_max_y ? offset : -offset;
            float2 min{};
            float2 max{};
            if (game::ToolOverlay::projectRect(
                    map, cx - (w + band) * 0.5f, edge + dir - badge * 0.5f, cx + (w + band) * 0.5f,
                    edge + dir + badge * 0.5f, min, max)) {
                marks.push_back(
                    {.m_min = min, .m_max = max, .m_role = kFeedbackOrange, .m_kind = game::ui::EFeedbackKind::fill});
            }
        }
    }

    void ToolFeedback::provision(const std::size_t agents) {
        m_marks.reserve(2u * agents + 48u);
    }

    std::optional<std::span<const ui::FeedbackRect>> ToolFeedback::project(
        const ScreenMap &map, const GamePresentation &presentation, const std::span<const colony::AgentSummary> agents,
        const colony::ColonyUiState &state, const colony::ColonyHover &hover, const colony::BuildGesture &preview,
        const std::optional<u64> selected, const std::optional<u64> hovered, const float scale) {
        const hal::ProfileScope scope{"Game.UI.ProjectFeedback"};
        if (m_marks.capacity() < 2u * agents.size() + 48u) {
            return std::nullopt;
        }

        m_marks.clear();
        auto &marks = m_marks;

        // Colonist outlines, one treatment per agent — a persistent
        // selection outranks a transient hover, so the two never draw
        // on top of each other. Band and gaps keep the standing
        // pixel-derived formulas, so the weights match at every zoom;
        // the ring centre sits one gap outside the body plus half a
        // band, derived from the same 0.4 x 0.9 halves the hit-test
        // uses. The bolder hover band grows inward no further than
        // the body edge (gap >= 0.4 * band at every clamped zoom), so
        // it never covers the marker it outlines.
        const float band = std::clamp(scale * 1.5f, 0.25f, 0.75f);
        const float gap = std::clamp(scale * 1.0f, 0.10f, 0.50f);
        const float outer_gap = std::clamp(scale * 3.0f, 0.30f, 1.50f);
        for (const colony::AgentSummary &agent: agents) {
            const auto body = presentation.pose(agent.m_key, agent.m_x, agent.m_y);

            // Ring centre sits one gap outside the body, plus half a band.
            const float ring_x = 0.4f + gap + band * 0.5f;
            const float ring_y = 0.9f + gap + band * 0.5f;

            if (agent.m_key == selected) {
                game::ToolOverlay::rectBorder(marks, map, body.m_x, body.m_y, ring_x, ring_y, band, kFeedbackCyan);
                // Outer ring: one outer_gap clear of the inner ring's
                // outer edge, same band width.
                const float outer_x = ring_x + outer_gap + band;
                const float outer_y = ring_y + outer_gap + band;
                game::ToolOverlay::rectBorder(marks, map, body.m_x, body.m_y, outer_x, outer_y, band, kFeedbackCyan);
            } else if (agent.m_key == hovered) {
                game::ToolOverlay::rectBorder(
                    marks, map, body.m_x, body.m_y, ring_x, ring_y, band * 1.8f, kFeedbackOrange);
            } else {
                game::ToolOverlay::rectBorder(marks, map, body.m_x, body.m_y, ring_x, ring_y, band, kFeedbackCyan);
            }
        }

        // Pointer preview in the same order the pass submission used:
        // a held footprint drag outlines the rect being sized (most
        // specific state first, dig stays out while a footprint tool
        // is active); the pinned outline stays independent of the
        // drag preview (both draw, the preview on top), so a held
        // drag never hides the pin; while dig is armed, the cell a
        // click would dig draws (cyan when diggable, agent orange
        // when it would not land); otherwise the pinned cell draws.
        if (preview.active()) {
            if (state.m_pinned.has_value()) {
                game::ToolOverlay::cellBorder(marks, map, *state.m_pinned, kFeedbackCyan);
            }
            overlayFootprintPreview_(marks, map, preview, scale);
        } else if (hover.m_world and colony::isParticleTool(state.m_tool)) {
            const float cell_metres = 1.0f / static_cast<float>(map.m_cells_per_metre);
            const float2 centre{
                (static_cast<float>(hover.m_target.m_x) + 0.5f) * cell_metres,
                (static_cast<float>(hover.m_target.m_y) + 0.5f) * cell_metres};
            const float radius = static_cast<float>(state.m_tools.m_radius_m);
            constexpr u32 segments = 48u;

            for (u32 index = 0u; index < segments; ++index) {
                const float a = static_cast<float>(index) * (2.0f * std::numbers::pi_v<float> / segments);
                const float b = static_cast<float>(index + 1u) * (2.0f * std::numbers::pi_v<float> / segments);
                const auto from = map.worldToClient(
                    float2{centre.x + std::cos(a) * radius, centre.y + std::sin(a) * radius});
                const auto to = map.worldToClient(
                    float2{centre.x + std::cos(b) * radius, centre.y + std::sin(b) * radius});

                if (from and to) {
                    marks.push_back(
                        {.m_min = *from,
                            .m_max = *to,
                            .m_thickness = 1.5f,
                            .m_role = game::ui::EFeedbackRole::preview,
                            .m_kind = game::ui::EFeedbackKind::line});
                }
            }
        } else if ((state.m_tool == colony::EColonyTool::terrain_delete or
                       state.m_tool == colony::EColonyTool::terrain_erode) and
                   hover.m_world) {
            const game::ui::EFeedbackRole color = hover.m_diggable ? kFeedbackCyan : kFeedbackOrange;
            game::ToolOverlay::cellBorder(marks, map, hover.m_target, color);
        } else if (state.m_pinned.has_value()) {
            game::ToolOverlay::cellBorder(marks, map, *state.m_pinned, kFeedbackCyan);
        }

        return std::span<const ui::FeedbackRect>{marks};
    }

    // ------------------------------------------------------------------
    // Player and camera input ownership
    // ------------------------------------------------------------------

    void GameTools::refreshControlInput(const colony::ColonyDriver *const driver, const bool blocked) noexcept {
        const bool enabled = driver and
                             driver->controlledEntity().has_value() and
                             not driver->paused() and
                             not blocked and
                             m_window_focused and
                             not ui::frontendInput().m_keyboard_captured;
        if (enabled and not m_control_enabled and m_pan_controller) {
            // Release camera rates acquired while paused, preserving Inspector follow.
            const auto follow = m_pan_controller->getFollowTarget();
            m_pan_controller->resetInputState();
            m_pan_controller->setFollowTarget(follow);
        }

        m_control_enabled = enabled;
        if (not enabled) {
            clearControlInput();
        }

        for (auto &action: m_control_actions) {
            if (action) {
                action->setConsumeInput(enabled);
            }
        }
    }

    void GameTools::controlKey(const std::size_t index, const bool held) noexcept {
        if (m_control_enabled) {
            m_control_held[index] = held;
        }
    }

    std::error_code GameTools::applyControlInput(colony::ColonyDriver &driver, const bool modal) noexcept {
        if (not driver.controlledEntity() or driver.paused() or modal or not m_control_enabled) {
            driver.clearPlayerCommand();
            return {};
        }

        return driver.setPlayerCommand(
            {static_cast<i8>(m_control_held[1u] - m_control_held[0u]),
                static_cast<i8>(m_control_held[2u] - m_control_held[3u])});
    }

    // ------------------------------------------------------------------
    // Tool gestures, inspection and selection
    // ------------------------------------------------------------------

    bool GameTools::beginGesture(
        const EMouseButton button, const u64 world, const u16 material, const std::optional<sim::GlobalCellPos> cell,
        const bool terrain_available) noexcept {
        if (m_button or m_input_error or not m_window_focused) {
            return false;
        }

        using Tool = colony::EColonyTool;
        const auto tool = m_ui_state.m_tool;
        if (button != EMouseButton::left and
            (button != EMouseButton::right or (tool != Tool::terrain_add and tool != Tool::terrain_heat))) {
            return false;
        }

        if (const auto action = colony::buildAction(tool)) {
            m_build.begin(world, *action, material, cell);
        } else if (colony::isTerrainTool(tool)) {
            if (not terrain_available) {
                return false;
            }
        } else if (not colony::isParticleTool(tool)) {
            return false;
        }

        m_button = button;
        m_gesture_world = world;
        consumeGesture_(true);
        return true;
    }

    void GameTools::consumeGesture_(const bool consume) noexcept {
        const auto press = *m_button == EMouseButton::left ? kToolPressAction : kToolSecondaryAction;
        for (const auto index: {press, kToolCursorAction}) {
            if (m_actions[index]) {
                m_actions[index]->setConsumeInput(consume);
            }
        }
    }

    void GameTools::clearGesture() noexcept {
        if (not m_button) {
            return;
        }

        consumeGesture_(false);
        m_button.reset();
        m_build.cancel();
    }

    // ------------------------------------------------------------------
    // Terrain brush capture
    // ------------------------------------------------------------------

    std::optional<colony::TerrainInput> GameTools::beginTerrain(
        const colony::ColonyDriver &driver, const colony::TerrainBrushPoint point) {
        const auto &brush = m_ui_state.m_terrain;
        const bool secondary = m_button == EMouseButton::right;
        colony::TerrainStrokeCommand command{
            .m_world = driver.terrainBrushObservation().m_world,
            .m_first_wave = 1u,
            .m_point = point,
            .m_radius = static_cast<double>(brush.m_radius_cells),
            .m_kelvin = static_cast<double>(brush.m_kelvin),
            .m_spawn_debris = brush.m_spawn_debris};

        switch (m_ui_state.m_tool) {
            case colony::EColonyTool::terrain_add: {
                if (secondary) {
                    command.m_tool = colony::ETerrainBrush::erode;
                    break;
                }

                const auto *const catalog = driver.contentCatalog();
                const auto *const material = catalog ? catalog->findMaterial(brush.m_material) : nullptr;
                if (not material) {
                    m_ui_state.m_terrain_refusal = "Choose a solid terrain material.";
                    return {};
                }

                command.m_element = material->m_numeric_id;
                command.m_tool = colony::ETerrainBrush::paint;
                break;
            }
            case colony::EColonyTool::terrain_delete: command.m_tool = colony::ETerrainBrush::erase; break;
            case colony::EColonyTool::terrain_heat:
                command.m_tool = colony::ETerrainBrush::heat;
                if (secondary) {
                    command.m_kelvin = -command.m_kelvin;
                }
                break;
            default: return {};
        }

        return m_terrain.begin(command, brush.m_continuous);
    }

    // ------------------------------------------------------------------
    // Construction preview and settlement
    // ------------------------------------------------------------------

    [[nodiscard]] static const char *outsideBuildHint_(const colony::BuildGesture &build) noexcept {
        return build.anchored() ? "Move back into the world before releasing." : "Start inside the world.";
    }

    colony::ColonyPreviewView GameTools::buildPreview(const colony::ColonyDriver &driver) const noexcept {
        const auto action = colony::buildAction(m_ui_state.m_tool);
        if (not action) {
            return {};
        }

        const auto &rect = m_build.footprint();
        colony::ColonyPreviewView preview{
            .m_width = m_build.inside() ? rect.m_width : 0u,
            .m_height = m_build.inside() ? rect.m_height : 0u,
            .m_active = m_build.active(),
            .m_clamped_x = m_build.clampedX(),
            .m_clamped_y = m_build.clampedY()};
        if (m_build.active() and not m_build.inside()) {
            preview.m_reason = outsideBuildHint_(m_build);
        } else if (*action != colony::EBuildAction::demolish) {
            // Only immutable world content is readable while a writer holds the grid.
            const auto binding = driver.buildMaterial(*action);
            if (not binding) {
                preview.m_reason = binding.error() == std::errc::permission_denied
                                       ? "Lamp reserved for the service bay."
                                       : "No lamp material in this world.";
            } else if (const auto *catalog = driver.contentCatalog()) {
                if (const auto *material = catalog->findMaterial(*binding)) {
                    preview.m_material = material->m_display_name;
                }
            } else {
                preview.m_material = "Rock";
            }
        }

        return preview;
    }

    [[nodiscard]] static const char *buildLabel_(const colony::EBuildAction action) noexcept {
        switch (action) {
            case colony::EBuildAction::wall: return "Wall";
            case colony::EBuildAction::lamp: return "Lamp";
            case colony::EBuildAction::demolish: return "Demolish";
        }

        std::unreachable();
    }

    std::optional<colony::BuildOrder> GameTools::releaseBuild(
        const u64 world, const std::optional<sim::GlobalCellPos> cell) noexcept {
        m_build.track(cell);
        if (m_build.active() and not m_build.inside()) {
            postNotice(outsideBuildHint_(m_build), std::errc::invalid_argument);
        }

        auto order = m_build.release(world);
        if (order) {
            order->m_interaction = ++m_next_build_interaction;
            m_notices.notice(buildLabel_(order->m_action), {});
            m_ui_state.m_notice.m_pending_world = world;
            m_ui_state.m_notice.m_pending_interaction = order->m_interaction;
        }

        return order;
    }

    void GameTools::reportBuild(
        const colony::BuildOrder &order, const u64 displayed_world, const std::error_code error,
        const bool paused) noexcept {
        auto &notice = m_ui_state.m_notice;
        if (order.m_interaction == 0u or
            order.m_interaction != notice.m_pending_interaction or
            order.m_world != notice.m_pending_world) {
            return;
        }

        if (displayed_world == 0u or displayed_world != order.m_world or error == std::errc::operation_canceled) {
            notice = {};
            return;
        }

        const auto &rect = order.m_footprint;
        const char *result = paused ? "queued. Step or Resume to start." : "queued.";
        if (error == std::errc::file_exists) {
            result = "blocked. Choose empty cells or clear the area.";
        } else if (error == std::errc::timed_out) {
            result = "expired. Wait for the area to clear and retry.";
        } else if (error == std::errc::no_such_file_or_directory or error == std::errc::permission_denied) {
            result = "unavailable in this world. Choose another tool.";
        } else if (error) {
            result = "rejected. Check the target and try again.";
        }

        try {
            m_notices.notice(
                std::format("{} {}×{} {}", buildLabel_(order.m_action), rect.m_width, rect.m_height, result), error);
        } catch (...) {
            m_notices.retainError(GameNotices::currentException());
        }
    }

    void GameTools::setStatus(const char *const text) noexcept {
        try {
            m_ui_state.m_instruction = text;
        } catch (...) {
            m_notices.retainError(game::GameNotices::currentException());
            m_ui_state.m_instruction.clear();
        }
    }

    void GameTools::postNotice(const char *const text, const std::errc error) noexcept {
        m_notices.notice(text, std::make_error_code(error));
    }

    [[nodiscard]] std::optional<colony::AgentSummary> GameTools::findAgent(
        const std::span<const colony::AgentSummary> rows, const u64 key) const noexcept {
        for (const colony::AgentSummary &row: rows) {
            if (row.m_key == key) {
                return row;
            }
        }

        return std::nullopt;
    }

    [[nodiscard]] std::optional<u64> GameTools::pickAgent(
        const std::span<const colony::AgentSummary> rows, const GamePresentation &presentation,
        const float2 world_xy) const noexcept {
        if (not m_pan_controller) {
            return std::nullopt;
        }

        constexpr float kAgentPickPx = 8.0f;
        // Include the full selection ring at the closest zoom.
        constexpr float kAgentPickMinWorld = 0.775f;
        const float radius = std::max(kAgentPickPx * m_pan_controller->getLogicalMetresPerPixel(), kAgentPickMinWorld);

        std::optional<u64> best{};
        float best_d2 = std::numeric_limits<float>::max();
        for (const colony::AgentSummary &row: rows) {
            const auto body = presentation.pose(row.m_key, row.m_x, row.m_y);
            const float dx = world_xy.x - body.m_x;
            const float dy = world_xy.y - body.m_y;
            const bool inside = std::abs(dx) <= 0.4f + radius and std::abs(dy) <= 0.9f + radius;
            if (not inside) {
                continue;
            }

            const float d2 = dx * dx + dy * dy;
            if (not best.has_value() or d2 < best_d2 or (d2 == best_d2 and row.m_key < *best)) {
                best = row.m_key;
                best_d2 = d2;
            }
        }

        return best;
    }

    void GameTools::setAgentStatus(const char *const verb, const colony::AgentSummary &row) noexcept {
        try {
            m_status_scratch = std::string(verb) +
                               " colonist #" +
                               std::to_string(row.m_key) +
                               " at (" +
                               std::to_string(static_cast<int>(row.m_x)) +
                               ", " +
                               std::to_string(static_cast<int>(row.m_y)) +
                               ")";
            setStatus(m_status_scratch.c_str());
        } catch (...) {
            m_notices.retainError(game::GameNotices::currentException());
            m_ui_state.m_instruction.clear();
        }
    }

    void GameTools::selectAgent(const colony::AgentSummary &row) noexcept {
        m_selected_agent = row.m_key;
        m_ui_state.m_pinned.reset();
        setAgentStatus("Inspecting", row);
    }

    void GameTools::clearAgentSelection() noexcept {
        m_selected_agent.reset();
        stopFollow();
    }

    void GameTools::stopFollow() noexcept {
        if (m_pan_controller) {
            m_pan_controller->setFollowTarget(std::nullopt);
        }
    }

    void GameTools::focusSelectedAgent(const std::span<const colony::AgentSummary> rows) noexcept {
        if (not m_selected_agent.has_value()) {
            postNotice("Select a colonist first", std::errc::invalid_argument);
            return;
        }

        const std::optional<colony::AgentSummary> row = findAgent(rows, *m_selected_agent);
        if (not row.has_value()) {
            m_selected_agent.reset();
            stopFollow();
            setStatus("Selected colonist is gone.");
            return;
        }

        if (not m_pan_controller) {
            return;
        }

        // Convert the inspection scale range to plane heights.
        const float logical_height = m_pan_controller->getViewport().m_client_size.y;
        if (logical_height > 0.0f) {
            const float height = std::clamp(
                m_pan_controller->getPlaneHeight(), 0.01f * logical_height, 0.05f * logical_height);
            std::ignore = m_pan_controller->setPlaneHeight(height);
        }

        const float2 target{row->m_x, row->m_y};
        m_pan_controller->focusOn(target);
        m_pan_controller->setFollowTarget(target);
        setAgentStatus("Following", *row);
    }

    void GameTools::selectNextAgent(const std::span<const colony::AgentSummary> rows) noexcept {
        if (rows.empty()) {
            postNotice("No colonists to select", std::errc::invalid_argument);
            return;
        }

        u64 first = std::numeric_limits<u64>::max();
        u64 next = std::numeric_limits<u64>::max();
        for (const colony::AgentSummary &row: rows) {
            first = std::min(first, row.m_key);
            const bool after_current = not m_selected_agent.has_value() or row.m_key > *m_selected_agent;
            if (after_current) {
                next = std::min(next, row.m_key);
            }
        }

        const u64 key = next != std::numeric_limits<u64>::max() ? next : first;
        if (const std::optional<colony::AgentSummary> row = findAgent(rows, key)) {
            selectAgent(*row);
        }
    }

    void GameTools::refreshSelection(
        const std::span<const colony::AgentSummary> rows, const GamePresentation &presentation) noexcept {
        if (not m_selected_agent.has_value()) {
            return;
        }

        const std::optional<colony::AgentSummary> row = findAgent(rows, *m_selected_agent);
        if (not row.has_value()) {
            m_selected_agent.reset();
            stopFollow();
            setStatus("Selected colonist is gone.");
            return;
        }

        if (m_pan_controller and m_pan_controller->getFollowTarget().has_value()) {
            const auto body = presentation.pose(row->m_key, row->m_x, row->m_y);
            m_pan_controller->setFollowTarget(float2{body.m_x, body.m_y});
        }
    }
}
