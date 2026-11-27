#include "gpu.h"
#include "../kernel/kernel.h"
#include "../kernel/threads.h"
#include "../memory.h"

#include <windows.h>

#include <bitset>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

using namespace smr;

namespace smr::gpu
{
    Stats g_stats;

    namespace
    {
        // ------------------------------------------------------------ state
        uint32_t g_regs[kGpuRegisterCount];          // command-processor view of registers

        std::atomic<uint32_t> g_rbBase{ 0 };         // guest address of the primary ring
        std::atomic<uint32_t> g_rbSizeDwords{ 0 };
        std::atomic<uint32_t> g_rptrWriteback{ 0 };  // guest address, 0 = disabled
        uint32_t g_readIndex = 0;

        std::atomic<uint32_t> g_interruptCallback{ 0 }, g_interruptUser{ 0 };
        std::mutex g_irqLock;
        std::condition_variable g_irqCv;
        std::deque<uint32_t> g_pendingIrqs;          // CP interrupt sources

        uint32_t g_drawsThisFrame = 0;
        std::atomic<uint32_t> g_uniqueShaders[2] = {}; // distinct vertex / pixel shaders seen
        std::atomic<uint32_t> g_captureLeft{ 0 };       // SMR_CAPTURE_FRAME in progress
        std::bitset<128> g_loggedOpcodes;

        constexpr uint32_t PM4_XE_SWAP = 0x64;       // our VdSwap marker packet
        constexpr uint32_t kSwapMagic = 0x53574150;  // 'SWAP'

        uint32_t MmioAddr(uint32_t index) { return kGpuRegisterBase + index * 4; }

        // ------------------------------------------------------------ memory access with GPU endian modes
        uint32_t GpuSwap(uint32_t v, uint32_t mode)
        {
            switch (mode & 3)
            {
            case 1: return ((v & 0x00FF00FF) << 8) | ((v >> 8) & 0x00FF00FF); // 8-in-16
            case 2: return __builtin_bswap32(v);                               // 8-in-32
            case 3: return (v << 16) | (v >> 16);                              // 16-in-32
            default: return v;
            }
        }

        uint32_t ReadMemory(uint32_t physAndEndian)
        {
            uint32_t raw;
            memcpy(&raw, G(PhysicalToGuest(physAndEndian & ~3u)), 4);
            return GpuSwap(raw, physAndEndian & 3);
        }

        void WriteMemory(uint32_t physAndEndian, uint32_t value)
        {
            const uint32_t raw = GpuSwap(value, physAndEndian & 3);
            memcpy(G(PhysicalToGuest(physAndEndian & ~3u)), &raw, 4);
        }

        // ------------------------------------------------------------ registers
        void WriteRegister(uint32_t index, uint32_t value)
        {
            if (index >= kGpuRegisterCount)
                return;
            g_regs[index] = value;
            St32(MmioAddr(index), value); // visible to the CPU, as through MMIO

            if (index >= SCRATCH_REG0 && index < SCRATCH_REG0 + 8)
            {
                const uint32_t i = index - SCRATCH_REG0;
                if (g_regs[SCRATCH_UMSK] & (1u << i))
                    St32(PhysicalToGuest(g_regs[SCRATCH_ADDR] + i * 4), value);
            }
            else if (index == 0x0A31) // COHER_STATUS_HOST: we are always coherent
            {
                g_regs[index] = value & ~0x80000000u;
                St32(MmioAddr(index), g_regs[index]);
            }
        }

        // ------------------------------------------------------------ interrupts
        void QueueInterrupt(uint32_t source)
        {
            std::lock_guard l(g_irqLock);
            g_pendingIrqs.push_back(source);
            g_irqCv.notify_one();
        }

        void CallInterrupt(GuestThread& self, uint32_t source)
        {
            const uint32_t cb = g_interruptCallback.load();
            if (!cb)
                return;
            PPCContext& ctx = *self.ctx;
            ctx.r1.u64 = self.stackBase + self.stackSize - 0x100;
            ctx.r3.u64 = source;
            ctx.r4.u64 = g_interruptUser.load();
            GuestCall(ctx, cb);
        }

        void InterruptThread(GuestThread& self)
        {
            using clock = std::chrono::steady_clock;
            const auto period = std::chrono::nanoseconds(16666667); // 60 Hz vblank
            auto nextVblank = clock::now() + period;
            auto lastReport = clock::now();
            uint64_t lastSwaps = 0;

            for (;;)
            {
                uint32_t source = 0xFFFFFFFF;
                {
                    std::unique_lock l(g_irqLock);
                    g_irqCv.wait_until(l, nextVblank, [] { return !g_pendingIrqs.empty(); });
                    if (!g_pendingIrqs.empty())
                    {
                        source = g_pendingIrqs.front();
                        g_pendingIrqs.pop_front();
                    }
                }
                if (g_shutdown)
                    return;
                if (source != 0xFFFFFFFF)
                {
                    CallInterrupt(self, source);
                    continue;
                }

                // vblank
                nextVblank += period;
                if (nextVblank < clock::now())
                    nextVblank = clock::now() + period;
                g_stats.vblanks++;
                St32(MmioAddr(D1MODE_V_COUNTER), 0);
                St32(MmioAddr(D1MODE_INTERRUPT_STATUS), 1);
                CallInterrupt(self, 0);

                const auto now = clock::now();
                if (now - lastReport >= std::chrono::seconds(1))
                {
                    const uint64_t swaps = g_stats.swaps.load();
                    Log("[gpu] %llu fps, %u draws in last frame, %u+%u shaders, %llu packets total, front buffer %08X %ux%u",
                        (unsigned long long)(swaps - lastSwaps), g_stats.drawsLastFrame.load(),
                        g_uniqueShaders[0].load(), g_uniqueShaders[1].load(),
                        (unsigned long long)g_stats.packets.load(), g_stats.frontBuffer.load(),
                        g_stats.width.load(), g_stats.height.load());
                    lastSwaps = swaps;
                    lastReport = now;
                }
            }
        }

        // ------------------------------------------------------------ PM4 parsing
        struct Reader
        {
            uint32_t base;       // guest address
            uint32_t sizeDwords; // ring size (wraps) or buffer length
            uint32_t index;
            bool ring;

            uint32_t Read()
            {
                const uint32_t v = Ld32(base + index * 4);
                index++;
                if (ring && index >= sizeDwords)
                    index = 0;
                return v;
            }
            void Skip(uint32_t n)
            {
                index += n;
                if (ring)
                    index %= sizeDwords;
            }
        };

        void WriteBackReadPointer()
        {
            St32(MmioAddr(CP_RB_RPTR), g_readIndex);
            if (const uint32_t wb = g_rptrWriteback.load())
                St32(wb, g_readIndex);
        }

        bool Compare(uint32_t func, uint32_t value, uint32_t ref)
        {
            switch (func & 7)
            {
            case 0: return false;
            case 1: return value < ref;
            case 2: return value <= ref;
            case 3: return value == ref;
            case 4: return value != ref;
            case 5: return value >= ref;
            case 6: return value > ref;
            default: return true;
            }
        }

        void ExecuteBuffer(Reader& r, uint32_t endIndex);

        // ------------------------------------------------------------ capture / analysis
        // Shader microcode is identified by a 64-bit FNV-1a hash of its dwords.
        uint64_t g_currentShader[2] = {}; // [0] vertex, [1] pixel
        std::mutex g_shaderLock;
        std::unordered_map<uint64_t, uint32_t> g_knownShaders; // hash -> dword count

        void LoadShader(uint32_t type, const std::vector<uint32_t>& code)
        {
            uint64_t h = 0xCBF29CE484222325ull;
            for (uint32_t w : code)
                for (int b = 0; b < 4; b++)
                {
                    h ^= (w >> (24 - b * 8)) & 0xFF;
                    h *= 0x100000001B3ull;
                }
            const uint32_t stage = type == 1 ? 1 : 0;
            g_currentShader[stage] = h;

            std::lock_guard l(g_shaderLock);
            if (!g_knownShaders.emplace(h, uint32_t(code.size())).second)
                return;
            g_uniqueShaders[stage]++;
            if (getenv("SMR_DUMP_SHADERS"))
            {
                const std::string dir = WritableDirectory() + "\\shaders";
                CreateDirectoryA(dir.c_str(), nullptr);
                char name[64];
                snprintf(name, sizeof(name), "\\%s_%016llX.bin", stage ? "ps" : "vs", (unsigned long long)h);
                if (FILE* f = fopen((dir + name).c_str(), "wb"))
                {
                    for (uint32_t w : code)
                    {
                        const uint32_t be = __builtin_bswap32(w);
                        fwrite(&be, 4, 1, f);
                    }
                    fclose(f);
                }
            }
        }

        void CaptureDraw(uint32_t initiator, uint32_t indexBase, uint32_t indexSize)
        {
            if (!g_captureLeft.load())
                return;
            static const char* prims[] = { "none", "points", "lines", "linestrip", "tris", "tristrip", "trifan",
                                           "?7", "rects?8", "?9", "?10", "?11", "?12", "linelist?13",
                                           "quads", "quadstrip", "polygon" };
            const uint32_t prim = initiator & 0x3F;
            const uint32_t source = (initiator >> 6) & 3; // 0 DMA indices, 1 immediate, 2 auto-index
            const uint32_t modeCtl = g_regs[0x2208] & 7;  // RB_MODECONTROL: 4 = EDRAM copy (resolve)
            Log("[capture] draw %-9s n=%-5u src=%u %s | surf %08X color %08X depth %08X | vs %016llX ps %016llX%s",
                prim < 17 ? prims[prim] : "?", initiator >> 16, source, source == 0 ? "(indexed)" : "",
                g_regs[0x2000], g_regs[0x2001], g_regs[0x2002],
                (unsigned long long)g_currentShader[0], (unsigned long long)g_currentShader[1],
                modeCtl == 4 ? " | RESOLVE" : "");
            if (modeCtl == 4)
                Log("[capture]   copy control %08X dest base %08X pitch %08X info %08X", g_regs[0x2318],
                    g_regs[0x2319], g_regs[0x231A], g_regs[0x231B]);
        }

        void ExecuteType3(Reader& r, uint32_t opcode, uint32_t count)
        {
            switch (opcode)
            {
            case 0x10: // NOP
            case 0x48: // ME_INIT
            case 0x26: // WAIT_FOR_IDLE
            case 0x3B: // INVALIDATE_STATE
            case 0x5E: // CONTEXT_UPDATE
            case 0x23: // VIZ_QUERY
            case 0x50: case 0x51: case 0x52: case 0x53: // SET_BIN_*
                r.Skip(count);
                return;

            case 0x3F: // INDIRECT_BUFFER
            case 0x37: // INDIRECT_BUFFER_PFD
            {
                const uint32_t ptr = r.Read(), length = r.Read() & 0xFFFFF;
                Reader ib{ PhysicalToGuest(ptr), length, 0, false };
                ExecuteBuffer(ib, length);
                r.Skip(count - 2);
                return;
            }

            case 0x3C: // WAIT_REG_MEM
            {
                const uint32_t info = r.Read(), addr = r.Read(), ref = r.Read(), mask = r.Read();
                r.Read(); // wait interval
                for (uint32_t spins = 0;; spins++)
                {
                    const uint32_t value = (info & 0x10) ? ReadMemory(addr) : g_regs[addr & 0x7FFF];
                    if (Compare(info, value & mask, ref))
                        break;
                    if (g_shutdown)
                        throw ThreadExit{ 0 };
                    if (spins == 20000)
                        Log("[gpu] WAIT_REG_MEM stalled: %s %08X func %u ref %08X mask %08X, current %08X",
                            (info & 0x10) ? "memory" : "register", addr, info & 7, ref, mask, value);
                    WriteBackReadPointer(); // let the CPU see our progress while we wait
                    if (spins > 2000) Sleep(1); else SwitchToThread();
                }
                r.Skip(count - 5);
                return;
            }

            case 0x21: // REG_RMW
            {
                const uint32_t info = r.Read(), andMask = r.Read(), orMask = r.Read();
                const uint32_t reg = info & 0x1FFF;
                uint32_t v = g_regs[reg];
                v &= (info & 0x80000000) ? g_regs[andMask & 0x1FFF] : andMask;
                v |= (info & 0x40000000) ? g_regs[orMask & 0x1FFF] : orMask;
                WriteRegister(reg, v);
                r.Skip(count - 3);
                return;
            }

            case 0x45: // COND_WRITE
            {
                const uint32_t info = r.Read(), pollAddr = r.Read(), ref = r.Read(), mask = r.Read();
                const uint32_t writeAddr = r.Read(), data = r.Read();
                const uint32_t value = (info & 0x10) ? ReadMemory(pollAddr) : g_regs[pollAddr & 0x7FFF];
                if (Compare(info, value & mask, ref))
                {
                    if (info & 0x100)
                        WriteMemory(writeAddr, data);
                    else
                        WriteRegister(writeAddr & 0x7FFF, data);
                }
                r.Skip(count - 6);
                return;
            }

            case 0x46: // EVENT_WRITE
                WriteRegister(0x21F9 /* VGT_EVENT_INITIATOR */, r.Read() & 0x3F);
                r.Skip(count - 1);
                return;

            case 0x58: // EVENT_WRITE_SHD: write a fence value (or the swap counter) to memory
            {
                const uint32_t initiator = r.Read(), addr = r.Read(), value = r.Read();
                WriteRegister(0x21F9, initiator & 0x3F);
                const uint32_t data = (initiator >> 31) ? uint32_t(g_stats.swaps.load()) : value;
                WriteMemory(addr, data);
                if (getenv("SMR_TRACE_PM4") && g_stats.packets < 200)
                    Log("[pm4] EVENT_WRITE_SHD initiator %08X addr %08X value %08X -> wrote %08X (reads back %08X)",
                        initiator, addr, value, data, Ld32(PhysicalToGuest(addr & ~3u)));
                r.Skip(count - 3);
                return;
            }

            case 0x59: // EVENT_WRITE_EXT: screen extents for a resolve
            {
                const uint32_t initiator = r.Read(), addr = r.Read();
                WriteRegister(0x21F9, initiator & 0x3F);
                static const uint16_t extents[6] = { 0, 0x3FFF, 0, 0x3FFF, 0, 1 };
                const uint32_t dst = PhysicalToGuest(addr & ~3u);
                for (int i = 0; i < 6; i++)
                    St16(dst + i * 2, extents[i]);
                r.Skip(count - 2);
                return;
            }

            case 0x5B: // EVENT_WRITE_ZPD: occlusion query result - report "visible"
            {
                const uint32_t initiator = r.Read();
                WriteRegister(0x21F9, initiator & 0x3F);
                const uint32_t sampleAddr = g_regs[0x2312 /* RB_SAMPLE_COUNT_ADDR */];
                if (sampleAddr)
                    St32(PhysicalToGuest(sampleAddr + 4), 0xFFFFFF);
                r.Skip(count - 1);
                return;
            }

            case 0x3D: // MEM_WRITE
            {
                const uint32_t addr = r.Read();
                for (uint32_t i = 0; i + 1 < count; i++)
                    WriteMemory(addr + i * 4, r.Read());
                return;
            }

            case 0x54: // INTERRUPT
            {
                const uint32_t cpuMask = r.Read();
                for (uint32_t cpu = 0; cpu < 6; cpu++)
                    if (cpuMask & (1u << cpu))
                        QueueInterrupt(1);
                r.Skip(count - 1);
                return;
            }

            case 0x2D: // SET_CONSTANT
            {
                const uint32_t offsetType = r.Read();
                uint32_t index = offsetType & 0x7FF;
                switch ((offsetType >> 16) & 0xFF)
                {
                case 0: index += 0x4000; break; // ALU constants
                case 1: index += 0x4800; break; // fetch constants
                case 2: index += 0x4900; break; // bool constants
                case 3: index += 0x4908; break; // loop constants
                case 4: index += 0x2000; break; // registers
                }
                for (uint32_t i = 0; i + 1 < count; i++)
                    WriteRegister(index + i, r.Read());
                return;
            }

            case 0x55: // SET_CONSTANT2
            case 0x56: // SET_SHADER_CONSTANTS
            {
                const uint32_t index = r.Read() & 0xFFFF;
                for (uint32_t i = 0; i + 1 < count; i++)
                    WriteRegister(index + i, r.Read());
                return;
            }

            case 0x2F: // LOAD_ALU_CONSTANT: copy constants from memory
            {
                const uint32_t addr = r.Read() & 0x3FFFFFFF, offsetType = r.Read(), size = r.Read() & 0xFFF;
                uint32_t index = offsetType & 0x7FF;
                switch ((offsetType >> 16) & 0xFF)
                {
                case 0: index += 0x4000; break;
                case 1: index += 0x4800; break;
                case 2: index += 0x4900; break;
                case 3: index += 0x4908; break;
                case 4: index += 0x2000; break;
                }
                for (uint32_t i = 0; i < size; i++)
                    WriteRegister(index + i, Ld32(PhysicalToGuest(addr) + i * 4));
                r.Skip(count - 3);
                return;
            }

            case 0x22: // DRAW_INDX: viz query, initiator, [index base, index size]
            case 0x36: // DRAW_INDX_2: initiator, [immediate indices]
            {
                uint32_t used = 0;
                if (opcode == 0x22) { r.Read(); used++; }
                const uint32_t initiator = r.Read();
                used++;
                uint32_t indexBase = 0, indexSize = 0;
                if (opcode == 0x22 && count >= 4) { indexBase = r.Read(); indexSize = r.Read(); used += 2; }
                r.Skip(count - used);
                WriteRegister(0x21FC /* VGT_DRAW_INITIATOR */, initiator);
                g_stats.draws++;
                g_drawsThisFrame++;
                CaptureDraw(initiator, indexBase, indexSize);
                return;
            }

            case 0x27: // IM_LOAD: shader microcode from memory
            {
                const uint32_t addrType = r.Read(), startSize = r.Read();
                r.Skip(count - 2);
                const uint32_t dwords = startSize & 0xFFFF;
                std::vector<uint32_t> code(dwords);
                for (uint32_t i = 0; i < dwords; i++)
                    code[i] = Ld32(PhysicalToGuest((addrType & ~3u) + i * 4));
                LoadShader(addrType & 3, code);
                return;
            }

            case 0x2B: // IM_LOAD_IMMEDIATE: shader microcode inline
            {
                const uint32_t type = r.Read(), startSize = r.Read();
                const uint32_t dwords = std::min(startSize & 0xFFFF, count - 2);
                std::vector<uint32_t> code(dwords);
                for (uint32_t i = 0; i < dwords; i++)
                    code[i] = r.Read();
                r.Skip(count - 2 - dwords);
                LoadShader(type & 3, code);
                return;
            }

            case PM4_XE_SWAP:
            {
                const uint32_t magic = r.Read();
                const uint32_t front = r.Read(), width = r.Read(), height = r.Read();
                r.Skip(count - 4);
                if (magic != kSwapMagic)
                    return;
                g_stats.frontBuffer = front;
                g_stats.width = width;
                g_stats.height = height;
                g_stats.drawsLastFrame = g_drawsThisFrame;
                g_drawsThisFrame = 0;
                g_stats.swaps++;
                if (g_captureLeft.load())
                {
                    Log("[capture] ---- swap: front buffer %08X %ux%u", front, width, height);
                    g_captureLeft = 0;
                }
                if (const char* cf = getenv("SMR_CAPTURE_FRAME"))
                    if (g_stats.swaps.load() == strtoull(cf, nullptr, 10))
                    {
                        Log("[capture] ==== frame %llu ====", (unsigned long long)g_stats.swaps.load());
                        g_captureLeft = 1;
                    }
                return;
            }

            default:
                if (opcode < 128 && !g_loggedOpcodes[opcode])
                {
                    g_loggedOpcodes[opcode] = true;
                    Log("[gpu] unhandled PM4 type-3 opcode 0x%02X (%u dwords)", opcode, count);
                }
                r.Skip(count);
                return;
            }
        }

        void ExecutePacket(Reader& r)
        {
            const uint64_t n = g_stats.packets++;
            const uint32_t header = r.Read();
            if (n < 100 && getenv("SMR_TRACE_PM4"))
                Log("[pm4] #%llu %s@%08X header %08X type %u op %02X count %u", (unsigned long long)n,
                    r.ring ? "ring" : "ib", r.base + (r.index - 1) * 4, header, header >> 30, (header >> 8) & 0x7F,
                    ((header >> 16) & 0x3FFF) + 1);
            switch (header >> 30)
            {
            case 0: // register writes
            {
                const uint32_t base = header & 0x7FFF;
                const uint32_t count = ((header >> 16) & 0x3FFF) + 1;
                const bool oneReg = (header >> 15) & 1;
                for (uint32_t i = 0; i < count; i++)
                    WriteRegister(oneReg ? base : base + i, r.Read());
                return;
            }
            case 1: // two registers
            {
                const uint32_t a = r.Read(), b = r.Read();
                WriteRegister(header & 0x7FF, a);
                WriteRegister((header >> 11) & 0x7FF, b);
                return;
            }
            case 2: // nop
                return;
            case 3:
                ExecuteType3(r, (header >> 8) & 0x7F, ((header >> 16) & 0x3FFF) + 1);
                return;
            }
        }

        void ExecuteBuffer(Reader& r, uint32_t endIndex)
        {
            while (r.index < endIndex)
                ExecutePacket(r);
        }

        void CommandProcessorThread()
        {
            for (;;)
            {
                if (g_shutdown)
                    return;
                const uint32_t base = g_rbBase.load(), size = g_rbSizeDwords.load();
                if (!base || !size)
                {
                    Sleep(1);
                    continue;
                }
                const uint32_t wptr = Ld32(MmioAddr(CP_RB_WPTR)) % size;
                if (wptr == g_readIndex)
                {
                    SwitchToThread();
                    continue;
                }
                Reader r{ base, size, g_readIndex, true };
                try
                {
                    while (r.index != wptr)
                    {
                        ExecutePacket(r);
                        g_readIndex = r.index;
                    }
                }
                catch (const ThreadExit&)
                {
                    return;
                }
                WriteBackReadPointer();
            }
        }
    }

    uint32_t ReadRegister(uint32_t index) { return index < kGpuRegisterCount ? g_regs[index] : 0; }

    void Initialize()
    {
        CommitGuest(kGpuRegisterBase, kGpuRegisterCount * 4);
        // Values titles read back from the hardware (see Xenia's register handling).
        WriteRegister(RB_EDRAM_TIMING, 0x08100748);
        WriteRegister(RB_BC_CONTROL, 0x0000200E);
        WriteRegister(D1MODE_VIEWPORT_SIZE, (1280u << 16) | 720u);
        WriteRegister(RBBM_STATUS, 0x00000000); // idle
        std::thread(CommandProcessorThread).detach();
        CreateSystemThread("gpu interrupts", InterruptThread);
    }
}

// ================================================================ Vd* imports
using namespace smr::gpu;

SMR_IMPORT(VdInitializeEngines) { Log("[gpu] VdInitializeEngines"); Ret(ctx, 1); }
SMR_IMPORT(VdShutdownEngines) { Ret(ctx, 0); }

SMR_IMPORT(VdSetGraphicsInterruptCallback)
{
    g_interruptCallback = Arg32(ctx, 0);
    g_interruptUser = Arg32(ctx, 1);
    Log("[gpu] interrupt callback %08X user %08X", Arg32(ctx, 0), Arg32(ctx, 1));
    Ret(ctx, 0);
}

SMR_IMPORT(VdInitializeRingBuffer)
{
    // (physical address, log2(size in qwords))
    const uint32_t sizeBytes = 1u << (Arg32(ctx, 1) + 3);
    g_rbBase = PhysicalToGuest(Arg32(ctx, 0));
    g_rbSizeDwords = sizeBytes / 4;
    g_readIndex = 0;
    Log("[gpu] ring buffer at %08X, %u bytes", g_rbBase.load(), sizeBytes);
    Ret(ctx, 0);
}

SMR_IMPORT(VdEnableRingBufferRPtrWriteBack)
{
    // (physical address, log2(block size))
    g_rptrWriteback = PhysicalToGuest(Arg32(ctx, 0));
    Log("[gpu] read pointer write-back to %08X", g_rptrWriteback.load());
    Ret(ctx, 0);
}

SMR_IMPORT(VdSetSystemCommandBufferGpuIdentifierAddress) { Ret(ctx, 0); }

SMR_IMPORT(VdGetSystemCommandBuffer)
{
    // (PVOID* Buffer, PDWORD Size): titles only use this for bookkeeping
    if (Arg32(ctx, 0)) St32(Arg32(ctx, 0), 0xBEEF0000);
    if (Arg32(ctx, 1)) St32(Arg32(ctx, 1), 0xBEEF0001);
    Ret(ctx, 0);
}

SMR_IMPORT(VdInitializeScalerCommandBuffer)
{
    // (..., PVOID Dest (arg 9), DWORD DwordCount?) - fill with type-2 NOPs so the CP skips it
    const uint32_t dest = Arg32(ctx, 9);
    LogImport("VdInitializeScalerCommandBuffer", "dest %08X", dest);
    if (dest)
        for (uint32_t i = 0; i < 0x1CC / 4; i++)
            St32(dest + i * 4, 0x80000000);
    Ret(ctx, 0x1CC / 4);
}

SMR_IMPORT(VdSwap)
{
    // (PVOID BufferPtr, PVOID FetchPtr, PVOID, PDWORD, PDWORD, PDWORD FrontBufferPtr,
    //  PDWORD TextureFormatPtr, PDWORD ColorSpacePtr, PDWORD Width, PDWORD Height)
    const uint32_t buffer = Arg32(ctx, 0), fetch = Arg32(ctx, 1);
    uint32_t front = Arg32(ctx, 5) ? Ld32(Arg32(ctx, 5)) : 0;
    uint32_t width = Arg32(ctx, 8) ? Ld32(Arg32(ctx, 8)) : 0;
    uint32_t height = Arg32(ctx, 9) ? Ld32(Arg32(ctx, 9)) : 0;
    if (fetch)
    {
        // texture fetch constant: base address in dword 1, size in dword 2
        const uint32_t d1 = Ld32(fetch + 4), d2 = Ld32(fetch + 8);
        if (!front) front = d1 & 0xFFFFF000;
        if (!width) width = (d2 & 0x1FFF) + 1;
        if (!height) height = ((d2 >> 13) & 0x1FFF) + 1;
    }
    // Replace the 64 dwords the title reserved with our swap marker packet.
    St32(buffer + 0, 0xC0000000u | ((63u - 1) << 16) | (0x64u << 8));
    St32(buffer + 4, 0x53574150);
    St32(buffer + 8, front);
    St32(buffer + 12, width);
    St32(buffer + 16, height);
    for (uint32_t i = 5; i < 64; i++)
        St32(buffer + i * 4, 0);
    Ret(ctx, 0);
}

SMR_IMPORT(VdIsHSIOTrainingSucceeded) { Ret(ctx, 1); }
SMR_IMPORT(VdPersistDisplay) { if (Arg32(ctx, 1)) St32(Arg32(ctx, 1), 0); Ret(ctx, 0); }
SMR_IMPORT(VdRetrainEDRAM) { Ret(ctx, 0); }
SMR_IMPORT(VdRetrainEDRAMWorker) { Ret(ctx, 0); }
SMR_IMPORT(VdEnableDisableClockGating) { Ret(ctx, 0); }
SMR_IMPORT(VdSetDisplayMode) { Ret(ctx, 0); }
SMR_IMPORT(VdSetDisplayModeOverride) { Ret(ctx, 0); }
SMR_IMPORT(VdCallGraphicsNotificationRoutines) { Ret(ctx, 0); }
