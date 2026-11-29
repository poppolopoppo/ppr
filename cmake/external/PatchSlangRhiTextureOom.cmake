# Preserve native out-of-memory results at the reviewed Slang-RHI allocation
# boundaries. Included after the MSAA patch so the Vulkan device replacement and
# this texture replacement compile exactly once each.
include_guard(GLOBAL)

function(_ppr_texture_oom_replace_once variable before after)
    set(source "${${variable}}")
    string(LENGTH "${source}" original_length)
    string(LENGTH "${before}" anchor_length)
    string(REPLACE "${before}" "" without_anchor "${source}")
    string(LENGTH "${without_anchor}" remaining_length)
    math(EXPR removed_length "${original_length} - ${remaining_length}")
    if(NOT removed_length EQUAL anchor_length)
        message(FATAL_ERROR "Slang-RHI texture OOM replacement anchor must occur exactly once")
    endif()

    string(REPLACE "${before}" "${after}" source "${source}")
    set(${variable} "${source}" PARENT_SCOPE)
endfunction()

set(_oom_directory "${CMAKE_CURRENT_BINARY_DIR}/ppr-slang-rhi-texture-oom")
file(MAKE_DIRECTORY "${_oom_directory}")

set(_oom_texture_patched FALSE)
set(_oom_d3d12_patched FALSE)

if(SLANG_RHI_ENABLE_VULKAN)
    set(_oom_original_texture "${slang-rhi_SOURCE_DIR}/src/vulkan/vk-texture.cpp")
    file(READ "${_oom_original_texture}" _oom_texture)
    string(REPLACE "\r\n" "\n" _oom_texture "${_oom_texture}")
    string(SHA256 _oom_texture_hash "${_oom_texture}")
    if(NOT _oom_texture_hash STREQUAL "10797bb78d5444f804982e5e7c9f0d92befc28190c19dc6bfa1dc826b3cb6a9d")
        message(FATAL_ERROR "Slang-RHI texture OOM Vulkan source differs from the reviewed pin")
    endif()

    set(_oom_vk_image_old [=[    SLANG_VK_RETURN_ON_FAIL_REPORT(m_api.vkCreateImage(m_device, &imageInfo, nullptr, &texture->m_image), this);]=])
    set(_oom_vk_image_new [=[    {
        const VkResult pprResult = m_api.vkCreateImage(m_device, &imageInfo, nullptr, &texture->m_image);
        if (pprResult != VK_SUCCESS)
        {
            ::rhi::vk::reportVulkanError(pprResult, "vkCreateImage", SLANG_RHI_SOURCE_LOCATION(), this);
            return pprResult == VK_ERROR_OUT_OF_DEVICE_MEMORY || pprResult == VK_ERROR_OUT_OF_HOST_MEMORY
                       ? SLANG_E_OUT_OF_MEMORY
                       : SLANG_FAIL;
        }
    }]=])
    _ppr_texture_oom_replace_once(_oom_texture "${_oom_vk_image_old}" "${_oom_vk_image_new}")

    set(_oom_vk_bind_old [=[        SLANG_VK_RETURN_ON_FAIL_REPORT(
            m_api.vkBindImageMemory(m_device, texture->m_image, texture->m_imageMemory, 0),
            this
        );]=])
    set(_oom_vk_bind_new [=[        {
            const VkResult pprResult =
                m_api.vkBindImageMemory(m_device, texture->m_image, texture->m_imageMemory, 0);
            if (pprResult != VK_SUCCESS)
            {
                ::rhi::vk::reportVulkanError(pprResult, "vkBindImageMemory", SLANG_RHI_SOURCE_LOCATION(), this);
                return pprResult == VK_ERROR_OUT_OF_DEVICE_MEMORY || pprResult == VK_ERROR_OUT_OF_HOST_MEMORY
                           ? SLANG_E_OUT_OF_MEMORY
                           : SLANG_FAIL;
            }
        }]=])
    _ppr_texture_oom_replace_once(_oom_texture "${_oom_vk_bind_old}" "${_oom_vk_bind_new}")

    set(_oom_vk_memory_old [=[        SLANG_VK_RETURN_ON_FAIL_REPORT(
            m_api.vkAllocateMemory(m_device, &allocInfo, nullptr, &texture->m_imageMemory),
            this
        );]=])
    set(_oom_vk_memory_new [=[        {
            const VkResult pprResult =
                m_api.vkAllocateMemory(m_device, &allocInfo, nullptr, &texture->m_imageMemory);
            if (pprResult != VK_SUCCESS)
            {
                ::rhi::vk::reportVulkanError(pprResult, "vkAllocateMemory", SLANG_RHI_SOURCE_LOCATION(), this);
                return pprResult == VK_ERROR_OUT_OF_DEVICE_MEMORY || pprResult == VK_ERROR_OUT_OF_HOST_MEMORY
                           ? SLANG_E_OUT_OF_MEMORY
                           : SLANG_FAIL;
            }
        }]=])
    _ppr_texture_oom_replace_once(_oom_texture "${_oom_vk_memory_old}" "${_oom_vk_memory_new}")

    file(WRITE "${_oom_directory}/vk-texture.cpp.in" "${_oom_texture}")
    configure_file("${_oom_directory}/vk-texture.cpp.in" "${_oom_directory}/vk-texture.cpp" COPYONLY)
    set(_oom_texture_patched TRUE)
endif()

if(SLANG_RHI_ENABLE_D3D12)
    set(_oom_original_d3d12 "${slang-rhi_SOURCE_DIR}/src/d3d12/d3d12-resource.cpp")
    file(READ "${_oom_original_d3d12}" _oom_d3d12)
    string(REPLACE "\r\n" "\n" _oom_d3d12 "${_oom_d3d12}")
    string(SHA256 _oom_d3d12_hash "${_oom_d3d12}")
    if(NOT _oom_d3d12_hash STREQUAL "171014718f2a2265cf25eafb88c5de0ad618f4c6d7fc9bee69e5ed2d629d3d25")
        message(FATAL_ERROR "Slang-RHI texture OOM D3D12 source differs from the reviewed pin")
    endif()

    set(_oom_d3d12_allocator_old [=[        SLANG_D3D_RETURN_ON_FAIL(
            allocator
                ->CreateResource(&allocDesc, &desc, initState, clearValue, m_allocation.writeRef(), IID_NULL, nullptr)
        );]=])
    set(_oom_d3d12_allocator_new [=[        {
            const HRESULT pprResult =
                allocator
                    ->CreateResource(&allocDesc, &desc, initState, clearValue, m_allocation.writeRef(), IID_NULL, nullptr);
            // Preserve the upstream failure path: SLANG_D3D_RETURN_ON_FAIL reports
            // nothing and its callers only have an ID3D12Device, not a Device*.
            if (FAILED(pprResult))
            {
                return pprResult == E_OUTOFMEMORY ? SLANG_E_OUT_OF_MEMORY : SLANG_FAIL;
            }
        }]=])
    _ppr_texture_oom_replace_once(_oom_d3d12 "${_oom_d3d12_allocator_old}" "${_oom_d3d12_allocator_new}")

    set(_oom_d3d12_committed_old [=[    SLANG_D3D_RETURN_ON_FAIL(device->CreateCommittedResource(
        &heapProps,
        heapFlags,
        &resourceDesc,
        initState,
        clearValue,
        IID_PPV_ARGS(resource.writeRef())
    ));]=])
    set(_oom_d3d12_committed_new [=[    {
        const HRESULT pprResult = device->CreateCommittedResource(
            &heapProps,
            heapFlags,
            &resourceDesc,
            initState,
            clearValue,
            IID_PPV_ARGS(resource.writeRef())
        );
        if (FAILED(pprResult))
        {
            return pprResult == E_OUTOFMEMORY ? SLANG_E_OUT_OF_MEMORY : SLANG_FAIL;
        }
    }]=])
    _ppr_texture_oom_replace_once(_oom_d3d12 "${_oom_d3d12_committed_old}" "${_oom_d3d12_committed_new}")

    file(WRITE "${_oom_directory}/d3d12-resource.cpp.in" "${_oom_d3d12}")
    configure_file(
        "${_oom_directory}/d3d12-resource.cpp.in" "${_oom_directory}/d3d12-resource.cpp" COPYONLY
    )
    set(_oom_d3d12_patched TRUE)
endif()

if(_oom_texture_patched OR _oom_d3d12_patched)
    get_target_property(_oom_sources slang-rhi SOURCES)
    set(_oom_patched_sources)
    set(_oom_texture_replaced 0)
    set(_oom_d3d12_replaced 0)
    foreach(_oom_source IN LISTS _oom_sources)
        if(_oom_texture_patched AND
           (_oom_source STREQUAL "src/vulkan/vk-texture.cpp" OR _oom_source STREQUAL "${_oom_original_texture}"))
            list(APPEND _oom_patched_sources "${_oom_directory}/vk-texture.cpp")
            math(EXPR _oom_texture_replaced "${_oom_texture_replaced} + 1")
        elseif(_oom_d3d12_patched AND
               (_oom_source STREQUAL "src/d3d12/d3d12-resource.cpp" OR _oom_source STREQUAL "${_oom_original_d3d12}"))
            list(APPEND _oom_patched_sources "${_oom_directory}/d3d12-resource.cpp")
            math(EXPR _oom_d3d12_replaced "${_oom_d3d12_replaced} + 1")
        else()
            list(APPEND _oom_patched_sources "${_oom_source}")
        endif()
    endforeach()

    if(_oom_texture_patched AND NOT _oom_texture_replaced EQUAL 1)
        message(FATAL_ERROR "Slang-RHI texture OOM Vulkan source registration must occur exactly once")
    endif()
    if(_oom_d3d12_patched AND NOT _oom_d3d12_replaced EQUAL 1)
        message(FATAL_ERROR "Slang-RHI texture OOM D3D12 source registration must occur exactly once")
    endif()

    set_property(TARGET slang-rhi PROPERTY SOURCES "${_oom_patched_sources}")
    if(_oom_texture_patched)
        target_include_directories(slang-rhi PRIVATE "${slang-rhi_SOURCE_DIR}/src/vulkan")
    endif()
    if(_oom_d3d12_patched)
        target_include_directories(slang-rhi PRIVATE "${slang-rhi_SOURCE_DIR}/src/d3d12")
    endif()
endif()
