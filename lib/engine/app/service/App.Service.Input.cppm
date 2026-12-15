module;

export module engine.app:service.input;

import engine.core;
import engine.math;
import std;

export namespace pP {
    enum class EGamepadButton : u8;
    enum class EMouseButton : u8;
    enum class EKeyboardKey : u8;

    // ------------------------------------------------------------------
    // input service interface
    // ------------------------------------------------------------------

    struct InputAction;
    struct InputActionEvent;
    struct InputActionKeyMapping;
    struct InputKey;

    class IInputDevice;
    using InputDeviceID = Numeric<u64, IInputDevice>;
    using SharedInputDevice = safe_ptr<const IInputDevice>;

    class InputContext;
    class Window;
    using SharedInputContext = safe_ptr<const InputContext>;

    class InputListener;
    using SharedInputListener = safe_ptr<const InputListener>;

    class InputMapping;
    using SharedInputMapping = safe_ptr<const InputMapping>;

    class KeyboardDevice;
    class GamepadDevice;
    class MouseDevice;

    using GamepadControllerID = Numeric<int, IInputDevice>;

    // Context priorities; detector(1) != mapping-camera(1).
    // Detector is the deterministic pre-player tier for the background-drag
    // actuator: ui(0) < detector(1) < player(2). Plans in :input.routing
    // carry both priorities explicitly.
    enum class EInputListenerPriority : int {
        ui = 0,
        detector = 1,
        player = 2,
    };

    enum class EInputMappingPriority : int {
        camera = 1,
    };

    // ------------------------------------------------------------------
    // display exercise input
    // ------------------------------------------------------------------

    struct ExercisePointerMove {
        float2 m_client{zero_v};
    };

    /// Exercise-only button identity. The service interface stays independent
    /// of the full input enum; the platform maps this onto the native button.
    enum class EExerciseMouseButton : u8 {
        left,
        right,
    };

    struct ExerciseMouseButton {
        // Keep the original aggregate's primary-button shorthand.
        bool m_pressed{};
        EExerciseMouseButton m_button{EExerciseMouseButton::left};
    };

    using ExercisePrimaryButton = ExerciseMouseButton;

    struct ExerciseKey {
        EKeyboardKey m_key{};
        bool m_pressed{};
    };

    struct ExerciseCharacter {
        hal::native::char_t m_codepoint{};
    };

    using ExerciseWindowInput = std::variant<ExercisePointerMove, ExerciseMouseButton, ExerciseKey, ExerciseCharacter>;

    class IInputService : public virtual IService {
    public:
        [[nodiscard]] virtual const KeyboardDevice &getKeyboard() const noexcept = 0;

        [[nodiscard]] virtual const MouseDevice &getMouse() const noexcept = 0;

        [[nodiscard]] virtual const GamepadDevice &getGamepad(int controller_index) const noexcept = 0;

        [[nodiscard]] virtual SharedInputDevice getInputDeviceByID(const InputDeviceID &device_id) const noexcept = 0;

        [[nodiscard]] virtual std::error_code enumerateInputDevices(
            Collector<SharedInputDevice> each_device) const noexcept = 0;

        [[nodiscard]] virtual std::error_code enumerateInputKeysSupported(Collector<InputKey> supports_key) const = 0;

        [[nodiscard]] virtual InputContext &getGlobalInputContext() noexcept = 0;

        [[nodiscard]] virtual bool hasInputContext(const InputContext &context) const noexcept = 0;

        virtual void addInputContext(SharedInputContext context) = 0;

        virtual bool removeInputContext(const InputContext &context) = 0;

        virtual void assignInputContextToDevice(InputDeviceID device_id, SharedInputContext context) = 0;

        virtual void clearInputContextDeviceAssignments() = 0;

        [[nodiscard]] virtual std::error_code enumerateInputContexts(Collector<InputContext> each_context) const = 0;

        [[nodiscard]] virtual std::error_code enumerateInputContextDeviceAssignments(
            Collector<IInputDevice, InputContext> each_assignment) const = 0;

        [[nodiscard]] virtual std::error_code pollInputDevices(TimeSpan dt) = 0;

        virtual void resetInputDevices() noexcept = 0;

        /// After pumping and dispatch stop, release queued input and control
        /// observations without callbacks, before their contexts or windows die.
        virtual void discardPendingInput() noexcept = 0;

        virtual void postKeyboardCharacterInput(const InputContext &context, hal::native::char_t codepoint) = 0;

        virtual void postKeyboardKeyPressed(const InputContext &context, EKeyboardKey key, bool pressed) = 0;

        virtual void postMouseButtonPressed(const InputContext &context, EMouseButton button, bool pressed) = 0;

        virtual void postMouseCursorPosition(const InputContext &context, const float2 &absolute_pos) = 0;

        virtual void postMouseScrollWheel(const InputContext &context, const float2 &delta) = 0;

        /// Display exercise only: main-thread enqueue for the next ordinary
        /// window input dispatch. The caller supplies the target window's
        /// registered context. Events use the native order and routing.
        [[nodiscard]] virtual std::error_code queueExerciseWindowInput(
            const Window &, const InputContext &, std::span<const ExerciseWindowInput>) {
            return std::make_error_code(std::errc::operation_not_supported);
        }

        using DeviceCallback = BroadcastCallback<std::error_code(const IInputDevice &device)>;

        [[nodiscard]] virtual DeviceCallback::Handle whenDeviceConnected(DeviceCallback::Event on_connected) = 0;

        [[nodiscard]] virtual DeviceCallback::Handle whenDeviceDisconnected(DeviceCallback::Event on_disconnected) = 0;
    };

    extern template class BroadcastCallback<std::error_code(const IInputDevice &)>;
    extern template class BroadcastCallback<std::error_code(const InputActionEvent &, const InputKey &)>;
    extern template class BroadcastCallback<std::error_code(const InputKey &)>;
}
