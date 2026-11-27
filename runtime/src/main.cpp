// Shoot Many Robots - static recompilation runtime entry point.
//
// usage: ShootManyRobots.exe [path\to\unpacked\game]
//   The folder must contain default.xex and Data\*.sar from your own copy of the game.
//   Without an argument, the path is read from smr_game_path.txt next to the executable.
#include "kernel/kernel.h"
#include "kernel/threads.h"
#include "memory.h"
#include "gpu/xenia_bridge.h"
#include "settings.h"
#include "ui/overlay.h"

#include <windows.h>

#include "xenia/base/logging.h"
#include "xenia/ui/virtual_key.h"
#include "xenia/ui/window.h"
#include "xenia/ui/window_listener.h"
#include "xenia/ui/windowed_app_context_win.h"

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace smr
{
    bool LoadGame(const std::string& xexPath);
    void OpenLogFile(const std::string& path);
    void InitializeXma();

    static std::string g_gameDir, g_writableDir;
    std::string GameDirectory() { return g_gameDir; }
    std::string WritableDirectory() { return g_writableDir; }
}

using namespace smr;

// Reports crashes in guest code with guest addresses, then lets the process die.
static LONG CALLBACK CrashHandler(EXCEPTION_POINTERS* ep)
{
    const DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION &&
        code != EXCEPTION_INT_DIVIDE_BY_ZERO && code != EXCEPTION_STACK_OVERFLOW && code != STATUS_BREAKPOINT)
        return EXCEPTION_CONTINUE_SEARCH;

    static std::atomic<bool> reported{ false };
    if (reported.exchange(true))
        return EXCEPTION_CONTINUE_SEARCH;

    const uintptr_t pc = uintptr_t(ep->ExceptionRecord->ExceptionAddress);
    Log("[CRASH] exception %08lX at host pc %p on guest thread %u", code, (void*)pc, CurrentThreadId());
    if (code == EXCEPTION_ACCESS_VIOLATION && ep->ExceptionRecord->NumberParameters >= 2)
    {
        const uintptr_t addr = ep->ExceptionRecord->ExceptionInformation[1];
        const bool write = ep->ExceptionRecord->ExceptionInformation[0] == 1;
        if (addr >= uintptr_t(g_base) && addr < uintptr_t(g_base) + PPC_MEMORY_SIZE)
            Log("[CRASH] %s of guest address %08X", write ? "write" : "read", uint32_t(addr - uintptr_t(g_base)));
        else
            Log("[CRASH] %s of host address %p (outside guest memory)", write ? "write" : "read", (void*)addr);
    }
    if (GuestThread* t = CurrentThread())
        Log("[CRASH] guest lr=%08llX r1=%08X r3=%08X r4=%08X r31=%08X", (unsigned long long)t->ctx->lr,
            t->ctx->r1.u32, t->ctx->r3.u32, t->ctx->r4.u32, t->ctx->r31.u32);
    fflush(nullptr);
    return EXCEPTION_CONTINUE_SEARCH;
}

static fs::path ExeDirectory()
{
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return fs::path(buf).parent_path();
}

static std::string Utf8(const fs::path& p)
{
    const std::wstring w = p.wstring();
    std::string s(WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), int(s.size()), nullptr, nullptr);
    return s;
}

int main(int argc, char** argv)
{
    // Last in the chain: Xenia's handler must see MMIO and page-watch faults first.
    AddVectoredExceptionHandler(0, CrashHandler);
    const fs::path exeDir = ExeDirectory();

    fs::path gameDir;
    if (argc > 1)
        gameDir = fs::u8path(argv[1]);
    else if (std::ifstream cfg(exeDir / "smr_game_path.txt"); cfg)
    {
        std::string line;
        std::getline(cfg, line);
        if (line.rfind("\xEF\xBB\xBF", 0) == 0) // UTF-8 byte order mark
            line.erase(0, 3);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '"'))
            line.pop_back();
        if (!line.empty() && line.front() == '"')
            line.erase(0, 1);
        gameDir = fs::u8path(line);
    }
    if (gameDir.empty() || !fs::exists(gameDir / "default.xex"))
    {
        MessageBoxA(nullptr,
                    "Could not find default.xex.\n\nRun ShootManyRobots.exe with the path of your unpacked game folder, "
                    "or put that path in smr_game_path.txt next to ShootManyRobots.exe.",
                    "Shoot Many Robots (recomp)", MB_ICONERROR);
        return 1;
    }

    const fs::path writable = exeDir / "userdata";
    fs::create_directories(writable / "cache");
    g_gameDir = Utf8(fs::absolute(gameDir));
    g_writableDir = Utf8(writable);
    // Real pixel sizes for the window and the monitor (auto render scale).
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    OpenLogFile(Utf8(exeDir / "smr.log"));
    LoadSettings(Utf8(exeDir / "smr_settings.toml"));
    if (getenv("SMR_XENIA_LOG"))
        xe::InitializeLogging("xenia_gpu"); // Xenia's own log (GPU backend messages); off by default
    Log("[main] game: %s", g_gameDir.c_str());
    Log("[main] user data: %s", g_writableDir.c_str());

    if (!ReserveGuestMemory())
    {
        Log("[main] could not reserve the 4 GB guest address space");
        return 1;
    }
    if (!LoadGame(Utf8(gameDir / "default.xex")))
        return 1;
    InitializeXma();

    const bool headless = getenv("SMR_HEADLESS") != nullptr;
    std::unique_ptr<xe::ui::Win32WindowedAppContext> app;
    std::unique_ptr<xe::ui::Window> window;
    struct CloseListener : xe::ui::WindowListener
    {
        void OnClosing(xe::ui::UIEvent&) override { smr::ExitProcess(0); }
    } closeListener;

    if (!headless)
    {
        // Xenia's window + presenter (D3D12 swap chain, scaling, sharpening).
        app = std::make_unique<xe::ui::Win32WindowedAppContext>(GetModuleHandleW(nullptr), SW_SHOWDEFAULT);
        if (!app->Initialize()) // creates the window that runs cross-thread UI requests
        {
            Log("[main] could not initialise the window system");
            return 1;
        }
        window = xe::ui::Window::Create(*app, "Shoot Many Robots", g_settings.windowWidth, g_settings.windowHeight);
        window->AddListener(&closeListener);
        if (!window->Open())
        {
            Log("[main] could not open the window");
            return 1;
        }
    }
    if (!gpu::Initialize(app.get()))
    {
        Fatal("Direct3D 12 initialisation failed. A GPU with Direct3D 12 support is required.");
    }
    if (window)
    {
        window->SetPresenter(gpu::GetPresenter());
        ui::Initialize(*app, *window); // settings menu, hotkeys, fullscreen
    }

    auto mainThread = CreateGuestThread(g_module.entryPoint, 0, 0, std::max<uint32_t>(g_module.stackSize, 0x100000), false, true);

    // The guest main thread ends the process when it exits.
    if (headless)
        for (int tick = 0;; tick++)
        {
            Sleep(1000);
            if (getenv("SMR_TRACE_THREADS") && tick % 3 == 2)
            {
                DumpThreadStates();
                // SMR_WATCH=addr[,addr...]: dump 32 bytes at each guest address ('*' prefix = pointer at addr)
                if (const char* w = getenv("SMR_WATCH"))
                {
                    std::string list = w;
                    size_t pos = 0;
                    while (pos < list.size())
                    {
                        size_t end = list.find(',', pos);
                        std::string item = list.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
                        pos = end == std::string::npos ? list.size() : end + 1;
                        const bool deref = !item.empty() && item[0] == '*';
                        uint32_t a = uint32_t(strtoul(item.c_str() + (deref ? 1 : 0), nullptr, 16));
                        if (deref)
                            a = Ld32(a);
                        char line[256];
                        int n = snprintf(line, sizeof(line), "[watch] %08X:", a);
                        for (int i = 0; i < 8; i++)
                            n += snprintf(line + n, sizeof(line) - n, " %08X", Ld32(a + i * 4));
                        Log("%s", line);
                    }
                }
            }
        }
    app->RunMainMessageLoop();
    smr::ExitProcess(0);
}
