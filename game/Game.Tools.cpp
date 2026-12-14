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
        Array<game::ui::FeedbackRect> &marks, const game::ScreenMap &map, const BuildPreview &preview,
        const float scale, const bool anchored) {
        const bool committable = preview.m_reason[0] == '\0';
        if (not committable and not anchored) {
            return;
        }

        const float cell_metres = 1.0f / static_cast<float>(map.m_cells_per_metre);
        const float x0 = static_cast<float>(preview.m_min.m_x) * cell_metres;
        const float y0 = static_cast<float>(preview.m_min.m_y) * cell_metres;
        const float x1 = (static_cast<float>(preview.m_max.m_x) + 1.0f) * cell_metres;
        const float y1 = (static_cast<float>(preview.m_max.m_y) + 1.0f) * cell_metres;
        const float cx = (x0 + x1) * 0.5f;
        const float cy = (y0 + y1) * 0.5f;
        const float w = x1 - x0;
        const float h = y1 - y0;

        const float band = std::clamp(scale * 1.5f, 0.25f, 0.75f);
        const float gap = std::clamp(scale * 1.0f, 0.10f, 0.50f);

        if (not committable) {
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
        if (not preview.m_clamped) {
            return;
        }

        // Clamp badges: a 1.8x stroke laid one gap outside each cap
        // edge (outside = the direction the drag kept wanting to go),
        // flush with the outline's own ends. An axis is only badged
        // when it was actually cut back (its own clamped flag) and sits
        // at the cap, so a naturally full-width axis is never badged;
        // the badged side is the one away from the anchored corner -
        // the side the clamp gave back. The strip reports the same cap
        // in words, so the badge never carries the meaning alone.
        const bool cap_x = preview.m_clamped_x;
        const bool cap_y = preview.m_clamped_y;
        if (not cap_x and not cap_y) {
            return;
        }

        const float badge = band * 1.8f;
        const float offset = band * 0.5f + gap + badge * 0.5f;
        if (cap_x) {
            const bool cut_max_x = preview.m_anchor.m_x < preview.m_min.m_x + 3u;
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
            const bool cut_max_y = preview.m_anchor.m_y < preview.m_min.m_y + 3u;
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
        const colony::ColonyUiState &state, const colony::ColonyHover &hover, const BuildPreview &preview,
        const std::optional<u64> selected, const std::optional<u64> hovered, const float scale, const bool anchored) {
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
        const bool footprint_tool = state.m_tool == colony::EColonyTool::build_wall or
                                    state.m_tool == colony::EColonyTool::build_lamp or
                                    state.m_tool == colony::EColonyTool::demolish;
        if (preview.m_active and footprint_tool) {
            if (state.m_pinned.has_value()) {
                game::ToolOverlay::cellBorder(marks, map, *state.m_pinned, kFeedbackCyan);
            }
            overlayFootprintPreview_(marks, map, preview, scale, anchored);
        } else if (hover.m_world and (state.m_tool == colony::EColonyTool::push or
                                         state.m_tool == colony::EColonyTool::pull or
                                         state.m_tool == colony::EColonyTool::spawn or
                                         state.m_tool == colony::EColonyTool::destroy)) {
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
}
