cmake_minimum_required(VERSION 4.4 FATAL_ERROR)

include(cmake/PreventInSourceBuilds.cmake)

# Enable C++23 module standard library support BEFORE project()
# This is required for CMake to properly handle FILE_SET CXX_MODULES
if(CMAKE_VERSION VERSION_LESS "4.3.0")
    # https://github.com/Kitware/CMake/blob/v4.2.4/Help/dev/experimental.rst
    set(CMAKE_EXPERIMENTAL_CXX_IMPORT_STD "d0edc3af-4c50-42ea-a356-e2862fe7a444")
elseif(CMAKE_VERSION VERSION_LESS "4.4.0")
    # https://github.com/Kitware/CMake/blob/v4.3.2/Help/dev/experimental.rst
    set(CMAKE_EXPERIMENTAL_CXX_IMPORT_STD "451f2fe2-a8a2-47c3-bc32-94786d8fc91b")
else()
    # https://github.com/Kitware/CMake/blob/v4.4.0/Help/dev/experimental.rst
    set(CMAKE_EXPERIMENTAL_CXX_IMPORT_STD "f35a9ac6-8463-4d38-8eec-5d6008153e7d")
endif()

# Build database export (used by editors and static analysis tools)
if(CMAKE_VERSION VERSION_LESS "4.4.0")
    set(CMAKE_EXPERIMENTAL_EXPORT_BUILD_DATABASE "73194a1d-c0b5-41b9-9190-a4512925e192")
else()
    set(CMAKE_EXPERIMENTAL_EXPORT_BUILD_DATABASE "70ef007e-b743-492d-9407-e35eeac03a40")
endif()
# Unchanged across 4.2–4.4
# set(CMAKE_EXPERIMENTAL_EXPORT_PACKAGE_DEPENDENCIES "1942b4fa-b2c5-4546-9385-83f254070067")
# Replaces CMAKE_EXPERIMENTAL_EXPORT_PACKAGE_INFO (removed in 4.3)
# set(CMAKE_EXPERIMENTAL_MAPPED_PACKAGE_INFO "ababa1b5-7099-495f-a9cd-e22d38f274f2")

# Set defaults for standard
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES ON)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# set(CMAKE_EXPORT_BUILD_DATABASE ON)

# Directory for pP/Macros.h - available to module scanning and all targets
set(CMAKE_CXX_STANDARD_INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/include")

if(PPR_REQUIRE_MSVC_TOOLCHAIN)
    include(cmake/MSVCToolchain.cmake)
endif()

# Select the supported default toolchain before the vcpkg toolchain is included,
# so a configuration without an explicit compiler (e.g. an IDE profile) still
# gets Clang and the matching libc++ triplet.
include(cmake/CompilerSelection.cmake)

# Preselect CMAKE_CXX_STDLIB_MODULES_JSON before project() so CMake's own probe
# cannot record GCC's libstdc++ manifest for this libc++ build (GCC 16 ships one).
include(cmake/LibcxxModulesManifest.cmake)

include(cmake/VCPkg.cmake)

project(
        PPR
        VERSION 0.1.0
        DESCRIPTION "C++ Video Game with Slang, GLFW, and C++20 Modules"
        LANGUAGES CXX C)

#include(CTest)
enable_testing()

# Define sanitizer and static analyzer options
option(PPR_ENABLE_DEVELOPER_MODE "Enable developer mode with warning-as-errors and sanitizers" FALSE)
option(PPR_ENABLE_COVERAGE "Enable coverage reporting for gcc/clang" FALSE)
option(PPR_ENABLE_SANITIZER_ADDRESS "Enable address sanitizer" FALSE)
option(PPR_ENABLE_SANITIZER_LEAK "Enable leak sanitizer" FALSE)
option(PPR_ENABLE_SANITIZER_UNDEFINED "Enable undefined behavior sanitizer" FALSE)
option(PPR_ENABLE_SANITIZER_THREAD "Enable thread sanitizer" FALSE)
option(PPR_ENABLE_SANITIZER_MEMORY "Enable memory sanitizer" FALSE)
option(PPR_ENABLE_UNITY_BUILD "Enable unity build for faster builds" FALSE)
option(PPR_ENABLE_CLANG_TIDY "Enable clang-tidy" FALSE)
option(PPR_ENABLE_CPPCHECK "Enable cppcheck" FALSE)
option(PPR_WARNINGS_AS_ERRORS "Treat warnings as errors" FALSE)
option(PPR_EDIT_AND_CONTINUE "Enable Edit & Continue (Debug, /ZI). VS generator cannot be used with import std." FALSE)
option(PPR_ENABLE_PROFILING "Enable profiling markers (PIX events on Windows via USE_PIX; Release-genexed only, inert in Debug — cmake/compiler/MSVC.cmake:93-95)" FALSE)
option(PPR_IMGUI_FREETYPE "M4 evaluation only: build the vendored ImGui FreeType rasterizer into imgui.base instead of stb_truetype. Requires the vcpkg manifest feature 'imgui-freetype' (preset msvc-dev-freetype). Never enabled by a default preset." FALSE)
option(PPR_BUILD_TEXTURE_FORGE_ENCODER "Build the offline texture-forge encoder" OFF)
set(PPR_LOGGING_LEVEL "WARNING" CACHE STRING "Minimum log severity compiled in (OFF, DEBUG, VERBOSE, INFO, EMPHASIS, WARNING, ERROR, FATAL)")
set_property(CACHE PPR_LOGGING_LEVEL PROPERTY STRINGS OFF DEBUG VERBOSE INFO EMPHASIS WARNING ERROR FATAL)

# Logging threshold (compiler-independent): translate the PPR_LOGGING_LEVEL
# string option into the numeric PPR_LOG_LEVEL_THRESHOLD compile definition
# consumed by include/pP/Macros.h. Severity order matches pP::Log::ELevel
# (debug=0, verbose=1, info=2, emphasis=3, warning=4, error=5, fatal=6);
# OFF (7) compiles out every PPR_LOG. Directory-scoped definition placed here
# (before any add_subdirectory/targets) so every toolchain — MSVC, Clang,
# GCC — validates the value and agrees. Ship default: WARNING.
if(PPR_LOGGING_LEVEL STREQUAL "OFF")
    set(_ppr_log_level_threshold 7)
elseif(PPR_LOGGING_LEVEL STREQUAL "DEBUG")
    set(_ppr_log_level_threshold 0)
elseif(PPR_LOGGING_LEVEL STREQUAL "VERBOSE")
    set(_ppr_log_level_threshold 1)
elseif(PPR_LOGGING_LEVEL STREQUAL "INFO")
    set(_ppr_log_level_threshold 2)
elseif(PPR_LOGGING_LEVEL STREQUAL "EMPHASIS")
    set(_ppr_log_level_threshold 3)
elseif(PPR_LOGGING_LEVEL STREQUAL "WARNING")
    set(_ppr_log_level_threshold 4)
elseif(PPR_LOGGING_LEVEL STREQUAL "ERROR")
    set(_ppr_log_level_threshold 5)
elseif(PPR_LOGGING_LEVEL STREQUAL "FATAL")
    set(_ppr_log_level_threshold 6)
else()
    message(FATAL_ERROR "Unknown PPR_LOGGING_LEVEL='${PPR_LOGGING_LEVEL}' "
            "(expected OFF, DEBUG, VERBOSE, INFO, EMPHASIS, WARNING, ERROR, FATAL).")
endif()
add_compile_definitions(PPR_LOG_LEVEL_THRESHOLD=${_ppr_log_level_threshold})
unset(_ppr_log_level_threshold)

if(PPR_ENABLE_DEVELOPER_MODE)
    message(STATUS "Enable developer mode with config=${CMAKE_BUILD_TYPE}")
    set(ENABLE_CACHE TRUE) # ccache for non-module TUs (external deps, .cpp impl files)
    set(PPR_ENABLE_SANITIZER_ADDRESS TRUE)
    set(PPR_ENABLE_SANITIZER_UNDEFINED TRUE)
    #set(PPR_ENABLE_CLANG_TIDY TRUE) # clang-tidy is not working with modules yet, so we need to disable it for now
    set(PPR_ENABLE_CPPCHECK TRUE)
    set(PPR_WARNINGS_AS_ERRORS TRUE)
endif()

# ---------------------------------------------------------------------------
# Configuration validation: reject incompatible PPR_ENABLE_* combinations.
# Presets are authored to be valid; these guards catch manual misconfiguration
# (e.g. toggling several flags by hand without a preset).
# ---------------------------------------------------------------------------
if(PPR_EDIT_AND_CONTINUE)
    if(NOT CMAKE_GENERATOR STREQUAL "Ninja" OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        message(FATAL_ERROR "PPR_EDIT_AND_CONTINUE requires the Ninja generator and MSVC compiler "
                "(VS Edit & Continue is an MSVC feature; import std requires Ninja).")
    endif()
    if(PPR_ENABLE_SANITIZER_ADDRESS)
        message(FATAL_ERROR "PPR_EDIT_AND_CONTINUE is incompatible with PPR_ENABLE_SANITIZER_ADDRESS "
                "(ASan disables Edit & Continue).")
    endif()
    if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
        message(FATAL_ERROR "PPR_EDIT_AND_CONTINUE requires CMAKE_BUILD_TYPE=Debug "
                "(Edit & Continue needs non-optimized code). Current: '${CMAKE_BUILD_TYPE}'.")
    endif()
    # Branch condition note: guards key off PPR_EDIT_AND_CONTINUE (preset-scoped),
    # not merely CMAKE_BUILD_TYPE==Debug, so msvc-dev Debug stays on /Z7 while
    # only msvc-live gets /ZI + the EnC link contract. Per-target PDBs come from
    # /DEBUG:FULL above; link is amd64 link.exe (EnC requires a native 64-bit
    # link; 32-bit mspdbserv hosting is unsupported for large PDBs).
    # LNK4075 guard: manually forced incremental-off or REF/ICF opts break EnC.
    foreach(_ppr_enc_link_var IN ITEMS CMAKE_EXE_LINKER_FLAGS CMAKE_EXE_LINKER_FLAGS_DEBUG CMAKE_SHARED_LINKER_FLAGS CMAKE_SHARED_LINKER_FLAGS_DEBUG CMAKE_MODULE_LINKER_FLAGS CMAKE_MODULE_LINKER_FLAGS_DEBUG CMAKE_STATIC_LINKER_FLAGS CMAKE_STATIC_LINKER_FLAGS_DEBUG)
        if(DEFINED ${_ppr_enc_link_var})
            string(TOUPPER "${${_ppr_enc_link_var}}" _ppr_enc_link_upper)
            if(_ppr_enc_link_upper MATCHES "/INCREMENTAL:NO")
                message(FATAL_ERROR "PPR_EDIT_AND_CONTINUE forbids /INCREMENTAL:NO in ${_ppr_enc_link_var} "
                        "(EnC requires /INCREMENTAL; LNK4075).")
            endif()
            if(_ppr_enc_link_upper MATCHES "/OPT:(REF|ICF)")
                message(FATAL_ERROR "PPR_EDIT_AND_CONTINUE forbids /OPT:REF|ICF in ${_ppr_enc_link_var} "
                        "(EnC requires /OPT:NOREF,NOICF).")
            endif()
            if(_ppr_enc_link_upper MATCHES "/DEBUG:FASTLINK")
                message(FATAL_ERROR "PPR_EDIT_AND_CONTINUE forbids /DEBUG:FASTLINK in ${_ppr_enc_link_var} "
                        "(EnC requires /DEBUG:FULL).")
            endif()
            if(_ppr_enc_link_upper MATCHES "/LTCG")
                if(NOT _ppr_enc_link_upper MATCHES "/LTCG:OFF")
                    message(FATAL_ERROR "PPR_EDIT_AND_CONTINUE forbids /LTCG in ${_ppr_enc_link_var} "
                            "(EnC requires /LTCG:OFF).")
                endif()
            endif()
        endif()
    endforeach()
    unset(_ppr_enc_link_var)
    unset(_ppr_enc_link_upper)
endif()

# Sanitizer mutual exclusions (cannot be combined on any toolchain).
if(PPR_ENABLE_SANITIZER_THREAD AND (PPR_ENABLE_SANITIZER_ADDRESS OR PPR_ENABLE_SANITIZER_LEAK))
    message(FATAL_ERROR "PPR_ENABLE_SANITIZER_THREAD conflicts with Address/Leak sanitizers.")
endif()
if(PPR_ENABLE_SANITIZER_MEMORY AND (PPR_ENABLE_SANITIZER_ADDRESS OR PPR_ENABLE_SANITIZER_THREAD OR PPR_ENABLE_SANITIZER_LEAK))
    message(FATAL_ERROR "PPR_ENABLE_SANITIZER_MEMORY conflicts with Address/Thread/Leak sanitizers.")
endif()

# Include helper modules
list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")

include(HAL)
include(Compilers)
include(RuntimeDlls)
include(Assets)
include(Tests)
include(Sanitizers)
include(StaticAnalyzers)
include(Cache)
include(Dependencies)

# Enable global static analyzers if requested
if(PPR_ENABLE_CPPCHECK)
    enable_cppcheck(${PPR_WARNINGS_AS_ERRORS} "")
endif()

# Add sourced directories
add_subdirectory(lib)
if(PPR_BUILD_TEXTURE_FORGE_ENCODER)
    add_subdirectory(tools/texture-forge/encode)
endif()
add_subdirectory(game)
