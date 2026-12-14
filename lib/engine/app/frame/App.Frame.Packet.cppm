module;

export module engine.app:frame.packet;

import :renderer.frame_fence;
import :renderer.types;
import :scene.camera;
import :window.handle;
import :window.viewport;

import engine.core;
import engine.math;
import std;

export namespace pP {
    // ------------------------------------------------------------------
    // P0 serial-explicit owned frame packet: values and owned storage
    // only. Constructed on the client thread at the end of update(),
    // consumed on the same thread by render(). No producer ScratchPad,
    // borrowed upload spans, initializer-list backing, or function_ref
    // escapes into (or out of) the packet — the render lane of P2 will
    // move this same packet across threads instead of rebuilding it.
    // ------------------------------------------------------------------

    struct FramePacket {
        u64 m_frame_id{};

        TimeSpan m_delta_time{};
        TimeSpan m_total_elapsed{};

        // Monotonic active-presentation elapsed time at capture, excluding
        // suspended/minimized intervals. The application boundary accumulates
        // it; lighting and post-processing consume the value and commit their
        // own accepted baselines. No pass reads a clock.
        TimeSpan m_active_elapsed{};
        // Monotonic camera-cut generation for screen-history reset. It changes
        // only when this capture observed a camera cut, so a rejected frame
        // leaves the following frame on the same reset identity.
        u64 m_render_camera_cut{};

        // Owned camera copy (revision included); never a live Camera view.
        CameraSnapshot m_camera{};

        // Owned viewport copy + revision at capture time.
        Viewport m_viewport{};
        WindowViewport::ViewportRevision m_viewport_revision{};

        // Copied window metadata (render metadata only — there are no
        // live title producers); never a live Window reference. The
        // render-target verdict derives from m_framebuffer_size alone
        // (see hasRenderTarget): no stored flag can desync from it.
        std::string m_window_title{};
        int2 m_framebuffer_size{};

        // Generational surface claim: the surface identity this packet was
        // built for, plus the Renderer surface generation observed at
        // capture time. The consume path rejects a packet whose generation
        // no longer matches the live record BEFORE acquisition; the first
        // frame (kSurfaceGenerationNone, no record yet) always accepts.
        WindowHandle m_surface_identity{};
        SurfaceGeneration m_surface_generation{kSurfaceGenerationNone};
        // Owned native handle snapshot for surface creation on the consume
        // lane: the platform window outlives every in-flight packet by the
        // P2 teardown order (windows die on main after the lane joins), so
        // the consume lane never touches the live Window for this.
        NativeWindowHandle m_surface_native{};
        // Owned X11 Display snapshot (void*, null on Win32/Cocoa) paired with
        // m_surface_native: the Vulkan surface needs both on Linux.
        void *m_surface_display{};
    };

    [[nodiscard]] bool hasRenderTarget(const FramePacket &packet) noexcept;

    [[nodiscard]] FramePacket makeFramePacket(
        u64 frame_id, TimeSpan delta_time, TimeSpan total_elapsed, const CameraSnapshot &camera,
        const Viewport &viewport, WindowViewport::ViewportRevision viewport_revision, const Window &window,
        bool capture_title = true);

    // ------------------------------------------------------------------
    // opt-in fresh-picture trace
    // ------------------------------------------------------------------

    struct FrameTracePicture {
        u64 m_frame{}, m_generation{}, m_camera{}, m_camera_cut{};
        FenceCompletionValue m_fence{};
        u64 m_scene_serial{};
        int2 m_extent{zero_v};
        u32 m_slot{std::numeric_limits<u32>::max()};
    };

    struct FrameTraceLightingTiming {
        float m_projection_ms{}, m_exposure_ms{}, m_total_ms{};
        std::array<float, 7u> m_stages_ms{};
    };

    struct FrameTraceEvent {
        // All text is a stable literal; the record owns only value stamps.
        const char *m_event{}, *m_phase{}, *m_reason{}, *m_mode{};
        u64 m_frame{}, m_generation{}, m_camera{}, m_camera_cut{};
        u64 m_transaction{}, m_revision{};
        u64 m_baseline_frame{}, m_expected_generation{};
        WorldBoundary m_boundary{};
        FrameTracePicture m_picture{};
        FenceCompletionValue m_fence{};
        FrameTraceLightingTiming m_lighting{};
        SurfaceFenceTiming m_surface_fence{};
        float m_acquire_ms{};
        int2 m_extent{zero_v};
        int2 m_target{zero_v};
        float3 m_camera_origin{zero_v};
        float m_camera_scale{}, m_camera_fov{};
        int m_error{};
        bool m_writer_sealed{};

        void stamp(const FramePacket &packet) noexcept {
            m_frame = packet.m_frame_id;
            m_generation = packet.m_surface_generation;
            m_camera = packet.m_camera.m_revision;
            m_camera_cut = packet.m_render_camera_cut;
            m_extent = packet.m_framebuffer_size;
            m_camera_origin = packet.m_camera.m_origin;
            m_camera_scale = packet.m_camera.m_ortho_scale;
            m_camera_fov = packet.m_camera.m_fov;
        }
    };

    class FrameTrace {
    public:
        [[nodiscard]] static std::unique_ptr<FrameTrace> fromEnvironment(const ITimerClock &clock);
        ~FrameTrace() noexcept;

        // Main is the frame producer; the render lane owns claim and encode.
        // Each stream has one writer. Inline render uses both on main.
        void main(FrameTraceEvent event) noexcept;
        void lane(FrameTraceEvent event) noexcept;

        // Lane-only stamps, keyed by the exact accepted B output slot and fence.
        void rememberPicture(const FrameTracePicture &picture) noexcept;
        [[nodiscard]] const FrameTracePicture *picture(u32 slot, FenceCompletionValue fence) const noexcept;

    private:
        friend class RenderLane;

        struct Stream;
        explicit FrameTrace(const ITimerClock &clock);
        void mainAt(TimePoint timestamp, FrameTraceEvent event) noexcept;

        const ITimerClock &m_clock;
        TimePoint m_origin;
        std::unique_ptr<Stream> m_main, m_lane;
        std::array<FrameTracePicture, kFrameRingSlots> m_pictures{};
    };
}
