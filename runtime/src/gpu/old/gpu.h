// Xenos GPU front end: register file, PM4 command processor, interrupts, swaps.
// Phase 4a: command streams are fully parsed and every synchronisation side
// effect (fences, waits, interrupts, swaps) is honoured; draws are only counted.
#pragma once
#include <atomic>
#include <cstdint>

namespace smr::gpu
{
    // Xenos register indices (dword index; MMIO address = 0x7FC80000 + index * 4).
    enum Reg : uint32_t
    {
        CP_RB_BASE = 0x01C0,
        CP_RB_CNTL = 0x01C1,
        CP_RB_RPTR_ADDR = 0x01C3,
        CP_RB_RPTR = 0x01C4,
        CP_RB_WPTR = 0x01C5,
        SCRATCH_UMSK = 0x01DC,
        SCRATCH_ADDR = 0x01DD,
        SCRATCH_REG0 = 0x0578,
        RBBM_STATUS = 0x05D0,
        RB_EDRAM_TIMING = 0x0F00,
        RB_BC_CONTROL = 0x0F01,
        D1MODE_V_COUNTER = 0x194C,
        D1MODE_INTERRUPT_STATUS = 0x1951,
        D1MODE_VIEWPORT_SIZE = 0x1961,
    };

    struct Stats
    {
        std::atomic<uint64_t> swaps{ 0 };
        std::atomic<uint64_t> draws{ 0 };
        std::atomic<uint64_t> packets{ 0 };
        std::atomic<uint64_t> vblanks{ 0 };
        std::atomic<uint32_t> drawsLastFrame{ 0 };
        std::atomic<uint32_t> frontBuffer{ 0 }, width{ 0 }, height{ 0 };
    };
    extern Stats g_stats;

    void Initialize();             // commits the register block; call before the game starts
    uint32_t ReadRegister(uint32_t index);
}
