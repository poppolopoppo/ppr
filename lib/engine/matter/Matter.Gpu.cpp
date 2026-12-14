module;
#include "pP/Macros.h"
#include <slang.h>

module engine.matter;

import :gpu;
import :gpu.sparse;
import :gpu.types;
import std;
import engine.core;
import engine.shader;
import engine.rhi;
import engine.math;

namespace pP::matter {
    PPR_DEFINE_LOG_CATEGORY(MatterGpu, debug, none)

    using ::pP::make_error_code;

    // ------------------------------------------------------------------
    // storage admission and explicit resource bindings
    // ------------------------------------------------------------------

    namespace {
        constexpr u64 kErrorBytes = 6u * sizeof(u32);
        // Terrain resolution group (flag bit 8) and the "final position" field of
        // its legend. This exact verdict has an existing bounded recovery path and
        // is the only rejection the host may recover; the other fields (reversed
        // edge, malformed vertex, outward rounding, missing feature, DDA
        // exhaustion, contact budget, domain-entry proof) stay fatal.
        constexpr u32 kTerrainResolutionFlag = 256u;
        constexpr u32 kTerrainFinalPositionField = 6u;
        constexpr std::array<const char *, 2u> kEntries{"fused0", "fused1"};
        constexpr std::array<const char *, 2u> kWaveEntries{"fused0Wave", "fused1Wave"};
        // Stage 0 bootstraps and writes the first grid state; every later stage
        // gathers, constrains and scatters, and only the last of them integrates.
        // All admitted counts share those two programs, so K stays a runtime value.
        constexpr u32 kMaxIterations = kAdmittedIterations.back();

        rhi::BufferRange fullRange(rhi::IBuffer *const buffer) noexcept {
            return {.offset = 0u, .size = buffer->getDesc().size};
        }

        bool finiteMatrix(const SourceMatrix &m) noexcept {
            return std::isfinite(m.m_c0x) and
                   std::isfinite(m.m_c0y) and
                   std::isfinite(m.m_c1x) and
                   std::isfinite(m.m_c1y);
        }

        /// Derived constitutive operands must stay finite on the admitted profile
        /// domain. A profile outside it is refused before any GPU work; nothing is
        /// clamped into a usable range.
        bool validProfileDomain(const GpuParameters &profile) noexcept {
            const bool constant_damping = std::isfinite(profile.m_elasticity_ratio) and
                                          std::isfinite(profile.m_liquid_relaxation) and
                                          std::isfinite(profile.m_elastic_relaxation) and
                                          std::isfinite(profile.m_liquid_viscosity);
            const bool invertible_time = std::isfinite(profile.m_delta_time) and
                                         profile.m_delta_time > 0.0f and
                                         std::isfinite(1.0f / profile.m_delta_time);
            // sin(angle) and the sand denominator 3 - sin(angle) stay usable only
            // inside this half-open band.
            const bool friction = std::isfinite(profile.m_friction_angle) and
                                  profile.m_friction_angle >= 0.0f and
                                  profile.m_friction_angle < 90.0f;
            // exp(1 - plasticity) is the visco yield surface; it must stay a
            // positive finite bound rather than overflow or vanish.
            const float yield_surface = std::exp(1.0f - profile.m_plasticity);
            const bool plastic = std::isfinite(profile.m_plasticity) and
                                 std::isfinite(yield_surface) and
                                 yield_surface > 0.0f;

            return profile.m_fixed_point_multiplier >= 1u and
                   invertible_time and
                   constant_damping and
                   friction and
                   plastic;
        }

        bool validParticle(const GpuParticle &p, const GpuParameters &profile) noexcept {
            const bool supported = p.m_material == 0.0f or
                                   p.m_material == 1.0f or
                                   p.m_material == 2.0f or
                                   p.m_material == 3.0f or
                                   p.m_material == 4.0f or
                                   p.m_material == 5.0f;
            return supported and
                   p.m_enabled == 1.0f and
                   std::isfinite(p.m_position_x) and
                   std::isfinite(p.m_position_y) and
                   p.m_position_x >= 3.0f and
                   p.m_position_x <= static_cast<float>(profile.m_grid_width) - 4.0f and
                   p.m_position_y >= 3.0f and
                   p.m_position_y <= static_cast<float>(profile.m_grid_height) - 4.0f and
                   std::isfinite(p.m_displacement_x) and
                   std::isfinite(p.m_displacement_y) and
                   finiteMatrix(p.m_deformation_gradient) and
                   finiteMatrix(p.m_deformation_displacement) and
                   std::isfinite(p.m_liquid_density) and
                   p.m_liquid_density > 0.0f and
                   std::isfinite(p.m_mass) and
                   p.m_mass > 0.0f and
                   std::isfinite(p.m_volume) and
                   p.m_volume > 0.0f and
                   std::isfinite(p.m_lambda) and
                   std::isfinite(p.m_log_jp) and
                   std::isfinite(p.m_color_r) and
                   std::isfinite(p.m_color_g) and
                   std::isfinite(p.m_color_b) and
                   std::isfinite(p.m_compaction) and
                   p.m_compaction >= 0.0f and
                   std::isfinite(p.m_solid_fraction) and
                   p.m_solid_fraction > 0.0f and
                   p.m_solid_fraction < 1.0f;
        }

        std::error_code createBuffer(
            rhi::IDevice &device, const u64 bytes, const u32 stride, const void *const initial, const char *const label,
            rhi::ComPtr<rhi::IBuffer> &result, const bool readback = false, const bool indirect = false) {
            rhi::BufferDesc desc{};
            desc.size = bytes;
            desc.elementSize = readback ? 0u : stride;
            desc.memoryType = readback ? rhi::MemoryType::ReadBack : rhi::MemoryType::DeviceLocal;
            desc.usage = static_cast<rhi::BufferUsage>(
                static_cast<u32>(rhi::BufferUsage::CopyDestination) |
                (readback ? 0u
                          : static_cast<u32>(rhi::BufferUsage::CopySource) |
                                static_cast<u32>(rhi::BufferUsage::ShaderResource) |
                                static_cast<u32>(rhi::BufferUsage::UnorderedAccess) |
                                (indirect ? static_cast<u32>(rhi::BufferUsage::IndirectArgument) : 0u)));
            desc.defaultState = readback ? rhi::ResourceState::CopyDestination : rhi::ResourceState::UnorderedAccess;
            desc.label = label;

            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, device.createBuffer(desc, initial, result.writeRef()));
            return {};
        }

        struct Kernel {
            rhi::ComPtr<rhi::IShaderProgram> m_program;
            rhi::ComPtr<rhi::IComputePipeline> m_pipeline;
        };

        struct ParticleStorage {
            SparseGridStorage m_sparse;
            rhi::ComPtr<rhi::IBuffer> m_committed_hot;
            rhi::ComPtr<rhi::IBuffer> m_committed_cold;
            rhi::ComPtr<rhi::IBuffer> m_working_hot;
            rhi::ComPtr<rhi::IBuffer> m_working_cold;
            rhi::ComPtr<rhi::IBuffer> m_shapes;
            rhi::ComPtr<rhi::IBuffer> m_readback;
            rhi::ComPtr<rhi::IBuffer> m_terrain_masks;
            rhi::ComPtr<rhi::IBuffer> m_terrain_boundary_tiles;
            rhi::ComPtr<rhi::IBuffer> m_properties;
            Array<GpuMaterialProperties> m_property_rows;
            u64 m_hot_bytes{};
            u64 m_cold_bytes{};
            u32 m_particle_count{};
            u32 m_shape_count{};
            GpuEnvironment m_environment{};
        };

        struct BoundaryStorage {
            rhi::ComPtr<rhi::IBuffer> m_bodies;
            u32 m_row_capacity{};
            u32 m_body_count{};
        };
    }

    // ------------------------------------------------------------------
    // occupancy wire protocol and device pass
    // ------------------------------------------------------------------

    namespace {
        static_assert(std::is_standard_layout_v<GpuOccupancyStatus>);
        static_assert(std::is_trivially_copyable_v<GpuOccupancyStatus>);
        static_assert(std::endian::native == std::endian::little);
        static_assert(sizeof(GpuOccupancyStatus) == 48u and alignof(GpuOccupancyStatus) == 8u);
        static_assert(PPR_OFFSETOF(GpuOccupancyStatus, m_owner_id) == 0u);
        static_assert(PPR_OFFSETOF(GpuOccupancyStatus, m_world) == 8u);
        static_assert(PPR_OFFSETOF(GpuOccupancyStatus, m_epoch) == 16u);
        static_assert(PPR_OFFSETOF(GpuOccupancyStatus, m_query_sequence) == 24u);
        static_assert(PPR_OFFSETOF(GpuOccupancyStatus, m_count) == 32u);
        static_assert(PPR_OFFSETOF(GpuOccupancyStatus, m_edge) == 36u);
        static_assert(PPR_OFFSETOF(GpuOccupancyStatus, m_error_bits) == 40u);
        static_assert(PPR_OFFSETOF(GpuOccupancyStatus, m_reserved_zero) == 44u);

        static_assert(sizeof(ParticleWrite) == 72u);
        static_assert(PPR_OFFSETOF(ParticleWrite, m_position_x) == 0u);
        static_assert(PPR_OFFSETOF(ParticleWrite, m_position_y) == 4u);
        static_assert(PPR_OFFSETOF(ParticleWrite, m_enabled) == 60u);

        struct OccupancyConstants {
            std::array<u32, 8u> m_identity;
            u32 m_count, m_edge;
            float m_origin_x, m_origin_y;
        };

        static_assert(sizeof(OccupancyConstants) == 48u and alignof(OccupancyConstants) == 4u);
        static_assert(PPR_OFFSETOF(OccupancyConstants, m_count) == 32u);
        static_assert(PPR_OFFSETOF(OccupancyConstants, m_origin_x) == 40u);

        constexpr u32 kOccupancyGroup = 256u;
        constexpr string_literal kOccupancyShader = R"slang(
struct OccupancyHotRow {
    float positionX;
    float positionY;
    float unused[13];
    float enabled;
    float unusedTail[2];
};

struct OccupancyConstants {
    uint4 ownerWorld;
    uint4 epochSequence;
    uint2 countEdge;
    float2 origin;
};

ConstantBuffer<OccupancyConstants> g_occupancy;
StructuredBuffer<OccupancyHotRow> g_hot;
RWStructuredBuffer<uint> g_result;

[shader("compute")]
[numthreads(256, 1, 1)]
void buildOccupancy(uint3 dispatchID : SV_DispatchThreadID) {
    uint index = dispatchID.x;
    uint count = g_occupancy.countEdge.x;
    uint edge = g_occupancy.countEdge.y;
    if (index == 0) {
        for (uint word = 0; word < 4; ++word) {
            g_result[word] = g_occupancy.ownerWorld[word];
            g_result[4 + word] = g_occupancy.epochSequence[word];
        }
        g_result[8] = count;
        g_result[9] = edge;
        // Words 10 (row errors) and 11 (reserved) were cleared before dispatch.
    }

    if (index >= count)
        return;
    if (g_hot[index].enabled == 0.0f)
        return;

    precise float2 local = float2(g_hot[index].positionX, g_hot[index].positionY) - g_occupancy.origin;
    bool finite = all((asuint(local) & 0x7f800000u) != 0x7f800000u);
    uint ignored;
    if (!finite || any(local < 0.0f) || any(local > float(edge))) {
        InterlockedOr(g_result[10], 1u, ignored);
        return;
    }

    uint2 bin = min(uint2(floor(local)), uint2(edge - 1, edge - 1));
    uint bit = bin.y * edge + bin.x;
    InterlockedOr(g_result[12 + (bit >> 5)], 1u << (bit & 31u), ignored);
}
)slang";

        struct OccupancyStorage {
            Kernel m_kernel;
            rhi::ComPtr<rhi::IBuffer> m_result;
            rhi::ComPtr<rhi::IBuffer> m_readback;
            rhi::ComPtr<rhi::IShaderObject> m_root;
            std::optional<GpuOccupancySource> m_source;
            std::optional<GpuOccupancyTicket> m_lease;
            std::optional<GpuOccupancyStatus> m_injected_status;
            u64 m_signal{};
            bool m_readback_mapped{};
        };

        struct PausedOccupancyUnion {
            Array<u32> m_birth_bins;
            u64 m_particle_epoch{};
        };

        std::size_t occupancyWords(const u32 edge) noexcept {
            return static_cast<std::size_t>((static_cast<u64>(edge) * edge + 31u) / 32u);
        }

        bool occupancyPaddingZero(const std::span<const u32> words, const u32 edge) noexcept {
            const u32 used_bits = (edge * edge) & 31u;
            return used_bits == 0u or (words.back() >> used_bits) == 0u;
        }

        std::error_code createOccupancyKernel(rhi::IDevice &device, IShaderService &shaders, Kernel &kernel) {
            shader::SharedModule module;
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, shaders.loadModuleFromSource(
                               "matter_occupancy", "matter_occupancy.slang", kOccupancyShader, module.writeRef()));
            shader::ComPtr<slang::IEntryPoint> entry;
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, module->findEntryPointByName("buildOccupancy", entry.writeRef()));

            slang::IComponentType *entries[]{entry.get()};
            rhi::ShaderProgramDesc desc{};
            desc.linkingStyle = rhi::LinkingStyle::SingleProgram;
            desc.slangGlobalScope = module.get();
            desc.slangEntryPoints = entries;
            desc.slangEntryPointCount = 1u;
            shader::Diagnose diagnostics;
            Kernel prepared;
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, device.createShaderProgram(desc, prepared.m_program.writeRef(), diagnostics.writeRef()));

            rhi::ComputePipelineDesc pipeline{};
            pipeline.program = prepared.m_program;
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, device.createComputePipeline(pipeline, prepared.m_pipeline.writeRef()));

            kernel = std::move(prepared);
            return {};
        }

        std::error_code ensureOccupancyBuffers(rhi::IDevice &device, OccupancyStorage &storage, const u64 live_bytes) {
            if (storage.m_result and storage.m_result->getDesc().size >= live_bytes) {
                return {};
            }

            rhi::BufferDesc desc{};
            desc.size = live_bytes;
            desc.elementSize = sizeof(u32);
            desc.usage = static_cast<rhi::BufferUsage>(
                static_cast<u32>(rhi::BufferUsage::CopySource) |
                static_cast<u32>(rhi::BufferUsage::CopyDestination) |
                static_cast<u32>(rhi::BufferUsage::UnorderedAccess));
            desc.defaultState = rhi::ResourceState::CopySource;
            desc.label = "Matter occupancy words and status";
            rhi::ComPtr<rhi::IBuffer> result;
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, device.createBuffer(desc, nullptr, result.writeRef()));

            rhi::ComPtr<rhi::IBuffer> readback;
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, createBuffer(device, live_bytes, 0u, nullptr, "Matter occupancy readback", readback, true));

            storage.m_result = std::move(result);
            storage.m_readback = std::move(readback);
            return {};
        }
    }

    // ------------------------------------------------------------------
    // material admission
    // ------------------------------------------------------------------

    bool validMaterialProperties(const GpuMaterialProperties &row) noexcept {
        GpuParameters profile{};
        profile.m_elasticity_ratio = row.m_elasticity_ratio;
        profile.m_elastic_relaxation = row.m_elastic_relaxation;
        profile.m_liquid_relaxation = row.m_liquid_relaxation;
        profile.m_liquid_viscosity = row.m_liquid_viscosity;
        profile.m_friction_angle = row.m_friction_angle;
        profile.m_plasticity = row.m_plasticity;

        return row.m_substance_id != 0u and
               static_cast<u32>(row.m_family) <= static_cast<u32>(ESourceMaterial::compacting) and
               validProfileDomain(profile) and
               std::isfinite(row.m_sand_yield_ratio) and
               std::isfinite(row.m_reference_density) and
               row.m_reference_density > 0.0f and
               std::isfinite(1.0f / row.m_reference_density) and
               std::isfinite(row.m_cohesion) and
               row.m_cohesion >= 0.0f and
               std::isfinite(row.m_cap) and
               row.m_cap > 0.0f and
               std::isfinite(1.0f / row.m_cap) and
               std::isfinite(row.m_tension) and
               row.m_tension >= 0.0f and
               std::isfinite(row.m_cohesion_hardening) and
               row.m_cohesion_hardening >= 0.0f and
               std::isfinite(row.m_cap_hardening) and
               row.m_cap_hardening >= 0.0f and
               std::isfinite(row.m_dense_epsilon) and
               row.m_dense_epsilon > 0.0f and
               row.m_dense_epsilon < 1.0f and
               1.0f - row.m_dense_epsilon < 1.0f and
               std::isfinite(row.m_solid_fraction0) and
               row.m_solid_fraction0 > 0.0f and
               row.m_solid_fraction0 <= 1.0f - row.m_dense_epsilon and
               std::isfinite(row.m_compaction_rate) and
               row.m_compaction_rate >= 0.0f and
               std::isfinite(row.m_solid_exponent) and
               row.m_solid_exponent >= 0.0f;
    }

    void initializeMaterialState(GpuParticle &particle, const GpuMaterialProperties &row) noexcept {
        particle.m_material = static_cast<float>(row.m_family);
        if (row.m_family == ESourceMaterial::cohesive or row.m_family == ESourceMaterial::compacting) {
            particle.m_log_jp = 0.0f;
            particle.m_compaction = 0.0f;
            particle.m_solid_fraction = row.m_solid_fraction0;
        }
    }

    bool validMaterialState(const GpuParticle &particle, const GpuMaterialProperties &row) noexcept {
        if (not std::isfinite(particle.m_compaction) or
            particle.m_compaction < 0.0f or
            not std::isfinite(particle.m_solid_fraction) or
            particle.m_solid_fraction <= 0.0f or
            particle.m_solid_fraction >= 1.0f)
            return false;

        if (row.m_family != ESourceMaterial::cohesive and row.m_family != ESourceMaterial::compacting)
            return true;

        // New families have no legacy sand expansion reservoir (H = 0).
        return particle.m_log_jp == 0.0f and
               particle.m_solid_fraction >= row.m_solid_fraction0 and
               particle.m_solid_fraction <= 1.0f - row.m_dense_epsilon;
    }

    std::error_code validateMaterialTable(const std::span<const GpuMaterialProperties> rows) {
        std::unordered_set<u32> ids;
        for (const auto &row: rows) {
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, validMaterialProperties(row) and ids.insert(row.m_substance_id).second
                               ? std::error_code{}
                               : std::make_error_code(std::errc::invalid_argument));
        }

        return {};
    }

    // ------------------------------------------------------------------
    // opt-in bounded device and fence observations
    // ------------------------------------------------------------------

    namespace {
        // One discovery mark plus an initialize/fused pair per stage, in each of
        // kGameSubsteps substeps, plus the four tick-scope marks.
        constexpr u32 kTimingQueries = kGameSubsteps * (2u * kMaxIterations + 1u) + 4u;
        constexpr std::array<const char *, 6u> kTimingStages{
            "particle_copy", "source_metadata_reset", "sparse_discovery", "initialize_destination", "fused",
            "status_copy"};

        struct TickTimingRecord {
            std::array<u64, kTimingStages.size()> m_ticks{};
            TimePoint m_submit_begin{}, m_submit_end{}, m_first_poll{}, m_last_pending{}, m_ready{}, m_previous_poll{};
            TimeSpan m_poll_work{}, m_max_poll_gap{};
            u64 m_epoch{}, m_signal{}, m_first_gpu{}, m_last_gpu{}, m_polls{};
            u32 m_substeps{}, m_iterations{}, m_particles{};
            bool m_host_drain{};
        };

        struct TickTiming {
            rhi::ComPtr<rhi::IQueryPool> m_queries;
            // Injected by the application; its clock outlives runtime shutdown.
            const ITimerClock *m_clock{};
            std::array<TickTimingRecord, 60u> m_recent{};
            TickTimingRecord m_pending{};
            std::array<u64, kTimingStages.size()> m_sum{}, m_max{};
            std::array<u64, kTimingQueries> m_ticks{};
            TimePoint m_origin{}, m_first_submit{}, m_last_ready{};
            std::error_code m_error{};
            u64 m_samples{}, m_skipped{}, m_first_epoch{}, m_first_signal{};
            u64 m_last_epoch{}, m_last_signal{}, m_last_first_gpu{}, m_last_gpu{};
            double m_frequency{};
            u32 m_written{}, m_expected{};
            bool m_recording{}, m_calibration_supported{}, m_reported{};

            void fail(const std::error_code error) {
                if (not m_error) {
                    // Best-effort diagnostics never replace the solver's error policy.
                    m_error = error;
                    PPR_LOG(MatterGpu, error, "GPU tick timing invalidated", {{"error", error.message()}});
                }
                m_recording = false;
            }

            double milliseconds(const TimeSpan span) const noexcept {
                return time::seconds(span) * 1000.0;
            }

            void calibrate(rhi::ICommandQueue &queue, [[maybe_unused]] const bool final) {
                if (not m_calibration_supported or m_error)
                    return;

                rhi::TimestampCalibration calibration{};
                const auto before = m_clock->now();
                const auto error = make_error_code(queue.getTimestampCalibration(&calibration));
                const auto after = m_clock->now();
                if (error) {
                    fail(error);
                    return;
                }

                if (calibration.gpuFrequency == 0u or calibration.cpuFrequency == 0u or after < before) {
                    fail(std::make_error_code(std::errc::invalid_argument));
                    return;
                }

                // These are measured bridge intervals, not an assumed QPC/steady
                // epoch identity. Offline alignment must preserve both uncertainties.
                PPR_LOG(
                    MatterGpu, emphasis, "GPU tick timing calibration",
                    {{"final", final}, {"cpu_domain", static_cast<u32>(calibration.cpuDomain)},
                        {"clock_origin_ns",
                            std::chrono::duration_cast<std::chrono::nanoseconds>(m_origin.time_since_epoch()).count()},
                        {"cpu_ticks", calibration.cpuTimestamp}, {"cpu_hz", calibration.cpuFrequency},
                        {"gpu_ticks", calibration.gpuTimestamp}, {"gpu_hz", calibration.gpuFrequency},
                        {"max_deviation_ns", calibration.maxDeviationNs},
                        {"clock_before_ms", milliseconds(before - m_origin)},
                        {"clock_after_ms", milliseconds(after - m_origin)}});
            }

            void mark(rhi::ICommandEncoder &encoder) {
                if (not m_recording)
                    return;

                PPR_ASSERT(m_written < m_expected and m_expected <= kTimingQueries);
                encoder.writeTimestamp(m_queries, m_written++);
            }

            void observePoll(const TimePoint before, const TimePoint after, const u64 completed) {
                if (m_error or m_pending.m_signal == 0u or m_pending.m_ready != TimePoint{})
                    return;

                auto &record = m_pending;
                if (record.m_polls == 0u)
                    record.m_first_poll = before;
                else
                    record.m_max_poll_gap = std::max(record.m_max_poll_gap, before - record.m_previous_poll);

                ++record.m_polls;
                record.m_previous_poll = before;
                record.m_poll_work += after - before;
                if (completed < record.m_signal)
                    record.m_last_pending = after;
                else
                    record.m_ready = after;
            }

            void collect(const u64 completed) {
                if (m_error or m_pending.m_signal == 0u or completed < m_pending.m_signal)
                    return;

                rhi::QueryResultState readiness{};
                auto error = make_error_code(m_queries->getResultState(0u, m_expected, &readiness));
                if (not error and readiness != rhi::QueryResultState::Resolved)
                    return;

                if (not error)
                    error = make_error_code(m_queries->getResult(0u, m_expected, m_ticks.data()));
                if (error) {
                    fail(error);
                    return;
                }

                if (m_written != m_expected or not std::is_sorted(m_ticks.begin(), m_ticks.begin() + m_expected)) {
                    fail(std::make_error_code(std::errc::illegal_byte_sequence));
                    return;
                }

                auto &record = m_pending;
                record.m_first_gpu = m_ticks[0u];
                record.m_last_gpu = m_ticks[m_expected - 1u];
                record.m_ticks[0u] = m_ticks[1u] - m_ticks[0u];
                record.m_ticks[1u] = m_ticks[2u] - m_ticks[1u];
                // Marks per substep: discovery, then one initialize/fused pair per
                // stage. Both stage kinds accumulate across the whole schedule.
                const u32 marks_per_substep = 2u * record.m_iterations + 1u;
                for (u32 substep = 0u; substep < record.m_substeps; ++substep) {
                    const u32 base = 3u + substep * marks_per_substep;
                    record.m_ticks[2u] += m_ticks[base] - m_ticks[base - 1u];
                    for (u32 stage = 0u; stage < record.m_iterations; ++stage) {
                        const u32 at = base + 1u + 2u * stage;
                        record.m_ticks[3u] += m_ticks[at] - m_ticks[at - 1u];
                        record.m_ticks[4u] += m_ticks[at + 1u] - m_ticks[at];
                    }
                }
                record.m_ticks[5u] = m_ticks[m_expected - 1u] - m_ticks[m_expected - 2u];

                if (m_samples == 0u) {
                    m_first_submit = record.m_submit_begin;
                    m_first_epoch = record.m_epoch;
                    m_first_signal = record.m_signal;
                }
                for (u32 stage = 0u; stage < kTimingStages.size(); ++stage) {
                    m_sum[stage] += record.m_ticks[stage];
                    m_max[stage] = std::max(m_max[stage], record.m_ticks[stage]);
                }

                m_recent[m_samples % m_recent.size()] = record;
                ++m_samples;
                m_last_ready = record.m_ready;
                m_last_epoch = record.m_epoch;
                m_last_signal = record.m_signal;
                m_last_first_gpu = record.m_first_gpu;
                m_last_gpu = record.m_last_gpu;
                // Only matching-fence AND resolved collection clears this range.
                m_pending = {};
            }

            void begin(
                rhi::ICommandEncoder &encoder, const u64 epoch, const u32 substeps, const u32 iterations,
                const u32 particles) {
                m_recording = false;
                if (m_error)
                    return;
                if (m_pending.m_signal != 0u) {
                    ++m_skipped;
                    return;
                }
                if (substeps > kGameSubsteps or iterations > kMaxIterations) {
                    fail(std::make_error_code(std::errc::not_supported));
                    return;
                }

                m_expected = substeps * (2u * iterations + 1u) + 4u;
                const auto error = make_error_code(m_queries->reset(0u, m_expected));
                if (error) {
                    fail(error);
                    return;
                }

                m_pending = {};
                m_pending.m_epoch = epoch;
                m_pending.m_substeps = substeps;
                m_pending.m_iterations = iterations;
                m_pending.m_particles = particles;
                m_written = 0u;
                m_recording = true;
                mark(encoder);
            }

            void report(rhi::ICommandQueue &queue) {
                if (m_reported)
                    return;
                m_reported = true;
                calibrate(queue, true);

                const u64 recent_count = std::min<u64>(m_samples, m_recent.size());
                std::array<u64, kTimingStages.size()> recent_sum{}, recent_max{};
                [[maybe_unused]] u64 polls{};
                TimeSpan poll_work{}, max_gap{}, submit_work{}, observed_latency{};
                for (u64 index = 0u; index < recent_count; ++index) {
                    const auto &record = m_recent[index];
                    polls += record.m_polls;
                    poll_work += record.m_poll_work;
                    max_gap = std::max(max_gap, record.m_max_poll_gap);
                    submit_work += record.m_submit_end - record.m_submit_begin;
                    observed_latency += record.m_ready - record.m_submit_begin;
                    for (u32 stage = 0u; stage < kTimingStages.size(); ++stage) {
                        recent_sum[stage] += record.m_ticks[stage];
                        recent_max[stage] = std::max(recent_max[stage], record.m_ticks[stage]);
                    }
                }

                [[maybe_unused]] const auto &oldest =
                    m_recent[m_samples >= m_recent.size() ? m_samples % m_recent.size() : 0u];
                [[maybe_unused]] const double frequency = m_frequency > 0.0 ? m_frequency : 1.0;
                [[maybe_unused]] const u64 total_ticks = std::accumulate(m_sum.begin(), m_sum.end(), u64{});
                [[maybe_unused]] const u64 recent_ticks = std::accumulate(recent_sum.begin(), recent_sum.end(), u64{});
                PPR_LOG(
                    MatterGpu, emphasis, "GPU tick timing summary",
                    {{"valid", not m_error}, {"samples", m_samples}, {"recent_samples", recent_count},
                        {"skipped_pending_query", m_skipped}, {"pending_signal", m_pending.m_signal},
                        {"query_slots", kTimingQueries}, {"query_readback_payload_bytes", kTimingQueries * sizeof(u64)},
                        {"cpu_storage_bytes", sizeof(TickTiming)}, {"gpu_hz", m_frequency},
                        {"clock_origin_ns",
                            std::chrono::duration_cast<std::chrono::nanoseconds>(m_origin.time_since_epoch()).count()},
                        {"gpu_total_ms", static_cast<double>(total_ticks) * 1000.0 / frequency},
                        {"recent_gpu_total_ms", static_cast<double>(recent_ticks) * 1000.0 / frequency},
                        {"calibration_supported", m_calibration_supported}, {"first_epoch", m_first_epoch},
                        {"first_signal", m_first_signal}, {"last_epoch", m_last_epoch}, {"last_signal", m_last_signal},
                        {"recent_first_epoch", oldest.m_epoch}, {"recent_first_signal", oldest.m_signal},
                        {"first_submit_ms", m_samples ? milliseconds(m_first_submit - m_origin) : 0.0},
                        {"recent_first_submit_ms", recent_count ? milliseconds(oldest.m_submit_begin - m_origin) : 0.0},
                        {"last_ready_ms", m_samples ? milliseconds(m_last_ready - m_origin) : 0.0},
                        {"recent_polls", polls}, {"recent_poll_elapsed_ms", milliseconds(poll_work)},
                        {"recent_max_poll_gap_ms", milliseconds(max_gap)},
                        {"recent_submit_elapsed_ms", milliseconds(submit_work)},
                        {"recent_observed_latency_ms", milliseconds(observed_latency)}});

                for (u32 stage = 0u; stage < kTimingStages.size(); ++stage) {
                    PPR_LOG(
                        MatterGpu, emphasis, "GPU tick timing stage",
                        {{"stage", kTimingStages[stage]}, {"samples", m_samples}, {"recent_samples", recent_count},
                            {"total_ms", static_cast<double>(m_sum[stage]) * 1000.0 / frequency},
                            {"max_tick_ms", static_cast<double>(m_max[stage]) * 1000.0 / frequency},
                            {"recent_total_ms", static_cast<double>(recent_sum[stage]) * 1000.0 / frequency},
                            {"recent_max_tick_ms", static_cast<double>(recent_max[stage]) * 1000.0 / frequency}});
                }

                if (m_samples != 0u) {
                    [[maybe_unused]] const auto &last = m_recent[(m_samples - 1u) % m_recent.size()];
                    PPR_LOG(
                        MatterGpu, emphasis, "GPU tick timing last fence observation",
                        {{"epoch", last.m_epoch}, {"signal", last.m_signal}, {"substeps", last.m_substeps},
                            {"iterations", last.m_iterations}, {"particles", last.m_particles},
                            {"first_gpu_ticks", last.m_first_gpu}, {"last_gpu_ticks", last.m_last_gpu},
                            {"completed_after_host_drain", last.m_host_drain},
                            {"submit_begin_ms", milliseconds(last.m_submit_begin - m_origin)},
                            {"submit_end_ms", milliseconds(last.m_submit_end - m_origin)},
                            {"first_poll_ms", milliseconds(last.m_first_poll - m_origin)},
                            {"last_pending_poll_ms", last.m_last_pending != TimePoint{}
                                                         ? milliseconds(last.m_last_pending - m_origin)
                                                         : -1.0},
                            {"ready_poll_ms", milliseconds(last.m_ready - m_origin)}});
                }
            }
        };
    }

    // ------------------------------------------------------------------
    // solver-owned resources and dispatch bindings
    // ------------------------------------------------------------------

    struct GpuSolver::State {
        std::array<Kernel, 2u> m_kernels;
        Kernel m_contact_kernel;
        rhi::ComPtr<rhi::IBuffer> m_contact_rows;
        ParticleStorage m_particles;
        std::optional<ParticleStorage> m_replacement;
        std::optional<PausedOccupancyUnion> m_paused_union;
        OccupancyStorage m_occupancy;
        BoundaryStorage m_boundaries;
        rhi::ComPtr<rhi::IBuffer> m_contour_words;
        rhi::ComPtr<rhi::IBuffer> m_empty_terrain;
        rhi::ComPtr<rhi::ICommandBuffer> m_terrain_patch_commands;
        // Retained with the command buffer through completion/discard. No root
        // is rewritten after its dispatch has been encoded.
        Array<rhi::ComPtr<rhi::IShaderObject>> m_dispatch_roots;
        rhi::ComPtr<rhi::IFence> m_fence;
        rhi::ComPtr<rhi::ICommandBuffer> m_commands;
        rhi::ComPtr<rhi::IBuffer> m_append_upload_hot;
        rhi::ComPtr<rhi::IBuffer> m_append_upload_cold;
        std::unique_ptr<TickTiming> m_timing;
        std::shared_ptr<std::atomic<u64>> m_live_epoch{std::make_shared<std::atomic<u64>>(0u)};
        rhi::IDevice *m_device{};
        rhi::ICommandQueue *m_queue{};
        IShaderService *m_shaders{};
        std::filesystem::path m_content_root;
        GpuParameters m_profile;
        GpuAccounting m_accounting;
        GpuFailure m_failure;
        std::error_code m_injected_collection_error;
        std::optional<std::array<u32, 6u>> m_injected_verdict;
        u64 m_next_signal{1u};
        u64 m_pending_signal{};
        u64 m_snapshot_signal{};
        u64 m_replacement_signal{};
        u64 m_terrain_patch_signal{};
        u32 m_substep{};
        u32 m_iterations{};
        bool m_inflight{};
        bool m_complete{};
        bool m_valid{};
        bool m_readback_mapped{};
        bool m_sparse_encoding_open{};
        bool m_terrain_patch_failed{};

        void retireTerrainPatch(const u64 completed) noexcept {
            if (m_terrain_patch_signal != 0u and completed >= m_terrain_patch_signal) {
                if (not m_terrain_patch_failed) {
                    ++m_accounting.m_terrain_patches;
                }

                m_terrain_patch_commands.setNull();
                m_terrain_patch_signal = 0u;
            }
        }

        std::error_code ensureBoundaries(const u32 rows) {
            if (m_boundaries.m_row_capacity >= std::max(1u, rows))
                return {};

            BoundaryStorage replacement;
            replacement.m_row_capacity = std::max({1u, rows, m_boundaries.m_row_capacity});
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu,
                createBuffer(
                    *m_device, static_cast<u64>(replacement.m_row_capacity) * sizeof(GpuBodyBoundary),
                    sizeof(GpuBodyBoundary), nullptr, "PBMPM immutable predicted boundaries", replacement.m_bodies));

            m_boundaries = std::move(replacement);
            return {};
        }

        [[nodiscard]] u32 dispatchStride(const u32 iterations) const noexcept {
            return iterations + (m_contact_kernel.m_pipeline ? 3u : 0u);
        }

        [[nodiscard]] Kernel &stageKernel(const u32 stage) noexcept {
            if (m_contact_kernel.m_pipeline and stage >= m_iterations - 1u) {
                return m_contact_kernel;
            }

            return m_kernels[stage == 0u ? 0u : 1u];
        }

        std::error_code bindAndDispatch(
            rhi::ICommandEncoder &encoder, const u32 stage, const bool destination_a, const u32 source_generation,
            const GpuRadialForce &force) {
            Kernel &kernel = stageKernel(stage);
            const bool contact = &kernel == &m_contact_kernel;
            const u32 dispatch_index = m_substep * dispatchStride(m_iterations) + stage;
            rhi::IShaderObject *const root = m_dispatch_roots[dispatch_index].get();
            rhi::ShaderCursor cursor{root};
            rhi::ShaderCursor parameters{};
            GpuParameters constants = m_profile;
            constants.m_gravity_strength *= force.m_gravity_scale;
            constants.m_reserved0 = contact ? m_iterations - 1u : stage;
            constants.m_reserved1 = m_iterations;
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, cursor["g_parameters"].getDereferenced(parameters));
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, parameters.setData(&constants, sizeof(constants)));

            // Every constraint stage consumes the tick's viscosity scale.
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, cursor["g_radial_force"].getDereferenced(parameters));
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, parameters.setData(&force, sizeof(force)));

            auto sparse = m_particles.m_sparse.constants(destination_a, source_generation);
            if (contact) {
                sparse.m_reserved0 = stage - (m_iterations - 1u);
            }

            const auto &buffers = m_particles.m_sparse.buffers();
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, cursor["g_sparse"].getDereferenced(parameters));
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, parameters.setData(&sparse, sizeof(sparse)));

            const auto bind = [&](const char *const name, rhi::IBuffer *const buffer) -> std::error_code {
                PPR_RETURN_ERROR_ON_FAIL(MatterGpu, cursor[name].setBinding(rhi::Binding(buffer, fullRange(buffer))));
                return {};
            };

            if (contact) {
                PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_contact", m_contact_rows));
                PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_bucketIndex", buffers.m_bucket_index));
                PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_activeBuckets", buffers.m_active_buckets));
            }

            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_hot", m_particles.m_working_hot));
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_cold", m_particles.m_working_cold));
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_properties", m_particles.m_properties));
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_errors", buffers.m_errors));
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_rows", buffers.m_rows));
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_buckets", buffers.m_groups));
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_sparseCounters", buffers.m_counters));
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_pageIndexA", buffers.m_page_index[0u]));
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_pageIndexB", buffers.m_page_index[1u]));
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_payloadA", buffers.m_payload[0u]));
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_payloadB", buffers.m_payload[1u]));
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_sparseBudget", buffers.m_budget));
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_shapes", m_particles.m_shapes));

            GpuEnvironment environment = m_particles.m_environment;
            environment.m_body_count = m_boundaries.m_body_count;
            environment.m_body_base = m_substep * m_boundaries.m_body_count;
            rhi::ShaderCursor environment_cursor{};
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, cursor["g_environment"].getDereferenced(environment_cursor));
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, environment_cursor.setData(&environment, sizeof(environment)));

            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, bind(
                               "g_terrain_masks", m_particles.m_terrain_masks ? m_particles.m_terrain_masks.get()
                                                                              : m_empty_terrain.get()));
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, bind(
                               "g_terrain_boundary_tiles", m_particles.m_terrain_boundary_tiles
                                                               ? m_particles.m_terrain_boundary_tiles.get()
                                                               : m_empty_terrain.get()));

            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_contour_words", m_contour_words));
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, bind("g_bodies", m_boundaries.m_bodies));

            rhi::IComputePassEncoder *const pass = encoder.beginComputePass();
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, pass != nullptr ? std::error_code{} : std::make_error_code(std::errc::io_error));
            {
                PPR_DEFER {
                    pass->end();
                };
                pass->bindPipeline(kernel.m_pipeline, root);
                pass->dispatchComputeIndirect({buffers.m_arguments.get(), 32u});

                ++m_accounting.m_dispatches;
            }

            encoder.globalBarrier();
            return {};
        }
    };

    // ------------------------------------------------------------------
    // lifecycle and program creation
    // ------------------------------------------------------------------

    GpuSolver::GpuSolver() noexcept = default;

    GpuSolver::GpuSolver(GpuSolver &&) noexcept = default;

    GpuSolver::~GpuSolver() {
        // Unknown GPU completion must not turn into normal resource destruction.
        // Explicit shutdown reports the error; a missed fatal boundary terminates.
        if (const std::error_code error = shutdown()) {
            PPR_LOG(MatterGpu, error, "GPU solver destruction could not establish completion");
            std::terminate();
        }
    }

    std::error_code GpuSolver::initialize(
        rhi::IDevice &device, rhi::ICommandQueue &queue, IShaderService &shaders,
        const std::filesystem::path &content_root, const GpuParameters profile,
        const ITimerClock *const observation_clock, const bool experimental_contact) {
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, not m_state ? std::error_code{} : std::make_error_code(std::errc::already_connected));

        const u64 nodes = static_cast<u64>(profile.m_grid_width) * profile.m_grid_height;
        const bool valid = profile.m_grid_width >= 9u and
                           profile.m_grid_height >= 9u and
                           nodes <= std::numeric_limits<u32>::max() / 4u and
                           profile.m_fixed_point_multiplier != 0u and
                           std::isfinite(profile.m_delta_time) and
                           profile.m_delta_time > 0.0f and
                           std::isfinite(profile.m_elasticity_ratio) and
                           std::isfinite(profile.m_gravity_strength) and
                           std::isfinite(profile.m_liquid_relaxation) and
                           std::isfinite(profile.m_elastic_relaxation) and
                           std::isfinite(profile.m_liquid_viscosity) and
                           std::isfinite(profile.m_friction_angle) and
                           std::isfinite(profile.m_plasticity) and
                           profile.m_use_grid_volume_for_liquid <= 1u;
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, valid ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

        const hal::ProfileScope scope{"Matter.Gpu.Initialize"};
        auto state = std::make_unique<State>();
        state->m_device = &device;
        state->m_queue = &queue;
        state->m_shaders = &shaders;
        state->m_content_root = content_root;
        state->m_profile = profile;
        state->m_profile.m_particle_count = 0u;
        state->m_profile.m_shape_count = 0u;

        const bool use_wave = device.hasFeature(rhi::Feature::WaveOps);

        shader::SharedModule module;
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, shaders.loadModuleFromFile(
                           content_root / "shaders" / "pbmpm" / "solver.slang", "pbmpm_solver", module.writeRef()));

        const auto create_kernel = [&](Kernel &kernel, const char *name) -> std::error_code {
            shader::ComPtr<slang::IEntryPoint> entry;
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, module->findEntryPointByName(name, entry.writeRef()));

            slang::IComponentType *entries[]{entry.get()};
            rhi::ShaderProgramDesc desc{};
            desc.linkingStyle = rhi::LinkingStyle::SingleProgram;
            desc.slangGlobalScope = module.get();
            desc.slangEntryPoints = entries;
            desc.slangEntryPointCount = 1u;
            shader::Diagnose diagnostics;
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, device.createShaderProgram(desc, kernel.m_program.writeRef(), diagnostics.writeRef()));

            rhi::ComputePipelineDesc pipeline{};
            pipeline.program = kernel.m_program;
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, device.createComputePipeline(pipeline, kernel.m_pipeline.writeRef()));
            return {};
        };

        for (u32 index = 0u; index < state->m_kernels.size(); ++index) {
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, create_kernel(state->m_kernels[index], use_wave ? kWaveEntries[index] : kEntries[index]));
        }

        if (experimental_contact) {
            module = {};
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu,
                shaders.loadModuleFromFile(
                    content_root / "shaders" / "pbmpm" / "contact.slang", "pbmpm_contact", module.writeRef()));
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, create_kernel(state->m_contact_kernel, use_wave ? "contactStageWave" : "contactStage"));
        }

        rhi::FenceDesc fence{};
        fence.label = "PBMPM completion";
        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, device.createFence(fence, state->m_fence.writeRef()));

        const auto words = math::contourWords();
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, createBuffer(
                           device, words.size_bytes(), sizeof(u32), words.data(), "PBMPM canonical contour words",
                           state->m_contour_words));
        PPR_ASSERT(state->m_contour_words->getDesc().elementSize == sizeof(u32));

        const u32 empty_mask{};
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu,
            createBuffer(
                device, sizeof(u32), sizeof(u32), &empty_mask, "PBMPM absent terrain binding", state->m_empty_terrain));
        state->m_accounting.m_device_bytes += words.size_bytes() + sizeof(u32);
        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, state->ensureBoundaries(0u));

        m_state = std::move(state);
        // Create the same valid dummy resources used by the empty-world path.
        if (const std::error_code error = prepareReplacement({}, {}, 0u)) {
            m_state.reset();
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, error);
        }

        publishReplacement();
        m_state->m_accounting.m_epoch = 0u;
        m_state->m_live_epoch->store(0u, std::memory_order_release);

        if (observation_clock) {
            auto timing = std::make_unique<TickTiming>();
            timing->m_clock = observation_clock;
            timing->m_origin = observation_clock->now();
            timing->m_frequency = static_cast<double>(device.getInfo().timestampFrequency);
            timing->m_calibration_supported = device.hasFeature(rhi::Feature::TimestampCalibration);
            rhi::QueryPoolDesc queries{};
            queries.type = rhi::QueryType::Timestamp;
            queries.count = kTimingQueries;
            queries.label = "PBMPM diagnostic stage timestamps";
            const auto error = make_error_code(device.createQueryPool(queries, timing->m_queries.writeRef()));
            if (error or timing->m_frequency <= 0.0)
                timing->fail(error ? error : std::make_error_code(std::errc::not_supported));
            else
                timing->calibrate(queue, false);

            m_state->m_timing = std::move(timing);
        }

        return {};
    }

    // ------------------------------------------------------------------
    // prepared replacement transaction
    // ------------------------------------------------------------------

    std::error_code GpuSolver::prepareReplacement(
        const std::span<const GpuParticle> particles, const std::span<const GpuStaticShape> shapes,
        const u64 expected_epoch, const TerrainView terrain, const ETerrainUpdate terrain_update,
        const GpuMaterialTableView properties) {
        return prepareReplacement_(
            particles, shapes, expected_epoch, terrain, EStorageEdit::replace, terrain_update, properties);
    }

    std::error_code GpuSolver::prepareAppend(
        const std::span<const GpuParticle> appended, const u64 expected_epoch, const TerrainView terrain,
        const ETerrainUpdate terrain_update, const GpuMaterialTableView properties) {
        return prepareReplacement_(
            appended, {}, expected_epoch, terrain, EStorageEdit::copy_append, terrain_update, properties);
    }

    std::error_code GpuSolver::prepareAppendInPlace(
        const std::span<const GpuParticle> appended, const u64 expected_epoch, const GpuOccupancyMap &previous,
        const u64 successor_particle_epoch, const TerrainView terrain, const ETerrainUpdate terrain_update,
        const GpuMaterialTableView properties) {
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu,
            m_state and not busy() ? std::error_code{} : std::make_error_code(std::errc::device_or_resource_busy));
        const auto &source = previous.m_source;
        const auto &bound = m_state->m_occupancy.m_source;
        const bool has_provenance = previous.m_provenance == EGpuOccupancyProvenance::fresh_gpu
                                        ? previous.m_query_sequence != 0u
                                        : previous.m_query_sequence == 0u and
                                              (previous.m_provenance == EGpuOccupancyProvenance::validated_cpu or
                                                  previous.m_provenance == EGpuOccupancyProvenance::paused_union);
        const bool valid = bound and
                           *bound == source and
                           expected_epoch == m_state->m_accounting.m_epoch and
                           has_provenance and
                           source.m_epoch != std::numeric_limits<u64>::max() and
                           successor_particle_epoch == source.m_epoch + 1u and
                           previous.m_words.size() == occupancyWords(source.m_edge) and
                           occupancyPaddingZero(previous.m_words, source.m_edge);
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, valid ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, appended.size() <= std::numeric_limits<u32>::max() - source.m_count
                           ? std::error_code{}
                           : std::make_error_code(std::errc::value_too_large));

        const float edge = static_cast<float>(source.m_edge);
        PausedOccupancyUnion prepared;
        prepared.m_particle_epoch = successor_particle_epoch;
        prepared.m_birth_bins.reserve(appended.size());

        for (const auto &birth: appended) {
            const float x = birth.m_position_x - source.m_origin_x;
            const float y = birth.m_position_y - source.m_origin_y;
            const bool inside =
                std::isfinite(x) and std::isfinite(y) and x >= 0.0f and y >= 0.0f and x <= edge and y <= edge;
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, inside ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

            const u32 bin_x = std::min(source.m_edge - 1u, static_cast<u32>(std::floor(x)));
            const u32 bin_y = std::min(source.m_edge - 1u, static_cast<u32>(std::floor(y)));
            prepared.m_birth_bins.push_back(bin_y * source.m_edge + bin_x);
        }

        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu,
            prepareReplacement_(
                appended, {}, expected_epoch, terrain, EStorageEdit::resident_append, terrain_update, properties));
        m_state->m_paused_union = std::move(prepared);
        return {};
    }

    std::error_code GpuSolver::prepareReplacement_(
        const std::span<const GpuParticle> particles, const std::span<const GpuStaticShape> shapes,
        const u64 expected_epoch, const TerrainView terrain, const EStorageEdit edit,
        const ETerrainUpdate terrain_update, const GpuMaterialTableView properties) {
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu,
            m_state and not busy() ? std::error_code{} : std::make_error_code(std::errc::device_or_resource_busy));
        State &state = *m_state;
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu,
            expected_epoch == state.m_accounting.m_epoch and expected_epoch != std::numeric_limits<u64>::max()
                ? std::error_code{}
                : std::make_error_code(std::errc::state_not_recoverable));
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu,
            particles.size() <= std::numeric_limits<u32>::max() and shapes.size() <= std::numeric_limits<u32>::max()
                ? std::error_code{}
                : std::make_error_code(std::errc::value_too_large));

        const bool preserve_terrain = terrain_update == ETerrainUpdate::preserve;
        const bool empty_terrain_input = terrain.m_masks.empty() and
                                         terrain.m_packed_tiles.empty() and
                                         terrain.m_width == 0u and
                                         terrain.m_height == 0u and
                                         terrain.m_origin_x == 0.0f and
                                         terrain.m_origin_y == 0.0f;
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, (terrain_update == ETerrainUpdate::replace or preserve_terrain) and
                               (not preserve_terrain or empty_terrain_input)
                           ? std::error_code{}
                           : std::make_error_code(std::errc::invalid_argument));

        const bool append = edit != EStorageEdit::replace;
        const bool resident_append = edit == EStorageEdit::resident_append;
        const u32 old_count = append ? state.m_profile.m_particle_count : 0u;
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, particles.size() <= std::numeric_limits<u32>::max() - old_count
                           ? std::error_code{}
                           : std::make_error_code(std::errc::value_too_large));
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, not append or state.m_next_signal != std::numeric_limits<u64>::max()
                           ? std::error_code{}
                           : std::make_error_code(std::errc::value_too_large));

        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, validateMaterialTable(properties.m_rows));
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, (properties.m_rows.empty() and properties.m_particle_rows.empty()) or
                               (not properties.m_rows.empty() and properties.m_particle_rows.size() == particles.size())
                           ? std::error_code{}
                           : std::make_error_code(std::errc::invalid_argument));
        if (append) {
            // A resident prefix keeps its indices. Definitions may only extend
            // that table; changing/reordering existing rows requires replacement.
            const auto &old = state.m_particles.m_property_rows;
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, properties.m_rows.size() >= old.size() and
                                   (old.empty() or std::memcmp(
                                                       old.data(), properties.m_rows.data(),
                                                       old.size() * sizeof(GpuMaterialProperties)) == 0)
                               ? std::error_code{}
                               : std::make_error_code(std::errc::invalid_argument));
        }

        for (std::size_t index = 0u; index < particles.size(); ++index) {
            const auto &particle = particles[index];
            if (not properties.m_rows.empty()) {
                const u32 property_row = properties.m_particle_rows[index];
                PPR_RETURN_ERROR_ON_FAIL(
                    MatterGpu,
                    property_row < properties.m_rows.size() and
                            particle.m_material == static_cast<float>(properties.m_rows[property_row].m_family) and
                            validMaterialState(particle, properties.m_rows[property_row])
                        ? std::error_code{}
                        : std::make_error_code(std::errc::invalid_argument));
            }

            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, validParticle(particle, state.m_profile) and
                                   (particle.m_material < 4.0f or not properties.m_rows.empty())
                               ? std::error_code{}
                               : std::make_error_code(std::errc::invalid_argument));
        }

        for (const GpuStaticShape &shape: shapes) {
            const bool valid = (shape.m_shape == EStaticShape::box or shape.m_shape == EStaticShape::circle) and
                               std::isfinite(shape.m_position_x) and
                               std::isfinite(shape.m_position_y) and
                               std::isfinite(shape.m_rotation_degrees) and
                               std::isfinite(shape.m_half_size_x) and
                               std::isfinite(shape.m_half_size_y) and
                               std::isfinite(shape.m_radius) and
                               shape.m_half_size_x >= 0.0f and
                               shape.m_half_size_y >= 0.0f and
                               shape.m_radius >= 0.0f;
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, valid ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        }

        const bool terrain_present = not terrain.m_masks.empty();
        const hal::ProfileScope scope{"Matter.Gpu.PrepareReplacement"};
        Array<u32> packed_masks, packed_tiles;
        auto mask_words = terrain.m_masks;
        auto tile_words = terrain.m_packed_tiles;
        if (not preserve_terrain) {
            if (tile_words.empty()) {
                PPR_RETURN_ERROR_ON_FAIL(MatterGpu, packTerrain(terrain, packed_masks, packed_tiles));
                mask_words = packed_masks;
                tile_words = packed_tiles;
            } else {
                const u64 cells = static_cast<u64>(terrain.m_width) * terrain.m_height;
                const u64 tiles = ((u64{terrain.m_width} + 7u) / 8u) * ((u64{terrain.m_height} + 7u) / 8u);
                const auto valid_words = [](const std::span<const u32> words, const u64 bits) {
                    return bits != 0u and
                           words.size() == (bits + 31u) / 32u and
                           (bits % 32u == 0u or (words.back() >> (bits % 32u)) == 0u);
                };
                const bool valid = cells <= std::numeric_limits<u32>::max() and
                                   valid_words(mask_words, cells * 4u) and
                                   valid_words(tile_words, tiles) and
                                   std::isfinite(terrain.m_origin_x) and
                                   std::isfinite(terrain.m_origin_y) and
                                   terrainContactEpsilon(
                                       terrain.m_origin_x, terrain.m_origin_y, terrain.m_width, terrain.m_height) <
                                       1.0f / 32.0f;
                PPR_RETURN_ERROR_ON_FAIL(
                    MatterGpu, valid ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
            }
        }

        const ParticleStorage &current = state.m_particles;
        ParticleStorage replacement;
        replacement.m_property_rows.assign(properties.m_rows.begin(), properties.m_rows.end());
        if (resident_append and current.m_property_rows.size() == properties.m_rows.size()) {
            replacement.m_properties = current.m_properties;
        } else {
            const GpuMaterialProperties empty_properties{};
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, createBuffer(
                               *state.m_device,
                               std::max<std::size_t>(1u, properties.m_rows.size()) * sizeof(GpuMaterialProperties),
                               sizeof(GpuMaterialProperties),
                               properties.m_rows.empty() ? &empty_properties : properties.m_rows.data(),
                               "PBMPM immutable substance properties", replacement.m_properties));
        }

        replacement.m_particle_count = old_count + static_cast<u32>(particles.size());
        const u64 old_row_capacity = current.m_hot_bytes / sizeof(ParticleWrite);
        const bool reuse_rows = resident_append and replacement.m_particle_count <= old_row_capacity;
        const bool reuse_sparse = resident_append and current.m_sparse.canAdmit(replacement.m_particle_count);
        u64 row_capacity = std::max<u64>(1u, replacement.m_particle_count);

        if (reuse_rows) {
            row_capacity = old_row_capacity;
        } else if (resident_append) {
            const auto &limits = state.m_device->getInfo().limits;
            const u64 max_row_capacity = (limits.maxBufferSize - kErrorBytes) /
                                         (sizeof(ParticleWrite) + sizeof(ParticleReadonly));
            const u64 growth = std::min(
                {old_row_capacity + old_row_capacity / 2u + 1u, max_row_capacity,
                    static_cast<u64>(std::numeric_limits<u32>::max() - 63u)});
            if (growth > row_capacity and
                sparseCapacity(
                    static_cast<u32>(growth), state.m_profile.m_grid_width, state.m_profile.m_grid_height, limits)) {
                row_capacity = growth;
            }
        }

        replacement.m_hot_bytes = row_capacity * sizeof(ParticleWrite);
        replacement.m_cold_bytes = row_capacity * sizeof(ParticleReadonly);

        // Only initialize's wholly default owner is cold. A published empty
        // generation has dummy row buffers and a complete sparse program donor.
        const GpuEnvironment &environment = current.m_environment;
        const bool bootstrap = not current.m_sparse.m_state and
                               not current.m_committed_hot and
                               not current.m_committed_cold and
                               not current.m_working_hot and
                               not current.m_working_cold and
                               not current.m_shapes and
                               not current.m_readback and
                               not current.m_terrain_masks and
                               not current.m_terrain_boundary_tiles and
                               current.m_hot_bytes == 0u and
                               current.m_cold_bytes == 0u and
                               current.m_particle_count == 0u and
                               current.m_shape_count == 0u and
                               environment.m_terrain_width == 0u and
                               environment.m_terrain_height == 0u and
                               environment.m_body_count == 0u and
                               environment.m_body_base == 0u and
                               environment.m_terrain_origin_x == 0.0f and
                               environment.m_terrain_origin_y == 0.0f and
                               environment.m_has_terrain == 0u and
                               environment.m_reserved == 0u;
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, bootstrap or (current.m_sparse.m_state and
                                        current.m_committed_hot and
                                        current.m_committed_cold and
                                        current.m_working_hot and
                                        current.m_working_cold and
                                        current.m_shapes and
                                        current.m_readback and
                                        current.m_particle_count == state.m_profile.m_particle_count and
                                        current.m_sparse.canAdmit(current.m_particle_count))
                           ? std::error_code{}
                           : std::make_error_code(std::errc::state_not_recoverable));

        const ITimerClock *const preparation_clock = state.m_timing ? state.m_timing->m_clock : nullptr;
        [[maybe_unused]] const TimePoint sparse_begin = preparation_clock ? preparation_clock->now() : TimePoint{};
        const u32 sparse_rows = resident_append ? static_cast<u32>(row_capacity) : replacement.m_particle_count;
        const auto sparse_error = reuse_sparse
                                      ? std::error_code{}
                                      : replacement.m_sparse.initialize_(
                                            *state.m_device, *state.m_shaders, state.m_content_root, sparse_rows,
                                            state.m_profile.m_grid_width, state.m_profile.m_grid_height,
                                            bootstrap ? nullptr : &current.m_sparse);
        [[maybe_unused]] const TimePoint sparse_end = preparation_clock ? preparation_clock->now() : TimePoint{};

        PPR_LOG(
            MatterGpu, emphasis, "Sparse preparation CPU including allocations",
            {{"source_epoch", expected_epoch}, {"requested_rows", replacement.m_particle_count},
                {"mode", bootstrap ? "cold_build" : "reuse"}, {"completed", not sparse_error},
                {"created_pairs", sparse_error ? -1
                                  : bootstrap  ? 7
                                               : 0},
                {"reused_pairs", sparse_error ? -1
                                 : bootstrap  ? 0
                                              : 7},
                {"cpu_measured", preparation_clock != nullptr},
                {"cpu_ms", preparation_clock ? time::seconds(sparse_end - sparse_begin) * 1000.0 : -1.0},
                {"error", sparse_error.message()}});
        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, sparse_error);

        replacement.m_shape_count = static_cast<u32>(shapes.size());
        if (preserve_terrain) {
            replacement.m_environment = state.m_particles.m_environment;
            replacement.m_terrain_masks = state.m_particles.m_terrain_masks;
            replacement.m_terrain_boundary_tiles = state.m_particles.m_terrain_boundary_tiles;
        } else {
            replacement.m_environment.m_terrain_width = terrain.m_width;
            replacement.m_environment.m_terrain_height = terrain.m_height;
            replacement.m_environment.m_terrain_origin_x = terrain.m_origin_x;
            replacement.m_environment.m_terrain_origin_y = terrain.m_origin_y;
            replacement.m_environment.m_has_terrain = terrain_present ? 1u : 0u;
            // Canonical masks and this existence witness publish/cancel together.
            replacement.m_environment.m_reserved = std::ranges::any_of(
                                                       tile_words, [](const u32 word) { return word != 0u; })
                                                       ? 1u
                                                       : 0u;

            if (terrain_present) {
                PPR_RETURN_ERROR_ON_FAIL(
                    MatterGpu, createBuffer(
                                   *state.m_device, mask_words.size() * sizeof(u32), sizeof(u32), mask_words.data(),
                                   "PBMPM contour case words", replacement.m_terrain_masks));
                PPR_RETURN_ERROR_ON_FAIL(
                    MatterGpu, createBuffer(
                                   *state.m_device, tile_words.size() * sizeof(u32), sizeof(u32), tile_words.data(),
                                   "PBMPM contour boundary tiles", replacement.m_terrain_boundary_tiles));
                ++state.m_accounting.m_full_terrain_uploads;
            }
        }

        // Named-field packing keeps semantic fields intact; the transient index
        // is supplied separately from the caller's stable substance metadata.
        Array<ParticleWrite> hot_rows;
        Array<ParticleReadonly> cold_rows;
        if (not particles.empty()) {
            hot_rows.resize(particles.size());
            cold_rows.resize(particles.size());
            for (std::size_t row = 0u; row < particles.size(); ++row) {
                hot_rows[row] = packWrite(particles[row]);
                cold_rows[row] = packReadonly(particles[row]);
                if (not properties.m_rows.empty()) {
                    cold_rows[row].m_property_row = properties.m_particle_rows[row];
                }
            }
        }

        if (reuse_rows) {
            replacement.m_committed_hot = current.m_committed_hot;
            replacement.m_committed_cold = current.m_committed_cold;
            replacement.m_working_hot = current.m_working_hot;
            replacement.m_working_cold = current.m_working_cold;
        } else {
            const ParticleWrite empty_hot{};
            const ParticleReadonly empty_cold{};
            const auto *const initial_hot = hot_rows.empty() ? &empty_hot : hot_rows.data();
            const auto *const initial_cold = cold_rows.empty() ? &empty_cold : cold_rows.data();
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu,
                createBuffer(
                    *state.m_device, replacement.m_hot_bytes, sizeof(ParticleWrite), append ? nullptr : initial_hot,
                    "PBMPM committed hot rows", replacement.m_committed_hot));
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu,
                createBuffer(
                    *state.m_device, replacement.m_cold_bytes, sizeof(ParticleReadonly),
                    append ? nullptr : initial_cold, "PBMPM committed cold rows", replacement.m_committed_cold));
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, createBuffer(
                               *state.m_device, replacement.m_hot_bytes, sizeof(ParticleWrite), nullptr,
                               "PBMPM working hot rows", replacement.m_working_hot));
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, createBuffer(
                               *state.m_device, replacement.m_cold_bytes, sizeof(ParticleReadonly), nullptr,
                               "PBMPM working cold rows", replacement.m_working_cold));
        }

        const auto &sparse = reuse_sparse ? current.m_sparse : replacement.m_sparse;
        const u64 readback_bytes = replacement.m_hot_bytes +
                                   replacement.m_cold_bytes +
                                   sparse.buffers().m_errors->getDesc().size +
                                   (state.m_contact_kernel.m_pipeline ? 128u : 0u);
        if (reuse_rows and current.m_readback->getDesc().size >= readback_bytes) {
            replacement.m_readback = current.m_readback;
        } else {
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu,
                createBuffer(
                    *state.m_device, readback_bytes, 0u, nullptr, "PBMPM tick readback", replacement.m_readback, true));
        }

        if (append) {
            replacement.m_shapes = state.m_particles.m_shapes;
            replacement.m_shape_count = state.m_particles.m_shape_count;
        } else {
            const GpuStaticShape empty_shape{};
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu,
                createBuffer(
                    *state.m_device, std::max<u64>(1u, shapes.size()) * sizeof(GpuStaticShape), sizeof(GpuStaticShape),
                    shapes.empty() ? &empty_shape : shapes.data(), "PBMPM static shapes", replacement.m_shapes));
        }

        const u64 row_bytes = sizeof(ParticleWrite) + sizeof(ParticleReadonly);
        state.m_accounting.m_last_particle_upload_bytes = particles.size() * row_bytes;
        state.m_accounting.m_last_particle_copy_bytes = reuse_rows ? 0u : static_cast<u64>(old_count) * row_bytes;
        if (not append or (resident_append and particles.empty())) {
            state.m_replacement = std::move(replacement);
            return {};
        }

        // Finish all fallible local preparation before admitting a frozen GPU
        // cohort. Its old prefix stays resident; only the deterministic new
        // suffix crosses the CPU boundary.
        rhi::ComPtr<rhi::IBuffer> appended_upload_hot;
        rhi::ComPtr<rhi::IBuffer> appended_upload_cold;
        if (not particles.empty()) {
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, createBuffer(
                               *state.m_device, particles.size() * sizeof(ParticleWrite), sizeof(ParticleWrite),
                               hot_rows.data(), "PBMPM appended hot rows", appended_upload_hot));
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, createBuffer(
                               *state.m_device, particles.size() * sizeof(ParticleReadonly), sizeof(ParticleReadonly),
                               cold_rows.data(), "PBMPM appended cold rows", appended_upload_cold));
        }

        rhi::ComPtr<rhi::ICommandEncoder> encoder;
        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, state.m_queue->createCommandEncoder(encoder.writeRef()));
        auto *const hot_destination = replacement.m_committed_hot.get();
        auto *const cold_destination = replacement.m_committed_cold.get();
        encoder->setBufferState(hot_destination, rhi::ResourceState::CopyDestination);
        encoder->setBufferState(cold_destination, rhi::ResourceState::CopyDestination);
        const u64 old_hot_bytes = static_cast<u64>(old_count) * sizeof(ParticleWrite);
        const u64 old_cold_bytes = static_cast<u64>(old_count) * sizeof(ParticleReadonly);
        if (not reuse_rows and old_hot_bytes != 0u) {
            encoder->setBufferState(state.m_particles.m_committed_hot, rhi::ResourceState::CopySource);
            encoder->setBufferState(state.m_particles.m_committed_cold, rhi::ResourceState::CopySource);
            encoder->copyBuffer(hot_destination, 0u, state.m_particles.m_committed_hot, 0u, old_hot_bytes);
            encoder->copyBuffer(cold_destination, 0u, state.m_particles.m_committed_cold, 0u, old_cold_bytes);
        }

        if (not particles.empty()) {
            encoder->setBufferState(appended_upload_hot, rhi::ResourceState::CopySource);
            encoder->setBufferState(appended_upload_cold, rhi::ResourceState::CopySource);
            encoder->copyBuffer(
                hot_destination, old_hot_bytes, appended_upload_hot, 0u, particles.size() * sizeof(ParticleWrite));
            encoder->copyBuffer(
                cold_destination, old_cold_bytes, appended_upload_cold, 0u,
                particles.size() * sizeof(ParticleReadonly));
        }

        rhi::ComPtr<rhi::ICommandBuffer> prepared_commands;
        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, encoder->finish(prepared_commands.writeRef()));

        state.m_replacement = std::move(replacement);
        state.m_append_upload_hot = std::move(appended_upload_hot);
        state.m_append_upload_cold = std::move(appended_upload_cold);
        state.m_commands = std::move(prepared_commands);
        rhi::ICommandBuffer *commands[]{state.m_commands};
        rhi::IFence *fences[]{state.m_fence};
        state.m_replacement_signal = state.m_next_signal++;
        rhi::SubmitDesc submit{};
        submit.commandBuffers = commands;
        submit.commandBufferCount = 1u;
        submit.signalFences = fences;
        submit.signalFenceValues = &state.m_replacement_signal;
        submit.signalFenceCount = 1u;
        state.m_failure = {};
        state.m_inflight = true;
        if (const std::error_code error = make_error_code(state.m_queue->submit(submit))) {
            state.m_failure.m_cause = error;
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, error);
        }

        return {};
    }

    Expected<bool> GpuSolver::pollReplacement() {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            MatterGpu, m_state and m_state->m_replacement ? std::error_code{}
                                                          : std::make_error_code(std::errc::operation_not_permitted));
        State &state = *m_state;
        PPR_RETURN_UNEXPECTED_ON_FAIL(MatterGpu, state.m_failure.m_cause);
        if (state.m_replacement_signal == 0u) {
            return true;
        }

        u64 completed{};
        const std::error_code error = make_error_code(state.m_fence->getCurrentValue(&completed));
        if (error or completed == std::numeric_limits<u64>::max()) {
            state.m_failure.m_cause = error ? error : std::make_error_code(std::errc::no_such_device_or_address);
            PPR_RETURN_UNEXPECTED_ON_FAIL(MatterGpu, state.m_failure.m_cause);
        }

        if (completed < state.m_replacement_signal) {
            return false;
        }

        state.m_inflight = false;
        state.m_replacement_signal = 0u;
        state.m_append_upload_hot.setNull();
        state.m_append_upload_cold.setNull();
        state.m_commands.setNull();
        state.m_dispatch_roots.clear();
        return true;
    }

    std::error_code GpuSolver::cancelPreparedReplacement() {
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, not m_state or (m_state->m_pending_signal == 0u and
                                          m_state->m_snapshot_signal == 0u and
                                          not m_state->m_occupancy.m_lease)
                           ? std::error_code{}
                           : std::make_error_code(std::errc::device_or_resource_busy));
        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, drain());
        if (m_state) {
            m_state->m_replacement_signal = 0u;
            m_state->m_append_upload_hot.setNull();
            m_state->m_append_upload_cold.setNull();
            m_state->m_commands.setNull();
            m_state->m_replacement.reset();
            m_state->m_paused_union.reset();
            if (not m_state->m_terrain_patch_failed) {
                m_state->m_failure = {};
            }
        }

        return {};
    }

    void GpuSolver::publishReplacement() noexcept {
        PPR_ASSERT(m_state and not m_state->m_paused_union);
        publishReplacement_();
    }

    void GpuSolver::publishAppendInPlace(GpuOccupancyMap &previous) noexcept {
        PPR_ASSERT(
            m_state and
            m_state->m_paused_union and
            m_state->m_occupancy.m_source == previous.m_source and
            previous.m_words.size() == occupancyWords(previous.m_source.m_edge));
        State &state = *m_state;
        const auto &prepared = *state.m_paused_union;

        publishReplacement_();
        for (const u32 bin: prepared.m_birth_bins) {
            previous.m_words[bin >> 5u] |= 1u << (bin & 31u);
        }

        previous.m_source.m_count = state.m_particles.m_particle_count;
        previous.m_source.m_epoch = prepared.m_particle_epoch;
        previous.m_query_sequence = 0u;
        previous.m_provenance = EGpuOccupancyProvenance::paused_union;
        state.m_occupancy.m_source = previous.m_source;
        state.m_paused_union.reset();
    }

    void GpuSolver::publishReplacement_() noexcept {
        PPR_ASSERT(
            m_state and
            m_state->m_replacement.has_value() and
            not m_state->m_inflight and
            m_state->m_replacement_signal == 0u);
        State &state = *m_state;
        if (not state.m_replacement->m_sparse.m_state) {
            state.m_replacement->m_sparse = std::move(state.m_particles.m_sparse);
        }

        state.m_particles = std::move(*state.m_replacement);
        state.m_replacement.reset();
        state.m_profile.m_particle_count = state.m_particles.m_particle_count;
        state.m_profile.m_shape_count = state.m_particles.m_shape_count;
        state.m_boundaries.m_body_count = 0u;
        state.m_occupancy.m_source.reset();
        ++state.m_accounting.m_epoch;
        state.m_live_epoch->store(state.m_accounting.m_epoch, std::memory_order_release);
    }

    void GpuSolver::cancelReplacement() noexcept {
        PPR_ASSERT(not m_state or m_state->m_replacement_signal == 0u);
        if (m_state) {
            m_state->m_replacement.reset();
            m_state->m_paused_union.reset();
        }
    }

    // ------------------------------------------------------------------
    // queue-ordered patches to installed terrain
    // ------------------------------------------------------------------

    std::error_code GpuSolver::patchTerrain(
        const TerrainWordPatch mask_word_ranges, const TerrainWordPatch tile_word_ranges, const bool has_any_boundary) {
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, m_state ? std::error_code{} : std::make_error_code(std::errc::not_connected));
        State &state = *m_state;
        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, state.m_failure.m_cause);
        // A collected append may share the installed terrain. Keep both
        // inventory roles frozen while proving their common terrain patch.
        const bool append_collected = state.m_replacement and
                                      not state.m_inflight and
                                      state.m_replacement_signal == 0u and
                                      state.m_replacement->m_terrain_masks.get() ==
                                          state.m_particles.m_terrain_masks.get() and
                                      state.m_replacement->m_terrain_boundary_tiles.get() ==
                                          state.m_particles.m_terrain_boundary_tiles.get();
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, not busy() or append_collected ? std::error_code{}
                                                      : std::make_error_code(std::errc::device_or_resource_busy));

        GpuEnvironment &environment = state.m_particles.m_environment;
        const u32 boundary_flag = has_any_boundary ? 1u : 0u;
        if (mask_word_ranges.m_ranges.empty() and tile_word_ranges.m_ranges.empty()) {
            const bool valid = mask_word_ranges.m_words.empty() and
                               tile_word_ranges.m_words.empty() and
                               boundary_flag == environment.m_reserved;
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, valid ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
            return {};
        }

        if (state.m_terrain_patch_signal != 0u) {
            u64 completed{};
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, state.m_fence->getCurrentValue(&completed));
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, completed != std::numeric_limits<u64>::max()
                               ? std::error_code{}
                               : std::make_error_code(std::errc::no_such_device_or_address));

            state.retireTerrainPatch(completed);
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, state.m_terrain_patch_signal == 0u ? std::error_code{}
                                                              : std::make_error_code(std::errc::operation_in_progress));
        }

        const auto valid_ranges = [](const TerrainWordPatch patch, const u64 bits) {
            const u64 words = (bits + 31u) / 32u;
            u64 previous_end = 0u;
            std::size_t offset = 0u;
            for (const auto &range: patch.m_ranges) {
                const u64 first = range.m_first_word;
                if (range.m_count == 0u or
                    first < previous_end or
                    first >= words or
                    range.m_count > words - first or
                    range.m_count > patch.m_words.size() - offset)
                    return false;

                offset += range.m_count;
                previous_end = first + range.m_count;
                if (previous_end == words and (bits & 31u) != 0u and (patch.m_words[offset - 1u] >> (bits & 31u)) != 0u)
                    return false;
            }

            return offset == patch.m_words.size();
        };

        const u64 cells = static_cast<u64>(environment.m_terrain_width) * environment.m_terrain_height;
        const u64 tiles = static_cast<u64>((environment.m_terrain_width + 7u) / 8u) *
                          ((environment.m_terrain_height + 7u) / 8u);
        const bool valid = environment.m_has_terrain != 0u and
                           state.m_next_signal != std::numeric_limits<u64>::max() and
                           valid_ranges(mask_word_ranges, cells * 4u) and
                           valid_ranges(tile_word_ranges, tiles) and
                           (boundary_flag == environment.m_reserved or not tile_word_ranges.m_ranges.empty());
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, valid ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

        const hal::ProfileScope scope{"Matter.Gpu.PatchTerrain"};
        rhi::ComPtr<rhi::ICommandEncoder> encoder;
        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, state.m_queue->createCommandEncoder(encoder.writeRef()));
        const auto encode = [&](rhi::IBuffer *const buffer, const TerrainWordPatch patch) -> std::error_code {
            if (patch.m_ranges.empty())
                return {};

            std::size_t offset = 0u;
            encoder->setBufferState(buffer, rhi::ResourceState::CopyDestination);
            for (const auto &range: patch.m_ranges) {
                PPR_RETURN_ERROR_ON_FAIL(
                    MatterGpu, encoder->uploadBufferData(
                                   buffer, static_cast<u64>(range.m_first_word) * sizeof(u32),
                                   static_cast<u64>(range.m_count) * sizeof(u32), patch.m_words.data() + offset));
                offset += range.m_count;
            }

            encoder->setBufferState(buffer, rhi::ResourceState::ShaderResource);
            return {};
        };

        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, encode(state.m_particles.m_terrain_masks, mask_word_ranges));
        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, encode(state.m_particles.m_terrain_boundary_tiles, tile_word_ranges));
        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, encoder->finish(state.m_terrain_patch_commands.writeRef()));

        // The command keeps its upload staging alive until the same queue's
        // fence proves execution. No terrain role or particle epoch changes.
        state.m_terrain_patch_signal = state.m_next_signal++;
        rhi::ICommandBuffer *commands[]{state.m_terrain_patch_commands};
        rhi::IFence *fences[]{state.m_fence};
        rhi::SubmitDesc submit{};
        submit.commandBuffers = commands;
        submit.commandBufferCount = 1u;
        submit.signalFences = fences;
        submit.signalFenceValues = &state.m_terrain_patch_signal;
        submit.signalFenceCount = 1u;
        if (const auto error = make_error_code(state.m_queue->submit(submit))) {
            state.m_terrain_patch_failed = true;
            state.m_failure.m_cause = error;
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, error);
        }

        environment.m_reserved = boundary_flag;
        if (append_collected) {
            state.m_replacement->m_environment.m_reserved = boundary_flag;
        }

        return {};
    }

    Expected<bool> GpuSolver::pollTerrainPatch() {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            MatterGpu, m_state ? std::error_code{} : std::make_error_code(std::errc::not_connected));
        State &state = *m_state;
        PPR_RETURN_UNEXPECTED_ON_FAIL(MatterGpu, state.m_failure.m_cause);
        if (state.m_terrain_patch_signal == 0u) {
            return true;
        }

        u64 completed{};
        const auto error = make_error_code(state.m_fence->getCurrentValue(&completed));
        if (error or completed == std::numeric_limits<u64>::max()) {
            state.m_terrain_patch_failed = true;
            state.m_failure.m_cause = error ? error : std::make_error_code(std::errc::no_such_device_or_address);
            PPR_RETURN_UNEXPECTED_ON_FAIL(MatterGpu, state.m_failure.m_cause);
        }

        state.retireTerrainPatch(completed);
        return state.m_terrain_patch_signal == 0u;
    }

    void GpuSolver::publishTerrainEdit() noexcept {
        PPR_ASSERT(
            m_state and
            not busy() and
            m_state->m_terrain_patch_signal == 0u and
            m_state->m_accounting.m_epoch != std::numeric_limits<u64>::max());
        ++m_state->m_accounting.m_epoch;
        m_state->m_live_epoch->store(m_state->m_accounting.m_epoch, std::memory_order_release);
    }

    // ------------------------------------------------------------------
    // asynchronous working tick and completion proof
    // ------------------------------------------------------------------

    std::error_code GpuSolver::submitResidentTick(
        const u64 expected_epoch, const u32 substeps, const u32 iterations,
        const std::span<const GpuBodyBoundary> predicted_boundaries, const u32 body_count, const GpuRadialForce force) {
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu,
            m_state and not busy() ? std::error_code{} : std::make_error_code(std::errc::device_or_resource_busy));
        State &state = *m_state;
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu,
            expected_epoch == state.m_accounting.m_epoch and expected_epoch != std::numeric_limits<u64>::max()
                ? std::error_code{}
                : std::make_error_code(std::errc::state_not_recoverable));

        // Admission precedes every allocation, root and encoding: an unsupported
        // schedule has no representation, so it is refused rather than clamped.
        const bool admitted_schedule = isSupportedIterations(iterations);
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu,
            admitted_schedule and
                    substeps != 0u and
                    static_cast<u64>(substeps) * state.dispatchStride(iterations) <= std::numeric_limits<u32>::max() and
                    state.m_next_signal != std::numeric_limits<u64>::max()
                ? std::error_code{}
                : std::make_error_code(std::errc::invalid_argument));

        const bool finite_force = force.m_step_limit > 0.0f and
                                  force.m_step_limit <= kMaxTransport and
                                  force.m_gravity_scale >= 0.0f and
                                  force.m_gravity_scale <= 3.0f and
                                  force.m_viscosity_scale >= 0.0f and
                                  force.m_viscosity_scale <= 1.0f and
                                  std::isfinite(force.m_center_x) and
                                  std::isfinite(force.m_center_y) and
                                  std::isfinite(force.m_radius) and
                                  std::isfinite(force.m_acceleration);
        const bool enabled_force_valid =
            force.m_acceleration == 0.0f or
            (force.m_radius > 0.0f and
                force.m_center_x >= 0.0f and
                force.m_center_y >= 0.0f and
                force.m_center_x <= static_cast<float>(state.m_profile.m_grid_width) and
                force.m_center_y <= static_cast<float>(state.m_profile.m_grid_height) and
                force.m_radius <=
                    static_cast<float>(std::max(state.m_profile.m_grid_width, state.m_profile.m_grid_height)) and
                std::isfinite(force.m_acceleration * state.m_profile.m_delta_time * state.m_profile.m_delta_time));
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, finite_force and force.m_radius >= 0.0f and enabled_force_valid
                           ? std::error_code{}
                           : std::make_error_code(std::errc::invalid_argument));

        // The profile's derived operands are constants for the whole batch, so an
        // unusable domain is refused here instead of per particle or per operand.
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, validProfileDomain(state.m_profile) ? std::error_code{}
                                                           : std::make_error_code(std::errc::invalid_argument));

        const u64 boundary_rows = static_cast<u64>(body_count) * substeps;
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, boundary_rows == predicted_boundaries.size() and boundary_rows <= std::numeric_limits<u32>::max()
                           ? std::error_code{}
                           : std::make_error_code(std::errc::invalid_argument));
        for (const GpuBodyBoundary &boundary: predicted_boundaries) {
            const auto &shape = boundary.m_shape;
            const bool valid = (shape.m_shape == EStaticShape::box or shape.m_shape == EStaticShape::circle) and
                               std::isfinite(shape.m_position_x) and
                               std::isfinite(shape.m_position_y) and
                               std::isfinite(shape.m_rotation_degrees) and
                               std::isfinite(shape.m_half_size_x) and
                               std::isfinite(shape.m_half_size_y) and
                               std::isfinite(shape.m_radius) and
                               shape.m_half_size_x >= 0.0f and
                               shape.m_half_size_y >= 0.0f and
                               shape.m_radius >= 0.0f and
                               std::isfinite(boundary.m_com_x) and
                               std::isfinite(boundary.m_com_y) and
                               std::isfinite(boundary.m_velocity_x) and
                               std::isfinite(boundary.m_velocity_y) and
                               std::isfinite(boundary.m_angular_velocity);
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, valid ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        }

        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, state.ensureBoundaries(static_cast<u32>(boundary_rows)));
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, state.m_particles.m_sparse.canAdmit(state.m_profile.m_particle_count)
                           ? std::error_code{}
                           : std::make_error_code(std::errc::value_too_large));

        // The previous tick has retired. Gather initializes ten words per
        // row; only the 32-word diagnostic header requires a clear.
        if (state.m_contact_kernel.m_pipeline) {
            const u64 bytes = 128u + 40ull * state.m_profile.m_particle_count;
            if (not state.m_contact_rows or state.m_contact_rows->getDesc().size < bytes) {
                rhi::ComPtr<rhi::IBuffer> rows;
                PPR_RETURN_ERROR_ON_FAIL(
                    MatterGpu, createBuffer(*state.m_device, bytes, 4u, nullptr, "PBMPM contact rows", rows));
                state.m_contact_rows = std::move(rows);
            }
        }

        state.m_iterations = iterations;
        const u32 stride = state.dispatchStride(iterations);
        Array<rhi::ComPtr<rhi::IShaderObject>> dispatch_roots;
        dispatch_roots.resize(static_cast<std::size_t>(substeps) * stride);

        for (std::size_t index = 0u; index < dispatch_roots.size(); ++index) {
            // Roots are substep-major and stage-minor, matching the encode order.
            const u32 stage = static_cast<u32>(index % stride);
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, state.m_device->createRootShaderObject(
                               state.stageKernel(stage).m_program, dispatch_roots[index].writeRef()));
        }

        // Every fused dispatch owns immutable stage/selector/body-base constants.
        state.m_dispatch_roots = std::move(dispatch_roots);
        PPR_ASSERT(state.m_dispatch_roots.size() == static_cast<std::size_t>(substeps) * stride);

        state.m_boundaries.m_body_count = body_count;
        state.m_accounting.m_substeps = substeps;

        const hal::ProfileScope scope{"Matter.Gpu.EncodeTick"};
        rhi::ComPtr<rhi::ICommandEncoder> encoder;
        if (const auto error = make_error_code(state.m_queue->createCommandEncoder(encoder.writeRef()))) {
            state.m_dispatch_roots.clear();
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, error);
        }

        auto *const timing = state.m_timing.get();

        auto encode_error = [&]() -> std::error_code {
            {
                encoder->pushDebugGroup("PBMPM.Tick", {});
                PPR_DEFER {
                    encoder->popDebugGroup();
                };

                if (timing) {
                    if (timing->m_pending.m_signal != 0u and not timing->m_error) {
                        u64 completed{};
                        const auto before = timing->m_clock->now();
                        const auto error = make_error_code(state.m_fence->getCurrentValue(&completed));
                        const auto after = timing->m_clock->now();
                        if (error or completed == std::numeric_limits<u64>::max())
                            timing->fail(error ? error : std::make_error_code(std::errc::no_such_device_or_address));
                        else {
                            timing->observePoll(before, after, completed);
                            timing->collect(completed);
                        }
                    }

                    timing->begin(*encoder, expected_epoch, substeps, iterations, state.m_profile.m_particle_count);
                }

                const u64 live_hot_bytes = static_cast<u64>(state.m_profile.m_particle_count) * sizeof(ParticleWrite);
                const u64 live_cold_bytes = static_cast<u64>(state.m_profile.m_particle_count) *
                                            sizeof(ParticleReadonly);
                if (live_hot_bytes != 0u) {
                    encoder->setBufferState(state.m_particles.m_committed_hot, rhi::ResourceState::CopySource);
                    encoder->setBufferState(state.m_particles.m_committed_cold, rhi::ResourceState::CopySource);
                    encoder->setBufferState(state.m_particles.m_working_hot, rhi::ResourceState::CopyDestination);
                    encoder->setBufferState(state.m_particles.m_working_cold, rhi::ResourceState::CopyDestination);
                    encoder->copyBuffer(
                        state.m_particles.m_working_hot, 0u, state.m_particles.m_committed_hot, 0u, live_hot_bytes);
                    encoder->copyBuffer(
                        state.m_particles.m_working_cold, 0u, state.m_particles.m_committed_cold, 0u, live_cold_bytes);
                }

                state.m_accounting.m_last_particle_upload_bytes = 0u;
                state.m_accounting.m_last_particle_copy_bytes = live_hot_bytes + live_cold_bytes;
                if (timing)
                    timing->mark(*encoder);

                encoder->setBufferState(state.m_particles.m_working_hot, rhi::ResourceState::UnorderedAccess);
                // The cold row is only ever read by the kernels, so it holds a
                // shader-resource state rather than the hot row's unordered access.
                encoder->setBufferState(state.m_particles.m_working_cold, rhi::ResourceState::ShaderResource);
                encoder->setBufferState(state.m_particles.m_properties, rhi::ResourceState::ShaderResource);
                encoder->setBufferState(state.m_particles.m_shapes, rhi::ResourceState::ShaderResource);
                if (state.m_particles.m_terrain_masks) {
                    encoder->setBufferState(state.m_particles.m_terrain_masks, rhi::ResourceState::ShaderResource);
                    encoder->setBufferState(
                        state.m_particles.m_terrain_boundary_tiles, rhi::ResourceState::ShaderResource);
                }

                encoder->setBufferState(state.m_contour_words, rhi::ResourceState::ShaderResource);
                encoder->setBufferState(state.m_empty_terrain, rhi::ResourceState::ShaderResource);
                if (not predicted_boundaries.empty()) {
                    encoder->setBufferState(state.m_boundaries.m_bodies, rhi::ResourceState::CopyDestination);
                    PPR_RETURN_ERROR_ON_FAIL(
                        MatterGpu, encoder->uploadBufferData(
                                       state.m_boundaries.m_bodies, 0u, predicted_boundaries.size_bytes(),
                                       predicted_boundaries.data()));
                }

                encoder->setBufferState(state.m_boundaries.m_bodies, rhi::ResourceState::ShaderResource);
                PPR_RETURN_ERROR_ON_FAIL(MatterGpu, state.m_particles.m_sparse.beginTick(*encoder, substeps));
                state.m_sparse_encoding_open = true;
                if (state.m_contact_rows) {
                    encoder->setBufferState(state.m_contact_rows, rhi::ResourceState::UnorderedAccess);
                    encoder->clearBuffer(state.m_contact_rows, rhi::BufferRange{0u, 128u});
                    encoder->globalBarrier();
                }

                if (timing)
                    timing->mark(*encoder);

                // Ping-pong bookkeeping, owned here rather than inferred from stage
                // parity: a side name plus the generation its payload was written
                // with. A tick starts logically empty, so no side is readable.
                bool source_a = true;
                u32 source_generation = 0u;

                for (u32 substep = 0u; substep < substeps; ++substep) {
                    encoder->pushDebugGroup("PBMPM.Substep", {});
                    PPR_DEFER {
                        encoder->popDebugGroup();
                    };

                    state.m_substep = substep;
                    {
                        encoder->pushDebugGroup("PBMPM.Sparse.Discovery", {});
                        PPR_DEFER {
                            encoder->popDebugGroup();
                        };

                        // The first stage writes the side opposite the one the
                        // schedule finished on, so only that side's page set is
                        // republished and the side just read keeps its index.
                        PPR_RETURN_ERROR_ON_FAIL(
                            MatterGpu,
                            state.m_particles.m_sparse.discover(
                                *encoder, *state.m_particles.m_working_hot, *state.m_particles.m_working_cold,
                                state.m_profile, not source_a, state.m_dispatch_roots));
                        state.m_accounting.m_dispatches += SparseGridStorage::kDiscoveryDispatchCount;
                        if (timing)
                            timing->mark(*encoder);
                    }

                    for (u32 stage = 0u; stage < iterations; ++stage) {
                        const bool destination_a = not source_a;
                        PPR_RETURN_ERROR_ON_FAIL(
                            MatterGpu, state.m_particles.m_sparse.initializeDestination(
                                           *encoder, destination_a, state.m_dispatch_roots));
                        ++state.m_accounting.m_dispatches;
                        if (timing)
                            timing->mark(*encoder);

                        std::array<char, 24u> label{};
                        *std::format_to_n(label.data(), label.size() - 1u, "PBMPM.Fused{}", stage).out = '\0';
                        encoder->pushDebugGroup(label.data(), {});
                        PPR_DEFER {
                            encoder->popDebugGroup();
                        };

                        PPR_RETURN_ERROR_ON_FAIL(
                            MatterGpu, state.bindAndDispatch(*encoder, stage, destination_a, source_generation, force));

                        if (stage + 1u == iterations and state.m_contact_kernel.m_pipeline) {
                            constexpr std::array labels{"Contact.Pairs", "Contact.Consume", "Contact.Verify"};
                            for (u32 part = 0u; part < labels.size(); ++part) {
                                encoder->pushDebugGroup(labels[part], {});
                                PPR_DEFER {
                                    encoder->popDebugGroup();
                                };

                                PPR_RETURN_ERROR_ON_FAIL(
                                    MatterGpu,
                                    state.bindAndDispatch(
                                        *encoder, stage + part + 1u, destination_a, source_generation, force));
                            }
                        }

                        if (timing)
                            timing->mark(*encoder);

                        // The next stage reads the side this stage wrote, at this
                        // substep's write generation.
                        source_a = destination_a;
                        source_generation = state.m_particles.m_sparse.constants().m_generation;
                    }
                }

                {
                    encoder->pushDebugGroup("PBMPM.StatusCopy", {});
                    PPR_DEFER {
                        encoder->popDebugGroup();
                    };

                    encoder->setBufferState(
                        state.m_particles.m_sparse.buffers().m_errors, rhi::ResourceState::CopySource);
                    encoder->setBufferState(state.m_particles.m_readback, rhi::ResourceState::CopyDestination);
                    encoder->copyBuffer(
                        state.m_particles.m_readback, 0u, state.m_particles.m_sparse.buffers().m_errors, 0u,
                        state.m_particles.m_sparse.buffers().m_errors->getDesc().size);
                    if (state.m_contact_rows) {
                        encoder->setBufferState(state.m_contact_rows, rhi::ResourceState::CopySource);
                        encoder->copyBuffer(
                            state.m_particles.m_readback, state.m_particles.m_sparse.buffers().m_errors->getDesc().size,
                            state.m_contact_rows, 0u, 128u);
                    }

                    if (timing)
                        timing->mark(*encoder);
                }
            } // All debug groups close before finishing the encoder.

            {
                const hal::ProfileScope finish_scope{"Matter.Gpu.FinishCommands"};
                PPR_RETURN_ERROR_ON_FAIL(MatterGpu, encoder->finish(state.m_commands.writeRef()));
            }

            return {};
        }();
        if (encode_error) {
            // No queue handoff occurred: destroy recording references before
            // classifying this as definite abandonment, never as execution.
            encoder.setNull();
            state.m_commands.setNull();
            if (state.m_sparse_encoding_open) {
                const auto settlement = state.m_particles.m_sparse.settleEncoding(
                    SparseEncodingDisposition::not_submitted);
                if (not settlement)
                    state.m_sparse_encoding_open = false;
                PPR_RETAIN_ERROR_ON_FAIL(MatterGpu, encode_error, settlement);
            }

            if (not state.m_sparse_encoding_open)
                state.m_dispatch_roots.clear();

            if (timing)
                timing->m_recording = false;
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, encode_error);
        }

        rhi::ICommandBuffer *commands[]{state.m_commands};
        rhi::IFence *fences[]{state.m_fence};
        state.m_pending_signal = state.m_next_signal++;
        rhi::SubmitDesc submit{};
        submit.commandBuffers = commands;
        submit.commandBufferCount = 1u;
        submit.signalFences = fences;
        submit.signalFenceValues = &state.m_pending_signal;
        submit.signalFenceCount = 1u;
        state.m_failure = {};
        // Even an unsuccessful submit may have handed work to the device.
        state.m_inflight = true;

        const bool observed = timing and timing->m_recording;
        if (observed) {
            PPR_ASSERT(timing->m_written == timing->m_expected);
            timing->m_pending.m_signal = state.m_pending_signal;
            timing->m_pending.m_submit_begin = timing->m_clock->now();
        }

        {
            const hal::ProfileScope submit_scope{"Matter.Gpu.SubmitCommands"};
            const auto error = make_error_code(state.m_queue->submit(submit));
            if (observed) {
                timing->m_pending.m_submit_end = timing->m_clock->now();
                timing->m_recording = false;
                if (error)
                    timing->fail(error); // Retain the possibly submitted query range.
            }

            if (error) {
                state.m_failure.m_cause = error;
                PPR_RETURN_ERROR_ON_FAIL(MatterGpu, error);
            }
        }

        return {};
    }

    Expected<GpuTickOutcome> GpuSolver::pollTick() {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            MatterGpu, m_state and m_state->m_pending_signal != 0u
                           ? std::error_code{}
                           : std::make_error_code(std::errc::operation_not_permitted));
        State &state = *m_state;
        PPR_RETURN_UNEXPECTED_ON_FAIL(MatterGpu, state.m_failure.m_cause);
        if (state.m_complete)
            return GpuTickOutcome{EGpuTickVerdict::complete};

        u64 completed{};
        auto *const timing = state.m_timing.get();
        const auto poll_begin = timing and not timing->m_error ? timing->m_clock->now() : TimePoint{};
        if (const std::error_code error = make_error_code(state.m_fence->getCurrentValue(&completed))) {
            if (timing)
                timing->fail(error);

            state.m_failure.m_cause = error;
            PPR_RETURN_UNEXPECTED_ON_FAIL(MatterGpu, error);
        }

        if (completed == std::numeric_limits<u64>::max()) {
            if (timing)
                timing->fail(std::make_error_code(std::errc::no_such_device_or_address));

            state.m_failure.m_cause = std::make_error_code(std::errc::no_such_device_or_address);
            PPR_RETURN_UNEXPECTED_ON_FAIL(MatterGpu, state.m_failure.m_cause);
        }

        if (timing and not timing->m_error) {
            timing->observePoll(poll_begin, timing->m_clock->now(), completed);
            timing->collect(completed);
        }

        state.retireTerrainPatch(completed);
        if (completed < state.m_pending_signal)
            return GpuTickOutcome{EGpuTickVerdict::pending};

        const hal::ProfileScope scope{"Matter.Gpu.CollectTick"};
        if (state.m_sparse_encoding_open) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                MatterGpu, state.m_particles.m_sparse.settleEncoding(SparseEncodingDisposition::executed));
            state.m_sparse_encoding_open = false;
        }
        state.m_inflight = false;

        void *mapped{};
        const std::error_code map_error = state.m_injected_collection_error
                                              ? state.m_injected_collection_error
                                              : make_error_code(state.m_device->mapBuffer(
                                                    state.m_particles.m_readback, rhi::CpuAccessMode::Read, &mapped));
        if (map_error) {
            state.m_failure.m_cause = map_error;
            PPR_RETURN_UNEXPECTED_ON_FAIL(MatterGpu, map_error);
        }

        state.m_readback_mapped = true;
        std::array<u32, 6u> errors{};
        std::memcpy(errors.data(), mapped, kErrorBytes);
        const u64 error_bytes = state.m_particles.m_sparse.buffers().m_errors->getDesc().size;
        std::array<u32, 25u> operands;
        const bool capture = error_bytes == kErrorBytes + sizeof(operands) and not state.m_injected_verdict;
        if (capture)
            std::memcpy(operands.data(), static_cast<const std::byte *>(mapped) + kErrorBytes, sizeof(operands));

        if (state.m_injected_verdict)
            errors = *state.m_injected_verdict;

        std::array<u32, 32u> contact{};
        if (state.m_contact_rows) {
            std::memcpy(contact.data(), static_cast<const std::byte *>(mapped) + error_bytes, sizeof(contact));
        }

        if (const std::error_code error = make_error_code(state.m_device->unmapBuffer(state.m_particles.m_readback))) {
            state.m_failure.m_cause = error;
            PPR_RETURN_UNEXPECTED_ON_FAIL(MatterGpu, error);
        }

        state.m_readback_mapped = false;
        state.m_accounting.m_last_readback_bytes = error_bytes + (state.m_contact_rows ? sizeof(contact) : 0u);
        if (contact[24] != 0u) {
            PPR_LOG(
                MatterGpu, info, "Contact endpoint exceeded free-flight budget",
                {{"signal", state.m_pending_signal}, {"count", contact[24]},
                    {"max_cells", std::bit_cast<float>(contact[25])}});
        }

        if (state.m_contact_rows and errors[3] == 17u) {
            PPR_LOG(
                MatterGpu, error, "Contact swept crossing",
                {{"row", errors[4]}, {"other", errors[2]}, {"closest", std::bit_cast<float>(contact[26])},
                    {"cutoff", std::bit_cast<float>(contact[27])}, {"resolution", std::bit_cast<float>(contact[28])},
                    {"order_dot", std::bit_cast<float>(contact[29])}});
        }

        if (state.m_contact_rows and errors[3] == 18u) {
            PPR_LOG(
                MatterGpu, error, "Contact relative excursion exceeded search margin",
                {{"row", errors[4]}, {"other", errors[2]}, {"dx", std::bit_cast<float>(contact[10])},
                    {"dy", std::bit_cast<float>(contact[11])}});
        }

        state.m_failure.m_flags = errors[0];
        state.m_failure.m_claimed = errors[1];
        if (errors[1] != 0u) {
            state.m_failure.m_node = errors[2];
            state.m_failure.m_field = errors[3];
            state.m_failure.m_particle = errors[4];
            state.m_failure.m_body = errors[5];
        }

        state.m_valid = errors[0] == 0u;
        if (not state.m_valid) {
            const bool recoverable_position = errors[0] == kTerrainResolutionFlag and
                                              errors[1] != 0u and
                                              errors[3] == kTerrainFinalPositionField;

            // A non-certified final transport position keeps the bounded recovery
            // path in the shader and is the only verdict the host may recover: the
            // caller discards this working batch, so the committed epoch and the
            // publication identity never move. The cause stays empty because this
            // is a verdict, not a failure; every other flag, and every other 256
            // field, remains fatal exactly as today.
            if (recoverable_position)
                return GpuTickOutcome{EGpuTickVerdict::rejected_terrain_position};

            state.m_failure.m_cause = std::make_error_code(std::errc::result_out_of_range);

            if (capture and operands[0u] == 1u) {
                const auto value = [&](const std::size_t index) { return std::bit_cast<float>(operands[1u + index]); };

                PPR_LOG_RAW(
                    MatterGpu, error,
                    std::format(
                        "Calibrated return rejection field={} particle_row={} sigma=({:.9g},{:.9g}) "
                        "t={:.9g} dev=({:.9g},{:.9g}) n={:.9g} phi={:.9g} C={:.9g} D={:.9g} c={:.9g} "
                        "ellipse_radicand={:.9g} projected=({:.9g},{:.9g}) H={:.9g} next_phi={:.9g} next_C={:.9g} "
                        "ellipse_ratio={:.9g} friction_denominator={:.9g} returned_t={:.9g} phi_increment={:.9g} "
                        "shear_edge={:.9g} strength_phi={:.9g} void_fraction={:.9g} update_history={:.9g} "
                        "(unreached operands are NaN)",
                        errors[3], errors[4], value(0u), value(1u), value(2u), value(3u), value(4u), value(5u),
                        value(6u), value(7u), value(8u), value(9u), value(10u), value(11u), value(12u), value(13u),
                        value(14u), value(15u), value(16u), value(17u), value(18u), value(19u), value(20u), value(21u),
                        value(22u), value(23u)),
                    {{"field", errors[3]}, {"particle_row", errors[4]}, {"sigma_x", value(0u)}, {"sigma_y", value(1u)},
                        {"t", value(2u)}, {"dev_x", value(3u)}, {"dev_y", value(4u)}, {"n", value(5u)},
                        {"phi", value(6u)}, {"C", value(7u)}, {"D", value(8u)}, {"c", value(9u)},
                        {"ellipse_radicand", value(10u)}, {"projected_x", value(11u)}, {"projected_y", value(12u)},
                        {"H", value(13u)}, {"next_phi", value(14u)}, {"next_C", value(15u)},
                        {"ellipse_ratio", value(16u)}, {"friction_denominator", value(17u)}, {"returned_t", value(18u)},
                        {"phi_increment", value(19u)}, {"shear_edge", value(20u)}, {"strength_phi", value(21u)},
                        {"void_fraction", value(22u)}, {"update_history", value(23u)}});
            }

            PPR_LOG(
                MatterGpu, error, "GPU tick candidate rejected",
                {
                    {"flags", errors[0]},
                    {"claimed", errors[1]},
                    {"node", errors[2]},
                    {"field", errors[3]},
                    {"particle_row", errors[4]},
                    {"body", errors[5]},
                    {"property_table_rows", state.m_particles.m_property_rows.size()},
                    {"epoch", state.m_accounting.m_epoch},
                    {"particle_count", state.m_profile.m_particle_count},
                    {"grid_width", state.m_profile.m_grid_width},
                    {"grid_height", state.m_profile.m_grid_height},
                    {"fixed_point_multiplier", state.m_profile.m_fixed_point_multiplier},
                });

            PPR_RETURN_UNEXPECTED_ON_FAIL(MatterGpu, state.m_failure.m_cause);
        }

        state.m_complete = true;
        return GpuTickOutcome{EGpuTickVerdict::complete};
    }

    void GpuSolver::publishTick() noexcept {
        PPR_ASSERT(
            m_state and
            m_state->m_complete and
            m_state->m_valid and
            not m_state->m_inflight and
            not m_state->m_sparse_encoding_open);
        State &state = *m_state;
        std::swap(state.m_particles.m_committed_hot, state.m_particles.m_working_hot);
        std::swap(state.m_particles.m_committed_cold, state.m_particles.m_working_cold);
        state.m_occupancy.m_source.reset();
        ++state.m_accounting.m_epoch;
        state.m_live_epoch->store(state.m_accounting.m_epoch, std::memory_order_release);

        state.m_complete = false;
        state.m_valid = false;
        state.m_pending_signal = 0u;
        state.m_commands.setNull();
        state.m_dispatch_roots.clear();
    }

    std::error_code GpuSolver::discardTick() {
        PPR_ASSERT(m_state and not m_state->m_inflight);
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, m_state->m_snapshot_signal == 0u and not m_state->m_sparse_encoding_open
                           ? std::error_code{}
                           : std::make_error_code(std::errc::device_or_resource_busy));

        if (m_state->m_readback_mapped) {
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, m_state->m_device->unmapBuffer(m_state->m_particles.m_readback));
            m_state->m_readback_mapped = false;
        }

        m_state->m_complete = false;
        m_state->m_valid = false;
        m_state->m_pending_signal = 0u;
        m_state->m_commands.setNull();
        m_state->m_dispatch_roots.clear();
        return {};
    }

    // ------------------------------------------------------------------
    // exact committed occupancy and query lease
    // ------------------------------------------------------------------

    std::error_code GpuSolver::bindOccupancySource(const u64 expected_epoch, const GpuOccupancySource &source) {
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu,
            m_state and not busy() ? std::error_code{} : std::make_error_code(std::errc::device_or_resource_busy));
        State &state = *m_state;
        const auto &bound = state.m_occupancy.m_source;
        const u64 cells = static_cast<u64>(source.m_edge) * source.m_edge;
        const bool valid = expected_epoch == state.m_accounting.m_epoch and
                           source.m_count == state.m_particles.m_particle_count and
                           source.m_owner_id != 0u and
                           source.m_world != 0u and
                           cells != 0u and
                           cells <= std::numeric_limits<u32>::max() and
                           std::isfinite(source.m_origin_x) and
                           std::isfinite(source.m_origin_y) and
                           (not bound or *bound == source);
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, valid ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

        state.m_occupancy.m_source = source;
        return {};
    }

    std::error_code GpuSolver::beginOccupancy(const GpuOccupancyTicket &ticket) {
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu,
            m_state and not busy() ? std::error_code{} : std::make_error_code(std::errc::device_or_resource_busy));
        State &state = *m_state;
        auto &occupancy = state.m_occupancy;
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, occupancy.m_source and *occupancy.m_source == ticket.m_source and ticket.m_sequence != 0u
                           ? std::error_code{}
                           : std::make_error_code(std::errc::invalid_argument));

        const auto &source = *occupancy.m_source;
        if (source.m_count == 0u) {
            occupancy.m_lease = ticket;
            state.m_accounting.m_last_occupancy_copy_bytes = 0u;
            return {};
        }

        const u64 live_bytes = sizeof(GpuOccupancyStatus) + occupancyWords(source.m_edge) * sizeof(u32);
        const u32 groups = (source.m_count - 1u) / kOccupancyGroup + 1u;
        const auto &limits = state.m_device->getInfo().limits;
        const bool supported = live_bytes <= limits.maxBufferSize and
                               kOccupancyGroup <= limits.maxComputeThreadsPerGroup and
                               kOccupancyGroup <= limits.maxComputeThreadGroupSize[0] and
                               groups <= limits.maxComputeDispatchThreadGroups[0] and
                               state.m_next_signal != std::numeric_limits<u64>::max();
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, supported ? std::error_code{} : std::make_error_code(std::errc::value_too_large));

        const hal::ProfileScope scope{"Matter.Gpu.OccupancySubmit"};
        if (not occupancy.m_kernel.m_pipeline) {
            PPR_RETURN_ERROR_ON_FAIL(
                MatterGpu, createOccupancyKernel(*state.m_device, *state.m_shaders, occupancy.m_kernel));
        }

        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, ensureOccupancyBuffers(*state.m_device, occupancy, live_bytes));

        rhi::ComPtr<rhi::IShaderObject> root;
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, state.m_device->createRootShaderObject(occupancy.m_kernel.m_program, root.writeRef()));
        const rhi::ShaderCursor cursor{root};
        const std::array ids{source.m_owner_id, source.m_world, source.m_epoch, ticket.m_sequence};
        OccupancyConstants constants{{}, source.m_count, source.m_edge, source.m_origin_x, source.m_origin_y};
        for (u32 index = 0u; index < ids.size(); ++index) {
            constants.m_identity[index * 2u] = static_cast<u32>(ids[index]);
            constants.m_identity[index * 2u + 1u] = static_cast<u32>(ids[index] >> 32u);
        }

        rhi::ShaderCursor parameters{};
        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, cursor["g_occupancy"].getDereferenced(parameters));
        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, parameters.setData(&constants, sizeof(constants)));

        auto *const hot = state.m_particles.m_committed_hot.get();
        auto *const result = occupancy.m_result.get();
        const rhi::BufferRange live_rows{0u, static_cast<u64>(source.m_count) * sizeof(ParticleWrite)};
        const rhi::BufferRange live_result{0u, live_bytes};
        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, cursor["g_hot"].setBinding(rhi::Binding(hot, live_rows)));
        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, cursor["g_result"].setBinding(rhi::Binding(result, live_result)));

        rhi::ComPtr<rhi::ICommandEncoder> encoder;
        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, state.m_queue->createCommandEncoder(encoder.writeRef()));
        encoder->setBufferState(hot, rhi::ResourceState::ShaderResource);
        encoder->setBufferState(result, rhi::ResourceState::UnorderedAccess);
        encoder->clearBuffer(result, fullRange(result));
        // Vulkan uses a transfer fill for clearBuffer. Restore UAV state and
        // order the clear on both transfer-fill and native-UAV-clear backends.
        encoder->setBufferState(result, rhi::ResourceState::UnorderedAccess);
        encoder->globalBarrier();

        auto *const pass = encoder->beginComputePass();
        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, pass ? std::error_code{} : std::make_error_code(std::errc::io_error));
        pass->bindPipeline(occupancy.m_kernel.m_pipeline, root);
        pass->dispatchCompute(groups, 1u, 1u);
        pass->end();

        encoder->setBufferState(result, rhi::ResourceState::CopySource);
        encoder->setBufferState(occupancy.m_readback, rhi::ResourceState::CopyDestination);
        encoder->copyBuffer(occupancy.m_readback, 0u, result, 0u, live_bytes);
        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, encoder->finish(state.m_commands.writeRef()));

        occupancy.m_root = std::move(root);
        occupancy.m_lease = ticket;
        occupancy.m_signal = state.m_next_signal++;
        state.m_failure = {};
        state.m_inflight = true;

        rhi::ICommandBuffer *commands[]{state.m_commands};
        rhi::IFence *fences[]{state.m_fence};
        rhi::SubmitDesc submit{};
        submit.commandBuffers = commands;
        submit.commandBufferCount = 1u;
        submit.signalFences = fences;
        submit.signalFenceValues = &occupancy.m_signal;
        submit.signalFenceCount = 1u;
        if (const auto error = make_error_code(state.m_queue->submit(submit))) {
            state.m_failure.m_cause = error;
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, error);
        }

        ++state.m_accounting.m_occupancy_dispatches;
        state.m_accounting.m_last_occupancy_copy_bytes = live_bytes;
        return {};
    }

    Expected<GpuOccupancyPoll> GpuSolver::pollOccupancy(const std::optional<GpuOccupancyTicket> live_ticket) {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            MatterGpu, m_state and m_state->m_occupancy.m_lease
                           ? std::error_code{}
                           : std::make_error_code(std::errc::operation_not_permitted));
        State &state = *m_state;
        auto &occupancy = state.m_occupancy;
        PPR_RETURN_UNEXPECTED_ON_FAIL(MatterGpu, state.m_failure.m_cause);
        if (occupancy.m_signal != 0u) {
            u64 completed{};
            PPR_RETURN_UNEXPECTED_ON_FAIL(MatterGpu, state.m_fence->getCurrentValue(&completed));
            PPR_RETURN_UNEXPECTED_ON_FAIL(
                MatterGpu, completed != std::numeric_limits<u64>::max()
                               ? std::error_code{}
                               : std::make_error_code(std::errc::no_such_device_or_address));
            if (completed < occupancy.m_signal) {
                return GpuOccupancyPoll{};
            }

            state.m_inflight = false;
        }

        const auto unmap = [&]() -> std::error_code {
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, state.m_device->unmapBuffer(occupancy.m_readback));
            occupancy.m_readback_mapped = false;
            return {};
        };
        if (occupancy.m_readback_mapped) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(MatterGpu, unmap());
        }

        const auto retire = [&]() {
            occupancy.m_lease.reset();
            occupancy.m_injected_status.reset();
            occupancy.m_signal = 0u;
            occupancy.m_root.setNull();
            state.m_commands.setNull();
        };
        if (live_ticket != occupancy.m_lease) {
            retire();
            return GpuOccupancyPoll{.m_verdict = EGpuOccupancyVerdict::stale};
        }

        const auto &expected = live_ticket->m_source;
        GpuOccupancyMap map;
        map.m_words.resize(occupancyWords(expected.m_edge), 0u);
        if (expected.m_count == 0u) {
            map.m_source = expected;
            map.m_provenance = EGpuOccupancyProvenance::validated_cpu;
            retire();
            return GpuOccupancyPoll{std::move(map), EGpuOccupancyVerdict::ready};
        }

        const hal::ProfileScope scope{"Matter.Gpu.OccupancyCollect"};
        void *mapped{};
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            MatterGpu, state.m_device->mapBuffer(occupancy.m_readback, rhi::CpuAccessMode::Read, &mapped));
        occupancy.m_readback_mapped = true;

        GpuOccupancyStatus status{};
        std::memcpy(&status, mapped, sizeof(status));
        if (occupancy.m_injected_status) {
            status = *occupancy.m_injected_status;
        }

        const bool matches = status.m_owner_id == expected.m_owner_id and
                             status.m_world == expected.m_world and
                             status.m_epoch == expected.m_epoch and
                             status.m_query_sequence == live_ticket->m_sequence and
                             status.m_count == expected.m_count and
                             status.m_edge == expected.m_edge;
        const bool valid = status.m_error_bits == 0u and status.m_reserved_zero == 0u;
        if (matches and valid) {
            const auto *const bits = static_cast<const std::byte *>(mapped) + sizeof(status);
            std::memcpy(map.m_words.data(), bits, map.m_words.size() * sizeof(u32));
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(MatterGpu, unmap());
        retire();
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            MatterGpu, matches ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            MatterGpu, valid and occupancyPaddingZero(map.m_words, status.m_edge)
                           ? std::error_code{}
                           : std::make_error_code(std::errc::state_not_recoverable));

        map.m_source = {
            status.m_owner_id, status.m_world, status.m_epoch, status.m_count, status.m_edge, expected.m_origin_x,
            expected.m_origin_y};
        map.m_query_sequence = status.m_query_sequence;
        map.m_provenance = EGpuOccupancyProvenance::fresh_gpu;
        return GpuOccupancyPoll{std::move(map), EGpuOccupancyVerdict::ready};
    }

    // ------------------------------------------------------------------
    // committed inspection and safe teardown
    // ------------------------------------------------------------------

    std::error_code GpuSolver::beginSnapshot(const u64 expected_epoch) {
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu,
            m_state and not busy() ? std::error_code{} : std::make_error_code(std::errc::device_or_resource_busy));
        State &state = *m_state;
        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, expected_epoch == state.m_accounting.m_epoch
                           ? std::error_code{}
                           : std::make_error_code(std::errc::invalid_argument));

        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, state.m_next_signal != std::numeric_limits<u64>::max()
                           ? std::error_code{}
                           : std::make_error_code(std::errc::value_too_large));

        const hal::ProfileScope scope{"Matter.Gpu.SnapshotSubmit"};
        rhi::ComPtr<rhi::ICommandEncoder> encoder;
        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, state.m_queue->createCommandEncoder(encoder.writeRef()));
        const u64 live_hot_bytes = static_cast<u64>(state.m_profile.m_particle_count) * sizeof(ParticleWrite);
        const u64 live_cold_bytes = static_cast<u64>(state.m_profile.m_particle_count) * sizeof(ParticleReadonly);
        if (live_hot_bytes != 0u) {
            encoder->setBufferState(state.m_particles.m_committed_hot, rhi::ResourceState::CopySource);
            encoder->setBufferState(state.m_particles.m_committed_cold, rhi::ResourceState::CopySource);
            encoder->setBufferState(state.m_particles.m_readback, rhi::ResourceState::CopyDestination);
            encoder->copyBuffer(
                state.m_particles.m_readback, 0u, state.m_particles.m_committed_hot, 0u, live_hot_bytes);
            encoder->copyBuffer(
                state.m_particles.m_readback, live_hot_bytes, state.m_particles.m_committed_cold, 0u, live_cold_bytes);
        }

        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, encoder->finish(state.m_commands.writeRef()));

        rhi::ICommandBuffer *commands[]{state.m_commands};
        rhi::IFence *fences[]{state.m_fence};
        state.m_snapshot_signal = state.m_next_signal++;
        rhi::SubmitDesc submit{};
        submit.commandBuffers = commands;
        submit.commandBufferCount = 1u;
        submit.signalFences = fences;
        submit.signalFenceValues = &state.m_snapshot_signal;
        submit.signalFenceCount = 1u;
        state.m_failure = {};
        state.m_inflight = true;

        if (const std::error_code error = make_error_code(state.m_queue->submit(submit))) {
            state.m_failure.m_cause = error;
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, error);
        }

        return {};
    }

    Expected<std::optional<GpuSnapshot>> GpuSolver::pollSnapshot() {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            MatterGpu, m_state and m_state->m_snapshot_signal != 0u
                           ? std::error_code{}
                           : std::make_error_code(std::errc::operation_not_permitted));
        State &state = *m_state;
        PPR_RETURN_UNEXPECTED_ON_FAIL(MatterGpu, state.m_failure.m_cause);

        u64 completed{};
        const std::error_code fence_error = make_error_code(state.m_fence->getCurrentValue(&completed));
        if (fence_error or completed == std::numeric_limits<u64>::max()) {
            state.m_failure.m_cause = fence_error ? fence_error
                                                  : std::make_error_code(std::errc::no_such_device_or_address);
            PPR_RETURN_UNEXPECTED_ON_FAIL(MatterGpu, state.m_failure.m_cause);
        }

        if (completed < state.m_snapshot_signal) {
            return std::optional<GpuSnapshot>{};
        }

        const hal::ProfileScope scope{"Matter.Gpu.SnapshotCollect"};
        state.m_inflight = false;
        GpuSnapshot snapshot{};
        snapshot.m_epoch = state.m_accounting.m_epoch;
        snapshot.m_particles.resize(state.m_profile.m_particle_count);
        void *mapped{};
        const std::error_code map_error = state.m_injected_collection_error
                                              ? state.m_injected_collection_error
                                              : make_error_code(state.m_device->mapBuffer(
                                                    state.m_particles.m_readback, rhi::CpuAccessMode::Read, &mapped));
        if (map_error) {
            state.m_failure.m_cause = map_error;
            PPR_RETURN_UNEXPECTED_ON_FAIL(MatterGpu, map_error);
        }

        state.m_readback_mapped = true;
        const u64 hot_bytes = static_cast<u64>(snapshot.m_particles.size()) * sizeof(ParticleWrite);
        const u64 cold_bytes = static_cast<u64>(snapshot.m_particles.size()) * sizeof(ParticleReadonly);
        if (hot_bytes != 0u) {
            const auto *const hot = static_cast<const ParticleWrite *>(mapped);
            const auto *const cold = reinterpret_cast<const ParticleReadonly *>(
                static_cast<const std::byte *>(mapped) + hot_bytes);
            for (std::size_t row = 0u; row < snapshot.m_particles.size(); ++row) {
                snapshot.m_particles[row] = unpack(hot[row], cold[row]);
            }
        }

        const std::error_code unmap_error = make_error_code(state.m_device->unmapBuffer(state.m_particles.m_readback));
        if (unmap_error) {
            state.m_failure.m_cause = unmap_error;
            PPR_RETURN_UNEXPECTED_ON_FAIL(MatterGpu, unmap_error);
        }

        state.m_readback_mapped = false;
        state.m_accounting.m_last_readback_bytes = hot_bytes + cold_bytes;
        state.m_snapshot_signal = 0u;
        state.m_commands.setNull();
        state.m_dispatch_roots.clear();
        return std::optional<GpuSnapshot>{std::move(snapshot)};
    }

    std::error_code GpuSolver::cancelSnapshot() {
        if (not m_state or m_state->m_snapshot_signal == 0u) {
            return {};
        }

        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, drain());
        if (m_state->m_readback_mapped) {
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, m_state->m_device->unmapBuffer(m_state->m_particles.m_readback));
            m_state->m_readback_mapped = false;
        }

        m_state->m_snapshot_signal = 0u;
        m_state->m_commands.setNull();
        return {};
    }

    GpuParameters GpuSolver::profile() const noexcept {
        return m_state ? m_state->m_profile : GpuParameters{};
    }

    GpuAccounting GpuSolver::accounting() const noexcept {
        if (not m_state)
            return {};

        GpuAccounting result = m_state->m_accounting;
        if (m_state->m_contact_rows) {
            result.m_device_bytes += m_state->m_contact_rows->getDesc().size;
        }

        const ParticleStorage &particles = m_state->m_particles;
        result.m_device_bytes += 2u * (particles.m_hot_bytes + particles.m_cold_bytes);
        result.m_device_bytes += particles.m_shapes ? particles.m_shapes->getDesc().size : 0u;
        result.m_device_bytes += particles.m_properties ? particles.m_properties->getDesc().size : 0u;
        result.m_device_bytes += particles.m_sparse.capacity().m_lookup_bytes +
                                 particles.m_sparse.capacity().m_dynamic_bytes;
        result.m_readback_capacity_bytes = particles.m_readback ? particles.m_readback->getDesc().size : kErrorBytes;
        if (particles.m_terrain_masks)
            result.m_device_bytes += particles.m_terrain_masks->getDesc().size;

        if (particles.m_terrain_boundary_tiles)
            result.m_device_bytes += particles.m_terrain_boundary_tiles->getDesc().size;

        const auto &occupancy = m_state->m_occupancy;
        if (occupancy.m_result) {
            result.m_device_bytes += occupancy.m_result->getDesc().size;
            result.m_readback_capacity_bytes += occupancy.m_readback->getDesc().size;
        }

        if (m_state->m_replacement) {
            const ParticleStorage &replacement = *m_state->m_replacement;
            if (replacement.m_committed_hot != particles.m_committed_hot) {
                result.m_device_bytes += 2u * (replacement.m_hot_bytes + replacement.m_cold_bytes);
            }

            if (replacement.m_readback != particles.m_readback) {
                result.m_readback_capacity_bytes += replacement.m_readback->getDesc().size;
            }

            if (replacement.m_properties != particles.m_properties) {
                result.m_device_bytes += replacement.m_properties->getDesc().size;
            }

            if (replacement.m_sparse.m_state) {
                result.m_device_bytes += replacement.m_sparse.capacity().m_lookup_bytes +
                                         replacement.m_sparse.capacity().m_dynamic_bytes;
            }

            if (replacement.m_shapes != particles.m_shapes) {
                result.m_device_bytes += replacement.m_shapes->getDesc().size;
            }

            if (replacement.m_terrain_masks and replacement.m_terrain_masks != particles.m_terrain_masks)
                result.m_device_bytes += replacement.m_terrain_masks->getDesc().size;

            if (replacement.m_terrain_boundary_tiles and
                replacement.m_terrain_boundary_tiles != particles.m_terrain_boundary_tiles)
                result.m_device_bytes += replacement.m_terrain_boundary_tiles->getDesc().size;
        }

        if (m_state->m_append_upload_hot) {
            result.m_device_bytes += m_state->m_append_upload_hot->getDesc().size;
        }

        if (m_state->m_append_upload_cold) {
            result.m_device_bytes += m_state->m_append_upload_cold->getDesc().size;
        }

        const BoundaryStorage &boundaries = m_state->m_boundaries;
        result.m_device_bytes += static_cast<u64>(boundaries.m_row_capacity) * sizeof(GpuBodyBoundary);

        result.m_particle_count = m_state->m_profile.m_particle_count;
        result.m_shape_count = m_state->m_profile.m_shape_count;
        result.m_body_count = boundaries.m_body_count;
        return result;
    }

    const GpuFailure &GpuSolver::failure() const noexcept {
        PPR_ASSERT(m_state != nullptr);
        return m_state->m_failure;
    }

    bool GpuSolver::busy() const noexcept {
        return m_state and (m_state->m_pending_signal != 0u or
                               m_state->m_snapshot_signal != 0u or
                               m_state->m_replacement.has_value() or
                               m_state->m_occupancy.m_lease.has_value() or
                               m_state->m_sparse_encoding_open or
                               m_state->m_terrain_patch_failed);
    }

    void GpuSolver::injectCollectionFailureForTest(const std::error_code cause) noexcept {
        PPR_ASSERT(m_state != nullptr);
        m_state->m_injected_collection_error = cause;
    }

    void GpuSolver::injectTickVerdictForTest(std::optional<std::array<u32, 6u>> words) noexcept {
        PPR_ASSERT(m_state != nullptr);
        m_state->m_injected_verdict = words;
    }

    void GpuSolver::injectOccupancyStatusForTest(const GpuOccupancyStatus &status) noexcept {
        PPR_ASSERT(m_state and m_state->m_occupancy.m_signal != 0u);
        m_state->m_occupancy.m_injected_status = status;
    }

    GpuTimingInspection GpuSolver::inspectTimingForTest() const noexcept {
        if (not m_state or not m_state->m_timing)
            return {};

        const auto &timing = *m_state->m_timing;
        return {
            .m_error = timing.m_error,
            .m_completed_samples = timing.m_samples,
            .m_epoch = timing.m_last_epoch,
            .m_signal = timing.m_last_signal,
            .m_first_gpu_timestamp = timing.m_last_first_gpu,
            .m_last_gpu_timestamp = timing.m_last_gpu,
            .m_query_count = timing.m_queries ? kTimingQueries : 0u};
    }

    std::error_code GpuSolver::drain() {
        if (not m_state)
            return {};

        if (m_state->m_inflight or m_state->m_terrain_patch_signal != 0u) {
            const hal::ProfileScope scope{"Matter.Gpu.Drain", hal::profile_blocking_category};
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, m_state->m_queue->waitOnHost());
            // Queue idleness alone cannot classify an ambiguous failed submit.
            // Sparse generations become reusable only after this tick's fence.
            const u64 occupancy_signal = m_state->m_occupancy.m_signal;
            if (m_state->m_sparse_encoding_open or m_state->m_terrain_patch_signal != 0u or occupancy_signal != 0u) {
                u64 completed{};
                PPR_RETURN_ERROR_ON_FAIL(MatterGpu, m_state->m_fence->getCurrentValue(&completed));
                const u64 required = std::max(
                    {m_state->m_pending_signal, m_state->m_terrain_patch_signal, occupancy_signal});
                PPR_RETURN_ERROR_ON_FAIL(
                    MatterGpu, completed != std::numeric_limits<u64>::max() and required != 0u and completed >= required
                                   ? std::error_code{}
                                   : std::make_error_code(std::errc::state_not_recoverable));

                m_state->retireTerrainPatch(completed);
                if (m_state->m_sparse_encoding_open) {
                    PPR_RETURN_ERROR_ON_FAIL(
                        MatterGpu, m_state->m_particles.m_sparse.settleEncoding(SparseEncodingDisposition::executed));
                    m_state->m_sparse_encoding_open = false;
                }
            }

            m_state->m_inflight = false;
            if (m_state->m_timing and m_state->m_timing->m_pending.m_signal != 0u)
                m_state->m_timing->m_pending.m_host_drain = true;
        }

        PPR_RETURN_ERROR_ON_FAIL(
            MatterGpu, not m_state->m_sparse_encoding_open ? std::error_code{}
                                                           : std::make_error_code(std::errc::operation_in_progress));

        // Query readiness is still checked independently after this existing wait.
        // Diagnostic collection never adds a wait or invents fence completion.
        auto *const timing = m_state->m_timing.get();
        if (timing and timing->m_pending.m_signal != 0u and not timing->m_error) {
            u64 completed{};
            const auto before = timing->m_clock->now();
            const auto error = make_error_code(m_state->m_fence->getCurrentValue(&completed));
            const auto after = timing->m_clock->now();
            if (error or completed == std::numeric_limits<u64>::max())
                timing->fail(error ? error : std::make_error_code(std::errc::no_such_device_or_address));
            else {
                timing->observePoll(before, after, completed);
                timing->collect(completed);
            }
        }

        return {};
    }

    Expected<GpuCommittedView> GpuSolver::committedView() const {
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            MatterGpu, m_state ? std::error_code{} : std::make_error_code(std::errc::not_connected));
        PPR_RETURN_UNEXPECTED_ON_FAIL(MatterGpu, m_state->m_failure.m_cause);

        return GpuCommittedView{
            m_state->m_particles.m_committed_hot, m_state->m_particles.m_committed_cold, m_state->m_live_epoch,
            m_state->m_accounting.m_epoch, m_state->m_profile.m_particle_count};
    }

    std::error_code GpuSolver::shutdown() {
        if (not m_state)
            return {};

        m_state->m_live_epoch->store(std::numeric_limits<u64>::max(), std::memory_order_release);
        PPR_RETURN_ERROR_ON_FAIL(MatterGpu, drain());
        if (m_state->m_readback_mapped) {
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, m_state->m_device->unmapBuffer(m_state->m_particles.m_readback));
            m_state->m_readback_mapped = false;
        }

        auto &occupancy = m_state->m_occupancy;
        if (occupancy.m_readback_mapped) {
            PPR_RETURN_ERROR_ON_FAIL(MatterGpu, m_state->m_device->unmapBuffer(occupancy.m_readback));
            occupancy.m_readback_mapped = false;
        }

        if (m_state->m_timing) {
            auto &timing = *m_state->m_timing;
            if (timing.m_pending.m_signal != 0u and not timing.m_error)
                timing.fail(std::make_error_code(std::errc::resource_unavailable_try_again));

            timing.report(*m_state->m_queue);
        }

        m_state.reset();
        return {};
    }
}
