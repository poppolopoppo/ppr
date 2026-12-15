module;
#include "pP/Macros.h"
#include "pP/UnitTest.h"
#include <slang.h>

module engine.tests.app;

import std;
import engine.core;
import engine.app;
import engine.math;
import engine.rhi;
import engine.shader;

namespace pP::tests::detail::WorldLightingCascade {
    // ------------------------------------------------------------------
    // fixture values
    // ------------------------------------------------------------------

    inline constexpr u32 kEdge = WorldLightingPass::kWorldEdge;
    inline constexpr u32 kCells = WorldLightingPass::kCellCount;
    inline constexpr u32 kMaterialCount = 8u;

    inline constexpr u32 kOpaque = 1u;
    inline constexpr u32 kReceiveOnly = 2u;
    inline constexpr u32 kEmissive = 3u;
    inline constexpr u32 kMetal = 4u;
    inline constexpr u32 kDiffuse = 5u;
    inline constexpr u32 kHot = 6u;

    constexpr u32 cellIndex(const u32 x, const u32 y) noexcept {
        return y * kEdge + x;
    }

    [[nodiscard]] float3 rgb(const float r, const float g, const float b) noexcept {
        return float3{r, g, b};
    }

    // RGB9E5 shares one exponent, so a small channel carries the shared quantum
    // of the largest component. Comparisons use that quantum, not the small
    // channel's own magnitude.
    [[nodiscard]] bool closeRGB9E5(const float3 actual, const float3 expected) noexcept {
        const float scale = (std::max)({
            std::abs(actual.x), std::abs(actual.y), std::abs(actual.z), std::abs(expected.x), std::abs(expected.y),
            std::abs(expected.z)});
        const float tolerance = 3.0e-3f * scale + 1.0e-6f;
        return std::abs(actual.x - expected.x) <= tolerance and
               std::abs(actual.y - expected.y) <= tolerance and
               std::abs(actual.z - expected.z) <= tolerance;
    }

    // ------------------------------------------------------------------
    // device fixture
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
            PPR_TEST_ASSERT(m_rhi->getDevice().getDeviceType() == backend);
            PPR_TEST_ASSERT(
                not make_error_code(m_rhi->getDevice().getQueue(rhi::QueueType::Graphics, m_queue.writeRef())));

            const rhi::DeviceInfo &info = m_rhi->getDevice().getInfo();
            _.log(
                std::format(
                    "WORLD_LIGHTING_CASCADE api={} adapter={} backend={}",
                    info.apiName != nullptr ? info.apiName : "unknown",
                    info.adapterName != nullptr ? info.adapterName : "unknown", static_cast<int>(info.deviceType)));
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

    // ------------------------------------------------------------------
    // buffer, texture and submission plumbing
    // ------------------------------------------------------------------

    [[nodiscard]] rhi::ComPtr<rhi::IBuffer> makeShaderBuffer(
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

    [[nodiscard]] rhi::ComPtr<rhi::ICommandEncoder> makeEncoder(Fixture &fixture) {
        rhi::ComPtr<rhi::ICommandEncoder> encoder;
        PPR_TEST_ASSERT(not make_error_code(fixture.m_queue->createCommandEncoder(encoder.writeRef())));
        return encoder;
    }

    void submit(Fixture &fixture, rhi::ICommandEncoder &encoder, const bool wait = true) {
        rhi::ComPtr<rhi::ICommandBuffer> commands;
        PPR_TEST_ASSERT(not make_error_code(encoder.finish(commands.writeRef())));
        PPR_TEST_ASSERT(not make_error_code(fixture.m_queue->submit(commands)));
        if (wait) {
            PPR_TEST_ASSERT(not make_error_code(fixture.m_queue->waitOnHost()));
        }
    }

    [[nodiscard]] std::vector<u32> readWords(
        Fixture &fixture, rhi::IBuffer *const buffer, const u64 offset_bytes, const u64 size_bytes) {
        PPR_TEST_ASSERT(buffer != nullptr);
        std::vector<u32> words(static_cast<std::size_t>(size_bytes / sizeof(u32)));
        PPR_TEST_ASSERT(
            not make_error_code(fixture.device().readBuffer(buffer, offset_bytes, size_bytes, words.data())));
        return words;
    }

    [[nodiscard]] u32 readSourceWord(Fixture &fixture, const WorldLightingPass &pass, const u32 x, const u32 y) {
        const auto words = readWords(
            fixture, pass.acceptedMediumForTest(), static_cast<u64>(cellIndex(x, y)) * 4u * sizeof(u32),
            4u * sizeof(u32));
        return words[1u];
    }

    struct DisplayDcReadback {
        rhi::ComPtr<slang::IBlob> m_pixels{};
        rhi::SubresourceLayout m_layout{};

        [[nodiscard]] lighting::DisplayCHTexel texel(const u32 x, const u32 y) const {
            const auto *const bytes = static_cast<const std::byte *>(m_pixels->getBufferPointer());
            lighting::DisplayCHTexel dc{};
            std::memcpy(&dc, bytes + y * m_layout.rowPitch + x * sizeof(dc), sizeof(dc));
            return dc;
        }
    };

    [[nodiscard]] DisplayDcReadback readDisplayDc(Fixture &fixture, const WorldLightingPass &pass) {
        rhi::ITexture *const texture = pass.fineCHDcForTest();
        PPR_TEST_ASSERT(texture != nullptr);

        DisplayDcReadback result{};
        PPR_TEST_ASSERT(not make_error_code(
            fixture.device().readTexture(texture, 0u, 0u, result.m_pixels.writeRef(), &result.m_layout)));
        return result;
    }

    // ------------------------------------------------------------------
    // categorical map and palette fixtures
    // ------------------------------------------------------------------

    struct CategoricalMap {
        std::vector<u32> m_words{};

        CategoricalMap() {
            m_words.assign(kCells, 0u);
        }

        void occupy(const u32 x, const u32 y, const u32 material = kOpaque, const double kelvin = 300.0) {
            PPR_TEST_ASSERT(x < kEdge and y < kEdge);
            const auto word = lighting::packCell(static_cast<u16>(material), kelvin);
            PPR_TEST_ASSERT(word.has_value());
            m_words[cellIndex(x, y)] = *word;
        }

        void fill(const u32 material, const double kelvin = 300.0) {
            const auto word = lighting::packCell(static_cast<u16>(material), kelvin);
            PPR_TEST_ASSERT(word.has_value());
            m_words.assign(kCells, *word);
        }

        void fillRect(
            const u32 x0, const u32 y0, const u32 x1, const u32 y1, const u32 material, const double kelvin = 300.0) {
            for (u32 y = y0; y <= y1; ++y) {
                for (u32 x = x0; x <= x1; ++x) {
                    occupy(x, y, material, kelvin);
                }
            }
        }
    };

    [[nodiscard]] std::array<GridTerrainVisual, kMaterialCount> makePalette() {
        std::array<GridTerrainVisual, kMaterialCount> palette{};
        for (u32 index = 0u; index < palette.size(); ++index) {
            palette[index].m_material_id = index;
            palette[index].m_color_rgba = 0xffff'ffffu;
            palette[index].m_opacity = 1.0f;
            palette[index].m_ior = 1.5f;
            palette[index].m_filtered_mean_rgb[0] = 1.0f;
            palette[index].m_filtered_mean_rgb[1] = 1.0f;
            palette[index].m_filtered_mean_rgb[2] = 1.0f;
        }

        palette[kReceiveOnly].m_surface_flags = kGridSurfaceOpticalBlend;
        palette[kReceiveOnly].m_opacity = 0.5f;
        palette[kEmissive].m_emissive_rgb[0] = 1.0f;
        palette[kEmissive].m_emissive_rgb[1] = 0.5f;
        palette[kEmissive].m_emissive_rgb[2] = 0.25f;
        palette[kEmissive].m_emissive_strength = 2.0f;
        palette[kMetal].m_metallic = 1.0f;
        palette[kMetal].m_emissive_rgb[1] = 0.5f;
        palette[kMetal].m_emissive_strength = 1.0f;
        palette[kHot].m_metallic = 1.0f;
        return palette;
    }

    [[nodiscard]] std::array<lighting::SourceMaterial, kMaterialCount> makeSourcePalette() {
        std::array<lighting::SourceMaterial, kMaterialCount> palette{};
        const auto white = rgb(1.0f, 1.0f, 1.0f);
        const auto store = [&palette](
                               const u32 material, const float3 emission, const double strength, const float3 tint,
                               const float metallic) {
            const auto record = lighting::makeSourceMaterial(emission, strength, tint, rgb(1.0f, 1.0f, 1.0f), metallic);
            PPR_TEST_ASSERT(record.has_value());
            palette[material] = *record;
        };

        store(kOpaque, rgb(0.0f, 0.0f, 0.0f), 0.0, rgb(0.5f, 0.5f, 0.5f), 0.0f);
        store(kEmissive, rgb(1.0f, 0.5f, 0.25f), 2.0, white, 0.0f);
        store(kMetal, rgb(0.0f, 0.5f, 0.0f), 1.0, white, 1.0f);
        store(kDiffuse, rgb(0.0f, 0.0f, 0.0f), 0.0, white, 0.0f);
        store(kHot, rgb(0.0f, 0.0f, 0.0f), 0.0, white, 1.0f);
        palette[kReceiveOnly] = lighting::SourceMaterial{};
        return palette;
    }

    [[nodiscard]] rhi::ComPtr<rhi::IBuffer> uploadPalette(
        Fixture &fixture, const std::array<GridTerrainVisual, kMaterialCount> &palette) {
        return makeShaderBuffer(fixture.device(), sizeof(palette), sizeof(GridTerrainVisual), palette.data());
    }

    [[nodiscard]] rhi::ComPtr<rhi::IBuffer> uploadSourcePalette(
        Fixture &fixture, const std::array<lighting::SourceMaterial, kMaterialCount> &palette) {
        return makeShaderBuffer(fixture.device(), sizeof(palette), sizeof(lighting::SourceMaterial), palette.data());
    }

    [[nodiscard]] rhi::ComPtr<rhi::IBuffer> uploadTerrain(Fixture &fixture, const CategoricalMap &map) {
        return makeShaderBuffer(fixture.device(), map.m_words.size() * sizeof(u32), sizeof(u32), map.m_words.data());
    }

    // ------------------------------------------------------------------
    // committed thermal table and binary64 reference
    // ------------------------------------------------------------------

    struct ThermalTable {
        std::vector<u8> m_bytes{};
        rhi::ComPtr<rhi::IBuffer> m_buffer{};

        // Rows are log-spaced exactly as thermal_emission.slang computes them.
        [[nodiscard]] static u32 rowFor(const double kelvin) noexcept {
            const double q = static_cast<double>(lighting::kThermalLutRows - 1u) *
                             std::log(kelvin / lighting::kThermalLutMinKelvin) /
                             std::log(lighting::kThermalLutMaxKelvin / lighting::kThermalLutMinKelvin);
            return (std::min) (static_cast<u32>(std::floor(q)), lighting::kThermalLutRows - 1u);
        }

        void load(Fixture &fixture) {
            m_bytes.assign(lighting::kThermalLutBytes, 0u);
            std::ifstream file{std::filesystem::current_path() / "lighting" / "thermal_lut.bin", std::ios::binary};
            PPR_TEST_ASSERT(file.is_open());
            file.read(reinterpret_cast<char *>(m_bytes.data()), static_cast<std::streamsize>(m_bytes.size()));
            PPR_TEST_ASSERT(file.gcount() == static_cast<std::streamsize>(m_bytes.size()));

            upload(fixture);
        }

        void upload(Fixture &fixture) {
            PPR_TEST_ASSERT(m_bytes.size() == lighting::kThermalLutBytes);
            m_buffer = makeShaderBuffer(fixture.device(), m_bytes.size(), lighting::kThermalLutStride, m_bytes.data());
        }

        // Test-only corruption for the source invalid-state failure path.
        void writeRow(const u32 row, const float3 value) {
            PPR_TEST_ASSERT(row < lighting::kThermalLutRows);
            const std::array<float, 3u> channels{value.x, value.y, value.z};
            for (u32 channel = 0u; channel < channels.size(); ++channel) {
                const u32 bits = std::bit_cast<u32>(channels[channel]);
                std::memcpy(
                    m_bytes.data() + row * lighting::kThermalLutStride + channel * sizeof(u32), &bits, sizeof(bits));
            }
        }

        [[nodiscard]] double value(const u32 row, const u32 channel) const noexcept {
            u32 bits{};
            std::memcpy(
                &bits, m_bytes.data() + row * lighting::kThermalLutStride + channel * sizeof(u32), sizeof(bits));
            return static_cast<double>(std::bit_cast<float>(bits));
        }

        [[nodiscard]] float3 sample(const double kelvin) const noexcept {
            if (not (kelvin > lighting::kThermalLutMinKelvin)) {
                return float3{zero_v};
            }

            const double q = (lighting::kThermalLutRows - 1u) *
                             std::log(kelvin / lighting::kThermalLutMinKelvin) /
                             std::log(lighting::kThermalLutMaxKelvin / lighting::kThermalLutMinKelvin);
            const u32 lower = (std::min) (static_cast<u32>(std::floor(q)), lighting::kThermalLutRows - 1u);
            const u32 upper = (std::min) (lower + 1u, lighting::kThermalLutRows - 1u);
            const double weight = q - static_cast<double>(lower);

            const auto interpolate = [&](const u32 channel) {
                return value(lower, channel) + (value(upper, channel) - value(lower, channel)) * weight;
            };

            return float3{
                static_cast<float>(interpolate(0u)), static_cast<float>(interpolate(1u)),
                static_cast<float>(interpolate(2u))};
        }
    };

    // ------------------------------------------------------------------
    // known prior-CH field
    // ------------------------------------------------------------------

    // ------------------------------------------------------------------
    // attempt driving
    // ------------------------------------------------------------------

    struct CascadeInputs {
        const std::array<GridTerrainVisual, kMaterialCount> &m_visuals;
        const CategoricalMap &m_map;
        const std::array<lighting::SourceMaterial, kMaterialCount> &m_sources;
        const ThermalTable &m_thermal;
        rhi::ComPtr<rhi::IBuffer> m_palette{};
        rhi::ComPtr<rhi::IBuffer> m_source_palette{};
        rhi::ComPtr<rhi::IBuffer> m_terrain{};

        void upload(Fixture &fixture) {
            m_palette = uploadPalette(fixture, m_visuals);
            m_source_palette = uploadSourcePalette(fixture, m_sources);
            m_terrain = uploadTerrain(fixture, m_map);
        }

        [[nodiscard]] lighting::WorldLightingInputs inputs() const {
            lighting::WorldLightingInputs result{};
            result.m_terrain = m_terrain;
            result.m_visible_materials = m_palette;
            result.m_source_materials = m_source_palette;
            result.m_thermal_lut = m_thermal.m_buffer;
            result.m_material_count = kMaterialCount;
            return result;
        }
    };

    // Encodes one accepted lighting attempt at an explicit accepted-frame index.
    // The seam advances exactly like a real accepted submission.
    void runFrame(
        Fixture &fixture, WorldLightingPass &pass, const lighting::WorldLightingInputs &inputs, const u64 accepted,
        const i32 hour, const FenceCompletionValue fence,
        const float cell_size_m = WorldLightingFrame{}.m_cell_size_m) {
        pass.setAcceptedFrameForTest(accepted);

        WorldLightingFrame frame{};
        frame.m_sky_hour = hour;
        frame.m_cell_size_m = cell_size_m;
        // The transport reference values use unit feedback gain, independent
        // of the game's authored diffuse boost.
        frame.m_lighting.m_diffuse_boost = 0.0f;

        auto encoder = makeEncoder(fixture);
        PreRenderContext context{fixture.device(), *encoder, kFenceValueNone, {}};
        PPR_TEST_ASSERT(not pass.prepare(context, inputs, frame));
        PPR_TEST_ASSERT(not pass.finalize(context));
        submit(fixture, *encoder);

        pass.notifySubmitted(fence);
        PPR_TEST_ASSERT(pass.acceptedFrameForTest() == accepted + 1u);
        PPR_TEST_ASSERT(not pass.collectCompleted(fence));
    }

    // Encodes and submits one accepted attempt without asserting a clean
    // collection; the caller settles the ticket's status expectations.
    void submitAttempt(
        Fixture &fixture, WorldLightingPass &pass, const lighting::WorldLightingInputs &inputs, const u64 accepted,
        const i32 hour, const FenceCompletionValue fence) {
        pass.setAcceptedFrameForTest(accepted);

        WorldLightingFrame frame{};
        frame.m_sky_hour = hour;

        auto encoder = makeEncoder(fixture);
        PreRenderContext context{fixture.device(), *encoder, kFenceValueNone, {}};
        PPR_TEST_ASSERT(not pass.prepare(context, inputs, frame));
        PPR_TEST_ASSERT(not pass.finalize(context));
        submit(fixture, *encoder);
        pass.notifySubmitted(fence);
        PPR_TEST_ASSERT(pass.acceptedFrameForTest() == accepted + 1u);
    }

    // ------------------------------------------------------------------
    // source buffer contracts and numeric status
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (source_buffer_contracts_are_validated_before_encoding) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);

        const auto visuals = makePalette();
        const auto sources = makeSourcePalette();
        ThermalTable thermal;
        thermal.load(fixture);

        CategoricalMap map;
        CascadeInputs inputs{visuals, map, sources, thermal};
        inputs.upload(fixture);

        WorldLightingPass pass;
        PPR_TEST_ASSERT(not pass.initialize(*fixture.m_shaders, std::filesystem::current_path()));

        const auto expect_rejected = [&](const lighting::WorldLightingInputs &candidate, const std::errc expected) {
            auto encoder = makeEncoder(fixture);
            PreRenderContext context{fixture.device(), *encoder, kFenceValueNone, {}};
            WorldLightingFrame frame{};
            frame.m_sky_hour = 0;
            PPR_TEST_ASSERT(pass.prepare(context, candidate, frame) == expected);
            PPR_TEST_ASSERT(pass.acceptedFrameForTest() == 0u);
            for (u32 slot = 0u; slot < WorldLightingPass::kStatusRingSize; ++slot) {
                PPR_TEST_ASSERT(not pass.statusSlotPendingForTest(slot));
            }
        };

        // Missing publication inputs are not an empty-world substitute.
        {
            auto candidate = inputs.inputs();
            candidate.m_source_materials = nullptr;
            expect_rejected(candidate, std::errc::not_connected);
        }

        {
            auto candidate = inputs.inputs();
            candidate.m_thermal_lut = nullptr;
            expect_rejected(candidate, std::errc::not_connected);
        }

        // The derived source palette is eight-byte records covering every
        // material index the source dispatch reads.
        {
            const std::array<u32, kMaterialCount> words{};
            auto candidate = inputs.inputs();
            candidate.m_source_materials = makeShaderBuffer(fixture.device(), sizeof(words), sizeof(u32), words.data());
            expect_rejected(candidate, std::errc::invalid_argument);
        }

        {
            std::array<lighting::SourceMaterial, kMaterialCount - 1u> short_palette{};
            auto candidate = inputs.inputs();
            candidate.m_source_materials = makeShaderBuffer(
                fixture.device(), sizeof(short_palette), sizeof(lighting::SourceMaterial), short_palette.data());
            expect_rejected(candidate, std::errc::invalid_argument);
        }

        // The thermal table is exactly 32,768 bytes with a 16-byte row stride.
        {
            const std::vector<u8> short_table(lighting::kThermalLutBytes - 16u, 0u);
            auto candidate = inputs.inputs();
            candidate.m_thermal_lut = makeShaderBuffer(
                fixture.device(), short_table.size(), lighting::kThermalLutStride, short_table.data());
            expect_rejected(candidate, std::errc::invalid_argument);
        }

        {
            const std::vector<u8> wrong_stride(lighting::kThermalLutBytes, 0u);
            auto candidate = inputs.inputs();
            candidate.m_thermal_lut = makeShaderBuffer(fixture.device(), wrong_stride.size(), 12u, wrong_stride.data());
            expect_rejected(candidate, std::errc::invalid_argument);
        }

        // The complete publication set is accepted and armed.
        {
            auto encoder = makeEncoder(fixture);
            PreRenderContext context{fixture.device(), *encoder, kFenceValueNone, {}};
            WorldLightingFrame frame{};
            frame.m_sky_hour = 0;
            PPR_TEST_ASSERT(not pass.prepare(context, inputs.inputs(), frame));
            pass.discardUnsubmitted();
        }

        _.log(std::format("WORLD_LIGHTING_CASCADE source_contracts rejected_before_encoding=true"));
        PPR_TEST_ASSERT(not pass.shutdown());
    };

    PPR_UNIT_TEST (source_and_transport_numeric_status_are_reported_and_settled) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);

        const auto visuals = makePalette();
        auto sources = makeSourcePalette();
        // Both terms are finite, but their sum exceeds RGB9E5 range.
        sources[kEmissive] = *lighting::makeSourceMaterial(
            rgb(60'000.0f, 0.0f, 0.0f), 1.0, rgb(1.0f, 1.0f, 1.0f), rgb(1.0f, 1.0f, 1.0f), 0.0);

        ThermalTable thermal;
        thermal.load(fixture);

        ThermalTable hot_thermal = thermal;
        const u32 hot_row = ThermalTable::rowFor(4'000.0);
        for (u32 row = hot_row - 2u; row <= hot_row + 2u; ++row) {
            hot_thermal.writeRow(row, rgb(10'000.0f, 0.0f, 0.0f));
        }
        hot_thermal.upload(fixture);

        CategoricalMap map;
        map.occupy(400u, 300u, kEmissive, 4'000.0);
        CascadeInputs inputs{visuals, map, sources, hot_thermal};
        inputs.upload(fixture);

        WorldLightingPass pass;
        PPR_TEST_ASSERT(not pass.initialize(*fixture.m_shaders, std::filesystem::current_path()));

        const u32 failing_cell = cellIndex(400u, 300u);

        // Real GPU range failure from the source stage (record 4) with the
        // containing zero word written for the failing cell.
        submitAttempt(fixture, pass, inputs.inputs(), 0u, -1, 1u);
        {
            const auto words = pass.pendingStatusWordsForTest();
            PPR_TEST_ASSERT(words.size() == kNumericStatusRecords * kNumericStatusWords);
            PPR_TEST_ASSERT(words[kNumericStageSource * kNumericStatusWords + 0u] == kNoNumericIndex);
            PPR_TEST_ASSERT(words[kNumericStageSource * kNumericStatusWords + 1u] == failing_cell);
            for (u32 word = 2u; word < kNumericStatusWords; ++word) {
                PPR_TEST_ASSERT(words[kNumericStageSource * kNumericStatusWords + word] == 0u);
            }
        }

        PPR_TEST_ASSERT(pass.collectCompleted(1u) == std::errc::result_out_of_range);
        const auto contained = readWords(
            fixture, pass.acceptedMediumForTest(), static_cast<u64>(failing_cell) * 4u * sizeof(u32) + sizeof(u32),
            sizeof(u32));
        PPR_TEST_ASSERT(contained[0u] == 0u);

        // Real GPU invalid-state failure: a NaN thermal LUT row feeding a hot
        // opaque cell produces a nonfinite source value.
        ThermalTable nan_thermal;
        nan_thermal.load(fixture);
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const u32 nan_row = ThermalTable::rowFor(4'000.0);
        for (u32 row = nan_row - 2u; row <= nan_row + 2u; ++row) {
            nan_thermal.writeRow(row, rgb(nan, nan, nan));
        }

        nan_thermal.upload(fixture);

        CategoricalMap hot_map;
        hot_map.occupy(200u, 100u, kHot, 4'000.0);
        CascadeInputs hot_inputs{visuals, hot_map, sources, nan_thermal};
        hot_inputs.upload(fixture);

        submitAttempt(fixture, pass, hot_inputs.inputs(), 4u, -1, 2u);
        {
            const auto words = pass.pendingStatusWordsForTest();
            PPR_TEST_ASSERT(words[kNumericStageSource * kNumericStatusWords + 0u] == cellIndex(200u, 100u));
            PPR_TEST_ASSERT(words[kNumericStageSource * kNumericStatusWords + 1u] == kNoNumericIndex);
        }

        PPR_TEST_ASSERT(pass.collectCompleted(2u) == std::errc::state_not_recoverable);

        // The terminal and lower-cascade records map to their own stages through
        // the real readback inspection path. The GPU work here is clean; the
        // minima are injected after completion exactly as Task 7's ticket test
        // does for the projection records.
        CategoricalMap clean_map;
        CascadeInputs clean_inputs{visuals, clean_map, sources, thermal};
        clean_inputs.upload(fixture);

        submitAttempt(fixture, pass, clean_inputs.inputs(), 5u, -1, 3u);
        pass.pendingStatusWordsForTest()[kNumericStageTerminal * kNumericStatusWords + 1u] = 9u;
        PPR_TEST_ASSERT(pass.collectCompleted(3u) == std::errc::result_out_of_range);

        submitAttempt(fixture, pass, clean_inputs.inputs(), 6u, -1, 4u);
        pass.pendingStatusWordsForTest()[kNumericStageCascade * kNumericStatusWords + 0u] = 5u;
        PPR_TEST_ASSERT(pass.collectCompleted(4u) == std::errc::state_not_recoverable);

        // Teardown inspects an uninspected pending ticket instead of reporting a
        // successful shutdown.
        submitAttempt(fixture, pass, clean_inputs.inputs(), 7u, -1, 5u);
        pass.pendingStatusWordsForTest()[kNumericStageTerminal * kNumericStatusWords + 0u] = 3u;
        PPR_TEST_ASSERT(pass.shutdown() == std::errc::state_not_recoverable);

        _.log(
            std::format(
                "WORLD_LIGHTING_CASCADE numeric_status source_range=index source_invalid=index "
                "terminal/cascade=readback_injection teardown=reported"));
    };

    // ------------------------------------------------------------------
    // cached source
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (source_reports_emission_without_cold_start_feedback) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);

        const auto visuals = makePalette();
        const auto sources = makeSourcePalette();
        ThermalTable thermal;
        thermal.load(fixture);

        CategoricalMap map;
        map.occupy(100u, 100u, kEmissive);
        map.occupy(200u, 100u, kDiffuse);
        CascadeInputs inputs{visuals, map, sources, thermal};
        inputs.upload(fixture);

        WorldLightingPass pass;
        PPR_TEST_ASSERT(not pass.initialize(*fixture.m_shaders, std::filesystem::current_path()));
        runFrame(fixture, pass, inputs.inputs(), 0u, 0, 1u);

        // Cold start: the prior CH field is zero, so the diffuse term is exactly
        // zero and the source is the authored emission. The diffuse-only cell at
        // 300 K is exactly zero because its thermal emission lies below the
        // RGB9E5 minimum positive value, not because 300 K is out of range.
        PPR_TEST_ASSERT(readSourceWord(fixture, pass, 100u, 100u) == sources[kEmissive].m_emission);
        PPR_TEST_ASSERT(readSourceWord(fixture, pass, 200u, 100u) == 0u);
        PPR_TEST_ASSERT(readSourceWord(fixture, pass, 0u, 0u) == 0u);

        _.log(std::format("WORLD_LIGHTING_CASCADE source_cold_start emission_only=true feedback_zero=true"));
        PPR_TEST_ASSERT(not pass.shutdown());
    };

    PPR_UNIT_TEST (source_hot_opaque_cell_reports_thermal_emission) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);

        const auto visuals = makePalette();
        const auto sources = makeSourcePalette();
        ThermalTable thermal;
        thermal.load(fixture);

        CategoricalMap map;
        map.fill(kHot, 4'000.0);
        CascadeInputs inputs{visuals, map, sources, thermal};
        inputs.upload(fixture);

        WorldLightingPass pass;
        PPR_TEST_ASSERT(not pass.initialize(*fixture.m_shaders, std::filesystem::current_path()));
        runFrame(fixture, pass, inputs.inputs(), 0u, 0, 1u);

        const float3 expected = thermal.sample(4'000.0);
        const float3 actual = lighting::unpackRGB9E5(readSourceWord(fixture, pass, 512u, 512u));
        PPR_TEST_ASSERT(closeRGB9E5(actual, expected));
        PPR_TEST_ASSERT(expected.y > 0.0f);

        _.log(
            std::format(
                "WORLD_LIGHTING_CASCADE source_thermal kelvin=4000 sampled=({}, {}, {})", expected.x, expected.y,
                expected.z));
        PPR_TEST_ASSERT(not pass.shutdown());
    };

    // ------------------------------------------------------------------
    // HRC timestamp instrumentation gate
    // ------------------------------------------------------------------

    // One accepted attempt must publish a positive pass total whose stage
    // groups sum to it. The 250-frame histogram was measurement evidence and
    // has been retired with the scalar accumulator.
    PPR_UNIT_TEST (scalar_pilot_timing_consistency) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);

        const auto visuals = makePalette();
        const auto sources = makeSourcePalette();
        ThermalTable thermal;
        thermal.load(fixture);

        CategoricalMap map;
        map.occupy(512u, 512u, kEmissive);
        map.occupy(256u, 512u, kDiffuse);
        CascadeInputs inputs{visuals, map, sources, thermal};
        inputs.upload(fixture);

        WorldLightingPass pass;
        PPR_DEFER {
            PPR_TEST_ASSERT(not pass.shutdown());
        };
        PPR_TEST_ASSERT(not pass.initialize(*fixture.m_shaders, std::filesystem::current_path()));

        pass.setAcceptedFrameForTest(0u);
        WorldLightingFrame lighting{};
        lighting.m_sky_hour = -1;

        for (const FenceCompletionValue fence: {1u, 2u}) {
            auto encoder = makeEncoder(fixture);
            PreRenderContext context{fixture.device(), *encoder, kFenceValueNone, {}};
            PPR_TEST_ASSERT(not pass.prepare(context, inputs.inputs(), lighting));
            PPR_TEST_ASSERT(not pass.finalize(context));
            submit(fixture, *encoder);
            pass.notifySubmitted(fence);
        }

        std::array<std::optional<WorldLightingPass::HrcGpuTiming>, 2u> timing_by_fence{};
        u32 observed{};
        const auto observe = [&](const WorldLightingPass::HrcGpuTiming &timing) noexcept {
            ++observed;
            if (timing.m_submission >= 1u and timing.m_submission <= timing_by_fence.size()) {
                timing_by_fence[timing.m_submission - 1u] = timing;
            }
        };

        const WorldLightingPass::HrcTimingObserver observer{observe};
        PPR_TEST_ASSERT(not pass.collectCompleted(2u, observer));
        PPR_TEST_ASSERT(not pass.collectCompleted(2u, observer));

        PPR_TEST_ASSERT(pass.acceptedFrameForTest() == 2u);
        PPR_TEST_ASSERT(observed == 2u);
        PPR_TEST_ASSERT(timing_by_fence[0u] and timing_by_fence[1u]);
        PPR_TEST_ASSERT(not timing_by_fence[1u]->m_full_solve);
        const auto latest = pass.lastHrcGpuTiming();
        PPR_TEST_ASSERT(latest and latest->m_submission == 2u);

        const auto &timing = timing_by_fence[0u];
        PPR_TEST_ASSERT(timing->m_submission == 1u);
        PPR_TEST_ASSERT(timing->m_full_solve);
        PPR_TEST_ASSERT(timing->m_milliseconds > 0.0f);

        const float grouped = std::ranges::fold_left(timing->m_stages, 0.0f, std::plus{});
        PPR_TEST_ASSERT(std::abs(grouped - timing->m_milliseconds) <= 1.0e-3f * timing->m_milliseconds + 1.0e-3f);

        const float projection = timing->m_pairs[WorldLightingPass::kHrcTimingProjection];
        const float exposure = timing->m_pairs[WorldLightingPass::kHrcTimingExposure];
        const float total = timing->m_pairs[WorldLightingPass::kHrcTimingTotal];
        PPR_TEST_ASSERT(projection > 0.0f and exposure > 0.0f);
        PPR_TEST_ASSERT(total + 1.0e-3f >= timing->m_milliseconds + projection + exposure);
    };

    PPR_UNIT_TEST (hrc_draw_quadrant_cost_matches_fixed_inputs) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);

        const auto visuals = makePalette();
        const auto sources = makeSourcePalette();
        ThermalTable thermal;
        thermal.load(fixture);

        CategoricalMap map;
        map.occupy(512u, 512u, kEmissive);
        map.occupy(256u, 512u, kDiffuse);
        CascadeInputs inputs{visuals, map, sources, thermal};
        inputs.upload(fixture);
        const auto fixed_inputs = inputs.inputs();

        WorldLightingPass pass;
        PPR_DEFER {
            PPR_TEST_ASSERT(not pass.shutdown());
        };
        PPR_TEST_ASSERT(not pass.initialize(*fixture.m_shaders, std::filesystem::current_path()));

        constexpr u64 accepted_frame = 0u;
        const WorldLightingFrame lighting{.m_sky_hour = -1};
        {
            auto abandoned = makeEncoder(fixture);
            PreRenderContext context{fixture.device(), *abandoned, kFenceValueNone, {}};
            PPR_TEST_ASSERT(not pass.prepare(context, fixed_inputs, lighting));
            pass.discardUnsubmitted();
            PPR_TEST_ASSERT(pass.acceptedFrameForTest() == accepted_frame);
            PPR_TEST_ASSERT(not pass.lastHrcGpuTiming());
        }

        const auto solve = [&](const FenceCompletionValue submission) {
            // Reset the accepted-frame seam so every solve has identical authored inputs.
            pass.setAcceptedFrameForTest(accepted_frame);

            auto encoder = makeEncoder(fixture);
            PreRenderContext context{fixture.device(), *encoder, kFenceValueNone, {}};
            PPR_TEST_ASSERT(not pass.prepare(context, fixed_inputs, lighting));
            PPR_TEST_ASSERT(not pass.finalize(context));
            submit(fixture, *encoder);

            pass.notifySubmitted(submission);
            PPR_TEST_ASSERT(not pass.collectCompleted(submission));
            PPR_TEST_ASSERT(pass.acceptedFrameForTest() == accepted_frame + 1u);
        };

        // notifySubmitted consumes the cold full seed without advancing quadrant 0.
        // Each non-cold solve advances afterwards, so the four warm solves use 0,1,2,3.
        solve(1u);
        const auto cold_timing = pass.lastHrcGpuTiming();
        PPR_TEST_ASSERT(cold_timing and cold_timing->m_full_solve and cold_timing->m_submission == 1u);

        // Pair order: source, trace L0/L1, upsweep L2..L9, sky, down L8..L0, draw, bridge.
        // Thus draw is pair 21; encodeScalar_ brackets its draw dispatch with this pair.
        constexpr u32 draw_pair = WorldLightingPass::kHrcTimingDraw;
        static_assert(draw_pair == 21u);

        std::array<float, 4u> draw_milliseconds{};
        for (u32 quadrant = 0u; quadrant < draw_milliseconds.size(); ++quadrant) {
            const FenceCompletionValue submission = quadrant + 2u;
            solve(submission);

            const auto timing = pass.lastHrcGpuTiming();
            PPR_TEST_ASSERT(timing.has_value() and "HRC timestamp queries must resolve for every warm quadrant");
            PPR_TEST_ASSERT(timing->m_submission == submission and not timing->m_full_solve);

            const float draw = timing->m_pairs[draw_pair];
            PPR_TEST_ASSERT(std::isfinite(draw) and draw > 0.0f);
            draw_milliseconds[quadrant] = draw;

            _.log(
                std::format(
                    "WORLD_LIGHTING_HRC_QUADRANT quadrant={} submission={} total_ms={} draw_pair_ms={} "
                    "source_ms={} trace_ms={} upsweep_ms={} sky_ms={} down_ms={} draw_ms={} bridge_ms={}",
                    quadrant, timing->m_submission, timing->m_milliseconds, draw, timing->m_stages[0u],
                    timing->m_stages[1u], timing->m_stages[2u], timing->m_stages[3u], timing->m_stages[4u],
                    timing->m_stages[5u], timing->m_stages[6u]));
        }

        // For each two-sample group the median is the midpoint. Report locality, not a hardware-specific bound.
        const double median_q0_q2 = 0.5 * (static_cast<double>(draw_milliseconds[0u]) +
                                              static_cast<double>(draw_milliseconds[2u]));
        const double median_q1_q3 = 0.5 * (static_cast<double>(draw_milliseconds[1u]) +
                                              static_cast<double>(draw_milliseconds[3u]));
        _.log(
            std::format(
                "WORLD_LIGHTING_HRC_QUADRANT median_q0_q2_draw_ms={} median_q1_q3_draw_ms={} "
                "q0_q2_over_q1_q3_ratio={}",
                median_q0_q2, median_q1_q3, median_q0_q2 / median_q1_q3));
    };

    PPR_UNIT_TEST (intrinsic_source_is_independent_of_the_accepted_field) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);

        const auto visuals = makePalette();
        const auto sources = makeSourcePalette();
        ThermalTable thermal;
        thermal.load(fixture);

        CategoricalMap map;
        map.fillRect(506u, 506u, 519u, 519u, kMetal);
        map.fillRect(512u, 512u, 515u, 515u, 0u);
        map.occupy(516u, 513u, kDiffuse, 200.0);

        CascadeInputs inputs{visuals, map, sources, thermal};
        inputs.upload(fixture);

        WorldLightingPass pass;
        PPR_TEST_ASSERT(not pass.initialize(*fixture.m_shaders, std::filesystem::current_path()));
        runFrame(fixture, pass, inputs.inputs(), 0u, 0, 1u);

        const auto prior = readDisplayDc(fixture, pass).texel(257u, 256u);
        // Display C0 keeps its direct channels; alpha is positive zero now that
        // no reader consumes a luminance channel.
        PPR_TEST_ASSERT(prior.m_channels[3] == 0u);
        PPR_TEST_ASSERT(prior.m_channels[0] != 0u or prior.m_channels[1] != 0u or prior.m_channels[2] != 0u);

        const u32 cold = readSourceWord(fixture, pass, 516u, 513u);
        PPR_TEST_ASSERT(cold == sources[kDiffuse].m_emission);

        runFrame(fixture, pass, inputs.inputs(), 1u, 0, 2u);
        PPR_TEST_ASSERT(readSourceWord(fixture, pass, 516u, 513u) == cold);
        PPR_TEST_ASSERT(not pass.shutdown());
    };

    // ------------------------------------------------------------------
    // diffuse wall bounce and transmissive scatter
    // ------------------------------------------------------------------

    // The shader's HrcMediumRecord, mirrored for readback. The 16-byte stride is
    // the only layout contract the host reads.
    struct MediumRecord {
        u32 m_sigma{};
        u32 m_source{};
        u32 m_scatter{};
        u32 m_flags{};
    };

    static_assert(sizeof(MediumRecord) == 16u);

    // Mean radiance of a published fine-CH probe. The bridge stores
    // C0 = mean / (1 / sqrt(2 pi)), so the DC radiance is the stored coefficient
    // times 1 / sqrt(2 pi), the same factor hrcPriorDC applies.
    [[nodiscard]] float3 fineCHDC(Fixture &fixture, WorldLightingPass &pass, const u32 probe_x, const u32 probe_y) {
        const auto dc = readDisplayDc(fixture, pass).texel(probe_x, probe_y);
        return lighting::unpackDisplayCH(dc, {}).m_coefficients[0] * 0.39894228f;
    }

    [[nodiscard]] u32 mediumScatter(Fixture &fixture, WorldLightingPass &pass, const u32 cell_x, const u32 cell_y) {
        const u64 offset = static_cast<u64>(cellIndex(cell_x, cell_y)) * sizeof(MediumRecord);
        const auto words = readWords(fixture, pass.acceptedMediumForTest(), offset, sizeof(MediumRecord));
        return words[2u];
    }

    [[nodiscard]] lighting::SourceMaterial wallSource(const float3 tint) {
        const auto record = lighting::makeSourceMaterial(rgb(0.0f, 0.0f, 0.0f), 0.0, tint, rgb(1.0f, 1.0f, 1.0f), 0.0f);
        PPR_TEST_ASSERT(record.has_value());
        return *record;
    }

    PPR_UNIT_TEST (authored_depth_and_packed_sink_classification) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);

        auto visuals = makePalette();
        auto sources = makeSourcePalette();
        constexpr u32 kTwelve = kDiffuse;
        constexpr u32 kTwentyFour = kMetal;
        constexpr u32 kMalformed = kHot;
        const std::array rows{
            std::pair{kTwelve, 12.0f}, std::pair{kTwentyFour, 24.0f},
            std::pair{kMalformed, std::numeric_limits<float>::quiet_NaN()}};
        for (const auto &[material, sigma]: rows) {
            visuals[material].m_transport_model = kGridTransportAbsorbingV1;
            std::ranges::fill(visuals[material].m_sigma_per_m, sigma);
            sources[material] = wallSource(rgb(1.0f, 1.0f, 1.0f));
        }

        CategoricalMap map;
        map.fillRect(506u, 507u, 506u, 520u, kEmissive);
        map.occupy(507u, 510u, kTwelve);
        map.fillRect(507u, 512u, 507u, 519u, kTwentyFour);
        map.occupy(507u, 520u, kMalformed);

        ThermalTable thermal;
        thermal.load(fixture);
        CascadeInputs inputs{visuals, map, sources, thermal};
        inputs.upload(fixture);

        WorldLightingPass pass;
        PPR_DEFER {
            PPR_TEST_ASSERT(not pass.shutdown());
        };
        PPR_TEST_ASSERT(not pass.initialize(*fixture.m_shaders, std::filesystem::current_path()));
        const auto read_medium = [&](const u32 y) {
            const u64 offset = static_cast<u64>(cellIndex(507u, y)) * sizeof(MediumRecord);
            const auto words = readWords(fixture, pass.acceptedMediumForTest(), offset, sizeof(MediumRecord));
            return MediumRecord{words[0u], words[1u], words[2u], words[3u]};
        };

        constexpr float kThirdMetre = 1.0f / 3.0f;
        constexpr float kSinkDepth = 8.0f;
        runFrame(fixture, pass, inputs.inputs(), 0u, -1, 1u, kThirdMetre);
        runFrame(fixture, pass, inputs.inputs(), 1u, -1, 2u, kThirdMetre);
        const auto shallow = read_medium(510u);
        PPR_TEST_ASSERT(lighting::unpackRGB9E5(shallow.m_sigma).x < kSinkDepth and shallow.m_scatter != 0u);

        // Grid and HRC agree on the authored depth of 24/m * 1/3 m = 8.
        // Grid classifies that depth as a sink. HRC classifies after spatial
        // jitter and RGB9E5 packing, so the authored agreement is not bit equality.
        u32 dense = 0u;
        for (u32 y = 512u; y <= 519u; ++y) {
            const auto medium = read_medium(y);
            const float depth = lighting::unpackRGB9E5(medium.m_sigma).x;
            const bool sink = depth >= kSinkDepth;
            PPR_TEST_ASSERT(depth >= 6.5f and depth <= 9.5f and medium.m_flags == 0u);
            PPR_TEST_ASSERT((medium.m_scatter == 0u) == sink);
            dense += static_cast<u32>(sink);
        }

        PPR_TEST_ASSERT(dense != 0u and dense != 8u);
        const auto malformed = read_medium(520u);
        PPR_TEST_ASSERT(malformed.m_flags == 1u and malformed.m_sigma == 0u and malformed.m_scatter == 0u);

        runFrame(fixture, pass, inputs.inputs(), 2u, -1, 3u, 1.0f);
        const auto deep = read_medium(510u);
        PPR_TEST_ASSERT(lighting::unpackRGB9E5(deep.m_sigma).x >= kSinkDepth and deep.m_scatter == 0u);
        std::println(
            "HRC sink depth: 12/m at 1/3 m={} at 1 m={}; 24/m dense={}/8; malformed flags={}",
            lighting::unpackRGB9E5(shallow.m_sigma).x, lighting::unpackRGB9E5(deep.m_sigma).x, dense,
            malformed.m_flags);
    };

    struct BounceRoom {
        float m_lit_half{};
        float3 m_exterior{0.0f, 0.0f, 0.0f};
        u32 m_baffle_scatter{};
        u32 m_outer_wall_scatter{};
        u32 m_medium_scatter{};
        std::vector<float3> m_right_history{};
    };

    // The optional floor-to-ceiling baffle splits the sealed room into two
    // cavities. With the baffle, the right half measures leakage; without it,
    // changing only wall albedo measures the return from the same emitter.
    [[nodiscard]] BounceRoom runBounceRoom(
        Fixture &fixture, UnitTest::IRun &_, const lighting::SourceMaterial wall_material, const bool baffled,
        const u32 frames) {
        auto visuals = makePalette();
        auto &medium = visuals[kDiffuse];
        medium.m_transport_model = 0x103u;
        for (auto &channel: medium.m_sigma_per_m) {
            channel = 0.75f;
        }

        auto sources = makeSourcePalette();
        sources[kOpaque] = wall_material;
        ThermalTable thermal;
        thermal.load(fixture);

        CategoricalMap map;
        map.fillRect(496u, 496u, 543u, 543u, kOpaque);
        map.fillRect(500u, 500u, 539u, 539u, 0u);
        if (baffled) {
            map.fillRect(520u, 500u, 520u, 539u, kOpaque);
        }
        map.fillRect(501u, 505u, 501u, 534u, kEmissive);
        map.occupy(504u, 520u, kDiffuse);

        CascadeInputs inputs{visuals, map, sources, thermal};
        inputs.upload(fixture);

        WorldLightingPass pass;
        PPR_TEST_ASSERT(not pass.initialize(*fixture.m_shaders, std::filesystem::current_path()));
        BounceRoom room{};
        for (u32 frame = 0u; frame < frames; ++frame) {
            runFrame(fixture, pass, inputs.inputs(), frame, -1, frame + 1u);
            room.m_right_history.push_back(fineCHDC(fixture, pass, 530u / 2u, 520u / 2u));
        }

        room.m_lit_half = fineCHDC(fixture, pass, 510u / 2u, 520u / 2u).x;
        room.m_exterior = fineCHDC(fixture, pass, 494u / 2u, 520u / 2u);
        room.m_baffle_scatter = mediumScatter(fixture, pass, 520u, 520u);
        room.m_outer_wall_scatter = mediumScatter(fixture, pass, 496u, 520u);
        room.m_medium_scatter = mediumScatter(fixture, pass, 504u, 520u);
        PPR_TEST_ASSERT(not pass.shutdown());

        std::string history;
        for (const auto &value: room.m_right_history) {
            history += std::format("{} ", value.x);
        }

        _.log(
            std::format(
                "WORLD_LIGHTING_BOUNCE baffled={} lit={} right_history=[{}] baffle_scatter={:#x} "
                "outer_wall_scatter={:#x} medium_scatter={:#x}",
                baffled, room.m_lit_half, history, room.m_baffle_scatter, room.m_outer_wall_scatter,
                room.m_medium_scatter));
        return room;
    }

    PPR_UNIT_TEST (wall_albedo_returns_light_into_a_sealed_room) {
        constexpr u32 kFrames = 8u;
        const auto measure = [&](const float albedo, const bool baffled) {
            Fixture fixture;
            PPR_DEFER {
                fixture.shutdown();
            };
            fixture.initialize(_);
            return runBounceRoom(fixture, _, wallSource(rgb(albedo, albedo, albedo)), baffled, kFrames);
        };

        const auto white = measure(1.0f, true);
        const auto black = measure(0.0f, true);
        const auto open_white = measure(1.0f, false);
        const auto open_black = measure(0.0f, false);

        PPR_TEST_ASSERT(white.m_lit_half > 0.0f);
        PPR_TEST_ASSERT(open_black.m_right_history.back().x > 0.0f);
        const float sealed_ratio = white.m_right_history.back().x / white.m_lit_half;
        const float open_ratio = open_white.m_right_history.back().x / open_black.m_right_history.back().x;
        std::println(
            "WORLD_LIGHTING_BOUNCE_RATIOS occluded/lit={:.6f} open_white/black={:.6f}", sealed_ratio, open_ratio);

        const auto peak_channel = [](const float3 value) {
            return std::max({std::abs(value.x), std::abs(value.y), std::abs(value.z)});
        };

        const float cold = peak_channel(white.m_right_history.front());
        const float black_peak = peak_channel(*std::ranges::max_element(black.m_right_history, {}, peak_channel));
        const float exterior = peak_channel(white.m_exterior);
        const auto media = lighting::unpackRGB9E5(white.m_medium_scatter);
        std::println(
            "WORLD_LIGHTING_BOUNCE_CONTROLS cold={} black_peak={} dense_scatter={:#x} medium_scatter=({},{},{}) "
            "outer_wall_scatter={:#x} exterior={}",
            cold, black_peak, white.m_baffle_scatter, media.x, media.y, media.z, white.m_outer_wall_scatter, exterior);

        // Without feedback or a line of sight to the emitter the occluded half
        // is exactly blank, at cold start and throughout the black-wall run.
        PPR_TEST_ASSERT(cold == 0.0f);
        PPR_TEST_ASSERT(std::ranges::all_of(black.m_right_history, [&](const float3 value) {
            return peak_channel(value) == 0.0f;
        }));
        PPR_TEST_ASSERT(black.m_baffle_scatter == 0u);

        // The open cavity measures wall bounce. The fully spanning baffle
        // has no indirect path. Probe straddling is a plausible cause of the
        // residual; display filtering does not feed back into that transport.
        PPR_TEST_ASSERT(open_ratio >= 2.0f);
        PPR_TEST_ASSERT(sealed_ratio <= 0.02f);

        // Dense walls gather per face, while the lit medium publishes scatter.
        PPR_TEST_ASSERT(white.m_baffle_scatter == 0u);
        PPR_TEST_ASSERT(peak_channel(media) > 0.0f);

        // The exterior face sees only black sky.
        PPR_TEST_ASSERT(white.m_outer_wall_scatter == 0u);
        PPR_TEST_ASSERT(exterior == 0.0f);
    };

    // Shipped Lighting Lab Cornell layout, with black sky to distinguish the
    // lit inside faces from the outside faces of the same solid shell.
    PPR_UNIT_TEST (solid_surfaces_publish_their_incident_field) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);

        const auto visuals = makePalette();
        auto sources = makeSourcePalette();
        sources[kOpaque] = wallSource(rgb(0.57f, 0.57f, 0.57f));
        sources[kDiffuse] = wallSource(rgb(0.57f, 0.57f, 0.57f));
        const auto emitter = lighting::makeSourceMaterial(
            rgb(1.0f, 0.7f, 0.35f), 8.0, rgb(1.0f, 1.0f, 1.0f), rgb(1.0f, 1.0f, 1.0f), 0.0f);
        PPR_TEST_ASSERT(emitter.has_value());
        sources[kEmissive] = *emitter;

        ThermalTable thermal;
        thermal.load(fixture);

        CategoricalMap map;
        map.fillRect(800u, 256u, 847u, 303u, kOpaque); // 48x48 seal shell
        map.fillRect(802u, 258u, 845u, 301u, 0u); // 44x44 vacuum interior
        map.fillRect(802u, 258u, 803u, 301u, kDiffuse);
        map.fillRect(844u, 258u, 845u, 301u, kDiffuse);
        map.fillRect(812u, 300u, 835u, 301u, kEmissive); // 24x2 ceiling emitter
        map.fillRect(815u, 258u, 820u, 263u, kOpaque);
        map.fillRect(830u, 277u, 834u, 281u, kOpaque);

        CascadeInputs inputs{visuals, map, sources, thermal};
        inputs.upload(fixture);

        WorldLightingPass pass;
        PPR_DEFER {
            PPR_TEST_ASSERT(not pass.shutdown());
        };
        PPR_TEST_ASSERT(not pass.initialize(*fixture.m_shaders, std::filesystem::current_path()));

        for (u32 frame = 0u; frame < 8u; ++frame) {
            runFrame(fixture, pass, inputs.inputs(), frame, -1, frame + 1u);
        }

        const auto source_of = [&](const u32 x, const u32 y) {
            const u64 offset = static_cast<u64>(cellIndex(x, y)) * sizeof(MediumRecord);
            const auto words = readWords(fixture, pass.acceptedMediumForTest(), offset, sizeof(MediumRecord));
            return lighting::unpackRGB9E5(words[1u]);
        };

        const auto incident_at = [&](const u32 x, const u32 y) { return fineCHDC(fixture, pass, x / 2u, y / 2u); };

        const float3 centre = incident_at(824u, 280u);
        constexpr u32 kNearBaseX = 804u;
        constexpr u32 kNearBaseY = 280u;
        const float3 near_wall = incident_at(kNearBaseX + 1u, kNearBaseY);
        const float3 red_wall = incident_at(803u, 280u);
        const float3 ceiling = incident_at(820u, 300u);
        const float3 block_core = incident_at(818u, 260u);
        const float3 outer_wall = incident_at(800u, 280u);
        const float3 exterior = incident_at(798u, 280u);
        const float3 block_air = max(incident_at(818u, 264u), max(incident_at(812u, 260u), incident_at(822u, 260u)));
        const float3 lamp_source = source_of(820u, 300u);
        const float3 air_source = source_of(824u, 290u);

        const auto triple = [](const float3 rgb) { return std::format("({:.6f},{:.6f},{:.6f})", rgb.x, rgb.y, rgb.z); };
        std::println(
            "LAB_CORNELL centre={} near_wall={} red_wall={} ceiling={} lamp_source={} air_source={} block_core={} "
            "block_air={} outer_wall={} exterior={}",
            triple(centre), triple(near_wall), triple(red_wall), triple(ceiling), triple(lamp_source),
            triple(air_source), triple(block_core), triple(block_air), triple(outer_wall), triple(exterior));

        const auto peak = [](const float3 value) { return std::max({value.x, value.y, value.z}); };
        const auto difference = [&](const float3 lhs, const float3 rhs) { return peak(abs(lhs - rhs)); };
        PPR_TEST_ASSERT(difference(lamp_source, rgb(8.0f, 5.6f, 2.8f)) < 0.02f);
        PPR_TEST_ASSERT(peak(air_source) == 0.0f);
        PPR_TEST_ASSERT(difference(centre, rgb(2.668f, 1.864f, 0.935f)) < 0.03f);

        PPR_TEST_ASSERT(peak(near_wall / 4.0f - red_wall) < 0.0f);
        PPR_TEST_ASSERT(peak(red_wall - near_wall * 4.0f) <= 0.0f);

        // This complete 2x2 probe is dense; none of its cells has an open
        // axial neighbour, so a boundary-only fix leaves it black.
        PPR_TEST_ASSERT(block_core.x > 0.0f);
        PPR_TEST_ASSERT(peak(block_core - block_air) <= 0.0f);

        PPR_TEST_ASSERT(peak(exterior) <= 0.001f);
        PPR_TEST_ASSERT(difference(outer_wall, exterior) <= 0.001f);
    };

    PPR_UNIT_TEST (transmissive_cavity_feedback_stays_bounded) {
        Fixture fixture;
        PPR_DEFER {
            fixture.shutdown();
        };
        fixture.initialize(_);

        auto visuals = makePalette();
        visuals[kDiffuse].m_transport_model = kGridTransportAbsorbingV1;
        std::ranges::fill(visuals[kDiffuse].m_sigma_per_m, 0.75f);
        auto sources = makeSourcePalette();
        sources[kOpaque] = wallSource(rgb(1.0f, 1.0f, 1.0f));
        PPR_TEST_ASSERT(lighting::unpackRGB9E5(sources[kDiffuse].m_diffuse).x >= 0.99f);

        CategoricalMap map;
        map.fillRect(496u, 496u, 543u, 543u, kOpaque);
        map.fillRect(500u, 500u, 539u, 539u, kDiffuse);
        map.fillRect(501u, 505u, 501u, 534u, kEmissive);

        ThermalTable thermal;
        thermal.load(fixture);
        CascadeInputs inputs{visuals, map, sources, thermal};
        inputs.upload(fixture);

        WorldLightingPass pass;
        PPR_DEFER {
            PPR_TEST_ASSERT(not pass.shutdown());
        };
        PPR_TEST_ASSERT(not pass.initialize(*fixture.m_shaders, std::filesystem::current_path()));

        constexpr u32 kFirstProbe = 250u;
        constexpr u32 kProbeCount = 20u;
        constexpr u32 kFineEdge = lighting::kFineCHEdge;
        const auto cavity_peak = [&] {
            const auto dc_readback = readDisplayDc(fixture, pass);
            constexpr u64 stride = sizeof(lighting::PackedDisplayCHAC);
            const auto words = readWords(
                fixture, pass.fineCHAcForTest(), static_cast<u64>(kFirstProbe) * kFineEdge * stride,
                kProbeCount * kFineEdge * stride);

            float peak = 0.0f;
            for (u32 y = 0u; y < kProbeCount; ++y) {
                for (u32 x = kFirstProbe; x < kFirstProbe + kProbeCount; ++x) {
                    const u32 word = (y * kFineEdge + x) * (stride / sizeof(u32));
                    lighting::PackedDisplayCHAC packed{};
                    std::memcpy(&packed, words.data() + word, sizeof(packed));
                    const auto field = lighting::unpackDisplayCH(dc_readback.texel(x, kFirstProbe + y), packed);
                    for (const auto &coefficient: field.m_coefficients) {
                        PPR_TEST_ASSERT(
                            std::isfinite(coefficient.x) and
                            std::isfinite(coefficient.y) and
                            std::isfinite(coefficient.z));
                    }

                    const auto dc = field.m_coefficients[0] * 0.39894228f;
                    peak = std::max({peak, dc.x, dc.y, dc.z});
                }
            }
            return peak;
        };

        // Cold start seeds all quadrants once. Then 16 accepted frames cover
        // four complete rotations; samples 8 and 16 have the same phase.
        runFrame(fixture, pass, inputs.inputs(), 0u, -1, 1u);
        std::array<float, 16u> peaks{};
        for (u32 index = 0u; index < peaks.size(); ++index) {
            runFrame(fixture, pass, inputs.inputs(), index + 1u, -1, index + 2u);
            peaks[index] = cavity_peak();
        }

        PPR_TEST_ASSERT(peaks[7u] > 0.0f);
        const float growth = peaks[15u] / peaks[7u];
        std::println("WORLD_LIGHTING_MEDIA_STABILITY peak8={} peak16={} growth={}", peaks[7u], peaks[15u], growth);
        constexpr float kMaxGrowth = 1.10f;
        PPR_TEST_ASSERT(growth <= kMaxGrowth);
    };

    // ------------------------------------------------------------------
    // lower-level merge, retention and stage order
    // ------------------------------------------------------------------

    // ------------------------------------------------------------------
    // reflected ABI
    // ------------------------------------------------------------------
}

namespace pP::tests {
    // ------------------------------------------------------------------
    // cached source and coarse cascade transport suite
    // ------------------------------------------------------------------

    const UnitTest &world_lighting_scalarTests() noexcept {
        static const UnitTest group = UnitTest::Named("world_lighting_scalar") / [](UnitTest::IRun &run) {
            run.recurse({
                detail::WorldLightingCascade::scalar_pilot_timing_consistency,
                detail::WorldLightingCascade::hrc_draw_quadrant_cost_matches_fixed_inputs,
            });
        };
        return group;
    }

    // Opt-in current-path source, terminal and intrinsic-source contracts: these
    // leaves were defined but never registered after the RC cascade groups were
    // removed. They stay outside the repeated-use gate.
    const UnitTest &world_lighting_scalar_extraTests() noexcept {
        static const UnitTest group = UnitTest::Named("world_lighting_scalar_extra") / [](UnitTest::IRun &run) {
            run.recurse({
                detail::WorldLightingCascade::source_buffer_contracts_are_validated_before_encoding,
                detail::WorldLightingCascade::source_and_transport_numeric_status_are_reported_and_settled,
                detail::WorldLightingCascade::source_reports_emission_without_cold_start_feedback,
                detail::WorldLightingCascade::source_hot_opaque_cell_reports_thermal_emission,
                detail::WorldLightingCascade::intrinsic_source_is_independent_of_the_accepted_field,
                detail::WorldLightingCascade::authored_depth_and_packed_sink_classification,
                detail::WorldLightingCascade::transmissive_cavity_feedback_stays_bounded,
                detail::WorldLightingCascade::wall_albedo_returns_light_into_a_sealed_room,
                detail::WorldLightingCascade::solid_surfaces_publish_their_incident_field,
            });
        };
        return group;
    }
}
