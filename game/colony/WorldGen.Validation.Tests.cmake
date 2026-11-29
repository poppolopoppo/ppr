# Exercise the real CLI and capture both streams, including the source diagnostic.
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env --unset=DISPLAY --unset=WAYLAND_DISPLAY
        "${APP_GAME}" --validate-worldgen "--worldgen-root=${PACK_ROOT}" "--worldgen-profile=${PROFILE}"
        --map-size=1024
    RESULT_VARIABLE status
    OUTPUT_VARIABLE output
    ERROR_VARIABLE diagnostics
    TIMEOUT 45)

if(NOT "${status}" STREQUAL "${EXPECTED_EXIT}")
    message(FATAL_ERROR "Worldgen validator returned ${status}; expected ${EXPECTED_EXIT}.\n${output}\n${diagnostics}")
endif()

if(EXPECTED_EXIT STREQUAL "1")
    string(REPLACE "\\" "/" diagnostic_paths "${diagnostics}")
    if(NOT diagnostic_paths MATCHES ": source: Cannot inspect DDS texture[^\n]*/images/color[.]dds")
        message(FATAL_ERROR "Truncated texture did not produce a source diagnostic.\n${diagnostics}")
    endif()
    message(STATUS "Headless validation rejected the truncated DDS with a source diagnostic")
elseif(NOT output MATCHES "prepared 2 textures")
    message(FATAL_ERROR "Headless validation did not prepare both selected textures.\n${output}\n${diagnostics}")
else()
    message(STATUS "${output}")
endif()
