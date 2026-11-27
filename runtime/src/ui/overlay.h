// Host-side UI: the in-game settings menu (Xenia's ImGui overlay), hotkeys and
// fullscreen handling. Everything here runs on the UI (window message) thread unless noted.
#pragma once

namespace xe::ui
{
    class Window;
    class WindowedAppContext;
}

namespace smr::ui
{
    // After gpu::Initialize and Window::SetPresenter.
    void Initialize(xe::ui::WindowedAppContext& app, xe::ui::Window& window);

    void ToggleMenu();
    // Any thread. While the menu is open the game receives neutral controller input.
    bool IsMenuOpen();

    // Applies g_settings.fullscreen / fullscreenMode to the window and swap chain.
    void ApplyFullscreen();
    // Logs the window and swap chain sizes (UI thread).
    void LogPresentSize();
    // Keeps trying to enter exclusive fullscreen for ~10 s (DXGI refuses it without focus).
    void RetryExclusiveFullscreen(int attempt);
}
