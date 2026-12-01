module;

export module engine.app:scene.camera.controller;

import std;
import engine.core;
import engine.math;

import :input.filtered_analog;
import :input.action;
import :input.key;
import :scene.camera;

export namespace pP {
    class InputMapping;

    // ------------------------------------------------------------------
    // camera controller interface
    // ------------------------------------------------------------------

    class ICameraController : public safe_object {
    public:
        // ReSharper disable once CppHidingFunction
        virtual ~ICameraController() noexcept = default;

        virtual void provideInputActionKeyMappings(InputMapping &out_mapping) const = 0;

        virtual void updateCameraModel(TimeSpan dt, CameraModel &model) noexcept = 0;

        virtual void resetInputState() noexcept {
        }
    };

    // ------------------------------------------------------------------
    // dummy camera controller
    // ------------------------------------------------------------------

    class DummyCameraController final : public ICameraController {
    public:
        DummyCameraController() noexcept = default;

        void provideInputActionKeyMappings(InputMapping &) const override {
        }

        void updateCameraModel(TimeSpan, CameraModel &) noexcept override {
        }
    };

    namespace details {
        // ------------------------------------------------------------------
        // basic camera controller
        // ------------------------------------------------------------------

        class BasicCameraController : public ICameraController {
        public:
            const std::unique_ptr<InputAction> m_translate_action{};
            const std::unique_ptr<InputAction> m_rotate_action{};
            const std::unique_ptr<InputAction> m_speed_action{};
            const std::unique_ptr<InputAction> m_fov_action{};
            const std::unique_ptr<InputAction> m_look_action{};

            // Convergence rates (s^-1) for the frame-invariant FilteredAnalog
            // contract (alpha = 1 - exp(-lambda * dt)). Position/rotation use
            // a ~125ms time constant: responsive yet smooth at 60Hz
            // (alpha ~= 0.12). FOV keeps the slower 0.8 rate; speed uses 2.5.
            FilteredAnalog<Quaternion> m_rotation_analog{identity_v, 8.0f};
            FilteredAnalog<float3> m_position_analog{zero_v, 8.0f};
            FilteredAnalog<float> m_fov_analog{pi_over_3_v<>, 0.8f};
            FilteredAnalog<float> m_speed_analog{1.0f, 2.5f};

            float2 m_fov_min_max{pi_v<float> / 9.0f, pi_v<float> / 2.0f};
            float2 m_speed_multiplier_min_max{0.1f, 20.0f};

            float2 m_mouse_sensitivity{0.0025f, 0.0025f};
            float2 m_gamepad_sensitivity{0.6f, 0.5f};

            float m_forward_speed{3.0f};
            float m_strafe_speed{3.0f};
            float m_upward_speed{3.0f};

            float m_heading_speed{1.8f};
            float m_pitch_speed{1.2f};

            [[nodiscard]] bool hasTeleported() const noexcept {
                return m_has_teleported;
            }

            [[nodiscard]] float3 getPosition() const noexcept {
                return m_position_analog.filtered();
            }
            [[nodiscard]] Quaternion getRotation() const noexcept {
                return m_rotation_analog.filtered();
            }
            [[nodiscard]] float getFov() const noexcept {
                return m_fov_analog.filtered();
            }
            [[nodiscard]] float getSpeedMultiplier() const noexcept {
                return m_speed_analog.filtered();
            }

            [[nodiscard]] float3 getTranslateSpeed() const noexcept {
                return float3(m_strafe_speed, m_upward_speed, m_forward_speed);
            }
            [[nodiscard]] float2 getRotateSpeed() const noexcept {
                return float2(m_heading_speed, m_pitch_speed);
            }

            [[nodiscard]] float getPositionInertia() const noexcept {
                return m_position_analog.sensitivity();
            }
            void setPositionInertia(const float value) noexcept {
                m_position_analog.setSensitivity(value);
            }

            [[nodiscard]] float getRotationInertia() const noexcept {
                return m_rotation_analog.sensitivity();
            }
            void setRotationInertia(const float value) noexcept {
                m_rotation_analog.setSensitivity(value);
            }

            void resetInputState() noexcept override;

            void updateCameraModel(TimeSpan dt, CameraModel &model) noexcept override;

            void provideInputActionKeyMappings(InputMapping &out_mapping) const noexcept override;

        protected:
            static constexpr float kMaxPitch = 89.0f * pi_v<float> / 180.0f;

            BasicCameraController();

            virtual void updateCameraPose_(TimeSpan dt, CameraModel &model) noexcept;

            void provideSpeedInputActionKeyMappings_(InputMapping &out_mapping) const noexcept;

            void setTranslateRate_(const InputKey &key, const float3 &rate) noexcept;

            void setRotateRate_(const InputKey &key, const float2 &rate) noexcept;

            void setSpeedRate_(const InputKey &key, float rate) noexcept;

            void setFovRate_(const InputKey &key, float rate) noexcept;

            void translateCamera_(const float3 &delta) noexcept {
                m_delta_position += delta;
            }

            void rotateCamera_(float heading, float pitch, float roll = zero_v) noexcept;

            Quaternion advanceLook_(std::optional<float> max_pitch) noexcept;

            Quaternion m_delta_heading{identity_v};
            Quaternion m_delta_pitch_roll{identity_v};
            float3 m_delta_position{zero_v};

            FlatMap<InputKey, float3> m_translate_rates{};
            FlatMap<InputKey, float2> m_rotate_rates{};
            FlatMap<InputKey, float> m_speed_rates{};
            FlatMap<InputKey, float> m_fov_rates{};

            float3 m_translate_impulse{zero_v};
            float2 m_rotate_impulse{zero_v};
            float m_speed_impulse{zero_v};
            float m_fov_impulse{zero_v};

            bool m_has_teleported{false};
            bool m_has_mouse_look{false};
        };
    }

    // ------------------------------------------------------------------
    // free camera controller
    // ------------------------------------------------------------------

    class FreeCameraController final : public details::BasicCameraController {
    public:
        FreeCameraController() = default;

        void lookAt(const float3 &eye, float heading, float pitch, bool has_teleported = false) noexcept;

        void lookAt(const float3 &eye, const float3 &target, const float3 &up, bool has_teleported = false) noexcept;

        void provideInputActionKeyMappings(InputMapping &out_mapping) const noexcept override;
    };

    // ------------------------------------------------------------------
    // fixed-plane perspective camera
    // ------------------------------------------------------------------

    /// Maps the client cursor to the unjittered camera picture in native pixels.
    /// The picture can extend past the native window (crop) or sit inside it (letterbox).
    struct PlaneCameraViewport {
        float2 m_client_size{zero_v};
        int2 m_native_size{zero_v};
        int2 m_picture_origin{zero_v};
        int2 m_picture_size{zero_v};

        [[nodiscard]] bool isDrawable() const noexcept;
        [[nodiscard]] std::optional<float2> ndcAt(float2 cursor_client) const noexcept;
        [[nodiscard]] float2 clientAt(float2 ndc) const noexcept;
    };

    [[nodiscard]] CameraModel makePlaneCameraModel(
        float2 centre, float plane_height, float cell_metres, float thickness_metres) noexcept;

    /// Intersects the unjittered depth segment with z=0. The terrain's XY bounds
    /// are deliberately not applied here; interaction callers check their own bounds.
    [[nodiscard]] std::optional<float2> pickCameraPlane(
        const CameraSnapshot &camera, const PlaneCameraViewport &viewport, float2 cursor_client) noexcept;

    class PanCameraController final : public details::BasicCameraController {
    public:
        using ViewportSource = std23::function_ref<PlaneCameraViewport() noexcept>;

        /// A live source lets the client supply geometry after the native event pump.
        /// If supplied, it must outlive the controller's frame updates.
        explicit PanCameraController(std::optional<ViewportSource> viewport_source = {});

        [[nodiscard]] std::error_code setWorldGeometry(
            float extent, float cell_metres, float thickness_metres) noexcept;
        [[nodiscard]] std::error_code setPlaneHeight(float height) noexcept;

        void setViewport(const PlaneCameraViewport &viewport) noexcept {
            m_viewport = viewport;
        }

        /// Teleport cut to a new centre; bounds apply on the next update.
        void focusOn(float2 world_xy) noexcept;

        void setFollowTarget(const std::optional<float2> &target) noexcept {
            m_follow_target = target;
        }

        [[nodiscard]] std::optional<float2> getFollowTarget() const noexcept {
            return m_follow_target;
        }

        [[nodiscard]] float getPlaneHeight() const noexcept {
            return m_plane_height;
        }

        [[nodiscard]] float2 getCentre() const noexcept;
        [[nodiscard]] float getLogicalMetresPerPixel() const noexcept;

        [[nodiscard]] const PlaneCameraViewport &getViewport() const noexcept {
            return m_viewport;
        }

        void resetInputState() noexcept override;
        void updateCameraModel(TimeSpan dt, CameraModel &model) noexcept override;
        void provideInputActionKeyMappings(InputMapping &out_mapping) const noexcept override;

    private:
        void updateCameraPose_(TimeSpan dt, CameraModel &model) noexcept override;

        [[nodiscard]] float clampPlaneHeight_(float height) const noexcept;
        [[nodiscard]] std::optional<float2> planeOffsetAt_(float2 cursor, float height) const noexcept;

        void applyAnchoredZoom_() noexcept;
        void applyGrab_() noexcept;
        void easeFollowTarget_(TimeSpan dt) noexcept;
        void clampCentre_() noexcept;

        std::unique_ptr<InputAction> m_zoom_action{
            std::make_unique<InputAction>("CameraDolly", EInputValueType::axis_1d)};
        std::unique_ptr<InputAction> m_grab_action{
            std::make_unique<InputAction>("CameraPanGrab", EInputValueType::digital)};

        std::optional<ViewportSource> m_viewport_source;
        PlaneCameraViewport m_viewport{};

        std::optional<float2> m_follow_target{};
        std::optional<float2> m_cursor{};
        std::optional<float2> m_grab_anchor{};
        float2 m_grab_cursor{zero_v};

        float m_world_extent{1024.0f};
        float m_cell_metres{1.0f};
        float m_thickness_metres{1.0f};
        float m_plane_height{64.0f};
        float m_zoom_impulse{0.0f};
        bool m_grab_released{false};
    };

    // ------------------------------------------------------------------
    // orbit camera controller
    // ------------------------------------------------------------------

    class OrbitCameraController final : public details::BasicCameraController {
    public:
        OrbitCameraController() = default;

        [[nodiscard]] float3 getOrbitTarget() const noexcept {
            return m_target_analog.filtered();
        }

        void setOrbitTarget(const float3 &target, bool has_teleported = false) noexcept;

        void setOrbitRadius(float radius, bool has_teleported = false) noexcept;

        void lookAt(const float3 &eye, const float3 &target, bool has_teleported = false) noexcept;

        void provideInputActionKeyMappings(InputMapping &out_mapping) const noexcept override;

    protected:
        void updateCameraPose_(TimeSpan dt, CameraModel &model) noexcept override;

        FilteredAnalog<float3> m_target_analog{zero_v, 8.0f};
        FilteredAnalog<float> m_radius_analog{1.0f, 8.0f};
    };
}
