# Slang-RHI - Shader language and rendering hardware abstraction
# Provides a unified graphics API abstraction layer with support for multiple graphics backends
# NOTE: This package includes Slang transitively via SLANG_RHI_FETCH_SLANG option

# Verified pin: d47abb1e is the prefix of d47abb1ef901bd6f39297974b7f78541dc3b72fe
# (2026-11-30; upstream publishes no tags). The Vulkan and D3D12 sources consumed
# by the local patch recipes were reviewed at this revision and their normalized
# SHA-256 re-recorded in the PatchSlangRhi*.cmake files.
#
# Slang stays on upstream's hash-verified 2026.22 default: upstream only supplies
# archive digests for its own SLANG_HASH_VERSION, so moving past it needs a
# PPR-supplied digest.

set(SLANG_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(SLANG_ENABLE_EXAMPLES OFF CACHE BOOL "" FORCE)

# In dev (ASAN) builds, make STL container annotations neutral for LNK2038
# while keeping them active at runtime (see cmake/compiler/MSVC.cmake).
if (PPR_ENABLE_SANITIZER_ADDRESS)
    set(SLANG_ANNOTATE_STL_FLAG "/D_ANNOTATE_STL")
endif ()

CPMAddPackage(
    NAME slang-rhi
    GITHUB_REPOSITORY shader-slang/slang-rhi
    GIT_TAG d47abb1ef901bd6f39297974b7f78541dc3b72fe
    CMAKE_ARGS
        "-DCMAKE_CXX_FLAGS=${SLANG_ANNOTATE_STL_FLAG}"
    OPTIONS
        "SLANG_RHI_FETCH_SLANG ON"
        "SLANG_RHI_FETCH_SLANG_VERSION 2026.22"
        "SLANG_RHI_BUILD_SHARED OFF"
        "SLANG_RHI_BUILD_EXAMPLES OFF"
        "SLANG_RHI_BUILD_TESTS OFF"
        "SLANG_RHI_ENABLE_CUDA OFF"
        "SLANG_RHI_ENABLE_OPTIX OFF"
        "SLANG_RHI_ENABLE_CPU OFF"
        "SLANG_RHI_ENABLE_D3D11 OFF"
        "CMAKE_CXX_MODULE_STD OFF"
)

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
