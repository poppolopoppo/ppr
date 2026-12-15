module;

module game.application;
import :terrain_exercise;
import game.colony.content;
import game.colony.matter;
import game.colony.worldgen;
import game.colony.worldgen_panel;
import game.ui.model;
import std;

namespace pP::game {

    // ------------------------------------------------------------------
    // One synchronous exercise turn
    // ------------------------------------------------------------------

    struct TerrainExercise::Turn {
        TerrainExercise &m_state;
        const Inputs &m_frame;

        [[nodiscard]] std::optional<colony::TerrainBrushPoint> pick_(const float2 cursor) const noexcept {
            return m_frame.m_map.pickTerrain(cursor, m_frame.m_ui_chrome, m_frame.m_terrain_chrome);
        }

        [[nodiscard]] const colony::UiExerciseItem *exerciseItem_(const std::string_view name) const;
        void failTerrainToolbarProbe_(TerrainToolbarProbe &probe, std::string reason);
        void advanceTerrainToolbarProbe_(TerrainToolbarProbe &probe);
        void settleTerrainToolbarClick_(TerrainToolbarProbe &probe);
        void advanceTerrainToolbarClick_(TerrainToolbarProbe &probe, const colony::UiExerciseItem &target);
        void failTerrainSurface_(TerrainSurfaceProbe &probe, const std::string_view reason);
        [[nodiscard]] bool queueTerrainSurface_(
            TerrainSurfaceProbe &probe, const std::span<const ExerciseWindowInput> events);
        [[nodiscard]] bool advanceTerrainWorldPress_(
            TerrainSurfaceProbe &probe, const float2 client, const EExerciseMouseButton button,
            const std::string_view name);
        [[nodiscard]] std::optional<float2> terrainSurfaceClient_(const colony::TerrainBrushPoint point) const;
        [[nodiscard]] std::vector<colony::TerrainBrushPoint> terrainFixtureSeeds_(
            TerrainSurfaceProbe &probe, const std::string_view name) const;
        [[nodiscard]] std::optional<colony::ColonyToolChrome> terrainFixtureRegion_(
            const sim::GlobalCellPos origin) const;
        [[nodiscard]] bool recordTerrainFixturePoint_(
            TerrainSurfaceProbe &probe, const std::string_view name, const u32 index,
            const colony::TerrainBrushPoint point) const;
        void recordTerrainFixtureRegion_(
            TerrainSurfaceProbe &probe, const std::string_view name, const sim::GlobalCellPos origin,
            const colony::ColonyToolChrome &bounds) const;
        void unavailableTerrainSurface_(TerrainSurfaceProbe &probe, const std::string_view reason);
        [[nodiscard]] bool terrainFixtureMaterialAllowed_(const std::string_view key) const;
        [[nodiscard]] bool prepareTerrainSurface_(TerrainSurfaceProbe &probe);
        [[nodiscard]] bool advanceTerrainSurfaceWidget_(TerrainSurfaceProbe &probe, const TerrainSurfaceAction &action);
        [[nodiscard]] bool checkTerrainSurfaceStroke_(
            TerrainSurfaceProbe &probe, const TerrainSurfaceAction &action, const bool mid_hold);
        void advanceTerrainSurfaceProbe_(TerrainSurfaceProbe &probe);
        void unavailableTerrainReplay_(TerrainReplayProbe &probe, const std::string_view reason);
        [[nodiscard]] bool prepareTerrainReplay_(TerrainReplayProbe &probe);
        [[nodiscard]] bool observeTerrainReplayHistory_(TerrainReplayProbe &probe, const bool include_cancel);
        void advanceTerrainReplayProbe_(TerrainReplayProbe &probe);
        [[nodiscard]] std::string terrainWriterObservation_() const;
    };

    void TerrainExercise::notePress(
        const float2 cursor, const std::optional<colony::TerrainBrushPoint> point) noexcept {
        ++m_exercise_press_pick.m_serial;
        m_exercise_press_pick.m_client = cursor;
        m_exercise_press_pick.m_point = point;
        m_exercise_press_pick.m_ui_frame = m_exercise_ui.m_frame;
    }

    void TerrainExercise::noteIntent(const colony::ColonyIntent &intent) {
        ++m_exercise_intent_serial;
        m_exercise_last_intent = intent;
    }

    void TerrainExercise::presented(const RenderFrameResult &result) noexcept {
        const auto &picture = result.m_presented_reconstruction;
        if (not picture or not result.m_presented or result.m_dropped or result.m_error) {
            return;
        }

        if (m_exercise_terrain_toolbar and
            m_exercise_terrain_toolbar->m_step == ETerrainToolbarStep::presented and
            result.m_presented_grid == m_exercise_terrain_toolbar->m_world) {
            auto &probe = *m_exercise_terrain_toolbar;
            probe.m_c_frame = result.m_frame_id;
            probe.m_c_fence = result.m_stages[kRenderStagePresent].m_submission;
            probe.m_b_serial = picture->m_presentation_serial;
            probe.m_b_fence = result.m_presented_picture_generation;
            probe.m_boundary = result.m_world_boundary;
        }
    }

    void TerrainExercise::advance(const Inputs &inputs) {
        Turn turn{*this, inputs};
        if (m_exercise_terrain_toolbar) {
            turn.advanceTerrainToolbarProbe_(*m_exercise_terrain_toolbar);
        }
        if (m_exercise_terrain_surface) {
            turn.advanceTerrainSurfaceProbe_(*m_exercise_terrain_surface);
        }
        if (m_exercise_terrain_replay) {
            turn.advanceTerrainReplayProbe_(*m_exercise_terrain_replay);
        }
    }

    void TerrainExercise::observe(const Inputs &inputs, DisplayExerciseObservation &observation) {
        if (m_exercise_action_error) {
            observation.m_action_error = m_exercise_action_error;
        }
        if (not m_exercise_action_message.empty()) {
            observation.m_action_message = m_exercise_action_message;
        }

        if (m_exercise_terrain_toolbar) {
            observation.m_terrain_toolbar_complete = m_exercise_terrain_toolbar->m_step ==
                                                     ETerrainToolbarStep::complete;
            observation.m_terrain_toolbar_evidence = m_exercise_terrain_toolbar->m_evidence;
        }
        if (m_exercise_terrain_surface) {
            observation.m_terrain_toolbar_complete = m_exercise_terrain_surface->m_complete;
            observation.m_terrain_toolbar_evidence = m_exercise_terrain_surface->m_evidence;
            observation.m_terrain_fixture_unavailable = m_exercise_terrain_surface->m_fixture_unavailable;
        }
        if (m_exercise_terrain_replay) {
            observation.m_terrain_toolbar_complete = m_exercise_terrain_replay->m_input.m_complete;
            observation.m_terrain_toolbar_evidence = m_exercise_terrain_replay->m_input.m_evidence;
            observation.m_terrain_fixture_unavailable = m_exercise_terrain_replay->m_fixture_unavailable;
        }

        if (m_exercise_terrain_surface or m_exercise_terrain_replay) {
            // completeStep_ retains this final live snapshot on timeout
            // as well as on success/failure, without growing probe history.
            observation.m_terrain_toolbar_evidence += Turn{*this, inputs}.terrainWriterObservation_();
        }
    }

    void TerrainExercise::reset(const Inputs &inputs) {
        m_exercise_terrain_toolbar.reset();
        if (m_exercise_terrain_surface and
            not m_exercise_terrain_surface->m_complete and
            not m_exercise_terrain_surface->m_failed) {
            Turn{*this, inputs}.failTerrainSurface_(
                *m_exercise_terrain_surface, "surface probe ended before input settlement");
        }

        m_exercise_terrain_surface.reset();
        if (m_exercise_terrain_replay and
            not m_exercise_terrain_replay->m_input.m_complete and
            not m_exercise_terrain_replay->m_input.m_failed) {
            Turn{*this, inputs}.failTerrainSurface_(
                m_exercise_terrain_replay->m_input, "native replay ended before input settlement");
        }

        m_exercise_terrain_replay.reset();
        m_exercise_action_error = {};
        m_exercise_action_message.clear();
    }

    // ------------------------------------------------------------------
    // Toolbar input and click settlement
    // ------------------------------------------------------------------

    const colony::UiExerciseItem *TerrainExercise::Turn::exerciseItem_(const std::string_view name) const {
        const auto &items = m_state.m_exercise_ui.m_items;
        const auto item = std::ranges::find(items, name, &colony::UiExerciseItem::m_name);
        return item == items.end() ? nullptr : std::addressof(*item);
    }

    void TerrainExercise::Turn::failTerrainToolbarProbe_(TerrainToolbarProbe &probe, std::string reason) {
        probe.m_step = ETerrainToolbarStep::failed;
        m_state.m_exercise_action_error = std::make_error_code(std::errc::state_not_recoverable);
        m_state.m_exercise_action_message = std::move(reason);
    }

    void TerrainExercise::Turn::advanceTerrainToolbarProbe_(TerrainToolbarProbe &probe) {
        if (m_state.m_exercise_ui.m_frame <= probe.m_ui_frame or probe.m_step >= ETerrainToolbarStep::complete) {
            return;
        }

        if (probe.m_pointer >= EExercisePointerStep::settle) {
            settleTerrainToolbarClick_(probe);
            return;
        }

        const auto *const rail = exerciseItem_("terrain_rail");
        const auto *const delete_tool = exerciseItem_("terrain_tool_delete");
        if (rail and rail->m_selected and not m_frame.m_workshop_open) {
            constexpr std::array names{"terrain_tool_add", "terrain_tool_delete", "terrain_tool_heat"};
            for (std::size_t index = 0u; index < names.size(); ++index) {
                if (const auto *const item = exerciseItem_(names[index])) {
                    if (probe.m_tool_ids[index] != 0u and probe.m_tool_ids[index] != item->m_id) {
                        failTerrainToolbarProbe_(probe, "terrain tool ID changed");
                        return;
                    }

                    if (probe.m_tool_ids[index] == 0u) {
                        probe.m_evidence += std::format(
                            "tool item={} id={} selected={} enabled={} hover={} active={}\n", item->m_name, item->m_id,
                            item->m_selected, item->m_enabled, item->m_hovered, item->m_active);
                    }

                    probe.m_tool_ids[index] = item->m_id;
                }
            }
        }

        if (probe.m_step == ETerrainToolbarStep::presented) {
            if (m_frame.m_workshop_open or not m_frame.m_world_frame_presented or not probe.m_c_frame or not rail) {
                return;
            }

            if (std::ranges::any_of(probe.m_tool_ids, [](const u32 id) { return id == 0u; }) or
                not probe.m_disabled_observed or
                rail->m_id != probe.m_rail_id or
                not rail->m_selected or
                not delete_tool or
                not delete_tool->m_selected) {
                failTerrainToolbarProbe_(probe, "missing disabled transition or Terrain selection was not restored");
                return;
            }

            probe.m_evidence += std::format(
                "returned rail={} delete={} ui={} world={} C_frame={} C_fence={} B_serial={} B_fence={} boundary={}\n",
                rail->m_id, delete_tool->m_id, m_state.m_exercise_ui.m_frame, probe.m_world.m_world_generation,
                probe.m_c_frame, probe.m_c_fence, probe.m_b_serial, probe.m_b_fence,
                probe.m_boundary ? probe.m_boundary->m_released_sequence : 0u);
            probe.m_step = ETerrainToolbarStep::complete;
            return;
        }

        const colony::UiExerciseItem *target = nullptr;
        switch (probe.m_step) {
            case ETerrainToolbarStep::rail:
                if (not m_frame.m_world_frame_presented or m_frame.m_presented_world.m_world_generation == 0u) {
                    return;
                }

                if (not rail) {
                    failTerrainToolbarProbe_(probe, "toolbar item absent");
                    return;
                }

                probe.m_rail_id = rail->m_id;
                probe.m_world = m_frame.m_presented_world;
                target = rail;
                break;

            case ETerrainToolbarStep::delete_tool:
                if (rail and rail->m_selected) {
                    target = delete_tool;
                }
                break;

            case ETerrainToolbarStep::workspace:
                if (delete_tool and delete_tool->m_selected) {
                    target = exerciseItem_("game_workspace");
                }
                break;

            case ETerrainToolbarStep::edit_terrain:
                target = exerciseItem_("workspace_edit_terrain");
                if (target and not target->m_enabled and not probe.m_disabled_observed) {
                    if (target->m_disabled_reason.empty()) {
                        failTerrainToolbarProbe_(probe, "disabled Workspace action had no reason");
                        return;
                    }

                    probe.m_disabled_observed = true;
                    probe.m_evidence += std::format(
                        "disabled item={} id={} ui={} rect=({},{})-({},{}) reason={}\n", target->m_name, target->m_id,
                        target->m_frame, target->m_min.x, target->m_min.y, target->m_max.x, target->m_max.y,
                        target->m_disabled_reason);
                }
                break;

            case ETerrainToolbarStep::presented:
            case ETerrainToolbarStep::complete:
            case ETerrainToolbarStep::failed: return;
        }

        if (target and target->m_enabled) {
            advanceTerrainToolbarClick_(probe, *target);
        }
    }

    void TerrainExercise::Turn::settleTerrainToolbarClick_(TerrainToolbarProbe &probe) {
        const u32 frame = m_state.m_exercise_ui.m_frame;
        if (probe.m_pointer == EExercisePointerStep::settle) {
            if (m_state.m_exercise_ui.m_primary_down) {
                if (++probe.m_settle_waits > 3u) {
                    failTerrainToolbarProbe_(probe, "native toolbar mouse-up did not settle");
                }

                probe.m_ui_frame = frame;
                return;
            }

            probe.m_release_seen_ui = frame;
            probe.m_pointer = EExercisePointerStep::acknowledge;
            probe.m_ui_frame = frame;
            probe.m_settle_waits = 0u;
            probe.m_evidence += std::format(
                "click_release_seen id={} release_queued_ui={} release_seen_ui={} extra_ui_frame_required=true\n",
                probe.m_item_id, probe.m_release_ui, frame);
            return;
        }

        const auto &intent = m_state.m_exercise_last_intent;
        const bool workshop = probe.m_step == ETerrainToolbarStep::edit_terrain;
        const bool tool = probe.m_step == ETerrainToolbarStep::rail or probe.m_step == ETerrainToolbarStep::delete_tool;
        const u64 serial = workshop ? m_state.m_exercise_edit_terrain_intents : m_state.m_exercise_intent_serial;
        if (probe.m_intent_seen_ui == 0u) {
            ++probe.m_settle_waits;
            const bool matched = serial > probe.m_intent_before and
                                 (workshop or
                                     (tool and
                                         intent.m_kind == colony::EColonyIntent::select_tool and
                                         intent.m_arg == probe.m_expected_arg) or
                                     (not tool and intent.m_kind == colony::EColonyIntent::open_workshop));
            if (matched) {
                probe.m_intent_seen_ui = frame;
                probe.m_intent_seen_serial = serial;
                probe.m_selection_waits = 0u;
            }

            probe.m_evidence += std::format(
                "click_ack id={} release_queued_ui={} release_seen_ui={} ack_ui={} intent_before={} "
                "intent_after={} intent_source={} intent_kind={} intent_arg={} expected_arg={} "
                "intent_matched={} settle_waits={} intent_wait_limit={} intent_seen_ui={} "
                "extra_ui_frame_required=true acknowledged=false\n",
                probe.m_item_id, probe.m_release_ui, probe.m_release_seen_ui, frame, probe.m_intent_before, serial,
                workshop ? "workshop" : "colony",
                workshop ? static_cast<u32>(colony::EWorkshopIntent::edit_terrain) : static_cast<u32>(intent.m_kind),
                workshop ? 0u : intent.m_arg, probe.m_expected_arg, matched, probe.m_settle_waits,
                kTerrainIntentWaitFrames, probe.m_intent_seen_ui);
            if (not matched and probe.m_settle_waits >= kTerrainIntentWaitFrames) {
                failTerrainToolbarProbe_(probe, "native toolbar click did not produce its settled intent");
            }

            probe.m_ui_frame = frame;
            return;
        }

        const auto *const item = tool ? exerciseItem_(
                                            probe.m_step == ETerrainToolbarStep::rail ? "terrain_rail"
                                                                                      : "terrain_tool_delete")
                                      : nullptr;
        const bool acknowledged = frame > probe.m_intent_seen_ui and
                                  (not tool or
                                      (item and
                                          item->m_id == probe.m_item_id and
                                          item->m_selected and
                                          static_cast<u32>(m_frame.m_ui_state.m_tool) == probe.m_expected_arg));
        ++probe.m_selection_waits;
        probe.m_evidence += std::format(
            "click_selection_ack id={} intent_before={} intent_seen_serial={} intent_after={} "
            "intent_seen_ui={} selection_ui={} settle_waits={} selection_waits={} selection_wait_limit={} "
            "selected={} acknowledged={}\n",
            probe.m_item_id, probe.m_intent_before, probe.m_intent_seen_serial, serial, probe.m_intent_seen_ui, frame,
            probe.m_settle_waits, probe.m_selection_waits, kTerrainSelectionWaitFrames, item and item->m_selected,
            acknowledged);
        if (not acknowledged) {
            if (probe.m_selection_waits >= kTerrainSelectionWaitFrames) {
                failTerrainToolbarProbe_(probe, "matching native toolbar intent did not settle into selection");
            }

            probe.m_ui_frame = frame;
            return;
        }

        probe.m_pointer = EExercisePointerStep::move;
        probe.m_step = static_cast<ETerrainToolbarStep>(static_cast<u8>(probe.m_step) + 1u);
        probe.m_ui_frame = frame;
    }

    void TerrainExercise::Turn::advanceTerrainToolbarClick_(
        TerrainToolbarProbe &probe, const colony::UiExerciseItem &target) {
        probe.m_ui_frame = m_state.m_exercise_ui.m_frame;
        const auto viewport = m_frame.m_viewport;
        const auto context = m_frame.m_context;
        const auto inputs = m_frame.m_inputs;
        if (not viewport or not context or not inputs) {
            failTerrainToolbarProbe_(probe, "main window input service unavailable");
            return;
        }

        const Window &window = viewport->getWindow();
        if (not window.m_focused or window.m_iconified) {
            return;
        }

        const float2 point = (target.m_min + target.m_max) * 0.5f;
        const char *event_name{};
        ExerciseWindowInput event{};
        switch (probe.m_pointer) {
            case EExercisePointerStep::move:
                probe.m_hover_retries = 0u;
                probe.m_active_waits = 0u;
                probe.m_settle_waits = 0u;
                probe.m_release_seen_ui = 0u;
                probe.m_intent_seen_ui = 0u;
                probe.m_intent_seen_serial = 0u;
                probe.m_selection_waits = 0u;
                probe.m_intent_before = probe.m_step == ETerrainToolbarStep::edit_terrain
                                            ? m_state.m_exercise_edit_terrain_intents
                                            : m_state.m_exercise_intent_serial;
                probe.m_expected_arg = probe.m_step == ETerrainToolbarStep::rail
                                           ? static_cast<u32>(m_frame.m_ui_state.m_terrain_tool)
                                       : probe.m_step == ETerrainToolbarStep::delete_tool
                                           ? static_cast<u32>(colony::EColonyTool::terrain_delete)
                                           : 0u;
                event = ExercisePointerMove{point};
                event_name = "move";
                break;

            case EExercisePointerStep::down:
                if (target.m_id != probe.m_item_id) {
                    failTerrainToolbarProbe_(probe, "native toolbar item ID changed before mouse-down");
                    return;
                }

                if (m_state.m_exercise_ui.m_hovered != target.m_id) {
                    if (++probe.m_hover_retries > 3u) {
                        failTerrainToolbarProbe_(probe, "native hover did not reach " + target.m_name);
                        return;
                    }

                    event = ExercisePointerMove{point};
                    event_name = "hover_retry";
                    break;
                }

                event = ExercisePrimaryButton{true};
                event_name = "down";
                break;

            case EExercisePointerStep::up:
                if (not m_state.m_exercise_ui.m_primary_down or
                    m_state.m_exercise_ui.m_active != probe.m_item_id or
                    target.m_id != probe.m_item_id) {
                    if (target.m_id == probe.m_item_id and ++probe.m_active_waits <= 3u) {
                        probe.m_evidence += std::format(
                            "mouse_down_wait item={} ui={} active={} expected_id={} primary_down={} wait={}\n",
                            target.m_name, m_state.m_exercise_ui.m_frame, m_state.m_exercise_ui.m_active,
                            probe.m_item_id, m_state.m_exercise_ui.m_primary_down, probe.m_active_waits);
                        probe.m_ui_frame = m_state.m_exercise_ui.m_frame;
                        return;
                    }

                    // Balance the native button even if the click failed.
                    const std::array release{ExerciseWindowInput{ExercisePrimaryButton{false}}};
                    const auto error = inputs->queueExerciseWindowInput(window, *context, release);
                    failTerrainToolbarProbe_(
                        probe, error ? error.message() : "native active ID did not reach " + target.m_name);
                    return;
                }

                event = ExercisePrimaryButton{false};
                event_name = "up";
                break;

            case EExercisePointerStep::settle:
            case EExercisePointerStep::acknowledge: return;
        }

        const std::array events{event};
        const auto error = inputs->queueExerciseWindowInput(window, *context, events);
        if (error == std::errc::resource_unavailable_try_again) {
            return;
        }

        if (error) {
            failTerrainToolbarProbe_(probe, "could not queue native exercise input: " + error.message());
            return;
        }

        probe.m_evidence += std::format(
            "{} item={} id={} ui={} rect=({},{})-({},{}) hover={} active={} nav={} popup={} hover_retries={}\n",
            event_name, target.m_name, target.m_id, target.m_frame, target.m_min.x, target.m_min.y, target.m_max.x,
            target.m_max.y, m_state.m_exercise_ui.m_hovered, m_state.m_exercise_ui.m_active,
            m_state.m_exercise_ui.m_nav, m_state.m_exercise_ui.m_popup, probe.m_hover_retries);
        probe.m_ui_frame = target.m_frame;
        probe.m_item_id = target.m_id;
        if (probe.m_pointer == EExercisePointerStep::up) {
            probe.m_release_ui = target.m_frame;
            probe.m_pointer = EExercisePointerStep::settle;
        } else if (probe.m_pointer == EExercisePointerStep::move or m_state.m_exercise_ui.m_hovered == target.m_id) {
            probe.m_pointer = static_cast<EExercisePointerStep>(static_cast<u8>(probe.m_pointer) + 1u);
        }
    }

    // ------------------------------------------------------------------
    // native terrain surface exercise
    // ------------------------------------------------------------------

    void TerrainExercise::Turn::failTerrainSurface_(TerrainSurfaceProbe &probe, const std::string_view reason) {
        probe.m_failed = true;
        m_state.m_exercise_action_error = std::make_error_code(std::errc::state_not_recoverable);
        m_state.m_exercise_action_message = std::string{reason};

        // Balance every input this probe can hold, including a failed
        // numeric edit. This is native input, not a driver-side release.
        const auto viewport = m_frame.m_viewport;
        const auto context = m_frame.m_context;
        const auto inputs = m_frame.m_inputs;
        if (viewport and context and inputs) {
            const std::array<ExerciseWindowInput, 6u> events{
                ExerciseMouseButton{false, EExerciseMouseButton::left},
                ExerciseMouseButton{false, EExerciseMouseButton::right}, ExerciseKey{EKeyboardKey::left_control, false},
                ExerciseKey{EKeyboardKey::a, false}, ExerciseKey{EKeyboardKey::enter, false},
                ExerciseKey{EKeyboardKey::escape, false}};
            const auto error = inputs->queueExerciseWindowInput(viewport->getWindow(), *context, events);
            if (error) {
                probe.m_evidence += "input cleanup failed: " + error.message() + "\n";
            }
        }
    }

    bool TerrainExercise::Turn::queueTerrainSurface_(
        TerrainSurfaceProbe &probe, const std::span<const ExerciseWindowInput> events) {
        const auto viewport = m_frame.m_viewport;
        const auto context = m_frame.m_context;
        const auto inputs = m_frame.m_inputs;
        if (not viewport or not context or not inputs) {
            failTerrainSurface_(probe, "main window input service unavailable");
            return false;
        }

        const auto error = inputs->queueExerciseWindowInput(viewport->getWindow(), *context, events);
        if (error == std::errc::resource_unavailable_try_again) {
            return false;
        }

        if (error) {
            failTerrainSurface_(probe, "native surface input: " + error.message());
            return false;
        }

        probe.m_ui_frame = m_state.m_exercise_ui.m_frame;
        for (const auto &event: events) {
            std::visit(
                [&](const auto &input) {
                    using T = std::remove_cvref_t<decltype(input)>;
                    if constexpr (std::is_same_v<T, ExercisePointerMove>) {
                        probe.m_evidence += std::format(
                            "input ui={} move=({},{})\n", probe.m_ui_frame, input.m_client.x, input.m_client.y);
                    } else if constexpr (std::is_same_v<T, ExerciseMouseButton>) {
                        probe.m_evidence += std::format(
                            "input ui={} button={} pressed={}\n", probe.m_ui_frame, static_cast<u32>(input.m_button),
                            input.m_pressed);
                    } else if constexpr (std::is_same_v<T, ExerciseKey>) {
                        probe.m_evidence += std::format(
                            "input ui={} key={} pressed={}\n", probe.m_ui_frame, static_cast<u32>(input.m_key),
                            input.m_pressed);
                    } else {
                        probe.m_evidence += std::format(
                            "input ui={} character={}\n", probe.m_ui_frame, static_cast<u32>(input.m_codepoint));
                    }
                },
                event);
        }

        return true;
    }

    bool TerrainExercise::Turn::advanceTerrainWorldPress_(
        TerrainSurfaceProbe &probe, const float2 client, const EExerciseMouseButton button,
        const std::string_view name) {
        auto &start = probe.m_world_press;
        const u32 frame = m_state.m_exercise_ui.m_frame;
        probe.m_ui_frame = frame;
        const auto ui = m_frame.m_mouse_capture;
        if (not ui) {
            failTerrainSurface_(probe, "world press UI capture service unavailable");
            return false;
        }

        const bool captured = *ui;
        const bool clear = m_state.m_exercise_ui.m_active == 0u and
                           m_state.m_exercise_ui.m_popup == 0u and
                           not m_state.m_exercise_ui.m_primary_down;
        const auto writer = m_frame.m_driver->terrainBrushObservation();
        const auto target_pick = pick_(client);
        const auto cursor_pick = pick_(m_frame.m_cursor);
        const bool same_pick = target_pick and
                               cursor_pick and
                               std::nearbyint(target_pick->m_x * 256.0) == std::nearbyint(cursor_pick->m_x * 256.0) and
                               std::nearbyint(target_pick->m_y * 256.0) == std::nearbyint(cursor_pick->m_y * 256.0);

        const auto record = [&](const std::string_view phase, const u32 limit) {
            const auto describe = [](const std::optional<colony::TerrainBrushPoint> &point) {
                return point ? std::format("({},{})", point->m_x, point->m_y) : std::string{"null"};
            };
            const bool press_observed = start.m_attempts != 0u and
                                        m_state.m_exercise_press_pick.m_serial > start.m_pick_before;
            probe.m_evidence += std::format(
                "world_press name={} phase={} ui={} active={} popup={} primary_down={} ui_mouse_capture={} "
                "game_held={} waits={} wait_limit={} clear_frames={} attempts={} max_attempts=2 "
                "held_stroke={} queued_bends={} move_ui={} press_ui={} retry_release_ui={} "
                "target_client=({},{}) target_pick_valid={} target_pick_native={} "
                "game_cursor=({},{}) cursor_pick_valid={} cursor_pick_native={} cursor_pick_matches_target={} "
                "press_pick_before={} press_pick_serial={} press_pick_observed={} press_pick_valid={} "
                "picked_native={} actual_press_client={} actual_press_pick_ui={}\n",
                name, phase, frame, m_state.m_exercise_ui.m_active, m_state.m_exercise_ui.m_popup,
                m_state.m_exercise_ui.m_primary_down, captured, m_frame.m_held, start.m_waits, limit,
                start.m_clear_frames, start.m_attempts, writer.m_held_stroke, writer.m_queued_bends, start.m_move_ui,
                start.m_press_ui, start.m_release_ui, client.x, client.y, target_pick.has_value(),
                describe(target_pick), m_frame.m_cursor.x, m_frame.m_cursor.y, cursor_pick.has_value(),
                describe(cursor_pick), same_pick, start.m_pick_before, m_state.m_exercise_press_pick.m_serial,
                press_observed, press_observed and m_state.m_exercise_press_pick.m_point.has_value(),
                press_observed ? describe(m_state.m_exercise_press_pick.m_point) : "unobserved",
                press_observed
                    ? std::format(
                          "({},{})", m_state.m_exercise_press_pick.m_client.x, m_state.m_exercise_press_pick.m_client.y)
                    : "unobserved",
                press_observed ? m_state.m_exercise_press_pick.m_ui_frame : 0u);
        };

        const auto move = [&] {
            const std::array events{ExerciseWindowInput{ExercisePointerMove{client}}};
            if (queueTerrainSurface_(probe, events)) {
                start.m_move_ui = frame;
                start.m_phase = EExerciseWorldPress::clear_before_press;
                start.m_waits = 0u;
                start.m_clear_frames = 0u;
            }
        };

        switch (start.m_phase) {
            case EExerciseWorldPress::clear_before_move:
                ++start.m_waits;
                record("clear_before_move", kTerrainWorldSettleFrames);

                if (not target_pick) {
                    failTerrainSurface_(probe, "fixture_precondition_unmet=production pick failed at the world target");
                } else if (clear and not m_frame.m_held) {
                    move();
                } else if (start.m_waits >= kTerrainWorldSettleFrames) {
                    probe.m_evidence += terrainWriterObservation_();
                    failTerrainSurface_(probe, "world move blocked by uncleared UI active/popup/button state");
                }
                return false;

            case EExerciseWorldPress::clear_before_press: {
                ++start.m_waits;
                start.m_clear_frames = clear and not captured and not m_frame.m_held ? start.m_clear_frames + 1u : 0u;
                record("clear_before_press", kTerrainWorldSettleFrames);

                if (start.m_clear_frames >= 2u) {
                    const auto size = m_frame.m_viewport->getWindow().m_window_size;
                    const float2 extent{static_cast<float>(size.x), static_cast<float>(size.y)};
                    const std::array offsets{
                        float2{4.0f, 0.0f}, float2{-4.0f, 0.0f}, float2{0.0f, 4.0f}, float2{0.0f, -4.0f}};
                    std::optional<float2> auxiliary{};
                    for (const auto &offset: offsets) {
                        const float2 candidate = client + offset;
                        if (candidate.x >= 0.0f and
                            candidate.y >= 0.0f and
                            candidate.x < extent.x and
                            candidate.y < extent.y and
                            game::ui::isWorldPoint(candidate, extent, m_frame.m_ui_chrome) and
                            pick_(candidate)) {
                            auxiliary = candidate;
                            break;
                        }
                    }

                    if (not auxiliary) {
                        failTerrainSurface_(
                            probe, "fixture_precondition_unmet=no pickable client point for cursor synchronization");
                        return false;
                    }

                    // The first world move can be consumed by the UI. A
                    // distinct, unheld move and return produces real axis
                    // events after capture has cleared (duplicates do not).
                    const std::array<ExerciseWindowInput, 2u> events{
                        ExercisePointerMove{*auxiliary}, ExercisePointerMove{client}};
                    if (queueTerrainSurface_(probe, events)) {
                        probe.m_evidence += std::format(
                            "world_cursor_sync name={} ui={} auxiliary_client=({},{}) target_client=({},{}) "
                            "game_held=false\n",
                            name, frame, auxiliary->x, auxiliary->y, client.x, client.y);
                        start.m_phase = EExerciseWorldPress::synchronize_cursor;
                        start.m_waits = 0u;
                        start.m_clear_frames = 0u;
                    }
                } else if (start.m_waits >= kTerrainWorldSettleFrames) {
                    probe.m_evidence += terrainWriterObservation_();
                    failTerrainSurface_(probe, "world press blocked by lingering UI mouse capture");
                }
                return false;
            }

            case EExerciseWorldPress::synchronize_cursor: {
                ++start.m_waits;
                start.m_clear_frames = clear and not captured and not m_frame.m_held and same_pick
                                           ? start.m_clear_frames + 1u
                                           : 0u;
                record("synchronize_cursor", kTerrainWorldSettleFrames);
                if (start.m_clear_frames >= 2u) {
                    const std::array events{ExerciseWindowInput{ExerciseMouseButton{true, button}}};
                    if (queueTerrainSurface_(probe, events)) {
                        ++start.m_attempts;
                        start.m_pick_before = m_state.m_exercise_press_pick.m_serial;
                        start.m_press_ui = frame;
                        start.m_phase = EExerciseWorldPress::await_admission;
                        start.m_waits = 0u;
                        record("press_queued", kTerrainAdmissionWaitFrames);
                    }
                } else if (start.m_waits >= kTerrainWorldSettleFrames) {
                    probe.m_evidence += terrainWriterObservation_();
                    failTerrainSurface_(
                        probe,
                        "fixture_precondition_unmet=game cursor did not acquire the target production terrain pick while unheld");
                }
                return false;
            }

            case EExerciseWorldPress::await_admission: {
                ++start.m_waits;
                record("await_admission", kTerrainAdmissionWaitFrames);

                if (writer.m_held_stroke != 0u or writer.m_queued_bends != 0u) {
                    start.m_stroke = writer.m_held_stroke != 0u ? writer.m_held_stroke
                                     : m_frame.m_stroke         ? *m_frame.m_stroke
                                                                : 0u;
                    if (start.m_stroke == 0u) {
                        probe.m_evidence += terrainWriterObservation_();
                        failTerrainSurface_(probe, "world press has queued bends but no captured stroke identity");
                        return false;
                    }

                    start.m_phase = EExerciseWorldPress::admitted;
                    probe.m_evidence += std::format(
                        "world_press_admitted name={} stroke={} attempt={} press_ui={} admitted_ui={} waits={} "
                        "held_stroke={} queued_bends={} active={} popup={} primary_down={} ui_mouse_capture={}\n",
                        name, start.m_stroke, start.m_attempts, start.m_press_ui, frame, start.m_waits,
                        writer.m_held_stroke, writer.m_queued_bends, m_state.m_exercise_ui.m_active,
                        m_state.m_exercise_ui.m_popup, m_state.m_exercise_ui.m_primary_down, captured);
                    return true;
                }

                if (start.m_waits < kTerrainAdmissionWaitFrames) {
                    return false;
                }

                probe.m_evidence += terrainWriterObservation_();
                if (start.m_attempts >= 2u) {
                    // failTerrainSurface_ balances both native buttons.
                    failTerrainSurface_(
                        probe, "world press never reached the writer after two bounded attempts; " +
                                   terrainWriterObservation_());
                    return false;
                }

                const std::array events{ExerciseWindowInput{ExerciseMouseButton{false, button}}};
                if (queueTerrainSurface_(probe, events)) {
                    start.m_release_ui = frame;
                    record("release_for_retry", kTerrainAdmissionWaitFrames);
                    start.m_phase = EExerciseWorldPress::clear_for_retry;
                    start.m_waits = 0u;
                    start.m_clear_frames = 0u;
                }
                return false;
            }

            case EExerciseWorldPress::clear_for_retry:
                ++start.m_waits;
                start.m_clear_frames = clear and not captured and not m_frame.m_held ? start.m_clear_frames + 1u : 0u;
                record("clear_for_retry", kTerrainWorldSettleFrames);

                if (start.m_clear_frames >= 2u) {
                    probe.m_evidence += std::format(
                        "world_retry_gesture_clear name={} attempts={} next_attempt={} retry_release_ui={} "
                        "clear_ui={} game_held={} active={} popup={} primary_down={} ui_mouse_capture={}\n",
                        name, start.m_attempts, start.m_attempts + 1u, start.m_release_ui, frame, m_frame.m_held,
                        m_state.m_exercise_ui.m_active, m_state.m_exercise_ui.m_popup,
                        m_state.m_exercise_ui.m_primary_down, captured);
                    move();
                } else if (start.m_waits >= kTerrainWorldSettleFrames) {
                    probe.m_evidence += terrainWriterObservation_();
                    failTerrainSurface_(probe, "world press retry blocked by uncleared UI state after native release");
                }
                return false;

            case EExerciseWorldPress::admitted: return true;
        }

        return false;
    }

    std::optional<float2> TerrainExercise::Turn::terrainSurfaceClient_(const colony::TerrainBrushPoint point) const {
        const auto map = m_frame.m_map;
        const auto viewport = m_frame.m_viewport;
        if (not viewport or
            not m_frame.m_driver or
            not map.m_valid or
            map.m_cells_per_metre == 0u or
            not std::isfinite(point.m_x) or
            not std::isfinite(point.m_y) or
            point.m_x < 0.0 or
            point.m_y < 0.0 or
            point.m_x >= m_frame.m_driver->grid().edge() or
            point.m_y >= m_frame.m_driver->grid().edge()) {
            return std::nullopt;
        }

        const float scale = static_cast<float>(map.m_cells_per_metre);
        const auto client = map.worldToClient(
            float2{static_cast<float>(point.m_x) / scale, static_cast<float>(point.m_y) / scale});
        const auto size = viewport->getWindow().m_window_size;
        const float2 extent{static_cast<float>(size.x), static_cast<float>(size.y)};
        if (not client or
            not std::isfinite(client->x) or
            not std::isfinite(client->y) or
            client->x < 0.0f or
            client->y < 0.0f or
            client->x >= extent.x or
            client->y >= extent.y or
            not game::ui::isWorldPoint(*client, extent, m_frame.m_ui_chrome)) {
            return std::nullopt;
        }

        return client and pick_(*client) ? client : std::nullopt;
    }

    std::vector<colony::TerrainBrushPoint> TerrainExercise::Turn::terrainFixtureSeeds_(
        TerrainSurfaceProbe &probe, const std::string_view name) const {
        std::vector<colony::TerrainBrushPoint> seeds{};
        const auto viewport = m_frame.m_viewport;
        if (not viewport or not m_frame.m_driver) {
            return seeds;
        }

        const auto size = viewport->getWindow().m_window_size;
        const float2 extent{static_cast<float>(size.x), static_cast<float>(size.y)};
        constexpr std::array fractions{0.5f, 0.65f, 0.35f, 0.8f, 0.2f};
        u32 candidate = 0u;
        for (const float fy: fractions) {
            for (const float fx: fractions) {
                const float2 client{std::floor(extent.x * fx), std::floor(extent.y * fy)};
                const bool inside = client.x >= 0.0f and
                                    client.y >= 0.0f and
                                    client.x < extent.x and
                                    client.y < extent.y and
                                    game::ui::isWorldPoint(client, extent, m_frame.m_ui_chrome);
                const auto picked = inside ? pick_(client) : std::nullopt;
                const bool valid = picked and
                                   picked->m_x >= 0.0 and
                                   picked->m_y >= 0.0 and
                                   picked->m_x < m_frame.m_driver->grid().edge() and
                                   picked->m_y < m_frame.m_driver->grid().edge();
                probe.m_evidence += std::format(
                    "fixture_seed name={} candidate={} seed_index={} client=({},{}) live_client_extent=({},{}) "
                    "production_pick_valid={} picked_native={} ui={}\n",
                    name, candidate++, valid ? static_cast<i64>(seeds.size()) : -1, client.x, client.y, size.x, size.y,
                    valid, picked ? std::format("({},{})", picked->m_x, picked->m_y) : "null",
                    m_state.m_exercise_ui.m_frame);
                if (valid) {
                    seeds.push_back(*picked);
                }
            }
        }

        return seeds;
    }

    std::optional<colony::ColonyToolChrome> TerrainExercise::Turn::terrainFixtureRegion_(
        const sim::GlobalCellPos origin) const {
        constexpr u32 edge = 48u;
        if (not m_frame.m_driver or
            origin.m_x + edge >= m_frame.m_driver->grid().edge() or
            origin.m_y + edge >= m_frame.m_driver->grid().edge()) {
            return std::nullopt;
        }

        colony::ColonyToolChrome bounds{
            .m_min = float2{std::numeric_limits<float>::max(), std::numeric_limits<float>::max()},
            .m_max = float2{std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest()}};
        for (const u32 dy: {0u, edge}) {
            for (const u32 dx: {0u, edge}) {
                const auto client = terrainSurfaceClient_(
                    {static_cast<double>(origin.m_x + dx), static_cast<double>(origin.m_y + dy)});
                if (not client) {
                    return std::nullopt;
                }

                bounds.m_min.x = std::min(bounds.m_min.x, client->x);
                bounds.m_min.y = std::min(bounds.m_min.y, client->y);
                bounds.m_max.x = std::max(bounds.m_max.x, client->x);
                bounds.m_max.y = std::max(bounds.m_max.y, client->y);
            }
        }

        // Conservatively reject any panel intersecting the projected
        // region's bounding box, not merely panels covering its corners.
        for (const auto &chrome: m_frame.m_terrain_chrome) {
            if (bounds.m_min.x < chrome.m_max.x and
                bounds.m_max.x > chrome.m_min.x and
                bounds.m_min.y < chrome.m_max.y and
                bounds.m_max.y > chrome.m_min.y) {
                return std::nullopt;
            }
        }

        return bounds;
    }

    bool TerrainExercise::Turn::recordTerrainFixturePoint_(
        TerrainSurfaceProbe &probe, const std::string_view name, const u32 index,
        const colony::TerrainBrushPoint point) const {
        const auto viewport = m_frame.m_viewport;
        const auto map = m_frame.m_map;
        const auto client = terrainSurfaceClient_(point);
        const auto size = viewport ? viewport->getWindow().m_window_size : int2{0, 0};
        const bool inside_world = m_frame.m_driver and
                                  point.m_x >= 0.0 and
                                  point.m_y >= 0.0 and
                                  point.m_x < m_frame.m_driver->grid().edge() and
                                  point.m_y < m_frame.m_driver->grid().edge();
        if (client) {
            probe.m_evidence += std::format(
                "fixture_point name={} index={} native=({},{}) client=({},{}) live_client_extent=({},{}) "
                "map_client_extent=({},{}) inside_world={} inside_viewport=true outside_chrome=true ui={}\n",
                name, index, point.m_x, point.m_y, client->x, client->y, size.x, size.y, map.m_viewport.m_client_size.x,
                map.m_viewport.m_client_size.y, inside_world, m_state.m_exercise_ui.m_frame);
        } else {
            probe.m_evidence += std::format(
                "fixture_point name={} index={} native=({},{}) live_client_extent=({},{}) "
                "map_client_extent=({},{}) inside_world={} visible=false ui={}\n",
                name, index, point.m_x, point.m_y, size.x, size.y, map.m_viewport.m_client_size.x,
                map.m_viewport.m_client_size.y, inside_world, m_state.m_exercise_ui.m_frame);
            if (map.m_cells_per_metre != 0u) {
                const float scale = static_cast<float>(map.m_cells_per_metre);
                if (const auto projected = map.worldToClient(
                        float2{static_cast<float>(point.m_x) / scale, static_cast<float>(point.m_y) / scale})) {
                    probe.m_evidence += std::format(
                        "fixture_point_rejected name={} index={} projected_client=({},{}) live_client_extent=({},{})\n",
                        name, index, projected->x, projected->y, size.x, size.y);
                }
            }
        }

        return client.has_value();
    }

    void TerrainExercise::Turn::recordTerrainFixtureRegion_(
        TerrainSurfaceProbe &probe, const std::string_view name, const sim::GlobalCellPos origin,
        const colony::ColonyToolChrome &bounds) const {
        const auto size = m_frame.m_viewport->getWindow().m_window_size;
        const auto map = m_frame.m_map;
        probe.m_evidence += std::format(
            "fixture_region name={} origin=({},{}) edge=48 client_min=({},{}) client_max=({},{}) "
            "live_client_extent=({},{}) map_client_extent=({},{}) world_edge={} "
            "inside_world=true inside_viewport=true outside_chrome=true ui={}\n",
            name, origin.m_x, origin.m_y, bounds.m_min.x, bounds.m_min.y, bounds.m_max.x, bounds.m_max.y, size.x,
            size.y, map.m_viewport.m_client_size.x, map.m_viewport.m_client_size.y, m_frame.m_driver->grid().edge(),
            m_state.m_exercise_ui.m_frame);
    }

    void TerrainExercise::Turn::unavailableTerrainSurface_(TerrainSurfaceProbe &probe, const std::string_view reason) {
        probe.m_fixture_unavailable = true;
        probe.m_complete = true;
        m_state.m_exercise_action_message = std::string{reason};
        probe.m_evidence += std::format("fixture_precondition_unmet={}\n", reason);
    }

    bool TerrainExercise::Turn::terrainFixtureMaterialAllowed_(const std::string_view key) const {
        const auto *const catalog = m_frame.m_driver ? m_frame.m_driver->contentCatalog() : nullptr;
        const auto *const material = catalog ? catalog->findMaterial(key) : nullptr;
        if (not material or
            material->m_representation != colony::EMaterialRepresentation::terrain or
            material->m_phase != colony::EMaterialPhase::solid) {
            return false;
        }

        // Match beginTerrainStroke's catalog-backed material check,
        // including the showcase's protected service-lamp identity.
        const auto *const world = m_frame.m_driver->preparedWorld();
        const auto *const lamp = world and world->lightingShowcase() ? catalog->findMaterial("showcase_amber_lamp")
                                                                     : nullptr;
        return not lamp or material->m_numeric_id != lamp->m_numeric_id;
    }

    bool TerrainExercise::Turn::prepareTerrainSurface_(TerrainSurfaceProbe &probe) {
        if (not m_frame.m_driver or
            not m_frame.m_driver_ready or
            not m_frame.m_world_frame_presented or
            not m_frame.m_available) {
            return false;
        }

        const auto error = m_frame.m_driver->setTerrainBrushHistoryEnabled(true);
        if (error == std::errc::device_or_resource_busy) {
            return false;
        }

        if (error) {
            failTerrainSurface_(probe, "surface fixture could not enable writer history: " + error.message());
            return false;
        }

        if (m_frame.m_materials.size() < 2u) {
            unavailableTerrainSurface_(
                probe, "surface fixture needs two solid terrain materials accepted by the writer");
            return false;
        }

        // Find an entirely empty, visible fixture; never mutate the grid
        // to arrange a test. All later fixture construction uses LMB.
        constexpr u32 edge = 48u;
        const auto seeds = terrainFixtureSeeds_(probe, "surface");
        if (seeds.empty()) {
            unavailableTerrainSurface_(probe, "no visible client sample has a usable production terrain pick");
            return false;
        }

        bool found = false;
        for (u32 seed = 0u; seed < seeds.size() and not found; ++seed) {
            const auto picked = seeds[seed];
            const sim::GlobalCellPos cell{static_cast<u32>(picked.m_x), static_cast<u32>(picked.m_y)};
            if (cell.m_x < edge / 2u or cell.m_y < edge / 2u) {
                continue;
            }

            const sim::GlobalCellPos origin{cell.m_x - edge / 2u, cell.m_y - edge / 2u};
            if (origin.m_x + edge >= m_frame.m_driver->grid().edge() or
                origin.m_y + edge >= m_frame.m_driver->grid().edge()) {
                continue;
            }

            const auto bounds = terrainFixtureRegion_(origin);
            if (not bounds) {
                continue;
            }

            bool available = true;
            for (u32 dy = 0u; dy < edge and available; ++dy) {
                for (u32 dx = 0u; dx < edge and available; ++dx) {
                    const auto value = m_frame.m_driver->grid().getCell({origin.m_x + dx, origin.m_y + dy});
                    available = value.has_value() and value->m_element == 0u;
                }
            }

            if (available) {
                probe.m_origin = origin;
                probe.m_fixture_origin = origin;
                probe.m_evidence += std::format(
                    "fixture_seed_selected name=surface seed_index={} picked_native=({},{}) "
                    "picked_cell=({},{}) origin=({},{})\n",
                    seed, picked.m_x, picked.m_y, cell.m_x, cell.m_y, origin.m_x, origin.m_y);
                found = true;
            }
        }

        if (not found) {
            unavailableTerrainSurface_(
                probe, "no empty 48x48 native region wholly inside the live client viewport and outside chrome");
            return false;
        }

        const auto *const catalog = m_frame.m_driver->contentCatalog();
        const auto editable = [this, catalog](const colony::ToolMaterialChoice &choice) {
            const auto *const material = catalog ? catalog->findMaterial(choice.m_key) : nullptr;
            return material and terrainFixtureMaterialAllowed_(choice.m_key) and material->m_diggable.value_or(false);
        };
        const auto first_choice = std::ranges::find_if(m_frame.m_materials, editable);
        const auto second_choice = first_choice == m_frame.m_materials.end()
                                       ? m_frame.m_materials.end()
                                       : std::find_if(std::next(first_choice), m_frame.m_materials.end(), editable);
        if (first_choice == m_frame.m_materials.end() or second_choice == m_frame.m_materials.end()) {
            unavailableTerrainSurface_(
                probe,
                "surface fixture needs two diggable solid terrain materials accepted by the writer, excluding the service lamp");
            return false;
        }

        const auto &first = *first_choice;
        const auto &second = *second_choice;
        const auto *const a = catalog ? catalog->findMaterial(first.m_key) : nullptr;
        const auto *const b = catalog ? catalog->findMaterial(second.m_key) : nullptr;
        if (not a or not b or a->m_numeric_id == b->m_numeric_id) {
            failTerrainSurface_(probe, "terrain choices did not resolve to distinct solid IDs");
            return false;
        }

        for (const auto *const material: {a, b}) {
            probe.m_evidence += std::format(
                "fixture_material key={} id={} representation=terrain phase=solid service_lamp=false "
                "diggable={} writer_valid=true\n",
                material->m_key, material->m_numeric_id, material->m_diggable.value_or(false));
        }

        const auto click = [&](std::string item) {
            TerrainSurfaceAction action{};
            action.m_item = std::move(item);
            action.m_kind = ETerrainSurfaceAction::click;
            probe.m_actions.push_back(std::move(action));
        };
        const auto number = [&](std::string item, std::string text) {
            TerrainSurfaceAction action{};
            action.m_item = std::move(item);
            action.m_text = std::move(text);
            action.m_kind = ETerrainSurfaceAction::number;
            probe.m_actions.push_back(std::move(action));
        };
        const auto stroke =
            [&](const ETerrainSurfaceAction kind, const colony::TerrainBrushPoint from,
                const colony::TerrainBrushPoint to, const double radius, const u16 material, const double kelvin = 0.0,
                const EExerciseMouseButton button = EExerciseMouseButton::left, const bool spawn_debris = true) {
                TerrainSurfaceAction action{};
                action.m_from = from;
                action.m_to = to;
                action.m_radius = radius;
                action.m_kelvin = kelvin;
                action.m_material = material;
                action.m_kind = kind;
                action.m_button = button;
                action.m_spawn_debris = spawn_debris;
                probe.m_actions.push_back(std::move(action));
            };

        const auto point = [&](const double x, const double y) {
            return colony::TerrainBrushPoint{probe.m_origin.m_x + x, probe.m_origin.m_y + y};
        };
        const auto p = point(9.5, 10.5), end = point(15.5, 10.5);
        const auto erosion = point(32.5, 12.5), thermal = point(30.5, 32.5);
        std::optional<colony::TerrainBrushPoint> undiggable{};
        const auto client_size = m_frame.m_viewport->getWindow().m_window_size;
        for (float y = 32.0f; y < static_cast<float>(client_size.y) and not undiggable; y += 8.0f) {
            for (float x = 32.0f; x < static_cast<float>(client_size.x) and not undiggable; x += 8.0f) {
                const auto picked = pick_(float2{x, y});
                if (not picked or
                    picked->m_x < 16.0 or
                    picked->m_y < 16.0 or
                    picked->m_x + 32.0 >= m_frame.m_driver->grid().edge() or
                    picked->m_y + 32.0 >= m_frame.m_driver->grid().edge()) {
                    continue;
                }

                const sim::GlobalCellPos cell{static_cast<u32>(picked->m_x), static_cast<u32>(picked->m_y)};
                const auto value = m_frame.m_driver->grid().getCell(cell);
                const auto *const material = value ? catalog->findMaterial(value->m_element) : nullptr;
                if (material and
                    value->m_element != 0u and
                    not material->m_diggable.value_or(false) and
                    terrainSurfaceClient_(*picked)) {
                    undiggable = *picked;
                    probe.m_evidence += std::format(
                        "fixture_seed_selected name=undiggable client=({},{}) picked_native=({},{}) "
                        "picked_cell=({},{}) production_pick_valid=true\n",
                        x, y, picked->m_x, picked->m_y, cell.m_x, cell.m_y);
                }
            }
        }

        if (not undiggable) {
            failTerrainSurface_(
                probe, "surface fixture has no visible undiggable cell; protection coverage unavailable");
            return false;
        }

        click("terrain_rail");
        click("terrain_tool_add");
        click("terrain_material");
        click(std::format("terrain_material:{}", first.m_key));
        click("terrain_mode");
        click("terrain_continuous");
        number("terrain_radius", "4");
        stroke(ETerrainSurfaceAction::paint, p, end, 4.0, a->m_numeric_id);
        stroke(ETerrainSurfaceAction::paint, erosion, erosion, 4.0, a->m_numeric_id);
        stroke(ETerrainSurfaceAction::erode, erosion, erosion, 4.0, 0u, 0.0, EExerciseMouseButton::right);
        click("terrain_erode_debris");
        probe.m_actions.back().m_text = "off";
        const auto without_debris = point(10.5, 31.5);
        stroke(ETerrainSurfaceAction::paint, without_debris, without_debris, 4.0, a->m_numeric_id);
        stroke(
            ETerrainSurfaceAction::erode, without_debris, without_debris, 4.0, 0u, 0.0, EExerciseMouseButton::right,
            false);
        click("terrain_erode_debris");
        probe.m_actions.back().m_text = "on";
        stroke(ETerrainSurfaceAction::erode, *undiggable, *undiggable, 4.0, 0u, 0.0, EExerciseMouseButton::right);
        probe.m_actions.back().m_text = "undiggable";

        number("terrain_radius", "8");
        stroke(ETerrainSurfaceAction::paint, thermal, thermal, 8.0, a->m_numeric_id);
        click("terrain_tool_heat");
        number("terrain_radius", "4");
        number("terrain_kelvin", "128");
        stroke(ETerrainSurfaceAction::heat, thermal, thermal, 4.0, a->m_numeric_id, 128.0);
        stroke(
            ETerrainSurfaceAction::heat, thermal, thermal, 4.0, a->m_numeric_id, -128.0, EExerciseMouseButton::right);

        click("terrain_tool_delete");
        click("terrain_tool_add");
        click("terrain_material");
        click(std::format("terrain_material:{}", second.m_key));
        number("terrain_radius", "0.5");
        stroke(ETerrainSurfaceAction::paint, thermal, thermal, 0.5, b->m_numeric_id);
        click("terrain_material");
        click(std::format("terrain_material:{}", first.m_key));
        stroke(ETerrainSurfaceAction::paint, thermal, thermal, 0.5, a->m_numeric_id);
        click("terrain_material");
        click(std::format("terrain_material:{}", second.m_key));
        number("terrain_radius", "8");
        stroke(ETerrainSurfaceAction::paint, thermal, thermal, 8.0, b->m_numeric_id);
        stroke(ETerrainSurfaceAction::chrome, p, end, 8.0, b->m_numeric_id);

        const auto bounds = terrainFixtureRegion_(probe.m_fixture_origin);
        if (not bounds) {
            unavailableTerrainSurface_(probe, "surface 48x48 fixture is outside the live client viewport or chrome");
            return false;
        }

        recordTerrainFixtureRegion_(probe, "surface", probe.m_fixture_origin, *bounds);
        for (u32 index = 0u; index < probe.m_actions.size(); ++index) {
            const auto &action = probe.m_actions[index];
            if (action.m_kind == ETerrainSurfaceAction::click or action.m_kind == ETerrainSurfaceAction::number) {
                continue;
            }

            if (not recordTerrainFixturePoint_(probe, "surface_from", index, action.m_from) or
                not recordTerrainFixturePoint_(probe, "surface_to", index, action.m_to)) {
                unavailableTerrainSurface_(probe, "surface path point is outside the world, live viewport or chrome");
                return false;
            }
        }

        probe.m_evidence += std::format(
            "fixture origin=({},{}), edge=48 materials={}({}),{}({}); "
            "all fixture edits use native window input; Gaussian tolerance=max(0.001K,abs(expected)/1024+0.01K)\n",
            probe.m_origin.m_x, probe.m_origin.m_y, first.m_key, a->m_numeric_id, second.m_key, b->m_numeric_id);
        return true;
    }

    bool TerrainExercise::Turn::advanceTerrainSurfaceWidget_(
        TerrainSurfaceProbe &probe, const TerrainSurfaceAction &action) {
        probe.m_ui_frame = m_state.m_exercise_ui.m_frame;
        if (probe.m_phase >= 3u and action.m_kind == ETerrainSurfaceAction::click) {
            if (probe.m_phase == 3u) {
                if (m_state.m_exercise_ui.m_primary_down) {
                    if (++probe.m_settle_waits > 3u) {
                        failTerrainSurface_(probe, "native mouse-up did not settle for " + action.m_item);
                    }

                    probe.m_ui_frame = m_state.m_exercise_ui.m_frame;
                    return false;
                }

                probe.m_release_seen_ui = m_state.m_exercise_ui.m_frame;
                probe.m_phase = 4u;
                probe.m_settle_waits = 0u;
                probe.m_ui_frame = m_state.m_exercise_ui.m_frame;
                probe.m_evidence += std::format(
                    "click_release_seen item={} release_queued_ui={} release_seen_ui={} extra_ui_frame_required=true\n",
                    action.m_item, probe.m_release_ui, probe.m_release_seen_ui);
                return false;
            }

            // Popup choices disappear on mouse-up. Assert their committed
            // selection rather than requiring a stale rectangle to survive.
            const auto *const selected = exerciseItem_(action.m_item);
            const bool intent_required = action.m_item.starts_with("terrain_tool_") or action.m_item == "terrain_rail";
            if (intent_required) {
                if (probe.m_intent_seen_ui == 0u) {
                    ++probe.m_settle_waits;
                    const bool matched = m_state.m_exercise_intent_serial > probe.m_intent_before and
                                         m_state.m_exercise_last_intent.m_kind == colony::EColonyIntent::select_tool and
                                         m_state.m_exercise_last_intent.m_arg == probe.m_expected_arg;
                    probe.m_evidence += std::format(
                        "click_intent_wait item={} id={} intent_before={} intent_after={} ack_ui={} "
                        "intent_kind={} intent_arg={} expected_arg={} intent_matched={} settle_waits={} intent_wait_limit={}\n",
                        action.m_item, probe.m_item_id, probe.m_intent_before, m_state.m_exercise_intent_serial,
                        m_state.m_exercise_ui.m_frame, static_cast<u32>(m_state.m_exercise_last_intent.m_kind),
                        m_state.m_exercise_last_intent.m_arg, probe.m_expected_arg, matched, probe.m_settle_waits,
                        kTerrainIntentWaitFrames);
                    if (matched) {
                        probe.m_intent_seen_ui = m_state.m_exercise_ui.m_frame;
                        probe.m_intent_seen_serial = m_state.m_exercise_intent_serial;
                        probe.m_selection_waits = 0u;
                        probe.m_phase = 5u;
                        probe.m_evidence += std::format(
                            "click_intent_ack item={} id={} intent_before={} intent_seen_serial={} "
                            "intent_seen_ui={} intent_kind={} intent_arg={} selected={} settle_waits={} "
                            "intent_wait_limit={} extra_ui_frame_required=true\n",
                            action.m_item, probe.m_item_id, probe.m_intent_before, probe.m_intent_seen_serial,
                            probe.m_intent_seen_ui, static_cast<u32>(m_state.m_exercise_last_intent.m_kind),
                            m_state.m_exercise_last_intent.m_arg, selected and selected->m_selected,
                            probe.m_settle_waits, kTerrainIntentWaitFrames);
                    } else if (probe.m_settle_waits >= kTerrainIntentWaitFrames) {
                        failTerrainSurface_(
                            probe, "native button did not produce its matching intent: " + action.m_item);
                    }

                    return false;
                } else {
                    const bool committed = m_state.m_exercise_ui.m_frame > probe.m_intent_seen_ui and
                                           selected and
                                           selected->m_id == probe.m_item_id and
                                           selected->m_selected and
                                           static_cast<u32>(m_frame.m_ui_state.m_tool) == probe.m_expected_arg;
                    ++probe.m_selection_waits;
                    probe.m_evidence += std::format(
                        "click_selection_ack item={} id={} intent_before={} intent_seen_serial={} intent_after={} "
                        "intent_seen_ui={} selection_ui={} selected={} expected_arg={} settle_waits={} "
                        "selection_waits={} selection_wait_limit={} committed={}\n",
                        action.m_item, probe.m_item_id, probe.m_intent_before, probe.m_intent_seen_serial,
                        m_state.m_exercise_intent_serial, probe.m_intent_seen_ui, m_state.m_exercise_ui.m_frame,
                        selected and selected->m_selected, probe.m_expected_arg, probe.m_settle_waits,
                        probe.m_selection_waits, kTerrainSelectionWaitFrames, committed);
                    if (not committed and probe.m_selection_waits >= kTerrainSelectionWaitFrames) {
                        failTerrainSurface_(
                            probe, "matching native intent did not settle into selection: " + action.m_item);
                    }

                    return committed;
                }
            }

            bool committed = true;
            if (action.m_item == "terrain_erode_debris") {
                const bool expected = action.m_text == "on";
                probe.m_evidence += std::format(
                    "native checkbox item={} expected={} selected={} state={} ui={}\n", action.m_item, expected,
                    selected and selected->m_selected, m_frame.m_ui_state.m_terrain.m_spawn_debris,
                    m_state.m_exercise_ui.m_frame);
                committed = selected and
                            selected->m_selected == expected and
                            m_frame.m_ui_state.m_terrain.m_spawn_debris == expected;
            }

            if (action.m_item == "terrain_continuous") {
                committed = m_frame.m_ui_state.m_terrain.m_continuous and m_state.m_exercise_ui.m_popup == 0u;
            } else if (action.m_item.starts_with("terrain_material:")) {
                committed = m_frame.m_ui_state.m_terrain.m_material ==
                                action.m_item.substr(std::string_view{"terrain_material:"}.size()) and
                            m_state.m_exercise_ui.m_popup == 0u;
            } else if (action.m_item == "terrain_material" or action.m_item == "terrain_mode") {
                committed = m_state.m_exercise_ui.m_popup != 0u;
            }

            probe.m_evidence += std::format(
                "click_ack item={} id={} release_queued_ui={} release_seen_ui={} ack_ui={} selected={} "
                "intent_before={} intent_after={} intent_kind={} intent_arg={} expected_arg={} intent_required={} committed={} settle_waits={}\n",
                action.m_item, probe.m_item_id, probe.m_release_ui, probe.m_release_seen_ui,
                m_state.m_exercise_ui.m_frame, selected and selected->m_selected, probe.m_intent_before,
                m_state.m_exercise_intent_serial, static_cast<u32>(m_state.m_exercise_last_intent.m_kind),
                m_state.m_exercise_last_intent.m_arg, probe.m_expected_arg,
                action.m_item.starts_with("terrain_tool_") or action.m_item == "terrain_rail", committed,
                probe.m_settle_waits);
            if (not committed) {
                if (++probe.m_settle_waits > 3u) {
                    failTerrainSurface_(
                        probe, "native button did not produce its settled intent/state: " + action.m_item);
                }

                probe.m_ui_frame = m_state.m_exercise_ui.m_frame;
                return false;
            }

            return true;
        }

        const auto *const item = exerciseItem_(action.m_item);
        if (not item or not item->m_enabled) {
            failTerrainSurface_(probe, "missing or disabled native widget " + action.m_item);
            return false;
        }

        if (probe.m_phase == 0u and action.m_item == "terrain_rail" and item->m_selected) {
            return true; // The preceding roundtrip already opened Terrain.
        }

        std::vector<ExerciseWindowInput> events{};
        const bool number = action.m_kind == ETerrainSurfaceAction::number;
        switch (probe.m_phase) {
            case 0u:
                probe.m_item_id = item->m_id;
                probe.m_hover_retries = 0u;
                probe.m_active_waits = 0u;
                probe.m_settle_waits = 0u;
                probe.m_release_seen_ui = 0u;
                probe.m_intent_seen_ui = 0u;
                probe.m_intent_seen_serial = 0u;
                probe.m_selection_waits = 0u;
                probe.m_intent_before = m_state.m_exercise_intent_serial;
                probe.m_expected_arg = static_cast<u32>(
                    action.m_item == "terrain_tool_add"      ? colony::EColonyTool::terrain_add
                    : action.m_item == "terrain_tool_delete" ? colony::EColonyTool::terrain_delete
                    : action.m_item == "terrain_tool_heat"   ? colony::EColonyTool::terrain_heat
                                                             : m_frame.m_ui_state.m_terrain_tool);
                events.emplace_back(ExercisePointerMove{
                    number ? float2{
                                 item->m_min.x + (item->m_max.x - item->m_min.x) * 0.2f,
                                 (item->m_min.y + item->m_max.y) * 0.5f}
                           : (item->m_min + item->m_max) * 0.5f});
                break;
            case 1u:
                if (m_state.m_exercise_ui.m_hovered != item->m_id) {
                    if (++probe.m_hover_retries > 3u) {
                        failTerrainSurface_(probe, "native hover missed " + action.m_item);
                        return false;
                    }

                    const float2 point = number
                        ? float2{item->m_min.x + (item->m_max.x - item->m_min.x) * 0.2f,
                                 (item->m_min.y + item->m_max.y) * 0.5f}
                        : (item->m_min + item->m_max) * 0.5f;
                    const std::array retry{ExerciseWindowInput{ExercisePointerMove{point}}};
                    if (queueTerrainSurface_(probe, retry)) {
                        probe.m_evidence += std::format(
                            "hover_retry item={} id={} observed_hover={} ui={} retry={} limit=3\n", action.m_item,
                            item->m_id, m_state.m_exercise_ui.m_hovered, m_state.m_exercise_ui.m_frame,
                            probe.m_hover_retries);
                    }

                    return false;
                }

                events.emplace_back(ExerciseMouseButton{true});
                break;
            case 2u:
                if (not m_state.m_exercise_ui.m_primary_down or m_state.m_exercise_ui.m_active != probe.m_item_id) {
                    if (++probe.m_active_waits > 3u) {
                        failTerrainSurface_(probe, "native mouse-down did not activate " + action.m_item);
                    }

                    probe.m_ui_frame = m_state.m_exercise_ui.m_frame;
                    return false;
                }

                probe.m_active_waits = 0u;
                probe.m_release_ui = m_state.m_exercise_ui.m_frame;
                events.emplace_back(ExerciseMouseButton{false});
                break;
            case 3u:
                if (m_state.m_exercise_ui.m_primary_down or m_state.m_exercise_ui.m_active != probe.m_item_id) {
                    probe.m_evidence += std::format(
                        "numeric_focus_wait item={} id={} ui={} active={} primary_down={} wait={} limit=3\n",
                        action.m_item, probe.m_item_id, m_state.m_exercise_ui.m_frame, m_state.m_exercise_ui.m_active,
                        m_state.m_exercise_ui.m_primary_down, probe.m_active_waits);
                    if (++probe.m_active_waits > 3u) {
                        failTerrainSurface_(probe, "native InputFloat editor did not retain focus: " + action.m_item);
                    }
                    return false;
                }

                if (probe.m_release_seen_ui == 0u) {
                    probe.m_release_seen_ui = m_state.m_exercise_ui.m_frame;
                    probe.m_evidence += std::format(
                        "numeric_focus item={} id={} release_queued_ui={} release_seen_ui={} "
                        "active={} text_active=true extra_ui_frame_required=true\n",
                        action.m_item, probe.m_item_id, probe.m_release_ui, probe.m_release_seen_ui,
                        m_state.m_exercise_ui.m_active);
                    return false;
                }

                events.emplace_back(ExerciseKey{EKeyboardKey::left_control, true});
                events.emplace_back(ExerciseKey{EKeyboardKey::a, true});
                break;
            case 4u:
                events.emplace_back(ExerciseKey{EKeyboardKey::a, false});
                events.emplace_back(ExerciseKey{EKeyboardKey::left_control, false});
                break;
            case 5u:
                if (m_state.m_exercise_ui.m_active != probe.m_item_id) {
                    failTerrainSurface_(probe, "native InputFloat lost text focus before characters: " + action.m_item);
                    return false;
                }

                for (const char character: action.m_text) {
                    events.emplace_back(ExerciseCharacter{static_cast<hal::native::char_t>(character)});
                }
                break;
            case 6u: events.emplace_back(ExerciseKey{EKeyboardKey::enter, true}); break;
            case 7u: events.emplace_back(ExerciseKey{EKeyboardKey::enter, false}); break;
            default:
                probe.m_evidence += std::format(
                    "native_numeric item={} widget=InputFloat expected={} observed_radius={} observed_kelvin={} "
                    "tolerance=0.001 release_queued_ui={} release_seen_ui={} ack_ui={} active={}\n",
                    action.m_item, action.m_text, m_frame.m_ui_state.m_terrain.m_radius_cells,
                    m_frame.m_ui_state.m_terrain.m_kelvin, probe.m_release_ui, probe.m_release_seen_ui,
                    m_state.m_exercise_ui.m_frame, m_state.m_exercise_ui.m_active);
                if ((action.m_item == "terrain_radius" and
                        std::abs(m_frame.m_ui_state.m_terrain.m_radius_cells - std::stof(action.m_text)) > 0.001f) or
                    (action.m_item == "terrain_kelvin" and
                        std::abs(m_frame.m_ui_state.m_terrain.m_kelvin - std::stof(action.m_text)) > 0.001f)) {
                    if (++probe.m_settle_waits > 3u) {
                        failTerrainSurface_(probe, "native numeric edit did not commit " + action.m_item);
                    }
                    return false;
                }

                return not probe.m_failed;
        }

        if (queueTerrainSurface_(probe, events)) {
            probe.m_evidence += std::format(
                "widget item={} id={} phase={} rect=({},{})-({},{}) selected={} ui={}\n", item->m_name, item->m_id,
                probe.m_phase, item->m_min.x, item->m_min.y, item->m_max.x, item->m_max.y, item->m_selected,
                item->m_frame);
            ++probe.m_phase;
        }

        return false;
    }

    bool TerrainExercise::Turn::checkTerrainSurfaceStroke_(
        TerrainSurfaceProbe &probe, const TerrainSurfaceAction &action, const bool mid_hold) {
        constexpr u32 edge = 48u;
        const auto history = m_frame.m_driver->terrainBrushHistory();
        if (history.m_dropped != 0u) {
            failTerrainSurface_(probe, "terrain history overflowed; outside-capsule proof is unavailable");
            return false;
        }

        const auto end = mid_hold ? probe.m_mid : probe.m_to;
        const auto distance_squared = [&](const sim::GlobalCellPos pos) {
            const double dx = end.m_x - probe.m_from.m_x, dy = end.m_y - probe.m_from.m_y;
            const double px = pos.m_x + 0.5 - probe.m_from.m_x, py = pos.m_y + 0.5 - probe.m_from.m_y;
            const double length = dx * dx + dy * dy;
            const double t = length == 0.0 ? 0.0 : std::clamp((px * dx + py * dy) / length, 0.0, 1.0);
            return (px - t * dx) * (px - t * dx) + (py - t * dy) * (py - t * dy);
        };

        const auto heat_temperature = [&](const sim::GlobalCellPos pos, const float before) {
            const double q = distance_squared(pos) / (action.m_radius * action.m_radius);
            const double weight = std::max(0.0, (std::exp(-0.5 * q) - std::exp(-0.5)) / (1.0 - std::exp(-0.5)));
            return std::clamp(static_cast<double>(before) + action.m_kelvin * weight, 1.0, 65'504.0);
        };

        const auto heat_half_temperature = [&](const sim::GlobalCellPos pos, const float before) {
            // No-op classification needs the writer's float arithmetic at
            // binary16 rounding ties, not the double Gaussian tolerance.
            const float px = static_cast<float>((pos.m_x + 0.5 - probe.m_from.m_x) * 256.0);
            const float py = static_cast<float>((pos.m_y + 0.5 - probe.m_from.m_y) * 256.0);
            const float dx = static_cast<float>((end.m_x - probe.m_from.m_x) * 256.0);
            const float dy = static_cast<float>((end.m_y - probe.m_from.m_y) * 256.0);

            const float length = dx * dx + dy * dy;
            const float t = length > 0.0f ? std::clamp((px * dx + py * dy) / length, 0.0f, 1.0f) : 0.0f;
            const float x = px - t * dx, y = py - t * dy;
            const float radius = static_cast<float>(action.m_radius * 256.0);
            const float q = (x * x + y * y) / (radius * radius);
            const float rim = std::exp(-0.5f);
            const float weight = std::max(0.0f, (std::exp(-0.5f * q) - rim) / (1.0f - rim));
            return std::clamp(before + static_cast<float>(action.m_kelvin) * weight, 1.0f, 65'504.0f);
        };

        std::size_t writes = 0u, births = 0u, refusals = 0u;
        std::array<bool, edge * edge> heat_written{}, heat_refused{};
        std::array<double, edge * edge> heat_deltas{};
        std::array<u64, edge * edge> heat_waves{};
        std::size_t heat_written_cells = 0u, heat_refused_cells = 0u, heat_noop_cells = 0u;
        std::size_t heat_half_noop_cells = 0u, heat_vacuum_noop_cells = 0u;
        u64 tail = 0u, wave_end = 0u, last_wave = 0u;
        auto frozen = probe.m_before;
        auto replay = probe.m_before;
        for (const auto &record: history.m_records.subspan(probe.m_history_begin)) {
            if ((action.m_kind != ETerrainSurfaceAction::chrome and record.m_stroke != probe.m_stroke) or
                record.m_stroke == 0u) {
                continue;
            }

            if (const auto *const release = std::get_if<colony::TerrainBrushStrokeRelease>(&record.m_event)) {
                tail = release->m_tail_segment;
                wave_end = release->m_wave_end;
            }

            if (std::holds_alternative<colony::TerrainBrushCellRefusal>(record.m_event) or
                std::holds_alternative<colony::TerrainBrushSegmentRefusal>(record.m_event)) {
                ++refusals;
            }

            if (action.m_kind == ETerrainSurfaceAction::heat) {
                if (const auto *const refusal = std::get_if<colony::TerrainBrushCellRefusal>(&record.m_event)) {
                    const auto pos = refusal->m_cell;
                    if (pos.m_x < probe.m_origin.m_x or
                        pos.m_y < probe.m_origin.m_y or
                        pos.m_x >= probe.m_origin.m_x + edge or
                        pos.m_y >= probe.m_origin.m_y + edge or
                        distance_squared(pos) > action.m_radius * action.m_radius) {
                        failTerrainSurface_(probe, "heat refusal lies outside its capsule");
                        return false;
                    }

                    heat_refused[(pos.m_y - probe.m_origin.m_y) * edge + pos.m_x - probe.m_origin.m_x] = true;
                }
            }

            const auto *const write = std::get_if<colony::TerrainBrushWrite>(&record.m_event);
            if (not write) {
                continue;
            }

            ++writes;
            births += write->m_birth_reserved ? 1u : 0u;
            const auto pos = write->m_cell;
            if (pos.m_x < probe.m_origin.m_x or
                pos.m_y < probe.m_origin.m_y or
                pos.m_x >= probe.m_origin.m_x + edge or
                pos.m_y >= probe.m_origin.m_y + edge or
                distance_squared(pos) > action.m_radius * action.m_radius) {
                failTerrainSurface_(probe, "brush wrote outside its capsule");
                return false;
            }

            const u32 index = (pos.m_y - probe.m_origin.m_y) * edge + pos.m_x - probe.m_origin.m_x;
            if (action.m_kind == ETerrainSurfaceAction::heat) {
                const auto previous = lighting::packCell(
                    replay[index].m_element, static_cast<double>(replay[index].m_temperature));
                const auto old = lighting::packCell(write->m_old_id, static_cast<double>(write->m_old_k));
                const auto next = lighting::packCell(write->m_new_id, static_cast<double>(write->m_new_k));
                const auto expected_half = lighting::packCell(
                    write->m_old_id, static_cast<double>(heat_half_temperature(pos, write->m_old_k)));
                const double expected = heat_temperature(pos, write->m_old_k);
                const double tolerance = std::max(0.001, std::abs(expected) / 1024.0 + 0.01);
                if (not previous or
                    not old or
                    not next or
                    not expected_half or
                    *previous != *old or
                    *next == *old or
                    *next != *expected_half or
                    write->m_old_id == 0u or
                    write->m_new_id != write->m_old_id or
                    std::abs(static_cast<double>(write->m_new_k) - expected) > tolerance) {
                    probe.m_evidence += std::format(
                        "heat_write_mismatch stroke={} wave={} cell=({},{}) old_k={} new_k={} expected_k={}\n",
                        probe.m_stroke, record.m_wave, pos.m_x, pos.m_y, write->m_old_k, write->m_new_k, expected);
                    failTerrainSurface_(probe, "ordered heat write differs from rim-normalized Gaussian");
                    return false;
                }

                // Compare the signed increment of an actual wave write,
                // not an assumed grid index or a sum over repeated waves.
                heat_written[index] = true;
                heat_waves[index] = record.m_wave;
                heat_deltas[index] = static_cast<double>(write->m_new_k - write->m_old_k) *
                                     (action.m_kelvin < 0.0 ? -1.0 : 1.0);
                replay[index].m_temperature = write->m_new_k;
            }

            if (action.m_kind == ETerrainSurfaceAction::erode) {
                if (record.m_wave != last_wave) {
                    frozen = replay;
                    last_wave = record.m_wave;
                }

                u32 neighbours = 0u;
                for (i32 dy = -1; dy <= 1; ++dy) {
                    for (i32 dx = -1; dx <= 1; ++dx) {
                        if (dx != 0 or dy != 0) {
                            const auto neighbour = static_cast<std::size_t>(
                                static_cast<i64>(index) + dy * static_cast<i32>(edge) + dx);
                            neighbours += frozen[neighbour].m_element != 0u ? 1u : 0u;
                        }
                    }
                }

                const auto *const material = m_frame.m_driver->contentCatalog()->findMaterial(write->m_old_id);
                if (neighbours == 8u or
                    write->m_new_id != 0u or
                    not material or
                    not material->m_diggable.value_or(false)) {
                    failTerrainSurface_(probe, "erosion removed a frozen surrounded/unknown cell");
                    return false;
                }
            }

            replay[index].m_element = write->m_new_id;
        }

        if (action.m_kind == ETerrainSurfaceAction::chrome) {
            if (writes != 0u or m_frame.m_driver->terrainBrushObservation().m_held_stroke != 0u) {
                failTerrainSurface_(probe, "UI-origin drag created a terrain stroke");
                return false;
            }
        } else if (action.m_kind != ETerrainSurfaceAction::heat and
                   writes == 0u and
                   (action.m_text != "undiggable" or refusals == 0u)) {
            return false; // Wait for a released driver slice, never pass on input alone.
        }

        std::size_t changed = 0u;
        std::size_t undiggable = 0u, initially_surrounded = 0u;
        for (u32 y = 0u; y < edge; ++y) {
            for (u32 x = 0u; x < edge; ++x) {
                const sim::GlobalCellPos pos{probe.m_origin.m_x + x, probe.m_origin.m_y + y};
                const auto cell = m_frame.m_driver->grid().getCell(pos);
                if (not cell) {
                    failTerrainSurface_(probe, "surface grid read failed");
                    return false;
                }

                const auto before = probe.m_before[y * edge + x];
                const double distance = distance_squared(pos);
                const bool inside = distance <= action.m_radius * action.m_radius;
                const bool outside = not inside;
                changed += cell->m_element != before.m_element ? 1u : 0u;
                if ((outside or action.m_kind == ETerrainSurfaceAction::chrome) and
                    (cell->m_element != before.m_element or cell->m_temperature != before.m_temperature)) {
                    failTerrainSurface_(probe, "grid changed outside the stroke capsule");
                    return false;
                }

                if (action.m_kind == ETerrainSurfaceAction::paint and inside and cell->m_element != action.m_material) {
                    return false; // An admitted tail can still be draining.
                }

                if (action.m_kind == ETerrainSurfaceAction::erode and inside and before.m_element != 0u) {
                    const auto *const material = m_frame.m_driver->contentCatalog()->findMaterial(before.m_element);
                    if (material and not material->m_diggable.value_or(false)) {
                        ++undiggable;
                        if (cell->m_element != before.m_element or cell->m_temperature != before.m_temperature) {
                            failTerrainSurface_(probe, "erosion changed an undiggable cell");
                            return false;
                        }
                    }

                    bool surrounded = true;
                    for (i32 dy = -1; dy <= 1; ++dy) {
                        for (i32 dx = -1; dx <= 1; ++dx) {
                            const auto index = static_cast<std::size_t>(
                                (static_cast<i32>(y) + dy) * static_cast<i32>(edge) + static_cast<i32>(x) + dx);
                            surrounded = surrounded and probe.m_before[index].m_element != 0u;
                        }
                    }

                    initially_surrounded += surrounded ? 1u : 0u;
                }

                if (action.m_kind == ETerrainSurfaceAction::heat) {
                    const u32 index = y * edge + x;
                    const bool unchanged = cell->m_element == before.m_element and
                                           cell->m_temperature == before.m_temperature;
                    if (heat_refused[index]) {
                        ++heat_refused_cells;
                        if (heat_written[index] or not unchanged) {
                            failTerrainSurface_(probe, "refused heat cell was written or changed");
                            return false;
                        }
                    } else if (heat_written[index]) {
                        ++heat_written_cells;

                        const auto expected = lighting::packCell(
                            replay[index].m_element, static_cast<double>(replay[index].m_temperature));
                        const auto actual = lighting::packCell(
                            cell->m_element, static_cast<double>(cell->m_temperature));
                        if (not expected or not actual or *expected != *actual) {
                            failTerrainSurface_(probe, "published heat cell differs from ordered history writes");
                            return false;
                        }
                    } else if (inside) {
                        const auto previous = lighting::packCell(
                            before.m_element, static_cast<double>(before.m_temperature));
                        const auto expected = lighting::packCell(
                            before.m_element, static_cast<double>(heat_half_temperature(pos, before.m_temperature)));
                        if (not previous or not expected or *previous != *expected) {
                            if (mid_hold) {
                                return false; // A released slice can leave the wave partially visited.
                            }

                            failTerrainSurface_(probe, "heat cell has no write, refusal or binary16 no-op explanation");
                            return false;
                        }

                        ++heat_noop_cells;
                        heat_half_noop_cells += before.m_element != 0u ? 1u : 0u;
                        heat_vacuum_noop_cells += before.m_element == 0u ? 1u : 0u;
                        if (not unchanged) {
                            failTerrainSurface_(probe, "heat no-op cell changed");
                            return false;
                        }
                    } else if (not unchanged) {
                        failTerrainSurface_(probe, "heat changed an unwritten outside cell");
                        return false;
                    }
                }
            }
        }

        if (action.m_kind == ETerrainSurfaceAction::erode and
            ((action.m_text == "undiggable" and (undiggable == 0u or refusals == 0u)) or
                (action.m_text.empty() and initially_surrounded == 0u))) {
            failTerrainSurface_(probe, "erosion fixture did not exercise surrounded/undiggable protection");
            return false;
        }

        if (action.m_kind == ETerrainSurfaceAction::erode and action.m_text != "undiggable") {
            if ((not action.m_spawn_debris and
                    (births != 0u or m_frame.m_driver->particleCount() != probe.m_particle_count)) or
                (action.m_spawn_debris and
                    (births == 0u or m_frame.m_driver->particleCount() <= probe.m_particle_count))) {
                failTerrainSurface_(probe, "erosion debris setting disagrees with reserved and published particles");
                return false;
            }

            probe.m_evidence += std::format(
                "erode_debris spawn_debris={} writes={} births_reserved={} particle_count_before={} "
                "particle_count_after={} particle_epoch_before={} particle_epoch_after={}\n",
                action.m_spawn_debris, writes, births, probe.m_particle_count, m_frame.m_driver->particleCount(),
                probe.m_particle_epoch, m_frame.m_driver->particleEpoch());
        }

        if (action.m_kind == ETerrainSurfaceAction::heat) {
            constexpr std::size_t minimum_written_cells = 8u;
            const u64 writer_refusals = m_frame.m_driver->terrainBrushObservation().m_refused - probe.m_refused_before;
            probe.m_evidence += std::format(
                "heat_accounting stroke={} mid_hold={} written_cells={} refused_cells={} noop_cells={} "
                "half_float_noop_cells={} vacuum_noop_cells={} write_events={} refusal_events={} "
                "writer_refusals={} minimum_written_cells={}\n",
                probe.m_stroke, mid_hold, heat_written_cells, heat_refused_cells, heat_noop_cells, heat_half_noop_cells,
                heat_vacuum_noop_cells, writes, refusals, writer_refusals, minimum_written_cells);
            if (heat_written_cells < minimum_written_cells or (writer_refusals != 0u and heat_refused_cells == 0u)) {
                if (mid_hold) {
                    return false;
                }

                failTerrainSurface_(probe, "heat lacks a written cohort or fails to account for writer refusals");
                return false;
            }

            // Select real writes in increasing radial order. Exact rim
            // cells may be half-float no-ops and cannot be profile samples.
            std::vector<std::pair<double, u32>> profile{};
            for (u32 index = 0u; index < heat_written.size(); ++index) {
                if (heat_written[index]) {
                    const sim::GlobalCellPos pos{probe.m_origin.m_x + index % edge, probe.m_origin.m_y + index / edge};
                    profile.emplace_back(std::sqrt(distance_squared(pos)) / action.m_radius, index);
                }
            }

            std::ranges::sort(profile);

            for (std::size_t index = 1u; index < profile.size(); ++index) {
                const auto inner = profile[index - 1u].second, outer = profile[index].second;
                if (heat_deltas[inner] + 0.02 < heat_deltas[outer]) {
                    failTerrainSurface_(probe, "written heat cells are not monotonic from centre to rim");
                    return false;
                }
            }

            const auto centre = profile.front(), rim = profile.back();
            const auto middle = *std::ranges::min_element(
                profile, {}, [](const auto &sample) { return std::abs(sample.first - 0.5); });
            if (centre.first > 0.25 or std::abs(middle.first - 0.5) > 0.2 or rim.first < 0.85) {
                if (mid_hold) {
                    return false;
                }

                failTerrainSurface_(probe, "written heat cells do not cover centre, mid-radius and near-rim");
                return false;
            }

            const std::array samples{centre, middle, rim};
            std::array<double, 3u> deltas{};
            for (u32 index = 0u; index < samples.size(); ++index) {
                deltas[index] = heat_deltas[samples[index].second];
                probe.m_evidence += std::format(
                    "heat_profile_sample stroke={} wave={} sample={} written=true cell=({},{}) radius_fraction={} signed_delta={}K\n",
                    probe.m_stroke, heat_waves[samples[index].second], index,
                    probe.m_origin.m_x + samples[index].second % edge,
                    probe.m_origin.m_y + samples[index].second / edge, samples[index].first, deltas[index]);
            }

            const auto *const matter = m_frame.m_driver->matterState();
            if (m_frame.m_driver->lastCoverageRevision() != probe.m_coverage or
                births != 0u or
                (matter and matter->m_next_id != probe.m_next_particle)) {
                failTerrainSurface_(probe, "heat changed coverage or birthed a particle");
                return false;
            }

            if (not (deltas[0u] > deltas[1u] and deltas[1u] > deltas[2u] and deltas[2u] > 0.0)) {
                failTerrainSurface_(probe, "written heat centre/mid-radius/rim coverage or ordering failed");
                return false;
            }

            probe.m_evidence += std::format(
                "Gaussian written signed deltas centre={}K half-radius={}K near-rim={}K monotonic_tolerance=0.02K\n",
                deltas[0u], deltas[1u], deltas[2u]);
        }

        if (not mid_hold and action.m_kind != ETerrainSurfaceAction::chrome) {
            if (tail == 0u) {
                return false;
            }

            for (const auto &record: history.m_records.subspan(probe.m_history_begin)) {
                if (record.m_stroke == probe.m_stroke and
                    std::holds_alternative<colony::TerrainBrushWrite>(record.m_event) and
                    (record.m_segment > tail or record.m_wave >= wave_end)) {
                    failTerrainSurface_(probe, "release wrote beyond its admitted tail");
                    return false;
                }
            }

            if (action.m_kind == ETerrainSurfaceAction::paint and action.m_radius == 0.5) {
                probe.m_small_count = changed;
            }

            if (action.m_kind == ETerrainSurfaceAction::paint and
                action.m_radius == 8.0 and
                probe.m_small_count != 0u and
                changed <= probe.m_small_count) {
                failTerrainSurface_(probe, "radius 8 did not change more cells than radius 0.5 at the same point");
                return false;
            }
        }

        probe.m_evidence += std::format(
            "{} action={} stroke={} from=({},{}) to=({},{}) radius={} kelvin={} writes={} "
            "net_cells={} births={} refusals={} tail={} wave_end={} slices={} coverage={} "
            "frozen-surrounded={} undiggable-unchanged={}\n",
            mid_hold ? "mid-hold grid" : "released grid", static_cast<u32>(action.m_kind), probe.m_stroke,
            probe.m_from.m_x, probe.m_from.m_y, end.m_x, end.m_y, action.m_radius, action.m_kelvin, writes, changed,
            births, refusals, tail, wave_end, m_frame.m_driver->terrainBrushObservation().m_released_slices,
            m_frame.m_driver->lastCoverageRevision(), initially_surrounded, undiggable);
        return true;
    }

    void TerrainExercise::Turn::advanceTerrainSurfaceProbe_(TerrainSurfaceProbe &probe) {
        if (probe.m_complete or probe.m_failed or m_state.m_exercise_ui.m_frame <= probe.m_ui_frame) {
            return;
        }

        if (probe.m_actions.empty() and not prepareTerrainSurface_(probe)) {
            return;
        }

        if (probe.m_action == probe.m_actions.size()) {
            probe.m_complete = true;
            return;
        }

        const auto &action = probe.m_actions[probe.m_action];
        if (action.m_kind == ETerrainSurfaceAction::click or action.m_kind == ETerrainSurfaceAction::number) {
            if (advanceTerrainSurfaceWidget_(probe, action)) {
                ++probe.m_action;
                probe.m_phase = 0u;
                probe.m_ui_frame = m_state.m_exercise_ui.m_frame;
            }

            return;
        }

        const auto from = terrainSurfaceClient_(action.m_from);
        const auto to = terrainSurfaceClient_(action.m_to);
        if (not from or not to) {
            std::ignore = recordTerrainFixturePoint_(
                probe, "surface_from", static_cast<u32>(probe.m_action), action.m_from);
            std::ignore = recordTerrainFixturePoint_(
                probe, "surface_to", static_cast<u32>(probe.m_action), action.m_to);
            if (probe.m_phase <= 1u) {
                unavailableTerrainSurface_(
                    probe, "surface path is outside the world, live viewport or chrome before mouse-down");
            } else {
                failTerrainSurface_(
                    probe, "fixture_precondition_unmet=surface path is outside the world, live viewport or chrome");
            }
            return;
        }

        const bool chrome = action.m_kind == ETerrainSurfaceAction::chrome;
        const auto quantize = [](const colony::TerrainBrushPoint point) {
            // Authored centres are half-cell points, away from rounding
            // ties. Compare against the writer's 1/256-cell lattice.
            return colony::TerrainBrushPoint{
                std::nearbyint(point.m_x * 256.0) / 256.0, std::nearbyint(point.m_y * 256.0) / 256.0};
        };

        const auto queue = [&](const std::span<const ExerciseWindowInput> events) {
            if (queueTerrainSurface_(probe, events)) {
                ++probe.m_phase;
            }
        };
        switch (probe.m_phase) {
            case 0u: {
                const auto bounds = terrainFixtureRegion_(probe.m_fixture_origin);
                if (not bounds) {
                    unavailableTerrainSurface_(
                        probe, "surface 48x48 fixture no longer fits the live viewport outside chrome");
                    return;
                }

                recordTerrainFixtureRegion_(probe, "surface_stroke", probe.m_fixture_origin, *bounds);
                if (not recordTerrainFixturePoint_(
                        probe, "stroke_from", static_cast<u32>(probe.m_action), action.m_from) or
                    not recordTerrainFixturePoint_(probe, "stroke_to", static_cast<u32>(probe.m_action), action.m_to)) {
                    unavailableTerrainSurface_(probe, "surface stroke endpoints do not fit the live client viewport");
                    return;
                }

                // Capture a halo around this action, including the natural
                // undiggable fixture, without changing its authored path.
                probe.m_origin = {
                    static_cast<u32>(std::clamp<i64>(
                        static_cast<i64>(std::min(action.m_from.m_x, action.m_to.m_x)) - 16, 0,
                        m_frame.m_driver->grid().edge() - 48u)),
                    static_cast<u32>(std::clamp<i64>(
                        static_cast<i64>(std::min(action.m_from.m_y, action.m_to.m_y)) - 16, 0,
                        m_frame.m_driver->grid().edge() - 48u))};

                constexpr std::array names{"terrain_tool_add", "terrain_tool_delete", "terrain_tool_heat"};
                std::array<u32, 3u> ids{};
                u32 selected = 0u;
                for (u32 index = 0u; index < names.size(); ++index) {
                    const auto *const item = exerciseItem_(names[index]);
                    if (not item) {
                        failTerrainSurface_(probe, "per-tool terrain button absent");
                        return;
                    }

                    ids[index] = item->m_id;
                    selected += item->m_selected ? 1u : 0u;
                }

                if (selected != 1u or ids[0u] == ids[1u] or ids[0u] == ids[2u] or ids[1u] == ids[2u]) {
                    failTerrainSurface_(probe, "terrain buttons need distinct IDs and exactly one selection");
                    return;
                }

                if (action.m_kind == ETerrainSurfaceAction::erode) {
                    const auto *const debris = exerciseItem_("terrain_erode_debris");
                    if (not debris or
                        not debris->m_enabled or
                        debris->m_selected != action.m_spawn_debris or
                        m_frame.m_ui_state.m_terrain.m_spawn_debris != action.m_spawn_debris) {
                        failTerrainSurface_(probe, "erosion did not capture the expected native debris selection");
                        return;
                    }
                }

                probe.m_before.clear();
                for (u32 y = 0u; y < 48u; ++y) {
                    for (u32 x = 0u; x < 48u; ++x) {
                        const auto cell = m_frame.m_driver->grid().getCell(
                            {probe.m_origin.m_x + x, probe.m_origin.m_y + y});
                        if (not cell) {
                            failTerrainSurface_(probe, "could not capture pre-stroke cells");
                            return;
                        }

                        probe.m_before.push_back(*cell);
                    }
                }

                probe.m_history_begin = m_frame.m_driver->terrainBrushHistory().m_records.size();
                probe.m_slices = m_frame.m_driver->terrainBrushObservation().m_released_slices;
                probe.m_refused_before = m_frame.m_driver->terrainBrushObservation().m_refused;
                probe.m_coverage = m_frame.m_driver->lastCoverageRevision();
                probe.m_particle_count = m_frame.m_driver->particleCount();
                probe.m_particle_epoch = m_frame.m_driver->particleEpoch();
                const auto *const matter = m_frame.m_driver->matterState();
                probe.m_next_particle = matter ? matter->m_next_id : 0u;
                probe.m_stroke = 0u;
                probe.m_from = quantize(*pick_(*from));
                probe.m_to = quantize(*pick_(*to));
                probe.m_mid = probe.m_from;
                if (chrome) {
                    const auto *const item = exerciseItem_("terrain_tool_add");
                    const std::array events{
                        ExerciseWindowInput{ExercisePointerMove{(item->m_min + item->m_max) * 0.5f}}};
                    queue(events);
                } else {
                    probe.m_world_press = {};
                    probe.m_phase = 1u;
                    probe.m_ui_frame = m_state.m_exercise_ui.m_frame;
                }
                break;
            }
            case 1u: {
                if (chrome) {
                    const auto *const item = exerciseItem_("terrain_tool_add");
                    if (not item or m_state.m_exercise_ui.m_hovered != item->m_id) {
                        failTerrainSurface_(probe, "UI-origin ownership test did not hover the real Add button");
                        return;
                    }
                } else {
                    std::ignore = advanceTerrainWorldPress_(probe, *from, action.m_button, "surface");
                    if (probe.m_world_press.m_phase == EExerciseWorldPress::await_admission or
                        probe.m_world_press.m_phase == EExerciseWorldPress::admitted) {
                        probe.m_phase = 2u;
                    }
                    return;
                }

                const std::array events{ExerciseWindowInput{ExerciseMouseButton{true, action.m_button}}};
                queue(events);
                break;
            }
            case 2u: {
                if (not chrome) {
                    if (not advanceTerrainWorldPress_(probe, *from, action.m_button, "surface")) {
                        return;
                    }

                    probe.m_stroke = probe.m_world_press.m_stroke;
                }

                const float2 mid = (*from + *to) * 0.5f;
                const auto picked = pick_(mid);
                if (not picked or
                    not recordTerrainFixturePoint_(probe, "stroke_mid", static_cast<u32>(probe.m_action), *picked)) {
                    failTerrainSurface_(
                        probe, "fixture_precondition_unmet=surface midpoint is not visible in the live viewport");
                    return;
                }

                probe.m_mid = quantize(*picked);
                const std::array events{ExerciseWindowInput{ExercisePointerMove{chrome ? *to : mid}}};
                queue(events);
                break;
            }
            case 3u:
                if (not chrome and (m_frame.m_driver->terrainBrushObservation().m_released_slices <= probe.m_slices or
                                       m_frame.m_driver->terrainBrushObservation().m_held_stroke != probe.m_stroke)) {
                    return;
                }

                if (checkTerrainSurfaceStroke_(probe, action, true)) {
                    ++probe.m_phase;
                    probe.m_ui_frame = m_state.m_exercise_ui.m_frame;
                }
                break;
            case 4u: {
                // The last half of the drag is admitted in the SAME native
                // batch as mouse-up. It must drain after that release.
                const std::array<ExerciseWindowInput, 2u> events{
                    ExercisePointerMove{*to}, ExerciseMouseButton{false, action.m_button}};
                queue(events);
                break;
            }
            case 5u:
                if (m_frame.m_driver->terrainBrushObservation().m_held_stroke != 0u or
                    m_frame.m_driver->editPending()) {
                    return;
                }

                if (checkTerrainSurfaceStroke_(probe, action, false)) {
                    probe.m_settled_records = m_frame.m_driver->terrainBrushHistory().m_records.size();
                    probe.m_settled_frame = m_state.m_exercise_ui.m_frame;
                    probe.m_settled_updates = m_state.m_exercise_driver_updates;
                    ++probe.m_phase;
                }
                break;
            default:
                if (m_state.m_exercise_ui.m_frame < probe.m_settled_frame + 3u or
                    m_state.m_exercise_driver_updates <= probe.m_settled_updates) {
                    return;
                }

                for (const auto &record:
                    m_frame.m_driver->terrainBrushHistory().m_records.subspan(probe.m_settled_records)) {
                    if ((chrome or record.m_stroke == probe.m_stroke) and
                        std::holds_alternative<colony::TerrainBrushWrite>(record.m_event)) {
                        failTerrainSurface_(probe, "stroke wrote after release-tail drain");
                        return;
                    }
                }

                probe.m_evidence += std::format(
                    "quiescent stroke={} no-later-writes ui={}..{} driver_updates={}..{}\n", probe.m_stroke,
                    probe.m_settled_frame, m_state.m_exercise_ui.m_frame, probe.m_settled_updates,
                    m_state.m_exercise_driver_updates);
                ++probe.m_action;
                probe.m_phase = 0u;
                probe.m_ui_frame = m_state.m_exercise_ui.m_frame;
                break;
        }
    }

    // ------------------------------------------------------------------
    // single-run native terrain replay
    // ------------------------------------------------------------------

    void TerrainExercise::Turn::unavailableTerrainReplay_(TerrainReplayProbe &probe, const std::string_view reason) {
        probe.m_fixture_unavailable = true;
        probe.m_input.m_complete = true;
        m_state.m_exercise_action_message = std::string{reason};
        probe.m_input.m_evidence += std::format("fixture_precondition_unmet={}\n", reason);
    }

    bool TerrainExercise::Turn::prepareTerrainReplay_(TerrainReplayProbe &probe) {
        auto &input = probe.m_input;
        if (not m_frame.m_driver or
            not m_frame.m_driver_ready or
            not m_frame.m_world_frame_presented or
            not m_frame.m_available or
            m_frame.m_driver->editPending() or
            m_frame.m_driver->terrainBrushObservation().m_held_stroke != 0u) {
            return false;
        }

        input.m_evidence = "replay_mode=single_native_run; multi_cadence_identity_owner=GPU whole-state differential; "
                           "no live 30/60/120-Hz identity claim\n";
        const auto error = m_frame.m_driver->setTerrainBrushHistoryEnabled(true);
        if (error == std::errc::device_or_resource_busy) {
            return false;
        }

        if (error) {
            failTerrainSurface_(input, "could not enable replay writer history: " + error.message());
            return false;
        }

        if (m_frame.m_materials.empty()) {
            unavailableTerrainReplay_(probe, "no editable solid material for the native replay");
            return false;
        }

        const auto *const catalog = m_frame.m_driver->contentCatalog();
        const auto selected_choice = std::ranges::find_if(m_frame.m_materials, [this, catalog](const auto &choice) {
            const auto *const material = catalog ? catalog->findMaterial(choice.m_key) : nullptr;
            return material and terrainFixtureMaterialAllowed_(choice.m_key) and material->m_diggable.value_or(false);
        });
        if (selected_choice == m_frame.m_materials.end()) {
            unavailableTerrainReplay_(
                probe, "no diggable solid terrain material accepted by the writer, excluding the service lamp");
            return false;
        }

        const auto &choice = *selected_choice;
        const auto *const material = catalog ? catalog->findMaterial(choice.m_key) : nullptr;
        if (not material) {
            failTerrainSurface_(input, "replay toolbar material does not resolve in the presented catalog");
            return false;
        }

        input.m_evidence += std::format(
            "fixture_material key={} id={} representation=terrain phase=solid service_lamp=false "
            "diggable={} writer_valid=true\n",
            material->m_key, material->m_numeric_id, material->m_diggable.value_or(false));

        // Start from real client picks, then test only their neighbouring
        // native seams. No projected native point seeds this search.
        const u32 edge = m_frame.m_driver->grid().edge();
        const auto seeds = terrainFixtureSeeds_(input, "replay");
        if (seeds.empty()) {
            unavailableTerrainReplay_(probe, "no visible client sample has a usable production terrain pick");
            return false;
        }

        bool found = false;
        for (u32 seed = 0u; seed < seeds.size() and not found; ++seed) {
            const auto picked = seeds[seed];
            for (const bool horizontal: {false, true}) {
                if (found) {
                    break;
                }

                const u32 across_cell = static_cast<u32>(horizontal ? picked.m_y : picked.m_x);
                const i64 along_cell = static_cast<i64>(horizontal ? picked.m_x : picked.m_y);
                const u32 lower = across_cell / sim::kChunkEdge * sim::kChunkEdge;
                for (const u32 offset: {0u, sim::kChunkEdge}) {
                    if (found) {
                        break;
                    }

                    const u32 seam = lower + offset;
                    if (seam == 0u or seam >= edge) {
                        continue;
                    }

                    for (const i64 shift: {0, -8, 8}) {
                        if (found) {
                            break;
                        }

                        const i64 ordinate = along_cell - 4 + shift;
                        if (ordinate < 16 or ordinate + 16 >= edge) {
                            continue;
                        }

                        const auto point = [horizontal](const double across, const double along) {
                            return horizontal ? colony::TerrainBrushPoint{along, across}
                                              : colony::TerrainBrushPoint{across, along};
                        };
                        const std::array path{
                            point(seam - 4.5, ordinate + 0.5), point(seam + 4.5, ordinate + 0.5),
                            point(seam + 4.5, ordinate + 8.5), point(seam - 4.5, ordinate + 8.5)};
                        const sim::GlobalCellPos origin{
                            static_cast<u32>(std::min(path[0u].m_x, path[3u].m_x)) - 16u,
                            static_cast<u32>(std::min(path[0u].m_y, path[3u].m_y)) - 16u};
                        const auto bounds = terrainFixtureRegion_(origin);
                        if (not bounds) {
                            continue;
                        }

                        bool available = true;
                        for (const auto candidate: path) {
                            const auto client = terrainSurfaceClient_(candidate);
                            const auto cell = m_frame.m_driver->grid().getCell(
                                {static_cast<u32>(candidate.m_x), static_cast<u32>(candidate.m_y)});
                            const auto *const old = cell ? catalog->findMaterial(cell->m_element) : nullptr;
                            if (not client or
                                not cell or
                                cell->m_element == material->m_numeric_id or
                                (cell->m_element != 0u and (not old or not old->m_diggable.value_or(false)))) {
                                available = false;
                                break;
                            }
                        }

                        if (available) {
                            probe.m_path = path;
                            probe.m_seam = seam;
                            probe.m_horizontal = horizontal;
                            input.m_fixture_origin = origin;
                            input.m_evidence += std::format(
                                "fixture_seed_selected name=replay seed_index={} picked_native=({},{}) "
                                "seam_axis={} seam_cell={} origin=({},{})\n",
                                seed, picked.m_x, picked.m_y, horizontal ? "y" : "x", seam, origin.m_x, origin.m_y);
                            found = true;
                        }
                    }
                }
            }
        }

        if (not found) {
            unavailableTerrainReplay_(
                probe,
                "no 48x48 native seam fixture wholly inside the live viewport outside chrome with four editable path centres");
            return false;
        }

        const auto click = [&](std::string item) {
            TerrainSurfaceAction action{};
            action.m_item = std::move(item);
            action.m_kind = ETerrainSurfaceAction::click;
            input.m_actions.push_back(std::move(action));
        };
        click("terrain_rail");
        click("terrain_tool_heat");
        click("terrain_tool_add");
        click("terrain_material");
        click(std::format("terrain_material:{}", choice.m_key));
        click("terrain_mode");
        click("terrain_continuous");
        TerrainSurfaceAction radius{};
        radius.m_item = "terrain_radius";
        radius.m_text = "4";
        radius.m_kind = ETerrainSurfaceAction::number;
        input.m_actions.push_back(std::move(radius));

        probe.m_world = m_frame.m_driver->terrainBrushObservation().m_world;
        probe.m_material = material->m_numeric_id;
        probe.m_prepared = true;
        input.m_evidence += std::format(
            "fixture world={} seam_axis={} seam_cell={} chunk_edge={} material={}({}) "
            "radius_cells=4 cancel_radius_cells=32\n",
            probe.m_world, probe.m_horizontal ? "y" : "x", probe.m_seam, sim::kChunkEdge, choice.m_key,
            probe.m_material);
        const auto bounds = terrainFixtureRegion_(input.m_fixture_origin);
        if (not bounds) {
            unavailableTerrainReplay_(probe, "chosen 48x48 seam fixture is outside the live viewport or chrome");
            return false;
        }

        recordTerrainFixtureRegion_(input, "replay", input.m_fixture_origin, *bounds);
        for (u32 index = 0u; index < probe.m_path.size(); ++index) {
            if (not recordTerrainFixturePoint_(input, "replay_path", index, probe.m_path[index])) {
                unavailableTerrainReplay_(probe, "replay path is outside the world, live client viewport or chrome");
                return false;
            }
        }

        return true;
    }

    bool TerrainExercise::Turn::observeTerrainReplayHistory_(TerrainReplayProbe &probe, const bool include_cancel) {
        auto &input = probe.m_input;
        const auto history = m_frame.m_driver->terrainBrushHistory();
        if (history.m_dropped != 0u) {
            failTerrainSurface_(input, "replay history overflowed; ordered evidence is incomplete");
            return false;
        }

        u64 sequence = 0u, segment = 0u, wave = 0u;
        u64 cancel_tail = 0u, cancel_wave_end = 0u, cancel_segment = 0u, cancel_wave = 0u;
        std::size_t writes = 0u, left = 0u, right = 0u, births = 0u, refusals = 0u;
        std::size_t partial = 0u, discarded = 0u, cancel_writes = 0u;
        for (const auto &record: history.m_records.subspan(input.m_history_begin)) {
            if (record.m_stroke != input.m_stroke and
                (not include_cancel or record.m_stroke != probe.m_cancel_stroke)) {
                continue;
            }

            if (record.m_world != probe.m_world or record.m_released_sequence < sequence) {
                failTerrainSurface_(input, "replay history changed world or regressed its released sequence");
                return false;
            }

            sequence = record.m_released_sequence;
            if (const auto *const release = std::get_if<colony::TerrainBrushStrokeRelease>(&record.m_event)) {
                if (record.m_stroke == input.m_stroke) {
                    probe.m_tail = release->m_tail_segment;
                    probe.m_wave_end = release->m_wave_end;
                } else {
                    cancel_tail = release->m_tail_segment;
                    cancel_wave_end = release->m_wave_end;
                }
            }

            if (const auto *const release = std::get_if<colony::TerrainBrushWaveRelease>(&record.m_event)) {
                if (release->m_apply_begin > release->m_apply_end or
                    release->m_apply_end > release->m_width * release->m_height or
                    release->m_selected_through > release->m_width * release->m_height) {
                    failTerrainSurface_(input, "replay partial-wave release has an invalid cursor range");
                    return false;
                }

                partial += release->m_remainder == colony::ETerrainWaveRemainder::retained ? 1u : 0u;
                discarded += release->m_remainder == colony::ETerrainWaveRemainder::discarded ? 1u : 0u;
            }

            refusals += std::holds_alternative<colony::TerrainBrushCellRefusal>(record.m_event) or
                                std::holds_alternative<colony::TerrainBrushSegmentRefusal>(record.m_event)
                            ? 1u
                            : 0u;
            const auto *const write = std::get_if<colony::TerrainBrushWrite>(&record.m_event);
            if (not write) {
                continue;
            }

            births += write->m_birth_reserved ? 1u : 0u;
            if (record.m_stroke == probe.m_cancel_stroke) {
                if (record.m_segment == 0u or
                    record.m_segment < cancel_segment or
                    record.m_wave < cancel_wave or
                    write->m_new_id != 0u) {
                    failTerrainSurface_(input, "cancelled erosion writes are not in admitted segment/wave order");
                    return false;
                }

                cancel_segment = record.m_segment;
                cancel_wave = record.m_wave;
                ++cancel_writes;
                continue;
            }

            if (record.m_segment == 0u or
                record.m_segment < segment or
                record.m_wave < wave or
                write->m_new_id != probe.m_material) {
                failTerrainSurface_(input, "native replay write order or selected paint material is incorrect");
                return false;
            }

            segment = record.m_segment;
            wave = record.m_wave;
            ++writes;
            const u32 across = probe.m_horizontal ? write->m_cell.m_y : write->m_cell.m_x;
            left += across < probe.m_seam ? 1u : 0u;
            right += across >= probe.m_seam ? 1u : 0u;
        }

        if (writes == 0u or
            left == 0u or
            right == 0u or
            probe.m_tail == 0u or
            segment > probe.m_tail or
            wave >= probe.m_wave_end or
            (refusals == 0u and partial == 0u) or
            (include_cancel and cancel_tail == 0u)) {
            failTerrainSurface_(input, "replay is missing seam writes, pressure evidence or an admitted release tail");
            return false;
        }

        for (const auto &record: history.m_records.subspan(probe.m_cancel_begin)) {
            if (include_cancel and
                record.m_stroke == probe.m_cancel_stroke and
                std::holds_alternative<colony::TerrainBrushWrite>(record.m_event) and
                (record.m_segment > cancel_tail or record.m_wave >= cancel_wave_end)) {
                failTerrainSurface_(input, "cancelled stroke wrote beyond its admitted tail");
                return false;
            }
        }

        // Preserve each record in append order, with its native payload.
        for (std::size_t index = probe.m_logged_records; index < history.m_records.size(); ++index) {
            const auto &record = history.m_records[index];
            input.m_evidence += std::format(
                "history index={} world={} stroke={} wave={} segment={} released_sequence={} ", index, record.m_world,
                record.m_stroke, record.m_wave, record.m_segment, record.m_released_sequence);
            std::visit(
                [&](const auto &event) {
                    using T = std::remove_cvref_t<decltype(event)>;
                    if constexpr (std::is_same_v<T, colony::TerrainBrushWrite>) {
                        input.m_evidence += std::format(
                            "event=write cell=({},{}) old_id={} new_id={} birth_reserved={} old_k={} new_k={}\n",
                            event.m_cell.m_x, event.m_cell.m_y, event.m_old_id, event.m_new_id, event.m_birth_reserved,
                            event.m_old_k, event.m_new_k);
                    } else if constexpr (std::is_same_v<T, colony::TerrainBrushCellRefusal>) {
                        input.m_evidence += std::format(
                            "event=cell_refusal cell=({},{}) reason={}\n", event.m_cell.m_x, event.m_cell.m_y,
                            static_cast<int>(event.m_reason));
                    } else if constexpr (std::is_same_v<T, colony::TerrainBrushSegmentRefusal>) {
                        input.m_evidence += std::format(
                            "event=segment_refusal from=({},{}) to=({},{}) reason={}\n", event.m_from.m_x,
                            event.m_from.m_y, event.m_to.m_x, event.m_to.m_y, static_cast<int>(event.m_reason));
                    } else if constexpr (std::is_same_v<T, colony::TerrainBrushWaveRelease>) {
                        input.m_evidence += std::format(
                            "event=wave_release min=({},{}) width={} height={} apply_begin={} apply_end={} "
                            "selected_through={} remainder={} resumed={}\n",
                            event.m_min.m_x, event.m_min.m_y, event.m_width, event.m_height, event.m_apply_begin,
                            event.m_apply_end, event.m_selected_through, static_cast<u32>(event.m_remainder),
                            event.m_resumed);
                    } else {
                        input.m_evidence += std::format(
                            "event=stroke_release tail_segment={} wave_end={}\n", event.m_tail_segment,
                            event.m_wave_end);
                    }
                },
                record.m_event);
        }

        probe.m_logged_records = history.m_records.size();
        input.m_evidence += std::format(
            "history_summary writes={} seam_left_writes={} seam_right_writes={} births={} refusals={} "
            "partial_releases={} discarded_releases={} release_tail={} release_wave_end={} "
            "max_write_segment={} max_write_wave={} cancel_stroke={} cancel_writes={} cancel_tail={} "
            "cancel_wave_end={} cancel_max_write_segment={} cancel_max_write_wave={} dropped={} "
            "ordered=true no_write_beyond_tail=true\n",
            writes, left, right, births, refusals, partial, discarded, probe.m_tail, probe.m_wave_end, segment, wave,
            probe.m_cancel_stroke, cancel_writes, cancel_tail, cancel_wave_end, cancel_segment, cancel_wave,
            history.m_dropped);
        return true;
    }

    void TerrainExercise::Turn::advanceTerrainReplayProbe_(TerrainReplayProbe &probe) {
        auto &input = probe.m_input;
        if (input.m_complete or input.m_failed or m_state.m_exercise_ui.m_frame <= input.m_ui_frame) {
            return;
        }

        if (not probe.m_prepared and not prepareTerrainReplay_(probe)) {
            return;
        }

        if (m_frame.m_driver->terrainBrushObservation().m_world != probe.m_world) {
            failTerrainSurface_(input, "presented world changed during the native replay");
            return;
        }

        if (input.m_action < input.m_actions.size()) {
            if (advanceTerrainSurfaceWidget_(input, input.m_actions[input.m_action])) {
                ++input.m_action;
                input.m_phase = 0u;
                input.m_ui_frame = m_state.m_exercise_ui.m_frame;
            }

            return;
        }

        std::array<float2, 4u> clients;
        for (u32 index = 0u; index < clients.size(); ++index) {
            const auto client = terrainSurfaceClient_(probe.m_path[index]);
            if (not client) {
                std::ignore = recordTerrainFixturePoint_(input, "replay_path", index, probe.m_path[index]);
                if (probe.m_stage <= 1u) {
                    unavailableTerrainReplay_(
                        probe, "replay path is outside the world, live viewport or chrome before mouse-down");
                } else {
                    failTerrainSurface_(
                        input, "fixture_precondition_unmet=replay path is outside the world, live viewport or chrome");
                }
                return;
            }

            clients[index] = *client;
        }

        const auto queue = [&](const std::span<const ExerciseWindowInput> events) {
            if (queueTerrainSurface_(input, events)) {
                ++probe.m_stage;
            }
        };
        const auto quiet = [&] {
            return m_state.m_exercise_ui.m_frame >= input.m_settled_frame + 3u and
                   m_state.m_exercise_driver_updates > input.m_settled_updates;
        };
        const auto no_later_writes = [&](const u64 stroke) {
            for (const auto &record:
                m_frame.m_driver->terrainBrushHistory().m_records.subspan(input.m_settled_records)) {
                if (record.m_stroke == stroke and std::holds_alternative<colony::TerrainBrushWrite>(record.m_event)) {
                    failTerrainSurface_(input, "replay stroke wrote after its settled release/cancel");
                    return false;
                }
            }

            return true;
        };

        switch (probe.m_stage) {
            case 0u: {
                const auto bounds = terrainFixtureRegion_(input.m_fixture_origin);
                if (not bounds) {
                    unavailableTerrainReplay_(
                        probe, "replay 48x48 fixture no longer fits the live client viewport outside chrome");
                    return;
                }

                recordTerrainFixtureRegion_(input, "replay_start", input.m_fixture_origin, *bounds);
                for (u32 index = 0u; index < probe.m_path.size(); ++index) {
                    if (not recordTerrainFixturePoint_(input, "replay_start_path", index, probe.m_path[index])) {
                        unavailableTerrainReplay_(probe, "replay start point is outside the live client viewport");
                        return;
                    }
                }

                input.m_history_begin = m_frame.m_driver->terrainBrushHistory().m_records.size();
                probe.m_logged_records = input.m_history_begin;
                probe.m_before_slices = m_frame.m_driver->terrainBrushObservation().m_released_slices;
                input.m_world_press = {};
                ++probe.m_stage;
                input.m_ui_frame = m_state.m_exercise_ui.m_frame;
                break;
            }
            case 1u: {
                std::ignore = advanceTerrainWorldPress_(input, clients[0u], EExerciseMouseButton::left, "replay_paint");
                if (input.m_world_press.m_phase == EExerciseWorldPress::await_admission or
                    input.m_world_press.m_phase == EExerciseWorldPress::admitted) {
                    ++probe.m_stage;
                }
                break;
            }
            case 2u: {
                if (not advanceTerrainWorldPress_(input, clients[0u], EExerciseMouseButton::left, "replay_paint")) {
                    return;
                }

                input.m_stroke = input.m_world_press.m_stroke;
                const std::array<ExerciseWindowInput, 2u> events{
                    ExercisePointerMove{clients[1u]}, ExercisePointerMove{clients[2u]}};
                queue(events);
                break;
            }
            case 3u: {
                const auto observed = m_frame.m_driver->terrainBrushObservation();
                if (observed.m_held_stroke != input.m_stroke) {
                    failTerrainSurface_(input, "replay stroke closed before its stationary hold");
                    return;
                }

                if (observed.m_released_slices <= probe.m_before_slices) {
                    return;
                }

                std::size_t writes = 0u;
                for (const auto &record:
                    m_frame.m_driver->terrainBrushHistory().m_records.subspan(input.m_history_begin)) {
                    writes += record.m_stroke == input.m_stroke and
                                      std::holds_alternative<colony::TerrainBrushWrite>(record.m_event)
                                  ? 1u
                                  : 0u;
                }

                for (u32 index = 0u; index < 3u; ++index) {
                    const auto point = probe.m_path[index];
                    const auto cell = m_frame.m_driver->grid().getCell(
                        {static_cast<u32>(point.m_x), static_cast<u32>(point.m_y)});
                    if (not cell or cell->m_element != probe.m_material or writes == 0u) {
                        return;
                    }
                }

                probe.m_hold_frame = m_state.m_exercise_ui.m_frame;
                probe.m_hold_updates = m_state.m_exercise_driver_updates;
                input.m_evidence += std::format(
                    "mid_hold_progress=true stroke={} held_stroke={} writes={} released_slices={} "
                    "released_sequence={} ui={} driver_updates={} grid_centres_match_material=true mouse_up_sent=false\n",
                    input.m_stroke, observed.m_held_stroke, writes, observed.m_released_slices,
                    observed.m_released_sequence, probe.m_hold_frame, probe.m_hold_updates);
                ++probe.m_stage;
                break;
            }
            case 4u: {
                if (m_state.m_exercise_ui.m_frame < probe.m_hold_frame + 3u or
                    m_state.m_exercise_driver_updates <= probe.m_hold_updates) {
                    return;
                }

                if (m_frame.m_driver->terrainBrushObservation().m_held_stroke != input.m_stroke) {
                    failTerrainSurface_(input, "stationary hold lost its writer stroke before pressure");
                    return;
                }

                // More distinct bends than the bounded writer admits in
                // one dispatch. No driver update is interleaved into this batch.
                std::vector<ExerciseWindowInput> events{};
                events.emplace_back(ExercisePointerMove{clients[3u]});
                probe.m_pressure_samples = 256u;
                for (u32 index = 0u; index < probe.m_pressure_samples; ++index) {
                    events.emplace_back(ExercisePointerMove{clients[index % 2u == 0u ? 0u : 3u]});
                }

                input.m_evidence += std::format(
                    "stationary_hold ui_begin={} ui_end={} driver_updates_begin={} driver_updates_end={} "
                    "pressure_samples={} pressure_batch_bends={}\n",
                    probe.m_hold_frame, m_state.m_exercise_ui.m_frame, probe.m_hold_updates,
                    m_state.m_exercise_driver_updates, probe.m_pressure_samples, events.size());
                queue(events);
                break;
            }
            case 5u: {
                bool pressure_refused = false;
                for (const auto &record:
                    m_frame.m_driver->terrainBrushHistory().m_records.subspan(input.m_history_begin)) {
                    if (record.m_stroke != input.m_stroke) {
                        continue;
                    }

                    const auto *const refusal = std::get_if<colony::TerrainBrushSegmentRefusal>(&record.m_event);
                    pressure_refused = pressure_refused or
                                       (refusal and refusal->m_reason == std::errc::no_buffer_space);
                    if (const auto *const release = std::get_if<colony::TerrainBrushStrokeRelease>(&record.m_event)) {
                        probe.m_tail = release->m_tail_segment;
                        probe.m_wave_end = release->m_wave_end;
                    }
                }

                if (not pressure_refused or probe.m_tail == 0u) {
                    return;
                }

                probe.m_gap_begin = m_frame.m_driver->terrainBrushHistory().m_records.size();
                probe.m_gap_frame = m_state.m_exercise_ui.m_frame;
                probe.m_hold_updates = m_state.m_exercise_driver_updates;
                input.m_evidence += std::format(
                    "pressure_refused=true reason=no_buffer_space gap_begin_index={} gap_ui={} "
                    "admitted_tail={} wave_end={} queued_bends={} mouse_up_sent=false "
                    "release_tail_source=pressure_refusal_then_native_mouse_up\n",
                    probe.m_gap_begin, probe.m_gap_frame, probe.m_tail, probe.m_wave_end,
                    m_frame.m_driver->terrainBrushObservation().m_queued_bends);
                const std::array events{ExerciseWindowInput{ExercisePointerMove{clients[1u]}}};
                queue(events);
                break;
            }
            case 6u: {
                if (m_state.m_exercise_ui.m_frame < probe.m_gap_frame + 3u or
                    m_state.m_exercise_driver_updates <= probe.m_hold_updates) {
                    return;
                }

                for (const auto &record: m_frame.m_driver->terrainBrushHistory().m_records.subspan(probe.m_gap_begin)) {
                    if (record.m_stroke == input.m_stroke and
                        (record.m_segment > probe.m_tail or
                            std::holds_alternative<colony::TerrainBrushSegmentRefusal>(record.m_event))) {
                        failTerrainSurface_(input, "refused stroke bridged its queue-pressure input gap");
                        return;
                    }
                }

                input.m_evidence += std::format(
                    "gap_not_bridged=true gap_ui_begin={} gap_ui_end={} mouse_up_ui={}\n", probe.m_gap_frame,
                    m_state.m_exercise_ui.m_frame, m_state.m_exercise_ui.m_frame);
                const std::array events{ExerciseWindowInput{ExerciseMouseButton{false}}};
                queue(events);
                break;
            }
            case 7u:
                if (m_frame.m_driver->editPending() or
                    m_frame.m_driver->terrainBrushObservation().m_queued_bends != 0u or
                    m_frame.m_driver->terrainBrushObservation().m_held_stroke != 0u) {
                    return;
                }

                if (observeTerrainReplayHistory_(probe, false)) {
                    input.m_settled_records = m_frame.m_driver->terrainBrushHistory().m_records.size();
                    input.m_settled_frame = m_state.m_exercise_ui.m_frame;
                    input.m_settled_updates = m_state.m_exercise_driver_updates;
                    ++probe.m_stage;
                }
                break;
            case 8u: {
                if (not quiet() or not no_later_writes(input.m_stroke)) {
                    return;
                }

                TerrainSurfaceAction radius{};
                radius.m_item = "terrain_radius";
                radius.m_text = "32";
                radius.m_kind = ETerrainSurfaceAction::number;
                if (advanceTerrainSurfaceWidget_(input, radius)) {
                    input.m_phase = 0u;
                    input.m_evidence += std::format(
                        "release_tail_drained=true no_later_writes=true settled_ui={} observed_ui={} "
                        "settled_driver_updates={} observed_driver_updates={}\n",
                        input.m_settled_frame, m_state.m_exercise_ui.m_frame, input.m_settled_updates,
                        m_state.m_exercise_driver_updates);
                    ++probe.m_stage;
                }
                break;
            }
            case 9u: {
                probe.m_cancel_begin = m_frame.m_driver->terrainBrushHistory().m_records.size();
                input.m_world_press = {};
                ++probe.m_stage;
                input.m_ui_frame = m_state.m_exercise_ui.m_frame;
                break;
            }
            case 10u: {
                std::ignore = advanceTerrainWorldPress_(
                    input, clients[1u], EExerciseMouseButton::right, "replay_cancel");
                if (input.m_world_press.m_phase == EExerciseWorldPress::await_admission or
                    input.m_world_press.m_phase == EExerciseWorldPress::admitted) {
                    ++probe.m_stage;
                }
                break;
            }
            case 11u: {
                if (not advanceTerrainWorldPress_(input, clients[1u], EExerciseMouseButton::right, "replay_cancel")) {
                    return;
                }

                probe.m_cancel_stroke = input.m_world_press.m_stroke;
                if (probe.m_cancel_stroke <= input.m_stroke) {
                    failTerrainSurface_(input, "second replay stroke did not acquire a new writer identity");
                    return;
                }

                // Escape must cancel before the secondary mouse-up below.
                const std::array<ExerciseWindowInput, 3u> events{
                    ExercisePointerMove{clients[0u]}, ExercisePointerMove{clients[3u]},
                    ExerciseKey{EKeyboardKey::escape, true}};
                queue(events);
                break;
            }
            case 12u: {
                if (m_frame.m_held or
                    m_frame.m_stroke or
                    m_frame.m_driver->terrainBrushObservation().m_held_stroke != 0u) {
                    return;
                }

                input.m_evidence += std::format(
                    "cancel_confirmed_before_mouse_up=true cancel_stroke={} ui={} "
                    "gesture_held=false writer_held_stroke=0\n",
                    probe.m_cancel_stroke, m_state.m_exercise_ui.m_frame);
                const std::array<ExerciseWindowInput, 2u> events{
                    ExerciseKey{EKeyboardKey::escape, false}, ExerciseMouseButton{false, EExerciseMouseButton::right}};
                queue(events);
                break;
            }
            case 13u:
                if (m_frame.m_driver->editPending() or
                    m_frame.m_driver->terrainBrushObservation().m_queued_bends != 0u) {
                    return;
                }

                if (observeTerrainReplayHistory_(probe, true)) {
                    input.m_settled_records = m_frame.m_driver->terrainBrushHistory().m_records.size();
                    input.m_settled_frame = m_state.m_exercise_ui.m_frame;
                    input.m_settled_updates = m_state.m_exercise_driver_updates;
                    ++probe.m_stage;
                }
                break;
            default:
                if (not quiet() or not no_later_writes(input.m_stroke) or not no_later_writes(probe.m_cancel_stroke)) {
                    return;
                }

                input.m_evidence += std::format(
                    "cancel_settled=true no_later_writes=true settled_ui={} observed_ui={} "
                    "settled_driver_updates={} observed_driver_updates={} "
                    "multi_cadence_identity_owner=GPU whole-state differential\n",
                    input.m_settled_frame, m_state.m_exercise_ui.m_frame, input.m_settled_updates,
                    m_state.m_exercise_driver_updates);
                input.m_complete = true;
                break;
        }
    }

    std::string TerrainExercise::Turn::terrainWriterObservation_() const {
        if (not m_frame.m_driver) {
            return "writer_observation driver_available=false\n";
        }

        const auto writer = m_frame.m_driver->terrainBrushObservation();
        const bool surface = m_state.m_exercise_terrain_surface.has_value();
        const auto action = surface ? m_state.m_exercise_terrain_surface->m_action
                                    : m_state.m_exercise_terrain_replay->m_input.m_action;
        const auto phase = surface ? m_state.m_exercise_terrain_surface->m_phase
                                   : m_state.m_exercise_terrain_replay->m_stage;
        const auto &start = surface ? m_state.m_exercise_terrain_surface->m_world_press
                                    : m_state.m_exercise_terrain_replay->m_input.m_world_press;
        const auto ui = m_frame.m_mouse_capture;
        const bool captured = ui and *ui;
        const auto cursor_pick = pick_(m_frame.m_cursor);
        const bool press_observed = start.m_attempts != 0u and
                                    m_state.m_exercise_press_pick.m_serial > start.m_pick_before;
        return std::format(
            "writer_observation probe={} action={} phase={} ui={} driver_available=true world={} "
            "queued_bends={} refused_count={} last_refusal={} last_refusal_category={} last_refusal_message=\"{}\" "
            "held_stroke={} released_stroke={} released_sequence={} released_wave={} released_slices={} "
            "paused={} edit_pending={} erosion_frozen={} last_slice_visits={} last_slice_writes={} last_slice_owners={} "
            "ui_active={} ui_popup={} ui_primary_down={} ui_mouse_capture={} game_held={} "
            "world_press_phase={} world_press_attempts={} world_press_waits={} game_cursor=({},{}) "
            "game_cursor_pick_valid={} game_cursor_picked_native={} press_pick_observed={} "
            "press_pick_serial={} press_pick_valid={} press_picked_native={} actual_press_client=({},{}) "
            "actual_press_pick_ui={}\n",
            surface ? "surface" : "replay", action, phase, m_state.m_exercise_ui.m_frame, writer.m_world,
            writer.m_queued_bends, writer.m_refused, writer.m_last_refusal.value(),
            writer.m_last_refusal.category().name(), writer.m_last_refusal.message(), writer.m_held_stroke,
            writer.m_released_stroke, writer.m_released_sequence, writer.m_released_wave, writer.m_released_slices,
            m_frame.m_driver->paused(), m_frame.m_driver->editPending(), writer.m_erosion_frozen,
            writer.m_last_slice.m_visits, writer.m_last_slice.m_writes, writer.m_last_slice.m_owners,
            m_state.m_exercise_ui.m_active, m_state.m_exercise_ui.m_popup, m_state.m_exercise_ui.m_primary_down,
            captured, m_frame.m_held, static_cast<u32>(start.m_phase), start.m_attempts, start.m_waits,
            m_frame.m_cursor.x, m_frame.m_cursor.y, cursor_pick.has_value(),
            cursor_pick ? std::format("({},{})", cursor_pick->m_x, cursor_pick->m_y) : "null", press_observed,
            m_state.m_exercise_press_pick.m_serial,
            press_observed and m_state.m_exercise_press_pick.m_point.has_value(),
            not press_observed ? std::string{"unobserved"}
            : m_state.m_exercise_press_pick.m_point
                ? std::format(
                      "({},{})", m_state.m_exercise_press_pick.m_point->m_x, m_state.m_exercise_press_pick.m_point->m_y)
                : std::string{"null"},
            m_state.m_exercise_press_pick.m_client.x, m_state.m_exercise_press_pick.m_client.y,
            press_observed ? m_state.m_exercise_press_pick.m_ui_frame : 0u);
    }

}
