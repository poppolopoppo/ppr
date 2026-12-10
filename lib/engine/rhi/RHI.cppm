module;

#include "pP/Macros.h"

#include <slang.h>
#include <slang-com-ptr.h>
#include <slang-com-helper.h>
#include <slang-rhi.h>
#include <slang-rhi/shader-cursor.h>

export module engine.rhi;

import engine.core;
import engine.math;
import engine.shader;
import std;

namespace slang_rhi {
    using namespace rhi;
}

export namespace pP::rhi {
    // ------------------------------------------------------------------
    // frame-work telemetry
    // ------------------------------------------------------------------

    // Thread-local measurement of instrumented engine RHI calls. Native
    // backend internals (swap-chain acquisition, descriptors, upload heaps)
    // are outside this boundary.
    struct FrameGpuActivity {
        std::size_t m_resource_creations{};
        std::size_t m_command_encoder_creations{};
        std::size_t m_completion_waits{};
    };

    [[nodiscard]] FrameGpuActivity frameGpuActivity() noexcept;
    [[nodiscard]] ::slang_rhi::Result countFrameResource(::slang_rhi::Result result) noexcept;
    [[nodiscard]] ::slang_rhi::Result countFrameCommandEncoder(::slang_rhi::Result result) noexcept;
    void countFrameCompletionWait() noexcept;

    // ------------------------------------------------------------------
    // error codes and RHI types
    // ------------------------------------------------------------------

    using errc = shader::errc;

    [[nodiscard]] const std::error_category &error_category() noexcept;

    [[nodiscard]] std::error_code make_error_code(::slang_rhi::Result result) noexcept;

    [[nodiscard]] std::error_code make_error_code(errc error_code) noexcept;

    using Slang::ComPtr;

    using slang_rhi::IRHI;

    using slang_rhi::IAdapter;
    using slang_rhi::IBuffer;
    using slang_rhi::ICommandBuffer;
    using slang_rhi::ICommandEncoder;
    using slang_rhi::ICommandQueue;
    using slang_rhi::IComputePipeline;
    using slang_rhi::IComputePassEncoder;
    using slang_rhi::IDebugCallback;
    using slang_rhi::IDevice;

    using slang_rhi::IFence;
    using slang_rhi::IQueryPool;
    using slang_rhi::QueryPoolDesc;
    using slang_rhi::QueryType;
    using slang_rhi::QueryResultState;
    using slang_rhi::TimestampCalibration;
    using slang_rhi::CpuTimestampDomain;
    using slang_rhi::IHeap;
    using slang_rhi::IInputLayout;
    using slang_rhi::IRenderPipeline;
    using slang_rhi::IShaderObject;
    using slang_rhi::IShaderProgram;
    using slang_rhi::IShaderTable;
    using slang_rhi::ISurface;
    using slang_rhi::ITexture;
    using slang_rhi::ITextureView;
    using slang_rhi::IRenderPassEncoder;

    using slang_rhi::BufferDesc;
    using slang_rhi::BufferOffsetPair;
    using slang_rhi::BufferRange;
    using slang_rhi::BufferUsage;
    using slang_rhi::ClearValue;
    using slang_rhi::ColorClearValue;
    using slang_rhi::ColorTargetDesc;
    using slang_rhi::ComparisonFunc;
    using slang_rhi::ComputePipelineDesc;
    using slang_rhi::DeviceAddress;
    using slang_rhi::DeviceDesc;
    using slang_rhi::DeviceInfo;
    using slang_rhi::DeviceLimits;
    using slang_rhi::DeviceType;

    // ------------------------------------------------------------------
    // 4x scene attachment capabilities
    // ------------------------------------------------------------------

    struct SceneMsaa4Capabilities {
        // Admitted [0,1) texel positions in canonical sample-index order.
        // Zero unless m_standard_sample_locations is true. Explicit component
        // initialization is required for Mango vectors.
        std::array<float2, 4> m_sample_positions{
            float2{0.0f, 0.0f}, float2{0.0f, 0.0f}, float2{0.0f, 0.0f}, float2{0.0f, 0.0f}};

        // The configuration probed; the flags below state what is supported.
        u32 m_sample_count{};
        // Native selector for both the 4x texture and graphics pipeline.
        // Meaningful for the standard pattern when m_standard_sample_locations is true.
        u32 m_sample_quality{};
        bool m_standard_sample_locations{};
        bool m_sample_rate_shading{};
        bool m_sampleable_depth{};
        bool m_indirect_first_instance{};
        bool m_sampled_particle_layers{};
    };

    // Maximum records that may be submitted in one non-counted indirect draw.
    // A device without a proven multi-draw limit uses one record per submission.
    [[nodiscard]] u32 indirectDrawBatchLimit(IDevice &device) noexcept;

    // ------------------------------------------------------------------
    // device-local memory budget
    // ------------------------------------------------------------------

    struct DeviceLocalMemoryBudget {
        u64 m_budget{};
        u64 m_usage{};
    };

    // Live, process-relative native budget. The driver query can block; keep
    // it at allocation boundaries or in diagnostics. An absent value means
    // the backend cannot report usage.
    [[nodiscard]] std::optional<DeviceLocalMemoryBudget> deviceLocalMemoryBudget(IDevice &device);

    // ------------------------------------------------------------------
    // projection free functions
    // ------------------------------------------------------------------

    [[nodiscard]] float4x4 getOrthoMatrix(float width, float height) noexcept;

    [[nodiscard]] float4x4 getPerspectiveMatrix(float fov, float aspect, float near_, float far_) noexcept;

    /// Profiling/validation seam: the backend queue object behind a command
    /// queue, or nullptr when the backend exposes none. The object is opaque to
    /// engine code and is interpreted only by a profiling adapter; it is valid
    /// only while the device owns the queue and must be queried on the
    /// device-owner lane.
    [[nodiscard]] void *getNativeQueueObject(ICommandQueue &queue) noexcept;

    using slang_rhi::DrawArguments;
    using slang_rhi::Format;
    using slang_rhi::FormatInfo;
    using slang_rhi::FormatKind;
    using slang_rhi::FormatSupport;
    using slang_rhi::IndexFormat;
    using slang_rhi::InputElementDesc;
    using slang_rhi::InputLayoutDesc;
    using slang_rhi::LoadOp;
    using slang_rhi::LinkingStyle;
    using slang_rhi::MemoryType;
    using slang_rhi::PrimitiveTopology;
    using slang_rhi::QueueType;
    using slang_rhi::RenderPassDesc;
    using slang_rhi::RenderPassColorAttachment;
    using slang_rhi::RenderPassDepthStencilAttachment;
    using slang_rhi::RenderPipelineDesc;
    using slang_rhi::RenderState;
    using slang_rhi::ResourceState;
    using slang_rhi::AspectBlendDesc;
    using slang_rhi::Binding;
    using slang_rhi::BlendFactor;
    using slang_rhi::BlendOp;
    using slang_rhi::CpuAccessMode;
    using slang_rhi::CullMode;
    using slang_rhi::Extent3D;
    using slang_rhi::ISampler;
    using slang_rhi::Offset3D;
    using slang_rhi::RenderTargetWriteMask;
    using slang_rhi::Result;
    using slang_rhi::SamplerDesc;
    using slang_rhi::ScissorRect;
    using slang_rhi::ShaderOffset;
    using slang_rhi::SubresourceLayout;
    using slang_rhi::SubresourceRange;
    using slang_rhi::TextureAddressingMode;
    using slang_rhi::TextureDesc;
    using slang_rhi::TextureFilteringMode;
    using slang_rhi::TextureType;
    using slang_rhi::TextureUsage;
    using slang_rhi::TextureViewDesc;
    using slang_rhi::ShaderProgramDesc;
    using slang_rhi::StoreOp;
    using slang_rhi::StructType;
    using slang_rhi::SubresourceData;
    using slang_rhi::SurfaceConfig;
    using slang_rhi::SurfaceInfo;
    using slang_rhi::Viewport;
    using slang_rhi::ShaderCursor;
    using slang_rhi::WindowHandle;

    using slang_rhi::DebugLayerOptions;
    using slang_rhi::DebugMessageSource;
    using slang_rhi::DebugMessageType;
    using slang_rhi::MarkerColor;

    // Descriptor seam: the pass-owned GPU caches bind through these engine.rhi
    // aliases only — app code never reaches past engine.rhi into slang-rhi directly.
    using slang_rhi::DescriptorHandle;
    using slang_rhi::DescriptorHandleAccess;
    using slang_rhi::DescriptorHandleType;
    using slang_rhi::Feature;

    // Indirect seam: draw-indirect argument layouts +
    // fence descriptor. Additive only; the L0 spike proved the call order
    // (args → barrier → bind → draw → submit → waitOnHost → readback).
    // L2b adds the submit-with-fence descriptor (ComputePipelineDesc rides
    // alphabetical above).
    using slang_rhi::FenceDesc;
    using slang_rhi::SubmitDesc;
    // kTimeoutInfinite cannot be re-exported with a using-declaration:
    // slang-rhi declares it as a constexpr global (internal linkage), so
    // name it here instead. Same type and value as the pinned slang-rhi
    // (out/cpm_cache/slang-rhi/3bae/include/slang-rhi.h) — infinite host
    // wait for waitForFences.
    inline constexpr u64 kTimeoutInfinite{0xFFFFFFFFFFFFFFFFu};
    using slang_rhi::IndirectDispatchArguments;
    using slang_rhi::IndirectDrawArguments;
    using slang_rhi::IndirectDrawIndexedArguments;

    // Bindless heap budget: create-time only; changing counts later means
    // device recreation (no update API).
    inline constexpr u32 kBindlessTextureBudget{4096u};
    inline constexpr u32 kBindlessCombinedBudget{4096u};
    inline constexpr u32 kBindlessSamplerBudget{128u};
    inline constexpr u32 kBindlessBufferBudget{1024u};

    using slang_rhi::getFormatInfo;
    using slang_rhi::getTextureDimension;
}

export namespace Slang {
    using pP::shader::make_error_code;
}

export namespace pP {
    using Slang::make_error_code;

    // ------------------------------------------------------------------
    // rhi service
    // ------------------------------------------------------------------

    class IRhiService : public IService {
    public:
        [[nodiscard]] static safe_ptr<IRhiService> get() noexcept;

        [[nodiscard]] virtual std::error_code initialize(
            rhi::DeviceType device_type, IShaderService &shader_service) = 0;

        /// Opt-in GPU-assisted validation for the next initialize() call.
        /// Default off; meaningful only where the debug block compiles
        /// (PPR_ENABLE_DEBUG) — accepted and ignored in Release.
        virtual void setCoreValidation(bool enabled) noexcept = 0;
        [[nodiscard]] virtual bool isCoreValidationEnabled() const noexcept = 0;
        virtual void setGpuAssistedValidation(bool enabled) noexcept = 0;
        [[nodiscard]] virtual bool isGpuAssistedValidationEnabled() const noexcept = 0;

        [[nodiscard]] virtual std::error_code shutdown() = 0;

        [[nodiscard]] virtual rhi::IRHI &getInstance() const noexcept = 0;

        [[nodiscard]] virtual rhi::IDevice &getDevice() const noexcept = 0;

        [[nodiscard]] virtual rhi::SceneMsaa4Capabilities sceneMsaa4Capabilities() const noexcept = 0;

        // The native sample taken during this device's initialization.
        [[nodiscard]] virtual std::optional<rhi::DeviceLocalMemoryBudget>
        initialDeviceLocalMemoryBudget() const noexcept = 0;

        [[nodiscard]] virtual rhi::Result createRenderPipeline(
            const rhi::RenderPipelineDesc &desc, rhi::IRenderPipeline **outPipeline) = 0;
    };
}
