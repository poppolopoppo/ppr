module;

#include "pP/UnitTest.h"

module engine.tests.app;

import std;
import engine.core;
import engine.matter;
import engine.rhi;
import engine.shader;

namespace pP::tests::detail::MatterOccupancy {
    using namespace pP::matter;

    // ------------------------------------------------------------------
    // native occupancy fixture
    // ------------------------------------------------------------------

    struct Fixture {
        safe_ptr<IShaderService> m_shaders{IShaderService::get()};
        safe_ptr<IRhiService> m_rhi{IRhiService::get()};
        rhi::ComPtr<rhi::ICommandQueue> m_queue;
        GpuSolver m_solver;

        void initialize(const u32 edge) {
            PPR_TEST_ASSERT(not m_shaders->initialize());
            const auto validation_setting = config::getenvLookup("PPR_TEST_GPU_VALIDATION");
            const bool validation = validation_setting and *validation_setting == "1";
            m_rhi->setCoreValidation(validation);
            m_rhi->setGpuAssistedValidation(validation);
#ifdef _WIN32
            constexpr auto backend = rhi::DeviceType::D3D12;
#else
            constexpr auto backend = rhi::DeviceType::Vulkan;
#endif

            PPR_TEST_ASSERT(not m_rhi->initialize(backend, *m_shaders));
            auto &device = m_rhi->getDevice();
            PPR_TEST_ASSERT(not make_error_code(device.getQueue(rhi::QueueType::Graphics, m_queue.writeRef())));

            GpuParameters profile{};
            profile.m_grid_width = edge + 7u;
            profile.m_grid_height = edge + 7u;
            PPR_TEST_ASSERT(
                not m_solver.initialize(device, *m_queue, *m_shaders, std::filesystem::current_path(), profile));
        }

        void shutdown() {
            PPR_TEST_ASSERT(not m_solver.shutdown());

            m_queue.setNull();
            PPR_TEST_ASSERT(not m_rhi->shutdown());
            PPR_TEST_ASSERT(not m_shaders->shutdown());
        }

        void replace(const std::span<const GpuParticle> rows) {
            PPR_TEST_ASSERT(not m_solver.prepareReplacement(rows, {}, m_solver.accounting().m_epoch));
            m_solver.publishReplacement();
        }

        GpuOccupancyTicket ticket(const u32 edge, const u64 sequence, const u64 epoch = 12u) {
            const auto accounting = m_solver.accounting();
            const GpuOccupancySource source{
                0x13'0000'0061u, 0x24'0000'0032u, epoch, accounting.m_particle_count, edge, 3.0f, 3.0f};
            PPR_TEST_ASSERT(not m_solver.bindOccupancySource(accounting.m_epoch, source));
            return {source, sequence};
        }

        GpuOccupancyMap query(const GpuOccupancyTicket &ticket) {
            PPR_TEST_ASSERT(not m_solver.beginOccupancy(ticket));
            PPR_TEST_ASSERT(not m_solver.drain());

            auto result = m_solver.pollOccupancy(ticket);
            PPR_TEST_ASSERT(result and result->m_verdict == EGpuOccupancyVerdict::ready);
            return std::move(result->m_map);
        }

        void overwriteDevicePosition(const float value) {
            auto source = m_solver.committedView();
            PPR_TEST_ASSERT(source and source->m_count != 0u);

            rhi::ComPtr<rhi::ICommandEncoder> encoder;
            PPR_TEST_ASSERT(not make_error_code(m_queue->createCommandEncoder(encoder.writeRef())));
            encoder->setBufferState(source->m_hot, rhi::ResourceState::CopyDestination);
            PPR_TEST_ASSERT(not make_error_code(encoder->uploadBufferData(source->m_hot, 0u, sizeof(value), &value)));

            rhi::ComPtr<rhi::ICommandBuffer> commands;
            PPR_TEST_ASSERT(not make_error_code(encoder->finish(commands.writeRef())));
            rhi::ICommandBuffer *buffers[]{commands};
            rhi::SubmitDesc submit{};
            submit.commandBuffers = buffers;
            submit.commandBufferCount = 1u;
            PPR_TEST_ASSERT(not make_error_code(m_queue->submit(submit)));
            PPR_TEST_ASSERT(not make_error_code(m_queue->waitOnHost()));
        }
    };

    Array<u32> cpuBins(const std::span<const GpuParticle> rows, const u32 edge) {
        Array<u32> words((edge * edge + 31u) / 32u, 0u);
        for (const auto &row: rows) {
            const u32 x = std::min(edge - 1u, static_cast<u32>(std::floor(row.m_position_x - 3.0f)));
            const u32 y = std::min(edge - 1u, static_cast<u32>(std::floor(row.m_position_y - 3.0f)));
            const u32 bit = y * edge + x;
            words[bit / 32u] |= 1u << (bit % 32u);
        }

        return words;
    }

    // ------------------------------------------------------------------
    // exact map, lease and append publication
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (exact_bins_clear_padding_and_include_stationary_centres) {
        Fixture fixture;
        fixture.initialize(1024u);

        Array<GpuParticle> rows(256u, GpuParticle{.m_position_x = 18.5f, .m_position_y = 9.5f});
        rows.push_back(GpuParticle{.m_position_x = 18.1f, .m_position_y = 9.8f, .m_displacement_x = 1.0f});
        rows.push_back(GpuParticle{.m_position_x = 3.0f, .m_position_y = 3.0f});
        rows.push_back(GpuParticle{.m_position_x = 1027.0f, .m_position_y = 1027.0f});
        fixture.replace(rows);

        const auto ticket = fixture.ticket(1024u, 0x46'0000'0007u, 0x35'0000'0012u);
        auto map = fixture.query(ticket);
        PPR_TEST_ASSERT(map.m_source == ticket.m_source);
        PPR_TEST_ASSERT(map.m_query_sequence == ticket.m_sequence);
        PPR_TEST_ASSERT(map.m_provenance == EGpuOccupancyProvenance::fresh_gpu);
        PPR_TEST_ASSERT(map.m_words == cpuBins(rows, 1024u));
        PPR_TEST_ASSERT(fixture.m_solver.accounting().m_last_occupancy_copy_bytes == 131072u + 48u);

        const std::array smaller{GpuParticle{.m_position_x = 4.25f, .m_position_y = 3.75f}};
        fixture.replace(smaller);
        map = fixture.query(fixture.ticket(7u, 8u, 13u));
        PPR_TEST_ASSERT(map.m_words == cpuBins(smaller, 7u));
        PPR_TEST_ASSERT(fixture.m_solver.accounting().m_last_occupancy_copy_bytes == 8u + 48u);
        fixture.shutdown();
    };

    PPR_UNIT_TEST (zero_count_skips_dispatch_and_allows_only_one_lease) {
        Fixture fixture;
        fixture.initialize(7u);

        auto ticket = fixture.ticket(7u, 11u);
        PPR_TEST_ASSERT(not fixture.m_solver.beginOccupancy(ticket));
        auto overlapping = ticket;
        ++overlapping.m_sequence;
        PPR_TEST_ASSERT(fixture.m_solver.beginOccupancy(overlapping) == std::errc::device_or_resource_busy);

        auto result = fixture.m_solver.pollOccupancy(ticket);
        PPR_TEST_ASSERT(result and result->m_verdict == EGpuOccupancyVerdict::ready);
        PPR_TEST_ASSERT(result->m_map.m_words == cpuBins({}, 7u));
        PPR_TEST_ASSERT(fixture.m_solver.accounting().m_occupancy_dispatches == 0u);
        PPR_TEST_ASSERT(fixture.m_solver.accounting().m_last_occupancy_copy_bytes == 0u);
        fixture.shutdown();
    };

    PPR_UNIT_TEST (stale_completions_drain_and_live_malformed_results_fail) {
        Fixture fixture;
        fixture.initialize(7u);
        const std::array rows{GpuParticle{.m_position_x = 3.5f, .m_position_y = 3.5f}};
        fixture.replace(rows);

        auto ticket = fixture.ticket(7u, 20u);
        PPR_TEST_ASSERT(not fixture.m_solver.beginOccupancy(ticket));
        auto successor = ticket;
        ++successor.m_source.m_epoch;
        PPR_TEST_ASSERT(fixture.m_solver.beginOccupancy(successor) == std::errc::device_or_resource_busy);
        PPR_TEST_ASSERT(not fixture.m_solver.drain());

        auto stale = fixture.m_solver.pollOccupancy(successor);
        PPR_TEST_ASSERT(stale and stale->m_verdict == EGpuOccupancyVerdict::stale);
        PPR_TEST_ASSERT(stale->m_map.m_words.empty());

        const auto source = ticket.m_source;
        for (const bool wrong_owner: {false, true}) {
            ++ticket.m_sequence;
            PPR_TEST_ASSERT(not fixture.m_solver.beginOccupancy(ticket));
            PPR_TEST_ASSERT(not fixture.m_solver.drain());

            fixture.m_solver.injectOccupancyStatusForTest(
                GpuOccupancyStatus{
                    source.m_owner_id + (wrong_owner ? 1u : 0u), source.m_world,
                    source.m_epoch + (wrong_owner ? 0u : 1u), ticket.m_sequence, source.m_count, source.m_edge});
            const auto malformed = fixture.m_solver.pollOccupancy(ticket);
            PPR_TEST_ASSERT(not malformed and malformed.error() == std::errc::invalid_argument);
        }

        fixture.overwriteDevicePosition(std::numeric_limits<float>::quiet_NaN());
        ++ticket.m_sequence;
        PPR_TEST_ASSERT(not fixture.m_solver.beginOccupancy(ticket));
        PPR_TEST_ASSERT(not fixture.m_solver.drain());
        const auto invalid = fixture.m_solver.pollOccupancy(ticket);
        PPR_TEST_ASSERT(not invalid and invalid.error() == std::errc::state_not_recoverable);
        fixture.shutdown();
    };

    PPR_UNIT_TEST (append_promotes_only_birth_bins_and_reuses_spare_rows) {
        Fixture fixture;
        fixture.initialize(7u);
        const std::array rows{
            GpuParticle{.m_position_x = 3.5f, .m_position_y = 3.5f},
            GpuParticle{.m_position_x = 4.5f, .m_position_y = 3.5f},
            GpuParticle{.m_position_x = 5.5f, .m_position_y = 3.5f}};
        fixture.replace(rows);
        auto map = fixture.query(fixture.ticket(7u, 30u));
        auto expected = cpuBins(rows, 7u);

        const std::array births{
            GpuParticle{.m_position_x = 3.75f, .m_position_y = 3.1f},
            GpuParticle{.m_position_x = 6.0f, .m_position_y = 6.0f}};
        for (const auto &birth: births) {
            const auto birth_bits = cpuBins(std::span{&birth, 1u}, 7u);
            for (std::size_t index = 0u; index < expected.size(); ++index) {
                expected[index] |= birth_bits[index];
            }

            const auto previous_view = fixture.m_solver.committedView();
            PPR_TEST_ASSERT(previous_view.has_value());
            const u64 successor = map.m_source.m_epoch + 1u;
            PPR_TEST_ASSERT(not fixture.m_solver.prepareAppendInPlace(
                std::span{&birth, 1u}, previous_view->m_epoch, map, successor));
            PPR_TEST_ASSERT(not fixture.m_solver.drain());
            const auto copied = fixture.m_solver.pollReplacement();
            PPR_TEST_ASSERT(copied and *copied);

            fixture.m_solver.publishAppendInPlace(map);
            PPR_TEST_ASSERT(map.m_words == expected);
            PPR_TEST_ASSERT(map.m_source.m_epoch == successor);
            PPR_TEST_ASSERT(map.m_source.m_count == previous_view->m_count + 1u);
            PPR_TEST_ASSERT(map.m_provenance == EGpuOccupancyProvenance::paused_union);
            PPR_TEST_ASSERT(fixture.m_solver.accounting().m_occupancy_dispatches == 1u);
            PPR_TEST_ASSERT(fixture.m_solver.accounting().m_last_particle_upload_bytes == 100u);

            if (birth.m_position_x == 6.0f) {
                const auto current_view = fixture.m_solver.committedView();
                PPR_TEST_ASSERT(current_view and current_view->m_hot == previous_view->m_hot);
                PPR_TEST_ASSERT(current_view->m_cold == previous_view->m_cold);
                PPR_TEST_ASSERT(fixture.m_solver.accounting().m_last_particle_copy_bytes == 0u);
            } else {
                PPR_TEST_ASSERT(fixture.m_solver.accounting().m_last_particle_copy_bytes == 300u);
            }
        }

        const auto exact = fixture.query(fixture.ticket(7u, 31u, map.m_source.m_epoch));
        PPR_TEST_ASSERT(exact.m_words == map.m_words);
        fixture.shutdown();
    };
}

namespace pP::tests {
    // ------------------------------------------------------------------
    // suite registration
    // ------------------------------------------------------------------

    const UnitTest matter_occupancy = UnitTest::Named("matter_occupancy") / [](UnitTest::IRun &_) {
        _.recurse({
            detail::MatterOccupancy::exact_bins_clear_padding_and_include_stationary_centres,
            detail::MatterOccupancy::zero_count_skips_dispatch_and_allows_only_one_lease,
            detail::MatterOccupancy::stale_completions_drain_and_live_malformed_results_fail,
            detail::MatterOccupancy::append_promotes_only_birth_bins_and_reuses_spare_rows,
        });
    };

    const UnitTest &matter_occupancyTests() noexcept {
        return matter_occupancy;
    }
}
