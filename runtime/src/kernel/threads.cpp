#include "threads.h"
#include "../memory.h"

#include <windows.h>

#include <bitset>
#include <unordered_map>

namespace smr
{
    std::atomic<bool> g_shutdown{ false };

    static std::mutex g_threadLock;
    static std::unordered_map<uint32_t, std::shared_ptr<GuestThread>> g_threads;
    static std::atomic<uint32_t> g_nextThreadId{ 1 };
    static thread_local GuestThread* t_current = nullptr;
    constexpr uint32_t kDefaultMxcsr = 0x1F80;

    // Per-thread host resume events (indexed by thread id).
    static std::unordered_map<uint32_t, HANDLE> g_resumeEvents;

    static std::mutex g_tlsLock;
    static std::bitset<kTlsSlots> g_tlsUsed;

    GuestThread::~GuestThread() { delete ctx; }

    GuestThread* CurrentThread() { return t_current; }
    uint32_t CurrentThreadId() { return t_current ? t_current->id : 0; }

    std::shared_ptr<GuestThread> FindThreadById(uint32_t id)
    {
        std::lock_guard l(g_threadLock);
        auto it = g_threads.find(id);
        return it == g_threads.end() ? nullptr : it->second;
    }

    std::shared_ptr<GuestThread> FindThreadByKThread(uint32_t kthread)
    {
        std::lock_guard l(g_threadLock);
        for (auto& [id, t] : g_threads)
            if (t->kthread == kthread)
                return t;
        return nullptr;
    }

    void GuestCall(PPCContext& ctx, uint32_t address)
    {
        PPCFunc* fn = PPC_LOOKUP_FUNC(g_base, address);
        if (!fn)
            Fatal("Call to guest address %08X, which is not a recompiled function", address);
        fn(ctx, g_base);
    }

    static uint32_t TlsStaticSize() { return (g_module.tlsDataSize + 15) & ~15u; }
    static uint32_t TlsSlotAddress(GuestThread& t, uint32_t index) { return t.tlsBlock + TlsStaticSize() + index * 4; }

    // X_KPCR / X_KTHREAD: only the fields compiled code reads directly matter.
    static void SetupThreadBlocks(GuestThread& t)
    {
        t.pcr = AllocKernelObject(0x1000);
        t.kthread = AllocKernelObject(0x800);
        t.tlsBlock = AllocKernelObject(TlsStaticSize() + kTlsSlots * 4);

        // Static TLS: copy the template (.tls raw data), the rest is zero-filled.
        if (g_module.tlsRawSize)
            memcpy(G(t.tlsBlock), G(g_module.tlsRawAddress), g_module.tlsRawSize);

        const uint32_t stackTop = t.stackBase + t.stackSize;
        St32(t.pcr + 0x000, t.tlsBlock);     // TlsData
        St32(t.pcr + 0x030, t.pcr);          // self
        St32(t.pcr + 0x070, stackTop);       // stack base
        St32(t.pcr + 0x074, t.stackBase);    // stack limit
        St32(t.pcr + 0x100, t.kthread);      // Prcb.CurrentThread
        St8(t.pcr + 0x10C, 0);               // current processor

        St8(t.kthread + 0x00, DISP_THREAD);  // dispatcher header
        St32(t.kthread + 0x08, t.kthread + 0x08);
        St32(t.kthread + 0x0C, t.kthread + 0x08);
        St32(t.kthread + 0x5C, stackTop);
        St32(t.kthread + 0x60, t.stackBase);
        St32(t.kthread + 0x68, t.tlsBlock);
        St32(t.kthread + 0x14C, t.id);
    }

    static DWORD WINAPI ThreadProc(void* param)
    {
        auto self = static_cast<GuestThread*>(param)->shared_from_this();
        auto* t = static_cast<GuestThread*>(self.get());
        t_current = t;

        HANDLE resume;
        {
            std::lock_guard l(g_threadLock);
            resume = g_resumeEvents[t->id];
        }
        WaitForSingleObject(resume, INFINITE);

        PPCContext& ctx = *t->ctx;
        _mm_setcsr(ctx.fpscr.csr);
        try
        {
            if (t->xapiStartup)
            {
                // XapiThreadStartup(StartAddress, StartContext)
                ctx.r3.u64 = t->startAddress;
                ctx.r4.u64 = t->startContext;
                GuestCall(ctx, t->xapiStartup);
            }
            else
            {
                ctx.r3.u64 = t->startContext;
                GuestCall(ctx, t->startAddress);
            }
            t->exitCode = ctx.r3.u32;
        }
        catch (const ThreadExit& e)
        {
            t->exitCode = e.code;
        }

        {
            std::lock_guard l(g_dispatchLock);
            t->exited = true;
            St32(t->kthread + 4, 1); // signal the dispatcher header
            NotifyDispatchersLocked();
        }
        Log("[thread] %u exited with code %u", t->id, t->exitCode);
        if (t->isMain)
            smr::ExitProcess(t->exitCode);
        return 0;
    }

    std::shared_ptr<GuestThread> CreateGuestThread(uint32_t startAddress, uint32_t startContext,
                                                   uint32_t xapiStartup, uint32_t stackSize,
                                                   bool suspended, bool isMain)
    {
        auto t = std::make_shared<GuestThread>();
        t->id = g_nextThreadId++;
        t->startAddress = startAddress;
        t->startContext = startContext;
        t->xapiStartup = xapiStartup;
        t->isMain = isMain;
        t->stackSize = (std::max<uint32_t>(stackSize, 0x40000) + 0xFFFF) & ~0xFFFFu;
        t->stackBase = g_virtualHeap.Alloc(t->stackSize, 0x10000);
        if (!t->stackBase)
            Fatal("Out of guest memory for a thread stack");
        SetupThreadBlocks(*t);

        t->ctx = new PPCContext{};
        t->ctx->r1.u64 = t->stackBase + t->stackSize - 0x100;
        t->ctx->r13.u64 = t->pcr;
        // The generated code writes this cached value straight into MXCSR: start from the
        // host default (all FP exceptions masked, round-to-nearest), never from zero.
        t->ctx->fpscr.csr = kDefaultMxcsr;
        t->suspendCount = suspended ? 1 : 0;

        HANDLE resume = CreateEventW(nullptr, TRUE, suspended ? FALSE : TRUE, nullptr);
        {
            std::lock_guard l(g_threadLock);
            g_threads[t->id] = t;
            g_resumeEvents[t->id] = resume;
        }
        RegisterGuestObject(t->kthread, t);

        // Recompiled functions use big host frames; give every guest thread a large host stack.
        HANDLE h = CreateThread(nullptr, 64 * 1024 * 1024, ThreadProc, t.get(), STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        if (!h)
            Fatal("CreateThread failed (%lu)", GetLastError());
        ::CloseHandle(h);
        Log("[thread] created %u start=%08X ctx=%08X xapi=%08X stack=%X%s", t->id, startAddress, startContext,
            xapiStartup, t->stackSize, suspended ? " (suspended)" : "");
        return t;
    }

    struct SystemThreadStart
    {
        std::shared_ptr<GuestThread> thread;
        void (*body)(GuestThread&);
    };

    static DWORD WINAPI SystemThreadProc(void* param)
    {
        std::unique_ptr<SystemThreadStart> start(static_cast<SystemThreadStart*>(param));
        t_current = start->thread.get();
        _mm_setcsr(start->thread->ctx->fpscr.csr);
        try
        {
            start->body(*start->thread);
        }
        catch (const ThreadExit&)
        {
        }
        return 0;
    }

    std::shared_ptr<GuestThread> CreateSystemThread(const char* name, void (*body)(GuestThread& self))
    {
        auto t = std::make_shared<GuestThread>();
        t->id = g_nextThreadId++;
        t->stackSize = 0x40000;
        t->stackBase = g_virtualHeap.Alloc(t->stackSize, 0x10000);
        if (!t->stackBase)
            Fatal("Out of guest memory for a system thread stack");
        SetupThreadBlocks(*t);
        St8(t->pcr + 0x10C, 2); // interrupts are delivered on hardware thread 2
        t->ctx = new PPCContext{};
        t->ctx->r1.u64 = t->stackBase + t->stackSize - 0x100;
        t->ctx->r13.u64 = t->pcr;
        t->ctx->fpscr.csr = kDefaultMxcsr;
        {
            std::lock_guard l(g_threadLock);
            g_threads[t->id] = t;
        }
        RegisterGuestObject(t->kthread, t);
        HANDLE h = CreateThread(nullptr, 64 * 1024 * 1024, SystemThreadProc, new SystemThreadStart{ t, body },
                                STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        if (!h)
            Fatal("CreateThread failed (%lu)", GetLastError());
        ::CloseHandle(h);
        Log("[thread] system thread %u '%s'", t->id, name);
        return t;
    }

    // Debug aid: where is every guest thread right now? (racy reads; diagnostics only)
    void DumpThreadStates()
    {
        std::lock_guard l(g_threadLock);
        for (auto& [id, t] : g_threads)
        {
            if (t->exited || !t->ctx)
                continue;
            const PPCContext& c = *t->ctx;
            Log("[threads] %u: lr=%08llX r1=%08X r3=%08X r4=%08X r11=%08X r30=%08X r31=%08X suspend=%d", id,
                (unsigned long long)c.lr, c.r1.u32, c.r3.u32, c.r4.u32, c.r11.u32, c.r30.u32, c.r31.u32, t->suspendCount);
        }
    }

    void ResumeGuestThread(GuestThread& t)
    {
        std::lock_guard l(g_threadLock);
        SetEvent(g_resumeEvents[t.id]);
    }

    void QueueApc(GuestThread& t, const Apc& apc)
    {
        {
            std::lock_guard l(t.apcMutex);
            t.apcs.push_back(apc);
        }
        // Wake alertable waiters.
        std::lock_guard dl(g_dispatchLock);
        NotifyDispatchersLocked();
    }

    bool DeliverApcs()
    {
        GuestThread* t = CurrentThread();
        if (!t)
            return false;
        bool any = false;
        for (;;)
        {
            Apc apc;
            {
                std::lock_guard l(t->apcMutex);
                if (t->apcs.empty())
                    break;
                apc = t->apcs.front();
                t->apcs.pop_front();
            }
            any = true;
            PPCContext saved = *t->ctx;
            PPCContext& ctx = *t->ctx;
            uint32_t normalRoutine = apc.normalRoutine, normalContext = apc.normalContext;
            uint32_t arg1 = apc.arg1, arg2 = apc.arg2;
            if (apc.kernelRoutine)
            {
                // KernelRoutine(Apc, &NormalRoutine, &NormalContext, &Arg1, &Arg2): scratch below the stack pointer.
                const uint32_t scratch = (ctx.r1.u32 - 0x80) & ~0xFu;
                St32(scratch + 0, normalRoutine);
                St32(scratch + 4, normalContext);
                St32(scratch + 8, arg1);
                St32(scratch + 12, arg2);
                ctx.r1.u64 = scratch - 0x100;
                ctx.r3.u64 = apc.guestApc;
                ctx.r4.u64 = scratch + 0;
                ctx.r5.u64 = scratch + 4;
                ctx.r6.u64 = scratch + 8;
                ctx.r7.u64 = scratch + 12;
                GuestCall(ctx, apc.kernelRoutine);
                normalRoutine = Ld32(scratch + 0);
                normalContext = Ld32(scratch + 4);
                arg1 = Ld32(scratch + 8);
                arg2 = Ld32(scratch + 12);
                ctx = saved;
            }
            if (normalRoutine)
            {
                ctx.r3.u64 = normalContext;
                ctx.r4.u64 = arg1;
                ctx.r5.u64 = arg2;
                GuestCall(ctx, normalRoutine);
            }
            if (apc.guestApc)
                St8(apc.guestApc + 0x2B, 0); // no longer inserted
            ctx = saved;
        }
        return any;
    }

    [[noreturn]] void ExitProcess(uint32_t code)
    {
        g_shutdown = true;
        Log("[process] exit requested with code %u", code);
        fflush(nullptr);
        TerminateProcess(GetCurrentProcess(), code);
        for (;;) {}
    }
}

using namespace smr;

// ================================================================ imports
SMR_IMPORT(ExCreateThread)
{
    // (PHANDLE, DWORD StackSize, LPDWORD ThreadId, PVOID XapiThreadStartup, PVOID StartAddress,
    //  PVOID StartContext, DWORD CreationFlags)
    const uint32_t flags = Arg32(ctx, 6);
    uint32_t stack = Arg32(ctx, 1);
    if (!stack)
        stack = g_module.stackSize;
    auto t = CreateGuestThread(Arg32(ctx, 4), Arg32(ctx, 5), Arg32(ctx, 3), stack, (flags & 1) != 0);
    if (Arg32(ctx, 0)) St32(Arg32(ctx, 0), CreateHandle(t));
    if (Arg32(ctx, 2)) St32(Arg32(ctx, 2), t->id);
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(ExTerminateThread)
{
    throw ThreadExit{ Arg32(ctx, 0) };
}

SMR_IMPORT(NtResumeThread)
{
    // (HANDLE, PULONG SuspendCount)
    auto t = LookupHandleAs<GuestThread>(Arg32(ctx, 0));
    if (!t) { Ret(ctx, STATUS_INVALID_HANDLE); return; }
    int32_t prev;
    {
        std::lock_guard l(g_dispatchLock);
        prev = t->suspendCount;
        if (t->suspendCount > 0 && --t->suspendCount == 0)
            ResumeGuestThread(*t);
    }
    if (Arg32(ctx, 1)) St32(Arg32(ctx, 1), uint32_t(prev));
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(NtSuspendThread)
{
    // Suspending a running host thread safely is not possible here; only count it.
    auto t = LookupHandleAs<GuestThread>(Arg32(ctx, 0));
    if (!t) { Ret(ctx, STATUS_INVALID_HANDLE); return; }
    LogImport("NtSuspendThread", "thread %u (ignored while running)", t->id);
    if (Arg32(ctx, 1)) St32(Arg32(ctx, 1), uint32_t(t->suspendCount));
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(KeDelayExecutionThread)
{
    // (KPROCESSOR_MODE, BOOLEAN Alertable, PLARGE_INTEGER Interval)
    const uint64_t ms = TimeoutToMs(Arg32(ctx, 2));
    if (Arg32(ctx, 1))
    {
        // Alertable: wait on nothing so APCs can interrupt.
        Ret(ctx, WaitForObjects({}, false, ms, true) == STATUS_USER_APC ? STATUS_USER_APC : STATUS_SUCCESS);
        return;
    }
    if (ms == 0)
        SwitchToThread();
    else
        Sleep(DWORD(std::min<uint64_t>(ms, INFINITE - 1)));
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(NtYieldExecution)
{
    SwitchToThread();
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(KeQueryBasePriorityThread)
{
    auto t = FindThreadByKThread(Arg32(ctx, 0));
    Ret(ctx, t ? uint32_t(t->priority) : 0);
}

SMR_IMPORT(KeSetBasePriorityThread)
{
    // (PKTHREAD, LONG Increment) -> old priority
    auto t = FindThreadByKThread(Arg32(ctx, 0));
    if (!t) { Ret(ctx, 0); return; }
    const int32_t old = t->priority;
    t->priority = int32_t(Arg32(ctx, 1));
    Ret(ctx, uint32_t(old));
}

SMR_IMPORT(KeSetAffinityThread)
{
    // (PKTHREAD, KAFFINITY, PKAFFINITY Previous)
    auto t = FindThreadByKThread(Arg32(ctx, 0));
    if (t)
    {
        if (Arg32(ctx, 2)) St32(Arg32(ctx, 2), t->affinity);
        t->affinity = Arg32(ctx, 1);
    }
    Ret(ctx, STATUS_SUCCESS);
}

// -------------------------------------------------------------- TLS
SMR_IMPORT(KeTlsAlloc)
{
    std::lock_guard l(g_tlsLock);
    for (uint32_t i = 0; i < kTlsSlots; i++)
        if (!g_tlsUsed[i]) { g_tlsUsed[i] = true; Ret(ctx, i); return; }
    Ret(ctx, 0xFFFFFFFF);
}

SMR_IMPORT(KeTlsFree)
{
    const uint32_t i = Arg32(ctx, 0);
    std::lock_guard l(g_tlsLock);
    if (i < kTlsSlots) g_tlsUsed[i] = false;
    Ret(ctx, 1);
}

SMR_IMPORT(KeTlsGetValue)
{
    const uint32_t i = Arg32(ctx, 0);
    GuestThread* t = CurrentThread();
    Ret(ctx, (t && i < kTlsSlots) ? Ld32(TlsSlotAddress(*t, i)) : 0);
}

SMR_IMPORT(KeTlsSetValue)
{
    const uint32_t i = Arg32(ctx, 0);
    GuestThread* t = CurrentThread();
    if (!t || i >= kTlsSlots) { Ret(ctx, 0); return; }
    St32(TlsSlotAddress(*t, i), Arg32(ctx, 1));
    Ret(ctx, 1);
}

// -------------------------------------------------------------- APC / DPC
// X_KAPC layout (Xenia): thread @0x04, kernel_routine @0x10, rundown @0x14,
// normal_routine @0x18, normal_context @0x1C, arg1 @0x20, arg2 @0x24, inserted @0x2B.
SMR_IMPORT(KeInitializeApc)
{
    // (PKAPC, PKTHREAD, KernelRoutine, RundownRoutine, NormalRoutine, KPROCESSOR_MODE, NormalContext)
    const uint32_t apc = Arg32(ctx, 0);
    memset(G(apc), 0, 0x28 + 4);
    St8(apc + 0, 0x12); // ApcObject
    St32(apc + 0x04, Arg32(ctx, 1));
    St32(apc + 0x10, Arg32(ctx, 2));
    St32(apc + 0x14, Arg32(ctx, 3));
    St32(apc + 0x18, Arg32(ctx, 4));
    St8(apc + 0x02, uint8_t(Arg32(ctx, 5)));
    St32(apc + 0x1C, Arg32(ctx, 6));
    Ret(ctx, 0);
}

SMR_IMPORT(KeInsertQueueApc)
{
    // (PKAPC, PVOID Arg1, PVOID Arg2, KPRIORITY) -> BOOLEAN
    const uint32_t apc = Arg32(ctx, 0);
    if (Ld8(apc + 0x2B)) { Ret(ctx, 0); return; }
    auto t = FindThreadByKThread(Ld32(apc + 0x04));
    if (!t) { Ret(ctx, 0); return; }
    St32(apc + 0x20, Arg32(ctx, 1));
    St32(apc + 0x24, Arg32(ctx, 2));
    St8(apc + 0x2B, 1);
    QueueApc(*t, Apc{ Ld32(apc + 0x18), Ld32(apc + 0x1C), Arg32(ctx, 1), Arg32(ctx, 2), Ld32(apc + 0x10), apc });
    Ret(ctx, 1);
}

SMR_IMPORT(KiApcNormalRoutineNop) { Ret(ctx, 0); }

// KDPC: routine @0x0C, context @0x10, arg1 @0x14, arg2 @0x18
SMR_IMPORT(KeInitializeDpc)
{
    // (PKDPC, DeferredRoutine, DeferredContext)
    const uint32_t dpc = Arg32(ctx, 0);
    memset(G(dpc), 0, 0x1C);
    St16(dpc + 0, 0x13); // DpcObject
    St32(dpc + 0x0C, Arg32(ctx, 1));
    St32(dpc + 0x10, Arg32(ctx, 2));
    Ret(ctx, 0);
}

SMR_IMPORT(KeInsertQueueDpc)
{
    // (PKDPC, Arg1, Arg2) -> BOOLEAN. Runs the routine immediately on this thread.
    const uint32_t dpc = Arg32(ctx, 0);
    const uint32_t routine = Ld32(dpc + 0x0C);
    LogImport("KeInsertQueueDpc", "routine %08X", routine);
    if (!routine) { Ret(ctx, 0); return; }
    PPCContext saved = ctx;
    ctx.r3.u64 = dpc;
    ctx.r4.u64 = Ld32(dpc + 0x10);
    ctx.r5.u64 = saved.r4.u32;
    ctx.r6.u64 = saved.r5.u32;
    ctx.r1.u64 = (saved.r1.u32 - 0x200) & ~0xFu;
    GuestCall(ctx, routine);
    ctx = saved;
    Ret(ctx, 1);
}

// -------------------------------------------------------------- misc thread state
static std::atomic<uint32_t> g_processType{ 1 }; // X_PROCTYPE_TITLE

SMR_IMPORT(KeGetCurrentProcessType) { Ret(ctx, g_processType.load()); }
SMR_IMPORT(KeSetCurrentProcessType) { g_processType = Arg32(ctx, 0); Ret(ctx, 0); }
SMR_IMPORT(KeEnableFpuExceptions) { Ret(ctx, 0); }
SMR_IMPORT(KeEnterCriticalRegion) { Ret(ctx, 0); }
SMR_IMPORT(KeLeaveCriticalRegion) { DeliverApcs(); Ret(ctx, 0); }
