// Main window. Until the renderer exists it shows live GPU statistics.
#include "gpu.h"
#include "../kernel/kernel.h"
#include "../kernel/threads.h"

#include <windows.h>

#include <cstdio>

namespace smr
{
    namespace
    {
        uint64_t g_lastSwaps = 0;
        uint32_t g_fps = 0;

        LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
        {
            switch (msg)
            {
            case WM_TIMER:
            {
                const uint64_t swaps = gpu::g_stats.swaps.load();
                g_fps = uint32_t(swaps - g_lastSwaps);
                g_lastSwaps = swaps;
                InvalidateRect(hwnd, nullptr, TRUE);
                return 0;
            }
            case WM_PAINT:
            {
                PAINTSTRUCT ps;
                HDC dc = BeginPaint(hwnd, &ps);
                RECT rc;
                GetClientRect(hwnd, &rc);
                FillRect(dc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, RGB(220, 220, 220));
                char text[1024];
                snprintf(text, sizeof(text),
                         "Shoot Many Robots - static recompilation (renderer not implemented yet)\n\n"
                         "Frames presented: %llu   (%u per second)\n"
                         "Draw calls in last frame: %u\n"
                         "Draw calls total: %llu\n"
                         "PM4 packets: %llu\n"
                         "Vblanks: %llu\n"
                         "Front buffer: %08X  %u x %u",
                         (unsigned long long)gpu::g_stats.swaps.load(), g_fps, gpu::g_stats.drawsLastFrame.load(),
                         (unsigned long long)gpu::g_stats.draws.load(), (unsigned long long)gpu::g_stats.packets.load(),
                         (unsigned long long)gpu::g_stats.vblanks.load(), gpu::g_stats.frontBuffer.load(),
                         gpu::g_stats.width.load(), gpu::g_stats.height.load());
                rc.left += 24;
                rc.top += 24;
                DrawTextA(dc, text, -1, &rc, DT_LEFT | DT_TOP);
                EndPaint(hwnd, &ps);
                return 0;
            }
            case WM_CLOSE:
                smr::ExitProcess(0);
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
    }

    // Runs on the main thread until the process exits.
    void RunWindowLoop()
    {
        WNDCLASSW wc{};
        wc.lpfnWndProc = WndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.lpszClassName = L"SMRecompWindow";
        RegisterClassW(&wc);

        RECT rc{ 0, 0, 1280, 720 };
        AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
        HWND hwnd = CreateWindowW(wc.lpszClassName, L"Shoot Many Robots (recomp)", WS_OVERLAPPEDWINDOW,
                                  CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top,
                                  nullptr, nullptr, wc.hInstance, nullptr);
        ShowWindow(hwnd, SW_SHOW);
        SetTimer(hwnd, 1, 1000, nullptr);

        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0)
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        smr::ExitProcess(0);
    }
}
