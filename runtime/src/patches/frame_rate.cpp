// Frame rate. The game's main loop ends each frame in sub_824101B0(limiter): it asks
// sub_82410010 for the target rate (the display refresh, 60, halved while it is above
// limiter->maxFps (+80, an int the game sets to 30) + 1), does background work until
// 1000 / rate ms have passed, then stores the real elapsed time (capped at 0.1 s) as the
// frame's delta time. Game logic runs on that delta time, so a higher rate makes frames
// shorter, not the game faster.
// The main loop reaches the limiter through the stub sub_824102B0 (a plain branch); that is
// hooked because an override only takes effect for calls from other recompiled source files.
// sub_ symbols have C++ linkage, __imp__ ones C linkage.
#include "../kernel/kernel.h"

#include <atomic>
#include <cstdlib>

extern "C" PPC_FUNC(__imp__sub_824102B0);

namespace smr::patches
{
    void SkipIntroTick(PPCContext& ctx, uint8_t* base);

    std::atomic<uint32_t> g_maxFps{ 0 }; // 0 = the game's own choice (30)

    void SetMaxFrameRate(uint32_t fps) { g_maxFps = fps; }
}

PPC_FUNC(sub_824102B0)
{
    constexpr uint32_t kMaxFpsOffset = 80;
    const uint32_t limiter = ctx.r3.u32;
    const uint32_t wanted = smr::patches::g_maxFps.load(std::memory_order_relaxed);
    const uint32_t current = PPC_LOAD_U32(limiter + kMaxFpsOffset);
    if (wanted && current != wanted)
    {
        smr::Log("[fps] frame rate cap %u -> %u", current, wanted);
        PPC_STORE_U32(limiter + kMaxFpsOffset, wanted);
    }
    smr::patches::SkipIntroTick(ctx, base);
    __imp__sub_824102B0(ctx, base);
}
