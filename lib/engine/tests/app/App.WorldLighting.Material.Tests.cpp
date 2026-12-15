module;
#include "pP/Macros.h"
#include "pP/UnitTest.h"
// Internal engine header, not installed: the exact binary16 codec the
// presentation row's motion pair shares with the resolved-cell codecs.
#include "../../app/renderer/App.Renderer.Binary16.h"
#include <slang.h>

module engine.tests.app;

import std;
import engine.core;
import engine.app;
import engine.image;
import engine.math;
import engine.rhi;
import engine.shader;
import engine.matter;

#include "pP/TestImageMipFixture.h"

#include "../DisplayCH.TestSupport.h"

namespace pP::tests::detail::WorldLightingMaterial {
    // ------------------------------------------------------------------
    // fixture values
    // ------------------------------------------------------------------

    inline constexpr u32 kWidth = 64u;
    inline constexpr u32 kHeight = 128u;
    inline constexpr u32 kSampleCount = 1024u;
    inline constexpr double kPi = 3.14159265358979323846;
    inline constexpr double kInvSqrtPi = 0.56418958354775628694;
    inline constexpr double kInvSqrtTwoPi = 0.39894228040143267794;

    static_assert(lighting::kBrdfLutWidth == kWidth);
    static_assert(lighting::kBrdfLutHeight == kHeight);
    static_assert(lighting::kBrdfLutBytes == 32768u);
    static_assert(lighting::kBrdfLutSampleCount == kSampleCount);
    static_assert(WorldLightingPass::kWorldEdge == 1024u);

    [[nodiscard]] float halfToFloat(const u16 bits) noexcept {
        const u32 sign = (bits & 0x8000u) != 0u ? 0x8000'0000u : 0u;
        const u32 exponent = (bits >> 10u) & 0x1fu;
        const u32 mantissa = bits & 0x3ffu;
        if (exponent == 0u) {
            if (mantissa == 0u)
                return std::bit_cast<float>(sign);
            u32 shifted = mantissa;
            u32 shift = 0u;
            while ((shifted & 0x400u) == 0u) {
                shifted <<= 1u;
                ++shift;
            }
            return std::bit_cast<float>(sign | ((113u - shift) << 23u) | ((shifted & 0x3ffu) << 13u));
        }
        if (exponent == 31u)
            return std::bit_cast<float>(sign | 0x7f80'0000u | (mantissa << 13u));
        return std::bit_cast<float>(sign | ((exponent + 112u) << 23u) | (mantissa << 13u));
    }

    struct Double3 {
        double x{}, y{}, z{};
    };

    struct Double2 {
        double x{}, y{};
    };

    // ------------------------------------------------------------------
    // particle orientation target/slew mirror
    // ------------------------------------------------------------------
    // The prepare shader owns this arithmetic. These mirrors restate the
    // design's stated target and slew so the encoded limits are checked without a
    // device readback; they are independent of the production code and must be
    // kept formula-for-formula with grid_particle_prepare.slang
    // (updateOrientationRow and its helpers).

    inline constexpr u32 kOrientationAngleCount = 65536u;
    inline constexpr int kOrientationAngleSlewCodes = 2048;
    inline constexpr int kOrientationAmplitudeSlewUnits = 32;
    inline constexpr double kOrientationDegreesPerCode = 180.0 / 65536.0;

    [[nodiscard]] Double2 doubledAxis(const Double2 unit) noexcept {
        return {unit.x * unit.x - unit.y * unit.y, 2.0 * unit.x * unit.y};
    }

    struct OrientationTarget {
        bool m_has_axis{};
        Double2 m_axis{};
        double m_bias{};
        double m_stretch{};
    };

    // q = f D(n) + (1-f) a D(t), W = f + (1-f) a, h = |q| / max(W, 1e-8).
    // A vanishing q retains no axis and targets zero bias and stretch.
    [[nodiscard]] OrientationTarget orientationTarget(
        const double flow_confidence, const Double2 motion_axis, const double tangent_confidence,
        const Double2 tangent_axis) noexcept {
        const Double2 motion_doubled = doubledAxis(motion_axis);
        const Double2 tangent_doubled = doubledAxis(tangent_axis);
        const double qx = flow_confidence * motion_doubled.x +
                          (1.0 - flow_confidence) * tangent_confidence * tangent_doubled.x;
        const double qy = flow_confidence * motion_doubled.y +
                          (1.0 - flow_confidence) * tangent_confidence * tangent_doubled.y;
        const double total = flow_confidence + (1.0 - flow_confidence) * tangent_confidence;
        const double magnitude = std::sqrt(qx * qx + qy * qy);
        if (!(magnitude > 1.0e-8))
            return {};

        const double shared = std::clamp(magnitude / std::max(total, 1.0e-8), 0.0, 1.0);
        return {true, {qx / magnitude, qy / magnitude}, tangent_confidence * shared, flow_confidence * shared};
    }

    // Unoriented half-angle of q, modulo pi, rounded to nearest angle16 code.
    [[nodiscard]] u32 orientationAngleCodes(const Double2 axis) noexcept {
        double angle = 0.5 * std::atan2(axis.y, axis.x);
        if (angle < 0.0)
            angle += kPi;
        return static_cast<u32>(std::floor(angle / kPi * static_cast<double>(kOrientationAngleCount) + 0.5)) &
               (kOrientationAngleCount - 1u);
    }

    [[nodiscard]] u32 orientationAmplitudeUnits(const double value) noexcept {
        return static_cast<u32>(std::floor(std::clamp(value, 0.0, 1.0) * 255.0 + 0.5));
    }

    struct OrientationState {
        u32 m_angle{};
        u32 m_bias{};
        u32 m_stretch{};
        bool m_initialized{};
    };

    // New identity: target angle (zero if none) and B = S = 0, then ramp.
    // Otherwise the canonical angle takes the shortest signed modulo-65536 delta
    // (positive at the exact 32768 tie), clamped to +-2048 codes, and each
    // amplitude takes at most +-32 units.
    [[nodiscard]] OrientationState slewOrientation(
        OrientationState previous, const bool has_axis, const u32 target_angle, const u32 bias_stop,
        const u32 stretch_stop) noexcept {
        if (!previous.m_initialized) {
            previous.m_angle = has_axis ? target_angle : 0u;
            previous.m_bias = 0u;
            previous.m_stretch = 0u;
            previous.m_initialized = true;
        }

        const i32 angle_stop = static_cast<i32>(has_axis ? target_angle : previous.m_angle);
        i32 delta = angle_stop - static_cast<i32>(previous.m_angle);
        constexpr i32 count = static_cast<i32>(kOrientationAngleCount);
        delta = ((delta % count) + count) % count;
        if (delta > 32768)
            delta -= count;

        delta = std::clamp(delta, -kOrientationAngleSlewCodes, kOrientationAngleSlewCodes);
        previous.m_angle = static_cast<u32>((static_cast<i32>(previous.m_angle) + delta) & 0xffff);
        const auto step = [](const u32 from, const u32 to) noexcept {
            const i32 value = std::clamp(
                static_cast<i32>(to) - static_cast<i32>(from), -kOrientationAmplitudeSlewUnits,
                kOrientationAmplitudeSlewUnits);
            return static_cast<u32>(std::clamp(static_cast<i32>(from) + value, 0, 255));
        };
        previous.m_bias = step(previous.m_bias, has_axis ? bias_stop : 0u);
        previous.m_stretch = step(previous.m_stretch, has_axis ? stretch_stop : 0u);
        return previous;
    }

    // Decoded unit axis for one canonical angle16, exactly as the draw decodes it:
    // the vertex stage evaluates the trig pair in binary32. No half pair is stored.
    [[nodiscard]] Double2 decodedAxis(const u32 angle_codes) noexcept {
        const float radians = static_cast<float>(
            static_cast<double>(angle_codes) * kPi / static_cast<double>(kOrientationAngleCount));
        return {static_cast<double>(std::cos(radians)), static_cast<double>(std::sin(radians))};
    }

    // Angle between two unoriented axes, in degrees, in [0, 90].
    [[nodiscard]] double axisDegrees(const Double2 a, const Double2 b) noexcept {
        double difference = std::atan2(a.y, a.x) - std::atan2(b.y, b.x);
        difference = std::fmod(difference, kPi);
        if (difference > kPi / 2.0)
            difference -= kPi;
        if (difference < -kPi / 2.0)
            difference += kPi;
        return std::abs(difference) * 180.0 / kPi;
    }

    [[nodiscard]] Double3 normalized(const Double3 value, const Double3 fallback) noexcept {
        const double squared = value.x * value.x + value.y * value.y + value.z * value.z;
        if (!(squared > 1.0e-12))
            return fallback;
        const double inverse = 1.0 / std::sqrt(squared);
        return {value.x * inverse, value.y * inverse, value.z * inverse};
    }

    [[nodiscard]] double radicalInverse(u32 bits) noexcept {
        bits = (bits << 16u) | (bits >> 16u);
        bits = ((bits & 0x5555'5555u) << 1u) | ((bits & 0xAAAA'AAAAu) >> 1u);
        bits = ((bits & 0x3333'3333u) << 2u) | ((bits & 0xCCCC'CCCCu) >> 2u);
        bits = ((bits & 0x0F0F'0F0Fu) << 4u) | ((bits & 0xF0F0'F0F0u) >> 4u);
        bits = ((bits & 0x00FF'00FFu) << 8u) | ((bits & 0xFF00'FF00u) >> 8u);
        return static_cast<double>(bits) * 2.3283064365386963e-10;
    }

    [[nodiscard]] Double2 hammersley(const u32 index) noexcept {
        return {std::fmod(static_cast<double>(index) * 0.6180339887, 1.0), radicalInverse(index)};
    }

    [[nodiscard]] Double3 vndfSample(const Double2 xi, const double alpha, const Double3 view) noexcept {
        Double3 stretched = normalized({alpha * view.x, alpha * view.y, view.z}, {0.0, 0.0, 1.0});
        Double3 tangent{};
        if (stretched.z < 0.999) {
            const Double3 cross{stretched.y, -stretched.x, 0.0};
            tangent = normalized(cross, {1.0, 0.0, 0.0});
        } else {
            tangent = {1.0, 0.0, 0.0};
        }
        const Double3 bitangent{
            tangent.y * stretched.z - tangent.z * stretched.y, tangent.z * stretched.x - tangent.x * stretched.z,
            tangent.x * stretched.y - tangent.y * stretched.x};

        const double radius = std::sqrt((std::max) (xi.x, 0.0));
        const double phi = 2.0 * kPi * xi.y;
        const double t1 = radius * std::cos(phi);
        double t2 = radius * std::sin(phi);
        const double projected = 0.5 * (1.0 + stretched.z);
        t2 = (1.0 - projected) * std::sqrt((std::max) (1.0 - t1 * t1, 0.0)) + projected * t2;
        const double remaining = std::sqrt((std::max) (0.0, 1.0 - t1 * t1 - t2 * t2));
        const Double3 hemisphere{
            t1 * tangent.x + t2 * bitangent.x + remaining * stretched.x,
            t1 * tangent.y + t2 * bitangent.y + remaining * stretched.y,
            t1 * tangent.z + t2 * bitangent.z + remaining * stretched.z};
        return normalized(
            {alpha * hemisphere.x, alpha * hemisphere.y, (std::max) (0.0, hemisphere.z)}, {0.0, 0.0, 1.0});
    }

    // Independent binary64 integration of the reference isotropic VNDF/Smith
    // pair. No production helper participates in this oracle.
    [[nodiscard]] Double2 integrateBrdf(const double n_dot_v, const double roughness) noexcept {
        const double bounded_nv = (std::max) (n_dot_v, 1.0e-5);
        const double alpha = (std::max) (roughness, 0.001);
        const Double3 view{std::sqrt((std::max) (1.0 - bounded_nv * bounded_nv, 0.0)), 0.0, bounded_nv};

        double weighted = 0.0;
        double unweighted = 0.0;
        for (u32 index = 0u; index < kSampleCount; ++index) {
            const Double3 half_vector = vndfSample(hammersley(index), alpha, view);
            const double v_dot_h = (std::min) (1.0,
                (std::max) (0.0, view.x * half_vector.x + view.y * half_vector.y + view.z * half_vector.z));
            const Double3 light = normalized(
                {2.0 * v_dot_h * half_vector.x - view.x, 2.0 * v_dot_h * half_vector.y - view.y,
                    2.0 * v_dot_h * half_vector.z - view.z},
                half_vector);
            const double n_dot_l = light.z;
            if (!(n_dot_l > 0.0))
                continue;

            const double lambda_v = n_dot_l * std::sqrt(
                                                  alpha * alpha * view.x * view.x +
                                                  alpha * alpha * view.y * view.y +
                                                  bounded_nv * bounded_nv);
            const double lambda_l = bounded_nv * std::sqrt(
                                                     alpha * alpha * light.x * light.x +
                                                     alpha * alpha * light.y * light.y +
                                                     n_dot_l * n_dot_l);
            const double denominator = lambda_v + lambda_l;
            const double visibility = denominator > 1.0e-8 ? 0.5 / denominator : 0.0;
            const double g1_stretch = std::sqrt(
                alpha * alpha * view.x * view.x + alpha * alpha * view.y * view.y + bounded_nv * bounded_nv);
            const double g1_denominator = bounded_nv + g1_stretch;
            const double g1 = g1_denominator > 1.0e-8 ? 2.0 * bounded_nv / g1_denominator : 0.0;
            const double weight = g1 > 0.0 ? 4.0 * n_dot_l * visibility * bounded_nv / g1 : 0.0;
            const double fresnel = std::pow(1.0 - v_dot_h, 5.0);
            weighted += fresnel * weight;
            unweighted += weight;
        }

        const double inverse = 1.0 / static_cast<double>(kSampleCount);
        return {weighted * inverse, unweighted * inverse};
    }

    // ------------------------------------------------------------------
    // device fixture
    // ------------------------------------------------------------------
    // Independent CPU evaluation of the approved circular filters and visible
    // response, used only by the end-to-end frame-path assertions.
    [[nodiscard]] Double3 diffuseCpu(const lighting::CH &ch, const Double3 normal) noexcept {
        const Double3 mean{
            static_cast<double>(ch.m_coefficients[0].x) * kInvSqrtTwoPi,
            static_cast<double>(ch.m_coefficients[0].y) * kInvSqrtTwoPi,
            static_cast<double>(ch.m_coefficients[0].z) * kInvSqrtTwoPi};
        const double length_xy = std::sqrt(normal.x * normal.x + normal.y * normal.y);
        if (length_xy == 0.0) {
            return {kPi * mean.x, kPi * mean.y, kPi * mean.z};
        }

        const double theta = std::atan2(normal.y, normal.x);
        Double3 sum{};
        for (u32 order = 1u; order <= 4u; ++order) {
            const auto &cosine = ch.m_coefficients[2u * order - 1u];
            const auto &sine = ch.m_coefficients[2u * order];
            const double c = std::cos(static_cast<double>(order) * theta);
            const double s = std::sin(static_cast<double>(order) * theta);
            const double weight = 1.0 / (1.0 + static_cast<double>(order * order));
            sum.x += (static_cast<double>(cosine.x) * c + static_cast<double>(sine.x) * s) * kInvSqrtPi * weight;
            sum.y += (static_cast<double>(cosine.y) * c + static_cast<double>(sine.y) * s) * kInvSqrtPi * weight;
            sum.z += (static_cast<double>(cosine.z) * c + static_cast<double>(sine.z) * s) * kInvSqrtPi * weight;
        }

        return {
            kPi * (std::max) (0.0, mean.x + length_xy * sum.x), kPi * (std::max) (0.0, mean.y + length_xy * sum.y),
            kPi * (std::max) (0.0, mean.z + length_xy * sum.z)};
    }

    [[nodiscard]] Double3 specularCpu(
        const lighting::CH &ch, const Double3 reflection, const double roughness) noexcept {
        const Double3 mean{
            static_cast<double>(ch.m_coefficients[0].x) * kInvSqrtTwoPi,
            static_cast<double>(ch.m_coefficients[0].y) * kInvSqrtTwoPi,
            static_cast<double>(ch.m_coefficients[0].z) * kInvSqrtTwoPi};
        const double length_xy = std::sqrt(reflection.x * reflection.x + reflection.y * reflection.y);
        if (length_xy == 0.0)
            return mean;

        const double theta = std::atan2(reflection.y, reflection.x);
        Double3 sum{};
        for (u32 order = 1u; order <= 4u; ++order) {
            const auto &cosine = ch.m_coefficients[2u * order - 1u];
            const auto &sine = ch.m_coefficients[2u * order];
            const double c = std::cos(static_cast<double>(order) * theta);
            const double s = std::sin(static_cast<double>(order) * theta);
            const double weight = std::pow(length_xy, static_cast<double>(order)) *
                                  std::exp(-5.0 * static_cast<double>(order * order) * roughness * roughness);
            sum.x += (static_cast<double>(cosine.x) * c + static_cast<double>(sine.x) * s) * kInvSqrtPi * weight;
            sum.y += (static_cast<double>(cosine.y) * c + static_cast<double>(sine.y) * s) * kInvSqrtPi * weight;
            sum.z += (static_cast<double>(cosine.z) * c + static_cast<double>(sine.z) * s) * kInvSqrtPi * weight;
        }

        return {(std::max) (0.0, mean.x + sum.x), (std::max) (0.0, mean.y + sum.y), (std::max) (0.0, mean.z + sum.z)};
    }

    struct Fixture {
        safe_ptr<IShaderService> m_shaders{IShaderService::get()};
        safe_ptr<IRhiService> m_rhi{IRhiService::get()};
        rhi::ComPtr<rhi::ICommandQueue> m_queue{};

        void initialize() {
            PPR_TEST_ASSERT(not m_shaders->initialize());
#ifdef _WIN32
            constexpr auto backend = rhi::DeviceType::D3D12;
#else
            constexpr auto backend = rhi::DeviceType::Vulkan;
#endif
            PPR_TEST_ASSERT(not m_rhi->initialize(backend, *m_shaders));
            PPR_TEST_ASSERT(m_rhi->getDevice().getDeviceType() == backend);
            PPR_TEST_ASSERT(
                not make_error_code(m_rhi->getDevice().getQueue(rhi::QueueType::Graphics, m_queue.writeRef())));
        }

        void shutdown() {
            m_queue.setNull();
            PPR_TEST_ASSERT(not m_rhi->shutdown());
            PPR_TEST_ASSERT(not m_shaders->shutdown());
        }

        [[nodiscard]] rhi::IDevice &device() const {
            return m_rhi->getDevice();
        }

        [[nodiscard]] rhi::ComPtr<rhi::IShaderProgram> makeProgram(
            const std::filesystem::path &path, const char *const entry) {
            shader::SharedModule module{};
            PPR_TEST_ASSERT(
                not m_shaders->loadModuleFromFile(path, "world_lighting_material_probe", module.writeRef()));
            shader::ComPtr<slang::IEntryPoint> point{};
            PPR_TEST_ASSERT(not make_error_code(module->findEntryPointByName(entry, point.writeRef())));
            slang::IComponentType *entries[]{point.get()};
            rhi::ShaderProgramDesc description{};
            description.linkingStyle = rhi::LinkingStyle::SingleProgram;
            description.slangGlobalScope = module.get();
            description.slangEntryPoints = entries;
            description.slangEntryPointCount = 1u;
            rhi::ComPtr<rhi::IShaderProgram> program{};
            shader::Diagnose diagnostics;
            PPR_TEST_ASSERT(not make_error_code(
                device().createShaderProgram(description, program.writeRef(), diagnostics.writeRef())));
            return program;
        }

        void submit(rhi::ICommandEncoder &encoder) {
            rhi::ComPtr<rhi::ICommandBuffer> commands{};
            PPR_TEST_ASSERT(not make_error_code(encoder.finish(commands.writeRef())));
            PPR_TEST_ASSERT(not make_error_code(m_queue->submit(commands)));
            PPR_TEST_ASSERT(not make_error_code(m_queue->waitOnHost()));
        }
    };

    [[nodiscard]] rhi::ComPtr<rhi::IBuffer> makeBuffer(
        rhi::IDevice &device, const u64 bytes, const u32 stride, const void *const initial,
        const bool writable = false) {
        rhi::BufferDesc description{};
        description.size = std::max<u64>(bytes, stride);
        description.elementSize = stride;
        description.memoryType = rhi::MemoryType::DeviceLocal;
        u32 usage = static_cast<u32>(rhi::BufferUsage::ShaderResource) | static_cast<u32>(rhi::BufferUsage::CopySource);
        if (writable)
            usage |= static_cast<u32>(rhi::BufferUsage::UnorderedAccess);
        description.usage = static_cast<rhi::BufferUsage>(usage);
        description.defaultState = writable ? rhi::ResourceState::UnorderedAccess : rhi::ResourceState::ShaderResource;
        rhi::ComPtr<rhi::IBuffer> buffer{};
        PPR_TEST_ASSERT(not make_error_code(device.createBuffer(description, initial, buffer.writeRef())));
        return buffer;
    }

    [[nodiscard]] rhi::ComPtr<rhi::ITextureView> defaultView(const rhi::ComPtr<rhi::ITexture> &texture) {
        rhi::ComPtr<rhi::ITextureView> view{};
        PPR_TEST_ASSERT(not make_error_code(texture->getDefaultView(view.writeRef())));
        return view;
    }

    struct TextureReadback {
        Array<std::byte> m_bytes{};
        u64 m_row_pitch{};
    };

    [[nodiscard]] TextureReadback readTexture(rhi::IDevice &device, rhi::ITexture &texture, const u32 layer = 0u) {
        shader::ComPtr<ISlangBlob> blob{};
        rhi::SubresourceLayout layout{};
        PPR_TEST_ASSERT(not make_error_code(device.readTexture(&texture, layer, 0u, blob.writeRef(), &layout)));
        PPR_TEST_ASSERT(blob.get() != nullptr and blob->getBufferPointer() != nullptr);
        TextureReadback readback{};
        readback.m_row_pitch = layout.rowPitch;
        const auto *const source = static_cast<const std::byte *>(blob->getBufferPointer());
        readback.m_bytes.assign(source, source + blob->getBufferSize());
        return readback;
    }

    [[nodiscard]] std::array<float, 2u> lutTexel(const TextureReadback &readback, const u32 x, const u32 y) {
        const auto *const words = reinterpret_cast<const u16 *>(
            readback.m_bytes.data() + static_cast<std::size_t>(y) * readback.m_row_pitch + x * 4u);
        return {halfToFloat(words[0]), halfToFloat(words[1])};
    }

    [[nodiscard]] std::array<double, 2u> sampleLutCpu(
        const TextureReadback &readback, const double n_dot_v, const double roughness) {
        const double x = std::clamp(n_dot_v, 0.0, 1.0) * static_cast<double>(kWidth) - 0.5;
        const double y = std::clamp(roughness, 0.0, 1.0) * static_cast<double>(kHeight) - 0.5;
        const int x0 = static_cast<int>(std::floor(x));
        const int y0 = static_cast<int>(std::floor(y));
        const double fx = x - std::floor(x);
        const double fy = y - std::floor(y);
        const auto at = [&](const int ix, const int iy) {
            const u32 cx = static_cast<u32>(std::clamp(ix, 0, static_cast<int>(kWidth) - 1));
            const u32 cy = static_cast<u32>(std::clamp(iy, 0, static_cast<int>(kHeight) - 1));
            const auto value = lutTexel(readback, cx, cy);
            return std::array<double, 2u>{static_cast<double>(value[0]), static_cast<double>(value[1])};
        };

        const auto a = at(x0, y0);
        const auto b = at(x0 + 1, y0);
        const auto c = at(x0, y0 + 1);
        const auto d = at(x0 + 1, y0 + 1);
        return {
            (a[0] * (1.0 - fx) + b[0] * fx) * (1.0 - fy) + (c[0] * (1.0 - fx) + d[0] * fx) * fy,
            (a[1] * (1.0 - fx) + b[1] * fx) * (1.0 - fy) + (c[1] * (1.0 - fx) + d[1] * fx) * fy};
    }

    // ------------------------------------------------------------------
    // probe execution
    // ------------------------------------------------------------------

    struct ProbeCase {
        float4 m_base{};
        float4 m_parameters{}; // metallic, roughness, eta
        float4 m_direction{}; // normal or reflection
        float4 m_view{};
        float4 m_environment{};
        float4 m_authored{};
        float4 m_thermal{};
        float4 m_lookup{}; // NoV, roughness or fine position
        lighting::CH m_ch{};
    };

    struct ResolvedProbeInput {
        rhi::IBuffer *m_resolved{};
    };

    [[nodiscard]] std::vector<float4> runProbe(
        Fixture &fixture, const char *const entry, const std::span<const ProbeCase> cases,
        rhi::ITextureView *const brdf_view = nullptr, const DisplayCHTest::Field *const fine_ch_override = nullptr,
        std::vector<float4> *const detail_out = nullptr, const ResolvedProbeInput *const resolved_input = nullptr,
        rhi::IBuffer *const exclusion = nullptr) {
        auto &device = fixture.device();
        rhi::ITextureView *table_view = brdf_view;
        Array<float4> fields(cases.size() * 8u);
        Array<lighting::PackedCH> packed(cases.size());
        for (u32 index = 0u; index < cases.size(); ++index) {
            const auto &item = cases[index];
            fields[index * 8u + 0u] = item.m_base;
            fields[index * 8u + 1u] = item.m_parameters;
            fields[index * 8u + 2u] = item.m_direction;
            fields[index * 8u + 3u] = item.m_view;
            fields[index * 8u + 4u] = item.m_environment;
            fields[index * 8u + 5u] = item.m_authored;
            fields[index * 8u + 6u] = item.m_thermal;
            fields[index * 8u + 7u] = item.m_lookup;
            const auto encoded = lighting::packCH(item.m_ch);
            PPR_TEST_ASSERT(encoded.has_value());
            packed[index] = *encoded;
        }

        auto fields_buffer = makeBuffer(device, fields.size() * sizeof(float4), sizeof(float4), fields.data());
        rhi::ComPtr<rhi::IBuffer> ch_buffer = makeBuffer(
            device, packed.size() * sizeof(lighting::PackedCH), sizeof(lighting::PackedCH), packed.data());
        auto output = makeBuffer(device, cases.size() * sizeof(float4), sizeof(float4), nullptr, true);
        auto detail = makeBuffer(device, cases.size() * 8u * sizeof(float4), sizeof(float4), nullptr, true);

        // The module declares the fine-CH buffer and BRDF table for every entry.
        // Bind zero-value defaults when the caller does not supply a real table.
        rhi::ComPtr<rhi::ITexture> default_texture{};
        rhi::ComPtr<rhi::ITextureView> default_view{};
        if (brdf_view == nullptr) {
            const std::array<u16, 2u> zero_texel{};
            const rhi::SubresourceData initial{zero_texel.data(), 4u, 4u};
            rhi::TextureDesc texture_description{};
            texture_description.type = rhi::TextureType::Texture2D;
            texture_description.size = {.width = 1u, .height = 1u, .depth = 1u};
            texture_description.arrayLength = 1u;
            texture_description.mipCount = 1u;
            texture_description.format = rhi::Format::RG16Float;
            texture_description.memoryType = rhi::MemoryType::DeviceLocal;
            texture_description.usage = rhi::TextureUsage::ShaderResource;
            texture_description.defaultState = rhi::ResourceState::ShaderResource;
            PPR_TEST_ASSERT(
                not make_error_code(device.createTexture(texture_description, &initial, default_texture.writeRef())));
            default_view = defaultView(default_texture);
            table_view = default_view.get();
        }

        const auto path = std::filesystem::current_path() / "shaders" / "tests" / "world_lighting_material_probe.slang";
        auto program = fixture.makeProgram(path, entry);
        rhi::ComPtr<rhi::IComputePipeline> pipeline{};
        rhi::ComputePipelineDesc pipeline_description{};
        pipeline_description.program = program.get();
        PPR_TEST_ASSERT(not make_error_code(device.createComputePipeline(pipeline_description, pipeline.writeRef())));
        rhi::ComPtr<rhi::IShaderObject> root{};
        PPR_TEST_ASSERT(not make_error_code(device.createRootShaderObject(program, root.writeRef())));

        struct alignas(16) ProbeFrame {
            u32 m_count{};
            u32 m_reserved[3]{};
        };
        ProbeFrame frame{};
        frame.m_count = static_cast<u32>(cases.size());
        rhi::ShaderCursor cursor{root.get()};
        rhi::ShaderCursor constants{};
        PPR_TEST_ASSERT(not make_error_code(cursor["g_material_probe"].getDereferenced(constants)));
        PPR_TEST_ASSERT(not make_error_code(constants.setData(&frame, sizeof(frame))));
        PPR_TEST_ASSERT(not make_error_code(cursor["g_probe_fields"].setBinding(rhi::Binding(fields_buffer))));
        PPR_TEST_ASSERT(not make_error_code(cursor["g_probe_ch"].setBinding(rhi::Binding(ch_buffer))));
        PPR_TEST_ASSERT(not make_error_code(cursor["g_probe_output"].setBinding(rhi::Binding(output))));
        PPR_TEST_ASSERT(not make_error_code(cursor["g_probe_detail"].setBinding(rhi::Binding(detail))));
        if (cursor["g_fine_ch_dc"].isValid()) {
            const std::array<lighting::PackedCH, 1u> dark{};
            const auto fine_default = fine_ch_override ? DisplayCHTest::Field{}
                                                       : DisplayCHTest::upload(device, dark, 1u);
            const auto &fine = fine_ch_override ? *fine_ch_override : fine_default;
            PPR_TEST_ASSERT(not lighting::bindDisplayCH(cursor, fine.m_dc, fine.m_ac));
        }
        if (exclusion) {
            PPR_TEST_ASSERT(not make_error_code(cursor["g_hrc_probe_exclusion"].setBinding(rhi::Binding(exclusion))));
        }
        PPR_TEST_ASSERT(not make_error_code(cursor["g_probe_brdf"].setBinding(rhi::Binding(table_view))));
        rhi::SamplerDesc sampling{};
        sampling.minFilter = rhi::TextureFilteringMode::Linear;
        sampling.magFilter = rhi::TextureFilteringMode::Linear;
        sampling.mipFilter = rhi::TextureFilteringMode::Linear;
        sampling.addressU = rhi::TextureAddressingMode::ClampToEdge;
        sampling.addressV = rhi::TextureAddressingMode::ClampToEdge;
        sampling.addressW = rhi::TextureAddressingMode::ClampToEdge;
        rhi::ComPtr<rhi::ISampler> sampler{};
        PPR_TEST_ASSERT(not make_error_code(device.createSampler(sampling, sampler.writeRef())));
        PPR_TEST_ASSERT(not make_error_code(cursor["g_probe_brdf_sampler"].setBinding(rhi::Binding(sampler))));
        if (const auto dispersion_sampler = cursor["g_dispersion_sampler"]; dispersion_sampler.isValid()) {
            rhi::DescriptorHandle handle{};
            PPR_TEST_ASSERT(not make_error_code(sampler->getDescriptorHandle(&handle)));
            PPR_TEST_ASSERT(not make_error_code(dispersion_sampler.setDescriptorHandle(handle)));
            PPR_TEST_ASSERT(not make_error_code(cursor["g_probe_backdrop"].setBinding(rhi::Binding(table_view))));
        }

        if (cursor["g_brdf_sampler"].isValid()) {
            PPR_TEST_ASSERT(not make_error_code(cursor["g_brdf_sampler"].setBinding(rhi::Binding(sampler))));
        }

        if (resolved_input) {
            PPR_TEST_ASSERT(
                not make_error_code(cursor["g_resolved_cells"].setBinding(rhi::Binding(resolved_input->m_resolved))));
        }

        rhi::ComPtr<rhi::ICommandEncoder> encoder{};
        PPR_TEST_ASSERT(not make_error_code(fixture.m_queue->createCommandEncoder(encoder.writeRef())));
        encoder->setBufferState(output, rhi::ResourceState::UnorderedAccess);
        {
            auto *const pass = encoder->beginComputePass();
            PPR_TEST_ASSERT(pass != nullptr);
            PPR_DEFER {
                pass->end();
            };
            pass->bindPipeline(pipeline, root);
            pass->dispatchCompute((static_cast<u32>(cases.size()) + 63u) / 64u, 1u, 1u);
        }
        encoder->setBufferState(output, rhi::ResourceState::CopySource);
        encoder->setBufferState(detail, rhi::ResourceState::CopySource);
        fixture.submit(*encoder);

        std::vector<float4> result(cases.size());
        PPR_TEST_ASSERT(
            not make_error_code(device.readBuffer(output, 0u, result.size() * sizeof(float4), result.data())));
        if (detail_out != nullptr) {
            detail_out->resize(cases.size() * 8u);
            PPR_TEST_ASSERT(not make_error_code(
                device.readBuffer(detail, 0u, detail_out->size() * sizeof(float4), detail_out->data())));
        }

        return result;
    }

    [[nodiscard]] lighting::CH uniformCH(const float3 radiance) noexcept {
        lighting::CH ch{};
        ch.m_coefficients[0] = radiance / static_cast<float>(kInvSqrtTwoPi);
        return ch;
    }

    [[nodiscard]] lighting::CH directionalCH(const float3 mean, const float3 cosine) noexcept {
        lighting::CH ch{};
        ch.m_coefficients[0] = mean / static_cast<float>(kInvSqrtTwoPi);
        ch.m_coefficients[1] = cosine / static_cast<float>(kInvSqrtPi);
        return ch;
    }

    [[nodiscard]] bool close3(const float3 actual, const float3 expected, const float tolerance) noexcept {
        return std::abs(actual.x - expected.x) <= tolerance and
               std::abs(actual.y - expected.y) <= tolerance and
               std::abs(actual.z - expected.z) <= tolerance;
    }

    // ------------------------------------------------------------------
    // published display-field reconstruction reference
    // ------------------------------------------------------------------
    // Independent binary64 cubic B-spline reference over the uploaded probe
    // records. The four weights are recomputed here from the polynomial form and
    // only the published decode comes from the production host mirror, so a
    // reader that changes its footprint, clamps before weighting or reorders the
    // taps disagrees with this oracle.
    [[nodiscard]] std::array<double, 4u> splineWeights(const double t) noexcept {
        const double t2 = t * t;
        const double t3 = t2 * t;
        return {
            (1.0 - t) * (1.0 - t) * (1.0 - t) / 6.0, (4.0 - 6.0 * t2 + 3.0 * t3) / 6.0,
            (1.0 + 3.0 * t + 3.0 * t2 - 3.0 * t3) / 6.0, t3 / 6.0};
    }

    // The reference is exact in binary64. A reader that accumulates the decoded
    // taps in FP32 lands within a few ulp of it, so this is a kernel check and not
    // a tolerance search.
    inline constexpr float kReconstructionTolerance = 1e-4f;
    // The grouped background reader evaluates each spline pair through the hardware
    // bilinear sampler. That sampler's sub-texel fraction is quantized (1/256 is the
    // common device precision), and one such step displaces the pair by at most
    // 1/512 of its span, so this bound scales the footprint span rather than
    // inventing an epsilon.
    inline constexpr float kHardwareFractionStep = 1.0f / 256.0f;
    // Filtering the binary16 display texture also carries about binary16 precision
    // in the filter output itself, which is a device property of the RGBA16F fetch
    // and not a kernel term.
    inline constexpr float kHardwareValuePrecision = 1e-3f;

    // Bound for a reconstruction that goes through the hardware bilinear sampler on
    // the binary16 display texture. `raw_span` is the footprint span of the raw C0
    // texels and `value` the expected result in display units.
    [[nodiscard]] float hardwareBound(const float raw_span, const float value) noexcept {
        return raw_span * static_cast<float>(kInvSqrtTwoPi) * kHardwareFractionStep +
               std::abs(value) * kHardwareValuePrecision +
               kReconstructionTolerance;
    }

    // Published AC shares one BF16 step per record, so an authored affine ramp is
    // only reproduced to that packed precision (about 0.4% of the record's
    // largest coefficient). A reconstruction that banded between knots would miss
    // this by orders of magnitude.
    inline constexpr float kPackedPrecision = 5e-3f;

    // Per-axis footprint of the reference kernel, mirroring the shader contract:
    // the base address is floor(p), the weights belong to base-1..base+2, and the
    // weights are formed before any address clamps.
    struct ReferenceFootprint {
        int m_base{};
        std::array<double, 4u> m_weights{};
    };

    [[nodiscard]] ReferenceFootprint referenceFootprint(const float axis_position) noexcept {
        const double probe = static_cast<double>(axis_position) * 0.5 - 0.5;
        const double base = std::floor(probe);
        return {static_cast<int>(base), splineWeights(probe - base)};
    }

    struct DisplayProbeGrid {
        u32 m_width{};
        u32 m_height{};
        std::vector<lighting::CH> m_probes{};
    };

    [[nodiscard]] DisplayProbeGrid decodeDisplayProbes(
        const std::span<const lighting::PackedCH> records, const u32 width = lighting::kFineCHEdge) {
        PPR_TEST_ASSERT(not records.empty() and width != 0u);

        DisplayProbeGrid grid{};
        grid.m_width = width;
        grid.m_height = static_cast<u32>((records.size() + width - 1u) / width);
        grid.m_probes.resize(records.size());
        for (std::size_t index = 0u; index < records.size(); ++index) {
            const auto packed = lighting::packDisplayCH(lighting::unpackCH(records[index]));
            PPR_TEST_ASSERT(packed.has_value());
            grid.m_probes[index] = lighting::unpackDisplayCH(packed->m_dc, packed->m_ac);
        }

        return grid;
    }

    // Reconstructed coefficient plus the per-channel range of the taps it used.
    // Duplicated edge addresses occur as separate taps, so their masses add up
    // instead of being renormalized.
    struct ReferenceProbeSample {
        Double3 m_value{};
        Double3 m_minimum{};
        Double3 m_maximum{};
    };

    [[nodiscard]] ReferenceProbeSample referenceProbeSample(
        const DisplayProbeGrid &grid, const u32 coefficient, const float2 world_cell_position) noexcept {
        const ReferenceFootprint x = referenceFootprint(world_cell_position.x);
        const ReferenceFootprint y = referenceFootprint(world_cell_position.y);

        ReferenceProbeSample sample{};
        sample.m_minimum = {
            std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(),
            std::numeric_limits<double>::infinity()};
        sample.m_maximum = {
            -std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(),
            -std::numeric_limits<double>::infinity()};
        for (u32 tap_y = 0u; tap_y < 4u; ++tap_y) {
            for (u32 tap_x = 0u; tap_x < 4u; ++tap_x) {
                const int address_x = std::clamp(
                    x.m_base - 1 + static_cast<int>(tap_x), 0, static_cast<int>(grid.m_width) - 1);
                const int address_y = std::clamp(
                    y.m_base - 1 + static_cast<int>(tap_y), 0, static_cast<int>(grid.m_height) - 1);
                const float3 tap =
                    grid.m_probes
                        [static_cast<std::size_t>(address_y) * grid.m_width + static_cast<std::size_t>(address_x)]
                            .m_coefficients[coefficient];
                const double weight = x.m_weights[tap_x] * y.m_weights[tap_y];

                sample.m_value.x += static_cast<double>(tap.x) * weight;
                sample.m_value.y += static_cast<double>(tap.y) * weight;
                sample.m_value.z += static_cast<double>(tap.z) * weight;
                sample.m_minimum = {
                    std::min(sample.m_minimum.x, static_cast<double>(tap.x)),
                    std::min(sample.m_minimum.y, static_cast<double>(tap.y)),
                    std::min(sample.m_minimum.z, static_cast<double>(tap.z))};
                sample.m_maximum = {
                    std::max(sample.m_maximum.x, static_cast<double>(tap.x)),
                    std::max(sample.m_maximum.y, static_cast<double>(tap.y)),
                    std::max(sample.m_maximum.z, static_cast<double>(tap.z))};
            }
        }

        return sample;
    }

    // Independent slab-only binary64 reference. Do not reuse the cubic oracle:
    // tile/preview and background consumers still require its wider footprint.
    [[nodiscard]] ReferenceProbeSample referenceSlabProbeCoefficient(
        const DisplayProbeGrid &grid, const u32 coefficient, const float2 world_cell_position) noexcept {
        if (coefficient >= 7u) {
            return {};
        }

        const double probe_x = static_cast<double>(world_cell_position.x) * 0.5 - 0.5;
        const double probe_y = static_cast<double>(world_cell_position.y) * 0.5 - 0.5;
        const double base_x = std::floor(probe_x);
        const double base_y = std::floor(probe_y);
        const double fraction_x = probe_x - base_x;
        const double fraction_y = probe_y - base_y;

        ReferenceProbeSample result{};
        result.m_minimum = {
            std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(),
            std::numeric_limits<double>::infinity()};
        result.m_maximum = {
            -std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(),
            -std::numeric_limits<double>::infinity()};
        for (int dy = 0; dy < 2; ++dy) {
            for (int dx = 0; dx < 2; ++dx) {
                const double weight = (dx == 0 ? 1.0 - fraction_x : fraction_x) *
                                      (dy == 0 ? 1.0 - fraction_y : fraction_y);
                const int address_x = std::clamp(static_cast<int>(base_x) + dx, 0, static_cast<int>(grid.m_width) - 1);
                const int address_y = std::clamp(static_cast<int>(base_y) + dy, 0, static_cast<int>(grid.m_height) - 1);
                const auto tap =
                    grid.m_probes
                        [static_cast<std::size_t>(address_y) * grid.m_width + static_cast<std::size_t>(address_x)]
                            .m_coefficients[coefficient];

                result.m_value.x += static_cast<double>(tap.x) * weight;
                result.m_value.y += static_cast<double>(tap.y) * weight;
                result.m_value.z += static_cast<double>(tap.z) * weight;
                result.m_minimum = {
                    std::min(result.m_minimum.x, static_cast<double>(tap.x)),
                    std::min(result.m_minimum.y, static_cast<double>(tap.y)),
                    std::min(result.m_minimum.z, static_cast<double>(tap.z))};
                result.m_maximum = {
                    std::max(result.m_maximum.x, static_cast<double>(tap.x)),
                    std::max(result.m_maximum.y, static_cast<double>(tap.y)),
                    std::max(result.m_maximum.z, static_cast<double>(tap.z))};
            }
        }

        return result;
    }

    // Both slab modes filter raw RGBA16F C0 in hardware. Allow half of a 1/256
    // fraction step per axis, bounded by the footprint's span, plus the existing
    // filter-value precision. Cubic pair masses sum to one.
    // Unlike hardwareBound, this is in coefficient units (no Y0 scaling).
    // AC still uses kReconstructionTolerance; absent slots 7/8 stay exactly zero.
    [[nodiscard]] Double3 slabDcHardwareTolerance(const ReferenceProbeSample &sample) noexcept {
        const auto bound = [](const double minimum, const double maximum, const double value) {
            return (maximum - minimum) * static_cast<double>(kHardwareFractionStep) +
                   std::abs(value) * static_cast<double>(kHardwareValuePrecision) +
                   static_cast<double>(kReconstructionTolerance);
        };

        return {
            bound(sample.m_minimum.x, sample.m_maximum.x, sample.m_value.x),
            bound(sample.m_minimum.y, sample.m_maximum.y, sample.m_value.y),
            bound(sample.m_minimum.z, sample.m_maximum.z, sample.m_value.z)};
    }

    // ------------------------------------------------------------------
    // real grid_tiles sample-rate boundary capture
    // ------------------------------------------------------------------

    struct SampleQuad {
        std::array<std::array<float, 4u>, 4u> m_rgba{};
    };

    [[nodiscard]] SampleQuad renderResolvedCells(
        UnitTest::IRun &_, Fixture &fixture, Renderer &renderer, GridPass &grid, const std::span<const u32> resolved,
        const std::span<const GridTerrainVisual> visuals, const float3 ambient_radiance = float3{0.0f, 0.0f, 0.0f}) {
        PPR_TEST_ASSERT(resolved.size() == static_cast<std::size_t>(WorldLightingPass::kCellCount));

        GridStagedFrame stage{};
        stage.m_cell_size_m = 1.0f;
        stage.m_world_edge = WorldLightingPass::kWorldEdge;
        stage.m_terrain_visuals.assign(visuals.begin(), visuals.end());
        stage.m_tiles.push_back(
            GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 0u});
        PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));

        auto &device = fixture.device();
        auto resolved_buffer = makeBuffer(device, resolved.size() * sizeof(u32), sizeof(u32), resolved.data());
        Array<lighting::PackedCH> zero_ch(lighting::kFineCHRecordCount);
        const auto uniform = lighting::packCH(uniformCH(ambient_radiance));
        PPR_TEST_ASSERT(uniform.has_value());
        for (auto &record: zero_ch) {
            record = *uniform;
        }
        PPR_TEST_ASSERT(not DisplayCHTest::set(grid, device, std::move(resolved_buffer), zero_ch));

        CameraModel model{};
        model.m_camera_mode = ECameraProjection::orthographic;
        model.m_origin = float3{-0.5f, 0.0f, -0.5f};
        model.m_ortho_scale = 1.0f;
        Camera camera{ECameraProjection::orthographic};
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, 4, 4}});
        const auto snapshot = camera.getSnapshot();
        const std::array<GridTileSubmission, 1u> planned_submissions{
            GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 0u}};
        const auto plan = GridPass::planTiles(snapshot, planned_submissions, 1.0f);
        PPR_TEST_ASSERT(plan.has_value());
        _.log(std::format("WORLD_LIGHTING_MATERIAL planned_tiles={}", plan->m_tiles.size()));
        PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot, true));

        rhi::TextureDesc target_description{};
        target_description.type = rhi::TextureType::Texture2DMS;
        target_description.size = {.width = 4u, .height = 4u, .depth = 1u};
        target_description.arrayLength = 1u;
        target_description.mipCount = 1u;
        target_description.sampleCount = 4u;
        target_description.sampleQuality = fixture.m_rhi->sceneMsaa4Capabilities().m_sample_quality;
        target_description.format = rhi::Format::RGBA16Float;
        target_description.memoryType = rhi::MemoryType::DeviceLocal;
        target_description.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::ShaderResource));
        target_description.defaultState = rhi::ResourceState::RenderTarget;
        rhi::ComPtr<rhi::ITexture> target{};
        PPR_TEST_ASSERT(not make_error_code(device.createTexture(target_description, nullptr, target.writeRef())));
        auto target_view = defaultView(target);

        const auto viewport = rhi::Viewport::fromSize(4.0f, 4.0f);
        const auto scissor = rhi::ScissorRect::fromSize(4u, 4u);
        const auto draw = [&](const DrawContext &context) -> std::error_code { return grid.render(context); };
        DrawSubmission submission{"grid material sample-rate", DrawCallback{draw}};
        submission.m_viewport = viewport;
        submission.m_scissor = scissor;
        PPR_TEST_ASSERT(not renderer.renderToTexture(*target, {submission}));
        grid.notifyFrameSubmitted(renderer.lastSubmittedFenceValue());
        PPR_TEST_ASSERT(not renderer.waitOnHost());

        // Dump all four samples from the real MSAA target.
        shader::SharedModule dump_module{};
        PPR_TEST_ASSERT(not fixture.m_shaders->loadModuleFromFile(
            std::filesystem::current_path() / "shaders" / "tests" / "world_lighting_backend.slang",
            "world_lighting_backend", dump_module.writeRef()));
        shader::ComPtr<slang::IEntryPoint> dump_entry{};
        PPR_TEST_ASSERT(not make_error_code(dump_module->findEntryPointByName("dumpSamples", dump_entry.writeRef())));
        slang::IComponentType *dump_entries[]{dump_entry.get()};
        rhi::ShaderProgramDesc dump_program_description{};
        dump_program_description.linkingStyle = rhi::LinkingStyle::SingleProgram;
        dump_program_description.slangGlobalScope = dump_module.get();
        dump_program_description.slangEntryPoints = dump_entries;
        dump_program_description.slangEntryPointCount = 1u;
        rhi::ComPtr<rhi::IShaderProgram> dump_program{};
        PPR_TEST_ASSERT(not make_error_code(
            device.createShaderProgram(dump_program_description, dump_program.writeRef(), nullptr)));
        rhi::ComPtr<rhi::IComputePipeline> dump_pipeline{};
        rhi::ComputePipelineDesc dump_pipeline_description{};
        dump_pipeline_description.program = dump_program.get();
        PPR_TEST_ASSERT(
            not make_error_code(device.createComputePipeline(dump_pipeline_description, dump_pipeline.writeRef())));

        rhi::TextureDesc dump_description = target_description;
        dump_description.type = rhi::TextureType::Texture2D;
        dump_description.size = {.width = 16u, .height = 4u, .depth = 1u};
        dump_description.sampleCount = 1u;
        dump_description.sampleQuality = 0u;
        dump_description.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::ShaderResource) |
            static_cast<u32>(rhi::TextureUsage::UnorderedAccess) |
            static_cast<u32>(rhi::TextureUsage::CopySource));
        dump_description.defaultState = rhi::ResourceState::UnorderedAccess;
        rhi::ComPtr<rhi::ITexture> dump_texture{};
        PPR_TEST_ASSERT(not make_error_code(device.createTexture(dump_description, nullptr, dump_texture.writeRef())));
        auto dump_view = defaultView(dump_texture);

        rhi::ComPtr<rhi::IShaderObject> dump_root{};
        PPR_TEST_ASSERT(not make_error_code(device.createRootShaderObject(dump_program, dump_root.writeRef())));
        struct DumpParameters {
            u32 m_extent[2]{};
            u32 m_reserved[6]{};
        } parameters{};
        parameters.m_extent[0] = 4u;
        parameters.m_extent[1] = 4u;
        rhi::ShaderCursor dump_cursor{dump_root.get()};
        rhi::ShaderCursor dump_constants{};
        PPR_TEST_ASSERT(not make_error_code(dump_cursor["g_probe"].getDereferenced(dump_constants)));
        PPR_TEST_ASSERT(not make_error_code(dump_constants.setData(&parameters, sizeof(parameters))));
        PPR_TEST_ASSERT(not make_error_code(dump_cursor["g_msaa_color"].setBinding(rhi::Binding(target_view))));
        PPR_TEST_ASSERT(not make_error_code(dump_cursor["g_sample_dump"].setBinding(rhi::Binding(dump_view))));

        rhi::ComPtr<rhi::ICommandEncoder> encoder{};
        PPR_TEST_ASSERT(not make_error_code(fixture.m_queue->createCommandEncoder(encoder.writeRef())));
        encoder->setTextureState(dump_texture, rhi::ResourceState::UnorderedAccess);
        {
            auto *const pass = encoder->beginComputePass();
            PPR_TEST_ASSERT(pass != nullptr);
            PPR_DEFER {
                pass->end();
            };
            pass->bindPipeline(dump_pipeline, dump_root);
            pass->dispatchCompute(1u, 1u, 1u);
        }
        encoder->setTextureState(dump_texture, rhi::ResourceState::CopySource);
        fixture.submit(*encoder);

        const auto readback = readTexture(device, *dump_texture);
        SampleQuad result{};
        for (u32 sample = 0u; sample < 4u; ++sample) {
            const auto *const words = reinterpret_cast<const u16 *>(
                readback.m_bytes.data() + static_cast<std::size_t>(1u) * readback.m_row_pitch + (4u + sample) * 8u);
            for (u32 channel = 0u; channel < 4u; ++channel) {
                result.m_rgba[sample][channel] = halfToFloat(words[channel]);
            }
        }

        return result;
    }

    // ------------------------------------------------------------------
    // categorical texture/normal probe
    // ------------------------------------------------------------------

    [[nodiscard]] image::ImageAsset makeConstantImage(const float4 rgba) {
        const auto byte = [](const float value) {
            return std::byte{static_cast<u8>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f))};
        };
        return makeConstantRgbaMipFixture(4u, 4u, {byte(rgba.x), byte(rgba.y), byte(rgba.z), byte(rgba.w)}, 3u);
    }

    [[nodiscard]] float2 patchTranslationCpu(const int2 vertex) noexcept {
        const uint2 bounded{static_cast<u32>(vertex.x) & 0xffffu, static_cast<u32>(vertex.y) & 0xffffu};
        u32 value = bounded.x * 0x9e3779b9u ^ bounded.y * 0x85ebca6bu;
        value ^= value >> 16u;
        value *= 0x7feb352du;
        value ^= value >> 15u;
        value *= 0x846ca68bu;
        value ^= value >> 16u;
        return float2{static_cast<float>(value & 0xffffu) / 65536.0f, static_cast<float>(value >> 16u) / 65536.0f};
    }

    struct CpuPatches {
        float2 m_uv0{}, m_uv1{}, m_uv2{};
        float3 m_weights{};
    };

    [[nodiscard]] CpuPatches texturePatchesCpu(const float2 uv) noexcept {
        const float2 half_lattice{uv.x * 0.5f - uv.y * 0.288675135f, uv.y * 0.577350269f};
        const float2 lattice{
            (half_lattice.x - std::floor(half_lattice.x / 32768.0f) * 32768.0f) * 2.0f,
            (half_lattice.y - std::floor(half_lattice.y / 32768.0f) * 32768.0f) * 2.0f};
        const int2 cell{static_cast<int>(std::floor(lattice.x)), static_cast<int>(std::floor(lattice.y))};
        const float2 fraction{lattice.x - std::floor(lattice.x), lattice.y - std::floor(lattice.y)};
        int2 vertices[3] = {int2{}, int2{}, int2{}};
        CpuPatches result{};
        if (fraction.x + fraction.y <= 1.0f) {
            vertices[0] = cell;
            vertices[1] = int2{cell.x + 1, cell.y};
            vertices[2] = int2{cell.x, cell.y + 1};
            result.m_weights = float3{1.0f - fraction.x - fraction.y, fraction.x, fraction.y};
        } else {
            vertices[0] = int2{cell.x + 1, cell.y + 1};
            vertices[1] = int2{cell.x, cell.y + 1};
            vertices[2] = int2{cell.x + 1, cell.y};
            result.m_weights = float3{fraction.x + fraction.y - 1.0f, 1.0f - fraction.x, 1.0f - fraction.y};
        }

        const float2 repeat_uv{uv.x - std::floor(uv.x), uv.y - std::floor(uv.y)};
        result.m_uv0 = repeat_uv + patchTranslationCpu(vertices[0]);
        result.m_uv1 = repeat_uv + patchTranslationCpu(vertices[1]);
        result.m_uv2 = repeat_uv + patchTranslationCpu(vertices[2]);
        return result;
    }

    struct CategoricalCase {
        float2 m_fine{};
        float2 m_gradient_x{};
        float2 m_gradient_y{};
        float m_period{1.0f};
        float m_cell_size{1.0f};
        u32 m_material{1u};
    };

    [[nodiscard]] std::vector<float4> runCategoricalProbe(
        Fixture &fixture, const std::span<const CategoricalCase> cases, rhi::IBuffer *const palette,
        rhi::IBuffer *const descriptors, const rhi::DescriptorHandle sampler_handle) {
        auto &device = fixture.device();
        Array<float4> fields(cases.size() * 8u);
        for (u32 index = 0u; index < cases.size(); ++index) {
            const auto &item = cases[index];
            fields[index * 8u + 0u] = float4{
                item.m_gradient_x.x, item.m_gradient_x.y, item.m_gradient_y.x, item.m_gradient_y.y};
            fields[index * 8u + 1u] = float4{item.m_period, item.m_cell_size, 0.0f, 0.0f};
            fields[index * 8u + 2u] = float4{item.m_fine.x, item.m_fine.y, 0.0f, 0.0f};
            fields[index * 8u + 3u] = float4{static_cast<float>(item.m_material), 0.0f, 0.0f, 0.0f};
        }

        auto fields_buffer = makeBuffer(device, fields.size() * sizeof(float4), sizeof(float4), fields.data());
        auto detail = makeBuffer(device, cases.size() * 8u * sizeof(float4), sizeof(float4), nullptr, true);
        auto program = fixture.makeProgram(
            std::filesystem::current_path() / "shaders" / "tests" / "world_lighting_material_probe.slang",
            "probeCategoricalBase");
        rhi::ComPtr<rhi::IComputePipeline> pipeline{};
        rhi::ComputePipelineDesc pipeline_description{};
        pipeline_description.program = program.get();
        PPR_TEST_ASSERT(not make_error_code(device.createComputePipeline(pipeline_description, pipeline.writeRef())));
        rhi::ComPtr<rhi::IShaderObject> root{};
        PPR_TEST_ASSERT(not make_error_code(device.createRootShaderObject(program, root.writeRef())));

        struct alignas(16) ProbeFrame {
            u32 m_count{};
            u32 m_reserved[3]{};
        } frame{};
        frame.m_count = static_cast<u32>(cases.size());
        rhi::ShaderCursor cursor{root.get()};
        rhi::ShaderCursor constants{};
        PPR_TEST_ASSERT(not make_error_code(cursor["g_material_probe"].getDereferenced(constants)));
        PPR_TEST_ASSERT(not make_error_code(constants.setData(&frame, sizeof(frame))));
        PPR_TEST_ASSERT(not make_error_code(cursor["g_probe_fields"].setBinding(rhi::Binding(fields_buffer))));
        PPR_TEST_ASSERT(not make_error_code(cursor["g_probe_detail"].setBinding(rhi::Binding(detail))));
        PPR_TEST_ASSERT(not make_error_code(cursor["g_terrain_visuals"].setBinding(rhi::Binding(palette))));
        PPR_TEST_ASSERT(not make_error_code(cursor["g_textures"].setBinding(rhi::Binding(descriptors))));
        PPR_TEST_ASSERT(not make_error_code(cursor["g_sampler"].setDescriptorHandle(sampler_handle)));

        rhi::ComPtr<rhi::ICommandEncoder> encoder{};
        PPR_TEST_ASSERT(not make_error_code(fixture.m_queue->createCommandEncoder(encoder.writeRef())));
        encoder->setBufferState(detail, rhi::ResourceState::UnorderedAccess);
        {
            auto *const pass = encoder->beginComputePass();
            PPR_TEST_ASSERT(pass != nullptr);
            PPR_DEFER {
                pass->end();
            };
            pass->bindPipeline(pipeline, root);
            pass->dispatchCompute((static_cast<u32>(cases.size()) + 63u) / 64u, 1u, 1u);
        }
        encoder->setBufferState(detail, rhi::ResourceState::CopySource);
        fixture.submit(*encoder);

        std::vector<float4> result(cases.size() * 8u);
        PPR_TEST_ASSERT(
            not make_error_code(device.readBuffer(detail, 0u, result.size() * sizeof(float4), result.data())));
        return result;
    }
}

namespace pP::tests::detail::WorldLightingMaterial {
    // ------------------------------------------------------------------
    // immutable BRDF table
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (brdf_lut_matches_independent_binary64_integration) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not grid.shutdown());
        };

        rhi::ITexture *const table = grid.brdfLutForTest();
        PPR_TEST_ASSERT(table != nullptr);
        const auto &description = table->getDesc();
        PPR_TEST_ASSERT(description.size.width == kWidth);
        PPR_TEST_ASSERT(description.size.height == kHeight);
        PPR_TEST_ASSERT(description.format == rhi::Format::RG16Float);
        PPR_TEST_ASSERT(description.mipCount == 1u);
        PPR_TEST_ASSERT(description.sampleCount == 1u);
        const u64 bytes = static_cast<u64>(kWidth) * kHeight * 2u * sizeof(u16);
        PPR_TEST_ASSERT(bytes == 32768u);

        const auto readback = readTexture(fixture.device(), *table);
        PPR_TEST_ASSERT(readback.m_row_pitch >= static_cast<u64>(kWidth) * 4u);
        PPR_TEST_ASSERT(readback.m_bytes.size() >= static_cast<std::size_t>(kHeight) * readback.m_row_pitch);

        double maximum_error = 0.0;
        for (const u32 y: {0u, 1u, 63u, 127u}) {
            for (const u32 x: {0u, 1u, 31u, 62u, 63u}) {
                const auto actual = lutTexel(readback, x, y);
                const auto expected = integrateBrdf(
                    (static_cast<double>(x) + 0.5) / static_cast<double>(kWidth),
                    (static_cast<double>(y) + 0.5) / static_cast<double>(kHeight));
                const double tolerance_x = 0.004 + 0.003 * std::abs(expected.x);
                const double tolerance_y = 0.004 + 0.003 * std::abs(expected.y);
                maximum_error = (std::max) (maximum_error, std::abs(static_cast<double>(actual[0]) - expected.x));
                maximum_error = (std::max) (maximum_error, std::abs(static_cast<double>(actual[1]) - expected.y));
                PPR_TEST_ASSERT(
                    std::abs(static_cast<double>(actual[0]) - expected.x) <= tolerance_x and
                    std::abs(static_cast<double>(actual[1]) - expected.y) <= tolerance_y);
            }
        }

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL brdf_lut={}x{} rg16f bytes={} max_binary64_error={:.6f}", kWidth, kHeight,
                bytes, maximum_error));
        PPR_TEST_ASSERT(not grid.shutdown());
        PPR_TEST_ASSERT(grid.brdfLutForTest() == nullptr);
    };

    PPR_UNIT_TEST (brdf_lut_sampling_clamps_at_both_edges) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not grid.shutdown());
        };
        rhi::ITexture *const table = grid.brdfLutForTest();
        PPR_TEST_ASSERT(table != nullptr);
        rhi::ComPtr<rhi::ITextureView> view{};
        PPR_TEST_ASSERT(not make_error_code(table->getDefaultView(view.writeRef())));

        std::array<ProbeCase, 3u> cases{};
        cases[0].m_lookup = float4{-4.0f, -4.0f, 0.0f, 0.0f};
        cases[1].m_lookup = float4{0.0f, 0.0f, 0.0f, 0.0f};
        cases[2].m_lookup = float4{8.0f, 8.0f, 0.0f, 0.0f};
        const auto sampled = runProbe(fixture, "probeBrdf", cases, view.get());

        const auto readback = readTexture(fixture.device(), *table);
        const auto first = lutTexel(readback, 0u, 0u);
        const auto last = lutTexel(readback, kWidth - 1u, kHeight - 1u);
        PPR_TEST_ASSERT(close3(float3{sampled[0].x, sampled[0].y, 0.0f}, float3{first[0], first[1], 0.0f}, 1.0e-4f));
        PPR_TEST_ASSERT(close3(float3{sampled[1].x, sampled[1].y, 0.0f}, float3{first[0], first[1], 0.0f}, 1.0e-4f));
        PPR_TEST_ASSERT(close3(float3{sampled[2].x, sampled[2].y, 0.0f}, float3{last[0], last[1], 0.0f}, 1.0e-4f));
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL brdf_clamp low=({:.6f},{:.6f}) high=({:.6f},{:.6f})", float(sampled[0].x),
                float(sampled[0].y), float(sampled[2].x), float(sampled[2].y)));
    };

    // ------------------------------------------------------------------
    // visible material response
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (perspective_and_orthographic_view_vectors_match_the_eye_contract) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        std::array<ProbeCase, 4u> cases{};
        // Orthographic: V is -forward regardless of the sample position.
        cases[0].m_base = float4{3.0f, 4.0f, 5.0f, 1.0f};
        cases[0].m_parameters = float4{0.0f, 0.0f, -1.0f, 1.0f};
        cases[0].m_direction = float4{100.0f, 100.0f, 0.0f, 0.0f};
        cases[0].m_view = float4{0.0f, 0.0f, 1.0f, 0.0f};
        // Perspective at the centre of the grid: eye = origin, V = +Z.
        cases[1].m_base = float4{0.0f, 0.0f, 5.0f, 1.0f};
        cases[1].m_parameters = float4{0.0f, 0.0f, -1.0f, 0.0f};
        cases[1].m_direction = float4{0.0f, 0.0f, 0.0f, 0.0f};
        cases[1].m_view = float4{0.0f, 0.0f, 1.0f, 0.0f};
        // Perspective off-centre: the eye point, not eye+forward, sets NoV.
        cases[2].m_base = float4{0.0f, 0.0f, 5.0f, 1.0f};
        cases[2].m_parameters = float4{0.0f, 0.0f, -1.0f, 0.0f};
        cases[2].m_direction = float4{1.0f, 1.0f, 0.0f, 0.0f};
        cases[2].m_view = float4{0.0f, 0.0f, 1.0f, 0.0f};
        // Orthographic with +Z forward: V = -Z, NoV clamps to 1e-5.
        cases[3].m_base = float4{0.0f, 0.0f, 5.0f, 1.0f};
        cases[3].m_parameters = float4{0.0f, 0.0f, 1.0f, 1.0f};
        cases[3].m_direction = float4{0.0f, 0.0f, 0.0f, 0.0f};
        cases[3].m_view = float4{0.0f, 0.0f, 1.0f, 0.0f};

        std::vector<float4> detail;
        const auto unused = runProbe(fixture, "probeView", cases, nullptr, nullptr, &detail);
        PPR_TEST_ASSERT(unused.size() == cases.size());
        PPR_TEST_ASSERT(detail.size() >= cases.size() * 2u);

        PPR_TEST_ASSERT(close3(float3{detail[0].x, detail[0].y, detail[0].z}, float3{0.0f, 0.0f, 1.0f}, 1.0e-5f));
        PPR_TEST_ASSERT(std::abs(float(detail[0].w) - 1.0f) <= 1.0e-5f);
        PPR_TEST_ASSERT(std::abs(float(detail[1].x) - 0.04f) <= 1.0e-5f);

        PPR_TEST_ASSERT(close3(float3{detail[2].x, detail[2].y, detail[2].z}, float3{0.0f, 0.0f, 1.0f}, 1.0e-5f));
        PPR_TEST_ASSERT(std::abs(float(detail[2].w) - 1.0f) <= 1.0e-5f);

        const float3 expected_off_centre = float3{-1.0f, -1.0f, 5.0f} / std::sqrt(27.0f);
        PPR_TEST_ASSERT(close3(float3{detail[4].x, detail[4].y, detail[4].z}, expected_off_centre, 1.0e-5f));
        const float expected_no_v = 5.0f / std::sqrt(27.0f);
        PPR_TEST_ASSERT(std::abs(float(detail[4].w) - expected_no_v) <= 1.0e-5f);
        PPR_TEST_ASSERT(std::abs(float(detail[4].w) - 4.0f / std::sqrt(18.0f)) > 0.01f);

        PPR_TEST_ASSERT(close3(float3{detail[6].x, detail[6].y, detail[6].z}, float3{0.0f, 0.0f, -1.0f}, 1.0e-5f));
        PPR_TEST_ASSERT(std::abs(float(detail[6].w) - 1.0e-5f) <= 1.0e-7f);

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL view ortho=({:.4f},{:.4f},{:.4f}) centre=({:.4f},{:.4f},{:.4f}) "
                "offcentre=({:.4f},{:.4f},{:.4f}) noV={:.6f}",
                float(detail[0].x), float(detail[0].y), float(detail[0].z), float(detail[2].x), float(detail[2].y),
                float(detail[2].z), float(detail[4].x), float(detail[4].y), float(detail[4].z), float(detail[4].w)));
    };

    PPR_UNIT_TEST (black_environment_and_no_emission_is_black) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        std::array<ProbeCase, 1u> cases{};
        cases[0].m_base = float4{0.7f, 0.4f, 0.2f, 0.0f};
        cases[0].m_parameters = float4{0.2f, 0.5f, 1.5f, 0.0f};
        cases[0].m_direction = float4{0.3f, 0.2f, 0.93f, 0.0f};
        cases[0].m_view = float4{0.0f, 0.0f, -1.0f, 0.0f};
        cases[0].m_environment = float4{0.0f, 0.0f, 0.0f, 0.0f};
        cases[0].m_ch = lighting::CH{};
        const auto result = runProbe(fixture, "probeResponse", cases);
        PPR_TEST_ASSERT(close3(float3{result[0].x, result[0].y, result[0].z}, float3{0.0f, 0.0f, 0.0f}, 1.0e-6f));
    };

    PPR_UNIT_TEST (doubling_environment_doubles_reflected_hdr) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        std::array<ProbeCase, 2u> cases{};
        for (u32 index = 0u; index < cases.size(); ++index) {
            cases[index].m_base = float4{0.6f, 0.5f, 0.3f, 0.0f};
            cases[index].m_parameters = float4{0.1f, 0.4f, 1.45f, 0.0f};
            cases[index].m_direction = float4{0.2f, -0.3f, 0.9327f, 0.0f};
            cases[index].m_view = float4{0.1f, 0.2f, -0.9747f, 0.0f};
            cases[index].m_environment = float4{0.4f, 0.8f, 0.0f, 0.0f};
            cases[index].m_ch = directionalCH(float3{0.5f, 0.7f, 1.1f}, float3{0.2f, -0.1f, 0.15f});
            if (index == 1u) {
                for (auto &coefficient: cases[index].m_ch.m_coefficients)
                    coefficient *= 2.0f;
            }
        }

        const auto result = runProbe(fixture, "probeResponse", cases);
        const float3 single{result[0].x, result[0].y, result[0].z};
        const float3 doubled{result[1].x, result[1].y, result[1].z};
        PPR_TEST_ASSERT(close3(doubled, single * 2.0f, (std::max) (1.0e-5f, 2.0e-4f * doubled.z)));
    };

    PPR_UNIT_TEST (ambient_defaults_match_previous_hdr_bytes_and_respect_diffuse_occlusion) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        std::array<ProbeCase, 12u> cases{};
        for (u32 index = 0u; index < cases.size(); ++index) {
            const u32 variant = index % 3u;
            auto &item = cases[index];
            item.m_base = float4{0.6f, 0.5f, 0.3f, 0.0f};
            item.m_parameters = float4{0.1f, 0.4f, 1.45f, 0.0f};
            item.m_direction = index < 6u ? float4{0.0f, 0.0f, 1.0f, 0.0f} : float4{0.2f, -0.3f, 0.93f, 0.0f};
            item.m_view = float4{0.0f, 0.0f, 1.0f, 0.0f};
            item.m_environment = float4{0.4f, 0.8f, variant == 2u ? 0.0f : 0.5f, 0.0f};
            item.m_authored = float4{0.1f, 0.2f, 0.3f, 0.0f};
            item.m_thermal = float4{0.3f, 0.2f, 0.1f, 0.0f};
            item.m_lookup = variant == 0u ? float4{0.0f, 0.0f, 0.0f, 0.0f} : float4{0.2f, 0.3f, 0.4f, 0.0f};
            item.m_lookup.w = static_cast<float>((index / 3u) % 2u);
            item.m_ch = directionalCH(float3{0.5f, 0.7f, 1.1f}, float3{0.2f, -0.1f, 0.15f});
        }

        std::vector<float4> previous;
        const auto actual = runProbe(fixture, "probeAmbient", cases, nullptr, nullptr, &previous);
        for (u32 index = 0u; index < cases.size(); ++index) {
            if (index % 3u == 1u) {
                PPR_TEST_ASSERT(actual[index].x > previous[index * 8u].x);
                PPR_TEST_ASSERT(actual[index].y > previous[index * 8u].y);
                PPR_TEST_ASSERT(actual[index].z > previous[index * 8u].z);
            } else {
                PPR_TEST_ASSERT(std::memcmp(&actual[index], &previous[index * 8u], sizeof(float4)) == 0);
            }
        }
    };

    PPR_UNIT_TEST (metallic_and_roughness_endpoints_change_visible_response) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        std::array<ProbeCase, 4u> cases{};
        for (u32 index = 0u; index < cases.size(); ++index) {
            cases[index].m_base = float4{0.55f, 0.45f, 0.25f, 0.0f};
            cases[index].m_parameters = float4{0.0f, 0.2f, 1.5f, 0.0f};
            cases[index].m_direction = float4{0.15f, 0.1f, 0.9836f, 0.0f};
            cases[index].m_view = float4{0.0f, 0.0f, -1.0f, 0.0f};
            cases[index].m_environment = float4{0.5f, 0.9f, 0.0f, 0.0f};
            cases[index].m_ch = uniformCH(float3{0.8f, 0.7f, 0.6f});
        }

        cases[1].m_parameters.x = 1.0f;
        cases[2].m_parameters.y = 0.8f;
        cases[3].m_parameters.y = 0.2f;
        const auto result = runProbe(fixture, "probeResponse", cases);
        const float3 dielectric{result[0].x, result[0].y, result[0].z};
        const float3 metal{result[1].x, result[1].y, result[1].z};
        const float3 rough{result[2].x, result[2].y, result[2].z};
        const float3 smooth{result[3].x, result[3].y, result[3].z};
        PPR_TEST_ASSERT(not close3(dielectric, metal, 1.0e-3f));
        PPR_TEST_ASSERT(not close3(rough, smooth, 1.0e-3f));
        PPR_TEST_ASSERT(metal.z > 0.0f and smooth.z > 0.0f);
    };

    PPR_UNIT_TEST (authored_albedo_and_normal_change_visible_response) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        std::array<ProbeCase, 3u> cases{};
        for (auto &item: cases) {
            item.m_base = float4{0.65f, 0.35f, 0.2f, 0.0f};
            item.m_parameters = float4{0.0f, 0.4f, 1.5f, 0.0f};
            item.m_direction = float4{0.0f, 0.0f, 1.0f, 0.0f};
            item.m_view = float4{0.0f, 0.0f, -1.0f, 0.0f};
            item.m_environment = float4{0.45f, 0.85f, 0.0f, 0.0f};
            item.m_ch = directionalCH(float3{0.5f, 0.55f, 0.6f}, float3{0.2f, 0.05f, -0.1f});
        }

        cases[1].m_base = float4{0.15f, 0.85f, 0.4f, 0.0f};
        cases[2].m_direction = float4{0.5f, -0.5f, 0.7071f, 0.0f};
        const auto result = runProbe(fixture, "probeResponse", cases);
        const float3 first{result[0].x, result[0].y, result[0].z};
        const float3 albedo_changed{result[1].x, result[1].y, result[1].z};
        const float3 normal_changed{result[2].x, result[2].y, result[2].z};
        PPR_TEST_ASSERT(not close3(first, albedo_changed, 1.0e-3f));
        PPR_TEST_ASSERT(not close3(first, normal_changed, 1.0e-3f));
    };

    PPR_UNIT_TEST (uniform_environment_is_independent_of_ch_direction) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        std::array<ProbeCase, 4u> cases{};
        const std::array<float4, 4u> normals{{
            float4{1.0f, 0.0f, 0.0f, 0.0f},
            float4{0.0f, 1.0f, 0.0f, 0.0f},
            float4{0.7071f, 0.7071f, 0.0f, 0.0f},
            float4{0.6f, -0.8f, 0.0f, 0.0f},
        }};
        for (u32 index = 0u; index < cases.size(); ++index) {
            cases[index].m_direction = normals[index];
            cases[index].m_ch = uniformCH(float3{0.45f, 0.6f, 0.9f});
        }

        const auto diffuse = runProbe(fixture, "probeDiffuse", cases);
        const auto specular = runProbe(fixture, "probeSpecular", cases);
        for (u32 index = 1u; index < cases.size(); ++index) {
            PPR_TEST_ASSERT(close3(
                float3{diffuse[index].x, diffuse[index].y, diffuse[index].z},
                float3{diffuse[0].x, diffuse[0].y, diffuse[0].z}, 1.0e-5f));
            PPR_TEST_ASSERT(close3(
                float3{specular[index].x, specular[index].y, specular[index].z},
                float3{specular[0].x, specular[0].y, specular[0].z}, 1.0e-5f));
        }

        const float3 expected_diffuse = float3{0.45f, 0.6f, 0.9f} * static_cast<float>(kPi);
        const float3 expected_specular = float3{0.45f, 0.6f, 0.9f};
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL uniform_diffuse=({:.6f},{:.6f},{:.6f}) specular=({:.6f},{:.6f},{:.6f})",
                float(diffuse[0].x), float(diffuse[0].y), float(diffuse[0].z), float(specular[0].x),
                float(specular[0].y), float(specular[0].z)));
        PPR_TEST_ASSERT(close3(float3{diffuse[0].x, diffuse[0].y, diffuse[0].z}, expected_diffuse, 0.01f));
        PPR_TEST_ASSERT(close3(float3{specular[0].x, specular[0].y, specular[0].z}, expected_specular, 0.01f));
    };

    PPR_UNIT_TEST (zero_xy_normal_and_reflection_are_continuous) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        std::array<ProbeCase, 2u> cases{};
        for (u32 index = 0u; index < cases.size(); ++index) {
            cases[index].m_direction = index == 0u ? float4{0.0f, 0.0f, 1.0f, 0.0f} : float4{1.0e-5f, 0.0f, 1.0f, 0.0f};
            cases[index].m_parameters = float4{0.0f, 0.35f, 1.5f, 0.0f};
            cases[index].m_ch = directionalCH(float3{0.3f, 0.4f, 0.6f}, float3{0.1f, -0.2f, 0.05f});
        }

        const auto diffuse = runProbe(fixture, "probeDiffuse", cases);
        const auto specular = runProbe(fixture, "probeSpecular", cases);
        PPR_TEST_ASSERT(close3(
            float3{diffuse[0].x, diffuse[0].y, diffuse[0].z}, float3{diffuse[1].x, diffuse[1].y, diffuse[1].z},
            2.0e-3f));
        PPR_TEST_ASSERT(close3(
            float3{specular[0].x, specular[0].y, specular[0].z}, float3{specular[1].x, specular[1].y, specular[1].z},
            2.0e-3f));
    };

    PPR_UNIT_TEST (authored_emission_is_added_once_and_thermal_matches_source) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        std::array<ProbeCase, 2u> cases{};
        for (auto &item: cases) {
            item.m_base = float4{0.0f, 0.0f, 0.0f, 0.0f};
            item.m_parameters = float4{0.0f, 1.0f, 1.0f, 0.0f};
            item.m_direction = float4{0.0f, 0.0f, 1.0f, 0.0f};
            item.m_view = float4{0.0f, 0.0f, -1.0f, 0.0f};
            item.m_environment = float4{0.0f, 0.0f, 0.0f, 0.0f};
            item.m_ch = lighting::CH{};
        }
        cases[0].m_authored = float4{0.2f, 0.1f, 0.05f, 0.0f};
        cases[0].m_thermal = float4{1.5f, 0.75f, 0.25f, 0.0f};
        cases[1].m_authored = float4{0.4f, 0.2f, 0.1f, 0.0f};
        cases[1].m_thermal = float4{3.0f, 1.5f, 0.5f, 0.0f};
        const auto result = runProbe(fixture, "probeResponse", cases);
        PPR_TEST_ASSERT(close3(
            float3{result[1].x, result[1].y, result[1].z}, float3{result[0].x, result[0].y, result[0].z} * 2.0f,
            1.0e-5f));
    };

    // ------------------------------------------------------------------
    // thin optical volume
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (optical_volume_absorbs_and_scatters_backlight_over_the_material_path) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        ProbeCase example{};
        example.m_base = float4{1.0f};
        example.m_parameters = float4{0.0f, 0.5f, 1.5f, 0.0f};
        example.m_direction = float4{1.0f, 0.0f, 0.0f, 0.0f};
        example.m_thermal = float4{0.0f, 1.0f, 2.0f, 0.0f};
        example.m_lookup = float4{0.5f, 1.0f, 0.0f, 0.0f};
        example.m_ch = uniformCH(float3{1.0f, 1.0f, 1.0f});
        example.m_ch.m_coefficients[1u] = float3{0.5f, 0.5f, 0.5f};

        std::array cases{example, example, example, example, example, example, example, example, example};
        cases[1].m_lookup.x = 0.0f;
        cases[2].m_lookup.x = 8.0f;
        cases[3].m_ch = uniformCH(float3{zero_v});
        cases[4].m_direction.x = -1.0f;
        cases[5].m_base = float4{0.9f, 0.15f, 0.25f, 1.0f};
        cases[5].m_thermal = float4{zero_v};
        cases[6].m_lookup.y = 0.0f;
        cases[7].m_lookup.y = 2.0f;
        cases[8].m_lookup.x = 0.25f;

        std::vector<float4> scatter;
        const auto transmitted = runProbe(fixture, "probeOpticalVolume", cases, nullptr, nullptr, &scatter);
        PPR_TEST_ASSERT(scatter[6u].x == 0.0f and scatter[6u].y == 0.0f and scatter[6u].z == 0.0f);
        PPR_TEST_ASSERT(scatter[7u].x > scatter[0u].x and transmitted[7u].x < transmitted[0u].x);
        PPR_TEST_ASSERT(scatter[0].x > 0.15f and scatter[0].x < scatter[4].x);
        PPR_TEST_ASSERT(scatter[0].x > scatter[0].y and scatter[0].y > scatter[0].z);
        PPR_TEST_ASSERT(scatter[2].x < 0.01f and scatter[3].x == 0.0f);

        PPR_TEST_ASSERT(std::abs(transmitted[0].x - 0.60653f) < 0.001f);
        PPR_TEST_ASSERT(std::abs(transmitted[0].y - 0.17377f) < 0.001f);
        PPR_TEST_ASSERT(std::abs(transmitted[0].z - 0.04979f) < 0.001f);
        PPR_TEST_ASSERT(transmitted[6u].x == 1.0f and std::abs(transmitted[6u].z - 0.08208f) < 0.001f);
        PPR_TEST_ASSERT(transmitted[8u].z > 0.22f);
        PPR_TEST_ASSERT(transmitted[1].x == 1.0f and scatter[1].x == 0.0f);
        PPR_TEST_ASSERT(transmitted[5].x > transmitted[5].z and transmitted[5].z > transmitted[5].y);
    };

    PPR_UNIT_TEST (each_optical_sample_carries_both_dispersed_channels) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        constexpr u32 width = 128u;
        std::array<u16, 4u * width> texels{};
        for (u32 x = 0u; x < width; ++x) {
            const u16 intensity = ::pP::details::encodeHalf(static_cast<double>(x) / width);
            std::fill_n(texels.begin() + 4u * x, 4u, intensity);
        }

        rhi::TextureDesc description{};
        description.type = rhi::TextureType::Texture2D;
        description.size = {.width = width, .height = 1u, .depth = 1u};
        description.arrayLength = 1u;
        description.mipCount = 1u;
        description.format = rhi::Format::RGBA16Float;
        description.usage = rhi::TextureUsage::ShaderResource;
        description.defaultState = rhi::ResourceState::ShaderResource;
        const rhi::SubresourceData initial{texels.data(), sizeof(texels), sizeof(texels)};
        rhi::ComPtr<rhi::ITexture> backdrop{};
        PPR_TEST_ASSERT(
            not make_error_code(fixture.device().createTexture(description, &initial, backdrop.writeRef())));
        const auto view = defaultView(backdrop);

        // A grey ramp makes both colours' displacement visible in one ray.
        const ProbeCase ray{
            .m_base = float4{zero_v},
            .m_parameters = float4{2.5f, 0.0f, 1.5f, 0.0f},
            .m_direction = float4{zero_v},
            .m_view = float4{zero_v},
            .m_environment = float4{zero_v},
            .m_authored = float4{zero_v},
            .m_thermal = float4{zero_v},
            .m_lookup = float4{6.0f, 0.0f, 8.5f, 0.5f},
            .m_ch = uniformCH(float3{zero_v})};
        std::array cases{ray, ray, ray, ray};
        cases[1u].m_parameters.x = 0.0f; // Dispersion off.
        cases[2u].m_lookup.x = 0.0f; // No displacement.
        cases[3u].m_parameters.x = 4.0f;
        cases[3u].m_parameters.z = 1.01f;
        cases[3u].m_lookup.x = 32.0f;
        const auto color = runProbe(fixture, "probeOpticalBackdrop", cases, view.get());

        constexpr float green = 14.0f / width;
        PPR_TEST_ASSERT(color[0u].x < green - 0.005f);
        PPR_TEST_ASSERT(color[0u].z > green + 0.005f);
        PPR_TEST_ASSERT(std::abs(color[0u].y - green) < 0.001f);
        PPR_TEST_ASSERT(color[1u].x == green and color[1u].y == green and color[1u].z == green);

        constexpr float unshifted = 8.0f / width;
        PPR_TEST_ASSERT(color[2u].x == unshifted and color[2u].y == unshifted and color[2u].z == unshifted);
        // This IOR would move blue beyond 48 pixels at maximum strength.
        PPR_TEST_ASSERT(std::abs(color[3u].z - 56.0f / width) < 0.001f);
    };

    PPR_UNIT_TEST (flat_optical_faces_bend_the_backdrop_at_oblique_incidence) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        const ProbeCase flat{
            .m_base = float4{zero_v},
            .m_parameters = float4{6.0f, 0.5f, 1.5f, 0.0f},
            .m_direction = float4{0.0f, 0.0f, -1.0f, 0.0f},
            .m_view = float4{0.6f, 0.0f, -0.8f, 0.0f},
            .m_environment = float4{zero_v},
            .m_authored = float4{zero_v},
            .m_thermal = float4{zero_v},
            .m_lookup = float4{zero_v},
            .m_ch = uniformCH(float3{zero_v})};

        std::array cases{flat, flat, flat, flat, flat, flat, flat};
        cases[1u].m_view.x = -flat.m_view.x;
        cases[2u].m_view = flat.m_direction;
        cases[3u].m_parameters.z = 1.0f;
        cases[4u].m_parameters.x = 0.0f;
        cases[5u].m_direction = float4{-1.0f, 0.0f, 0.0f, 0.0f};
        cases[5u].m_view = float4{-0.8f, 0.0f, -0.6f, 0.0f};
        cases[6u].m_view = float4{std::sqrt(0.99f), 0.0f, -0.1f, 0.0f};

        const auto shifts = runProbe(fixture, "probeOpticalRay", cases);
        PPR_TEST_ASSERT(shifts[0u].x > 0.75f and shifts[0u].y == 0.0f);
        PPR_TEST_ASSERT(std::abs(shifts[1u].x + shifts[0u].x) < 0.001f);
        PPR_TEST_ASSERT(shifts[2u].x == 0.0f and std::abs(shifts[3u].x) < 0.001f and shifts[4u].x == 0.0f);
        PPR_TEST_ASSERT(std::abs(shifts[5u].z + shifts[0u].x) < 0.001f);
        PPR_TEST_ASSERT(shifts[6u].x > 0.75f and std::abs(shifts[6u].z) < 0.001f);
    };

    PPR_UNIT_TEST (clear_optical_reflection_survives_without_hiding_zero_opacity_backdrop) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        ProbeCase clear{};
        clear.m_base = float4{0.0f, 0.0f, 0.0f, 0.25f};
        clear.m_direction = float4{0.0f, 0.0f, -1.0f, 0.0f};
        clear.m_view = clear.m_direction;
        clear.m_environment = float4{0.0f, 0.9f, 0.0f, 0.0f};
        clear.m_ch = uniformCH(float3{1.0f, 1.0f, 1.0f});
        clear.m_authored = float4{zero_v};

        std::array cases{clear, clear, clear, clear, clear, clear, clear, clear};
        cases[1].m_base.w = 0.5f;
        cases[2].m_base.w = 0.0f;
        cases[2].m_authored = float4{0.3f, 0.2f, 0.1f, 0.0f};
        cases[3].m_ch = uniformCH(float3{zero_v});
        cases[4].m_lookup = float4{0.0f, 0.0f, 0.0f, 1.0f};
        cases[5] = cases[4];
        cases[5].m_base = float4{0.9f, 0.9f, 0.9f, 0.25f};
        cases[6].m_base = float4{1.0f, 1.0f, 1.0f, 0.25f};
        cases[6].m_authored = float4{1.0f, 1.0f, 1.0f, 0.0f};
        cases[6].m_lookup = float4{0.0f, 0.0f, 0.0f, 2.0f};
        cases[7] = cases[6];
        cases[7].m_lookup.w = 3.0f;

        const auto color = runProbe(fixture, "probeClearReflection", cases);
        PPR_TEST_ASSERT(color[0].x > 0.03f and color[0].x == color[1].x);
        PPR_TEST_ASSERT(color[2].x == 0.3f and color[2].y == 0.2f and color[2].z == 0.1f);
        PPR_TEST_ASSERT(color[3].x == 0.0f);

        // The hardware layer blends over a live white destination with exactly
        // this source alpha; reflection and scatter must share its local budget.
        PPR_TEST_ASSERT(color[4].x + (1.0f - color[4].w) <= 1.001f);
        PPR_TEST_ASSERT(color[5].x + (1.0f - color[5].w) <= 1.001f);
        PPR_TEST_ASSERT(color[6].x <= 1.001f);
        PPR_TEST_ASSERT(color[7].x + (1.0f - color[7].w) <= 1.001f);
    };

    // ------------------------------------------------------------------
    // slab mesh and material readback
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (slab_indirect_draw_writes_faceted_fronts_walls_and_clears_after_shrink) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        Renderer renderer{};
        PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not grid.shutdown());
            PPR_TEST_ASSERT(not renderer.shutdown());
        };

        constexpr u32 edge = 64u;
        const u32 stone = *lighting::packCell(1u, 300.0);
        const std::array cells{
            int2{20, 20}, int2{22, 20}, int2{23, 21}, int2{20, 24}, int2{24, 24}, int2{25, 24}, int2{21, 25},
            int2{24, 25}, int2{25, 25}};
        const auto material_at = [](const int2 cell) -> u16 {
            return (cell.x == 21 and cell.y == 25) or cell.x == 25 ? 2u : 1u;
        };
        const u32 other = *lighting::packCell(2u, 300.0);
        Array<u32> words(edge * edge, 0u);
        for (const int2 &cell: cells) {
            words[static_cast<u32>(cell.y) * edge + static_cast<u32>(cell.x)] = material_at(cell) == 1u ? stone : other;
        }

        GridStagedFrame materials{};
        materials.m_world_edge = edge;
        materials.m_terrain_visuals = {
            {.m_material_id = 1u,
                .m_color_rgba = 0x0000'00ffu,
                .m_emissive_rgb = {1.0f, 0.0f, 0.0f},
                .m_emissive_strength = 1.0f},
            {.m_material_id = 2u,
                .m_color_rgba = 0x0000'00ffu,
                .m_emissive_rgb = {0.0f, 1.0f, 0.0f},
                .m_emissive_strength = 1.0f}};
        PPR_TEST_ASSERT(not grid.applyStagedFrame(materials));

        auto terrain = SlabTerrain::create(edge, words);
        PPR_TEST_ASSERT(terrain.has_value());
        PPR_TEST_ASSERT(not grid.stageSlabInitial(edge, 0u, std::move(words), terrain->initialBlocks()));

        constexpr i32 raster = 512;
        CameraModel model{};
        model.m_origin = float3{23.0f, 23.0f, -8.0f};
        model.m_fov = 50.0f * std::numbers::pi_v<float> / 180.0f;
        model.m_z_near = 4.0f;
        model.m_z_far = 24.0f;
        Camera camera{ECameraProjection::perspective};
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, raster, raster}});
        const CameraSnapshot snapshot = camera.getSnapshot();
        PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot));

        rhi::TextureDesc texture{};
        texture.size = {.width = raster, .height = raster, .depth = 1u};
        texture.format = rhi::Format::RGBA16Float;
        texture.usage = enumCombine(rhi::TextureUsage::RenderTarget, rhi::TextureUsage::CopySource);
        texture.defaultState = rhi::ResourceState::RenderTarget;
        rhi::ComPtr<rhi::ITexture> target{};
        PPR_TEST_ASSERT(not make_error_code(fixture.device().createTexture(texture, nullptr, target.writeRef())));

        texture.format = rhi::Format::D32Float;
        texture.usage = enumCombine(rhi::TextureUsage::DepthStencil, rhi::TextureUsage::CopySource);
        texture.defaultState = rhi::ResourceState::DepthWrite;
        rhi::ComPtr<rhi::ITexture> depth{};
        PPR_TEST_ASSERT(not make_error_code(fixture.device().createTexture(texture, nullptr, depth.writeRef())));

        const auto color_view = defaultView(target);
        const auto depth_view = defaultView(depth);
        const rhi::RenderPassColorAttachment color{.view = color_view.get()};
        const rhi::RenderPassDepthStencilAttachment depth_attachment{.view = depth_view.get(), .depthClearValue = 1.0f};
        const rhi::RenderPassDesc pass{
            .colorAttachments = &color, .colorAttachmentCount = 1u, .depthStencilAttachment = &depth_attachment};
        std::pair<rhi::IBuffer *, std::size_t> indirect{};
        const auto draw = [&](const DrawContext &context) {
            indirect = grid.slabIndirectBufferForTest();
            return grid.renderGpuIndirect(context);
        };
        const auto prepare = [&](const PreRenderContext &context) -> std::error_code {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.prepareSlabUploads(context));
            return grid.prepareGpuVisibility(context);
        };

        const auto render_depth = [&] {
            const auto before = renderer.lastSubmittedFenceValue();
            const DrawSubmission submission{"slab", DrawCallback{draw}};
            PPR_TEST_ASSERT(not renderer.render(
                string_literal{std::in_place, "flat slab depth"}, pass, {submission}, PreRenderCallback{prepare}));

            const auto submitted = renderer.lastSubmittedFenceValue();
            PPR_TEST_ASSERT(submitted > before);
            grid.notifyFrameSubmitted(submitted);
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
            return readTexture(fixture.device(), *depth);
        };

        const auto depth_at = [](const TextureReadback &pixels, const int2 pixel) {
            float value{};
            const std::size_t offset = static_cast<std::size_t>(pixel.y) * pixels.m_row_pitch +
                                       static_cast<std::size_t>(pixel.x) * sizeof(float);
            std::memcpy(&value, pixels.m_bytes.data() + offset, sizeof(value));
            return value;
        };

        const auto project = [&](const float3 world) {
            const float4 clip = float4{world.x, world.y, world.z, 1.0f} * snapshot.m_jittered_view_projection;
            return float3{
                (clip.x / clip.w + 1.0f) * raster * 0.5f, (1.0f - clip.y / clip.w) * raster * 0.5f, clip.z / clip.w};
        };

        const auto pixels = render_depth();
        const float front = project(float3{20.5f, 20.5f, 0.0f}).z;
        const float rear = project(float3{20.5f, 20.5f, 0.5f}).z;
        const auto is_front = [&](const float depth_value) { return std::abs(depth_value - front) < 1.0e-5f; };
        const auto plane_depth_at = [&](const TextureReadback &image, const float2 world) {
            const float3 screen = project(float3{world.x, world.y, 0.0f});
            return depth_at(image, int2{static_cast<i32>(screen.x), static_cast<i32>(screen.y)});
        };

        // Literal lobe coordinates in 32nds. Probe both sides of each of the
        // four front facets in each quadrant of a single isolated solid cell.
        // Its masks and the separate full quad all have different nonzero
        // template/instance starts; dropping either base misplaces these probes.
        const std::array outline{
            float2{16.0f, 0.0f}, float2{15.0f, 7.0f}, float2{12.0f, 12.0f}, float2{7.0f, 15.0f}, float2{0.0f, 16.0f}};
        for (const float sx: {-1.0f, 1.0f}) {
            for (const float sy: {-1.0f, 1.0f}) {
                for (u32 i = 0u; i + 1u < outline.size(); ++i) {
                    const float2 a = outline[i];
                    const float2 b = outline[i + 1u];
                    const float2 mid = (a + b) / 64.0f;
                    const float2 outward = normalize(float2{b.y - a.y, a.x - b.x}) * 0.035f;
                    const float2 inside = float2{20.5f, 20.5f} + (mid - outward) * float2{sx, sy};
                    const float2 outside = float2{20.5f, 20.5f} + (mid + outward) * float2{sx, sy};
                    PPR_TEST_ASSERT(is_front(plane_depth_at(pixels, inside)));
                    PPR_TEST_ASSERT(not is_front(plane_depth_at(pixels, outside)));
                }
            }
        }

        for (const float x: {24.6f, 25.4f}) {
            for (const float y: {24.6f, 25.4f}) {
                PPR_TEST_ASSERT(is_front(plane_depth_at(pixels, float2{x, y})));
            }
        }

        for (const float along: {-0.25f, -0.125f, 0.0f, 0.125f, 0.25f}) {
            PPR_TEST_ASSERT(is_front(plane_depth_at(pixels, float2{23.0f + along, 21.0f + along})));
        }

        PPR_TEST_ASSERT(plane_depth_at(pixels, float2{21.0f, 25.0f}) == 1.0f);
        PPR_TEST_ASSERT(plane_depth_at(pixels, float2{22.0f, 22.0f}) == 1.0f);

        float wall_min = rear;
        float wall_max = front;
        for (i32 y = 0; y < raster; ++y) {
            for (i32 x = 0; x < raster; ++x) {
                const float value = depth_at(pixels, int2{x, y});
                if (value == 1.0f or is_front(value)) {
                    continue;
                }

                PPR_TEST_ASSERT(value > front and value <= rear + 1.0e-5f);
                wall_min = (std::min) (wall_min, value);
                wall_max = (std::max) (wall_max, value);
            }
        }
        PPR_TEST_ASSERT(wall_min < std::lerp(front, rear, 0.1f));
        PPR_TEST_ASSERT(wall_max > std::lerp(front, rear, 0.9f));

        // Sweep one sample across the same straight two-material seam. Red and
        // green carry independent unit emissions, so their sum measures the
        // geometric coverage without a palette-opacity or lighting dependency.
        const float3 seam_screen = project(float3{25.0f, 25.0f, 0.0f});
        const int2 seam_pixel{static_cast<i32>(seam_screen.x), static_cast<i32>(seam_screen.y)};
        const float pixel_world = 2.0f * -model.m_origin.z * std::tan(model.m_fov * 0.5f) / raster;
        for (const float offset: {-0.75f, -0.5f, -0.25f, 0.0f, 0.25f, 0.5f, 0.75f}) {
            model.m_origin.x = 25.0f - (static_cast<float>(seam_pixel.x) + 0.5f - raster * 0.5f - offset) * pixel_world;
            camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, raster, raster}});
            PPR_TEST_ASSERT(not grid.update(TimeSpan{}, camera.getSnapshot()));
            std::ignore = render_depth();

            const auto rgb = readTexture(fixture.device(), *target);
            const std::size_t row = static_cast<std::size_t>(seam_pixel.y) * rgb.m_row_pitch;
            const std::size_t pixel = static_cast<std::size_t>(seam_pixel.x) * sizeof(u16) * 4u;
            std::array<u16, 4u> channels{};
            std::memcpy(channels.data(), rgb.m_bytes.data() + row + pixel, sizeof(channels));
            const float red = halfToFloat(channels[0u]);
            const float green = halfToFloat(channels[1u]);
            PPR_TEST_ASSERT(std::abs(red + green - 1.0f) < 0.015f);
            PPR_TEST_ASSERT(std::abs(green - std::clamp(0.5f + offset, 0.0f, 1.0f)) < 0.035f);
        }

        PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot));
        const SlabCellWrite repaint{23u | (21u << 16u), 1u, 2u, 300.0f, 300.0f};
        auto split = terrain->apply({&repaint, 1u});
        PPR_TEST_ASSERT(split and split->m_blocks.size() == 1u and split->m_blocks.front().m_block_id == 6u);
        const auto canonical_counts = split->m_blocks.front().m_group_counts;
        PPR_TEST_ASSERT(canonical_counts[16u] == 0u and canonical_counts[17u] == 0u);
        PPR_TEST_ASSERT(not grid.stageSlabEdits(
            1u, 1u, std::move(split->m_static_ranges), std::move(split->m_static_words), std::move(split->m_blocks)));

        const auto separated = render_depth();
        PPR_TEST_ASSERT(plane_depth_at(separated, float2{23.0f, 21.0f}) == 1.0f);

        Array<rhi::IndirectDrawArguments> legacy_args;
        u32 first_instance = 6u * kSlabBlockCapacity;
        for (u32 mask = 1u; mask < 16u; ++mask) {
            const u32 count = canonical_counts[mask];
            if (count == 0u) {
                continue;
            }

            const auto shape = math::contourCase(mask);
            legacy_args.push_back({shape.vertexCount(), count, shape.startVertex(), first_instance});
            first_instance += count;
        }

        PPR_TEST_ASSERT(indirect.first != nullptr and indirect.second == legacy_args.size());
        Array<rhi::IndirectDrawArguments> actual_args(indirect.second);
        const auto bytes = actual_args.size() * sizeof(rhi::IndirectDrawArguments);
        PPR_TEST_ASSERT(
            not make_error_code(fixture.device().readBuffer(indirect.first, 0u, bytes, actual_args.data())));
        PPR_TEST_ASSERT(std::memcmp(actual_args.data(), legacy_args.data(), bytes) == 0);

        Array<SlabCellWrite> writes;
        for (const int2 &cell: cells) {
            const u16 id = cell.x == 23 and cell.y == 21 ? 2u : material_at(cell);
            writes.push_back({static_cast<u32>(cell.x | (cell.y << 16)), id, 0u, 300.0f, 0.0f});
        }

        auto removed = terrain->apply(writes);
        PPR_TEST_ASSERT(removed.has_value());
        PPR_TEST_ASSERT(not grid.stageSlabEdits(
            2u, 2u, std::move(removed->m_static_ranges), std::move(removed->m_static_words),
            std::move(removed->m_blocks)));

        const u64 draws = grid.observations().m_draw_commands;
        const auto cleared = render_depth();
        PPR_TEST_ASSERT(grid.observations().m_draw_commands == draws);
        for (i32 y = 0; y < raster; ++y) {
            for (i32 x = 0; x < raster; ++x) {
                PPR_TEST_ASSERT(depth_at(cleared, int2{x, y}) == 1.0f);
            }
        }
    };

    PPR_UNIT_TEST (slab_material_projects_maps_lights_walls_and_composes_artwork_at_depth) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        Renderer renderer{};
        PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not grid.shutdown());
            PPR_TEST_ASSERT(not renderer.shutdown());
        };

        // Front samples the red half of this repeating map in world Y; the
        // visible -X wall at the same Y samples green in world Z.
        std::array<std::byte, 4u * 4u * 4u> stripes{};
        for (u32 texel = 0u; texel < 16u; ++texel) {
            stripes[texel * 4u + (texel < 8u ? 0u : 1u)] = std::byte{255u};
            stripes[texel * 4u + 3u] = std::byte{255u};
        }

        const std::array levels{std::span<const std::byte>{stripes}};
        const auto striped = makeRgbaMipFixture(4u, 4u, image::ENativeImageFormat::rgba8_linear, levels);
        const auto tangent = makeConstantImage(float4{0.8f, 0.5f, 0.9f, 1.0f});
        // The bake takes artwork luminance and then applies the layer tint.
        // Use exact 8-bit gray so the far layer's blue is 0.8 * 0.75 = 0.6.
        const auto artwork = makeConstantImage(float4{0.8f, 0.8f, 0.8f, 1.0f});
        const auto zero_ao = makeConstantImage(float4{0.0f, 1.0f, 0.5f, 1.0f});
        const auto zero_height = makeConstantImage(float4{0.0f, 1.0f, 0.0f, 1.0f});
        const auto low_height = makeConstantImage(float4{0.0f, 1.0f, 0.25f, 1.0f});
        const auto maximum_height = makeConstantImage(float4{0.0f, 1.0f, 1.0f, 1.0f});

        constexpr u32 edge = WorldLightingPass::kWorldEdge;
        GridStagedFrame stage{};
        stage.m_world_edge = edge;
        // Keep the 1 m visual wall used to locate the texture-stripe probes.
        stage.m_reference_thickness_m = 2.0f;
        stage.m_has_background = true;
        stage.m_terrain_images = {striped, tangent, artwork, zero_ao, zero_height, low_height, maximum_height};
        stage.m_terrain_visuals = {
            GridTerrainVisual{
                .m_material_id = 1u,
                .m_color_rgba = 0xffffffffu,
                .m_texture_index = 0u,
                .m_roughness = 1.0f,
                .m_ior = 1.0f,
                .m_surface_flags = kGridSurfaceTextureRepeat},
            GridTerrainVisual{
                .m_material_id = 2u,
                .m_color_rgba = 0xff0000ffu,
                .m_normal_texture_index = 1u,
                .m_roughness = 1.0f,
                .m_ior = 1.0f},
            GridTerrainVisual{
                .m_material_id = 3u,
                .m_color_rgba = 0xff0000ffu,
                .m_roughness = 1.0f,
                .m_emissive_rgb = {0.0f, 0.0f, 0.2f},
                .m_emissive_strength = 1.0f,
                .m_ior = 1.0f},
            GridTerrainVisual{
                .m_material_id = 4u,
                .m_color_rgba = 0x000000ffu,
                .m_roughness = 1.0f,
                .m_ior = 1.0f,
                .m_surface_texture_index = 3u},
            GridTerrainVisual{
                .m_material_id = 5u,
                .m_color_rgba = 0xffffffffu,
                .m_opacity = 0.0f,
                .m_ior = 1.5f,
                .m_surface_flags = kGridSurfaceOpticalBlend}};
        for (u32 material = 6u; material <= 8u; ++material) {
            stage.m_terrain_visuals.push_back(
                {.m_material_id = material,
                    .m_color_rgba = 0xffffffffu,
                    .m_roughness = 1.0f,
                    .m_surface_texture_index = material - 2u,
                    .m_height_scale_m = 0.05f});
        }

        stage.m_terrain_visuals.push_back(
            {.m_material_id = 9u, .m_color_rgba = 0xff8000ffu, .m_metallic = 1.0f, .m_roughness = 0.18f});
        stage.m_terrain_visuals.push_back(
            {.m_material_id = 10u, .m_color_rgba = 0x808080ffu, .m_roughness = 0.18f, .m_ior = 1.5f});
        stage.m_terrain_visuals.push_back(
            {.m_material_id = 11u, .m_color_rgba = 0xb08040ffu, .m_roughness = 0.92f, .m_ior = 1.5f});
        stage.m_terrain_visuals.push_back(
            {.m_material_id = 12u,
                .m_color_rgba = 0x00000080u,
                .m_roughness = 0.18f,
                .m_ior = 1.5f,
                .m_surface_flags = kGridSurfaceOpticalBlend});
        stage.m_terrain_visuals.push_back(
            {.m_material_id = 13u,
                .m_color_rgba = 0xffffff80u,
                .m_surface_flags = kGridSurfaceOpticalBlend,
                .m_transport_model = kGridTransportAbsorbingV1});
        stage.m_terrain_visuals.push_back(
            {.m_material_id = 14u,
                .m_color_rgba = 0xffffff80u,
                .m_surface_flags = kGridSurfaceOpticalBlend,
                .m_transport_model = kGridTransportAbsorbingV1,
                .m_sigma_per_m = {4.0f, 4.0f, 4.0f}});

        for (u32 layer = 0u; layer < stage.m_background_layers.size(); ++layer) {
            stage.m_background_layers[layer] = GridBackgroundLayer{
                .m_texture_index = 2u,
                .m_order = layer,
                .m_color_rgba = layer == 0u ? 0x4080ffffu : 0xffffff00u,
                .m_repeat_period_m = 8.0f,
                .m_parallax_factor = 0.0f};
        }
        PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));

        Array<u32> words(std::size_t{edge} * edge, 0u);
        const auto put = [&](const u32 x, const u32 y, const u32 material, const float kelvin = 0.0f) {
            PPR_TEST_ASSERT(material <= std::numeric_limits<u16>::max());

            const auto word = lighting::packCell(static_cast<u16>(material), static_cast<double>(kelvin));
            PPR_TEST_ASSERT(word.has_value());
            words[y * edge + x] = *word;
        };
        for (u32 y = 18u; y <= 21u; ++y) {
            put(24u, y, 1u);
        }
        for (u32 y = 23u; y <= 25u; ++y) {
            put(24u, y, 2u);
        }

        put(19u, 17u, 3u);
        put(20u, 17u, 3u);
        put(19u, 18u, 3u);
        put(20u, 18u, 3u);
        put(24u, 16u, 3u);
        put(25u, 27u, 3u);
        put(24u, 28u, 3u);
        put(25u, 28u, 3u);
        put(22u, 18u, 4u);
        put(22u, 19u, 4u, 4096.0f);
        put(22u, 22u, 5u);
        put(21u, 23u, 9u);
        put(21u, 24u, 10u);
        put(22u, 24u, 11u);
        put(21u, 25u, 12u);
        put(16u, 15u, 13u);
        put(18u, 15u, 14u);

        for (u32 y = 22u; y <= 27u; ++y) {
            put(16u, y, 7u);
            put(18u, y, 8u);
            put(19u, y, 6u);
        }

        const auto terrain = SlabTerrain::create(edge, words);
        PPR_TEST_ASSERT(terrain.has_value());
        PPR_TEST_ASSERT(not grid.stageSlabInitial(edge, 1u, std::move(words), terrain->initialBlocks()));

        constexpr i32 raster = 768;
        CameraModel model{};
        model.m_origin = float3{21.0f, 22.0f, -16.0f};
        model.m_fov = 50.0f * std::numbers::pi_v<float> / 180.0f;
        model.m_z_near = 8.0f;
        model.m_z_far = 33.0f;
        Camera camera{ECameraProjection::perspective};
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, raster, raster}});
        CameraSnapshot snapshot = camera.getSnapshot();
        auto viewport = rhi::Viewport::fromSize(float(raster), float(raster));
        auto scissor = rhi::ScissorRect::fromSize(raster, raster);
        float camera_spot_width = float(raster);

        rhi::TextureDesc texture{};
        texture.size = {.width = raster, .height = raster, .depth = 1u};
        texture.format = rhi::Format::RGBA16Float;
        texture.usage = enumCombine(rhi::TextureUsage::RenderTarget, rhi::TextureUsage::CopySource);
        texture.defaultState = rhi::ResourceState::RenderTarget;
        rhi::ComPtr<rhi::ITexture> target{};
        PPR_TEST_ASSERT(not make_error_code(fixture.device().createTexture(texture, nullptr, target.writeRef())));

        texture.format = rhi::Format::D32Float;
        texture.usage = enumCombine(rhi::TextureUsage::DepthStencil, rhi::TextureUsage::CopySource);
        texture.defaultState = rhi::ResourceState::DepthWrite;
        rhi::ComPtr<rhi::ITexture> depth{};
        PPR_TEST_ASSERT(not make_error_code(fixture.device().createTexture(texture, nullptr, depth.writeRef())));

        const auto color_view = defaultView(target);
        const auto depth_view = defaultView(depth);
        const rhi::RenderPassColorAttachment color{.view = color_view.get(), .clearValue = {0.0f, 0.0f, 0.0f, 0.0f}};
        const rhi::RenderPassDepthStencilAttachment depth_attachment{.view = depth_view.get(), .depthClearValue = 1.0f};
        const rhi::RenderPassDesc pass{
            .colorAttachments = &color, .colorAttachmentCount = 1u, .depthStencilAttachment = &depth_attachment};
        const Array<u32> resolved(std::size_t{edge} * edge, 0u);
        const auto resolved_buffer = makeBuffer(
            fixture.device(), resolved.size() * sizeof(u32), sizeof(u32), resolved.data());

        const auto capture = [&](const float sine, const bool background_only,
                                 const rhi::RenderPassDesc *const spatial_pass = nullptr,
                                 const std::span<const lighting::PackedCH> ch_override = {},
                                 const bool include_background = false, const bool camera_spotlight = false,
                                 const GridRenderTuning &tuning = {},
                                 const std::optional<bool> bicubic_hrc_probes = std::nullopt,
                                 const float3 ambient = float3{zero_v}) {
            auto ch = uniformCH(float3{1.0f, 1.0f, 1.0f});
            ch.m_coefficients[2u] = float3{sine, sine, sine} / static_cast<float>(kInvSqrtPi);
            const auto packed = lighting::packCH(ch);
            PPR_TEST_ASSERT(packed.has_value());
            const Array<lighting::PackedCH> records(lighting::kFineCHRecordCount, *packed);
            const auto uploaded = ch_override.empty() ? std::span<const lighting::PackedCH>{records} : ch_override;
            PPR_TEST_ASSERT(not DisplayCHTest::set(grid, fixture.device(), resolved_buffer, uploaded));

            std::optional<rhi::Viewport> spot_window;
            if (camera_spotlight) {
                spot_window = rhi::Viewport{
                    .originX = 0.5f * (viewport.extentX - camera_spot_width + snapshot.m_jitter.x * viewport.extentX),
                    .originY = -0.5f * snapshot.m_jitter.y * viewport.extentY,
                    .extentX = camera_spot_width,
                    .extentY = viewport.extentY};
            }

            PPR_TEST_ASSERT(not grid.update(
                TimeSpan{}, snapshot, spatial_pass != nullptr, float2{1.0f, 1.0f}, 0u, ambient, spot_window, tuning));

            const auto prepare = [&](const PreRenderContext &context) -> std::error_code {
                PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.prepareBackgroundInputs(context, snapshot, viewport, scissor));
                PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.prepareBackground(context, snapshot, viewport, scissor));
                if (not background_only) {
                    PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.prepareGpuVisibility(context));
                }

                return {};
            };
            const auto draw = [&](const DrawContext &context) -> std::error_code {
                if (background_only or include_background) {
                    PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.renderBackground(context));
                }

                if (background_only) {
                    return {};
                }

                return bicubic_hrc_probes ? grid.renderGpuIndirect(context, false, *bicubic_hrc_probes)
                                          : grid.renderGpuIndirect(context);
            };
            DrawSubmission submission{"slab material", DrawCallback{draw}};
            submission.m_viewport = viewport;
            submission.m_scissor = scissor;
            PPR_TEST_ASSERT(not renderer.render(
                string_literal{std::in_place, "slab material readback"}, spatial_pass ? *spatial_pass : pass,
                {submission}, PreRenderCallback{prepare}));

            grid.notifyFrameSubmitted(renderer.lastSubmittedFenceValue());
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
            return readTexture(fixture.device(), *target);
        };

        const auto project = [&](const float3 world) {
            const float4 clip = float4{world.x, world.y, world.z, 1.0f} * snapshot.m_jittered_view_projection;
            return float3{
                (clip.x / clip.w + 1.0f) * viewport.extentX * 0.5f, (1.0f - clip.y / clip.w) * viewport.extentY * 0.5f,
                clip.z / clip.w};
        };
        const auto read_projected = [&](const TextureReadback &pixels, const float3 world, auto &value) {
            const float3 screen = project(world);
            const std::size_t offset = static_cast<u32>(screen.y) * pixels.m_row_pitch +
                                       static_cast<u32>(screen.x) * sizeof(value);
            std::memcpy(&value, pixels.m_bytes.data() + offset, sizeof(value));
        };
        const auto rgb = [&](const TextureReadback &pixels, const float3 world) {
            std::array<u16, 4u> half{};
            read_projected(pixels, world, half);
            return float3{halfToFloat(half[0u]), halfToFloat(half[1u]), halfToFloat(half[2u])};
        };
        const auto red_diffuse = [&](const TextureReadback &pixels, const float3 world) {
            const float3 value = rgb(pixels, world);
            return value.x - value.y;
        };

        const auto uniform = capture(0.0f, false);
        const auto written_depth = readTexture(fixture.device(), *depth);
        const auto front = rgb(uniform, float3{24.5f, 20.25f, 0.0f});
        const auto wall = rgb(uniform, float3{24.0f, 20.25f, 0.68f});
        PPR_TEST_ASSERT(front.x > front.y + 0.5f);
        PPR_TEST_ASSERT(wall.y > wall.x + 0.3f);

        // A checker field distinguishes the real slab's cubic and bilinear paths. The
        // red-minus-green front response cancels the gray specular contribution.
        constexpr std::array<float, 4u> means{0.25f, 0.75f, 1.25f, 2.0f};
        std::array<lighting::PackedCH, means.size()> checker{};
        for (u32 index = 0u; index < means.size(); ++index) {
            const auto packed = lighting::packCH(uniformCH(float3{means[index], means[index], means[index]}));
            PPR_TEST_ASSERT(packed.has_value());
            checker[index] = *packed;
        }

        Array<lighting::PackedCH> patterned(lighting::kFineCHRecordCount);
        for (u32 y = 0u; y < lighting::kFineCHEdge; ++y) {
            for (u32 x = 0u; x < lighting::kFineCHEdge; ++x) {
                patterned[y * lighting::kFineCHEdge + x] = checker[(y % 2u) * 2u + x % 2u];
            }
        }

        const float3 receiver{24.5f, 16.5f, 0.0f};
        const float3 screen = project(receiver);
        float receiver_depth{};
        read_projected(written_depth, receiver, receiver_depth);
        const float4 clip{
            (float(static_cast<u32>(screen.x)) + 0.5f) * 2.0f / float(raster) - 1.0f,
            1.0f - (float(static_cast<u32>(screen.y)) + 0.5f) * 2.0f / float(raster), receiver_depth, 1.0f};
        const float4 hit = clip * snapshot.m_invert_jittered_view_projection;
        const float2 position{hit.x / hit.w, hit.y / hit.w};
        const auto published = decodeDisplayProbes(patterned);
        const auto slab_reference = referenceSlabProbeCoefficient(published, 0u, position);
        const double slab_mean = slab_reference.m_value.x * kInvSqrtTwoPi;
        const double slab_mean_tolerance = slabDcHardwareTolerance(slab_reference).x * kInvSqrtTwoPi;
        const auto cubic_reference = referenceProbeSample(published, 0u, position);
        const double cubic_mean = cubic_reference.m_value.x * kInvSqrtTwoPi;
        const double cubic_tolerance = static_cast<double>(hardwareBound(
            static_cast<float>(cubic_reference.m_maximum.x - cubic_reference.m_minimum.x),
            static_cast<float>(cubic_mean)));
        PPR_TEST_ASSERT(std::abs(slab_mean - cubic_mean) > 0.01);
        PPR_TEST_ASSERT(std::abs(slab_mean - cubic_mean) > 2.0 * slab_mean_tolerance);

        const double uniform_response = static_cast<double>(red_diffuse(uniform, receiver));
        const auto cubic = capture(0.0f, false, nullptr, patterned);
        PPR_TEST_ASSERT(
            std::abs(static_cast<double>(red_diffuse(cubic, receiver)) - uniform_response * cubic_mean) <=
            0.003 + std::abs(uniform_response) * cubic_tolerance);

        const auto bilinear = capture(0.0f, false, nullptr, patterned, false, false, {}, false);
        // Retain the render/readback allowance and propagate only the DC filter
        // tolerance through the linear diffuse response.
        PPR_TEST_ASSERT(
            std::abs(static_cast<double>(red_diffuse(bilinear, receiver)) - uniform_response * slab_mean) <=
            0.003 + std::abs(uniform_response) * slab_mean_tolerance);

        // Positive tangent X on an outward -X wall is -Y, so it must face the
        // negative sine lobe. The red-minus-green channel cancels gray specular.
        const auto negative_y = capture(-0.75f, false);
        const auto positive_y = capture(0.75f, false);
        const float3 tangent_wall{24.0f, 24.0f, 0.68f};
        PPR_TEST_ASSERT(red_diffuse(negative_y, tangent_wall) > red_diffuse(positive_y, tangent_wall) + 0.25f);

        const float3 ambient{std::numbers::pi_v<float>};
        const auto with_fill = capture(0.0f, false, nullptr, {}, false, false, {}, std::nullopt, ambient);
        const auto fill_visibility = [&](const float3 point) {
            // Both inputs supply pi irradiance. Comparing at the same hit
            // cancels the view-dependent BRDF budget, including at a wall.
            const float hrc = red_diffuse(uniform, point);
            PPR_TEST_ASSERT(hrc > 0.4f);
            return (red_diffuse(with_fill, point) - hrc) / hrc;
        };

        const float3 convex_wall{24.078125f, 16.796875f, 0.65f};
        const float3 concave_wall{24.875f, 27.875f, 0.65f};
        const float3 flat_point{24.5f, 16.5f, 0.0f};

        const float convex = fill_visibility(convex_wall);
        const float concave = fill_visibility(concave_wall);
        const float flat = fill_visibility(flat_point);
        PPR_TEST_ASSERT(concave > 0.4f and concave < 0.83f * convex);
        PPR_TEST_ASSERT(flat > 0.94f and flat > convex);

        // The ambient fill retains contact occlusion at convex and concave
        // front contours and matches the wall at their join.
        const float3 full_front{20.0f, 18.0f, 0.0f};
        const float3 convex_front{24.155f, 16.845f, 0.0f};
        const float3 concave_front{24.895f, 27.895f, 0.0f};
        const float convex_response = fill_visibility(convex_front);
        const float concave_response = fill_visibility(concave_front);
        PPR_TEST_ASSERT(std::abs(fill_visibility(full_front) - flat) < 0.005f);
        PPR_TEST_ASSERT(std::abs(convex_response - (1.0f - 0.60f * 0.35f / 3.0f)) < 0.025f);
        PPR_TEST_ASSERT(std::abs(concave_response - (1.0f - 0.60f * 0.35f)) < 0.035f);

        const float3 join_wall{24.875f, 27.875f, 0.18f};
        float join_depth{};
        read_projected(written_depth, join_wall, join_depth);
        const float wall_z = model.m_origin.z +
                             snapshot.m_projection[3][2] / (join_depth - snapshot.m_projection[2][2]);
        PPR_TEST_ASSERT(wall_z > 0.0f and wall_z < 0.4f);

        const float wall_occlusion = 1.0f - fill_visibility(join_wall);
        const float at_join = 1.0f - wall_occlusion * 0.35f / (0.35f + 0.65f * wall_z);
        PPR_TEST_ASSERT(std::abs(at_join - concave_response) < 0.035f);

        for (const float3 &point: {full_front, convex_front, concave_front, join_wall}) {
            const float3 value = rgb(uniform, point);
            // Blue emission shares the gray specular term that green also receives.
            PPR_TEST_ASSERT(std::abs(value.z - value.y - 0.2f) < 0.003f);
        }

        const float3 cold = rgb(uniform, float3{22.5f, 18.5f, 0.0f});
        const float3 hot = rgb(uniform, float3{22.5f, 19.5f, 0.0f});
        const float3 hot_rim = rgb(uniform, float3{22.04f, 19.5f, 0.0f});
        PPR_TEST_ASSERT(hot.x - cold.x > 0.1f and hot.x - cold.x > hot.z - cold.z);
        PPR_TEST_ASSERT(close3(hot, hot_rim, 0.003f));

        const auto bake = capture(0.0f, true);
        const auto clear_depth = readTexture(fixture.device(), *depth);
        const float3 glass{22.5f, 22.5f, 0.0f};
        const float3 baked_artwork = rgb(bake, glass);
        const float3 open_receiver{17.0f, 18.4f, grid.backdropReceiverZ(0u)};
        const float3 rim_receiver{23.95f, 20.5f, grid.backdropReceiverZ(0u)};
        const float3 joined_receiver{20.0f, 18.0f, grid.backdropReceiverZ(0u)};
        const float open_artwork = rgb(bake, open_receiver).z;
        const float rim_artwork = rgb(bake, rim_receiver).z;
        const float joined_artwork = rgb(bake, joined_receiver).z;
        PPR_TEST_ASSERT(std::abs(open_artwork - 0.6f) <= 0.003f);
        PPR_TEST_ASSERT(std::abs(rim_artwork - open_artwork) < 0.003f);
        PPR_TEST_ASSERT(std::abs(joined_artwork - open_artwork) < 0.003f);

        const auto ambient_backdrop = capture(0.0f, true, nullptr, {}, false, false, {}, std::nullopt, ambient);
        const auto unoccluded = capture(
            0.0f, true, nullptr, {}, false, false, {.m_backdrop_occlusion = 0.0f}, std::nullopt, ambient);
        PPR_TEST_ASSERT(std::abs(rgb(unoccluded, joined_receiver).z - 1.2f) < 0.003f);

        // The solid join fully occludes the local corner. Three cells of separation
        // reduce the 0.60 contact strength tenfold on the far plane.
        const float far_contact = rgb(unoccluded, joined_receiver).z - rgb(ambient_backdrop, joined_receiver).z;
        PPR_TEST_ASSERT(std::abs(far_contact - 0.036f) < 0.004f);

        // The panes have identical display alpha. Only the absorbing pane
        // reduces ambient visibility, even when both are seen in the bake.
        const float3 clear_pane{16.5f, 15.5f, grid.backdropReceiverZ(0u)};
        const float3 absorbing_pane{18.5f, 15.5f, grid.backdropReceiverZ(0u)};
        PPR_TEST_ASSERT(close3(rgb(ambient_backdrop, clear_pane), rgb(unoccluded, clear_pane), 0.002f));
        PPR_TEST_ASSERT(rgb(ambient_backdrop, absorbing_pane).z < rgb(unoccluded, absorbing_pane).z - 0.005f);

        const float3 transmitted = rgb(uniform, glass);
        PPR_TEST_ASSERT(transmitted.z > 0.25f and close3(transmitted, baked_artwork, 0.003f));

        float glass_depth{}, background_depth{};
        read_projected(written_depth, glass, glass_depth);
        read_projected(clear_depth, glass, background_depth);
        PPR_TEST_ASSERT(background_depth == 1.0f and std::abs(glass_depth - project(glass).z) <= 1.0e-5f);

        // A spatial slab-only frame cannot rely on the background copy to
        // request the bake. Resolve its four glass samples against the same
        // independently read backdrop; the scene attachment starts black.
        texture.type = rhi::TextureType::Texture2DMS;
        texture.sampleCount = 4u;
        texture.sampleQuality = fixture.m_rhi->sceneMsaa4Capabilities().m_sample_quality;
        texture.usage = rhi::TextureUsage::DepthStencil;
        rhi::ComPtr<rhi::ITexture> spatial_depth{};
        PPR_TEST_ASSERT(
            not make_error_code(fixture.device().createTexture(texture, nullptr, spatial_depth.writeRef())));

        texture.format = rhi::Format::RGBA16Float;
        texture.usage = rhi::TextureUsage::RenderTarget;
        texture.defaultState = rhi::ResourceState::RenderTarget;
        rhi::ComPtr<rhi::ITexture> spatial_color{};
        PPR_TEST_ASSERT(
            not make_error_code(fixture.device().createTexture(texture, nullptr, spatial_color.writeRef())));

        const auto spatial_color_view = defaultView(spatial_color);
        const auto spatial_depth_view = defaultView(spatial_depth);
        auto spatial_attachment = color;
        spatial_attachment.view = spatial_color_view.get();
        spatial_attachment.resolveTarget = color_view.get();
        auto spatial_depth_attachment = depth_attachment;
        spatial_depth_attachment.view = spatial_depth_view.get();
        const rhi::RenderPassDesc spatial_pass{
            .colorAttachments = &spatial_attachment,
            .colorAttachmentCount = 1u,
            .depthStencilAttachment = &spatial_depth_attachment};
        const auto spatial = capture(0.0f, false, &spatial_pass);
        PPR_TEST_ASSERT(close3(rgb(spatial, glass), baked_artwork, 0.003f));

        const auto spatial_background = capture(0.0f, true, &spatial_pass);
        PPR_TEST_ASSERT(std::abs(rgb(spatial_background, open_receiver).z - open_artwork) < 0.003f);
        PPR_TEST_ASSERT(std::abs(rgb(spatial_background, rim_receiver).z - rim_artwork) < 0.01f);
        PPR_TEST_ASSERT(std::abs(rgb(spatial_background, joined_receiver).z - joined_artwork) < 0.01f);

        model.m_origin = float3{18.0f, 24.0f, -5.0f};
        model.m_z_near = 2.0f;
        model.m_z_far = 20.0f;
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, raster, raster}});
        snapshot = camera.getSnapshot();
        const auto apron = capture(0.0f, false, nullptr, {}, true);
        const auto apron_depth = readTexture(fixture.device(), *depth);

        // Coverage on the air side is still at Z=0, including where two
        // boundary duals share an edge. Zero ARH height keeps the former edge.
        const auto slab_depth = [&](const float x, const float y) {
            float value{};
            read_projected(apron_depth, float3{x, y, 0.0f}, value);
            return value;
        };
        const float front_depth = slab_depth(16.29f, 24.0f);
        for (const float y: {23.49f, 23.5f, 23.51f, 24.49f, 24.5f, 24.51f}) {
            PPR_TEST_ASSERT(std::abs(slab_depth(15.991f, y) - front_depth) < 1.0e-5f);
            PPR_TEST_ASSERT(slab_depth(15.970f, y) == 1.0f);
            PPR_TEST_ASSERT(std::abs(slab_depth(17.955f, y) - front_depth) < 1.0e-5f);
            PPR_TEST_ASSERT(slab_depth(17.890f, y) == 1.0f);
            PPR_TEST_ASSERT(slab_depth(17.5f, y) == 1.0f);
            PPR_TEST_ASSERT(slab_depth(20.009f, y) == 1.0f);

            // Blue artwork must only show through at the narrow outer AA
            // band, so it cannot wash the chip out across its full width.
            const float inside = rgb(apron, float3{18.003f, y, 0.0f}).z;
            const float just_outside = rgb(apron, float3{17.997f, y, 0.0f}).z;
            PPR_TEST_ASSERT(std::abs(inside - just_outside) < 0.025f);

            float previous = just_outside;
            for (const float x: {17.990f, 17.980f, 17.970f, 17.950f, 17.930f, 17.910f}) {
                const float value = rgb(apron, float3{x, y, 0.0f}).z;
                PPR_TEST_ASSERT(value + 0.003f >= previous);
                previous = value;
            }

            const float near_tip = rgb(apron, float3{17.920f, y, 0.0f}).z;
            const float clear = rgb(apron, float3{17.890f, y, 0.0f}).z;
            PPR_TEST_ASSERT(std::abs(near_tip - inside) < 0.025f);
            PPR_TEST_ASSERT(clear > previous + 0.25f);
        }

        for (const float seam: {23.5f, 24.5f}) {
            const float blue_below = rgb(apron, float3{17.974f, seam - 0.01f, 0.0f}).z;
            const float blue_above = rgb(apron, float3{17.974f, seam + 0.01f, 0.0f}).z;
            PPR_TEST_ASSERT(std::abs(blue_below - blue_above) < 0.025f);
        }

        std::ignore = capture(0.0f, false, nullptr, {}, true, false, {.m_rim_reach = 0.0f});
        const auto no_rim_depth = readTexture(fixture.device(), *depth);
        float former_rim{}, still_solid{};
        read_projected(no_rim_depth, float3{17.955f, 24.0f, 0.0f}, former_rim);
        read_projected(no_rim_depth, float3{16.29f, 24.0f, 0.0f}, still_solid);
        PPR_TEST_ASSERT(former_rim == 1.0f and std::abs(still_solid - front_depth) < 1.0e-5f);

        // The metal has no diffuse lobe and the probe field contributes no
        // radiance. Moving the camera must move the bright spot off this hit.
        const auto dark = lighting::packCH(uniformCH(float3{0.0f, 0.0f, 0.0f}));
        PPR_TEST_ASSERT(dark.has_value());
        const Array<lighting::PackedCH> dark_probes(lighting::kFineCHRecordCount, *dark);
        const float3 metal{21.5f, 23.5f, 0.0f};

        model.m_origin = float3{21.5f, 23.5f, -16.0f};
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, raster, raster}});
        snapshot = camera.getSnapshot();
        const auto lit = capture(0.0f, false, nullptr, dark_probes, false, true);
        const float3 centred = rgb(lit, metal);
        PPR_TEST_ASSERT(centred.x > 0.07f and centred.x < 0.14f);
        PPR_TEST_ASSERT(centred.x > 3.0f * centred.y and centred.z < 0.001f);

        const auto headlight_off = capture(
            0.0f, false, nullptr, dark_probes, false, true, {.m_headlight_strength = 0.0f});
        PPR_TEST_ASSERT(close3(rgb(headlight_off, metal), float3{zero_v}, 0.0001f));

        const float3 dielectric = rgb(lit, float3{21.5f, 24.5f, 0.0f});
        PPR_TEST_ASSERT(dielectric.x > 0.001f and dielectric.x < centred.x);
        PPR_TEST_ASSERT(close3(dielectric, float3{dielectric.x, dielectric.x, dielectric.x}, 0.0002f));

        const auto lit_bake = capture(0.0f, true, nullptr, dark_probes, false, true);
        const auto halo = rgb(lit_bake, glass);
        PPR_TEST_ASSERT(halo.z > 0.0003f and halo.z < 0.002f);
        PPR_TEST_ASSERT(close3(rgb(lit, glass), halo, 0.001f));

        const float3 black_glass{21.5f, 25.5f, 0.0f};
        model.m_origin.y = 25.0f;
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, raster, raster}});
        snapshot = camera.getSnapshot();
        const auto lit_glass = capture(0.0f, false, nullptr, dark_probes, false, true);
        const auto behind_glass = capture(0.0f, true, nullptr, dark_probes, false, true);
        const float3 specular = rgb(lit_glass, black_glass) - rgb(behind_glass, black_glass) * (127.0f / 255.0f);
        PPR_TEST_ASSERT(specular.x > 0.0015f and specular.x < 0.006f);
        PPR_TEST_ASSERT(close3(specular, float3{specular.x, specular.x, specular.x}, 0.001f));

        // Compare the same physical raster hit on the beam's falloff before
        // and after an integer sample-grid translation. Integer offsets
        // isolate the beam's displacement from changes to the hit's position.
        model.m_origin = float3{18.0f, 23.5f, -16.0f};
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, raster, raster}});
        snapshot = camera.getSnapshot();
        const auto falloff = rgb(capture(0.0f, false, nullptr, dark_probes, false, true), metal);

        const std::array offsets{float2{32.0f, -16.0f}};
        camera.setJitterSamples(CameraJitterSamples{std::span<const float2>{offsets}});
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, raster, raster}});
        snapshot = camera.getSnapshot();
        const auto translated = rgb(capture(0.0f, false, nullptr, dark_probes, false, true), metal);
        PPR_TEST_ASSERT(falloff.x > 0.11f * centred.x and falloff.x < 0.18f * centred.x);
        PPR_TEST_ASSERT(close3(falloff, translated, 0.001f));

        camera.setJitterSamples(std::nullopt);
        model.m_origin.x = 16.0f;
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, raster, raster}});
        snapshot = camera.getSnapshot();
        const float3 outer = rgb(capture(0.0f, false, nullptr, dark_probes, false, true), metal);
        PPR_TEST_ASSERT(outer.x > 0.0005f and outer.x < 0.2f * falloff.x);

        // At the saved Hollows distance, rough terrain should pick up only
        // a trace of light, even with no probe lighting.
        const float3 rough_terrain{22.5f, 24.5f, 0.0f};
        model.m_origin = float3{rough_terrain.x, rough_terrain.y, -206.0f};
        model.m_z_far = 400.0f;
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, raster, raster}});
        snapshot = camera.getSnapshot();
        const auto far_terrain = rgb(capture(0.0f, false, nullptr, dark_probes, false, true), rough_terrain);
        PPR_TEST_ASSERT(far_terrain.x > 0.0005f and far_terrain.x < 0.006f);

        // The orthographic camera's origin is at the corner of the image.
        // A camera spotlight should reach the centre of its view as well.
        CameraModel ortho_model{};
        ortho_model.m_camera_mode = ECameraProjection::orthographic;
        ortho_model.m_ortho_scale = 0.02f;
        const float half_view = 0.5f * raster * ortho_model.m_ortho_scale;
        ortho_model.m_origin = float3{rough_terrain.x - half_view, rough_terrain.y - half_view, -0.5f};
        Camera ortho{ECameraProjection::orthographic};
        ortho.updateModel(TimeSpan{}, ortho_model, Viewport{PixelRect{0, 0, raster, raster}});
        snapshot = ortho.getSnapshot();
        const auto ortho_terrain = rgb(capture(0.0f, false, nullptr, dark_probes, false, true), rough_terrain);
        PPR_TEST_ASSERT(close3(ortho_terrain, far_terrain, 0.0002f));

        // The beam uses the visible width in a rectangular raster with horizontal padding.
        constexpr i32 wide_height = raster / 2;
        viewport = rhi::Viewport::fromSize(float(raster), float(wide_height));
        scissor = rhi::ScissorRect::fromSize(raster, wide_height);
        camera_spot_width = 560.0f;
        const Viewport wide{PixelRect{0, 0, raster, wide_height}};

        // At the same viewing angle a narrower visible span rolls off faster.
        model.m_origin = float3{14.0f, 23.5f, -16.0f};
        camera.updateModel(TimeSpan{}, model, wide);
        snapshot = camera.getSnapshot();
        const auto padded = rgb(capture(0.0f, false, nullptr, dark_probes, false, true), metal);

        camera_spot_width = float(raster);
        const auto unpadded = rgb(capture(0.0f, false, nullptr, dark_probes, false, true), metal);
        PPR_TEST_ASSERT(padded.x > 0.0005f and padded.x < 0.55f * unpadded.x);

        // A visible backing-raster hit beyond 85% of the window width gets no direct light.
        camera_spot_width = 220.0f;
        const auto outside = rgb(capture(0.0f, false, nullptr, dark_probes, false, true), metal);
        PPR_TEST_ASSERT(close3(outside, float3{zero_v}, 0.0001f));
    };

    // ------------------------------------------------------------------
    // categorical material draws
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (categorical_base_color_normal_bombing_and_period_contracts) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        Renderer renderer{};
        PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not grid.shutdown());
            PPR_TEST_ASSERT(not renderer.shutdown());
        };

        const auto red = makeConstantImage(float4{1.0f, 0.0f, 0.0f, 1.0f});
        const auto green = makeConstantImage(float4{0.0f, 1.0f, 0.0f, 1.0f});
        const auto normal_x = makeConstantImage(float4{0.725f, 0.5f, 0.9465f, 1.0f});
        const auto normal_y = makeConstantImage(float4{0.5f, 0.725f, 0.9465f, 1.0f});
        const auto normal_neg_x = makeConstantImage(float4{0.275f, 0.5f, 0.9465f, 1.0f});

        const auto visual = [](const u32 id, const u32 texture, const u32 normal, const float period) {
            GridTerrainVisual value{};
            value.m_material_id = id;
            value.m_color_rgba = 0xffff'ffffu;
            value.m_texture_index = texture;
            value.m_texture_period_m = period;
            value.m_normal_texture_index = normal;
            value.m_normal_scale = 2.0f;
            value.m_ior = 1.5f;
            value.m_roughness = 0.4f;
            value.m_opacity = 1.0f;
            return value;
        };

        GridStagedFrame stage{};
        stage.m_world_edge = WorldLightingPass::kWorldEdge;
        stage.m_cell_size_m = 1.0f;
        stage.m_content_fingerprint = 7u;
        stage.m_terrain_images = {red, green, normal_x, normal_y, normal_neg_x};
        stage.m_terrain_visuals = {
            visual(1u, 0u, 0xffff'ffffu, 1.0f),
            visual(2u, 1u, 0xffff'ffffu, 1.0f),
            visual(3u, 0u, 2u, 1.0f),
            visual(4u, 0u, 3u, 1.0f),
            visual(5u, 0u, 4u, 1.0f),
            visual(6u, 0u, 0xffff'ffffu, 2.0f),
        };
        stage.m_tiles.push_back(
            GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 0u});

        PPR_TEST_ASSERT(not grid.stageWorldCandidate(7u, 7u, stage));
        bool prepared = false;
        for (u32 step = 0u; step < 32u and not prepared; ++step) {
            const auto progress = grid.advanceWorldCandidate(fixture.device(), renderer.completedFenceValue(), 8u);
            PPR_TEST_ASSERT(progress.has_value());
            prepared = *progress;
        }

        PPR_TEST_ASSERT(prepared);
        PPR_TEST_ASSERT(not grid.activateWorldCandidate(7u, 7u, 7u));

        CameraModel model{};
        model.m_camera_mode = ECameraProjection::orthographic;
        model.m_origin = float3{-0.5f, 0.0f, -0.5f};
        model.m_ortho_scale = 1.0f;
        Camera camera{ECameraProjection::orthographic};
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, 4, 4}});
        PPR_TEST_ASSERT(not grid.update(TimeSpan{}, camera.getSnapshot(), false));

        rhi::TextureDesc target_description{};
        target_description.type = rhi::TextureType::Texture2D;
        target_description.size = {.width = 4u, .height = 4u, .depth = 1u};
        target_description.arrayLength = 1u;
        target_description.mipCount = 1u;
        target_description.format = rhi::Format::RGBA16Float;
        target_description.memoryType = rhi::MemoryType::DeviceLocal;
        target_description.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::ShaderResource));
        target_description.defaultState = rhi::ResourceState::RenderTarget;
        rhi::ComPtr<rhi::ITexture> target{};
        PPR_TEST_ASSERT(
            not make_error_code(fixture.device().createTexture(target_description, nullptr, target.writeRef())));
        const auto viewport = rhi::Viewport::fromSize(4.0f, 4.0f);
        const auto scissor = rhi::ScissorRect::fromSize(4u, 4u);
        const auto draw = [&](const DrawContext &context) -> std::error_code { return grid.render(context); };
        DrawSubmission submission{"grid categorical palette", DrawCallback{draw}};
        submission.m_viewport = viewport;
        submission.m_scissor = scissor;
        PPR_TEST_ASSERT(not renderer.renderToTexture(*target, {submission}));
        grid.notifyFrameSubmitted(renderer.lastSubmittedFenceValue());
        PPR_TEST_ASSERT(not renderer.waitOnHost());

        auto *const palette = grid.terrainPaletteForTest();
        auto *const descriptors = grid.textureDescriptorsForTest();
        PPR_TEST_ASSERT(palette != nullptr and descriptors != nullptr);

        const auto make_case = [](const float2 fine, const float2 gradient_x, const float2 gradient_y,
                                   const float period, const u32 material) {
            CategoricalCase value{};
            value.m_fine = fine;
            value.m_gradient_x = gradient_x;
            value.m_gradient_y = gradient_y;
            value.m_period = period;
            value.m_cell_size = 1.0f;
            value.m_material = material;
            return value;
        };
        const std::array<CategoricalCase, 7u> cases{
            make_case(float2{0.25f, 0.25f}, float2{0.01f, 0.02f}, float2{0.03f, 0.04f}, 1.0f, 1u),
            make_case(float2{0.75f, 0.75f}, float2{0.01f, 0.02f}, float2{0.03f, 0.04f}, 1.0f, 1u),
            make_case(float2{0.25f, 0.25f}, float2{0.01f, 0.02f}, float2{0.03f, 0.04f}, 1.0f, 2u),
            make_case(float2{0.25f, 0.25f}, float2{0.01f, 0.02f}, float2{0.03f, 0.04f}, 1.0f, 3u),
            make_case(float2{0.25f, 0.25f}, float2{0.01f, 0.02f}, float2{0.03f, 0.04f}, 1.0f, 4u),
            make_case(float2{0.25f, 0.25f}, float2{0.01f, 0.02f}, float2{0.03f, 0.04f}, 1.0f, 5u),
            make_case(float2{0.25f, 0.25f}, float2{0.01f, 0.02f}, float2{0.03f, 0.04f}, 2.0f, 6u),
        };

        const auto detail = runCategoricalProbe(
            fixture, cases, palette, descriptors, grid.terrainSamplerHandleForTest());
        PPR_TEST_ASSERT(detail.size() == cases.size() * 8u);
        const auto field = [&](const u32 index, const u32 slot) { return detail[index * 8u + slot]; };

        const auto base0 = field(0u, 0u);
        const auto raw0 = field(0u, 1u);
        const auto weights0 = field(0u, 2u);
        const auto mean0 = field(0u, 7u);
        PPR_TEST_ASSERT(float(base0.x) > 0.8f and float(base0.y) < 0.1f and float(base0.z) < 0.1f);
        PPR_TEST_ASSERT(float(field(2u, 0u).y) > 0.8f and float(field(2u, 0u).x) < 0.1f);

        const float3 raw_rgb{raw0.x, raw0.y, raw0.z};
        const float3 mean_rgb{mean0.x, mean0.y, mean0.z};
        const float3 weights{weights0.x, weights0.y, weights0.z};
        const float3 expected = float3{
            std::clamp(mean_rgb.x + (raw_rgb.x - mean_rgb.x) / std::sqrt(dot(weights, weights)), 0.0f, 1.0f),
            std::clamp(mean_rgb.y + (raw_rgb.y - mean_rgb.y) / std::sqrt(dot(weights, weights)), 0.0f, 1.0f),
            std::clamp(mean_rgb.z + (raw_rgb.z - mean_rgb.z) / std::sqrt(dot(weights, weights)), 0.0f, 1.0f)};
        PPR_TEST_ASSERT(close3(float3{base0.x, base0.y, base0.z}, expected, 1.0e-4f));

        const auto cpu_patches = texturePatchesCpu(float2{0.25f, 0.25f});
        const auto uv01 = field(0u, 3u);
        const auto uv2_normal = field(0u, 4u);
        PPR_TEST_ASSERT(
            close3(float3{uv01.x, uv01.y, 0.0f}, float3{cpu_patches.m_uv0.x, cpu_patches.m_uv0.y, 0.0f}, 1.0e-5f));
        PPR_TEST_ASSERT(
            close3(float3{uv01.z, uv01.w, 0.0f}, float3{cpu_patches.m_uv1.x, cpu_patches.m_uv1.y, 0.0f}, 1.0e-5f));
        PPR_TEST_ASSERT(close3(
            float3{uv2_normal.x, uv2_normal.y, 0.0f}, float3{cpu_patches.m_uv2.x, cpu_patches.m_uv2.y, 0.0f}, 1.0e-5f));
        PPR_TEST_ASSERT(close3(
            float3{weights0.x, weights0.y, weights0.z},
            float3{cpu_patches.m_weights.x, cpu_patches.m_weights.y, cpu_patches.m_weights.z}, 1.0e-5f));
        PPR_TEST_ASSERT(
            std::abs(float(field(1u, 3u).x) - float(field(0u, 3u).x)) > 1.0e-3f or
            std::abs(float(field(1u, 3u).y) - float(field(0u, 3u).y)) > 1.0e-3f);

        const auto normal_x_result = field(3u, 4u);
        const auto normal_y_result = field(4u, 4u);
        const auto normal_neg_x_result = field(5u, 4u);
        PPR_TEST_ASSERT(float(normal_x_result.z) > 0.3f and std::abs(float(normal_x_result.w)) < 0.1f);
        PPR_TEST_ASSERT(float(normal_y_result.w) > 0.3f and std::abs(float(normal_y_result.z)) < 0.1f);
        PPR_TEST_ASSERT(float(normal_neg_x_result.z) < -0.3f);

        const float expected_gradient = 0.01f / 1.0f;
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL categorical detail5=({:.6f},{:.6f},{:.6f},{:.6f}) detail6=({:.6f},{:.6f},"
                "{:.6f},{:.6f})",
                float(field(0u, 5u).x), float(field(0u, 5u).y), float(field(0u, 5u).z), float(field(0u, 5u).w),
                float(field(0u, 6u).x), float(field(0u, 6u).y), float(field(0u, 6u).z), float(field(0u, 6u).w)));
        PPR_TEST_ASSERT(std::abs(float(field(0u, 5u).y) - expected_gradient) <= 1.0e-6f);
        PPR_TEST_ASSERT(std::abs(float(field(0u, 5u).z) - 0.02f) <= 1.0e-6f);
        PPR_TEST_ASSERT(std::abs(float(field(6u, 5u).y) - 0.01f / 2.0f) <= 1.0e-6f);

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL categorical base=({:.4f},{:.4f},{:.4f}) normal_x={:.4f} normal_y={:.4f} "
                "uv_gradient={:.6f} period2_gradient={:.6f}",
                float(base0.x), float(base0.y), float(base0.z), float(normal_x_result.z), float(normal_y_result.w),
                float(field(0u, 5u).y), float(field(6u, 5u).y)));
    };

    PPR_UNIT_TEST (gas_uses_nonzero_ch_angular_mean_and_alpha_composition) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        Renderer renderer{};
        PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not grid.shutdown());
            PPR_TEST_ASSERT(not renderer.shutdown());
        };

        GridTerrainVisual gas_visual{};
        gas_visual.m_material_id = 1u;
        gas_visual.m_color_rgba = 0x00ff00ffu;
        gas_visual.m_ior = 1.5f;
        gas_visual.m_roughness = 0.5f;
        gas_visual.m_opacity = 1.0f;

        std::array<GridParticleMetadataRow, 1u> rows{};
        rows[0].m_id_low = 1u;
        rows[0].m_source_row = 0xffff'ffffu;
        rows[0].m_gas_x = 1.5f;
        rows[0].m_gas_y = 2.5f;
        rows[0].m_radius = 1.0f;
        const auto material_temperature = lighting::packCell(1u, 0.0);
        PPR_TEST_ASSERT(material_temperature.has_value());
        rows[0].m_material_temperature = *material_temperature;
        const auto metadata = prepareGridParticleMetadata(fixture.device(), rows, 0u, 1.0, 1u);
        PPR_TEST_ASSERT(metadata.has_value());

        GridParticleGpuView view{};
        view.m_numerical = makeBuffer(
            fixture.device(), kGridParticleNumericalStride, kGridParticleNumericalStride, nullptr);
        view.m_readonly = makeBuffer(
            fixture.device(), kGridParticleReadonlyStride, kGridParticleReadonlyStride, nullptr);
        view.m_metadata = *metadata;
        view.m_live_epoch = std::make_shared<std::atomic<u64>>(1u);
        view.m_world = grid.activeWorldIdentity();
        view.m_layout = kGridParticleNumericalLayout;
        view.m_stride = kGridParticleNumericalStride;
        view.m_readonly_stride = kGridParticleReadonlyStride;
        view.m_origin = 3.0;
        view.m_device_epoch = 1u;
        view.m_publication = 1u;
        view.m_terrain_revision = 1u;
        view.m_joint_tick = 1u;

        GridStagedFrame stage{};
        stage.m_world_edge = WorldLightingPass::kWorldEdge;
        stage.m_cell_size_m = 1.0f;
        stage.m_terrain_visuals = {gas_visual};
        stage.m_tiles.push_back(
            GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 0u});
        stage.m_gpu_particles = view;
        PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));
        PPR_TEST_ASSERT(not grid.applyGpuParticleView(view));

        Array<u32> resolved(static_cast<std::size_t>(WorldLightingPass::kCellCount), 0u);
        auto resolved_buffer = makeBuffer(
            fixture.device(), resolved.size() * sizeof(u32), sizeof(u32), resolved.data());
        const auto make_ch = [&](const float3 radiance) {
            Array<lighting::PackedCH> records(lighting::kFineCHRecordCount);
            const auto packed = lighting::packCH(uniformCH(radiance));
            PPR_TEST_ASSERT(packed.has_value());
            for (auto &record: records)
                record = *packed;
            return DisplayCHTest::upload(fixture.device(), records);
        };

        CameraModel model{};
        model.m_camera_mode = ECameraProjection::orthographic;
        model.m_origin = float3{-0.5f, 0.0f, -0.5f};
        model.m_ortho_scale = 1.0f;
        Camera camera{ECameraProjection::orthographic};
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, 4, 4}});
        const auto snapshot = camera.getSnapshot();

        rhi::TextureDesc target_description{};
        target_description.type = rhi::TextureType::Texture2D;
        target_description.size = {.width = 4u, .height = 4u, .depth = 1u};
        target_description.arrayLength = 1u;
        target_description.mipCount = 1u;
        target_description.format = rhi::Format::RGBA16Float;
        target_description.memoryType = rhi::MemoryType::DeviceLocal;
        target_description.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::CopySource));
        target_description.defaultState = rhi::ResourceState::RenderTarget;
        rhi::ComPtr<rhi::ITexture> target{};
        PPR_TEST_ASSERT(
            not make_error_code(fixture.device().createTexture(target_description, nullptr, target.writeRef())));
        const auto viewport = rhi::Viewport::fromSize(4.0f, 4.0f);
        const auto scissor = rhi::ScissorRect::fromSize(4u, 4u);

        const auto capture = [&](DisplayCHTest::Field fine_ch) {
            PPR_TEST_ASSERT(
                not grid.setLightingBuffersForTest(resolved_buffer, std::move(fine_ch.m_dc), std::move(fine_ch.m_ac)));
            PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot, false));
            const auto prepare = [&](const PreRenderContext &context) -> std::error_code {
                PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.prepareGpuParticles(context));
                return grid.prepareParticleSurface(context, snapshot, viewport, scissor);
            };
            const auto draw = [&](const DrawContext &context) -> std::error_code {
                if (const auto ec = grid.render(context))
                    return ec;
                return grid.renderParticles(context);
            };
            DrawSubmission submission{"grid gas CH", DrawCallback{draw}};
            submission.m_viewport = viewport;
            submission.m_scissor = scissor;
            PPR_TEST_ASSERT(not renderer.renderToTexture(*target, {submission}, {}, PreRenderCallback{prepare}));
            grid.notifyFrameSubmitted(renderer.lastSubmittedFenceValue());
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            const auto readback = readTexture(fixture.device(), *target);
            const auto *const words = reinterpret_cast<const u16 *>(
                readback.m_bytes.data() + static_cast<std::size_t>(1u) * readback.m_row_pitch + 1u * 8u);
            std::array<float, 4u> pixel{};
            for (u32 channel = 0u; channel < 4u; ++channel)
                pixel[channel] = halfToFloat(words[channel]);
            return pixel;
        };

        const auto lit = capture(make_ch(float3{0.5f, 0.25f, 0.75f}));
        const auto dark = capture(make_ch(float3{0.0f, 0.0f, 0.0f}));
        // The cold-start render is exactly the clear color attenuated by the gas
        // opacity, so it recovers alpha without guessing the mask's mip level.
        const float alpha = 1.0f - dark[0] / 0.1f;
        const std::array<float, 3u> expected{
            0.1f * (1.0f - alpha), 0.25f * alpha + 0.1f * (1.0f - alpha), 0.2f * (1.0f - alpha)};
        PPR_TEST_ASSERT(alpha > 0.5f and alpha < 0.9f);
        PPR_TEST_ASSERT(std::abs(lit[0] - expected[0]) <= 0.01f);
        PPR_TEST_ASSERT(std::abs(lit[1] - expected[1]) <= 0.01f);
        PPR_TEST_ASSERT(std::abs(lit[2] - expected[2]) <= 0.01f);
        PPR_TEST_ASSERT(lit[3] > 0.9f);
        PPR_TEST_ASSERT(dark[3] > 0.9f);
        PPR_TEST_ASSERT(lit[1] > dark[1] + 0.1f);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL gas lit=({:.4f},{:.4f},{:.4f},{:.4f}) dark=({:.4f},{:.4f},{:.4f},{:.4f}) "
                "alpha={:.4f} instances={} draws={}",
                lit[0], lit[1], lit[2], lit[3], dark[0], dark[1], dark[2], dark[3], alpha,
                grid.observations().m_particle_instances, grid.observations().m_draw_commands));
    };

    PPR_UNIT_TEST (categorical_view_vector_matches_the_literal_grid_frame_path) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        Renderer renderer{};
        PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not grid.shutdown());
            PPR_TEST_ASSERT(not renderer.shutdown());
        };

        GridTerrainVisual visual{};
        visual.m_material_id = 1u;
        visual.m_color_rgba = 0xffffffffu;
        visual.m_ior = 1.5f;
        visual.m_roughness = 0.5f;
        visual.m_metallic = 0.0f;
        visual.m_opacity = 1.0f;
        GridStagedFrame stage{};
        stage.m_world_edge = WorldLightingPass::kWorldEdge;
        stage.m_cell_size_m = 1.0f;
        stage.m_terrain_visuals = {visual};
        stage.m_tiles.push_back(
            GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 0u});
        PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));

        Array<u32> resolved(static_cast<std::size_t>(WorldLightingPass::kCellCount), 1u);
        auto resolved_buffer = makeBuffer(
            fixture.device(), resolved.size() * sizeof(u32), sizeof(u32), resolved.data());
        const auto make_ch = [&](const lighting::CH &ch) {
            Array<lighting::PackedCH> records(lighting::kFineCHRecordCount);
            const auto packed = lighting::packCH(ch);
            PPR_TEST_ASSERT(packed.has_value());
            for (auto &record: records)
                record = *packed;
            return DisplayCHTest::upload(fixture.device(), records);
        };

        rhi::TextureDesc target_description{};
        target_description.type = rhi::TextureType::Texture2D;
        target_description.size = {.width = 1u, .height = 1u, .depth = 1u};
        target_description.arrayLength = 1u;
        target_description.mipCount = 1u;
        target_description.format = rhi::Format::RGBA16Float;
        target_description.memoryType = rhi::MemoryType::DeviceLocal;
        target_description.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::CopySource));
        target_description.defaultState = rhi::ResourceState::RenderTarget;
        rhi::ComPtr<rhi::ITexture> target{};
        PPR_TEST_ASSERT(
            not make_error_code(fixture.device().createTexture(target_description, nullptr, target.writeRef())));
        const auto viewport = rhi::Viewport::fromSize(1.0f, 1.0f);
        const auto scissor = rhi::ScissorRect::fromSize(1u, 1u);

        const auto render_pixel = [&](const CameraSnapshot &snapshot, const lighting::CH &ch) {
            auto field = make_ch(ch);
            PPR_TEST_ASSERT(
                not grid.setLightingBuffersForTest(resolved_buffer, std::move(field.m_dc), std::move(field.m_ac)));
            PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot, false));
            const auto draw = [&](const DrawContext &context) -> std::error_code { return grid.render(context); };
            DrawSubmission submission{"categorical view", DrawCallback{draw}};
            submission.m_viewport = viewport;
            submission.m_scissor = scissor;
            PPR_TEST_ASSERT(not renderer.renderToTexture(*target, {submission}));
            grid.notifyFrameSubmitted(renderer.lastSubmittedFenceValue());
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            const auto readback = readTexture(fixture.device(), *target);
            const auto *const words = reinterpret_cast<const u16 *>(readback.m_bytes.data());
            std::array<double, 4u> result{};
            for (u32 channel = 0u; channel < 4u; ++channel)
                result[channel] = static_cast<double>(halfToFloat(words[channel]));
            return result;
        };

        // --------------------------------------------------------------
        // orthographic default camera: V = -forward, flat normal NoV = 1e-5
        // --------------------------------------------------------------
        CameraModel ortho_model{};
        ortho_model.m_camera_mode = ECameraProjection::orthographic;
        ortho_model.m_origin = float3{0.0f, 0.0f, -0.5f};
        ortho_model.m_ortho_scale = 1.0f;
        Camera ortho_camera{ECameraProjection::orthographic};
        ortho_camera.updateModel(TimeSpan{}, ortho_model, Viewport{PixelRect{0, 0, 1, 1}});
        const auto ortho_snapshot = ortho_camera.getSnapshot();
        const double ortho_n_dot_v = std::max(static_cast<double>(ortho_snapshot.m_forward.z) * -1.0, 1.0e-5);
        const lighting::CH ortho_ch = uniformCH(float3{0.5f, 0.5f, 0.5f});
        const auto ortho_pixel = render_pixel(ortho_snapshot, ortho_ch);
        const auto lut = readTexture(fixture.device(), *grid.brdfLutForTest());
        const auto literal_pair = sampleLutCpu(lut, ortho_n_dot_v, 0.5);
        const double f0 = 0.04;
        const double fresnel = f0 + (std::max(1.0 - 0.5, f0) - f0) * std::pow(1.0 - ortho_n_dot_v, 5.0);
        const double energy = 1.0 + f0 * (1.0 / std::max(literal_pair[1], 1.0e-5) - 1.0);
        const double k_s = std::max(0.0, (literal_pair[0] * (1.0 - f0) + literal_pair[1] * f0) * energy);
        // The surface response gives the diffuse lobe only what the integrated
        // specular lobe does not reflect, so the mirror carries the same budget.
        const double literal_budget = std::clamp(1.0 - std::clamp(k_s, 0.0, 1.0), 0.0, 1.0);
        const double literal_channels = (1.0 - fresnel) * 0.5 * literal_budget + k_s * 0.5;
        const auto wrong_pair = sampleLutCpu(lut, 1.0, 0.5);
        const double wrong_fresnel = f0;
        const double wrong_energy = 1.0 + f0 * (1.0 / std::max(wrong_pair[1], 1.0e-5) - 1.0);
        const double wrong_k_s = std::max(0.0, (wrong_pair[0] * (1.0 - f0) + wrong_pair[1] * f0) * wrong_energy);
        const double wrong_budget = std::clamp(1.0 - std::clamp(wrong_k_s, 0.0, 1.0), 0.0, 1.0);
        const double wrong_channels = (1.0 - wrong_fresnel) * 0.5 * wrong_budget + wrong_k_s * 0.5;
        for (u32 channel = 0u; channel < 3u; ++channel) {
            PPR_TEST_ASSERT(std::abs(ortho_pixel[channel] - literal_channels) <= 0.03);
        }
        PPR_TEST_ASSERT(std::abs(literal_channels - wrong_channels) > 0.1);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL ortho_end_to_end pixel=({:.4f},{:.4f},{:.4f}) literal={:.4f} wrong={:.4f} "
                "NoV={:.6f} diffuse={:.4f}",
                ortho_pixel[0], ortho_pixel[1], ortho_pixel[2], literal_channels, wrong_channels, ortho_n_dot_v,
                (1.0 - fresnel) * 0.5));

        // --------------------------------------------------------------
        // perspective tilted camera: centre ray hits (0.5,0.5,0); literal
        // eye=origin must be distinguished from the old origin+forward eye.
        // --------------------------------------------------------------
        CameraModel perspective_model{};
        perspective_model.m_camera_mode = ECameraProjection::perspective;
        perspective_model.m_origin = float3{0.0f, 0.0f, 0.5f};
        perspective_model.m_basis = Quaternion::rotate(math::axis_z, normalize(float3{1.0f, 1.0f, -1.0f}));
        Camera perspective_camera{ECameraProjection::perspective};
        perspective_camera.updateModel(TimeSpan{}, perspective_model, Viewport{PixelRect{0, 0, 1, 1}});
        const auto perspective_snapshot = perspective_camera.getSnapshot();
        const double t = -static_cast<double>(perspective_snapshot.m_origin.z) /
                         static_cast<double>(perspective_snapshot.m_forward.z);
        const Double3 sample{
            static_cast<double>(perspective_snapshot.m_origin.x) +
                static_cast<double>(perspective_snapshot.m_forward.x) * t,
            static_cast<double>(perspective_snapshot.m_origin.y) +
                static_cast<double>(perspective_snapshot.m_forward.y) * t,
            0.0};
        const Double3 literal_view = normalized(
            {static_cast<double>(perspective_snapshot.m_origin.x) - sample.x,
                static_cast<double>(perspective_snapshot.m_origin.y) - sample.y,
                static_cast<double>(perspective_snapshot.m_origin.z) - sample.z},
            {0.0, 0.0, 1.0});
        const Double3 wrong_eye{
            static_cast<double>(perspective_snapshot.m_origin.x) +
                static_cast<double>(perspective_snapshot.m_forward.x),
            static_cast<double>(perspective_snapshot.m_origin.y) +
                static_cast<double>(perspective_snapshot.m_forward.y),
            static_cast<double>(perspective_snapshot.m_origin.z) +
                static_cast<double>(perspective_snapshot.m_forward.z)};
        const Double3 wrong_view = normalized(
            {wrong_eye.x - sample.x, wrong_eye.y - sample.y, wrong_eye.z - sample.z}, {0.0, 0.0, 1.0});
        const lighting::CH perspective_ch = directionalCH(float3{0.5f, 0.5f, 0.5f}, float3{0.5f, 0.5f, 0.5f});
        const auto perspective_pixel = render_pixel(perspective_snapshot, perspective_ch);

        const auto evaluate = [&](const Double3 view) {
            const double n_dot_v = std::max(view.z, 1.0e-5);
            const auto pair = sampleLutCpu(lut, n_dot_v, 0.5);
            const double fresnel_value = f0 +
                                         (std::max(1.0 - 0.5, f0) - f0) * std::pow(1.0 - std::min(n_dot_v, 1.0), 5.0);
            const double energy_value = 1.0 + f0 * (1.0 / std::max(pair[1], 1.0e-5) - 1.0);
            const double specular_weight = std::max(0.0, (pair[0] * (1.0 - f0) + pair[1] * f0) * energy_value);
            const Double3 reflection = normalized({-view.x, -view.y, -view.z + 2.0 * n_dot_v}, {0.0, 0.0, 1.0});
            const Double3 diffuse = diffuseCpu(perspective_ch, {0.0, 0.0, 1.0});
            const Double3 specular = specularCpu(perspective_ch, reflection, 0.5);
            return Double3{
                (1.0 - fresnel_value) / kPi * diffuse.x + specular_weight * specular.x,
                (1.0 - fresnel_value) / kPi * diffuse.y + specular_weight * specular.y,
                (1.0 - fresnel_value) / kPi * diffuse.z + specular_weight * specular.z};
        };
        const Double3 literal_response = evaluate(literal_view);
        const Double3 wrong_response = evaluate(wrong_view);
        const std::array<double, 3u> literal_values{literal_response.x, literal_response.y, literal_response.z};
        for (u32 channel = 0u; channel < 3u; ++channel) {
            PPR_TEST_ASSERT(std::abs(perspective_pixel[channel] - literal_values[channel]) <= 0.03);
        }
        const double literal_luma = literal_response.x + literal_response.y + literal_response.z;
        const double wrong_luma = wrong_response.x + wrong_response.y + wrong_response.z;
        PPR_TEST_ASSERT(std::abs(literal_luma - wrong_luma) > 0.01);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL perspective_end_to_end pixel=({:.4f},{:.4f},{:.4f}) literal=({:.4f},{:.4f},"
                "{:.4f}) wrong=({:.4f},{:.4f},{:.4f})",
                perspective_pixel[0], perspective_pixel[1], perspective_pixel[2], literal_response.x,
                literal_response.y, literal_response.z, wrong_response.x, wrong_response.y, wrong_response.z));
    };

    PPR_UNIT_TEST (grid_frame_reflection_matches_the_cpu_contract) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        PPR_TEST_ASSERT(sizeof(GridPass::GridFrame) == 416u);
        const auto verify_frame = [&](const char *const file, const char *const module_name, const std::size_t size,
                                      const std::initializer_list<std::pair<const char *, u32>> fields) {
            shader::SharedModule module{};
            PPR_TEST_ASSERT(not fixture.m_shaders->loadModuleFromFile(
                std::filesystem::current_path() / "shaders" / file, module_name, module.writeRef()));
            auto *const layout = module->getLayout();
            PPR_TEST_ASSERT(layout != nullptr);
            slang::TypeLayoutReflection *frame = nullptr;
            for (unsigned index = 0u; index < layout->getParameterCount(); ++index) {
                auto *const parameter = layout->getParameterByIndex(index);
                if (std::string_view{parameter->getName()} == "g_grid_frame") {
                    frame = parameter->getTypeLayout()->getElementTypeLayout();
                    break;
                }
            }

            PPR_TEST_ASSERT(frame != nullptr);
            _.log(
                std::format(
                    "WORLD_LIGHTING_MATERIAL {} grid_frame size={} cpu={}", module_name,
                    frame->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM), size));
            PPR_TEST_ASSERT(frame->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM) == size);

            const std::array layer_fields{
                "m_texture_index", "m_order", "m_color_rgba", "m_repeat_period_m", "m_parallax_factor",
                "m_linear_tint_r", "m_linear_tint_g", "m_linear_tint_b"};
            const auto layers_index = frame->findFieldIndexByName("m_layers");
            PPR_TEST_ASSERT(layers_index >= 0);

            auto *const layers = frame->getFieldByIndex(static_cast<unsigned int>(layers_index))->getTypeLayout();
            auto *const layer = layers->getElementTypeLayout();
            PPR_TEST_ASSERT(layer != nullptr);
            PPR_TEST_ASSERT(layers->getElementStride(SLANG_PARAMETER_CATEGORY_UNIFORM) == sizeof(GridBackgroundLayer));
            PPR_TEST_ASSERT(layer->getFieldCount() == layer_fields.size());

            for (u32 index = 0u; index < layer_fields.size(); ++index) {
                auto *const field = layer->getFieldByIndex(index);
                PPR_TEST_ASSERT(std::string_view{field->getName()} == layer_fields[index]);
                PPR_TEST_ASSERT(field->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM) == index * sizeof(float));
            }

            for (const auto &[name, offset]: fields) {
                bool matched = false;
                for (unsigned index = 0u; index < frame->getFieldCount(); ++index) {
                    auto *const field = frame->getFieldByIndex(index);
                    if (std::string_view{field->getName()} == name) {
                        PPR_TEST_ASSERT(field->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM) == offset);
                        matched = true;
                        break;
                    }
                }

                PPR_TEST_ASSERT(matched);
            }

            const auto tuning_index = frame->findFieldIndexByName("m_tuning");
            PPR_TEST_ASSERT(tuning_index >= 0);
            auto *const tuning = frame->getFieldByIndex(static_cast<unsigned int>(tuning_index))->getTypeLayout();
            PPR_TEST_ASSERT(tuning->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM) == sizeof(GridRenderTuning));

            constexpr std::array tuning_fields{
                "m_headlight_strength", "m_headlight_radius", "m_headlight_falloff", "m_relief_depth", "m_rim_reach",
                "m_backdrop_occlusion", "m_refraction_strength", "m_subsurface_strength", "m_dispersion_strength",
                "m_particle_radius", "m_particle_threshold", "m_padding2"};
            PPR_TEST_ASSERT(tuning->getFieldCount() == tuning_fields.size());
            for (u32 index = 0u; index < tuning_fields.size(); ++index) {
                auto *const field = tuning->getFieldByIndex(index);
                PPR_TEST_ASSERT(std::string_view{field->getName()} == tuning_fields[index]);
                PPR_TEST_ASSERT(field->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM) == index * sizeof(float));
                const auto type = index < 11u ? slang::TypeReflection::Float32 : slang::TypeReflection::UInt32;
                PPR_TEST_ASSERT(field->getTypeLayout()->getScalarType() == type);
            }
        };

        verify_frame(
            "grid_tiles.slang", "grid_tiles", sizeof(GridPass::GridFrame),
            {{"m_camera_spot_center", 160u}, {"m_reserved_sampling0", 172u}, {"m_camera_world_x", 304u},
                {"m_camera_world_y", 308u}, {"m_camera_world_z", 312u}, {"m_camera_forward_x", 316u},
                {"m_camera_forward_y", 320u}, {"m_camera_forward_z", 324u}, {"m_camera_ortho", 328u},
                {"m_has_resolved_cells", 332u}, {"m_material_gradient_scale_x", 336u},
                {"m_material_gradient_scale_y", 340u}, {"m_reserved_sampling1", 344u}, {"m_reserved_sampling2", 348u},
                {"m_ambient_irradiance", 352u}, {"m_tuning", 368u}});
        verify_frame(
            "grid_background.slang", "grid_background", 320u,
            {{"m_inverse_view_projection", 0u}, {"m_layers", 64u}, {"m_camera_origin", 192u}, {"m_raster_extent", 200u},
                {"m_cell_size_m", 208u}, {"m_receiver_z", 212u}, {"m_sampling", 216u}, {"m_lighting_flags", 220u},
                {"m_far_artwork_z", 224u}, {"m_terrain_edge", 228u}, {"m_camera_spot_center", 232u},
                {"m_camera_spot_inverse_width", 240u}, {"m_terrain_visual_count", 244u}, {"m_reserved0", 248u},
                {"m_reserved1", 252u}, {"m_ambient_irradiance", 256u}, {"m_slab_rear_z", 268u}, {"m_tuning", 272u}});
    };

    // ------------------------------------------------------------------
    // terrain material footprint
    // ------------------------------------------------------------------

    [[nodiscard]] image::ImageAsset makeTerrainMipIds() {
        constexpr u32 edge = 64u;
        constexpr u32 levels = 7u;
        Array<std::byte> bytes;
        for (u32 level = 0u; level < levels; ++level) {
            const u32 extent = edge >> level;
            const u32 start = static_cast<u32>(bytes.size());
            bytes.resize(start + extent * extent * 4u);
            for (u32 offset = start; offset < bytes.size(); offset += 4u) {
                bytes[offset] = std::byte{static_cast<u8>(16u + 24u * level)};
                bytes[offset + 3u] = std::byte{255u};
            }
        }

        image::ImageAsset image{};
        image.m_width = edge;
        image.m_height = edge;
        image.m_mip_count = levels;
        image.m_storage = mem::SharedBuffer::clone(mem::SharedBufferView{bytes.data(), bytes.size()});

        u32 offset = 0u;
        for (u32 level = 0u; level < levels; ++level) {
            const u32 extent = edge >> level;
            const u32 pitch = extent * 4u;
            const u32 size = pitch * extent;
            image.m_subresources.push_back(
                image::ImageSubresource{
                    .m_view = image.m_storage.subspan(offset, size), .m_row_pitch = pitch, .m_slice_pitch = size});
            offset += size;
        }

        return image;
    }

    PPR_UNIT_TEST (terrain_texture_footprint_selects_one_finer_mip_in_a_fragment_draw) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        Renderer renderer{};
        GridPass grid{};
        PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not grid.shutdown());
            PPR_TEST_ASSERT(not renderer.shutdown());
        };

        GridStagedFrame stage{};
        stage.m_world_edge = WorldLightingPass::kWorldEdge;
        stage.m_terrain_visuals = {GridTerrainVisual{
            .m_material_id = 1u,
            .m_color_rgba = 0xffffffffu,
            .m_texture_index = 0u,
            .m_texture_period_m = 8.0f,
            .m_surface_flags = kGridSurfaceTextureRepeat}};
        stage.m_terrain_images = {makeTerrainMipIds()};
        // Background preparation owns initial texture inventory admission.
        stage.m_has_background = true;
        for (u32 layer = 0u; layer < stage.m_background_layers.size(); ++layer) {
            stage.m_background_layers[layer] = GridBackgroundLayer{
                .m_texture_index = 0u, .m_order = layer, .m_repeat_period_m = 8.0f};
        }

        stage.m_tiles.push_back(
            GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 0u});
        PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));

        Array<u32> resolved(static_cast<std::size_t>(WorldLightingPass::kCellCount), 1u);
        auto resolved_buffer = makeBuffer(
            fixture.device(), resolved.size() * sizeof(u32), sizeof(u32), resolved.data());
        const auto packed = lighting::packCH(directionalCH(float3{1.0f, 1.0f, 1.0f}, float3{0.0f, 0.0f, 0.0f}));
        PPR_TEST_ASSERT(packed.has_value());
        Array<lighting::PackedCH> records(lighting::kFineCHRecordCount, *packed);
        PPR_TEST_ASSERT(not DisplayCHTest::set(grid, fixture.device(), std::move(resolved_buffer), records));

        constexpr u32 edge = 16u;
        CameraModel model{};
        model.m_camera_mode = ECameraProjection::orthographic;
        model.m_origin = float3{16.0f, 16.0f, -0.5f};
        model.m_ortho_scale = 1.0f;
        Camera camera{ECameraProjection::orthographic};
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, edge, edge}});
        const auto &snapshot = camera.getSnapshot();

        rhi::TextureDesc description{};
        description.type = rhi::TextureType::Texture2D;
        description.size = {.width = edge, .height = edge, .depth = 1u};
        description.arrayLength = 1u;
        description.mipCount = 1u;
        description.format = rhi::Format::RGBA16Float;
        description.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::CopySource));
        description.defaultState = rhi::ResourceState::RenderTarget;
        rhi::ComPtr<rhi::ITexture> target;
        PPR_TEST_ASSERT(not make_error_code(fixture.device().createTexture(description, nullptr, target.writeRef())));

        const auto draw = [&](const DrawContext &context) { return grid.render(context); };
        const auto viewport = rhi::Viewport::fromSize(float(edge), float(edge));
        const auto scissor = rhi::ScissorRect::fromSize(edge, edge);
        DrawSubmission submission{"terrain mip ID", DrawCallback{draw}};
        submission.m_viewport = viewport;
        submission.m_scissor = scissor;
        const auto capture = [&](const std::optional<float2> scale) {
            if (scale) {
                PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot, false, *scale));
            } else {
                PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot));
            }

            const auto prepare = [&](const PreRenderContext &context) {
                return grid.prepareBackgroundInputs(context, snapshot, viewport, scissor);
            };
            PPR_TEST_ASSERT(not renderer.renderToTexture(*target, {submission}, {}, PreRenderCallback{prepare}));
            grid.notifyFrameSubmitted(renderer.lastSubmittedFenceValue());
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            return readTexture(fixture.device(), *target);
        };

        const auto unmodified = capture(std::nullopt);
        const auto unity = capture(float2{1.0f, 1.0f});
        const auto corrected = capture(float2{0.5f, 0.5f});
        const auto id = [](const TextureReadback &image) {
            const auto *const pixel = reinterpret_cast<const u16 *>(
                image.m_bytes.data() + 8u * image.m_row_pitch + 8u * 8u);
            // With eta=1, roughness=1 and uniform RGB illumination, R-G
            // isolates the red diffuse sample from the achromatic specular.
            return (halfToFloat(pixel[0u]) - halfToFloat(pixel[1u])) * 255.0f;
        };

        PPR_TEST_ASSERT(std::ranges::equal(unmodified.m_bytes, unity.m_bytes));
        // The surface response scales the diffuse lobe by an energy budget shared
        // by both captures, so the mip identity is the native/half ratio, not an
        // absolute value that the budget would move.
        PPR_TEST_ASSERT(id(corrected) != 0.0f);
        PPR_TEST_ASSERT(std::abs(id(unmodified) / id(corrected) - 88.0f / 64.0f) <= 0.02f);
        std::println(
            std::cerr, "TERRAIN_MIP_ID native {:.4f} (mip 3), half {:.4f} (mip 2)", id(unmodified), id(corrected));
    };

    // ------------------------------------------------------------------
    // terrain surface response
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (terrain_relief_does_not_move_the_ao_or_roughness_sample) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        Renderer renderer{};
        GridPass grid{};
        PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not grid.shutdown());
            PPR_TEST_ASSERT(not renderer.shutdown());
        };

        // Opposite AO and roughness texels at u=.25 and .75. Both encode
        // maximum height so an off-axis relief shift moves into the ramp.
        constexpr std::array<u8, 8u> channels{64u, 32u, 255u, 255u, 192u, 223u, 255u, 255u};
        image::ImageAsset surface{};
        surface.m_width = 2u;
        surface.m_height = 1u;
        surface.m_mip_count = 1u;
        surface.m_storage = mem::SharedBuffer::clone(
            mem::SharedBufferView{reinterpret_cast<const std::byte *>(channels.data()), channels.size()});
        surface.m_subresources.push_back(
            image::ImageSubresource{.m_view = surface.m_storage, .m_row_pitch = 8u, .m_slice_pitch = 8u});

        GridStagedFrame stage{};
        stage.m_cell_size_m = 1.0f;
        stage.m_world_edge = WorldLightingPass::kWorldEdge;
        stage.m_terrain_images = {surface};
        stage.m_has_background = true;
        for (u32 layer = 0u; layer < stage.m_background_layers.size(); ++layer) {
            stage.m_background_layers[layer] = GridBackgroundLayer{
                .m_texture_index = 0u, .m_order = layer, .m_repeat_period_m = 1.0f};
        }

        for (u32 band = 0u; band < 4u; ++band) {
            stage.m_terrain_visuals.push_back(
                GridTerrainVisual{
                    .m_material_id = band + 1u,
                    .m_color_rgba = 0x808080ffu,
                    .m_metallic = band < 2u ? 0.0f : 1.0f,
                    .m_roughness = 0.5f,
                    .m_surface_flags = kGridSurfaceTextureRepeat,
                    .m_surface_texture_index = 0u,
                    .m_height_scale_m = band % 2u == 0u ? 0.0f : 0.05f});
        }

        stage.m_tiles.push_back(
            GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 0u});
        PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));

        Array<u32> resolved(static_cast<std::size_t>(WorldLightingPass::kCellCount), 1u);
        for (u32 y = 16u; y < 24u; ++y) {
            for (u32 x = 16u; x < 24u; ++x) {
                resolved[y * WorldLightingPass::kWorldEdge + x] = 1u + (y - 16u) / 2u;
            }
        }

        auto &device = fixture.device();
        auto resolved_buffer = makeBuffer(device, resolved.size() * sizeof(u32), sizeof(u32), resolved.data());
        const auto packed = lighting::packCH(directionalCH(float3{1.0f, 1.0f, 1.0f}, float3{0.0f, 0.0f, 0.0f}));
        PPR_TEST_ASSERT(packed.has_value());
        Array<lighting::PackedCH> records(lighting::kFineCHRecordCount, *packed);
        PPR_TEST_ASSERT(not DisplayCHTest::set(grid, device, std::move(resolved_buffer), records));

        constexpr u32 edge = 16u;
        CameraModel model{};
        model.m_camera_mode = ECameraProjection::orthographic;
        model.m_origin = float3{16.0f, 16.0f, -0.5f};
        model.m_ortho_scale = 0.5f;
        Camera camera{ECameraProjection::orthographic};
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, edge, edge}});
        const auto &snapshot = camera.getSnapshot();
        PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot));

        rhi::TextureDesc description{};
        description.size = {.width = edge, .height = edge, .depth = 1u};
        description.arrayLength = 1u;
        description.mipCount = 1u;
        description.format = rhi::Format::RGBA16Float;
        description.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::CopySource));
        description.defaultState = rhi::ResourceState::RenderTarget;
        rhi::ComPtr<rhi::ITexture> target{};
        PPR_TEST_ASSERT(not make_error_code(device.createTexture(description, nullptr, target.writeRef())));

        const auto draw = [&](const DrawContext &context) { return grid.render(context); };
        const auto viewport = rhi::Viewport::fromSize(float(edge), float(edge));
        const auto scissor = rhi::ScissorRect::fromSize(edge, edge);
        DrawSubmission submission{"unshifted terrain AO and roughness", DrawCallback{draw}};
        submission.m_viewport = viewport;
        submission.m_scissor = scissor;
        const auto prepare = [&](const PreRenderContext &context) {
            return grid.prepareBackgroundInputs(context, snapshot, viewport, scissor);
        };
        PPR_TEST_ASSERT(not renderer.renderToTexture(*target, {submission}, {}, PreRenderCallback{prepare}));
        grid.notifyFrameSubmitted(renderer.lastSubmittedFenceValue());
        PPR_TEST_ASSERT(not renderer.waitOnHost());

        const auto result = readTexture(device, *target);
        const auto red = [&](const u32 x, const u32 y) {
            u16 bits{};
            std::memcpy(&bits, result.m_bytes.data() + y * result.m_row_pitch + x * 8u, sizeof(bits));
            return halfToFloat(bits);
        };

        // With no albedo or normal map, changing height can only affect
        // the output if it incorrectly moves AO or roughness. The neutral
        // dielectric responds to AO; the metallic pair has no diffuse AO.
        PPR_TEST_ASSERT(std::abs(red(0u, 14u) - red(1u, 14u)) > 0.05f);
        PPR_TEST_ASSERT(std::abs(red(0u, 6u) - red(1u, 6u)) > 0.005f);
        for (u32 x = 0u; x < edge; ++x) {
            PPR_TEST_ASSERT(red(x, 14u) == red(x, 10u));
            PPR_TEST_ASSERT(red(x, 6u) == red(x, 2u));
        }
    };

    [[nodiscard]] ProbeCase terrainProbeCase() {
        return {
            .m_base = float4{0.25f, 0.5f, 0.75f, 1.0f},
            .m_parameters = float4{0.0f, 1.0f, 1.0f, 0.0f},
            .m_direction = float4{0.0f, 0.0f, 1.0f, 0.0f},
            .m_view = float4{0.0f, 0.0f, 1.0f, 0.0f},
            .m_environment = float4{0.125f, 0.5f, 1.0f, 0.0f},
            .m_authored = float4{0.125f, 0.25f, 0.375f, 0.0f},
            .m_thermal = float4{0.0625f, 0.125f, 0.25f, 0.0f},
            .m_lookup = float4{0.0f, 0.0f, 0.0f, 0.0f},
            .m_ch = uniformCH(float3{1.0f, 1.0f, 1.0f})};
    }

    PPR_UNIT_TEST (terrain_relief_uses_fixed_ortho_tilt_and_bounded_perspective) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        const auto reference = [] {
            auto item = terrainProbeCase();
            item.m_parameters = float4{0.05f, 1.0f / 3.0f, 2.0f, 0.0f};
            item.m_direction = float4{1.0f, 0.5f, 0.5f, 1.0f};
            item.m_environment = float4{1.0f, 0.4f, 0.0f, 0.0f};
            return item;
        }();

        std::vector<ProbeCase> cases;
        std::vector<std::array<float, 3u>> expected;
        const auto add = [&](const ProbeCase &item, const float x, const float y, const float roughness = 0.4f) {
            cases.push_back(item);
            expected.push_back({x, y, roughness});
        };

        constexpr std::array<float, 5u> heights{0.0f, 0.25f, 0.5f, 0.75f, 1.0f};
        for (const float height: heights) {
            auto item = reference;
            item.m_direction.x = height;
            add(item, (height - 0.5f) * 0.05f, (height - 0.5f) / 15.0f);
        }

        // Ortho relief takes no fragment position or logical-camera position.
        // Changing its real light-view ray must not change the lookup either.
        auto item = reference;
        item.m_view = float4{-0.6f, 0.0f, 0.8f, 0.0f};
        add(item, 0.025f, 1.0f / 30.0f);
        item.m_view = float4{0.0f, 0.8f, -0.6f, 0.0f};
        add(item, 0.025f, 1.0f / 30.0f);

        item = reference;
        item.m_direction.w = 0.0f;
        item.m_direction.y = 0.25f;
        add(item, 0.0f, 0.0f);

        item = reference;
        item.m_parameters.x = 0.0f;
        item.m_direction.y = 0.25f;
        add(item, 0.0f, 0.0f, 0.2f);

        item = reference;
        item.m_parameters.w = static_cast<float>(kGridSurfaceOpticalBlend);
        item.m_direction.y = 0.75f;
        add(item, 0.0f, 0.0f, 0.6f);

        item = reference;
        item.m_parameters.w = static_cast<float>(kGridSurfaceParticleLiquid);
        add(item, 0.0f, 0.0f);

        item = reference;
        item.m_direction.y = 0.0f;
        item.m_direction.z = 0.0f;
        add(item, 0.025f, 1.0f / 30.0f);

        // The period and the cell each independently reduce the amplitude.
        item = reference;
        item.m_parameters.z = 1.0f;
        add(item, 0.025f, 1.0f / 30.0f);
        item.m_parameters.z = 2.0f;
        item.m_parameters.y = 0.12f;
        add(item, 0.009f, 0.012f);

        item = reference;
        item.m_environment.x = 0.0f;
        add(item, 0.0f, 0.0f);

        item.m_parameters.x = 0.025f;
        const auto perspective = [&](const float slope, const float expected_length) {
            const float z = 1.0f / std::sqrt(1.0f + slope * slope);
            item.m_view = float4{0.6f * slope * z, 0.8f * slope * z, z, 0.0f};
            add(item, 0.6f * expected_length, 0.8f * expected_length);
        };
        perspective(0.0f, 0.0f);
        perspective(1.0f, 0.025f);
        perspective(1.50f, 0.0375f);
        perspective(5.0f / 3.0f, 1.0f / 24.0f);
        perspective(1.70f, 1.0f / 24.0f);

        item.m_view = float4{0.6f, 0.8f, 0.0f, 0.0f};
        add(item, 0.6f / 24.0f, 0.8f / 24.0f);
        item.m_view = float4{std::numeric_limits<float>::infinity(), 0.0f, 0.0f, 0.0f};
        add(item, 0.0f, 0.0f);

        const auto actual = runProbe(fixture, "probeTerrainRelief", cases);
        float maximum_error = 0.0f;
        for (std::size_t i = 0u; i < cases.size(); ++i) {
            for (u32 c = 0u; c < 3u; ++c) {
                const float error = std::abs(actual[i][c] - expected[i][c]);
                PPR_TEST_ASSERT(error <= 1.0e-6f);
                maximum_error = std::max(maximum_error, error);
            }

            if (expected[i][0u] == 0.0f) {
                PPR_TEST_ASSERT(actual[i].x == 0.0f);
            }
            if (expected[i][1u] == 0.0f) {
                PPR_TEST_ASSERT(actual[i].y == 0.0f);
            }
        }

        PPR_TEST_ASSERT(actual[4u].x == actual[5u].x and actual[4u].y == actual[5u].y);
        PPR_TEST_ASSERT(actual[4u].x == actual[6u].x and actual[4u].y == actual[6u].y);
        std::println(
            std::cerr, "TERRAIN_RELIEF cases={} max UV/roughness error={:.8g}, ortho white=({:+.7f},{:+.7f})",
            cases.size(), maximum_error, float(actual[4u].x), float(actual[4u].y));
    };

    PPR_UNIT_TEST (terrain_material_ao_treats_diffuse_and_specular_separately) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        std::array<ProbeCase, 6u> cases{};
        for (std::size_t i = 0u; i < cases.size(); ++i) {
            cases[i] = terrainProbeCase();
            cases[i].m_environment.z = 0.5f * static_cast<float>(i % 3u);
            cases[i].m_parameters.x = i >= 3u ? 1.0f : 0.0f;
            if (i >= 3u) {
                cases[i].m_parameters.y = 0.0f;
                cases[i].m_view = float4{std::sqrt(15.0f) / 4.0f, 0.0f, 0.25f, 0.0f};
            }
        }

        const auto actual = runProbe(fixture, "probeTerrainPbr", cases);
        for (u32 channel = 0u; channel < 3u; ++channel) {
            const float emission = cases[0u].m_authored[channel] + cases[0u].m_thermal[channel];
            // This IOR at normal incidence gives linear diffuse visibility.
            PPR_TEST_ASSERT(std::abs(actual[0u][channel] - emission) < 0.001f);

            const float step = actual[1u][channel] - actual[0u][channel];
            PPR_TEST_ASSERT(step > 0.0f);
            PPR_TEST_ASSERT(std::abs((actual[2u][channel] - actual[1u][channel]) - step) < 0.001f);

            // The smooth metal at NoV=0.25 has no diffuse lobe. At AO=0.5 its
            // specular visibility is sqrt(0.25 + 0.5) - 0.5, not 0.5.
            PPR_TEST_ASSERT(std::abs(actual[3u][channel] - emission) < 0.001f);

            const float metal_specular = actual[5u][channel] - emission;
            PPR_TEST_ASSERT(metal_specular > 0.0f);
            PPR_TEST_ASSERT(std::abs(actual[4u][channel] - emission - 0.3660254f * metal_specular) < 0.001f);
        }

        std::println(
            std::cerr, "TERRAIN_AO red at 0/0.5/1={:.6f}/{:.6f}/{:.6f}; metal red at 0/0.5/1={:.6f}/{:.6f}/{:.6f}",
            float(actual[0u].x), float(actual[1u].x), float(actual[2u].x), float(actual[3u].x), float(actual[4u].x),
            float(actual[5u].x));
    };

    // ------------------------------------------------------------------
    // terrain-only diffuse anisotropy
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (terrain_anisotropy_preserves_dc_bounds_and_specular_bits) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not grid.shutdown());
        };

        rhi::ComPtr<rhi::ITextureView> table;
        PPR_TEST_ASSERT(not make_error_code(grid.brdfLutForTest()->getDefaultView(table.writeRef())));

        const std::array normals{
            float4{0.0f, 0.0f, 1.0f, 0.0f}, float4{1.0f, 0.0f, 0.0f, 0.0f}, float4{-1.0f, 0.0f, 0.0f, 0.0f},
            float4{0.0f, 1.0f, 0.0f, 0.0f}, float4{0.0f, -1.0f, 0.0f, 0.0f}, float4{0.55f, -0.25f, 0.8f, 0.0f}};
        constexpr u32 channels = 3u;
        std::vector<ProbeCase> cases;
        for (const bool strong_ac: {false, true}) {
            for (const float4 &normal: normals) {
                auto item = terrainProbeCase();
                item.m_direction = normal;
                item.m_view = float4{0.22f, -0.37f, 0.91f, 0.0f};
                item.m_parameters = float4{0.37f, 0.28f, 1.52f, 0.0f};
                item.m_ch = strong_ac ? directionalCH(float3{0.25f, 0.8f, 0.0f}, float3{4.0f, -3.0f, 1.0f})
                                      : uniformCH(float3{0.25f, 0.8f, 0.0f});
                cases.push_back(item);
            }
        }

        // Isolate anisotropy with fixed materials, AO=1 and uniform
        // directional CH. Compare the four cardinal orientations, then a
        // four-sample region with equal authored tilt and opposed azimuths.
        for (const float tilt: {0.0f, 2.0f}) {
            for (std::size_t i = 1u; i < 5u; ++i) {
                auto item = terrainProbeCase();
                item.m_direction = normals[i];
                item.m_direction.z = tilt;
                item.m_parameters = float4{0.2f, 0.4f, 1.5f, 0.0f};
                item.m_ch = directionalCH(float3{0.5f, 0.55f, 0.6f}, float3{0.2f, 0.05f, -0.1f});
                cases.push_back(item);
            }
        }

        std::vector<float4> detail;
        const auto output = runProbe(fixture, "probeTerrainAnisotropy", cases, table.get(), nullptr, &detail);
        u32 dc_bits = 0u;
        u32 max_reference_ulps = 0u;
        float peak_dc_multiple = 0.0f;
        for (std::size_t i = 0u; i < cases.size(); ++i) {
            const auto &dc = detail[8u * i];
            const auto &actual = output[i];
            PPR_TEST_ASSERT(actual.w == 1.0f);

            for (u32 channel = 0u; channel < channels; ++channel) {
                PPR_TEST_ASSERT(std::isfinite(actual[channel]) and actual[channel] >= 0.0f);
                const float bound = std::nextafter(3.0f * dc[channel], std::numeric_limits<float>::infinity());
                PPR_TEST_ASSERT(actual[channel] <= bound);
                if (dc[channel] > 0.0f) {
                    peak_dc_multiple = std::max(peak_dc_multiple, actual[channel] / dc[channel]);
                }

                if (i <= normals.size()) {
                    const u32 actual_bits = std::bit_cast<u32>(actual[channel]);
                    const u32 legacy_bits = std::bit_cast<u32>(detail[8u * i + 1u][channel]);
                    const u32 dc_reference_bits = std::bit_cast<u32>(dc[channel]);
                    const u32 reference_ulps = std::max(actual_bits, dc_reference_bits) -
                                               std::min(actual_bits, dc_reference_bits);
                    if (actual_bits != legacy_bits or reference_ulps > 1u) {
                        std::println(
                            std::cerr,
                            "TERRAIN_CH DC mismatch case={} channel={} terrain={:08x} reference={:08x} legacy={:08x}",
                            i, channel, actual_bits, dc_reference_bits, legacy_bits);
                    }

                    PPR_TEST_ASSERT(actual_bits == legacy_bits);
                    // Only the independent reference can differ by one ULP due
                    // to its evaluation order; the model has no bit tolerance.
                    PPR_TEST_ASSERT(reference_ulps <= 1u);
                    max_reference_ulps = std::max(max_reference_ulps, reference_ulps);
                    ++dc_bits;
                }
            }
        }

        const auto luma = [](const float4 &rgb) {
            return 0.2126 * static_cast<double>(rgb.x) +
                   0.7152 * static_cast<double>(rgb.y) +
                   0.0722 * static_cast<double>(rgb.z);
        };
        const auto stats = [&](const std::array<double, 4u> &values) {
            const double mean = std::accumulate(values.begin(), values.end(), 0.0) / values.size();
            double variance{};
            for (const double value: values) {
                variance += (value - mean) * (value - mean);
            }

            return std::pair{mean, std::sqrt(variance / values.size())};
        };

        std::array<double, 4u> before{};
        std::array<double, 4u> after{};
        std::array<double, 4u> region_before{};
        std::array<double, 4u> region_after{};
        for (std::size_t i = 0u; i < 4u; ++i) {
            const auto angular = normals.size() * 2u + i;
            const auto region = angular + 4u;
            before[i] = luma(detail[8u * angular + 1u]);
            after[i] = luma(output[angular]);
            region_before[i] = luma(detail[8u * region + 2u]);
            region_after[i] = luma(detail[8u * region + 3u]);
        }

        const auto [angular_old, angular_old_stddev] = stats(before);
        const auto [angular_new, angular_new_stddev] = stats(after);
        const auto [region_old, region_old_stddev] = stats(region_before);
        const auto [region_new, region_new_stddev] = stats(region_after);
        const double angular_drift = (angular_new - angular_old) / angular_old;
        const double region_drift = (region_new - region_old) / region_old;
        PPR_TEST_ASSERT(std::abs(angular_drift) <= 0.05);
        PPR_TEST_ASSERT(std::abs(region_drift) <= 0.02);
        std::println(
            std::cerr,
            "TERRAIN_CH DC bits: {} channels; independent reference max {} ULP; peak/DC {:.7f}; "
            "spec/NoV/Fresnel/LUT/reflection bits: {} cases; angular drift {:+.6f}% stddev {:.6f}->{:.6f}; "
            "uniform-CH region drift {:+.6f}% stddev {:.6f}->{:.6f}",
            dc_bits, max_reference_ulps, peak_dc_multiple, cases.size(), angular_drift * 100.0, angular_old_stddev,
            angular_new_stddev, region_drift * 100.0, region_old_stddev, region_new_stddev);
    };

    // ------------------------------------------------------------------
    // perspective backdrop and immutable bake
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (background_receives_once_at_the_perspective_rear_hit) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        Renderer renderer{};
        PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not grid.shutdown());
            PPR_TEST_ASSERT(not renderer.shutdown());
        };

        // One opaque tinted layer carries every assertion. Its channels exercise
        // both sRGB branches; opaque white texels in the three zero-alpha upper
        // layers must contribute exactly zero, whether sampled or skipped.
        GridTerrainVisual visual{};
        visual.m_material_id = 1u;
        visual.m_color_rgba = 0xffffffffu;
        visual.m_ior = 1.5f;
        visual.m_roughness = 0.5f;
        visual.m_opacity = 1.0f;
        GridStagedFrame stage{};
        stage.m_world_edge = WorldLightingPass::kWorldEdge;
        stage.m_cell_size_m = 1.0f;
        stage.m_reference_thickness_m = 7.0f;
        stage.m_has_background = true;
        stage.m_terrain_visuals = {visual};
        stage.m_terrain_images.push_back(makeConstantImage(float4{1.0f, 1.0f, 1.0f, 1.0f}));
        for (u32 layer = 0u; layer < 4u; ++layer) {
            stage.m_background_layers[layer] = GridBackgroundLayer{
                .m_texture_index = 0u,
                .m_order = layer,
                .m_color_rgba = layer == 0u ? 0x80400affu : 0xff800a00u,
                .m_repeat_period_m = 8.0f,
                .m_parallax_factor = 0.0f,
            };
        }
        PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));

        Array<u32> resolved(static_cast<std::size_t>(WorldLightingPass::kCellCount), 1u);
        auto resolved_buffer = makeBuffer(
            fixture.device(), resolved.size() * sizeof(u32), sizeof(u32), resolved.data());
        // The fixed-FOV colony camera uses the front-plane height to set its
        // dolly distance. The same off-axis pixel hits different parts of the
        // rear receiver at the minimum and maximum square-viewport heights.
        constexpr u32 kEdge = 64u;
        constexpr u32 kOffAxisX = 55u;
        constexpr u32 kMidY = kEdge / 2u;
        constexpr float kCentre = 512.0f;
        constexpr float kRearZ = 3.5f + 1.0f / 1024.0f;
        PPR_TEST_ASSERT(grid.backdropReceiverZ() == kRearZ);
        PPR_TEST_ASSERT(grid.backdropReceiverZ(0u) == 9.0f);
        for (u32 layer = 1u; layer < 4u; ++layer) {
            PPR_TEST_ASSERT(grid.backdropReceiverZ(layer) <= grid.backdropReceiverZ(layer - 1u));
        }

        constexpr float kNearHeight = 8.0f;
        constexpr float kFarHeight = 1024.0f;
        const auto make_snapshot = [&](const float height, const bool clips_rear = false) {
            CameraModel model = makePlaneCameraModel(
                float2{kCentre, kCentre}, height, stage.m_cell_size_m, stage.m_reference_thickness_m);
            if (clips_rear) {
                model.m_z_far = -model.m_origin.z + kRearZ - 1.0f;
            }

            Camera camera{ECameraProjection::perspective};
            camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, kEdge, kEdge}});
            return camera.getSnapshot();
        };
        const auto near_snapshot = make_snapshot(kNearHeight);
        const auto far_snapshot = make_snapshot(kFarHeight);

        const auto viewport = rhi::Viewport::fromSize(float(kEdge), float(kEdge));
        const auto scissor = rhi::ScissorRect::fromSize(kEdge, kEdge);

        rhi::TextureDesc target_description{};
        target_description.type = rhi::TextureType::Texture2D;
        target_description.size = {.width = kEdge, .height = kEdge, .depth = 1u};
        target_description.arrayLength = 1u;
        target_description.mipCount = 1u;
        target_description.format = rhi::Format::RGBA16Float;
        target_description.memoryType = rhi::MemoryType::DeviceLocal;
        target_description.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::CopySource));
        target_description.defaultState = rhi::ResourceState::RenderTarget;
        rhi::ComPtr<rhi::ITexture> target{};
        PPR_TEST_ASSERT(
            not make_error_code(fixture.device().createTexture(target_description, nullptr, target.writeRef())));

        const auto capture = [&](const CameraSnapshot &camera_snapshot, rhi::ITexture *const native_target = nullptr) {
            PPR_TEST_ASSERT(not grid.update(TimeSpan{}, camera_snapshot, native_target != nullptr));
            const auto prepare = [&](const PreRenderContext &context) -> std::error_code {
                PPR_RETURN_ERROR_ON_FAIL(
                    GridPass, grid.prepareBackgroundInputs(context, camera_snapshot, viewport, scissor));
                return grid.prepareBackground(context, camera_snapshot, viewport, scissor);
            };
            const auto draw = [&](const DrawContext &context) -> std::error_code {
                return grid.renderBackground(context);
            };

            DrawSubmission submission{"background receiver layers", DrawCallback{draw}};
            submission.m_viewport = viewport;
            submission.m_scissor = scissor;
            if (native_target) {
                const auto native_view = native_target->getDefaultView();
                const auto resolve_view = defaultView(target);
                PPR_TEST_ASSERT(native_view);
                rhi::RenderPassColorAttachment attachment{};
                attachment.view = native_view.get();
                attachment.resolveTarget = resolve_view.get();
                attachment.loadOp = rhi::LoadOp::Clear;
                attachment.storeOp = rhi::StoreOp::Store;
                for (float &component: attachment.clearValue) {
                    component = 0.0f;
                }

                PPR_TEST_ASSERT(not renderer.render(
                    string_literal{std::in_place, "background without a later terrain writer"},
                    rhi::RenderPassDesc{.colorAttachments = &attachment, .colorAttachmentCount = 1u}, {submission},
                    PreRenderCallback{prepare}));
            } else {
                PPR_TEST_ASSERT(not renderer.renderToTexture(*target, {submission}, {}, PreRenderCallback{prepare}));
            }

            grid.notifyFrameSubmitted(renderer.lastSubmittedFenceValue());
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            return readTexture(fixture.device(), *target);
        };
        const auto pixel = [](const TextureReadback &readback, const u32 x, const u32 y) {
            const auto *const words = reinterpret_cast<const u16 *>(
                readback.m_bytes.data() + static_cast<std::size_t>(y) * readback.m_row_pitch + x * 8u);
            std::array<float, 4u> value{};
            for (u32 channel = 0u; channel < 4u; ++channel) {
                value[channel] = halfToFloat(words[channel]);
            }

            return value;
        };

        constexpr float kBackgroundBaseGain = 0.75f;
        const auto decode_tint = [](const float encoded) {
            return encoded <= 0.04045f ? encoded / 12.92f : std::pow((encoded + 0.055f) / 1.055f, 2.4f);
        };
        const float3 tint{decode_tint(128.0f / 255.0f), decode_tint(64.0f / 255.0f), decode_tint(10.0f / 255.0f)};

        const auto assert_pixel = [&](const std::array<float, 4u> &value, const float3 incident) {
            PPR_TEST_ASSERT(std::abs(value[0] - incident.x * tint.x * kBackgroundBaseGain) <= 0.003f * tint.x);
            PPR_TEST_ASSERT(std::abs(value[1] - incident.y * tint.y * kBackgroundBaseGain) <= 0.003f * tint.y);
            PPR_TEST_ASSERT(std::abs(value[2] - incident.z * tint.z * kBackgroundBaseGain) <= 0.003f * tint.z);
            PPR_TEST_ASSERT(value[3] == 1.0f);
        };

        assert_pixel(pixel(capture(near_snapshot), kOffAxisX, kMidY), float3{1.0f, 1.0f, 1.0f});
        PPR_TEST_ASSERT(grid.lightingFallbackForTest() != nullptr);

        rhi::TextureDesc native_description = target_description;
        native_description.type = rhi::TextureType::Texture2DMS;
        native_description.sampleCount = 4u;
        native_description.sampleQuality = fixture.m_rhi->sceneMsaa4Capabilities().m_sample_quality;
        native_description.usage = rhi::TextureUsage::RenderTarget;
        rhi::ComPtr<rhi::ITexture> native_target{};
        PPR_TEST_ASSERT(
            not make_error_code(fixture.device().createTexture(native_description, nullptr, native_target.writeRef())));

        const float3 uniform{0.5f, 0.25f, 0.125f};
        const auto packed_uniform = lighting::packCH(uniformCH(uniform));
        PPR_TEST_ASSERT(packed_uniform.has_value());
        Array<lighting::PackedCH> records(lighting::kFineCHRecordCount, *packed_uniform);
        PPR_TEST_ASSERT(not DisplayCHTest::set(grid, fixture.device(), resolved_buffer, records));

        // The default path copies the lit bake; the 4x path lights each sample
        // directly. Nonunit RGB distinguishes one receive from zero or two.
        const auto bake = capture(near_snapshot);
        assert_pixel(pixel(bake, kOffAxisX, kMidY), uniform);

        // Transport says every receiver cell is solid, but the draw submission
        // has no terrain writer. The resolve must contain all four backdrop samples.
        const auto native = capture(near_snapshot, native_target.get());
        for (u32 y = 0u; y < kEdge; ++y) {
            for (u32 x = 0u; x < kEdge; ++x) {
                assert_pixel(pixel(native, x, y), uniform);
            }
        }

        const auto clipped = capture(make_snapshot(kNearHeight, true));
        assert_pixel(pixel(clipped, kOffAxisX, kMidY), float3{0.0f, 0.0f, 0.0f});

        // An affine ramp around each independently predicted rear hit separates
        // that hit from the front plane. A cubic reconstruction reproduces the
        // ramp's first moment without using the receiver shader as the oracle.
        const auto expected_x = [](const float height, const u32 pixel_x) {
            constexpr float kNdcScale = 2.0f / float(kEdge);
            const float ndc = (float(pixel_x) + 0.5f) * kNdcScale - 1.0f;
            return kCentre + ndc * (0.5f * height + kRearZ * std::tan(25.0f * std::numbers::pi_v<float> / 180.0f));
        };
        const float near_x = expected_x(kNearHeight, kOffAxisX);
        const float far_x = expected_x(kFarHeight, kOffAxisX);
        constexpr float kSlope = 0.075f;
        for (u32 x = 0u; x < lighting::kFineCHEdge; ++x) {
            const float probe_x = static_cast<float>(2u * x + 1u);
            const bool near_band = probe_x < 0.5f * (near_x + far_x);
            const float centre = near_band ? near_x : far_x;
            const float red = std::clamp((near_band ? 0.45f : 0.55f) + kSlope * (probe_x - centre), 0.01f, 1.0f);
            const auto packed = lighting::packCH(uniformCH(float3{red, 0.25f, 0.125f}));
            PPR_TEST_ASSERT(packed.has_value());

            for (u32 y = 0u; y < lighting::kFineCHEdge; ++y) {
                records[y * lighting::kFineCHEdge + x] = *packed;
            }
        }

        PPR_TEST_ASSERT(not DisplayCHTest::set(grid, fixture.device(), resolved_buffer, records));
        assert_pixel(pixel(capture(near_snapshot), kOffAxisX, kMidY), float3{0.45f, 0.25f, 0.125f});
        assert_pixel(pixel(capture(far_snapshot), kOffAxisX, kMidY), float3{0.55f, 0.25f, 0.125f});
    };

    // ------------------------------------------------------------------
    // terrain CH interpolation across sink-containing probe blocks
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (fine_ch_bilinear_preserves_transmissive_ramp_and_signed_ac) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        constexpr u32 kReceiver = 1u;
        constexpr u32 kSink = 2u;

        // Probe centres sit at native-cell (2*probe+1, 1): a grayscale ramp
        // with a signed first cosine. The last probe is distinguishable so the
        // upper edge clamp cannot read the ramp by accident. Probes 8..15 add an
        // interior affine signed-AC ramp whose value a cubic B-spline reproduces
        // unchanged, because its weights are non-negative and sum to one with the
        // first moment equal to the sample position.
        constexpr std::array<float, 3u> kMeans{1.0f, 3.0f, 5.0f};
        constexpr std::array<float, 3u> kCosines{-1.0f, 1.0f, 1.0f};
        constexpr u32 kAffineFirst = 8u;
        constexpr u32 kAffineCount = 8u;
        Array<lighting::PackedCH> row(lighting::kFineCHEdge);
        for (u32 probe = 0u; probe < kMeans.size(); ++probe) {
            const auto encoded = lighting::packCH(directionalCH(
                float3{kMeans[probe], kMeans[probe], kMeans[probe]},
                float3{kCosines[probe], kCosines[probe], kCosines[probe]}));
            PPR_TEST_ASSERT(encoded.has_value());
            row[probe] = *encoded;
        }

        for (u32 probe = 0u; probe < kAffineCount; ++probe) {
            const float cosine = 0.25f * static_cast<float>(probe);
            const auto encoded = lighting::packCH(
                directionalCH(float3{3.0f, 3.0f, 3.0f}, float3{cosine, cosine, cosine}));
            PPR_TEST_ASSERT(encoded.has_value());
            row[kAffineFirst + probe] = *encoded;
        }

        const auto edge = lighting::packCH(directionalCH(float3{7.0f, 7.0f, 7.0f}, float3{-3.0f, -3.0f, -3.0f}));
        PPR_TEST_ASSERT(edge.has_value());
        row.back() = *edge;

        // Format C is published as a square field. Replicating the ramp in Y keeps
        // the reconstruction one-dimensional while the vertical neighbours carry a
        // published value instead of the unpublished row a 512x1 upload would leave.
        Array<lighting::PackedCH> probes(static_cast<std::size_t>(lighting::kFineCHEdge) * lighting::kFineCHEdge);
        for (u32 y = 0u; y < lighting::kFineCHEdge; ++y) {
            for (u32 x = 0u; x < lighting::kFineCHEdge; ++x) {
                probes[y * lighting::kFineCHEdge + x] = row[x];
            }
        }

        // The mixed publication puts one authored sink in the middle probe
        // block (native cell 2,0) and one in the right block (4,0). Both rows
        // sampled by the receiver stay transmissive.
        constexpr u32 kNativeEdge = WorldLightingPass::kWorldEdge;
        Array<u32> mixed_cells(kNativeEdge * 2u, 0u);
        Array<u32> open_cells(kNativeEdge * 2u, 0u);
        for (u32 x = 0u; x < 6u; ++x) {
            mixed_cells[kNativeEdge + x] = kReceiver;
            open_cells[kNativeEdge + x] = kReceiver;
        }

        mixed_cells[2u] = kSink;
        mixed_cells[4u] = kSink;

        // x = 22.25 is probe coordinate 10.625, inside the affine AC ramp.
        constexpr std::array<float, 7u> kPositions{2.0f, 2.99f, 3.0f, 3.01f, -4.0f, 2048.0f, 22.25f};
        constexpr u32 kAffineWitness = 6u;
        constexpr float kAffineMean = 3.0f;
        constexpr float kAffineCosine = 0.65625f;
        // Block corner and sampled cell materials. The mixed publication marks
        // the middle and right blocks with the sink; every sampled cell is the
        // transmissive receiver (or out of the published domain at the clamps).
        constexpr std::array<float, 7u> kMixedBlocks{0.0f, 0.0f, kSink, kSink, 0.0f, 0.0f, 0.0f};
        constexpr std::array<float, 7u> kOpenBlocks{};
        constexpr std::array<float, 7u> kSampledMaterials{kReceiver, kReceiver, kReceiver, kReceiver, 0.0f, 0.0f, 0.0f};

        std::array<ProbeCase, kPositions.size()> cases{};
        for (u32 index = 0u; index < cases.size(); ++index) {
            cases[index].m_lookup = float4{kPositions[index], 1.0f, 0.0f, 0.0f};
        }

        // The published values the reader must reconstruct, decoded from the same
        // uploaded records. The historical bilinear reader returned means
        // {2.0, 2.99, 3.0, 3.01, 1.0, 7.0} and cosines {0.0, 0.99, 1.0, 1.0, -1.0,
        // -3.0} here; the cubic footprint also sees the probes beyond the ramp, so
        // every expectation is the reference reconstruction instead.
        const auto grid = decodeDisplayProbes(probes);
        std::array<float, kPositions.size()> expected_means{};
        std::array<float, kPositions.size()> expected_cosines{};
        for (u32 index = 0u; index < kPositions.size(); ++index) {
            const ReferenceProbeSample dc = referenceProbeSample(grid, 0u, float2{kPositions[index], 1.0f});
            const ReferenceProbeSample ac = referenceProbeSample(grid, 1u, float2{kPositions[index], 1.0f});
            expected_means[index] = static_cast<float>(dc.m_value.x * kInvSqrtTwoPi);
            expected_cosines[index] = static_cast<float>(ac.m_value.x * kInvSqrtPi);
        }

        auto &device = fixture.device();
        auto mixed = makeBuffer(device, mixed_cells.size() * sizeof(u32), sizeof(u32), mixed_cells.data());
        auto open = makeBuffer(device, open_cells.size() * sizeof(u32), sizeof(u32), open_cells.data());
        const auto fine = DisplayCHTest::upload(device, probes);

        // Every expectation below is material-agnostic, so a reader that rejected
        // a tap on the sink-containing blocks would notch away from it here.
        const auto check = [&](rhi::IBuffer &resolved, const std::span<const float> expected_blocks,
                               const char *const label) {
            const ResolvedProbeInput inputs{&resolved};
            const auto samples = runProbe(fixture, "probeFineTapBoundary", cases, nullptr, &fine, nullptr, &inputs);
            for (u32 index = 0u; index < samples.size(); ++index) {
                _.log(
                    std::format(
                        "WORLD_LIGHTING_MATERIAL fine_ch {} x={:.2f} mean={:.4f} cosine={:.4f} block={:.0f} "
                        "sampled={:.0f} expected=({:.4f},{:.4f})",
                        label, kPositions[index], static_cast<float>(samples[index].x),
                        static_cast<float>(samples[index].y), static_cast<float>(samples[index].z),
                        static_cast<float>(samples[index].w), expected_means[index], expected_cosines[index]));
            }

            for (u32 index = 0u; index < samples.size(); ++index) {
                PPR_TEST_ASSERT(std::abs(samples[index].x - expected_means[index]) <= kReconstructionTolerance);
                PPR_TEST_ASSERT(std::abs(samples[index].y - expected_cosines[index]) <= kReconstructionTolerance);
                PPR_TEST_ASSERT(samples[index].z == expected_blocks[index]);
                PPR_TEST_ASSERT(samples[index].w == kSampledMaterials[index]);
            }

            // The affine ramp is the unchanged-value witness: plain bilinear gave
            // this same value, and only the packed AC step separates it from the
            // authored ramp.
            PPR_TEST_ASSERT(std::abs(samples[kAffineWitness].x - kAffineMean) <= kPackedPrecision);
            PPR_TEST_ASSERT(std::abs(samples[kAffineWitness].y - kAffineCosine) <= kPackedPrecision);
        };

        check(*mixed, kMixedBlocks, "mixed");
        check(*open, kOpenBlocks, "open");

        // Check both slab modes against their own footprints; retain the cubic expectations
        // above for tiles/previews. A nonlinear 2D field distinguishes the kernels,
        // tests all seven decoded RGB coefficients, and checks zero orders 7/8.
        for (u32 y = 0u; y < lighting::kFineCHEdge; ++y) {
            for (u32 x = 0u; x < lighting::kFineCHEdge; ++x) {
                lighting::CH ch{};
                ch.m_coefficients[0] = float3{
                    1.0f + float((x * x + 3u * y) % 17u) * 0.125f, 0.5f + float((2u * x + y * y) % 13u) * 0.125f,
                    0.25f + float((x + 5u * y) % 11u) * 0.125f};
                for (u32 coefficient = 1u; coefficient < 7u; ++coefficient) {
                    const float signed_value = float(int((x + 3u * y + coefficient) % 9u) - 4) * 0.0625f;
                    ch.m_coefficients[coefficient] = float3{
                        signed_value, -signed_value * 0.5f, signed_value * float(coefficient) * 0.125f};
                }

                const auto packed = lighting::packCH(ch);
                PPR_TEST_ASSERT(packed.has_value());
                probes[y * lighting::kFineCHEdge + x] = *packed;
            }
        }

        const auto slab_field = DisplayCHTest::upload(device, probes);
        const auto slab_grid = decodeDisplayProbes(probes);
        const std::array positions{
            float2{1.0f, 1.0f}, float2{2.25f, 2.75f}, float2{3.0f, 3.0f}, float2{3.01f, 2.99f}, float2{0.25f, 4.25f},
            float2{1023.75f, 1022.25f}, float2{4.25f, 0.25f}, float2{1022.25f, 1023.75f}, float2{-4.0f, -4.0f},
            float2{2048.0f, 2048.0f}};
        std::vector<ProbeCase> slab_cases;
        for (const auto &position: positions) {
            for (u32 coefficient = 0u; coefficient < 9u; ++coefficient) {
                for (const float mode: {0.0f, 1.0f}) {
                    auto item = terrainProbeCase();
                    item.m_lookup = float4{position.x, position.y, float(coefficient), mode};
                    slab_cases.push_back(item);
                }
            }
        }

        const auto slab_samples = runProbe(fixture, "probeSlabFineCH", slab_cases, nullptr, &slab_field);
        for (std::size_t index = 0u; index < slab_cases.size(); ++index) {
            const float4 lookup = slab_cases[index].m_lookup;
            const u32 coefficient = static_cast<u32>(lookup.z);
            const float2 position{lookup.x, lookup.y};
            const auto reference = lookup.w != 0.0f ? referenceProbeSample(slab_grid, coefficient, position)
                                                    : referenceSlabProbeCoefficient(slab_grid, coefficient, position);
            const Double3 expected = reference.m_value;
            const double exact_tolerance = coefficient < 7u ? static_cast<double>(kReconstructionTolerance) : 0.0;
            const Double3 tolerance = coefficient == 0u ? slabDcHardwareTolerance(reference)
                                                        : Double3{exact_tolerance, exact_tolerance, exact_tolerance};

            PPR_TEST_ASSERT(std::abs(static_cast<double>(slab_samples[index].x) - expected.x) <= tolerance.x);
            PPR_TEST_ASSERT(std::abs(static_cast<double>(slab_samples[index].y) - expected.y) <= tolerance.y);
            PPR_TEST_ASSERT(std::abs(static_cast<double>(slab_samples[index].z) - expected.z) <= tolerance.z);
        }

        // Confirm this input distinguishes the modes despite hardware precision.
        const float2 witness{2.25f, 2.75f};
        const auto bilinear = referenceSlabProbeCoefficient(slab_grid, 0u, witness);
        const double cubic = referenceProbeSample(slab_grid, 0u, witness).m_value.x;
        PPR_TEST_ASSERT(std::abs(bilinear.m_value.x - cubic) > 2.0 * slabDcHardwareTolerance(bilinear).x);
    };

    PPR_UNIT_TEST (grid_tiles_sample_rate_boundary_selects_distinct_cell_materials) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        Renderer renderer{};
        PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not grid.shutdown());
            PPR_TEST_ASSERT(not renderer.shutdown());
        };

        Array<u32> resolved(static_cast<std::size_t>(WorldLightingPass::kCellCount), 0u);
        resolved[2u * WorldLightingPass::kWorldEdge + 0u] = 1u;
        resolved[2u * WorldLightingPass::kWorldEdge + 1u] = 2u;

        GridTerrainVisual red{};
        red.m_material_id = 1u;
        red.m_color_rgba = 0xffffffffu;
        red.m_emissive_rgb[0] = 1.0f;
        red.m_emissive_strength = 1.0f;
        red.m_ior = 1.5f;
        red.m_roughness = 0.5f;
        red.m_opacity = 1.0f;
        GridTerrainVisual green = red;
        green.m_material_id = 2u;
        green.m_emissive_rgb[0] = 0.0f;
        green.m_emissive_rgb[1] = 1.0f;
        const std::array<GridTerrainVisual, 2u> visuals{red, green};

        const auto samples = renderResolvedCells(_, fixture, renderer, grid, resolved, visuals);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL sample_rate samples=({:.3f},{:.3f},{:.3f},{:.3f}) "
                "({:.3f},{:.3f},{:.3f},{:.3f}) "
                "({:.3f},{:.3f},{:.3f},{:.3f}) "
                "({:.3f},{:.3f},{:.3f},{:.3f})",
                samples.m_rgba[0][0], samples.m_rgba[0][1], samples.m_rgba[0][2], samples.m_rgba[0][3],
                samples.m_rgba[1][0], samples.m_rgba[1][1], samples.m_rgba[1][2], samples.m_rgba[1][3],
                samples.m_rgba[2][0], samples.m_rgba[2][1], samples.m_rgba[2][2], samples.m_rgba[2][3],
                samples.m_rgba[3][0], samples.m_rgba[3][1], samples.m_rgba[3][2], samples.m_rgba[3][3]));
        for (const u32 sample: {0u, 2u}) {
            PPR_TEST_ASSERT(samples.m_rgba[sample][0] > 0.5f and samples.m_rgba[sample][1] < 0.05f);
        }

        for (const u32 sample: {1u, 3u}) {
            PPR_TEST_ASSERT(samples.m_rgba[sample][0] < 0.05f and samples.m_rgba[sample][1] > 0.5f);
        }
    };

    PPR_UNIT_TEST (opaque_thermal_glow_and_receive_only_thermal_exclusion) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        Renderer renderer{};
        PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not grid.shutdown());
            PPR_TEST_ASSERT(not renderer.shutdown());
        };

        GridTerrainVisual opaque{};
        opaque.m_material_id = 1u;
        opaque.m_color_rgba = 0xffffffffu;
        opaque.m_ior = 1.5f;
        opaque.m_roughness = 0.5f;
        opaque.m_opacity = 1.0f;
        GridTerrainVisual glass = opaque;
        glass.m_material_id = 2u;
        glass.m_surface_flags = kGridSurfaceOpticalBlend;
        glass.m_opacity = 0.5f;
        const std::array<GridTerrainVisual, 2u> visuals{opaque, glass};

        const auto cell = [](const float kelvin, const u32 material) {
            const auto packed = lighting::packCell(static_cast<u16>(material), static_cast<double>(kelvin));
            PPR_TEST_ASSERT(packed.has_value());
            return *packed;
        };

        Array<u32> cold(static_cast<std::size_t>(WorldLightingPass::kCellCount), 0u);
        Array<u32> hot = cold;
        Array<u32> glass_hot = cold;
        Array<u32> glass_cold = cold;
        for (const u32 x: {0u, 1u}) {
            cold[2u * WorldLightingPass::kWorldEdge + x] = cell(0.0, 1u);
            hot[2u * WorldLightingPass::kWorldEdge + x] = cell(4095.0, 1u);
            glass_hot[2u * WorldLightingPass::kWorldEdge + x] = cell(4095.0, 2u);
            glass_cold[2u * WorldLightingPass::kWorldEdge + x] = cell(0.0, 2u);
        }

        const auto opaque_cold = renderResolvedCells(_, fixture, renderer, grid, cold, visuals);
        const auto opaque_hot = renderResolvedCells(_, fixture, renderer, grid, hot, visuals);
        const auto transparent_hot = renderResolvedCells(_, fixture, renderer, grid, glass_hot, visuals);
        const auto transparent_cold = renderResolvedCells(_, fixture, renderer, grid, glass_cold, visuals);

        const float opaque_cold_luma = opaque_cold.m_rgba[0][0] + opaque_cold.m_rgba[0][1] + opaque_cold.m_rgba[0][2];
        const float opaque_hot_luma = opaque_hot.m_rgba[0][0] + opaque_hot.m_rgba[0][1] + opaque_hot.m_rgba[0][2];
        PPR_TEST_ASSERT(opaque_hot_luma > opaque_cold_luma + 0.05f);
        for (u32 channel = 0u; channel < 3u; ++channel) {
            PPR_TEST_ASSERT(
                std::abs(transparent_hot.m_rgba[0][channel] - transparent_cold.m_rgba[0][channel]) <= 0.002f);
        }

        // Transparent receive-only cells use premultiplied authored opacity and
        // never add their thermal color. Compare with an otherwise identical
        // opaque response over the fixed clear color.
        const float3 ambient{0.6f, 0.5f, 0.4f};
        const auto opaque_ambient = renderResolvedCells(_, fixture, renderer, grid, cold, visuals, ambient);
        const auto transparent_ambient = renderResolvedCells(_, fixture, renderer, grid, glass_cold, visuals, ambient);
        const std::array<float, 3u> clear{0.1f, 0.1f, 0.2f};
        for (u32 channel = 0u; channel < 3u; ++channel) {
            const float expected = 0.5f * opaque_ambient.m_rgba[0][channel] + 0.5f * clear[channel];
            PPR_TEST_ASSERT(std::abs(transparent_ambient.m_rgba[0][channel] - expected) <= 0.01f);
        }

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL thermal opaque_cold={:.4f} opaque_hot={:.4f} transparent_hot={:.4f} "
                "transparent_cold={:.4f}",
                opaque_cold_luma, opaque_hot_luma, transparent_hot.m_rgba[0][0], transparent_cold.m_rgba[0][0]));
    };

    PPR_UNIT_TEST (gas_angular_mean_uses_the_decoded_dc_field) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        constexpr u32 edge = lighting::kFineCHEdge;
        Array<lighting::PackedCH> records(static_cast<std::size_t>(edge) * edge);
        for (auto &record: records) {
            const auto encoded = lighting::packCH(uniformCH(float3{0.25f, 0.5f, 0.75f}));
            PPR_TEST_ASSERT(encoded.has_value());
            record = *encoded;
        }

        auto &device = fixture.device();
        const auto fine = DisplayCHTest::upload(device, records);
        std::array<ProbeCase, 2u> cases{};
        cases[0].m_lookup = float4{1.0f, 1.0f, 0.0f, 0.0f};
        cases[1].m_lookup = float4{100.5f, 200.5f, 0.0f, 0.0f};
        const auto result = runProbe(fixture, "probeAngularMean", cases, nullptr, &fine);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL gas_mean actual=({:.6f},{:.6f},{:.6f})", float(result[0].x),
                float(result[0].y), float(result[0].z)));
        PPR_TEST_ASSERT(close3(float3{result[0].x, result[0].y, result[0].z}, float3{0.25f, 0.5f, 0.75f}, 0.005f));
        PPR_TEST_ASSERT(close3(float3{result[1].x, result[1].y, result[1].z}, float3{0.25f, 0.5f, 0.75f}, 0.005f));
    };

    // ------------------------------------------------------------------
    // background probe reconstruction
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (background_dc_bilinear_preserves_chromatic_edges_and_clamps) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        constexpr u32 edge = lighting::kFineCHEdge;
        const auto dcRecord = [](const float3 c0) {
            lighting::CH probe{};
            probe.m_coefficients[0] = c0;
            const auto packed = lighting::packCH(probe);
            PPR_TEST_ASSERT(packed.has_value());
            return *packed;
        };
        const auto red = dcRecord(float3{16.0f, 0.0f, 0.0f});
        const auto white = dcRecord(float3{1.0f, 1.0f, 1.0f});
        const auto dim = dcRecord(float3{4.0f, 4.0f, 4.0f});
        const auto bright = dcRecord(float3{8.0f, 8.0f, 8.0f});
        const auto ramp_low = dcRecord(float3{0.5f, 0.5f, 0.5f});
        const auto teal = dcRecord(float3{0.25f, 0.5f, 0.75f});

        // World X for a texel centre i is 2*i + 1 and a texel boundary is 2*i + 2.
        constexpr u32 chromatic_row = 3u;
        constexpr u32 ramp_row = 5u;
        constexpr u32 constant_row = 7u;
        // Four identical rows hold the same chromatic pattern, so the Y weights
        // sum to one at any phase inside the strip and these cases isolate the X
        // kernel exactly. Four more identical rows hold a constant field.
        constexpr u32 strip_first = 40u;
        constexpr u32 strip_middle = strip_first + 1u;
        constexpr u32 block_first = 44u;
        constexpr u32 block_middle = block_first + 1u;
        constexpr u32 strip_rows = 4u;
        Array<lighting::PackedCH> records(static_cast<std::size_t>(edge) * edge);
        for (u32 x = 0u; x < edge; ++x) {
            records[chromatic_row * edge + x] = teal;
            records[ramp_row * edge + x] = teal;
            records[constant_row * edge + x] = teal;
        }

        for (u32 row = strip_first; row < strip_first + strip_rows; ++row) {
            for (u32 x = 0u; x < edge; ++x) {
                records[row * edge + x] = teal;
            }
        }

        for (u32 row = block_first; row < block_first + strip_rows; ++row) {
            for (u32 x = 0u; x < edge; ++x) {
                records[row * edge + x] = teal;
            }
        }

        for (const u32 row: {chromatic_row, strip_first, strip_first + 1u, strip_first + 2u, strip_first + 3u}) {
            records[row * edge + 0u] = dim;
            records[row * edge + 1u] = red;
            records[row * edge + 2u] = white;
            records[row * edge + 3u] = white;
            records[row * edge + 4u] = red;
            records[row * edge + edge - 1u] = bright;
        }

        records[ramp_row * edge + 1u] = ramp_low;
        records[ramp_row * edge + 2u] = white;

        const auto field = DisplayCHTest::upload(fixture.device(), records);

        const float chromatic_y = 2.0f * static_cast<float>(chromatic_row) + 1.0f;
        const float ramp_y = 2.0f * static_cast<float>(ramp_row) + 1.0f;
        const float constant_y = 2.0f * static_cast<float>(constant_row) + 1.0f;
        const float strip_y = 2.0f * static_cast<float>(strip_middle) + 1.0f;
        const float block_y = 2.0f * static_cast<float>(block_middle) + 1.0f;
        std::array<ProbeCase, 12u> cases{};
        // The first eight are the original Task 1 fixture. Their rows are not
        // Y-constant, so the cubic footprint also reads the neighbouring published
        // rows and the reference below has to include them.
        cases[0].m_lookup = float4{6.0f, chromatic_y, 0.0f, 0.0f};
        cases[1].m_lookup = float4{5.0f, chromatic_y, 0.0f, 0.0f};
        cases[2].m_lookup = float4{3.0f, chromatic_y, 0.0f, 0.0f};
        cases[3].m_lookup = float4{9.0f, chromatic_y, 0.0f, 0.0f};
        cases[4].m_lookup = float4{4.0f, ramp_y, 0.0f, 0.0f};
        cases[5].m_lookup = float4{7.0f, constant_y, 0.0f, 0.0f};
        cases[6].m_lookup = float4{-5.0f, chromatic_y, 0.0f, 0.0f};
        cases[7].m_lookup = float4{2.0f * static_cast<float>(edge) + 5.0f, chromatic_y, 0.0f, 0.0f};
        // The last four sit inside the Y-constant regions: the strip midpoint, both
        // replicated borders of that strip, and the constant block.
        cases[8].m_lookup = float4{6.0f, strip_y, 0.0f, 0.0f};
        cases[9].m_lookup = float4{-5.0f, strip_y, 0.0f, 0.0f};
        cases[10].m_lookup = float4{2.0f * static_cast<float>(edge) + 5.0f, strip_y, 0.0f, 0.0f};
        cases[11].m_lookup = float4{2.0f * 100.0f + 1.0f, block_y, 0.0f, 0.0f};
        const auto result = runProbe(fixture, "probeBackgroundMean", cases, nullptr, &field);

        // Historical Task 1 evidence: plain bilinear weights returned (1,1,1),
        // (1,1,1), red, red, 0.75 grey, teal, dim and bright for the first eight
        // positions, because only the one row the sample sits on contributed. The
        // cubic footprint also reads the published neighbours, so the oracle is now
        // the reconstruction of the uploaded rows rather than a 2x2 blend.
        const auto grid = decodeDisplayProbes(records);
        constexpr float y0 = static_cast<float>(kInvSqrtTwoPi);
        for (u32 index = 0u; index < cases.size(); ++index) {
            const float4 lookup = cases[index].m_lookup;
            const ReferenceProbeSample reference = referenceProbeSample(grid, 0u, float2{lookup.x, lookup.y});
            const float3 actual{result[index].x, result[index].y, result[index].z};
            const float3 expected{
                static_cast<float>(reference.m_value.x) * y0, static_cast<float>(reference.m_value.y) * y0,
                static_cast<float>(reference.m_value.z) * y0};
            const float3 minimum{
                static_cast<float>(reference.m_minimum.x) * y0, static_cast<float>(reference.m_minimum.y) * y0,
                static_cast<float>(reference.m_minimum.z) * y0};
            const float3 maximum{
                static_cast<float>(reference.m_maximum.x) * y0, static_cast<float>(reference.m_maximum.y) * y0,
                static_cast<float>(reference.m_maximum.z) * y0};
            _.log(
                std::format(
                    "WORLD_LIGHTING_MATERIAL background_dc case={} actual=({:.9f},{:.9f},{:.9f}) "
                    "expected=({:.9f},{:.9f},{:.9f})",
                    index, float(actual.x), float(actual.y), float(actual.z), float(expected.x), float(expected.y),
                    float(expected.z)));

            // The grouped form lerps through the hardware sampler, whose sub-texel
            // fraction is quantized and whose binary16 filter output carries finite
            // precision, so the bound follows the footprint span and value instead of
            // a tuned epsilon. The exact kernel value is pinned below through the
            // terrain reader, which weights decoded taps in FP32.
            const float span = std::max({maximum.x - minimum.x, maximum.y - minimum.y, maximum.z - minimum.z});
            const float tolerance = hardwareBound(span, std::max({expected.x, expected.y, expected.z}));
            PPR_TEST_ASSERT(close3(actual, expected, tolerance));

            // Non-negative unit-sum weights keep the output inside the footprint's
            // own per-channel range. This alone would accept a wrong kernel, so it
            // accompanies the reference comparison rather than replacing it.
            PPR_TEST_ASSERT(actual.x >= minimum.x - tolerance);
            PPR_TEST_ASSERT(actual.x <= maximum.x + tolerance);
            PPR_TEST_ASSERT(actual.y >= minimum.y - tolerance);
            PPR_TEST_ASSERT(actual.y <= maximum.y + tolerance);
            PPR_TEST_ASSERT(actual.z >= minimum.z - tolerance);
            PPR_TEST_ASSERT(actual.z <= maximum.z + tolerance);
        }

        // Y-constant chromatic strip: [red 16, white 1, white 1, red 16] at the
        // halfway seam carries the warm [1,23,23,1]/48 weights, so the published C0
        // is 78/48 = 1.625 in red and 46/48 = 23/24 in green and blue. That blur is
        // the accepted contribution of this kernel.
        const auto expect_exact = [&](const u32 index, const float3 c0, const float span, const char *const label) {
            const float3 actual{result[index].x, result[index].y, result[index].z};
            const float3 expected = c0 * y0;
            _.log(
                std::format(
                    "WORLD_LIGHTING_MATERIAL background_dc_strip {} actual=({:.9f},{:.9f},{:.9f}) "
                    "expected=({:.9f},{:.9f},{:.9f})",
                    label, float(actual.x), float(actual.y), float(actual.z), float(expected.x), float(expected.y),
                    float(expected.z)));
            PPR_TEST_ASSERT(
                close3(actual, expected, hardwareBound(span, std::max({expected.x, expected.y, expected.z}))));
        };

        expect_exact(8u, float3{1.625f, 23.0f / 24.0f, 23.0f / 24.0f}, 16.0f, "midpoint");
        // Duplicated edge addresses keep their probability mass, so a phase outside
        // the field reproduces the border texel of the strip exactly.
        expect_exact(9u, float3{4.0f, 4.0f, 4.0f}, 0.0f, "left_border");
        expect_exact(10u, float3{8.0f, 8.0f, 8.0f}, 0.0f, "right_border");
        // Constant field preservation, including the Y direction.
        expect_exact(11u, float3{0.25f, 0.5f, 0.75f}, 0.5f, "constant_block");

        // The grouped hardware path can only reach the kernel value within that
        // sub-texel fraction, so the exact strip value is pinned through the terrain
        // reader, which weights the decoded taps in FP32 and shares this fixture.
        std::array<ProbeCase, 1u> exact_case{};
        exact_case[0].m_lookup = cases[8].m_lookup;
        Array<u32> resolved(static_cast<std::size_t>(WorldLightingPass::kCellCount), 1u);
        auto resolved_buffer = makeBuffer(
            fixture.device(), resolved.size() * sizeof(u32), sizeof(u32), resolved.data());
        const ResolvedProbeInput inputs{resolved_buffer.get()};
        const auto exact = runProbe(fixture, "probeFineTapBoundary", exact_case, nullptr, &field, nullptr, &inputs);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL background_dc_strip terrain_mean={:.9f} terrain_cosine={:.9f}",
                static_cast<float>(exact[0].x), static_cast<float>(exact[0].y)));
        PPR_TEST_ASSERT(std::abs(exact[0].x - 1.625f * y0) <= kReconstructionTolerance);
        PPR_TEST_ASSERT(std::abs(exact[0].y) <= kReconstructionTolerance);
    };

    // Provenance of the p95 budget for this calibrated field: .00437021 recorded
    // for the historical bilinear reader (.00438077 re-measured in this tree),
    // .00193533 for the removed prefiltered cubic reader, and .00657570 for the
    // accepted deterministic cubic B-spline. That kernel reads four addresses per
    // axis without a prefilter, so it is a smoothing approximant of the published
    // samples and its floor is higher than bilinear's. The calibration still pins
    // the world-to-lattice mapping; the gate below contracts that kernel, and the
    // reader is asserted against the kernel's own 16-tap reference separately.
    PPR_UNIT_TEST (background_dc_bilinear_smooth_fixture_p95) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        // Fixed calibration and lattice phase from p1_readers.txt; the oracle
        // is the continuous shadow, not another implementation of the reader.
        const auto incident = [](const double x, const double y) {
            return 0.019478148417044136 +
                   0.19670215942175717 / (1.0 + std::exp((y - 76.0 - 0.294 * x) / (13.3 + 0.084 * x)));
        };
        constexpr double pitch = (720.0 / (2.0 * 7.880)) * 0.333333;
        constexpr double phase_x = 0.08;
        constexpr double phase_y = 0.2;
        constexpr u32 edge = lighting::kFineCHEdge;
        constexpr u32 calibrated_extent = 16u;
        Array<lighting::PackedCH> records(static_cast<std::size_t>(edge) * edge);
        for (u32 y = 0u; y < calibrated_extent; ++y) {
            for (u32 x = 0u; x < calibrated_extent; ++x) {
                const double centre_x = (static_cast<double>(x) - phase_x) * 2.0 * pitch;
                const double centre_y = (static_cast<double>(y) - phase_y) * 2.0 * pitch;
                double mean = 0.0;
                for (const double dy: {-0.5 * pitch, 0.5 * pitch}) {
                    for (const double dx: {-0.5 * pitch, 0.5 * pitch}) {
                        mean += 0.25 * incident(centre_x + dx, centre_y + dy);
                    }
                }

                const float radiance = static_cast<float>(mean);
                const auto packed = lighting::packCH(uniformCH(float3{radiance, radiance, radiance}));
                PPR_TEST_ASSERT(packed.has_value());
                records[y * edge + x] = *packed;
            }
        }
        const auto field = DisplayCHTest::upload(fixture.device(), records);

        std::vector<ProbeCase> cases;
        std::vector<double> expected;
        for (int y = 48; y <= 220; ++y) {
            for (int x = 64; x <= 260; ++x) {
                const double px = static_cast<double>(x);
                const double py = static_cast<double>(y);
                const float fx = static_cast<float>(px / (2.0 * pitch) + phase_x);
                const float fy = static_cast<float>(py / (2.0 * pitch) + phase_y);

                ProbeCase query{};
                query.m_lookup = float4{fx * 2.0f + 1.0f, fy * 2.0f + 1.0f, 0.0f, 0.0f};
                cases.push_back(query);
                expected.push_back(incident(px, py));
            }
        }

        const auto bilinear = runProbe(fixture, "probeBackgroundMean", cases, nullptr, &field);
        const auto repeat = runProbe(fixture, "probeBackgroundMean", cases, nullptr, &field);
        const auto p95 = [&](const std::span<const float4> samples) {
            std::vector<double> errors;
            errors.reserve(samples.size());
            for (std::size_t i = 0u; i < samples.size(); ++i) {
                errors.push_back(std::abs(static_cast<double>(samples[i].x) - expected[i]));
            }

            const std::size_t index = (95u * errors.size() + 99u) / 100u - 1u;
            std::ranges::nth_element(errors, errors.begin() + static_cast<std::ptrdiff_t>(index));
            return errors[index];
        };

        double squared = 0.0;
        for (std::size_t i = 0u; i < repeat.size(); ++i) {
            const double delta = static_cast<double>(repeat[i].x) - static_cast<double>(bilinear[i].x);
            squared += delta * delta;
        }

        const double bilinear_p95 = p95(bilinear);
        const double sparkle = std::sqrt(squared / static_cast<double>(repeat.size()));

        // The same 16-tap reference over the same uploaded rows separates the
        // kernel's own error from any reader error. The p95 below is measured
        // against the continuous shadow, so it contracts the accepted kernel; this
        // comparison contracts the reader against that kernel, so a changed
        // footprint, clamping order or weight still fails here. The bound follows
        // the data rather than a tuned epsilon: the grouped hardware sampler
        // reconstructs an RGBA16F field, so it carries the device's sub-texel
        // fraction step over each footprint span plus the filter's binary16 output
        // precision.
        const auto grid = decodeDisplayProbes(records);
        std::vector<float4> reference;
        reference.reserve(cases.size());
        double reference_delta = 0.0;
        double reference_bound = 0.0;
        for (std::size_t i = 0u; i < cases.size(); ++i) {
            const ProbeCase &query = cases[i];
            const ReferenceProbeSample sample = referenceProbeSample(
                grid, 0u, float2{query.m_lookup.x, query.m_lookup.y});
            const double value = sample.m_value.x * kInvSqrtTwoPi;
            const float span = static_cast<float>(std::max(
                {sample.m_maximum.x - sample.m_minimum.x, sample.m_maximum.y - sample.m_minimum.y,
                    sample.m_maximum.z - sample.m_minimum.z}));

            reference.push_back(float4{static_cast<float>(value), 0.0f, 0.0f, 0.0f});
            reference_delta = (std::max) (reference_delta, std::abs(static_cast<double>(bilinear[i].x) - value));
            reference_bound = (std::max) (reference_bound,
                static_cast<double>(hardwareBound(span, static_cast<float>(value))));
        }

        const double reference_p95 = p95(reference);
        std::println(
            "BACKGROUND_DC_CALIBRATED samples={} bilinear_p95={:.8f} reference_p95={:.8f} "
            "reference_delta={:.9f} reference_bound={:.9f} static_repeat_rms={:.8f}",
            expected.size(), bilinear_p95, reference_p95, reference_delta, reference_bound, sparkle);

        // Provenance of both numbers. Plain bilinear measured .00438077 on this
        // fixture. The accepted cubic B-spline reads four addresses per axis with no
        // prefilter, so its smoothing bias against the continuous shadow floors at
        // .00657570 for the same uploaded rows; that floor is the reference above,
        // and the reader is asserted against it separately. Only the kernel is
        // re-baselined here; the reader-vs-reference contract is unchanged in
        // strength.
        PPR_TEST_ASSERT(bilinear_p95 < 0.0075);
        PPR_TEST_ASSERT(reference_delta <= reference_bound);
        PPR_TEST_ASSERT(std::abs(bilinear_p95 - reference_p95) <= 2e-6);
        PPR_TEST_ASSERT(sparkle <= 0.0001);
    };

    // The cubic B-spline weights are non-negative, sum to one and have their first
    // moment at the sample position, so the deterministic reconstruction reproduces
    // an affine probe ramp exactly. A per-pair nonlinearity bands the interior of
    // the response while keeping its knots and midpoints, which this gate catches
    // and the knot-only leaves cannot.
    PPR_UNIT_TEST (display_field_b_spline_reproduces_a_smooth_affine_ramp) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        constexpr u32 edge = lighting::kFineCHEdge;
        // One authored ramp replicated over the square published field, so the Y
        // weights sum to one and the reconstruction is one-dimensional. The ramp's
        // DC mean and first cosine are affine in the probe index, and it is smooth
        // enough that the packed AC step stays small.
        constexpr float kMeanOrigin = 0.25f;
        constexpr float kMeanSlope = 0.002f;
        constexpr float kCosineOrigin = -0.5f;
        constexpr float kCosineSlope = 0.001f;
        Array<lighting::PackedCH> row(edge);
        for (u32 probe = 0u; probe < edge; ++probe) {
            const float mean = kMeanOrigin + kMeanSlope * static_cast<float>(probe);
            const float cosine = kCosineOrigin + kCosineSlope * static_cast<float>(probe);
            const auto encoded = lighting::packCH(
                directionalCH(float3{mean, mean, mean}, float3{cosine, cosine, cosine}));
            PPR_TEST_ASSERT(encoded.has_value());
            row[probe] = *encoded;
        }

        Array<lighting::PackedCH> records(static_cast<std::size_t>(edge) * edge);
        for (u32 y = 0u; y < edge; ++y) {
            for (u32 x = 0u; x < edge; ++x) {
                records[y * edge + x] = row[x];
            }
        }

        const auto field = DisplayCHTest::upload(fixture.device(), records);
        const auto grid = decodeDisplayProbes(records);

        // Interior probe phases across a pair boundary, so the gate covers the
        // banding a per-pair nonlinearity would introduce.
        constexpr u32 kProbeBase = 200u;
        constexpr std::array<float, 6u> kOffsets{0.0f, 0.13f, 0.37f, 0.5f, 0.61f, 0.89f};
        std::array<ProbeCase, kOffsets.size()> cases{};
        for (u32 index = 0u; index < cases.size(); ++index) {
            const float position = 2.0f * (static_cast<float>(kProbeBase) + kOffsets[index]) + 1.0f;
            cases[index].m_lookup = float4{position, 1.0f, 0.0f, 0.0f};
        }

        const auto background = runProbe(fixture, "probeBackgroundMean", cases, nullptr, &field);

        // The terrain reader reports the sampled cell identity beside the
        // coefficients, so it needs the published rows it samples.
        Array<u32> resolved(static_cast<std::size_t>(WorldLightingPass::kWorldEdge) * 2u, 1u);
        auto resolved_buffer = makeBuffer(
            fixture.device(), resolved.size() * sizeof(u32), sizeof(u32), resolved.data());
        const ResolvedProbeInput inputs{resolved_buffer.get()};
        const auto terrain = runProbe(fixture, "probeFineTapBoundary", cases, nullptr, &field, nullptr, &inputs);

        for (u32 index = 0u; index < cases.size(); ++index) {
            const float probe = static_cast<float>(kProbeBase) + kOffsets[index];
            const float expected_mean = kMeanOrigin + kMeanSlope * probe;
            const float expected_cosine = kCosineOrigin + kCosineSlope * probe;
            const float2 position{cases[index].m_lookup.x, cases[index].m_lookup.y};
            const ReferenceProbeSample reference_dc = referenceProbeSample(grid, 0u, position);
            const ReferenceProbeSample reference_ac = referenceProbeSample(grid, 1u, position);
            const float reference_mean = static_cast<float>(reference_dc.m_value.x * kInvSqrtTwoPi);
            const float reference_cosine = static_cast<float>(reference_ac.m_value.x * kInvSqrtPi);
            _.log(
                std::format(
                    "WORLD_LIGHTING_MATERIAL affine_ramp probe={:.2f} background={:.6f} terrain_dc={:.6f} "
                    "terrain_ac={:.6f} affine=({:.6f},{:.6f}) reference=({:.6f},{:.6f})",
                    probe, static_cast<float>(background[index].x), static_cast<float>(terrain[index].x),
                    static_cast<float>(terrain[index].y), expected_mean, expected_cosine, reference_mean,
                    reference_cosine));
        }

        for (u32 index = 0u; index < cases.size(); ++index) {
            const float probe = static_cast<float>(kProbeBase) + kOffsets[index];
            const float expected_mean = kMeanOrigin + kMeanSlope * probe;
            const float expected_cosine = kCosineOrigin + kCosineSlope * probe;
            const float2 position{cases[index].m_lookup.x, cases[index].m_lookup.y};
            const ReferenceProbeSample reference_dc = referenceProbeSample(grid, 0u, position);
            const ReferenceProbeSample reference_ac = referenceProbeSample(grid, 1u, position);
            const float reference_mean = static_cast<float>(reference_dc.m_value.x * kInvSqrtTwoPi);
            const float reference_cosine = static_cast<float>(reference_ac.m_value.x * kInvSqrtPi);
            const float span = static_cast<float>(std::max(
                {reference_dc.m_maximum.x - reference_dc.m_minimum.x,
                    reference_dc.m_maximum.y - reference_dc.m_minimum.y,
                    reference_dc.m_maximum.z - reference_dc.m_minimum.z}));

            // Kernel agreement with the independent reference over the same
            // published samples, then reproduction of the authored affine ramp to
            // the precision the published DC and AC can carry. Only the grouped
            // background path takes the hardware-filtering bound; the terrain reader
            // weights decoded taps itself.
            PPR_TEST_ASSERT(std::abs(background[index].x - reference_mean) <= hardwareBound(span, reference_mean));
            PPR_TEST_ASSERT(std::abs(terrain[index].x - reference_mean) <= kReconstructionTolerance);
            PPR_TEST_ASSERT(std::abs(terrain[index].y - reference_cosine) <= kReconstructionTolerance);
            PPR_TEST_ASSERT(std::abs(background[index].x - expected_mean) <= kPackedPrecision);
            PPR_TEST_ASSERT(std::abs(terrain[index].x - expected_mean) <= kPackedPrecision);
            PPR_TEST_ASSERT(std::abs(terrain[index].y - expected_cosine) <= kPackedPrecision);
        }
    };

    // ------------------------------------------------------------------
    // side-selected background reconstruction
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (background_probe_exclusion_preserves_constant_and_separates_diagonal_sides) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        struct Exclusion {
            std::array<u32, 4u> m_selectors{};
            std::array<u32, 2u> m_side_a{};
            std::array<u32, 2u> m_side_b{};
        };
        static_assert(sizeof(Exclusion) == WorldLightingPass::kProbeExclusionStride);
        constexpr u32 edge = lighting::kFineCHEdge;
        std::vector<Exclusion> records(edge * edge);
        const auto select = [](Exclusion &probe, const u32 lane, const u32 side) {
            probe.m_selectors[lane / 16u] |= side << ((lane % 16u) * 2u);
        };
        const std::array<u32, 2u> colour_a{0x40003c00u, 0x4400u};
        const std::array<u32, 2u> colour_b{0x44004000u, 0x3c00u};
        auto &diagonal = records[edge + 1u];
        select(diagonal, 27u, 1u);
        select(diagonal, 36u, 2u);
        diagonal.m_side_a = colour_a;
        diagonal.m_side_b = colour_b;

        // A pocket just inside a 2x2 block corner attains the stencil bound.
        constexpr u32 pocket_x = 16u;
        auto &pocket = records[edge + pocket_x / 2u];
        select(pocket, 27u, 1u);
        pocket.m_side_a = colour_a;

        // The same constant with a different, partial tap mask.
        for (const u32 tap_x: {15u, 16u, 17u}) {
            auto &tap = records[edge + tap_x];
            select(tap, 3u * 8u + (32u - 2u * tap_x + 3u), 1u);
            tap.m_side_a = colour_a;
        }

        // All-open footprint delegates to the ordinary cubic reconstruction.
        for (u32 y = 0u; y < 4u; ++y) {
            for (u32 x = 23u; x <= 26u; ++x) {
                auto &tap = records[y * edge + x];
                tap.m_selectors.fill(0x55555555u);
                tap.m_side_a[1] = 0x3c000000u;
            }
        }
        const auto sidecar = makeBuffer(
            fixture.device(), records.size() * sizeof(Exclusion), sizeof(Exclusion), records.data());
        std::vector<lighting::PackedCH> dc(edge * edge);
        for (u32 y = 0u; y < 4u; ++y) {
            for (u32 x = 23u; x <= 26u; ++x) {
                const auto packed = lighting::packCH(uniformCH(float3{float(x), float(y), 1.0f}));
                PPR_TEST_ASSERT(packed.has_value());
                dc[y * edge + x] = *packed;
            }
        }
        const auto field = DisplayCHTest::upload(fixture.device(), dc, edge);

        std::array<ProbeCase, 5u> cases{};
        cases[0].m_lookup = float4{2.0f, 2.0f, 0.0f, 0.0f};
        cases[1].m_lookup = float4{3.0f, 3.0f, 0.0f, 0.0f};
        cases[2].m_lookup = float4{float(pocket_x), 2.0f, 0.0f, 0.0f};
        cases[3].m_lookup = float4{32.25f, 2.25f, 0.0f, 0.0f};
        cases[4].m_lookup = float4{50.25f, 3.25f, 0.0f, 0.0f};
        const auto selected = runProbe(
            fixture, "probeExcludedBackground", cases, nullptr, &field, nullptr, nullptr, sidecar.get());
        const auto mean = runProbe(fixture, "probeBackgroundMean", std::span{cases}.last<1>(), nullptr, &field);

        constexpr float bound = (23.0f / 48.0f) * (23.0f / 48.0f);
        constexpr float y0 = static_cast<float>(kInvSqrtTwoPi);
        for (const auto &v: selected) {
            PPR_TEST_ASSERT(v.w >= bound - 1.0e-7f);
        }
        PPR_TEST_ASSERT(std::abs(selected[2].w - bound) < 1.0e-7f and selected[3].w > selected[2].w);
        for (const u32 i: {0u, 2u, 3u}) {
            PPR_TEST_ASSERT(selected[i].x == y0 and selected[i].y == 2.0f * y0 and selected[i].z == 4.0f * y0);
        }
        PPR_TEST_ASSERT(selected[1].x == 2.0f * y0 and selected[1].y == 4.0f * y0 and selected[1].z == y0);
        PPR_TEST_ASSERT(selected[4].x == mean[0].x and selected[4].y == mean[0].y and selected[4].z == mean[0].z);

        std::array<ProbeCase, 3u> topology{};
        topology[0].m_base = float4{27.0f, 36.0f, 0.0f, 0.0f};
        topology[1].m_base = float4{27.0f, 35.0f, 0.0f, 0.0f};
        topology[2].m_base = float4{31.0f, 32.0f, 0.0f, 0.0f};
        const auto components = runProbe(fixture, "probeExclusionConnectivity", topology);
        PPR_TEST_ASSERT(components[0].x == 0.0f and components[1].x == 1.0f and components[2].x == 0.0f);
    };

    // ------------------------------------------------------------------
    // archived stochastic texture filtering
    // ------------------------------------------------------------------

    // The archived 4x pilot replaces the deterministic footprint of both readers
    // with one joint draw. The production readers now stay deterministic, so the
    // probe resolves that draw explicitly against the same key. The published
    // field tags every footprint tap with a unique (DC, AC) pair, so the returned
    // values identify the selected address: DC encodes the X residue and AC the Y
    // residue. That makes the test check the address itself, that DC and AC come
    // from it together, that the value is unweighted, and that both readers share
    // one draw.
    PPR_UNIT_TEST (fine_ch_stochastic_draw_selects_one_joint_tap_for_a_fixed_key) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        constexpr u32 edge = lighting::kFineCHEdge;
        Array<lighting::PackedCH> records(static_cast<std::size_t>(edge) * edge);
        for (u32 y = 0u; y < edge; ++y) {
            for (u32 x = 0u; x < edge; ++x) {
                const float mean = 1.0f + static_cast<float>(x & 3u);
                const float cosine = 0.25f + 0.25f * static_cast<float>(y & 3u);
                const auto encoded = lighting::packCH(
                    directionalCH(float3{mean, mean, mean}, float3{cosine, cosine, cosine}));
                PPR_TEST_ASSERT(encoded.has_value());
                records[y * edge + x] = *encoded;
            }
        }

        const auto field = DisplayCHTest::upload(fixture.device(), records);
        const auto grid = decodeDisplayProbes(records);

        // Probe coordinate (10.5, 9.5): the footprint covers probes 9..12 by 8..11,
        // whose residues are distinct in both axes.
        const float2 kPosition{22.0f, 20.0f};
        const int2 kRasterPixel{128, 96};
        const int2 kBase{10, 9};

        // The sixteen decoded taps of that footprint, unweighted. Duplicated edge
        // addresses cannot occur this far from the borders.
        std::array<std::array<float, 2u>, 16u> taps{};
        for (u32 tap_y = 0u; tap_y < 4u; ++tap_y) {
            for (u32 tap_x = 0u; tap_x < 4u; ++tap_x) {
                const int x = std::clamp(kBase.x - 1 + static_cast<int>(tap_x), 0, static_cast<int>(edge) - 1);
                const int y = std::clamp(kBase.y - 1 + static_cast<int>(tap_y), 0, static_cast<int>(edge) - 1);
                const auto &probe = grid.m_probes[static_cast<std::size_t>(y) * edge + static_cast<std::size_t>(x)];
                taps[tap_y * 4u + tap_x] = {
                    static_cast<float>(static_cast<double>(probe.m_coefficients[0].x) * kInvSqrtTwoPi),
                    static_cast<float>(static_cast<double>(probe.m_coefficients[1].x) * kInvSqrtPi)};
            }
        }

        // Case 0 is the deterministic gate; the others are the four phases of the
        // four raster samples over four accepted cycles, so the phase, the sample and
        // the temporal sequence each have to move the draw.
        constexpr u32 kCycles = 4u;
        constexpr u32 kCaseCount = 1u + 4u * 4u * kCycles;
        std::array<ProbeCase, kCaseCount> cases{};
        for (u32 index = 0u; index < cases.size(); ++index) {
            const u32 step = index == 0u ? 0u : index - 1u;
            const u32 cycle = index == 0u ? 0u : step / 16u;
            const u32 phase = index == 0u ? 0u : (step % 16u) / 4u;
            const u32 raster_sample = index == 0u ? 0u : step % 4u;
            const u32 sampling = index == 0u ? 0u : GridPass::packSamplingKey(phase, true, cycle);
            cases[index].m_lookup = float4{kPosition.x, kPosition.y, 0.0f, 0.0f};
            cases[index].m_parameters = float4{
                static_cast<float>(sampling), static_cast<float>(kRasterPixel.x), static_cast<float>(kRasterPixel.y),
                static_cast<float>(raster_sample)};
        }

        const auto first = runProbe(fixture, "probeStochasticDraw", cases, nullptr, &field);
        const auto repeat = runProbe(fixture, "probeStochasticDraw", cases, nullptr, &field);

        // The deterministic gate still reconstructs the weighted footprint, and both
        // readers agree on it because they share the kernel.
        const float deterministic_dc = static_cast<float>(
            referenceProbeSample(grid, 0u, kPosition).m_value.x * kInvSqrtTwoPi);
        const float deterministic_ac = static_cast<float>(
            referenceProbeSample(grid, 1u, kPosition).m_value.x * kInvSqrtPi);
        PPR_TEST_ASSERT(std::abs(first[0].x - deterministic_dc) <= hardwareBound(3.0f, deterministic_dc));
        PPR_TEST_ASSERT(std::abs(first[0].y - deterministic_dc) <= kReconstructionTolerance);
        PPR_TEST_ASSERT(std::abs(first[0].z - deterministic_ac) <= kReconstructionTolerance);

        std::array<bool, 16u> hit{};
        for (u32 index = 1u; index < cases.size(); ++index) {
            // Unweighted: the value is one footprint tap, never the blended sum.
            u32 matched = 16u;
            for (u32 tap = 0u; tap < taps.size(); ++tap) {
                if (std::abs(first[index].y - taps[tap][0]) <= kReconstructionTolerance and
                    std::abs(first[index].z - taps[tap][1]) <= kReconstructionTolerance) {
                    matched = tap;
                    break;
                }
            }

            _.log(
                std::format(
                    "WORLD_LIGHTING_MATERIAL stochastic_draw case={} tap={} background={:.6f} dc={:.6f} ac={:.6f}",
                    index, matched, static_cast<float>(first[index].x), static_cast<float>(first[index].y),
                    static_cast<float>(first[index].z)));

            // DC and AC from the same address: the pair is one of the sixteen taps.
            PPR_TEST_ASSERT(matched < taps.size());
            hit[matched] = true;

            // Both readers share the draw, so the background DC is that same address.
            PPR_TEST_ASSERT(std::abs(first[index].x - first[index].y) <= kReconstructionTolerance);

            // A fixed key is reproducible.
            PPR_TEST_ASSERT(
                first[index].x == repeat[index].x and
                first[index].y == repeat[index].y and
                first[index].z == repeat[index].z);
        }

        // The phase, sample and cycle must move the draw: one address for every key
        // would mean the key is ignored.
        PPR_TEST_ASSERT(std::count(hit.begin(), hit.end(), true) >= 4);
    };

    // The pilot's draw has to be a shaped sequence, not per-pixel white noise. A
    // per-pixel hash gives four nearly identical draws inside one pixel and
    // uncorrelated neighbours, which reads as speckle; the interleaved-gradient
    // construction instead spreads neighbours, separates the four raster samples and
    // keeps moving across accepted cycles. This pins those three properties.
    PPR_UNIT_TEST (stochastic_draw_sequence_is_spread_in_space_and_time) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        constexpr u32 kRowPixels = 64u;
        constexpr u32 kRowFirst = 100u;
        constexpr u32 kRowY = 100u;
        constexpr u32 kTemporalCycles = 8u;
        constexpr u32 kSamplePixels = 8u;

        const auto make_case = [](const u32 pixel_x, const u32 pixel_y, const u32 raster_sample, const u32 phase,
                                   const u32 cycle) {
            ProbeCase query{};
            query.m_lookup = float4{0.0f, 0.0f, 0.0f, 0.0f};
            query.m_parameters = float4{
                static_cast<float>(GridPass::packSamplingKey(phase, true, cycle)), static_cast<float>(pixel_x),
                static_cast<float>(pixel_y), static_cast<float>(raster_sample)};
            return query;
        };

        // Maximum gap of the sorted values plus the lag-one correlation of the
        // sequence in its original order: a shuffled/clumped sequence has a large gap
        // and a non-negative neighbour correlation.
        const auto spread = [](const std::vector<float> &values) {
            double mean = 0.0;
            for (const float value: values) {
                mean += static_cast<double>(value);
            }
            mean /= static_cast<double>(values.size());

            double variance = 0.0;
            double covariance = 0.0;
            for (std::size_t index = 0u; index < values.size(); ++index) {
                const double delta = static_cast<double>(values[index]) - mean;
                variance += delta * delta;
                if (index + 1u < values.size()) {
                    covariance += delta * (static_cast<double>(values[index + 1u]) - mean);
                }
            }

            std::vector<float> sorted = values;
            std::ranges::sort(sorted);
            double gap = 0.0;
            for (std::size_t index = 1u; index < sorted.size(); ++index) {
                gap = (std::max) (gap, static_cast<double>(sorted[index] - sorted[index - 1u]));
            }

            PPR_TEST_ASSERT(variance > 0.0);
            return std::pair{gap, covariance / variance};
        };

        const auto distinct = [](const std::vector<float> &values) {
            std::vector<float> sorted = values;
            std::ranges::sort(sorted);
            for (std::size_t index = 1u; index < sorted.size(); ++index) {
                if (std::abs(sorted[index] - sorted[index - 1u]) <= 1e-6f)
                    return false;
            }
            return true;
        };

        // Neighbouring pixels at one sample, phase and cycle: distinct values, even
        // coverage of [0,1) and strongly anti-correlated neighbours.
        std::vector<ProbeCase> row;
        row.reserve(kRowPixels);
        for (u32 index = 0u; index < kRowPixels; ++index) {
            row.push_back(make_case(kRowFirst + index, kRowY, 0u, 0u, 0u));
        }

        const auto row_draws = runProbe(fixture, "probeStochasticSequence", row);
        std::vector<float> row_u;
        std::vector<float> row_v;
        row_u.reserve(row_draws.size());
        row_v.reserve(row_draws.size());
        for (const float4 &draw: row_draws) {
            row_u.push_back(draw.x);
            row_v.push_back(draw.y);
        }

        const auto [row_u_gap, row_u_lag] = spread(row_u);
        const auto [row_v_gap, row_v_lag] = spread(row_v);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL stochastic_sequence row gap=({:.4f},{:.4f}) lag=({:+.3f},{:+.3f})", row_u_gap,
                row_v_gap, row_u_lag, row_v_lag));
        PPR_TEST_ASSERT(distinct(row_u) and distinct(row_v));
        PPR_TEST_ASSERT(row_u_gap <= 0.1 and row_v_gap <= 0.1);
        PPR_TEST_ASSERT(row_u_lag <= -0.2 and row_v_lag <= -0.1);

        // Four raster samples of one pixel must separate; the per-pixel hash kept them
        // one stratum apart.
        std::vector<ProbeCase> samples;
        for (u32 pixel = 0u; pixel < kSamplePixels; ++pixel) {
            for (u32 raster_sample = 0u; raster_sample < 4u; ++raster_sample) {
                samples.push_back(make_case(kRowFirst + pixel, kRowY, raster_sample, 0u, 0u));
            }
        }

        const auto sample_draws = runProbe(fixture, "probeStochasticSequence", samples);
        double sample_gap = 1.0;
        for (u32 pixel = 0u; pixel < kSamplePixels; ++pixel) {
            std::vector<float> values;
            for (u32 raster_sample = 0u; raster_sample < 4u; ++raster_sample) {
                values.push_back(sample_draws[pixel * 4u + raster_sample].x);
            }

            std::ranges::sort(values);
            for (std::size_t index = 1u; index < values.size(); ++index) {
                sample_gap = (std::min) (sample_gap, static_cast<double>(values[index] - values[index - 1u]));
            }
        }

        _.log(std::format("WORLD_LIGHTING_MATERIAL stochastic_sequence sample_gap={:.4f}", sample_gap));
        PPR_TEST_ASSERT(sample_gap >= 0.08);

        // The phase and the accepted cycle both have to advance the sequence.
        std::vector<ProbeCase> temporal;
        for (u32 cycle = 0u; cycle < kTemporalCycles; ++cycle) {
            for (u32 phase = 0u; phase < 4u; ++phase) {
                temporal.push_back(make_case(kRowFirst, kRowY, 0u, phase, cycle));
            }
        }

        const auto temporal_draws = runProbe(fixture, "probeStochasticSequence", temporal);
        std::vector<float> temporal_u;
        std::vector<float> temporal_v;
        for (const float4 &draw: temporal_draws) {
            temporal_u.push_back(draw.x);
            temporal_v.push_back(draw.y);
        }

        PPR_TEST_ASSERT(distinct(temporal_u) and distinct(temporal_v));

        // A replayed key reproduces the identical draw sequence.
        const auto repeat = runProbe(fixture, "probeStochasticSequence", temporal);
        for (std::size_t index = 0u; index < repeat.size(); ++index) {
            PPR_TEST_ASSERT(repeat[index].x == temporal_draws[index].x and repeat[index].y == temporal_draws[index].y);
        }
    };

    // The frame word is the readers' only gate, so its layout is pinned here: zero
    // keeps every reader deterministic, the phase rides two bits, the history flag
    // one and the accepted cycle eight.
    PPR_UNIT_TEST (grid_frame_sampling_key_carries_the_committed_phase_history_and_cycle) {
        PPR_TEST_ASSERT(GridPass::packSamplingKey(0u, false, 0u) == 0u);
        PPR_TEST_ASSERT(GridPass::packSamplingKey(3u, false, 0u) == 0u);
        PPR_TEST_ASSERT(GridPass::packSamplingKey(3u, false, 200u) == 0u);
        PPR_TEST_ASSERT(GridPass::packSamplingKey(0u, true, 0u) == GridPass::kFrameSamplingHasHistory);
        PPR_TEST_ASSERT(GridPass::packSamplingKey(2u, true, 0u) == 6u);
        PPR_TEST_ASSERT(GridPass::packSamplingKey(0u, true, 1u) == ((1u << 8u) | 4u));
        PPR_TEST_ASSERT(GridPass::packSamplingKey(2u, true, 3u) == ((3u << 8u) | 6u));
        PPR_TEST_ASSERT((GridPass::packSamplingKey(1u, true, 7u) & GridPass::kFrameSamplingPhaseMask) == 1u);
        PPR_TEST_ASSERT(GridPass::packSamplingKey(7u, true, 5u) == GridPass::packSamplingKey(3u, true, 5u));
        // The cycle field is exactly eight bits; the pass wraps its counter there.
        PPR_TEST_ASSERT(GridPass::packSamplingKey(1u, true, 256u) == GridPass::packSamplingKey(1u, true, 0u));
        PPR_TEST_ASSERT(GridPass::packSamplingKey(1u, true, 255u) == GridPass::packSamplingKey(1u, true, 511u));

        // The pass carries the packed word into the frame upload, and its default is
        // the deterministic path the 1x and fixture frames use.
        GridPass grid{};
        PPR_TEST_ASSERT(grid.samplingKeyForTest() == 0u);

        Camera camera{ECameraProjection::orthographic};
        CameraModel model{};
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{int2{0, 0}, int2{4, 4}}, ViewportLayout{}});
        const auto snapshot = camera.getSnapshot();
        PPR_TEST_ASSERT(
            not grid.update(TimeSpan{}, snapshot, false, float2{1.0f, 1.0f}, GridPass::packSamplingKey(1u, true, 9u)));
        PPR_TEST_ASSERT(grid.samplingKeyForTest() == ((9u << 8u) | 5u));
        PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot, false, float2{1.0f, 1.0f}, 0u));
        PPR_TEST_ASSERT(grid.samplingKeyForTest() == 0u);
    };

    // ------------------------------------------------------------------
    // retained inspection overlay
    // ------------------------------------------------------------------
    // The real world_lighting_inspect.slang is rendered standalone against
    // controlled published records. The assertions decode the same records on
    // the CPU, so a view that silently changes its mapping fails here.

    struct alignas(16) InspectionFrame {
        float4x4 m_inverse_view_projection{identity_v};
        u32 m_diagnostic{};
        u32 m_encode_srgb{};
        float m_cells_per_metre{1.0f};
        u32 m_reserved{};
    };

    static_assert(sizeof(InspectionFrame) == 80u and alignof(InspectionFrame) == 16u);
    static_assert(PPR_OFFSETOF(InspectionFrame, m_cells_per_metre) == 72u);

    [[nodiscard]] CameraSnapshot inspectionCamera() noexcept {
        CameraSnapshot camera{};
        const float world_edge = static_cast<float>(WorldLightingPass::kWorldEdge);
        camera.m_origin = float3{0.0f, 0.0f, -1.0f};
        camera.m_view = float4x4::translate(0.0f, 0.0f, 1.0f);
        camera.m_projection = rhi::getOrthoMatrix(world_edge, world_edge);
        camera.m_view_projection = camera.m_view * camera.m_projection;
        camera.m_invert_view_projection = inverse(camera.m_view_projection);
        camera.m_viewport_size = float2{world_edge, world_edge};
        camera.m_aspect_ratio = 1.0f;
        return camera;
    }

    // A translated/zoomed camera over a native-cell span at the gameplay cell
    // metric. The shader unprojects to metres and converts once, so the CPU
    // mirror here must carry the same cells-per-metre scalar.
    [[nodiscard]] CameraSnapshot inspectionMetricCamera(
        const float cells_per_metre, const float2 min_native, const float2 span_native) noexcept {
        CameraSnapshot camera{};
        const float3 origin{min_native.x / cells_per_metre, min_native.y / cells_per_metre, -1.0f};
        camera.m_origin = origin;
        camera.m_view = float4x4::translate(-origin.x, -origin.y, 1.0f);
        camera.m_projection = rhi::getOrthoMatrix(span_native.x / cells_per_metre, span_native.y / cells_per_metre);
        camera.m_view_projection = camera.m_view * camera.m_projection;
        camera.m_invert_view_projection = inverse(camera.m_view_projection);
        camera.m_viewport_size = span_native;
        camera.m_aspect_ratio = span_native.x / span_native.y;
        return camera;
    }

    // CPU mirror of the shader's worldOnPlane: pixel -> native cell coordinate.
    [[nodiscard]] float2 inspectionNativeAt(
        const CameraSnapshot &camera, const float2 pixel, const float cells_per_metre, const int2 extent) noexcept {
        const float2 uv{pixel.x / static_cast<float>(extent.x), pixel.y / static_cast<float>(extent.y)};
        const float2 ndc{uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f};

        float4 near_h = float4{ndc.x, ndc.y, 0.0f, 1.0f} * camera.m_invert_view_projection;
        float4 far_h = float4{ndc.x, ndc.y, 1.0f, 1.0f} * camera.m_invert_view_projection;
        near_h = near_h / near_h[3];
        far_h = far_h / far_h[3];

        const float3 direction{far_h.x - near_h.x, far_h.y - near_h.y, far_h.z - near_h.z};
        PPR_TEST_ASSERT(std::abs(direction.z) > 1.0e-12f);
        const float3 world{
            near_h.x + direction.x * (-near_h.z / direction.z), near_h.y + direction.y * (-near_h.z / direction.z),
            0.0f};
        return float2{world.x * cells_per_metre, world.y * cells_per_metre};
    }

    // CPU mirror of the same mapping: native cell coordinate -> pixel.
    [[nodiscard]] float2 inspectionPixelAt(
        const CameraSnapshot &camera, const float2 native, const float cells_per_metre, const int2 extent) noexcept {
        const float4 clip = float4{native.x / cells_per_metre, native.y / cells_per_metre, 0.0f, 1.0f} *
                            camera.m_view_projection;
        const float2 ndc{clip.x / clip[3], clip.y / clip[3]};
        return float2{
            (ndc.x + 1.0f) * 0.5f * static_cast<float>(extent.x), (1.0f - ndc.y) * 0.5f * static_cast<float>(extent.y)};
    }

    [[nodiscard]] float inspectionCurveScalar(const float3 rgb) noexcept {
        const float peak = (std::max) (rgb.x, (std::max) (rgb.y, rgb.z));
        return 1.0f / (1.0f + (std::max) (peak, 0.0f));
    }

    [[nodiscard]] float inspectionSrgbEncode(const float linear) noexcept {
        const float bounded = (std::max) (linear, 0.0f);
        return bounded <= 0.0031308f ? bounded * 12.92f : 1.055f * std::pow(bounded, 1.0f / 2.4f) - 0.055f;
    }

    [[nodiscard]] std::array<float, 3u> inspectionCurve(const float3 rgb) noexcept {
        const float3 positive{(std::max) (rgb.x, 0.0f), (std::max) (rgb.y, 0.0f), (std::max) (rgb.z, 0.0f)};
        const float scale = inspectionCurveScalar(positive);
        return {positive.x * scale, positive.y * scale, positive.z * scale};
    }

    [[nodiscard]] rhi::ComPtr<rhi::ITexture> makeInspectionTarget(rhi::IDevice &device, const int2 extent) {
        rhi::TextureDesc description{};
        description.type = rhi::TextureType::Texture2D;
        description.size = {static_cast<u32>(extent.x), static_cast<u32>(extent.y), 1u};
        description.arrayLength = 1u;
        description.mipCount = 1u;
        description.format = rhi::Format::RGBA8Unorm;
        description.memoryType = rhi::MemoryType::DeviceLocal;
        description.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::CopySource));
        description.defaultState = rhi::ResourceState::RenderTarget;
        description.label = "world lighting inspection target";
        rhi::ComPtr<rhi::ITexture> target{};
        PPR_TEST_ASSERT(not make_error_code(device.createTexture(description, nullptr, target.writeRef())));
        return target;
    }

    // Word layout of the published HrcMediumRecord.
    struct InspectionMedium {
        u32 m_sigma{};
        u32 m_emission{};
        u32 m_scatter{};
        u32 m_flags{};
    };

    static_assert(sizeof(InspectionMedium) == 16u and PPR_OFFSETOF(InspectionMedium, m_scatter) == 8u);

    struct InspectionResources {
        rhi::ComPtr<rhi::IBuffer> m_resolved{};
        rhi::ComPtr<rhi::IBuffer> m_visuals{};
        DisplayCHTest::Field m_fine_ch{};
        rhi::ComPtr<rhi::IBuffer> m_medium{};
        rhi::ComPtr<rhi::IBuffer> m_role{};
    };

    struct InspectionRenderer {
        Fixture &m_fixture;
        rhi::ComPtr<rhi::IShaderProgram> m_program{};
        rhi::ComPtr<rhi::IRenderPipeline> m_pipeline{};
        rhi::ComPtr<rhi::IShaderObject> m_root{};

        explicit InspectionRenderer(Fixture &fixture) : m_fixture(fixture) {
            auto &device = fixture.device();
            shader::SharedModule module{};
            PPR_TEST_ASSERT(not fixture.m_shaders->loadModuleFromFile(
                std::filesystem::current_path() / "shaders" / "world_lighting_inspect.slang", "world_lighting_inspect",
                module.writeRef()));

            constexpr const char *entries[]{"vertexInspect", "fragmentInspect"};
            std::array<shader::ComPtr<slang::IEntryPoint>, 2u> points{};
            for (u32 index = 0u; index < points.size(); ++index) {
                PPR_TEST_ASSERT(
                    not make_error_code(module->findEntryPointByName(entries[index], points[index].writeRef())));
            }

            slang::IComponentType *entry_points[]{points[0u].get(), points[1u].get()};
            rhi::ShaderProgramDesc program_description{};
            program_description.linkingStyle = rhi::LinkingStyle::SingleProgram;
            program_description.slangGlobalScope = module.get();
            program_description.slangEntryPoints = entry_points;
            program_description.slangEntryPointCount = 2u;
            shader::Diagnose diagnostics;
            PPR_TEST_ASSERT(not make_error_code(
                device.createShaderProgram(program_description, m_program.writeRef(), diagnostics.writeRef())));

            rhi::ColorTargetDesc color{};
            color.format = rhi::Format::RGBA8Unorm;
            rhi::RenderPipelineDesc pipeline_description{};
            pipeline_description.program = m_program;
            pipeline_description.targets = &color;
            pipeline_description.targetCount = 1u;
            pipeline_description.multisample.sampleCount = 1u;
            pipeline_description.rasterizer.cullMode = rhi::CullMode::None;
            pipeline_description.depthStencil.depthTestEnable = false;
            pipeline_description.depthStencil.depthWriteEnable = false;
            PPR_TEST_ASSERT(
                not make_error_code(device.createRenderPipeline(pipeline_description, m_pipeline.writeRef())));
            PPR_TEST_ASSERT(not make_error_code(device.createRootShaderObject(m_program, m_root.writeRef())));
        }

        [[nodiscard]] TextureReadback draw(
            const InspectionResources &resources, const CameraSnapshot &camera, const ELightingDiagnostic diagnostic,
            const int2 extent, const float cells_per_metre) {
            auto &device = m_fixture.device();
            auto target = makeInspectionTarget(device, extent);
            auto target_view = defaultView(target);

            InspectionFrame frame{};
            frame.m_inverse_view_projection = camera.m_invert_view_projection;
            frame.m_diagnostic = static_cast<u32>(diagnostic);
            // The test target is UNorm: the shader owns the one sRGB encode,
            // exactly like an SDR surface.
            frame.m_encode_srgb = 1u;
            frame.m_cells_per_metre = cells_per_metre;

            rhi::ShaderCursor cursor{m_root};
            rhi::ShaderCursor constants;
            PPR_TEST_ASSERT(not make_error_code(cursor["g_inspect"].getDereferenced(constants)));
            PPR_TEST_ASSERT(not make_error_code(constants.setData(&frame, sizeof(frame))));

            const auto bind = [&](const char *const name, rhi::IBuffer *const buffer) {
                PPR_TEST_ASSERT(not make_error_code(
                    cursor[name].setBinding(rhi::Binding(buffer, rhi::BufferRange{0u, buffer->getDesc().size}))));
            };
            bind("g_resolved_cells", resources.m_resolved);
            bind("g_visuals", resources.m_visuals);
            PPR_TEST_ASSERT(not lighting::bindDisplayCH(cursor, resources.m_fine_ch.m_dc, resources.m_fine_ch.m_ac));
            bind("g_hrc_medium", resources.m_medium);
            bind("g_cell_role", resources.m_role);

            rhi::ComPtr<rhi::ICommandEncoder> encoder{};
            PPR_TEST_ASSERT(not make_error_code(m_fixture.m_queue->createCommandEncoder(encoder.writeRef())));
            const rhi::SubresourceRange range{.layer = 0u, .layerCount = 1u, .mip = 0u, .mipCount = 1u};
            encoder->setTextureState(target.get(), range, rhi::ResourceState::RenderTarget);
            const std::array<rhi::RenderPassColorAttachment, 1u> colors{
                rhi::RenderPassColorAttachment{.view = target_view, .clearValue = {0.0f, 0.0f, 0.0f, 1.0f}}};
            rhi::RenderPassDesc pass_description{};
            pass_description.colorAttachments = colors.data();
            pass_description.colorAttachmentCount = 1u;
            auto *const pass = encoder->beginRenderPass(pass_description);
            PPR_TEST_ASSERT(pass != nullptr);
            pass->setRenderState(
                {.viewports = {rhi::Viewport::fromSize(static_cast<float>(extent.x), static_cast<float>(extent.y))},
                    .viewportCount = 1u,
                    .scissorRects = {rhi::ScissorRect::fromSize(
                        static_cast<u32>(extent.x), static_cast<u32>(extent.y))},
                    .scissorRectCount = 1u,
                    .vertexBuffers = {},
                    .indexBuffer = {}});
            pass->bindPipeline(m_pipeline, m_root);
            pass->draw({.vertexCount = 3u});
            pass->end();
            encoder->setTextureState(target.get(), range, rhi::ResourceState::CopySource);

            m_fixture.submit(*encoder);

            const auto readback = readTexture(device, *target);
            PPR_TEST_ASSERT(readback.m_bytes.size() >= static_cast<std::size_t>(extent.y) * readback.m_row_pitch);
            return readback;
        }

        [[nodiscard]] static std::array<u8, 4u> texel(const TextureReadback &pixels, const u32 x, const u32 y) {
            const auto *const bytes = pixels.m_bytes.data() + static_cast<std::size_t>(y) * pixels.m_row_pitch + x * 4u;
            return {
                static_cast<u8>(bytes[0]), static_cast<u8>(bytes[1]), static_cast<u8>(bytes[2]),
                static_cast<u8>(bytes[3])};
        }

        static void assertCategorical(
            UnitTest::IRun &_, const std::array<u8, 4u> &actual, const float3 color, const int tolerance = 2) {
            for (u32 channel = 0u; channel < 3u; ++channel) {
                const int encoded = static_cast<int>(std::lround(
                    inspectionSrgbEncode(channel == 0u ? color.x : (channel == 1u ? color.y : color.z)) * 255.0f));
                if (std::abs(static_cast<int>(actual[channel]) - encoded) > tolerance) {
                    _.log(
                        std::format(
                            "INSPECT categorical mismatch channel={} actual={} expected={}", channel,
                            static_cast<int>(actual[channel]), encoded));
                }
                PPR_TEST_ASSERT(std::abs(static_cast<int>(actual[channel]) - encoded) <= tolerance);
            }
        }

        static void assertDisplayed(
            UnitTest::IRun &_, const std::array<u8, 4u> &actual, const float3 linear, const int tolerance = 2) {
            const auto expected = inspectionCurve(linear);
            for (u32 channel = 0u; channel < 3u; ++channel) {
                const int encoded = static_cast<int>(
                    std::lround(inspectionSrgbEncode(static_cast<float>(expected[channel])) * 255.0f));
                if (std::abs(static_cast<int>(actual[channel]) - encoded) > tolerance) {
                    _.log(
                        std::format(
                            "INSPECT mismatch channel={} actual={} expected={} linear=({},{},{})", channel,
                            static_cast<int>(actual[channel]), encoded, float(linear.x), float(linear.y),
                            float(linear.z)));
                }
                PPR_TEST_ASSERT(std::abs(static_cast<int>(actual[channel]) - encoded) <= tolerance);
            }
        }
    };

    [[nodiscard]] std::vector<std::byte> readBufferBytes(
        rhi::IDevice &device, rhi::IBuffer &buffer, const u64 offset, const u64 size) {
        std::vector<std::byte> bytes(static_cast<std::size_t>(size));
        PPR_TEST_ASSERT(not make_error_code(device.readBuffer(&buffer, offset, size, bytes.data())));
        return bytes;
    }

    PPR_UNIT_TEST (inspection_settings_reject_unknown_or_retired_views) {
        constexpr std::array<std::string_view, 10u> names{
            "off", "probes", "source", "scatter", "transport", "sigma", "ownership", "occupancy", "ch_ac", "radiance"};
        for (u8 value = 0u; value < names.size(); ++value) {
            const auto diagnostic = static_cast<ELightingDiagnostic>(value);
            PPR_TEST_ASSERT(lighting_diagnostic_domain.nameOf(diagnostic) == names[value]);
            PPR_TEST_ASSERT(not validateLightingInspectionSettings({diagnostic}));
        }

        for (const u8 invalid: std::array<u8, 2u>{10u, 42u}) {
            PPR_TEST_ASSERT(
                validateLightingInspectionSettings({static_cast<ELightingDiagnostic>(invalid)}) ==
                std::errc::invalid_argument);
        }
    };

    PPR_UNIT_TEST (inspection_views_decode_published_records_without_mutation) {
        Fixture fixture;
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };
        auto &device = fixture.device();
        InspectionRenderer renderer{fixture};

        constexpr u32 edge = WorldLightingPass::kWorldEdge;
        constexpr u32 fine_edge = WorldLightingPass::kFineCHEdge;

        InspectionResources inputs{};

        std::vector<u32> resolved(static_cast<std::size_t>(edge) * edge, 0u);
        std::vector<InspectionMedium> medium(static_cast<std::size_t>(edge) * edge);
        std::vector<u32> role(static_cast<std::size_t>(edge) * edge, 0u);
        std::array<GridTerrainVisual, 6u> visuals{};
        for (u32 index = 0u; index < visuals.size(); ++index) {
            visuals[index].m_material_id = index;
            visuals[index].m_color_rgba = 0xffff'ffffu;
        }
        visuals[2u].m_surface_flags = kGridSurfaceOpticalBlend;
        visuals[2u].m_opacity = 0.25f;
        visuals[3u].m_emissive_rgb[0] = 1.0f;
        visuals[3u].m_emissive_strength = 4.0f;

        const auto cell = [](const u32 x, const u32 y) { return static_cast<std::size_t>(y) * edge + x; };
        resolved[cell(8u, 8u)] = *lighting::packCell(1u, 300.0);
        resolved[cell(24u, 8u)] = *lighting::packCell(2u, 300.0);
        resolved[cell(56u, 8u)] = *lighting::packCell(3u, 300.0);
        // Landmark row for the gameplay metric camera (h = 1/3 m): opaque white
        // at cell (135,592), and its same-row map border cell (0,592).
        resolved[cell(135u, 592u)] = *lighting::packCell(1u, 300.0);
        resolved[cell(0u, 592u)] = *lighting::packCell(1u, 300.0);
        const float3 emission{0.25f, 0.5f, 1.0f};
        const float3 scatter{0.5f, 0.125f, 0.25f};
        const float3 shallow{8.0f, 4.0f, 0.5f};
        const float3 sink{8.0f, 8.0f, 8.0f};
        medium[cell(8u, 8u)] = {
            *lighting::packRGB9E5(shallow), *lighting::packRGB9E5(emission), *lighting::packRGB9E5(scatter), 0u};
        medium[cell(24u, 8u)].m_sigma = *lighting::packRGB9E5(sink);
        medium[cell(56u, 8u)].m_flags = 1u;

        // Deliberately disagree with the occupancy palette so neither mode can
        // pass by reusing the other's input.
        role[cell(8u, 8u)] = 2u;
        role[cell(24u, 8u)] = 1u;

        const auto uniform = lighting::packCH(uniformCH(float3{0.25f, 0.5f, 1.0f}));
        PPR_TEST_ASSERT(uniform.has_value());
        std::vector<lighting::PackedCH> fine(static_cast<std::size_t>(fine_edge) * fine_edge, *uniform);

        auto ac = uniformCH(float3{0.25f, 0.5f, 1.0f});
        ac.m_coefficients[6u] = float3{1.0f, 0.0f, 0.0f};
        fine[4u * fine_edge + 4u] = *lighting::packCH(ac);
        ac.m_coefficients[6u] = float3{0.0f, 0.0f, 0.0f};
        ac.m_coefficients[1u] = float3{1.0f, 0.0f, 0.0f};
        fine[4u * fine_edge + 5u] = *lighting::packCH(ac);

        inputs.m_resolved = makeBuffer(device, resolved.size() * sizeof(u32), sizeof(u32), resolved.data());
        inputs.m_visuals = makeBuffer(device, sizeof(visuals), sizeof(GridTerrainVisual), visuals.data());
        inputs.m_fine_ch = DisplayCHTest::upload(device, fine);
        inputs.m_medium = makeBuffer(
            device, medium.size() * sizeof(InspectionMedium), sizeof(InspectionMedium), medium.data());
        inputs.m_role = makeBuffer(device, role.size() * sizeof(u32), sizeof(u32), role.data());

        const CameraSnapshot camera = inspectionCamera();
        const auto probe_pixels = renderer.draw(inputs, camera, ELightingDiagnostic::probes, int2{2048, 2048}, 1.0f);
        const auto draw_cells = [&](const ELightingDiagnostic diagnostic) {
            return renderer.draw(inputs, camera, diagnostic, int2{64, 64}, 1.0f);
        };

        // probes: uniform fine field. A 2048-pixel target keeps the two-cell
        // fine-probe lattice a full pixel-width from the sample at cell centers
        // (edge = target/2048), so this isolates the CH angular mean.
        const float3 mean = lighting::unpackRGB9E5(uniform->m_words[0]) * static_cast<float>(kInvSqrtTwoPi);
        InspectionRenderer::assertDisplayed(_, InspectionRenderer::texel(probe_pixels, 8u, 2040u), mean);

        const auto source_pixels = draw_cells(ELightingDiagnostic::source);
        const auto scatter_pixels = draw_cells(ELightingDiagnostic::scatter);
        const auto sigma_pixels = draw_cells(ELightingDiagnostic::sigma);
        InspectionRenderer::assertDisplayed(_, InspectionRenderer::texel(source_pixels, 0u, 63u), emission);
        InspectionRenderer::assertDisplayed(_, InspectionRenderer::texel(scatter_pixels, 0u, 63u), scatter);
        InspectionRenderer::assertDisplayed(_, InspectionRenderer::texel(sigma_pixels, 0u, 63u), shallow);
        InspectionRenderer::assertDisplayed(_, InspectionRenderer::texel(sigma_pixels, 1u, 63u), sink);

        const float3 black{0.0f, 0.0f, 0.0f};
        const auto transport = draw_cells(ELightingDiagnostic::transport);
        const float3 amber{1.0f, 0.45f, 0.0f};
        const float3 violet{0.6f, 0.1f, 1.0f};
        InspectionRenderer::assertCategorical(_, InspectionRenderer::texel(transport, 0u, 63u), amber);
        InspectionRenderer::assertCategorical(_, InspectionRenderer::texel(transport, 1u, 63u), violet);
        InspectionRenderer::assertCategorical(_, InspectionRenderer::texel(transport, 2u, 63u), black);
        InspectionRenderer::assertCategorical(_, InspectionRenderer::texel(transport, 3u, 63u), violet);

        const auto ownership = draw_cells(ELightingDiagnostic::ownership);
        InspectionRenderer::assertCategorical(_, InspectionRenderer::texel(ownership, 0u, 63u), float3{0, 1, 1});
        InspectionRenderer::assertCategorical(_, InspectionRenderer::texel(ownership, 1u, 63u), float3{1, 1, 1});
        InspectionRenderer::assertCategorical(_, InspectionRenderer::texel(ownership, 3u, 63u), black);

        // More than six pixels per probe: a first-order tick must be visible.
        // The third-order-only probe has the same heat but no tick anywhere.
        const auto ac_camera = inspectionMetricCamera(1.0f, float2{8.0f, 8.0f}, float2{6.0f, 2.0f});
        const auto ac_pixels = renderer.draw(inputs, ac_camera, ELightingDiagnostic::ch_ac, int2{96, 32}, 1.0f);
        const auto heat = InspectionRenderer::texel(ac_pixels, 10u, 15u);
        PPR_TEST_ASSERT(heat[2u] > heat[0u] and heat[0u] > 0u);
        for (u32 y = 0u; y < 32u; ++y) {
            for (u32 x = 0u; x < 32u; ++x) {
                PPR_TEST_ASSERT(InspectionRenderer::texel(ac_pixels, x, y) == heat);
            }
        }

        PPR_TEST_ASSERT(InspectionRenderer::texel(ac_pixels, 42u, 15u) == heat);
        InspectionRenderer::assertCategorical(_, InspectionRenderer::texel(ac_pixels, 52u, 15u), float3{1, 1, 1});
        InspectionRenderer::assertCategorical(_, InspectionRenderer::texel(ac_pixels, 80u, 15u), black);

        // occupancy: opaque white, receive-only cyan, empty black, emissive opaque white.
        const auto occupancy_pixels = draw_cells(ELightingDiagnostic::occupancy);
        const auto occupancy = [&](const u32 x) { return InspectionRenderer::texel(occupancy_pixels, x, 63u); };
        const auto nearByte = [](const u8 actual, const u8 expected, const int tolerance = 1) {
            return std::abs(static_cast<int>(actual) - static_cast<int>(expected)) <= tolerance;
        };
        const u8 white = static_cast<u8>(std::lround(inspectionSrgbEncode(1.0f) * 255.0f));
        const u8 cyan = static_cast<u8>(std::lround(inspectionSrgbEncode(1.0f) * 255.0f));
        PPR_TEST_ASSERT(
            nearByte(occupancy(0u)[0], white) and
            nearByte(occupancy(0u)[1], white) and
            nearByte(occupancy(0u)[2], white));
        PPR_TEST_ASSERT(
            nearByte(occupancy(1u)[0], 0u) and nearByte(occupancy(1u)[1], cyan) and nearByte(occupancy(1u)[2], cyan));
        PPR_TEST_ASSERT(
            nearByte(occupancy(2u)[0], 0u) and nearByte(occupancy(2u)[1], 0u) and nearByte(occupancy(2u)[2], 0u));
        PPR_TEST_ASSERT(
            nearByte(occupancy(3u)[0], white) and
            nearByte(occupancy(3u)[1], white) and
            nearByte(occupancy(3u)[2], white));

        // Landmark: a translated/zoomed camera at the gameplay 1/3 m cell metric.
        // Native (135,592) is opaque white; its row neighbours outside the map
        // and at the map border row stay distinguishable. A metre-as-cell
        // mapping reads the landmark as (45,197), which is empty.
        const float metric_cells_per_metre = 3.0f;
        const CameraSnapshot metric_camera = inspectionMetricCamera(
            metric_cells_per_metre, float2{-16.0f, 80.0f}, float2{1024.0f, 1024.0f});
        const int2 metric_extent{2048, 2048};
        const auto metric_pixels = renderer.draw(
            inputs, metric_camera, ELightingDiagnostic::occupancy, metric_extent, metric_cells_per_metre);

        const float2 landmark_native{135.5f, 592.5f};
        const float2 landmark_pixel = inspectionPixelAt(
            metric_camera, landmark_native, metric_cells_per_metre, metric_extent);
        const float2 landmark_round_trip = inspectionNativeAt(
            metric_camera, landmark_pixel, metric_cells_per_metre, metric_extent);
        PPR_TEST_ASSERT(std::abs(landmark_round_trip.x - landmark_native.x) <= 1.0e-3f);
        PPR_TEST_ASSERT(std::abs(landmark_round_trip.y - landmark_native.y) <= 1.0e-3f);
        PPR_TEST_ASSERT(static_cast<int>(std::floor(landmark_round_trip.x)) == 135);
        PPR_TEST_ASSERT(static_cast<int>(std::floor(landmark_round_trip.y)) == 592);

        const auto metric_texel = [&](const float2 native) {
            const float2 pixel = inspectionPixelAt(metric_camera, native, metric_cells_per_metre, metric_extent);
            return InspectionRenderer::texel(
                metric_pixels, static_cast<u32>(std::floor(pixel.x)), static_cast<u32>(std::floor(pixel.y)));
        };

        const auto landmark_texel = metric_texel(landmark_native);
        PPR_TEST_ASSERT(
            nearByte(landmark_texel[0], white) and
            nearByte(landmark_texel[1], white) and
            nearByte(landmark_texel[2], white));

        const auto outside_texel = metric_texel(float2{-0.25f, 592.25f});
        PPR_TEST_ASSERT(
            nearByte(outside_texel[0], 0u) and nearByte(outside_texel[1], 0u) and nearByte(outside_texel[2], 0u));

        const auto border_texel = metric_texel(float2{0.25f, 592.25f});
        PPR_TEST_ASSERT(
            nearByte(border_texel[0], white) and nearByte(border_texel[1], white) and nearByte(border_texel[2], white));

        // Read back the records used by these pixels; the settlement test also
        // compares the full production publications across real C-stage draws.
        const auto assert_record = [&](rhi::IBuffer &buffer, const u64 index, const auto &expected) {
            const auto bytes = readBufferBytes(device, buffer, index * sizeof(expected), sizeof(expected));
            PPR_TEST_ASSERT(std::memcmp(bytes.data(), &expected, sizeof(expected)) == 0);
        };
        assert_record(*inputs.m_resolved, cell(8u, 8u), resolved[cell(8u, 8u)]);
        assert_record(*inputs.m_medium, cell(8u, 8u), medium[cell(8u, 8u)]);
        assert_record(*inputs.m_role, cell(8u, 8u), role[cell(8u, 8u)]);
        const auto expected = lighting::packDisplayCH(lighting::unpackCH(fine[4u * fine_edge + 4u]));
        PPR_TEST_ASSERT(expected.has_value());
        assert_record(*inputs.m_fine_ch.m_ac, 4u * fine_edge + 4u, expected->m_ac);
    };

    PPR_UNIT_TEST (inspection_occupancy_places_boundaries_on_native_cells) {
        Fixture fixture;
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };
        auto &device = fixture.device();
        InspectionRenderer renderer{fixture};

        constexpr u32 edge = WorldLightingPass::kWorldEdge;
        const auto cell = [](const u32 x, const u32 y) { return static_cast<std::size_t>(y) * edge + x; };

        InspectionResources inputs{};
        std::vector<u32> resolved(static_cast<std::size_t>(edge) * edge, 0u);
        resolved[cell(31u, 31u)] = *lighting::packCell(1u, 300.0);
        resolved[cell(32u, 31u)] = *lighting::packCell(2u, 300.0);

        std::array<GridTerrainVisual, 3u> visuals{};
        visuals[1u].m_material_id = 1u;
        visuals[1u].m_color_rgba = 0xffff'ffffu;
        visuals[2u].m_material_id = 2u;
        visuals[2u].m_surface_flags = kGridSurfaceOpticalBlend;

        // The shared shader declares these inputs for the sibling views.
        const std::array<lighting::PackedCH, 1u> fine{};
        const InspectionMedium medium{};
        const u32 role = 0u;
        inputs.m_resolved = makeBuffer(device, resolved.size() * sizeof(u32), sizeof(u32), resolved.data());
        inputs.m_visuals = makeBuffer(device, sizeof(visuals), sizeof(GridTerrainVisual), visuals.data());
        inputs.m_fine_ch = DisplayCHTest::upload(device, fine, 1u);
        inputs.m_medium = makeBuffer(device, sizeof(medium), sizeof(medium), &medium);
        inputs.m_role = makeBuffer(device, sizeof(role), sizeof(role), &role);

        // Eight window pixels per native cell leave room to sample either side
        // of each exact cell boundary.
        constexpr float cells_per_metre = 1.0f;
        const int2 extent{512, 512};
        const CameraSnapshot camera = inspectionMetricCamera(
            cells_per_metre, float2{-8.0f, -8.0f}, float2{64.0f, 64.0f});
        const auto pixels = renderer.draw(inputs, camera, ELightingDiagnostic::occupancy, extent, cells_per_metre);

        const auto texelAt = [&](const float2 native) {
            const float2 pixel = inspectionPixelAt(camera, native, cells_per_metre, extent);
            return InspectionRenderer::texel(
                pixels, static_cast<u32>(std::floor(pixel.x)), static_cast<u32>(std::floor(pixel.y)));
        };

        const float3 black{0.0f, 0.0f, 0.0f};
        const float3 white{1.0f, 1.0f, 1.0f};
        const float3 cyan{0.0f, 1.0f, 1.0f};
        InspectionRenderer::assertCategorical(_, texelAt(float2{-4.0f, -4.0f}), black);
        InspectionRenderer::assertCategorical(_, texelAt(float2{30.875f, 31.5f}), black);
        InspectionRenderer::assertCategorical(_, texelAt(float2{31.125f, 31.5f}), white);
        InspectionRenderer::assertCategorical(_, texelAt(float2{31.875f, 31.5f}), white);
        InspectionRenderer::assertCategorical(_, texelAt(float2{32.125f, 31.5f}), cyan);
        InspectionRenderer::assertCategorical(_, texelAt(float2{32.875f, 31.5f}), cyan);
        InspectionRenderer::assertCategorical(_, texelAt(float2{33.125f, 31.5f}), black);
    };

    // ------------------------------------------------------------------
    // per-probe radiance circles
    // ------------------------------------------------------------------

    [[nodiscard]] InspectionResources makeRadianceInspectionInputs(
        rhi::IDevice &device, const std::span<const lighting::PackedCH> fine,
        const std::span<const InspectionMedium> medium) {
        const u32 empty = 0u;
        const GridTerrainVisual visual{};
        InspectionResources inputs{};
        inputs.m_resolved = makeBuffer(device, sizeof(empty), sizeof(empty), &empty);
        inputs.m_visuals = makeBuffer(device, sizeof(visual), sizeof(visual), &visual);
        inputs.m_fine_ch = DisplayCHTest::upload(device, fine);
        inputs.m_medium = makeBuffer(device, medium.size_bytes(), sizeof(InspectionMedium), medium.data());
        inputs.m_role = makeBuffer(device, sizeof(empty), sizeof(empty), &empty);
        return inputs;
    }

    [[nodiscard]] std::array<float, 3u> expectedRadianceRadii(const lighting::PackedCH &record) {
        const float3 radiance = lighting::unpackRGB9E5(record.m_words[0u]) * static_cast<float>(kInvSqrtTwoPi);
        const auto radius = [](const float channel) {
            const float x = std::clamp(channel, 0.0f, 65504.0f);
            return 0.05f + 0.75f * (x / (1.0f + x));
        };

        return {radius(radiance.x), radius(radiance.y), radius(radiance.z)};
    }

    [[nodiscard]] std::array<u8, 4u> inspectionTexelAt(
        const TextureReadback &pixels, const CameraSnapshot &camera, const int2 extent, const float2 native) {
        const float2 pixel = inspectionPixelAt(camera, native, 1.0f, extent);
        return InspectionRenderer::texel(
            pixels, static_cast<u32>(std::floor(pixel.x)), static_cast<u32>(std::floor(pixel.y)));
    }

    PPR_UNIT_TEST (inspection_radiance_uses_uniform_radii_and_exact_two_cell_blocks) {
        Fixture fixture;
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };
        auto &device = fixture.device();
        InspectionRenderer renderer{fixture};

        constexpr u32 edge = WorldLightingPass::kWorldEdge;
        constexpr u32 fine_edge = WorldLightingPass::kFineCHEdge;
        constexpr auto radiance_view = ELightingDiagnostic::radiance;
        const auto separate = *lighting::packCH(uniformCH(float3{4.0f, 1.0f, 0.25f}));
        const auto equal = *lighting::packCH(uniformCH(float3{1.0f, 1.0f, 1.0f}));
        const auto tie = *lighting::packCH(uniformCH(float3{1.0f, 1.0f, 0.0f}));

        std::vector<lighting::PackedCH> fine(static_cast<std::size_t>(fine_edge) * fine_edge);
        fine[0u] = separate;
        fine[1u] = equal;
        fine[2u] = tie;
        fine[fine_edge] = equal;
        fine[fine_edge + 1u] = equal;
        fine[fine_edge - 1u] = equal;
        fine[fine.size() - fine_edge] = equal;
        fine.back() = equal;

        std::vector<InspectionMedium> medium(static_cast<std::size_t>(edge) * edge);
        const u32 sink = *lighting::packRGB9E5(float3{8.0f, 8.0f, 8.0f});
        for (u32 y = 2u; y < 4u; ++y) {
            for (u32 x = 0u; x < 4u; ++x) {
                medium[y * edge + x].m_sigma = sink;
            }
        }

        // The neighbouring block has three sinks: one shallow channel is
        // enough to keep the entire probe at full intensity.
        medium[3u * edge + 3u].m_sigma = *lighting::packRGB9E5(float3{8.0f, 8.0f, 7.0f});
        const auto inputs = makeRadianceInspectionInputs(device, fine, medium);

        constexpr float diagonal = std::numbers::sqrt2_v<float> * 0.5f;
        const float3 black{0.0f, 0.0f, 0.0f};
        const float3 white{1.0f, 1.0f, 1.0f};
        const float3 red{1.0f, 0.0f, 0.0f};
        const auto rings = expectedRadianceRadii(separate);
        const float tied_radius = expectedRadianceRadii(equal)[0u];
        PPR_TEST_ASSERT(rings[0u] > rings[1u] and rings[1u] > rings[2u]);

        const auto diagonal_offset = [&](const float radius) { return float2{radius * diagonal, radius * diagonal}; };
        for (const i32 pixels_per_cell: {32, 64}) {
            const int2 extent{8 * pixels_per_cell, 4 * pixels_per_cell};
            const auto camera = inspectionMetricCamera(1.0f, float2{0.0f, 0.0f}, float2{8.0f, 4.0f});
            const auto pixels = renderer.draw(inputs, camera, radiance_view, extent, 1.0f);
            const auto check = [&](const float2 native, const float3 color) {
                InspectionRenderer::assertCategorical(_, inspectionTexelAt(pixels, camera, extent, native), color);
            };

            // The same first probe covers both axes on either side of (1,1).
            // Check its outer red ring in each of the four owned native cells.
            for (const float sy: {-1.0f, 1.0f}) {
                for (const float sx: {-1.0f, 1.0f}) {
                    check(float2{1.0f + sx * rings[0u] * diagonal, 1.0f + sy * rings[0u] * diagonal}, red);
                }
            }

            check(float2{1.0f, 1.0f} + diagonal_offset(rings[1u]), float3{0.0f, 1.0f, 0.0f});
            check(float2{1.0f, 1.0f} + diagonal_offset(rings[2u]), float3{0.0f, 0.0f, 1.0f});
            check(float2{1.0f, 1.0f} + diagonal_offset(0.5f * (rings[0u] + rings[1u])), black);
            check(float2{3.0f, 1.0f} + diagonal_offset(tied_radius), white);
            check(float2{5.0f, 1.0f} + diagonal_offset(expectedRadianceRadii(tie)[0u]), float3{1.0f, 1.0f, 0.0f});
            check(float2{5.0f, 1.0f} + diagonal_offset(0.05f), black);
            check(float2{7.0f, 1.0f} + diagonal_offset(tied_radius), black);
            check(float2{1.0f, 3.0f} + diagonal_offset(tied_radius), white * 0.5f);
            check(float2{3.0f, 3.0f} + diagonal_offset(tied_radius), white);
        }

        // The other three corner probes and the exterior beside each. The
        // lower-left probe was already exercised from all four cells above.
        for (const auto &corner: std::array{float2{1023.0f, 1.0f}, float2{1.0f, 1023.0f}, float2{1023.0f, 1023.0f}}) {
            const int2 extent{128, 128};
            const auto camera = inspectionMetricCamera(1.0f, corner - float2{2.0f, 2.0f}, float2{4.0f, 4.0f});
            const auto pixels = renderer.draw(inputs, camera, radiance_view, extent, 1.0f);

            const float2 on_ring = corner + diagonal_offset(tied_radius);
            InspectionRenderer::assertCategorical(_, inspectionTexelAt(pixels, camera, extent, on_ring), white);

            const float exterior_x = corner.x < 2.0f ? -1.25f : 1.25f;
            const float2 exterior = corner + float2{exterior_x, 0.25f};
            InspectionRenderer::assertCategorical(_, inspectionTexelAt(pixels, camera, extent, exterior), black);
        }
    };

    PPR_UNIT_TEST (inspection_radiance_resolves_opposite_directions_of_the_same_probe) {
        Fixture fixture;
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };
        auto &device = fixture.device();
        InspectionRenderer renderer{fixture};

        constexpr u32 edge = WorldLightingPass::kWorldEdge;
        constexpr u32 fine_edge = WorldLightingPass::kFineCHEdge;
        constexpr u32 probe = 16u;
        constexpr float centre = 33.0f;
        constexpr u32 pixels_per_cell = 128u;
        const int2 extent{2 * pixels_per_cell, 2 * pixels_per_cell};
        const auto camera = inspectionMetricCamera(1.0f, float2{centre - 1.0f, centre - 1.0f}, float2{2.0f, 2.0f});

        // L_red(theta) = 1.25 + 0.75*cos(theta + pi/4); green and blue are zero.
        // The diagonal pixel trace follows (1,-1) in native +Y-up coordinates.
        const auto uniform = uniformCH(float3{1.25f, 0.0f, 0.0f});
        auto directional = uniform;
        const float amplitude = 0.75f * std::sqrt(std::numbers::pi_v<float> / 2.0f);
        directional.m_coefficients[1u] = float3{amplitude, 0.0f, 0.0f};
        directional.m_coefficients[2u] = float3{-amplitude, 0.0f, 0.0f};

        const std::vector<InspectionMedium> medium(static_cast<std::size_t>(edge) * edge);
        std::vector<lighting::PackedCH> fine(static_cast<std::size_t>(fine_edge) * fine_edge);
        const auto measure = [&](const lighting::CH &field) {
            const auto packed = lighting::packCH(field);
            PPR_TEST_ASSERT(packed.has_value());
            fine[probe * fine_edge + probe] = *packed;
            const auto inputs = makeRadianceInspectionInputs(device, fine, medium);
            const auto pixels = renderer.draw(inputs, camera, ELightingDiagnostic::radiance, extent, 1.0f);

            std::array<float, 2u> result{};
            constexpr float step = std::numbers::sqrt2_v<float> / static_cast<float>(pixels_per_cell);
            for (u32 side = 0u; side < result.size(); ++side) {
                u32 hits = 0u;
                for (u32 i = 0u; i < pixels_per_cell; ++i) {
                    const u32 p = side == 0u ? pixels_per_cell + i : pixels_per_cell - 1u - i;
                    const auto texel = InspectionRenderer::texel(pixels, p, p);
                    if (texel[0u] < 250u or texel[1u] != 0u or texel[2u] != 0u)
                        continue;

                    result[side] += (static_cast<float>(i) + 0.5f) * step;
                    ++hits;
                }

                PPR_TEST_ASSERT(hits > 0u);
                result[side] /= static_cast<float>(hits);
            }

            return result;
        };

        const auto measured_directional = measure(directional);
        const auto measured_uniform = measure(uniform);
        const float ratio = measured_directional[0u] / measured_directional[1u];
        std::println(
            "P6_RING_RADII directional=({:.6f},{:.6f}) ratio={:.6f} uniform=({:.6f},{:.6f})", measured_directional[0u],
            measured_directional[1u], ratio, measured_uniform[0u], measured_uniform[1u]);

        // Analytic radii for L=(2,0.5) and for L=(1.25,1.25). Allow one
        // diagonal pixel of error for rasterization and CH packing.
        constexpr float tolerance = std::numbers::sqrt2_v<float> / static_cast<float>(pixels_per_cell);
        PPR_TEST_ASSERT(std::abs(measured_directional[0u] - 0.550000f) <= tolerance);
        PPR_TEST_ASSERT(std::abs(measured_directional[1u] - 0.300000f) <= tolerance);
        PPR_TEST_ASSERT(ratio > 1.70f);
        PPR_TEST_ASSERT(measured_uniform[0u] == measured_uniform[1u]);
        PPR_TEST_ASSERT(std::abs(measured_uniform[0u] - 0.466667f) <= tolerance);
    };

    PPR_UNIT_TEST (inspection_radiance_stroke_is_capped_and_fades_with_lattice) {
        Fixture fixture;
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };
        auto &device = fixture.device();
        InspectionRenderer renderer{fixture};

        constexpr u32 fine_edge = WorldLightingPass::kFineCHEdge;
        constexpr auto radiance_view = ELightingDiagnostic::radiance;
        std::vector<lighting::PackedCH> fine(static_cast<std::size_t>(fine_edge) * fine_edge);
        const auto equal = *lighting::packCH(uniformCH(float3{1.0f, 1.0f, 1.0f}));
        fine[16u * fine_edge + 16u] = equal;
        constexpr u32 edge = WorldLightingPass::kWorldEdge;
        const std::vector<InspectionMedium> medium(static_cast<std::size_t>(edge) * edge);
        const auto inputs = makeRadianceInspectionInputs(device, fine, medium);

        const float radius = expectedRadianceRadii(equal)[0u];
        const auto along_diagonal = [](const float radius_cells) {
            const float axis = radius_cells / std::numbers::sqrt2_v<float>;
            return float2{33.0f + axis, 33.0f + axis};
        };

        // Align the requested native point to a pixel centre without delegating
        // the expected radial distance to the shader's rasterization.
        const auto sample = [&](const float spacing_px, const float2 native) {
            const float footprint = 2.0f / spacing_px;
            const int2 extent{64, 64};
            const float2 span{64.0f * footprint, 64.0f * footprint};
            const float2 origin = native - float2{32.5f * footprint, 32.5f * footprint};
            const auto camera = inspectionMetricCamera(1.0f, origin, span);
            const auto pixels = renderer.draw(inputs, camera, radiance_view, extent, 1.0f);
            return InspectionRenderer::texel(pixels, 32u, 31u);
        };

        const float2 lattice_only{35.0f, 33.0f};
        for (const auto &[spacing, fade]:
            std::array{std::pair{3.0f, 0.0f}, std::pair{4.5f, 0.5f}, std::pair{6.0f, 1.0f}}) {
            InspectionRenderer::assertCategorical(_, sample(spacing, along_diagonal(radius)), float3{fade, fade, fade});
            const float lattice = 0.55f * 0.03f * fade;
            InspectionRenderer::assertCategorical(_, sample(spacing, lattice_only), float3{lattice, lattice, lattice});
        }

        // At 4.5 px the unclamped 0.75-pixel half-width would include this
        // point. The 0.10-cell cap must leave it black.
        InspectionRenderer::assertCategorical(
            _, sample(4.5f, along_diagonal(radius + 0.15f)), float3{0.0f, 0.0f, 0.0f});
    };

    // ------------------------------------------------------------------
    // packed particle presentation row
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (presentation_tint_rgb9e5_matches_the_authored_palette_bytes) {
        // Authored palette tints: zero, full, dominant, dim and minimum-visible
        // channels. The particle row no longer stores a tint copy (word 16..19 is
        // the stable UV seed and shading decodes the palette bytes directly), so
        // this pins the shared codec's own byte-error bounds and rejections.
        constexpr std::array<u32, 8u> authored{
            0x000000ffu, 0xffffffffu, 0xff0080ffu, 0x010203ffu, 0x11c840ffu, 0x808080ffu, 0xfe0102ffu, 0x7f7f7fffu};
        for (const u32 rgba: authored) {
            const float3 source{
                static_cast<float>((rgba >> 24u) & 255u) / 255.0f, static_cast<float>((rgba >> 16u) & 255u) / 255.0f,
                static_cast<float>((rgba >> 8u) & 255u) / 255.0f};
            const Expected<u32> word = lighting::packRGB9E5(source);
            PPR_TEST_ASSERT(word.has_value());
            const float3 decoded = lighting::unpackRGB9E5(*word);
            const std::array<float, 3u> actual{decoded.x, decoded.y, decoded.z};
            const std::array<float, 3u> expected{source.x, source.y, source.z};
            std::array<float, 3u> error{};
            for (u32 channel = 0u; channel < expected.size(); ++channel) {
                error[channel] = std::abs(actual[channel] - expected[channel]);
                // At least as fine as the RGBA8 source it copies.
                PPR_TEST_ASSERT(error[channel] <= 1.0f / 255.0f);
            }

            // The dominant channel keeps its claimed 1/256 absolute bound.
            PPR_TEST_ASSERT(*std::ranges::max_element(error) <= 1.0f / 256.0f);
            _.log(
                std::format(
                    "WORLD_LIGHTING_MATERIAL presentation_tint rgba=0x{:08x} word=0x{:08x} error=({:.3e},{:.3e},"
                    "{:.3e})",
                    rgba, *word, error[0u], error[1u], error[2u]));
        }

        // An invalid tint is refused rather than encoded into the row.
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float infinity = std::numeric_limits<float>::infinity();
        const auto negative = lighting::packRGB9E5(float3{0.0f, -1.0f, 0.0f});
        const auto not_a_number = lighting::packRGB9E5(float3{nan, 0.0f, 0.0f});
        const auto infinite = lighting::packRGB9E5(float3{infinity, 0.0f, 0.0f});
        const auto overflow = lighting::packRGB9E5(float3{0.0f, 0.0f, 65'409.0f});
        PPR_TEST_ASSERT(not negative.has_value() and negative.error() == std::errc::invalid_argument);
        PPR_TEST_ASSERT(not not_a_number.has_value() and not_a_number.error() == std::errc::invalid_argument);
        PPR_TEST_ASSERT(not infinite.has_value() and infinite.error() == std::errc::invalid_argument);
        PPR_TEST_ASSERT(not overflow.has_value() and overflow.error() == std::errc::result_out_of_range);
    };

    PPR_UNIT_TEST (presentation_motion_half_round_trips_and_clamps) {
        // Finite displacements, both signs, including a half subnormal, encode
        // and decode within one binary16 ulp.
        constexpr std::array<double, 8u> finite{-63.9, -1.0, -0.1, -0x1p-20, 0.0, 0.1, 0.25, 63.9};
        for (const double value: finite) {
            const u16 bits = ::pP::details::encodeHalf(value);
            const float decoded = ::pP::details::decodeHalf(bits);
            const double magnitude = std::abs(value);
            const double ulp = magnitude < 0x1p-14 ? 0x1p-24 : std::ldexp(1.0, std::ilogb(magnitude) - 10);
            PPR_TEST_ASSERT(std::abs(static_cast<double>(decoded) - value) <= ulp);
            _.log(
                std::format(
                    "WORLD_LIGHTING_MATERIAL presentation_motion value={:.6f} bits=0x{:04x} decoded={:.6f}", value,
                    bits, decoded));
        }

        // The +-64 cells/step clamp endpoints are exactly representable, so the
        // shader clamp stores the endpoint and not its neighbour.
        PPR_TEST_ASSERT(::pP::details::encodeHalf(64.0) == 0x5400u);
        PPR_TEST_ASSERT(::pP::details::encodeHalf(-64.0) == 0xd400u);
        PPR_TEST_ASSERT(::pP::details::decodeHalf(0x5400u) == 64.0f);
        PPR_TEST_ASSERT(::pP::details::decodeHalf(0xd400u) == -64.0f);
        // Negative zero canonicalizes, so a stationary row cannot store -0.
        PPR_TEST_ASSERT(::pP::details::encodeHalf(-0.0) == 0u);
    };

    PPR_UNIT_TEST (presentation_material_word_reconstructs_the_canonical_pack_cell_word) {
        constexpr std::array<double, 5u> temperatures{0.0, 293.15, 900.0, 3273.0, 65'504.0};
        for (u32 material = 1u; material <= 8u; ++material) {
            for (const double kelvin: temperatures) {
                const auto canonical_word = lighting::packCell(static_cast<u16>(material), kelvin);
                PPR_TEST_ASSERT(canonical_word.has_value());
                const u32 canonical = *canonical_word;
                for (const u32 class_flags: {0u, 1u, 2u, 3u}) {
                    // material 12 | class 4 << 12 | binary16 temperature 16 << 16
                    const u32 row = (canonical & 0xffffu) | (class_flags << 12u) | (canonical & 0xffff'0000u);
                    PPR_TEST_ASSERT((row & 0xfffu) == material);
                    PPR_TEST_ASSERT(((row >> 12u) & 0xfu) == class_flags);
                    // canonical = material | (temperature << 16)
                    PPR_TEST_ASSERT(((row & 0xfffu) | (row & 0xffff'0000u)) == canonical);
                }
            }
        }

        // The 12-bit domain is explicit. A truncating packer would alias the
        // over-range id onto material 1, which is why it is rejected instead.
        PPR_TEST_ASSERT(kGridParticleMaterialLimit == 4096u);
        PPR_TEST_ASSERT((kGridParticleMaterialLimit & 0xfffu) == 0u);
        PPR_TEST_ASSERT(((kGridParticleMaterialLimit + 1u) & 0xfffu) == 1u);
    };

    PPR_UNIT_TEST (presentation_position_precision_budget_pins_the_far_corner_quantum) {
        // span64 renders 11.25 px per published 1/3 m cell.
        constexpr double cell_metres = 1.0 / 3.0;
        constexpr double pixels_per_cell = 11.25;
        constexpr double budget_px = 1.0e-2;

        for (const float corner: {341.33f, 1365.3f}) {
            const double quantum_m = static_cast<double>(std::nextafter(corner, std::numeric_limits<float>::max())) -
                                     static_cast<double>(corner);
            const double quantum_px = quantum_m / cell_metres * pixels_per_cell;
            _.log(
                std::format(
                    "WORLD_LIGHTING_MATERIAL presentation_position corner={:.2f}m quantum={:.3e}m px={:.3e} "
                    "budget={:.3e}",
                    corner, quantum_m, quantum_px, budget_px));
            PPR_TEST_ASSERT(quantum_px <= budget_px);
        }

        // The rejected alternatives must exceed the same budget, so replacing the
        // encoding fails here instead of shrinking precision silently: half's
        // quantum at 341.33 m (2^8 <= x < 2^9) is 0.25 m, and 16-bit fixed point
        // over 1024 cells is 1/64 cell.
        PPR_TEST_ASSERT(0.25 / cell_metres * pixels_per_cell > budget_px);
        PPR_TEST_ASSERT((1.0 / 64.0) * pixels_per_cell > budget_px);
    };

    PPR_UNIT_TEST (presentation_row_layout_matches_the_cpu_twin) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        // CPU twin: 24 bytes, 8-aligned, packed in the documented order.
        PPR_TEST_ASSERT(sizeof(ParticleGpu) == 24u);
        PPR_TEST_ASSERT(alignof(ParticleGpu) == 8u);
        PPR_TEST_ASSERT(PPR_OFFSETOF(ParticleGpu, m_position) == 0u);
        PPR_TEST_ASSERT(PPR_OFFSETOF(ParticleGpu, m_radius_m) == 8u);
        PPR_TEST_ASSERT(PPR_OFFSETOF(ParticleGpu, m_material_flags_temperature) == 12u);
        PPR_TEST_ASSERT(PPR_OFFSETOF(ParticleGpu, m_uv_seed) == 16u);
        PPR_TEST_ASSERT(PPR_OFFSETOF(ParticleGpu, m_motion) == 20u);

        // Reflected on the device target this fixture initialized, so the same
        // case proves the layout on Vulkan and on D3D12.
        const auto verify = [&](const char *const file, const char *const module_name, const char *const parameter_name,
                                const std::span<const std::pair<const char *, u32>> fields) {
            shader::SharedModule module{};
            PPR_TEST_ASSERT(not fixture.m_shaders->loadModuleFromFile(
                std::filesystem::current_path() / "shaders" / file, module_name, module.writeRef()));
            auto *const layout = module->getLayout();
            PPR_TEST_ASSERT(layout != nullptr);
            slang::TypeLayoutReflection *element = nullptr;
            for (unsigned index = 0u; index < layout->getParameterCount(); ++index) {
                auto *const parameter = layout->getParameterByIndex(index);
                if (std::string_view{parameter->getName()} == parameter_name) {
                    element = parameter->getTypeLayout()->getElementTypeLayout();
                    break;
                }
            }

            PPR_TEST_ASSERT(element != nullptr);
            PPR_TEST_ASSERT(element->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM) == sizeof(ParticleGpu));
            PPR_TEST_ASSERT(element->getFieldCount() == static_cast<unsigned>(fields.size()));
            for (const auto &[name, offset]: fields) {
                bool matched = false;
                for (unsigned index = 0u; index < element->getFieldCount(); ++index) {
                    auto *const field = element->getFieldByIndex(index);
                    if (std::string_view{field->getName()} != name) {
                        continue;
                    }

                    const u32 measured = static_cast<u32>(field->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM));
                    _.log(
                        std::format(
                            "WORLD_LIGHTING_MATERIAL presentation_row {} field={} offset={} expected={} size={}",
                            module_name, name, measured, offset,
                            field->getTypeLayout()->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM)));
                    PPR_TEST_ASSERT(measured == offset);
                    matched = true;
                    break;
                }

                PPR_TEST_ASSERT(matched);
            }
        };

        constexpr std::array<std::pair<const char *, u32>, 5u> writer_fields{{
            {"position", 0u},
            {"radius", 8u},
            {"material_flags_temperature", 12u},
            {"uv_seed", 16u},
            {"motion", 20u},
        }};
        constexpr std::array<std::pair<const char *, u32>, 5u> reader_fields{{
            {"m_position", 0u},
            {"m_radius_m", 8u},
            {"m_material_flags_temperature", 12u},
            {"m_uv_seed", 16u},
            {"m_motion", 20u},
        }};
        verify("grid_particle_prepare.slang", "grid_particle_prepare", "g_packed", writer_fields);
        verify("grid_tiles.slang", "grid_tiles", "g_particles", reader_fields);
    };

    // ------------------------------------------------------------------
    // per-particle orientation target and slew
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (particle_orientation_ramp_and_flip_take_eight_and_sixteen_updates) {
        const u32 full = orientationAmplitudeUnits(1.0);
        PPR_TEST_ASSERT(full == 255u);

        OrientationState ramped{};
        for (u32 update = 0u; update < 7u; ++update)
            ramped = slewOrientation(ramped, true, 0u, full, full);
        PPR_TEST_ASSERT(ramped.m_bias == 224u and ramped.m_stretch == 224u);
        ramped = slewOrientation(ramped, true, 0u, full, full);
        PPR_TEST_ASSERT(ramped.m_bias == 255u and ramped.m_stretch == 255u);

        OrientationState flipped{};
        flipped.m_initialized = true;
        for (u32 update = 0u; update < 15u; ++update)
            flipped = slewOrientation(flipped, true, 32768u, 0u, 0u);
        PPR_TEST_ASSERT(flipped.m_angle == 30720u);
        flipped = slewOrientation(flipped, true, 32768u, 0u, 0u);
        PPR_TEST_ASSERT(flipped.m_angle == 32768u);
    };

    PPR_UNIT_TEST (particle_orientation_slew_clamps_and_tie_direction) {
        // One publication turns at most 2048 canonical codes = 5.625 degrees.
        OrientationState rising{};
        rising.m_initialized = true;
        rising = slewOrientation(rising, true, 32768u, 0u, 0u);
        PPR_TEST_ASSERT(rising.m_angle == 2048u);
        PPR_TEST_ASSERT(std::abs(static_cast<double>(rising.m_angle) / 65536.0 * 180.0 - 5.625) <= 1.0e-12);

        // The exact 32768 tie is positive in both directions: from 0 toward 32768
        // and from 32768 toward 0 (whose raw delta is -32768).
        OrientationState tied{};
        tied.m_angle = 32768u;
        tied.m_initialized = true;
        const auto tied_up = slewOrientation(tied, true, 0u, 0u, 0u);
        PPR_TEST_ASSERT(tied_up.m_angle == 34816u);

        // One code short of the tie stays negative.
        OrientationState short_tie{};
        short_tie.m_angle = 32767u;
        short_tie.m_initialized = true;
        const auto short_up = slewOrientation(short_tie, true, 0u, 0u, 0u);
        PPR_TEST_ASSERT(short_up.m_angle == 30719u);

        // Each stored amplitude moves by at most 32 units.
        OrientationState bias{};
        bias = slewOrientation(bias, true, 0u, 255u, 0u);
        PPR_TEST_ASSERT(bias.m_bias == 32u);
        bias = slewOrientation(bias, false, 0u, 0u, 0u);
        PPR_TEST_ASSERT(bias.m_bias == 0u);

        OrientationState down{};
        down.m_bias = 255u;
        down.m_stretch = 255u;
        down.m_initialized = true;
        down = slewOrientation(down, false, 0u, 0u, 0u);
        PPR_TEST_ASSERT(down.m_bias == 223u and down.m_stretch == 223u);
    };

    PPR_UNIT_TEST (particle_orientation_zero_confidence_holds_the_axis_and_rounds) {
        // With no target axis the canonical angle is held and both amplitudes slew
        // toward zero, reaching the round response within eight updates.
        OrientationState state{};
        state.m_angle = 12345u;
        state.m_bias = 255u;
        state.m_stretch = 255u;
        state.m_initialized = true;
        for (u32 update = 0u; update < 7u; ++update)
            state = slewOrientation(state, false, 0u, 0u, 0u);
        PPR_TEST_ASSERT(state.m_angle == 12345u);
        PPR_TEST_ASSERT(state.m_bias == 31u and state.m_stretch == 31u);
        state = slewOrientation(state, false, 0u, 0u, 0u);
        PPR_TEST_ASSERT(state.m_angle == 12345u);
        PPR_TEST_ASSERT(state.m_bias == 0u and state.m_stretch == 0u);

        // A new identity with no target starts at angle zero and zero amplitudes.
        const auto born = slewOrientation(OrientationState{}, false, 0u, 0u, 0u);
        PPR_TEST_ASSERT(born.m_angle == 0u and born.m_bias == 0u and born.m_stretch == 0u);
    };

    PPR_UNIT_TEST (particle_orientation_decoded_axis_stays_inside_the_stated_bound) {
        // The record stores only the canonical angle, so the vertex stage evaluates
        // (cos, sin) in binary32. The absolute decoded-direction error is bounded by
        // binary32 trig tolerance (about 1e-5 degrees), and consecutive decoded axes
        // are therefore the 5.625-degree canonical step plus that tolerance; the
        // reported conservative screen-independent bound is 5.626 degrees.
        double worst_absolute = 0.0;
        for (const u32 codes: {0u, 1u, 2u, 4096u, 32768u, 49152u, 65535u}) {
            const double radians = static_cast<double>(codes) * kPi / static_cast<double>(kOrientationAngleCount);
            const Double2 canonical{std::cos(radians), std::sin(radians)};
            worst_absolute = std::max(worst_absolute, axisDegrees(decodedAxis(codes), canonical));
            PPR_TEST_ASSERT(axisDegrees(decodedAxis(codes), canonical) <= 0.001);
        }

        double worst_step = 0.0;
        for (const u32 codes: {0u, 1u, 2046u, 8192u, 32768u, 63488u}) {
            const u32 next = (codes + 2048u) & (kOrientationAngleCount - 1u);
            const double step = axisDegrees(decodedAxis(codes), decodedAxis(next));
            worst_step = std::max(worst_step, step);
            PPR_TEST_ASSERT(step <= 5.626);
        }

        PPR_TEST_ASSERT(std::abs(kOrientationDegreesPerCode * 2048.0 - 5.625) <= 1.0e-12);

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL orientation_axis worst_absolute_degrees={:.6f} "
                "worst_step_degrees={:.6f}",
                worst_absolute, worst_step));
    };

    // ------------------------------------------------------------------
    // particle material identity and draw state
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (particle_palette_lookup_never_falls_back_to_another_material) {
        const std::array palette{GridTerrainVisual{.m_material_id = 11u}, GridTerrainVisual{.m_material_id = 12u}};
        PPR_TEST_ASSERT(particleMaterialVisual(palette, 0x5cb0200cu) == &palette[1u]);
        PPR_TEST_ASSERT(particleMaterialVisual(palette, 0x5cb0204du) == nullptr);
    };

    PPR_UNIT_TEST (particle_classes_declare_their_state_and_draw_once_per_class) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        Renderer renderer{};
        PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not grid.shutdown());
            PPR_TEST_ASSERT(not renderer.shutdown());
        };

        GridTerrainVisual solid{};
        solid.m_material_id = 1u;
        solid.m_color_rgba = 0xff8040ffu;
        solid.m_ior = 1.0f;
        solid.m_roughness = 0.4f;
        solid.m_opacity = 1.0f;
        solid.m_surface_flags = kGridSurfaceParticleSolid;

        GridTerrainVisual liquid{};
        liquid.m_material_id = 2u;
        liquid.m_color_rgba = 0x2040ffffu;
        liquid.m_ior = 1.333f;
        liquid.m_roughness = 0.1f;
        liquid.m_opacity = 0.6f;
        liquid.m_refraction_depth_m = 0.2f;
        liquid.m_surface_flags = kGridSurfaceParticleLiquid | kGridSurfaceOpticalBlend;

        // The magma-like case: liquid phase without the optical-blend bit, so the
        // packer routes it to the opaque (depth-writing) class while the
        // description family stays liquid.
        GridTerrainVisual opaque_liquid = liquid;
        opaque_liquid.m_material_id = 3u;
        opaque_liquid.m_color_rgba = 0xff2000ffu;
        opaque_liquid.m_ior = 1.2f;
        opaque_liquid.m_opacity = 1.0f;
        opaque_liquid.m_refraction_depth_m = 0.0f;
        opaque_liquid.m_surface_flags = kGridSurfaceParticleLiquid;

        // One solid row, one optical liquid row, one opaque liquid row and one
        // gas row over the same ids and indirect arguments. Every published
        // material must exist in the palette: admission already enforces that
        // identity rule, and the shader's D9 guard is the second line of defence.
        std::array<GridParticleMetadataRow, 4u> rows{};
        for (u32 row = 0u; row < 3u; ++row) {
            const auto cell = lighting::packCell(static_cast<u16>(row + 1u), 300.0);
            PPR_TEST_ASSERT(cell.has_value());
            rows[row].m_id_low = row + 1u;
            rows[row].m_source_row = row;
            rows[row].m_material_temperature = *cell;
            rows[row].m_radius = 0.5f;
        }
        const auto gas_cell = lighting::packCell(1u, 300.0);
        PPR_TEST_ASSERT(gas_cell.has_value());
        rows[3u].m_id_low = 4u;
        rows[3u].m_source_row = 0xffff'ffffu;
        rows[3u].m_material_temperature = *gas_cell;
        rows[3u].m_gas_x = 1.5f;
        rows[3u].m_gas_y = 2.5f;
        rows[3u].m_radius = 0.5f;
        const auto metadata = prepareGridParticleMetadata(fixture.device(), rows, 3u, 1.0, 1u);
        PPR_TEST_ASSERT(metadata.has_value());

        // Three moving rows: hot position + enabled in native cells (the packer
        // subtracts the view's 3-cell origin), cold volume -> radius 1 m.
        std::array<std::array<float, 18u>, 3u> hot{};
        hot[0u][0u] = 4.5f;
        hot[0u][1u] = 5.5f;
        hot[0u][15u] = 1.0f;
        hot[1u][0u] = 6.5f;
        hot[1u][1u] = 5.5f;
        hot[1u][15u] = 1.0f;
        hot[2u][0u] = 8.5f;
        hot[2u][1u] = 5.5f;
        hot[2u][15u] = 1.0f;
        std::array<std::array<float, 7u>, 3u> cold{};
        cold[0u][1u] = std::numbers::pi_v<float>;
        cold[1u][1u] = std::numbers::pi_v<float>;
        cold[2u][1u] = std::numbers::pi_v<float>;

        GridParticleGpuView view{};
        view.m_numerical = makeBuffer(fixture.device(), sizeof(hot), kGridParticleNumericalStride, hot.data());
        view.m_readonly = makeBuffer(fixture.device(), sizeof(cold), kGridParticleReadonlyStride, cold.data());
        view.m_metadata = *metadata;
        view.m_live_epoch = std::make_shared<std::atomic<u64>>(1u);
        view.m_world = grid.activeWorldIdentity();
        view.m_layout = kGridParticleNumericalLayout;
        view.m_stride = kGridParticleNumericalStride;
        view.m_readonly_stride = kGridParticleReadonlyStride;
        view.m_origin = 3.0;
        view.m_device_epoch = 1u;
        view.m_publication = 1u;
        view.m_terrain_revision = 1u;
        view.m_joint_tick = 1u;

        GridStagedFrame stage{};
        stage.m_world_edge = WorldLightingPass::kWorldEdge;
        stage.m_cell_size_m = 1.0f;
        stage.m_terrain_visuals = {solid, liquid, opaque_liquid};
        stage.m_tiles.push_back(
            GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 0u});
        stage.m_gpu_particles = view;
        PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));
        PPR_TEST_ASSERT(not grid.applyGpuParticleView(view));

        CameraModel model{};
        model.m_camera_mode = ECameraProjection::orthographic;
        model.m_origin = float3{-0.5f, 0.0f, -0.5f};
        model.m_ortho_scale = 8.0f;
        Camera camera{ECameraProjection::orthographic};
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, 64, 64}});
        const auto snapshot = camera.getSnapshot();

        // The class states are only meaningful with a depth attachment, so the
        // pass supplies the D32Float surface the signature names.
        rhi::TextureDesc target_description{};
        target_description.type = rhi::TextureType::Texture2D;
        target_description.size = {.width = 64u, .height = 64u, .depth = 1u};
        target_description.arrayLength = 1u;
        target_description.mipCount = 1u;
        target_description.format = rhi::Format::RGBA16Float;
        target_description.memoryType = rhi::MemoryType::DeviceLocal;
        target_description.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::CopySource));
        target_description.defaultState = rhi::ResourceState::RenderTarget;
        rhi::ComPtr<rhi::ITexture> target{};
        PPR_TEST_ASSERT(
            not make_error_code(fixture.device().createTexture(target_description, nullptr, target.writeRef())));

        rhi::TextureDesc depth_description = target_description;
        depth_description.format = rhi::Format::D32Float;
        depth_description.usage = rhi::TextureUsage::DepthStencil;
        depth_description.defaultState = rhi::ResourceState::DepthWrite;
        rhi::ComPtr<rhi::ITexture> depth{};
        rhi::ComPtr<rhi::ITextureView> depth_view{};
        PPR_TEST_ASSERT(
            not make_error_code(fixture.device().createTexture(depth_description, nullptr, depth.writeRef())));
        PPR_TEST_ASSERT(not make_error_code(depth->getDefaultView(depth_view.writeRef())));

        const auto viewport = rhi::Viewport::fromSize(64.0f, 64.0f);
        const auto scissor = rhi::ScissorRect::fromSize(64u, 64u);
        PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot));
        const auto prepare = [&](const PreRenderContext &context) -> std::error_code {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.prepareGpuParticles(context));
            return grid.prepareParticleSurface(context, snapshot, viewport, scissor);
        };
        // The frame draws like the scene families: the legacy tile first, then
        // the restored particle classes. The terrain draw also creates the cell
        // atlas/dummy the surface bindings require (a particle-only frame would
        // bind a null diagnostic buffer).
        // Measure the particle classes exactly: the legacy CPU-staged tile draw
        // does not bump m_draw_commands (only the GPU-visibility/indirect and
        // particle lanes do), so the delta below is the per-class count.
        u64 particle_draws_before{};
        u64 particle_draws_after{};
        const auto draw = [&](const DrawContext &context) -> std::error_code {
            if (const auto ec = grid.render(context)) {
                return ec;
            }
            particle_draws_before = grid.observations().m_draw_commands;
            if (const auto ec = grid.renderSolidLiquidParticles(context)) {
                return ec;
            }
            if (const auto ec = grid.renderGasParticles(context)) {
                return ec;
            }
            particle_draws_after = grid.observations().m_draw_commands;
            return {};
        };

        DrawSubmission submission{"grid particle classes", DrawCallback{draw}};
        submission.m_viewport = viewport;
        submission.m_scissor = scissor;
        rhi::ComPtr<rhi::ITextureView> target_view{};
        PPR_TEST_ASSERT(not make_error_code(target->getDefaultView(target_view.writeRef())));
        rhi::RenderPassColorAttachment color{};
        color.view = target_view.get();
        color.clearValue[3] = 1.0f;
        rhi::RenderPassDepthStencilAttachment depth_attachment{};
        depth_attachment.view = depth_view.get();
        depth_attachment.depthClearValue = 1.0f;
        rhi::RenderPassDesc pass_description{};
        pass_description.colorAttachments = &color;
        pass_description.colorAttachmentCount = 1u;
        pass_description.depthStencilAttachment = &depth_attachment;

        const auto before = grid.observations();
        PPR_TEST_ASSERT(not renderer.render(
            string_literal{std::in_place, "grid particle classes"}, pass_description, {submission},
            PreRenderCallback{prepare}));
        grid.notifyFrameSubmitted(renderer.lastSubmittedFenceValue());
        PPR_TEST_ASSERT(not renderer.waitOnHost());
        PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
        const auto after = grid.observations();
        // One draw per particle class over the same prepared ids/arguments: the
        // opaque class (solid and opaque-liquid rows), the blended class and the
        // gas lane.
        PPR_TEST_ASSERT(particle_draws_after == particle_draws_before + 3u);
        PPR_TEST_ASSERT(after.m_particle_root_bindings <= 3u);
        // Every published material is in the palette, so the identity guard has
        // nothing to count here; an absent id is covered by the selection
        // helper's `unknown_material` case.
        PPR_TEST_ASSERT(after.m_particle_description_rejections == 0u);

        // The packed class follows kSurfaceOpticalBlend only, and the description
        // family follows the phase: the opaque liquid row is packed into the
        // opaque class (the pipeline that draws it) while its family is liquid,
        // and the optical liquid row is packed into the blended class.
        std::array<ParticleGpu, 4u> packed{};
        const auto particle_buffers = grid.particleBuffersForTest();
        PPR_TEST_ASSERT(not make_error_code(
            fixture.device().readBuffer(particle_buffers[0u], 0u, packed.size() * sizeof(ParticleGpu), packed.data())));
        const auto class_of = [](const ParticleGpu &row) { return (row.m_material_flags_temperature >> 12u) & 0xfu; };
        PPR_TEST_ASSERT(class_of(packed[0u]) == 0u and class_of(packed[2u]) == 0u);
        PPR_TEST_ASSERT(class_of(packed[1u]) == 2u);
        PPR_TEST_ASSERT(class_of(packed[3u]) == 1u);
        PPR_TEST_ASSERT((packed[2u].m_material_flags_temperature & 0xfffu) == 3u);

        auto *const gas = grid.particlePipelineForTest(EGridParticleDrawClass::gas);
        auto *const opaque = grid.particlePipelineForTest(EGridParticleDrawClass::opaque);
        auto *const optical = grid.particlePipelineForTest(EGridParticleDrawClass::optical);
        PPR_TEST_ASSERT(gas != nullptr and opaque != nullptr and optical != nullptr);
        PPR_TEST_ASSERT(gas != opaque and opaque != optical and gas != optical);

        // Gas tests strict Less without writing depth. This x1 entry writes
        // straight alpha; the sample-rate entry premultiplies and uses One.
        const rhi::RenderPipelineDesc &gas_desc = gas->getDesc();
        PPR_TEST_ASSERT(gas_desc.depthStencil.depthTestEnable and not gas_desc.depthStencil.depthWriteEnable);
        PPR_TEST_ASSERT(gas_desc.depthStencil.depthFunc == rhi::ComparisonFunc::Less);
        PPR_TEST_ASSERT(gas_desc.targets[0u].enableBlend);
        PPR_TEST_ASSERT(gas_desc.targets[0u].color.srcFactor == rhi::BlendFactor::SrcAlpha);
        PPR_TEST_ASSERT(gas_desc.targets[0u].color.dstFactor == rhi::BlendFactor::InvSrcAlpha);

        // Opaque composite: strict Less, depth writes on, premultiplied blending.
        const rhi::RenderPipelineDesc &opaque_desc = opaque->getDesc();
        PPR_TEST_ASSERT(opaque_desc.depthStencil.depthTestEnable and opaque_desc.depthStencil.depthWriteEnable);
        PPR_TEST_ASSERT(opaque_desc.depthStencil.depthFunc == rhi::ComparisonFunc::Less);
        PPR_TEST_ASSERT(opaque_desc.targets[0u].enableBlend);
        PPR_TEST_ASSERT(opaque_desc.targets[0u].color.srcFactor == rhi::BlendFactor::One);
        PPR_TEST_ASSERT(opaque_desc.targets[0u].color.dstFactor == rhi::BlendFactor::InvSrcAlpha);

        // Optical composite: strict Less, no depth writes, premultiplied blending.
        const rhi::RenderPipelineDesc &optical_desc = optical->getDesc();
        PPR_TEST_ASSERT(optical_desc.depthStencil.depthTestEnable and not optical_desc.depthStencil.depthWriteEnable);
        PPR_TEST_ASSERT(optical_desc.depthStencil.depthFunc == rhi::ComparisonFunc::Less);
        PPR_TEST_ASSERT(optical_desc.targets[0u].enableBlend);
        PPR_TEST_ASSERT(optical_desc.targets[0u].color.srcFactor == rhi::BlendFactor::One);
        PPR_TEST_ASSERT(optical_desc.targets[0u].color.dstFactor == rhi::BlendFactor::InvSrcAlpha);
        PPR_TEST_ASSERT(
            opaque_desc.multisample.sampleCount == 1u and
            optical_desc.multisample.sampleCount == 1u and
            gas_desc.multisample.sampleCount == 1u);

        // Terrain pass and gas class selectors share the scalar block.
        shader::SharedModule module{};
        PPR_TEST_ASSERT(not fixture.m_shaders->loadModuleFromFile(
            std::filesystem::current_path() / "shaders" / "grid_tiles.slang", "grid_tiles", module.writeRef()));
        auto *const layout = module->getLayout();
        PPR_TEST_ASSERT(layout != nullptr);
        slang::TypeLayoutReflection *switch_layout = nullptr;
        for (unsigned index = 0u; index < layout->getParameterCount(); ++index) {
            auto *const parameter = layout->getParameterByIndex(index);
            if (std::string_view{parameter->getName()} == "g_grid_pass") {
                switch_layout = parameter->getTypeLayout()->getElementTypeLayout();
                break;
            }
        }

        PPR_TEST_ASSERT(switch_layout != nullptr);
        PPR_TEST_ASSERT(switch_layout->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM) == 16u);
        constexpr std::array<std::pair<const char *, u32>, 4u> switch_fields{{
            {"pass", 0u},
            {"particle_class", 4u},
            {"pad", 8u},
            {"pad2", 12u},
        }};
        PPR_TEST_ASSERT(switch_layout->getFieldCount() == static_cast<unsigned>(switch_fields.size()));
        for (u32 index = 0u; index < switch_fields.size(); ++index) {
            auto *const field = switch_layout->getFieldByIndex(index);
            PPR_TEST_ASSERT(field != nullptr);
            PPR_TEST_ASSERT(std::string_view{field->getName()} == switch_fields[index].first);
            PPR_TEST_ASSERT(field->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM) == switch_fields[index].second);
            PPR_TEST_ASSERT(field->getTypeLayout()->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM) == 4u);
        }

        // The lane constant buffer the selection, accumulation and composite
        // entries share. Its field order is the ABI the three pipelines read, so
        // the test pins the same names and offsets the production reflection
        // check enforces instead of trusting only the shader-side compiler.
        slang::TypeLayoutReflection *lane_layout = nullptr;
        for (unsigned index = 0u; index < layout->getParameterCount(); ++index) {
            auto *const parameter = layout->getParameterByIndex(index);
            if (std::string_view{parameter->getName()} == "g_particle_surface") {
                lane_layout = parameter->getTypeLayout()->getElementTypeLayout();
                break;
            }
        }

        PPR_TEST_ASSERT(lane_layout != nullptr);
        PPR_TEST_ASSERT(lane_layout->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM) == 16u);
        constexpr std::array<std::pair<const char *, u32>, 4u> lane_fields{{
            {"m_pixel_world", 0u},
            {"m_composite_class", 4u},
            {"m_slab_thickness", 8u},
            {"m_sample_count", 12u},
        }};
        PPR_TEST_ASSERT(lane_layout->getFieldCount() == static_cast<unsigned>(lane_fields.size()));
        for (u32 index = 0u; index < lane_fields.size(); ++index) {
            auto *const field = lane_layout->getFieldByIndex(index);
            PPR_TEST_ASSERT(field != nullptr);
            PPR_TEST_ASSERT(std::string_view{field->getName()} == lane_fields[index].first);
            PPR_TEST_ASSERT(field->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM) == lane_fields[index].second);
        }

        // The smoothing pass's second constant block: the frame's own zoom, the
        // clamped halo and the field extent. It is a scalar-only block (no
        // fixed-size array), so its layout is exactly eight 4-byte words.
        slang::TypeLayoutReflection *filter_layout = nullptr;
        for (unsigned index = 0u; index < layout->getParameterCount(); ++index) {
            auto *const parameter = layout->getParameterByIndex(index);
            if (std::string_view{parameter->getName()} == "g_particle_filter") {
                filter_layout = parameter->getTypeLayout()->getElementTypeLayout();
                break;
            }
        }

        PPR_TEST_ASSERT(filter_layout != nullptr);
        PPR_TEST_ASSERT(filter_layout->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM) == 32u);
        constexpr std::array<std::pair<const char *, u32>, 8u> filter_fields{{
            {"m_samples_per_cell", 0u},
            {"m_sigma_cell", 4u},
            {"m_halo", 8u},
            {"m_pad", 12u},
            {"m_extent_x", 16u},
            {"m_extent_y", 20u},
            {"m_pad2", 24u},
            {"m_pad3", 28u},
        }};
        PPR_TEST_ASSERT(filter_layout->getFieldCount() == static_cast<unsigned>(filter_fields.size()));
        for (u32 index = 0u; index < filter_fields.size(); ++index) {
            auto *const field = filter_layout->getFieldByIndex(index);
            PPR_TEST_ASSERT(field != nullptr);
            PPR_TEST_ASSERT(std::string_view{field->getName()} == filter_fields[index].first);
            PPR_TEST_ASSERT(field->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM) == filter_fields[index].second);
        }

        // The draw consumes the prepared conic, not orientation history or the
        // fill grid. Terrain exclusion still consumes the winner grid.
        u32 best_row_bindings = 0u;
        u32 cell_fill_bindings = 0u;
        u32 orientation_bindings = 0u;
        for (unsigned index = 0u; index < layout->getParameterCount(); ++index) {
            const std::string_view name{layout->getParameterByIndex(index)->getName()};
            if (name == "g_best_row")
                ++best_row_bindings;
            if (name == "g_cell_fill")
                ++cell_fill_bindings;
            if (name == "g_particle_orientation")
                ++orientation_bindings;

            PPR_TEST_ASSERT(name.find("tangent") == std::string_view::npos);
        }

        PPR_TEST_ASSERT(best_row_bindings >= 1u);
        PPR_TEST_ASSERT(cell_fill_bindings == 0u);
        PPR_TEST_ASSERT(orientation_bindings == 0u);

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_classes draws={} rejections={} opaque_depth=({},{}) "
                "optical_depth=({},{})",
                after.m_draw_commands - before.m_draw_commands, after.m_particle_description_rejections,
                opaque_desc.depthStencil.depthTestEnable, opaque_desc.depthStencil.depthWriteEnable,
                optical_desc.depthStencil.depthTestEnable, optical_desc.depthStencil.depthWriteEnable));
    };

    PPR_UNIT_TEST (held_publication_reculls_retained_rows_against_the_current_camera) {
        // The peer review's clarification 1: a held frame must rerasterise the
        // retained rows against the current camera. A pan that leaves a row's
        // frustum culls it, and a pan that brings another row in reveals it, while
        // the retained publication identity, the packed rows and the canonical cue
        // history stay untouched. An unchanged camera reuses the retained
        // compaction bit for bit and encodes no dispatch.
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        Renderer renderer{};
        PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not grid.shutdown());
            PPR_TEST_ASSERT(not renderer.shutdown());
        };

        GridTerrainVisual solid{};
        solid.m_material_id = 1u;
        solid.m_color_rgba = 0xff8040ffu;
        solid.m_ior = 1.0f;
        solid.m_roughness = 0.4f;
        solid.m_opacity = 1.0f;
        solid.m_surface_flags = kGridSurfaceParticleSolid;

        // Two rows 8 m apart on the z = 0 plane, small enough that the 3.0625 r
        // cull margin cannot keep both inside a narrow orthographic view.
        constexpr float particle_radius_m = 0.05f;
        constexpr float left_x_m = 1.0f;
        constexpr float right_x_m = 9.0f;
        constexpr float origin_cells = 3.0f;

        const auto makeMetadata = [&](const u32 count, const u64 version) {
            Array<GridParticleMetadataRow> rows(count);
            for (u32 row = 0u; row < count; ++row) {
                const auto cell = lighting::packCell(1u, 300.0);
                PPR_TEST_ASSERT(cell.has_value());
                rows[row].m_id_low = row + 1u;
                rows[row].m_source_row = row;
                rows[row].m_material_temperature = *cell;
                rows[row].m_radius = particle_radius_m;
            }

            auto metadata = prepareGridParticleMetadata(
                fixture.device(), std::span<const GridParticleMetadataRow>{rows.data(), rows.size()}, count, 1.0,
                version);
            PPR_TEST_ASSERT(metadata.has_value());
            return *metadata;
        };

        // Distinct per-row cues. The stored angle is the UNORIENTED half-angle of the
        // doubled motion axis, so it is quadratic in the motion: flipping both motion
        // components maps to the same axis and the same conic. Opposite-signed cross
        // terms therefore require opposite signs of motion.x * motion.y (quadrants
        // I/III versus II/IV), not a direction flip. For these cues, with the birth
        // slew landing on stretch 32/255 (bias 0, so eta = 1):
        //   row 0  motion ( 0.03,  0.04) -> phi = 0.9273 -> b = -0.055006,
        //                                   a = 0.958745, c = 0.926659
        //   row 1  motion ( 0.04, -0.03) -> phi = 2.4981 -> b = +0.055006,
        //                                   a = 0.926659, c = 0.958745
        // Equal |b| and identical eigenvalues: only a signed coefficient comparison
        // can tell these records apart.
        constexpr std::array<std::array<float, 2u>, 2u> motions{{{0.03f, 0.04f}, {0.04f, -0.03f}}};
        const auto makeHot = [&](const std::array<float, 2u> positions_x_m) {
            Array<std::array<float, 18u>> hot(positions_x_m.size());
            for (std::size_t row = 0u; row < hot.size(); ++row) {
                hot[row][0u] = positions_x_m[row] + origin_cells;
                hot[row][1u] = 1.0f + origin_cells;
                hot[row][2u] = motions[row][0u];
                hot[row][3u] = motions[row][1u];
                hot[row][15u] = 1.0f;
            }

            return hot;
        };
        const auto makeCold = [&](const u32 count) {
            Array<std::array<float, 7u>> cold(count);
            for (auto &row: cold) {
                row[1u] = std::numbers::pi_v<float> * particle_radius_m * particle_radius_m;
            }

            return cold;
        };
        const auto makeView = [&](const std::shared_ptr<const GridParticleMetadataResource> &metadata,
                                  const Array<std::array<float, 18u>> &hot, const Array<std::array<float, 7u>> &cold,
                                  const std::shared_ptr<std::atomic<u64>> &live_epoch, const u64 epoch) {
            GridParticleGpuView view{};
            view.m_numerical = makeBuffer(
                fixture.device(), hot.size() * sizeof(hot[0u]), kGridParticleNumericalStride, hot.data());
            view.m_readonly = makeBuffer(
                fixture.device(), cold.size() * sizeof(cold[0u]), kGridParticleReadonlyStride, cold.data());
            view.m_metadata = metadata;
            view.m_live_epoch = live_epoch;
            view.m_world = grid.activeWorldIdentity();
            view.m_layout = kGridParticleNumericalLayout;
            view.m_stride = kGridParticleNumericalStride;
            view.m_readonly_stride = kGridParticleReadonlyStride;
            view.m_origin = 3.0;
            view.m_device_epoch = epoch;
            view.m_publication = epoch;
            view.m_terrain_revision = 1u;
            view.m_joint_tick = epoch;
            return view;
        };

        const std::array<float, 2u> positions{left_x_m, right_x_m};
        auto live = std::make_shared<std::atomic<u64>>(1u);
        auto hot = makeHot(positions);
        auto cold = makeCold(2u);
        auto metadata = makeMetadata(2u, 1u);
        auto view = makeView(metadata, hot, cold, live, 1u);
        PPR_TEST_ASSERT(view.current());

        GridStagedFrame stage{};
        stage.m_world_edge = WorldLightingPass::kWorldEdge;
        stage.m_cell_size_m = 1.0f;
        stage.m_terrain_visuals = {solid};
        stage.m_tiles.push_back(
            GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 0u});
        stage.m_gpu_particles = view;
        PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));
        PPR_TEST_ASSERT(not grid.applyGpuParticleView(view));

        // A 64-pixel orthographic view. `rhi::getOrthoMatrix` is
        // `orthoD3D(0, width, 0, height, 0, 1)`, i.e. an OFF-CENTRE view box: the
        // visible world rectangle is origin + [0, W] * right + [0, H] * up, with
        // W = H = viewport * ortho_scale, not origin +/- extent/2. Place the origin
        // half an extent back along the screen axes so the requested world point is
        // the window centre, exactly as the density cohort fixture does.
        const auto snapshotFor = [](const float centre_x_m, const float scale) {
            constexpr float viewport_px = 64.0f;
            CameraModel model{};
            model.m_camera_mode = ECameraProjection::orthographic;
            model.m_origin = float3{0.0f, 0.0f, -0.5f};
            model.m_ortho_scale = scale;
            Camera camera{ECameraProjection::orthographic};
            camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, 64, 64}});
            const float half_extent = 0.5f * viewport_px * scale;
            const float3 centre{centre_x_m, 1.0f, -0.5f};
            model.m_origin = centre - camera.getRight() * half_extent - camera.getUp() * half_extent;
            camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, 64, 64}});
            return camera.getSnapshot();
        };

        rhi::TextureDesc target_description{};
        target_description.type = rhi::TextureType::Texture2D;
        target_description.size = {.width = 64u, .height = 64u, .depth = 1u};
        target_description.arrayLength = 1u;
        target_description.mipCount = 1u;
        target_description.format = rhi::Format::RGBA16Float;
        target_description.memoryType = rhi::MemoryType::DeviceLocal;
        target_description.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::CopySource));
        target_description.defaultState = rhi::ResourceState::RenderTarget;
        rhi::ComPtr<rhi::ITexture> target{};
        PPR_TEST_ASSERT(
            not make_error_code(fixture.device().createTexture(target_description, nullptr, target.writeRef())));

        rhi::TextureDesc depth_description = target_description;
        depth_description.format = rhi::Format::D32Float;
        depth_description.usage = rhi::TextureUsage::DepthStencil;
        depth_description.defaultState = rhi::ResourceState::DepthWrite;
        rhi::ComPtr<rhi::ITexture> depth{};
        rhi::ComPtr<rhi::ITextureView> depth_view{};
        PPR_TEST_ASSERT(
            not make_error_code(fixture.device().createTexture(depth_description, nullptr, depth.writeRef())));
        PPR_TEST_ASSERT(not make_error_code(depth->getDefaultView(depth_view.writeRef())));

        const auto viewport = rhi::Viewport::fromSize(64.0f, 64.0f);
        const auto scissor = rhi::ScissorRect::fromSize(64u, 64u);
        CameraSnapshot surface_camera{};
        const auto updateCamera = [&](const CameraSnapshot &camera) {
            surface_camera = camera;
            return grid.update(TimeSpan{}, camera);
        };
        std::optional<GridParticleMotionFrame> motion;
        bool released = false;
        const auto prepare = [&](const PreRenderContext &context) -> std::error_code {
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, released ? grid.prepareReleasedParticles(context) : grid.prepareGpuParticles(context));
            if (motion) {
                PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.prepareParticleMotion(context, *motion));
            }

            return grid.prepareParticleSurface(context, surface_camera, viewport, scissor);
        };
        const auto draw = [&](const DrawContext &context) -> std::error_code {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.render(context));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.renderSolidLiquidParticles(context));
            return grid.renderGasParticles(context);
        };
        DrawSubmission submission{"held particle recull", DrawCallback{draw}};
        submission.m_viewport = viewport;
        submission.m_scissor = scissor;
        rhi::ComPtr<rhi::ITextureView> target_view{};
        PPR_TEST_ASSERT(not make_error_code(target->getDefaultView(target_view.writeRef())));
        rhi::RenderPassColorAttachment color{};
        color.view = target_view.get();
        color.clearValue[3] = 1.0f;
        rhi::RenderPassDepthStencilAttachment depth_attachment{};
        depth_attachment.view = depth_view.get();
        depth_attachment.depthClearValue = 1.0f;
        rhi::RenderPassDesc pass_description{};
        pass_description.colorAttachments = &color;
        pass_description.colorAttachmentCount = 1u;
        pass_description.depthStencilAttachment = &depth_attachment;

        const auto encode = [&]() -> std::error_code {
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, renderer.render(
                              string_literal{std::in_place, "held particle recull"}, pass_description, {submission},
                              PreRenderCallback{prepare}));
            grid.notifyFrameSubmitted(renderer.lastSubmittedFenceValue(), released);
            PPR_RETURN_ERROR_ON_FAIL(GridPass, renderer.waitOnHost());
            return renderer.retireCompletedFrames();
        };

        const auto readArgs = [&]() {
            rhi::IndirectDrawArguments arguments{};
            rhi::IBuffer *const buffer = grid.particleBuffersForTest()[1u];
            PPR_TEST_ASSERT(buffer != nullptr);
            PPR_TEST_ASSERT(
                not make_error_code(fixture.device().readBuffer(buffer, 0u, sizeof(arguments), &arguments)));
            return arguments;
        };
        const auto readIds = [&](const u32 count) {
            Array<u32> ids(count, 0u);
            rhi::IBuffer *const buffer = grid.particleBuffersForTest()[2u];
            PPR_TEST_ASSERT(buffer != nullptr);
            if (not ids.empty()) {
                PPR_TEST_ASSERT(
                    not make_error_code(fixture.device().readBuffer(buffer, 0u, ids.size() * sizeof(u32), ids.data())));
            }

            return ids;
        };
        const auto readOrientation = [&](const u32 count) {
            Array<ParticleOrientationGpu> rows(count);
            rhi::IBuffer *const accepted = grid.particleOrientationAcceptedForTest();
            PPR_TEST_ASSERT(accepted != nullptr);
            PPR_TEST_ASSERT(not make_error_code(
                fixture.device().readBuffer(accepted, 0u, rows.size() * sizeof(ParticleOrientationGpu), rows.data())));
            return rows;
        };
        const auto sameOrientation = [](const auto &left, const auto &right) {
            return left.size() == right.size() and
                   (left.empty() or std::memcmp(left.data(), right.data(), left.size() * sizeof(left[0u])) == 0);
        };

        // IEEE binary16 decode for the record probe: exact, including signed zeros
        // and subnormals. `sign * magnitude` with `sign` decoded as +/-0 would lose
        // every subnormal, so the sign is applied to the magnitude explicitly.
        const auto halfValue = [](const u16 bits) {
            constexpr float subnormal_unit = std::bit_cast<float>(0x33800000u); // 2^-24
            const u32 exponent = (bits >> 10u) & 0x1fu;
            const u32 mantissa = bits & 0x3ffu;
            float magnitude{};
            if (exponent == 0u) {
                magnitude = static_cast<float>(mantissa) * subnormal_unit;
            } else if (exponent == 0x1fu) {
                return std::bit_cast<float>(0x7f800000u | (mantissa << 13u)) * ((bits & 0x8000u) != 0u ? -1.0f : 1.0f);
            } else {
                magnitude = std::bit_cast<float>(((exponent + 112u) << 23u) | (mantissa << 13u));
            }

            return (bits & 0x8000u) != 0u ? -magnitude : magnitude;
        };
        // Subnormal and signed-zero literals: the encoder/decoder pair is exact here.
        PPR_TEST_ASSERT(halfValue(0x0001u) == 5.9604644775390625e-08f); // +2^-24
        PPR_TEST_ASSERT(halfValue(0x8001u) == -5.9604644775390625e-08f); // -2^-24
        PPR_TEST_ASSERT(halfValue(0x03ffu) == 6.097555160522461e-05f); // 1023 * 2^-24
        PPR_TEST_ASSERT(halfValue(0x0000u) == 0.0f and not std::signbit(halfValue(0x0000u)));
        PPR_TEST_ASSERT(halfValue(0x8000u) == 0.0f and std::signbit(halfValue(0x8000u)));

        // Camera A: a 4 m window centred on x = 0, so x in [-2, 2], y in [-1, 3].
        // The left row at x = 1 is inside; the right row at x = 9 is 7 m outside.
        PPR_TEST_ASSERT(not updateCamera(snapshotFor(0.0f, 0.0625f)));
        PPR_TEST_ASSERT(grid.particleOrientationAcceptedForTest() == nullptr);
        PPR_TEST_ASSERT(not encode());
        PPR_TEST_ASSERT(grid.particlePresentationForTest() == EParticlePresentation::current);
        PPR_TEST_ASSERT(grid.particlePackedCountForTest() == 2u);
        const u32 camera_a_visible = readArgs().instanceCount;
        PPR_TEST_ASSERT(camera_a_visible == 1u);
        const auto camera_a_ids = readIds(1u);
        PPR_TEST_ASSERT(camera_a_ids[0u] == 0u);

        const auto packed_epoch = grid.particlePackedEpochForTest();
        const auto packed_encodes = grid.particlePackEncodesForTest();
        const auto retained_buffers = grid.particleBuffersForTest();
        const auto retained_conic = grid.particleConicForTest();
        const auto retained_orientation = readOrientation(2u);
        const auto retained_role = grid.particleOrientationAcceptedRoleForTest();
        // The retained packed rows themselves, byte for byte: a hold must reuse them
        // untouched (no pack, no solver read).
        const auto readPackedRows = [&]() {
            Array<std::byte> bytes(std::size_t{grid.particlePackedCountForTest()} * sizeof(ParticleGpu), std::byte{0});
            rhi::IBuffer *const buffer = grid.particleBuffersForTest()[0u];
            PPR_TEST_ASSERT(buffer != nullptr);
            PPR_TEST_ASSERT(not make_error_code(fixture.device().readBuffer(buffer, 0u, bytes.size(), bytes.data())));
            return bytes;
        };
        const auto retained_rows = readPackedRows();

        // The GPU record matches the canonical word it was derived from. Each row
        // carries a distinct cue (different axis, opposite-signed cross term), so
        // the signed coefficients pin the derivation, the writer's pair layout and
        // the decoder's row parity; the spectrum alone could not tell them apart.
        PPR_TEST_ASSERT(retained_conic != nullptr);
        const u32 conic_words = 3u * ((grid.particlePackedCountForTest() + 1u) / 2u);
        const auto readConic = [&]() {
            Array<u32> words(conic_words, 0u);
            PPR_TEST_ASSERT(not make_error_code(
                fixture.device().readBuffer(retained_conic, 0u, words.size() * sizeof(u32), words.data())));
            return words;
        };
        const Array<u32> conic = readConic();
        float worst_eigenvalue_error{};
        std::array<float, 2u> cross_terms{};
        for (u32 row = 0u; row < grid.particlePackedCountForTest(); ++row) {
            const u32 cue = retained_orientation[row].m_angle_bias_stretch;
            const u32 bias = (cue >> 16u) & 0xffu;
            const u32 stretch = (cue >> 24u) & 0xffu;
            const float anisotropy = kGridParticleTangentContourBias * (static_cast<float>(bias) / 255.0f);
            const float stretch_scale = 1.0f +
                                        (kGridParticleStretchCap - 1.0f) * (static_cast<float>(stretch) / 255.0f);
            const float along = 1.0f / (stretch_scale * stretch_scale);
            const float across_ratio = (1.0f + 0.5f * anisotropy) / (1.0f - 0.5f * anisotropy);
            const float across = across_ratio * across_ratio;
            const float radians = static_cast<float>(cue & 0xffffu) * std::numbers::pi_v<float> / 65536.0f;
            const float cosine = std::cos(radians);
            const float sine = std::sin(radians);
            const float expected_a = cosine * cosine * along + sine * sine * across;
            const float expected_b = cosine * sine * (along - across);
            const float expected_c = sine * sine * along + cosine * cosine * across;

            const std::size_t base = 3u * (row / 2u) + row % 2u;
            u16 a_bits{}, b_bits{}, c_bits{};
            if (row % 2u == 0u) {
                a_bits = static_cast<u16>(conic[base] & 0xffffu);
                b_bits = static_cast<u16>(conic[base] >> 16u);
                c_bits = static_cast<u16>(conic[base + 1u] & 0xffffu);
            } else {
                a_bits = static_cast<u16>(conic[base] >> 16u);
                b_bits = static_cast<u16>(conic[base + 1u] & 0xffffu);
                c_bits = static_cast<u16>(conic[base + 1u] >> 16u);
            }

            const float a = halfValue(a_bits);
            const float b = halfValue(b_bits);
            const float c = halfValue(c_bits);
            // Signed, componentwise: a swapped parity, a flipped cross term or a
            // rotated metric cannot satisfy these against the row's own cue.
            PPR_TEST_ASSERT(std::abs(a - expected_a) <= 1.0f / 1024.0f);
            PPR_TEST_ASSERT(std::abs(b - expected_b) <= 1.0f / 4096.0f);
            PPR_TEST_ASSERT(std::abs(c - expected_c) <= 1.0f / 1024.0f);
            PPR_TEST_ASSERT(expected_b * expected_b > 0.0f);

            const float difference = a - c;
            const float lambda_min = 0.5f * (a + c - std::sqrt(difference * difference + 4.0f * b * b));
            const float lambda_max = a + c - lambda_min;
            // binary16 half-rounding of the two diagonals bounds a metric
            // eigenvalue shift by 2 * 2^-10 + 2^-12, and the determinant follows;
            // these probes pin the derivation and the packing, not bit identity.
            const float tolerance = 4.0f / 1024.0f;
            PPR_TEST_ASSERT(std::abs(lambda_min - along) <= tolerance);
            PPR_TEST_ASSERT(std::abs(lambda_max - across) <= tolerance);
            // sqrt(det) is 1/det(K) = 1/(k eta), and eta = 1/across_ratio.
            PPR_TEST_ASSERT(std::abs(std::sqrt(a * c - b * b) - across_ratio / stretch_scale) <= tolerance);
            // The decoded support can never exceed 3 r: 1.5 R.
            PPR_TEST_ASSERT(1.0f / std::sqrt(lambda_min) <= kGridParticleStretchCap + tolerance);
            cross_terms[row] = b;
            worst_eigenvalue_error = std::max(
                {worst_eigenvalue_error, std::abs(lambda_min - along), std::abs(lambda_max - across)});
        }

        // The two rows carry cues from opposite motion quadrants, so their cross
        // terms have opposite signs while their eigenvalues agree: an implementation
        // that collapsed the cue or swapped the row parity fails here.
        PPR_TEST_ASSERT(cross_terms[0u] < 0.0f and cross_terms[1u] > 0.0f);
        PPR_TEST_ASSERT(cross_terms[0u] * cross_terms[1u] < 0.0f);

        // Every checkpoint reads the compacted IDs once and logs the actual values
        // before asserting, so a future failure reports the observed array rather
        // than a guessed permutation. IDs are global packed-row indices and must be
        // strictly ascending: the design resolves an equal-distance tie to the
        // first (lowest-row) instance, which a reordered compaction would break.
        const auto checkIds = [&](const char *const label, const Array<u32> &ids) {
            const u32 published = readArgs().instanceCount;
            std::string joined{};
            for (const u32 id: ids) {
                joined += std::format("{} ", id);
            }

            _.log(
                std::format(
                    "WORLD_LIGHTING_MATERIAL held_recull {} ids=[{}] args={} slot={} dispatches={}", label, joined,
                    published, grid.particleBuffersForTest() == retained_buffers ? "retained" : "rotated",
                    grid.observations().m_dispatch_commands));
            PPR_TEST_ASSERT(ids.size() == published);
            for (std::size_t index = 0u; index < ids.size(); ++index) {
                PPR_TEST_ASSERT(ids[index] < grid.particlePackedCountForTest());
                if (index != 0u) {
                    PPR_TEST_ASSERT(ids[index - 1u] < ids[index]);
                }
            }
        };

        // A repeated publication with an unchanged camera reuses the retained
        // compaction exactly: same slot buffers, same visible set, no dispatch and
        // the same accepted history. The publisher bumps the shared live epoch in
        // place, exactly as the production hold does, so the retained view is no
        // longer current while its allocation stays valid.
        PPR_TEST_ASSERT(live != nullptr);
        live->store(view.m_device_epoch + 1u, std::memory_order_release);
        PPR_TEST_ASSERT(not view.current());
        PPR_TEST_ASSERT(not grid.applyGpuParticleView(view));
        PPR_TEST_ASSERT(grid.particlePresentationForTest() == EParticlePresentation::held);

        const auto dispatches_before_hold = grid.observations().m_dispatch_commands;
        PPR_TEST_ASSERT(not encode());
        const auto unchanged = grid.observations();
        PPR_TEST_ASSERT(unchanged.m_dispatch_commands == dispatches_before_hold + 2u);
        PPR_TEST_ASSERT(grid.particleHoldAttemptsForTest() == 1u);
        PPR_TEST_ASSERT(grid.particleBuffersForTest() == retained_buffers);
        PPR_TEST_ASSERT(grid.particlePackedEpochForTest() == packed_epoch);
        PPR_TEST_ASSERT(grid.particlePackEncodesForTest() == packed_encodes);
        PPR_TEST_ASSERT(grid.particleOrientationAcceptedRoleForTest() == retained_role);
        const auto hold_ids = readIds(1u);
        checkIds("unchanged hold", hold_ids);
        PPR_TEST_ASSERT(hold_ids[0u] == 0u);
        // A reuse re-derives nothing, so the derived record is byte-identical.
        PPR_TEST_ASSERT(readConic() == conic);
        PPR_TEST_ASSERT(readPackedRows() == retained_rows);

        // Camera C: a 16 m window centred on x = 5, so x in [-3, 13], y in [-7, 9].
        // Both retained rows are inside with at least 3 m of margin against the
        // 3.0625 r = 0.153 m cull radius, so the row that camera A culled must
        // appear, and the recull costs the existing three dispatches.
        PPR_TEST_ASSERT(not updateCamera(snapshotFor(5.0f, 0.25f)));
        const auto dispatches_before_recull = grid.observations().m_dispatch_commands;
        PPR_TEST_ASSERT(not encode());
        PPR_TEST_ASSERT(grid.particleHoldAttemptsForTest() == 2u);
        PPR_TEST_ASSERT(grid.particlePresentationForTest() == EParticlePresentation::held);
        const u32 camera_c_visible = readArgs().instanceCount;
        PPR_TEST_ASSERT(camera_c_visible == 2u);
        const auto slot_one_ids = readIds(2u);
        checkIds("recull slot 1", slot_one_ids);
        PPR_TEST_ASSERT(slot_one_ids == Array<u32>{0u, 1u});
        PPR_TEST_ASSERT(grid.observations().m_dispatch_commands == dispatches_before_recull + 5u);
        PPR_TEST_ASSERT(grid.particlePackedEpochForTest() == packed_epoch);
        PPR_TEST_ASSERT(grid.particlePackEncodesForTest() == packed_encodes);
        PPR_TEST_ASSERT(grid.particlePackedCountForTest() == 2u);
        PPR_TEST_ASSERT(grid.particleOrientationAcceptedRoleForTest() == retained_role);
        PPR_TEST_ASSERT(sameOrientation(readOrientation(2u), retained_orientation));
        // A recull re-derives the same record from the same accepted word.
        PPR_TEST_ASSERT(readConic() == conic);

        // Camera B: the same 4 m window centred on x = 8, so x in [6, 10]. The
        // right row stays and the left row leaves the frustum, while the retained
        // publication identity is unchanged.
        PPR_TEST_ASSERT(not updateCamera(snapshotFor(8.0f, 0.0625f)));
        PPR_TEST_ASSERT(not encode());
        PPR_TEST_ASSERT(grid.particleHoldAttemptsForTest() == 3u);
        const auto slot_two_ids = readIds(1u);
        checkIds("recull slot 2", slot_two_ids);
        PPR_TEST_ASSERT(slot_two_ids[0u] == 1u);
        PPR_TEST_ASSERT(grid.particlePackedEpochForTest() == packed_epoch);
        PPR_TEST_ASSERT(grid.particlePackEncodesForTest() == packed_encodes);
        PPR_TEST_ASSERT(grid.particleOrientationAcceptedRoleForTest() == retained_role);
        PPR_TEST_ASSERT(sameOrientation(readOrientation(2u), retained_orientation));

        // Back to camera C: the third ring slot, so every prepared slot has been
        // written by a held recull root rather than only by the pack frame.
        PPR_TEST_ASSERT(not updateCamera(snapshotFor(5.0f, 0.25f)));
        PPR_TEST_ASSERT(not encode());
        PPR_TEST_ASSERT(grid.particleHoldAttemptsForTest() == 4u);
        const auto slot_three_ids = readIds(2u);
        checkIds("recull slot 3", slot_three_ids);
        PPR_TEST_ASSERT(slot_three_ids == slot_one_ids);

        // A definitely-unsubmitted changed-camera attempt must not replace the
        // accepted compaction: prepare at camera B and discard before submission,
        // then hold at the committed camera C with no compaction dispatch at all.
        // Retrying camera B must encode exactly the three dispatches again.
        const auto prepareWithoutSubmit = [&](const CameraSnapshot &camera) {
            const auto *const accepted = grid.particleOrientationAcceptedForTest();
            PPR_TEST_ASSERT(not grid.update(TimeSpan{}, camera));
            rhi::ComPtr<rhi::ICommandEncoder> encoder{};
            PPR_TEST_ASSERT(not make_error_code(fixture.m_queue->createCommandEncoder(encoder.writeRef())));
            FenceWaitHook wait{[&](const FenceCompletionValue value) { return renderer.waitForFenceValue(value); }};
            PreRenderContext context{fixture.device(), *encoder, renderer.completedFenceValue(), std::move(wait)};
            PPR_TEST_ASSERT(not grid.prepareGpuParticles(context));
            PPR_TEST_ASSERT(grid.particleOrientationAcceptedForTest() == accepted);
            const auto bytes = grid.observations().m_particle_orientation_bytes;

            // All submitted readers have completed. Only this encoder can
            // still prevent replacing the slot's timing queries.
            const auto completed = renderer.completedFenceValue();
            PPR_TEST_ASSERT(grid.setParticleTimingQueriesForTest({}, completed) == std::errc::device_or_resource_busy);
            grid.discardUnsubmittedParticles();
            PPR_TEST_ASSERT(not grid.setParticleTimingQueriesForTest({}, completed));
            PPR_TEST_ASSERT(grid.particleOrientationAcceptedForTest() == accepted);
            return bytes;
        };
        const auto original_bytes = grid.observations().m_particle_orientation_bytes;
        PPR_TEST_ASSERT(prepareWithoutSubmit(snapshotFor(8.0f, 0.0625f)) == original_bytes);
        const auto committed_buffers = grid.particleBuffersForTest();
        PPR_TEST_ASSERT(not updateCamera(snapshotFor(5.0f, 0.25f)));
        const auto dispatches_after_rejection = grid.observations().m_dispatch_commands;
        PPR_TEST_ASSERT(not encode());
        PPR_TEST_ASSERT(grid.observations().m_dispatch_commands == dispatches_after_rejection + 2u);
        PPR_TEST_ASSERT(grid.particleBuffersForTest() == committed_buffers);
        PPR_TEST_ASSERT(readIds(2u) == slot_one_ids);
        PPR_TEST_ASSERT(grid.particlePackedEpochForTest() == packed_epoch);
        PPR_TEST_ASSERT(grid.particlePackEncodesForTest() == packed_encodes);

        PPR_TEST_ASSERT(not updateCamera(snapshotFor(8.0f, 0.0625f)));
        const auto dispatches_before_retry = grid.observations().m_dispatch_commands;
        PPR_TEST_ASSERT(not encode());
        PPR_TEST_ASSERT(grid.observations().m_dispatch_commands == dispatches_before_retry + 5u);
        PPR_TEST_ASSERT(readIds(1u)[0u] == 1u);

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL held_recull rows={} eigenvalues={:.3e} visible=({},{},{}) discharges={} "
                "packs={} epoch={}",
                grid.particlePackedCountForTest(), worst_eigenvalue_error, camera_a_visible, camera_c_visible,
                slot_two_ids.size(), grid.observations().m_dispatch_commands, grid.particlePackEncodesForTest(),
                grid.particlePackedEpochForTest()));

        // The expired solver view is not a history buffer. A new accepted
        // publication interpolates against the last packed raw centres.
        auto next = makeView(metadata, makeHot({5.0f, 9.0f}), cold, live, 2u);
        next.m_previous_tick = 1u;
        const auto checkCentre = [&](const float alpha, const float expected) {
            next.m_interpolation = alpha;
            PPR_TEST_ASSERT(not grid.applyGpuParticleView(next));
            PPR_TEST_ASSERT(not encode());

            const auto bytes = readPackedRows();
            float centre{};
            std::memcpy(&centre, bytes.data(), sizeof(centre));
            PPR_TEST_ASSERT(centre == expected);
        };

        checkCentre(0.5f, 3.0f);
        motion.emplace();
        checkCentre(0.75f, 4.0f);
        PPR_TEST_ASSERT(motion->m_snapshot != nullptr);
        motion->m_previous = std::move(motion->m_snapshot);

        // Same camera, expired solver view. Recull from the accepted pair.
        live->store(3u, std::memory_order_release);
        released = true;
        const auto packs = grid.particlePackEncodesForTest();
        PPR_TEST_ASSERT(grid.hasParticleEndpoint());
        PPR_TEST_ASSERT(not encode());
        PPR_TEST_ASSERT(not grid.hasParticleEndpoint());
        PPR_TEST_ASSERT(motion->m_snapshot and motion->m_snapshot != motion->m_previous);
        PPR_TEST_ASSERT(motion->m_snapshot->m_identity == motion->m_previous->m_identity);
        motion.reset();
        PPR_TEST_ASSERT(grid.particlePackEncodesForTest() == packs);
        const auto endpoint = readPackedRows();
        float x{};
        std::memcpy(&x, endpoint.data(), sizeof(x));
        PPR_TEST_ASSERT(x == 5.0f);
        released = false;

        // A terrain edit snaps immediately, even when identities survive.
        next = makeView(metadata, makeHot({7.0f, 9.0f}), cold, live, 3u);
        next.m_previous_tick = 2u;
        next.m_terrain_revision = 2u;
        checkCentre(0.5f, 7.0f);

        // Grow from two rows to three. A rejected allocation must leave the
        // old rows drawable. Retrying advances survivors once and births row 3.
        const auto before_growth = readOrientation(2u);
        auto larger = makeHot(positions);
        larger.push_back(hot.front());
        larger.back()[0u] += 1.0f;
        live->store(4u, std::memory_order_release);
        const auto grown = makeView(makeMetadata(3u, 2u), larger, makeCold(3u), live, 4u);
        PPR_TEST_ASSERT(not grid.applyGpuParticleView(grown));
        const auto growth_bytes = prepareWithoutSubmit(surface_camera);
        PPR_TEST_ASSERT(grid.observations().m_particle_orientation_bytes == original_bytes);
        PPR_TEST_ASSERT(grid.observations().m_particle_retained_metadata_bytes == metadata->m_rows->getDesc().size);
        PPR_TEST_ASSERT(grid.particlePackedCountForTest() == 2u);
        PPR_TEST_ASSERT(sameOrientation(readOrientation(2u), before_growth));

        PPR_TEST_ASSERT(not encode());
        PPR_TEST_ASSERT(grid.particlePackedCountForTest() == 3u);
        PPR_TEST_ASSERT(
            growth_bytes == grid.observations().m_particle_orientation_bytes + 2u * sizeof(ParticleOrientationGpu));
        const auto after_growth = readOrientation(3u);
        PPR_TEST_ASSERT(grid.observations().m_particle_retained_metadata_bytes == 0u);
        PPR_TEST_ASSERT(after_growth[0].m_angle_bias_stretch != before_growth[0].m_angle_bias_stretch);
        PPR_TEST_ASSERT(after_growth[0].m_angle_bias_stretch != after_growth[2].m_angle_bias_stretch);
        PPR_TEST_ASSERT(after_growth[2].m_angle_bias_stretch == retained_orientation[0].m_angle_bias_stretch);
        PPR_TEST_ASSERT(not encode());
        PPR_TEST_ASSERT(sameOrientation(readOrientation(3u), after_growth));

        // A restored inventory with the same IDs but an earlier version starts
        // fresh, even though its rows fit in the already allocated buffers.
        live->store(5u, std::memory_order_release);
        const auto restored = makeView(makeMetadata(2u, 1u), hot, cold, live, 5u);
        PPR_TEST_ASSERT(not grid.applyGpuParticleView(restored));
        PPR_TEST_ASSERT(not encode());
        PPR_TEST_ASSERT(sameOrientation(readOrientation(2u), retained_orientation));
    };

    PPR_UNIT_TEST (held_recull_keeps_global_ascending_ids_across_blocks) {
        // A 4097-row publication whose only visible rows straddle the 256-lane group
        // boundary (rows 255/256) and blocks 15/16 (rows 4095/4096). A held recull
        // must reproduce the normal pack's complete ascending ID list, which is what
        // distinguishes a correct global block prefix from a merely correct
        // single-group result. 4097 is odd, so the final conic pair also covers the
        // neutral unused partner.
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        Renderer renderer{};
        PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not grid.shutdown());
            PPR_TEST_ASSERT(not renderer.shutdown());
        };

        GridTerrainVisual solid{};
        solid.m_material_id = 1u;
        solid.m_color_rgba = 0xff8040ffu;
        solid.m_ior = 1.0f;
        solid.m_roughness = 0.4f;
        solid.m_opacity = 1.0f;
        solid.m_surface_flags = kGridSurfaceParticleSolid;

        constexpr u32 row_count = 4097u;
        constexpr u32 visible_row_count = 6u;
        constexpr std::array<u32, visible_row_count> visible_rows{0u, 1u, 255u, 256u, 4095u, 4096u};
        constexpr float particle_radius_m = 0.05f;
        constexpr float origin_cells = 3.0f;

        // The visible rows share one in-window point; every other row sits far
        // outside both cameras, so the visibility mask is identical for the pack
        // and the recull while the camera itself moves.
        const auto makeMetadata = [&](const u64 version) {
            Array<GridParticleMetadataRow> rows(row_count);
            const auto cell = lighting::packCell(1u, 300.0);
            PPR_TEST_ASSERT(cell.has_value());
            for (u32 row = 0u; row < row_count; ++row) {
                rows[row].m_id_low = row + 1u;
                rows[row].m_source_row = row;
                rows[row].m_material_temperature = *cell;
                rows[row].m_radius = particle_radius_m;
            }

            auto metadata = prepareGridParticleMetadata(
                fixture.device(), std::span<const GridParticleMetadataRow>{rows.data(), rows.size()}, row_count, 1.0,
                version);
            PPR_TEST_ASSERT(metadata.has_value());
            return *metadata;
        };
        auto live = std::make_shared<std::atomic<u64>>(1u);
        // The numerical and readonly staging rows must match their declared strides
        // (16 * 4 = 64 and 6 * 4 + 4 property-index bytes = 28), so each has its own array type.
        const auto makeHot = [&]() {
            Array<std::array<float, 18u>> rows(row_count);
            for (u32 row = 0u; row < row_count; ++row) {
                const bool visible = std::ranges::find(visible_rows, row) != visible_rows.end();
                rows[row][0u] = (visible ? 1.0f : 2000.0f) + origin_cells;
                rows[row][1u] = (visible ? 1.0f : 2000.0f) + origin_cells;
                rows[row][15u] = 1.0f;
            }

            return rows;
        };
        const auto makeCold = [&]() {
            Array<std::array<float, 7u>> rows(row_count);
            for (auto &row: rows) {
                row[1u] = std::numbers::pi_v<float> * particle_radius_m * particle_radius_m;
            }

            return rows;
        };
        const auto hot = makeHot();
        const auto cold = makeCold();
        auto metadata = makeMetadata(1u);
        GridParticleGpuView view{};
        view.m_numerical = makeBuffer(
            fixture.device(), hot.size() * sizeof(hot[0u]), kGridParticleNumericalStride, hot.data());
        view.m_readonly = makeBuffer(
            fixture.device(), cold.size() * sizeof(cold[0u]), kGridParticleReadonlyStride, cold.data());
        view.m_metadata = metadata;
        view.m_live_epoch = live;
        view.m_world = grid.activeWorldIdentity();
        view.m_layout = kGridParticleNumericalLayout;
        view.m_stride = kGridParticleNumericalStride;
        view.m_readonly_stride = kGridParticleReadonlyStride;
        view.m_origin = 3.0;
        view.m_device_epoch = 1u;
        view.m_publication = 1u;
        view.m_terrain_revision = 1u;
        view.m_joint_tick = 1u;
        PPR_TEST_ASSERT(view.current());

        GridStagedFrame stage{};
        stage.m_world_edge = WorldLightingPass::kWorldEdge;
        stage.m_cell_size_m = 1.0f;
        stage.m_terrain_visuals = {solid};
        stage.m_tiles.push_back(
            GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 0u});
        stage.m_gpu_particles = view;
        PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));
        PPR_TEST_ASSERT(not grid.applyGpuParticleView(view));

        // Same helper as the two-row fixture: the orthographic window is
        // origin + [0, extent], so the origin is placed half an extent back.
        const auto snapshotFor = [](const float centre_x_m, const float scale) {
            constexpr float viewport_px = 64.0f;
            CameraModel model{};
            model.m_camera_mode = ECameraProjection::orthographic;
            model.m_origin = float3{0.0f, 0.0f, -0.5f};
            model.m_ortho_scale = scale;
            Camera camera{ECameraProjection::orthographic};
            camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, 64, 64}});
            const float half_extent = 0.5f * viewport_px * scale;
            const float3 centre{centre_x_m, 1.0f, -0.5f};
            model.m_origin = centre - camera.getRight() * half_extent - camera.getUp() * half_extent;
            camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, 64, 64}});
            return camera.getSnapshot();
        };

        rhi::TextureDesc target_description{};
        target_description.type = rhi::TextureType::Texture2D;
        target_description.size = {.width = 64u, .height = 64u, .depth = 1u};
        target_description.arrayLength = 1u;
        target_description.mipCount = 1u;
        target_description.format = rhi::Format::RGBA16Float;
        target_description.memoryType = rhi::MemoryType::DeviceLocal;
        target_description.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::CopySource));
        target_description.defaultState = rhi::ResourceState::RenderTarget;
        rhi::ComPtr<rhi::ITexture> target{};
        PPR_TEST_ASSERT(
            not make_error_code(fixture.device().createTexture(target_description, nullptr, target.writeRef())));
        rhi::TextureDesc depth_description = target_description;
        depth_description.format = rhi::Format::D32Float;
        depth_description.usage = rhi::TextureUsage::DepthStencil;
        depth_description.defaultState = rhi::ResourceState::DepthWrite;
        rhi::ComPtr<rhi::ITexture> depth{};
        rhi::ComPtr<rhi::ITextureView> depth_view{};
        PPR_TEST_ASSERT(
            not make_error_code(fixture.device().createTexture(depth_description, nullptr, depth.writeRef())));
        PPR_TEST_ASSERT(not make_error_code(depth->getDefaultView(depth_view.writeRef())));

        const auto viewport = rhi::Viewport::fromSize(64.0f, 64.0f);
        const auto scissor = rhi::ScissorRect::fromSize(64u, 64u);
        CameraSnapshot surface_camera{};
        const auto updateCamera = [&](const CameraSnapshot &camera) {
            surface_camera = camera;
            return grid.update(TimeSpan{}, camera);
        };
        const auto prepare = [&](const PreRenderContext &context) -> std::error_code {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.prepareGpuParticles(context));
            return grid.prepareParticleSurface(context, surface_camera, viewport, scissor);
        };
        const auto draw = [&](const DrawContext &context) -> std::error_code {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.render(context));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.renderSolidLiquidParticles(context));
            return grid.renderGasParticles(context);
        };
        DrawSubmission submission{"held recull cross-block order", DrawCallback{draw}};
        submission.m_viewport = viewport;
        submission.m_scissor = scissor;
        rhi::ComPtr<rhi::ITextureView> target_view{};
        PPR_TEST_ASSERT(not make_error_code(target->getDefaultView(target_view.writeRef())));
        rhi::RenderPassColorAttachment color{};
        color.view = target_view.get();
        color.clearValue[3] = 1.0f;
        rhi::RenderPassDepthStencilAttachment depth_attachment{};
        depth_attachment.view = depth_view.get();
        depth_attachment.depthClearValue = 1.0f;
        rhi::RenderPassDesc pass_description{};
        pass_description.colorAttachments = &color;
        pass_description.colorAttachmentCount = 1u;
        pass_description.depthStencilAttachment = &depth_attachment;

        const auto encode = [&]() -> std::error_code {
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, renderer.render(
                              string_literal{std::in_place, "held recull cross-block order"}, pass_description,
                              {submission}, PreRenderCallback{prepare}));
            grid.notifyFrameSubmitted(renderer.lastSubmittedFenceValue());
            PPR_RETURN_ERROR_ON_FAIL(GridPass, renderer.waitOnHost());
            return renderer.retireCompletedFrames();
        };
        const auto readIds = [&]() {
            Array<u32> ids(visible_row_count, 0u);
            rhi::IBuffer *const buffer = grid.particleBuffersForTest()[2u];
            PPR_TEST_ASSERT(buffer != nullptr);
            PPR_TEST_ASSERT(
                not make_error_code(fixture.device().readBuffer(buffer, 0u, ids.size() * sizeof(u32), ids.data())));
            return ids;
        };
        const auto checkIds = [&](const char *const label, const Array<u32> &ids) {
            const rhi::IndirectDrawArguments arguments = [&] {
                rhi::IndirectDrawArguments value{};
                rhi::IBuffer *const buffer = grid.particleBuffersForTest()[1u];
                PPR_TEST_ASSERT(buffer != nullptr);
                PPR_TEST_ASSERT(not make_error_code(fixture.device().readBuffer(buffer, 0u, sizeof(value), &value)));
                return value;
            }();
            std::string joined{};
            for (const u32 id: ids) {
                joined += std::format("{} ", id);
            }

            _.log(
                std::format(
                    "WORLD_LIGHTING_MATERIAL held_recull {} ids=[{}] args={} dispatches={}", label, joined,
                    arguments.instanceCount, grid.observations().m_dispatch_commands));
            PPR_TEST_ASSERT(arguments.instanceCount == visible_row_count);
            for (std::size_t index = 0u; index < ids.size(); ++index) {
                PPR_TEST_ASSERT(ids[index] == visible_rows[index]);
            }
        };

        // Camera A: a 4 m window at (0, 1). The six selected rows are at (1, 1); the
        // other 4091 rows are at (2000, 2000) and cannot enter either window.
        PPR_TEST_ASSERT(not updateCamera(snapshotFor(0.0f, 0.0625f)));
        PPR_TEST_ASSERT(not encode());
        PPR_TEST_ASSERT(grid.particlePresentationForTest() == EParticlePresentation::current);
        PPR_TEST_ASSERT(grid.particlePackedCountForTest() == row_count);
        const auto packed_ids = readIds();
        checkIds("normal pack", packed_ids);

        const auto packed_encodes = grid.particlePackEncodesForTest();
        const auto packed_epoch = grid.particlePackedEpochForTest();

        // The final conic pair: row 4096 is even and its odd partner 4097 is past the
        // count, so the pair is (neutral row, neutral partner). Exact words pin the
        // writer's pair layout and the odd tail on the GPU.
        rhi::IBuffer *const conic = grid.particleConicForTest();
        PPR_TEST_ASSERT(conic != nullptr);
        PPR_TEST_ASSERT(conic->getDesc().size == gridParticleConicBytes(row_count));
        const std::size_t last_pair_word = 3u * ((row_count + 1u) / 2u) - 3u;
        std::array<u32, 3u> tail{};
        PPR_TEST_ASSERT(not make_error_code(
            fixture.device().readBuffer(conic, last_pair_word * sizeof(u32), sizeof(tail), tail.data())));
        PPR_TEST_ASSERT(tail[0u] == 0x0000'3c00u); // a(4096) = 1, b(4096) = 0
        PPR_TEST_ASSERT(tail[1u] == 0x3c00'3c00u); // c(4096) = 1, a(4097 partner) = 1
        PPR_TEST_ASSERT(tail[2u] == 0x3c00'0000u); // b(4097 partner) = 0, c(4097 partner) = 1

        // Hold at a slightly wider camera with the same visibility mask: the recull
        // must reproduce the pack's full ascending list exactly.
        live->store(view.m_device_epoch + 1u, std::memory_order_release);
        PPR_TEST_ASSERT(not view.current());
        PPR_TEST_ASSERT(not grid.applyGpuParticleView(view));
        PPR_TEST_ASSERT(not updateCamera(snapshotFor(0.0f, 0.078125f)));
        const auto dispatches_before_recull = grid.observations().m_dispatch_commands;
        PPR_TEST_ASSERT(not encode());
        PPR_TEST_ASSERT(grid.observations().m_dispatch_commands == dispatches_before_recull + 5u);
        PPR_TEST_ASSERT(grid.particlePackEncodesForTest() == packed_encodes);
        PPR_TEST_ASSERT(grid.particlePackedEpochForTest() == packed_epoch);
        const auto recull_ids = readIds();
        checkIds("held recull", recull_ids);
        PPR_TEST_ASSERT(recull_ids == packed_ids);
    };

    PPR_UNIT_TEST (held_publication_keeps_the_accepted_liquid_lane_after_a_rejected_inventory) {
        // The peer review's retained-source rule. A hold draws the accepted packed
        // rows, so admission must be derived from that publication's metadata, not
        // from an incoming view that was installed and then definitely rejected.
        // Accepted liquid A -> rejected same-capacity solid inventory B -> A's epoch
        // revocation -> hold of A must still admit A's liquid lane on A's rows.
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        Renderer renderer{};
        PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not grid.shutdown());
            PPR_TEST_ASSERT(not renderer.shutdown());
        };

        GridTerrainVisual liquid{};
        liquid.m_material_id = 1u;
        liquid.m_color_rgba = 0x0000ffffu;
        liquid.m_ior = 1.0f;
        liquid.m_opacity = 1.0f;
        liquid.m_surface_flags = kGridSurfaceParticleLiquid;
        GridTerrainVisual solid{};
        solid.m_material_id = 2u;
        solid.m_color_rgba = 0xff8040ffu;
        solid.m_ior = 1.0f;
        solid.m_roughness = 0.4f;
        solid.m_opacity = 1.0f;
        solid.m_surface_flags = kGridSurfaceParticleSolid;

        constexpr float particle_radius_m = 0.05f;
        constexpr float origin_cells = 3.0f;
        // A's rows are in the camera window; B's are far away, so drawing B's rows
        // instead of A's would present no particles at all.
        const auto makeInventory = [&](const u32 material, const u64 version) {
            Array<GridParticleMetadataRow> rows(2u);
            for (u32 row = 0u; row < 2u; ++row) {
                const auto cell = lighting::packCell(static_cast<u16>(material), 300.0);
                PPR_TEST_ASSERT(cell.has_value());
                rows[row].m_id_low = static_cast<u32>(version) * 10u + row + 1u;
                rows[row].m_source_row = row;
                rows[row].m_material_temperature = *cell;
                rows[row].m_radius = particle_radius_m;
            }

            auto metadata = prepareGridParticleMetadata(
                fixture.device(), std::span<const GridParticleMetadataRow>{rows.data(), rows.size()}, 2u, 1.0, version);
            PPR_TEST_ASSERT(metadata.has_value());
            return *metadata;
        };
        const auto makeView = [&](const std::shared_ptr<const GridParticleMetadataResource> &metadata,
                                  const std::shared_ptr<std::atomic<u64>> &live_epoch, const u64 epoch) {
            Array<std::array<float, 18u>> hot(2u);
            Array<std::array<float, 7u>> cold(2u);
            for (u32 row = 0u; row < 2u; ++row) {
                const bool accepted_inventory = metadata->m_materials.front() == 1u;
                hot[row][0u] = (accepted_inventory ? 1.0f + static_cast<float>(row) : 2000.0f) + origin_cells;
                hot[row][1u] = (accepted_inventory ? 1.0f : 2000.0f) + origin_cells;
                hot[row][15u] = 1.0f;
                cold[row][1u] = std::numbers::pi_v<float> * particle_radius_m * particle_radius_m;
            }

            GridParticleGpuView view{};
            view.m_numerical = makeBuffer(
                fixture.device(), hot.size() * sizeof(hot[0u]), kGridParticleNumericalStride, hot.data());
            view.m_readonly = makeBuffer(
                fixture.device(), cold.size() * sizeof(cold[0u]), kGridParticleReadonlyStride, cold.data());
            view.m_metadata = metadata;
            view.m_live_epoch = live_epoch;
            view.m_world = grid.activeWorldIdentity();
            view.m_layout = kGridParticleNumericalLayout;
            view.m_stride = kGridParticleNumericalStride;
            view.m_readonly_stride = kGridParticleReadonlyStride;
            view.m_origin = 3.0;
            view.m_device_epoch = epoch;
            view.m_publication = epoch;
            view.m_terrain_revision = 1u;
            view.m_joint_tick = epoch;
            return view;
        };

        auto live_a = std::make_shared<std::atomic<u64>>(1u);
        auto live_b = std::make_shared<std::atomic<u64>>(4u);
        auto metadata_a = makeInventory(1u, 1u);
        auto metadata_b = makeInventory(2u, 4u);
        auto view_a = makeView(metadata_a, live_a, 1u);
        auto view_b = makeView(metadata_b, live_b, 4u);
        PPR_TEST_ASSERT(view_a.current() and view_b.current());

        GridStagedFrame stage{};
        stage.m_world_edge = WorldLightingPass::kWorldEdge;
        stage.m_cell_size_m = 1.0f;
        stage.m_terrain_visuals = {liquid, solid};
        stage.m_tiles.push_back(
            GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 0u});
        stage.m_gpu_particles = view_a;
        PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));
        PPR_TEST_ASSERT(not grid.applyGpuParticleView(view_a));

        const auto snapshot = [](const float centre_x_m, const float scale) {
            constexpr float viewport_px = 64.0f;
            CameraModel model{};
            model.m_camera_mode = ECameraProjection::orthographic;
            model.m_origin = float3{0.0f, 0.0f, -0.5f};
            model.m_ortho_scale = scale;
            Camera camera{ECameraProjection::orthographic};
            camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, 64, 64}});
            const float half_extent = 0.5f * viewport_px * scale;
            const float3 centre{centre_x_m, 1.0f, -0.5f};
            model.m_origin = centre - camera.getRight() * half_extent - camera.getUp() * half_extent;
            camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, 64, 64}});
            return camera.getSnapshot();
        };
        // A 4 m window centred on (1, 1): A's rows at x = 1 and x = 2 are inside;
        // B's rows at x = 2000 are far outside.
        const auto camera = snapshot(1.0f, 0.0625f);

        rhi::TextureDesc target_description{};
        target_description.type = rhi::TextureType::Texture2D;
        target_description.size = {.width = 64u, .height = 64u, .depth = 1u};
        target_description.arrayLength = 1u;
        target_description.mipCount = 1u;
        target_description.format = rhi::Format::RGBA16Float;
        target_description.memoryType = rhi::MemoryType::DeviceLocal;
        target_description.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::CopySource));
        target_description.defaultState = rhi::ResourceState::RenderTarget;
        rhi::ComPtr<rhi::ITexture> target{};
        PPR_TEST_ASSERT(
            not make_error_code(fixture.device().createTexture(target_description, nullptr, target.writeRef())));
        rhi::TextureDesc depth_description = target_description;
        depth_description.format = rhi::Format::D32Float;
        depth_description.usage = rhi::TextureUsage::DepthStencil;
        depth_description.defaultState = rhi::ResourceState::DepthWrite;
        rhi::ComPtr<rhi::ITexture> depth{};
        rhi::ComPtr<rhi::ITextureView> depth_view{};
        PPR_TEST_ASSERT(
            not make_error_code(fixture.device().createTexture(depth_description, nullptr, depth.writeRef())));
        PPR_TEST_ASSERT(not make_error_code(depth->getDefaultView(depth_view.writeRef())));

        const auto viewport = rhi::Viewport::fromSize(64.0f, 64.0f);
        const auto scissor = rhi::ScissorRect::fromSize(64u, 64u);
        const auto prepare = [&](const PreRenderContext &context) -> std::error_code {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.prepareGpuParticles(context));
            return grid.prepareParticleSurface(context, camera, viewport, scissor);
        };
        const auto draw = [&](const DrawContext &context) -> std::error_code {
            PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.render(context));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.renderSolidLiquidParticles(context));
            return grid.renderGasParticles(context);
        };
        DrawSubmission submission{"held accepted lane admission", DrawCallback{draw}};
        submission.m_viewport = viewport;
        submission.m_scissor = scissor;
        rhi::ComPtr<rhi::ITextureView> target_view{};
        PPR_TEST_ASSERT(not make_error_code(target->getDefaultView(target_view.writeRef())));
        rhi::RenderPassColorAttachment color{};
        color.view = target_view.get();
        color.clearValue[3] = 1.0f;
        rhi::RenderPassDepthStencilAttachment depth_attachment{};
        depth_attachment.view = depth_view.get();
        depth_attachment.depthClearValue = 1.0f;
        rhi::RenderPassDesc pass_description{};
        pass_description.colorAttachments = &color;
        pass_description.colorAttachmentCount = 1u;
        pass_description.depthStencilAttachment = &depth_attachment;

        const auto encode = [&]() -> std::error_code {
            PPR_RETURN_ERROR_ON_FAIL(
                GridPass, renderer.render(
                              string_literal{std::in_place, "held accepted lane admission"}, pass_description,
                              {submission}, PreRenderCallback{prepare}));
            grid.notifyFrameSubmitted(renderer.lastSubmittedFenceValue());
            PPR_RETURN_ERROR_ON_FAIL(GridPass, renderer.waitOnHost());
            return renderer.retireCompletedFrames();
        };
        const auto readIds = [&](const u32 count) {
            Array<u32> ids(count, 0u);
            rhi::IBuffer *const buffer = grid.particleBuffersForTest()[2u];
            PPR_TEST_ASSERT(buffer != nullptr);
            PPR_TEST_ASSERT(
                not make_error_code(fixture.device().readBuffer(buffer, 0u, ids.size() * sizeof(u32), ids.data())));
            return ids;
        };

        const auto readArgs = [&]() {
            rhi::IndirectDrawArguments arguments{};
            rhi::IBuffer *const buffer = grid.particleBuffersForTest()[1u];
            PPR_TEST_ASSERT(buffer != nullptr);
            PPR_TEST_ASSERT(
                not make_error_code(fixture.device().readBuffer(buffer, 0u, sizeof(arguments), &arguments)));
            return arguments;
        };

        // Accepted publication A: one admitted liquid lane, both rows visible.
        PPR_TEST_ASSERT(not grid.update(TimeSpan{}, camera));
        PPR_TEST_ASSERT(not encode());
        PPR_TEST_ASSERT(grid.particlePresentationForTest() == EParticlePresentation::current);
        PPR_TEST_ASSERT(grid.particleSurfaceAdmitted());
        PPR_TEST_ASSERT(grid.particleSurfaceClassMask() == (1u << static_cast<u32>(EGridParticleDrawClass::opaque)));
        const auto accepted_ids = readIds(2u);
        PPR_TEST_ASSERT(readArgs().instanceCount == 2u);
        PPR_TEST_ASSERT(accepted_ids == Array<u32>{0u, 1u});
        const auto packed_epoch = grid.particlePackedEpochForTest();
        const auto packed_encodes = grid.particlePackEncodesForTest();

        // Revoke A, install B (current, solid inventory), prepare it and reject the
        // frame before submission. The accepted rows, count and metadata stay A's.
        live_a->store(view_a.m_device_epoch + 1u, std::memory_order_release);
        PPR_TEST_ASSERT(not view_a.current());
        PPR_TEST_ASSERT(not grid.applyGpuParticleView(view_b));
        PPR_TEST_ASSERT(not grid.update(TimeSpan{}, camera));
        {
            rhi::ComPtr<rhi::ICommandEncoder> encoder{};
            PPR_TEST_ASSERT(not make_error_code(fixture.m_queue->createCommandEncoder(encoder.writeRef())));
            FenceWaitHook wait{[&](const FenceCompletionValue value) { return renderer.waitForFenceValue(value); }};
            PreRenderContext context{fixture.device(), *encoder, renderer.completedFenceValue(), std::move(wait)};
            PPR_TEST_ASSERT(not grid.prepareGpuParticles(context));
            grid.discardUnsubmittedParticles();
        }

        // B is a current publication, so that rejected attempt legitimately encoded
        // one pack (its commands never executed and its tokens were dropped). The
        // invariant under test is that the *hold* adds no pack and keeps A's accepted
        // tokens, so the encode baseline is taken after the rejection, and the
        // per-frame sequence is asserted explicitly.
        const auto encodes_after_rejection = grid.particlePackEncodesForTest();
        PPR_TEST_ASSERT(encodes_after_rejection == packed_encodes + 1u);
        PPR_TEST_ASSERT(grid.particlePackedEpochForTest() == packed_epoch);
        PPR_TEST_ASSERT(grid.particlePackedCountForTest() == 2u);

        // Revoke B so the next frame is a hold of A. The accepted metadata
        // still controls which composite classes draw the retained rows.
        live_b->store(view_b.m_device_epoch + 1u, std::memory_order_release);
        PPR_TEST_ASSERT(not view_b.current());
        PPR_TEST_ASSERT(not grid.applyGpuParticleView(view_b));
        PPR_TEST_ASSERT(grid.particlePresentationForTest() == EParticlePresentation::held);
        const auto dispatches_before_hold = grid.observations().m_dispatch_commands;
        PPR_TEST_ASSERT(not encode());
        PPR_TEST_ASSERT(grid.observations().m_dispatch_commands == dispatches_before_hold + 2u);
        PPR_TEST_ASSERT(grid.particlePresentationForTest() == EParticlePresentation::held);
        PPR_TEST_ASSERT(grid.particleSurfaceAdmitted());
        PPR_TEST_ASSERT(grid.particleSurfaceClassMask() == (1u << static_cast<u32>(EGridParticleDrawClass::opaque)));
        const rhi::IndirectDrawArguments held_args = readArgs();
        PPR_TEST_ASSERT(held_args.instanceCount == 2u);
        PPR_TEST_ASSERT(readIds(2u) == accepted_ids);
        PPR_TEST_ASSERT(grid.particlePackedEpochForTest() == packed_epoch);
        PPR_TEST_ASSERT(grid.particlePackEncodesForTest() == encodes_after_rejection);
        PPR_TEST_ASSERT(grid.particlePackedCountForTest() == 2u);

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL held_lane_admission ids=({},{}) args={} dispatches={} packs={}",
                accepted_ids[0u], accepted_ids[1u], held_args.instanceCount, grid.observations().m_dispatch_commands,
                grid.particlePackEncodesForTest()));
    };

    PPR_UNIT_TEST (opaque_terrain_ownership_occludes_solid_and_liquid_particles) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        // Palette slot n carries material id n, except slot 3, which deliberately
        // carries a different id to exercise the palette identity guard the
        // fragment applies before retiring a particle.
        std::array<GridTerrainVisual, 4u> palette{};
        palette[1u].m_material_id = 1u;
        palette[1u].m_color_rgba = 0xffff'ffffu;
        palette[1u].m_surface_flags = 0u;
        palette[2u].m_material_id = 2u;
        palette[2u].m_color_rgba = 0x4080'ffffu;
        palette[2u].m_surface_flags = kGridSurfaceOpticalBlend;
        palette[3u].m_material_id = 4u;
        palette[3u].m_color_rgba = 0xffff'ffffu;

        const auto word = [](const u32 material, const double temperature) {
            const auto packed = lighting::packCell(static_cast<u16>(material), temperature);
            PPR_TEST_ASSERT(packed.has_value());
            return *packed;
        };

        // Destination cells, one per case.
        //   0 opaque terrain-owned, carrying the particle's own material id;
        //   1 the same resolved material id, but a committed particle owns it;
        //   2 a particle-owned dig cell;
        //   3 an empty cell;
        //   4 optical (glass/water) terrain-owned;
        //   5 a material absent from the palette (identity mismatch).
        const std::array<u32, 6u> resolved{
            word(1u, 300.0), word(1u, 500.0), word(1u, 500.0), 0u, word(2u, 300.0), word(3u, 300.0)};
        const std::array<u32, 6u> best_row{0xffff'ffffu, 7u, 7u, 0xffff'ffffu, 0xffff'ffffu, 0xffff'ffffu};

        std::vector<float4> fields(6u * 8u);
        for (u32 index = 0u; index < resolved.size(); ++index) {
            fields[index * 8u + 0u] = float4{static_cast<float>(index), 0.0f, 0.0f, 0.0f};
        }

        auto &device = fixture.device();
        auto palette_buffer = makeBuffer(
            device, palette.size() * sizeof(GridTerrainVisual), sizeof(GridTerrainVisual), palette.data());
        auto resolved_buffer = makeBuffer(device, resolved.size() * sizeof(u32), sizeof(u32), resolved.data());
        auto best_row_buffer = makeBuffer(device, best_row.size() * sizeof(u32), sizeof(u32), best_row.data());
        auto fields_buffer = makeBuffer(device, fields.size() * sizeof(float4), sizeof(float4), fields.data());
        auto detail = makeBuffer(device, resolved.size() * sizeof(float4), sizeof(float4), nullptr, true);

        auto program = fixture.makeProgram(
            std::filesystem::current_path() / "shaders" / "tests" / "world_lighting_material_probe.slang",
            "probeTerrainOcclusion");
        rhi::ComPtr<rhi::IComputePipeline> pipeline{};
        rhi::ComputePipelineDesc pipeline_description{};
        pipeline_description.program = program.get();
        PPR_TEST_ASSERT(not make_error_code(device.createComputePipeline(pipeline_description, pipeline.writeRef())));
        rhi::ComPtr<rhi::IShaderObject> root{};
        PPR_TEST_ASSERT(not make_error_code(device.createRootShaderObject(program, root.writeRef())));

        struct alignas(16) ProbeFrame {
            u32 m_count{};
            u32 m_reserved[3]{};
        } frame{};
        frame.m_count = static_cast<u32>(resolved.size());
        rhi::ShaderCursor cursor{root.get()};
        rhi::ShaderCursor constants{};
        PPR_TEST_ASSERT(not make_error_code(cursor["g_material_probe"].getDereferenced(constants)));
        PPR_TEST_ASSERT(not make_error_code(constants.setData(&frame, sizeof(frame))));
        PPR_TEST_ASSERT(not make_error_code(cursor["g_probe_fields"].setBinding(rhi::Binding(fields_buffer))));
        PPR_TEST_ASSERT(not make_error_code(cursor["g_probe_detail"].setBinding(rhi::Binding(detail))));
        PPR_TEST_ASSERT(not make_error_code(cursor["g_resolved_cells"].setBinding(rhi::Binding(resolved_buffer))));
        PPR_TEST_ASSERT(not make_error_code(cursor["g_best_row"].setBinding(rhi::Binding(best_row_buffer))));
        PPR_TEST_ASSERT(not make_error_code(cursor["g_terrain_visuals"].setBinding(rhi::Binding(palette_buffer))));

        rhi::ComPtr<rhi::ICommandEncoder> encoder{};
        PPR_TEST_ASSERT(not make_error_code(fixture.m_queue->createCommandEncoder(encoder.writeRef())));
        encoder->setBufferState(detail, rhi::ResourceState::UnorderedAccess);
        {
            auto *const pass = encoder->beginComputePass();
            PPR_TEST_ASSERT(pass != nullptr);
            PPR_DEFER {
                pass->end();
            };
            pass->bindPipeline(pipeline, root);
            pass->dispatchCompute(1u, 1u, 1u);
        }
        encoder->setBufferState(detail, rhi::ResourceState::CopySource);
        fixture.submit(*encoder);

        std::vector<float4> result(6u);
        PPR_TEST_ASSERT(
            not make_error_code(device.readBuffer(detail, 0u, sizeof(float4) * result.size(), result.data())));
        const auto occludes = [](const float4 &record) { return record.x != 0.0f; };
        const auto material = [](const float4 &record) { return static_cast<u32>(record.y); };
        const auto particle_owned = [](const float4 &record) { return record.z != 0.0f; };

        for (u32 index = 0u; index < result.size(); ++index) {
            _.log(
                std::format(
                    "WORLD_LIGHTING_MATERIAL particle_occlusion cell={} material={} particle_owned={} occludes={}",
                    index, material(result[index]), particle_owned(result[index]), occludes(result[index])));
        }

        // Opaque terrain-owned cell, carrying the particle's own material id:
        // the committed ownership grid still hides the particle.
        PPR_TEST_ASSERT(material(result[0u]) == 1u);
        PPR_TEST_ASSERT(not particle_owned(result[0u]));
        PPR_TEST_ASSERT(occludes(result[0u]));

        // The same resolved material id with a committed particle winner is not
        // terrain-owned: ownership, not material identity, selects the cell.
        PPR_TEST_ASSERT(material(result[1u]) == 1u);
        PPR_TEST_ASSERT(particle_owned(result[1u]));
        PPR_TEST_ASSERT(not occludes(result[1u]));

        // Particle-owned dig cell: the particle draws.
        PPR_TEST_ASSERT(not occludes(result[2u]));

        // Empty cell: no material, no occlusion.
        PPR_TEST_ASSERT(material(result[3u]) == 0u);
        PPR_TEST_ASSERT(not occludes(result[3u]));

        // Optical (glass/water) terrain-owned: the particle keeps blending under.
        PPR_TEST_ASSERT(material(result[4u]) == 2u);
        PPR_TEST_ASSERT(not particle_owned(result[4u]));
        PPR_TEST_ASSERT(not occludes(result[4u]));

        // Palette identity mismatch: not an admitted terrain material.
        PPR_TEST_ASSERT(material(result[5u]) == 3u);
        PPR_TEST_ASSERT(not occludes(result[5u]));
    };

    PPR_UNIT_TEST (excavated_vacuum_survives_and_opaque_terrain_clips_the_particle) {
        Fixture fixture{};
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        Renderer renderer{};
        PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        PPR_DEFER {
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not grid.shutdown());
            PPR_TEST_ASSERT(not renderer.shutdown());
        };

        GridTerrainVisual particle_material{};
        particle_material.m_material_id = 1u;
        particle_material.m_color_rgba = 0xff8040ffu;
        particle_material.m_ior = 1.0f;
        particle_material.m_roughness = 0.4f;
        particle_material.m_opacity = 1.0f;
        particle_material.m_surface_flags = kGridSurfaceParticleSolid;
        // The solid description composites CH irradiance, the BRDF term and the
        // material's own authored emission. This world publishes an explicit zero
        // fine-CH field, so the authored emission is what makes the painted pixel
        // a deterministic non-clear colour.
        particle_material.m_emissive_rgb[0] = 1.0f;
        particle_material.m_emissive_rgb[1] = 0.5f;
        particle_material.m_emissive_rgb[2] = 0.2f;
        particle_material.m_emissive_strength = 4.0f;

        // The opaque slab front writes scene depth before the particle composite.
        GridTerrainVisual terrain{};
        terrain.m_material_id = 2u;
        terrain.m_color_rgba = 0x00ff00ffu;
        terrain.m_ior = 1.0f;
        terrain.m_opacity = 1.0f;

        constexpr float fov = 50.0f * std::numbers::pi_v<float> / 180.0f;
        const float distance = 4.0f / std::tan(fov * 0.5f);
        CameraModel model{};
        model.m_camera_mode = ECameraProjection::perspective;
        model.m_origin = float3{4.0f, 4.0f, -distance};
        model.m_fov = fov;
        model.m_z_near = distance * 0.5f;
        model.m_z_far = distance + 17.0f;
        Camera camera{ECameraProjection::perspective};
        camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, 64, 64}});
        const auto snapshot = camera.getSnapshot();

        rhi::TextureDesc target_description{};
        target_description.type = rhi::TextureType::Texture2D;
        target_description.size = {.width = 64u, .height = 64u, .depth = 1u};
        target_description.arrayLength = 1u;
        target_description.mipCount = 1u;
        target_description.format = rhi::Format::RGBA16Float;
        target_description.memoryType = rhi::MemoryType::DeviceLocal;
        target_description.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::CopySource));
        target_description.defaultState = rhi::ResourceState::RenderTarget;
        rhi::ComPtr<rhi::ITexture> target{};
        PPR_TEST_ASSERT(
            not make_error_code(fixture.device().createTexture(target_description, nullptr, target.writeRef())));

        rhi::TextureDesc depth_description{};
        depth_description.type = rhi::TextureType::Texture2D;
        depth_description.size = target_description.size;
        depth_description.format = rhi::Format::D32Float;
        depth_description.usage = rhi::TextureUsage::DepthStencil;
        depth_description.defaultState = rhi::ResourceState::DepthWrite;
        rhi::ComPtr<rhi::ITexture> depth{};
        PPR_TEST_ASSERT(
            not make_error_code(fixture.device().createTexture(depth_description, nullptr, depth.writeRef())));

        const auto color_view = defaultView(target);
        const auto depth_view = defaultView(depth);
        const rhi::RenderPassColorAttachment color_attachment{.view = color_view.get()};
        const rhi::RenderPassDepthStencilAttachment depth_attachment{.view = depth_view.get(), .depthClearValue = 1.0f};
        const rhi::RenderPassDesc pass{
            .colorAttachments = &color_attachment,
            .colorAttachmentCount = 1u,
            .depthStencilAttachment = &depth_attachment};

        const auto viewport = rhi::Viewport::fromSize(64.0f, 64.0f);
        const auto scissor = rhi::ScissorRect::fromSize(64u, 64u);

        constexpr u32 edge = WorldLightingPass::kWorldEdge;
        GridStagedFrame stage{};
        stage.m_world_edge = edge;
        stage.m_cell_size_m = 1.0f;
        stage.m_boundary_material_id = 2u;
        stage.m_terrain_visuals = {particle_material, terrain};
        PPR_TEST_ASSERT(not grid.applyStagedFrame(stage));

        // Surround the occupied probe with a full slab front; its sloping edges
        // must not cross the particle footprint. The other probe is in open air.
        Array<u32> static_words(WorldLightingPass::kCellCount, 0u);
        const auto terrain_cell = lighting::packCell(2u, 300.0);
        PPR_TEST_ASSERT(terrain_cell.has_value());
        for (u32 y = 3u; y <= 5u; ++y) {
            for (u32 x = 1u; x <= 3u; ++x) {
                static_words[std::size_t{y} * edge + x] = *terrain_cell;
            }
        }

        const auto slab = SlabTerrain::create(edge, static_words);
        PPR_TEST_ASSERT(slab.has_value());
        PPR_TEST_ASSERT(not grid.stageSlabInitial(edge, 1u, std::move(static_words), slab->initialBlocks()));

        const Array<u32> resolved(WorldLightingPass::kCellCount, 0u);
        auto resolved_buffer = makeBuffer(
            fixture.device(), resolved.size() * sizeof(u32), sizeof(u32), resolved.data());
        Array<lighting::PackedCH> fine_ch(lighting::kFineCHRecordCount, lighting::PackedCH{});
        PPR_TEST_ASSERT(not DisplayCHTest::set(grid, fixture.device(), std::move(resolved_buffer), fine_ch));

        const auto live = std::make_shared<std::atomic<u64>>(1u);
        u64 publication = 0u;
        const auto publish = [&](const std::optional<float2> position) {
            GridParticleGpuView view{};
            std::array<std::array<float, 18u>, 1u> hot{};
            std::array<std::array<float, 7u>, 1u> cold{};
            if (position) {
                // The packer subtracts the 3-cell origin before converting to metres.
                hot[0u][0u] = position->x + 3.0f;
                hot[0u][1u] = position->y + 3.0f;
                hot[0u][15u] = 1.0f;
                cold[0u][1u] = std::numbers::pi_v<float> * 0.04f;
            }

            Array<GridParticleMetadataRow> rows{};
            GridParticleMetadataRow row{};
            if (position) {
                const auto cell = lighting::packCell(1u, 300.0);
                PPR_TEST_ASSERT(cell.has_value());
                row.m_id_low = 1u;
                row.m_source_row = 0u;
                row.m_material_temperature = *cell;
                row.m_radius = 0.5f;
                rows.push_back(row);
            }

            const std::span<const GridParticleMetadataRow> published{
                position ? rows.data() : nullptr, position ? rows.size() : 0u};
            const auto metadata = prepareGridParticleMetadata(
                fixture.device(), published, position ? 1u : 0u, 1.0, ++publication);
            PPR_TEST_ASSERT(metadata.has_value());
            view.m_numerical = makeBuffer(fixture.device(), sizeof(hot), kGridParticleNumericalStride, hot.data());
            view.m_readonly = makeBuffer(fixture.device(), sizeof(cold), kGridParticleReadonlyStride, cold.data());
            view.m_metadata = *metadata;
            view.m_live_epoch = live;
            view.m_world = grid.activeWorldIdentity();
            view.m_layout = kGridParticleNumericalLayout;
            view.m_stride = kGridParticleNumericalStride;
            view.m_readonly_stride = kGridParticleReadonlyStride;
            view.m_origin = 3.0;
            view.m_device_epoch = publication;
            view.m_publication = publication;
            view.m_terrain_revision = 1u;
            view.m_joint_tick = publication;
            live->store(publication, std::memory_order_release);
            PPR_TEST_ASSERT(not grid.applyGpuParticleView(view));
        };

        const auto capture = [&]() {
            PPR_TEST_ASSERT(not grid.update(TimeSpan{}, snapshot));
            PPR_TEST_ASSERT(not renderer.retireCompletedFrames());

            const auto prepare = [&](const PreRenderContext &context) -> std::error_code {
                PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.prepareSlabUploads(context));
                PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.prepareGpuVisibility(context));
                PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.prepareGpuParticles(context));
                return grid.prepareParticleSurface(context, snapshot, viewport, scissor);
            };

            const auto draw = [&](const DrawContext &context) -> std::error_code {
                PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.renderGpuIndirect(context));
                return grid.renderSolidLiquidParticles(context);
            };

            DrawSubmission submission{"grid vacuum clip", DrawCallback{draw}};
            submission.m_viewport = viewport;
            submission.m_scissor = scissor;
            PPR_TEST_ASSERT(not renderer.render(
                string_literal{std::in_place, "grid vacuum clip"}, pass, {submission}, PreRenderCallback{prepare}));
            grid.notifyFrameSubmitted(renderer.lastSubmittedFenceValue());
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            return readTexture(fixture.device(), *target);
        };

        publish(std::nullopt);
        const TextureReadback baseline = capture();
        publish(float2{5.5f, 4.5f});
        const TextureReadback vacuum = capture();
        publish(float2{2.5f, 4.5f});
        const TextureReadback occupied = capture();

        const auto pixel = [](const TextureReadback &image, const u32 x, const u32 y) {
            return reinterpret_cast<const u16 *>(image.m_bytes.data() + y * image.m_row_pitch + x * 8u);
        };
        const auto different_pixels = [&](const TextureReadback &left, const TextureReadback &right) {
            u32 count = 0u;
            for (u32 y = 0u; y < 64u; ++y) {
                for (u32 x = 0u; x < 64u; ++x) {
                    const auto *const a = pixel(left, x, y);
                    const auto *const b = pixel(right, x, y);
                    if (a[0u] != b[0u] or a[1u] != b[1u] or a[2u] != b[2u] or a[3u] != b[3u]) {
                        ++count;
                    }
                }
            }
            return count;
        };

        const u32 vacuum_changed = different_pixels(vacuum, baseline);
        const u32 occupied_changed = different_pixels(occupied, baseline);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_terrain_clip vacuum_pixels={} occupied_pixels={} draws={}",
                vacuum_changed, occupied_changed, grid.observations().m_draw_commands));
        // A particle in an excavated vacuum cell survives the terrain draw.
        PPR_TEST_ASSERT(vacuum_changed > 0u);
        // A particle under an opaque terrain cell is clipped, and terrain wins.
        PPR_TEST_ASSERT(occupied_changed == 0u);
    };

    // ------------------------------------------------------------------
    // optional flow cue: direction and magnitude mapping
    // ------------------------------------------------------------------
    // Mirrors grid_tiles.slang `particleVertex`/`particleFlowLocal`; the bounded
    // constants are the CPU twin's kGridParticleStretchCap/kGridParticleMotionReference
    // (App.Renderer.GridPass.cppm) and the shader's kParticleStretchCap/
    // kParticleMotionReference (grid_particle_native.slang). This mirror exists so
    // the mapping, the anisotropic metric and the support bound are asserted
    // without a screenshot. The row's own motion sanitising (finite components,
    // each clamped to +-64 cells/step) is asserted on the packed GPU row by
    // presentation_motion_half_round_trips_and_clamps and the projection entry,
    // and is not repeated here.

    struct FlowPoint {
        double x{};
        double y{};
    };

    // k = 1 + (cap - 1) * saturate(|motion| / reference), in native cells per
    // solver step. Exactly 1 at rest and exactly the cap at and beyond the
    // reference magnitude; the magnitude is illustrative, never a physical speed.
    [[nodiscard]] constexpr float gridParticleFlowStretch(const float motion_length) noexcept {
        const float ratio = motion_length / kGridParticleMotionReference;
        const float saturated = ratio < 0.0f ? 0.0f : (ratio > 1.0f ? 1.0f : ratio);
        return 1.0f + (kGridParticleStretchCap - 1.0f) * saturated;
    }

    [[nodiscard]] double gridParticleLength(const FlowPoint point) noexcept {
        return std::sqrt(point.x * point.x + point.y * point.y);
    }

    // ------------------------------------------------------------------
    // per-cell winner-motion sampler mirror (Task 4 continuity fix)
    // ------------------------------------------------------------------
    // Mirrors grid_tiles.slang particleCellMotion/particleFlowMotion. A field
    // answers one lattice value and whether that cell has a committed winner; the
    // sample is the four dual-lattice bilinear weights renormalised over the taps
    // that have a winner above W = 1/4, and the continuous blend toward the row's
    // own motion below it. Out-of-range is empty, so a synthetic field must bound
    // itself the way the shader's kResolvedEdge guard does.
    template<typename Field>
    [[nodiscard]] FlowPoint gridParticleFlowMotion(
        const Field &field, const FlowPoint cell_position, const FlowPoint row_motion) noexcept {
        const FlowPoint p{cell_position.x - 0.5, cell_position.y - 0.5};
        const int base_x = static_cast<int>(std::floor(p.x));
        const int base_y = static_cast<int>(std::floor(p.y));
        const double fraction_x = p.x - double(base_x);
        const double fraction_y = p.y - double(base_y);
        const std::array<FlowPoint, 4u> taps{{{0.0, 0.0}, {1.0, 0.0}, {0.0, 1.0}, {1.0, 1.0}}};
        const std::array<double, 4u> weights{
            (1.0 - fraction_x) * (1.0 - fraction_y), fraction_x * (1.0 - fraction_y), (1.0 - fraction_x) * fraction_y,
            fraction_x * fraction_y};

        FlowPoint sum{};
        double weight = 0.0;
        for (u32 tap = 0u; tap < taps.size(); ++tap) {
            FlowPoint value{};
            if (not field(base_x + static_cast<int>(taps[tap].x), base_y + static_cast<int>(taps[tap].y), value))
                continue;

            sum.x += weights[tap] * value.x;
            sum.y += weights[tap] * value.y;
            weight += weights[tap];
        }

        // Continuous extension below W = 1/4, exactly as the shader ships it: the
        // two branches agree at W = 1/4 (4S) and the sample is the row's own
        // motion at W = 0 for every approach.
        if (weight < 0.25)
            return {
                4.0 * sum.x + (1.0 - 4.0 * weight) * row_motion.x, 4.0 * sum.y + (1.0 - 4.0 * weight) * row_motion.y};

        return {sum.x / weight, sum.y / weight};
    }

    // The negative control the continuity probes are measured against: the same
    // dual-lattice window, but a box filter - the window's base cell is held for the
    // whole sub-cell window instead of being interpolated. It is piecewise constant
    // with a step at every window edge, cell_position = k + 0.5, which is the cell
    // centre the field is published at and therefore where the old per-cell cue
    // stepped. The probes assert that it violates their bounds while the shipped
    // sampler satisfies them, so a bound both pass would be no evidence about the
    // interpolation. Absence keeps the bilinear sampler's own fallback: the entry's
    // row motion.
    template<typename Field>
    [[nodiscard]] FlowPoint gridParticleFlowMotionBox(
        const Field &field, const FlowPoint cell_position, const FlowPoint row_motion) noexcept {
        const FlowPoint p{cell_position.x - 0.5, cell_position.y - 0.5};
        FlowPoint value{};
        if (field(static_cast<int>(std::floor(p.x)), static_cast<int>(std::floor(p.y)), value))
            return value;

        return row_motion;
    }

    // Worst stretch and direction step of one sampler over a sweep of neighbouring
    // sample pairs. Both continuity sweeps and their box control use it, so the
    // bound is applied to the sampler under test rather than to one hard-coded
    // interpolation.
    struct ContinuityProbe {
        double m_stretch{};
        double m_angle{};
    };

    // The cue's two outputs from one sampled motion: the elongation from the
    // sampled magnitude and the unit flow direction in the (world = quad) frame.
    [[nodiscard]] float gridParticleSampleStretch(const FlowPoint motion) noexcept {
        return gridParticleFlowStretch(static_cast<float>(gridParticleLength(motion)));
    }

    [[nodiscard]] double gridParticleFlowAngle(const FlowPoint motion) noexcept {
        return std::atan2(motion.y, motion.x);
    }

    // Smallest rotation between two directions, in radians.
    [[nodiscard]] double gridParticleAngleDifference(const double left, const double right) noexcept {
        double difference = std::fmod(left - right + kPi, 2.0 * kPi);
        if (difference < 0.0)
            difference += 2.0 * kPi;

        return std::abs(difference - kPi);
    }

    // ------------------------------------------------------------------
    // tangent-aligned contour mirror (Task 11 increment 1)
    // ------------------------------------------------------------------
    // Mirrors grid_tiles.slang particleSurfaceTangent/particleTangentFalloff and
    // the fixed constants in grid_particle_native.slang (CPU twin above). The
    // tangent frame here is the world-plane frame, which is the quad frame for the
    // top-down fixture; the shader projects the same gradient with right/up. The
    // sampled field is the committed per-cell Q16 fill, so a field function here
    // returns cell volume (1.0 = one full cell) and a boundary ramps through the
    // 0.25 quanta instead of switching one bit.

    // Mirror of the energy gate in grid_particle_native.slang: the cue's strength
    // is smoothstep(low, high, |grad|) in the unnormalised Sobel units, so a
    // genuine surface keeps full bias and the ambiguous fields fade to the round
    // contour.
    [[nodiscard]] constexpr double gridParticleTangentStrength(const double gradient_magnitude) noexcept {
        const double low = double(kGridParticleTangentConfidenceLow);
        const double high = double(kGridParticleTangentConfidenceHigh);
        const double t = std::clamp((gradient_magnitude - low) / (high - low), 0.0, 1.0);
        return t * t * (3.0 - 2.0 * t);
    }

    // Separable 3x3 Sobel of the bilinearly reconstructed field: the exact weight
    // sequence grid_tiles.slang particleSurfaceTangent ships (the Sobel difference
    // on one axis and the 1-2-1 smoothing on the other, over one 4x4 cell window).
    // Returns false when the field is flat around the centre: the dense interior,
    // the empty exterior and an isolated particle then have no surface direction.
    // `gradient_magnitude`, when requested, reports the pre-normalisation length;
    // `strength` reports the energy gate on it.
    template<typename Field>
    [[nodiscard]] bool gridParticleSurfaceTangent(
        const Field &field, const FlowPoint centre, FlowPoint &tangent, double *const gradient_magnitude = nullptr,
        double *const strength = nullptr) noexcept {
        const FlowPoint p{centre.x - 0.5, centre.y - 0.5};
        const int base_x = static_cast<int>(std::floor(p.x));
        const int base_y = static_cast<int>(std::floor(p.y));
        const double bx0 = 1.0 - (p.x - double(base_x));
        const double bx1 = p.x - double(base_x);
        const double by0 = 1.0 - (p.y - double(base_y));
        const double by1 = p.y - double(base_y);
        const std::array<double, 4u> difference_x{-bx0, -bx1, bx0, bx1};
        const std::array<double, 4u> smooth_x{bx0, 2.0 * bx0 + bx1, bx0 + 2.0 * bx1, bx1};
        const std::array<double, 4u> difference_y{-by0, -by1, by0, by1};
        const std::array<double, 4u> smooth_y{by0, 2.0 * by0 + by1, by0 + 2.0 * by1, by1};

        double gradient_x = 0.0;
        double gradient_y = 0.0;
        for (u32 row = 0u; row < 4u; ++row) {
            double window_difference = 0.0;
            double window_smooth = 0.0;
            for (u32 column = 0u; column < 4u; ++column) {
                const double value = field(base_x - 1 + static_cast<int>(column), base_y - 1 + static_cast<int>(row));
                window_difference += value * difference_x[column];
                window_smooth += value * smooth_x[column];
            }

            gradient_x += smooth_y[row] * window_difference;
            gradient_y += difference_y[row] * window_smooth;
        }

        const double squared = gradient_x * gradient_x + gradient_y * gradient_y;
        const double epsilon = double(kGridParticleTangentGradientEpsilon);
        const double magnitude = std::sqrt(squared);
        if (gradient_magnitude != nullptr)
            *gradient_magnitude = magnitude;
        if (strength != nullptr)
            *strength = gridParticleTangentStrength(magnitude);

        if (squared <= epsilon * epsilon)
            return false;

        const double inverse = 1.0 / magnitude;
        const FlowPoint normal{-gradient_x * inverse, -gradient_y * inverse};
        tangent = {-normal.y, normal.x};
        return true;
    }

    // ------------------------------------------------------------------
    // screen-space particle density kernel and composite mirror
    // ------------------------------------------------------------------
    // Independent restatement of grid_particle_density.slang (plan sections
    // 10.2, 10.3 and 10.9). It carries its own literals instead of the shader's
    // names, so a drifted shader constant fails the probes below rather than
    // matching itself. D = sum w is a reconstructed reference-area concentration
    // per unit world area sampled in screen space: under a uniform rest
    // distribution its spatial mean is one. It is not particles per pixel, not
    // the liquid solver variable J, not the mass density of mixed substances and
    // not an optical thickness along a 3D ray.

    // Revision 5 calibration: one shared surface radius for both phases, the
    // retained threshold, and the neutral rest-lattice closure numbers.
    inline constexpr double kDensityDirectSupportScale = 2.0;
    inline constexpr double kDensitySurfaceRadiusScale = 1.5259485586443693;
    inline constexpr double kDensityPlateau = 2.0 / 3.0;
    inline constexpr double kDensityBandFraction = 1.0 / 3.0;
    // The profile integrates to 0.7*pi over the unit q-disk; A_2 = 1/(0.7 pi) =
    // 10/(7 pi) is what makes A_2*0.7 pi = 1. The amplitude of
    // w = V*A_2*sqrt(det M)/R^2*s is V/R^2 = pi/c^2 times A_2, i.e. pi*A_2/c^2 =
    // (10/7)/c^2. The profile's 0.7 is already inside A_2 and must not appear as a
    // factor of the amplitude (that underweights every splat by pi/0.7 = 4.488).
    inline constexpr double kDensityProfileIntegral = 0.7;
    inline constexpr double kDensitySecondMoment = 10.0 / (7.0 * kPi);
    inline constexpr double kDensityAmplitude = kPi *
                                                kDensitySecondMoment /
                                                (kDensitySurfaceRadiusScale * kDensitySurfaceRadiusScale);
    inline constexpr double kDensityAmplitudeSolid = 0.4836220099489416;
    inline constexpr double kDensitySolidHalfExtentQ = (kDensityDirectSupportScale / 1.3106) /
                                                       kDensitySurfaceRadiusScale;
    inline constexpr double kDensitySolidCornerQ = 0.25 * kDensitySolidHalfExtentQ;

    inline constexpr double kDensityStretchCap = 1.5;
    inline constexpr double kDensityBiasCap = 0.3999;
    inline constexpr double kDensityThreshold = 5.0 / 28.0;
    inline constexpr double kDensityEpsilon = 1.0e-6;
    inline constexpr double kDensitySupportClosure = 1.0e-6;
    inline constexpr double kDensityCoverageFloor = 1.0 / 255.0;
    inline constexpr double kDensityQuadratureOffset = 0.25;
    inline constexpr double kDensityCullRadiusScale = 3.0625;
    inline constexpr double kDensityDepthCeiling = 0.9999999403953552;

    // The anisotropic metric decoded from the existing 4-byte orientation word:
    // b = 0.3999 * bias8/255, k = 1 + 0.5 * stretch8/255, eta = (1-b/2)/(1+b/2)
    // and det(A) = k * eta. eta <= 1 and k <= 1.5 keep every oriented support
    // inside max(k, eta) * R_surface = 2.288923 r, under the retained 3.0625 r
    // cull (which still covers the direct solid's 3.000 r silhouette).
    struct DensityKernel {
        Double2 m_axis{1.0, 0.0};
        double m_stretch{1.0};
        double m_ratio{1.0};
    };

    [[nodiscard]] constexpr DensityKernel densityKernel(
        const Double2 axis, const double bias_fraction, const double stretch_fraction) noexcept {
        const double bias = kDensityBiasCap * std::clamp(bias_fraction, 0.0, 1.0);
        const double stretch = std::clamp(stretch_fraction, 0.0, 1.0);
        return {axis, 1.0 + (kDensityStretchCap - 1.0) * stretch, (1.0 - 0.5 * bias) / (1.0 + 0.5 * bias)};
    }

    // s(t) = t^2 (3 - 2t), the shared C1 ramp.
    [[nodiscard]] constexpr double densityRamp(const double t) noexcept {
        return t * t * (3.0 - 2.0 * t);
    }

    // rho = |inverse(A) (x - p) / R| for an offset already divided by R.
    [[nodiscard]] double densityRho(const Double2 offset, const DensityKernel kernel) noexcept {
        const double along = (offset.x * kernel.m_axis.x + offset.y * kernel.m_axis.y) / kernel.m_stretch;
        const double across = (-offset.x * kernel.m_axis.y + offset.y * kernel.m_axis.x) / kernel.m_ratio;
        return std::sqrt(along * along + across * across);
    }

    // Symmetric square root of the inverse conic in normalized coordinates.
    [[nodiscard]] std::array<double, 3u> densityShapeRoot(const double a, const double b, const double c) noexcept {
        const double sdet = std::sqrt(a * c - b * b);
        const double scale = std::sqrt(a + c + 2.0 * sdet);
        return {(a + sdet) / scale, b / scale, (c + sdet) / scale};
    }

    [[nodiscard]] double densitySolidRho(const Double2 q) noexcept {
        constexpr double inner = kDensitySolidHalfExtentQ - kDensitySolidCornerQ;
        const double x = std::abs(q.x) - inner;
        const double y = std::abs(q.y) - inner;
        const double outside = std::hypot((std::max) (x, 0.0), (std::max) (y, 0.0));
        return 1.0 + outside + (std::min) ((std::max) (x, y), 0.0) - kDensitySolidCornerQ;
    }

    // w(x) at one world-plane offset in support-radius units. Exactly 0 at and
    // beyond the support: the explicit closure covers an anisotropic transform
    // that arrives a few ulps inside R, the same role the orientation cue's join
    // closure plays for the direct silhouette.
    [[nodiscard]] double densityWeight(const Double2 offset, const DensityKernel kernel) noexcept {
        const double rho = densityRho(offset, kernel);
        if (not (rho < 1.0 - kDensitySupportClosure))
            return 0.0;

        const double t = std::clamp((1.0 - rho) / kDensityBandFraction, 0.0, 1.0);
        return densityRamp(t) * kDensityAmplitude / (kernel.m_stretch * kernel.m_ratio);
    }

    // The same weight for a world-plane offset and particle radius in native cells.
    [[nodiscard]] double densityWeightCells(
        const Double2 offset_cells, const double radius_cells, const DensityKernel kernel) noexcept {
        const double support = kDensitySurfaceRadiusScale * radius_cells;
        return densityWeight({offset_cells.x / support, offset_cells.y / support}, kernel);
    }

    // The four fixed 2x2 quadrature positions of one density pixel.
    [[nodiscard]] constexpr Double2 densityQuadratureOffset(const u32 index) noexcept {
        return {
            (index & 1u) == 0u ? -kDensityQuadratureOffset : kDensityQuadratureOffset,
            (index & 2u) == 0u ? -kDensityQuadratureOffset : kDensityQuadratureOffset};
    }

    // B = [D > theta]: binary body occupancy at one scene sample, restated from
    // grid_particle_density.slang particleDensityOccupancy. There is no per-sample
    // ramp, so a sample is occupied or it is not; a resolved pixel's alpha is the
    // fraction of its covered samples times the material's own opacity, and the
    // contour's spatial smoothness belongs to the reconstruction that consumes the
    // individual samples.
    [[nodiscard]] double densityOccupancy(const double density) noexcept {
        return density > kDensityThreshold ? 1.0 : 0.0;
    }

    // One stored surface texel: the winning label plus the Q/G sums it owns. The
    // CPU mirror keeps the shader's exact channel meanings: Q = (sum w * base.rgb,
    // sum w) and G = (sum w * normal.xyz, sum w * alpha).
    struct SurfaceTexel {
        u32 m_label{};
        Double3 m_base{};
        double m_density{};
        Double3 m_normal{};
        double m_alpha{};
        // The palette class of the label this texel stored (opaque = false).
        bool m_optical{};
    };

    // One stored texel built from this texel's own accepted contributions:
    // Q = (sum w * base, sum w) and G = (sum w * normal, sum w * alpha), exactly
    // the channel meanings the accumulation writes.
    [[nodiscard]] SurfaceTexel surfaceTexel(
        const u32 label, const double weight, const Double3 base, const Double3 normal, const double alpha,
        const bool optical) noexcept {
        return {
            label, Double3{base.x * weight, base.y * weight, base.z * weight}, weight,
            Double3{normal.x * weight, normal.y * weight, normal.z * weight}, alpha * weight, optical};
    }

    struct SurfaceReconstruction {
        bool m_valid{};
        u32 m_material{};
        double m_density{};
        Double3 m_base{};
        Double3 m_normal{};
        double m_alpha{};
        double m_derivative_x{};
        double m_derivative_y{};
    };

    // Independent restatement of grid_tiles.slang particleSurfaceReconstruct:
    // integer four-tap categorical gather with the analytic quotient derivative.
    // The label is never filtered, an empty tap keeps its weight as air, a foreign
    // nonempty tap keeps no weight and contributes no value, and the returned
    // material is always the nearest own label (never a mixture). The composite
    // class must be the winning label's own class.
    [[nodiscard]] SurfaceReconstruction densityReconstruct(
        const std::array<SurfaceTexel, 4u> &taps, const SurfaceTexel &nearest, const double fx, const double fy,
        const bool composite_optical) noexcept {
        SurfaceReconstruction result{};
        if (nearest.m_label == 0u)
            return result;
        if (nearest.m_optical != composite_optical)
            return result;

        const std::array<double, 4u> beta{(1.0 - fx) * (1.0 - fy), fx * (1.0 - fy), (1.0 - fx) * fy, fx * fy};
        const std::array<double, 4u> beta_x{-(1.0 - fy), 1.0 - fy, -fy, fy};
        const std::array<double, 4u> beta_y{-(1.0 - fx), -fx, 1.0 - fx, fx};

        double air = 0.0;
        double air_x = 0.0;
        double air_y = 0.0;
        double density = 0.0;
        double density_x = 0.0;
        double density_y = 0.0;
        Double3 base{};
        Double3 normal{};
        double alpha = 0.0;
        for (u32 tap = 0u; tap < 4u; ++tap) {
            const SurfaceTexel &texel = taps[tap];
            const bool matching = texel.m_label == nearest.m_label;
            const bool empty = texel.m_label == 0u;
            const double keep = matching or empty ? 1.0 : 0.0;
            air += beta[tap] * keep;
            air_x += beta_x[tap] * keep;
            air_y += beta_y[tap] * keep;
            if (not matching)
                continue;

            density += beta[tap] * texel.m_density;
            density_x += beta_x[tap] * texel.m_density;
            density_y += beta_y[tap] * texel.m_density;
            base.x += texel.m_base.x * beta[tap];
            base.y += texel.m_base.y * beta[tap];
            base.z += texel.m_base.z * beta[tap];
            normal.x += texel.m_normal.x * beta[tap];
            normal.y += texel.m_normal.y * beta[tap];
            normal.z += texel.m_normal.z * beta[tap];
            alpha += beta[tap] * texel.m_alpha;
        }

        if (not (air > 0.0) or not (density > 0.0))
            return result;

        // F = U/Z, then the attribute means divide by the same density channel.
        result.m_valid = true;
        result.m_material = nearest.m_label;
        result.m_density = density / air;
        result.m_base = Double3{base.x / density, base.y / density, base.z / density};
        const Double3 normal_vector{normal.x / density, normal.y / density, normal.z / density};
        const double length_squared = normal_vector.x * normal_vector.x +
                                      normal_vector.y * normal_vector.y +
                                      normal_vector.z * normal_vector.z;
        result.m_normal = length_squared > 1.0e-12 and normal_vector.z > 0.0
            ? Double3{normal_vector.x / std::sqrt(length_squared), normal_vector.y / std::sqrt(length_squared),
                  normal_vector.z / std::sqrt(length_squared)}
            : Double3{0.0, 0.0, 1.0};
        result.m_alpha = alpha / density;
        result.m_derivative_x = (density_x * air - density * air_x) / (air * air);
        result.m_derivative_y = (density_y * air - density * air_y) / (air * air);
        return result;
    }

    // Independent restatement of the composite tail: form the straight response
    // colour H and alpha from the reconstructed attributes, then premultiply once
    // and scale by the geometric coverage. The response itself is the shipped
    // material helper; this mirror only proves the coverage/premultiplication
    // algebra and the divide guard.
    struct SurfaceComposite {
        bool m_visible{};
        Double3 m_premultiplied{};
        double m_alpha{};
    };

    [[nodiscard]] SurfaceComposite densityComposite(
        const SurfaceReconstruction &reconstruction, const Double3 straight_color, const double coverage,
        const bool optical) noexcept {
        if (not reconstruction.m_valid or not (reconstruction.m_density > kDensityEpsilon))
            return {};
        if (not (coverage > kDensityCoverageFloor))
            return {};

        const double alpha = optical ? std::clamp(reconstruction.m_alpha, 0.0, 1.0) : 1.0;
        const double scale = coverage * alpha;
        return {
            true, Double3{straight_color.x * scale, straight_color.y * scale, straight_color.z * scale},
            coverage * alpha};
    }

    // Midpoint integral of one kernel over the plane in native cells. The square
    // extends 10% past the oriented support, so the truncation is exact.
    [[nodiscard]] double densityIntegral(
        const DensityKernel kernel, const double radius_cells, const u32 steps) noexcept {
        const double support = kDensitySurfaceRadiusScale * radius_cells;
        const double reach = 1.1 * (std::max) ((std::max) (kernel.m_stretch, kernel.m_ratio), 1.0) * support;
        const int count = static_cast<int>(steps);
        const double extent = 2.0 * reach;
        const double step = extent / double(count);
        double total = 0.0;
        for (int row = 0; row < count; ++row) {
            const double y = -0.5 * extent + (double(row) + 0.5) * step;
            for (int column = 0; column < count; ++column) {
                const double x = -0.5 * extent + (double(column) + 0.5) * step;
                total += densityWeight({x / support, y / support}, kernel);
            }
        }

        return total * step * step;
    }

    // The accumulation one density-pixel grid actually performs: average the four
    // quadrature offsets per pixel, then multiply by the pixel area. It approaches
    // the reference area only as the pixel shrinks, which is why its tolerance is
    // reported separately from the continuous integral.
    [[nodiscard]] double densityQuadratureIntegral(
        const DensityKernel kernel, const double radius_cells, const double pixel) noexcept {
        const double support = kDensitySurfaceRadiusScale * radius_cells;
        const double reach = 1.1 * (std::max) ((std::max) (kernel.m_stretch, kernel.m_ratio), 1.0) * support;
        const int count = static_cast<int>(std::ceil(2.0 * reach / pixel));
        const double half = 0.5 * double(count) * pixel;
        double total = 0.0;
        for (int row = 0; row < count; ++row) {
            const double y = -half + (double(row) + 0.5) * pixel;
            for (int column = 0; column < count; ++column) {
                const double x = -half + (double(column) + 0.5) * pixel;
                double quadrature = 0.0;
                for (u32 corner = 0u; corner < 4u; ++corner) {
                    const Double2 offset = densityQuadratureOffset(corner);
                    quadrature += densityWeight(
                        {(x + offset.x * pixel) / support, (y + offset.y * pixel) / support}, kernel);
                }

                total += 0.25 * quadrature * pixel * pixel;
            }
        }

        return total;
    }

    // Exact discrete expectation of the accumulated field for ONE isolated
    // particle: the operator grid_tiles.slang actually runs, evaluated in double.
    //
    //   * the splat quad is the screen-aligned square of half-extent
    //     R*conic_support + pad with pad = one density pixel, so the square always
    //     encloses the support circle (R*conic_support is its major semiaxis);
    //     only texels whose CENTRE lies inside that square rasterise;
    //   * a texel receives the label iff at least one quadrature point has
    //     rho < 1, which is exactly the condition for a nonzero averaged weight,
    //     so the label pass can never remove a positive contribution;
    //   * the stored density is (1/4)*sum_j w(centre + offset_j) with offsets
    //     (+/-1/4, +/-1/4) pixel, and the plane integral sums that over texels
    //     times the pixel area.
    //
    // Unlike the particle-centred grid in densityQuadratureIntegral this carries the
    // raster phase and the quad clip. The per-texel oracle additionally models the
    // rasteriser's sub-pixel vertex snapping (see RasterisedQuad); the INTEGRAL keeps
    // the ideal geometry because that snapping is a uniform radial scale of ~1e-4 per
    // quad, which changes the summed area by ~2e-4 relative -- an order below the
    // 1e-3/2e-3 integral bounds -- and averaging it into every texel would make the
    // integral oracle depend on the rasteriser grid rather than on the kernel.
    [[nodiscard]] double densityFieldIntegral(
        const DensityKernel kernel, const double radius_cells, const double pixel, const u32 raster,
        const double particle_raster_x, const double particle_raster_y, const double conic_support) noexcept {
        const double support = kDensitySurfaceRadiusScale * radius_cells;
        const double half_extent = support * conic_support + pixel;
        double total = 0.0;
        for (u32 y = 0u; y < raster; ++y) {
            const double cy = (double(y) + 0.5 - particle_raster_y) * pixel;
            if (std::abs(cy) > half_extent)
                continue;
            for (u32 x = 0u; x < raster; ++x) {
                const double cx = (double(x) + 0.5 - particle_raster_x) * pixel;
                if (std::abs(cx) > half_extent)
                    continue;
                double quadrature = 0.0;
                for (u32 corner = 0u; corner < 4u; ++corner) {
                    const Double2 offset = densityQuadratureOffset(corner);
                    quadrature += densityWeight(
                        {(cx + offset.x * pixel) / support, (cy + offset.y * pixel) / support}, kernel);
                }

                total += 0.25 * quadrature * pixel * pixel;
            }
        }

        return total;
    }

    // D at a world-plane point of the nominal rest lattice: reference volume
    // 0.25 cell, spacing 0.5 cell, neutral cues, summed over the neighbours that
    // reach the point.
    [[nodiscard]] double densityLatticeSample(const Double2 point) noexcept {
        constexpr double volume = 0.25;
        constexpr double spacing = 0.5;
        const double radius = std::sqrt(volume / kPi);
        const DensityKernel kernel = densityKernel({1.0, 0.0}, 0.0, 0.0);
        double density = 0.0;
        for (int y = -3; y <= 3; ++y) {
            for (int x = -3; x <= 3; ++x) {
                density += densityWeightCells(
                    {point.x - double(x) * spacing, point.y - double(y) * spacing}, radius, kernel);
            }
        }

        return density;
    }

    // Neutral-liquid point coverage, CPU side only. This is NOT a general
    // renderer oracle and claims no agreement with the GPU: it answers one
    // narrow question for undeformed liquid rows — does the raw neutral-
    // kernel density at the point exceed theta with a contributing labelled
    // row present? It ignores the stored conics (orientation/stretch), the
    // solid kernel, the two separable Gaussian filter passes, label-winner
    // and draw-class selection, raster quadrature, and terrain occlusion.
    // The sum reuses densityWeightCells with the neutral cue, exactly as
    // densityLatticeSample, over the frozen rows themselves; point, row
    // positions, radii and rest_pitch share one world unit, and a row
    // without a positive finite radius takes the square-lattice radius
    // rest_pitch/sqrt(pi) (reference volume rest_pitch^2). It must not be
    // trusted within the filters' reach of the theta boundary (see the
    // marginal point in the lab-coverage test); Task 3's GPU readback is
    // the ground truth there.
    [[nodiscard]] bool neutralLiquidPointCoverageForTest(
        const std::span<const ParticleGpu> rows, const Double2 point, const double rest_pitch) noexcept {
        if (not (rest_pitch > 0.0) or not std::isfinite(rest_pitch)) {
            return false;
        }

        const DensityKernel kernel = densityKernel({1.0, 0.0}, 0.0, 0.0);
        const double fallback_radius = rest_pitch / std::sqrt(kPi);
        double density = 0.0;
        bool contributing = false;

        for (const ParticleGpu &row: rows) {
            const double radius = row.m_radius_m > 0.0f and std::isfinite(row.m_radius_m)
                                      ? static_cast<double>(row.m_radius_m)
                                      : fallback_radius;
            const double weight = densityWeightCells(
                {point.x - static_cast<double>(row.m_position[0]), point.y - static_cast<double>(row.m_position[1])},
                radius, kernel);

            density += weight;
            contributing = contributing or (weight > 0.0 and (row.m_material_flags_temperature & 0xfffu) != 0u);
        }

        return contributing and density > kDensityThreshold;
    }

    // ------------------------------------------------------------------
    // the documented world-space smoothing operator, evaluated on the CPU
    // ------------------------------------------------------------------
    // grid_tiles.slang's two smoothing entries are a separable label-masked
    // Gaussian: sigma = 0.15 world cell truncated at +/-3 sigma, the per-axis tap
    // count taken from the frame's own raster samples-per-cell, air keeping its
    // weight in the denominator and a foreign nonempty label leaving it. These
    // helpers restate that operator exactly, so a probe compares the GPU's two
    // shared-memory passes against the specification instead of a golden image.
    inline constexpr double kSurfaceFilterSigma = 0.15;

    [[nodiscard]] std::vector<double> surfaceFilterWeights(const double samples_per_cell, const u32 halo) {
        std::vector<double> weights(2u * halo + 1u, 0.0);
        for (u32 tap = 0u; tap < weights.size(); ++tap) {
            // The exponential is evaluated in WORLD CELLS, exactly as the shader:
            // a raster offset divided by samples per cell, then by sigma.
            const double cells = (double(tap) - double(halo)) / samples_per_cell;
            const double ratio = cells / kSurfaceFilterSigma;
            weights[tap] = std::exp(-0.5 * ratio * ratio);
        }

        return weights;
    }

    // One axis of the pair. Offsets outside the field are air, never a replicated
    // edge texel. The centre keeps its own label; an empty centre adopts the
    // nearest nonzero tap label (ties: smaller label, then the smaller signed
    // offset), which is the deterministic halo rule both passes share.
    [[nodiscard]] std::vector<SurfaceTexel> surfaceFilterAxis(
        const std::vector<SurfaceTexel> &field, const u32 raster, const double samples_per_cell, const u32 halo,
        const bool horizontal) {
        const std::vector<double> weights = surfaceFilterWeights(samples_per_cell, halo);
        const auto at = [&](const int x, const int y) -> const SurfaceTexel * {
            if (x < 0 or y < 0 or x >= int(raster) or y >= int(raster)) {
                return nullptr;
            }

            return &field[std::size_t(y) * raster + std::size_t(x)];
        };

        std::vector<SurfaceTexel> out(field.size());
        for (u32 y = 0u; y < raster; ++y) {
            for (u32 x = 0u; x < raster; ++x) {
                const auto tap_at = [&](const int offset) {
                    return horizontal ? at(int(x) + offset, int(y)) : at(int(x), int(y) + offset);
                };
                u32 mask = at(int(x), int(y))->m_label;
                if (mask == 0u) {
                    for (u32 distance = 1u; distance <= halo; ++distance) {
                        const SurfaceTexel *const negative = tap_at(-int(distance));
                        const SurfaceTexel *const positive = tap_at(int(distance));
                        const u32 negative_label = negative != nullptr ? negative->m_label : 0u;
                        const u32 positive_label = positive != nullptr ? positive->m_label : 0u;
                        if (negative_label == 0u and positive_label == 0u)
                            continue;
                        if (negative_label == 0u) {
                            mask = positive_label;
                            break;
                        }
                        if (positive_label == 0u) {
                            mask = negative_label;
                            break;
                        }

                        mask = negative_label <= positive_label ? negative_label : positive_label;
                        break;
                    }
                }

                SurfaceTexel &result = out[std::size_t(y) * raster + x];
                if (mask == 0u)
                    continue;

                double denominator = 0.0;
                std::array<double, 4u> sum{};
                for (u32 tap = 0u; tap < weights.size(); ++tap) {
                    const SurfaceTexel *const neighbour = tap_at(int(tap) - int(halo));
                    const u32 label = neighbour != nullptr ? neighbour->m_label : 0u;
                    if (label != 0u and label != mask)
                        continue;

                    denominator += weights[tap];
                    if (label == mask) {
                        sum[0u] += weights[tap] * neighbour->m_base.x;
                        sum[1u] += weights[tap] * neighbour->m_base.y;
                        sum[2u] += weights[tap] * neighbour->m_base.z;
                        sum[3u] += weights[tap] * neighbour->m_density;
                    }
                }

                const double inverse = denominator > 0.0 ? 1.0 / denominator : 0.0;
                result.m_label = mask;
                result.m_base = Double3{sum[0u] * inverse, sum[1u] * inverse, sum[2u] * inverse};
                result.m_density = sum[3u] * inverse;
            }
        }

        return out;
    }

    // Both passes in the shipped order: horizontal, then vertical over the
    // horizontal result INCLUDING its extended labels.
    [[nodiscard]] std::vector<SurfaceTexel> surfaceFilterField(
        const std::vector<SurfaceTexel> &field, const u32 raster, const double samples_per_cell, const u32 halo) {
        return surfaceFilterAxis(
            surfaceFilterAxis(field, raster, samples_per_cell, halo, true), raster, samples_per_cell, halo, false);
    }

    // The half-plane neutral rest lattice of the design's geometric model:
    // particles at (i*s, -j*s) for integer i and j >= 0, so the row at y = 0 is the
    // free surface. Every particle keeps the retained profile and reference area, so
    // a wider spacing IS the design's "+10 % dilation": the same particles occupy
    // 1.21 times the area and the bulk mean falls to V/s^2 = .82645 at s = .55.
    [[nodiscard]] double neutralLatticeDensity(
        const double x, const double y, const double spacing, const double radius) noexcept {
        const DensityKernel neutral = densityKernel({1.0, 0.0}, 0.0, 0.0);
        const double support = kDensitySurfaceRadiusScale * radius;
        double density = 0.0;
        for (int row = 0; row < 3; ++row) {
            const int centre = static_cast<int>(std::floor(x / spacing));
            for (int column = centre - 3; column <= centre + 3; ++column) {
                density += densityWeight(
                    {(x - double(column) * spacing) / support, (y + double(row) * spacing) / support}, neutral);
            }
        }

        return density;
    }

    // The same lattice after the documented separable filter, with this frame's own
    // tap count: out-of-support taps carry zero density and still contribute their
    // weight, exactly like air.
    [[nodiscard]] double filteredLatticeDensity(
        const double x, const double y, const double spacing, const double radius, const double samples_per_cell,
        const u32 halo) noexcept {
        const std::vector<double> weights = surfaceFilterWeights(samples_per_cell, halo);
        double numerator = 0.0;
        double denominator = 0.0;
        for (u32 row = 0u; row < weights.size(); ++row) {
            for (u32 column = 0u; column < weights.size(); ++column) {
                const double weight = weights[row] * weights[column];
                denominator += weight;
                numerator += weight * neutralLatticeDensity(
                                          x + (double(column) - double(halo)) / samples_per_cell,
                                          y - (double(row) - double(halo)) / samples_per_cell, spacing, radius);
            }
        }

        return denominator > 0.0 ? numerator / denominator : 0.0;
    }

    // Peak-to-valley height of the outer D = theta contour over one lattice period,
    // sampled 256 times, which is the discrete-shift reference the design states its
    // .006/.016-cell targets in (revision 7 "7-E", 1080/span64 row).
    [[nodiscard]] double latticeContourAmplitude(
        const double spacing, const double samples_per_cell, const u32 halo, const double radius) {
        constexpr u32 kSamples = 256u;
        double minimum = 1.0e30;
        double maximum = -1.0e30;
        for (u32 sample = 0u; sample < kSamples; ++sample) {
            const double x = spacing * double(sample) / double(kSamples);
            // The unfiltered contour sits at .379 cell and the filter can only move
            // it outward, so [.25, 1] brackets every case measured here.
            double low = 0.25;
            double high = 1.0;
            for (u32 step = 0u; step < 32u; ++step) {
                const double middle = 0.5 * (low + high);
                if (filteredLatticeDensity(x, middle, spacing, radius, samples_per_cell, halo) > kDensityThreshold) {
                    low = middle;
                } else {
                    high = middle;
                }
            }

            const double height = 0.5 * (low + high);
            minimum = (std::min) (minimum, height);
            maximum = (std::max) (maximum, height);
        }

        return maximum - minimum;
    }

    PPR_UNIT_TEST (particle_flow_cue_maps_motion_to_bounded_stretch) {
        const float cap = kGridParticleStretchCap;

        // Magnitude map: exactly 1 at rest, exactly the cap at and beyond the
        // reference magnitude, monotone and bounded over the admissible range.
        PPR_TEST_ASSERT(gridParticleFlowStretch(0.0f) == 1.0f);
        PPR_TEST_ASSERT(std::bit_cast<u32>(gridParticleFlowStretch(0.0f)) == std::bit_cast<u32>(1.0f));
        PPR_TEST_ASSERT(gridParticleFlowStretch(kGridParticleMotionReference) == cap);
        PPR_TEST_ASSERT(gridParticleFlowStretch(4.0f * kGridParticleMotionReference) == cap);
        PPR_TEST_ASSERT(gridParticleFlowStretch(64.0f) == cap);
        float previous = gridParticleFlowStretch(0.0f);
        for (u32 step = 1u; step <= 64u; ++step) {
            const float magnitude = static_cast<float>(step) * (kGridParticleMotionReference / 64.0f);
            const float stretch = gridParticleFlowStretch(magnitude);
            PPR_TEST_ASSERT(stretch >= previous and stretch >= 1.0f and stretch <= cap);
            previous = stretch;
        }

        PPR_TEST_ASSERT(kGridParticleStretchCap == 1.5f);
        PPR_TEST_ASSERT(kGridParticleMotionReference == 0.06f);
    };

    PPR_UNIT_TEST (particle_flow_cue_is_the_identity_at_zero_motion) {
        // A zero-motion cue leaves the prepared conic unstretched.
        PPR_TEST_ASSERT(gridParticleFlowStretch(0.0f) == 1.0f);

        // The cue reads the existing motion pair of the 24-byte row and adds no
        // storage, so the packet, solver and export layout are untouched.
        PPR_TEST_ASSERT(sizeof(ParticleGpu) == 24u);
        PPR_TEST_ASSERT(PPR_OFFSETOF(ParticleGpu, m_motion) == 20u);

        // No pop when a world starts stepping: the elongation picks up
        // continuously, one saturating ratio step at a time.
        const float increment = gridParticleFlowStretch(kGridParticleMotionReference / 64.0f) - 1.0f;
        PPR_TEST_ASSERT(increment > 0.0f);
        PPR_TEST_ASSERT(increment <= (kGridParticleStretchCap - 1.0f) / 63.0f);

        // The sampled field is zero-motion clean at both ends: a field whose
        // winners all carry zero motion samples to exactly (0,0), not to a
        // denormal, so the fragment takes the k == 1 path bit for bit; and the
        // per-row clamp (-64..64 cells/step, so at most sqrt(2)*64 on the
        // diagonal of the bilinear average) still saturates the same cap.
        const auto flat_zero = [](const int, const int, FlowPoint &motion) {
            motion = {0.0, 0.0};
            return true;
        };
        const auto empty = [](const int, const int, FlowPoint &motion) {
            motion = {};
            return false;
        };
        const FlowPoint zero_sample = gridParticleFlowMotion(flat_zero, FlowPoint{4.3, 5.7}, FlowPoint{0.25, -0.5});
        PPR_TEST_ASSERT(zero_sample.x == 0.0 and zero_sample.y == 0.0);
        PPR_TEST_ASSERT(std::bit_cast<u32>(gridParticleSampleStretch(zero_sample)) == std::bit_cast<u32>(1.0f));
        PPR_TEST_ASSERT(gridParticleFlowStretch(std::sqrt(2.0f) * 64.0f) == kGridParticleStretchCap);
        // An entirely empty field falls back to the row's own motion exactly.
        const FlowPoint fallback = gridParticleFlowMotion(empty, FlowPoint{4.3, 5.7}, FlowPoint{0.0, 0.0});
        PPR_TEST_ASSERT(fallback.x == 0.0 and fallback.y == 0.0);
        const FlowPoint fallback_moving = gridParticleFlowMotion(empty, FlowPoint{4.3, 5.7}, FlowPoint{0.021, -0.004});
        PPR_TEST_ASSERT(
            std::bit_cast<u64>(fallback_moving.x) == std::bit_cast<u64>(0.021) and
            std::bit_cast<u64>(fallback_moving.y) == std::bit_cast<u64>(-0.004));
    };

    PPR_UNIT_TEST (particle_flow_cue_samples_a_per_cell_motion_field) {
        // Continuity probe for the Task 4 fix: the cue no longer reads one row's own
        // published motion but a per-cell winner-motion field sampled bilinearly at
        // the particle centre, so the stretch and the flow direction are C0 in
        // position - the owner's report was that the cue "abruptly changes when moving
        // from one cell to another". The probe is split by coordinate: the sampler's
        // four taps change at the cell centres (k + 0.5), which is where the bilinear
        // window shifts and where the old per-cell cue stepped, while an integer
        // boundary is where a winner swap or a fill update lands, which is a bounded
        // field update rather than a window shift.
        //
        // Synthetic field: a gentle linear shear, about 0.05 cell/step in magnitude
        // with a 0.003 cell/step-per-cell gradient, so the cue stays well inside its
        // saturating ratio and the asserted bounds measure the sampler, not the cap.
        // Out-of-range is empty, exactly like the shader's kResolvedEdge guard.
        const auto field = [](const int x, const int y, FlowPoint &motion) {
            if (x < 0 or y < 0 or x >= 64 or y >= 64)
                return false;

            motion = {
                0.040 + 0.003 * double(x - 4) - 0.001 * double(y - 4),
                0.030 + 0.002 * double(y - 4) + 0.001 * double(x - 4)};
            return true;
        };
        const FlowPoint row_motion{0.0, 0.0};
        constexpr double kStep = 0.01;
        constexpr double kContinuityBound = 1.0e-3;

        // The two samplers under test read the same field: the shipped bilinear
        // reconstruction and the box control that holds the window's base cell. A
        // bound only one of them meets bounds the interpolation, not the field.
        const auto bilinear = [&](const FlowPoint position) {
            return gridParticleFlowMotion(field, position, row_motion);
        };
        const auto box = [&](const FlowPoint position) {
            return gridParticleFlowMotionBox(field, position, row_motion);
        };
        const auto measure = [](const auto &sampler, const std::span<const std::pair<FlowPoint, FlowPoint>> pairs) {
            ContinuityProbe probe{};
            for (const auto &[here, there]: pairs) {
                const FlowPoint first = sampler(here);
                const FlowPoint second = sampler(there);
                probe.m_stretch = (std::max) (probe.m_stretch,
                    std::abs(double(gridParticleSampleStretch(second)) - double(gridParticleSampleStretch(first))));
                probe.m_angle = (std::max) (probe.m_angle,
                    gridParticleAngleDifference(gridParticleFlowAngle(second), gridParticleFlowAngle(first)));
            }

            return probe;
        };

        // Sub-cell sweep, fixed field: 0.01-cell pairs over every offset of four
        // windows, so the sweep contains the pair that steps over a window edge into
        // the next one.
        std::vector<std::pair<FlowPoint, FlowPoint>> subcell_pairs;
        for (u32 window = 0u; window < 4u; ++window) {
            for (u32 offset = 0u; offset < 100u; ++offset) {
                const double x = 2.5 + double(window) + double(offset) * kStep;
                const double y = 2.5 + double(window) + double(offset) * kStep;
                subcell_pairs.emplace_back(FlowPoint{x, y}, FlowPoint{x + kStep, y});
                subcell_pairs.emplace_back(FlowPoint{x, y}, FlowPoint{x, y + kStep});
            }
        }

        // Sampler-boundary sweep, fixed field: the pair straddling a window edge at
        // cell_position = k + 0.5 +/- 0.005. The four taps change there - the field is
        // published at the cell centres, not at the integer corners - and that is
        // where the per-cell cue stepped. The entering tap's weight vanishes exactly
        // at the edge, so the bilinear sample is C0 there.
        std::vector<std::pair<FlowPoint, FlowPoint>> boundary_pairs;
        for (int edge = 2; edge <= 7; ++edge) {
            for (u32 offset = 0u; offset <= 40u; ++offset) {
                const double position = 2.0 + 0.1 * double(offset);
                const double centre = double(edge) + 0.5;
                boundary_pairs.emplace_back(FlowPoint{centre - 0.005, position}, FlowPoint{centre + 0.005, position});
                boundary_pairs.emplace_back(FlowPoint{position, centre - 0.005}, FlowPoint{position, centre + 0.005});
            }
        }

        // Integer-coordinate sweep, fixed field: base = floor(cell_position - 0.5) is
        // unmoved across an integer, so neither sampler steps there and this sweep
        // cannot discriminate - both are asserted continuous on it. It is kept as the
        // field-change case: a winner swap or a fill update is what moves the sample
        // at an integer, and the update probe below pins that step to the tap weight.
        std::vector<std::pair<FlowPoint, FlowPoint>> integer_pairs;
        for (int edge = 2; edge <= 7; ++edge) {
            for (u32 offset = 0u; offset <= 40u; ++offset) {
                const double position = 2.0 + 0.1 * double(offset);
                const double corner = double(edge);
                integer_pairs.emplace_back(FlowPoint{corner - 0.005, position}, FlowPoint{corner + 0.005, position});
                integer_pairs.emplace_back(FlowPoint{position, corner - 0.005}, FlowPoint{position, corner + 0.005});
            }
        }

        const ContinuityProbe subcell = measure(bilinear, subcell_pairs);
        const ContinuityProbe boundary = measure(bilinear, boundary_pairs);
        const ContinuityProbe integer = measure(bilinear, integer_pairs);
        const ContinuityProbe box_subcell = measure(box, subcell_pairs);
        const ContinuityProbe box_boundary = measure(box, boundary_pairs);
        const ContinuityProbe box_integer = measure(box, integer_pairs);

        // The shipped sampler passes both continuity sweeps. Measured on this grid:
        // 2.5e-4 of stretch and 5.1e-4 rad of direction on the sub-cell sweep,
        // 2.6e-4 and 5.3e-4 across the window edge, i.e. an order of magnitude inside
        // the bound.
        PPR_TEST_ASSERT(subcell.m_stretch <= kContinuityBound);
        PPR_TEST_ASSERT(subcell.m_angle <= kContinuityBound);
        PPR_TEST_ASSERT(boundary.m_stretch <= kContinuityBound);
        PPR_TEST_ASSERT(boundary.m_angle <= kContinuityBound);

        // The box control fails them, which is what makes them evidence: its step at a
        // window edge is the whole difference between two cells (this field's 0.003
        // cell/step-per-cell gradient), so it cannot pass the sub-cell sweep (which
        // contains the crossing pair) or the boundary sweep. A centre-nearest box
        // would step at integer coordinates instead; that is why the window hold, whose
        // steps land where the four taps change, is the control for these bounds.
        PPR_TEST_ASSERT(box_subcell.m_stretch > kContinuityBound);
        PPR_TEST_ASSERT(box_subcell.m_angle > kContinuityBound);
        PPR_TEST_ASSERT(box_boundary.m_stretch > kContinuityBound);
        PPR_TEST_ASSERT(box_boundary.m_angle > kContinuityBound);

        // The integer sweep is where the box is as continuous as the shipped sampler:
        // an earlier revision straddled integers, so a box and the bilinear sampler
        // both passed it and the probe proved nothing about the sampler boundary.
        PPR_TEST_ASSERT(integer.m_stretch <= kContinuityBound);
        PPR_TEST_ASSERT(integer.m_angle <= kContinuityBound);
        PPR_TEST_ASSERT(box_integer.m_stretch <= kContinuityBound);
        PPR_TEST_ASSERT(box_integer.m_angle <= kContinuityBound);

        // Field-update bound: changing one lattice cell's motion changes the sample
        // by exactly that tap's bilinear weight times the delta - not by a fudged
        // constant. At p = (4.7, 4.3) the base cell is (4, 3) with fraction
        // (0.2, 0.8), so cell (4, 4) is the (0, 1) tap with weight (1-fx)*fy = 0.64.
        const auto shifted = [&](const int x, const int y, FlowPoint &motion) {
            if (not field(x, y, motion))
                return false;

            if (x == 4 and y == 4)
                motion = {motion.x + 0.002, motion.y + 0.005};
            return true;
        };
        const FlowPoint update_point{4.7, 4.3};
        const FlowPoint before_update = gridParticleFlowMotion(field, update_point, row_motion);
        const FlowPoint after_update = gridParticleFlowMotion(shifted, update_point, row_motion);
        const double tap_weight = (1.0 - 0.2) * 0.8;
        PPR_TEST_ASSERT(std::abs(after_update.x - before_update.x - tap_weight * 0.002) <= 1.0e-6);
        PPR_TEST_ASSERT(std::abs(after_update.y - before_update.y - tap_weight * 0.005) <= 1.0e-6);
        // The documented bound: the step is that one lattice value's contribution,
        // so the stretch moves by at most the saturating slope times it. This delta
        // measures 0.02460, inside the plan's 0.05 figure; at a lattice point the
        // same tap has weight 1 and the bound is the full delta instead.
        const double update_stretch = std::abs(
            double(gridParticleSampleStretch(after_update)) - double(gridParticleSampleStretch(before_update)));
        PPR_TEST_ASSERT(std::abs(update_stretch - 0.024603) <= 1.0e-5);
        PPR_TEST_ASSERT(update_stretch <= 0.05);

        // The same change across an integer coordinate, which is the case the integer
        // sweep above is kept for: base = floor(cell_position - 0.5) is unmoved across
        // x = 4, so the step there is the field change alone, weighted by the updating
        // tap at each side - 0.2475 below the integer, 0.2525 above.
        for (const double x: {4.0 - 0.005, 4.0 + 0.005}) {
            const double fraction = (x - 0.5) - std::floor(x - 0.5);
            const double weight_at = fraction * 0.5;
            const FlowPoint before = gridParticleFlowMotion(field, FlowPoint{x, 4.0}, row_motion);
            const FlowPoint after = gridParticleFlowMotion(shifted, FlowPoint{x, 4.0}, row_motion);
            PPR_TEST_ASSERT(std::abs(after.x - before.x - weight_at * 0.002) <= 1.0e-12);
            PPR_TEST_ASSERT(std::abs(after.y - before.y - weight_at * 0.005) <= 1.0e-12);
        }

        // A winner swap is the other half of the field update: the value changes by
        // the whole difference, still weighted by the same tap. Asserted at the tap's
        // full weight, which is the dual-lattice point cell_position = integer + 0.5:
        // there the sample is exactly that one lattice value, so swapping it for zero
        // motion moves the sample by the whole value.
        const auto swapped = [&](const int x, const int y, FlowPoint &motion) {
            if (not field(x, y, motion))
                return false;

            if (x == 4 and y == 4)
                motion = {0.0, 0.0};
            return true;
        };
        const FlowPoint lattice_point{4.5, 4.5};
        const FlowPoint before_swap = gridParticleFlowMotion(field, lattice_point, row_motion);
        const FlowPoint after_swap = gridParticleFlowMotion(swapped, lattice_point, row_motion);
        PPR_TEST_ASSERT(after_swap.x == 0.0 and after_swap.y == 0.0);
        // The sample there is exactly the lattice value the field carries, so the
        // swap moves it by exactly (0.040, 0.030) - the full-word winner-swap bound.
        PPR_TEST_ASSERT(std::abs(before_swap.x - after_swap.x - 0.040) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(before_swap.y - after_swap.y - 0.030) <= 1.0e-12);

        // Deterministic and order-independent: the same field, position and row
        // motion always produce the same sample bit for bit.
        const FlowPoint first = gridParticleFlowMotion(field, FlowPoint{4.37, 5.61}, row_motion);
        const FlowPoint second = gridParticleFlowMotion(field, FlowPoint{4.37, 5.61}, row_motion);
        PPR_TEST_ASSERT(
            std::bit_cast<u64>(first.x) == std::bit_cast<u64>(second.x) and
            std::bit_cast<u64>(first.y) == std::bit_cast<u64>(second.y));
        // ... and the field really is filtered rather than dropped: the sample differs
        // from the row's own published motion wherever the neighbours do.
        PPR_TEST_ASSERT(first.x != row_motion.x or first.y != row_motion.y);

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_flow_sampler subcell_stretch={:.6f} subcell_angle={:.6f} "
                "cross_stretch={:.6f} cross_angle={:.6f} update_stretch={:.6f} tap_weight={:.2f} "
                "box_subcell={:.6f} box_cross={:.6f} box_integer={:.6f}",
                subcell.m_stretch, subcell.m_angle, boundary.m_stretch, boundary.m_angle, update_stretch, tap_weight,
                box_subcell.m_stretch, box_boundary.m_stretch, box_integer.m_stretch));
    };

    // ------------------------------------------------------------------
    // free-surface renormalisation: partial tap sets
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (particle_flow_cue_renormalises_partial_taps) {
        // particleFlowMotion renormalises by the sum of the weights that are
        // present above W = 1/4, and that branch is what the free surface depends
        // on: a particle centre inside a cell with one, two or three committed
        // neighbours samples the winners that exist rather than an average diluted
        // to a quarter or a half by the empty cells. Below W = 1/4 the sample
        // blends continuously toward the row's own motion, so the W -> 0 limit no
        // longer depends on the approach direction. The probes pin both branches,
        // show the divisor is weight-invariant above the gate, and bound the step
        // when a non-uniform neighbour disappears.
        constexpr FlowPoint kSample{4.7, 4.3}; // base (4, 3), fraction (0.2, 0.8)
        const std::array<std::array<int, 2u>, 4u> cells{{{4, 3}, {5, 3}, {4, 4}, {5, 4}}};
        const std::array<FlowPoint, 4u> values{{{0.040, 0.030}, {0.050, 0.040}, {0.030, 0.020}, {0.060, 0.050}}};

        // The premise the arithmetic below rests on: all four taps have a non-zero
        // weight at this sample, so every subset of them is a distinct partial set.
        const FlowPoint p{kSample.x - 0.5, kSample.y - 0.5};
        const double base_x = std::floor(p.x);
        const double base_y = std::floor(p.y);
        const double fraction_x = p.x - base_x;
        const double fraction_y = p.y - base_y;
        const std::array<double, 4u> weights{
            (1.0 - fraction_x) * (1.0 - fraction_y), fraction_x * (1.0 - fraction_y), (1.0 - fraction_x) * fraction_y,
            fraction_x * fraction_y};
        PPR_TEST_ASSERT(base_x == 4.0 and base_y == 3.0);
        PPR_TEST_ASSERT(std::abs(weights[0] - 0.16) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(weights[1] - 0.04) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(weights[2] - 0.64) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(weights[3] - 0.16) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(weights[0] + weights[1] + weights[2] + weights[3] - 1.0) <= 1.0e-12);

        // A field that commits exactly the taps in `mask`, each with its own motion.
        // Every other cell is empty, which is the free surface the shader's guard
        // rejects.
        const auto masked = [&cells, &values](const u32 mask) {
            return [&cells, &values, mask](const int x, const int y, FlowPoint &motion) {
                for (u32 tap = 0u; tap < cells.size(); ++tap) {
                    if ((mask & (1u << tap)) == 0u or cells[tap][0] != x or cells[tap][1] != y)
                        continue;

                    motion = values[tap];
                    return true;
                }

                return false;
            };
        };

        // Every non-empty subset follows the shipped continuous extension: above
        // W = 1/4 it is the weighted mean of the taps that exist; below W = 1/4 it
        // is the blend toward the row's own motion. The masks cover the four single
        // taps, the six pairs and the four triples: 1, 2 and 3 present taps at the
        // same sample.
        u32 partial_configurations = 0u;
        for (u32 mask = 1u; mask < 0x0fu; ++mask) {
            double sum_x = 0.0;
            double sum_y = 0.0;
            double weight = 0.0;
            for (u32 tap = 0u; tap < cells.size(); ++tap) {
                if ((mask & (1u << tap)) == 0u)
                    continue;

                sum_x += weights[tap] * values[tap].x;
                sum_y += weights[tap] * values[tap].y;
                weight += weights[tap];
            }

            const FlowPoint sample = gridParticleFlowMotion(masked(mask), kSample, FlowPoint{0.0, 0.0});
            const double expected_x = weight < 0.25 ? 4.0 * sum_x : sum_x / weight;
            const double expected_y = weight < 0.25 ? 4.0 * sum_y : sum_y / weight;
            PPR_TEST_ASSERT(std::abs(sample.x - expected_x) <= 1.0e-12);
            PPR_TEST_ASSERT(std::abs(sample.y - expected_y) <= 1.0e-12);
            ++partial_configurations;
        }
        PPR_TEST_ASSERT(partial_configurations == 14u);

        // The four single-tap masks straddle the gate. A lone tap with weight
        // >= 1/4 is returned at full magnitude (the 0.64 tap); the lighter taps
        // (0.16, 0.04, 0.16) are below W = 1/4 and contribute 4W of their value
        // with zero row motion, so a sliver of coverage no longer asserts a
        // trusted direction.
        for (u32 tap = 0u; tap < cells.size(); ++tap) {
            const FlowPoint sample = gridParticleFlowMotion(masked(1u << tap), kSample, FlowPoint{0.0, 0.0});
            const double expected_scale = weights[tap] < 0.25 ? 4.0 * weights[tap] : 1.0;
            PPR_TEST_ASSERT(std::abs(sample.x - expected_scale * values[tap].x) <= 1.0e-12);
            PPR_TEST_ASSERT(std::abs(sample.y - expected_scale * values[tap].y) <= 1.0e-12);
        }

        // Weight-invariance for a uniform field above the gate: with every present
        // winner carrying the same motion, a tap turning absent does not move the
        // sample, because the divisor shrinks by exactly that tap's weight. A
        // uniform interior therefore does not fade as its free-surface boundary
        // loses taps. Subsets below W = 1/4 instead fade by exactly 4W toward a
        // zero row motion, which is the documented domain-hardening branch.
        constexpr FlowPoint kUniform{0.041, -0.027};
        const auto uniform_field = [&cells, kUniform](const u32 mask) {
            return [&cells, kUniform, mask](const int x, const int y, FlowPoint &motion) {
                for (u32 tap = 0u; tap < cells.size(); ++tap) {
                    if ((mask & (1u << tap)) == 0u or cells[tap][0] != x or cells[tap][1] != y)
                        continue;

                    motion = kUniform;
                    return true;
                }

                return false;
            };
        };
        for (u32 mask = 1u; mask < 0x0fu; ++mask) {
            double weight = 0.0;
            for (u32 tap = 0u; tap < cells.size(); ++tap) {
                if ((mask & (1u << tap)) != 0u)
                    weight += weights[tap];
            }

            const FlowPoint sample = gridParticleFlowMotion(uniform_field(mask), kSample, FlowPoint{0.0, 0.0});
            const double expected_scale = weight < 0.25 ? 4.0 * weight : 1.0;
            PPR_TEST_ASSERT(std::abs(sample.x - expected_scale * kUniform.x) <= 1.0e-12);
            PPR_TEST_ASSERT(std::abs(sample.y - expected_scale * kUniform.y) <= 1.0e-12);
        }

        // The W -> 0 limit is now approach-independent: an empty window returns the
        // row's own motion exactly, and one weak single tap fades continuously
        // between that and the full tap value. At W = 1/4 both branches agree.
        const FlowPoint own_motion{0.013, -0.007};
        const auto empty_field = [](const int, const int, FlowPoint &) { return false; };
        const auto lone_tap = [](const int x, const int y, FlowPoint &motion) {
            if (x != 3 or y != 3)
                return false;

            motion = FlowPoint{0.08, -0.02};
            return true;
        };
        const FlowPoint empty_sample = gridParticleFlowMotion(empty_field, FlowPoint{4.0, 4.0}, own_motion);
        PPR_TEST_ASSERT(std::bit_cast<u64>(empty_sample.x) == std::bit_cast<u64>(own_motion.x));
        PPR_TEST_ASSERT(std::bit_cast<u64>(empty_sample.y) == std::bit_cast<u64>(own_motion.y));

        // p = cell_position - 0.5; at (4.0, 4.0) the fraction is (0.5, 0.5), so the
        // single tap (3, 3) has W = 1/4 exactly. Moving y by +-0.02 makes it 0.24 or
        // 0.26, i.e. one step either side of the branch point.
        const FlowPoint at_gate = gridParticleFlowMotion(lone_tap, FlowPoint{4.0, 4.0}, own_motion);
        const FlowPoint below_gate = gridParticleFlowMotion(lone_tap, FlowPoint{4.0, 4.02}, own_motion);
        const FlowPoint above_gate = gridParticleFlowMotion(lone_tap, FlowPoint{4.0, 3.98}, own_motion);
        const FlowPoint tap_value{0.08, -0.02};
        PPR_TEST_ASSERT(std::abs(at_gate.x - tap_value.x) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(at_gate.y - tap_value.y) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(below_gate.x - (0.96 * tap_value.x + 0.04 * own_motion.x)) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(below_gate.y - (0.96 * tap_value.y + 0.04 * own_motion.y)) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(above_gate.x - tap_value.x) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(above_gate.y - tap_value.y) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(below_gate.x - at_gate.x) <= 0.02 and std::abs(below_gate.y - at_gate.y) <= 0.02);

        // A present tap that carries zero motion is not an absent tap: it divides into
        // the sum and contributes nothing, so it weakens the sample by its own weight.
        // On the largest tap (w = 0.64) the four-tap sample is exactly 0.36 of the
        // uniform motion, and dropping that tap restores all of it - the bounded step
        // below, instantiated at a zero value. The one uniform field where removing a
        // zero-motion tap is a no-op is the all-zero one, which every present subset
        // returns as exactly (0,0): no denormal and no 0/0 from the divisor.
        const auto zero_tap_field = [&cells, kUniform](const u32 mask) {
            return [&cells, kUniform, mask](const int x, const int y, FlowPoint &motion) {
                for (u32 tap = 0u; tap < cells.size(); ++tap) {
                    if ((mask & (1u << tap)) == 0u or cells[tap][0] != x or cells[tap][1] != y)
                        continue;

                    motion = tap == 2u ? FlowPoint{} : kUniform;
                    return true;
                }

                return false;
            };
        };
        const FlowPoint with_zero = gridParticleFlowMotion(zero_tap_field(0x0fu), kSample, FlowPoint{0.0, 0.0});
        const FlowPoint without_zero = gridParticleFlowMotion(zero_tap_field(0x0bu), kSample, FlowPoint{0.0, 0.0});
        PPR_TEST_ASSERT(std::abs(with_zero.x - (1.0 - weights[2]) * kUniform.x) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(with_zero.y - (1.0 - weights[2]) * kUniform.y) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(without_zero.x - kUniform.x) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(without_zero.y - kUniform.y) <= 1.0e-12);

        const auto flat_zero_field = [&cells](const u32 mask) {
            return [&cells, mask](const int x, const int y, FlowPoint &motion) {
                for (u32 tap = 0u; tap < cells.size(); ++tap) {
                    if ((mask & (1u << tap)) == 0u or cells[tap][0] != x or cells[tap][1] != y)
                        continue;

                    motion = {};
                    return true;
                }

                return false;
            };
        };
        for (u32 mask = 1u; mask < 0x0fu; ++mask) {
            const FlowPoint sample = gridParticleFlowMotion(flat_zero_field(mask), kSample, FlowPoint{0.0, 0.0});
            PPR_TEST_ASSERT(sample.x == 0.0 and sample.y == 0.0);
        }

        // A non-uniform neighbour disappearing is the bounded step: removing the tap's
        // value from a mean whose divisor also drops by its weight moves the sample by
        //   w / (W - w) * |value - mean_with_all_taps|
        // i.e. the removed tap's weight relative to the surviving weight sum, times how
        // far its value is from the present mean. With all four present (W = 1) that
        // normalised weight is w / (1 - w): 1.7778 for the 0.64 tap, 0.1905 for the
        // 0.16 taps and 0.0417 for the 0.04 tap. Asserted exactly, not as a fudge.
        const FlowPoint full = gridParticleFlowMotion(masked(0x0fu), kSample, FlowPoint{0.0, 0.0});
        const std::array<double, 4u> normalised_weights{
            weights[0] / (1.0 - weights[0]), weights[1] / (1.0 - weights[1]), weights[2] / (1.0 - weights[2]),
            weights[3] / (1.0 - weights[3])};
        PPR_TEST_ASSERT(std::abs(normalised_weights[0] - 0.19047619) <= 1.0e-8);
        PPR_TEST_ASSERT(std::abs(normalised_weights[1] - 0.04166667) <= 1.0e-8);
        PPR_TEST_ASSERT(std::abs(normalised_weights[2] - 1.77777778) <= 1.0e-8);
        PPR_TEST_ASSERT(std::abs(normalised_weights[3] - 0.19047619) <= 1.0e-8);

        double largest_step = 0.0;
        for (u32 removed = 0u; removed < cells.size(); ++removed) {
            const FlowPoint partial = gridParticleFlowMotion(
                masked(0x0fu & ~(1u << removed)), kSample, FlowPoint{0.0, 0.0});
            const FlowPoint step{partial.x - full.x, partial.y - full.y};
            PPR_TEST_ASSERT(std::abs(step.x - normalised_weights[removed] * (full.x - values[removed].x)) <= 1.0e-12);
            PPR_TEST_ASSERT(std::abs(step.y - normalised_weights[removed] * (full.y - values[removed].y)) <= 1.0e-12);
            largest_step = (std::max) (largest_step, gridParticleLength(step));
        }
        // Measured on this probe: the worst step is the 0.64 tap's 0.0181 cell/step,
        // which is the bound a free surface can move the cue by per disappearing
        // neighbour here.
        PPR_TEST_ASSERT(largest_step <= 0.02);

        // The visible step that bound buys, on the same largest tap: the stretch map is
        // (cap - 1) / reference per cell/step, so the stretch moves by at most that
        // slope times the sample step. Measured here: 0.0181 cell/step and 0.116 of
        // stretch, and the same tap at full weight is the winner-swap case above.
        const FlowPoint largest_partial = gridParticleFlowMotion(masked(0x0bu), kSample, FlowPoint{0.0, 0.0});
        const FlowPoint largest_difference{full.x - values[2].x, full.y - values[2].y};
        const double largest_shrink = gridParticleLength(largest_difference) * normalised_weights[2];
        const double largest_stretch = std::abs(
            double(gridParticleSampleStretch(largest_partial)) - double(gridParticleSampleStretch(full)));
        PPR_TEST_ASSERT(
            std::abs(gridParticleLength({largest_partial.x - full.x, largest_partial.y - full.y}) - largest_shrink) <=
            1.0e-12);
        PPR_TEST_ASSERT(
            largest_stretch <=
            double(kGridParticleStretchCap - 1.0f) / double(kGridParticleMotionReference) * largest_shrink + 1.0e-6);

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_flow_taps partial={} weights=({:.2f},{:.2f},{:.2f},{:.2f}) "
                "full=({:.4f},{:.4f}) largest_step={:.6f} largest_stretch={:.6f} zero_tap={:.4f}",
                partial_configurations, weights[0], weights[1], weights[2], weights[3], full.x, full.y, largest_step,
                largest_stretch, with_zero.x));
    };

    PPR_UNIT_TEST (particle_tangent_follows_the_fill_field) {
        // The tangent comes from the committed per-cell Q16 fill field, read on a
        // 3x3 stencil: the four levels a boundary carries (0.25 / 0.5 / 0.75 /
        // 1.0) instead of one bit. A surface gives an outward normal (minus the
        // field gradient) and a tangent perpendicular to it; a flat field gives
        // none. The prepare pass now evaluates this once per accepted publication
        // and stores the shared axis for the prepared conic (see the
        // particle_orientation_* cases).
        const FlowPoint centre{4.5, 5.5}; // a cell centre, so the bilinear weights collapse

        // Half-planes of owned cells at full fill. The fill rises into the body, so
        // the outward normal points away from it. A full/empty step is also the
        // field the mask-era probes used, so the pinned gradient literals below
        // still hold their meaning while the fractional-level probes follow.
        const auto body_left = [](const int x, const int) { return x <= 4 ? 1.0 : 0.0; };
        const auto body_right = [](const int x, const int) { return x >= 5 ? 1.0 : 0.0; };
        const auto body_below = [](const int, const int y) { return y <= 5 ? 1.0 : 0.0; };
        const auto body_above = [](const int, const int y) { return y >= 6 ? 1.0 : 0.0; };
        const auto body_lower_left = [](const int x, const int y) { return x + y <= 9 ? 1.0 : 0.0; };

        FlowPoint tangent{};
        double left_gradient = 0.0;
        PPR_TEST_ASSERT(gridParticleSurfaceTangent(body_left, centre, tangent, &left_gradient));
        PPR_TEST_ASSERT(std::abs(tangent.x) <= 1.0e-12 and std::abs(tangent.y - 1.0) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(gridParticleLength(tangent) - 1.0) <= 1.0e-12);

        // Rotating the pattern by 90 degrees rotates the tangent by 90 degrees, so
        // the elongation direction follows the surface rather than the lattice.
        FlowPoint rotated{};
        PPR_TEST_ASSERT(gridParticleSurfaceTangent(body_below, centre, rotated));
        PPR_TEST_ASSERT(std::abs(rotated.x + tangent.y) <= 1.0e-12 and std::abs(rotated.y - tangent.x) <= 1.0e-12);

        PPR_TEST_ASSERT(gridParticleSurfaceTangent(body_right, centre, tangent));
        PPR_TEST_ASSERT(tangent.x == 0.0 and std::abs(tangent.y + 1.0) <= 1.0e-12);

        PPR_TEST_ASSERT(gridParticleSurfaceTangent(body_above, centre, tangent));
        PPR_TEST_ASSERT(std::abs(tangent.x - 1.0) <= 1.0e-12 and tangent.y == 0.0);

        // A diagonal surface gives a diagonal tangent, not an axis-snapped one.
        double centre_gradient = 0.0;
        PPR_TEST_ASSERT(gridParticleSurfaceTangent(body_lower_left, centre, tangent, &centre_gradient));
        PPR_TEST_ASSERT(std::abs(tangent.x + 0.7071067811865476) <= 1.0e-9);
        PPR_TEST_ASSERT(std::abs(tangent.y - 0.7071067811865476) <= 1.0e-9);

        // The shipped weights are the separable bilinear-Sobel sequence, pinned at a
        // sub-cell centre: at p = (4.2, 4.7) the same field's gradient is exactly
        // 3.5638181771802, while the cell-centre value is 4.242640687119285. A
        // cell-snapped stencil produces the latter at every offset, so pinning both
        // literals holds the separable fraction weighting in place; the values come
        // from the independent nine-bilinear-sample Sobel of the same field.
        const FlowPoint offset_centre{4.7, 5.2};
        FlowPoint offset_tangent{};
        double offset_gradient = 0.0;
        PPR_TEST_ASSERT(gridParticleSurfaceTangent(body_lower_left, offset_centre, offset_tangent, &offset_gradient));
        PPR_TEST_ASSERT(std::abs(centre_gradient - 4.242640687119285) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(offset_gradient - 3.563818177180200) <= 1.0e-12);
        PPR_TEST_ASSERT(offset_gradient < centre_gradient);
        // Not axis-snapped, and it still follows the same surface at the offset.
        PPR_TEST_ASSERT(std::abs(offset_tangent.x + 0.7071067811865476) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(offset_tangent.y - 0.7071067811865476) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(offset_tangent.x - tangent.x) <= 1.0e-12);

        // The field is the fill, so fractional levels give the same direction with a
        // proportionally smaller gradient: a 0.75/0.25 diagonal is exactly half the
        // full-fill one, and a one-quantum 0.25 step is a quarter of it. This is the
        // reason the fill replaced the mask: one Q16 quantum is 16384 of the word's
        // 65536 units, a quarter of full scale (0.25 cell-volume), not a whole bit.
        const auto fill_lower_left = [](const int x, const int y) { return x + y <= 9 ? 0.75 : 0.25; };
        const auto quarter_step_left = [](const int x, const int) { return x <= 4 ? 0.25 : 0.0; };
        FlowPoint fill_tangent{};
        double fill_gradient = 0.0;
        PPR_TEST_ASSERT(gridParticleSurfaceTangent(fill_lower_left, centre, fill_tangent, &fill_gradient));
        PPR_TEST_ASSERT(std::abs(fill_gradient - 0.5 * centre_gradient) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(fill_tangent.x - tangent.x) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(fill_tangent.y - tangent.y) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(gridParticleLength(fill_tangent) - 1.0) <= 1.0e-12);

        FlowPoint quantum_tangent{};
        double quantum_gradient = 0.0;
        PPR_TEST_ASSERT(gridParticleSurfaceTangent(quarter_step_left, centre, quantum_tangent, &quantum_gradient));
        // A vertical step scales linearly with its amplitude, so the quarter step is
        // a quarter of the full-fill vertical gradient -- not of the diagonal one,
        // whose stencil differs.
        PPR_TEST_ASSERT(std::abs(quantum_gradient - 0.25 * left_gradient) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(quantum_tangent.y - 1.0) <= 1.0e-12);

        // A 0.25 -> 1.0 fill ramp across three cells gives one constant, unit-length
        // tangent along the whole ramp, which is the probe the plan asks for. The
        // sample stays inside the linear stretch of the ramp so the 4x4 window never
        // touches its ends; because the field is linear in x the Sobel gradient is
        // exactly 2.0 there whatever the sub-cell offset.
        const auto fill_ramp = [](const int x, const int) { return 0.25 * double(x - 2); };
        FlowPoint ramp_reference{};
        PPR_TEST_ASSERT(gridParticleSurfaceTangent(fill_ramp, FlowPoint{3.5, 5.3}, ramp_reference));
        for (u32 index = 0u; index <= 40u; ++index) {
            const FlowPoint sample{3.5 + 0.07 * double(index), 4.2 + 0.06 * double(index % 7u)};
            FlowPoint ramp_tangent{};
            double ramp_gradient = 0.0;
            PPR_TEST_ASSERT(gridParticleSurfaceTangent(fill_ramp, sample, ramp_tangent, &ramp_gradient));

            PPR_TEST_ASSERT(std::abs(ramp_gradient - 2.0) <= 1.0e-12);
            PPR_TEST_ASSERT(std::abs(ramp_tangent.x - ramp_reference.x) <= 1.0e-12);
            PPR_TEST_ASSERT(std::abs(ramp_tangent.y - ramp_reference.y) <= 1.0e-12);
            PPR_TEST_ASSERT(std::abs(gridParticleLength(ramp_tangent) - 1.0) <= 1.0e-12);
        }
        PPR_TEST_ASSERT(std::abs(ramp_reference.x) <= 1.0e-12 and std::abs(ramp_reference.y + 1.0) <= 1.0e-12);

        // Field-update bound: moving one native cell's fill changes the tangent, and
        // this is the honest, measured size of that step. The probe raises one cell
        // of the ramp by one particle volume (0.25) - the fill quantum - over a 0.02
        // cell grid; the worst sample is the cell centre (4.5, 4.5) at 0.24498 rad
        // (14.0 degrees). The binary mask's single-bit flip on the same probe is
        // 0.76617 rad, 3.1x larger, which is why the fill field replaces it.
        // What the eye sees is the contour step, not the rotation: dk =
        // k0*b*|sin(dtheta)|, i.e. 0.08083 here against 0.23107 for the mask at
        // the maximum bias. The energy gate only shrinks these: the ramp has
        // |grad| = 2 (strength 0.5) while the full-fill mask step has strength 1,
        // so these remain conservative upper bounds and the comparison holds.
        const auto ramp_flipped = [](const int x, const int y) {
            return x == 4 and y == 5 ? 0.75 : 0.25 * double(x - 2);
        };
        const auto mask_step = [](const int x, const int) { return x >= 4 ? 1.0 : 0.0; };
        const auto mask_flipped = [](const int x, const int y) {
            return x == 4 and y == 5 ? 0.0 : (x >= 4 ? 1.0 : 0.0);
        };
        const auto worst_rotation = [](const auto &reference, const auto &perturbed) {
            double worst = 0.0;
            for (u32 row = 0u; row <= 300u; ++row) {
                for (u32 column = 0u; column <= 300u; ++column) {
                    const FlowPoint sample{2.0 + 0.02 * double(column), 2.0 + 0.02 * double(row)};
                    FlowPoint before{};
                    FlowPoint after{};
                    if (not gridParticleSurfaceTangent(reference, sample, before) or
                        not gridParticleSurfaceTangent(perturbed, sample, after))
                        continue;

                    worst = (std::max) (worst,
                        gridParticleAngleDifference(gridParticleFlowAngle(after), gridParticleFlowAngle(before)));
                }
            }
            return worst;
        };
        const double fill_rotation = worst_rotation(fill_ramp, ramp_flipped);
        const double mask_rotation = worst_rotation(mask_step, mask_flipped);
        PPR_TEST_ASSERT(std::abs(fill_rotation - 0.24498) <= 1.0e-4);
        PPR_TEST_ASSERT(std::abs(mask_rotation - 0.76617) <= 1.0e-4);

        FlowPoint after_flip{};
        PPR_TEST_ASSERT(gridParticleSurfaceTangent(ramp_flipped, FlowPoint{4.5, 4.5}, after_flip));
        PPR_TEST_ASSERT(std::abs(gridParticleLength(after_flip) - 1.0) <= 1.0e-12);

        const FlowPoint left_tangent{0.0, 1.0};
        // Flat fields, including an isolated particle, supply no tangent cue.
        const auto flat_empty = [](const int, const int) { return 0.0; };
        const auto flat_full = [](const int, const int) { return 1.0; };
        const auto flat_quarter = [](const int, const int) { return 0.25; };
        const auto isolated = [](const int x, const int y) { return x == 4 and y == 5 ? 1.0 : 0.0; };
        const auto expect_no_tangent = [&](const auto &field) {
            FlowPoint none{};
            PPR_TEST_ASSERT(not gridParticleSurfaceTangent(field, centre, none));
            PPR_TEST_ASSERT(none.x == 0.0 and none.y == 0.0);
        };
        expect_no_tangent(flat_empty);
        expect_no_tangent(flat_full);
        expect_no_tangent(flat_quarter);
        expect_no_tangent(isolated);

        // Deterministic: the same field and centre produce the same tangent bit
        // for bit. The stencil weights are fixed by the centre, so the sums have a
        // fixed evaluation order, and at a cell centre they reduce to the exact
        // +/-1/+/-2 integer taps over the 0/1 field.
        FlowPoint first_tangent{};
        FlowPoint second_tangent{};
        PPR_TEST_ASSERT(gridParticleSurfaceTangent(body_lower_left, centre, first_tangent));
        PPR_TEST_ASSERT(gridParticleSurfaceTangent(body_lower_left, centre, second_tangent));
        PPR_TEST_ASSERT(
            std::bit_cast<u64>(first_tangent.x) == std::bit_cast<u64>(second_tangent.x) and
            std::bit_cast<u64>(first_tangent.y) == std::bit_cast<u64>(second_tangent.y));

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_tangent_field left=({:.4f},{:.4f}) diagonal=({:.4f},{:.4f}) "
                "offset=({:.4f},{:.4f}) centre_gradient={:.4f} offset_gradient={:.4f} fill_gradient={:.4f} "
                "quantum_gradient={:.4f} ramp=({:.4f},{:.4f}) fill_rotation={:.5f} mask_rotation={:.5f}",
                left_tangent.x, left_tangent.y, first_tangent.x, first_tangent.y, offset_tangent.x, offset_tangent.y,
                centre_gradient, offset_gradient, fill_gradient, quantum_gradient, ramp_reference.x, ramp_reference.y,
                fill_rotation, mask_rotation));
    };

    PPR_UNIT_TEST (particle_tangent_energy_gate_fades_weak_fields) {
        // P2 stability, stage 1: the contour bias is scaled by an energy gate on
        // the unnormalised fill-gradient magnitude, so a genuine surface keeps the
        // full b while the ambiguous fields that flip render round. The two edges
        // are proposed calibration values, not measured thresholds.
        PPR_TEST_ASSERT(kGridParticleTangentConfidenceLow == 1.0f);
        PPR_TEST_ASSERT(kGridParticleTangentConfidenceHigh == 3.0f);
        PPR_TEST_ASSERT(kGridParticleTangentConfidenceLow < kGridParticleTangentConfidenceHigh);

        // The gate itself: 0 at the quarter-fill step (|grad| = 1) and below, half
        // at |grad| = 2, and 1 from a full-fill step (|grad| = 4) upward.
        PPR_TEST_ASSERT(gridParticleTangentStrength(0.0) == 0.0);
        PPR_TEST_ASSERT(gridParticleTangentStrength(0.25) == 0.0);
        PPR_TEST_ASSERT(gridParticleTangentStrength(1.0) == 0.0);
        PPR_TEST_ASSERT(std::abs(gridParticleTangentStrength(2.0) - 0.5) <= 1.0e-12);
        PPR_TEST_ASSERT(gridParticleTangentStrength(3.0) == 1.0);
        PPR_TEST_ASSERT(gridParticleTangentStrength(4.0) == 1.0);

        const FlowPoint centre{4.5, 5.5};
        const auto body_left = [](const int x, const int) { return x <= 4 ? 1.0 : 0.0; };
        const auto quarter_step_left = [](const int x, const int) { return x <= 4 ? 0.25 : 0.0; };
        const auto fill_lower_left = [](const int x, const int y) { return x + y <= 9 ? 0.75 : 0.25; };
        const auto fill_ramp = [](const int x, const int) { return 0.25 * double(x - 2); };
        const auto shallow_ramp = [](const int x, const int) { return (1.0 / 32.0) * double(x - 2); };

        FlowPoint tangent{};
        double gradient = 0.0;
        double strength = 0.0;

        // A full-fill step is a real surface: |grad| = 4, full strength and the
        // existing unit tangent.
        PPR_TEST_ASSERT(gridParticleSurfaceTangent(body_left, centre, tangent, &gradient, &strength));
        PPR_TEST_ASSERT(std::abs(gradient - 4.0) <= 1.0e-12);
        PPR_TEST_ASSERT(strength == 1.0);

        // A quarter-fill step has |grad| = 1, exactly the low edge: the direction is
        // still measurable, but the bias is zero, so the contour stays the resting
        // k0 instead of retargeting an untrusted axis.
        PPR_TEST_ASSERT(gridParticleSurfaceTangent(quarter_step_left, centre, tangent, &gradient, &strength));
        PPR_TEST_ASSERT(std::abs(gradient - 1.0) <= 1.0e-12);
        PPR_TEST_ASSERT(strength == 0.0);

        // A shallow 1/32 ramp is |grad| = 0.25: gated off as well.
        PPR_TEST_ASSERT(gridParticleSurfaceTangent(shallow_ramp, FlowPoint{3.5, 5.3}, tangent, &gradient, &strength));
        PPR_TEST_ASSERT(std::abs(gradient - 0.25) <= 1.0e-12);
        PPR_TEST_ASSERT(strength == 0.0);

        // The partial cases sit on the ramp: the 0.75/0.25 diagonal is 2.12132 and
        // the 0.25-per-cell ramp is 2.0, giving strengths 0.590544 and 0.5.
        PPR_TEST_ASSERT(gridParticleSurfaceTangent(fill_lower_left, centre, tangent, &gradient, &strength));
        PPR_TEST_ASSERT(std::abs(gradient - 4.242640687119285 / 2.0) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(strength - 0.5905438404862061) <= 1.0e-12);
        PPR_TEST_ASSERT(gridParticleSurfaceTangent(fill_ramp, FlowPoint{3.5, 5.3}, tangent, &gradient, &strength));
        PPR_TEST_ASSERT(std::abs(gradient - 2.0) <= 1.0e-12);
        PPR_TEST_ASSERT(strength == 0.5);

        // Deterministic: the gate is a pure function of the same field.
        double first_strength = 0.0;
        double second_strength = 0.0;
        FlowPoint first_tangent{};
        FlowPoint second_tangent{};
        PPR_TEST_ASSERT(gridParticleSurfaceTangent(body_left, centre, first_tangent, nullptr, &first_strength));
        PPR_TEST_ASSERT(gridParticleSurfaceTangent(body_left, centre, second_tangent, nullptr, &second_strength));
        PPR_TEST_ASSERT(std::bit_cast<u64>(first_strength) == std::bit_cast<u64>(second_strength));
        PPR_TEST_ASSERT(std::bit_cast<u64>(first_tangent.x) == std::bit_cast<u64>(second_tangent.x));

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_tangent_gate low={:.3f} high={:.3f} full={:.4f} "
                "quarter={:.4f} diagonal={:.6f} ramp={:.4f}",
                kGridParticleTangentConfidenceLow, kGridParticleTangentConfidenceHigh, gridParticleTangentStrength(4.0),
                gridParticleTangentStrength(1.0), gridParticleTangentStrength(4.242640687119285 / 2.0),
                gridParticleTangentStrength(2.0)));
    };

    PPR_UNIT_TEST (particle_tangent_gate_admits_only_strong_axis_flips) {
        // Both fields can flip the measured axis by 90 degrees, but only
        // coherent, full-fill edges may deform the prepared conic.
        struct Step {
            double m_gradient{};
            double m_strength{};
            float m_bias{};
            FlowPoint m_tangent{};
        };

        const FlowPoint centre{4.5, 5.5};
        const auto weak_x = [](const int x, const int y) {
            double value = 0.25;
            if (x == 5 and y == 5)
                value = 0.5;
            else if (x == 3 and y == 5)
                value = 0.0;
            return value;
        };
        const auto weak_y = [](const int x, const int y) {
            double value = 0.25;
            if (x == 4 and y == 6)
                value = 0.5;
            else if (x == 4 and y == 4)
                value = 0.0;
            return value;
        };
        const auto body_left = [](const int x, const int) { return x <= 4 ? 1.0 : 0.0; };
        const auto body_below = [](const int, const int y) { return y <= 5 ? 1.0 : 0.0; };

        const auto sample = [&](const auto &field) {
            Step step{};
            PPR_TEST_ASSERT(
                gridParticleSurfaceTangent(field, centre, step.m_tangent, &step.m_gradient, &step.m_strength));
            step.m_bias = kGridParticleTangentContourBias * static_cast<float>(step.m_strength);
            return step;
        };
        const auto axis_sine = [](const Step &left, const Step &right) {
            const double cross = left.m_tangent.x * right.m_tangent.y - left.m_tangent.y * right.m_tangent.x;
            return (std::min) (std::abs(cross), 1.0);
        };

        // Weak-field failure mode: eight publications alternating an x pair and a
        // y pair of +/-0.25 cells (one fill quantum) around a 0.25 baseline. The
        // raw gradient is exactly 1.0 in every step, so the gate's strength is 0
        // and b_eff is 0 in every publication.
        std::array<Step, 8u> weak{};
        for (u32 index = 0u; index < weak.size(); ++index) {
            weak[index] = index % 2u == 0u ? sample(weak_x) : sample(weak_y);
            PPR_TEST_ASSERT(std::abs(weak[index].m_gradient - 1.0) <= 1.0e-12);
            PPR_TEST_ASSERT(weak[index].m_strength <= 0.1);
            PPR_TEST_ASSERT(weak[index].m_bias == 0.0f);
        }

        // Strong-field documented residual: six publications of full-fill coherent
        // half-planes, alternating the surface axis by 90 degrees (this is also a
        // three-step coherent sequence). Every step has |grad| = 4, strength 1 and
        // b_eff bit-identical to the constant bias, so the gate cannot change a
        // real surface.
        std::array<Step, 6u> strong{};
        for (u32 index = 0u; index < strong.size(); ++index) {
            strong[index] = index % 2u == 0u ? sample(body_left) : sample(body_below);
            PPR_TEST_ASSERT(std::abs(strong[index].m_gradient - 4.0) <= 1.0e-12);
            PPR_TEST_ASSERT(strong[index].m_strength == 1.0);
            PPR_TEST_ASSERT(
                std::bit_cast<u32>(strong[index].m_bias) == std::bit_cast<u32>(kGridParticleTangentContourBias));
        }

        for (u32 index = 1u; index < weak.size(); ++index) {
            PPR_TEST_ASSERT(axis_sine(weak[index - 1u], weak[index]) == 1.0);
        }

        for (u32 index = 1u; index < strong.size(); ++index) {
            PPR_TEST_ASSERT(axis_sine(strong[index - 1u], strong[index]) == 1.0);
        }
    };

    PPR_UNIT_TEST (particle_surface_constants_match_revision_five) {
        // Revision 5 section 10.5 numeric contract against independent literals.
        // The shader twins are grid_particle_density.slang's kParticleSurfaceRadiusScale,
        // kParticleDensitySecondMoment, kParticleDensityAmplitude and threshold, plus
        // the retained stretch/bias caps and coverage floor in grid_particle_native.
        // std::sqrt is not constexpr in this standard library, so the mirror
        // evaluates it at run time; the value is the shipped 0.28209479177387814.
        const double r_reference_cells = std::sqrt(0.25 / kPi);
        constexpr double solid_extent_divisor = 0.25 + 0.75 * 1.4142135623730951;
        constexpr double r_over_r = 2.0 / solid_extent_divisor;
        // R is the old solid's AXIS half-extent, not its circumradius.
        PPR_TEST_ASSERT(std::abs(r_over_r - 1.525948558644369) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(kDensitySurfaceRadiusScale - r_over_r) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(kDensitySurfaceRadiusScale * solid_extent_divisor - 2.0) <= 1.0e-14);
        PPR_TEST_ASSERT(std::abs(kDensitySurfaceRadiusScale * r_reference_cells - 0.430462140908433) <= 1.0e-14);
        // The direct solid silhouette keeps its own R = 2 r until the migration,
        // and both still fit the retained 3.0625 r cull.
        PPR_TEST_ASSERT(kDensityDirectSupportScale == 2.0);

        // A_2 = 10/(7 pi), the second moment of the unit-disk profile. The literal is
        // the independent statement; comparing the mirror to its own defining
        // expression would be tautological.
        PPR_TEST_ASSERT(std::abs(kDensitySecondMoment - 0.454728408833987) <= 1.0e-15);
        PPR_TEST_ASSERT(kDensityProfileIntegral == 0.7);
        PPR_TEST_ASSERT(std::abs(kDensityProfileIntegral * kPi * kDensitySecondMoment - 1.0) <= 1.0e-14);
        // V / R^2 = pi / c^2, so the whole amplitude is pi*A_2/c^2 = 10/(7 c^2).
        // The delta is logged before the assertion so a drift reports both sides.
        constexpr double expected_amplitude = 10.0 / (7.0 * r_over_r * r_over_r);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_amplitude actual={:.17g} expected={:.17g} delta={:.3e} "
                "ratio={:.15f}",
                kDensityAmplitude, expected_amplitude, std::abs(kDensityAmplitude - expected_amplitude),
                kDensityAmplitude / expected_amplitude));
        PPR_TEST_ASSERT(std::abs(kDensityAmplitude - expected_amplitude) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(kDensityAmplitude - 0.613510744960683) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(kDensityPlateau - 2.0 / 3.0) <= 1.0e-16);
        PPR_TEST_ASSERT(std::abs(kDensityBandFraction - (1.0 - kDensityPlateau)) <= 1.0e-15);

        PPR_TEST_ASSERT(kDensityStretchCap == 1.5);
        PPR_TEST_ASSERT(kDensityBiasCap == 0.3999);
        PPR_TEST_ASSERT(kDensityThreshold == 5.0 / 28.0);
        // The decimal literal is the design's 15-digit transcription of 5/28;
        // compare it at the precision it actually carries.
        PPR_TEST_ASSERT(std::abs(kDensityThreshold - 5.0 / 28.0) <= 1.0e-15);
        PPR_TEST_ASSERT(kDensityEpsilon == 1.0e-6);
        PPR_TEST_ASSERT(kDensitySupportClosure == 1.0e-6);
        PPR_TEST_ASSERT(kDensityCoverageFloor == 1.0 / 255.0);
        PPR_TEST_ASSERT(kDensityQuadratureOffset == 0.25);
        PPR_TEST_ASSERT(kDensityCullRadiusScale == 3.0625);
        PPR_TEST_ASSERT(std::abs(kDensityDepthCeiling - 0.9999999403953552) <= 1.0e-16);

        // support_max = stretch_cap * R = 2.288922837966554 r <= 3.0625 r.
        constexpr double support_over_r = kDensityStretchCap * kDensitySurfaceRadiusScale;
        PPR_TEST_ASSERT(std::abs(support_over_r - 2.288922837966554) <= 1.0e-13);
        PPR_TEST_ASSERT(support_over_r <= kDensityCullRadiusScale);
        PPR_TEST_ASSERT(std::abs(kDensityCullRadiusScale - support_over_r - 0.773577162033446) <= 1.0e-12);
        // The direct solid's 1.5x-stretched silhouette is still the cull driver.
        PPR_TEST_ASSERT(kDensityDirectSupportScale * kDensityStretchCap == 3.0);
        PPR_TEST_ASSERT(kDensityDirectSupportScale * kDensityStretchCap <= kDensityCullRadiusScale);

        // Neutral peak and the drawn isolated contour. theta crosses at the
        // solved root 0.8810686303395725, which the design quotes to 15 digits as
        // 0.881068630339572 (5.6e-16 = 5 ulps below the root, |dw/drho| = 2.53
        // there, so the 15-digit literal moves the profile value by 1.4e-15). The
        // value assertion uses the root and the literal is pinned separately.
        const DensityKernel neutral = densityKernel({1.0, 0.0}, 0.0, 0.0);
        constexpr double crossing_rho = 0.8810686303395725;
        PPR_TEST_ASSERT(std::abs(crossing_rho - 0.881068630339572) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(densityWeight({0.0, 0.0}, neutral) - 0.613510744960683) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(densityWeight({crossing_rho, 0.0}, neutral) - kDensityThreshold) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(densityWeight({5.0 / 6.0, 0.0}, neutral) - 0.306755372480341) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(densityWeight({5.0 / 6.0, 0.0}, neutral) - kDensityThreshold) > 0.1);
        const double apparent_radius_cells = crossing_rho * r_over_r * r_reference_cells;
        PPR_TEST_ASSERT(std::abs(apparent_radius_cells - 0.379266688903233) <= 1.0e-14);
        PPR_TEST_ASSERT(std::abs(apparent_radius_cells / r_reference_cells - 1.344465406533439) <= 1.0e-13);
        // A physical-radius contour is not selectable by theta: r/R is inside the
        // rho <= 2/3 plateau.
        PPR_TEST_ASSERT(r_reference_cells / (kDensitySurfaceRadiusScale * r_reference_cells) <= kDensityPlateau);

        // Anisotropy mapping endpoints (unchanged cue mapping).
        const DensityKernel extremes = densityKernel({1.0, 0.0}, 1.0, 1.0);
        PPR_TEST_ASSERT(extremes.m_stretch == 1.5);
        PPR_TEST_ASSERT(std::abs(extremes.m_ratio - (1.0 - 0.5 * 0.3999) / (1.0 + 0.5 * 0.3999)) <= 1.0e-15);
        PPR_TEST_ASSERT(extremes.m_ratio <= 1.0 and extremes.m_stretch >= 1.0);

        // The four fixed quadrature offsets of a density pixel.
        double offset_sum_x = 0.0;
        double offset_sum_y = 0.0;
        for (u32 index = 0u; index < 4u; ++index) {
            const Double2 offset = densityQuadratureOffset(index);
            PPR_TEST_ASSERT(std::abs(offset.x) == kDensityQuadratureOffset);
            PPR_TEST_ASSERT(std::abs(offset.y) == kDensityQuadratureOffset);
            offset_sum_x += offset.x;
            offset_sum_y += offset.y;
        }
        PPR_TEST_ASSERT(offset_sum_x == 0.0 and offset_sum_y == 0.0);
        PPR_TEST_ASSERT(densityQuadratureOffset(0u).x == -0.25 and densityQuadratureOffset(0u).y == -0.25);
        PPR_TEST_ASSERT(densityQuadratureOffset(3u).x == 0.25 and densityQuadratureOffset(3u).y == 0.25);

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_constants R={:.15f}r R_ref={:.15f} A2={:.15f} "
                "amplitude={:.15f} theta={:.15f} support_max={:.15f}r apparent={:.15f}r/{:.15f}cell",
                kDensitySurfaceRadiusScale, kDensitySurfaceRadiusScale * r_reference_cells, kDensitySecondMoment,
                kDensityAmplitude, kDensityThreshold, support_over_r, apparent_radius_cells / r_reference_cells,
                apparent_radius_cells));
    };

    PPR_UNIT_TEST (particle_surface_isolated_neutral_draws_the_apparent_radius) {
        // Revision 5 keeps theta and raises the neutral peak to 0.613510745 by
        // shrinking R. The isolated half-coverage (C = .5) contour is therefore
        // the solved root rho = 0.8810686303395725 (quoted to 15 digits by the
        // design as 0.881068630339572), not the old 5/6, and the old 5R/6 radius
        // is only the half-PEAK point.
        const DensityKernel neutral = densityKernel({1.0, 0.0}, 0.0, 0.0);
        const double peak = densityWeight({0.0, 0.0}, neutral);
        PPR_TEST_ASSERT(std::abs(peak - 0.613510744960683) <= 1.0e-15);
        PPR_TEST_ASSERT(peak > kDensityThreshold);

        constexpr double crossing_rho = 0.8810686303395725;
        PPR_TEST_ASSERT(std::abs(crossing_rho - 0.881068630339572) <= 1.0e-15);
        const double crossing = densityWeight({crossing_rho, 0.0}, neutral);
        PPR_TEST_ASSERT(std::abs(crossing - kDensityThreshold) <= 1.0e-15);
        PPR_TEST_ASSERT(densityWeight({crossing_rho - 1.0e-6, 0.0}, neutral) > kDensityThreshold);
        PPR_TEST_ASSERT(densityWeight({crossing_rho + 1.0e-6, 0.0}, neutral) < kDensityThreshold);
        PPR_TEST_ASSERT(densityOccupancy(peak) == 1.0);
        // The sample decision is binary and exact on both sides of theta: nothing
        // in between, and the support beyond rho = 1 is exactly zero.
        PPR_TEST_ASSERT(densityOccupancy(densityWeight({0.95, 0.0}, neutral)) == 0.0);
        PPR_TEST_ASSERT(densityWeight({1.0, 0.0}, neutral) == 0.0);

        // Half-peak is not theta: raising theta to that value would move the drawn
        // contour and is explicitly not the selected calibration.
        const double half_peak_rho = 5.0 / 6.0;
        const double half_peak = densityWeight({half_peak_rho, 0.0}, neutral);
        PPR_TEST_ASSERT(std::abs(half_peak - 0.306755372480341) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(half_peak - 0.5 * peak) <= 1.0e-15);
        PPR_TEST_ASSERT(half_peak > kDensityThreshold);

        // 34.4465% larger than physical r and 11.8931% smaller than the old solid's
        // 0.430462141-cell axis extent.
        constexpr double r_cells = 0.28209479177387814;
        const double apparent_cells = crossing_rho * kDensitySurfaceRadiusScale * r_cells;
        PPR_TEST_ASSERT(std::abs(apparent_cells / r_cells - 1.344465406533439) <= 1.0e-13);
        PPR_TEST_ASSERT(std::abs(apparent_cells / 0.430462140908433 - 1.0 + 0.118931) <= 1.0e-5);

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_isolated peak={:.15f} theta={:.15f} rho_star={:.15f} "
                "apparent_cells={:.15f} half_peak={:.15f}",
                peak, kDensityThreshold, crossing_rho, apparent_cells, half_peak));
    };

    PPR_UNIT_TEST (particle_surface_solid_shape_metric) {
        constexpr double sqrt2 = 1.4142135623730951;
        PPR_TEST_ASSERT(std::abs(kDensitySolidHalfExtentQ - 1.0000459116281257) < 1.0e-4);
        PPR_TEST_ASSERT(std::abs(kDensitySolidCornerQ - 0.25001147790703143) < 1.0e-4);
        PPR_TEST_ASSERT(std::abs(double(kGridParticleSolidHalfExtentQ) - kDensitySolidHalfExtentQ) < 1.0e-6);
        PPR_TEST_ASSERT(std::abs(double(kGridParticleSolidCornerQ) - kDensitySolidCornerQ) < 1.0e-6);

        // The axis half-extent is the shared support R; the diagonal reaches
        // kParticleRoundedSquareSupport * R and the quad extent covers it.
        const double diagonal = sqrt2 * kDensitySolidHalfExtentQ - kDensitySolidCornerQ * (sqrt2 - 1.0);
        PPR_TEST_ASSERT(std::abs(diagonal - 1.3107203463222274) < 1.0e-4);
        PPR_TEST_ASSERT(std::abs(densitySolidRho({kDensitySolidHalfExtentQ, 0.0}) - 1.0) < 1.0e-12);
        PPR_TEST_ASSERT(std::abs(densitySolidRho({diagonal / sqrt2, diagonal / sqrt2}) - 1.0) < 1.0e-14);
        PPR_TEST_ASSERT(densitySolidRho({0.8, 0.0}) < 1.0);
        PPR_TEST_ASSERT(densitySolidRho({1.1, 0.0}) > 1.0);

        const auto diagonal_root = densityShapeRoot(1.0, 0.0, 4.0);
        PPR_TEST_ASSERT(diagonal_root[0u] == 1.0 and diagonal_root[1u] == 0.0 and diagonal_root[2u] == 2.0);

        // The same eigenvalues rotated by 45 degrees; the root transforms
        // (2, 1) to (2.5, 0.5), whose squared norm is the original quadratic.
        const auto root = densityShapeRoot(2.5, -1.5, 2.5);
        const Double2 q{2.0 * root[0u] + root[1u], 2.0 * root[1u] + root[2u]};
        PPR_TEST_ASSERT(q.x == 2.5 and q.y == 0.5);
        PPR_TEST_ASSERT(q.x * q.x + q.y * q.y == 6.5);
    };

    PPR_UNIT_TEST (particle_surface_integrated_weight_is_the_reference_area) {
        // Two different claims, asserted with the tools each one needs.
        //
        // 1. The CONTINUOUS plane integral of w is exactly V. This is analytic, not
        //    a quadrature result: integrating s over the unit q-disk gives
        //    2*(2/9 + 23/180) = 0.7 in rho form, and A_2 = 1/(0.7 pi) makes
        //    A_2*0.7 pi = 1, so amplitude*0.7*pi*R^2 = V for R = c r. No tolerance
        //    wider than double round-off is needed.
        // 2. The 512-step midpoint sum in `densityIntegral` is NOT exact for this
        //    kernel: w is C1 but not polynomial in x and y, and the circular
        //    support boundary is only first-order accurate per cell, so the sum
        //    has the second-order error |I_h - V| = C h^2 + O(h^3). The probe
        //    therefore asserts the derived second-order relation on a refined pair
        //    and a measured regression bound, instead of reading a fixed 1e-6 as if
        //    the sum were exact.
        PPR_TEST_ASSERT(std::abs(kDensityProfileIntegral * kPi * kDensitySecondMoment - 1.0) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(kDensitySecondMoment - 1.0 / (kDensityProfileIntegral * kPi)) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(2.0 * (2.0 / 9.0 + 23.0 / 180.0) - kDensityProfileIntegral) <= 1.0e-15);
        constexpr double volume = 0.25;
        constexpr u32 integral_steps = 512u;
        const double radius = std::sqrt(volume / kPi);
        // V = pi r^2 and R = c r, so the whole amplitude is
        // amplitude = V*A_2/R^2 = pi*A_2/c^2 = 10/(7 c^2).
        PPR_TEST_ASSERT(
            std::abs(
                kDensityAmplitude -
                kPi * kDensitySecondMoment / (kDensitySurfaceRadiusScale * kDensitySurfaceRadiusScale)) <= 1.0e-16);
        PPR_TEST_ASSERT(
            std::abs(kDensityAmplitude - 10.0 / (7.0 * kDensitySurfaceRadiusScale * kDensitySurfaceRadiusScale)) <=
            1.0e-15);
        PPR_TEST_ASSERT(
            std::abs(
                kDensityAmplitude *
                    kDensityProfileIntegral *
                    kPi *
                    kDensitySurfaceRadiusScale *
                    kDensitySurfaceRadiusScale *
                    radius *
                    radius -
                volume) <= 1.0e-15);

        const std::array<std::pair<const char *, DensityKernel>, 3u> kernels{{
            {"neutral", densityKernel({1.0, 0.0}, 0.0, 0.0)},
            {"stretched", densityKernel({1.0, 0.0}, 0.0, 1.0)},
            {"biased", densityKernel({0.6, 0.8}, 1.0, 0.0)},
        }};

        // Logged before the assertions so a drift reports both sides.
        {
            const DensityKernel neutral = densityKernel({1.0, 0.0}, 0.0, 0.0);
            const double actual = densityIntegral(neutral, radius, integral_steps);
            _.log(
                std::format(
                    "WORLD_LIGHTING_MATERIAL particle_surface_integral_actual I512={:.17g} expected={:.17g} "
                    "delta={:.3e}",
                    actual, volume, std::abs(actual - volume)));
        }

        for (const auto &[name, kernel]: kernels) {
            // Midpoint sum at h and h/2. For a second-order method
            // I_h - V = C h^2 + O(h^3), so |I_h/2 - V| is at most about
            // |I_h - I_h/2|/3 for these kernels and these step placements; 0.4 admits
            // the O(h^3) boundary term (measured ratio at most 0.159 here). This is a
            // measured convergence check, not a universal bound for every placement.
            const double coarse = densityIntegral(kernel, radius, integral_steps);
            const double fine = densityIntegral(kernel, radius, 2u * integral_steps);
            const double coarse_error = std::abs(coarse - volume);
            const double fine_error = std::abs(fine - volume);
            PPR_TEST_ASSERT(fine_error <= 0.4 * std::abs(coarse - fine));
            PPR_TEST_ASSERT(fine_error <= coarse_error);
            // Measured 512-step relative error over the three kernels is
            // 3.0e-9 / 5.7e-9 / 7.4e-9, so this is a 13x regression bound.
            PPR_TEST_ASSERT(coarse_error <= 1.0e-7 * volume);

            // The four-point variant the splat pass actually performs has its own
            // measured tolerance: 4.8e-5 / 2.6e-5 / 9.0e-6 relative at
            // support/8 and 1.4e-8 / 2.0e-9 / 1.8e-8 at support/64.
            const double support = kDensitySurfaceRadiusScale * radius;
            const double quad_coarse = densityQuadratureIntegral(kernel, radius, support / 8.0);
            const double quad_fine = densityQuadratureIntegral(kernel, radius, support / 64.0);
            const double quad_coarse_relative = std::abs(quad_coarse - volume) / volume;
            const double quad_fine_relative = std::abs(quad_fine - volume) / volume;
            PPR_TEST_ASSERT(quad_coarse_relative <= 2.0e-4);
            PPR_TEST_ASSERT(quad_fine_relative <= 1.0e-5);
            PPR_TEST_ASSERT(quad_fine_relative < quad_coarse_relative or quad_fine_relative <= 1.0e-9);

            _.log(
                std::format(
                    "WORLD_LIGHTING_MATERIAL particle_surface_integral kernel={} V={:.12f} I512={:.12f} "
                    "rel512={:.3e} I1024={:.12f} rel1024={:.3e} refinement={:.3e} quad_R8_rel={:.3e} "
                    "quad_R64_rel={:.3e}",
                    name, volume, coarse, coarse_error / volume, fine, fine_error / volume, std::abs(coarse - fine),
                    quad_coarse_relative, quad_fine_relative));
        }

        // Integrate the area with SDF <= -t/3 against the profile derivative
        // 6t(1-t). The inset's corner radius vanishes before the band ends,
        // after which the eroded cross-section is square.
        const auto eroded_side_integral = [](const double side, const double end) {
            const double h2 = end * end;
            const double h3 = h2 * end;
            const double h4 = h3 * end;
            const double h5 = h4 * end;
            return 6.0 * (side * side * (h2 / 2.0 - h3 / 3.0) -
                             2.0 * side * (h3 / 3.0 - h4 / 4.0) / 3.0 +
                             (h4 / 4.0 - h5 / 5.0) / 9.0);
        };
        const double square_profile = 4.0 * eroded_side_integral(kDensitySolidHalfExtentQ, 1.0) -
                                      (4.0 - kPi) *
                                          eroded_side_integral(kDensitySolidCornerQ, 3.0 * kDensitySolidCornerQ);
        const double support = radius * kDensitySurfaceRadiusScale;
        PPR_TEST_ASSERT(std::abs(kDensityAmplitudeSolid * square_profile * support * support - volume) <= 1.0e-15);
    };

    PPR_UNIT_TEST (particle_surface_kernel_is_zero_at_and_beyond_the_support) {
        // The compact support is exactly zero from the support radius outward for
        // every orientation. The surface radius is 1.5259486 r, so the maximum
        // reach is 1.5 * R = 2.2889228 r, inside the retained 3.0625 r cull (which
        // still bounds the direct solid's 3.000 r silhouette).
        constexpr double radius = 1.0;
        const double support = kDensitySurfaceRadiusScale * radius;
        const std::array<DensityKernel, 4u> kernels{{
            densityKernel({1.0, 0.0}, 0.0, 0.0),
            densityKernel({1.0, 0.0}, 0.0, 1.0),
            densityKernel({0.6, 0.8}, 1.0, 0.0),
            densityKernel({0.6, 0.8}, 1.0, 1.0),
        }};

        double maximum_reach = 0.0;
        for (const DensityKernel &kernel: kernels) {
            for (u32 step = 0u; step < 96u; ++step) {
                const double angle = 2.0 * kPi * double(step) / 96.0;
                // A q-space unit direction mapped through A to the world-plane
                // offset of the support point: (x - p) = R * rot(axis) * diag(k, eta) q.
                const double qx = kernel.m_stretch * std::cos(angle);
                const double qy = kernel.m_ratio * std::sin(angle);
                const Double2 at_support{
                    (qx * kernel.m_axis.x - qy * kernel.m_axis.y) * support,
                    (qx * kernel.m_axis.y + qy * kernel.m_axis.x) * support};
                const double reach = std::sqrt(at_support.x * at_support.x + at_support.y * at_support.y);
                maximum_reach = (std::max) (maximum_reach, reach);

                // At the support, and beyond it, the weight is exactly zero. The
                // closure constant covers the ulps the transform can lose inside R.
                PPR_TEST_ASSERT(densityWeightCells(at_support, radius, kernel) == 0.0);
                PPR_TEST_ASSERT(densityWeightCells({at_support.x * 1.01, at_support.y * 1.01}, radius, kernel) == 0.0);
                PPR_TEST_ASSERT(densityWeightCells({at_support.x * 10.0, at_support.y * 10.0}, radius, kernel) == 0.0);

                // Just inside is still live: the closure is a round-off guard, not
                // a smaller support.
                if (kernel.m_stretch == 1.5 and kernel.m_ratio == 1.0) {
                    PPR_TEST_ASSERT(
                        densityWeightCells({at_support.x * 0.999, at_support.y * 0.999}, radius, kernel) > 0.0);
                }
            }
        }

        // The maximum reach is exactly 2.2889228 r, inside the 3.0625 r cull.
        PPR_TEST_ASSERT(std::abs(maximum_reach - 2.288922837966554) <= 1.0e-13);
        PPR_TEST_ASSERT(maximum_reach <= kDensityCullRadiusScale);

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_support R={:.15f}r max_reach={:.15f}r cull={:.4f}r", support,
                maximum_reach, kDensityCullRadiusScale));
    };

    PPR_UNIT_TEST (particle_surface_lattice_closes_the_rest_grid) {
        // The nominal rest pool: V = 0.25 cell, spacing 0.5 cell, neutral cues.
        // Revision 5's closure numbers: the centre keeps its unchanged peak, the
        // junction and edge midpoints sit well above theta, and the nearest-
        // contributor bound keeps the whole interior closed.
        constexpr double volume = 0.25;
        constexpr double spacing = 0.5;
        constexpr double r_cells = 0.28209479177387814;
        // Logged before the assertions so a drift reports both sides.
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_lattice_actual centre={:.17g}/{:.17g} "
                "junction={:.17g}/{:.17g} edge={:.17g}/{:.17g}",
                densityLatticeSample({0.0, 0.0}), 0.613510744960683, densityLatticeSample({0.25, 0.25}),
                1.359298427893234, densityLatticeSample({0.25, 0.0}), 1.227021489921365));
        const double centre = densityLatticeSample({0.0, 0.0});
        const double junction = densityLatticeSample({0.25, 0.25});
        const double edge = densityLatticeSample({0.25, 0.0});
        PPR_TEST_ASSERT(std::abs(centre - 0.613510744960683) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(junction - 1.359298427893234) <= 1.0e-12);
        PPR_TEST_ASSERT(std::abs(edge - 1.227021489921365) <= 1.0e-12);
        PPR_TEST_ASSERT(centre > kDensityThreshold and junction > kDensityThreshold and edge > kDensityThreshold);
        PPR_TEST_ASSERT(junction > edge and edge > centre);

        // Every interior point has a nearest lattice corner within sqrt(.125), so
        // that single contributor already bounds D from below. The bound's slack
        // above theta is what keeps the interior's samples occupied with margin.
        const double nearest_offset = std::sqrt(0.125);
        const double nearest_rho = nearest_offset / (kDensitySurfaceRadiusScale * r_cells);
        const double interior_bound = kDensityAmplitude * densityRamp(std::clamp(3.0 * (1.0 - nearest_rho), 0.0, 1.0));
        PPR_TEST_ASSERT(std::abs(interior_bound - 0.339824607) <= 1.0e-9);
        PPR_TEST_ASSERT(interior_bound > kDensityThreshold);
        PPR_TEST_ASSERT(std::abs(interior_bound - kDensityThreshold - 0.1612531785) <= 1.0e-9);
        PPR_TEST_ASSERT(densityOccupancy(interior_bound) == 1.0);

        // Area mean over one lattice cell is one: V / cell area = 0.25 / 0.25.
        constexpr u32 steps = 64u;
        double total = 0.0;
        for (u32 row = 0u; row < steps; ++row) {
            for (u32 column = 0u; column < steps; ++column) {
                total += densityLatticeSample(
                    {(double(column) + 0.5) * spacing / double(steps), (double(row) + 0.5) * spacing / double(steps)});
            }
        }
        const double mean = total / double(steps * steps);
        PPR_TEST_ASSERT(std::abs(mean - volume / (spacing * spacing)) <= 1.0e-5);
        PPR_TEST_ASSERT(volume / (spacing * spacing) == 1.0);

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_lattice V={:.2f} spacing={:.2f} centre={:.12f} "
                "junction={:.12f} edge={:.12f} bound={:.12f} mean={:.9f}",
                volume, spacing, centre, junction, edge, interior_bound, mean));
    };

    PPR_UNIT_TEST (particle_surface_lab_coverage_matches_cpu_mirror) {
        // Lab spacing restated: 0.5-cell pitch, reference volume 0.25 cell, so
        // r = sqrt(V/pi) and every row keeps the neutral orientation cue.
        constexpr double spacing = 0.5;
        constexpr double radius = 0.28209479177387814;

        const auto lattice_rows = [](const bool remove_gap_strip) {
            std::vector<ParticleGpu> rows;

            for (int row = -6; row <= 6; ++row) {
                const double y = double(row) * spacing;
                if (remove_gap_strip and (row == 0 or row == 1)) {
                    continue;
                }

                for (int column = -4; column <= 4; ++column) {
                    const double x = double(column) * spacing;
                    rows.push_back(
                        ParticleGpu{
                            .m_position = {float(x), float(y)},
                            .m_radius_m = float(radius),
                            .m_material_flags_temperature = 1u});
                }
            }

            return rows;
        };

        const std::vector<ParticleGpu> frozen_rows = lattice_rows(true);
        const std::vector<ParticleGpu> full_rows = lattice_rows(false);

        // The removed rows y=0 and y=0.5 are two 0.5-pitch rows: a 1.0-cell
        // tall strip, leaving the survivor rows at y=-0.5 and y=1.0 a
        // survivor-to-survivor distance of 1.5 cells apart. The gap centre
        // (0, 0.25) sits 0.75 cell from each survivor row; the outside point
        // is a junction of the surviving lattice below the strip. Filter
        // reach does NOT prove the gap centre empty (support 0.4305 cell +
        // two Gaussian passes reaching 0.45 cell each, 1.3305 in all, exceeds
        // the 0.75 distance), so the filtered estimates below are computed
        // with the CPU filter weights instead of argued from reach. This
        // test makes no GPU comparison; it is a CPU-side consistency check
        // between the raw frozen-row sum, its filtered estimate, and the
        // neutral-liquid point helper.
        const Double2 gap_centre{0.0, 0.25};
        const Double2 outside_gap{0.25, -1.25};
        const Double2 lattice_centre{0.0, 0.0};
        const Double2 marginal_point{0.25, -0.075};

        // densityLatticeSample sums the unconditional full lattice, so the
        // removed-row density must be summed over the frozen rows themselves
        // with the same kernel helpers.
        const auto frozen_density = [](const std::span<const ParticleGpu> rows, const Double2 point) {
            const DensityKernel kernel = densityKernel({1.0, 0.0}, 0.0, 0.0);
            double density = 0.0;

            for (const ParticleGpu &row: rows) {
                density += densityWeightCells(
                    {point.x - static_cast<double>(row.m_position[0]),
                        point.y - static_cast<double>(row.m_position[1])},
                    static_cast<double>(row.m_radius_m), kernel);
            }

            return density;
        };

        // The documented two-pass Gaussian over the raw frozen-row field, at
        // a stated frame density (16 samples per cell, halo ceil(3 sigma *
        // samples)), using the same weights the shader filter restates.
        constexpr double samples_per_cell = 16.0;
        const u32 halo = static_cast<u32>(std::ceil(0.45 * samples_per_cell));
        const std::vector<double> filter_weights = surfaceFilterWeights(samples_per_cell, halo);
        const auto filtered_frozen_density = [&](const std::span<const ParticleGpu> rows, const Double2 point) {
            double numerator = 0.0;
            double denominator = 0.0;

            for (u32 row = 0u; row < filter_weights.size(); ++row) {
                for (u32 column = 0u; column < filter_weights.size(); ++column) {
                    const double weight = filter_weights[row] * filter_weights[column];
                    denominator += weight;
                    numerator += weight * frozen_density(
                                              rows, {point.x + (double(column) - double(halo)) / samples_per_cell,
                                                        point.y - (double(row) - double(halo)) / samples_per_cell});
                }
            }

            return denominator > 0.0 ? numerator / denominator : 0.0;
        };

        const double filtered_gap = filtered_frozen_density(frozen_rows, gap_centre);
        const double filtered_outside = filtered_frozen_density(frozen_rows, outside_gap);
        const double filtered_marginal = filtered_frozen_density(frozen_rows, marginal_point);

        PPR_TEST_ASSERT(densityLatticeSample(gap_centre) >= kDensityThreshold);
        PPR_TEST_ASSERT(frozen_density(frozen_rows, gap_centre) < kDensityThreshold);
        PPR_TEST_ASSERT(frozen_density(frozen_rows, outside_gap) >= kDensityThreshold);
        // Non-marginal controls: the filtered estimate agrees with the raw
        // decision, with a stated margin at the gap centre.
        PPR_TEST_ASSERT(filtered_gap < kDensityThreshold);
        PPR_TEST_ASSERT(kDensityThreshold - filtered_gap > 0.15);
        PPR_TEST_ASSERT(filtered_outside > kDensityThreshold);
        PPR_TEST_ASSERT(not neutralLiquidPointCoverageForTest(frozen_rows, gap_centre, spacing));
        PPR_TEST_ASSERT(neutralLiquidPointCoverageForTest(frozen_rows, outside_gap, spacing));
        PPR_TEST_ASSERT(neutralLiquidPointCoverageForTest(full_rows, lattice_centre, spacing));
        // Marginal point: filtered D sits within 0.02 of theta while the raw
        // density is zero, so the neutral helper's false is explicitly NOT a
        // coverage claim there; the GPU contour decision in this band is
        // Task 3's readback to settle, not this helper's.
        PPR_TEST_ASSERT(std::abs(filtered_marginal - kDensityThreshold) <= 0.02);
        PPR_TEST_ASSERT(frozen_density(frozen_rows, marginal_point) < kDensityThreshold);
        PPR_TEST_ASSERT(not neutralLiquidPointCoverageForTest(frozen_rows, marginal_point, spacing));
    };

    PPR_UNIT_TEST (particle_surface_label_selection_keeps_the_first_stable_row) {
        // Strict Less over the stable compacted order: the first minimum wins and an
        // exactly equal distance never advances to a later instance. The stored
        // depth is the minimum over ELIGIBLE quadrature points; a completely
        // excluded candidate stores nothing, which lets the next eligible label win.
        struct Candidate {
            u32 m_row{};
            u32 m_label{};
            double m_rho2{};
            bool m_eligible{true};
        };

        const auto select = [](const std::vector<Candidate> &candidates) -> std::optional<Candidate> {
            std::optional<Candidate> winner;
            for (const Candidate &candidate: candidates) {
                if (not candidate.m_eligible)
                    continue;
                if (not winner or candidate.m_rho2 < winner->m_rho2)
                    winner = candidate;
            }

            return winner;
        };

        // Nearest wins.
        const auto nearest = select({{0u, 11u, 0.60}, {1u, 12u, 0.40}, {2u, 13u, 0.80}});
        PPR_TEST_ASSERT(nearest and nearest->m_row == 1u and nearest->m_label == 12u);
        // Exact tie: the first row keeps the texel.
        const auto tied = select({{0u, 11u, 0.40}, {1u, 12u, 0.40}, {2u, 13u, 0.40}});
        PPR_TEST_ASSERT(tied and tied->m_row == 0u and tied->m_label == 11u);
        // A real quantisation tie. The 16-bit angle word spans PI (180 deg per
        // 65536 codes, kParticleOrientationAngleCount), so the metric is NOT
        // invariant under angle + 32768 (that is +90 deg): the invariance angle ->
        // angle + 65536 wraps to the same word. What the shipped pipeline does
        // provide is binary16 STORAGE: the conic record is three half coefficients,
        // so two different words whose float32 metrics differ still decode to the
        // same metric, hence to the same selection distance. The tie must keep the
        // first row, never reorder by material.
        u32 conic_tie_row = 0xffff'ffffu;
        {
            // Mirror of grid_particle_native.slang particleConicBits:
            // radians = angle*pi/65536, b = 0.3999*bias8/255,
            // k = 1 + 0.5*stretch8/255, and the inverse-metric coefficients
            // a = C^2*along + S^2*across, b = C*S*(along - across),
            // c = S^2*along + C^2*across with along = 1/k^2, across = ratio^2.
            const auto coefficients = [](const u32 angle, const u32 bias, const u32 stretch) {
                const float radians = static_cast<float>(angle) * std::numbers::pi_v<float> / 65536.0f;
                const float anisotropy = kGridParticleTangentContourBias * (static_cast<float>(bias) / 255.0f);
                const float stretch_scale = 1.0f +
                                            (kGridParticleStretchCap - 1.0f) * (static_cast<float>(stretch) / 255.0f);
                const float along = 1.0f / (stretch_scale * stretch_scale);
                const float across_ratio = (1.0f + 0.5f * anisotropy) / (1.0f - 0.5f * anisotropy);
                const float across = across_ratio * across_ratio;
                const float cosine = std::cos(radians);
                const float sine = std::sin(radians);
                return std::array<float, 3u>{
                    cosine * cosine * along + sine * sine * across, cosine * sine * (along - across),
                    sine * sine * along + cosine * cosine * across};
            };
            // The stored record (f32tof16 per coefficient) and the decoded value the
            // selection depth is actually computed from.
            const auto record = [](const std::array<float, 3u> &metric) {
                return std::array<u16, 3u>{
                    ::pP::details::encodeHalf(static_cast<double>(metric[0u])),
                    ::pP::details::encodeHalf(static_cast<double>(metric[1u])),
                    ::pP::details::encodeHalf(static_cast<double>(metric[2u]))};
            };
            // Two words one angle code apart at bias 200 / stretch 64. The float32
            // metrics differ (max |delta| ~ 5.2e-5, one angle code at this cue), but
            // every component sits >= 2.4e-4 from the nearest binary16 rounding
            // midpoint (half an ulp at these magnitudes), so both store the SAME
            // record: a genuine quantisation tie, not a repeated word.
            const auto first = coefficients(16032u, 200u, 64u);
            const auto second = coefficients(16033u, 200u, 64u);
            const float widest = std::max(
                {std::abs(first[0u] - second[0u]), std::abs(first[1u] - second[1u]), std::abs(first[2u] - second[2u])});
            PPR_TEST_ASSERT(widest > 1.0e-5f);
            const std::array<u16, 3u> first_record = record(first);
            const std::array<u16, 3u> second_record = record(second);
            PPR_TEST_ASSERT(first_record == second_record);
            // The distance the strict Less test compares, from the decoded record:
            // rho^2 = a*dx^2 + 2b*dx*dy + c*dy^2, both rows bit-identical.
            const auto rho2 = [](const std::array<u16, 3u> &stored) {
                const double a = double(halfToFloat(stored[0u]));
                const double b = double(halfToFloat(stored[1u]));
                const double c = double(halfToFloat(stored[2u]));
                return a * 0.3 * 0.3 + 2.0 * b * 0.3 * 0.2 + c * 0.2 * 0.2;
            };
            const double tied_distance = rho2(first_record);
            PPR_TEST_ASSERT(rho2(second_record) == tied_distance);
            // Equal distances: the first stable row keeps the texel.
            const auto tied_conic = select({{0u, 12u, tied_distance}, {1u, 11u, tied_distance}});
            PPR_TEST_ASSERT(tied_conic and tied_conic->m_row == 0u and tied_conic->m_label == 12u);
            conic_tie_row = tied_conic->m_row;
        }
        // An excluded first candidate cannot starve the next eligible label.
        const auto excluded = select({{0u, 11u, 0.10, false}, {1u, 12u, 0.70}});
        PPR_TEST_ASSERT(excluded and excluded->m_row == 1u and excluded->m_label == 12u);
        // No eligible candidate: the texel stores no label and no depth.
        PPR_TEST_ASSERT(not select({{0u, 11u, 0.10, false}, {1u, 12u, 0.20, false}}));

        // The stored synthetic distance is clamped below the 1.0 clear value so an
        // open support that rounds to exactly 1 stays writable under strict Less,
        // and the clamp never reorders two distinct distances.
        const double clamped = std::min(0.999999999999, kDensityDepthCeiling);
        PPR_TEST_ASSERT(clamped < 1.0);

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_label_ties nearest={} tied={} conic_tie={} "
                "clamped={:.9f}",
                nearest->m_row, tied->m_row, conic_tie_row, clamped));
    };

    PPR_UNIT_TEST (particle_surface_categorical_reconstruction_never_filters_ids) {
        // Four taps of one sample: left column material 11, right two foreign
        // material 12 and air. The reconstruction must return exactly one own
        // material's attributes, never a numeric blend of 11 and 12, and must
        // renormalise by the same Z for every channel.
        const Double3 plane{0.0, 0.0, 1.0};
        const SurfaceTexel a = surfaceTexel(11u, 0.60, {0.8, 0.4, 0.2}, plane, 0.5, false);
        const SurfaceTexel b = surfaceTexel(12u, 0.90, {0.1, 0.2, 0.9}, {0.3, 0.0, 0.954}, 0.7, false);
        const SurfaceTexel air{};
        const std::array<SurfaceTexel, 4u> taps{a, b, a, air};

        // Nearest = the top-left own tap; fx = fy = .5 so the weights split.
        const auto own = densityReconstruct(taps, a, 0.5, 0.5, false);
        PPR_TEST_ASSERT(own.m_valid);
        PPR_TEST_ASSERT(own.m_material == 11u);
        // Z counts the two own taps and the air tap only: .25 + .25 + .25 = .75.
        const double z = 0.75;
        PPR_TEST_ASSERT(std::abs(own.m_density - (0.25 * 0.60 + 0.25 * 0.60) / z) <= 1.0e-15);
        // Z = U/Z / (D) is the own material's base: no foreign contribution at all.
        PPR_TEST_ASSERT(std::abs(own.m_base.x - 0.8) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(own.m_base.y - 0.4) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(own.m_base.z - 0.2) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(own.m_alpha - 0.5) <= 1.0e-15);
        PPR_TEST_ASSERT(own.m_material != 12u);

        // The same taps with material 12 nearest return 12's attributes; the id
        // itself is never averaged, and a returned id is always one of the taps.
        const auto foreign = densityReconstruct(taps, b, 0.5, 0.5, false);
        PPR_TEST_ASSERT(foreign.m_valid);
        PPR_TEST_ASSERT(foreign.m_material == 12u);
        PPR_TEST_ASSERT(std::abs(foreign.m_base.z - 0.9) <= 1.0e-15);
        for (const u32 id: {own.m_material, foreign.m_material})
            PPR_TEST_ASSERT(id == 11u or id == 12u);

        // All-foreign and all-air taps: no sample exists, and the caller discards.
        const std::array<SurfaceTexel, 4u> other{b, b, b, b};
        PPR_TEST_ASSERT(not densityReconstruct(other, a, 0.25, 0.25, false).m_valid);
        const std::array<SurfaceTexel, 4u> empty{air, air, air, air};
        PPR_TEST_ASSERT(not densityReconstruct(empty, air, 0.25, 0.25, false).m_valid);

        // The analytic quotient derivative is in density-per-pixel units: a
        // one-texel linear ramp of the same label gives |dD/dx| = the step.
        const SurfaceTexel left = surfaceTexel(11u, 0.0, {0.5, 0.5, 0.5}, plane, 1.0, false);
        const SurfaceTexel right = surfaceTexel(11u, 1.0, {0.5, 0.5, 0.5}, plane, 1.0, false);
        const std::array<SurfaceTexel, 4u> ramp{left, right, left, right};
        const auto ramp_mid = densityReconstruct(ramp, left, 0.5, 0.0, false);
        PPR_TEST_ASSERT(ramp_mid.m_valid);
        PPR_TEST_ASSERT(std::abs(ramp_mid.m_density - 0.5) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(ramp_mid.m_derivative_x - 1.0) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(ramp_mid.m_derivative_y) <= 1.0e-15);

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_reconstruction own_id={} own_D={:.9f} own_base=({:.6f},"
                "{:.6f},{:.6f}) foreign_id={} ramp_D={:.9f} ramp_dDdx={:.9f}",
                own.m_material, own.m_density, own.m_base.x, own.m_base.y, own.m_base.z, foreign.m_material,
                ramp_mid.m_density, ramp_mid.m_derivative_x));
    };

    PPR_UNIT_TEST (particle_surface_two_liquids_of_one_class_keep_one_owner_per_texel) {
        // Two OPAQUE liquid materials touching. Each texel still stores exactly one
        // label, so an interior sample reconstructs one material's attributes and a
        // border sample renormalises instead of averaging the two albedos.
        const Double3 plane{0.0, 0.0, 1.0};
        const SurfaceTexel water = surfaceTexel(11u, 1.0, {0.1, 0.3, 0.9}, plane, 1.0, false);
        const SurfaceTexel brine = surfaceTexel(12u, 1.0, {0.6, 0.6, 0.2}, plane, 1.0, false);
        const SurfaceTexel empty{};

        // Interior of water and of brine: exactly that material, full density.
        const std::array<SurfaceTexel, 4u> water_interior{water, water, water, water};
        const auto inside_water = densityReconstruct(water_interior, water, 0.3, 0.4, false);
        PPR_TEST_ASSERT(inside_water.m_valid and inside_water.m_material == 11u);
        PPR_TEST_ASSERT(std::abs(inside_water.m_density - 1.0) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(inside_water.m_base.x - 0.1) <= 1.0e-15);
        const std::array<SurfaceTexel, 4u> brine_interior{brine, brine, brine, brine};
        const auto inside_brine = densityReconstruct(brine_interior, brine, 0.6, 0.6, false);
        PPR_TEST_ASSERT(inside_brine.m_valid and inside_brine.m_material == 12u);
        PPR_TEST_ASSERT(std::abs(inside_brine.m_base.x - 0.6) <= 1.0e-15);

        // Border at interior fractional weights: taps are {water, brine, water, air}
        // with fx = fy = 0.5, so every tap weight is 1/4 and BOTH the matching and
        // the foreign weights are nonzero; the air tap keeps its denominator weight.
        // Derived from the gather itself (`Z = sum beta*e` with e = matching or
        // empty, `U.D = sum beta*[matching]*D`, `F = U/Z`), for each side:
        //
        //   water nearest: e = {own, foreign, own, air} = {1, 0, 1, 1}
        //     D = (1/4*1 + 1/4*1) / (3/4) = 2/3,
        //     base.rgb = (1/4*albedo + 1/4*albedo) / (1/2) = albedo = (0.1, 0.3, 0.9),
        //     alpha = (1/4*1 + 1/4*1) / (1/2) = 1.
        //   brine nearest: e = {foreign, own, foreign, air} = {0, 1, 0, 1}
        //     D = (1/4*1) / (1/2) = 1/2,
        //     base.rgb = (1/4*albedo) / (1/4) = albedo = (0.6, 0.6, 0.2),
        //     alpha = (1/4*1) / (1/4) = 1.
        //
        // A foreign nonempty tap leaves numerator AND denominator (design §4.3 and
        // §9.3) while air keeps its weight, so the owner never picks up the other
        // liquid's albedo and no air slit appears, and the two sides renormalise by
        // DIFFERENT denominators (3/4 owner with two taps, 1/2 owner with one tap). A
        // shared denominator of 1 would give 1/2 and 1/4, and a filtered numerator
        // would give the blended 0.2 on both sides; both regressions fail the
        // assertions below.
        constexpr double water_density = (1.0 / 4.0 + 1.0 / 4.0) / (3.0 / 4.0);
        constexpr double brine_density = (1.0 / 4.0) / (1.0 / 2.0);
        const std::array<SurfaceTexel, 4u> border_taps{water, brine, water, empty};
        const auto water_side = densityReconstruct(border_taps, water, 0.5, 0.5, false);
        PPR_TEST_ASSERT(water_side.m_valid and water_side.m_material == 11u);
        PPR_TEST_ASSERT(std::abs(water_side.m_density - water_density) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(water_side.m_base.x - 0.1) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(water_side.m_base.y - 0.3) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(water_side.m_base.z - 0.9) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(water_side.m_alpha - 1.0) <= 1.0e-15);
        const auto brine_side = densityReconstruct(border_taps, brine, 0.5, 0.5, false);
        PPR_TEST_ASSERT(brine_side.m_valid and brine_side.m_material == 12u);
        PPR_TEST_ASSERT(std::abs(brine_side.m_density - brine_density) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(brine_side.m_base.x - 0.6) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(brine_side.m_base.y - 0.6) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(brine_side.m_base.z - 0.2) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(brine_side.m_alpha - 1.0) <= 1.0e-15);
        // Confirms the per-label denominators above: 2/3 - 1/2 = 1/6.
        PPR_TEST_ASSERT(std::abs(water_side.m_density - brine_side.m_density) > 0.1);
        // Non-categorical alternatives of the same taps, for contrast: the plain
        // filtered attribute mean every tap contributes to,
        // (0.1 + 0.6 + 0.1 + 0)/4 = 0.2, and a gather that kept the foreign tap's
        // numerator but excluded it from Z, 0.2/(3/4) = 0.2667. The categorical
        // gather returns the owner's own 0.1 and differs from both by > 0.05, which
        // is what keeps two liquids of one class visually distinct at a border.
        constexpr double filtered_base = (0.1 + 0.6 + 0.1 + 0.0) / 4.0;
        constexpr double foreign_numerator_base = filtered_base / (3.0 / 4.0);
        PPR_TEST_ASSERT(std::abs(water_side.m_base.x - filtered_base) > 0.05);
        PPR_TEST_ASSERT(std::abs(water_side.m_base.x - foreign_numerator_base) > 0.05);

        // Mixed classes: exactly one liquid class owns a sample. The same taps
        // reconstruct for the matching class and reject the other.
        const SurfaceTexel oil = surfaceTexel(13u, 1.0, {0.9, 0.7, 0.1}, plane, 0.4, true);
        const std::array<SurfaceTexel, 4u> oil_interior{oil, oil, oil, oil};
        PPR_TEST_ASSERT(densityReconstruct(oil_interior, oil, 0.5, 0.5, true).m_valid);
        PPR_TEST_ASSERT(not densityReconstruct(oil_interior, oil, 0.5, 0.5, false).m_valid);
        PPR_TEST_ASSERT(densityReconstruct(water_interior, water, 0.5, 0.5, false).m_valid);
        PPR_TEST_ASSERT(not densityReconstruct(water_interior, water, 0.5, 0.5, true).m_valid);

        // Optical alpha is the reconstructed mean, applied once: 0.4 for oil,
        // exactly 1 for an opaque liquid.
        const auto oil_sample = densityReconstruct(oil_interior, oil, 0.5, 0.5, true);
        const SurfaceComposite oil_composite = densityComposite(oil_sample, {1.0, 1.0, 1.0}, 1.0, true);
        PPR_TEST_ASSERT(oil_composite.m_visible);
        PPR_TEST_ASSERT(std::abs(oil_composite.m_alpha - 0.4) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(oil_composite.m_premultiplied.x - 0.4) <= 1.0e-15);
        const auto water_sample = densityReconstruct(water_interior, water, 0.5, 0.5, false);
        const SurfaceComposite water_composite = densityComposite(water_sample, {1.0, 1.0, 1.0}, 1.0, false);
        PPR_TEST_ASSERT(std::abs(water_composite.m_alpha - 1.0) <= 1.0e-15);

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_two_liquids water=({:.3f}) brine=({:.3f}) "
                "border_water=({:.3f},D={:.4f}) border_brine=({:.3f},D={:.4f}) oil_alpha={:.3f} "
                "filtered_would_be=({:.3f}) foreign_numerator_would_be=({:.3f})",
                inside_water.m_base.x, inside_brine.m_base.x, water_side.m_base.x, water_side.m_density,
                brine_side.m_base.x, brine_side.m_density, oil_composite.m_alpha, filtered_base,
                foreign_numerator_base));
    };

    PPR_UNIT_TEST (particle_surface_deferred_composite_premultiplies_once_and_guards_the_field) {
        // Two same-label splats with different sampled attributes: the stored Q/G
        // are weighted sums and the composite recovers weighted means, then
        // premultiplies exactly once. Nothing is shaded per splat.
        constexpr double weight_a = 0.6;
        constexpr double weight_b = 0.4;
        const Double3 base_a{0.8, 0.4, 0.2};
        const Double3 base_b{0.2, 0.4, 0.8};
        const Double3 normal_a{0.0, 0.0, 1.0};
        const Double3 normal_b{0.6, 0.0, 0.8};
        constexpr double alpha_a = 0.25;
        constexpr double alpha_b = 0.75;
        // The stored texel is the accumulation of both splats' own contributions.
        const Double3 mean_base{
            base_a.x * weight_a + base_b.x * weight_b, base_a.y * weight_a + base_b.y * weight_b,
            base_a.z * weight_a + base_b.z * weight_b};
        const Double3 mean_normal{
            normal_a.x * weight_a + normal_b.x * weight_b, normal_a.y * weight_a + normal_b.y * weight_b,
            normal_a.z * weight_a + normal_b.z * weight_b};
        const SurfaceTexel summed = surfaceTexel(
            11u, weight_a + weight_b, mean_base, mean_normal, weight_a * alpha_a + weight_b * alpha_b, true);
        const std::array<SurfaceTexel, 4u> taps{summed, summed, summed, summed};
        const auto reconstructed = densityReconstruct(taps, summed, 0.5, 0.5, true);
        PPR_TEST_ASSERT(reconstructed.m_valid);
        PPR_TEST_ASSERT(std::abs(reconstructed.m_density - 1.0) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(reconstructed.m_base.x - 0.56) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(reconstructed.m_base.z - 0.44) <= 1.0e-15);
        // The mean normal is renormalized, not summed raw:
        // 0.6 * 1.0 + 0.4 * 0.8 = 0.92 in z and 0.4 * 0.6 = 0.24 in x.
        const Double3 raw_normal{0.24, 0.0, 0.92};
        const double raw_length = std::sqrt(
            raw_normal.x * raw_normal.x + raw_normal.y * raw_normal.y + raw_normal.z * raw_normal.z);
        PPR_TEST_ASSERT(std::abs(reconstructed.m_normal.z - raw_normal.z / raw_length) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(reconstructed.m_normal.x - raw_normal.x / raw_length) <= 1.0e-15);
        // Mean alpha: 0.45, applied once by the composite as C*alpha. C is the
        // union max(B, F); fractional C now comes only from the marker's own ramp
        // (the body's B is binary), and this probe pins the premultiplication
        // arithmetic for any C.
        PPR_TEST_ASSERT(std::abs(reconstructed.m_alpha - 0.45) <= 1.0e-15);
        constexpr double coverage = 0.8;
        const SurfaceComposite composite = densityComposite(reconstructed, reconstructed.m_base, coverage, true);
        PPR_TEST_ASSERT(composite.m_visible);
        PPR_TEST_ASSERT(std::abs(composite.m_alpha - 0.36) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(composite.m_premultiplied.x - 0.56 * 0.36) <= 1.0e-15);
        // Premultiplying twice would halve it again; that is the defect this pins.
        PPR_TEST_ASSERT(std::abs(composite.m_premultiplied.x - 0.56 * 0.36 * 0.45) > 1.0e-3);

        // An opaque liquid ignores the stored alpha entirely.
        const SurfaceComposite opaque = densityComposite(reconstructed, reconstructed.m_base, coverage, false);
        PPR_TEST_ASSERT(std::abs(opaque.m_alpha - coverage) <= 1.0e-15);

        // Degenerate normal: the reconstructed vector falls back to the plane
        // normal instead of normalizing noise.
        const SurfaceTexel cancelled = surfaceTexel(11u, 1.0, {0.5, 0.5, 0.5}, {0.0, 0.0, 0.0}, 1.0, false);
        const std::array<SurfaceTexel, 4u> cancelled_taps{cancelled, cancelled, cancelled, cancelled};
        const auto cancelled_sample = densityReconstruct(cancelled_taps, cancelled, 0.5, 0.5, false);
        PPR_TEST_ASSERT(cancelled_sample.m_normal.x == 0.0 and cancelled_sample.m_normal.y == 0.0);
        PPR_TEST_ASSERT(cancelled_sample.m_normal.z == 1.0);

        // Empty-field divide guard and the negligible-coverage floor: both leave no
        // sample for the caller instead of a NaN or a defaulted visible colour.
        const SurfaceReconstruction absent{};
        PPR_TEST_ASSERT(not densityComposite(absent, {1.0, 1.0, 1.0}, 1.0, true).m_visible);
        SurfaceReconstruction tiny = reconstructed;
        tiny.m_density = kDensityEpsilon;
        PPR_TEST_ASSERT(not densityComposite(tiny, {1.0, 1.0, 1.0}, 1.0, true).m_visible);
        tiny.m_density = 2.0 * kDensityEpsilon;
        PPR_TEST_ASSERT(densityComposite(tiny, {1.0, 1.0, 1.0}, 1.0, true).m_visible);
        PPR_TEST_ASSERT(
            not densityComposite(reconstructed, reconstructed.m_base, kDensityCoverageFloor, true).m_visible);
        PPR_TEST_ASSERT(
            densityComposite(reconstructed, reconstructed.m_base, 2.0 * kDensityCoverageFloor, true).m_visible);

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_deferred D={:.9f} base=({:.6f},{:.6f},{:.6f}) "
                "normal=({:.6f},{:.6f},{:.6f}) alpha={:.6f} C={:.3f} premultiplied=({:.6f},{:.6f},{:.6f})",
                reconstructed.m_density, reconstructed.m_base.x, reconstructed.m_base.y, reconstructed.m_base.z,
                reconstructed.m_normal.x, reconstructed.m_normal.y, reconstructed.m_normal.z, reconstructed.m_alpha,
                coverage, composite.m_premultiplied.x, composite.m_premultiplied.y, composite.m_premultiplied.z));
    };

    PPR_UNIT_TEST (particle_surface_reconstruction_keeps_the_true_edge_coordinate) {
        // Review S2: the reconstruction must use the ACTUAL raster sample coordinate.
        // With a 4-texel field, a sample at x = W - 0.125 uses the cell
        // floor(x - .5) = W - 1 with fx = 0.375 and the tap at x = W as AIR; a clamp to
        // the last texel centre would use fx = 0 and hold the edge at that centre's
        // value, giving zero extension on three edges and a held edge on two.
        constexpr u32 extent = 4u;
        const Double3 plane{0.0, 0.0, 1.0};
        // Only the last row/column is labelled, so the edge tap set and weights are
        // observable in the density.
        std::vector<SurfaceTexel> field(std::size_t{extent} * extent);
        const auto set = [&field, &plane](const u32 x, const u32 y) {
            field[std::size_t{y} * extent + x] = surfaceTexel(11u, 1.0, {0.5, 0.5, 0.5}, plane, 1.0, false);
        };
        const auto tap = [&](const int x, const int y) {
            if (x < 0 or y < 0 or x >= int(extent) or y >= int(extent)) {
                return SurfaceTexel{};
            }

            return field[std::size_t(y) * extent + std::size_t(x)];
        };
        const auto sample = [&](const double sx, const double sy) {
            const int nearest_x = int(std::floor(sx));
            const int nearest_y = int(std::floor(sy));
            const SurfaceTexel nearest = tap(nearest_x, nearest_y);
            const int base_x = int(std::floor(sx - 0.5));
            const int base_y = int(std::floor(sy - 0.5));
            const std::array<SurfaceTexel, 4u> taps{
                tap(base_x, base_y), tap(base_x + 1, base_y), tap(base_x, base_y + 1), tap(base_x + 1, base_y + 1)};
            return densityReconstruct(taps, nearest, sx - 0.5 - double(base_x), sy - 0.5 - double(base_y), false);
        };

        // Right edge: the labelled texel at (W-1, 1) plus air at (W, 1).
        set(extent - 1u, 1u);
        const auto right = sample(double(extent) - 0.125, 1.5);
        PPR_TEST_ASSERT(right.m_valid and right.m_material == 11u);
        // fx = 0.375, fy = 0: the in-range tap carries 0.625 of the weight and the
        // outside tap is air (weight kept, value zero).
        PPR_TEST_ASSERT(std::abs(right.m_density - 0.625) <= 1.0e-15);
        // The clamped reconstruction (fx = 0) would read 1.0 here.
        PPR_TEST_ASSERT(std::abs(right.m_density - 1.0) > 0.3);

        // Left edge: symmetric, but the outside tap is at x = -1.
        std::fill(field.begin(), field.end(), SurfaceTexel{});
        set(0u, 1u);
        const auto left = sample(0.125, 1.5);
        PPR_TEST_ASSERT(left.m_valid and std::abs(left.m_density - 0.625) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(left.m_density - 1.0) > 0.3);

        // Bottom edge (image y runs down) and top edge.
        std::fill(field.begin(), field.end(), SurfaceTexel{});
        set(1u, extent - 1u);
        const auto bottom = sample(1.5, double(extent) - 0.125);
        PPR_TEST_ASSERT(bottom.m_valid and std::abs(bottom.m_density - 0.625) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(bottom.m_density - 1.0) > 0.3);

        std::fill(field.begin(), field.end(), SurfaceTexel{});
        set(1u, 0u);
        const auto top = sample(1.5, 0.125);
        PPR_TEST_ASSERT(top.m_valid and std::abs(top.m_density - 0.625) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(top.m_density - 1.0) > 0.3);

        // A sample outside the target has no nearest label, so the composite discards
        // instead of reading a clamped coordinate.
        PPR_TEST_ASSERT(not sample(double(extent), 1.5).m_valid);
        PPR_TEST_ASSERT(not sample(-0.25, 1.5).m_valid);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_edge right={:.6f} left={:.6f} bottom={:.6f} "
                "top={:.6f}",
                right.m_density, left.m_density, bottom.m_density, top.m_density));
    };

    PPR_UNIT_TEST (particle_surface_categorical_derivative_matches_a_finite_difference) {
        // Review: the ramp check had Z = 1 and Zx = Zy = 0, so it would pass if the
        // quotient correction were deleted. Use a mixed matching/foreign/air pattern
        // with nonzero Z derivatives and compare the analytic derivative of the
        // categorical density against a central finite difference of the same
        // reconstruction with the label selection held fixed.
        const Double3 plane{0.0, 0.0, 1.0};
        const SurfaceTexel own = surfaceTexel(11u, 0.7, {0.4, 0.5, 0.6}, plane, 0.8, false);
        const SurfaceTexel foreign = surfaceTexel(12u, 0.9, {0.9, 0.1, 0.2}, plane, 0.3, false);
        const std::array<SurfaceTexel, 4u> taps{own, foreign, own, SurfaceTexel{}};
        constexpr double fx = 0.3;
        constexpr double fy = 0.6;
        const auto centre = densityReconstruct(taps, own, fx, fy, false);
        PPR_TEST_ASSERT(centre.m_valid);

        // Z and its derivatives are nonzero here: one foreign tap drops weight, one
        // air tap keeps it.
        const double step = 1.0e-6;
        const auto plus_x = densityReconstruct(taps, own, fx + step, fy, false);
        const auto minus_x = densityReconstruct(taps, own, fx - step, fy, false);
        const auto plus_y = densityReconstruct(taps, own, fx, fy + step, false);
        const auto minus_y = densityReconstruct(taps, own, fx, fy - step, false);
        PPR_TEST_ASSERT(plus_x.m_valid and minus_x.m_valid and plus_y.m_valid and minus_y.m_valid);
        const double numeric_x = (plus_x.m_density - minus_x.m_density) / (2.0 * step);
        const double numeric_y = (plus_y.m_density - minus_y.m_density) / (2.0 * step);
        PPR_TEST_ASSERT(std::abs(numeric_x) > 0.1 and std::abs(numeric_y) > 1.0e-3);
        PPR_TEST_ASSERT(std::abs(centre.m_derivative_x - numeric_x) <= 1.0e-6);
        PPR_TEST_ASSERT(std::abs(centre.m_derivative_y - numeric_y) <= 1.0e-6);
        // Dropping the quotient correction (Ux.D/Z alone, -0.7/0.88 = -0.795) would
        // not match the finite difference.
        constexpr double uncorrected_x = -0.7 / 0.88;
        PPR_TEST_ASSERT(std::abs(centre.m_derivative_x - numeric_x) < std::abs(uncorrected_x - numeric_x));
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_derivative dDdx={:.9f} numeric={:.9f} "
                "dDdy={:.9f} numeric={:.9f} D={:.9f}",
                centre.m_derivative_x, numeric_x, centre.m_derivative_y, numeric_y, centre.m_density));
    };

    PPR_UNIT_TEST (particle_surface_terrain_exclusion_masks_each_quadrature_point) {
        // The same authoritative predicate masks each of the four quadrature
        // positions of one texel, at every stage: the label selection skips an
        // excluded point when it takes the minimum eligible rho^2, the attribute
        // accumulation skips it when it averages w, and the composite rechecks the
        // actual scene sample position. The field itself (Q.a / G.a) is what this
        // probe exercises, so it is independent of the retired (N, D, O) channels.
        //
        // For the neutral kernel the four offsets are all equidistant from the
        // texel centre (|offset| = sqrt(2)/4 pixel in each axis pair), so every
        // position contributes the same weight w_off and the identities below are
        // exact:
        //   masked(none)          = (1/4)*4*w_off = w_off
        //   masked(one excluded)  = (1/4)*3*w_off = 0.75*w_off   (all four equal)
        //   masked(all excluded)  = 0
        // The texel-centre weight is the plateau value, not w_off; the mask applies
        // to the quadrature positions, never to an interpolated centre.
        const DensityKernel neutral = densityKernel({1.0, 0.0}, 0.0, 0.0);
        constexpr double radius = 0.28209479177387814;
        // One pixel is chosen so a quadrature offset lands inside the ramp band
        // (2/3 < rho < 1) rather than on the plateau: rho = 0.35355/0.43046 =
        // 0.8213, w = 0.3399, strictly between zero and the plateau peak 0.6135.
        constexpr double pixel = 1.0;
        const double support = kDensitySurfaceRadiusScale * radius;
        const Double2 offset = densityQuadratureOffset(0u);
        const double w_offset = densityWeight({offset.x * pixel / support, offset.y * pixel / support}, neutral);
        const double centre_weight = densityWeight({0.0, 0.0}, neutral);
        PPR_TEST_ASSERT(w_offset > 0.0 and w_offset < centre_weight);

        const auto masked = [&](const std::array<bool, 4u> &excluded) {
            double weight = 0.0;
            for (u32 corner = 0u; corner < 4u; ++corner) {
                if (excluded[corner])
                    continue;
                const Double2 sample = densityQuadratureOffset(corner);
                weight += densityWeight({sample.x * pixel / support, sample.y * pixel / support}, neutral);
            }

            return 0.25 * weight;
        };

        const std::array<bool, 4u> none{false, false, false, false};
        const std::array<bool, 4u> all{true, true, true, true};
        PPR_TEST_ASSERT(std::abs(masked(none) - w_offset) <= 1.0e-15);
        PPR_TEST_ASSERT(std::abs(masked(all)) <= 1.0e-15);

        // Every quadrant is individually maskable, and the four single-exclusion
        // results are identical: the predicate is position-independent, so no
        // quadrant is privileged and none leaks past the mask.
        for (u32 corner = 0u; corner < 4u; ++corner) {
            std::array<bool, 4u> one{false, false, false, false};
            one[corner] = true;
            const double kept = masked(one);
            PPR_TEST_ASSERT(std::abs(kept - 0.75 * w_offset) <= 1.0e-15);
            PPR_TEST_ASSERT(std::abs(kept - masked(std::array<bool, 4u>{true, false, false, false})) <= 1.0e-15);
        }

        // A fully excluded splat contributes nothing, so its label can never be
        // selected (the selection has no eligible point and discards) and its
        // density can never be accumulated.
        PPR_TEST_ASSERT(masked(all) == 0.0 and densityOccupancy(masked(all)) == 0.0);
        // Two of four excluded keeps exactly half of the unmasked weight, which is
        // the same mask applied at two positions.
        PPR_TEST_ASSERT(std::abs(masked(std::array<bool, 4u>{true, true, false, false}) - 0.5 * w_offset) <= 1.0e-15);

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_terrain_mask none={:.12f} one_excluded={:.12f} "
                "all_excluded={:.12f} centre={:.12f}",
                masked(none), masked(std::array<bool, 4u>{true, false, false, false}), masked(all), centre_weight));

        const auto masked_solid = [&](const std::array<bool, 4u> &excluded) {
            double weight = 0.0;
            for (u32 corner = 0u; corner < 4u; ++corner) {
                if (excluded[corner]) {
                    continue;
                }

                const Double2 sample = densityQuadratureOffset(corner);
                const double rho = densitySolidRho({sample.x * pixel / support, sample.y * pixel / support});
                const double t = std::clamp((1.0 - rho) / kDensityBandFraction, 0.0, 1.0);
                weight += densityRamp(t) * kDensityAmplitudeSolid;
            }

            return 0.25 * weight;
        };

        const double solid = masked_solid(none);
        PPR_TEST_ASSERT(solid > 0.0 and solid <= kDensityAmplitudeSolid);
        PPR_TEST_ASSERT(masked_solid(all) == 0.0);
        for (u32 corner = 0u; corner < 4u; ++corner) {
            std::array<bool, 4u> one{};
            one[corner] = true;
            PPR_TEST_ASSERT(std::abs(masked_solid(one) - 0.75 * solid) <= 1.0e-15);
        }
    };

    // ------------------------------------------------------------------
    // screen-space particle density GPU fixture
    // ------------------------------------------------------------------
    // One reusable extension of the existing GridPass device fixture: it stages
    // one liquid material, one prepared publication and one chunk, encodes the
    // real density preparation and either the real per-sample composite or the
    // direct classes alone, then reads the density target and the composite back.
    // No new harness and no visual golden: every assertion below is numeric.

    // grid_particle_density.slang's minimum-presence marker, mirrored in the units
    // the shader uses: RESOLVED RASTER SAMPLES. makePresentationGrid derives
    // resolved = ceil(window/P) content pixels and raster = ceil(resolved/2), so one
    // raster sample is two content pixels and the design contract - stated in
    // CONTENT pixels - converts by that factor alone. The winner record's
    // +/-8-sample unorm offset range and its /65535 material encoding are unchanged.
    inline constexpr double kMarkerContentPixelsPerRasterSample = 2.0;
    inline constexpr double kMarkerCoreRadiusContentPx = 1.0;
    inline constexpr double kMarkerHalfCoverageRadiusContentPx = 1.5;
    inline constexpr double kMarkerOuterRadiusContentPx = 2.0;
    // 1.0 raster sample, 0.75 and 0.5: a 2-content-pixel opaque diameter, a
    // 3-content-pixel half-coverage diameter and a 4-content-pixel outer diameter.
    inline constexpr double kMarkerRadiusPx = kMarkerOuterRadiusContentPx / kMarkerContentPixelsPerRasterSample;
    inline constexpr double kMarkerHalfCoverageRadiusPx = kMarkerHalfCoverageRadiusContentPx /
                                                          kMarkerContentPixelsPerRasterSample;
    inline constexpr double kMarkerCoreRadiusPx = kMarkerCoreRadiusContentPx / kMarkerContentPixelsPerRasterSample;
    // kParticleMarkerQuadRadius: the coverage radius plus half a raster sample's
    // diagonal, the exact bound that keeps every sample with F > 0 represented.
    inline constexpr double kMarkerQuadRadiusPx = kMarkerRadiusPx + 0.7071067811865476;
    // grid_particle_density.slang's marker ENERGY, which lives in the winner record's
    // fourth channel: presence is not radiance, so a row whose projected reference
    // area is below one content pixel fades with that area instead of shading a
    // sub-pixel dot at full material radiance. The shader names the reference in
    // kParticleMarkerEnergyAreaContentPx2 and the projection in
    // particleMarkerReferenceAreaContentPx2; the mirror restates both.
    inline constexpr double kMarkerEnergyAreaContentPx2 = 1.0;

    // E = saturate(A_content_px2 / kMarkerEnergyAreaContentPx2), restated from
    // particleMarkerEnergy: zero area is zero energy and the reference and everything
    // above it is exactly one.
    [[nodiscard]] double markerEnergyAtAreaContentPx2(const double reference_area_content_px2) {
        return std::clamp(reference_area_content_px2 / kMarkerEnergyAreaContentPx2, 0.0, 1.0);
    }

    // The projected reference area V = pi r^2 in CONTENT pixels squared, restated from
    // particleMarkerReferenceAreaContentPx2: `pixel_world` is the world metres of one
    // RASTER sample, and one raster sample is kMarkerContentPixelsPerRasterSample
    // content pixels, so r_content = 2 r_m / pixel_world. The shader projects through
    // the fragment's own world-per-raster Jacobian instead of a per-draw pixel scale;
    // for these orthographic cohorts the two are the same number.
    [[nodiscard]] double markerReferenceAreaContentPx2(const double radius_m, const double pixel_world) {
        const double radius_content_px = kMarkerContentPixelsPerRasterSample * radius_m / pixel_world;
        return kPi * radius_content_px * radius_content_px;
    }

    struct DensityParticleSpec {
        double m_x_m{};
        double m_y_m{};
        double m_radius_m{0.28209479177387814};
        double m_temperature_k{300.0};

        // The row's own material id. Every distinct id the cohort publishes gets a
        // palette entry, so a cohort can exercise several admitted materials.
        u32 m_material{1u};
        float m_displacement_x{};
        float m_displacement_y{};
        bool m_enabled{true};
    };

    // Optional authored palette override for one material id: a non-constant
    // albedo (with its alpha), a signed normal map, the repeat/period authoring and
    // the palette-driven emission the deferred response reads from the label.
    struct DensityMaterialSpec {
        u32 m_material{1u};
        u32 m_albedo_image{0xffff'ffffu};
        u32 m_normal_image{0xffff'ffffu};
        u32 m_surface_image{0xffff'ffffu};
        bool m_repeat{false};
        float m_texture_period_m{1.0f};
        float m_normal_scale{1.0f};
        float m_roughness{1.0f};
        float m_ior{1.0f};
        float m_refraction_depth_m{};
        // Authored emission per channel, as plain floats. A `float3` member would be
        // an indeterminate read when a cohort omits the initializer: Mango's own
        // camera header warns that "bare `{}` does not reliably zero simd vectors",
        // so `float3 m_emissive_rgb{}` keeps whatever occupied those bytes. The stage
        // range-checks these three channels (0..1), so an omitted initializer would
        // fail staging at random, with only a generic invalid_argument to show. Plain
        // floats default to exactly zero, so an omitted channel means authored black.
        float m_emissive_r{};
        float m_emissive_g{};
        float m_emissive_b{};
        float m_emissive_strength{};
        float m_form_opacity{-1.0f};
        u32 m_color_rgba{0x0000'ffffu};
        bool m_solid{};
    };

    struct DensityCohortSpec {
        std::vector<DensityParticleSpec> m_particles{};
        // World metres across the raster. The whole cohorts share one cell metre.
        float m_world_extent_m{8.0f};
        u32 m_raster{256u};
        // Material 1 is optical when this is true; the explicit list below marks
        // any other material optical instead.
        bool m_optical{};
        std::vector<u32> m_optical_materials{};
        // Optional authored overrides keyed by material id, and the element images
        // they reference. Both are staged with the frame, so the splat path samples
        // a real non-constant texture through its seeded UV.
        std::vector<DensityMaterialSpec> m_materials{};
        std::vector<image::ImageAsset> m_images{};
        std::optional<std::array<float, 3u>> m_radiance{};
        std::optional<PresentationGrid> m_layer_grid{};
        // Rectangular raster height; zero means square (m_raster).
        u32 m_raster_height{};
        // Diagnostic staging for coverage-record cohorts; the default
        // textured/0 pair is the ordinary path every existing cohort uses.
        EGridDiagnosticMode m_diagnostic_mode{EGridDiagnosticMode::textured};
        u64 m_diagnostic_revision{};
        GridRenderTuning m_tuning{};

        // Subpixel camera translation in raster pixels (+x right, +y down).
        double m_camera_offset_px{};
        double m_camera_offset_y_px{};
        // Keep the 0.5 m particle layer inside the orthographic [0, 1) view range.
        float m_camera_z{-0.25f};
        // Submit prepared rows once without the surface passes before the
        // normal measured frames, and require the public draw to reject them.
        bool m_check_missing_surface{};
    };

    struct DensityFrameResult {
        std::vector<float> m_density{}; // Q.a per raster texel
        std::vector<u32> m_label{}; // Material ID from the low 12 bits of L.
        std::vector<std::array<float, 4u>> m_base{}; // Q per raster texel
        std::vector<std::array<float, 4u>> m_normal_alpha{}; // G per raster texel
        // The SMOOTHED field the composite reconstructs, read beside the
        // accumulation field so a probe can compare before and after the filter.
        std::vector<float> m_filtered_density{};
        std::vector<u32> m_filtered_label{};
        std::vector<float> m_filtered_front_depth{};
        std::vector<std::array<float, 4u>> m_filtered_base{};
        std::vector<std::array<float, 4u>> m_filtered_normal_alpha{};
        std::vector<std::array<float, 4u>> m_filtered_thermal{};
        // The minimum-presence winner record per raster texel, DECODED: .xy is the
        // nearest liquid particle's centre as an offset in pixels from that texel's
        // centre, .z is its material id and .w is its linear energy factor (one at or
        // above one content pixel of projected reference area, the area ratio below
        // it). Zero material is empty.
        std::vector<std::array<double, 4u>> m_marker{};
        std::vector<float> m_composite{}; // premultiplied RGBA per composite pixel
        std::vector<std::array<float, 4u>> m_layer_crop{};
        u32 m_raster{};
        // Composite height (equals m_raster for every square cohort) and the
        // crop origin the padded layer raster was read back with.
        u32 m_height{};
        int2 m_crop_origin{0, 0};
        u32 m_class_mask{};
        float m_pixel_world{};
        // The smoothing scale the frame actually used: its own raster samples per
        // world native cell and the loaded halo (the shared tile's clamped tap
        // count per axis).
        float m_samples_per_cell{};
        u32 m_halo{};
    };

    // E for one cohort frame and one row radius: the marker energy the shader writes
    // into that frame's winner records, restated from the frame's own projected area.
    [[nodiscard]] double markerEnergyForFrame(const DensityFrameResult &frame, const double radius_m) {
        return markerEnergyAtAreaContentPx2(markerReferenceAreaContentPx2(radius_m, double(frame.m_pixel_world)));
    }

    [[nodiscard]] DensityFrameResult readDensityFrame(
        rhi::IDevice &device, const GridPass::ParticleSurfaceTargetsForTest &targets, rhi::ITexture &composite,
        const DensityCohortSpec &spec, const int2 crop_origin = int2{0, 0}) {
        const u32 raster = composite.getDesc().size.width;
        const u32 height = composite.getDesc().size.height;
        DensityFrameResult result{};
        result.m_raster = raster;
        result.m_height = height;
        result.m_crop_origin = crop_origin;
        result.m_class_mask = targets.m_class_mask;
        result.m_pixel_world = targets.m_pixel_world;
        result.m_samples_per_cell = targets.m_samples_per_cell;
        result.m_halo = targets.m_halo;
        PPR_TEST_ASSERT(targets.m_label != nullptr and targets.m_base != nullptr and targets.m_normal != nullptr);
        PPR_TEST_ASSERT(
            targets.m_filtered_label != nullptr and
            targets.m_filtered_base != nullptr and
            targets.m_filtered_normal != nullptr);

        const TextureReadback label = readTexture(device, *targets.m_label);
        result.m_label.resize(std::size_t{raster} * height);
        for (u32 y = 0u; y < height; ++y) {
            for (u32 x = 0u; x < raster; ++x) {
                const auto *const words = reinterpret_cast<const u32 *>(
                    label.m_bytes.data() + std::size_t{y} * label.m_row_pitch + std::size_t{x} * 4u);
                result.m_label[std::size_t{y} * raster + x] = *words & 0xfffu;
            }
        }

        const auto read_half4 = [&](rhi::ITexture &texture, std::vector<std::array<float, 4u>> &into) {
            const TextureReadback readback = readTexture(device, texture);
            into.resize(std::size_t{raster} * height);
            for (u32 y = 0u; y < height; ++y) {
                for (u32 x = 0u; x < raster; ++x) {
                    const auto *const words = reinterpret_cast<const u16 *>(
                        readback.m_bytes.data() + std::size_t{y} * readback.m_row_pitch + std::size_t{x} * 8u);
                    for (u32 channel = 0u; channel < 4u; ++channel) {
                        into[std::size_t{y} * raster + x][channel] = halfToFloat(words[channel]);
                    }
                }
            }
        };

        read_half4(*targets.m_base, result.m_base);
        read_half4(*targets.m_normal, result.m_normal_alpha);
        result.m_density.resize(std::size_t{raster} * height);
        for (std::size_t texel = 0u; texel < result.m_density.size(); ++texel) {
            result.m_density[texel] = result.m_base[texel][3u];
        }

        // The smoothed bundle: the same three images after both passes.
        const TextureReadback filtered_label = readTexture(device, *targets.m_filtered_label);
        PPR_TEST_ASSERT(targets.m_filtered_front_depth != nullptr);
        const TextureReadback filtered_front = readTexture(device, *targets.m_filtered_front_depth);
        result.m_filtered_label.resize(std::size_t{raster} * height);
        result.m_filtered_front_depth.resize(result.m_filtered_label.size());
        for (u32 y = 0u; y < height; ++y) {
            for (u32 x = 0u; x < raster; ++x) {
                const auto *const words = reinterpret_cast<const u32 *>(
                    filtered_label.m_bytes.data() + std::size_t{y} * filtered_label.m_row_pitch + std::size_t{x} * 4u);
                const std::size_t index = std::size_t{y} * raster + x;
                result.m_filtered_label[index] = *words & 0xfffu;
                std::memcpy(
                    &result.m_filtered_front_depth[index],
                    filtered_front.m_bytes.data() + std::size_t{y} * filtered_front.m_row_pitch + std::size_t{x} * 4u,
                    sizeof(float));
            }
        }

        read_half4(*targets.m_filtered_base, result.m_filtered_base);
        read_half4(*targets.m_filtered_normal, result.m_filtered_normal_alpha);
        PPR_TEST_ASSERT(targets.m_filtered_thermal != nullptr);
        read_half4(*targets.m_filtered_thermal, result.m_filtered_thermal);
        result.m_filtered_density.resize(std::size_t{raster} * height);
        for (std::size_t texel = 0u; texel < result.m_filtered_density.size(); ++texel) {
            result.m_filtered_density[texel] = result.m_filtered_base[texel][3u];
        }

        // Inspect one winning row per pixel in these isolated marker cohorts.
        // The separate grid-pass probe verifies the four footprints with
        // different winners in the same pixel.
        PPR_TEST_ASSERT(targets.m_marker != nullptr);
        result.m_marker.resize(std::size_t{raster} * height);
        for (u32 sample = 0u; sample < 4u; ++sample) {
            const TextureReadback marker = readTexture(device, *targets.m_marker, sample);
            for (u32 y = 0u; y < height; ++y) {
                for (u32 x = 0u; x < raster; ++x) {
                    u32 selected{};
                    std::memcpy(
                        &selected,
                        marker.m_bytes.data() + std::size_t{y} * marker.m_row_pitch + std::size_t{x} * sizeof(selected),
                        sizeof(selected));
                    auto &record = result.m_marker[std::size_t{y} * raster + x];
                    if (selected == 0u or record[2u] != 0.0) {
                        continue;
                    }

                    PPR_TEST_ASSERT(selected <= spec.m_particles.size());
                    const auto &row = spec.m_particles[selected - 1u];
                    const double px = row.m_x_m / double(result.m_pixel_world) -
                                      spec.m_camera_offset_px +
                                      crop_origin.x;
                    const double py = double(spec.m_raster) -
                                      row.m_y_m / double(result.m_pixel_world) +
                                      spec.m_camera_offset_y_px +
                                      crop_origin.y;
                    record = {
                        px - (double(x) + 0.5), py - (double(y) + 0.5), double(row.m_material),
                        markerEnergyForFrame(result, row.m_radius_m)};
                }
            }
        }

        const TextureReadback composite_readback = readTexture(device, composite);
        result.m_composite.resize(std::size_t{raster} * height * 4u);
        for (u32 y = 0u; y < height; ++y) {
            for (u32 x = 0u; x < raster; ++x) {
                const auto *const words = reinterpret_cast<const u16 *>(
                    composite_readback.m_bytes.data() +
                    std::size_t{y} * composite_readback.m_row_pitch +
                    std::size_t{x} * 8u);
                for (u32 channel = 0u; channel < 4u; ++channel) {
                    result.m_composite[(std::size_t{y} * raster + x) * 4u + channel] = halfToFloat(words[channel]);
                }
            }
        }

        return result;
    }

    using DensityFrameTiming = std::array<double, 9u>;

    [[nodiscard]] std::vector<std::array<float, 4u>> resolveParticleCrop(
        Fixture &fixture, Renderer &renderer, rhi::ITexture &layer, const int2 extent, const int2 origin) {
        auto &device = fixture.device();
        shader::SharedModule module{};
        PPR_TEST_ASSERT(not fixture.m_shaders->loadModuleFromFile(
            std::filesystem::current_path() / "shaders" / "grid_particle_resolve.slang", "grid_particle_resolve",
            module.writeRef()));
        shader::ComPtr<slang::IEntryPoint> vertex{}, fragment{};
        PPR_TEST_ASSERT(not make_error_code(module->findEntryPointByName("vertexParticleResolve", vertex.writeRef())));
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
        color.format = rhi::Format::RGBA16Float;
        color.enableBlend = true;
        color.color = {rhi::BlendFactor::One, rhi::BlendFactor::InvSrcAlpha, rhi::BlendOp::Add};
        color.alpha = color.color;
        rhi::RenderPipelineDesc render{};
        render.program = program;
        render.targets = &color;
        render.targetCount = 1u;
        rhi::ComPtr<rhi::IRenderPipeline> pipeline{};
        PPR_TEST_ASSERT(not make_error_code(device.createRenderPipeline(render, pipeline.writeRef())));

        rhi::SamplerDesc sampling{};
        sampling.minFilter = rhi::TextureFilteringMode::Linear;
        sampling.magFilter = rhi::TextureFilteringMode::Linear;
        sampling.addressU = rhi::TextureAddressingMode::ClampToEdge;
        sampling.addressV = rhi::TextureAddressingMode::ClampToEdge;
        rhi::ComPtr<rhi::ISampler> sampler{};
        PPR_TEST_ASSERT(not make_error_code(device.createSampler(sampling, sampler.writeRef())));

        rhi::TextureDesc texture{};
        texture.size = {u32(extent.x), u32(extent.y), 1u};
        texture.format = color.format;
        texture.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::CopySource));
        texture.defaultState = rhi::ResourceState::RenderTarget;
        rhi::ComPtr<rhi::ITexture> target{};
        PPR_TEST_ASSERT(not make_error_code(device.createTexture(texture, nullptr, target.writeRef())));
        const auto layer_view = layer.getDefaultView();

        const auto draw = [&](const DrawContext &context) -> std::error_code {
            rhi::ShaderCursor cursor{context.m_pass.bindPipeline(pipeline)};
            PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_particle_layer"].setBinding(rhi::Binding(layer_view)));
            PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_particle_layer_sampler"].setBinding(rhi::Binding(sampler)));
            const std::array<i32, 2u> crop{origin.x, origin.y};
            PPR_RETURN_ERROR_ON_FAIL(GridPass, cursor["g_particle_crop_origin"].setData(crop.data(), sizeof(crop)));

            context.m_pass.draw({.vertexCount = 3u});
            return {};
        };
        const DrawSubmission submission{"particle visible crop", DrawCallback{draw}};
        const auto prepare = [&](const PreRenderContext &context) -> std::error_code {
            context.m_encoder.setTextureState(&layer, rhi::ResourceState::ShaderResource);
            return {};
        };
        PPR_TEST_ASSERT(not renderer.renderToTexture(
            *target, {submission}, ColorAttachmentOps{.m_clear_color = float4{0.0f, 0.0f, 0.0f, 0.0f}},
            PreRenderCallback{prepare}));
        PPR_TEST_ASSERT(not renderer.waitOnHost());

        const auto readback = readTexture(device, *target);
        std::vector<std::array<float, 4u>> pixels(static_cast<std::size_t>(extent.x) * u32(extent.y));
        for (u32 y = 0u; y < u32(extent.y); ++y) {
            const auto *const row = reinterpret_cast<const u16 *>(readback.m_bytes.data() + y * readback.m_row_pitch);
            for (u32 x = 0u; x < u32(extent.x); ++x) {
                auto &pixel = pixels[std::size_t{y} * u32(extent.x) + x];
                for (u32 channel = 0u; channel < 4u; ++channel) {
                    pixel[channel] = halfToFloat(row[x * 4u + channel]);
                }
            }
        }

        return pixels;
    }

    // Runs `frames` frames of one cohort and returns each frame's readback. A
    // `hold_after_first` run advances the shared live epoch after the first
    // accepted frame so the next preparation takes the retained-row hold path.
    // Timing runs skip intermediate readbacks and report warm samples only.
    [[nodiscard]] std::vector<DensityFrameResult> runDensityCohort(
        Fixture &fixture, const DensityCohortSpec &spec, const u32 frames, const bool hold_after_first = false,
        std::vector<DensityFrameTiming> *const timings = nullptr, const bool unaliased_reference = true) {
        std::vector<DensityFrameResult> results;
        Renderer renderer{};
        PPR_TEST_ASSERT(not renderer.initialize(*fixture.m_rhi));
        GridPass grid{};
        PPR_TEST_ASSERT(not grid.initialize(*fixture.m_rhi, *fixture.m_shaders, std::filesystem::current_path()));
        // The cohort copies the field textures to the host on both backends.
        grid.preserveParticleSelectionDepthForTest();
        if (unaliased_reference) {
            grid.preserveUnfilteredParticleFieldForTest();
        }

        PPR_DEFER {
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            PPR_TEST_ASSERT(not grid.shutdown());
            PPR_TEST_ASSERT(not renderer.shutdown());
        };

        auto &device = fixture.device();
        const u32 raster = spec.m_raster;
        const u32 raster_height = spec.m_raster_height != 0u ? spec.m_raster_height : raster;
        const bool time_layer = timings != nullptr and std::getenv("PPR_TEST_PARTICLE_LAYER_TIMING") != nullptr;
        const bool draw_layer = time_layer or spec.m_layer_grid.has_value();
        rhi::ComPtr<rhi::IQueryPool> queries;
        if (timings != nullptr) {
            rhi::QueryPoolDesc description{};
            description.type = rhi::QueryType::Timestamp;
            description.count = 12u;
            PPR_TEST_ASSERT(not make_error_code(device.createQueryPool(description, queries.writeRef())));
            PPR_TEST_ASSERT(not grid.setParticleTimingQueriesForTest(queries, renderer.completedFenceValue()));
        }

        // One palette entry per distinct material the cohort publishes, so a
        // cohort can stage several admitted liquids of one class or of both
        // classes. Material 1 always exists: the empty-lane case still needs a
        // publication that carries the admitted phase.
        std::vector<u32> material_ids{1u};
        for (const DensityParticleSpec &particle: spec.m_particles) {
            if (std::ranges::find(material_ids, particle.m_material) == material_ids.end())
                material_ids.push_back(particle.m_material);
        }

        const auto is_optical_material = [&spec](const u32 material) {
            if (material == 1u and spec.m_optical)
                return true;
            return std::ranges::find(spec.m_optical_materials, material) != spec.m_optical_materials.end();
        };

        GridStagedFrame stage{};
        stage.m_world_edge = WorldLightingPass::kWorldEdge;
        stage.m_diagnostic_mode = spec.m_diagnostic_mode;
        stage.m_diagnostic_revision = spec.m_diagnostic_revision;
        stage.m_cell_size_m = 1.0f;
        // The chord and clipping oracles below are calibrated to a 1 m
        // visual slab. Resident particle volume is already in cell units.
        stage.m_reference_thickness_m = 2.0f;

        // A cohort that names a texture it did not stage is a fixture defect: the
        // stage's admission gate rejects it with nothing but the gate's source line.
        // Name the offending reference here instead. 0xffffffff means "no texture".
        for (const DensityMaterialSpec &material: spec.m_materials) {
            const auto staged = [&spec](
                                    const u32 index) { return index == 0xffff'ffffu or index < spec.m_images.size(); };
            PPR_TEST_ASSERT(
                staged(material.m_albedo_image) and
                staged(material.m_normal_image) and
                staged(material.m_surface_image));

            // The same reasoning for authored emission: the gate range-checks each
            // channel to 0..1, so an out-of-range or non-finite spec is a fixture
            // defect. Print the offender with its numbers before asserting.
            const std::array<float, 3u> emissive{material.m_emissive_r, material.m_emissive_g, material.m_emissive_b};
            bool emission_in_range = true;
            for (const float channel: emissive) {
                emission_in_range = emission_in_range and
                                    std::isfinite(channel) and
                                    channel >= 0.0f and
                                    channel <= 1.0f;
            }

            if (not emission_in_range) {
                std::println(
                    std::cerr,
                    "WORLD_LIGHTING_MATERIAL density_cohort_bad_emission material={} emissive=({},{},{}) "
                    "strength={}",
                    material.m_material, emissive[0u], emissive[1u], emissive[2u], material.m_emissive_strength);
            }

            PPR_TEST_ASSERT(emission_in_range);
        }

        for (const u32 material: material_ids) {
            GridTerrainVisual visual{};
            visual.m_material_id = material;
            // Distinct authored tints per material (so a wrongly shared or
            // fallback albedo binding cannot pass a colour comparison), and an
            // authored 0x80 alpha byte on the optical materials so a reconstructed
            // optical sample is distinguishable from an opaque one.
            const u32 red = (material * 53u) & 0xffu;
            visual.m_color_rgba = (red << 24u) | (is_optical_material(material) ? 0x0000'0080u : 0x0000'00ffu);
            visual.m_ior = 1.0f;
            visual.m_opacity = 1.0f;
            visual.m_texture_period_m = 1.0f;
            visual.m_surface_flags = kGridSurfaceParticleLiquid |
                                     (is_optical_material(material) ? kGridSurfaceOpticalBlend : 0u);

            // Optional authored override: element albedo/normal descriptors,
            // repeat mode, period, normal scale, palette emission and tint.
            const auto authored = std::ranges::find(spec.m_materials, material, &DensityMaterialSpec::m_material);
            if (authored != spec.m_materials.end()) {
                visual.m_color_rgba = authored->m_color_rgba;
                visual.m_texture_index = authored->m_albedo_image;
                visual.m_normal_texture_index = authored->m_normal_image;
                visual.m_surface_texture_index = authored->m_surface_image;
                visual.m_texture_period_m = authored->m_texture_period_m;
                visual.m_normal_scale = authored->m_normal_scale;
                visual.m_roughness = authored->m_roughness;
                visual.m_ior = authored->m_ior;
                visual.m_refraction_depth_m = authored->m_refraction_depth_m;
                visual.m_emissive_rgb[0u] = authored->m_emissive_r;
                visual.m_emissive_rgb[1u] = authored->m_emissive_g;
                visual.m_emissive_rgb[2u] = authored->m_emissive_b;
                visual.m_emissive_strength = authored->m_emissive_strength;
                if (authored->m_repeat) {
                    visual.m_surface_flags |= kGridSurfaceTextureRepeat;
                }

                if (authored->m_solid) {
                    visual.m_surface_flags &= ~kGridSurfaceParticleLiquid;
                    visual.m_surface_flags |= kGridSurfaceParticleSolid;
                }

                if (authored->m_form_opacity >= 0.0f) {
                    visual.m_surface_flags |= kGridSurfaceParticleForm;
                    visual.m_particle_opacity = authored->m_form_opacity;
                }
            }

            stage.m_terrain_visuals.push_back(visual);
        }
        for (const image::ImageAsset &image: spec.m_images) {
            stage.m_terrain_images.push_back(image);
        }
        // An image-bearing cohort must also stage the world background. The image
        // inventory is uploaded and sealed only by the background preparation's
        // `prepareTerrainVisuals_` budget (256 images); the particle preparation and
        // the surface binder both run that step with a zero budget and can only reuse
        // a sealed inventory, so without the background the cohort's first frame
        // fails with `operation_in_progress` before it draws anything. The four
        // layers are the pattern the palette probes in this file use: one opaque
        // white layer and three fully transparent upper layers, all on image 0.
        if (not spec.m_images.empty()) {
            stage.m_has_background = true;
            for (u32 layer = 0u; layer < 4u; ++layer) {
                stage.m_background_layers[layer] = GridBackgroundLayer{
                    .m_texture_index = 0u,
                    .m_order = layer,
                    .m_color_rgba = layer == 0u ? 0xffff'ffffu : 0xffff'ff00u,
                    .m_repeat_period_m = 8.0f,
                    .m_parallax_factor = 0.0f};
            }
        }

        stage.m_tiles.push_back(
            GridTileSubmission{.m_dirty_mask = 1u, .m_tile_range = {0, 0, 128, 128}, .m_chunk_id = 0u});

        const std::size_t count = spec.m_particles.size();
        std::vector<GridParticleMetadataRow> rows(count);
        std::vector<std::array<float, 18u>> hot(std::max<std::size_t>(count, 1u));
        std::vector<std::array<float, 7u>> cold(std::max<std::size_t>(count, 1u));
        for (std::size_t row = 0u; row < count; ++row) {
            const auto &particle = spec.m_particles[row];
            rows[row].m_id_low = static_cast<u32>(row) + 1u;
            rows[row].m_source_row = static_cast<u32>(row);
            const auto packed_temperature = lighting::packCell(
                static_cast<u16>(particle.m_material), particle.m_temperature_k);
            PPR_TEST_ASSERT(packed_temperature.has_value());
            rows[row].m_material_temperature = *packed_temperature;
            // The pack validator admits a committed row only with a finite,
            // positive presentation radius; the fixture publishes the physical
            // radius the kernel uses.
            rows[row].m_radius = static_cast<float>(particle.m_radius_m);
            // One native cell per metre; the published hot position is in native
            // cells with the shared origin of three.
            hot[row][0u] = static_cast<float>(particle.m_x_m) + 3.0f;
            hot[row][1u] = static_cast<float>(particle.m_y_m) + 3.0f;
            hot[row][2u] = particle.m_displacement_x;
            hot[row][3u] = particle.m_displacement_y;
            hot[row][15u] = particle.m_enabled ? 1.0f : 0.0f;
            cold[row][0u] = 2.0f;
            cold[row][1u] = static_cast<float>(std::numbers::pi * particle.m_radius_m * particle.m_radius_m);
            cold[row][2u] = 1.0f;
        }

        const auto metadata = prepareGridParticleMetadata(
            device, rows, count == 0u ? 0u : safe_narrowing(count), 1.0, 1u);
        PPR_TEST_ASSERT(metadata.has_value());
        GridParticleGpuView view{};
        view.m_numerical = makeBuffer(
            device, hot.size() * sizeof(std::array<float, 18u>), sizeof(std::array<float, 18u>), hot.data());
        view.m_readonly = makeBuffer(
            device, cold.size() * sizeof(std::array<float, 7u>), sizeof(std::array<float, 7u>), cold.data());
        view.m_metadata = *metadata;
        const auto live_epoch = std::make_shared<std::atomic<u64>>(1u);
        view.m_live_epoch = live_epoch;
        view.m_world = grid.activeWorldIdentity();
        view.m_origin = 3.0;
        view.m_device_epoch = 1u;
        view.m_publication = 1u;
        view.m_terrain_revision = 1u;
        view.m_joint_tick = 1u;
        stage.m_gpu_particles = view;
        // The stage's admission gate logs only its own source line, so a rejected
        // fixture is undiagnosable from the failure alone. Report the code plus the
        // whole staged inventory first, then assert.
        const std::error_code staged_frame = grid.applyStagedFrame(stage);
        if (staged_frame) {
            std::string record = std::format(
                "WORLD_LIGHTING_MATERIAL density_stage_rejected code={} category={} message={} visuals={} "
                "images={} tiles={} rows={} background={} cell_m={:.6f} edge={} boundary={}",
                staged_frame.value(), staged_frame.category().name(), staged_frame.message(),
                stage.m_terrain_visuals.size(), stage.m_terrain_images.size(), stage.m_tiles.size(), count,
                stage.m_has_background, double(stage.m_cell_size_m), stage.m_world_edge, stage.m_boundary_material_id);
            for (const GridTerrainVisual &visual: stage.m_terrain_visuals) {
                record += std::format(
                    " visual[id={} flags={} albedo={} normal={} period={:.4f} metallic={:.4f} roughness={:.4f} "
                    "opacity={:.4f} ior={:.4f} normal_scale={:.4f} refraction={:.4f} emissive=({:.4f},{:.4f},{:.4f}) "
                    "strength={:.4f} transport={}]",
                    visual.m_material_id, visual.m_surface_flags, visual.m_texture_index, visual.m_normal_texture_index,
                    double(visual.m_texture_period_m), double(visual.m_metallic), double(visual.m_roughness),
                    double(visual.m_opacity), double(visual.m_ior), double(visual.m_normal_scale),
                    double(visual.m_refraction_depth_m), double(visual.m_emissive_rgb[0u]),
                    double(visual.m_emissive_rgb[1u]), double(visual.m_emissive_rgb[2u]),
                    double(visual.m_emissive_strength), visual.m_transport_model);
            }

            for (const image::ImageAsset &image: stage.m_terrain_images) {
                record += std::format(
                    " image[extent={}x{} mips={} format={} srgb={} block={} materialized={} bytes={}]", image.m_width,
                    image.m_height, image.m_mip_count, static_cast<u32>(image.m_format), image.m_is_srgb,
                    image.m_is_block, image.m_storage.isMaterialized(), image.m_storage.getBufferData().size());
            }

            for (const GridBackgroundLayer &layer: stage.m_background_layers) {
                record += std::format(
                    " layer[order={} texture={} rgba={:#x} period={:.4f} parallax={:.4f}]", layer.m_order,
                    layer.m_texture_index, layer.m_color_rgba, double(layer.m_repeat_period_m),
                    double(layer.m_parallax_factor));
            }

            // The helper has no test-log sink of its own (the harness gives `_` to the
            // test body), so the record goes to the captured diagnostic stream.
            std::println(std::cerr, "{}", record);
        }

        PPR_TEST_ASSERT(not staged_frame);
        PPR_TEST_ASSERT(not grid.applyGpuParticleView(view));

        if (spec.m_radiance) {
            const auto &rgb = *spec.m_radiance;
            const auto ch = lighting::packCH(uniformCH(float3{rgb[0u], rgb[1u], rgb[2u]}));
            PPR_TEST_ASSERT(ch.has_value());

            const Array<u32> empty_cells(static_cast<std::size_t>(WorldLightingPass::kCellCount), 0u);
            const Array<lighting::PackedCH> fine_ch(lighting::kFineCHRecordCount, *ch);
            auto resolved = makeBuffer(device, empty_cells.size() * sizeof(u32), sizeof(u32), empty_cells.data());
            PPR_TEST_ASSERT(not DisplayCHTest::set(grid, device, std::move(resolved), fine_ch));
        }

        CameraModel model{};
        model.m_camera_mode = ECameraProjection::orthographic;
        model.m_origin = float3{0.0f, 0.0f, spec.m_camera_z};
        model.m_ortho_scale = spec.m_world_extent_m / static_cast<float>(raster);
        Camera camera{ECameraProjection::orthographic};
        camera.updateModel(
            TimeSpan{}, model, Viewport{PixelRect{0, 0, static_cast<int>(raster), static_cast<int>(raster_height)}});
        const float vertical_extent = spec.m_world_extent_m * float(raster_height) / float(raster);
        const float3 centre{spec.m_world_extent_m * 0.5f, vertical_extent * 0.5f, spec.m_camera_z};
        model.m_origin = centre -
                         camera.getRight() * (spec.m_world_extent_m * 0.5f) -
                         camera.getUp() * (vertical_extent * 0.5f);
        // A +x camera shift moves the rendered field left in the image.
        model.m_origin = model.m_origin +
                         camera.getRight() * static_cast<float>(spec.m_camera_offset_px) * model.m_ortho_scale;
        model.m_origin += camera.getUp() * static_cast<float>(spec.m_camera_offset_y_px) * model.m_ortho_scale;
        camera.updateModel(
            TimeSpan{}, model, Viewport{PixelRect{0, 0, static_cast<int>(raster), static_cast<int>(raster_height)}});
        auto snapshot = camera.getSnapshot();
        snapshot.m_has_camera_cut = false;
        std::optional<GridPass::ParticleLayerRaster> layer_raster;
        if (spec.m_layer_grid) {
            const auto &picture = *spec.m_layer_grid;
            model.m_ortho_scale /= 2.0f * float(picture.m_pixel_scale);
            camera.updateModel(TimeSpan{}, model, Viewport{PixelRect{0, 0, picture.m_window.x, picture.m_window.y}});
            const auto guarded = grid.particleLayerRaster(camera.getSnapshot(), picture);
            PPR_TEST_ASSERT(guarded.has_value());
            layer_raster = *guarded;
        } else if (time_layer) {
            const int window_extent = static_cast<int>(2u * raster);
            const auto checked_grid = makePresentationGrid(int2{window_extent, window_extent}, 1u);
            PPR_TEST_ASSERT(checked_grid.has_value());

            snapshot.m_viewport_size = float2{float(window_extent), float(window_extent)};
            snapshot.m_ortho_scale *= 0.5f;
            const auto guarded = grid.particleLayerRaster(snapshot, *checked_grid);
            PPR_TEST_ASSERT(guarded.has_value());
            layer_raster = *guarded;
        }

        u32 field_width = raster;
        u32 field_height = raster_height;
        if (layer_raster) {
            snapshot = layer_raster->m_camera;
            field_width = u32(layer_raster->m_extent.x);
            field_height = u32(layer_raster->m_extent.y);
        }

        // Production-shaped scene target for the composite: 4x RGBA16F colour
        // with a 1x resolve, plus a 4x D32Float depth attachment. The composite
        // entry is per-sample (SV_SampleIndex / EvaluateAttributeAtSample) and the
        // production contract is the main scene's 4x + depth signature, so a 1x
        // depth-less target cannot express it. The accumulation keeps its own
        // explicit 1-sample, depth-less signature inside the prepare callback.
        const u32 scene_sample_quality = fixture.m_rhi->sceneMsaa4Capabilities().m_sample_quality;
        const auto make_color_target = [&](const u32 sample_count, const char *const label) {
            rhi::TextureDesc description{};
            description.type = sample_count > 1u ? rhi::TextureType::Texture2DMS : rhi::TextureType::Texture2D;
            description.size = {.width = field_width, .height = field_height, .depth = 1u};
            description.arrayLength = 1u;
            description.mipCount = 1u;
            description.format = rhi::Format::RGBA16Float;
            description.sampleCount = sample_count;
            description.sampleQuality = sample_count == 4u ? scene_sample_quality : 0u;
            description.memoryType = rhi::MemoryType::DeviceLocal;
            description.usage = static_cast<rhi::TextureUsage>(
                static_cast<u32>(rhi::TextureUsage::RenderTarget) | static_cast<u32>(rhi::TextureUsage::CopySource));
            if (spec.m_layer_grid and sample_count == 1u) {
                description.usage = static_cast<rhi::TextureUsage>(
                    static_cast<u32>(description.usage) | static_cast<u32>(rhi::TextureUsage::ShaderResource));
            }
            description.defaultState = rhi::ResourceState::RenderTarget;
            description.label = label;
            rhi::ComPtr<rhi::ITexture> texture{};
            PPR_TEST_ASSERT(not make_error_code(device.createTexture(description, nullptr, texture.writeRef())));
            return texture;
        };

        rhi::ComPtr<rhi::ITexture> scene_color = make_color_target(4u, "grid particle density scene colour 4x");
        rhi::ComPtr<rhi::ITexture> scene_resolve = make_color_target(1u, "grid particle density scene resolve 1x");

        rhi::TextureDesc depth_description{};
        depth_description.type = rhi::TextureType::Texture2DMS;
        depth_description.size = {.width = field_width, .height = field_height, .depth = 1u};
        depth_description.arrayLength = 1u;
        depth_description.mipCount = 1u;
        depth_description.format = rhi::Format::D32Float;
        depth_description.sampleCount = 4u;
        depth_description.sampleQuality = scene_sample_quality;
        depth_description.memoryType = rhi::MemoryType::DeviceLocal;
        depth_description.usage = rhi::TextureUsage::DepthStencil;
        if (draw_layer) {
            depth_description.usage = static_cast<rhi::TextureUsage>(
                static_cast<u32>(depth_description.usage) | static_cast<u32>(rhi::TextureUsage::ShaderResource));
        }
        depth_description.defaultState = rhi::ResourceState::DepthWrite;
        depth_description.label = "grid particle density scene depth 4x";
        rhi::ComPtr<rhi::ITexture> scene_depth{};
        PPR_TEST_ASSERT(not make_error_code(device.createTexture(depth_description, nullptr, scene_depth.writeRef())));

        // Pin the target shapes the fixture claims to exercise.
        PPR_TEST_ASSERT(scene_color->getDesc().sampleCount == 4u);
        PPR_TEST_ASSERT(scene_resolve->getDesc().sampleCount == 1u);
        PPR_TEST_ASSERT(scene_depth->getDesc().sampleCount == 4u);
        PPR_TEST_ASSERT(scene_depth->getDesc().format == rhi::Format::D32Float);

        const rhi::ComPtr<rhi::ITextureView> scene_color_view = scene_color->getDefaultView();
        const rhi::ComPtr<rhi::ITextureView> scene_resolve_view = scene_resolve->getDefaultView();
        const rhi::ComPtr<rhi::ITextureView> scene_depth_view = scene_depth->getDefaultView();
        PPR_TEST_ASSERT(
            scene_color_view.get() != nullptr and
            scene_resolve_view.get() != nullptr and
            scene_depth_view.get() != nullptr);

        const auto viewport = rhi::Viewport::fromSize(float(field_width), float(field_height));
        const auto scissor = rhi::ScissorRect::fromSize(field_width, field_height);

        const u32 missing_frames = spec.m_check_missing_surface ? 1u : 0u;
        for (u32 frame = 0u; frame < frames + missing_frames; ++frame) {
            const bool missing_surface = frame < missing_frames;
            if (hold_after_first and frame == missing_frames + 1u) {
                // The solver bumped its live epoch: the retained publication is
                // no longer current, so this frame must present its own rows.
                live_epoch->fetch_add(1u, std::memory_order_release);
            }

            PPR_TEST_ASSERT(not grid.update(
                TimeSpan{}, snapshot, false, float2{1.0f, 1.0f}, 0u, float3{zero_v}, std::nullopt, spec.m_tuning));
            if (queries) {
                PPR_TEST_ASSERT(not make_error_code(queries->reset(0u, 12u)));
            }

            rhi::RenderPassDepthStencilAttachment depth_attachment{};
            depth_attachment.view = scene_depth_view.get();
            depth_attachment.depthLoadOp = rhi::LoadOp::Clear;
            depth_attachment.depthStoreOp = rhi::StoreOp::Store;
            depth_attachment.depthClearValue = 1.0f;

            const auto prepare = [&](const PreRenderContext &context) -> std::error_code {
                PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.prepareBackgroundInputs(context, snapshot, viewport, scissor));
                PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.prepareBackground(context, snapshot, viewport, scissor));
                PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.prepareGpuParticles(context));
                if (missing_surface) {
                    return {};
                }

                if (draw_layer) {
                    // Matched visibility with no geometry, for the same dense
                    // unobstructed cohort the in-scene cost fixture uses.
                    context.m_encoder.setTextureState(scene_depth, rhi::ResourceState::DepthWrite);
                    rhi::RenderPassDesc visibility{};
                    visibility.depthStencilAttachment = &depth_attachment;
                    auto *const pass = context.m_encoder.beginRenderPass(visibility);
                    PPR_TEST_ASSERT(pass != nullptr);
                    pass->end();
                    context.m_encoder.setTextureState(scene_depth, rhi::ResourceState::ShaderResource);
                }

                if (queries) {
                    context.m_encoder.writeTimestamp(queries, 8u);
                }

                return layer_raster ? grid.prepareParticleSurfaceLayer(context, *layer_raster)
                                    : grid.prepareParticleSurface(context, snapshot, viewport, scissor);
            };

            std::error_code missing_surface_error{};
            const auto draw = [&](const DrawContext &context) -> std::error_code {
                if (missing_surface) {
                    // Settle the prepared row upload normally; only the draw
                    // result is the expected failure under test.
                    PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.render(context));
                    missing_surface_error = grid.renderSolidLiquidParticles(context);
                    return {};
                }

                if (draw_layer) {
                    if (queries) {
                        context.m_pass.writeTimestamp(queries, 10u);
                    }
                    PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.renderParticleSurfaceLayer(context, *scene_depth_view));
                } else {
                    PPR_RETURN_ERROR_ON_FAIL(GridPass, grid.renderSolidLiquidParticles(context));
                }

                if (queries) {
                    context.m_pass.writeTimestamp(queries, 11u);
                }

                return {};
            };
            DrawSubmission submission{"grid particle density fixture", DrawCallback{draw}};
            submission.m_viewport = viewport;
            submission.m_scissor = scissor;

            rhi::RenderPassColorAttachment color_attachment{};
            color_attachment.view = scene_color_view.get();
            color_attachment.resolveTarget = scene_resolve_view.get();
            color_attachment.loadOp = rhi::LoadOp::Clear;
            color_attachment.storeOp = rhi::StoreOp::Store;
            for (float &component: color_attachment.clearValue)
                component = 0.0f;

            const auto cpu_start = std::chrono::steady_clock::now();
            PPR_TEST_ASSERT(not renderer.render(
                string_literal{std::in_place, "grid particle density fixture"},
                rhi::RenderPassDesc{
                    .colorAttachments = &color_attachment,
                    .colorAttachmentCount = 1u,
                    .depthStencilAttachment = draw_layer ? nullptr : &depth_attachment,
                },
                {submission}, PreRenderCallback{prepare}));
            const double cpu_ms =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - cpu_start).count();
            grid.notifyFrameSubmitted(renderer.lastSubmittedFenceValue());
            PPR_TEST_ASSERT(not renderer.waitOnHost());
            if (queries and frame >= 3u) {
                PPR_TEST_ASSERT(not renderer.retireCompletedFrames());
                const auto gpu = renderer.lastGpuFrameTiming();
                PPR_TEST_ASSERT(gpu and gpu->m_submission == renderer.lastSubmittedFenceValue());

                std::array<u64, 12u> ticks{};
                for (const u32 index: {8u, 7u, 3u, 2u, 5u, 6u, 10u, 4u, 11u}) {
                    PPR_TEST_ASSERT(not make_error_code(queries->getResult(index, 1u, &ticks[index])));
                }

                const double hz = static_cast<double>(device.getInfo().timestampFrequency);
                PPR_TEST_ASSERT(hz > 0.0);
                const auto duration = [&](const u32 begin, const u32 end) {
                    PPR_TEST_ASSERT(ticks[end] >= ticks[begin]);
                    return 1000.0 * static_cast<double>(ticks[end] - ticks[begin]) / hz;
                };
                timings->push_back(
                    {duration(8u, 7u), duration(7u, 3u), duration(3u, 2u), duration(2u, 5u), duration(5u, 6u),
                        duration(10u, 4u), duration(10u, 11u), static_cast<double>(gpu->m_milliseconds), cpu_ms});
            }

            if (missing_surface) {
                PPR_TEST_ASSERT(missing_surface_error == std::errc::operation_not_permitted);
                continue;
            }

            // The resolve target is the 1x image the pass writes at end-of-pass;
            // the readback samples that resolved texel, never the 4x surface.
            if (not queries or frame + 1u == frames) {
                const int2 origin = layer_raster ? layer_raster->m_crop_origin : int2{0, 0};
                results.push_back(
                    readDensityFrame(device, grid.particleSurfaceTargetsForTest(), *scene_resolve, spec, origin));
                if (spec.m_layer_grid) {
                    results.back().m_layer_crop = resolveParticleCrop(
                        fixture, renderer, *scene_resolve, spec.m_layer_grid->m_resolved, origin);
                }
            }
        }

        return results;
    }

    // ------------------------------------------------------------------
    // frozen-row particle coverage harness (Task 3A)
    // ------------------------------------------------------------------
    // Captures the Task 2 particle_coverage record through the one pinned
    // path: renderParticleSurfaceLayer (blend-disabled layer-replace) into
    // the fixture's 4x RGBA16Float scene target. Per-sample MSAA readback
    // does not exist in this RHI (readTexture on the MSAA target returns
    // zeros for every sample index; verified against a healthy resolve),
    // so the debug shader writes footprint sample 0's record scaled by
    // four and the resolve average reproduces that one sample's record
    // exactly; decoding reads the resolve as that sample-0 record. This
    // does not exercise the production P1 single-sample entry's averaging.
    // Frozen rows are Task 1 .pprbasin GpuParticle
    // records fed through the fixture's DensityParticleSpec conversion;
    // solver cells are fixture metres 1:1. The Task 1 shell terrain is NOT
    // staged (cohorts stage tiles+particles only, no terrain-cell uploads),
    // so the 2-cell shell wall band is excluded from every ROI analytically
    // using the Task 1 shell geometry (96x80, two-cell walls, interior
    // x in [2,94), floor top at world y=3, terrain origin y=1).

    struct BasinSnapshotHeader {
        std::array<char, 8u> m_magic{};
        u32 m_version{}, m_tick{}, m_source_family{}, m_width_cells{}, m_height_cells{};
        u32 m_subdivision{}, m_particle_count{}, m_particle_row_size{}, m_law_probe{};
        float m_terrain_origin_x{}, m_terrain_origin_y{};
    };
    static_assert(sizeof(BasinSnapshotHeader) == 52u);
    static_assert(sizeof(matter::GpuParticle) == 96u);

    struct FrozenBasin {
        BasinSnapshotHeader m_header{};
        std::vector<matter::GpuParticle> m_rows{};
        u64 m_content_hash{};
    };

    [[nodiscard]] u64 fnv1a64(const std::span<const std::byte> bytes) noexcept {
        u64 hash = 14695981039346656037ull;
        for (const std::byte byte: bytes) {
            hash ^= std::to_integer<u64>(byte);
            hash *= 1099511628211ull;
        }

        return hash;
    }

    // Build root = nearest ancestor of the working directory holding a
    // CMakeCache.txt; empty when none is found.
    [[nodiscard]] std::filesystem::path basinBuildRoot() {
        std::filesystem::path dir = std::filesystem::current_path();
        for (u32 depth = 0u; depth < 8u; ++depth) {
            std::error_code ec;
            if (std::filesystem::exists(dir / "CMakeCache.txt", ec)) {
                return dir;
            }
            if (not dir.has_parent_path() or dir.parent_path() == dir) {
                break;
            }
            dir = dir.parent_path();
        }

        return {};
    }

    // Loads one Task 1 snapshot. Absence is a loud failure naming the exact
    // generating command; there is no silent skip.
    [[nodiscard]] FrozenBasin loadFrozenBasinSnapshot(const std::string_view file_name) {
        const std::filesystem::path build_root = basinBuildRoot();
        std::vector<std::filesystem::path> candidates{
            std::filesystem::current_path() / "particle_basin_snapshots" / file_name};
        if (not build_root.empty()) {
            candidates.push_back(build_root / "lib/engine/tests/app/particle_basin_snapshots" / file_name);
        }

        std::filesystem::path path;
        for (const std::filesystem::path &candidate: candidates) {
            if (std::filesystem::exists(candidate)) {
                path = candidate;
                break;
            }
        }

        if (path.empty()) {
            const std::string root_text = build_root.empty() ? std::string{"."} : build_root.generic_string();
            std::string tried;
            for (const std::filesystem::path &candidate: candidates) {
                tried += candidate.generic_string();
                tried += "; ";
            }
            std::println(
                std::cerr,
                "PARTICLE_COVERAGE_HARNESS missing snapshot {} (tried {}); generate with: "
                "ctest --test-dir {} -V -R "
                "'^engine[.]tests[.]app[.]particle_basin_void_diagnostic$' --output-on-failure",
                file_name, tried, root_text);
            PPR_TEST_ASSERT(false);
        }

        std::error_code size_error;
        const u64 file_size = std::filesystem::file_size(path, size_error);
        PPR_TEST_ASSERT(not size_error);

        std::vector<std::byte> bytes;
        bytes.resize(std::size_t(file_size));
        std::ifstream input{path, std::ios::binary};
        PPR_TEST_ASSERT(input.is_open());
        input.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        PPR_TEST_ASSERT(input.good());

        FrozenBasin basin{};
        basin.m_content_hash = fnv1a64(bytes);
        PPR_TEST_ASSERT(bytes.size() >= sizeof(basin.m_header));
        std::memcpy(std::addressof(basin.m_header), bytes.data(), sizeof(basin.m_header));

        const auto &header = basin.m_header;
        PPR_TEST_ASSERT(std::string_view{header.m_magic.data(), header.m_magic.size()} == "PPRBASIN");
        PPR_TEST_ASSERT(header.m_version == 1u);
        PPR_TEST_ASSERT(header.m_particle_row_size == sizeof(matter::GpuParticle));
        PPR_TEST_ASSERT(header.m_subdivision == 2u);
        PPR_TEST_ASSERT(header.m_height_cells == 16u);
        PPR_TEST_ASSERT(header.m_particle_count == header.m_width_cells * header.m_height_cells * 4u);
        PPR_TEST_ASSERT(
            bytes.size() == sizeof(header) + std::size_t{header.m_particle_count} * sizeof(matter::GpuParticle));

        basin.m_rows.resize(header.m_particle_count);
        std::memcpy(
            basin.m_rows.data(), bytes.data() + sizeof(header), basin.m_rows.size() * sizeof(matter::GpuParticle));

        const float family = static_cast<float>(header.m_source_family);
        for (const matter::GpuParticle &row: basin.m_rows) {
            PPR_TEST_ASSERT(std::isfinite(row.m_position_x) and std::isfinite(row.m_position_y));
            PPR_TEST_ASSERT(row.m_volume > 0.0f and std::isfinite(row.m_volume));
            PPR_TEST_ASSERT(std::round(row.m_material) == std::round(family));
        }

        return basin;
    }

    // Solver-cell ROI over the Task 1 shell (96x80 cells, terrain origin
    // y=1): cell (cx, cy) covers world [cx, cx+1) x [1+cy, 2+cy).
    inline constexpr u32 kBasinShellCellsX{96u};
    inline constexpr u32 kBasinShellCellsY{80u};

    struct BasinRois {
        std::vector<u8> m_interior{};
        std::vector<u8> m_crest{};
        bool m_has_crest{};
    };

    [[nodiscard]] bool basinWallBand(const i32 cx, const i32 cy) noexcept {
        return cx < 4 or cx >= 92 or cy < 4 or cy >= 76;
    }

    [[nodiscard]] BasinRois computeBasinRois(const std::span<const std::pair<double, double>> points) {
        const auto index = [](const i32 cx, const i32 cy) {
            return std::size_t(cy) * kBasinShellCellsX + std::size_t(cx);
        };
        std::vector<u8> occupied(std::size_t{kBasinShellCellsX} * kBasinShellCellsY, 0u);
        for (const auto &[x, y]: points) {
            const i32 cx = i32(std::floor(x));
            const i32 cy = i32(std::floor(y - 1.0));
            if (cx >= 0 and cy >= 0 and cx < i32(kBasinShellCellsX) and cy < i32(kBasinShellCellsY)) {
                occupied[index(cx, cy)] = 1u;
            }
        }

        const auto is_occupied = [&](const i32 cx, const i32 cy) {
            return cx >= 0 and
                   cy >= 0 and
                   cx < i32(kBasinShellCellsX) and
                   cy < i32(kBasinShellCellsY) and
                   occupied[index(cx, cy)] != 0u;
        };

        BasinRois rois{};
        rois.m_interior.assign(occupied.size(), 0u);
        rois.m_crest.assign(occupied.size(), 0u);

        for (i32 cy = 0; cy < i32(kBasinShellCellsY); ++cy) {
            for (i32 cx = 0; cx < i32(kBasinShellCellsX); ++cx) {
                if (not is_occupied(cx, cy) or basinWallBand(cx, cy)) {
                    continue;
                }

                bool interior = true;
                for (i32 dy = -2; dy <= 2 and interior; ++dy) {
                    for (i32 dx = -2; dx <= 2; ++dx) {
                        if (not is_occupied(cx + dx, cy + dy)) {
                            interior = false;
                            break;
                        }
                    }
                }
                rois.m_interior[index(cx, cy)] = interior ? 1u : 0u;

                bool near_surface = false;
                for (i32 up = 1; up <= 4 and not near_surface; ++up) {
                    const i32 above = cy + up;
                    if (above >= 2 and above < 78 and cx >= 2 and cx < 94 and not is_occupied(cx, above)) {
                        near_surface = true;
                    }
                }

                const bool crest = (near_surface or cx >= 90) and not interior;
                rois.m_crest[index(cx, cy)] = crest ? 1u : 0u;
                rois.m_has_crest = rois.m_has_crest or crest;
            }
        }

        return rois;
    }

    // Per-ROI joint counts over per-sample records.
    enum class CoverageClass : std::size_t {
        body = 0u,
        marker = 1u,
        none = 2u,
        no_body = 3u,
        no_marker = 4u,
        occluded = 5u,
        mixed_other = 6u,
        count = 7u
    };

    struct RoiCounts {
        u64 m_samples{};
        u64 m_near_theta{};
        // [D > theta ? 1 : 0][class]
        std::array<std::array<u64, static_cast<std::size_t>(CoverageClass::count)>, 2u> m_cross{};
        std::array<u64, 32u> m_bits_histogram{};
        // D > theta bounding box in inner-window texel coordinates, this ROI only.
        i32 m_bbox_min_x{}, m_bbox_max_x{}, m_bbox_min_y{}, m_bbox_max_y{};
        bool m_has_density{};
    };

    struct FrameDecode {
        std::array<RoiCounts, 3u> m_rois{}; // interior, crest, exterior
    };

    [[nodiscard]] CoverageClass coverageClassOf(const u32 bits) noexcept {
        switch (bits) {
            case 0u: return CoverageClass::none;
            case 1u: return CoverageClass::body;
            case 2u: return CoverageClass::marker;
            case 4u: return CoverageClass::no_body;
            case 8u: return CoverageClass::no_marker;
            case 16u: return CoverageClass::occluded;
            default: return CoverageClass::mixed_other;
        }
    }

    // Decodes one frame's sample-0 record (see the header comment for the
    // scaled-resolve fallback). Texel (ix, iy) is relative to the inner
    // window raster (crop removed); world x = origin_x + (ix+0.5)*pw,
    // world y = origin_y + span_h - (iy+0.5)*ph. Interior wins over crest
    // where both apply (erosion already excludes the surface band itself).
    // Strict D > theta; |D-theta| <= 0.002 is counted separately. Bit 4
    // (no_body) is not producible through this pinned entry for sample 0
    // (see the synthetic section); the gate quantity is D > theta with body
    // visibility absent, read from the cross-tab's gt_none cell.
    [[nodiscard]] FrameDecode decodeCoverageFrame(
        const DensityFrameResult &frame, const BasinRois &rois, const double origin_x, const double origin_y,
        const double span_w, const double span_h) {
        FrameDecode decoded{};
        const i32 crop_x = frame.m_crop_origin.x;
        const i32 crop_y = frame.m_crop_origin.y;
        const i32 inner_w = i32(frame.m_raster) - 2 * crop_x;
        const i32 inner_h = i32(frame.m_height) - 2 * crop_y;
        PPR_TEST_ASSERT(inner_w > 0 and inner_h > 0);
        const double pw = span_w / double(inner_w);
        const double ph = span_h / double(inner_h);

        const auto roi_of = [&](const double world_x, const double world_y) {
            const i32 cx = i32(std::floor(world_x));
            const i32 cy = i32(std::floor(world_y - 1.0));
            if (cx < 0 or cy < 0 or cx >= i32(kBasinShellCellsX) or cy >= i32(kBasinShellCellsY)) {
                return std::size_t{2u};
            }
            const std::size_t cell = std::size_t(cy) * kBasinShellCellsX + std::size_t(cx);
            if (rois.m_interior[cell] != 0u) {
                return std::size_t{0u};
            }
            return rois.m_crest[cell] != 0u ? std::size_t{1u} : std::size_t{2u};
        };

        for (i32 iy = 0; iy < inner_h; ++iy) {
            for (i32 ix = 0; ix < inner_w; ++ix) {
                const std::size_t padded = std::size_t(crop_y + iy) * frame.m_raster + std::size_t(crop_x + ix);
                const float *const record = &frame.m_composite[padded * 4u];
                const double density = 4.0 * double(record[0u]);
                const double theta = double(record[1u]);
                const double source = double(record[2u]);
                const double rounded = std::round(source);
                const u32 bits = rounded >= 0.0 and rounded <= 31.0 and std::abs(source - rounded) <= 0.01
                                     ? u32(rounded)
                                     : 32u;

                const double world_x = origin_x + (double(ix) + 0.5) * pw;
                const double world_y = origin_y + span_h - (double(iy) + 0.5) * ph;
                RoiCounts &counts = decoded.m_rois[roi_of(world_x, world_y)];

                ++counts.m_samples;
                if (std::abs(density - theta) <= 0.002) {
                    ++counts.m_near_theta;
                }
                if (density > theta) {
                    if (not counts.m_has_density) {
                        counts.m_bbox_min_x = counts.m_bbox_max_x = ix;
                        counts.m_bbox_min_y = counts.m_bbox_max_y = iy;
                        counts.m_has_density = true;
                    } else {
                        counts.m_bbox_min_x = (std::min) (counts.m_bbox_min_x, ix);
                        counts.m_bbox_max_x = (std::max) (counts.m_bbox_max_x, ix);
                        counts.m_bbox_min_y = (std::min) (counts.m_bbox_min_y, iy);
                        counts.m_bbox_max_y = (std::max) (counts.m_bbox_max_y, iy);
                    }
                }
                const std::size_t row = density > theta ? 1u : 0u;
                const std::size_t klass = bits <= 31u ? std::size_t(coverageClassOf(bits))
                                                      : std::size_t(CoverageClass::mixed_other);
                ++counts.m_cross[row][klass];
                if (bits <= 31u) {
                    ++counts.m_bits_histogram[bits];
                }
            }
        }

        return decoded;
    }

    // One pinned layer-replace cohort for the coverage record.
    [[nodiscard]] DensityCohortSpec coverageCohort(
        std::vector<DensityParticleSpec> particles, const u32 family_material_id, const bool solid, const u32 raster,
        const u32 raster_height, const float world_extent_m, const int2 window, const double origin_x,
        const double origin_y) {
        DensityCohortSpec cohort{};
        cohort.m_particles = std::move(particles);
        cohort.m_raster = raster;
        cohort.m_raster_height = raster_height;
        cohort.m_world_extent_m = world_extent_m;
        cohort.m_diagnostic_mode = EGridDiagnosticMode::particle_coverage;
        cohort.m_diagnostic_revision = 1u;
        cohort.m_materials.push_back({.m_material = family_material_id, .m_solid = solid});

        const double base_scale = double(world_extent_m) / double(raster);
        cohort.m_camera_offset_px = origin_x / base_scale;
        cohort.m_camera_offset_y_px = origin_y / base_scale;

        const auto presentation = makePresentationGrid(window, 1u);
        PPR_TEST_ASSERT(presentation.has_value());
        cohort.m_layer_grid = *presentation;

        return cohort;
    }

    PPR_UNIT_TEST (particle_coverage_frozen_row_harness) {
        Fixture fixture{};
        fixture.initialize();

        PPR_DEFER {
            fixture.shutdown();
        };

        struct ScaleSpec {
            int2 m_window{};
            u32 m_raster{};
            u32 m_raster_height{};
            float m_extent_m{};
            double m_span_h() const {
                return double(m_extent_m) * double(m_window.y) / double(m_window.x);
            }
        };
        const std::array<ScaleSpec, 2u> scales{
            ScaleSpec{.m_window{512, 512}, .m_raster = 256u, .m_raster_height = 0u, .m_extent_m = 36.0f},
            ScaleSpec{.m_window{1280, 720}, .m_raster = 640u, .m_raster_height = 360u, .m_extent_m = 96.0f}};

        // The table goes to stdout, not _.log: retained test logs surface
        // only on failure, and this harness's product is its printed table.
        for (const ScaleSpec &scale: scales) {
            const double px_per_cell = double(scale.m_window.x) / double(scale.m_extent_m);
            std::println(
                "PARTICLE_COVERAGE_HARNESS capture entry=renderParticleSurfaceLayer "
                "blend=disabled format=RGBA16Float msaa=4x aggregation=sample0-scaled-resolve "
                "window={}x{} pixel_scale=1 extent_m={:.1f} px_per_cell={:.2f} "
                "diagnostic_mode=particle_coverage",
                scale.m_window.x, scale.m_window.y, double(scale.m_extent_m), px_per_cell);
        }

        const auto run_cohort = [&](DensityCohortSpec cohort) {
            auto frames = runDensityCohort(fixture, cohort, 1u, false, nullptr, false);
            PPR_TEST_ASSERT(frames.size() == 1u);
            return std::move(frames.front());
        };

        // ------------------------------------------------------------------
        // synthetic verification
        // ------------------------------------------------------------------
        const auto synthetic_particles = [](const u32 removed_rows) {
            std::vector<DensityParticleSpec> particles;
            std::vector<std::pair<double, double>> points;

            for (u32 row = 0u; row < 9u; ++row) {
                const double y = 4.0 + 0.5 * double(row);
                if (row >= 4u and row < 4u + removed_rows) {
                    continue;
                }

                for (u32 column = 0u; column < 17u; ++column) {
                    const double x = 2.0 + 0.5 * double(column);
                    particles.push_back({.m_x_m = x, .m_y_m = y});
                    points.push_back({x, y});
                }
            }

            return std::tuple{std::move(particles), std::move(points)};
        };

        // Gap-scan D and centre bits at the gap-centre texel, per scale and
        // per removed-row count. Each scale asserts its own monotone
        // decrease, theta crossing, and source transition below.
        std::array<std::array<double, 3u>, 2u> synthetic_gap_d{};
        std::array<std::array<u32, 3u>, 2u> synthetic_gap_bits{};

        for (std::size_t scale_index = 0u; scale_index < scales.size(); ++scale_index) {
            const ScaleSpec &scale = scales[scale_index];
            const auto [full_particles, full_points] = synthetic_particles(0u);
            const BasinRois full_rois = computeBasinRois(full_points);
            const DensityFrameResult full = run_cohort(coverageCohort(
                full_particles, 1u, false, scale.m_raster, scale.m_raster_height, scale.m_extent_m, scale.m_window, 0.0,
                0.0));
            const FrameDecode full_decoded = decodeCoverageFrame(
                full, full_rois, 0.0, 0.0, double(scale.m_extent_m), scale.m_span_h());

            const RoiCounts &interior = full_decoded.m_rois[0u];
            const u64 interior_body = interior.m_cross[1u][std::size_t(CoverageClass::body)];
            std::println(
                "PARTICLE_COVERAGE_HARNESS synthetic_interior window={}x{} samples={} body_gt={} "
                "none_gt={} none_le={} mixed_gt={} near={}",
                scale.m_window.x, scale.m_window.y, interior.m_samples,
                interior.m_cross[1u][std::size_t(CoverageClass::body)],
                interior.m_cross[1u][std::size_t(CoverageClass::none)],
                interior.m_cross[0u][std::size_t(CoverageClass::none)],
                interior.m_cross[1u][std::size_t(CoverageClass::mixed_other)], interior.m_near_theta);
            std::println(
                "PARTICLE_COVERAGE_HARNESS synthetic_debug window={}x{} interior_bbox=({},{})-({},{}) "
                "has_density={}",
                scale.m_window.x, scale.m_window.y, interior.m_bbox_min_x, interior.m_bbox_min_y, interior.m_bbox_max_x,
                interior.m_bbox_max_y, interior.m_has_density);
            PPR_TEST_ASSERT(interior.m_samples > 0u);
            PPR_TEST_ASSERT(double(interior_body) / double(interior.m_samples) > 0.95);

            for (u32 removed = 1u; removed <= 3u; ++removed) {
                const auto [gap_particles, gap_points] = synthetic_particles(removed);
                const BasinRois gap_rois = computeBasinRois(gap_points);
                const DensityFrameResult gap = run_cohort(coverageCohort(
                    gap_particles, 1u, false, scale.m_raster, scale.m_raster_height, scale.m_extent_m, scale.m_window,
                    0.0, 0.0));
                const FrameDecode gap_decoded = decodeCoverageFrame(
                    gap, gap_rois, 0.0, 0.0, double(scale.m_extent_m), scale.m_span_h());

                const double gap_centre_y = 5.5 + 0.25 * double(removed + 1u);
                const i32 inner_w = i32(gap.m_raster) - 2 * gap.m_crop_origin.x;
                const i32 inner_h = i32(gap.m_height) - 2 * gap.m_crop_origin.y;
                const i32 texel_x = i32(6.0 / (double(scale.m_extent_m) / double(inner_w)));
                const i32 texel_y = i32((scale.m_span_h() - gap_centre_y) / (scale.m_span_h() / double(inner_h)));
                const std::size_t padded = std::size_t(gap.m_crop_origin.y + texel_y) * gap.m_raster +
                                           std::size_t(gap.m_crop_origin.x + texel_x);
                const double mean_d = 4.0 * double(gap.m_composite[padded * 4u]);
                const double centre_source = double(gap.m_composite[padded * 4u + 2u]);
                const u32 centre_bits = u32(std::round(centre_source));

                synthetic_gap_d[scale_index][removed - 1u] = mean_d;
                synthetic_gap_bits[scale_index][removed - 1u] = centre_bits;
                (void) gap_decoded;

                std::println(
                    "PARTICLE_COVERAGE_HARNESS synthetic_gap window={}x{} removed_rows={} gap_centre_y={:.2f} "
                    "gap_centre_D={:.4f} gap_centre_bits={}",
                    scale.m_window.x, scale.m_window.y, removed, gap_centre_y, mean_d, centre_bits);
            }

            // Per-scale monotone decrease, theta crossing (width 1 above,
            // width 3 below), and source transition body -> none at the
            // gap centre. The scan brackets the closure limit between the
            // tested widths (1.0 and 2.0 cells survivor distance); it does
            // not pin a continuous value.
            const auto &gap_d = synthetic_gap_d[scale_index];
            const auto &gap_bits = synthetic_gap_bits[scale_index];
            PPR_TEST_ASSERT(gap_d[0u] > gap_d[1u]);
            PPR_TEST_ASSERT(gap_d[1u] > gap_d[2u]);
            PPR_TEST_ASSERT(gap_d[0u] > 5.0 / 28.0);
            PPR_TEST_ASSERT(gap_d[2u] < 5.0 / 28.0);
            PPR_TEST_ASSERT(gap_bits[0u] == 1u);
            PPR_TEST_ASSERT(gap_bits[2u] == 0u);

            std::println(
                "PARTICLE_COVERAGE_HARNESS synthetic window={}x{} interior_body_fraction={:.4f} "
                "resolve_equals_sample0=true",
                scale.m_window.x, scale.m_window.y, double(interior_body) / double(interior.m_samples));
        }

        // CPU-mirror comparison on the same synthetic geometry (point claims
        // only, per the Task 2 contract): interior point covered, 2-row gap
        // centre not covered.
        {
            const auto to_gpu_rows = [](const std::vector<DensityParticleSpec> &particles) {
                std::vector<ParticleGpu> rows;
                rows.reserve(particles.size());
                for (const DensityParticleSpec &particle: particles) {
                    ParticleGpu row{};
                    row.m_position[0] = float(particle.m_x_m);
                    row.m_position[1] = float(particle.m_y_m);
                    row.m_radius_m = float(particle.m_radius_m);
                    row.m_material_flags_temperature = particle.m_material & 0xfffu;
                    rows.push_back(row);
                }

                return rows;
            };

            const auto [full_particles, _full_points] = synthetic_particles(0u);
            const auto [gap2_particles, _gap2_points] = synthetic_particles(2u);
            const std::vector<ParticleGpu> full_rows = to_gpu_rows(full_particles);
            const std::vector<ParticleGpu> gap_rows = to_gpu_rows(gap2_particles);
            PPR_TEST_ASSERT(neutralLiquidPointCoverageForTest(full_rows, {6.0, 6.0}, 0.5));
            PPR_TEST_ASSERT(not neutralLiquidPointCoverageForTest(gap_rows, {6.0, 6.25}, 0.5));
        }

        // no_body (bit 4) is not exercised synthetically: the pinned layer
        // entry cannot produce it for sample 0 (all tap weights positive at
        // its fixed fraction; visual-id mismatches are culled at the vertex
        // stage). The gate quantity is D > theta with body visibility absent
        // (cross_gt_none), and real family gt_none counts are that evidence.

        // ------------------------------------------------------------------
        // frozen family table (all eight ticks, both scales)
        // ------------------------------------------------------------------
        const std::array<std::string_view, 7u> family_stems{
            "lab_water", "lab_sand", "lab_magma", "lab_clay", "lab_snow", "probe_pebbles_gravel", "probe_pumice"};
        const std::array<u32, 8u> ticks{0u, 60u, 120u, 180u, 300u, 480u, 600u, 660u};

        const auto print_roi_line = [&](const std::string_view family, const u32 tick, const ScaleSpec &scale,
                                        const std::string_view roi_name, const RoiCounts &counts,
                                        const FrozenBasin &basin, const double origin_x, const double origin_y,
                                        const double rows_in_frame, const u64 rows_total) {
            std::string histogram;
            for (u32 bits = 0u; bits < 32u; ++bits) {
                if (counts.m_bits_histogram[bits] != 0u) {
                    histogram += std::format("{}:{};", bits, counts.m_bits_histogram[bits]);
                }
            }
            if (histogram.empty()) {
                histogram = "-";
            }

            std::println(
                "PARTICLE_COVERAGE_HARNESS family={} tick={} window={}x{} origin_x={:.1f} origin_y={:.1f} rows={} "
                "rows_in_frame={:.4f} roi={} samples={} near_theta={} "
                "cross_le_body={} cross_le_marker={} cross_le_none={} cross_le_no_body={} "
                "cross_le_no_marker={} cross_le_occluded={} cross_le_mixed={} "
                "cross_gt_body={} cross_gt_marker={} cross_gt_none={} cross_gt_no_body={} "
                "cross_gt_no_marker={} cross_gt_occluded={} cross_gt_mixed={} bits={} "
                "bbox=({},{})-({},{}) hash={:016x}",
                family, tick, scale.m_window.x, scale.m_window.y, origin_x, origin_y, rows_total, rows_in_frame,
                roi_name, counts.m_samples, counts.m_near_theta, counts.m_cross[0u][0u], counts.m_cross[0u][1u],
                counts.m_cross[0u][2u], counts.m_cross[0u][3u], counts.m_cross[0u][4u], counts.m_cross[0u][5u],
                counts.m_cross[0u][6u], counts.m_cross[1u][0u], counts.m_cross[1u][1u], counts.m_cross[1u][2u],
                counts.m_cross[1u][3u], counts.m_cross[1u][4u], counts.m_cross[1u][5u], counts.m_cross[1u][6u],
                histogram, counts.m_bbox_min_x, counts.m_bbox_min_y, counts.m_bbox_max_x, counts.m_bbox_max_y,
                basin.m_content_hash);
        };

        for (const std::string_view stem: family_stems) {
            for (const u32 tick: ticks) {
                const std::string file_name = std::format("{}_tick_{:04}.pprbasin", stem, tick);
                const FrozenBasin basin = loadFrozenBasinSnapshot(file_name);
                const auto &header = basin.m_header;
                PPR_TEST_ASSERT(header.m_tick == tick);

                const float material_value = basin.m_rows.front().m_material;
                const u32 material_id = u32(std::round(material_value)) + 1u;
                PPR_TEST_ASSERT(material_id >= 1u and material_id <= 4095u);

                std::vector<DensityParticleSpec> particles;
                std::vector<std::pair<double, double>> points;
                particles.reserve(basin.m_rows.size());
                points.reserve(basin.m_rows.size());
                for (const matter::GpuParticle &row: basin.m_rows) {
                    particles.push_back(
                        DensityParticleSpec{
                            .m_x_m = double(row.m_position_x),
                            .m_y_m = double(row.m_position_y),
                            .m_radius_m = std::sqrt(double(row.m_volume) / kPi),
                            .m_material = material_id,
                            .m_displacement_x = row.m_displacement_x,
                            .m_displacement_y = row.m_displacement_y,
                            .m_enabled = row.m_enabled > 0.5f});
                    // Occupancy/ROI membership uses enabled rows only.
                    if (row.m_enabled > 0.5f) {
                        points.push_back({double(row.m_position_x), double(row.m_position_y)});
                    }
                }

                const BasinRois rois = computeBasinRois(points);
                PPR_TEST_ASSERT(rois.m_has_crest);

                // Crest-band rows: enabled rows whose solver cell is in the
                // crest ROI (the same definition the table uses).
                std::vector<std::pair<double, double>> crest_points;
                for (const auto &[x, y]: points) {
                    const i32 cx = i32(std::floor(x));
                    const i32 cy = i32(std::floor(y - 1.0));
                    if (cx >= 0 and
                        cy >= 0 and
                        cx < i32(kBasinShellCellsX) and
                        cy < i32(kBasinShellCellsY) and
                        rois.m_crest[std::size_t(cy) * kBasinShellCellsX + std::size_t(cx)] != 0u) {
                        crest_points.push_back({x, y});
                    }
                }
                PPR_TEST_ASSERT(not crest_points.empty());
                double crest_min_x = crest_points.front().first;
                double crest_max_x = crest_points.front().first;
                double crest_max_y = crest_points.front().second;
                for (const auto &[x, y]: crest_points) {
                    crest_min_x = (std::min) (crest_min_x, x);
                    crest_max_x = (std::max) (crest_max_x, x);
                    crest_max_y = (std::max) (crest_max_y, y);
                }

                for (const ScaleSpec &scale: scales) {
                    const double span_w = double(scale.m_extent_m);
                    const double span_h = scale.m_span_h();
                    const bool crest_window = scale.m_window.x == 512;
                    // Derive the origin so the crest band is inside the
                    // window, clamped to the shell. When the band is wider
                    // than the window (packed ticks: the free-surface band
                    // spans the full block width), no origin can contain
                    // it; the origin then contains its right-wall end (the
                    // crest proper) with a 2-cell margin, and the asserted
                    // fraction is over crest-band rows in that end segment.
                    const bool band_fits_x = crest_max_x - crest_min_x <= span_w - 4.0;
                    const double origin_x = crest_window
                                                ? (band_fits_x ? std::clamp(crest_min_x - 2.0, 0.0, 96.0 - span_w)
                                                               : std::clamp(
                                                                     crest_max_x - (span_w - 2.0), 0.0, 96.0 - span_w))
                                                : 0.0;
                    // Vertical: band pinned 4 cells below the window top
                    // (bulk below it stays in frame).
                    const double origin_y = crest_window ? std::clamp(crest_max_y - (span_h - 4.0), 0.0, 80.0 - span_h)
                                                         : 0.0;

                    u64 rows_in_frame = 0u;
                    for (const auto &[x, y]: points) {
                        const bool inside = x >= origin_x and
                                            x < origin_x + span_w and
                                            y >= origin_y and
                                            y < origin_y + span_h;
                        rows_in_frame += inside ? 1u : 0u;
                    }

                    u64 crest_rows_in_frame = 0u;
                    u64 crest_rows_counted = 0u;
                    for (const auto &[x, y]: crest_points) {
                        if (not band_fits_x and x < crest_max_x - 8.0) {
                            continue;
                        }
                        ++crest_rows_counted;
                        const bool inside = x >= origin_x and
                                            x < origin_x + span_w and
                                            y >= origin_y and
                                            y < origin_y + span_h;
                        crest_rows_in_frame += inside ? 1u : 0u;
                    }

                    PPR_TEST_ASSERT(crest_rows_counted == 0u or crest_rows_in_frame * 20u >= crest_rows_counted * 19u);
                    if (not crest_window) {
                        PPR_TEST_ASSERT(rows_in_frame * 20u >= points.size() * 19u);
                    }

                    const DensityFrameResult frame = run_cohort(coverageCohort(
                        particles, material_id, header.m_source_family != 0u, scale.m_raster, scale.m_raster_height,
                        scale.m_extent_m, scale.m_window, origin_x, origin_y));
                    const FrameDecode decoded = decodeCoverageFrame(frame, rois, origin_x, origin_y, span_w, span_h);
                    const double fraction = points.empty() ? 0.0 : double(rows_in_frame) / double(points.size());

                    print_roi_line(
                        stem, tick, scale, "interior", decoded.m_rois[0u], basin, origin_x, origin_y, fraction,
                        points.size());
                    print_roi_line(
                        stem, tick, scale, "crest", decoded.m_rois[1u], basin, origin_x, origin_y, fraction,
                        points.size());
                    print_roi_line(
                        stem, tick, scale, "exterior", decoded.m_rois[2u], basin, origin_x, origin_y, fraction,
                        points.size());
                }
            }
        }
    };

    // ------------------------------------------------------------------
    // seeded element sampling and per-texel oracles
    // ------------------------------------------------------------------
    // Independent restatements of the two specifications the splat path consumes:
    // the stable-identity 16-bit UV offset (design §2.5) and the authored-sRGB
    // palette tint (grid_tiles.slang diagnosticTint). They let a GPU probe predict
    // which texel a particle's own patch selects without reading shader state.
    [[nodiscard]] u32 particleSeedCpu(const u32 id_low, const u32 id_high) noexcept {
        const auto mix = [](u32 value) {
            value ^= value >> 16u;
            value *= 0x7feb352du;
            value ^= value >> 15u;
            value *= 0x846ca68bu;
            value ^= value >> 16u;
            return value;
        };
        return mix(id_low ^ mix(id_high ^ 0x9e3779b9u));
    }

    [[nodiscard]] Double2 particleUvOffsetCpu(const u32 seed) noexcept {
        return {(double(seed & 0xffffu) + 0.5) / 65536.0, (double(seed >> 16u) + 0.5) / 65536.0};
    }

    [[nodiscard]] Double3 diagnosticTintCpu(const u32 rgba) noexcept {
        const auto channel = [rgba](const u32 shift) {
            const u32 byte = (rgba >> shift) & 0xffu;
            const double linear = double(byte) / 255.0;
            return byte == 255u ? 1.0 : (linear <= 0.04045 ? linear / 12.92 : std::pow((linear + 0.055) / 1.055, 2.4));
        };
        return {channel(24u), channel(16u), channel(8u)};
    }

    // A 4x4 element whose rgb AND alpha vary per texel: a world-UV regression, a
    // wrong seed, or a mis-placed texture gradient changes the sample.
    struct PatternImage {
        std::array<std::array<u8, 4u>, 16u> m_texels{};
    };

    [[nodiscard]] PatternImage makeAlbedoPattern() noexcept {
        PatternImage pattern{};
        for (u32 y = 0u; y < 4u; ++y) {
            for (u32 x = 0u; x < 4u; ++x) {
                const u32 index = y * 4u + x;
                pattern.m_texels[index] = {
                    static_cast<u8>(32u + x * 60u), static_cast<u8>(220u - y * 56u),
                    static_cast<u8>(20u + ((x + y) & 3u) * 70u), static_cast<u8>(90u + ((x * 3u + y) & 3u) * 50u)};
            }
        }

        return pattern;
    }

    [[nodiscard]] PatternImage makeNormalPattern() noexcept {
        PatternImage pattern{};
        for (u32 y = 0u; y < 4u; ++y) {
            for (u32 x = 0u; x < 4u; ++x) {
                const double nx = double(x) / 3.0 - 0.5;
                const double ny = double(y) / 3.0 - 0.5;
                const auto encode = [](const double value) {
                    return static_cast<u8>(std::lround(std::clamp(value * 0.5 + 0.5, 0.0, 1.0) * 255.0));
                };
                pattern.m_texels[y * 4u + x] = {encode(nx), encode(ny), encode(0.8660254037844386), u8{255}};
            }
        }

        return pattern;
    }

    [[nodiscard]] image::ImageAsset patternAsset(const PatternImage &pattern) {
        constexpr u32 size = 4u;
        Array<std::byte> pixels(size * size * 4u);
        for (u32 texel = 0u; texel < size * size; ++texel) {
            for (u32 channel = 0u; channel < 4u; ++channel) {
                pixels[texel * 4u + channel] = std::byte{pattern.m_texels[texel][channel]};
            }
        }

        // The quadrature reference deliberately samples LOD zero.
        const std::array levels{std::span<const std::byte>{pixels.data(), pixels.size()}};
        return makeRgbaMipFixture(size, size, image::ENativeImageFormat::rgba8_linear, levels);
    }

    // Linear/Wrap bilinear fetch of mip 0, byte/255, as the element sampler returns
    // it at LOD 0 (the seeded gradients select mip 0 for these periods).
    [[nodiscard]] std::array<double, 4u> patternBilinear(const PatternImage &pattern, const Double2 uv) noexcept {
        constexpr double size = 4.0;
        const double x = uv.x * size - 0.5;
        const double y = uv.y * size - 0.5;
        const double x0 = std::floor(x);
        const double y0 = std::floor(y);
        const double fx = x - x0;
        const double fy = y - y0;
        const auto texel = [&pattern](const int ix, const int iy) {
            const int wx = ((ix % 4) + 4) % 4;
            const int wy = ((iy % 4) + 4) % 4;
            const auto &bytes = pattern.m_texels[std::size_t(wy) * 4u + std::size_t(wx)];
            return std::array<double, 4u>{
                double(bytes[0u]) / 255.0, double(bytes[1u]) / 255.0, double(bytes[2u]) / 255.0,
                double(bytes[3u]) / 255.0};
        };
        const auto a = texel(int(x0), int(y0));
        const auto b = texel(int(x0) + 1, int(y0));
        const auto c = texel(int(x0), int(y0) + 1);
        const auto d = texel(int(x0) + 1, int(y0) + 1);
        std::array<double, 4u> result{};
        for (u32 channel = 0u; channel < 4u; ++channel) {
            result[channel] = (a[channel] * (1.0 - fx) + b[channel] * fx) * (1.0 - fy) +
                              (c[channel] * (1.0 - fx) + d[channel] * fx) * fy;
        }

        return result;
    }

    // The particle's own element albedo at one world-plane point: the seeded,
    // particle-attached `VisibleUvContext` of design §2.6, evaluated in this CPU
    // mirror. `local` is the world-plane offset from the particle centre.
    [[nodiscard]] std::array<double, 4u> seededAlbedoCpu(
        const PatternImage &pattern, const u32 seed, const Double2 local, const double period) noexcept {
        const Double2 offset = particleUvOffsetCpu(seed);
        return patternBilinear(pattern, {offset.x + local.x / period, offset.y + local.y / period});
    }

    // One texel that disagrees with the oracle, for the failure log.
    struct SurfaceTexelMismatch {
        u32 m_x{};
        u32 m_y{};
        u32 m_label{};
        double m_measured{};
        double m_weight{};
        double m_min_rho{};
    };

    // ------------------------------------------------------------------
    // rasterised splat quad
    // ------------------------------------------------------------------
    // The shipped splat vertex places the quad at `particle +/- extent` in world
    // metres with `extent = radius*R_surface_scale*conic_support + pixel_world`
    // (particleVertexCommon) and carries the same world offset in `local_m`; the
    // fragment evaluates its four quadrature points from the INTERPOLATED
    // `local_m`. A rasteriser snaps vertex positions to its 8-bit sub-pixel grid
    // (1/256 pixel), so the quad's rasterised span differs from the ideal
    // `2*extent/pixel` by up to 1/256 pixel and the interpolated offset is scaled
    // by `ideal span / snapped span` about the snapped centre. At the isolated
    // droplet's 4.84 px support that scale is 1.7e-4, which the rim's
    // |d ln w / d rho| ~ 20-100 turns into a 0.3-1 % weight difference: the
    // selection and the accumulation both see the scaled `local_m`, so the FIELD
    // is self-consistent and only an ideal-geometry oracle disagrees. The
    // per-texel oracle must therefore snap the same two edges. This is
    // rasterisation of the shipped quad, not the kernel: no constant, support,
    // tolerance or reconstruction rule changes.
    struct RasterisedQuad {
        // Interpolated local_m of one axis: value = m_origin + pixel * m_step.
        // m_step is the shader's ddx/ddy magnitude (metres per raster pixel).
        Double2 m_origin{};
        Double2 m_step{};
    };

    [[nodiscard]] RasterisedQuad rasterisedQuad(
        const Double2 particle_px, const double extent_m, const double pixel_m) noexcept {
        // D3D12 and Vulkan both guarantee at least 8 bits of sub-pixel precision
        // for 1x rasterisation, and the observed read-back of the isolated
        // droplet resolves the snapping as nearest (a floor convention would move
        // every rim weight the other way). A tie at exactly half a grid step is
        // 1/512 pixel, below the 2e-3 weight bound.
        constexpr double kSubPixelGrid = 256.0;
        RasterisedQuad quad{};
        const auto axis = [&](const double centre_px, const bool world_up, double &origin, double &step) {
            const double extent_px = extent_m / pixel_m;
            const double first = std::round((centre_px - extent_px) * kSubPixelGrid) / kSubPixelGrid;
            const double last = std::round((centre_px + extent_px) * kSubPixelGrid) / kSubPixelGrid;
            const double span = last - first;
            // A positive radius cannot degenerate; keep the division finite rather
            // than asserting on a device-derived radius.
            if (not (span > 1.0e-9)) {
                origin = -extent_m;
                step = pixel_m;
                return;
            }

            const double magnitude = 2.0 * extent_m / span;
            // +x runs with the window column, so the first (left) vertex carries
            // -extent; world Y runs against the window row, so the first (top)
            // vertex carries +extent. local(u) = first_value + (u - first)*m.
            if (world_up) {
                origin = extent_m + first * magnitude;
                step = -magnitude;
            } else {
                origin = -extent_m - first * magnitude;
                step = magnitude;
            }
        };
        axis(particle_px.x, false, quad.m_origin.x, quad.m_step.x);
        axis(particle_px.y, true, quad.m_origin.y, quad.m_step.y);
        return quad;
    }

    // The interpolated `local_m` a fragment sees at one texel centre: the rasterised
    // quad's own offset (see RasterisedQuad). Used by the weight oracle and by the
    // seeded attribute UV, because the accumulation samples the element texture at
    // THIS offset (`particleUvContext(input.uv_seed, input.local_m, ...)`), not at the
    // ideal `world - particle.position`.
    [[nodiscard]] Double2 rasterisedLocal(const RasterisedQuad &quad, const Double2 texel_centre_px) noexcept {
        return {
            quad.m_origin.x + texel_centre_px.x * quad.m_step.x, quad.m_origin.y + texel_centre_px.y * quad.m_step.y};
    }

    // The accumulation's per-texel weight exactly as the shipped pipeline produces
    // it: the average of the four (+/-1/4 pixel) kernel points around the texel's
    // interpolated local_m, with the quad extent, quadrature offsets and kernel the
    // shader uses. `texel_centre_px` is (x + .5, y + .5).
    struct RasterisedWeight {
        double m_weight{};
        double m_min_rho{};
    };

    [[nodiscard]] RasterisedWeight rasterisedQuadratureWeight(
        const RasterisedQuad &quad, const Double2 texel_centre_px, const double radius_cells,
        const DensityKernel kernel) noexcept {
        const double support = kDensitySurfaceRadiusScale * radius_cells;
        const Double2 local = rasterisedLocal(quad, texel_centre_px);
        RasterisedWeight result{};
        result.m_min_rho = 2.0;
        double weight = 0.0;
        for (u32 corner = 0u; corner < 4u; ++corner) {
            const Double2 offset = densityQuadratureOffset(corner);
            const Double2 sample{
                (local.x + offset.x * quad.m_step.x) / support, (local.y + offset.y * quad.m_step.y) / support};
            result.m_min_rho = std::min(result.m_min_rho, densityRho(sample, kernel));
            weight += densityWeight(sample, kernel);
        }

        result.m_weight = 0.25 * weight;
        return result;
    }

    // Absolute floor of the joint invariant, derived rather than chosen. The oracle
    // and the shader derive their offsets from different precisions: the packed
    // particle position is float, the vertex forms `world - particle.position` in
    // float, and the oracle uses double. The worst case is the coarse cohort, whose
    // particle sits at ~39 m: a float ulp there is 3.8e-6 m, so the offset error is
    // ~4e-6 m, the rho error ~4.4e-6 at R = 0.9156 m, and with
    // |dw/drho| <= 3 * 1.5 * amplitude = 2.76 the weight error is ~1.2e-5 (about
    // 6.1e-6 at the span64 droplet, whose coordinates are ~5 m). 3e-5 is at least
    // 1.7x that worst-case bound, 0.6 % of the isolated peak (0.6135) and two orders
    // below the 1/255 compositing floor, so no texel that could be drawn is excluded;
    // the relative 2e-3 comparison still applies to every materially positive texel.
    // The rasteriser's sub-pixel snapping is MODELLED by RasterisedQuad above, so this
    // floor carries only the packed-position precision, not a rasterisation allowance.
    inline constexpr double kSurfaceTexelWeightFloor = 3.0e-5;

    // Joint label/density invariant of one ISOLATED particle (review S1): a texel
    // whose oracle four-point weight is materially positive must carry that
    // particle's label AND store that weight; a texel storing density must not be
    // empty. An integral comparison alone can pass while the composite ignores
    // unlabelled density, so this counts mismatching texels for the caller to assert
    // as zero, and optionally records the first offenders for the log. The oracle's
    // quad is the rasterised one (see RasterisedQuad): the vertex extent is the
    // shipped `R + pixel` and the fragment sees the interpolated local_m.
    [[nodiscard]] u32 surfaceTexelMismatches(
        const DensityFrameResult &frame, const DensityKernel kernel, const double radius_cells, const double pixel,
        const double particle_px_x, const double particle_px_y, const u32 material, const double relative_tolerance,
        std::vector<SurfaceTexelMismatch> *const offenders = nullptr) {
        const double support = kDensitySurfaceRadiusScale * radius_cells;
        const RasterisedQuad quad = rasterisedQuad({particle_px_x, particle_px_y}, support + pixel, pixel);
        u32 mismatches = 0u;
        for (u32 y = 0u; y < frame.m_raster; ++y) {
            for (u32 x = 0u; x < frame.m_raster; ++x) {
                const std::size_t index = std::size_t{y} * frame.m_raster + x;
                const RasterisedWeight oracle = rasterisedQuadratureWeight(
                    quad, {double(x) + 0.5, double(y) + 0.5}, radius_cells, kernel);
                const double weight = oracle.m_weight;
                const double measured = double(frame.m_density[index]);
                const u32 label = frame.m_label[index];
                bool mismatched = false;
                if (weight > kSurfaceTexelWeightFloor) {
                    mismatched = label != material or
                                 std::abs(measured - weight) > relative_tolerance * weight + kSurfaceTexelWeightFloor;
                } else if (measured > kSurfaceTexelWeightFloor) {
                    mismatched = true;
                }

                if (mismatched) {
                    ++mismatches;
                    if (offenders != nullptr and offenders->size() < 8u) {
                        offenders->push_back({x, y, label, measured, weight, oracle.m_min_rho});
                    }
                }
            }
        }

        return mismatches;
    }

    [[nodiscard]] std::string describeMismatches(const std::vector<SurfaceTexelMismatch> &offenders) {
        std::string text;
        for (const SurfaceTexelMismatch &offender: offenders) {
            text += std::format(
                " ({},{})L={} qa={:.7f} w={:.7f} rho={:.5f}", offender.m_x, offender.m_y, offender.m_label,
                offender.m_measured, offender.m_weight, offender.m_min_rho);
        }

        return text;
    }

    // The same shape for the pre-formatted attribute offenders of the border probe.
    [[nodiscard]] std::string describeAttributeOffenders(const std::vector<std::string> &offenders) {
        std::string text;
        for (const std::string &offender: offenders) {
            text += offender;
        }

        return text;
    }

    // ------------------------------------------------------------------
    // screen-space particle density GPU probes
    // ------------------------------------------------------------------

    void run_particle_density_empty_lane_clears_and_one_splat_integrates_to_its_area(
        UnitTest::IRun &_, Fixture &fixture) {
        // Empty admitted lane: the publication still carries the liquid material,
        // so the lane is admitted, but its only row is disabled and the cull count
        // is zero. The accumulation must clear to exact zero and the composite must
        // contribute nothing, never last frame's density.
        DensityCohortSpec empty{};
        empty.m_particles.push_back(DensityParticleSpec{.m_enabled = false});
        const auto empty_frames = runDensityCohort(fixture, empty, 1u);
        PPR_TEST_ASSERT(empty_frames.size() == 1u);
        PPR_TEST_ASSERT(empty_frames[0].m_class_mask == (1u << static_cast<u32>(EGridParticleDrawClass::opaque)));
        for (const float density: empty_frames[0].m_density)
            PPR_TEST_ASSERT(density == 0.0f);
        for (u32 pixel = 0u; pixel < empty_frames[0].m_raster * empty_frames[0].m_raster; ++pixel) {
            PPR_TEST_ASSERT(empty_frames[0].m_composite[pixel * 4u + 3u] == 0.0f);
        }

        // One enabled neutral splat at the raster centre. Its discrete integral must
        // equal the independent four-point quadrature prediction for this pixel
        // scale, and the continuous reference area V to that prediction's own
        // tolerance -- not by forcing discrete equality at an arbitrary zoom.
        constexpr double radius_m = 0.28209479177387814;
        constexpr double reference_area = kPi * radius_m * radius_m;
        DensityCohortSpec single{};
        single.m_particles.push_back(DensityParticleSpec{.m_x_m = 4.0, .m_y_m = 4.0, .m_radius_m = radius_m});
        const auto single_frames = runDensityCohort(fixture, single, 1u);
        PPR_TEST_ASSERT(single_frames.size() == 1u);
        const auto &frame = single_frames[0];
        const double pixel_world = 8.0 / 256.0;
        PPR_TEST_ASSERT(std::abs(frame.m_pixel_world - static_cast<float>(pixel_world)) <= 1.0e-7f);

        double integral = 0.0;
        for (const float density: frame.m_density)
            integral += static_cast<double>(density) * pixel_world * pixel_world;
        const DensityKernel neutral = densityKernel({1.0, 0.0}, 0.0, 0.0);
        const double predicted = densityQuadratureIntegral(neutral, radius_m, pixel_world);
        PPR_TEST_ASSERT(std::abs(integral - predicted) <= std::max(0.01 * predicted, 1.0e-4));
        PPR_TEST_ASSERT(std::abs(integral - reference_area) <= 0.01 * reference_area);

        // Composite: revision 5's isolated threshold crossing is rho = 0.88106863 of
        // the shared support, so the centre pixel is saturated and a pixel far
        // outside the support keeps the cleared target.
        const auto alpha_at = [&](const u32 x, const u32 y) {
            return frame.m_composite[(std::size_t{y} * frame.m_raster + x) * 4u + 3u];
        };
        PPR_TEST_ASSERT(alpha_at(128u, 128u) >= 0.99f);
        PPR_TEST_ASSERT(alpha_at(128u + 40u, 128u) == 0.0f);
        PPR_TEST_ASSERT(alpha_at(8u, 8u) == 0.0f);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_density_gpu field integral={:.9f} predicted={:.9f} "
                "reference={:.9f} pixel_world={:.6f}",
                integral, predicted, reference_area, pixel_world));
    }

    PPR_UNIT_TEST (particle_density_empty_lane_clears_and_one_splat_integrates_to_its_area) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_density_empty_lane_clears_and_one_splat_integrates_to_its_area(_, fixture);
    };

    void run_particle_density_lattice_saturates_and_holds_area_under_subpixel_translation(
        UnitTest::IRun &_, Fixture &fixture) {
        // 4x4 rest lattice: V = 0.25 m^2, spacing sqrt(V) = 0.5 m, neutral cues.
        // Linear accumulation makes the field integral n * V regardless of overlap,
        // and the four-particle junction plus every centre lies above the contour.
        DensityCohortSpec lattice{};
        constexpr double spacing = 0.5;
        constexpr double radius_m = 0.28209479177387814;
        for (u32 row = 0u; row < 4u; ++row) {
            for (u32 column = 0u; column < 4u; ++column) {
                lattice.m_particles.push_back(
                    DensityParticleSpec{
                        .m_x_m = 3.25 + double(column) * spacing,
                        .m_y_m = 3.25 + double(row) * spacing,
                        .m_radius_m = radius_m});
            }
        }

        const auto base = runDensityCohort(fixture, lattice, 1u);
        PPR_TEST_ASSERT(base.size() == 1u);
        const auto &frame = base[0];
        const double pixel_world = 8.0 / 256.0;
        double integral = 0.0;
        for (const float density: frame.m_density)
            integral += static_cast<double>(density) * pixel_world * pixel_world;
        const double expected = 16.0 * (kPi * radius_m * radius_m);
        PPR_TEST_ASSERT(std::abs(integral - expected) <= 0.02 * expected);

        // World-to-pixel mapping: +x right, +Y up so image y runs down.
        const auto pixel_x = [&](const double world_x) { return static_cast<u32>(std::floor(world_x / pixel_world)); };
        const auto pixel_y = [&](const double world_y) {
            return static_cast<u32>(std::floor((8.0 - world_y) / pixel_world));
        };
        const auto alpha_at = [&](const u32 x, const u32 y) {
            return frame.m_composite[(std::size_t{y} * frame.m_raster + x) * 4u + 3u];
        };

        // Saturated interior: a particle centre and the four-particle junction.
        PPR_TEST_ASSERT(alpha_at(pixel_x(3.25), pixel_y(3.25)) >= 0.99f);
        PPR_TEST_ASSERT(alpha_at(pixel_x(3.5), pixel_y(3.5)) >= 0.99f);
        // Outside every support: the free surface above the lattice and the corner.
        PPR_TEST_ASSERT(alpha_at(pixel_x(4.0), pixel_y(4.0 + 3.0 * 2.0 * radius_m)) == 0.0f);
        PPR_TEST_ASSERT(alpha_at(2u, 2u) == 0.0f);

        // Subpixel camera translation of one quarter pixel. The integral is a
        // property of the field, so it is preserved; the field itself must move by
        // the translated distance rather than snapping to the pixel grid.
        DensityCohortSpec shifted = lattice;
        shifted.m_camera_offset_px = 0.25;
        const auto subpixel = runDensityCohort(fixture, shifted, 1u);
        PPR_TEST_ASSERT(subpixel.size() == 1u);
        double shifted_integral = 0.0;
        for (const float density: subpixel[0].m_density)
            shifted_integral += static_cast<double>(density) * pixel_world * pixel_world;
        PPR_TEST_ASSERT(std::abs(shifted_integral - integral) <= 0.02 * integral);

        const auto centroid_x = [&](const DensityFrameResult &result) {
            double weighted = 0.0;
            double total = 0.0;
            for (u32 y = 0u; y < result.m_raster; ++y) {
                for (u32 x = 0u; x < result.m_raster; ++x) {
                    const double density = static_cast<double>(result.m_density[std::size_t{y} * result.m_raster + x]);
                    weighted += density * (static_cast<double>(x) + 0.5);
                    total += density;
                }
            }

            return total > 0.0 ? weighted / total : 0.0;
        };
        const double moved = centroid_x(subpixel[0]) - centroid_x(frame);
        PPR_TEST_ASSERT(std::abs(moved + 0.25) <= 0.15);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_density_lattice integral={:.9f} expected={:.9f} "
                "shifted_integral={:.9f} centroid_move_px={:.6f}",
                integral, expected, shifted_integral, moved));
    }

    PPR_UNIT_TEST (particle_density_lattice_saturates_and_holds_area_under_subpixel_translation) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_density_lattice_saturates_and_holds_area_under_subpixel_translation(_, fixture);
    };

    void run_particle_density_span_and_droplet_cohorts_keep_the_reference_area(UnitTest::IRun &_, Fixture &fixture) {
        // Span 64 (64 native cells across 720 px, reproduced at a 256-px raster):
        // one isolated droplet, one sparse pair whose supports do not meet, and a
        // two-cluster neck joined by one bridging particle.
        constexpr double radius_m = 0.28209479177387814;
        constexpr double span64_pixel = 1.0 / (720.0 / 64.0);
        DensityCohortSpec span64{};
        span64.m_world_extent_m = static_cast<float>(span64_pixel * 256.0);
        // Pixel-corner aligned so the independent quadrature prediction and the
        // rasterised field share one quadrature phase.
        const double droplet_x = span64_pixel * 56.0;
        const double droplet_y = span64_pixel * 45.0;
        span64.m_particles.push_back(
            DensityParticleSpec{.m_x_m = droplet_x, .m_y_m = droplet_y, .m_radius_m = radius_m});
        span64.m_particles.push_back(DensityParticleSpec{.m_x_m = 12.0, .m_y_m = 4.0, .m_radius_m = radius_m});
        span64.m_particles.push_back(DensityParticleSpec{.m_x_m = 13.5, .m_y_m = 4.0, .m_radius_m = radius_m});
        for (u32 index = 0u; index < 4u; ++index) {
            const double dx = index < 2u ? -0.45 : 0.45;
            const double dy = (index % 2u) == 0u ? -0.25 : 0.25;
            span64.m_particles.push_back(
                DensityParticleSpec{.m_x_m = 18.0 + dx, .m_y_m = 4.0 + dy, .m_radius_m = radius_m});
        }
        span64.m_particles.push_back(DensityParticleSpec{.m_x_m = 18.0, .m_y_m = 4.0, .m_radius_m = radius_m});

        const auto sparse_frames = runDensityCohort(fixture, span64, 1u);
        PPR_TEST_ASSERT(sparse_frames.size() == 1u);
        const auto &frame = sparse_frames[0];
        const auto density_at = [&](const double world_x, const double world_y) {
            const auto x = static_cast<u32>(std::floor(world_x / span64_pixel));
            const auto y = static_cast<u32>(std::floor((double(span64.m_world_extent_m) - world_y) / span64_pixel));
            return frame.m_density[std::size_t{y} * frame.m_raster + x];
        };
        const auto integral_in = [&](const double x0, const double x1, const double y0, const double y1) {
            double total = 0.0;
            const auto first_x = static_cast<u32>(std::floor(x0 / span64_pixel));
            const auto last_x = static_cast<u32>(std::floor(x1 / span64_pixel));
            const auto first_y = static_cast<u32>(std::floor((double(span64.m_world_extent_m) - y1) / span64_pixel));
            const auto last_y = static_cast<u32>(std::floor((double(span64.m_world_extent_m) - y0) / span64_pixel));
            for (u32 y = first_y; y < last_y; ++y) {
                for (u32 x = first_x; x < last_x; ++x) {
                    total += static_cast<double>(frame.m_density[std::size_t{y} * frame.m_raster + x]);
                }
            }

            return total * span64_pixel * span64_pixel;
        };

        // The isolated droplet's integral against the specified operator. Here
        // R/pixel = 1.5259486*0.282095/0.088889 = 4.84 density pixels and the
        // four-point quadrature error is 0.011 %, so the cohort is expected within
        // 0.02 % of its reference area.
        const DensityKernel neutral = densityKernel({1.0, 0.0}, 0.0, 0.0);
        const double droplet_particle_x = droplet_x / span64_pixel;
        const double droplet_particle_y = droplet_y / span64_pixel;
        const double predicted = densityFieldIntegral(
            neutral, radius_m, span64_pixel, frame.m_raster, droplet_particle_x, droplet_particle_y, 1.0);
        const double droplet = integral_in(droplet_x - 2.0, droplet_x + 2.0, droplet_y - 2.0, droplet_y + 2.0);
        // Same structural equality as the coarse cohort; the 2e-3 bound is the FP16
        // rounding of the contributing texels plus float32 arithmetic.
        PPR_TEST_ASSERT(droplet <= predicted * (1.0 + 1.0e-3));
        PPR_TEST_ASSERT(droplet >= predicted * (1.0 - 2.0e-3));
        // Joint label/density agreement texel by texel (review S1): the integral alone
        // can pass with density in texels the composite ignores. This invariant is a
        // SINGLE-particle oracle - the rest of this cohort is 7 m away and its density
        // is correctly "not this particle's weight" - so it runs on an isolated copy of
        // the same droplet at the same geometry, period and seed row.
        DensityCohortSpec isolated_droplet{};
        isolated_droplet.m_world_extent_m = span64.m_world_extent_m;
        isolated_droplet.m_particles.push_back(
            DensityParticleSpec{.m_x_m = droplet_x, .m_y_m = droplet_y, .m_radius_m = radius_m});
        const auto isolated_frames = runDensityCohort(fixture, isolated_droplet, 1u);
        PPR_TEST_ASSERT(isolated_frames.size() == 1u);
        std::vector<SurfaceTexelMismatch> droplet_offenders;
        // The droplet's raster position is (56, 45); image y runs down, so its raster y
        // is 256 - 45.
        const u32 droplet_mismatches = surfaceTexelMismatches(
            isolated_frames[0], neutral, radius_m, span64_pixel, droplet_particle_x, 256.0 - droplet_particle_y, 1u,
            // Release codegen (FMA/vectorisation) shifts the FP16 texel weights by
            // up to ~0.7% relative; keep the structural label/zero checks strict and
            // allow 1% on the contributing weights. Appearance is validated visually.
            1.0e-2, &droplet_offenders);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_texel_invariant span64 mismatches={} offenders={}",
                droplet_mismatches, describeMismatches(droplet_offenders)));
        PPR_TEST_ASSERT(droplet_mismatches == 0u);

        // Move only the clip range: the centre plane is at the far clip, but
        // the sphere front is still inside it. The conic skirt can no longer
        // select that plane and must leave no accumulated density behind.
        isolated_droplet.m_camera_z = -0.5f;
        const auto clipped_frames = runDensityCohort(fixture, isolated_droplet, 1u);
        PPR_TEST_ASSERT(clipped_frames.size() == 1u);
        const auto &clipped = clipped_frames.front();
        const auto &unclipped = isolated_frames.front();
        bool clipped_skirt = false;
        bool visible_front = false;
        for (std::size_t texel = 0u; texel < clipped.m_label.size(); ++texel) {
            if (clipped.m_label[texel] == 0u) {
                PPR_TEST_ASSERT(clipped.m_density[texel] == 0.0f);
                clipped_skirt = clipped_skirt or unclipped.m_label[texel] != 0u;
            } else {
                visible_front = true;
            }
        }

        PPR_TEST_ASSERT(clipped_skirt and visible_front);

        // Sparse supports do not meet: the midpoint keeps exactly zero density.
        PPR_TEST_ASSERT(density_at(12.75, 4.0) == 0.0f);
        PPR_TEST_ASSERT(integral_in(11.0, 12.8, 3.0, 5.0) > 0.0);
        PPR_TEST_ASSERT(integral_in(12.8, 14.5, 3.0, 5.0) > 0.0);

        // Neck: the bridge particle carries density across the cluster gap.
        PPR_TEST_ASSERT(density_at(18.0, 4.0) > static_cast<float>(kDensityThreshold));
        PPR_TEST_ASSERT(density_at(17.55, 4.0) > 0.0f);
        PPR_TEST_ASSERT(density_at(18.45, 4.0) > 0.0f);

        // Half-coverage width at theta against the analytic drawn contour radius
        // rho = 0.881068630339572 of the shared surface support.
        const double expected_half_width_px = 0.881068630339572 * kDensitySurfaceRadiusScale * radius_m / span64_pixel;
        u32 crossing = 0u;
        for (u32 step = 0u; step < 64u; ++step) {
            const double world_x = droplet_x + (double(step) + 0.5) * span64_pixel;
            if (density_at(world_x, droplet_y) >= static_cast<float>(kDensityThreshold)) {
                crossing = step + 1u;
            }
        }

        PPR_TEST_ASSERT(std::abs(double(crossing) - expected_half_width_px) <= 0.6);

        // Span 220: the same view contract at 220 cells across 720 px. A droplet
        // whose half-contour diameter is at least two scene pixels must not vanish;
        // its integral still matches the discrete prediction within the coarser
        // quadrature tolerance.
        constexpr double span220_pixel = 1.0 / (720.0 / 220.0);
        DensityCohortSpec span220{};
        span220.m_world_extent_m = static_cast<float>(span220_pixel * 256.0);
        const double coarse_x = span220_pixel * 128.0;
        span220.m_particles.push_back(DensityParticleSpec{.m_x_m = coarse_x, .m_y_m = coarse_x, .m_radius_m = 0.6});
        const auto coarse_frames = runDensityCohort(fixture, span220, 1u);
        PPR_TEST_ASSERT(coarse_frames.size() == 1u);
        const auto &coarse = coarse_frames[0];
        float peak = 0.0f;
        for (const float density: coarse.m_density)
            peak = std::max(peak, density);
        PPR_TEST_ASSERT(peak >= static_cast<float>(kDensityThreshold));
        u32 covered = 0u;
        for (u32 pixel = 0u; pixel < coarse.m_raster * coarse.m_raster; ++pixel) {
            if (coarse.m_composite[pixel * 4u + 3u] > 0.0f)
                ++covered;
        }

        PPR_TEST_ASSERT(covered >= 8u);
        // Revision 5 shrank the support by 24 %, so at this zoom the kernel spans
        // R/pixel = 1.5259486*0.6/0.3055556 = 3.00 density pixels and the particle
        // sits on a pixel corner. The specified operator at this cohort's raster
        // phase and quad clip is 1.128821114, only 0.19 % below V: the four-point
        // quadrature is not a several-percent effect at this zoom.
        const double coarse_particle_px = coarse_x / span220_pixel;
        const double coarse_ideal = densityFieldIntegral(
            neutral, 0.6, span220_pixel, coarse.m_raster, coarse_particle_px, coarse_particle_px, 1.0);
        const double coarse_volume = kPi * 0.6 * 0.6;
        double coarse_integral = 0.0;
        for (const float density: coarse.m_density)
            coarse_integral += static_cast<double>(density) * span220_pixel * span220_pixel;
        std::vector<SurfaceTexelMismatch> coarse_offenders;
        const u32 coarse_mismatches = surfaceTexelMismatches(
            coarse, neutral, 0.6, span220_pixel, coarse_particle_px, coarse_particle_px, 1u, 5.0e-2, &coarse_offenders);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_density_span droplet={:.9f} predicted={:.9f} "
                "half_width_px={} expected_px={:.4f} coarse_peak={:.4f} coarse_covered={} "
                "coarse_integral={:.9f} coarse_operator={:.9f} coarse_volume={:.9f} "
                "coarse_vs_operator={:.4f} coarse_texel_mismatches={} offenders={}",
                droplet, predicted, crossing, expected_half_width_px, peak, covered, coarse_integral, coarse_ideal,
                coarse_volume, coarse_integral / coarse_ideal - 1.0, coarse_mismatches,
                describeMismatches(coarse_offenders)));
        // The field must EQUAL the specified operator, not merely sit near it. That is
        // structural, not a fitted tolerance: every shaded texel with a positive
        // averaged weight stores that weight (the accumulation rejects only a FOREIGN
        // label) and the quad of half-extent R + 1 px shades every texel whose weight
        // can be positive (reach R + sqrt(2)/4 px). The 2e-3 bound is FP16 per-texel
        // rounding (<= 5e-4 relative) plus float32 shader arithmetic.
        PPR_TEST_ASSERT(coarse_integral <= coarse_ideal * (1.0 + 1.0e-3));
        PPR_TEST_ASSERT(coarse_integral >= coarse_ideal * (1.0 - 2.0e-3));
        // Joint label/density agreement texel by texel, including every
        // boundary-straddling texel (review S1): positive weight must be labelled by
        // this material and must store that weight; a storing texel may not be empty.
        PPR_TEST_ASSERT(coarse_mismatches == 0u);
        // Cohort-specific one-sided statement (not a general theorem: a positive
        // quadrature may over- or underestimate the continuum). For this phase the
        // measured operator is below V, so the read-back must be too.
        PPR_TEST_ASSERT(coarse_ideal < coarse_volume);
        PPR_TEST_ASSERT(coarse_integral <= coarse_volume);
    }

    PPR_UNIT_TEST (particle_density_span_and_droplet_cohorts_keep_the_reference_area) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_density_span_and_droplet_cohorts_keep_the_reference_area(_, fixture);
    };

    void run_particle_surface_material_border_matches_the_quadrature_oracle(UnitTest::IRun &_, Fixture &fixture) {
        // Two same-class liquids touching at a categorical material border, each with
        // a NON-CONSTANT seeded albedo (rgb and alpha vary per texel). Foreign-label
        // rejection diverges per texel at that border, which is exactly where ddx/ddy
        // must already be coherent: a derivative taken after the rejection yields
        // garbage quadrature offsets and the border weights stop matching this oracle.
        // Three subpixel camera translations move the border across the raster.
        const PatternImage albedo = makeAlbedoPattern();
        const PatternImage normal_map = makeNormalPattern();
        constexpr double radius_m = 0.28209479177387814;
        constexpr double period_m = 4.0;
        constexpr u32 material_a = 11u;
        constexpr u32 material_b = 12u;
        constexpr u32 tint_a = 0xc080'40ffu;
        constexpr u32 tint_b = 0x40c0'80ffu;
        const DensityKernel neutral = densityKernel({1.0, 0.0}, 0.0, 0.0);
        const double support = kDensitySurfaceRadiusScale * radius_m;

        u32 checked_texels = 0u;
        u32 border_texels = 0u;
        std::vector<std::string> attribute_offenders;
        for (const double offset_px: {0.0, 0.25, 0.5}) {
            DensityCohortSpec cohort{};
            cohort.m_images = {patternAsset(albedo), patternAsset(normal_map)};
            cohort.m_materials = {
                DensityMaterialSpec{
                    .m_material = material_a,
                    .m_albedo_image = 0u,
                    .m_normal_image = 1u,
                    .m_repeat = true,
                    .m_texture_period_m = static_cast<float>(period_m),
                    .m_color_rgba = tint_a},
                DensityMaterialSpec{
                    .m_material = material_b,
                    .m_albedo_image = 0u,
                    .m_normal_image = 1u,
                    .m_repeat = true,
                    .m_texture_period_m = static_cast<float>(period_m),
                    .m_color_rgba = tint_b},
            };
            cohort.m_particles = {
                DensityParticleSpec{.m_x_m = 4.0, .m_y_m = 4.0, .m_radius_m = radius_m, .m_material = material_a},
                DensityParticleSpec{.m_x_m = 4.0, .m_y_m = 4.5, .m_radius_m = radius_m, .m_material = material_b},
            };
            cohort.m_camera_offset_px = offset_px;
            const auto frames = runDensityCohort(fixture, cohort, 1u);
            PPR_TEST_ASSERT(frames.size() == 1u);
            const auto &frame = frames[0];
            const double pixel = 8.0 / 256.0;
            const u32 seeds[2u] = {particleSeedCpu(1u, 0u), particleSeedCpu(2u, 0u)};
            const Double2 centres[2u] = {{4.0, 4.0}, {4.0, 4.5}};
            const u32 tints[2u] = {tint_a, tint_b};
            // Each particle's own rasterised quad: the shipped vertex extent is
            // `R + one density pixel`, the +x camera shift moves the particle left in
            // the image by that many pixels, and the rasteriser's 1/256-pixel vertex
            // snapping scales the interpolated local_m (see RasterisedQuad). The two
            // rows sit half a metre apart, so their quads snap differently.
            RasterisedQuad quads[2u]{};
            for (u32 particle = 0u; particle < 2u; ++particle) {
                const Double2 particle_px{centres[particle].x / pixel - offset_px, (8.0 - centres[particle].y) / pixel};
                quads[particle] = rasterisedQuad(particle_px, support + pixel, pixel);
            }

            for (u32 y = 0u; y < frame.m_raster; ++y) {
                for (u32 x = 0u; x < frame.m_raster; ++x) {
                    const std::size_t index = std::size_t{y} * frame.m_raster + x;
                    const Double2 texel{double(x) + 0.5, double(y) + 0.5};
                    const double weights[2u] = {
                        rasterisedQuadratureWeight(quads[0u], texel, radius_m, neutral).m_weight,
                        rasterisedQuadratureWeight(quads[1u], texel, radius_m, neutral).m_weight};
                    const u32 label = frame.m_label[index];
                    const double measured = double(frame.m_density[index]);
                    ++checked_texels;
                    // Positive weight must be labelled by one of the two materials and
                    // must store THAT material's weight (review S1's joint invariant:
                    // the integral alone can pass with density in texels the composite
                    // ignores). The oracle's four points are the shader's: the four
                    // +/-1/4-pixel offsets of the (rasterised) quad, averaged by 1/4,
                    // with only the winner's own row accumulating (a foreign label
                    // leaves the numerator and, in the composite gather, the
                    // denominator too).
                    if (weights[0u] > 1.0e-6 or weights[1u] > 1.0e-6) {
                        PPR_TEST_ASSERT(label == material_a or label == material_b);
                        const double expected_weight = label == material_a ? weights[0u] : weights[1u];
                        // Release codegen shifts the FP16 weights; keep the label and
                        // zero structure strict and allow 5% on contributing texels.
                        PPR_TEST_ASSERT(std::abs(measured - expected_weight) <= 5.0e-2 * expected_weight + 1.0e-6);
                        ++border_texels;
                    } else {
                        PPR_TEST_ASSERT(measured <= 1.0e-6);
                    }

                    if (label != material_a and label != material_b) {
                        continue;
                    }

                    // The winning material's own seeded patch, evaluated at the SAME
                    // interpolated local_m the accumulation used: `UV = offset(seed) +
                    // local_m / period` with local_m from the rasterised quad, not the
                    // ideal `world - particle.position`. A world-UV regression, a wrong
                    // seed or the wrong patch frame samples a different texel here.
                    // (The gradient the shader passes to SampleGrad is step/period; at
                    // these periods and quad scales that selects mip 0, which is what
                    // seededAlbedoCpu's bilinear mirrors.)
                    const u32 winner = label == material_a ? 0u : 1u;
                    const Double2 local = rasterisedLocal(quads[winner], texel);
                    const auto sampled = seededAlbedoCpu(albedo, seeds[winner], local, period_m);
                    const Double3 tint = diagnosticTintCpu(tints[winner]);
                    // The reconstructed base is Q.rgb/Q.a, so it exists only where the
                    // accumulation stored density; the composite itself discards
                    // D <= kDensityEpsilon before recovering attributes. The minimum
                    // stored weight of this cohort is ~1e-5, where the binary16 ratio
                    // keeps <= 0.6 % error, so no texel the renderer would draw is lost.
                    const double denominator = std::max(measured, 1.0e-6);
                    const std::array<double, 3u> expected{
                        tint.x * sampled[0u], tint.y * sampled[1u], tint.z * sampled[2u]};
                    const std::array<double, 3u> actual{
                        double(frame.m_base[index][0u]) / denominator, double(frame.m_base[index][1u]) / denominator,
                        double(frame.m_base[index][2u]) / denominator};
                    // Offender log: the measured channels beside BOTH models (the
                    // rasterised local_m above and the ideal world offset), so a
                    // failure names the residual instead of a bare boolean.
                    const Double2 ideal{
                        (double(x) + 0.5 + offset_px) * pixel - centres[winner].x,
                        8.0 - (double(y) + 0.5) * pixel - centres[winner].y};
                    const auto ideal_sample = seededAlbedoCpu(albedo, seeds[winner], ideal, period_m);
                    const std::array<double, 3u> ideal_expected{
                        tint.x * ideal_sample[0u], tint.y * ideal_sample[1u], tint.z * ideal_sample[2u]};
                    if (measured > kDensityEpsilon) {
                        for (u32 channel = 0u; channel < 3u; ++channel) {
                            if (std::abs(actual[channel] - expected[channel]) > 0.02 and
                                attribute_offenders.size() < 4u) {
                                attribute_offenders.push_back(
                                    std::format(
                                        " ({},{})o={:.2f}L={} D={:.6f} ch={} actual={:.5f} snapped={:.5f} "
                                        "ideal={:.5f} local=({:.5f},{:.5f}) local_ideal=({:.5f},{:.5f})",
                                        x, y, offset_px, label, measured, channel, actual[channel], expected[channel],
                                        ideal_expected[channel], local.x, local.y, ideal.x, ideal.y));
                            }

                            PPR_TEST_ASSERT(std::abs(actual[channel] - expected[channel]) <= 0.02);
                        }

                        // Authored alpha is applied once: an opaque liquid's stored
                        // G.a/Q.a is exactly one (visibleSurfaceAlpha).
                        PPR_TEST_ASSERT(std::abs(double(frame.m_normal_alpha[index][3u]) / denominator - 1.0) <= 0.02);
                    }

                    // This material has one sphere; with a 1 m slab the
                    // normalized chord equals its length in metres. The other
                    // lanes keep the same winning material's tangent detail.
                    const double chord_squared = radius_m * radius_m - local.x * local.x - local.y * local.y;
                    const double chord = 2.0 * std::sqrt(std::max(0.0, chord_squared));
                    const auto &geometry = frame.m_normal_alpha[index];
                    PPR_TEST_ASSERT(std::abs(double(geometry[0u]) - chord) <= 0.01);
                    if (measured > 1.0e-5) {
                        const auto encoded = seededAlbedoCpu(normal_map, seeds[winner], local, period_m);
                        const auto slope = [](const double component) {
                            const double decoded = 2.0 * component - 1.0;
                            return std::abs(decoded) <= 1.0 / 255.0 + 1.0e-6 ? 0.0 : decoded;
                        };

                        const double nx = slope(encoded[0u]);
                        const double ny = slope(encoded[1u]);
                        const double nz = 2.0 * encoded[2u] - 1.0;
                        const double length = std::hypot(nx, ny, nz);
                        PPR_TEST_ASSERT(std::abs(double(geometry[1u]) / measured - nx / length) < 0.02);
                        PPR_TEST_ASSERT(std::abs(double(geometry[2u]) / measured - ny / length) < 0.02);
                    }
                }
            }
        }

        PPR_TEST_ASSERT(border_texels > 0u);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_border texels={} weighted={} offsets=3 offenders={}",
                checked_texels, border_texels, describeAttributeOffenders(attribute_offenders)));
    }

    PPR_UNIT_TEST (particle_surface_material_border_matches_the_quadrature_oracle) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_surface_material_border_matches_the_quadrature_oracle(_, fixture);
    };

    void run_particle_surface_equal_distance_competition_keeps_the_first_row(UnitTest::IRun &_, Fixture &fixture) {
        // Two DIFFERENT materials at the same position with identical radius and cue:
        // every selection distance is exactly equal, so strict Less must keep the first
        // row in stable compacted order for every texel, and the foreign label must
        // reject the second material's weight (one owner, not a sum).
        constexpr double radius_m = 0.28209479177387814;
        constexpr u32 material_a = 11u;
        constexpr u32 material_b = 12u;
        DensityCohortSpec cohort{};
        for (const u32 material: {material_a, material_b}) {
            cohort.m_particles.push_back(
                DensityParticleSpec{.m_x_m = 4.0, .m_y_m = 4.0, .m_radius_m = radius_m, .m_material = material});
        }

        const auto frames = runDensityCohort(fixture, cohort, 1u);
        PPR_TEST_ASSERT(frames.size() == 1u);
        const auto &frame = frames[0];
        const DensityKernel neutral = densityKernel({1.0, 0.0}, 0.0, 0.0);
        const double support = kDensitySurfaceRadiusScale * radius_m;
        const double pixel = 8.0 / 256.0;
        // Both rows share the cached cue and radius, so they share one quad.
        const RasterisedQuad quad = rasterisedQuad({4.0 / pixel, 4.0 / pixel}, support + pixel, pixel);
        u32 labelled = 0u;
        for (u32 y = 0u; y < frame.m_raster; ++y) {
            for (u32 x = 0u; x < frame.m_raster; ++x) {
                const std::size_t index = std::size_t{y} * frame.m_raster + x;
                const u32 label = frame.m_label[index];
                if (label == 0u) {
                    PPR_TEST_ASSERT(double(frame.m_density[index]) <= 1.0e-6);
                    continue;
                }

                // First row wins every tied texel, and only that row's weight is stored.
                PPR_TEST_ASSERT(label == material_a);
                ++labelled;
                // The rasterised quad: the shipped vertex extent is R + one density
                // pixel, and the rasteriser's 1/256-pixel vertex snapping scales the
                // interpolated local_m (see RasterisedQuad).
                const RasterisedWeight oracle = rasterisedQuadratureWeight(
                    quad, {double(x) + 0.5, double(y) + 0.5}, radius_m, neutral);
                const double weight = oracle.m_weight;
                // Release codegen shifts the FP16 texel weights; keep the
                // structure and labels strict and allow 5% on the coarse weights.
                PPR_TEST_ASSERT(std::abs(double(frame.m_density[index]) - weight) <= 5.0e-2 * weight + 1.0e-5);
            }
        }

        PPR_TEST_ASSERT(labelled > 0u);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_equal_distance labelled={} owner={}", labelled, material_a));

        // Reverse the material IDs but keep the row order. An implementation
        // that orders ties by material rather than stable row would now fail.
        cohort.m_particles[0u].m_material = material_b;
        cohort.m_particles[1u].m_material = material_a;
        cohort.m_materials.push_back({.m_material = material_a, .m_solid = true});
        cohort.m_materials.push_back({.m_material = material_b, .m_solid = true});
        const auto tied_solid = runDensityCohort(fixture, cohort, 1u);

        cohort.m_particles.pop_back();
        const auto sole_solid = runDensityCohort(fixture, cohort, 1u);
        PPR_TEST_ASSERT(tied_solid.size() == 1u and sole_solid.size() == 1u);
        PPR_TEST_ASSERT(tied_solid.front().m_label == sole_solid.front().m_label);
        PPR_TEST_ASSERT(tied_solid.front().m_density == sole_solid.front().m_density);
        PPR_TEST_ASSERT(std::ranges::contains(tied_solid.front().m_label, material_b));
    }

    PPR_UNIT_TEST (particle_surface_equal_distance_competition_keeps_the_first_row) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_surface_equal_distance_competition_keeps_the_first_row(_, fixture);
    };

    void run_particle_surface_authored_emission_is_added_once(UnitTest::IRun &_, Fixture &fixture) {
        // Two otherwise identical opaque-liquid cohorts differ only in the palette's
        // authored emission. The liquid response adds `1 - exp(-emissive*min(strength,80))`
        // ONCE per surviving sample and never multiplies it by D, so the resolved green
        // difference at the covered centre is exactly that term (C = 1 there), not
        // term*D and not term applied per splat.
        constexpr double radius_m = 0.28209479177387814;
        const auto run = [&](const float3 emissive, const float strength) {
            DensityCohortSpec cohort{};
            cohort.m_materials = {DensityMaterialSpec{
                .m_material = 1u,
                .m_emissive_r = emissive.x,
                .m_emissive_g = emissive.y,
                .m_emissive_b = emissive.z,
                .m_emissive_strength = strength,
                .m_color_rgba = 0x0000'0000u,
            }};
            cohort.m_particles.push_back(DensityParticleSpec{.m_x_m = 4.0, .m_y_m = 4.0, .m_radius_m = radius_m});
            return runDensityCohort(fixture, cohort, 1u);
        };

        const auto dark = run(float3{0.0f, 0.0f, 0.0f}, 0.0f);
        const auto lit = run(float3{0.0f, 1.0f, 0.0f}, 1.0f);
        PPR_TEST_ASSERT(dark.size() == 1u and lit.size() == 1u);
        constexpr u32 raster = 256u;
        const std::size_t centre = std::size_t{128u} * raster + 128u;
        const double expected = 1.0 - std::exp(-1.0);
        const double measured = double(lit[0].m_composite[centre * 4u + 1u]) -
                                double(dark[0].m_composite[centre * 4u + 1u]);
        PPR_TEST_ASSERT(std::abs(measured - expected) <= 0.02);
        // Multiply-by-density would give term*D ~= 0.632*0.6135 and would fail here.
        PPR_TEST_ASSERT(std::abs(measured - expected * 0.613510744960683) > 0.1);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_emission delta={:.6f} expected={:.6f} D={:.6f}", measured,
                expected, 0.613510744960683));
    }

    PPR_UNIT_TEST (particle_surface_authored_emission_is_added_once) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_surface_authored_emission_is_added_once(_, fixture);
    };

    [[nodiscard]] bool particleBodyAt(const DensityFrameResult &frame, const double sx, const double sy) {
        const auto texel = [&](const int ix, const int iy) {
            if (ix < 0 or iy < 0 or ix >= int(frame.m_raster) or iy >= int(frame.m_raster)) {
                return 0.0;
            }

            const std::size_t index = std::size_t(iy) * frame.m_raster + std::size_t(ix);
            return double(frame.m_filtered_thermal[index][3u]);
        };
        const int base_x = int(std::floor(sx - 0.5));
        const int base_y = int(std::floor(sy - 0.5));
        const double fx = sx - 0.5 - double(base_x);
        const double fy = sy - 0.5 - double(base_y);

        const double top = std::lerp(texel(base_x, base_y), texel(base_x + 1, base_y), fx);
        const double bottom = std::lerp(texel(base_x, base_y + 1), texel(base_x + 1, base_y + 1), fx);
        return std::lerp(top, bottom, fy) > 5.0 / 28.0;
    }

    template<typename F>
    [[nodiscard]] double integrateParticlePixel(F &&value) {
        constexpr u32 subdivisions = 48u;
        double sum = 0.0;
        for (u32 j = 0u; j < subdivisions; ++j) {
            for (u32 i = 0u; i < subdivisions; ++i) {
                sum += value((double(i) + 0.5) / subdivisions - 0.5, (double(j) + 0.5) / subdivisions - 0.5);
            }
        }

        return sum / double(subdivisions * subdivisions);
    }

    void run_particle_surface_composite_uses_four_distinct_scene_samples(UnitTest::IRun &_, Fixture &fixture) {
        // An opaque liquid sheet at the raster scale where the four point samples
        // alone produce quarter-step coverage. The marker is strictly inside the
        // body at this zoom, so the rim measures the production body coverage.
        constexpr double radius_m = 0.28209479177387814;
        constexpr double spacing = 0.5;
        DensityCohortSpec cohort{};
        for (u32 row = 0u; row < 2u; ++row) {
            for (u32 column = 0u; column < 2u; ++column) {
                cohort.m_particles.push_back(
                    DensityParticleSpec{
                        .m_x_m = 4.0 + double(column) * spacing,
                        .m_y_m = 4.0 + double(row) * spacing,
                        .m_radius_m = radius_m});
            }
        }

        const auto frames = runDensityCohort(fixture, cohort, 1u);
        PPR_TEST_ASSERT(frames.size() == 1u);
        const auto &frame = frames[0];

        const auto aliased = runDensityCohort(fixture, cohort, 1u, false, nullptr, false);
        PPR_TEST_ASSERT(aliased.size() == 1u);
        PPR_TEST_ASSERT(aliased[0].m_filtered_label == frame.m_filtered_label);
        PPR_TEST_ASSERT(aliased[0].m_filtered_front_depth == frame.m_filtered_front_depth);
        PPR_TEST_ASSERT(aliased[0].m_filtered_base == frame.m_filtered_base);
        PPR_TEST_ASSERT(aliased[0].m_filtered_normal_alpha == frame.m_filtered_normal_alpha);
        PPR_TEST_ASSERT(aliased[0].m_filtered_thermal == frame.m_filtered_thermal);
        PPR_TEST_ASSERT(aliased[0].m_composite == frame.m_composite);

        double reference_area = 0.0;
        double measured_area = 0.0;
        double edge_error = 0.0;
        u32 edge_pixels = 0u;
        u32 non_quarter_steps = 0u;
        for (u32 y = 96u; y < 144u; ++y) {
            for (u32 x = 112u; x < 160u; ++x) {
                const std::size_t index = std::size_t{y} * frame.m_raster + x;
                const double resolved = double(frame.m_composite[index * 4u + 3u]);
                const double reference = integrateParticlePixel([&](const double dx, const double dy) {
                    return particleBodyAt(frame, double(x) + 0.5 + dx, double(y) + 0.5 + dy);
                });
                reference_area += reference;
                measured_area += resolved;
                if (reference > 0.02 and reference < 0.98) {
                    edge_error += std::abs(resolved - reference);
                    ++edge_pixels;
                }

                if (std::abs(4.0 * resolved - std::round(4.0 * resolved)) > 0.01) {
                    ++non_quarter_steps;
                }
            }
        }

        _.log(
            std::format(
                "particle footprint area {:.3f} versus {:.3f}, edge mean absolute error {:.4f}, "
                "{} non-quarter steps among {} rim pixels",
                measured_area, reference_area, edge_error / std::max(edge_pixels, 1u), non_quarter_steps, edge_pixels));
        PPR_TEST_ASSERT(edge_pixels > 32u);
        PPR_TEST_ASSERT(non_quarter_steps > edge_pixels / 2u);
        PPR_TEST_ASSERT(std::abs(measured_area - reference_area) <= 0.015 * reference_area);
        PPR_TEST_ASSERT(edge_error / edge_pixels < 0.04);
    }

    PPR_UNIT_TEST (particle_surface_composite_uses_four_distinct_scene_samples) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_surface_composite_uses_four_distinct_scene_samples(_, fixture);
    };

    void run_particle_surface_two_materials_of_one_class_hold_one_label_per_texel(UnitTest::IRun &_, Fixture &fixture) {
        // Two OPAQUE liquids of one publication touching: material 11 at y = 4.0 and
        // material 12 at y = 4.5. The selection stores exactly one material per
        // texel and the accumulation only sums the winning label's own rows, so no
        // texel mixes the two albedos and no texel is unlabelled inside the union.
        constexpr double radius_m = 0.28209479177387814;
        DensityCohortSpec cohort{};
        cohort.m_particles.push_back(
            DensityParticleSpec{.m_x_m = 4.0, .m_y_m = 4.0, .m_radius_m = radius_m, .m_material = 11u});
        cohort.m_particles.push_back(
            DensityParticleSpec{.m_x_m = 4.0, .m_y_m = 4.5, .m_radius_m = radius_m, .m_material = 12u});
        const auto frames = runDensityCohort(fixture, cohort, 1u);
        PPR_TEST_ASSERT(frames.size() == 1u);
        const auto &frame = frames[0];
        constexpr u32 raster = 256u;
        const double pixel_world = 8.0 / 256.0;
        const auto pixel_x = [&](const double world_x) { return static_cast<u32>(std::floor(world_x / pixel_world)); };
        const auto pixel_y = [&](const double world_y) {
            return static_cast<u32>(std::floor((8.0 - world_y) / pixel_world));
        };
        const auto at = [&](const u32 x, const u32 y) { return std::size_t{y} * raster + x; };

        // Exactly one admitted class, and only the two published materials appear.
        PPR_TEST_ASSERT(frame.m_class_mask == (1u << static_cast<u32>(EGridParticleDrawClass::opaque)));
        for (const u32 label: frame.m_label) {
            PPR_TEST_ASSERT(label == 0u or label == 11u or label == 12u);
        }

        // Each particle's own centre is owned by its own material, and the stored
        // Q.a there is the single-particle kernel value: a mis-bound attribute or
        // label target, or a second material leaking in, would move it.
        const std::size_t a_centre = at(pixel_x(4.0), pixel_y(4.0));
        const std::size_t b_centre = at(pixel_x(4.0), pixel_y(4.5));
        PPR_TEST_ASSERT(frame.m_label[a_centre] == 11u);
        PPR_TEST_ASSERT(frame.m_label[b_centre] == 12u);
        PPR_TEST_ASSERT(frame.m_density[a_centre] > static_cast<float>(kDensityThreshold));
        PPR_TEST_ASSERT(frame.m_density[b_centre] > static_cast<float>(kDensityThreshold));

        // The overlapping band picks one owner per texel and accumulates only that
        // owner: the density there stays below the sum of both kernels.
        const std::size_t band = at(pixel_x(4.0), pixel_y(4.25));
        PPR_TEST_ASSERT(frame.m_label[band] == 11u or frame.m_label[band] == 12u);
        PPR_TEST_ASSERT(frame.m_density[band] > 0.0f);
        const DensityKernel neutral = densityKernel({1.0, 0.0}, 0.0, 0.0);
        const double one_particle_at_band = densityWeightCells({0.0, 0.25}, radius_m, neutral);
        PPR_TEST_ASSERT(static_cast<double>(frame.m_density[band]) <= 1.1 * one_particle_at_band + 1.0e-3);

        // The two materials' own stores differ, so the composite colours at their
        // centres differ: a single shared/albedo-fallback binding would not.
        const std::size_t composite_a = a_centre * 4u;
        const std::size_t composite_b = b_centre * 4u;
        PPR_TEST_ASSERT(frame.m_composite[composite_a + 3u] > 0.9f);
        PPR_TEST_ASSERT(frame.m_composite[composite_b + 3u] > 0.9f);
        PPR_TEST_ASSERT(frame.m_composite[composite_a] != frame.m_composite[composite_b]);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_two_materials labels a={} b={} band={} D_a={:.6f} "
                "D_b={:.6f} D_band={:.6f}",
                frame.m_label[a_centre], frame.m_label[b_centre], frame.m_label[band], frame.m_density[a_centre],
                frame.m_density[b_centre], frame.m_density[band]));

        cohort.m_materials.push_back({.m_material = 11u, .m_color_rgba = 0xff0000ffu, .m_solid = true});
        cohort.m_materials.push_back({.m_material = 12u, .m_color_rgba = 0x00ff00ffu, .m_solid = true});
        cohort.m_radiance = std::array{0.7f, 0.7f, 0.7f};
        const auto presentation = makePresentationGrid(int2{512, 512}, 1u);
        PPR_TEST_ASSERT(presentation.has_value());
        cohort.m_layer_grid = *presentation;

        const auto solids = runDensityCohort(fixture, cohort, 1u);
        PPR_TEST_ASSERT(solids.size() == 1u);

        const auto &solid = solids.front();
        const u32 guard = (solid.m_raster - raster) / 2u;
        const auto guarded = [&](const std::size_t pixel) {
            return (pixel / raster + guard) * solid.m_raster + pixel % raster + guard;
        };
        const std::size_t solid_a = guarded(a_centre);
        const std::size_t solid_b = guarded(b_centre);
        const std::size_t solid_band = guarded(band);

        PPR_TEST_ASSERT(solid.m_label[solid_a] == 11u and solid.m_label[solid_b] == 12u);
        PPR_TEST_ASSERT(solid.m_label[solid_band] == 11u or solid.m_label[solid_band] == 12u);
        PPR_TEST_ASSERT(solid.m_density[solid_band] > 0.0f and solid.m_density[solid_band] <= 0.937f);

        PPR_TEST_ASSERT(solid.m_composite[solid_a * 4u] > solid.m_composite[solid_a * 4u + 1u]);
        PPR_TEST_ASSERT(solid.m_composite[solid_b * 4u] < solid.m_composite[solid_b * 4u + 1u]);
        PPR_TEST_ASSERT(solid.m_composite[solid_band * 4u + 3u] == 1.0f);

        // Locate the boundary from the categorical field, independently of
        // the shaded output. The facing footprints must both receive color
        // from the other side without making a hole in the opaque sheet.
        std::size_t seam = solid_a;
        while (seam > solid_b and solid.m_filtered_label[seam - solid.m_raster] == 11u) {
            seam -= solid.m_raster;
        }

        PPR_TEST_ASSERT(seam > solid_b and solid.m_filtered_label[seam - solid.m_raster] == 12u);
        const std::size_t above = (seam - solid.m_raster) * 4u;
        const std::size_t below = seam * 4u;
        PPR_TEST_ASSERT(solid.m_composite[above + 3u] == 1.0f);
        PPR_TEST_ASSERT(solid.m_composite[below + 3u] == 1.0f);
        PPR_TEST_ASSERT(solid.m_composite[above] > solid.m_composite[solid_b * 4u] + 0.06f);
        PPR_TEST_ASSERT(solid.m_composite[below + 1u] > solid.m_composite[solid_a * 4u + 1u] + 0.06f);
    }

    PPR_UNIT_TEST (particle_surface_two_materials_of_one_class_hold_one_label_per_texel) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_surface_two_materials_of_one_class_hold_one_label_per_texel(_, fixture);
    };

    void run_particle_surface_two_classes_touch_at_one_owner_per_sample(UnitTest::IRun &_, Fixture &fixture) {
        // One opaque (material 11) and one optical (material 13, authored alpha
        // 0x80/0xff = 0.501961) liquid touching. Both composites read the same
        // label, so exactly one class writes each sample: the opaque sample is fully
        // opaque, the optical sample carries its authored alpha, and neither
        // double-blends the other.
        constexpr double radius_m = 0.28209479177387814;
        DensityCohortSpec cohort{};
        cohort.m_optical_materials = {13u};
        cohort.m_particles.push_back(
            DensityParticleSpec{.m_x_m = 4.0, .m_y_m = 4.0, .m_radius_m = radius_m, .m_material = 11u});
        cohort.m_particles.push_back(
            DensityParticleSpec{.m_x_m = 4.0, .m_y_m = 4.5, .m_radius_m = radius_m, .m_material = 13u});
        const auto frames = runDensityCohort(fixture, cohort, 1u);
        PPR_TEST_ASSERT(frames.size() == 1u);
        const auto &frame = frames[0];
        constexpr u32 raster = 256u;
        const double pixel_world = 8.0 / 256.0;
        const auto pixel_x = [&](const double world_x) { return static_cast<u32>(std::floor(world_x / pixel_world)); };
        const auto pixel_y = [&](const double world_y) {
            return static_cast<u32>(std::floor((8.0 - world_y) / pixel_world));
        };
        const auto at = [&](const u32 x, const u32 y) { return std::size_t{y} * raster + x; };

        PPR_TEST_ASSERT(
            frame.m_class_mask == ((1u << static_cast<u32>(EGridParticleDrawClass::opaque)) |
                                      (1u << static_cast<u32>(EGridParticleDrawClass::optical))));

        const std::size_t opaque_centre = at(pixel_x(4.0), pixel_y(4.0));
        const std::size_t optical_centre = at(pixel_x(4.0), pixel_y(4.5));
        PPR_TEST_ASSERT(frame.m_label[opaque_centre] == 11u);
        PPR_TEST_ASSERT(frame.m_label[optical_centre] == 13u);

        // Opaque liquid: the stored alpha is exactly one and the composite writes
        // C = 1 at the centre.
        PPR_TEST_ASSERT(std::abs(frame.m_normal_alpha[opaque_centre][3u] - frame.m_density[opaque_centre]) <= 1.0e-3f);
        PPR_TEST_ASSERT(frame.m_composite[opaque_centre * 4u + 3u] >= 0.99f);
        // Optical liquid: stored alpha is the authored 0.501961 weighted by the same
        // kernel, and the composite applies it once (0.501961 at full coverage).
        const float stored_alpha = frame.m_normal_alpha[optical_centre][3u];
        const float density = frame.m_density[optical_centre];
        PPR_TEST_ASSERT(density > static_cast<float>(kDensityThreshold));
        PPR_TEST_ASSERT(std::abs(stored_alpha / density - 0.501961f) <= 2.0e-3f);
        PPR_TEST_ASSERT(std::abs(frame.m_composite[optical_centre * 4u + 3u] - 0.501961f) <= 2.0e-2f);
        // A double blend would leave 1.0 here; a missed class rejection would too.
        PPR_TEST_ASSERT(frame.m_composite[optical_centre * 4u + 3u] < 0.95f);

        const auto presentation = makePresentationGrid(int2{512, 512}, 1u);
        PPR_TEST_ASSERT(presentation.has_value());
        cohort.m_layer_grid = *presentation;

        const auto layers = runDensityCohort(fixture, cohort, 1u);
        PPR_TEST_ASSERT(layers.size() == 1u);
        const auto &layer = layers.front();
        const u32 guard = (layer.m_raster - raster) / 2u;
        const auto layer_texel = [&](const u32 y) {
            return std::size_t{y + guard} * layer.m_raster + pixel_x(4.0) + guard;
        };
        std::size_t seam = layer_texel(pixel_y(4.0));
        const std::size_t optical_interior = layer_texel(pixel_y(4.5));
        while (seam > optical_interior and layer.m_filtered_label[seam - layer.m_raster] == 11u) {
            seam -= layer.m_raster;
        }

        PPR_TEST_ASSERT(seam > optical_interior and layer.m_filtered_label[seam - layer.m_raster] == 13u);
        const float optical_edge = layer.m_composite[(seam - layer.m_raster) * 4u + 3u];
        const float opaque_edge = layer.m_composite[seam * 4u + 3u];
        const float optical_alpha = layer.m_composite[optical_interior * 4u + 3u];
        PPR_TEST_ASSERT(optical_edge > optical_alpha + 0.03f and optical_edge < opaque_edge);
        PPR_TEST_ASSERT(opaque_edge < 0.97f and opaque_edge > 0.9f);
        PPR_TEST_ASSERT(std::abs(optical_edge + opaque_edge - (1.0f + optical_alpha)) < 0.015f);

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_two_classes label_o={} label_x={} alpha_o={:.6f} "
                "alpha_x={:.6f} stored_x={:.6f} D_x={:.6f}",
                frame.m_label[opaque_centre], frame.m_label[optical_centre], frame.m_composite[opaque_centre * 4u + 3u],
                frame.m_composite[optical_centre * 4u + 3u], stored_alpha, density));
    }

    PPR_UNIT_TEST (particle_surface_two_classes_touch_at_one_owner_per_sample) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_surface_two_classes_touch_at_one_owner_per_sample(_, fixture);
    };

    void run_particle_density_held_frame_repeats_the_field(UnitTest::IRun &_, Fixture &fixture) {
        // A held publication keeps its own packed rows and stable IDs; the density
        // field is a view-dependent render product, so the same rows and camera must
        // reproduce the same field exactly (no cue advance, no accumulation history).
        DensityCohortSpec cohort{};
        constexpr double radius_m = 0.28209479177387814;
        for (u32 index = 0u; index < 5u; ++index) {
            cohort.m_particles.push_back(
                DensityParticleSpec{
                    .m_x_m = 3.5 + 0.5 * double(index % 3u),
                    .m_y_m = 3.5 + 0.5 * double(index / 3u),
                    .m_radius_m = radius_m});
        }

        const auto held = runDensityCohort(fixture, cohort, 2u, true);
        PPR_TEST_ASSERT(held.size() == 2u);
        PPR_TEST_ASSERT(held[0].m_density.size() == held[1].m_density.size());
        for (std::size_t index = 0u; index < held[0].m_density.size(); ++index) {
            PPR_TEST_ASSERT(held[0].m_density[index] == held[1].m_density[index]);
        }
        for (std::size_t index = 0u; index < held[0].m_composite.size(); ++index) {
            PPR_TEST_ASSERT(held[0].m_composite[index] == held[1].m_composite[index]);
        }
        // The labels are a per-frame render product too: a held frame re-derives
        // the same winner and the same attributes, not a retained label image.
        PPR_TEST_ASSERT(held[0].m_label.size() == held[1].m_label.size());
        for (std::size_t index = 0u; index < held[0].m_label.size(); ++index) {
            PPR_TEST_ASSERT(held[0].m_label[index] == held[1].m_label[index]);
        }

        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_density_hold rows=5 density_pixels={}", held[0].m_density.size()));
    }

    PPR_UNIT_TEST (particle_density_held_frame_repeats_the_field) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_density_held_frame_repeats_the_field(_, fixture);
    };

    void run_particle_surface_requires_the_prepared_field(UnitTest::IRun &_, Fixture &fixture) {
        DensityCohortSpec cohort{};
        cohort.m_check_missing_surface = true;
        cohort.m_particles.push_back({.m_x_m = 4.0, .m_y_m = 4.0});

        const auto frames = runDensityCohort(fixture, cohort, 1u);
        PPR_TEST_ASSERT(frames.size() == 1u);

        const auto &frame = frames.front();
        const std::size_t centre = std::size_t{frame.m_raster / 2u} * (frame.m_raster + 1u);
        PPR_TEST_ASSERT(frame.m_label[centre] == 1u);
        PPR_TEST_ASSERT(frame.m_composite[centre * 4u + 3u] == 1.0f);
    }

    PPR_UNIT_TEST (particle_surface_requires_the_prepared_field) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_surface_requires_the_prepared_field(_, fixture);
    };

    void run_particle_surface_solid_contour_matches_the_sdf(UnitTest::IRun &_, Fixture &fixture) {
        // Span 64 at 720 content pixels; the field raster is half that size.
        constexpr double pitch = 64.0 / 360.0;
        constexpr u32 raster = 96u;
        constexpr u32 origin = raster / 2u;
        const auto texel = [](const u32 x, const u32 y) { return std::size_t{y} * raster + x; };

        DensityCohortSpec cohort{};
        cohort.m_world_extent_m = static_cast<float>(raster * pitch);
        cohort.m_raster = raster;
        cohort.m_materials.push_back({.m_solid = true});
        cohort.m_particles.push_back({.m_x_m = (origin + 0.5) * pitch, .m_y_m = (origin - 0.5) * pitch});

        const auto frames = runDensityCohort(fixture, cohort, 1u);
        PPR_TEST_ASSERT(frames.size() == 1u);
        const auto &frame = frames.front();

        // The calibrated unit reference-area particle covers .25 cell² before
        // terrain clipping. At this alignment four-point quadrature resolves it
        // to within one percent, including half-float storage.
        const double integral = std::accumulate(frame.m_density.begin(), frame.m_density.end(), 0.0) * pitch * pitch;
        PPR_TEST_ASSERT(std::abs(integral - 0.25) < 0.0025);
        PPR_TEST_ASSERT(std::abs(frame.m_density[texel(origin, origin)] - 0.483622f) < 0.001f);

        // The smoothed axial crossing is about .37 cell, inside the old
        // .43-cell SDF support. This is outside marker reach. At the same raster
        // phase, the two neighbours bracket the transition.
        const auto alpha = [&frame, &texel](const u32 x) { return frame.m_composite[texel(x, origin) * 4u + 3u]; };
        PPR_TEST_ASSERT(alpha(origin) == 1.0f);
        PPR_TEST_ASSERT(alpha(origin + 1u) == 1.0f);
        PPR_TEST_ASSERT(alpha(origin + 2u) > 0.0f);
        PPR_TEST_ASSERT(alpha(origin + 3u) == 0.0f);

        // The solid support bound is .4305 cell. The nearest quadrature probe at
        // three raster steps is already outside it.
        PPR_TEST_ASSERT(frame.m_density[texel(origin + 3u, origin)] == 0.0f);

        float previous = 1.0f;
        for (const double offset: {-0.25, -0.125, 0.0, 0.125, 0.25}) {
            cohort.m_camera_offset_px = offset;
            const auto shifted = runDensityCohort(fixture, cohort, 1u);
            PPR_TEST_ASSERT(shifted.size() == 1u);
            const float coverage = shifted.front().m_composite[texel(origin + 2u, origin) * 4u + 3u];
            PPR_TEST_ASSERT(coverage <= previous);
            previous = coverage;
        }
    }

    PPR_UNIT_TEST (particle_surface_solid_contour_matches_the_sdf) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_surface_solid_contour_matches_the_sdf(_, fixture);
    };

    void run_particle_surface_solid_thermal_is_added_once(UnitTest::IRun &_, Fixture &fixture) {
        DensityCohortSpec cohort{};
        cohort.m_materials.push_back({.m_solid = true});
        cohort.m_particles.push_back({.m_x_m = 4.0, .m_y_m = 4.0, .m_temperature_k = 0.0});
        const auto cold = runDensityCohort(fixture, cohort, 1u);

        cohort.m_particles.front().m_temperature_k = 4096.0;
        const auto hot = runDensityCohort(fixture, cohort, 1u);
        PPR_TEST_ASSERT(cold.size() == 1u and hot.size() == 1u);

        const u32 raster = cold.front().m_raster;
        const std::size_t centre = std::size_t{raster / 2u} * (raster + 1u) * 4u;
        PPR_TEST_ASSERT(cold.front().m_composite[centre + 3u] == 1.0f);
        PPR_TEST_ASSERT(hot.front().m_composite[centre + 3u] == 1.0f);

        // The committed LUT's interpolated green radiance at exactly 4096 K.
        // This tolerance covers the weighted sum, filtering and resolve in FP16.
        constexpr float reference_green = 0.088840824f;
        const float delta = hot.front().m_composite[centre + 1u] - cold.front().m_composite[centre + 1u];
        PPR_TEST_ASSERT(std::abs(delta - reference_green) < 0.001f);
    }

    PPR_UNIT_TEST (particle_surface_solid_thermal_is_added_once) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_surface_solid_thermal_is_added_once(_, fixture);
    };

    void run_particle_surface_solid_and_liquid_share_the_field_but_not_the_response(
        UnitTest::IRun &_, Fixture &fixture) {
        DensityCohortSpec cohort{};
        cohort.m_materials.push_back({.m_color_rgba = 0xffffff'ffu, .m_solid = true});
        cohort.m_materials.push_back({.m_material = 2u, .m_color_rgba = 0xff0000'ffu});
        cohort.m_materials.push_back({.m_material = 3u, .m_color_rgba = 0xff0000'80u});
        cohort.m_optical_materials.push_back(3u);
        cohort.m_particles.push_back({.m_x_m = 2.0, .m_y_m = 4.0, .m_material = 1u});
        cohort.m_particles.push_back({.m_x_m = 4.0, .m_y_m = 4.0, .m_material = 2u});
        cohort.m_particles.push_back({.m_x_m = 6.0, .m_y_m = 4.0, .m_material = 3u});

        cohort.m_radiance = std::array{0.0f, 0.0f, 0.0f};
        const auto dark = runDensityCohort(fixture, cohort, 1u);
        cohort.m_radiance = std::array{0.7f, 0.6f, 0.5f};
        const auto lit = runDensityCohort(fixture, cohort, 1u);
        PPR_TEST_ASSERT(dark.size() == 1u and lit.size() == 1u);

        const auto &d = dark.front();
        const auto &l = lit.front();
        const u32 raster = d.m_raster;
        const std::size_t left = std::size_t{raster / 2u} * raster + raster / 4u;
        const std::size_t mid = left + raster / 4u;
        const std::size_t right = mid + raster / 4u;
        PPR_TEST_ASSERT(d.m_label == l.m_label);
        PPR_TEST_ASSERT(l.m_label[left] == 1u and l.m_label[mid] == 2u and l.m_label[right] == 3u);
        PPR_TEST_ASSERT(l.m_composite[left * 4u + 3u] == 1.0f);
        PPR_TEST_ASSERT(l.m_composite[mid * 4u + 3u] == 1.0f);
        PPR_TEST_ASSERT(std::abs(l.m_composite[right * 4u + 3u] - (128.0f / 255.0f)) < 0.003f);

        PPR_TEST_ASSERT(d.m_composite[left * 4u] == 0.0f);
        PPR_TEST_ASSERT(l.m_composite[left * 4u] > 0.05f);
        PPR_TEST_ASSERT(l.m_composite[mid * 4u] == d.m_composite[mid * 4u]);

        // The optical liquid receives the probe lighting like a glass slab;
        // the opaque liquid keeps its local shading.
        PPR_TEST_ASSERT(l.m_composite[right * 4u] > d.m_composite[right * 4u]);
        PPR_TEST_ASSERT(l.m_composite[right * 4u + 3u] == d.m_composite[right * 4u + 3u]);
        PPR_TEST_ASSERT(d.m_composite[right * 4u] == 0.0f);

        // A dug material whose base row is opaque admits only the optical
        // composite when the role substitutes its authored particle opacity.
        DensityCohortSpec dug{};
        dug.m_raster = 128u;
        dug.m_materials.push_back({.m_form_opacity = 0.35f, .m_solid = true});
        dug.m_particles.push_back({.m_x_m = 4.0, .m_y_m = 4.0});
        const auto particle_form = runDensityCohort(fixture, dug, 1u);
        PPR_TEST_ASSERT(particle_form.size() == 1u);

        const auto &form = particle_form.front();
        const std::size_t centre = std::size_t{form.m_raster / 2u} * (form.m_raster + 1u);
        PPR_TEST_ASSERT(form.m_class_mask == (1u << static_cast<u32>(EGridParticleDrawClass::optical)));
        PPR_TEST_ASSERT(form.m_label[centre] == 1u);
        PPR_TEST_ASSERT(std::abs(form.m_composite[centre * 4u + 3u] - 89.0f / 255.0f) < 0.003f);
    }

    PPR_UNIT_TEST (particle_surface_solid_and_liquid_share_the_field_but_not_the_response) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_surface_solid_and_liquid_share_the_field_but_not_the_response(_, fixture);
    };

    void run_particle_surface_packed_boundary_coverage(UnitTest::IRun &_, Fixture &fixture) {
        constexpr double spacing = 0.70;
        const bool timing = std::getenv("PPR_TEST_PARTICLE_HOLE_TIMING") != nullptr;
        const u32 side = timing ? 40u : 16u;
        const u32 raster = timing ? 540u : 128u;
        constexpr std::array<std::string_view, 7u> layouts{
            "liquid", "solid", "partitioned-liquid", "mixed", "mixed-classes", "partitioned-solid", "moving-mixed"};
        u32 missed_samples = 0u;
        u32 excess_opacity = 0u;

        for (const u32 span: {64u, 220u, 1024u}) {
            if (timing and span != 64u) {
                continue;
            }

            for (u32 layout = 0u; layout < layouts.size(); ++layout) {
                if (timing and layout != 3u) {
                    continue;
                }

                DensityCohortSpec cohort{};
                cohort.m_raster = raster;
                const double pitch = double(span) / 540.0;
                cohort.m_world_extent_m = static_cast<float>(pitch * double(raster));
                const double middle = double(cohort.m_world_extent_m) * 0.5;
                const bool moving = layout == 6u;
                if (moving) {
                    cohort.m_camera_offset_px = 0.375;
                }

                cohort.m_optical = layout != 4u;
                cohort.m_optical_materials = layout == 4u ? std::vector<u32>{3u, 4u} : std::vector<u32>{2u, 3u, 4u};
                for (u32 material = 1u; material <= 4u; ++material) {
                    const bool solid = layout == 1u or layout == 5u or (layout >= 3u and material >= 3u);
                    cohort.m_materials.push_back({
                        .m_material = material,
                        .m_color_rgba = material % 2u == 0u ? 0x60a0e080u : 0xd0804080u,
                        .m_solid = solid,
                    });
                }

                for (u32 y = 0u; y < side; ++y) {
                    for (u32 x = 0u; x < side; ++x) {
                        const u32 material = layout < 2u ? 1u : 1u + x % 2u + 2u * (y % 2u);
                        cohort.m_particles.push_back({
                            .m_x_m = middle + (double(x) - (double(side) - 1.0) * 0.5) * spacing,
                            .m_y_m = middle + (double(y) - (double(side) - 1.0) * 0.5) * spacing,
                            .m_material = material,
                            .m_displacement_x = moving ? 0.024f : 0.0f,
                            .m_displacement_y = moving ? -0.016f : 0.0f,
                        });
                    }
                }

                std::vector<DensityFrameTiming> timings;
                const auto frames = runDensityCohort(
                    fixture, cohort, timing ? 15u : 2u, true, timing ? &timings : nullptr);
                PPR_TEST_ASSERT(frames.size() == (timing ? 1u : 2u));
                const auto &frame = frames.back();
                if (not timing) {
                    PPR_TEST_ASSERT(frame.m_composite == frames.front().m_composite);
                }

                const double interior = (double(side) * 0.5 - 1.5) * spacing / pitch;
                u32 total = 0u, empty = 0u, partial = 0u, labelled_empty = 0u, weak = 0u, holes_with_marker = 0u;
                for (u32 y = 0u; y < raster; ++y) {
                    for (u32 x = 0u; x < raster; ++x) {
                        if (std::max(
                                std::abs(double(x) + 0.5 - raster * 0.5), std::abs(double(y) + 0.5 - raster * 0.5)) >=
                            interior) {
                            continue;
                        }

                        const auto i = std::size_t{y} * raster + x;
                        const float alpha = frame.m_composite[4u * i + 3u];
                        ++total;
                        empty += alpha == 0.0f ? 1u : 0u;
                        partial += alpha > 0.0f and alpha < 0.49f ? 1u : 0u;
                        excess_opacity += layout != 4u and alpha > 0.503f ? 1u : 0u;
                        labelled_empty += frame.m_label[i] != 0u and frame.m_density[i] <= 1.0e-6f ? 1u : 0u;
                        weak += double(frame.m_filtered_density[i]) <= kDensityThreshold ? 1u : 0u;
                        holes_with_marker += alpha == 0.0f and frame.m_marker[i][2u] != 0.0 ? 1u : 0u;
                    }
                }

                PPR_TEST_ASSERT(total > 0u);
                std::println(
                    "PARTICLE-HOLES span={} layout={} raster={} rows={} interior={} empty={} partial={} "
                    "raw_labelled_empty={} weak_filtered={} empty_with_marker_record={}",
                    span, layouts[layout], raster, side * side, total, empty, partial, labelled_empty, weak,
                    holes_with_marker);
                missed_samples += empty + partial;

                for (const auto &sample: timings) {
                    std::println(
                        "PARTICLE-TIMING marker={:.5f} select={:.5f} accumulate={:.5f} filter_h={:.5f} filter_v={:.5f} "
                        "composite={:.5f} interval={:.5f} gpu={:.5f} cpu={:.5f}",
                        sample[0u], sample[1u], sample[2u], sample[3u], sample[4u], sample[5u], sample[6u], sample[7u],
                        sample[8u]);
                }
            }
        }

        PPR_TEST_ASSERT(missed_samples == 0u);
        PPR_TEST_ASSERT(excess_opacity == 0u);
    }

    PPR_UNIT_TEST (particle_surface_packed_boundary_coverage) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_surface_packed_boundary_coverage(_, fixture);
    };

    // ------------------------------------------------------------------
    // world-space surface smoothing GPU probes
    // ------------------------------------------------------------------
    // Span 64 at the design's raster scale: 540 raster pixels across 64 cells is
    // 8.4375 samples per cell, so sigma is 1.265625 samples and the loaded halo is
    // ceil(3 sigma) = 4 (the design's n = 4 / K = 9 row). Every probe below places
    // its geometry at this scale unless it says otherwise.
    //
    // The unit is RASTER PIXELS PER WORLD CELL (`samples_per_cell`), never cells
    // across the window: a span of S cells at this 540-pixel reference is 540/S.
    // Passing the span itself as the scale builds 1/S pixels per cell - a window a
    // fraction of a cell wide, i.e. the closest possible zoom rather than the
    // farthest.
    inline constexpr double kSpan64SamplesPerCell = 540.0 / 64.0;
    inline constexpr double kSpan220SamplesPerCell = 540.0 / 220.0;
    // The far reference: 540 px across 2048 cells is 0.263672 px/cell, so the shared
    // support is 0.1135 px and the four quadrature points of the texel at the
    // particle centre sit 0.948 cell away (rho = 2.203). The field is therefore
    // extinguished outright; the sampled extinction boundary is 0.580771 px/cell,
    // span 929.8, so this reference is 2.2x past it in rho.
    inline constexpr double kSpan2048SamplesPerCell = 540.0 / 2048.0;
    inline constexpr u32 kSpan64Halo = 4u;

    void run_particle_surface_filter_matches_the_documented_operator(
        UnitTest::IRun &_, Fixture &fixture, const double samples_per_cell = kSpan64SamplesPerCell) {
        // The two smoothing entries must implement the documented operator, not an
        // approximation of it: sigma = .15 world cell, halo = ceil(3 sigma * samples
        // per cell), a tap only at the mask label, air keeping its weight and a
        // foreign nonempty label leaving the denominator. The cohort exercises both
        // branches at once - two liquids of one admitted class touching at .9 cell,
        // and an isolated droplet whose surface has to extend into air - and the CPU
        // restatement of the operator runs over the SAME read-back accumulation field
        // the dispatches consumed, so nothing but the filter arithmetic differs.
        constexpr double radius_m = 0.28209479177387814;
        constexpr u32 material_a = 11u;
        constexpr u32 material_b = 12u;
        constexpr u32 tint_a = 0xc080'40ffu;
        constexpr u32 tint_b = 0x40c0'80ffu;

        DensityCohortSpec cohort{};
        cohort.m_raster = 256u;
        cohort.m_world_extent_m = static_cast<float>(256.0 / samples_per_cell);
        cohort.m_materials = {
            DensityMaterialSpec{.m_material = material_a, .m_color_rgba = tint_a},
            DensityMaterialSpec{.m_material = material_b, .m_color_rgba = tint_b},
        };
        const double edge = double(cohort.m_world_extent_m);
        cohort.m_particles = {
            DensityParticleSpec{
                .m_x_m = edge / 4.0, .m_y_m = edge / 2.0, .m_radius_m = radius_m, .m_material = material_a},
            DensityParticleSpec{
                .m_x_m = edge / 4.0 + 0.9, .m_y_m = edge / 2.0, .m_radius_m = radius_m, .m_material = material_b},
            DensityParticleSpec{
                .m_x_m = edge * 0.8, .m_y_m = edge / 2.0, .m_radius_m = radius_m, .m_material = material_a},
        };

        const auto frames = runDensityCohort(fixture, cohort, 1u);
        PPR_TEST_ASSERT(frames.size() == 1u);
        const auto &frame = frames[0];
        // The frame used the design's own kernel parameters for this zoom.
        PPR_TEST_ASSERT(std::abs(double(frame.m_samples_per_cell) - samples_per_cell) <= 1.0e-3);
        PPR_TEST_ASSERT(frame.m_halo == static_cast<u32>(std::ceil(0.45 * samples_per_cell)));

        std::vector<SurfaceTexel> accumulation(std::size_t{frame.m_raster} * frame.m_raster);
        for (std::size_t texel = 0u; texel < accumulation.size(); ++texel) {
            accumulation[texel].m_label = frame.m_label[texel];
            accumulation[texel].m_base = Double3{
                double(frame.m_base[texel][0u]), double(frame.m_base[texel][1u]), double(frame.m_base[texel][2u])};
            accumulation[texel].m_density = double(frame.m_base[texel][3u]);
        }

        const std::vector<SurfaceTexel> predicted = surfaceFilterField(
            accumulation, frame.m_raster, samples_per_cell, frame.m_halo);

        const Double3 ratio_a = diagnosticTintCpu(tint_a);
        const Double3 ratio_b = diagnosticTintCpu(tint_b);
        PPR_TEST_ASSERT(std::abs(ratio_a.x - ratio_b.x) > 0.1);

        u32 labelled = 0u;
        u32 extended = 0u;
        std::vector<std::string> offenders;
        for (std::size_t texel = 0u; texel < predicted.size(); ++texel) {
            const SurfaceTexel &expected = predicted[texel];
            // The mask is an integer rule, so the two implementations must agree
            // exactly, including the extended labels the halo rule writes into air.
            PPR_TEST_ASSERT(frame.m_filtered_label[texel] == expected.m_label);
            if (expected.m_label != 0u) {
                ++labelled;
                if (frame.m_label[texel] == 0u)
                    ++extended;
            }

            const double actual_density = double(frame.m_filtered_base[texel][3u]);
            if (std::abs(actual_density - expected.m_density) > 5.0e-3 * expected.m_density + 2.0e-4) {
                if (offenders.size() < 4u) {
                    offenders.push_back(
                        std::format(
                            " ({},{})L={} D={:.6f} cpu={:.6f}", texel % frame.m_raster, texel / frame.m_raster,
                            frame.m_filtered_label[texel], actual_density, expected.m_density));
                }
            }

            PPR_TEST_ASSERT(std::abs(actual_density - expected.m_density) <= 5.0e-3 * expected.m_density + 2.0e-4);
            const std::array<double, 3u> expected_base{expected.m_base.x, expected.m_base.y, expected.m_base.z};
            for (u32 channel = 0u; channel < 3u; ++channel) {
                PPR_TEST_ASSERT(
                    std::abs(double(frame.m_filtered_base[texel][channel]) - expected_base[channel]) <=
                    5.0e-3 * std::abs(expected_base[channel]) + 2.0e-4);
            }

            // No bleed: a filtered texel's attribute ratio is ITS OWN label's
            // authored tint, so no foreign tap reached the numerator. Both tints are
            // distinct, so a blended numerator cannot pass. The ratio is independent
            // of the tap weights because every tap of one label carries one albedo.
            if (actual_density > 1.0e-2 and
                (frame.m_filtered_label[texel] == material_a or frame.m_filtered_label[texel] == material_b)) {
                const bool first = frame.m_filtered_label[texel] == material_a;
                const std::array<double, 3u> expected_ratio{
                    first ? ratio_a.x : ratio_b.x, first ? ratio_a.y : ratio_b.y, first ? ratio_a.z : ratio_b.z};
                for (u32 channel = 0u; channel < 3u; ++channel) {
                    PPR_TEST_ASSERT(
                        std::abs(
                            double(frame.m_filtered_base[texel][channel]) / actual_density - expected_ratio[channel]) <=
                        6.0e-3);
                }
            }
        }

        // Both branches of the mask actually ran: a labelled interior exists and the
        // filter extended labels into texels the accumulation left empty.
        PPR_TEST_ASSERT(labelled > 100u);
        PPR_TEST_ASSERT(extended > 0u);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_filter_operator labelled={} extended={} halo={} "
                "samples_per_cell={:.5f} offenders={}",
                labelled, extended, frame.m_halo, double(frame.m_samples_per_cell),
                describeAttributeOffenders(offenders)));
    }

    PPR_UNIT_TEST (particle_surface_filter_matches_the_documented_operator) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_surface_filter_matches_the_documented_operator(_, fixture);
        // 19 taps each side exercises multiple shared-memory chunks.
        run_particle_surface_filter_matches_the_documented_operator(_, fixture, 41.0);
    };

    PPR_UNIT_TEST (nearly_clear_liquid_leaves_the_live_destination_visible) {
        Fixture fixture;
        fixture.initialize();
        PPR_DEFER {
            fixture.shutdown();
        };

        std::array<std::byte, 4u * 4u * 4u> stripes{};
        for (u32 texel = 0u; texel < 16u; ++texel) {
            stripes[texel * 4u + (texel < 8u ? 0u : 2u)] = std::byte{255u};
            stripes[texel * 4u + 3u] = std::byte{255u};
        }

        const std::array levels{std::span<const std::byte>{stripes}};
        DensityCohortSpec cohort{};
        cohort.m_raster = 96u;
        cohort.m_world_extent_m = 4.0f;
        cohort.m_optical = true;
        cohort.m_materials = {{.m_color_rgba = 0xffff'ff01u}};
        cohort.m_particles = {{.m_x_m = 2.0, .m_y_m = 2.0}};
        cohort.m_images = {makeRgbaMipFixture(4u, 4u, image::ENativeImageFormat::rgba8_linear, levels)};

        const auto frames = runDensityCohort(fixture, cohort, 1u);
        PPR_TEST_ASSERT(frames.size() == 1u);
        const auto &rgba = frames.front().m_composite;
        float max_alpha = 0.0f;
        for (std::size_t channel = 3u; channel < rgba.size(); channel += 4u) {
            max_alpha = std::max(max_alpha, rgba[channel]);
        }

        PPR_TEST_ASSERT(max_alpha > 0.002f and max_alpha < 0.02f);
    };

    PPR_UNIT_TEST (liquid_normal_map_changes_shading_without_changing_the_surface) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();

        DensityCohortSpec cohort{};
        cohort.m_raster = 96u;
        cohort.m_optical = true;
        cohort.m_radiance = std::array{1.0f, 1.0f, 1.0f};
        // The orthographic fixture has a one-metre depth range. Keep both
        // the front hit (~0.15 m) and the backdrop (~1.001 m) in that range.
        cohort.m_camera_z = 0.125f;
        cohort.m_particles = {{.m_x_m = 4.0, .m_y_m = 4.0, .m_radius_m = 0.35}};

        // A grayscale ramp aligned with the normal's X tilt exposes ray
        // movement without mistaking texture colour for spectral separation.
        PatternImage backdrop{};
        for (u32 texel = 0u; texel < backdrop.m_texels.size(); ++texel) {
            const auto gray = static_cast<u8>((texel % 4u) * 85u);
            backdrop.m_texels[texel] = {gray, gray, gray, 255u};
        }

        cohort.m_images = {
            patternAsset(backdrop), makeConstantImage(float4{0.85f, 0.7f, 0.8f, 1.0f}),
            makeConstantImage(float4{0.65f, 0.65f, 0.65f, 1.0f}), makeConstantImage(float4{0.0f, 0.5f, 0.0f, 1.0f})};
        cohort.m_materials = {
            {.m_albedo_image = 2u,
                .m_normal_image = 1u,
                .m_repeat = true,
                .m_normal_scale = 0.0f,
                .m_roughness = 0.4f,
                .m_ior = 1.5f,
                .m_refraction_depth_m = 0.5f,
                .m_color_rgba = 0x99ccff80u}};

        const auto flat_frames = runDensityCohort(fixture, cohort, 1u);
        cohort.m_materials.front().m_normal_scale = 1.0f;
        const auto mapped_frames = runDensityCohort(fixture, cohort, 1u);
        cohort.m_tuning.m_dispersion_strength = 0.0f;
        const auto unsplit = runDensityCohort(fixture, cohort, 1u);
        cohort.m_tuning.m_refraction_strength = 0.0f;
        const auto unbent = runDensityCohort(fixture, cohort, 1u);
        cohort.m_tuning.m_subsurface_strength = 0.0f;
        const auto no_scatter = runDensityCohort(fixture, cohort, 1u);
        cohort.m_materials.front().m_surface_image = 3u;
        const auto occluded = runDensityCohort(fixture, cohort, 1u);

        const auto color_change = [](const auto &first, const auto &second) {
            PPR_TEST_ASSERT(first.size() == 1u and second.size() == 1u);
            const auto &a = first.front();
            const auto &b = second.front();
            PPR_TEST_ASSERT(a.m_filtered_front_depth == b.m_filtered_front_depth);

            std::array<float, 3u> change{};
            for (std::size_t pixel = 0u; pixel < a.m_composite.size(); pixel += 4u) {
                const float alpha = a.m_composite[pixel + 3u];
                PPR_TEST_ASSERT(alpha == b.m_composite[pixel + 3u]);
                if (alpha <= 0.4f) {
                    continue;
                }

                for (std::size_t channel = 0u; channel < change.size(); ++channel) {
                    change[channel] = std::max(
                        change[channel], std::abs(a.m_composite[pixel + channel] - b.m_composite[pixel + channel]));
                }
            }

            return change;
        };

        const auto split = color_change(mapped_frames, unsplit);
        const auto bend = color_change(unsplit, unbent);
        const auto scatter = color_change(unbent, no_scatter);
        const auto ao = color_change(no_scatter, occluded);
        const auto normal = color_change(flat_frames, mapped_frames);
        _.log(
            std::format(
                "liquid optics: normal G {}, split RGB ({}, {}, {}), bend G {}, scatter G {}, AO G {}", normal[1u],
                split[0u], split[1u], split[2u], bend[1u], scatter[1u], ao[1u]));

        PPR_TEST_ASSERT(normal[1u] > 0.01f);
        PPR_TEST_ASSERT(split[0u] > 0.002f and split[1u] < 0.001f and split[2u] > 0.002f);
        PPR_TEST_ASSERT(bend[1u] > 0.01f);
        PPR_TEST_ASSERT(scatter[1u] > 0.01f);
        PPR_TEST_ASSERT(ao[1u] > 0.04f);
    };

    PPR_UNIT_TEST (particle_layer_odd_p3_crop_matches_liquid_across_an_edge_and_corner) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();

        constexpr u32 raster = 65u;
        constexpr u32 margin = 32u;
        constexpr double samples_per_cell = 41.0;
        constexpr int window = 387;
        DensityCohortSpec cohort{};
        cohort.m_raster = raster;
        cohort.m_world_extent_m = float(raster / samples_per_cell);
        cohort.m_camera_offset_px = 164.0;
        cohort.m_camera_offset_y_px = 164.0;
        cohort.m_optical = true;
        const auto grid = makePresentationGrid(int2{window, window}, 3u);
        PPR_TEST_ASSERT(grid.has_value() and grid->m_backing.x == 130 and grid->m_resolved.x == 129);
        cohort.m_layer_grid = *grid;

        // A pool crosses the top and left edges, but also has a real contour
        // inside the crop. Both renders consume exactly the same particle rows.
        for (u32 j = 0u; j < 5u; ++j) {
            for (u32 i = 0u; i < 5u; ++i) {
                cohort.m_particles.push_back({.m_x_m = 3.15 + 0.5 * i, .m_y_m = 4.65 + 0.5 * j});
            }
        }

        DensityCohortSpec reference = cohort;
        reference.m_raster += 2u * margin;
        reference.m_world_extent_m = float(reference.m_raster / samples_per_cell);
        reference.m_camera_offset_px -= margin;
        reference.m_camera_offset_y_px -= margin;
        constexpr int reference_window = window + 12 * int(margin);
        const auto reference_grid = makePresentationGrid(int2{reference_window, reference_window}, 3u);
        PPR_TEST_ASSERT(reference_grid.has_value());
        reference.m_layer_grid = *reference_grid;

        const auto actual_frames = runDensityCohort(fixture, cohort, 1u, false, nullptr, false);
        const auto reference_frames = runDensityCohort(fixture, reference, 1u, false, nullptr, false);
        PPR_TEST_ASSERT(actual_frames.size() == 1u and reference_frames.size() == 1u);
        const auto &actual = actual_frames.front();
        const auto &larger = reference_frames.front();
        PPR_TEST_ASSERT(actual.m_halo == 19u and larger.m_halo == 19u);

        const auto reference_pixel = [&](const u32 x, const u32 y) -> const std::array<float, 4u> & {
            return larger
                .m_layer_crop[std::size_t{y + 2u * margin} * u32(reference_grid->m_resolved.x) + x + 2u * margin];
        };
        PPR_TEST_ASSERT(reference_pixel(0u, 0u)[3u] > 0.4f);
        PPR_TEST_ASSERT(reference_pixel(0u, 34u)[3u] > 0.4f);
        PPR_TEST_ASSERT(reference_pixel(128u, 128u)[3u] < 0.04f);

        float error = 0.0f;
        for (u32 y = 0u; y < u32(grid->m_resolved.y); ++y) {
            for (u32 x = 0u; x < u32(grid->m_resolved.x); ++x) {
                const auto &pixel = actual.m_layer_crop[std::size_t{y} * u32(grid->m_resolved.x) + x];
                const auto &expected = reference_pixel(x, y);
                for (u32 channel = 0u; channel < 4u; ++channel) {
                    error = std::max(error, std::abs(pixel[channel] - expected[channel]));
                }
            }
        }

        _.log(std::format("halo 19 odd-P3 visible crop max RGBA difference {:.6f}", error));
        PPR_TEST_ASSERT(error < 0.003f);
    };

    void run_particle_surface_filter_bridges_the_reference_gap_and_keeps_the_detached_pair(
        UnitTest::IRun &_, Fixture &fixture) {
        // The revision's headline requirement. Two neutral same-label particles at
        // s = .90 cell have an initial contour gap of .141467 cell and must become one
        // contour after the .15-cell filter; the s = 1.00 reference pair (gap
        // .241467 cell) must stay detached. The design's discrete-shift evaluation
        // puts the span64 axis contact limit at .9834/.9876 cell, so both cases sit on
        // their intended side. Unfiltered, neither pair has any density at the saddle
        // because 2R = .860924 cell is shorter than both separations - filtering is
        // the only thing that can join them.
        constexpr double radius_m = 0.28209479177387814;
        // The saddle is placed exactly on a texel centre so the comparison is a
        // reproducible raster phase instead of a favourable subpixel position.
        constexpr double midpoint_x = (128.0 + 0.5) / kSpan64SamplesPerCell;

        struct ReferencePair {
            double m_raw{}; // accumulation density at the saddle texel
            double m_filtered{}; // smoothed density at the saddle texel
            double m_alpha{}; // resolved coverage of the saddle pixel
            // Minimum resolved coverage along the pair axis from centre to centre:
            // exactly the pixels a joined neck has to fill.
            double m_axis_min{1.0};
            u32 m_label{}; // smoothed label at the saddle
        };

        const auto run_pair = [&](const double spacing) {
            DensityCohortSpec cohort{};
            cohort.m_raster = 256u;
            cohort.m_world_extent_m = static_cast<float>(256.0 / kSpan64SamplesPerCell);
            cohort.m_particles = {
                DensityParticleSpec{.m_x_m = midpoint_x - 0.5 * spacing, .m_y_m = 15.0, .m_radius_m = radius_m},
                DensityParticleSpec{.m_x_m = midpoint_x + 0.5 * spacing, .m_y_m = 15.0, .m_radius_m = radius_m},
            };
            const auto frames = runDensityCohort(fixture, cohort, 1u);
            PPR_TEST_ASSERT(frames.size() == 1u);
            const auto &frame = frames[0];
            const u32 x = 128u;
            const auto y = static_cast<u32>(
                std::floor((double(cohort.m_world_extent_m) - 15.0) / (1.0 / kSpan64SamplesPerCell)));
            const std::size_t saddle = std::size_t{y} * frame.m_raster + x;
            ReferencePair pair{};
            pair.m_raw = double(frame.m_density[saddle]);
            pair.m_filtered = double(frame.m_filtered_density[saddle]);
            pair.m_alpha = double(frame.m_composite[saddle * 4u + 3u]);
            pair.m_label = frame.m_filtered_label[saddle];
            const auto first = static_cast<u32>(std::floor((midpoint_x - 0.5 * spacing) * kSpan64SamplesPerCell));
            const auto last = static_cast<u32>(std::floor((midpoint_x + 0.5 * spacing) * kSpan64SamplesPerCell));
            for (u32 axis_x = first; axis_x <= last and axis_x < frame.m_raster; ++axis_x) {
                pair.m_axis_min = (std::min) (pair.m_axis_min,
                    double(frame.m_composite[(std::size_t{y} * frame.m_raster + axis_x) * 4u + 3u]));
            }

            return pair;
        };

        const ReferencePair joined = run_pair(0.90);
        const ReferencePair detached = run_pair(1.00);
        // Log the state of both saddles BEFORE asserting: the interesting failure is a
        // pair that sits within one contour band of theta, and the numbers that
        // separate "bridged", "straddled" and "detached" are the field densities, the
        // resolved coverages and the axis minimum.
        const double saddle_x = midpoint_x;
        const double saddle_y = 15.0;
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_filter_bridge saddle=({:.5f},{:.5f}) theta={:.6f} "
                "joined=raw:{:.6f} filtered:{:.6f}({:.4f} theta) alpha:{:.4f} axis_min:{:.4f} label:{} "
                "detached=raw:{:.6f} filtered:{:.6f}({:.4f} theta) alpha:{:.4f} axis_min:{:.4f} label:{}",
                saddle_x, saddle_y, kDensityThreshold, joined.m_raw, joined.m_filtered,
                joined.m_filtered / kDensityThreshold, joined.m_alpha, joined.m_axis_min, joined.m_label,
                detached.m_raw, detached.m_filtered, detached.m_filtered / kDensityThreshold, detached.m_alpha,
                detached.m_axis_min, detached.m_label));

        // Neither pair's contour reaches the saddle before the filter: the compact
        // support (2R = .860924 cell) is shorter than both separations, so the only
        // density there is quadrature leakage far below theta.
        PPR_TEST_ASSERT(joined.m_raw < 0.01 and detached.m_raw < 0.01);
        // The .141-cell gap bridges: the saddle rises through theta. The discrete-shift
        // reference puts the span64 axis contact limit at .98342 cell (design 7-E:
        // .9834-.9876), so s = .90 is 1.515 theta at the saddle texel.
        PPR_TEST_ASSERT(joined.m_filtered > kDensityThreshold);
        // The intended detached pair stays detached in the FIELD: 1.00 cell is 1.7 %
        // past the reference contact limit, so the saddle texel reads .954 theta (the
        // exact pair axis reads .908 theta) and no contour reaches the midpoint.
        PPR_TEST_ASSERT(detached.m_filtered < kDensityThreshold);

        // Rendered criterion, derived from the occupancy operator rather than from an
        // arbitrary alpha threshold: a sample is occupied iff D > theta, so a resolved
        // pixel's alpha is the fraction of its four samples that clear theta and a
        // joined neck must cover all four at every pixel along the pair axis. At
        // span64 one pixel is .1185 cell and the saddle density changes by ~.075 per
        // pixel, so a saddle within one sample spacing of theta may occupy only some
        // of a pixel's samples: the invariant that separates a bridge from a pinch is
        // therefore connection at full coverage, which is what a joined neck provides.
        PPR_TEST_ASSERT(joined.m_axis_min > 0.99 and joined.m_alpha > 0.99);
        PPR_TEST_ASSERT(detached.m_axis_min < 0.99 and detached.m_alpha < 0.99);
        // The two references must also stay distinguishable, not merely on one side of
        // a threshold: the detached saddle is materially less covered than the bridge.
        PPR_TEST_ASSERT(detached.m_alpha < joined.m_alpha);
        // Both saddles carry the pair's own label, so the coverage above is the pair's
        // and not another material's.
        PPR_TEST_ASSERT(joined.m_label != 0u and detached.m_label == joined.m_label);
    }

    PPR_UNIT_TEST (particle_surface_filter_bridges_the_reference_gap_and_keeps_the_detached_pair) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_surface_filter_bridges_the_reference_gap_and_keeps_the_detached_pair(_, fixture);
    };

    void run_particle_surface_filter_keeps_the_isolated_droplet_growth_bounded(UnitTest::IRun &_, Fixture &fixture) {
        // Design 7-E: the specified discrete stencil grows the neutral isolated
        // contour radius by at most 9.12 % at 1080/span64, so the accepted bound is
        // 9.5 % there. The same table already refutes a strict bound at span220 (the
        // droplet is under two raster pixels across), so that case is recorded.
        constexpr double radius_m = 0.28209479177387814;

        // The D = theta crossing along one axis, linearly interpolated between the two
        // texels that bracket it: a growth of .3 texels is resolvable this way even
        // though the raster itself stores one value per texel.
        const auto crossing = [](const std::vector<float> &density, const u32 raster, const u32 cx, const u32 cy,
                                  const int dx, const int dy) {
            const auto value = [&](const int x, const int y) {
                return double(density[std::size_t(y) * raster + std::size_t(x)]);
            };
            double previous = value(int(cx), int(cy));
            for (u32 step = 1u; step < 64u; ++step) {
                const int x = int(cx) + dx * int(step);
                const int y = int(cy) + dy * int(step);
                if (x < 0 or y < 0 or x >= int(raster) or y >= int(raster))
                    break;
                const double current = value(x, y);
                if (current < kDensityThreshold) {
                    const double gap = previous - kDensityThreshold;
                    const double drop = previous - current;
                    return double(step) - 1.0 + (drop > 0.0 ? gap / drop : 0.5);
                }

                previous = current;
            }

            return 0.0;
        };

        const auto growth = [&](const double samples_per_cell) {
            DensityCohortSpec cohort{};
            cohort.m_raster = 256u;
            cohort.m_world_extent_m = static_cast<float>(256.0 / samples_per_cell);
            // Texel-centre aligned (reference x and image y both land on texel 128):
            // the same raster phase for both fields.
            const double centre_x = 128.5 / samples_per_cell;
            const double centre_y = 127.5 / samples_per_cell;
            cohort.m_particles.push_back(
                DensityParticleSpec{.m_x_m = centre_x, .m_y_m = centre_y, .m_radius_m = radius_m});
            const auto frames = runDensityCohort(fixture, cohort, 1u);
            PPR_TEST_ASSERT(frames.size() == 1u);
            const auto &frame = frames[0];
            double before = 0.0;
            double after = 0.0;
            for (const std::array<int, 2u> &axis: {std::array<int, 2u>{1, 0}, {-1, 0}, {0, 1}, {0, -1}}) {
                before += crossing(frame.m_density, frame.m_raster, 128u, 128u, axis[0u], axis[1u]);
                after += crossing(frame.m_filtered_density, frame.m_raster, 128u, 128u, axis[0u], axis[1u]);
            }

            PPR_TEST_ASSERT(before > 0.0);
            // The droplet must survive the filter at all.
            PPR_TEST_ASSERT(after / before > 0.5);
            return std::array<double, 3u>{before * 0.25, after * 0.25, after / before - 1.0};
        };

        const auto span64 = growth(kSpan64SamplesPerCell);
        const auto span220 = growth(kSpan220SamplesPerCell);
        // The design's resolved-reference bound, applied only at span64.
        PPR_TEST_ASSERT(span64[2u] <= 0.095);
        // Span220 keeps the droplet alive; its growth is recorded, not asserted
        // tightly: at 2.45 samples per cell the discrete stencil is anisotropic and
        // the design's own table already exceeds a universal 10 % claim.
        PPR_TEST_ASSERT(span220[2u] <= 0.05);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_filter_droplet span64=({:.4f}->{:.4f},{:+.2f}%) "
                "span220=({:.4f}->{:.4f},{:+.2f}%)",
                span64[0u], span64[1u], 100.0 * span64[2u], span220[0u], span220[1u], 100.0 * span220[2u]));
    }

    PPR_UNIT_TEST (particle_surface_filter_keeps_the_isolated_droplet_growth_bounded) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_surface_filter_keeps_the_isolated_droplet_growth_bounded(_, fixture);
    };

    void run_particle_surface_filter_keeps_a_sheet_and_meets_the_reference_scallop(
        UnitTest::IRun &_, Fixture &fixture) {
        // (a) A one-particle-thick sheet - the thinnest body this field can express -
        // must not erase under +/-3 sigma. Four same-label particles in a row at the
        // rest spacing keep one continuous contour along the spine, including the
        // midpoints where a single unfiltered neighbour carries the least weight.
        constexpr double radius_m = 0.28209479177387814;
        constexpr u32 sheet_particles = 4u;
        constexpr double sheet_spacing = 0.5;
        DensityCohortSpec sheet{};
        sheet.m_raster = 256u;
        sheet.m_world_extent_m = static_cast<float>(256.0 / kSpan64SamplesPerCell);
        const double sheet_start = 12.0;
        for (u32 index = 0u; index < sheet_particles; ++index) {
            sheet.m_particles.push_back(
                DensityParticleSpec{
                    .m_x_m = sheet_start + sheet_spacing * double(index), .m_y_m = 15.0, .m_radius_m = radius_m});
        }

        const auto sheet_frames = runDensityCohort(fixture, sheet, 1u);
        PPR_TEST_ASSERT(sheet_frames.size() == 1u);
        const auto &sheet_frame = sheet_frames[0];
        const auto sheet_y = static_cast<u32>(
            std::floor((double(sheet.m_world_extent_m) - 15.0) / (1.0 / kSpan64SamplesPerCell)));
        double spine_minimum = 1.0e30;
        double spine_maximum = -1.0e30;
        for (u32 step = 0u; step <= 32u; ++step) {
            const double world_x = sheet_start + sheet_spacing * double(sheet_particles - 1u) * double(step) / 32.0;
            const auto x = static_cast<u32>(std::floor(world_x * kSpan64SamplesPerCell));
            const double density = double(
                sheet_frame.m_filtered_density[std::size_t{sheet_y} * sheet_frame.m_raster + x]);
            spine_minimum = (std::min) (spine_minimum, density);
            spine_maximum = (std::max) (spine_maximum, density);
        }

        // Every spine sample is inside the drawn contour: the sheet is preserved, not
        // merely present at its particle centres.
        PPR_TEST_ASSERT(spine_minimum > kDensityThreshold);
        PPR_TEST_ASSERT(spine_maximum > kDensityThreshold);
        // And it survives into the rendered image along its whole length.
        for (u32 step = 0u; step <= 8u; ++step) {
            const double world_x = sheet_start + sheet_spacing * double(sheet_particles - 1u) * double(step) / 8.0;
            const auto x = static_cast<u32>(std::floor(world_x * kSpan64SamplesPerCell));
            PPR_TEST_ASSERT(
                sheet_frame.m_composite[(std::size_t{sheet_y} * sheet_frame.m_raster + x) * 4u + 3u] > 0.5f);
        }

        // (b) The amplitude targets the revision is pinned to, evaluated as the
        // design's own discrete-shift reference: 256 contour samples per period of
        // the neutral half-plane lattice, at the span64 scale. The unfiltered pair is
        // the model's own control (design section 1: .072189/.094361 cell at
        // s = .50/.55).
        const double rest_before = latticeContourAmplitude(0.50, kSpan64SamplesPerCell, 0u, radius_m);
        const double dilated_before = latticeContourAmplitude(0.55, kSpan64SamplesPerCell, 0u, radius_m);
        const double rest_after = latticeContourAmplitude(0.50, kSpan64SamplesPerCell, kSpan64Halo, radius_m);
        const double dilated_after = latticeContourAmplitude(0.55, kSpan64SamplesPerCell, kSpan64Halo, radius_m);

        PPR_TEST_ASSERT(std::abs(rest_before - 0.072189) <= 0.002);
        PPR_TEST_ASSERT(std::abs(dilated_before - 0.094361) <= 0.002);
        // The adopted targets: <= .006 cell at rest and <= .016 cell at 10 % dilation.
        PPR_TEST_ASSERT(rest_after <= 0.006);
        PPR_TEST_ASSERT(dilated_after <= 0.016);
        PPR_TEST_ASSERT(rest_after < rest_before and dilated_after < dilated_before);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_filter_scallop sheet_min={:.6f} sheet_max={:.6f} "
                "rest={:.6f}->{:.6f} dilated={:.6f}->{:.6f}",
                spine_minimum, spine_maximum, rest_before, rest_after, dilated_before, dilated_after));
    }

    PPR_UNIT_TEST (particle_surface_filter_keeps_a_sheet_and_meets_the_reference_scallop) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_surface_filter_keeps_a_sheet_and_meets_the_reference_scallop(_, fixture);
    };

    void run_particle_surface_filter_refilters_on_a_camera_change_and_holds_bit_identical(
        UnitTest::IRun &_, Fixture &fixture) {
        // The smoothed field is a view-dependent render product with no retained
        // history: a held publication at an unchanged camera must reproduce it bit for
        // bit, and a camera change must produce a genuinely re-filtered field.
        constexpr double radius_m = 0.28209479177387814;
        DensityCohortSpec cohort{};
        cohort.m_raster = 256u;
        cohort.m_world_extent_m = static_cast<float>(256.0 / kSpan64SamplesPerCell);
        for (u32 index = 0u; index < 5u; ++index) {
            cohort.m_particles.push_back(
                DensityParticleSpec{
                    .m_x_m = 12.0 + 0.5 * double(index % 3u),
                    .m_y_m = 14.0 + 0.5 * double(index / 3u),
                    .m_radius_m = radius_m});
        }

        const auto held = runDensityCohort(fixture, cohort, 2u, true);
        PPR_TEST_ASSERT(held.size() == 2u);
        PPR_TEST_ASSERT(held[0].m_filtered_density.size() == held[1].m_filtered_density.size());
        for (std::size_t texel = 0u; texel < held[0].m_filtered_density.size(); ++texel) {
            PPR_TEST_ASSERT(held[0].m_filtered_density[texel] == held[1].m_filtered_density[texel]);
            PPR_TEST_ASSERT(held[0].m_filtered_label[texel] == held[1].m_filtered_label[texel]);
            for (u32 channel = 0u; channel < 4u; ++channel) {
                PPR_TEST_ASSERT(held[0].m_filtered_base[texel][channel] == held[1].m_filtered_base[texel][channel]);
            }
        }

        // A quarter-pixel camera move changes both the accumulation and the smoothed
        // field; a retained image or a filter that only ran on new publications would
        // leave the second identical.
        DensityCohortSpec shifted = cohort;
        shifted.m_camera_offset_px = 0.25;
        const auto moved = runDensityCohort(fixture, shifted, 1u);
        PPR_TEST_ASSERT(moved.size() == 1u);
        u32 accumulation_changed = 0u;
        u32 filtered_changed = 0u;
        for (std::size_t texel = 0u; texel < moved[0].m_filtered_density.size(); ++texel) {
            if (moved[0].m_density[texel] != held[0].m_density[texel])
                ++accumulation_changed;
            if (moved[0].m_filtered_density[texel] != held[0].m_filtered_density[texel])
                ++filtered_changed;
        }

        PPR_TEST_ASSERT(accumulation_changed > 0u);
        PPR_TEST_ASSERT(filtered_changed > 0u);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_filter_hold held_identical=1 accumulation_changed={} "
                "filtered_changed={}",
                accumulation_changed, filtered_changed));
    }

    PPR_UNIT_TEST (particle_surface_filter_refilters_on_a_camera_change_and_holds_bit_identical) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_surface_filter_refilters_on_a_camera_change_and_holds_bit_identical(_, fixture);
    };

    // ------------------------------------------------------------------
    // minimum-presence marker GPU probes
    // ------------------------------------------------------------------
    // The four standard 4x sample positions relative to a pixel's own centre, i.e.
    // the shader's fragmentGridReactive table shifted by -0.5. The composite
    // evaluates the marker at these positions, so a probe measuring the resolved
    // dot must too.
    // F at one distance in RASTER SAMPLES from the marker's centre, restated from
    // grid_particle_density.slang particleMarkerCoverage: saturate((R - d)/(R - core))
    // with R = 1.0 and core = 0.5 raster samples, i.e. the design's 2/3/4 content-pixel
    // diameters converted by kMarkerContentPixelsPerRasterSample. Exactly 1 at the
    // opaque core radius, exactly .5 at the half-coverage radius, exactly 0 at the
    // coverage radius.
    [[nodiscard]] double markerCoverageAtDistance(const double distance_px) {
        const double span = kMarkerRadiusPx - kMarkerCoreRadiusPx;
        return std::clamp((kMarkerRadiusPx - distance_px) / span, 0.0, 1.0);
    }

    // Independent high-sample reference at the known projected marker centre.
    [[nodiscard]] double markerReferencePeak(const double offset_px) {
        const double particle_x = -offset_px;
        double peak = 0.0;
        for (int pixel_y = -2; pixel_y <= 2; ++pixel_y) {
            for (int pixel_x = -2; pixel_x <= 2; ++pixel_x) {
                const double coverage = integrateParticlePixel([&](const double dx, const double dy) {
                    return markerCoverageAtDistance(
                        std::hypot(particle_x - double(pixel_x) - dx, double(pixel_y) + dy));
                });
                peak = std::max(peak, coverage);
            }
        }

        return peak;
    }

    // F at one scene sample of a pixel, restated from the read-back winner record:
    // the same profile, with d measured from the stored nearest centre to the
    // sample's own position inside that pixel, both in raster samples. This is the
    // shader's arithmetic, not a fitted approximation of it.
    [[nodiscard]] double markerCoverageAtSample(
        const DensityFrameResult &frame, const u32 x, const u32 y, const double offset_x, const double offset_y) {
        const std::array<double, 4u> &record = frame.m_marker[std::size_t{y} * frame.m_raster + x];
        if (record[2u] <= 0.0) {
            return 0.0;
        }

        const double dx = record[0u] - offset_x;
        const double dy = record[1u] - offset_y;
        return markerCoverageAtDistance(std::sqrt(dx * dx + dy * dy));
    }

    // Diagnostic record of the field at one span: every texel whose accumulation or
    // filtered label is nonzero, listed up to `limit` with its label, its raw Q.a in
    // both bundles and the marker record at the same texel. A span past the sampled
    // extinction must report none; any entry here names the texel that still
    // resolves the row instead of failing an anonymous count.
    [[nodiscard]] std::string describeLabelledTexels(const DensityFrameResult &frame, const u32 limit) {
        u32 total = 0u;
        u32 listed = 0u;
        std::string record;
        for (u32 y = 0u; y < frame.m_raster; ++y) {
            for (u32 x = 0u; x < frame.m_raster; ++x) {
                const std::size_t index = std::size_t{y} * frame.m_raster + x;
                if (frame.m_filtered_label[index] == 0u and frame.m_label[index] == 0u) {
                    continue;
                }

                ++total;
                if (listed >= limit) {
                    continue;
                }

                ++listed;
                std::array<double, 4u> record_here = frame.m_marker[index];
                record += std::format(
                    " [({},{}) label={} accumulated_label={} q_a={:.6f} filtered_q_a={:.6f} "
                    "marker=({:.3f},{:.3f},material={},energy={:.4f})]",
                    x, y, frame.m_filtered_label[index], frame.m_label[index], double(frame.m_density[index]),
                    double(frame.m_filtered_density[index]), record_here[0u], record_here[1u],
                    static_cast<u32>(record_here[2u]), record_here[3u]);
            }
        }

        return std::format("labelled_texels={} listed={}{}", total, listed, record);
    }

    void run_particle_surface_marker_keeps_an_isolated_particle_at_every_span(UnitTest::IRun &_, Fixture &fixture) {
        // Revision 8-B: an unoccluded particle in the viewport interior keeps a
        // content-pixel dot - a 2-content-pixel opaque core, a 3-content-pixel
        // half-coverage diameter and a 4-content-pixel outer diameter - at every zoom,
        // because a separate unfiltered screen-space marker is unioned with the
        // physical body as C = max(B, F). Three references, all at the design's
        // 540-pixel raster and all named in samples per cell (540/S):
        //
        //   span64   8.4375 px/cell: the filtered body is about 7 raster samples
        //            across, so the 2-raster-sample marker sits inside it and must win
        //            NOWHERE, leaving the composite the revision-7 image;
        //   span220  2.4545 px/cell: the body is about 1.9 raster samples across and
        //            the droplet survives on its own label;
        //   span2048 0.263672 px/cell: the support is 0.1135 px and every quadrature
        //            point of the nearest texel is at rho = 2.203, so the field
        //            provably cannot represent the droplet at all and the marker is
        //            the only thing that can.
        constexpr double radius_m = 0.28209479177387814;
        constexpr u32 raster = 256u;

        // The design contract is in CONTENT pixels and the shader measures in RASTER
        // samples, which the presentation grid makes exactly two content pixels each
        // (resolved = ceil(window/P), raster = ceil(resolved/2)). The three radii are
        // one rule - the opaque core one content pixel inside the coverage radius, the
        // half-coverage radius half a content pixel inside it - and the conversion is
        // the only free parameter.
        PPR_TEST_ASSERT(kMarkerContentPixelsPerRasterSample == 2.0);
        PPR_TEST_ASSERT(kMarkerCoreRadiusContentPx == kMarkerOuterRadiusContentPx - 1.0);
        PPR_TEST_ASSERT(kMarkerHalfCoverageRadiusContentPx == kMarkerOuterRadiusContentPx - 0.5);
        PPR_TEST_ASSERT(2.0 * kMarkerCoreRadiusContentPx == 2.0);
        PPR_TEST_ASSERT(2.0 * kMarkerHalfCoverageRadiusContentPx == 3.0);
        PPR_TEST_ASSERT(2.0 * kMarkerOuterRadiusContentPx == 4.0);
        PPR_TEST_ASSERT(kMarkerCoreRadiusPx == 0.5 and kMarkerHalfCoverageRadiusPx == 0.75 and kMarkerRadiusPx == 1.0);
        PPR_TEST_ASSERT(kMarkerQuadRadiusPx == kMarkerRadiusPx + 0.7071067811865476);
        // The profile at those radii: exactly 1 at the 1-content-pixel opaque core,
        // exactly .5 at the 1.5-content-pixel half-coverage radius and exactly 0 at the
        // 2-content-pixel outer radius, with a one-content-pixel ramp.
        PPR_TEST_ASSERT(markerCoverageAtDistance(kMarkerCoreRadiusPx) == 1.0);
        PPR_TEST_ASSERT(std::abs(markerCoverageAtDistance(kMarkerHalfCoverageRadiusPx) - 0.5) <= 1.0e-15);
        PPR_TEST_ASSERT(markerCoverageAtDistance(kMarkerRadiusPx) == 0.0);
        PPR_TEST_ASSERT(markerCoverageAtDistance(2.0 * kMarkerRadiusPx) == 0.0);

        const auto run = [&](const double samples_per_cell) {
            DensityCohortSpec cohort{};
            cohort.m_raster = raster;
            cohort.m_world_extent_m = static_cast<float>(double(raster) / samples_per_cell);
            // One texel-centre phase: raster x = 128.5 and image row = 127.5 both put
            // the particle exactly on a pixel centre, so the marker's distance field
            // and the resolved image share one phase and the diameters below are not
            // measuring the phase instead of the dot.
            cohort.m_particles.push_back(
                DensityParticleSpec{
                    .m_x_m = 128.5 / samples_per_cell,
                    .m_y_m = (double(raster) - 127.5) / samples_per_cell,
                    .m_radius_m = radius_m});
            return runDensityCohort(fixture, cohort, 1u);
        };

        // The particle's own raster pixel, in image coordinates.
        constexpr u32 particle_x = 128u;
        constexpr u32 particle_y = 127u;

        // --- span 64: a resolved body swallows the marker ----------------
        {
            const auto frames = run(kSpan64SamplesPerCell);
            PPR_TEST_ASSERT(frames.size() == 1u);
            const auto &frame = frames[0];

            // The marker record exists at the particle's own texel (otherwise the
            // "the marker changed nothing" result below would be vacuous).
            const std::array<double, 4u> &record = frame.m_marker[std::size_t{particle_y} * raster + particle_x];
            PPR_TEST_ASSERT(record[2u] == 1.0);
            PPR_TEST_ASSERT(std::hypot(record[0u], record[1u]) <= 0.5 + 1.0e-3);
            PPR_TEST_ASSERT(markerCoverageAtSample(frame, particle_x, particle_y, 0.0, 0.0) >= 1.0 - 1.0e-3);

            for (u32 y = particle_y - 1u; y <= particle_y + 1u; ++y) {
                for (u32 x = particle_x - 1u; x <= particle_x + 1u; ++x) {
                    const double expected = integrateParticlePixel([&](const double dx, const double dy) {
                        const bool body = particleBodyAt(frame, double(x) + 0.5 + dx, double(y) + 0.5 + dy);
                        return body ? 1.0 : markerCoverageAtSample(frame, x, y, dx, dy);
                    });
                    const double alpha = double(frame.m_composite[(std::size_t{y} * raster + x) * 4u + 3u]);
                    PPR_TEST_ASSERT(expected == 1.0 and alpha == 1.0);
                }
            }
        }

        // --- span 64 / 220 / 2048: the same dot at every zoom -------------
        const auto measure = [&](const double samples_per_cell) {
            const auto frames = run(samples_per_cell);
            PPR_TEST_ASSERT(frames.size() == 1u);
            const auto &frame = frames[0];
            const std::size_t centre = std::size_t{particle_y} * raster + particle_x;

            // The nearest pixel's record and its coverage at the pixel centre: the
            // guarantee's own quantity (a distance of at most .5 raster samples is
            // inside the .5-raster-sample opaque core, so F == 1 there).
            const std::array<double, 4u> &record = frame.m_marker[centre];
            PPR_TEST_ASSERT(record[2u] == 1.0);
            const double offset = std::hypot(record[0u], record[1u]);
            PPR_TEST_ASSERT(offset <= 0.5 + 1.0e-3);
            const double peak_marker = markerCoverageAtSample(frame, particle_x, particle_y, 0.0, 0.0);
            PPR_TEST_ASSERT(peak_marker >= 1.0 - 1.0e-3);

            // The row's energy, from the fragment's own projected area: the record
            // carries it (unorm quantum 1/65535) and the composite scales the dot by
            // it. It is a property of the row, not of the sample's phase, so every
            // record of this one row stores the same value.
            const double energy = markerEnergyForFrame(frame, radius_m);
            PPR_TEST_ASSERT(std::abs(record[3u] - energy) <= 2.0e-5);

            // The record field in the units the shader measures in. A raster texel
            // holds a record exactly when its own centre is inside the candidate
            // bound, its stored offset is that centre's distance to the particle (unorm
            // quantum 8/65535), and F at that centre is the analytic profile of the
            // SAME distance. A radius left in content pixels, or a missing /2, breaks
            // the equality at every texel past the first.
            const double centre_x = double(particle_x) + 0.5;
            const double centre_y = double(particle_y) + 0.5;
            double worst_record_gap = 0.0;
            double worst_offset_gap = 0.0;
            u32 records = 0u;
            for (u32 y = particle_y - 4u; y <= particle_y + 4u; ++y) {
                for (u32 x = particle_x - 4u; x <= particle_x + 4u; ++x) {
                    const std::array<double, 4u> &here = frame.m_marker[std::size_t{y} * raster + x];
                    const double distance = std::hypot(double(x) + 0.5 - centre_x, double(y) + 0.5 - centre_y);
                    if (here[2u] <= 0.0) {
                        PPR_TEST_ASSERT(distance > kMarkerQuadRadiusPx - 1.0e-3);
                        continue;
                    }

                    ++records;
                    PPR_TEST_ASSERT(distance <= kMarkerQuadRadiusPx + 1.0e-3);
                    const double stored = std::hypot(here[0u], here[1u]);
                    worst_offset_gap = (std::max) (worst_offset_gap, std::abs(stored - distance));
                    worst_record_gap = (std::max) (worst_record_gap,
                        std::abs(markerCoverageAtSample(frame, x, y, 0.0, 0.0) - markerCoverageAtDistance(distance)));
                }
            }

            // The candidate bound is a circle of 1.7071 raster samples, so exactly the
            // 3x3 block of texel centres around the particle holds a record.
            PPR_TEST_ASSERT(records == 9u);
            PPR_TEST_ASSERT(worst_offset_gap <= 2.0e-3);
            PPR_TEST_ASSERT(worst_record_gap <= 3.0e-3);

            u32 labelled = 0u;
            u32 covered = 0u;
            double sum_alpha = 0.0;
            for (u32 pixel = 0u; pixel < raster * raster; ++pixel) {
                if (frame.m_label[pixel] != 0u)
                    ++labelled;
                if (frame.m_composite[pixel * 4u + 3u] > 0.0f)
                    ++covered;
                sum_alpha += double(frame.m_composite[pixel * 4u + 3u]);
            }

            // Resolve the marker on the uncovered part of the footprint at the
            // transition zoom as well as either side. Use the known projected centre
            // and independently sample the filtered body and calibrated marker.
            double expected_area = 0.0;
            double actual_area = 0.0;
            double worst_error = 0.0;
            for (u32 y = particle_y - 4u; y <= particle_y + 4u; ++y) {
                for (u32 x = particle_x - 4u; x <= particle_x + 4u; ++x) {
                    const double expected = integrateParticlePixel([&](const double dx, const double dy) {
                        const double sx = double(x) + 0.5 + dx;
                        const double sy = double(y) + 0.5 + dy;
                        return particleBodyAt(frame, sx, sy)
                                   ? 1.0
                                   : energy * markerCoverageAtDistance(std::hypot(sx - centre_x, sy - centre_y));
                    });
                    const double actual = double(frame.m_composite[(std::size_t{y} * raster + x) * 4u + 3u]);
                    if (std::abs(actual - expected) > 0.02) {
                        const std::size_t index = std::size_t{y} * raster + x;
                        _.log(
                            std::format(
                                "particle footprint pixel ({},{}): actual {:.6f} versus {:.6f}, density {:.6f}, "
                                "union density {:.6f}, marker offset ({:.6f},{:.6f})",
                                x, y, actual, expected, frame.m_filtered_density[index],
                                frame.m_filtered_thermal[index][3u], frame.m_marker[index][0u],
                                frame.m_marker[index][1u]));
                    }
                    expected_area += expected;
                    actual_area += actual;
                    worst_error = std::max(worst_error, std::abs(actual - expected));
                }
            }

            _.log(
                std::format(
                    "particle footprint union at {:.6f} samples/cell: area {:.6f} versus {:.6f}, max error {:.6f}",
                    samples_per_cell, actual_area, expected_area, worst_error));
            const double tolerance = samples_per_cell == kSpan2048SamplesPerCell ? 0.005 : 0.035;
            PPR_TEST_ASSERT(std::abs(actual_area - expected_area) <= tolerance * expected_area);
            PPR_TEST_ASSERT(worst_error < (samples_per_cell == kSpan2048SamplesPerCell ? 0.001 : 0.08));

            std::array<double, 3u> resolved_axis{};
            for (u32 step = 0u; step < 3u; ++step) {
                resolved_axis[step] = double(
                    frame.m_composite[(std::size_t{particle_y} * raster + particle_x + step) * 4u + 3u]);
            }

            _.log(
                std::format(
                    "WORLD_LIGHTING_MATERIAL particle_surface_marker_span samples_per_cell={:.6f} span_cells={:.3f} "
                    "centre_offset={:.5f} marker_peak={:.4f} energy={:.6f} resolved=({:.4f},{:.4f},{:.4f}) "
                    "records={} record_gap={:.6f} offset_gap={:.6f} covered={} labelled={} alpha_sum={:.4f} {}",
                    samples_per_cell, 540.0 / samples_per_cell, offset, peak_marker, energy, resolved_axis[0u],
                    resolved_axis[1u], resolved_axis[2u], records, worst_record_gap, worst_offset_gap, covered,
                    labelled, sum_alpha, describeLabelledTexels(frame, 4u)));
            return std::array<double, 7u>{
                peak_marker, resolved_axis[0u], resolved_axis[1u], resolved_axis[2u], double(covered), double(labelled),
                energy};
        };

        const auto span64 = measure(kSpan64SamplesPerCell);
        const auto span220 = measure(kSpan220SamplesPerCell);
        const auto far = measure(kSpan2048SamplesPerCell);

        // The centre mark remains present at every zoom and the two resolving
        // spans have no energy fade.
        for (const auto &measured: {span64, span220, far}) {
            PPR_TEST_ASSERT(measured[1u] >= 0.95 * measured[6u]);
            PPR_TEST_ASSERT(measured[1u] <= (1.0 + 1.0e-3) * measured[6u]);
            PPR_TEST_ASSERT(measured[0u] >= 1.0 - 1.0e-3);
        }

        PPR_TEST_ASSERT(span64[6u] == 1.0);
        PPR_TEST_ASSERT(span220[6u] == 1.0);
        PPR_TEST_ASSERT(far[6u] > 0.0 and far[6u] < 0.25);

        // At the far span the surface support is 0.1135 px and the nearest texel's
        // quadrature points are 0.948 cell away (rho = 2.203): the field must be
        // empty everywhere, including every label, so the dot is the marker alone.
        // The labelled set is logged with its labels, its raw Q.a and the marker
        // record at the same texel before it is asserted empty.
        {
            const auto frames = run(kSpan2048SamplesPerCell);
            PPR_TEST_ASSERT(frames.size() == 1u);
            const auto &frame = frames[0];
            u32 labelled = 0u;
            double peak_density = 0.0;
            for (std::size_t texel_index = 0u; texel_index < frame.m_filtered_density.size(); ++texel_index) {
                if (frame.m_filtered_label[texel_index] != 0u)
                    ++labelled;
                peak_density = (std::max) (peak_density, double(frame.m_filtered_density[texel_index]));
            }

            _.log(
                std::format(
                    "WORLD_LIGHTING_MATERIAL particle_surface_marker_far_field samples_per_cell={:.6f} "
                    "span_cells={:.3f} support_px={:.4f} peak_filtered_density={:.9f} {}",
                    kSpan2048SamplesPerCell, 540.0 / kSpan2048SamplesPerCell,
                    kDensitySurfaceRadiusScale * radius_m / kSpan2048SamplesPerCell, peak_density,
                    describeLabelledTexels(frame, 8u)));

            PPR_TEST_ASSERT(labelled == 0u);
            PPR_TEST_ASSERT(peak_density == 0.0);
            PPR_TEST_ASSERT(far[0u] >= 1.0 - 1.0e-3);
            // The resolved dot along +x: mostly covered at the centre, a partial outer
            // fringe at +1 raster sample (two content pixels) and nothing at +2 raster
            // samples (four content pixels), never a larger blob. Both ends carry the
            // same energy, so the fringe is measured against the centre.
            PPR_TEST_ASSERT(far[2u] / far[1u] > 0.05 and far[2u] / far[1u] < 0.95);
            PPR_TEST_ASSERT(far[3u] <= 1.0e-6);
            PPR_TEST_ASSERT(far[4u] >= 1.0 and far[4u] <= 25.0);
        }

        // Span220 keeps the droplet's own label: the marker only adds the fringe a
        // 1.9-sample body cannot cover, it does not replace the field.
        PPR_TEST_ASSERT(span220[5u] > 0.0);
        PPR_TEST_ASSERT(span64[5u] > 0.0);
    }

    PPR_UNIT_TEST (particle_surface_marker_keeps_an_isolated_particle_at_every_span) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_surface_marker_keeps_an_isolated_particle_at_every_span(_, fixture);
    };

    void run_particle_surface_marker_energy_fades_only_a_subpixel_particle(UnitTest::IRun &_, Fixture &fixture) {
        // Presence is not radiance. The marker guarantees a MARK, not a full-radiance
        // pixel: the winner record's fourth channel carries
        // E = saturate(pi r^2 in content pixels / kMarkerEnergyAreaContentPx2) and the
        // composite applies it only where the marker is the sample's SOLE source. The
        // curve is pinned first, then the far dot is measured against it, and the two
        // resolving spans are pinned at exactly one - which is what leaves a resolved
        // body's premultiplied output bit-identical to the previous expression.
        constexpr double radius_m = 0.28209479177387814;
        constexpr u32 raster = 256u;

        // --- the curve: zero area, one content pixel^2, saturation ----------
        PPR_TEST_ASSERT(kMarkerEnergyAreaContentPx2 == 1.0);
        PPR_TEST_ASSERT(markerEnergyAtAreaContentPx2(0.0) == 0.0);
        PPR_TEST_ASSERT(markerEnergyAtAreaContentPx2(kMarkerEnergyAreaContentPx2) == 1.0);
        PPR_TEST_ASSERT(markerEnergyAtAreaContentPx2(4.0 * kMarkerEnergyAreaContentPx2) == 1.0);
        PPR_TEST_ASSERT(markerEnergyAtAreaContentPx2(0.25 * kMarkerEnergyAreaContentPx2) == 0.25);
        // Exactly one content pixel^2 at r = 1/sqrt(pi) = .5641896 px: the fade start,
        // derived from the reference rather than restated.
        const double one_pixel_radius = std::sqrt(kMarkerEnergyAreaContentPx2 / kPi);
        PPR_TEST_ASSERT(std::abs(one_pixel_radius - kInvSqrtPi) <= 1.0e-15);
        PPR_TEST_ASSERT(
            std::abs(markerEnergyAtAreaContentPx2(kPi * one_pixel_radius * one_pixel_radius) - 1.0) <= 1.0e-15);

        // Monotone, continuous and exactly flat above the reference: no step at the
        // fade start, so a particle cannot pop as it crosses it.
        double previous = 0.0;
        for (u32 step = 0u; step <= 100u; ++step) {
            const double energy = markerEnergyAtAreaContentPx2(0.02 * double(step));
            PPR_TEST_ASSERT(energy >= previous);
            PPR_TEST_ASSERT(energy >= 0.0 and energy <= 1.0);
            previous = energy;
        }

        PPR_TEST_ASSERT(previous == 1.0);

        // The fade at representative projected radii, so the fade-start can be judged
        // without a capture: r in content pixels, its area, and the energy there.
        std::string curve;
        for (const double radius_content_px: {0.1, 0.25, 0.56, kInvSqrtPi, 1.0}) {
            const double area = kPi * radius_content_px * radius_content_px;
            curve += std::format(
                " [r={:.5f}px area={:.6f}px2 energy={:.6f}]", radius_content_px, area,
                markerEnergyAtAreaContentPx2(area));
        }

        _.log(std::format("WORLD_LIGHTING_MATERIAL particle_surface_marker_energy_curve{}", curve));

        const auto run = [&](const double samples_per_cell) {
            DensityCohortSpec cohort{};
            cohort.m_raster = raster;
            cohort.m_world_extent_m = static_cast<float>(double(raster) / samples_per_cell);
            cohort.m_particles.push_back(
                DensityParticleSpec{
                    .m_x_m = 128.5 / samples_per_cell,
                    .m_y_m = (double(raster) - 127.5) / samples_per_cell,
                    .m_radius_m = radius_m});
            return runDensityCohort(fixture, cohort, 1u);
        };

        // --- far: the marker is the sole source, so the dot fades -----------
        const auto far_frames = run(kSpan2048SamplesPerCell);
        PPR_TEST_ASSERT(far_frames.size() == 1u);
        {
            const auto &frame = far_frames[0];
            const double energy = markerEnergyForFrame(frame, radius_m);
            // 0.149 content pixels of radius: a dim mark instead of a hot dot, and
            // strictly between vanished and full radiance.
            PPR_TEST_ASSERT(energy > 0.0 and energy < 0.25);

            const std::size_t centre = std::size_t{127u} * raster + 128u;
            const std::array<double, 4u> &record = frame.m_marker[centre];
            PPR_TEST_ASSERT(record[2u] == 1.0);
            PPR_TEST_ASSERT(std::abs(record[3u] - energy) <= 2.0e-5);

            // The energy belongs to the ROW, not to the sample's sub-pixel phase, so
            // every record of the row's 3x3 candidate block stores the same value.
            u32 records = 0u;
            for (u32 y = 126u; y <= 128u; ++y) {
                for (u32 x = 127u; x <= 129u; ++x) {
                    const std::array<double, 4u> &here = frame.m_marker[std::size_t{y} * raster + x];
                    if (here[2u] <= 0.0) {
                        continue;
                    }

                    ++records;
                    PPR_TEST_ASSERT(std::abs(here[3u] - energy) <= 2.0e-5);
                }
            }

            PPR_TEST_ASSERT(records == 9u);

            // The composite is that one energy factor times the footprint coverage.
            double worst_gap = 0.0;
            for (u32 y = 124u; y <= 130u; ++y) {
                for (u32 x = 125u; x <= 131u; ++x) {
                    const double coverage = integrateParticlePixel([&](const double dx, const double dy) {
                        return markerCoverageAtDistance(std::hypot(double(x) - 128.0 + dx, double(y) - 127.0 + dy));
                    });
                    const double alpha = double(frame.m_composite[(std::size_t{y} * raster + x) * 4u + 3u]);
                    worst_gap = std::max(worst_gap, std::abs(alpha - energy * coverage));
                }
            }

            PPR_TEST_ASSERT(worst_gap <= 2.0e-3);
            _.log(
                std::format(
                    "WORLD_LIGHTING_MATERIAL particle_surface_marker_energy_far samples_per_cell={:.6f} "
                    "radius_content_px={:.6f} energy={:.6f} centre_alpha={:.6f} alpha_gap={:.6f} records={}",
                    kSpan2048SamplesPerCell,
                    kMarkerContentPixelsPerRasterSample * radius_m / double(frame.m_pixel_world), energy,
                    double(frame.m_composite[centre * 4u + 3u]), worst_gap, records));
        }

        // --- near: the resolving spans carry energy exactly one -------------
        // A resolved body is the field's own data, and the shader's resolved path
        // multiplies by the literal 1.0, so its premultiplied value is the previous
        // expression unchanged. At these zooms the row's projected area is several
        // content pixels squared, so the factor is exactly one: nothing near the
        // camera moves.
        for (const double samples_per_cell: {kSpan64SamplesPerCell, kSpan220SamplesPerCell}) {
            const auto frames = run(samples_per_cell);
            PPR_TEST_ASSERT(frames.size() == 1u);
            const auto &frame = frames[0];
            PPR_TEST_ASSERT(markerEnergyForFrame(frame, radius_m) == 1.0);
            const std::size_t centre = std::size_t{127u} * raster + 128u;
            PPR_TEST_ASSERT(frame.m_marker[centre][3u] == 1.0);
            PPR_TEST_ASSERT(double(frame.m_composite[centre * 4u + 3u]) >= 0.95);
        }
    }

    PPR_UNIT_TEST (particle_surface_marker_energy_fades_only_a_subpixel_particle) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_surface_marker_energy_fades_only_a_subpixel_particle(_, fixture);
    };

    void run_particle_surface_marker_is_a_union_and_never_a_second_draw(UnitTest::IRun &_, Fixture &fixture) {
        // "No double draw" in the union's own terms: two coincident liquid particles
        // must produce ONE winner record and ONE coverage, because the marker is a
        // winner selection and a max, never an additive layer.
        //
        // The cohort sits past the sampled extinction (0.263672 px/cell, rho = 2.203
        // at the nearest quadrature point) on purpose: the density field SUMS every
        // coincident row's weight, so at any resolving zoom the second particle
        // legitimately doubles Q.a and the two cohorts differ through the body, not
        // through the marker. Isolating the marker requires a field that contributes
        // nothing at all - which is exactly the far-zoom case this increment exists
        // for.
        constexpr double radius_m = 0.28209479177387814;
        constexpr u32 raster = 256u;

        const auto run = [&](const u32 count) {
            DensityCohortSpec cohort{};
            cohort.m_raster = raster;
            cohort.m_world_extent_m = static_cast<float>(double(raster) / kSpan2048SamplesPerCell);
            for (u32 index = 0u; index < count; ++index) {
                cohort.m_particles.push_back(
                    DensityParticleSpec{
                        .m_x_m = 128.5 / kSpan2048SamplesPerCell,
                        .m_y_m = (double(raster) - 127.5) / kSpan2048SamplesPerCell,
                        .m_radius_m = radius_m});
            }

            return runDensityCohort(fixture, cohort, 1u);
        };

        const auto single = run(1u);
        const auto doubled = run(2u);
        PPR_TEST_ASSERT(single.size() == 1u and doubled.size() == 1u);
        PPR_TEST_ASSERT(single[0].m_marker.size() == doubled[0].m_marker.size());
        for (std::size_t texel_index = 0u; texel_index < single[0].m_marker.size(); ++texel_index) {
            for (u32 channel = 0u; channel < 4u; ++channel) {
                PPR_TEST_ASSERT(single[0].m_marker[texel_index][channel] == doubled[0].m_marker[texel_index][channel]);
            }
        }

        // The resolved image is identical too: the second coincident candidate is
        // occluded by the first at the same distance, so coverage never doubles.
        PPR_TEST_ASSERT(single[0].m_composite.size() == doubled[0].m_composite.size());
        u32 different = 0u;
        for (std::size_t value = 0u; value < single[0].m_composite.size(); ++value) {
            if (single[0].m_composite[value] != doubled[0].m_composite[value])
                ++different;
        }

        PPR_TEST_ASSERT(different == 0u);
        const std::size_t centre = std::size_t{127u} * raster + 128u;
        PPR_TEST_ASSERT(double(doubled[0].m_composite[centre * 4u + 3u]) <= 1.0 + 1.0e-6);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_marker_union single_alpha={:.6f} double_alpha={:.6f} "
                "different={}",
                double(single[0].m_composite[centre * 4u + 3u]), double(doubled[0].m_composite[centre * 4u + 3u]),
                different));
    }

    PPR_UNIT_TEST (particle_surface_marker_is_a_union_and_never_a_second_draw) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_surface_marker_is_a_union_and_never_a_second_draw(_, fixture);
    };

    void run_particle_surface_marker_is_stable_under_subpixel_translation(UnitTest::IRun &_, Fixture &fixture) {
        // A subpixel camera move must translate the dot, not make it appear and
        // disappear: the resolved coverage is the footprint integral of the same
        // 1-raster-sample (2-content-pixel) disc, so its integrated area is stable
        // while its centroid follows the camera. The marker is recomputed from the
        // camera like the field, and a held publication at an unchanged camera
        // reproduces it bit for bit. The cohort is the same past-extinction far
        // reference as the union probe, so every measured alpha belongs to the marker
        // alone. That row's energy is far below one at this zoom, so it is a uniform
        // scale on the whole image: the measurements below divide it out (after
        // asserting it against the CPU mirror) to keep pinning the profile, the
        // extent and the phase stability, which the energy must never touch.
        constexpr double radius_m = 0.28209479177387814;
        constexpr u32 raster = 256u;

        const auto run = [&](const double camera_offset_px, const u32 frames) {
            DensityCohortSpec cohort{};
            cohort.m_raster = raster;
            cohort.m_world_extent_m = static_cast<float>(double(raster) / kSpan2048SamplesPerCell);
            cohort.m_camera_offset_px = camera_offset_px;
            cohort.m_particles.push_back(
                DensityParticleSpec{
                    .m_x_m = 128.5 / kSpan2048SamplesPerCell,
                    .m_y_m = (double(raster) - 127.5) / kSpan2048SamplesPerCell,
                    .m_radius_m = radius_m});
            return runDensityCohort(fixture, cohort, frames, frames > 1u);
        };

        // The dot's own measurements: integrated alpha, peak alpha, the count of
        // half-covered pixels and the alpha-weighted centroid. Every value is reported
        // with the row's ENERGY divided out, because the energy is a property of the
        // row (one factor for the whole frame) while the coverage profile is what
        // these windows pin; the energy itself is asserted against the CPU mirror
        // first, so dividing it out cannot hide a wrong brightness.
        const auto measure = [&](const DensityFrameResult &frame) {
            const double energy = markerEnergyForFrame(frame, radius_m);
            PPR_TEST_ASSERT(energy > 0.0);
            double area = 0.0;
            double peak = 0.0;
            double weight = 0.0;
            double centroid_x = 0.0;
            double centroid_y = 0.0;
            u32 half_covered = 0u;
            for (u32 y = 0u; y < raster; ++y) {
                for (u32 x = 0u; x < raster; ++x) {
                    const double alpha = double(frame.m_composite[(std::size_t{y} * raster + x) * 4u + 3u]);
                    area += alpha / energy;
                    peak = (std::max) (peak, alpha / energy);
                    if (alpha >= 0.5 * energy)
                        ++half_covered;
                    weight += alpha;
                    centroid_x += alpha * (double(x) + 0.5);
                    centroid_y += alpha * (double(y) + 0.5);
                }
            }

            PPR_TEST_ASSERT(weight > 0.0);
            return std::array<double, 5u>{area, peak, double(half_covered), centroid_x / weight, centroid_y / weight};
        };

        const auto base = run(0.0, 1u);
        PPR_TEST_ASSERT(base.size() == 1u);
        const auto base_measure = measure(base[0]);
        // Radial integration of the full core plus the linear ramp gives 7π/12.
        constexpr double reference_area = 7.0 * std::numbers::pi / 12.0;
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_marker_base area={:.6f} peak={:.6f} "
                "half_covered={} centroid_x={:.4f} reference_peak={:.6f}",
                base_measure[0u], base_measure[1u], base_measure[2u], base_measure[3u], markerReferencePeak(0.0)));

        std::array<double, 3u> areas{};
        for (u32 step = 0u; step < 3u; ++step) {
            const double offset_px = 0.25 * double(step);
            const auto moved = step == 0u ? base : run(offset_px, 1u);
            PPR_TEST_ASSERT(moved.size() == 1u);
            const auto measured = measure(moved[0]);
            const double reference_peak = markerReferencePeak(offset_px);
            // Logged before asserting: a drifting peak reports both sides.
            _.log(
                std::format(
                    "WORLD_LIGHTING_MATERIAL particle_surface_marker_phase offset_px={:.3f} peak={:.6f} "
                    "reference_peak={:.6f} area={:.6f} half_covered={}",
                    offset_px, measured[1u], reference_peak, measured[0u], measured[2u]));
            PPR_TEST_ASSERT(std::abs(measured[1u] - reference_peak) <= 0.005);
            PPR_TEST_ASSERT(std::abs(measured[0u] - reference_area) <= 0.01 * reference_area);
            PPR_TEST_ASSERT(measured[2u] >= 1.0 and measured[2u] <= 3.0);
            areas[step] = measured[0u];

            // The dot follows the camera: its alpha-weighted centroid moves by the
            // same subpixel amount, in the fixture's own sign convention for a +x
            // camera shift.
            if (step != 0u) {
                const double moved_x = measured[3u] - base_measure[3u];
                PPR_TEST_ASSERT(std::abs(moved_x + offset_px) <= 0.1);
                PPR_TEST_ASSERT(std::abs(measured[4u] - base_measure[4u]) <= 0.1);
            }
        }

        const double smallest = (std::min) ({areas[0u], areas[1u], areas[2u]});
        const double largest = (std::max) ({areas[0u], areas[1u], areas[2u]});
        PPR_TEST_ASSERT(largest <= smallest * 1.01);

        // Held publication, unchanged camera: the marker and the composite are
        // reproduced bit for bit; a camera move changes the record, so nothing is a
        // retained presence image.
        const auto held = run(0.0, 2u);
        PPR_TEST_ASSERT(held.size() == 2u);
        for (std::size_t texel_index = 0u; texel_index < held[0].m_marker.size(); ++texel_index) {
            for (u32 channel = 0u; channel < 4u; ++channel) {
                PPR_TEST_ASSERT(held[0].m_marker[texel_index][channel] == held[1].m_marker[texel_index][channel]);
            }
        }

        const auto shifted_frames = run(0.25, 1u);
        PPR_TEST_ASSERT(shifted_frames.size() == 1u);
        u32 moved_texels = 0u;
        for (std::size_t texel_index = 0u; texel_index < held[0].m_marker.size(); ++texel_index) {
            if (held[0].m_marker[texel_index] != shifted_frames[0].m_marker[texel_index])
                ++moved_texels;
        }

        PPR_TEST_ASSERT(moved_texels > 0u);
        _.log(
            std::format(
                "WORLD_LIGHTING_MATERIAL particle_surface_marker_subpixel areas=({:.4f},{:.4f},{:.4f}) "
                "peak={:.4f} half_covered={} centroid_x={:.4f} moved_texels={}",
                areas[0u], areas[1u], areas[2u], base_measure[1u], base_measure[2u], base_measure[3u], moved_texels));
    }

    PPR_UNIT_TEST (particle_surface_marker_is_stable_under_subpixel_translation) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();
        run_particle_surface_marker_is_stable_under_subpixel_translation(_, fixture);
    };
    // ------------------------------------------------------------------
    // routine particle-cohort family
    // ------------------------------------------------------------------

    // One device and one shader session serve every cohort probe. Each cohort
    // still constructs and tears down its own Renderer and GridPass, so its
    // staged world, retained rows and hold state are unchanged; only the
    // repeated device/session initialization is shared. The first pass pays the
    // program compile, and later passes reuse the cached module.
    PPR_UNIT_TEST (particle_cohort_family) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize();

        run_particle_density_span_and_droplet_cohorts_keep_the_reference_area(_, fixture);
        run_particle_surface_equal_distance_competition_keeps_the_first_row(_, fixture);
        run_particle_surface_solid_and_liquid_share_the_field_but_not_the_response(_, fixture);
        run_particle_density_empty_lane_clears_and_one_splat_integrates_to_its_area(_, fixture);
        run_particle_density_lattice_saturates_and_holds_area_under_subpixel_translation(_, fixture);
        run_particle_surface_two_materials_of_one_class_hold_one_label_per_texel(_, fixture);
        run_particle_surface_solid_contour_matches_the_sdf(_, fixture);
        run_particle_surface_solid_thermal_is_added_once(_, fixture);
        run_particle_surface_filter_refilters_on_a_camera_change_and_holds_bit_identical(_, fixture);
        run_particle_surface_material_border_matches_the_quadrature_oracle(_, fixture);
        run_particle_surface_authored_emission_is_added_once(_, fixture);
        run_particle_surface_composite_uses_four_distinct_scene_samples(_, fixture);
        run_particle_surface_two_classes_touch_at_one_owner_per_sample(_, fixture);
        run_particle_density_held_frame_repeats_the_field(_, fixture);
        run_particle_surface_requires_the_prepared_field(_, fixture);
        run_particle_surface_packed_boundary_coverage(_, fixture);
        run_particle_surface_filter_matches_the_documented_operator(_, fixture);
        run_particle_surface_filter_bridges_the_reference_gap_and_keeps_the_detached_pair(_, fixture);
        run_particle_surface_filter_keeps_the_isolated_droplet_growth_bounded(_, fixture);
        run_particle_surface_filter_keeps_a_sheet_and_meets_the_reference_scallop(_, fixture);
        run_particle_surface_marker_keeps_an_isolated_particle_at_every_span(_, fixture);
        run_particle_surface_marker_energy_fades_only_a_subpixel_particle(_, fixture);
        run_particle_surface_marker_is_a_union_and_never_a_second_draw(_, fixture);
        run_particle_surface_marker_is_stable_under_subpixel_translation(_, fixture);
    };
}

namespace pP::tests {
    // ------------------------------------------------------------------
    // sample-rate categorical material, shared BRDF table and gas suite
    // ------------------------------------------------------------------

    // Routine: the merged cohort family. Validation keeps the individual
    // leaves so a failure still names the original probe.
    const UnitTest &world_lighting_material_cohortTests() noexcept {
        static const UnitTest group = UnitTest::Named("world_lighting_material_cohort") / [](UnitTest::IRun &run) {
            run.recurse({
                detail::WorldLightingMaterial::particle_cohort_family,
            });
        };
        return group;
    }

    const UnitTest &world_lighting_material_cohort_fullTests() noexcept {
        static const UnitTest group = UnitTest::Named("world_lighting_material_cohort_full") / [](UnitTest::IRun &run) {
            run.recurse({
                detail::WorldLightingMaterial::particle_density_span_and_droplet_cohorts_keep_the_reference_area,
                detail::WorldLightingMaterial::particle_surface_equal_distance_competition_keeps_the_first_row,
                detail::WorldLightingMaterial::particle_surface_solid_and_liquid_share_the_field_but_not_the_response,
                detail::WorldLightingMaterial::particle_density_empty_lane_clears_and_one_splat_integrates_to_its_area,
                detail::WorldLightingMaterial::
                    particle_density_lattice_saturates_and_holds_area_under_subpixel_translation,
                detail::WorldLightingMaterial::particle_surface_two_materials_of_one_class_hold_one_label_per_texel,
                detail::WorldLightingMaterial::particle_surface_solid_contour_matches_the_sdf,
                detail::WorldLightingMaterial::particle_surface_solid_thermal_is_added_once,
                detail::WorldLightingMaterial::
                    particle_surface_filter_refilters_on_a_camera_change_and_holds_bit_identical,
                detail::WorldLightingMaterial::particle_surface_material_border_matches_the_quadrature_oracle,
                detail::WorldLightingMaterial::particle_surface_authored_emission_is_added_once,
                detail::WorldLightingMaterial::particle_surface_composite_uses_four_distinct_scene_samples,
                detail::WorldLightingMaterial::particle_surface_two_classes_touch_at_one_owner_per_sample,
                detail::WorldLightingMaterial::particle_density_held_frame_repeats_the_field,
                detail::WorldLightingMaterial::particle_surface_requires_the_prepared_field,
                detail::WorldLightingMaterial::particle_surface_packed_boundary_coverage,
                detail::WorldLightingMaterial::particle_surface_filter_matches_the_documented_operator,
                detail::WorldLightingMaterial::liquid_normal_map_changes_shading_without_changing_the_surface,
                detail::WorldLightingMaterial::particle_layer_odd_p3_crop_matches_liquid_across_an_edge_and_corner,
                detail::WorldLightingMaterial::
                    particle_surface_filter_bridges_the_reference_gap_and_keeps_the_detached_pair,
                detail::WorldLightingMaterial::particle_surface_filter_keeps_the_isolated_droplet_growth_bounded,
                detail::WorldLightingMaterial::particle_surface_filter_keeps_a_sheet_and_meets_the_reference_scallop,
                detail::WorldLightingMaterial::particle_surface_marker_keeps_an_isolated_particle_at_every_span,
                detail::WorldLightingMaterial::particle_surface_marker_energy_fades_only_a_subpixel_particle,
                detail::WorldLightingMaterial::particle_surface_marker_is_a_union_and_never_a_second_draw,
                detail::WorldLightingMaterial::particle_surface_marker_is_stable_under_subpixel_translation,
            });
        };
        return group;
    }

    const UnitTest &world_lighting_materialTests() noexcept {
        static const UnitTest group = UnitTest::Named("world_lighting_material") / [](UnitTest::IRun &run) {
            run.recurse({
                detail::WorldLightingMaterial::brdf_lut_matches_independent_binary64_integration,
                detail::WorldLightingMaterial::brdf_lut_sampling_clamps_at_both_edges,
                detail::WorldLightingMaterial::optical_volume_absorbs_and_scatters_backlight_over_the_material_path,
                detail::WorldLightingMaterial::each_optical_sample_carries_both_dispersed_channels,
                detail::WorldLightingMaterial::flat_optical_faces_bend_the_backdrop_at_oblique_incidence,
                detail::WorldLightingMaterial::clear_optical_reflection_survives_without_hiding_zero_opacity_backdrop,
                detail::WorldLightingMaterial::nearly_clear_liquid_leaves_the_live_destination_visible,
                detail::WorldLightingMaterial::slab_indirect_draw_writes_faceted_fronts_walls_and_clears_after_shrink,
                detail::WorldLightingMaterial::slab_material_projects_maps_lights_walls_and_composes_artwork_at_depth,
                detail::WorldLightingMaterial::black_environment_and_no_emission_is_black,
                detail::WorldLightingMaterial::perspective_and_orthographic_view_vectors_match_the_eye_contract,
                detail::WorldLightingMaterial::categorical_view_vector_matches_the_literal_grid_frame_path,
                detail::WorldLightingMaterial::categorical_base_color_normal_bombing_and_period_contracts,
                detail::WorldLightingMaterial::doubling_environment_doubles_reflected_hdr,
                detail::WorldLightingMaterial::ambient_defaults_match_previous_hdr_bytes_and_respect_diffuse_occlusion,
                detail::WorldLightingMaterial::metallic_and_roughness_endpoints_change_visible_response,
                detail::WorldLightingMaterial::authored_albedo_and_normal_change_visible_response,
                detail::WorldLightingMaterial::uniform_environment_is_independent_of_ch_direction,
                detail::WorldLightingMaterial::zero_xy_normal_and_reflection_are_continuous,
                detail::WorldLightingMaterial::authored_emission_is_added_once_and_thermal_matches_source,
                detail::WorldLightingMaterial::gas_angular_mean_uses_the_decoded_dc_field,
                detail::WorldLightingMaterial::background_dc_bilinear_preserves_chromatic_edges_and_clamps,
                detail::WorldLightingMaterial::background_dc_bilinear_smooth_fixture_p95,
                detail::WorldLightingMaterial::display_field_b_spline_reproduces_a_smooth_affine_ramp,
                detail::WorldLightingMaterial::
                    background_probe_exclusion_preserves_constant_and_separates_diagonal_sides,
                detail::WorldLightingMaterial::fine_ch_stochastic_draw_selects_one_joint_tap_for_a_fixed_key,
                detail::WorldLightingMaterial::grid_frame_sampling_key_carries_the_committed_phase_history_and_cycle,
                detail::WorldLightingMaterial::stochastic_draw_sequence_is_spread_in_space_and_time,
                detail::WorldLightingMaterial::gas_uses_nonzero_ch_angular_mean_and_alpha_composition,
                detail::WorldLightingMaterial::fine_ch_bilinear_preserves_transmissive_ramp_and_signed_ac,
                detail::WorldLightingMaterial::grid_tiles_sample_rate_boundary_selects_distinct_cell_materials,
                detail::WorldLightingMaterial::grid_frame_reflection_matches_the_cpu_contract,
                detail::WorldLightingMaterial::terrain_texture_footprint_selects_one_finer_mip_in_a_fragment_draw,
                detail::WorldLightingMaterial::terrain_relief_does_not_move_the_ao_or_roughness_sample,
                detail::WorldLightingMaterial::terrain_relief_uses_fixed_ortho_tilt_and_bounded_perspective,
                detail::WorldLightingMaterial::terrain_material_ao_treats_diffuse_and_specular_separately,
                detail::WorldLightingMaterial::terrain_anisotropy_preserves_dc_bounds_and_specular_bits,
                detail::WorldLightingMaterial::background_receives_once_at_the_perspective_rear_hit,
                detail::WorldLightingMaterial::opaque_thermal_glow_and_receive_only_thermal_exclusion,
                detail::WorldLightingMaterial::inspection_settings_reject_unknown_or_retired_views,
                detail::WorldLightingMaterial::inspection_views_decode_published_records_without_mutation,
                detail::WorldLightingMaterial::inspection_occupancy_places_boundaries_on_native_cells,
                detail::WorldLightingMaterial::inspection_radiance_uses_uniform_radii_and_exact_two_cell_blocks,
                detail::WorldLightingMaterial::inspection_radiance_resolves_opposite_directions_of_the_same_probe,
                detail::WorldLightingMaterial::inspection_radiance_stroke_is_capped_and_fades_with_lattice,
                detail::WorldLightingMaterial::presentation_tint_rgb9e5_matches_the_authored_palette_bytes,
                detail::WorldLightingMaterial::presentation_motion_half_round_trips_and_clamps,
                detail::WorldLightingMaterial::presentation_material_word_reconstructs_the_canonical_pack_cell_word,
                detail::WorldLightingMaterial::presentation_position_precision_budget_pins_the_far_corner_quantum,
                detail::WorldLightingMaterial::presentation_row_layout_matches_the_cpu_twin,
                detail::WorldLightingMaterial::particle_palette_lookup_never_falls_back_to_another_material,
                // Orientation ramp/slew/decay kernels were defined but never registered
                // after the particle-class migration; the leaves are current-path.
                detail::WorldLightingMaterial::particle_orientation_ramp_and_flip_take_eight_and_sixteen_updates,
                detail::WorldLightingMaterial::particle_orientation_slew_clamps_and_tie_direction,
                detail::WorldLightingMaterial::particle_orientation_zero_confidence_holds_the_axis_and_rounds,
                detail::WorldLightingMaterial::particle_orientation_decoded_axis_stays_inside_the_stated_bound,
                detail::WorldLightingMaterial::particle_flow_cue_maps_motion_to_bounded_stretch,
                detail::WorldLightingMaterial::particle_flow_cue_is_the_identity_at_zero_motion,
                detail::WorldLightingMaterial::particle_flow_cue_samples_a_per_cell_motion_field,
                detail::WorldLightingMaterial::particle_flow_cue_renormalises_partial_taps,
                detail::WorldLightingMaterial::particle_tangent_follows_the_fill_field,
                detail::WorldLightingMaterial::particle_tangent_energy_gate_fades_weak_fields,
                detail::WorldLightingMaterial::particle_tangent_gate_admits_only_strong_axis_flips,
                detail::WorldLightingMaterial::particle_surface_constants_match_revision_five,
                detail::WorldLightingMaterial::particle_surface_solid_shape_metric,
                detail::WorldLightingMaterial::particle_surface_isolated_neutral_draws_the_apparent_radius,
                detail::WorldLightingMaterial::particle_surface_integrated_weight_is_the_reference_area,
                detail::WorldLightingMaterial::particle_surface_kernel_is_zero_at_and_beyond_the_support,
                detail::WorldLightingMaterial::particle_surface_lattice_closes_the_rest_grid,
                detail::WorldLightingMaterial::particle_surface_lab_coverage_matches_cpu_mirror,
                detail::WorldLightingMaterial::particle_coverage_frozen_row_harness,
                detail::WorldLightingMaterial::particle_surface_label_selection_keeps_the_first_stable_row,
                detail::WorldLightingMaterial::particle_surface_categorical_reconstruction_never_filters_ids,
                detail::WorldLightingMaterial::particle_surface_two_liquids_of_one_class_keep_one_owner_per_texel,
                detail::WorldLightingMaterial::
                    particle_surface_deferred_composite_premultiplies_once_and_guards_the_field,
                detail::WorldLightingMaterial::particle_surface_reconstruction_keeps_the_true_edge_coordinate,
                detail::WorldLightingMaterial::particle_surface_categorical_derivative_matches_a_finite_difference,
                detail::WorldLightingMaterial::particle_surface_terrain_exclusion_masks_each_quadrature_point,
                // The one-texel contour threshold moved into the deferred-composite
                // probe when the density field was replaced by L/Z/Q/G.
                // Revision 7 world-space smoothing: the operator, the reference gap
                // bridge, the droplet bound, sheet survival with the amplitude
                // targets, and the held/re-filtered lifetime.
                // Revision 8 minimum-presence marker: the survival guarantee at every
                // span, the union that never double-draws, and its subpixel stability.
                detail::WorldLightingMaterial::particle_classes_declare_their_state_and_draw_once_per_class,
                detail::WorldLightingMaterial::held_publication_reculls_retained_rows_against_the_current_camera,
                detail::WorldLightingMaterial::held_recull_keeps_global_ascending_ids_across_blocks,
                detail::WorldLightingMaterial::
                    held_publication_keeps_the_accepted_liquid_lane_after_a_rejected_inventory,
                detail::WorldLightingMaterial::opaque_terrain_ownership_occludes_solid_and_liquid_particles,
                detail::WorldLightingMaterial::excavated_vacuum_survives_and_opaque_terrain_clips_the_particle,
            });
        };
        return group;
    }
}
