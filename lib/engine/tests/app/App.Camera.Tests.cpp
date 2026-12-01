module;
#include "pP/Macros.h"
#include "pP/UnitTest.h"

module engine.tests.app;

import engine.core;
import engine.app;
import engine.math;
import engine.rhi;
import std;

namespace pP::tests::detail {
    // ------------------------------------------------------------------
    // camera
    // ------------------------------------------------------------------

    constexpr float kEps = 1e-4f;

    [[nodiscard]] bool matEq(const float4x4 &a, const float4x4 &b) noexcept {
        return std::ranges::equal(
            std::span<const float, 16>(a.data(), 16), std::span<const float, 16>(b.data(), 16),
            [](float x, float y) noexcept { return std::abs(x - y) <= kEps; });
    }

    [[nodiscard]] Viewport testViewport(const int2 extent) noexcept {
        return Viewport{PixelRect{int2{0, 0}, extent}, ViewportLayout{}};
    }

    PPR_UNIT_TEST (camera_model) {
        Camera cam;
        CameraModel model{};
        model.m_origin = float3{1.0f, 2.0f, 3.0f};
        cam.updateModel(std::chrono::milliseconds{16}, model, testViewport(int2{800, 600}));

        const CameraSnapshot &snap = cam.getSnapshot();
        const float3 expected_forward = quaternionTransform(model.m_basis, math::axis_z);
        const float3 expected_up = quaternionTransform(model.m_basis, math::axis_y);
        const float4x4 expected_view = float4x4::lookat(model.m_origin + expected_forward, model.m_origin, expected_up);
        const float4x4 expected_proj = rhi::getPerspectiveMatrix(
            model.m_fov, 800.0f / 600.0f, model.m_z_near, model.m_z_far);
        PPR_TEST_ASSERT(matEq(snap.m_view, expected_view));
        PPR_TEST_ASSERT(matEq(snap.m_projection, expected_proj));
        PPR_TEST_ASSERT(matEq(snap.m_view_projection, expected_view * expected_proj));
        PPR_TEST_ASSERT(matEq(snap.m_invert_view_projection, inverse(expected_view * expected_proj)));
        PPR_TEST_ASSERT(distance(snap.m_origin, model.m_origin) < kEps);
    };

    PPR_UNIT_TEST (ortho_default_scale_preserves_pixel_extent) {
        Camera camera{ECameraProjection::orthographic};
        const Viewport viewport = testViewport(int2{800, 600});
        CameraModel model{};
        model.m_camera_mode = ECameraProjection::orthographic;
        camera.updateModel(std::chrono::milliseconds{16}, model, viewport);

        const CameraSnapshot &snapshot = camera.getSnapshot();
        PPR_TEST_ASSERT(model.m_ortho_scale == 1.0f);
        PPR_TEST_ASSERT(snapshot.m_ortho_scale == 1.0f);
        PPR_TEST_ASSERT(matEq(snapshot.m_projection, rhi::getOrthoMatrix(800.0f, 600.0f)));
        PPR_TEST_ASSERT(std::abs(snapshot.m_aspect_ratio - 800.0f / 600.0f) < kEps);
        PPR_TEST_ASSERT(snapshot.m_frustum.isVisible(Box{float3{300.0f, 100.0f, 0.5f}, 0.1f}));
    };

    PPR_UNIT_TEST (ortho_scale_updates_projection_inverse_and_frustum) {
        Camera camera{ECameraProjection::orthographic};
        const Viewport viewport = testViewport(int2{800, 600});
        CameraModel model{};
        model.m_camera_mode = ECameraProjection::orthographic;
        camera.updateModel(std::chrono::milliseconds{16}, model, viewport);
        const float4x4 default_projection = camera.getProjection();

        model.m_ortho_scale = 0.25f;
        camera.updateModel(std::chrono::milliseconds{16}, model, viewport);
        const CameraSnapshot &snapshot = camera.getSnapshot();
        const float4x4 expected_projection = rhi::getOrthoMatrix(200.0f, 150.0f);
        PPR_TEST_ASSERT(snapshot.m_ortho_scale == 0.25f);
        PPR_TEST_ASSERT(snapshot.m_viewport_size.x == 800.0f and snapshot.m_viewport_size.y == 600.0f);
        PPR_TEST_ASSERT(std::abs(snapshot.m_aspect_ratio - 800.0f / 600.0f) < kEps);
        PPR_TEST_ASSERT(not matEq(snapshot.m_projection, default_projection));
        PPR_TEST_ASSERT(matEq(snapshot.m_projection, expected_projection));
        PPR_TEST_ASSERT(matEq(snapshot.m_invert_projection, inverse(expected_projection)));
        PPR_TEST_ASSERT(matEq(snapshot.m_view_projection, snapshot.m_view * expected_projection));
        PPR_TEST_ASSERT(matEq(snapshot.m_invert_view_projection, inverse(snapshot.m_view_projection)));
        PPR_TEST_ASSERT(matEq(snapshot.m_jittered_view_projection, snapshot.m_view_projection));
        PPR_TEST_ASSERT(matEq(snapshot.m_invert_jittered_view_projection, snapshot.m_invert_view_projection));

        const Frustum expected_frustum = makeZeroToOneFrustum(snapshot.m_view_projection);
        for (std::size_t i = 0; i < 6u; ++i) {
            PPR_TEST_ASSERT(distance(snapshot.m_frustum.clip[i], expected_frustum.clip[i]) < kEps);
        }
        PPR_TEST_ASSERT(snapshot.m_frustum.isVisible(Box{float3{100.0f, 100.0f, 0.5f}, 0.1f}));
        PPR_TEST_ASSERT(not snapshot.m_frustum.isVisible(Box{float3{300.0f, 100.0f, 0.5f}, 0.1f}));
    };

    // ------------------------------------------------------------------
    // fixed-plane perspective camera
    // ------------------------------------------------------------------

    [[nodiscard]] PlaneCameraViewport planeViewport(const int2 extent) noexcept {
        return {
            .m_client_size = float2{static_cast<float>(extent.x), static_cast<float>(extent.y)},
            .m_native_size = extent,
            .m_picture_size = extent};
    }

    struct PlaneCameraFixture {
        PanCameraController m_controller{};
        InputMapping m_mapping{"PlaneCamera"};
        InputListener m_listener{};
        Camera m_camera{};
        PlaneCameraViewport m_viewport{planeViewport(int2{801, 603})};

        PlaneCameraFixture() {
            m_controller.provideInputActionKeyMappings(m_mapping);
            m_listener.addInputMapping(SharedInputMapping{&m_mapping}, 0);
            PPR_TEST_ASSERT(not m_controller.setWorldGeometry(100.0f, 0.25f, 1.0f));
            PPR_TEST_ASSERT(not m_controller.setPlaneHeight(24.0f));
            m_controller.focusOn(float2{50.0f, 50.0f});
            update();
        }

        void update() {
            m_controller.setViewport(m_viewport);
            m_camera.updateModel(std::chrono::milliseconds{16}, m_controller, testViewport(m_viewport.m_native_size));
        }

        void cursor(const float2 pos) {
            const InputMessage event{
                InputKey::mouse_2d, InputValue{InputAxis2D{.m_absolute = pos, .m_relative = float2{zero_v}}},
                InputDeviceID{0u}, EInputMessageEvent::axis};
            (void) m_listener.postKeyEvent(std::chrono::milliseconds{1}, event);
        }

        void button(const InputKey key, const bool pressed) {
            const InputMessage event{
                key, InputValue{InputDigital{pressed}}, InputDeviceID{0u},
                pressed ? EInputMessageEvent::pressed : EInputMessageEvent::released};
            (void) m_listener.postKeyEvent(std::chrono::milliseconds{1}, event);
        }

        void wheel(const float notches) {
            const InputMessage event{
                InputKey::mouse_wheel_axis_y, InputValue{InputAxis1D{.m_absolute = notches, .m_relative = notches}},
                InputDeviceID{0u}, EInputMessageEvent::axis};
            (void) m_listener.postKeyEvent(std::chrono::milliseconds{1}, event);
            update();
        }

        [[nodiscard]] float2 pick(const float2 cursor) const {
            const auto point = pickCameraPlane(m_camera.getSnapshot(), m_viewport, cursor);
            PPR_TEST_ASSERT(point.has_value());
            return *point;
        }
    };

    PPR_UNIT_TEST (plane_camera_projects_front_with_positive_increasing_depth) {
        PlaneCameraFixture fixture;
        fixture.wheel(100.0f);
        const float minimum = fixture.m_controller.getPlaneHeight();
        fixture.wheel(-100.0f);
        const float maximum = fixture.m_controller.getPlaneHeight();
        for (const float height: {minimum, maximum}) {
            PPR_TEST_ASSERT(not fixture.m_controller.setPlaneHeight(height));
            fixture.update();

            const CameraSnapshot &snapshot = fixture.m_camera.getSnapshot();
            const float distance_to_plane = height / (2.0f * std::tan(25.0f * pi_v<float> / 180.0f));
            const float4 view_eye = float4{snapshot.m_origin, 1.0f} * snapshot.m_view;
            const float4 view_front = float4{50.0f, 50.0f, 0.0f, 1.0f} * snapshot.m_view;
            PPR_TEST_ASSERT(distance(view_eye, float4{0.0f, 0.0f, 0.0f, 1.0f}) < kEps);
            PPR_TEST_ASSERT(distance(view_front, float4{0.0f, 0.0f, distance_to_plane, 1.0f}) < kEps);
            PPR_TEST_ASSERT(snapshot.m_origin.z < 0.0f);
            PPR_TEST_ASSERT(std::abs(snapshot.m_fov - 50.0f * pi_v<float> / 180.0f) < kEps);
            PPR_TEST_ASSERT(
                std::abs(snapshot.m_z_near - std::max(distance_to_plane / 2.0f, distance_to_plane - 1.0f)) < kEps);
            PPR_TEST_ASSERT(std::abs(snapshot.m_z_far - (distance_to_plane + 5.0f)) < kEps);
            PPR_TEST_ASSERT(snapshot.m_right.x > 0.999f);
            PPR_TEST_ASSERT(not snapshot.m_frustum.isVisible(Box{snapshot.m_origin - math::axis_z, 0.1f}));

            const float4 front = view_front * snapshot.m_projection;
            const float4 wall = float4{50.0f, 50.0f, 0.5f, 1.0f} * snapshot.m_view_projection;
            const float4 rear = float4{50.0f, 50.0f, 1.0f, 1.0f} * snapshot.m_view_projection;
            const float4 right = float4{50.25f, 50.0f, 0.0f, 1.0f} * snapshot.m_view_projection;
            PPR_TEST_ASSERT(0.0f < front.z / front.w and front.z / front.w < wall.z / wall.w);
            PPR_TEST_ASSERT(wall.z / wall.w < rear.z / rear.w and rear.z / rear.w < 1.0f);
            PPR_TEST_ASSERT(right.x / right.w > front.x / front.w);
        }
    };

    PPR_UNIT_TEST (plane_camera_wheel_anchors_odd_native_pixels_across_resize) {
        PlaneCameraFixture fixture;
        const float2 cursor{169.25f, 498.0f};
        fixture.cursor(cursor);
        const float2 before = fixture.pick(cursor);
        fixture.wheel(1.0f);
        PPR_TEST_ASSERT(std::abs(fixture.m_controller.getPlaneHeight() - 20.0f) < kEps);
        PPR_TEST_ASSERT(distance(fixture.pick(cursor), before) < kEps);

        fixture.update();
        PPR_TEST_ASSERT(std::abs(fixture.m_controller.getPlaneHeight() - 20.0f) < kEps);
        PPR_TEST_ASSERT(distance(fixture.pick(cursor), before) < kEps);

        fixture.m_viewport = planeViewport(int2{923, 621});
        fixture.update();
        PPR_TEST_ASSERT(std::abs(fixture.m_controller.getPlaneHeight() - 20.0f) < kEps);

        const float2 resized = fixture.pick(cursor);
        fixture.wheel(-2.0f);
        PPR_TEST_ASSERT(std::abs(fixture.m_controller.getPlaneHeight() - 28.8f) < kEps);
        PPR_TEST_ASSERT(distance(fixture.pick(cursor), resized) < kEps);
    };

    PPR_UNIT_TEST (plane_camera_drag_keeps_pressed_world_point_with_no_inertial_lag) {
        PlaneCameraFixture fixture;
        const float2 press{477.5f, 301.0f};
        const float2 moved{573.0f, 192.0f};
        const float2 anchor = fixture.pick(press);
        fixture.cursor(press);
        fixture.button(InputKey::middle_mouse_button, true);
        fixture.cursor(moved);
        fixture.update();
        PPR_TEST_ASSERT(distance(fixture.pick(moved), anchor) < kEps);

        fixture.m_viewport = planeViewport(int2{927, 541});
        fixture.update();
        PPR_TEST_ASSERT(distance(fixture.pick(moved), anchor) < kEps);

        fixture.button(InputKey::middle_mouse_button, false);
        fixture.update();
        const float2 centre = fixture.m_controller.getCentre();
        fixture.cursor(press);
        fixture.update();
        PPR_TEST_ASSERT(distance(fixture.m_controller.getCentre(), centre) < kEps);
    };

    PPR_UNIT_TEST (plane_camera_edge_zoom_anchors_before_world_clamp) {
        PlaneCameraFixture fixture;
        const float aspect = 801.0f / 603.0f;
        const float left_bound = 12.0f * aspect;
        fixture.m_controller.focusOn(float2{0.0f, 50.0f});
        fixture.update();
        PPR_TEST_ASSERT(std::abs(fixture.m_controller.getCentre().x - left_bound) < kEps);

        const float2 cursor{0.0f, 413.0f};
        fixture.cursor(cursor);
        const float2 before = fixture.pick(cursor);
        fixture.wheel(100.0f);
        PPR_TEST_ASSERT(std::abs(fixture.m_controller.getPlaneHeight() - 2.0f) < kEps);
        PPR_TEST_ASSERT(distance(fixture.pick(cursor), before) < kEps);

        fixture.wheel(-100.0f);
        const float max_height = 100.0f / aspect;
        PPR_TEST_ASSERT(std::abs(fixture.m_controller.getPlaneHeight() - max_height) < kEps);
        PPR_TEST_ASSERT(std::abs(fixture.m_controller.getCentre().x - 50.0f) < kEps);
    };

    PPR_UNIT_TEST (plane_camera_pick_rejects_missed_plane_and_undoes_native_picture_mapping) {
        const std::array samples{float2{4.0f, -3.0f}};
        PlaneCameraFixture fixture;
        fixture.m_camera.setJitterSamples(CameraJitterSamples{std::span<const float2>(samples)});
        fixture.update();

        const auto &snapshot = fixture.m_camera.getSnapshot();
        PPR_TEST_ASSERT(std::abs(snapshot.m_jitter.x) > kEps);

        const PlaneCameraViewport viewport{
            .m_client_size = float2{200.0f, 150.0f},
            .m_native_size = int2{400, 300},
            .m_picture_origin = int2{0, 20},
            .m_picture_size = int2{403, 277}};
        const float2 cursor{100.0f, 79.0f};
        const auto point = pickCameraPlane(snapshot, viewport, cursor);
        PPR_TEST_ASSERT(point.has_value());
        PPR_TEST_ASSERT(std::abs(point->x - (50.0f + (200.5f / 403.0f - 0.5f) * 24.0f * 801.0f / 603.0f)) < kEps);
        PPR_TEST_ASSERT(std::abs(point->y - 50.0f) < kEps);

        const float4 clip = float4{point->x, point->y, 0.0f, 1.0f} * snapshot.m_view_projection;
        const float2 client = viewport.clientAt(float2{clip.x / clip.w, clip.y / clip.w});
        PPR_TEST_ASSERT(distance(client, float2{100.25f, 79.25f}) < kEps);

        PPR_TEST_ASSERT(not pickCameraPlane(snapshot, viewport, float2{100.0f, 9.99f}));
        PPR_TEST_ASSERT(not pickCameraPlane(snapshot, viewport, float2{200.0f, 79.0f}));
        PPR_TEST_ASSERT(
            not pickCameraPlane(snapshot, viewport, float2{std::numeric_limits<float>::quiet_NaN(), 79.0f}));

        CameraModel clipped = makePlaneCameraModel(float2{50.0f, 50.0f}, 24.0f, 0.25f, 1.0f);
        clipped.m_z_far = -clipped.m_origin.z - 0.5f;
        fixture.m_camera.updateModel(std::chrono::milliseconds{16}, clipped, testViewport(int2{801, 603}));
        PPR_TEST_ASSERT(not pickCameraPlane(fixture.m_camera.getSnapshot(), viewport, cursor));
    };

    PPR_UNIT_TEST (plane_camera_keyboard_pan_tracks_logical_plane_scale) {
        PlaneCameraFixture fixture;
        fixture.m_controller.setPositionInertia(100000.0f);
        fixture.m_viewport.m_client_size = float2{400.5f, 301.5f};
        fixture.update();

        fixture.button(InputKey::d, true);
        fixture.update();
        const float first_x = fixture.m_controller.getCentre().x;
        PPR_TEST_ASSERT(std::abs(first_x - (50.0f + 600.0f * 24.0f / 301.5f * 0.016f)) < kEps);

        fixture.wheel(1.0f); // A held key immediately uses the new metres per logical pixel.
        const float zoomed_x = fixture.m_controller.getCentre().x;
        PPR_TEST_ASSERT(std::abs(zoomed_x - first_x - 600.0f * 20.0f / 301.5f * 0.016f) < kEps);

        fixture.button(InputKey::d, false);
        fixture.update();
        PPR_TEST_ASSERT(std::abs(fixture.m_controller.getCentre().x - zoomed_x) < kEps);
    };

    PPR_UNIT_TEST (plane_camera_focus_and_follow_are_centred) {
        PlaneCameraFixture fixture;
        fixture.m_controller.setPositionInertia(100000.0f);
        fixture.m_controller.focusOn(float2{30.0f, 40.0f});
        fixture.update();
        PPR_TEST_ASSERT(fixture.m_camera.hasCameraCut());
        PPR_TEST_ASSERT(distance(fixture.pick(float2{400.0f, 301.0f}), float2{30.0f, 40.0f}) < kEps);

        fixture.m_controller.setFollowTarget(float2{60.0f, 40.0f});
        fixture.update();
        PPR_TEST_ASSERT(fixture.m_controller.getCentre().x > 30.0f and fixture.m_controller.getCentre().x < 60.0f);

        fixture.button(InputKey::w, true);
        fixture.update();
        PPR_TEST_ASSERT(not fixture.m_controller.getFollowTarget().has_value());
        PPR_TEST_ASSERT(fixture.m_controller.getCentre().y > 40.0f);
    };

    PPR_UNIT_TEST (plane_camera_restores_centre_and_height_after_preview) {
        PlaneCameraFixture fixture;
        fixture.m_controller.focusOn(float2{35.0f, 60.0f});
        fixture.wheel(1.0f);
        const float2 centre = fixture.m_controller.getCentre();
        const float height = fixture.m_controller.getPlaneHeight();

        PPR_TEST_ASSERT(not fixture.m_controller.setWorldGeometry(80.0f, 0.5f, 2.0f));
        PPR_TEST_ASSERT(not fixture.m_controller.setPlaneHeight(36.0f));
        fixture.m_controller.focusOn(float2{40.0f, 40.0f});
        fixture.update();

        fixture.m_viewport = planeViewport(int2{719, 497});
        PPR_TEST_ASSERT(not fixture.m_controller.setWorldGeometry(100.0f, 0.25f, 1.0f));
        PPR_TEST_ASSERT(not fixture.m_controller.setPlaneHeight(height));
        fixture.m_controller.focusOn(centre);
        fixture.update();

        PPR_TEST_ASSERT(fixture.m_camera.hasCameraCut());
        PPR_TEST_ASSERT(std::abs(fixture.m_controller.getPlaneHeight() - height) < kEps);
        PPR_TEST_ASSERT(distance(fixture.pick(float2{359.0f, 248.0f}), centre) < kEps);
    };

    // ------------------------------------------------------------------
    // view matrices and camera state
    // ------------------------------------------------------------------

    PPR_UNIT_TEST (look_at_canonical) {
        const float4x4 view = float4x4::lookat(
            float3{0.0f, 0.0f, 1.0f}, float3{0.0f, 0.0f, 0.0f}, float3{0.0f, 1.0f, 0.0f});
        const float4x4 expected{
            float4{1.0f, 0.0f, 0.0f, 0.0f}, float4{0.0f, 1.0f, 0.0f, 0.0f}, float4{0.0f, 0.0f, 1.0f, 0.0f},
            float4{0.0f, 0.0f, 0.0f, 1.0f}};
        PPR_TEST_ASSERT(matEq(view, expected));
    };

    PPR_UNIT_TEST (look_at_eye_to_origin) {
        const float3 eye{1.0f, 2.0f, 3.0f};
        const float3 target{4.0f, 5.0f, 6.0f};
        const float3 up{0.0f, 1.0f, 0.0f};
        const float4x4 view = float4x4::lookat(target, eye, up);
        const float4 eye_view = float4{eye, 1.0f} * view;
        PPR_TEST_ASSERT(std::abs(eye_view.x) < kEps);
        PPR_TEST_ASSERT(std::abs(eye_view.y) < kEps);
        PPR_TEST_ASSERT(std::abs(eye_view.z) < kEps);
        PPR_TEST_ASSERT(std::abs(eye_view.w - 1.0f) < kEps);
    };

    PPR_UNIT_TEST (look_at_target_distance) {
        const float3 eye{0.0f, 0.0f, -5.0f};
        const float3 target{0.0f, 0.0f, 0.0f};
        const float3 up{0.0f, 1.0f, 0.0f};
        const float4x4 view = float4x4::lookat(target, eye, up);
        const float4 target_view = float4{target, 1.0f} * view;
        const float d = distance(eye, target);
        PPR_TEST_ASSERT(std::abs(target_view.x) < kEps);
        PPR_TEST_ASSERT(std::abs(target_view.y) < kEps);
        PPR_TEST_ASSERT(std::abs(target_view.z - d) < kEps);
        PPR_TEST_ASSERT(std::abs(target_view.w - 1.0f) < kEps);
    };

    PPR_UNIT_TEST (look_at_orthonormal_bis) {
        const float4x4 view = float4x4::lookat(
            float3{4.0f, 5.0f, 6.0f}, float3{1.0f, 2.0f, 3.0f}, float3{0.0f, 1.0f, 0.0f});
        const float4 x = view[0];
        const float4 y = view[1];
        const float4 z = view[2];
        PPR_TEST_ASSERT(std::abs(length(x) - 1.0f) < kEps);
        PPR_TEST_ASSERT(std::abs(length(y) - 1.0f) < kEps);
        PPR_TEST_ASSERT(std::abs(length(z) - 1.0f) < kEps);
        PPR_TEST_ASSERT(std::abs(dot(x, y)) < kEps);
        PPR_TEST_ASSERT(std::abs(dot(x, z)) < kEps);
        PPR_TEST_ASSERT(std::abs(dot(y, z)) < kEps);
    };

    PPR_UNIT_TEST (viewport_size) {
        Camera cam;
        cam.updateModel(std::chrono::milliseconds{16}, CameraModel{}, testViewport(int2{1920, 1080}));
        PPR_TEST_ASSERT(cam.getSnapshot().m_viewport_size.x == 1920.0f);
        PPR_TEST_ASSERT(cam.getSnapshot().m_viewport_size.y == 1080.0f);
        PPR_TEST_ASSERT(std::abs(cam.getSnapshot().m_aspect_ratio - 1920.0f / 1080.0f) < kEps);
    };

    PPR_UNIT_TEST (velocity) {
        Camera cam;
        const Viewport viewport = testViewport(int2{800, 600});
        cam.updateModel(std::chrono::seconds{1}, CameraModel{}, viewport);
        // First frame is a cut: velocity is zero.
        PPR_TEST_ASSERT(distance(cam.getCameraVelocity(), float3{zero_v}) < kEps);

        CameraModel moved{};
        moved.m_origin = float3{1.0f, 2.0f, 3.0f};
        cam.updateModel(std::chrono::seconds{1}, moved, viewport);
        PPR_TEST_ASSERT(distance(cam.getCameraVelocity(), float3{1.0f, 2.0f, 3.0f}) < kEps);
    };

    // Camera cuts are opt-in (teleport/reset only): a cut frame zeroes velocity and
    // re-baselines history so the teleport delta never leaks into later frames.
    PPR_UNIT_TEST (cut_velocity) {
        Camera cam;
        const Viewport viewport = testViewport(int2{800, 600});
        cam.updateModel(std::chrono::seconds{1}, CameraModel{}, viewport);

        // Normal movement produces velocity.
        CameraModel moved{};
        moved.m_origin = float3{1.0f, 0.0f, 0.0f};
        cam.updateModel(std::chrono::seconds{1}, moved, viewport);
        PPR_TEST_ASSERT(std::abs(cam.getCameraVelocity().x - 1.0f) < kEps);

        // A cut frame zeroes velocity despite the position jump.
        cam.signalCameraCutNextFrame();
        CameraModel jumped{};
        jumped.m_origin = float3{5.0f, 0.0f, 0.0f};
        cam.updateModel(std::chrono::seconds{1}, jumped, viewport);
        PPR_TEST_ASSERT(distance(cam.getCameraVelocity(), float3{zero_v}) < kEps);

        // Tracking resumes from the post-cut baseline: no teleport spike.
        CameraModel resumed{};
        resumed.m_origin = float3{6.0f, 0.0f, 0.0f};
        cam.updateModel(std::chrono::seconds{1}, resumed, viewport);
        PPR_TEST_ASSERT(std::abs(cam.getCameraVelocity().x - 1.0f) < kEps);
        PPR_TEST_ASSERT(std::abs(cam.getCameraVelocity().y) < kEps);
        PPR_TEST_ASSERT(std::abs(cam.getCameraVelocity().z) < kEps);
    };

    PPR_UNIT_TEST (zero_to_one_frustum_near_plane) {
        const float4x4 projection = rhi::getPerspectiveMatrix(1.0f, 1.0f, 0.1f, 100.0f);
        const Frustum frustum = makeZeroToOneFrustum(projection);
        PPR_TEST_ASSERT(frustum.isVisible(Box{float3{0.0f, 0.0f, 1.0f}, 0.1f}));
        PPR_TEST_ASSERT(not frustum.isVisible(Box{float3{0.0f, 0.0f, 0.05f}, 0.01f}));
        PPR_TEST_ASSERT(not frustum.isVisible(Box{float3{10.0f, 0.0f, 1.0f}, 0.1f}));
        PPR_TEST_ASSERT(not frustum.isVisible(Box{float3{0.0f, 0.0f, 101.0f}, 0.1f}));

        const float4 near_clip = float4{float3{0.0f, 0.0f, 0.1f}, 1.0f} * projection;
        const float4 far_clip = float4{float3{0.0f, 0.0f, 100.0f}, 1.0f} * projection;
        const float4 upper_clip = float4{float3{0.0f, 1.0f, 1.0f}, 1.0f} * projection;
        PPR_TEST_ASSERT(near_clip.w > 0.0f);
        PPR_TEST_ASSERT(far_clip.w > 0.0f);
        PPR_TEST_ASSERT(std::abs(near_clip.z / near_clip.w) < kEps);
        PPR_TEST_ASSERT(std::abs(far_clip.z / far_clip.w - 1.0f) < kEps);
        PPR_TEST_ASSERT(upper_clip.y / upper_clip.w > 0.0f);
    };

    // Phase 1: Camera-constructed frustum pins the unjittered VP remapped to
    // D3D [0,1] depth (not adapter isolation only).
    PPR_UNIT_TEST (frustum_from_update_model) {
        Camera cam;
        CameraModel model{};
        model.m_z_near = 0.1f;
        model.m_z_far = 100.0f;
        cam.updateModel(std::chrono::milliseconds{16}, model, testViewport(int2{800, 600}));

        const CameraSnapshot &snap = cam.getSnapshot();
        const Frustum expected = makeZeroToOneFrustum(snap.m_view_projection);
        for (std::size_t i = 0; i < 6; ++i) {
            PPR_TEST_ASSERT(distance(snap.m_frustum.clip[i], expected.clip[i]) < kEps);
        }

        const Frustum &frustum = cam.getFrustum();
        PPR_TEST_ASSERT(frustum.isVisible(Box{float3{0.0f, 0.0f, 1.0f}, 0.1f}));
        PPR_TEST_ASSERT(not frustum.isVisible(Box{float3{0.0f, 0.0f, 0.05f}, 0.01f}));
        PPR_TEST_ASSERT(not frustum.isVisible(Box{float3{10.0f, 0.0f, 1.0f}, 0.1f}));
        PPR_TEST_ASSERT(not frustum.isVisible(Box{float3{0.0f, 0.0f, 101.0f}, 0.1f}));

        // Jitter must not move the frustum: it stays pinned to unjittered VP.
        const float3 ray_origin_before = cam.getRayFrustum().origin;
        const float3 ray_point_before = cam.getRayFrustum().point[0];
        std::array<float2, 2> samples{float2{2.0f, 1.0f}, float2{-2.0f, -1.0f}};
        cam.setJitterSamples(CameraJitterSamples{std::span<const float2>(samples)});
        cam.updateModel(std::chrono::milliseconds{16}, model, testViewport(int2{800, 600}));
        const Frustum rejittered = makeZeroToOneFrustum(cam.getSnapshot().m_view_projection);
        for (std::size_t i = 0; i < 6; ++i) {
            PPR_TEST_ASSERT(distance(cam.getFrustum().clip[i], rejittered.clip[i]) < kEps);
        }
        PPR_TEST_ASSERT(cam.getFrustum().isVisible(Box{float3{0.0f, 0.0f, 1.0f}, 0.1f}));
        // Ray frustum shares the same unjittered-VP source, so it stays stable under jitter.
        PPR_TEST_ASSERT(distance(cam.getRayFrustum().origin, ray_origin_before) < kEps);
        PPR_TEST_ASSERT(distance(cam.getRayFrustum().point[0], ray_point_before) < kEps);
    };

    // Phase 1: engaged-but-empty jitter behaves as no jitter â€” no crash
    // (never revision % 0), cut signaled, jitter phase sane.
    PPR_UNIT_TEST (empty_jitter) {
        Camera cam;
        const Viewport viewport = testViewport(int2{800, 600});
        cam.updateModel(std::chrono::seconds{1}, CameraModel{}, viewport);

        std::array<float2, 2> samples{float2{1.0f, 0.0f}, float2{-1.0f, 0.0f}};
        cam.setJitterSamples(CameraJitterSamples{std::span<const float2>(samples)});
        cam.updateModel(std::chrono::seconds{1}, CameraModel{}, viewport);
        PPR_TEST_ASSERT(std::abs(cam.getJitter().x) > kEps);

        cam.setJitterSamples(CameraJitterSamples{std::span<const float2>{}});
        cam.updateModel(std::chrono::seconds{1}, CameraModel{}, viewport);

        const CameraSnapshot &snap = cam.getSnapshot();
        PPR_TEST_ASSERT(std::abs(snap.m_jitter.x) < kEps);
        PPR_TEST_ASSERT(std::abs(snap.m_jitter.y) < kEps);
        PPR_TEST_ASSERT(snap.m_has_camera_cut);
        PPR_TEST_ASSERT(cam.getRevision() == 0u);
    };

    PPR_UNIT_TEST (mode_accessors) {
        // Direct-model updates are model-authoritative for the projection
        // mode; setCameraMode seeds the controller path (Editor camera swaps).
        Camera cam;
        const Viewport mode_viewport = testViewport(int2{800, 600});
        PPR_TEST_ASSERT(cam.getCameraMode() == ECameraProjection::perspective);
        CameraModel ortho_model{};
        ortho_model.m_camera_mode = ECameraProjection::orthographic;
        cam.updateModel(std::chrono::milliseconds{16}, ortho_model, mode_viewport);
        PPR_TEST_ASSERT(cam.getCameraMode() == ECameraProjection::orthographic);
        CameraModel persp_model{};
        cam.updateModel(std::chrono::milliseconds{16}, persp_model, mode_viewport);
        PPR_TEST_ASSERT(cam.getCameraMode() == ECameraProjection::perspective);

        // A pending setCameraMode lands on the next controller-path update.
        cam.setCameraMode(ECameraProjection::orthographic);
        DummyCameraController dummy{};
        cam.updateModel(std::chrono::milliseconds{16}, dummy, mode_viewport);
        PPR_TEST_ASSERT(cam.getCameraMode() == ECameraProjection::orthographic);
    };

    PPR_UNIT_TEST (state_accessors) {
        Camera cam;
        const Viewport viewport = testViewport(int2{800, 600});
        // Default state: zero-positioned with no previous snapshot yet.
        PPR_TEST_ASSERT(distance(cam.getSnapshot().m_origin, float3{zero_v}) < kEps);
        PPR_TEST_ASSERT(not cam.getPreviousSnapshot().has_value());

        // updateModel applies to current; previous captures the pre-update state.
        CameraModel model{};
        model.m_origin = float3{1.0f, 2.0f, 3.0f};
        model.m_fov = 1.0f;
        model.m_z_near = 0.5f;
        model.m_z_far = 500.0f;
        cam.updateModel(std::chrono::milliseconds{16}, model, viewport);
        PPR_TEST_ASSERT(distance(cam.getSnapshot().m_origin, float3{1.0f, 2.0f, 3.0f}) < kEps);
        PPR_TEST_ASSERT(distance(cam.getPreviousSnapshot()->m_origin, float3{zero_v}) < kEps);
        PPR_TEST_ASSERT(cam.getSnapshot().m_viewport_size.x == 800.0f);
        PPR_TEST_ASSERT(cam.getSnapshot().m_viewport_size.y == 600.0f);

        // A second update re-baselines previous to the first snapshot.
        cam.updateModel(std::chrono::milliseconds{16}, model, viewport);
        PPR_TEST_ASSERT(distance(cam.getPreviousSnapshot()->m_origin, float3{1.0f, 2.0f, 3.0f}) < kEps);
    };

    PPR_UNIT_TEST (basis_accessors) {
        Camera cam;
        CameraModel model{};
        // NOTE: normalize â€” rotateXYZ's raw output is not guaranteed unit
        // for every angle triple, and updateModel requires a unit basis.
        model.m_basis = normalize(Quaternion::rotateXYZ(0.0f, 1.0f, 0.0f));
        model.m_origin = float3{0.0f, 0.0f, 5.0f};
        cam.updateModel(std::chrono::milliseconds{16}, model, testViewport(int2{1920, 1080}));
        PPR_TEST_ASSERT(distance(cam.getUp(), quaternionTransform(model.m_basis, math::axis_y)) < kEps);
        PPR_TEST_ASSERT(distance(cam.getForward(), quaternionTransform(model.m_basis, math::axis_z)) < kEps);
        PPR_TEST_ASSERT(distance(cam.getRight(), quaternionTransform(model.m_basis, math::axis_x)) < kEps);
        PPR_TEST_ASSERT(distance(cam.getOrigin(), model.m_origin) < kEps);
        PPR_TEST_ASSERT(std::abs(cam.getNearZ() - model.m_z_near) < kEps);
        PPR_TEST_ASSERT(std::abs(cam.getFarZ() - model.m_z_far) < kEps);
    };

    PPR_UNIT_TEST (inverse_accessors) {
        Camera cam;
        CameraModel model{};
        model.m_origin = float3{0.0f, 0.0f, 5.0f};
        cam.updateModel(std::chrono::milliseconds{16}, model, testViewport(int2{800, 600}));
        const CameraSnapshot &snap = cam.getSnapshot();
        PPR_TEST_ASSERT(matEq(cam.getInvertView(), inverse(snap.m_view)));
        PPR_TEST_ASSERT(matEq(cam.getInvertProjection(), inverse(snap.m_projection)));
        PPR_TEST_ASSERT(matEq(cam.getInvertViewProjection(), inverse(snap.m_view_projection)));
    };

    // W flies forward (+Z): a single 250ms press moves ~0.65 units at the 3 m/s base rate.
    PPR_UNIT_TEST (free_camera_translate_moves_origin) {
        FreeCameraController ctrl;
        InputMapping mapping{"FreeCameraMove"};
        ctrl.provideInputActionKeyMappings(mapping);
        InputListener listener;
        listener.addInputMapping(SharedInputMapping{&mapping}, 0);
        const InputMessage press{
            InputKey::w, InputValue{InputDigital{true}}, InputDeviceID{0u}, EInputMessageEvent::pressed};
        (void) listener.postKeyEvent(std::chrono::milliseconds{250}, press);
        CameraModel model{};
        ctrl.updateCameraModel(std::chrono::milliseconds{250}, model);
        PPR_TEST_ASSERT(model.m_origin.z > 1e-2f);
        PPR_TEST_ASSERT(std::abs(model.m_origin.x) < kEps);
        PPR_TEST_ASSERT(std::abs(model.m_origin.y) < kEps);
        PPR_TEST_ASSERT(not model.m_has_camera_cut);
    };

    PPR_UNIT_TEST (free_camera_held_key_rate) {
        FreeCameraController ctrl;
        ctrl.setPositionInertia(100000.0f);
        InputMapping mapping{"FreeCameraHeldKey"};
        ctrl.provideInputActionKeyMappings(mapping);
        InputListener listener;
        listener.addInputMapping(SharedInputMapping{&mapping}, 0);
        const InputMessage press{
            InputKey::w, InputValue{InputDigital{true}}, InputDeviceID{0u}, EInputMessageEvent::pressed};
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, press);

        CameraModel model{};
        ctrl.updateCameraModel(std::chrono::seconds{1}, model);
        const float first_z = model.m_origin.z;
        ctrl.updateCameraModel(std::chrono::seconds{1}, model);
        PPR_TEST_ASSERT(std::abs(first_z - 3.0f) < kEps);
        PPR_TEST_ASSERT(std::abs(model.m_origin.z - 6.0f) < kEps);
    };

    PPR_UNIT_TEST (free_camera_partial_key_release) {
        FreeCameraController ctrl;
        ctrl.setPositionInertia(100000.0f);
        InputMapping mapping{"FreeCameraPartialRelease"};
        ctrl.provideInputActionKeyMappings(mapping);
        InputListener listener;
        listener.addInputMapping(SharedInputMapping{&mapping}, 0);
        const InputMessage forward{
            InputKey::w, InputValue{InputDigital{true}}, InputDeviceID{0u}, EInputMessageEvent::pressed};
        const InputMessage right{
            InputKey::d, InputValue{InputDigital{true}}, InputDeviceID{0u}, EInputMessageEvent::pressed};
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, forward);
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, right);

        CameraModel model{};
        ctrl.updateCameraModel(std::chrono::seconds{1}, model);
        const InputMessage release_right{
            InputKey::d, InputValue{InputDigital{false}}, InputDeviceID{0u}, EInputMessageEvent::released};
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, release_right);
        ctrl.updateCameraModel(std::chrono::seconds{1}, model);
        PPR_TEST_ASSERT(std::abs(model.m_origin.x - 3.0f) < kEps);
        PPR_TEST_ASSERT(std::abs(model.m_origin.z - 6.0f) < kEps);
    };

    PPR_UNIT_TEST (free_camera_input_reset) {
        FreeCameraController ctrl;
        ctrl.setPositionInertia(100000.0f);
        ctrl.setRotationInertia(100000.0f);
        InputMapping mapping{"FreeCameraInputReset"};
        ctrl.provideInputActionKeyMappings(mapping);
        InputListener listener;
        listener.addInputMapping(SharedInputMapping{&mapping}, 0);
        const InputMessage forward{
            InputKey::w, InputValue{InputDigital{true}}, InputDeviceID{0u}, EInputMessageEvent::pressed};
        const InputMessage look{
            InputKey::right_mouse_button, InputValue{InputDigital{true}}, InputDeviceID{0u},
            EInputMessageEvent::pressed};
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, forward);
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, look);

        CameraModel model{};
        ctrl.updateCameraModel(std::chrono::seconds{1}, model);
        const float3 origin_before_reset = model.m_origin;
        const Quaternion basis_before_reset = model.m_basis;
        ctrl.resetInputState();

        const InputMessage mouse{
            InputKey::mouse_2d,
            InputValue{InputAxis2D{.m_absolute = float2{1.0f, 0.0f}, .m_relative = float2{1.0f, 0.0f}}},
            InputDeviceID{0u}, EInputMessageEvent::axis};
        // Reset cleared held-key rates and the look gate, so pointer motion
        // must neither drift the origin nor rotate the basis.
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, mouse);
        ctrl.updateCameraModel(std::chrono::seconds{1}, model);
        PPR_TEST_ASSERT(distance(model.m_origin, origin_before_reset) < kEps);
        PPR_TEST_ASSERT(dot(model.m_basis, basis_before_reset) > 1.0f - kEps);
    };

    // Pointer yaw needs the look gate: identical mouse motion leaves the basis
    // untouched without look held, and yaws once RMB (the look key) is held.
    // Quantitative pin: 100px * 0.0025 sensitivity * 1.8 heading ~= 0.45 rad.
    PPR_UNIT_TEST (free_camera_look_press_gates_pointer_yaw) {
        FreeCameraController ctrl;
        ctrl.setRotationInertia(100000.0f);
        InputMapping mapping{"FreeCameraLookGatedYaw"};
        ctrl.provideInputActionKeyMappings(mapping);
        InputListener listener;
        listener.addInputMapping(SharedInputMapping{&mapping}, 0);
        const InputMessage mouse{
            InputKey::mouse_2d,
            InputValue{InputAxis2D{.m_absolute = float2{100.0f, 0.0f}, .m_relative = float2{100.0f, 0.0f}}},
            InputDeviceID{0u}, EInputMessageEvent::axis};
        const InputMessage look{
            InputKey::right_mouse_button, InputValue{InputDigital{true}}, InputDeviceID{0u},
            EInputMessageEvent::pressed};
        CameraModel model{};
        // Disengaged: no look held, motion ignored.
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, mouse);
        ctrl.updateCameraModel(std::chrono::milliseconds{16}, model);
        const Quaternion disengaged_basis = model.m_basis;

        // Engaged: RMB held opens the look gate, same motion yaws.
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, look);
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, mouse);
        ctrl.updateCameraModel(std::chrono::milliseconds{16}, model);
        const float3 mouse_fwd = quaternionTransform(model.m_basis, math::axis_z);
        const float mouse_angle = std::acos(std::clamp(mouse_fwd.z, -1.0f, 1.0f));
        PPR_TEST_ASSERT(dot(model.m_basis, disengaged_basis) < 1.0f - kEps);
        PPR_TEST_ASSERT(std::abs(mouse_angle - 0.45f) < 5e-2f);
    };

    PPR_UNIT_TEST (camera_mouse_wheel_impulses) {
        // Hoisted: single Free fixture reused for both dts (was 2 fixtures).
        FreeCameraController mouse_ctrl;
        mouse_ctrl.setRotationInertia(100000.0f);
        InputMapping mouse_mapping{"FreeCameraMouseImpulse"};
        mouse_ctrl.provideInputActionKeyMappings(mouse_mapping);
        InputListener mouse_listener;
        mouse_listener.addInputMapping(SharedInputMapping{&mouse_mapping}, 0);
        const InputMessage mouse_look{
            InputKey::right_mouse_button, InputValue{InputDigital{true}}, InputDeviceID{0u},
            EInputMessageEvent::pressed};
        const InputMessage mouse_move{
            InputKey::mouse_2d,
            InputValue{InputAxis2D{.m_absolute = float2{1.0f, 0.0f}, .m_relative = float2{1.0f, 0.0f}}},
            InputDeviceID{0u}, EInputMessageEvent::axis};
        const auto mouse_rotation = [&](const TimeSpan dt) {
            (void) mouse_listener.postKeyEvent(std::chrono::milliseconds{1}, mouse_look);
            (void) mouse_listener.postKeyEvent(std::chrono::milliseconds{1}, mouse_move);
            CameraModel model{};
            mouse_ctrl.updateCameraModel(dt, model);
            const Quaternion first_rotation = model.m_basis;
            mouse_ctrl.updateCameraModel(dt, model);
            PPR_TEST_ASSERT(dot(first_rotation, model.m_basis) > 1.0f - kEps);
            return first_rotation;
        };

        const Quaternion rot_1ms = mouse_rotation(std::chrono::milliseconds{1});
        // Reset for the next dt: clear rates/impulses and teleport pose back
        // to identity (pinned rotation makes the reset exact).
        mouse_ctrl.resetInputState();
        mouse_ctrl.lookAt(float3{zero_v}, 0.0f, 0.0f, true);
        {
            CameraModel reset_model{};
            mouse_ctrl.updateCameraModel(std::chrono::milliseconds{16}, reset_model);
        }
        const Quaternion rot_100ms = mouse_rotation(std::chrono::milliseconds{100});
        PPR_TEST_ASSERT(dot(rot_1ms, rot_100ms) > 1.0f - kEps);
    };

    PPR_UNIT_TEST (free_camera_gamepad_rate) {
        FreeCameraController ctrl;
        ctrl.setPositionInertia(100000.0f);
        InputMapping mapping{"FreeCameraGamepadRate"};
        ctrl.provideInputActionKeyMappings(mapping);
        InputListener listener;
        listener.addInputMapping(SharedInputMapping{&mapping}, 0);
        InputContext context;
        context.addInputListener(safe_ptr{&listener}, 0);
        GamepadDevice device{InputDeviceID{0u}};
        const TimeSpan dt{std::chrono::seconds{1}};
        device.postGamepadAxis2DMoved(dt, context, EGamepadAxis::left_stick, float2{0.0f, 1.0f});

        CameraModel model{};
        ctrl.updateCameraModel(dt, model);
        ctrl.updateCameraModel(dt, model);
        PPR_TEST_ASSERT(std::abs(model.m_origin.z - 3.6f) < kEps);

        device.postGamepadAxis2DMoved(
            dt, context, EGamepadAxis::left_stick, float2{0.0f, device.m_left_stick.m_dead_zone / 2.0f});
        ctrl.updateCameraModel(dt, model);
        PPR_TEST_ASSERT(std::abs(model.m_origin.z - 3.6f) < kEps);

        device.postGamepadAxis2DMoved(
            dt, context, EGamepadAxis::left_stick, float2{0.0f, device.m_left_stick.m_dead_zone / 2.0f});
        ctrl.updateCameraModel(dt, model);
        PPR_TEST_ASSERT(std::abs(model.m_origin.z - 3.6f) < kEps);
    };

    // Focus/device-disconnect path: resetInputState clears retained per-key
    // rates and transient impulses, so held keys stop moving the camera.
    PPR_UNIT_TEST (camera_key_handoff_retires_rate_before_consumed_release) {
        PanCameraController controller;
        controller.setPositionInertia(100000.0f);
        controller.setViewport(planeViewport(int2{801, 603}));
        controller.focusOn(float2{100.0f, 100.0f});
        CameraModel model{};
        controller.updateCameraModel(std::chrono::milliseconds{16}, model);

        InputMapping camera_mapping{"CameraHandoff"};
        controller.provideInputActionKeyMappings(camera_mapping);
        InputAction gameplay{"GameplayHandoff", EInputValueType::digital, EInputActionFlags::none};
        InputMapping gameplay_mapping{"GameplayHandoff"};
        gameplay_mapping.mapInputKey(SharedInputAction{&gameplay}, InputKey::d);
        InputListener listener;
        listener.addInputMapping(SharedInputMapping{&gameplay_mapping}, 0);
        listener.addInputMapping(SharedInputMapping{&camera_mapping}, 1);
        const InputMessage press{
            InputKey::d, InputValue{InputDigital{true}}, InputDeviceID{0u}, EInputMessageEvent::pressed};
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, press);
        controller.updateCameraModel(std::chrono::milliseconds{16}, model);
        const auto position = model.m_origin;
        PPR_TEST_ASSERT(position.x > 100.0f);

        gameplay.setConsumeInput(true);
        controller.resetInputState();
        const InputMessage release{
            InputKey::d, InputValue{InputDigital{false}}, InputDeviceID{0u}, EInputMessageEvent::released};
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, release);
        controller.updateCameraModel(std::chrono::milliseconds{16}, model);
        PPR_TEST_ASSERT(distance(model.m_origin, position) < kEps);
    };

    PPR_UNIT_TEST (free_camera_reset_clears_held_key) {
        FreeCameraController ctrl;
        ctrl.setPositionInertia(100000.0f);
        InputMapping mapping{"FreeCameraResetHeldKey"};
        ctrl.provideInputActionKeyMappings(mapping);
        InputListener listener;
        listener.addInputMapping(SharedInputMapping{&mapping}, 0);
        const InputMessage press{
            InputKey::w, InputValue{InputDigital{true}}, InputDeviceID{0u}, EInputMessageEvent::pressed};
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, press);

        // Reset before any update: retained rate is dropped, no movement.
        ctrl.resetInputState();
        CameraModel model{};
        ctrl.updateCameraModel(std::chrono::seconds{1}, model);
        PPR_TEST_ASSERT(distance(model.m_origin, float3{zero_v}) < kEps);

        // Press again, move once, reset: second frame must not drift.
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, press);
        ctrl.updateCameraModel(std::chrono::seconds{1}, model);
        PPR_TEST_ASSERT(std::abs(model.m_origin.z - 3.0f) < kEps);
        ctrl.resetInputState();
        ctrl.updateCameraModel(std::chrono::seconds{1}, model);
        PPR_TEST_ASSERT(std::abs(model.m_origin.z - 3.0f) < kEps);
    };

    // Wheel FOV is a transient relative impulse: one frame applies, the next
    // frame without new events does not.
    PPR_UNIT_TEST (free_camera_fov_wheel_transient) {
        FreeCameraController ctrl;
        ctrl.setPositionInertia(100000.0f);
        InputMapping mapping{"FreeCameraFovWheel"};
        ctrl.provideInputActionKeyMappings(mapping);
        InputListener listener;
        listener.addInputMapping(SharedInputMapping{&mapping}, 0);
        const InputMessage wheel{
            InputKey::mouse_wheel_axis_y, InputValue{InputAxis1D{.m_absolute = 1.0f, .m_relative = 1.0f}},
            InputDeviceID{0u}, EInputMessageEvent::axis};
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, wheel);
        CameraModel model{};
        ctrl.updateCameraModel(std::chrono::milliseconds{16}, model);
        const float first_fov = model.m_fov;
        PPR_TEST_ASSERT(std::abs(first_fov - std::numbers::pi_v<float> / 3.0f) > 1e-6f);
        ctrl.updateCameraModel(std::chrono::milliseconds{16}, model);
        PPR_TEST_ASSERT(std::abs(model.m_fov - first_fov) < kEps);
    };

    // lookAt(eye, target, up) positions the camera and faces the target.
    PPR_UNIT_TEST (free_camera_look_at_target) {
        FreeCameraController ctrl;
        const float3 eye{0.0f, 0.0f, -5.0f};
        const float3 target{0.0f, 0.0f, 0.0f};
        ctrl.lookAt(eye, target, float3{0.0f, 1.0f, 0.0f}, true);
        CameraModel model{};
        ctrl.updateCameraModel(std::chrono::milliseconds{16}, model);
        PPR_TEST_ASSERT(distance(model.m_origin, eye) < kEps);
        // eye=(0,0,-5) faces target=(0,0,0): forward is exactly +Z.
        const float3 fwd = quaternionTransform(model.m_basis, math::axis_z);
        PPR_TEST_ASSERT(std::abs(fwd.x) < 1e-3f);
        PPR_TEST_ASSERT(std::abs(fwd.y) < 1e-3f);
        PPR_TEST_ASSERT(std::abs(fwd.z - 1.0f) < 1e-3f);
        PPR_TEST_ASSERT(model.m_has_camera_cut);
    };

    // lookAt(eye, heading, pitch) applies the exact yaw-pitch rotation.
    PPR_UNIT_TEST (free_camera_look_at_heading_pitch) {
        FreeCameraController ctrl;
        const float3 eye{1.0f, 2.0f, 3.0f};
        ctrl.lookAt(eye, 0.5f, 0.25f, true);
        CameraModel model{};
        ctrl.updateCameraModel(std::chrono::milliseconds{16}, model);
        PPR_TEST_ASSERT(distance(model.m_origin, eye) < kEps);
        PPR_TEST_ASSERT(dot(model.m_basis, Quaternion::rotateXYZ(0.25f, 0.5f, 0.0f)) > 1.0f - 1e-6f);
        PPR_TEST_ASSERT(model.m_has_camera_cut);
    };

    // A teleport skips delta consumption for that frame.
    PPR_UNIT_TEST (free_camera_teleport_skips_delta) {
        FreeCameraController ctrl;
        InputMapping mapping{"FreeCameraTeleport"};
        ctrl.provideInputActionKeyMappings(mapping);
        InputListener listener;
        listener.addInputMapping(SharedInputMapping{&mapping}, 0);
        const float3 eye{1.0f, 2.0f, 3.0f};
        ctrl.lookAt(eye, 0.5f, 0.25f, true);
        const InputMessage press{
            InputKey::w, InputValue{InputDigital{true}}, InputDeviceID{0u}, EInputMessageEvent::pressed};
        (void) listener.postKeyEvent(std::chrono::milliseconds{16}, press);
        CameraModel model{};
        ctrl.updateCameraModel(std::chrono::milliseconds{16}, model);
        // Teleport skips delta consumption: position stays at the teleport eye.
        PPR_TEST_ASSERT(distance(model.m_origin, eye) < kEps);
        PPR_TEST_ASSERT(model.m_has_camera_cut);
    };

    // Pointer motion rotates only while the look button is held (RMB).
    PPR_UNIT_TEST (free_camera_mouse_look_gate) {
        FreeCameraController ctrl;
        ctrl.setRotationInertia(2.0f);
        ctrl.lookAt(float3{0.0f, 0.0f, -5.0f}, float3{0.0f, 0.0f, 0.0f}, float3{0.0f, 1.0f, 0.0f}, true);
        CameraModel model{};
        ctrl.updateCameraModel(std::chrono::milliseconds{16}, model);
        const float3 base_forward = quaternionTransform(model.m_basis, math::axis_z);

        InputMapping mapping{"FreeCameraMouse"};
        ctrl.provideInputActionKeyMappings(mapping);
        InputListener listener;
        listener.addInputMapping(SharedInputMapping{&mapping}, 0);
        const auto mouse = [](const float x) {
            return InputMessage{
                InputKey::mouse_2d,
                InputValue{InputAxis2D{.m_absolute = float2{x, 0.0f}, .m_relative = float2{x, 0.0f}}},
                InputDeviceID{0u}, EInputMessageEvent::axis};
        };

        // Without the look button held, pointer motion does not rotate.
        (void) listener.postKeyEvent(std::chrono::milliseconds{250}, mouse(100.0f));
        ctrl.updateCameraModel(std::chrono::milliseconds{250}, model);
        PPR_TEST_ASSERT(distance(quaternionTransform(model.m_basis, math::axis_z), base_forward) < 1e-6f);

        // Holding RMB gates pointer rotation.
        const InputMessage look{
            InputKey::right_mouse_button, InputValue{InputDigital{true}}, InputDeviceID{0u},
            EInputMessageEvent::pressed};
        (void) listener.postKeyEvent(std::chrono::milliseconds{250}, look);
        (void) listener.postKeyEvent(std::chrono::milliseconds{250}, mouse(100.0f));
        ctrl.updateCameraModel(std::chrono::milliseconds{250}, model);
        PPR_TEST_ASSERT(distance(quaternionTransform(model.m_basis, math::axis_z), base_forward) > 1e-2f);
    };

    // Q/E oppose: Q yaws one way, E yaws the other, with equal magnitude.
    // Pins the -float2(1,0)/+float2(1,0) rotation wiring (both keys fed the
    // same +speed before, so Q and E rotated identically).
    PPR_UNIT_TEST (free_camera_qe_oppose) {
        const auto yawForward = [](const InputKey key) {
            FreeCameraController ctrl;
            InputMapping mapping{"FreeCameraQEOppose"};
            ctrl.provideInputActionKeyMappings(mapping);
            InputListener listener;
            listener.addInputMapping(SharedInputMapping{&mapping}, 0);
            const InputMessage press{
                key, InputValue{InputDigital{true}}, InputDeviceID{0u}, EInputMessageEvent::pressed};
            (void) listener.postKeyEvent(std::chrono::milliseconds{250}, press);
            CameraModel model{};
            ctrl.updateCameraModel(std::chrono::milliseconds{250}, model);
            return quaternionTransform(model.m_basis, math::axis_z);
        };

        const float3 fwd_q = yawForward(InputKey::q);
        const float3 fwd_e = yawForward(InputKey::e);
        // Both keys yaw measurably, in opposite directions, symmetrically.
        PPR_TEST_ASSERT(std::abs(fwd_q.x) > 1e-1f);
        PPR_TEST_ASSERT(std::abs(fwd_e.x) > 1e-1f);
        PPR_TEST_ASSERT(fwd_q.x * fwd_e.x < -1e-2f);
        PPR_TEST_ASSERT(std::abs(std::abs(fwd_q.x) - std::abs(fwd_e.x)) < 1e-3f);
        PPR_TEST_ASSERT(std::abs(fwd_q.z - fwd_e.z) < 1e-3f);
        // Pure yaw: no pitch leak into Y.
        PPR_TEST_ASSERT(std::abs(fwd_q.y) < 1e-3f);
        PPR_TEST_ASSERT(std::abs(fwd_e.y) < 1e-3f);
    };

    // Heading/pitch wiring: pure-heading input yaws (moves forward X, not Y)
    // and pure-pitch input pitches (moves forward Y, not X). Pins the
    // rotateXYZ(pitch, heading, roll) argument order: heading drives yaw/X
    // motion, pitch drives pitch/Y motion. Rx(t) * fwd = (0, -sin t, cos t)
    // moves Y, while Rz(t) * fwd = (0, 0, 1) leaves forward untouched, so a
    // roll-axis wiring swap would show up here as missing/extra motion.
    // NOTE: starts from identity, where pre/post-multiply composition
    // coincide, so composition itself is pinned by the level tests below.
    PPR_UNIT_TEST (free_camera_heading_pitch_wiring) {
        const auto driveKey = [](const InputKey key) {
            FreeCameraController ctrl;
            InputMapping mapping{"FreeCameraHeadingWiring"};
            ctrl.provideInputActionKeyMappings(mapping);
            InputListener listener;
            listener.addInputMapping(SharedInputMapping{&mapping}, 0);
            const InputMessage press{
                key, InputValue{InputDigital{true}}, InputDeviceID{0u}, EInputMessageEvent::pressed};
            (void) listener.postKeyEvent(std::chrono::milliseconds{250}, press);
            CameraModel model{};
            ctrl.updateCameraModel(std::chrono::milliseconds{250}, model);
            return quaternionTransform(model.m_basis, math::axis_z);
        };

        // E feeds absolute.x only, i.e. pure heading: yaw moves, pitch does not.
        const float3 yaw_fwd = driveKey(InputKey::e);
        PPR_TEST_ASSERT(std::abs(yaw_fwd.x) > 1e-1f);
        PPR_TEST_ASSERT(std::abs(yaw_fwd.y) < 1e-3f);

        // Pointer Y (with RMB held) feeds relative.y only, i.e. pure pitch.
        FreeCameraController pitch_ctrl;
        InputMapping pitch_mapping{"FreeCameraPitchWiring"};
        pitch_ctrl.provideInputActionKeyMappings(pitch_mapping);
        InputListener pitch_listener;
        pitch_listener.addInputMapping(SharedInputMapping{&pitch_mapping}, 0);
        const InputMessage look{
            InputKey::right_mouse_button, InputValue{InputDigital{true}}, InputDeviceID{0u},
            EInputMessageEvent::pressed};
        (void) pitch_listener.postKeyEvent(std::chrono::milliseconds{250}, look);
        const InputMessage mouse{
            InputKey::mouse_2d,
            InputValue{InputAxis2D{.m_absolute = float2{0.0f, 100.0f}, .m_relative = float2{0.0f, 100.0f}}},
            InputDeviceID{0u}, EInputMessageEvent::axis};
        (void) pitch_listener.postKeyEvent(std::chrono::milliseconds{250}, mouse);
        CameraModel pitch_model{};
        pitch_ctrl.updateCameraModel(std::chrono::milliseconds{250}, pitch_model);
        const float3 pitch_fwd = quaternionTransform(pitch_model.m_basis, math::axis_z);
        PPR_TEST_ASSERT(std::abs(pitch_fwd.y) > 1e-2f);
        PPR_TEST_ASSERT(std::abs(pitch_fwd.x) < 1e-3f);
    };

    // Yaw-then-pitch stays level: after an E-key yaw, a pure pointer-Y pitch
    // must not roll the horizon. Fails on premultiplied composition, where
    // pitch about world X tilts camera-right out of horizontal.
    PPR_UNIT_TEST (free_camera_look_stays_level_after_yaw) {
        FreeCameraController ctrl;
        ctrl.setRotationInertia(100000.0f);
        InputMapping mapping{"FreeCameraLevelAfterYaw"};
        ctrl.provideInputActionKeyMappings(mapping);
        InputListener listener;
        listener.addInputMapping(SharedInputMapping{&mapping}, 0);

        // Frame 1: E-key yaw for 250ms -> heading 1.8 * 0.25 = 0.45 rad.
        const InputMessage yaw{
            InputKey::e, InputValue{InputDigital{true}}, InputDeviceID{0u}, EInputMessageEvent::pressed};
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, yaw);
        CameraModel model{};
        ctrl.updateCameraModel(std::chrono::milliseconds{250}, model);

        // Frame 2: release yaw, then RMB-gated pointer-Y pitch of 100px ->
        // pitch 100 * 0.0025 * 1.2 = 0.3 rad.
        const InputMessage yaw_release{
            InputKey::e, InputValue{InputDigital{false}}, InputDeviceID{0u}, EInputMessageEvent::released};
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, yaw_release);
        const InputMessage look{
            InputKey::right_mouse_button, InputValue{InputDigital{true}}, InputDeviceID{0u},
            EInputMessageEvent::pressed};
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, look);
        const InputMessage mouse{
            InputKey::mouse_2d,
            InputValue{InputAxis2D{.m_absolute = float2{0.0f, 100.0f}, .m_relative = float2{0.0f, 100.0f}}},
            InputDeviceID{0u}, EInputMessageEvent::axis};
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, mouse);
        ctrl.updateCameraModel(std::chrono::milliseconds{16}, model);

        constexpr float kExpectedPitch = 100.0f * 0.0025f * 1.2f;
        const float3 right = quaternionTransform(model.m_basis, math::axis_x);
        const float3 fwd = quaternionTransform(model.m_basis, math::axis_z);
        // Horizon level: camera-right stays in the world XZ plane.
        PPR_TEST_ASSERT(std::abs(dot(right, math::axis_y)) < 1e-3f);
        // Elevation all reaches pitch: fwd.y is -sin(pitch), untouched by yaw.
        PPR_TEST_ASSERT(std::abs(fwd.y + std::sin(kExpectedPitch)) < 1e-2f);
    };

    // Mixed heading+pitch frames stay level and regroup exactly: two
    // consecutive diagonal-look frames must equal rotateXYZ(sum pitch, sum
    // heading, 0). Fails on premultiplied composition and on naive
    // postmultiply (raw * delta), which both leave degrees of roll.
    PPR_UNIT_TEST (free_camera_look_mixed_input_stays_level) {
        FreeCameraController ctrl;
        ctrl.setRotationInertia(100000.0f);
        InputMapping mapping{"FreeCameraMixedLevel"};
        ctrl.provideInputActionKeyMappings(mapping);
        InputListener listener;
        listener.addInputMapping(SharedInputMapping{&mapping}, 0);
        const InputMessage look{
            InputKey::right_mouse_button, InputValue{InputDigital{true}}, InputDeviceID{0u},
            EInputMessageEvent::pressed};
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, look);
        CameraModel model{};
        constexpr float kPx = 100.0f;
        constexpr float kPy = 100.0f;
        for (int i = 0; i < 2; ++i) {
            const InputMessage mouse{
                InputKey::mouse_2d,
                InputValue{InputAxis2D{.m_absolute = float2{kPx, kPy}, .m_relative = float2{kPx, kPy}}},
                InputDeviceID{0u}, EInputMessageEvent::axis};
            (void) listener.postKeyEvent(std::chrono::milliseconds{1}, mouse);
            ctrl.updateCameraModel(std::chrono::milliseconds{16}, model);
        }

        constexpr float kSumHeading = 2.0f * kPx * 0.0025f * 1.8f;
        constexpr float kSumPitch = 2.0f * kPy * 0.0025f * 1.2f;
        const Quaternion expected = Quaternion::rotateXYZ(kSumPitch, kSumHeading, 0.0f);
        const float3 right = quaternionTransform(model.m_basis, math::axis_x);
        PPR_TEST_ASSERT(std::abs(dot(right, math::axis_y)) < 1e-3f);
        PPR_TEST_ASSERT(dot(model.m_basis, expected) > 1.0f - 1e-3f);
    };

    // Incremental look matches the absolute setter: N small diagonal frames
    // accumulate to the same basis as lookAt(eye, sum heading, sum pitch).
    PPR_UNIT_TEST (free_camera_look_incremental_matches_absolute) {
        FreeCameraController ctrl;
        ctrl.setRotationInertia(100000.0f);
        InputMapping mapping{"FreeCameraIncrementalAbsolute"};
        ctrl.provideInputActionKeyMappings(mapping);
        InputListener listener;
        listener.addInputMapping(SharedInputMapping{&mapping}, 0);
        const InputMessage look{
            InputKey::right_mouse_button, InputValue{InputDigital{true}}, InputDeviceID{0u},
            EInputMessageEvent::pressed};
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, look);
        CameraModel model{};
        constexpr int kFrames = 4;
        constexpr float kPx = 50.0f;
        constexpr float kPy = 50.0f;
        for (int i = 0; i < kFrames; ++i) {
            const InputMessage mouse{
                InputKey::mouse_2d,
                InputValue{InputAxis2D{.m_absolute = float2{kPx, kPy}, .m_relative = float2{kPx, kPy}}},
                InputDeviceID{0u}, EInputMessageEvent::axis};
            (void) listener.postKeyEvent(std::chrono::milliseconds{1}, mouse);
            ctrl.updateCameraModel(std::chrono::milliseconds{16}, model);
        }

        constexpr float kSumHeading = static_cast<float>(kFrames) * kPx * 0.0025f * 1.8f;
        constexpr float kSumPitch = static_cast<float>(kFrames) * kPy * 0.0025f * 1.2f;
        FreeCameraController absolute;
        absolute.lookAt(float3{zero_v}, kSumHeading, kSumPitch, true);
        CameraModel absolute_model{};
        absolute.updateCameraModel(std::chrono::milliseconds{16}, absolute_model);
        PPR_TEST_ASSERT(dot(model.m_basis, absolute_model.m_basis) > 1.0f - 1e-3f);
        const float3 right = quaternionTransform(model.m_basis, math::axis_x);
        PPR_TEST_ASSERT(std::abs(dot(right, math::axis_y)) < 1e-3f);
    };

    // Pitch clamps at +-89 degrees on the incremental look path: sustained
    // pointer-Y drive pins at the limit with a level horizon, and a single
    // ~344-degree flick lands on the limit instead of crossing the pole
    // inverted (the rejected asin form folds past 90 degrees).
    PPR_UNIT_TEST (free_camera_pitch_clamped) {
        constexpr float kMaxPitch = 89.0f * std::numbers::pi_v<float> / 180.0f;
        const auto pitchOf = [](const Quaternion &basis) {
            const float3 fwd = quaternionTransform(basis, math::axis_z);
            const float3 up = quaternionTransform(basis, math::axis_y);
            return std::atan2(-fwd.y, up.y);
        };
        const auto postMouseY = [](InputListener &listener, const float pixels_y) {
            const InputMessage mouse{
                InputKey::mouse_2d,
                InputValue{InputAxis2D{.m_absolute = float2{0.0f, pixels_y}, .m_relative = float2{0.0f, pixels_y}}},
                InputDeviceID{0u}, EInputMessageEvent::axis};
            (void) listener.postKeyEvent(std::chrono::milliseconds{1}, mouse);
        };

        // Sustained drive up pins at +89 deg, then sustained drive down
        // traverses through zero and pins at -89 deg.
        FreeCameraController ctrl;
        ctrl.setRotationInertia(100000.0f);
        InputMapping mapping{"FreeCameraPitchClamp"};
        ctrl.provideInputActionKeyMappings(mapping);
        InputListener listener;
        listener.addInputMapping(SharedInputMapping{&mapping}, 0);
        const InputMessage look{
            InputKey::right_mouse_button, InputValue{InputDigital{true}}, InputDeviceID{0u},
            EInputMessageEvent::pressed};
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, look);
        CameraModel model{};
        for (int i = 0; i < 6; ++i) {
            // 200px -> 0.6 rad per frame; the limit binds from frame 3 on.
            postMouseY(listener, 200.0f);
            ctrl.updateCameraModel(std::chrono::milliseconds{16}, model);
            PPR_TEST_ASSERT(std::abs(pitchOf(model.m_basis)) <= kMaxPitch + 1e-2f);
        }
        // Limit actually reached: within ~1 deg of 89, horizon level.
        PPR_TEST_ASSERT(std::abs(pitchOf(model.m_basis) - kMaxPitch) < 2e-2f);
        PPR_TEST_ASSERT(std::abs(dot(quaternionTransform(model.m_basis, math::axis_x), math::axis_y)) < 1e-3f);
        for (int i = 0; i < 12; ++i) {
            postMouseY(listener, -200.0f);
            ctrl.updateCameraModel(std::chrono::milliseconds{16}, model);
            PPR_TEST_ASSERT(std::abs(pitchOf(model.m_basis)) <= kMaxPitch + 1e-2f);
        }
        PPR_TEST_ASSERT(std::abs(pitchOf(model.m_basis) + kMaxPitch) < 2e-2f);
        PPR_TEST_ASSERT(std::abs(dot(quaternionTransform(model.m_basis, math::axis_x), math::axis_y)) < 1e-3f);

        // Single-frame ~103 deg flick (600px * 0.0025 * 1.2 = 1.8 rad) pins
        // at +89 deg instead of crossing the pole inverted (asin would fold
        // it to ~77 deg with a flipped up vector).
        // NOTE: kept under 180 deg on purpose: a larger sweep (e.g. 344 deg)
        // is rotation-identical to its mod-360 counterpart (-16 deg), so no
        // basis-level clamp can distinguish them; the clamp sees wound angles.
        // Hoisted: reuse the sustained fixture (was a second fixture).
        ctrl.resetInputState();
        ctrl.lookAt(float3{zero_v}, 0.0f, 0.0f, true);
        {
            CameraModel reset_model{};
            ctrl.updateCameraModel(std::chrono::milliseconds{16}, reset_model);
        }
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, look);
        postMouseY(listener, 600.0f);
        CameraModel flick_model{};
        ctrl.updateCameraModel(std::chrono::milliseconds{16}, flick_model);
        PPR_TEST_ASSERT(std::abs(pitchOf(flick_model.m_basis) - kMaxPitch) < 2e-2f);
        const float3 flick_fwd = quaternionTransform(flick_model.m_basis, math::axis_z);
        const float3 flick_up = quaternionTransform(flick_model.m_basis, math::axis_y);
        // Correct side of the pole: forward keeps the input's pitch sign,
        // not flipped past the pole.
        PPR_TEST_ASSERT(flick_fwd.y < -0.9f);
        PPR_TEST_ASSERT(flick_up.y > 0.0f);
        PPR_TEST_ASSERT(std::abs(dot(quaternionTransform(flick_model.m_basis, math::axis_x), math::axis_y)) < 1e-3f);
    };

    // Real controller accessors return the configured values.
    PPR_UNIT_TEST (free_camera_accessors) {
        FreeCameraController ctrl;
        PPR_TEST_ASSERT(distance(ctrl.getPosition(), float3{zero_v}) < kEps);
        PPR_TEST_ASSERT(std::abs(ctrl.getFov() - std::numbers::pi_v<float> / 3.0f) < kEps);
        PPR_TEST_ASSERT(std::abs(ctrl.getSpeedMultiplier() - 1.0f) < kEps);
        PPR_TEST_ASSERT(distance(ctrl.getTranslateSpeed(), float3{3.0f, 3.0f, 3.0f}) < kEps);
        PPR_TEST_ASSERT(distance(ctrl.getRotateSpeed(), float2{1.8f, 1.2f}) < kEps);
        PPR_TEST_ASSERT(std::abs(ctrl.getPositionInertia() - 8.0f) < kEps);
        ctrl.setPositionInertia(1.0f);
        PPR_TEST_ASSERT(std::abs(ctrl.getPositionInertia() - 1.0f) < kEps);
        PPR_TEST_ASSERT(std::abs(ctrl.getRotationInertia() - 8.0f) < kEps);
        ctrl.setRotationInertia(1.0f);
        PPR_TEST_ASSERT(std::abs(ctrl.getRotationInertia() - 1.0f) < kEps);
        PPR_TEST_ASSERT(not ctrl.hasTeleported());
        ctrl.lookAt(float3{1.0f, 2.0f, 3.0f}, 0.0f, 0.0f, true);
        PPR_TEST_ASSERT(ctrl.hasTeleported());
        PPR_TEST_ASSERT(distance(ctrl.getPosition(), float3{1.0f, 2.0f, 3.0f}) < kEps);
    };

    // Orbit keeps target/radius: lookAt fixes both, setOrbitRadius re-seats the eye.
    PPR_UNIT_TEST (orbit_camera_look_at_and_radius) {
        OrbitCameraController ctrl;
        const float3 eye{4.0f, 3.0f, -2.0f};
        const float3 target{-1.0f, 1.0f, 5.0f};
        ctrl.lookAt(eye, target, true);
        CameraModel model{};
        ctrl.updateCameraModel(std::chrono::milliseconds{16}, model);
        PPR_TEST_ASSERT(distance(model.m_origin, eye) < 1e-3f);
        PPR_TEST_ASSERT(distance(ctrl.getOrbitTarget(), target) < kEps);
        PPR_TEST_ASSERT(distance(model.m_origin, target) > 2.0f);
        PPR_TEST_ASSERT(model.m_has_camera_cut);

        ctrl.setOrbitRadius(2.0f, true);
        ctrl.updateCameraModel(std::chrono::milliseconds{16}, model);
        PPR_TEST_ASSERT(std::abs(distance(model.m_origin, target) - 2.0f) < 1e-3f);
        PPR_TEST_ASSERT(distance(ctrl.getOrbitTarget(), target) < kEps);
        PPR_TEST_ASSERT(model.m_has_camera_cut);
    };

    // Phase 2: primed held input is frame-partition invariant. Equal wall time
    // at 30/60/120Hz converges within tolerance, and motion is meaningful
    // (the old pow(dt, 1/s) contract stalled near zero post-priming).
    PPR_UNIT_TEST (free_camera_primed_held_key_partition_invariant) {
        const auto run_at = [](const int steps, const TimeSpan step) {
            FreeCameraController ctrl;
            InputMapping mapping{"FreeCameraPrimedPartition"};
            ctrl.provideInputActionKeyMappings(mapping);
            InputListener listener;
            listener.addInputMapping(SharedInputMapping{&mapping}, 0);
            CameraModel model{};
            ctrl.updateCameraModel(std::chrono::milliseconds{16}, model); // prime filters
            const InputMessage press{
                InputKey::w, InputValue{InputDigital{true}}, InputDeviceID{0u}, EInputMessageEvent::pressed};
            (void) listener.postKeyEvent(std::chrono::milliseconds{1}, press);
            for (int i = 0; i < steps; ++i) {
                ctrl.updateCameraModel(step, model);
            }
            return model.m_origin.z;
        };

        const float at30 = run_at(30, TimeSpan{std::chrono::microseconds{33333}});
        const float at60 = run_at(60, TimeSpan{std::chrono::microseconds{16667}});
        const float at120 = run_at(120, TimeSpan{std::chrono::microseconds{8333}});
        // Meaningful motion after 1s of held input (not stalled near zero).
        PPR_TEST_ASSERT(at30 > 0.5f);
        PPR_TEST_ASSERT(at60 > 0.5f);
        PPR_TEST_ASSERT(at120 > 0.5f);
        // Equal wall time converges regardless of partitioning.
        PPR_TEST_ASSERT(std::abs(at30 - at60) < 5e-2f);
        PPR_TEST_ASSERT(std::abs(at60 - at120) < 5e-2f);
        PPR_TEST_ASSERT(std::abs(at30 - at120) < 5e-2f);
    };

    // Retune pin: E-key yaw runs at ~1.8 rad/s and pointer gain is
    // ~0.0045 rad/px heading (0.0025 px sensitivity x 1.8 rad/s).
    PPR_UNIT_TEST (free_camera_retuned_rates) {
        FreeCameraController ctrl;
        PPR_TEST_ASSERT(distance(ctrl.getRotateSpeed(), float2{1.8f, 1.2f}) < kEps);
        PPR_TEST_ASSERT(distance(ctrl.m_mouse_sensitivity, float2{0.0025f, 0.0025f}) < 1e-6f);
        PPR_TEST_ASSERT(std::abs(ctrl.m_mouse_sensitivity.x * ctrl.getRotateSpeed().x - 0.0045f) < 1e-6f);

        // Keyboard yaw: holding E for 1s (inertia pinned) yaws ~1.8 rad.
        ctrl.setRotationInertia(100000.0f);
        InputMapping mapping{"FreeCameraRetunedYaw"};
        ctrl.provideInputActionKeyMappings(mapping);
        InputListener listener;
        listener.addInputMapping(SharedInputMapping{&mapping}, 0);
        const InputMessage press{
            InputKey::e, InputValue{InputDigital{true}}, InputDeviceID{0u}, EInputMessageEvent::pressed};
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, press);
        CameraModel model{};
        ctrl.updateCameraModel(std::chrono::seconds{1}, model);
        const float3 yawed = quaternionTransform(model.m_basis, math::axis_z);
        const float yaw_angle = std::acos(std::clamp(yawed.z, -1.0f, 1.0f));
        PPR_TEST_ASSERT(std::abs(yaw_angle - 1.8f) < 5e-2f);

        // Mouse gain: 100px with RMB held yaws ~0.45 rad (100 x 0.0045).
        // Hoisted: reuse the keyboard fixture (was a second fixture).
        ctrl.resetInputState();
        ctrl.lookAt(float3{zero_v}, 0.0f, 0.0f, true);
        {
            CameraModel reset_model{};
            ctrl.updateCameraModel(std::chrono::milliseconds{16}, reset_model);
        }
        const InputMessage look{
            InputKey::right_mouse_button, InputValue{InputDigital{true}}, InputDeviceID{0u},
            EInputMessageEvent::pressed};
        const InputMessage mouse{
            InputKey::mouse_2d,
            InputValue{InputAxis2D{.m_absolute = float2{100.0f, 0.0f}, .m_relative = float2{100.0f, 0.0f}}},
            InputDeviceID{0u}, EInputMessageEvent::axis};
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, look);
        (void) listener.postKeyEvent(std::chrono::milliseconds{1}, mouse);
        CameraModel mouse_model{};
        ctrl.updateCameraModel(std::chrono::milliseconds{16}, mouse_model);
        const float3 mouse_fwd = quaternionTransform(mouse_model.m_basis, math::axis_z);
        const float mouse_angle = std::acos(std::clamp(mouse_fwd.z, -1.0f, 1.0f));
        PPR_TEST_ASSERT(std::abs(mouse_angle - 0.45f) < 5e-2f);
    };

    PPR_UNIT_TEST (math_inverse_identity) {
        const float4x4 identity{
            float4{1.0f, 0.0f, 0.0f, 0.0f}, float4{0.0f, 1.0f, 0.0f, 0.0f}, float4{0.0f, 0.0f, 1.0f, 0.0f},
            float4{0.0f, 0.0f, 0.0f, 1.0f}};
        PPR_TEST_ASSERT(matEq(inverse(identity), identity));
        const float4x4 scale{
            float4{2.0f, 0.0f, 3.0f, 0.0f}, float4{0.0f, 3.0f, 0.0f, 0.0f}, float4{0.0f, 0.0f, 4.0f, 0.0f},
            float4{0.0f, 0.0f, 0.0f, 1.0f}};
        PPR_TEST_ASSERT(matEq(inverse(scale) * scale, identity));
    };

    PPR_UNIT_TEST (math_inverse_involution) {
        const float4x4 m{
            float4{1.0f, 2.0f, 3.0f, 0.0f}, float4{0.0f, 1.0f, 4.0f, 0.0f}, float4{5.0f, 0.0f, 1.0f, 0.0f},
            float4{0.0f, 0.0f, 0.0f, 1.0f}};
        PPR_TEST_ASSERT(matEq(inverse(inverse(m)), m));
    };
} // namespace pP::tests::detail

namespace pP::tests {
    const UnitTest camera = UnitTest::Named("camera") / [](UnitTest::IRun &_) -> void {
        _.recurse({
            detail::camera_model,
            detail::ortho_default_scale_preserves_pixel_extent,
            detail::ortho_scale_updates_projection_inverse_and_frustum,
            detail::plane_camera_projects_front_with_positive_increasing_depth,
            detail::plane_camera_wheel_anchors_odd_native_pixels_across_resize,
            detail::plane_camera_drag_keeps_pressed_world_point_with_no_inertial_lag,
            detail::plane_camera_edge_zoom_anchors_before_world_clamp,
            detail::plane_camera_pick_rejects_missed_plane_and_undoes_native_picture_mapping,
            detail::plane_camera_keyboard_pan_tracks_logical_plane_scale,
            detail::plane_camera_focus_and_follow_are_centred,
            detail::plane_camera_restores_centre_and_height_after_preview,
            detail::viewport_size,
            detail::velocity,
            detail::cut_velocity,
            detail::frustum_from_update_model,
            detail::empty_jitter,
            detail::zero_to_one_frustum_near_plane,
            detail::look_at_canonical,
            detail::look_at_eye_to_origin,
            detail::look_at_target_distance,
            detail::look_at_orthonormal_bis,
            detail::math_inverse_identity,
            detail::math_inverse_involution,
            detail::mode_accessors,
            detail::state_accessors,
            detail::basis_accessors,
            detail::inverse_accessors,
            detail::free_camera_translate_moves_origin,
            detail::free_camera_held_key_rate,
            detail::free_camera_partial_key_release,
            detail::free_camera_input_reset,
            detail::free_camera_look_press_gates_pointer_yaw,
            detail::camera_mouse_wheel_impulses,
            detail::free_camera_gamepad_rate,
            detail::free_camera_reset_clears_held_key,
            detail::camera_key_handoff_retires_rate_before_consumed_release,
            detail::free_camera_fov_wheel_transient,
            detail::free_camera_look_at_target,
            detail::free_camera_look_at_heading_pitch,
            detail::free_camera_teleport_skips_delta,
            detail::free_camera_mouse_look_gate,
            detail::free_camera_qe_oppose,
            detail::free_camera_heading_pitch_wiring,
            detail::free_camera_look_stays_level_after_yaw,
            detail::free_camera_look_mixed_input_stays_level,
            detail::free_camera_look_incremental_matches_absolute,
            detail::free_camera_pitch_clamped,
            detail::free_camera_accessors,
            detail::free_camera_retuned_rates,
            detail::orbit_camera_look_at_and_radius,
            detail::free_camera_primed_held_key_partition_invariant,
        });
    };

    const UnitTest &cameraTests() noexcept {
        return camera;
    }
} // namespace pP::tests
