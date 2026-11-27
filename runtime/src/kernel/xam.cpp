// XAM: users, input, notifications, UI, content, audio driver, network (offline).
#include "objects.h"
#include "threads.h"
#include "../memory.h"
#include "../ui/overlay.h"
#include "../input/input.h"

#include <windows.h>
#include <Xinput.h>

#include <atomic>
#include <chrono>
#include <deque>
#include <filesystem>
#include <functional>
#include <thread>
#include <vector>

#pragma comment(lib, "xinput.lib")

using namespace smr;

// SMR_TRACE_XAM=1: log every call to the XAM imports below with their first arguments.
static bool TraceXam() { static const bool on = getenv("SMR_TRACE_XAM") != nullptr; return on; }
#define XAM_TRACE(name)     do { if (TraceXam()) Log("[xam] %s(%08X, %08X, %08X, %08X, %08X, %08X) lr=%08X", name, ctx.r3.u32, ctx.r4.u32,                              ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32, uint32_t(ctx.lr)); } while (0)

namespace
{
    constexpr uint64_t kLocalXuid = 0xE000000000534D52ull; // offline XUID for player 1
    constexpr char kPlayerName[] = "Player";

    // XOVERLAPPED: InternalLow @0, InternalHigh @4, InternalContext @8, hEvent @0xC,
    //              pCompletionRoutine @0x10, dwCompletionContext @0x14, dwExtendedError @0x18
    // apcThread: guest thread id that receives the completion routine (0 = the calling thread).
    // extended: dwExtendedError (default: same as result).
    uint32_t Complete(uint32_t pOverlapped, uint32_t result, uint32_t length = 0, uint32_t apcThread = 0,
                      uint32_t extended = ~0u)
    {
        if (!pOverlapped)
            return result;
        St32(pOverlapped + 0x00, result);
        St32(pOverlapped + 0x04, length);
        St32(pOverlapped + 0x18, extended == ~0u ? result : extended);
        // As in XAM, the event is left unsignalled when there is a completion routine.
        if (const uint32_t ev = Ld32(pOverlapped + 0x0C); ev && !Ld32(pOverlapped + 0x10))
        {
            if (auto e = LookupHandleAs<Event>(ev))
            {
                std::lock_guard l(g_dispatchLock);
                e->Put(true);
                NotifyDispatchersLocked();
            }
        }
        if (const uint32_t routine = Ld32(pOverlapped + 0x10))
        {
            if (apcThread)
            {
                if (auto t = FindThreadById(apcThread))
                    QueueApc(*t, Apc{ routine, result, length, pOverlapped, 0, 0 });
            }
            else if (auto* t = CurrentThread())
                QueueApc(*t, Apc{ routine, result, length, pOverlapped, 0, 0 });
        }
        return ERROR_IO_PENDING;
    }

    struct NotificationListener : KObject
    {
        NotificationListener() : KObject(ObjType::Notification) {}
        uint64_t areas = 0;
        std::mutex lock;
        std::deque<std::pair<uint32_t, uint32_t>> queue; // (id, param)
    };

    std::mutex g_listenersLock;
    std::vector<std::weak_ptr<NotificationListener>> g_listeners;

    // Queues a notification on every listener registered for its area (id bits 25..30).
    void BroadcastNotification(uint32_t id, uint32_t param)
    {
        const uint64_t areaBit = 1ull << ((id >> 25) & 0x3F);
        std::lock_guard g(g_listenersLock);
        for (auto& w : g_listeners)
            if (auto l = w.lock(); l && (l->areas & areaBit))
            {
                std::lock_guard q(l->lock);
                l->queue.push_back({ id, param });
            }
    }
}

// ================================================================ users
SMR_IMPORT(XamUserGetSigninState) { XAM_TRACE("XamUserGetSigninState"); Ret(ctx, Arg32(ctx, 0) == 0 ? 1 /* signed in locally */ : 0); }

SMR_IMPORT(XamUserGetXUID)
{ XAM_TRACE("XamUserGetXUID");
    // (DWORD UserIndex, DWORD Type, PXUID)
    if (Arg32(ctx, 0) != 0) { Ret(ctx, ERROR_NO_SUCH_USER); return; }
    St64(Arg32(ctx, 2), kLocalXuid);
    Ret(ctx, ERROR_SUCCESS);
}

SMR_IMPORT(XamUserGetName)
{ XAM_TRACE("XamUserGetName");
    // (DWORD UserIndex, LPSTR Buffer, DWORD BufferSize)
    if (Arg32(ctx, 0) != 0) { Ret(ctx, ERROR_NO_SUCH_USER); return; }
    const uint32_t buf = Arg32(ctx, 1), size = Arg32(ctx, 2);
    const uint32_t n = std::min<uint32_t>(size ? size - 1 : 0, sizeof(kPlayerName) - 1);
    memcpy(G(buf), kPlayerName, n);
    if (size) St8(buf + n, 0);
    Ret(ctx, ERROR_SUCCESS);
}

SMR_IMPORT(XamUserGetSigninInfo)
{ XAM_TRACE("XamUserGetSigninInfo");
    // (DWORD UserIndex, DWORD Flags, X_USER_SIGNIN_INFO*)
    const uint32_t p = Arg32(ctx, 2);
    memset(G(p), 0, 0x28);
    if (Arg32(ctx, 0) != 0) { Ret(ctx, ERROR_NO_SUCH_USER); return; }
    St64(p + 0x00, kLocalXuid);
    St32(p + 0x0C, 1); // signin state
    memcpy(G(p + 0x18), kPlayerName, sizeof(kPlayerName));
    Ret(ctx, ERROR_SUCCESS);
}

SMR_IMPORT(XamUserCheckPrivilege)
{ XAM_TRACE("XamUserCheckPrivilege");
    // (DWORD UserIndex, DWORD PrivilegeType, PBOOL Result)
    if (Arg32(ctx, 2)) St32(Arg32(ctx, 2), 1);
    Ret(ctx, ERROR_SUCCESS);
}

SMR_IMPORT(XamUserAreUsersFriends)
{ XAM_TRACE("XamUserAreUsersFriends");
    // (DWORD UserIndex, PXUID, DWORD Count, PBOOL Result, PXOVERLAPPED)
    if (Arg32(ctx, 3)) St32(Arg32(ctx, 3), 0);
    Ret(ctx, Complete(Arg32(ctx, 4), ERROR_SUCCESS));
}

SMR_IMPORT(XamUserGetMembershipTierFromXUID) { XAM_TRACE("XamUserGetMembershipTierFromXUID"); Ret(ctx, 0); }
SMR_IMPORT(XamUserGetOnlineCountryFromXUID) { XAM_TRACE("XamUserGetOnlineCountryFromXUID"); Ret(ctx, 103); }

SMR_IMPORT(XamUserReadProfileSettings)
{ XAM_TRACE("XamUserReadProfileSettings");
    // (DWORD TitleId, DWORD UserIndex, DWORD NumXuids, PXUID Xuids, DWORD NumSettings,
    //  PDWORD SettingIds, PDWORD pcbResults, PXUSER_READ_PROFILE_SETTING_RESULT Results, PXOVERLAPPED)
    const uint32_t numSettings = Arg32(ctx, 4), pIds = Arg32(ctx, 5), pcb = Arg32(ctx, 6);
    const uint32_t results = Arg32(ctx, 7), ov = Arg32(ctx, 8);
    const uint32_t needed = 8 + numSettings * 0x28;
    if (!results || Ld32(pcb) < needed)
    {
        St32(pcb, needed);
        Ret(ctx, ERROR_INSUFFICIENT_BUFFER);
        return;
    }
    // Report every setting as "no value" so the title falls back to its own defaults.
    St32(results + 0, numSettings);
    St32(results + 4, results + 8);
    for (uint32_t i = 0; i < numSettings; i++)
    {
        const uint32_t s = results + 8 + i * 0x28;
        memset(G(s), 0, 0x28);
        St32(s + 0x00, 0);                 // source: none
        St64(s + 0x08, kLocalXuid);
        St32(s + 0x10, Ld32(pIds + i * 4)); // setting id
    }
    LogImport("XamUserReadProfileSettings", "%u settings (all defaulted)", numSettings);
    Ret(ctx, Complete(ov, ERROR_SUCCESS, needed));
}

SMR_IMPORT(XamUserCreateStatsEnumerator) { XAM_TRACE("XamUserCreateStatsEnumerator"); LogImport("XamUserCreateStatsEnumerator"); Ret(ctx, ERROR_FUNCTION_FAILED); }

// ================================================================ input (XInput)
// X_INPUT_GAMEPAD: wButtons u16, bLeftTrigger u8, bRightTrigger u8, sThumbLX/LY/RX/RY s16 (12 bytes)
static void WriteGamepad(uint32_t p, const XINPUT_GAMEPAD& g)
{
    St16(p + 0, g.wButtons);
    St8(p + 2, g.bLeftTrigger);
    St8(p + 3, g.bRightTrigger);
    St16(p + 4, uint16_t(g.sThumbLX));
    St16(p + 6, uint16_t(g.sThumbLY));
    St16(p + 8, uint16_t(g.sThumbRX));
    St16(p + 10, uint16_t(g.sThumbRY));
}

SMR_IMPORT(XamInputGetCapabilities)
{
    // (DWORD UserIndex, DWORD Flags, X_INPUT_CAPABILITIES*)
    const uint32_t user = Arg32(ctx, 0), p = Arg32(ctx, 2);
    const bool fake = user == 0 && getenv("SMR_AUTOPRESS");
    if (!fake && !smr::input::IsConnected(user))
    {
        Ret(ctx, ERROR_DEVICE_NOT_CONNECTED);
        return;
    }
    // A standard controller: every button, full-range triggers/sticks, both motors.
    XINPUT_GAMEPAD all{};
    all.wButtons = 0xF3FF;
    all.bLeftTrigger = all.bRightTrigger = 0xFF;
    all.sThumbLX = all.sThumbLY = all.sThumbRX = all.sThumbRY = SHORT(0xFFC0);
    memset(G(p), 0, 0x14);
    St8(p + 0, 1);  // XINPUT_DEVTYPE_GAMEPAD
    St8(p + 1, 1);  // XINPUT_DEVSUBTYPE_GAMEPAD
    St16(p + 2, 0);
    WriteGamepad(p + 4, all);
    St16(p + 0x10, 0xFFFF);
    St16(p + 0x12, 0xFFFF);
    Ret(ctx, ERROR_SUCCESS);
}

// SMR_AUTOPRESS=sec[,sec...]: test aid, holds A on pad 0 for 0.2 s at each time (seconds after start).
static bool AutoPressA()
{
    static const std::vector<double> times = [] {
        std::vector<double> t;
        if (const char* s = getenv("SMR_AUTOPRESS"))
            for (const char* c = s; *c;)
            {
                t.push_back(strtod(c, const_cast<char**>(&c)));
                while (*c == ',' || *c == ' ') c++;
            }
        return t;
    }();
    static const auto start = std::chrono::steady_clock::now();
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    for (double t : times)
        if (now >= t && now < t + 0.2)
            return true;
    return false;
}

SMR_IMPORT(XamInputGetState)
{
    // (DWORD UserIndex, DWORD Flags, X_INPUT_STATE*): dwPacketNumber u32 + gamepad
    const uint32_t user = Arg32(ctx, 0), flags = Arg32(ctx, 1), p = Arg32(ctx, 2);
    XINPUT_STATE st{};
    // Controllers (remapped) + keyboard/mouse on controller 1; neutral while the menu is open.
    DWORD r = smr::input::GetState(user, &st);
    if (user == 0 && getenv("SMR_AUTOPRESS"))
    {
        r = ERROR_SUCCESS;
        static DWORD packet = 0;
        st.dwPacketNumber = ++packet;
        st.Gamepad.wButtons |= AutoPressA() ? XINPUT_GAMEPAD_A : 0;
    }

    // Diagnostics: first call per user, connection changes, and button changes.
    static std::atomic<uint32_t> seen{ 0 }, connected{ 0 }, lastButtons[4];
    if (user < 4)
    {
        const uint32_t bit = 1u << user;
        const bool isConn = r == ERROR_SUCCESS;
        if (!(seen.fetch_or(bit) & bit) || (bool(connected & bit) != isConn))
        {
            Log("[input] XamInputGetState user %u flags %X: %s", user, flags, isConn ? "connected" : "not connected");
            if (isConn) connected |= bit; else connected &= ~bit;
        }
        if (isConn && lastButtons[user].exchange(st.Gamepad.wButtons) != st.Gamepad.wButtons)
            Log("[input] pad %u buttons %04X", user, st.Gamepad.wButtons);
    }
    else
    {
        static std::atomic<bool> once{ false };
        if (!once.exchange(true))
            Log("[input] XamInputGetState user %u (index out of range) flags %X", user, flags);
    }
    if (r != ERROR_SUCCESS)
    {
        Ret(ctx, ERROR_DEVICE_NOT_CONNECTED);
        return;
    }
    St32(p + 0, st.dwPacketNumber);
    WriteGamepad(p + 4, st.Gamepad);
    Ret(ctx, ERROR_SUCCESS);
}

SMR_IMPORT(XamInputSetState)
{
    // (DWORD UserIndex, DWORD Unknown, X_INPUT_VIBRATION*)
    const uint32_t user = Arg32(ctx, 0), p = Arg32(ctx, 2);
    if (user >= 4) { Ret(ctx, ERROR_DEVICE_NOT_CONNECTED); return; }
    Ret(ctx, smr::input::SetVibration(user, Ld16(p), Ld16(p + 2)) == ERROR_SUCCESS ? ERROR_SUCCESS
                                                                      : ERROR_DEVICE_NOT_CONNECTED);
}

// ================================================================ notifications
SMR_IMPORT(XamNotifyCreateListener)
{ XAM_TRACE("XamNotifyCreateListener");
    // (ULONGLONG Areas, DWORD Unknown) -> HANDLE
    auto l = std::make_shared<NotificationListener>();
    l->areas = Arg(ctx, 0);
    {
        std::lock_guard g(g_listenersLock);
        g_listeners.push_back(l);
    }
    // The dashboard announces the current sign-in state to every new listener.
    l->queue.push_back({ 0x0000000A /* XN_SYS_SIGNINCHANGED */, 1 });
    Ret(ctx, CreateHandle(l));
}

SMR_IMPORT(XNotifyGetNext)
{
    // (HANDLE, DWORD MatchId, PDWORD Id, PULONG_PTR Param) -> BOOL
    auto l = LookupHandleAs<NotificationListener>(Arg32(ctx, 0));
    if (!l) { Ret(ctx, 0); return; }
    const uint32_t match = Arg32(ctx, 1);
    std::lock_guard g(l->lock);
    for (auto it = l->queue.begin(); it != l->queue.end(); ++it)
    {
        if (match && it->first != match)
            continue;
        if (Arg32(ctx, 2)) St32(Arg32(ctx, 2), it->first);
        if (Arg32(ctx, 3)) St32(Arg32(ctx, 3), it->second);
        if (TraceXam()) Log("[xam] XNotifyGetNext -> %08X %08X", it->first, it->second);
        l->queue.erase(it);
        Ret(ctx, 1);
        return;
    }
    Ret(ctx, 0);
}

// ================================================================ UI
// There is no system UI (guide, sign-in, storage selector) in this port. Each request is
// answered the way XAM's own headless path does it, which titles depend on:
//   - XN_SYS_UI(TRUE) is broadcast, the call returns ERROR_IO_PENDING, and the overlapped
//     completes ~25 ms later from another thread (a title may poll "still busy?" right after
//     starting the request and only process the result on a later frame);
//   - XN_SYS_UI(FALSE) follows 200 ms after completion.
static constexpr uint32_t kXnSysUi = 0x00000009;

// Completes an XOVERLAPPED request ~25 ms later from another thread, as XAM does.
// Without an overlapped, runs synchronously and returns the result.
// hresultErrors: content-style errors - a failure completes as ERROR_FUNCTION_FAILED with
// HRESULT_FROM_WIN32(error) as the extended error (titles read the latter).
static uint32_t CompleteDeferred(uint32_t overlapped, std::function<uint32_t()> run,
                                 std::function<void()> after = nullptr, bool hresultErrors = false)
{
    if (!overlapped)
    {
        const uint32_t result = run();
        if (after) std::thread(after).detach();
        return result;
    }
    St32(overlapped + 0x00, ERROR_IO_PENDING);
    St32(overlapped + 0x18, 0);
    const uint32_t caller = CurrentThreadId();
    std::thread([overlapped, caller, run = std::move(run), after = std::move(after), hresultErrors] {
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        const uint32_t result = run();
        if (hresultErrors && result)
            Complete(overlapped, ERROR_FUNCTION_FAILED, 0, caller, 0x80070000u | (result & 0xFFFF));
        else
            Complete(overlapped, result, 0, caller);
        if (after) after();
    }).detach();
    return ERROR_IO_PENDING;
}

static uint32_t RunSystemUi(const char* what, uint32_t overlapped, std::function<uint32_t()> run)
{
    LogImport(what, "system UI is not available; answering automatically");
    BroadcastNotification(kXnSysUi, 1);
    return CompleteDeferred(overlapped, std::move(run), [] {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        BroadcastNotification(kXnSysUi, 0);
    });
}

static uint32_t Succeed() { return ERROR_SUCCESS; }

SMR_IMPORT(XamShowSigninUI) { XAM_TRACE("XamShowSigninUI"); Ret(ctx, RunSystemUi("XamShowSigninUI", 0, Succeed)); }
SMR_IMPORT(XamShowAchievementsUI) { XAM_TRACE("XamShowAchievementsUI"); Ret(ctx, RunSystemUi("XamShowAchievementsUI", 0, Succeed)); }
SMR_IMPORT(XamShowFriendsUI) { XAM_TRACE("XamShowFriendsUI"); Ret(ctx, RunSystemUi("XamShowFriendsUI", 0, Succeed)); }
SMR_IMPORT(XamShowGamerCardUIForXUID) { XAM_TRACE("XamShowGamerCardUIForXUID"); Ret(ctx, RunSystemUi("XamShowGamerCardUIForXUID", 0, Succeed)); }
SMR_IMPORT(XamShowMarketplaceUI) { XAM_TRACE("XamShowMarketplaceUI"); Ret(ctx, RunSystemUi("XamShowMarketplaceUI", 0, Succeed)); }
SMR_IMPORT(XamShowMarketplaceDownloadItemsUI)
{ XAM_TRACE("XamShowMarketplaceDownloadItemsUI");
    Ret(ctx, RunSystemUi("XamShowMarketplaceDownloadItemsUI", Arg32(ctx, 5), Succeed));
}

SMR_IMPORT(XamShowDeviceSelectorUI)
{ XAM_TRACE("XamShowDeviceSelectorUI");
    // (DWORD UserIndex, DWORD ContentType, DWORD Flags, ULARGE_INTEGER TotalRequested, PDWORD DeviceId, PXOVERLAPPED)
    const uint32_t pDeviceId = Arg32(ctx, 4);
    Ret(ctx, RunSystemUi("XamShowDeviceSelectorUI", Arg32(ctx, 5), [pDeviceId]() -> uint32_t {
        if (pDeviceId) St32(pDeviceId, 1); // the hard drive (Xenia's DummyDeviceId::HDD)
        return ERROR_SUCCESS;
    }));
}

SMR_IMPORT(XamShowMessageBoxUIEx)
{ XAM_TRACE("XamShowMessageBoxUIEx");
    // (DWORD UserIndex, LPCWSTR Title, LPCWSTR Text, DWORD NumButtons, LPCWSTR* Buttons,
    //  DWORD FocusButton, DWORD Flags, PMESSAGEBOX_RESULT Result, PXOVERLAPPED)
    std::string title, text;
    for (char16_t c : ReadGuestWString(Arg32(ctx, 1))) title.push_back(c < 0x80 ? char(c) : '?');
    for (char16_t c : ReadGuestWString(Arg32(ctx, 2))) text.push_back(c < 0x80 ? char(c) : '?');
    Log("[xam] message box '%s': %s", title.c_str(), text.c_str());
    const uint32_t pResult = Arg32(ctx, 7), focus = Arg32(ctx, 5);
    Ret(ctx, RunSystemUi("XamShowMessageBoxUIEx", Arg32(ctx, 8), [pResult, focus]() -> uint32_t {
        if (pResult) St32(pResult, focus); // pick the focused button
        return ERROR_SUCCESS;
    }));
}

// ================================================================ XMsg (system "apps": XMP music player, XGI game services)
// Answers follow Xenia's offline behaviour: local sessions work, Xbox LIVE features do not.
static uint32_t DispatchXMsg(uint32_t app, uint32_t msg, uint32_t buf, uint32_t len)
{
    constexpr uint32_t X_E_FAIL = 0x80004005, X_E_INVALIDARG = 0x80070057;
    if (app == 0xFA) // XMP
    {
        switch (msg)
        {
        case 0x0007001B: // XMPGetPlaybackController(client, *controller, *locked)
            if (Ld32(buf + 4)) St32(Ld32(buf + 4), 0);   // the title controls music playback
            if (Ld32(buf + 8)) St32(Ld32(buf + 8), 0);   // not locked by the user
            return 0;
        default:
            LogImport("XMsg", "XMP message %08X not handled", msg);
            return X_E_FAIL;
        }
    }
    if (app == 0xFB) // XGI
    {
        switch (msg)
        {
        case 0x000B0006: // XUserSetContext
        case 0x000B0007: // XUserSetProperty
        case 0x000B0011: // XSessionDelete
        case 0x000B0012: // XSessionJoinLocal
        case 0x000B0013: // XSessionLeaveLocal
        case 0x000B0014: // XSessionStart
        case 0x000B0015: // XSessionEnd
        case 0x000B0071: // XUserAwardAvatarAssets
            return 0;
        case 0x000B0008: // XUserWriteAchievements(count, achievements*)
        {
            const uint32_t n = Ld32(buf), list = Ld32(buf + 4);
            for (uint32_t i = 0; i < n && i < 64; i++)
                Log("[xam] achievement unlocked: id %u", Ld32(list + i * 8 + 4));
            return 0;
        }
        case 0x000B0010: // XSessionCreate(session, flags, public, private, xuid, info, nonce)
        {
            const uint32_t flags = Ld32(buf + 4);
            constexpr uint32_t kLiveFeatures = 0x02 | 0x04 | 0x08 | 0x10; // presence, stats, matchmaking, arbitration
            const bool live = flags && (flags & kLiveFeatures);
            Log("[xam] XSessionCreate flags %08X -> %s", flags, live ? "refused (LIVE session)" : "ok (local)");
            return live ? 0x80155209 /* X_ONLINE_E_SESSION_NOT_LOGGED_ON */ : 0;
        }
        case 0x000B0021: // XUserReadStats
            return 0x80151802; // X_ONLINE_E_LOGON_NOT_LOGGED_ON
        default:
            LogImport("XMsg", "XGI message %08X not handled", msg);
            return X_E_FAIL;
        }
    }
    if (app == 0xFE && msg == 0x00021012) // XEnableGuestSignin
        return 0;
    LogImport("XMsg", "app %X message %08X not handled", app, msg);
    return X_E_INVALIDARG;
}

SMR_IMPORT(XMsgInProcessCall)
{
    // (DWORD App, DWORD Message, PVOID Buffer, DWORD BufferLength)
    Ret(ctx, DispatchXMsg(Arg32(ctx, 0), Arg32(ctx, 1), Arg32(ctx, 2), Arg32(ctx, 3)));
}

SMR_IMPORT(XMsgStartIORequest)
{
    // (DWORD App, DWORD Message, PXOVERLAPPED, PVOID Buffer, DWORD BufferLength)
    const uint32_t result = DispatchXMsg(Arg32(ctx, 0), Arg32(ctx, 1), Arg32(ctx, 3), Arg32(ctx, 4));
    const uint32_t ov = Arg32(ctx, 2);
    Ret(ctx, ov ? Complete(ov, result) : result);
}

SMR_IMPORT(XMsgCancelIORequest) { Ret(ctx, 0); }

// Sessions are bookkeeping only (Xenia returns the same placeholder values).
SMR_IMPORT(XamSessionCreateHandle)
{
    if (Arg32(ctx, 0)) St32(Arg32(ctx, 0), 0xCAFEDEAD);
    Ret(ctx, ERROR_SUCCESS);
}

SMR_IMPORT(XamSessionRefObjByHandle)
{
    if (Arg32(ctx, 1)) St32(Arg32(ctx, 1), 0xDEADF00D);
    Ret(ctx, ERROR_SUCCESS);
}

// ================================================================ loader / system
SMR_IMPORT(XamLoaderTerminateTitle) { XAM_TRACE("XamLoaderTerminateTitle"); Log("[xam] title requested termination"); smr::ExitProcess(0); }
SMR_IMPORT(XamLoaderLaunchTitle)
{ XAM_TRACE("XamLoaderLaunchTitle");
    Log("[xam] XamLoaderLaunchTitle('%s') - exiting", ReadGuestString(Arg32(ctx, 0)).c_str());
    smr::ExitProcess(0);
}

SMR_IMPORT(XamGetExecutionId)
{ XAM_TRACE("XamGetExecutionId");
    // (PXEX_EXECUTION_ID* Out): point at the execution info in the XEX header
    const uint32_t hdr = g_module.xexHeader;
    const uint32_t count = Ld32(hdr + 0x14);
    for (uint32_t i = 0; i < count; i++)
    {
        if (Ld32(hdr + 0x18 + i * 8) == 0x00040006)
        {
            St32(Arg32(ctx, 0), hdr + Ld32(hdr + 0x18 + i * 8 + 4));
            Ret(ctx, STATUS_SUCCESS);
            return;
        }
    }
    Ret(ctx, STATUS_UNSUCCESSFUL);
}

SMR_IMPORT(XamGetSystemVersion) { XAM_TRACE("XamGetSystemVersion"); Ret(ctx, (2u << 28) | (0u << 24) | (17559u << 8)); }
SMR_IMPORT(XamBackgroundDownloadSetMode) { XAM_TRACE("XamBackgroundDownloadSetMode"); Ret(ctx, 0); }

// ================================================================ content (saves / licence)
SMR_IMPORT(XamContentGetLicenseMask)
{ XAM_TRACE("XamContentGetLicenseMask");
    // (PDWORD LicenseMask, PXOVERLAPPED): full game, not the trial
    if (Arg32(ctx, 0)) St32(Arg32(ctx, 0), 0xFFFFFFFF);
    Ret(ctx, Complete(Arg32(ctx, 1), ERROR_SUCCESS));
}

// Save games. XCONTENT_DATA: DeviceId u32 @0, ContentType u32 @4, DisplayName wchar[128] @8,
// FileName char[42] @0x108. Each content package is a folder:
//   userdata\content\<XUID>\<ContentType>\<FileName>
// mounted under the title's root name ("name:") while it is open.
namespace smr
{
    void SetSymbolicLink(const std::string& link, const std::string& target);
    bool RemoveSymbolicLink(const std::string& link);
}

namespace
{

    struct ContentRef
    {
        std::string guestDir;    // \device\content\...
        std::filesystem::path hostDir;
    };

    ContentRef ContentLocation(uint32_t user, uint32_t pData)
    {
        std::string file = ReadGuestString(pData + 0x108);
        if (file.size() > 42) file.resize(42);
        for (char& c : file)
            if (c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
                c = '_';
        char rel[128];
        snprintf(rel, sizeof(rel), "%016llX\\%08X\\%s", (unsigned long long)(user == 0 ? kLocalXuid : 0),
                 Ld32(pData + 4), file.c_str());
        ContentRef r;
        r.guestDir = std::string("\\device\\content\\") + rel;
        r.hostDir = std::filesystem::u8path(WritableDirectory()) / "content" / std::filesystem::u8path(rel);
        return r;
    }

    std::string RootLink(uint32_t pRootName)
    {
        std::string root = ReadGuestString(pRootName);
        if (!root.empty() && root.back() != ':') root += ':';
        return root;
    }
}

SMR_IMPORT(XamContentCreateEx)
{ XAM_TRACE("XamContentCreateEx");
    // (DWORD UserIndex, LPCSTR RootName, XCONTENT_DATA*, DWORD Flags, PDWORD Disposition,
    //  PDWORD LicenseMask, DWORD CacheSize, ULARGE_INTEGER ContentSize, PXOVERLAPPED)
    const uint32_t user = Arg32(ctx, 0), pData = Arg32(ctx, 2), flags = Arg32(ctx, 3);
    const uint32_t pDisposition = Arg32(ctx, 4), pLicense = Arg32(ctx, 5), ov = Arg32(ctx, 8);
    const std::string root = RootLink(Arg32(ctx, 1));
    const ContentRef c = ContentLocation(user, pData);
    Ret(ctx, CompleteDeferred(ov, [=]() -> uint32_t {
        std::error_code ec;
        const bool exists = std::filesystem::is_directory(c.hostDir, ec);
        uint32_t disposition = 2; // opened
        switch (flags & 0xF)
        {
        case 1: // CREATE_NEW
            if (exists) return ERROR_ALREADY_EXISTS;
            disposition = 1;
            break;
        case 2: // CREATE_ALWAYS
            if (exists) std::filesystem::remove_all(c.hostDir, ec);
            disposition = 1;
            break;
        case 3: // OPEN_EXISTING
            if (!exists) return ERROR_PATH_NOT_FOUND;
            break;
        case 4: // OPEN_ALWAYS
            disposition = exists ? 2 : 1;
            break;
        case 5: // TRUNCATE_EXISTING
            if (!exists) return ERROR_PATH_NOT_FOUND;
            std::filesystem::remove_all(c.hostDir, ec);
            break;
        default:
            return ERROR_INVALID_PARAMETER;
        }
        std::filesystem::create_directories(c.hostDir, ec);
        if (ec)
        {
            Log("[xam] content: could not create %s", c.hostDir.string().c_str());
            return ERROR_ACCESS_DENIED;
        }
        SetSymbolicLink(root, c.guestDir);
        if (pDisposition) St32(pDisposition, disposition);
        if (pLicense) St32(pLicense, 0);
        Log("[xam] content %s '%s' as %s", disposition == 1 ? "created" : "opened", c.guestDir.c_str(), root.c_str());
        return ERROR_SUCCESS;
    }, nullptr, true));
}

SMR_IMPORT(XamContentClose)
{ XAM_TRACE("XamContentClose");
    // (LPCSTR RootName, PXOVERLAPPED)
    const std::string root = RootLink(Arg32(ctx, 0));
    Ret(ctx, CompleteDeferred(Arg32(ctx, 1), [root]() -> uint32_t {
        return RemoveSymbolicLink(root) ? ERROR_SUCCESS : ERROR_NOT_FOUND;
    }, nullptr, true));
}

SMR_IMPORT(XamContentGetCreator)
{ XAM_TRACE("XamContentGetCreator");
    // (DWORD UserIndex, XCONTENT_DATA*, PBOOL IsCreator, PXUID Creator, PXOVERLAPPED)
    const uint32_t user = Arg32(ctx, 0), pData = Arg32(ctx, 1), pIsCreator = Arg32(ctx, 2), pXuid = Arg32(ctx, 3);
    const ContentRef c = ContentLocation(user, pData);
    Ret(ctx, CompleteDeferred(Arg32(ctx, 4), [=]() -> uint32_t {
        std::error_code ec;
        if (!std::filesystem::is_directory(c.hostDir, ec))
            return ERROR_PATH_NOT_FOUND;
        if (pIsCreator) St32(pIsCreator, 1);
        if (pXuid) St64(pXuid, kLocalXuid);
        return ERROR_SUCCESS;
    }, nullptr, true));
}

SMR_IMPORT(XamContentGetDeviceState)
{ XAM_TRACE("XamContentGetDeviceState");
    // (DWORD DeviceId, PXOVERLAPPED)
    Ret(ctx, Complete(Arg32(ctx, 1), ERROR_SUCCESS));
}

// ================================================================ audio (driver in audio/audio.cpp)
SMR_IMPORT(XAudioGetSpeakerConfig) { XAM_TRACE("XAudioGetSpeakerConfig"); if (Arg32(ctx, 0)) St32(Arg32(ctx, 0), 0x00010001); Ret(ctx, 0); }


// ================================================================ network (offline)
// The port is offline-only: networking initialises but every socket operation fails.
static uint32_t g_wsaError = 10050; // WSAENETDOWN

SMR_IMPORT(NetDll_XNetStartup) { XAM_TRACE("NetDll_XNetStartup"); Ret(ctx, 0); }
SMR_IMPORT(NetDll_XNetCleanup) { XAM_TRACE("NetDll_XNetCleanup"); Ret(ctx, 0); }
SMR_IMPORT(NetDll_WSAStartup)
{ XAM_TRACE("NetDll_WSAStartup");
    // (caller, WORD Version, LPWSADATA)
    if (Arg32(ctx, 2)) memset(G(Arg32(ctx, 2)), 0, 0x190);
    Ret(ctx, 0);
}
SMR_IMPORT(NetDll_WSACleanup) { XAM_TRACE("NetDll_WSACleanup"); Ret(ctx, 0); }
SMR_IMPORT(NetDll_WSAGetLastError) { XAM_TRACE("NetDll_WSAGetLastError"); Ret(ctx, g_wsaError); }
SMR_IMPORT(NetDll_socket) { XAM_TRACE("NetDll_socket"); Ret(ctx, 0xFFFFFFFF); }
SMR_IMPORT(NetDll_XNetGetTitleXnAddr) { XAM_TRACE("NetDll_XNetGetTitleXnAddr"); if (Arg32(ctx, 1)) memset(G(Arg32(ctx, 1)), 0, 0x24); Ret(ctx, 1 /* XNET_GET_XNADDR_NONE */); }
SMR_IMPORT(NetDll_XNetQosListen) { XAM_TRACE("NetDll_XNetQosListen"); Ret(ctx, g_wsaError); }
SMR_IMPORT(NetDll_XNetQosLookup) { XAM_TRACE("NetDll_XNetQosLookup"); Ret(ctx, g_wsaError); }
SMR_IMPORT(NetDll_XNetQosRelease) { XAM_TRACE("NetDll_XNetQosRelease"); Ret(ctx, 0); }
SMR_IMPORT(NetDll_XNetDnsLookup) { XAM_TRACE("NetDll_XNetDnsLookup"); Ret(ctx, g_wsaError); }
SMR_IMPORT(NetDll_XNetDnsRelease) { XAM_TRACE("NetDll_XNetDnsRelease"); Ret(ctx, 0); }

// ================================================================ audio settings (system mixer)
SMR_IMPORT(XAudioGetVoiceCategoryVolume)
{ XAM_TRACE("XAudioGetVoiceCategoryVolume");
    // (DWORD Category, float* Volume)
    if (Arg32(ctx, 1)) StF32(Arg32(ctx, 1), 1.0f);
    Ret(ctx, 0);
}
SMR_IMPORT(XAudioEnableDucker) { XAM_TRACE("XAudioEnableDucker"); Ret(ctx, 0); }
SMR_IMPORT(XAudioGetDuckerLevel) { XAM_TRACE("XAudioGetDuckerLevel"); if (Arg32(ctx, 0)) StF32(Arg32(ctx, 0), 1.0f); Ret(ctx, 0); }
SMR_IMPORT(XAudioGetDuckerThreshold) { XAM_TRACE("XAudioGetDuckerThreshold"); if (Arg32(ctx, 0)) StF32(Arg32(ctx, 0), 0.0f); Ret(ctx, 0); }
SMR_IMPORT(XAudioGetDuckerAttackTime) { XAM_TRACE("XAudioGetDuckerAttackTime"); if (Arg32(ctx, 0)) St32(Arg32(ctx, 0), 0); Ret(ctx, 0); }
SMR_IMPORT(XAudioGetDuckerHoldTime) { XAM_TRACE("XAudioGetDuckerHoldTime"); if (Arg32(ctx, 0)) St32(Arg32(ctx, 0), 0); Ret(ctx, 0); }
SMR_IMPORT(XAudioGetDuckerReleaseTime) { XAM_TRACE("XAudioGetDuckerReleaseTime"); if (Arg32(ctx, 0)) St32(Arg32(ctx, 0), 0); Ret(ctx, 0); }

