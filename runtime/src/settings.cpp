#include "settings.h"
#include "kernel/kernel.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <mutex>

#include "third_party/tomlplusplus/include/toml++/toml.hpp"

namespace smr
{
    Settings g_settings;

    namespace
    {
        std::string g_path;
        std::mutex g_saveLock;

        template <class T> T Clamp(T v, T lo, T hi) { return std::min(hi, std::max(lo, v)); }

        const char* Bool(bool b) { return b ? "true" : "false"; }

        std::string Render(const Settings& s)
        {
            char buf[6144];
            snprintf(buf, sizeof(buf), R"(# Shoot Many Robots (recomp) settings.
# Most of these can also be changed in game: press F2, or L3 + R3 on a controller.
# Delete this file to restore the defaults.

[display]
# Start in fullscreen. F11 or Alt+Enter switches between fullscreen and a window.
fullscreen = %s

# Fullscreen type:
#   "exclusive"  = DXGI exclusive fullscreen (the game owns the display)
#   "borderless" = a borderless window covering the screen (fast Alt+Tab)
fullscreen_mode = "%s"

# Wait for the display's refresh when presenting (no screen tearing).
vsync = %s

# Frame rate: 60, or 30 (the original Xbox 360 frame rate).
frame_rate = %u

# Window size when not in fullscreen.
window_width = %u
window_height = %u

# Internal rendering resolution, as a multiple of the original 1280x720:
#   0 = auto (matches the picture size on your monitor)
#   1 = 1280x720 (original)   2 = 2560x1440   3 = 3840x2160 (4K)
# Rendering above the display resolution also works as supersampling anti-aliasing.
# Takes effect after restarting the game.
render_scale = %u

# Post-process anti-aliasing: "none", "fxaa", "fxaa_extreme" or "smaa".
antialiasing = "%s"

# How the image is fitted to the window/screen:
#   "bilinear" = plain stretching
#   "cas"      = AMD FidelityFX CAS sharpening
#   "fsr"      = AMD FidelityFX Super Resolution 1.0 upscaling
scaling = "%s"

# Sharpness tweak for the scaling filter, 0.0 to 1.0.
#   fsr: sharpness reduction (0 = sharpest, default 0.2)
#   cas: additional sharpening (0 = none)
sharpness = %.2f

# Anisotropic texture filtering: 0 (game default), 1, 2, 4, 8 or 16.
# Takes effect after restarting the game.
anisotropic_filtering = %d

# Keep the 16:9 picture with black bars on other aspect ratios (false = stretch).
letterbox = %s

# Show the frame rate in the top-left corner.
show_fps = %s
)",
                     Bool(s.fullscreen), s.fullscreenMode.c_str(), Bool(s.vsync), s.frameRate, s.windowWidth, s.windowHeight,
                     s.renderScale, s.antialiasing.c_str(), s.scaling.c_str(), s.sharpness, s.anisotropicFiltering,
                     Bool(s.letterbox), Bool(s.showFps));
            std::string out = buf;
            snprintf(buf, sizeof(buf), R"(
[input]
# The keyboard and mouse act as controller 1 (together with a real controller 1, if any).
keyboard = %s

# Aiming (right stick) with the mouse:
#   "center"   = aim from the middle of the screen toward the cursor
#   "relative" = moving the mouse turns the aim (cursor hidden and kept inside the game)
#   "off"      = no mouse aiming
mouse_aim = "%s"

# Mouse aim sensitivity, 0.1 to 5.0.
mouse_sensitivity = %.2f

# Controller vibration.
vibration = %s

# Start (controller) or Enter / Escape (keyboard) skips the intro logos.
skip_intro = %s

[keyboard]
# Keys for each controller input, up to two each ([] = none). The settings menu (F2) has a
# key-capture editor. Key names: A-Z, 0-9, F1-F12 (not F2 / F11), Numpad0-Numpad9, Space,
# Enter, Escape, Tab, Backspace, CapsLock, LShift, RShift, LCtrl, RCtrl, LAlt, RAlt,
# Up, Down, Left, Right, Insert, Delete, Home, End, PageUp, PageDown, Semicolon, Equals,
# Comma, Minus, Period, Slash, Grave, LBracket, Backslash, RBracket, Apostrophe,
# Mouse1 (left), Mouse2 (right), Mouse3 (middle), Mouse4, Mouse5.
)",
                     Bool(s.input.keyboard), s.input.mouseAim.c_str(), s.input.mouseSensitivity,
                     Bool(s.input.vibration), Bool(s.input.skipIntro));
            out += buf;
            for (int a = 0; a < input::kActionCount; a++)
            {
                out += input::ActionId(a);
                out += " = [";
                bool first = true;
                for (uint16_t k : s.input.keys[a])
                    if (k)
                    {
                        out += first ? "\"" : ", \"";
                        out += input::KeyName(k);
                        out += "\"";
                        first = false;
                    }
                out += "]\n";
            }
            out += R"(
[controller]
# Controller remapping: which physical button triggers each game input.
# Values: A, B, X, Y, LB, RB, LT, RT, Back, Start, L3, R3, DpadUp, DpadDown, DpadLeft, DpadRight, None.
# The stick entries add buttons on top of the real sticks. By default the D-pad works like
# the left stick (left_stick_left = "DpadLeft": move left, left_stick_up = "DpadUp": look up);
# for the game's own D-pad instead, set e.g. dpad_up = "DpadUp" and left_stick_up = "None".
)";
            for (int a = 0; a < input::kActionCount; a++)
            {
                out += input::ActionId(a);
                out += " = \"";
                out += input::PadSourceName(s.input.pad[a]);
                out += "\"\n";
            }
            return out;
        }

        // Keeps string options inside their allowed values.
        std::string OneOf(const std::string& v, std::initializer_list<const char*> allowed, const char* fallback)
        {
            for (const char* a : allowed)
                if (v == a)
                    return v;
            return fallback;
        }
    }

    void LoadSettings(const std::string& defaultPath)
    {
        const char* overridePath = getenv("SMR_SETTINGS");
        g_path = overridePath ? overridePath : defaultPath;
        const std::filesystem::path p = std::filesystem::u8path(g_path);
        if (!std::filesystem::exists(p))
        {
            SaveSettings();
            Log("[settings] wrote default settings to %s", g_path.c_str());
        }

        toml::table t;
        try
        {
            t = toml::parse_file(p.wstring());
        }
        catch (const toml::parse_error& e)
        {
            Log("[settings] %s: %s (line %u) - using defaults", g_path.c_str(), std::string(e.description()).c_str(),
                unsigned(e.source().begin.line));
            return;
        }

        Settings& s = g_settings;
        const Settings def;
        const auto d = t["display"];
        // Files from before fullscreen_mode existed were written with fullscreen = false as the
        // default; those take the new default (exclusive fullscreen) and get rewritten below.
        const bool oldFile = !d["fullscreen_mode"];
        if (!oldFile)
            s.fullscreen = d["fullscreen"].value_or(s.fullscreen);
        s.fullscreenMode = OneOf(d["fullscreen_mode"].value_or(s.fullscreenMode), { "exclusive", "borderless" },
                                 def.fullscreenMode.c_str());
        s.vsync = d["vsync"].value_or(s.vsync);
        s.frameRate = d["frame_rate"].value_or(s.frameRate) <= 30 ? 30u : 60u;
        s.windowWidth = Clamp<uint32_t>(d["window_width"].value_or(s.windowWidth), 320, 16384);
        s.windowHeight = Clamp<uint32_t>(d["window_height"].value_or(s.windowHeight), 180, 16384);
        s.renderScale = Clamp<uint32_t>(d["render_scale"].value_or(s.renderScale), 0, 3);
        s.antialiasing = OneOf(d["antialiasing"].value_or(s.antialiasing), { "none", "fxaa", "fxaa_extreme", "smaa" },
                               def.antialiasing.c_str());
        s.scaling = OneOf(d["scaling"].value_or(s.scaling), { "bilinear", "cas", "fsr" }, def.scaling.c_str());
        s.sharpness = Clamp(float(d["sharpness"].value_or(double(s.sharpness))), 0.0f, 1.0f);
        s.anisotropicFiltering = Clamp<int32_t>(d["anisotropic_filtering"].value_or(s.anisotropicFiltering), 0, 16);
        s.letterbox = d["letterbox"].value_or(s.letterbox);
        s.showFps = d["show_fps"].value_or(s.showFps);

        // [input] / [keyboard] / [controller]
        {
            auto& in = s.input;
            const auto i = t["input"];
            in.keyboard = i["keyboard"].value_or(in.keyboard);
            in.mouseAim = OneOf(i["mouse_aim"].value_or(in.mouseAim), { "off", "center", "relative" },
                                def.input.mouseAim.c_str());
            in.mouseSensitivity = Clamp(float(i["mouse_sensitivity"].value_or(double(in.mouseSensitivity))), 0.1f, 5.0f);
            in.vibration = i["vibration"].value_or(in.vibration);
            in.skipIntro = i["skip_intro"].value_or(in.skipIntro);
            if (const toml::table* kb = t["keyboard"].as_table())
                for (int a = 0; a < input::kActionCount; a++)
                {
                    const toml::node* n = kb->get(input::ActionId(a));
                    if (!n)
                        continue; // keep the default
                    std::array<uint16_t, 2> keys{};
                    size_t count = 0;
                    auto add = [&](const toml::node& v) {
                        const auto name = v.value<std::string>();
                        const uint16_t vk = name ? input::ParseKey(*name) : 0;
                        if (vk && input::IsBindableKey(vk) && count < 2)
                            keys[count++] = vk;
                        else if (name && !name->empty())
                            Log("[settings] [keyboard] %s: unknown or reserved key \"%s\"", input::ActionId(a),
                                name->c_str());
                    };
                    if (const toml::array* arr = n->as_array())
                        for (const toml::node& v : *arr)
                            add(v);
                    else
                        add(*n);
                    in.keys[a] = keys;
                }
            if (const toml::table* pad = t["controller"].as_table())
                for (int a = 0; a < input::kActionCount; a++)
                    if (auto v = (*pad)[input::ActionId(a)].value<std::string>())
                    {
                        const int src = input::ParsePadSource(*v);
                        if (src >= 0)
                            in.pad[a] = uint8_t(src);
                        else
                            Log("[settings] [controller] %s: unknown button \"%s\"", input::ActionId(a), v->c_str());
                    }
        }

        if (oldFile || !t["keyboard"] || !d["frame_rate"] || !t["input"]["skip_intro"])
        {
            SaveSettings();
            Log("[settings] upgraded %s (new options added)", g_path.c_str());
        }

        Log("[settings] fullscreen=%d (%s) vsync=%d fps=%u window=%ux%u render_scale=%u (effective %u) aa=%s scaling=%s "
            "sharpness=%.2f af=%d",
            s.fullscreen, s.fullscreenMode.c_str(), s.vsync, s.frameRate, s.windowWidth, s.windowHeight, s.renderScale,
            EffectiveRenderScale(), s.antialiasing.c_str(), s.scaling.c_str(), s.sharpness, s.anisotropicFiltering);
    }

    void SaveSettings()
    {
        std::lock_guard l(g_saveLock);
        if (g_path.empty())
            return;
        const std::filesystem::path p = std::filesystem::u8path(g_path);
        const std::filesystem::path tmp = p.wstring() + L".tmp";
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            f << Render(g_settings);
            if (!f)
            {
                Log("[settings] could not write %s", g_path.c_str());
                return;
            }
        }
        std::error_code ec;
        std::filesystem::rename(tmp, p, ec);
        if (ec)
            Log("[settings] could not replace %s: %s", g_path.c_str(), ec.message().c_str());
    }

    uint32_t EffectiveRenderScale()
    {
        if (g_settings.renderScale)
            return g_settings.renderScale;
        // Auto: the smallest integer scale of 1280x720 that covers the 16:9 picture as shown
        // on the primary monitor (e.g. 2560x1440 on a 3440x1440 ultrawide -> 2x).
        MONITORINFO mi{ sizeof(mi) };
        GetMonitorInfoW(MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), &mi);
        const uint32_t w = uint32_t(mi.rcMonitor.right - mi.rcMonitor.left);
        const uint32_t h = uint32_t(mi.rcMonitor.bottom - mi.rcMonitor.top);
        const uint32_t pictureHeight = std::min(h, w * 9 / 16);
        return Clamp<uint32_t>((pictureHeight + 719) / 720, 1, 3);
    }
}
