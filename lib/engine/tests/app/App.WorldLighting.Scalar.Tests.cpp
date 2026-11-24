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

    inline constexpr u32 kTerminal = lighting::kCascadeTerminalLevel;
    inline constexpr u32 kTerminalDirections = lighting::kCascadeTerminalDirections;
    inline constexpr u32 kDomainEdge = lighting::kCascadeDomainEdge;
    inline constexpr u32 kThreads = lighting::kCascadeDispatchThreads;

    static_assert(kTerminal == 5u and kTerminalDirections == 16'384u);
    static_assert(kDomainEdge == 512u and kThreads == 16u);
    static_assert(kDomainEdge / kThreads == 32u);
    static_assert(lighting::kCascadeBufferBytes == 41'943'040u);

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

    [[nodiscard]] rhi::ComPtr<rhi::IBuffer> makeStorageBuffer(
        rhi::IDevice &device, const u64 bytes, const u32 stride, const void *const initial = nullptr) {
        rhi::BufferDesc description{};
        description.size = std::max<u64>(bytes, stride);
        description.elementSize = stride;
        description.memoryType = rhi::MemoryType::DeviceLocal;
        description.usage = static_cast<rhi::BufferUsage>(
            static_cast<u32>(rhi::BufferUsage::ShaderResource) |
            static_cast<u32>(rhi::BufferUsage::UnorderedAccess) |
            static_cast<u32>(rhi::BufferUsage::CopySource));
        description.defaultState = rhi::ResourceState::UnorderedAccess;
        rhi::ComPtr<rhi::IBuffer> buffer;
        PPR_TEST_ASSERT(not make_error_code(device.createBuffer(description, initial, buffer.writeRef())));
        return buffer;
    }

    [[nodiscard]] rhi::ComPtr<rhi::ITexture> makeJumpTexture(rhi::IDevice &device, const u32 edge) {
        const std::vector<u8> initial(static_cast<std::size_t>(edge) * edge, 0u);
        const rhi::SubresourceData data{initial.data(), static_cast<u64>(edge), static_cast<u64>(edge) * edge};
        rhi::TextureDesc description{};
        description.type = rhi::TextureType::Texture2D;
        description.size = {edge, edge, 1u};
        description.arrayLength = 1u;
        description.mipCount = 1u;
        description.format = rhi::Format::R8Uint;
        description.usage = static_cast<rhi::TextureUsage>(
            static_cast<u32>(rhi::TextureUsage::ShaderResource) | static_cast<u32>(rhi::TextureUsage::UnorderedAccess));
        description.defaultState = rhi::ResourceState::ShaderResource;
        rhi::ComPtr<rhi::ITexture> texture;
        PPR_TEST_ASSERT(not make_error_code(device.createTexture(description, &data, texture.writeRef())));
        return texture;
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

        [[nodiscard]] std::vector<u8> occupancy(const std::array<GridTerrainVisual, kMaterialCount> &palette) const {
            std::vector<u8> result(kCells, 0u);
            for (u32 cell = 0u; cell < kCells; ++cell) {
                const u32 material = m_words[cell] & 0xffffu;
                const bool receive_only = material != 0u and
                                          lighting::receiveOnlyCell(
                                              palette[material].m_surface_flags, palette[material].m_emissive_strength);
                result[cell] = lighting::resolvedCellOccupied(m_words[cell], receive_only) ? 1u : 0u;
            }

            return result;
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
            fixture, pass.sourceCellsForTest(), static_cast<u64>(failing_cell) * sizeof(u32), sizeof(u32));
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

        const auto words = readWords(fixture, pass.sourceCellsForTest(), 0u, lighting::kSourceCellBytes);

        // Cold start: the prior CH field is zero, so the diffuse term is exactly
        // zero and the source is the authored emission. The diffuse-only cell at
        // 300 K is exactly zero because its thermal emission lies below the
        // RGB9E5 minimum positive value, not because 300 K is out of range.
        PPR_TEST_ASSERT(words[cellIndex(100u, 100u)] == sources[kEmissive].m_emission);
        PPR_TEST_ASSERT(words[cellIndex(200u, 100u)] == 0u);
        PPR_TEST_ASSERT(words[cellIndex(0u, 0u)] == 0u);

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

        const auto words = readWords(fixture, pass.sourceCellsForTest(), 0u, lighting::kSourceCellBytes);
        const float3 expected = thermal.sample(4'000.0);
        const float3 actual = lighting::unpackRGB9E5(words[cellIndex(512u, 512u)]);
        PPR_TEST_ASSERT(closeRGB9E5(actual, expected));
        PPR_TEST_ASSERT(expected.y > 0.0f);

        _.log(
            std::format(
                "WORLD_LIGHTING_CASCADE source_thermal kelvin=4000 sampled=({}, {}, {})", expected.x, expected.y,
                expected.z));
        PPR_TEST_ASSERT(not pass.shutdown());
    };

    PPR_UNIT_TEST (scalar_pilot_full_size_accepts_and_publishes) {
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

        const auto readScalar = [&](rhi::IBuffer *const field, const u32 x, const u32 y) {
            const auto words = readWords(fixture, field, static_cast<u64>(cellIndex(x, y)) * 12u, 12u);
            return std::array{
                std::bit_cast<float>(words[0]), std::bit_cast<float>(words[1]), std::bit_cast<float>(words[2])};
        };
        const auto submitScalar = [&](const u64 accepted, const i32 hour, const FenceCompletionValue fence) {
            pass.setAcceptedFrameForTest(accepted);
            WorldLightingFrame frame{};
            frame.m_sky_hour = hour;

            auto encoder = makeEncoder(fixture);
            PreRenderContext context{fixture.device(), *encoder, kFenceValueNone, {}};
            PPR_TEST_ASSERT(not pass.prepare(context, inputs.inputs(), frame));
            PPR_TEST_ASSERT(not pass.finalize(context));
            submit(fixture, *encoder);
            pass.notifySubmitted(fence);
            PPR_TEST_ASSERT(not pass.collectCompleted(fence));
            return pass.scalarForTest();
        };

        const auto a = submitScalar(0u, -1, 1u);
        PPR_TEST_ASSERT(a.m_field != nullptr);
        PPR_TEST_ASSERT(a.m_accepted_attempt == 1u);
        PPR_TEST_ASSERT(pass.acceptedFrameForTest() == 1u);
        PPR_TEST_ASSERT(pass.fineCHForTest() != nullptr);
        const auto bridge_record = readWords(fixture, pass.fineCHForTest(), u64(256u * 512u + 256u) * 32u, 32u);
        PPR_TEST_ASSERT(bridge_record[0] != 0u);
        PPR_TEST_ASSERT(pass.sourceCellsForTest() != nullptr);
        PPR_TEST_ASSERT(pass.cascadeIntervalsForTest() == nullptr);

        const auto sample_a = readScalar(a.m_field, 512u, 512u);
        for (const float channel: sample_a) {
            PPR_TEST_ASSERT(std::isfinite(channel) and channel >= 0.0f);
        }
        PPR_TEST_ASSERT(sample_a[0] + sample_a[1] + sample_a[2] > 0.0f);
        const auto field_a = readWords(fixture, a.m_field, 0u, WorldLightingPass::kCellCount * 12u);
        float minimum_luminance = std::numeric_limits<float>::max();
        float maximum_luminance = 0.0f;
        for (u32 y = 0u; y < WorldLightingPass::kWorldEdge; y += 64u) {
            for (u32 x = 0u; x < WorldLightingPass::kWorldEdge; x += 64u) {
                const u64 word = (u64(y) * WorldLightingPass::kWorldEdge + x) * 3u;
                const float luminance = std::bit_cast<float>(field_a[word]) +
                                        std::bit_cast<float>(field_a[word + 1u]) +
                                        std::bit_cast<float>(field_a[word + 2u]);
                minimum_luminance = (std::min) (minimum_luminance, luminance);
                maximum_luminance = (std::max) (maximum_luminance, luminance);
            }
        }
        std::println("HRC_SCALAR_REAL_FIELD min_luminance={} max_luminance={}", minimum_luminance, maximum_luminance);
        PPR_TEST_ASSERT(maximum_luminance > minimum_luminance + 1.0e-4f);
        // A corner exits the media field immediately, so the sky-hour change is
        // visible there even though the media-heavy centre is source-dominated.
        const auto corner_a = readScalar(a.m_field, 0u, 0u);

        // A prepared but unsubmitted B must not advance the accepted result.
        pass.setAcceptedFrameForTest(1u);
        WorldLightingFrame discarded{};
        discarded.m_sky_hour = 0;
        auto discard_encoder = makeEncoder(fixture);
        PreRenderContext discard_context{fixture.device(), *discard_encoder, kFenceValueNone, {}};
        PPR_TEST_ASSERT(not pass.prepare(discard_context, inputs.inputs(), discarded));
        pass.discardUnsubmitted();
        PPR_TEST_ASSERT(pass.acceptedFrameForTest() == 1u);
        const auto held_a = pass.scalarForTest();
        PPR_TEST_ASSERT(held_a.m_field == a.m_field and held_a.m_accepted_attempt == 1u);

        // A distinguishable B is published once as a coherent result.
        const auto b = submitScalar(1u, 0, 2u);
        PPR_TEST_ASSERT(b.m_field != nullptr and b.m_field != a.m_field);
        PPR_TEST_ASSERT(b.m_accepted_attempt == 2u);
        PPR_TEST_ASSERT(pass.acceptedFrameForTest() == 2u);
        const auto sample_b = readScalar(b.m_field, 512u, 512u);
        for (const float channel: sample_b) {
            PPR_TEST_ASSERT(std::isfinite(channel) and channel >= 0.0f);
        }
        const auto corner_b = readScalar(b.m_field, 0u, 0u);
        PPR_TEST_ASSERT(
            std::abs((corner_a[0] + corner_a[1] + corner_a[2]) - (corner_b[0] + corner_b[1] + corner_b[2])) > 1.0e-4f);

        // A hold serves the last accepted result and runs no new solve.
        PPR_TEST_ASSERT(pass.holdAcceptedAttempt());
        const auto held_b = pass.scalarForTest();
        PPR_TEST_ASSERT(held_b.m_field == b.m_field and held_b.m_accepted_attempt == 2u);
        pass.clearHeldAttempt();

        _.log(
            std::format(
                "HRC_SCALAR_FULL_SIZE accepted=2 field_published=true ch_absent=true sample_a=({},{},{}) "
                "sample_b=({},{},{}) corner_a=({},{},{}) corner_b=({},{},{})",
                sample_a[0], sample_a[1], sample_a[2], sample_b[0], sample_b[1], sample_b[2], corner_a[0], corner_a[1],
                corner_a[2], corner_b[0], corner_b[1], corner_b[2]));
    };

    // Captures the published representation at one probe so the offline
    // representation experiment runs on engine data rather than synthetic
    // fields: four RGB9E5 sector bins and the CH record for the same probe.
    PPR_UNIT_TEST (scalar_pilot_full_size_timing_probe) {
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

        constexpr u32 kWarmup = 10u;
        constexpr u32 kSamples = 240u;
        std::vector<double> total_samples;
        std::vector<double> prepare_samples;
        std::vector<double> submit_samples;
        std::vector<double> collect_samples;
        total_samples.reserve(kSamples);
        prepare_samples.reserve(kSamples);
        submit_samples.reserve(kSamples);
        collect_samples.reserve(kSamples);
        for (u32 frame = 0u; frame < kWarmup + kSamples; ++frame) {
            pass.setAcceptedFrameForTest(frame);
            WorldLightingFrame lighting{};
            lighting.m_sky_hour = -1;

            auto encoder = makeEncoder(fixture);
            PreRenderContext context{fixture.device(), *encoder, kFenceValueNone, {}};
            const auto start = std::chrono::steady_clock::now();
            PPR_TEST_ASSERT(not pass.prepare(context, inputs.inputs(), lighting));
            const auto prepared = std::chrono::steady_clock::now();
            PPR_TEST_ASSERT(not pass.finalize(context));
            const auto finalized = std::chrono::steady_clock::now();
            submit(fixture, *encoder);
            const auto submitted = std::chrono::steady_clock::now();
            pass.notifySubmitted(frame + 1u);
            PPR_TEST_ASSERT(not pass.collectCompleted(frame + 1u));
            const auto collected = std::chrono::steady_clock::now();
            if (frame >= kWarmup) {
                total_samples.push_back(std::chrono::duration<double, std::milli>(collected - start).count());
                prepare_samples.push_back(std::chrono::duration<double, std::milli>(prepared - start).count());
                submit_samples.push_back(std::chrono::duration<double, std::milli>(submitted - finalized).count());
                collect_samples.push_back(std::chrono::duration<double, std::milli>(collected - submitted).count());
            }
        }

        const auto summary = [](std::vector<double> &samples) {
            std::ranges::sort(samples);
            const auto percentile = [&](const double fraction) {
                const auto index = (std::min) (static_cast<std::size_t>(
                                                   std::ceil(fraction * static_cast<double>(samples.size()))) -
                                                   1u,
                    samples.size() - 1u);
                return samples[index];
            };
            const double mean = std::ranges::fold_left(samples, 0.0, std::plus{}) / static_cast<double>(samples.size());
            return std::array{mean, percentile(0.5), percentile(0.95), samples.front(), samples.back()};
        };
        const auto total = summary(total_samples);
        const auto prepare = summary(prepare_samples);
        const auto submitted = summary(submit_samples);
        const auto collected = summary(collect_samples);
        const auto sample = pass.scalarForTest();
        PPR_TEST_ASSERT(sample.m_field != nullptr and sample.m_accepted_attempt == kWarmup + kSamples);
        std::println(
            "HRC_SCALAR_TIMING samples={} warmup={} accepted={} total_mean={:.3f} total_median={:.3f} "
            "total_p95={:.3f} prepare_median={:.3f} prepare_p95={:.3f} submit_median={:.3f} "
            "submit_p95={:.3f} collect_median={:.3f} collect_p95={:.3f}",
            kSamples, kWarmup, sample.m_accepted_attempt, total[0], total[1], total[2], prepare[1], prepare[2],
            submitted[1], submitted[2], collected[1], collected[2]);

        const auto timing = pass.lastHrcGpuTiming();
        if (timing) {
            const auto &stage = timing->m_stages;
            std::println(
                "HRC_SCALAR_STAGES total={:.3f} source={:.3f} trace={:.3f} upsweep={:.3f} sky={:.3f} "
                "down={:.3f} draw={:.3f} accumulate={:.3f} filter={:.3f} bridge={:.3f}",
                timing->m_milliseconds, stage[0], stage[1], stage[2], stage[3], stage[4], stage[5], stage[6], stage[7],
                stage[8]);
            PPR_TEST_ASSERT(timing->m_milliseconds > 0.0f);
            const float grouped = std::ranges::fold_left(stage, 0.0f, std::plus{});
            PPR_TEST_ASSERT(std::abs(grouped - timing->m_milliseconds) <= 1.0e-3f * timing->m_milliseconds + 1.0e-3f);

            std::string pairs{"HRC_SCALAR_PAIRS"};
            for (const float value: timing->m_pairs) {
                pairs += std::format(" {:.3f}", value);
            }
            std::println("{}", pairs);
        }
    };

    // ------------------------------------------------------------------
    // HRC timestamp instrumentation gate
    // ------------------------------------------------------------------

    // One accepted attempt must publish a positive pass total whose stage
    // groups sum to it. The 250-frame histogram is measurement evidence and
    // lives in `scalar_pilot_full_size_timing_probe` (opt-in diagnostic entry).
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

        auto encoder = makeEncoder(fixture);
        PreRenderContext context{fixture.device(), *encoder, kFenceValueNone, {}};
        PPR_TEST_ASSERT(not pass.prepare(context, inputs.inputs(), lighting));
        PPR_TEST_ASSERT(not pass.finalize(context));
        submit(fixture, *encoder);
        pass.notifySubmitted(1u);
        PPR_TEST_ASSERT(not pass.collectCompleted(1u));

        const auto sample = pass.scalarForTest();
        PPR_TEST_ASSERT(sample.m_field != nullptr and sample.m_accepted_attempt == 1u);

        const auto timing = pass.lastHrcGpuTiming();
        PPR_TEST_ASSERT(timing.has_value() and "HRC timestamp queries must resolve for the scalar timing gate");
        PPR_TEST_ASSERT(timing->m_milliseconds > 0.0f);

        const float grouped = std::ranges::fold_left(timing->m_stages, 0.0f, std::plus{});
        PPR_TEST_ASSERT(std::abs(grouped - timing->m_milliseconds) <= 1.0e-3f * timing->m_milliseconds + 1.0e-3f);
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

        const u64 fine_offset = (256u * lighting::kFineCHEdge + 257u) * sizeof(lighting::PackedCH);
        const auto prior = readWords(fixture, pass.fineCHForTest(), fine_offset, sizeof(lighting::PackedCH));
        PPR_TEST_ASSERT(prior[0u] != 0u);

        const u64 source_offset = cellIndex(516u, 513u) * sizeof(u32);
        const auto cold = readWords(fixture, pass.sourceCellsForTest(), source_offset, sizeof(u32));
        PPR_TEST_ASSERT(cold[0u] == sources[kDiffuse].m_emission);

        runFrame(fixture, pass, inputs.inputs(), 1u, 0, 2u);
        PPR_TEST_ASSERT(readWords(fixture, pass.sourceCellsForTest(), source_offset, sizeof(u32)) == cold);
        PPR_TEST_ASSERT(not pass.shutdown());
    };

    // ------------------------------------------------------------------
    // per-cell diffuse scatter and temporal feedback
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
        const u64 offset = (static_cast<u64>(probe_y) * lighting::kFineCHEdge + probe_x) * sizeof(lighting::PackedCH);
        const auto words = readWords(fixture, pass.fineCHForTest(), offset, sizeof(lighting::PackedCH));
        lighting::PackedCH packed{};
        std::memcpy(&packed, words.data(), sizeof(packed));
        return lighting::unpackCH(packed).m_coefficients[0] * 0.39894228f;
    }

    [[nodiscard]] float3 mediumScatter(Fixture &fixture, WorldLightingPass &pass, const u32 cell_x, const u32 cell_y) {
        const u64 offset = static_cast<u64>(cellIndex(cell_x, cell_y)) * sizeof(MediumRecord);
        const auto words = readWords(fixture, pass.mediumForTest(), offset, sizeof(MediumRecord));
        return lighting::unpackRGB9E5(words[2u]);
    }

    [[nodiscard]] lighting::SourceMaterial wallSource(const float3 tint) {
        const auto record = lighting::makeSourceMaterial(rgb(0.0f, 0.0f, 0.0f), 0.0, tint, rgb(1.0f, 1.0f, 1.0f), 0.0f);
        PPR_TEST_ASSERT(record.has_value());
        return *record;
    }

    struct BounceRoom {
        float3 m_lit_half{};
        float3 m_dark_half{};
        float3 m_baffle_scatter{};
        float3 m_wall_scatter{};
        std::vector<float3> m_dark_history{};
    };

    // A sealed room under a black sky whose only emitter sits behind a
    // light-tight baffle. The far half has no line of sight to the emitter, so
    // whatever radiance reaches it is light the walls returned. Wall albedo is
    // the only difference between the two runs.
    [[nodiscard]] BounceRoom runBounceRoom(
        Fixture &fixture, UnitTest::IRun &_, const lighting::SourceMaterial wall_material, const bool baffled,
        const u32 frames) {
        const auto visuals = makePalette();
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

        CascadeInputs inputs{visuals, map, sources, thermal};
        inputs.upload(fixture);

        WorldLightingPass pass;
        PPR_TEST_ASSERT(not pass.initialize(*fixture.m_shaders, std::filesystem::current_path()));
        BounceRoom room;
        for (u32 frame = 0u; frame < frames; ++frame) {
            runFrame(fixture, pass, inputs.inputs(), frame, -1, frame + 1u);
            room.m_dark_history.push_back(fineCHDC(fixture, pass, 530u / 2u, 520u / 2u));
        }

        room.m_lit_half = fineCHDC(fixture, pass, 510u / 2u, 520u / 2u);
        room.m_dark_half = room.m_dark_history.back();
        room.m_baffle_scatter = mediumScatter(fixture, pass, 520u, 520u);
        room.m_wall_scatter = mediumScatter(fixture, pass, 496u, 520u);
        PPR_TEST_ASSERT(not pass.shutdown());

        std::string history;
        for (const float3 &value: room.m_dark_history) {
            history += std::format("{} ", value.x);
        }
        _.log(
            std::format(
                "WORLD_LIGHTING_BOUNCE lit={} dark={} baffle_scatter={} outer_wall_scatter={} history=[{}]",
                room.m_lit_half.x, room.m_dark_half.x, room.m_baffle_scatter.x, room.m_wall_scatter.x, history));
        return room;
    }

    PPR_UNIT_TEST (wall_albedo_returns_light_into_a_sealed_room) {
        BounceRoom white;
        {
            Fixture fixture;
            PPR_DEFER {
                fixture.shutdown();
            };
            fixture.initialize(_);
            white = runBounceRoom(fixture, _, wallSource(rgb(1.0f, 1.0f, 1.0f)), true, 8u);
        }

        BounceRoom black;
        {
            Fixture fixture;
            PPR_DEFER {
                fixture.shutdown();
            };
            fixture.initialize(_);
            black = runBounceRoom(fixture, _, wallSource(rgb(0.0f, 0.0f, 0.0f)), true, 8u);
        }

        BounceRoom open_white;
        {
            Fixture fixture;
            PPR_DEFER {
                fixture.shutdown();
            };
            fixture.initialize(_);
            open_white = runBounceRoom(fixture, _, wallSource(rgb(1.0f, 1.0f, 1.0f)), false, 8u);
        }

        BounceRoom open_black;
        {
            Fixture fixture;
            PPR_DEFER {
                fixture.shutdown();
            };
            fixture.initialize(_);
            open_black = runBounceRoom(fixture, _, wallSource(rgb(0.0f, 0.0f, 0.0f)), false, 8u);
        }

        // The first frame has no published field to sample, so the occluded
        // half is exactly blank. Whatever appears there later was transported by
        // a previous frame's probes, which is the temporal bounce itself.
        PPR_TEST_ASSERT(white.m_dark_history.front().x == 0.0f);
        PPR_TEST_ASSERT(white.m_dark_history.back().x > 0.0f);
        PPR_TEST_ASSERT(white.m_dark_history.back().x >= white.m_dark_history[3u].x);

        // A black wall returns nothing. Direct light cannot reach the occluded
        // half either, so any light there would be fabricated.
        PPR_TEST_ASSERT(black.m_baffle_scatter.x == 0.0f);
        PPR_TEST_ASSERT(black.m_dark_half.x == 0.0f);

        // A white baffle returns the light arriving on its lit face.
        PPR_TEST_ASSERT(white.m_baffle_scatter.x > 0.0f);
        PPR_TEST_ASSERT(white.m_dark_half.x > black.m_dark_half.x);
        // The occluded half receives a substantial share of the direct field,
        // not a numerically visible trace of it.
        PPR_TEST_ASSERT(white.m_dark_half.x > 0.04f * white.m_lit_half.x);

        // The outer wall only faces the black sky and must not invent light.
        PPR_TEST_ASSERT(white.m_wall_scatter.x == 0.0f);

        // In an open lit room the walls lift the field itself: the same emitter
        // delivers measurably more light with white walls than with black ones.
        PPR_TEST_ASSERT(open_white.m_dark_half.x > 1.1f * open_black.m_dark_half.x);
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
                detail::WorldLightingCascade::scalar_pilot_full_size_accepts_and_publishes,
                detail::WorldLightingCascade::scalar_pilot_timing_consistency,
            });
        };
        return group;
    }

    // The 250-frame histogram is measurement evidence, not a gate. It owns a
    // dedicated group so the routine scalar entry cannot select it by prefix.
    const UnitTest &world_lighting_scalar_diagnosticTests() noexcept {
        static const UnitTest group = UnitTest::Named("world_lighting_scalar_diagnostic") / [](UnitTest::IRun &run) {
            run.recurse({
                detail::WorldLightingCascade::scalar_pilot_full_size_timing_probe,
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
                detail::WorldLightingCascade::wall_albedo_returns_light_into_a_sealed_room,
            });
        };
        return group;
    }
}
