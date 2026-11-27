// Guest address space, provided by Xenia's xe::Memory.
//
// xe::Memory maps the 4 GB guest space (plus 512 MB of physical memory, aliased at
// 0xA0000000 / 0xC0000000 / 0xE0000000), manages page-granular heaps, traps MMIO
// ranges (GPU and audio registers) and tracks CPU writes to GPU-cached pages. The
// recompiled code addresses guest memory as g_base + address.
#pragma once
#include <cstdint>

namespace xe
{
    class Memory;
    class BaseHeap;
}

namespace smr
{
    extern xe::Memory* g_memory;

    // Guest memory map (Xenia's heaps):
    //   0x00010000 - 0x3FFFFFFF  4 KB pages  (kernel objects, small system allocations)
    //   0x40000000 - 0x7EFFFFFF  64 KB pages (NtAllocateVirtualMemory, pools, stacks)
    //   0x7F000000 - 0x7FC7FFFF  physical-backed, used by the GPU for write-back
    //   0x7FC80000 - 0x7FC9FFFF  GPU registers (MMIO, handled by Xenia's GraphicsSystem)
    //   0x7FEA0000 - 0x7FEAFFFF  audio / XMA registers (MMIO, handled by audio/xma.cpp)
    //   0x80000000 - 0x8FFFFFFF  64 KB pages (the XEX image + indirect-call table)
    //   0xA0000000 - 0xBFFFFFFF  physical memory, 64 KB pages (MmAllocatePhysicalMemoryEx)
    constexpr uint32_t kVirtualHeapBase = 0x40000000;
    constexpr uint32_t kPhysicalHeapBase = 0xA0000000;
    constexpr uint32_t kAudioRegisterBase = 0x7FEA0000;
    constexpr uint32_t kAudioRegisterSize = 0x10000;

    // GPU addresses are physical; 0xA0000000 + physical is always a valid alias.
    inline uint32_t PhysicalToGuest(uint32_t phys) { return 0xA0000000u | (phys & 0x1FFFFFFFu); }

    bool ReserveGuestMemory();
    // Reserve + commit a fixed range (the image and the call table).
    void CommitGuest(uint32_t addr, uint32_t size);

    // Thin wrapper over one of Xenia's heaps (selected by an address inside it).
    class GuestHeap
    {
    public:
        GuestHeap(const char* name, uint32_t anyAddressInHeap) : m_name(name), m_probe(anyAddressInHeap) {}

        uint32_t Alloc(uint32_t size, uint32_t align = 0); // committed, zeroed; 0 on failure
        uint32_t AllocAt(uint32_t addr, uint32_t size);
        bool Free(uint32_t addr);
        uint32_t SizeOf(uint32_t addr);                    // 0 unless addr starts an allocation
        bool Find(uint32_t addr, uint32_t& blockBase, uint32_t& blockSize);
        bool Contains(uint32_t addr);
        uint64_t BytesInUse();

    private:
        xe::BaseHeap* Heap();
        const char* m_name;
        uint32_t m_probe;
    };

    extern GuestHeap g_virtualHeap;
    extern GuestHeap g_physicalHeap;

    // Small zeroed allocation for kernel-side structures the game can see (4 KB heap).
    uint32_t AllocKernelObject(uint32_t size);
}
