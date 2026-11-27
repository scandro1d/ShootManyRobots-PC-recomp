#include <mutex>
#include <vector>
#include <algorithm>
#include <map>
#include <thread>
#include "objects.h"
#include "threads.h"
#include "../memory.h"

#include <chrono>
#include <unordered_map>

namespace smr
{
    std::mutex g_dispatchLock;
    static std::condition_variable g_dispatchCv;

    void NotifyDispatchersLocked() { g_dispatchCv.notify_all(); }

    static uint64_t SteadyMs()
    {
        using namespace std::chrono;
        return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    }

    // ------------------------------------------------------------ guest headers
    static void WriteHeader(uint32_t p, uint8_t type, uint32_t signal)
    {
        St8(p + 0, type);
        St8(p + 1, 0);
        St8(p + 2, 0);
        St8(p + 3, 0);
        St32(p + 4, signal);
        St32(p + 8, p + 8);  // empty wait list (Flink = Blink = &list)
        St32(p + 12, p + 8);
    }

    void Event::InitGuestHeader() { WriteHeader(guestPtr, DispatchType(), state ? 1 : 0); }

    void Semaphore::InitGuestHeader()
    {
        WriteHeader(guestPtr, DISP_SEMAPHORE, uint32_t(count));
        St32(guestPtr + 0x10, uint32_t(limit));
    }

    void Timer::Update()
    {
        if (!armed || SteadyMs() < dueMs)
            return;
        signaled = true;
        if (apcRoutine && apcThread)
        {
            if (auto t = FindThreadById(apcThread))
                QueueApc(*t, Apc{ apcRoutine, apcContext, 0, 0, 0, 0 });
        }
        if (periodMs)
            dueMs += periodMs;
        else
            armed = false;
    }

    // ------------------------------------------------------------ handles
    static std::mutex g_handleLock;
    static std::unordered_map<uint32_t, std::shared_ptr<KObject>> g_handles;
    static uint32_t g_nextHandle = 0xF8000004;

    static std::unordered_map<uint32_t, std::shared_ptr<KObject>> g_guestObjects;

    uint32_t CreateHandle(std::shared_ptr<KObject> obj)
    {
        std::lock_guard l(g_handleLock);
        uint32_t h = g_nextHandle;
        g_nextHandle += 4;
        g_handles.emplace(h, std::move(obj));
        return h;
    }

    std::shared_ptr<KObject> LookupHandle(uint32_t handle)
    {
        if (handle == 0xFFFFFFFE) // NtCurrentThread()
        {
            if (auto* t = CurrentThread())
                return t->shared_from_this();
            return nullptr;
        }
        std::lock_guard l(g_handleLock);
        auto it = g_handles.find(handle);
        return it == g_handles.end() ? nullptr : it->second;
    }

    bool CloseHandle(uint32_t handle)
    {
        std::lock_guard l(g_handleLock);
        return g_handles.erase(handle) != 0;
    }

    uint32_t DuplicateHandle(uint32_t handle)
    {
        auto obj = LookupHandle(handle);
        return obj ? CreateHandle(obj) : 0;
    }

    void RegisterGuestObject(uint32_t guestPtr, const std::shared_ptr<KObject>& obj)
    {
        std::lock_guard l(g_handleLock);
        g_guestObjects[guestPtr] = obj;
    }

    std::shared_ptr<KObject> ObjectFromGuest(uint32_t guestPtr)
    {
        if (!guestPtr)
            return nullptr;
        const uint8_t type = Ld8(guestPtr);
        std::lock_guard l(g_handleLock);
        auto it = g_guestObjects.find(guestPtr);
        if (it != g_guestObjects.end())
        {
            // Stack/heap objects get reused: drop a stale mapping if the type changed.
            if (it->second->DispatchType() == type || it->second->type == ObjType::Thread)
                return it->second;
            g_guestObjects.erase(it);
        }

        std::shared_ptr<KObject> obj;
        switch (type)
        {
        case DISP_NOTIFICATION_EVENT:
        case DISP_SYNCHRONIZATION_EVENT:
            obj = std::make_shared<Event>(type == DISP_NOTIFICATION_EVENT, false);
            break;
        case DISP_SEMAPHORE:
            obj = std::make_shared<Semaphore>(0, 0);
            break;
        case DISP_MUTANT:
            obj = std::make_shared<Mutant>();
            break;
        case DISP_NOTIFICATION_TIMER:
        case DISP_SYNCHRONIZATION_TIMER:
            obj = std::make_shared<Timer>(type == DISP_NOTIFICATION_TIMER);
            break;
        default:
            Log("[obj] guest object %08X has unsupported dispatcher type %u", guestPtr, type);
            obj = std::make_shared<Event>(true, false); // something waitable
            obj->guestPtr = 0;
            g_guestObjects[guestPtr] = obj;
            return obj;
        }
        obj->guestPtr = guestPtr; // state lives in the guest header from now on
        g_guestObjects[guestPtr] = obj;
        return obj;
    }

    uint32_t GuestObjectFor(const std::shared_ptr<KObject>& obj)
    {
        if (!obj)
            return 0;
        std::lock_guard dl(g_dispatchLock);
        if (!obj->guestPtr)
        {
            obj->guestPtr = AllocKernelObject(obj->GuestObjectSize());
            if (obj->DispatchType() != 0xFF)
            {
                WriteHeader(obj->guestPtr, obj->DispatchType(), 0);
                obj->InitGuestHeader();
            }
            RegisterGuestObject(obj->guestPtr, obj);
        }
        return obj->guestPtr;
    }

    // ------------------------------------------------------------ waits
    uint32_t WaitForObjects(const std::vector<std::shared_ptr<KObject>>& objects, bool waitAll,
                            uint64_t timeoutMs, bool alertable)
    {
        GuestThread* self = CurrentThread();
        const uint32_t tid = CurrentThreadId();
        const uint64_t start = SteadyMs();
        const uint64_t deadline = timeoutMs == UINT64_MAX ? UINT64_MAX : start + timeoutMs;

        for (;;)
        {
            if (g_shutdown)
                throw ThreadExit{ 0 };

            if (alertable && self && self->HasApcs())
            {
                DeliverApcs();
                return STATUS_USER_APC;
            }

            std::unique_lock lk(g_dispatchLock);
            if (waitAll)
            {
                bool all = true;
                for (auto& o : objects)
                    all = all && o && o->IsSignaled(tid);
                if (all)
                {
                    for (auto& o : objects)
                        o->Acquire(tid);
                    return STATUS_WAIT_0;
                }
            }
            else
            {
                for (size_t i = 0; i < objects.size(); i++)
                {
                    if (objects[i] && objects[i]->IsSignaled(tid))
                    {
                        objects[i]->Acquire(tid);
                        return STATUS_WAIT_0 + uint32_t(i);
                    }
                }
            }

            const uint64_t now = SteadyMs();
            if (now >= deadline)
                return STATUS_TIMEOUT;

            // Wake for the earliest of: our deadline, any timer firing, or a poll
            // interval (guest code may change object state without calling us).
            uint64_t wake = std::min<uint64_t>(deadline, now + 10);
            for (auto& o : objects)
                if (o)
                    wake = std::min(wake, o->NextDeadlineMs());
            const uint64_t waitMs = wake > now ? wake - now : 0;
            g_dispatchCv.wait_for(lk, std::chrono::milliseconds(waitMs));
        }
    }
}

using namespace smr;

// ================================================================ imports
static uint32_t WaitResultHelper(PPCContext& ctx, std::vector<std::shared_ptr<KObject>> objs, bool all,
                                 uint32_t alertable, uint32_t pTimeout)
{
    return WaitForObjects(objs, all, TimeoutToMs(pTimeout), alertable != 0);
}

// -------------------------------------------------------------- events
SMR_IMPORT(NtCreateEvent)
{
    // (PHANDLE, POBJECT_ATTRIBUTES, EVENT_TYPE, BOOLEAN InitialState)
    const uint32_t pHandle = Arg32(ctx, 0);
    const bool manual = Arg32(ctx, 2) == 0; // NotificationEvent = 0
    auto ev = std::make_shared<Event>(manual, Arg32(ctx, 3) != 0);
    St32(pHandle, CreateHandle(ev));
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(NtSetEvent)
{
    auto ev = LookupHandleAs<Event>(Arg32(ctx, 0));
    if (!ev) { Ret(ctx, STATUS_INVALID_HANDLE); return; }
    std::lock_guard l(g_dispatchLock);
    if (Arg32(ctx, 1)) St32(Arg32(ctx, 1), ev->Get() ? 1 : 0);
    ev->Put(true);
    NotifyDispatchersLocked();
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(NtClearEvent)
{
    auto ev = LookupHandleAs<Event>(Arg32(ctx, 0));
    if (!ev) { Ret(ctx, STATUS_INVALID_HANDLE); return; }
    std::lock_guard l(g_dispatchLock);
    ev->Put(false);
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(KeSetEvent)
{
    // (PRKEVENT, KPRIORITY Increment, BOOLEAN Wait) -> previous state
    auto ev = std::dynamic_pointer_cast<Event>(ObjectFromGuest(Arg32(ctx, 0)));
    if (!ev) { Ret(ctx, 0); return; }
    std::lock_guard l(g_dispatchLock);
    const bool prev = ev->Get();
    ev->Put(true);
    NotifyDispatchersLocked();
    Ret(ctx, prev ? 1 : 0);
}

SMR_IMPORT(KeResetEvent)
{
    auto ev = std::dynamic_pointer_cast<Event>(ObjectFromGuest(Arg32(ctx, 0)));
    if (!ev) { Ret(ctx, 0); return; }
    std::lock_guard l(g_dispatchLock);
    const bool prev = ev->Get();
    ev->Put(false);
    Ret(ctx, prev ? 1 : 0);
}

// -------------------------------------------------------------- semaphores
SMR_IMPORT(NtCreateSemaphore)
{
    // (PHANDLE, POBJECT_ATTRIBUTES, LONG Initial, LONG Maximum)
    auto s = std::make_shared<Semaphore>(int32_t(Arg32(ctx, 2)), int32_t(Arg32(ctx, 3)));
    St32(Arg32(ctx, 0), CreateHandle(s));
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(NtReleaseSemaphore)
{
    // (HANDLE, LONG ReleaseCount, PLONG PreviousCount)
    auto s = LookupHandleAs<Semaphore>(Arg32(ctx, 0));
    if (!s) { Ret(ctx, STATUS_INVALID_HANDLE); return; }
    std::lock_guard l(g_dispatchLock);
    const int32_t prev = s->Count();
    const int32_t add = int32_t(Arg32(ctx, 1));
    if (int64_t(prev) + add > s->Limit()) { Ret(ctx, STATUS_SEMAPHORE_LIMIT_EXCEEDED); return; }
    s->SetCount(prev + add);
    if (Arg32(ctx, 2)) St32(Arg32(ctx, 2), uint32_t(prev));
    NotifyDispatchersLocked();
    Ret(ctx, STATUS_SUCCESS);
}

// -------------------------------------------------------------- mutants
SMR_IMPORT(NtCreateMutant)
{
    // (PHANDLE, POBJECT_ATTRIBUTES, BOOLEAN InitialOwner)
    auto m = std::make_shared<Mutant>();
    if (Arg32(ctx, 2)) { m->owner = CurrentThreadId(); m->recursion = 1; }
    St32(Arg32(ctx, 0), CreateHandle(m));
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(NtReleaseMutant)
{
    // (HANDLE, PLONG PreviousCount)
    auto m = LookupHandleAs<Mutant>(Arg32(ctx, 0));
    if (!m) { Ret(ctx, STATUS_INVALID_HANDLE); return; }
    std::lock_guard l(g_dispatchLock);
    if (m->owner != CurrentThreadId()) { Ret(ctx, STATUS_MUTANT_NOT_OWNED); return; }
    if (Arg32(ctx, 1)) St32(Arg32(ctx, 1), m->recursion);
    if (--m->recursion == 0)
        m->owner = 0;
    NotifyDispatchersLocked();
    Ret(ctx, STATUS_SUCCESS);
}

// -------------------------------------------------------------- timers
SMR_IMPORT(NtCreateTimer)
{
    // (PHANDLE, POBJECT_ATTRIBUTES, TIMER_TYPE)
    auto t = std::make_shared<Timer>(Arg32(ctx, 2) == 0);
    St32(Arg32(ctx, 0), CreateHandle(t));
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(NtSetTimerEx)
{
    // (HANDLE, PLARGE_INTEGER DueTime, PTIMER_APC_ROUTINE, KPROCESSOR_MODE, PVOID ApcContext,
    //  BOOLEAN Resume, LONG Period(ms), PBOOLEAN PreviousState)
    auto t = LookupHandleAs<Timer>(Arg32(ctx, 0));
    if (!t) { Ret(ctx, STATUS_INVALID_HANDLE); return; }
    const uint64_t dueMs = TimeoutToMs(Arg32(ctx, 1));
    std::lock_guard l(g_dispatchLock);
    if (Arg32(ctx, 7)) St8(Arg32(ctx, 7), t->signaled ? 1 : 0);
    using namespace std::chrono;
    const uint64_t now = duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    t->signaled = false;
    t->armed = true;
    t->dueMs = now + (dueMs == UINT64_MAX ? 0 : dueMs);
    t->periodMs = Arg32(ctx, 6);
    t->apcRoutine = Arg32(ctx, 2);
    t->apcContext = Arg32(ctx, 4);
    t->apcThread = CurrentThreadId();
    NotifyDispatchersLocked();
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(NtCancelTimer)
{
    auto t = LookupHandleAs<Timer>(Arg32(ctx, 0));
    if (!t) { Ret(ctx, STATUS_INVALID_HANDLE); return; }
    std::lock_guard l(g_dispatchLock);
    if (Arg32(ctx, 1)) St8(Arg32(ctx, 1), t->signaled ? 1 : 0);
    t->armed = false;
    Ret(ctx, STATUS_SUCCESS);
}


// -------------------------------------------------------------- waits
SMR_IMPORT(NtWaitForSingleObjectEx)
{
    // (HANDLE, KPROCESSOR_MODE, BOOLEAN Alertable, PLARGE_INTEGER Timeout)
    auto obj = LookupHandle(Arg32(ctx, 0));
    if (!obj) { Ret(ctx, STATUS_INVALID_HANDLE); return; }
    Ret(ctx, WaitResultHelper(ctx, { obj }, false, Arg32(ctx, 2), Arg32(ctx, 3)));
}

SMR_IMPORT(NtWaitForMultipleObjectsEx)
{
    // (ULONG Count, PHANDLE Handles, WAIT_TYPE (0 all, 1 any), KPROCESSOR_MODE, BOOLEAN Alertable, PLARGE_INTEGER)
    const uint32_t count = Arg32(ctx, 0), pHandles = Arg32(ctx, 1);
    std::vector<std::shared_ptr<KObject>> objs;
    for (uint32_t i = 0; i < count; i++)
    {
        auto o = LookupHandle(Ld32(pHandles + i * 4));
        if (!o) { Ret(ctx, STATUS_INVALID_HANDLE); return; }
        objs.push_back(o);
    }
    Ret(ctx, WaitResultHelper(ctx, objs, Arg32(ctx, 2) == 0, Arg32(ctx, 4), Arg32(ctx, 5)));
}

SMR_IMPORT(KeWaitForSingleObject)
{
    // (PVOID Object, KWAIT_REASON, KPROCESSOR_MODE, BOOLEAN Alertable, PLARGE_INTEGER Timeout)
    auto obj = ObjectFromGuest(Arg32(ctx, 0));
    if (!obj) { Ret(ctx, STATUS_INVALID_HANDLE); return; }
    Ret(ctx, WaitResultHelper(ctx, { obj }, false, Arg32(ctx, 3), Arg32(ctx, 4)));
}

SMR_IMPORT(KeWaitForMultipleObjects)
{
    // (ULONG Count, PVOID Objects[], WAIT_TYPE, KWAIT_REASON, KPROCESSOR_MODE, BOOLEAN Alertable,
    //  PLARGE_INTEGER Timeout, PKWAIT_BLOCK)
    const uint32_t count = Arg32(ctx, 0), pObjects = Arg32(ctx, 1);
    std::vector<std::shared_ptr<KObject>> objs;
    for (uint32_t i = 0; i < count; i++)
        objs.push_back(ObjectFromGuest(Ld32(pObjects + i * 4)));
    Ret(ctx, WaitResultHelper(ctx, objs, Arg32(ctx, 2) == 0, Arg32(ctx, 5), Arg32(ctx, 6)));
}

// -------------------------------------------------------------- handles / Ob
SMR_IMPORT(NtClose)
{
    Ret(ctx, CloseHandle(Arg32(ctx, 0)) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE);
}

SMR_IMPORT(NtDuplicateObject)
{
    // (HANDLE Source, PHANDLE Target, ULONG Options)
    const uint32_t h = DuplicateHandle(Arg32(ctx, 0));
    if (!h) { Ret(ctx, STATUS_INVALID_HANDLE); return; }
    if (Arg32(ctx, 1)) St32(Arg32(ctx, 1), h);
    if (Arg32(ctx, 2) & 1) // DUPLICATE_CLOSE_SOURCE
        CloseHandle(Arg32(ctx, 0));
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(ObReferenceObjectByHandle)
{
    // (HANDLE, POBJECT_TYPE, PVOID* Object)
    auto obj = LookupHandle(Arg32(ctx, 0));
    if (!obj) { Ret(ctx, STATUS_INVALID_HANDLE); return; }
    if (Arg32(ctx, 2))
    {
        uint32_t p = obj->type == ObjType::Thread ? static_cast<GuestThread*>(obj.get())->kthread : GuestObjectFor(obj);
        St32(Arg32(ctx, 2), p);
    }
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(ObReferenceObject) { Ret(ctx, 0); }
SMR_IMPORT(ObDereferenceObject) { Ret(ctx, 0); }

SMR_IMPORT(ObOpenObjectByPointer)
{
    // (PVOID Object, PHANDLE Handle)
    const uint32_t ptr = Arg32(ctx, 0);
    std::shared_ptr<KObject> obj;
    if (auto t = FindThreadByKThread(ptr))
        obj = t;
    else
        obj = ObjectFromGuest(ptr);
    if (!obj) { Ret(ctx, STATUS_INVALID_HANDLE); return; }
    if (Arg32(ctx, 1)) St32(Arg32(ctx, 1), CreateHandle(obj));
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(ObLookupThreadByThreadId)
{
    // (ULONG ThreadId, PKTHREAD* Thread)
    auto t = FindThreadById(Arg32(ctx, 0));
    if (!t) { Ret(ctx, STATUS_INVALID_PARAMETER); return; }
    St32(Arg32(ctx, 1), t->kthread);
    Ret(ctx, STATUS_SUCCESS);
}
