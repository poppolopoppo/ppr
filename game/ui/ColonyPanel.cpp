module;

#include "pP/Macros.h"

module game.colony.panel;

import imgui;
import imgui_internal;
import engine.app;
import engine.core;
import engine.math;
import engine.sim;
import game.colony.agents;
import game.display;
import game.ui;
import std;

namespace pP::colony {
    namespace {
        // ------------------------------------------------------------------
        // helpers
        // ------------------------------------------------------------------

        [[nodiscard]] ColonyToolChrome currentToolChrome_() noexcept {
            const ImVec2 origin = ImGui::GetMainViewport()->Pos;
            const ImVec2 position = ImGui::GetWindowPos();
            const ImVec2 size = ImGui::GetWindowSize();
            const float2 min{position.x - origin.x, position.y - origin.y};
            return {.m_min = min, .m_max = min + float2{size.x, size.y}};
        }

        constexpr ImVec4 kAmber = ui::theme::kWarning.vec4();
        constexpr ImVec4 kGreen = ui::theme::kSuccess.vec4();
        constexpr ImVec4 kRed = ui::theme::kError.vec4();
        constexpr ImVec4 kCyan = ui::theme::kSelectionText.vec4();
        constexpr ImVec4 kOrange = ui::theme::kWarning.vec4();
        constexpr ImVec4 kSelectedRowBg = ui::theme::kSelection.vec4(0.18f);
        constexpr ImVec4 kHoveredRowBg = ui::theme::kAccent.vec4(0.18f);

        /// Fixed chrome bands: never movable/resizable/collapsible/saved/
        /// docked/scrolling, and never focus-stealing on first appearance
        /// (a first-frame focus steal would take keyboard capture from frame
        /// 2 onward and silence every shortcut until the player clicked the
        /// world again).
        constexpr ImGuiWindowFlags kChromeFlags = ImGuiWindowFlags_NoTitleBar |
                                                  ImGuiWindowFlags_NoMove |
                                                  ImGuiWindowFlags_NoResize |
                                                  ImGuiWindowFlags_NoCollapse |
                                                  ImGuiWindowFlags_NoSavedSettings |
                                                  ImGuiWindowFlags_NoFocusOnAppearing |
                                                  ImGuiWindowFlags_NoScrollbar |
                                                  ImGuiWindowFlags_NoScrollWithMouse |
                                                  ImGuiWindowFlags_NoDocking;

        /// Cursor inspector: a decoration-free, input-transparent tooltip.
        /// Input transparency is load-bearing - the readout sits under the
        /// pointer, so it must never take the click that pins the cell it
        /// describes. Auto-resize keeps it as small as its content.
        constexpr ImGuiWindowFlags kInspectorFlags = ImGuiWindowFlags_NoDecoration |
                                                     ImGuiWindowFlags_NoInputs |
                                                     ImGuiWindowFlags_NoSavedSettings |
                                                     ImGuiWindowFlags_NoFocusOnAppearing |
                                                     ImGuiWindowFlags_NoNav |
                                                     ImGuiWindowFlags_NoDocking |
                                                     ImGuiWindowFlags_AlwaysAutoResize;

        /// Cursor inspector surface: the deep canvas token as a dark
        /// translucent tooltip, so the scene reads through while the cream
        /// value text keeps its contrast. The old fixed Inspector panel used
        /// the opaque panel surface; a pointer-following readout needs the dark
        /// one to stay legible over bright terrain.
        constexpr float kInspectorSurfaceAlpha = 0.82f;

        [[nodiscard]] float framedWidth(const char *label) noexcept {
            return ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2.0f;
        }

        [[nodiscard]] float plainWidth(const char *label) noexcept {
            return ImGui::CalcTextSize(label).x;
        }

        // ------------------------------------------------------------------
        // label/value tables
        // ------------------------------------------------------------------

        /// Every label rendered in a Colony panel label/value row, in
        /// section order. The shared label column is measured from this
        /// list; keep the list in sync when a row label changes. Help rows
        /// whose label is a shortcut key stay shorter than the longest entry
        /// here, so the same column serves them.
        constexpr const char *const kTableLabels[] = {
            // Colony counters:
            "Seed",
            "Tick",
            "Simulated",
            "Chunks",
            "Tiles",
            "Paths",
            "Dug",
            "Edits",
            // World generation:
            "Pack",
            "Profile",
            "Generator",
            "Content",
            "Known retained payload",
            "Sites",
            "Features",
            "Initial matter regions",
            "Persistent particles",
            "Layout",
            "Raster",
            "Initial matter",
            "Validation",
            "Layout scratch",
            "Features scratch",
            "Raster scratch",
            "Initial matter scratch",
            "Validation scratch",
            // Performance - frame:
            "Last",
            "Avg (since launch)",
            "Max (since launch)",
            "Split",
            "Frames",
            "Window",
            "Over",
            "Samples",
            "Commit to return",
            "Present CPU",
            "Fence observed",
            // Performance - simulation:
            "Tick rate",
            "Ticks",
            "State",
            "Speed",
            // Performance - presentation:
            "Submitted",
            "Staged",
            "Cached",
            "Last edit",
            "Dirty",
            // Performance - work queue:
            "Colliders",
            "Errands",
            "Dig issued",
            "Dig wait",
            // Help:
            "MMB drag",
            "Wheel",
            "Focus",
            "Stop following",
            "Find colonist",
            "Inspect",
            "Dig",
            "Build wall",
            "Demolish",
            "LMB",
        };

        /// Shared label-column width: the widest label plus cell padding, so
        /// labels and values align across every Colony panel table.
        [[nodiscard]] float labelColumnWidth() {
            float width = 0.0f;
            for (const char *const label: kTableLabels) {
                width = std::max(width, ImGui::CalcTextSize(label).x);
            }

            return std::min(width + ImGui::GetStyle().CellPadding.x * 2.0f, ImGui::GetContentRegionAvail().x * 0.45f);
        }

        /// Every label the Inspector field table can show, in row order. Its
        /// fixed label column is measured from this list, so the read-out keeps
        /// one width as the pointer sweeps cells; keep the list in sync when a
        /// row label changes.
        constexpr const char *const kInspectorLabels[] = {
            "Cell",
            "Terrain",
            "Temperature",
            "Biome",
            "Feature",
            "Particle",
            "Particle temp",
            "Volume",
            "Mass",
            "Nearby",
            "At",
            "Goal",
            "Action",
            "Replans",
            "Colonist",
            "Key",
            "Follow",
        };

        /// Inspector value-field width in compact-face multiples: fits a cell
        /// coordinate pair or a particle mass while keeping the read-out narrow.
        constexpr float kInspectorFieldEm = 9.0f;

        /// Inspector label column: the widest read-out label plus cell padding.
        [[nodiscard]] float inspectorLabelColumnWidth() {
            float width = 0.0f;
            for (const char *const label: kInspectorLabels) {
                width = std::max(width, ImGui::CalcTextSize(label).x);
            }

            return width + ImGui::GetStyle().CellPadding.x * 2.0f;
        }

        /// Begin one two-column Colony label/value table with the shared
        /// label column.
        [[nodiscard]] bool beginLabelTable(const char *const id, const float label_width) {
            if (not ImGui::BeginTable(id, 2)) {
                return false;
            }

            ImGui::TableSetupColumn("##label", ImGuiTableColumnFlags_WidthFixed, label_width);
            ImGui::TableSetupColumn("##value", ImGuiTableColumnFlags_WidthStretch);
            return true;
        }

        /// A complete label/value text row: secondary label in the shared
        /// label column, primary value in the stretch column.
        void textRow(const char *const label, const std::string_view value) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushStyleColor(ImGuiCol_Text, ui::theme::kTextSecondary.vec4());
            ImGui::TextWrapped("%s", label);
            ImGui::PopStyleColor();
            ImGui::TableNextColumn();
            ImGui::PushTextWrapPos();
            ImGui::TextUnformatted(value.data(), value.data() + value.size());
            ImGui::PopTextWrapPos();
        }

        /// Disabled note text that wraps inside the current window or child
        /// (TextDisabled does not wrap).
        void noteText(const char *const text) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("%s", text);
            ImGui::PopStyleColor();
        }

        /// One dense section header: a secondary-colour label with an optional
        /// help marker, closed by a separator. Replaces the always-visible
        /// caption that used to sit under every performance section.
        void sectionHeader(const char *const label, const char *const help) {
            ImGui::PushStyleColor(ImGuiCol_Text, ui::theme::kTextSecondary.vec4());
            ImGui::TextUnformatted(label);
            ImGui::PopStyleColor();
            if (help != nullptr) {
                ImGui::SameLine();
                ui::helpMarker(help);
            }

            ImGui::Separator();
        }

        // ------------------------------------------------------------------
        // bar flow
        // ------------------------------------------------------------------

        /// Wrapping row for the top bar: continues on one line while the next
        /// item fits the window's content width, otherwise stays on the fresh
        /// line the previous item left the cursor on. Controls reflow at
        /// narrow widths; nothing is ever hidden behind an overflow.
        struct BarFlow final {
            float m_avail{};
            float m_gap{};
            float m_line_w{};
            bool m_started{};

            void place(const float item_w) {
                if (m_started) {
                    if (m_line_w + m_gap + item_w <= m_avail) {
                        ImGui::SameLine(0.0f, m_gap);
                        m_line_w += m_gap;
                    } else {
                        m_line_w = 0.0f;
                    }
                }
                m_line_w += item_w;
                m_started = true;
            }
        };

        [[nodiscard]] const ColonyShortcut *findShortcut(
            const std::span<const ColonyShortcut> shortcuts, const EColonyIntent kind, const u32 arg) noexcept {
            for (const ColonyShortcut &row: shortcuts) {
                if (row.m_kind == kind and row.m_arg == arg) {
                    return &row;
                }
            }
            return nullptr;
        }

        /// Key label for one intent, straight from the caller's binding
        /// table ("" when it has no key of its own). First-run, camera, and
        /// tool copy name a key only through this, so Help can never drift
        /// from the bindings the Keyboard section renders.
        [[nodiscard]] const char *boundKey(
            const std::span<const ColonyShortcut> shortcuts, const EColonyIntent kind, const u32 arg) noexcept {
            const ColonyShortcut *row = findShortcut(shortcuts, kind, arg);
            return row != nullptr ? row->m_key : "";
        }

        /// Tooltip = tip text + key label, both read from the caller's
        /// binding table; no second, hand-maintained shortcut map exists
        /// anywhere in this file.
        void shortcutTip(const std::span<const ColonyShortcut> shortcuts, const EColonyIntent kind, const u32 arg) {
            if (const ColonyShortcut *row = findShortcut(shortcuts, kind, arg); row != nullptr) {
                ImGui::SetItemTooltip("%s\nKey: %s", row->m_tip, row->m_key);
            }
        }

        [[nodiscard]] const char *goalName(const u32 goal) noexcept {
            switch (static_cast<EGoal>(goal)) {
                case EGoal::seek: return "seek";
                case EGoal::work: return "work";
                case EGoal::flee: return "flee";
                default: return "idle";
            }
        }

        /// Display suffix for a stable agent key: the low 32 bits (the
        /// index half of `(generation<<32)|index`). Rows and the Inspector
        /// show this; identity-critical copy prints the whole key.
        [[nodiscard]] u32 keySuffix(const u64 key) noexcept {
            return static_cast<u32>(key);
        }

        [[nodiscard]] const char *toolName(const EColonyTool tool) noexcept {
            switch (tool) {
                case EColonyTool::inspect: return "Inspect";
                case EColonyTool::terrain_delete: return "Delete";
                case EColonyTool::terrain_add: return "Add / Erode";
                case EColonyTool::terrain_heat: return "Heat";
                case EColonyTool::build_wall: return "Build wall";
                case EColonyTool::demolish: return "Demolish";
                case EColonyTool::push: return "Push";
                case EColonyTool::pull: return "Pull";
                case EColonyTool::spawn: return "Spawn";
                case EColonyTool::destroy: return "Destroy";
                case EColonyTool::build_lamp: return "Build lamp";
                case EColonyTool::none: return "No tool";
                default: return "Inspect";
            }
        }

        /// What the active tool's mouse gesture does. Footprint rows name
        /// the real press/drag/release contract; the exact rect size, the
        /// clamp cap, and any "will not commit" reason ride the strip's
        /// size line, so the cap is stated once, not twice.
        [[nodiscard]] const char *gestureText(const EColonyTool tool) noexcept {
            switch (tool) {
                case EColonyTool::push: return "LMB: hold to push particles away from the brush centre";
                case EColonyTool::pull: return "LMB: hold to pull particles toward the brush centre";
                case EColonyTool::spawn: return "LMB: click to spawn particles in clear terrain";
                case EColonyTool::destroy: return "LMB: click to remove particles inside the brush";
                case EColonyTool::inspect: return "LMB: click a cell to pin";
                case EColonyTool::terrain_delete: return "LMB: remove diggable terrain";
                case EColonyTool::terrain_add: return "LMB: paint solid terrain; RMB: erode exposed terrain";
                case EColonyTool::terrain_heat: return "LMB: heat; RMB: cool, with radial falloff and no debris";
                case EColonyTool::build_wall: return "LMB: press, drag a rect, release to queue one wall; Esc cancels";
                case EColonyTool::build_lamp: return "LMB: click or drag a rect to queue lamps; Esc cancels";
                case EColonyTool::demolish: return "LMB: press, drag a rect, release to demolish it; Esc cancels";
                default: return "";
            }
        }

        // ------------------------------------------------------------------
        // cell reads
        // ------------------------------------------------------------------

        /// One cell read for the status line. Residency comes from the
        /// presentation's presence because `getCell` reads a non-resident
        /// chunk back as vacuum (it would otherwise report a fake 0 K cell).
        void drawCellLine(const ColonyCellPresentation &cell) {
            ImGui::Text("Cell %u, %u", cell.m_position.m_x, cell.m_position.m_y);
            if (cell.m_presence == ECellPresence::unresident or cell.m_presence == ECellPresence::unavailable) {
                ImGui::SameLine();
                ImGui::TextDisabled("(chunk not resident)");
                return;
            }

            ImGui::SameLine();
            if (cell.m_presence == ECellPresence::vacuum) {
                ImGui::TextDisabled("· Empty terrain");
            } else if (cell.m_presence == ECellPresence::invalid_material) {
                ImGui::TextDisabled("· Invalid terrain material ID %u", cell.m_material_id);
            } else {
                ImGui::TextDisabled("· %.*s", static_cast<int>(cell.m_material.size()), cell.m_material.data());
            }

            if (cell.m_presence != ECellPresence::vacuum) {
                ImGui::SameLine();
                ImGui::TextDisabled("· %.1f K", static_cast<double>(cell.m_temperature_k));
            }
        }

        // ------------------------------------------------------------------
        // status line
        // ------------------------------------------------------------------

        /// Contextual feedback for the selected tool and colony controls.
        /// Inspect owns no section here: its live read-out is the cursor
        /// Inspector, which also carries the idle instruction, so a strip here
        /// would only duplicate it. Notices stay because they are interactive
        /// (the Dismiss button); they are retained while the tool panel is
        /// hidden and rendered only when it is visible.
        void drawTerrainControls_(const ColonyUiView &view, ColonyUiState &state, std::optional<ColonyIntent> &intent) {
            constexpr std::array actions{
                std::pair{EColonyTool::terrain_add, ui::icons::kPaintbrushLabel},
                std::pair{EColonyTool::terrain_delete, ui::icons::kEraserLabel},
                std::pair{EColonyTool::terrain_heat, ui::icons::kFireLabel}};
            const auto select_action = [&](const auto &action) {
                const auto &[tool, label] = action;
                const bool selected = state.m_tool == tool;
                if (selected) {
                    ImGui::PushStyleColor(ImGuiCol_Button, ui::theme::kAccent.vec4());
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ui::theme::kAccentHover.vec4());
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ui::theme::kAccentActive.vec4());
                }

                const bool pressed = ImGui::Button(label.data(), ImVec2{ImGui::GetContentRegionAvail().x, 0.0f});
                if (selected) {
                    ImGui::PopStyleColor(3);
                }

                if (pressed) {
                    intent = ColonyIntent{.m_arg = static_cast<u32>(tool), .m_kind = EColonyIntent::select_tool};
                }

                if (view.m_exercise) {
                    const std::string_view widget{label};
                    observeUiExerciseItem(
                        view.m_exercise, widget.substr(widget.find("###") + 3u), view.m_terrain_unavailable, selected);
                }
            };

            ImGui::BeginDisabled(not view.m_terrain_unavailable.empty());
            for (const auto &action: actions) {
                select_action(action);
            }

            ImGui::TextWrapped("%s", gestureText(state.m_tool));

            auto &brush = state.m_terrain;
            ImGui::Separator();
            if (ImGui::Button(brush.m_continuous ? "Continuous###terrain_mode" : "Stamp###terrain_mode")) {
                ImGui::OpenPopup("Terrain stroke mode");
            }

            observeUiExerciseItem(view.m_exercise, "terrain_mode", view.m_terrain_unavailable);
            if (ImGui::BeginPopup("Terrain stroke mode")) {
                for (const bool continuous: {false, true}) {
                    const bool selected = brush.m_continuous == continuous;
                    if (ImGui::Selectable(continuous ? "Continuous" : "Stamp", selected)) {
                        brush.m_continuous = continuous;
                    }

                    observeUiExerciseItem(
                        view.m_exercise, continuous ? "terrain_continuous" : "terrain_stamp",
                        view.m_terrain_unavailable, selected);
                }

                ImGui::EndPopup();
            }

            float radius = brush.m_radius_cells;
            if (ImGui::InputFloat("Radius (cells)###terrain_radius", &radius, 0.0f, 0.0f, "%.2f") and
                std::isfinite(radius)) {
                brush.m_radius_cells = std::clamp(radius, 0.5f, 32.0f);
            }

            observeUiExerciseItem(view.m_exercise, "terrain_radius", view.m_terrain_unavailable);
            if (state.m_tool == EColonyTool::terrain_add) {
                ImGui::Checkbox("Erode spawns debris###terrain_erode_debris", &brush.m_spawn_debris);
                observeUiExerciseItem(
                    view.m_exercise, "terrain_erode_debris", view.m_terrain_unavailable, brush.m_spawn_debris);

                const auto material = std::ranges::find(
                    view.m_terrain_materials, brush.m_material, &ToolMaterialChoice::m_key);
                const std::string_view reason = view.m_terrain_materials.empty()
                                                    ? "No editable solid material is available."
                                                    : view.m_terrain_unavailable;
                const std::string label = material != view.m_terrain_materials.end()
                                              ? std::format("{}###terrain_material", material->m_label)
                                              : "Choose material###terrain_material";
                ImGui::BeginDisabled(view.m_terrain_materials.empty());
                if (ImGui::Button(label.c_str())) {
                    ImGui::OpenPopup("Terrain materials");
                }

                observeUiExerciseItem(view.m_exercise, "terrain_material", reason);
                ImGui::EndDisabled();
                if (ImGui::BeginPopup("Terrain materials")) {
                    for (const auto &choice: view.m_terrain_materials) {
                        const auto choice_label = std::format("{}###{}", choice.m_label, choice.m_key);
                        const bool selected = choice.m_key == brush.m_material;
                        if (ImGui::Selectable(choice_label.c_str(), selected)) {
                            brush.m_material = choice.m_key;
                        }

                        if (view.m_exercise) {
                            observeUiExerciseItem(
                                view.m_exercise, std::format("terrain_material:{}", choice.m_key), reason, selected);
                        }
                    }

                    ImGui::EndPopup();
                }
            }

            if (state.m_tool == EColonyTool::terrain_heat) {
                float kelvin = brush.m_kelvin;
                if (ImGui::InputFloat("Delta Kelvin###terrain_kelvin", &kelvin, 0.0f, 0.0f, "%.2f")) {
                    if (std::isfinite(kelvin) and kelvin >= 0.0f and kelvin <= 65'504.0f) {
                        brush.m_kelvin = kelvin;
                    } else {
                        state.m_terrain_refusal = "Delta Kelvin must be finite and between 0 and 65504.";
                    }
                }

                observeUiExerciseItem(view.m_exercise, "terrain_kelvin", view.m_terrain_unavailable);
                ImGui::SetItemTooltip(
                    "Peak temperature change at the brush axis, fading to zero at the rim. "
                    "Left heats; right cools. Enter a nonnegative magnitude.");
            }

            ImGui::EndDisabled();

            if (not view.m_terrain_unavailable.empty()) {
                ImGui::TextWrapped(
                    "%.*s", static_cast<int>(view.m_terrain_unavailable.size()), view.m_terrain_unavailable.data());
            }

            if (not state.m_terrain_refusal.empty()) {
                ImGui::TextWrapped("Last refusal: %s", state.m_terrain_refusal.c_str());
            }
        }

        void drawToolFeedback_(
            const ColonyPresentation &colony, const ColonyUiView &view, ColonyUiState &state,
            std::optional<ColonyIntent> &intent) {
            if (isTerrainTool(state.m_tool)) {
                drawTerrainControls_(view, state, intent);
                return;
            }

            if (state.m_tool == EColonyTool::inspect or state.m_tool == EColonyTool::none) {
                return;
            }

            ImGui::SeparatorText(toolName(state.m_tool));
            ImGui::TextWrapped("%s", state.m_instruction.c_str());
            if (state.m_tool == EColonyTool::push or
                state.m_tool == EColonyTool::pull or
                state.m_tool == EColonyTool::spawn or
                state.m_tool == EColonyTool::destroy) {
                float radius = static_cast<float>(state.m_tools.m_radius_m);
                if (ImGui::SliderFloat(
                        "Radius (m)", &radius, 1.0f / 3.0f, 32.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp)) {
                    if (std::isfinite(radius)) {
                        state.m_tools.m_radius_m = static_cast<double>(radius);
                    }
                }

                if (state.m_tool == EColonyTool::push or state.m_tool == EColonyTool::pull) {
                    float strength = static_cast<float>(state.m_tools.m_acceleration_m_s2);
                    if (ImGui::SliderFloat(
                            "Strength (m/s²)", &strength, 0.0f, 1000.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp)) {
                        if (std::isfinite(strength)) {
                            state.m_tools.m_acceleration_m_s2 = static_cast<double>(strength);
                        }
                    }
                } else if (state.m_tool == EColonyTool::spawn) {
                    int count = static_cast<int>(state.m_tools.m_spawn_count);
                    if (ImGui::InputInt("Maximum particles", &count, 1, 16)) {
                        state.m_tools.m_spawn_count = static_cast<u32>(std::clamp(count, 1, 4096));
                    }

                    if (ImGui::BeginCombo("Material", state.m_tools.m_spawn_material.c_str())) {
                        for (const auto &choice: view.m_tool_materials) {
                            const std::string label{choice.m_label};
                            const bool selected = choice.m_key == state.m_tools.m_spawn_material;
                            if (ImGui::Selectable(label.c_str(), selected)) {
                                state.m_tools.m_spawn_material = choice.m_key;
                            }
                        }

                        ImGui::EndCombo();
                    }

                    if (view.m_tool_materials.empty()) {
                        ImGui::TextWrapped("This world has no supported solid or liquid particle materials.");
                    }
                }
            }

            if (colony.m_has_hover) {
                drawCellLine(colony.m_hover);
            }
        }

        // ------------------------------------------------------------------
        // render debug popup
        // ------------------------------------------------------------------

        void editDebugSlider_(
            const char *const label, float &value, const float min, const float max, const char *const format) {
            float draft = value;
            if (ImGui::SliderFloat(label, &draft, min, max, format, ImGuiSliderFlags_AlwaysClamp) and
                std::isfinite(draft)) {
                value = std::clamp(draft, min, max);
            }
        }

        void drawGridRenderTuning_(GridRenderTuning &tuning) {
            if (ImGui::CollapsingHeader("Headlight", ImGuiTreeNodeFlags_DefaultOpen)) {
                editDebugSlider_(
                    "Strength", tuning.m_headlight_strength, 0.0f, GridRenderTuning::kMaxHeadlightStrength, "%.2fx");
                editDebugSlider_(
                    "Radius", tuning.m_headlight_radius, GridRenderTuning::kMinHeadlightRadius,
                    GridRenderTuning::kMaxHeadlightRadius, "%.2fx");
                ImGui::SetItemTooltip("Radius as a fraction of the visible window width.");
                editDebugSlider_(
                    "Falloff", tuning.m_headlight_falloff, GridRenderTuning::kMinHeadlightFalloff,
                    GridRenderTuning::kMaxHeadlightFalloff, "%.1f");
                ImGui::SetItemTooltip("Higher values concentrate the beam around the centre.");
            }

            if (ImGui::CollapsingHeader("Terrain", ImGuiTreeNodeFlags_DefaultOpen)) {
                editDebugSlider_(
                    "Surface relief", tuning.m_relief_depth, 0.0f, GridRenderTuning::kMaxReliefDepth, "%.2fx");
                editDebugSlider_(
                    "Chipped-rim reach", tuning.m_rim_reach, 0.0f, GridRenderTuning::kMaxRimReach, "%.2fx");
                ImGui::SetItemTooltip("Changes the visible rim without moving collision geometry.");
                editDebugSlider_(
                    "Backdrop contact shadow", tuning.m_backdrop_occlusion, 0.0f,
                    GridRenderTuning::kMaxBackdropOcclusion, "%.2f");
            }

            if (ImGui::CollapsingHeader("Transmission", ImGuiTreeNodeFlags_DefaultOpen)) {
                editDebugSlider_(
                    "Refraction strength", tuning.m_refraction_strength, 0.0f, GridRenderTuning::kMaxRefractionStrength,
                    "%.2fx");
                ImGui::SetItemTooltip("Zero removes backdrop distortion while preserving tint and absorption.");
                editDebugSlider_(
                    "Red/blue split", tuning.m_dispersion_strength, 0.0f, GridRenderTuning::kMaxDispersionStrength,
                    "%.2fx");
                ImGui::SetItemTooltip("Controls colour separation. Zero keeps ordinary refraction.");
                editDebugSlider_(
                    "Subsurface scattering", tuning.m_subsurface_strength, 0.0f,
                    GridRenderTuning::kMaxSubsurfaceStrength, "%.2fx");
                ImGui::SetItemTooltip(
                    "Zero disables subsurface scattering while preserving absorption and refraction.");
            }

            if (ImGui::Button("Reset rendering tuning")) {
                tuning = GridRenderTuning{
                    .m_particle_radius = tuning.m_particle_radius, .m_particle_threshold = tuning.m_particle_threshold};
            }
            ImGui::SetItemTooltip("Restores the default tuning for this session.");
        }

        void drawExposureFusionTuning_(ExposureFusionSettings &fusion, const bool fixed_exposure) {
            ImGui::SeparatorText("Exposure fusion");
            if (fixed_exposure) {
                ImGui::TextDisabled("Requires auto exposure.");
            }

            ImGui::BeginDisabled(fixed_exposure);
            editDebugSlider_("Fusion strength", fusion.m_strength, 0.0f, 1.0f, "%.2f");
            ImGui::SetItemTooltip("Zero keeps global auto exposure and skips local tone mapping.");
            editDebugSlider_(
                "Short exposure (stops)", fusion.m_short_stops, ExposureFusionSettings::kMinShortStops,
                ExposureFusionSettings::kMaxShortStops, "%.2f");
            ImGui::SetItemTooltip("Number of stops below the metered exposure in the shorter bracket.");
            editDebugSlider_(
                "Highlight start", fusion.m_highlight_start, ExposureFusionSettings::kMinHighlightStart,
                ExposureFusionSettings::kMaxHighlightStart, "%.2f");
            ImGui::SetItemTooltip("Metered lightness where fusion begins; raise it to protect more midtones.");
            ImGui::EndDisabled();

            if (ImGui::Button("Reset exposure fusion")) {
                fusion = ExposureFusionSettings{};
            }
        }

        void drawRenderDebug_(ColonyUiState &state, const bool simulation_paused, std::optional<ColonyIntent> &intent) {
            const float fs = ImGui::GetFontSize();
            const float width = std::min(28.0f * fs, ImGui::GetMainViewport()->WorkSize.x);
            ImGui::SetNextWindowSize(ImVec2{width, 0.0f}, ImGuiCond_Always);
            if (not ImGui::BeginPopup("##render_debug")) {
                return;
            }
            PPR_DEFER {
                ImGui::EndPopup();
            };

            if (ImGui::Button("Save screenshot (PNG)")) {
                intent = ColonyIntent{.m_kind = EColonyIntent::save_screenshot};
            }
            ImGui::SetItemTooltip("Writes the presented frame to captures/ and logs the reproduction record.");

            ImGui::SameLine();
            bool running = not simulation_paused;
            if (ImGui::Checkbox("Simulation running", &running)) {
                intent = ColonyIntent{.m_kind = EColonyIntent::pause_toggle};
            }

            if (not ImGui::BeginTabBar("##render_debug_tabs")) {
                return;
            }
            PPR_DEFER {
                ImGui::EndTabBar();
            };
            ImGui::PushItemWidth(fs * 9.0f);
            PPR_DEFER {
                ImGui::PopItemWidth();
            };

            if (ImGui::BeginTabItem("Scene")) {
                if (ImGui::BeginMenu("Overlay")) {
                    for (const auto &entry: lighting_diagnostic_domain.m_entries) {
                        if (ImGui::MenuItem(
                                entry.m_name.data(), nullptr, state.m_world_light.m_diagnostic == entry.m_value)) {
                            state.m_world_light.m_diagnostic = entry.m_value;
                        }
                    }

                    ImGui::EndMenu();
                }

                ImGui::SeparatorText("Frame parts");
                auto &scene = state.m_scene_render_settings;
                ImGui::Checkbox("Background", &scene.m_background);
                ImGui::SetItemTooltip("Hide the scene draw without removing the optical backdrop.");
                ImGui::Checkbox("Terrain (opaque + translucent)", &scene.m_terrain);
                ImGui::SetItemTooltip("Terrain still participates in occupancy, backdrop rejection and lighting.");
                ImGui::Checkbox("Particles (solid/liquid/gas)", &scene.m_particles);
                ImGui::SetItemTooltip("Particle projection, preparation, lighting and terrain retirement continue.");

                ImGui::SeparatorText("Terrain lighting");
                ImGui::Checkbox("Bicubic HRC probes", &scene.m_bicubic_hrc_probes);
                ImGui::SetItemTooltip("Smooths slab-terrain lighting. Off restores bilinear probe sampling.");
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Lighting")) {
                auto &light = state.m_world_light;
                int sky_hour = static_cast<int>(std::clamp(light.m_sky_hour, -1, 23));
                if (ImGui::SliderInt("Sky hour", &sky_hour, -1, 23, "%d", ImGuiSliderFlags_AlwaysClamp)) {
                    light.m_sky_hour = static_cast<i32>(sky_hour);
                }

                ui::editLightingGain(
                    "Sky intensity", light.m_sky_intensity, WorldLightingControls::kMaxSkyIntensity, "%.2fx");
                ui::editLightingAmbientColor("Ambient color", light.m_ambient_color);
                ui::editLightingGain("Ambient intensity", light.m_ambient_intensity, 1.0f, "%.2f");
                ui::editLightingGain(
                    "Diffuse boost", light.m_diffuse_boost, WorldLightingControls::kMaxDiffuseBoost, "%.2f");
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Tuning")) {
                drawGridRenderTuning_(state.m_grid_tuning);
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Physics")) {
                auto &physics = state.m_particle_tuning;
                auto &grid = state.m_grid_tuning;
                ImGui::SeparatorText("Particle simulation");
                editDebugSlider_("Gravity", physics.m_gravity_scale, 0.0f, 3.0f, "%.2fx");
                editDebugSlider_("Fluid viscosity", physics.m_viscosity_scale, 0.0f, 1.0f, "%.2fx");
                ImGui::SetItemTooltip("Scales each liquid's calibrated viscosity.");
                editDebugSlider_("Free travel", physics.m_step_limit, 0.00625f, 0.25f, "%.5f cell/substep");
                ImGui::Text(
                    "%.2f m/s (maximum 0.25 cell/substep = 40 m/s)", 160.0 * static_cast<double>(physics.m_step_limit));
                if (state.m_experimental_contact) {
                    ImGui::TextWrapped(
                        "Experimental contact: free travel is limited after impulses. Relative travel "
                        "including terrain recovery is checked separately.");
                }

                ImGui::SeparatorText("Particle surface");
                editDebugSlider_("Draw radius", grid.m_particle_radius, 0.5f, 2.0f, "%.2fx");
                editDebugSlider_("Density threshold", grid.m_particle_threshold, 0.05f, 0.5f, "%.4f");
                if (ImGui::Button("Reset physics")) {
                    physics = {};
                    grid.m_particle_radius = GridRenderTuning{}.m_particle_radius;
                    grid.m_particle_threshold = GridRenderTuning{}.m_particle_threshold;
                }

                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Post")) {
                int pixel_scale = static_cast<int>(std::clamp(state.m_pixel_scale, 1u, 8u));
                if (ImGui::SliderInt("Pixel scale (1/P)", &pixel_scale, 1, 8, "%d", ImGuiSliderFlags_AlwaysClamp)) {
                    state.m_pixel_scale = static_cast<u32>(pixel_scale);
                }

                ImGui::Checkbox("4× MSAA upsampling", &state.m_msaa_upsampling);
                ImGui::SetItemTooltip("Off renders one sample per resolved pixel without temporal reconstruction.");
                if (not state.m_msaa_upsampling) {
                    ImGui::TextDisabled("1× pixel debug — not the shipping image.");
                }

                ImGui::Checkbox("Bloom", &state.m_post.m_bloom);

                ImGui::SeparatorText("Exposure");
                bool fixed_exposure = not state.m_post.m_auto_exposure;
                if (ImGui::Checkbox("Fixed exposure", &fixed_exposure)) {
                    state.m_post.m_auto_exposure = not fixed_exposure;
                }
                ImGui::SetItemTooltip("Checked disables histogram adaptation; total exposure is exp2(offset).");

                editDebugSlider_("Exposure offset (EV)", state.m_post.m_exposure_ev, -16.0f, 16.0f, "%+.2f");

                drawExposureFusionTuning_(state.m_post_process.m_fusion, fixed_exposure);
                ImGui::EndTabItem();
            }
        }

        // ------------------------------------------------------------------
        // top bar
        // ------------------------------------------------------------------

        /// Simulation/status ribbon with management actions, plus the
        /// build/regenerate popups. Every button dispatches the same intent
        /// as its keyboard shortcut (parity by construction). Returns the
        /// bar height for the side-panel layout.
        float drawTopBar_(
            const ColonyUiView &view, const std::span<const ColonyShortcut> shortcuts,
            std::optional<ColonyIntent> &intent, ColonyUiState &state) {
            const auto &colony = *view.m_colony;

            const ImGuiIO &io = ImGui::GetIO();
            ImGui::SetNextWindowPos(ImVec2{0.0f, 0.0f}, ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2{io.DisplaySize.x, 0.0f}, ImGuiCond_Always);
            // Chrome ribbon: the band itself is transparent and borderless so
            // it never competes with the scene or exposes a box to mis-align
            // against. The controls inside keep their normal raised frames,
            // borders and text colours.
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{8.0f, 4.0f});
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2{6.0f, 3.0f});
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2{6.0f, 0.0f});
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, ui::theme::kPanel.vec4(0.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, ui::theme::kTextPrimary.vec4());
            ImGui::Begin("##topbar", nullptr, kChromeFlags);
            const float fs = ImGui::GetFontSize();
            BarFlow flow{.m_avail = ImGui::GetContentRegionAvail().x, .m_gap = ImGui::GetStyle().ItemSpacing.x};

            ImFont *const heading_font = ui::theme::font(ui::theme::EFont::heading);
            // The logo is sized to fill the row's frame box exactly: a taller
            // heading becomes the row's tallest item, leaving every framed
            // control riding the line's top edge instead of centred in it.
            const float row_text_size = ImGui::GetFrameHeight() - ImGui::GetStyle().FramePadding.y;
            ImGui::PushFont(heading_font, row_text_size);
            ImGui::AlignTextToFramePadding();
            flow.place(plainWidth("PPR"));
            // The ribbon has no backdrop, so the mark carries its own contrast:
            // a dark one-pixel outline plus a short drop shadow keep "PPR"
            // readable over the dark terrain and over the bright sky alike.
            // The outline copies are emitted before the fill, which lands on
            // top of them.
            {
                const ImVec2 cursor = ImGui::GetCursorScreenPos();
                const ImVec2 text_pos{cursor.x, cursor.y + ImGui::GetStyle().FramePadding.y};
                ImDrawList *const draw = ImGui::GetWindowDrawList();
                const ImU32 outline = ImGui::GetColorU32(ui::theme::kCanvas.vec4(0.92f));
                const ImU32 shadow = ImGui::GetColorU32(ui::theme::kCanvas.vec4(0.55f));
                constexpr const char *kLogoLetters{"PPR"};
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 and dy == 0) {
                            continue;
                        }
                        draw->AddText(
                            ImVec2{text_pos.x + static_cast<float>(dx), text_pos.y + static_cast<float>(dy)}, outline,
                            kLogoLetters);
                    }
                }

                draw->AddText(ImVec2{text_pos.x + 0.5f, text_pos.y + 1.5f}, shadow, kLogoLetters);
            }

            ImGui::TextUnformatted("PPR");
            ImGui::PopFont();
            const char *const pause_label = colony.m_paused ? ui::icons::kPlayLabel.data()
                                                            : ui::icons::kPauseLabel.data();
            flow.place(framedWidth(pause_label));
            if (ImGui::Button(pause_label)) {
                intent = ColonyIntent{.m_kind = EColonyIntent::pause_toggle};
            }
            shortcutTip(shortcuts, EColonyIntent::pause_toggle, 0u);

            flow.place(framedWidth(ui::icons::kStepLabel.data()));
            ImGui::BeginDisabled(not colony.m_paused);
            if (ImGui::Button(ui::icons::kStepLabel.data())) {
                intent = ColonyIntent{.m_kind = EColonyIntent::step};
            }
            ImGui::EndDisabled();
            shortcutTip(shortcuts, EColonyIntent::step, 0u);

            flow.place(framedWidth("3x") + fs);
            ImGui::SetNextItemWidth(framedWidth("3x") + fs);
            constexpr const char *speeds[]{"1x", "2x", "3x"};
            int speed = static_cast<int>(colony.m_speed) - 1;
            if (ImGui::Combo("##speed", &speed, speeds, 3)) {
                intent = ColonyIntent{.m_arg = static_cast<u32>(speed + 1), .m_kind = EColonyIntent::set_speed};
            }
            ImGui::SetItemTooltip(
                "Targets: 1x = 30 ticks/s | 2x = 60 (normal) | 3x = 90\n"
                "Each tick advances eight particle substeps. Performance shows the achieved rate.");

            char status[128]{};
            std::snprintf(
                status, sizeof(status), "Time %.0fs | %llu colonists", colony.m_simulated_ms / 1000.0,
                static_cast<unsigned long long>(colony.m_agents.size()));
            flow.place(plainWidth(status));
            ImGui::AlignTextToFramePadding();
            ImGui::PushStyleColor(ImGuiCol_Text, ui::theme::kTextSecondary.vec4());
            ImGui::TextUnformatted(status);
            ImGui::PopStyleColor();

            if (view.m_service_door_available) {
                const char *const label = view.m_service_door_closed ? "Open service door" : "Close service door";
                flow.place(framedWidth(label));
                ImGui::BeginDisabled(view.m_service_door_pending);
                if (ImGui::Button(label)) {
                    intent = ColonyIntent{.m_kind = EColonyIntent::toggle_service_door};
                }
                ImGui::EndDisabled();

                const char *const lamp_label = view.m_service_lamp_enabled ? "Switch amber lamp off"
                                                                           : "Switch amber lamp on";
                flow.place(framedWidth(lamp_label));
                ImGui::BeginDisabled(view.m_service_door_pending);
                if (ImGui::Button(lamp_label)) {
                    intent = ColonyIntent{.m_kind = EColonyIntent::toggle_service_lamp};
                }
                ImGui::EndDisabled();

                const char *const move_label = view.m_service_lamp_alternate ? "Move lamp to original slot"
                                                                             : "Move lamp to alternate slot";
                flow.place(framedWidth(move_label));
                ImGui::BeginDisabled(view.m_service_door_pending);
                if (ImGui::Button(move_label)) {
                    intent = ColonyIntent{.m_kind = EColonyIntent::move_service_lamp};
                }
                ImGui::EndDisabled();

                if (view.m_service_door_cancelable) {
                    flow.place(framedWidth("Cancel bay change"));
                    if (ImGui::Button("Cancel bay change")) {
                        intent = ColonyIntent{.m_kind = EColonyIntent::cancel_service_door};
                    }
                }
            }

            const auto management = [&](const std::string_view label, const EColonyIntent kind) {
                flow.place(framedWidth(label.data()));
                if (ImGui::Button(label.data())) {
                    intent = ColonyIntent{.m_kind = kind};
                }

                if (kind == EColonyIntent::open_workshop) {
                    observeUiExerciseItem(view.m_exercise, "game_workspace");
                }

                shortcutTip(shortcuts, kind, 0u);
            };

            const float ordinary_gap = flow.m_gap;
            const float management_width = framedWidth(ui::icons::kFolderLabel.data()) +
                                           framedWidth(ui::icons::kSettingsLabel.data()) +
                                           framedWidth(ui::icons::kDebugLabel.data()) +
                                           framedWidth(ui::icons::kChartLabel.data()) +
                                           framedWidth(ui::icons::kHelpLabel.data()) +
                                           framedWidth("Menu") +
                                           5.0f * ordinary_gap;
            if (flow.m_line_w + ordinary_gap + management_width <= flow.m_avail) {
                flow.m_gap = flow.m_avail - flow.m_line_w - management_width;
            }

            management(ui::icons::kFolderLabel, EColonyIntent::open_workshop);
            flow.m_gap = ordinary_gap;
            management(ui::icons::kSettingsLabel, EColonyIntent::toggle_display);

            flow.place(framedWidth(ui::icons::kDebugLabel.data()));
            if (ImGui::Button(ui::icons::kDebugLabel.data())) {
                ImGui::OpenPopup("##render_debug");
            }

            drawRenderDebug_(state, colony.m_paused, intent);

            management(ui::icons::kChartLabel, EColonyIntent::toggle_performance);
            management(ui::icons::kHelpLabel, EColonyIntent::help);

            flow.place(framedWidth("Menu"));
            if (ImGui::Button("Menu")) {
                ImGui::OpenPopup("##utilities");
            }

            if (ImGui::BeginPopup("##utilities")) {
                ImGui::TextDisabled("Seed %llu", static_cast<unsigned long long>(colony.m_seed));
                ImGui::Separator();
                for (const auto item:
                    {std::pair{"Colony", EColonyIntent::open_colony_management},
                        std::pair{"Display", EColonyIntent::toggle_display},
                        std::pair{"Performance", EColonyIntent::toggle_performance},
                        std::pair{"Worldgen Workshop", EColonyIntent::open_workshop},
                        std::pair{"Help", EColonyIntent::help}, std::pair{"New game", EColonyIntent::regenerate},
                        std::pair{"Save world", EColonyIntent::save_world},
                        std::pair{"Open saved world", EColonyIntent::open_world}}) {
                    if (ImGui::MenuItem(item.first)) {
                        intent = ColonyIntent{.m_kind = item.second};
                    }
                }

                ImGui::Separator();
                if (ImGui::MenuItem("Quit")) {
                    intent = ColonyIntent{.m_kind = EColonyIntent::quit};
                }

                ImGui::EndPopup();
            }

            // The reported height must be the drawn window height: deriving it
            // from the cursor and padding missed the border and let the rail
            // below overlap the band.
            const float height = ImGui::GetWindowHeight();
            ImGui::End();
            ImGui::PopStyleColor(2);
            ImGui::PopStyleVar(5);
            return height;
        }

        // ------------------------------------------------------------------
        // inspector
        // ------------------------------------------------------------------

        /// One Inspector read-out row: a key and a read-only value field. The
        /// value renders as a disabled edit control rather than plain text, so
        /// the read-out reads as a compact form; the Inspector window is
        /// input-transparent, so the field can never take the pick the read-out
        /// describes. Keys use the shared secondary text colour: it is authored
        /// for dark surfaces and stays distinguishable from the cream values.
        /// `row` only namespaces the widget ids.
        void fieldRow(const int row, const char *const label, const char *const value) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::PushStyleColor(ImGuiCol_Text, ui::theme::kTextSecondary.vec4());
            ImGui::TextUnformatted(label);
            ImGui::PopStyleColor();
            ImGui::TableNextColumn();

            char buffer[192]{};
            std::snprintf(buffer, sizeof(buffer), "%s", value);
            ImGui::PushID(row);
            ImGui::BeginDisabled();
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
            ImGui::InputText("##value", buffer, sizeof(buffer), ImGuiInputTextFlags_ReadOnly);
            ImGui::EndDisabled();
            ImGui::PopID();
        }

        /// Inspector read-out: the union of the former fixed Inspector panel and
        /// the tool strip's Inspect section. It shows the pinned or pointer
        /// cell with its generated metadata and nearest colonist, then any
        /// selected colonist, as a two-column field table. Pinning stays a
        /// world click and Esc unpins, and Focus/Stop-following live in the
        /// Colony list, so this passive read-out owns no controls and repeats
        /// neither.
        void drawInspector_(const ColonyPresentation &colony, const ColonyUiView &view, ColonyUiState &state) {
            if (not colony.m_has_inspected and not view.m_selected_agent) {
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 18.0f);
                ImGui::TextUnformatted(state.m_instruction.c_str());
                ImGui::PopTextWrapPos();
                return;
            }

            int row = 0;
            char value[192]{};

            if (ImGui::BeginTable("##inspector_fields", 2)) {
                ImGui::TableSetupColumn(
                    "##inspector_label", ImGuiTableColumnFlags_WidthFixed, inspectorLabelColumnWidth());
                ImGui::TableSetupColumn(
                    "##inspector_value", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * kInspectorFieldEm);

                if (colony.m_has_inspected) {
                    const ColonyCellPresentation &cell = colony.m_inspected;

                    std::snprintf(value, sizeof(value), "%u, %u", cell.m_position.m_x, cell.m_position.m_y);
                    fieldRow(row++, "Cell", value);

                    const bool resident = cell.m_presence != ECellPresence::unresident and
                                          cell.m_presence != ECellPresence::unavailable;
                    if (not resident) {
                        fieldRow(row++, "Terrain", "(chunk not resident)");
                    } else if (cell.m_presence == ECellPresence::vacuum) {
                        fieldRow(row++, "Terrain", "Empty");
                    } else {
                        if (cell.m_presence == ECellPresence::invalid_material) {
                            std::snprintf(value, sizeof(value), "invalid material %u", cell.m_material_id);
                        } else {
                            std::snprintf(
                                value, sizeof(value), "%.*s", static_cast<int>(cell.m_material.size()),
                                cell.m_material.data());
                        }

                        fieldRow(row++, "Terrain", value);
                        std::snprintf(value, sizeof(value), "%.1f K", static_cast<double>(cell.m_temperature_k));
                        fieldRow(row++, "Temperature", value);
                    }

                    if (cell.m_generated) {
                        if (not cell.m_biome.empty()) {
                            std::snprintf(
                                value, sizeof(value), "%.*s", static_cast<int>(cell.m_biome.size()),
                                cell.m_biome.data());
                            fieldRow(row++, "Biome", value);
                        }

                        for (const auto feature: cell.m_features) {
                            std::snprintf(
                                value, sizeof(value), "%.*s", static_cast<int>(feature.size()), feature.data());
                            fieldRow(row++, "Feature", value);
                        }

                        if (not cell.m_particle_snapshot_current) {
                            fieldRow(row++, "Particle", "Unavailable; pin to capture");
                        } else if (cell.m_particle) {
                            const ColonyParticlePresentation &particle = *cell.m_particle;
                            std::snprintf(
                                value, sizeof(value), "%llu %.*s", static_cast<unsigned long long>(particle.m_id),
                                static_cast<int>(particle.m_material.size()), particle.m_material.data());
                            fieldRow(row++, "Particle", value);
                            std::snprintf(value, sizeof(value), "%.1f K", particle.m_temperature_k);
                            fieldRow(row++, "Particle temp", value);
                            std::snprintf(value, sizeof(value), "%.6f m3", particle.m_volume_m3);
                            fieldRow(row++, "Volume", value);
                            std::snprintf(value, sizeof(value), "%.6f kg", particle.m_mass_kg);
                            fieldRow(row++, "Mass", value);
                        } else {
                            fieldRow(row++, "Particle", "none");
                        }

                        std::snprintf(
                            value, sizeof(value), "%llu",
                            static_cast<unsigned long long>(cell.m_particle_snapshot_tick));
                        fieldRow(row++, "Particle tick", value);
                    }

                    if (cell.m_nearest) {
                        const AgentSummary &nearest = *cell.m_nearest;
                        std::snprintf(value, sizeof(value), "A%u", keySuffix(nearest.m_key));
                        fieldRow(row++, "Nearby", value);
                        std::snprintf(
                            value, sizeof(value), "%.0f, %.0f", static_cast<double>(nearest.m_x),
                            static_cast<double>(nearest.m_y));
                        fieldRow(row++, "At", value);
                        fieldRow(row++, "Goal", nearest.m_has_plan ? goalName(nearest.m_goal) : "Idle");
                        std::snprintf(value, sizeof(value), "%u", nearest.m_pc);
                        fieldRow(row++, "Action", value);
                        std::snprintf(value, sizeof(value), "%u", nearest.m_replans);
                        fieldRow(row++, "Replans", value);
                    } else {
                        fieldRow(row++, "Nearby", "none");
                    }
                }

                if (view.m_selected_agent) {
                    std::snprintf(value, sizeof(value), "A%u", keySuffix(*view.m_selected_agent));
                    fieldRow(row++, "Colonist", value);
                    std::snprintf(
                        value, sizeof(value), "%llu", static_cast<unsigned long long>(*view.m_selected_agent));
                    fieldRow(row++, "Key", value);
                    fieldRow(row++, "Follow", view.m_following ? "Following" : "Selected");
                }

                ImGui::EndTable();
            }
        }

        // ------------------------------------------------------------------
        // world generation
        // ------------------------------------------------------------------

        void drawWorldGeneration_(
            const ColonyPresentation &colony, ColonyUiState &state, std::optional<ColonyIntent> &intent) {
            const auto &world = colony.m_world;
            if (not world.m_available or not ImGui::CollapsingHeader("World generation")) {
                return;
            }
            // The scale reference for every figure in this section rides the
            // header as a marker instead of an always-visible caption line.
            ImGui::SameLine();
            ui::helpMarker("3 fine cells/metre; reference thickness 1 m");

            const auto &descriptor = world;
            const auto pack = world.m_pack;
            const float label_width = labelColumnWidth();
            char value[96]{};

            if (beginLabelTable("##worldgen_identity", label_width)) {
                textRow("Pack", pack);
                textRow("Profile", descriptor.m_profile);
                std::snprintf(value, sizeof(value), "%u x %u fine cells", kRenderedWorldEdge, kRenderedWorldEdge);
                textRow("Rendered scope", value);
                std::snprintf(value, sizeof(value), "%016llx", static_cast<unsigned long long>(descriptor.m_seed));
                textRow("Seed", value);
                std::snprintf(value, sizeof(value), "%u", descriptor.m_generator_version);
                textRow("Generator", value);
                std::snprintf(
                    value, sizeof(value), "%016llx", static_cast<unsigned long long>(descriptor.m_content_fingerprint));
                textRow("Content", value);
                ImGui::EndTable();
            }

            constexpr std::array<const char *, 5u> phases{
                "Layout", "Features", "Raster", "Initial matter", "Validation"};
            if (beginLabelTable("##worldgen_report", label_width)) {
                for (std::size_t index = 0u; index < phases.size(); ++index) {
                    std::snprintf(value, sizeof(value), "%.3f s", world.m_phase_seconds[index]);
                    textRow(phases[index], value);
                }

                if (world.m_retained_bytes != 0u) {
                    std::snprintf(
                        value, sizeof(value), "%.2f MiB", static_cast<double>(world.m_retained_bytes) / 1048576.0);
                    textRow("Known retained payload", value);
                    for (std::size_t index = 0u; index < phases.size(); ++index) {
                        char label[48]{};
                        std::snprintf(label, sizeof(label), "%s scratch", phases[index]);
                        std::snprintf(
                            value, sizeof(value), "%.2f MiB",
                            static_cast<double>(world.m_scratch_bytes[index]) / 1048576.0);
                        textRow(label, value);
                    }
                }

                ImGui::EndTable();
            }

            if (world.m_retained_bytes != 0u) {
                // Caveat rides a marker; the absent-data message below is an
                // empty-state read-out and stays visible.
                ui::helpMarker("Payload estimates; exclude allocator, task and stack overhead");
            } else {
                noteText("Allocation observations unrecorded (restored checkpoint)");
            }

            if (beginLabelTable("##worldgen_scale", label_width)) {
                std::snprintf(value, sizeof(value), "%llu", static_cast<unsigned long long>(world.m_sites));
                textRow("Sites", value);
                std::snprintf(value, sizeof(value), "%llu", static_cast<unsigned long long>(world.m_features));
                textRow("Features", value);
                std::snprintf(value, sizeof(value), "%llu", static_cast<unsigned long long>(world.m_matter_regions));
                textRow("Initial matter regions", value);
                std::snprintf(value, sizeof(value), "%u", world.m_particles);
                textRow("Persistent particles", value);
                ImGui::EndTable();
            }
            constexpr std::array<const char *, 5u> modes{
                "Textured terrain", "Material IDs", "Biomes", "Temperature", "Current particles"};
            int selected = static_cast<int>(state.m_preview_mode);
            if (ImGui::Combo("Preview", &selected, modes.data(), static_cast<int>(modes.size()))) {
                state.m_preview_mode = static_cast<EGridDiagnosticMode>(selected);
                intent = ColonyIntent{.m_arg = static_cast<u32>(selected), .m_kind = EColonyIntent::select_preview};
            }
            if (state.m_preview_mode == EGridDiagnosticMode::temperature) {
                ImGui::InputFloat("Minimum K", &state.m_temperature_min_k);
                ImGui::InputFloat("Maximum K", &state.m_temperature_max_k);
                if (ImGui::Button("Apply temperature range")) {
                    intent = ColonyIntent{
                        .m_arg = static_cast<u32>(state.m_preview_mode), .m_kind = EColonyIntent::select_preview};
                }
            }
            if (ImGui::Button("Reload content and start new game")) {
                intent = ColonyIntent{.m_kind = EColonyIntent::regenerate};
            }
        }

        // ------------------------------------------------------------------
        // colony section
        // ------------------------------------------------------------------

        /// Colony section: simulation status and the colonist list, followed by collapsed diagnostics —
        /// one row per live summary with a per-row Focus button, the Find
        /// colonist control (same intent as F) and the Stop-follow control
        /// (same intent as Esc) — plus a shortcut pointer derived from the
        /// binding table.
        void drawColonySection_(
            const ColonyPresentation &colony, const ColonyUiView &view, const std::span<const ColonyShortcut> shortcuts,
            ColonyUiState &state, std::optional<ColonyIntent> &intent) {
            ImGui::TextColored(colony.m_paused ? kAmber : kGreen, "%s", colony.m_paused ? "PAUSED" : "RUNNING");
            ImGui::SameLine();
            ImGui::Text("·  %ux", colony.m_speed);

            // Colonists: the two controls first, then one row per live
            // summary. Both controls dispatch intents the keyboard already
            // uses, and both tooltips read from the binding table.
            ImGui::SeparatorText("Colonists");
            const float fs = ImGui::GetFontSize();
            const float gap = fs * 0.4f;
            BarFlow tools{.m_avail = ImGui::GetContentRegionAvail().x, .m_gap = gap};

            // Find: the label's key text comes from the binding table, so
            // the button can never advertise a key that is not bound.
            char find_label[48]{"Find colonist"};
            if (const ColonyShortcut *find_row = findShortcut(shortcuts, EColonyIntent::find_next, 0u);
                find_row != nullptr) {
                std::snprintf(find_label, sizeof(find_label), "Find colonist (%s)", find_row->m_key);
            }

            tools.place(framedWidth(find_label));
            if (ImGui::Button(find_label)) {
                intent = ColonyIntent{.m_kind = EColonyIntent::find_next};
            }
            shortcutTip(shortcuts, EColonyIntent::find_next, 0u);

            // A held edit owns Escape until release or cancellation.
            if (view.m_following) {
                tools.place(framedWidth("Stop following"));
                if (ImGui::Button("Stop following")) {
                    intent = ColonyIntent{.m_kind = EColonyIntent::cancel};
                }
                shortcutTip(shortcuts, EColonyIntent::cancel, 0u);
            }

            ImGui::Spacing();
            const float focus_w = framedWidth("Focus");
            for (const AgentSummary &row: colony.m_agents) {
                const bool selected = view.m_selected_agent == row.m_key;
                const bool hovered = view.m_hovered_agent == row.m_key;

                // O2/rest come from the caller's keyed needs read; an
                // absent read prints honestly instead of a fake number.
                char o2_text[16]{"n/a"};
                char rest_text[16]{"n/a"};
                for (const AgentNeedsRow &needs: view.m_agent_needs) {
                    if (needs.m_key != row.m_key) {
                        continue;
                    }

                    std::snprintf(o2_text, sizeof(o2_text), "%.0f", static_cast<double>(needs.m_o2));
                    std::snprintf(rest_text, sizeof(rest_text), "%.0f", static_cast<double>(needs.m_rest));
                    break;
                }

                const char *prefix = selected ? "> " : "  ";
                char label[192]{};
                if (row.m_has_plan) {
                    std::snprintf(
                        label, sizeof(label), "%sA%u · plan · O2 %s · rest %s · %s · pc %u · replans %u", prefix,
                        keySuffix(row.m_key), o2_text, rest_text, goalName(row.m_goal), row.m_pc, row.m_replans);
                } else {
                    std::snprintf(
                        label, sizeof(label), "%sA%u · idle · O2 %s · rest %s · no plan", prefix, keySuffix(row.m_key),
                        o2_text, rest_text);
                }

                // Row chrome goes down first so the text sits on top: the
                // selected row gets a cyan tint, a "> " prefix and an
                // accent bar in the left gutter; the hovered row (its
                // marker is under the pointer) a faint orange tint. The
                // state therefore reads through symbol, background and
                // accent as well as colour.
                const bool one_line = plainWidth(label) + gap + focus_w <= ImGui::GetContentRegionAvail().x;
                const float row_h = one_line ? std::max(ImGui::GetTextLineHeight(), ImGui::GetFrameHeight())
                                             : ImGui::GetTextLineHeight() +
                                                   ImGui::GetStyle().ItemSpacing.y +
                                                   ImGui::GetFrameHeight();
                const ImVec2 row_min = ImGui::GetCursorScreenPos();
                if (selected or hovered) {
                    const ImVec4 tint = selected ? kSelectedRowBg : kHoveredRowBg;
                    const ImVec2 row_max{row_min.x + ImGui::GetContentRegionAvail().x, row_min.y + row_h};
                    ImGui::GetWindowDrawList()->AddRectFilled(row_min, row_max, ImGui::ColorConvertFloat4ToU32(tint));
                    if (selected) {
                        const ImVec2 bar_min{row_min.x - fs * 0.45f, row_min.y};
                        const ImVec2 bar_max{row_min.x - fs * 0.15f, row_min.y + row_h};
                        ImGui::GetWindowDrawList()->AddRectFilled(
                            bar_min, bar_max, ImGui::ColorConvertFloat4ToU32(kCyan));
                    }
                }

                const bool tinted = selected or hovered;
                if (tinted) {
                    ImGui::PushStyleColor(ImGuiCol_Text, selected ? kCyan : kOrange);
                }
                ImGui::TextWrapped("%s", label);
                if (tinted) {
                    ImGui::PopStyleColor();
                }

                // Unique ID per key: every row's Focus reads the same.
                char focus_label[40]{};
                std::snprintf(
                    focus_label, sizeof(focus_label), "Focus##agent%llu", static_cast<unsigned long long>(row.m_key));
                if (one_line) {
                    ImGui::SameLine(0.0f, gap);
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - focus_w);
                }
                if (ImGui::Button(focus_label)) {
                    // Two-step: `focus_selection` carries no argument, so
                    // the row parks its key in the UI state first and the
                    // caller adopts it through the same selection path a
                    // world click uses before focusing (see the intent's
                    // case in the caller's dispatch).
                    state.m_focus_agent = row.m_key;
                    intent = ColonyIntent{.m_kind = EColonyIntent::focus_selection};
                }
                ImGui::SetItemTooltip("Jump to this colonist and follow it");
            }

            if (ImGui::CollapsingHeader("Diagnostics")) {
                const ColonyPanelCounts &counts = view.m_counts;
                const float label_width = labelColumnWidth();
                char value[96]{};

                if (beginLabelTable("##colony_status", label_width)) {
                    std::snprintf(value, sizeof(value), "%llu", static_cast<unsigned long long>(colony.m_seed));
                    textRow("Seed", value);
                    std::snprintf(value, sizeof(value), "%llu", static_cast<unsigned long long>(colony.m_tick_count));
                    textRow("Tick", value);
                    std::snprintf(value, sizeof(value), "%.1f ms", colony.m_simulated_ms);
                    textRow("Simulated", value);
                    ImGui::EndTable();
                }

                if (beginLabelTable("##colony_counts", label_width)) {
                    std::snprintf(value, sizeof(value), "%u / %u", colony.m_resident_chunks, colony.m_total_chunks);
                    textRow("Chunks", value);
                    std::snprintf(value, sizeof(value), "%u visible", counts.m_visible_tiles);
                    textRow("Tiles", value);
                    std::snprintf(value, sizeof(value), "%u visible", counts.m_visible_chunks);
                    textRow("Chunks", value);
                    std::snprintf(
                        value, sizeof(value), "%u ok / %u partial / %u blocked", counts.m_paths, counts.m_partials,
                        counts.m_blocked);
                    textRow("Paths", value);
                    std::snprintf(value, sizeof(value), "%u active", counts.m_errands);
                    textRow("Errands", value);
                    std::snprintf(value, sizeof(value), "%u cells (wake %u)", counts.m_dug_total, counts.m_wake_radius);
                    textRow("Dug", value);
                    std::snprintf(value, sizeof(value), "%u chunks", counts.m_affected_chunks);
                    textRow("Edits", value);
                    std::snprintf(
                        value, sizeof(value), "%s · highlight %s", counts.m_dig_mode ? "ON" : "off",
                        counts.m_show_highlight ? "ON" : "off");
                    textRow("Dig", value);
                    ImGui::EndTable();
                }
            }

            ImGui::Spacing();
            // Documentation pointer, not a status line: the sentence moves
            // into the marker's tooltip.
            const ColonyShortcut *help_row = findShortcut(shortcuts, EColonyIntent::help, 0u);
            if (help_row != nullptr) {
                char shortcuts_tip[96]{};
                std::snprintf(
                    shortcuts_tip, sizeof(shortcuts_tip), "Shortcuts: press %s for the full list.", help_row->m_key);
                ui::helpMarker(shortcuts_tip);
            }
        }

        // ------------------------------------------------------------------
        // performance
        // ------------------------------------------------------------------

        /// Bounded performance and operational diagnostics for the current view.
        /// Each section is one label/value table under a compact header; the
        /// caveats that used to sit under every table live in the header's help
        /// marker.
        void drawPerformance_(const ColonyUiView &view) {
            const ColonyPerfView &perf = view.m_perf;
            const float label_width = labelColumnWidth();
            char value[96]{};
            char help[256]{};

            std::snprintf(
                help, sizeof(help), "Time between successful surface returns, including repeats. %u-sample ring; %s.",
                perf.m_window_def,
                perf.m_gpu_validation ? "GPU validation on (expect slower frames than Release)"
                                      : "GPU validation off (pass --gpu-validation to enable)");
            sectionHeader("Frame cadence", help);
            if (beginLabelTable("##perf_frame", label_width)) {
                std::snprintf(value, sizeof(value), "%.2f ms", static_cast<double>(perf.m_frame_ms));
                textRow("Last", value);
                std::snprintf(value, sizeof(value), "%.2f ms", static_cast<double>(perf.m_avg_frame_ms));
                textRow("Avg (since launch)", value);
                std::snprintf(value, sizeof(value), "%.2f ms", static_cast<double>(perf.m_max_frame_ms));
                textRow("Max (since launch)", value);
                std::snprintf(
                    value, sizeof(value), "main %.2f ms · render (lane) %.2f ms", static_cast<double>(perf.m_main_ms),
                    static_cast<double>(perf.m_render_ms));
                textRow("Latest CPU", value);
                std::snprintf(
                    value, sizeof(value), "%llu since launch", static_cast<unsigned long long>(perf.m_frames));
                textRow("Frames", value);
                std::snprintf(
                    value, sizeof(value), "min %.2f · p50 %.2f · p95 %.2f · p99 %.2f · max %.2f ms",
                    static_cast<double>(perf.m_min_ms), static_cast<double>(perf.m_p50_ms),
                    static_cast<double>(perf.m_p95_ms), static_cast<double>(perf.m_p99_ms),
                    static_cast<double>(perf.m_window_max_ms));
                textRow("Window", value);
                if (perf.m_budget_ms > 0.0f) {
                    std::snprintf(
                        value, sizeof(value), "%llu in window above %.2f ms",
                        static_cast<unsigned long long>(perf.m_over_budget), static_cast<double>(perf.m_budget_ms));
                    textRow("Over", value);
                } else {
                    textRow("Budget", "No known deadline · charts use 60 Hz reference");
                }
                std::snprintf(
                    value, sizeof(value), "%llu/%u in window", static_cast<unsigned long long>(perf.m_window_samples),
                    perf.m_window_def);
                textRow("Samples", value);
                ImGui::EndTable();
            }

            sectionHeader(
                "World latency",
                "First successful present return per matched tick in the last reporting window. "
                "Stage means exclude repeats, input before commit and display scanout. Acquire is part of present.");
            if (beginLabelTable("##perf_latency", label_width)) {
                if (perf.m_matches == 0u) {
                    textRow("Commit to return", "No matched ticks");
                } else {
                    std::snprintf(
                        value, sizeof(value), "avg %.2f · p95 %.2f ms · %u ticks",
                        static_cast<double>(perf.m_latency_ms), static_cast<double>(perf.m_latency_p95_ms),
                        perf.m_matches);
                    textRow("Commit to return", value);

                    std::snprintf(
                        value, sizeof(value), "enqueue %.2f · queue %.2f · prepare %.2f ms",
                        static_cast<double>(perf.m_admit_ms), static_cast<double>(perf.m_queue_ms),
                        static_cast<double>(perf.m_prepare_ms));
                    textRow("Before present", value);

                    std::snprintf(
                        value, sizeof(value), "%.2f ms · includes %.2f ms acquire",
                        static_cast<double>(perf.m_present_ms), static_cast<double>(perf.m_acquire_ms));
                    textRow("Present CPU", value);
                }
                ImGui::EndTable();
            }

            sectionHeader(
                "Surface fences",
                "All timed surface submits, including repeats. Mean time from submit start to the first "
                "retirement sweep seeing completion. The detection delay is bounded, not directly measured.");
            if (beginLabelTable("##perf_fences", label_width)) {
                if (perf.m_fences == 0u) {
                    textRow("Fence observed", "No retired samples");
                } else {
                    std::snprintf(
                        value, sizeof(value), "%.2f ms · %u submits", static_cast<double>(perf.m_fence.m_observed_ms),
                        perf.m_fences);
                    textRow("Fence observed", value);

                    std::snprintf(
                        value, sizeof(value), "%.2f to %.2f ms", static_cast<double>(perf.m_fence.m_lower_ms),
                        static_cast<double>(perf.m_fence.m_observed_ms));
                    textRow("Signal bounds", value);

                    std::snprintf(
                        value, sizeof(value), "at most %.2f ms",
                        static_cast<double>(perf.m_fence.m_observed_ms - perf.m_fence.m_lower_ms));
                    textRow("Detection lag", value);
                }
                ImGui::EndTable();
            }

            sectionHeader("Simulation", "Simulated time, not CPU cost. Ticks and sim time restart on regen.");
            if (beginLabelTable("##perf_simulation", label_width)) {
                std::snprintf(value, sizeof(value), "%u ticks/s", perf.m_requested_hz);
                textRow("Requested", value);
                std::snprintf(value, sizeof(value), "%.1f ticks/s (wall clock)", perf.m_tick_hz);
                textRow("Completed", perf.m_statistics_stale ? "—" : value);
                std::snprintf(value, sizeof(value), "%.2f game s/s", perf.m_game_rate);
                textRow("Game clock", perf.m_statistics_stale ? "—" : value);

                std::snprintf(
                    value, sizeof(value), "%u held + %.2f deferred", perf.m_held_slices, perf.m_deferred_ticks);
                textRow("Debt (ticks)", value);

                std::snprintf(value, sizeof(value), "%llu", static_cast<unsigned long long>(perf.m_tick_count));
                textRow("Ticks", value);
                std::snprintf(value, sizeof(value), "%.1f ms", static_cast<double>(perf.m_sim_ms));
                textRow("Simulated", value);
                if (perf.m_stalled) {
                    textRow("State", "Stalled");
                } else if (perf.m_paused or perf.m_statistics_stale) {
                    textRow("State", perf.m_paused ? "Paused" : "Measuring");
                } else if (not perf.m_rate_limited) {
                    textRow("State", "Running");
                } else {
                    // Name the unmet rate: a stalled mode must never read as success.
                    std::snprintf(
                        value, sizeof(value), "Slowed: %.0f of %u ticks/s", perf.m_tick_hz, perf.m_requested_hz);
                    textRow("State", value);
                }
                std::snprintf(value, sizeof(value), "%ux", perf.m_speed);
                textRow("Selected speed", value);
                ImGui::EndTable();
            }

            sectionHeader(
                "Presentation",
                "Rates over the last completed second. Live scenes can show the same tick more than once.");
            if (beginLabelTable("##perf_presentation", label_width)) {
                std::snprintf(
                    value, sizeof(value), "%.1f updates/s · %.1f drops/s", static_cast<double>(perf.m_client_hz),
                    static_cast<double>(perf.m_drop_hz));
                textRow("Client", value);
                std::snprintf(
                    value, sizeof(value), "%.1f live · %.1f redraw · %.1f repeat", static_cast<double>(perf.m_live_hz),
                    static_cast<double>(perf.m_redraw_hz), static_cast<double>(perf.m_repeat_hz));
                textRow("Pictures/s", value);
                std::snprintf(value, sizeof(value), "%.1f changes/s", static_cast<double>(perf.m_world_hz));
                textRow("Visible world", value);

                std::snprintf(value, sizeof(value), "%u / %u chunks", perf.m_submitted_chunks, perf.m_total_chunks);
                textRow("Submitted", value);
                std::snprintf(value, sizeof(value), "%u tiles", perf.m_staged_tiles);
                textRow("Staged", value);
                std::snprintf(value, sizeof(value), "%u tiles", perf.m_cached_tiles);
                textRow("Cached", value);
                std::snprintf(value, sizeof(value), "%u chunks", perf.m_last_edit_chunks);
                textRow("Last edit", value);
                std::snprintf(value, sizeof(value), "%u chunks", perf.m_dirty_chunks);
                textRow("Dirty", value);
                ImGui::EndTable();
            }

            sectionHeader(
                "Work queue", "Backlog now, counters this world. Pending is issued minus applied - an upper bound.");
            if (beginLabelTable("##perf_work", label_width)) {
                std::snprintf(value, sizeof(value), "%u live", perf.m_live_errands);
                textRow("Errands", value);
                std::snprintf(value, sizeof(value), "%llu", static_cast<unsigned long long>(perf.m_dig_issued));
                textRow("Dig issued", value);
                std::snprintf(
                    value, sizeof(value), "%llu pending", static_cast<unsigned long long>(perf.m_dig_pending_est));
                textRow("Dig wait", value);
                ImGui::EndTable();
            }
        }

        // ------------------------------------------------------------------
        // Construction and action feedback
        // ------------------------------------------------------------------

        void drawBuildContext_(
            const ColonyPresentation &colony, const ColonyPreviewView &preview, const EColonyTool tool,
            std::optional<ColonyIntent> &intent, const bool compact) {
            const auto select = [&](const char *label, const EColonyTool choice) {
                if (ImGui::RadioButton(label, choice == tool)) {
                    intent = ColonyIntent{.m_arg = static_cast<u32>(choice), .m_kind = EColonyIntent::select_tool};
                }

                ImGui::SetItemTooltip("%s", gestureText(choice));
            };

            if (not compact or not preview.m_active) {
                select("Wall", EColonyTool::build_wall);
                ImGui::SameLine();
                select("Lamp", EColonyTool::build_lamp);
                ImGui::SameLine();
                select("Demolish", EColonyTool::demolish);
                if (compact) {
                    ImGui::SameLine();
                    if (ImGui::SmallButton("X##close_build")) {
                        intent = ColonyIntent{
                            .m_arg = static_cast<u32>(EColonyTool::none), .m_kind = EColonyIntent::select_tool};
                    }

                    return;
                }
            }

            if (preview.m_active) {
                if (preview.m_reason[0] != '\0') {
                    ImGui::TextColored(kAmber, "%s", preview.m_reason);
                    return;
                }

                ImGui::Text("Release to queue %u × %u", preview.m_width, preview.m_height);
                if (preview.m_clamped_x or preview.m_clamped_y) {
                    ImGui::TextColored(
                        kAmber, "Clipped to %u cells on %s", kMaxFootprintEdge,
                        preview.m_clamped_x and preview.m_clamped_y ? "both axes"
                        : preview.m_clamped_x                       ? "X"
                                                                    : "Y");
                }
            } else {
                ImGui::TextUnformatted(
                    tool == EColonyTool::demolish ? "Drag to remove cells. Esc cancels."
                                                  : "Click or drag to queue. Esc cancels.");
                if (colony.m_has_hover) {
                    drawCellLine(colony.m_hover);
                }
            }
        }

        void drawNotice_(
            const ColonyNotice &notice, std::optional<ColonyIntent> &intent, const float rail,
            ColonyToolChrome &chrome) {
            if (not notice.visible()) {
                return;
            }

            const auto size = ImGui::GetIO().DisplaySize;
            const float fs = ImGui::GetFontSize();
            const float width = std::min(fs * 31.0f, std::max(1.0f, size.x - rail - fs));
            ImGui::SetNextWindowPos({size.x - fs * 0.5f, size.y - fs * 0.5f}, ImGuiCond_Always, {1.0f, 1.0f});
            ImGui::SetNextWindowSize({width, 0.0f});
            ImGui::SetNextWindowBgAlpha(0.96f);
            if (ImGui::Begin("##action_result", nullptr, kChromeFlags | ImGuiWindowFlags_AlwaysAutoResize)) {
                chrome = currentToolChrome_();
                if (notice.m_pending_interaction) {
                    ImGui::TextColored(kAmber, "Pending");
                } else {
                    ImGui::TextColored(notice.m_error ? kRed : kGreen, "%s", notice.m_error ? "Not applied" : "Result");
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Dismiss")) {
                    intent = ColonyIntent{.m_kind = EColonyIntent::dismiss_notice};
                }

                if (notice.m_error) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s #%d", notice.m_error.category().name(), notice.m_error.value());
                }

                ImGui::TextWrapped("%s", notice.m_text.c_str());
            }

            ImGui::End();
        }

        // ------------------------------------------------------------------
        // Selected tool and colony management
        // ------------------------------------------------------------------

        void drawColonySummary_(
            const ColonyPresentation &colony, const ColonyUiView &view, const std::span<const ColonyShortcut> shortcuts,
            ColonyUiState &state, std::optional<ColonyIntent> &intent, const float top, const float rail,
            ColonyToolChrome &chrome) {
            if (not colonyContextPanelVisible(state)) {
                return;
            }

            const bool management = state.m_tool == EColonyTool::inspect and state.m_colony_open;
            const bool building = buildAction(state.m_tool).has_value();
            const auto &io = ImGui::GetIO();
            const float fs = ImGui::GetFontSize();
            const float width = std::min(fs * 22.0f, std::max(fs * 8.0f, io.DisplaySize.x - rail - fs));
            const float maximum_height = std::max(1.0f, io.DisplaySize.y - top - fs);
            const bool compact = building and maximum_height < fs * 20.0f;
            const auto condition = building ? ImGuiCond_Always : ImGuiCond_FirstUseEver;
            ImGui::SetNextWindowPos({rail + fs * 0.5f, compact ? top : top + fs * 0.5f}, condition);
            ImGui::SetNextWindowSize({width, building ? 0.0f : maximum_height * 0.75f}, condition);
            ImGui::SetNextWindowSizeConstraints(
                ImVec2{fs * 12.0f, building ? 0.0f : fs * 8.0f}, ImVec2{io.DisplaySize.x, maximum_height});

            ImGuiWindowFlags flags = ImGuiWindowFlags_NoFocusOnAppearing |
                                     ImGuiWindowFlags_NoCollapse |
                                     ImGuiWindowFlags_NoDocking;
            if (building) {
                flags |= ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_AlwaysAutoResize;
            }

            if (compact) {
                flags |= ImGuiWindowFlags_NoTitleBar;
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{fs * 0.5f, fs * 0.15f});
            }

            const char *const title = building                      ? "Build###build_context"
                                      : management                  ? "Colony###colony_summary"
                                      : isTerrainTool(state.m_tool) ? "Terrain###colony_summary"
                                                                    : "Tool context###colony_summary";
            ImGui::SetNextWindowBgAlpha(ui::theme::kFloatingPanelAlpha);
            // The title bar is the panel's one header: push the heading face
            // for Begin only, so the body draws on the current face.
            ui::WindowTitleFont title_font{};
            bool panel_open = true;
            const bool visible = ImGui::Begin(title, &panel_open, flags);
            title_font.close();
            if (compact) {
                ImGui::PopStyleVar();
            }

            chrome = currentToolChrome_();
            if (visible and building) {
                drawBuildContext_(colony, view.m_preview, state.m_tool, intent, compact);
            } else if (visible) {
                drawToolFeedback_(colony, view, state, intent);
                if (management) {
                    drawColonySection_(colony, view, shortcuts, state, intent);
                    drawWorldGeneration_(colony, state, intent);
                }
            }

            ImGui::End();
            if (not panel_open) {
                state.m_colony_open = false;
                intent = ColonyIntent{
                    .m_arg = static_cast<u32>(EColonyTool::none), .m_kind = EColonyIntent::select_tool};
            }
        }

        /// Cursor Inspector: a tiny dark tooltip that follows the pointer while
        /// the Inspect tool is active. It is deliberately input-transparent -
        /// pinning is a world click and Esc unpins - so the read-out can sit
        /// under the pointer without stealing the pick it describes. Any other
        /// tool hides it, keeping the world clear.
        void drawInspectorWindow_(const ColonyPresentation &colony, const ColonyUiView &view, ColonyUiState &state) {
            if (state.m_tool != EColonyTool::inspect) {
                return;
            }
            // Keep the world read-out out of any open menu or modal: it would
            // otherwise be drawn across the popup under the same pointer.
            if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
                return;
            }

            // The read-out exists only for something it can describe: a pinned
            // cell, or the terrain under the pointer. A pointer over a panel
            // describes no cell, so the tooltip stays out of the way instead of
            // covering the controls it would float over.
            const bool pinned = state.m_pinned.has_value();
            const bool over_terrain = view.m_hover.m_world and not view.m_hover.m_over_ui;
            if (not pinned and not over_terrain) {
                return;
            }

            // The whole read-out binds to the compact face: the anchor offset,
            // the label column, the value fields and the window padding all
            // derive from GetFontSize(), so one push shrinks them together.
            ImFont *const readout_font = ui::theme::font(ui::theme::EFont::tiny);
            ImGui::PushFont(readout_font, readout_font->LegacySize);

            const ImGuiIO &io = ImGui::GetIO();
            const float fs = ImGui::GetFontSize();
            // A pinned read-out is anchored to its cell's projected position,
            // so it tracks the cell across pan/zoom; a cell the camera has left
            // falls back to the pointer. An unpinned read-out follows the
            // pointer. Either way the anchor flips near the viewport edges so
            // the read-out stays on screen instead of hanging off the frame.
            const bool have_anchor = pinned and view.m_pinned_screen.has_value();
            const ImVec2 anchor = have_anchor ? ImVec2{view.m_pinned_screen->m_x, view.m_pinned_screen->m_y}
                                              : ImVec2{io.MousePos.x, io.MousePos.y};
            const bool flip_x = anchor.x > io.DisplaySize.x * 0.6f;
            const bool flip_y = anchor.y > io.DisplaySize.y * 0.6f;
            ImGui::SetNextWindowPos(
                ImVec2{anchor.x + (flip_x ? -fs * 0.75f : fs * 0.75f), anchor.y + (flip_y ? -fs * 0.75f : fs * 0.75f)},
                ImGuiCond_Always, ImVec2{flip_x ? 1.0f : 0.0f, flip_y ? 1.0f : 0.0f});
            ImGui::SetNextWindowSizeConstraints(ImVec2{fs * 14.0f, 0.0f}, ImVec2{fs * 26.0f, io.DisplaySize.y});

            // The read-out is its own dark surface: a translucent deep canvas
            // with cream text, so it reads over bright terrain without turning
            // into a light tooltip.
            ImGui::PushStyleColor(ImGuiCol_WindowBg, ui::theme::kCanvas.vec4(kInspectorSurfaceAlpha));
            ImGui::PushStyleColor(ImGuiCol_Text, ui::theme::kTextPrimary.vec4());
            ImGui::PushStyleColor(ImGuiCol_TextDisabled, ui::theme::kTextSecondary.vec4(0.92f));
            // Value fields inset with the raised surface and let the single
            // control border carry the field outline; a bright frame would
            // out-shout the dimmed read-only text.
            ImGui::PushStyleColor(ImGuiCol_FrameBg, ui::theme::kRaised.vec4());
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{fs * 0.6f, fs * 0.45f});
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2{fs * 0.35f, fs * 0.15f});
            ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2{fs * 0.25f, fs * 0.12f});
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
            if (ImGui::Begin("Inspector", nullptr, kInspectorFlags)) {
                drawInspector_(colony, view, state);
            }

            ImGui::End();
            ImGui::PopStyleVar(4);
            ImGui::PopStyleColor(4);
            ImGui::PopFont();
        }

        struct PerformanceWindowContext {
            const ColonyUiView &m_view;
            std::optional<ColonyIntent> &m_intent;
        };

        void drawPerformanceDetails_(void *const context) {
            auto &ctx = *static_cast<PerformanceWindowContext *>(context);
            drawPerformance_(ctx.m_view);

            ImGui::SeparatorText("Visual reproduction");
            if (not ctx.m_view.m_reproduction_text.empty()) {
                std::string text{ctx.m_view.m_reproduction_text};
                const float block_height = 5.0f * ImGui::GetTextLineHeight() + 2.0f * ImGui::GetStyle().FramePadding.y;
                ImGui::InputTextMultiline(
                    "##performance_reproduction", text.data(), text.size() + 1u, ImVec2{-1.0f, block_height},
                    ImGuiInputTextFlags_ReadOnly);
                ImGui::SetItemTooltip("Select and copy this block when reporting a visual issue.");
            }
        }

        void drawPerformanceToolbarTail_(void *const context) {
            auto &ctx = *static_cast<PerformanceWindowContext *>(context);
            const auto &view = ctx.m_view;
            ImGui::BeginDisabled(
                view.m_screenshot == ui::EScreenshotState::pending or
                view.m_screenshot == ui::EScreenshotState::unavailable);
            if (ImGui::Button("\uf0c7 Screenshot###performance_screenshot")) {
                ctx.m_intent = ColonyIntent{.m_kind = EColonyIntent::save_screenshot};
                ImGui::OpenPopup("Screenshot###performance_screenshot_modal");
            }
            ImGui::EndDisabled();
            if (view.m_screenshot == ui::EScreenshotState::unavailable) {
                ImGui::SetItemTooltip("Screenshot capture is unavailable in this session.");
            }
        }

        void drawScreenshotModal_(const ColonyUiView &view) {
            if (not ImGui::BeginPopupModal(
                    "Screenshot###performance_screenshot_modal", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
                return;
            }

            switch (view.m_screenshot) {
                case ui::EScreenshotState::pending: ImGui::TextDisabled("Saving screenshot..."); break;
                case ui::EScreenshotState::failed: ImGui::TextDisabled("Screenshot failed; see the log."); break;
                case ui::EScreenshotState::unavailable:
                    ImGui::TextDisabled("Screenshot capture is unavailable in this session.");
                    break;
                case ui::EScreenshotState::ready:
                    if (view.m_saved_screenshot_path.empty()) {
                        ImGui::TextDisabled("Screenshot is ready.");
                    } else {
                        ImGui::TextUnformatted("Saved PNG");
                        std::string path{view.m_saved_screenshot_path};
                        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 34.0f);
                        ImGui::InputText(
                            "##performance_screenshot_path", path.data(), path.size() + 1u,
                            ImGuiInputTextFlags_ReadOnly);
                        if (ImGui::Button("Copy path")) {
                            ImGui::SetClipboardText(path.c_str());
                        }
                    }
                    break;
            }

            if (ImGui::Button("Close")) {
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }

        void drawPerformanceWindow_(
            const ColonyUiView &view, ColonyUiState &state, const float top, std::optional<ColonyIntent> &intent) {
            if (not state.m_performance_open) {
                return;
            }

            const auto &io = ImGui::GetIO();
            const float fs = ImGui::GetFontSize();
            const float width = std::min(940.0f, io.DisplaySize.x);
            const float height = std::max(1.0f, std::min(700.0f, io.DisplaySize.y - top - fs));
            ImGui::SetNextWindowPos(
                ImVec2{std::max(0.0f, io.DisplaySize.x - width - fs * 0.5f), top + fs * 0.5f}, ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowSize(ImVec2{width, height}, ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowBgAlpha(ui::theme::kFloatingPanelAlpha);
            // The title bar is the panel's one header: push the heading face
            // for Begin only, so the body draws on the current face.
            ui::WindowTitleFont title_font{};
            const bool visible = ImGui::Begin(
                "Performance", &state.m_performance_open, ImGuiWindowFlags_NoFocusOnAppearing);
            title_font.close();
            if (visible) {
                // Keep a saved size/position on screen without forcing a width
                // (the panel stays resizable and scrolls when narrowed).
                const ImVec2 position = ImGui::GetWindowPos();
                const ImVec2 size = ImGui::GetWindowSize();
                const float clamped_x = std::clamp(position.x, 0.0f, std::max(0.0f, io.DisplaySize.x - size.x));
                const float clamped_y = std::clamp(position.y, 0.0f, std::max(0.0f, io.DisplaySize.y - size.y));
                if (clamped_x != position.x or clamped_y != position.y) {
                    ImGui::SetWindowPos(ImVec2{clamped_x, clamped_y});
                }

                if (view.m_performance != nullptr) {
                    PerformanceWindowContext context{view, intent};
                    view.m_performance->drawContents(
                        &drawPerformanceDetails_, &context, &drawPerformanceToolbarTail_, &context);
                } else {
                    drawPerformance_(view);
                }
                drawScreenshotModal_(view);
            }

            ImGui::End();
        }

        float drawToolRail_(
            const ColonyUiView &view, const std::span<const ColonyShortcut> shortcuts, ColonyUiState &state,
            std::optional<ColonyIntent> &intent, const float top, ColonyToolChrome &chrome) {
            const auto &io = ImGui::GetIO();
            const float fs = ImGui::GetFontSize();
            constexpr std::array tools{
                EColonyTool::inspect, EColonyTool::terrain_add, EColonyTool::build_wall, EColonyTool::demolish,
                EColonyTool::push, EColonyTool::pull, EColonyTool::spawn, EColonyTool::destroy};
            constexpr std::array glyphs{
                ui::icons::kInspect, ui::icons::kMountain, ui::icons::kCubes, ui::icons::kDemolish, ui::icons::kPush,
                ui::icons::kPull, ui::icons::kSpawn, ui::icons::kDestroy};
            const auto &style = ImGui::GetStyle();
            const float tool_count = static_cast<float>(tools.size());
            const float padding = fs * 0.25f;
            const float frame = (padding + style.WindowBorderSize) * 2.0f;
            const float gaps = style.ItemSpacing.y * static_cast<float>(tools.size() - 1u);
            const float available_height = std::max(1.0f, io.DisplaySize.y - top);
            const float button_size = std::max(
                1.0f, std::floor(std::min(fs * 2.25f, (available_height - frame - gaps) / tool_count)));
            const float button_width = button_size;
            const float width = std::min(button_width + frame, io.DisplaySize.x);
            const float height = button_size * tool_count + gaps + frame;

            ImGui::SetNextWindowPos(ImVec2{0.0f, top}, ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2{width, height}, ImGuiCond_Always);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{padding, padding});
            ImGui::Begin("##tool_rail", nullptr, kChromeFlags);
            chrome = currentToolChrome_();

            for (std::size_t index = 0u; index < tools.size(); ++index) {
                const auto tool = tools[index];
                const bool terrain = tool == EColonyTool::terrain_add;
                // The menu-selected lamp is still a Build tool: the Build
                // button owns its menu entry, so it stays highlighted while
                // the lamp is active and pressing it reopens the menu.
                const bool selected = (terrain ? isTerrainTool(state.m_tool) : state.m_tool == tool) or
                                      (tool == EColonyTool::build_wall and state.m_tool == EColonyTool::build_lamp);
                const auto icon = tool == EColonyTool::inspect      ? ui::icons::kInspectLabel
                                  : terrain                         ? ui::icons::kTerrainLabel
                                  : tool == EColonyTool::build_wall ? ui::icons::kCubesLabel
                                  : tool == EColonyTool::demolish   ? ui::icons::kDemolishLabel
                                  : tool == EColonyTool::push       ? ui::icons::kPushLabel
                                  : tool == EColonyTool::pull       ? ui::icons::kPullLabel
                                  : tool == EColonyTool::spawn      ? ui::icons::kSpawnLabel
                                                                    : ui::icons::kDestroyLabel;
                char label[48]{};
                std::snprintf(label, sizeof(label), "###tool%u", static_cast<u32>(tool));
                if (selected) {
                    ImGui::PushStyleColor(ImGuiCol_Button, ui::theme::kAccent.vec4());
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ui::theme::kAccentHover.vec4());
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ui::theme::kAccentActive.vec4());
                }

                ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, selected ? 2.0f : 1.0f);
                const bool pressed = ImGui::Button(
                    terrain ? "###terrain_rail" : label, ImVec2{button_width, button_size});
                ImGui::PopStyleVar();
                if (selected) {
                    ImGui::PopStyleColor(3);
                }

                // Centre visible glyph bounds rather than font advance and
                // line height. Reacquire the bake after any font/DPI rebuild.
                ImFont *const font = ImGui::GetFont();
                ImFontBaked *const baked = font->GetFontBaked(fs);
                const auto *const glyph = baked->FindGlyph(static_cast<ImWchar>(glyphs[index]));
                if (glyph and glyph->Visible) {
                    const ImVec2 minimum = ImGui::GetItemRectMin();
                    const ImVec2 maximum = ImGui::GetItemRectMax();
                    const float scale = fs / baked->Size;
                    const ImVec2 position{
                        std::round((minimum.x + maximum.x - (glyph->X0 + glyph->X1) * scale) * 0.5f),
                        std::round((minimum.y + maximum.y - (glyph->Y0 + glyph->Y1) * scale) * 0.5f)};
                    const ImVec4 clip{minimum.x, minimum.y, maximum.x, maximum.y};

                    ImGui::GetWindowDrawList()->AddText(
                        font, fs, position, ImGui::GetColorU32(ImGuiCol_Text), icon.data(), icon.data() + 3u, 0.0f,
                        &clip);
                }

                const auto kind = tool == EColonyTool::build_wall ? EColonyIntent::open_build_menu
                                                                  : EColonyIntent::select_tool;
                const u32 argument = kind == EColonyIntent::select_tool
                                         ? static_cast<u32>(terrain ? state.m_terrain_tool : tool)
                                         : 0u;
                const u32 shortcut_argument = terrain ? static_cast<u32>(EColonyTool::terrain_delete) : argument;
                if (terrain) {
                    observeUiExerciseItem(view.m_exercise, "terrain_rail", {}, selected);
                }

                shortcutTip(shortcuts, kind, shortcut_argument);
                if (ImGui::IsItemHovered() and findShortcut(shortcuts, kind, shortcut_argument) == nullptr) {
                    ImGui::SetTooltip(
                        "%s", terrain                           ? "Terrain"
                              : tool == EColonyTool::build_wall ? "Build"
                                                                : toolName(tool));
                }

                if (pressed) {
                    // Pressing the active tool again hides its context panel.
                    const u32 selected_argument = kind == EColonyIntent::select_tool and selected
                                                      ? static_cast<u32>(EColonyTool::none)
                                                      : argument;
                    intent = ColonyIntent{.m_arg = selected_argument, .m_kind = kind};
                }
            }

            // Both the visible Build button and B request this popup in its owning window.
            if (state.m_build_menu_open) {
                state.m_build_menu_open = false;
                ImGui::OpenPopup("Build tools");
            }

            if (ImGui::BeginPopup("Build tools")) {
                if (ImGui::MenuItem("Wall")) {
                    intent = ColonyIntent{
                        .m_arg = static_cast<u32>(EColonyTool::build_wall), .m_kind = EColonyIntent::select_tool};
                }

                if (ImGui::MenuItem("Lamp")) {
                    intent = ColonyIntent{
                        .m_arg = static_cast<u32>(EColonyTool::build_lamp), .m_kind = EColonyIntent::select_tool};
                }

                if (ImGui::MenuItem("Demolish")) {
                    intent = ColonyIntent{
                        .m_arg = static_cast<u32>(EColonyTool::demolish), .m_kind = EColonyIntent::select_tool};
                }

                ImGui::EndPopup();
            }

            ImGui::End();
            ImGui::PopStyleVar();
            // ImGui can enlarge a narrow rail to its scaled window minimum.
            return chrome.m_max.x;
        }

        /// Reopenable help window: every key row comes from the binding
        /// table, and camera/tool copy names a key only by reading that same
        /// table (through `boundKey`), so Help cannot drift from the actual
        /// bindings. The first-run block stays until dismissed and lives for
        /// this session only; the window itself reopens from Menu > Help
        /// or F1 whenever the player wants the reference back.
        void drawHelpWindow_(
            const std::span<const ColonyShortcut> shortcuts, ColonyUiState &state,
            std::optional<ColonyIntent> &intent) {
            if (not state.m_help_open) {
                return;
            }

            const float fs = ImGui::GetFontSize();
            game::ui::prepareUtilityWindow(fs * 42.0f, fs * 36.0f);
            ImGui::SetNextWindowBgAlpha(ui::theme::kFloatingPanelAlpha);
            // The title bar is the panel's one header: push the heading face
            // for Begin only, so the body draws on the current face.
            ui::WindowTitleFont title_font{};
            ImGui::Begin("Help", nullptr, ImGuiWindowFlags_NoDocking);
            title_font.close();

            if (not state.m_intro_dismissed) {
                ImGui::SeparatorText("First run");
                ImGui::TextDisabled(
                    "Pick a tool (%s inspect, %s dig, %s build menu), then click or drag the world.",
                    boundKey(shortcuts, EColonyIntent::select_tool, static_cast<u32>(EColonyTool::inspect)),
                    boundKey(shortcuts, EColonyIntent::select_tool, static_cast<u32>(EColonyTool::terrain_delete)),
                    boundKey(shortcuts, EColonyIntent::open_build_menu, 0u));
                ImGui::TextDisabled("Colonists keep working while you play.");
                ImGui::TextDisabled(
                    "%s shows the chunk grid, %s the edit highlight.",
                    boundKey(shortcuts, EColonyIntent::toggle_grid_overlay, 0u),
                    boundKey(shortcuts, EColonyIntent::toggle_edit_highlight, 0u));
                ImGui::TextDisabled(
                    "Reopen this window any time: Menu > Help, or %s.", boundKey(shortcuts, EColonyIntent::help, 0u));
                if (ImGui::SmallButton("Got it")) {
                    state.m_intro_dismissed = true;
                }
                ImGui::Spacing();
            }

            ImGui::SeparatorText("Camera");
            const float label_width = labelColumnWidth();
            if (beginLabelTable("##help_camera", label_width)) {
                textRow("MMB drag", "pan the camera");
                textRow("Wheel", "zoom in and out");
                textRow("Focus", "Inspector: jump to the selected colonist and follow it");
                textRow("Stop following", "colony list, or Esc: hand the camera back");
                textRow("Find colonist", "selects only - press Focus to follow");
                ImGui::EndTable();
            }

            ImGui::Spacing();
            ImGui::SeparatorText("Tools");
            const EColonyTool tools[]{
                EColonyTool::inspect, EColonyTool::terrain_add, EColonyTool::terrain_delete, EColonyTool::terrain_heat,
                EColonyTool::build_wall, EColonyTool::build_lamp, EColonyTool::demolish, EColonyTool::push,
                EColonyTool::pull, EColonyTool::spawn, EColonyTool::destroy};
            if (beginLabelTable("##help_tools", label_width)) {
                for (const EColonyTool tool: tools) {
                    textRow(toolName(tool), gestureText(tool));
                }

                ImGui::EndTable();
            }

            char help_note[96]{};
            std::snprintf(
                help_note, sizeof(help_note), "%s opens the build menu (Wall, Lamp, Demolish).",
                boundKey(shortcuts, EColonyIntent::open_build_menu, 0u));
            ui::helpMarker(help_note);

            ImGui::Spacing();
            ImGui::SeparatorText("Keyboard");
            if (beginLabelTable("##help_keyboard", label_width)) {
                for (const ColonyShortcut &row: shortcuts) {
                    textRow(row.m_key, row.m_tip);
                }

                ImGui::EndTable();
            }

            ImGui::Spacing();
            ImGui::SeparatorText("Mouse");
            if (beginLabelTable("##help_mouse", label_width)) {
                textRow("LMB", "uses the active tool (Inspect pins, Dig digs)");
                ImGui::EndTable();
            }

            ImGui::Spacing();
            if (ImGui::Button("Close")) {
                intent = ColonyIntent{.m_kind = EColonyIntent::help};
            }
            ImGui::End();
        }

        /// Keep draft synchronization and game action policy at the caller boundary.
        void drawDisplayWindow_(
            const ColonyDisplaySnapshot &snap, ColonyUiState &state, std::optional<ColonyIntent> &intent) {
            ColonyDisplaySession &session = state.m_display;
            const bool trial_open = game::displayTrialUnresolved(session.m_confirm);
            const auto confirmation = ui::drawDisplayConfirmation(
                trial_open, session.m_confirm.m_armed, session.m_confirm.m_revert_pending,
                session.m_confirm.m_countdown_active, session.m_confirm.m_seconds_left, session.m_revert_failed,
                session.m_last_error);
            if (not state.m_display_open and not trial_open) {
                return;
            }
            if (not session.m_synced) {
                auto draft = game::displayDraftFrom(snap.m_view.m_committed);
                if (not draft) {
                    throw std::system_error{draft.error()};
                }
                session.m_draft = std::move(*draft);
                session.m_synced = true;
            }

            const auto availability = game::displaySwitchingAvailability(snap.m_capabilities);
            auto &draft = session.m_draft;
            const ui::DisplayWidgetState widget{
                .m_draft =
                    {draft.m_pacing, draft.m_cap_hz, draft.m_paced_vsync, draft.m_throttle_unfocused,
                        draft.m_window_mode, draft.m_monitor, draft.m_width, draft.m_height, draft.m_refresh_hz},
                .m_pixelization = {state.m_pixel_scale, state.m_msaa_upsampling},
                .m_lighting_post =
                    {state.m_world_light.m_sky_hour, state.m_world_light.m_diagnostic,
                        state.m_world_light.m_sky_intensity, state.m_world_light.m_ambient_color,
                        state.m_world_light.m_ambient_intensity, state.m_world_light.m_diffuse_boost,
                        state.m_post.m_auto_exposure, state.m_post.m_exposure_ev, state.m_post.m_adaptation_tau,
                        state.m_post.m_ev_min, state.m_post.m_ev_max, state.m_post.m_bloom,
                        state.m_post.m_bloom_intensity, state.m_post.m_bloom_threshold, state.m_post.m_sharpen,
                        state.m_post.m_sharpen_strength},
                .m_matches = game::displayDraftMatches(draft, snap.m_view.m_committed),
                .m_availability = {availability.m_supported, availability.m_reason},
                .m_trial_open = game::displayTrialUnresolved(session.m_confirm),
                .m_confirm_armed = session.m_confirm.m_armed,
                .m_revert_pending = session.m_confirm.m_revert_pending,
                .m_countdown_active = session.m_confirm.m_countdown_active,
                .m_seconds_left = session.m_confirm.m_seconds_left,
                .m_revert_failed = session.m_revert_failed,
                .m_last_error = session.m_last_error};
            const bool was_open = state.m_display_open;
            auto action = state.m_display_open ? ui::drawDisplayWidget(snap, widget, state.m_display_open)
                                               : std::optional<ui::EDisplayWidgetAction>{};
            if (was_open and not state.m_display_open and action == ui::EDisplayWidgetAction::close) {
                session.m_synced = false;
                action.reset();
            }

            if (confirmation) {
                action = confirmation;
            }

            if (not action) {
                return;
            }

            switch (*action) {
                case ui::EDisplayWidgetAction::use_monitor_cap:
                    intent = ColonyIntent{.m_kind = EColonyIntent::display_use_monitor_cap};
                    break;
                case ui::EDisplayWidgetAction::apply:
                    intent = ColonyIntent{.m_kind = EColonyIntent::display_apply};
                    break;
                case ui::EDisplayWidgetAction::reset_overrides:
                    intent = ColonyIntent{.m_kind = EColonyIntent::display_reset_overrides};
                    break;
                case ui::EDisplayWidgetAction::save:
                    intent = ColonyIntent{.m_kind = EColonyIntent::display_save};
                    break;
                case ui::EDisplayWidgetAction::keep:
                    intent = ColonyIntent{.m_kind = EColonyIntent::display_keep};
                    break;
                case ui::EDisplayWidgetAction::revert:
                    intent = ColonyIntent{.m_kind = EColonyIntent::display_revert};
                    break;
                case ui::EDisplayWidgetAction::close:
                    intent = ColonyIntent{.m_kind = EColonyIntent::toggle_display};
                    break;
                case ui::EDisplayWidgetAction::reset_lighting_post:
                    intent = ColonyIntent{.m_kind = EColonyIntent::reset_lighting_post};
                    break;
            }
        }
    } // namespace

    // ------------------------------------------------------------------
    // action feedback and panel visibility
    // ------------------------------------------------------------------

    void ColonyNotice::advance(const TimeSpan dt) noexcept {
        m_seconds_left = std::max(0.0f, m_seconds_left - std::chrono::duration<float>(dt).count());
    }

    std::optional<EBuildAction> buildAction(const EColonyTool tool) noexcept {
        switch (tool) {
            case EColonyTool::build_wall: return EBuildAction::wall;
            case EColonyTool::build_lamp: return EBuildAction::lamp;
            case EColonyTool::demolish: return EBuildAction::demolish;
            default: return std::nullopt;
        }
    }

    bool colonyContextPanelVisible(const ColonyUiState &state) noexcept {
        if (state.m_tool == EColonyTool::none) {
            return false;
        }

        return state.m_tool != EColonyTool::inspect or state.m_colony_open;
    }

    // ------------------------------------------------------------------
    // colony ui
    // ------------------------------------------------------------------

    ColonyUiFrame drawColonyUi(
        const ColonyUiView &view, const ColonyDisplaySnapshot &display, const std::span<const ColonyShortcut> shortcuts,
        ColonyUiState &state) {
        std::optional<ColonyIntent> intent{};
        ColonyUiFrame frame{};

        const hal::ProfileScope scope{"Game.UI.Draw"};
        PPR_ASSERT(view.m_colony != nullptr);
        const ColonyPresentation &colony = *view.m_colony;
        const float bar_height = drawTopBar_(view, shortcuts, intent, state);
        const float rail_width = drawToolRail_(view, shortcuts, state, intent, bar_height, frame.m_tool_chrome[0]);
        drawColonySummary_(colony, view, shortcuts, state, intent, bar_height, rail_width, frame.m_tool_chrome[1]);
        drawPerformanceWindow_(view, state, bar_height, intent);
        drawHelpWindow_(shortcuts, state, intent);
        drawDisplayWindow_(display, state, intent);
        drawNotice_(state.m_notice, intent, rail_width, frame.m_tool_chrome[2]);
        // Drawn last so the cursor read-out stays on top of the other panels;
        // it is input-transparent, so stacking above them costs no interaction.
        drawInspectorWindow_(colony, view, state);

        // Popup/focus bookkeeping after every window has run for this frame.
        // AnyPopupId + AnyPopupLevel reads the open-popup stack size, so a
        // modal or menu counts no matter where it sits in the stack.
        const bool popup_open = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);

        // Esc mirror: the engine's UI listener consumes Escape exactly when
        // last frame's widgets held keyboard capture (the same
        // WantCaptureKeyboard flag sampled this frame), so this branch and
        // the colony Esc action are mutually exclusive - never a double
        // cancel. While a popup owns the key, ImGui closes non-modal popups
        // itself and the regenerate modal handles its own Escape in
        // drawTopBar_; no cancel intent is emitted there.
        if (not popup_open and
            not state.m_popup_visible_last_frame and
            not intent.has_value() and
            ImGui::GetIO().WantCaptureKeyboard and
            ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            intent = ColonyIntent{.m_kind = EColonyIntent::cancel};
        }

        frame.m_intent = intent;
        frame.m_chrome_top = bar_height;
        // Finite windows use native capture; only the full-width ribbon reserves an edge.

        // Hand the keyboard back to the game after a completed click or on
        // the frame a popup closes (mirrors the engine's background-click
        // deselect). Active editors and drags retain keyboard focus across
        // release so subsequent typing remains owned by their widget.
        // Never while a popup is open: a null focus request
        // closes every popup (FocusWindow(NULL) -> ClosePopupsOverWindow
        // (NULL) -> ClosePopupToLevel(0)).
        frame.m_focus_release = not popup_open and
                                not ImGui::IsAnyItemActive() and
                                (ImGui::IsMouseReleased(ImGuiMouseButton_Left) or state.m_popup_visible_last_frame);
        state.m_popup_visible_last_frame = popup_open;
        return frame;
    }

    // ------------------------------------------------------------------
    // exercise UI observation
    // ------------------------------------------------------------------

    void observeUiExerciseItem(
        UiExerciseFrame *const frame, const std::string_view name, const std::string_view disabled_reason,
        const bool selected) {
        if (not frame or ImGui::GetCurrentWindowRead()->SkipItems or ImGui::GetItemID() == 0u) {
            return;
        }

        const ImVec2 origin = ImGui::GetMainViewport()->Pos;
        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 max = ImGui::GetItemRectMax();
        frame->m_items.push_back(
            UiExerciseItem{
                .m_name = std::string{name},
                .m_disabled_reason = std::string{disabled_reason},
                .m_min = float2{min.x - origin.x, min.y - origin.y},
                .m_max = float2{max.x - origin.x, max.y - origin.y},
                .m_id = ImGui::GetItemID(),
                .m_frame = static_cast<u32>(ImGui::GetFrameCount()),
                .m_enabled = disabled_reason.empty(),
                .m_selected = selected,
                .m_hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled),
                .m_active = ImGui::IsItemActive()});
    }

    void observeUiExerciseFrame(UiExerciseFrame *const frame) noexcept {
        if (not frame or not ImGui::GetCurrentContext()) {
            return;
        }

        const ImGuiContext &context = *ImGui::GetCurrentContext();
        frame->m_frame = static_cast<u32>(ImGui::GetFrameCount());
        frame->m_hovered = context.HoveredId;
        frame->m_active = context.ActiveId;
        frame->m_nav = context.NavId;
        frame->m_nav_window = context.NavWindow ? context.NavWindow->ID : 0u;
        frame->m_popup = context.OpenPopupStack.empty() ? 0u : context.OpenPopupStack.back().PopupId;
        frame->m_primary_down = ImGui::IsMouseDown(ImGuiMouseButton_Left);
    }
} // namespace pP::colony
