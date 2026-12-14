module;
#include "pP/Macros.h"
module engine.app;

import :renderer;
import :renderer.frame_fence;
import :renderer.types;
import :service.window;
import :window.handle;

import std;
import engine.core;
import engine.math;
import engine.rhi;

namespace pP {
    // ReSharper disable once CppUseInternalLinkage
    PPR_DEFINE_LOG_CATEGORY(Renderer, info, none)

    // ------------------------------------------------------------------
    // attachment validation and setup
    // ------------------------------------------------------------------

    namespace {
        struct AttachmentInfo final {
            rhi::Format m_format{rhi::Format::Undefined};
            int2 m_extent{zero_v};
            u32 m_sample_count{0u};
            u32 m_sample_quality{};
        };

        // "All remaining" layers/mips sentinel (mirrors the slang-rhi
        // kAllLayers/kAllMips values, which engine.rhi does not re-export;
        // app code stays behind the engine.rhi seam).
        inline constexpr u32 kAllRemaining = 0xFFFFFFFFu;

        [[nodiscard]] std::error_code inspectAttachment_(
            rhi::ITextureView *const view, AttachmentInfo *const out_info) noexcept {
            if (view == nullptr or out_info == nullptr) [[unlikely]] {
                return std::make_error_code(std::errc::invalid_argument);
            }

            rhi::ITexture *const texture = view->getTexture();
            if (texture == nullptr) [[unlikely]] {
                return std::make_error_code(std::errc::invalid_argument);
            }

            const rhi::TextureViewDesc &view_desc = view->getDesc();
            const rhi::TextureDesc &texture_desc = texture->getDesc();

            // Attachments are single slices of plain (optionally multisampled)
            // 2D textures: array, 3D, and cube views fail closed, as do views
            // spanning multiple mips or layers — including kEntireTexture over
            // such textures. Engine attachment sources are single-mip 2D
            // targets, so their default views keep passing.
            if ((texture_desc.type != rhi::TextureType::Texture2D and
                    texture_desc.type != rhi::TextureType::Texture2DMS) or
                texture_desc.arrayLength != 1u or
                texture_desc.size.depth != 1u) [[unlikely]] {
                return std::make_error_code(std::errc::invalid_argument);
            }

            const rhi::SubresourceRange &range = view_desc.subresourceRange;
            if (range.mip >= texture_desc.mipCount or range.layer >= texture_desc.arrayLength) [[unlikely]] {
                return std::make_error_code(std::errc::invalid_argument);
            }
            const u32 mip_span = range.mipCount == kAllRemaining ? texture_desc.mipCount - range.mip : range.mipCount;
            const u32 layer_span = range.layerCount == kAllRemaining ? texture_desc.arrayLength - range.layer
                                                                     : range.layerCount;
            if (mip_span != 1u or layer_span != 1u) [[unlikely]] {
                return std::make_error_code(std::errc::invalid_argument);
            }

            // No max(1u, ...) masking: a shifted-out extent means a malformed
            // descriptor and fails closed instead of silently attaching 1x1.
            const u32 width = texture_desc.size.width >> range.mip;
            const u32 height = texture_desc.size.height >> range.mip;
            if (width == 0u or height == 0u) [[unlikely]] {
                return std::make_error_code(std::errc::invalid_argument);
            }

            const rhi::Format format = view_desc.format == rhi::Format::Undefined ? texture_desc.format
                                                                                  : view_desc.format;

            if (format == rhi::Format::Undefined or texture_desc.sampleCount == 0u) [[unlikely]] {
                return std::make_error_code(std::errc::invalid_argument);
            }

            *out_info = AttachmentInfo{
                .m_format = format,
                .m_extent =
                    int2{
                        safe_narrowing(width),
                        safe_narrowing(height),
                    },
                .m_sample_count = texture_desc.sampleCount,
                .m_sample_quality = texture_desc.sampleQuality,
            };
            return default_value_v;
        }

        [[nodiscard]] std::error_code validateMatchingAttachment_(
            const AttachmentInfo &reference, const AttachmentInfo &candidate) noexcept {
            if (reference.m_extent.x != candidate.m_extent.x or
                reference.m_extent.y != candidate.m_extent.y or
                reference.m_sample_count != candidate.m_sample_count or
                reference.m_sample_quality != candidate.m_sample_quality) [[unlikely]] {
                return std::make_error_code(std::errc::invalid_argument);
            }
            return default_value_v;
        }

        void applyColorAttachmentOps_(
            rhi::RenderPassColorAttachment &attachment, const ColorAttachmentOps &ops) noexcept {
            attachment.loadOp = ops.m_load_op;
            attachment.storeOp = ops.m_store_op;
            attachment.clearValue[0] = ops.m_clear_color.x;
            attachment.clearValue[1] = ops.m_clear_color.y;
            attachment.clearValue[2] = ops.m_clear_color.z;
            attachment.clearValue[3] = ops.m_clear_color.w;
        }

        // Validates one render pass descriptor into a pipeline signature plus
        // the reference extent that derives the default viewport/scissor. Pure
        // and queue-free, so a caller validates before touching an encoder and
        // keeps an invalid pass out of command recording entirely.
        [[nodiscard]] std::error_code buildRenderSignature_(
            const rhi::RenderPassDesc &render_pass, RenderPipelineSignature &out_signature, int2 &out_target_extent) {
            if (render_pass.colorAttachmentCount != 0u and render_pass.colorAttachments == nullptr) {
                return std::make_error_code(std::errc::invalid_argument);
            }
            if (render_pass.colorAttachmentCount == 0u and render_pass.depthStencilAttachment == nullptr) {
                return std::make_error_code(std::errc::invalid_argument);
            }
            // Fail closed: reject over-capacity instead of truncating to kMaxColorFormats.
            if (render_pass.colorAttachmentCount > RenderPipelineSignature::kMaxColorFormats) [[unlikely]] {
                return std::make_error_code(std::errc::invalid_argument);
            }

            RenderPipelineSignature signature{};

            std::optional<AttachmentInfo> reference_attachment;
            const auto validate_attachment = [&](const AttachmentInfo &attachment) -> std::error_code {
                if (not reference_attachment.has_value()) {
                    reference_attachment = attachment;
                    return default_value_v;
                }
                return validateMatchingAttachment_(*reference_attachment, attachment);
            };

            for (u32 index = 0u; index < render_pass.colorAttachmentCount; ++index) {
                const rhi::RenderPassColorAttachment &attachment = render_pass.colorAttachments[index];

                AttachmentInfo attachment_info{};
                PPR_RETURN_ERROR_ON_FAIL(Renderer, inspectAttachment_(attachment.view, &attachment_info));
                PPR_RETURN_ERROR_ON_FAIL(Renderer, validate_attachment(attachment_info));
                if (signature.m_color_format_count >= RenderPipelineSignature::kMaxColorFormats) [[unlikely]] {
                    return std::make_error_code(std::errc::invalid_argument);
                }
                signature.m_color_formats[signature.m_color_format_count++] = attachment_info.m_format;

                if (attachment.resolveTarget != nullptr) {
                    AttachmentInfo resolve_info{};
                    PPR_RETURN_ERROR_ON_FAIL(Renderer, inspectAttachment_(attachment.resolveTarget, &resolve_info));

                    if (attachment_info.m_sample_count <= 1u or
                        resolve_info.m_sample_count != 1u or
                        resolve_info.m_extent.x != attachment_info.m_extent.x or
                        resolve_info.m_extent.y != attachment_info.m_extent.y or
                        resolve_info.m_format != attachment_info.m_format) [[unlikely]] {
                        return std::make_error_code(std::errc::invalid_argument);
                    }
                }
            }

            if (render_pass.depthStencilAttachment != nullptr) {
                AttachmentInfo depth_stencil_info{};
                PPR_RETURN_ERROR_ON_FAIL(
                    Renderer, inspectAttachment_(render_pass.depthStencilAttachment->view, &depth_stencil_info));

                PPR_RETURN_ERROR_ON_FAIL(Renderer, validate_attachment(depth_stencil_info));
                signature.m_depth_stencil_format = depth_stencil_info.m_format;
            }

            if (not reference_attachment.has_value()) [[unlikely]] {
                return std::make_error_code(std::errc::invalid_argument);
            }

            // The only u32 -> SampleCount seam: a non-power-of-two backbuffer
            // or attachment count fails closed here, before the signature is
            // published to any cache or pipeline.
            const Expected<SampleCount> sample_count = makeSampleCount(reference_attachment->m_sample_count);
            if (not sample_count) [[unlikely]] {
                return sample_count.error();
            }
            signature.m_sample_count = *sample_count;
            signature.m_sample_quality = reference_attachment->m_sample_quality;

            out_signature = signature;
            out_target_extent = reference_attachment->m_extent;
            return default_value_v;
        }

        // One surface pass fully built ahead of encoding: the attachment
        // storage its descriptor points into plus the validated signature and
        // the reference extent. Phase 1 of renderAndPresent fills these; phase
        // 2 encodes them, so no pass can observe a half-recorded frame. The
        // vector is reserved before its first push_back, so neither the
        // elements nor the inner attachment buffers ever move after their
        // addresses have been published into a descriptor.
        struct BuiltSurfacePass final {
            Array<rhi::RenderPassColorAttachment, mem::ScratchPad> m_color_attachments{};
            std::optional<rhi::RenderPassDepthStencilAttachment> m_depth_stencil{};
            rhi::RenderPassDesc m_desc{};
            std::span<const DrawSubmission> m_draws{};
            std::optional<PreRenderCallback> m_prepare{};
            RenderPipelineSignature m_signature{};
            int2 m_extent{zero_v};
        };

        // Encodes exactly one render pass into `encoder`: begin, description
        // debug group, the draw submissions, then pop/end on every exit path.
        // The pass is closed even when a submission fails, so the caller may
        // hand the same encoder to the next pass or abandon it without
        // finish(). A deferred prepare leaves the render pass unopened.
        [[nodiscard]] Expected<ERenderPreparation> encodeRenderPass_(
            rhi::ICommandEncoder &encoder, string_literal description, const rhi::RenderPassDesc &render_pass,
            const RenderPipelineSignature &pipeline_signature, const int2 &target_extent,
            const std::span<const DrawSubmission> draws, rhi::IDevice &device,
            const FenceCompletionValue completed_fence_value,
            const std23::function_ref<std::error_code(FenceCompletionValue)> wait_for_fence,
            const std::optional<PreRenderCallback> prepare, const SurfaceGeneration surface_generation) {
            if (prepare) {
                const auto prepared = (*prepare)(PreRenderContext{
                    .m_device = device,
                    .m_encoder = encoder,
                    .m_completed_fence_value = completed_fence_value,
                    .m_wait_for_fence = wait_for_fence,
                    .m_surface_generation = surface_generation,
                });
                if (const auto *const error = std::get_if<std::error_code>(&prepared)) {
                    PPR_RETURN_UNEXPECTED_ON_FAIL(Renderer, *error);
                } else if (std::get<ERenderPreparation>(prepared) == ERenderPreparation::deferred) {
                    return ERenderPreparation::deferred;
                }
            }

            rhi::IRenderPassEncoder *const pass = encoder.beginRenderPass(render_pass);
            if (pass == nullptr) [[unlikely]] {
                PPR_LOG(
                    Renderer, error, "beginRenderPass returned null",
                    {
                        {"description", description.data()},
                    });
                return std::unexpected{std::make_error_code(std::errc::io_error)};
            }

            pass->pushDebugGroup(description.data(), rhi::MarkerColor{.r = 0.6f, .g = 0.3f, .b = 0.9f});

            // Pass scope: end() must precede finish().
            {
                PPR_DEFER {
                    pass->popDebugGroup();
                    pass->end();
                };

                const RenderPipelineKey signature(pipeline_signature);

                const rhi::Viewport default_viewport = rhi::Viewport::fromSize(
                    static_cast<float>(target_extent.x), static_cast<float>(target_extent.y));
                const rhi::ScissorRect default_scissor = rhi::ScissorRect::fromSize(
                    safe_narrowing(target_extent.x), safe_narrowing(target_extent.y));

                rhi::MarkerColor submission_color{.r = 0.9f, .g = 0.3f, .b = 0.6f};
                for (const DrawSubmission &submission: draws) {
                    pass->pushDebugGroup(submission.m_description.data(), submission_color);
                    PPR_DEFER {
                        pass->popDebugGroup();

                        submission_color.r = fract(submission_color.r + phi_v<float>);
                        submission_color.g = fract(submission_color.g + phi_v<float>);
                        submission_color.b = fract(submission_color.b + phi_v<float>);
                    };

                    const rhi::Viewport viewport = submission.m_viewport.value_or(default_viewport);
                    const rhi::ScissorRect scissor = submission.m_scissor.value_or(default_scissor);

                    rhi::RenderState state{};
                    state.viewports[0] = viewport;
                    state.viewportCount = 1u;
                    state.scissorRects[0] = scissor;
                    state.scissorRectCount = 1u;
                    pass->setRenderState(state);

                    PPR_RETURN_UNEXPECTED_ON_FAIL(
                        Renderer, submission.m_encode_draws(
                                      DrawContext{
                                          .m_device = device,
                                          .m_pass = *pass,
                                          .m_render_pipeline_key = signature,
                                          .m_viewport = viewport,
                                          .m_scissor = scissor,
                                          .m_target_extent = target_extent,
                                          .m_completed_fence_value = completed_fence_value,
                                          .m_wait_for_fence = wait_for_fence,
                                      }));
                }
            }

            return ERenderPreparation::ready;
        }
    }

    // ------------------------------------------------------------------
    // renderer lifecycle and submission
    // ------------------------------------------------------------------

    Renderer::Renderer(const SurfaceSettings initial_settings, const ITimerClock *const clock)
        : m_initial_vsync(initial_settings.m_vsync), m_surface_readback_enabled(initial_settings.m_readback_enabled) {
        m_clock = clock != nullptr ? clock : &ITimerClock::steady();
    }

    std::error_code Renderer::initialize(IRhiService &rhi_service) {
        const hal::ProfileScope scope{"App.Renderer.Initialize"};
        if (m_rhi_service.isValid() and not onRenderThread_()) [[unlikely]] {
            return std::make_error_code(std::errc::operation_not_permitted);
        }

        rhi::ComPtr<rhi::ICommandQueue> queue;
        rhi::IDevice &device = rhi_service.getDevice();
        PPR_RETURN_ERROR_ON_FAIL(Renderer, device.getQueue(rhi::QueueType::Graphics, queue.writeRef()));

        m_rhi_service = safe_ptr{&rhi_service};
        m_graphics_queue = std::move(queue);
        m_owner = std::this_thread::get_id();

        // The one app-owned monotonic fence: every frame SUBMIT signals the
        // next value through SubmitDesc signalFences. Created here so the
        // first submit already carries a value; never an internal queue ID.
        PPR_RETURN_ERROR_ON_FAIL(Renderer, m_frame_fence.initialize(device));

        // Telemetry is best effort: unsupported timestamp queries do not
        // disable rendering. No GPU wait is introduced to obtain a sample.
        m_gpu_timestamp_frequency = static_cast<double>(device.getInfo().timestampFrequency);
        m_gpu_query_fences = {};
        m_gpu_query_surface_frames = {};
        m_gpu_query_labels = {};
        m_retired_gpu_timings = {};
        m_gpu_pass_timings = {};
        m_gpu_pass_count = 0u;
        m_last_gpu_timing.reset();
        m_last_surface_gpu_timing.reset();
        if (m_gpu_timestamp_frequency > 0.0) {
            rhi::QueryPoolDesc queries{};
            queries.type = rhi::QueryType::Timestamp;
            queries.count = static_cast<u32>(m_gpu_query_fences.size()) * 2u * (1u + kGpuSceneRangeCount);
            queries.label = "GPU frame timings";
            const auto timing_error = make_error_code(device.createQueryPool(queries, m_gpu_queries.writeRef()));
            PPR_LOG_WARNING_ON_FAIL(Renderer, timing_error);
            m_gpu_timing_enabled = not timing_error;
        }
        m_submit_quarantine = false;
        m_injected_submit_failure = false;
        m_shutdown_complete = false;
        // Fresh retirement clock: never inherit a stale frontier from a
        // previous cycle of this Renderer.
        m_retirement_frontier = kFenceValueNone;
        m_last_submit_settlement = FrameSettlement::kRejected;

        // Bounded by the credit ledger: the unretired set never exceeds
        // kMaxOutstandingSubmissions, so this reserve keeps every steady-state
        // retireFrame_ below it allocation-free (retirement runs on scope
        // guards, including unwind paths).
        m_unretired_submits.reserve(kMaxOutstandingSubmissions);

        PPR_LOG(Renderer, info, "Renderer initialized");
        return default_value_v;
    }

    std::error_code Renderer::shutdown() {
        const hal::ProfileScope scope{"App.Renderer.Shutdown"};
        if (m_rhi_service.isValid() and not onRenderThread_()) [[unlikely]] {
            return std::make_error_code(std::errc::operation_not_permitted);
        }

        PPR_LOG(
            Renderer, info, "Renderer shut down",
            {
                {"surfaces", m_surfaces.size()},
            });

        // Release only after a safe disposition: quiescence is established
        // WITHOUT releasing, and an UNKNOWN outcome retains every GPU object
        // (fence alive, deferred entries held, surfaces and queue untouched)
        // for process exit — the OS reclaims retained objects. Only proven
        // idle or positively-confirmed removal proceeds below.
        const GpuQuiescenceResult quiescence = establishGpuQuiescence();
        std::error_code first_err = quiescence.m_error;
        if (quiescence.m_disposition == GpuQuiescence::kUnknown) {
            m_submit_quarantine = true;
            return first_err;
        }

        // Shutdown under load: retirement is the inverse of submission.
        // Proven idle retires through the fence shutdown (which waits the
        // last submission only when one is outstanding — harmless after the
        // idle above). Positively-confirmed removal abandons wait-free and
        // releases without touching the device below. abandon() and
        // notifyDeviceLost() prove nothing by themselves and are never used
        // as proof on the UNKNOWN path (which returned above).
        if (quiescence.m_disposition == GpuQuiescence::kRemovalConfirmed) {
            m_submit_quarantine = true;
            // Confirmed removal releases without new device work: production queue submission after removal is
            // forbidden.
            m_frame_fence.abandon();
        } else {
            PPR_RETAIN_ERROR_ON_FAIL(Renderer, first_err, m_frame_fence.shutdown());
            if (first_err) {
                const bool confirmed_removal = first_err ==
                                                   std::make_error_code(std::errc::no_such_device_or_address) or
                                               m_frame_fence.isTerminal();
                m_submit_quarantine = true;
                if (not confirmed_removal) {
                    return first_err;
                }
            }
        }
        sweepCompleted_();
        std::ignore = m_deferred.drainAll();
        m_unretired_submits.clear();
        m_surface_readback = {}; // Only below the idle/removal proof guards.
        // The reset here happens AFTER GPU quiescence was proven or loss was
        // confirmed, so the frontier resets to "no proven retirement" for a
        // fresh start — never to an invented value.
        m_retirement_frontier = kFenceValueNone;
        m_last_submit_settlement = FrameSettlement::kRejected;
        m_credits.reset();
        m_submit_quarantine = false;
        m_injected_submit_failure = false;
        m_injected_quiescence_failure = std::error_code{};
        m_test_hold_sweep = false;
        // Mark retirement closed only AFTER every fence/credit/surface
        // resource was released above: post-shutdown sweeps (the lane's
        // final drain runs after this via stopRenderLane_()) then observe
        // a clean zero instead of the released fence's not_connected.
        m_shutdown_complete = true;

        // The FlatMap iterator yields a proxy/prvalue pair, so take entries by
        // value: binding to `auto&` fails. unconfigure() acts on the shared
        // object via ComPtr and `m_surfaces.clear()` performs the real release.
        for (auto entry: m_surfaces) {
            SurfaceRecord &record = entry.second;
            if (record.m_configured and record.m_surface) {
                PPR_RETAIN_ERROR_ON_FAIL(Renderer, first_err, record.m_surface->unconfigure());
                record.m_configured = false;
            }
            record.m_surface.setNull();
        }

        m_surfaces.clear();
        m_gpu_queries.setNull();
        m_gpu_query_fences = {};
        m_gpu_query_surface_frames = {};
        m_last_gpu_timing.reset();
        m_last_surface_gpu_timing.reset();
        m_gpu_timing_enabled = false;
        m_frame_encoders = {};
        m_provisioned_frame.reset();
        m_graphics_queue.setNull();
        m_rhi_service.reset();
        m_owner = std::thread::id{};
        return first_err;
    }

    bool Renderer::onRenderThread_() const noexcept {
        return std::this_thread::get_id() == m_owner;
    }

    void Renderer::notifyDeviceLost() noexcept {
        // GPU objects are gone (positively-confirmed removal ONLY — never a
        // generic UNKNOWN wait failure, which must retain instead): nothing in flight is worth waiting for.
        // Discard pending retirements outright (mirroring the pass-owned
        // cache contract), drop credits without completing them, and abandon
        // the fence — abandon(), never shutdown(), because shutdown() is
        // allowed to wait and this hook must stay wait-free. Surfaces and
        // the queue release below without touching the device; restart is
        // an explicit shutdown + initialize pair. Cancellation wakes waits,
        // it does not interrupt a driver present, so this hook never blocks
        // on the GPU.
        std::ignore = m_deferred.drainAll();
        m_unretired_submits.clear();
        m_surface_readback = {}; // This path requires positively confirmed removal.
        m_retirement_frontier = kFenceValueNone;
        m_last_submit_settlement = FrameSettlement::kRejected;
        m_credits.reset();
        m_submit_quarantine = false;
        m_injected_submit_failure = false;
        m_injected_quiescence_failure = std::error_code{};
        m_test_hold_sweep = false;
        m_frame_fence.abandon();
        for (auto entry: m_surfaces) {
            SurfaceRecord &record = entry.second;
            record.m_configured = false;
            record.m_depth_view.setNull();
            record.m_depth_texture.setNull();
            record.m_surface.setNull();
        }
        m_surfaces.clear();
        m_gpu_queries.setNull();
        m_gpu_query_fences = {};
        m_gpu_query_surface_frames = {};
        m_last_gpu_timing.reset();
        m_last_surface_gpu_timing.reset();
        m_gpu_timing_enabled = false;
        m_frame_encoders = {};
        m_provisioned_frame.reset();
        m_graphics_queue.setNull();
    }

    void Renderer::quarantineAdmission() noexcept {
        m_submit_quarantine = true;
    }

    void Renderer::setTestHoldSweep(const bool hold) noexcept {
        m_test_hold_sweep = hold;
    }

    void Renderer::driveQueueRetirementForTest() noexcept {
        // Backend retirement workaround, relocated from the production
        // notifyDeviceLost path (removed: reference speculation on a loss
        // hook): slang-rhi keeps submitted command buffers parked in the
        // queue's m_commandBuffersInFlight until a submit-time poll (or a
        // waitOnHost()) observes completion. Tests that inject loss AFTER
        // proven completion submit an empty submission purely to drive
        // that poll, on the owner thread, with every real value already
        // retired. Never called from a production path.
        if (m_graphics_queue) {
            rhi::SubmitDesc empty{};
            std::ignore = make_error_code(m_graphics_queue->submit(empty));
        }
    }

    std::optional<GpuFrameTiming> Renderer::lastGpuFrameTiming() const noexcept {
        if (not m_last_gpu_timing) {
            return m_last_surface_gpu_timing;
        }
        if (not m_last_surface_gpu_timing) {
            return m_last_gpu_timing;
        }
        return m_last_surface_gpu_timing->m_submission > m_last_gpu_timing->m_submission ? m_last_surface_gpu_timing
                                                                                         : m_last_gpu_timing;
    }

    std::optional<GpuFrameTiming> Renderer::lastSurfaceGpuFrameTiming() const noexcept {
        return m_last_surface_gpu_timing;
    }

    std::span<const GpuFrameTiming> Renderer::gpuPassTimings() const noexcept {
        return std::span{m_gpu_pass_timings}.first(m_gpu_pass_count);
    }

    RetiredGpuTimings Renderer::takeRetiredGpuTimings() noexcept {
        sweepCompleted_();

        auto timings = std::exchange(m_retired_gpu_timings, RetiredGpuTimings{});
        timings.m_supported = m_gpu_queries.get() != nullptr;
        if (m_gpu_timing_enabled) {
            timings.m_pending = m_gpu_query_fences;
        }

        return timings;
    }

    GpuSceneRange Renderer::sceneGpuRange(const EGpuSceneRange range) noexcept {
        if (not m_encoding_gpu_timing) {
            return {};
        }

        const u32 slot = *m_encoding_gpu_timing;
        const u32 child = static_cast<u32>(range);
        const u32 first = 2u * (slot * (1u + kGpuSceneRangeCount) + child + 1u);
        return {m_gpu_queries.get(), &m_gpu_query_ranges[slot][child], first};
    }

    std::optional<u32> Renderer::beginGpuTiming_(
        rhi::ICommandEncoder &encoder, const bool surface_frame, const string_literal label,
        const std::optional<GpuStageIdentity> timing) noexcept {
        if (not m_gpu_timing_enabled) {
            return {};
        }
        for (u32 slot = 0u; slot < m_gpu_query_fences.size(); ++slot) {
            if (m_gpu_query_fences[slot] != kFenceValueNone) {
                continue;
            }
            constexpr u32 stride = 2u * (1u + kGpuSceneRangeCount);
            const auto error = make_error_code(m_gpu_queries->reset(slot * stride, stride));
            if (error) {
                // Timing is optional, but a failed query must never be reused.
                PPR_LOG_WARNING_ON_FAIL(Renderer, error);
                m_gpu_timing_enabled = false;
                m_last_gpu_timing.reset();
                m_last_surface_gpu_timing.reset();
                return {};
            }
            m_gpu_query_surface_frames[slot] = surface_frame;
            m_gpu_query_labels[slot] = std::string(label.view());
            m_gpu_query_stages[slot] = timing;
            m_gpu_query_ranges[slot] = {};
            encoder.writeTimestamp(m_gpu_queries, slot * stride);
            return slot;
        }
        return {}; // All pairs pending: omit telemetry without stalling admission.
    }

    void Renderer::collectGpuTimings_(
        const FenceCompletionValue completed, const TimePoint poll_start, const TimePoint poll_end) noexcept {
        if (not m_gpu_timing_enabled) {
            return;
        }
        for (u32 slot = 0u; slot < m_gpu_query_fences.size(); ++slot) {
            const auto fence = m_gpu_query_fences[slot];
            if (fence == kFenceValueNone) {
                continue;
            }

            auto &probe = m_surface_probes[slot];
            const bool surface = m_gpu_query_surface_frames[slot];
            if (fence > completed) {
                if (surface) {
                    probe.m_lower = poll_start;
                }
                continue;
            }

            // A query pair can resolve later than the fence. Preserve the
            // first observed completion even when the query needs a retry.
            if (surface and not probe.m_result) {
                using Milliseconds = std::chrono::duration<float, std::milli>;
                probe.m_result = SurfaceFenceTiming{
                    Milliseconds(probe.m_lower - probe.m_submit).count(),
                    Milliseconds(poll_end - probe.m_submit).count()};
            }

            const u32 first = slot * 2u * (1u + kGpuSceneRangeCount);
            std::error_code error{};
            bool pending = false;
            const auto read_pair = [&](const u32 query) -> std::optional<float> {
                rhi::QueryResultState state{};
                error = make_error_code(m_gpu_queries->getResultState(query, 2u, &state));
                if (error or state != rhi::QueryResultState::Resolved) {
                    pending = not error;
                    return {};
                }

                std::array<u64, 2u> ticks{};
                error = make_error_code(m_gpu_queries->getResult(query, 2u, ticks.data()));
                if (error or ticks[1] < ticks[0]) {
                    return {};
                }

                return static_cast<float>(
                    static_cast<double>(ticks[1] - ticks[0]) * 1000.0 / m_gpu_timestamp_frequency);
            };

            const auto duration = read_pair(first);
            std::array<std::optional<float>, kGpuSceneRangeCount> children{};
            for (u32 child = 0u; child < children.size() and not pending and not error; ++child) {
                if (m_gpu_query_ranges[slot][child]) {
                    children[child] = read_pair(first + 2u * (child + 1u));
                }
            }

            if (error) {
                PPR_LOG_WARNING_ON_FAIL(Renderer, error);
                m_gpu_timing_enabled = false;
                m_last_gpu_timing.reset();
                m_last_surface_gpu_timing.reset();
                return;
            }
            if (pending) {
                continue;
            }

            if (duration) {
                const GpuFrameTiming timing{
                    fence, *duration, m_gpu_query_surface_frames[slot], m_gpu_query_labels[slot],
                    m_gpu_query_stages[slot], children, surface ? probe.m_result : std::nullopt};
                if (timing.m_stage) {
                    PPR_ASSERT(m_retired_gpu_timings.m_count < m_retired_gpu_timings.m_samples.size());
                    m_retired_gpu_timings.m_samples[m_retired_gpu_timings.m_count++] = timing;
                }

                if (not m_last_gpu_timing or fence > m_last_gpu_timing->m_submission)
                    m_last_gpu_timing = timing;

                if (timing.m_surface_frame and
                    (not m_last_surface_gpu_timing or fence > m_last_surface_gpu_timing->m_submission))
                    m_last_surface_gpu_timing = timing;

                u32 pass_slot = m_gpu_pass_count;
                for (u32 index = 0u; index < m_gpu_pass_count; ++index) {
                    if (m_gpu_pass_timings[index].m_label == timing.m_label) {
                        pass_slot = index;
                        break;
                    }
                }
                if (pass_slot < m_gpu_pass_timings.size() and
                    (pass_slot == m_gpu_pass_count or fence > m_gpu_pass_timings[pass_slot].m_submission)) {
                    m_gpu_pass_timings[pass_slot] = timing;
                    if (pass_slot == m_gpu_pass_count) {
                        ++m_gpu_pass_count;
                    }
                }
            }
            m_gpu_query_fences[slot] = kFenceValueNone;
        }
    }

    void Renderer::sweepCompleted_() noexcept {
        // Tests-only delayed-completion seam: while held, real submits stay
        // outstanding (no reclaim, no credit return) so the test can assert
        // two TRULY PENDING submissions via real fence values.
        if (m_test_hold_sweep) {
            return;
        }
        const auto poll_start = m_clock->now();
        const Expected<FenceCompletionValue> completed = m_frame_fence.pollCompleted();
        const FenceCompletionValue known = completed.has_value() ? *completed : m_frame_fence.completed();
        if (completed) {
            collectGpuTimings_(known, poll_start, m_clock->now());
        }
        std::ignore = m_deferred.reclaim(known);
        std::size_t kept = 0u;
        // Frontier is the maximum of values whose entries actually left the
        // set below — proven by completion, never invented by poll failure,
        // a hold seam, or a removal.
        FenceCompletionValue retired_max = m_retirement_frontier;
        for (std::size_t index = 0u; index < m_unretired_submits.size(); ++index) {
            if (m_unretired_submits[index] <= known) {
                // Exactly one credit return per submitted value: the value
                // leaves the set here, so it can never return twice. A
                // failed poll keeps every value (no invented completion).
                std::ignore = m_credits.release();
                retired_max = std::max(retired_max, m_unretired_submits[index]);
            } else {
                if (kept != index) {
                    m_unretired_submits[kept] = m_unretired_submits[index];
                }
                ++kept;
            }
        }
        m_unretired_submits.resize(kept);
        m_retirement_frontier = retired_max;
    }

    void Renderer::retireFrame_(const FenceCompletionValue submitted_value, const FrameSettlement settlement) noexcept {
        m_last_submit_settlement = settlement;
        switch (settlement) {
            case FrameSettlement::kSubmitted:
                // The credit travels with the submission: it returns in a
                // later sweep once the fence passes this value (often the
                // very next sweep below, since present already throttled the
                // frame). The reserve in initialize() keeps this push
                // allocation-free within the credit bound.
                m_unretired_submits.push_back(submitted_value);
                break;
            case FrameSettlement::kSubmitFailed:
                // Possibly executed: stop admission and HOLD the credit
                // (never returned early, never reused) until shutdown
                // proves idle or notifyDeviceLost confirms the loss. The
                // signal value was never committed, so no ambiguous value
                // can ever be waited on or recycled.
                m_submit_quarantine = true;
                break;
            case FrameSettlement::kRejected:
                // Definitely unsubmitted: nothing references this frame's
                // writes, so the credit returns immediately — still exactly
                // once per admitted frame.
                std::ignore = m_credits.release();
                break;
        }
        sweepCompleted_();
    }

    std::error_code Renderer::admitFrame_() {
        // Nonblocking admission: probe (quarantine/terminal/sweep/capacity
        // with distinct codes) without taking anything, then take one
        // credit. Single lane, so nothing interleaves between probe and
        // acquire: a successful probe always has a credit below.
        if (const std::error_code probe_err = checkFrameAdmission()) [[unlikely]] {
            return probe_err;
        }
        return m_credits.acquire();
    }

    std::error_code Renderer::checkFrameAdmission() {
        // A quarantined submit failure parks the pipeline until teardown
        // settles it (proven idle or confirmed loss): parked admission is a
        // teardown/recovery signal, never capacity backpressure.
        if (m_submit_quarantine) [[unlikely]] {
            return std::make_error_code(std::errc::state_not_recoverable);
        }
        if (m_frame_fence.isTerminal()) [[unlikely]] {
            return std::make_error_code(std::errc::no_such_device_or_address);
        }
        // Sweep completions first so a finished frame never squats a credit.
        sweepCompleted_();
        // Recheck AFTER sweeping: the sweep's poll may have observed the
        // removal sentinel and latched terminal mid-sweep — never admit
        // past it. Only capacity-busy survives as the skippable outcome.
        if (m_frame_fence.isTerminal()) [[unlikely]] {
            return std::make_error_code(std::errc::no_such_device_or_address);
        }
        if (m_credits.outstanding() >= m_credits.capacity()) [[unlikely]] {
            return std::make_error_code(std::errc::device_or_resource_busy);
        }
        return default_value_v;
    }

    void Renderer::setInjectedSubmitFailure(const bool fail) noexcept {
        m_injected_submit_failure = fail;
    }

    Expected<FenceCompletionValue> Renderer::submitAndSignal_(rhi::ICommandBuffer *const command_buffer) {
        if (not m_frame_fence.isInitialized() or not m_graphics_queue or command_buffer == nullptr) [[unlikely]] {
            return std::unexpected{std::make_error_code(std::errc::not_connected)};
        }
        // After-execute placement on the single graphics queue: the value is
        // signalled once this submission's work completes. The value is
        // committed ONLY on success — a failed submit burns the internal
        // queue ID at most, never the app-owned monotonic sequence. A
        // failed submit may still have executed, so the caller must
        // quarantine the frame (never a normal release).
        const FenceCompletionValue value = m_frame_fence.nextValue();
        if (m_injected_submit_failure) [[unlikely]] {
            // Gate 1 determinism seam (tests only): simulates the
            // device-removed class where the signal may have failed AFTER
            // execute. No backend work runs and no value is committed.
            return std::unexpected{std::make_error_code(std::errc::io_error)};
        }
        rhi::ICommandBuffer *command_buffers[] = {command_buffer};
        rhi::IFence *signal_fences[] = {m_frame_fence.fence()};
        const u64 signal_values[] = {value};
        rhi::SubmitDesc submit_desc{};
        submit_desc.commandBuffers = command_buffers;
        submit_desc.commandBufferCount = 1u;
        submit_desc.signalFences = signal_fences;
        submit_desc.signalFenceValues = signal_values;
        submit_desc.signalFenceCount = 1u;
        if (const std::error_code err = make_error_code(m_graphics_queue->submit(submit_desc))) [[unlikely]] {
            return std::unexpected{err};
        }
        m_frame_fence.commitSubmitted(value);
        return value;
    }

    std::error_code Renderer::waitForFrameFence_(const FenceCompletionValue value) noexcept {
        const TimePoint started = m_clock->now();
        const std::error_code error = m_frame_fence.waitFor(value);
        m_gpu_wait += m_clock->now() - started;
        return error;
    }

    std::error_code Renderer::waitForFenceValue(const FenceCompletionValue value) {
        if (m_rhi_service.isValid() and not onRenderThread_()) [[unlikely]] {
            return std::make_error_code(std::errc::operation_not_permitted);
        }
        return waitForFrameFence_(value);
    }

    std::error_code Renderer::retireCompletedFrames() {
        const hal::ProfileScope scope_frame_retire{"PPR.Frame.Retire"};
        // Post-shutdown: the fence/queue/service are released, so a poll
        // would report not_connected. Retirement is DONE at that point —
        // report the proven clean state, never an invented failure. Real
        // poll failures still surface while the renderer is live.
        if (m_shutdown_complete) [[unlikely]] {
            return default_value_v;
        }
        if (m_rhi_service.isValid() and not onRenderThread_()) [[unlikely]] {
            return std::make_error_code(std::errc::operation_not_permitted);
        }
        sweepCompleted_();
        const Expected<FenceCompletionValue> retired = m_frame_fence.pollCompleted();
        if (not retired) {
            return retired.error();
        }
        return default_value_v;
    }

    std::error_code Renderer::provisionFrameCommands(const u64 frame_id, const u32 count) {
        PPR_ASSERT(onRenderThread_() and not m_provisioned_frame and count <= m_frame_encoders.size());
        for (auto &encoder: std::span{m_frame_encoders}.first(count)) {
            if (not encoder) {
                PPR_RETURN_ERROR_ON_FAIL(
                    Renderer,
                    rhi::countFrameCommandEncoder(m_graphics_queue->createCommandEncoder(encoder.writeRef())));
            }
        }

        m_provisioned_frame = frame_id;
        return {};
    }

    void Renderer::finishFrameCommands() noexcept {
        m_frame_encoders = {};
        m_provisioned_frame.reset();
    }

    std::error_code Renderer::takeFrameEncoder_(
        const std::optional<GpuStageIdentity> timing, rhi::ComPtr<rhi::ICommandEncoder> &encoder) {
        if (timing and m_provisioned_frame == timing->m_frame_id) {
            for (auto &available: m_frame_encoders) {
                if (available) {
                    encoder = std::move(available);
                    return {};
                }
            }

            return std::make_error_code(std::errc::device_or_resource_busy);
        }

        PPR_RETURN_ERROR_ON_FAIL(
            Renderer, rhi::countFrameCommandEncoder(m_graphics_queue->createCommandEncoder(encoder.writeRef())));
        return {};
    }

    FenceCompletionValue Renderer::lastSubmittedFenceValue() const noexcept {
        return m_frame_fence.lastSubmitted();
    }

    FenceCompletionValue Renderer::completedFenceValue() const noexcept {
        return m_frame_fence.completed();
    }

    u32 Renderer::outstandingFrameCount() const noexcept {
        return m_credits.outstanding();
    }

    SurfaceGeneration Renderer::surfaceGenerationFor(const WindowHandle window_handle) const noexcept {
        const auto it = m_surfaces.find(window_handle);
        if (it == m_surfaces.end()) {
            return kSurfaceGenerationNone;
        }
        return it->second.m_generation;
    }

    bool Renderer::isSurfaceWorkObsolete(const SurfaceIdentity identity) const noexcept {
        const auto it = m_surfaces.find(identity.m_handle);
        if (it == m_surfaces.end()) {
            return identity.m_generation != kSurfaceGenerationNone;
        }
        return ::pP::isSurfaceWorkObsolete(true, identity.m_generation, it->second.m_generation);
    }

    std::error_code Renderer::waitOnHost() {
        const hal::ProfileScope scope{"App.Renderer.WaitOnHost", hal::profile_blocking_category};
        if (m_rhi_service.isValid() and not onRenderThread_()) [[unlikely]] {
            return std::make_error_code(std::errc::operation_not_permitted);
        }

        if (m_graphics_queue) {
            rhi::countFrameCompletionWait();
            const TimePoint started = m_clock->now();
            const std::error_code error = make_error_code(m_graphics_queue->waitOnHost());
            m_gpu_wait += m_clock->now() - started;
            PPR_RETURN_ERROR_ON_FAIL(Renderer, error);
        }
        return default_value_v;
    }

    GpuQuiescenceResult Renderer::establishGpuQuiescence() {
        // Tests-only injected outcome: classified exactly like a backend
        // wait with the same error (a healthy fence + generic failure is
        // UNKNOWN without removal marking). Never touches the backend.
        if (m_injected_quiescence_failure) {
            const std::error_code injected = m_injected_quiescence_failure;
            const bool confirmed_removal = injected == std::make_error_code(std::errc::no_such_device_or_address) or
                                           m_frame_fence.isTerminal();
            return GpuQuiescenceResult{
                .m_disposition = confirmed_removal ? GpuQuiescence::kRemovalConfirmed : GpuQuiescence::kUnknown,
                .m_error = injected,
            };
        }
        if (const std::error_code wait_err = waitOnHost()) {
            // A failed host wait is UNKNOWN completion, never confirmed
            // loss — except a positively-confirmed removal code (or a fence
            // that already latched terminal, e.g. via the removal sentinel
            // observed mid-frame). Nothing is released or reused here.
            const bool confirmed_removal = wait_err == std::make_error_code(std::errc::no_such_device_or_address) or
                                           m_frame_fence.isTerminal();
            return GpuQuiescenceResult{
                .m_disposition = confirmed_removal ? GpuQuiescence::kRemovalConfirmed : GpuQuiescence::kUnknown,
                .m_error = wait_err,
            };
        }
        return GpuQuiescenceResult{.m_disposition = GpuQuiescence::kIdleProven, .m_error = default_value_v};
    }

    void Renderer::setInjectedQuiescenceFailureForTest(const std::error_code error) noexcept {
        m_injected_quiescence_failure = error;
    }

    rhi::ICommandQueue *Renderer::graphicsQueueForTest() const noexcept {
        return m_graphics_queue.get();
    }

    std::error_code Renderer::render(
        string_literal description, const rhi::RenderPassDesc &render_pass,
        const std::initializer_list<DrawSubmission> draws, const std::optional<PreRenderCallback> prepare,
        const std::optional<PostRenderCallback> finalize, const std::optional<GpuStageIdentity> timing) {
        const hal::ProfileScope scope{"App.Renderer.Render"};
        // Off-thread (affinity) rejection: definitely unsubmitted, no credit
        // taken — and owner-confined state untouched. The settlement member
        // stays whatever the owner thread last stamped (this wrong-thread
        // call must never race it); the caller classifies this invocation
        // as definitely-rejected from the returned error alone.
        if (m_rhi_service.isValid() and not onRenderThread_()) [[unlikely]] {
            return std::make_error_code(std::errc::operation_not_permitted);
        }

        return renderDraws_(
            description, render_pass, std::span{draws.begin(), draws.size()}, prepare, finalize, timing);
    }

    std::error_code Renderer::renderDraws_(
        string_literal description, const rhi::RenderPassDesc &render_pass, const std::span<const DrawSubmission> draws,
        const std::optional<PreRenderCallback> prepare, const std::optional<PostRenderCallback> finalize,
        const std::optional<GpuStageIdentity> timing) {
        const hal::ProfileScope scope_profile{"App.Renderer.Draws"};
        // Pre-guard rejections (F1 stale fate): definitely unsubmitted, no
        // credit taken — stamp kRejected so this call never inherits the
        // previous frame's settlement. Only admitted frames ride the
        // retireFrame_ guard below.
        if (not m_graphics_queue or not m_rhi_service.isValid()) [[unlikely]] {
            m_last_submit_settlement = FrameSettlement::kRejected;
            return std::make_error_code(std::errc::not_connected);
        }

        // Nonblocking admission BEFORE construction: sweep completions
        // first so a finished frame never squats a credit, then take one.
        // Capacity-busy fails the frame closed WITHOUT building anything
        // (single lane: the caller retries with a fresh frame; the Editor
        // maps only capacity-busy to a dropped frame, never an app
        // failure). Quarantine/terminal failures carry their distinct codes
        // to teardown/recovery — never suppressed as dropped frames.
        // Exactly one settlement per admitted frame rides the defer below.
        if (const std::error_code err = admitFrame_()) [[unlikely]] {
            m_last_submit_settlement = FrameSettlement::kRejected;
            return err;
        }
        FenceCompletionValue submitted_value{kFenceValueNone};
        FrameSettlement settlement{FrameSettlement::kRejected};
        PPR_DEFER {
            retireFrame_(submitted_value, settlement);
        };

        const auto scope = mem::ScratchPad::open();

        RenderPipelineSignature pipeline_signature{};
        int2 target_extent{zero_v};
        if (const std::error_code signature_err = buildRenderSignature_(render_pass, pipeline_signature, target_extent))
            [[unlikely]] {
            return signature_err;
        }

        rhi::ComPtr<rhi::ICommandEncoder> encoder;
        PPR_RETURN_ERROR_ON_FAIL(Renderer, takeFrameEncoder_(timing, encoder));

        const auto timing_slot = beginGpuTiming_(*encoder, false, description, timing);
        m_last_submit_gpu_timed = timing_slot.has_value();
        m_encoding_gpu_timing = timing ? timing_slot : std::nullopt;
        PPR_DEFER {
            m_encoding_gpu_timing.reset();
        };
        const FenceCompletionValue completed = m_frame_fence.completed();
        const auto wait_for_fence = [this](const FenceCompletionValue value) -> std::error_code {
            return waitForFrameFence_(value);
        };
        const auto surface_generation = timing ? timing->m_surface_generation : kSurfaceGenerationNone;
        const auto encoded = encodeRenderPass_(
            *encoder, description, render_pass, pipeline_signature, target_extent, draws, m_rhi_service->getDevice(),
            completed, wait_for_fence, prepare, surface_generation);
        if (not encoded) {
            return encoded.error();
        }
        if (*encoded == ERenderPreparation::deferred) {
            return {};
        }

        // Command tail: same encoder, after the pass encoder has ended and
        // before finish/submit. A failure abandons the encoder, so nothing is
        // submitted and the scope guard above settles a definite rejection.
        // The callback borrows the encoder and cannot outlive this call.
        if (finalize) {
            PPR_RETURN_ERROR_ON_FAIL(
                Renderer, (*finalize)(PreRenderContext{
                              .m_device = m_rhi_service->getDevice(),
                              .m_encoder = *encoder,
                              .m_completed_fence_value = completed,
                              .m_wait_for_fence = wait_for_fence,
                              .m_surface_generation = surface_generation,
                          }));
        }

        if (timing_slot) {
            encoder->writeTimestamp(m_gpu_queries, *timing_slot * 2u * (1u + kGpuSceneRangeCount) + 1u);
        }
        rhi::ComPtr<rhi::ICommandBuffer> command_buffer;
        PPR_RETURN_ERROR_ON_FAIL(Renderer, encoder->finish(command_buffer.writeRef()));
        const Expected<FenceCompletionValue> submitted = submitAndSignal_(command_buffer.get());
        if (not submitted) [[unlikely]] {
            // Possibly executed: quarantine (admission stops, credit held)
            // rather than a normal release. The value was never committed,
            // so no ambiguous value can be reused.
            settlement = FrameSettlement::kSubmitFailed;
            return submitted.error();
        }
        submitted_value = *submitted;
        if (timing_slot) {
            m_gpu_query_fences[*timing_slot] = *submitted;
        }
        settlement = FrameSettlement::kSubmitted;
        return default_value_v;
    }

    std::error_code Renderer::renderToTexture(
        rhi::ITexture &render_target, const std::initializer_list<DrawSubmission> draws,
        const ColorAttachmentOps &options, const std::optional<PreRenderCallback> prepare,
        const std::optional<PostRenderCallback> finalize, const std::optional<GpuStageIdentity> timing) {
        if (m_rhi_service.isValid() and not onRenderThread_()) [[unlikely]] {
            return std::make_error_code(std::errc::operation_not_permitted);
        }

        // Hold the view: getDefaultView() returns an owning ComPtr and the
        // attachment only borrows it — binding the temporary dangles.
        const rhi::ComPtr<rhi::ITextureView> target_view = render_target.getDefaultView();
        rhi::RenderPassColorAttachment color_attachment{};
        color_attachment.view = target_view.get();
        applyColorAttachmentOps_(color_attachment, options);

        // A texture label is optional; an unlabeled target must not build an
        // invalid string view for GPU timing and diagnostics.
        const char *const target_label = render_target.getDesc().label != nullptr ? render_target.getDesc().label
                                                                                  : "render target";
        const string_literal description{std::in_place, target_label};
        return render(
            description,
            rhi::RenderPassDesc{
                .colorAttachments = &color_attachment,
                .colorAttachmentCount = 1u,
            },
            draws, prepare, finalize, timing);
    }

    // ------------------------------------------------------------------
    // window surface lifecycle and presentation
    // ------------------------------------------------------------------

    std::error_code Renderer::prepareSurfaceReadback_(rhi::ITexture &image) {
        PPR_RETURN_ERROR_ON_FAIL(
            Renderer, not m_surface_readback.m_buffer ? std::error_code{}
                                                      : std::make_error_code(std::errc::device_or_resource_busy));

        const auto &description = image.getDesc();
        const bool format = description.format == rhi::Format::RGBA8Unorm or
                            description.format == rhi::Format::RGBA8UnormSrgb or
                            description.format == rhi::Format::BGRA8Unorm or
                            description.format == rhi::Format::BGRA8UnormSrgb;
        PPR_RETURN_ERROR_ON_FAIL(
            Renderer,
            format and
                    description.sampleCount == 1u and
                    (static_cast<u32>(description.usage) & static_cast<u32>(rhi::TextureUsage::CopySource)) != 0u
                ? std::error_code{}
                : std::make_error_code(std::errc::not_supported));

        // A portable diagnostic copy layout, not the image's opaque native
        // storage layout. Power-of-two alignment makes the maximum a common
        // multiple; RGBA/BGRA8 additionally requires whole four-byte texels.
        std::size_t required_alignment{};
        PPR_RETURN_ERROR_ON_FAIL(
            Renderer, m_rhi_service->getDevice().getTextureRowAlignment(description.format, &required_alignment));
        PPR_RETURN_ERROR_ON_FAIL(
            Renderer, std::has_single_bit(required_alignment) ? std::error_code{}
                                                              : std::make_error_code(std::errc::not_supported));
        const auto row_alignment = std::max(std::size_t{256u}, required_alignment);
        PPR_RETURN_ERROR_ON_FAIL(
            Renderer, row_alignment % required_alignment == 0u and row_alignment % 4u == 0u
                          ? std::error_code{}
                          : std::make_error_code(std::errc::not_supported));

        rhi::SubresourceLayout layout{};
        PPR_RETURN_ERROR_ON_FAIL(Renderer, image.getSubresourceLayout(0u, row_alignment, &layout));
        PPR_RETURN_ERROR_ON_FAIL(
            Renderer, layout.size.width > 0u and
                              layout.size.height > 0u and
                              layout.size.depth == 1u and
                              layout.size.width <= static_cast<u32>((std::numeric_limits<int>::max)()) and
                              layout.size.height <= static_cast<u32>((std::numeric_limits<int>::max)()) and
                              layout.colPitch == 4u and
                              layout.blockWidth == 1u and
                              layout.blockHeight == 1u and
                              layout.rowCount == layout.size.height and
                              layout.rowPitch % row_alignment == 0u and
                              layout.rowPitch >= u64{layout.size.width} * 4u and
                              layout.rowPitch <= (std::numeric_limits<u64>::max)() / layout.size.height and
                              layout.sizeInBytes >= layout.rowPitch * layout.size.height and
                              layout.sizeInBytes <= (std::numeric_limits<std::size_t>::max)() and
                              layout.sizeInBytes <= m_rhi_service->getDevice().getInfo().limits.maxBufferSize
                          ? std::error_code{}
                          : std::make_error_code(std::errc::value_too_large));

        rhi::BufferDesc buffer{};
        buffer.size = layout.sizeInBytes;
        buffer.usage = rhi::BufferUsage::CopyDestination;
        buffer.defaultState = rhi::ResourceState::CopyDestination;
        buffer.memoryType = rhi::MemoryType::ReadBack;
        buffer.label = "one-shot final interactive frame readback";
        rhi::ComPtr<rhi::IBuffer> candidate;
        PPR_RETURN_ERROR_ON_FAIL(
            Renderer, m_rhi_service->getDevice().createBuffer(buffer, nullptr, candidate.writeRef()));

        m_surface_readback.m_buffer = std::move(candidate);
        m_surface_readback.m_layout = layout;
        m_surface_readback.m_format = description.format;
        m_surface_readback.m_fate = ReadbackFate::unsubmitted;
        return {};
    }

    Expected<std::shared_ptr<const SurfaceFramePixels>> Renderer::completeSurfaceReadback_() {
        const hal::ProfileScope scope{"App.Renderer.SurfaceReadback"};
        auto &stage = m_surface_readback;
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            Renderer, stage.m_buffer and stage.m_fate == ReadbackFate::accepted and stage.m_fence != kFenceValueNone
                          ? std::error_code{}
                          : std::make_error_code(std::errc::operation_not_permitted));

        {
            const hal::ProfileScope wait_scope{"App.Renderer.SurfaceReadback.Wait", hal::profile_blocking_category};
            PPR_RETURN_UNEXPECTED_ON_FAIL(Renderer, waitForFenceValue(stage.m_fence));
        }

        auto pixels = std::make_shared<SurfaceFramePixels>();
        pixels->m_bytes.resize(static_cast<std::size_t>(stage.m_layout.sizeInBytes), std::byte{});
        pixels->m_row_pitch = stage.m_layout.rowPitch;
        pixels->m_extent = int2{
            static_cast<int>(stage.m_layout.size.width), static_cast<int>(stage.m_layout.size.height)};
        pixels->m_format = stage.m_format;
        pixels->m_submission = stage.m_fence;

        const u64 rows = stage.m_layout.size.height;
        const u64 row_bytes = u64{stage.m_layout.size.width} * 4u;
        const u64 pitch = stage.m_layout.rowPitch;
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            Renderer, rows > 0u and
                              row_bytes > 0u and
                              row_bytes <= pitch and
                              pitch <= (std::numeric_limits<u64>::max)() / rows and
                              pitch * rows <= stage.m_buffer->getDesc().size and
                              pitch * rows <= pixels->m_bytes.size()
                          ? std::error_code{}
                          : std::make_error_code(std::errc::value_too_large));

        void *mapped{};
        auto &device = m_rhi_service->getDevice();
        PPR_RETURN_UNEXPECTED_ON_FAIL(Renderer, device.mapBuffer(stage.m_buffer, rhi::CpuAccessMode::Read, &mapped));
        std::error_code error = mapped != nullptr ? std::error_code{} : std::make_error_code(std::errc::io_error);
        if (mapped != nullptr) {
            // Copy meaningful pixels only. GPU row padding is unspecified;
            // value-initialized CPU row padding and any layout tail stay zero.
            const auto *source = static_cast<const std::byte *>(mapped);
            for (u64 row = 0u; row < rows; ++row) {
                const auto offset = static_cast<std::size_t>(row * pitch);
                std::memcpy(pixels->m_bytes.data() + offset, source + offset, static_cast<std::size_t>(row_bytes));
            }
        }

        PPR_RETAIN_ERROR_ON_FAIL(Renderer, error, device.unmapBuffer(stage.m_buffer));
        PPR_RETURN_UNEXPECTED_ON_FAIL(Renderer, error);

        PPR_LOG(
            Renderer, info, "Final surface readback completed",
            {{"width", pixels->m_extent.x}, {"height", pixels->m_extent.y},
                {"format", rhi::getFormatInfo(pixels->m_format).name}, {"row_pitch", pixels->m_row_pitch},
                {"fence", u64{pixels->m_submission}}, {"gpu_bytes", stage.m_layout.sizeInBytes},
                {"cpu_bytes", pixels->m_bytes.size()}});

        m_surface_readback = {}; // The actual fence is complete and unmap succeeded.
        return std::shared_ptr<const SurfaceFramePixels>{std::move(pixels)};
    }

    // Surface-hoisted pipeline-signature resolution, one call per pass in
    // phase 1. A signature is a function of the surface shape ONLY — (color
    // formats, sample count, depth format) — so it changes on resize, never per
    // frame: resizeWindowSurface_ recomputes the cached entries and a
    // steady-state frame reuses them here. Attachments are still validated on
    // every frame — the fail-closed kMaxColorFormats check stays on the
    // per-frame path, because the cache stores the signature VALUE and never a
    // "validated" verdict.
    //
    // The depth policy picks the cache slot (none / renderer_owned): the two
    // pass shapes keep separate entries, and external depth plus any pass
    // carrying extra color attachments is caller-shaped and never cached. A
    // stored entry is reused only while it still matches this frame's validated
    // pass and the surface's current extent; any disagreement records a shape
    // change that never went through a resize, so the entry is recomputed
    // (fail-safe) instead of a stale value being published.
    std::error_code Renderer::surfaceSignature_(
        SurfaceRecord &record, const SurfaceRenderPass &surface_pass, const rhi::RenderPassDesc &render_pass,
        RenderPipelineSignature &out_signature, int2 &out_target_extent) {
        RenderPipelineSignature validated{};
        int2 validated_extent{zero_v};
        PPR_RETURN_ERROR_ON_FAIL(Renderer, buildRenderSignature_(render_pass, validated, validated_extent));

        SurfaceSignatureCache *cache = nullptr;
        if (surface_pass.m_depth_policy != ESurfaceDepthPolicy::external and
            surface_pass.m_additional_colors.size() == 0u) {
            cache = std::addressof(record.m_signatures[static_cast<std::size_t>(surface_pass.m_depth_policy)]);
        }

        const bool reusable = cache != nullptr and
                              cache->m_valid and
                              cache->m_depth_policy == surface_pass.m_depth_policy and
                              cache->m_extent.x == record.m_extent.x and
                              cache->m_extent.y == record.m_extent.y and
                              cache->m_extent.x == validated_extent.x and
                              cache->m_extent.y == validated_extent.y and
                              cache->m_signature == validated;
        if (reusable) {
            out_signature = cache->m_signature;
            out_target_extent = cache->m_extent;
            return default_value_v;
        }

        out_signature = validated;
        out_target_extent = validated_extent;
        if (cache != nullptr) {
            cache->m_depth_policy = surface_pass.m_depth_policy;
            cache->m_signature = validated;
            cache->m_extent = validated_extent;
            cache->m_valid = true;
        }
        return default_value_v;
    }

    std::error_code Renderer::renderAndPresent(
        const Window &window, const std::initializer_list<SurfaceRenderPass> passes) {
        return renderAndPresentImpl_(
            SurfaceWindowSnapshot{
                .m_handle = window.m_handle,
                .m_native = window.m_native,
                .m_display = window.m_display,
                .m_framebuffer_size = window.m_framebuffer_size,
                .m_title = window.m_title,
            },
            std::span<const SurfaceRenderPass>{passes.begin(), passes.size()},
            SurfaceIdentity{.m_handle = window.m_handle, .m_generation = kSurfaceGenerationNone});
    }

    std::error_code Renderer::renderAndPresent(
        const Window &window, const std::initializer_list<SurfaceRenderPass> passes, const SurfaceIdentity identity) {
        return renderAndPresentImpl_(
            SurfaceWindowSnapshot{
                .m_handle = window.m_handle,
                .m_native = window.m_native,
                .m_display = window.m_display,
                .m_framebuffer_size = window.m_framebuffer_size,
                .m_title = window.m_title,
            },
            std::span<const SurfaceRenderPass>{passes.begin(), passes.size()}, identity);
    }

    std::error_code Renderer::renderAndPresent(
        const SurfaceWindowSnapshot &window, const std::span<const SurfaceRenderPass> passes,
        const SurfaceIdentity identity, bool *const presented,
        std::shared_ptr<const SurfaceFramePixels> *const readback, bool *const image_acquired,
        std::error_code *const readback_error, const std::optional<GpuStageIdentity> timing,
        SurfaceTiming *const surface_timing) {
        return renderAndPresentImpl_(
            window, passes, identity, presented, readback, image_acquired, readback_error, timing, surface_timing);
    }

    std::error_code Renderer::renderAndPresentImpl_(
        const SurfaceWindowSnapshot &window, const std::span<const SurfaceRenderPass> passes,
        const SurfaceIdentity identity, bool *const presented, std::shared_ptr<const SurfaceFramePixels> *readback,
        bool *const image_acquired, std::error_code *const readback_error, const std::optional<GpuStageIdentity> timing,
        SurfaceTiming *const surface_timing) {
        if (surface_timing) {
            *surface_timing = {};
        }
        if (presented != nullptr) {
            *presented = false;
        }
        if (readback != nullptr) {
            readback->reset();
        }
        if (image_acquired != nullptr) {
            *image_acquired = false;
        }
        if (readback_error != nullptr) {
            *readback_error = {};
        }

        const hal::ProfileScope scope{"App.Renderer.Present"};
        // Pre-guard rejections (F1 stale fate): definitely unsubmitted, no
        // credit taken — stamp kRejected so THIS invocation never inherits
        // the previous frame's settlement. Only admitted frames ride the
        // retireFrame_ guard below. The off-thread (affinity) reject above
        // is the exception: it leaves the owner-confined settlement
        // untouched (never races an accepted fate the owner stamped) and the
        // caller classifies it from the returned error alone.
        if (m_rhi_service.isValid() and not onRenderThread_()) [[unlikely]] {
            return std::make_error_code(std::errc::operation_not_permitted);
        }
        if (readback != nullptr) {
            if (not m_surface_readback_enabled) {
                m_last_submit_settlement = FrameSettlement::kRejected;
                PPR_RETURN_ERROR_ON_FAIL(Renderer, std::make_error_code(std::errc::operation_not_permitted));
            }
        }

        if (not m_graphics_queue or not m_rhi_service.isValid()) [[unlikely]] {
            m_last_submit_settlement = FrameSettlement::kRejected;
            return std::make_error_code(std::errc::not_connected);
        }
        if (not window.m_handle) [[unlikely]] {
            m_last_submit_settlement = FrameSettlement::kRejected;
            return std::make_error_code(std::errc::no_such_device_or_address);
        }
        if (identity.m_handle and identity.m_handle != window.m_handle) [[unlikely]] {
            m_last_submit_settlement = FrameSettlement::kRejected;
            return std::make_error_code(std::errc::invalid_argument);
        }

        // Nonblocking admission BEFORE any backend work: capacity-busy
        // fails the frame closed with no packet consumed and no surface
        // touched, while quarantine/terminal failures propagate under their
        // distinct codes. Exactly one settlement per admitted frame rides
        // the defer below, including every rejection and failure path.
        if (const std::error_code err = admitFrame_()) [[unlikely]] {
            m_last_submit_settlement = FrameSettlement::kRejected;
            return err;
        }
        FenceCompletionValue submitted_value{kFenceValueNone};
        FrameSettlement settlement{FrameSettlement::kRejected};
        PPR_DEFER {
            retireFrame_(submitted_value, settlement);
        };

        // Generational gate against the EXISTING record, BEFORE surface
        // control: the incoming claim is checked before any reconfiguration.
        // A mismatch that predates this frame retires as obsolete with no
        // backend work and no reconfigure. Only a claim that matched the
        // pre-frame generation (or no claim, or no record yet) proceeds; a
        // resize below then mints G+1 for this same frame, which proceeds by
        // construction — a packet is never reconfigured and then rejected
        // for that same reconfigure.
        {
            const auto existing = m_surfaces.find(window.m_handle);
            if (existing == m_surfaces.end() and identity.m_generation != kSurfaceGenerationNone) {
                return std::make_error_code(std::errc::resource_unavailable_try_again);
            }
            if (existing != m_surfaces.end() and
                identity.m_generation != kSurfaceGenerationNone and
                ::pP::isSurfaceWorkObsolete(true, identity.m_generation, existing->second.m_generation)) [[unlikely]] {
                PPR_LOG(
                    Renderer, info, "rejecting obsolete surface work before reconfiguration",
                    {
                        {"packet_generation", identity.m_generation},
                        {"record_generation", existing->second.m_generation},
                    });
                return std::make_error_code(std::errc::resource_unavailable_try_again);
            }
        }

        // Surface control is reconciled BEFORE acquisition (never after):
        // create/resize mints a fresh generation and revalidates every
        // signature against the new shape, so the current packet proceeds
        // against the surface it just shaped. The gate above already retired
        // every pre-existing mismatch, so no second check is needed below.
        //
        // The requested size can also repeat while the swapchain still holds
        // the extent the backend materialized last frame (it shapes the
        // swapchain to the live window, not to the request). That remembered
        // drift forces the same reconfigure, so a settled drag is never left
        // presenting a shape the record has not reconciled with.
        const bool provisioned = timing and m_provisioned_frame == timing->m_frame_id;
        SurfaceRecord *record = nullptr;
        if (const auto it = m_surfaces.find(window.m_handle); it == m_surfaces.end()) [[unlikely]] {
            if (provisioned) {
                return std::make_error_code(std::errc::resource_unavailable_try_again);
            }

            PPR_RETURN_ERROR_ON_FAIL(Renderer, createWindowSurface_(window, &record));
        } else {
            SurfaceRecord &existing = it->second;
            const bool requested_extent_changed = existing.m_extent.x != window.m_framebuffer_size.x or
                                                  existing.m_extent.y != window.m_framebuffer_size.y;
            const bool materialized_drift = existing.m_observed_extent.x != existing.m_extent.x or
                                            existing.m_observed_extent.y != existing.m_extent.y;
            if (requested_extent_changed or materialized_drift) [[unlikely]] {
                if (provisioned) {
                    return std::make_error_code(std::errc::resource_unavailable_try_again);
                }

                PPR_RETURN_ERROR_ON_FAIL(Renderer, resizeWindowSurface_(existing, window.m_framebuffer_size));
            }
            record = std::addressof(existing);
        }

        // m_configured is the in-flight-work token: no claim means nothing was submitted, so restore may skip the
        // fence.
        if (not PPR_ENSURE(record->m_configured)) {
            return make_error_code(std::errc::resource_unavailable_try_again);
        }

        if (passes.empty()) [[unlikely]] {
            return std::make_error_code(std::errc::invalid_argument);
        }

        for (const SurfaceRenderPass &surface_pass: passes) {
            const bool invalid_depth_policy =
                (surface_pass.m_depth_policy == ESurfaceDepthPolicy::none and surface_pass.m_depth_stencil) or
                (surface_pass.m_depth_policy == ESurfaceDepthPolicy::renderer_owned and
                    (surface_pass.m_depth_stencil or not record->m_depth_texture or not record->m_depth_view)) or
                (surface_pass.m_depth_policy == ESurfaceDepthPolicy::external and not surface_pass.m_depth_stencil);
            if (invalid_depth_policy) [[unlikely]] {
                return std::make_error_code(std::errc::invalid_argument);
            }
        }

        rhi::ComPtr<rhi::ITexture> image;
        {
            const hal::ProfileScope scope_acquire{"App.Renderer.Acquire"};
            const auto start = m_clock->now();
            const auto acquire_error = make_error_code(record->m_surface->acquireNextImage(image.writeRef()));
            if (surface_timing) {
                surface_timing->m_acquire = m_clock->now() - start;
            }

            if (acquire_error == make_error_code(rhi::errc::pending)) {
                // No image was acquired. Refresh the outdated swapchain and retry next frame.
                if (provisioned) {
                    record->m_observed_extent = int2{0, 0};
                    return {};
                }

                PPR_RETURN_ERROR_ON_FAIL(Renderer, resizeWindowSurface_(*record, window.m_framebuffer_size));
                return {};
            }

            PPR_RETURN_ERROR_ON_FAIL(Renderer, acquire_error);
        }
        if (image_acquired != nullptr) {
            *image_acquired = true;
        }

        // Acquired-image settlement guard, armed IMMEDIATELY post-acquire:
        // every failure below (error code or exception from allocations
        // and draw callbacks) still settles the acquired image exactly
        // once. The normal path settles explicitly through settlePresent();
        // any unwind settles best-effort in the destructor (which never
        // throws and never masks the original failure). The guard borrows
        // the surface — the record outlives this call, and no map mutation
        // below can reseat it.
        struct AcquiredImageGuard {
            rhi::ISurface *m_surface{nullptr};
            bool m_settled{false};

            [[nodiscard]] std::error_code settlePresent() noexcept {
                if (m_settled or m_surface == nullptr) [[unlikely]] {
                    return std::make_error_code(std::errc::invalid_argument);
                }
                m_settled = true;
                return make_error_code(m_surface->present());
            }

            ~AcquiredImageGuard() noexcept {
                if (not m_settled and m_surface != nullptr) {
                    try {
                        std::ignore = m_surface->present();
                    } catch (...) {
                        // Unwind cleanup only: one fallback attempt, never replace the propagating primary failure.
                        // Normal settlePresent still returns its operational error to the caller.
                    }
                }
            }
        };
        AcquiredImageGuard acquired_guard{record->m_surface.get()};

        // Inner encoders/commands are destroyed before this guard. Rejected
        // copies may then release; unknown/accepted work keeps its fixed owner.
        PPR_DEFER {
            if (readback != nullptr and m_surface_readback.m_fate == ReadbackFate::unsubmitted) {
                m_surface_readback = {};
            }
        };

        // From here the acquired image owns a backend obligation:
        // acquire ⇒ present unconditionally. Every failure below records
        // first_err and skips forward work, but the present at the end
        // still runs (the debug layer enforces acquire→present pairing;
        // both backends deadlock the next acquire otherwise).
        std::error_code first_err{};
        const rhi::ComPtr<rhi::ITextureView> image_view = image->getDefaultView();

        // The acquired image is this frame's only materialized-extent
        // observation: the surface was configured with the requested size, but
        // the backend may shape the swapchain to the live window instead. A
        // disagreement is a transient of interactive resizing, not a violated
        // invariant, so it records the drop status (which skips encode/submit
        // below while the acquired image still meets its present obligation)
        // and remembers the observed extent so the next frame reconfigures
        // even when the requested size repeats.
        AttachmentInfo acquired_info{};
        if (const std::error_code err = inspectAttachment_(image_view.get(), &acquired_info)) {
            first_err = err;
        } else {
            record->m_observed_extent = acquired_info.m_extent;
            const bool materialized_drift = acquired_info.m_extent.x != record->m_extent.x or
                                            acquired_info.m_extent.y != record->m_extent.y;
            if (materialized_drift) [[unlikely]] {
                PPR_LOG(
                    Renderer, info, "acquired swapchain extent differs from the requested surface extent",
                    {
                        {"requested_width", record->m_extent.x},
                        {"requested_height", record->m_extent.y},
                        {"acquired_width", acquired_info.m_extent.x},
                        {"acquired_height", acquired_info.m_extent.y},
                        {"generation", record->m_generation},
                    });
                first_err = std::make_error_code(std::errc::resource_unavailable_try_again);
            }
        }

        // Fail early when the acquired backbuffer no longer matches the
        // resize-matched depth view instead of tripping per-frame validation.
        // Only passes selecting renderer-owned depth need the pair to match.
        // An extent mismatch no longer returns early: it records the error
        // (which skips encode/submit below) and flows into the
        // release/present path — acquire ⇒ present unconditionally.
        {
            bool wants_owned_depth = false;
            for (const SurfaceRenderPass &surface_pass: passes) {
                if (surface_pass.m_depth_policy == ESurfaceDepthPolicy::renderer_owned) {
                    wants_owned_depth = true;
                    break;
                }
            }

            if (wants_owned_depth and not first_err and record->m_depth_view) {
                AttachmentInfo depth_info{};
                if (const std::error_code depth_err = inspectAttachment_(record->m_depth_view.get(), &depth_info)) {
                    first_err = depth_err;
                } else if (acquired_info.m_extent.x != depth_info.m_extent.x or
                           acquired_info.m_extent.y != depth_info.m_extent.y) [[unlikely]] {
                    first_err = std::make_error_code(std::errc::invalid_argument);
                }
            }
        }

        const string_literal description{std::in_place, window.m_title.data()};

        // One arena scope for both phases: every descriptor built below points
        // into attachment storage owned by built_passes, and that storage must
        // outlive the encoder that records from it.
        const auto frame_scope = mem::ScratchPad::open();

        // Phase 1 — build. Assemble every pass's color attachments, depth
        // attachment, and descriptor, then resolve its pipeline signature and
        // reference extent, all before anything is recorded. The first failure
        // stops the build, so phase 2 never runs against a partial frame.
        // A failure recorded after acquisition (acquired-extent drift, depth
        // mismatch) has already armed the present-only path: no pass is built,
        // and a later successful resolve can never clear that status.
        Array<BuiltSurfacePass, mem::ScratchPad> built_passes;
        built_passes.reserve(passes.size());

        for (const SurfaceRenderPass &surface_pass: passes) {
            if (first_err) {
                break;
            }

            built_passes.push_back(BuiltSurfacePass{});
            BuiltSurfacePass &built = built_passes.back();

            built.m_color_attachments.reserve(1u + surface_pass.m_additional_colors.size());

            rhi::RenderPassColorAttachment surface_color{};
            surface_color.view = image_view.get();
            applyColorAttachmentOps_(surface_color, surface_pass.m_surface_color);
            built.m_color_attachments.push_back(surface_color);

            for (const rhi::RenderPassColorAttachment &attachment: surface_pass.m_additional_colors) {
                built.m_color_attachments.push_back(attachment);
            }

            switch (surface_pass.m_depth_policy) {
                case ESurfaceDepthPolicy::none: break;
                case ESurfaceDepthPolicy::renderer_owned:
                    built.m_depth_stencil = rhi::RenderPassDepthStencilAttachment{};
                    built.m_depth_stencil->view = record->m_depth_view.get();
                    break;
                case ESurfaceDepthPolicy::external: built.m_depth_stencil = *surface_pass.m_depth_stencil; break;
            }

            built.m_desc = rhi::RenderPassDesc{
                .colorAttachments = built.m_color_attachments.data(),
                .colorAttachmentCount = safe_narrowing(built.m_color_attachments.size()),
                .depthStencilAttachment = built.m_depth_stencil ? std::addressof(*built.m_depth_stencil) : nullptr,
            };
            built.m_draws = std::span<const DrawSubmission>{surface_pass.m_draws.begin(), surface_pass.m_draws.size()};
            built.m_prepare = surface_pass.m_prepare;

            first_err = surfaceSignature_(*record, surface_pass, built.m_desc, built.m_signature, built.m_extent);
            if (first_err) {
                break;
            }
        }

        // Phase 2 — encode. One encoder serves every pass of the frame: each
        // pass opens and closes its own render pass on it, then a single
        // finish + submit follows the loop. Every failure is retained rather
        // than returned so the already-acquired image still presents. A failed
        // pass skips every remaining pass and abandons the encoder without
        // finish/submit: the encoded-but-unsubmitted work is discarded when
        // the encoder is destroyed, while the present below still runs.
        // Completion for ring-slot reuse is polled once at frame start and
        // handed to every pass; growth/slot gates wait through the fence.
        {
            const hal::ProfileScope scope_submit{"App.Renderer.Submit"};
            const FenceCompletionValue completed = m_frame_fence.completed();
            const auto wait_for_fence = [this](const FenceCompletionValue value) -> std::error_code {
                return waitForFrameFence_(value);
            };
            // An extent mismatch recorded first_err above, so this block is
            // skipped and the frame becomes present-only: no encode, no
            // submit, but the acquired image still meets its obligation.
            if (not first_err) {
                rhi::ComPtr<rhi::ICommandEncoder> encoder;
                PPR_RETAIN_ERROR_ON_FAIL(Renderer, first_err, takeFrameEncoder_(timing, encoder));

                const auto timing_slot = not first_err ? beginGpuTiming_(*encoder, true, description, timing)
                                                       : std::nullopt;
                m_last_submit_gpu_timed = timing_slot.has_value();
                bool deferred = false;
                for (const BuiltSurfacePass &built: built_passes) {
                    if (first_err) {
                        break;
                    }
                    const auto encoded = encodeRenderPass_(
                        *encoder, description, built.m_desc, built.m_signature, built.m_extent, built.m_draws,
                        m_rhi_service->getDevice(), completed, wait_for_fence, built.m_prepare, record->m_generation);
                    if (not encoded) {
                        first_err = encoded.error();
                        break;
                    }
                    if (*encoded == ERenderPreparation::deferred) {
                        deferred = true;
                        break;
                    }
                }

                if (not first_err and not deferred and readback != nullptr) {
                    const auto error = prepareSurfaceReadback_(*image);
                    if (error and readback_error != nullptr) {
                        *readback_error = error;
                        readback = nullptr;
                    } else if (error) {
                        first_err = error;
                    } else {
                        const auto &stage = m_surface_readback;
                        encoder->copyTextureToBuffer(
                            stage.m_buffer, 0u, stage.m_layout.sizeInBytes, stage.m_layout.rowPitch, image, 0u, 0u,
                            {0, 0, 0}, stage.m_layout.size);
                        encoder->setTextureState(
                            image, {.layer = 0u, .layerCount = 1u, .mip = 0u, .mipCount = 1u},
                            rhi::ResourceState::Present);
                    }
                }

                if (not first_err and not deferred) {
                    if (timing_slot) {
                        encoder->writeTimestamp(m_gpu_queries, *timing_slot * 2u * (1u + kGpuSceneRangeCount) + 1u);
                    }
                    rhi::ComPtr<rhi::ICommandBuffer> command_buffer;
                    PPR_RETAIN_ERROR_ON_FAIL(Renderer, first_err, encoder->finish(command_buffer.writeRef()));
                    if (not first_err) {
                        // One monotonic value per frame SUBMIT, signalled
                        // after execute. A failed submit commits no value
                        // but may still have executed: the frame quarantines
                        // (admission stops, credit held) instead of
                        // releasing normally. A present failure below leaves
                        // the accepted submission GPU-pending until
                        // completion (or the device-loss teardown path) —
                        // never recycled early.
                        const auto before_capture_submit = readback != nullptr ? m_frame_fence.lastSubmitted()
                                                                               : kFenceValueNone;
                        // Mark BEFORE a possibly executing call. The fence
                        // frontier detects acceptance even if that call throws.
                        if (readback != nullptr) {
                            m_surface_readback.m_fate = ReadbackFate::unknown;
                            settlement = FrameSettlement::kSubmitFailed;
                        }
                        PPR_DEFER {
                            if (readback != nullptr and m_frame_fence.lastSubmitted() > before_capture_submit) {
                                submitted_value = m_frame_fence.lastSubmitted();
                                settlement = FrameSettlement::kSubmitted;
                                m_surface_readback.m_fence = submitted_value;
                                m_surface_readback.m_fate = ReadbackFate::accepted;
                            }
                        };

                        const auto submit_start = m_clock->now();
                        const Expected<FenceCompletionValue> submitted = submitAndSignal_(command_buffer.get());
                        if (submitted) {
                            submitted_value = *submitted;
                            if (timing_slot) {
                                m_surface_probes[*timing_slot] = {submit_start, submit_start};
                                m_gpu_query_fences[*timing_slot] = *submitted;
                            }
                            settlement = FrameSettlement::kSubmitted;
                        } else {
                            first_err = submitted.error();
                            settlement = FrameSettlement::kSubmitFailed;
                        }
                    }
                }
            }
        }

        // Submission acceptance is independent of present: the submit above
        // already committed its value (stamped by the caller even when the
        // present below fails), and the acquired image meets its
        // acquire ⇒ present obligation exactly once through the guard —
        // including the present-only path above.
        {
            const hal::ProfileScope scope_present{"App.Renderer.PresentFinal"};
            const auto present_error = acquired_guard.settlePresent();
            if (present_error == make_error_code(rhi::errc::pending)) {
                // Submission is still accepted, but this image was not presented.
                // Release our image before the existing fenced reconfiguration path.
                image.setNull();
                if (readback != nullptr and not first_err) {
                    first_err = std::make_error_code(std::errc::resource_unavailable_try_again);
                }
                if (provisioned) {
                    record->m_observed_extent = int2{0, 0};
                    return first_err;
                }

                PPR_RETAIN_ERROR_ON_FAIL(Renderer, first_err, resizeWindowSurface_(*record, window.m_framebuffer_size));
                return first_err;
            }

            PPR_RETAIN_ERROR_ON_FAIL(Renderer, first_err, present_error);
        }
        const bool success = not first_err and settlement == FrameSettlement::kSubmitted;
        if (success and surface_timing) {
            surface_timing->m_return = m_clock->now();
        }
        if (presented != nullptr) {
            *presented = success;
        }

        // Present is settled FIRST. Every failed wait/map/copy/unmap returns
        // no CPU success image; the fixed slot still owns accepted GPU data.
        if (readback != nullptr and not first_err and settlement == FrameSettlement::kSubmitted) {
            const auto pixels = completeSurfaceReadback_();
            if (not pixels and readback_error != nullptr) {
                *readback_error = pixels.error();
            } else {
                PPR_RETURN_ERROR_ON_FAIL(Renderer, pixels);
                *readback = *pixels;
            }
        }
        return first_err;
    }

    std::error_code Renderer::destroyWindowSurface(const Window &window) {
        if (not window.m_handle) [[unlikely]] {
            return std::make_error_code(std::errc::invalid_argument);
        }
        return destroyWindowSurface_(window.m_handle);
    }

    std::error_code Renderer::destroyWindowSurface(const WindowHandle window_handle) {
        if (not window_handle) [[unlikely]] {
            return std::make_error_code(std::errc::invalid_argument);
        }
        return destroyWindowSurface_(window_handle);
    }

    std::error_code Renderer::createWindowSurface_(const SurfaceWindowSnapshot &window, SurfaceRecord **out_record) {
        if (m_rhi_service.isValid() and not onRenderThread_()) [[unlikely]] {
            return std::make_error_code(std::errc::operation_not_permitted);
        }
        if (out_record == nullptr or
            not m_rhi_service.isValid() or
            window.m_native == nullptr or
            window.m_handle == nullptr) [[unlikely]] {
            return std::make_error_code(std::errc::invalid_argument);
        }
#if defined(__linux__)
        // X11 surface creation additionally needs the Display connection the
        // snapshot carried from window creation.
        if (window.m_display == nullptr) [[unlikely]] {
            return std::make_error_code(std::errc::invalid_argument);
        }
#endif

        rhi::ComPtr<rhi::ISurface> surface;
        rhi::IDevice &device = m_rhi_service->getDevice();
#if defined(__linux__)
        // The X11 backend accepts only an Xlib surface: the core HWND handle
        // type is rejected with SLANG_E_INVALID_HANDLE. Pair the XID with the
        // Display connection the snapshot carried from window creation.
        const void *const native_pointer = window.m_native;
        const auto xwindow = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(native_pointer));
        PPR_RETURN_ERROR_ON_FAIL(
            Renderer, rhi::countFrameResource(device.createSurface(
                          rhi::WindowHandle::fromXlibWindow(window.m_display, xwindow), surface.writeRef())));
#else
        PPR_RETURN_ERROR_ON_FAIL(
            Renderer, rhi::countFrameResource(
                          device.createSurface(rhi::WindowHandle::fromHwnd(window.m_native), surface.writeRef())));
#endif

        SurfaceRecord record{};
        record.m_surface = std::move(surface);
        record.m_vsync = m_initial_vsync;
        PPR_RETURN_ERROR_ON_FAIL(Renderer, resizeWindowSurface_(record, window.m_framebuffer_size));

        const auto [it, inserted] = m_surfaces.try_emplace(window.m_handle, std::move(record));
        if (not inserted) [[unlikely]] {
            return std::make_error_code(std::errc::invalid_argument);
        }
        *out_record = std::addressof(it->second);

        PPR_LOG(
            Renderer, info, "window surface created",
            {
                {"description", window.m_title.data()},
                {"width", it->second.m_extent.x},
                {"height", it->second.m_extent.y},
            });
        return default_value_v;
    }

    std::error_code Renderer::resizeWindowSurface_(SurfaceRecord &record, const int2 &new_extent) {
        return updateWindowSurface_(record, new_extent, record.m_vsync);
    }

    std::error_code Renderer::provisionFrameSurface(const SurfaceWindowSnapshot &window) {
        const auto found = m_surfaces.find(window.m_handle);
        if (found == m_surfaces.end()) {
            SurfaceRecord *created{};
            PPR_RETURN_ERROR_ON_FAIL(Renderer, createWindowSurface_(window, &created));
            return {};
        }

        auto &record = found->second;
        if (record.m_configured and
            record.m_extent.x == window.m_framebuffer_size.x and
            record.m_extent.y == window.m_framebuffer_size.y and
            record.m_observed_extent.x == record.m_extent.x and
            record.m_observed_extent.y == record.m_extent.y) {
            return {};
        }

        if (record.m_configured and completedFenceValue() < lastSubmittedFenceValue()) {
            return std::make_error_code(std::errc::device_or_resource_busy);
        }

        PPR_RETURN_ERROR_ON_FAIL(Renderer, resizeWindowSurface_(record, window.m_framebuffer_size));
        return {};
    }

    rhi::SurfaceConfig Renderer::buildSurfaceConfig_(const int2 &extent, const bool vsync) const {
        rhi::SurfaceConfig config{};
        config.width = safe_narrowing(extent.x);
        config.height = safe_narrowing(extent.y);
        config.format = m_preferred_surface_format;
        config.desiredImageCount = m_desired_image_count;
        config.vsync = vsync;
        if (m_surface_readback_enabled) {
            config.usage = static_cast<rhi::TextureUsage>(
                static_cast<u32>(rhi::TextureUsage::Present) |
                static_cast<u32>(rhi::TextureUsage::RenderTarget) |
                static_cast<u32>(rhi::TextureUsage::CopySource));
        }
        return config;
    }

    AppliedSurfaceSettings Renderer::appliedSurfaceSettingsFor(const WindowHandle window_handle) const noexcept {
        const auto it = m_surfaces.find(window_handle);
        if (it == m_surfaces.end()) {
            return {};
        }
        const SurfaceRecord &record = it->second;
        return {record.m_generation, record.m_extent, record.m_vsync, record.m_configured, record.m_restoration_error};
    }

    Expected<AppliedSurfaceSettings> Renderer::reconfigureWindowSurface(
        const WindowHandle window_handle, const SurfaceGeneration generation, const SurfaceSettings settings) {
        const hal::ProfileScope scope{"App.Renderer.Reconfigure"};
        if (not onRenderThread_()) {
            return std::unexpected{std::make_error_code(std::errc::operation_not_permitted)};
        }
        const auto it = m_surfaces.find(window_handle);
        if (it == m_surfaces.end() or generation == kSurfaceGenerationNone or it->second.m_generation != generation) {
            return std::unexpected{std::make_error_code(std::errc::resource_unavailable_try_again)};
        }
        if (m_submit_quarantine or m_frame_fence.isTerminal()) {
            return std::unexpected{std::make_error_code(std::errc::state_not_recoverable)};
        }
        SurfaceRecord &record = it->second;
        const int2 extent = settings.m_extent.value_or(record.m_extent);
        if (const std::error_code error = updateWindowSurface_(record, extent, settings.m_vsync)) {
            return std::unexpected{error};
        }
        return appliedSurfaceSettingsFor(window_handle);
    }

    std::error_code Renderer::updateWindowSurface_(SurfaceRecord &record, const int2 &new_extent, const bool vsync) {
        PPR_ASSERT(record.m_surface);
        if (m_rhi_service.isValid() and not onRenderThread_()) [[unlikely]] {
            return std::make_error_code(std::errc::operation_not_permitted);
        }

        record.m_restoration_error = {};
        // The cached entries describe the old surface shape, so every slot is
        // invalidated before the surface is touched: the minimize and error
        // paths below leave them invalid (the next frame rebuilds from live
        // attachments), while the success path reseeds them from the new
        // configure and depth texture.
        for (SurfaceSignatureCache &cache: record.m_signatures) {
            cache.m_valid = false;
        }

        // Fence the GPU before touching the surface so the
        // minimize/unconfigure path below cannot race in-flight work.
        if (record.m_configured) {
            PPR_RETURN_ERROR_ON_FAIL(Renderer, waitOnHost());
        }

        if (new_extent.x <= 0 or new_extent.y <= 0) {
            if (record.m_configured) {
                const rhi::Result unconfigure_result = record.m_surface->unconfigure();
                record.m_configured = false;
                if (const std::error_code error = make_error_code(unconfigure_result)) {
                    restoreWindowSurface_(record, true);
                    return error;
                }
            }

            record.m_depth_view.setNull();
            record.m_depth_texture.setNull();
            record.m_extent = new_extent;
            record.m_observed_extent = new_extent;
            record.m_vsync = vsync;
            // Zero-size is an explicit shape change: mint a fresh generation
            // so packets built for the old shape are rejected before
            // acquisition instead of encoding against a dead surface.
            record.m_generation = ++m_surface_epoch;
            return default_value_v;
        }

        const rhi::SurfaceConfig surface_config = buildSurfaceConfig_(new_extent, vsync);
        if (m_surface_readback_enabled) {
            const auto &info = record.m_surface->getInfo();
            const auto format = surface_config.format == rhi::Format::Undefined ? info.preferredFormat
                                                                                : surface_config.format;
            PPR_RETURN_ERROR_ON_FAIL(
                Renderer, format == rhi::Format::RGBA8Unorm or
                                  format == rhi::Format::RGBA8UnormSrgb or
                                  format == rhi::Format::BGRA8Unorm or
                                  format == rhi::Format::BGRA8UnormSrgb
                              ? std::error_code{}
                              : std::make_error_code(std::errc::not_supported));

            const auto supported = static_cast<u32>(info.supportedUsage);
            PPR_RETURN_ERROR_ON_FAIL(
                Renderer, (supported & static_cast<u32>(surface_config.usage)) == static_cast<u32>(surface_config.usage)
                              ? std::error_code{}
                              : std::make_error_code(std::errc::not_supported));
        }

        rhi::ComPtr<rhi::ITexture> depth_texture;
        rhi::ComPtr<rhi::ITextureView> depth_view;
        PPR_RETURN_ERROR_ON_FAIL(Renderer, createSurfaceDepth_(new_extent, depth_texture, depth_view));

        // Drop the configured claim before reconfiguration so a failed
        // configure cannot leave a stale configured record behind.
        const bool was_configured = record.m_configured;
        record.m_configured = false;
        if (const std::error_code error = make_error_code(record.m_surface->configure(surface_config))) {
            // configure may destroy the previous swapchain before failing. A
            // surviving descriptor is not proof: explicitly restore it.
            restoreWindowSurface_(record, was_configured);
            return error;
        }

        record.m_depth_texture = std::move(depth_texture);
        record.m_depth_view = std::move(depth_view);
        record.m_extent = new_extent;
        // The configure is the new belief about the swapchain shape; the first
        // acquired image that contradicts it re-stamps this from the drift
        // check, which is what forces the next reconfigure.
        record.m_observed_extent = new_extent;
        record.m_vsync = vsync;
        record.m_configured = true;
        // A successful reconfigure is a new surface shape: mint a fresh
        // generation (existing waitOnHost ordering above is preserved — the
        // GPU is fenced before the surface is touched).
        record.m_generation = ++m_surface_epoch;

        // The surface shape is fixed by this configure and this depth texture,
        // so the cacheable signature entries are reseeded here — the only place
        // they can change — instead of being rebuilt on every frame.
        recomputeSurfaceSignatures_(record);

        PPR_LOG(
            Renderer, info, "window surface resized",
            {
                {"format", rhi::getFormatInfo(record.m_surface->getInfo().preferredFormat).name},
                {"width", record.m_extent.x},
                {"height", record.m_extent.y},
            });
        return default_value_v;
    }

    void Renderer::restoreWindowSurface_(SurfaceRecord &record, const bool was_configured) {
        record.m_generation = ++m_surface_epoch;
        if (was_configured) {
            record.m_restoration_error = make_error_code(
                record.m_surface->configure(buildSurfaceConfig_(record.m_extent, record.m_vsync)));
            record.m_configured = not record.m_restoration_error;
            if (record.m_configured) {
                recomputeSurfaceSignatures_(record);
            }
        }
        if (not record.m_configured) {
            quarantineAdmission();
        }
    }

    // Reseeds the cacheable per-pass signature entries from the inputs that
    // actually define them: the configured swapchain format, the backbuffer
    // sample count, and the depth texture's format. SurfaceConfig carries no
    // sample-count field — swapchain images cannot be multisampled — so the
    // backbuffer is single-sampled; a value that ever disagrees with the
    // per-frame validation is caught by the reuse comparison and recomputed
    // there instead of being published stale.
    void Renderer::recomputeSurfaceSignatures_(SurfaceRecord &record) {
        const rhi::Format surface_format = m_preferred_surface_format == rhi::Format::Undefined
                                               ? record.m_surface->getInfo().preferredFormat
                                               : m_preferred_surface_format;
        if (surface_format == rhi::Format::Undefined) [[unlikely]] {
            return;
        }

        const auto seed = [&](const ESurfaceDepthPolicy policy, const std::optional<rhi::Format> depth_format) {
            RenderPipelineSignature signature{};
            signature.m_color_formats[0] = surface_format;
            signature.m_color_format_count = 1u;
            signature.m_sample_count = SampleCount::x1;
            signature.m_depth_stencil_format = depth_format;

            SurfaceSignatureCache &cache = record.m_signatures[static_cast<std::size_t>(policy)];
            cache.m_depth_policy = policy;
            cache.m_signature = signature;
            cache.m_extent = record.m_extent;
            cache.m_valid = true;
        };

        seed(ESurfaceDepthPolicy::none, std::nullopt);
        if (record.m_depth_texture) {
            seed(ESurfaceDepthPolicy::renderer_owned, record.m_depth_texture->getDesc().format);
        }
    }

    std::error_code Renderer::createSurfaceDepth_(
        const int2 &extent, rhi::ComPtr<rhi::ITexture> &out_texture, rhi::ComPtr<rhi::ITextureView> &out_view) const {
        static constexpr rhi::ClearValue depth_clear{.depthStencil = {1.f, 0}};
        rhi::TextureDesc depth_desc{};
        depth_desc.type = rhi::TextureType::Texture2D;
        depth_desc.size = {safe_narrowing{extent.x}, safe_narrowing{extent.y}, 1u};
        depth_desc.arrayLength = 1u;
        depth_desc.mipCount = 1u;
        depth_desc.format = rhi::Format::D32Float;
        depth_desc.sampleCount = 1u;
        depth_desc.memoryType = rhi::MemoryType::DeviceLocal;
        depth_desc.usage = rhi::TextureUsage::DepthStencil;
        depth_desc.defaultState = rhi::ResourceState::DepthWrite;
        depth_desc.optimalClearValue = &depth_clear;
        depth_desc.label = "window surface depth";

        PPR_RETURN_ERROR_ON_FAIL(
            Renderer, rhi::countFrameResource(
                          m_rhi_service->getDevice().createTexture(depth_desc, nullptr, out_texture.writeRef())));
        out_view = out_texture->getDefaultView();
        if (not out_view) [[unlikely]] {
            out_texture.setNull();
            PPR_RETURN_ERROR_ON_FAIL(Renderer, make_error_code(std::errc::resource_unavailable_try_again));
        }
        return default_value_v;
    }

    std::error_code Renderer::destroyWindowSurface_(const WindowHandle window_handle) {
        if (m_rhi_service.isValid() and not onRenderThread_()) [[unlikely]] {
            return std::make_error_code(std::errc::operation_not_permitted);
        }

        const auto it = m_surfaces.find(window_handle);
        if (it == m_surfaces.end()) {
            return std::make_error_code(std::errc::invalid_argument);
        }

        SurfaceRecord record = std::move(it->second);
        m_surfaces.erase(it);

        std::error_code first_error{};
        if (record.m_configured) {
            PPR_RETAIN_ERROR_ON_FAIL(Renderer, first_error, waitOnHost());
        }
        if (record.m_configured and record.m_surface) {
            PPR_RETAIN_ERROR_ON_FAIL(Renderer, first_error, record.m_surface->unconfigure());
            record.m_configured = false;
        }

        record.m_depth_view.setNull();
        record.m_depth_texture.setNull();
        record.m_surface.setNull();
        return first_error;
    }
}
