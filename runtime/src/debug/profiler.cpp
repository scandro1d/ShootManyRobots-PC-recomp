// SMR_PROFILE=1 (diagnostic): samples the thread that calls VdSwap every millisecond and
// logs, every 5 s, which recompiled guest functions it was executing (host RIP -> nearest
// recompiled function start below it, via PPCFuncMappings).
#include <windows.h>
#include <timeapi.h>
#pragma comment(lib, "winmm.lib")

#include <ppc_config.h>
#include <ppc_context.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <thread>
#include <vector>

namespace smr
{
    void Log(const char* fmt, ...);
}

namespace
{
    std::atomic<HANDLE> g_target{ nullptr };

    struct Fn
    {
        uintptr_t host;
        uint32_t guest;
    };

    void SamplerThread()
    {
        std::vector<Fn> fns;
        for (PPCFuncMapping* m = PPCFuncMappings; m->guest; m++)
            fns.push_back({ reinterpret_cast<uintptr_t>(m->host), uint32_t(m->guest) });
        std::sort(fns.begin(), fns.end(), [](const Fn& a, const Fn& b) { return a.host < b.host; });
        const uintptr_t exeBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        timeBeginPeriod(1);

        std::map<uint64_t, uint32_t> counts; // guest fn (or 1<<32 | exe offset bucket) -> samples
        uint32_t total = 0;
        auto last = std::chrono::steady_clock::now();
        for (;;)
        {
            Sleep(1);
            HANDLE t = g_target.load();
            if (!t)
                continue;
            if (SuspendThread(t) == DWORD(-1))
                continue;
            CONTEXT c{};
            c.ContextFlags = CONTEXT_CONTROL;
            const bool ok = GetThreadContext(t, &c) != 0;
            ResumeThread(t);
            if (!ok)
                continue;
            const uintptr_t rip = c.Rip;
            auto it = std::upper_bound(fns.begin(), fns.end(), rip, [](uintptr_t v, const Fn& f) { return v < f.host; });
            uint64_t key;
            if (it != fns.begin() && rip - std::prev(it)->host < 0x8000)
                key = std::prev(it)->guest;
            else if (rip >= exeBase && rip < exeBase + 0x10000000)
                key = (1ull << 32) | ((rip - exeBase) & ~0xFFFull); // host runtime code, 4 KB bucket
            else
                key = 2ull << 32; // other module (Windows, driver)
            counts[key]++;
            total++;

            const auto now = std::chrono::steady_clock::now();
            if (now - last >= std::chrono::seconds(5))
            {
                last = now;
                std::vector<std::pair<uint64_t, uint32_t>> v(counts.begin(), counts.end());
                std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.second > b.second; });
                FILETIME c0, e0, k, u;
                GetThreadTimes(t, &c0, &e0, &k, &u);
                const uint64_t cpu = (uint64_t(k.dwHighDateTime) << 32 | k.dwLowDateTime) +
                                     (uint64_t(u.dwHighDateTime) << 32 | u.dwLowDateTime);
                static uint64_t lastCpu = cpu;
                smr::Log("[profile] swap thread, %u samples, CPU busy %.0f%% of the last 5 s:", total,
                         (cpu - lastCpu) / 1e7 / 5.0 * 100.0);
                lastCpu = cpu;
                for (size_t i = 0; i < v.size() && i < 15; i++)
                {
                    const double pct = 100.0 * v[i].second / total;
                    if (v[i].first >> 32 == 0)
                        smr::Log("[profile]   %5.1f%%  sub_%08X", pct, uint32_t(v[i].first));
                    else if (v[i].first >> 32 == 1)
                        smr::Log("[profile]   %5.1f%%  host exe+%X", pct, uint32_t(v[i].first));
                    else
                        smr::Log("[profile]   %5.1f%%  other module", pct);
                }
                counts.clear();
                total = 0;
            }
        }
    }
}

namespace smr::debug
{
    // Called on the thread to profile (VdSwap). Starts the sampler on first use.
    void ProfileThisThread()
    {
        static const bool enabled = getenv("SMR_PROFILE") != nullptr;
        if (!enabled || g_target.load())
            return;
        HANDLE h = nullptr;
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h,
                        THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0);
        g_target = h;
        std::thread(SamplerThread).detach();
    }
}
