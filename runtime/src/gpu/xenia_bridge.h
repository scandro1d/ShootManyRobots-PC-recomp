// Bridge between this runtime and Xenia's Direct3D 12 GPU backend.
#pragma once

#include <memory>

namespace xe::ui
{
    class WindowedAppContext;
    class Presenter;
    class ImmediateDrawer;
}

namespace smr::gpu
{
    // Creates the D3D12 graphics system. app_context may be null (headless).
    bool Initialize(xe::ui::WindowedAppContext* app_context);
    xe::ui::Presenter* GetPresenter();
    // For Xenia's ImGui overlay (settings menu).
    std::unique_ptr<xe::ui::ImmediateDrawer> CreateImmediateDrawer();
    // Re-applies anti-aliasing and scaling from g_settings (UI thread).
    void ApplyDisplaySettings();
}
