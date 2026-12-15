# Record the source revision this binary was configured from. Git is optional;
# an unavailable repository records an explicit unknown rather than a placeholder
# that looks like evidence.
execute_process(
    COMMAND git -C "${CMAKE_SOURCE_DIR}" rev-parse HEAD
    OUTPUT_VARIABLE PPR_GAME_SOURCE_IDENTITY
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET)
if(NOT PPR_GAME_SOURCE_IDENTITY)
    set(PPR_GAME_SOURCE_IDENTITY "unknown")
endif()

# Optional profiling-only Nsight Graphics SDK (Apache-2.0 headers). The
# profiling preset forwards PPR_NSIGHT_GRAPHICS_SDK_ROOT from the caller's
# environment; discovery is never a hard-coded installation path. When the
# root is absent the profiler adapter compiles as an explicit unavailable
# build: ordinary gameplay never initializes or calls a vendor SDK, and a
# requested Graphics capture fails instead of substituting another tool.
# Attribution and pin live in third_party/README.md.
set(PPR_NSIGHT_GRAPHICS_SDK_ROOT "" CACHE PATH
    "Nsight Graphics SDK root (the directory containing include/NGFX_GPUTrace_Vulkan.h)")
# The profiling presets forward the caller's discovered installation as a hint.
# A hint only seeds an empty cache, so a later configure without the environment
# variable neither clears nor silently re-resolves an explicit SDK root.
if(NOT PPR_NSIGHT_GRAPHICS_SDK_ROOT AND PPR_NSIGHT_GRAPHICS_SDK_HINT)
    set(PPR_NSIGHT_GRAPHICS_SDK_ROOT "${PPR_NSIGHT_GRAPHICS_SDK_HINT}" CACHE PATH
        "Nsight Graphics SDK root (the directory containing include/NGFX_GPUTrace_Vulkan.h)" FORCE)
endif()
set(PPR_HAS_NSIGHT_GRAPHICS_SDK OFF)
if(PPR_NSIGHT_GRAPHICS_SDK_ROOT AND
   EXISTS "${PPR_NSIGHT_GRAPHICS_SDK_ROOT}/include/NGFX_GPUTrace_Vulkan.h")
    set(PPR_HAS_NSIGHT_GRAPHICS_SDK ON)
endif()

# Define the executable target
add_executable(app.game main.cpp)
target_compile_definitions(app.game PRIVATE PPR_GAME_SOURCE_IDENTITY="${PPR_GAME_SOURCE_IDENTITY}")

target_sources(app.game
    PUBLIC
        FILE_SET CXX_MODULES FILES
            ui/Game.UI.cppm
            ui/Game.UI.Model.cppm
            Game.Application.cppm
            Game.SessionService.cppm
            Game.Presentation.cppm
            Game.SimulationController.cppm
            Game.WorldSession.cppm
            Game.Diagnostics.cppm
            Game.Tools.cppm
            Game.WorkshopDocuments.cppm
            Game.WorldAcceptance.cppm
            Game.DisplaySession.cppm
            Game.TerrainExercise.cppm
            Game.WorldgenWorkshop.cppm
            colony/Agents.cppm
            ui/AssetBrowserPanel.cppm
            colony/Buildings.cppm
            colony/Checkpoint.cppm
            colony/Colony.cppm
            colony/ColonyDriver.cppm
            colony/MatterRuntime.cppm
            ui/ColonyPanel.cppm
            colony/ColonySmoke.cppm
            colony/ColonyTranslator.cppm
            colony/Content.cppm
            colony/Content.Authoring.cppm
            colony/Tools.cppm
            colony/Metric.cppm
            colony/DigTool.cppm
            colony/Pathfinding.cppm
            colony/SimFramePacket.cppm
            colony/WorldGen.cppm
            colony/WorldGen.Preview.cppm
            ui/WorldGenPanel.cppm
            colony/WorldProgress.cppm
            colony/WorldJob.cppm
            Game.Config.cppm
            Game.Display.cppm
            Game.DisplayExercise.cppm
            Game.ProfileCapture.cppm
    PRIVATE
        ui/Game.UI.cpp
        ui/Game.UI.Model.cpp
        Game.Application.cpp
        Game.Presentation.cpp
        Game.SimulationController.cpp
        Game.WorldSession.cpp
        Game.Diagnostics.cpp
        Game.Tools.cpp
        Game.WorkshopDocuments.cpp
        Game.WorldAcceptance.cpp
        Game.DisplaySession.cpp
        Game.TerrainExercise.cpp
        Game.Automation.cpp
        Game.SessionService.cpp
        Game.WorldgenWorkshop.cpp
        colony/Agents.cpp
        ui/AssetBrowserPanel.cpp
        colony/Buildings.cpp
        colony/Checkpoint.cpp
        colony/Checkpoint.Codec.cpp
        colony/Checkpoint.Validation.cpp
        colony/Colony.cpp
        colony/ColonyDriver.cpp
        colony/ColonyDriver.Matter.cpp
        colony/MatterRuntime.cpp
        colony/ColonyDriver.Checkpoint.cpp
        colony/ColonyDriver.Edits.cpp
        ui/ColonyPanel.cpp
        colony/ColonySmoke.cpp
        colony/WorldGen.Capture.cpp
        colony/ColonyTranslator.cpp
        colony/Content.cpp
        colony/Content.Pack.cpp
        colony/Content.Descriptors.cpp
        colony/Content.Assembly.cpp
        colony/Content.Source.cpp
        colony/Content.Presentation.cpp
        colony/Content.Authoring.cpp
        colony/Tools.cpp
        colony/Metric.cpp
        colony/DigTool.cpp
        colony/Pathfinding.cpp
        colony/SimFramePacket.cpp
        colony/SimFramePacket.Diagnostics.cpp
        colony/WorldGen.cpp
        colony/WorldGen.Plan.cpp
        colony/WorldGen.LightingLab.cpp
        colony/WorldGen.Export.cpp
        colony/WorldGen.Preview.cpp
        colony/WorldGen.Preview.Export.cpp
        ui/WorldGenPanel.cpp
        colony/WorldJob.cpp
        Game.Config.cpp
        Game.Display.cpp
        Game.DisplayExercise.cpp
        Game.ProfileCapture.cpp
        Game.ProfileCapture.Nsight.cpp
    )

setup_ppr_project(app.game
  INTERNAL_PUBLIC_DEPS engine.core engine.asset engine.app engine.math engine.shader engine.rhi engine.sim engine.image
)

# Slice 4: driver-owned physics Scene + chunk colliders (explicit grant).
# PRIVATE shape mirrors engine.tests.sim; box2d stays behind engine.physics.
target_link_libraries(app.game PRIVATE engine.physics engine.matter)

# Profiling-only SDK adapter: the private Nsight adapter is the only translation
# unit that includes vendor headers; no vendor type crosses game-facing modules.
target_compile_definitions(app.game PRIVATE PPR_HAS_NSIGHT_GRAPHICS_SDK=$<BOOL:${PPR_HAS_NSIGHT_GRAPHICS_SDK}>)
if(PPR_HAS_NSIGHT_GRAPHICS_SDK)
    target_include_directories(app.game SYSTEM PRIVATE "${PPR_NSIGHT_GRAPHICS_SDK_ROOT}/include")
    target_link_libraries(app.game PRIVATE ${CMAKE_DL_LIBS})
endif()

# Always run on an explicit game build: data-only edits must reach deployment
# without requiring a C++ relink, including removal of deleted source assets.
add_custom_target(worldgen.assets
    COMMAND ${CMAKE_COMMAND}
        "-DSOURCE_ROOT=${CMAKE_SOURCE_DIR}/assets/worldgen"
        "-DBUILD_ROOT=${CMAKE_BINARY_DIR}"
        "-DDEPLOY_ROOT=$<TARGET_FILE_DIR:app.game>/worldgen"
        -P "${CMAKE_SOURCE_DIR}/cmake/StageWorldgen.cmake"
    COMMENT "Staging world-generation content"
)
add_dependencies(app.game worldgen.assets)

# The UI service always reads its pinned font set at startup, so `fonts` is
# a hard runtime requirement of app.game (not an optional content tree:
# a missing directory must fail staging loudly, never degrade silently).
set(game_asset_directories shaders textures fonts lighting)
if(EXISTS "${CMAKE_SOURCE_DIR}/assets/meshes")
    list(APPEND game_asset_directories meshes)
endif()
ppr_stage_assets(app.game ${game_asset_directories})

add_custom_target(run-app-game
    DEPENDS app.game
    COMMAND $<TARGET_FILE:app.game>
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:app.game>"
    COMMENT "Running app.game"
    USES_TERMINAL
)

# Game-owned invocation compatibility tests (Phase 2 gate): pure
# parse/resolve coverage for selectors/conflicts, legacy value forms,
# profiling triggers, startup booleans, configuration precedence, and help
# without configuration-file availability. Lives in the game build area so
# engine test tiers never depend upward on game modules.
if(NOT DEFINED BUILD_TESTING OR BUILD_TESTING)
    add_executable(game.tests Game.Tests.Main.cpp)
    target_compile_definitions(game.tests PRIVATE PPR_GAME_SOURCE_IDENTITY="${PPR_GAME_SOURCE_IDENTITY}")
    set_property(SOURCE colony/Content.Pack.Tests.cpp APPEND PROPERTY COMPILE_DEFINITIONS
        PPR_TEST_APP_GAME="$<TARGET_FILE:app.game>"
        PPR_TEST_CMAKE_COMMAND="${CMAKE_COMMAND}"
        PPR_TEST_WORLDGEN_VALIDATOR="${CMAKE_CURRENT_SOURCE_DIR}/colony/WorldGen.Validation.Tests.cmake")
    add_dependencies(game.tests app.game)

    target_sources(game.tests
        PUBLIC
            FILE_SET CXX_MODULES FILES
                ui/Game.UI.cppm
                ui/Game.UI.Model.cppm
                ui/ColonyPanel.cppm
                Game.Application.cppm
                Game.SessionService.cppm
                Game.Presentation.cppm
                Game.SimulationController.cppm
                Game.WorldSession.cppm
                Game.Diagnostics.cppm
                Game.Tools.cppm
                Game.WorkshopDocuments.cppm
                Game.WorldAcceptance.cppm
                Game.DisplaySession.cppm
                Game.TerrainExercise.cppm
                Game.WorldgenWorkshop.cppm
                Game.Config.cppm
                Game.Display.cppm
                Game.DisplayExercise.cppm
                Game.ProfileCapture.cppm
                Game.Tests.cppm
                colony/Content.cppm
                colony/Content.Authoring.cppm
                colony/Tools.cppm
                colony/Metric.cppm
                colony/Agents.cppm
                ui/AssetBrowserPanel.cppm
                colony/Buildings.cppm
                colony/Checkpoint.cppm
                colony/Colony.cppm
                colony/ColonyDriver.cppm
                colony/MatterRuntime.cppm
                colony/ColonyTranslator.cppm
                colony/DigTool.cppm
                colony/Pathfinding.cppm
                colony/WorldGen.cppm
                colony/WorldGen.Preview.cppm
                ui/WorldGenPanel.cppm
                colony/SimFramePacket.cppm
                colony/WorldProgress.cppm
                colony/WorldJob.cppm
        PRIVATE
            ui/Game.UI.cpp
            ui/Game.UI.Model.cpp
            ui/Game.UI.Tests.cpp
            ui/ColonyPanel.cpp
            Game.Config.cpp
            Game.Display.cpp
            Game.DisplayExercise.cpp
            Game.DisplayExercise.Tests.cpp
            Game.ProfileCapture.cpp
            Game.ProfileCapture.Nsight.cpp
            Game.ProfileCapture.Tests.cpp
            Game.WorldgenWorkshop.cpp
            Game.Tests.cpp
            Game.SessionService.cpp
            Game.Presentation.cpp
            Game.SimulationController.cpp
            Game.WorldSession.cpp
            Game.Diagnostics.cpp
            Game.Tools.cpp
            Game.WorkshopDocuments.cpp
            Game.WorldAcceptance.cpp
            Game.DisplaySession.cpp
            Game.TerrainExercise.cpp
            Game.SessionService.Tests.cpp
            Game.Config.Tests.cpp
            Game.Display.Tests.cpp
            colony/Content.cpp
            colony/Content.Pack.cpp
            colony/Content.Descriptors.cpp
            colony/Content.Assembly.cpp
            colony/Content.Source.cpp
            colony/Content.Presentation.cpp
            colony/Content.Authoring.cpp
            ui/AssetBrowserPanel.cpp
            ui/AssetBrowserPanel.Tests.cpp
            colony/Content.Tests.cpp
            colony/Content.Biomes.Tests.cpp
            colony/Content.Features.Tests.cpp
            colony/Content.Worlds.Tests.cpp
            colony/Content.Pack.Tests.cpp
            colony/Content.Source.Tests.cpp
            colony/Content.TestFixtures.cpp
            colony/Content.Descriptors.Tests.cpp
            colony/Checkpoint.Tests.cpp
            colony/Checkpoint.Gpu.Tests.cpp
            colony/Tools.cpp
            colony/Metric.cpp
            colony/Metric.Tests.cpp
            colony/Tools.Tests.cpp
            colony/Agents.cpp
            colony/Buildings.cpp
            colony/Checkpoint.cpp
            colony/Checkpoint.Codec.cpp
            colony/Checkpoint.Validation.cpp
            colony/Colony.cpp
            colony/ColonyDriver.cpp
            colony/ColonyDriver.Matter.cpp
            colony/MatterRuntime.cpp
            colony/ColonyDriver.Checkpoint.cpp
            colony/ColonyDriver.Edits.cpp
            colony/ColonyTranslator.cpp
            colony/DigTool.cpp
            colony/Pathfinding.cpp
            colony/WorldGen.cpp
            colony/Colony.AuthoredFixture.Tests.h
            colony/WorldGen.Plan.cpp
            colony/WorldGen.LightingLab.cpp
            colony/WorldGen.Export.cpp
            colony/WorldGen.Preview.cpp
            colony/WorldGen.Preview.Export.cpp
            colony/WorldGen.Preview.Tests.cpp
            colony/WorldGen.LightingLab.Tests.cpp
            ui/WorldGenPanel.cpp
            colony/SimFramePacket.cpp
            colony/SimFramePacket.Diagnostics.cpp
            colony/WorldJob.cpp
            colony/WorldJob.Tests.cpp
            colony/Movement.Tests.cpp
        )

    setup_ppr_project(game.tests
      INTERNAL_PUBLIC_DEPS engine.core engine.asset engine.app engine.math engine.sim engine.image engine.tests
    )
    target_link_libraries(game.tests PRIVATE engine.physics engine.matter)
    target_compile_definitions(
        game.tests PRIVATE PPR_HAS_NSIGHT_GRAPHICS_SDK=$<BOOL:${PPR_HAS_NSIGHT_GRAPHICS_SDK}>)
    if(PPR_HAS_NSIGHT_GRAPHICS_SDK)
        target_include_directories(game.tests SYSTEM PRIVATE "${PPR_NSIGHT_GRAPHICS_SDK_ROOT}/include")
        target_link_libraries(game.tests PRIVATE ${CMAKE_DL_LIBS})
    endif()
    add_dependencies(game.tests worldgen.assets)
    ppr_stage_assets(game.tests shaders lighting)

    target_include_directories(game.tests PRIVATE ${CMAKE_SOURCE_DIR}/lib/engine/tests/include)

    # MSVC module workaround for __tlregdtor C++ linkage issue with thread_local destructors in modules
    if(MSVC AND PPR_ENABLE_SANITIZER_ADDRESS)
        target_link_options(game.tests PRIVATE "/alternatename:?__tlregdtor@@YAHXZ=__tlregdtor")
    endif()

    # Shipped-content and checkpoint coverage measured 358 s for one complete
    # loop. The two worldgen preview replay/crop leaves dominate that budget
    # and own a separate entry; the remaining preview widget leaf stays here.
    ppr_add_test_entry(TARGET game.tests
        EXCLUDE "game/worldgen_preview/bounded_samples_replay_and_export_the_exact_visible_draft,game/worldgen_preview/whole_world_crops_preserve_production_formations_seams_and_matter,game/checkpoint_gpu,game/lighting_lab,game/checkpoint"
        LOOPS
        TIMEOUT 600
        LABELS unit game cpu
    )

    # The authored Lighting Lab prepares several production 1024 worlds from
    # the shipped pack; keep its heavier leaves in their own bounded entry.
    ppr_add_test_entry(TARGET game.tests
        NAME lighting_lab
        FILTER "game/lighting_lab/"
        LOOPS
        PROCESSORS 2
        TIMEOUT 300
        LABELS unit game cpu
    )

    # Gate contract: `matter_fast` is the repeated-use simulation gate
    # (transaction safety, transfer identities, scheduling, restore, inventory).
    # `matter_long` holds long-horizon stability and runs at phase-end/delivery.
    # Every retained simulation correctness entry belongs to one of the two;
    # moving an entry to `matter_long` does not weaken it.

    # Checkpoint CPU contracts are mandatory for the simulation gates; measured 11.8 s per loop (120 s ceiling).
    ppr_add_test_entry(TARGET game.tests
        NAME checkpoint_cpu
        FILTER "game/checkpoint/"
        LOOPS
        TIMEOUT 120
        LABELS unit game cpu matter_fast
    )

    # Each full-domain lifecycle witness has its own device lock and existing
    # 180-second ceiling; do not aggregate cold-owner submissions in the CPU shard.
    ppr_add_test_entry(TARGET game.tests
        NAME particle_tools_gpu
        FILTER "game/checkpoint_gpu/paused_particle_tools_preserve_prefix_ids_and_terrain_then_destroy_to_zero,game/checkpoint_gpu/terminal_detach_discards_queued_particle_tool,game/checkpoint_gpu/terminal_detach_releases_inflight_snapshot,game/checkpoint_gpu/particle_tool_initializes_material_families_and_preserves_restored_history"
        LOOPS
        RESOURCE_LOCK gpu
        TIMEOUT 180
        LABELS unit game gpu_device matter_fast
    )
    ppr_add_test_entry(TARGET game.tests
        NAME service_door_gpu
        FILTER "game/checkpoint_gpu/service_door_cancel_reused_matter_target_rejects_stale_outer_activation,game/checkpoint_gpu/released_terrain_matches_independent_showcase_replay"
        LOOPS
        RESOURCE_LOCK gpu
        TIMEOUT 180
        LABELS unit game gpu_device matter_fast
    )
    ppr_add_test_entry(TARGET game.tests
        NAME element_calibration_gpu
        FILTER "game/checkpoint_gpu/shipped_liquids_have_distinct_loaded_gpu_responses"
        LOOPS
        RESOURCE_LOCK gpu
        # Measured 150 s (Debug, exclusive) and 295 s under contention: this
        # liquid-comparison workload is evidence, not a per-change gate, so it
        # stays out of matter_fast and keeps a wide ceiling.
        TIMEOUT 400
        LABELS unit game gpu_device matter_long
    )
    ppr_add_test_entry(TARGET game.tests
        NAME matter_edit_gpu
        FILTER "game/checkpoint_gpu/attached_dig_preparation_retry_publishes_inventory_once_without_render_ack,game/checkpoint_gpu/resident_particle_rates_preserve_ticks_across_releases"
        LOOPS
        RESOURCE_LOCK gpu
        TIMEOUT 180
        LABELS unit game gpu_device matter_fast
    )
    ppr_add_test_entry(TARGET game.tests
        NAME terrain_brush_gpu
        FILTER "game/checkpoint_gpu/terrain_heat_and_cooling_use_gaussian_delta_without_coverage_or_births,game/checkpoint_gpu/terrain_paint_then_erode_removes_only_frozen_exposed_cells_inside_radius,game/checkpoint_gpu/terrain_erode_debris_toggle_preserves_removals_without_particle_mutation_when_off"
        LOOPS
        RESOURCE_LOCK gpu
        TIMEOUT 180
        LABELS unit game gpu_device matter_fast
    )
    ppr_add_test_entry(TARGET game.tests
        NAME matter_coverage_gpu
        FILTER "game/checkpoint_gpu/coverage_deferral_keeps_cohort_then_evolution_allows_a_later_tick_retry"
        LOOPS
        RESOURCE_LOCK gpu
        TIMEOUT 180
        LABELS unit game gpu_device matter_fast
    )
    ppr_add_test_entry(TARGET game.tests
        NAME matter_restore_gpu
        FILTER "game/checkpoint_gpu/identically_restored_attached_owners_preserve_columns_and_resume_the_same_tick"
        LOOPS
        RESOURCE_LOCK gpu
        TIMEOUT 180
        LABELS unit game gpu_device matter_fast
    )
    ppr_add_test_entry(TARGET game.tests
        NAME matter_schedule_restore_gpu
        FILTER "game/checkpoint_gpu/saved_schedule_controls_restored_ticks_after_append_and_replacement"
        LOOPS
        TIMEOUT 180
        RESOURCE_LOCK gpu
        LABELS unit game gpu_device matter_fast
    )

    ppr_add_test_entry(TARGET game.tests
        NAME matter_stall_gpu
        FILTER "game/checkpoint_gpu/terrain_position_rejection_freezes_matter_until_a_committed_mutation"
        LOOPS
        RESOURCE_LOCK gpu
        TIMEOUT 180
        LABELS unit game gpu_device matter_fast
    )

    # Task 5 publication liveness: the device-free contract leaves, and the dug
    # render fixture that produces the held-row evidence (retained rows drawn, no
    # re-pack, no solver buffer read). Both are otherwise unselected because the
    # aggregate `game.tests` entry excludes `game/checkpoint_gpu`.
    ppr_add_test_entry(TARGET game.tests
        NAME publication_hold_cpu
        FILTER "game/checkpoint_gpu/held_publication_carries_no_buffers_and_keeps_the_rest_of_the_payload,game/checkpoint_gpu/publication_hold_does_not_change_solver_or_presentation_storage"
        LOOPS
        TIMEOUT 120
        LABELS unit game cpu matter_fast
    )
    ppr_add_test_entry(TARGET game.tests
        NAME matter_publication_gpu
        FILTER "game/checkpoint_gpu/actual_dug_solids_render_falling_and_late_pile_without_close_contact_holes"
        LOOPS
        RESOURCE_LOCK gpu
        TIMEOUT 450
        LABELS unit game gpu_device matter_fast
    )

    ppr_add_test_entry(TARGET game.tests
        NAME matter_sand_gpu
        FILTER "game/checkpoint_gpu/dug_sand_sustains_sixty_runtime_ticks_on_shared_terrain"
        LOOPS
        RESOURCE_LOCK gpu
        TIMEOUT 180
        LABELS unit game gpu_device matter_fast
    )

    # Separate process budgets cover developer sanitizer startup for each
    # default-world regression without sharing the longer digging deadline.
    ppr_add_test_entry(TARGET game.tests
        NAME matter_pressure_gpu
        FILTER "game/checkpoint_gpu/frontier_seed_42_five_by_seven_dig_stays_stable_for_3700_ticks"
        LOOPS
        RESOURCE_LOCK gpu
        # Measured 2286.84 s under the K=5 new-world schedule; the former 900 s
        # ceiling timed out without any assertion failure. The 2750 s ceiling
        # keeps a 20% margin; assertions are unchanged.
        TIMEOUT 2750
        LABELS unit game gpu_device matter_long
    )
    ppr_add_test_entry(TARGET game.tests
        NAME matter_pressure_onset_gpu
        FILTER "game/checkpoint_gpu/frontier_seed_42_liquids_stay_stable_past_prior_explosion"
        LOOPS
        RESOURCE_LOCK gpu
        # Measured 304.84 s under the K=5 new-world schedule, past the former
        # 300 s ceiling; the 370 s ceiling keeps a 21% margin and assertions
        # are unchanged.
        TIMEOUT 370
        LABELS unit game gpu_device matter_long
    )

    # Heavy worldgen preview leaves: exact-visible-draft sample replay/export
    # and whole-world crop formation checks. The crop leaf parallelizes inside
    # the process (ParallelScheduler, up to eight workers); the entry itself
    # claims one CTest slot so its ~233 s hides behind the serialized device
    # chain instead of excluding every other entry for its whole duration.
    ppr_add_test_entry(TARGET game.tests
        NAME worldgen_preview
        FILTER "game/worldgen_preview/bounded_samples_replay_and_export_the_exact_visible_draft,game/worldgen_preview/whole_world_crops_preserve_production_formations_seams_and_matter"
        LOOPS
        PROCESSORS 1
        TIMEOUT 600
        LABELS unit game worldgen
    )

    ppr_add_test_entry(TARGET app.game
        NAME worldgen_frontier
        ARGS "--validate-worldgen;--worldgen-profile=frontier"
        TIMEOUT 300
        LABELS game worldgen cpu
    )

    ppr_add_test_entry(TARGET app.game
        NAME worldgen_hollows
        ARGS "--validate-worldgen;--worldgen-profile=hollows"
        TIMEOUT 300
        LABELS game worldgen cpu
    )

    foreach(profile IN ITEMS lighting_showcase lighting_lab)
        ppr_add_test_entry(TARGET app.game
            NAME worldgen_${profile}
            ARGS "--validate-worldgen;--worldgen-profile=${profile}"
            TIMEOUT 300
            LABELS game worldgen cpu
        )
    endforeach()

endif()
