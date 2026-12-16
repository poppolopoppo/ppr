module;

#include "pP/Macros.h"
#include "pP/UnitTest.h"

module game.tests;

import engine.core;
import engine.app;
import engine.math;
import engine.asset;
import game.colony.content;
import game.colony.worldgen_panel;
import game.colony.worldgen_preview;
import game.config;
import engine.sim;
import game.ui;
import game.ui.model;
import game.application;
import game.colony.driver;
import game.colony.agents;
import game.colony.panel;
import game.colony.tools;
import imgui;
import imgui_internal;
import std;

namespace pP::game::tests::detail::presentation {
    // ------------------------------------------------------------------
    // terrain rail
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (terrain_item_is_present_on_the_game_tool_rail) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        auto &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = {1280.0f, 720.0f};
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        colony::ColonyPresentation snapshot{.m_speed = 1u};
        colony::UiExerciseFrame observed{};
        const colony::ColonyUiView view{.m_exercise = &observed, .m_colony = &snapshot};
        colony::ColonyUiState state{};
        const auto frame = [&] {
            observed.m_items.clear();
            ImGui::NewFrame();
            const auto result = colony::drawColonyUi(view, {}, {}, state);
            colony::observeUiExerciseFrame(&observed);
            ImGui::Render();
            return result;
        };
        for (int settle = 0; settle < 3; ++settle) {
            std::ignore = frame();
        }

        const auto terrain = std::ranges::find(observed.m_items, "terrain_rail", &colony::UiExerciseItem::m_name);
        PPR_TEST_ASSERT(terrain != observed.m_items.end());

        const u32 terrain_id = terrain->m_id;
        const float2 center = (terrain->m_min + terrain->m_max) * 0.5f;
        PPR_TEST_ASSERT(terrain_id != 0u and terrain->m_enabled and terrain->m_frame == observed.m_frame);
        io.AddMousePosEvent(center.x, center.y);
        std::ignore = frame();
        PPR_TEST_ASSERT(observed.m_hovered == terrain_id);

        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        std::ignore = frame();
        PPR_TEST_ASSERT(observed.m_active == terrain_id);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        const auto selected = frame();
        PPR_TEST_ASSERT(selected.m_intent and selected.m_intent->m_kind == colony::EColonyIntent::select_tool);
        PPR_TEST_ASSERT(selected.m_intent->m_arg == static_cast<u32>(colony::EColonyTool::terrain_add));

        state.m_tool = colony::EColonyTool::terrain_add;
        std::ignore = frame();
        const auto opened = std::ranges::find(observed.m_items, "terrain_rail", &colony::UiExerciseItem::m_name);
        PPR_TEST_ASSERT(opened != observed.m_items.end() and opened->m_id == terrain_id and opened->m_selected);
    };

    PPR_UNIT_TEST (terrain_tools_have_distinct_buttons_selection_and_visible_baked_icons) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        auto &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2{1280.0f, 720.0f};
        io.DeltaTime = 1.0f / 60.0f;
        const auto font_dir = hal::process::currentExecutablePath().parent_path() / "fonts";
        PPR_TEST_ASSERT(
            io.Fonts->AddFontFromFileTTF((font_dir / "Inter-Regular.ttf").string().c_str(), 16.0f) != nullptr);

        Array<ImWchar> ranges;
        for (const auto range: pP::ui::icons::kMergeRanges) {
            ranges.push_back(static_cast<ImWchar>(range.m_first));
            ranges.push_back(static_cast<ImWchar>(range.m_last));
        }

        ranges.push_back(0u);

        ImFontConfig config{};
        config.MergeMode = true;
        PPR_TEST_ASSERT(
            io.Fonts->AddFontFromFileTTF(
                (font_dir / "Font Awesome 7 Free-Solid-900.otf").string().c_str(), 16.0f, &config, ranges.data()) !=
            nullptr);

        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        constexpr std::array tools{
            colony::EColonyTool::terrain_add, colony::EColonyTool::terrain_delete, colony::EColonyTool::terrain_heat};
        constexpr std::array names{"terrain_tool_add", "terrain_tool_delete", "terrain_tool_heat"};
        constexpr std::array labels{
            pP::ui::icons::kPaintbrushLabel, pP::ui::icons::kEraserLabel, pP::ui::icons::kFireLabel};
        constexpr std::array glyphs{pP::ui::icons::kPaintbrush, pP::ui::icons::kEraser, pP::ui::icons::kFire};
        colony::ColonyPresentation snapshot{.m_speed = 1u};
        colony::UiExerciseFrame observed{};
        colony::ColonyUiView view{.m_exercise = &observed, .m_colony = &snapshot};
        colony::ColonyUiState state{.m_tool = colony::EColonyTool::terrain_add};
        const auto frame = [&] {
            observed.m_items.clear();
            ImGui::NewFrame();
            const auto result = colony::drawColonyUi(view, {}, {}, state);
            colony::observeUiExerciseFrame(&observed);

            auto *const baked = ImGui::GetFontBaked();
            for (const auto codepoint: glyphs) {
                const auto *const glyph = baked->FindGlyphNoFallback(static_cast<ImWchar>(codepoint));
                PPR_TEST_ASSERT(
                    glyph != nullptr and glyph->Visible and glyph->X1 > glyph->X0 and glyph->Y1 > glyph->Y0);
            }

            ImGui::Render();
            return result;
        };
        for (int settle = 0; settle < 3; ++settle) {
            std::ignore = frame();
        }

        std::array<u32, tools.size()> ids{};
        for (std::size_t selected = 0u; selected < tools.size(); ++selected) {
            state.m_tool = tools[selected];
            std::ignore = frame();
            for (std::size_t index = 0u; index < names.size(); ++index) {
                const auto item = std::ranges::find(observed.m_items, names[index], &colony::UiExerciseItem::m_name);
                PPR_TEST_ASSERT(item != observed.m_items.end() and item->m_enabled);
                PPR_TEST_ASSERT(item->m_selected == (index == selected));
                PPR_TEST_ASSERT(
                    std::ranges::count(observed.m_items, names[index], &colony::UiExerciseItem::m_name) == 1);

                if (selected == 0u) {
                    ids[index] = item->m_id;
                }

                PPR_TEST_ASSERT(item->m_id == ids[index] and ids[index] != 0u);
                PPR_TEST_ASSERT(ImHashStr(labels[index].data()) == ImHashStr(names[index]));
            }
        }

        PPR_TEST_ASSERT(ids[0u] != ids[1u] and ids[0u] != ids[2u] and ids[1u] != ids[2u]);
        PPR_TEST_ASSERT(std::ranges::none_of(observed.m_items, [](const auto &item) {
            return item.m_name == "terrain_erode" or item.m_name == "terrain_tool_erode";
        }));
        PPR_TEST_ASSERT(not colony::isTerrainTool(colony::EColonyTool::terrain_erode));

        const auto target = *std::ranges::find(observed.m_items, names[0u], &colony::UiExerciseItem::m_name);
        const auto centre = (target.m_min + target.m_max) * 0.5f;
        io.AddMousePosEvent(centre.x, centre.y);
        std::ignore = frame();
        const auto hovered = std::ranges::find(observed.m_items, names[0u], &colony::UiExerciseItem::m_name);
        PPR_TEST_ASSERT(hovered != observed.m_items.end() and hovered->m_hovered);

        io.AddMouseButtonEvent(0, true);
        std::ignore = frame();
        const auto active = std::ranges::find(observed.m_items, names[0u], &colony::UiExerciseItem::m_name);
        PPR_TEST_ASSERT(active != observed.m_items.end() and active->m_active);

        io.AddMouseButtonEvent(0, false);
        const auto clicked = frame();
        PPR_TEST_ASSERT(clicked.m_intent.has_value());
        PPR_TEST_ASSERT(clicked.m_intent->m_kind == colony::EColonyIntent::select_tool);
        PPR_TEST_ASSERT(clicked.m_intent->m_arg == static_cast<u32>(tools[0u]));

        // A persisted short panel must expose the material picker without a scroll.
        state.m_tool = static_cast<colony::EColonyTool>(clicked.m_intent->m_arg);
        const std::array choices{colony::ToolMaterialChoice{"stone", "Stone"}};
        view.m_terrain_materials = choices;
        ImGui::SetWindowSize("Terrain###colony_summary", {480.0f, 252.0f});
        std::ignore = frame();
        std::ignore = frame();
        const auto picker = std::ranges::find(observed.m_items, "terrain_material", &colony::UiExerciseItem::m_name);
        PPR_TEST_ASSERT(picker != observed.m_items.end() and picker->m_enabled);
        const auto target_material = (picker->m_min + picker->m_max) * 0.5f;
        io.AddMousePosEvent(target_material.x, target_material.y);
        std::ignore = frame();
        const auto material = std::ranges::find(observed.m_items, "terrain_material", &colony::UiExerciseItem::m_name);
        PPR_TEST_ASSERT(material != observed.m_items.end() and material->m_hovered);

        view.m_terrain_unavailable = "Wait for the game.";
        std::ignore = frame();
        for (std::size_t index = 0u; index < names.size(); ++index) {
            const auto item = std::ranges::find(observed.m_items, names[index], &colony::UiExerciseItem::m_name);
            PPR_TEST_ASSERT(item != observed.m_items.end() and not item->m_enabled and item->m_id == ids[index]);
            PPR_TEST_ASSERT(item->m_disabled_reason == view.m_terrain_unavailable);
        }
    };

    PPR_UNIT_TEST (terrain_erode_debris_defaults_on_roundtrips_and_exposes_disabled_reason) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        auto &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2{1280.0f, 720.0f};
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        colony::ColonyPresentation snapshot{.m_speed = 1u};
        colony::UiExerciseFrame observed{};
        colony::ColonyUiView view{.m_exercise = &observed, .m_colony = &snapshot};
        colony::ColonyUiState state{.m_tool = colony::EColonyTool::terrain_add};
        const auto frame = [&] {
            observed.m_items.clear();
            ImGui::NewFrame();
            std::ignore = colony::drawColonyUi(view, {}, {}, state);
            colony::observeUiExerciseFrame(&observed);
            ImGui::Render();
        };
        const auto checkbox = [&] {
            const auto item = std::ranges::find(
                observed.m_items, "terrain_erode_debris", &colony::UiExerciseItem::m_name);
            PPR_TEST_ASSERT(item != observed.m_items.end());
            return *item;
        };
        for (u32 settle = 0u; settle < 3u; ++settle) {
            frame();
        }

        const auto initial = checkbox();
        const u32 id = initial.m_id;
        PPR_TEST_ASSERT(id != 0u and initial.m_enabled and initial.m_selected and state.m_terrain.m_spawn_debris);

        const float2 centre = (initial.m_min + initial.m_max) * 0.5f;

        const auto click = [&] {
            io.AddMousePosEvent(centre.x, centre.y);
            frame();

            io.AddMouseButtonEvent(0, true);
            frame();

            io.AddMouseButtonEvent(0, false);
            frame();
        };

        click();
        PPR_TEST_ASSERT(not state.m_terrain.m_spawn_debris and not checkbox().m_selected);
        PPR_TEST_ASSERT(checkbox().m_id == id);

        click();
        PPR_TEST_ASSERT(state.m_terrain.m_spawn_debris and checkbox().m_selected and checkbox().m_id == id);

        view.m_terrain_unavailable = "Wait for the captured world.";
        frame();
        PPR_TEST_ASSERT(not checkbox().m_enabled and checkbox().m_disabled_reason == view.m_terrain_unavailable);
        click();
        PPR_TEST_ASSERT(state.m_terrain.m_spawn_debris and checkbox().m_selected);

        for (const auto tool: {colony::EColonyTool::terrain_delete, colony::EColonyTool::terrain_heat}) {
            state.m_tool = tool;
            frame();
            PPR_TEST_ASSERT(std::ranges::none_of(observed.m_items, [](const auto &item) {
                return item.m_name == "terrain_erode_debris";
            }));
        }

        view.m_terrain_unavailable = {};
        state.m_tool = colony::EColonyTool::terrain_add;
        frame();
        PPR_TEST_ASSERT(checkbox().m_id == id and checkbox().m_enabled and checkbox().m_selected);
    };

    PPR_UNIT_TEST (terrain_radius_input_commits_exact_values_and_preserves_bounds) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        auto &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2{1280.0f, 720.0f};
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        colony::ColonyPresentation snapshot{.m_speed = 1u};
        colony::UiExerciseFrame observed{};
        const colony::ColonyUiView view{.m_exercise = &observed, .m_colony = &snapshot};
        colony::ColonyUiState state{.m_tool = colony::EColonyTool::terrain_add};
        const auto frame = [&] {
            observed.m_items.clear();
            ImGui::NewFrame();
            std::ignore = colony::drawColonyUi(view, {}, {}, state);
            colony::observeUiExerciseFrame(&observed);
            ImGui::Render();
        };
        for (u32 settle = 0u; settle < 3u; ++settle) {
            frame();
        }

        constexpr std::array values{
            std::pair{"4", 4.0f}, std::pair{"8", 8.0f}, std::pair{"0.5", 0.5f}, std::pair{"32", 32.0f},
            std::pair{"100", 32.0f}, std::pair{"-1", 0.5f}};
        for (const auto &[text, expected]: values) {
            const auto item = std::ranges::find(observed.m_items, "terrain_radius", &colony::UiExerciseItem::m_name);
            PPR_TEST_ASSERT(item != observed.m_items.end() and item->m_enabled);
            const u32 id = item->m_id;
            const float2 point{
                item->m_min.x + (item->m_max.x - item->m_min.x) * 0.2f, (item->m_min.y + item->m_max.y) * 0.5f};
            io.AddMousePosEvent(point.x, point.y);
            frame();

            io.AddMouseButtonEvent(0, true);
            frame();
            PPR_TEST_ASSERT(observed.m_active == id);

            io.AddMouseButtonEvent(0, false);
            frame();
            frame();
            PPR_TEST_ASSERT(observed.m_active == id);

            io.AddKeyEvent(ImGuiMod_Ctrl, true);
            io.AddKeyEvent(ImGuiKey_A, true);
            frame();

            io.AddKeyEvent(ImGuiKey_A, false);
            io.AddKeyEvent(ImGuiMod_Ctrl, false);
            frame();

            io.AddInputCharactersUTF8(text);
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, false);
            frame();

            PPR_TEST_ASSERT(std::abs(state.m_terrain.m_radius_cells - expected) <= 0.001f);
        }
    };

    PPR_UNIT_TEST (workspace_edit_terrain_exposes_a_disabled_reason_and_dispatches_when_available) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        auto &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = {1280.0f, 900.0f};
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        colony::UiExerciseFrame observed{};
        colony::WorldgenPanelView view{
            .m_terrain_unavailable = "Wait for the captured game.", .m_exercise = &observed, .m_has_game = true};
        colony::WorldgenPanelState state{};
        const auto frame = [&] {
            observed.m_items.clear();
            ImGui::NewFrame();
            auto intents = colony::drawWorldgenPanel(state, view);
            colony::observeUiExerciseFrame(&observed);
            ImGui::Render();
            return intents;
        };
        for (int settle = 0; settle < 3; ++settle) {
            std::ignore = frame();
        }

        const auto item = std::ranges::find(
            observed.m_items, "workspace_edit_terrain", &colony::UiExerciseItem::m_name);
        PPR_TEST_ASSERT(item != observed.m_items.end());
        PPR_TEST_ASSERT(not item->m_enabled and item->m_disabled_reason == view.m_terrain_unavailable);
        const float2 center = (item->m_min + item->m_max) * 0.5f;
        const u32 item_id = item->m_id;

        const auto click = [&] {
            io.AddMousePosEvent(center.x, center.y);
            std::ignore = frame();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            std::ignore = frame();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            return frame();
        };
        PPR_TEST_ASSERT(click().empty());

        view.m_terrain_unavailable = {};
        const auto intents = click();
        PPR_TEST_ASSERT(intents.size() == 1u and intents.front().m_kind == colony::EWorkshopIntent::edit_terrain);

        const auto enabled = std::ranges::find(
            observed.m_items, "workspace_edit_terrain", &colony::UiExerciseItem::m_name);
        PPR_TEST_ASSERT(enabled != observed.m_items.end() and enabled->m_enabled and enabled->m_id == item_id);
    };

    // ------------------------------------------------------------------
    // viewport reachability
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (utility_windows_fit_normal_narrow_and_degenerate_viewports) {
        for (const auto &viewport: {float2{1280.0f, 720.0f}, float2{480.0f, 320.0f}, float2{1.0f, 1.0f}}) {
            const auto placement = ui::fitUtilityWindow(viewport, float2{1100.0f, 820.0f}, 12.0f);

            PPR_TEST_ASSERT(placement.m_position.x >= 0.0f and placement.m_position.y >= 0.0f);
            PPR_TEST_ASSERT(placement.m_size.x > 0.0f and placement.m_size.y > 0.0f);
            PPR_TEST_ASSERT(placement.m_position.x + placement.m_size.x <= viewport.x);
            PPR_TEST_ASSERT(placement.m_position.y + placement.m_size.y <= viewport.y);
        }

        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        ImGui::SetCurrentContext(context);
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2{2000.0f, 1200.0f};
        io.DeltaTime = 1.0f / 60.0f;
        io.Fonts->AddFontDefault();
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        for (int frame = 0; frame < 3; ++frame) {
            ImGui::NewFrame();
            ui::prepareUtilityWindow(1100.0f, 820.0f, false);
            if (frame == 2) {
                ImGui::SetNextWindowSize(ImVec2{1600.0f, 1000.0f});
            }

            ImGui::Begin("Resizable workspace");
            if (frame == 2) {
                const auto size = ImGui::GetWindowSize();
                PPR_TEST_ASSERT(size.x == 1600.0f and size.y == 1000.0f);
            }

            ImGui::End();
            ImGui::Render();
        }
    };

    // ------------------------------------------------------------------
    // display confirmation lifetime
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (world_progress_close_frame_is_not_playable_capture_eligible) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };

        ImGui::SetCurrentContext(context);
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2{1280.0f, 720.0f};
        io.DeltaTime = 1.0f / 60.0f;
        io.Fonts->AddFontDefault();
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        ui::WorldProgressView view{.m_open = true};
        const SessionWorldFacts facts{{17u, 7u, 101u}, true, true, true, true, false};
        bool popup_open{};

        const auto frame = [&] {
            ImGui::NewFrame();
            const auto drawn = ui::drawWorldProgress(view);
            popup_open = ImGui::IsPopupOpen("Generating terrain");
            ImGui::Render();
            return drawn;
        };

        const auto opened = frame();
        PPR_TEST_ASSERT(opened.m_popup_began and opened.m_action == ui::EWorldAction::none);
        PPR_TEST_ASSERT(not canCapturePlayableSessionFrame(facts, view.m_open, opened.m_popup_began));

        // Let the actual popup's automatic initial sizing settle while it is
        // still logically open, then observe its real close-frame geometry.
        PPR_TEST_ASSERT(frame().m_popup_began);

        view.m_open = false;
        const auto closed = frame();
        PPR_TEST_ASSERT(closed.m_popup_began and closed.m_action == ui::EWorldAction::none);
        PPR_TEST_ASSERT(not popup_open);
        PPR_TEST_ASSERT(ImGui::GetDrawData()->TotalVtxCount > 0);
        PPR_TEST_ASSERT(not canCapturePlayableSessionFrame(facts, view.m_open, closed.m_popup_began));

        const auto absent = frame();
        PPR_TEST_ASSERT(not absent.m_popup_began and absent.m_action == ui::EWorldAction::none);
        PPR_TEST_ASSERT(canCapturePlayableSessionFrame(facts, view.m_open, absent.m_popup_began));
    };

    PPR_UNIT_TEST (resolved_display_trial_releases_modal_when_parent_is_closed) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        ImGui::SetCurrentContext(context);
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2{1280.0f, 720.0f};
        io.DeltaTime = 1.0f / 60.0f;
        io.Fonts->AddFontDefault();
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        ImGui::NewFrame();
        std::ignore = pP::ui::drawDisplayConfirmation(true, true, false, true, 10.0f, false, {});
        ImGui::Render();
        PPR_TEST_ASSERT(ImGui::IsPopupOpen("Confirm display change"));

        ImGui::NewFrame();
        std::ignore = pP::ui::drawDisplayConfirmation(true, true, false, true, 10.0f, false, {});
        ImGui::Render();
        PPR_TEST_ASSERT(io.WantCaptureKeyboard);

        ImGui::NewFrame();
        std::ignore = pP::ui::drawDisplayConfirmation(false, false, false, false, 0.0f, false, {});
        ImGui::Render();
        PPR_TEST_ASSERT(not ImGui::IsPopupOpen("Confirm display change"));

        ImGui::NewFrame();
        std::ignore = pP::ui::drawDisplayConfirmation(false, false, false, false, 0.0f, false, {});
        ImGui::Render();
        PPR_TEST_ASSERT(not io.WantCaptureKeyboard);
    };

    PPR_UNIT_TEST (colony_chrome_preserves_a_world_region_at_normal_and_narrow_sizes) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        ImGui::SetCurrentContext(context);
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DeltaTime = 1.0f / 60.0f;
        io.Fonts->AddFontDefault();
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        colony::ColonyPresentation snapshot{.m_speed = 1u};
        const colony::ColonyUiView view{.m_colony = &snapshot};
        colony::ColonyUiState state{};
        // This leaf covers the panel's own layout and scroll behavior, so it
        // opens the Inspect management view explicitly; default-hiding is
        // covered by the visibility leaf below.
        state.m_tool = colony::EColonyTool::inspect;
        state.m_colony_open = true;
        Array<colony::AgentSummary> crowded(64u);
        for (std::size_t index = 0u; index < crowded.size(); ++index) {
            crowded[index].m_key = index + 1u;
        }

        for (const auto extent: {ImVec2{1280.0f, 720.0f}, ImVec2{640.0f, 480.0f}}) {
            io.DisplaySize = extent;
            snapshot.m_agents = {};
            colony::ColonyUiFrame frame{};
            for (int settled = 0; settled < 3; ++settled) {
                ImGui::NewFrame();
                frame = colony::drawColonyUi(view, {}, {}, state);
                ImGui::Render();
            }

            PPR_TEST_ASSERT(frame.m_chrome_right == 0.0f and frame.m_chrome_left == 0.0f);
            PPR_TEST_ASSERT(frame.m_chrome_bottom == 0.0f);
            const ui::ChromeBounds chrome{
                .m_top = frame.m_chrome_top,
                .m_bottom = frame.m_chrome_bottom,
                .m_right = frame.m_chrome_right,
                .m_left = frame.m_chrome_left};
            const float2 client{extent.x, extent.y};
            PPR_TEST_ASSERT(not ui::isWorldPoint(float2{8.0f, frame.m_chrome_top * 0.5f}, client, chrome));
            PPR_TEST_ASSERT(
                ui::isWorldPoint(float2{frame.m_chrome_left + 1.0f, frame.m_chrome_top + 1.0f}, client, chrome));
            PPR_TEST_ASSERT(frame.m_chrome_top + frame.m_chrome_bottom < extent.y * 0.5f);
            PPR_TEST_ASSERT(not frame.m_intent);
            PPR_TEST_ASSERT(state.m_colony_open and not state.m_performance_open);

            ImGuiWindow *const summary = ImGui::FindWindowByName("Colony###colony_summary");
            PPR_TEST_ASSERT(summary != nullptr);
            const float available_height = extent.y - frame.m_chrome_top - frame.m_chrome_bottom;
            PPR_TEST_ASSERT(summary->Size.y <= available_height);
            const ImGuiWindow *const rail = ImGui::FindWindowByName("##tool_rail");
            PPR_TEST_ASSERT(rail != nullptr and rail->Size.y <= available_height);
            PPR_TEST_ASSERT(not rail->ScrollbarY and rail->ScrollMax.y == 0.0f);
            PPR_TEST_ASSERT(ImGui::FindWindowByName("##side") == nullptr);
            PPR_TEST_ASSERT(ImGui::FindWindowByName("##status") == nullptr);
            PPR_TEST_ASSERT(ui::isWorldPoint(float2{8.0f, extent.y - 8.0f}, client, chrome));
            PPR_TEST_ASSERT(ui::isWorldPoint(float2{extent.x - 8.0f, extent.y * 0.5f}, client, chrome));
            const float2 summary_point{
                summary->Pos.x + summary->Size.x * 0.5f, summary->Pos.y + summary->Size.y * 0.5f};
            PPR_TEST_ASSERT(ui::isWorldPoint(summary_point, client, chrome));

            io.AddMousePosEvent(summary_point.x, summary_point.y);
            ImGui::NewFrame();
            std::ignore = colony::drawColonyUi(view, {}, {}, state);
            ImGui::Render();
            PPR_TEST_ASSERT(io.WantCaptureMouse);

            snapshot.m_agents = crowded;
            for (int settled = 0; settled < 3; ++settled) {
                ImGui::NewFrame();
                std::ignore = colony::drawColonyUi(view, {}, {}, state);
                ImGui::Render();
            }

            PPR_TEST_ASSERT(summary->Size.y <= available_height);
            PPR_TEST_ASSERT(summary->Pos.y + summary->Size.y <= extent.y - frame.m_chrome_bottom);
            PPR_TEST_ASSERT(summary->ScrollMax.y > 0.0f and summary->ScrollbarY);

            io.AddMousePosEvent(summary->Pos.x + summary->Size.x * 0.5f, summary->Pos.y + summary->Size.y * 0.5f);
            ImGui::NewFrame();
            std::ignore = colony::drawColonyUi(view, {}, {}, state);
            ImGui::Render();

            io.AddMouseWheelEvent(0.0f, -1.0f);
            ImGui::NewFrame();
            std::ignore = colony::drawColonyUi(view, {}, {}, state);
            ImGui::Render();
            PPR_TEST_ASSERT(summary->Scroll.y > 0.0f and io.WantCaptureMouse);
        }
    };

    PPR_UNIT_TEST (colony_and_performance_visibility_are_independent) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        ImGui::SetCurrentContext(context);
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DeltaTime = 1.0f / 60.0f;
        io.DisplaySize = ImVec2{1280.0f, 720.0f};
        io.Fonts->AddFontDefault();
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        colony::ColonyPresentation snapshot{.m_speed = 1u};
        pP::ui::PerformanceWidget performance;
        performance.observeFrameInterval(1u, 16.0f);
        performance.noteFrameExecution(1u, pP::ui::EFramePicture::live);
        constexpr std::array<pP::ui::ProfileLane, 1u> lanes{
            pP::ui::ProfileLane{.m_id = "gpu", .m_label = "GPU A+B+C", .m_order = 0u}};
        constexpr std::array<pP::ui::ProfileScopeSample, 1u> scopes{pP::ui::ProfileScopeSample{
            .m_id = "gpu.scene",
            .m_label = "Scene",
            .m_lane = "gpu",
            .m_parent = "",
            .m_milliseconds = 4.0f,
            .m_order = 0u}};
        performance.observeProfileScopes(1u, {.m_lanes = lanes, .m_scopes = scopes});
        const colony::ColonyUiView view{.m_colony = &snapshot, .m_performance = &performance};
        colony::ColonyUiState state{};
        const auto frame = [&]() {
            ImGui::NewFrame();
            const auto result = colony::drawColonyUi(view, {}, {}, state);
            ImGui::Render();
            return result;
        };

        PPR_TEST_ASSERT(state.m_tool == colony::EColonyTool::none and not state.m_colony_open);

        std::ignore = frame();
        std::ignore = frame();

        const auto active = [](const char *const name) {
            const auto *const window = ImGui::FindWindowByName(name);
            return window != nullptr and window->Active;
        };

        // Startup has no tool and therefore no Colony/Tool context panel.
        PPR_TEST_ASSERT(not active("Colony###colony_summary") and not active("Tool context###colony_summary"));
        PPR_TEST_ASSERT(not active("Performance"));

        // No tool wins over both a requested management view and a waiting
        // notice: neither may bring the panel back.
        state.m_colony_open = true;
        state.m_notice.m_text = "queued notice";
        state.m_notice.m_seconds_left = colony::kNoticeSeconds;
        PPR_TEST_ASSERT(not colony::colonyContextPanelVisible(state));
        std::ignore = frame();
        std::ignore = frame();
        PPR_TEST_ASSERT(not active("Colony###colony_summary") and not active("Tool context###colony_summary"));
        PPR_TEST_ASSERT(state.m_notice.visible());
        PPR_TEST_ASSERT(active("##action_result"));
        state.m_notice.advance(std::chrono::seconds{7});
        std::ignore = frame();
        PPR_TEST_ASSERT(not state.m_notice.visible() and not active("##action_result"));

        // Inspect alone uses its cursor read-out; the management view is the
        // explicit Menu > Colony destination.
        state.m_colony_open = false;
        state.m_tool = colony::EColonyTool::inspect;
        PPR_TEST_ASSERT(not colony::colonyContextPanelVisible(state));
        std::ignore = frame();
        PPR_TEST_ASSERT(not active("Colony###colony_summary") and not active("Tool context###colony_summary"));

        state.m_colony_open = true;
        PPR_TEST_ASSERT(colony::colonyContextPanelVisible(state));
        std::ignore = frame();
        std::ignore = frame();
        PPR_TEST_ASSERT(active("Colony###colony_summary") and not active("Performance"));

        state.m_performance_open = true;
        std::ignore = frame();
        std::ignore = frame();
        std::ignore = frame();
        PPR_TEST_ASSERT(active("Colony###colony_summary") and active("Performance"));
        PPR_TEST_ASSERT(ImGui::FindWindowByName("##performance_widget") == nullptr);
        auto *const perf_window = ImGui::FindWindowByName("Performance");
        PPR_TEST_ASSERT(performance.laneCount() == 1u and performance.scopeCount() == 1u);
        // The three histories and the four dense sections are always drawn:
        // narrowing the window below its content scrolls instead of hiding
        // the default read-out.
        ImGui::SetWindowSize(perf_window, ImVec2{320.0f, 240.0f});
        std::ignore = frame();
        PPR_TEST_ASSERT(perf_window->Size.x == 320.0f and perf_window->ScrollMax.y > 0.0f);

        state.m_colony_open = false;
        std::ignore = frame();
        PPR_TEST_ASSERT(not active("Colony###colony_summary") and active("Performance"));

        state.m_tool = colony::EColonyTool::terrain_delete;
        PPR_TEST_ASSERT(colony::colonyContextPanelVisible(state));
        std::ignore = frame();
        PPR_TEST_ASSERT(active("Tool context###colony_summary") and active("Performance"));

        // Dismissing the tool hides its context panel again.
        state.m_tool = colony::EColonyTool::none;
        PPR_TEST_ASSERT(not colony::colonyContextPanelVisible(state));
        std::ignore = frame();
        PPR_TEST_ASSERT(not active("Tool context###colony_summary") and active("Performance"));

        state.m_tool = colony::EColonyTool::inspect;
        state.m_colony_open = true;
        state.m_performance_open = false;
        PPR_TEST_ASSERT(not frame().m_intent);
        PPR_TEST_ASSERT(active("Colony###colony_summary") and not active("Performance"));
        PPR_TEST_ASSERT(performance.sampleCount() == 1u and performance.scopeCount() == 1u);
    };

    PPR_UNIT_TEST (inspector_is_a_passive_pointer_readout_only_in_inspect_mode) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        ImGui::SetCurrentContext(context);
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DeltaTime = 1.0f / 60.0f;
        io.DisplaySize = ImVec2{1280.0f, 720.0f};
        io.Fonts->AddFontDefault();
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        colony::ColonyPresentation snapshot{.m_speed = 1u, .m_has_inspected = true};
        colony::ColonyUiView view{.m_colony = &snapshot};
        colony::ColonyUiState state{};
        const auto frame = [&]() {
            ImGui::NewFrame();
            std::ignore = colony::drawColonyUi(view, {}, {}, state);
            ImGui::Render();
        };

        // Any tool but Inspect keeps the cursor clear of the read-out.
        state.m_tool = colony::EColonyTool::terrain_delete;
        view.m_hover.m_world = true;
        io.AddMousePosEvent(400.0f, 600.0f);
        frame();
        PPR_TEST_ASSERT(ImGui::FindWindowByName("Inspector") == nullptr);

        // A pointer over a panel describes no cell, so Inspect stays clear too.
        state.m_tool = colony::EColonyTool::inspect;
        view.m_hover.m_world = false;
        view.m_hover.m_over_ui = true;
        frame();
        PPR_TEST_ASSERT(ImGui::FindWindowByName("Inspector") == nullptr);

        // Inspect over terrain shows a small passive tooltip that tracks the
        // pointer. The first frames settle the auto-fit size before the pivot
        // position takes.
        view.m_hover.m_over_ui = false;
        view.m_hover.m_world = true;
        io.AddMousePosEvent(1000.0f, 200.0f);
        for (int settle = 0; settle < 3; ++settle) {
            frame();
        }
        auto *const inspector = ImGui::FindWindowByName("Inspector");
        PPR_TEST_ASSERT(inspector != nullptr and inspector->Active);
        PPR_TEST_ASSERT((inspector->Flags & ImGuiWindowFlags_NoInputs) != 0);
        // The two-column field table is fixed-width, so the tooltip auto-fits a
        // narrow panel instead of growing with the longest value.
        PPR_TEST_ASSERT(inspector->Size.x > 100.0f and inspector->Size.x < 400.0f);
        const ImVec2 first{inspector->Pos.x, inspector->Pos.y};
        // Near the top-right edge the read-out flips its right edge back toward
        // the pointer instead of running off the frame.
        PPR_TEST_ASSERT(first.x < 1000.0f and first.y >= 200.0f);
        PPR_TEST_ASSERT(not io.WantCaptureMouse);

        // Moving the pointer near the bottom-left edge re-anchors the read-out
        // and it still never takes the pick.
        io.AddMousePosEvent(400.0f, 600.0f);
        for (int settle = 0; settle < 3; ++settle) {
            frame();
        }
        PPR_TEST_ASSERT(inspector != nullptr and inspector->Active);
        PPR_TEST_ASSERT(inspector->Pos.x != first.x or inspector->Pos.y != first.y);
        PPR_TEST_ASSERT(inspector->Pos.x >= 400.0f and inspector->Pos.y < 600.0f);
        PPR_TEST_ASSERT(not io.WantCaptureMouse);

        // Once pinned, the read-out anchors to the cell's projected position
        // instead of the pointer, so it tracks the cell under pan/zoom even
        // while the pointer is somewhere else entirely.
        state.m_pinned = sim::GlobalCellPos{12u, 34u};
        view.m_pinned_screen = colony::ColonyScreenPoint{.m_x = 760.0f, .m_y = 380.0f};
        io.AddMousePosEvent(120.0f, 120.0f);
        for (int settle = 0; settle < 3; ++settle) {
            frame();
        }
        PPR_TEST_ASSERT(inspector != nullptr and inspector->Active);
        PPR_TEST_ASSERT(inspector->Pos.x >= 760.0f and inspector->Pos.x < 800.0f);
        PPR_TEST_ASSERT(inspector->Pos.y >= 380.0f and inspector->Pos.y < 420.0f);
    };

    PPR_UNIT_TEST (native_menu_click_opens_utilities_and_display_emits_one_intent) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        ImGui::SetCurrentContext(context);
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DeltaTime = 1.0f / 60.0f;
        io.DisplaySize = ImVec2{1280.0f, 720.0f};
        io.Fonts->AddFontDefault();
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        colony::ColonyPresentation snapshot{.m_speed = 1u};
        colony::ColonyUiView view{.m_colony = &snapshot};
        colony::ColonyUiState state{};
        const auto frame = [&]() {
            ImGui::NewFrame();
            const auto result = colony::drawColonyUi(view, {}, {}, state);
            ImGui::Render();
            return result;
        };

        // Internals locate the native item's submitted navigation rectangle;
        // actual mouse down/up frames drive Button, OpenPopup and MenuItem.
        const auto itemCenter = [&](ImGuiWindow *const window, const ImGuiID id) {
            PPR_TEST_ASSERT(window != nullptr);

            // Settle native popup navigation before locating a non-default row;
            // keep the previous pointer from overriding the requested nav target.
            io.AddMousePosEvent(-100.0f, -100.0f);
            std::ignore = frame();
            ImGui::FocusWindow(window);
            ImGui::SetNavCursorVisible(true);
            ImGui::SetNavID(id, ImGuiNavLayer_Main, 0u, ImRect{});
            std::ignore = frame();

            const ImRect rect = window->NavRectRel[ImGuiNavLayer_Main];
            PPR_TEST_ASSERT(rect.GetWidth() > 0.0f and rect.GetHeight() > 0.0f);
            return ImGui::WindowRectRelToAbs(window, rect).GetCenter();
        };

        const auto click = [&](const ImVec2 position) {
            io.AddMousePosEvent(position.x, position.y);
            std::ignore = frame();

            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            std::ignore = frame();

            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            return frame();
        };

        std::ignore = frame();
        std::ignore = frame();
        ImGuiWindow *const topbar = ImGui::FindWindowByName("##topbar");
        PPR_TEST_ASSERT(topbar != nullptr);

        const auto opened = click(itemCenter(topbar, topbar->GetID("Menu")));
        PPR_TEST_ASSERT(not opened.m_intent);
        PPR_TEST_ASSERT(state.m_popup_visible_last_frame);
        PPR_TEST_ASSERT(not context->OpenPopupStack.empty());

        ImGuiWindow *const popup = context->OpenPopupStack.back().Window;
        PPR_TEST_ASSERT(popup != nullptr and popup->Active);

        for (const auto item:
            {std::pair{"Display", colony::EColonyIntent::toggle_display},
                std::pair{"Performance", colony::EColonyIntent::toggle_performance},
                std::pair{"Colony", colony::EColonyIntent::open_colony_management},
                std::pair{"Quit", colony::EColonyIntent::quit}}) {
            if (not state.m_popup_visible_last_frame) {
                std::ignore = click(itemCenter(topbar, topbar->GetID("Menu")));
            }

            auto *const menu = context->OpenPopupStack.back().Window;
            const auto selected = click(itemCenter(menu, menu->GetID(item.first)));
            PPR_TEST_ASSERT(selected.m_intent.has_value());
            _.log(
                std::format(
                    "Menu {}: expected intent {}, received {}", item.first, static_cast<u32>(item.second),
                    static_cast<u32>(selected.m_intent->m_kind))
                    .c_str());
            PPR_TEST_ASSERT(selected.m_intent->m_kind == item.second);
            PPR_TEST_ASSERT(not state.m_popup_visible_last_frame);
            PPR_TEST_ASSERT(not frame().m_intent);
        }

        // The Debug popup keeps its capture action on every tab and resets
        // only the session's rendering tuning.
        const auto open_debug = click(itemCenter(topbar, topbar->GetID(pP::ui::icons::kDebugLabel.data())));
        PPR_TEST_ASSERT(not open_debug.m_intent and state.m_popup_visible_last_frame);
        PPR_TEST_ASSERT(not context->OpenPopupStack.empty());
        auto *const debug = context->OpenPopupStack.back().Window;
        PPR_TEST_ASSERT(debug != nullptr and debug->Active);

        const auto scene_tab = ImHashStr("Scene", 0u, debug->GetID("##render_debug_tabs"));
        PPR_TEST_ASSERT(not click(itemCenter(debug, scene_tab)).m_intent);
        std::ignore = frame();
        const auto cubic_probes = ImHashStr("Bicubic HRC probes", 0u, scene_tab);
        PPR_TEST_ASSERT(state.m_scene_render_settings.m_bicubic_hrc_probes);
        PPR_TEST_ASSERT(not click(itemCenter(debug, cubic_probes)).m_intent);
        PPR_TEST_ASSERT(not state.m_scene_render_settings.m_bicubic_hrc_probes);
        PPR_TEST_ASSERT(not click(itemCenter(debug, cubic_probes)).m_intent);
        PPR_TEST_ASSERT(state.m_scene_render_settings.m_bicubic_hrc_probes);

        const auto tuning_tab = ImHashStr("Tuning", 0u, debug->GetID("##render_debug_tabs"));
        PPR_TEST_ASSERT(not click(itemCenter(debug, tuning_tab)).m_intent);
        std::ignore = frame();
        state.m_grid_tuning.m_headlight_strength = 0.0f;
        const auto headlight_strength = ImHashStr("Strength", 0u, tuning_tab);
        PPR_TEST_ASSERT(not click(itemCenter(debug, headlight_strength)).m_intent);
        PPR_TEST_ASSERT(state.m_grid_tuning.m_headlight_strength > 0.0f);

        state.m_grid_tuning.m_subsurface_strength = 0.0f;
        const auto subsurface_strength = ImHashStr("Subsurface scattering", 0u, tuning_tab);
        PPR_TEST_ASSERT(not click(itemCenter(debug, subsurface_strength)).m_intent);
        PPR_TEST_ASSERT(state.m_grid_tuning.m_subsurface_strength > 0.0f);

        state.m_grid_tuning.m_dispersion_strength = 0.0f;
        const auto red_blue_split = ImHashStr("Red/blue split", 0u, tuning_tab);
        PPR_TEST_ASSERT(not click(itemCenter(debug, red_blue_split)).m_intent);
        PPR_TEST_ASSERT(state.m_grid_tuning.m_dispersion_strength > 0.0f);

        state.m_grid_tuning.m_headlight_strength = 0.0f;
        state.m_grid_tuning.m_refraction_strength = 3.0f;
        state.m_grid_tuning.m_subsurface_strength = 3.0f;
        state.m_grid_tuning.m_dispersion_strength = 0.0f;
        state.m_pixel_scale = 4u;
        const auto reset_tuning = ImHashStr("Reset rendering tuning", 0u, tuning_tab);
        PPR_TEST_ASSERT(not click(itemCenter(debug, reset_tuning)).m_intent);
        PPR_TEST_ASSERT(state.m_grid_tuning.m_headlight_strength == GridRenderTuning{}.m_headlight_strength);
        PPR_TEST_ASSERT(state.m_grid_tuning.m_refraction_strength == GridRenderTuning{}.m_refraction_strength);
        PPR_TEST_ASSERT(state.m_grid_tuning.m_subsurface_strength == GridRenderTuning{}.m_subsurface_strength);
        PPR_TEST_ASSERT(state.m_grid_tuning.m_dispersion_strength == GridRenderTuning{}.m_dispersion_strength);
        PPR_TEST_ASSERT(state.m_pixel_scale == 4u);

        const auto post_tab = ImHashStr("Post", 0u, debug->GetID("##render_debug_tabs"));
        PPR_TEST_ASSERT(not click(itemCenter(debug, post_tab)).m_intent);
        std::ignore = frame();
        auto &fusion = state.m_post_process.m_fusion;
        fusion.m_short_stops = 1.0f;
        fusion.m_highlight_start = ExposureFusionSettings::kMinHighlightStart;
        state.m_post.m_exposure_ev = 1.5f;

        const auto fusion_strength = ImHashStr("Fusion strength", 0u, post_tab);
        PPR_TEST_ASSERT(not click(itemCenter(debug, fusion_strength)).m_intent);
        PPR_TEST_ASSERT(fusion.m_strength > 0.0f and fusion.m_strength < 1.0f);

        const auto short_exposure = ImHashStr("Short exposure (stops)", 0u, post_tab);
        PPR_TEST_ASSERT(not click(itemCenter(debug, short_exposure)).m_intent);
        PPR_TEST_ASSERT(fusion.m_short_stops > 1.0f);

        const auto highlight_start = ImHashStr("Highlight start", 0u, post_tab);
        PPR_TEST_ASSERT(not click(itemCenter(debug, highlight_start)).m_intent);
        PPR_TEST_ASSERT(fusion.m_highlight_start > ExposureFusionSettings::kMinHighlightStart);

        const auto reset_fusion = ImHashStr("Reset exposure fusion", 0u, post_tab);
        PPR_TEST_ASSERT(not click(itemCenter(debug, reset_fusion)).m_intent);
        PPR_TEST_ASSERT(fusion == ExposureFusionSettings{});
        PPR_TEST_ASSERT(state.m_post.m_auto_exposure and state.m_post.m_exposure_ev == 1.5f);
        PPR_TEST_ASSERT(state.m_pixel_scale == 4u);

        const auto capture = click(itemCenter(debug, debug->GetID("Save screenshot (PNG)")));
        PPR_TEST_ASSERT(capture.m_intent and capture.m_intent->m_kind == colony::EColonyIntent::save_screenshot);
        PPR_TEST_ASSERT(not click(ImVec2{400.0f, 600.0f}).m_intent);
        PPR_TEST_ASSERT(not state.m_popup_visible_last_frame);

        // The rail uses the same typed actions as keyboard dispatch. Build opens
        // the native popup on the next draw, and a menu choice selects a tool.
        auto *const rail = ImGui::FindWindowByName("##tool_rail");
        PPR_TEST_ASSERT(rail != nullptr);
        const auto build = click(itemCenter(rail, rail->GetID("###tool2")));
        PPR_TEST_ASSERT(build.m_intent and build.m_intent->m_kind == colony::EColonyIntent::open_build_menu);

        state.m_build_menu_open = true;
        std::ignore = frame();
        PPR_TEST_ASSERT(not context->OpenPopupStack.empty());
        auto *const build_menu = context->OpenPopupStack.back().Window;
        std::ignore = frame();
        const auto wall = click(itemCenter(build_menu, build_menu->GetID("Wall")));
        PPR_TEST_ASSERT(wall.m_intent and wall.m_intent->m_kind == colony::EColonyIntent::select_tool);
        PPR_TEST_ASSERT(wall.m_intent->m_arg == static_cast<u32>(colony::EColonyTool::build_wall));
        PPR_TEST_ASSERT(not frame().m_intent);

        state.m_build_menu_open = true;
        std::ignore = frame();
        PPR_TEST_ASSERT(not context->OpenPopupStack.empty());
        auto *const lamp_menu = context->OpenPopupStack.back().Window;
        std::ignore = frame();
        const auto lamp = click(itemCenter(lamp_menu, lamp_menu->GetID("Lamp")));
        PPR_TEST_ASSERT(lamp.m_intent and lamp.m_intent->m_kind == colony::EColonyIntent::select_tool);
        PPR_TEST_ASSERT(lamp.m_intent->m_arg == static_cast<u32>(colony::EColonyTool::build_lamp));
        PPR_TEST_ASSERT(not frame().m_intent);

        // The Build button owns the menu entry: it stays highlighted while the
        // lamp is active and pressing it reopens the menu instead of toggling
        // the lamp off.
        state.m_tool = colony::EColonyTool::build_lamp;
        std::ignore = frame();
        auto *const construction = ImGui::FindWindowByName("Build###build_context");
        PPR_TEST_ASSERT(construction and construction->Active);
        const auto demolish = click(itemCenter(construction, construction->GetID("Demolish")));
        PPR_TEST_ASSERT(demolish.m_intent and demolish.m_intent->m_kind == colony::EColonyIntent::select_tool);
        PPR_TEST_ASSERT(demolish.m_intent->m_arg == static_cast<u32>(colony::EColonyTool::demolish));

        io.DisplaySize = {480.0f, 320.0f};
        const auto min_size = ImGui::GetStyle().WindowMinSize;
        ImGui::GetStyle().WindowMinSize = {48.0f, 48.0f};
        const auto compact = frame();
        std::ignore = frame();
        PPR_TEST_ASSERT(construction->Pos.x >= rail->Pos.x + rail->Size.x);
        PPR_TEST_ASSERT(construction->Pos.y >= compact.m_chrome_top);
        PPR_TEST_ASSERT(construction->Pos.x + construction->Size.x <= io.DisplaySize.x);
        PPR_TEST_ASSERT(construction->Pos.y + construction->Size.y < io.DisplaySize.y * 0.5f);

        state.m_notice.m_text = "Wall blocked. Choose empty cells.";
        state.m_notice.m_error = std::make_error_code(std::errc::file_exists);
        state.m_notice.m_seconds_left = colony::kNoticeSeconds;
        view.m_preview = {.m_width = 4u, .m_height = 2u, .m_active = true};
        std::ignore = frame();
        std::ignore = frame();
        auto *const result = ImGui::FindWindowByName("##action_result");
        PPR_TEST_ASSERT(result and result->Active and construction->Active);
        PPR_TEST_ASSERT(result->Pos.x >= rail->Pos.x + rail->Size.x);
        PPR_TEST_ASSERT(result->Pos.y >= construction->Pos.y + construction->Size.y);

        const auto dismiss = itemCenter(result, result->GetID("Dismiss"));
        const auto feedback = click(dismiss);
        PPR_TEST_ASSERT(feedback.m_tool_chrome[2].contains(float2{dismiss.x, dismiss.y}));
        PPR_TEST_ASSERT(feedback.m_intent and feedback.m_intent->m_kind == colony::EColonyIntent::dismiss_notice);
        state.m_notice = {};
        view.m_preview = {};
        ImGui::GetStyle().WindowMinSize = min_size;

        io.DisplaySize = {1280.0f, 720.0f};
        std::ignore = frame();
        const auto build_again = click(itemCenter(rail, rail->GetID("###tool2")));
        PPR_TEST_ASSERT(
            build_again.m_intent and build_again.m_intent->m_kind == colony::EColonyIntent::open_build_menu);
        state.m_tool = colony::EColonyTool::none;
        std::ignore = frame();

        // The showcase switch returns the same typed intent in both committed
        // states. Pending and ordinary-world presentations cannot invoke it.
        view.m_service_door_available = true;
        std::ignore = frame();
        const auto switched_off = click(itemCenter(topbar, topbar->GetID("Switch amber lamp off")));
        PPR_TEST_ASSERT(
            switched_off.m_intent and switched_off.m_intent->m_kind == colony::EColonyIntent::toggle_service_lamp);

        view.m_service_lamp_enabled = false;
        std::ignore = frame();
        const auto lamp_position = itemCenter(topbar, topbar->GetID("Switch amber lamp on"));
        const auto switched_on = click(lamp_position);
        PPR_TEST_ASSERT(
            switched_on.m_intent and switched_on.m_intent->m_kind == colony::EColonyIntent::toggle_service_lamp);

        view.m_service_door_pending = true;
        PPR_TEST_ASSERT(not click(lamp_position).m_intent);

        view.m_service_door_pending = false;
        view.m_service_door_available = false;
        std::ignore = frame();
        PPR_TEST_ASSERT(not click(lamp_position).m_intent);
    };

    // ------------------------------------------------------------------
    // simulation brush controls
    // ------------------------------------------------------------------

    // The rail is the eight fixed tools; the lamp is reachable only through
    // the Build menu, so it must not add a ninth rail row.
    PPR_UNIT_TEST (all_eight_tools_are_reachable_without_scroll_at_normal_and_short_heights) {
        for (const ImVec2 extent: {ImVec2{1280.0f, 720.0f}, ImVec2{640.0f, 480.0f}, ImVec2{480.0f, 320.0f}}) {
            ImGuiContext *const context = ImGui::CreateContext();
            PPR_DEFER {
                ImGui::DestroyContext(context);
            };
            auto &io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.DisplaySize = extent;
            io.DeltaTime = 1.0f / 60.0f;

            unsigned char *pixels{};
            int width{}, height{};
            io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

            colony::ColonyPresentation snapshot{.m_speed = 1u};
            colony::UiExerciseFrame observed{};
            const colony::ColonyUiView view{.m_exercise = &observed, .m_colony = &snapshot};
            colony::ColonyUiState state{};
            state.m_colony_open = false;

            // Copy glyph UV identity while the current font bake is valid;
            // ImGui clears current baked-font state at frame completion.
            constexpr std::array tools{
                colony::EColonyTool::inspect, colony::EColonyTool::terrain_add, colony::EColonyTool::build_wall,
                colony::EColonyTool::demolish, colony::EColonyTool::push, colony::EColonyTool::pull,
                colony::EColonyTool::spawn, colony::EColonyTool::destroy};
            constexpr std::array glyphs{
                pP::ui::icons::kInspect, pP::ui::icons::kMountain, pP::ui::icons::kCubes, pP::ui::icons::kDemolish,
                pP::ui::icons::kPush, pP::ui::icons::kPull, pP::ui::icons::kSpawn, pP::ui::icons::kDestroy};
            std::array<ImVec4, glyphs.size()> glyph_uvs{};
            const auto frame = [&]() {
                observed.m_items.clear();
                ImGui::NewFrame();
                const auto result = colony::drawColonyUi(view, {}, {}, state);

                ImFontBaked *const baked = ImGui::GetFontBaked();
                PPR_TEST_ASSERT(baked != nullptr);
                for (std::size_t index = 0u; index < glyphs.size(); ++index) {
                    const auto *const glyph = baked->FindGlyph(static_cast<ImWchar>(glyphs[index]));
                    PPR_TEST_ASSERT(glyph != nullptr and glyph->Visible);
                    glyph_uvs[index] = {glyph->U0, glyph->V0, glyph->U1, glyph->V1};
                }

                ImGui::Render();
                return result;
            };

            std::ignore = frame();
            std::ignore = frame();
            auto *const rail = ImGui::FindWindowByName("##tool_rail");
            PPR_TEST_ASSERT(rail != nullptr and rail->Active);
            const ImVec2 original_size = rail->Size;
            const float gap = ImGui::GetStyle().ItemSpacing.y;
            const auto terrain = std::ranges::find(observed.m_items, "terrain_rail", &colony::UiExerciseItem::m_name);
            PPR_TEST_ASSERT(terrain != observed.m_items.end());

            const float button_height = terrain->m_max.y - terrain->m_min.y;
            const float button_width = terrain->m_max.x - terrain->m_min.x;
            PPR_TEST_ASSERT(extent.x == 1280.0f ? button_width > button_height : button_width == button_height);
            PPR_TEST_ASSERT(button_height > 0.0f and rail->Pos.y + rail->Size.y <= extent.y);
            PPR_TEST_ASSERT(not rail->ScrollbarY and rail->ScrollMax.y == 0.0f and rail->Scroll.y == 0.0f);

            // Exactly eight rows: a hidden lamp button would add one button
            // plus one item gap to the content height.
            const float expected_content = button_height * static_cast<float>(tools.size()) +
                                           ImGui::GetStyle().ItemSpacing.y * static_cast<float>(tools.size() - 1u);
            PPR_TEST_ASSERT(std::abs(rail->ContentSize.y - expected_content) <= 1.0f);

            Array<ImVec2> glyph_vertices;
            for (const ImDrawVert &vertex: rail->DrawList->VtxBuffer) {
                if (std::ranges::any_of(glyph_uvs, [&](const ImVec4 bounds) {
                        return vertex.uv.x >= bounds.x and
                               vertex.uv.x <= bounds.z and
                               vertex.uv.y >= bounds.y and
                               vertex.uv.y <= bounds.w;
                    })) {
                    glyph_vertices.push_back(vertex.pos);
                }
            }

            if (glyph_vertices.size() != glyphs.size() * 4u) {
                _.log(
                    std::format(
                        "Rail glyph vertices: {} (expected {}), viewport {} x {}", glyph_vertices.size(),
                        glyphs.size() * 4u, extent.x, extent.y)
                        .c_str());
            }

            PPR_TEST_ASSERT(glyph_vertices.size() == glyphs.size() * 4u);

            for (std::size_t index = 0u; index < glyphs.size(); ++index) {
                ImVec2 minimum{std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
                ImVec2 maximum{std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest()};
                for (std::size_t corner = 0u; corner < 4u; ++corner) {
                    const auto position = glyph_vertices[index * 4u + corner];
                    minimum.x = std::min(minimum.x, position.x);
                    minimum.y = std::min(minimum.y, position.y);
                    maximum.x = std::max(maximum.x, position.x);
                    maximum.y = std::max(maximum.y, position.y);
                }

                const std::size_t row = index;
                const ImVec2 button_minimum{
                    rail->DC.CursorStartPos.x,
                    rail->DC.CursorStartPos.y + static_cast<float>(row) * (button_height + gap)};
                const ImVec2 centre{button_minimum.x + button_height * 0.5f, button_minimum.y + button_height * 0.5f};
                PPR_TEST_ASSERT(std::abs((minimum.x + maximum.x) * 0.5f - centre.x) <= 1.0f);
                PPR_TEST_ASSERT(std::abs((minimum.y + maximum.y) * 0.5f - centre.y) <= 1.0f);
                PPR_TEST_ASSERT(minimum.x >= button_minimum.x and minimum.y >= button_minimum.y);
                PPR_TEST_ASSERT(
                    maximum.x <= button_minimum.x + button_height and maximum.y <= button_minimum.y + button_height);
            }

            for (std::size_t index = 0u; index < tools.size(); ++index) {
                const ImVec2 position{
                    rail->DC.CursorStartPos.x + button_width * 0.5f,
                    rail->DC.CursorStartPos.y +
                        static_cast<float>(index) * (button_height + gap) +
                        button_height * 0.5f};
                PPR_TEST_ASSERT(rail->ClipRect.Contains(position));
                io.AddMousePosEvent(position.x, position.y);
                std::ignore = frame();
                io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
                std::ignore = frame();
                io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
                const auto selected = frame();
                const auto expected = tools[index] == colony::EColonyTool::build_wall
                                          ? colony::EColonyIntent::open_build_menu
                                          : colony::EColonyIntent::select_tool;
                PPR_TEST_ASSERT(selected.m_intent and selected.m_intent->m_kind == expected);
                if (expected == colony::EColonyIntent::select_tool) {
                    PPR_TEST_ASSERT(selected.m_intent->m_arg == static_cast<u32>(tools[index]));
                }

                state.m_tool = tools[index];
                std::ignore = frame();
                PPR_TEST_ASSERT(rail->Size.x == original_size.x and rail->Size.y == original_size.y);
                PPR_TEST_ASSERT(not rail->ScrollbarY and rail->ScrollMax.y == 0.0f and rail->Scroll.y == 0.0f);
            }

            if (extent.x == 640.0f) {
                // Keep the particle panel open as the rail gains its labels.
                io.DisplaySize = {1280.0f, 720.0f};
                const auto expanded = frame();
                const auto &chrome = expanded.m_tool_chrome;
                PPR_TEST_ASSERT(chrome[0].m_max.x > original_size.x);
                PPR_TEST_ASSERT(chrome[1].m_min.x >= chrome[0].m_max.x);

                ImGui::SetWindowPos("Tool context###colony_summary", {510.0f, 120.0f});
                const auto moved = frame();
                PPR_TEST_ASSERT(moved.m_tool_chrome[1].m_min.x == 510.0f);
                PPR_TEST_ASSERT(moved.m_tool_chrome[1].m_min.y == 120.0f);
            }
        }
    };

    PPR_UNIT_TEST (particle_tool_controls_select_and_edit_independent_settings_while_paused) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        ImGui::SetCurrentContext(context);
        auto &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DeltaTime = 1.0f / 60.0f;
        io.DisplaySize = ImVec2{1280.0f, 720.0f};
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.Fonts->AddFontDefault();
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        colony::ColonyPresentation snapshot{.m_speed = 1u, .m_paused = true};
        const std::array materials{
            colony::ToolMaterialChoice{"ppr.test:water", "Water"}, colony::ToolMaterialChoice{"ppr.test:sand", "Sand"}};
        const colony::ColonyUiView view{.m_tool_materials = materials, .m_colony = &snapshot};
        colony::ColonyUiState state{};
        state.m_colony_open = false;
        state.m_tools.m_spawn_material = "ppr.test:water";
        const auto frame = [&]() {
            ImGui::NewFrame();
            const auto result = colony::drawColonyUi(view, {}, {}, state);
            ImGui::Render();
            return result;
        };

        const auto item_center = [&](ImGuiWindow *const window, const ImGuiID id) {
            PPR_TEST_ASSERT(window != nullptr);
            io.AddMousePosEvent(-100.0f, -100.0f);
            std::ignore = frame();
            ImGui::FocusWindow(window);
            ImGui::SetNavCursorVisible(true);
            ImGui::SetNavID(id, ImGuiNavLayer_Main, 0u, ImRect{});
            std::ignore = frame();

            const ImRect rect = window->NavRectRel[ImGuiNavLayer_Main];
            PPR_TEST_ASSERT(rect.GetWidth() > 0.0f and rect.GetHeight() > 0.0f);
            return ImGui::WindowRectRelToAbs(window, rect).GetCenter();
        };

        const auto click = [&](const ImVec2 position) {
            io.AddMousePosEvent(position.x, position.y);
            std::ignore = frame();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            std::ignore = frame();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            return frame();
        };

        const auto edit_number = [&](ImGuiWindow *const window, const char *const label, const char *const text) {
            const auto id = window->GetID(label);
            const auto position = item_center(window, id);
            io.AddKeyEvent(ImGuiMod_Ctrl, true);
            std::ignore = click(position);
            io.AddKeyEvent(ImGuiMod_Ctrl, false);
            std::ignore = frame();
            PPR_TEST_ASSERT(context->ActiveId == id);

            io.AddKeyEvent(ImGuiMod_Ctrl, true);
            io.AddKeyEvent(ImGuiKey_A, true);
            std::ignore = frame();
            io.AddKeyEvent(ImGuiKey_A, false);
            io.AddKeyEvent(ImGuiMod_Ctrl, false);
            std::ignore = frame();

            io.AddInputCharactersUTF8(text);
            std::ignore = frame();
            io.AddKeyEvent(ImGuiKey_Enter, true);
            std::ignore = frame();
            io.AddKeyEvent(ImGuiKey_Enter, false);
            std::ignore = frame();
        };

        std::ignore = frame();
        std::ignore = frame();
        auto *const rail = ImGui::FindWindowByName("##tool_rail");
        PPR_TEST_ASSERT(rail != nullptr);
        for (const auto tool:
            {colony::EColonyTool::push, colony::EColonyTool::pull, colony::EColonyTool::spawn,
                colony::EColonyTool::destroy}) {
            const auto label = std::format("###tool{}", static_cast<u32>(tool));
            const auto result = click(item_center(rail, rail->GetID(label.c_str())));
            PPR_TEST_ASSERT(result.m_intent and result.m_intent->m_kind == colony::EColonyIntent::select_tool);
            PPR_TEST_ASSERT(result.m_intent->m_arg == static_cast<u32>(tool));
            PPR_TEST_ASSERT(state.m_tool == colony::EColonyTool::none);
        }

        // Pressing the already-selected tool emits the no-tool target.
        state.m_tool = colony::EColonyTool::push;
        std::ignore = frame();
        const auto deselect = click(item_center(
            rail, rail->GetID(std::format("###tool{}", static_cast<u32>(colony::EColonyTool::push)).c_str())));
        PPR_TEST_ASSERT(deselect.m_intent and deselect.m_intent->m_kind == colony::EColonyIntent::select_tool);
        PPR_TEST_ASSERT(deselect.m_intent->m_arg == static_cast<u32>(colony::EColonyTool::none));
        std::ignore = frame();
        std::ignore = frame();
        auto *const panel = ImGui::FindWindowByName("Tool context###colony_summary");
        PPR_TEST_ASSERT(panel != nullptr and panel->Active);
        edit_number(panel, "Radius (m)", "3.5");
        edit_number(panel, "Strength (m/s²)", "125");
        PPR_TEST_ASSERT(state.m_tools.m_radius_m == 3.5 and state.m_tools.m_acceleration_m_s2 == 125.0);

        state.m_tool = colony::EColonyTool::pull;
        std::ignore = frame();
        PPR_TEST_ASSERT(panel->Active and not state.m_colony_open);
        PPR_TEST_ASSERT(state.m_tools.m_radius_m == 3.5 and state.m_tools.m_acceleration_m_s2 == 125.0);

        state.m_tool = colony::EColonyTool::spawn;
        std::ignore = frame();
        std::ignore = frame();
        edit_number(panel, "Maximum particles", "17");
        PPR_TEST_ASSERT(state.m_tools.m_spawn_count == 17u);

        std::ignore = click(item_center(panel, panel->GetID("Material")));
        PPR_TEST_ASSERT(not context->OpenPopupStack.empty());
        auto *const popup = context->OpenPopupStack.back().Window;
        PPR_TEST_ASSERT(popup != nullptr);
        std::ignore = click(item_center(popup, popup->GetID("Sand")));
        PPR_TEST_ASSERT(state.m_tools.m_spawn_material == "ppr.test:sand");

        state.m_tool = colony::EColonyTool::destroy;
        std::ignore = frame();
        PPR_TEST_ASSERT(panel->Active and snapshot.m_paused);
        PPR_TEST_ASSERT(state.m_tools.m_radius_m == 3.5 and state.m_tools.m_acceleration_m_s2 == 125.0);
        PPR_TEST_ASSERT(state.m_tools.m_spawn_count == 17u and state.m_tools.m_spawn_material == "ppr.test:sand");
        PPR_TEST_ASSERT(not colony::validateToolSettings(state.m_tools));
    };

    // ------------------------------------------------------------------
    // native authoring workspace interaction
    // ------------------------------------------------------------------

    struct WorkspaceFixture {
        colony::ContentSourceSet m_source{};
        std::optional<asset::PackSet> m_index{};
        colony::WorldgenPanelState m_state{};
        u64 m_revision{1u};
        bool m_has_game{}, m_can_start_game{true};
        bool m_busy{}, m_publishing{}, m_closing{}, m_starting{};

        explicit WorkspaceFixture(const bool numeric) {
            const auto root = std::filesystem::current_path();
            std::string manifest{R"(schema_version = 1
pack_id = "ppr.ui"
[assets.first]
kind = "sim.material"
descriptor = "first.toml"
[assets.second]
kind = "sim.biome"
descriptor = "second.toml"
)"};
            if (numeric) {
                manifest.replace(manifest.find("sim.material"), std::string_view{"sim.material"}.size(), "sim.element");
            }

            m_source.m_packs.push_back({root, {root / "ui.pack.toml", manifest}});
            config::Diagnostics diagnostics;
            auto index = asset::PackSet::index(m_source.m_packs, colony::kContentAssetKinds, diagnostics);
            PPR_TEST_ASSERT(index.has_value());
            m_index.emplace(std::move(*index));

            for (const auto &entry: m_index->assets()) {
                const std::string bytes = entry.m_name.m_local == "first" ? numeric ? R"(schema_version = 1
density = 2000.0
)"
                                                                                    : R"(schema_version = 1
[appearance]
display_name = "Before"
)"
                                                                          : R"(schema_version = 1
)";
                m_source.m_descriptors.push_back({entry.m_descriptor, bytes});
            }

            m_state.m_selected_category = numeric ? "elements" : "materials";
            m_state.m_selected_key = "ppr.ui:first";
            m_state.m_focus_property = numeric ? "density" : "appearance.display_name";
            const char *const search = numeric ? "density" : "display_name";
            std::snprintf(m_state.m_property_search.data(), m_state.m_property_search.size(), "%s", search);
            m_state.m_browser.m_show_sort_headers = false;
            const auto first = std::ranges::find_if(
                m_index->assets(), [](const auto &entry) { return entry.m_name.m_local == "first"; });
            PPR_TEST_ASSERT(first != m_index->assets().end());
            m_state.m_selected_asset = first->m_key;
            m_state.m_browser.m_active_key = first->m_key;
        }

        Array<colony::WorkshopIntent> frame() {
            ImGui::NewFrame();
            auto intents = colony::drawWorldgenPanel(
                m_state, {.m_source = &m_source,
                             .m_revision = m_revision,
                             .m_validated_revision = m_revision,
                             .m_index = &*m_index,
                             .m_busy = m_busy,
                             .m_publishing = m_publishing,
                             .m_closing = m_closing,
                             .m_has_game = m_has_game,
                             .m_starting = m_starting,
                             .m_can_start_game = m_can_start_game});
            ImGui::Render();
            return intents;
        }

        void addWorldChoices(const std::string_view first, const std::string_view second) {
            m_source.m_packs.front().m_manifest.m_bytes += R"(
[assets.world_a]
kind = "sim.world"
descriptor = "world_a.toml"
[assets.world_b]
kind = "sim.world"
descriptor = "world_b.toml"
)";
            config::Diagnostics diagnostics;
            auto index = asset::PackSet::index(m_source.m_packs, colony::kContentAssetKinds, diagnostics);
            PPR_TEST_ASSERT(index.has_value());
            m_index.emplace(std::move(*index));

            for (const auto &entry: m_index->assets()) {
                if (entry.m_name.m_local != "world_a" and entry.m_name.m_local != "world_b") {
                    continue;
                }

                const auto bytes = std::format(
                    R"(schema_version = 1
[profile.biomes.sample]
biome = "{}"
)",
                    entry.m_name.m_local == "world_a" ? first : second);
                m_source.m_descriptors.push_back({entry.m_descriptor, bytes});
            }

            std::snprintf(m_state.m_profile.data(), m_state.m_profile.size(), "%s", "ppr.ui:world_a");
            std::snprintf(
                m_state.m_biome.data(), m_state.m_biome.size(), "%.*s", static_cast<int>(first.size()), first.data());
        }
    };

    ImGuiWindow *workspaceChild(ImGuiContext &context, const char *const name) {
        for (auto *const window: context.Windows) {
            if (window->Active and std::string_view{window->Name}.find(name) != std::string_view::npos) {
                return window;
            }
        }

        PPR_TEST_ASSERT(false);
        return nullptr;
    }

    PPR_UNIT_TEST (workspace_map_size_selects_each_extent_clamps_crop_and_disables_during_owned_work) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        auto &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2{1280.0f, 720.0f};
        io.DeltaTime = 1.0f / 60.0f;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        WorkspaceFixture fixture{false};
        PPR_TEST_ASSERT(fixture.m_state.m_world_edge == 1024u);
        std::ignore = fixture.frame();
        std::ignore = fixture.frame();
        auto *const settings = workspaceChild(*context, "Preview settings");
        const auto item_center = [&](ImGuiWindow *const window, const ImGuiID id) {
            io.AddMousePosEvent(-100.0f, -100.0f);
            std::ignore = fixture.frame();
            ImGui::FocusWindow(window);
            ImGui::SetNavCursorVisible(true);
            ImGui::SetNavID(id, ImGuiNavLayer_Main, 0u, ImRect{});
            std::ignore = fixture.frame();
            const auto rect = window->NavRectRel[ImGuiNavLayer_Main];
            PPR_TEST_ASSERT(rect.GetWidth() > 0.0f and rect.GetHeight() > 0.0f);
            return ImGui::WindowRectRelToAbs(window, rect).GetCenter();
        };

        const auto click = [&](const ImVec2 position) {
            io.AddMousePosEvent(position.x, position.y);
            std::ignore = fixture.frame();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            std::ignore = fixture.frame();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            return fixture.frame();
        };

        for (const u32 edge: {4096u, 1024u, 2048u}) {
            fixture.m_state.m_origin[0u] = static_cast<int>(
                fixture.m_state.m_world_edge - colony::kWorldgenPreviewEdge);
            fixture.m_state.m_origin[1u] = fixture.m_state.m_origin[0u];
            const int old_origin = fixture.m_state.m_origin[0u];
            std::ignore = click(item_center(settings, settings->GetID("Map size (fine cells)")));
            PPR_TEST_ASSERT(not context->OpenPopupStack.empty());
            auto *const popup = context->OpenPopupStack.back().Window;
            PPR_TEST_ASSERT(popup != nullptr and popup->Active);
            const int choice_index = edge == 1024u ? 0 : edge == 2048u ? 1 : 2;
            const auto label = std::array<const char *, 3u>{
                "1024", "2048 (preview only)", "4096 (preview only)"}[static_cast<std::size_t>(choice_index)];
            const ImGuiID row_id = ImHashStr(label, 0u, popup->GetID(choice_index));
            const auto selected = click(item_center(popup, row_id));
            PPR_TEST_ASSERT(fixture.m_state.m_world_edge == edge);
            PPR_TEST_ASSERT(std::ranges::count_if(selected, [](const auto &intent) {
                return intent.m_kind == colony::EWorkshopIntent::preview_settings_changed;
            }) == 1);
            const int expected_origin = std::min(old_origin, static_cast<int>(edge - colony::kWorldgenPreviewEdge));
            PPR_TEST_ASSERT(fixture.m_state.m_origin[0u] == expected_origin);
            PPR_TEST_ASSERT(fixture.m_state.m_origin[1u] == expected_origin);
        }

        const auto position = item_center(settings, settings->GetID("Map size (fine cells)"));
        for (bool *const owned: {&fixture.m_busy, &fixture.m_publishing, &fixture.m_closing, &fixture.m_starting}) {
            *owned = true;
            const auto unchanged = click(position);
            PPR_TEST_ASSERT(context->OpenPopupStack.empty() and fixture.m_state.m_world_edge == 2048u);
            PPR_TEST_ASSERT(std::ranges::none_of(unchanged, [](const auto &intent) {
                return intent.m_kind == colony::EWorkshopIntent::preview_settings_changed;
            }));

            *owned = false;
            std::ignore = fixture.frame();
        }
    };

    PPR_UNIT_TEST (workspace_tile_navigation_commits_old_text_and_numeric_edits) {
        for (const u32 mode: {0u, 1u, 2u}) {
            const bool numeric = mode != 0u;
            const bool narrow = mode == 2u;
            ImGuiContext *const context = ImGui::CreateContext();
            PPR_DEFER {
                ImGui::DestroyContext(context);
            };
            auto &io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.DisplaySize = ImVec2{narrow ? 640.0f : 1280.0f, 720.0f};
            io.DeltaTime = 1.0f / 60.0f;
            io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
            unsigned char *pixels{};
            int width{}, height{};
            io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

            WorkspaceFixture fixture{numeric};
            fixture.m_state.m_show_properties = narrow;
            std::ignore = fixture.frame();
            std::ignore = fixture.frame();
            ImGuiWindow *const properties = workspaceChild(*context, "/Properties_");
            ImGuiID seed = properties->GetID("Property tree");
            if (not numeric) {
                seed = ImHashStr("appearance", 0u, seed);
                seed = ImHashStr("appearance", 0u, seed);
            }

            seed = ImHashStr(numeric ? "density" : "appearance.display_name", 0u, seed);
            const ImGuiID value_id = ImHashStr("##value", 0u, seed);
            ImGui::FocusWindow(properties);
            ImGui::SetNavID(value_id, ImGuiNavLayer_Main, 0u, ImRect{});
            std::ignore = fixture.frame();
            const auto rect = properties->NavRectRel[ImGuiNavLayer_Main];
            PPR_TEST_ASSERT(rect.GetWidth() > 0.0f and rect.GetHeight() > 0.0f);

            const ImVec2 field = ImGui::WindowRectRelToAbs(properties, rect).GetCenter();
            io.AddMousePosEvent(field.x, field.y);
            io.AddKeyEvent(ImGuiMod_Ctrl, numeric);
            std::ignore = fixture.frame();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            std::ignore = fixture.frame();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            std::ignore = fixture.frame();

            io.AddKeyEvent(ImGuiMod_Ctrl, false);
            std::ignore = fixture.frame();
            PPR_TEST_ASSERT(context->ActiveId == value_id);

            io.AddKeyEvent(ImGuiMod_Ctrl, true);
            io.AddKeyEvent(ImGuiKey_A, true);
            std::ignore = fixture.frame();
            io.AddKeyEvent(ImGuiKey_A, false);
            io.AddKeyEvent(ImGuiMod_Ctrl, false);
            std::ignore = fixture.frame();
            if (not context->InputEventsQueue.empty()) {
                const auto diagnostic = std::format(
                    "Before typing: mode={}, pending events={}", mode, context->InputEventsQueue.Size);
                _.log(diagnostic.c_str());
            }

            PPR_TEST_ASSERT(context->InputEventsQueue.empty());

            io.AddInputCharactersUTF8(numeric ? "2150" : "After");
            std::ignore = fixture.frame();
            if (numeric) {
                auto *const input = ImGui::GetInputTextState(value_id);
                PPR_TEST_ASSERT(context->ActiveId == value_id and input != nullptr);
                if (std::string_view{input->GetText()} != "2150") {
                    const auto diagnostic = std::format(
                        "Numeric input: mode={}, text='{}', pending events={}", mode, input->GetText(),
                        context->InputEventsQueue.Size);
                    _.log(diagnostic.c_str());
                }

                PPR_TEST_ASSERT(std::string_view{input->GetText()} == "2150");
            } else {
                PPR_TEST_ASSERT(fixture.m_state.m_edit_key == "appearance.display_name");
                PPR_TEST_ASSERT(std::string_view{fixture.m_state.m_text_edit.data()} == "After");
            }

            Array<colony::WorkshopIntent> navigation_intents{};
            if (narrow) {
                ImGuiTabBar *bar{};
                ImGuiTabItem *assets_tab{};
                for (int index = 0; index < context->TabBars.GetMapSize(); ++index) {
                    auto *const candidate = context->TabBars.TryGetMapData(index);
                    if (candidate == nullptr) {
                        continue;
                    }

                    for (auto &tab: candidate->Tabs) {
                        if (std::string_view{ImGui::TabBarGetTabName(candidate, &tab)} == "Assets") {
                            bar = candidate;
                            assets_tab = &tab;
                        }
                    }
                }

                PPR_TEST_ASSERT(bar != nullptr and assets_tab != nullptr);
                const ImVec2 position{
                    bar->BarRect.Min.x + assets_tab->Offset - bar->ScrollingAnim + assets_tab->Width * 0.5f,
                    (bar->BarRect.Min.y + bar->BarRect.Max.y) * 0.5f};
                io.AddMousePosEvent(position.x, position.y);
                std::ignore = fixture.frame();
                io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
                navigation_intents = fixture.frame();
                io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
                auto released = fixture.frame();
                navigation_intents.insert(navigation_intents.end(), released.begin(), released.end());
                PPR_TEST_ASSERT(fixture.m_state.m_selected_key == "ppr.ui:first");
            }

            ImGuiWindow *const grid = workspaceChild(*context, "/Assets_");
            const auto assets = fixture.m_index->assets();
            const auto target = std::ranges::find_if(
                assets, [](const auto &entry) { return entry.m_name.m_local == "second"; });
            PPR_TEST_ASSERT(target != assets.end());
            const auto catalog_index = static_cast<std::size_t>(target - assets.begin());
            const auto visible = std::ranges::find(fixture.m_state.m_browser.m_visible, catalog_index);
            PPR_TEST_ASSERT(visible != fixture.m_state.m_browser.m_visible.end());
            const auto position = static_cast<std::size_t>(visible - fixture.m_state.m_browser.m_visible.begin());
            const auto &layout = fixture.m_state.m_browser.m_layout;
            const auto columns = static_cast<std::size_t>(layout.m_column_count);
            const ImVec2 tile{
                grid->DC.CursorStartPos.x +
                    layout.m_outer_padding +
                    static_cast<float>(position % columns) * layout.m_item_step +
                    layout.m_item_size * 0.5f,
                grid->DC.CursorStartPos.y +
                    layout.m_outer_padding +
                    static_cast<float>(position / columns) * layout.m_item_step +
                    layout.m_item_size * 0.5f};
            io.AddMousePosEvent(tile.x, tile.y);
            std::ignore = fixture.frame();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            auto intents = fixture.frame();
            intents.insert(intents.end(), navigation_intents.begin(), navigation_intents.end());

            const auto edit = std::ranges::find_if(
                intents, [](const auto &intent) { return intent.m_kind == colony::EWorkshopIntent::edit_definition; });
            PPR_TEST_ASSERT(edit != intents.end());
            PPR_TEST_ASSERT(std::ranges::count_if(intents, [](const auto &intent) {
                return intent.m_kind == colony::EWorkshopIntent::edit_definition;
            }) == 1);
            PPR_TEST_ASSERT(edit->m_key == "ppr.ui:first");
            PPR_TEST_ASSERT(edit->m_property == (numeric ? "density" : "appearance.display_name"));
            if (numeric) {
                PPR_TEST_ASSERT(edit->m_value.m_floating == 2150.0);
            } else {
                PPR_TEST_ASSERT(edit->m_value.m_text == "After");
            }

            PPR_TEST_ASSERT(fixture.m_state.m_selected_key == "ppr.ui:second");
            PPR_TEST_ASSERT(fixture.m_state.m_selected_asset == target->m_key);
            PPR_TEST_ASSERT(ImGui::FindWindowByName("Asset Browser") == nullptr);

            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            std::ignore = fixture.frame();
            PPR_TEST_ASSERT(std::ranges::none_of(fixture.frame(), [](const auto &intent) {
                return intent.m_kind == colony::EWorkshopIntent::edit_definition;
            }));
        }
    };

    PPR_UNIT_TEST (workshop_start_is_withheld_for_unsupported_rendered_extents) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        auto &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2{1280.0f, 720.0f};
        io.DeltaTime = 1.0f / 60.0f;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        WorkspaceFixture fixture{false};
        std::ignore = fixture.frame();
        std::ignore = fixture.frame();

        const auto click = [&](const char *const identity) {
            ImGuiWindow *const window = ImGui::FindWindowByName("Authoring Workspace###Worldgen Workshop");
            PPR_TEST_ASSERT(window != nullptr);
            ImGui::FocusWindow(window);
            ImGui::SetNavID(window->GetID(identity), ImGuiNavLayer_Main, 0u, ImRect{});
            std::ignore = fixture.frame();
            const auto rect = window->NavRectRel[ImGuiNavLayer_Main];
            PPR_TEST_ASSERT(rect.GetWidth() > 0.0f and rect.GetHeight() > 0.0f);
            const ImVec2 position = ImGui::WindowRectRelToAbs(window, rect).GetCenter();
            io.AddMousePosEvent(position.x, position.y);
            std::ignore = fixture.frame();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            std::ignore = fixture.frame();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            return fixture.frame();
        };

        for (const u32 edge: {2048u, 4096u}) {
            fixture.m_state.m_world_edge = edge;
            std::ignore = fixture.frame();
            const auto withheld = click("###workshop_game");
            PPR_TEST_ASSERT(std::ranges::none_of(withheld, [](const auto &intent) {
                return intent.m_kind == colony::EWorkshopIntent::start_game;
            }));
        }

        fixture.m_state.m_world_edge = 1024u;
        std::ignore = fixture.frame();
        const auto allowed = click("###workshop_game");
        PPR_TEST_ASSERT(std::ranges::any_of(allowed, [](const auto &intent) {
            return intent.m_kind == colony::EWorkshopIntent::start_game;
        }));
    };

    PPR_UNIT_TEST (workspace_identity_survives_filter_revision_and_native_game_actions_are_distinct) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        auto &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2{1280.0f, 720.0f};
        io.DeltaTime = 1.0f / 60.0f;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        WorkspaceFixture fixture{false};
        fixture.m_state.m_world_edge = 1024u;
        std::ignore = fixture.frame();
        std::ignore = fixture.frame();
        const auto selected = fixture.m_state.m_selected_asset;

        fixture.m_source.m_packs.front().m_manifest.m_bytes += R"(
[assets.earlier]
kind = "sim.material"
descriptor = "earlier.toml"
)";
        config::Diagnostics diagnostics;
        auto reordered = asset::PackSet::index(fixture.m_source.m_packs, colony::kContentAssetKinds, diagnostics);
        PPR_TEST_ASSERT(reordered.has_value());
        fixture.m_index.emplace(std::move(*reordered));

        std::snprintf(
            fixture.m_state.m_browser.m_search.data(), fixture.m_state.m_browser.m_search.size(), "%s",
            "no matching asset");
        ++fixture.m_revision;
        std::ignore = fixture.frame();
        PPR_TEST_ASSERT(fixture.m_state.m_browser.m_visible.empty());
        PPR_TEST_ASSERT(
            fixture.m_state.m_selected_asset == selected and fixture.m_state.m_selected_key == "ppr.ui:first");

        const auto click = [&](const char *const identity) {
            ImGuiWindow *const window = ImGui::FindWindowByName("Authoring Workspace###Worldgen Workshop");
            PPR_TEST_ASSERT(window != nullptr);
            ImGui::FocusWindow(window);
            ImGui::SetNavID(window->GetID(identity), ImGuiNavLayer_Main, 0u, ImRect{});
            std::ignore = fixture.frame();
            const auto rect = window->NavRectRel[ImGuiNavLayer_Main];
            PPR_TEST_ASSERT(rect.GetWidth() > 0.0f and rect.GetHeight() > 0.0f);


            const ImVec2 position = ImGui::WindowRectRelToAbs(window, rect).GetCenter();
            io.AddMousePosEvent(position.x, position.y);
            std::ignore = fixture.frame();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            std::ignore = fixture.frame();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            return fixture.frame();
        };

        const auto start = click("###workshop_game");
        PPR_TEST_ASSERT(std::ranges::any_of(start, [](const auto &intent) {
            return intent.m_kind == colony::EWorkshopIntent::start_game;
        }));

        fixture.m_has_game = true;
        fixture.m_can_start_game = false;
        const auto blocked = click("###workshop_new_game");
        PPR_TEST_ASSERT(std::ranges::none_of(blocked, [](const auto &intent) {
            return intent.m_kind == colony::EWorkshopIntent::start_game;
        }));

        const auto resume = click("###workshop_game");
        PPR_TEST_ASSERT(std::ranges::any_of(resume, [](const auto &intent) {
            return intent.m_kind == colony::EWorkshopIntent::return_to_game;
        }));
        PPR_TEST_ASSERT(std::ranges::none_of(resume, [](const auto &intent) {
            return intent.m_kind == colony::EWorkshopIntent::close;
        }));

        fixture.m_can_start_game = true;
        const auto replacement = click("###workshop_new_game");
        PPR_TEST_ASSERT(std::ranges::any_of(replacement, [](const auto &intent) {
            return intent.m_kind == colony::EWorkshopIntent::start_game;
        }));

        const auto quit = click("###workshop_quit");
        PPR_TEST_ASSERT(std::ranges::any_of(quit, [](const auto &intent) {
            return intent.m_kind == colony::EWorkshopIntent::close;
        }));
        PPR_TEST_ASSERT(fixture.m_state.m_selected_asset == selected);
    };

    PPR_UNIT_TEST (workspace_preview_choices_follow_current_draft_profile_and_replacement_source) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        auto &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2{1280.0f, 720.0f};
        io.DeltaTime = 1.0f / 60.0f;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        const auto canPreview = [&](WorkspaceFixture &fixture, const bool expected = true) {
            std::ignore = fixture.frame();
            std::ignore = fixture.frame();
            auto *const window = ImGui::FindWindowByName("Authoring Workspace###Worldgen Workshop");
            PPR_TEST_ASSERT(window != nullptr);
            ImGui::FocusWindow(window);
            ImGui::SetNavID(window->GetID("Prepare preview"), ImGuiNavLayer_Main, 0u, ImRect{});
            ImGui::SetNavCursorVisible(true);
            std::ignore = fixture.frame();
            PPR_TEST_ASSERT(context->NavId == window->GetID("Prepare preview"));
            PPR_TEST_ASSERT(context->NavWindow == window and context->NavCursorVisible);

            io.AddKeyEvent(ImGuiKey_Enter, true);
            const auto intents = fixture.frame();
            io.AddKeyEvent(ImGuiKey_Enter, false);
            std::ignore = fixture.frame();

            const bool actual = std::ranges::count_if(intents, [](const auto &intent) {
                return intent.m_kind == colony::EWorkshopIntent::preview;
            }) == 1;
            if (actual != expected) {
                const auto diagnostic = std::format(
                    "Preview gate expected={} actual={} profile={} biome={} revision={} worlds={} nav={} active={} navflags={}",
                    expected, actual, fixture.m_state.m_profile.data(), fixture.m_state.m_biome.data(),
                    fixture.m_revision, fixture.m_state.m_record_keys[4u].size(), context->NavId, context->ActiveId,
                    static_cast<int>(context->NavIdItemFlags));
                _.log(diagnostic.c_str());
            }

            return actual;
        };

        WorkspaceFixture fixture{false};
        fixture.addWorldChoices("first_biome", "second_biome");
        PPR_TEST_ASSERT(canPreview(fixture));
        PPR_TEST_ASSERT(canPreview(fixture));

        auto source = std::ranges::find_if(fixture.m_source.m_descriptors, [](const auto &entry) {
            return entry.m_path.filename() == "world_a.toml";
        });
        PPR_TEST_ASSERT(source != fixture.m_source.m_descriptors.end());
        const auto original = source->m_bytes;
        source->m_bytes.replace(
            source->m_bytes.find("first_biome"), std::string_view{"first_biome"}.size(), "edited_biome");
        ++fixture.m_revision;
        PPR_TEST_ASSERT(not canPreview(fixture, false));

        std::snprintf(fixture.m_state.m_biome.data(), fixture.m_state.m_biome.size(), "%s", "edited_biome");
        PPR_TEST_ASSERT(canPreview(fixture));

        source->m_bytes = original;
        ++fixture.m_revision;
        std::snprintf(fixture.m_state.m_biome.data(), fixture.m_state.m_biome.size(), "%s", "first_biome");
        PPR_TEST_ASSERT(canPreview(fixture));

        std::snprintf(fixture.m_state.m_profile.data(), fixture.m_state.m_profile.size(), "%s", "ppr.ui:world_b");
        PPR_TEST_ASSERT(not canPreview(fixture, false));
        std::snprintf(fixture.m_state.m_biome.data(), fixture.m_state.m_biome.size(), "%s", "second_biome");
        PPR_TEST_ASSERT(canPreview(fixture));

        std::snprintf(fixture.m_state.m_profile.data(), fixture.m_state.m_profile.size(), "%s", "ppr.ui:missing");
        PPR_TEST_ASSERT(not canPreview(fixture, false));
        PPR_TEST_ASSERT(not canPreview(fixture, false));

        std::snprintf(fixture.m_state.m_profile.data(), fixture.m_state.m_profile.size(), "%s", "ppr.ui:world_a");
        std::snprintf(fixture.m_state.m_biome.data(), fixture.m_state.m_biome.size(), "%s", "first_biome");
        source->m_bytes = "broken = [";
        ++fixture.m_revision;
        PPR_TEST_ASSERT(not canPreview(fixture, false));

        source->m_bytes = original;
        ++fixture.m_revision;
        PPR_TEST_ASSERT(canPreview(fixture));

        WorkspaceFixture replacement{false};
        replacement.addWorldChoices("replacement_biome", "second_biome");
        replacement.m_revision = fixture.m_revision;
        replacement.m_state = std::move(fixture.m_state);
        PPR_TEST_ASSERT(not canPreview(replacement, false));

        std::snprintf(
            replacement.m_state.m_biome.data(), replacement.m_state.m_biome.size(), "%s", "replacement_biome");
        PPR_TEST_ASSERT(canPreview(replacement));
    };

    // ------------------------------------------------------------------
    // synchronous snapshot and expected absence
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (snapshot_distinguishes_absence_unresident_vacuum_and_material) {
        colony::ColonyDriver driver{};
        colony::ColonyPresentation snapshot{};
        ui::captureColonyPresentation(snapshot, driver, std::nullopt, std::nullopt);
        PPR_TEST_ASSERT(not snapshot.m_has_hover and not snapshot.m_has_inspected);
        PPR_TEST_ASSERT(not snapshot.m_world.m_available and snapshot.m_agents.empty());

        const sim::GlobalCellPos target{17u, 21u};
        ui::captureColonyPresentation(snapshot, driver, target, target);
        PPR_TEST_ASSERT(snapshot.m_has_hover and snapshot.m_has_inspected);
        PPR_TEST_ASSERT(snapshot.m_inspected.m_presence == colony::ECellPresence::unresident);
        PPR_TEST_ASSERT(not snapshot.m_inspected.m_particle and not snapshot.m_inspected.m_nearest);

        PPR_TEST_ASSERT(not driver.grid().setCell(target, {0u, 293.0f}));
        ui::captureColonyPresentation(snapshot, driver, target, target);
        PPR_TEST_ASSERT(snapshot.m_inspected.m_presence == colony::ECellPresence::vacuum);

        PPR_TEST_ASSERT(not driver.grid().setCell(target, {1u, 305.0f}));
        ui::captureColonyPresentation(snapshot, driver, target, target);
        PPR_TEST_ASSERT(snapshot.m_inspected.m_presence == colony::ECellPresence::material);
        PPR_TEST_ASSERT(snapshot.m_inspected.m_material == "Rock");
        PPR_TEST_ASSERT(snapshot.m_inspected.m_temperature_k == 305.0f);

        PPR_TEST_ASSERT(not driver.grid().setCell(target, {2u, 220.0f}));
        PPR_TEST_ASSERT(snapshot.m_inspected.m_material == "Rock" and snapshot.m_inspected.m_temperature_k == 305.0f);

        ui::captureColonyPresentation(snapshot, driver, std::nullopt, std::nullopt);
        PPR_TEST_ASSERT(not snapshot.m_has_hover and not snapshot.m_has_inspected);
    };

    // ------------------------------------------------------------------
    // modal action contracts
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (world_actions_close_during_activation_publication_and_shutdown) {
        ui::WorldProgressView view{.m_open = true};
        PPR_TEST_ASSERT(ui::worldActionAvailable(view, ui::EWorldAction::cancel));
        PPR_TEST_ASSERT(not ui::worldActionAvailable(view, ui::EWorldAction::retry));

        view.m_activation_pending = true;
        PPR_TEST_ASSERT(not ui::worldActionAvailable(view, ui::EWorldAction::cancel));
        view.m_activation_pending = false;
        view.m_published = true;
        PPR_TEST_ASSERT(not ui::worldActionAvailable(view, ui::EWorldAction::cancel));

        view.m_published = false;
        view.m_terminal = true;
        PPR_TEST_ASSERT(ui::worldActionAvailable(view, ui::EWorldAction::retry));
        PPR_TEST_ASSERT(ui::worldActionAvailable(view, ui::EWorldAction::quit));
        PPR_TEST_ASSERT(not ui::worldActionAvailable(view, ui::EWorldAction::cancel));

        view.m_closing = true;
        PPR_TEST_ASSERT(not ui::worldActionAvailable(view, ui::EWorldAction::retry));
        PPR_TEST_ASSERT(not ui::worldActionAvailable(view, ui::EWorldAction::quit));
    };

    PPR_UNIT_TEST (unsaved_edits_allow_cancel_while_a_save_settles) {
        ui::UnsavedEditsView view{.m_open = true};
        PPR_TEST_ASSERT(ui::unsavedActionAvailable(view, ui::EUnsavedAction::save));
        PPR_TEST_ASSERT(ui::unsavedActionAvailable(view, ui::EUnsavedAction::discard));

        view.m_saving = true;
        PPR_TEST_ASSERT(not ui::unsavedActionAvailable(view, ui::EUnsavedAction::save));
        PPR_TEST_ASSERT(not ui::unsavedActionAvailable(view, ui::EUnsavedAction::discard));
        PPR_TEST_ASSERT(ui::unsavedActionAvailable(view, ui::EUnsavedAction::cancel));

        view.m_open = false;
        PPR_TEST_ASSERT(not ui::unsavedActionAvailable(view, ui::EUnsavedAction::cancel));
    };

    PPR_UNIT_TEST (lighting_post_draft_validates_and_resets) {
        using pP::config::Resolved;

        const Resolved<game::WorldLightDisplaySettings> committed_world{};
        const Resolved<game::PostDisplaySettings> committed_post{};

        // Valid sky draft: the retained hour slider produces accepted values.
        game::WorldLightDisplaySettings sky_draft{};
        sky_draft.m_sky_hour = 12;
        sky_draft.m_diagnostic = ELightingDiagnostic::probes;
        config::Diagnostics sky_diagnostics{};
        auto sky = validateWorldLightDraft(committed_world, sky_draft, sky_diagnostics);
        PPR_TEST_ASSERT(sky.has_value());
        PPR_TEST_ASSERT(sky->m_value.m_sky_hour == 12);
        PPR_TEST_ASSERT(sky->m_value.m_diagnostic == ELightingDiagnostic::probes);
        PPR_TEST_ASSERT(not sky_diagnostics.hasErrors());

        // Pixelization P1..P8 is a retained resolution control; P1 keeps the
        // full-size Hable resolve and P0/P9 are rejected drafts.
        const game::PixelDisplaySettings pixel_draft{};
        const Resolved<game::PixelDisplaySettings> committed_pixel{};
        config::Diagnostics pixel_diagnostics{};
        const auto pixel = validatePixelDraft(committed_pixel, pixel_draft, pixel_diagnostics);
        PPR_TEST_ASSERT(pixel.has_value());
        PPR_TEST_ASSERT(pixel->m_value.m_pixel_scale == 3u);
        PPR_TEST_ASSERT(not pixel_diagnostics.hasErrors());

        // Valid post draft: toggles produce accepted values.
        game::PostDisplaySettings post_draft{};
        post_draft.m_bloom = true;
        post_draft.m_exposure_ev = 3.0f;
        config::Diagnostics post_diagnostics{};
        auto post = validatePostDraft(committed_post, post_draft, post_diagnostics);
        PPR_TEST_ASSERT(post.has_value());
        PPR_TEST_ASSERT(post->m_value.m_bloom);
        PPR_TEST_ASSERT(post->m_value.m_exposure_ev == 3.0f);
        PPR_TEST_ASSERT(not post_diagnostics.hasErrors());

        // Reset restores factory defaults (the golden-dawn sky hour and
        // independent post bloom and eye adaptation on).
        const game::WorldLightDisplaySettings world_defaults{};
        PPR_TEST_ASSERT(world_defaults.m_sky_hour == 8);
        PPR_TEST_ASSERT(world_defaults.m_diagnostic == ELightingDiagnostic::off);
        const game::PixelDisplaySettings pixel_defaults{};
        PPR_TEST_ASSERT(pixel_defaults.m_pixel_scale == 3u);
        const game::PostDisplaySettings post_defaults{};
        PPR_TEST_ASSERT(post_defaults.m_auto_exposure);
        PPR_TEST_ASSERT(post_defaults.m_bloom);
        PPR_TEST_ASSERT(post_defaults.m_sharpen);
        PPR_TEST_ASSERT(post_defaults.m_sharpen_strength == 0.5f);

        // Invalid drafts are rejected with diagnostics, never silently clamped.
        game::WorldLightDisplaySettings invalid_sky = sky_draft;
        invalid_sky.m_sky_hour = 24;
        config::Diagnostics invalid_sky_diagnostics{};
        PPR_TEST_ASSERT(not validateWorldLightDraft(committed_world, invalid_sky, invalid_sky_diagnostics));
        PPR_TEST_ASSERT(invalid_sky_diagnostics.hasErrors());

        game::WorldLightDisplaySettings unknown_diagnostic = sky_draft;
        unknown_diagnostic.m_diagnostic = static_cast<ELightingDiagnostic>(42);
        config::Diagnostics unknown_diagnostic_diagnostics{};
        PPR_TEST_ASSERT(
            not validateWorldLightDraft(committed_world, unknown_diagnostic, unknown_diagnostic_diagnostics));
        PPR_TEST_ASSERT(unknown_diagnostic_diagnostics.hasErrors());

        for (const u32 scale: {0u, 9u}) {
            config::Diagnostics invalid_pixel_diagnostics{};
            const auto rejected = validatePixelDraft(
                committed_pixel, game::PixelDisplaySettings{scale}, invalid_pixel_diagnostics);
            PPR_TEST_ASSERT(not rejected.has_value());
            PPR_TEST_ASSERT(invalid_pixel_diagnostics.hasErrors());
        }

        game::PostDisplaySettings invalid_post = post_draft;
        invalid_post.m_ev_min = 4.0f;
        invalid_post.m_ev_max = -4.0f;
        config::Diagnostics invalid_post_diagnostics{};
        PPR_TEST_ASSERT(not validatePostDraft(committed_post, invalid_post, invalid_post_diagnostics));
        PPR_TEST_ASSERT(invalid_post_diagnostics.hasErrors());

        // The sharpen strength is a [0,1] slider domain: 1 and 0 are accepted
        // drafts, out-of-range values are configuration errors, never clamped.
        game::PostDisplaySettings boundary_post{};
        for (const float strength: {0.0f, 1.0f}) {
            boundary_post.m_sharpen_strength = strength;
            config::Diagnostics boundary_diagnostics{};
            const auto accepted = validatePostDraft(committed_post, boundary_post, boundary_diagnostics);
            PPR_TEST_ASSERT(accepted.has_value());
            PPR_TEST_ASSERT(accepted->m_value.m_sharpen_strength == strength);
            PPR_TEST_ASSERT(not boundary_diagnostics.hasErrors());
        }

        for (const float strength: {-0.01f, 1.01f}) {
            game::PostDisplaySettings out_of_range{};
            out_of_range.m_sharpen_strength = strength;
            config::Diagnostics out_of_range_diagnostics{};
            PPR_TEST_ASSERT(not validatePostDraft(committed_post, out_of_range, out_of_range_diagnostics));
            PPR_TEST_ASSERT(out_of_range_diagnostics.hasErrors());
        }
    };

    // ------------------------------------------------------------------
    // Display widget
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (performance_panel_reports_reproduction_values) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        ImGui::SetCurrentContext(context);
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DeltaTime = 1.0f / 60.0f;
        io.DisplaySize = ImVec2{1280.0f, 1800.0f};
        io.Fonts->AddFontDefault();
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        const colony::ColonyPresentation presentation{.m_speed = 1u};
        colony::ColonyUiView view{.m_colony = &presentation};
        colony::ColonyUiState state{};
        state.m_performance_open = true;

        // The counters, reproduction block and screenshot action live in the
        // Details sub-panel; the toolbar owns the screenshot button.
        ::pP::ui::PerformanceWidget performance;
        performance.setMode(::pP::ui::EPerformanceMode::details);
        view.m_performance = &performance;

        constexpr std::string_view screenshot_label{"\uf0c7 Screenshot###performance_screenshot"};
        std::optional<colony::ColonyIntent> intent;
        const auto draw = [&] {
            ImGui::NewFrame();
            ImGui::LogToBuffer();
            const auto frame = colony::drawColonyUi(view, {}, {}, state);
            const std::string text{context->LogBuffer.c_str()};
            ImGui::LogFinish();
            ImGui::Render();

            intent = frame.m_intent;
            return text;
        };

        std::ignore = draw();
        ImGui::SetWindowSize("Performance", ImVec2{900.0f, 1600.0f});

        // Without a caller-provided record the block is absent; the action
        // still renders and capture is reported unavailable while disabled.
        const std::string missing = draw();
        PPR_TEST_ASSERT(not missing.contains("world   ="));
        PPR_TEST_ASSERT(missing.contains("Screenshot"));

        CameraSnapshot camera{};
        camera.m_origin = float3{199.83f, -277.42f, -8.0f};
        camera.m_camera_mode = ECameraProjection::orthographic;
        camera.m_ortho_scale = 0.03125f;
        camera.m_viewport_size = float2{1280.0f, 800.0f};
        const ::pP::ui::ReproductionInfo reproduction{
            .m_world = "default/frontier",
            .m_seed = 42u,
            .m_camera = &camera,
            .m_edge_cells = 1024u,
            .m_cells_per_metre = 3u};
        const std::string populated_text = ::pP::ui::formatReproduction(reproduction);
        view.m_reproduction_text = populated_text;
        view.m_screenshot = ::pP::ui::EScreenshotState::ready;
        const std::string populated = draw();
        PPR_TEST_ASSERT(populated.contains("world   = default/frontier"));
        PPR_TEST_ASSERT(populated.contains("seed    = 42 (0x000000000000002a)"));
        PPR_TEST_ASSERT(populated.contains("edge    = 1024 cells @ 0.333333 m"));
        PPR_TEST_ASSERT(populated.contains("camera  = (199.830, -277.420) m"));
        PPR_TEST_ASSERT(populated.contains("zoom    = 12.500 m half-height"));
        PPR_TEST_ASSERT(not populated.contains("Saved PNG"));

        ImGuiWindow *const window = ImGui::FindWindowByName("Performance");
        PPR_TEST_ASSERT(window != nullptr);
        const ImGuiID button = ImHashStr(screenshot_label.data(), 0u, window->ID);
        ImGui::FocusWindow(window);
        ImGui::SetNavID(button, ImGuiNavLayer_Main, 0u, ImRect{});
        std::ignore = draw();
        const ImRect bounds = ImGui::WindowRectRelToAbs(window, window->NavRectRel[ImGuiNavLayer_Main]);
        PPR_TEST_ASSERT(bounds.GetWidth() > 0.0f and bounds.GetHeight() > 0.0f);
        const ImVec2 centre = bounds.GetCenter();
        PPR_TEST_ASSERT(window->InnerRect.Contains(centre));

        const auto click = [&] {
            io.AddMousePosEvent(centre.x, centre.y);
            std::ignore = draw();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            std::ignore = draw();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            return draw();
        };
        std::ignore = click();
        PPR_TEST_ASSERT(intent.has_value());
        PPR_TEST_ASSERT(intent->m_kind == colony::EColonyIntent::save_screenshot);

        view.m_screenshot = ::pP::ui::EScreenshotState::pending;
        const auto pending = click();
        PPR_TEST_ASSERT(not intent);
        PPR_TEST_ASSERT(pending.contains("Saving screenshot"));

        view.m_screenshot = ::pP::ui::EScreenshotState::failed;
        view.m_saved_screenshot_path = "/ppr/captures/ppr-2026-11-25-012345-default-frontier-s42-1.png";
        const auto failed = draw();
        PPR_TEST_ASSERT(failed.contains("Screenshot failed; see the log."));
        PPR_TEST_ASSERT(not failed.contains("Saved PNG"));

        view.m_screenshot = ::pP::ui::EScreenshotState::ready;
        const auto saved = draw();
        PPR_TEST_ASSERT(saved.contains("Saved PNG"));
        PPR_TEST_ASSERT(saved.contains(view.m_saved_screenshot_path));
    };

    [[nodiscard]] ::pP::ui::ProfileScopeSample publishedScope(
        const char *const id, const char *const label, const char *const lane, const char *const parent,
        const u32 order, const float milliseconds, const bool partitions_parent = true) noexcept {
        return {
            .m_id = id,
            .m_label = label,
            .m_lane = lane,
            .m_parent = parent,
            .m_milliseconds = milliseconds,
            .m_order = order,
            .m_partitions_parent = partitions_parent};
    }

    [[nodiscard]] ::pP::ui::ProfileFrame publishedProfile(
        const std::initializer_list<::pP::ui::ProfileScopeSample> scopes) noexcept {
        static constexpr std::array<::pP::ui::ProfileLane, 3u> lanes{
            ::pP::ui::ProfileLane{.m_id = "main", .m_label = "Main Tick", .m_order = 0u},
            ::pP::ui::ProfileLane{.m_id = "render", .m_label = "Render CPU", .m_order = 1u},
            ::pP::ui::ProfileLane{.m_id = "gpu", .m_label = "GPU A+B+C", .m_order = 2u}};
        return {.m_lanes = lanes, .m_scopes = {scopes.begin(), scopes.size()}};
    }

    PPR_UNIT_TEST (performance_panel_aggregates_published_frame_gpu_scopes) {
        ::pP::ui::PerformanceWidget performance;
        performance.observeFrameInterval(11u, 8.0f);
        performance.noteFrameExecution(11u, ::pP::ui::EFramePicture::live);
        performance.observeProfileScopes(
            11u, publishedProfile({
                     publishedScope("gpu.scene", "Scene", "gpu", "", 0u, 0.9f),
                     publishedScope("gpu.resolve", "Resolve", "gpu", "", 1u, 0.5f),
                     publishedScope("gpu.present", "Present", "gpu", "", 2u, 0.3f),
                 }));

        // A retained frame presents without executing scene or resolve work.
        performance.noteFrameExecution(12u, ::pP::ui::EFramePicture::retained);
        performance.observeFrameInterval(13u, 8.0f);
        performance.noteFrameExecution(13u, ::pP::ui::EFramePicture::live);
        performance.observeProfileScopes(
            13u, publishedProfile({
                     publishedScope("gpu.scene", "Scene", "gpu", "", 0u, 1.2f),
                     publishedScope("gpu.resolve", "Resolve", "gpu", "", 1u, 0.7f),
                     publishedScope("gpu.present", "Present", "gpu", "", 2u, 0.4f),
                 }));

        PPR_TEST_ASSERT(performance.scopeCount() == 3u);
        PPR_TEST_ASSERT(performance.laneCount() == 3u);
        PPR_TEST_ASSERT(performance.scopeValue("gpu.scene") == 1.2f);
        PPR_TEST_ASSERT(performance.scopeValue("gpu.present") == 0.4f);
        const auto scene = performance.scopeStatistics("gpu.scene");
        PPR_TEST_ASSERT(scene.m_average > 1.04f and scene.m_average < 1.06f);
        PPR_TEST_ASSERT(scene.m_minimum == 0.9f and scene.m_maximum == 1.2f);
        PPR_TEST_ASSERT(performance.framesPerSecond() > 124.0f and performance.framesPerSecond() < 126.0f);
    };

    PPR_UNIT_TEST (performance_panel_main_tick_reports_update_work_not_frame_cadence) {
        ::pP::ui::PerformanceWidget performance;
        performance.observeFrameInterval(7u, 16.0f);
        const auto publish_tick = [&] {
            performance.observeProfileScopes(
                7u, publishedProfile({
                        publishedScope("main.total", "Main Tick", "main", "", 0u, 2.0f),
                        publishedScope("main.phase.ui", "UI observation", "main", "main.total", 1u, 0.2f),
                        publishedScope("main.phase.input", "Selection/input", "main", "main.total", 2u, 0.3f),
                        publishedScope("main.phase.sim", "Sim/admit", "main", "main.total", 3u, 1.2f),
                        publishedScope("main.phase.panel", "Panel", "main", "main.total", 4u, 0.3f),
                    }));
        };
        publish_tick();
        // Re-publishing the same frame updates the history in place.
        publish_tick();

        const auto stats = performance.scopeStatistics("main.total");
        PPR_TEST_ASSERT(stats.m_average == 2.0f);
        PPR_TEST_ASSERT(performance.scopeStatistics("main.phase.sim").m_average == 1.2f);
        PPR_TEST_ASSERT(stats.m_average < performance.frameStatistics().m_average);

        performance.observeProfileScopes(
            7u, publishedProfile({
                    publishedScope("render.wait", "Wait for GPU", "render", "render.execute", 1u, 2.5f),
                }));
        PPR_TEST_ASSERT(performance.scopeValue("render.wait") == 2.5f);
    };

    PPR_UNIT_TEST (performance_panel_draws_aggregated_gpu_and_execution_history) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        ImGui::SetCurrentContext(context);
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DeltaTime = 1.0f / 60.0f;
        io.DisplaySize = ImVec2{1280.0f, 800.0f};
        io.Fonts->AddFontDefault();
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        ::pP::ui::PerformanceWidget performance;
        // Fill the full window so the history plot exercises every sample.
        for (u32 index = 0u; index < 300u; ++index) {
            const u64 frame = static_cast<u64>(index + 1u);
            performance.observeFrameInterval(frame, 8.0f + static_cast<float>(index % 7u) * 0.25f);
            performance.noteFrameExecution(frame, ::pP::ui::EFramePicture::live);
        }
        performance.noteFrameExecution(3u, ::pP::ui::EFramePicture::live);
        performance.observeProfileScopes(
            3u, publishedProfile({
                    publishedScope("main.total", "Main Tick", "main", "", 0u, 2.0f),
                    publishedScope("main.phase.ui", "UI observation", "main", "main.total", 1u, 0.2f),
                    publishedScope("render.execute", "Execute", "render", "", 0u, 3.0f),
                    publishedScope("render.wait", "Wait for GPU", "render", "render.execute", 1u, 0.5f, false),
                    publishedScope("gpu.scene", "Scene", "gpu", "", 0u, 1.2f),
                    publishedScope("gpu.resolve", "Resolve", "gpu", "", 1u, 0.5f),
                    publishedScope("gpu.present", "Present", "gpu", "", 2u, 0.3f),
                }));
        performance.observeFrameInterval(4u, 8.5f);
        performance.noteFrameExecution(4u, ::pP::ui::EFramePicture::retained);

        ImGui::NewFrame();
        ImGui::SetNextWindowSize(ImVec2{1100.0f, 760.0f}, ImGuiCond_Always);
        ImGui::Begin("Performance");
        ImGui::LogToBuffer();
        performance.drawContents();
        const std::string text{context->LogBuffer.c_str()};
        ImGui::LogFinish();
        ImGui::End();
        ImGui::Render();

        PPR_TEST_ASSERT(text.contains("Compact HUD"));
        PPR_TEST_ASSERT(text.contains("Raw Tables"));
        PPR_TEST_ASSERT(text.contains("FPS"));
        PPR_TEST_ASSERT(text.contains("Main Tick"));
        PPR_TEST_ASSERT(text.contains("GPU A+B+C"));
        PPR_TEST_ASSERT(text.contains("retained (present only)"));
        PPR_TEST_ASSERT(text.contains("Frame History"));
        PPR_TEST_ASSERT(text.contains("Concurrency Waterfall"));
    };

    PPR_UNIT_TEST (performance_panel_draws_raw_telemetry_table) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        ImGui::SetCurrentContext(context);
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DeltaTime = 1.0f / 60.0f;
        io.DisplaySize = ImVec2{1280.0f, 800.0f};
        io.Fonts->AddFontDefault();
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        ::pP::ui::PerformanceWidget performance;
        for (u32 index = 0u; index < 300u; ++index) {
            performance.observeFrameInterval(3u, 8.0f + static_cast<float>(index % 7u) * 0.25f);
        }
        performance.noteFrameExecution(3u, ::pP::ui::EFramePicture::live);
        performance.observeProfileScopes(
            3u, publishedProfile({
                    publishedScope("main.total", "Main Tick", "main", "", 0u, 2.0f),
                    publishedScope("main.phase.sim", "Sim/admit", "main", "main.total", 1u, 1.2f),
                    publishedScope("render.execute", "Execute", "render", "", 0u, 3.0f),
                    publishedScope("render.wait", "Wait for GPU", "render", "render.execute", 1u, 0.5f, false),
                    publishedScope("gpu.scene", "Scene", "gpu", "", 0u, 1.0f),
                    publishedScope("gpu.scene.lighting", "Lighting", "gpu", "gpu.scene", 1u, 0.6f),
                    publishedScope("gpu.scene.lighting.source", "Source", "gpu", "gpu.scene.lighting", 2u, 0.4f),
                    publishedScope("gpu.scene.lighting.bridge", "Bridge", "gpu", "gpu.scene.lighting", 3u, 0.2f),
                    publishedScope("gpu.scene.other", "Scene other", "gpu", "gpu.scene", 4u, 0.1f),
                    publishedScope("gpu.resolve", "Resolve", "gpu", "", 1u, 0.5f),
                    publishedScope("gpu.present", "Present", "gpu", "", 2u, 0.3f),
                }));
        performance.setMode(::pP::ui::EPerformanceMode::raw);

        ImGui::NewFrame();
        ImGui::SetNextWindowSize(ImVec2{940.0f, 700.0f}, ImGuiCond_Always);
        ImGui::Begin("Performance");
        ImGui::LogToBuffer();
        performance.drawContents();
        const std::string text{context->LogBuffer.c_str()};
        ImGui::LogFinish();
        ImGui::End();
        ImGui::Render();

        PPR_TEST_ASSERT(text.contains("Raw Telemetry & Spike Diff Table"));
        PPR_TEST_ASSERT(text.contains("Baseline"));
        PPR_TEST_ASSERT(text.contains("Budget Share"));
        PPR_TEST_ASSERT(text.contains("Export CSV"));
        PPR_TEST_ASSERT(text.contains("GPU A+B+C"));
        PPR_TEST_ASSERT(text.contains("Scene"));
        PPR_TEST_ASSERT(text.contains("- Lighting"));
        PPR_TEST_ASSERT(text.contains("- Source"));
        PPR_TEST_ASSERT(text.contains("- Bridge"));
        PPR_TEST_ASSERT(text.contains("Scene other"));
        PPR_TEST_ASSERT(text.contains("Wait for GPU"));

        // The top plots must fit without scrollbars; the hierarchical table
        // body may scroll under the pinned toolbar.
        const auto find_child_window = [](const std::string_view fragment) -> ImGuiWindow * {
            for (ImGuiWindow *const window: ImGui::GetCurrentContext()->Windows) {
                if (window->Name != nullptr and
                    std::string_view{window->Name}.find(fragment) != std::string_view::npos) {
                    return window;
                }
            }
            return nullptr;
        };
        for (const char *const fragment: {"perf_history", "perf_waterfall"}) {
            ImGuiWindow *const child_window = find_child_window(fragment);
            PPR_TEST_ASSERT(child_window != nullptr);
            PPR_TEST_ASSERT(child_window->ScrollMax.y == 0.0f);
        }

        // A clipped/narrow host must still pair every child with EndChild.
        ImGui::NewFrame();
        ImGui::SetNextWindowSize(ImVec2{260.0f, 200.0f}, ImGuiCond_Always);
        ImGui::Begin("PerformanceNarrow");
        performance.drawContents();
        ImGui::End();
        ImGui::Render();
    };

    PPR_UNIT_TEST (performance_panel_displays_newest_live_gpu_breakdown) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        ImGui::SetCurrentContext(context);
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DeltaTime = 1.0f / 60.0f;
        io.DisplaySize = ImVec2{1280.0f, 800.0f};
        io.Fonts->AddFontDefault();
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        ::pP::ui::PerformanceWidget performance;
        performance.setMode(::pP::ui::EPerformanceMode::compact);

        const auto publish_main = [&](const u64 frame, const ::pP::ui::EFramePicture picture) {
            performance.observeFrameInterval(frame, 16.0f);
            performance.noteFrameExecution(frame, picture);
            performance.observeProfileScopes(
                frame, publishedProfile({
                           publishedScope("main.total", "Main Tick", "main", "", 0u, 1.0f),
                           publishedScope("render.execute", "Execute", "render", "", 0u, 2.0f),
                       }));
        };
        const auto publish_gpu = [&](const u64 frame, const float total) {
            performance.observeProfileScopes(
                frame, publishedProfile({
                           publishedScope("gpu.scene", "Scene", "gpu", "", 0u, total),
                           publishedScope("gpu.resolve", "Resolve", "gpu", "", 1u, 0.2f),
                           publishedScope("gpu.present", "Present", "gpu", "", 2u, 0.1f),
                       }));
        };

        // Frame 10 retired its GPU aggregate; frame 11 was posted later and
        // cannot have one yet. The detail view must stay on 10.
        publish_main(10u, ::pP::ui::EFramePicture::live);
        publish_gpu(10u, 1.0f);
        publish_main(11u, ::pP::ui::EFramePicture::live);

        const auto draw = [&](const char *const window_name) {
            ImGui::NewFrame();
            ImGui::SetNextWindowSize(ImVec2{1000.0f, 700.0f}, ImGuiCond_Always);
            ImGui::Begin(window_name);
            ImGui::LogToBuffer();
            performance.drawContents();
            const std::string text{context->LogBuffer.c_str()};
            ImGui::LogFinish();
            ImGui::End();
            ImGui::Render();
            return text;
        };

        PPR_TEST_ASSERT(draw("PerformanceRetiredFrameA").contains("Frame #10"));

        // Once 11's aggregate arrives, the detail view advances.
        publish_gpu(11u, 1.2f);
        PPR_TEST_ASSERT(draw("PerformanceRetiredFrameB").contains("Frame #11"));

        // A newer retained frame measures only Present; it must not replace the
        // live frame's full A+B+C breakdown.
        publish_main(12u, ::pP::ui::EFramePicture::retained);
        performance.observeProfileScopes(
            12u, publishedProfile({
                     publishedScope("gpu.present", "Present", "gpu", "", 2u, 0.2f),
                 }));
        PPR_TEST_ASSERT(draw("PerformanceRetiredFrameC").contains("Frame #11"));

        // A long retained streak keeps the last live A+B+C breakdown; it is
        // still the meaningful GPU measurement for the scene.
        for (u64 frame = 13u; frame <= 32u; ++frame) {
            publish_main(frame, ::pP::ui::EFramePicture::retained);
            performance.observeProfileScopes(
                frame, publishedProfile({
                           publishedScope("gpu.present", "Present", "gpu", "", 2u, 0.2f),
                       }));
        }
        PPR_TEST_ASSERT(draw("PerformanceRetiredFrameD").contains("Frame #11"));

        // If live frames continue but their GPU samples stop entirely, the
        // bounded search must fall back instead of freezing forever.
        for (u64 frame = 33u; frame <= 64u; ++frame) {
            publish_main(frame, ::pP::ui::EFramePicture::live);
        }
        PPR_TEST_ASSERT(draw("PerformanceRetiredFrameE").contains("Frame #64"));
    };

    PPR_UNIT_TEST (performance_panel_details_tab_delegates_body_and_toolbar_tail) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        ImGui::SetCurrentContext(context);
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DeltaTime = 1.0f / 60.0f;
        io.DisplaySize = ImVec2{1280.0f, 800.0f};
        io.Fonts->AddFontDefault();
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        ::pP::ui::PerformanceWidget performance;
        performance.observeFrameInterval(3u, 8.0f);
        performance.noteFrameExecution(3u, ::pP::ui::EFramePicture::live);
        performance.observeProfileScopes(
            3u, publishedProfile({
                    publishedScope("main.total", "Main Tick", "main", "", 0u, 2.0f),
                    publishedScope("render.execute", "Execute", "render", "", 0u, 3.0f),
                    publishedScope("gpu.scene", "Scene", "gpu", "", 0u, 1.0f),
                    publishedScope("gpu.resolve", "Resolve", "gpu", "", 1u, 0.5f),
                    publishedScope("gpu.present", "Present", "gpu", "", 2u, 0.3f),
                }));
        performance.setMode(::pP::ui::EPerformanceMode::details);

        bool details_ran = false;
        const auto details = [](void *const context) {
            *static_cast<bool *>(context) = true;
            ImGui::TextUnformatted("DETAILS-BODY");
        };
        const auto toolbar_tail = [](void *) { ImGui::TextUnformatted("TOOLBAR-TAIL"); };

        ImGui::NewFrame();
        ImGui::SetNextWindowSize(ImVec2{1100.0f, 760.0f}, ImGuiCond_Always);
        ImGui::Begin("PerformanceDetails");
        ImGui::LogToBuffer();
        performance.drawContents(details, &details_ran, toolbar_tail, nullptr);
        const std::string text{context->LogBuffer.c_str()};
        ImGui::LogFinish();
        ImGui::End();
        ImGui::Render();

        PPR_TEST_ASSERT(details_ran);
        PPR_TEST_ASSERT(text.contains("DETAILS-BODY"));
        PPR_TEST_ASSERT(text.contains("TOOLBAR-TAIL"));
        PPR_TEST_ASSERT(text.contains("Compact HUD"));
        PPR_TEST_ASSERT(text.contains("Details"));
    };

    PPR_UNIT_TEST (performance_panel_accepts_a_new_lane_and_scope_without_naming_it) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        ImGui::SetCurrentContext(context);
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DeltaTime = 1.0f / 60.0f;
        io.DisplaySize = ImVec2{1280.0f, 800.0f};
        io.Fonts->AddFontDefault();
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        // A producer the panel has never heard of publishes a complete lane.
        static constexpr std::array<::pP::ui::ProfileLane, 1u> lanes{
            ::pP::ui::ProfileLane{.m_id = "audio", .m_label = "Audio Mix", .m_order = 9u}};
        static constexpr std::array<::pP::ui::ProfileScopeSample, 2u> scopes{
            ::pP::ui::ProfileScopeSample{
                .m_id = "audio.total",
                .m_label = "Audio Mix",
                .m_lane = "audio",
                .m_parent = "",
                .m_milliseconds = 1.5f,
                .m_order = 0u},
            ::pP::ui::ProfileScopeSample{
                .m_id = "audio.codec",
                .m_label = "Codec",
                .m_lane = "audio",
                .m_parent = "audio.total",
                .m_milliseconds = 1.1f,
                .m_order = 1u}};

        ::pP::ui::PerformanceWidget performance;
        performance.observeFrameInterval(5u, 8.0f);
        performance.noteFrameExecution(5u, ::pP::ui::EFramePicture::live);
        performance.observeProfileScopes(5u, {.m_lanes = lanes, .m_scopes = scopes});

        PPR_TEST_ASSERT(performance.laneCount() == 1u);
        PPR_TEST_ASSERT(performance.scopeCount() == 2u);
        PPR_TEST_ASSERT(performance.scopeValue("audio.codec") == 1.1f);

        const auto draw = [&](const char *const window_name) {
            ImGui::NewFrame();
            ImGui::SetNextWindowSize(ImVec2{1000.0f, 700.0f}, ImGuiCond_Always);
            ImGui::Begin(window_name);
            ImGui::LogToBuffer();
            performance.drawContents();
            const std::string text{context->LogBuffer.c_str()};
            ImGui::LogFinish();
            ImGui::End();
            ImGui::Render();
            return text;
        };

        // The default compact view must grow a card for the unknown lane.
        performance.setMode(::pP::ui::EPerformanceMode::compact);
        const std::string compact = draw("PerformanceUnknownLaneCompact");
        PPR_TEST_ASSERT(compact.contains("Audio Mix"));
        // The p95 line is card-only; the history/waterfall legends do not
        // print it, so this fails if the hardcoded cards come back.
        PPR_TEST_ASSERT(compact.contains("p95  1.50"));

        performance.setMode(::pP::ui::EPerformanceMode::raw);
        const std::string text = draw("PerformanceUnknownLaneRaw");
        PPR_TEST_ASSERT(text.contains("Audio Mix"));
        PPR_TEST_ASSERT(text.contains("Codec"));
    };

    PPR_UNIT_TEST (display_panel_sharpen_control_writes_the_live_post_draft) {
        ImGuiContext *const context = ImGui::CreateContext();
        PPR_DEFER {
            ImGui::DestroyContext(context);
        };
        ImGui::SetCurrentContext(context);
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DeltaTime = 1.0f / 60.0f;
        // A tall display lets the whole "Lighting & Post" section lay out inside
        // the panel body, so the sharpen rows are reachable by a real click.
        io.DisplaySize = ImVec2{1280.0f, 2400.0f};
        io.Fonts->AddFontDefault();
        unsigned char *pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

        // Live, caller-owned fields. The display section has no per-field intent:
        // like pixelization and bloom, a live control edits these values and the
        // game maps them onto the post owner every frame.
        EFramePacing pacing = EFramePacing::follow_vsync;
        u32 cap_hz = 60u;
        bool paced_vsync = true;
        bool throttle_unfocused = true;
        EDisplayWindowMode window_mode = EDisplayWindowMode::windowed;
        std::string monitor{"auto"};
        u32 window_width = 1280u;
        u32 window_height = 720u;
        u32 refresh_hz = 0u;
        u32 pixel_scale = 1u;
        bool msaa_upsampling = true;
        i32 sky_hour = 12;
        ELightingDiagnostic diagnostic = ELightingDiagnostic::off;
        bool auto_exposure = true;
        float sky_intensity = 1.0f;
        u32 ambient_color = WorldLightingControls::kDefaultAmbientColor;
        float ambient_intensity = 0.0f;
        float diffuse_boost = 0.0f;
        float exposure_ev = 0.0f;
        float adaptation_tau = 0.7f;
        float ev_min = -4.0f;
        float ev_max = 4.0f;
        bool bloom = true;
        float bloom_intensity = 0.125f;
        float bloom_threshold = 1.0f;
        bool sharpen = true;
        float sharpen_strength = 0.5f;

        const ::pP::ui::DisplayWidgetSnapshot snapshot{};
        const ::pP::ui::DisplayWidgetState state{
            .m_draft =
                {pacing, cap_hz, paced_vsync, throttle_unfocused, window_mode, monitor, window_width, window_height,
                    refresh_hz},
            .m_pixelization = {pixel_scale, msaa_upsampling},
            .m_lighting_post =
                {sky_hour, diagnostic, sky_intensity, ambient_color, ambient_intensity, diffuse_boost, auto_exposure,
                    exposure_ev, adaptation_tau, ev_min, ev_max, bloom, bloom_intensity, bloom_threshold, sharpen,
                    sharpen_strength},
            .m_matches = true,
            .m_availability = {true, nullptr}};
        bool open = true;
        const auto frame = [&]() {
            ImGui::NewFrame();
            const auto action = ::pP::ui::drawDisplayWidget(snapshot, state, open);
            ImGui::Render();
            return action;
        };

        // Settle the window, then give it room for the full body instead of the
        // first-use fraction of the display.
        std::ignore = frame();
        ImGui::SetWindowSize("Display", ImVec2{900.0f, 2200.0f});
        std::ignore = frame();
        PPR_ASSERT(ImGui::FindWindowByName("Display") != nullptr);

        ImGuiWindow *body = nullptr;
        for (ImGuiWindow *const window: context->Windows) {
            if (window->ParentWindow == ImGui::FindWindowByName("Display") and
                std::string_view{window->Name}.find("##body") != std::string_view::npos) {
                body = window;
            }
        }
        PPR_TEST_ASSERT(body != nullptr);

        // The rows live in the table inside the body child, so their ids hash the
        // table's override id on top of the child's own id. Both strings come from
        // the widget header, so the test cannot drift from the submitted ids.
        const ImGuiID table_id = body->GetID(::pP::ui::kLightingPostTableId);
        const ImGuiID toggle_id = ImHashStr(::pP::ui::kSharpenToggleId, 0u, table_id);
        const ImGuiID strength_id = ImHashStr(::pP::ui::kSharpenStrengthId, 0u, table_id);

        // ItemAdd only records a navigation rectangle when the item belongs to the
        // navigation window: the body child is not NavFlattened, so the outer
        // "Display" window would stay empty. Focus the owning window instead.
        const auto navigateTo = [&](const ImGuiID id) -> ImGuiWindow * {
            io.AddMousePosEvent(-100.0f, -100.0f);
            std::ignore = frame();
            ImGui::FocusWindow(body);
            ImGui::SetNavCursorVisible(true);
            ImGui::SetNavID(id, ImGuiNavLayer_Main, 0u, ImRect{});
            std::ignore = frame();
            return context->NavWindow;
        };

        const auto itemRect = [&](const ImGuiID id) {
            ImGuiWindow *const item_window = navigateTo(id);
            PPR_TEST_ASSERT(item_window == body);
            return ImGui::WindowRectRelToAbs(item_window, item_window->NavRectRel[ImGuiNavLayer_Main]);
        };

        // A control id that is never submitted yields an empty rectangle, so the
        // non-empty expectation below distinguishes a real control from a
        // mis-derived id rather than accepting either.
        const ImRect unmatched = itemRect(ImHashStr("##no_such_control", 0u, table_id));
        PPR_TEST_ASSERT(unmatched.GetWidth() == 0.0f and unmatched.GetHeight() == 0.0f);

        const auto itemCenter = [&](const ImGuiID id) {
            const ImRect rect = itemRect(id);
            PPR_TEST_ASSERT(rect.GetWidth() > 0.0f and rect.GetHeight() > 0.0f);

            // Both rows must be laid out inside the body's visible inner rect, or
            // the click would land outside the child and never reach the control.
            const ImVec2 center = rect.GetCenter();
            PPR_TEST_ASSERT(body->InnerRect.Contains(center));
            return center;
        };

        const auto click = [&](const ImVec2 position) {
            io.AddMousePosEvent(position.x, position.y);
            std::ignore = frame();

            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            std::ignore = frame();

            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            return frame();
        };

        // The strength slider sits under the toggle in the same table column.
        const ImVec2 toggle_position = itemCenter(toggle_id);
        const ImVec2 strength_position = itemCenter(strength_id);
        PPR_TEST_ASSERT(strength_position.y > toggle_position.y);

        // Clicking the toggle writes the caller-owned live value and emits no
        // display transaction intent (it is not a draft or trial edit).
        const auto action = click(toggle_position);
        PPR_TEST_ASSERT(not action.has_value());
        PPR_TEST_ASSERT(not sharpen);
        PPR_TEST_ASSERT(sharpen_strength == 0.5f);

        // The live value reaches the post owner only through the mapping seam.
        game::PostDisplaySettings post{};
        post.m_sharpen = sharpen;
        post.m_sharpen_strength = sharpen_strength;
        PostProcessSettings mapped{};
        game::applyPostProcessSettings(mapped, post);
        PPR_TEST_ASSERT(not mapped.m_sharpen_enabled);
        PPR_TEST_ASSERT(mapped.m_sharpen_strength == 0.5f);
        PPR_TEST_ASSERT(not validatePostProcessSettings(mapped));
    };

    PPR_UNIT_TEST (live_ev_limit_edits_remain_ordered_and_valid) {
        using pP::config::Resolved;

        // The live Display sliders edit the two limits independently. Reconcile
        // after each edit so the emitted tuple is always ordered and inside
        // [-8,8]; dragging one bound past the other raises/lowers its partner.
        float ev_min = -4.0f;
        float ev_max = 4.0f;
        ev_min = 6.0f;
        pP::ui::reconcileEvLimits(ev_min, ev_max, true);
        PPR_TEST_ASSERT(ev_min == 6.0f and ev_max == 6.0f);

        ev_max = -2.0f;
        pP::ui::reconcileEvLimits(ev_min, ev_max, false);
        PPR_TEST_ASSERT(ev_min == -2.0f and ev_max == -2.0f);

        ev_min = -20.0f;
        pP::ui::reconcileEvLimits(ev_min, ev_max, true);
        PPR_TEST_ASSERT(ev_min == -8.0f and ev_max == -2.0f);

        ev_max = 20.0f;
        pP::ui::reconcileEvLimits(ev_min, ev_max, false);
        PPR_TEST_ASSERT(ev_min == -8.0f and ev_max == 8.0f);

        // The emitted game tuple maps onto the pass contract and validates.
        game::PostDisplaySettings post{};
        post.m_auto_exposure = true;
        post.m_exposure_ev = 0.5f;
        post.m_adaptation_tau = 0.7f;
        post.m_ev_min = ev_min;
        post.m_ev_max = ev_max;
        post.m_bloom = true;
        post.m_bloom_intensity = 0.25f;
        post.m_bloom_threshold = 2.0f;

        PostProcessSettings mapped{};
        game::applyPostProcessSettings(mapped, post);
        PPR_TEST_ASSERT(not validatePostProcessSettings(mapped));
        PPR_TEST_ASSERT(mapped.m_auto_exposure == post.m_auto_exposure);
        PPR_TEST_ASSERT(mapped.m_exposure_ev == post.m_exposure_ev);
        PPR_TEST_ASSERT(mapped.m_adaptation_tau == post.m_adaptation_tau);
        PPR_TEST_ASSERT(mapped.m_ev_min == post.m_ev_min and mapped.m_ev_max == post.m_ev_max);
        PPR_TEST_ASSERT(mapped.m_bloom_enabled == post.m_bloom);
        PPR_TEST_ASSERT(mapped.m_bloom_intensity == post.m_bloom_intensity);
        PPR_TEST_ASSERT(mapped.m_bloom_threshold == post.m_bloom_threshold);

        // Explicit invalid configuration still fails resolution; reconciliation
        // is a live-widget rule, not a relaxed schema.
        const Resolved<game::PostDisplaySettings> committed_post{};
        game::PostDisplaySettings invalid{};
        invalid.m_ev_min = 4.0f;
        invalid.m_ev_max = -4.0f;
        config::Diagnostics diagnostics{};
        PPR_TEST_ASSERT(not validatePostDraft(committed_post, invalid, diagnostics));
        PPR_TEST_ASSERT(diagnostics.hasErrors());
    };

}

namespace pP::game::tests {
    // ------------------------------------------------------------------
    // game UI suite
    // ------------------------------------------------------------------

    const UnitTest presentation_suite = UnitTest::Named("ui") / [](UnitTest::IRun &_) -> void {
        _.recurse({
            detail::presentation::terrain_item_is_present_on_the_game_tool_rail,
            detail::presentation::terrain_tools_have_distinct_buttons_selection_and_visible_baked_icons,
            detail::presentation::terrain_erode_debris_defaults_on_roundtrips_and_exposes_disabled_reason,
            detail::presentation::terrain_radius_input_commits_exact_values_and_preserves_bounds,
            detail::presentation::workspace_edit_terrain_exposes_a_disabled_reason_and_dispatches_when_available,
            detail::presentation::utility_windows_fit_normal_narrow_and_degenerate_viewports,
            detail::presentation::world_progress_close_frame_is_not_playable_capture_eligible,
            detail::presentation::colony_chrome_preserves_a_world_region_at_normal_and_narrow_sizes,
            detail::presentation::colony_and_performance_visibility_are_independent,
            detail::presentation::inspector_is_a_passive_pointer_readout_only_in_inspect_mode,
            detail::presentation::native_menu_click_opens_utilities_and_display_emits_one_intent,
            detail::presentation::all_eight_tools_are_reachable_without_scroll_at_normal_and_short_heights,
            detail::presentation::particle_tool_controls_select_and_edit_independent_settings_while_paused,
            detail::presentation::workspace_map_size_selects_each_extent_clamps_crop_and_disables_during_owned_work,
            detail::presentation::workspace_tile_navigation_commits_old_text_and_numeric_edits,
            detail::presentation::workshop_start_is_withheld_for_unsupported_rendered_extents,
            detail::presentation::workspace_identity_survives_filter_revision_and_native_game_actions_are_distinct,
            detail::presentation::workspace_preview_choices_follow_current_draft_profile_and_replacement_source,
            detail::presentation::snapshot_distinguishes_absence_unresident_vacuum_and_material,
            detail::presentation::world_actions_close_during_activation_publication_and_shutdown,
            detail::presentation::unsaved_edits_allow_cancel_while_a_save_settles,
            detail::presentation::lighting_post_draft_validates_and_resets,
            detail::presentation::performance_panel_reports_reproduction_values,
            detail::presentation::performance_panel_aggregates_published_frame_gpu_scopes,
            detail::presentation::performance_panel_main_tick_reports_update_work_not_frame_cadence,
            detail::presentation::performance_panel_draws_aggregated_gpu_and_execution_history,
            detail::presentation::performance_panel_draws_raw_telemetry_table,
            detail::presentation::performance_panel_displays_newest_live_gpu_breakdown,
            detail::presentation::performance_panel_details_tab_delegates_body_and_toolbar_tail,
            detail::presentation::performance_panel_accepts_a_new_lane_and_scope_without_naming_it,
            detail::presentation::display_panel_sharpen_control_writes_the_live_post_draft,
            detail::presentation::live_ev_limit_edits_remain_ordered_and_valid,
        });
    };

    const UnitTest &gameUiTests() noexcept {
        return presentation_suite;
    }
}
