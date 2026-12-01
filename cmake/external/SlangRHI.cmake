# Slang-RHI - Shader language and rendering hardware abstraction
# Provides a unified graphics API abstraction layer with support for multiple graphics backends
# NOTE: This package includes Slang transitively via SLANG_RHI_FETCH_SLANG option

# Verified pin: d47abb1e is the prefix of d47abb1ef901bd6f39297974b7f78541dc3b72fe
# (2026-11-30). The Vulkan and D3D12 sources consumed by the local patch recipes
# were reviewed at this revision and their normalized SHA-256 re-recorded in the
# PatchSlangRhi*.cmake files.
#
# Slang is fetched at v2026.23 through a PPR-supplied digest: upstream only sets
# SLANG_RHI_SLANG_URL_HASH when the requested version equals its own
# SLANG_HASH_VERSION (2026.22), so requesting a newer release would otherwise
# download the shader compiler without any hash check.

# Digest for the exact archive Slang-RHI selects for this host. Upstream picks by
# target compiler architecture, not CMAKE_SYSTEM_PROCESSOR, so mirror that choice.
function(_ppr_slang_release_sha256 out)
    if(CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
        set(_ppr_slang_asset "wasm-libs.zip")
    else()
        if(MSVC)
            if(MSVC_C_ARCHITECTURE_ID STREQUAL "x64")
                set(_ppr_slang_arch "x86_64")
            elseif(MSVC_C_ARCHITECTURE_ID STREQUAL "ARM64")
                set(_ppr_slang_arch "aarch64")
            else()
                message(FATAL_ERROR "Unsupported MSVC target architecture for fetched Slang binaries: '${MSVC_C_ARCHITECTURE_ID}'")
            endif()
        else()
            execute_process(
                COMMAND "${CMAKE_C_COMPILER}" -dumpmachine
                OUTPUT_VARIABLE _ppr_slang_triple
                OUTPUT_STRIP_TRAILING_WHITESPACE
                ERROR_QUIET
                RESULT_VARIABLE _ppr_slang_triple_status
            )
            if(NOT _ppr_slang_triple_status EQUAL 0 OR _ppr_slang_triple STREQUAL "")
                message(FATAL_ERROR "Could not determine the target architecture for fetched Slang binaries")
            endif()
            string(REGEX REPLACE "-.*$" "" _ppr_slang_arch "${_ppr_slang_triple}")
            if(_ppr_slang_arch STREQUAL "arm64")
                set(_ppr_slang_arch "aarch64")
            endif()
            unset(_ppr_slang_triple)
        endif()

        if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
            set(_ppr_slang_asset "windows-${_ppr_slang_arch}.zip")
        elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            set(_ppr_slang_asset "linux-${_ppr_slang_arch}.tar.gz")
        elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
            set(_ppr_slang_asset "macos-${_ppr_slang_arch}.zip")
        else()
            message(FATAL_ERROR "Unsupported platform for fetched Slang binaries: '${CMAKE_SYSTEM_NAME}'")
        endif()
        unset(_ppr_slang_arch)
    endif()

    set("_ppr_slang_sha_windows-x86_64.zip" "9fce5e31cc458a6e5752843c7b32f2f3c523efffdc65fad2031208fc0495c8b2")
    set("_ppr_slang_sha_windows-aarch64.zip" "1305277cb0632326792cd4d57046ad08ad1588bc17d3d56e1a8183df3f7fc855")
    set("_ppr_slang_sha_linux-x86_64.tar.gz" "04b9bb43ec35431dac1d2edf3579885cdc2275be10b5d4e5f9581274f9243331")
    set("_ppr_slang_sha_linux-aarch64.tar.gz" "a1c0e8acaf3fe41eb3d4decec4148b7ed9192ee321e75b4bf505ac3af0233aea")
    set("_ppr_slang_sha_macos-x86_64.zip" "8b13d3c471caf1576ba813cd7f35c8898edeb880dde96506b4fcd460ddb5b19f")
    set("_ppr_slang_sha_macos-aarch64.zip" "caa214ee6773ccba83135ab15e600efa646b124a05a55e364ef868c81929ad53")
    set("_ppr_slang_sha_wasm-libs.zip" "6fd62142b126df5a659617d1da9797917cb8a7d7f6f5818579bed4a8e23d0509")

    set(_ppr_slang_sha256 "${_ppr_slang_sha_${_ppr_slang_asset}}")
    if(_ppr_slang_sha256 STREQUAL "")
        message(FATAL_ERROR "No reviewed Slang v2026.23 digest for '${_ppr_slang_asset}'")
    endif()

    set(${out} "${_ppr_slang_sha256}" PARENT_SCOPE)
    unset(_ppr_slang_sha256)
    unset(_ppr_slang_asset)
endfunction()

set(SLANG_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(SLANG_ENABLE_EXAMPLES OFF CACHE BOOL "" FORCE)

# In dev (ASAN) builds, make STL container annotations neutral for LNK2038
# while keeping them active at runtime (see cmake/compiler/MSVC.cmake).
if (PPR_ENABLE_SANITIZER_ADDRESS)
    set(SLANG_ANNOTATE_STL_FLAG "/D_ANNOTATE_STL")
endif ()

_ppr_slang_release_sha256(_ppr_slang_sha256)

CPMAddPackage(
    NAME slang-rhi
    GITHUB_REPOSITORY shader-slang/slang-rhi
    GIT_TAG d47abb1ef901bd6f39297974b7f78541dc3b72fe
    CMAKE_ARGS
        "-DCMAKE_CXX_FLAGS=${SLANG_ANNOTATE_STL_FLAG}"
    OPTIONS
        "SLANG_RHI_FETCH_SLANG ON"
        "SLANG_RHI_FETCH_SLANG_VERSION 2026.23"
        "SLANG_RHI_SLANG_URL_HASH SHA256=${_ppr_slang_sha256}"
        "SLANG_RHI_BUILD_SHARED OFF"
        "SLANG_RHI_BUILD_EXAMPLES OFF"
        "SLANG_RHI_BUILD_TESTS OFF"
        "SLANG_RHI_ENABLE_CUDA OFF"
        "SLANG_RHI_ENABLE_OPTIX OFF"
        "SLANG_RHI_ENABLE_CPU OFF"
        "SLANG_RHI_ENABLE_D3D11 OFF"
        "CMAKE_CXX_MODULE_STD OFF"
)
unset(_ppr_slang_sha256)

include("${CMAKE_CURRENT_LIST_DIR}/PatchSlangRhiSurface.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/PatchSlangRhiMsaa.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/PatchSlangRhiTextureOom.cmake")

set_target_properties(slang-rhi PROPERTIES UNITY_BUILD ON)
set_target_properties(slang-rhi PROPERTIES CXX_MODULE_STD OFF)

# Mark slang-rhi includes as SYSTEM to suppress warnings from external headers
get_target_property(slang_rhi_inc slang-rhi INTERFACE_INCLUDE_DIRECTORIES)
if(slang_rhi_inc)
    set_target_properties(slang-rhi PROPERTIES INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${slang_rhi_inc}")
endif()

# Also mark slang includes as SYSTEM if the target exists
if(TARGET slang)
    get_target_property(slang_inc slang INTERFACE_INCLUDE_DIRECTORIES)
    if(slang_inc)
        set_target_properties(slang PROPERTIES INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${slang_inc}")
    endif()
endif()
