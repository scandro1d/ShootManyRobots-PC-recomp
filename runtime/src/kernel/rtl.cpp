// Rtl*: critical sections, strings, SLists, spinlocks, time conversion.
#include "objects.h"
#include "threads.h"
#include "../memory.h"

#include <windows.h>

#include <thread>

using namespace smr;

namespace smr
{
    std::string ReadGuestString(uint32_t addr, size_t maxLen)
    {
        std::string s;
        if (!addr)
            return s;
        for (size_t i = 0; i < maxLen; i++)
        {
            const char c = char(Ld8(addr + uint32_t(i)));
            if (!c)
                break;
            s.push_back(c);
        }
        return s;
    }

    std::u16string ReadGuestWString(uint32_t addr, size_t maxChars)
    {
        std::u16string s;
        if (!addr)
            return s;
        for (size_t i = 0; i < maxChars; i++)
        {
            const char16_t c = char16_t(Ld16(addr + uint32_t(i * 2)));
            if (!c)
                break;
            s.push_back(c);
        }
        return s;
    }

    std::string ReadAnsiString(uint32_t p)
    {
        if (!p)
            return {};
        const uint16_t len = Ld16(p);
        const uint32_t buf = Ld32(p + 4);
        std::string s(len, '\0');
        if (buf)
            memcpy(s.data(), G(buf), len);
        return s;
    }
}

// ================================================================ critical sections
// X_RTL_CRITICAL_SECTION: header (0x10), LockCount @0x10 (-1 = free),
// RecursionCount @0x14, OwningThread @0x18 (KTHREAD*).
static uint32_t CurrentKThread()
{
    GuestThread* t = CurrentThread();
    return t ? t->kthread : 0xFFFFFFFF;
}

static void InitCs(uint32_t cs, uint32_t spin)
{
    St8(cs + 0, DISP_SYNCHRONIZATION_EVENT);
    St8(cs + 1, uint8_t((spin + 255) / 256));
    St32(cs + 4, 0);
    St32(cs + 8, cs + 8);
    St32(cs + 12, cs + 8);
    St32(cs + 0x10, 0xFFFFFFFF);
    St32(cs + 0x14, 0);
    St32(cs + 0x18, 0);
}

static bool TryEnterCs(uint32_t cs, uint32_t me)
{
    if (Ld32(cs + 0x18) == me)
    {
        St32(cs + 0x14, Ld32(cs + 0x14) + 1);
        St32(cs + 0x10, Ld32(cs + 0x10) + 1);
        return true;
    }
    uint32_t expected = __builtin_bswap32(0xFFFFFFFFu);
    if (A32(cs + 0x10).compare_exchange_strong(expected, __builtin_bswap32(0u)))
    {
        St32(cs + 0x18, me);
        St32(cs + 0x14, 1);
        return true;
    }
    return false;
}

SMR_IMPORT(RtlInitializeCriticalSection) { InitCs(Arg32(ctx, 0), 0); Ret(ctx, 0); }
SMR_IMPORT(RtlInitializeCriticalSectionAndSpinCount) { InitCs(Arg32(ctx, 0), Arg32(ctx, 1)); Ret(ctx, STATUS_SUCCESS); }

SMR_IMPORT(RtlEnterCriticalSection)
{
    const uint32_t cs = Arg32(ctx, 0), me = CurrentKThread();
    for (uint32_t spins = 0; !TryEnterCs(cs, me); spins++)
    {
        if (g_shutdown)
            throw ThreadExit{ 0 };
        if (spins < 64)
            _mm_pause();
        else if (spins < 256)
            SwitchToThread();
        else
            Sleep(0);
    }
    Ret(ctx, 0);
}

SMR_IMPORT(RtlTryEnterCriticalSection)
{
    Ret(ctx, TryEnterCs(Arg32(ctx, 0), CurrentKThread()) ? 1 : 0);
}

SMR_IMPORT(RtlLeaveCriticalSection)
{
    const uint32_t cs = Arg32(ctx, 0);
    const uint32_t rec = Ld32(cs + 0x14) - 1;
    St32(cs + 0x14, rec);
    if (rec == 0)
    {
        St32(cs + 0x18, 0);
        A32(cs + 0x10).store(__builtin_bswap32(0xFFFFFFFFu));
    }
    else
    {
        St32(cs + 0x10, Ld32(cs + 0x10) - 1);
    }
    Ret(ctx, 0);
}

// ================================================================ spinlocks
static void SpinAcquire(uint32_t lock)
{
    const uint32_t me = __builtin_bswap32(CurrentKThread());
    for (uint32_t spins = 0;; spins++)
    {
        uint32_t expected = 0;
        if (A32(lock).compare_exchange_weak(expected, me))
            return;
        if (spins > 128) SwitchToThread(); else _mm_pause();
    }
}
static void SpinRelease(uint32_t lock) { A32(lock).store(0); }

SMR_IMPORT(KfAcquireSpinLock) { SpinAcquire(Arg32(ctx, 0)); Ret(ctx, 0); /* old IRQL */ }
SMR_IMPORT(KfReleaseSpinLock) { SpinRelease(Arg32(ctx, 0)); Ret(ctx, 0); }
SMR_IMPORT(KeAcquireSpinLockAtRaisedIrql) { SpinAcquire(Arg32(ctx, 0)); Ret(ctx, 0); }
SMR_IMPORT(KeReleaseSpinLockFromRaisedIrql) { SpinRelease(Arg32(ctx, 0)); Ret(ctx, 0); }
SMR_IMPORT(KeLockL2) { Ret(ctx, 0); }
SMR_IMPORT(KeUnlockL2) { Ret(ctx, 0); }

// ================================================================ SLists
// SLIST_HEADER (8 bytes, big-endian): Next (u32), Depth (u16), Sequence (u16).
// Updated with a 64-bit CAS so it interoperates with recompiled ldarx/stdcx.
SMR_IMPORT(InterlockedPopEntrySList)
{
    const uint32_t head = Arg32(ctx, 0);
    auto& a = A64(head);
    uint64_t oldRaw = a.load();
    for (;;)
    {
        const uint64_t old = __builtin_bswap64(oldRaw);
        const uint32_t first = uint32_t(old >> 32);
        if (!first) { Ret(ctx, 0); return; }
        const uint32_t next = Ld32(first);
        const uint16_t depth = uint16_t(old >> 16), seq = uint16_t(old);
        const uint64_t nu = (uint64_t(next) << 32) | (uint64_t(uint16_t(depth - 1)) << 16) | uint16_t(seq + 1);
        if (a.compare_exchange_weak(oldRaw, __builtin_bswap64(nu)))
        {
            Ret(ctx, first);
            return;
        }
    }
}

SMR_IMPORT(InterlockedFlushSList)
{
    const uint32_t head = Arg32(ctx, 0);
    auto& a = A64(head);
    uint64_t oldRaw = a.load();
    for (;;)
    {
        const uint64_t old = __builtin_bswap64(oldRaw);
        const uint64_t nu = uint16_t(old + 1); // empty, depth 0, sequence + 1
        if (a.compare_exchange_weak(oldRaw, __builtin_bswap64(nu)))
        {
            Ret(ctx, uint32_t(old >> 32));
            return;
        }
    }
}

// ================================================================ strings
SMR_IMPORT(RtlInitAnsiString)
{
    // (PANSI_STRING Dest, PCSZ Source)
    const uint32_t dst = Arg32(ctx, 0), src = Arg32(ctx, 1);
    const size_t len = src ? ReadGuestString(src, 0xFFFE).size() : 0;
    St16(dst + 0, uint16_t(len));
    St16(dst + 2, uint16_t(src ? len + 1 : 0));
    St32(dst + 4, src);
    Ret(ctx, 0);
}

SMR_IMPORT(RtlInitUnicodeString)
{
    const uint32_t dst = Arg32(ctx, 0), src = Arg32(ctx, 1);
    const size_t len = src ? ReadGuestWString(src, 0x7FFE).size() : 0;
    St16(dst + 0, uint16_t(len * 2));
    St16(dst + 2, uint16_t(src ? (len + 1) * 2 : 0));
    St32(dst + 4, src);
    Ret(ctx, 0);
}

SMR_IMPORT(RtlFreeAnsiString)
{
    const uint32_t s = Arg32(ctx, 0);
    if (const uint32_t buf = Ld32(s + 4))
        g_virtualHeap.Free(buf);
    St16(s, 0); St16(s + 2, 0); St32(s + 4, 0);
    Ret(ctx, 0);
}

SMR_IMPORT(RtlUnicodeStringToAnsiString)
{
    // (PANSI_STRING Dest, PUNICODE_STRING Source, BOOLEAN Allocate)
    const uint32_t dst = Arg32(ctx, 0), src = Arg32(ctx, 1);
    const uint16_t bytes = Ld16(src);
    const uint32_t srcBuf = Ld32(src + 4);
    const uint32_t chars = bytes / 2;
    uint32_t buf = Ld32(dst + 4);
    if (Arg32(ctx, 2))
    {
        buf = g_virtualHeap.Alloc(chars + 1, 16);
        St32(dst + 4, buf);
        St16(dst + 2, uint16_t(chars + 1));
    }
    else if (Ld16(dst + 2) < chars + 1)
    {
        Ret(ctx, STATUS_BUFFER_TOO_SMALL);
        return;
    }
    for (uint32_t i = 0; i < chars; i++)
    {
        const uint16_t c = Ld16(srcBuf + i * 2);
        St8(buf + i, c < 0x80 ? uint8_t(c) : '?');
    }
    St8(buf + chars, 0);
    St16(dst, uint16_t(chars));
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(RtlMultiByteToUnicodeN)
{
    // (PWCH Dest, ULONG DestBytes, PULONG ResultBytes, PCSTR Src, ULONG SrcBytes)
    const uint32_t dst = Arg32(ctx, 0), dstBytes = Arg32(ctx, 1), pResult = Arg32(ctx, 2);
    const uint32_t src = Arg32(ctx, 3), srcBytes = Arg32(ctx, 4);
    const uint32_t n = std::min(dstBytes / 2, srcBytes);
    for (uint32_t i = 0; i < n; i++)
        St16(dst + i * 2, Ld8(src + i));
    if (pResult) St32(pResult, n * 2);
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(RtlUnicodeToMultiByteN)
{
    // (PCHAR Dest, ULONG DestBytes, PULONG ResultBytes, PCWCH Src, ULONG SrcBytes)
    const uint32_t dst = Arg32(ctx, 0), dstBytes = Arg32(ctx, 1), pResult = Arg32(ctx, 2);
    const uint32_t src = Arg32(ctx, 3), srcBytes = Arg32(ctx, 4);
    const uint32_t n = std::min(dstBytes, srcBytes / 2);
    for (uint32_t i = 0; i < n; i++)
    {
        const uint16_t c = Ld16(src + i * 2);
        St8(dst + i, c < 0x100 ? uint8_t(c) : '?');
    }
    if (pResult) St32(pResult, n);
    Ret(ctx, STATUS_SUCCESS);
}

// ================================================================ memory helpers
SMR_IMPORT(RtlCompareMemoryUlong)
{
    // (PVOID Source, SIZE_T Length, ULONG Pattern) -> bytes that matched
    const uint32_t src = Arg32(ctx, 0), len = Arg32(ctx, 1), pattern = Arg32(ctx, 2);
    uint32_t i = 0;
    for (; i + 4 <= len; i += 4)
        if (Ld32(src + i) != pattern)
            break;
    Ret(ctx, i);
}

SMR_IMPORT(RtlFillMemoryUlong)
{
    // (PVOID Dest, SIZE_T Length, ULONG Pattern)
    const uint32_t dst = Arg32(ctx, 0), len = Arg32(ctx, 1), pattern = Arg32(ctx, 2);
    for (uint32_t i = 0; i + 4 <= len; i += 4)
        St32(dst + i, pattern);
    Ret(ctx, 0);
}

// ================================================================ time
// TIME_FIELDS: Year, Month, Day, Hour, Minute, Second, Milliseconds, Weekday (u16 each)
SMR_IMPORT(RtlTimeToTimeFields)
{
    const uint64_t t = Ld64(Arg32(ctx, 0));
    const uint32_t out = Arg32(ctx, 1);
    FILETIME ft{ DWORD(t), DWORD(t >> 32) };
    SYSTEMTIME st{};
    FileTimeToSystemTime(&ft, &st);
    St16(out + 0, st.wYear); St16(out + 2, st.wMonth); St16(out + 4, st.wDay);
    St16(out + 6, st.wHour); St16(out + 8, st.wMinute); St16(out + 10, st.wSecond);
    St16(out + 12, st.wMilliseconds); St16(out + 14, st.wDayOfWeek);
    Ret(ctx, 0);
}

SMR_IMPORT(RtlTimeFieldsToTime)
{
    const uint32_t in = Arg32(ctx, 0), pOut = Arg32(ctx, 1);
    SYSTEMTIME st{};
    st.wYear = Ld16(in + 0); st.wMonth = Ld16(in + 2); st.wDay = Ld16(in + 4);
    st.wHour = Ld16(in + 6); st.wMinute = Ld16(in + 8); st.wSecond = Ld16(in + 10);
    st.wMilliseconds = Ld16(in + 12);
    FILETIME ft{};
    if (!SystemTimeToFileTime(&st, &ft)) { Ret(ctx, 0); return; }
    St64(pOut, (uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime);
    Ret(ctx, 1);
}

// ================================================================ errors / exceptions
SMR_IMPORT(RtlNtStatusToDosError)
{
    const uint32_t s = Arg32(ctx, 0);
    uint32_t e;
    switch (s)
    {
    case STATUS_SUCCESS: e = 0; break;
    case STATUS_PENDING: e = ERROR_IO_PENDING; break;
    case STATUS_OBJECT_NAME_NOT_FOUND:
    case STATUS_NO_SUCH_FILE: e = ERROR_FILE_NOT_FOUND; break;
    case STATUS_OBJECT_PATH_NOT_FOUND: e = 3; break;
    case STATUS_ACCESS_DENIED: e = ERROR_ACCESS_DENIED; break;
    case STATUS_INVALID_HANDLE: e = 6; break;
    case STATUS_NO_MEMORY: e = 8; break;
    case STATUS_END_OF_FILE: e = 38; break;
    case STATUS_NO_MORE_FILES: e = ERROR_NO_MORE_FILES; break;
    case STATUS_OBJECT_NAME_COLLISION: e = 183; break;
    case STATUS_INVALID_PARAMETER: e = ERROR_INVALID_PARAMETER; break;
    case STATUS_BUFFER_TOO_SMALL: e = ERROR_INSUFFICIENT_BUFFER; break;
    case STATUS_TIMEOUT: e = 1460; break;
    default: e = (s & 0xFFFF0000) == 0x80070000 ? (s & 0xFFFF) : 317; break;
    }
    Ret(ctx, e);
}

SMR_IMPORT(RtlRaiseException)
{
    const uint32_t rec = Arg32(ctx, 0);
    const uint32_t code = Ld32(rec);
    if (code == 0x406D1388) // MS_VC_EXCEPTION: SetThreadName
    {
        const uint32_t info = Ld32(rec + 0x14 + 0 * 4); // ExceptionInformation[0] = type, [1] = name
        const std::string name = ReadGuestString(Ld32(rec + 0x14 + 4));
        Log("[thread] %u named '%s'", CurrentThreadId(), name.c_str());
        (void)info;
        Ret(ctx, 0);
        return;
    }
    Log("[rtl] RtlRaiseException code %08X at thread %u", code, CurrentThreadId());
    Ret(ctx, 0);
}

SMR_IMPORT(RtlUnwind) { LogImport("RtlUnwind"); Ret(ctx, 0); }
SMR_IMPORT(RtlCaptureContext) { memset(G(Arg32(ctx, 0)), 0, 0x2D0); Ret(ctx, 0); }
SMR_IMPORT(__C_specific_handler) { LogImport("__C_specific_handler"); Ret(ctx, 1); /* ExceptionContinueSearch */ }
