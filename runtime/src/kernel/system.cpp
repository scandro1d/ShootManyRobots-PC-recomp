// Logging, time, console configuration, XEX module queries, video mode queries.
#include "objects.h"
#include "threads.h"
#include "../memory.h"

#include <windows.h>
#include <atomic>

#include <mutex>
#include <unordered_map>

using namespace smr;

// ================================================================ logging
namespace smr
{
    static std::mutex g_logLock;
    static FILE* g_logFile = nullptr;

    void OpenLogFile(const std::string& path) { g_logFile = fopen(path.c_str(), "w"); }

    static void VLog(const char* fmt, va_list ap)
    {
        char buf[2048];
        vsnprintf(buf, sizeof(buf), fmt, ap);
        std::lock_guard l(g_logLock);
        fprintf(stdout, "%s\n", buf);
        if (g_logFile)
        {
            fprintf(g_logFile, "%s\n", buf);
            fflush(g_logFile);
        }
    }

    void Log(const char* fmt, ...)
    {
        va_list ap;
        va_start(ap, fmt);
        VLog(fmt, ap);
        va_end(ap);
    }

    void LogImport(const char* name, const char* fmt, ...)
    {
        static std::mutex m;
        static std::unordered_map<std::string, uint32_t> counts;
        uint32_t n;
        {
            std::lock_guard l(m);
            n = ++counts[name];
        }
        if (n > 8 && (n & (n - 1)))  // first 8 calls, then powers of two
            return;
        char detail[1024] = "";
        if (fmt)
        {
            va_list ap;
            va_start(ap, fmt);
            vsnprintf(detail, sizeof(detail), fmt, ap);
            va_end(ap);
        }
        Log("[import] %s%s%s (call #%u, thread %u)", name, *detail ? ": " : "", detail, n, CurrentThreadId());
    }

    [[noreturn]] void Fatal(const char* fmt, ...)
    {
        va_list ap;
        va_start(ap, fmt);
        char buf[2048];
        vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        Log("[FATAL] %s", buf);
        if (!getenv("SMR_HEADLESS")) // test runs set this so nothing pops up
            MessageBoxA(nullptr, buf, "Shoot Many Robots (recomp) - fatal error", MB_ICONERROR);
        smr::ExitProcess(1);
    }

    // ============================================================ time
    static LARGE_INTEGER g_qpcFreq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
    static LARGE_INTEGER g_qpcStart = [] { LARGE_INTEGER c; QueryPerformanceCounter(&c); return c; }();

    // ticks * rate / freq without 128-bit division (clang-cl does not link compiler-rt).
    static uint64_t ScaleTicks(uint64_t ticks, uint64_t rate)
    {
        const uint64_t freq = uint64_t(g_qpcFreq.QuadPart);
        return (ticks / freq) * rate + (ticks % freq) * rate / freq;
    }

    uint64_t HostFileTime()
    {
        FILETIME ft;
        GetSystemTimePreciseAsFileTime(&ft);
        return (uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    }

    uint64_t InterruptTime()
    {
        LARGE_INTEGER c;
        QueryPerformanceCounter(&c);
        const uint64_t ticks = uint64_t(c.QuadPart - g_qpcStart.QuadPart);
        return ScaleTicks(ticks, 10000000);
    }

    uint64_t TimeoutToMs(uint32_t pTimeout)
    {
        if (!pTimeout)
            return UINT64_MAX;
        const int64_t v = int64_t(Ld64(pTimeout));
        if (v < 0)
            return uint64_t((-v + 9999) / 10000);      // relative, 100 ns units
        if (v == 0)
            return 0;
        const int64_t now = int64_t(HostFileTime());  // absolute system time
        return v > now ? uint64_t((v - now + 9999) / 10000) : 0;
    }
}

// mftb: the Xbox 360 timebase runs at 50 MHz.
extern "C" uint64_t smr_query_timebase()
{
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return ScaleTicks(uint64_t(c.QuadPart), 50000000);
}

SMR_IMPORT(KeQuerySystemTime)
{
    if (Arg32(ctx, 0)) St64(Arg32(ctx, 0), HostFileTime());
    Ret(ctx, 0);
}

SMR_IMPORT(KeQueryPerformanceFrequency) { Ret(ctx, 50000000); }

// ================================================================ configuration
SMR_IMPORT(ExGetXConfigSetting)
{
    // (WORD Category, WORD Setting, PVOID Buffer, WORD BufferSize, PWORD RequiredSize)
    const uint16_t cat = uint16_t(Arg32(ctx, 0)), set = uint16_t(Arg32(ctx, 1));
    const uint32_t buf = Arg32(ctx, 2), bufSize = Arg32(ctx, 3) & 0xFFFF, pReq = Arg32(ctx, 4);

    uint32_t value = 0, size = 4;
    bool known = true;
    if (cat == 0x0002 && set == 0x0002) value = 0x00001000;        // secured: AV region NTSC-M
    else if (cat == 0x0003)                                          // user settings
    {
        switch (set)
        {
        case 0x0001: value = 0; break;              // time zone bias
        case 0x0009: value = 1; break;              // language: English
        case 0x000A: value = 0x00040000; break;     // video flags: widescreen
        case 0x000C: value = 0x40; break;           // retail flags
        case 0x000E: value = 103; break;            // country: United States
        default: known = false; break;
        }
    }
    else
        known = false;

    if (!known)
        LogImport("ExGetXConfigSetting", "category %u setting %u (returning zeros)", cat, set);
    if (pReq) St16(pReq, uint16_t(size));
    if (buf)
    {
        if (bufSize < size) { Ret(ctx, STATUS_BUFFER_TOO_SMALL); return; }
        St32(buf, value);
    }
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(XGetLanguage) { Ret(ctx, 1); }           // English
SMR_IMPORT(XGetGameRegion) { Ret(ctx, 0xFFFF); }     // all regions
SMR_IMPORT(XGetAVPack) { Ret(ctx, 8); }              // HDMI

static void WriteVideoMode(uint32_t p)
{
    // X_VIDEO_MODE
    memset(G(p), 0, 0x30);
    St32(p + 0x00, 1280);
    St32(p + 0x04, 720);
    St32(p + 0x08, 0);       // interlaced
    St32(p + 0x0C, 1);       // widescreen
    St32(p + 0x10, 1);       // high definition
    StF32(p + 0x14, 60.0f);  // refresh rate
    St32(p + 0x18, 1);       // NTSC-M
    St32(p + 0x1C, 0x4A);
    St32(p + 0x20, 0x01);
}

SMR_IMPORT(XGetVideoMode) { WriteVideoMode(Arg32(ctx, 0)); Ret(ctx, 0); }
SMR_IMPORT(VdQueryVideoMode) { WriteVideoMode(Arg32(ctx, 0)); Ret(ctx, 0); }
SMR_IMPORT(VdQueryVideoFlags) { Ret(ctx, 0x7); }    // widescreen | HD | 1080-capable

SMR_IMPORT(VdGetCurrentDisplayGamma)
{
    // (PDWORD Type, float* Power)
    if (Arg32(ctx, 0)) St32(Arg32(ctx, 0), 1);
    if (Arg32(ctx, 1)) StF32(Arg32(ctx, 1), 2.22222233f);
    Ret(ctx, 0);
}

SMR_IMPORT(VdGetCurrentDisplayInformation)
{
    // X_DISPLAY_INFO (0x58 bytes); front buffer and display sizes are what titles read.
    const uint32_t p = Arg32(ctx, 0);
    memset(G(p), 0, 0x58);
    St16(p + 0x00, 1280);   // front buffer width
    St16(p + 0x02, 720);    // front buffer height
    St8(p + 0x04, 0);       // color space
    St8(p + 0x05, 0);
    St16(p + 0x10, 1280);   // display window
    St16(p + 0x12, 720);
    St16(p + 0x40, 1280);   // display width
    St16(p + 0x42, 720);    // display height
    StF32(p + 0x44, 60.0f); // refresh
    Ret(ctx, 0);
}

// ================================================================ XEX / modules
SMR_IMPORT(XexCheckExecutablePrivilege)
{
    // Privileges live in XEX_HEADER_SYSTEM_FLAGS; report none set.
    LogImport("XexCheckExecutablePrivilege", "privilege %u", Arg32(ctx, 0));
    Ret(ctx, 0);
}

static uint32_t FakeModule(const std::string& name)
{
    static std::mutex m;
    static std::unordered_map<std::string, uint32_t> mods;
    std::lock_guard l(m);
    auto& p = mods[name];
    if (!p)
        p = AllocKernelObject(0x100);
    return p;
}

SMR_IMPORT(XexGetModuleHandle)
{
    // (PCSZ ModuleName, PHANDLE Module)
    const std::string name = ReadGuestString(Arg32(ctx, 0));
    uint32_t h = 0;
    if (name.empty() || _stricmp(name.c_str(), "default.xex") == 0)
        h = g_module.ldrEntry;
    else if (_stricmp(name.c_str(), "xam.xex") == 0 || _stricmp(name.c_str(), "xboxkrnl.exe") == 0)
        h = FakeModule(name);
    LogImport("XexGetModuleHandle", "'%s' -> %08X", name.c_str(), h);
    if (Arg32(ctx, 1)) St32(Arg32(ctx, 1), h);
    Ret(ctx, h ? STATUS_SUCCESS : STATUS_OBJECT_NAME_NOT_FOUND);
}

SMR_IMPORT(XexGetProcedureAddress)
{
    // (HANDLE Module, DWORD Ordinal, PVOID* Address)
    LogImport("XexGetProcedureAddress", "module %08X ordinal %u (not resolved)", Arg32(ctx, 0), Arg32(ctx, 1));
    if (Arg32(ctx, 2)) St32(Arg32(ctx, 2), 0);
    Ret(ctx, STATUS_UNSUCCESSFUL);
}

SMR_IMPORT(XexLoadImage)
{
    LogImport("XexLoadImage", "'%s' (not supported)", ReadGuestString(Arg32(ctx, 0)).c_str());
    Ret(ctx, STATUS_NO_SUCH_FILE);
}

SMR_IMPORT(XexUnloadImage) { Ret(ctx, STATUS_SUCCESS); }

SMR_IMPORT(RtlImageXexHeaderField)
{
    // (PVOID XexHeaderBase, DWORD Key) -> value or pointer
    const uint32_t hdr = Arg32(ctx, 0) ? Arg32(ctx, 0) : g_module.xexHeader;
    const uint32_t key = Arg32(ctx, 1);
    const uint32_t count = Ld32(hdr + 0x14);
    for (uint32_t i = 0; i < count; i++)
    {
        const uint32_t k = Ld32(hdr + 0x18 + i * 8);
        if (k != key)
            continue;
        const uint32_t valueAddr = hdr + 0x18 + i * 8 + 4;
        const uint32_t v = Ld32(valueAddr);
        switch (key & 0xFF)
        {
        case 0x00: Ret(ctx, v); break;           // inline value
        case 0x01: Ret(ctx, valueAddr); break;   // value is the data
        default: Ret(ctx, hdr + v); break;       // offset to data
        }
        return;
    }
    Ret(ctx, 0);
}

// ================================================================ process / debug
SMR_IMPORT(ExRegisterTitleTerminateNotification) { Ret(ctx, 0); }
SMR_IMPORT(HalReturnToFirmware) { Log("[process] HalReturnToFirmware(%u)", Arg32(ctx, 0)); smr::ExitProcess(0); }

SMR_IMPORT(KeBugCheck) { Fatal("Guest KeBugCheck(%08X)", Arg32(ctx, 0)); }
SMR_IMPORT(KeBugCheckEx)
{
    Fatal("Guest KeBugCheckEx(%08X, %08X, %08X, %08X, %08X)", Arg32(ctx, 0), Arg32(ctx, 1), Arg32(ctx, 2),
          Arg32(ctx, 3), Arg32(ctx, 4));
}
SMR_IMPORT(DbgBreakPoint) { Log("[guest] DbgBreakPoint on thread %u (lr %08llX)", CurrentThreadId(), (unsigned long long)ctx.lr); Ret(ctx, 0); }

SMR_IMPORT(XNetLogonGetTitleID) { Ret(ctx, 0x584111FB); }
SMR_IMPORT(XNetLogonGetMachineID) { if (Arg32(ctx, 0)) St64(Arg32(ctx, 0), 0xFA00000000000001ull); Ret(ctx, 0); }
