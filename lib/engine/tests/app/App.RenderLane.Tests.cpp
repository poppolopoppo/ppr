module;
#include "pP/Macros.h"
#include "pP/UnitTest.h"
#include <cstdlib>

module engine.tests.app;

import engine.core;
import engine.app;
import engine.math;
import std;

namespace pP::tests::detail {
    namespace RenderLaneGate {
        // ------------------------------------------------------------------
        // owned lifecycle wait fixture
        // ------------------------------------------------------------------

        PPR_DEFINE_LOG_CATEGORY(LaneWaitFixture, debug, none)

        std::error_code finishOwnedOperation(
            RenderLane &lane, std::unique_ptr<RenderLaneOperation> operation, bool *const out_ran) {
            PPR_TEST_ASSERT(out_ran != nullptr);
            *out_ran = false;

            auto ticket = lane.tryBeginOperation(operation);
            PPR_RETURN_ERROR_ON_FAIL(LaneWaitFixture, ticket);

            auto completion = lane.waitOperation(*ticket);
            PPR_RETURN_ERROR_ON_FAIL(LaneWaitFixture, completion);
            *out_ran = completion->m_ran;

            PPR_RETURN_ERROR_ON_FAIL(
                LaneWaitFixture,
                completion->m_operation_error ? completion->m_operation_error : completion->m_transport_error);
            return {};
        }

        // ------------------------------------------------------------------
        // P2 demo tests per the wait/wake mechanism spec:
        // - 2.A pacer-seam tests (event-serving slices, posted wake,
        //   hint-wins) through the production FramePacer wait path;
        // - 2.B lane scenarios (exit wakeup, credit-return wakeup,
        //   real-jthread wake, full-queue exit) through the real RenderLane;
        // - channel precedents (control independence, distinguishable
        //   full/empty/closed outcomes, nonblocking discipline).
        //
        // No GPU, no window: the executor counts frames instead of
        // submitting, and the sweep reports a fixed empty ledger. What IS
        // real: the worker thread, all three bounded channels, the Signal
        // multiplex wait, the pacer slicing, and the teardown order.
        // ------------------------------------------------------------------

        PPR_UNIT_TEST (pictureSourceContract) {
            static_assert(std::same_as<SelectedPictureSource, std::variant<LiveAB, ReleasedAB, RetainedB>>);
            static_assert(not std::is_copy_constructible_v<FrameRequest>);
            static_assert(not std::is_copy_assignable_v<FrameRequest>);
        };

        struct ManualClock final : ITimerClock {
            TimePoint m_now{};

            [[nodiscard]] TimePoint now() const noexcept override {
                return m_now;
            }
        };

        PPR_UNIT_TEST (pacer_seam_serves_event_slices) {
            // 2.A: one installed sleep slice = one pump + one native wait.
            // A 10ms deadline at the 2ms quantum yields exactly 5 slices
            // through the PRODUCTION wait path (fake clock, no threads).
            ManualClock clock{};
            clock.m_now = TimePoint{} + std::chrono::milliseconds{1000};
            FramePacer pacer{clock};

            u32 pumps = 0u;
            u32 waits = 0u;
            TimeSpan waited{};
            pacer.setSleepFunction(FramePacer::SleepFunction{[&](const TimeSpan slice) {
                ++pumps;
                ++waits;
                waited += slice;
                clock.m_now += slice;
            }});

            pacer.waitForTarget(std::chrono::milliseconds{10}, clock.m_now);
            PPR_TEST_ASSERT(pumps == 5u);
            PPR_TEST_ASSERT(waits == 5u);
            PPR_TEST_ASSERT(waited == std::chrono::milliseconds{10});
            PPR_TEST_ASSERT(clock.m_now == TimePoint{} + std::chrono::milliseconds{1010});
        };

        PPR_UNIT_TEST (pacer_seam_posted_wake_wins) {
            // 2.A hint-wins: a posted wake (predicate latch, standing in
            // for PulseEvent + postEmptyEvent) stops the wait after 2
            // slices instead of running the full deadline.
            ManualClock clock{};
            clock.m_now = TimePoint{} + std::chrono::milliseconds{1000};
            FramePacer pacer{clock};

            u32 slices = 0u;
            bool wake_posted = false;
            pacer.setSleepFunction(FramePacer::SleepFunction{[&](const TimeSpan slice) {
                ++slices;
                clock.m_now += slice;
                if (slices == 2u) {
                    wake_posted = true;
                }
            }});

            pacer.waitForTarget(std::chrono::milliseconds{200}, clock.m_now, FramePacer::WakePredicate{[&]() -> bool {
                return wake_posted;
            }});
            PPR_TEST_ASSERT(slices == 2u);
            PPR_TEST_ASSERT(clock.m_now < TimePoint{} + std::chrono::milliseconds{1200});
        };

        PPR_UNIT_TEST (pacer_seam_real_thread_wake) {
            // 2.A with a real poster thread: the predicate observes an
            // atomic set from a jthread mid-wait, bounding the slices well
            // below the full 200ms deadline (generous bound: scheduling
            // jitter must not flake this).
            ManualClock clock{};
            clock.m_now = TimePoint{} + std::chrono::milliseconds{1000};
            FramePacer pacer{clock};

            std::atomic<bool> exit_hint{false};
            std::atomic<u32> slices{0u};
            pacer.setSleepFunction(FramePacer::SleepFunction{[&](const TimeSpan slice) {
                slices.fetch_add(1u, std::memory_order_acq_rel);
                clock.m_now += slice;
                // Real (short) sleep: fake-clock slices alone execute in
                // microseconds and would deterministically outrun any real
                // poster thread, making cross-thread observation unprovable.
                // 1ms sleeps against the 5ms poster keep the <50u bound at
                // ~20x margin without wall-clock gambling.
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
            }});

            // Deterministic poster: fire as soon as two slices ran (no
            // wall-clock gambling under load); the bound below then fails
            // only if the predicate itself stops observing the flag.
            // Bounded spin as a backstop so a never-advancing clock cannot
            // hang the join.
            std::jthread poster{[&]() {
                for (u32 spin = 0u; spin < 1000000u; ++spin) {
                    if (slices.load(std::memory_order_acquire) >= 2u) {
                        break;
                    }
                    std::this_thread::yield();
                }
                exit_hint.store(true, std::memory_order_release);
            }};
            pacer.waitForTarget(std::chrono::milliseconds{200}, clock.m_now, FramePacer::WakePredicate{[&]() -> bool {
                return exit_hint.load(std::memory_order_acquire);
            }});
            poster.join();
            PPR_TEST_ASSERT(slices.load(std::memory_order_acquire) < 50u);
            PPR_TEST_ASSERT(exit_hint.load(std::memory_order_acquire));
        };

        struct CountingExecutor {
            std::atomic<u64> m_executed{0u};
            std::atomic<u64> m_last_frame{0u};

            std::error_code operator()(const RenderFrameRequest &request, RenderFrameResult &result) {
                if (request.m_packet) {
                    m_last_frame.store(request.m_packet->m_frame_id, std::memory_order_release);
                }
                result.m_submit_value = kFenceValueNone;
                m_executed.fetch_add(1u, std::memory_order_acq_rel);
                return default_value_v;
            }
        };

        [[nodiscard]] RenderFrameRequest makeRequest(const u64 frame_id) {
            RenderFrameRequest request{};
            auto &packet = request.m_packet.emplace();
            packet.m_frame_id = frame_id;
            packet.m_framebuffer_size = int2{64, 64};
            request.m_reservation_frame_id = frame_id;
            return request;
        }

        void offerLive(RenderFrameRequest &request, const WorldBoundary &boundary) {
            request.m_grid_stage.m_offer = WorldOffer::live(
                boundary, {request.m_reservation_epoch, request.m_reservation_frame_id});
        }

        // Drains until the requested outcome arrives or the bound expires.
        [[nodiscard]] bool awaitResult(
            RenderLane &lane, const u64 frame_id, Array<RenderFrameResult> &scratch, const bool dropped = false) {
            for (int spin = 0; spin < 500; ++spin) {
                scratch.clear();
                std::ignore = lane.drainResults(scratch);
                for (const RenderFrameResult &result: scratch) {
                    if (result.m_frame_id == frame_id and result.m_dropped == dropped) {
                        return true;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds{2});
            }
            return false;
        }

        [[nodiscard]] RenderSurfaceRequest surfaceRequest(const u64 transaction_id = 1u) {
            return {
                .m_transaction_id = transaction_id,
                .m_identity = {WindowHandle{reinterpret_cast<void *>(1)}, 7u},
                .m_settings = {.m_vsync = false}};
        }

        [[nodiscard]] bool awaitSurfaceResult(
            RenderLane &lane, std::counting_semaphore<> &wake, Array<RenderFrameResult> &results) {
            for (u32 attempt = 0u; attempt < 1000u; ++attempt) {
                std::ignore = lane.drainResults(results);
                if (std::ranges::any_of(
                        results, [](const RenderFrameResult &result) { return result.m_surface_result.has_value(); })) {
                    return true;
                }
                if (not wake.try_acquire_for(std::chrono::seconds{30})) {
                    return false;
                }
            }
            return false;
        }

        PPR_UNIT_TEST (world_control_without_frames_owns_payload_and_reports_identity) {
            std::counting_semaphore<> wake{0};
            RenderLane lane;
            std::thread::id executed_on;
            lane.setWorldExecutor([&](const GridWorldCommand &command, GridWorldResult &result) {
                executed_on = std::this_thread::get_id();
                PPR_TEST_ASSERT(command.m_stage.m_uploads[0u].m_cell_materials[0u] == 257u);
                result.m_applied = true;
                result.m_ready = true;
            });
            PPR_TEST_ASSERT(not lane.start({}, {}, {}, [&] { wake.release(); }));
            PPR_DEFER {
                lane.requestStop();
                std::ignore = lane.join();
            };
            auto command = std::make_shared<GridWorldCommand>();
            command->m_kind = EGridWorldCommand::append;
            command->m_sequence = 17u;
            command->m_job_id = 23u;
            command->m_world_generation = 41u;
            command->m_content_fingerprint = 43u;
            command->m_stage.m_uploads.resize(1u);
            command->m_stage.m_uploads[0u].m_cell_materials.push_back(257u);
            const std::weak_ptr<const GridWorldCommand> lifetime = command;
            PPR_TEST_ASSERT(not lane.requestGridWorld(command));
            PPR_TEST_ASSERT(lane.requestGridWorld(command) == std::errc::device_or_resource_busy);
            command.reset();
            Array<RenderFrameResult> results;
            for (u32 attempt = 0u; attempt < 1000u and results.empty(); ++attempt) {
                PPR_TEST_ASSERT(not lane.drainResults(results));
                if (results.empty()) {
                    std::ignore = wake.try_acquire_for(std::chrono::milliseconds{30});
                }
            }
            PPR_TEST_ASSERT(results.size() == 1u and results[0u].m_world_result.has_value());
            const auto &ack = *results[0u].m_world_result;
            PPR_TEST_ASSERT(ack.m_applied and ack.m_ready and not ack.m_error);
            PPR_TEST_ASSERT(ack.m_kind == EGridWorldCommand::append and ack.m_sequence == 17u);
            PPR_TEST_ASSERT(ack.m_job_id == 23u and ack.m_world_generation == 41u and ack.m_content_fingerprint == 43u);
            PPR_TEST_ASSERT(results[0u].m_frame_id == 0u and results[0u].m_reservation_epoch == 0u);
            PPR_TEST_ASSERT(executed_on != std::this_thread::get_id());
            PPR_TEST_ASSERT(lane.submittedCount() == 0u and lane.inflightEstimate() == 0u);
            lane.requestStop();
            PPR_TEST_ASSERT(not lane.join());
            PPR_TEST_ASSERT(lifetime.expired());
        };

        PPR_UNIT_TEST (world_control_shutdown_cancels_owned_pending_command) {
            std::binary_semaphore entered{0}, release{0};
            bool released = false;
            RenderLane lane;
            PPR_DEFER {
                if (not released) {
                    release.release();
                }
                lane.requestStop();
                std::ignore = lane.join();
            };
            PPR_TEST_ASSERT(not lane.start(
                {},
                [&](const RenderFrameRequest &, RenderFrameResult &) -> std::error_code {
                    entered.release();
                    release.acquire();
                    return {};
                },
                {}, {}));
            PPR_TEST_ASSERT(not lane.submitFrame(makeRequest(1u)));
            PPR_TEST_ASSERT(entered.try_acquire_for(std::chrono::seconds{30}));
            auto command = std::make_shared<GridWorldCommand>();
            command->m_sequence = 1u;
            command->m_job_id = 2u;
            command->m_world_generation = 3u;
            const std::weak_ptr<const GridWorldCommand> lifetime = command;
            PPR_TEST_ASSERT(not lane.requestGridWorld(command));
            lane.requestStop();
            PPR_TEST_ASSERT(lane.requestGridWorld(command) == std::errc::operation_canceled);
            command.reset();
            release.release();
            released = true;
            PPR_TEST_ASSERT(not lane.join());
            Array<RenderFrameResult> results;
            std::ignore = lane.drainResults(results);
            u32 acks = 0u;
            for (const auto &result: results) {
                if (result.m_world_result) {
                    ++acks;
                    PPR_TEST_ASSERT(result.m_world_result->m_error == std::errc::operation_canceled);
                    PPR_TEST_ASSERT(not result.m_world_result->m_applied);
                }
            }
            PPR_TEST_ASSERT(acks == 1u and lifetime.expired());
        };

        PPR_UNIT_TEST (surface_ack_without_admitted_frame_and_busy_until_consumed) {
            std::counting_semaphore<> wake{0};
            RenderLane lane{};
            lane.setSurfaceExecutor([](const RenderSurfaceRequest &request, RenderSurfaceResult &result) {
                result.m_applied = {
                    .m_generation = 8u,
                    .m_extent = int2{64, 64},
                    .m_vsync = request.m_settings.m_vsync,
                    .m_available = true};
            });
            PPR_TEST_ASSERT(not lane.start({}, {}, {}, [&] { wake.release(); }));
            PPR_DEFER {
                lane.requestStop();
                std::ignore = lane.join();
            };
            PPR_TEST_ASSERT(not lane.requestSurfaceReconfigure(surfaceRequest()));
            PPR_TEST_ASSERT(
                lane.requestSurfaceReconfigure(surfaceRequest(2u)) ==
                std::make_error_code(std::errc::device_or_resource_busy));
            Array<RenderFrameResult> results{};
            PPR_TEST_ASSERT(awaitSurfaceResult(lane, wake, results));
            PPR_TEST_ASSERT(results.size() == 1u);
            const RenderSurfaceResult &ack = *results[0].m_surface_result;
            PPR_TEST_ASSERT(ack.m_transaction_id == 1u);
            PPR_TEST_ASSERT(ack.m_identity.m_generation == 7u);
            PPR_TEST_ASSERT(ack.m_applied.m_generation == 8u);
            PPR_TEST_ASSERT(not ack.m_error and not ack.m_applied.m_vsync);
            PPR_TEST_ASSERT(lane.submittedCount() == 0u and lane.inflightEstimate() == 0u);
            PPR_TEST_ASSERT(not lane.requestSurfaceReconfigure(surfaceRequest(2u)));
            results.clear();
            PPR_TEST_ASSERT(awaitSurfaceResult(lane, wake, results));
            PPR_TEST_ASSERT(results[0].m_surface_result->m_transaction_id == 2u);
        };

        PPR_UNIT_TEST (surface_transaction_drains_two_frames_settles_staging_once) {
            std::binary_semaphore entered{0}, release{0};
            std::counting_semaphore<> wake{0};
            std::atomic<u32> executed{0u};
            std::atomic<u32> outstanding{0u};
            bool released = false;
            RenderLane lane{};
            PPR_DEFER {
                if (not released) {
                    release.release();
                }
                lane.requestStop();
                std::ignore = lane.join();
            };
            lane.setSurfaceExecutor([&](const RenderSurfaceRequest &, RenderSurfaceResult &result) {
                result.m_applied = {
                    .m_generation = 8u, .m_extent = int2{80, 80}, .m_vsync = false, .m_available = true};
                // These represent two accepted submits: reconfiguration must
                // not turn their settlement into rejection or return credits.
                if (executed.load() != 2u or outstanding.load() != 2u) {
                    result.m_error = std::make_error_code(std::errc::state_not_recoverable);
                }
            });
            PPR_TEST_ASSERT(not lane.start(
                {},
                [&](const RenderFrameRequest &request, RenderFrameResult &result) -> std::error_code {
                    if (executed.fetch_add(1u) == 0u) {
                        entered.release();
                        release.acquire();
                    }
                    result.m_submit_value = request.m_packet->m_frame_id;
                    result.m_grid_ack_seed = request.m_grid_stage.m_ack_seed;
                    result.m_presented = true;
                    result.m_presented_grid = {37u, 20u, 103u};
                    result.m_grid_observations = GridPassObservations{};
                    result.m_grid_observations->m_draw_commands = request.m_packet->m_frame_id;
                    outstanding.fetch_add(1u);
                    return {};
                },
                [&](u32 &count) -> std::error_code {
                    count = outstanding.load();
                    return {};
                },
                [&] { wake.release(); }));
            const WorldBoundary boundary{29u, 37u, 0u, EWorldBoundaryPhase::initial};
            PPR_TEST_ASSERT(not lane.bindWorldBoundary(boundary));
            auto first = makeRequest(1u);
            offerLive(first, boundary);
            first.m_grid_stage.m_ack_seed = 19u;
            first.m_grid_stage.m_ack_chunk_ids.push_back(3u);
            PPR_TEST_ASSERT(not lane.submitFrame(std::move(first)));
            PPR_TEST_ASSERT(entered.try_acquire_for(std::chrono::seconds{30}));
            auto second = makeRequest(2u);
            offerLive(second, boundary);
            second.m_grid_stage.m_ack_seed = 20u;
            second.m_grid_stage.m_ack_chunk_ids.push_back(4u);
            PPR_TEST_ASSERT(not lane.submitFrame(std::move(second)));
            PPR_TEST_ASSERT(not lane.requestSurfaceReconfigure(surfaceRequest()));
            release.release();
            released = true;
            Array<RenderFrameResult> results{};
            PPR_TEST_ASSERT(awaitSurfaceResult(lane, wake, results));
            PPR_TEST_ASSERT(results.size() == 3u);
            PPR_TEST_ASSERT(results[0].m_submit_value == 1u and results[1].m_submit_value == 2u);
            PPR_TEST_ASSERT(results[0].m_grid_ack_seed == 19u and results[1].m_grid_ack_seed == 20u);
            PPR_TEST_ASSERT(results[0].gridAckChunkIds()[0] == 3u);
            PPR_TEST_ASSERT(results[1].gridAckChunkIds()[0] == 4u);
            for (u32 index = 0u; index < 2u; ++index) {
                PPR_TEST_ASSERT(results[index].m_presented and not results[index].m_grid_stage_applied);
                PPR_TEST_ASSERT(results[index].m_presented_grid.m_job_id == 37u);
                PPR_TEST_ASSERT(results[index].m_presented_grid.m_world_generation == 20u);
                PPR_TEST_ASSERT(results[index].m_presented_grid.m_content_fingerprint == 103u);

                PPR_TEST_ASSERT(results[index].m_grid_observations.has_value());
                PPR_TEST_ASSERT(results[index].m_grid_observations->m_draw_commands == index + 1u);
            }

            PPR_TEST_ASSERT(results[2].m_surface_result and not results[2].m_surface_result->m_error);
            PPR_TEST_ASSERT(results[2].m_presented_grid.m_job_id == 0u);
            PPR_TEST_ASSERT(outstanding.load() == 2u);
            results.clear();
            PPR_TEST_ASSERT(not lane.drainResults(results) and results.empty());
            outstanding.store(0u);

            // Repeated records carrying grid observations exercise different
            // payload offsets and wrap the page-backed result ring without
            // per-record allocation.
            for (u64 frame_id = 3u; frame_id <= 130u; ++frame_id) {
                PPR_TEST_ASSERT(not lane.submitFrame(makeRequest(frame_id)));
                PPR_TEST_ASSERT(awaitResult(lane, frame_id, results));
                PPR_TEST_ASSERT(results.size() == 1u and results[0u].m_grid_observations.has_value());
                PPR_TEST_ASSERT(results[0u].m_grid_observations->m_draw_commands == frame_id);
                PPR_TEST_ASSERT(results[0u].gridAckChunkIds().empty());

                results.clear();
                outstanding.store(0u);
            }

            lane.requestStop();
            PPR_TEST_ASSERT(not lane.join());
            PPR_TEST_ASSERT(executed.load() == 130u and lane.submittedCount() == 130u);
            PPR_TEST_ASSERT(not lane.drainResults(results) and results.empty());
        };

        PPR_UNIT_TEST (surface_pending_shutdown_cancels_ack_and_rejects_new_requests) {
            std::binary_semaphore entered{0}, release{0};
            bool released = false;
            RenderLane lane{};
            PPR_DEFER {
                if (not released) {
                    release.release();
                }
                lane.requestStop();
                std::ignore = lane.join();
            };
            PPR_TEST_ASSERT(not lane.start(
                {},
                [&](const RenderFrameRequest &, RenderFrameResult &) -> std::error_code {
                    entered.release();
                    release.acquire();
                    return {};
                },
                {}, {}));
            PPR_TEST_ASSERT(not lane.submitFrame(makeRequest(1u)));
            PPR_TEST_ASSERT(entered.try_acquire_for(std::chrono::seconds{30}));
            PPR_TEST_ASSERT(not lane.requestSurfaceReconfigure(surfaceRequest()));
            lane.requestStop();
            PPR_TEST_ASSERT(
                lane.requestSurfaceReconfigure(surfaceRequest(2u)) ==
                std::make_error_code(std::errc::operation_canceled));
            release.release();
            released = true;
            PPR_TEST_ASSERT(not lane.join());
            Array<RenderFrameResult> results{};
            std::ignore = lane.drainResults(results);
            u32 acks = 0u;
            for (const RenderFrameResult &result: results) {
                if (result.m_surface_result) {
                    ++acks;
                    PPR_TEST_ASSERT(
                        result.m_surface_result->m_error == std::make_error_code(std::errc::operation_canceled));
                }
            }
            PPR_TEST_ASSERT(acks == 1u);
        };

        PPR_UNIT_TEST (surface_control_full_is_visible_nonblocking_retry) {
            std::binary_semaphore entered{0}, release{0};
            bool released = false;
            RenderLane lane{};
            PPR_DEFER {
                if (not released) {
                    release.release();
                }
                lane.requestStop();
                std::ignore = lane.join();
            };
            PPR_TEST_ASSERT(not lane.start(
                {},
                [&](const RenderFrameRequest &, RenderFrameResult &) -> std::error_code {
                    entered.release();
                    release.acquire();
                    return {};
                },
                {}, {}));
            PPR_TEST_ASSERT(not lane.submitFrame(makeRequest(1u)));
            PPR_TEST_ASSERT(entered.try_acquire_for(std::chrono::seconds{30}));
            for (u32 count = 0u; count < 65536u; ++count) {
                lane.postControl(RenderControl::Kind::kWake);
            }
            PPR_TEST_ASSERT(
                lane.requestSurfaceReconfigure(surfaceRequest()) ==
                std::make_error_code(std::errc::device_or_resource_busy));
            lane.requestStop();
            release.release();
            released = true;
            PPR_TEST_ASSERT(not lane.join());
            Array<RenderFrameResult> results{};
            std::ignore = lane.drainResults(results);
            PPR_TEST_ASSERT(std::ranges::none_of(results, [](const RenderFrameResult &result) {
                return result.m_surface_result.has_value();
            }));
        };

        PPR_UNIT_TEST (surface_failed_rollback_ack_reports_unavailable_and_terminal) {
            std::counting_semaphore<> wake{0};
            RenderLane lane{};
            lane.setSurfaceExecutor([](const RenderSurfaceRequest &, RenderSurfaceResult &result) {
                result.m_error = std::make_error_code(std::errc::io_error);
                result.m_applied = {
                    .m_generation = 8u,
                    .m_vsync = true,
                    .m_available = false,
                    .m_restoration_error = std::make_error_code(std::errc::not_connected)};
            });
            PPR_TEST_ASSERT(not lane.start({}, {}, {}, [&] { wake.release(); }));
            PPR_DEFER {
                lane.requestStop();
                std::ignore = lane.join();
            };
            PPR_TEST_ASSERT(not lane.requestSurfaceReconfigure(surfaceRequest()));
            Array<RenderFrameResult> results{};
            PPR_TEST_ASSERT(awaitSurfaceResult(lane, wake, results));
            const RenderSurfaceResult &ack = *results[0].m_surface_result;
            PPR_TEST_ASSERT(ack.m_error == std::make_error_code(std::errc::io_error));
            PPR_TEST_ASSERT(ack.m_applied.m_restoration_error == std::make_error_code(std::errc::not_connected));
            PPR_TEST_ASSERT(not ack.m_applied.m_available);
            PPR_TEST_ASSERT(lane.terminalError() == std::make_error_code(std::errc::state_not_recoverable));
        };

        PPR_UNIT_TEST (lane_exit_wakeup_joins_promptly) {
            // 2.B exit wakeup: a parked worker (no frames queued) observes
            // the exit signal and joins; the lane reports stopped.
            RenderLane lane{};
            CountingExecutor executor{};
            std::atomic<u32> wakes{0u};
            PPR_TEST_ASSERT(not lane.start(
                RenderLaneOperation{[]() -> std::error_code { return default_value_v; }},
                RenderFrameExecutor{[&](const RenderFrameRequest &request, RenderFrameResult &result) {
                    return executor(request, result);
                }},
                RenderLaneSweep{[](u32 &out_outstanding) -> std::error_code {
                    out_outstanding = 0u;
                    return default_value_v;
                }},
                RenderLaneWake{[&]() noexcept { wakes.fetch_add(1u, std::memory_order_acq_rel); }}));
            PPR_TEST_ASSERT(lane.isRunning());

            PPR_TEST_ASSERT(not lane.submitFrame(makeRequest(7u)));
            Array<RenderFrameResult> scratch{};
            PPR_TEST_ASSERT(awaitResult(lane, 7u, scratch));
            PPR_TEST_ASSERT(executor.m_executed.load(std::memory_order_acquire) == 1u);

            lane.requestStop();
            lane.join();
            PPR_TEST_ASSERT(not lane.isRunning());
            PPR_TEST_ASSERT(wakes.load(std::memory_order_acquire) >= 1u);
        };

        PPR_UNIT_TEST (allocation_failure_child_fatal) {
            std::string mode;
#ifdef _WIN32
            char *stored = nullptr;
            if (::_dupenv_s(&stored, nullptr, "PPR_RENDER_LANE_FATAL_ARMED") == 0 and stored != nullptr) {
                mode = stored;
            }
            std::free(stored);
#else
            if (const char *const stored = std::getenv("PPR_RENDER_LANE_FATAL_ARMED")) {
                mode = stored;
            }
#endif
            if (mode != "init" and mode != "execute") {
                return;
            }
            hal::disableSystemErrorReporting();
            const auto marker = std::filesystem::temp_directory_path() / ("ppr-render-lane-fatal-" + mode + ".txt");
            std::binary_semaphore entered{0};
            const auto fail = [&]() -> std::error_code {
                {
                    std::ofstream file{marker};
                    file << "entered";
                }
                entered.release();
                throw std::bad_alloc{};
            };
            RenderLane lane;
            std::ignore = lane.start(
                [&]() -> std::error_code { return mode == "init" ? fail() : std::error_code{}; },
                [&](const RenderFrameRequest &, RenderFrameResult &) -> std::error_code { return fail(); }, {}, {});
            std::ignore = lane.submitFrame(makeRequest(1u));
            PPR_TEST_ASSERT(entered.try_acquire_for(std::chrono::seconds{30}));
            lane.requestStop();
            std::ignore = lane.join();
            std::ofstream file{marker, std::ios::app};
            file << "returned";
        };

        PPR_UNIT_TEST (allocation_failure_never_becomes_recoverable_lane_error) {
            const auto executable = hal::process::currentExecutablePath();
            for (const char *const mode: {"init", "execute"}) {
                const auto marker = std::filesystem::temp_directory_path() /
                                    ("ppr-render-lane-fatal-" + std::string{mode} + ".txt");
                std::error_code cleanup;
                std::filesystem::remove(marker, cleanup);
                PPR_TEST_ASSERT(not cleanup);
                const auto arm = [](const char *const value) {
#ifdef _WIN32
                    PPR_TEST_ASSERT(::_putenv_s("PPR_RENDER_LANE_FATAL_ARMED", value) == 0);
#else
                    PPR_TEST_ASSERT(::setenv("PPR_RENDER_LANE_FATAL_ARMED", value, 1) == 0);
#endif
                };
                arm(mode);
                PPR_DEFER {
                    arm("");
                    std::filesystem::remove(marker, cleanup);
                };
                const std::vector<std::string> args{
                    "--child-run", "--run-test", "app/render_lane/allocation_failure_child_fatal"};
                const int exit_code = hal::process::spawnAndWait(executable, args);
                PPR_TEST_ASSERT(exit_code != 0);
                std::ifstream file{marker};
                std::string observed;
                file >> observed;
                PPR_TEST_ASSERT(observed == "entered");
            }
        };

        PPR_UNIT_TEST (throwing_init_reports_mapped_error_and_joins_worker) {
            const std::error_code errors[]{
                std::make_error_code(std::errc::not_enough_memory), std::make_error_code(std::errc::permission_denied),
                std::make_error_code(std::errc::state_not_recoverable)};
            for (u32 kind = 0u; kind < 3u; ++kind) {
                std::atomic<u32> executions{0u};
                RenderLane lane{};
                const std::error_code error = lane.start(
                    [kind]() -> std::error_code {
                        if (kind == 0u) {
                            throw std::system_error{std::make_error_code(std::errc::not_enough_memory)};
                        }
                        if (kind == 1u) {
                            throw std::system_error{std::make_error_code(std::errc::permission_denied)};
                        }
                        throw std::runtime_error{"init failure"};
                    },
                    [&](const RenderFrameRequest &, RenderFrameResult &) -> std::error_code {
                        executions.fetch_add(1u, std::memory_order_relaxed);
                        return {};
                    },
                    {}, {});
                PPR_TEST_ASSERT(error == errors[kind]);
                PPR_TEST_ASSERT(lane.terminalError() == errors[kind]);
                PPR_TEST_ASSERT(not lane.isRunning());
                PPR_TEST_ASSERT(not lane.join());
                PPR_TEST_ASSERT(executions.load(std::memory_order_relaxed) == 0u);
                PPR_TEST_ASSERT(
                    lane.submitFrame(makeRequest(1u)) == std::make_error_code(std::errc::operation_canceled));
                PPR_TEST_ASSERT(lane.start({}, {}, {}, {}) == std::make_error_code(std::errc::operation_not_permitted));
            }
        };

        PPR_UNIT_TEST (throwing_wait_pump_restored_and_first_terminal_error_retained) {
            std::binary_semaphore release{0};
            bool released = false;
            u32 pumps = 0u;
            RenderLane lane{};
            PPR_DEFER {
                if (not released) {
                    release.release();
                }
                lane.requestStop();
                std::ignore = lane.join();
            };
            PPR_TEST_ASSERT(not lane.start({}, {}, {}, {}));
            const std::error_code first = std::make_error_code(std::errc::io_error);
            lane.setWaitPump([&] {
                ++pumps;
                if (pumps == 1u) {
                    throw std::system_error{first};
                }
                if (pumps == 2u) {
                    throw std::runtime_error{"callback failure"};
                }
                if (not released) {
                    released = true;
                    release.release();
                }
            });
            bool ran = false;
            const std::error_code error = finishOwnedOperation(
                lane, std::make_unique<RenderLaneOperation>([&]() -> std::error_code {
                    release.acquire();
                    return {};
                }),
                &ran);
            PPR_TEST_ASSERT(ran);
            PPR_TEST_ASSERT(error == first);
            PPR_TEST_ASSERT(lane.terminalError() == first);
            PPR_TEST_ASSERT(pumps >= 3u);
            lane.requestStop();
            PPR_TEST_ASSERT(not lane.join());
            PPR_TEST_ASSERT(not lane.isRunning());
        };

        PPR_UNIT_TEST (throwing_wait_pump_keeps_installed_replacement) {
            std::binary_semaphore release{0};
            bool released = false;
            u32 original_calls = 0u;
            u32 replacement_calls = 0u;
            RenderLane lane{};
            PPR_DEFER {
                if (not released) {
                    release.release();
                }
                lane.requestStop();
                std::ignore = lane.join();
            };
            PPR_TEST_ASSERT(not lane.start({}, {}, {}, {}));
            lane.setWaitPump([&] {
                ++original_calls;
                lane.setWaitPump([&] {
                    ++replacement_calls;
                    if (replacement_calls == 1u) {
                        throw std::runtime_error{"callback failure"};
                    }
                    if (not released) {
                        released = true;
                        release.release();
                    }
                });
                throw std::runtime_error{"original pump"};
            });
            bool ran = false;
            const std::error_code error = finishOwnedOperation(
                lane, std::make_unique<RenderLaneOperation>([&]() -> std::error_code {
                    release.acquire();
                    return {};
                }),
                &ran);
            PPR_TEST_ASSERT(ran);
            PPR_TEST_ASSERT(error == std::make_error_code(std::errc::state_not_recoverable));
            PPR_TEST_ASSERT(lane.terminalError() == error);
            PPR_TEST_ASSERT(original_calls == 1u);
            PPR_TEST_ASSERT(replacement_calls >= 2u);
            lane.requestStop();
            PPR_TEST_ASSERT(not lane.join());
        };

        // ------------------------------------------------------------------
        // correlated owned operation settlement
        // ------------------------------------------------------------------

        [[nodiscard]] RenderLaneOperationCompletion awaitOperation(
            RenderLane &lane, const RenderLaneOperationTicket &ticket, std::counting_semaphore<> &wake) {
            for (;;) {
                const auto result = lane.takeOperation(ticket);
                PPR_TEST_ASSERT(result.has_value());
                if (result->has_value()) {
                    return **result;
                }

                PPR_TEST_ASSERT(wake.try_acquire_for(std::chrono::seconds{30}));
            }
        }

        struct SignalOnOperationDestruction {
            std::binary_semaphore &m_destroyed;

            explicit SignalOnOperationDestruction(std::binary_semaphore &destroyed) : m_destroyed(destroyed) {
            }

            ~SignalOnOperationDestruction() {
                m_destroyed.release();
            }
        };

        PPR_UNIT_TEST (owned_operation_wakes_without_frames_and_holds_completed_slot) {
            std::binary_semaphore entered{0}, release{0};
            std::counting_semaphore<> wake{0};
            std::atomic<u32> wake_count{};
            bool released = false;
            std::thread::id operation_thread{};
            RenderLane lane{};
            RenderLane other_lane{};
            PPR_DEFER {
                if (not released) {
                    release.release();
                }

                lane.requestStop();
                other_lane.requestStop();
                std::ignore = lane.join();
                std::ignore = other_lane.join();
            };

            const auto stopped_availability = lane.operationAvailability();
            PPR_TEST_ASSERT(not stopped_availability.m_live and not stopped_availability.m_available);

            PPR_TEST_ASSERT(not lane.start({}, {}, {}, [&] {
                wake_count.fetch_add(1u);
                wake.release();
            }));
            PPR_TEST_ASSERT(not other_lane.start({}, {}, {}, {}));

            const auto idle_availability = lane.operationAvailability();
            PPR_TEST_ASSERT(idle_availability.m_live and idle_availability.m_available);

            const auto input = std::make_shared<const u32>(71u);
            auto operation = std::make_unique<RenderLaneOperation>([&, owned = input]() -> std::error_code {
                entered.release();
                release.acquire();
                operation_thread = std::this_thread::get_id();
                return *owned == 71u ? std::error_code{} : std::make_error_code(std::errc::invalid_argument);
            });
            const auto ticket = lane.tryBeginOperation(operation);
            PPR_TEST_ASSERT(ticket.has_value() and not operation);
            PPR_TEST_ASSERT(entered.try_acquire_for(std::chrono::seconds{30}));

            const auto pending = lane.takeOperation(*ticket);
            PPR_TEST_ASSERT(pending.has_value() and not pending->has_value());
            PPR_TEST_ASSERT(lane.operationStatus(*ticket) == ERenderLaneOperationStatus::pending);

            const auto occupied_availability = lane.operationAvailability();
            PPR_TEST_ASSERT(occupied_availability.m_live and not occupied_availability.m_available);

            PPR_TEST_ASSERT(other_lane.operationStatus(*ticket) == ERenderLaneOperationStatus::invalid);
            const auto wrong_lane_take = other_lane.takeOperation(*ticket);
            PPR_TEST_ASSERT(not wrong_lane_take.has_value() and wrong_lane_take.error() == std::errc::invalid_argument);
            const auto wrong_lane_cancel = other_lane.cancelOperation(*ticket);
            PPR_TEST_ASSERT(
                not wrong_lane_cancel.has_value() and wrong_lane_cancel.error() == std::errc::invalid_argument);

            const auto wrong_lane_wait = other_lane.waitOperation(*ticket);
            PPR_TEST_ASSERT(not wrong_lane_wait and wrong_lane_wait.error() == std::errc::invalid_argument);
            const auto empty_wait = lane.waitOperation(RenderLaneOperationTicket{});
            PPR_TEST_ASSERT(not empty_wait and empty_wait.error() == std::errc::invalid_argument);

            release.release();
            released = true;
            PPR_TEST_ASSERT(wake.try_acquire_for(std::chrono::seconds{30}));

            // Readiness can make a service eligible without consuming the
            // completion or opening the slot to another retained request.
            const RenderLane &observer = lane;
            PPR_TEST_ASSERT(observer.operationStatus(*ticket) == ERenderLaneOperationStatus::completed);
            PPR_TEST_ASSERT(observer.operationStatus(*ticket) == ERenderLaneOperationStatus::completed);
            PPR_TEST_ASSERT(not observer.operationAvailability().m_available);

            auto next = std::make_unique<RenderLaneOperation>([]() -> std::error_code { return {}; });
            const auto busy = lane.tryBeginOperation(next);
            PPR_TEST_ASSERT(not busy.has_value() and busy.error() == std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(static_cast<bool>(next));

            bool sync_ran = true;
            PPR_TEST_ASSERT(
                finishOwnedOperation(
                    lane, std::make_unique<RenderLaneOperation>([]() -> std::error_code { return {}; }), &sync_ran) ==
                std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(not sync_ran);

            const u32 wakes_before_take = wake_count.load();
            const auto completed = lane.takeOperation(*ticket);
            PPR_TEST_ASSERT(completed.has_value() and completed->has_value());
            PPR_TEST_ASSERT((**completed).m_ran and not (**completed).m_cancel_requested);
            PPR_TEST_ASSERT(not (**completed).m_operation_error and not (**completed).m_transport_error);
            PPR_TEST_ASSERT(operation_thread != std::this_thread::get_id());
            PPR_TEST_ASSERT(wake_count.load() >= wakes_before_take + 1u);
            PPR_TEST_ASSERT(observer.operationStatus(*ticket) == ERenderLaneOperationStatus::invalid);
            PPR_TEST_ASSERT(observer.operationAvailability().m_available);

            const auto repeated = lane.takeOperation(*ticket);
            PPR_TEST_ASSERT(not repeated.has_value() and repeated.error() == std::errc::invalid_argument);

            const auto next_ticket = lane.tryBeginOperation(next);
            PPR_TEST_ASSERT(next_ticket.has_value() and not next);

            PPR_TEST_ASSERT(observer.operationStatus(*ticket) == ERenderLaneOperationStatus::invalid);
            const auto stale_take = lane.takeOperation(*ticket);
            PPR_TEST_ASSERT(not stale_take.has_value() and stale_take.error() == std::errc::invalid_argument);
            const auto stale_cancel = lane.cancelOperation(*ticket);
            PPR_TEST_ASSERT(not stale_cancel.has_value() and stale_cancel.error() == std::errc::invalid_argument);

            const auto stale_wait = lane.waitOperation(*ticket);
            PPR_TEST_ASSERT(not stale_wait and stale_wait.error() == std::errc::invalid_argument);

            const auto next_result = lane.waitOperation(*next_ticket);
            PPR_TEST_ASSERT(next_result and next_result->m_ran);
            PPR_TEST_ASSERT(not next_result->m_operation_error and not next_result->m_transport_error);

            const auto repeated_wait = lane.waitOperation(*next_ticket);
            PPR_TEST_ASSERT(not repeated_wait and repeated_wait.error() == std::errc::invalid_argument);

            _.log(
                std::format(
                    "owned lane layout ticket={}/{} completion={}/{} lane={}/{} availability={}/{}",
                    sizeof(RenderLaneOperationTicket), alignof(RenderLaneOperationTicket),
                    sizeof(RenderLaneOperationCompletion), alignof(RenderLaneOperationCompletion), sizeof(RenderLane),
                    alignof(RenderLane), sizeof(RenderLaneOperationAvailability),
                    alignof(RenderLaneOperationAvailability)));
        };

        PPR_UNIT_TEST (world_reader_requires_the_exact_released_sequence) {
            std::atomic<u32> reads{};
            RenderLane lane{};
            PPR_DEFER {
                lane.requestStop();
                std::ignore = lane.join();
            };
            PPR_TEST_ASSERT(not lane.start(
                {},
                [&](const RenderFrameRequest &, RenderFrameResult &) -> std::error_code {
                    ++reads;
                    return {};
                },
                {}, {}));

            const WorldBoundary initial{27u, 32u, 0u, EWorldBoundaryPhase::initial};
            PPR_TEST_ASSERT(not lane.bindWorldBoundary(initial));
            const WorldUpdateTicket first{initial, 1u};
            PPR_TEST_ASSERT(not lane.sealWorldBoundary(first));
            const auto submit_live = [&](const WorldBoundary &boundary) {
                auto request = makeRequest(1u);
                offerLive(request, boundary);
                return lane.submitFrame(std::move(request));
            };
            PPR_TEST_ASSERT(submit_live(initial) == std::errc::device_or_resource_busy);

            PPR_TEST_ASSERT(not lane.releaseWorldBoundary(first));
            PPR_TEST_ASSERT(lane.releaseWorldBoundary(first) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(submit_live(initial) == std::errc::device_or_resource_busy);
            auto invalid = initial;
            invalid.m_released_sequence = 1u;
            PPR_TEST_ASSERT(submit_live(invalid) == std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(submit_live({}) == std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(reads.load() == 0u);

            const WorldBoundary successor{27u, 32u, 1u, EWorldBoundaryPhase::released};
            const WorldUpdateTicket second{successor, 3u};
            const auto snapshot = [&](const WorldUpdateTicket &ticket) {
                auto request = makeRequest(2u);
                offerLive(request, ticket.m_source);
                request.m_grid_stage.m_gpu_particles.emplace();
                auto &world = std::get<WorldOffer>(request.m_grid_stage.m_offer);
                std::get<LiveInputPermit>(world.m_access).m_snapshot_writer_sequence = ticket.m_sequence;
                return lane.submitFrame(std::move(request));
            };

            PPR_TEST_ASSERT(not lane.sealWorldBoundary(second));
            PPR_TEST_ASSERT(snapshot(second) == std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(lane.releaseWorldBoundary(first) == std::errc::invalid_argument);
            PPR_TEST_ASSERT(not lane.releaseWorldBoundary(second));

            const WorldUpdateTicket tick{{27u, 32u, 3u, EWorldBoundaryPhase::released}, 4u};
            PPR_TEST_ASSERT(not lane.sealWorldBoundary(tick, true));
            PPR_TEST_ASSERT(submit_live(tick.m_source) == std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(snapshot({tick.m_source, 5u}) == std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(not snapshot(tick));
            Array<RenderFrameResult> results{};
            PPR_TEST_ASSERT(awaitResult(lane, 2u, results));
            PPR_TEST_ASSERT(reads.load() == 1u);

            lane.publishReleasedScene(ReleasedSceneStamp{tick.m_source, 17u});
            const auto redraw = lane.releasedRedrawPermit(tick);
            PPR_TEST_ASSERT(redraw.has_value());
            const auto submit_redraw = [&](const u64 frame) {
                auto request = makeRequest(frame);
                request.m_grid_stage.m_offer = WorldOffer{tick.m_source.scope(), *redraw};
                return lane.submitFrame(std::move(request));
            };

            // Publishing the solver swaps its buffers. The lane's packed
            // scene remains usable only under the still-active writer.
            lane.noteTickPublication(tick);
            PPR_TEST_ASSERT(snapshot(tick) == std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(submit_live(tick.m_source) == std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(not submit_redraw(3u));
            results.clear();
            PPR_TEST_ASSERT(awaitResult(lane, 3u, results));
            PPR_TEST_ASSERT(reads.load() == 2u);

            PPR_TEST_ASSERT(not lane.releaseWorldBoundary(tick));
            PPR_TEST_ASSERT(snapshot(tick) == std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(submit_redraw(4u) == std::errc::device_or_resource_busy);
        };

        PPR_UNIT_TEST (released_scene_offer_cannot_cross_the_writer_release) {
            std::binary_semaphore entered{0}, resume{0};
            std::counting_semaphore<> wake{0};
            RenderLane lane{};
            bool resumed{};
            PPR_DEFER {
                if (not resumed) {
                    resume.release();
                }

                lane.requestStop();
                std::ignore = lane.join();
            };
            const auto definitely_rejected = std::make_error_code(std::errc::io_error);
            PPR_TEST_ASSERT(not lane.start(
                {},
                [&](const RenderFrameRequest &request, RenderFrameResult &result) {
                    if (request.m_packet->m_frame_id == 1u or request.m_packet->m_frame_id == 4u) {
                        entered.release();
                        resume.acquire();
                    }

                    result.m_scene_source = EFrameSceneSource::live_ab;
                    return request.m_packet->m_frame_id == 3u ? definitely_rejected : std::error_code{};
                },
                {}, [&] { wake.release(); }));

            const WorldBoundary content{31u, 32u, 6u, EWorldBoundaryPhase::released};
            const WorldBoundary source{31u, 32u, 8u, EWorldBoundaryPhase::released};
            PPR_TEST_ASSERT(not lane.bindWorldBoundary(source));
            lane.publishReleasedScene(ReleasedSceneStamp{content, 17u});

            auto preceding = makeRequest(1u);
            offerLive(preceding, source);
            PPR_TEST_ASSERT(not lane.submitFrame(std::move(preceding)));
            PPR_TEST_ASSERT(entered.try_acquire_for(std::chrono::seconds{30}));

            const WorldUpdateTicket writer{source, 9u};
            PPR_TEST_ASSERT(not lane.sealWorldBoundary(writer));
            const auto permit = lane.releasedRedrawPermit(writer);
            PPR_TEST_ASSERT(permit and permit->m_scene.m_content == content and permit->m_writer == writer);

            const auto submit_redraw = [&](const u64 frame, const ReleasedRedrawPermit &redraw) {
                auto request = makeRequest(frame);
                request.m_grid_stage.m_offer = WorldOffer{redraw.m_writer.m_source.scope(), redraw};
                return lane.submitFrame(std::move(request));
            };
            PPR_TEST_ASSERT(submit_redraw(2u, {permit->m_scene, {source, 10u}}) == std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(not submit_redraw(2u, *permit));

            PPR_TEST_ASSERT(not lane.releaseWorldBoundary(writer));
            PPR_TEST_ASSERT(submit_redraw(2u, *permit) == std::errc::device_or_resource_busy);

            const WorldBoundary successor_boundary{31u, 32u, 9u, EWorldBoundaryPhase::released};
            auto successor = makeRequest(3u);
            offerLive(successor, successor_boundary);
            PPR_TEST_ASSERT(not lane.submitFrame(std::move(successor)));
            resume.release();
            resumed = true;

            Array<RenderFrameResult> results{};
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{30};
            while (results.size() < 3u and std::chrono::steady_clock::now() < deadline) {
                const auto error = lane.drainResults(results);
                PPR_TEST_ASSERT(not error or error == definitely_rejected);
                if (results.size() < 3u) {
                    std::ignore = wake.try_acquire_until(deadline);
                }
            }

            PPR_TEST_ASSERT(results.size() == 3u);
            PPR_TEST_ASSERT(results[1u].m_frame_id == 2u and results[1u].m_dropped);
            PPR_TEST_ASSERT(not results[1u].m_execution_sample);
            PPR_TEST_ASSERT(results[2u].m_frame_id == 3u and not results[2u].m_dropped);
            PPR_TEST_ASSERT(
                results[2u].m_scene_source == EFrameSceneSource::live_ab and results[2u].m_execution_sample);
            PPR_TEST_ASSERT(results[2u].m_error == definitely_rejected and not lane.terminalError());

            const WorldUpdateTicket next_writer{successor_boundary, 10u};
            PPR_TEST_ASSERT(not lane.sealWorldBoundary(next_writer));
            const auto still_selectable = lane.releasedRedrawPermit(next_writer);
            PPR_TEST_ASSERT(still_selectable and still_selectable->m_scene.m_content == content);
            PPR_TEST_ASSERT(not lane.releaseWorldBoundary(next_writer));

            const WorldBoundary before_rebind{31u, 32u, 10u, EWorldBoundaryPhase::released};
            auto blocker = makeRequest(4u);
            offerLive(blocker, before_rebind);
            resumed = false;
            PPR_TEST_ASSERT(not lane.submitFrame(std::move(blocker)));
            PPR_TEST_ASSERT(entered.try_acquire_for(std::chrono::seconds{30}));

            const WorldUpdateTicket old_writer{before_rebind, 11u};
            PPR_TEST_ASSERT(not lane.sealWorldBoundary(old_writer));
            const auto old_offer = lane.releasedRedrawPermit(old_writer);
            PPR_TEST_ASSERT(old_offer.has_value());
            PPR_TEST_ASSERT(not submit_redraw(5u, *old_offer));

            PPR_TEST_ASSERT(not lane.releaseWorldBoundary(old_writer));
            PPR_TEST_ASSERT(not lane.bindWorldBoundary({31u, 33u, 0u, EWorldBoundaryPhase::initial}));
            PPR_TEST_ASSERT(submit_redraw(5u, *old_offer) == std::errc::device_or_resource_busy);
            resume.release();
            resumed = true;

            results.clear();
            PPR_TEST_ASSERT(awaitResult(lane, 5u, results, true));
            const auto dropped = std::ranges::find(results, 5u, &RenderFrameResult::m_frame_id);
            PPR_TEST_ASSERT(dropped != results.end() and dropped->m_dropped);
            PPR_TEST_ASSERT(dropped->m_drop_reason == ERenderFrameDrop::stale_boundary);
            PPR_TEST_ASSERT(not dropped->m_execution_sample);
        };

        PPR_UNIT_TEST (retained_operation_survives_duplicate_wakes_and_stop) {
            std::binary_semaphore submitted{0};
            std::atomic<bool> fence_ready{};
            u32 submissions{}, installs{};
            RenderLane lane{};
            PPR_DEFER {
                fence_ready.store(true);
                lane.requestStop();
                std::ignore = lane.join();
            };
            PPR_TEST_ASSERT(not lane.start({}, {}, {}, {}));

            auto operation = std::make_unique<RenderLaneContinuation>([&]() -> Expected<bool> {
                if (submissions == 0u) {
                    ++submissions;
                    submitted.release();
                }

                if (not fence_ready.load()) {
                    return false;
                }

                ++installs;
                return true;
            });
            const auto ticket = lane.tryBeginContinuation(operation);
            PPR_TEST_ASSERT(ticket and not operation);
            PPR_TEST_ASSERT(submitted.try_acquire_for(std::chrono::seconds{30}));

            lane.postControl(RenderControl::Kind::kWake);
            lane.postControl(RenderControl::Kind::kWake);
            PPR_TEST_ASSERT(lane.operationStatus(*ticket) == ERenderLaneOperationStatus::pending);

            lane.requestStop();
            fence_ready.store(true);
            PPR_TEST_ASSERT(not lane.join());

            const auto complete = lane.takeOperation(*ticket);
            PPR_TEST_ASSERT(complete and *complete and (**complete).m_ran);
            PPR_TEST_ASSERT(not (**complete).m_operation_error);
            PPR_TEST_ASSERT(submissions == 1u and installs == 1u);
            const auto duplicate = lane.takeOperation(*ticket);
            PPR_TEST_ASSERT(not duplicate and duplicate.error() == std::errc::invalid_argument);
        };

        PPR_UNIT_TEST (queued_operation_cancel_destroys_captures_before_acknowledgement) {
            std::binary_semaphore entered{0}, release{0};
            bool released = false;
            bool invoked = false;
            bool destroyed = false;
            bool destructor_pending = false;
            bool destructor_settling = false;
            bool destructor_busy = false;
            RenderLaneOperationTicket ticket{};
            RenderLane lane{};
            PPR_DEFER {
                if (not released) {
                    release.release();
                }

                lane.requestStop();
                std::ignore = lane.join();
            };

            PPR_TEST_ASSERT(not lane.start(
                {},
                [&](const RenderFrameRequest &, RenderFrameResult &) -> std::error_code {
                    entered.release();
                    release.acquire();
                    return {};
                },
                {}, {}));
            PPR_TEST_ASSERT(not lane.submitFrame(makeRequest(1u)));
            PPR_TEST_ASSERT(entered.try_acquire_for(std::chrono::seconds{30}));

            // The last owned capture reenters the production APIs during queued
            // cancellation. No internal slot lock may be held across its destruction.
            struct Capture {
                RenderLane &m_lane;
                const RenderLaneOperationTicket &m_ticket;
                bool &m_destroyed;
                bool &m_pending;
                bool &m_settling;
                bool &m_busy;

                ~Capture() {
                    const auto taken = m_lane.takeOperation(m_ticket);
                    m_pending = taken.has_value() and
                                not taken->has_value() and
                                m_lane.operationStatus(m_ticket) == ERenderLaneOperationStatus::pending;

                    const auto cancellation = m_lane.cancelOperation(m_ticket);
                    m_settling = cancellation.has_value() and *cancellation == ERenderLaneCancelDisposition::settling;

                    auto nested = std::make_unique<RenderLaneOperation>([]() -> std::error_code { return {}; });
                    const auto admitted = m_lane.tryBeginOperation(nested);
                    m_busy = not admitted.has_value() and
                             admitted.error() == std::errc::device_or_resource_busy and
                             static_cast<bool>(nested);
                    m_destroyed = true;
                }
            };

            auto capture = std::make_shared<Capture>(
                lane, ticket, destroyed, destructor_pending, destructor_settling, destructor_busy);
            auto operation = std::make_unique<RenderLaneOperation>(
                [&, owned = std::move(capture)]() -> std::error_code {
                    invoked = true;
                    return {};
                });
            const auto admitted = lane.tryBeginOperation(operation);
            PPR_TEST_ASSERT(admitted.has_value());
            ticket = *admitted;

            const auto cancellation = lane.cancelOperation(ticket);
            PPR_TEST_ASSERT(
                cancellation.has_value() and *cancellation == ERenderLaneCancelDisposition::cancelled_before_run);
            PPR_TEST_ASSERT(destroyed and destructor_pending and destructor_settling and destructor_busy);
            PPR_TEST_ASSERT(not invoked);

            const auto completed = lane.waitOperation(ticket);
            PPR_TEST_ASSERT(completed.has_value());
            PPR_TEST_ASSERT(not completed->m_ran and completed->m_cancel_requested);
            PPR_TEST_ASSERT(completed->m_operation_error == std::errc::operation_canceled);
            PPR_TEST_ASSERT(not completed->m_transport_error);

            const auto repeated = lane.cancelOperation(ticket);
            PPR_TEST_ASSERT(not repeated.has_value() and repeated.error() == std::errc::invalid_argument);

            release.release();
            released = true;
        };

        PPR_UNIT_TEST (small_callable_reentry_never_runs_under_slot_lock) {
            // One-pointer, nontrivial callable exercises STL callable lifetime
            // operations directly, including the copyable libc++ fallback.
            struct Probe {
                RenderLane *m_lane{};
                RenderLaneOperationTicket m_invalid_ticket{};
                std::atomic<u32> m_moves{};
                std::atomic<u32> m_destructors{};
                std::atomic<u32> m_calls{};
                std::atomic<u32> m_checks{};
                std::atomic<bool> m_failed{};

                void reenter() noexcept {
                    try {
                        const auto result = m_lane->takeOperation(m_invalid_ticket);
                        if (result.has_value() or result.error() != std::errc::invalid_argument) {
                            m_failed.store(true);
                        }

                        m_checks.fetch_add(1u);
                    } catch (const std::bad_alloc &) {
                        hal::fatalExit("allocation-failure");
                    } catch (...) {
                        // Callable lifetime operations must remain nothrow; the test checks
                        // this observable failure rather than hiding an exception.
                        m_failed.store(true);
                    }
                }
            };

            struct SmallCallable {
                Probe *m_probe{};

                explicit SmallCallable(Probe &probe) noexcept : m_probe(&probe) {
                }

                SmallCallable(const SmallCallable &other) noexcept : m_probe(other.m_probe) {
                    m_probe->reenter();
                }

                SmallCallable(SmallCallable &&other) noexcept : m_probe(other.m_probe) {
                    m_probe->m_moves.fetch_add(1u);
                    m_probe->reenter();
                }

                ~SmallCallable() {
                    m_probe->m_destructors.fetch_add(1u);
                    m_probe->reenter();
                }

                std::error_code operator()() const {
                    m_probe->m_calls.fetch_add(1u);
                    return {};
                }
            };
            static_assert(std::is_nothrow_move_constructible_v<SmallCallable>);

            std::binary_semaphore entered{0}, release{0};
            std::counting_semaphore<> wake{0};
            Probe probe{};
            bool released = false;
            RenderLane lane{};
            probe.m_lane = &lane;
            PPR_DEFER {
                if (not released) {
                    release.release();
                }

                lane.requestStop();
                std::ignore = lane.join();
            };

            PPR_TEST_ASSERT(not lane.start(
                {},
                [&](const RenderFrameRequest &, RenderFrameResult &) -> std::error_code {
                    entered.release();
                    release.acquire();
                    return {};
                },
                {}, [&] { wake.release(); }));
            PPR_TEST_ASSERT(not lane.submitFrame(makeRequest(1u)));
            PPR_TEST_ASSERT(entered.try_acquire_for(std::chrono::seconds{30}));

            SmallCallable queued_callable{probe};
            auto queued = std::make_unique<RenderLaneOperation>(std::move(queued_callable));
            const u32 queued_moves = probe.m_moves.load();
            const u32 queued_destructors = probe.m_destructors.load();

            const auto queued_ticket = lane.tryBeginOperation(queued);
            PPR_TEST_ASSERT(queued_ticket.has_value() and not queued);
            PPR_TEST_ASSERT(probe.m_moves.load() == queued_moves);
            PPR_TEST_ASSERT(probe.m_destructors.load() == queued_destructors);

            const auto cancellation = lane.cancelOperation(*queued_ticket);
            PPR_TEST_ASSERT(
                cancellation.has_value() and *cancellation == ERenderLaneCancelDisposition::cancelled_before_run);

            const auto cancelled = lane.takeOperation(*queued_ticket);
            PPR_TEST_ASSERT(cancelled.has_value() and cancelled->has_value() and not (**cancelled).m_ran);
            PPR_TEST_ASSERT(probe.m_calls.load() == 0u);
            PPR_TEST_ASSERT(probe.m_moves.load() == queued_moves);
            PPR_TEST_ASSERT(probe.m_destructors.load() == queued_destructors + 1u);

            SmallCallable running_callable{probe};
            auto running = std::make_unique<RenderLaneOperation>(std::move(running_callable));
            const u32 running_moves = probe.m_moves.load();
            const u32 running_destructors = probe.m_destructors.load();

            const auto running_ticket = lane.tryBeginOperation(running);
            PPR_TEST_ASSERT(running_ticket.has_value() and not running);

            release.release();
            released = true;

            const auto completed = awaitOperation(lane, *running_ticket, wake);
            PPR_TEST_ASSERT(completed.m_ran and not completed.m_operation_error);
            PPR_TEST_ASSERT(probe.m_calls.load() == 1u and probe.m_moves.load() == running_moves);
            PPR_TEST_ASSERT(probe.m_destructors.load() == running_destructors + 1u);
            PPR_TEST_ASSERT(probe.m_checks.load() >= 4u and not probe.m_failed.load());

            _.log(
                std::format(
                    "small lane callable size={} align={} nothrow_move={}", sizeof(SmallCallable),
                    alignof(SmallCallable), std::is_nothrow_move_constructible_v<SmallCallable>));
        };

        PPR_UNIT_TEST (running_operation_cancel_retains_original_error_and_post_stop_take) {
            std::binary_semaphore entered{0}, release{0};
            bool released = false;
            u32 pumps = 0u;
            const std::error_code original{1234, std::system_category()};
            const auto transport = std::make_error_code(std::errc::io_error);
            RenderLane lane{};
            PPR_DEFER {
                if (not released) {
                    release.release();
                }

                lane.requestStop();
                std::ignore = lane.join();
            };

            PPR_TEST_ASSERT(not lane.start({}, {}, {}, {}));

            auto operation = std::make_unique<RenderLaneOperation>([&]() -> std::error_code {
                entered.release();
                release.acquire();
                throw std::system_error{original};
            });
            const auto ticket = lane.tryBeginOperation(operation);
            PPR_TEST_ASSERT(ticket.has_value());
            PPR_TEST_ASSERT(entered.try_acquire_for(std::chrono::seconds{30}));

            const auto cancellation = lane.cancelOperation(*ticket);
            PPR_TEST_ASSERT(cancellation.has_value() and *cancellation == ERenderLaneCancelDisposition::running);

            const auto pending = lane.takeOperation(*ticket);
            PPR_TEST_ASSERT(pending.has_value() and not pending->has_value());

            lane.setWaitPump([&] {
                if (++pumps == 1u) {
                    throw std::system_error{transport};
                }

                if (not released) {
                    release.release();
                    released = true;
                }
            });

            lane.requestStop();
            auto denied = std::make_unique<RenderLaneOperation>([]() -> std::error_code { return {}; });
            const auto denied_result = lane.tryBeginOperation(denied);
            PPR_TEST_ASSERT(not denied_result.has_value() and denied_result.error() == std::errc::not_connected);
            PPR_TEST_ASSERT(static_cast<bool>(denied));

            PPR_TEST_ASSERT(not lane.join());

            const auto cancellation_after_stop = lane.cancelOperation(*ticket);
            PPR_TEST_ASSERT(
                cancellation_after_stop.has_value() and
                *cancellation_after_stop == ERenderLaneCancelDisposition::completed);

            const auto completed = lane.waitOperation(*ticket);
            PPR_TEST_ASSERT(completed.has_value());
            PPR_TEST_ASSERT(completed->m_ran and completed->m_cancel_requested);
            PPR_TEST_ASSERT(completed->m_operation_error == original);
            PPR_TEST_ASSERT(&completed->m_operation_error.category() == &std::system_category());
            PPR_TEST_ASSERT(completed->m_transport_error == transport);
        };

        PPR_UNIT_TEST (accepted_queued_operation_runs_across_stop) {
            std::binary_semaphore entered{0}, release{0};
            bool released = false;
            u32 calls = 0u;
            RenderLane lane{};
            PPR_DEFER {
                if (not released) {
                    release.release();
                }

                lane.requestStop();
                std::ignore = lane.join();
            };

            PPR_TEST_ASSERT(not lane.start(
                {},
                [&](const RenderFrameRequest &, RenderFrameResult &) -> std::error_code {
                    entered.release();
                    release.acquire();
                    return {};
                },
                {}, {}));
            PPR_TEST_ASSERT(not lane.submitFrame(makeRequest(1u)));
            PPR_TEST_ASSERT(entered.try_acquire_for(std::chrono::seconds{30}));

            auto operation = std::make_unique<RenderLaneOperation>([&]() -> std::error_code {
                ++calls;
                return {};
            });
            const auto ticket = lane.tryBeginOperation(operation);
            PPR_TEST_ASSERT(ticket.has_value());

            lane.requestStop();
            const auto closed_availability = lane.operationAvailability();
            PPR_TEST_ASSERT(not closed_availability.m_live and not closed_availability.m_available);
            PPR_TEST_ASSERT(lane.operationStatus(*ticket) == ERenderLaneOperationStatus::pending);

            release.release();
            released = true;
            PPR_TEST_ASSERT(not lane.join());

            PPR_TEST_ASSERT(lane.operationStatus(*ticket) == ERenderLaneOperationStatus::completed);

            const auto completed = lane.takeOperation(*ticket);
            PPR_TEST_ASSERT(completed.has_value() and completed->has_value());
            PPR_TEST_ASSERT((**completed).m_ran and not (**completed).m_cancel_requested);
            PPR_TEST_ASSERT(not (**completed).m_operation_error and not (**completed).m_transport_error);
            PPR_TEST_ASSERT(calls == 1u);
            PPR_TEST_ASSERT(lane.operationStatus(*ticket) == ERenderLaneOperationStatus::invalid);
            PPR_TEST_ASSERT(not lane.operationAvailability().m_live);
        };

        PPR_UNIT_TEST (sync_pumped_reentry_cannot_replace_unconsumed_completion) {
            std::binary_semaphore release{0}, destroyed{0};
            std::counting_semaphore<> wake{0};
            std::atomic<u32> wakes{};
            bool released = false;
            bool reentered = false;
            bool destroyed_observed = false;
            bool nested_ran = true;
            u32 nested_calls = 0u;
            std::error_code nested_error{};
            const std::error_code original{1234, std::system_category()};
            RenderLane lane{};
            PPR_DEFER {
                if (not released) {
                    release.release();
                }

                lane.requestStop();
                std::ignore = lane.join();
            };

            PPR_TEST_ASSERT(not lane.start({}, {}, {}, [&] {
                wakes.fetch_add(1u);
                wake.release();
            }));

            lane.setWaitPump([&] {
                if (reentered) {
                    return;
                }

                reentered = true;
                release.release();
                released = true;

                destroyed_observed = destroyed.try_acquire_for(std::chrono::seconds{30});

                nested_error = finishOwnedOperation(
                    lane, std::make_unique<RenderLaneOperation>([&]() -> std::error_code {
                        ++nested_calls;
                        return {};
                    }),
                    &nested_ran);
            });

            auto capture = std::make_shared<SignalOnOperationDestruction>(destroyed);
            bool ran = false;
            const auto error = finishOwnedOperation(
                lane, std::make_unique<RenderLaneOperation>([&, owned = std::move(capture)]() -> std::error_code {
                    release.acquire();
                    return original;
                }),
                &ran);
            PPR_TEST_ASSERT(reentered and destroyed_observed and ran);
            PPR_TEST_ASSERT(error == original);
            PPR_TEST_ASSERT(nested_error == std::errc::device_or_resource_busy and not nested_ran);
            PPR_TEST_ASSERT(nested_calls == 0u);

            // Completion publication can wake its waiter before the worker's
            // hint runs. Wait for both durable-completion and slot-release hints.
            PPR_TEST_ASSERT(wake.try_acquire_for(std::chrono::seconds{30}));
            PPR_TEST_ASSERT(wake.try_acquire_for(std::chrono::seconds{30}));
            PPR_TEST_ASSERT(wakes.load() >= 2u);
            PPR_TEST_ASSERT(lane.operationAvailability().m_available);

            PPR_TEST_ASSERT(not finishOwnedOperation(
                lane, std::make_unique<RenderLaneOperation>([&]() -> std::error_code {
                    ++nested_calls;
                    return {};
                }),
                &nested_ran));
            PPR_TEST_ASSERT(nested_ran and nested_calls == 1u);
        };

        PPR_UNIT_TEST (running_sync_timeout_retains_slot_until_capture_destruction) {
            std::binary_semaphore entered{0}, release{0}, destroyed{0};
            std::counting_semaphore<> wake{0};
            bool released = false;
            bool observed_entered = false;
            bool pump_entered = false;
            RenderLane lane{};
            PPR_DEFER {
                if (not released) {
                    release.release();
                }

                lane.requestStop();
                std::ignore = lane.join();
            };

            PPR_TEST_ASSERT(not lane.start({}, {}, {}, [&] { wake.release(); }));

            lane.setWaitPump([&] {
                if (pump_entered) {
                    return;
                }

                // Ensure the worker has claimed the operation before allowing
                // the existing real 30-second policy to expire. No test deadline knob.
                pump_entered = true;
                observed_entered = entered.try_acquire_for(std::chrono::seconds{30});
            });

            auto capture = std::make_shared<SignalOnOperationDestruction>(destroyed);
            bool ran = true;
            const auto error = finishOwnedOperation(
                lane, std::make_unique<RenderLaneOperation>([&, owned = std::move(capture)]() -> std::error_code {
                    entered.release();
                    release.acquire();
                    return {};
                }),
                &ran);
            PPR_TEST_ASSERT(error == std::errc::timed_out and not ran);
            PPR_TEST_ASSERT(observed_entered);
            PPR_TEST_ASSERT(not destroyed.try_acquire());

            auto next = std::make_unique<RenderLaneOperation>([]() -> std::error_code { return {}; });
            const auto busy = lane.tryBeginOperation(next);
            PPR_TEST_ASSERT(not busy.has_value() and busy.error() == std::errc::device_or_resource_busy);
            PPR_TEST_ASSERT(static_cast<bool>(next));

            release.release();
            released = true;
            PPR_TEST_ASSERT(destroyed.try_acquire_for(std::chrono::seconds{30}));

            // The timeout wake may precede the completion wake. Retry only on
            // durable busy, waiting for a wake between attempts.
            auto next_ticket = lane.tryBeginOperation(next);
            while (not next_ticket.has_value()) {
                PPR_TEST_ASSERT(next_ticket.error() == std::errc::device_or_resource_busy);
                PPR_TEST_ASSERT(wake.try_acquire_for(std::chrono::seconds{30}));
                next_ticket = lane.tryBeginOperation(next);
            }

            const auto completed = awaitOperation(lane, *next_ticket, wake);
            PPR_TEST_ASSERT(completed.m_ran and not completed.m_operation_error);
            PPR_TEST_ASSERT(completed.m_transport_error == std::errc::timed_out);
        };

        // ------------------------------------------------------------------
        // frame result settlement
        // ------------------------------------------------------------------

        PPR_UNIT_TEST (queued_wait_timeout_cancels_owned_capture_and_rejects_reentry) {
            std::binary_semaphore entered{0}, release{0}, destroyed{0};
            bool released = false, invoked = false, reentered = false;
            RenderLane lane{};
            PPR_DEFER {
                if (not released) {
                    release.release();
                }

                lane.requestStop();
                std::ignore = lane.join();
            };

            PPR_TEST_ASSERT(not lane.start(
                {},
                [&](const RenderFrameRequest &, RenderFrameResult &) -> std::error_code {
                    entered.release();
                    release.acquire();
                    return {};
                },
                {}, {}));
            PPR_TEST_ASSERT(not lane.submitFrame(makeRequest(1u)));
            PPR_TEST_ASSERT(entered.try_acquire_for(std::chrono::seconds{30}));

            auto capture = std::make_shared<SignalOnOperationDestruction>(destroyed);
            auto operation = std::make_unique<RenderLaneOperation>(
                [&, owned = std::move(capture)]() -> std::error_code {
                    invoked = true;
                    return {};
                });
            const auto ticket = lane.tryBeginOperation(operation);
            PPR_TEST_ASSERT(ticket.has_value() and not operation);

            lane.setWaitPump([&] {
                if (reentered)
                    return;

                reentered = true;
                const auto nested = lane.waitOperation(*ticket);
                PPR_TEST_ASSERT(not nested and nested.error() == std::errc::device_or_resource_busy);
            });

            // Keep the existing real30s lifecycle policy. The frame owns the lane,
            // so the operation must remain queued until the timeout cancels it.
            const auto completed = lane.waitOperation(*ticket);
            PPR_TEST_ASSERT(completed.has_value());
            PPR_TEST_ASSERT(not completed->m_ran and completed->m_cancel_requested);
            PPR_TEST_ASSERT(completed->m_operation_error == std::errc::timed_out);
            PPR_TEST_ASSERT(completed->m_transport_error == std::errc::timed_out);
            PPR_TEST_ASSERT(reentered and not invoked and destroyed.try_acquire());
            PPR_TEST_ASSERT(lane.operationAvailability().m_available);

            const auto consumed = lane.waitOperation(*ticket);
            PPR_TEST_ASSERT(not consumed and consumed.error() == std::errc::invalid_argument);

            release.release();
            released = true;
            lane.requestStop();
            PPR_TEST_ASSERT(not lane.join());
        };

        PPR_UNIT_TEST (saturated_results_preserve_order_and_exactly_once_delivery) {
            std::counting_semaphore<> wake{0};
            RenderLane lane{};
            PPR_TEST_ASSERT(not lane.start(
                {}, [](const RenderFrameRequest &, RenderFrameResult &) -> std::error_code { return {}; }, {},
                [&] { wake.release(); }));
            PPR_DEFER {
                lane.requestStop();
                std::ignore = lane.join();
            };
            // Fill the receipt window before each drain. A busy submit must
            // produce no result, and consuming the receipts must reopen admission.
            constexpr u64 count = 256u;
            constexpr u64 window = FrameRequestSlots::kCapacity;
            static_assert(count % window == 0u);
            Array<RenderFrameResult> results{};
            for (u64 first = 1u; first <= count; first += window) {
                for (u64 frame = first; frame < first + window; ++frame) {
                    auto request = makeRequest(frame);
                    request.m_reservation_epoch = 9u;
                    PPR_TEST_ASSERT(not lane.submitFrame(std::move(request)));
                    PPR_TEST_ASSERT(wake.try_acquire_for(std::chrono::seconds{30}));
                }

                PPR_TEST_ASSERT(lane.submitFrame(makeRequest(count + 1u)) == std::errc::device_or_resource_busy);
                PPR_TEST_ASSERT(not lane.drainResults(results));
                PPR_TEST_ASSERT(results.size() == window);
                for (u64 index = 0u; index < window; ++index) {
                    PPR_TEST_ASSERT(results[index].m_frame_id == first + index);
                    PPR_TEST_ASSERT(results[index].m_reservation_epoch == 9u);
                    PPR_TEST_ASSERT(results[index].m_reservation_frame_id == first + index);
                    PPR_TEST_ASSERT(not results[index].m_dropped and not results[index].m_error);
                }

                results.clear();
                PPR_TEST_ASSERT(not lane.drainResults(results) and results.empty());
            }

            lane.requestStop();
            PPR_TEST_ASSERT(not lane.join());
            PPR_TEST_ASSERT(not lane.terminalError());
        };

        PPR_UNIT_TEST (stage_results_round_trip_with_their_fates) {
            // The three ordered stage settlements travel as values on the
            // existing reliable result transport: distinct fence values,
            // explicit fates/errors and the aggregate accepted value survive
            // the handoff unchanged (no device, no borrowed owner).
            std::counting_semaphore<> wake{0};
            RenderLane lane{};
            PPR_TEST_ASSERT(not lane.start(
                {},
                [](const RenderFrameRequest &, RenderFrameResult &result) -> std::error_code {
                    result.m_active_elapsed = std::chrono::milliseconds{321};
                    result.m_stages[kRenderStageScene].m_submission = 41u;
                    result.m_stages[kRenderStageScene].m_settlement = FrameSettlement::kSubmitted;
                    result.m_stages[kRenderStageResolve].m_error = std::make_error_code(
                        std::errc::device_or_resource_busy);
                    result.m_stages[kRenderStagePresent].m_error = std::make_error_code(
                        std::errc::resource_unavailable_try_again);
                    result.m_submit_value = aggregateAcceptedSubmission(result.m_stages);
                    return std::make_error_code(std::errc::device_or_resource_busy);
                },
                {}, [&] { wake.release(); }));
            PPR_DEFER {
                lane.requestStop();
                std::ignore = lane.join();
            };

            RenderFrameRequest request = makeRequest(5u);
            request.m_reservation_epoch = 3u;
            request.m_reservation_frame_id = 5u;
            PPR_TEST_ASSERT(not lane.submitFrame(std::move(request)));
            PPR_TEST_ASSERT(wake.try_acquire_for(std::chrono::seconds{30}));

            Array<RenderFrameResult> results{};
            PPR_TEST_ASSERT(awaitResult(lane, 5u, results));
            PPR_TEST_ASSERT(results.size() == 1u);
            const RenderFrameResult &result = results.front();
            PPR_TEST_ASSERT(result.m_stages.size() == kRenderStageCount);
            PPR_TEST_ASSERT(result.m_stages[kRenderStageScene].m_submission == 41u);
            PPR_TEST_ASSERT(result.m_stages[kRenderStageScene].m_settlement == FrameSettlement::kSubmitted);
            PPR_TEST_ASSERT(result.m_stages[kRenderStageResolve].m_settlement == FrameSettlement::kRejected);
            PPR_TEST_ASSERT(
                result.m_stages[kRenderStageResolve].m_error ==
                std::make_error_code(std::errc::device_or_resource_busy));
            PPR_TEST_ASSERT(
                result.m_stages[kRenderStagePresent].m_error ==
                std::make_error_code(std::errc::resource_unavailable_try_again));
            PPR_TEST_ASSERT(result.m_submit_value == 41u);
            PPR_TEST_ASSERT(aggregateAcceptedSubmission(result.m_stages) == 41u);
            PPR_TEST_ASSERT(result.m_active_elapsed == std::chrono::milliseconds{321});
            PPR_TEST_ASSERT(result.m_error == std::make_error_code(std::errc::device_or_resource_busy));
            PPR_TEST_ASSERT(not result.m_submit_possibly_executed);
            PPR_TEST_ASSERT(
                reinterpret_cast<std::uintptr_t>(result.m_stages.data()) % alignof(RenderStageResult) == 0u);
        };

        PPR_UNIT_TEST (throwing_wake_keeps_terminal_and_results_observable) {
            // Item 14 exclusion: IPlatform::wakeNativeEvents is noexcept. Throwing from that native
            // boundary terminates by design; changing its signature is not a test seam. The injectable
            // RenderLaneWake callback below still covers a failed wake hint without weakening that contract.
            std::atomic<bool> fail_sweep{false};
            std::atomic<u32> wakes{0u};
            RenderLane lane{};
            PPR_TEST_ASSERT(not lane.start(
                {},
                [&](const RenderFrameRequest &, RenderFrameResult &) -> std::error_code {
                    fail_sweep.store(true, std::memory_order_release);
                    return {};
                },
                [&](u32 &outstanding) -> std::error_code {
                    outstanding = 0u;
                    return fail_sweep.load(std::memory_order_acquire) ? std::make_error_code(std::errc::io_error)
                                                                      : std::error_code{};
                },
                [&] {
                    wakes.fetch_add(1u, std::memory_order_relaxed);
                    throw std::runtime_error{"callback failure"};
                }));
            PPR_DEFER {
                lane.requestStop();
                std::ignore = lane.join();
            };
            PPR_TEST_ASSERT(not lane.submitFrame(makeRequest(17u)));
            Array<RenderFrameResult> results{};
            // Bounded polling succeeds without relying on the failed wake hint.
            PPR_TEST_ASSERT(awaitResult(lane, 17u, results));
            PPR_TEST_ASSERT(results.size() == 1u);
            PPR_TEST_ASSERT(results[0].m_sweep_error == std::make_error_code(std::errc::io_error));
            PPR_TEST_ASSERT(lane.terminalError() == std::make_error_code(std::errc::io_error));
            lane.requestStop();
            PPR_TEST_ASSERT(not lane.join());
            PPR_TEST_ASSERT(not lane.isRunning());
            PPR_TEST_ASSERT(wakes.load(std::memory_order_relaxed) >= 1u);
            results.clear();
            PPR_TEST_ASSERT(not lane.drainResults(results));
            PPR_TEST_ASSERT(results.empty());
        };

        PPR_UNIT_TEST (lane_credit_return_wakes_main) {
            // 2.B credit-return wakeup: every executed frame wakes main
            // through the hint callback (the admission pulse in production).
            RenderLane lane{};
            CountingExecutor executor{};
            std::atomic<u32> wakes{0u};
            PPR_TEST_ASSERT(not lane.start(
                RenderLaneOperation{[]() -> std::error_code { return default_value_v; }},
                RenderFrameExecutor{[&](const RenderFrameRequest &request, RenderFrameResult &result) {
                    return executor(request, result);
                }},
                RenderLaneSweep{[](u32 &out_outstanding) -> std::error_code {
                    out_outstanding = 0u;
                    return default_value_v;
                }},
                RenderLaneWake{[&]() noexcept { wakes.fetch_add(1u, std::memory_order_acq_rel); }}));
            PPR_DEFER {
                lane.requestStop();
                lane.join();
            };

            const u32 wakes_before = wakes.load(std::memory_order_acquire);
            PPR_TEST_ASSERT(not lane.submitFrame(makeRequest(11u)));
            Array<RenderFrameResult> scratch{};
            PPR_TEST_ASSERT(awaitResult(lane, 11u, scratch));
            PPR_TEST_ASSERT(wakes.load(std::memory_order_acquire) > wakes_before);
        };

        PPR_UNIT_TEST (lane_control_wake_without_work) {
            // 2.B real-jthread wake: a control-only wake cuts the
            // multiplex wait short without any frame queued; the lane keeps
            // serving frames afterwards (control is independent of frame
            // capacity in both directions).
            RenderLane lane{};
            CountingExecutor executor{};
            std::atomic<u32> wakes{0u};
            PPR_TEST_ASSERT(not lane.start(
                RenderLaneOperation{[]() -> std::error_code { return default_value_v; }},
                RenderFrameExecutor{[&](const RenderFrameRequest &request, RenderFrameResult &result) {
                    return executor(request, result);
                }},
                RenderLaneSweep{[](u32 &out_outstanding) -> std::error_code {
                    out_outstanding = 0u;
                    return default_value_v;
                }},
                RenderLaneWake{[&]() noexcept { wakes.fetch_add(1u, std::memory_order_acq_rel); }}));
            PPR_DEFER {
                lane.requestStop();
                lane.join();
            };

            const u32 wakes_before = wakes.load(std::memory_order_acquire);
            lane.postControl(RenderControl::Kind::kConfigChanged);
            // The config wake arrives promptly (bounded spin); it must not
            // disturb later frames.
            bool config_observed = false;
            for (int spin = 0; spin < 500 and not config_observed; ++spin) {
                config_observed = wakes.load(std::memory_order_acquire) > wakes_before;
                std::this_thread::sleep_for(std::chrono::milliseconds{2});
            }
            PPR_TEST_ASSERT(config_observed);

            PPR_TEST_ASSERT(not lane.submitFrame(makeRequest(13u)));
            Array<RenderFrameResult> scratch{};
            PPR_TEST_ASSERT(awaitResult(lane, 13u, scratch));
        };

        PPR_UNIT_TEST (lane_full_queue_exit_never_blocks) {
            // Hold one frame in execution so the receipt-bearing frame is
            // definitely queued when exit closes admission.
            std::binary_semaphore entered{0}, resume{0};
            RenderLane lane{};
            PPR_TEST_ASSERT(not lane.start(
                {},
                [&](const RenderFrameRequest &request, RenderFrameResult &) -> std::error_code {
                    if (request.m_packet->m_frame_id == 20u) {
                        entered.release();
                        resume.acquire();
                    }

                    return {};
                },
                {}, {}));

            bool resumed = false;
            PPR_DEFER {
                if (not resumed) {
                    lane.requestStop();
                    resume.release();
                }
            };

            PPR_TEST_ASSERT(not lane.submitFrame(makeRequest(20u)));
            PPR_TEST_ASSERT(entered.try_acquire_for(std::chrono::seconds{30}));

            auto counted = makeRequest(21u);
            counted.m_grid_stage.m_ack_seed = 7u;
            counted.m_grid_stage.m_ack_chunk_ids.push_back(13u);
            counted.m_grid_stage.m_ack_revisions.push_back(41u);
            PPR_TEST_ASSERT(not lane.submitFrame(std::move(counted)));
            constexpr u64 first_busy = 20u + FrameRequestSlots::kCapacity;
            for (u64 frame = 22u; frame < first_busy; ++frame) {
                PPR_TEST_ASSERT(not lane.submitFrame(makeRequest(frame)));
            }
            PPR_TEST_ASSERT(lane.submitFrame(makeRequest(first_busy)) == std::errc::device_or_resource_busy);

            // Exit and closed admission both return while the worker is parked.
            lane.requestStop();
            PPR_TEST_ASSERT(lane.submitFrame(makeRequest(first_busy)) == std::errc::operation_canceled);
            resume.release();
            resumed = true;
            PPR_TEST_ASSERT(not lane.join());
            PPR_TEST_ASSERT(not lane.isRunning());
            PPR_TEST_ASSERT(lane.droppedCount() >= 1u);

            Array<RenderFrameResult> results{};
            PPR_TEST_ASSERT(lane.drainResults(results) == std::errc::operation_canceled);
            PPR_TEST_ASSERT(results.size() == FrameRequestSlots::kCapacity);
            PPR_TEST_ASSERT(results.front().m_frame_id == 20u and not results.front().m_dropped);
            for (u64 index = 1u; index < results.size(); ++index) {
                const auto &result = results[index];
                PPR_TEST_ASSERT(result.m_frame_id == 20u + index and result.m_dropped);
                PPR_TEST_ASSERT(result.m_error == std::errc::operation_canceled);
            }

            const auto &settlement = results[1u];
            PPR_TEST_ASSERT(settlement.m_grid_ack_seed == 7u);
            PPR_TEST_ASSERT(settlement.gridAckChunkIds().size() == 1u and settlement.gridAckChunkIds()[0u] == 13u);
            PPR_TEST_ASSERT(settlement.gridAckRevisions().size() == 1u and settlement.gridAckRevisions()[0u] == 41u);
        };

        PPR_UNIT_TEST (stop_before_publication_rejects_the_frame) {
            struct StopOnTimestamp final : ITimerClock {
                RenderLane *m_lane{};
                mutable bool m_invoked{};
                mutable std::error_code m_join_error{};

                [[nodiscard]] TimePoint now() const noexcept override {
                    if (m_lane and not std::exchange(m_invoked, true)) {
                        m_lane->requestStop();
                        m_join_error = m_lane->join();
                    }

                    return {};
                }
            } clock;

            RenderLane lane{clock};
            PPR_TEST_ASSERT(not lane.start({}, {}, {}, {}));
            clock.m_lane = &lane;

            PPR_TEST_ASSERT(lane.submitFrame(makeRequest(1u)) == std::errc::operation_canceled);
            PPR_TEST_ASSERT(clock.m_invoked and not clock.m_join_error);

            Array<RenderFrameResult> results{};
            PPR_TEST_ASSERT(not lane.drainResults(results) and results.empty());
        };

        PPR_UNIT_TEST (ui_growth_skips_slots_released_after_the_control_pass) {
            FrameRequestSlots slots;
            std::array<FrameReceipt, FrameRequestSlots::kCapacity> receipts{};
            for (auto &receipt: receipts) {
                auto handle = slots.reserve();
                PPR_TEST_ASSERT(handle.has_value());
                receipt = std::move(*handle).finish();
            }

            constexpr DetachedUiCapacity capacity{.m_font_bytes = 64u};
            receipts.back() = {};
            PPR_TEST_ASSERT(not slots.provisionUi(capacity));
            receipts.front() = {};

            auto ready = slots.reserve();
            PPR_TEST_ASSERT(ready and ready->request().m_ui.m_font_pixels.capacity() >= capacity.m_font_bytes);

            ERenderFrameDrop reason{};
            PPR_TEST_ASSERT(not slots.reserve(&reason) and reason == ERenderFrameDrop::client_capacity);

            PPR_TEST_ASSERT(not slots.provisionUi(capacity));
            auto recovered = slots.reserve();
            PPR_TEST_ASSERT(recovered and recovered->request().m_ui.m_font_pixels.capacity() >= capacity.m_font_bytes);
        };

        PPR_UNIT_TEST (delivered_receipt_keeps_its_generation_under_slot_pressure) {
            RenderLane lane;
            PPR_TEST_ASSERT(not lane.start(
                {}, [](const RenderFrameRequest &, RenderFrameResult &) { return std::error_code{}; }, {}, {}));
            PPR_DEFER {
                lane.requestStop();
                lane.join();
            };

            auto request = makeRequest(1u);
            request.m_grid_stage.m_ack_chunk_ids.push_back(17u);
            request.m_grid_stage.m_ack_revisions.push_back(25u);
            PPR_TEST_ASSERT(not lane.submitFrame(std::move(request)));

            Array<RenderFrameResult> results{};
            PPR_TEST_ASSERT(awaitResult(lane, 1u, results));
            PPR_TEST_ASSERT(results.size() == 1u);
            const auto prior = results.front().m_receipt.id();
            PPR_TEST_ASSERT(prior.m_generation != 0u);

            std::array<std::optional<FrameRequestHandle>, FrameRequestSlots::kCapacity - 1u> building{};
            for (auto &entry: building) {
                auto handle = lane.reserveFrame();
                PPR_TEST_ASSERT(handle.has_value());
                entry.emplace(std::move(*handle));
            }

            PPR_TEST_ASSERT(not lane.reserveFrame());
            PPR_TEST_ASSERT(results.front().gridAckChunkIds()[0u] == 17u);
            PPR_TEST_ASSERT(results.front().gridAckRevisions()[0u] == 25u);
            results.clear();

            auto recycled = lane.reserveFrame();
            PPR_TEST_ASSERT(recycled.has_value());
            const auto next = std::move(*recycled).finish().id();
            PPR_TEST_ASSERT(next.m_index == prior.m_index and next.m_generation == prior.m_generation + 1u);
        };

        // G2-3 wake boundary incl. exit: with work outstanding (lane parked
        // in the bounded waitFor quantum loop) AND at the idle wait, the
        // exit control cuts the park short in both cases — every notify is
        // published under the park mutex, so a signal between the predicate
        // check and the park can never be lost.
        PPR_UNIT_TEST (lane_exit_wake_covers_idle_and_inflight_parks) {
            {
                // Inflight case: the executor parks, so the frame is never
                // retired and the lane's estimate stays nonzero — the main
                // wait loop uses waitFor. A stop from another thread must
                // still terminate the worker promptly.
                RenderLane lane{};
                std::atomic<u64> entered{0u};
                std::binary_semaphore gate{0};
                PPR_TEST_ASSERT(not lane.start(
                    RenderLaneOperation{[]() -> std::error_code { return default_value_v; }},
                    RenderFrameExecutor{[&](const RenderFrameRequest &, RenderFrameResult &result) {
                        entered.fetch_add(1u, std::memory_order_acq_rel);
                        gate.acquire();
                        result.m_submit_value = kFenceValueNone;
                        return default_value_v;
                    }},
                    RenderLaneSweep{[](u32 &out_outstanding) -> std::error_code {
                        out_outstanding = 1u;
                        return default_value_v;
                    }},
                    RenderLaneWake{[]() noexcept {}}));
                PPR_TEST_ASSERT(not lane.submitFrame(makeRequest(51u)));
                for (int spin = 0; spin < 500 and entered.load(std::memory_order_acquire) == 0u; ++spin) {
                    std::this_thread::sleep_for(std::chrono::milliseconds{2});
                }
                PPR_TEST_ASSERT(entered.load(std::memory_order_acquire) == 1u);
                lane.requestStop();
                gate.release();
                const auto started = std::chrono::steady_clock::now();
                std::ignore = lane.join();
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - started);
                PPR_TEST_ASSERT(not lane.isRunning());
                PPR_TEST_ASSERT(elapsed.count() < 25000);
            }
            {
                // Idle case: no frames, estimate zero — the lane parks in
                // the plain wait. Exit must still wake it.
                RenderLane lane{};
                PPR_TEST_ASSERT(not lane.start(
                    RenderLaneOperation{[]() -> std::error_code { return default_value_v; }},
                    RenderFrameExecutor{
                        [](const RenderFrameRequest &, RenderFrameResult &) { return default_value_v; }},
                    RenderLaneSweep{[](u32 &out_outstanding) -> std::error_code {
                        out_outstanding = 0u;
                        return default_value_v;
                    }},
                    RenderLaneWake{[]() noexcept {}}));
                lane.requestStop();
                const auto started = std::chrono::steady_clock::now();
                std::ignore = lane.join();
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - started);
                PPR_TEST_ASSERT(not lane.isRunning());
                PPR_TEST_ASSERT(elapsed.count() < 25000);
            }
        };

        // G2-5 destruction order: the worker is joined while every mutex,
        // cv, callback, and atomic it touches is still alive — the join
        // now happens before those members are destroyed. A lane destroyed
        // with a frame in flight must stop, join, and tear down cleanly.
        PPR_UNIT_TEST (destruction_with_live_work_joins_before_members_die) {
            std::atomic<u64> entered{0u};
            std::binary_semaphore gate{0};
            std::atomic<u64> completed{0u};
            {
                RenderLane lane{};
                PPR_TEST_ASSERT(not lane.start(
                    RenderLaneOperation{[]() -> std::error_code { return default_value_v; }},
                    RenderFrameExecutor{[&](const RenderFrameRequest &, RenderFrameResult &result) {
                        entered.fetch_add(1u, std::memory_order_acq_rel);
                        gate.acquire();
                        result.m_submit_value = kFenceValueNone;
                        completed.fetch_add(1u, std::memory_order_acq_rel);
                        return default_value_v;
                    }},
                    RenderLaneSweep{[](u32 &out_outstanding) -> std::error_code {
                        out_outstanding = 0u;
                        return default_value_v;
                    }},
                    RenderLaneWake{[]() noexcept {}}));
                PPR_TEST_ASSERT(not lane.submitFrame(makeRequest(61u)));
                for (int spin = 0; spin < 500 and entered.load(std::memory_order_acquire) == 0u; ++spin) {
                    std::this_thread::sleep_for(std::chrono::milliseconds{2});
                }
                PPR_TEST_ASSERT(entered.load(std::memory_order_acquire) == 1u);
                gate.release();
                // Let the in-flight frame drain, then destroy WITHOUT an
                // explicit requestStop/join: ~RenderLane must still join
                // the worker before its sync/callback members die.
                for (int spin = 0; spin < 500 and completed.load(std::memory_order_acquire) == 0u; ++spin) {
                    std::this_thread::sleep_for(std::chrono::milliseconds{2});
                }
            }
            PPR_TEST_ASSERT(completed.load(std::memory_order_acquire) == 1u);
        };

        PPR_UNIT_TEST (idle_continuation_can_start_gpu_retirement) {
            std::binary_semaphore retired{0};
            u32 calls{}, sweeps{};
            bool submitted{};
            RenderLane lane{};

            PPR_TEST_ASSERT(not lane.start(
                {}, {}, RenderLaneSweep{[&](u32 &outstanding) {
                    if (submitted) {
                        ++sweeps;
                        if (sweeps == 2u) {
                            retired.release();
                        }
                    }

                    outstanding = submitted and sweeps == 1u ? 1u : 0u;
                    return std::error_code{};
                }},
                {}));

            auto operation = std::make_unique<RenderLaneContinuation>([&]() -> Expected<bool> {
                // Remain pending through the first control turn. The timed
                // retry submits without another frame or control to wake it.
                submitted = ++calls == 3u;
                return submitted;
            });
            const auto admitted = lane.tryBeginContinuation(operation);
            PPR_TEST_ASSERT(admitted and not operation);
            PPR_TEST_ASSERT(retired.try_acquire_for(std::chrono::seconds{2}));

            lane.requestStop();
            PPR_TEST_ASSERT(not lane.join());
        };

        // SUPERSEDED as Gate-2 item-4 evidence (kept as a lane-transport
        // unit precedent only): this test proves the admission estimate
        // with a synthetic sweep/executor and counts construction INSIDE
        // the lane executor. Item 4 is now proven instead by the
        // lane-enabled offscreen run-gate fixture in App.RunGate.Tests.cpp
        // (real Application::run() admission, real offscreen submissions
        // held GPU-pending, construction counted at the START of the
        // derived client update). Do not cite this test for item 4.
        //
        // G2-6 lane-enabled admission window (third-construction gate):
        // the real lane worker plus the deterministic queue-gate fence
        // design (host-signalled retirement ledger + gated executor —
        // the same shape as the B3' queue-gate evidence in
        // App.FrameFence.Tests.cpp) proves the lane-published admission
        // estimate holds the construction count at two across the
        // paused-worker and CPU-settled/GPU-pending states, and that
        // retirement reopens admission. No window, no GPU: the sweep
        // callback stands in for fence retirement.
        //
        // Exact-once scope: each admission's result echoes its
        // (epoch, frame id) reservation identity exactly once (asserted).
        // Drop/cancel settlement rides the teardown/queued-drain paths
        // already covered above; the ambiguous-submit (possibly-executed)
        // outcome is an Application-side settlement quarantine, covered at
        // that layer — both noted, not duplicated here.
        PPR_UNIT_TEST (third_construction_waits_for_lane_retirement) {
            RenderLane lane{};
            std::atomic<u64> constructed{0u};
            // Charged-but-not-retired ledger standing in for the GPU:
            // the frame leaves exactly once, when the host opens the gate.
            std::atomic<u32> gpu_outstanding{0u};
            std::atomic<bool> pause_on_enter{false};
            std::binary_semaphore executor_pause{0};

            PPR_TEST_ASSERT(not lane.start(
                RenderLaneOperation{[]() -> std::error_code { return default_value_v; }},
                RenderFrameExecutor{[&](const RenderFrameRequest &, RenderFrameResult &result) {
                    const u64 n = constructed.fetch_add(1u, std::memory_order_acq_rel) + 1u;
                    if (pause_on_enter.load(std::memory_order_acquire) and n == 2u) {
                        // Paused-worker state: f2 has been constructed but
                        // the worker stalls before settlement.
                        executor_pause.acquire();
                    }
                    gpu_outstanding.fetch_add(1u, std::memory_order_acq_rel);
                    result.m_submit_value = kFenceValueNone;
                    return default_value_v;
                }},
                RenderLaneSweep{[&](u32 &out_outstanding) -> std::error_code {
                    out_outstanding = gpu_outstanding.load(std::memory_order_acquire);
                    return default_value_v;
                }},
                RenderLaneWake{[]() noexcept {}}));
            PPR_DEFER {
                lane.requestStop();
                lane.join();
            };

            auto makeCharged = [](const u64 frame_id) -> RenderFrameRequest {
                RenderFrameRequest request = makeRequest(frame_id);
                request.m_reservation_epoch = 7u;
                request.m_reservation_frame_id = frame_id;
                return request;
            };

            // Main-side admission policy mirrors the production charge
            // bound (probeFrameAdmissionPreUpdate_: no third construction
            // while kMaxOutstandingFrames credits are charged): submit only
            // while the estimate-published window has room.
            auto admit = [&](const u64 frame_id) -> std::error_code {
                if (lane.inflightEstimate() >= kMaxOutstandingFrames) {
                    return std::make_error_code(std::errc::device_or_resource_busy);
                }
                return lane.submitFrame(makeCharged(frame_id));
            };

            Array<RenderFrameResult> results{};
            auto waitDrain = [&](const u64 frame_id) -> bool {
                for (int spin = 0; spin < 500; ++spin) {
                    Array<RenderFrameResult> batch{};
                    std::ignore = lane.drainResults(batch);
                    for (RenderFrameResult &r: batch) {
                        results.push_back(std::move(r));
                    }
                    for (const RenderFrameResult &r: results) {
                        if (r.m_frame_id == frame_id) {
                            return true;
                        }
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds{2});
                }
                return false;
            };

            // Frame 1: executes and settles (CPU done), GPU still pending —
            // the sweep pins outstanding==1, the estimate holds one slot.
            PPR_TEST_ASSERT(not lane.submitFrame(makeCharged(101u)));
            PPR_TEST_ASSERT(waitDrain(101u));
            PPR_TEST_ASSERT(constructed.load(std::memory_order_acquire) == 1u);
            PPR_TEST_ASSERT(lane.inflightEstimate() == 1u);

            // Frame 2: constructed, then the worker pauses. With f1 still
            // GPU-pending the estimate is executing(1) + outstanding(1)
            // == 2 and a third admission is refused — construction stays
            // at two across BOTH states.
            pause_on_enter.store(true, std::memory_order_release);
            PPR_TEST_ASSERT(not lane.submitFrame(makeCharged(102u)));
            for (int spin = 0; spin < 500 and constructed.load(std::memory_order_acquire) == 1u; ++spin) {
                std::this_thread::sleep_for(std::chrono::milliseconds{2});
            }
            PPR_TEST_ASSERT(constructed.load(std::memory_order_acquire) == 2u);
            for (int spin = 0; spin < 500 and lane.inflightEstimate() != 2u; ++spin) {
                std::this_thread::sleep_for(std::chrono::milliseconds{2});
            }
            PPR_TEST_ASSERT(lane.inflightEstimate() == 2u);

            PPR_TEST_ASSERT(admit(103u) == std::make_error_code(std::errc::device_or_resource_busy));
            std::this_thread::sleep_for(std::chrono::milliseconds{50});
            PPR_TEST_ASSERT(constructed.load(std::memory_order_acquire) == 2u);

            // Retire f1 (the gate opens) and release f2. f2 settles into
            // the same CPU-settled/GPU-pending state: the estimate holds
            // exactly one charged slot again.
            const u32 retired = gpu_outstanding.fetch_sub(1u, std::memory_order_acq_rel);
            PPR_TEST_ASSERT(retired == 1u);
            executor_pause.release();
            PPR_TEST_ASSERT(waitDrain(102u));
            PPR_TEST_ASSERT(lane.inflightEstimate() == 1u);

            // Retirement reopens admission: the third frame constructs.
            PPR_TEST_ASSERT(not admit(103u));
            for (int spin = 0; spin < 500 and constructed.load(std::memory_order_acquire) < 3u; ++spin) {
                std::this_thread::sleep_for(std::chrono::milliseconds{2});
            }
            PPR_TEST_ASSERT(constructed.load(std::memory_order_acquire) == 3u);
            PPR_TEST_ASSERT(waitDrain(103u));

            // Exact-once: one settlement per admitted frame, echoing the
            // admission's reservation identity — drop/cancel/error slots
            // ride the same echo (teardown paths above), so a count by
            // (epoch, frame id) is the whole contract.
            std::map<u64, u64> echoes{};
            for (const RenderFrameResult &r: results) {
                PPR_TEST_ASSERT(r.m_reservation_epoch == 7u);
                ++echoes[r.m_reservation_frame_id];
            }
            PPR_TEST_ASSERT(echoes.size() == 3u);
            for (const auto &[frame_id, count]: echoes) {
                std::ignore = frame_id;
                PPR_TEST_ASSERT(count == 1u);
            }
            gpu_outstanding.store(0u, std::memory_order_release);
        };

        PPR_UNIT_TEST (channel_control_independent_of_frame_capacity) {
            // Precedent: a saturated frame transport never delays control.
            // Direct RawChannel proof (the lane's own post path relies on
            // it): drop_if_full reserve fails closed instantly on full.
            RawChannel frames{1u, sizeof(u64)};
            // Requested depth is page-rounded: fill until full. Deterministic
            // (finite capacity, nonblocking reserves, no consumer running).
            bool saw_full = false;
            for (u32 fill = 0u; fill < 1048576u; ++fill) {
                auto reserved = frames.producerReserve(sizeof(u64), RawChannel::drop_if_full);
                if (not reserved.has_value()) {
                    PPR_TEST_ASSERT(reserved.error() == RawChannel::error_full);
                    saw_full = true;
                    break;
                }
                new (reserved->data()) u64{1u};
                frames.producerSubmit(*reserved);
            }
            PPR_TEST_ASSERT(saw_full);
            RawChannel control{8u, sizeof(RenderControl)};
            {
                auto reserved = control.producerReserve(sizeof(RenderControl), RawChannel::drop_if_full);
                PPR_TEST_ASSERT(reserved.has_value());
                new (reserved->data()) RenderControl{.m_kind = RenderControl::Kind::kExit};
                control.producerSubmit(*reserved);
            }
            {
                auto acquired = control.consumerAcquire(RawChannel::peek_without_blocking);
                PPR_TEST_ASSERT(acquired.has_value());
                PPR_TEST_ASSERT(
                    static_cast<const RenderControl *>(acquired->data())->m_kind == RenderControl::Kind::kExit);
                control.consumerRelease(*acquired);
            }
            // Drain everything so destruction is quiet (the destructor
            // closes, and closing behind a full queue would block).
            for (;;) {
                auto acquired = frames.consumerAcquire(RawChannel::peek_without_blocking);
                if (not acquired.has_value()) {
                    break;
                }
                std::destroy_at(static_cast<u64 *>(acquired->data()));
                frames.consumerRelease(*acquired);
            }
        };

        PPR_UNIT_TEST (channel_outcomes_stay_distinguishable) {
            // Precedent: full/empty/closed outcomes never alias (the lane
            // maps them to busy/cancelled without inventing completion).
            // Note the close-hole this design avoids: RawChannel::close()
            // reserves with wait_if_full, so closing behind a FULL queue
            // blocks until it drains — the lane therefore never closes (or
            // flushes, or wait-reserves) on any signalling path.
            RawChannel channel{1u, sizeof(u64)};
            {
                const auto empty = channel.consumerAcquire(RawChannel::peek_without_blocking);
                PPR_TEST_ASSERT(not empty.has_value());
                PPR_TEST_ASSERT(empty.error() == RawChannel::error_empty);
            }
            {
                auto reserved = channel.producerReserve(sizeof(u64), RawChannel::drop_if_full);
                PPR_TEST_ASSERT(reserved.has_value());
                new (reserved->data()) u64{9u};
                channel.producerSubmit(*reserved);
            }
            // Requested depth is page-rounded: fill until full (deterministic:
            // finite capacity, nonblocking reserves, no consumer running).
            bool saw_full = false;
            for (u32 fill = 0u; fill < 1048576u; ++fill) {
                auto reserved = channel.producerReserve(sizeof(u64), RawChannel::drop_if_full);
                if (not reserved.has_value()) {
                    PPR_TEST_ASSERT(reserved.error() == RawChannel::error_full);
                    saw_full = true;
                    break;
                }
                new (reserved->data()) u64{8u};
                channel.producerSubmit(*reserved);
            }
            PPR_TEST_ASSERT(saw_full);
            {
                auto acquired = channel.consumerAcquire(RawChannel::peek_without_blocking);
                PPR_TEST_ASSERT(acquired.has_value());
                PPR_TEST_ASSERT(*static_cast<const u64 *>(acquired->data()) == 9u);
                std::destroy_at(static_cast<u64 *>(acquired->data()));
                channel.consumerRelease(*acquired);
            }
            // Drain the rest before close (closing behind a full queue
            // would block in the reserve).
            for (;;) {
                auto acquired = channel.consumerAcquire(RawChannel::peek_without_blocking);
                if (not acquired.has_value()) {
                    break;
                }
                std::destroy_at(static_cast<u64 *>(acquired->data()));
                channel.consumerRelease(*acquired);
            }
            PPR_TEST_ASSERT(not channel.close());
            {
                // Producers observe the close immediately and nonblockingly.
                const auto refused = channel.producerReserve(sizeof(u64), RawChannel::drop_if_full);
                PPR_TEST_ASSERT(not refused.has_value());
                PPR_TEST_ASSERT(refused.error() == RawChannel::error_closed);
            }
            {
                // The close marker surfaces exactly once...
                const auto closed = channel.consumerAcquire(RawChannel::peek_without_blocking);
                PPR_TEST_ASSERT(not closed.has_value());
                PPR_TEST_ASSERT(closed.error() == RawChannel::error_closed);
            }
            {
                // ...then the drained queue reads empty (never a second
                // close, never invented completion).
                const auto drained = channel.consumerAcquire(RawChannel::peek_without_blocking);
                PPR_TEST_ASSERT(not drained.has_value());
                PPR_TEST_ASSERT(drained.error() == RawChannel::error_empty);
            }
        };

    }
}

namespace pP::tests {
    const UnitTest render_lane = UnitTest::Named("render_lane") / [](UnitTest::IRun &_) -> void {
        _.recurse({
            detail::RenderLaneGate::pictureSourceContract,
            detail::RenderLaneGate::pacer_seam_serves_event_slices,
            detail::RenderLaneGate::pacer_seam_posted_wake_wins,
            detail::RenderLaneGate::pacer_seam_real_thread_wake,
            detail::RenderLaneGate::lane_exit_wakeup_joins_promptly,
            detail::RenderLaneGate::allocation_failure_child_fatal,
            detail::RenderLaneGate::allocation_failure_never_becomes_recoverable_lane_error,
            detail::RenderLaneGate::throwing_init_reports_mapped_error_and_joins_worker,
            detail::RenderLaneGate::throwing_wait_pump_restored_and_first_terminal_error_retained,
            detail::RenderLaneGate::throwing_wait_pump_keeps_installed_replacement,
            detail::RenderLaneGate::owned_operation_wakes_without_frames_and_holds_completed_slot,
            detail::RenderLaneGate::world_reader_requires_the_exact_released_sequence,
            detail::RenderLaneGate::released_scene_offer_cannot_cross_the_writer_release,
            detail::RenderLaneGate::retained_operation_survives_duplicate_wakes_and_stop,
            detail::RenderLaneGate::queued_operation_cancel_destroys_captures_before_acknowledgement,
            detail::RenderLaneGate::small_callable_reentry_never_runs_under_slot_lock,
            detail::RenderLaneGate::running_operation_cancel_retains_original_error_and_post_stop_take,
            detail::RenderLaneGate::accepted_queued_operation_runs_across_stop,
            detail::RenderLaneGate::sync_pumped_reentry_cannot_replace_unconsumed_completion,
            detail::RenderLaneGate::running_sync_timeout_retains_slot_until_capture_destruction,
            detail::RenderLaneGate::queued_wait_timeout_cancels_owned_capture_and_rejects_reentry,
            detail::RenderLaneGate::saturated_results_preserve_order_and_exactly_once_delivery,
            detail::RenderLaneGate::stage_results_round_trip_with_their_fates,
            detail::RenderLaneGate::throwing_wake_keeps_terminal_and_results_observable,
            detail::RenderLaneGate::lane_credit_return_wakes_main,
            detail::RenderLaneGate::lane_control_wake_without_work,
            detail::RenderLaneGate::world_control_without_frames_owns_payload_and_reports_identity,
            detail::RenderLaneGate::world_control_shutdown_cancels_owned_pending_command,
            detail::RenderLaneGate::surface_ack_without_admitted_frame_and_busy_until_consumed,
            detail::RenderLaneGate::surface_transaction_drains_two_frames_settles_staging_once,
            detail::RenderLaneGate::surface_pending_shutdown_cancels_ack_and_rejects_new_requests,
            detail::RenderLaneGate::surface_control_full_is_visible_nonblocking_retry,
            detail::RenderLaneGate::surface_failed_rollback_ack_reports_unavailable_and_terminal,
            detail::RenderLaneGate::lane_full_queue_exit_never_blocks,
            detail::RenderLaneGate::stop_before_publication_rejects_the_frame,
            detail::RenderLaneGate::lane_exit_wake_covers_idle_and_inflight_parks,
            detail::RenderLaneGate::ui_growth_skips_slots_released_after_the_control_pass,
            detail::RenderLaneGate::delivered_receipt_keeps_its_generation_under_slot_pressure,
            detail::RenderLaneGate::destruction_with_live_work_joins_before_members_die,
            detail::RenderLaneGate::idle_continuation_can_start_gpu_retirement,
            detail::RenderLaneGate::third_construction_waits_for_lane_retirement,
            detail::RenderLaneGate::channel_control_independent_of_frame_capacity,
            detail::RenderLaneGate::channel_outcomes_stay_distinguishable,
        });
    };

    const UnitTest &render_laneTests() noexcept {
        return render_lane;
    }
} // namespace pP::tests
