add_library(texture_forge_mips STATIC EXCLUDE_FROM_ALL TextureForgeMips.cpp TextureForgeMips.h)
setup_ppr_project(texture_forge_mips)
set_target_properties(texture_forge_mips PROPERTIES CXX_MODULE_STD OFF CXX_SCAN_FOR_MODULES OFF)

add_library(texture_forge_codec STATIC EXCLUDE_FROM_ALL TextureForgeCodec.cpp TextureForgeCodec.h)
setup_ppr_project(texture_forge_codec
    INTERNAL_PUBLIC_DEPS texture_forge_mips
    EXTERNAL_SYSTEM_PRIVATE_DEPS mango-image)
set_target_properties(texture_forge_codec PROPERTIES CXX_MODULE_STD OFF CXX_SCAN_FOR_MODULES OFF)

add_executable(texture_forge_mips_tests EXCLUDE_FROM_ALL TextureForgeMips.Tests.cpp)
setup_ppr_project(texture_forge_mips_tests
    INTERNAL_PUBLIC_DEPS texture_forge_codec
    EXTERNAL_SYSTEM_PRIVATE_DEPS mango-image)
set_target_properties(texture_forge_mips_tests PROPERTIES CXX_MODULE_STD OFF CXX_SCAN_FOR_MODULES OFF)

file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/TextureForgeMangoRevision.h"
    CONTENT [=[
#pragma once

namespace forge {
    inline constexpr char kMangoRevision[] = "@PPR_TEXTURE_FORGE_MANGO_REVISION@";
}
]=] @ONLY)

add_executable(texture_forge_encode EXCLUDE_FROM_ALL TextureForgeEncode.cpp)
setup_ppr_project(texture_forge_encode
    INTERNAL_PUBLIC_DEPS texture_forge_codec)
set_target_properties(texture_forge_encode PROPERTIES CXX_MODULE_STD OFF CXX_SCAN_FOR_MODULES OFF)
target_include_directories(texture_forge_encode PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
