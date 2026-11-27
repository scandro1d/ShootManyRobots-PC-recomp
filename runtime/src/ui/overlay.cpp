#include "overlay.h"
#include "../gpu/xenia_bridge.h"
#include "../kernel/kernel.h"
#include "../kernel/threads.h"
#include "../settings.h"
#include "../input/input.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

#include "third_party/imgui/imgui.h"
#include "xenia/base/cvar.h"
#include "xenia/hid/input_system.h"
#include "xenia/ui/d3d12/d3d12_presenter.h"
#include "xenia/ui/imgui_dialog.h"
#include "xenia/ui/imgui_drawer.h"
#include "xenia/ui/immediate_drawer.h"
#include "xenia/ui/virtual_key.h"
#include "xenia/ui/window.h"
#include "xenia/ui/window_win.h"
#include "xenia/ui/window_listener.h"
#include "xenia/ui/windowed_app_context.h"

// After Xenia's headers: Xinput.h macros clash with xenia/hid/input.h enumerators.
#include <windows.h>
#include <Xinput.h>

DECLARE_bool(present_letterbox);
DECLARE_bool(fps_overlay);

namespace smr::patches
{
    void SetMaxFrameRate(uint32_t fps);
}

namespace smr::ui
{
    namespace
    {
        // Input listeners run from the highest z-order down: hotkeys before the overlay.
        constexpr size_t kZOrderImGui = 1;
        constexpr size_t kZOrderHotkeys = 2;

        xe::ui::WindowedAppContext* g_app = nullptr;
        xe::ui::Window* g_window = nullptr;
        std::unique_ptr<xe::ui::ImGuiDrawer> g_imgui;
        std::unique_ptr<xe::ui::ImmediateDrawer> g_immediateDrawer;
        xe::hid::InputSystem g_overlayInput; // XInput, for menu navigation
        std::atomic<bool> g_menuOpen{ false };
        class SettingsMenu;
        SettingsMenu* g_menu = nullptr;
        std::atomic<input::Cursor> g_wantedCursor{ input::Cursor::kNormal };

        // Cursor: visible in the menu and in a window; while aiming with the mouse as the
        // input module asks; otherwise hidden after a moment of inactivity in fullscreen.
        void UpdateCursor()
        {
            if (!g_window)
                return;
            using V = xe::ui::Window::CursorVisibility;
            const input::Cursor c = g_menuOpen ? input::Cursor::kVisible : g_wantedCursor.load();
            g_window->SetCursorVisibility(c == input::Cursor::kHidden    ? V::kHidden
                                          : c == input::Cursor::kVisible ? V::kVisible
                                          : g_settings.fullscreen        ? V::kAutoHidden
                                                                         : V::kVisible);
        }

        // Values in effect since startup (these options need a restart).
        uint32_t g_startupRenderScale = 0;
        int32_t g_startupAnisotropic = 0;

        xe::ui::d3d12::D3D12Presenter* Presenter()
        {
            return static_cast<xe::ui::d3d12::D3D12Presenter*>(gpu::GetPresenter());
        }

        void ApplyImmediateOptions()
        {
            patches::SetMaxFrameRate(g_settings.frameRate);
            cvars::present_letterbox = g_settings.letterbox;
            cvars::fps_overlay = g_settings.showFps;
            if (auto* p = Presenter())
                p->SetVsync(g_settings.vsync);
            gpu::ApplyDisplaySettings();
        }

        // ------------------------------------------------------------ settings menu
        template <size_t N>
        bool Combo(const char* label, int& index, const char* const (&items)[N])
        {
            return ImGui::Combo(label, &index, items, int(N));
        }

        class SettingsMenu final : public xe::ui::ImGuiDialog
        {
        public:
            explicit SettingsMenu(xe::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer) {}

            void RequestClose() { Close(); }

        protected:
            void OnClose() override
            {
                SaveSettings();
                g_menu = nullptr;
                g_menuOpen = false;
                UpdateCursor();
                Log("[ui] settings menu closed");
            }

            void OnDraw(ImGuiIO& io) override
            {
                Settings& s = g_settings;
                bool changed = false, fullscreenChanged = false;

                // Readable at any resolution: scale text with the window height (720p = 1x).
                ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase *
                                             std::clamp(io.DisplaySize.y / 720.0f, 1.0f, 3.0f));
                struct PopFontAtEnd { ~PopFontAtEnd() { ImGui::PopFont(); } } popFont;

                ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always,
                                        ImVec2(0.5f, 0.5f));
                if (first_)
                {
                    ImGui::SetNextWindowFocus();
                    first_ = false;
                }
                ImGui::SetNextWindowBgAlpha(0.92f);
                bool open = true;
                if (!ImGui::Begin("Settings###smr_settings", &open,
                                  ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse |
                                      ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings))
                {
                    ImGui::End();
                    return;
                }

                ImGui::TextDisabled("Changes apply immediately and are saved when the menu closes.");
                if (!ImGui::BeginTabBar("##tabs"))
                {
                    ImGui::End();
                    return;
                }
                if (!ImGui::BeginTabItem("Display"))
                {
                    DrawInputTabs();
                    ImGui::EndTabBar();
                    DrawFooter(open);
                    return;
                }
                ImGui::PushItemWidth(ImGui::GetFontSize() * 16);

                // Display mode
                static const char* const kModes[] = { "Windowed", "Borderless fullscreen", "Exclusive fullscreen" };
                int mode = !s.fullscreen ? 0 : s.fullscreenMode == "borderless" ? 1 : 2;
                if (Combo("Display mode", mode, kModes))
                {
                    s.fullscreen = mode != 0;
                    if (mode != 0)
                        s.fullscreenMode = mode == 1 ? "borderless" : "exclusive";
                    fullscreenChanged = changed = true;
                }
                changed |= ImGui::Checkbox("VSync", &s.vsync);
                static const char* const kFps[] = { "30 (original)", "60" };
                int fps = s.frameRate >= 60 ? 1 : 0;
                if (Combo("Frame rate", fps, kFps))
                {
                    s.frameRate = fps ? 60 : 30;
                    changed = true;
                }
                changed |= ImGui::Checkbox("Skip intro logos with Start / Enter", &s.input.skipIntro);

                // Render resolution (restart)
                static const char* const kScales[] = { "Auto (match monitor)", "1280x720 (original)", "2560x1440",
                                                       "3840x2160 (4K)" };
                int scale = int(s.renderScale);
                if (Combo("Render resolution", scale, kScales))
                {
                    s.renderScale = uint32_t(scale);
                    changed = true;
                }
                if (s.renderScale != g_startupRenderScale)
                    ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "  Restart the game to change the resolution.");

                static const char* const kAa[] = { "Off", "FXAA", "FXAA (extreme quality)", "SMAA" };
                int aa = s.antialiasing == "fxaa" ? 1 : s.antialiasing == "fxaa_extreme" ? 2 : s.antialiasing == "smaa" ? 3 : 0;
                if (Combo("Anti-aliasing", aa, kAa))
                {
                    s.antialiasing = aa == 1 ? "fxaa" : aa == 2 ? "fxaa_extreme" : aa == 3 ? "smaa" : "none";
                    changed = true;
                }

                static const char* const kScaling[] = { "Bilinear", "AMD FidelityFX CAS", "AMD FidelityFX FSR 1.0" };
                int scaling = s.scaling == "cas" ? 1 : s.scaling == "fsr" ? 2 : 0;
                if (Combo("Scaling filter", scaling, kScaling))
                {
                    s.scaling = scaling == 1 ? "cas" : scaling == 2 ? "fsr" : "bilinear";
                    changed = true;
                }
                ImGui::BeginDisabled(s.scaling == "bilinear");
                changed |= ImGui::SliderFloat(s.scaling == "fsr" ? "Sharpness reduction" : "Extra sharpness",
                                              &s.sharpness, 0.0f, 1.0f, "%.2f");
                ImGui::EndDisabled();

                static const char* const kAf[] = { "Game default", "1x", "2x", "4x", "8x", "16x" };
                static const int kAfValues[] = { 0, 1, 2, 4, 8, 16 };
                int af = 0;
                for (int i = 0; i < 6; i++)
                    if (s.anisotropicFiltering >= kAfValues[i])
                        af = i;
                if (Combo("Anisotropic filtering", af, kAf))
                {
                    s.anisotropicFiltering = kAfValues[af];
                    changed = true;
                }
                if (s.anisotropicFiltering != g_startupAnisotropic)
                    ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "  Restart the game to change texture filtering.");

                changed |= ImGui::Checkbox("Keep 16:9 (letterbox)", &s.letterbox);
                changed |= ImGui::Checkbox("Show frame rate", &s.showFps);
                ImGui::PopItemWidth();

                if (ImGui::Button("Restore display defaults"))
                {
                    const Settings def;
                    fullscreenChanged = s.fullscreen != def.fullscreen || s.fullscreenMode != def.fullscreenMode;
                    const uint32_t w = s.windowWidth, h = s.windowHeight;
                    const input::InputSettings in = s.input;
                    s = def;
                    s.windowWidth = w;
                    s.windowHeight = h;
                    s.input = in;
                    changed = true;
                }
                ImGui::EndTabItem();
                DrawInputTabs();
                ImGui::EndTabBar();

                // Window changes must not happen while UI drawers run - defer them.
                if (changed)
                    g_app->CallInUIThreadDeferred([fullscreenChanged] {
                        ApplyImmediateOptions();
                        if (fullscreenChanged)
                            ApplyFullscreen();
                    });
                DrawFooter(open);
            }

        private:
            using Clock = std::chrono::steady_clock;

            // Close button + closing with B / Escape (not while a key is being captured).
            void DrawFooter(bool open)
            {
                ImGui::Separator();
                const bool closeClicked = ImGui::Button("Close");
                ImGui::SameLine();
                ImGui::TextDisabled("F2 / L3+R3 / B");
                ImGui::SameLine();
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x -
                                     ImGui::CalcTextSize("Quit game").x - ImGui::GetStyle().FramePadding.x * 2);
                if (ImGui::Button("Quit game"))
                    ImGui::OpenPopup("Quit game?");
                // Checked before the popup runs, so B / Escape closing the popup doesn't also close the menu.
                const bool popupOpen = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
                DrawQuitPopup();
                ImGui::End();
                const bool capturing = capture_.action >= 0 || Clock::now() - captureEnded_ < std::chrono::milliseconds(300);
                if (!open || closeClicked ||
                    (!popupOpen && !capturing &&
                     (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))))
                    Close();
            }

            // Confirmation before quitting (the game only saves at its own save points).
            void DrawQuitPopup()
            {
                ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
                if (!ImGui::BeginPopupModal("Quit game?", nullptr,
                                            ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove))
                    return;
                ImGui::TextUnformatted("Quit Shoot Many Robots?");
                ImGui::TextDisabled("Progress since the game last saved will be lost.");
                ImGui::Spacing();
                if (ImGui::Button("Quit", ImVec2(120, 0)))
                {
                    SaveSettings();
                    Log("[ui] quit from the settings menu");
                    smr::ExitProcess(0);
                }
                ImGui::SameLine();
                if (ImGui::IsWindowAppearing())
                    ImGui::SetKeyboardFocusHere(); // default to Cancel
                if (ImGui::Button("Cancel", ImVec2(120, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                    ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))
                    ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }

            void InputChanged() { input::ApplySettings(g_settings.input); }

            void DrawInputTabs()
            {
                if (ImGui::BeginTabItem("Keyboard & mouse"))
                {
                    DrawKeyboardTab();
                    ImGui::EndTabItem();
                }
                else
                    capture_.action = -1;
                if (ImGui::BeginTabItem("Controller"))
                {
                    DrawControllerTab();
                    ImGui::EndTabItem();
                }
            }

            void DrawKeyboardTab()
            {
                auto& in = g_settings.input;
                bool changed = ImGui::Checkbox("Use keyboard and mouse (as controller 1)", &in.keyboard);
                ImGui::BeginDisabled(!in.keyboard);
                ImGui::PushItemWidth(ImGui::GetFontSize() * 17);
                static const char* const kAim[] = { "Off", "Toward the cursor (from screen centre)",
                                                    "Mouse movement (cursor hidden)" };
                int aim = in.mouseAim == "center" ? 1 : in.mouseAim == "relative" ? 2 : 0;
                if (Combo("Mouse aiming", aim, kAim))
                {
                    in.mouseAim = aim == 1 ? "center" : aim == 2 ? "relative" : "off";
                    changed = true;
                }
                ImGui::BeginDisabled(aim == 0);
                changed |= ImGui::SliderFloat("Mouse sensitivity", &in.mouseSensitivity, 0.1f, 5.0f, "%.2f");
                ImGui::EndDisabled();
                ImGui::PopItemWidth();

                const uint16_t arrows[4] = { VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT };
                bool arrowsMove = in.keys[input::kLeftUp][1] == VK_UP;
                if (ImGui::Checkbox("Arrow keys move the character (like the left stick)", &arrowsMove))
                {
                    for (int i = 0; i < 4; i++)
                    {
                        for (auto& k : in.keys)
                            for (auto& slot : k)
                                if (slot == arrows[i])
                                    slot = 0;
                        in.keys[(arrowsMove ? input::kLeftUp : input::kDpadUp) + i][arrowsMove ? 1 : 0] = arrows[i];
                    }
                    changed = true;
                }
                ImGui::TextDisabled("Click a key slot, then press a key or mouse button. Right-click clears it.");
                const float rowH = ImGui::GetFrameHeightWithSpacing();
                const float h = std::min(rowH * (input::kActionCount + 1.5f), ImGui::GetIO().DisplaySize.y * 0.5f);
                if (ImGui::BeginTable("##keys", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                                      ImVec2(ImGui::GetFontSize() * 28.5f, h)))
                {
                    ImGui::TableSetupScrollFreeze(0, 1);
                    const float f = ImGui::GetFontSize();
                    ImGui::TableSetupColumn("Controller input", ImGuiTableColumnFlags_WidthFixed, f * 11);
                    ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthFixed, f * 8);
                    ImGui::TableSetupColumn("Alternative", ImGuiTableColumnFlags_WidthFixed, f * 8);
                    ImGui::TableHeadersRow();
                    for (int a = 0; a < input::kActionCount; a++)
                    {
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        ImGui::AlignTextToFramePadding();
                        ImGui::TextUnformatted(input::ActionLabel(a));
                        for (int slot = 0; slot < 2; slot++)
                        {
                            ImGui::TableNextColumn();
                            const bool waiting = capture_.action == a && capture_.slot == slot;
                            const uint16_t vk = in.keys[a][slot];
                            char label[64];
                            snprintf(label, sizeof(label), "%s##k%d_%d",
                                     waiting ? "Press a key..." : vk ? input::KeyName(vk) : "-", a, slot);
                            if (ImGui::Button(label, ImVec2(-FLT_MIN, 0)) && !waiting && capture_.action < 0 &&
                                Clock::now() - captureEnded_ > std::chrono::milliseconds(300))
                                StartCapture(a, slot);
                            if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
                            {
                                in.keys[a][slot] = 0;
                                capture_.action = -1;
                                changed = true;
                            }
                        }
                    }
                    ImGui::EndTable();
                }
                changed |= PollCapture();
                if (ImGui::Button("Reset keyboard to defaults"))
                {
                    in.ResetKeyboard();
                    capture_.action = -1;
                    changed = true;
                }
                ImGui::EndDisabled();
                if (changed)
                    InputChanged();
            }

            void StartCapture(int action, int slot)
            {
                capture_.action = action;
                capture_.slot = slot;
                capture_.started = Clock::now();
                for (int vk = 0; vk < 256; vk++)
                    capture_.down[vk] = (GetAsyncKeyState(vk) & 0x8000) != 0;
            }

            // Assigns the first key pressed since StartCapture. Returns true on a change.
            bool PollCapture()
            {
                if (capture_.action < 0)
                    return false;
                if (Clock::now() - capture_.started > std::chrono::seconds(6))
                {
                    capture_.action = -1;
                    return false;
                }
                for (int vk = 1; vk < 256; vk++)
                {
                    const bool d = (GetAsyncKeyState(vk) & 0x8000) != 0;
                    const bool pressed = d && !capture_.down[vk];
                    capture_.down[vk] = d;
                    if (!pressed || !input::IsBindableKey(uint16_t(vk)))
                        continue;
                    auto& keys = g_settings.input.keys;
                    for (auto& k : keys) // one key, one input
                        for (auto& slot : k)
                            if (slot == vk)
                                slot = 0;
                    keys[capture_.action][capture_.slot] = uint16_t(vk);
                    capture_.action = -1;
                    captureEnded_ = Clock::now();
                    return true;
                }
                return false;
            }

            // One choice per D-pad direction: the game's own D-pad, or a left-stick direction
            // (move left / right, look up / down). Stored in the remap table: the chosen game
            // input gets that D-pad button as its source.
            static bool DrawDpadChoices(input::InputSettings& in)
            {
                static const char* kDirs[4] = { "D-pad up", "D-pad down", "D-pad left", "D-pad right" };
                static const char* kChoices[5] = { "D-pad (game default)", "Look up", "Look down", "Move left", "Move right" };
                // Game inputs a D-pad button can drive: its own D-pad input, or the left stick directions.
                auto target = [](int dir, int choice) { return choice == 0 ? input::kDpadUp + dir : input::kLeftUp + choice - 1; };
                bool changed = false;
                ImGui::PushItemWidth(ImGui::GetFontSize() * 11);
                for (int dir = 0; dir < 4; dir++)
                {
                    const uint8_t src = uint8_t(input::kDpadUp + dir);
                    int current = -1;
                    for (int ch = 0; ch < 5 && current < 0; ch++)
                        if (in.pad[target(dir, ch)] == src)
                            current = ch;
                    const char* preview = current >= 0 ? kChoices[current] : "Other (see table)";
                    ImGui::PushID(dir);
                    if (ImGui::BeginCombo(kDirs[dir], preview))
                    {
                        for (int ch = 0; ch < 5; ch++)
                            if (ImGui::Selectable(kChoices[ch], ch == current) && ch != current)
                            {
                                for (int ch2 = 0; ch2 < 5; ch2++) // this button drives only the new choice
                                    if (in.pad[target(dir, ch2)] == src)
                                        in.pad[target(dir, ch2)] = input::kNoSource;
                                const int t = target(dir, ch);
                                const uint8_t previous = in.pad[t];
                                in.pad[t] = src;
                                // A D-pad button that drove this input before goes back to its own D-pad input.
                                if (previous >= input::kDpadUp && previous <= input::kDpadRight && previous != src &&
                                    in.pad[previous] == input::kNoSource)
                                    in.pad[previous] = previous;
                                changed = true;
                            }
                        ImGui::EndCombo();
                    }
                    ImGui::PopID();
                }
                ImGui::PopItemWidth();
                return changed;
            }

            void DrawControllerTab()
            {
                auto& in = g_settings.input;
                bool changed = ImGui::Checkbox("Vibration", &in.vibration);
                ImGui::TextDisabled("Choose which button on your controller does each game input.");
                changed |= DrawDpadChoices(in);
                // The D-pad is set up only by the choices above: its own game inputs and the
                // left-stick directions it drives are left out of the table, and D-pad buttons
                // are not offered for the other inputs.
                auto dpadManaged = [](int a) {
                    return (a >= input::kDpadUp && a <= input::kDpadRight) || (a >= input::kLeftUp && a <= input::kLeftRight);
                };
                auto isDpadButton = [](int src) { return src >= input::kDpadUp && src <= input::kDpadRight; };
                int rows = 0;
                for (int a = 0; a < input::kActionCount; a++)
                    rows += !dpadManaged(a);
                const float rowH = ImGui::GetFrameHeightWithSpacing();
                const float h = std::min(rowH * (rows + 1.5f), ImGui::GetIO().DisplaySize.y * 0.5f);
                if (ImGui::BeginTable("##pad", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                                      ImVec2(ImGui::GetFontSize() * 23.5f, h)))
                {
                    ImGui::TableSetupScrollFreeze(0, 1);
                    const float f = ImGui::GetFontSize();
                    ImGui::TableSetupColumn("Game input", ImGuiTableColumnFlags_WidthFixed, f * 11);
                    ImGui::TableSetupColumn("Your button", ImGuiTableColumnFlags_WidthFixed, f * 11);
                    ImGui::TableHeadersRow();
                    for (int a = 0; a < input::kActionCount; a++)
                    {
                        if (dpadManaged(a))
                            continue;
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        ImGui::AlignTextToFramePadding();
                        ImGui::TextUnformatted(input::ActionLabel(a));
                        ImGui::TableNextColumn();
                        ImGui::SetNextItemWidth(-FLT_MIN);
                        char id[16];
                        snprintf(id, sizeof(id), "##p%d", a);
                        if (ImGui::BeginCombo(id, input::PadSourceLabel(in.pad[a])))
                        {
                            for (int i = -1; i < input::kButtonCount; i++)
                            {
                                const uint8_t src = i < 0 ? input::kNoSource : uint8_t(i);
                                if (isDpadButton(src) && in.pad[a] != src)
                                    continue;
                                if (ImGui::Selectable(input::PadSourceLabel(src), in.pad[a] == src))
                                {
                                    in.pad[a] = src;
                                    changed = true;
                                }
                            }
                            ImGui::EndCombo();
                        }
                    }
                    ImGui::EndTable();
                }
                if (ImGui::Button("Reset controller to defaults"))
                {
                    in.ResetController();
                    changed = true;
                }
                ImGui::TextDisabled("L3+R3 always opens this menu, whatever the mapping.");
                if (changed)
                    InputChanged();
            }

            bool first_ = true;
            struct Capture
            {
                int action = -1, slot = 0;
                Clock::time_point started;
                bool down[256] = {};
            } capture_;
            Clock::time_point captureEnded_{};
        };

        // ------------------------------------------------------------ hotkeys / window events
        struct HotkeyListener final : xe::ui::WindowInputListener, xe::ui::WindowListener
        {
            void OnKeyDown(xe::ui::KeyEvent& e) override
            {
                if (e.prev_state())
                    return; // key repeat
                const auto key = e.virtual_key();
                if (key == xe::ui::VirtualKey::kF2)
                {
                    ToggleMenu();
                    e.set_handled(true);
                }
                else if (key == xe::ui::VirtualKey::kF11 || (key == xe::ui::VirtualKey::kReturn && e.is_alt_pressed()))
                {
                    g_settings.fullscreen = !g_settings.fullscreen;
                    ApplyFullscreen();
                    SaveSettings();
                    e.set_handled(true);
                }
            }

            // DXGI leaves exclusive fullscreen when the game loses focus (Alt+Tab); go back in
            // when it returns.
            void OnGotFocus(xe::ui::UISetupEvent&) override
            {
                if (g_settings.fullscreen && g_settings.fullscreenMode == "exclusive")
                    g_app->CallInUIThreadDeferred([] {
                        if (auto* p = Presenter(); p && g_settings.fullscreen && g_window->IsFullscreen())
                        {
                            p->SetExclusiveFullscreenFromUIThread(true);
                            LogPresentSize();
                        }
                    });
            }
        } g_hotkeys;

        // L3 + R3 on any controller toggles the menu (polled, so it also works while loading).
        void ControllerComboThread()
        {
            constexpr WORD kCombo = XINPUT_GAMEPAD_LEFT_THUMB | XINPUT_GAMEPAD_RIGHT_THUMB;
            bool wasDown = false;
            for (;;)
            {
                bool down = false;
                for (DWORD i = 0; i < 4; i++)
                {
                    XINPUT_STATE st{};
                    if (XInputGetState(i, &st) == ERROR_SUCCESS && (st.Gamepad.wButtons & kCombo) == kCombo)
                        down = true;
                }
                if (down && !wasDown)
                    g_app->CallInUIThread([] { ToggleMenu(); });
                wasDown = down;
                std::this_thread::sleep_for(std::chrono::milliseconds(16));
            }
        }
    }

    void Initialize(xe::ui::WindowedAppContext& app, xe::ui::Window& window)
    {
        g_app = &app;
        g_window = &window;
        g_startupRenderScale = g_settings.renderScale;
        g_startupAnisotropic = g_settings.anisotropicFiltering;

        g_imgui = std::make_unique<xe::ui::ImGuiDrawer>(&window, kZOrderImGui);
        g_immediateDrawer = gpu::CreateImmediateDrawer();
        if (g_immediateDrawer)
            g_immediateDrawer->SetPresenter(gpu::GetPresenter());
        g_imgui->SetPresenterAndImmediateDrawer(gpu::GetPresenter(), g_immediateDrawer.get());
        g_imgui->LoadInputSystem(&g_overlayInput);
        g_imgui->EnableNotifications(false);

        input::ApplySettings(g_settings.input);
        input::SetWindow(static_cast<xe::ui::Win32Window&>(window).hwnd());
        input::SetCursorCallback([](input::Cursor c) {
            g_wantedCursor = c;
            g_app->CallInUIThread([] { UpdateCursor(); });
        });
        window.AddInputListener(&g_hotkeys, kZOrderHotkeys);
        window.AddListener(&g_hotkeys);
        std::thread(ControllerComboThread).detach();

        ApplyImmediateOptions();
        ApplyFullscreen();
        // Test aid: SMR_OPEN_MENU=seconds opens the settings menu after that delay.
        if (const char* t = getenv("SMR_OPEN_MENU"))
            std::thread([delay = atof(t)] {
                std::this_thread::sleep_for(std::chrono::milliseconds(int(delay * 1000)));
                Log("[ui] test: opening the settings menu");
                const bool posted = g_app->CallInUIThread([] { if (!g_menu) ToggleMenu(); });
                if (!posted) Log("[ui] test: could not post to the UI thread");
            }).detach();
        Log("[ui] overlay ready (F2 or L3+R3: settings, F11 or Alt+Enter: fullscreen)");
    }

    bool IsMenuOpen() { return g_menuOpen; }

    void ToggleMenu()
    {
        Log("[ui] toggle menu (%s)", g_menu ? "close" : "open");
        if (!g_imgui)
            return;
        if (g_menu)
        {
            g_menu->RequestClose();
            // Repaint so the dialog's draw runs and finishes closing.
            if (auto* p = Presenter())
                p->RequestUIPaintFromUIThread();
            return;
        }
        g_menu = new SettingsMenu(g_imgui.get());
        g_menuOpen = true;
        UpdateCursor();
        Log("[ui] settings menu opened");
    }

    void ApplyFullscreen()
    {
        if (!g_window)
            return;
        auto* presenter = Presenter();
        const bool fullscreen = g_settings.fullscreen;
        const bool exclusive = fullscreen && g_settings.fullscreenMode == "exclusive";

        if (presenter && !exclusive && presenter->IsExclusiveFullscreen())
            presenter->SetExclusiveFullscreenFromUIThread(false);
        // Exclusive fullscreen is entered from a borderless window covering the monitor.
        g_window->SetFullscreen(fullscreen);
        UpdateCursor();
        if (exclusive && presenter)
        {
            if (presenter->SetExclusiveFullscreenFromUIThread(true))
                Log("[ui] exclusive fullscreen");
            else
            {
                Log("[ui] exclusive fullscreen not available yet (%08X) - borderless for now, retrying",
                    presenter->GetLastFullscreenError());
                RetryExclusiveFullscreen(1);
            }
        }
        else
            Log("[ui] %s", fullscreen ? "borderless fullscreen" : "windowed");
        LogPresentSize();
    }

    // DXGI refuses exclusive fullscreen while the window is not in the foreground (for
    // example right after it opens); try again for a few seconds.
    void RetryExclusiveFullscreen(int attempt)
    {
        std::thread([attempt] {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            g_app->CallInUIThread([attempt] {
                auto* p = Presenter();
                if (!p || !g_settings.fullscreen || g_settings.fullscreenMode != "exclusive" ||
                    !g_window->IsFullscreen() || p->IsExclusiveFullscreen())
                    return;
                if (p->SetExclusiveFullscreenFromUIThread(true))
                {
                    Log("[ui] exclusive fullscreen (attempt %d)", attempt + 1);
                    LogPresentSize();
                }
                else if (attempt < 40)
                    RetryExclusiveFullscreen(attempt + 1);
                else
                    Log("[ui] exclusive fullscreen failed (%08X) - staying borderless", p->GetLastFullscreenError());
            });
        }).detach();
    }

    void LogPresentSize()
    {
        auto* presenter = Presenter();
        uint32_t w = 0, h = 0;
        if (presenter && presenter->GetSwapChainSizeFromUIThread(w, h))
            Log("[ui] window %ux%u, swap chain %ux%u%s", g_window->GetActualPhysicalWidth(),
                g_window->GetActualPhysicalHeight(), w, h, presenter->IsExclusiveFullscreen() ? " (exclusive)" : "");
    }
}
