// Kernel dispatcher objects, handles and waits.
#pragma once
#include "kernel.h"

#include <condition_variable>
#include <memory>
#include <mutex>
#include <vector>

namespace smr
{
    // DISPATCHER_HEADER.Type values used by the Xbox kernel.
    enum : uint8_t
    {
        DISP_NOTIFICATION_EVENT = 0,
        DISP_SYNCHRONIZATION_EVENT = 1,
        DISP_MUTANT = 2,
        DISP_SEMAPHORE = 5,
        DISP_THREAD = 6,
        DISP_NOTIFICATION_TIMER = 8,
        DISP_SYNCHRONIZATION_TIMER = 9,
    };

    enum class ObjType { Event, Semaphore, Mutant, Thread, Timer, File, Notification, Other };

    // All dispatcher state changes and waits happen under this lock.
    extern std::mutex g_dispatchLock;
    void NotifyDispatchersLocked();

    struct KObject : std::enable_shared_from_this<KObject>
    {
        explicit KObject(ObjType t) : type(t) {}
        virtual ~KObject() = default;

        ObjType type;
        // Guest-visible object (DISPATCHER_HEADER first). For objects the game
        // created in its own memory, the header is the source of truth for state.
        uint32_t guestPtr = 0;

        // Called with g_dispatchLock held.
        virtual bool IsSignaled(uint32_t tid) { return false; }
        virtual void Acquire(uint32_t tid) {}
        virtual uint64_t NextDeadlineMs() { return UINT64_MAX; } // steady-clock ms, for timers
        virtual uint8_t DispatchType() const { return 0xFF; }
        virtual uint32_t GuestObjectSize() const { return 0x20; }
        // Writes current state into a freshly created guest header.
        virtual void InitGuestHeader() {}
    };

    struct Event : KObject
    {
        Event(bool manualReset, bool initial) : KObject(ObjType::Event), manual(manualReset), state(initial) {}
        bool manual;
        bool state; // used when there is no guest header

        bool Get() const { return guestPtr ? Ld32(guestPtr + 4) != 0 : state; }
        void Put(bool v) { if (guestPtr) St32(guestPtr + 4, v ? 1 : 0); else state = v; }

        bool IsSignaled(uint32_t) override { return Get(); }
        void Acquire(uint32_t) override { if (!manual) Put(false); }
        uint8_t DispatchType() const override { return manual ? DISP_NOTIFICATION_EVENT : DISP_SYNCHRONIZATION_EVENT; }
        uint32_t GuestObjectSize() const override { return 0x10; }
        void InitGuestHeader() override;
    };

    struct Semaphore : KObject
    {
        Semaphore(int32_t initial, int32_t maximum) : KObject(ObjType::Semaphore), count(initial), limit(maximum) {}
        int32_t count, limit; // used when there is no guest header

        int32_t Count() const { return guestPtr ? int32_t(Ld32(guestPtr + 4)) : count; }
        void SetCount(int32_t v) { if (guestPtr) St32(guestPtr + 4, uint32_t(v)); else count = v; }
        int32_t Limit() const { return guestPtr ? int32_t(Ld32(guestPtr + 0x10)) : limit; }

        bool IsSignaled(uint32_t) override { return Count() > 0; }
        void Acquire(uint32_t) override { SetCount(Count() - 1); }
        uint8_t DispatchType() const override { return DISP_SEMAPHORE; }
        uint32_t GuestObjectSize() const override { return 0x14; }
        void InitGuestHeader() override;
    };

    struct Mutant : KObject
    {
        Mutant() : KObject(ObjType::Mutant) {}
        uint32_t owner = 0;
        uint32_t recursion = 0;

        bool IsSignaled(uint32_t tid) override { return owner == 0 || owner == tid; }
        void Acquire(uint32_t tid) override { owner = tid; recursion++; }
        uint8_t DispatchType() const override { return DISP_MUTANT; }
    };

    struct Timer : KObject
    {
        explicit Timer(bool manualReset) : KObject(ObjType::Timer), manual(manualReset) {}
        bool manual;
        bool signaled = false;
        bool armed = false;
        uint64_t dueMs = 0, periodMs = 0;
        uint32_t apcRoutine = 0, apcContext = 0, apcThread = 0;

        void Update(); // fires the timer if its due time has passed
        bool IsSignaled(uint32_t) override { Update(); return signaled; }
        void Acquire(uint32_t) override { if (!manual) signaled = false; }
        uint64_t NextDeadlineMs() override { return armed ? dueMs : UINT64_MAX; }
        uint8_t DispatchType() const override { return manual ? DISP_NOTIFICATION_TIMER : DISP_SYNCHRONIZATION_TIMER; }
    };

    // Objects that are only referenced by handle (files, enumerators, ...)
    struct OpaqueObject : KObject
    {
        explicit OpaqueObject(ObjType t) : KObject(t) {}
    };

    // ---------------------------------------------------------------- handles
    uint32_t CreateHandle(std::shared_ptr<KObject> obj);
    std::shared_ptr<KObject> LookupHandle(uint32_t handle);
    template <class T> std::shared_ptr<T> LookupHandleAs(uint32_t handle)
    {
        return std::dynamic_pointer_cast<T>(LookupHandle(handle));
    }
    bool CloseHandle(uint32_t handle);
    uint32_t DuplicateHandle(uint32_t handle);

    // Guest pointer <-> host object (for Ke* functions that take object pointers).
    std::shared_ptr<KObject> ObjectFromGuest(uint32_t guestPtr);
    uint32_t GuestObjectFor(const std::shared_ptr<KObject>& obj);
    void RegisterGuestObject(uint32_t guestPtr, const std::shared_ptr<KObject>& obj);

    // ---------------------------------------------------------------- waits
    // Returns STATUS_WAIT_0 + index, STATUS_TIMEOUT or STATUS_USER_APC.
    uint32_t WaitForObjects(const std::vector<std::shared_ptr<KObject>>& objects, bool waitAll,
                            uint64_t timeoutMs, bool alertable);
}
