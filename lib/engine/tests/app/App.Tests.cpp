module engine.tests.app;

import engine.core;

namespace pP::tests {
    // ------------------------------------------------------------------
    // suite accessors
    // ------------------------------------------------------------------

    const UnitTest &devicesTests() noexcept;

    const UnitTest &playerTests() noexcept;

    const UnitTest &dispatchTests() noexcept;

    const UnitTest &snapshotTests() noexcept;

    const UnitTest &player_serviceTests() noexcept;

    const UnitTest &player_graphTests() noexcept;

    const UnitTest &shaderTests() noexcept;

    const UnitTest &viewportTests() noexcept;

    const UnitTest &render_viewTests() noexcept;

    const UnitTest &grid_passTests() noexcept;

    const UnitTest &post_processTests() noexcept;

    const UnitTest &reconstructionTests() noexcept;

    const UnitTest &pixel_readbackTests() noexcept;

    const UnitTest &surface_pixels_round_trip_through_pngTests() noexcept;

    const UnitTest &renderer_triangle_reinit_okTests() noexcept;

    const UnitTest &renderer_off_thread_fails_closedTests() noexcept;

    const UnitTest &imgui_live_shutdown_idempotentTests() noexcept;

    const UnitTest &imgui_live_same_object_reinitTests() noexcept;

    const UnitTest &app_init_rollback_on_window_create_failureTests() noexcept;

    const UnitTest &app_init_rollback_on_input_connect_failureTests() noexcept;

    const UnitTest &app_teardown_double_shutdown_no_refireTests() noexcept;

    const UnitTest &app_teardown_reports_subsystem_failure_but_completesTests() noexcept;

    const UnitTest &app_preserves_pre_registered_graphics_servicesTests() noexcept;

    const UnitTest &app_empty_request_exit_signals_exit_without_errorTests() noexcept;

    const UnitTest &app_error_request_exit_latches_causeTests() noexcept;

    const UnitTest &app_empty_request_exit_run_returns_successTests() noexcept;

    const UnitTest &app_error_request_exit_run_reports_causeTests() noexcept;

    const UnitTest &app_headless_lifecycle_is_idempotentTests() noexcept;

    const UnitTest &app_run_shutdowns_after_nonstandard_hook_exceptionTests() noexcept;

    const UnitTest &cameraTests() noexcept;

    const UnitTest &frame_stagesTests() noexcept;

    const UnitTest &displayTests() noexcept;

    const UnitTest &frame_fenceTests() noexcept;

    const UnitTest &render_laneTests() noexcept;

    const UnitTest &run_gateTests() noexcept;

    const UnitTest &sim_packetTests() noexcept;

    const UnitTest &quaternionTests() noexcept;

    const UnitTest &input_listenerTests() noexcept;

    const UnitTest &filtered_analogTests() noexcept;

    const UnitTest &window_inputTests() noexcept;

    const UnitTest &imgui_routingTests() noexcept;

    const UnitTest &imgui_dpiTests() noexcept;

    const UnitTest &performance_widgetTests() noexcept;

    const UnitTest &zerov_probeTests() noexcept;

    const UnitTest &matter_forkTests() noexcept;

    const UnitTest &matter_gpuTests() noexcept;

    const UnitTest &matter_adapterTests() noexcept;

    const UnitTest &matter_runtime_gpuTests() noexcept;

    const UnitTest &world_lighting_backendTests() noexcept;

    const UnitTest &world_lighting_codecTests() noexcept;
    const UnitTest &world_lighting_hrc_tagged_gateTests() noexcept;

    const UnitTest &world_lighting_projectionTests() noexcept;

    const UnitTest &world_lighting_scalarTests() noexcept;

    const UnitTest &world_lighting_scalar_diagnosticTests() noexcept;

    const UnitTest &world_lighting_scalar_extraTests() noexcept;

    const UnitTest &world_lighting_materialTests() noexcept;

    const UnitTest &world_lighting_material_cohortTests() noexcept;

    const UnitTest &world_lighting_material_cohort_fullTests() noexcept;

    const UnitTest &world_lighting_settlementTests() noexcept;
    const UnitTest &world_lighting_settlement_coreTests() noexcept;

    // ------------------------------------------------------------------
    // application suite
    // ------------------------------------------------------------------

    // Defined here rather than as an inline constexpr umbrella in App.Tests.cppm:
    // same MSVC C1001 shape as engine.tests.core. Same test set and order as before.
    extern const UnitTest app = UnitTest::Named("app") / [](UnitTest::IRun &_) -> void {
        _.recurse({
            devicesTests(),
            playerTests(),
            dispatchTests(),
            snapshotTests(),
            player_serviceTests(),
            player_graphTests(),
            shaderTests(),
            viewportTests(),
            render_viewTests(),
            grid_passTests(),
            post_processTests(),
            reconstructionTests(),
            pixel_readbackTests(),
            surface_pixels_round_trip_through_pngTests(),
            renderer_triangle_reinit_okTests(),
            renderer_off_thread_fails_closedTests(),
            imgui_live_shutdown_idempotentTests(),
            imgui_live_same_object_reinitTests(),
            app_init_rollback_on_window_create_failureTests(),
            app_init_rollback_on_input_connect_failureTests(),
            app_teardown_double_shutdown_no_refireTests(),
            app_teardown_reports_subsystem_failure_but_completesTests(),
            app_preserves_pre_registered_graphics_servicesTests(),
            app_empty_request_exit_signals_exit_without_errorTests(),
            app_error_request_exit_latches_causeTests(),
            app_empty_request_exit_run_returns_successTests(),
            app_error_request_exit_run_reports_causeTests(),
            app_headless_lifecycle_is_idempotentTests(),
            app_run_shutdowns_after_nonstandard_hook_exceptionTests(),
            cameraTests(),
            frame_stagesTests(),
            displayTests(),
            frame_fenceTests(),
            render_laneTests(),
            run_gateTests(),
            sim_packetTests(),
            quaternionTests(),
            input_listenerTests(),
            filtered_analogTests(),
            window_inputTests(),
            imgui_routingTests(),
            imgui_dpiTests(),
            performance_widgetTests(),
            zerov_probeTests(),
            matter_forkTests(),
            matter_gpuTests(),
            matter_adapterTests(),
            matter_runtime_gpuTests(),
            world_lighting_backendTests(),
            world_lighting_codecTests(),
            world_lighting_hrc_tagged_gateTests(),
            world_lighting_projectionTests(),
            world_lighting_scalarTests(),
            world_lighting_scalar_diagnosticTests(),
            world_lighting_scalar_extraTests(),
            world_lighting_materialTests(),
            world_lighting_material_cohortTests(),
            world_lighting_material_cohort_fullTests(),
            world_lighting_settlementTests(),
            world_lighting_settlement_coreTests(),
        });
    };
} // namespace pP::tests
