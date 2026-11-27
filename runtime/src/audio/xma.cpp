// XMA decoder hardware (register block at 0x7FEA0000) and its 64-byte contexts.
//
// The title fills a context in memory (input packet buffers, output ring, loop points) and
// writes the kick / lock / clear registers. A kick decodes the context once: input packets
// are turned into 16-bit big-endian PCM in the output ring until it is full or the input
// runs out. Decoding itself is Xenia's XmaContextMaster on FFmpeg's XMA decoder
// (audio/xma_backend.cpp); this file is the register block, context allocation and the
// decoder thread. As in Xenia, a kick waits for its decode, so the title sees the updated
// context as soon as the register write returns.
//
// Register indices follow Xenia's documentation of the hardware.
#include "../kernel/kernel.h"
#include "../kernel/threads.h"
#include "../memory.h"

#include "xenia/memory.h"

#include <windows.h>

#include <bitset>
#include <condition_variable>
#include <mutex>

using namespace smr;

namespace smr::xma
{
    bool SetupContexts(uint32_t count, uint32_t firstGuestPtr, uint32_t contextSize);
    void Allocate(uint32_t i);
    void Release(uint32_t i);
    void Enable(uint32_t i);
    void Disable(uint32_t i);
    void Clear(uint32_t i);
    bool Work(uint32_t i);
}

namespace
{
    constexpr uint32_t kContextCount = 320;
    constexpr uint32_t kContextSize = 64;

    // register indices (dword index within the block)
    constexpr uint32_t REG_CONTEXT_ARRAY_ADDRESS = 0x0600;
    constexpr uint32_t REG_CURRENT_CONTEXT = 0x0606;
    constexpr uint32_t REG_NEXT_CONTEXT = 0x0607;
    constexpr uint32_t REG_KICK = 0x0650; // 10 registers, 32 contexts each
    constexpr uint32_t REG_LOCK = 0x0690;
    constexpr uint32_t REG_CLEAR = 0x06A0;

    uint32_t g_contextArray = 0; // guest address
    bool g_decoderReady = false;
    std::mutex g_allocLock;
    std::bitset<kContextCount> g_allocated;
    std::atomic<uint64_t> g_kicks{ 0 }, g_decodes{ 0 };

    // Register file of the MMIO block. The audio registers are little-endian: the value
    // the CPU stores (as seen by the MMIO handler) is byte-swapped relative to the hardware.
    constexpr uint32_t kRegisterCount = kAudioRegisterSize / 4;
    uint32_t g_regs[kRegisterCount];

    // Kicks are handed to the decoder thread (FFmpeg should not run inside the MMIO
    // exception handler); the writer waits until a decode pass after its kick finished.
    std::mutex g_workLock;
    std::condition_variable g_workCv, g_doneCv;
    uint64_t g_requested = 0, g_completed = 0;

    void DecodePass()
    {
        for (uint32_t i = 0; i < kContextCount; i++)
            if (xma::Work(i))
                g_decodes++;
    }

    void DecoderThread()
    {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        auto lastReport = std::chrono::steady_clock::now();
        std::unique_lock l(g_workLock);
        for (;;)
        {
            g_workCv.wait_for(l, std::chrono::milliseconds(100),
                              [] { return g_requested != g_completed || g_shutdown.load(); });
            if (g_shutdown)
                return;
            const uint64_t ticket = g_requested;
            l.unlock();
            DecodePass();
            l.lock();
            g_completed = ticket;
            g_doneCv.notify_all();

            const auto now = std::chrono::steady_clock::now();
            if (now - lastReport >= std::chrono::seconds(30))
            {
                Log("[xma] %llu kicks, %llu decodes", (unsigned long long)g_kicks.load(),
                    (unsigned long long)g_decodes.load());
                lastReport = now;
            }
        }
    }

    void KickAndWait()
    {
        std::unique_lock l(g_workLock);
        const uint64_t ticket = ++g_requested;
        g_workCv.notify_one();
        // The timeout only guards against a stuck decoder; a pass normally takes well under 1 ms.
        g_doneCv.wait_for(l, std::chrono::milliseconds(250), [&] { return g_completed >= ticket || g_shutdown.load(); });
    }

    template <typename F> void ForEachBit(uint32_t reg, uint32_t base, uint32_t value, F f)
    {
        const uint32_t first = (reg - base) * 32;
        while (value)
        {
            const uint32_t i = first + __builtin_ctz(value);
            if (i < kContextCount)
                f(i);
            value &= value - 1;
        }
    }

    uint32_t ReadRegister(void*, void*, uint32_t addr)
    {
        const uint32_t r = (addr & 0xFFFF) / 4;
        if (r == REG_CURRENT_CONTEXT)
        {
            // A rotating "context being processed" index, so the title never sees a stuck context.
            g_regs[REG_CURRENT_CONTEXT] = g_regs[REG_NEXT_CONTEXT];
            g_regs[REG_NEXT_CONTEXT] = (g_regs[REG_NEXT_CONTEXT] + 1) % kContextCount;
        }
        return __builtin_bswap32(g_regs[r]);
    }

    void WriteRegister(void*, void*, uint32_t addr, uint32_t value)
    {
        const uint32_t r = (addr & 0xFFFF) / 4;
        value = __builtin_bswap32(value);
        g_regs[r] = value;
        if (!g_decoderReady)
            return;
        if (r >= REG_KICK && r < REG_KICK + kContextCount / 32)
        {
            ForEachBit(r, REG_KICK, value, [](uint32_t i) { xma::Enable(i); });
            g_kicks++;
            KickAndWait();
        }
        else if (r >= REG_LOCK && r < REG_LOCK + kContextCount / 32)
            ForEachBit(r, REG_LOCK, value, [](uint32_t i) { xma::Disable(i); });
        else if (r >= REG_CLEAR && r < REG_CLEAR + kContextCount / 32)
            ForEachBit(r, REG_CLEAR, value, [](uint32_t i) { xma::Clear(i); });
    }

    uint32_t ContextAddress(uint32_t index) { return g_contextArray + index * kContextSize; }
}

namespace smr
{
    void InitializeXma()
    {
        g_contextArray = g_physicalHeap.Alloc(kContextCount * kContextSize, 0x100);
        memset(G(g_contextArray), 0, kContextCount * kContextSize);
        g_regs[REG_CONTEXT_ARRAY_ADDRESS] = g_contextArray & 0x1FFFFFFF;
        g_regs[REG_NEXT_CONTEXT] = 1;
        g_decoderReady = xma::SetupContexts(kContextCount, g_contextArray, kContextSize);
        // The decoder's registers are an MMIO range: accesses fault and reach the callbacks.
        g_memory->AddVirtualMappedRange(kAudioRegisterBase, 0xFFFF0000, 0x0000FFFF, nullptr, ReadRegister, WriteRegister);
        if (g_decoderReady)
            std::thread(DecoderThread).detach();
        Log("[xma] %u contexts at %08X, decoder %s", kContextCount, g_contextArray,
            g_decoderReady ? "ready (FFmpeg)" : "unavailable (silent)");
    }
}

// ================================================================ imports
SMR_IMPORT(XMACreateContext)
{
    // (PDWORD ContextOut)
    std::lock_guard l(g_allocLock);
    for (uint32_t i = 0; i < kContextCount; i++)
    {
        if (g_allocated[i])
            continue;
        g_allocated[i] = true;
        const uint32_t c = ContextAddress(i);
        memset(G(c), 0, kContextSize);
        if (g_decoderReady)
            xma::Allocate(i);
        if (Arg32(ctx, 0)) St32(Arg32(ctx, 0), c);
        Ret(ctx, STATUS_SUCCESS);
        return;
    }
    Ret(ctx, STATUS_NO_MEMORY);
}

SMR_IMPORT(XMAReleaseContext)
{
    const uint32_t c = Arg32(ctx, 0);
    if (c >= g_contextArray && c < g_contextArray + kContextCount * kContextSize)
    {
        const uint32_t i = (c - g_contextArray) / kContextSize;
        std::lock_guard l(g_allocLock);
        if (g_decoderReady)
            xma::Release(i);
        g_allocated[i] = false;
    }
    Ret(ctx, 0);
}
