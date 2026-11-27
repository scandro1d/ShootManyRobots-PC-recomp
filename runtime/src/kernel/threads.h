// Guest threads. Each guest thread runs on its own host thread with its own PPCContext.
#pragma once
#include "objects.h"

#include <deque>

namespace smr
{
    struct Apc
    {
        uint32_t normalRoutine, normalContext, arg1, arg2;
        uint32_t kernelRoutine, guestApc; // guestApc: KAPC struct (0 for host-queued APCs)
    };

    struct GuestThread : KObject
    {
        GuestThread() : KObject(ObjType::Thread) {}
        ~GuestThread() override;

        uint32_t id = 0;
        uint32_t kthread = 0;      // guest X_KTHREAD
        uint32_t pcr = 0;          // guest X_KPCR, r13 points here
        uint32_t stackBase = 0;    // lowest address
        uint32_t stackSize = 0;
        uint32_t tlsBlock = 0;     // static TLS followed by dynamic KeTls slots
        uint32_t startAddress = 0, startContext = 0, xapiStartup = 0;
        int32_t priority = 0;
        uint32_t affinity = 0;
        uint32_t exitCode = 0;
        bool exited = false;
        int32_t suspendCount = 0;  // protected by g_dispatchLock
        bool isMain = false;

        PPCContext* ctx = nullptr; // host-owned, 64-byte aligned

        std::mutex apcMutex;
        std::deque<Apc> apcs;
        bool HasApcs() { std::lock_guard l(apcMutex); return !apcs.empty(); }

        bool IsSignaled(uint32_t) override { return exited; }
        uint8_t DispatchType() const override { return DISP_THREAD; }
    };

    // Thrown to unwind a guest thread (ExTerminateThread / process exit).
    struct ThreadExit { uint32_t code; };

    GuestThread* CurrentThread();       // nullptr on non-guest host threads
    uint32_t CurrentThreadId();
    std::shared_ptr<GuestThread> FindThreadById(uint32_t id);
    std::shared_ptr<GuestThread> FindThreadByKThread(uint32_t kthread);

    std::shared_ptr<GuestThread> CreateGuestThread(uint32_t startAddress, uint32_t startContext,
                                                   uint32_t xapiStartup, uint32_t stackSize,
                                                   bool suspended, bool isMain = false);
    void ResumeGuestThread(GuestThread& t);
    void DumpThreadStates();

    // A guest-context thread whose body is host code (e.g. the GPU interrupt thread):
    // it has its own PPCContext, stack, PCR and TLS so it can call guest functions.
    std::shared_ptr<GuestThread> CreateSystemThread(const char* name, void (*body)(GuestThread& self));

    // Runs any queued APCs on the current thread; returns true if any ran.
    bool DeliverApcs();
    void QueueApc(GuestThread& t, const Apc& apc);

    // Number of dynamic KeTls slots per thread.
    constexpr uint32_t kTlsSlots = 64;

    // Process-wide shutdown: every guest thread exits at its next kernel call.
    extern std::atomic<bool> g_shutdown;
    [[noreturn]] void ExitProcess(uint32_t code);
}
