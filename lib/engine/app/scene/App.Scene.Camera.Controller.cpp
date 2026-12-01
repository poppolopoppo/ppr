module;
#include "pP/Macros.h"
module engine.app;

import :scene.camera.controller;
import :input.action;
import :input.filtered_analog;
import :input.key;

import engine.core;
import engine.math;
import engine.rhi;
import std;

namespace pP {
    PPR_DEFINE_LOG_CATEGORY(CameraController, debug, none)

    namespace {
        // ------------------------------------------------------------------
        // shared motion helpers
        // ------------------------------------------------------------------

        [[nodiscard]] bool isIdentityRotation_(const Quaternion &q) noexcept {
            return std::abs(dot(q, Quaternion::identity())) > 1.0f - 1e-6f;
        }

        [[nodiscard]] Quaternion normalizedOrIdentity_(const Quaternion &q) noexcept {
            return dot(q, q) > epsilon_v<float> ? normalize(q) : Quaternion::identity();
        }

        [[nodiscard]] Quaternion clampPitch_(const Quaternion &basis, const float max_pitch) noexcept {
            const float pitch = static_cast<float>(
                std::atan2(-quaternionTransform(basis, math::forward).y, quaternionTransform(basis, math::axis_y).y));
            if (std::abs(pitch) > max_pitch) {
                return normalize(basis * Quaternion::rotateX(std::copysign(max_pitch, pitch) - pitch));
            }
            return basis;
        }

        // Pan translation integrates per-second rates; clamp the frame so a
        // hitch never teleports. Non-positive/non-finite rests instead.
        [[nodiscard]] TimeSpan clampFrameDt_(const TimeSpan dt) noexcept {
            const double seconds = time::seconds(dt);
            if (not std::isfinite(seconds) or seconds <= 0.0) {
                return TimeSpan{};
            }
            const double clamped = std::min(seconds, 0.25);
            return std::chrono::duration_cast<TimeSpan>(std::chrono::duration<double>(clamped));
        }

    } // namespace

    // ------------------------------------------------------------------
    // BasicCameraController — abstract with common controls for all others
    // ------------------------------------------------------------------

    details::BasicCameraController::BasicCameraController() // NOLINT(*-use-equals-default)
        : m_translate_action{std::make_unique<InputAction>("CameraMove", EInputValueType::axis_3d)},
          m_rotate_action{std::make_unique<InputAction>("CameraRotate", EInputValueType::axis_2d)},
          m_speed_action{std::make_unique<InputAction>("CameraSpeed", EInputValueType::axis_1d)},
          m_fov_action{std::make_unique<InputAction>("CameraFov", EInputValueType::axis_1d)},
          m_look_action{std::make_unique<InputAction>("CameraLook", EInputValueType::digital)} {
        m_translate_action->setTriggered(
            [self{safe_ptr(this)}](const InputActionEvent &event, const InputKey &key) noexcept {
                const InputAxis3D &value = event.getAxis3DValue();
                if (key.isMouse()) {
                    self->m_translate_impulse += value.m_relative;
                } else {
                    self->setTranslateRate_(key, value.m_absolute);
                }
            });
        m_translate_action->setCompleted(
            [self{safe_ptr(this)}](const InputActionEvent &, const InputKey &key) noexcept {
                self->setTranslateRate_(key, float3{zero_v});
            });

        m_rotate_action->setTriggered([this](const InputActionEvent &event, const InputKey &key) noexcept {
            if (const auto &[absolute, relative] = event.getAxis2DValue(); key != InputKey::mouse_2d) {
                setRotateRate_(key, absolute);
            } else if (m_has_mouse_look) {
                m_rotate_impulse += relative;
            }
        });
        m_rotate_action->setCompleted(
            [this](const InputActionEvent &, const InputKey &key) noexcept { setRotateRate_(key, float2{zero_v}); });

        m_speed_action->setTriggered([this](const InputActionEvent &event, const InputKey &key) noexcept {
            setSpeedRate_(key, event.getAxis1DValue().m_absolute);
        });
        m_speed_action->setCompleted(
            [this](const InputActionEvent &, const InputKey &key) noexcept { setSpeedRate_(key, 0.0f); });

        m_fov_action->setTriggered([this](const InputActionEvent &event, const InputKey &key) noexcept {
            const InputAxis1D value = event.getAxis1DValue();
            if (key.isMouse()) {
                m_fov_impulse += value.m_relative;
            } else {
                setFovRate_(key, value.m_absolute);
            }
        });
        m_fov_action->setCompleted(
            [this](const InputActionEvent &, const InputKey &key) noexcept { setFovRate_(key, 0.0f); });

        m_look_action->setStarted(
            [this](const InputActionEvent &, const InputKey &) noexcept { m_has_mouse_look = true; });
        m_look_action->setCompleted(
            [this](const InputActionEvent &, const InputKey &) noexcept { m_has_mouse_look = false; });
    }

    void details::BasicCameraController::resetInputState() noexcept {
        m_translate_rates.clear();
        m_rotate_rates.clear();
        m_speed_rates.clear();
        m_fov_rates.clear();

        m_delta_heading = Quaternion::identity();
        m_delta_pitch_roll = Quaternion::identity();
        m_delta_position = float3{zero_v};
        m_translate_impulse = float3{zero_v};
        m_rotate_impulse = float2{zero_v};
        m_speed_impulse = zero_v;
        m_fov_impulse = zero_v;
        m_has_mouse_look = false;
    }

    void details::BasicCameraController::rotateCamera_(
        const float heading, const float pitch, const float roll) noexcept {
        // Heading is a world-Y pre-multiply; pitch/roll are body-local post-multiplies.
        // Exact regrouping into Ry(sum H) * q * Rx(sum P) * Rz(sum R) holds because roll
        // is unused today, keeping every pitch factor adjacent to the raw basis.
        m_delta_heading = Quaternion::rotateY(heading) * m_delta_heading;
        m_delta_pitch_roll = m_delta_pitch_roll * Quaternion::rotateX(pitch) * Quaternion::rotateZ(roll);
    }

    Quaternion details::BasicCameraController::advanceLook_(const std::optional<float> max_pitch) noexcept {
        if (isIdentityRotation_(m_delta_heading) and isIdentityRotation_(m_delta_pitch_roll)) {
            return m_rotation_analog.raw();
        }
        const Quaternion combined = normalizedOrIdentity_(
            m_delta_heading * m_rotation_analog.raw() * m_delta_pitch_roll);
        if (max_pitch.has_value()) {
            return clampPitch_(combined, *max_pitch);
        }
        return combined;
    }

    void details::BasicCameraController::setTranslateRate_(const InputKey &key, const float3 &rate) noexcept {
        if (dot2(rate) > epsilon_v<float>) {
            m_translate_rates.insert_or_assign(key, rate);
        } else {
            m_translate_rates.erase(key);
        }
    }

    void details::BasicCameraController::setRotateRate_(const InputKey &key, const float2 &rate) noexcept {
        if (dot2(rate) > epsilon_v<float>) {
            m_rotate_rates.insert_or_assign(key, rate);
        } else {
            m_rotate_rates.erase(key);
        }
    }

    void details::BasicCameraController::setSpeedRate_(const InputKey &key, const float rate) noexcept {
        if (rate != 0.0f) {
            m_speed_rates.insert_or_assign(key, rate);
        } else {
            m_speed_rates.erase(key);
        }
    }

    void details::BasicCameraController::setFovRate_(const InputKey &key, const float rate) noexcept {
        if (rate != 0.0f) {
            m_fov_rates.insert_or_assign(key, rate);
        } else {
            m_fov_rates.erase(key);
        }
    }

    void details::BasicCameraController::updateCameraModel(const TimeSpan dt, CameraModel &model) noexcept {
        const auto elapsed_seconds = static_cast<float>(time::seconds(dt));

        float3 translate_rate{zero_v};
        for (const float3 &rate: m_translate_rates.values()) {
            translate_rate += rate;
        }
        m_delta_position += float3(elapsed_seconds) * translate_rate + m_translate_impulse;

        float2 rotate_rate{zero_v};
        for (const float2 &rate: m_rotate_rates.values()) {
            rotate_rate += rate;
        }
        const float2 rotation = float2(elapsed_seconds) * rotate_rate + m_rotate_impulse;
        rotateCamera_(rotation.x, rotation.y);

        float speed_rate{zero_v};
        for (const float rate: m_speed_rates.values()) {
            speed_rate += rate;
        }
        m_speed_analog.addClamp(
            speed_rate * elapsed_seconds + m_speed_impulse, m_speed_multiplier_min_max.x, m_speed_multiplier_min_max.y);

        float fov_rate{zero_v};
        for (const float rate: m_fov_rates.values()) {
            fov_rate += rate;
        }
        m_fov_analog.addClamp(fov_rate * elapsed_seconds + m_fov_impulse, m_fov_min_max.x, m_fov_min_max.y);

        m_fov_analog.update(dt);
        m_speed_analog.update(dt);

        updateCameraPose_(dt, model);

        model.m_fov = m_fov_analog.filtered();
        model.m_has_camera_cut = m_has_teleported;

        m_delta_heading = Quaternion::identity();
        m_delta_pitch_roll = Quaternion::identity();
        m_delta_position = float3{zero_v};
        m_translate_impulse = float3{zero_v};
        m_rotate_impulse = float2{zero_v};
        m_speed_impulse = zero_v;
        m_fov_impulse = zero_v;
        m_has_teleported = false;
    }

    void details::BasicCameraController::updateCameraPose_(const TimeSpan dt, CameraModel &model) noexcept {
        if (not m_has_teleported) {
            m_rotation_analog.setRaw(advanceLook_(kMaxPitch));
        }
        m_rotation_analog.update(dt);

        if (not m_has_teleported and dot2(m_delta_position) > 0.0f) {
            const float3 local_delta = m_delta_position * float3(m_speed_analog.filtered());
            const float3 world_delta = quaternionTransform(m_rotation_analog.raw(), local_delta);
            m_position_analog.add(world_delta);
        }
        m_position_analog.update(dt);

        model.m_origin = m_position_analog.filtered();
        model.m_basis = normalize(m_rotation_analog.filtered());
    }

    void details::BasicCameraController::provideInputActionKeyMappings(InputMapping &out_mapping) const noexcept {
        // enable mouse look when RMB down, disable when up:

        out_mapping.mapInputKey(SharedInputAction(m_look_action.get()), InputKey::right_mouse_button);

        provideSpeedInputActionKeyMappings_(out_mapping);

        const auto fov_modifier = [this](const float delta) -> InputModifierEvent {
            return [self{safe_ptr(this)}, delta](const TimeSpan, InputValue &output) noexcept {
                output = output.modulate(delta * std::max(self->m_fov_min_max.y - self->m_fov_min_max.x, 0.0f));
            };
        };

        out_mapping.mapInputKey(SharedInputAction(m_fov_action.get()), InputKey::add, fov_modifier(0.08f));
        out_mapping.mapInputKey(SharedInputAction(m_fov_action.get()), InputKey::subtract, fov_modifier(-0.08f));
    }

    void details::BasicCameraController::provideSpeedInputActionKeyMappings_(InputMapping &out_mapping) const noexcept {
        const auto speed_modifier = [this](const float delta) -> InputModifierEvent {
            return [self{safe_ptr(this)}, delta](const TimeSpan, InputValue &output) noexcept {
                output = output.modulate(
                    delta * std::max(self->m_speed_multiplier_min_max.y - self->m_speed_multiplier_min_max.x, 0.0f));
            };
        };

        out_mapping.mapInputKey(SharedInputAction(m_speed_action.get()), InputKey::left_shift, speed_modifier(0.015f));
        out_mapping.mapInputKey(
            SharedInputAction(m_speed_action.get()), InputKey::left_control, speed_modifier(-0.015f));
        out_mapping.mapInputKey(
            SharedInputAction(m_speed_action.get()), InputKey::gamepad_left_shoulder, speed_modifier(-0.01f));
        out_mapping.mapInputKey(
            SharedInputAction(m_speed_action.get()), InputKey::gamepad_right_shoulder, speed_modifier(0.01f));
    }

    // ------------------------------------------------------------------
    // FreeCameraController — free-flight camera controller
    // ------------------------------------------------------------------

    void FreeCameraController::lookAt(
        const float3 &eye, const float3 &target, const float3 &up, const bool has_teleported) noexcept {
        const float3 forward = safeNormalize<float, 3u>(target - eye, math::forward);
        const float3 right = normalize(cross(up, forward));
        const float3 corrected_up = cross(forward, right);
        const Quaternion rotation(float3x3{right, corrected_up, forward});

        if (has_teleported) {
            m_has_teleported = true;
            m_position_analog.reset(eye);
            m_rotation_analog.reset(rotation);
        } else {
            m_position_analog.setRaw(eye);
            m_rotation_analog.setRaw(rotation);
        }
    }

    void FreeCameraController::lookAt(
        const float3 &eye, const float heading, const float pitch, const bool has_teleported) noexcept {
        if (has_teleported) {
            m_has_teleported = true;
            m_position_analog.reset(eye);
            m_rotation_analog.reset(Quaternion::rotateXYZ(pitch, heading, 0.0f));
        } else {
            m_position_analog.setRaw(eye);
            m_rotation_analog.setRaw(Quaternion::rotateXYZ(pitch, heading, 0.0f));
        }
    }

    void FreeCameraController::provideInputActionKeyMappings(InputMapping &out_mapping) const noexcept {
        BasicCameraController::provideInputActionKeyMappings(out_mapping);

        // translation:

        const auto translate_modifier = [this](const float3 &delta) -> InputModifierEvent {
            return [self{safe_ptr(this)}, delta](const TimeSpan, InputValue &output) noexcept {
                output = output.modulate(delta * self->getTranslateSpeed());
            };
        };

        out_mapping.mapInputKey(
            SharedInputAction(m_translate_action.get()), InputKey::w, translate_modifier(math::forward));
        out_mapping.mapInputKey(
            SharedInputAction(m_translate_action.get()), InputKey::s, translate_modifier(math::backward));
        out_mapping.mapInputKey(
            SharedInputAction(m_translate_action.get()), InputKey::a, translate_modifier(math::left));
        out_mapping.mapInputKey(
            SharedInputAction(m_translate_action.get()), InputKey::d, translate_modifier(math::right));

        out_mapping.mapInputKey(
            SharedInputAction(m_translate_action.get()), InputKey::up_arrow, translate_modifier(math::forward));
        out_mapping.mapInputKey(
            SharedInputAction(m_translate_action.get()), InputKey::down_arrow, translate_modifier(math::backward));
        out_mapping.mapInputKey(
            SharedInputAction(m_translate_action.get()), InputKey::left_arrow, translate_modifier(math::left));
        out_mapping.mapInputKey(
            SharedInputAction(m_translate_action.get()), InputKey::right_arrow, translate_modifier(math::right));

        out_mapping.mapInputKey(
            SharedInputAction(m_translate_action.get()), InputKey::page_up, translate_modifier(math::up));
        out_mapping.mapInputKey(
            SharedInputAction(m_translate_action.get()), InputKey::page_down, translate_modifier(math::down));

        out_mapping.mapInputKey(
            SharedInputAction(m_translate_action.get()), InputKey::gamepad_dpad_up, translate_modifier(math::up));
        out_mapping.mapInputKey(
            SharedInputAction(m_translate_action.get()), InputKey::gamepad_dpad_down, translate_modifier(math::down));

        out_mapping.mapInputKey(
            SharedInputAction(m_translate_action.get()), InputKey::gamepad_left_2d,
            [self{safe_ptr(this)}](const TimeSpan, InputValue &output) noexcept {
                output = output.modulate(float3(self->m_gamepad_sensitivity.x) * self->getTranslateSpeed());
            });

        // rotation:

        out_mapping.mapInputKey(
            SharedInputAction(m_rotate_action.get()), InputKey::q,
            [self{safe_ptr(this)}](const TimeSpan, InputValue &output) noexcept {
                output = output.modulate(-float2{1.0f, 0.0f} * self->getRotateSpeed());
            });
        out_mapping.mapInputKey(
            SharedInputAction(m_rotate_action.get()), InputKey::e,
            [self{safe_ptr(this)}](const TimeSpan, InputValue &output) noexcept {
                output = output.modulate(float2{1.0f, 0.0f} * self->getRotateSpeed());
            });
        out_mapping.mapInputKey(
            SharedInputAction(m_rotate_action.get()), InputKey::mouse_2d,
            [self{safe_ptr(this)}](const TimeSpan, InputValue &output) noexcept {
                output = output.modulate(self->m_mouse_sensitivity * self->getRotateSpeed());
            });
        out_mapping.mapInputKey(
            SharedInputAction(m_rotate_action.get()), InputKey::gamepad_right_2d,
            [self{safe_ptr(this)}](const TimeSpan, InputValue &output) noexcept {
                output = output.modulate(
                    float2{1.0f, -1.0f} * float2(self->m_gamepad_sensitivity.y) * self->getRotateSpeed());
            });

        // fov:

        const auto fov_modifier = [this](const float delta) -> InputModifierEvent {
            return [self{safe_ptr(this)}, delta](const TimeSpan, InputValue &output) noexcept {
                output = output.modulate(delta * std::max(self->m_fov_min_max.y - self->m_fov_min_max.x, 0.0f));
            };
        };

        out_mapping.mapInputKey(
            SharedInputAction(m_fov_action.get()), InputKey::mouse_wheel_axis_y, fov_modifier(0.01f));
    }

    // ------------------------------------------------------------------
    // fixed-plane perspective projection and picking
    // ------------------------------------------------------------------

    namespace {
        constexpr float kPlaneFov = 50.0f * pi_v<float> / 180.0f;
        constexpr float kPanPixelsPerSecond = 600.0f;

        [[nodiscard]] bool isPositiveFinite_(const float value) noexcept {
            return std::isfinite(value) and value > 0.0f;
        }

        [[nodiscard]] float planeAspect_(const PlaneCameraViewport &viewport) noexcept {
            return viewport.isDrawable() ? viewport.m_client_size.x / viewport.m_client_size.y : 1.0f;
        }

        [[nodiscard]] std::optional<float2> intersectPlane_(
            const float2 ndc, const float4x4 &inverse_projection, const float4x4 &inverse_view,
            const float3 eye) noexcept {
            const float4 near_h = float4{ndc.x, ndc.y, 0.0f, 1.0f} * inverse_projection;
            const float4 far_h = float4{ndc.x, ndc.y, 1.0f, 1.0f} * inverse_projection;
            if (not isPositiveFinite_(near_h.w) or not isPositiveFinite_(far_h.w)) {
                return std::nullopt;
            }

            // Unproject relative to the eye. Applying the view rotation with
            // w=0 keeps large world XY translations out of the endpoint difference.
            const float4 near_offset = float4{float3(near_h.xyz) / near_h.w, 0.0f} * inverse_view;
            const float4 far_offset = float4{float3(far_h.xyz) / far_h.w, 0.0f} * inverse_view;
            const float dz = far_offset.z - near_offset.z;
            if (not std::isfinite(dz) or dz == 0.0f) {
                return std::nullopt;
            }

            const float t = -(eye.z + near_offset.z) / dz;
            if (not (t >= 0.0f and t <= 1.0f)) {
                return std::nullopt;
            }

            const float2 hit{
                eye.x + std::lerp(near_offset.x, far_offset.x, t), eye.y + std::lerp(near_offset.y, far_offset.y, t)};
            if (not std::isfinite(hit.x) or not std::isfinite(hit.y)) {
                return std::nullopt;
            }

            return hit;
        }
    }

    bool PlaneCameraViewport::isDrawable() const noexcept {
        return isPositiveFinite_(m_client_size.x) and
               isPositiveFinite_(m_client_size.y) and
               m_native_size.x > 0 and
               m_native_size.y > 0 and
               m_picture_size.x > 0 and
               m_picture_size.y > 0;
    }

    std::optional<float2> PlaneCameraViewport::ndcAt(const float2 cursor_client) const noexcept {
        const auto axis = [](const float cursor, const float client, const int native, const int origin,
                              const int picture) -> std::optional<float> {
            if (not (cursor >= 0.0f and cursor < client)) {
                return std::nullopt;
            }

            const auto native_extent = static_cast<float>(native);
            const auto picture_extent = static_cast<float>(picture);
            const float native_pixel = std::min(std::floor(cursor * native_extent / client), native_extent - 1.0f);
            const float pixel = native_pixel + 0.5f - static_cast<float>(origin);
            if (not (pixel >= 0.0f and pixel < picture_extent)) {
                return std::nullopt;
            }

            return pixel / picture_extent * 2.0f - 1.0f;
        };

        if (not isDrawable()) {
            return std::nullopt;
        }

        const auto x = axis(cursor_client.x, m_client_size.x, m_native_size.x, m_picture_origin.x, m_picture_size.x);
        const auto y = axis(cursor_client.y, m_client_size.y, m_native_size.y, m_picture_origin.y, m_picture_size.y);
        if (not x or not y) {
            return std::nullopt;
        }

        return float2{*x, -*y};
    }

    float2 PlaneCameraViewport::clientAt(const float2 ndc) const noexcept {
        PPR_ASSERT(isDrawable());

        return float2{
            (static_cast<float>(m_picture_origin.x) + (ndc.x + 1.0f) * 0.5f * static_cast<float>(m_picture_size.x)) *
                m_client_size.x /
                static_cast<float>(m_native_size.x),
            (static_cast<float>(m_picture_origin.y) + (1.0f - ndc.y) * 0.5f * static_cast<float>(m_picture_size.y)) *
                m_client_size.y /
                static_cast<float>(m_native_size.y)};
    }

    CameraModel makePlaneCameraModel(
        const float2 centre, const float plane_height, const float cell_metres, const float thickness_metres) noexcept {
        const float distance_to_plane = plane_height / (2.0f * std::tan(kPlaneFov * 0.5f));
        return CameraModel{
            .m_origin = float3{centre.x, centre.y, -distance_to_plane},
            .m_fov = kPlaneFov,
            .m_z_near = std::max(distance_to_plane * 0.5f, distance_to_plane - 4.0f * cell_metres),
            .m_z_far = distance_to_plane + thickness_metres + 16.0f * cell_metres};
    }

    std::optional<float2> pickCameraPlane(
        const CameraSnapshot &camera, const PlaneCameraViewport &viewport, const float2 cursor_client) noexcept {
        const auto ndc = viewport.ndcAt(cursor_client);
        if (not ndc or camera.m_viewport_size.y <= 0.0f) {
            return std::nullopt;
        }

        return intersectPlane_(*ndc, camera.m_invert_projection, camera.m_invert_view, camera.m_origin);
    }

    // ------------------------------------------------------------------
    // fixed-plane camera input and framing
    // ------------------------------------------------------------------

    PanCameraController::PanCameraController(const std::optional<ViewportSource> viewport_source)
        : m_viewport_source(viewport_source) {
        m_fov_analog.reset(kPlaneFov);
        m_zoom_action->setTriggered([self{safe_ptr(this)}](const InputActionEvent &event, const InputKey &) noexcept {
            const float notches = event.getAxis1DValue().m_relative;
            if (std::isfinite(notches)) {
                self->m_zoom_impulse = std::clamp(
                    self->m_zoom_impulse + std::clamp(notches, -100.0f, 100.0f), -100.0f, 100.0f);
            }
        });

        m_grab_action->setStarted([self{safe_ptr(this)}](const InputActionEvent &, const InputKey &) noexcept {
            self->m_grab_anchor.reset();
            self->m_grab_released = false;
            if (not self->m_cursor) {
                return;
            }

            self->m_grab_cursor = *self->m_cursor;
            if (const auto offset = self->planeOffsetAt_(self->m_grab_cursor, self->m_plane_height)) {
                self->m_grab_anchor = self->getCentre() + *offset;
            }
        });
        m_grab_action->setCompleted([self{safe_ptr(this)}](const InputActionEvent &, const InputKey &) noexcept {
            self->m_grab_released = true;
        });

        m_translate_action->setTriggered(
            [self{safe_ptr(this)}](const InputActionEvent &event, const InputKey &key) noexcept {
                if (key != InputKey::mouse_2d) {
                    self->setTranslateRate_(key, event.getAxis3DValue().m_absolute);
                    return;
                }

                self->m_cursor = event.getAxis2DValue().m_absolute;
                if (self->m_grab_anchor and not self->m_grab_released) {
                    self->m_grab_cursor = *self->m_cursor;
                }
            });
    }

    std::error_code PanCameraController::setWorldGeometry(
        const float extent, const float cell_metres, const float thickness_metres) noexcept {
        const bool valid = isPositiveFinite_(extent) and
                           isPositiveFinite_(cell_metres) and
                           isPositiveFinite_(thickness_metres);
        PPR_RETURN_ERROR_ON_FAIL(
            CameraController, valid ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

        m_world_extent = extent;
        m_cell_metres = cell_metres;
        m_thickness_metres = thickness_metres;
        return {};
    }

    std::error_code PanCameraController::setPlaneHeight(const float height) noexcept {
        PPR_RETURN_ERROR_ON_FAIL(
            CameraController,
            isPositiveFinite_(height) ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

        m_plane_height = height;
        m_zoom_impulse = 0.0f;
        return {};
    }

    float2 PanCameraController::getCentre() const noexcept {
        const float3 position = m_position_analog.filtered();
        return float2{position.x, position.y};
    }

    float PanCameraController::getLogicalMetresPerPixel() const noexcept {
        return m_viewport.isDrawable() ? m_plane_height / m_viewport.m_client_size.y : 0.0f;
    }

    void PanCameraController::focusOn(const float2 world_xy) noexcept {
        m_position_analog.reset(float3{world_xy.x, world_xy.y, 0.0f});
        m_grab_anchor.reset();
        m_has_teleported = true;
    }

    void PanCameraController::resetInputState() noexcept {
        BasicCameraController::resetInputState();

        m_zoom_impulse = 0.0f;
        m_grab_anchor.reset();
        m_grab_released = false;
        m_follow_target.reset();
    }

    void PanCameraController::updateCameraModel(const TimeSpan dt, CameraModel &model) noexcept {
        if (m_viewport_source) {
            m_viewport = (*m_viewport_source)();
        }

        m_plane_height = clampPlaneHeight_(m_plane_height);
        applyAnchoredZoom_();
        BasicCameraController::updateCameraModel(clampFrameDt_(dt), model);

        const bool cut = model.m_has_camera_cut;
        model = makePlaneCameraModel(getCentre(), m_plane_height, m_cell_metres, m_thickness_metres);
        model.m_has_camera_cut = cut;
    }

    void PanCameraController::updateCameraPose_(const TimeSpan dt, CameraModel &model) noexcept {
        if (not m_translate_rates.empty() or m_grab_anchor) {
            m_follow_target.reset();
        }

        const float pan_rate = kPanPixelsPerSecond * getLogicalMetresPerPixel();
        m_delta_position *= float3{pan_rate, pan_rate, 0.0f};
        easeFollowTarget_(dt);
        BasicCameraController::updateCameraPose_(dt, model);

        applyGrab_();
        clampCentre_();
    }

    float PanCameraController::clampPlaneHeight_(const float height) const noexcept {
        const float minimum = 8.0f * m_cell_metres;
        const float maximum = std::max(minimum, std::min(m_world_extent, m_world_extent / planeAspect_(m_viewport)));
        return std::clamp(height, minimum, maximum);
    }

    std::optional<float2> PanCameraController::planeOffsetAt_(const float2 cursor, const float height) const noexcept {
        const auto ndc = m_viewport.ndcAt(cursor);
        if (not ndc) {
            return std::nullopt;
        }

        const CameraModel model = makePlaneCameraModel(float2{zero_v}, height, m_cell_metres, m_thickness_metres);
        const auto projection = rhi::getPerspectiveMatrix(
            model.m_fov, planeAspect_(m_viewport), model.m_z_near, model.m_z_far);
        return intersectPlane_(*ndc, inverse(projection), float4x4::identity(), model.m_origin);
    }

    void PanCameraController::applyAnchoredZoom_() noexcept {
        const float notches = std::exchange(m_zoom_impulse, 0.0f);
        if (notches == 0.0f) {
            return;
        }
        m_follow_target.reset();

        const float old_height = m_plane_height;
        m_plane_height = clampPlaneHeight_(old_height * std::pow(1.2f, -notches));
        if (not m_cursor or m_plane_height == old_height) {
            return;
        }

        const auto before = planeOffsetAt_(*m_cursor, old_height);
        const auto after = planeOffsetAt_(*m_cursor, m_plane_height);
        if (before and after) {
            // The common centre cancels in old pick minus new pick. Clamp
            // only after applying this unbounded displacement.
            const float2 centre = getCentre() + (*before - *after);
            m_position_analog.reset(float3{centre.x, centre.y, 0.0f});
        }
    }

    void PanCameraController::applyGrab_() noexcept {
        if (m_grab_anchor) {
            if (const auto offset = planeOffsetAt_(m_grab_cursor, m_plane_height)) {
                const float2 centre = *m_grab_anchor - *offset;
                m_position_analog.reset(float3{centre.x, centre.y, 0.0f});
            }
        }

        if (std::exchange(m_grab_released, false)) {
            m_grab_anchor.reset();
        }
    }

    void PanCameraController::easeFollowTarget_(const TimeSpan dt) noexcept {
        if (not m_follow_target) {
            return;
        }

        float3 position = m_position_analog.raw();
        const float2 delta = *m_follow_target - float2{position.x, position.y};
        const float max_step = kPanPixelsPerSecond * getLogicalMetresPerPixel() * static_cast<float>(time::seconds(dt));
        const float distance_to_target = length(delta);
        const float2 step = distance_to_target > max_step ? delta * (max_step / distance_to_target) : delta;
        position.x += step.x;
        position.y += step.y;

        m_position_analog.setRaw(position);
    }

    void PanCameraController::clampCentre_() noexcept {
        if (not m_viewport.isDrawable()) {
            return;
        }

        const auto clamp_axis = [extent = m_world_extent](const float value, const float half_span) {
            const float min_centre = std::min(extent * 0.5f, half_span);
            return std::clamp(value, min_centre, extent - min_centre);
        };
        const float half_height = m_plane_height * 0.5f;
        const float half_width = half_height * planeAspect_(m_viewport);

        const float2 centre = getCentre();
        const float2 clipped{clamp_axis(centre.x, half_width), clamp_axis(centre.y, half_height)};
        if (clipped.x != centre.x or clipped.y != centre.y) {
            m_position_analog.reset(float3{clipped.x, clipped.y, 0.0f});
            return;
        }

        const float3 raw = m_position_analog.raw();
        m_position_analog.setRaw(float3{clamp_axis(raw.x, half_width), clamp_axis(raw.y, half_height), 0.0f});
    }

    void PanCameraController::provideInputActionKeyMappings(InputMapping &out_mapping) const noexcept {
        provideSpeedInputActionKeyMappings_(out_mapping);
        out_mapping.mapInputKey(SharedInputAction(m_zoom_action.get()), InputKey::mouse_wheel_axis_y);
        out_mapping.mapInputKey(SharedInputAction(m_grab_action.get()), InputKey::middle_mouse_button);

        const SharedInputAction move{m_translate_action.get()};
        const auto direction = [](const float3 delta) -> InputModifierEvent {
            return [delta](const TimeSpan, InputValue &output) noexcept { output = output.modulate(delta); };
        };

        out_mapping.mapInputKey(move, InputKey::w, direction(math::up));
        out_mapping.mapInputKey(move, InputKey::s, direction(math::down));
        out_mapping.mapInputKey(move, InputKey::a, direction(math::left));
        out_mapping.mapInputKey(move, InputKey::d, direction(math::right));
        out_mapping.mapInputKey(move, InputKey::up_arrow, direction(math::up));
        out_mapping.mapInputKey(move, InputKey::down_arrow, direction(math::down));
        out_mapping.mapInputKey(move, InputKey::left_arrow, direction(math::left));
        out_mapping.mapInputKey(move, InputKey::right_arrow, direction(math::right));
        out_mapping.mapInputKey(move, InputKey::gamepad_dpad_up, direction(math::up));
        out_mapping.mapInputKey(move, InputKey::gamepad_dpad_down, direction(math::down));
        out_mapping.mapInputKey(move, InputKey::gamepad_dpad_left, direction(math::left));
        out_mapping.mapInputKey(move, InputKey::gamepad_dpad_right, direction(math::right));

        out_mapping.mapInputKey(move, InputKey::mouse_2d);
        out_mapping.mapInputKey(
            move, InputKey::gamepad_left_2d, [self{safe_ptr(this)}](const TimeSpan, InputValue &output) noexcept {
                output = InputValue(std::get<InputAxis2D>(output), InputAxis1D{})
                             .modulate(float3(self->m_gamepad_sensitivity.x));
            });
    }

    // ------------------------------------------------------------------
    // OrbitCameraController — orbit around a point
    // ------------------------------------------------------------------
    namespace {
        [[nodiscard]] float clampOrbitRadius_(const float radius) noexcept {
            return std::max(radius, epsilon_v<float>);
        }

        [[nodiscard]] float3 safeOrbitRight_(const float3 &forward) noexcept {
            const float3 reference_up = std::abs(dot(forward, math::up)) < 1.0f - epsilon_v<float> ? math::up
                                                                                                   : math::right;
            return safeNormalize<float, 3u>(cross(reference_up, forward), math::right);
        }

        [[nodiscard]] float3 orbitOrigin_(const Quaternion &basis, const float3 &target, const float radius) noexcept {
            return target - quaternionTransform(basis, math::forward) * float3(radius);
        }
    }

    void OrbitCameraController::lookAt(const float3 &eye, const float3 &target, const bool has_teleported) noexcept {
        const float3 forward = safeNormalize<float, 3u>(target - eye, math::forward);
        const float3 right = safeOrbitRight_(forward);
        const float3 corrected_up = safeNormalize<float, 3u>(cross(forward, right), math::up);

        const Quaternion rotation(float3x3{right, corrected_up, forward});
        const float radius = clampOrbitRadius_(distance(target, eye));

        if (has_teleported) {
            m_has_teleported = true;
            m_rotation_analog.reset(rotation);
            m_target_analog.reset(target);
            m_radius_analog.reset(radius);
            m_position_analog.reset(eye);
        } else {
            m_rotation_analog.setRaw(rotation);
            m_target_analog.setRaw(target);
            m_radius_analog.setRaw(radius);
            m_position_analog.setRaw(eye);
        }
    }

    void OrbitCameraController::setOrbitTarget(const float3 &target, const bool has_teleported) noexcept {
        m_has_teleported |= has_teleported;

        const Quaternion basis = normalize(m_rotation_analog.filtered());
        const float radius = clampOrbitRadius_(m_radius_analog.filtered());
        const float3 eye = orbitOrigin_(basis, target, radius);

        if (has_teleported) {
            m_target_analog.reset(target);
            m_position_analog.reset(eye);
        } else {
            m_target_analog.setRaw(target);
            m_position_analog.setRaw(eye);
        }
    }

    void OrbitCameraController::setOrbitRadius(const float radius, const bool has_teleported) noexcept {
        PPR_ASSERT(radius > 0);

        const float clamped_radius = clampOrbitRadius_(radius);
        const Quaternion basis = normalize(m_rotation_analog.filtered());
        const float3 target = m_target_analog.filtered();
        const float3 eye = orbitOrigin_(basis, target, clamped_radius);

        if (has_teleported) {
            m_has_teleported = true;
            m_radius_analog.reset(clamped_radius);
            m_position_analog.reset(eye);
        } else {
            m_radius_analog.setRaw(clamped_radius);
            m_position_analog.setRaw(eye);
        }
    }

    void OrbitCameraController::updateCameraPose_(const TimeSpan dt, CameraModel &model) noexcept {
        if (not m_has_teleported) {
            m_rotation_analog.setRaw(advanceLook_(std::nullopt));

            if (dot(m_delta_position, m_delta_position) > 0.0f) {
                const float3 local_delta = m_delta_position * float3(m_speed_analog.filtered());
                m_radius_analog.addClamp(-local_delta.z, epsilon_v<float>, std::numeric_limits<float>::max());
            }
        }

        m_rotation_analog.update(dt);
        m_target_analog.update(dt);
        m_radius_analog.update(dt);

        const Quaternion basis = normalize(m_rotation_analog.filtered());
        const float3 target = m_target_analog.filtered();
        const float radius = clampOrbitRadius_(m_radius_analog.filtered());
        const float3 origin = orbitOrigin_(basis, target, radius);

        m_position_analog.reset(origin);

        model.m_basis = basis;
        model.m_origin = origin;
    }

    void OrbitCameraController::provideInputActionKeyMappings(InputMapping &out_mapping) const noexcept {
        BasicCameraController::provideInputActionKeyMappings(out_mapping);

        // translation, only forward/backward:

        const auto move_modifier = [this](const float3 &delta) -> InputModifierEvent {
            return [self{safe_ptr(this)}, delta](const TimeSpan, InputValue &output) noexcept {
                output = output.modulate(delta * self->getTranslateSpeed());
            };
        };

        out_mapping.mapInputKey(SharedInputAction(m_translate_action.get()), InputKey::w, move_modifier(math::forward));
        out_mapping.mapInputKey(
            SharedInputAction(m_translate_action.get()), InputKey::s, move_modifier(math::backward));

        out_mapping.mapInputKey(
            SharedInputAction(m_translate_action.get()), InputKey::up_arrow, move_modifier(math::forward));
        out_mapping.mapInputKey(
            SharedInputAction(m_translate_action.get()), InputKey::down_arrow, move_modifier(math::backward));

        out_mapping.mapInputKey(
            SharedInputAction(m_translate_action.get()), InputKey::gamepad_dpad_up, move_modifier(math::forward));
        out_mapping.mapInputKey(
            SharedInputAction(m_translate_action.get()), InputKey::gamepad_dpad_down, move_modifier(math::backward));

        out_mapping.mapInputKey(
            SharedInputAction(m_translate_action.get()), InputKey::mouse_wheel_axis_y,
            [self{safe_ptr(this)}](const TimeSpan, InputValue &output) noexcept {
                // mouse wheel moves forward/backward
                output = InputValue(InputAxis1D{}, std::get<InputAxis1D>(output))
                             . // transforms {x} vector to {0,x}
                         modulate(self->getTranslateSpeed()); // transforms {0,x} vector to {0,0,x}
            });

        // rotation:

        out_mapping.mapInputKey(
            SharedInputAction(m_rotate_action.get()), InputKey::a,
            [self{safe_ptr(this)}](const TimeSpan, InputValue &output) noexcept {
                output = output.modulate(-float2{1.0f, 0.0f} * self->getRotateSpeed());
            });
        out_mapping.mapInputKey(
            SharedInputAction(m_rotate_action.get()), InputKey::d,
            [self{safe_ptr(this)}](const TimeSpan, InputValue &output) noexcept {
                output = output.modulate(float2{1.0f, 0.0f} * self->getRotateSpeed());
            });

        out_mapping.mapInputKey(
            SharedInputAction(m_rotate_action.get()), InputKey::left_arrow,
            [self{safe_ptr(this)}](const TimeSpan, InputValue &output) noexcept {
                output = output.modulate(-float2{1.0f, 0.0f} * self->getRotateSpeed());
            });
        out_mapping.mapInputKey(
            SharedInputAction(m_rotate_action.get()), InputKey::right_arrow,
            [self{safe_ptr(this)}](const TimeSpan, InputValue &output) noexcept {
                output = output.modulate(float2{1.0f, 0.0f} * self->getRotateSpeed());
            });

        out_mapping.mapInputKey(
            SharedInputAction(m_rotate_action.get()), InputKey::gamepad_dpad_left,
            [self{safe_ptr(this)}](const TimeSpan, InputValue &output) noexcept {
                output = output.modulate(-float2{1.0f, 0.0f} * self->getRotateSpeed());
            });
        out_mapping.mapInputKey(
            SharedInputAction(m_rotate_action.get()), InputKey::gamepad_dpad_right,
            [self{safe_ptr(this)}](const TimeSpan, InputValue &output) noexcept {
                output = output.modulate(float2{1.0f, 0.0f} * self->getRotateSpeed());
            });

        out_mapping.mapInputKey(
            SharedInputAction(m_rotate_action.get()), InputKey::gamepad_left_2d,
            [self{safe_ptr(this)}](const TimeSpan, InputValue &output) noexcept {
                output = output.modulate(
                    float2{1.0f, -1.0f} * float2(self->m_gamepad_sensitivity.x) * self->getRotateSpeed());
            });

        out_mapping.mapInputKey(
            SharedInputAction(m_rotate_action.get()), InputKey::mouse_2d,
            [self{safe_ptr(this)}](const TimeSpan, InputValue &output) noexcept {
                output = output.modulate(self->m_mouse_sensitivity * self->getRotateSpeed());
            });

        out_mapping.mapInputKey(
            SharedInputAction(m_translate_action.get()), InputKey::gamepad_right_2d,
            [self{safe_ptr(this)}](const TimeSpan, InputValue &output) noexcept {
                // right stick moves only forward/backward
                output = InputValue(InputAxis1D{}, std::get<InputAxis2D>(output))
                             . // transforms {x,y} vector to {0,x,y}
                         modulate(
                             float3(self->m_gamepad_sensitivity.y) *
                             self->getTranslateSpeed() *
                             float3(0, 0, 1)); // transforms {0,x,y} to {0,0,y}
            });
    }
}
