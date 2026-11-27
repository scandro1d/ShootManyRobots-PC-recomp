// Shared helpers for the Xbox 360 kernel / XAM reimplementation.
#pragma once

#include <ppc_config.h>
#include <ppc_context.h>

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

// ------------------------------------------------------------------ imports
// Every import the game links against is a recompiled-ABI function:
//   arguments in r3..r10 (then the stack), return value in r3.
#define SMR_IMPORT(name) PPC_FUNC(__imp__##name)

namespace smr
{
    extern uint8_t* g_base; // start of the 4 GB guest address space

    // ------------------------------------------------------- guest memory
    inline uint8_t* G(uint32_t addr) { return g_base + addr; }
    template <class T> inline T* GP(uint32_t addr) { return reinterpret_cast<T*>(g_base + addr); }
    inline uint32_t ToGuest(const void* p) { return uint32_t(static_cast<const uint8_t*>(p) - g_base); }

    inline uint8_t  Ld8(uint32_t a) { return *G(a); }
    inline uint16_t Ld16(uint32_t a) { uint16_t v; memcpy(&v, G(a), 2); return __builtin_bswap16(v); }
    inline uint32_t Ld32(uint32_t a) { uint32_t v; memcpy(&v, G(a), 4); return __builtin_bswap32(v); }
    inline uint64_t Ld64(uint32_t a) { uint64_t v; memcpy(&v, G(a), 8); return __builtin_bswap64(v); }
    inline void St8(uint32_t a, uint8_t v) { *G(a) = v; }
    inline void St16(uint32_t a, uint16_t v) { v = __builtin_bswap16(v); memcpy(G(a), &v, 2); }
    inline void St32(uint32_t a, uint32_t v) { v = __builtin_bswap32(v); memcpy(G(a), &v, 4); }
    inline void St64(uint32_t a, uint64_t v) { v = __builtin_bswap64(v); memcpy(G(a), &v, 8); }
    inline void StF32(uint32_t a, float f) { uint32_t v; memcpy(&v, &f, 4); St32(a, v); }

    // Atomic access to big-endian guest words (compatible with recompiled lwarx/stwcx.).
    inline std::atomic<uint32_t>& A32(uint32_t a) { return *reinterpret_cast<std::atomic<uint32_t>*>(G(a)); }
    inline std::atomic<uint64_t>& A64(uint32_t a) { return *reinterpret_cast<std::atomic<uint64_t>*>(G(a)); }

    std::string ReadGuestString(uint32_t addr, size_t maxLen = 4096);
    std::u16string ReadGuestWString(uint32_t addr, size_t maxChars = 4096);
    // ANSI_STRING { u16 Length; u16 MaximumLength; char* Buffer; }
    std::string ReadAnsiString(uint32_t pAnsiString);

    // ------------------------------------------------------- arguments
    // Arguments 0..7 are r3..r10; later ones live in the caller's parameter area.
    inline uint64_t Arg(const PPCContext& ctx, int i)
    {
        switch (i)
        {
        case 0: return ctx.r3.u64; case 1: return ctx.r4.u64; case 2: return ctx.r5.u64; case 3: return ctx.r6.u64;
        case 4: return ctx.r7.u64; case 5: return ctx.r8.u64; case 6: return ctx.r9.u64; case 7: return ctx.r10.u64;
        default: return Ld32(ctx.r1.u32 + 0x54 + (i - 8) * 8);
        }
    }
    inline uint32_t Arg32(const PPCContext& ctx, int i) { return uint32_t(Arg(ctx, i)); }
    inline void Ret(PPCContext& ctx, uint64_t v) { ctx.r3.u64 = v; }

    // Call a guest function by address on the current thread's context.
    void GuestCall(PPCContext& ctx, uint32_t address);

    // ------------------------------------------------------- status codes
    constexpr uint32_t STATUS_SUCCESS = 0x00000000;
    constexpr uint32_t STATUS_WAIT_0 = 0x00000000;
    constexpr uint32_t STATUS_ABANDONED_WAIT_0 = 0x00000080;
    constexpr uint32_t STATUS_USER_APC = 0x000000C0;
    constexpr uint32_t STATUS_ALERTED = 0x00000101;
    constexpr uint32_t STATUS_TIMEOUT = 0x00000102;
    constexpr uint32_t STATUS_PENDING = 0x00000103;
    constexpr uint32_t STATUS_NO_MORE_FILES = 0x80000006;
    constexpr uint32_t STATUS_UNSUCCESSFUL = 0xC0000001;
    constexpr uint32_t STATUS_NOT_IMPLEMENTED = 0xC0000002;
    constexpr uint32_t STATUS_INVALID_HANDLE = 0xC0000008;
    constexpr uint32_t STATUS_INVALID_PARAMETER = 0xC000000D;
    constexpr uint32_t STATUS_NO_SUCH_FILE = 0xC000000F;
    constexpr uint32_t STATUS_END_OF_FILE = 0xC0000011;
    constexpr uint32_t STATUS_NO_MEMORY = 0xC0000017;
    constexpr uint32_t STATUS_ACCESS_DENIED = 0xC0000022;
    constexpr uint32_t STATUS_BUFFER_TOO_SMALL = 0xC0000023;
    constexpr uint32_t STATUS_OBJECT_TYPE_MISMATCH = 0xC0000024;
    constexpr uint32_t STATUS_OBJECT_NAME_NOT_FOUND = 0xC0000034;
    constexpr uint32_t STATUS_OBJECT_NAME_COLLISION = 0xC0000035;
    constexpr uint32_t STATUS_OBJECT_PATH_NOT_FOUND = 0xC000003A;
    constexpr uint32_t STATUS_MUTANT_NOT_OWNED = 0xC0000046;
    constexpr uint32_t STATUS_SEMAPHORE_LIMIT_EXCEEDED = 0xC0000047;
    constexpr uint32_t STATUS_INVALID_INFO_CLASS = 0xC0000003;
    constexpr uint32_t STATUS_INFO_LENGTH_MISMATCH = 0xC0000004;
    constexpr uint32_t STATUS_NOT_A_DIRECTORY = 0xC0000103;
    constexpr uint32_t STATUS_FILE_IS_A_DIRECTORY = 0xC00000BA;

    // Win32 error codes returned by XAM
    constexpr uint32_t ERROR_SUCCESS = 0;
    constexpr uint32_t ERROR_FILE_NOT_FOUND = 2;
    constexpr uint32_t ERROR_ACCESS_DENIED = 5;
    constexpr uint32_t ERROR_INVALID_PARAMETER = 87;
    constexpr uint32_t ERROR_INSUFFICIENT_BUFFER = 122;
    constexpr uint32_t ERROR_NO_MORE_FILES = 18;
    constexpr uint32_t ERROR_IO_PENDING = 997;
    constexpr uint32_t ERROR_DEVICE_NOT_CONNECTED = 1167;
    constexpr uint32_t ERROR_NOT_FOUND = 1168;
    constexpr uint32_t ERROR_NO_SUCH_USER = 1317;
    constexpr uint32_t ERROR_FUNCTION_FAILED = 1627;

    // ------------------------------------------------------- logging
    void Log(const char* fmt, ...);
    // Logs the first few calls of an import, then counts silently.
    void LogImport(const char* name, const char* fmt = nullptr, ...);
    [[noreturn]] void Fatal(const char* fmt, ...);

    // ------------------------------------------------------- time
    uint64_t HostFileTime();          // 100 ns units since 1601 (Xbox system time)
    uint64_t InterruptTime();         // 100 ns units since boot
    // Converts an optional guest LARGE_INTEGER* timeout to milliseconds (UINT64_MAX = infinite).
    uint64_t TimeoutToMs(uint32_t pTimeout);

    // ------------------------------------------------------- startup data
    struct ModuleInfo
    {
        uint32_t ldrEntry;      // guest LDR_DATA_TABLE_ENTRY
        uint32_t xexHeader;     // guest copy of the XEX header
        uint32_t xexHeaderSize;
        uint32_t entryPoint;
        uint32_t imageBase;
        uint32_t imageSize;
        uint32_t tlsRawAddress, tlsRawSize, tlsDataSize, tlsSlotCount;
        uint32_t stackSize;
    };
    extern ModuleInfo g_module;

    std::string GameDirectory();     // host path of the unpacked game
    std::string WritableDirectory(); // host path for cache/saves
}
