module;
#include "pP/UnitTest.h"
#include <cstring>
#include <slang.h>
module engine.tests.app;

import engine.core;
import engine.app;
import engine.image;
import engine.math;
import engine.mesh;
import engine.rhi;
import engine.shader;
import std;

#include "pP/TestImageMipFixture.h"
#include "../DisplayCH.TestSupport.h"

namespace pP::tests::detail {
    // ------------------------------------------------------------------
    // reconstruction: independent CPU lattice and temporal oracle
    // ------------------------------------------------------------------

    namespace Reconstruction {
        PPR_DEFINE_LOG_CATEGORY(ReconstructionTest, info, none)

        [[nodiscard]] constexpr bool same(const int2 left, const int2 right) noexcept {
            return left.x == right.x and left.y == right.y;
        }

        [[nodiscard]] constexpr bool same(const float2 left, const float2 right) noexcept {
            return left.x == right.x and left.y == right.y;
        }

        void assertClose(const float3 actual, const float3 expected, const float tolerance) {
            PPR_TEST_ASSERT(std::abs(actual.x - expected.x) <= tolerance);
            PPR_TEST_ASSERT(std::abs(actual.y - expected.y) <= tolerance);
            PPR_TEST_ASSERT(std::abs(actual.z - expected.z) <= tolerance);
        }

        namespace Oracle {
            // Standard 4x pattern in raster top-left coordinates, sample-index
            // order. Node (1,0) is sample 0 at (3/8,1/8), and so on.
            const int2 kSceneCrop{1, 1};
            const std::array<float2, 4> kSamplePositions{
                float2{3.0f / 8.0f, 1.0f / 8.0f}, float2{7.0f / 8.0f, 3.0f / 8.0f}, float2{1.0f / 8.0f, 5.0f / 8.0f},
                float2{5.0f / 8.0f, 7.0f / 8.0f}};

            struct Sample {
                int2 m_pixel{0, 0};
                u32 m_index{};
            };

            // Mango vectors have a user-provided empty default constructor, so
            // their components are only defined with explicit values.
            struct Value {
                float3 m_color{0.0f, 0.0f, 0.0f};
                float3 m_minimum{0.0f, 0.0f, 0.0f};
                float3 m_maximum{0.0f, 0.0f, 0.0f};
            };

            [[nodiscard]] i32 floorDiv(const i32 value, const i32 divisor) noexcept {
                i32 quotient = value / divisor;
                const i32 remainder = value % divisor;
                if (remainder != 0 and ((remainder < 0) != (divisor < 0))) {
                    --quotient;
                }

                return quotient;
            }

            [[nodiscard]] i32 floorMod(const i32 value, const i32 divisor) noexcept {
                i32 remainder = value % divisor;
                if (remainder != 0 and ((remainder < 0) != (divisor < 0))) {
                    remainder += divisor;
                }

                return remainder;
            }

            // Geometric known-node test: a node is known when its absolute
            // quarter-pixel position equals one of the four sample positions
            // inside its containing source pixel. This does not use the
            // shader's residue tables or left/up formulas.
            [[nodiscard]] u32 knownIndex(const int2 node) noexcept {
                const int2 pixel{floorDiv(node.x, 4), floorDiv(node.y, 4)};
                const float2 absolute{
                    (static_cast<float>(node.x) + 0.5f) * 0.25f, (static_cast<float>(node.y) + 0.5f) * 0.25f};
                for (u32 index = 0u; index < kSamplePositions.size(); ++index) {
                    const float2 expected = float2{
                        static_cast<float>(pixel.x) + kSamplePositions[index].x,
                        static_cast<float>(pixel.y) + kSamplePositions[index].y};
                    if (std::abs(absolute.x - expected.x) <= 1.0e-6f and std::abs(absolute.y - expected.y) <= 1.0e-6f) {
                        return index;
                    }
                }

                return 4u;
            }

            [[nodiscard]] std::optional<Sample> resolveKnownNode(const int2 node) noexcept {
                const u32 known = knownIndex(node);
                if (known == 4u) {
                    return std::nullopt;
                }

                return Sample{int2{floorDiv(node.x, 4), floorDiv(node.y, 4)}, known};
            }

            struct KnownNode {
                int2 m_node{0, 0};
                Sample m_sample{};
            };

            // Brute-force scan in one lattice direction until a known node is
            // found. Known nodes repeat at most every four nodes, so eight steps
            // is a strict upper bound for both positive and negative nodes.
            [[nodiscard]] std::optional<KnownNode> findNearestKnown(const int2 node, const int2 direction) noexcept {
                for (i32 step = 1; step <= 8; ++step) {
                    const int2 candidate{node.x + direction.x * step, node.y + direction.y * step};
                    if (const auto sample = resolveKnownNode(candidate)) {
                        return KnownNode{candidate, *sample};
                    }
                }

                return std::nullopt;
            }

            // One known sample and four geometric brackets for each unknown
            // node. These are signed logical positions, including overscan.
            [[nodiscard]] std::vector<Sample> requestedReferences(const int2 pixel, const float2 jitter) {
                const int2 shift{static_cast<i32>(4.0f * jitter.x), static_cast<i32>(4.0f * jitter.y)};
                const int2 base{2 * pixel.x + shift.x, 2 * pixel.y + shift.y};

                std::vector<Sample> references;
                for (i32 dy = 0; dy < 2; ++dy) {
                    for (i32 dx = 0; dx < 2; ++dx) {
                        const int2 node{base.x + dx, base.y + dy};
                        const u32 known = knownIndex(node);
                        if (known != 4u) {
                            references.push_back(Sample{int2{floorDiv(node.x, 4), floorDiv(node.y, 4)}, known});
                            continue;
                        }

                        for (const int2 &direction: {int2{-1, 0}, int2{1, 0}, int2{0, -1}, int2{0, 1}}) {
                            const auto bracket = findNearestKnown(node, direction);
                            PPR_TEST_ASSERT(bracket.has_value());
                            references.push_back(bracket->m_sample);
                        }
                    }
                }

                return references;
            }

            [[nodiscard]] std::size_t sampleIndex(
                const int2 raster_extent, const int2 pixel, const u32 sample) noexcept {
                return (static_cast<std::size_t>(pixel.y) * static_cast<std::size_t>(raster_extent.x) +
                           static_cast<std::size_t>(pixel.x)) *
                           kSamplePositions.size() +
                       sample;
            }

            [[nodiscard]] float3 loadSample(
                const std::span<const float3> samples, const int2 raster_extent, const Sample &sample) {
                const int2 physical = sample.m_pixel + kSceneCrop;
                PPR_TEST_ASSERT(physical.x >= 0 and physical.y >= 0);
                PPR_TEST_ASSERT(physical.x < raster_extent.x and physical.y < raster_extent.y);
                return samples[sampleIndex(raster_extent, physical, sample.m_index)];
            }

            [[nodiscard]] float luminance(const float3 color) noexcept {
                return 0.25f * color.x + 0.5f * color.y + 0.25f * color.z;
            }

            [[nodiscard]] std::optional<Value> reconstructNode(
                const int2 node, const std::span<const float3> samples, const int2 raster_extent) {
                if (const auto sample = resolveKnownNode(node)) {
                    const float3 color = loadSample(samples, raster_extent, *sample);
                    return Value{color, color, color};
                }

                const auto left = findNearestKnown(node, int2{-1, 0});
                const auto right = findNearestKnown(node, int2{1, 0});
                const auto up = findNearestKnown(node, int2{0, -1});
                const auto down = findNearestKnown(node, int2{0, 1});
                if (not left or not right or not up or not down) {
                    return std::nullopt;
                }

                const float3 left_color = loadSample(samples, raster_extent, left->m_sample);
                const float3 right_color = loadSample(samples, raster_extent, right->m_sample);
                const float3 up_color = loadSample(samples, raster_extent, up->m_sample);
                const float3 down_color = loadSample(samples, raster_extent, down->m_sample);

                const float horizontal = std::max(1.0e-5f, std::abs(luminance(left_color) - luminance(right_color)));
                const float vertical = std::max(1.0e-5f, std::abs(luminance(up_color) - luminance(down_color)));
                const float weight = vertical / (horizontal + vertical);
                const float3 color = weight * 0.5f * (left_color + right_color) +
                                     (1.0f - weight) * 0.5f * (up_color + down_color);
                const float3 minimum = pP::min(pP::min(left_color, right_color), pP::min(up_color, down_color));
                const float3 maximum = pP::max(pP::max(left_color, right_color), pP::max(up_color, down_color));
                return Value{color, minimum, maximum};
            }

            [[nodiscard]] std::optional<Value> reconstructResolved(
                const int2 pixel, const std::span<const float3> samples, const int2 raster_extent,
                const float2 jitter) {
                const int2 shift{static_cast<i32>(4.0f * jitter.x), static_cast<i32>(4.0f * jitter.y)};
                const int2 base{2 * pixel.x + shift.x, 2 * pixel.y + shift.y};

                float3 color{0.0f, 0.0f, 0.0f};
                float3 minimum{
                    std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
                    std::numeric_limits<float>::max()};
                float3 maximum{
                    -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(),
                    -std::numeric_limits<float>::max()};
                for (i32 dy = 0; dy < 2; ++dy) {
                    for (i32 dx = 0; dx < 2; ++dx) {
                        const auto node = reconstructNode(int2{base.x + dx, base.y + dy}, samples, raster_extent);
                        if (not node) {
                            return std::nullopt;
                        }

                        color += node->m_color;
                        minimum = pP::min(minimum, node->m_minimum);
                        maximum = pP::max(maximum, node->m_maximum);
                    }
                }

                color *= 0.25f;
                return Value{color, minimum, maximum};
            }

            [[nodiscard]] float3 probeColor(const int2 pixel, const u32 sample, const float tint) noexcept {
                const u32 r = static_cast<u32>(pixel.x * 13 + pixel.y * 7 + static_cast<i32>(sample) * 3) & 15u;
                const u32 g = static_cast<u32>(pixel.x * 5 + pixel.y * 11 + static_cast<i32>(sample) * 7 + 3) & 15u;
                const u32 b = static_cast<u32>(pixel.x * 3 + pixel.y * 2 + static_cast<i32>(sample) * 13 + 7) & 15u;
                return float3{
                    static_cast<float>(r) / 16.0f * tint, static_cast<float>(g) / 16.0f * tint,
                    static_cast<float>(b) / 16.0f * tint};
            }

            [[nodiscard]] std::vector<float3> makeProbeSamples(const int2 logical_raster, const float tint = 1.0f) {
                const int2 raster_extent = logical_raster + int2{3, 3};
                std::vector<float3> samples(
                    static_cast<std::size_t>(raster_extent.x) *
                    static_cast<std::size_t>(raster_extent.y) *
                    kSamplePositions.size());
                for (i32 y = 0; y < raster_extent.y; ++y) {
                    for (i32 x = 0; x < raster_extent.x; ++x) {
                        for (u32 sample = 0u; sample < kSamplePositions.size(); ++sample) {
                            samples[sampleIndex(raster_extent, int2{x, y}, sample)] = probeColor(
                                int2{x, y} - kSceneCrop, sample, tint);
                        }
                    }
                }

                return samples;
            }

            [[nodiscard]] float2 visibleNdc(const float2 resolved, const int2 window, const u32 pixel_scale) {
                return float2{
                    2.0f * static_cast<float>(pixel_scale) * resolved.x / static_cast<float>(window.x) - 1.0f,
                    1.0f - 2.0f * static_cast<float>(pixel_scale) * resolved.y / static_cast<float>(window.y)};
            }

            [[nodiscard]] float2 resolvedFromNdc(const float2 ndc, const int2 window, const u32 pixel_scale) {
                const float scale = static_cast<float>(pixel_scale);
                return float2{
                    (ndc.x + 1.0f) * 0.5f * static_cast<float>(window.x) / scale,
                    (1.0f - ndc.y) * 0.5f * static_cast<float>(window.y) / scale};
            }

            struct Reprojection {
                float2 m_pixel{0.0f, 0.0f};
                bool m_valid{};
            };

            [[nodiscard]] Reprojection reproject(
                const CameraSnapshot &current, const CameraSnapshot &previous, const PresentationGrid &grid,
                const PresentationGrid &previous_grid, const float2 current_pixel) {
                const float2 ndc = visibleNdc(current_pixel, grid.m_window, grid.m_pixel_scale);
                const float4 near_clip{ndc.x, ndc.y, 0.0f, 1.0f};
                const float4 far_clip{ndc.x, ndc.y, 1.0f, 1.0f};
                float4 near_world = near_clip * current.m_invert_view_projection;
                float4 far_world = far_clip * current.m_invert_view_projection;
                if (std::abs(near_world[3]) < 1.0e-12f or std::abs(far_world[3]) < 1.0e-12f) {
                    return {};
                }

                near_world = near_world / near_world[3];
                far_world = far_world / far_world[3];
                const float depth_delta = far_world[2] - near_world[2];
                if (std::abs(depth_delta) < 1.0e-12f) {
                    return {};
                }

                const float t = -near_world[2] / depth_delta;
                const float3 world{
                    near_world[0] + t * (far_world[0] - near_world[0]),
                    near_world[1] + t * (far_world[1] - near_world[1]),
                    near_world[2] + t * (far_world[2] - near_world[2])};
                const float4 previous_clip = float4{world.x, world.y, world.z, 1.0f} * previous.m_view_projection;
                if (previous_clip[3] <= 1.0e-12f) {
                    return {};
                }

                const float2 previous_ndc{previous_clip[0] / previous_clip[3], previous_clip[1] / previous_clip[3]};
                const float2 previous_pixel = resolvedFromNdc(
                    previous_ndc, previous_grid.m_window, previous_grid.m_pixel_scale);
                return Reprojection{
                    previous_pixel, std::isfinite(previous_pixel.x) and std::isfinite(previous_pixel.y)};
            }

            [[nodiscard]] std::optional<float3> sampleHistory(
                const std::span<const float3> history, const int2 backing_extent, const int2 resolved_extent,
                const float2 previous_pixel) noexcept {
                const float2 centre = previous_pixel - 0.5f;
                const int2 base{static_cast<i32>(std::floor(centre.x)), static_cast<i32>(std::floor(centre.y))};
                const float2 fraction = centre - float2{static_cast<float>(base.x), static_cast<float>(base.y)};
                const std::array<float, 2> weights_x{1.0f - fraction.x, fraction.x};
                const std::array<float, 2> weights_y{1.0f - fraction.y, fraction.y};

                float3 color{0.0f, 0.0f, 0.0f};
                for (i32 y = 0; y < 2; ++y) {
                    for (i32 x = 0; x < 2; ++x) {
                        const float weight = weights_x[static_cast<std::size_t>(x)] *
                                             weights_y[static_cast<std::size_t>(y)];
                        if (weight <= 0.0f) {
                            continue;
                        }

                        const int2 texel{base.x + x, base.y + y};
                        if (texel.x < 0 or
                            texel.y < 0 or
                            texel.x >= resolved_extent.x or
                            texel.y >= resolved_extent.y) {
                            return std::nullopt;
                        }

                        color += weight *
                                 history
                                     [static_cast<std::size_t>(texel.y) * static_cast<std::size_t>(backing_extent.x) +
                                         static_cast<std::size_t>(texel.x)];
                    }
                }

                return color;
            }

            [[nodiscard]] float currentWeight(const float motion_pixels) noexcept {
                const float motion_t = std::clamp((motion_pixels - 0.1f) / 0.4f, 0.0f, 1.0f);
                return 0.05f + (0.25f - 0.05f) * motion_t;
            }

            [[nodiscard]] std::vector<float3> expectedFrame(
                const std::span<const float3> samples, const PresentationGrid &grid, const CameraSnapshot &camera,
                const u32 phase, const bool history_valid, const std::span<const float3> previous_history,
                const PresentationGrid &previous_grid, const CameraSnapshot &previous_camera, const float tint = 1.0f) {
                std::vector<float3> expected(
                    static_cast<std::size_t>(grid.m_backing.x) * static_cast<std::size_t>(grid.m_backing.y),
                    float3{0.0f, 0.0f, 0.0f});
                const float2 jitter{
                    0.5f * static_cast<float>(phase & 1u), 0.5f * static_cast<float>((phase >> 1u) & 1u)};

                const int2 physical_raster = grid.m_raster + int2{3, 3};
                for (i32 y = 0; y < grid.m_resolved.y; ++y) {
                    for (i32 x = 0; x < grid.m_resolved.x; ++x) {
                        const int2 pixel{x, y};
                        const auto current = reconstructResolved(pixel, samples, physical_raster, jitter);
                        PPR_TEST_ASSERT(current.has_value());
                        // The probe writes the hash pattern scaled by `tint`;
                        // reconstruction and its bounds are linear in the samples.
                        const float3 current_color = current->m_color * tint;
                        const float3 current_minimum = current->m_minimum * tint;
                        const float3 current_maximum = current->m_maximum * tint;
                        float3 color = current_color;
                        if (history_valid) {
                            const float2 current_pixel{static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f};
                            const Reprojection reprojection = reproject(
                                camera, previous_camera, grid, previous_grid, current_pixel);
                            if (reprojection.m_valid) {
                                const auto history = sampleHistory(
                                    previous_history, previous_grid.m_backing, previous_grid.m_resolved,
                                    reprojection.m_pixel);
                                if (history) {
                                    const float motion = std::hypot(
                                        reprojection.m_pixel.x - current_pixel.x,
                                        reprojection.m_pixel.y - current_pixel.y);
                                    const float weight = currentWeight(motion);
                                    color = current_color * weight +
                                            pP::min(pP::max(*history, current_minimum), current_maximum) *
                                                (1.0f - weight);
                                }
                            }
                        }

                        expected
                            [static_cast<std::size_t>(y) * static_cast<std::size_t>(grid.m_backing.x) +
                                static_cast<std::size_t>(x)] = color;
                    }
                }

                return expected;
            }
        } // namespace Oracle

        // ------------------------------------------------------------------
        // independent camera fixtures
        // ------------------------------------------------------------------

        [[nodiscard]] CameraSnapshot makeOrthoCamera(const int2 window, const float3 origin, const float zoom = 1.0f) {
            CameraSnapshot camera{};
            camera.m_origin = origin;
            camera.m_view = float4x4::translate(-origin.x, -origin.y, -origin.z);
            camera.m_projection = rhi::getOrthoMatrix(
                static_cast<float>(window.x) / zoom, static_cast<float>(window.y) / zoom);
            camera.m_view_projection = camera.m_view * camera.m_projection;
            camera.m_invert_view = inverse(camera.m_view);
            camera.m_invert_projection = inverse(camera.m_projection);
            camera.m_invert_view_projection = inverse(camera.m_view_projection);
            camera.m_aspect_ratio = static_cast<float>(window.x) / static_cast<float>(window.y);
            camera.m_viewport_size = float2{static_cast<float>(window.x), static_cast<float>(window.y)};
            return camera;
        }

        // ------------------------------------------------------------------
        // GPU fixture: real scene target, pass, probe writer and fence
        // ------------------------------------------------------------------

        namespace Gpu {
            struct ProbeParameters {
                int2 m_extent{0, 0};
                u32 m_mode{};
                u32 m_scene_crop_lead{};
                float4 m_base{0.0f, 0.0f, 0.0f, 0.0f};
            };
            static_assert(sizeof(ProbeParameters) == 32u);

            [[nodiscard]] u16 toHalf(const float value) noexcept {
                const u32 bits = std::bit_cast<u32>(value);
                const u32 sign = (bits >> 31u) & 1u;
                if ((bits & 0x7fffffffu) == 0u) {
                    return static_cast<u16>(sign << 15u);
                }

                const u32 exponent = ((bits >> 23u) & 0xffu) - 127u + 15u;
                const u32 mantissa = (bits >> 13u) & 0x3ffu;
                return static_cast<u16>((sign << 15u) | (exponent << 10u) | mantissa);
            }

            [[nodiscard]] float fromHalf(const u16 value) noexcept {
                const u32 sign = (value >> 15u) & 1u;
                const u32 exponent = (value >> 10u) & 0x1fu;
                const u32 mantissa = value & 0x3ffu;
                u32 bits{};
                if (exponent == 0u) {
                    if (mantissa == 0u) {
                        bits = sign << 31u;
                    } else {
                        const float subnormal = std::ldexp(static_cast<float>(mantissa), -24);
                        return sign != 0u ? -subnormal : subnormal;
                    }
                } else {
                    bits = (sign << 31u) | ((exponent - 15u + 127u) << 23u) | (mantissa << 13u);
                }

                return std::bit_cast<float>(bits);
            }

            struct Readback {
                std::vector<float3> m_rgb{};
                std::vector<float> m_alpha{};
            };


            struct Fixture {
                safe_ptr<IRhiService> m_rhi{IRhiService::get()};
                safe_ptr<IShaderService> m_shaders{IShaderService::get()};
                rhi::ComPtr<rhi::ICommandQueue> m_queue{};
                FrameFence m_fence{};
                ReconstructionPass m_pass{};
                rhi::ComPtr<rhi::IShaderProgram> m_probe_program{};
                rhi::ComPtr<rhi::IRenderPipeline> m_probe_pipeline{};
                rhi::ComPtr<rhi::IRenderPipeline> m_probe_single_pipeline{};
                rhi::ComPtr<rhi::IShaderObject> m_probe_root{};
                rhi::ComPtr<rhi::IShaderProgram> m_motion_probe_program{};
                rhi::ComPtr<rhi::IRenderPipeline> m_motion_probe_pipeline{};
                rhi::ComPtr<rhi::IShaderObject> m_motion_probe_root{};
                rhi::ComPtr<rhi::IShaderProgram> m_dump_program{};
                rhi::ComPtr<rhi::IComputePipeline> m_dump_pipeline{};
                rhi::ComPtr<rhi::IShaderObject> m_dump_root{};
                FenceCompletionValue m_last_value{kFenceValueNone};

                void initialize() {
                    PPR_TEST_ASSERT(not m_shaders->initialize());
                    const auto setting = config::getenvLookup("PPR_TEST_GPU_VALIDATION");
                    const bool validation = setting and *setting == "1";
                    m_rhi->setCoreValidation(true);
                    m_rhi->setGpuAssistedValidation(validation);
#ifdef _WIN32
                    constexpr auto backend = rhi::DeviceType::D3D12;
#else
                    constexpr auto backend = rhi::DeviceType::Vulkan;
#endif
                    PPR_TEST_ASSERT(not m_rhi->initialize(backend, *m_shaders));
                    auto &device = m_rhi->getDevice();
                    PPR_TEST_ASSERT(not make_error_code(device.getQueue(rhi::QueueType::Graphics, m_queue.writeRef())));
                    PPR_TEST_ASSERT(not m_fence.initialize(device));
                    PPR_TEST_ASSERT(not m_pass.initialize(*m_shaders, std::filesystem::current_path()));

                    shader::SharedModule module{};
                    PPR_TEST_ASSERT(not m_shaders->loadModuleFromFile(
                        std::filesystem::current_path() / "shaders" / "tests" / "reconstruction_probe.slang",
                        "reconstruction_probe", module.writeRef()));
                    makeProbeProgram(module, "fragmentReconstructionProbe", m_probe_program);
                    makeProbeProgram(module, "fragmentReconstructionMotionProbe", m_motion_probe_program);

                    std::array<rhi::ColorTargetDesc, 2u> targets{};
                    targets[0].format = rhi::Format::RGBA16Float;
                    targets[1].format = rhi::Format::RGBA32Float;
                    rhi::RenderPipelineDesc pipeline{};
                    pipeline.program = m_probe_program;
                    pipeline.primitiveTopology = rhi::PrimitiveTopology::TriangleList;
                    pipeline.targets = targets.data();
                    pipeline.targetCount = 1u;
                    pipeline.multisample.sampleCount = 4u;
                    pipeline.multisample.sampleQuality = m_rhi->sceneMsaa4Capabilities().m_sample_quality;
                    pipeline.depthStencil.format = rhi::Format::D32Float;
                    pipeline.depthStencil.depthTestEnable = true;
                    pipeline.depthStencil.depthWriteEnable = true;
                    pipeline.depthStencil.depthFunc = rhi::ComparisonFunc::Always;
                    pipeline.rasterizer.cullMode = rhi::CullMode::None;
                    PPR_TEST_ASSERT(
                        not make_error_code(device.createRenderPipeline(pipeline, m_probe_pipeline.writeRef())));
                    PPR_TEST_ASSERT(
                        not make_error_code(device.createRootShaderObject(m_probe_program, m_probe_root.writeRef())));

                    pipeline.program = m_motion_probe_program;
                    pipeline.targetCount = 2u;
                    PPR_TEST_ASSERT(
                        not make_error_code(device.createRenderPipeline(pipeline, m_motion_probe_pipeline.writeRef())));
                    PPR_TEST_ASSERT(not make_error_code(
                        device.createRootShaderObject(m_motion_probe_program, m_motion_probe_root.writeRef())));

                    makeDumpPipeline(module, "dumpReconstructionProbe", m_dump_program, m_dump_pipeline, m_dump_root);
                }

                void makeProbeProgram(
                    shader::SharedModule module, const char *fragment_entry,
                    rhi::ComPtr<rhi::IShaderProgram> &program) {
                    shader::ComPtr<slang::IEntryPoint> vertex;
                    shader::ComPtr<slang::IEntryPoint> fragment;
                    PPR_TEST_ASSERT(not make_error_code(
                        module->findEntryPointByName("vertexReconstructionProbe", vertex.writeRef())));
                    PPR_TEST_ASSERT(
                        not make_error_code(module->findEntryPointByName(fragment_entry, fragment.writeRef())));
                    slang::IComponentType *components[] = {vertex.get(), fragment.get()};
                    rhi::ShaderProgramDesc description{};
                    description.linkingStyle = rhi::LinkingStyle::SingleProgram;
                    description.slangGlobalScope = module.get();
                    description.slangEntryPoints = components;
                    description.slangEntryPointCount = 2u;
                    shader::Diagnose diagnostics;
                    PPR_TEST_ASSERT(not make_error_code(m_rhi->getDevice().createShaderProgram(
                        description, program.writeRef(), diagnostics.writeRef())));
                }

                void makeDumpPipeline(
                    shader::SharedModule module, const char *entry, rhi::ComPtr<rhi::IShaderProgram> &program,
                    rhi::ComPtr<rhi::IComputePipeline> &pipeline, rhi::ComPtr<rhi::IShaderObject> &root) {
                    auto &device = m_rhi->getDevice();
                    shader::ComPtr<slang::IEntryPoint> dump_entry;
                    PPR_TEST_ASSERT(not make_error_code(module->findEntryPointByName(entry, dump_entry.writeRef())));

                    slang::IComponentType *dump_components[] = {dump_entry.get()};
                    rhi::ShaderProgramDesc dump_description{};
                    dump_description.linkingStyle = rhi::LinkingStyle::SingleProgram;
                    dump_description.slangGlobalScope = module.get();
                    dump_description.slangEntryPoints = dump_components;
                    dump_description.slangEntryPointCount = 1u;
                    shader::Diagnose dump_diagnostics;
                    PPR_TEST_ASSERT(not make_error_code(
                        device.createShaderProgram(dump_description, program.writeRef(), dump_diagnostics.writeRef())));

                    rhi::ComputePipelineDesc dump_pipeline{};
                    dump_pipeline.program = program;
                    PPR_TEST_ASSERT(
                        not make_error_code(device.createComputePipeline(dump_pipeline, pipeline.writeRef())));
                    PPR_TEST_ASSERT(not make_error_code(device.createRootShaderObject(program, root.writeRef())));
                }

                FenceCompletionValue submit(rhi::ICommandEncoder &encoder, const bool wait) {
                    rhi::ComPtr<rhi::ICommandBuffer> commands;
                    PPR_TEST_ASSERT(not make_error_code(encoder.finish(commands.writeRef())));
                    rhi::ICommandBuffer *pointer = commands.get();
                    rhi::IFence *fence = m_fence.fence();
                    const auto value = m_fence.nextValue();
                    const u64 raw = value;
                    rhi::SubmitDesc description{};
                    description.commandBuffers = &pointer;
                    description.commandBufferCount = 1u;
                    description.signalFences = &fence;
                    description.signalFenceValues = &raw;
                    description.signalFenceCount = 1u;
                    PPR_TEST_ASSERT(not make_error_code(m_queue->submit(description)));
                    m_fence.commitSubmitted(value);
                    if (wait) {
                        PPR_TEST_ASSERT(not m_fence.waitFor(value));
                    }
                    m_last_value = value;
                    return value;
                }

                u64 renderScene(
                    const PresentationGrid &grid, const u32 mode, const float4 base, const bool wait = true,
                    const std::optional<std23::function_ref<void(const PreRenderContext &)>> after_opaque =
                        std::nullopt,
                    const std::optional<std23::function_ref<void(const PreRenderContext &)>> before_opaque =
                        std::nullopt,
                    rhi::ITextureView *const motion = nullptr) {
                    const auto &effective = m_pass.effectiveGrid();
                    PPR_TEST_ASSERT(same(effective.m_resolved, grid.m_resolved));
                    const int2 raster = effective.m_raster;
                    const bool msaa = m_pass.sceneTexture().getDesc().sampleCount == 4u;
                    if (not msaa and not m_probe_single_pipeline) {
                        auto pipeline = m_probe_pipeline->getDesc();
                        pipeline.multisample = {.sampleCount = 1u};
                        PPR_TEST_ASSERT(not make_error_code(
                            m_rhi->getDevice().createRenderPipeline(pipeline, m_probe_single_pipeline.writeRef())));
                    }

                    rhi::SubresourceRange range{.layer = 0u, .layerCount = 1u, .mip = 0u, .mipCount = 1u};
                    rhi::ComPtr<rhi::ITextureView> view = m_pass.sceneTexture().getDefaultView();
                    rhi::ComPtr<rhi::ICommandEncoder> encoder;
                    PPR_TEST_ASSERT(not make_error_code(m_queue->createCommandEncoder(encoder.writeRef())));
                    encoder->setTextureState(&m_pass.sceneTexture(), range, rhi::ResourceState::RenderTarget);

                    ProbeParameters parameters{};
                    parameters.m_extent = raster;
                    parameters.m_mode = mode;
                    parameters.m_scene_crop_lead = msaa ? 1u : 0u;
                    parameters.m_base = base;
                    auto *const root = motion ? m_motion_probe_root.get() : m_probe_root.get();
                    rhi::ShaderCursor cursor{root};
                    rhi::ShaderCursor constants;
                    PPR_TEST_ASSERT(not make_error_code(cursor["g_probe"].getDereferenced(constants)));
                    PPR_TEST_ASSERT(not make_error_code(constants.setData(&parameters, sizeof(parameters))));

                    const std::array colors{
                        rhi::RenderPassColorAttachment{.view = view, .clearValue = {0.0f, 0.0f, 0.0f, 0.0f}},
                        rhi::RenderPassColorAttachment{.view = motion, .clearValue = {0.0f, 0.0f, 0.0f, 0.0f}}};
                    rhi::RenderPassDesc pass_description{};
                    pass_description.colorAttachments = colors.data();
                    pass_description.colorAttachmentCount = motion ? 2u : 1u;
                    rhi::RenderPassDepthStencilAttachment depth{};
                    depth.view = &m_pass.sceneDepthView();
                    depth.depthClearValue = 1.0f;
                    pass_description.depthStencilAttachment = &depth;

                    const PreRenderContext context{m_rhi->getDevice(), *encoder, m_fence.completed()};
                    if (before_opaque) {
                        (*before_opaque)(context);
                    }

                    auto *const pass = encoder->beginRenderPass(pass_description);
                    PPR_TEST_ASSERT(pass != nullptr);
                    pass->setRenderState(
                        {.viewports = {rhi::Viewport::fromSize(
                             static_cast<float>(raster.x), static_cast<float>(raster.y))},
                            .viewportCount = 1u,
                            .scissorRects = {rhi::ScissorRect::fromSize(
                                static_cast<u32>(raster.x), static_cast<u32>(raster.y))},
                            .scissorRectCount = 1u,
                            .vertexBuffers = {},
                            .indexBuffer = {}});
                    auto *const scene_pipeline = msaa ? m_probe_pipeline.get() : m_probe_single_pipeline.get();
                    pass->bindPipeline(motion ? m_motion_probe_pipeline.get() : scene_pipeline, root);
                    pass->draw({.vertexCount = 3u});
                    pass->end();
                    if (after_opaque) {
                        (*after_opaque)(context);
                    }

                    encoder->setTextureState(&m_pass.sceneTexture(), range, rhi::ResourceState::ShaderResource);

                    const auto value = submit(*encoder, wait);
                    return m_pass.notifySceneSubmitted(value);
                }

                struct FrameResult {
                    ResolvedHdrView m_view{};
                    FenceCompletionValue m_value{kFenceValueNone};
                };

                // Completes the stage-B half of a frame whose beginFrame has
                // already run. Used by commit-semantics and fence tests.
                FrameResult finishFrame(
                    const PresentationGrid &grid, const u32 mode, const float4 base, const bool wait = true) {
                    return resolveScene(renderScene(grid, mode, base, wait), wait);
                }

                FrameResult resolveScene(const u64 serial, const bool wait = true) {
                    auto &device = m_rhi->getDevice();
                    ResolvedHdrView resolved{};
                    rhi::ComPtr<rhi::ICommandEncoder> encoder;
                    PPR_TEST_ASSERT(not make_error_code(m_queue->createCommandEncoder(encoder.writeRef())));
                    const PreRenderContext context{device, *encoder, m_fence.completed(), {}};
                    PPR_TEST_ASSERT(not m_pass.prepare(context, serial));
                    resolved = m_pass.resolved();
                    PPR_TEST_ASSERT(not m_pass.finalize(context));
                    const auto value = submit(*encoder, wait);
                    m_pass.notifySubmitted(value, serial);
                    if (wait) {
                        PPR_TEST_ASSERT(not m_pass.collectCompleted(value));
                    }

                    return FrameResult{resolved, value};
                }

                FrameResult runFrame(
                    const CameraSnapshot &camera, const PresentationGrid &grid, const GridWorldIdentity world,
                    const u64 camera_cut, const u32 mode, const float4 base) {
                    auto &device = m_rhi->getDevice();
                    PPR_TEST_ASSERT(
                        not m_pass.beginFrame(device, camera, grid, world, camera_cut, m_fence.completed()));
                    return finishFrame(grid, mode, base);
                }

                [[nodiscard]] Readback readResolved(const ResolvedHdrView &view, const PresentationGrid &grid) {
                    rhi::ITexture *const texture = view.m_view->getTexture();
                    PPR_TEST_ASSERT(texture != nullptr);
                    shader::ComPtr<ISlangBlob> blob;
                    rhi::SubresourceLayout layout{};
                    PPR_TEST_ASSERT(
                        not make_error_code(m_rhi->getDevice().readTexture(texture, 0u, 0u, blob.writeRef(), &layout)));
                    const auto *const bytes = static_cast<const std::byte *>(blob->getBufferPointer());

                    Readback result{};
                    result.m_rgb.resize(
                        static_cast<std::size_t>(grid.m_backing.x) * static_cast<std::size_t>(grid.m_backing.y));
                    result.m_alpha = std::vector<float>(result.m_rgb.size(), 0.0f);
                    for (i32 y = 0; y < grid.m_backing.y; ++y) {
                        for (i32 x = 0; x < grid.m_backing.x; ++x) {
                            const auto *const texel = bytes +
                                                      static_cast<std::size_t>(y) * layout.rowPitch +
                                                      static_cast<std::size_t>(x) * 8u;
                            const auto channel = [&](const u32 index) {
                                u16 half{};
                                std::memcpy(&half, texel + index * sizeof(u16), sizeof(half));
                                return fromHalf(half);
                            };
                            const auto offset = static_cast<std::size_t>(y) *
                                                    static_cast<std::size_t>(grid.m_backing.x) +
                                                static_cast<std::size_t>(x);
                            result.m_rgb[offset] = float3{channel(0u), channel(1u), channel(2u)};
                            result.m_alpha[offset] = channel(3u);
                        }
                    }

                    return result;
                }

                // Test seam: replace the valid history texels and poison padding.
                void writeHistory(const ResolvedHdrView &view, const PresentationGrid &grid, const Readback &values) {
                    std::vector<u16> upload(
                        static_cast<std::size_t>(grid.m_backing.x) * static_cast<std::size_t>(grid.m_backing.y) * 4u);
                    for (i32 y = 0; y < grid.m_backing.y; ++y) {
                        for (i32 x = 0; x < grid.m_backing.x; ++x) {
                            const auto offset = static_cast<std::size_t>(y) *
                                                    static_cast<std::size_t>(grid.m_backing.x) +
                                                static_cast<std::size_t>(x);
                            const std::size_t texel = offset * 4u;
                            const bool inside = x < grid.m_resolved.x and y < grid.m_resolved.y;
                            const float3 color = inside ? values.m_rgb[offset] : float3{1000.0f, -1000.0f, 500.0f};
                            upload[texel + 0u] = toHalf(color.x);
                            upload[texel + 1u] = toHalf(color.y);
                            upload[texel + 2u] = toHalf(color.z);
                            upload[texel + 3u] = toHalf(inside ? values.m_alpha[offset] : 0.0f);
                        }
                    }

                    const rhi::SubresourceData initial{
                        .data = upload.data(),
                        .rowPitch = static_cast<std::size_t>(grid.m_backing.x) * 4u * sizeof(u16),
                        .slicePitch = upload.size() * sizeof(u16)};
                    rhi::TextureDesc description{};
                    description.type = rhi::TextureType::Texture2D;
                    description.size = {
                        .width = static_cast<u32>(grid.m_backing.x),
                        .height = static_cast<u32>(grid.m_backing.y),
                        .depth = 1u};
                    description.arrayLength = 1u;
                    description.mipCount = 1u;
                    description.format = rhi::Format::RGBA16Float;
                    description.usage = rhi::TextureUsage::CopySource;
                    description.defaultState = rhi::ResourceState::CopySource;
                    rhi::ComPtr<rhi::ITexture> source;
                    auto &device = m_rhi->getDevice();
                    PPR_TEST_ASSERT(
                        not make_error_code(device.createTexture(description, &initial, source.writeRef())));

                    rhi::ITexture *const destination = view.m_view->getTexture();
                    const rhi::SubresourceRange range{.layer = 0u, .layerCount = 1u, .mip = 0u, .mipCount = 1u};
                    rhi::ComPtr<rhi::ICommandEncoder> encoder;
                    PPR_TEST_ASSERT(not make_error_code(m_queue->createCommandEncoder(encoder.writeRef())));
                    encoder->setTextureState(destination, range, rhi::ResourceState::CopyDestination);
                    encoder->copyTexture(
                        destination, range, rhi::Offset3D{0u, 0u, 0u}, source, range, rhi::Offset3D{0u, 0u, 0u},
                        rhi::Extent3D{static_cast<u32>(grid.m_backing.x), static_cast<u32>(grid.m_backing.y), 1u});
                    encoder->setTextureState(destination, range, rhi::ResourceState::ShaderResource);
                    submit(*encoder, true);
                }

                using SceneSample = std::array<u32, 4u>;

                // Both dumps return the RGB bits. The fourth word is depth
                // when a depth view is supplied and scene alpha otherwise.
                [[nodiscard]] std::vector<SceneSample> dumpScene(
                    rhi::ITexture &scene, rhi::ITextureView &depth, const PresentationGrid &grid) {
                    return dumpScene(scene, grid, &depth);
                }

                [[nodiscard]] std::vector<SceneSample> dumpScene(
                    rhi::ITexture &scene, const PresentationGrid &grid, rhi::ITextureView *const depth = nullptr,
                    const bool dump_alpha = false) {
                    auto &device = m_rhi->getDevice();
                    PPR_TEST_ASSERT(grid.m_raster.x > 0 and grid.m_raster.y > 0);
                    const bool msaa = scene.getDesc().sampleCount == 4u;
                    PPR_TEST_ASSERT(msaa or depth != nullptr);
                    const u32 width = static_cast<u32>(grid.m_raster.x) * scene.getDesc().sampleCount;
                    const u32 height = static_cast<u32>(grid.m_raster.y);
                    const std::size_t row_samples = width;

                    rhi::ComPtr<rhi::IShaderProgram> dump_program;
                    rhi::ComPtr<rhi::IComputePipeline> pipeline;
                    rhi::ComPtr<rhi::IShaderObject> root;
                    if (depth and msaa) {
                        pipeline = m_dump_pipeline;
                        root = m_dump_root;
                    } else {
                        const char *const module_name = depth ? "reconstruction_probe" : "world_lighting_backend";
                        const char *const entry = depth ? "dumpReconstructionProbeSingle" : "dumpSamples";
                        shader::SharedModule module{};
                        PPR_TEST_ASSERT(not m_shaders->loadModuleFromFile(
                            std::filesystem::current_path() /
                                "shaders" /
                                "tests" /
                                (std::string{module_name} + ".slang"),
                            module_name, module.writeRef()));
                        makeDumpPipeline(module, entry, dump_program, pipeline, root);
                    }

                    rhi::TextureDesc description{};
                    description.type = rhi::TextureType::Texture2D;
                    description.size = {.width = width, .height = height, .depth = 1u};
                    description.arrayLength = 1u;
                    description.mipCount = 1u;
                    description.format = depth ? rhi::Format::RGBA32Uint : rhi::Format::RGBA32Float;
                    description.usage = static_cast<rhi::TextureUsage>(
                        static_cast<u32>(rhi::TextureUsage::ShaderResource) |
                        static_cast<u32>(rhi::TextureUsage::UnorderedAccess) |
                        static_cast<u32>(rhi::TextureUsage::CopySource));
                    description.defaultState = rhi::ResourceState::UnorderedAccess;
                    rhi::ComPtr<rhi::ITexture> dump;
                    PPR_TEST_ASSERT(not make_error_code(device.createTexture(description, nullptr, dump.writeRef())));
                    rhi::ComPtr<rhi::ITextureView> dump_view = dump->getDefaultView();
                    rhi::ComPtr<rhi::ITextureView> scene_view = scene.getDefaultView();

                    const std::array extent{static_cast<u32>(grid.m_raster.x), height};
                    rhi::ShaderCursor cursor{root};
                    rhi::ShaderCursor constants;
                    PPR_TEST_ASSERT(not make_error_code(cursor["g_probe"].getDereferenced(constants)));
                    PPR_TEST_ASSERT(not make_error_code(constants["m_extent"].setData(extent.data(), sizeof(extent))));
                    if (depth) {
                        const u32 mode = dump_alpha ? 1u : 0u;
                        PPR_TEST_ASSERT(not make_error_code(constants["m_mode"].setData(&mode, sizeof(mode))));
                        const char *const color_name = msaa ? "g_scene" : "g_scene_single";
                        const char *const depth_name = msaa ? "g_scene_depth" : "g_scene_depth_single";
                        PPR_TEST_ASSERT(not make_error_code(cursor[color_name].setBinding(rhi::Binding(scene_view))));
                        PPR_TEST_ASSERT(not make_error_code(cursor[depth_name].setBinding(rhi::Binding(depth))));
                        PPR_TEST_ASSERT(not make_error_code(cursor["g_dump"].setBinding(rhi::Binding(dump_view))));
                    } else {
                        PPR_TEST_ASSERT(
                            not make_error_code(cursor["g_msaa_color"].setBinding(rhi::Binding(scene_view))));
                        PPR_TEST_ASSERT(
                            not make_error_code(cursor["g_sample_dump"].setBinding(rhi::Binding(dump_view))));
                    }

                    const rhi::SubresourceRange range{.layer = 0u, .layerCount = 1u, .mip = 0u, .mipCount = 1u};
                    rhi::ComPtr<rhi::ICommandEncoder> encoder;
                    PPR_TEST_ASSERT(not make_error_code(m_queue->createCommandEncoder(encoder.writeRef())));
                    encoder->setTextureState(&scene, range, rhi::ResourceState::ShaderResource);
                    if (depth) {
                        encoder->setTextureState(depth->getTexture(), range, rhi::ResourceState::ShaderResource);
                    }

                    encoder->setTextureState(dump, range, rhi::ResourceState::UnorderedAccess);
                    auto *const pass = encoder->beginComputePass();
                    PPR_TEST_ASSERT(pass != nullptr);
                    pass->bindPipeline(pipeline, root);
                    pass->dispatchCompute(
                        (static_cast<u32>(grid.m_raster.x) + 7u) / 8u, (static_cast<u32>(grid.m_raster.y) + 7u) / 8u,
                        1u);
                    pass->end();
                    submit(*encoder, true);

                    shader::ComPtr<ISlangBlob> blob;
                    rhi::SubresourceLayout layout{};
                    PPR_TEST_ASSERT(not make_error_code(device.readTexture(dump, 0u, 0u, blob.writeRef(), &layout)));
                    const auto *const bytes = static_cast<const std::byte *>(blob->getBufferPointer());
                    std::vector<SceneSample> samples(row_samples * height);
                    for (std::size_t y = 0u; y < height; ++y) {
                        std::memcpy(
                            samples.data() + y * row_samples, bytes + y * layout.rowPitch,
                            row_samples * sizeof(SceneSample));
                    }

                    return samples;
                }

                void shutdown() {
                    if (m_queue and make_error_code(m_queue->waitOnHost())) {
                        hal::fatalExit("reconstruction-test-quiescence-unknown");
                    }

                    PPR_TEST_ASSERT(not m_pass.shutdown());
                    PPR_TEST_ASSERT(not m_fence.shutdown());
                    m_motion_probe_root.setNull();
                    m_motion_probe_pipeline.setNull();
                    m_motion_probe_program.setNull();
                    m_probe_root.setNull();
                    m_probe_single_pipeline.setNull();
                    m_probe_pipeline.setNull();
                    m_probe_program.setNull();
                    m_dump_root.setNull();
                    m_dump_pipeline.setNull();
                    m_dump_program.setNull();
                    m_queue.setNull();
                    PPR_TEST_ASSERT(not m_rhi->shutdown());
                    PPR_TEST_ASSERT(not m_shaders->shutdown());
                }
            };

            [[nodiscard]] GridWorldIdentity worldIdentity(const u64 generation) noexcept {
                return GridWorldIdentity{
                    .m_job_id = 1u, .m_world_generation = generation, .m_content_fingerprint = generation};
            }

            [[nodiscard]] float2 phaseJitter(const u32 phase) noexcept {
                return float2{0.5f * static_cast<float>(phase & 1u), 0.5f * static_cast<float>((phase >> 1u) & 1u)};
            }

            // Interior comparison band: the first and last resolved row/column
            // are excluded from history-blend comparisons because a stationary
            // bilinear coordinate there can land on either side of a texel
            // centre by a few ULPs, which the literal nonzero-weight rule is
            // meant to treat differently. Reset/current-only and dedicated
            // padding cases still compare those edges.
            [[nodiscard]] bool interiorBlendPixel(const i32 x, const i32 y, const PresentationGrid &grid) noexcept {
                return x > 0 and y > 0 and x + 1 < grid.m_resolved.x and y + 1 < grid.m_resolved.y;
            }

            void assertClose(const float3 actual, const float3 expected, const float tolerance) {
                PPR_TEST_ASSERT(std::abs(actual.x - expected.x) <= tolerance);
                PPR_TEST_ASSERT(std::abs(actual.y - expected.y) <= tolerance);
                PPR_TEST_ASSERT(std::abs(actual.z - expected.z) <= tolerance);
            }
        } // namespace Gpu

        // ------------------------------------------------------------------
        // CPU: checked extents, lattice and history oracle
        // ------------------------------------------------------------------

        PPR_UNIT_TEST (presentation_extents_and_caller_suspension) {
            const auto odd_1919 = makePresentationGrid(int2{1919, 1079}, 2u);
            PPR_TEST_ASSERT(odd_1919.has_value());
            PPR_TEST_ASSERT(same(odd_1919->m_resolved, int2(960, 540)));
            PPR_TEST_ASSERT(same(odd_1919->m_raster, int2(480, 270)));
            PPR_TEST_ASSERT(same(odd_1919->m_backing, int2(960, 540)));

            const auto odd_1921 = makePresentationGrid(int2{1921, 1081}, 2u);
            PPR_TEST_ASSERT(odd_1921.has_value());
            PPR_TEST_ASSERT(same(odd_1921->m_resolved, int2(961, 541)));
            PPR_TEST_ASSERT(same(odd_1921->m_raster, int2(481, 271)));
            PPR_TEST_ASSERT(same(odd_1921->m_backing, int2(962, 542)));

            for (const u32 scale: {1u, 3u, 8u}) {
                for (const int2 &window: {int2{1919, 1079}, int2{17, 13}}) {
                    const auto grid = makePresentationGrid(window, scale);
                    PPR_TEST_ASSERT(grid.has_value());
                    PPR_TEST_ASSERT(
                        same(materialGradientScaleForSpans(grid->m_raster, grid->m_backing), float2{0.5f, 0.5f}));
                    PPR_TEST_ASSERT(
                        same(materialGradientScaleForSpans(grid->m_resolved, grid->m_resolved), float2{1.0f, 1.0f}));
                }
            }

            const auto partial = makePresentationGrid(int2{17, 13}, 3u);
            PPR_TEST_ASSERT(partial.has_value() and same(partial->m_resolved, int2{6, 5}));
            PPR_TEST_ASSERT(same(partial->m_raster, int2{3, 3}) and same(partial->m_backing, int2{6, 6}));
            PPR_TEST_ASSERT(same(materialGradientScaleForSpans(int2{2, 3}, int2{4, 4}), float2{0.5f, 0.75f}));

            const auto single = makePresentationGrid(int2{1, 1}, 1u);
            PPR_TEST_ASSERT(single.has_value());
            PPR_TEST_ASSERT(
                same(single->m_resolved, int2(1, 1)) and
                same(single->m_raster, int2(1, 1)) and
                same(single->m_backing, int2(2, 2)));

            // Zero framebuffer extents are caller suspension, never a fabricated
            // 1x1 picture.
            for (const int2 &rejected: {int2{0, 0}, int2{0, 24}, int2{24, 0}, int2{-1, 24}}) {
                const auto grid = makePresentationGrid(rejected, 1u);
                PPR_TEST_ASSERT(not grid and grid.error() == std::errc::invalid_argument);
            }

            const auto overflow = makePresentationGrid(int2{std::numeric_limits<i32>::max(), 1}, 1u);
            PPR_TEST_ASSERT(not overflow and overflow.error() == std::errc::value_too_large);
        };

        PPR_UNIT_TEST (two_resolution_projection_alignment) {
            // The same visible window pixel must map to the same visible NDC at
            // every pixelization factor: q = window_pixel/P and
            // ndc = 2*P*q/W - 1. This is the reconstruction-side half of the
            // layered-background alignment obligation; the scene/background
            // draw path is Task 14 integration.
            for (const int2 &window: {int2{1919, 1079}, int2{1921, 1081}, int2{1920, 1080}}) {
                for (const u32 scale: {1u, 2u, 3u}) {
                    const auto grid = makePresentationGrid(window, scale);
                    PPR_TEST_ASSERT(grid.has_value());
                    for (const float visible_x:
                        {0.5f, static_cast<float>(window.x) * 0.25f + 0.5f, static_cast<float>(window.x) * 0.5f + 0.5f,
                            static_cast<float>(window.x) - 0.5f}) {
                        const float resolved_x = visible_x / static_cast<float>(scale);
                        PPR_TEST_ASSERT(resolved_x >= 0.0f and resolved_x <= static_cast<float>(grid->m_resolved.x));
                        const float ndc = 2.0f * static_cast<float>(scale) * resolved_x / static_cast<float>(window.x) -
                                          1.0f;
                        const float expected = 2.0f * visible_x / static_cast<float>(window.x) - 1.0f;
                        PPR_TEST_ASSERT(std::abs(ndc - expected) <= 1.0e-6f);
                    }
                    for (const float visible_y:
                        {0.5f, static_cast<float>(window.y) * 0.5f + 0.5f, static_cast<float>(window.y) - 0.5f}) {
                        const float resolved_y = visible_y / static_cast<float>(scale);
                        const float ndc = 1.0f -
                                          2.0f * static_cast<float>(scale) * resolved_y / static_cast<float>(window.y);
                        const float expected = 1.0f - 2.0f * visible_y / static_cast<float>(window.y);
                        PPR_TEST_ASSERT(std::abs(ndc - expected) <= 1.0e-6f);
                    }
                }
            }
        };

        PPR_UNIT_TEST (lattice_known_nodes_and_signed_floor_division) {
            using namespace Oracle;

            PPR_TEST_ASSERT(floorDiv(-1, 4) == -1 and floorMod(-1, 4) == 3);
            PPR_TEST_ASSERT(floorDiv(-5, 4) == -2 and floorMod(-5, 4) == 3);
            PPR_TEST_ASSERT(floorDiv(5, 4) == 1 and floorMod(5, 4) == 1);
            PPR_TEST_ASSERT(floorDiv(-4, 4) == -1 and floorMod(-4, 4) == 0);

            const std::array<int2, 4> first_block{int2{1, 0}, int2{3, 1}, int2{0, 2}, int2{2, 3}};
            for (u32 sample = 0u; sample < first_block.size(); ++sample) {
                const auto mapped = resolveKnownNode(first_block[sample]);
                PPR_TEST_ASSERT(mapped.has_value());
                PPR_TEST_ASSERT(same(mapped->m_pixel, int2(0, 0)));
                PPR_TEST_ASSERT(mapped->m_index == sample);
            }

            const std::array<int2, 4> second_block{int2{5, 4}, int2{7, 5}, int2{4, 6}, int2{6, 7}};
            for (u32 sample = 0u; sample < second_block.size(); ++sample) {
                const auto mapped = resolveKnownNode(second_block[sample]);
                PPR_TEST_ASSERT(mapped.has_value());
                PPR_TEST_ASSERT(same(mapped->m_pixel, int2(1, 1)));
                PPR_TEST_ASSERT(mapped->m_index == sample);
            }

            PPR_TEST_ASSERT(knownIndex(int2{0, 0}) == 4u);
            PPR_TEST_ASSERT(knownIndex(int2{8, 8}) == 4u);

            // The first negative block keeps its identity in the leading guard.
            const auto negative = resolveKnownNode(int2{-3, 0});
            PPR_TEST_ASSERT(negative.has_value());
            PPR_TEST_ASSERT(same(negative->m_pixel, int2(-1, 0)));
            PPR_TEST_ASSERT(negative->m_index == 0u);
        };

        PPR_UNIT_TEST (lattice_diamond_interpolation_and_original_sample_bounds) {
            using namespace Oracle;

            const int2 raster{8, 8};
            std::vector<float3> samples(
                static_cast<std::size_t>(raster.x) * static_cast<std::size_t>(raster.y) * 4u, float3{0.0f, 0.0f, 0.0f});
            samples[sampleIndex(raster, int2{1, 2} + kSceneCrop, 0u)] = float3{1.0f, 0.0f, 0.0f};
            samples[sampleIndex(raster, int2{2, 2} + kSceneCrop, 0u)] = float3{0.0f, 1.0f, 0.0f};
            samples[sampleIndex(raster, int2{2, 1} + kSceneCrop, 2u)] = float3{0.0f, 0.0f, 1.0f};
            samples[sampleIndex(raster, int2{2, 2} + kSceneCrop, 2u)] = float3{0.5f, 0.5f, 0.5f};

            const auto node = reconstructNode(int2{8, 8}, samples, raster);
            PPR_TEST_ASSERT(node.has_value());
            // dh = dv = 0.25, so wh = 0.5 and the result is the four-sample mean.
            assertClose(node->m_color, float3{0.375f, 0.375f, 0.375f}, 1.0e-6f);
            assertClose(node->m_minimum, float3{0.0f, 0.0f, 0.0f}, 1.0e-6f);
            assertClose(node->m_maximum, float3{1.0f, 1.0f, 1.0f}, 1.0e-6f);

            // A directly known node contributes only its own sample.
            samples[sampleIndex(raster, int2{1, 1} + kSceneCrop, 0u)] = float3{0.25f, 0.5f, 0.75f};
            const auto known = reconstructNode(int2{5, 4}, samples, raster);
            PPR_TEST_ASSERT(known.has_value());
            assertClose(known->m_color, float3{0.25f, 0.5f, 0.75f}, 1.0e-6f);
            assertClose(known->m_minimum, known->m_color, 1.0e-6f);
            assertClose(known->m_maximum, known->m_color, 1.0e-6f);
        };

        PPR_UNIT_TEST (lattice_stationary_positions_do_not_drift) {
            using namespace Oracle;

            for (u32 phase = 0u; phase < 4u; ++phase) {
                const float2 jitter = Gpu::phaseJitter(phase);
                const int2 shift{static_cast<i32>(4.0f * jitter.x), static_cast<i32>(4.0f * jitter.y)};
                for (const int2 &pixel: {int2{0, 0}, int2{3, 5}, int2{11, 7}}) {
                    for (i32 dy = 0; dy < 2; ++dy) {
                        for (i32 dx = 0; dx < 2; ++dx) {
                            const int2 node{2 * pixel.x + dx + shift.x, 2 * pixel.y + dy + shift.y};
                            const float2 stationary{
                                (static_cast<float>(node.x) + 0.5f) / 4.0f - jitter.x,
                                (static_cast<float>(node.y) + 0.5f) / 4.0f - jitter.y};
                            const float2 expected{
                                (static_cast<float>(2 * pixel.x + dx) + 0.5f) / 4.0f,
                                (static_cast<float>(2 * pixel.y + dy) + 0.5f) / 4.0f};
                            PPR_TEST_ASSERT(std::abs(stationary.x - expected.x) <= 1.0e-6f);
                            PPR_TEST_ASSERT(std::abs(stationary.y - expected.y) <= 1.0e-6f);
                        }
                    }
                }
            }
        };

        PPR_UNIT_TEST (motion_weight_curve) {
            using namespace Oracle;
            PPR_TEST_ASSERT(std::abs(currentWeight(0.0f) - 0.05f) <= 1.0e-6f);
            PPR_TEST_ASSERT(std::abs(currentWeight(0.1f) - 0.05f) <= 1.0e-6f);
            PPR_TEST_ASSERT(std::abs(currentWeight(0.3f) - 0.15f) <= 1.0e-6f);
            PPR_TEST_ASSERT(std::abs(currentWeight(0.5f) - 0.25f) <= 1.0e-6f);
            PPR_TEST_ASSERT(std::abs(currentWeight(2.0f) - 0.25f) <= 1.0e-6f);
        };

        PPR_UNIT_TEST (lattice_geometric_scan_brackets_unknown_nodes) {
            using namespace Oracle;

            u32 checked = 0u;
            for (i32 y = -9; y <= 9; ++y) {
                for (i32 x = -9; x <= 9; ++x) {
                    const int2 node{x, y};
                    if (knownIndex(node) != 4u) {
                        continue;
                    }
                    ++checked;

                    const auto left = findNearestKnown(node, int2{-1, 0});
                    const auto right = findNearestKnown(node, int2{1, 0});
                    const auto up = findNearestKnown(node, int2{0, -1});
                    const auto down = findNearestKnown(node, int2{0, 1});
                    PPR_TEST_ASSERT(left and right and up and down);
                    PPR_TEST_ASSERT(left->m_node.y == node.y and left->m_node.x < node.x);
                    PPR_TEST_ASSERT(right->m_node.y == node.y and right->m_node.x > node.x);
                    PPR_TEST_ASSERT(up->m_node.x == node.x and up->m_node.y < node.y);
                    PPR_TEST_ASSERT(down->m_node.x == node.x and down->m_node.y > node.y);

                    // No known node may lie strictly between the bracket and the
                    // node; the scan is the nearest, not merely any known node.
                    for (i32 between = left->m_node.x + 1; between < node.x; ++between) {
                        PPR_TEST_ASSERT(knownIndex(int2{between, node.y}) == 4u);
                    }
                    for (i32 between = node.x + 1; between < right->m_node.x; ++between) {
                        PPR_TEST_ASSERT(knownIndex(int2{between, node.y}) == 4u);
                    }
                    for (i32 between = up->m_node.y + 1; between < node.y; ++between) {
                        PPR_TEST_ASSERT(knownIndex(int2{node.x, between}) == 4u);
                    }
                    for (i32 between = node.y + 1; between < down->m_node.y; ++between) {
                        PPR_TEST_ASSERT(knownIndex(int2{node.x, between}) == 4u);
                    }
                }
            }
            PPR_TEST_ASSERT(checked > 100u);
        };

        PPR_UNIT_TEST (history_footprint_and_poison_padding_excluded) {
            using namespace Oracle;

            const int2 backing{4, 4};
            const int2 resolved{3, 3};
            std::vector<float3> history(
                static_cast<std::size_t>(backing.x) * static_cast<std::size_t>(backing.y), float3{0.0f, 0.0f, 0.0f});
            for (i32 y = 0; y < resolved.y; ++y) {
                for (i32 x = 0; x < resolved.x; ++x) {
                    history
                        [static_cast<std::size_t>(y) * static_cast<std::size_t>(backing.x) +
                            static_cast<std::size_t>(x)] = float3{0.25f, 0.5f, 0.75f};
                }
            }
            for (i32 y = 0; y < backing.y; ++y) {
                history[static_cast<std::size_t>(y) * static_cast<std::size_t>(backing.x) + 3u] = float3{
                    1000.0f, -1000.0f, 500.0f};
            }

            // A texel-centre sample reads only the valid region; poisoned padding
            // cannot contribute.
            const auto interior = sampleHistory(history, backing, resolved, float2{1.5f, 1.5f});
            PPR_TEST_ASSERT(interior.has_value());
            assertClose(*interior, float3{0.25f, 0.5f, 0.75f}, 1.0e-6f);

            // A nonzero-weight footprint that wants the padding is rejected, not
            // clamped to the edge.
            PPR_TEST_ASSERT(not sampleHistory(history, backing, resolved, float2{2.6f, 1.5f}).has_value());
            PPR_TEST_ASSERT(not sampleHistory(history, backing, resolved, float2{-10.0f, -10.0f}).has_value());
        };

        PPR_UNIT_TEST (history_requires_every_nonzero_weight_texel_inside_r) {
            using namespace Oracle;

            const int2 backing{4, 4};
            const int2 resolved{4, 4};
            std::vector<float3> history(
                static_cast<std::size_t>(backing.x) * static_cast<std::size_t>(backing.y), float3{0.25f, 0.5f, 0.75f});

            // Exactly on a texel centre the neighbour weight is exactly zero; it
            // is ignored and the sample is valid.
            const auto exact = sampleHistory(history, backing, resolved, float2{3.5f, 1.5f});
            PPR_TEST_ASSERT(exact.has_value());
            assertClose(*exact, float3{0.25f, 0.5f, 0.75f}, 1.0e-6f);

            // A 5e-5 nonzero weight on a padded texel outside R must invalidate
            // the history sample; there is no weight floor.
            PPR_TEST_ASSERT(not sampleHistory(history, backing, resolved, float2{3.50005f, 1.5f}).has_value());
        };

        // ------------------------------------------------------------------
        // guarded lattice bounds
        // ------------------------------------------------------------------

        PPR_UNIT_TEST (guarded_lattice_contains_every_reference) {
            for (const i32 width: {1, 2, 11, 12}) {
                for (const i32 height: {1, 2, 7, 8}) {
                    const auto grid = makePresentationGrid(int2{width, height}, 1u);
                    PPR_TEST_ASSERT(grid.has_value());
                    const int2 physical_extent = grid->m_raster + int2{3, 3};

                    for (u32 phase = 0u; phase < 4u; ++phase) {
                        const float2 jitter = Gpu::phaseJitter(phase);
                        for (i32 y = 0; y < height; ++y) {
                            for (i32 x = 0; x < width; ++x) {
                                const auto references = Oracle::requestedReferences(int2{x, y}, jitter);
                                PPR_TEST_ASSERT(references.size() == 13u);
                                for (const auto &reference: references) {
                                    const int2 physical = reference.m_pixel + Oracle::kSceneCrop;
                                    PPR_TEST_ASSERT(physical.x >= 0 and physical.x < physical_extent.x);
                                    PPR_TEST_ASSERT(physical.y >= 0 and physical.y < physical_extent.y);
                                }
                            }
                        }
                    }
                }
            }
        };

        // ------------------------------------------------------------------
        // GPU: production pass against the independent oracle
        // ------------------------------------------------------------------

        void assertSceneCrop(
            const CameraSnapshot &logical, const CameraSnapshot &scene, const PresentationGrid &grid,
            const float2 jitter) {
            const float resolved_scale = 2.0f * static_cast<float>(grid.m_pixel_scale);
            const float2 crop_size{
                static_cast<float>(grid.m_window.x) / resolved_scale,
                static_cast<float>(grid.m_window.y) / resolved_scale};
            for (const float y: {0.0f, 1.0f}) {
                for (const float x: {0.0f, 1.0f}) {
                    const float4 world = float4{2.0f * x - 1.0f, 1.0f - 2.0f * y, 0.5f, 1.0f} *
                                         logical.m_invert_view_projection;
                    const float2 crop_point{1.0f + x * crop_size.x, 1.0f + y * crop_size.y};
                    for (const bool jittered: {false, true}) {
                        const float4 clip = world *
                                            (jittered ? scene.m_jittered_view_projection : scene.m_view_projection);
                        const float2 raster{
                            0.5f * (clip.x / clip.w + 1.0f) * scene.m_viewport_size.x,
                            0.5f * (1.0f - clip.y / clip.w) * scene.m_viewport_size.y};
                        const float2 expected = jittered ? crop_point + jitter : crop_point;
                        PPR_TEST_ASSERT(std::abs(raster.x - expected.x) <= 2.0e-4f);
                        PPR_TEST_ASSERT(std::abs(raster.y - expected.y) <= 2.0e-4f);
                    }
                }
            }
        }

        PPR_UNIT_TEST (gpu_motion_attachment_retains_native_samples) {
            Gpu::Fixture fixture;
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const int2 window{48, 32};
            const auto grid = makePresentationGrid(window, 2u);
            PPR_TEST_ASSERT(grid.has_value());
            const auto camera = makeOrthoCamera(window, float3{0.0f, 0.0f, -1.0f});
            const auto world = Gpu::worldIdentity(1u);
            auto &device = fixture.m_rhi->getDevice();
            auto &pass = fixture.m_pass;
            const float4 base{0.0f, 0.0f, 0.0f, 1.0f};

            PPR_TEST_ASSERT(not pass.beginFrame(device, camera, *grid, world, 0u, fixture.m_fence.completed()));
            auto &baseline_color = pass.sceneTexture();
            auto &baseline_depth = pass.sceneDepthView();
            const auto effective = pass.effectiveGrid();
            const u64 baseline_serial = fixture.renderScene(*grid, 0u, base);
            const auto baseline = fixture.dumpScene(baseline_color, baseline_depth, effective);
            pass.discardUnsubmitted(baseline_serial);

            PPR_TEST_ASSERT(not pass.beginFrame(device, camera, *grid, world, 0u, fixture.m_fence.completed()));
            auto *const motion = pass.sceneMotionView();
            PPR_TEST_ASSERT(motion != nullptr);
            const auto &motion_desc = motion->getTexture()->getDesc();
            auto &color = pass.sceneTexture();
            auto &depth = pass.sceneDepthView();
            const auto &color_desc = color.getDesc();
            PPR_TEST_ASSERT(motion_desc.format == rhi::Format::RGBA32Float);
            PPR_TEST_ASSERT(motion_desc.sampleCount == 4u and motion_desc.sampleQuality == color_desc.sampleQuality);
            PPR_TEST_ASSERT(motion_desc.size.width == color_desc.size.width);
            PPR_TEST_ASSERT(motion_desc.size.height == color_desc.size.height);

            const auto resume = [&](const PreRenderContext &context) {
                PPR_TEST_ASSERT(pass.snapshotOpaqueDepth(context).has_value());
                const std::array colors{
                    rhi::RenderPassColorAttachment{.view = color.getDefaultView(), .loadOp = rhi::LoadOp::Load},
                    rhi::RenderPassColorAttachment{.view = motion, .loadOp = rhi::LoadOp::Load}};
                const rhi::RenderPassDepthStencilAttachment loaded_depth{
                    .view = &depth, .depthLoadOp = rhi::LoadOp::Load};
                const rhi::RenderPassDesc desc{
                    .colorAttachments = colors.data(),
                    .colorAttachmentCount = 2u,
                    .depthStencilAttachment = &loaded_depth};
                auto *const resumed = context.m_encoder.beginRenderPass(desc);
                PPR_TEST_ASSERT(resumed != nullptr);
                resumed->end();
            };
            const u64 serial = fixture.renderScene(*grid, 0u, base, true, resume, std::nullopt, motion);
            const auto samples = fixture.dumpScene(color, depth, effective);
            PPR_TEST_ASSERT(samples == baseline);

            const auto vectors = fixture.dumpScene(*motion->getTexture(), effective);
            PPR_TEST_ASSERT(vectors.size() == samples.size());
            for (std::size_t index = 0u; index < vectors.size(); ++index) {
                const float value = static_cast<float>(index % 4u + 1u);
                const Gpu::Fixture::SceneSample expected{
                    std::bit_cast<u32>(value), std::bit_cast<u32>(-value), std::bit_cast<u32>(0.5f),
                    std::bit_cast<u32>(1.0f)};
                PPR_TEST_ASSERT(vectors[index] == expected);
            }

            pass.discardUnsubmitted(serial);

            PPR_TEST_ASSERT(not pass.beginFrame(device, camera, *grid, world, 0u, fixture.m_fence.completed(), true));
            PPR_TEST_ASSERT(pass.sceneMotionView() == nullptr);
            pass.discardUnsubmitted();
        };

        PPR_UNIT_TEST (gpu_exact_extents_projection_and_caller_suspension) {
            Gpu::Fixture fixture;
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const int2 window{1919, 1079};
            const auto grid = makePresentationGrid(window, 2u);
            PPR_TEST_ASSERT(grid.has_value());
            auto camera = makeOrthoCamera(window, float3{0.0f, 0.0f, -1.0f});
            camera.m_camera_mode = ECameraProjection::orthographic;
            const auto world = Gpu::worldIdentity(1u);

            PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                fixture.m_rhi->getDevice(), camera, *grid, world, 0u, fixture.m_fence.completed()));
            const rhi::TextureDesc &scene = fixture.m_pass.sceneTexture().getDesc();
            const auto &depth = fixture.m_pass.sceneDepthView().getTexture()->getDesc();
            const auto capabilities = fixture.m_rhi->sceneMsaa4Capabilities();
            PPR_TEST_ASSERT(capabilities.m_standard_sample_locations);
            for (u32 sample = 0u; sample < Oracle::kSamplePositions.size(); ++sample) {
                PPR_TEST_ASSERT(same(capabilities.m_sample_positions[sample], Oracle::kSamplePositions[sample]));
            }

            PPR_TEST_ASSERT(scene.format == rhi::Format::RGBA16Float);
            PPR_TEST_ASSERT(scene.sampleCount == 4u);
            PPR_TEST_ASSERT(scene.sampleQuality == capabilities.m_sample_quality);
            PPR_TEST_ASSERT(depth.sampleCount == scene.sampleCount and depth.sampleQuality == scene.sampleQuality);
            PPR_TEST_ASSERT(scene.size.width == 483u and scene.size.height == 273u);
            PPR_TEST_ASSERT(same(fixture.m_pass.sceneCamera().m_viewport_size, float2{483.0f, 273.0f}));
            PPR_TEST_ASSERT(same(fixture.m_pass.sceneCamera().m_jitter, float2{0.0f, 0.0f}));
            PPR_TEST_ASSERT(same(fixture.m_pass.effectiveGrid().m_backing, int2{960, 540}));
            PPR_TEST_ASSERT(same(fixture.m_pass.materialGradientScale(), float2{0.5f, 0.5f}));
            assertSceneCrop(camera, fixture.m_pass.sceneCamera(), *grid, float2{0.0f, 0.0f});

            const auto guarded_window = fixture.m_pass.sceneWindowViewport();
            PPR_TEST_ASSERT(guarded_window.originX == 1.0f and guarded_window.originY == 1.0f);
            PPR_TEST_ASSERT(guarded_window.extentX == 479.75f and guarded_window.extentY == 269.75f);

            fixture.m_pass.discardUnsubmitted();

            // The 1x bypass keeps the window framing but reports the resolved
            // raster's pixel units. At P=2 the odd width sets the larger scale.
            PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                fixture.m_rhi->getDevice(), camera, *grid, world, 0u, fixture.m_fence.completed(), true));
            const auto &pixel_camera = fixture.m_pass.sceneCamera();
            const auto &pixel_scene = fixture.m_pass.sceneTexture().getDesc();
            PPR_TEST_ASSERT(pixel_scene.sampleCount == 1u);
            PPR_TEST_ASSERT(pixel_scene.sampleQuality == 0u);
            PPR_TEST_ASSERT(pixel_scene.size.width == 960u and pixel_scene.size.height == 540u);
            PPR_TEST_ASSERT(same(pixel_camera.m_viewport_size, float2{960.0f, 540.0f}));
            PPR_TEST_ASSERT(std::abs(pixel_camera.m_ortho_scale - 1919.0f / 960.0f) <= 1.0e-6f);
            PPR_TEST_ASSERT(same(pixel_camera.m_jitter, float2{0.0f, 0.0f}));
            PPR_TEST_ASSERT(same(fixture.m_pass.materialGradientScale(), float2{1.0f, 1.0f}));

            const auto pixel_window = fixture.m_pass.sceneWindowViewport();
            PPR_TEST_ASSERT(pixel_window.originX == 0.0f and pixel_window.originY == 0.0f);
            PPR_TEST_ASSERT(pixel_window.extentX == 959.5f and pixel_window.extentY == 539.5f);

            for (const float4 &point: {float4{0.0f, 0.0f, 0.0f, 1.0f}, float4{1919.0f, 1079.0f, 0.0f, 1.0f}}) {
                const float4 expected = point * camera.m_view_projection;
                const float4 unjittered = point * pixel_camera.m_view_projection;
                const float4 rendered = point * pixel_camera.m_jittered_view_projection;
                for (u32 component = 0u; component < 4u; ++component) {
                    PPR_TEST_ASSERT(unjittered[component] == expected[component]);
                    PPR_TEST_ASSERT(rendered[component] == expected[component]);
                }
            }

            fixture.m_pass.discardUnsubmitted();

            // All four phases on the smallest legal grid (R=1, physical S=4, B=2).
            const auto single = makePresentationGrid(int2{1, 1}, 1u);
            PPR_TEST_ASSERT(single.has_value());
            const auto single_camera = makeOrthoCamera(int2{1, 1}, float3{0.0f, 0.0f, -1.0f});
            for (u32 phase = 0u; phase < 4u; ++phase) {
                PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                    fixture.m_rhi->getDevice(), single_camera, *single, world, 0u, fixture.m_fence.completed()));
                const float2 jitter = Gpu::phaseJitter(phase);
                PPR_TEST_ASSERT(same(fixture.m_pass.materialGradientScale(), float2{0.5f, 0.5f}));
                PPR_TEST_ASSERT(same(fixture.m_pass.sceneCamera().m_jitter, float2{0.5f * jitter.x, -0.5f * jitter.y}));
                assertSceneCrop(single_camera, fixture.m_pass.sceneCamera(), *single, jitter);

                const auto jittered_window = fixture.m_pass.sceneWindowViewport();
                PPR_TEST_ASSERT(jittered_window.originX == 1.0f + jitter.x);
                PPR_TEST_ASSERT(jittered_window.originY == 1.0f + jitter.y);

                const auto result = fixture.finishFrame(*single, 1u, float4{0.5f, 0.5f, 0.5f, 1.0f});
                PPR_TEST_ASSERT(fixture.m_pass.historyStamp().m_grid == *single);
                PPR_TEST_ASSERT(same(result.m_view.m_valid, int2(1, 1)));
                PPR_TEST_ASSERT(same(result.m_view.m_backing, int2(2, 2)));
                const auto pixels = fixture.readResolved(result.m_view, *single);
                PPR_TEST_ASSERT(pixels.m_rgb.size() == 4u);
                PPR_TEST_ASSERT(pixels.m_alpha[0] > 0.5f);
                PPR_TEST_ASSERT(pixels.m_alpha[3] < 0.5f);
                Gpu::assertClose(pixels.m_rgb[0], float3{0.5f, 0.5f, 0.5f}, 1.0e-3f);
                for (std::size_t index = 1u; index < pixels.m_rgb.size(); ++index) {
                    PPR_TEST_ASSERT(pixels.m_alpha[index] == 0.0f);
                    Gpu::assertClose(pixels.m_rgb[index], float3{0.0f, 0.0f, 0.0f}, 0.0f);
                }
            }

            // Zero-framebuffer suspension is never a fabricated extent.
            PresentationGrid zero{};
            PPR_TEST_ASSERT(
                fixture.m_pass.beginFrame(
                    fixture.m_rhi->getDevice(), single_camera, zero, world, 0u, fixture.m_fence.completed()) ==
                std::errc::invalid_argument);

            // A representable tuple is not necessarily a legal GPU extent.
            const auto oversized = makePresentationGrid(int2{std::numeric_limits<i32>::max() - 1, 1}, 1u);
            PPR_TEST_ASSERT(oversized.has_value());
            PPR_TEST_ASSERT(
                fixture.m_pass.beginFrame(
                    fixture.m_rhi->getDevice(), single_camera, *oversized, world, 0u, fixture.m_fence.completed()) ==
                std::errc::value_too_large);
            PPR_TEST_ASSERT(fixture.m_pass.historyStamp().m_grid == *single);
        };

        PPR_UNIT_TEST (gpu_lattice_matches_independent_oracle_all_phases) {
            Gpu::Fixture fixture;
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const int2 window{37, 21};
            const auto grid = makePresentationGrid(window, 2u);
            PPR_TEST_ASSERT(grid.has_value());
            const auto camera = makeOrthoCamera(window, float3{0.0f, 0.0f, -1.0f});
            const auto world = Gpu::worldIdentity(3u);
            const auto samples = Oracle::makeProbeSamples(grid->m_raster, 1.0f);

            std::vector<float3> previous_history;
            bool history_valid = false;
            CameraSnapshot previous_camera{};

            for (u32 phase = 0u; phase < 4u; ++phase) {
                const auto result = fixture.runFrame(camera, *grid, world, 0u, 0u, float4{0.0f, 0.0f, 0.0f, 1.0f});
                const auto expected = Oracle::expectedFrame(
                    samples, *grid, camera, phase, history_valid, previous_history, *grid, previous_camera);
                const auto actual = fixture.readResolved(result.m_view, *grid);
                for (i32 y = 0; y < grid->m_resolved.y; ++y) {
                    for (i32 x = 0; x < grid->m_resolved.x; ++x) {
                        const auto offset = static_cast<std::size_t>(y) * static_cast<std::size_t>(grid->m_backing.x) +
                                            static_cast<std::size_t>(x);
                        if (not history_valid or Gpu::interiorBlendPixel(x, y, *grid)) {
                            Gpu::assertClose(actual.m_rgb[offset], expected[offset], 2.0e-3f);
                        }
                        PPR_TEST_ASSERT(actual.m_alpha[offset] > 0.5f);
                    }
                }

                previous_history = actual.m_rgb;
                history_valid = true;
                previous_camera = camera;
            }
        };

        PPR_UNIT_TEST (gpu_probe_samples_match_cpu_pattern) {
            Gpu::Fixture fixture;
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const int2 window{37, 21};
            const auto grid = makePresentationGrid(window, 2u);
            PPR_TEST_ASSERT(grid.has_value());
            const auto world = Gpu::worldIdentity(11u);
            const auto camera = makeOrthoCamera(window, float3{0.0f, 0.0f, -1.0f});
            PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                fixture.m_rhi->getDevice(), camera, *grid, world, 0u, fixture.m_fence.completed()));
            const PresentationGrid effective = fixture.m_pass.effectiveGrid();
            rhi::ITexture &scene = fixture.m_pass.sceneTexture();
            rhi::ITextureView &depth = fixture.m_pass.sceneDepthView();
            const u64 serial = fixture.renderScene(*grid, 0u, float4{0.0f, 0.0f, 0.0f, 1.0f});
            const auto actual = fixture.dumpScene(scene, depth, effective);
            fixture.m_pass.discardUnsubmitted(serial);

            const auto expected = Oracle::makeProbeSamples(grid->m_raster, 1.0f);
            PPR_TEST_ASSERT(actual.size() == expected.size());
            for (std::size_t index = 0u; index < actual.size(); ++index) {
                const auto &sample = actual[index];
                const float3 rgb{
                    std::bit_cast<float>(sample[0u]), std::bit_cast<float>(sample[1u]),
                    std::bit_cast<float>(sample[2u])};
                Gpu::assertClose(rgb, expected[index], 1.0e-3f);
                PPR_TEST_ASSERT(sample[3u] == std::bit_cast<u32>(1.0f));
            }
        };

        PPR_UNIT_TEST (gpu_rendered_guard_contributes_on_all_sides) {
            Gpu::Fixture fixture;
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const auto world = Gpu::worldIdentity(12u);
            for (const int2 &window: {int2{19, 13}, int2{20, 13}, int2{19, 14}}) {
                const auto grid = makePresentationGrid(window, 1u);
                PPR_TEST_ASSERT(grid.has_value());
                std::array<float, 4> edge_max{};

                for (u32 phase = 0u; phase < 4u; ++phase) {
                    const float pan = phase >= 2u ? 0.25f : 0.0f;
                    const auto camera = makeOrthoCamera(window, float3{pan, 0.0f, -1.0f});
                    PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                        fixture.m_rhi->getDevice(), camera, *grid, world, 0u, fixture.m_fence.completed()));
                    assertSceneCrop(camera, fixture.m_pass.sceneCamera(), *grid, Gpu::phaseJitter(phase));
                    const auto frame = fixture.finishFrame(*grid, 2u, float4{0.0f, 0.0f, 0.0f, 1.0f});
                    PPR_TEST_ASSERT(fixture.m_pass.historyStamp().m_phase == phase);

                    const auto pixels = fixture.readResolved(frame.m_view, *grid);
                    const auto blue = [&](const i32 x, const i32 y) {
                        const auto index = static_cast<std::size_t>(y * grid->m_backing.x + x);
                        return static_cast<float>(pixels.m_rgb[index].z);
                    };

                    for (i32 y = 1; y + 1 < window.y; ++y) {
                        edge_max[0] = std::max(edge_max[0], blue(0, y));
                        edge_max[1] = std::max(edge_max[1], blue(window.x - 1, y));
                    }

                    for (i32 x = 1; x + 1 < window.x; ++x) {
                        edge_max[2] = std::max(edge_max[2], blue(x, 0));
                        edge_max[3] = std::max(edge_max[3], blue(x, window.y - 1));
                    }

                    PPR_TEST_ASSERT(blue(window.x / 2, window.y / 2) == 0.0f);
                }

                for (const float maximum: edge_max) {
                    PPR_TEST_ASSERT(maximum > 0.0f);
                }
            }
        };

        PPR_UNIT_TEST (gpu_constant_color_every_phase) {
            Gpu::Fixture fixture;
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const int2 window{23, 15};
            const auto grid = makePresentationGrid(window, 1u);
            PPR_TEST_ASSERT(grid.has_value());
            const auto camera = makeOrthoCamera(window, float3{0.0f, 0.0f, -1.0f});
            const auto world = Gpu::worldIdentity(4u);
            const float3 constant{0.25f, 0.5f, 0.75f};

            for (u32 phase = 0u; phase < 4u; ++phase) {
                const auto result = fixture.runFrame(
                    camera, *grid, world, 0u, 1u, float4{constant.x, constant.y, constant.z, 1.0f});
                const auto actual = fixture.readResolved(result.m_view, *grid);
                for (i32 y = 0; y < grid->m_resolved.y; ++y) {
                    for (i32 x = 0; x < grid->m_resolved.x; ++x) {
                        const auto offset = static_cast<std::size_t>(y) * static_cast<std::size_t>(grid->m_backing.x) +
                                            static_cast<std::size_t>(x);
                        Gpu::assertClose(actual.m_rgb[offset], constant, 1.0e-3f);
                    }
                }
            }
        };

        struct SceneMotionProbe {
            Gpu::Fixture m_fixture{};
            PresentationGrid m_grid{};
            CameraSnapshot m_camera{};

            void initialize() {
                m_fixture.initialize();
                const int2 window{24, 24};
                const auto grid = makePresentationGrid(window, 1u);
                PPR_TEST_ASSERT(grid.has_value());
                m_grid = *grid;
                m_camera = makeOrthoCamera(window, float3{0.0f, 0.0f, -1.0f});
            }

            u64 render(const u32 mode, const float motion = 0.0f, const std::optional<u64> baseline = std::nullopt) {
                auto &pass = m_fixture.m_pass;
                PPR_TEST_ASSERT(not pass.beginFrame(
                    m_fixture.m_rhi->getDevice(), m_camera, m_grid, Gpu::worldIdentity(21u), 0u,
                    m_fixture.m_fence.completed()));
                pass.stageMotionBaseline(baseline.value_or(pass.historyStamp().m_presentation_serial));
                const float depth = mode >= 17u ? 1.0f : 0.5f;
                return m_fixture.renderScene(
                    m_grid, mode, float4{motion, 0.0f, 0.0f, depth}, true, std::nullopt, std::nullopt,
                    pass.sceneMotionView());
            }

            [[nodiscard]] std::size_t offset(const int2 pixel) const noexcept {
                return static_cast<std::size_t>(pixel.y * m_grid.m_backing.x + pixel.x);
            }

            [[nodiscard]] float3 spatial(const int2 pixel, const u32 phase) const {
                const int2 raster = m_grid.m_raster + int2{3, 3};
                std::vector<float3> samples(static_cast<std::size_t>(raster.x * raster.y) * 4u, float3{1.0f});
                for (std::size_t i = 0u; i < samples.size(); i += 4u) {
                    samples[i] = float3{0.0f};
                    samples[i + 1u] = float3{0.0f};
                }

                const auto expected = Oracle::reconstructResolved(pixel, samples, raster, Gpu::phaseJitter(phase));
                PPR_TEST_ASSERT(expected.has_value());
                return expected->m_color;
            }

            void seed(const ResolvedHdrView &view, const int2 shifted) {
                auto history = m_fixture.readResolved(view, m_grid);
                std::ranges::fill(history.m_rgb, float3{0.125f});
                std::ranges::fill(history.m_alpha, 1.0f);
                history.m_rgb[offset(shifted)] = float3{0.875f};
                m_fixture.writeHistory(view, m_grid, history);
            }
        };

        PPR_UNIT_TEST (gpu_explicit_motion_reprojects_at_fixed_camera) {
            SceneMotionProbe probe;
            probe.initialize();
            PPR_DEFER {
                probe.m_fixture.shutdown();
            };

            const int2 pixel{8, 8};
            const int2 shifted{6, 8};
            auto previous = probe.m_fixture.resolveScene(probe.render(14u));
            for (const float motion: {-2.0f, 0.0f}) {
                for (u32 count = 0u; count < 4u; ++count) {
                    probe.seed(previous.m_view, shifted);
                    previous = probe.m_fixture.resolveScene(probe.render(15u, motion));
                    const auto phase = probe.m_fixture.m_pass.historyStamp().m_phase;
                    const auto current = probe.spatial(pixel, phase);
                    const auto output = probe.m_fixture.readResolved(previous.m_view, probe.m_grid);
                    const float weight = motion == 0.0f ? 0.95f : 0.75f;
                    const float3 prior{motion == 0.0f ? 0.125f : 0.875f};
                    Gpu::assertClose(
                        output.m_rgb[probe.offset(pixel)], (1.0f - weight) * current + weight * prior, 0.002f);
                }
            }
        };

        PPR_UNIT_TEST (gpu_motion_baseline_mismatch_uses_current_surface) {
            SceneMotionProbe probe;
            probe.initialize();
            PPR_DEFER {
                probe.m_fixture.shutdown();
            };

            const int2 pixel{8, 8};
            std::ignore = probe.m_fixture.resolveScene(probe.render(14u));
            const auto oldest = probe.render(15u, -2.0f);
            const auto delayed = probe.render(15u, -2.0f);
            const auto accepted = probe.m_fixture.resolveScene(oldest);
            probe.seed(accepted.m_view, int2{6, 8});

            const auto stale = probe.m_fixture.resolveScene(delayed);
            const auto phase = probe.m_fixture.m_pass.historyStamp().m_phase;
            const auto output = probe.m_fixture.readResolved(stale.m_view, probe.m_grid);
            Gpu::assertClose(output.m_rgb[probe.offset(pixel)], probe.spatial(pixel, phase), 0.001f);

            probe.seed(stale.m_view, int2{6, 8});
            const auto recovered = probe.m_fixture.resolveScene(probe.render(15u, -2.0f));
            const auto recovered_phase = probe.m_fixture.m_pass.historyStamp().m_phase;
            const auto next = probe.m_fixture.readResolved(recovered.m_view, probe.m_grid);
            Gpu::assertClose(
                next.m_rgb[probe.offset(pixel)], 0.25f * probe.spatial(pixel, recovered_phase) + float3{0.65625f},
                0.002f);
        };

        PPR_UNIT_TEST (gpu_motion_fresh_then_reused_and_revealed) {
            SceneMotionProbe probe;
            probe.initialize();
            PPR_DEFER {
                probe.m_fixture.shutdown();
            };

            const int2 pixel{4, 4};
            const auto offset = probe.offset(pixel);
            const auto born = probe.m_fixture.resolveScene(probe.render(14u));
            const auto first = probe.m_fixture.readResolved(born.m_view, probe.m_grid);
            Gpu::assertClose(first.m_rgb[offset], probe.spatial(pixel, 0u), 0.001f);

            // This phase's stencil includes (3,3)/0, the only unmatched tap.
            probe.seed(born.m_view, pixel);
            const auto matched = probe.m_fixture.resolveScene(probe.render(16u));
            const auto blended = probe.m_fixture.readResolved(matched.m_view, probe.m_grid);
            PPR_TEST_ASSERT(blended.m_rgb[offset].x > probe.spatial(pixel, 1u).x + 0.01f);

            probe.seed(matched.m_view, pixel);
            const auto revealed = probe.m_fixture.resolveScene(probe.render(17u));
            const auto fresh = probe.m_fixture.readResolved(revealed.m_view, probe.m_grid);
            const auto current = probe.spatial(pixel, 2u);
            PPR_TEST_ASSERT(Gpu::toHalf(fresh.m_rgb[offset].x) == Gpu::toHalf(current.x));
        };

        PPR_UNIT_TEST (gpu_motion_coverage_selects_current_visibility) {
            SceneMotionProbe probe;
            probe.initialize();
            PPR_DEFER {
                probe.m_fixture.shutdown();
            };

            const auto frame = probe.m_fixture.resolveScene(probe.render(21u));
            const auto output = probe.m_fixture.readResolved(frame.m_view, probe.m_grid);
            PPR_TEST_ASSERT(output.m_alpha[probe.offset(int2{4, 4})] == 1.5f);
        };

        PPR_UNIT_TEST (gpu_motion_mixed_reveal_and_ineligible_actor) {
            SceneMotionProbe probe;
            probe.initialize();
            PPR_DEFER {
                probe.m_fixture.shutdown();
            };

            const int2 pixel{4, 4};
            const auto offset = probe.offset(pixel);
            const auto prior = probe.m_fixture.resolveScene(probe.render(18u));
            probe.seed(prior.m_view, pixel);
            const auto revealed = probe.m_fixture.resolveScene(probe.render(19u));
            const auto output = probe.m_fixture.readResolved(revealed.m_view, probe.m_grid);
            PPR_TEST_ASSERT(Gpu::toHalf(output.m_rgb[offset].x) == Gpu::toHalf(probe.spatial(pixel, 1u).x));

            const auto actor = probe.m_fixture.resolveScene(probe.render(20u));
            const auto actor_output = probe.m_fixture.readResolved(actor.m_view, probe.m_grid);
            PPR_TEST_ASSERT(actor_output.m_alpha[offset] == 0.0f);
        };

        PPR_UNIT_TEST (gpu_motion_full_overlay_supersedes_every_prior_sample) {
            SceneMotionProbe probe;
            probe.initialize();
            PPR_DEFER {
                probe.m_fixture.shutdown();
            };

            const auto frame = probe.m_fixture.resolveScene(probe.render(22u));
            const auto output = probe.m_fixture.readResolved(frame.m_view, probe.m_grid);
            PPR_TEST_ASSERT(output.m_alpha[probe.offset(int2{4, 4})] == 2.0f);
        };

        PPR_UNIT_TEST (gpu_motion_drops_interfacial_history_when_only_one_material_remains) {
            SceneMotionProbe probe;
            probe.initialize();
            PPR_DEFER {
                probe.m_fixture.shutdown();
            };

            const int2 pixel{8, 8};
            const auto prior = probe.m_fixture.resolveScene(probe.render(23u));
            probe.seed(prior.m_view, pixel);

            const auto revealed = probe.m_fixture.resolveScene(probe.render(15u));
            const auto output = probe.m_fixture.readResolved(revealed.m_view, probe.m_grid);
            const auto phase = probe.m_fixture.m_pass.historyStamp().m_phase;
            const float current = probe.spatial(pixel, phase).x;
            PPR_TEST_ASSERT(Gpu::toHalf(output.m_rgb[probe.offset(pixel)].x) == Gpu::toHalf(current));
        };

        void exerciseParticleMotionRows(SceneMotionProbe &probe, ReconstructionPass &pass, GridPass &grid) {
            auto &fixture = probe.m_fixture;
            auto &device = fixture.m_rhi->getDevice();
            const auto buffer = [&](const auto &data) {
                rhi::BufferDesc desc{};
                desc.elementSize = static_cast<u32>(sizeof(data.front()));
                desc.size = data.size() * sizeof(data.front());
                desc.usage = rhi::BufferUsage::ShaderResource;
                desc.defaultState = rhi::ResourceState::ShaderResource;
                rhi::ComPtr<rhi::IBuffer> result;
                PPR_TEST_ASSERT(not make_error_code(device.createBuffer(desc, data.data(), result.writeRef())));
                return result;
            };

            GridStagedFrame stage{};
            stage.m_world_edge = WorldLightingPass::kWorldEdge;
            stage.m_terrain_visuals = {
                GridTerrainVisual{.m_material_id = 1u, .m_color_rgba = 0xff00ffffu, .m_ior = 1.0f},
                GridTerrainVisual{.m_material_id = 2u, .m_color_rgba = 0x00ffffffu, .m_ior = 1.0f}};
            PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));

            const auto live = std::make_shared<std::atomic<u64>>(1u);
            const auto publish = [&](const u64 epoch, const float x) {
                const bool relocate = epoch == 3u;
                const u32 count = relocate ? 4u : 3u;
                std::vector<GridParticleMetadataRow> rows(count);
                std::vector<std::array<float, 18u>> hot(count);
                std::vector<std::array<float, 7u>> cold(count);
                for (u32 row = 0u; row < count; ++row) {
                    const u32 id = (row + (relocate ? 1u : 2u)) * 10u;
                    rows[row] = {.m_id_low = id, .m_source_row = row, .m_material_temperature = 1u, .m_radius = 0.3f};
                    if (relocate and id == 40u) {
                        rows[row].m_material_temperature = 2u;
                    }

                    hot[row][0u] = (id == 20u ? x : 1.5f) + 3.0f;
                    hot[row][1u] = 4.0f;
                    hot[row][15u] = relocate and id == 30u ? 0.0f : 1.0f;
                    cold[row][1u] = 0.25f;
                    cold[row][2u] = 1.0f;
                }

                const auto metadata = prepareGridParticleMetadata(device, rows, count, 1.0, epoch);
                PPR_TEST_ASSERT(metadata.has_value());
                live->store(epoch, std::memory_order_release);
                const GridParticleGpuView view{
                    .m_numerical = buffer(hot),
                    .m_readonly = buffer(cold),
                    .m_metadata = *metadata,
                    .m_live_epoch = live,
                    .m_world = grid.activeWorldIdentity(),
                    .m_device_epoch = epoch,
                    .m_publication = epoch,
                    .m_joint_tick = epoch};
                PPR_TEST_ASSERT(not grid.applyGpuParticleView(view));
            };

            using RowBits = std::array<u32, 3u>;
            const auto draw = [&](std::span<RowBits> rows, const u32 drawn_classes = 2u) {
                PPR_TEST_ASSERT(not pass.beginFrame(
                    device, probe.m_camera, probe.m_grid, grid.activeWorldIdentity(), 0u, fixture.m_fence.completed()));
                PPR_TEST_ASSERT(not grid.update(TimeSpan{}, pass.sceneCamera()));
                auto &motion = pass.stagedParticleMotionFrame();
                const auto prepare = [&](const PreRenderContext &context) {
                    PPR_TEST_ASSERT(not grid.prepareGpuParticles(context));
                    PPR_TEST_ASSERT(not grid.prepareParticleMotion(context, motion));
                    pass.stageParticleDrawnClasses(drawn_classes);
                };
                const auto serial = fixture.renderScene(
                    probe.m_grid, 6u, float4{0.0f, 0.0f, 0.0f, 0.5f}, true, std::nullopt, prepare);
                grid.notifyFrameSubmitted(fixture.m_last_value);

                if (not rows.empty()) {
                    PPR_TEST_ASSERT(motion.m_deltas != nullptr);
                    PPR_TEST_ASSERT(
                        not make_error_code(device.readBuffer(motion.m_deltas, 0u, rows.size_bytes(), rows.data())));
                }

                return serial;
            };

            publish(1u, 1.0f);
            const u64 first = draw({});
            std::ignore = fixture.resolveScene(first);
            PPR_TEST_ASSERT(pass.acceptedParticleMotion().m_snapshot->m_identity.m_publication == 1u);

            publish(2u, 2.0f);
            pass.discardUnsubmitted(draw({}));
            PPR_TEST_ASSERT(pass.acceptedParticleMotion().m_snapshot->m_identity.m_publication == 1u);

            publish(3u, 5.0f);
            std::array<RowBits, 4u> rows{};
            const u64 moved = draw(rows);
            PPR_TEST_ASSERT(rows[0][2] == 0u);
            PPR_TEST_ASSERT(rows[1][2] != 0u and std::bit_cast<float>(rows[1][0]) == -4.0f);
            PPR_TEST_ASSERT(rows[2][2] == 0u and rows[3][2] == 0u);
            std::ignore = fixture.resolveScene(moved);

            // The solver can reuse its allocation. A held scene still
            // draws the renderer-owned snapshot captured at publication 3.
            live->store(4u, std::memory_order_release);
            const u64 held = draw(rows);
            PPR_TEST_ASSERT(rows[1][2] != 0u and std::bit_cast<float>(rows[1][0]) == 0.0f);
            std::ignore = fixture.resolveScene(held);
            PPR_TEST_ASSERT(pass.acceptedParticleMotion().m_snapshot->m_identity.m_publication == 3u);
        }

        PPR_UNIT_TEST (gpu_particle_motion_matches_accepted_rows) {
            SceneMotionProbe probe;
            probe.initialize();
            PPR_DEFER {
                probe.m_fixture.shutdown();
            };

            GridPass grid;
            PPR_TEST_ASSERT(not grid.initialize(
                *probe.m_fixture.m_rhi, *probe.m_fixture.m_shaders, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not grid.shutdown());
            };

            exerciseParticleMotionRows(probe, probe.m_fixture.m_pass, grid);
        };

        void exerciseParticleMotionAcceptance(SceneMotionProbe &probe, ReconstructionPass &pass) {
            auto &fixture = probe.m_fixture;
            auto &device = fixture.m_rhi->getDevice();
            const auto world = Gpu::worldIdentity(21u);
            const auto begin = [&](const u64 publication, const u32 classes, const u64 cut = 0u) {
                PPR_TEST_ASSERT(
                    not pass.beginFrame(device, probe.m_camera, probe.m_grid, world, cut, fixture.m_fence.completed()));
                auto snapshot = std::make_shared<GridParticleMotionSnapshot>();
                snapshot->m_identity = {.m_world = world, .m_publication = publication};
                pass.stagedParticleMotionFrame().m_snapshot = std::move(snapshot);
                pass.stageParticleDrawnClasses(classes);
            };
            const auto submit = [&] { return fixture.renderScene(probe.m_grid, 6u, float4{0.0f, 0.0f, 0.0f, 0.5f}); };

            begin(1u, 2u);
            const u64 accepted = submit();
            std::ignore = fixture.resolveScene(accepted);
            PPR_TEST_ASSERT(pass.acceptedParticleMotion().m_drawn_classes == 2u);

            begin(2u, 4u);
            pass.discardUnsubmitted();
            PPR_TEST_ASSERT(pass.acceptedParticleMotion().m_snapshot->m_identity.m_publication == 1u);

            begin(3u, 6u);
            const u64 rejected = submit();
            begin(4u, 4u);
            const u64 delayed = submit();
            pass.discardUnsubmitted(rejected);
            PPR_TEST_ASSERT(pass.historyStamp().m_presentation_serial == accepted);
            PPR_TEST_ASSERT(pass.acceptedParticleMotion().m_snapshot->m_identity.m_publication == 1u);

            std::ignore = fixture.resolveScene(delayed);
            PPR_TEST_ASSERT(pass.historyStamp().m_presentation_serial == delayed);
            PPR_TEST_ASSERT(pass.acceptedParticleMotion().m_snapshot->m_identity.m_publication == 4u);
            PPR_TEST_ASSERT(pass.acceptedParticleMotion().m_drawn_classes == 4u);

            begin(5u, 0u, 1u);
            PPR_TEST_ASSERT(not pass.stagedParticleMotionFrame().m_previous);
            std::ignore = fixture.resolveScene(submit());
            PPR_TEST_ASSERT(not pass.acceptedParticleMotion().m_snapshot);
        }

        PPR_UNIT_TEST (gpu_particle_motion_snapshot_follows_resolve_fence) {
            SceneMotionProbe probe;
            probe.initialize();
            PPR_DEFER {
                probe.m_fixture.shutdown();
            };

            exerciseParticleMotionAcceptance(probe, probe.m_fixture.m_pass);
        };

        PPR_UNIT_TEST (gpu_temporal_motion_and_offscreen_history) {
            Gpu::Fixture fixture;
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const int2 window{33, 17};
            const auto grid = makePresentationGrid(window, 1u);
            PPR_TEST_ASSERT(grid.has_value());
            const auto world = Gpu::worldIdentity(5u);
            const auto samples = Oracle::makeProbeSamples(grid->m_raster, 1.0f);

            float3 origin{0.0f, 0.0f, -1.0f};
            auto camera = makeOrthoCamera(window, origin);
            const auto first = fixture.runFrame(camera, *grid, world, 0u, 0u, float4{0.0f, 0.0f, 0.0f, 1.0f});
            auto previous_history = fixture.readResolved(first.m_view, *grid).m_rgb;
            auto previous_camera = camera;

            const std::array<float, 5> motions{0.0f, 0.1f, 0.3f, 0.5f, 40.0f};
            for (u32 index = 0u; index < motions.size(); ++index) {
                const float motion = motions[index];
                origin.x -= motion;
                camera = makeOrthoCamera(window, origin);
                const float tint = 0.9f - 0.1f * static_cast<float>(index);
                const u32 frame_phase = (index + 1u) % 4u;
                const auto result = fixture.runFrame(camera, *grid, world, 0u, 0u, float4{0.0f, 0.0f, 0.0f, tint});
                const auto expected = Oracle::expectedFrame(
                    samples, *grid, camera, frame_phase, true, previous_history, *grid, previous_camera, tint);
                const auto current_only = Oracle::expectedFrame(
                    samples, *grid, camera, frame_phase, false, previous_history, *grid, previous_camera, tint);
                const auto actual = fixture.readResolved(result.m_view, *grid);

                u32 blended = 0u;
                for (i32 y = 0; y < grid->m_resolved.y; ++y) {
                    for (i32 x = 0; x < grid->m_resolved.x; ++x) {
                        const auto offset = static_cast<std::size_t>(y) * static_cast<std::size_t>(grid->m_backing.x) +
                                            static_cast<std::size_t>(x);
                        if (motion >= 1.0f or Gpu::interiorBlendPixel(x, y, *grid)) {
                            Gpu::assertClose(actual.m_rgb[offset], expected[offset], 3.0e-3f);
                        }
                        const float3 delta = expected[offset] - current_only[offset];
                        if (std::abs(delta.x) + std::abs(delta.y) + std::abs(delta.z) > 1.0e-4f) {
                            ++blended;
                        }
                    }
                }

                if (motion >= 0.1f and motion < 1.0f) {
                    PPR_TEST_ASSERT(blended > 0u);
                }

                if (motion >= 1.0f) {
                    // Large motion leaves the valid history rectangle: every pixel
                    // is current-only, never a clamped edge sample.
                    for (i32 y = 0; y < grid->m_resolved.y; ++y) {
                        for (i32 x = 0; x < grid->m_resolved.x; ++x) {
                            const auto offset = static_cast<std::size_t>(y) *
                                                    static_cast<std::size_t>(grid->m_backing.x) +
                                                static_cast<std::size_t>(x);
                            Gpu::assertClose(actual.m_rgb[offset], current_only[offset], 3.0e-3f);
                        }
                    }
                }

                previous_history = actual.m_rgb;
                previous_camera = camera;
            }
        };

        PPR_UNIT_TEST (gpu_padding_history_is_never_read) {
            Gpu::Fixture fixture;
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            // R=3, S=2, B=4: the resolved backing carries one padded column.
            const int2 window{5, 5};
            const auto grid = makePresentationGrid(window, 2u);
            PPR_TEST_ASSERT(grid.has_value());
            PPR_TEST_ASSERT(same(grid->m_resolved, int2(3, 3)));
            PPR_TEST_ASSERT(same(grid->m_backing, int2(4, 4)));
            const auto world = Gpu::worldIdentity(6u);
            const auto samples = Oracle::makeProbeSamples(grid->m_raster, 1.0f);

            const auto first_camera = makeOrthoCamera(window, float3{-0.4f, 0.0f, -1.0f});
            const auto first = fixture.runFrame(first_camera, *grid, world, 0u, 0u, float4{0.0f, 0.0f, 0.0f, 1.0f});
            const auto previous = fixture.readResolved(first.m_view, *grid);
            fixture.writeHistory(first.m_view, *grid, previous);

            const auto camera = makeOrthoCamera(window, float3{0.0f, 0.0f, -1.0f});
            const auto result = fixture.runFrame(camera, *grid, world, 0u, 0u, float4{0.0f, 0.0f, 0.0f, 0.8f});
            const auto expected = Oracle::expectedFrame(
                samples, *grid, camera, 1u, true, previous.m_rgb, *grid, first_camera, 0.8f);
            const auto current_only = Oracle::expectedFrame(
                samples, *grid, camera, 1u, false, previous.m_rgb, *grid, first_camera, 0.8f);
            const auto actual = fixture.readResolved(result.m_view, *grid);

            for (i32 y = 0; y < grid->m_resolved.y; ++y) {
                for (i32 x = 0; x < grid->m_resolved.x; ++x) {
                    const auto offset = static_cast<std::size_t>(y) * static_cast<std::size_t>(grid->m_backing.x) +
                                        static_cast<std::size_t>(x);
                    if (Gpu::interiorBlendPixel(x, y, *grid)) {
                        Gpu::assertClose(actual.m_rgb[offset], expected[offset], 3.0e-3f);
                    }
                }
            }

            // The rightmost column wants a nonzero padded texel and falls back
            // to the current reconstruction instead of clamped poison.
            for (i32 y = 0; y < grid->m_resolved.y; ++y) {
                const auto offset = static_cast<std::size_t>(y) * static_cast<std::size_t>(grid->m_backing.x) +
                                    static_cast<std::size_t>(grid->m_resolved.x - 1);
                if (y > 0 and y + 1 < grid->m_resolved.y) {
                    Gpu::assertClose(actual.m_rgb[offset], current_only[offset], 3.0e-3f);
                }
                PPR_TEST_ASSERT(actual.m_rgb[offset].x < 100.0f);
            }
        };

        PPR_UNIT_TEST (gpu_history_reset_and_preserve_matrix) {
            Gpu::Fixture fixture;
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const int2 window{21, 13};
            const auto grid0 = makePresentationGrid(window, 2u);
            PPR_TEST_ASSERT(grid0.has_value());
            const auto grid1 = makePresentationGrid(int2{23, 15}, 2u);
            PPR_TEST_ASSERT(grid1.has_value());
            const auto world0 = Gpu::worldIdentity(7u);
            const auto world1 = Gpu::worldIdentity(8u);
            CameraSnapshot camera = makeOrthoCamera(window, float3{0.0f, 0.0f, -1.0f});

            const auto first = fixture.runFrame(camera, *grid0, world0, 0u, 0u, float4{0.0f, 0.0f, 0.0f, 1.0f});
            auto previous = fixture.readResolved(first.m_view, *grid0);
            auto previous_camera = camera;
            auto previous_grid = *grid0;
            auto previous_world = world0;
            u64 previous_cut = 0u;
            u32 committed_phase = 0u;

            const auto check = [&](const PresentationGrid &grid, const CameraSnapshot &frame_camera,
                                   const GridWorldIdentity world, const u64 cut, const float tint) {
                const bool reset = previous_world != world or previous_cut != cut or not (previous_grid == grid);
                if (reset) {
                    committed_phase = 0u;
                } else {
                    committed_phase = (committed_phase + 1u) % 4u;
                }

                const auto samples = Oracle::makeProbeSamples(grid.m_raster, 1.0f);
                const auto result = fixture.runFrame(
                    frame_camera, grid, world, cut, 0u, float4{0.0f, 0.0f, 0.0f, tint});
                const auto expected = Oracle::expectedFrame(
                    samples, grid, frame_camera, committed_phase, not reset, previous.m_rgb, previous_grid,
                    previous_camera, tint);
                const auto current_only = Oracle::expectedFrame(
                    samples, grid, frame_camera, committed_phase, false, previous.m_rgb, previous_grid, previous_camera,
                    tint);
                const auto actual = fixture.readResolved(result.m_view, grid);
                u32 blended = 0u;
                for (i32 y = 0; y < grid.m_resolved.y; ++y) {
                    for (i32 x = 0; x < grid.m_resolved.x; ++x) {
                        const auto offset = static_cast<std::size_t>(y) * static_cast<std::size_t>(grid.m_backing.x) +
                                            static_cast<std::size_t>(x);
                        if (reset or Gpu::interiorBlendPixel(x, y, grid)) {
                            Gpu::assertClose(actual.m_rgb[offset], expected[offset], 3.0e-3f);
                        }
                        const float3 delta = expected[offset] - current_only[offset];
                        if (std::abs(delta.x) + std::abs(delta.y) + std::abs(delta.z) > 1.0e-4f) {
                            ++blended;
                        }
                    }
                }

                if (reset) {
                    PPR_TEST_ASSERT(blended == 0u);
                } else {
                    PPR_TEST_ASSERT(blended > 0u);
                }

                previous = actual;
                previous_camera = frame_camera;
                previous_grid = grid;
                previous_world = world;
                previous_cut = cut;
            };

            // World replacement resets; the next accepted frame re-establishes it.
            camera = makeOrthoCamera(window, float3{0.0f, 0.0f, -1.0f});
            check(*grid0, camera, world1, 0u, 0.3f);
            check(*grid0, camera, world1, 0u, 0.6f);

            // Explicit camera cut resets.
            check(*grid0, camera, world1, 1u, 0.8f);
            check(*grid0, camera, world1, 1u, 0.5f);

            // W/P/R/S/B change resets.
            camera = makeOrthoCamera(int2{23, 15}, float3{0.0f, 0.0f, -1.0f});
            check(*grid1, camera, world1, 1u, 0.4f);
            check(*grid1, camera, world1, 1u, 0.7f);

            // W-only change (same P/R/S/B) resets.
            const int2 window_only{24, 16};
            const auto grid_w = makePresentationGrid(window_only, 2u);
            PPR_TEST_ASSERT(grid_w.has_value());
            PPR_TEST_ASSERT(same(grid_w->m_resolved, grid1->m_resolved));
            PPR_TEST_ASSERT(same(grid_w->m_raster, grid1->m_raster));
            PPR_TEST_ASSERT(same(grid_w->m_backing, grid1->m_backing));
            camera = makeOrthoCamera(window_only, float3{0.0f, 0.0f, -1.0f});
            check(*grid_w, camera, world1, 1u, 0.2f);
            check(*grid_w, camera, world1, 1u, 0.3f);

            // Ordinary pan and zoom reproject; exposure/bloom/sky have no input
            // here, so an unchanged pass configuration also keeps history.
            camera = makeOrthoCamera(window_only, float3{0.3f, 0.0f, -1.0f});
            check(*grid_w, camera, world1, 1u, 0.9f);
            camera = makeOrthoCamera(window_only, float3{0.3f, 0.0f, -1.0f}, 1.5f);
            check(*grid_w, camera, world1, 1u, 0.6f);
            check(*grid_w, camera, world1, 1u, 0.5f);

            // P-only change (window unchanged) also resets.
            const auto grid_p = makePresentationGrid(window_only, 1u);
            PPR_TEST_ASSERT(grid_p.has_value());
            camera = makeOrthoCamera(window_only, float3{0.3f, 0.0f, -1.0f});
            check(*grid_p, camera, world1, 1u, 0.35f);
            check(*grid_p, camera, world1, 1u, 0.45f);

            const ReconstructionPass::SceneInputs frozen{
                .m_stationary_particles = GridParticlePresentationIdentity{.m_world = world1, .m_publication = 1u}};
            const auto render_frozen = [&](const bool drawn, const bool reset) {
                PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                    fixture.m_rhi->getDevice(), camera, *grid_p, world1, 1u, fixture.m_fence.completed(), false,
                    frozen));
                const auto jitter = fixture.m_pass.sceneCamera().m_jitter;

                if (not drawn) {
                    fixture.m_pass.omitStagedStationaryParticles();
                }

                std::ignore = fixture.finishFrame(*grid_p, 0u, float4{0.0f, 0.0f, 0.0f, 0.5f});
                PPR_TEST_ASSERT(fixture.m_pass.historyStamp().m_reset == reset);
                return jitter;
            };

            std::ignore = render_frozen(true, true);
            std::ignore = render_frozen(true, false);
            std::ignore = render_frozen(false, true);
            const auto skip_jitter = render_frozen(false, false);
            const auto next_skip_jitter = render_frozen(false, false);
            PPR_TEST_ASSERT(not same(skip_jitter, next_skip_jitter));
            std::ignore = render_frozen(true, true);
        };

        PPR_UNIT_TEST (gpu_uncommitted_attempt_does_not_advance_history) {
            Gpu::Fixture fixture;
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const int2 window{17, 11};
            const auto grid = makePresentationGrid(window, 1u);
            PPR_TEST_ASSERT(grid.has_value());
            const auto world = Gpu::worldIdentity(9u);
            const auto samples = Oracle::makeProbeSamples(grid->m_raster, 1.0f);
            auto camera = makeOrthoCamera(window, float3{0.0f, 0.0f, -1.0f});
            auto other_camera = makeOrthoCamera(window, float3{1.3f, 0.4f, -1.0f});

            const auto first = fixture.runFrame(camera, *grid, world, 0u, 0u, float4{0.0f, 0.0f, 0.0f, 1.0f});
            const auto previous = fixture.readResolved(first.m_view, *grid);

            // beginFrame alone proposes phase 1 but commits nothing.
            PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                fixture.m_rhi->getDevice(), other_camera, *grid, world, 0u, fixture.m_fence.completed()));
            const float2 proposed = fixture.m_pass.sceneCamera().m_jitter;
            fixture.m_pass.discardUnsubmitted();

            // A stage-A scene write whose stage B is abandoned also commits no
            // camera/history role.
            PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                fixture.m_rhi->getDevice(), other_camera, *grid, world, 0u, fixture.m_fence.completed()));
            const u64 serial = fixture.renderScene(*grid, 0u, float4{0.0f, 0.0f, 0.0f, 0.2f});
            fixture.m_pass.discardUnsubmitted(serial);

            PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                fixture.m_rhi->getDevice(), camera, *grid, world, 0u, fixture.m_fence.completed()));
            PPR_TEST_ASSERT(same(fixture.m_pass.sceneCamera().m_jitter, proposed));
            const auto result = fixture.finishFrame(*grid, 0u, float4{0.0f, 0.0f, 0.0f, 0.9f});

            const auto expected = Oracle::expectedFrame(
                samples, *grid, camera, 1u, true, previous.m_rgb, *grid, camera, 0.9f);
            const auto actual = fixture.readResolved(result.m_view, *grid);
            for (i32 y = 0; y < grid->m_resolved.y; ++y) {
                for (i32 x = 0; x < grid->m_resolved.x; ++x) {
                    const auto offset = static_cast<std::size_t>(y) * static_cast<std::size_t>(grid->m_backing.x) +
                                        static_cast<std::size_t>(x);
                    if (Gpu::interiorBlendPixel(x, y, *grid)) {
                        Gpu::assertClose(actual.m_rgb[offset], expected[offset], 3.0e-3f);
                    }
                }
            }
        };

        PPR_UNIT_TEST (gpu_unaccepted_extent_change_preserves_committed_history) {
            Gpu::Fixture fixture;
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const int2 window0{17, 11};
            const int2 window1{19, 13};
            const auto grid0 = makePresentationGrid(window0, 1u);
            const auto grid1 = makePresentationGrid(window1, 1u);
            PPR_TEST_ASSERT(grid0.has_value() and grid1.has_value());
            const auto world = Gpu::worldIdentity(12u);
            const auto camera0 = makeOrthoCamera(window0, float3{0.0f, 0.0f, -1.0f});
            const auto camera1 = makeOrthoCamera(window1, float3{0.0f, 0.0f, -1.0f});
            const auto samples = Oracle::makeProbeSamples(grid0->m_raster, 1.0f);

            const auto first = fixture.runFrame(camera0, *grid0, world, 0u, 0u, float4{0.0f, 0.0f, 0.0f, 1.0f});
            auto committed_view = first.m_view;
            auto committed = fixture.readResolved(committed_view, *grid0);

            // Exposure/bloom/sky-hour edits never enter this pass. A frame with
            // the same camera/world/grid and a changed scene tint therefore
            // continues the accepted history instead of resetting it.
            const auto settings = fixture.runFrame(camera0, *grid0, world, 0u, 0u, float4{0.0f, 0.0f, 0.0f, 0.7f});
            const auto settings_expected = Oracle::expectedFrame(
                samples, *grid0, camera0, 1u, true, committed.m_rgb, *grid0, camera0, 0.7f);
            const auto settings_actual = fixture.readResolved(settings.m_view, *grid0);
            for (i32 y = 0; y < grid0->m_resolved.y; ++y) {
                for (i32 x = 0; x < grid0->m_resolved.x; ++x) {
                    const auto offset = static_cast<std::size_t>(y) * static_cast<std::size_t>(grid0->m_backing.x) +
                                        static_cast<std::size_t>(x);
                    if (Gpu::interiorBlendPixel(x, y, *grid0)) {
                        Gpu::assertClose(settings_actual.m_rgb[offset], settings_expected[offset], 3.0e-3f);
                    }
                }
            }
            committed_view = settings.m_view;
            committed = settings_actual;

            // A tentative G1 extent is allocated and its stage-A scene is even
            // submitted, but stage B is never accepted. The committed G0 pair
            // must remain byte-identical and usable.
            PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                fixture.m_rhi->getDevice(), camera1, *grid1, world, 0u, fixture.m_fence.completed()));
            const u64 serial = fixture.renderScene(*grid1, 0u, float4{0.0f, 0.0f, 0.0f, 0.2f});
            {
                auto &device = fixture.m_rhi->getDevice();
                rhi::ComPtr<rhi::ICommandEncoder> encoder;
                PPR_TEST_ASSERT(not make_error_code(fixture.m_queue->createCommandEncoder(encoder.writeRef())));
                const PreRenderContext context{device, *encoder, fixture.m_fence.completed(), {}};
                PPR_TEST_ASSERT(not fixture.m_pass.prepare(context, serial));
            }
            fixture.m_pass.discardUnsubmitted(serial);

            const auto after_discard = fixture.readResolved(committed_view, *grid0);
            PPR_TEST_ASSERT(after_discard.m_rgb.size() == committed.m_rgb.size());
            for (std::size_t index = 0u; index < committed.m_rgb.size(); ++index) {
                PPR_TEST_ASSERT(after_discard.m_rgb[index].x == committed.m_rgb[index].x);
                PPR_TEST_ASSERT(after_discard.m_rgb[index].y == committed.m_rgb[index].y);
                PPR_TEST_ASSERT(after_discard.m_rgb[index].z == committed.m_rgb[index].z);
            }

            // A same-allocation reset request (changed W/R, identical S/B) reuses
            // the committed pair but writes its non-committed member, so even
            // that definite discard leaves the accepted history bytes intact.
            const auto grid_w = makePresentationGrid(int2{18, 11}, 1u);
            PPR_TEST_ASSERT(grid_w.has_value());
            const auto camera_w = makeOrthoCamera(int2{18, 11}, float3{0.0f, 0.0f, -1.0f});
            PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                fixture.m_rhi->getDevice(), camera_w, *grid_w, world, 0u, fixture.m_fence.completed()));
            fixture.m_pass.discardUnsubmitted();
            const auto after_extent_match_discard = fixture.readResolved(committed_view, *grid0);
            for (std::size_t index = 0u; index < committed.m_rgb.size(); ++index) {
                PPR_TEST_ASSERT(after_extent_match_discard.m_rgb[index].x == committed.m_rgb[index].x);
                PPR_TEST_ASSERT(after_extent_match_discard.m_rgb[index].y == committed.m_rgb[index].y);
                PPR_TEST_ASSERT(after_extent_match_discard.m_rgb[index].z == committed.m_rgb[index].z);
            }

            // The next accepted G0 frame must advance phase exactly once and
            // blend against the old G0 history, not uninitialized bytes.
            PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                fixture.m_rhi->getDevice(), camera0, *grid0, world, 0u, fixture.m_fence.completed()));
            const float2 jitter = Gpu::phaseJitter(2u);
            const int2 physical_raster = grid0->m_raster + int2{3, 3};
            PPR_TEST_ASSERT(same(
                fixture.m_pass.sceneCamera().m_jitter, float2{
                                                           2.0f * jitter.x / static_cast<float>(physical_raster.x),
                                                           -2.0f * jitter.y / static_cast<float>(physical_raster.y)}));
            const auto result = fixture.finishFrame(*grid0, 0u, float4{0.0f, 0.0f, 0.0f, 0.6f});
            const auto expected = Oracle::expectedFrame(
                samples, *grid0, camera0, 2u, true, committed.m_rgb, *grid0, camera0, 0.6f);
            const auto actual = fixture.readResolved(result.m_view, *grid0);
            for (i32 y = 0; y < grid0->m_resolved.y; ++y) {
                for (i32 x = 0; x < grid0->m_resolved.x; ++x) {
                    const auto offset = static_cast<std::size_t>(y) * static_cast<std::size_t>(grid0->m_backing.x) +
                                        static_cast<std::size_t>(x);
                    if (Gpu::interiorBlendPixel(x, y, *grid0)) {
                        Gpu::assertClose(actual.m_rgb[offset], expected[offset], 3.0e-3f);
                    }
                }
            }
        };

        PPR_UNIT_TEST (gpu_busy_extent_change_preserves_committed_history) {
            Gpu::Fixture fixture;
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const int2 window0{13, 9};
            const int2 window1{15, 11};
            const auto grid0 = makePresentationGrid(window0, 1u);
            const auto grid1 = makePresentationGrid(window1, 1u);
            PPR_TEST_ASSERT(grid0.has_value() and grid1.has_value());
            const auto world = Gpu::worldIdentity(13u);
            const auto camera0 = makeOrthoCamera(window0, float3{0.0f, 0.0f, -1.0f});
            const auto camera1 = makeOrthoCamera(window1, float3{0.0f, 0.0f, -1.0f});
            const auto samples = Oracle::makeProbeSamples(grid0->m_raster, 1.0f);

            // Three submitted-but-uncompleted frames occupy every root slot.
            Gpu::Fixture::FrameResult third{};
            for (u32 index = 0u; index < 3u; ++index) {
                PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                    fixture.m_rhi->getDevice(), camera0, *grid0, world, 0u, fixture.m_fence.completed()));
                third = fixture.finishFrame(*grid0, 0u, float4{0.0f, 0.0f, 0.0f, 1.0f}, false);
            }

            // Busy admission proposes nothing and allocates nothing.
            PPR_TEST_ASSERT(
                fixture.m_pass.beginFrame(
                    fixture.m_rhi->getDevice(), camera1, *grid1, world, 0u, fixture.m_fence.completed()) ==
                std::errc::device_or_resource_busy);

            PPR_TEST_ASSERT(not fixture.m_fence.waitFor(fixture.m_last_value));
            PPR_TEST_ASSERT(not fixture.m_pass.collectCompleted(fixture.m_fence.completed()));
            const auto reference = fixture.readResolved(third.m_view, *grid0);

            PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                fixture.m_rhi->getDevice(), camera0, *grid0, world, 0u, fixture.m_fence.completed()));
            const auto result = fixture.finishFrame(*grid0, 0u, float4{0.0f, 0.0f, 0.0f, 0.7f});
            const auto expected = Oracle::expectedFrame(
                samples, *grid0, camera0, 3u, true, reference.m_rgb, *grid0, camera0, 0.7f);
            const auto actual = fixture.readResolved(result.m_view, *grid0);
            for (i32 y = 0; y < grid0->m_resolved.y; ++y) {
                for (i32 x = 0; x < grid0->m_resolved.x; ++x) {
                    const auto offset = static_cast<std::size_t>(y) * static_cast<std::size_t>(grid0->m_backing.x) +
                                        static_cast<std::size_t>(x);
                    if (Gpu::interiorBlendPixel(x, y, *grid0)) {
                        Gpu::assertClose(actual.m_rgb[offset], expected[offset], 3.0e-3f);
                    }
                }
            }
        };

        PPR_UNIT_TEST (gpu_resource_reuse_waits_for_reader_fence) {
            Gpu::Fixture fixture;
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const int2 window{13, 9};
            const auto grid = makePresentationGrid(window, 1u);
            PPR_TEST_ASSERT(grid.has_value());
            const auto world = Gpu::worldIdentity(10u);
            const auto camera = makeOrthoCamera(window, float3{0.0f, 0.0f, -1.0f});
            auto &device = fixture.m_rhi->getDevice();

            // Three submitted-but-uncompleted frames occupy all root slots.
            for (u32 index = 0u; index < 3u; ++index) {
                PPR_TEST_ASSERT(
                    not fixture.m_pass.beginFrame(device, camera, *grid, world, 0u, fixture.m_fence.completed()));
                const auto result = fixture.finishFrame(*grid, 0u, float4{0.0f, 0.0f, 0.0f, 1.0f}, false);
                std::ignore = result;
            }

            PPR_TEST_ASSERT(
                fixture.m_pass.beginFrame(device, camera, *grid, world, 0u, fixture.m_fence.completed()) ==
                std::errc::device_or_resource_busy);

            // A different extent allocates new resources while the old ones stay
            // deferred for their readers; it does not overwrite them in flight.
            const auto resized = makePresentationGrid(int2{15, 9}, 1u);
            PPR_TEST_ASSERT(resized.has_value());
            PPR_TEST_ASSERT(
                fixture.m_pass.beginFrame(device, camera, *resized, world, 0u, fixture.m_fence.completed()) ==
                std::errc::device_or_resource_busy);

            PPR_TEST_ASSERT(not fixture.m_fence.waitFor(fixture.m_last_value));
            PPR_TEST_ASSERT(not fixture.m_pass.collectCompleted(fixture.m_fence.completed()));
            PPR_TEST_ASSERT(
                not fixture.m_pass.beginFrame(device, camera, *resized, world, 0u, fixture.m_fence.completed()));
            fixture.m_pass.discardUnsubmitted();
        };

        // ------------------------------------------------------------------
        // depth-aware history
        // ------------------------------------------------------------------

        PPR_UNIT_TEST (gpu_perspective_front_backdrop_and_wall_at_zoom_limits) {
            Gpu::Fixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const int2 window{18, 12};
            const auto grid = makePresentationGrid(window, 1u);
            PPR_TEST_ASSERT(grid.has_value());
            auto &device = fixture.m_rhi->getDevice();
            constexpr float h = 1.0f / 3.0f;
            constexpr float aspect = 1.5f;
            constexpr float backdrop_z = 0.5f + h / 1024.0f;
            GridPass background_grid{};
            GridPass::GridStagedFrame stage{};
            stage.m_cell_size_m = h;
            PPR_TEST_ASSERT(not background_grid.applyStagedFrame(stage));
            PPR_TEST_ASSERT(background_grid.backdropReceiverZ() == backdrop_z);

            const float2 pan{0.25f * h, -0.5f * h};
            const int2 pixel{8, 6};
            const auto index = static_cast<std::size_t>(pixel.y * grid->m_backing.x + pixel.x);
            u64 cut = 0u;

            const auto camera_at = [&](const float2 centre, const float height) {
                const CameraModel model = makePlaneCameraModel(centre, height, h, h);
                CameraSnapshot camera{};
                camera = model;
                camera.m_view = float4x4::translate(-model.m_origin.x, -model.m_origin.y, -model.m_origin.z);
                camera.m_projection = rhi::getPerspectiveMatrix(model.m_fov, aspect, model.m_z_near, model.m_z_far);
                camera.m_view_projection = camera.m_view * camera.m_projection;
                camera.m_invert_view_projection = inverse(camera.m_view_projection);
                camera.m_viewport_size = float2{18.0f, 12.0f};
                return camera;
            };

            for (const float height: {8.0f * h, 1024.0f * h / aspect}) {
                const CameraSnapshot camera = camera_at(pan, height);
                const CameraSnapshot previous = camera_at(float2{zero_v}, height);
                for (const float plane: {0.0f, backdrop_z, 0.75f * h}) {
                    const bool backdrop = plane == backdrop_z;
                    const float view_z = plane - camera.m_origin.z;
                    const float scale = camera.m_z_far / (camera.m_z_far - camera.m_z_near);
                    const float d32 = scale * (1.0f - camera.m_z_near / view_z);
                    const auto world = Gpu::worldIdentity(21u);
                    const ReconstructionPass::SceneInputs inputs{
                        .m_cell_size_m = h, .m_backdrop_world_z = background_grid.backdropReceiverZ()};
                    const float4 scene_data{0.25f, 0.5f, 0.75f, backdrop ? 1.0f : d32};

                    PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                        device, previous, *grid, world, ++cut, fixture.m_fence.completed(), false, inputs));
                    const auto first = fixture.finishFrame(*grid, 3u, scene_data);
                    auto history = fixture.readResolved(first.m_view, *grid);
                    PPR_TEST_ASSERT(fixture.m_pass.historyStamp().m_reset);
                    PPR_TEST_ASSERT(std::abs(history.m_alpha[index] - view_z) < 0.001f * view_z);

                    // A linear previous colour field gives its exact bilinear
                    // expectation at any predicted resolved pixel position.
                    const auto previous_color = [](const float x, const float y) { return 0.03f * x + 0.025f * y; };
                    for (i32 y = 0; y < grid->m_resolved.y; ++y) {
                        for (i32 x = 0; x < grid->m_resolved.x; ++x) {
                            const float value = previous_color(
                                static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f);
                            history.m_rgb[static_cast<std::size_t>(y * grid->m_backing.x + x)] = float3{
                                value, value, value};
                        }
                    }
                    fixture.writeHistory(first.m_view, *grid, history);

                    PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                        device, camera, *grid, world, cut, fixture.m_fence.completed(), false, inputs));
                    // Phase one adds a half-raster-texel X shift. An all-clear
                    // stencil keeps the logical centre ray; equal covered
                    // depths retain the first residue-20 address (0,0), sample 0.
                    const float2 logical_position{8.5f, 6.5f};
                    const float2 hit_position = backdrop ? logical_position : float2{7.75f, 6.25f};
                    const float2 raster_position = float2{1.5f, 1.0f} + 0.5f * hit_position;
                    const PresentationGrid effective = fixture.m_pass.effectiveGrid();
                    const float2 raster_ndc{
                        2.0f * raster_position.x / static_cast<float>(effective.m_raster.x) - 1.0f,
                        1.0f - 2.0f * raster_position.y / static_cast<float>(effective.m_raster.y)};
                    const auto &raster_camera = fixture.m_pass.sceneCamera();
                    const float4 world_h = float4{raster_ndc.x, raster_ndc.y, d32, 1.0f} *
                                           raster_camera.m_invert_jittered_view_projection;
                    const float4 predicted = (world_h / world_h.w) * previous.m_view_projection;

                    // Closed-form change in previous resolved coordinates
                    // from translating the eye on this particular depth plane.
                    const float metres_per_pixel = height *
                                                   view_z /
                                                   (-camera.m_origin.z * static_cast<float>(window.y));
                    const float2 expected{
                        hit_position.x + pan.x / metres_per_pixel, hit_position.y - pan.y / metres_per_pixel};
                    PPR_TEST_ASSERT(std::abs(predicted.w - view_z) < 0.001f * view_z);
                    PPR_TEST_ASSERT(std::abs((predicted.x / predicted.w + 1.0f) * 9.0f - expected.x) < 0.004f);
                    PPR_TEST_ASSERT(std::abs((1.0f - predicted.y / predicted.w) * 6.0f - expected.y) < 0.004f);

                    const auto frame = fixture.finishFrame(*grid, 6u, scene_data);
                    const auto output = fixture.readResolved(frame.m_view, *grid);
                    PPR_TEST_ASSERT(not fixture.m_pass.historyStamp().m_reset);
                    PPR_TEST_ASSERT(std::abs(output.m_alpha[index] - view_z) < 0.001f * view_z);

                    // `expected` is the previous resolved position of the
                    // foremost sample and `hit_position` its current position.
                    // History belongs to the output centre, so advance the
                    // centre by the sample's motion instead of sampling the
                    // sample's absolute previous position.
                    const float2 sample_motion{expected.x - hit_position.x, expected.y - hit_position.y};
                    const float2 history_position{
                        logical_position.x + sample_motion.x, logical_position.y + sample_motion.y};

                    // The mode-six residue has node values .5, .5, 1, 1.
                    const float motion = length(sample_motion);
                    const float current_weight = 0.05f + 0.20f * std::clamp((motion - 0.1f) / 0.4f, 0.0f, 1.0f);
                    const float rgb = 0.75f * current_weight +
                                      previous_color(history_position.x, history_position.y) * (1.0f - current_weight);
                    Gpu::assertClose(output.m_rgb[index], float3{rgb, rgb, rgb}, 3.0e-3f);
                }
            }
        };

        PPR_UNIT_TEST (gpu_sloped_wall_uses_foremost_sample_hit) {
            Gpu::Fixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const int2 window{18, 12};
            const auto grid = makePresentationGrid(window, 1u);
            PPR_TEST_ASSERT(grid.has_value());
            CameraSnapshot camera{};
            camera.m_origin = float3{0.0f, 0.0f, -4.0f};
            camera.m_view = float4x4::translate(0.0f, 0.0f, 4.0f);
            camera.m_projection = rhi::getPerspectiveMatrix(1.0f, 1.5f, 1.0f, 32.0f);
            camera.m_view_projection = camera.m_view * camera.m_projection;
            camera.m_invert_view_projection = inverse(camera.m_view_projection);
            camera.m_viewport_size = float2{18.0f, 12.0f};
            const auto world = Gpu::worldIdentity(23u);
            constexpr float base_depth = 24.0f / 31.0f;
            const float4 scene_data{0.25f, 0.5f, 0.75f, base_depth};
            auto &device = fixture.m_rhi->getDevice();

            PPR_TEST_ASSERT(
                not fixture.m_pass.beginFrame(device, camera, *grid, world, 1u, fixture.m_fence.completed()));
            const auto first = fixture.finishFrame(*grid, 3u, scene_data);
            auto history = fixture.readResolved(first.m_view, *grid);
            const auto previous_color = [](const float2 position) { return 0.045f * position.x + 0.025f * position.y; };

            for (i32 y = 0; y < grid->m_resolved.y; ++y) {
                for (i32 x = 0; x < grid->m_resolved.x; ++x) {
                    const float value = previous_color(float2{float(x) + 0.5f, float(y) + 0.5f});
                    history.m_rgb[static_cast<std::size_t>(y * grid->m_backing.x + x)] = float3{value, value, value};
                }
            }

            fixture.writeHistory(first.m_view, *grid, history);
            PPR_TEST_ASSERT(
                not fixture.m_pass.beginFrame(device, camera, *grid, world, 1u, fixture.m_fence.completed()));
            const auto raster_camera = fixture.m_pass.sceneCamera();
            const auto effective = fixture.m_pass.effectiveGrid();
            const int2 pixel{8, 6};
            const float2 logical_position{8.5f, 6.5f};
            const float2 jitter{0.5f, 0.0f};

            const auto wall_depth = [](const float2 raster) {
                return base_depth + 0.00025f * (raster.x - 5.0f) + 0.0000625f * (raster.y - 4.0f);
            };

            // Independently enumerate geometric brackets, not shader tables.
            // Every depth is from the same affine-D32 plane, at its own sample.
            float nearest = 1.0f;
            float farthest = 0.0f;
            float2 foremost_raster{zero_v};
            for (const auto &sample: Oracle::requestedReferences(pixel, jitter)) {
                const int2 texel = sample.m_pixel + Oracle::kSceneCrop;
                const float2 raster = float2{float(texel.x), float(texel.y)} + Oracle::kSamplePositions[sample.m_index];
                const float depth = wall_depth(raster);
                if (depth < nearest) {
                    nearest = depth;
                    foremost_raster = raster;
                }

                farthest = std::max(farthest, depth);
            }

            PPR_TEST_ASSERT(nearest < farthest and farthest < 1.0f);

            const auto unproject = [&](const float2 raster, const float depth) {
                const float2 ndc{
                    2.0f * raster.x / float(effective.m_raster.x) - 1.0f,
                    1.0f - 2.0f * raster.y / float(effective.m_raster.y)};
                const float4 point = float4{ndc.x, ndc.y, depth, 1.0f} *
                                     raster_camera.m_invert_jittered_view_projection;
                return float3{point.x / point.w, point.y / point.w, point.z / point.w};
            };

            const float3 foremost = unproject(foremost_raster, nearest);
            const float2 centre_raster = float2{1.0f, 1.0f} + 0.5f * logical_position + jitter;
            const float3 old_centre = unproject(centre_raster, nearest);
            PPR_TEST_ASSERT(length(foremost - old_centre) > 0.05f);
            PPR_TEST_ASSERT(unproject(foremost_raster, farthest).z - foremost.z < 0.05f);

            const auto wall_error = [&](const float3 hit) {
                const float4 clip = float4{hit.x, hit.y, hit.z, 1.0f} * raster_camera.m_jittered_view_projection;
                const float2 raster{
                    (clip.x / clip.w + 1.0f) * 0.5f * float(effective.m_raster.x),
                    (1.0f - clip.y / clip.w) * 0.5f * float(effective.m_raster.y)};
                return std::abs(clip.z / clip.w - wall_depth(raster));
            };

            // Only the paired sample position/depth lies on the actual wall.
            PPR_TEST_ASSERT(wall_error(foremost) < 1.0e-6f);
            PPR_TEST_ASSERT(wall_error(old_centre) > 1.0e-4f);

            const auto project = [&](const float3 hit) {
                const float4 clip = float4{hit.x, hit.y, hit.z, 1.0f} * camera.m_view_projection;
                return float2{(clip.x / clip.w + 1.0f) * 9.0f, (1.0f - clip.y / clip.w) * 6.0f};
            };

            // The erroneous construction sampled history at the foremost
            // sample's absolute previous position. With a stationary camera
            // that position is the sample's current position, not the output
            // centre.
            const auto displaced_color = [&](const float3 hit) {
                const float2 position = project(hit);
                const float weight = Oracle::currentWeight(length(position - logical_position));
                return 0.75f * weight + previous_color(position) * (1.0f - weight);
            };

            // A stationary camera gives zero sample motion: history is sampled
            // at the output centre with the 5% current weight. Mode seven shares
            // mode six's residue-20 current colour .75 and clamp [0,1].
            const float expected = 0.75f * Oracle::currentWeight(0.0f) +
                                   previous_color(logical_position) * (1.0f - Oracle::currentWeight(0.0f));
            const float old_expected = displaced_color(foremost);
            PPR_TEST_ASSERT(std::abs(expected - old_expected) > 0.01f);

            const auto frame = fixture.finishFrame(*grid, 7u, scene_data);
            const auto output = fixture.readResolved(frame.m_view, *grid);
            const auto index = static_cast<std::size_t>(pixel.y * grid->m_backing.x + pixel.x);
            PPR_TEST_ASSERT(not fixture.m_pass.historyStamp().m_reset);
            PPR_TEST_ASSERT(std::abs(output.m_alpha[index] - (foremost.z - camera.m_origin.z)) < 0.003f);
            Gpu::assertClose(output.m_rgb[index], float3{expected, expected, expected}, 0.003f);
            PPR_TEST_ASSERT(std::abs(output.m_rgb[index].x - old_expected) > 0.01f);
        };

        PPR_UNIT_TEST (gpu_particle_spline_crops_odd_p3_without_stretching) {
            Gpu::Fixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };
            const auto checked_grid = makePresentationGrid(int2{1280, 720}, 3u);
            PPR_TEST_ASSERT(checked_grid.has_value());
            const auto &grid = *checked_grid;
            PPR_TEST_ASSERT(same(grid.m_raster, int2{214, 120}));
            PPR_TEST_ASSERT(same(grid.m_backing, int2{428, 240}));
            PPR_TEST_ASSERT(same(grid.m_resolved, int2{427, 240}));

            auto &device = fixture.m_rhi->getDevice();
            const auto sourceColor = [](const i32 x, const i32 y) {
                const float alpha = float((x + 2 * y) % 4) * 0.25f;
                return float4{alpha * float(x % 3) * 0.375f, alpha * 0.5f, alpha * float(y % 2), alpha};
            };
            const int2 origin{2, 3};
            const int2 field = grid.m_raster + int2{2 * origin.x, 2 * origin.y};
            std::vector<std::array<u16, 4u>> upload;
            upload.reserve(static_cast<std::size_t>(field.x * field.y));
            for (i32 y = 0; y < field.y; ++y) {
                for (i32 x = 0; x < field.x; ++x) {
                    const float4 value = sourceColor(x, y);
                    upload.push_back(
                        {Gpu::toHalf(value.x), Gpu::toHalf(value.y), Gpu::toHalf(value.z), Gpu::toHalf(value.w)});
                }
            }

            rhi::TextureDesc texture{};
            texture.size = {u32(field.x), u32(field.y), 1u};
            texture.format = rhi::Format::RGBA16Float;
            texture.usage = rhi::TextureUsage::ShaderResource;
            texture.defaultState = rhi::ResourceState::ShaderResource;
            const rhi::SubresourceData data{
                .data = upload.data(),
                .rowPitch = static_cast<std::size_t>(field.x) * sizeof(upload.front()),
                .slicePitch = upload.size() * sizeof(upload.front())};
            rhi::ComPtr<rhi::ITexture> source{};
            PPR_TEST_ASSERT(not make_error_code(device.createTexture(texture, &data, source.writeRef())));
            const auto source_view = source->getDefaultView();

            texture.size = {static_cast<u32>(grid.m_resolved.x), static_cast<u32>(grid.m_resolved.y), 1u};
            texture.usage = static_cast<rhi::TextureUsage>(
                static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::CopySource));
            texture.defaultState = rhi::ResourceState::RenderTarget;
            rhi::ComPtr<rhi::ITexture> target{};
            PPR_TEST_ASSERT(not make_error_code(device.createTexture(texture, nullptr, target.writeRef())));
            const auto target_view = target->getDefaultView();

            shader::SharedModule module{};
            PPR_TEST_ASSERT(not fixture.m_shaders->loadModuleFromFile(
                std::filesystem::current_path() / "shaders" / "grid_particle_resolve.slang", "grid_particle_resolve",
                module.writeRef()));
            shader::ComPtr<slang::IEntryPoint> vertex{}, fragment{};
            PPR_TEST_ASSERT(
                not make_error_code(module->findEntryPointByName("vertexParticleResolve", vertex.writeRef())));
            PPR_TEST_ASSERT(
                not make_error_code(module->findEntryPointByName("fragmentParticleResolve", fragment.writeRef())));
            slang::IComponentType *entries[]{vertex.get(), fragment.get()};
            rhi::ShaderProgramDesc desc{};
            desc.linkingStyle = rhi::LinkingStyle::SingleProgram;
            desc.slangGlobalScope = module.get();
            desc.slangEntryPoints = entries;
            desc.slangEntryPointCount = 2u;
            rhi::ComPtr<rhi::IShaderProgram> program{};
            PPR_TEST_ASSERT(not make_error_code(device.createShaderProgram(desc, program.writeRef())));

            rhi::ColorTargetDesc color{};
            color.format = texture.format;
            color.enableBlend = true;
            color.color = {rhi::BlendFactor::One, rhi::BlendFactor::InvSrcAlpha, rhi::BlendOp::Add};
            color.alpha = color.color;
            rhi::RenderPipelineDesc render{};
            render.program = program;
            render.primitiveTopology = rhi::PrimitiveTopology::TriangleList;
            render.targets = &color;
            render.targetCount = 1u;
            rhi::ComPtr<rhi::IRenderPipeline> pipeline{};
            PPR_TEST_ASSERT(not make_error_code(device.createRenderPipeline(render, pipeline.writeRef())));

            rhi::SamplerDesc sampler_desc{};
            sampler_desc.minFilter = rhi::TextureFilteringMode::Linear;
            sampler_desc.magFilter = rhi::TextureFilteringMode::Linear;
            sampler_desc.addressU = rhi::TextureAddressingMode::ClampToEdge;
            sampler_desc.addressV = rhi::TextureAddressingMode::ClampToEdge;
            rhi::ComPtr<rhi::ISampler> sampler{};
            PPR_TEST_ASSERT(not make_error_code(device.createSampler(sampler_desc, sampler.writeRef())));

            const float4 background{0.25f, 0.375f, 0.5f, 0.5f};
            rhi::RenderPassColorAttachment attachment{};
            attachment.view = target_view.get();
            attachment.loadOp = rhi::LoadOp::Clear;
            attachment.storeOp = rhi::StoreOp::Store;
            for (u32 channel = 0u; channel < 4u; ++channel) {
                attachment.clearValue[channel] = background[channel];
            }

            rhi::ComPtr<rhi::ICommandEncoder> encoder;
            PPR_TEST_ASSERT(not make_error_code(fixture.m_queue->createCommandEncoder(encoder.writeRef())));
            auto *const pass = encoder->beginRenderPass({.colorAttachments = &attachment, .colorAttachmentCount = 1u});
            PPR_TEST_ASSERT(pass != nullptr);
            rhi::ShaderCursor cursor{pass->bindPipeline(pipeline)};
            PPR_TEST_ASSERT(not make_error_code(cursor["g_particle_layer"].setBinding(rhi::Binding(source_view))));
            PPR_TEST_ASSERT(not make_error_code(cursor["g_particle_layer_sampler"].setBinding(rhi::Binding(sampler))));
            const std::array<i32, 2u> offset{origin.x, origin.y};
            PPR_TEST_ASSERT(
                not make_error_code(cursor["g_particle_crop_origin"].setData(offset.data(), sizeof(offset))));
            pass->setRenderState(
                {.viewports = {rhi::Viewport::fromSize(float(grid.m_resolved.x), float(grid.m_resolved.y))},
                    .viewportCount = 1u,
                    .scissorRects = {rhi::ScissorRect::fromSize(texture.size.width, texture.size.height)},
                    .scissorRectCount = 1u,
                    .vertexBuffers = {},
                    .indexBuffer = {}});
            pass->draw({.vertexCount = 3u});
            pass->end();
            fixture.submit(*encoder, true);

            PresentationGrid crop = grid;
            crop.m_backing = grid.m_resolved;
            const auto pixels = fixture.readResolved(ResolvedHdrView{.m_view = target_view, .m_world = {}}, crop);
            constexpr std::array<double, 4u> quarter{27.0 / 384, 235.0 / 384, 121.0 / 384, 1.0 / 384};
            const auto weight = [&](const i32 pixel, const u32 tap) {
                return float(quarter[(pixel & 1) != 0 ? tap : 3u - tap]);
            };

            // Independent sixteen-tap oracle evaluated on the fixed guarded
            // 2S lattice. The right edge is the last pixel of R, not of 2S.
            float worst_error = 0.0f;
            for (i32 y = 0; y < grid.m_resolved.y; ++y) {
                for (i32 x = 0; x < grid.m_resolved.x; ++x) {
                    const i32 base_x = (x + 1) / 2 - 1;
                    const i32 base_y = (y + 1) / 2 - 1;
                    float4 layer{0.0f, 0.0f, 0.0f, 0.0f};
                    for (u32 j = 0u; j < 4u; ++j) {
                        for (u32 i = 0u; i < 4u; ++i) {
                            const i32 sx = origin.x + base_x + i32(i) - 1;
                            const i32 sy = origin.y + base_y + i32(j) - 1;
                            layer += sourceColor(sx, sy) * (weight(x, i) * weight(y, j));
                        }
                    }

                    const float4 expected = layer + background * (1.0f - layer.w);
                    const auto pixel = static_cast<std::size_t>(y * grid.m_resolved.x + x);
                    const float3 rgb = pixels.m_rgb[pixel];
                    worst_error = std::max(
                        {worst_error, std::abs(rgb.x - expected.x), std::abs(rgb.y - expected.y),
                            std::abs(rgb.z - expected.z), std::abs(pixels.m_alpha[pixel] - expected.w)});
                }
            }

            _.log(std::format("odd-P3 particle spline max RGBA error {:.6f}", worst_error));
            // Hardware bilinear coordinates can round at subtexel precision;
            // the blend target also rounds the composite to binary16.
            PPR_TEST_ASSERT(worst_error < 0.002f);
        };

        PPR_UNIT_TEST (gpu_opaque_snapshot_copies_depth_at_both_sample_counts) {
            Gpu::Fixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };
            auto &device = fixture.m_rhi->getDevice();
            const auto grid = makePresentationGrid(int2{16, 16}, 1u);
            PPR_TEST_ASSERT(grid.has_value());
            const auto camera = makeOrthoCamera(grid->m_window, float3{0.0f, 0.0f, -1.0f});
            constexpr float opaque_depth = 0.625f;

            for (const bool pixel_debug: {false, true}) {
                PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                    device, camera, *grid, Gpu::worldIdentity(36u), 1u, fixture.m_fence.completed(), pixel_debug));
                const auto effective = fixture.m_pass.effectiveGrid();
                auto &scene = fixture.m_pass.sceneTexture();
                rhi::ComPtr<rhi::ITextureView> snapshot;

                const auto copy_opaque = [&](const PreRenderContext &context) {
                    auto &live = fixture.m_pass.sceneDepthView();
                    const auto copied = fixture.m_pass.snapshotOpaqueDepth(context);
                    PPR_TEST_ASSERT(copied.has_value());
                    snapshot = *copied;

                    const auto &source = live.getTexture()->getDesc();
                    const auto &desc = snapshot->getTexture()->getDesc();
                    constexpr u32 required_usage = static_cast<u32>(rhi::TextureUsage::DepthStencil) |
                                                   static_cast<u32>(rhi::TextureUsage::CopyDestination) |
                                                   static_cast<u32>(rhi::TextureUsage::ShaderResource);
                    PPR_TEST_ASSERT(snapshot->getTexture() != live.getTexture());
                    PPR_TEST_ASSERT(desc.type == source.type and desc.format == rhi::Format::D32Float);
                    PPR_TEST_ASSERT(desc.size == source.size);
                    PPR_TEST_ASSERT(desc.sampleCount == (pixel_debug ? 1u : 4u));
                    PPR_TEST_ASSERT(desc.sampleQuality == source.sampleQuality);
                    PPR_TEST_ASSERT((static_cast<u32>(desc.usage) & required_usage) == required_usage);

                    // A later write to live D32 must not reach the snapshot.
                    rhi::RenderPassDepthStencilAttachment depth{};
                    depth.view = &live;
                    depth.depthLoadOp = rhi::LoadOp::Clear;
                    depth.depthStoreOp = rhi::StoreOp::Store;
                    depth.depthClearValue = 0.875f;
                    rhi::RenderPassDesc resumed{};
                    resumed.depthStencilAttachment = &depth;
                    auto *const pass = context.m_encoder.beginRenderPass(resumed);
                    PPR_TEST_ASSERT(pass != nullptr);
                    pass->end();
                };
                const u64 serial = fixture.renderScene(
                    *grid, pixel_debug ? 3u : 5u, float4{0.25f, 0.5f, 0.75f, opaque_depth}, true,
                    std23::function_ref<void(const PreRenderContext &)>{copy_opaque});

                const auto samples = fixture.dumpScene(scene, *snapshot, effective);
                const std::size_t exceptional_sample = (3u * u32(effective.m_raster.x) + 3u) * 4u;
                for (std::size_t index = 0u; index < samples.size(); ++index) {
                    // Probe mode 5 writes far depth to sample zero of (3, 3).
                    const float expected = not pixel_debug and index == exceptional_sample ? 1.0f : opaque_depth;
                    PPR_TEST_ASSERT(samples[index][3u] == std::bit_cast<u32>(expected));
                }

                std::ignore = fixture.resolveScene(serial);
            }
        };

        PPR_UNIT_TEST (gpu_scene_without_particle_surface_fits_at_device_limit) {
            Gpu::Fixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };
            auto &device = fixture.m_rhi->getDevice();
            GridPass grid{};
            PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not fixture.m_queue->waitOnHost());
                PPR_TEST_ASSERT(not grid.shutdown());
            };

            // Use a short strip so the width exercises a real device limit
            // without paying for a full-size maximum-resolution scene.
            const auto &limits = device.getInfo().limits;
            const u32 width = std::min(
                {limits.maxTextureDimension2D, limits.maxFramebufferDimensions[0u], limits.maxViewportDimensions[0u]});
            const auto presentation = makePresentationGrid(int2{checked_cast<i32>(width), 16}, 1u);
            PPR_TEST_ASSERT(presentation.has_value());
            const auto camera = makeOrthoCamera(presentation->m_window, float3{0.0f, 0.0f, -1.0f});
            PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                device, camera, *presentation, Gpu::worldIdentity(36u), 1u, fixture.m_fence.completed(), true));

            const auto &scene_camera = fixture.m_pass.sceneCamera();
            const int2 extent = fixture.m_pass.effectiveGrid().m_raster;
            PPR_TEST_ASSERT(extent.x == checked_cast<i32>(width));
            const auto guarded = grid.guardParticleRaster(scene_camera);
            PPR_TEST_ASSERT(guarded.has_value() and guarded->m_extent.x > extent.x);
            PPR_TEST_ASSERT(not grid.update(TimeSpan{}, scene_camera, false));

            const auto prepare = [&](const PreRenderContext &context) {
                const auto viewport = rhi::Viewport::fromSize(float(extent.x), float(extent.y));
                const auto scissor = rhi::ScissorRect::fromSize(u32(extent.x), u32(extent.y));
                GridPass::GridStagedFrame stage{};
                bool lighting_armed = false;
                GridPass::ParticleLayerRaster particle_raster{};
                const auto result = grid.prepareScene(
                    context, scene_camera, viewport, scissor, {}, {}, {}, &stage, {}, nullptr, lighting_armed,
                    particle_raster);
                PPR_TEST_ASSERT(result == ERenderPreparation::ready);
                PPR_TEST_ASSERT(not grid.particleSurfaceAdmitted());
                PPR_TEST_ASSERT(not grid.particleSurfaceClassAdmitted(EGridParticleDrawClass::opaque));
                PPR_TEST_ASSERT(not grid.particleSurfaceClassAdmitted(EGridParticleDrawClass::optical));
            };
            const u64 serial = fixture.renderScene(
                *presentation, 3u, float4{0.25f, 0.5f, 0.75f, 0.625f}, true, std::nullopt,
                std23::function_ref<void(const PreRenderContext &)>{prepare});
            grid.notifyFrameSubmitted(fixture.m_last_value);
            const auto resolved = fixture.resolveScene(serial);
            PPR_TEST_ASSERT(resolved.m_view.m_view != nullptr);
            PPR_TEST_ASSERT(same(resolved.m_view.m_valid, extent));
        };

        struct ParticleWriterProbe {
            using Sample = Gpu::Fixture::SceneSample;
            Gpu::Fixture m_gpu{};
            GridPass m_grid{};
            PresentationGrid m_presentation{};
            std::shared_ptr<std::atomic<u64>> m_live{std::make_shared<std::atomic<u64>>(1u)};
            FenceCompletionValue m_test_opaque_generation{kFenceValueNone};
            bool m_test_opaque_edge{};

            void initialize() {
                m_gpu.initialize();
                PPR_TEST_ASSERT(not m_grid.initialize(*m_gpu.m_rhi, *m_gpu.m_shaders, std::filesystem::current_path()));
                const auto grid = makePresentationGrid(int2{144, 96}, 3u);
                PPR_TEST_ASSERT(grid.has_value());
                m_presentation = *grid;

                GridStagedFrame stage{};
                stage.m_world_edge = WorldLightingPass::kWorldEdge;
                stage.m_terrain_visuals = {
                    {.m_material_id = 1u, .m_color_rgba = 0xff0000ffu, .m_ior = 1.0f},
                    {.m_material_id = 2u,
                        .m_color_rgba = 0x0080ff80u,
                        .m_ior = 1.0f,
                        .m_surface_flags = kGridSurfaceParticleLiquid | kGridSurfaceOpticalBlend},
                    {.m_material_id = 3u, .m_color_rgba = 0x00ff00ffu, .m_ior = 1.0f}};
                PPR_TEST_ASSERT(not m_grid.applyStagedFrame(stage));
            }

            void shutdown() {
                PPR_TEST_ASSERT(not m_gpu.m_queue->waitOnHost());
                PPR_TEST_ASSERT(not m_grid.shutdown());
                m_gpu.shutdown();
            }

            void publish(const u64 epoch, const float shift) {
                auto &device = m_gpu.m_rhi->getDevice();
                const auto buffer = [&](const auto &data) {
                    rhi::BufferDesc desc{};
                    desc.elementSize = static_cast<u32>(sizeof(data.front()));
                    desc.size = data.size() * sizeof(data.front());
                    desc.usage = rhi::BufferUsage::ShaderResource;
                    desc.defaultState = rhi::ResourceState::ShaderResource;
                    rhi::ComPtr<rhi::IBuffer> result;
                    PPR_TEST_ASSERT(not make_error_code(device.createBuffer(desc, data.data(), result.writeRef())));
                    return result;
                };

                std::array<GridParticleMetadataRow, 3u> rows{};
                std::array<std::array<float, 18u>, 2u> hot{};
                std::array<std::array<float, 7u>, 2u> cold{};
                for (u32 row = 0u; row < rows.size(); ++row) {
                    rows[row] = {
                        .m_id_low = row + 1u,
                        .m_source_row = row,
                        .m_material_temperature = row + 1u,
                        .m_radius = 0.21f};
                }

                hot[0][0] = 10.36f + shift;
                hot[1][0] = 11.0f + shift;
                for (u32 row = 0u; row < hot.size(); ++row) {
                    hot[row][1] = 11.0f;
                    hot[row][15] = 1.0f;
                    cold[row][1] = 0.15f;
                    cold[row][2] = 1.0f;
                }

                rows[2].m_source_row = 0xffff'ffffu;
                rows[2].m_gas_x = 8.64f + shift;
                rows[2].m_gas_y = 8.0f;
                const auto metadata = prepareGridParticleMetadata(device, rows, 2u, 1.0, epoch);
                PPR_TEST_ASSERT(metadata.has_value());
                m_live->store(epoch, std::memory_order_release);
                PPR_TEST_ASSERT(not m_grid.applyGpuParticleView(
                    GridParticleGpuView{
                        .m_numerical = buffer(hot),
                        .m_readonly = buffer(cold),
                        .m_metadata = *metadata,
                        .m_live_epoch = m_live,
                        .m_world = m_grid.activeWorldIdentity(),
                        .m_device_epoch = epoch,
                        .m_publication = epoch,
                        .m_joint_tick = epoch}));
            }

            struct Result {
                std::vector<Sample> m_motion{};
                std::vector<Sample> m_scene{};
                std::vector<float3> m_resolved{};
                int2 m_raster{zero_v};
                float m_projection_scale{};
            };

            Result draw(
                const u64 cut, const bool write_motion = true, const float camera_pan = 0.0f,
                const bool capture_resolved = false) {
                auto &pass = m_gpu.m_pass;
                auto &device = m_gpu.m_rhi->getDevice();
                CameraModel model{};
                model.m_origin = float3{8.0f + camera_pan, 8.0f, -3.5f};
                model.m_fov = 0.65f;
                model.m_z_near = 0.125f;
                model.m_z_far = 16.0f;
                Camera camera{ECameraProjection::perspective};
                const auto window = m_presentation.m_window;
                camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, window.x, window.y}});
                ReconstructionPass::SceneInputs history{};
                if (capture_resolved) {
                    history.m_repeatable_interface = ReconstructionPass::SceneInputs::RepeatableInterface{
                        .m_actors = m_test_opaque_generation};
                }

                PPR_TEST_ASSERT(not pass.beginFrame(
                    device, camera.getSnapshot(), m_presentation, m_grid.activeWorldIdentity(), cut,
                    m_gpu.m_fence.completed(), false, history));

                auto *const motion_view = write_motion ? pass.sceneMotionView() : nullptr;
                auto *const motion = write_motion ? &pass.stagedParticleMotionFrame() : nullptr;
                if (motion) {
                    pass.stageMotionBaseline(pass.stagedMotionReference().m_serial);
                }

                const auto effective = pass.effectiveGrid();
                const auto raster = effective.m_raster;
                const auto scene_camera = pass.sceneCamera();
                const auto viewport = rhi::Viewport::fromSize(float(raster.x), float(raster.y));
                const auto scissor = rhi::ScissorRect::fromSize(u32(raster.x), u32(raster.y));
                const auto guarded = m_grid.guardParticleRaster(scene_camera);
                PPR_TEST_ASSERT(guarded.has_value());
                auto &color = pass.sceneTexture();
                auto &depth = pass.sceneDepthView();
                const auto color_view = color.getDefaultView();

                const auto composite = [&](const PreRenderContext &context) {
                    PPR_TEST_ASSERT(not m_grid.update(TimeSpan{}, scene_camera, true));
                    PPR_TEST_ASSERT(not m_grid.prepareBackgroundInputs(context, scene_camera, viewport, scissor));
                    PPR_TEST_ASSERT(not m_grid.prepareBackground(context, scene_camera, viewport, scissor));
                    PPR_TEST_ASSERT(not m_grid.prepareGpuParticles(context));
                    if (motion) {
                        PPR_TEST_ASSERT(not m_grid.prepareParticleMotion(context, *motion));
                        pass.stageParticleDrawnClasses(7u);
                    }

                    PPR_TEST_ASSERT(not m_grid.prepareParticleSurfaceLayer(context, *guarded));
                    const auto snapshot = pass.snapshotOpaqueDepth(context);
                    PPR_TEST_ASSERT(snapshot.has_value());

                    const std::array colors{
                        rhi::RenderPassColorAttachment{.view = color_view, .loadOp = rhi::LoadOp::Load},
                        rhi::RenderPassColorAttachment{.view = motion_view, .loadOp = rhi::LoadOp::Load}};
                    const rhi::RenderPassDepthStencilAttachment loaded_depth{
                        .view = &depth, .depthLoadOp = rhi::LoadOp::Load};
                    const rhi::RenderPassDesc desc{
                        .colorAttachments = colors.data(),
                        .colorAttachmentCount = write_motion ? 2u : 1u,
                        .depthStencilAttachment = &loaded_depth};

                    RenderPipelineSignature signature{};
                    signature.m_color_formats = {rhi::Format::RGBA16Float, rhi::Format::RGBA32Float};
                    signature.m_color_format_count = write_motion ? 2u : 1u;
                    signature.m_sample_count = SampleCount::x4;
                    signature.m_sample_quality = color.getDesc().sampleQuality;
                    signature.m_depth_stencil_format = rhi::Format::D32Float;
                    const bool layered = capture_resolved and motion;
                    if (layered) {
                        const auto layers = pass.prepareParticleLayers(context);
                        PPR_TEST_ASSERT(layers.has_value());

                        const std::array attachments{
                            colors[0], colors[1], rhi::RenderPassColorAttachment{.view = (*layers)[0]},
                            rhi::RenderPassColorAttachment{.view = (*layers)[1]}};
                        auto layer_desc = desc;
                        layer_desc.colorAttachments = attachments.data();
                        layer_desc.colorAttachmentCount = static_cast<u32>(attachments.size());
                        auto *const writer = context.m_encoder.beginRenderPass(layer_desc);
                        PPR_TEST_ASSERT(writer != nullptr);
                        PPR_DEFER {
                            writer->end();
                        };

                        auto layer_signature = signature;
                        layer_signature.m_color_format_count = static_cast<u8>(attachments.size());
                        layer_signature.m_color_formats[2] = rhi::Format::RGBA32Uint;
                        layer_signature.m_color_formats[3] = rhi::Format::RGBA32Uint;
                        const RenderPipelineKey key{layer_signature};
                        const DrawContext draw{
                            device, *writer, key, viewport, scissor, raster, m_gpu.m_fence.completed()};
                        PPR_TEST_ASSERT(
                            not m_grid.renderParticlesBeforeHable(draw, **snapshot, *guarded, false, motion));
                    }

                    auto *const resumed = context.m_encoder.beginRenderPass(desc);
                    PPR_TEST_ASSERT(resumed != nullptr);
                    PPR_DEFER {
                        resumed->end();
                    };

                    const RenderPipelineKey key{signature};
                    const DrawContext draw{device, *resumed, key, viewport, scissor, raster, m_gpu.m_fence.completed()};
                    if (not layered) {
                        PPR_TEST_ASSERT(
                            not m_grid.renderParticlesBeforeHable(draw, **snapshot, *guarded, false, motion));
                    }

                    PPR_TEST_ASSERT(not m_grid.renderGasParticles(draw, motion));
                };

                u32 mode = capture_resolved ? 1u : 17u;
                float4 base = capture_resolved ? float4{4.0f, 1.0f, 0.5f, 1.0f} : float4{0.0f, 0.0f, 0.0f, 1.0f};
                if (m_test_opaque_edge) {
                    mode = 24u;
                    base.x = 0.5f * scene_camera.m_jitter.x * float(raster.x);
                }

                const u64 serial = m_gpu.renderScene(
                    m_presentation, mode, base, true, composite, std::nullopt, motion_view);
                m_grid.notifyFrameSubmitted(m_gpu.m_last_value);
                Result result;
                result.m_raster = raster;
                result.m_scene = m_gpu.dumpScene(color, depth, effective);
                if (motion_view) {
                    result.m_motion = m_gpu.dumpScene(*motion_view->getTexture(), effective);
                }

                result.m_projection_scale = scene_camera.m_jittered_view_projection[0].x * float(raster.x);
                const auto resolved = m_gpu.resolveScene(serial);
                if (capture_resolved) {
                    result.m_resolved = m_gpu.readResolved(resolved.m_view, m_presentation).m_rgb;
                }

                return result;
            }

            static u32 key(const Sample &sample) {
                const u32 first = static_cast<u32>(std::bit_cast<float>(sample[0]));
                const u32 second = static_cast<u32>(std::bit_cast<float>(sample[1]));
                return ((first >> 16u) | ((second >> 16u) << 8u)) >> 2u;
            }

            static float previousDepth(const Sample &sample) {
                const auto packed = static_cast<u32>(std::bit_cast<float>(sample[3]));
                return Gpu::fromHalf(static_cast<u16>(packed & 0x7fffu));
            }
        };

        PPR_UNIT_TEST (gpu_live_particle_motion_tracks_fixed_camera) {
            ParticleWriterProbe probe;
            probe.initialize();
            PPR_DEFER {
                probe.shutdown();
            };
            probe.publish(1u, 0.0f);
            std::ignore = probe.draw(0u);
            probe.publish(2u, 0.125f);
            const auto frame = probe.draw(0u);
            std::array<u32, 3u> matched{};
            for (const auto &sample: frame.m_motion) {
                const float prior_view_z = probe.previousDepth(sample);
                const u32 key = probe.key(sample);
                if (key == 0u or prior_view_z <= 0.0f) {
                    continue;
                }

                const auto channel = static_cast<u32>(std::bit_cast<float>(sample[0]));
                const float dx = Gpu::fromHalf(static_cast<u16>(channel));
                PPR_TEST_ASSERT(std::abs(dx + 0.125f * frame.m_projection_scale / prior_view_z) < 0.012f);
                const u32 draw_class = key >> 12u;
                PPR_TEST_ASSERT(draw_class >= 1u and draw_class <= matched.size());
                ++matched[draw_class - 1u];
            }

            PPR_TEST_ASSERT(std::ranges::all_of(matched, [](u32 samples) { return samples > 0u; }));
        };

        PPR_UNIT_TEST (gpu_frozen_live_liquid_blends_across_phases) {
            ParticleWriterProbe probe;
            probe.initialize();
            PPR_DEFER {
                probe.shutdown();
            };
            probe.publish(1u, 0.0f);
            const auto first = probe.draw(0u, true, 0.0f, true);
            const int2 raster = first.m_raster;
            const auto native_sample = [&](const int2 quadrant) {
                const std::size_t pixel = std::size_t(quadrant.y / 2) * std::size_t(raster.x) +
                                          std::size_t(quadrant.x / 2);
                return 4u * pixel + std::size_t((quadrant.y & 1) * 2 + (quadrant.x & 1));
            };
            const auto coverage_at = [&](const ParticleWriterProbe::Result &frame, const int2 quadrant) {
                const auto &motion = frame.m_motion[native_sample(quadrant)];
                if (probe.key(motion) != 0x2002u) {
                    return 0;
                }

                return i32(static_cast<u32>(std::bit_cast<float>(motion[3])) >> 16u);
            };

            const int2 extent = probe.m_presentation.m_resolved;
            std::vector<std::size_t> liquid_rim;
            for (i32 y = 2; y + 2 < extent.y; ++y) {
                for (i32 x = 2; x + 2 < extent.x; ++x) {
                    const int2 footprint{x + 2, y + 2}; // Native MSAA guard contributes one raster pixel.
                    const i32 coverage = coverage_at(first, footprint);
                    if (coverage <= 8 or coverage >= 247) {
                        continue;
                    }

                    bool other_particle = false;
                    for (i32 dy = -2; dy <= 2; ++dy) {
                        for (i32 dx = -2; dx <= 2; ++dx) {
                            const auto key = probe.key(first.m_motion[native_sample(footprint + int2{dx, dy})]);
                            other_particle |= key != 0u and key != 0x2002u;
                        }
                    }

                    if (not other_particle) {
                        const auto offset = std::size_t(y * probe.m_presentation.m_backing.x + x);
                        const auto &native = first.m_scene[native_sample(footprint)];
                        // The red underlay supplies the high-contrast matte
                        // witness; blue liquid shading varies within a footprint.
                        const float native_red = std::bit_cast<float>(native[0]);
                        PPR_TEST_ASSERT(std::abs(first.m_resolved[offset].x - native_red) <= 0.02f);
                        liquid_rim.push_back(offset);
                    }
                }
            }

            PPR_TEST_ASSERT(not liquid_rim.empty());
            for (u32 step = 1u; step <= 4u; ++step) {
                const auto frame = probe.draw(0u, true, 0.0f, true);
                const auto visible = std::ranges::find_if(frame.m_motion, [&](const auto &sample) {
                    return probe.key(sample) == 0x2002u and probe.previousDepth(sample) > 0.0f;
                });
                PPR_TEST_ASSERT(visible != frame.m_motion.end());
                const auto channel = static_cast<u32>(std::bit_cast<float>((*visible)[0]));
                PPR_TEST_ASSERT(std::abs(Gpu::fromHalf(static_cast<u16>(channel))) < 0.001f);

                // Each half-pixel jitter step moves by exactly one footprint.
                // Compare the same camera-space areas, not native indices.
                const int2 shift{i32(step & 1u), i32((step >> 1u) & 1u)};
                u32 covered = 0u;
                i32 difference = 0;
                for (i32 y = 0; y + 1 < 2 * raster.y; ++y) {
                    for (i32 x = 0; x + 1 < 2 * raster.x; ++x) {
                        const int2 footprint{x, y};
                        const i32 reference = coverage_at(first, footprint);
                        const i32 current = coverage_at(frame, footprint + shift);
                        covered += reference > 0;
                        difference = std::max(difference, std::abs(current - reference));
                    }
                }

                PPR_TEST_ASSERT(covered > 10u);
                PPR_TEST_ASSERT(difference <= 1);

                for (const auto offset: liquid_rim) {
                    const float3 delta = frame.m_resolved[offset] - first.m_resolved[offset];
                    PPR_TEST_ASSERT(std::max({std::abs(delta.x), std::abs(delta.y), std::abs(delta.z)}) <= 0.01f);
                }
            }

            probe.publish(2u, 8.0f);
            const auto revealed = probe.draw(0u, true, 0.0f, true);
            for (const auto offset: liquid_rim) {
                const auto color = revealed.m_resolved[offset];
                PPR_TEST_ASSERT(color.x == 4.0f and color.y == 1.0f and color.z == 0.5f);
            }

            probe.publish(3u, 0.0f);
            std::ignore = probe.draw(0u, true, 0.0f, true);
            const auto panned = probe.draw(0u, true, 0.125f, true);
            PPR_TEST_ASSERT(std::ranges::any_of(panned.m_motion, [&](const auto &sample) {
                return probe.key(sample) == 0x2002u and
                       Gpu::fromHalf(static_cast<u16>(static_cast<u32>(std::bit_cast<float>(sample[0])))) > 0.5f;
            }));

            probe.m_test_opaque_edge = true;
            probe.m_test_opaque_generation = static_cast<FenceCompletionValue>(1u);
            std::array<std::vector<float3>, 8u> contact_frames;
            for (auto &colors: contact_frames) {
                colors = probe.draw(1u, true, 0.0f, true).m_resolved;
            }

            // Find rim pixels where the native depth edge really varies by
            // phase before the complete four-phase contact mean is ready.
            std::vector<std::size_t> latched;
            for (const auto offset: liquid_rim) {
                const float first_red = contact_frames[0][offset].x;
                const float before = std::max(
                    std::abs(contact_frames[1][offset].x - first_red),
                    std::abs(contact_frames[2][offset].x - first_red));
                if (before > 0.02f) {
                    latched.push_back(offset);
                    for (std::size_t phase = 5u; phase < contact_frames.size(); ++phase) {
                        Gpu::assertClose(contact_frames[phase][offset], contact_frames[4][offset], 0.002f);
                    }
                }
            }

            PPR_TEST_ASSERT(not latched.empty());
            probe.m_test_opaque_edge = false;
            probe.m_test_opaque_generation = static_cast<FenceCompletionValue>(2u);
            const auto opened = probe.draw(1u, true, 0.0f, true);
            const auto fresh = probe.draw(2u, true, 0.0f, true);
            for (const auto offset: latched) {
                Gpu::assertClose(opened.m_resolved[offset], fresh.m_resolved[offset], 0.0f);
            }
        };

        PPR_UNIT_TEST (gpu_particle_motion_respects_msaa_composition) {
            ParticleWriterProbe probe;
            probe.initialize();
            PPR_DEFER {
                probe.shutdown();
            };
            probe.publish(1u, 0.0f);
            const auto baseline = probe.draw(1u, false, 0.0f, true);
            const auto motion = probe.draw(2u, true, 0.0f, true);
            PPR_TEST_ASSERT(motion.m_scene == baseline.m_scene);
            PPR_TEST_ASSERT(
                std::ranges::any_of(motion.m_motion, [&](const auto &sample) { return probe.key(sample) == 0x2002u; }));
        };

        PPR_UNIT_TEST (gpu_frozen_liquid_keeps_scene_history_eligibility) {
            Gpu::Fixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };
            auto &device = fixture.m_rhi->getDevice();
            GridPass particles{};
            PPR_TEST_ASSERT(
                not particles.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not fixture.m_queue->waitOnHost());
                PPR_TEST_ASSERT(not particles.shutdown());
            };

            GridPass::GridStagedFrame stage{};
            stage.m_terrain_visuals.push_back(
                {.m_material_id = 1u,
                    .m_color_rgba = 0x0080ff80u,
                    .m_surface_flags = kGridSurfaceParticleLiquid | kGridSurfaceOpticalBlend});
            stage.m_terrain_visuals.push_back({.m_material_id = 2u, .m_color_rgba = 0xff0000ffu});
            const auto stage_particle = [&](const double x, const u32 material = 1u) {
                Array<GridParticleInstance> rows;
                rows.push_back(
                    {.m_id = 1u,
                        .m_position_x_m = x,
                        .m_position_y_m = 8.0,
                        .m_volume_m3 = 0.25,
                        .m_mass_kg = 1.0,
                        .m_temperature_k = 300.0,
                        .m_material_id = material});
                stage.m_particle_batches = {{0u, std::make_shared<const Array<GridParticleInstance>>(std::move(rows))}};
                PPR_TEST_ASSERT(not particles.applyStagedFrame(stage));
                const auto ready = particles.tryPrepareCellUploads(device, fixture.m_fence.completed());
                PPR_TEST_ASSERT(ready.has_value() and *ready);
            };
            stage_particle(8.0);

            rhi::ColorTargetDesc late_target{};
            late_target.format = rhi::Format::RGBA16Float;
            late_target.enableBlend = true;
            late_target.color = {rhi::BlendFactor::One, rhi::BlendFactor::InvSrcAlpha, rhi::BlendOp::Add};
            late_target.alpha = {rhi::BlendFactor::Zero, rhi::BlendFactor::Zero, rhi::BlendOp::Add};
            rhi::RenderPipelineDesc late_desc{};
            late_desc.program = fixture.m_probe_program;
            late_desc.targets = &late_target;
            late_desc.targetCount = 1u;
            late_desc.multisample.sampleCount = 4u;
            late_desc.multisample.sampleQuality = fixture.m_rhi->sceneMsaa4Capabilities().m_sample_quality;
            late_desc.depthStencil.format = rhi::Format::D32Float;
            late_desc.depthStencil.depthTestEnable = true;
            late_desc.depthStencil.depthFunc = rhi::ComparisonFunc::Less;
            rhi::ComPtr<rhi::IRenderPipeline> late_pipeline;
            PPR_TEST_ASSERT(not make_error_code(device.createRenderPipeline(late_desc, late_pipeline.writeRef())));

            const auto capture = [&](const PresentationGrid &grid, const u64 cut, const bool eligible_background = true,
                                     const float3 background = float3{0.75f, 0.5f, 0.25f},
                                     const std::span<const float3> later = {},
                                     std::vector<Gpu::Fixture::SceneSample> *const scene_samples = nullptr,
                                     const float opaque_z = 1.0f, const bool stationary = true) {
                CameraModel model{};
                model.m_origin = float3{8.0f, 8.0f, -3.5f};
                model.m_fov = 0.65f;
                model.m_z_near = 0.125f;
                model.m_z_far = 16.0f;
                Camera camera{ECameraProjection::perspective};
                camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, grid.m_window.x, grid.m_window.y}});
                PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                    device, camera.getSnapshot(), grid, Gpu::worldIdentity(36u), cut, fixture.m_fence.completed()));

                const auto &scene_camera = fixture.m_pass.sceneCamera();
                const auto effective = fixture.m_pass.effectiveGrid();
                const auto raster = effective.m_raster;
                auto &scene_color = fixture.m_pass.sceneTexture();
                auto &scene_depth = fixture.m_pass.sceneDepthView();
                const auto viewport = rhi::Viewport::fromSize(float(raster.x), float(raster.y));
                const auto scissor = rhi::ScissorRect::fromSize(u32(raster.x), u32(raster.y));
                const auto guarded = particles.guardParticleRaster(scene_camera);
                PPR_TEST_ASSERT(guarded.has_value());
                const auto field_viewport = rhi::Viewport::fromSize(
                    float(guarded->m_extent.x), float(guarded->m_extent.y));
                const auto field_scissor = rhi::ScissorRect::fromSize(
                    u32(guarded->m_extent.x), u32(guarded->m_extent.y));
                PPR_TEST_ASSERT(not particles.update(TimeSpan{}, guarded->m_camera, true));

                const float4 plane = float4{8.0f, 8.0f, opaque_z, 1.0f} * scene_camera.m_jittered_view_projection;
                const float depth = plane.z / plane.w;
                const auto composite = [&](const PreRenderContext &context) {
                    PPR_TEST_ASSERT(not particles.prepareBackgroundInputs(
                        context, guarded->m_camera, field_viewport, field_scissor));
                    PPR_TEST_ASSERT(
                        not particles.prepareBackground(context, guarded->m_camera, field_viewport, field_scissor));
                    PPR_TEST_ASSERT(not particles.prepareGpuParticles(context));
                    PPR_TEST_ASSERT(not particles.prepareParticleSurfaceLayer(context, *guarded));

                    const auto snapshot = fixture.m_pass.snapshotOpaqueDepth(context);
                    PPR_TEST_ASSERT(snapshot.has_value());

                    const auto view = fixture.m_pass.sceneTexture().getDefaultView();
                    rhi::RenderPassColorAttachment color{};
                    color.view = view;
                    color.loadOp = rhi::LoadOp::Load;
                    color.storeOp = rhi::StoreOp::Store;
                    rhi::RenderPassDepthStencilAttachment live_depth{};
                    live_depth.view = &fixture.m_pass.sceneDepthView();
                    live_depth.depthLoadOp = rhi::LoadOp::Load;
                    live_depth.depthStoreOp = rhi::StoreOp::Store;
                    rhi::RenderPassDesc blend{};
                    blend.colorAttachments = &color;
                    blend.colorAttachmentCount = 1u;
                    blend.depthStencilAttachment = &live_depth;
                    auto *const pass = context.m_encoder.beginRenderPass(blend);
                    PPR_TEST_ASSERT(pass != nullptr);

                    RenderPipelineSignature signature{};
                    signature.m_color_formats[0u] = rhi::Format::RGBA16Float;
                    signature.m_color_format_count = 1u;
                    signature.m_depth_stencil_format = rhi::Format::D32Float;
                    signature.m_sample_count = SampleCount::x4;
                    signature.m_sample_quality = fixture.m_pass.sceneTexture().getDesc().sampleQuality;
                    const RenderPipelineKey key{signature};
                    const DrawContext draw{device, *pass, key, viewport, scissor, raster, fixture.m_fence.completed()};
                    PPR_DEFER {
                        pass->end();
                    };
                    PPR_TEST_ASSERT(not particles.renderParticlesBeforeHable(draw, **snapshot, *guarded, stationary));

                    // Depth/blend probes for the later translucent terrain
                    // and gas slots. They isolate their D32/over contract
                    // from the two materials' unrelated shading.
                    const float4 behind = float4{8.0f, 8.0f, 0.85f, 1.0f} * scene_camera.m_jittered_view_projection;
                    for (const float3 &tint: later) {
                        rhi::ShaderCursor probe{pass->bindPipeline(late_pipeline)};
                        rhi::ShaderCursor parameters;
                        PPR_TEST_ASSERT(not make_error_code(probe["g_probe"].getDereferenced(parameters)));
                        Gpu::ProbeParameters input{};
                        input.m_extent = raster;
                        input.m_mode = 13u;
                        input.m_base = float4{tint, behind.z / behind.w};
                        PPR_TEST_ASSERT(not make_error_code(parameters.setData(&input, sizeof(input))));
                        pass->draw({.vertexCount = 3u});
                    }
                };
                const u64 serial = fixture.renderScene(
                    grid, eligible_background ? 3u : 11u, float4{background, depth}, true,
                    std23::function_ref<void(const PreRenderContext &)>{composite});
                particles.notifyFrameSubmitted(fixture.m_last_value);
                if (scene_samples) {
                    *scene_samples = fixture.dumpScene(scene_color, scene_depth, effective);
                }

                return fixture.readResolved(fixture.resolveScene(serial).m_view, grid);
            };

            const auto grid = makePresentationGrid(int2{144, 96}, 3u);
            PPR_TEST_ASSERT(grid.has_value());
            std::vector<Gpu::Fixture::SceneSample> liquid_samples;
            const float3 backdrop{0.75f, 0.5f, 0.25f};
            const auto picture = capture(*grid, 1u, true, backdrop, {}, &liquid_samples);
            const std::size_t centre = std::size_t{16u} * u32(grid->m_backing.x) + 24u;
            PPR_TEST_ASSERT(picture.m_rgb[centre].x < 0.6f);
            PPR_TEST_ASSERT(picture.m_alpha[centre] > 0.0f);
            const auto ineligible = capture(*grid, 2u, false);
            PPR_TEST_ASSERT(ineligible.m_alpha[centre] == 0.0f);
            PPR_TEST_ASSERT(std::abs(ineligible.m_rgb[centre].x - picture.m_rgb[centre].x) < 0.001f);
            PPR_TEST_ASSERT(std::ranges::all_of(liquid_samples, [&](const auto &sample) {
                return sample[3u] == liquid_samples.front()[3u];
            }));

            const auto occluded = capture(*grid, 3u, true, backdrop, {}, nullptr, -0.5f);
            PPR_TEST_ASSERT(std::abs(occluded.m_rgb[centre].x - backdrop.x) < 0.001f);
            PPR_TEST_ASSERT(occluded.m_alpha[centre] > 0.0f);

            const std::array later_gas{float3{0.0f, 0.0f, 0.4f}};
            const auto gas_over_liquid = capture(*grid, 4u, true, backdrop, later_gas);
            PPR_TEST_ASSERT(gas_over_liquid.m_alpha[centre] == 0.0f);

            const auto moving = capture(*grid, 5u, true, backdrop, {}, nullptr, 1.0f, false);
            PPR_TEST_ASSERT(moving.m_alpha[centre] == 0.0f);
            PPR_TEST_ASSERT(std::abs(moving.m_rgb[centre].x - picture.m_rgb[centre].x) < 0.001f);

            const auto rgb_error = [](const float3 a, const float3 b) {
                return std::max({std::abs(a.x - b.x), std::abs(a.y - b.y), std::abs(a.z - b.z)});
            };

            u64 cut = 6u;
            stage_particle(8.0, 2u);
            const auto native_picture = makePresentationGrid(int2{144, 96}, 1u);
            PPR_TEST_ASSERT(native_picture.has_value());
            const auto read_scene = [&](const float3 background, const std::span<const float3> later = {}) {
                std::vector<Gpu::Fixture::SceneSample> samples;
                std::ignore = capture(*native_picture, cut++, true, background, later, &samples);
                return samples;
            };
            const auto black = read_scene(float3{0.0f, 0.0f, 0.0f});
            const auto white = read_scene(float3{1.0f, 1.0f, 1.0f});
            const std::array terrain{float3{0.0f, 0.4f, 0.0f}};
            const std::array terrain_and_gas{terrain.front(), float3{0.0f, 0.0f, 0.4f}};
            const auto terrain_result = read_scene(float3{0.0f, 0.0f, 0.0f}, terrain);
            const auto gas_result = read_scene(float3{0.0f, 0.0f, 0.0f}, terrain_and_gas);

            float terrain_error = 0.0f, gas_error = 0.0f;
            u32 fractional = 0u, full = 0u;
            for (std::size_t sample = 0u; sample < black.size(); ++sample) {
                const auto color = [](const Gpu::Fixture::SceneSample &value) {
                    return float3{
                        std::bit_cast<float>(value[0u]), std::bit_cast<float>(value[1u]),
                        std::bit_cast<float>(value[2u])};
                };
                const float3 original = color(black[sample]);
                const float open = color(white[sample]).x - original.x;
                if (black[sample][3u] < black.front()[3u]) {
                    ++full;
                    PPR_TEST_ASSERT(open < 0.002f);
                    PPR_TEST_ASSERT(rgb_error(color(gas_result[sample]), original) < 0.002f);
                } else if (open > 0.01f and open < 0.99f) {
                    ++fractional;
                    const float3 after_terrain = original + open * terrain.front();
                    const float3 after_gas = original +
                                             open * (0.5f * terrain_and_gas.front() + terrain_and_gas.back());
                    terrain_error = std::max(terrain_error, rgb_error(color(terrain_result[sample]), after_terrain));
                    gas_error = std::max(gas_error, rgb_error(color(gas_result[sample]), after_gas));
                }
            }

            PPR_TEST_ASSERT(fractional > 0u and full > 0u);
            std::println(
                "S-BLEND late depth proxies fractional={} full={} terrain_error={:.4f} gas_error={:.4f}", fractional,
                full, terrain_error, gas_error);
        };

        PPR_UNIT_TEST (gpu_slab_apron_blends_live_scene_and_writes_depth) {
            Gpu::Fixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            auto &device = fixture.m_rhi->getDevice();
            GridPass slab{};
            PPR_TEST_ASSERT(not slab.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not fixture.m_queue->waitOnHost());
                PPR_TEST_ASSERT(not slab.shutdown());
            };

            constexpr u32 edge = WorldLightingPass::kWorldEdge;
            GridStagedFrame stage{};
            stage.m_world_edge = edge;
            stage.m_has_background = true;
            stage.m_terrain_images = {makeConstantRgbaMipFixture(
                4u, 4u, {std::byte{255u}, std::byte{255u}, std::byte{255u}, std::byte{255u}}, 3u)};
            for (u32 layer = 0u; layer < stage.m_background_layers.size(); ++layer) {
                stage.m_background_layers[layer] = {
                    .m_texture_index = 0u,
                    .m_order = layer,
                    .m_color_rgba = layer == 0u ? 0xffffffffu : 0u,
                    .m_repeat_period_m = 8.0f};
            }

            stage.m_terrain_visuals = {
                GridTerrainVisual{
                    .m_material_id = 1u,
                    .m_color_rgba = 0xff0000ffu,
                    .m_emissive_rgb = {0.5f, 0.0f, 0.0f},
                    .m_emissive_strength = 1.0f,
                    .m_ior = 1.0f,
                    .m_surface_texture_index = 0u,
                    .m_height_scale_m = 0.05f},
                GridTerrainVisual{
                    .m_material_id = 2u,
                    .m_color_rgba = 0xffffff80u,
                    .m_ior = 1.0f,
                    .m_surface_flags = kGridSurfaceOpticalBlend}};
            PPR_TEST_ASSERT(not slab.applyStagedFrame(stage));

            const auto opaque = lighting::packCell(1u, 0.0);
            const auto optical = lighting::packCell(2u, 0.0);
            PPR_TEST_ASSERT(opaque.has_value() and optical.has_value());
            Array<u32> words(std::size_t{edge} * edge, 0u);
            for (u32 y = 6u; y <= 10u; ++y) {
                for (u32 x = 8u; x <= 9u; ++x) {
                    words[std::size_t{y} * edge + x] = y < 9u ? *opaque : *optical;
                }
            }

            const auto terrain = SlabTerrain::create(edge, words);
            PPR_TEST_ASSERT(terrain.has_value());
            PPR_TEST_ASSERT(not slab.stageSlabInitial(edge, 1u, std::move(words), terrain->initialBlocks()));

            const int2 window{128, 80};
            const auto grid = makePresentationGrid(window, 1u);
            PPR_TEST_ASSERT(grid.has_value());

            // A white height map and 5-cm authored scale give a 10-cm apron.
            constexpr float apron_reach = 0.1f;
            constexpr float pixel_size = 1.0f / 512.0f;
            constexpr float chord_x = 10.0f;
            constexpr float seam_y = 9.0f;
            constexpr float near_full_x = chord_x + 0.00005f;
            constexpr float seam_sample_y = seam_y - 0.25f * pixel_size;
            const auto camera_at = [&](const float sample_x) {
                CameraModel model{};
                model.m_origin = float3{sample_x - 8.5f * pixel_size, seam_sample_y - 39.5f * pixel_size, -0.25f};
                model.m_ortho_scale = pixel_size;
                model.m_camera_mode = ECameraProjection::orthographic;
                Camera camera{ECameraProjection::orthographic};
                camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, window.x, window.y}});
                return camera.getSnapshot();
            };

            const float3 background{0.25f, 0.0f, 0.75f};
            const float3 actor{0.0f, 0.75f, 0.25f};
            constexpr float actor_depth = 0.75f;

            struct SceneReadback {
                std::vector<float4> m_color{};
                std::vector<Gpu::Fixture::SceneSample> m_depth{};
                float4x4 m_inverse_view_projection;
                int2 m_raster;
            };

            u64 cut = 0u;
            for (const bool single_sample: {true, false}) {
                const auto capture = [&](const CameraSnapshot &view, const float3 tint, const float behind_depth,
                                         const u32 destination_mode) {
                    PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                        device, view, *grid, Gpu::worldIdentity(82u), ++cut, fixture.m_fence.completed(),
                        single_sample));
                    const auto effective = fixture.m_pass.effectiveGrid();
                    const auto &scene_camera = fixture.m_pass.sceneCamera();
                    const auto raster = effective.m_raster;
                    const auto viewport = rhi::Viewport::fromSize(float(raster.x), float(raster.y));
                    const auto scissor = rhi::ScissorRect::fromSize(
                        static_cast<u32>(raster.x), static_cast<u32>(raster.y));
                    PPR_TEST_ASSERT(not slab.update(TimeSpan{}, scene_camera, not single_sample));

                    auto &scene = fixture.m_pass.sceneTexture();
                    auto &depth = fixture.m_pass.sceneDepthView();
                    auto *sampled_depth = &depth;
                    const auto prepare = [&](const PreRenderContext &pre) {
                        // Provision the catalog without encoding an artwork bake.
                        PPR_TEST_ASSERT(not slab.prepareBackgroundInputs(pre, scene_camera, viewport, scissor));
                        PPR_TEST_ASSERT(not slab.prepareGpuVisibility(pre));
                    };
                    const auto draw = [&](const PreRenderContext &pre) {
                        const auto scene_view = scene.getDefaultView();
                        const rhi::RenderPassColorAttachment color{
                            .view = scene_view, .loadOp = rhi::LoadOp::Load, .storeOp = rhi::StoreOp::Store};
                        const rhi::RenderPassDepthStencilAttachment depth_attachment{
                            .view = &depth, .depthLoadOp = rhi::LoadOp::Load, .depthStoreOp = rhi::StoreOp::Store};
                        const rhi::RenderPassDesc attachments{
                            .colorAttachments = &color,
                            .colorAttachmentCount = 1u,
                            .depthStencilAttachment = &depth_attachment};
                        auto *const pass = pre.m_encoder.beginRenderPass(attachments);
                        PPR_TEST_ASSERT(pass != nullptr);

                        RenderPipelineSignature signature{};
                        signature.m_color_formats[0u] = rhi::Format::RGBA16Float;
                        signature.m_color_format_count = 1u;
                        signature.m_depth_stencil_format = rhi::Format::D32Float;
                        signature.m_sample_count = single_sample ? SampleCount::x1 : SampleCount::x4;
                        signature.m_sample_quality = scene.getDesc().sampleQuality;
                        const RenderPipelineKey key{signature};
                        const DrawContext draw_context{
                            device, *pass, key, viewport, scissor, raster, fixture.m_fence.completed()};
                        const auto error = slab.renderGpuIndirect(draw_context, true);
                        pass->end();
                        PPR_TEST_ASSERT(not error);

                        if (single_sample) {
                            // Pixel-debug depth is copyable but is not a shader resource.
                            const auto copied = fixture.m_pass.snapshotOpaqueDepth(pre);
                            PPR_TEST_ASSERT(copied.has_value());
                            sampled_depth = *copied;
                        }
                    };

                    const auto serial = fixture.renderScene(
                        *grid, destination_mode, float4{tint, behind_depth}, true,
                        std23::function_ref<void(const PreRenderContext &)>{draw},
                        std23::function_ref<void(const PreRenderContext &)>{prepare});
                    slab.notifyFrameSubmitted(fixture.m_last_value);

                    SceneReadback read{
                        .m_inverse_view_projection = scene_camera.m_invert_jittered_view_projection,
                        .m_raster = raster};
                    read.m_depth = fixture.dumpScene(scene, *sampled_depth, effective);
                    for (const auto &rgba: fixture.dumpScene(scene, effective, sampled_depth, true)) {
                        read.m_color.emplace_back(
                            std::bit_cast<float>(rgba[0]), std::bit_cast<float>(rgba[1]), std::bit_cast<float>(rgba[2]),
                            std::bit_cast<float>(rgba[3]));
                    }

                    std::ignore = fixture.resolveScene(serial);
                    return read;
                };

                // From the air side, the rear rim projects past the front apron.
                // The chipped lip must survive over artwork here, at rear depth.
                CameraModel rear_model{};
                rear_model.m_origin = float3{chord_x + 0.75f, 7.5f, -0.7f};
                rear_model.m_z_near = 0.1f;
                Camera rear_camera{ECameraProjection::perspective};
                rear_camera.updateModel(TimeSpan{}, rear_model, Viewport{PixelRect{0, 0, window.x, window.y}});
                const auto rear = capture(rear_camera.getSnapshot(), background, 1.0f, 3u);
                const auto occluded_rear = capture(rear_camera.getSnapshot(), actor, actor_depth, 11u);

                const u32 samples = single_sample ? 1u : 4u;
                const float4 rear_hit{chord_x + 0.045f, 7.5f, 0.5f, 1.0f};
                const float4 clip = rear_hit * inverse(rear.m_inverse_view_projection);
                const auto rear_x = static_cast<u32>(0.5f * (1.0f + clip.x / clip.w) * float(rear.m_raster.x));
                const auto rear_y = static_cast<u32>(0.5f * (1.0f - clip.y / clip.w) * float(rear.m_raster.y));
                PPR_TEST_ASSERT(
                    rear_x < static_cast<u32>(rear.m_raster.x) and rear_y < static_cast<u32>(rear.m_raster.y));

                const auto rear_index = (std::size_t{rear_y} * static_cast<u32>(rear.m_raster.x) + rear_x) * samples;
                const float rear_depth = std::bit_cast<float>(rear.m_depth[rear_index][3u]);
                PPR_TEST_ASSERT(std::abs(rear_depth - clip.z / clip.w) < 1.0e-5f);
                const auto rear_color = rear.m_color[rear_index];
                Gpu::assertClose(float3{rear_color.x, rear_color.y, rear_color.z}, float3{0.5f, 0.0f, 0.0f}, 0.002f);

                const auto occluder = occluded_rear.m_color[rear_index];
                PPR_TEST_ASSERT(std::bit_cast<float>(occluded_rear.m_depth[rear_index][3u]) == actor_depth);
                Gpu::assertClose(float3{occluder.x, occluder.y, occluder.z}, actor, 0.002f);

                if (single_sample) {
                    // This ray hits the opaque front fringe and then the rear's
                    // optical seam. Artwork must pass through both layers.
                    constexpr u32 row = 23u, column = 56u;
                    const float front_step = 1.4f * std::tan(0.5f * rear_model.m_fov) / float(window.y);
                    const float rear_step = front_step * (1.2f / 0.7f);
                    const float y_from_center = 0.5f * float(window.y) - (float(row) + 0.5f);
                    rear_model.m_origin = float3{chord_x + 0.172f, seam_y - y_from_center * rear_step, -0.7f};
                    rear_camera.updateModel(TimeSpan{}, rear_model, Viewport{PixelRect{0, 0, window.x, window.y}});
                    const auto overlap = capture(rear_camera.getSnapshot(), background, 1.0f, 3u);

                    const float x_from_center = float(column) + 0.5f - 0.5f * float(window.x);
                    const float front_x = rear_model.m_origin.x + x_from_center * front_step;
                    const float t = (chord_x + apron_reach - front_x) / front_step;
                    PPR_TEST_ASSERT(t > 0.0f and t < 1.0f);

                    const float front_only_blue = (1.0f - t * t * (3.0f - 2.0f * t)) * background.z;
                    const float blue =
                        overlap.m_color[std::size_t{row} * static_cast<u32>(overlap.m_raster.x) + column].z;
                    PPR_TEST_ASSERT(blue > 0.2f * front_only_blue and blue < 0.85f * front_only_blue);
                }

                // MSAA sample 0 at raster x = 5.375 maps to window x = 8.75.
                const float anchor_shift = single_sample ? 0.0f : -0.25f * pixel_size;
                const auto snapshot = camera_at(near_full_x + anchor_shift);
                const auto over_background = capture(snapshot, background, 1.0f, 3u);
                const auto over_actor = capture(snapshot, actor, actor_depth, 11u);
                const auto seam_background = capture(camera_at(chord_x + 0.25f * pixel_size), background, 1.0f, 3u);
                const auto seam_actor = capture(camera_at(chord_x + 0.25f * pixel_size), actor, actor_depth, 11u);
                const u32 width = static_cast<u32>(over_background.m_raster.x);
                const float height = static_cast<float>(over_background.m_raster.y);
                const float raster_dx = 2.0f * over_background.m_inverse_view_projection[0][0] / float(width);
                u32 partial = 0u, uncovered = 0u, near_full = 0u;
                for (std::size_t i = 0u; i < over_background.m_color.size(); ++i) {
                    const float2 at = single_sample ? float2{0.5f, 0.5f} : Oracle::kSamplePositions[i % samples];
                    const float x = float((i / samples) % width) + at.x;
                    const float y = float((i / samples) / width) + at.y;
                    const float4 world = float4{2.0f * x / float(width) - 1.0f, 1.0f - 2.0f * y / height, 0.0f, 1.0f} *
                                         over_background.m_inverse_view_projection;
                    const bool opaque_row = world.y > seam_y - 0.025f and world.y < seam_y - 0.006f;
                    // The CPU inverse and raster interpolation need not round
                    // the exact chord to the same side. Probe that endpoint
                    // separately and use strictly exterior samples here.
                    if (not opaque_row or world.x <= chord_x + 0.00001f) {
                        continue;
                    }

                    const auto image = over_background.m_color[i];
                    const auto object = over_actor.m_color[i];
                    const float3 image_rgb{image.x, image.y, image.z};
                    const float3 object_rgb{object.x, object.y, object.z};
                    const float bg_depth = std::bit_cast<float>(over_background.m_depth[i][3u]);
                    const float obj_depth = std::bit_cast<float>(over_actor.m_depth[i][3u]);
                    if (world.x >= chord_x + apron_reach) {
                        ++uncovered;
                        PPR_TEST_ASSERT(bg_depth == 1.0f and obj_depth == actor_depth);
                        PPR_TEST_ASSERT(image.w == 1.0f and object.w == 0.0f);
                        Gpu::assertClose(image_rgb, background, 0.001f);
                        Gpu::assertClose(object_rgb, actor, 0.001f);
                        continue;
                    }

                    PPR_TEST_ASSERT(std::abs(bg_depth - 0.25f) <= 1.0e-6f and bg_depth == obj_depth);
                    const float t = std::min((chord_x + apron_reach - world.x) / raster_dx, 1.0f);
                    const float coverage = t * t * (3.0f - 2.0f * t);
                    const float tag = t == 1.0f ? 1.0f : 0.0f;
                    if (image.w != 1.0f or object.w != tag) {
                        _.log(
                            std::format(
                                "{}x partial sample: x={}, y={}, alpha={}/{}", samples, float(world.x), float(world.y),
                                float(image.w), float(object.w)));
                    }

                    PPR_TEST_ASSERT(image.w == 1.0f and object.w == tag);

                    if (coverage > 0.99999f) {
                        ++near_full;
                        // The RGBA16F blend unit can round its source factor
                        // down by one FP16 step at the endpoint.
                        constexpr float blend_factor_ulp = 0x1p-11f;
                        PPR_TEST_ASSERT(std::abs(object.y - (1.0f - coverage) * actor.y) <= blend_factor_ulp * actor.y);
                    } else {
                        ++partial;
                    }

                    const float3 measured = object_rgb - image_rgb;
                    const float3 expected = (1.0f - coverage) * (actor - background);
                    if (std::max(
                            {std::abs(measured.x - expected.x), std::abs(measured.y - expected.y),
                                std::abs(measured.z - expected.z)}) > 0.002f) {
                        _.log(
                            std::format(
                                "{}x sample {}: alpha={}, depth={}, measured RGB=({},{},{}), expected=({},{},{})",
                                single_sample ? 1u : 4u, i, float(image.w), bg_depth, float(measured.x),
                                float(measured.y), float(measured.z), float(expected.x), float(expected.y),
                                float(expected.z)));
                    }

                    Gpu::assertClose(measured, expected, 0.002f);
                    const float3 apron_rgb{0.5f, 0.0f, 0.0f};
                    Gpu::assertClose(image_rgb, coverage * apron_rgb + (1.0f - coverage) * background, 0.002f);
                }

                u32 optical_seam = 0u;
                u32 canonical_optical_seam = 0u;
                const float raster_dy = 2.0f * seam_background.m_inverse_view_projection[1][1] / height;
                for (std::size_t i = 0u; i < seam_background.m_color.size(); ++i) {
                    const float2 at = single_sample ? float2{0.5f, 0.5f} : Oracle::kSamplePositions[i % samples];
                    const float x = float((i / samples) % width) + at.x;
                    const float y = float((i / samples) / width) + at.y;
                    const float4 world = float4{2.0f * x / float(width) - 1.0f, 1.0f - 2.0f * y / height, 0.0f, 1.0f} *
                                         seam_background.m_inverse_view_projection;
                    const float distance = world.x - chord_x;
                    const float seam_row = (world.y - seam_y) / raster_dy;
                    if (distance < -pixel_size and distance > -0.02f and std::abs(seam_row) < 0.35f) {
                        // This fixture requests history tags at both sample
                        // counts. Both materials contribute on the front.
                        PPR_TEST_ASSERT(seam_background.m_color[i].w == 2.0f);
                        PPR_TEST_ASSERT(seam_actor.m_color[i].w == 2.0f);
                        ++canonical_optical_seam;
                    }

                    if (distance <= 0.0f or distance > pixel_size or std::abs(seam_row) >= 0.35f) {
                        continue;
                    }

                    // This straight two-label seam has a one-raster-pixel
                    // transition. The optical material has no height and
                    // transmits 127/255 of the destination light. These hits
                    // are inside the chip's outer antialiasing band.
                    const float optical_weight = 0.5f + seam_row;
                    const float opacity = 1.0f - optical_weight * (127.0f / 255.0f);
                    const auto image = seam_background.m_color[i];
                    const auto object = seam_actor.m_color[i];
                    const float3 measured{object.x - image.x, object.y - image.y, object.z - image.z};
                    Gpu::assertClose(measured, (1.0f - opacity) * (actor - background), 0.025f);
                    PPR_TEST_ASSERT(image.w == 1.0f and object.w == 0.0f);
                    ++optical_seam;
                }

                PPR_TEST_ASSERT(canonical_optical_seam > 0u);

                // The right edge is non-inclusive for the canonical front.
                // Full replacement on the chord must have identical RGB,
                // D32 and eligibility over either destination.
                const auto chord_view = camera_at(chord_x + anchor_shift);
                const auto on_chord = capture(chord_view, actor, actor_depth, 11u);
                const auto on_eligible_chord = capture(chord_view, background, 1.0f, 3u);
                const u32 chord_row = single_sample ? 56u : 29u;
                const u32 chord_column = single_sample ? 8u : 5u;
                const auto chord_index = (std::size_t{chord_row} * width + chord_column) * samples;

                const auto on_edge = on_chord.m_color[chord_index];
                Gpu::assertClose(float3{on_edge.x, on_edge.y, on_edge.z}, float3{0.5f, 0.0f, 0.0f}, 0.001f);
                PPR_TEST_ASSERT(on_edge.w == 1.0f);
                PPR_TEST_ASSERT(std::abs(std::bit_cast<float>(on_chord.m_depth[chord_index][3u]) - 0.25f) <= 1.0e-6f);

                const auto over_eligible = on_eligible_chord.m_color[chord_index];
                for (u32 channel = 0u; channel < 4u; ++channel) {
                    PPR_TEST_ASSERT(over_eligible[channel] == on_edge[channel]);
                }
                PPR_TEST_ASSERT(on_eligible_chord.m_depth[chord_index][3u] == on_chord.m_depth[chord_index][3u]);

                _.log(
                    std::format(
                        "{}x slab apron samples: partial={}, uncovered={}, near full={}, optical seam={}", samples,
                        partial, uncovered, near_full, optical_seam));
                PPR_TEST_ASSERT(partial > 0u and uncovered > 0u and near_full > 0u and optical_seam > 0u);
            }

            TrianglePass actors;
            PPR_TEST_ASSERT(not actors.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not fixture.m_queue->waitOnHost());
                PPR_TEST_ASSERT(not actors.shutdown());
            };

            // Move a green opaque mesh at depth .75 behind the red fringe.
            constexpr float lip_x = chord_x + apron_reach;
            constexpr std::array vertices{
                mesh::StaticMeshVertex{
                    .m_position = {lip_x - 0.007f, seam_y - 0.025f, 0.5f}, .m_normal = {0.0f, 0.0f, 1.0f}},
                mesh::StaticMeshVertex{
                    .m_position = {lip_x + 0.020f, seam_y - 0.025f, 0.5f}, .m_normal = {0.0f, 0.0f, 1.0f}},
                mesh::StaticMeshVertex{
                    .m_position = {lip_x + 0.020f, seam_y - 0.008f, 0.5f}, .m_normal = {0.0f, 0.0f, 1.0f}},
                mesh::StaticMeshVertex{
                    .m_position = {lip_x - 0.007f, seam_y - 0.008f, 0.5f}, .m_normal = {0.0f, 0.0f, 1.0f}}};
            constexpr std::array indices{0u, 1u, 2u, 0u, 2u, 3u};
            const auto bag = actors.uploadMesh(vertices, indices);
            mesh::MaterialAsset green{};
            green.m_base_color = float4{0.0f, 0.0f, 0.0f, 1.0f};
            green.m_emissive = float3{0.0f, 1.0f, 0.0f};
            green.m_is_two_sided = true;
            const std::array<TextureHandle, 4u> no_textures{};
            const auto material = actors.packMaterial(green, no_textures);
            PPR_TEST_ASSERT(bag.has_value() and material.has_value());

            std::vector<std::size_t> blended_control;
            std::vector<std::size_t> hidden_motion;
            const float3 seeded_history{0.0f, 0.0f, 0.0f};
            for (const bool moving_actor: {false, true}) {
                ++cut;
                std::vector<float> seed_depth;
                TrianglePass::TriangleStagedFrame actor_stage{};
                actor_stage.m_instances.push_back({.m_bag = *bag, .m_material = *material});
                for (u32 frame = 0u; frame < 6u; ++frame) {
                    const float anchor = lip_x - 0.002f + (frame > 2u ? (float(frame) - 2.0f) * pixel_size : 0.0f);
                    PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                        device, camera_at(anchor), *grid, Gpu::worldIdentity(82u), cut, fixture.m_fence.completed()));
                    const auto effective = fixture.m_pass.effectiveGrid();
                    const auto &view = fixture.m_pass.sceneCamera();
                    const auto raster = effective.m_raster;
                    const auto viewport = rhi::Viewport::fromSize(float(raster.x), float(raster.y));
                    const auto scissor = rhi::ScissorRect::fromSize(
                        static_cast<u32>(raster.x), static_cast<u32>(raster.y));
                    auto &scene = fixture.m_pass.sceneTexture();
                    auto &depth = fixture.m_pass.sceneDepthView();
                    const auto color_view = scene.getDefaultView();

                    RenderPipelineSignature signature{};
                    signature.m_color_formats[0u] = rhi::Format::RGBA16Float;
                    signature.m_color_format_count = 1u;
                    signature.m_depth_stencil_format = rhi::Format::D32Float;
                    signature.m_sample_count = SampleCount::x4;
                    signature.m_sample_quality = scene.getDesc().sampleQuality;
                    const RenderPipelineKey key{signature};
                    actor_stage.m_instances.front().m_model = float4x4::translate(
                        moving_actor and frame == 1u ? 0.0f : 1.0f, 0.0f, 0.0f);
                    PPR_TEST_ASSERT(not actors.stageSceneActors(actor_stage, true, fixture.m_fence.completed()));
                    PPR_TEST_ASSERT(not actors.update({}, view));
                    PPR_TEST_ASSERT(not slab.update({}, view, true));

                    const auto submit_draw = [&](const bool terrain_draw) {
                        rhi::ComPtr<rhi::ICommandEncoder> encoder;
                        PPR_TEST_ASSERT(not make_error_code(fixture.m_queue->createCommandEncoder(encoder.writeRef())));
                        const PreRenderContext pre{device, *encoder, fixture.m_fence.completed()};
                        if (terrain_draw) {
                            PPR_TEST_ASSERT(not slab.prepareBackgroundInputs(pre, view, viewport, scissor));
                            PPR_TEST_ASSERT(not slab.prepareGpuVisibility(pre));
                        }

                        const auto load = terrain_draw ? rhi::LoadOp::Load : rhi::LoadOp::Clear;
                        const rhi::RenderPassColorAttachment color_attachment{
                            .view = color_view,
                            .loadOp = load,
                            .clearValue = {background.x, background.y, background.z, 1.0f}};
                        const rhi::RenderPassDepthStencilAttachment depth_attachment{
                            .view = &depth,
                            .depthLoadOp = load,
                            .depthStoreOp = rhi::StoreOp::Store,
                            .depthClearValue = 1.0f};
                        const rhi::RenderPassDesc attachments{
                            .colorAttachments = &color_attachment,
                            .colorAttachmentCount = 1u,
                            .depthStencilAttachment = &depth_attachment};
                        auto *const pass = encoder->beginRenderPass(attachments);
                        PPR_TEST_ASSERT(pass != nullptr);
                        const DrawContext draw{
                            device, *pass, key, viewport, scissor, raster, fixture.m_fence.completed()};
                        if (terrain_draw) {
                            PPR_TEST_ASSERT(not slab.renderGpuIndirect(draw, true));
                        } else {
                            PPR_TEST_ASSERT(not actors.prepare(device, key));
                            PPR_TEST_ASSERT(not actors.renderSceneActors(draw, std::nullopt));
                        }

                        pass->end();
                        const auto fence = fixture.submit(*encoder, true);
                        if (terrain_draw) {
                            slab.notifyFrameSubmitted(fence);
                        } else {
                            actors.notifyFrameSubmitted(fence);
                        }

                        return fence;
                    };

                    std::ignore = submit_draw(false);
                    const auto before = fixture.dumpScene(scene, effective, &depth, true);
                    const auto before_depth = fixture.dumpScene(scene, depth, effective);
                    const auto serial = fixture.m_pass.notifySceneSubmitted(submit_draw(true));
                    const auto after = fixture.dumpScene(scene, effective, &depth, true);
                    const auto after_depth = fixture.dumpScene(scene, depth, effective);
                    const auto output = fixture.resolveScene(serial);
                    actors.notifySceneActorsResolved();
                    auto resolved = fixture.readResolved(output.m_view, *grid);
                    PPR_TEST_ASSERT(fixture.m_pass.historyStamp().m_reset == (frame == 0u));
                    if (frame == 0u) {
                        // Seed a different RGB with the real valid view-distance
                        // alpha so the next stationary frame must prove reuse.
                        seed_depth = resolved.m_alpha;
                        std::ranges::fill(resolved.m_rgb, seeded_history);
                        fixture.writeHistory(output.m_view, *grid, resolved);
                        continue;
                    }

                    std::vector<float3> scene_rgb;
                    scene_rgb.reserve(after.size());
                    for (const auto &sample: after) {
                        scene_rgb.push_back(
                            float3{
                                std::bit_cast<float>(sample[0]), std::bit_cast<float>(sample[1]),
                                std::bit_cast<float>(sample[2])});
                    }

                    const auto jitter = Gpu::phaseJitter(frame % 4u);
                    u32 mixed_depth = 0u;
                    for (i32 y = 2; y < grid->m_resolved.y - 2; ++y) {
                        for (i32 x = 2; x < grid->m_resolved.x - 2; ++x) {
                            const int2 pixel{x, y};
                            const auto index = static_cast<std::size_t>(y * grid->m_backing.x + x);
                            bool contaminated = false, eligible = true, covered = false, clear = false;
                            for (const auto &tap: Oracle::requestedReferences(pixel, jitter)) {
                                const auto at = Oracle::sampleIndex(
                                    raster, tap.m_pixel + Oracle::kSceneCrop, tap.m_index);
                                const float z_before = std::bit_cast<float>(before_depth[at][3]);
                                const float z_after = std::bit_cast<float>(after_depth[at][3]);
                                const float alpha_before = std::bit_cast<float>(before[at][3]);
                                const float alpha_after = std::bit_cast<float>(after[at][3]);
                                if (not moving_actor) {
                                    PPR_TEST_ASSERT(alpha_before == 1.0f);
                                }

                                const bool blends_actor = z_before == actor_depth and
                                                          z_after < z_before and
                                                          scene_rgb[at].y > 0.01f;
                                if (blends_actor) {
                                    PPR_TEST_ASSERT(alpha_before == 0.0f and alpha_after == 0.0f);
                                }

                                contaminated |= blends_actor;
                                eligible &= alpha_after == 1.0f;
                                covered |= z_after < 1.0f;
                                clear |= z_after == 1.0f;
                            }

                            if (frame > 2u and eligible and covered and clear) {
                                ++mixed_depth;
                                PPR_TEST_ASSERT(resolved.m_alpha[index] > 0.0f);
                            }

                            const auto current = Oracle::reconstructResolved(pixel, scene_rgb, raster, jitter);
                            PPR_TEST_ASSERT(current.has_value());
                            if (not moving_actor and
                                frame == 1u and
                                eligible and
                                seed_depth[index] > 0.0f and
                                current->m_color.z - current->m_minimum.z > 0.001f) {
                                const float expected = 0.05f * current->m_color.z + 0.95f * current->m_minimum.z;
                                PPR_TEST_ASSERT(resolved.m_alpha[index] > 0.0f);
                                if (std::abs(resolved.m_rgb[index].z - expected) >= 0.00055f) {
                                    _.log(
                                        std::format(
                                            "Static control ({},{}): current={}, min={}, accepted={}, expected={}", x,
                                            y, float(current->m_color.z), float(current->m_minimum.z),
                                            float(resolved.m_rgb[index].z), expected));
                                }

                                PPR_TEST_ASSERT(std::abs(resolved.m_rgb[index].z - expected) < 0.00055f);
                                blended_control.push_back(index);
                            }

                            if (moving_actor and frame == 1u and contaminated) {
                                PPR_TEST_ASSERT(resolved.m_alpha[index] == 0.0f);
                                Gpu::assertClose(resolved.m_rgb[index], current->m_color, 0.001f);
                                hidden_motion.push_back(index);
                            }

                            if (moving_actor and frame == 2u and std::ranges::binary_search(hidden_motion, index)) {
                                PPR_TEST_ASSERT(eligible and resolved.m_alpha[index] > 0.0f);
                                PPR_TEST_ASSERT(resolved.m_rgb[index].y == 0.0f);
                                Gpu::assertClose(resolved.m_rgb[index], current->m_color, 0.001f);
                            }
                        }
                    }

                    if (frame > 2u) {
                        PPR_TEST_ASSERT(mixed_depth > 0u);
                    }
                }
            }

            const auto matching = std::ranges::count_if(hidden_motion, [&](const std::size_t index) {
                return std::ranges::binary_search(blended_control, index);
            });
            _.log(
                std::format(
                    "Moving apron stencils: {}; same stencils with proven static history reuse: {}",
                    hidden_motion.size(), matching));
            PPR_TEST_ASSERT(matching > 0);
        };

        PPR_UNIT_TEST (gpu_stationary_covered_history_samples_the_output_centre) {
            Gpu::Fixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const auto world = Gpu::worldIdentity(34u);
            constexpr float depth = 24.0f / 31.0f; // Z=0, view distance=4.
            constexpr u32 frames = 16u;

            // P1 and P3 exercise the scale-independent 2x resolve. Mode eight
            // is world-stationary, so a corrected stationary history converges
            // to the current spatial reconstruction. A displaced lookup
            // instead converges toward a neighbouring spatial value.
            for (const u32 pixel_scale: {1u, 3u}) {
                const int2 window = pixel_scale == 1u ? int2{24, 16} : int2{48, 32};
                const auto grid = makePresentationGrid(window, pixel_scale);
                PPR_TEST_ASSERT(grid.has_value());

                CameraSnapshot camera{};
                camera.m_origin = float3{0.0f, 0.0f, -4.0f};
                camera.m_view = float4x4::translate(0.0f, 0.0f, 4.0f);
                camera.m_projection = rhi::getPerspectiveMatrix(1.0f, 1.5f, 1.0f, 32.0f);
                camera.m_view_projection = camera.m_view * camera.m_projection;
                camera.m_invert_view_projection = inverse(camera.m_view_projection);
                camera.m_viewport_size = float2{float(window.x), float(window.y)};
                auto &device = fixture.m_rhi->getDevice();

                Gpu::Readback output{};
                PresentationGrid effective{};
                std::vector<float3> samples{};
                float2 jitter{0.0f, 0.0f};
                for (u32 frame = 0u; frame < frames; ++frame) {
                    PPR_TEST_ASSERT(
                        not fixture.m_pass.beginFrame(device, camera, *grid, world, 1u, fixture.m_fence.completed()));
                    effective = fixture.m_pass.effectiveGrid();
                    const auto scene_camera = fixture.m_pass.sceneCamera();
                    jitter = float2{
                        scene_camera.m_jitter.x * 0.5f * float(effective.m_raster.x),
                        -scene_camera.m_jitter.y * 0.5f * float(effective.m_raster.y)};
                    auto &scene = fixture.m_pass.sceneTexture();
                    const u64 serial = fixture.renderScene(*grid, 8u, float4{jitter.x, jitter.y, 0.0f, depth});
                    if (frame + 1u == frames) {
                        const auto colors = fixture.dumpScene(scene, effective);
                        samples.resize(colors.size());
                        for (std::size_t index = 0u; index < colors.size(); ++index) {
                            samples[index] = float3{
                                std::bit_cast<float>(colors[index][0u]), std::bit_cast<float>(colors[index][1u]),
                                std::bit_cast<float>(colors[index][2u])};
                        }
                    }

                    output = fixture.readResolved(fixture.resolveScene(serial).m_view, *grid);
                }

                PPR_TEST_ASSERT(not fixture.m_pass.historyStamp().m_reset);

                u32 discriminating = 0u;
                for (const int2 &pixel: {int2{8, 8}, int2{9, 8}, int2{8, 9}, int2{9, 9}}) {
                    const auto spatial = Oracle::reconstructResolved(pixel, samples, effective.m_raster, jitter);
                    PPR_TEST_ASSERT(spatial.has_value());
                    const auto index = static_cast<std::size_t>(pixel.y * grid->m_backing.x + pixel.x);
                    Gpu::assertClose(output.m_rgb[index], spatial->m_color, 0.02f);
                    PPR_TEST_ASSERT(std::abs(output.m_alpha[index] - 4.0f) < 0.01f);

                    // The test is only meaningful where a displaced lookup
                    // would change the spatial value.
                    const auto neighbour = Oracle::reconstructResolved(
                        int2{pixel.x + 1, pixel.y}, samples, effective.m_raster, jitter);
                    PPR_TEST_ASSERT(neighbour.has_value());
                    discriminating += std::abs(spatial->m_color.x - neighbour->m_color.x) > 0.05f ? 1u : 0u;
                }

                PPR_TEST_ASSERT(discriminating >= 2u);
            }
        };

        PPR_UNIT_TEST (gpu_stationary_history_reads_only_the_same_texel) {
            Gpu::Fixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            auto &device = fixture.m_rhi->getDevice();
            for (const u32 scale: {1u, 3u}) {
                const int2 window{96, 60};
                const auto grid = makePresentationGrid(window, scale);
                PPR_TEST_ASSERT(grid.has_value());

                CameraSnapshot camera{};
                camera.m_origin = float3{8.0f, 8.0f, -7.0f};
                camera.m_view = float4x4::translate(-8.0f, -8.0f, 7.0f);
                camera.m_projection = rhi::getPerspectiveMatrix(1.0f, 1.6f, 0.01f, 1000.0f);
                camera.m_viewport_size = float2{96.0f, 60.0f};
                const auto forward = camera.m_view;

                // Covered, mixed coverage, and clear depth. Each phase has
                // exactly one valid history texel. A nonzero neighbor weight
                // rejects the entire lookup. The rear-facing clear case must
                // still reject a backdrop whose previous clip w is negative.
                for (const auto &[mode, faces_backdrop]:
                    std::array{std::pair{0u, false}, std::pair{8u, true}, std::pair{9u, true}, std::pair{0u, true}}) {
                    camera.m_view = faces_backdrop ? forward : forward * float4x4::scale(-1.0f, 1.0f, -1.0f);
                    camera.m_view_projection = camera.m_view * camera.m_projection;
                    camera.m_invert_view_projection = inverse(camera.m_view_projection);
                    const float4 clip = float4{8.0f, 8.0f, 0.0f, 1.0f} * camera.m_view_projection;
                    const float depth = mode == 0u ? 1.0f : clip.z / clip.w;

                    const auto world = Gpu::worldIdentity(70u + mode);
                    auto previous = fixture.runFrame(camera, *grid, world, 1u, mode, float4{0.0f, 0.0f, 0.0f, depth});
                    auto seed = fixture.readResolved(previous.m_view, *grid);
                    std::ranges::fill(seed.m_alpha, 0.0f);
                    auto accepted = fixture.m_pass.historyStamp().m_presentation_serial;

                    for (u32 frame = 0u; frame < 8u; ++frame) {
                        PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                            device, camera, *grid, world, 1u, fixture.m_fence.completed()));
                        const auto effective = fixture.m_pass.effectiveGrid();
                        const auto scene = fixture.m_pass.sceneCamera();
                        const float2 jitter{
                            scene.m_jitter.x * 0.5f * float(effective.m_raster.x),
                            -scene.m_jitter.y * 0.5f * float(effective.m_raster.y)};
                        auto &color = fixture.m_pass.sceneTexture();
                        auto &scene_depth = fixture.m_pass.sceneDepthView();
                        const auto serial = fixture.renderScene(*grid, mode, float4{jitter.x, jitter.y, 0.0f, depth});
                        const auto taps = fixture.dumpScene(color, scene_depth, effective);

                        std::vector<float3> samples;
                        samples.reserve(taps.size());
                        for (const auto &tap: taps) {
                            samples.emplace_back(
                                std::bit_cast<float>(tap[0]), std::bit_cast<float>(tap[1]),
                                std::bit_cast<float>(tap[2]));
                        }

                        int2 pixel{9, 7};
                        if (mode == 9u) {
                            std::optional<int2> mixed;
                            for (i32 y = 2; y < grid->m_resolved.y - 2 and not mixed; ++y) {
                                for (i32 x = 2; x < grid->m_resolved.x - 2 and not mixed; ++x) {
                                    u32 clear = 0u;
                                    const auto references = Oracle::requestedReferences(int2{x, y}, jitter);
                                    for (const auto &ref: references) {
                                        const auto tap = Oracle::sampleIndex(
                                            effective.m_raster, ref.m_pixel + Oracle::kSceneCrop, ref.m_index);
                                        clear += std::bit_cast<float>(taps[tap][3u]) == 1.0f ? 1u : 0u;
                                    }

                                    if (clear > 0u and clear < references.size()) {
                                        mixed.emplace(x, y);
                                    }
                                }
                            }

                            PPR_TEST_ASSERT(mixed.has_value());
                            pixel = *mixed;
                        }

                        const auto spatial = Oracle::reconstructResolved(pixel, samples, effective.m_raster, jitter);
                        PPR_TEST_ASSERT(spatial.has_value());
                        const auto index = static_cast<std::size_t>(pixel.y * grid->m_backing.x + pixel.x);
                        const float3 to_min = spatial->m_color - spatial->m_minimum;
                        const float3 to_max = spatial->m_maximum - spatial->m_color;
                        seed.m_rgb[index] = dot(to_min, to_min) > dot(to_max, to_max) ? spatial->m_minimum
                                                                                      : spatial->m_maximum;
                        const float3 difference = seed.m_rgb[index] - spatial->m_color;
                        PPR_TEST_ASSERT(dot(difference, difference) > 0.001f);

                        seed.m_alpha[index] = 7.0f;
                        fixture.writeHistory(previous.m_view, *grid, seed);
                        seed.m_alpha[index] = 0.0f;

                        previous = fixture.resolveScene(serial);
                        const auto output = fixture.readResolved(previous.m_view, *grid);
                        const auto stamp = fixture.m_pass.historyStamp();
                        PPR_TEST_ASSERT(stamp.m_established and not stamp.m_reset);
                        PPR_TEST_ASSERT(stamp.m_presentation_serial == accepted + 1u);
                        accepted = stamp.m_presentation_serial;

                        PPR_TEST_ASSERT(output.m_alpha[index] > 0.0f);
                        const float3 expected = faces_backdrop ? spatial->m_color * 0.05f + seed.m_rgb[index] * 0.95f
                                                               : spatial->m_color;
                        Gpu::assertClose(output.m_rgb[index], expected, 0.002f);
                    }
                }
            }
        };

        PPR_UNIT_TEST (gpu_mixed_depth_silhouette_accepts_and_blends_history) {
            Gpu::Fixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const auto world = Gpu::worldIdentity(35u);
            constexpr float depth = 24.0f / 31.0f; // Z=0, view distance=4.

            // P1 and P3 exercise the scale-independent 2x resolve. Mode nine
            // marks one native sample clear, so the affected stencils mix
            // clear and covered depths: the silhouette the policy must keep.
            for (const u32 pixel_scale: {1u, 3u}) {
                const int2 window = pixel_scale == 1u ? int2{18, 12} : int2{36, 24};
                const auto grid = makePresentationGrid(window, pixel_scale);
                PPR_TEST_ASSERT(grid.has_value());

                CameraSnapshot camera{};
                camera.m_origin = float3{0.0f, 0.0f, -4.0f};
                camera.m_view = float4x4::translate(0.0f, 0.0f, 4.0f);
                camera.m_projection = rhi::getPerspectiveMatrix(1.0f, 1.5f, 1.0f, 32.0f);
                camera.m_view_projection = camera.m_view * camera.m_projection;
                camera.m_invert_view_projection = inverse(camera.m_view_projection);
                camera.m_viewport_size = float2{float(window.x), float(window.y)};
                auto &device = fixture.m_rhi->getDevice();

                // Frame one establishes valid history at view distance four.
                PPR_TEST_ASSERT(
                    not fixture.m_pass.beginFrame(device, camera, *grid, world, 1u, fixture.m_fence.completed()));
                const auto first_effective = fixture.m_pass.effectiveGrid();
                const auto first_camera = fixture.m_pass.sceneCamera();
                const float2 first_jitter{
                    first_camera.m_jitter.x * 0.5f * float(first_effective.m_raster.x),
                    -first_camera.m_jitter.y * 0.5f * float(first_effective.m_raster.y)};
                const u64 first_serial = fixture.renderScene(
                    *grid, 9u, float4{first_jitter.x, first_jitter.y, 0.0f, depth});
                const auto first = fixture.resolveScene(first_serial);
                auto history = fixture.readResolved(first.m_view, *grid);

                // Frame two stages the scene; the mixed stencil is selected
                // from this frame's own depths before the history is written.
                PPR_TEST_ASSERT(
                    not fixture.m_pass.beginFrame(device, camera, *grid, world, 1u, fixture.m_fence.completed()));
                const auto effective = fixture.m_pass.effectiveGrid();
                const auto scene_camera = fixture.m_pass.sceneCamera();
                const float2 jitter{
                    scene_camera.m_jitter.x * 0.5f * float(effective.m_raster.x),
                    -scene_camera.m_jitter.y * 0.5f * float(effective.m_raster.y)};
                auto &scene = fixture.m_pass.sceneTexture();
                auto &scene_depth = fixture.m_pass.sceneDepthView();
                const u64 serial = fixture.renderScene(*grid, 9u, float4{jitter.x, jitter.y, 0.0f, depth});
                const auto colors = fixture.dumpScene(scene, effective);
                const auto depths = fixture.dumpScene(scene, scene_depth, effective);
                std::vector<float3> samples(colors.size());
                for (std::size_t index = 0u; index < colors.size(); ++index) {
                    samples[index] = float3{
                        std::bit_cast<float>(colors[index][0u]), std::bit_cast<float>(colors[index][1u]),
                        std::bit_cast<float>(colors[index][2u])};
                }

                std::optional<int2> silhouette{};
                Oracle::Value spatial{};
                float3 seeded{0.0f, 0.0f, 0.0f};
                for (i32 y = 2; y < grid->m_resolved.y - 2 and not silhouette; ++y) {
                    for (i32 x = 2; x < grid->m_resolved.x - 2 and not silhouette; ++x) {
                        bool any_clear = false;
                        bool any_covered = false;
                        for (const auto &ref: Oracle::requestedReferences(int2{x, y}, jitter)) {
                            const auto offset = Oracle::sampleIndex(
                                effective.m_raster, ref.m_pixel + Oracle::kSceneCrop, ref.m_index);
                            const float d32 = std::bit_cast<float>(depths[offset][3u]);
                            any_clear = any_clear or d32 == 1.0f;
                            any_covered = any_covered or d32 < 1.0f;
                        }

                        if (not any_clear or not any_covered) {
                            continue;
                        }

                        const auto candidate = Oracle::reconstructResolved(
                            int2{x, y}, samples, effective.m_raster, jitter);
                        PPR_TEST_ASSERT(candidate.has_value());
                        const float3 midpoint = 0.5f * (candidate->m_minimum + candidate->m_maximum);
                        const float3 expected = candidate->m_color * 0.05f + midpoint * 0.95f;
                        const float3 difference = expected - candidate->m_color;
                        const float magnitude = std::max(
                            {std::abs(difference.x), std::abs(difference.y), std::abs(difference.z)});
                        if (magnitude < 0.005f) {
                            continue;
                        }

                        silhouette = int2{x, y};
                        spatial = *candidate;
                        seeded = midpoint;
                    }
                }

                PPR_TEST_ASSERT(silhouette.has_value());
                const auto index = static_cast<std::size_t>(silhouette->y * grid->m_backing.x + silhouette->x);
                history.m_rgb[index] = seeded;
                fixture.writeHistory(first.m_view, *grid, history);

                const auto output = fixture.readResolved(fixture.resolveScene(serial).m_view, *grid);
                PPR_TEST_ASSERT(not fixture.m_pass.historyStamp().m_reset);
                PPR_TEST_ASSERT(output.m_alpha[index] > 0.0f);
                const float3 expected = spatial.m_color * 0.05f + seeded * 0.95f;
                Gpu::assertClose(output.m_rgb[index], expected, 0.005f);
                const float3 difference = output.m_rgb[index] - spatial.m_color;
                PPR_TEST_ASSERT(
                    std::max({std::abs(difference.x), std::abs(difference.y), std::abs(difference.z)}) > 0.004f);
            }
        };

        PPR_UNIT_TEST (gpu_dynamic_tap_rejects_but_mixed_clear_tap_preserves_history) {
            Gpu::Fixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const int2 window{12, 8};
            const auto grid = makePresentationGrid(window, 1u);
            PPR_TEST_ASSERT(grid.has_value());
            const auto world = Gpu::worldIdentity(22u);
            const auto camera = makeOrthoCamera(window, float3{0.0f, 0.0f, -1.0f});
            const auto index = static_cast<std::size_t>(4 * grid->m_backing.x + 4);
            const float4 color_and_depth{0.5f, 0.25f, 0.125f, 0.625f};

            for (const u32 mode: {3u, 4u, 5u}) {
                // Reset to residue (0,0) so the fixture modifies exactly one
                // of the seven original stencil taps for this resolved pixel.
                const auto frame = fixture.runFrame(camera, *grid, world, mode, mode, color_and_depth);
                const auto output = fixture.readResolved(frame.m_view, *grid);
                Gpu::assertClose(output.m_rgb[index], float3{0.5f, 0.25f, 0.125f}, 1.0e-3f);
                // Mode 4 makes one tap dynamic: spatial-only, alpha zero.
                // Mixed clear/covered in mode 5 keeps the nearest covered
                // foreground, so the silhouette stores reusable history.
                PPR_TEST_ASSERT(output.m_alpha[index] == (mode == 4u ? 0.0f : 0.625f));
            }
        };

        PPR_UNIT_TEST (gpu_history_depth_does_not_gate_a_contributing_tap) {
            Gpu::Fixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const int2 window{20, 12};
            const auto grid = makePresentationGrid(window, 1u);
            PPR_TEST_ASSERT(grid.has_value());
            const auto world = Gpu::worldIdentity(23u);
            const auto camera = makeOrthoCamera(window, float3{0.0f, 0.0f, -1.0f});
            const auto first = fixture.runFrame(camera, *grid, world, 0u, 0u, float4{0.0f, 0.0f, 0.0f, 1.0f});
            auto previous = fixture.readResolved(first.m_view, *grid);
            const auto samples = Oracle::makeProbeSamples(grid->m_raster, 1.0f);
            constexpr float tint = 0.75f;
            const auto spatial = Oracle::expectedFrame(samples, *grid, camera, 1u, false, {}, *grid, camera, tint);
            const auto blended = Oracle::expectedFrame(
                samples, *grid, camera, 1u, true, previous.m_rgb, *grid, camera, tint);

            // Choose an interior texel where the clamp and blend have a
            // measurable effect, so a spatial-only false positive is visible.
            std::optional<std::size_t> rejected;
            std::optional<std::size_t> control;
            for (i32 y = 2; y < grid->m_resolved.y - 2; ++y) {
                for (i32 x = 2; x < grid->m_resolved.x - 2; ++x) {
                    const auto index = static_cast<std::size_t>(y * grid->m_backing.x + x);
                    if (std::abs(spatial[index].x - blended[index].x) > 0.03f) {
                        if (not rejected) {
                            rejected = index;
                        } else if (index > *rejected + static_cast<std::size_t>(grid->m_backing.x) + 1u) {
                            control = index;
                        }
                    }
                }
            }

            PPR_TEST_ASSERT(rejected.has_value() and control.has_value());
            // The stored depth is no longer a rejection gate: Hable's color
            // clamp, not a per-tap depth comparison, bounds the history. A
            // mismatched stored distance must still blend exactly like the
            // matching control.
            previous.m_alpha[*rejected] = 4.0f;
            fixture.writeHistory(first.m_view, *grid, previous);

            const auto frame = fixture.runFrame(camera, *grid, world, 0u, 0u, float4{0.0f, 0.0f, 0.0f, tint});
            const auto result = fixture.readResolved(frame.m_view, *grid);
            Gpu::assertClose(result.m_rgb[*rejected], blended[*rejected], 3.0e-3f);
            Gpu::assertClose(result.m_rgb[*control], blended[*control], 3.0e-3f);
            PPR_TEST_ASSERT(result.m_alpha[*rejected] == 1.0f);
        };

        // ------------------------------------------------------------------
        // static-content phase-variation diagnostic (not a reject-policy gate)
        // ------------------------------------------------------------------

        PPR_UNIT_TEST (gpu_static_content_under_rejected_history_varies_by_phase) {
            Gpu::Fixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const int2 window{18, 12};
            const auto grid = makePresentationGrid(window, 1u);
            PPR_TEST_ASSERT(grid.has_value());
            CameraSnapshot camera{};
            camera.m_origin = float3{0.0f, 0.0f, -4.0f};
            camera.m_view = float4x4::translate(0.0f, 0.0f, 4.0f);
            camera.m_projection = rhi::getPerspectiveMatrix(1.0f, 1.5f, 1.0f, 32.0f);
            camera.m_view_projection = camera.m_view * camera.m_projection;
            camera.m_invert_view_projection = inverse(camera.m_view_projection);
            camera.m_viewport_size = float2{18.0f, 12.0f};
            const auto world = Gpu::worldIdentity(32u);
            auto &device = fixture.m_rhi->getDevice();
            constexpr float depth = 24.0f / 31.0f; // Z=0, view distance=4.
            constexpr std::array names{"opaque_control", "mixed_clear_silhouette", "one_actor_alpha_zero"};

            // Mixed coverage, actor eligibility and slab-optical eligibility
            // are the three candidate causes to adjudicate before changing any
            // reject policy. Non-control variance is evidence, not a bug assertion.
            for (u32 mode = 8u; mode <= 10u; ++mode) {
                const u64 cut = mode;
                Gpu::Fixture::FrameResult previous{};
                for (u32 warmup = 0u; warmup < 32u; ++warmup) {
                    PPR_TEST_ASSERT(
                        not fixture.m_pass.beginFrame(device, camera, *grid, world, cut, fixture.m_fence.completed()));
                    const auto effective = fixture.m_pass.effectiveGrid();
                    const auto ndc_jitter = fixture.m_pass.sceneCamera().m_jitter;
                    const float4 parameters{
                        ndc_jitter.x * 0.5f * float(effective.m_raster.x),
                        -ndc_jitter.y * 0.5f * float(effective.m_raster.y), 0.0f, depth};
                    previous = fixture.finishFrame(*grid, 8u, parameters);
                }

                std::array<Gpu::Readback, 4u> outputs{};
                std::vector<bool> affected(static_cast<std::size_t>(grid->m_backing.x * grid->m_backing.y), false);
                std::array<u32, 4u> invalid_counts{};
                for (u32 phase = 0u; phase < outputs.size(); ++phase) {
                    const auto prior_stamp = fixture.m_pass.historyStamp();
                    PPR_TEST_ASSERT(prior_stamp.m_established and not prior_stamp.m_reset);
                    PPR_TEST_ASSERT(fixture.m_pass.historyTextureForTest() != nullptr);

                    // Rejection writes alpha=0. Restore only prior eligibility,
                    // not RGB, so *every* measured phase is offered valid prior
                    // history. This isolates current rejection from a cascade of
                    // previously invalid history; it is a test-only upload.
                    auto prior = fixture.readResolved(previous.m_view, *grid);
                    for (i32 y = 0; y < grid->m_resolved.y; ++y) {
                        for (i32 x = 0; x < grid->m_resolved.x; ++x) {
                            prior.m_alpha[static_cast<std::size_t>(y * grid->m_backing.x + x)] = 4.0f;
                        }
                    }

                    fixture.writeHistory(previous.m_view, *grid, prior);
                    PPR_TEST_ASSERT(
                        not fixture.m_pass.beginFrame(device, camera, *grid, world, cut, fixture.m_fence.completed()));
                    const auto effective = fixture.m_pass.effectiveGrid();
                    const auto ndc_jitter = fixture.m_pass.sceneCamera().m_jitter;
                    const float2 jitter{
                        ndc_jitter.x * 0.5f * float(effective.m_raster.x),
                        -ndc_jitter.y * 0.5f * float(effective.m_raster.y)};
                    PPR_TEST_ASSERT(same(jitter, Gpu::phaseJitter(phase)));
                    auto &scene = fixture.m_pass.sceneTexture();
                    auto &scene_depth = fixture.m_pass.sceneDepthView();
                    const u64 serial = fixture.renderScene(*grid, mode, float4{jitter.x, jitter.y, 0.0f, depth});
                    const auto colors = fixture.dumpScene(scene, effective);
                    const auto depths = fixture.dumpScene(scene, scene_depth, effective);
                    PPR_TEST_ASSERT(colors.size() == depths.size());
                    u32 marker_samples = 0u;
                    for (const auto &sample: colors) {
                        if (std::bit_cast<float>(sample[0u]) == 0.25f) {
                            ++marker_samples;
                        }
                    }

                    PPR_TEST_ASSERT(marker_samples == 1u);
                    previous = fixture.resolveScene(serial);
                    const auto stamp = fixture.m_pass.historyStamp();
                    PPR_TEST_ASSERT(stamp.m_established and not stamp.m_reset and stamp.m_phase == phase);
                    PPR_TEST_ASSERT(stamp.m_presentation_serial == serial);
                    outputs[phase] = fixture.readResolved(previous.m_view, *grid);
                    for (i32 y = 0; y < grid->m_resolved.y; ++y) {
                        for (i32 x = 0; x < grid->m_resolved.x; ++x) {
                            const auto index = static_cast<std::size_t>(y * grid->m_backing.x + x);
                            invalid_counts[phase] += outputs[phase].m_alpha[index] == 0.0f ? 1u : 0u;
                            const auto refs = Oracle::requestedReferences(int2{x, y}, jitter);
                            for (const auto &ref: refs) {
                                const auto offset = Oracle::sampleIndex(
                                    effective.m_raster, ref.m_pixel + Oracle::kSceneCrop, ref.m_index);
                                const bool marker = std::bit_cast<float>(colors[offset][0u]) == 0.25f;
                                const float alpha = std::bit_cast<float>(colors[offset][3u]);
                                const float d32 = std::bit_cast<float>(depths[offset][3u]);
                                PPR_TEST_ASSERT(alpha == (mode == 10u and marker ? 0.0f : 1.0f));
                                PPR_TEST_ASSERT(d32 == (mode == 9u and marker ? 1.0f : depth));
                                affected[index] = affected[index] or marker;
                            }
                        }
                    }
                }

                u32 measured_pixels = 0u;
                double maximum_variance = 0.0;
                double maximum_delta = 0.0;
                double variance_sum = 0.0;
                for (i32 y = 0; y < grid->m_resolved.y; ++y) {
                    for (i32 x = 0; x < grid->m_resolved.x; ++x) {
                        const auto index = static_cast<std::size_t>(y * grid->m_backing.x + x);
                        if (not affected[index]) {
                            continue;
                        }

                        ++measured_pixels;
                        std::array<double, 3u> variances{};
                        double pixel_delta = 0.0;
                        u32 invalid_phases = 0u;
                        for (u32 channel = 0u; channel < variances.size(); ++channel) {
                            double mean = 0.0;
                            double low = std::numeric_limits<double>::max();
                            double high = std::numeric_limits<double>::lowest();
                            for (const auto &output: outputs) {
                                const double value = static_cast<double>(output.m_rgb[index][channel]);
                                PPR_TEST_ASSERT(std::isfinite(value));
                                mean += value * 0.25;
                                low = std::min(low, value);
                                high = std::max(high, value);
                            }

                            for (const auto &output: outputs) {
                                const double difference = static_cast<double>(output.m_rgb[index][channel]) - mean;
                                variances[channel] += difference * difference * 0.25;
                            }

                            maximum_variance = std::max(maximum_variance, variances[channel]);
                            variance_sum += variances[channel];
                            pixel_delta = std::max(pixel_delta, high - low);
                        }

                        for (const auto &output: outputs) {
                            invalid_phases += output.m_alpha[index] == 0.0f ? 1u : 0u;
                        }

                        maximum_delta = std::max(maximum_delta, pixel_delta);
                        _.log(
                            std::format(
                                "static_phase case={} pixel=({}, {}) population_variance_rgb=({:.9g}, {:.9g}, {:.9g}) "
                                "max_channel_delta={:.9g} invalid_history_phases={}/4",
                                names[mode - 8u], x, y, variances[0u], variances[1u], variances[2u], pixel_delta,
                                invalid_phases));
                    }
                }

                PPR_TEST_ASSERT(measured_pixels > 0u);
                _.log(
                    std::format(
                        "static_phase case={} affected_pixels={} mean_channel_variance={:.9g} "
                        "max_channel_variance={:.9g} max_channel_delta={:.9g} "
                        "invalid_history_pixels_by_phase=({}, {}, {}, {})",
                        names[mode - 8u], measured_pixels, variance_sum / (3.0 * measured_pixels), maximum_variance,
                        maximum_delta, invalid_counts[0u], invalid_counts[1u], invalid_counts[2u], invalid_counts[3u]));
                if (mode == 8u) {
                    // Bounded scene-linear control RMS (sqrt(variance) < 1/32).
                    PPR_TEST_ASSERT(maximum_variance < 1.0 / 1024.0);
                }
            }

            _.log(
                "static_phase case=slab_optical unavailable: reconstruction_probe has no slab material/geometry "
                "bindings or kSlabHableEligibility opt-in; a synthetic alpha=0 is not an optical-path measurement.");
        };

        // ------------------------------------------------------------------
        // untouched production-history convergence measurement
        // ------------------------------------------------------------------

        PPR_UNIT_TEST (gpu_static_silhouette_production_history_convergence) {
            Gpu::Fixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const int2 window{18, 12};
            const auto grid = makePresentationGrid(window, 1u);
            PPR_TEST_ASSERT(grid.has_value());
            CameraSnapshot camera{};
            camera.m_origin = float3{0.0f, 0.0f, -4.0f};
            camera.m_projection = rhi::getPerspectiveMatrix(1.0f, 1.5f, 1.0f, 32.0f);
            camera.m_viewport_size = float2{18.0f, 12.0f};
            const auto world = Gpu::worldIdentity(33u);
            auto &device = fixture.m_rhi->getDevice();
            constexpr float depth = 24.0f / 31.0f;
            constexpr u32 static_frames = 32u;
            constexpr u32 pan_frames = 4u;
            constexpr u32 recovery_frames = 32u;
            constexpr u32 frame_count = static_frames + pan_frames + recovery_frames;
            const auto pixel_count = static_cast<std::size_t>(grid->m_backing.x * grid->m_backing.y);

            struct Statistics {
                double m_sum{};
                double m_maximum{};
                double m_energy{};
                u64 m_count{};

                void add(const float3 difference) {
                    PPR_TEST_ASSERT(
                        std::isfinite(difference.x) and std::isfinite(difference.y) and std::isfinite(difference.z));
                    const double delta = std::max(
                        {std::abs(double(difference.x)), std::abs(double(difference.y)),
                            std::abs(double(difference.z))});

                    m_sum += delta;
                    m_maximum = std::max(m_maximum, delta);
                    const double x = double(difference.x), y = double(difference.y), z = double(difference.z);
                    m_energy += x * x + y * y + z * z;
                    ++m_count;
                }

                [[nodiscard]] double mean() const {
                    return m_count != 0u ? m_sum / double(m_count) : 0.0;
                }
            };

            struct Measurement {
                Statistics m_all{};
                Statistics m_rejected{};
                Statistics m_eligible{};
                Statistics m_prior_invalid{};
                Statistics m_oracle{};
                u64 m_sampled_phases{};
            };

            std::array<Measurement, 4u> measurements{};
            constexpr std::array names{"static_last4", "pan4", "recovery_first4", "recovery_last4"};
            std::array<Gpu::Readback, frame_count> outputs{};
            std::vector<bool> mixed_stencil(pixel_count, false);
            std::vector<bool> exposed_wall(pixel_count, true);
            float2 reference_origin{0.0f, 0.0f};
            float raster_pixels_per_world_x = 0.0f;

            // Falsifiers from review: (a) variation persists with fixed sampling
            // phase / identical inputs; (b) deltas concentrate in eligible pixels
            // or disagree with the independent spatial oracle; (c) production
            // captures show negligible variation. This fixture has no fixed-phase
            // control or production-capture input; neither is claimed here.
            //
            // Stage B is read directly in scene-linear HDR, with no exposure,
            // bloom or presentation scaling. Mode 9 stays active from the first
            // accepted scene through recovery. Never repair alpha or inject history.
            for (u32 frame = 0u; frame < frame_count; ++frame) {
                const u32 pan_step = frame < static_frames ? 0u : std::min(frame - static_frames + 1u, pan_frames);
                camera.m_origin.x = pan_step == 0u ? 0.0f : float(pan_step) * 0.375f / raster_pixels_per_world_x;
                camera.m_view = float4x4::translate(-camera.m_origin.x, 0.0f, 4.0f);
                camera.m_view_projection = camera.m_view * camera.m_projection;
                camera.m_invert_view_projection = inverse(camera.m_view_projection);

                PPR_TEST_ASSERT(
                    not fixture.m_pass.beginFrame(device, camera, *grid, world, 0u, fixture.m_fence.completed()));
                const auto effective = fixture.m_pass.effectiveGrid();
                const auto scene_camera = fixture.m_pass.sceneCamera();
                const float2 jitter{
                    scene_camera.m_jitter.x * 0.5f * float(effective.m_raster.x),
                    -scene_camera.m_jitter.y * 0.5f * float(effective.m_raster.y)};
                const auto rasterPoint = [&](const float x) {
                    const float4 clip = float4{x, 0.0f, 0.0f, 1.0f} * scene_camera.m_jittered_view_projection;
                    PPR_TEST_ASSERT(clip.w > 0.0f);
                    return float2{
                        (clip.x / clip.w + 1.0f) * 0.5f * float(effective.m_raster.x),
                        (1.0f - clip.y / clip.w) * 0.5f * float(effective.m_raster.y)};
                };

                const float2 origin = rasterPoint(0.0f);
                if (frame == 0u) {
                    reference_origin = origin - jitter;
                    raster_pixels_per_world_x = rasterPoint(1.0f).x - origin.x;
                    PPR_TEST_ASSERT(raster_pixels_per_world_x > 0.0f);
                }

                // Translate the entire procedural world, including its clear
                // silhouette, by the actual camera projection, not by frame ID.
                const float2 displacement = origin - reference_origin;
                // notifySceneSubmitted invalidates the staged slot, so keep the
                // staged scene views before rendering, as the phase test does.
                auto &scene = fixture.m_pass.sceneTexture();
                auto &scene_depth = fixture.m_pass.sceneDepthView();
                const u64 serial = fixture.renderScene(*grid, 9u, float4{displacement.x, displacement.y, 0.0f, depth});

                std::optional<u32> measurement;
                if (frame >= static_frames - 4u and frame < static_frames) {
                    measurement = 0u;
                } else if (frame >= static_frames and frame < static_frames + pan_frames) {
                    measurement = 1u;
                } else if (frame >= static_frames + pan_frames and frame < static_frames + pan_frames + 4u) {
                    measurement = 2u;
                } else if (frame >= frame_count - 4u) {
                    measurement = 3u;
                }

                // Dump only the measurement windows and the initial fixture
                // check; intermediate frames still run the identical scene.
                std::vector<float3> samples{};
                if (measurement or frame == 0u) {
                    const auto colors = fixture.dumpScene(scene, effective);
                    const auto depths = fixture.dumpScene(scene, scene_depth, effective);
                    PPR_TEST_ASSERT(colors.size() == depths.size());
                    samples.resize(colors.size(), float3{0.0f, 0.0f, 0.0f});
                    u32 clear_samples = 0u;
                    u32 covered_samples = 0u;
                    for (std::size_t sample = 0u; sample < colors.size(); ++sample) {
                        PPR_TEST_ASSERT(std::bit_cast<float>(colors[sample][3u]) == 1.0f);
                        samples[sample] = float3{
                            std::bit_cast<float>(colors[sample][0u]), std::bit_cast<float>(colors[sample][1u]),
                            std::bit_cast<float>(colors[sample][2u])};
                        const float d32 = std::bit_cast<float>(depths[sample][3u]);
                        clear_samples += d32 == 1.0f ? 1u : 0u;
                        covered_samples += d32 < 1.0f ? 1u : 0u;
                    }

                    PPR_TEST_ASSERT(clear_samples > 0u and covered_samples > 0u);

                    if (frame == 0u) {
                        for (i32 y = 0; y < grid->m_resolved.y; ++y) {
                            for (i32 x = 0; x < grid->m_resolved.x; ++x) {
                                bool any_clear = false;
                                bool any_covered = false;
                                for (const auto &ref: Oracle::requestedReferences(int2{x, y}, jitter)) {
                                    const auto offset = Oracle::sampleIndex(
                                        effective.m_raster, ref.m_pixel + Oracle::kSceneCrop, ref.m_index);
                                    const float d32 = std::bit_cast<float>(depths[offset][3u]);
                                    any_clear = any_clear or d32 == 1.0f;
                                    any_covered = any_covered or d32 < 1.0f;
                                }

                                mixed_stencil[static_cast<std::size_t>(y * grid->m_backing.x + x)] = any_clear and
                                                                                                     any_covered;
                            }
                        }
                    }
                }

                const auto resolved = fixture.resolveScene(serial);
                const auto stamp = fixture.m_pass.historyStamp();
                PPR_TEST_ASSERT(stamp.m_established and stamp.m_presentation_serial == serial);
                PPR_TEST_ASSERT(frame == 0u or not stamp.m_reset);
                PPR_TEST_ASSERT(stamp.m_phase == frame % 4u);
                outputs[frame] = fixture.readResolved(resolved.m_view, *grid);

                if (frame >= static_frames + pan_frames) {
                    for (i32 y = 0; y < grid->m_resolved.y; ++y) {
                        for (i32 x = 0; x < grid->m_resolved.x; ++x) {
                            const auto index = static_cast<std::size_t>(y * grid->m_backing.x + x);
                            exposed_wall[index] = exposed_wall[index] and outputs[frame].m_alpha[index] > 0.0f;
                        }
                    }
                }

                if (not measurement) {
                    continue;
                }

                auto &total = measurements[*measurement];
                Measurement phase{};
                ++total.m_sampled_phases;

                for (i32 y = 0; y < grid->m_resolved.y; ++y) {
                    for (i32 x = 0; x < grid->m_resolved.x; ++x) {
                        const auto index = static_cast<std::size_t>(y * grid->m_backing.x + x);
                        const bool rejected = outputs[frame].m_alpha[index] == 0.0f;
                        const float3 delta = outputs[frame].m_rgb[index] - outputs[frame - 1u].m_rgb[index];
                        for (auto *const stats: {&total, &phase}) {
                            stats->m_all.add(delta);
                            (rejected ? stats->m_rejected : stats->m_eligible).add(delta);
                            if (outputs[frame - 1u].m_alpha[index] == 0.0f) {
                                stats->m_prior_invalid.add(delta);
                            }
                        }

                        if (not rejected) {
                            continue;
                        }

                        const auto spatial = Oracle::reconstructResolved(
                            int2{x, y}, samples, effective.m_raster, jitter);
                        PPR_TEST_ASSERT(spatial.has_value());
                        const float3 error = outputs[frame].m_rgb[index] - spatial->m_color;
                        total.m_oracle.add(error);
                        phase.m_oracle.add(error);
                    }
                }

                _.log(
                    std::format(
                        "production_history_phase case={} frame={} phase={} all_mean={:.9g} all_max={:.9g} "
                        "rejected_mean={:.9g} rejected_max={:.9g} rejected_n={} eligible_mean={:.9g} "
                        "eligible_max={:.9g} eligible_n={} rejected_energy_fraction={:.9g} "
                        "oracle_mean={:.9g} oracle_max={:.9g}",
                        names[*measurement], frame, stamp.m_phase, phase.m_all.mean(), phase.m_all.m_maximum,
                        phase.m_rejected.mean(), phase.m_rejected.m_maximum, phase.m_rejected.m_count,
                        phase.m_eligible.mean(), phase.m_eligible.m_maximum, phase.m_eligible.m_count,
                        phase.m_all.m_energy > 0.0 ? phase.m_rejected.m_energy / phase.m_all.m_energy : 0.0,
                        phase.m_oracle.mean(), phase.m_oracle.m_maximum));
            }

            _.log(
                "production_history units=scene_linear_HDR delta=max_abs_RGB(frame-previous_frame) "
                "energy=sum_squared_RGB_delta; rejected=current_history_alpha_zero (dynamic only); eligible=current_alpha_positive "
                "(not proof of prior bilinear acceptance); scene_alpha=1 throughout; prior_invalid=same_pixel_prior_"
                "alpha_zero (not reprojected taps); zero_count_mean=0; RGB snapshots retained for all accepted frames");
            for (u32 row = 0u; row < measurements.size(); ++row) {
                const auto &stats = measurements[row];
                PPR_TEST_ASSERT(stats.m_sampled_phases == 4u and stats.m_all.m_count > 0u);
                PPR_TEST_ASSERT(stats.m_eligible.m_count > 0u);
                _.log(
                    std::format(
                        "production_history case={} phases={} all_mean={:.9g} all_max={:.9g} "
                        "rejected_mean={:.9g} rejected_max={:.9g} rejected_n={} eligible_mean={:.9g} "
                        "eligible_max={:.9g} eligible_n={} rejected_energy_fraction={:.9g} "
                        "prior_invalid_mean={:.9g} prior_invalid_max={:.9g} prior_invalid_n={} "
                        "oracle_mean={:.9g} oracle_max={:.9g}",
                        names[row], stats.m_sampled_phases, stats.m_all.mean(), stats.m_all.m_maximum,
                        stats.m_rejected.mean(), stats.m_rejected.m_maximum, stats.m_rejected.m_count,
                        stats.m_eligible.mean(), stats.m_eligible.m_maximum, stats.m_eligible.m_count,
                        stats.m_all.m_energy > 0.0 ? stats.m_rejected.m_energy / stats.m_all.m_energy : 0.0,
                        stats.m_prior_invalid.mean(), stats.m_prior_invalid.m_maximum, stats.m_prior_invalid.m_count,
                        stats.m_oracle.mean(), stats.m_oracle.m_maximum));
            }

            Statistics early_wall{};
            Statistics late_wall{};
            u32 wall_pixels = 0u;

            for (i32 y = 0; y < grid->m_resolved.y; ++y) {
                for (i32 x = 0; x < grid->m_resolved.x; ++x) {
                    const auto index = static_cast<std::size_t>(y * grid->m_backing.x + x);
                    if (not mixed_stencil[index] or not exposed_wall[index]) {
                        continue;
                    }

                    ++wall_pixels;
                    for (u32 sample = 0u; sample < 4u; ++sample) {
                        const u32 early = static_frames + pan_frames + sample;
                        const u32 late = frame_count - 4u + sample;
                        early_wall.add(outputs[early].m_rgb[index] - outputs[early - 1u].m_rgb[index]);
                        late_wall.add(outputs[late].m_rgb[index] - outputs[late - 1u].m_rgb[index]);
                    }
                }
            }

            PPR_TEST_ASSERT(wall_pixels > 0u);
            _.log(
                std::format(
                    "production_history exposed_wall_pixels={} recovery_still_frames={} early_mean={:.9g} "
                    "early_max={:.9g} late_mean={:.9g} late_max={:.9g} converges_again_observed={} "
                    "(report_only: last4_mean<=first4_mean, not an asymptotic convergence proof)",
                    wall_pixels, recovery_frames, early_wall.mean(), early_wall.m_maximum, late_wall.mean(),
                    late_wall.m_maximum, late_wall.mean() <= early_wall.mean()));
            _.log(
                "production_history missing_controls=fixed_sampling_phase,actual_prior_bilinear_acceptance_mask,"
                "production_capture,slab_optical_path; no production-bug or oracle-error bound is asserted");
        };

        PPR_UNIT_TEST (gpu_only_coverage_revision_resets_after_content_changes) {
            Gpu::Fixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const int2 window{12, 8};
            const auto grid = makePresentationGrid(window, 1u);
            PPR_TEST_ASSERT(grid.has_value());
            const auto world = Gpu::worldIdentity(24u);
            const auto camera = makeOrthoCamera(window, float3{0.0f, 0.0f, -1.0f});
            auto &device = fixture.m_rhi->getDevice();
            const auto submit = [&](const u64 coverage, const float4 scene_color) {
                PPR_TEST_ASSERT(not fixture.m_pass.beginFrame(
                    device, camera, *grid, world, 0u, fixture.m_fence.completed(), false,
                    {.m_coverage_revision = coverage}));
                std::ignore = fixture.finishFrame(*grid, 1u, scene_color);
                return fixture.m_pass.historyStamp();
            };

            PPR_TEST_ASSERT(submit(17u, float4{0.25f, 0.25f, 0.25f, 1.0f}).m_reset);
            PPR_TEST_ASSERT(not submit(17u, float4{1.0f, 0.25f, 0.25f, 1.0f}).m_reset); // Heat.
            PPR_TEST_ASSERT(not submit(17u, float4{0.25f, 1.0f, 0.25f, 1.0f}).m_reset); // Same-class paint.
            PPR_TEST_ASSERT(submit(18u, float4{0.25f, 0.25f, 0.25f, 1.0f}).m_reset); // Coverage.
        };

        // ------------------------------------------------------------------
        // ordered scene writers
        // ------------------------------------------------------------------

        PPR_UNIT_TEST (gpu_history_writers_follow_scene_acceptance_order) {
            Gpu::Fixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const int2 window{12, 8};
            const auto grid = makePresentationGrid(window, 1u);
            PPR_TEST_ASSERT(grid.has_value());
            const auto world = Gpu::worldIdentity(11u);
            const auto camera = makeOrthoCamera(window, float3{0.0f, 0.0f, -1.0f});
            auto &device = fixture.m_rhi->getDevice();
            const auto stage_scene = [&] {
                PPR_TEST_ASSERT(
                    not fixture.m_pass.beginFrame(device, camera, *grid, world, 0u, fixture.m_fence.completed()));
                return fixture.renderScene(*grid, 1u, float4{0.5f, 0.25f, 0.0f, 1.0f});
            };

            const u64 first = stage_scene();
            const u64 second = stage_scene();
            PPR_TEST_ASSERT(first == 1u and second == 2u);

            rhi::ComPtr<rhi::ICommandEncoder> encoder;
            PPR_TEST_ASSERT(not make_error_code(fixture.m_queue->createCommandEncoder(encoder.writeRef())));
            const PreRenderContext context{device, *encoder, fixture.m_fence.completed(), {}};
            PPR_TEST_ASSERT(fixture.m_pass.prepare(context, second) == std::errc::device_or_resource_busy);

            std::ignore = fixture.resolveScene(first);
            PPR_TEST_ASSERT(fixture.m_pass.historyStamp().m_presentation_serial == first);
            PPR_TEST_ASSERT(fixture.m_pass.historyStamp().m_phase == 0u);

            std::ignore = fixture.resolveScene(second);
            PPR_TEST_ASSERT(fixture.m_pass.historyStamp().m_presentation_serial == second);
            PPR_TEST_ASSERT(fixture.m_pass.historyStamp().m_phase == 1u);
        };

        PPR_UNIT_TEST (gpu_declined_history_writer_cannot_resume) {
            Gpu::Fixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };

            const int2 window{12, 8};
            const auto grid = makePresentationGrid(window, 1u);
            PPR_TEST_ASSERT(grid.has_value());
            const auto world = Gpu::worldIdentity(12u);
            const auto camera = makeOrthoCamera(window, float3{0.0f, 0.0f, -1.0f});
            auto &device = fixture.m_rhi->getDevice();
            const auto stage_scene = [&] {
                PPR_TEST_ASSERT(
                    not fixture.m_pass.beginFrame(device, camera, *grid, world, 0u, fixture.m_fence.completed()));
                return fixture.renderScene(*grid, 1u, float4{0.5f, 0.25f, 0.0f, 1.0f});
            };

            const u64 first = stage_scene();
            const u64 second = stage_scene();
            fixture.m_pass.discardUnsubmitted(first);
            PPR_TEST_ASSERT(not fixture.m_pass.historyStamp().m_established);
            std::ignore = fixture.resolveScene(second);

            rhi::ComPtr<rhi::ICommandEncoder> encoder;
            PPR_TEST_ASSERT(not make_error_code(fixture.m_queue->createCommandEncoder(encoder.writeRef())));
            const PreRenderContext context{device, *encoder, fixture.m_fence.completed(), {}};
            PPR_TEST_ASSERT(fixture.m_pass.prepare(context, first) == std::errc::operation_not_permitted);
            PPR_TEST_ASSERT(fixture.m_pass.historyStamp().m_presentation_serial == second);
            PPR_TEST_ASSERT(fixture.m_pass.historyStamp().m_phase == 0u);
        };

        // ------------------------------------------------------------------
        // scene eligibility and delayed resolve
        // ------------------------------------------------------------------

        PPR_UNIT_TEST (gpu_actor_motion_controls_history_eligibility) {
            Gpu::Fixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };
            auto &device = fixture.m_rhi->getDevice();
            Renderer renderer;
            TrianglePass actors;
            PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
            PPR_TEST_ASSERT(not actors.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not renderer.waitOnHost());
                PPR_TEST_ASSERT(not actors.shutdown());
                PPR_TEST_ASSERT(not renderer.shutdown());
            };

            // Cover the guarded camera completely, with a varying albedo so
            // clamped seeded history remains distinguishable from current RGB.
            constexpr std::array vertices{
                mesh::StaticMeshVertex{.m_position = {-64.0f, -64.0f, 0.0f}, .m_normal = {0.0f, 0.0f, 1.0f}},
                mesh::StaticMeshVertex{
                    .m_position = {192.0f, -64.0f, 0.0f}, .m_normal = {0.0f, 0.0f, 1.0f}, .m_texcoord = {16.0f, 0.0f}},
                mesh::StaticMeshVertex{
                    .m_position = {-64.0f, 192.0f, 0.0f}, .m_normal = {0.0f, 0.0f, 1.0f}, .m_texcoord = {0.0f, 16.0f}}};
            constexpr std::array indices{0u, 1u, 2u};
            const auto bag = actors.uploadMesh(vertices, indices);
            PPR_TEST_ASSERT(bag.has_value());

            constexpr std::byte white{255u};
            constexpr std::array pixels{std::byte{0u}, std::byte{0u}, std::byte{0u}, white, white, white, white, white};
            const std::array<std::span<const std::byte>, 1u> levels{pixels};
            const auto texture = actors.uploadTexture(
                makeRgbaMipFixture(2u, 1u, image::ENativeImageFormat::rgba8_linear, levels));
            PPR_TEST_ASSERT(texture.has_value());

            mesh::MaterialAsset opaque{};
            opaque.m_is_two_sided = true;
            opaque.m_roughness = 1.0f;
            opaque.m_metallic = 0.0f;
            const std::array textures{*texture, TextureHandle{}, TextureHandle{}, TextureHandle{}};
            const auto material = actors.packMaterial(opaque, textures);
            const auto replacement = actors.packMaterial(opaque, textures);
            PPR_TEST_ASSERT(material.has_value() and replacement.has_value());

            const int2 window{16, 16};
            const auto grid = makePresentationGrid(window, 1u);
            PPR_TEST_ASSERT(grid.has_value());
            auto camera = makeOrthoCamera(window, float3{0.0f, 0.0f, -1.0f});
            // Put the z=0 actor at covered depth .5, not the clear depth 1.
            camera.m_projection[2][2] = 0.5f;
            camera.m_view_projection = camera.m_view * camera.m_projection;
            camera.m_invert_projection = inverse(camera.m_projection);
            camera.m_invert_view_projection = inverse(camera.m_view_projection);
            auto &pass = fixture.m_pass;
            TrianglePass::TriangleStagedFrame stage{};
            stage.m_instances.push_back({.m_bag = *bag, .m_material = *material});

            for (u32 frame = 0u; frame < 7u; ++frame) {
                if (frame == 2u) {
                    stage.m_instances[0u].m_model = float4x4::translate(0.125f, 0.0f, 0.0f);
                } else if (frame == 4u) {
                    // Same count and transform, but a different material sequence.
                    stage.m_instances[0u].m_material = *replacement;
                } else if (frame == 5u) {
                    // A count change also invalidates an otherwise matching prefix.
                    stage.m_instances.push_back({.m_bag = *bag, .m_material = *material});
                } else if (frame == 6u) {
                    // A later sequence mismatch must invalidate the unchanged
                    // first instance too, not only the mismatching instance.
                    stage.m_instances[1u].m_material = *replacement;
                }

                const bool stationary = frame == 1u;
                const auto completed = renderer.completedFenceValue();
                if (stationary) {
                    auto declined = stage;
                    declined.m_instances[0u].m_model = float4x4::translate(0.5f, 0.0f, 0.0f);
                    PPR_TEST_ASSERT(not actors.stageSceneActors(declined, true, completed));
                    actors.discardSceneActors();
                }

                PPR_TEST_ASSERT(not actors.stageSceneActors(stage, true, completed));
                PPR_TEST_ASSERT(not pass.beginFrame(
                    device, camera, *grid, Gpu::worldIdentity(25u), 0u, fixture.m_fence.completed()));
                const auto effective = pass.effectiveGrid();
                const auto jitter = Gpu::phaseJitter(frame % 4u);
                PPR_TEST_ASSERT(not actors.update({}, pass.sceneCamera()));

                auto &color = pass.sceneTexture();
                auto &depth = pass.sceneDepthView();
                const auto color_view = color.getDefaultView();
                const rhi::RenderPassColorAttachment color_attachment{
                    .view = color_view.get(), .clearValue = {0.0f, 0.0f, 0.0f, 1.0f}};
                const rhi::RenderPassDepthStencilAttachment depth_attachment{
                    .view = &depth, .depthStoreOp = rhi::StoreOp::Store, .depthClearValue = 1.0f};
                const rhi::RenderPassDesc attachments{
                    .colorAttachments = &color_attachment,
                    .colorAttachmentCount = 1u,
                    .depthStencilAttachment = &depth_attachment};
                const auto draw = [&](const DrawContext &context) -> std::error_code {
                    PPR_RETURN_ERROR_ON_FAIL(
                        ReconstructionTest, actors.prepare(context.m_device, context.m_render_pipeline_key));
                    return actors.renderSceneActors(context, std::nullopt);
                };
                DrawSubmission submission{"actor motion", DrawCallback{draw}};
                submission.m_viewport = rhi::Viewport::fromSize(
                    static_cast<float>(effective.m_raster.x), static_cast<float>(effective.m_raster.y));
                submission.m_scissor = rhi::ScissorRect::fromSize(
                    static_cast<u32>(effective.m_raster.x), static_cast<u32>(effective.m_raster.y));
                PPR_TEST_ASSERT(not renderer.render("actor motion scene", attachments, {submission}));

                const auto fence = renderer.lastSubmittedFenceValue();
                actors.notifyFrameSubmitted(fence);
                const u64 serial = pass.notifySceneSubmitted(fence);
                PPR_TEST_ASSERT(not renderer.waitForFenceValue(fence));

                const auto samples = fixture.dumpScene(color, effective);
                std::vector<float3> rgb;
                rgb.reserve(samples.size());
                for (const auto &sample: samples) {
                    PPR_TEST_ASSERT(sample[3u] == std::bit_cast<u32>(stationary ? 1.0f : 0.0f));
                    rgb.push_back(
                        float3{
                            std::bit_cast<float>(sample[0u]), std::bit_cast<float>(sample[1u]),
                            std::bit_cast<float>(sample[2u])});
                }

                if (frame == 2u) {
                    // A accepted the motion, but B did not commit it. The next
                    // frame must still reject history at the new transform.
                    pass.discardUnsubmitted(serial);
                    continue;
                }

                const auto resolved = fixture.resolveScene(serial);
                actors.notifySceneActorsResolved();
                auto output = fixture.readResolved(resolved.m_view, *grid);
                const auto centre = static_cast<std::size_t>(8 * grid->m_backing.x + 8);
                PPR_TEST_ASSERT(std::abs(output.m_alpha[centre] - (stationary ? 1.0f : 0.0f)) < 0.002f);
                if (frame == 0u) {
                    // First appearance is conservatively moving. Seed valid
                    // depth-one black history to prove frame two consumes it,
                    // rather than merely publishing an eligible current frame.
                    for (std::size_t index = 0u; index < output.m_rgb.size(); ++index) {
                        output.m_rgb[index] = float3{0.0f, 0.0f, 0.0f};
                        output.m_alpha[index] = 1.0f;
                    }

                    fixture.writeHistory(resolved.m_view, *grid, output);
                } else if (stationary) {
                    PPR_TEST_ASSERT(not pass.historyStamp().m_reset);
                    u32 history_blended = 0u;
                    for (i32 y = 4; y < 12; ++y) {
                        for (i32 x = 4; x < 12; ++x) {
                            const auto current = Oracle::reconstructResolved(
                                int2{x, y}, rgb, effective.m_raster, jitter);
                            PPR_TEST_ASSERT(current.has_value());
                            if (current->m_color.x - current->m_minimum.x <= 0.02f) {
                                continue;
                            }

                            const auto index = static_cast<std::size_t>(y * grid->m_backing.x + x);
                            const float delta = current->m_color.x - current->m_minimum.x;
                            const float value = output.m_rgb[index].x;
                            // A stationary camera gives zero sample motion, so
                            // accepted history uses exactly 5% current RGB;
                            // black history clamps to the contributing minimum.
                            PPR_TEST_ASSERT(value >= current->m_minimum.x + 0.05f * delta - 0.003f);
                            PPR_TEST_ASSERT(value <= current->m_minimum.x + 0.05f * delta + 0.003f);
                            ++history_blended;
                        }
                    }

                    PPR_TEST_ASSERT(history_blended > 0u);
                }
            }
        };

        PPR_UNIT_TEST (gpu_masked_actor_samples_write_no_history_eligibility) {
            Gpu::Fixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };
            auto &device = fixture.m_rhi->getDevice();
            Renderer renderer;
            TrianglePass actors;
            PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
            PPR_TEST_ASSERT(not actors.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not renderer.waitOnHost());
                PPR_TEST_ASSERT(not actors.shutdown());
                PPR_TEST_ASSERT(not renderer.shutdown());
            };

            // This triangle covers the whole raster. A two-texel alpha ramp
            // puts the mask cutoff through the middle of the central pixel.
            constexpr std::array vertices{
                mesh::StaticMeshVertex{.m_position = {-1.0f, -1.0f, 0.25f}, .m_normal = {0.0f, 0.0f, 1.0f}},
                mesh::StaticMeshVertex{
                    .m_position = {3.0f, -1.0f, 0.25f}, .m_normal = {0.0f, 0.0f, 1.0f}, .m_texcoord = {2.0f, 0.0f}},
                mesh::StaticMeshVertex{
                    .m_position = {-1.0f, 3.0f, 0.25f}, .m_normal = {0.0f, 0.0f, 1.0f}, .m_texcoord = {0.0f, 2.0f}}};
            constexpr std::array indices{0u, 1u, 2u};
            const auto bag = actors.uploadMesh(vertices, indices);
            PPR_TEST_ASSERT(bag.has_value());

            constexpr std::byte white{255u};
            constexpr std::array pixels{white, white, white, std::byte{0u}, white, white, white, white};
            const std::array<std::span<const std::byte>, 1u> levels{pixels};
            const auto texture = actors.uploadTexture(
                makeRgbaMipFixture(2u, 1u, image::ENativeImageFormat::rgba8_linear, levels));
            PPR_TEST_ASSERT(texture.has_value());

            mesh::MaterialAsset masked{};
            masked.m_alpha_mode = mesh::EAlphaMode::mask;
            masked.m_is_two_sided = true;
            const std::array textures{*texture, TextureHandle{}, TextureHandle{}, TextureHandle{}};
            const auto material = actors.packMaterial(masked, textures);
            PPR_TEST_ASSERT(material.has_value());

            const int2 window{16, 16};
            const auto grid = makePresentationGrid(window, 1u);
            PPR_TEST_ASSERT(grid.has_value());

            auto camera = makeOrthoCamera(window, float3{0.0f, 0.0f, -1.0f});
            camera.m_jittered_view_projection = float4x4::identity();
            PPR_TEST_ASSERT(not actors.update({}, camera));

            TrianglePass::TriangleStagedFrame stage{};
            stage.m_instances.push_back({.m_bag = *bag, .m_material = *material});
            const auto completed = renderer.completedFenceValue();
            PPR_TEST_ASSERT(not actors.stageSceneActors(stage, true, completed));

            auto &pass = fixture.m_pass;
            PPR_TEST_ASSERT(not pass.beginFrame(device, camera, *grid, Gpu::worldIdentity(24u), 0u, completed));
            const auto effective = pass.effectiveGrid();
            const int2 raster = effective.m_raster;
            PPR_TEST_ASSERT(raster.x % 2 == 1);
            auto &color = pass.sceneTexture();
            auto &depth = pass.sceneDepthView();
            const auto color_view = color.getDefaultView();
            const rhi::RenderPassColorAttachment color_attachment{
                .view = color_view.get(), .clearValue = {0.0f, 0.0f, 0.0f, 1.0f}};
            const rhi::RenderPassDepthStencilAttachment depth_attachment{
                .view = &depth, .depthStoreOp = rhi::StoreOp::Store, .depthClearValue = 1.0f};
            const rhi::RenderPassDesc attachments{
                .colorAttachments = &color_attachment,
                .colorAttachmentCount = 1u,
                .depthStencilAttachment = &depth_attachment};
            const auto draw = [&](const DrawContext &context) -> std::error_code {
                PPR_RETURN_ERROR_ON_FAIL(
                    ReconstructionTest, actors.prepare(context.m_device, context.m_render_pipeline_key));
                return actors.renderSceneActors(context, std::nullopt);
            };
            DrawSubmission submission{"masked actor", DrawCallback{draw}};
            submission.m_viewport = rhi::Viewport::fromSize(static_cast<float>(raster.x), static_cast<float>(raster.y));
            submission.m_scissor = rhi::ScissorRect::fromSize(static_cast<u32>(raster.x), static_cast<u32>(raster.y));
            PPR_TEST_ASSERT(not renderer.render("masked actor scene", attachments, {submission}));

            const auto fence = renderer.lastSubmittedFenceValue();
            actors.notifyFrameSubmitted(fence);
            const u64 serial = pass.notifySceneSubmitted(fence);
            PPR_TEST_ASSERT(not renderer.waitForFenceValue(fence));

            const auto scene_depth = fixture.dumpScene(color, depth, effective);
            const auto scene_color = fixture.dumpScene(color, effective);
            pass.discardUnsubmitted(serial);

            constexpr auto clear_depth = std::bit_cast<u32>(1.0f);
            constexpr auto actor_depth = std::bit_cast<u32>(0.25f);
            const int2 middle{raster.x / 2, raster.y / 2};
            const auto first = Oracle::sampleIndex(raster, middle, 0u);
            // Standard locations one and three are to the right of the cutoff.
            PPR_TEST_ASSERT(scene_depth[first + 0u][3u] == clear_depth);
            PPR_TEST_ASSERT(scene_depth[first + 1u][3u] == actor_depth);
            PPR_TEST_ASSERT(scene_depth[first + 2u][3u] == clear_depth);
            PPR_TEST_ASSERT(scene_depth[first + 3u][3u] == actor_depth);

            PPR_TEST_ASSERT(scene_color.size() == scene_depth.size());
            // This is the first accepted actor frame, so surviving samples
            // remain conservatively moving; discarded samples keep clear alpha.
            for (std::size_t sample = 0u; sample < scene_depth.size(); ++sample) {
                const bool survives = scene_depth[sample][3u] == actor_depth;
                PPR_TEST_ASSERT(scene_depth[sample][3u] == (survives ? actor_depth : clear_depth));
                PPR_TEST_ASSERT(scene_color[sample][3u] == std::bit_cast<u32>(survives ? 0.0f : 1.0f));
            }
        };

        PPR_UNIT_TEST (gpu_glass_tank_keeps_scene_attachments_owned_by_delayed_resolve) {
            std::atomic<u32> validation_diagnostics{};
            std::mutex writer_mutex;
            std::optional<Log::Policy> previous_writer;
            const auto observe_log = [&](const Log::Entry &entry) {
                if (std::string_view{entry.m_site.m_category.m_name} == "RHI" and
                    entry.m_site.m_verbosity >= Log::ELevel::warning) {
                    validation_diagnostics.fetch_add(1u, std::memory_order_relaxed);
                }

                const std::scoped_lock lock{writer_mutex};
                (*previous_writer)(entry);
            };
            {
                const std::scoped_lock lock{writer_mutex};
                previous_writer = Log::setWriterPolicy(observe_log);
            }
            PPR_DEFER {
                std::ignore = Log::flush(true);
                std::ignore = Log::setWriterPolicy(*previous_writer);
            };

            Gpu::Fixture fixture{};
            fixture.initialize();
            PPR_DEFER {
                fixture.shutdown();
            };
            auto &device = fixture.m_rhi->getDevice();
            Renderer renderer;
            GridPass grid;
            PostProcessPass post;
            PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
            PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
            PPR_TEST_ASSERT(not post.initialize(*fixture.m_shaders, std::filesystem::current_path()));
            PPR_DEFER {
                PPR_TEST_ASSERT(not renderer.waitOnHost());
                PPR_TEST_ASSERT(not post.shutdown());
                PPR_TEST_ASSERT(not grid.shutdown());
                PPR_TEST_ASSERT(not renderer.shutdown());
            };

            const auto buffer = [&](const auto &data) {
                rhi::BufferDesc desc{};
                desc.elementSize = static_cast<u32>(sizeof(data.front()));
                desc.size = std::size(data) * sizeof(data.front());
                desc.usage = rhi::BufferUsage::ShaderResource;
                desc.defaultState = rhi::ResourceState::ShaderResource;
                rhi::ComPtr<rhi::IBuffer> result;
                PPR_TEST_ASSERT(not make_error_code(device.createBuffer(desc, data.data(), result.writeRef())));
                return result;
            };

            constexpr u32 edge = WorldLightingPass::kWorldEdge;
            constexpr u16 glass = 1u, water = 2u, opaque = 3u;
            GridStagedFrame stage{};
            stage.m_world_edge = edge;
            stage.m_has_background = true;
            stage.m_terrain_visuals = {
                GridTerrainVisual{
                    .m_material_id = glass,
                    .m_color_rgba = 0xffffffffu,
                    .m_opacity = 0.0f,
                    .m_ior = 1.0f,
                    .m_surface_flags = kGridSurfaceOpticalBlend},
                GridTerrainVisual{
                    .m_material_id = water,
                    .m_color_rgba = 0x0000ff80u,
                    .m_opacity = 1.0f,
                    .m_ior = 1.0f,
                    .m_surface_flags = kGridSurfaceParticleLiquid | kGridSurfaceOpticalBlend,
                    .m_transport_model = kGridTransportAbsorbingV1,
                    .m_sigma_per_m = {0.01f, 0.01f, 0.01f}},
                GridTerrainVisual{.m_material_id = opaque, .m_color_rgba = 0x00ff00ffu, .m_ior = 1.0f}};
            stage.m_terrain_images = {makeConstantRgbaMipFixture(
                4u, 4u, {std::byte{204u}, std::byte{204u}, std::byte{204u}, std::byte{255u}}, 3u)};
            // Staging requires an opaque base. The nearest red layer supplies
            // the artwork without distance fog.
            constexpr std::array artwork_tints{0x000000ffu, 0u, 0u, 0xff0000ffu};
            for (std::size_t n = 0u; n < stage.m_background_layers.size(); ++n) {
                stage.m_background_layers[n] = GridBackgroundLayer{
                    .m_texture_index = 0u,
                    .m_order = static_cast<u32>(n),
                    .m_color_rgba = artwork_tints[n],
                    .m_repeat_period_m = 8.0f,
                    .m_parallax_factor = 0.0f};
            }

            const auto water_word = lighting::packCell(water, 0.0);
            PPR_TEST_ASSERT(water_word.has_value());
            constexpr u32 row_axis = 7u;
            constexpr u32 row_count = row_axis * row_axis;
            constexpr float radius = 0.3f;
            std::array<GridParticleMetadataRow, row_count> rows{};
            std::array<std::array<float, 18u>, row_count> hot{};
            std::array<std::array<float, 7u>, row_count> cold{};
            for (std::size_t row = 0u; row < rows.size(); ++row) {
                rows[row] = {
                    .m_id_low = static_cast<u32>(row + 1u),
                    .m_source_row = static_cast<u32>(row),
                    .m_material_temperature = *water_word,
                    .m_radius = radius};
                hot[row][0u] = 6.75f + 0.25f * static_cast<float>(row % row_axis);
                hot[row][1u] = 6.75f + 0.25f * static_cast<float>(row / row_axis);
                hot[row][15u] = 1.0f;
                cold[row][0u] = 2.0f;
                cold[row][1u] = std::numbers::pi_v<float> * radius * radius;
                cold[row][2u] = 1.0f;
            }

            const auto metadata = prepareGridParticleMetadata(device, rows, row_count, 1.0, 1u);
            PPR_TEST_ASSERT(metadata.has_value());
            const auto epoch = std::make_shared<std::atomic<u64>>(1u);
            auto particles = GridParticleGpuView{
                .m_numerical = buffer(hot),
                .m_readonly = buffer(cold),
                .m_metadata = *metadata,
                .m_live_epoch = epoch,
                .m_world = grid.activeWorldIdentity(),
                .m_device_epoch = 1u,
                .m_publication = 1u,
                .m_terrain_revision = 1u,
                .m_joint_tick = 1u};
            stage.m_gpu_particles = particles;
            PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));
            PPR_TEST_ASSERT(not grid.applyGpuParticleView(particles));

            const auto glass_word = lighting::packCell(glass, 0.0);
            const auto opaque_word = lighting::packCell(opaque, 0.0);
            PPR_TEST_ASSERT(glass_word.has_value() and opaque_word.has_value());
            Array<SlabCellWrite> open_writes;
            Array<u32> words(std::size_t{edge} * edge, 0u);
            for (u32 y = 2u; y <= 6u; ++y) {
                const std::size_t row_offset = std::size_t{y} * edge;
                for (u32 x = 2u; x <= 6u; ++x) {
                    if (x == 4u and y == 4u) {
                        continue;
                    }

                    const bool control = x == 2u and y == 2u;
                    words[row_offset + x] = control ? *opaque_word : *glass_word;
                    open_writes.push_back({.m_xy = (y << 16u) | x, .m_old_id = control ? opaque : glass});
                }
            }

            auto terrain = SlabTerrain::create(edge, words);
            PPR_TEST_ASSERT(terrain.has_value());
            PPR_TEST_ASSERT(not grid.stageSlabInitial(edge, 1u, std::move(words), terrain->initialBlocks()));

            lighting::CH uniform{};
            uniform.m_coefficients[0] = float3{2.5066283f, 2.5066283f, 2.5066283f};
            const auto packed = lighting::packCH(uniform);
            PPR_TEST_ASSERT(packed.has_value());
            const Array<lighting::PackedCH> ch(lighting::kFineCHRecordCount, *packed);
            const Array<u32> resolved_cells(std::size_t{edge} * edge, 0u);
            PPR_TEST_ASSERT(not DisplayCHTest::set(grid, device, buffer(resolved_cells), ch));

            u64 coverage = 1u;
            const auto change_front = [&](const bool open) {
                auto writes = open_writes;
                if (not open) {
                    for (auto &write: writes) {
                        std::swap(write.m_old_id, write.m_new_id);
                    }
                }

                auto edits = terrain->apply(writes);
                PPR_TEST_ASSERT(edits.has_value());
                ++coverage;
                PPR_TEST_ASSERT(not grid.stageSlabEdits(
                    coverage, coverage, std::move(edits->m_static_ranges), std::move(edits->m_static_words),
                    std::move(edits->m_blocks)));
                epoch->store(coverage, std::memory_order_release);
                particles.m_device_epoch = coverage;
                particles.m_publication = coverage;
                particles.m_terrain_revision = coverage;
                PPR_TEST_ASSERT(not grid.applyGpuParticleView(particles));
            };

            const int2 window{130, 130};
            const auto presentation = makePresentationGrid(window, 1u);
            PPR_TEST_ASSERT(presentation.has_value());

            constexpr float eye_z = -0.25f;
            constexpr float view_width = 8.0f;
            constexpr float far_clip = 4.0f;
            auto camera = makeOrthoCamera(window, float3{0.0f, 0.0f, eye_z}, 130.0f / view_width);
            camera.m_camera_mode = ECameraProjection::orthographic;
            camera.m_ortho_scale = view_width / 130.0f;

            // Both the tank front and the lit artwork receiver must be in clip
            // range. Keep the fixture's XY framing unchanged.
            PPR_TEST_ASSERT(grid.backdropReceiverZ() - eye_z < far_clip);
            camera.m_projection = float4x4::orthoD3D(0.0f, view_width, 0.0f, view_width, 0.0f, far_clip);
            camera.m_view_projection = camera.m_view * camera.m_projection;
            camera.m_invert_projection = inverse(camera.m_projection);
            camera.m_invert_view_projection = inverse(camera.m_view_projection);
            const auto world = Gpu::worldIdentity(31u);
            auto &pass = fixture.m_pass;

            const auto idle = [&] {
                PPR_TEST_ASSERT(not renderer.waitForFenceValue(renderer.lastSubmittedFenceValue()));
                PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
            };

            struct SceneCapture {
                rhi::ITexture *m_color{};
                rhi::ITextureView *m_depth{};
                PresentationGrid m_grid{};
                std::optional<GridParticlePresentationIdentity> m_particles{};
                u64 m_serial{};
            };

            const auto draw_scene = [&] {
                PPR_TEST_ASSERT(not pass.beginFrame(
                    device, camera, *presentation, world, 0u, renderer.completedFenceValue(), false,
                    {.m_coverage_revision = coverage, .m_backdrop_world_z = grid.backdropReceiverZ()}));
                const auto effective = pass.effectiveGrid();
                PPR_TEST_ASSERT(effective.m_raster.x > 0 and effective.m_raster.y > 0);
                const auto viewport = rhi::Viewport::fromSize(float(effective.m_raster.x), float(effective.m_raster.y));
                const auto scissor = rhi::ScissorRect::fromSize(
                    static_cast<u32>(effective.m_raster.x), static_cast<u32>(effective.m_raster.y));
                const auto &scene_camera = pass.sceneCamera();
                // Keep both the red artwork and blue liquid visible at the rim.
                const GridRenderTuning tuning{.m_subsurface_strength = 0.0f};
                PPR_TEST_ASSERT(not grid.update(
                    TimeSpan{}, scene_camera, true, pass.materialGradientScale(), 0u, float3{zero_v}, std::nullopt,
                    tuning));

                const auto prepare = [&](const PreRenderContext &context) -> std::error_code {
                    PPR_RETURN_ERROR_ON_FAIL(
                        ReconstructionTest, grid.prepareBackgroundInputs(context, scene_camera, viewport, scissor));
                    PPR_RETURN_ERROR_ON_FAIL(
                        ReconstructionTest, grid.prepareBackground(context, scene_camera, viewport, scissor));
                    PPR_RETURN_ERROR_ON_FAIL(ReconstructionTest, grid.prepareGpuVisibility(context));
                    PPR_RETURN_ERROR_ON_FAIL(ReconstructionTest, grid.prepareGpuParticles(context));
                    return grid.prepareParticleSurface(context, scene_camera, viewport, scissor);
                };
                const auto draw = [&](const DrawContext &context) -> std::error_code {
                    PPR_RETURN_ERROR_ON_FAIL(ReconstructionTest, grid.renderBackground(context));
                    PPR_RETURN_ERROR_ON_FAIL(ReconstructionTest, grid.renderGpuIndirect(context, true));
                    return grid.renderSolidLiquidParticles(context);
                };

                SceneCapture capture{&pass.sceneTexture(), &pass.sceneDepthView(), effective};
                const auto color_view = capture.m_color->getDefaultView();
                const rhi::RenderPassColorAttachment color{
                    .view = color_view.get(),
                    .loadOp = rhi::LoadOp::Clear,
                    .storeOp = rhi::StoreOp::Store,
                    .clearValue = {0.0f, 0.0f, 0.0f, 1.0f}};
                const rhi::RenderPassDepthStencilAttachment depth{
                    .view = capture.m_depth,
                    .depthLoadOp = rhi::LoadOp::Clear,
                    .depthStoreOp = rhi::StoreOp::Store,
                    .depthClearValue = 1.0f};
                const rhi::RenderPassDesc desc{
                    .colorAttachments = &color, .colorAttachmentCount = 1u, .depthStencilAttachment = &depth};
                DrawSubmission submission{"glass tank", DrawCallback{draw}};
                submission.m_viewport = viewport;
                submission.m_scissor = scissor;
                PPR_TEST_ASSERT(not renderer.render(
                    string_literal{std::in_place, "glass tank A"}, desc, {submission}, PreRenderCallback{prepare}));

                PPR_TEST_ASSERT(renderer.lastSubmitSettlement() == FrameSettlement::kSubmitted);
                const auto fence = renderer.lastSubmittedFenceValue();
                grid.notifyFrameSubmitted(fence);
                capture.m_serial = pass.notifySceneSubmitted(fence);

                capture.m_particles = grid.drawnParticleIdentity(false);
                const GridParticlePresentationIdentity expected_particles{
                    particles.m_world, particles.m_publication, particles.m_terrain_revision, particles.m_joint_tick};
                PPR_TEST_ASSERT(capture.m_particles == expected_particles);
                idle();
                return capture;
            };

            rhi::TextureDesc dummy{};
            dummy.size = {.width = 1u, .height = 1u, .depth = 1u};
            dummy.format = rhi::Format::RGBA16Float;
            dummy.usage = rhi::TextureUsage::RenderTarget;
            dummy.defaultState = rhi::ResourceState::RenderTarget;
            rhi::ComPtr<rhi::ITexture> target;
            PPR_TEST_ASSERT(not make_error_code(device.createTexture(dummy, nullptr, target.writeRef())));
            std::vector<u64> submitted;
            const auto resolve = [&](const u64 serial, ResolvedHdrView &view,
                                     std::optional<PostProcessPass::PictureSource> source = std::nullopt,
                                     const bool decline = false) {
                if (source) {
                    PPR_TEST_ASSERT(not post.beginFrame(
                        device, presentation->m_resolved, world, renderer.completedFenceValue(), {}));
                }

                const auto prepare = [&](const PreRenderContext &context) -> std::error_code {
                    PPR_RETURN_ERROR_ON_FAIL(ReconstructionTest, pass.prepare(context, serial));
                    view = pass.resolved();
                    return source ? post.prepare(context, view, PostProcessSettings{}, TimeSpan{}) : std::error_code{};
                };
                const auto finalize = [&](const PreRenderContext &context) -> std::error_code {
                    PPR_RETURN_ERROR_ON_FAIL(ReconstructionTest, pass.finalize(context));
                    if (source) {
                        PPR_RETURN_ERROR_ON_FAIL(ReconstructionTest, post.finalize(context));
                    }

                    return decline ? std::make_error_code(std::errc::operation_canceled) : std::error_code{};
                };
                const auto draw = [&](const DrawContext &context) { return post.render(context); };
                const DrawSubmission treatment{"glass tank treatment", DrawCallback{draw}};
                const auto error = source
                                       ? renderer.renderToTexture(
                                             post.outputTexture(), {treatment}, {}, PreRenderCallback{prepare},
                                             PostRenderCallback{finalize})
                                       : renderer.renderToTexture(
                                             *target, {}, {}, PreRenderCallback{prepare}, PostRenderCallback{finalize});
                if (not error and renderer.lastSubmitSettlement() == FrameSettlement::kSubmitted) {
                    const auto fence = renderer.lastSubmittedFenceValue();
                    pass.notifySubmitted(fence, serial);
                    if (source) {
                        source->m_history = pass.historyStamp();
                        post.notifySubmitted(fence, *source);
                    }

                    submitted.push_back(serial);
                    idle();
                    PPR_TEST_ASSERT(not pass.collectCompleted(fence));
                } else if (source and renderer.lastSubmitSettlement() == FrameSettlement::kRejected) {
                    pass.discardUnsubmitted(serial);
                    post.discardUnsubmitted();
                }

                return error;
            };

            const auto present_retained = [&](const SceneCapture &first) {
                const WorldBoundary first_boundary{1u, 1u, 1u, EWorldBoundaryPhase::released};
                const WorldBoundary second_boundary{1u, 1u, 2u, EWorldBoundaryPhase::released};
                const PostProcessPass::AppliedPictureKey key{
                    .m_grid = *presentation, .m_lighting = PostProcessPass::PictureLighting{}, .m_upsampling = true};
                ResolvedHdrView view{};
                PPR_TEST_ASSERT(not resolve(
                    first.m_serial, view,
                    PostProcessPass::PictureSource{
                        .m_content = {first_boundary, world},
                        .m_key = key,
                        .m_particles = first.m_particles,
                        .m_presentation_serial = first.m_serial}));
                const auto exposure = post.exposureRoleForTest();
                const auto history = pass.historyStamp();
                const auto old_picture = post.acceptedPicture();
                PPR_TEST_ASSERT(old_picture.has_value());

                change_front(true);
                const auto second = draw_scene();
                PPR_TEST_ASSERT(second.m_particles != first.m_particles);
                PPR_TEST_ASSERT(
                    resolve(
                        second.m_serial, view,
                        PostProcessPass::PictureSource{
                            .m_content = {second_boundary, world},
                            .m_key = key,
                            .m_particles = second.m_particles,
                            .m_presentation_serial = second.m_serial},
                        true) == std::errc::operation_canceled);
                PPR_TEST_ASSERT((submitted == std::vector<u64>{1u}));

                const auto decision = selectPictureSource(
                    WorldOffer::live(second_boundary), DesiredPicture{camera, key},
                    {.m_accepted = post.acceptedPicture(), .m_overlay_compatible = true});
                PPR_TEST_ASSERT(decision.has_value());
                const auto *const retained = std::get_if<RetainedB>(&*decision);
                PPR_TEST_ASSERT(retained and retained->picture == old_picture->m_picture);
                PPR_TEST_ASSERT(post.latchPicture(retained->picture));
                const auto fences = post.pictureUseFencesForTest();

                rhi::TextureDesc screen_desc = dummy;
                screen_desc.size.width = static_cast<u32>(window.x);
                screen_desc.size.height = static_cast<u32>(window.y);
                rhi::ComPtr<rhi::ITexture> screen;
                PPR_TEST_ASSERT(not make_error_code(device.createTexture(screen_desc, nullptr, screen.writeRef())));
                const auto draw = [&](const DrawContext &context) { return post.present(context, retained->picture); };
                PPR_TEST_ASSERT(not renderer.renderToTexture(*screen, {{"retained glass tank", DrawCallback{draw}}}));
                const auto &picture = post.pictureSource(retained->picture);
                PPR_TEST_ASSERT(picture.m_content.m_boundary == first_boundary and picture.m_content.m_grid == world);
                PPR_TEST_ASSERT(picture.m_particles == first.m_particles and picture.m_particles != second.m_particles);
                PPR_TEST_ASSERT(picture.m_presentation_serial == first.m_serial);

                const auto c_fence = renderer.lastSubmittedFenceValue();
                post.settlePictureRead(retained->picture, c_fence);
                auto expected_fences = fences;
                expected_fences[retained->picture.slot()] = c_fence;
                PPR_TEST_ASSERT(c_fence > fences[retained->picture.slot()]);
                PPR_TEST_ASSERT(post.pictureUseFencesForTest() == expected_fences);
                PPR_TEST_ASSERT(post.exposureRoleForTest().m_slot == exposure.m_slot);
                PPR_TEST_ASSERT(post.exposureRoleForTest().m_active_baseline == exposure.m_active_baseline);
                PPR_TEST_ASSERT(pass.historyStamp().m_presentation_serial == history.m_presentation_serial);
                PPR_TEST_ASSERT(pass.historyStamp().m_index == history.m_index);
                idle();
            };

            const auto dump = [&](const SceneCapture &scene) {
                return fixture.dumpScene(*scene.m_color, *scene.m_depth, scene.m_grid);
            };
            constexpr auto clear_depth = std::bit_cast<u32>(1.0f);
            constexpr auto front_depth = std::bit_cast<u32>(-eye_z / far_clip);
            const auto prove_rim = [&](const std::vector<Gpu::Fixture::SceneSample> &closed,
                                       const std::vector<Gpu::Fixture::SceneSample> &open) {
                u32 rim_pixels = 0u;
                for (std::size_t pixel = 0u; pixel < closed.size(); pixel += 4u) {
                    const auto samples = std::span{closed}.subspan(pixel, 4u);
                    const auto holes = std::ranges::count_if(
                        samples, [](const auto &sample) { return sample[3u] == clear_depth; });
                    if (holes == 0 or holes == 4) {
                        continue;
                    }

                    // The silhouette may meet the edge of the viewport, but
                    // only the aperture has blue liquid over red artwork.
                    const auto is_wet = [](const auto &sample) {
                        return std::bit_cast<float>(sample[0u]) > 0.1f and std::bit_cast<float>(sample[2u]) > 0.05f;
                    };
                    if (not std::ranges::any_of(samples, is_wet)) {
                        continue;
                    }

                    ++rim_pixels;
                    for (std::size_t n = 0u; n < samples.size(); ++n) {
                        const auto &sample = samples[n];
                        const auto &opened = open[pixel + n];
                        PPR_TEST_ASSERT(opened[3u] == clear_depth);
                        if (sample[3u] == clear_depth) {
                            PPR_TEST_ASSERT(is_wet(sample));
                        } else {
                            PPR_TEST_ASSERT(sample[3u] == front_depth);
                            PPR_TEST_ASSERT(std::abs(std::bit_cast<float>(sample[0u]) - 0.8f) < 0.005f);
                            PPR_TEST_ASSERT(std::bit_cast<float>(sample[2u]) < 0.005f);
                        }
                    }
                }

                PPR_TEST_ASSERT(rim_pixels > 0u);
            };

            enum class Settlement {
                accepted,
                declined,
                retained,
                uncertain
            };
            for (const auto settlement:
                {Settlement::accepted, Settlement::declined, Settlement::retained, Settlement::uncertain}) {
                if (settlement != Settlement::accepted) {
                    PPR_TEST_ASSERT(not pass.shutdown());
                    PPR_TEST_ASSERT(not pass.initialize(*fixture.m_shaders, std::filesystem::current_path()));
                    change_front(false);
                }

                submitted.clear();
                const auto first = draw_scene();
                if (settlement == Settlement::retained) {
                    PPR_TEST_ASSERT(first.m_serial == 1u);
                    present_retained(first);
                    continue;
                }

                const auto a1 = dump(first);
                change_front(true);
                const auto second = draw_scene();
                PPR_TEST_ASSERT(first.m_serial == 1u and second.m_serial == 2u);
                PPR_TEST_ASSERT(first.m_depth->getTexture() != second.m_depth->getTexture());
                PPR_TEST_ASSERT(first.m_color != second.m_color);
                PPR_TEST_ASSERT(dump(first) == a1);
                prove_rim(a1, dump(second));

                ResolvedHdrView view{};
                PPR_TEST_ASSERT(not pass.historyStamp().m_established);
                if (settlement == Settlement::uncertain) {
                    renderer.setInjectedSubmitFailure(true);
                    PPR_TEST_ASSERT(resolve(first.m_serial, view) == std::errc::io_error);
                    PPR_TEST_ASSERT(renderer.lastSubmitSettlement() == FrameSettlement::kSubmitFailed);
                    PPR_TEST_ASSERT(renderer.checkFrameAdmission() == std::errc::state_not_recoverable);
                    pass.stopAdmission();
                    pass.discardUnsubmitted(first.m_serial);
                    PPR_TEST_ASSERT(submitted.empty() and not pass.historyStamp().m_established);
                    PPR_TEST_ASSERT(
                        pass.beginFrame(device, camera, *presentation, world, 0u, renderer.completedFenceValue()) ==
                        std::errc::operation_not_permitted);
                    break;
                }

                if (settlement == Settlement::declined) {
                    PPR_TEST_ASSERT(resolve(first.m_serial, view, std::nullopt, true) == std::errc::operation_canceled);
                    PPR_TEST_ASSERT(renderer.lastSubmitSettlement() == FrameSettlement::kRejected);
                    PPR_TEST_ASSERT(not pass.historyStamp().m_established);
                    pass.discardUnsubmitted(first.m_serial);
                    PPR_TEST_ASSERT(not resolve(second.m_serial, view));
                    const auto accepted = pass.historyStamp();
                    PPR_TEST_ASSERT(resolve(first.m_serial, view) == std::errc::operation_not_permitted);
                    PPR_TEST_ASSERT((submitted == std::vector<u64>{2u}));
                    PPR_TEST_ASSERT(pass.historyStamp().m_presentation_serial == accepted.m_presentation_serial);
                    PPR_TEST_ASSERT(pass.historyStamp().m_index == accepted.m_index and accepted.m_reset);
                } else {
                    PPR_TEST_ASSERT(resolve(second.m_serial, view) == std::errc::device_or_resource_busy);
                    PPR_TEST_ASSERT(not resolve(first.m_serial, view));
                    const int2 resolved = presentation->m_resolved;
                    const int2 backing = presentation->m_backing;
                    PPR_TEST_ASSERT(
                        resolved.x > 0 and resolved.y > 0 and resolved.x <= backing.x and resolved.y <= backing.y);
                    const auto stride = static_cast<std::size_t>(backing.x);

                    const auto b1 = fixture.readResolved(view, *presentation);
                    const auto a1_color = fixture.dumpScene(*first.m_color, first.m_grid);
                    PPR_TEST_ASSERT(a1_color.size() == a1.size());
                    std::vector<float3> colors;
                    colors.reserve(a1.size());
                    for (const auto &sample: a1) {
                        colors.emplace_back(
                            std::bit_cast<float>(sample[0u]), std::bit_cast<float>(sample[1u]),
                            std::bit_cast<float>(sample[2u]));
                    }

                    // The green surface has equal red and blue specular terms.
                    // Glass adds red artwork, including on the green side of
                    // the seam, where the sample is optical and uncertified.
                    const auto is_opaque = [&](const std::size_t sample) {
                        const float3 &rgb = colors[sample];
                        return rgb.x == rgb.z and rgb.y > rgb.x;
                    };
                    u32 mixed_samples = 0u;
                    for (std::size_t sample = 0u; sample < a1.size(); ++sample) {
                        if (a1[sample][3u] == front_depth) {
                            const float tag = std::bit_cast<float>(a1_color[sample][3u]);
                            PPR_TEST_ASSERT(tag == (is_opaque(sample) ? 1.0f : 2.0f));
                            if (colors[sample].x > colors[sample].z and colors[sample].y > colors[sample].z) {
                                ++mixed_samples;
                            }
                        }
                    }

                    PPR_TEST_ASSERT(mixed_samples != 0u);
                    const auto expected = Oracle::expectedFrame(
                        colors, *presentation, camera, 0u, false, {}, *presentation, camera);
                    u32 glass_pixels = 0u;
                    u32 opaque_pixels = 0u;
                    for (i32 y = 0; y < resolved.y; ++y) {
                        const auto row_offset = static_cast<std::size_t>(y) * stride;
                        for (i32 x = 0; x < resolved.x; ++x) {
                            const auto index = row_offset + static_cast<std::size_t>(x);
                            Gpu::assertClose(b1.m_rgb[index], expected[index], 0.003f);

                            const auto refs = Oracle::requestedReferences(int2{x, y}, float2{0.0f, 0.0f});
                            const auto offset_of = [&](const Oracle::Sample &ref) {
                                const int2 physical = ref.m_pixel + Oracle::kSceneCrop;
                                const int2 raster = first.m_grid.m_raster;
                                PPR_TEST_ASSERT(physical.x >= 0 and physical.y >= 0);
                                PPR_TEST_ASSERT(physical.x < raster.x and physical.y < raster.y);
                                return Oracle::sampleIndex(raster, physical, ref.m_index);
                            };
                            const bool interior_glass = std::ranges::all_of(refs, [&](const Oracle::Sample &ref) {
                                const auto offset = offset_of(ref);
                                return a1[offset][3u] == front_depth and not is_opaque(offset);
                            });
                            const bool interior_opaque = std::ranges::all_of(refs, [&](const Oracle::Sample &ref) {
                                const auto offset = offset_of(ref);
                                return a1[offset][3u] == front_depth and is_opaque(offset);
                            });
                            if (interior_glass or interior_opaque) {
                                PPR_TEST_ASSERT(std::abs(b1.m_alpha[index] - (-eye_z)) < 0.001f);
                            }

                            if (interior_glass) {
                                ++glass_pixels;
                            } else if (interior_opaque) {
                                ++opaque_pixels;
                            }
                        }
                    }

                    PPR_TEST_ASSERT(glass_pixels > 0u and opaque_pixels > 0u);
                    PPR_TEST_ASSERT(not resolve(second.m_serial, view));
                    PPR_TEST_ASSERT((submitted == std::vector<u64>{1u, 2u}));
                    PPR_TEST_ASSERT(pass.historyStamp().m_presentation_serial == 2u and pass.historyStamp().m_reset);
                }

                bool reused = false;
                for (u32 slot = 0u; slot < kFrameRingSlots and not reused; ++slot) {
                    const auto next = draw_scene();
                    reused = next.m_depth->getTexture() == first.m_depth->getTexture();
                    pass.discardUnsubmitted(next.m_serial);
                }

                PPR_TEST_ASSERT(reused);
            }

            PPR_TEST_ASSERT(not Log::flush(true));
            PPR_TEST_ASSERT(validation_diagnostics.load(std::memory_order_relaxed) == 0u);
        };

        // ------------------------------------------------------------------
        // reconstruction groups
        // ------------------------------------------------------------------

        const UnitTest cpu = UnitTest::Named("cpu") / [](UnitTest::IRun &run) -> void {
            run.recurse({
                presentation_extents_and_caller_suspension,
                two_resolution_projection_alignment,
                lattice_known_nodes_and_signed_floor_division,
                lattice_geometric_scan_brackets_unknown_nodes,
                lattice_diamond_interpolation_and_original_sample_bounds,
                lattice_stationary_positions_do_not_drift,
                motion_weight_curve,
                history_footprint_and_poison_padding_excluded,
                history_requires_every_nonzero_weight_texel_inside_r,
                guarded_lattice_contains_every_reference,
            });
        };

        const UnitTest gpu = UnitTest::Named("gpu") / [](UnitTest::IRun &run) -> void {
            run.recurse({
                gpu_motion_attachment_retains_native_samples,
                gpu_exact_extents_projection_and_caller_suspension,
                gpu_probe_samples_match_cpu_pattern,
                gpu_lattice_matches_independent_oracle_all_phases,
                gpu_rendered_guard_contributes_on_all_sides,
                gpu_constant_color_every_phase,
                gpu_explicit_motion_reprojects_at_fixed_camera,
                gpu_motion_baseline_mismatch_uses_current_surface,
                gpu_motion_fresh_then_reused_and_revealed,
                gpu_motion_coverage_selects_current_visibility,
                gpu_motion_mixed_reveal_and_ineligible_actor,
                gpu_motion_full_overlay_supersedes_every_prior_sample,
                gpu_motion_drops_interfacial_history_when_only_one_material_remains,
                gpu_particle_motion_matches_accepted_rows,
                gpu_particle_motion_snapshot_follows_resolve_fence,
                gpu_temporal_motion_and_offscreen_history,
                gpu_padding_history_is_never_read,
                gpu_history_reset_and_preserve_matrix,
                gpu_uncommitted_attempt_does_not_advance_history,
                gpu_unaccepted_extent_change_preserves_committed_history,
                gpu_busy_extent_change_preserves_committed_history,
                gpu_resource_reuse_waits_for_reader_fence,
                gpu_perspective_front_backdrop_and_wall_at_zoom_limits,
                gpu_sloped_wall_uses_foremost_sample_hit,
                gpu_slab_apron_blends_live_scene_and_writes_depth,
                gpu_stationary_covered_history_samples_the_output_centre,
                gpu_stationary_history_reads_only_the_same_texel,
                gpu_opaque_snapshot_copies_depth_at_both_sample_counts,
                gpu_scene_without_particle_surface_fits_at_device_limit,
                gpu_frozen_liquid_keeps_scene_history_eligibility,
                gpu_live_particle_motion_tracks_fixed_camera,
                gpu_frozen_live_liquid_blends_across_phases,
                gpu_particle_motion_respects_msaa_composition,
                gpu_particle_spline_crops_odd_p3_without_stretching,
                gpu_mixed_depth_silhouette_accepts_and_blends_history,
                gpu_dynamic_tap_rejects_but_mixed_clear_tap_preserves_history,
                gpu_history_depth_does_not_gate_a_contributing_tap,
                gpu_static_content_under_rejected_history_varies_by_phase,
                gpu_static_silhouette_production_history_convergence,
                gpu_only_coverage_revision_resets_after_content_changes,
                gpu_history_writers_follow_scene_acceptance_order,
                gpu_declined_history_writer_cannot_resume,
                gpu_masked_actor_samples_write_no_history_eligibility,
                gpu_actor_motion_controls_history_eligibility,
                gpu_glass_tank_keeps_scene_attachments_owned_by_delayed_resolve,
            });
        };
    } // namespace Reconstruction
} // namespace pP::tests::detail

namespace pP::tests {
    // ------------------------------------------------------------------
    // reconstruction suite
    // ------------------------------------------------------------------

    const UnitTest reconstruction_contracts = UnitTest::Named("reconstruction") / [](UnitTest::IRun &_) -> void {
        _.recurse({
            detail::Reconstruction::cpu,
            detail::Reconstruction::gpu,
        });
    };

    const UnitTest &reconstructionTests() noexcept {
        return reconstruction_contracts;
    }
} // namespace pP::tests
