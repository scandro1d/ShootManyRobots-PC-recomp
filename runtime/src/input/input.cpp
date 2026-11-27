#include "input.h"
#include "../kernel/kernel.h"
#include "../ui/overlay.h"

#include <windows.h>
#include <Xinput.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace smr::input
{
    namespace
    {
        struct ActionInfo
        {
            const char* id;
            const char* label;
            const char* padName; // physical name (buttons only)
            WORD bit;            // XINPUT button bit (0 for triggers/sticks)
        };
        const ActionInfo kActions[kActionCount] = {
            { "a", "A", "A", XINPUT_GAMEPAD_A },
            { "b", "B", "B", XINPUT_GAMEPAD_B },
            { "x", "X", "X", XINPUT_GAMEPAD_X },
            { "y", "Y", "Y", XINPUT_GAMEPAD_Y },
            { "lb", "LB (left bumper)", "LB", XINPUT_GAMEPAD_LEFT_SHOULDER },
            { "rb", "RB (right bumper)", "RB", XINPUT_GAMEPAD_RIGHT_SHOULDER },
            { "lt", "LT (left trigger)", "LT", 0 },
            { "rt", "RT (right trigger)", "RT", 0 },
            { "back", "Back", "Back", XINPUT_GAMEPAD_BACK },
            { "start", "Start", "Start", XINPUT_GAMEPAD_START },
            { "l3", "L3 (left stick click)", "L3", XINPUT_GAMEPAD_LEFT_THUMB },
            { "r3", "R3 (right stick click)", "R3", XINPUT_GAMEPAD_RIGHT_THUMB },
            { "dpad_up", "D-pad up", "DpadUp", XINPUT_GAMEPAD_DPAD_UP },
            { "dpad_down", "D-pad down", "DpadDown", XINPUT_GAMEPAD_DPAD_DOWN },
            { "dpad_left", "D-pad left", "DpadLeft", XINPUT_GAMEPAD_DPAD_LEFT },
            { "dpad_right", "D-pad right", "DpadRight", XINPUT_GAMEPAD_DPAD_RIGHT },
            { "left_stick_up", "Left stick up", nullptr, 0 },
            { "left_stick_down", "Left stick down", nullptr, 0 },
            { "left_stick_left", "Left stick left", nullptr, 0 },
            { "left_stick_right", "Left stick right", nullptr, 0 },
            { "right_stick_up", "Right stick up", nullptr, 0 },
            { "right_stick_down", "Right stick down", nullptr, 0 },
            { "right_stick_left", "Right stick left", nullptr, 0 },
            { "right_stick_right", "Right stick right", nullptr, 0 },
        };

        struct KeyInfo
        {
            uint16_t vk;
            std::string name;
        };
        const std::vector<KeyInfo>& Keys()
        {
            static const std::vector<KeyInfo> keys = [] {
                std::vector<KeyInfo> k = {
                    { VK_LBUTTON, "Mouse1" }, { VK_RBUTTON, "Mouse2" }, { VK_MBUTTON, "Mouse3" },
                    { VK_XBUTTON1, "Mouse4" }, { VK_XBUTTON2, "Mouse5" },
                    { VK_SPACE, "Space" }, { VK_RETURN, "Enter" }, { VK_ESCAPE, "Escape" }, { VK_TAB, "Tab" },
                    { VK_BACK, "Backspace" }, { VK_CAPITAL, "CapsLock" },
                    { VK_LSHIFT, "LShift" }, { VK_RSHIFT, "RShift" }, { VK_LCONTROL, "LCtrl" },
                    { VK_RCONTROL, "RCtrl" }, { VK_LMENU, "LAlt" }, { VK_RMENU, "RAlt" },
                    { VK_UP, "Up" }, { VK_DOWN, "Down" }, { VK_LEFT, "Left" }, { VK_RIGHT, "Right" },
                    { VK_INSERT, "Insert" }, { VK_DELETE, "Delete" }, { VK_HOME, "Home" }, { VK_END, "End" },
                    { VK_PRIOR, "PageUp" }, { VK_NEXT, "PageDown" },
                    { VK_OEM_1, "Semicolon" }, { VK_OEM_PLUS, "Equals" }, { VK_OEM_COMMA, "Comma" },
                    { VK_OEM_MINUS, "Minus" }, { VK_OEM_PERIOD, "Period" }, { VK_OEM_2, "Slash" },
                    { VK_OEM_3, "Grave" }, { VK_OEM_4, "LBracket" }, { VK_OEM_5, "Backslash" },
                    { VK_OEM_6, "RBracket" }, { VK_OEM_7, "Apostrophe" },
                    { VK_MULTIPLY, "NumpadMultiply" }, { VK_ADD, "NumpadAdd" }, { VK_SUBTRACT, "NumpadSubtract" },
                    { VK_DECIMAL, "NumpadDecimal" }, { VK_DIVIDE, "NumpadDivide" },
                };
                for (char c = 'A'; c <= 'Z'; c++)
                    k.push_back({ uint16_t(c), std::string(1, c) });
                for (char c = '0'; c <= '9'; c++)
                    k.push_back({ uint16_t(c), std::string(1, c) });
                for (int i = 0; i <= 9; i++)
                    k.push_back({ uint16_t(VK_NUMPAD0 + i), "Numpad" + std::to_string(i) });
                for (int i = 1; i <= 12; i++)
                    k.push_back({ uint16_t(VK_F1 + i - 1), "F" + std::to_string(i) });
                return k;
            }();
            return keys;
        }

        std::mutex g_lock; // everything below
        InputSettings g_cfg;
        HWND g_hwnd = nullptr;
        std::function<void(Cursor)> g_cursorCallback;
        Cursor g_cursor = Cursor::kNormal;
        bool g_kbmActive = false; // keyboard/mouse used more recently than controller 1
        POINT g_lastCursor{};
        bool g_haveLastCursor = false;
        float g_aimX = 0, g_aimY = 0; // relative mouse aim vector
        bool g_clipped = false;
        bool g_held[4] = {};
        uint32_t g_packet[4] = {};
        XINPUT_GAMEPAD g_last[4] = {};

        bool Down(uint16_t vk) { return vk && (GetAsyncKeyState(vk) & 0x8000); }

        bool AnyDown(const std::array<uint16_t, 2>& k) { return Down(k[0]) || Down(k[1]); }

        // Physical controller -> game inputs according to the remap table.
        XINPUT_GAMEPAD Remap(const XINPUT_GAMEPAD& in, const std::array<uint8_t, kActionCount>& map)
        {
            uint8_t src[kButtonCount];
            for (int i = 0; i < kButtonCount; i++)
                src[i] = i == kLT ? in.bLeftTrigger : i == kRT ? in.bRightTrigger
                                                                : ((in.wButtons & kActions[i].bit) ? 255 : 0);
            XINPUT_GAMEPAD out = in;
            out.wButtons = 0;
            out.bLeftTrigger = out.bRightTrigger = 0;
            auto value = [&](int t) -> uint8_t { return map[t] < kButtonCount ? src[map[t]] : 0; };
            for (int t = 0; t < kButtonCount; t++)
            {
                const uint8_t v = value(t);
                if (t == kLT)
                    out.bLeftTrigger = std::max(out.bLeftTrigger, v);
                else if (t == kRT)
                    out.bRightTrigger = std::max(out.bRightTrigger, v);
                else if (v > XINPUT_GAMEPAD_TRIGGER_THRESHOLD)
                    out.wButtons |= kActions[t].bit;
            }
            // Buttons mapped to stick directions (full deflection, overriding the real stick).
            auto stick = [&](int up, SHORT& x, SHORT& y) {
                auto on = [&](int t) { return value(t) > XINPUT_GAMEPAD_TRIGGER_THRESHOLD; };
                const int dx = int(on(up + 3)) - int(on(up + 2)), dy = int(on(up)) - int(on(up + 1));
                if (!dx && !dy)
                    return;
                const float s = (dx && dy) ? 23170.0f : 32767.0f;
                x = SHORT(dx * s);
                y = SHORT(dy * s);
            };
            stick(kLeftUp, out.sThumbLX, out.sThumbLY);
            stick(kRightUp, out.sThumbRX, out.sThumbRY);
            return out;
        }

        bool ControllerInUse(const XINPUT_GAMEPAD& g)
        {
            const int dz = 9000;
            return g.wButtons || g.bLeftTrigger > 40 || g.bRightTrigger > 40 || std::abs(g.sThumbLX) > dz ||
                   std::abs(g.sThumbLY) > dz || std::abs(g.sThumbRX) > dz || std::abs(g.sThumbRY) > dz;
        }

        // Digital stick from four keys (diagonals have the same length as straight).
        bool KeyStick(int up, SHORT& x, SHORT& y)
        {
            const auto& k = g_cfg.keys;
            const int dx = int(AnyDown(k[up + 3])) - int(AnyDown(k[up + 2]));
            const int dy = int(AnyDown(k[up])) - int(AnyDown(k[up + 1]));
            if (!dx && !dy)
                return false;
            const float s = (dx && dy) ? 23170.0f : 32767.0f;
            x = SHORT(dx * s);
            y = SHORT(dy * s);
            return true;
        }

        void SetCursor(Cursor c)
        {
            if (c == g_cursor)
                return;
            g_cursor = c;
            if (g_cursorCallback)
                g_cursorCallback(c);
        }

        void Unclip()
        {
            if (g_clipped)
            {
                ClipCursor(nullptr);
                g_clipped = false;
            }
        }

        // Keyboard + mouse into controller 1's state. Caller holds g_lock.
        void MergeKeyboardMouse(XINPUT_GAMEPAD& g)
        {
            const bool focused = g_hwnd && GetForegroundWindow() == g_hwnd;
            const bool menu = smr::ui::IsMenuOpen();
            if (!focused || menu)
            {
                Unclip();
                g_haveLastCursor = false;
                SetCursor(Cursor::kNormal);
                return;
            }

            bool keyUsed = false;
            for (int a = 0; a < kButtonCount; a++)
                if (AnyDown(g_cfg.keys[a]))
                {
                    keyUsed = true;
                    if (a == kLT)
                        g.bLeftTrigger = 255;
                    else if (a == kRT)
                        g.bRightTrigger = 255;
                    else
                        g.wButtons |= kActions[a].bit;
                }
            keyUsed |= KeyStick(kLeftUp, g.sThumbLX, g.sThumbLY);
            const bool rightKeys = KeyStick(kRightUp, g.sThumbRX, g.sThumbRY);
            keyUsed |= rightKeys;

            // Mouse
            RECT rc{};
            GetClientRect(g_hwnd, &rc);
            MapWindowPoints(g_hwnd, nullptr, reinterpret_cast<POINT*>(&rc), 2);
            const int w = rc.right - rc.left, h = rc.bottom - rc.top;
            const POINT center{ rc.left + w / 2, rc.top + h / 2 };
            POINT cur{};
            GetCursorPos(&cur);
            const bool moved = g_haveLastCursor && (cur.x != g_lastCursor.x || cur.y != g_lastCursor.y);
            if (!g_haveLastCursor)
                g_aimX = g_aimY = 0;
            g_haveLastCursor = true;
            g_lastCursor = cur;
            if (keyUsed || moved)
                g_kbmActive = true;

            const std::string& aim = g_cfg.mouseAim;
            const bool aiming = g_kbmActive && aim != "off" && w > 0 && h > 0;
            if (aiming && aim == "relative")
            {
                // Mouse movement turns a virtual stick; the cursor is hidden and re-centred.
                const float radius = 60.0f;
                g_aimX += float(cur.x - center.x) * g_cfg.mouseSensitivity;
                g_aimY -= float(cur.y - center.y) * g_cfg.mouseSensitivity;
                const float len = std::sqrt(g_aimX * g_aimX + g_aimY * g_aimY);
                if (len > radius)
                {
                    g_aimX *= radius / len;
                    g_aimY *= radius / len;
                }
                SetCursorPos(center.x, center.y);
                g_lastCursor = center;
                if (!rightKeys && len > radius * 0.25f)
                {
                    g.sThumbRX = SHORT(g_aimX / radius * 32767.0f);
                    g.sThumbRY = SHORT(g_aimY / radius * 32767.0f);
                }
            }
            else if (aiming && aim == "center" && !rightKeys)
            {
                // Aim from the middle of the window toward the cursor.
                const float dx = float(cur.x - center.x), dy = float(center.y - cur.y);
                const float len = std::sqrt(dx * dx + dy * dy);
                const float full = 0.2f * float(std::min(w, h)) / g_cfg.mouseSensitivity;
                if (len > 0.02f * float(std::min(w, h)))
                {
                    const float mag = std::min(1.0f, len / full) * 32767.0f;
                    g.sThumbRX = SHORT(dx / len * mag);
                    g.sThumbRY = SHORT(dy / len * mag);
                }
            }

            // Keep the cursor inside the game while aiming with it (multi-monitor setups).
            if (aiming && (aim == "relative" || !(GetWindowLongW(g_hwnd, GWL_STYLE) & WS_CAPTION)))
            {
                ClipCursor(&rc);
                g_clipped = true;
            }
            else
                Unclip();
            SetCursor(!aiming ? Cursor::kNormal : aim == "relative" ? Cursor::kHidden : Cursor::kVisible);
        }
    }

    InputSettings::InputSettings()
    {
        ResetKeyboard();
        ResetController();
    }

    void InputSettings::ResetKeyboard()
    {
        keys = {};
        auto set = [&](int a, const char* k1, const char* k2 = nullptr) {
            keys[a] = { ParseKey(k1), k2 ? ParseKey(k2) : uint16_t(0) };
        };
        set(kA, "Space", "Enter");
        set(kB, "LShift", "Backspace");
        set(kX, "E");
        set(kY, "Q");
        set(kLB, "F");
        set(kRB, "R");
        set(kLT, "Mouse2");
        set(kRT, "Mouse1");
        set(kBack, "Tab");
        set(kStart, "Escape");
        set(kL3, "LCtrl");
        set(kR3, "Mouse3");
        // The arrow keys move / look like the left stick (the game's D-pad has no key).
        set(kLeftUp, "W", "Up");
        set(kLeftDown, "S", "Down");
        set(kLeftLeft, "A", "Left");
        set(kLeftRight, "D", "Right");
        set(kRightUp, "I");
        set(kRightDown, "K");
        set(kRightLeft, "J");
        set(kRightRight, "L");
    }

    void InputSettings::ResetController()
    {
        for (int i = 0; i < kActionCount; i++)
            pad[i] = i < kButtonCount ? uint8_t(i) : kNoSource;
        // The D-pad moves / looks like the left stick: left / right move, up / down look.
        for (int i = 0; i < 4; i++)
        {
            pad[kDpadUp + i] = kNoSource;
            pad[kLeftUp + i] = uint8_t(kDpadUp + i);
        }
    }

    const char* ActionId(int a) { return a >= 0 && a < kActionCount ? kActions[a].id : ""; }
    const char* ActionLabel(int a) { return a >= 0 && a < kActionCount ? kActions[a].label : ""; }
    const char* PadSourceName(int s) { return s >= 0 && s < kButtonCount ? kActions[s].padName : "None"; }
    const char* PadSourceLabel(int s) { return s >= 0 && s < kButtonCount ? kActions[s].label : "None"; }

    int ParsePadSource(std::string_view name)
    {
        if (name.size() == 4 && _strnicmp(name.data(), "none", 4) == 0)
            return kNoSource;
        for (int i = 0; i < kButtonCount; i++)
            if (_strnicmp(kActions[i].padName, name.data(), name.size()) == 0 &&
                strlen(kActions[i].padName) == name.size())
                return i;
        return -1;
    }

    const char* KeyName(uint16_t vk)
    {
        for (const auto& k : Keys())
            if (k.vk == vk)
                return k.name.c_str();
        return "";
    }

    uint16_t ParseKey(std::string_view name)
    {
        for (const auto& k : Keys())
            if (k.name.size() == name.size() && _strnicmp(k.name.c_str(), name.data(), name.size()) == 0)
                return k.vk;
        return 0;
    }

    bool IsBindableKey(uint16_t vk)
    {
        if (vk == VK_F2 || vk == VK_F11)
            return false;
        return *KeyName(vk) != 0;
    }

    void ApplySettings(const InputSettings& s)
    {
        std::lock_guard l(g_lock);
        g_cfg = s;
        g_cfg.mouseSensitivity = std::clamp(g_cfg.mouseSensitivity, 0.1f, 5.0f);
        g_aimX = g_aimY = 0;
    }

    void SetWindow(void* hwnd)
    {
        std::lock_guard l(g_lock);
        g_hwnd = static_cast<HWND>(hwnd);
    }

    void SetCursorCallback(std::function<void(Cursor)> fn)
    {
        std::lock_guard l(g_lock);
        g_cursorCallback = std::move(fn);
    }

    bool IsConnected(uint32_t user)
    {
        if (user >= 4)
            return false;
        {
            std::lock_guard l(g_lock);
            if (user == 0 && g_cfg.keyboard)
                return true;
        }
        XINPUT_CAPABILITIES caps{};
        return XInputGetCapabilities(user, XINPUT_FLAG_GAMEPAD, &caps) == ERROR_SUCCESS;
    }

    uint32_t GetState(uint32_t user, _XINPUT_STATE* out)
    {
        if (user >= 4)
            return ERROR_DEVICE_NOT_CONNECTED;
        XINPUT_STATE x{};
        const bool pad = XInputGetState(user, &x) == ERROR_SUCCESS;

        std::lock_guard l(g_lock);
        XINPUT_GAMEPAD g{};
        bool connected = pad;
        if (pad)
        {
            g = Remap(x.Gamepad, g_cfg.pad);
            if (user == 0 && ControllerInUse(x.Gamepad))
                g_kbmActive = false;
        }
        if (user == 0 && g_cfg.keyboard)
        {
            connected = true;
            MergeKeyboardMouse(g);
        }
        if (!connected)
            return ERROR_DEVICE_NOT_CONNECTED;

        // The settings menu owns the input while it is open; afterwards each pad stays
        // neutral until everything is released (the closing press must not reach the game).
        if (smr::ui::IsMenuOpen())
            g_held[user] = true;
        else if (g_held[user] && !g.wButtons && g.bLeftTrigger < 30 && g.bRightTrigger < 30)
            g_held[user] = false;
        if (g_held[user])
            g = XINPUT_GAMEPAD{};

        if (memcmp(&g, &g_last[user], sizeof(g)) != 0)
        {
            g_last[user] = g;
            g_packet[user]++;
        }
        out->dwPacketNumber = g_packet[user];
        out->Gamepad = g;
        return ERROR_SUCCESS;
    }

    bool SkipPressed()
    {
        static bool wasDown = true; // a press already held at startup does not count
        bool down = false;
        if (!smr::ui::IsMenuOpen())
        {
            for (DWORD u = 0; u < 4 && !down; u++)
            {
                XINPUT_STATE x{};
                down = XInputGetState(u, &x) == ERROR_SUCCESS && (x.Gamepad.wButtons & XINPUT_GAMEPAD_START);
            }
            if (!down && g_hwnd && GetForegroundWindow() == g_hwnd)
            {
                std::lock_guard l(g_lock);
                down = Down(VK_RETURN) || (g_cfg.keyboard && AnyDown(g_cfg.keys[kStart]));
            }
        }
        const bool pressed = down && !wasDown;
        wasDown = down;
        return pressed;
    }

    void HoldUntilReleased()
    {
        std::lock_guard l(g_lock);
        for (bool& h : g_held)
            h = true;
    }

    uint32_t SetVibration(uint32_t user, uint16_t left, uint16_t right)
    {
        if (user >= 4)
            return ERROR_DEVICE_NOT_CONNECTED;
        bool vibration;
        {
            std::lock_guard l(g_lock);
            vibration = g_cfg.vibration;
        }
        XINPUT_VIBRATION v{ vibration ? left : uint16_t(0), vibration ? right : uint16_t(0) };
        const DWORD r = XInputSetState(user, &v);
        if (r != ERROR_SUCCESS && user == 0 && IsConnected(0))
            return ERROR_SUCCESS; // keyboard player: nothing to rumble
        return r;
    }
}
