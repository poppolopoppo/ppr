add_library(engine.rhi)

target_sources(engine.rhi
  PUBLIC
    FILE_SET CXX_MODULES FILES
      RHI.cppm
  PRIVATE
      RHI.cpp
)

setup_ppr_project(engine.rhi
  INTERNAL_PUBLIC_DEPS engine.core engine.math engine.shader
  EXTERNAL_SYSTEM_PUBLIC_DEPS slang-rhi slang
)

if (TARGET slang-rhi-vulkan-headers)
    target_link_libraries(engine.rhi PRIVATE slang-rhi-vulkan-headers)
    target_compile_definitions(engine.rhi PRIVATE PPR_RHI_VULKAN_MEMORY_BUDGET=1)
    if (CMAKE_DL_LIBS)
        target_link_libraries(engine.rhi PRIVATE ${CMAKE_DL_LIBS})
    endif ()
endif ()
