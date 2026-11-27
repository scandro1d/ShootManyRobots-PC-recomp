// Host input: XInput controllers with button remapping, plus keyboard and mouse acting as
// controller 1. The game only ever sees Xbox 360 controller states (XamInputGetState).
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

struct _XINPUT_STATE;

namespace smr::input
{
    // Controller inputs. The first kButtonCount are buttons/triggers (remappable on the
    // controller); stick directions can only be bound to keys.
    enum Action : int
    {
        kA, kB, kX, kY, kLB, kRB, kLT, kRT, kBack, kStart, kL3, kR3,
        kDpadUp, kDpadDown, kDpadLeft, kDpadRight,
        kButtonCount,
        kLeftUp = kButtonCount, kLeftDown, kLeftLeft, kLeftRight,
        kRightUp, kRightDown, kRightLeft, kRightRight,
        kActionCount
    };

    const char* ActionId(int action);    // settings file key, e.g. "dpad_up"
    const char* ActionLabel(int action); // menu text, e.g. "D-pad up"
    // Physical controller buttons that can be mapped: 0..kButtonCount-1, or kNoSource.
    constexpr uint8_t kNoSource = 0xFF;
    const char* PadSourceName(int src);  // "A", "LT", "DpadUp", ..., "None"
    const char* PadSourceLabel(int src); // menu text, "None" for kNoSource
    int ParsePadSource(std::string_view name); // -1 if unknown

    // Virtual-key names ("Space", "W", "Mouse1"); empty for unknown/none.
    const char* KeyName(uint16_t vk);
    uint16_t ParseKey(std::string_view name); // 0 if unknown
    // F2 / F11 (menu / fullscreen) and modifier aliases cannot be bound.
    bool IsBindableKey(uint16_t vk);

    struct InputSettings
    {
        bool keyboard = true;            // keyboard + mouse act as controller 1
        std::string mouseAim = "center"; // off | center | relative
        float mouseSensitivity = 1.0f;   // 0.1 .. 5
        bool vibration = true;
        bool skipIntro = true;           // Start / Enter skips the intro logos
        std::array<std::array<uint16_t, 2>, kActionCount> keys{}; // up to two keys per input
        // Game input <- physical button (kNoSource = nothing). Stick directions default to
        // nothing (the real sticks always work); e.g. D-pad -> left stick = move with the D-pad.
        std::array<uint8_t, kActionCount> pad{};

        InputSettings(); // defaults
        void ResetKeyboard();
        void ResetController();
    };

    // Takes a copy for the game thread; call after every change.
    void ApplySettings(const InputSettings& s);
    // The game window (keyboard/mouse are only read while it is in the foreground).
    void SetWindow(void* hwnd);

    // What the mouse cursor should look like right now.
    enum class Cursor { kNormal, kVisible, kHidden };
    // Called from the game's input thread when the wanted cursor changes.
    void SetCursorCallback(std::function<void(Cursor)> fn);

    // XamInputGetState: fills *state, returns ERROR_SUCCESS or ERROR_DEVICE_NOT_CONNECTED.
    uint32_t GetState(uint32_t user, _XINPUT_STATE* state);
    bool IsConnected(uint32_t user);
    uint32_t SetVibration(uint32_t user, uint16_t left, uint16_t right);

    // True once per new press of Start on any controller or Enter on the keyboard (game
    // window focused, settings menu closed). Polled by the intro skip each frame.
    bool SkipPressed();
    // Keeps every controller neutral for the game until all buttons are released (so a
    // press that skipped something does not also act on the next screen).
    void HoldUntilReleased();
}
