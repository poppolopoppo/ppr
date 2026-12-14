module;

#include <cstdio>
#include <cstdlib>

module engine.app;

import :frame.packet;

import std;

namespace pP {
    // ------------------------------------------------------------------
    // Frame capture and target availability
    // ------------------------------------------------------------------

    bool hasRenderTarget(const FramePacket &packet) noexcept {
        // Derived from the owned framebuffer size alone: zero-size /
        // minimized surfaces are an explicit non-rendering outcome (P1
        // generational-surface precursor). No stored flag, so no desync.
        return packet.m_framebuffer_size.x > 0 and packet.m_framebuffer_size.y > 0;
    }

    FramePacket makeFramePacket(
        const u64 frame_id, const TimeSpan delta_time, const TimeSpan total_elapsed, const CameraSnapshot &camera,
        const Viewport &viewport, const WindowViewport::ViewportRevision viewport_revision, const Window &window,
        const bool capture_title) {
        FramePacket packet{};
        packet.m_frame_id = frame_id;
        packet.m_delta_time = delta_time;
        packet.m_total_elapsed = total_elapsed;
        packet.m_camera = camera;
        packet.m_viewport = viewport;
        packet.m_viewport_revision = viewport_revision;
        if (capture_title) {
            packet.m_window_title = window.m_title;
        }

        // Some window systems retain the last positive framebuffer extent
        // while iconified. Suspend this packet without changing restore geometry.
        packet.m_framebuffer_size = window.m_iconified ? int2{0, 0} : window.m_framebuffer_size;

        // Surface identity is authoritative at capture; the generation is
        // filled by the producer (Editor::update queries the Renderer, or
        // the lane generation mirror), defaulting to "no claim" for
        // producers without a surface yet. The native handle is snapshotted
        // so the consume lane can create the surface without touching the
        // live Window.
        packet.m_surface_identity = window.m_handle;
        packet.m_surface_native = window.m_native;
        packet.m_surface_display = window.m_display;
        return packet;
    }

    // ------------------------------------------------------------------
    // opt-in fresh-picture trace
    // ------------------------------------------------------------------

    struct FrameTrace::Stream {
        struct Entry {
            TimePoint m_time{};
            FrameTraceEvent m_event{};
        };

        std::array<Entry, 131'072u> m_entries{};
        std::size_t m_count{}, m_lost{};

        void append(const TimePoint now, const FrameTraceEvent &event) noexcept {
            if (m_count == m_entries.size()) {
                ++m_lost;
                return;
            }

            m_entries[m_count++] = {now, event};
        }
    };

    FrameTrace::FrameTrace(const ITimerClock &clock)
        : m_clock(clock), m_origin(clock.now()), m_main(std::make_unique<Stream>()),
          m_lane(std::make_unique<Stream>()) {
    }

    std::unique_ptr<FrameTrace> FrameTrace::fromEnvironment(const ITimerClock &clock) {
#if defined(_WIN32)
        char enabled[2]{};
        std::size_t length{};
        if (::getenv_s(&length, enabled, sizeof(enabled), "PPR_FRAME_TRACE") != 0 or
            length != sizeof(enabled) or
            enabled[0] != '1') {
            return {};
        }
#else
        const char *const enabled = std::getenv("PPR_FRAME_TRACE");
        if (enabled == nullptr or std::string_view{enabled} != "1") {
            return {};
        }
#endif

        return std::unique_ptr<FrameTrace>{new FrameTrace{clock}};
    }

    void FrameTrace::main(const FrameTraceEvent event) noexcept {
        mainAt(m_clock.now(), event);
    }

    void FrameTrace::mainAt(const TimePoint timestamp, const FrameTraceEvent event) noexcept {
        m_main->append(timestamp, event);
    }

    void FrameTrace::lane(const FrameTraceEvent event) noexcept {
        m_lane->append(m_clock.now(), event);
    }

    void FrameTrace::rememberPicture(const FrameTracePicture &picture) noexcept {
        if (picture.m_slot < m_pictures.size() and picture.m_fence != kFenceValueNone) {
            m_pictures[picture.m_slot] = picture;
        }
    }

    const FrameTracePicture *FrameTrace::picture(const u32 slot, const FenceCompletionValue fence) const noexcept {
        if (slot >= m_pictures.size() or fence == kFenceValueNone or m_pictures[slot].m_fence != fence) {
            return nullptr;
        }

        return &m_pictures[slot];
    }

    FrameTrace::~FrameTrace() noexcept {
        // The application drains and joins the lane before destroying the trace.
        const auto nanos = [](const TimeSpan span) {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(span);
        };
        char path[80]{};
        std::snprintf(
            path, sizeof(path), "ppr-frame-trace-%lld.log",
            static_cast<long long>(nanos(m_origin.time_since_epoch()).count()));
        std::FILE *output{};
#if defined(_WIN32)
        std::ignore = ::fopen_s(&output, path, "w");
#else
        output = std::fopen(path, "w");
#endif
        if (not output) {
            std::fprintf(stderr, "PPR_FRAME_TRACE: could not open %s\n", path);
            return;
        }

        std::size_t main_index{}, lane_index{};
        while (main_index < m_main->m_count or lane_index < m_lane->m_count) {
            const bool main = lane_index == m_lane->m_count or
                              (main_index < m_main->m_count and
                                  m_main->m_entries[main_index].m_time <= m_lane->m_entries[lane_index].m_time);
            const auto &entry = main ? m_main->m_entries[main_index++] : m_lane->m_entries[lane_index++];
            const auto &event = entry.m_event;
            const auto &boundary = event.m_boundary;
            const auto &picture = event.m_picture;
            const auto number = [](const auto value) { return static_cast<unsigned long long>(value); };
            const auto text = [](const char *const value) { return value ? value : "-"; };

            std::fprintf(
                output,
                "t_ns=%lld thread=%s event=%s phase=%s reason=%s mode=%s frame=%llu gen=%llu camera=%llu "
                "cut=%llu origin=%.9g,%.9g,%.9g scale=%.9g fov=%.9g extent=%dx%d target=%dx%d "
                "tx=%llu revision=%llu baseline_frame=%llu expected_gen=%llu writer_sealed=%d "
                "boundary_owner=%llu boundary_world=%llu boundary_sequence=%llu boundary_phase=%u "
                "fence=%llu error=%d picture_frame=%llu picture_gen=%llu picture_camera=%llu picture_cut=%llu "
                "picture_extent=%dx%d picture_slot=%u picture_serial=%llu picture_fence=%llu",
                static_cast<long long>(nanos(entry.m_time - m_origin).count()), main ? "main" : "lane",
                text(event.m_event), text(event.m_phase), text(event.m_reason), text(event.m_mode),
                number(event.m_frame), number(event.m_generation), number(event.m_camera), number(event.m_camera_cut),
                static_cast<double>(event.m_camera_origin.x), static_cast<double>(event.m_camera_origin.y),
                static_cast<double>(event.m_camera_origin.z), static_cast<double>(event.m_camera_scale),
                static_cast<double>(event.m_camera_fov), static_cast<int>(event.m_extent.x),
                static_cast<int>(event.m_extent.y), static_cast<int>(event.m_target.x),
                static_cast<int>(event.m_target.y), number(event.m_transaction), number(event.m_revision),
                number(event.m_baseline_frame), number(event.m_expected_generation),
                static_cast<int>(event.m_writer_sealed), number(boundary.m_device_owner_id),
                number(boundary.m_world_incarnation), number(boundary.m_released_sequence),
                static_cast<unsigned>(boundary.m_phase), number(event.m_fence), event.m_error, number(picture.m_frame),
                number(picture.m_generation), number(picture.m_camera), number(picture.m_camera_cut),
                static_cast<int>(picture.m_extent.x), static_cast<int>(picture.m_extent.y),
                static_cast<unsigned>(picture.m_slot), number(picture.m_scene_serial), number(picture.m_fence));

            if (event.m_surface_fence.m_observed_ms > 0.0f) {
                std::fprintf(
                    output, " fence_lower_ms=%.6f fence_observed_ms=%.6f",
                    static_cast<double>(event.m_surface_fence.m_lower_ms),
                    static_cast<double>(event.m_surface_fence.m_observed_ms));
            }
            if (event.m_acquire_ms > 0.0f) {
                std::fprintf(output, " acquire_ms=%.6f", static_cast<double>(event.m_acquire_ms));
            }

            if (event.m_lighting.m_total_ms > 0.0f) {
                const auto &lighting = event.m_lighting;
                std::fprintf(
                    output, " projection_ms=%.6f exposure_ms=%.6f hrc_ms=%.6f",
                    static_cast<double>(lighting.m_projection_ms), static_cast<double>(lighting.m_exposure_ms),
                    static_cast<double>(lighting.m_total_ms));

                constexpr std::array stages{"source", "trace", "upsweep", "sky", "down", "draw", "bridge"};
                for (std::size_t stage = 0u; stage < stages.size(); ++stage) {
                    std::fprintf(
                        output, " %s_ms=%.6f", stages[stage], static_cast<double>(lighting.m_stages_ms[stage]));
                }
            }

            std::fputc('\n', output);
        }

        std::fprintf(output, "# dropped_main=%zu dropped_lane=%zu\n", m_main->m_lost, m_lane->m_lost);
        if (std::fclose(output) != 0) {
            std::fprintf(stderr, "PPR_FRAME_TRACE: could not flush %s\n", path);
        } else {
            std::fprintf(stderr, "PPR_FRAME_TRACE: %s\n", path);
        }
    }
}
