# Opt-in spatial prerequisites at the reviewed Slang-RHI pin, enabled after the
# independent surface patch and before public include paths are marked SYSTEM.
include_guard(GLOBAL)

set(_msaa_original_header "${slang-rhi_SOURCE_DIR}/include/slang-rhi.h")
set(_msaa_original_device "${slang-rhi_SOURCE_DIR}/src/vulkan/vk-device.cpp")
set(_msaa_original_builder "${slang-rhi_SOURCE_DIR}/src/vulkan/vk-texture.cpp")
file(READ "${_msaa_original_header}" _msaa_header)
file(READ "${_msaa_original_device}" _msaa_device)
file(READ "${_msaa_original_builder}" _msaa_builder)
string(REPLACE "\r\n" "\n" _msaa_header "${_msaa_header}")
string(REPLACE "\r\n" "\n" _msaa_device "${_msaa_device}")
string(REPLACE "\r\n" "\n" _msaa_builder "${_msaa_builder}")
string(SHA256 _msaa_header_hash "${_msaa_header}")
string(SHA256 _msaa_device_hash "${_msaa_device}")
string(SHA256 _msaa_builder_hash "${_msaa_builder}")
if(NOT _msaa_header_hash STREQUAL "e1bbc57fd94287ef92da8af6dc48add12fbb6465546910be11fcabf914f6ba83")
    message(FATAL_ERROR "Slang-RHI MSAA public header differs from the reviewed pin")
endif()
if(NOT _msaa_device_hash STREQUAL "c34f2b7781099e0e6f49da6786ec0a7f445d7cd0f6f3966cf33c862a3d0911b6")
    message(FATAL_ERROR "Slang-RHI MSAA Vulkan device differs from the reviewed pin")
endif()
if(NOT _msaa_builder_hash STREQUAL "4bd60509e81bed65bc3a3cc669eeba728441ba7a64a436ceae717313e1094917")
    message(FATAL_ERROR "Slang-RHI MSAA native image builder differs from the reviewed pin")
endif()

function(_ppr_msaa_replace_once variable before after)
    set(source "${${variable}}")
    string(LENGTH "${source}" original_length)
    string(LENGTH "${before}" anchor_length)
    string(REPLACE "${before}" "" without_anchor "${source}")
    string(LENGTH "${without_anchor}" remaining_length)
    math(EXPR removed_length "${original_length} - ${remaining_length}")
    if(NOT removed_length EQUAL anchor_length)
        message(FATAL_ERROR "Slang-RHI MSAA replacement anchor must occur exactly once")
    endif()

    string(REPLACE "${before}" "${after}" source "${source}")
    set(${variable} "${source}" PARENT_SCOPE)
endfunction()

# Append at the end: existing Feature values retain their numeric identities.
# All backends see the declarations. Each backend advertises its own proof.
set(_msaa_feature_old [=[    x(AtomicBfloat16,                           "atomic-bfloat16"                               )
// clang-format on]=])
set(_msaa_feature_new [=[    x(AtomicBfloat16,                           "atomic-bfloat16"                               ) \
    /* PPR: standard indexed sample locations for the 4x scene attachments. */ \
    x(StandardSampleLocations4,                "standard-sample-locations-4"                   ) \
    x(SampleRateShading,                       "sample-rate-shading"                            ) \
    x(IndependentBlendEnabled,                 "independent-blend-enabled"                      ) \
    x(DeviceLocalMemoryBudget,                 "device-local-memory-budget"                     ) \
    x(SampleableDepth4,                        "sampleable-depth-4"                             ) \
    x(IndirectDrawFirstInstance,               "indirect-draw-first-instance"                   ) \
    x(SampledParticleLayers4,                  "sampled-particle-layers-4"                       )
// clang-format on]=])
_ppr_msaa_replace_once(_msaa_header "${_msaa_feature_old}" "${_msaa_feature_new}")

set(_msaa_pipeline_desc_old [=[    bool alphaToOneEnable = false;
};

enum class PipelineCompilationPolicy]=])
set(_msaa_pipeline_desc_new [=[    bool alphaToOneEnable = false;
    /// Native quality selector on D3D12; use zero on Vulkan.
    uint32_t sampleQuality = 0;
};

enum class PipelineCompilationPolicy]=])
_ppr_msaa_replace_once(_msaa_header "${_msaa_pipeline_desc_old}" "${_msaa_pipeline_desc_new}")

# Reuse the device's existing extension enumeration and cache the result in
# its feature set. Imported logical devices cannot prove what was enabled.
set(_msaa_memory_budget_old [=[        // Add user-provided device extensions, skipping duplicates.]=])
set(_msaa_memory_budget_new [=[        const bool memoryBudget = extensionNames.count(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME) != 0;
        if (memoryBudget)
        {
            deviceExtensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
            availableFeatures.push_back(Feature::DeviceLocalMemoryBudget);
        }

        // Add user-provided device extensions, skipping duplicates.]=])
_ppr_msaa_replace_once(_msaa_device "${_msaa_memory_budget_old}" "${_msaa_memory_budget_new}")

set(_msaa_vk_capability_old [=[    addFeature(Feature::Surface);
    addFeature(Feature::ParameterBlock);]=])
set(_msaa_vk_capability_new [=[    addFeature(Feature::Surface);

    const auto supportsSceneImage4 = [&](Format format, TextureUsage usage)
    {
        TextureDesc imageDesc = {};
        imageDesc.type = TextureType::Texture2DMS;
        imageDesc.format = format;
        imageDesc.sampleCount = 4;
        imageDesc.usage = usage;
        VkImageCreateInfo image = {};
        if (!m_api.vkGetPhysicalDeviceImageFormatProperties2 ||
            SLANG_FAILED(getVkImageCreateInfo(imageDesc, false, &image)))
        {
            return false;
        }

        VkPhysicalDeviceImageFormatInfo2 query = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
        query.format = image.format;
        query.type = image.imageType;
        query.tiling = image.tiling;
        query.usage = image.usage;
        query.flags = image.flags;
        VkImageFormatProperties2 support = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
        return m_api.vkGetPhysicalDeviceImageFormatProperties2(m_api.m_physicalDevice, &query, &support) == VK_SUCCESS &&
               (support.imageFormatProperties.sampleCounts & VK_SAMPLE_COUNT_4_BIT) != 0;
    };

    if (basicProps.limits.standardSampleLocations &&
        supportsSceneImage4(Format::RGBA16Float, TextureUsage::RenderTarget | TextureUsage::ShaderResource) &&
        supportsSceneImage4(Format::D32Float, TextureUsage::DepthStencil))
    {
        // PPR: the core Vulkan indexed table applies; no sample-location override is encoded.
        addFeature(Feature::StandardSampleLocations4);
    }

    if (supportsSceneImage4(Format::D32Float, TextureUsage::DepthStencil | TextureUsage::ShaderResource))
    {
        addFeature(Feature::SampleableDepth4);
    }

    if (supportsSceneImage4(Format::RGBA32Uint, TextureUsage::RenderTarget | TextureUsage::ShaderResource))
    {
        addFeature(Feature::SampledParticleLayers4);
    }

    if (!desc.existingDeviceHandles.handles[2] && m_api.m_deviceFeatures.sampleRateShading)
    {
        // PPR: the supported base features were enabled by this device's creation path.
        addFeature(Feature::SampleRateShading);
    }

    if (!desc.existingDeviceHandles.handles[2] && m_api.m_deviceFeatures.independentBlend)
    {
        // PPR: this exact base-feature structure is passed to vkCreateDevice.
        // Imported devices have no enabled-feature proof and never advertise it.
        addFeature(Feature::IndependentBlendEnabled);
    }

    if (!desc.existingDeviceHandles.handles[2] && m_api.m_deviceFeatures.drawIndirectFirstInstance)
    {
        addFeature(Feature::IndirectDrawFirstInstance);
    }

    addFeature(Feature::ParameterBlock);]=])
_ppr_msaa_replace_once(_msaa_device "${_msaa_vk_capability_old}" "${_msaa_vk_capability_new}")

# Stay within committed descriptors used by the spatial lane: device-local,
# single-layer 2D/2DMS RGBA16F sampled colour attachments, 4x RGBA32Uint
# particle layers, D32 sampled depth attachments, and RGBA16F single-sample
# sampled storage output. Other descriptors retain the upstream path.
set(_msaa_allocation_old [=[Result DeviceImpl::getTextureAllocationInfo(const TextureDesc& desc_, Size* outSize, Size* outAlignment)
{
    TextureDesc desc = fixupTextureDesc(desc_);
]=])
set(_msaa_allocation_new [=[Result DeviceImpl::getTextureAllocationInfo(const TextureDesc& desc_, Size* outSize, Size* outAlignment)
{
    const uint32_t pprUsage = uint32_t(desc_.usage);
    const uint32_t pprCopy = uint32_t(TextureUsage::CopySource) | uint32_t(TextureUsage::CopyDestination);
    const uint32_t pprColor = uint32_t(TextureUsage::ShaderResource) | uint32_t(TextureUsage::RenderTarget);
    const uint32_t pprDepth = uint32_t(TextureUsage::ShaderResource) | uint32_t(TextureUsage::DepthStencil);
    const uint32_t pprStorage = uint32_t(TextureUsage::ShaderResource) | uint32_t(TextureUsage::UnorderedAccess);
    const bool pprParticleLayer = desc_.type == TextureType::Texture2DMS and desc_.sampleCount == 4 and
        desc_.format == Format::RGBA32Uint and pprUsage == pprColor;
    const bool pprColorAttachment = pprParticleLayer or
        (desc_.format == Format::RGBA16Float and (pprUsage & ~pprCopy) == pprColor);
    const bool pprDepthAttachment = desc_.format == Format::D32Float and (pprUsage & ~pprCopy) == pprDepth;
    const bool pprStorageOutput = desc_.format == Format::RGBA16Float and (pprUsage & ~pprCopy) == pprStorage;
    const bool pprScoped = desc_.next == nullptr and desc_.heap == nullptr and desc_.heapOffset == 0 and
        desc_.memoryType == MemoryType::DeviceLocal and
        desc_.sampleQuality == 0 and (desc_.type == TextureType::Texture2D or desc_.type == TextureType::Texture2DMS) and
        (pprColorAttachment or pprDepthAttachment or pprStorageOutput);
    if (pprScoped)
    {
        // Validate before normalization and before any Vulkan query. In particular
        // sample-count flags are single-bit enum values, not arbitrary integers.
        const uint32_t samples = desc_.sampleCount;
        if (outSize == nullptr or outAlignment == nullptr or desc_.size.width == 0 or desc_.size.height == 0 or
            desc_.size.depth != 1 or desc_.arrayLength != 1 or desc_.mipCount == 0 or samples == 0 or
            samples > 64 or (samples & (samples - 1)) != 0 or
            (desc_.type == TextureType::Texture2D and samples != 1))
        {
            return SLANG_E_INVALID_ARG;
        }

        // Multisampled storage requires a separately enabled optional feature.
        // This bounded contract admits only the single-sample storage output.
        if (pprStorageOutput and samples != 1)
        {
            return SLANG_E_NOT_AVAILABLE;
        }
    }

    TextureDesc desc = fixupTextureDesc(desc_);
    if (pprScoped and (desc.mipCount == 0 or desc.mipCount > calcMipCount(desc) or
        (desc.type == TextureType::Texture2DMS and desc.mipCount != 1)))
    {
        return SLANG_E_INVALID_ARG;
    }
]=])
_ppr_msaa_replace_once(_msaa_device "${_msaa_allocation_old}" "${_msaa_allocation_new}")

set(_msaa_create_old [=[    VkImage image;
    SLANG_VK_RETURN_ON_FAIL_REPORT(m_api.vkCreateImage(m_device, &imageInfo, nullptr, &image), this);]=])
set(_msaa_create_new [=[    if (pprScoped)
    {
        // Query the actual pin's shared getVkImageCreateInfo(desc, false) result.
        // Committed creation without initial data uses the same builder inputs;
        // placed heaps and their implicit transfer-destination usage are unscoped.
        VkPhysicalDeviceImageFormatInfo2 query = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
        query.format = imageInfo.format;
        query.type = imageInfo.imageType;
        query.tiling = imageInfo.tiling;
        query.usage = imageInfo.usage;
        query.flags = imageInfo.flags;
        VkImageFormatProperties2 support = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
        const VkResult queryResult = m_api.vkGetPhysicalDeviceImageFormatProperties2(
            m_api.m_physicalDevice, &query, &support
        );
        if (queryResult == VK_ERROR_FORMAT_NOT_SUPPORTED)
        {
            return SLANG_E_NOT_AVAILABLE;
        }
        if (queryResult == VK_ERROR_OUT_OF_DEVICE_MEMORY || queryResult == VK_ERROR_OUT_OF_HOST_MEMORY)
        {
            return SLANG_E_OUT_OF_MEMORY;
        }

        SLANG_VK_RETURN_ON_FAIL_REPORT(queryResult, this);

        const VkImageFormatProperties& limits = support.imageFormatProperties;
        if ((limits.sampleCounts & imageInfo.samples) == 0 or imageInfo.extent.width > limits.maxExtent.width or
            imageInfo.extent.height > limits.maxExtent.height or imageInfo.extent.depth > limits.maxExtent.depth or
            imageInfo.mipLevels > limits.maxMipLevels or imageInfo.arrayLayers > limits.maxArrayLayers)
        {
            return SLANG_E_NOT_AVAILABLE;
        }

        if ((pprColorAttachment or pprDepthAttachment) and
            (imageInfo.extent.width > m_info.limits.maxFramebufferDimensions[0] or
             imageInfo.extent.height > m_info.limits.maxFramebufferDimensions[1] or
             imageInfo.arrayLayers > m_info.limits.maxFramebufferDimensions[2]))
        {
            return SLANG_E_NOT_AVAILABLE;
        }
    }

    VkImage image;
    const VkResult imageResult = m_api.vkCreateImage(m_device, &imageInfo, nullptr, &image);
    if (imageResult == VK_ERROR_OUT_OF_DEVICE_MEMORY || imageResult == VK_ERROR_OUT_OF_HOST_MEMORY)
    {
        return SLANG_E_OUT_OF_MEMORY;
    }

    SLANG_VK_RETURN_ON_FAIL_REPORT(imageResult, this);]=])
_ppr_msaa_replace_once(_msaa_device "${_msaa_create_old}" "${_msaa_create_new}")

set(_msaa_directory "${CMAKE_CURRENT_BINARY_DIR}/ppr-slang-rhi-msaa")
set(_msaa_include "${_msaa_directory}/include")
file(MAKE_DIRECTORY "${_msaa_include}")

# A complete public-header overlay preserves quoted sibling includes. Remove the
# original public include root from both build and consumer search paths, rather
# than relying on precedence between one patched header and original siblings.
file(GLOB_RECURSE _msaa_public_headers CONFIGURE_DEPENDS RELATIVE "${slang-rhi_SOURCE_DIR}/include"
    "${slang-rhi_SOURCE_DIR}/include/*")
foreach(_msaa_public_header IN LISTS _msaa_public_headers)
    if(NOT _msaa_public_header STREQUAL "slang-rhi.h")
        configure_file("${slang-rhi_SOURCE_DIR}/include/${_msaa_public_header}"
            "${_msaa_include}/${_msaa_public_header}" COPYONLY)
    endif()
endforeach()

file(WRITE "${_msaa_directory}/slang-rhi.h.in" "${_msaa_header}")
configure_file("${_msaa_directory}/slang-rhi.h.in" "${_msaa_include}/slang-rhi.h" COPYONLY)
foreach(_msaa_property INCLUDE_DIRECTORIES INTERFACE_INCLUDE_DIRECTORIES INTERFACE_SYSTEM_INCLUDE_DIRECTORIES)
    get_target_property(_msaa_includes slang-rhi "${_msaa_property}")
    if(_msaa_includes)
        set(_msaa_kept_includes)
        foreach(_msaa_entry IN LISTS _msaa_includes)
            if(NOT _msaa_entry STREQUAL "${slang-rhi_SOURCE_DIR}/include")
                string(FIND "${_msaa_entry}" "${slang-rhi_SOURCE_DIR}/include" _msaa_original_route)
                if(NOT _msaa_original_route EQUAL -1)
                    message(FATAL_ERROR "Unexpected Slang-RHI public include route defeats the coherent overlay")
                endif()
                list(APPEND _msaa_kept_includes "${_msaa_entry}")
            endif()
        endforeach()
        set_property(TARGET slang-rhi PROPERTY "${_msaa_property}" "${_msaa_kept_includes}")
    endif()
endforeach()
target_include_directories(slang-rhi SYSTEM BEFORE PUBLIC "${_msaa_include}")

if(SLANG_RHI_ENABLE_VULKAN)
    # Dynamic rendering resolves into a color attachment, not an explicit
    # transfer resolve destination. Match the existing COLOR_ATTACHMENT_OPTIMAL
    # resolveImageLayout and RenderTarget stage/access; leave transfer APIs alone.
    set(_msaa_original_command "${slang-rhi_SOURCE_DIR}/src/vulkan/vk-command.cpp")
    file(READ "${_msaa_original_command}" _msaa_command)
    string(REPLACE "\r\n" "\n" _msaa_command "${_msaa_command}")
    string(SHA256 _msaa_command_hash "${_msaa_command}")
    if(NOT _msaa_command_hash STREQUAL "767b7611eaabb0404c95c97fb577d61507fee1d8278915c5d2d4adb6096ab741")
        message(FATAL_ERROR "Slang-RHI MSAA Vulkan command source differs from the reviewed pin")
    endif()

    set(_msaa_resolve_old [=[        if (resolveView)
            requireTextureState(
                resolveView->m_texture,
                resolveView->m_desc.subresourceRange,
                ResourceState::ResolveDestination
            );]=])
    set(_msaa_resolve_new [=[        if (resolveView)
            requireTextureState(
                resolveView->m_texture,
                resolveView->m_desc.subresourceRange,
                ResourceState::RenderTarget
            );]=])
    _ppr_msaa_replace_once(_msaa_command "${_msaa_resolve_old}" "${_msaa_resolve_new}")

    file(WRITE "${_msaa_directory}/vk-command.cpp.in" "${_msaa_command}")
    configure_file("${_msaa_directory}/vk-command.cpp.in" "${_msaa_directory}/vk-command.cpp" COPYONLY)
    file(WRITE "${_msaa_directory}/vk-device.cpp.in" "${_msaa_device}")
    configure_file("${_msaa_directory}/vk-device.cpp.in" "${_msaa_directory}/vk-device.cpp" COPYONLY)

    get_target_property(_msaa_sources slang-rhi SOURCES)
    set(_msaa_replaced FALSE)
    set(_msaa_command_replaced 0)
    foreach(_msaa_source IN LISTS _msaa_sources)
        if(_msaa_source STREQUAL "src/vulkan/vk-device.cpp" OR _msaa_source STREQUAL "${_msaa_original_device}")
            list(APPEND _msaa_patched_sources "${_msaa_directory}/vk-device.cpp")
            set(_msaa_replaced TRUE)
        elseif(_msaa_source STREQUAL "src/vulkan/vk-command.cpp" OR _msaa_source STREQUAL "${_msaa_original_command}")
            list(APPEND _msaa_patched_sources "${_msaa_directory}/vk-command.cpp")
            math(EXPR _msaa_command_replaced "${_msaa_command_replaced} + 1")
        else()
            list(APPEND _msaa_patched_sources "${_msaa_source}")
        endif()
    endforeach()
    if(NOT _msaa_replaced)
        message(FATAL_ERROR "Slang-RHI MSAA Vulkan device source registration was not found")
    endif()
    if(NOT _msaa_command_replaced EQUAL 1)
        message(FATAL_ERROR "Slang-RHI MSAA Vulkan command source registration must occur exactly once")
    endif()

    set_property(TARGET slang-rhi PROPERTY SOURCES "${_msaa_patched_sources}")
    target_include_directories(slang-rhi PRIVATE "${slang-rhi_SOURCE_DIR}/src/vulkan")
endif()

if(SLANG_RHI_ENABLE_D3D12)
    set(_msaa_d3d12_device_hash "a9493adb39cb4b47fda7ba19c4fe09c1495a1d4533ce7a68707ccae797bb55cd")
    set(_msaa_d3d12_pipeline_hash "cb62a7392fbdca5786285b8b7532fa02efa4a56d9b99b1f175afc640046f028d")
    foreach(_msaa_unit device pipeline)
        set(_msaa_relative "src/d3d12/d3d12-${_msaa_unit}.cpp")
        file(READ "${slang-rhi_SOURCE_DIR}/${_msaa_relative}" _msaa_d3d12_${_msaa_unit})
        string(REPLACE "\r\n" "\n" _msaa_d3d12_${_msaa_unit} "${_msaa_d3d12_${_msaa_unit}}")
        string(SHA256 _msaa_actual_hash "${_msaa_d3d12_${_msaa_unit}}")
        if(NOT _msaa_actual_hash STREQUAL "${_msaa_d3d12_${_msaa_unit}_hash}")
            message(FATAL_ERROR "Slang-RHI MSAA ${_msaa_relative} differs from the reviewed pin")
        endif()
    endforeach()

    set(_msaa_d3d12_capability_old [=[    {
        D3D12_FEATURE_DATA_D3D12_OPTIONS options;
        if (SLANG_SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options))))]=])
    set(_msaa_d3d12_capability_new [=[    {
        constexpr D3D_FEATURE_LEVEL minimum = D3D_FEATURE_LEVEL_11_0;
        D3D12_FEATURE_DATA_FEATURE_LEVELS levels = {1, &minimum, {}};
        const bool hasFeatureLevel11 =
            SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS, &levels, sizeof(levels))) &&
            levels.MaxSupportedFeatureLevel >= minimum;

        const auto supportsFormat = [&](DXGI_FORMAT format, UINT required)
        {
            D3D12_FEATURE_DATA_FORMAT_SUPPORT support = {format, {}, {}};
            return SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support))) &&
                   (UINT(support.Support1) & required) == required;
        };
        const auto supports4x = [&](DXGI_FORMAT format)
        {
            D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS support = {
                format, 4, D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_NONE, 0
            };
            return SUCCEEDED(m_device->CheckFeatureSupport(
                       D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &support, sizeof(support)
                   )) && support.NumQualityLevels > 0;
        };

        const bool color4x =
            supportsFormat(DXGI_FORMAT_R16G16B16A16_FLOAT,
                D3D12_FORMAT_SUPPORT1_RENDER_TARGET | D3D12_FORMAT_SUPPORT1_MULTISAMPLE_RENDERTARGET |
                D3D12_FORMAT_SUPPORT1_MULTISAMPLE_LOAD) &&
            supports4x(DXGI_FORMAT_R16G16B16A16_FLOAT);
        const bool depth4x =
            supportsFormat(DXGI_FORMAT_D32_FLOAT, D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL) &&
            supports4x(DXGI_FORMAT_D32_FLOAT);
        const bool hasPprShaderModel = shaderModelDetected &&
            shaderModelData.HighestShaderModel >= D3D_SHADER_MODEL_6_6;

        // FL 11+ guarantees the fixed pattern when the format supports the
        // sample count. Consumers must select D3D12_STANDARD_MULTISAMPLE_PATTERN
        // in both the texture and pipeline descriptors; quality 0 is vendor-defined.
        if (hasFeatureLevel11 && color4x && depth4x)
        {
            addFeature(Feature::StandardSampleLocations4);
        }
        // PPR emits DXIL at SM 6.6. SV_SampleIndex selects sample-frequency execution.
        if (hasFeatureLevel11 && color4x && hasPprShaderModel)
        {
            addFeature(Feature::SampleRateShading);
        }
        // Slang-RHI's sampled D32 path uses R32_TYPELESS backing with
        // ALLOW_DEPTH_STENCIL and an R32_FLOAT Texture2DMS SRV.
        if (hasFeatureLevel11 && depth4x && hasPprShaderModel &&
            supportsFormat(DXGI_FORMAT_R32_TYPELESS, D3D12_FORMAT_SUPPORT1_TEXTURE2D) &&
            supportsFormat(DXGI_FORMAT_R32_FLOAT, D3D12_FORMAT_SUPPORT1_MULTISAMPLE_LOAD))
        {
            addFeature(Feature::SampleableDepth4);
        }

        if (hasFeatureLevel11 && supports4x(DXGI_FORMAT_R32G32B32A32_UINT) &&
            supportsFormat(DXGI_FORMAT_R32G32B32A32_UINT,
                D3D12_FORMAT_SUPPORT1_RENDER_TARGET | D3D12_FORMAT_SUPPORT1_MULTISAMPLE_RENDERTARGET |
                D3D12_FORMAT_SUPPORT1_MULTISAMPLE_LOAD))
        {
            addFeature(Feature::SampledParticleLayers4);
        }

        if (hasFeatureLevel11)
        {
            // Both are core PSO/ExecuteIndirect functionality at this level.
            addFeature(Feature::IndependentBlendEnabled);
            addFeature(Feature::IndirectDrawFirstInstance);
        }
    }

    {
        D3D12_FEATURE_DATA_D3D12_OPTIONS options;
        if (SLANG_SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options))))]=])
    _ppr_msaa_replace_once(_msaa_d3d12_device "${_msaa_d3d12_capability_old}" "${_msaa_d3d12_capability_new}")

    _ppr_msaa_replace_once(_msaa_d3d12_pipeline
        "psoDesc.SampleDesc.Quality = 0;"
        "psoDesc.SampleDesc.Quality = desc.multisample.sampleQuality;")

    get_target_property(_msaa_sources slang-rhi SOURCES)
    foreach(_msaa_unit device pipeline)
        set(_msaa_relative "src/d3d12/d3d12-${_msaa_unit}.cpp")
        set(_msaa_overlay "${_msaa_directory}/d3d12-${_msaa_unit}.cpp")
        file(WRITE "${_msaa_overlay}.in" "${_msaa_d3d12_${_msaa_unit}}")
        configure_file("${_msaa_overlay}.in" "${_msaa_overlay}" COPYONLY)

        set(_msaa_patched_sources)
        set(_msaa_replaced 0)
        foreach(_msaa_source IN LISTS _msaa_sources)
            if(_msaa_source STREQUAL _msaa_relative OR _msaa_source STREQUAL "${slang-rhi_SOURCE_DIR}/${_msaa_relative}")
                list(APPEND _msaa_patched_sources "${_msaa_overlay}")
                math(EXPR _msaa_replaced "${_msaa_replaced} + 1")
            else()
                list(APPEND _msaa_patched_sources "${_msaa_source}")
            endif()
        endforeach()
        if(NOT _msaa_replaced EQUAL 1)
            message(FATAL_ERROR "Slang-RHI MSAA ${_msaa_relative} registration must occur exactly once")
        endif()
        set(_msaa_sources "${_msaa_patched_sources}")
    endforeach()
    set_property(TARGET slang-rhi PROPERTY SOURCES "${_msaa_sources}")
    target_include_directories(slang-rhi PRIVATE "${slang-rhi_SOURCE_DIR}/src/d3d12")
endif()
