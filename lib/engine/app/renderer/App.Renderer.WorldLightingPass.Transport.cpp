module;
#include "pP/Macros.h"
#include <cstdio>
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
            kHrcEntryBridge = 6u,
            kHrcEntryExposureReset = 7u,
            kHrcEntryExposureSeed = 8u,
            kHrcEntryExposureFlood = 9u,
        };

        inline constexpr std::array<const char *, WorldLightingPass::kHrcEntryCount> kHrcEntryNames{
            "hrcSource", "hrcTrace", "hrcUpsweep", "hrcSky", "hrcDown", "hrcDrawCells", "hrcBridgeCH",
            "hrcResetExposure", "hrcSeedExposure", "hrcFloodExposure"};

        enum class EHrcStage : u32 {
            trace,
            up,
            sky,
            down,
            draw,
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
            float m_sky_intensity{5.0f};
            float m_diffuse_boost{};
        };

        static_assert(sizeof(HrcStageFrame) == 64u and alignof(HrcStageFrame) == 16u);
        static_assert(PPR_OFFSETOF(HrcStageFrame, m_offset) == 16u and PPR_OFFSETOF(HrcStageFrame, m_scene) == 32u);
        static_assert(
            PPR_OFFSETOF(HrcStageFrame, m_cell_size_m) == 36u and
            PPR_OFFSETOF(HrcStageFrame, m_uniform_sky) == 40u and
            PPR_OFFSETOF(HrcStageFrame, m_batch_interval_stride) == 44u and
            PPR_OFFSETOF(HrcStageFrame, m_quadrant_base) == 48u and
            PPR_OFFSETOF(HrcStageFrame, m_quadrant_stride) == 52u and
            PPR_OFFSETOF(HrcStageFrame, m_sky_intensity) == 56u and
            PPR_OFFSETOF(HrcStageFrame, m_diffuse_boost) == 60u);

        struct alignas(16) HrcExposureFrame {
            u32 m_edge{WorldLightingPass::kWorldEdge};
            u32 m_jump{};
            u32 m_mode{};
            float m_cell_size{};
        };

        static_assert(sizeof(HrcExposureFrame) == 16u and alignof(HrcExposureFrame) == 16u);
        static_assert(PPR_OFFSETOF(HrcExposureFrame, m_cell_size) == 12u);

        constexpr u32 kHrcTop = WorldLightingPass::kHrcTop;
        constexpr u32 kHrcIntervalStride = 12u;
        constexpr u32 kHrcRadianceStride = 8u;
        constexpr u32 kHrcScalarStride = 12u;
        constexpr u32 kHrcMediumStride = 16u;
        constexpr u64 kHrcMediumBytes = static_cast<u64>(WorldLightingPass::kCellCount) * kHrcMediumStride;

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

        rhi::BufferRange transportRange(rhi::IBuffer *const buffer) noexcept {
            return {.offset = 0u, .size = buffer->getDesc().size};
        }

        std::error_code bindHrcBuffer(
            rhi::IShaderObject *const root, const char *const name, rhi::IBuffer *const buffer) {
            const rhi::ShaderCursor entry = rhi::ShaderCursor{root}[name];
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, entry.isValid() and buffer != nullptr ? std::error_code{}
                                                                     : std::make_error_code(std::errc::not_connected));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, entry.setBinding(rhi::Binding(buffer, transportRange(buffer))));
            return {};
        }

        std::error_code transportStorageBuffer(
            rhi::IDevice &device, const u64 bytes, const u32 stride, const void *const initial,
            rhi::ComPtr<rhi::IBuffer> &result, const char *const label) {
            rhi::BufferDesc desc{};
            desc.size = bytes;
            desc.elementSize = stride;
            desc.memoryType = rhi::MemoryType::DeviceLocal;
            desc.usage = static_cast<rhi::BufferUsage>(
                static_cast<u32>(rhi::BufferUsage::ShaderResource) |
                static_cast<u32>(rhi::BufferUsage::UnorderedAccess) |
                static_cast<u32>(rhi::BufferUsage::CopySource));
            desc.defaultState = rhi::ResourceState::UnorderedAccess;
            desc.label = label;

            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, device.createBuffer(desc, initial, result.writeRef()));
            return {};
        }
    }

    // ------------------------------------------------------------------
    // scalar pilot resources and sweep
    // ------------------------------------------------------------------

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
            if (resources.m_hrc_timing_disabled) {
                break;
            }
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
                // disable the lighting transport, and one failure is enough to
                // stop retrying this resource generation.
                resources.m_hrc_timing_disabled = true;
                attempt.m_hrc_timing.setNull();
                PPR_LOG_WARNING_ON_FAIL(WorldLighting, error);
            }
        }

        const auto storage = [&](rhi::ComPtr<rhi::IBuffer> &target, const u64 bytes, const u32 stride,
                                 const char *const label) -> std::error_code {
            if (target) {
                return {};
            }

            return transportStorageBuffer(device, bytes, stride, nullptr, target, label);
        };
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting,
            storage(resources.m_hrc_medium[0u], kHrcMediumBytes, kHrcMediumStride, "HRC per-cell medium A"));
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting,
            storage(resources.m_hrc_medium[1u], kHrcMediumBytes, kHrcMediumStride, "HRC per-cell medium B"));
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, storage(resources.m_hrc_exposed, kResolvedCellBytes, sizeof(u32), "HRC exposed offsets"));
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting,
            storage(resources.m_hrc_display_incident, kResolvedCellBytes, sizeof(u32), "HRC dense display incident"));

        if (not resources.m_hrc_exposure_args) {
            rhi::BufferDesc desc{};
            desc.size = 3u * sizeof(u32);
            desc.elementSize = sizeof(u32);
            desc.memoryType = rhi::MemoryType::DeviceLocal;
            desc.usage = static_cast<rhi::BufferUsage>(
                static_cast<u32>(rhi::BufferUsage::UnorderedAccess) |
                static_cast<u32>(rhi::BufferUsage::IndirectArgument));
            desc.defaultState = rhi::ResourceState::UnorderedAccess;
            desc.label = "HRC exposure flood dispatch";
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, device.createBuffer(desc, nullptr, resources.m_hrc_exposure_args.writeRef()));
        }

        // The reference batches all four rotations (and both parities) in one
        // grid. The production shape therefore holds four interval pyramids and
        // four radiance planes per ping-pong buffer.
        constexpr u64 kHrcQuadrants = 4u;
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, storage(
                               resources.m_hrc_intervals, kHrcQuadrants * u64(kHrcOffsets.back()) * kHrcIntervalStride,
                               kHrcIntervalStride, "HRC interval pyramid"));
        for (u32 field = 0u; field < 2u; ++field) {
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting,
                storage(
                    resources.m_hrc_radiance[field], kHrcQuadrants * u64(kCellCount) * kHrcRadianceStride,
                    kHrcRadianceStride, "HRC down-sweep radiance"));
        }

        if (not resources.m_fine_ch[1u].m_ac or not resources.m_hrc_feedback_ch[1u]) {
            rhi::FormatSupport support{};
            constexpr u32 required = static_cast<u32>(rhi::FormatSupport::Texture) |
                                     static_cast<u32>(rhi::FormatSupport::CopySource) |
                                     static_cast<u32>(rhi::FormatSupport::ShaderLoad) |
                                     static_cast<u32>(rhi::FormatSupport::ShaderSample) |
                                     static_cast<u32>(rhi::FormatSupport::ShaderUavStore);
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, device.getFormatSupport(rhi::Format::RGBA16Float, &support));
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, (static_cast<u32>(support) & required) == required
                                   ? std::error_code{}
                                   : std::make_error_code(std::errc::function_not_supported));

            const std::vector<u8> zero_ch(kFineCHBytes, 0u);
            const rhi::TextureDesc dc_desc = lighting::displayCHTextureDesc();
            const rhi::SubresourceData dc_data{
                .data = zero_ch.data(),
                .rowPitch = kFineCHEdge * sizeof(lighting::DisplayCHTexel),
                .slicePitch = lighting::kDisplayCHDcBytes};
            for (u32 field = 0u; field < 2u; ++field) {
                if (not resources.m_hrc_feedback_ch[field]) {
                    PPR_RETURN_ERROR_ON_FAIL(
                        WorldLighting, transportStorageBuffer(
                                           device, kFineCHBytes, sizeof(lighting::PackedFeedbackCH), zero_ch.data(),
                                           resources.m_hrc_feedback_ch[field], "HRC feedback CH bridge"));
                }

                auto &display = resources.m_fine_ch[field];
                if (not display.m_dc) {
                    PPR_RETURN_ERROR_ON_FAIL(
                        WorldLighting, device.createTexture(dc_desc, &dc_data, display.m_dc.writeRef()));
                }

                if (not display.m_ac) {
                    PPR_RETURN_ERROR_ON_FAIL(
                        WorldLighting, transportStorageBuffer(
                                           device, lighting::kDisplayCHAcBytes, sizeof(lighting::PackedDisplayCHAC),
                                           zero_ch.data(), display.m_ac, "HRC display CH AC bridge"));
                }
            }
        }

        if (not resources.m_hrc_octants) {
            // The cold solve writes all eight planes at every world cell before
            // the bridge reads them, so the initial payload is not needed.
            const u64 octant_bytes = 8u * u64(WorldLightingPass::kCellCount) * kHrcScalarStride;
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting,
                transportStorageBuffer(
                    device, octant_bytes, kHrcScalarStride, nullptr, resources.m_hrc_octants, "HRC draw sectors"));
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

    // ------------------------------------------------------------------
    // exposed-face geometry cache
    // ------------------------------------------------------------------

    std::error_code WorldLightingPass::encodeExposure_(const PreRenderContext &context, const float cell_size) {
        auto &resources = *m_resources;
        const auto &inputs = resources.m_status[resources.m_attempt_slot].m_inputs;
        auto &encoder = context.m_encoder;

        auto *const offsets = resources.m_hrc_exposed.get();
        auto *const arguments = resources.m_hrc_exposure_args.get();
        // The winner key is dead after resolve. The other scratch grids still
        // feed the medium, hit-face gather and scene readers.
        auto *const scratch = resources.m_scratch[0u].get();
        static_assert(kWorldEdge == 1024u);
        constexpr u32 groups = kWorldEdge / 16u;

        encoder.pushDebugGroup("WorldLighting.Hrc.Exposure", {});
        PPR_DEFER {
            encoder.popDebugGroup();
        };

        std::array<rhi::ComPtr<rhi::IShaderObject>, 3u> roots{};
        for (u32 i = 0u; i < roots.size(); ++i) {
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting,
                context.m_device.createRootShaderObject(
                    resources.m_hrc_programs[kHrcEntryExposureReset + i].m_program, roots[i].writeRef()));
        }

        const auto dispatch = [&](const EHrcEntry entry, const HrcExposureFrame &frame) -> std::error_code {
            auto *const root = roots[entry - kHrcEntryExposureReset].get();
            rhi::ShaderCursor constants{};
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, rhi::ShaderCursor{root}["g_hrc_exposure"].getDereferenced(constants));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, constants.setData(&frame, sizeof(frame)));

            auto *const pass = encoder.beginComputePass();
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, pass != nullptr ? std::error_code{} : std::make_error_code(std::errc::io_error));
            pass->bindPipeline(resources.m_hrc_programs[entry].m_pipeline, root);
            switch (entry) {
                case kHrcEntryExposureReset: pass->dispatchCompute(1u, 1u, 1u); break;
                case kHrcEntryExposureSeed: pass->dispatchCompute(groups, groups, 1u); break;
                default: pass->dispatchComputeIndirect({arguments, 0u}); break;
            }
            pass->end();

            return {};
        };

        encoder.setBufferState(arguments, rhi::ResourceState::UnorderedAccess);
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bindHrcBuffer(roots[0u], "g_hrc_jump_args", arguments));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, dispatch(kHrcEntryExposureReset, HrcExposureFrame{}));
        encoder.globalBarrier();

        encoder.setBufferState(resources.m_resolved, rhi::ResourceState::ShaderResource);
        encoder.setBufferState(offsets, rhi::ResourceState::ShaderResource);
        encoder.setBufferState(scratch, rhi::ResourceState::UnorderedAccess);
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bindHrcBuffer(roots[1u], "g_resolved_cells", resources.m_resolved));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bindHrcBuffer(roots[1u], "g_visuals", inputs.m_visible_materials));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bindHrcBuffer(roots[1u], "g_hrc_exposed", offsets));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bindHrcBuffer(roots[1u], "g_hrc_jump_out", scratch));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bindHrcBuffer(roots[1u], "g_hrc_jump_args", arguments));
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting,
            dispatch(
                kHrcEntryExposureSeed,
                HrcExposureFrame{.m_mode = u32(resources.m_hrc_exposure_valid), .m_cell_size = cell_size}));
        encoder.setBufferState(arguments, rhi::ResourceState::IndirectArgument);

        const auto flood = [&](rhi::IBuffer *const in, rhi::IBuffer *const out, const u32 jump,
                               const bool finalize) -> std::error_code {
            encoder.setBufferState(in, rhi::ResourceState::ShaderResource);
            encoder.setBufferState(out, rhi::ResourceState::UnorderedAccess);
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bindHrcBuffer(roots[2u], "g_hrc_jump_in", in));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bindHrcBuffer(roots[2u], "g_hrc_jump_out", out));
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting,
                dispatch(kHrcEntryExposureFlood, HrcExposureFrame{.m_jump = jump, .m_mode = u32(finalize)}));
            return {};
        };

        // Without a mask change all indirect passes have zero workgroups. The
        // extra unit jump refines nearest-seed ties and writes signed offsets.
        auto *in = scratch;
        auto *out = offsets;
        for (u32 jump = kWorldEdge / 2u; jump != 0u; jump /= 2u) {
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, flood(in, out, jump, false));
            std::swap(in, out);
        }
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, flood(in, out, 1u, true));
        encoder.setBufferState(offsets, rhi::ResourceState::ShaderResource);

        return {};
    }

    // ------------------------------------------------------------------
    // scalar sweep and CH publication
    // ------------------------------------------------------------------

    std::error_code WorldLightingPass::encodeScalar_(const PreRenderContext &context, const WorldLightingFrame &frame) {
        auto &resources = *m_resources;
        auto &attempt = resources.m_status[resources.m_attempt_slot];
        auto &encoder = context.m_encoder;

        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, encodeExposure_(context, frame.m_cell_size_m));

        // One root per stage entry. Slang may reflect unused module globals, so
        // bind from the entry call graphs, not by probing every root for a name.
        std::array<rhi::ComPtr<rhi::IShaderObject>, kHrcEntryDraw + 1u> roots{};
        for (u32 entry = 0u; entry < roots.size(); ++entry) {
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting, context.m_device.createRootShaderObject(
                                   resources.m_hrc_programs[entry].m_program, roots[entry].writeRef()));
        }

        if (attempt.m_hrc_timing) {
            const std::error_code error = make_error_code(
                attempt.m_hrc_timing->reset(0u, 2u * WorldLightingPass::kHrcTimingPairCount));
            if (error) {
                // Timing is optional; a pool that cannot be reset is disabled
                // instead of failing the lighting submission, and a repeat
                // failure must not warn on every solve.
                resources.m_hrc_timing_disabled = true;
                attempt.m_hrc_timing.setNull();
                PPR_LOG_WARNING_ON_FAIL(WorldLighting, error);
            }
        }

        // The attempt writes the tentative medium slot that rotates with the
        // candidate fine-CH field. Acceptance flips m_fine_read, making this
        // slot the accepted one; the previous accepted slot is never overwritten
        // by a rejected/discarded prepare.
        rhi::IBuffer *const candidate_medium = resources.m_hrc_medium[resources.m_fine_read ^ 1u].get();
        encoder.setBufferState(candidate_medium, rhi::ResourceState::UnorderedAccess);
        encoder.setBufferState(attempt.m_status, rhi::ResourceState::UnorderedAccess);
        encoder.setBufferState(resources.m_resolved, rhi::ResourceState::ShaderResource);
        encoder.setBufferState(resources.m_scratch[1u], rhi::ResourceState::ShaderResource);
        encoder.setBufferState(resources.m_scratch[2u], rhi::ResourceState::ShaderResource);
        encoder.setBufferState(attempt.m_inputs.m_visible_materials, rhi::ResourceState::ShaderResource);
        encoder.setBufferState(attempt.m_inputs.m_source_materials, rhi::ResourceState::ShaderResource);
        encoder.setBufferState(attempt.m_inputs.m_thermal_lut, rhi::ResourceState::ShaderResource);
        rhi::IBuffer *const prior_ch = resources.m_hrc_feedback_ch[resources.m_fine_read].get();
        encoder.setBufferState(prior_ch, rhi::ResourceState::ShaderResource);
        encoder.setBufferState(resources.m_hrc_display_incident, rhi::ResourceState::UnorderedAccess);

        const auto stage_bit = [](const u32 entry) { return 1u << entry; };
        constexpr u32 source = stage_bit(kHrcEntrySource);
        constexpr u32 trace_stage = stage_bit(kHrcEntryTrace);
        constexpr u32 up = stage_bit(kHrcEntryUpsweep);
        constexpr u32 sky = stage_bit(kHrcEntrySky);
        constexpr u32 down = stage_bit(kHrcEntryDown);
        constexpr u32 draw = stage_bit(kHrcEntryDraw);
        constexpr u32 gather = trace_stage | draw;
        constexpr u32 optics = source | gather;
        struct StageBinding {
            const char *m_name;
            rhi::IBuffer *m_buffer;
            u32 m_stages;
        };

        const std::array bindings{
            StageBinding{"g_fine_ch", prior_ch, optics},
            StageBinding{"g_hrc_intervals", resources.m_hrc_intervals, trace_stage | up | sky | down},
            StageBinding{"g_hrc_medium_out", candidate_medium, source},
            StageBinding{"g_hrc_medium", candidate_medium, gather},
            StageBinding{"g_cell_role", resources.m_cell_role, source},
            StageBinding{"g_hrc_cones", resources.m_hrc_cones, sky | down | draw},
            StageBinding{"g_numeric_status", attempt.m_status, source | sky | down | draw},
            StageBinding{"g_resolved_cells", resources.m_resolved, optics},
            StageBinding{"g_visuals", attempt.m_inputs.m_visible_materials, source},
            StageBinding{"g_source_materials", attempt.m_inputs.m_source_materials, optics},
            StageBinding{"g_thermal_lut", attempt.m_inputs.m_thermal_lut, source},
            StageBinding{"g_cell_fill", resources.m_scratch[2u], optics},
            StageBinding{"g_best_row", resources.m_scratch[1u], optics},
            StageBinding{"g_hrc_octants", resources.m_hrc_octants, draw},
            StageBinding{"g_hrc_exposed", resources.m_hrc_exposed, draw},
            StageBinding{"g_hrc_display_incident_out", resources.m_hrc_display_incident, draw},
        };
        for (const auto &binding: bindings) {
            for (u32 entry = 0u; entry < roots.size(); ++entry) {
                if ((binding.m_stages & stage_bit(entry)) != 0u) {
                    PPR_RETURN_ERROR_ON_FAIL(
                        WorldLighting, bindHrcBuffer(roots[entry], binding.m_name, binding.m_buffer));
                }
            }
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
            }
            // Profiling-only: distinguish the eight up/down level dispatches and
            // the two trace levels in the labelled GPU trace.
            char level_label[48]{};
            if (stage.m_stage == EHrcStage::trace or
                stage.m_stage == EHrcStage::up or
                stage.m_stage == EHrcStage::down) {
                const int written = std::snprintf(
                    level_label, sizeof(level_label), "%s.L%u.p%u", label, stage.m_level, planes);
                if (written > 0 and static_cast<std::size_t>(written) < sizeof(level_label)) {
                    label = level_label;
                }
            } else if (stage.m_stage == EHrcStage::draw) {
                const int written = std::snprintf(
                    level_label, sizeof(level_label), "%s.q%u.p%u", label, stage.m_quadrant_base, planes);
                if (written > 0 and static_cast<std::size_t>(written) < sizeof(level_label)) {
                    label = level_label;
                }
            }
            encoder.pushDebugGroup(label, {});
            PPR_DEFER {
                encoder.popDebugGroup();
            };

            rhi::IShaderObject *const root = roots[entry].get();
            rhi::ShaderCursor constants{};
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, rhi::ShaderCursor{root}["g_hrc_stage"].getDereferenced(constants));
            PPR_RETURN_ERROR_ON_FAIL(WorldLighting, constants.setData(&stage, sizeof(stage)));

            if (entry == kHrcEntryDown or entry == kHrcEntryDraw) {
                auto *const in = resources.m_hrc_radiance[write ^ 1u].get();
                encoder.setBufferState(in, rhi::ResourceState::ShaderResource);
                PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bindHrcBuffer(root, "g_hrc_r_in", in));
            }

            if (entry == kHrcEntrySky or entry == kHrcEntryDown) {
                auto *const out = resources.m_hrc_radiance[write].get();
                encoder.setBufferState(out, rhi::ResourceState::UnorderedAccess);
                PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bindHrcBuffer(root, "g_hrc_r_out", out));
            }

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
                // wrote through the packed interval pyramid without a rebind the
                // tracker can order. The raw draw sectors reach Bridge through an
                // explicit UAV->SRV transition, and the down-sweep hands radiance
                // to the next level through the ping-pong transition, so neither
                // needs this call.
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
            .m_sky_intensity = 5.0f * frame.m_lighting.m_sky_intensity,
            .m_diffuse_boost = frame.m_lighting.m_diffuse_boost};
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, dispatch(kHrcEntrySource, stage, kCellCount, 1u, false, kHrcTimingSource));
        // The source stage only hands its writes to later readers through the
        // transition below, which already orders them.
        encoder.setBufferState(candidate_medium, rhi::ResourceState::ShaderResource);

        // Reference dispatch strategy: one dispatch covers all four rotations
        // (both parities are rows of the same grid) for a level. The source stage
        // is single-plane.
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
            // Trace L0 writes only its own interval region: hrcTraceInterval
            // segments the medium and reads no packed interval, so nothing in the
            // next dispatch consumes that region before the ordered edges below.
            const bool order_level_writes = level != 0u;
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting,
                dispatch(
                    entry, stage, hrcLevelRecords(level, true), directional_planes, order_level_writes, timing_pair));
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
        // Bridge re-binds octants and display incident as shader-read resources
        // below, so those transitions order Draw's writes, and Bridge's own root
        // binds the status buffer as unordered access, which orders the shared
        // atomic minima. Draw writes no sidecar.
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, dispatch(kHrcEntryDraw, stage, kCellCount, directional_planes, false, kHrcTimingDraw));

        // Preserve the unfiltered transport projection for feedback, alongside
        // the display projection whose dense cells publish local incident light.
        const auto &bridge = resources.m_hrc_programs[kHrcEntryBridge];
        rhi::ComPtr<rhi::IShaderObject> bridge_root{};
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, context.m_device.createRootShaderObject(bridge.m_program, bridge_root.writeRef()));
        auto *const bridge_field = &resources.m_fine_ch[resources.m_fine_read ^ 1u];
        auto *const feedback_field = resources.m_hrc_feedback_ch[resources.m_fine_read ^ 1u].get();
        auto &sidecar = bridge_field->m_probe_exclusion;
        if (not sidecar) {
            constexpr u64 bytes = static_cast<u64>(kFineCHRecordCount) * kProbeExclusionStride;
            PPR_RETURN_ERROR_ON_FAIL(
                WorldLighting,
                transportStorageBuffer(
                    context.m_device, bytes, kProbeExclusionStride, nullptr, sidecar, "HRC display probe exclusion"));
        }

        encoder.setBufferState(sidecar, rhi::ResourceState::UnorderedAccess);
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bindHrcBuffer(bridge_root, "g_hrc_medium", candidate_medium));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bindHrcBuffer(bridge_root, "g_hrc_probe_exclusion_out", sidecar));

        encoder.setBufferState(resources.m_hrc_octants, rhi::ResourceState::ShaderResource);
        encoder.setBufferState(resources.m_hrc_display_incident, rhi::ResourceState::ShaderResource);
        encoder.setTextureState(bridge_field->m_dc, rhi::ResourceState::UnorderedAccess);
        encoder.setBufferState(bridge_field->m_ac, rhi::ResourceState::UnorderedAccess);
        encoder.setBufferState(feedback_field, rhi::ResourceState::UnorderedAccess);
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, bindHrcBuffer(bridge_root, "g_hrc_bridge_octants", resources.m_hrc_octants));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bindHrcBuffer(bridge_root, "g_numeric_status", attempt.m_status));
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting,
            rhi::ShaderCursor{bridge_root}["g_hrc_display_dc_out"].setBinding(rhi::Binding(bridge_field->m_dc)));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bindHrcBuffer(bridge_root, "g_hrc_display_ac_out", bridge_field->m_ac));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bindHrcBuffer(bridge_root, "g_hrc_feedback_ch_out", feedback_field));
        PPR_RETURN_ERROR_ON_FAIL(WorldLighting, bindHrcBuffer(bridge_root, "g_hrc_exposed", resources.m_hrc_exposed));
        PPR_RETURN_ERROR_ON_FAIL(
            WorldLighting, bindHrcBuffer(bridge_root, "g_hrc_display_incident", resources.m_hrc_display_incident));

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
            pass->bindPipeline(bridge.m_pipeline, bridge_root);
            pass->dispatchCompute(
                (WorldLightingPass::kFineCHEdge + 15u) / 16u, (WorldLightingPass::kFineCHEdge + 15u) / 16u, 1u);
            pass->end();
        }
        // The transition below orders the bridge writes against the readers that
        // consume the published CH field; a separate global barrier would repeat
        // the same dependency at a wider scope.
        encoder.setTextureState(bridge_field->m_dc, rhi::ResourceState::ShaderResource);
        encoder.setBufferState(bridge_field->m_ac, rhi::ResourceState::ShaderResource);
        encoder.setBufferState(feedback_field, rhi::ResourceState::ShaderResource);
        encoder.setBufferState(sidecar, rhi::ResourceState::ShaderResource);

        if (attempt.m_hrc_timing) {
            encoder.writeTimestamp(attempt.m_hrc_timing, 2u * kHrcTimingBridge + 1u);
        }
        return {};
    }
}
