module;
#include "pP/Macros.h"
#include <slang.h>

module engine.app;

import :renderer.frame_fence;
import :renderer.types;
import :renderer.world_lighting;
import :renderer.world_lighting_pass;

import engine.core;
import engine.math;
import engine.rhi;
import engine.shader;
import std;

namespace pP {
    namespace {
        // ------------------------------------------------------------------
        // scalar HRC stage entries
        // ------------------------------------------------------------------

        // Each scalar-HRC stage is its own pipeline. Order matches the dispatch
        // sites in encodeScalar_ and the member array in the pass resources.
        enum EHrcEntry : u32 {
            kHrcEntrySource = 0u,
            kHrcEntryTrace = 1u,
            kHrcEntryUpsweep = 2u,
            kHrcEntrySky = 3u,
            kHrcEntryDown = 4u,
            kHrcEntryDraw = 5u,
            kHrcEntryAccumulate = 6u,
            kHrcEntryFilter = 7u,
            kHrcEntryOctants = 8u,
        };

        inline constexpr std::array<const char *, WorldLightingPass::kHrcEntryCount> kHrcEntryNames{
            "hrcSource", "hrcTrace", "hrcUpsweep", "hrcSky", "hrcDown", "hrcDrawCells", "hrcAccumulate",
            "hrcFilterCells", "hrcOctantBins"};


        // ------------------------------------------------------------------
        // cascade storage and dispatch plumbing
        // ------------------------------------------------------------------

        // Mirrors SourceFrame in assets/shaders/world_lighting_source.slang.
        struct alignas(16) SourceStageFrame {
            u32 m_edge{WorldLightingPass::kWorldEdge};
            u32 m_reserved0{};
            u32 m_status_record{};
            u32 m_reserved{};
        };

        static_assert(sizeof(SourceStageFrame) == 16u and alignof(SourceStageFrame) == 16u);
        static_assert(PPR_OFFSETOF(SourceStageFrame, m_status_record) == 8u);

        // Mirrors CascadeFrame in assets/shaders/world_lighting_cascade.slang.
        struct alignas(16) CascadeStageFrame {
            u32 m_level{};
            u32 m_frame_low{};
            u32 m_frame_high{};
            i32 m_sky_hour{-1};
            u32 m_status_record{};
            u32 m_reserved[3]{};
        };

        static_assert(sizeof(CascadeStageFrame) == 32u and alignof(CascadeStageFrame) == 16u);
        static_assert(PPR_OFFSETOF(CascadeStageFrame, m_frame_low) == 4u);
        static_assert(PPR_OFFSETOF(CascadeStageFrame, m_frame_high) == 8u);
        static_assert(PPR_OFFSETOF(CascadeStageFrame, m_sky_hour) == 12u);
        static_assert(PPR_OFFSETOF(CascadeStageFrame, m_status_record) == 16u);

        // Mirrors FineFrame in assets/shaders/world_lighting_fine.slang.
        struct alignas(16) FineStageFrame {
            u32 m_frame_low{};
            u32 m_frame_high{};
            u32 m_fine_edge{lighting::kFineCHEdge};
            u32 m_status_record{};
            float m_current_weight{};
            u32 m_first_field{};
            u32 m_reserved0{};
            u32 m_reserved1{};
        };

        static_assert(sizeof(FineStageFrame) == 32u and alignof(FineStageFrame) == 16u);
        static_assert(PPR_OFFSETOF(FineStageFrame, m_frame_high) == 4u);
        static_assert(PPR_OFFSETOF(FineStageFrame, m_fine_edge) == 8u);
        static_assert(PPR_OFFSETOF(FineStageFrame, m_status_record) == 12u);

        enum class EHrcStage : u32 {
            trace,
            up,
            sky,
            down,
            draw,
            filter,
            batch_reduce,
            source
        };

        struct alignas(16) HrcStageFrame {
            u32 m_edge{WorldLightingPass::kWorldEdge};
            u32 m_level{};
            u32 m_quadrant{};
            EHrcStage m_stage{};
            u32 m_offset{};
            u32 m_adjacent{};
            u32 m_status{};
            i32 m_sky_hour{-1};
            u32 m_scene{0u};
            float m_cell_size_m{1.0f};
            u32 m_uniform_sky{};
            u32 m_batch_interval_stride{};
            // Batched quadrant selection: base + stride * tid.z. The full solve
            // uses 0/1; an opposite pair uses base 0 or 1 with stride 2.
            u32 m_quadrant_base{};
            u32 m_quadrant_stride{1u};
            u32 m_capture_octants{};
            u32 m_bridge_arm{};
        };

        static_assert(sizeof(HrcStageFrame) == 64u and alignof(HrcStageFrame) == 16u);
        static_assert(PPR_OFFSETOF(HrcStageFrame, m_offset) == 16u and PPR_OFFSETOF(HrcStageFrame, m_scene) == 32u);
        static_assert(
            PPR_OFFSETOF(HrcStageFrame, m_cell_size_m) == 36u and
            PPR_OFFSETOF(HrcStageFrame, m_uniform_sky) == 40u and
            PPR_OFFSETOF(HrcStageFrame, m_batch_interval_stride) == 44u and
            PPR_OFFSETOF(HrcStageFrame, m_quadrant_base) == 48u and
            PPR_OFFSETOF(HrcStageFrame, m_quadrant_stride) == 52u and
            PPR_OFFSETOF(HrcStageFrame, m_capture_octants) == 56u and
            PPR_OFFSETOF(HrcStageFrame, m_bridge_arm) == 60u);

        constexpr u32 kHrcTop = WorldLightingPass::kHrcTop;
        constexpr u32 kHrcIntervalStride = 12u;
        constexpr u32 kHrcRadianceStride = 8u;
        constexpr u32 kHrcScalarStride = 12u;

        [[nodiscard]] constexpr u32 hrcLevelRecords(const u32 level, const bool intervals) noexcept {
            return ((WorldLightingPass::kWorldEdge / 2u) >> level) *
                   WorldLightingPass::kWorldEdge *
                   ((2u << level) + u32(intervals));
        }

        constexpr auto kHrcOffsets = [] {
            std::array<u32, kHrcTop + 2u> offsets{};
            for (u32 level = 0u; level <= kHrcTop; ++level) {
                offsets[level + 1u] = offsets[level] + hrcLevelRecords(level, true);
            }
            return offsets;
        }();
        static_assert(PPR_OFFSETOF(FineStageFrame, m_current_weight) == 16u);
        static_assert(PPR_OFFSETOF(FineStageFrame, m_first_field) == 20u);

        rhi::BufferRange transportRange(rhi::IBuffer *const buffer) noexcept {
            return {.offset = 0u, .size = buffer->getDesc().size};
        }

        std::error_code transportStorageBuffer(
            rhi::IDevice &device, const u64 bytes, const u32 stride, const void *const initial,
            rhi::ComPtr<rhi::IBuffer> &result, const char *const label, const bool copy_destination = false) {
            rhi::BufferDesc desc{};
            desc.size = bytes;
            desc.elementSize = stride;
            desc.memoryType = rhi::MemoryType::DeviceLocal;
            u32 usage = static_cast<u32>(rhi::BufferUsage::ShaderResource) |
                        static_cast<u32>(rhi::BufferUsage::UnorderedAccess) |
                        static_cast<u32>(rhi::BufferUsage::CopySource);
            if (copy_destination) {
                // Only the fine fields need an upload seam so tests can
                // prime one record; other transport storage is never copied to.
                usage |= static_cast<u32>(rhi::BufferUsage::CopyDestination);
            }
            desc.usage = static_cast<rhi::BufferUsage>(usage);
            desc.defaultState = rhi::ResourceState::UnorderedAccess;
            desc.label = label;
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, device.createBuffer(desc, initial, result.writeRef()));
            return {};
        }

        std::error_code transportJumpTexture(
            rhi::IDevice &device, rhi::ComPtr<rhi::ITexture> &result, const char *const label) {
            const u32 edge = WorldLightingPass::kWorldEdge;
            std::vector<u8> poison(static_cast<std::size_t>(edge) * edge, 0xffu);
            const rhi::SubresourceData initial{poison.data(), static_cast<u64>(edge), static_cast<u64>(edge) * edge};

            rhi::TextureDesc desc{};
            desc.type = rhi::TextureType::Texture2D;
            desc.size = {edge, edge, 1u};
            desc.arrayLength = 1u;
            desc.mipCount = 1u;
            desc.format = rhi::Format::R8Uint;
            desc.usage = static_cast<rhi::TextureUsage>(
                static_cast<u32>(rhi::TextureUsage::ShaderResource) |
                static_cast<u32>(rhi::TextureUsage::UnorderedAccess) |
                static_cast<u32>(rhi::TextureUsage::CopySource));
            desc.defaultState = rhi::ResourceState::UnorderedAccess;
            desc.label = label;
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, device.createTexture(desc, &initial, result.writeRef()));
            return {};
        }
    }

    // ------------------------------------------------------------------
    // acceleration resource ownership
    // ------------------------------------------------------------------

    std::error_code WorldLightingPass::ensureTransportResources_(rhi::IDevice &device) {
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, m_resources ? std::error_code{} : std::make_error_code(std::errc::not_connected));

        auto &resources = *m_resources;
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, resources.m_transport_programs[0u].m_program
                               ? std::error_code{}
                               : std::make_error_code(std::errc::not_connected));

        // Initial contents are deliberately invalid: every record is rewritten
        // each frame, so a missed write can never masquerade as a valid empty
        // domain. Creation happens once per world, not per frame.
        for (u32 slot = 0u; slot < kStatusRingSize; ++slot) {
            auto &attempt = resources.m_status[slot];
            if (not attempt.m_visibility) {
                const std::vector<u8> mask_poison(kVisibilityBufferBytes, 0xffu);
                PPR_RETURN_ERROR_ON_FAIL(
                    WorldLighting,
                    transportStorageBuffer(
                        device, kVisibilityBufferBytes, static_cast<u32>(sizeof(lighting::VisibilityRecord)),
                        mask_poison.data(), attempt.m_visibility, "world-lighting visibility masks"));
            }

            if (not attempt.m_jump) {
                PPR_RETURN_ERROR_ON_FAIL(
                    WorldLighting, transportJumpTexture(device, attempt.m_jump, "world-lighting jump table"));
            }

            for (u32 entry = 0u; entry < kTransportEntryCount; ++entry) {
                if (resources.m_transport_roots[entry][slot]) {
                    continue;
                }

                PPR_RETURN_ERROR_ON_FAIL(
                    WorldLighting, device.createRootShaderObject(
                                       resources.m_transport_programs[entry].m_program,
                                       resources.m_transport_roots[entry][slot].writeRef()));
            }
        }

        if (resources.m_transport == EWorldLightingTransport::scalar_hrc_pilot) {
            return ensureScalarResources_(device);
        }

        return ensureCascadeResources_(device);
    }

    // ------------------------------------------------------------------
    // full-domain acceleration encoding
    // ------------------------------------------------------------------

    std::error_code WorldLightingPass::encodeAcceleration_(const PreRenderContext &context) {
        auto &resources = *m_resources;
        auto &attempt = resources.m_status[resources.m_attempt_slot];
        rhi::ICommandEncoder &encoder = context.m_encoder;

        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, attempt.m_visibility and attempt.m_jump and resources.m_resolved
                               ? std::error_code{}
                               : std::make_error_code(std::errc::not_connected));

        // The projection wrote every resolved cell immediately before this
        // sequence; the transition orders those writes before the visibility
        // read.
        encoder.setBufferState(resources.m_resolved, rhi::ResourceState::ShaderResource);
        encoder.setBufferState(attempt.m_visibility, rhi::ResourceState::UnorderedAccess);
        encoder.setTextureState(attempt.m_jump, rhi::ResourceState::UnorderedAccess);

        const auto dispatch = [&](const u32 entry, const u32 groups_x, const u32 groups_y) -> std::error_code {
            auto &root = *resources.m_transport_roots[entry][resources.m_attempt_slot];
            rhi::ShaderCursor cursor{&root};

            const auto bind = [&](const char *const name, rhi::IBuffer *const buffer) -> std::error_code {
                PPR_RETURN_ERROR_ON_FAIL(
                    WorldLighting, cursor[name].setBinding(rhi::Binding(buffer, transportRange(buffer))));
                return {};
            };

            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind("g_resolved_cells", resources.m_resolved));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind("g_visuals", attempt.m_inputs.m_visible_materials));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind("g_visibility", attempt.m_visibility));
            if (entry == 1u) {
                PPR_RETURN_ERROR_ON_FAIL(WorldLighting, cursor["g_jump"].setBinding(rhi::Binding(attempt.m_jump)));
            }

            auto *const pass = encoder.beginComputePass();
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, pass != nullptr ? std::error_code{} : std::make_error_code(std::errc::io_error));
            {
                PPR_DEFER {
                    pass->end();
                };
                pass->bindPipeline(resources.m_transport_programs[entry].m_pipeline, &root);
                pass->dispatchCompute(groups_x, groups_y, 1u);
            }

            return {};
        };

        // One 32x32-group dispatch writes all three levels; the first 4x4
        // threads own the tile-local reduction, so no inter-group ordering or
        // global clear exists.
        {
            encoder.pushDebugGroup("WorldLighting.Visibility", {});
            PPR_DEFER {
                encoder.popDebugGroup();
            };
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, dispatch(0u, kWorldEdge / 32u, kWorldEdge / 32u));
        }

        // Visibility write -> jump read dependency. The jump dispatch reads at
        // most three masks per native cell and writes exactly one R8_UINT texel.
        encoder.globalBarrier();
        {
            encoder.pushDebugGroup("WorldLighting.Jump", {});
            PPR_DEFER {
                encoder.popDebugGroup();
            };
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, dispatch(1u, kWorldEdge / 16u, kWorldEdge / 16u));
        }

        // Jump write -> trace read dependency. Coarse/fine tracing binds both
        // allocations as SRVs; the next attempt's writer can only reuse this
        // slot after this submission and its readers completed.
        encoder.globalBarrier();
        encoder.setBufferState(attempt.m_visibility, rhi::ResourceState::ShaderResource);
        encoder.setTextureState(attempt.m_jump, rhi::ResourceState::ShaderResource);
        return {};
    }

    // ------------------------------------------------------------------
    // cascade storage ownership
    // ------------------------------------------------------------------

    std::error_code WorldLightingPass::ensureCascadeResources_(rhi::IDevice &device) {
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, m_resources ? std::error_code{} : std::make_error_code(std::errc::not_connected));

        auto &resources = *m_resources;
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, resources.m_cascade_programs[0u].m_program and resources.m_fine_programs[0u].m_program
                               ? std::error_code{}
                               : std::make_error_code(std::errc::not_connected));

        // Creation-time zero contents are the approved cold start: an unvisited
        // interval has zero radiance and zero transmittance, never vacuum, and
        // source cells start black. None of these is reallocated per frame.
        if (not resources.m_cascades) {
            const std::vector<u8> zero(kCascadeBufferBytes, 0u);
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, transportStorageBuffer(
                                   device, kCascadeBufferBytes, static_cast<u32>(sizeof(lighting::PackedInterval)),
                                   zero.data(), resources.m_cascades, "world-lighting coarse cascade intervals"));
        }

        if (not resources.m_source) {
            const std::vector<u8> zero(kSourceCellBytes, 0u);
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, transportStorageBuffer(
                                   device, kSourceCellBytes, static_cast<u32>(sizeof(u32)), zero.data(),
                                   resources.m_source, "world-lighting cached source"));
        }

        for (auto &field: resources.m_fine_ch) {
            if (field) {
                continue;
            }

            const std::vector<u8> zero(kFineCHBytes, 0u);
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, transportStorageBuffer(
                                   device, kFineCHBytes, static_cast<u32>(sizeof(lighting::PackedCH)), zero.data(),
                                   field, "world-lighting fine CH field", true));
        }

        for (u32 slot = 0u; slot < kStatusRingSize; ++slot) {
            for (u32 entry = 0u; entry < kCascadeEntryCount; ++entry) {
                if (resources.m_cascade_roots[entry][slot]) {
                    continue;
                }

                PPR_RETURN_ERROR_ON_FAIL(
                    WorldLighting, device.createRootShaderObject(
                                       resources.m_cascade_programs[entry].m_program,
                                       resources.m_cascade_roots[entry][slot].writeRef()));
            }

            for (u32 entry = 0u; entry < kFineEntryCount; ++entry) {
                if (resources.m_fine_roots[entry][slot]) {
                    continue;
                }

                PPR_RETURN_ERROR_ON_FAIL(
                    WorldLighting,
                    device.createRootShaderObject(
                        resources.m_fine_programs[entry].m_program, resources.m_fine_roots[entry][slot].writeRef()));
            }
        }

        return {};
    }

    // ------------------------------------------------------------------
    // scalar pilot resources and sweep
    // ------------------------------------------------------------------

    std::error_code WorldLightingPass::preflightScalarPilot_(rhi::IDevice &device) const {
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, device.getDeviceType() == rhi::DeviceType::Vulkan
                               ? std::error_code{}
                               : std::make_error_code(std::errc::operation_not_supported));

        // The RHI exposes descriptor counts but not the backing bytes of its
        // retained descriptor and bindless pools. The owner explicitly
        // authorized a bounded pilot allowance for that shared RHI overhead;
        // it is charged to the total-pass ledger and is not a production
        // accounting result. The ledger test asserts the resulting bound.
        PPR_LOG(
            WorldLighting, info, "scalar HRC pilot admitted under the owner-authorized shared RHI binding allowance",
            {{"allowance_bytes", WorldLightingPass::kHrcSharedBindingAllowanceBytes}});
        return {};
    }

    std::error_code WorldLightingPass::ensureScalarResources_(rhi::IDevice &device) {
        auto &resources = *m_resources;
        const bool entries_ready = std::all_of(
            resources.m_hrc_programs.begin(), resources.m_hrc_programs.end(),
            [](const ProjectionProgram &program) { return program.m_pipeline != nullptr; });
        if (not entries_ready) {
            shader::SharedModule module{};
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting,
                m_shaders->loadModuleFromFile(
                    m_root / "shaders" / "world_lighting_hrc.slang", "world_lighting_hrc", module.writeRef()));

            for (u32 entry = 0u; entry < kHrcEntryNames.size(); ++entry) {
                ProjectionProgram &compiled = resources.m_hrc_programs[entry];
                if (compiled.m_pipeline) {
                    continue;
                }

                shader::ComPtr<slang::IEntryPoint> point{};
                const SlangResult found = module->findEntryPointByName(kHrcEntryNames[entry], point.writeRef());
                if (found < 0) {
                    PPR_LOG(
                        WorldLighting, error, "HRC stage entry missing",
                        {{"entry", kHrcEntryNames[entry]}, {"result", static_cast<i64>(found)}});
                }
                PPR_RETURN_ERROR_ON_FAIL(WorldLighting, found);

                slang::IComponentType *points[]{point.get()};
                rhi::ShaderProgramDesc program{};
                program.linkingStyle = rhi::LinkingStyle::SingleProgram;
                program.slangGlobalScope = module.get();
                program.slangEntryPoints = points;
                program.slangEntryPointCount = 1u;
                shader::Diagnose diagnostics;
                PPR_RETURN_ERROR_ON_FAIL(
                    WorldLighting,
                    device.createShaderProgram(program, compiled.m_program.writeRef(), diagnostics.writeRef()));

                rhi::ComputePipelineDesc pipeline{};
                pipeline.program = compiled.m_program;
                PPR_RETURN_ERROR_ON_FAIL(
                    WorldLighting, device.createComputePipeline(pipeline, compiled.m_pipeline.writeRef()));
            }
        }

        for (auto &attempt: resources.m_status) {
            if (attempt.m_hrc_timing) {
                continue;
            }

            rhi::QueryPoolDesc queries{};
            queries.type = rhi::QueryType::Timestamp;
            queries.count = 2u * WorldLightingPass::kHrcTimingPairCount;
            queries.label = "HRC pass timings";
            const std::error_code error = make_error_code(
                device.createQueryPool(queries, attempt.m_hrc_timing.writeRef()));
            if (error) {
                // Timing is optional: an unsupported timestamp pool must not
                // disable the lighting transport.
                attempt.m_hrc_timing.setNull();
                PPR_LOG_WARNING_ON_FAIL(WorldLighting, error);
            }
        }

        if (not resources.m_hrc_bridge_program.m_pipeline) {
            shader::SharedModule module{};
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting,
                m_shaders->loadModuleFromFile(
                    m_root / "shaders" / "world_lighting_hrc.slang", "world_lighting_hrc", module.writeRef()));
            shader::ComPtr<slang::IEntryPoint> point{};
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, module->findEntryPointByName("hrcBridgeCH", point.writeRef()));

            slang::IComponentType *points[]{point.get()};
            rhi::ShaderProgramDesc program{};
            program.linkingStyle = rhi::LinkingStyle::SingleProgram;
            program.slangGlobalScope = module.get();
            program.slangEntryPoints = points;
            program.slangEntryPointCount = 1u;
            ProjectionProgram compiled{};
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, device.createShaderProgram(program, compiled.m_program.writeRef()));

            rhi::ComputePipelineDesc pipeline{};
            pipeline.program = compiled.m_program;
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, device.createComputePipeline(pipeline, compiled.m_pipeline.writeRef()));
            resources.m_hrc_bridge_program = std::move(compiled);
        }

        const auto storage = [&](rhi::ComPtr<rhi::IBuffer> &target, const u64 bytes, const u32 stride,
                                 const char *const label) -> std::error_code {
            if (target) {
                return {};
            }

            return transportStorageBuffer(device, bytes, stride, nullptr, target, label);
        };
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, storage(resources.m_source, kSourceCellBytes, sizeof(u32), "HRC GPU-written source"));
        // The reference batches all four rotations (and both parities) in one
        // grid. The production shape therefore holds four interval pyramids,
        // four radiance planes per ping-pong buffer, and one four-quadrant draw
        // accumulator plus its resolved copy.
        constexpr u64 kHrcQuadrants = 4u;
        constexpr u64 kHrcAccumulatorPlanes = kHrcQuadrants + 1u;
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, storage(
                               resources.m_hrc_intervals, kHrcQuadrants * u64(kHrcOffsets.back()) * kHrcIntervalStride,
                               kHrcIntervalStride, "HRC interval pyramid"));
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, storage(
                               resources.m_hrc_draw, kHrcAccumulatorPlanes * u64(kCellCount) * kHrcScalarStride,
                               kHrcScalarStride, "HRC native accumulator"));
        const std::vector<u8> zero_ch(WorldLightingPass::kFineCHBytes, 0u);
        for (u32 field = 0u; field < 2u; ++field) {
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting,
                storage(
                    resources.m_hrc_radiance[field], kHrcQuadrants * u64(kCellCount) * kHrcRadianceStride,
                    kHrcRadianceStride, "HRC down-sweep radiance"));
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, storage(
                                   resources.m_hrc_outputs[field], u64(kCellCount) * kHrcScalarStride, kHrcScalarStride,
                                   "HRC scalar publication"));
            if (not resources.m_fine_ch[field]) {
                PPR_RETURN_ERROR_ON_FAIL(
                    WorldLighting, transportStorageBuffer(
                                       device, WorldLightingPass::kFineCHBytes, sizeof(lighting::PackedCH),
                                       zero_ch.data(), resources.m_fine_ch[field], "HRC scalar CH bridge"));
            }
        }

        if (not resources.m_hrc_octants) {
            const u64 octant_bytes = 8u * u64(WorldLightingPass::kCellCount) * kHrcScalarStride;
            const std::vector<u8> zero_octants(static_cast<std::size_t>(octant_bytes), 0u);
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, transportStorageBuffer(
                                   device, octant_bytes, kHrcScalarStride, zero_octants.data(), resources.m_hrc_octants,
                                   "HRC diagnostic octants"));
            const u64 probe_octant_bytes = u64(WorldLightingPass::kFineCHEdge) * WorldLightingPass::kFineCHEdge * 32u;
            const std::vector<u8> zero_probe(static_cast<std::size_t>(probe_octant_bytes), 0u);
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, transportStorageBuffer(
                                   device, probe_octant_bytes, 32u, zero_probe.data(), resources.m_hrc_probe_octants,
                                   "HRC octant bins"));

            const u64 l6_records = u64((WorldLightingPass::kWorldEdge / 2u) >> 6u) *
                                   WorldLightingPass::kWorldEdge *
                                   128u;
            const u64 l6_bytes = 4u * l6_records * 8u;
            const std::vector<u8> zero_l6(static_cast<std::size_t>(l6_bytes), 0u);
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting,
                transportStorageBuffer(
                    device, l6_bytes, 8u, zero_l6.data(), resources.m_hrc_l6, "HRC diagnostic level-6 radiance"));
        }

        if (not resources.m_hrc_bins[0u]) {
            const u64 bin_stride = 4u * sizeof(u32);
            const u64 bin_bytes = u64(WorldLightingPass::kFineCHEdge) * WorldLightingPass::kFineCHEdge * bin_stride;
            const std::vector<u8> zero_bins(static_cast<std::size_t>(bin_bytes), 0u);
            for (u32 field = 0u; field < 2u; ++field) {
                PPR_RETURN_ERROR_ON_FAIL(
                    WorldLighting, transportStorageBuffer(
                                       device, bin_bytes, static_cast<u32>(bin_stride), zero_bins.data(),
                                       resources.m_hrc_bins[field], "HRC four-bin field"));
            }
        }

        if (not resources.m_hrc_cones) {
            std::array<float, (4u << kHrcTop) - 2u> widths{};
            for (u32 count = 2u; count <= (2u << kHrcTop); count *= 2u) {
                const float half = 0.5f * static_cast<float>(count);
                for (u32 dir = 0u; dir < count; ++dir) {
                    const float lo = (static_cast<float>(dir) - half) / half;
                    widths[count - 2u + dir] = std::atan(lo + 1.0f / half) - std::atan(lo);
                }
            }

            // Directly mapped upload memory: this small read-only table does
            // not stage a copy in the device-local upload heap.
            rhi::BufferDesc desc{};
            desc.size = sizeof(widths);
            desc.elementSize = sizeof(float);
            desc.memoryType = rhi::MemoryType::Upload;
            desc.usage = rhi::BufferUsage::ShaderResource;
            desc.defaultState = rhi::ResourceState::ShaderResource;
            desc.label = "HRC cone weights (host-visible)";
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, device.createBuffer(desc, widths.data(), resources.m_hrc_cones.writeRef()));
        }

        return {};
    }

    std::error_code WorldLightingPass::encodeScalar_(const PreRenderContext &context, const WorldLightingFrame &frame) {
        auto &resources = *m_resources;
        auto &attempt = resources.m_status[resources.m_attempt_slot];
        auto &encoder = context.m_encoder;

        // One root per stage entry. Each program declares only the resources its
        // own call graph reads, so bindings are applied where present.
        std::array<rhi::ComPtr<rhi::IShaderObject>, kHrcEntryCount> roots{};
        for (u32 entry = 0u; entry < roots.size(); ++entry) {
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, context.m_device.createRootShaderObject(
                                   resources.m_hrc_programs[entry].m_program, roots[entry].writeRef()));
        }

        const auto bind = [&](rhi::IShaderObject *const root, const char *const name,
                              rhi::IBuffer *const buffer) -> std::error_code {
            const rhi::ShaderCursor entry = rhi::ShaderCursor{root}[name];
            if (not entry.isValid()) {
                return {};
            }
            return make_error_code(entry.setBinding(rhi::Binding(buffer, transportRange(buffer))));
        };
        if (attempt.m_hrc_timing) {
            const std::error_code error = make_error_code(
                attempt.m_hrc_timing->reset(0u, 2u * WorldLightingPass::kHrcTimingPairCount));
            if (error) {
                // Timing is optional; a pool that cannot be reset is disabled
                // instead of failing the lighting submission.
                attempt.m_hrc_timing.setNull();
                PPR_LOG_WARNING_ON_FAIL(WorldLighting, error);
            }
        }

        auto *const candidate = resources.m_hrc_outputs[resources.m_hrc_read ^ 1u].get();
        encoder.setBufferState(candidate, rhi::ResourceState::UnorderedAccess);
        encoder.setBufferState(resources.m_source, rhi::ResourceState::UnorderedAccess);
        encoder.setBufferState(attempt.m_status, rhi::ResourceState::UnorderedAccess);
        encoder.setBufferState(resources.m_resolved, rhi::ResourceState::ShaderResource);
        encoder.setBufferState(resources.m_scratch[1u], rhi::ResourceState::ShaderResource);
        encoder.setBufferState(resources.m_scratch[2u], rhi::ResourceState::ShaderResource);
        encoder.setBufferState(attempt.m_inputs.m_visible_materials, rhi::ResourceState::ShaderResource);
        encoder.setBufferState(attempt.m_inputs.m_source_materials, rhi::ResourceState::ShaderResource);
        encoder.setBufferState(attempt.m_inputs.m_thermal_lut, rhi::ResourceState::ShaderResource);
        rhi::IBuffer *const prior_ch = acceptedFineCH_();
        encoder.setBufferState(prior_ch, rhi::ResourceState::ShaderResource);
        for (auto &root: roots) {
            rhi::IShaderObject *const object = root.get();
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind(object, "g_fine_ch", prior_ch));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind(object, "g_hrc_fine_bins", acceptedHrcBins_()));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind(object, "g_hrc_intervals", resources.m_hrc_intervals));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind(object, "g_hrc_accumulator", resources.m_hrc_draw));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind(object, "g_hrc_result", candidate));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind(object, "g_hrc_source", resources.m_source));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind(object, "g_hrc_cones", resources.m_hrc_cones));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind(object, "g_numeric_status", attempt.m_status));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind(object, "g_resolved_cells", resources.m_resolved));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind(object, "g_visuals", attempt.m_inputs.m_visible_materials));
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, bind(object, "g_source_materials", attempt.m_inputs.m_source_materials));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind(object, "g_thermal_lut", attempt.m_inputs.m_thermal_lut));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind(object, "g_cell_fill", resources.m_scratch[2u]));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind(object, "g_best_row", resources.m_scratch[1u]));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind(object, "g_hrc_octants", resources.m_hrc_octants));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind(object, "g_hrc_octant_bins", resources.m_hrc_probe_octants));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind(object, "g_hrc_l6_out", resources.m_hrc_l6));
        }

        u32 write = 0u;
        const auto dispatch = [&](const u32 entry, const HrcStageFrame &stage, const u32 records, const u32 planes,
                                  const bool order_all_writes, const u32 timing_pair) -> std::error_code {
            const char *label = "WorldLighting.Hrc";
            switch (stage.m_stage) {
                case EHrcStage::source: label = "WorldLighting.Hrc.Source"; break;
                case EHrcStage::trace: label = "WorldLighting.Hrc.Trace"; break;
                case EHrcStage::up: label = "WorldLighting.Hrc.Up"; break;
                case EHrcStage::sky: label = "WorldLighting.Hrc.Sky"; break;
                case EHrcStage::down: label = "WorldLighting.Hrc.Down"; break;
                case EHrcStage::draw: label = "WorldLighting.Hrc.Draw"; break;
                case EHrcStage::batch_reduce: label = "WorldLighting.Hrc.Accumulate"; break;
                case EHrcStage::filter: label = "WorldLighting.Hrc.Filter"; break;
            }
            encoder.pushDebugGroup(label, {});
            PPR_DEFER {
                encoder.popDebugGroup();
            };

            rhi::IShaderObject *const root = roots[entry].get();
            rhi::ShaderCursor constants{};
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, rhi::ShaderCursor{root}["g_hrc_stage"].getDereferenced(constants));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, constants.setData(&stage, sizeof(stage)));
            auto *const in = resources.m_hrc_radiance[write ^ 1u].get();
            auto *const out = resources.m_hrc_radiance[write].get();
            encoder.setBufferState(in, rhi::ResourceState::ShaderResource);
            encoder.setBufferState(out, rhi::ResourceState::UnorderedAccess);
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind(root, "g_hrc_r_in", in));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind(root, "g_hrc_r_out", out));

            if (attempt.m_hrc_timing) {
                encoder.writeTimestamp(attempt.m_hrc_timing, 2u * timing_pair);
            }
            auto *const pass = encoder.beginComputePass();
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, pass != nullptr ? std::error_code{} : std::make_error_code(std::errc::io_error));
            pass->bindPipeline(resources.m_hrc_programs[entry].m_pipeline, root);
            pass->dispatchCompute((records + 63u) / 64u, 1u, planes);
            pass->end();
            if (attempt.m_hrc_timing) {
                encoder.writeTimestamp(attempt.m_hrc_timing, 2u * timing_pair + 1u);
            }
            if (order_all_writes) {
                // Required only where the next dispatch reads a location this one
                // wrote through a buffer that keeps one state across the step
                // (the interval pyramid and the native accumulator). The
                // down-sweep only hands radiance to the next level through the
                // ping-pong transition, which already orders it.
                encoder.globalBarrier();
            }
            return {};
        };

        const hal::ProfileScope sweep{"App.Pass.WorldLighting.HrcScalar"};
        encoder.pushDebugGroup("WorldLighting.HrcScalar", {});
        PPR_DEFER {
            encoder.popDebugGroup();
        };
        // Time slicing: the first accepted solve after a world/transport change
        // is full so all four planes are seeded; afterwards one quadrant is
        // solved per accepted attempt, rotating 0-3. The DC sum stays populated
        // because the other three planes keep their published values.
        const bool full_solve = resources.m_hrc_quadrant_cold > 0u;
        const u32 directional_planes = full_solve ? 4u : 1u;
        HrcStageFrame stage{
            .m_stage = EHrcStage::source,
            .m_status = kNumericStageSource,
            .m_sky_hour = frame.m_sky_hour,
            .m_scene = 0u,
            .m_cell_size_m = frame.m_cell_size_m,
            .m_quadrant_base = full_solve ? 0u : resources.m_hrc_quadrant,
            .m_quadrant_stride = 1u,
            .m_capture_octants = 1u,
            .m_bridge_arm = frame.m_bridge_arm};
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, dispatch(kHrcEntrySource, stage, kCellCount, 1u, false, kHrcTimingSource));
        // The source stage only hands its writes to later readers through the
        // transition below, which already orders them.
        encoder.setBufferState(resources.m_source, rhi::ResourceState::ShaderResource);

        // Reference dispatch strategy: one dispatch covers all four rotations
        // (both parities are rows of the same grid) for a level. The source,
        // final quadrant accumulation and native filter are single-plane.
        stage.m_batch_interval_stride = kHrcOffsets.back();
        stage.m_status = kNumericStageTerminal;
        for (u32 level = 0u; level <= kHrcTop; ++level) {
            stage.m_level = level;
            stage.m_stage = level < 2u ? EHrcStage::trace : EHrcStage::up;
            stage.m_offset = kHrcOffsets[level];
            stage.m_adjacent = level != 0u ? kHrcOffsets[level - 1u] : 0u;
            const bool trace = level < 2u;
            const u32 entry = trace ? kHrcEntryTrace : kHrcEntryUpsweep;
            const u32 timing_pair = trace ? kHrcTimingTraceFirst + level : kHrcTimingUpsweepFirst + (level - 2u);
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting,
                dispatch(entry, stage, hrcLevelRecords(level, true), directional_planes, true, timing_pair));
        }

        stage.m_stage = EHrcStage::sky;
        stage.m_status = kNumericStageCascade;
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting,
            dispatch(kHrcEntrySky, stage, hrcLevelRecords(kHrcTop, false), directional_planes, false, kHrcTimingSky));
        for (u32 reverse = kHrcTop; reverse != 0u; --reverse) {
            const u32 level = reverse - 1u;
            write ^= 1u;
            stage.m_level = level;
            stage.m_stage = EHrcStage::down;
            stage.m_offset = kHrcOffsets[level];
            stage.m_adjacent = kHrcOffsets[level + 1u];
            const u32 timing_pair = kHrcTimingDownFirst + (kHrcTop - 1u - level);
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting,
                dispatch(kHrcEntryDown, stage, hrcLevelRecords(level, false), directional_planes, false, timing_pair));
        }

        write ^= 1u;
        stage.m_stage = EHrcStage::draw;
        stage.m_status = kNumericStageFine;
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, dispatch(kHrcEntryDraw, stage, kCellCount, directional_planes, true, kHrcTimingDraw));

        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, dispatch(
                               kHrcEntryOctants, stage, WorldLightingPass::kFineCHEdge * WorldLightingPass::kFineCHEdge,
                               1u, false, kHrcTimingOctants));

        stage.m_stage = EHrcStage::batch_reduce;
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, dispatch(kHrcEntryAccumulate, stage, kCellCount, 1u, true, kHrcTimingAccumulate));

        stage.m_stage = EHrcStage::filter;
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, dispatch(kHrcEntryFilter, stage, kCellCount, 1u, false, kHrcTimingFilter));

        // Publish a DC-only order-4 CH record so the existing visible material
        // and background readers can display the scalar pilot.
        rhi::ComPtr<rhi::IShaderObject> bridge_root{};
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting,
            context.m_device.createRootShaderObject(resources.m_hrc_bridge_program.m_program, bridge_root.writeRef()));
        auto *const bridge_field = candidateFineCH_();
        encoder.setBufferState(candidate, rhi::ResourceState::ShaderResource);
        encoder.setBufferState(resources.m_hrc_draw, rhi::ResourceState::ShaderResource);
        encoder.setBufferState(resources.m_hrc_octants, rhi::ResourceState::ShaderResource);
        encoder.setBufferState(bridge_field, rhi::ResourceState::UnorderedAccess);
        const auto bridge_bind = [&](const char *const name, rhi::IBuffer *const buffer) -> std::error_code {
            return make_error_code(
                rhi::ShaderCursor{bridge_root}[name].setBinding(rhi::Binding(buffer, transportRange(buffer))));
        };
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bridge_bind("g_hrc_result", candidate));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bridge_bind("g_hrc_quadrants", resources.m_hrc_draw));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bridge_bind("g_hrc_bridge_octants", resources.m_hrc_octants));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bridge_bind("g_hrc_ch_out", bridge_field));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bridge_bind("g_hrc_bins_out", candidateHrcBins_()));
        rhi::ShaderCursor bridge_constants{};
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, rhi::ShaderCursor{bridge_root}["g_hrc_stage"].getDereferenced(bridge_constants));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bridge_constants.setData(&stage, sizeof(stage)));
        encoder.pushDebugGroup("WorldLighting.Hrc.Bridge", {});
        PPR_DEFER {
            encoder.popDebugGroup();
        };
        {
            if (attempt.m_hrc_timing) {
                encoder.writeTimestamp(attempt.m_hrc_timing, 2u * kHrcTimingBridge);
            }

            auto *const pass = encoder.beginComputePass();
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, pass != nullptr ? std::error_code{} : std::make_error_code(std::errc::io_error));
            pass->bindPipeline(resources.m_hrc_bridge_program.m_pipeline, bridge_root);
            pass->dispatchCompute(
                (WorldLightingPass::kFineCHEdge + 15u) / 16u, (WorldLightingPass::kFineCHEdge + 15u) / 16u, 1u);
            pass->end();
        }
        // The transition below orders the bridge writes against the readers that
        // consume the published CH field; a separate global barrier would repeat
        // the same dependency at a wider scope.
        encoder.setBufferState(bridge_field, rhi::ResourceState::ShaderResource);
        if (attempt.m_hrc_timing) {
            encoder.writeTimestamp(attempt.m_hrc_timing, 2u * kHrcTimingBridge + 1u);
        }
        return {};
    }

    // ------------------------------------------------------------------
    // cached source and continuous cascade encoding
    // ------------------------------------------------------------------

    std::error_code WorldLightingPass::encodeCascades_(
        const PreRenderContext &context, const WorldLightingFrame &frame) {
        auto &resources = *m_resources;
        auto &attempt = resources.m_status[resources.m_attempt_slot];
        const auto &inputs = attempt.m_inputs;
        rhi::ICommandEncoder &encoder = context.m_encoder;

        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, resources.m_cascades and
                                   resources.m_source and
                                   acceptedFineCH_() != nullptr and
                                   inputs.m_source_materials and
                                   inputs.m_thermal_lut
                               ? std::error_code{}
                               : std::make_error_code(std::errc::not_connected));

        rhi::IBuffer *const prior_ch = acceptedFineCH_();
        const u64 accepted = resources.m_accepted_attempts;
        const u32 frame_low = static_cast<u32>(accepted);
        const u32 frame_high = static_cast<u32>(accepted >> 32u);

        // The source cache is intrinsic. Only the trace stages sample the
        // accepted field, which is never written by this submission.
        encoder.setBufferState(resources.m_source, rhi::ResourceState::UnorderedAccess);
        encoder.setBufferState(attempt.m_status, rhi::ResourceState::UnorderedAccess);
        encoder.setBufferState(inputs.m_source_materials, rhi::ResourceState::ShaderResource);
        encoder.setBufferState(inputs.m_thermal_lut, rhi::ResourceState::ShaderResource);
        encoder.setBufferState(prior_ch, rhi::ResourceState::ShaderResource);
        // The projection wrote the particle row rank and the Q16 fill word
        // earlier in this submission. These transitions order those atomics
        // before the source stage's read of them.
        encoder.setBufferState(resources.m_scratch[1u], rhi::ResourceState::ShaderResource);
        encoder.setBufferState(resources.m_scratch[2u], rhi::ResourceState::ShaderResource);

        const auto bind = [&](const u32 entry, const u32 level) -> std::error_code {
            auto &root = *resources.m_cascade_roots[entry][resources.m_attempt_slot];
            rhi::ShaderCursor cursor{&root};

            const auto bind_buffer = [&](const char *const name, rhi::IBuffer *const buffer) -> std::error_code {
                PPR_RETURN_ERROR_ON_FAIL(
                    WorldLighting, cursor[name].setBinding(rhi::Binding(buffer, transportRange(buffer))));
                return {};
            };

            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind_buffer("g_resolved_cells", resources.m_resolved));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind_buffer("g_visuals", inputs.m_visible_materials));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind_buffer("g_cell_source", resources.m_source));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind_buffer("g_numeric_status", attempt.m_status));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind_buffer("g_source_materials", inputs.m_source_materials));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind_buffer("g_cell_fill", resources.m_scratch[2u]));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind_buffer("g_best_row", resources.m_scratch[1u]));

            rhi::ShaderCursor constants;
            if (entry == 0u) {
                PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind_buffer("g_thermal_lut", inputs.m_thermal_lut));
                PPR_RETURN_ERROR_ON_FAIL(WorldLighting, cursor["g_source_frame"].getDereferenced(constants));

                const SourceStageFrame values{.m_status_record = kNumericStageSource};
                PPR_RETURN_ERROR_ON_FAIL(WorldLighting, constants.setData(&values, sizeof(values)));
                return {};
            }

            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind_buffer("g_fine_ch", prior_ch));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind_buffer("g_cascades", resources.m_cascades));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, cursor["g_jump"].setBinding(rhi::Binding(attempt.m_jump)));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, cursor["g_cascade"].getDereferenced(constants));

            CascadeStageFrame values{};
            values.m_level = level;
            values.m_frame_low = frame_low;
            values.m_frame_high = frame_high;
            values.m_sky_hour = frame.m_sky_hour;
            values.m_status_record = entry == 1u ? kNumericStageTerminal : kNumericStageCascade;
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, constants.setData(&values, sizeof(values)));
            return {};
        };

        const auto dispatch = [&](const u32 entry, const u32 groups) -> std::error_code {
            auto *const pass = encoder.beginComputePass();
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, pass != nullptr ? std::error_code{} : std::make_error_code(std::errc::io_error));
            {
                PPR_DEFER {
                    pass->end();
                };
                pass->bindPipeline(
                    resources.m_cascade_programs[entry].m_pipeline,
                    resources.m_cascade_roots[entry][resources.m_attempt_slot].get());
                pass->dispatchCompute(groups, groups, 1u);
            }

            return {};
        };

        const u32 source_groups = kWorldEdge / lighting::kCascadeDispatchThreads;
        const u32 cascade_groups = lighting::kCascadeDomainEdge / lighting::kCascadeDispatchThreads;

        {
            const hal::ProfileScope scope{"App.Pass.WorldLighting.Source"};
            encoder.pushDebugGroup("WorldLighting.Source", {});
            PPR_DEFER {
                encoder.popDebugGroup();
            };
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind(0u, 0u));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, dispatch(0u, source_groups));
        }

        // Source write -> trace read dependency before any cascade dispatch.
        encoder.globalBarrier();
        encoder.setBufferState(resources.m_source, rhi::ResourceState::ShaderResource);
        encoder.setBufferState(resources.m_cascades, rhi::ResourceState::UnorderedAccess);

        // The terminal dispatch writes the coarsest retained cascade level; it
        // is the L5 pass of the same contract range set.
        {
            const hal::ProfileScope scope{"WorldLighting.Cascade.L5"};
            encoder.pushDebugGroup("WorldLighting.Cascade.L5", {});
            PPR_DEFER {
                encoder.popDebugGroup();
            };
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind(1u, 0u));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, dispatch(1u, cascade_groups));
        }

        // Terminal write -> L4 parent read dependency, then one dependency per
        // level. Each level reads the already-merged parent intervals and writes
        // only its own probe/atlas records.
        constexpr std::array<const char *, kCascadeLevels> kCascadeMarkerNames{
            "WorldLighting.Cascade.L1",
            "WorldLighting.Cascade.L2",
            "WorldLighting.Cascade.L3",
            "WorldLighting.Cascade.L4",
            "WorldLighting.Cascade.L5",
        };
        for (u32 level = kCascadeLevels - 1u; level >= 1u; --level) {
            encoder.globalBarrier();
            {
                const hal::ProfileScope scope{kCascadeMarkerNames[level - 1u]};
                encoder.pushDebugGroup(kCascadeMarkerNames[level - 1u], {});
                PPR_DEFER {
                    encoder.popDebugGroup();
                };
                PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind(2u, level));
                PPR_RETURN_ERROR_ON_FAIL(WorldLighting, dispatch(2u, cascade_groups));
            }
        }

        // Cascade write -> fine reconstruction / scene read dependency.
        encoder.globalBarrier();
        encoder.setBufferState(resources.m_cascades, rhi::ResourceState::ShaderResource);
        return {};
    }

    // ------------------------------------------------------------------
    // fine CH reconstruction and temporal accumulation
    // ------------------------------------------------------------------

    std::error_code WorldLightingPass::encodeFine_(const PreRenderContext &context) {
        auto &resources = *m_resources;
        auto &attempt = resources.m_status[resources.m_attempt_slot];
        rhi::ICommandEncoder &encoder = context.m_encoder;

        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, resources.m_fine_programs[0u].m_program and
                                   resources.m_fine_roots[0u][resources.m_attempt_slot] and
                                   acceptedFineCH_() != nullptr and
                                   candidateFineCH_() != nullptr and
                                   resources.m_cascades and
                                   resources.m_source and
                                   attempt.m_jump
                               ? std::error_code{}
                               : std::make_error_code(std::errc::not_connected));

        const u64 accepted = resources.m_accepted_attempts;
        const bool first_field = accepted == 0u;
        const TimeSpan delta = attempt.m_active_elapsed - resources.m_accepted_active_elapsed;
        const double delta_seconds = time::seconds(delta);

        FineStageFrame values{};
        values.m_frame_low = static_cast<u32>(accepted);
        values.m_frame_high = static_cast<u32>(accepted >> 32u);
        values.m_status_record = kNumericStageFine;
        values.m_current_weight = first_field ? 0.0f : lighting::fineAccumulationWeight(delta_seconds);
        values.m_first_field = first_field ? 1u : 0u;

        const hal::ProfileScope scope{"WorldLighting.FineCH"};
        encoder.pushDebugGroup("WorldLighting.FineCH", {});
        PPR_DEFER {
            encoder.popDebugGroup();
        };

        // The cascade SRV remains immutable for both the hit gather and EMA.
        // The other allocation receives a complete candidate, with no copy.
        rhi::IBuffer *const candidate = candidateFineCH_();
        encoder.globalBarrier();
        encoder.setBufferState(candidate, rhi::ResourceState::UnorderedAccess);

        auto &root = *resources.m_fine_roots[0u][resources.m_attempt_slot];
        rhi::ShaderCursor cursor{&root};
        const auto bind = [&](const char *const name, rhi::IBuffer *const buffer) -> std::error_code {
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, cursor[name].setBinding(rhi::Binding(buffer, transportRange(buffer))));
            return {};
        };

        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind("g_resolved_cells", resources.m_resolved));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind("g_visuals", attempt.m_inputs.m_visible_materials));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind("g_cell_source", resources.m_source));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind("g_cascades", resources.m_cascades));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind("g_best_row", resources.m_scratch[1u]));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind("g_cell_fill", resources.m_scratch[2u]));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind("g_source_materials", attempt.m_inputs.m_source_materials));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind("g_fine_ch", acceptedFineCH_()));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind("g_fine_ch_out", candidate));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bind("g_numeric_status", attempt.m_status));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, cursor["g_jump"].setBinding(rhi::Binding(attempt.m_jump)));

        rhi::ShaderCursor constants;
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, cursor["g_fine"].getDereferenced(constants));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, constants.setData(&values, sizeof(values)));

        auto *const pass = encoder.beginComputePass();
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, pass != nullptr ? std::error_code{} : std::make_error_code(std::errc::io_error));
        {
            PPR_DEFER {
                pass->end();
            };
            pass->bindPipeline(resources.m_fine_programs[0u].m_pipeline, &root);
            pass->dispatchCompute(kFineCHEdge / kFineDispatchThreads, kFineCHEdge / kFineDispatchThreads, 1u);
        }

        // Scene readers in this submission use the candidate. On acceptance
        // it is also the next submission's prior on the same ordered queue.
        encoder.globalBarrier();
        encoder.setBufferState(candidate, rhi::ResourceState::ShaderResource);
        return {};
    }
}
