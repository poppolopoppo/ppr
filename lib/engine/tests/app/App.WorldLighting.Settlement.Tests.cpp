module;
#include "pP/Macros.h"
#include "pP/UnitTest.h"
#include <slang.h>

module engine.tests.app;

import std;
import engine.asset;
import engine.core;
import engine.app;
import engine.image;
import engine.math;
import engine.rhi;
import engine.shader;
import engine.sim;
import game.colony.content;
import game.colony.driver;
import game.colony.sim_packet;
import game.colony.worldgen;

#include "Colony.AuthoredFixture.Tests.h"
#include "pP/TestImageMipFixture.h"

namespace pP::tests::detail::WorldLightingSettlement {
    // ReSharper disable once CppUseInternalLinkage
    PPR_DEFINE_LOG_CATEGORY(Settlement, debug, none)

    // ------------------------------------------------------------------
    // fixture: one private shader/RHI service pair per leaf
    // ------------------------------------------------------------------

    struct Fixture {
        safe_ptr<IShaderService> m_shaders{IShaderService::get()};
        safe_ptr<IRhiService> m_rhi{IRhiService::get()};
        rhi::ComPtr<rhi::ICommandQueue> m_queue{};

        void initialize(UnitTest::IRun &_) {
            PPR_TEST_ASSERT(not m_shaders->initialize());
#ifdef _WIN32
            constexpr auto backend = rhi::DeviceType::D3D12;
#else
            constexpr auto backend = rhi::DeviceType::Vulkan;
#endif
            PPR_TEST_ASSERT(not m_rhi->initialize(backend, *m_shaders));
            PPR_TEST_ASSERT(
                not make_error_code(m_rhi->getDevice().getQueue(rhi::QueueType::Graphics, m_queue.writeRef())));

            const rhi::DeviceInfo &info = m_rhi->getDevice().getInfo();
            _.log(
                std::format(
                    "WORLD_LIGHTING_SETTLEMENT api={} adapter={}", info.apiName != nullptr ? info.apiName : "unknown",
                    info.adapterName != nullptr ? info.adapterName : "unknown"));
        }

        void shutdown() {
            m_queue.setNull();
            PPR_TEST_ASSERT(not m_rhi->shutdown());
            PPR_TEST_ASSERT(not m_shaders->shutdown());
        }

        [[nodiscard]] rhi::IDevice &device() const {
            return m_rhi->getDevice();
        }
    };

    void submit(Fixture &fixture, rhi::ICommandEncoder &encoder) {
        rhi::ComPtr<rhi::ICommandBuffer> commands;
        PPR_TEST_ASSERT(not make_error_code(encoder.finish(commands.writeRef())));
        PPR_TEST_ASSERT(not make_error_code(fixture.m_queue->submit(commands)));
        PPR_TEST_ASSERT(not make_error_code(fixture.m_queue->waitOnHost()));
    }

    [[nodiscard]] rhi::ComPtr<rhi::ICommandEncoder> makeEncoder(Fixture &fixture) {
        rhi::ComPtr<rhi::ICommandEncoder> encoder;
        PPR_TEST_ASSERT(not make_error_code(fixture.m_queue->createCommandEncoder(encoder.writeRef())));
        return encoder;
    }

    [[nodiscard]] rhi::ComPtr<rhi::ITexture> makeOffscreenTarget(rhi::IDevice &device) {
        rhi::TextureDesc target{};
        target.type = rhi::TextureType::Texture2D;
        target.size = {64u, 64u, 1u};
        target.arrayLength = 1u;
        target.mipCount = 1u;
        target.format = rhi::Format::RGBA8Unorm;
        target.sampleCount = 1u;
        target.memoryType = rhi::MemoryType::DeviceLocal;
        target.usage = rhi::TextureUsage::RenderTarget;
        target.defaultState = rhi::ResourceState::RenderTarget;
        target.label = "settlement offscreen target";
        rhi::ComPtr<rhi::ITexture> texture;
        PPR_TEST_ASSERT(not make_error_code(device.createTexture(target, nullptr, texture.writeRef())));
        return texture;
    }

    [[nodiscard]] rhi::ComPtr<rhi::ITexture> makeResolvedTarget(rhi::IDevice &device) {
        rhi::TextureDesc target{};
        target.type = rhi::TextureType::Texture2D;
        target.size = {64u, 64u, 1u};
        target.arrayLength = 1u;
        target.mipCount = 1u;
        target.format = rhi::Format::RGBA16Float;
        target.sampleCount = 1u;
        target.memoryType = rhi::MemoryType::DeviceLocal;
        target.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::ShaderResource));
        target.defaultState = rhi::ResourceState::ShaderResource;
        target.label = "settlement resolved source";
        rhi::ComPtr<rhi::ITexture> texture;
        PPR_TEST_ASSERT(not make_error_code(device.createTexture(target, nullptr, texture.writeRef())));
        return texture;
    }

    // ------------------------------------------------------------------
    // stage result values and the submission credit bound (CPU)
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (render_stage_result_is_value_only_ordered_and_aggregated) {
        PPR_TEST_ASSERT(kRenderStageScene == 0u);
        PPR_TEST_ASSERT(kRenderStageResolve == 1u);
        PPR_TEST_ASSERT(kRenderStagePresent == 2u);
        PPR_TEST_ASSERT(kRenderStageCount == 3u);
        PPR_TEST_ASSERT(sizeof(RenderStageResult) == 32u);
        PPR_TEST_ASSERT(alignof(RenderStageResult) == 8u);
        PPR_TEST_ASSERT(std::is_trivially_copyable_v<RenderStageResult>);

        RenderFrameResult result{};
        PPR_TEST_ASSERT(result.m_stages.size() == kRenderStageCount);
        for (const RenderStageResult &stage: result.m_stages) {
            PPR_TEST_ASSERT(stage.m_submission == kFenceValueNone);
            PPR_TEST_ASSERT(stage.m_settlement == FrameSettlement::kRejected);
            PPR_TEST_ASSERT(not stage.m_error);
        }

        PPR_TEST_ASSERT(aggregateAcceptedSubmission(result.m_stages) == kFenceValueNone);
        PPR_TEST_ASSERT(result.m_submit_value == kFenceValueNone);
        PPR_TEST_ASSERT(not result.m_submit_possibly_executed);

        // A accepted, B rejected, C never attempted: the aggregate retains
        // A's value and the failing stage keeps its error. Aggregation is the
        // production helper, not a test-local restatement.
        result.m_stages[kRenderStageScene].m_submission = 11u;
        result.m_stages[kRenderStageScene].m_settlement = FrameSettlement::kSubmitted;
        result.m_stages[kRenderStageResolve].m_error = std::make_error_code(std::errc::device_or_resource_busy);
        result.m_submit_value = aggregateAcceptedSubmission(result.m_stages);
        PPR_TEST_ASSERT(result.m_submit_value == 11u);
        PPR_TEST_ASSERT(
            result.m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kRejected and
            result.m_stages[kRenderStagePresent].m_submission == kFenceValueNone);

        // A+B accepted, C rejected: B's value is the latest accepted one.
        result.m_stages[kRenderStageResolve].m_submission = 12u;
        result.m_stages[kRenderStageResolve].m_settlement = FrameSettlement::kSubmitted;
        result.m_stages[kRenderStagePresent].m_error = std::make_error_code(std::errc::resource_unavailable_try_again);
        result.m_submit_value = aggregateAcceptedSubmission(result.m_stages);
        PPR_TEST_ASSERT(result.m_submit_value == 12u);

        // An ambiguous stage is never an accepted value.
        RenderFrameResult ambiguous{};
        ambiguous.m_stages[kRenderStageScene].m_settlement = FrameSettlement::kSubmitFailed;
        PPR_TEST_ASSERT(aggregateAcceptedSubmission(ambiguous.m_stages) == kFenceValueNone);
    };

    PPR_UNIT_TEST (credit_bound_covers_two_logical_frames_of_three_stages) {
        // The renderer bounds stage SUBMISSIONS at the same two logical frames
        // the application construction reservations allow.
        PPR_TEST_ASSERT(kMaxOutstandingFrames == 2u);
        PPR_TEST_ASSERT(kFrameStageCount == kRenderStageCount);
        PPR_TEST_ASSERT(kMaxOutstandingSubmissions == kMaxOutstandingFrames * kFrameStageCount);
        PPR_TEST_ASSERT(FrameCreditLedger::capacity() == kMaxOutstandingSubmissions);

        FrameCreditLedger ledger{};
        for (u32 stage = 0u; stage < kFrameStageCount; ++stage) {
            PPR_TEST_ASSERT(not ledger.acquire());
        }
        PPR_TEST_ASSERT(ledger.outstanding() == kRenderStageCount);

        // The next logical frame's A/B/C would still fit; a third logical
        // frame does not.
        while (ledger.outstanding() != ledger.capacity()) {
            PPR_TEST_ASSERT(not ledger.acquire());
        }
        PPR_TEST_ASSERT(ledger.acquire() == std::make_error_code(std::errc::device_or_resource_busy));
        for (u32 credit = 0u; credit < ledger.capacity(); ++credit) {
            PPR_TEST_ASSERT(not ledger.release());
        }
        PPR_TEST_ASSERT(ledger.outstanding() == 0u);
    };

    // ------------------------------------------------------------------
    // ordered submissions and their independent settlement (real device)
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (three_ordered_submissions_settle_one_value_each) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);

        Renderer renderer{};
        PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
        rhi::ComPtr<rhi::ITexture> target = makeOffscreenTarget(fixture.device());
        PPR_DEFER {
            target.setNull();
            PPR_TEST_ASSERT(not renderer.shutdown());
        };

        std::array<RenderStageResult, kRenderStageCount> stages{};
        FenceCompletionValue before = renderer.lastSubmittedFenceValue();
        for (u32 stage = 0u; stage < kRenderStageCount; ++stage) {
            // Settlement evidence is read immediately after the call and before
            // any later call can overwrite it.
            const std::error_code error = renderer.renderToTexture(*target, {});
            RenderStageResult &result = stages[stage];
            result.m_error = error;
            result.m_settlement = renderer.lastSubmitSettlement();
            if (not error and result.m_settlement == FrameSettlement::kSubmitted) {
                result.m_submission = renderer.lastSubmittedFenceValue();
            }
            PPR_TEST_ASSERT(result.m_settlement == FrameSettlement::kSubmitted);
            PPR_TEST_ASSERT(result.m_submission > before);
            before = result.m_submission;
        }

        PPR_TEST_ASSERT(stages[kRenderStageScene].m_submission < stages[kRenderStageResolve].m_submission);
        PPR_TEST_ASSERT(stages[kRenderStageResolve].m_submission < stages[kRenderStagePresent].m_submission);
        PPR_TEST_ASSERT(aggregateAcceptedSubmission(stages) == stages[kRenderStagePresent].m_submission);

        PPR_TEST_ASSERT(not renderer.waitOnHost());
        PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
        PPR_TEST_ASSERT(renderer.outstandingFrameCount() == 0u);
        PPR_TEST_ASSERT(renderer.completedFenceValue() >= stages[kRenderStagePresent].m_submission);

        const auto defer_prepare = [](const PreRenderContext &) { return ERenderPreparation::deferred; };
        const auto unexpected_draw = [](const DrawContext &) {
            return std::make_error_code(std::errc::state_not_recoverable);
        };
        const auto unexpected_finalize = [](const PreRenderContext &) {
            return std::make_error_code(std::errc::state_not_recoverable);
        };
        PPR_TEST_ASSERT(not renderer.renderToTexture(
            *target, {DrawSubmission{"deferred draw", unexpected_draw}}, {}, PreRenderCallback{defer_prepare},
            PostRenderCallback{unexpected_finalize}));
        PPR_TEST_ASSERT(renderer.lastSubmitSettlement() == FrameSettlement::kRejected);
        PPR_TEST_ASSERT(renderer.lastSubmittedFenceValue() == before and renderer.outstandingFrameCount() == 0u);
    };

    PPR_UNIT_TEST (capacity_busy_later_stage_keeps_the_earlier_accepted_value) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);

        Renderer renderer{};
        PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
        rhi::ComPtr<rhi::ITexture> target = makeOffscreenTarget(fixture.device());
        bool torn_down = false;
        PPR_DEFER {
            renderer.setTestHoldSweep(false);
            if (not torn_down) {
                std::ignore = renderer.waitForFenceValue(renderer.lastSubmittedFenceValue());
                std::ignore = renderer.retireCompletedFrames();
                target.setNull();
                std::ignore = renderer.shutdown();
            } else {
                target.setNull();
            }
        };

        renderer.setTestHoldSweep(true);

        // Stage A of this logical frame is accepted while every earlier credit
        // is still held.
        RenderStageResult scene{};
        scene.m_error = renderer.renderToTexture(*target, {});
        scene.m_settlement = renderer.lastSubmitSettlement();
        scene.m_submission = renderer.lastSubmittedFenceValue();
        PPR_TEST_ASSERT(scene.m_settlement == FrameSettlement::kSubmitted);

        // Saturate the submission bound with unrelated pending stages.
        while (renderer.outstandingFrameCount() != kMaxOutstandingSubmissions) {
            PPR_TEST_ASSERT(not renderer.renderToTexture(*target, {}));
        }

        // The later stage is refused as ordinary capacity backpressure: no
        // value advances, no submission is retried in place.
        const FenceCompletionValue frontier = renderer.lastSubmittedFenceValue();
        RenderStageResult resolve{};
        resolve.m_error = renderer.renderToTexture(*target, {});
        resolve.m_settlement = renderer.lastSubmitSettlement();
        PPR_TEST_ASSERT(resolve.m_error == std::make_error_code(std::errc::device_or_resource_busy));
        PPR_TEST_ASSERT(resolve.m_settlement == FrameSettlement::kRejected);
        PPR_TEST_ASSERT(resolve.m_submission == kFenceValueNone);
        PPR_TEST_ASSERT(renderer.lastSubmittedFenceValue() == frontier);

        // The frame's aggregate stays at A's actual value; A's commit is not
        // rolled back by the later rejection.
        std::array stages{scene, resolve, RenderStageResult{}};
        PPR_TEST_ASSERT(aggregateAcceptedSubmission(stages) == scene.m_submission);

        renderer.setTestHoldSweep(false);
        PPR_TEST_ASSERT(not renderer.waitForFenceValue(frontier));
        PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
        PPR_TEST_ASSERT(renderer.outstandingFrameCount() == 0u);
        target.setNull();
        PPR_TEST_ASSERT(not renderer.shutdown());
        torn_down = true;
    };

    PPR_UNIT_TEST (ambiguous_submit_quarantines_and_stops_admission) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);

        Renderer renderer{};
        PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
        rhi::ComPtr<rhi::ITexture> target = makeOffscreenTarget(fixture.device());
        bool torn_down = false;
        PPR_DEFER {
            renderer.setTestHoldSweep(false);
            if (not torn_down) {
                std::ignore = renderer.waitForFenceValue(renderer.lastSubmittedFenceValue());
                std::ignore = renderer.retireCompletedFrames();
                target.setNull();
                std::ignore = renderer.shutdown();
            } else {
                target.setNull();
            }
        };

        // Stage A accepted; stage B possibly executed (no committed value).
        RenderStageResult scene{};
        scene.m_error = renderer.renderToTexture(*target, {});
        scene.m_settlement = renderer.lastSubmitSettlement();
        scene.m_submission = renderer.lastSubmittedFenceValue();
        PPR_TEST_ASSERT(scene.m_settlement == FrameSettlement::kSubmitted);

        renderer.setInjectedSubmitFailure(true);
        RenderStageResult resolve{};
        resolve.m_error = renderer.renderToTexture(*target, {});
        resolve.m_settlement = renderer.lastSubmitSettlement();
        PPR_TEST_ASSERT(resolve.m_error != std::error_code{}); // The invocation's own error rides the stage.
        PPR_TEST_ASSERT(resolve.m_settlement == FrameSettlement::kSubmitFailed);
        PPR_TEST_ASSERT(resolve.m_submission == kFenceValueNone);
        PPR_TEST_ASSERT(renderer.lastSubmittedFenceValue() == scene.m_submission);
        PPR_TEST_ASSERT(renderer.checkFrameAdmission() == std::make_error_code(std::errc::state_not_recoverable));

        // No retry of the ambiguous stage, and the aggregate keeps A's value.
        std::array stages{scene, resolve, RenderStageResult{}};
        PPR_TEST_ASSERT(aggregateAcceptedSubmission(stages) == scene.m_submission);

        // Idle proof returns the accepted stage's credit; the ambiguous
        // stage's credit stays held (never reused) until shutdown settles the
        // quarantine.
        renderer.setTestHoldSweep(false);
        PPR_TEST_ASSERT(not renderer.waitOnHost());
        PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
        PPR_TEST_ASSERT(renderer.outstandingFrameCount() == 1u);
        target.setNull();
        PPR_TEST_ASSERT(not renderer.shutdown());
        PPR_TEST_ASSERT(renderer.outstandingFrameCount() == 0u);
        torn_down = true;
    };

    // ------------------------------------------------------------------
    // publication-epoch admission and stage-A lighting commitment
    // ------------------------------------------------------------------

    struct GridScene {
        rhi::ComPtr<rhi::IBuffer> m_terrain{};
        u32 m_terrain_words{};

        // One staged chunk is enough for the publication owners world lighting
        // consumes; the projection still covers its full 1024-square domain.
        static void stageChunk(GridPass &grid, Fixture &fixture, GridScene &scene, const u32 chunk_count = 1u) {
            GridTerrainVisual visual{};
            visual.m_material_id = 1u;
            visual.m_color_rgba = 0xffff'ffffu;

            GridPass::GridStagedFrame stage{};
            stage.m_world_edge = WorldLightingPass::kWorldEdge;
            stage.m_cell_size_m = 1.0f;
            stage.m_terrain_visuals.push_back(visual);

            constexpr u32 edge = GridPass::kGridTileEdge;
            constexpr u32 chunks_per_row = WorldLightingPass::kWorldEdge / edge;
            constexpr u32 grid_stride = GridPass::kGridWorldEdge / edge;
            for (u32 chunk = 0u; chunk < chunk_count; ++chunk) {
                const u32 x = chunk % chunks_per_row;
                const u32 y = chunk / chunks_per_row;
                const i32 x0 = static_cast<i32>(x * edge);
                const i32 y0 = static_cast<i32>(y * edge);
                const i32 x1 = x0 + static_cast<i32>(edge);
                const i32 y1 = y0 + static_cast<i32>(edge);
                const u32 id = x + grid_stride * y;
                stage.m_tiles.push_back(
                    GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = {x0, y0, x1, y1}, .m_chunk_id = id});

                GridPass::GridStagedUpload upload{};
                upload.m_chunk_id = id;
                upload.m_payload.m_rect[0] = static_cast<float>(x0);
                upload.m_payload.m_rect[1] = static_cast<float>(y0);
                upload.m_payload.m_rect[2] = static_cast<float>(x1);
                upload.m_payload.m_rect[3] = static_cast<float>(y1);
                upload.m_cell_materials.assign(GridPass::kCellsPerChunk, 1u);
                upload.m_cell_words.assign(GridPass::kCellsPerChunk, 0u);
                stage.m_uploads.push_back(std::move(upload));
            }

            PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));
            const auto prepared = grid.tryPrepareCellUploads(fixture.device(), kFenceValueNone, chunk_count);
            PPR_TEST_ASSERT(prepared.has_value() and *prepared);
            scene.m_terrain_words = WorldLightingPass::kWorldEdge;
        }
    };

    [[nodiscard]] constexpr u32 nativeCellIndex(const u32 x, const u32 y) noexcept {
        return y * WorldLightingPass::kWorldEdge + x;
    }

    [[nodiscard]] rhi::ComPtr<rhi::IBuffer> makeLightingTestBuffer(
        rhi::IDevice &device, const u64 bytes, const u32 stride, const void *const initial = nullptr) {
        rhi::BufferDesc description{};
        description.size = std::max<u64>(bytes, stride);
        description.elementSize = stride;
        description.memoryType = rhi::MemoryType::DeviceLocal;
        description.usage = rhi::BufferUsage::ShaderResource;
        description.defaultState = rhi::ResourceState::ShaderResource;
        rhi::ComPtr<rhi::IBuffer> buffer;
        PPR_TEST_ASSERT(not make_error_code(device.createBuffer(description, initial, buffer.writeRef())));
        return buffer;
    }

    [[nodiscard]] std::vector<u32> readLightingWords(rhi::IDevice &device, rhi::IBuffer *const buffer) {
        PPR_TEST_ASSERT(buffer != nullptr);
        PPR_TEST_ASSERT(buffer->getDesc().size % sizeof(u32) == 0u);

        std::vector<u32> words(static_cast<std::size_t>(buffer->getDesc().size / sizeof(u32)));
        PPR_TEST_ASSERT(not make_error_code(device.readBuffer(buffer, 0u, buffer->getDesc().size, words.data())));
        return words;
    }

    [[nodiscard]] std::vector<u32> readLightingWords(Fixture &fixture, rhi::IBuffer *const buffer) {
        return readLightingWords(fixture.device(), buffer);
    }

    // The published medium record carries the intrinsic source in word 1; the
    // duplicate source plane is gone.
    [[nodiscard]] std::vector<u32> readSourceWords(rhi::IDevice &device, rhi::IBuffer *const medium) {
        const auto words = readLightingWords(device, medium);
        std::vector<u32> sources(words.size() / 4u);
        for (std::size_t cell = 0u; cell < sources.size(); ++cell) {
            sources[cell] = words[4u * cell + 1u];
        }
        return sources;
    }

    [[nodiscard]] std::vector<u32> readSourceWords(Fixture &fixture, WorldLightingPass &pass) {
        return readSourceWords(fixture.device(), pass.mediumForTest());
    }

    [[nodiscard]] std::vector<std::byte> readEditorTexture(rhi::IDevice &device, rhi::ITexture &texture);

    void run_accepted_scene(UnitTest::IRun &_, Fixture &fixture) {

        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not grid.shutdown());
        };

        GridScene scene;
        GridScene::stageChunk(grid, fixture, scene);
        PPR_TEST_ASSERT(grid.lightingInputsAvailable());

        // Stage A encodes the projection/transport attempt in its own
        // submission; the numeric-status tail rides the same encoder.
        const auto encodeScene = [&](const FenceCompletionValue completed) -> std::error_code {
            auto encoder = makeEncoder(fixture);
            PreRenderContext context{fixture.device(), *encoder, completed, {}};
            PPR_RETURN_ERROR_ON_FAIL(Settlement, grid.prepareWorldLighting(context, WorldLightingFrame{}));
            PPR_RETURN_ERROR_ON_FAIL(Settlement, grid.finalizeWorldLighting(context));
            submit(fixture, *encoder);
            return {};
        };

        // A1 accepted: the attempt commit is exactly once.
        PPR_TEST_ASSERT(not encodeScene(kFenceValueNone));
        WorldLightingPass *const lighting = grid.activeWorldLightingForTest();
        PPR_TEST_ASSERT(lighting != nullptr);
        grid.notifyWorldLightingSubmitted(1u);
        PPR_TEST_ASSERT(not grid.collectWorldLightingCompleted(1u));
        PPR_TEST_ASSERT(lighting->acceptedFrameForTest() == 1u);

        // A2 definitely rejected: the armed attempt is discarded, nothing is
        // committed, and the previous accepted frame/phase remains.
        PPR_TEST_ASSERT(not encodeScene(1u));
        grid.discardWorldLightingUnsubmitted();
        PPR_TEST_ASSERT(lighting->acceptedFrameForTest() == 1u);

        // A3 accepted: the phase advances exactly once from the retained one.
        PPR_TEST_ASSERT(not encodeScene(1u));
        grid.notifyWorldLightingSubmitted(2u);
        PPR_TEST_ASSERT(not grid.collectWorldLightingCompleted(2u));
        PPR_TEST_ASSERT(lighting->acceptedFrameForTest() == 2u);
    }

    PPR_UNIT_TEST (accepted_scene_commits_lighting_once_and_discard_commits_nothing) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);
        run_accepted_scene(_, fixture);
    };

    // A held particle publication must hold the lighting publication too: no new
    // projection/source/fill/ownership attempt is started, the last accepted
    // outputs stay bound for the scene and the inspection overlay, and the next
    // current publication runs normally.
    void run_held_publication(UnitTest::IRun &_, Fixture &fixture) {

        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not grid.shutdown());
        };

        // Terrain: material 1 everywhere in chunk 0 except one vacuum cell, plus
        // an emissive material so a particle's cell publishes a non-zero source
        // and an update is observable in the source readback.
        GridTerrainVisual terrain_visual{};
        terrain_visual.m_material_id = 1u;
        terrain_visual.m_color_rgba = 0xffff'ffffu;
        GridTerrainVisual emissive_visual{};
        emissive_visual.m_material_id = 4u;
        emissive_visual.m_color_rgba = 0xffff'ffffu;
        emissive_visual.m_emissive_rgb[0] = 1.0f;
        emissive_visual.m_emissive_rgb[1] = 1.0f;
        emissive_visual.m_emissive_rgb[2] = 1.0f;
        emissive_visual.m_emissive_strength = 5.0f;

        constexpr u32 kParticleCell = 100u;
        constexpr u32 kOtherParticleCell = 200u;
        GridPass::GridStagedFrame stage{};
        stage.m_world_edge = WorldLightingPass::kWorldEdge;
        stage.m_cell_size_m = 1.0f;
        stage.m_terrain_visuals.push_back(terrain_visual);
        stage.m_terrain_visuals.push_back(emissive_visual);
        stage.m_tiles.push_back(
            GridTileSubmission{
                .m_dirty_mask = 1u,
                .m_tile_range = GridTileRange{0, 0, 128, 128},
                .m_chunk_id = 0u,
            });
        GridPass::GridStagedUpload upload{};
        upload.m_chunk_id = 0u;
        upload.m_payload.m_rect[0] = 0.0f;
        upload.m_payload.m_rect[1] = 0.0f;
        upload.m_payload.m_rect[2] = 128.0f;
        upload.m_payload.m_rect[3] = 128.0f;
        const auto terrain_word = *lighting::packCell(1u, 300.0);
        upload.m_cell_materials.assign(GridPass::kCellsPerChunk, 1u);
        upload.m_cell_words.assign(GridPass::kCellsPerChunk, terrain_word);
        constexpr u32 kChunkEdge = 128u;
        const u32 vacuum = kParticleCell * kChunkEdge + kParticleCell;
        upload.m_cell_materials[vacuum] = 0u;
        upload.m_cell_words[vacuum] = 0u;
        stage.m_uploads.push_back(std::move(upload));
        PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));
        const auto prepared_cells = grid.tryPrepareCellUploads(fixture.device(), kFenceValueNone);
        PPR_TEST_ASSERT(prepared_cells.has_value() and *prepared_cells);
        PPR_TEST_ASSERT(grid.lightingInputsAvailable());

        // The cell cohort populates the draw atlas, not the full-world
        // categorical input. The visibility stage flushes that input before
        // projection, as in the production A stage.
        CameraModel model{};
        model.m_camera_mode = ECameraProjection::orthographic;
        model.m_ortho_scale = 4.0f;
        Camera camera{ECameraProjection::orthographic};
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, 256, 256}});
        PPR_TEST_ASSERT(not grid.update(TimeSpan{}, camera.getSnapshot()));

        const auto cellIndex = [](const u32 x, const u32 y) {
            return static_cast<std::size_t>(y) * WorldLightingPass::kWorldEdge + x;
        };

        // One committed particle in the vacuum cell, carrying the emissive
        // material: the projection nominates it and the source there is non-zero.
        GridParticleMetadataRow row{};
        row.m_id_low = 1u;
        row.m_source_row = 0u;
        row.m_material_temperature = *lighting::packCell(4u, 0.0);
        row.m_radius = 0.5f;
        // A real fill word keeps the Q16 ownership reduction observable; zero
        // means "unavailable" for legacy presentation-only rows.
        row.m_physical_fill_bits = std::bit_cast<u32>(0.25f);
        const auto metadata = prepareGridParticleMetadata(fixture.device(), {&row, 1u}, 1u, 1.0, 1u);
        PPR_TEST_ASSERT(metadata.has_value());

        std::array<float, 18u> hot{};
        hot[0u] = 3.0f + static_cast<float>(kParticleCell) + 0.5f;
        hot[1u] = 3.0f + static_cast<float>(kParticleCell) + 0.5f;
        hot[15u] = 1.0f;
        std::array<float, 7u> cold{};
        cold[1u] = std::numbers::pi_v<float> * 0.25f;

        auto live = std::make_shared<std::atomic<u64>>(1u);
        GridParticleGpuView view{};
        view.m_numerical = makeLightingTestBuffer(
            fixture.device(), sizeof(hot), kGridParticleNumericalStride, hot.data());
        view.m_readonly = makeLightingTestBuffer(
            fixture.device(), sizeof(cold), kGridParticleReadonlyStride, cold.data());
        view.m_metadata = *metadata;
        view.m_live_epoch = live;
        view.m_world = grid.activeWorldIdentity();
        view.m_device_epoch = 1u;
        view.m_publication = 1u;
        view.m_terrain_revision = 1u;
        view.m_joint_tick = 1u;
        view.m_origin = 3.0;
        PPR_TEST_ASSERT(view.current());
        PPR_TEST_ASSERT(not grid.applyGpuParticleView(view));

        const auto encodeAttempt = [&](const FenceCompletionValue fence) -> std::error_code {
            auto encoder = makeEncoder(fixture);
            PreRenderContext context{fixture.device(), *encoder, fence - 1u, {}};
            PPR_RETURN_ERROR_ON_FAIL(Settlement, grid.prepareGpuVisibility(context));
            PPR_RETURN_ERROR_ON_FAIL(Settlement, grid.prepareWorldLighting(context, WorldLightingFrame{}));
            PPR_RETURN_ERROR_ON_FAIL(Settlement, grid.finalizeWorldLighting(context));
            submit(fixture, *encoder);

            grid.notifyFrameSubmitted(fence);
            grid.notifyWorldLightingSubmitted(fence);
            return grid.collectWorldLightingCompleted(fence);
        };

        // Attempt 1 accepted with the live publication.
        PPR_TEST_ASSERT(not encodeAttempt(1u));
        WorldLightingPass *const pass = grid.activeWorldLightingForTest();
        PPR_TEST_ASSERT(pass != nullptr);
        PPR_TEST_ASSERT(pass->acceptedFrameForTest() == 1u);
        PPR_TEST_ASSERT(not pass->heldAttempt());

        const auto resolved_before = readLightingWords(fixture, pass->resolvedCellsForTest());
        const auto fill_before = readLightingWords(fixture, pass->fillCellsForTest());
        const auto source_before = readSourceWords(fixture, *pass);
        const auto fine_ac_before = readLightingWords(fixture, pass->fineCHAcForTest());
        PPR_TEST_ASSERT(pass->fineCHDcForTest() != nullptr);
        const auto fine_dc_before = readEditorTexture(fixture.device(), *pass->fineCHDcForTest());
        const auto particle = cellIndex(kParticleCell, kParticleCell);
        PPR_TEST_ASSERT(source_before[particle] != 0u);
        PPR_TEST_ASSERT(fill_before[particle] != 0u);

        const auto medium = readLightingWords(fixture, pass->mediumForTest());
        const auto roles = readLightingWords(fixture, pass->cellRolesForTest());
        PPR_TEST_ASSERT(resolved_before[cellIndex(1u, 1u)] == terrain_word);
        PPR_TEST_ASSERT(medium[4u * particle + 1u] == source_before[particle]);
        PPR_TEST_ASSERT(medium[4u * cellIndex(128u, 128u)] == 0u);
        PPR_TEST_ASSERT(roles[particle] == 2u);
        PPR_TEST_ASSERT(roles[cellIndex(1u, 1u)] == 1u);
        PPR_TEST_ASSERT(roles[cellIndex(128u, 128u)] == 0u);

        // The publisher released a newer epoch: this frame is held, so it must not
        // start an attempt. The last accepted outputs stay bound and stable.
        live->store(2u, std::memory_order_release);
        PPR_TEST_ASSERT(not grid.activeParticlePresentation().has_value());
        {
            auto encoder = makeEncoder(fixture);
            PreRenderContext context{fixture.device(), *encoder, kFenceValueNone, {}};
            PPR_TEST_ASSERT(not grid.prepareWorldLighting(context, WorldLightingFrame{}));
            PPR_TEST_ASSERT(pass->heldAttempt());
            PPR_TEST_ASSERT(pass->acceptedFrameForTest() == 1u);
            PPR_TEST_ASSERT(pass->ownershipAvailableForTest());
            PPR_TEST_ASSERT(pass->inspectionAvailable());
            PPR_TEST_ASSERT(not grid.finalizeWorldLighting(context));
        }
        // Identical to the last accepted attempt: no zeroed source, no stale CH.
        PPR_TEST_ASSERT(readLightingWords(fixture, pass->resolvedCellsForTest()) == resolved_before);
        PPR_TEST_ASSERT(readLightingWords(fixture, pass->fillCellsForTest()) == fill_before);
        PPR_TEST_ASSERT(readSourceWords(fixture, *pass) == source_before);
        PPR_TEST_ASSERT(readLightingWords(fixture, pass->fineCHAcForTest()) == fine_ac_before);
        PPR_TEST_ASSERT(pass->fineCHDcForTest() != nullptr);
        PPR_TEST_ASSERT(readEditorTexture(fixture.device(), *pass->fineCHDcForTest()) == fine_dc_before);
        PPR_TEST_ASSERT(pass->acceptedFrameForTest() == 1u);

        // The next current publication runs the lighting again and updates the
        // source: the particle moves out of the vacuum cell.
        std::array<float, 18u> moved{};
        moved[0u] = 3.0f + static_cast<float>(kOtherParticleCell) + 0.5f;
        moved[1u] = 3.0f + static_cast<float>(kOtherParticleCell) + 0.5f;
        moved[15u] = 1.0f;
        GridParticleGpuView next = view;
        next.m_numerical = makeLightingTestBuffer(
            fixture.device(), sizeof(moved), kGridParticleNumericalStride, moved.data());
        next.m_device_epoch = 2u;
        PPR_TEST_ASSERT(next.current());
        PPR_TEST_ASSERT(not grid.applyGpuParticleView(next));
        PPR_TEST_ASSERT(not encodeAttempt(2u));
        PPR_TEST_ASSERT(not pass->heldAttempt());
        PPR_TEST_ASSERT(pass->acceptedFrameForTest() == 2u);

        const auto source_after = readSourceWords(fixture, *pass);
        PPR_TEST_ASSERT(source_after != source_before);
        PPR_TEST_ASSERT(source_after[cellIndex(kParticleCell, kParticleCell)] == 0u);
        PPR_TEST_ASSERT(source_after[cellIndex(kOtherParticleCell, kOtherParticleCell)] != 0u);
    }

    PPR_UNIT_TEST (held_publication_keeps_the_last_accepted_lighting_attempt) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);
        run_held_publication(_, fixture);
    };

    // ------------------------------------------------------------------
    // review focus: accepted owners survive a discarded candidate
    // ------------------------------------------------------------------

    // One committed projection publication with a single particle and one
    // terrain cell. The source palette and thermal bytes are authored per
    // attempt so a held frame can be shown to use the accepted attempt's
    // owners, not the discarded candidate's.
    struct LightingPublication {
        std::shared_ptr<std::atomic<u64>> m_live_epoch{std::make_shared<std::atomic<u64>>(0u)};
        rhi::ComPtr<rhi::IBuffer> m_numerical{};
        rhi::ComPtr<rhi::IBuffer> m_readonly{};
        rhi::ComPtr<rhi::IBuffer> m_terrain{};
        rhi::ComPtr<rhi::IBuffer> m_visuals{};
        rhi::ComPtr<rhi::IBuffer> m_sources{};
        rhi::ComPtr<rhi::IBuffer> m_thermal{};
        lighting::WorldLightingInputs m_inputs{};
        std::vector<u32> m_terrain_words{std::vector<u32>(WorldLightingPass::kCellCount, 0u)};
        u64 m_publication{};

        void publish(
            Fixture &fixture, const u32 terrain_cell, const u32 particle_cell, const float3 emission,
            const u8 thermal_byte) {
            rhi::IDevice &device = fixture.device();
            std::ranges::fill(m_terrain_words, 0u);
            m_terrain_words[terrain_cell] = *lighting::packCell(1u, 300.0);
            m_terrain = makeLightingTestBuffer(
                device, m_terrain_words.size() * sizeof(u32), sizeof(u32), m_terrain_words.data());

            std::array<GridTerrainVisual, 8u> visuals{};
            for (u32 index = 0u; index < visuals.size(); ++index) {
                visuals[index].m_material_id = index;
                visuals[index].m_color_rgba = 0xffff'ffffu;
            }

            m_visuals = makeLightingTestBuffer(device, sizeof(visuals), sizeof(GridTerrainVisual), visuals.data());

            std::array<lighting::SourceMaterial, 8u> sources{};
            const auto authored = lighting::makeSourceMaterial(
                emission, 1.0, float3{0.0f, 0.0f, 0.0f}, float3{0.0f, 0.0f, 0.0f}, 0.0f);
            PPR_TEST_ASSERT(authored.has_value());
            sources[1] = *authored;
            m_sources = makeLightingTestBuffer(
                device, sizeof(sources), sizeof(lighting::SourceMaterial), sources.data());

            const std::vector<u8> thermal(lighting::kThermalLutBytes, thermal_byte);
            m_thermal = makeLightingTestBuffer(device, thermal.size(), lighting::kThermalLutStride, thermal.data());

            GridParticleMetadataRow row{};
            row.m_id_low = 1u;
            row.m_source_row = 0u;
            row.m_material_temperature = *lighting::packCell(1u, 300.0);
            row.m_radius = 0.5f;
            row.m_physical_fill_bits = std::bit_cast<u32>(0.25f);
            const auto metadata = prepareGridParticleMetadata(device, {&row, 1u}, 1u, 1.0, ++m_publication);
            PPR_TEST_ASSERT(metadata.has_value());

            std::array<float, 18u> hot{};
            hot[0u] = 3.0f + static_cast<float>(particle_cell % WorldLightingPass::kWorldEdge) + 0.5f;
            hot[1u] = 3.0f + static_cast<float>(particle_cell / WorldLightingPass::kWorldEdge) + 0.5f;
            hot[15u] = 1.0f;
            std::array<float, 7u> cold{};
            cold[1u] = std::numbers::pi_v<float> * 0.25f;
            m_numerical = makeLightingTestBuffer(device, sizeof(hot), kGridParticleNumericalStride, hot.data());
            m_readonly = makeLightingTestBuffer(device, sizeof(cold), kGridParticleReadonlyStride, cold.data());

            GridParticleGpuView view{};
            view.m_numerical = m_numerical;
            view.m_readonly = m_readonly;
            view.m_metadata = *metadata;
            view.m_live_epoch = m_live_epoch;
            view.m_world = GridWorldIdentity{1u, 1u, 1u};
            view.m_device_epoch = m_publication;
            view.m_publication = m_publication;
            view.m_terrain_revision = 1u;
            view.m_joint_tick = 1u;
            view.m_origin = 3.0;
            m_live_epoch->store(m_publication, std::memory_order_release);
            PPR_TEST_ASSERT(view.current());

            m_inputs = {};
            m_inputs.m_particles = view;
            m_inputs.m_identity = {view.m_world, view.m_publication, 1u, 1u};
            m_inputs.m_terrain = m_terrain;
            m_inputs.m_visible_materials = m_visuals;
            m_inputs.m_source_materials = m_sources;
            m_inputs.m_thermal_lut = m_thermal;
            m_inputs.m_material_count = 8u;
        }
    };

    PPR_UNIT_TEST (hold_after_discard_uses_accepted_light_and_palette_owners) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);

        const u32 cell_a = nativeCellIndex(10u, 10u);
        LightingPublication a;
        a.publish(fixture, nativeCellIndex(0u, 0u), cell_a, float3{1.0f, 0.0f, 0.0f}, 0x11u);

        WorldLightingPass pass;
        PPR_TEST_ASSERT(not pass.initialize(*fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not pass.shutdown());
        };

        // The first allocated but unsubmitted attempt is not a publication and
        // cannot be held.
        {
            auto encoder = makeEncoder(fixture);
            const PreRenderContext context{fixture.device(), *encoder, kFenceValueNone, {}};
            PPR_TEST_ASSERT(not pass.prepare(context, a.m_inputs, WorldLightingFrame{}));
            PPR_TEST_ASSERT(not pass.hasPublishedCells());
            PPR_TEST_ASSERT(not pass.holdAcceptedAttempt());
            pass.discardUnsubmitted();
            PPR_TEST_ASSERT(not pass.hasPublishedCells());
        }

        // Accept A with identifiable terrain, particle, palette and thermal
        // content.
        {
            auto encoder = makeEncoder(fixture);
            const PreRenderContext context{fixture.device(), *encoder, kFenceValueNone, {}};
            PPR_TEST_ASSERT(not pass.prepare(context, a.m_inputs, WorldLightingFrame{}));
            PPR_TEST_ASSERT(not pass.hasPublishedCells());
            PPR_TEST_ASSERT(not pass.finalize(context));
            submit(fixture, *encoder);
        }

        pass.notifySubmitted(1u);
        PPR_TEST_ASSERT(not pass.collectCompleted(1u));
        PPR_TEST_ASSERT(pass.hasPublishedCells());
        PPR_TEST_ASSERT(pass.acceptedFrameForTest() == 1u);

        const auto resolved_a = readLightingWords(fixture, pass.resolvedCellsForTest());
        const auto fill_a = readLightingWords(fixture, pass.fillCellsForTest());
        const auto medium_a = readLightingWords(fixture, pass.mediumForTest());
        rhi::IBuffer *const accepted_medium_a = pass.acceptedMediumForTest();
        rhi::IBuffer *const tentative_medium_a = pass.tentativeMediumForTest();
        PPR_TEST_ASSERT(accepted_medium_a != nullptr);
        PPR_TEST_ASSERT(tentative_medium_a != nullptr);
        PPR_TEST_ASSERT(accepted_medium_a != tentative_medium_a);
        PPR_TEST_ASSERT(pass.mediumForTest() == accepted_medium_a);
        const auto roles_a = readLightingWords(fixture, pass.cellRolesForTest());
        const auto fine_ac_a = readLightingWords(fixture, pass.fineCHAcForTest());
        PPR_TEST_ASSERT(pass.fineCHDcForTest() != nullptr);
        const auto fine_dc_a = readEditorTexture(fixture.device(), *pass.fineCHDcForTest());
        PPR_TEST_ASSERT(pass.acceptedSourceMaterialsForTest() == a.m_sources.get());
        PPR_TEST_ASSERT(pass.acceptedThermalLutForTest() == a.m_thermal.get());
        PPR_TEST_ASSERT(
            readLightingWords(fixture, pass.acceptedSourceMaterialsForTest()) ==
            readLightingWords(fixture, a.m_sources.get()));

        // A distinguishable candidate B is prepared and definitely discarded.
        // It must not replace A's owners or outputs.
        const u32 cell_b = nativeCellIndex(20u, 20u);
        LightingPublication b;
        b.publish(fixture, nativeCellIndex(5u, 5u), cell_b, float3{0.0f, 1.0f, 0.0f}, 0x22u);
        {
            auto encoder = makeEncoder(fixture);
            const PreRenderContext context{fixture.device(), *encoder, 1u, {}};
            PPR_TEST_ASSERT(not pass.prepare(context, b.m_inputs, WorldLightingFrame{}));
            PPR_TEST_ASSERT(pass.hasPublishedCells());
            PPR_TEST_ASSERT(pass.acceptedFrameForTest() == 1u);
            // The tentative attempt owns the other ring slot; the accepted
            // medium and pointer stay on A until this attempt is accepted.
            PPR_TEST_ASSERT(pass.acceptedMediumForTest() == accepted_medium_a);
            PPR_TEST_ASSERT(pass.mediumForTest() == accepted_medium_a);
            PPR_TEST_ASSERT(pass.tentativeMediumForTest() == tentative_medium_a);
            PPR_TEST_ASSERT(readLightingWords(fixture, pass.mediumForTest()) == medium_a);
            pass.discardUnsubmitted();
        }

        PPR_TEST_ASSERT(pass.acceptedFrameForTest() == 1u);
        PPR_TEST_ASSERT(pass.acceptedMediumForTest() == accepted_medium_a);
        PPR_TEST_ASSERT(pass.mediumForTest() == accepted_medium_a);
        PPR_TEST_ASSERT(readLightingWords(fixture, pass.mediumForTest()) == medium_a);
        PPR_TEST_ASSERT(pass.acceptedSourceMaterialsForTest() == a.m_sources.get());
        PPR_TEST_ASSERT(pass.acceptedThermalLutForTest() == a.m_thermal.get());
        PPR_TEST_ASSERT(pass.heldVisibleMaterialsForTest() == a.m_visuals.get());
        PPR_TEST_ASSERT(readLightingWords(fixture, pass.resolvedCellsForTest()) == resolved_a);

        // Hold A and execute the real inspection overlay. The held submission
        // reads A's cells, CH, visible palette, source palette and thermal table.
        PPR_TEST_ASSERT(pass.holdAcceptedAttempt());
        PPR_TEST_ASSERT(pass.heldAttempt());
        PPR_TEST_ASSERT(pass.inspectionAvailable());
        const u32 held_slot = pass.heldSlotForTest();
        PPR_TEST_ASSERT(held_slot < WorldLightingPass::kStatusRingSize);

        rhi::ComPtr<rhi::ITexture> target = makeOffscreenTarget(fixture.device());
        rhi::ComPtr<rhi::ITextureView> target_view{};
        PPR_TEST_ASSERT(not make_error_code(target->getDefaultView(target_view.writeRef())));
        CameraModel model{};
        model.m_camera_mode = ECameraProjection::orthographic;
        model.m_ortho_scale = 1.0f / 64.0f;
        Camera camera{ECameraProjection::orthographic};
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, 64, 64}});

        {
            rhi::RenderPassColorAttachment color{};
            color.view = target_view.get();
            rhi::RenderPassDesc description{};
            description.colorAttachments = &color;
            description.colorAttachmentCount = 1u;

            auto encoder = makeEncoder(fixture);
            auto *const render_pass = encoder->beginRenderPass(description);
            PPR_TEST_ASSERT(render_pass != nullptr);
            const RenderPipelineKey key{
                RenderPipelineSignature{.m_color_formats = {rhi::Format::RGBA8Unorm}, .m_color_format_count = 1u}};
            const DrawContext context{
                fixture.device(), *render_pass, key, rhi::Viewport::fromSize(64.0f, 64.0f),
                rhi::ScissorRect::fromSize(64u, 64u), int2{64, 64}, kFenceValueNone, {}};
            PPR_TEST_ASSERT(
                not pass.renderInspection(context, camera.getSnapshot(), {ELightingDiagnostic::occupancy}, 1.0f));
            render_pass->end();
            submit(fixture, *encoder);
        }

        pass.notifyReadSubmitted(2u);
        PPR_TEST_ASSERT(pass.heldSlotForTest() == held_slot);
        PPR_TEST_ASSERT(pass.heldReadSubmissionForTest() == 2u);

        const auto pixels = readEditorTexture(fixture.device(), *target);
        PPR_TEST_ASSERT(std::ranges::any_of(pixels, [](const std::byte value) { return value != std::byte{0}; }));

        // The held read is the same accepted attempt and moves no publication
        // state; every output and owner pair is byte-identical to A.
        PPR_TEST_ASSERT(pass.acceptedFrameForTest() == 1u);
        PPR_TEST_ASSERT(readLightingWords(fixture, pass.resolvedCellsForTest()) == resolved_a);
        PPR_TEST_ASSERT(readLightingWords(fixture, pass.fillCellsForTest()) == fill_a);
        PPR_TEST_ASSERT(readLightingWords(fixture, pass.mediumForTest()) == medium_a);
        PPR_TEST_ASSERT(readLightingWords(fixture, pass.cellRolesForTest()) == roles_a);
        PPR_TEST_ASSERT(readLightingWords(fixture, pass.fineCHAcForTest()) == fine_ac_a);
        PPR_TEST_ASSERT(pass.fineCHDcForTest() != nullptr);
        PPR_TEST_ASSERT(readEditorTexture(fixture.device(), *pass.fineCHDcForTest()) == fine_dc_a);
        PPR_TEST_ASSERT(pass.acceptedSourceMaterialsForTest() == a.m_sources.get());
        PPR_TEST_ASSERT(pass.acceptedThermalLutForTest() == a.m_thermal.get());
        PPR_TEST_ASSERT(
            readLightingWords(fixture, pass.acceptedThermalLutForTest()) ==
            readLightingWords(fixture, a.m_thermal.get()));
        PPR_TEST_ASSERT(not pass.collectCompleted(2u));

        // The next current publication is the one accepted warm update: B is
        // prepared again, accepted once and replaces A's owners and cells.
        {
            auto encoder = makeEncoder(fixture);
            const PreRenderContext context{fixture.device(), *encoder, 2u, {}};
            PPR_TEST_ASSERT(not pass.prepare(context, b.m_inputs, WorldLightingFrame{}));
            PPR_TEST_ASSERT(not pass.heldAttempt());
            PPR_TEST_ASSERT(not pass.finalize(context));
            submit(fixture, *encoder);
        }

        pass.notifySubmitted(3u);
        PPR_TEST_ASSERT(not pass.collectCompleted(3u));
        PPR_TEST_ASSERT(pass.acceptedFrameForTest() == 2u);
        PPR_TEST_ASSERT(pass.acceptedSourceMaterialsForTest() == b.m_sources.get());
        PPR_TEST_ASSERT(pass.acceptedThermalLutForTest() == b.m_thermal.get());
        PPR_TEST_ASSERT(pass.heldVisibleMaterialsForTest() == b.m_visuals.get());
        const auto resolved_b = readLightingWords(fixture, pass.resolvedCellsForTest());
        PPR_TEST_ASSERT(resolved_b[cell_b] == *lighting::packCell(1u, 300.0));
        PPR_TEST_ASSERT(resolved_b[cell_a] != *lighting::packCell(1u, 300.0));
    };

    PPR_UNIT_TEST (world_retirement_waits_for_inspection_reader) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);

        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not grid.shutdown());
        };

        GridScene scene;
        // More than one bounded retirement step of chunk payloads.
        GridScene::stageChunk(grid, fixture, scene, 9u);
        PPR_TEST_ASSERT(grid.lightingInputsAvailable());

        const auto encodeScene = [&](const FenceCompletionValue completed) -> std::error_code {
            auto encoder = makeEncoder(fixture);
            PreRenderContext context{fixture.device(), *encoder, completed, {}};
            PPR_RETURN_ERROR_ON_FAIL(Settlement, grid.prepareWorldLighting(context, WorldLightingFrame{}));
            PPR_RETURN_ERROR_ON_FAIL(Settlement, grid.finalizeWorldLighting(context));
            submit(fixture, *encoder);
            return {};
        };

        PPR_TEST_ASSERT(not encodeScene(kFenceValueNone));
        WorldLightingPass *const old_lighting = grid.activeWorldLightingForTest();
        PPR_TEST_ASSERT(old_lighting != nullptr);
        const GridWorldIdentity old_world = grid.activeWorldIdentity();
        grid.notifyFrameSubmitted(1u);
        grid.notifyWorldLightingSubmitted(1u);
        PPR_TEST_ASSERT(not grid.collectWorldLightingCompleted(1u));

        // C on the old world. The confirmed inspection submission advances the
        // matching world's last reader, not only the lighting slot's fence.
        grid.notifyWorldLightingReadSubmitted(3u);

        GridPass::GridStagedFrame stage{};
        stage.m_world_edge = WorldLightingPass::kWorldEdge;
        stage.m_cell_size_m = 1.0f;
        stage.m_content_fingerprint = 7u;
        GridTerrainVisual visual{};
        visual.m_material_id = 1u;
        visual.m_color_rgba = 0xffff'ffffu;
        stage.m_terrain_visuals.push_back(visual);
        stage.m_tiles.push_back(
            GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = GridTileRange{0, 0, 128, 128}, .m_chunk_id = 0u});
        PPR_TEST_ASSERT(not grid.stageWorldCandidate(2u, 2u, stage));

        bool prepared = false;
        for (u32 step = 0u; step < 32u and not prepared; ++step) {
            const auto progress = grid.advanceWorldCandidate(fixture.device(), 2u, 8u);
            PPR_TEST_ASSERT(progress.has_value());
            prepared = *progress;
        }

        PPR_TEST_ASSERT(prepared);
        PPR_TEST_ASSERT(not grid.activateWorldCandidate(2u, 2u, 7u));
        PPR_TEST_ASSERT(grid.activeWorldIdentity().m_job_id == 2u);

        // Completion through A/B only cannot retire the old world: its last
        // reader is C's fence, and the old lighting owner is still present.
        PPR_TEST_ASSERT(not grid.worldCandidateAdmissionReady(2u));
        const auto waiting = grid.retiringWorldForTest();
        PPR_TEST_ASSERT(waiting.m_present);
        PPR_TEST_ASSERT(waiting.m_job_id == old_world.m_job_id);
        PPR_TEST_ASSERT(waiting.m_world_generation == old_world.m_world_generation);
        PPR_TEST_ASSERT(waiting.m_lighting == old_lighting);
        PPR_TEST_ASSERT(waiting.m_last_reader == 3u);

        // Completing C releases lighting even while the old chunk payloads
        // still need another retirement step.
        PPR_TEST_ASSERT(not grid.worldCandidateAdmissionReady(3u));
        const auto draining = grid.retiringWorldForTest();
        PPR_TEST_ASSERT(draining.m_present);
        PPR_TEST_ASSERT(draining.m_lighting == nullptr);

        // The retiring bundle still gates admission of another candidate.
        bool retired = false;
        for (u32 step = 0u; step < 32u and not retired; ++step) {
            const bool ready = grid.worldCandidateAdmissionReady(3u);
            retired = not grid.retiringWorldForTest().m_present;
            if (retired) {
                PPR_TEST_ASSERT(ready);
            }
        }

        PPR_TEST_ASSERT(retired);
        PPR_TEST_ASSERT(grid.activeWorldIdentity().m_job_id == 2u);
        PPR_TEST_ASSERT(grid.worldCandidateAdmissionReady(4u));
        PPR_TEST_ASSERT(not grid.retiringWorldForTest().m_present);
    };

    void run_stale_epoch(UnitTest::IRun &_, Fixture &fixture) {

        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not grid.shutdown());
        };

        GridScene scene;
        GridScene::stageChunk(grid, fixture, scene);

        const auto makeViewBuffer = [&](const u32 stride) {
            rhi::BufferDesc description{};
            description.size = stride;
            description.elementSize = stride;
            description.memoryType = rhi::MemoryType::DeviceLocal;
            description.usage = rhi::BufferUsage::ShaderResource;
            description.defaultState = rhi::ResourceState::ShaderResource;
            rhi::ComPtr<rhi::IBuffer> buffer;
            PPR_TEST_ASSERT(
                not make_error_code(fixture.device().createBuffer(description, nullptr, buffer.writeRef())));
            return buffer;
        };

        auto live = std::make_shared<std::atomic<u64>>(1u);
        GridParticleGpuView view{};
        view.m_numerical = makeViewBuffer(kGridParticleNumericalStride);
        view.m_readonly = makeViewBuffer(kGridParticleReadonlyStride);
        view.m_live_epoch = live;
        view.m_world = grid.activeWorldIdentity();
        view.m_device_epoch = 1u;
        view.m_publication = 1u;
        view.m_terrain_revision = 1u;
        view.m_joint_tick = 1u;
        view.m_origin = 3.0;

        // The metadata is the publication's own immutable snapshot, so the pass
        // can validate the material domain before it packs anything.
        GridParticleMetadataRow row{};
        row.m_id_low = 1u;
        row.m_source_row = 0u;
        row.m_material_temperature = 1u;
        row.m_radius = 0.5f;
        const auto metadata = prepareGridParticleMetadata(fixture.device(), {&row, 1u}, 1u, 1.0, 1u);
        PPR_TEST_ASSERT(metadata.has_value());
        view.m_metadata = *metadata;

        PPR_TEST_ASSERT(view.current());
        PPR_TEST_ASSERT(grid.gpuParticleFrameCurrent(view));
        PPR_TEST_ASSERT(not grid.applyGpuParticleView(view));
        PPR_TEST_ASSERT(grid.particlePresentationForTest() == EParticlePresentation::current);
        PPR_TEST_ASSERT(grid.activeParticlePresentation().has_value());

        // A live publication is what transport consumes: the resolved-cell
        // projection nominates its candidates from this same view.
        const auto live_inputs = grid.lightingInputs();
        PPR_TEST_ASSERT(live_inputs.has_value());
        PPR_TEST_ASSERT(live_inputs->m_particles.m_numerical and live_inputs->m_particles.m_metadata);
        PPR_TEST_ASSERT(
            live_inputs->m_identity ==
            GridParticlePresentationIdentity{
                view.m_world, view.m_publication, view.m_terrain_revision, view.m_joint_tick});

        // The publisher released a newer epoch after this view was captured: the
        // view is alive but no longer owned. A frame that offers no view may
        // still proceed - it carries CPU seeds or a hold, and neither reads
        // solver storage - while the pass keeps its own retained pack.
        live->store(2u, std::memory_order_release);
        PPR_TEST_ASSERT(not view.current());
        PPR_TEST_ASSERT(grid.gpuParticleFrameCurrent(view));
        PPR_TEST_ASSERT(grid.gpuParticleFrameCurrent(std::nullopt));

        // A view from another world is a defect, not a transient.
        GridParticleGpuView foreign = view;
        foreign.m_world.m_world_generation += 1u;
        PPR_TEST_ASSERT(not grid.gpuParticleFrameCurrent(foreign));
        PPR_TEST_ASSERT(grid.applyGpuParticleView(foreign) == std::errc::invalid_argument);

        // Liveness is the renderer's decision too (finding D10): the not-current
        // view is the same hold skip, never `invalid_argument`, and installing it
        // is refused so nothing can pack from the superseded epoch.
        PPR_TEST_ASSERT(not grid.applyGpuParticleView(view));
        PPR_TEST_ASSERT(grid.particlePresentationForTest() == EParticlePresentation::held);
        PPR_TEST_ASSERT(not grid.activeParticlePresentation().has_value());

        // The hold withdraws the transport-stage input instead of failing: the
        // projection runs with no particle candidates and never reads the
        // superseded epoch (the old path returned `resource_unavailable_try_again`
        // and stopped the loop).
        const auto held_inputs = grid.lightingInputs();
        PPR_TEST_ASSERT(held_inputs.has_value());
        PPR_TEST_ASSERT(
            not held_inputs->m_particles.m_numerical and
            not held_inputs->m_particles.m_readonly and
            not held_inputs->m_particles.m_metadata);
        PPR_TEST_ASSERT(held_inputs->m_identity == GridParticlePresentationIdentity{});

        // A presentation-cache invalidation between preparation and the next
        // frame must not disturb the hold: the same skip applies, nothing is
        // installed, no pack is encoded and no particle storage appears.
        grid.clearCache();
        PPR_TEST_ASSERT(grid.particlePresentationForTest() == EParticlePresentation::held);
        PPR_TEST_ASSERT(not grid.applyGpuParticleView(view));
        PPR_TEST_ASSERT(grid.particlePresentationForTest() == EParticlePresentation::held);
        PPR_TEST_ASSERT(grid.particlePackEncodesForTest() == 0u);
        PPR_TEST_ASSERT(grid.particleBuffersForTest() == std::array<rhi::IBuffer *, 3u>{});
        PPR_TEST_ASSERT(not grid.activeParticlePresentation().has_value());

        // The next current publication installs and resumes.
        view.m_device_epoch = 2u;
        view.m_publication = 2u;
        view.m_live_epoch = std::make_shared<std::atomic<u64>>(2u);
        PPR_TEST_ASSERT(view.current());
        PPR_TEST_ASSERT(not grid.applyGpuParticleView(view));
        PPR_TEST_ASSERT(grid.particlePresentationForTest() == EParticlePresentation::current);
        PPR_TEST_ASSERT(grid.activeParticlePresentation().has_value());
    }

    PPR_UNIT_TEST (stale_publication_epoch_is_rejected_before_encode) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);
        run_stale_epoch(_, fixture);
    };

    // ------------------------------------------------------------------
    // stage-B acceptance and the retained picture
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (picture_source_priority_table_and_sealed_zoom) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);

        PostProcessPass post{};
        PPR_TEST_ASSERT(not post.initialize(*fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not post.shutdown());
        };

        const WorldBoundary boundary{19u, 32u, 6u, EWorldBoundaryPhase::released};
        const GridWorldIdentity world{1u, 1u, 1u};
        const ReleasedSceneStamp scene{boundary, 8u};
        const WorldOffer live = WorldOffer::live(boundary, {1u, 2u});
        const WorldOffer sealed{boundary.scope(), ReleasedRedrawPermit{scene, {boundary, 7u}}};
        const WorldOffer read_only{boundary.scope(), PictureReadOnly{}};

        const int2 extent{64, 64};
        const CameraSnapshot camera{};
        DesiredPicture desired{camera, {}};
        desired.m_key.m_grid = *makePresentationGrid(extent, 1u);
        desired.m_key.m_lighting = PostProcessPass::PictureLighting{.m_sky_hour = 8};
        for (u32 diagonal = 0u; diagonal < 16u; diagonal += 5u) {
            desired.m_key.m_matrices[diagonal] = 1.0f;
            desired.m_key.m_matrices[16u + diagonal] = 1.0f;
        }

        auto resolved = makeResolvedTarget(fixture.device());
        rhi::ComPtr<rhi::ITextureView> resolved_view;
        PPR_TEST_ASSERT(not make_error_code(resolved->getDefaultView(resolved_view.writeRef())));
        PPR_TEST_ASSERT(not post.beginFrame(fixture.device(), extent, world, kFenceValueNone, desired.m_key.m_post));
        {
            auto encoder = makeEncoder(fixture);
            PreRenderContext context{fixture.device(), *encoder, kFenceValueNone, {}};
            const ResolvedHdrView view{
                .m_view = resolved_view, .m_world = world, .m_backing = extent, .m_valid = extent};
            PPR_TEST_ASSERT(not post.prepare(context, view, desired.m_key.m_post, {}));
            submit(fixture, *encoder);
        }
        post.notifySubmitted(9u, {.m_content = {boundary, world}, .m_key = desired.m_key, .m_released_scene = scene});

        const OwnerAvailability all{
            .m_released = scene,
            .m_accepted = post.acceptedPicture(),
            .m_live_ready = true,
            .m_overlay_compatible = true};
        PPR_TEST_ASSERT(all.m_accepted and all.m_accepted->m_picture.generation() == 9u);
        const auto choose = [&](const FrameOffer &offer, const OwnerAvailability &available) {
            return selectPictureSource(offer, desired, available);
        };

        for (const auto &[reason, absence]: std::array{
                 std::pair{ENoWorldReason::loading, PictureAbsence::Loading},
                 std::pair{ENoWorldReason::unbound, PictureAbsence::NoWorld},
                 std::pair{ENoWorldReason::ui_screen, PictureAbsence::SurfaceOnly}}) {
            const auto result = choose(NoWorldScreen{reason}, all);
            PPR_TEST_ASSERT(not result and result.error() == absence);
        }

        const auto current = choose(live, all);
        PPR_TEST_ASSERT(
            current and std::get<LiveAB>(*current).inputs.m_permit == std::get<LiveInputPermit>(live.m_access));
        auto held = all;
        held.m_live_ready = false;
        for (const auto &offer: {live, sealed, read_only}) {
            const auto result = choose(offer, held);
            PPR_TEST_ASSERT(result and std::get<RetainedB>(*result).picture == all.m_accepted->m_picture);
        }

        auto moving = held;
        moving.m_accepted->m_source.m_motion_pending = true;
        const auto throttled = choose(sealed, moving);
        PPR_TEST_ASSERT(throttled and std::holds_alternative<RetainedB>(*throttled));
        auto budgeted = sealed;
        budgeted.m_advance_motion = true;
        const auto endpoint = choose(budgeted, moving);
        PPR_TEST_ASSERT(endpoint and std::get<ReleasedAB>(*endpoint).scene.m_stamp == scene);
        moving.m_released.reset();
        const auto fallback = choose(budgeted, moving);
        PPR_TEST_ASSERT(fallback and std::get<RetainedB>(*fallback).picture == all.m_accepted->m_picture);

        const WorldOffer foreign{{19u, 33u}, PictureReadOnly{}};
        auto overlay_required = held;
        overlay_required.m_overlay_compatible = false;
        auto different_settings = held;
        different_settings.m_accepted->m_source.m_key.m_lighting->m_sky_hour = 12;
        auto different_surface = held;
        different_surface.m_accepted->m_source.m_key.m_surface.m_generation += 1u;
        auto different_content = held;
        ++different_content.m_accepted->m_source.m_released_scene->m_publication;

        for (const auto &available: {overlay_required, different_settings, different_surface, different_content}) {
            const auto result = choose(sealed, available);
            PPR_TEST_ASSERT(result and std::get<ReleasedAB>(*result).scene.m_stamp == scene);
        }
        for (const auto &result: {choose(foreign, held), choose(read_only, overlay_required)}) {
            PPR_TEST_ASSERT(not result and result.error() == PictureAbsence::WorldPictureUnavailable);
        }

        auto wrong_publication = different_content;
        wrong_publication.m_released = wrong_publication.m_accepted->m_source.m_released_scene;
        const auto unauthorized = choose(sealed, wrong_publication);
        PPR_TEST_ASSERT(not unauthorized and unauthorized.error() == PictureAbsence::WorldPictureUnavailable);

        auto tuned = desired;
        tuned.m_key.m_grid_tuning.back() = 2.0f;
        const auto tuned_scene = selectPictureSource(sealed, tuned, held);
        PPR_TEST_ASSERT(tuned_scene and std::get<ReleasedAB>(*tuned_scene).scene.m_stamp == scene);

        const auto tuned_read_only = selectPictureSource(read_only, tuned, held);
        PPR_TEST_ASSERT(not tuned_read_only and tuned_read_only.error() == PictureAbsence::WorldPictureUnavailable);
        tuned.m_key.m_grid_tuning = desired.m_key.m_grid_tuning;
        const auto restored = selectPictureSource(read_only, tuned, held);
        PPR_TEST_ASSERT(restored and std::get<RetainedB>(*restored).picture == all.m_accepted->m_picture);

        // Same S, world, surface and extent; V1 must redraw S while sealed.
        CameraSnapshot zoom = camera;
        ++zoom.m_revision;
        zoom.m_projection[0u][0u] *= 2.0f;
        DesiredPicture requested_zoom{zoom, desired.m_key};
        requested_zoom.m_key.m_matrices[16u] = zoom.m_projection[0u][0u];
        const auto zoomed = selectPictureSource(sealed, requested_zoom, held);
        PPR_TEST_ASSERT(zoomed and std::holds_alternative<ReleasedAB>(*zoomed));
        const auto &redraw = std::get<ReleasedAB>(*zoomed).scene;
        PPR_TEST_ASSERT(redraw.m_stamp == scene and redraw.m_camera.m_revision == zoom.m_revision);
        PPR_TEST_ASSERT(redraw.m_grid == desired.m_key.m_grid);

        const auto zoomed_live = selectPictureSource(live, requested_zoom, held);
        PPR_TEST_ASSERT(zoomed_live and std::get<ReleasedAB>(*zoomed_live).scene.m_stamp == scene);
        held.m_released.reset();
        const auto absent = selectPictureSource(live, requested_zoom, held);
        PPR_TEST_ASSERT(not absent and absent.error() == PictureAbsence::WorldPictureUnavailable);
    };

    PPR_UNIT_TEST (rejected_resolve_preserves_exposure_and_retained_picture) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);

        PostProcessPass post{};
        PPR_TEST_ASSERT(not post.initialize(*fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not post.shutdown());
        };

        const GridWorldIdentity world{1u, 1u, 1u};
        rhi::ComPtr<rhi::ITexture> resolved = makeResolvedTarget(fixture.device());
        rhi::ComPtr<rhi::ITextureView> resolved_view;
        PPR_TEST_ASSERT(not make_error_code(resolved->getDefaultView(resolved_view.writeRef())));
        const int2 extent{64, 64};
        const ResolvedHdrView view{
            .m_view = resolved_view,
            .m_world = world,
            .m_backing = extent,
            .m_valid = extent,
        };
        const PostProcessSettings settings{};
        const TimeSpan active_elapsed = std::chrono::milliseconds{250};

        PPR_TEST_ASSERT(not post.beginFrame(fixture.device(), extent, world, kFenceValueNone, settings));
        {
            auto encoder = makeEncoder(fixture);
            PreRenderContext context{fixture.device(), *encoder, kFenceValueNone, {}};
            PPR_TEST_ASSERT(not post.prepare(context, view, settings, active_elapsed));
            submit(fixture, *encoder);
        }

        PostProcessPass::AppliedPictureKey key{};
        key.m_grid = *makePresentationGrid(extent, 1u);
        key.m_lighting = PostProcessPass::PictureLighting{.m_sky_hour = 8};
        PPR_TEST_ASSERT(not post.acceptedPicture());
        const WorldBoundary produced{19u, 32u, 15u, EWorldBoundaryPhase::released};
        const GridParticlePresentationIdentity particles{world, 8u, 9u, 12u};
        ReconstructionHistoryStamp history{};
        history.m_presentation_serial = 1u;
        history.m_grid.m_resolved = extent;
        history.m_established = true;
        history.m_reset = true;
        post.notifySubmitted(
            1u, {.m_content = {produced, world},
                    .m_key = key,
                    .m_particles = particles,
                    .m_history = history,
                    .m_presentation_serial = 1u});
        const auto accepted_exposure = post.exposureRoleForTest();
        auto different_key = key;
        different_key.m_lighting->m_sky_hour = 12;
        // A later resolve attempt is definitely rejected: it commits no
        // exposure role and the previously accepted picture stays presentable.
        PPR_TEST_ASSERT(not post.beginFrame(fixture.device(), extent, world, 1u, settings));
        {
            auto encoder = makeEncoder(fixture);
            PreRenderContext context{fixture.device(), *encoder, 1u, {}};
            PPR_TEST_ASSERT(not post.prepare(context, view, settings, active_elapsed));
        }
        post.discardUnsubmitted();
        const auto preserved_exposure = post.exposureRoleForTest();
        PPR_TEST_ASSERT(preserved_exposure.m_slot == accepted_exposure.m_slot);
        PPR_TEST_ASSERT(preserved_exposure.m_active_baseline == accepted_exposure.m_active_baseline);
        const auto old_b = post.acceptedPicture();
        PPR_TEST_ASSERT(old_b and old_b->m_picture.generation() == 1u);
        const auto old_picture = old_b->m_picture;
        PPR_TEST_ASSERT(post.latchPicture(old_picture));
        const auto &retained = post.pictureSource(old_picture);
        PPR_TEST_ASSERT(
            retained.m_content.m_boundary == produced and
            retained.m_content.m_grid == world and
            retained.m_particles == particles);
        PPR_TEST_ASSERT(retained.m_extent.x == extent.x and retained.m_extent.y == extent.y);
        PPR_TEST_ASSERT(retained.m_presentation_serial == 1u and retained.m_history.m_reset);

        // A later producer from a newer particle epoch cannot retarget an
        // already-selected C, even if its own B is accepted first.
        const GridWorldIdentity newer_world{2u, 2u, 2u};
        const WorldBoundary newer_boundary{19u, 32u, 16u, EWorldBoundaryPhase::released};
        const GridParticlePresentationIdentity newer_particles{newer_world, 9u, 10u, 13u};
        auto newer_view = view;
        newer_view.m_world = newer_world;
        PPR_TEST_ASSERT(not post.beginFrame(fixture.device(), extent, newer_world, 1u, settings));
        {
            auto encoder = makeEncoder(fixture);
            PreRenderContext context{fixture.device(), *encoder, 1u, {}};
            PPR_TEST_ASSERT(not post.prepare(context, newer_view, settings, active_elapsed));
            submit(fixture, *encoder);
        }
        history.m_presentation_serial = 2u;
        history.m_reset = false;
        post.notifySubmitted(
            2u, {.m_content = {newer_boundary, newer_world},
                    .m_key = different_key,
                    .m_particles = newer_particles,
                    .m_history = history,
                    .m_presentation_serial = 2u});

        // Stage C presenting that retained picture extends its reader fence and
        // commits no new exposure/history state.
        PPR_TEST_ASSERT(
            retained.m_content.m_boundary == produced and
            retained.m_content.m_grid == world and
            retained.m_particles == particles);
        PPR_TEST_ASSERT(retained.m_presentation_serial == 1u and retained.m_history.m_presentation_serial == 1u);
        PPR_TEST_ASSERT(retained.m_key == key);
        post.settlePictureRead(old_picture, 3u);
        PPR_TEST_ASSERT(post.exposureRoleForTest().m_slot != old_picture.slot());
        PPR_TEST_ASSERT(not post.latchPicture(old_picture));

        const auto new_b = post.acceptedPicture();
        PPR_TEST_ASSERT(new_b and new_b->m_picture.generation() == 2u);
        const auto new_picture = new_b->m_picture;
        PPR_TEST_ASSERT(post.latchPicture(new_picture));
        PPR_TEST_ASSERT(post.pictureSource(new_picture).m_particles == newer_particles);
        PPR_TEST_ASSERT(post.pictureSource(new_picture).m_content.m_boundary == newer_boundary);
        PPR_TEST_ASSERT(post.pictureSource(new_picture).m_key == different_key);
        post.settlePictureRead(new_picture, kFenceValueNone);

        const auto unpinned = post.acceptedPicture();
        PPR_TEST_ASSERT(unpinned and unpinned->m_picture == new_picture);

        // A B with unknown applied lighting can still be presented once.
        PPR_TEST_ASSERT(not post.beginFrame(fixture.device(), extent, newer_world, 3u, settings));
        {
            auto encoder = makeEncoder(fixture);
            PreRenderContext context{fixture.device(), *encoder, 3u, {}};
            PPR_TEST_ASSERT(not post.prepare(context, newer_view, settings, active_elapsed));
            submit(fixture, *encoder);
        }
        different_key.m_lighting.reset();
        post.notifySubmitted(4u, {.m_key = different_key, .m_presentation_serial = 3u});
        PPR_TEST_ASSERT(not post.acceptedPicture());
        const auto unknown = post.latchProducedPicture(4u);
        PPR_TEST_ASSERT(unknown and not post.pictureSource(*unknown).m_key.m_lighting);
        post.settlePictureRead(*unknown, kFenceValueNone);
        PPR_TEST_ASSERT(not post.collectCompleted(4u));
    };

    // ------------------------------------------------------------------
    // editor-level A/B/C settlement (real window, inline reference lane)
    // ------------------------------------------------------------------

    // Every test below owns a real GLFW-backed window, so it runs a full
    // platform init/terminate cycle. Run them in forked child processes
    // (UnitTest::fork): repeated in-process GLX reloads fail after roughly a
    // dozen cycles, whereas a fresh child starts with clean native state.
    struct SettlementEditorApp : ApplicationEditor {
        using ApplicationEditor::serviceControls_;

        std::optional<RenderFrameResult> m_last_result{};

        explicit SettlementEditorApp(const std::span<const char *const> argv, const bool threaded = false)
            : ApplicationEditor("SettlementEditor", argv) {
            setRenderLaneEnabled(threaded);
        }

        [[nodiscard]] std::error_code boot() {
            return ApplicationEditor::initialize();
        }
        [[nodiscard]] std::error_code teardown() {
            return ApplicationEditor::shutdown();
        }
        [[nodiscard]] std::error_code tick(const TimeSpan dt) {
            return ApplicationEditor::update(dt);
        }
        [[nodiscard]] std::error_code draw() {
            return ApplicationEditor::render();
        }
        void drawAfterClientProvisioning(const auto &stage) {
            constexpr auto frame_delta = std::chrono::milliseconds{16};

            for (u32 attempt = 0u; attempt < 4u; ++attempt) {
                // Direct tick/draw skips the run loop's client control boundary.
                // Release the receipt before provisioning and restage on retry.
                m_last_result.reset();
                PPR_TEST_ASSERT(not serviceControls_());
                PPR_TEST_ASSERT(not tick(frame_delta));
                stage();
                PPR_TEST_ASSERT(not draw());
                awaitResult([&] { return m_last_result.has_value(); });

                const auto &result = *m_last_result;
                if (result.m_drop_reason != ERenderFrameDrop::client_capacity) {
                    return;
                }

                PPR_TEST_ASSERT(result.m_dropped and not result.m_presented and not result.m_error);
                PPR_TEST_ASSERT(result.m_submit_value == kFenceValueNone and not result.m_submit_possibly_executed);
            }

            PPR_TEST_ASSERT(m_last_result->m_drop_reason != ERenderFrameDrop::client_capacity);
        }

        void presentInitialFrame() {
            drawAfterClientProvisioning([] {});
            PPR_TEST_ASSERT(not m_last_result->m_error and not m_last_result->m_submit_possibly_executed);
            PPR_TEST_ASSERT(m_last_result->m_presented);
            PPR_TEST_ASSERT(std::ranges::all_of(m_last_result->m_stages, [](const auto &stage) {
                return stage.m_settlement == FrameSettlement::kSubmitted;
            }));
        }

        [[nodiscard]] RenderLane &lane() noexcept {
            return *renderLane();
        }

        void awaitResult(const auto &ready, const std::error_code expected = {}) {
            // Validation layers make a debug resolution frame far slower than
            // production; the assertion below still requires the result.
            const auto timeout = std::getenv("PPR_TEST_GPU_VALIDATION") != nullptr ? std::chrono::seconds{180}
                                                                                   : std::chrono::seconds{30};
            const auto deadline = std::chrono::steady_clock::now() + timeout;
            while (not ready() and std::chrono::steady_clock::now() < deadline) {
                const auto error = collectOwnedDeviceWait_();
                PPR_TEST_ASSERT(error == (ready() ? expected : std::error_code{}));
            }

            PPR_TEST_ASSERT(ready());
        }

        void onRenderOwner(RenderLaneOperation callback) {
            auto operation = std::make_unique<RenderLaneOperation>(std::move(callback));
            const auto ticket = lane().tryBeginOperation(operation);
            PPR_TEST_ASSERT(ticket.has_value());

            const auto completed = lane().waitOperation(*ticket);
            PPR_TEST_ASSERT(completed and completed->m_ran);
            PPR_TEST_ASSERT(not completed->m_operation_error and not completed->m_transport_error);
        }

        std::optional<GridWorldResult> m_last_world_result{};

        void onGridWorldCompleted_(const GridWorldResult &result) override {
            m_last_world_result = result;
        }
        void injectStageFailure(const std::optional<u32> stage) noexcept {
            setInjectedStageSubmitFailureForTest(stage);
        }

        void onLaneFrameConsumed_(const RenderFrameResult &result) override {
            ApplicationEditor::onLaneFrameConsumed_(result);
            m_last_result = result;
        }
    };

    [[nodiscard]] FenceCompletionValue stageValue(const RenderFrameResult &result, const u32 stage) noexcept {
        return result.m_stages[stage].m_submission;
    }

    PPR_UNIT_TEST (editor_builds_identical_offers_for_inline_and_worker, UnitTest::fork) {
        struct OfferProbe : SettlementEditorApp {
            std::optional<FrameOffer> m_offer{};
            u64 m_staged_seed{};

            explicit OfferProbe(const bool threaded) : SettlementEditorApp({}, threaded) {
            }

            std::error_code executeRenderWork_(const RenderFrameRequest &request, RenderFrameResult &) override {
                m_offer = request.offer();
                m_staged_seed = request.m_grid_stage.m_ack_seed;
                return {};
            }
        };

        const WorldBoundary boundary{19u, 32u, 6u, EWorldBoundaryPhase::released};
        const WorldUpdateTicket writer{boundary, 7u};
        const ReleasedSceneStamp scene{boundary, 8u};
        const auto capture = [&](const bool threaded) {
            OfferProbe app{threaded};
            PPR_TEST_ASSERT(not app.boot());
            PPR_DEFER {
                PPR_TEST_ASSERT(not app.teardown());
            };
            if (threaded) {
                PPR_TEST_ASSERT(not app.lane().bindWorldBoundary(boundary));
                app.lane().publishReleasedScene(scene);
            }

            const auto frame = [&](const FrameOffer &offer, const u64 expected_seed) {
                app.m_offer.reset();
                app.drawAfterClientProvisioning(
                    [&] { app.submitGridStage(GridStagedFrame{.m_offer = offer, .m_ack_seed = 47u}); });
                PPR_TEST_ASSERT(not app.m_last_result->m_dropped);
                PPR_TEST_ASSERT(app.m_offer and app.m_staged_seed == expected_seed);
                return *app.m_offer;
            };

            const auto live = frame(WorldOffer::live(boundary), 47u);
            if (threaded) {
                PPR_TEST_ASSERT(not app.lane().sealWorldBoundary(writer));
            }

            return std::array{
                live,
                frame(WorldOffer{boundary.scope(), ReleasedRedrawPermit{scene, writer}}, 0u),
                frame(WorldOffer{boundary.scope(), PictureReadOnly{}}, 0u),
                frame(NoWorldScreen{ENoWorldReason::loading}, 0u),
            };
        };

        const auto inline_offers = capture(false);
        const auto lane_offers = capture(true);
        PPR_TEST_ASSERT(inline_offers == lane_offers);
    };

    // ------------------------------------------------------------------
    // shared editor staging helpers
    // ------------------------------------------------------------------

    void stageEditorChunk(SettlementEditorApp &app, const u32 chunk_id = 0u) {
        const i32 base = static_cast<i32>(chunk_id) * 128;
        GridPass::GridStagedFrame staged{};
        staged.m_world_edge = WorldLightingPass::kWorldEdge;
        staged.m_cell_size_m = 1.0f;
        staged.m_terrain_visuals.push_back(GridTerrainVisual{.m_material_id = 1u, .m_color_rgba = 0xffff'ffffu});
        staged.m_tiles.push_back(
            GridTileSubmission{
                .m_dirty_mask = 1u,
                .m_tile_range = GridTileRange{base, 0, base + 128, 128},
                .m_chunk_id = chunk_id,
            });
        GridPass::GridStagedUpload upload{};
        upload.m_chunk_id = chunk_id;
        upload.m_payload.m_rect[0] = static_cast<float>(base);
        upload.m_payload.m_rect[1] = 0.0f;
        upload.m_payload.m_rect[2] = static_cast<float>(base + 128);
        upload.m_payload.m_rect[3] = 128.0f;
        upload.m_cell_materials.assign(GridPass::kCellsPerChunk, 1u);
        upload.m_cell_words.assign(GridPass::kCellsPerChunk, 0u);
        staged.m_uploads.push_back(std::move(upload));
        app.submitGridStage(std::move(staged));
    }

    void retainEditorTerrain(SettlementEditorApp &app) {
        GridPass::GridStagedFrame retained{};
        retained.m_retain_content = true;
        app.submitGridStage(std::move(retained));
    }

    void resizeEditorWindow(IWindowService &windows, const Window &window, const int2 extent) {
        const auto resized = windows.configureDisplayWindow(window, nullptr, window.m_window_position, extent, {});
        PPR_TEST_ASSERT(resized.has_value());

        // The native resize may arrive after configureDisplayWindow returns.
        // No post-resize frame or fault injection should use the old extent.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
        while (window.m_framebuffer_size.x != extent.x or window.m_framebuffer_size.y != extent.y) {
            PPR_TEST_ASSERT(std::chrono::steady_clock::now() < deadline);
            PPR_TEST_ASSERT(not windows.pollEvents());
            std::this_thread::sleep_for(std::chrono::milliseconds{2});
        }
    }

    void submitEditorWorld(SettlementEditorApp &app, const EGridWorldCommand kind, const bool final_batch) {
        auto command = std::make_shared<GridWorldCommand>();
        command->m_kind = kind;
        command->m_sequence = 2u;
        command->m_job_id = 1u;
        command->m_world_generation = 1u;
        command->m_content_fingerprint = 1u;
        command->m_final_batch = final_batch;
        if (kind == EGridWorldCommand::begin) {
            command->m_stage.m_world_edge = WorldLightingPass::kWorldEdge;
            command->m_stage.m_cell_size_m = 1.0f;
            command->m_stage.m_content_fingerprint = 1u;
            command->m_stage.m_terrain_visuals.push_back(
                GridTerrainVisual{.m_material_id = 1u, .m_color_rgba = 0xffff'ffffu});
            command->m_stage.m_tiles.push_back(
                GridTileSubmission{
                    .m_dirty_mask = 1u,
                    .m_tile_range = GridTileRange{128, 0, 256, 128},
                    .m_chunk_id = 1u,
                });
        } else if (kind == EGridWorldCommand::append) {
            GridPass::GridStagedUpload upload{};
            upload.m_chunk_id = 1u;
            upload.m_payload.m_rect[0] = 128.0f;
            upload.m_payload.m_rect[1] = 0.0f;
            upload.m_payload.m_rect[2] = 256.0f;
            upload.m_payload.m_rect[3] = 128.0f;
            upload.m_cell_materials.assign(GridPass::kCellsPerChunk, 1u);
            upload.m_cell_words.assign(GridPass::kCellsPerChunk, 0u);
            command->m_stage.m_uploads.push_back(std::move(upload));
        }
        PPR_TEST_ASSERT(not app.submitGridWorld(std::move(command)));
        PPR_TEST_ASSERT(app.m_last_world_result.has_value());
        PPR_TEST_ASSERT(not app.m_last_world_result->m_error);
        PPR_TEST_ASSERT(app.m_last_world_result->m_applied);
    }

    void replaceEditorWorld(SettlementEditorApp &app) {
        submitEditorWorld(app, EGridWorldCommand::begin, false);
        submitEditorWorld(app, EGridWorldCommand::append, true);
        submitEditorWorld(app, EGridWorldCommand::advance, false);
        PPR_TEST_ASSERT(app.m_last_world_result->m_ready);
        submitEditorWorld(app, EGridWorldCommand::activate, false);
        PPR_TEST_ASSERT(app.getGridPass().activeWorldIdentity().m_job_id == 1u);
    }

    // Retire prior work, then fill the ledger to leave exactly `free` credits.
    void holdCreditsLeaving(
        Renderer &renderer, rhi::IDevice &device, const u32 free, rhi::ComPtr<rhi::ITexture> &filler) {
        PPR_TEST_ASSERT(not renderer.waitForFenceValue(renderer.lastSubmittedFenceValue()));
        PPR_TEST_ASSERT(not renderer.retireCompletedFrames());

        renderer.setTestHoldSweep(true);
        filler = makeOffscreenTarget(device);
        PPR_TEST_ASSERT(filler);
        while (renderer.outstandingFrameCount() + free < FrameCreditLedger::capacity()) {
            PPR_TEST_ASSERT(not renderer.renderToTexture(*filler, {}));
        }
        PPR_TEST_ASSERT(renderer.outstandingFrameCount() + free == FrameCreditLedger::capacity());
    }

    void releaseCredits(Renderer &renderer, rhi::ComPtr<rhi::ITexture> &filler) {
        renderer.setTestHoldSweep(false);
        PPR_TEST_ASSERT(not renderer.waitForFenceValue(renderer.lastSubmittedFenceValue()));
        PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
        PPR_TEST_ASSERT(renderer.outstandingFrameCount() == 0u);
        filler.setNull();
    }

    // ------------------------------------------------------------------
    // authoritative editor observation for non-contamination evidence
    // ------------------------------------------------------------------

    [[nodiscard]] std::vector<std::byte> readEditorTexture(rhi::IDevice &device, rhi::ITexture &texture) {
        shader::ComPtr<ISlangBlob> blob{};
        rhi::SubresourceLayout layout{};
        PPR_TEST_ASSERT(not make_error_code(device.readTexture(&texture, 0u, 0u, blob.writeRef(), &layout)));
        PPR_TEST_ASSERT(blob.get() != nullptr and blob->getBufferPointer() != nullptr);
        const auto *const source = static_cast<const std::byte *>(blob->getBufferPointer());
        return {source, source + blob->getBufferSize()};
    }

    // Encodes one stage-B attempt (reconstruction then post) in its own
    // submission and waits for it, so the test controls acceptance explicitly.
    struct ResolveAttempt {
        CameraSnapshot m_snapshot{};
        PresentationGrid m_grid{};
        GridWorldIdentity m_world{1u, 1u, 1u};
        TimeSpan m_active_elapsed{};
    };

    u64 submitResolveScene(Fixture &fixture, ReconstructionPass &reconstruction, const FenceCompletionValue value) {
        auto encoder = makeEncoder(fixture);
        const rhi::ComPtr<rhi::ITextureView> color = reconstruction.sceneTexture().getDefaultView();
        const std::array colors{rhi::RenderPassColorAttachment{.view = color}};
        const rhi::RenderPassDepthStencilAttachment depth{.view = &reconstruction.sceneDepthView()};
        const rhi::RenderPassDesc description{
            .colorAttachments = colors.data(), .colorAttachmentCount = 1u, .depthStencilAttachment = &depth};
        auto *const pass = encoder->beginRenderPass(description);
        PPR_TEST_ASSERT(pass != nullptr);
        pass->end();
        submit(fixture, *encoder);
        return reconstruction.notifySceneSubmitted(value);
    }

    void encodeResolve(
        Fixture &fixture, ReconstructionPass &reconstruction, PostProcessPass &post, const ResolveAttempt &attempt,
        const FenceCompletionValue completed, const u64 serial) {
        auto encoder = makeEncoder(fixture);
        PreRenderContext context{fixture.device(), *encoder, completed, {}};
        PPR_TEST_ASSERT(not reconstruction.prepare(context, serial));
        PPR_TEST_ASSERT(
            not post.prepare(context, reconstruction.resolved(), PostProcessSettings{}, attempt.m_active_elapsed));
        PPR_TEST_ASSERT(not reconstruction.finalize(context));
        submit(fixture, *encoder);
    }

    // ------------------------------------------------------------------
    // forced lighting-status inspection at pass shutdown
    // ------------------------------------------------------------------

    void run_lighting_status_failure(UnitTest::IRun &_, Fixture &fixture) {

        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        bool grid_live = true;
        PPR_DEFER {
            if (grid_live) {
                std::ignore = grid.shutdown();
            }
        };

        GridScene scene;
        GridScene::stageChunk(grid, fixture, scene);

        {
            auto encoder = makeEncoder(fixture);
            PreRenderContext context{fixture.device(), *encoder, kFenceValueNone, {}};
            PPR_TEST_ASSERT(not grid.prepareWorldLighting(context, WorldLightingFrame{}));
            PPR_TEST_ASSERT(not grid.finalizeWorldLighting(context));
            submit(fixture, *encoder);
        }
        grid.notifyWorldLightingSubmitted(1u);

        // A submitted-but-uninspected ticket with a representational overflow
        // in its cascade record: only completion collection or pass shutdown
        // observes it. Shutdown must report it instead of a clean teardown.
        WorldLightingPass *const lighting = grid.activeWorldLightingForTest();
        PPR_TEST_ASSERT(lighting != nullptr);
        {
            auto words = lighting->pendingStatusWordsForTest();
            PPR_TEST_ASSERT(words.size() == kNumericStatusRecords * kNumericStatusWords);
            words[kNumericStageCascade * kNumericStatusWords + 1u] = 5u;
        }

        grid_live = false;
        PPR_TEST_ASSERT(grid.shutdown() == std::errc::result_out_of_range);
    }

    PPR_UNIT_TEST (lighting_status_failure_is_observed_at_pass_shutdown) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);
        run_lighting_status_failure(_, fixture);
    };

    // ------------------------------------------------------------------
    // routine world-staging group
    // ------------------------------------------------------------------

    // One device and one shader session serve four independent world-staging
    // contracts. Each sub-case still creates and tears down its own GridPass, so
    // its staged world, presentation state and shutdown verdict are unchanged;
    // only the repeated device/session initialization is shared. The first pass
    // pays the program compile, and later passes reuse the cached module.
    PPR_UNIT_TEST (world_staging_publish_hold_and_reject_contracts) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);

        run_accepted_scene(_, fixture);
        run_held_publication(_, fixture);
        run_stale_epoch(_, fixture);
        run_lighting_status_failure(_, fixture);
    };

    // ------------------------------------------------------------------
    // accepted resolve commits history/exposure exactly once
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (accepted_resolve_commits_history_and_exposure_exactly_once) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);

        ReconstructionPass reconstruction{};
        PostProcessPass post{};
        PPR_TEST_ASSERT(not reconstruction.initialize(*fixture.m_shaders, std::filesystem::current_path()));
        PPR_TEST_ASSERT(not post.initialize(*fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not post.shutdown());
            PPR_TEST_ASSERT(not reconstruction.shutdown());
        };

        Camera camera{ECameraProjection::orthographic};
        CameraModel model{};
        model.m_camera_mode = ECameraProjection::orthographic;
        model.m_ortho_scale = 2048.0f;
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{int2{0, 0}, int2{1280, 720}}, ViewportLayout{}});
        const auto grid_expected = makePresentationGrid(int2{1280, 720}, 1u);
        PPR_TEST_ASSERT(grid_expected.has_value());

        ResolveAttempt attempt{};
        attempt.m_snapshot = camera.getSnapshot();
        attempt.m_grid = *grid_expected;
        attempt.m_active_elapsed = std::chrono::milliseconds{250};

        // Accepted B 1: history role/phase/world and exposure baseline commit.
        PPR_TEST_ASSERT(not reconstruction.beginFrame(
            fixture.device(), attempt.m_snapshot, attempt.m_grid, attempt.m_world, 1u, kFenceValueNone));
        PPR_TEST_ASSERT(
            not post.beginFrame(fixture.device(), attempt.m_grid.m_resolved, attempt.m_world, kFenceValueNone, {}));
        const u64 first_serial = submitResolveScene(fixture, reconstruction, 9u);
        encodeResolve(fixture, reconstruction, post, attempt, 9u, first_serial);
        reconstruction.notifySubmitted(10u, first_serial);
        post.notifySubmitted(10u, {});
        PPR_TEST_ASSERT(reconstruction.historyEstablishedForTest());
        const u32 cycle_one = reconstruction.committedSamplingState().m_cycle;
        PPR_TEST_ASSERT(cycle_one == 1u);
        // The probe pilot's key follows the committed state. The first accepted
        // frame only established history, so it did not reconstruct from one and the
        // display readers must stay deterministic.
        PPR_TEST_ASSERT(not reconstruction.committedSamplingState().m_history_usable);
        PPR_TEST_ASSERT(
            GridPass::packSamplingKey(
                reconstruction.committedSamplingState().m_phase,
                reconstruction.committedSamplingState().m_history_usable,
                reconstruction.committedSamplingState().m_cycle) == 0u);
        const u32 phase_one = reconstruction.acceptedPhaseForTest();
        const u32 index_one = reconstruction.historyIndexForTest();
        PPR_TEST_ASSERT(reconstruction.historyWorldForTest() == attempt.m_world);
        PPR_TEST_ASSERT(reconstruction.historyUseForTest() == 10u);
        const auto exposure_one = post.exposureRoleForTest();
        PPR_TEST_ASSERT(exposure_one.m_valid and exposure_one.m_world == attempt.m_world);
        PPR_TEST_ASSERT(exposure_one.m_active_baseline == attempt.m_active_elapsed);

        // Rejected B: its prepare is encoded but never accepted. Nothing moves.
        PPR_TEST_ASSERT(not reconstruction.beginFrame(
            fixture.device(), attempt.m_snapshot, attempt.m_grid, attempt.m_world, 1u, 10u));
        PPR_TEST_ASSERT(not post.beginFrame(fixture.device(), attempt.m_grid.m_resolved, attempt.m_world, 10u, {}));
        const u64 rejected_serial = submitResolveScene(fixture, reconstruction, 11u);
        {
            auto encoder = makeEncoder(fixture);
            PreRenderContext context{fixture.device(), *encoder, 11u, {}};
            PPR_TEST_ASSERT(not reconstruction.prepare(context, rejected_serial));
            PPR_TEST_ASSERT(not post.prepare(
                context, reconstruction.resolved(), PostProcessSettings{}, std::chrono::milliseconds{999}));
        }
        reconstruction.discardUnsubmitted(rejected_serial);
        post.discardUnsubmitted();
        PPR_TEST_ASSERT(reconstruction.acceptedPhaseForTest() == phase_one);
        // A rejected attempt commits neither the phase nor the history flag, so the
        // key a discard leaves behind is the same deterministic word.
        PPR_TEST_ASSERT(
            GridPass::packSamplingKey(
                reconstruction.committedSamplingState().m_phase,
                reconstruction.committedSamplingState().m_history_usable,
                reconstruction.committedSamplingState().m_cycle) == 0u);
        // A rejected attempt does not advance the accepted-cycle counter either, so
        // the temporal sequence cannot drift on discarded work.
        PPR_TEST_ASSERT(reconstruction.committedSamplingState().m_cycle == cycle_one);
        PPR_TEST_ASSERT(reconstruction.historyIndexForTest() == index_one);
        PPR_TEST_ASSERT(reconstruction.historyUseForTest() == 10u);
        const auto exposure_rejected = post.exposureRoleForTest();
        PPR_TEST_ASSERT(exposure_rejected.m_slot == exposure_one.m_slot);
        PPR_TEST_ASSERT(exposure_rejected.m_active_baseline == exposure_one.m_active_baseline);
        PPR_TEST_ASSERT(exposure_rejected.m_world == exposure_one.m_world);

        // Accepted B 2: history and exposure advance exactly one step.
        attempt.m_active_elapsed = std::chrono::milliseconds{500};
        PPR_TEST_ASSERT(not reconstruction.beginFrame(
            fixture.device(), attempt.m_snapshot, attempt.m_grid, attempt.m_world, 1u, 11u));
        PPR_TEST_ASSERT(not post.beginFrame(fixture.device(), attempt.m_grid.m_resolved, attempt.m_world, 11u, {}));
        const u64 second_serial = submitResolveScene(fixture, reconstruction, 12u);
        encodeResolve(fixture, reconstruction, post, attempt, 12u, second_serial);
        reconstruction.notifySubmitted(13u, second_serial);
        post.notifySubmitted(13u, {});
        PPR_TEST_ASSERT(reconstruction.acceptedPhaseForTest() == (phase_one + 1u) % ReconstructionPass::kPhaseCount);
        // The second accepted frame really used history, so its key carries the
        // committed phase and the history bit: the 4x path the readers stratify on.
        const auto sampling_two = reconstruction.committedSamplingState();
        PPR_TEST_ASSERT(sampling_two.m_history_usable);
        PPR_TEST_ASSERT(sampling_two.m_phase == 1u);
        PPR_TEST_ASSERT(sampling_two.m_cycle == 2u);
        PPR_TEST_ASSERT(
            GridPass::packSamplingKey(sampling_two.m_phase, sampling_two.m_history_usable, sampling_two.m_cycle) ==
            ((2u << 8u) | 5u));
        PPR_TEST_ASSERT(reconstruction.historyIndexForTest() != index_one);
        PPR_TEST_ASSERT(reconstruction.historyUseForTest() == 13u);
        const auto exposure_two = post.exposureRoleForTest();
        PPR_TEST_ASSERT(exposure_two.m_active_baseline == std::chrono::milliseconds{500});
        PPR_TEST_ASSERT(exposure_two.m_world == attempt.m_world);
    };

    PPR_UNIT_TEST (editor_publishes_colony_slab_install_and_native_edit, UnitTest::fork) {
        // The editor's HRC projector has the same fixed domain as a rendered
        // colony. An authoring-size grid would exercise the no-CH fallback.
        constexpr u32 edge = WorldLightingPass::kWorldEdge;
        colony::test_fixture::AuthoredFixture authored{false, edge};
        constexpr u64 generation = 9u;
        constexpr u64 job = 1u;
        constexpr sim::GlobalCellPos first{20u, 20u};
        constexpr u32 word = first.m_y * edge + first.m_x;
        constexpr u32 block = (edge + kSlabBlockEdge) / kSlabBlockEdge + 1u;

        auto prepared = authored.prepare(11u, generation);
        PPR_TEST_ASSERT(prepared.has_value());
        auto &world = *prepared;

        const auto *const basalt = world.catalog().findMaterial("basalt");
        PPR_TEST_ASSERT(basalt != nullptr);
        const auto *const water = world.catalog().findMaterial("water");
        PPR_TEST_ASSERT(water != nullptr);
        const auto liquid_word = lighting::packCell(water->m_numeric_id, 300.0);
        PPR_TEST_ASSERT(liquid_word.has_value());
        const auto packed = lighting::packCell(basalt->m_numeric_id, 300.0);
        PPR_TEST_ASSERT(packed.has_value());
        const u32 static_word = *packed;

        world.grid() = sim::ChunkGrid{edge};
        PPR_TEST_ASSERT(not world.grid().setCell(first, {basalt->m_numeric_id, 300.0f}));
        PPR_TEST_ASSERT(not world.grid().setCell({first.m_x + 1u, first.m_y}, {basalt->m_numeric_id, 300.0f}));

        colony::ColonyDriver driver;
        PPR_TEST_ASSERT(not driver.initPrepared(
            {.m_seed = 11u, .m_world_generation = generation, .m_world_edge = edge}, std::move(world)));
        PPR_DEFER {
            std::ignore = driver.shutdown();
        };
        driver.setPaused(true);

        auto install = colony::captureWorldPresentation(driver);
        PPR_TEST_ASSERT(install and install->m_slab and install->m_slab->m_initial);
        PPR_TEST_ASSERT(install->m_tiles.empty() and install->m_uploads.empty());
        const u32 first_test_image = safe_narrowing(install->m_terrain_images.size());
        const auto image_at = [](const u8 value) {
            return makeConstantRgbaMipFixture(
                4u, 4u, {std::byte{value}, std::byte{0}, std::byte{0}, std::byte{255}}, 3u);
        };
        const std::array old_images{image_at(40u), image_at(80u)};
        const auto append_images = [&](GridStagedFrame &stage) {
            PPR_TEST_ASSERT(stage.m_terrain_images.size() == first_test_image);
            for (const auto &image: old_images) {
                stage.m_terrain_images.push_back(image);
            }
        };
        append_images(*install);

        const auto &initial = install->m_slab->m_edits;
        PPR_TEST_ASSERT(initial.m_static_words.size() == edge * edge);
        PPR_TEST_ASSERT(
            initial.m_static_words[word] == static_word and initial.m_static_words[word + 1u] == static_word);
        const auto live = std::ranges::find(initial.m_blocks, block, &SlabBlockUpload::m_block_id);
        PPR_TEST_ASSERT(live != initial.m_blocks.end() and live->m_records.size() == 6u);
        SlabGroupCounts counts{};
        for (const u32 group: {1u, 2u, 3u, 4u, 8u, 12u}) {
            counts[group] = 1u;
        }

        PPR_TEST_ASSERT(live->m_group_counts == counts);

        SettlementEditorApp app{std::span<const char *const>{}, true};
        PPR_TEST_ASSERT(not app.boot());
        PPR_DEFER {
            std::ignore = app.teardown();
        };
        const GridWorldIdentity identity{job, generation, install->m_content_fingerprint};
        app.enableGridObservations(true);
        app.enableFrameWorkObservations(true);
        auto windows = app.getServices().get<IWindowService>();
        auto window = windows->getMainWindow();
        resizeEditorWindow(*windows, *window, int2{1921, 1081});

        auto camera = std::make_unique<FreeCameraController>();
        auto *const dolly = camera.get();
        dolly->lookAt(float3{20.0f, 20.0f, -8.0f}, float3{20.0f, 20.0f, 0.0f}, math::axis_y, true);
        PPR_TEST_ASSERT(not app.replaceMainCameraController(std::move(camera), ECameraProjection::perspective));

        u64 sequence = 0u;
        const auto submit_world = [&](const EGridWorldCommand kind, const GridWorldIdentity &world_id) {
            auto command = std::make_shared<GridWorldCommand>();
            command->m_kind = kind;
            command->m_sequence = ++sequence;
            command->m_job_id = world_id.m_job_id;
            command->m_world_generation = world_id.m_world_generation;
            command->m_content_fingerprint = world_id.m_content_fingerprint;
            if (kind == EGridWorldCommand::begin) {
                command->m_stage = colony::makeWorldCandidateHeader(*install, world_id);
                command->m_stage.m_ack_seed = world_id.m_world_generation;
                command->m_final_batch = true;
            }

            app.m_last_world_result.reset();
            PPR_TEST_ASSERT(not app.submitGridWorld(std::move(command)));
            app.awaitResult([&] { return app.m_last_world_result.has_value(); });
            PPR_TEST_ASSERT(app.m_last_world_result and not app.m_last_world_result->m_error);
            return *app.m_last_world_result;
        };

        PPR_TEST_ASSERT(submit_world(EGridWorldCommand::begin, identity).m_applied);
        bool ready = false;
        for (u32 attempt = 0u; attempt < 64u and not ready; ++attempt) {
            ready = submit_world(EGridWorldCommand::advance, identity).m_ready;
        }

        PPR_TEST_ASSERT(ready and submit_world(EGridWorldCommand::activate, identity).m_applied);
        const auto initial_boundary = driver.presentationBoundary();
        PPR_TEST_ASSERT(initial_boundary.has_value());
        PPR_TEST_ASSERT(not app.lane().bindWorldBoundary(*initial_boundary));

        auto rhi = app.getServices().get<IRhiService>();
        auto &device = rhi->getDevice();
        GridParticleMetadataRow row{};
        row.m_id_low = 1u;
        row.m_source_row = 0u;
        row.m_material_temperature = *liquid_word;
        row.m_radius = 0.25f;
        row.m_physical_fill_bits = std::bit_cast<u32>(0.25f);
        const double cell = install->m_cell_size_m == 1.0f ? 1.0 : 1.0 / 3.0;
        const auto metadata = prepareGridParticleMetadata(device, {&row, 1u}, 1u, cell, 1u);
        PPR_TEST_ASSERT(metadata.has_value());

        std::array<float, 18u> hot{};
        hot[0u] = 3.0f + static_cast<float>(first.m_x) + 2.5f;
        hot[1u] = 3.0f + static_cast<float>(first.m_y) + 2.5f;
        hot[15u] = 1.0f;
        std::array<float, 7u> cold{};
        cold[1u] = std::numbers::pi_v<float> / 16.0f;
        auto live_epoch = std::make_shared<std::atomic<u64>>(1u);
        GridParticleGpuView particle{
            .m_numerical = makeLightingTestBuffer(device, sizeof(hot), kGridParticleNumericalStride, hot.data()),
            .m_readonly = makeLightingTestBuffer(device, sizeof(cold), kGridParticleReadonlyStride, cold.data()),
            .m_metadata = *metadata,
            .m_live_epoch = live_epoch,
            .m_world = identity,
            .m_device_epoch = 1u,
            .m_publication = 1u,
            .m_terrain_revision = 1u,
        };
        app.onRenderOwner([&] {
            app.getGridPass().setParticleSurfaceHeadroomForTest(256ull * 1024ull * 1024ull);
            return std::error_code{};
        });

        app.onRenderOwner([&] {
            const auto before_allocations = mem::GPA::allocationCount();
            const Array<u32> allocation(1u);
            PPR_TEST_ASSERT(allocation.size() == 1u and mem::GPA::allocationCount() == before_allocations + 1u);

            const auto before = rhi::frameGpuActivity();
            rhi::BufferDesc description{};
            description.size = sizeof(u32);
            description.usage = rhi::BufferUsage::ShaderResource;
            rhi::ComPtr<rhi::IBuffer> buffer{};
            PPR_TEST_ASSERT(not make_error_code(
                rhi::countFrameResource(device.createBuffer(description, nullptr, buffer.writeRef()))));

            rhi::ComPtr<rhi::ICommandQueue> queue{};
            rhi::ComPtr<rhi::ICommandEncoder> encoder{};
            PPR_TEST_ASSERT(not make_error_code(device.getQueue(rhi::QueueType::Graphics, queue.writeRef())));
            PPR_TEST_ASSERT(
                not make_error_code(rhi::countFrameCommandEncoder(queue->createCommandEncoder(encoder.writeRef()))));
            PPR_TEST_ASSERT(not app.getRenderer().waitOnHost());

            const auto after = rhi::frameGpuActivity();
            PPR_TEST_ASSERT(after.m_resource_creations == before.m_resource_creations + 1u);
            PPR_TEST_ASSERT(after.m_command_encoder_creations == before.m_command_encoder_creations + 1u);
            PPR_TEST_ASSERT(after.m_completion_waits == before.m_completion_waits + 1u);
            return std::error_code{};
        });

        enum class FrameGoal {
            observe_attempt,
            publish_live_scene
        };
        const auto draw_frame = [&](const auto &produce, const bool wait_for_gpu, const std::error_code expected,
                                    const FrameGoal goal = FrameGoal::observe_attempt) {
            constexpr u32 max_attempts = 4u;
            for (u32 attempt = 1u;; ++attempt) {
                app.m_last_result.reset();
                PPR_TEST_ASSERT(not app.serviceControls_());
                PPR_TEST_ASSERT(not windows->pollEvents());
                const auto before_copies = colony::copiedSimulationCells();

                PPR_TEST_ASSERT(not app.tick(std::chrono::milliseconds{16}));
                auto stage = produce();
                const bool carries_live_staging = liveInput(stage.m_offer) != nullptr;
                app.submitGridStage(std::move(stage));
                PPR_TEST_ASSERT(not app.draw());
                PPR_TEST_ASSERT(colony::copiedSimulationCells() == before_copies);

                app.awaitResult([&] { return app.m_last_result.has_value(); }, expected);
                auto result = std::move(*app.m_last_result);
                PPR_TEST_ASSERT(result.m_error == expected);
                if (not carries_live_staging) {
                    PPR_TEST_ASSERT(result.gridAckChunkIds().empty() and result.gridAckRevisions().empty());
                } else if (result.m_grid_staging_applied) {
                    PPR_TEST_ASSERT(result.m_receipt.id().m_generation != 0u);
                }

                // Retry only before any submission was accepted. In particular,
                // an accepted A followed by B's capacity rejection is an outcome.
                const bool unsubmitted = not result.m_error and
                                         not result.m_submit_possibly_executed and
                                         result.m_submit_value == kFenceValueNone and
                                         not result.m_presented;
                const auto reason = result.m_drop_reason;
                const bool refresh_request = result.m_dropped and (reason == ERenderFrameDrop::client_capacity or
                                                                      reason == ERenderFrameDrop::queue_full or
                                                                      reason == ERenderFrameDrop::obsolete_surface);
                const bool retire_capacity = wait_for_gpu and
                                             result.m_dropped and
                                             reason == ERenderFrameDrop::stage_capacity;
                const bool publication_pending = goal == FrameGoal::publish_live_scene and
                                                 reason == ERenderFrameDrop::none and
                                                 result.m_scene_source == EFrameSceneSource::live_ab and
                                                 not result.m_stages[kRenderStageScene].m_error and
                                                 not result.m_grid_stage_applied;
                const bool retry = unsubmitted and (refresh_request or retire_capacity or publication_pending);

                // Release the receipt before recapturing a stage in a fresh slot.
                result.m_receipt = {};
                if (retry) {
                    _.log(
                        std::format(
                            "Settlement frame {} deferred: attempt={} drop_reason={} publication_pending={}",
                            result.m_frame_id, attempt, static_cast<u32>(reason), publication_pending));
                    PPR_TEST_ASSERT(attempt < max_attempts);
                    if (retire_capacity or (wait_for_gpu and publication_pending)) {
                        app.onRenderOwner([&] {
                            auto &renderer = app.getRenderer();
                            PPR_RETURN_ERROR_ON_FAIL(Settlement, renderer.waitOnHost());
                            return renderer.retireCompletedFrames();
                        });
                    }

                    continue;
                }

                // Readbacks and the next test request start after this frame's work completes.
                if (wait_for_gpu) {
                    app.onRenderOwner([&] { return app.getRenderer().waitOnHost(); });
                }

                return result;
            }
        };
        const auto draw = [&](const GridStagedFrame &stage, const bool wait_for_gpu = true,
                              const std::error_code expected = {}, const FrameGoal goal = FrameGoal::observe_attempt) {
            return draw_frame([&] { return stage; }, wait_for_gpu, expected, goal);
        };

        colony::SimFramePacket staging_scratch{};
        const auto stage_packet = [&](const u64 frame) {
            GridStagedFrame stage{};
            colony::provisionLiveGridStage(
                driver, false, colony::ETerrainPresentation::slab, 0u, staging_scratch, stage);

            const auto before_copies = colony::copiedSimulationCells();
            const auto capture = colony::captureLiveGridStage(
                frame, driver, false, colony::ETerrainPresentation::slab, std::span<const GridParticleBatch>{},
                staging_scratch, stage);
            PPR_TEST_ASSERT(not capture);
            PPR_TEST_ASSERT(colony::copiedSimulationCells() == before_copies);
            PPR_TEST_ASSERT(stage.m_tiles.empty() and stage.uploads().empty());

            append_images(stage);
            stage.m_gpu_particles = particle;
            stage.m_particle_presentation = EParticlePresentation::current;
            return stage;
        };

        const auto report_work = [&](const char *const scenario, const RenderFrameResult &result) {
            PPR_TEST_ASSERT(result.m_execution_work.has_value());
            const auto &work = *result.m_execution_work;
            const auto report = [&](const char *const phase, const FrameWorkCounts &counts) {
                _.log(
                    std::format(
                        "{} {}: GPA={} instrumented RHI resources={} encoders={} waits={}", scenario, phase,
                        counts.m_gpa_allocations, counts.m_rhi_resources, counts.m_command_encoders,
                        counts.m_completion_waits));
            };

            report("client", work.m_client);
            report("provision", work.m_provision);
            report("encode", work.m_encode);
            report("total", work.total());
        };
        const auto assert_warmed = [&](const char *const scenario, const RenderFrameResult &result,
                                       const EFrameSceneSource source) {
            PPR_TEST_ASSERT(result.m_scene_source == source and result.m_presented and result.m_execution_work);
            report_work(scenario, result);

            const auto &work = *result.m_execution_work;
            const auto total = work.total();
            const auto encoders = source == EFrameSceneSource::retained_c ? 1u : kRenderStageCount;
            const auto submissions = std::ranges::count_if(
                result.m_stages, [](const auto &stage) { return stage.m_settlement == FrameSettlement::kSubmitted; });

            // Fixture assembly (fresh capture storage and image copies) is
            // included in client GPA. The warmed GPA budget is for the owner.
            PPR_TEST_ASSERT(work.m_provision.m_gpa_allocations == 0u and work.m_encode.m_gpa_allocations == 0u);
            PPR_TEST_ASSERT(total.m_rhi_resources == 0u and total.m_completion_waits == 0u);
            PPR_TEST_ASSERT(work.m_provision.m_command_encoders == encoders and total.m_command_encoders == encoders);
            PPR_TEST_ASSERT(submissions == static_cast<std::ptrdiff_t>(encoders));
        };

        for (u64 warm = 1u; warm <= kFrameRingSlots; ++warm) {
            const auto warmed = draw_frame([&] { return stage_packet(warm); }, true, {}, FrameGoal::publish_live_scene);
            PPR_TEST_ASSERT(warmed.m_presented and warmed.m_scene_source == EFrameSceneSource::live_ab);
        }

        const auto original = draw_frame(
            [&] { return stage_packet(kFrameRingSlots + 1u); }, true, {}, FrameGoal::publish_live_scene);
        assert_warmed("warmed live", original, EFrameSceneSource::live_ab);
        PPR_TEST_ASSERT(original.m_grid_observations and original.m_grid_observations->m_retained_atlases == 1u);
        PPR_TEST_ASSERT(original.m_execution_work->m_client.m_gpa_allocations != 0u);
        PPR_TEST_ASSERT(original.m_presented and original.m_world_boundary == initial_boundary);
        const auto published = app.getGridPass().releasedSceneStamp();
        PPR_TEST_ASSERT(published and published->m_content == initial_boundary);
        PPR_TEST_ASSERT(original.m_presented_particles and original.m_presented_lighting_matches_request);
        PPR_TEST_ASSERT(original.m_stages[kRenderStageScene].m_settlement == FrameSettlement::kSubmitted);
        const u64 packs = app.getGridPass().particlePackEncodesForTest();
        PPR_TEST_ASSERT(packs > 0u);

        const WorldUpdateTicket writer{*initial_boundary, initial_boundary->m_released_sequence + 1u};
        PPR_TEST_ASSERT(not app.lane().sealWorldBoundary(writer));
        PPR_TEST_ASSERT(app.lane().releasedRedrawPermit(writer).has_value());
        live_epoch->store(2u, std::memory_order_release);
        const auto sealed_stage = [&] { return GridStagedFrame{.m_offer = app.sealedWorldOffer(writer)}; };

        const u64 holds = app.getGridPass().particleHoldAttemptsForTest();
        // Pan without a camera cut or a change in the Gaussian guard size.
        // The next unchanged tick must have exactly the same logical view.
        dolly->setPositionInertia(1.0e6f);
        dolly->lookAt(float3{21.0f, 20.0f, -8.0f}, float3{21.0f, 20.0f, 0.0f}, math::axis_y);
        const auto moved = draw(sealed_stage());
        PPR_TEST_ASSERT(moved.m_scene_source == EFrameSceneSource::released_ab and moved.m_presented);
        PPR_TEST_ASSERT(moved.m_surface_handle == original.m_surface_handle);
        PPR_TEST_ASSERT(moved.m_surface_generation == original.m_surface_generation);
        PPR_TEST_ASSERT(moved.m_world_boundary == initial_boundary and moved.m_presented_reconstruction);
        PPR_TEST_ASSERT(
            original.m_presented_reconstruction and
            moved.m_presented_reconstruction->m_grid == original.m_presented_reconstruction->m_grid);
        PPR_TEST_ASSERT(moved.m_presented_camera_revision != original.m_presented_camera_revision);
        PPR_TEST_ASSERT(moved.m_presented_camera_cut == original.m_presented_camera_cut);
        PPR_TEST_ASSERT(moved.m_presented_particles == original.m_presented_particles);
        PPR_TEST_ASSERT(
            moved.m_presented_reconstruction->m_presentation_serial >
            original.m_presented_reconstruction->m_presentation_serial);
        PPR_TEST_ASSERT(not moved.m_presented_reconstruction->m_reset);
        PPR_TEST_ASSERT(not moved.m_grid_staging_applied and not moved.m_grid_stage_applied);
        PPR_TEST_ASSERT(moved.m_grid_slab_revision == 0u and not moved.m_particle_census);
        PPR_TEST_ASSERT(app.getGridPass().particlePackEncodesForTest() == packs);
        PPR_TEST_ASSERT(app.getGridPass().particleHoldAttemptsForTest() == holds);
        PPR_TEST_ASSERT(app.getGridPass().releasedSceneStamp() == published);
        PPR_TEST_ASSERT(moved.m_slab_attempt and moved.m_slab_attempt->m_work.m_content_upload_bytes == 0u);
        PPR_TEST_ASSERT(app.lane().releasedRedrawPermit(writer).has_value());

        app.onRenderOwner([&] {
            auto &renderer = app.getRenderer();
            PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
            const auto &picture_grid = moved.m_presented_reconstruction->m_grid;
            // Use an older observed frontier for the A/B capacity check:
            // every slot was used during warm-up, and none is writable there.
            constexpr auto withheld = kFenceValueNone;
            PPR_TEST_ASSERT(
                app.getReconstructionPassForTest().provisionFrame(device, picture_grid, withheld, false) ==
                std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(
                app.getPostProcessPassForTest().provisionFrame(device, picture_grid.m_resolved, withheld, {}) ==
                std::errc::device_or_resource_busy);
            app.setABProvisionFrontierForTest(withheld);
            renderer.setTestHoldSweep(true);
            return std::error_code{};
        });
        const auto unchanged = draw(sealed_stage(), false);
        PPR_TEST_ASSERT(unchanged.m_scene_source == EFrameSceneSource::retained_c and unchanged.m_presented);
        PPR_TEST_ASSERT(stageValue(unchanged, kRenderStageScene) == kFenceValueNone);
        PPR_TEST_ASSERT(stageValue(unchanged, kRenderStageResolve) == kFenceValueNone);
        PPR_TEST_ASSERT(unchanged.m_presented_picture_generation == stageValue(moved, kRenderStageResolve));
        PPR_TEST_ASSERT(unchanged.m_presented_reconstruction and original.m_presented_reconstruction);
        PPR_TEST_ASSERT(
            unchanged.m_presented_reconstruction->m_presentation_serial ==
            moved.m_presented_reconstruction->m_presentation_serial);
        PPR_TEST_ASSERT(not unchanged.m_slab_attempt and not unchanged.m_grid_staging_applied);
        PPR_TEST_ASSERT(moved.m_grid_observations and unchanged.m_grid_observations);
        PPR_TEST_ASSERT(unchanged.m_grid_observations->m_draw_commands == moved.m_grid_observations->m_draw_commands);
        assert_warmed("warmed released", moved, EFrameSceneSource::released_ab);
        assert_warmed("warmed retained", unchanged, EFrameSceneSource::retained_c);

        const auto delayed = draw(sealed_stage(), false);
        assert_warmed("delayed reader", delayed, EFrameSceneSource::retained_c);
        PPR_TEST_ASSERT(delayed.m_presented_picture_generation == unchanged.m_presented_picture_generation);
        PPR_TEST_ASSERT(stageValue(delayed, kRenderStageScene) == kFenceValueNone);
        PPR_TEST_ASSERT(stageValue(delayed, kRenderStageResolve) == kFenceValueNone);
        app.onRenderOwner([&] {
            auto &renderer = app.getRenderer();
            PPR_TEST_ASSERT(renderer.retirementFrontier() < stageValue(unchanged, kRenderStagePresent));
            PPR_TEST_ASSERT(renderer.outstandingFrameCount() == 2u);
            app.setABProvisionFrontierForTest(std::nullopt);
            renderer.setTestHoldSweep(false);

            PPR_TEST_ASSERT(not renderer.waitOnHost());
            return renderer.retireCompletedFrames();
        });

        const auto loading = draw(
            GridStagedFrame{
                .m_offer = NoWorldScreen{ENoWorldReason::loading},
                .m_ack_seed = generation,
                .m_ack_chunk_ids = {1u},
                .m_ack_revisions = {2u}});
        PPR_TEST_ASSERT(not loading.m_scene_source and loading.m_presented);
        PPR_TEST_ASSERT(not loading.m_world_boundary and not loading.m_presented_reconstruction);
        PPR_TEST_ASSERT(loading.gridAckChunkIds().empty() and loading.m_grid_ack_seed == 0u);
        PPR_TEST_ASSERT(stageValue(loading, kRenderStageScene) == kFenceValueNone);
        PPR_TEST_ASSERT(not loading.m_grid_observations);
        const auto last_world_observation = app.renderDiagnostics().m_grid_observations;
        PPR_TEST_ASSERT(last_world_observation and delayed.m_grid_observations);
        PPR_TEST_ASSERT(last_world_observation->m_draw_commands == delayed.m_grid_observations->m_draw_commands);

        resizeEditorWindow(*windows, *window, int2{640, 481});
        app.onRenderOwner([&] {
            app.getGridPass().setParticleTargetAllocationFailureForTest(
                9u, rhi::make_error_code(rhi::errc::out_of_memory));
            return std::error_code{};
        });
        app.setLightingInspectionSettings({}, 12, install->m_cell_size_m);
        const auto resized = draw(sealed_stage());
        PPR_TEST_ASSERT(resized.m_scene_source == EFrameSceneSource::released_ab and resized.m_presented);
        PPR_TEST_ASSERT(resized.m_world_boundary == initial_boundary and resized.m_presented_reconstruction);
        const auto extent = resized.m_presented_reconstruction->m_grid.m_resolved;
        PPR_TEST_ASSERT(extent.x == 214 and extent.y == 161);
        PPR_TEST_ASSERT(resized.m_presented_reconstruction->m_reset);
        PPR_TEST_ASSERT(not resized.m_presented_particles and not resized.m_presented_lighting_matches_request);
        PPR_TEST_ASSERT(
            app.getGridPass().particleSurfaceUnavailable() == EParticleSurfaceUnavailable::allocation_failed);
        PPR_TEST_ASSERT(not resized.m_grid_stage_applied and resized.m_grid_slab_revision == 0u);
        PPR_TEST_ASSERT(resized.gridAckChunkIds().empty() and resized.gridAckRevisions().empty());
        PPR_TEST_ASSERT(not resized.m_particle_census);
        PPR_TEST_ASSERT(app.getGridPass().particlePackEncodesForTest() == packs);
        PPR_TEST_ASSERT(app.lane().releasedRedrawPermit(writer).has_value());

        const auto still_pending = draw(sealed_stage());
        PPR_TEST_ASSERT(still_pending.m_scene_source == EFrameSceneSource::released_ab and still_pending.m_presented);
        PPR_TEST_ASSERT(not still_pending.m_presented_lighting_matches_request);

        // B was redrawn with the released lighting (L0) while L1 was
        // requested. Reversing the request to L0 can present that same B.
        app.setLightingInspectionSettings({}, -1, install->m_cell_size_m);
        const auto reversed = draw(sealed_stage());
        PPR_TEST_ASSERT(reversed.m_presented and reversed.m_scene_source == EFrameSceneSource::retained_c);
        PPR_TEST_ASSERT(reversed.m_presented_picture_generation == still_pending.m_presented_picture_generation);
        PPR_TEST_ASSERT(reversed.m_presented_lighting_matches_request);

        app.setLightingInspectionSettings({}, 12, install->m_cell_size_m);
        const auto unavailable = draw(
            GridStagedFrame{.m_offer = WorldOffer{writer.m_source.scope(), PictureReadOnly{}}});
        PPR_TEST_ASSERT(unavailable.m_dropped and not unavailable.m_presented and not unavailable.m_scene_source);

        auto &grid = app.getGridPass();
        app.onRenderOwner([&] {
            // The one-shot OOM remains latched at the resized extent until
            // headroom grows. Recover before checking a complete B publication.
            grid.setParticleSurfaceHeadroomForTest(512ull * 1024ull * 1024ull);
            return std::error_code{};
        });

        PPR_TEST_ASSERT(grid.slabRevision() == install->m_slab->m_revision and grid.slabEditCountForTest() == 0u);
        const auto *const lighting = grid.activeWorldLightingForTest();
        PPR_TEST_ASSERT(lighting != nullptr and lighting->hasPublishedCells());
        const auto lighting_inputs = grid.lightingInputs();
        PPR_TEST_ASSERT(lighting_inputs and grid.slabInstancesForTest());
        std::array<u32, 2u> uploaded_words{};
        Array<SlabInstance> records(live->m_records.size());
        constexpr u64 offset = static_cast<u64>(block) * kSlabBlockCapacity * sizeof(SlabInstance);
        const auto read = [&] {
            app.onRenderOwner([&] {
                const auto words = make_error_code(device.readBuffer(
                    lighting_inputs->m_terrain.get(), word * sizeof(u32), sizeof(uploaded_words),
                    uploaded_words.data()));
                return words ? words
                             : make_error_code(device.readBuffer(
                                   grid.slabInstancesForTest(), offset, records.size() * sizeof(SlabInstance),
                                   records.data()));
            });
        };

        read();
        PPR_TEST_ASSERT(uploaded_words == std::array<u32, 2u>{static_word, static_word});
        PPR_TEST_ASSERT(records == live->m_records);

        PPR_TEST_ASSERT(not driver.requestDig(first, 2u, 1u));
        PPR_TEST_ASSERT(not driver.update(TimeSpan{}));
        PPR_TEST_ASSERT(not app.lane().releaseWorldBoundary(writer));
        PPR_TEST_ASSERT(not app.lane().releasedRedrawPermit(writer).has_value());

        auto held = stage_packet(2u);
        held.m_gpu_particles.reset();
        held.m_particle_presentation = EParticlePresentation::held;
        const auto fallback = draw(std::move(held));
        PPR_TEST_ASSERT(fallback.m_presented and fallback.m_scene_source == EFrameSceneSource::released_ab);
        PPR_TEST_ASSERT(fallback.m_world_boundary == initial_boundary and not fallback.m_grid_stage_applied);
        PPR_TEST_ASSERT(not fallback.m_presented_lighting_matches_request);

        // A seed-labelled offer without a view would reuse the pass's revoked
        // particle publication. Select the released scene before staging it.
        auto no_view = stage_packet(2u);
        no_view.m_gpu_particles.reset();
        no_view.m_particle_presentation = EParticlePresentation::seeds;
        const auto no_view_fallback = draw(std::move(no_view));
        PPR_TEST_ASSERT(
            no_view_fallback.m_presented and no_view_fallback.m_scene_source == EFrameSceneSource::released_ab);
        PPR_TEST_ASSERT(not no_view_fallback.m_grid_staging_applied and grid.releasedSceneStamp() == published);

        particle.m_device_epoch = 2u;
        particle.m_publication = 2u;
        particle.m_terrain_revision = 2u;

        auto retain_old_terrain = stage_packet(2u);
        retain_old_terrain.m_retain_content = true;
        const auto boundary_fallback = draw(std::move(retain_old_terrain));
        PPR_TEST_ASSERT(
            boundary_fallback.m_presented and boundary_fallback.m_scene_source == EFrameSceneSource::released_ab);
        PPR_TEST_ASSERT(
            boundary_fallback.m_world_boundary == initial_boundary and grid.releasedSceneStamp() == published);

        auto edit = stage_packet(2u);
        PPR_TEST_ASSERT(edit.m_has_slab_delta and not edit.m_slab_delta.m_initial);
        const auto *const offer = liveInput(edit.m_offer);
        PPR_TEST_ASSERT(offer and edit.m_slab_delta.m_ticket == offer->m_boundary.m_released_sequence);

        const auto &delta = edit.m_slab_delta.m_edits;
        PPR_TEST_ASSERT(delta.m_static_ranges.size() == 1u);
        PPR_TEST_ASSERT(
            delta.m_static_ranges.front().m_first_word == word and delta.m_static_ranges.front().m_count == 2u);
        PPR_TEST_ASSERT(delta.m_static_words == Array<u32>{0u, 0u});
        PPR_TEST_ASSERT(delta.m_blocks.size() == 1u and delta.m_blocks.front().m_block_id == block);
        PPR_TEST_ASSERT(delta.m_blocks.front().m_records.empty());

        const auto visual = std::ranges::find(
            edit.m_terrain_visuals, basalt->m_numeric_id, &GridTerrainVisual::m_material_id);
        PPR_TEST_ASSERT(visual != edit.m_terrain_visuals.end());
        const auto old_color = visual->m_color_rgba;
        const auto new_color = old_color ^ 0xff00'0000u;
        visual->m_color_rgba = new_color;
        edit.m_terrain_images[first_test_image] = image_at(120u);
        edit.m_terrain_images[first_test_image + 1u] = image_at(160u);

        const auto read_palette_color = [&] {
            GridTerrainVisual entry{};
            app.onRenderOwner([&] {
                return make_error_code(device.readBuffer(
                    grid.terrainPaletteForTest(), basalt->m_numeric_id * sizeof(entry), sizeof(entry), &entry));
            });
            return entry.m_color_rgba;
        };

        // The editor moves each live offer into a request slot that RenderLane
        // claims before staging the borrowed delta. The live budget uploads one
        // image at a time; the active palette stays unchanged during that work.
        const auto partial = draw(edit);
        PPR_TEST_ASSERT(partial.m_grid_staging_applied);
        PPR_TEST_ASSERT(not partial.m_presented and not partial.m_grid_stage_applied);
        PPR_TEST_ASSERT(stageValue(partial, kRenderStageScene) == kFenceValueNone);
        PPR_TEST_ASSERT(grid.releasedSceneStamp() == published and read_palette_color() == old_color);

        const auto image_count = static_cast<u32>(edit.m_terrain_images.size());
        for (u32 image = 2u; image < image_count; ++image) {
            const auto still_uploading = draw(edit);
            PPR_TEST_ASSERT(still_uploading.m_grid_staging_applied);
            PPR_TEST_ASSERT(not still_uploading.m_grid_stage_applied and grid.releasedSceneStamp() == published);
        }

        const auto rejected = draw_frame(
            [&] {
                app.onRenderOwner([&] {
                    app.rejectPreparedSceneForTest();
                    return std::error_code{};
                });
                return edit;
            },
            true, {});
        PPR_TEST_ASSERT(rejected.m_stages[kRenderStageScene].m_error == std::errc::resource_unavailable_try_again);
        PPR_TEST_ASSERT(not rejected.m_presented and not rejected.m_grid_stage_applied);
        PPR_TEST_ASSERT(grid.releasedSceneStamp() == published and read_palette_color() == old_color);
        read();
        PPR_TEST_ASSERT(uploaded_words == std::array<u32, 2u>{static_word, static_word});

        auto redraw = edit;
        redraw.m_gpu_particles.reset();
        redraw.m_particle_presentation = EParticlePresentation::held;
        const auto packs_before_redraw = grid.particlePackEncodesForTest();
        const auto after_rejection = draw(std::move(redraw));
        PPR_TEST_ASSERT(
            after_rejection.m_presented and after_rejection.m_scene_source == EFrameSceneSource::released_ab);
        PPR_TEST_ASSERT(
            after_rejection.m_world_boundary == initial_boundary and not after_rejection.m_grid_stage_applied);
        PPR_TEST_ASSERT(
            after_rejection.m_slab_attempt and after_rejection.m_slab_attempt->m_work.m_content_upload_bytes == 0u);
        PPR_TEST_ASSERT(grid.particlePackEncodesForTest() == packs_before_redraw and read_palette_color() == old_color);

        const auto receipt = draw(edit, true, {}, FrameGoal::publish_live_scene);
        PPR_TEST_ASSERT(
            receipt.m_presented and
            receipt.m_scene_source == EFrameSceneSource::live_ab and
            receipt.m_world_boundary == driver.presentationBoundary());
        report_work("changed live delta and catalog", receipt);
        PPR_TEST_ASSERT(receipt.m_execution_work->m_provision.m_command_encoders == kRenderStageCount);
        PPR_TEST_ASSERT(receipt.m_execution_work->total().m_command_encoders == kRenderStageCount);
        PPR_TEST_ASSERT(receipt.m_presented_lighting_matches_request);
        PPR_TEST_ASSERT(receipt.m_grid_stage_applied and receipt.m_grid_slab_revision == edit.m_slab_delta.m_revision);
        PPR_TEST_ASSERT(receipt.m_slab_attempt and receipt.m_slab_attempt->m_work.m_content_upload_bytes != 0u);
        PPR_TEST_ASSERT(grid.slabEditCountForTest() == 1u);
        PPR_TEST_ASSERT(grid.releasedSceneStamp() != published and read_palette_color() == new_color);
        read();
        PPR_TEST_ASSERT(uploaded_words == std::array<u32, 2u>{0u, 0u});
        PPR_TEST_ASSERT(std::ranges::all_of(records, [](const SlabInstance &row) { return row == SlabInstance{}; }));

        const auto accepted_b1 = draw(edit, true, {}, FrameGoal::publish_live_scene);
        PPR_TEST_ASSERT(accepted_b1.m_presented and accepted_b1.m_presented_particles);
        PPR_TEST_ASSERT(
            accepted_b1.m_grid_stage_applied and accepted_b1.m_grid_slab_revision == receipt.m_grid_slab_revision);
        PPR_TEST_ASSERT(grid.slabEditCountForTest() == 1u);
        driver.ackSlabRevision(receipt.m_grid_slab_revision);
        PPR_TEST_ASSERT(not stage_packet(3u).slabPublication());

        // A2 publishes newer GridPass rows, but a full stage ledger declines
        // B2 before submission. The next C must report the accepted B1 slot.
        rhi::ComPtr<rhi::ITexture> filler;
        app.onRenderOwner([&] {
            holdCreditsLeaving(app.getRenderer(), device, 1u, filler);
            return std::error_code{};
        });
        live_epoch->store(3u, std::memory_order_release);
        particle.m_device_epoch = 3u;
        particle.m_publication = 3u;
        auto newer_stage = stage_packet(4u);
        // The driver capture supplies the original authored catalog. Keep B1's
        // accepted replacement so A2 tests a new particle publication alone.
        newer_stage.m_terrain_visuals = edit.m_terrain_visuals;
        newer_stage.m_terrain_images = edit.m_terrain_images;
        PPR_TEST_ASSERT(not newer_stage.slabPublication());

        const auto declined_b2 = draw(newer_stage, false);
        PPR_TEST_ASSERT(not declined_b2.m_presented and not declined_b2.m_error);
        PPR_TEST_ASSERT(declined_b2.m_scene_source == EFrameSceneSource::live_ab and not declined_b2.m_dropped);
        PPR_TEST_ASSERT(declined_b2.m_stages[kRenderStageScene].m_settlement == FrameSettlement::kSubmitted);
        PPR_TEST_ASSERT(declined_b2.m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kRejected);
        PPR_TEST_ASSERT(declined_b2.m_stages[kRenderStageResolve].m_error == std::errc::device_or_resource_busy);

        u32 retained_slot{};
        std::array<FenceCompletionValue, kFrameRingSlots> before_present{};
        app.onRenderOwner([&] {
            releaseCredits(app.getRenderer(), filler);
            const auto active = grid.activeParticlePresentation();
            PPR_TEST_ASSERT(active and active->m_publication == 3u and active != accepted_b1.m_presented_particles);
            const auto &post = app.getPostProcessPassForTest();
            const auto retained_b1 = post.acceptedPicture();
            PPR_TEST_ASSERT(
                retained_b1 and retained_b1->m_picture.generation() == stageValue(accepted_b1, kRenderStageResolve));
            retained_slot = retained_b1->m_picture.slot();
            before_present = post.pictureUseFencesForTest();
            return std::error_code{};
        });

        PPR_TEST_ASSERT(accepted_b1.m_world_boundary.has_value());
        const auto replay_c = draw(
            GridStagedFrame{.m_offer = WorldOffer{accepted_b1.m_world_boundary->scope(), PictureReadOnly{}}});
        PPR_TEST_ASSERT(replay_c.m_presented and replay_c.m_scene_source == EFrameSceneSource::retained_c);
        PPR_TEST_ASSERT(stageValue(replay_c, kRenderStageScene) == kFenceValueNone);
        PPR_TEST_ASSERT(stageValue(replay_c, kRenderStageResolve) == kFenceValueNone);
        PPR_TEST_ASSERT(replay_c.m_presented_picture_generation == accepted_b1.m_presented_picture_generation);
        PPR_TEST_ASSERT(replay_c.m_presented_grid == accepted_b1.m_presented_grid);
        PPR_TEST_ASSERT(replay_c.m_presented_particles == accepted_b1.m_presented_particles);
        PPR_TEST_ASSERT(replay_c.m_world_boundary == accepted_b1.m_world_boundary);
        app.onRenderOwner([&] {
            auto expected_fences = before_present;
            expected_fences[retained_slot] = stageValue(replay_c, kRenderStagePresent);
            PPR_TEST_ASSERT(expected_fences[retained_slot] > before_present[retained_slot]);
            PPR_TEST_ASSERT(app.getPostProcessPassForTest().pictureUseFencesForTest() == expected_fences);
            return std::error_code{};
        });

        const auto accepted_boundary = driver.presentationBoundary();
        PPR_TEST_ASSERT(accepted_boundary.has_value());
        const WorldUpdateTicket retiring_writer{*accepted_boundary, accepted_boundary->m_released_sequence + 1u};
        PPR_TEST_ASSERT(not app.lane().sealWorldBoundary(retiring_writer));
        const auto retiring_scene = app.lane().releasedRedrawPermit(retiring_writer);
        PPR_TEST_ASSERT(retiring_scene and retiring_scene->m_scene.m_content == accepted_boundary);

        const GridWorldIdentity replacement{job + 1u, generation + 1u, install->m_content_fingerprint};
        ready = submit_world(EGridWorldCommand::begin, replacement).m_ready;
        for (u32 attempt = 0u; attempt < 64u and not ready; ++attempt) {
            PPR_TEST_ASSERT(app.lane().releasedRedrawPermit(retiring_writer) == retiring_scene);
            ready = submit_world(EGridWorldCommand::advance, replacement).m_ready;
        }

        PPR_TEST_ASSERT(ready and submit_world(EGridWorldCommand::activate, replacement).m_applied);
        PPR_TEST_ASSERT(not grid.releasedSceneStamp());
        PPR_TEST_ASSERT(not app.lane().releasedRedrawPermit(retiring_writer));

        u64 retirement_steps{};
        app.onRenderOwner([&] {
            PPR_TEST_ASSERT(grid.retiringWorldForTest().m_present);
            retirement_steps = grid.observations().m_retirement_steps;
            return std::error_code{};
        });

        const auto loading_during_retirement = draw(GridStagedFrame{.m_offer = NoWorldScreen{ENoWorldReason::loading}});
        PPR_TEST_ASSERT(loading_during_retirement.m_presented);
        PPR_TEST_ASSERT(stageValue(loading_during_retirement, kRenderStageScene) == kFenceValueNone);
        PPR_TEST_ASSERT(stageValue(loading_during_retirement, kRenderStageResolve) == kFenceValueNone);
        app.onRenderOwner([&] {
            PPR_TEST_ASSERT(grid.observations().m_retirement_steps > retirement_steps);
            return std::error_code{};
        });

        const auto oom = rhi::make_error_code(rhi::errc::out_of_memory);
        app.onRenderOwner([&] {
            app.failOwnerProvisionForTest(oom);
            return std::error_code{};
        });
        const auto failed = draw(GridStagedFrame{.m_offer = NoWorldScreen{}}, false, oom);
        PPR_TEST_ASSERT(not failed.m_presented and failed.m_submit_value == kFenceValueNone);
        PPR_TEST_ASSERT(failed.m_drop_reason != ERenderFrameDrop::stage_capacity);
    };

    PPR_UNIT_TEST (editor_reports_the_accepted_upsampling_state_across_switches, UnitTest::fork) {
        SettlementEditorApp test_app{std::span<const char *const>{}};
        PPR_TEST_ASSERT(not test_app.boot());
        bool torn_down = false;
        PPR_DEFER {
            if (not torn_down) {
                std::ignore = test_app.teardown();
            }
        };

        constexpr auto frame_delta = std::chrono::milliseconds{16};
        const auto draw_frame = [&]() {
            PPR_TEST_ASSERT(not test_app.tick(frame_delta));
            PPR_TEST_ASSERT(not test_app.draw());
            PPR_TEST_ASSERT(test_app.m_last_result.has_value());
            return *test_app.m_last_result;
        };
        const auto assert_sample_count = [&](const u32 count) {
            auto *const scene = test_app.getReconstructionPassForTest().sceneTextureForTest();
            PPR_TEST_ASSERT(scene != nullptr);
            PPR_TEST_ASSERT(scene->getDesc().sampleCount == count);
        };

        test_app.drawAfterClientProvisioning([&] { stageEditorChunk(test_app); });
        const RenderFrameResult first = *test_app.m_last_result;
        PPR_TEST_ASSERT(first.m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kSubmitted);
        PPR_TEST_ASSERT(first.m_accepted_upsampling == true);
        PPR_TEST_ASSERT(test_app.msaaUpsamplingEffective());
        assert_sample_count(4u);

        retainEditorTerrain(test_app);
        test_app.setMsaaUpsampling(false);
        const RenderFrameResult single = draw_frame();
        PPR_TEST_ASSERT(single.m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kSubmitted);
        PPR_TEST_ASSERT(single.m_accepted_upsampling == false);
        PPR_TEST_ASSERT(not test_app.msaaUpsamplingEffective());
        assert_sample_count(1u);
        // The 1x debug path has no reconstruction phase and no usable history, so the
        // grid key is zero and no display reader takes the stochastic draw.
        PPR_TEST_ASSERT(not test_app.getReconstructionPassForTest().committedSamplingState().m_history_usable);
        PPR_TEST_ASSERT(
            GridPass::packSamplingKey(
                test_app.getReconstructionPassForTest().committedSamplingState().m_phase,
                test_app.getReconstructionPassForTest().committedSamplingState().m_history_usable,
                test_app.getReconstructionPassForTest().committedSamplingState().m_cycle) == 0u);
        PPR_TEST_ASSERT(single.m_reconstruction.has_value());
        const auto &stamp = *single.m_reconstruction;
        PPR_TEST_ASSERT(not stamp.m_established);
        PPR_TEST_ASSERT(stamp.m_grid.m_raster.x == stamp.m_grid.m_resolved.x);
        PPR_TEST_ASSERT(stamp.m_grid.m_raster.y == stamp.m_grid.m_resolved.y);
        PPR_TEST_ASSERT(stamp.m_grid.m_backing.x == stamp.m_grid.m_resolved.x);
        PPR_TEST_ASSERT(stamp.m_grid.m_backing.y == stamp.m_grid.m_resolved.y);
        const auto &reconstruction = test_app.getReconstructionPassForTest();
        const auto &scene_desc = reconstruction.sceneTextureForTest()->getDesc();
        PPR_TEST_ASSERT(scene_desc.size.width == static_cast<u32>(stamp.m_grid.m_resolved.x));
        PPR_TEST_ASSERT(scene_desc.size.height == static_cast<u32>(stamp.m_grid.m_resolved.y));

        Renderer &renderer = test_app.getRenderer();
        auto rhi = test_app.getServices().get<IRhiService>();
        PPR_TEST_ASSERT(rhi.isValid());
        rhi::ComPtr<rhi::ITexture> filler{};
        holdCreditsLeaving(renderer, rhi->getDevice(), 1u, filler);

        retainEditorTerrain(test_app);
        test_app.setMsaaUpsampling(true);
        const RenderFrameResult rejected = draw_frame();
        PPR_TEST_ASSERT(rejected.m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kRejected);
        PPR_TEST_ASSERT(not rejected.m_accepted_upsampling.has_value());
        PPR_TEST_ASSERT(not test_app.msaaUpsamplingEffective());
        assert_sample_count(1u);

        const auto after_rejection = reconstruction.historyStamp();
        PPR_TEST_ASSERT(after_rejection.m_grid == stamp.m_grid);
        PPR_TEST_ASSERT(after_rejection.m_world == stamp.m_world);
        PPR_TEST_ASSERT(after_rejection.m_index == stamp.m_index and after_rejection.m_phase == stamp.m_phase);
        PPR_TEST_ASSERT(after_rejection.m_established == stamp.m_established);
        PPR_TEST_ASSERT(after_rejection.m_reset == stamp.m_reset);

        releaseCredits(renderer, filler);
        // The subsequent frames require available credits. Validation may
        // keep both previous submissions in flight until an explicit drain.
        const auto retire = [&] {
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
        };

        retire();
        retainEditorTerrain(test_app);
        const RenderFrameResult restored = draw_frame();
        PPR_TEST_ASSERT(restored.m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kSubmitted);
        PPR_TEST_ASSERT(restored.m_accepted_upsampling == true);
        PPR_TEST_ASSERT(test_app.msaaUpsamplingEffective());
        assert_sample_count(4u);
        PPR_TEST_ASSERT(restored.m_reconstruction.has_value());
        PPR_TEST_ASSERT(restored.m_reconstruction->m_established);
        PPR_TEST_ASSERT(restored.m_reconstruction->m_reset);
        PPR_TEST_ASSERT(restored.m_reconstruction->m_phase == 0u);
        // A return from the 1x bypass resets history, so this first 4x frame again
        // packs zero and the readers stay deterministic until the next one.
        PPR_TEST_ASSERT(not reconstruction.committedSamplingState().m_history_usable);

        // Two more accepted 4x frames prove the editor boundary itself. The first
        // still draws with the reset word and only then commits usable history; the
        // second draws with that committed phase, so the grid pass carries a nonzero
        // key and the display readers take the stochastic draw.
        retire();
        retainEditorTerrain(test_app);
        const RenderFrameResult armed = draw_frame();
        PPR_TEST_ASSERT(armed.m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kSubmitted);
        PPR_TEST_ASSERT(armed.m_accepted_upsampling == true);
        PPR_TEST_ASSERT(armed.m_reconstruction.has_value() and armed.m_reconstruction->m_established);
        PPR_TEST_ASSERT(test_app.getGridPass().samplingKeyForTest() == 0u);
        PPR_TEST_ASSERT(reconstruction.committedSamplingState().m_history_usable);
        PPR_TEST_ASSERT(reconstruction.committedSamplingState().m_phase == 1u);

        retire();
        retainEditorTerrain(test_app);
        const RenderFrameResult stratified = draw_frame();
        PPR_TEST_ASSERT(stratified.m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kSubmitted);
        PPR_TEST_ASSERT(
            test_app.getGridPass().samplingKeyForTest() ==
            GridPass::packSamplingKey(1u, true, reconstruction.committedSamplingState().m_cycle - 1u));
        PPR_TEST_ASSERT(test_app.getGridPass().samplingKeyForTest() != 0u);

        rhi.reset();
        PPR_TEST_ASSERT(not test_app.teardown());
        torn_down = true;
    };

    // A target-budget failure is an optional-lane skip, not a stage-A failure.
    // The admitted frame still submits terrain and gas, then recovers on the
    // same raster when its allocation budget improves.
    PPR_UNIT_TEST (editor_particle_target_oom_skips_and_recovers_without_reusing_old_surface, UnitTest::fork) {
        SettlementEditorApp test_app{std::span<const char *const>{}};
        PPR_TEST_ASSERT(not test_app.boot());
        bool torn_down = false;
        PPR_DEFER {
            if (not torn_down) {
                std::ignore = test_app.teardown();
            }
        };

        safe_ptr<IRhiService> rhi = test_app.getServices().get<IRhiService>();
        PPR_TEST_ASSERT(rhi.isValid());
        rhi::IDevice &device = rhi->getDevice();
        safe_ptr<IWindowService> windows = test_app.getServices().get<IWindowService>();
        PPR_TEST_ASSERT(windows.isValid());
        SharedWindow main_window = windows->getMainWindow();
        PPR_TEST_ASSERT(main_window.isValid());
        GridPass &grid = test_app.getGridPass();
        Renderer &renderer = test_app.getRenderer();
        constexpr u64 headroom = 2ull * 1024ull * 1024ull * 1024ull;
        grid.setParticleSurfaceHeadroomForTest(headroom);

        constexpr auto frame_delta = std::chrono::milliseconds{16};
        const auto draw_until_presented = [&]() -> RenderFrameResult {
            for (u32 attempt = 0u; attempt < 8u; ++attempt) {
                retainEditorTerrain(test_app);
                PPR_TEST_ASSERT(not test_app.tick(frame_delta));
                PPR_TEST_ASSERT(not test_app.draw());
                PPR_TEST_ASSERT(test_app.m_last_result.has_value());
                PPR_TEST_ASSERT(not test_app.m_last_result->m_error);
                if (test_app.m_last_result->m_presented) {
                    return *test_app.m_last_result;
                }

                // A resize or mode switch can be deferred while the previous
                // scene still owns its targets. Advance the completion watermark
                // before trying again, including under GPU-assisted validation.
                PPR_TEST_ASSERT(not renderer.waitOnHost());
                PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
            }

            PPR_TEST_ASSERT(false);
            return {};
        };

        const auto snapshot_slots = [&]() {
            std::array<GridPass::ParticleSurfaceSlotForTest, 3u> slots{};
            for (u32 slot = 0u; slot < slots.size(); ++slot) {
                slots[slot] = grid.particleSurfaceSlotForTest(slot);
            }

            return slots;
        };

        // A direct admission probe reports an explicit completion watermark.
        // It must stop before any encoding, so it needs no camera or submit.
        const auto prepare_direct =
            [&](const u32 width, const u32 height, const FenceCompletionValue completed,
                const SurfaceGeneration generation = kSurfaceGenerationNone) -> std::error_code {
            rhi::ComPtr<rhi::ICommandEncoder> encoder;
            PPR_TEST_ASSERT(
                not make_error_code(renderer.graphicsQueueForTest()->createCommandEncoder(encoder.writeRef())));
            const CameraSnapshot camera{};
            const rhi::Viewport viewport = rhi::Viewport::fromSize(
                static_cast<float>(width), static_cast<float>(height));
            const rhi::ScissorRect scissor = rhi::ScissorRect::fromSize(width, height);
            const PreRenderContext context{
                .m_device = device,
                .m_encoder = *encoder,
                .m_completed_fence_value = completed,
                .m_surface_generation = generation,
            };
            const auto result = grid.prepareParticleSurface(context, camera, viewport, scissor);
            PPR_TEST_ASSERT(not grid.particleSurfacePreparationForTest().m_encoded);
            return result;
        };

        // The first frame consumes the staged chunk and establishes the active
        // world identity; retaining before it would supersede the pending stage.
        test_app.drawAfterClientProvisioning([&] { stageEditorChunk(test_app); });
        PPR_TEST_ASSERT(test_app.m_last_result.has_value());
        PPR_TEST_ASSERT(not test_app.m_last_result->m_error);
        PPR_TEST_ASSERT(test_app.m_last_result->m_presented);

        // A current one-row publication admits the screen-space lane at the
        // staged material, so the first following frame creates its targets.
        const GridWorldIdentity world = grid.activeWorldIdentity();
        auto live = std::make_shared<std::atomic<u64>>(1u);
        GridParticleMetadataRow row{};
        row.m_id_low = 1u;
        row.m_source_row = 0u;
        row.m_material_temperature = 1u;
        row.m_radius = 0.5f;
        auto metadata = prepareGridParticleMetadata(device, {&row, 1u}, 1u, 1.0, 1u);
        PPR_TEST_ASSERT(metadata.has_value());
        std::array<float, 18u> hot{};
        hot[0u] = hot[1u] = 3.0f + 40.5f;
        hot[15u] = 1.0f;
        std::array<float, 7u> cold{};
        cold[1u] = std::numbers::pi_v<float> * 0.25f;
        GridParticleGpuView published{};
        published.m_numerical = makeLightingTestBuffer(device, sizeof(hot), kGridParticleNumericalStride, hot.data());
        published.m_readonly = makeLightingTestBuffer(device, sizeof(cold), kGridParticleReadonlyStride, cold.data());
        published.m_metadata = *metadata;
        published.m_live_epoch = live;
        published.m_world = world;
        published.m_device_epoch = 1u;
        published.m_publication = 1u;
        published.m_terrain_revision = 1u;
        published.m_joint_tick = 1u;
        published.m_origin = 3.0;
        PPR_TEST_ASSERT(published.current());
        PPR_TEST_ASSERT(not grid.applyGpuParticleView(published));

        const RenderFrameResult clean = draw_until_presented();
        PPR_TEST_ASSERT(clean.m_presented);
        PPR_TEST_ASSERT(grid.particleSurfaceAdmitted());
        PPR_TEST_ASSERT(grid.particleSurfaceClassMask() != 0u);
        PPR_TEST_ASSERT(grid.particleSurfacePreparationForTest().m_preparation == EParticleSurfacePreparation::ready);
        PPR_TEST_ASSERT(not renderer.waitOnHost());
        const auto settled_slots = snapshot_slots();
        const auto ready = grid.particleSurfacePreparationForTest();
        const auto initial = settled_slots[ready.m_slot];
        PPR_TEST_ASSERT(initial.m_label != nullptr and initial.m_last_use != kFenceValueNone);
        PPR_TEST_ASSERT(initial.m_image_bytes == u64{initial.m_width} * initial.m_height * 84u);
        auto *const scene_color = test_app.getReconstructionPassForTest().sceneTextureForTest();
        PPR_TEST_ASSERT(scene_color != nullptr);
        PPR_TEST_ASSERT(initial.m_width > scene_color->getDesc().size.width);
        PPR_TEST_ASSERT(initial.m_height > scene_color->getDesc().size.height);
        const u32 padding = initial.m_width - scene_color->getDesc().size.width;
        PPR_TEST_ASSERT(padding == initial.m_height - scene_color->getDesc().size.height);
        PPR_TEST_ASSERT(grid.particlePipelineForTest(EGridParticleDrawClass::opaque) == nullptr);
        PPR_TEST_ASSERT(grid.particlePipelineForTest(EGridParticleDrawClass::optical) == nullptr);

        // Model a reader whose fence has not completed yet. Neither growing
        // nor shrinking may admit new images until that same reader settles.
        for (const u32 width: {initial.m_width + 1u, initial.m_width - 1u}) {
            PPR_TEST_ASSERT(not prepare_direct(width, initial.m_height, kFenceValueNone));
            const auto skipped = grid.particleSurfacePreparationForTest();
            PPR_TEST_ASSERT(skipped.m_unavailable == EParticleSurfaceUnavailable::readers_in_flight);
            PPR_TEST_ASSERT(skipped.m_allocation_attempts == ready.m_allocation_attempts);
            PPR_TEST_ASSERT(skipped.m_budget_samples == ready.m_budget_samples);
            const auto pinned = snapshot_slots();
            for (u32 slot = 0u; slot < pinned.size(); ++slot) {
                PPR_TEST_ASSERT(pinned[slot].m_label == settled_slots[slot].m_label);
                PPR_TEST_ASSERT(pinned[slot].m_image_bytes == settled_slots[slot].m_image_bytes);
                PPR_TEST_ASSERT(pinned[slot].m_last_use == settled_slots[slot].m_last_use);
            }
        }

        // Selection, marker and the raw bundle succeed before an allocation
        // in horizontal scratch fails. Stage A still submits without an old or partial field.
        resizeEditorWindow(*windows, *main_window, int2{1281, 721});
        // The native boundary preserves this exact identity and the engine RHI
        // category maps it to the condition the seam injects below.
        PPR_TEST_ASSERT(
            rhi::make_error_code(rhi::errc::out_of_memory).default_error_condition() == std::errc::not_enough_memory);
        grid.setParticleTargetAllocationFailureForTest(9u, rhi::make_error_code(rhi::errc::out_of_memory));

        RenderFrameResult oom{};
        bool oom_frame_seen = false;
        for (u32 attempt = 0u; attempt < 8u and not oom_frame_seen; ++attempt) {
            retainEditorTerrain(test_app);
            PPR_TEST_ASSERT(not test_app.tick(frame_delta));
            const std::error_code draw_error = test_app.draw();
            if (not test_app.m_last_result.has_value()) {
                PPR_TEST_ASSERT(not draw_error);
                continue;
            }

            const RenderFrameResult &candidate = *test_app.m_last_result;
            const bool skipped = grid.particleSurfaceUnavailable() == EParticleSurfaceUnavailable::allocation_failed;
            const bool scene_rejected = candidate.m_stages[kRenderStageScene].m_settlement ==
                                        FrameSettlement::kRejected;
            if (skipped or scene_rejected) {
                oom = candidate;
                oom_frame_seen = true;
            } else {
                PPR_TEST_ASSERT(not draw_error);
            }
        }

        PPR_TEST_ASSERT(oom_frame_seen);
        PPR_TEST_ASSERT(oom.m_stages[kRenderStageScene].m_settlement == FrameSettlement::kSubmitted);
        const auto degraded = grid.particleSurfacePreparationForTest();
        PPR_TEST_ASSERT(degraded.m_preparation == EParticleSurfacePreparation::skipped);
        PPR_TEST_ASSERT(degraded.m_unavailable == EParticleSurfaceUnavailable::allocation_failed);
        PPR_TEST_ASSERT(degraded.m_allocation_attempts == ready.m_allocation_attempts + 1u);
        PPR_TEST_ASSERT(degraded.m_budget_samples == 0u);
        PPR_TEST_ASSERT(not degraded.m_encoded);
        PPR_TEST_ASSERT(not grid.particleSurfaceClassAdmitted(EGridParticleDrawClass::opaque));
        PPR_TEST_ASSERT(not grid.particleSurfaceClassAdmitted(EGridParticleDrawClass::optical));
        PPR_TEST_ASSERT(not grid.activeParticlePresentation().has_value());
        PPR_TEST_ASSERT(grid.particleSurfaceTargetsForTest().m_filtered_label == nullptr);
        PPR_TEST_ASSERT(
            std::ranges::all_of(snapshot_slots(), [](const auto &slot) { return slot.m_image_bytes == 0u; }));

        // A fault remains armed across repeated same-budget frames, including
        // preparations past the old 60-frame countdown.
        PPR_TEST_ASSERT(not renderer.waitOnHost());
        grid.setParticleTargetAllocationFailureForTest(0u, std::make_error_code(std::errc::io_error));
        auto *const scene = test_app.getReconstructionPassForTest().sceneTextureForTest();
        PPR_TEST_ASSERT(scene != nullptr);
        auto failed_extent = scene->getDesc().size;
        // The small resize leaves the Gaussian tap range unchanged.
        failed_extent.width += padding;
        failed_extent.height += padding;

        // Stage C can reconfigure the swapchain after Stage A denied these
        // targets. A new presentation generation alone cannot re-arm admission.
        const auto resized_generation = renderer.surfaceGenerationFor(main_window->m_handle) + 1u;
        PPR_TEST_ASSERT(not prepare_direct(
            failed_extent.width, failed_extent.height, renderer.completedFenceValue(), resized_generation));
        PPR_TEST_ASSERT(grid.particleSurfaceUnavailable() == EParticleSurfaceUnavailable::allocation_failed);
        PPR_TEST_ASSERT(
            grid.particleSurfacePreparationForTest().m_allocation_attempts == degraded.m_allocation_attempts);

        for (u32 attempt = 0u; attempt < 64u; ++attempt) {
            PPR_TEST_ASSERT(
                not prepare_direct(failed_extent.width, failed_extent.height, renderer.completedFenceValue()));
            PPR_TEST_ASSERT(grid.particleSurfaceUnavailable() == EParticleSurfaceUnavailable::allocation_failed);
            PPR_TEST_ASSERT(
                grid.particleSurfacePreparationForTest().m_allocation_attempts == degraded.m_allocation_attempts);
        }
        PPR_TEST_ASSERT(grid.particleSurfacePreparationForTest().m_budget_samples == 0u);

        for (u32 attempt = 0u; attempt < 3u; ++attempt) {
            const auto still_degraded = draw_until_presented();
            PPR_TEST_ASSERT(still_degraded.m_stages[kRenderStageScene].m_settlement == FrameSettlement::kSubmitted);
            PPR_TEST_ASSERT(not still_degraded.m_presented_particles.has_value());
            PPR_TEST_ASSERT(still_degraded.m_omitted_particles.has_value());
            PPR_TEST_ASSERT(grid.particleSurfaceUnavailable() == EParticleSurfaceUnavailable::allocation_failed);
            PPR_TEST_ASSERT(
                grid.particleSurfacePreparationForTest().m_allocation_attempts == degraded.m_allocation_attempts);
        }

        grid.setParticleTargetAllocationFailureForTest(0u, {});
        grid.setParticleSurfaceHeadroomForTest(headroom + 128ull * 1024ull * 1024ull);
        const RenderFrameResult recovered = draw_until_presented();
        PPR_TEST_ASSERT(recovered.m_presented);
        PPR_TEST_ASSERT(recovered.m_presented_particles.has_value());
        PPR_TEST_ASSERT(not recovered.m_omitted_particles);
        PPR_TEST_ASSERT(grid.particleSurfacePreparationForTest().m_preparation == EParticleSurfacePreparation::ready);
        PPR_TEST_ASSERT(
            grid.particleSurfacePreparationForTest().m_allocation_attempts == degraded.m_allocation_attempts + 1u);
        auto *const filtered = grid.particleSurfaceTargetsForTest().m_filtered_label;
        PPR_TEST_ASSERT(filtered != nullptr);
        PPR_TEST_ASSERT(filtered->getDesc().size.width == failed_extent.width);
        PPR_TEST_ASSERT(filtered->getDesc().size.height == failed_extent.height);
        for (const RenderStageResult &stage: recovered.m_stages) {
            PPR_TEST_ASSERT(stage.m_settlement == FrameSettlement::kSubmitted);
        }

        // Hiding particles suppresses compositing, but scene preparation can
        // still use a surface slot. Finish recovery before testing serial reuse.
        PPR_TEST_ASSERT(not renderer.waitForFenceValue(renderer.lastSubmittedFenceValue()));
        test_app.setSceneRenderSettings(SceneRenderSettings{.m_particles = false});
        const auto hidden = draw_until_presented();
        PPR_TEST_ASSERT(not hidden.m_presented_particles);
        PPR_TEST_ASSERT(hidden.m_omitted_particles == recovered.m_presented_particles);
        test_app.setSceneRenderSettings({});

        PPR_TEST_ASSERT(not renderer.waitForFenceValue(renderer.lastSubmittedFenceValue()));
        const auto recovered_samples = grid.particleSurfacePreparationForTest().m_budget_samples;
        // Matching completed storage is reusable even when new allocations
        // would be denied. On a different extent the preflight cannot consume
        // the allocation fault until headroom actually covers the bundle.
        grid.setParticleSurfaceHeadroomForTest(0u);
        std::ignore = draw_until_presented();
        const auto reused = grid.particleSurfacePreparationForTest();
        PPR_TEST_ASSERT(reused.m_preparation == EParticleSurfacePreparation::ready);
        PPR_TEST_ASSERT(reused.m_allocation_attempts == degraded.m_allocation_attempts + 1u);
        PPR_TEST_ASSERT(reused.m_budget_samples == recovered_samples);
        PPR_TEST_ASSERT(not renderer.waitOnHost());
        PPR_TEST_ASSERT(not renderer.retireCompletedFrames());

        const auto current = grid.particleSurfaceSlotForTest(reused.m_slot);
        const u32 smaller = current.m_width - 1u;
        const auto completed = renderer.completedFenceValue();
        PPR_TEST_ASSERT(completed >= current.m_last_use);
        grid.setParticleTargetAllocationFailureForTest(0u, std::make_error_code(std::errc::io_error));
        PPR_TEST_ASSERT(not prepare_direct(smaller, current.m_height, completed));
        PPR_TEST_ASSERT(grid.particleSurfaceUnavailable() == EParticleSurfaceUnavailable::budget_exhausted);
        PPR_TEST_ASSERT(grid.particleSurfacePreparationForTest().m_allocation_attempts == reused.m_allocation_attempts);
        PPR_TEST_ASSERT(
            std::ranges::all_of(snapshot_slots(), [](const auto &slot) { return slot.m_image_bytes == 0u; }));

        // A new swapchain at the same extent still uses static admission.
        const auto refused = grid.particleSurfacePreparationForTest();
        const auto next_generation = recovered.m_surface_generation + 1u;
        PPR_TEST_ASSERT(not prepare_direct(smaller, current.m_height, completed, next_generation));
        PPR_TEST_ASSERT(grid.particleSurfaceUnavailable() == EParticleSurfaceUnavailable::budget_exhausted);
        PPR_TEST_ASSERT(grid.particleSurfacePreparationForTest().m_budget_samples == refused.m_budget_samples);

        grid.setParticleSurfaceHeadroomForTest(headroom);
        PPR_TEST_ASSERT(prepare_direct(smaller, current.m_height, completed) == std::errc::io_error);
        PPR_TEST_ASSERT(
            grid.particleSurfacePreparationForTest().m_preparation == EParticleSurfacePreparation::unprepared);

        grid.setParticleTargetAllocationFailureForTest(0u, rhi::make_error_code(rhi::errc::not_available));
        PPR_TEST_ASSERT(not prepare_direct(smaller, current.m_height, completed));
        PPR_TEST_ASSERT(grid.particleSurfaceUnavailable() == EParticleSurfaceUnavailable::allocation_failed);
        PPR_TEST_ASSERT(not grid.activeParticlePresentation().has_value());

        // The single-sample pixel-debug view still uses the guarded scene blend.
        grid.setParticleSurfaceHeadroomForTest(headroom + 256ull * 1024ull * 1024ull);
        test_app.setMsaaUpsampling(false);
        const auto pixel_debug = draw_until_presented();
        PPR_TEST_ASSERT(pixel_debug.m_presented_particles == recovered.m_presented_particles);
        auto *const single_scene = test_app.getReconstructionPassForTest().sceneTextureForTest();
        PPR_TEST_ASSERT(single_scene != nullptr and single_scene->getDesc().sampleCount == 1u);
        PPR_TEST_ASSERT(grid.particlePipelineForTest(EGridParticleDrawClass::opaque) == nullptr);
        PPR_TEST_ASSERT(grid.particlePipelineForTest(EGridParticleDrawClass::optical) == nullptr);

        main_window.reset();
        windows.reset();
        metadata->reset();
        published.m_numerical.setNull();
        published.m_readonly.setNull();
        published.m_metadata.reset();
        published.m_live_epoch.reset();
        live.reset();
        rhi.reset();
        PPR_TEST_ASSERT(not test_app.teardown());
        torn_down = true;
    };

    PPR_UNIT_TEST (editor_scene_survives_a_rejected_resolve_and_settles_its_fence, UnitTest::fork) {
        SettlementEditorApp test_app{std::span<const char *const>{}};
        PPR_TEST_ASSERT(not test_app.boot());
        bool torn_down = false;
        PPR_DEFER {
            if (not torn_down) {
                std::ignore = test_app.teardown();
            }
        };

        Renderer &renderer = test_app.getRenderer();
        constexpr auto frame_delta = std::chrono::milliseconds{16};

        // Stage one full-domain chunk: the scene path then really draws the
        // background and the opaque categorical terrain at the 4x sample-rate
        // signature, so the alignment/admission path is exercised rather than
        // an empty scene.
        // One clean frame establishes the screen history and the present path.
        test_app.drawAfterClientProvisioning([&] { stageEditorChunk(test_app); });
        PPR_TEST_ASSERT(test_app.m_last_result.has_value());
        const RenderFrameResult first = *test_app.m_last_result;
        PPR_TEST_ASSERT(not first.m_error);
        PPR_TEST_ASSERT(first.m_presented);
        PPR_TEST_ASSERT(first.m_stages[kRenderStageScene].m_settlement == FrameSettlement::kSubmitted);
        PPR_TEST_ASSERT(first.m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kSubmitted);
        PPR_TEST_ASSERT(first.m_stages[kRenderStagePresent].m_settlement == FrameSettlement::kSubmitted);
        PPR_TEST_ASSERT(
            first.m_stages[kRenderStageScene].m_submission < first.m_stages[kRenderStageResolve].m_submission);
        PPR_TEST_ASSERT(
            first.m_stages[kRenderStageResolve].m_submission < first.m_stages[kRenderStagePresent].m_submission);
        PPR_TEST_ASSERT(first.m_submit_value == first.m_stages[kRenderStagePresent].m_submission);
        const FenceCompletionValue first_scene = stageValue(first, kRenderStageScene);

        // Second resolution (P=3) on the same world: the padded S/B scene and
        // the R-sized resolve/post chain remain accepted and presented, so the
        // background/opaque scene path is covered at two sampling grids.
        // Subsequent frames retain the admitted terrain instead of restaging it.
        const auto retainTerrain = [&test_app]() {
            GridPass::GridStagedFrame retained{};
            retained.m_retain_content = true;
            test_app.submitGridStage(std::move(retained));
        };
        test_app.setPostProcessSettings(PostProcessSettings{}, 3u);
        retainTerrain();
        PPR_TEST_ASSERT(not test_app.tick(frame_delta));
        PPR_TEST_ASSERT(not test_app.draw());
        PPR_TEST_ASSERT(test_app.m_last_result.has_value());
        const RenderFrameResult second = *test_app.m_last_result;
        PPR_TEST_ASSERT(not second.m_error);
        PPR_TEST_ASSERT(second.m_presented);
        for (const RenderStageResult &stage: second.m_stages) {
            PPR_TEST_ASSERT(stage.m_settlement == FrameSettlement::kSubmitted);
            PPR_TEST_ASSERT(stage.m_submission != kFenceValueNone);
        }
        PPR_TEST_ASSERT(second.m_submit_value == second.m_stages[kRenderStagePresent].m_submission);
        PPR_TEST_ASSERT(second.m_stages[kRenderStageScene].m_submission > first_scene);

        // Reject stage B as ordinary capacity backpressure: fill the
        // submission bound so A is admitted but B is not. Nothing is retried
        // in place and A's acceptance stands, even with a compatible B at P=3.
        safe_ptr<IRhiService> rhi = test_app.getServices().get<IRhiService>();
        PPR_TEST_ASSERT(rhi.isValid());
        rhi::ComPtr<rhi::ITexture> filler{};
        holdCreditsLeaving(renderer, rhi->getDevice(), 1u, filler);

        retainTerrain();
        PPR_TEST_ASSERT(not test_app.tick(frame_delta));
        PPR_TEST_ASSERT(not test_app.draw());
        PPR_TEST_ASSERT(test_app.m_last_result.has_value());
        const RenderFrameResult rejected = *test_app.m_last_result;
        PPR_TEST_ASSERT(not rejected.m_error);
        PPR_TEST_ASSERT(not rejected.m_presented);
        PPR_TEST_ASSERT(rejected.m_scene_source == EFrameSceneSource::live_ab);
        PPR_TEST_ASSERT(not rejected.m_dropped);
        PPR_TEST_ASSERT(not rejected.m_submit_possibly_executed);
        PPR_TEST_ASSERT(rejected.m_stages[kRenderStageScene].m_settlement == FrameSettlement::kSubmitted);
        PPR_TEST_ASSERT(rejected.m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kRejected);
        PPR_TEST_ASSERT(
            rejected.m_stages[kRenderStageResolve].m_error == std::make_error_code(std::errc::device_or_resource_busy));
        PPR_TEST_ASSERT(rejected.m_stages[kRenderStagePresent].m_settlement == FrameSettlement::kRejected);
        PPR_TEST_ASSERT(not rejected.m_stages[kRenderStagePresent].m_error);
        PPR_TEST_ASSERT(rejected.m_submit_value == rejected.m_stages[kRenderStageScene].m_submission);
        PPR_TEST_ASSERT(rejected.m_submit_value > first_scene);
        PPR_TEST_ASSERT(aggregateAcceptedSubmission(rejected.m_stages) == rejected.m_submit_value);

        // Release the held credits: the next frame presents again, so the
        // retained history still works after a rejected resolve.
        releaseCredits(renderer, filler);

        retainTerrain();
        PPR_TEST_ASSERT(not test_app.tick(frame_delta));
        PPR_TEST_ASSERT(not test_app.draw());
        PPR_TEST_ASSERT(test_app.m_last_result.has_value());
        PPR_TEST_ASSERT(test_app.m_last_result->m_presented);
        PPR_TEST_ASSERT(
            test_app.m_last_result->m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kSubmitted);
        PPR_TEST_ASSERT(
            test_app.m_last_result->m_stages[kRenderStageResolve].m_submission >
            rejected.m_stages[kRenderStageScene].m_submission);

        // A real resize to an odd extent: the next frame rebuilds the padded
        // scene/history/output chain and still submits and presents A/B/C.
        safe_ptr<IWindowService> windows = test_app.getServices().get<IWindowService>();
        PPR_TEST_ASSERT(windows.isValid());
        SharedWindow main_window = windows->getMainWindow();
        PPR_TEST_ASSERT(main_window.isValid());
        resizeEditorWindow(*windows, *main_window, int2{1281, 721});
        // A native resize can leave the acquired swapchain outdated: that
        // frame is an explicit non-presenting outcome (the Renderer refreshes
        // the surface and leaves the frame unpresented), never an app error.
        // A bounded follow-up presents again through a fully accepted A/B/C.
        bool resized_presented = false;
        for (u32 attempt = 0u; attempt < 5u and not resized_presented; ++attempt) {
            retainTerrain();
            PPR_TEST_ASSERT(not test_app.tick(frame_delta));
            PPR_TEST_ASSERT(not test_app.draw());
            PPR_TEST_ASSERT(test_app.m_last_result.has_value());
            PPR_TEST_ASSERT(not test_app.m_last_result->m_error);
            resized_presented = test_app.m_last_result->m_presented;
            if (not resized_presented) {
                PPR_TEST_ASSERT(not renderer.waitOnHost());
                PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
            }
        }
        PPR_TEST_ASSERT(resized_presented);
        for (const RenderStageResult &stage: test_app.m_last_result->m_stages) {
            PPR_TEST_ASSERT(stage.m_settlement == FrameSettlement::kSubmitted);
        }

        // Replace the world with an independently staged candidate, then make
        // the following frame's stage B ordinary capacity-busy: A commits the
        // new world's scene, B commits nothing, and the old world's screen role
        // is never manufactured as a presentation of the new one.
        const auto submitWorld = [&test_app](const EGridWorldCommand kind, const bool final_batch) {
            auto command = std::make_shared<GridWorldCommand>();
            command->m_kind = kind;
            command->m_sequence = 2u;
            command->m_job_id = 1u;
            command->m_world_generation = 1u;
            command->m_content_fingerprint = 1u;
            command->m_final_batch = final_batch;
            if (kind == EGridWorldCommand::begin) {
                command->m_stage.m_world_edge = WorldLightingPass::kWorldEdge;
                command->m_stage.m_cell_size_m = 1.0f;
                command->m_stage.m_content_fingerprint = 1u;
                command->m_stage.m_terrain_visuals.push_back(
                    GridTerrainVisual{.m_material_id = 1u, .m_color_rgba = 0xffff'ffffu});
                command->m_stage.m_tiles.push_back(
                    GridTileSubmission{
                        .m_dirty_mask = 1u,
                        .m_tile_range = GridTileRange{128, 0, 256, 128},
                        .m_chunk_id = 1u,
                    });
            } else if (kind == EGridWorldCommand::append) {
                GridPass::GridStagedUpload upload{};
                upload.m_chunk_id = 1u;
                upload.m_payload.m_rect[0] = 128.0f;
                upload.m_payload.m_rect[1] = 0.0f;
                upload.m_payload.m_rect[2] = 256.0f;
                upload.m_payload.m_rect[3] = 128.0f;
                upload.m_cell_materials.assign(GridPass::kCellsPerChunk, 1u);
                upload.m_cell_words.assign(GridPass::kCellsPerChunk, 0u);
                command->m_stage.m_uploads.push_back(std::move(upload));
            }
            PPR_TEST_ASSERT(not test_app.submitGridWorld(std::move(command)));
            PPR_TEST_ASSERT(test_app.m_last_world_result.has_value());
            PPR_TEST_ASSERT(not test_app.m_last_world_result->m_error);
            PPR_TEST_ASSERT(test_app.m_last_world_result->m_applied);
        };
        submitWorld(EGridWorldCommand::begin, false);
        submitWorld(EGridWorldCommand::append, true);
        submitWorld(EGridWorldCommand::advance, false);
        PPR_TEST_ASSERT(test_app.m_last_world_result->m_ready);
        submitWorld(EGridWorldCommand::activate, false);
        PPR_TEST_ASSERT(test_app.getGridPass().activeWorldIdentity().m_job_id == 1u);

        holdCreditsLeaving(renderer, rhi->getDevice(), 1u, filler);
        retainTerrain();
        PPR_TEST_ASSERT(not test_app.tick(frame_delta));
        PPR_TEST_ASSERT(not test_app.draw());
        PPR_TEST_ASSERT(test_app.m_last_result.has_value());
        const RenderFrameResult replaced_rejected = *test_app.m_last_result;
        PPR_TEST_ASSERT(not replaced_rejected.m_error);
        PPR_TEST_ASSERT(not replaced_rejected.m_presented);
        PPR_TEST_ASSERT(replaced_rejected.m_stages[kRenderStageScene].m_settlement == FrameSettlement::kSubmitted);
        PPR_TEST_ASSERT(replaced_rejected.m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kRejected);
        PPR_TEST_ASSERT(replaced_rejected.m_submit_value == replaced_rejected.m_stages[kRenderStageScene].m_submission);

        // Releasing the credits lets the replacement world present through a
        // fresh accepted resolve; the reported presented identity is the new
        // world, never the old one.
        releaseCredits(renderer, filler);

        retainTerrain();
        PPR_TEST_ASSERT(not test_app.tick(frame_delta));
        PPR_TEST_ASSERT(not test_app.draw());
        PPR_TEST_ASSERT(test_app.m_last_result.has_value());
        PPR_TEST_ASSERT(test_app.m_last_result->m_presented);
        PPR_TEST_ASSERT(test_app.m_last_result->m_presented_grid.m_job_id == 1u);
        PPR_TEST_ASSERT(test_app.m_last_result->m_presented_grid.m_world_generation == 1u);
        PPR_TEST_ASSERT(
            test_app.m_last_result->m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kSubmitted);

        // Service/window borrows never outlive the run's teardown.
        main_window.reset();
        windows.reset();
        rhi.reset();

        PPR_TEST_ASSERT(not test_app.teardown());
        torn_down = true;
    };

    // The C-stage overlay must stamp the world/camera actually submitted and
    // stop stamping (while still presenting) when the diagnostic is off.
    PPR_UNIT_TEST (editor_inspection_stamp_matches_submitted_world_camera_and_revision, UnitTest::fork) {
        SettlementEditorApp test_app{std::span<const char *const>{}};
        PPR_TEST_ASSERT(not test_app.boot());
        bool torn_down = false;
        PPR_DEFER {
            if (not torn_down) {
                std::ignore = test_app.teardown();
            }
        };

        // Every diagnostic needs a real present, but none needs a large raster.
        {
            const auto windows = test_app.getServices().get<IWindowService>();
            PPR_TEST_ASSERT(windows.isValid());
            const auto &window = windows->getMainWindow();
            PPR_TEST_ASSERT(window.isValid());
            resizeEditorWindow(*windows, *window, int2{320, 240});
        }

        // The publication views are device children: keep them in a scope that
        // ends before the editor's RHI shutdown proves there are no live devices.
        {
            safe_ptr<IRhiService> rhi = test_app.getServices().get<IRhiService>();
            PPR_TEST_ASSERT(rhi.isValid());
            rhi::IDevice &device = rhi->getDevice();
            GridPass &grid = test_app.getGridPass();
            const GridWorldIdentity world = grid.activeWorldIdentity();
            const auto material_word = lighting::packCell(1u, 300.0);
            PPR_TEST_ASSERT(material_word.has_value());

            auto live = std::make_shared<std::atomic<u64>>(1u);
            GridParticleMetadataRow row{};
            row.m_id_low = 1u;
            row.m_source_row = 0u;
            row.m_material_temperature = *material_word;
            row.m_radius = 0.5f;
            row.m_physical_fill_bits = std::bit_cast<u32>(std::numbers::pi_v<float> * 0.25f);
            const auto metadata = prepareGridParticleMetadata(device, {&row, 1u}, 1u, 1.0, 1u);
            PPR_TEST_ASSERT(metadata.has_value());

            std::array<float, 18u> hot{};
            hot[0u] = hot[1u] = 3.0f + 40.5f;
            hot[15u] = 1.0f;
            std::array<float, 7u> cold{};
            cold[1u] = std::numbers::pi_v<float> * 0.25f;
            GridParticleGpuView published{};
            published.m_numerical = makeLightingTestBuffer(
                device, sizeof(hot), kGridParticleNumericalStride, hot.data());
            published.m_readonly = makeLightingTestBuffer(
                device, sizeof(cold), kGridParticleReadonlyStride, cold.data());
            published.m_metadata = *metadata;
            published.m_live_epoch = live;
            published.m_world = world;
            published.m_device_epoch = 1u;
            published.m_publication = 1u;
            published.m_terrain_revision = 1u;
            published.m_joint_tick = 1u;
            published.m_origin = 3.0;
            PPR_TEST_ASSERT(published.current());

            // Inspection needs A/B when the live view is revoked. Publish a
            // slab scene so the selector has released backing to redraw.
            constexpr u32 edge = WorldLightingPass::kWorldEdge;
            auto publication = std::make_shared<SlabPublication>();
            {
                Array<u32> words(WorldLightingPass::kCellCount, 0u);
                words[20u * edge + 20u] = *material_word;
                const auto slab = SlabTerrain::create(edge, std::move(words));
                PPR_TEST_ASSERT(slab.has_value());

                const auto static_words = slab->staticWords();
                publication->m_edits.m_static_words.assign(static_words.begin(), static_words.end());
                publication->m_edits.m_blocks = slab->initialBlocks();
                publication->m_revision = 1u;
                publication->m_initial = true;
            }

            GridStagedFrame initial{};
            initial.m_world_edge = edge;
            initial.m_terrain_visuals.push_back(GridTerrainVisual{.m_material_id = 1u, .m_color_rgba = 0xffff'ffffu});
            initial.m_gpu_particles = published;
            initial.m_particle_presentation = EParticlePresentation::current;
            initial.m_slab = std::move(publication);

            test_app.setLightingInspectionSettings({ELightingDiagnostic::occupancy}, 12);
            std::size_t captured_camera_revision{};
            test_app.drawAfterClientProvisioning([&] {
                test_app.submitGridStage(initial);
                const safe_ptr<const Camera> camera = test_app.getMainCamera();
                PPR_TEST_ASSERT(camera.isValid());
                captured_camera_revision = camera->getRevision();
            });
            PPR_TEST_ASSERT(test_app.m_last_result.has_value());
            const RenderFrameResult inspected = *test_app.m_last_result;
            PPR_TEST_ASSERT(not inspected.m_error);
            PPR_TEST_ASSERT(inspected.m_presented);
            PPR_TEST_ASSERT(inspected.m_inspection.has_value());
            PPR_TEST_ASSERT(grid.releasedSceneStamp().has_value());
            PPR_TEST_ASSERT(grid.releasedParticleIdentity() == GridParticlePresentationIdentity{world, 1u, 1u, 1u});

            const LightingInspectionStamp &stamp = *inspected.m_inspection;
            PPR_TEST_ASSERT(stamp.m_settings.m_diagnostic == ELightingDiagnostic::occupancy);
            PPR_TEST_ASSERT(stamp.m_world == inspected.m_presented_grid);
            PPR_TEST_ASSERT(stamp.m_world == grid.activeWorldIdentity());
            PPR_TEST_ASSERT(stamp.m_camera_revision == captured_camera_revision);
            PPR_TEST_ASSERT(stamp.m_submission == inspected.m_stages[kRenderStagePresent].m_submission);
            PPR_TEST_ASSERT(stamp.m_submission > inspected.m_stages[kRenderStageScene].m_submission);

            WorldLightingPass *const lighting = grid.activeWorldLightingForTest();
            PPR_TEST_ASSERT(lighting != nullptr);
            const u64 accepted_before = lighting->acceptedFrameForTest();

            // Redraw the accepted lighting while the live publication is held.
            live->store(2u, std::memory_order_release);
            PPR_TEST_ASSERT(not test_app.getRenderer().waitOnHost());
            const auto snapshot = [&] {
                PPR_TEST_ASSERT(lighting->fineCHDcForTest() != nullptr);
                auto buffers = std::array{
                    readLightingWords(device, lighting->resolvedCellsForTest()),
                    readLightingWords(device, lighting->fillCellsForTest()),
                    readLightingWords(device, lighting->mediumForTest()),
                    readLightingWords(device, lighting->cellRolesForTest()),
                    readLightingWords(device, lighting->fineCHAcForTest())};
                return std::pair{std::move(buffers), readEditorTexture(device, *lighting->fineCHDcForTest())};
            };

            const auto before = snapshot();
            for (const auto &entry: lighting_diagnostic_domain.m_entries) {
                if (entry.m_value == ELightingDiagnostic::off) {
                    continue;
                }

                test_app.setLightingInspectionSettings({entry.m_value}, 12);
                test_app.drawAfterClientProvisioning([&] { retainEditorTerrain(test_app); });
                PPR_TEST_ASSERT(test_app.m_last_result.has_value());
                PPR_TEST_ASSERT(not test_app.m_last_result->m_error and test_app.m_last_result->m_presented);
                PPR_TEST_ASSERT(test_app.m_last_result->m_scene_source == EFrameSceneSource::released_ab);
                PPR_TEST_ASSERT(test_app.m_last_result->m_inspection.has_value());
                PPR_TEST_ASSERT(test_app.m_last_result->m_inspection->m_settings.m_diagnostic == entry.m_value);
                PPR_TEST_ASSERT(lighting->heldAttempt());
                PPR_TEST_ASSERT(lighting->acceptedFrameForTest() == accepted_before);
            }

            PPR_TEST_ASSERT(not test_app.getRenderer().waitOnHost());
            PPR_TEST_ASSERT(snapshot() == before);
        }

        // Off still presents the ordinary picture and posts no inspection
        // stamp; the overlay is an added reader, never a presentation mode.
        test_app.setLightingInspectionSettings({ELightingDiagnostic::off}, 12);
        test_app.drawAfterClientProvisioning([&] { retainEditorTerrain(test_app); });
        PPR_TEST_ASSERT(test_app.m_last_result.has_value());
        PPR_TEST_ASSERT(test_app.m_last_result->m_presented);
        PPR_TEST_ASSERT(not test_app.m_last_result->m_inspection.has_value());

        torn_down = true;
        PPR_TEST_ASSERT(not test_app.teardown());
    };

    // Mid-history edits use one editor run: establish Hable/lighting state,
    // then apply each retained setting without restarting. A reset triggered by
    // the edit itself is observed immediately; the following frame must advance
    // the normal history/lighting cadence and each setting must reach the real
    // production path (positive controls).
    PPR_UNIT_TEST (editor_mid_history_edits_do_not_reset_or_contaminate, UnitTest::fork) {
        SettlementEditorApp test_app{std::span<const char *const>{}};
        PPR_TEST_ASSERT(not test_app.boot());
        bool torn_down = false;
        PPR_DEFER {
            if (not torn_down) {
                std::ignore = test_app.teardown();
            }
        };

        const PostProcessSettings post_baseline{};
        PostProcessSettings post_edited{};
        post_edited.m_auto_exposure = false;
        post_edited.m_exposure_ev = 2.0f;
        post_edited.m_bloom_enabled = false;
        post_edited.m_bloom_threshold = 4.0f;
        test_app.setPostProcessSettings(post_baseline, 1u);
        test_app.setLightingInspectionSettings({ELightingDiagnostic::off}, -1);

        const auto run_frame = [&](const bool retain) {
            // Direct tick/draw skips the run loop's render-credit gate.
            // Retire the preceding frame before advancing history again.
            Renderer &renderer = test_app.getRenderer();
            PPR_TEST_ASSERT(not renderer.waitForFenceValue(renderer.lastSubmittedFenceValue()));
            PPR_TEST_ASSERT(not renderer.retireCompletedFrames());

            test_app.drawAfterClientProvisioning([&] {
                if (retain) {
                    retainEditorTerrain(test_app);
                } else {
                    stageEditorChunk(test_app);
                }
            });
            PPR_TEST_ASSERT(test_app.m_last_result.has_value());
            PPR_TEST_ASSERT(not test_app.m_last_result->m_error);
            PPR_TEST_ASSERT(test_app.m_last_result->m_presented);
            return *test_app.m_last_result;
        };

        safe_ptr<IRhiService> rhi = test_app.getServices().get<IRhiService>();
        PPR_TEST_ASSERT(rhi.isValid());
        rhi::IDevice &device = rhi->getDevice();

        struct Observation {
            std::vector<std::byte> m_history{};
            std::vector<std::byte> m_exposure{};
            std::vector<std::byte> m_fine_dc{};
            std::vector<std::byte> m_fine_ac{};
            PostProcessSettings m_post_settings{};
            PostProcessPass::ExposureRoleForTest m_role{};
            u64 m_accepted_frames{};
            u32 m_history_index{};
            u32 m_phase{};
            bool m_history_established{};
            GridWorldIdentity m_history_world{};
            i32 m_sky_hour{};
        };

        const auto observe = [&]() -> Observation {
            PPR_TEST_ASSERT(not test_app.getRenderer().waitOnHost());
            const ReconstructionPass &reconstruction = test_app.getReconstructionPassForTest();
            const PostProcessPass &post_pass = test_app.getPostProcessPassForTest();
            rhi::ITexture *const scene = reconstruction.sceneTextureForTest();
            rhi::ITexture *const history = reconstruction.historyTextureForTest();
            rhi::ITexture *const exposure = post_pass.exposureTextureForTest();
            PPR_TEST_ASSERT(scene != nullptr and history != nullptr and exposure != nullptr);
            const WorldLightingPass *const lighting = test_app.getGridPass().activeWorldLightingForTest();
            PPR_TEST_ASSERT(lighting != nullptr);
            rhi::ITexture *const fine_dc = lighting->fineCHDcForTest();
            rhi::IBuffer *const fine_ac = lighting->fineCHAcForTest();
            PPR_TEST_ASSERT(fine_dc != nullptr and fine_ac != nullptr);

            Observation observation{};
            // The stage-A scene colour target is RGBA16F 4x MSAA, so it has no
            // buffer-readable form. The accepted single-sample Hable history is
            // the committed screen-content evidence; the scene pointer above is
            // an existence/ownership check only.
            observation.m_history = readEditorTexture(device, *history);
            observation.m_exposure = readEditorTexture(device, *exposure);
            observation.m_post_settings = post_pass.lastPreparedSettingsForTest();
            observation.m_role = post_pass.exposureRoleForTest();
            observation.m_accepted_frames = lighting->acceptedFrameForTest();
            observation.m_sky_hour = lighting->lastPreparedSkyHourForTest();
            observation.m_history_index = reconstruction.historyIndexForTest();
            observation.m_phase = reconstruction.acceptedPhaseForTest();
            observation.m_history_established = reconstruction.historyEstablishedForTest();
            observation.m_history_world = reconstruction.historyWorldForTest();
            observation.m_fine_dc = readEditorTexture(device, *fine_dc);
            observation.m_fine_ac.resize(64u * sizeof(lighting::PackedDisplayCHAC));
            const u64 fine_offset = (30u * 512u + 30u) * sizeof(lighting::PackedDisplayCHAC);
            PPR_TEST_ASSERT(not make_error_code(
                device.readBuffer(fine_ac, fine_offset, observation.m_fine_ac.size(), observation.m_fine_ac.data())));
            return observation;
        };

        const auto same_post_settings = [](const PostProcessSettings &lhs, const PostProcessSettings &rhs) {
            return lhs.m_exposure_ev == rhs.m_exposure_ev and
                   lhs.m_adaptation_tau == rhs.m_adaptation_tau and
                   lhs.m_ev_min == rhs.m_ev_min and
                   lhs.m_ev_max == rhs.m_ev_max and
                   lhs.m_bloom_intensity == rhs.m_bloom_intensity and
                   lhs.m_bloom_threshold == rhs.m_bloom_threshold and
                   lhs.m_auto_exposure == rhs.m_auto_exposure and
                   lhs.m_bloom_enabled == rhs.m_bloom_enabled;
        };

        const auto assert_same_committed = [&](const Observation &before, const Observation &after) {
            PPR_TEST_ASSERT(before.m_history == after.m_history);
            PPR_TEST_ASSERT(before.m_exposure == after.m_exposure);
            PPR_TEST_ASSERT(before.m_fine_dc == after.m_fine_dc);
            PPR_TEST_ASSERT(before.m_fine_ac == after.m_fine_ac);
            PPR_TEST_ASSERT(same_post_settings(before.m_post_settings, after.m_post_settings));
            PPR_TEST_ASSERT(before.m_role.m_slot == after.m_role.m_slot);
            PPR_TEST_ASSERT(before.m_role.m_world == after.m_role.m_world);
            PPR_TEST_ASSERT(before.m_role.m_active_baseline == after.m_role.m_active_baseline);
            PPR_TEST_ASSERT(before.m_accepted_frames == after.m_accepted_frames);
            PPR_TEST_ASSERT(before.m_history_index == after.m_history_index);
            PPR_TEST_ASSERT(before.m_phase == after.m_phase);
            PPR_TEST_ASSERT(before.m_history_established == after.m_history_established);
            PPR_TEST_ASSERT(before.m_history_world == after.m_history_world);
            PPR_TEST_ASSERT(before.m_sky_hour == after.m_sky_hour);
        };

        const auto assert_continuity = [](const Observation &before, const Observation &after) {
            PPR_TEST_ASSERT(after.m_history_established);
            PPR_TEST_ASSERT(after.m_history_world == before.m_history_world);
            PPR_TEST_ASSERT(after.m_history_index == (before.m_history_index + 1u) % 2u);
            PPR_TEST_ASSERT(after.m_phase == (before.m_phase + 1u) % 4u);
            PPR_TEST_ASSERT(after.m_accepted_frames == before.m_accepted_frames + 1u);
        };

        // Three warm-up frames establish Hable history and lighting; the
        // fourth observation is the mid-history baseline.
        std::ignore = run_frame(false);
        std::ignore = run_frame(true);
        const RenderFrameResult baseline_result = run_frame(true);
        const Observation baseline = observe();
        PPR_TEST_ASSERT(baseline.m_history_established);
        PPR_TEST_ASSERT(baseline.m_accepted_frames >= 2u);
        PPR_TEST_ASSERT(baseline.m_sky_hour == -1);
        PPR_TEST_ASSERT(same_post_settings(baseline.m_post_settings, post_baseline));

        // Diagnostic toggle at the same committed point. The inspection stamp
        // is the production-observable control; camera jitter makes a raw pixel
        // comparison non-discriminating.
        test_app.setLightingInspectionSettings({ELightingDiagnostic::occupancy}, -1);
        const Observation diagnostic_boundary = observe();
        assert_same_committed(baseline, diagnostic_boundary);

        const RenderFrameResult diagnostic_result = run_frame(true);
        const Observation diagnostic = observe();
        PPR_TEST_ASSERT(diagnostic_result.m_inspection.has_value());
        PPR_TEST_ASSERT(diagnostic_result.m_inspection->m_settings.m_diagnostic == ELightingDiagnostic::occupancy);
        assert_continuity(diagnostic_boundary, diagnostic);
        PPR_TEST_ASSERT(diagnostic.m_sky_hour == -1);
        PPR_TEST_ASSERT(same_post_settings(diagnostic.m_post_settings, post_baseline));

        // Post-only edit: the committed state is untouched at the edit boundary;
        // the next frame proves the edited tuple reached PostProcessPass
        // (value-only positive control, no auto-exposure byte inference) while
        // history and lighting cadence continue normally.
        test_app.setPostProcessSettings(post_edited, 1u);
        const Observation post_boundary = observe();
        assert_same_committed(diagnostic, post_boundary);

        const RenderFrameResult post_result = run_frame(true);
        const Observation post = observe();
        PPR_TEST_ASSERT(same_post_settings(post.m_post_settings, post_edited));
        assert_continuity(post_boundary, post);
        PPR_TEST_ASSERT(post.m_sky_hour == -1);

        // Sky edit: the retained selection reaches the lighting pass, changes
        // fine-CH content, and never resets the history/lighting cadence.
        test_app.setLightingInspectionSettings({ELightingDiagnostic::off}, 12);
        const Observation sky_boundary = observe();
        assert_same_committed(post, sky_boundary);

        const RenderFrameResult sky_result = run_frame(true);
        const Observation sky = observe();
        assert_continuity(sky_boundary, sky);
        PPR_TEST_ASSERT(sky.m_sky_hour == 12);
        PPR_TEST_ASSERT(sky.m_fine_dc != post.m_fine_dc);
        PPR_TEST_ASSERT(not sky_result.m_inspection.has_value());

        rhi.reset();
        PPR_TEST_ASSERT(not test_app.teardown());
        torn_down = true;
    };

    PPR_UNIT_TEST (editor_probe_filter_switch_resets_incompatible_screen_history, UnitTest::fork) {
        SettlementEditorApp test_app{std::span<const char *const>{}};
        PPR_TEST_ASSERT(not test_app.boot());
        bool torn_down = false;
        PPR_DEFER {
            if (not torn_down) {
                std::ignore = test_app.teardown();
            }
        };

        const auto draw = [&](const bool retain) {
            Renderer &renderer = test_app.getRenderer();
            PPR_TEST_ASSERT(not renderer.waitForFenceValue(renderer.lastSubmittedFenceValue()));
            PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
            test_app.drawAfterClientProvisioning([&] {
                if (retain) {
                    retainEditorTerrain(test_app);
                } else {
                    stageEditorChunk(test_app);
                }
            });

            PPR_TEST_ASSERT(test_app.m_last_result and test_app.m_last_result->m_presented);
            return test_app.getReconstructionPassForTest().historyStamp();
        };

        std::ignore = draw(false);
        std::ignore = draw(true);
        const auto cubic = draw(true);
        PPR_TEST_ASSERT(cubic.m_established and not cubic.m_reset);

        test_app.setSceneRenderSettings({.m_bicubic_hrc_probes = false});
        const auto bilinear = draw(true);
        PPR_TEST_ASSERT(bilinear.m_established and bilinear.m_reset and bilinear.m_phase == 0u);
        PPR_TEST_ASSERT(not draw(true).m_reset);

        test_app.setSceneRenderSettings({.m_bicubic_hrc_probes = true});
        const auto restored = draw(true);
        PPR_TEST_ASSERT(restored.m_established and restored.m_reset and restored.m_phase == 0u);
        PPR_TEST_ASSERT(not draw(true).m_reset);

        for (const auto settings:
            {SceneRenderSettings{.m_background = false}, SceneRenderSettings{.m_terrain = false},
                SceneRenderSettings{.m_particles = false}, SceneRenderSettings{}}) {
            test_app.setSceneRenderSettings(settings);
            const auto toggled = draw(true);
            PPR_TEST_ASSERT(toggled.m_established and toggled.m_reset and toggled.m_phase == 0u);
            PPR_TEST_ASSERT(not draw(true).m_reset);
        }

        test_app.setGridRenderTuning({.m_subsurface_strength = 0.0f});
        const auto scattering_off = draw(true);
        PPR_TEST_ASSERT(scattering_off.m_established and scattering_off.m_reset and scattering_off.m_phase == 0u);
        PPR_TEST_ASSERT(not draw(true).m_reset);

        test_app.setGridRenderTuning({});
        const auto scattering_on = draw(true);
        PPR_TEST_ASSERT(scattering_on.m_established and scattering_on.m_reset and scattering_on.m_phase == 0u);
        PPR_TEST_ASSERT(not draw(true).m_reset);

        test_app.setGridRenderTuning({.m_dispersion_strength = 0.0f});
        const auto dispersion_off = draw(true);
        PPR_TEST_ASSERT(dispersion_off.m_established and dispersion_off.m_reset and dispersion_off.m_phase == 0u);
        PPR_TEST_ASSERT(not draw(true).m_reset);

        test_app.setGridRenderTuning({});
        const auto dispersion_on = draw(true);
        PPR_TEST_ASSERT(dispersion_on.m_established and dispersion_on.m_reset and dispersion_on.m_phase == 0u);
        PPR_TEST_ASSERT(not draw(true).m_reset);

        test_app.setGridRenderTuning({.m_rim_reach = 0.0f});
        const auto rim_off = draw(true);
        PPR_TEST_ASSERT(rim_off.m_established and rim_off.m_reset and rim_off.m_phase == 0u);
        PPR_TEST_ASSERT(not draw(true).m_reset);

        torn_down = true;
        PPR_TEST_ASSERT(not test_app.teardown());
    };

    PPR_UNIT_TEST (editor_ambiguous_resolve_quarantines_and_teardown_recovers, UnitTest::fork) {
        SettlementEditorApp test_app{std::span<const char *const>{}};
        PPR_TEST_ASSERT(not test_app.boot());
        bool torn_down = false;
        PPR_DEFER {
            if (not torn_down) {
                std::ignore = test_app.teardown();
            }
        };

        Renderer &renderer = test_app.getRenderer();
        constexpr auto frame_delta = std::chrono::milliseconds{16};

        test_app.presentInitialFrame();
        const FenceCompletionValue first_scene = stageValue(*test_app.m_last_result, kRenderStageScene);

        // Stage A accepted, stage B possibly executed: the frame reports the
        // ambiguity, commits no B value and stops admission.
        test_app.injectStageFailure(kRenderStageResolve);
        GridPass::GridStagedFrame retained{};
        retained.m_retain_content = true;
        test_app.submitGridStage(std::move(retained));
        PPR_TEST_ASSERT(not test_app.tick(frame_delta));
        // The ambiguous submit's error propagates out of the frame (the run
        // boundary latches the quarantine); the settlement matrix still
        // reports which stage was accepted and which one is ambiguous.
        PPR_TEST_ASSERT(test_app.draw() != std::error_code{});
        PPR_TEST_ASSERT(test_app.m_last_result.has_value());
        const RenderFrameResult ambiguous = *test_app.m_last_result;
        PPR_TEST_ASSERT(ambiguous.m_submit_possibly_executed);
        PPR_TEST_ASSERT(ambiguous.m_stages[kRenderStageScene].m_settlement == FrameSettlement::kSubmitted);
        PPR_TEST_ASSERT(ambiguous.m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kSubmitFailed);
        PPR_TEST_ASSERT(ambiguous.m_stages[kRenderStageResolve].m_submission == kFenceValueNone);
        PPR_TEST_ASSERT(ambiguous.m_submit_value == ambiguous.m_stages[kRenderStageScene].m_submission);
        PPR_TEST_ASSERT(ambiguous.m_submit_value > first_scene);
        PPR_TEST_ASSERT(ambiguous.m_stages[kRenderStagePresent].m_settlement == FrameSettlement::kRejected);
        // C is never attempted after the ambiguity: no later renderer call may
        // overwrite the ambiguous settlement or advance the frontier, and no
        // retained-picture selection runs outside a submission.
        PPR_TEST_ASSERT(renderer.lastSubmitSettlement() == FrameSettlement::kSubmitFailed);
        PPR_TEST_ASSERT(renderer.lastSubmittedFenceValue() == ambiguous.m_submit_value);
        PPR_TEST_ASSERT(renderer.checkFrameAdmission() == std::make_error_code(std::errc::state_not_recoverable));

        // Dependent passes keep their quarantined storage; teardown proves
        // idle and reports the first cleanup result.
        PPR_TEST_ASSERT(not test_app.teardown());
        torn_down = true;

        SettlementEditorApp successor{std::span<const char *const>{}};
        PPR_TEST_ASSERT(not successor.boot());
        PPR_DEFER {
            std::ignore = successor.teardown();
        };
        PPR_TEST_ASSERT(not successor.getRenderer().checkFrameAdmission());
        successor.presentInitialFrame();
    };
    // ------------------------------------------------------------------
    // ambiguity at the first and last stages, and the injection seam
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (editor_ambiguous_scene_stops_before_resolve_and_present, UnitTest::fork) {
        SettlementEditorApp test_app{std::span<const char *const>{}};
        PPR_TEST_ASSERT(not test_app.boot());
        bool torn_down = false;
        PPR_DEFER {
            if (not torn_down) {
                std::ignore = test_app.teardown();
            }
        };

        Renderer &renderer = test_app.getRenderer();
        constexpr auto frame_delta = std::chrono::milliseconds{16};

        test_app.presentInitialFrame();
        const FenceCompletionValue before = renderer.lastSubmittedFenceValue();

        test_app.injectStageFailure(kRenderStageScene);
        PPR_TEST_ASSERT(not test_app.tick(frame_delta));
        PPR_TEST_ASSERT(test_app.draw() != std::error_code{});
        PPR_TEST_ASSERT(test_app.m_last_result.has_value());
        const RenderFrameResult ambiguous = *test_app.m_last_result;
        PPR_TEST_ASSERT(ambiguous.m_submit_possibly_executed);
        PPR_TEST_ASSERT(not ambiguous.m_presented);
        PPR_TEST_ASSERT(ambiguous.m_stages[kRenderStageScene].m_settlement == FrameSettlement::kSubmitFailed);
        PPR_TEST_ASSERT(ambiguous.m_stages[kRenderStageScene].m_submission == kFenceValueNone);
        PPR_TEST_ASSERT(ambiguous.m_submit_value == kFenceValueNone);
        // B and C were never reached: no error, no value, rejected default.
        PPR_TEST_ASSERT(ambiguous.m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kRejected);
        PPR_TEST_ASSERT(not ambiguous.m_stages[kRenderStageResolve].m_error);
        PPR_TEST_ASSERT(ambiguous.m_stages[kRenderStagePresent].m_settlement == FrameSettlement::kRejected);
        PPR_TEST_ASSERT(not ambiguous.m_stages[kRenderStagePresent].m_error);
        // No later renderer call ran: the ambiguous settlement and frontier
        // still stand.
        PPR_TEST_ASSERT(renderer.lastSubmitSettlement() == FrameSettlement::kSubmitFailed);
        PPR_TEST_ASSERT(renderer.lastSubmittedFenceValue() == before);
        PPR_TEST_ASSERT(renderer.checkFrameAdmission() == std::make_error_code(std::errc::state_not_recoverable));

        PPR_TEST_ASSERT(not test_app.teardown());
        torn_down = true;
    };

    PPR_UNIT_TEST (editor_retries_surface_capture_after_preacquire_capacity_miss, UnitTest::fork) {
        SettlementEditorApp test_app{std::span<const char *const>{}};
        PPR_TEST_ASSERT(not test_app.enableSurfaceReadbackAtStartup());
        PPR_TEST_ASSERT(not test_app.boot());
        PPR_DEFER {
            std::ignore = test_app.teardown();
        };
        test_app.presentInitialFrame();

        Renderer &renderer = test_app.getRenderer();
        const auto rhi = test_app.getServices().get<IRhiService>();
        PPR_TEST_ASSERT(rhi.isValid());
        rhi::ComPtr<rhi::ITexture> filler;
        holdCreditsLeaving(renderer, rhi->getDevice(), 2u, filler);
        PPR_TEST_ASSERT(not test_app.requestFrameCapture());

        constexpr auto frame_delta = std::chrono::milliseconds{16};
        PPR_TEST_ASSERT(not test_app.tick(frame_delta));
        retainEditorTerrain(test_app);
        PPR_TEST_ASSERT(not test_app.draw());
        PPR_TEST_ASSERT(test_app.m_last_result.has_value());
        const auto &missed = *test_app.m_last_result;
        PPR_TEST_ASSERT(missed.m_stages[kRenderStageScene].m_settlement == FrameSettlement::kSubmitted);
        PPR_TEST_ASSERT(missed.m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kSubmitted);
        PPR_TEST_ASSERT(missed.m_stages[kRenderStagePresent].m_error == std::errc::device_or_resource_busy);
        PPR_TEST_ASSERT(not missed.m_surface_capture_attempted);
        PPR_TEST_ASSERT(not missed.m_surface_capture_error);

        releaseCredits(renderer, filler);
        test_app.drawAfterClientProvisioning([&] { retainEditorTerrain(test_app); });
        const auto &captured = *test_app.m_last_result;
        PPR_TEST_ASSERT(captured.m_presented and captured.m_surface_capture_attempted);
        PPR_TEST_ASSERT(not captured.m_surface_capture_error and captured.m_surface_pixels);
        PPR_TEST_ASSERT(captured.m_surface_pixels->m_submission == captured.m_stages[kRenderStagePresent].m_submission);
    };

    PPR_UNIT_TEST (editor_ambiguous_present_keeps_scene_and_resolve_values, UnitTest::fork) {
        SettlementEditorApp test_app{std::span<const char *const>{}};
        PPR_TEST_ASSERT(not test_app.boot());
        bool torn_down = false;
        PPR_DEFER {
            if (not torn_down) {
                std::ignore = test_app.teardown();
            }
        };

        Renderer &renderer = test_app.getRenderer();
        constexpr auto frame_delta = std::chrono::milliseconds{16};

        test_app.presentInitialFrame();

        test_app.injectStageFailure(kRenderStagePresent);
        PPR_TEST_ASSERT(not test_app.tick(frame_delta));
        PPR_TEST_ASSERT(test_app.draw() != std::error_code{});
        PPR_TEST_ASSERT(test_app.m_last_result.has_value());
        const RenderFrameResult ambiguous = *test_app.m_last_result;
        PPR_TEST_ASSERT(ambiguous.m_submit_possibly_executed);
        PPR_TEST_ASSERT(not ambiguous.m_presented);
        PPR_TEST_ASSERT(ambiguous.m_stages[kRenderStageScene].m_settlement == FrameSettlement::kSubmitted);
        PPR_TEST_ASSERT(ambiguous.m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kSubmitted);
        PPR_TEST_ASSERT(ambiguous.m_stages[kRenderStagePresent].m_settlement == FrameSettlement::kSubmitFailed);
        PPR_TEST_ASSERT(ambiguous.m_stages[kRenderStagePresent].m_submission == kFenceValueNone);
        // A and B stand; C committed no value of its own and the aggregate is
        // the accepted resolve.
        PPR_TEST_ASSERT(ambiguous.m_submit_value == ambiguous.m_stages[kRenderStageResolve].m_submission);
        PPR_TEST_ASSERT(
            ambiguous.m_stages[kRenderStageScene].m_submission < ambiguous.m_stages[kRenderStageResolve].m_submission);
        PPR_TEST_ASSERT(renderer.lastSubmitSettlement() == FrameSettlement::kSubmitFailed);
        PPR_TEST_ASSERT(renderer.lastSubmittedFenceValue() == ambiguous.m_submit_value);
        PPR_TEST_ASSERT(renderer.checkFrameAdmission() == std::make_error_code(std::errc::state_not_recoverable));

        PPR_TEST_ASSERT(not test_app.teardown());
        torn_down = true;
    };

    PPR_UNIT_TEST (editor_stale_publication_without_a_picture_does_not_encode, UnitTest::fork) {
        SettlementEditorApp test_app{std::span<const char *const>{}};
        PPR_TEST_ASSERT(not test_app.boot());
        bool torn_down = false;
        PPR_DEFER {
            if (not torn_down) {
                std::ignore = test_app.teardown();
            }
        };

        Renderer &renderer = test_app.getRenderer();
        constexpr auto frame_delta = std::chrono::milliseconds{16};

        safe_ptr<IRhiService> rhi = test_app.getServices().get<IRhiService>();
        PPR_TEST_ASSERT(rhi.isValid());
        const auto makeViewBuffer = [&](const u32 stride) {
            rhi::BufferDesc description{};
            description.size = stride;
            description.elementSize = stride;
            description.memoryType = rhi::MemoryType::DeviceLocal;
            description.usage = rhi::BufferUsage::ShaderResource;
            description.defaultState = rhi::ResourceState::ShaderResource;
            rhi::ComPtr<rhi::IBuffer> buffer;
            PPR_TEST_ASSERT(
                not make_error_code(rhi->getDevice().createBuffer(description, nullptr, buffer.writeRef())));
            return buffer;
        };

        auto live = std::make_shared<std::atomic<u64>>(1u);
        GridParticleGpuView view{};
        view.m_numerical = makeViewBuffer(kGridParticleNumericalStride);
        view.m_readonly = makeViewBuffer(kGridParticleReadonlyStride);
        view.m_live_epoch = live;
        view.m_world = test_app.getGridPass().activeWorldIdentity();
        view.m_device_epoch = 1u;
        view.m_publication = 1u;
        view.m_terrain_revision = 1u;
        view.m_joint_tick = 1u;
        view.m_origin = 3.0;
        PPR_TEST_ASSERT(view.current());

        GridPass::GridStagedFrame staged{};
        staged.m_retain_content = true;
        staged.m_gpu_particles = view;
        staged.m_ack_seed = 7u;
        staged.m_ack_chunk_ids.push_back(3u);
        staged.m_ack_revisions.push_back(11u);
        test_app.submitGridStage(std::move(staged));

        // The publisher released a newer epoch after this packet was captured
        // but before the owner lane encodes it. There is no compatible B
        // or complete released scene in this editor yet.
        live->store(2u, std::memory_order_release);
        const FenceCompletionValue before = renderer.lastSubmittedFenceValue();
        PPR_TEST_ASSERT(not test_app.tick(frame_delta));
        PPR_TEST_ASSERT(not test_app.draw());
        PPR_TEST_ASSERT(test_app.m_last_result.has_value());
        const RenderFrameResult stale = *test_app.m_last_result;

        PPR_TEST_ASSERT(stale.m_dropped);
        PPR_TEST_ASSERT(not stale.m_error);
        PPR_TEST_ASSERT(not stale.m_submit_possibly_executed);
        PPR_TEST_ASSERT(not stale.m_presented and not stale.m_scene_source);
        PPR_TEST_ASSERT(stale.m_submit_value == kFenceValueNone);
        PPR_TEST_ASSERT(renderer.lastSubmittedFenceValue() == before);
        PPR_TEST_ASSERT(not stale.m_grid_staging_applied and not stale.m_grid_stage_applied);

        // The rejected view never reached the pass, even as a hold.
        GridPass &grid = test_app.getGridPass();
        PPR_TEST_ASSERT(grid.particlePresentationForTest() == EParticlePresentation::seeds);
        PPR_TEST_ASSERT(grid.particleHoldAttemptsForTest() == 0u);
        PPR_TEST_ASSERT(grid.particlePackEncodesForTest() == 0u);
        PPR_TEST_ASSERT(grid.particleBuffersForTest() == std::array<rhi::IBuffer *, 3u>{});
        PPR_TEST_ASSERT(not grid.activeParticlePresentation().has_value());

        // The consumption ack rides the non-applied slot: the payload stays
        // pending for a fresh coherent packet.
        PPR_TEST_ASSERT(stale.m_grid_ack_seed == 7u);
        PPR_TEST_ASSERT(stale.gridAckChunkIds().size() == 1u and stale.gridAckChunkIds()[0] == 3u);
        PPR_TEST_ASSERT(stale.gridAckRevisions().size() == 1u and stale.gridAckRevisions()[0] == 11u);

        // A held publication never quarantines the editor.
        PPR_TEST_ASSERT(renderer.checkFrameAdmission() == std::error_code{});

        // The view's buffers are device children: release them before the
        // editor's RHI shutdown proves there are no live devices.
        view = GridParticleGpuView{};
        live.reset();
        rhi.reset();
        PPR_TEST_ASSERT(not test_app.teardown());
        torn_down = true;
    };

    PPR_UNIT_TEST (editor_world_activation_expires_a_held_publication, UnitTest::fork) {
        SettlementEditorApp test_app{std::span<const char *const>{}};
        PPR_TEST_ASSERT(not test_app.boot());
        bool torn_down = false;
        PPR_DEFER {
            if (not torn_down) {
                std::ignore = test_app.teardown();
            }
        };

        constexpr auto frame_delta = std::chrono::milliseconds{16};
        GridPass &grid = test_app.getGridPass();

        // Enter the hold without any retained rows: the publication exists but
        // its epoch moved on, so the pass installs nothing and holds.
        auto live = std::make_shared<std::atomic<u64>>(1u);
        GridParticleGpuView superseded{};
        superseded.m_live_epoch = live;
        superseded.m_device_epoch = 2u;
        superseded.m_world = grid.activeWorldIdentity();
        PPR_TEST_ASSERT(not superseded.current());
        PPR_TEST_ASSERT(grid.gpuParticleFrameCurrent(superseded));
        PPR_TEST_ASSERT(not grid.applyGpuParticleView(superseded));
        PPR_TEST_ASSERT(grid.particlePresentationForTest() == EParticlePresentation::held);
        PPR_TEST_ASSERT(not grid.activeParticlePresentation().has_value());

        // One retained frame counts the held preparation; nothing is packed. The
        // renderer's presentation cache is invalidated mid-frame (between update
        // and the particle preparation) to prove the hold does not depend on it.
        test_app.drawAfterClientProvisioning([&] {
            retainEditorTerrain(test_app);
            grid.clearCache();
        });
        PPR_TEST_ASSERT(test_app.m_last_result.has_value());
        PPR_TEST_ASSERT(not test_app.m_last_result->m_error and not test_app.m_last_result->m_dropped);
        PPR_TEST_ASSERT(grid.particleHoldAttemptsForTest() == 1u);
        PPR_TEST_ASSERT(grid.particlePresentationForTest() == EParticlePresentation::held);
        PPR_TEST_ASSERT(grid.particlePackEncodesForTest() == 0u);
        PPR_TEST_ASSERT(grid.particleBuffersForTest() == std::array<rhi::IBuffer *, 3u>{});

        // A world event expires the hold: the presentation state, the retained
        // storage and the hold counter are world-scoped, so the activated world
        // starts from `seeds` with nothing retained and no error.
        replaceEditorWorld(test_app);
        PPR_TEST_ASSERT(grid.activeWorldIdentity().m_job_id == 1u);
        PPR_TEST_ASSERT(grid.particlePresentationForTest() == EParticlePresentation::seeds);
        PPR_TEST_ASSERT(grid.particleHoldAttemptsForTest() == 0u);
        PPR_TEST_ASSERT(grid.particleBuffersForTest() == std::array<rhi::IBuffer *, 3u>{});
        PPR_TEST_ASSERT(not grid.activeParticlePresentation().has_value());

        // The next frame draws no particles and does not re-enter the hold. The
        // retained stage skips terrain re-staging, which would otherwise have to
        // match the newly activated world's catalog fingerprint.
        retainEditorTerrain(test_app);
        PPR_TEST_ASSERT(not test_app.tick(frame_delta));
        PPR_TEST_ASSERT(not test_app.draw());
        PPR_TEST_ASSERT(test_app.m_last_result.has_value());
        PPR_TEST_ASSERT(not test_app.m_last_result->m_error and not test_app.m_last_result->m_dropped);
        PPR_TEST_ASSERT(grid.particleHoldAttemptsForTest() == 0u);
        PPR_TEST_ASSERT(grid.particlePackEncodesForTest() == 0u);

        live.reset();
        PPR_TEST_ASSERT(not test_app.teardown());
        torn_down = true;
    };

    PPR_UNIT_TEST (editor_armed_resolve_failure_is_discarded_when_the_scene_is_rejected, UnitTest::fork) {
        SettlementEditorApp test_app{std::span<const char *const>{}};
        PPR_TEST_ASSERT(not test_app.boot());
        bool torn_down = false;
        PPR_DEFER {
            if (not torn_down) {
                std::ignore = test_app.teardown();
            }
        };

        Renderer &renderer = test_app.getRenderer();
        constexpr auto frame_delta = std::chrono::milliseconds{16};
        safe_ptr<IRhiService> rhi = test_app.getServices().get<IRhiService>();
        PPR_TEST_ASSERT(rhi.isValid());

        test_app.presentInitialFrame();

        // No credit is free: A is definitely rejected and the armed B
        // injection is never reached.
        rhi::ComPtr<rhi::ITexture> filler{};
        holdCreditsLeaving(renderer, rhi->getDevice(), 0u, filler);
        test_app.injectStageFailure(kRenderStageResolve);
        retainEditorTerrain(test_app);
        PPR_TEST_ASSERT(not test_app.tick(frame_delta));
        PPR_TEST_ASSERT(not test_app.draw());
        PPR_TEST_ASSERT(test_app.m_last_result.has_value());
        const RenderFrameResult refused = *test_app.m_last_result;
        PPR_TEST_ASSERT(not refused.m_error);
        PPR_TEST_ASSERT(not refused.m_submit_possibly_executed);
        PPR_TEST_ASSERT(refused.m_stages[kRenderStageScene].m_settlement == FrameSettlement::kRejected);
        PPR_TEST_ASSERT(refused.m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kRejected);
        PPR_TEST_ASSERT(refused.m_submit_value == kFenceValueNone);
        releaseCredits(renderer, filler);

        // The injection was consumed by the refused frame: this frame reaches
        // B normally, with no quarantine and no stale ambiguous submission.
        retainEditorTerrain(test_app);
        PPR_TEST_ASSERT(not test_app.tick(frame_delta));
        PPR_TEST_ASSERT(not test_app.draw());
        PPR_TEST_ASSERT(test_app.m_last_result.has_value());
        const RenderFrameResult recovered = *test_app.m_last_result;
        PPR_TEST_ASSERT(not recovered.m_error);
        PPR_TEST_ASSERT(not recovered.m_submit_possibly_executed);
        PPR_TEST_ASSERT(recovered.m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kSubmitted);
        PPR_TEST_ASSERT(recovered.m_presented);
        PPR_TEST_ASSERT(renderer.checkFrameAdmission() == std::error_code{});

        rhi.reset();
        PPR_TEST_ASSERT(not test_app.teardown());
        torn_down = true;
    };

    // ------------------------------------------------------------------
    // review focus: rejection after A across a resize and world replacement
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (editor_review_focus_keeps_old_screen_role_until_accepted_resolve, UnitTest::fork) {
        SettlementEditorApp test_app{std::span<const char *const>{}};
        PPR_TEST_ASSERT(not test_app.boot());
        bool torn_down = false;
        PPR_DEFER {
            if (not torn_down) {
                std::ignore = test_app.teardown();
            }
        };

        Renderer &renderer = test_app.getRenderer();
        constexpr auto frame_delta = std::chrono::milliseconds{16};
        safe_ptr<IRhiService> rhi = test_app.getServices().get<IRhiService>();
        safe_ptr<IWindowService> windows = test_app.getServices().get<IWindowService>();
        PPR_TEST_ASSERT(rhi.isValid() and windows.isValid());

        // P=1 keeps the resolved extent equal to the framebuffer.
        test_app.setPostProcessSettings(PostProcessSettings{}, 1u);

        // Frame 1: an accepted, presented screen role for the initial world.
        test_app.drawAfterClientProvisioning([&] { stageEditorChunk(test_app); });
        PPR_TEST_ASSERT(test_app.m_last_result.has_value() and test_app.m_last_result->m_presented);
        const GridWorldIdentity old_world = test_app.getGridPass().activeWorldIdentity();
        const auto old_exposure = test_app.getPostProcessPassForTest().exposureRoleForTest();
        PPR_TEST_ASSERT(old_exposure.m_valid and old_exposure.m_world == old_world);
        const u32 old_phase = test_app.getReconstructionPassForTest().acceptedPhaseForTest();
        const u32 old_index = test_app.getReconstructionPassForTest().historyIndexForTest();
        PPR_TEST_ASSERT(test_app.getReconstructionPassForTest().historyWorldForTest() == old_world);
        SharedWindow main_window = windows->getMainWindow();
        PPR_TEST_ASSERT(main_window.isValid());

        // Validate the resized surface before reserving credits. The held
        // credits must reject B, not the pre-stage surface rebuild.
        PPR_TEST_ASSERT(not renderer.waitForFenceValue(renderer.lastSubmittedFenceValue()));
        PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
        resizeEditorWindow(*windows, *main_window, int2{1281, 721});
        PPR_TEST_ASSERT(not renderer.provisionFrameSurface({
            .m_handle = main_window->m_handle,
            .m_native = main_window->m_native,
            .m_display = main_window->m_display,
            .m_framebuffer_size = main_window->m_framebuffer_size,
            .m_title = main_window->m_title,
        }));

        rhi::ComPtr<rhi::ITexture> filler{};
        holdCreditsLeaving(renderer, rhi->getDevice(), 1u, filler);
        replaceEditorWorld(test_app);
        PPR_TEST_ASSERT(renderer.outstandingFrameCount() > 0u);

        retainEditorTerrain(test_app);
        PPR_TEST_ASSERT(not test_app.tick(frame_delta));
        PPR_TEST_ASSERT(not test_app.draw());
        PPR_TEST_ASSERT(test_app.m_last_result.has_value());
        const RenderFrameResult rejected = *test_app.m_last_result;
        PPR_TEST_ASSERT(not rejected.m_error);
        PPR_TEST_ASSERT(not rejected.m_presented);
        PPR_TEST_ASSERT(not rejected.m_submit_possibly_executed);
        PPR_TEST_ASSERT(rejected.m_stages[kRenderStageScene].m_settlement == FrameSettlement::kSubmitted);
        PPR_TEST_ASSERT(rejected.m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kRejected);
        PPR_TEST_ASSERT(
            rejected.m_stages[kRenderStageResolve].m_error == std::make_error_code(std::errc::device_or_resource_busy));
        PPR_TEST_ASSERT(rejected.m_stages[kRenderStagePresent].m_settlement == FrameSettlement::kRejected);
        // The aggregate is A's ACTUAL value: the same value the renderer last
        // accepted, never none and never a stale present/C value.
        PPR_TEST_ASSERT(rejected.m_submit_value == rejected.m_stages[kRenderStageScene].m_submission);
        PPR_TEST_ASSERT(rejected.m_submit_value == renderer.lastSubmittedFenceValue());
        PPR_TEST_ASSERT(renderer.outstandingFrameCount() > 0u);

        // A's lighting phase commit for the replacement world remains (exactly
        // one accepted attempt) even though B was rejected.
        const WorldLightingPass *const lighting = test_app.getGridPass().activeWorldLightingForTest();
        PPR_TEST_ASSERT(lighting != nullptr);
        PPR_TEST_ASSERT(lighting->acceptedFrameForTest() == 1u);

        // The screen role is still the old world until a later accepted B:
        // exposure role, history role/phase/index and the old retained picture
        // are untouched (old resources retained).
        const auto held_exposure = test_app.getPostProcessPassForTest().exposureRoleForTest();
        PPR_TEST_ASSERT(held_exposure.m_valid);
        PPR_TEST_ASSERT(held_exposure.m_world == old_world);
        PPR_TEST_ASSERT(held_exposure.m_slot == old_exposure.m_slot);
        PPR_TEST_ASSERT(held_exposure.m_active_baseline == old_exposure.m_active_baseline);
        const auto &held_reconstruction = test_app.getReconstructionPassForTest();
        PPR_TEST_ASSERT(held_reconstruction.historyWorldForTest() == old_world);
        PPR_TEST_ASSERT(held_reconstruction.acceptedPhaseForTest() == old_phase);
        PPR_TEST_ASSERT(held_reconstruction.historyIndexForTest() == old_index);
        PPR_TEST_ASSERT(rejected.m_presented_picture_generation == kFenceValueNone);

        // Release everything: a later accepted B presents the replacement world
        // and then, and only then, moves the screen role.
        releaseCredits(renderer, filler);
        bool presented = false;
        for (u32 attempt = 0u; attempt < 5u and not presented; ++attempt) {
            retainEditorTerrain(test_app);
            PPR_TEST_ASSERT(not test_app.tick(frame_delta));
            PPR_TEST_ASSERT(not test_app.draw());
            PPR_TEST_ASSERT(test_app.m_last_result.has_value());
            PPR_TEST_ASSERT(not test_app.m_last_result->m_error);
            presented = test_app.m_last_result->m_presented;
        }
        PPR_TEST_ASSERT(presented);
        PPR_TEST_ASSERT(test_app.m_last_result->m_presented_grid.m_job_id == 1u);
        const GridWorldIdentity new_world = test_app.getGridPass().activeWorldIdentity();
        PPR_TEST_ASSERT(new_world.m_job_id == 1u);
        const auto new_exposure = test_app.getPostProcessPassForTest().exposureRoleForTest();
        PPR_TEST_ASSERT(new_exposure.m_valid and new_exposure.m_world == new_world);
        PPR_TEST_ASSERT(new_exposure.m_active_baseline > old_exposure.m_active_baseline);
        PPR_TEST_ASSERT(test_app.getReconstructionPassForTest().historyEstablishedForTest());
        PPR_TEST_ASSERT(test_app.getReconstructionPassForTest().historyWorldForTest() == new_world);
        // Every recovery attempt that reached acceptance committed one more
        // scene attempt; the rejected frame above committed exactly one.
        PPR_TEST_ASSERT(lighting->acceptedFrameForTest() > 1u);

        // Service/window borrows never outlive teardown.
        main_window.reset();
        windows.reset();
        rhi.reset();
        PPR_TEST_ASSERT(not test_app.teardown());
        torn_down = true;
    };

} // namespace pP::tests::detail::WorldLightingSettlement

namespace pP::tests {
    // ------------------------------------------------------------------
    // A/B/C settlement suite
    // ------------------------------------------------------------------

    const UnitTest &world_lighting_settlementTests() noexcept {
        static const UnitTest group = UnitTest::Named("world_lighting_settlement") / [](UnitTest::IRun &run) {
            run.recurse({
                detail::WorldLightingSettlement::render_stage_result_is_value_only_ordered_and_aggregated,
                detail::WorldLightingSettlement::credit_bound_covers_two_logical_frames_of_three_stages,
                detail::WorldLightingSettlement::three_ordered_submissions_settle_one_value_each,
                detail::WorldLightingSettlement::capacity_busy_later_stage_keeps_the_earlier_accepted_value,
                detail::WorldLightingSettlement::ambiguous_submit_quarantines_and_stops_admission,
                detail::WorldLightingSettlement::accepted_scene_commits_lighting_once_and_discard_commits_nothing,
                detail::WorldLightingSettlement::held_publication_keeps_the_last_accepted_lighting_attempt,
                detail::WorldLightingSettlement::hold_after_discard_uses_accepted_light_and_palette_owners,
                detail::WorldLightingSettlement::world_retirement_waits_for_inspection_reader,
                detail::WorldLightingSettlement::stale_publication_epoch_is_rejected_before_encode,
                detail::WorldLightingSettlement::picture_source_priority_table_and_sealed_zoom,
                detail::WorldLightingSettlement::rejected_resolve_preserves_exposure_and_retained_picture,
                detail::WorldLightingSettlement::editor_builds_identical_offers_for_inline_and_worker,
                detail::WorldLightingSettlement::editor_publishes_colony_slab_install_and_native_edit,
                detail::WorldLightingSettlement::editor_reports_the_accepted_upsampling_state_across_switches,
                detail::WorldLightingSettlement::
                    editor_particle_target_oom_skips_and_recovers_without_reusing_old_surface,
                detail::WorldLightingSettlement::editor_scene_survives_a_rejected_resolve_and_settles_its_fence,
                detail::WorldLightingSettlement::editor_inspection_stamp_matches_submitted_world_camera_and_revision,
                detail::WorldLightingSettlement::editor_mid_history_edits_do_not_reset_or_contaminate,
                detail::WorldLightingSettlement::editor_probe_filter_switch_resets_incompatible_screen_history,
                detail::WorldLightingSettlement::editor_ambiguous_resolve_quarantines_and_teardown_recovers,
                detail::WorldLightingSettlement::lighting_status_failure_is_observed_at_pass_shutdown,
                detail::WorldLightingSettlement::accepted_resolve_commits_history_and_exposure_exactly_once,
                detail::WorldLightingSettlement::editor_ambiguous_scene_stops_before_resolve_and_present,
                detail::WorldLightingSettlement::editor_retries_surface_capture_after_preacquire_capacity_miss,
                detail::WorldLightingSettlement::editor_ambiguous_present_keeps_scene_and_resolve_values,
                detail::WorldLightingSettlement::editor_stale_publication_without_a_picture_does_not_encode,
                detail::WorldLightingSettlement::editor_world_activation_expires_a_held_publication,
                detail::WorldLightingSettlement::editor_armed_resolve_failure_is_discarded_when_the_scene_is_rejected,
                detail::WorldLightingSettlement::editor_review_focus_keeps_old_screen_role_until_accepted_resolve,
            });
        };
        return group;
    }

    const UnitTest &world_lighting_settlement_coreTests() noexcept {
        static const UnitTest group = UnitTest::Named("world_lighting_settlement_core") / [](UnitTest::IRun &run) {
            run.recurse({
                detail::WorldLightingSettlement::render_stage_result_is_value_only_ordered_and_aggregated,
                detail::WorldLightingSettlement::credit_bound_covers_two_logical_frames_of_three_stages,
                detail::WorldLightingSettlement::three_ordered_submissions_settle_one_value_each,
                detail::WorldLightingSettlement::capacity_busy_later_stage_keeps_the_earlier_accepted_value,
                detail::WorldLightingSettlement::ambiguous_submit_quarantines_and_stops_admission,
                detail::WorldLightingSettlement::world_staging_publish_hold_and_reject_contracts,
                detail::WorldLightingSettlement::hold_after_discard_uses_accepted_light_and_palette_owners,
                detail::WorldLightingSettlement::world_retirement_waits_for_inspection_reader,
                detail::WorldLightingSettlement::picture_source_priority_table_and_sealed_zoom,
                detail::WorldLightingSettlement::rejected_resolve_preserves_exposure_and_retained_picture,
                detail::WorldLightingSettlement::accepted_resolve_commits_history_and_exposure_exactly_once,
                detail::WorldLightingSettlement::editor_ambiguous_resolve_quarantines_and_teardown_recovers,
            });
        };
        return group;
    }
} // namespace pP::tests
