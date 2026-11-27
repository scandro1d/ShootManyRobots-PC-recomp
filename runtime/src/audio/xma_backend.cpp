// Real XMA decoding: one Xenia XmaContextMaster (FFmpeg xmaframes decoder) per hardware
// context. Kept in its own file so Xenia's headers stay apart from the kernel headers;
// audio/xma.cpp owns the register block, allocation and the decoder thread.
#include "xenia/apu/xma_context_master.h"

#include <memory>

namespace smr
{
    extern xe::Memory* g_memory;
    void Log(const char* fmt, ...);
}

namespace smr::xma
{
    namespace
    {
        std::unique_ptr<xe::apu::XmaContextMaster> g_contexts[320];
    }

    bool SetupContexts(uint32_t count, uint32_t firstGuestPtr, uint32_t contextSize)
    {
        for (uint32_t i = 0; i < count; i++)
        {
            g_contexts[i] = std::make_unique<xe::apu::XmaContextMaster>();
            if (g_contexts[i]->Setup(i, g_memory, firstGuestPtr + i * contextSize))
            {
                Log("[xma] decoder setup failed for context %u (FFmpeg XMA codec missing?)", i);
                return false;
            }
        }
        return true;
    }

    void Allocate(uint32_t i) { g_contexts[i]->set_is_allocated(true); }
    void Release(uint32_t i)
    {
        if (g_contexts[i]->is_allocated())
            g_contexts[i]->Release();
    }
    void Enable(uint32_t i) { g_contexts[i]->Enable(); }
    void Disable(uint32_t i)
    {
        g_contexts[i]->Disable();
        g_contexts[i]->Block(false); // wait for the decoder thread to leave this context
    }
    void Clear(uint32_t i) { g_contexts[i]->Clear(); }
    bool Work(uint32_t i) { return g_contexts[i]->Work(); }
}
