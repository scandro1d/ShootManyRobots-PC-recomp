#include "memory.h"
#include "kernel/kernel.h"

#include "xenia/memory.h"

namespace smr
{
    uint8_t* g_base = nullptr;
    xe::Memory* g_memory = nullptr;

    GuestHeap g_virtualHeap("virtual", kVirtualHeapBase);
    GuestHeap g_physicalHeap("physical", kPhysicalHeapBase);

    namespace
    {
        constexpr uint32_t kRW = xe::kMemoryProtectRead | xe::kMemoryProtectWrite;
        constexpr uint32_t kReserveCommit = xe::kMemoryAllocationReserve | xe::kMemoryAllocationCommit;
    }

    bool ReserveGuestMemory()
    {
        g_memory = new xe::Memory();
        if (!g_memory->Initialize())
        {
            Log("[mem] xe::Memory initialisation failed");
            return false;
        }
        g_base = g_memory->virtual_membase();
        return true;
    }

    void CommitGuest(uint32_t addr, uint32_t size)
    {
        if (!size)
            return;
        xe::BaseHeap* heap = g_memory->LookupHeap(addr);
        if (!heap)
            Fatal("No guest heap contains %08X", addr);
        const uint32_t page = heap->page_size();
        const uint32_t start = addr & ~(page - 1);
        const uint32_t end = (addr + size + page - 1) & ~(page - 1);
        if (!heap->AllocFixed(start, end - start, page, kReserveCommit, kRW))
            Fatal("Failed to commit guest memory %08X+%X", addr, size);
    }

    xe::BaseHeap* GuestHeap::Heap() { return g_memory->LookupHeap(m_probe); }

    uint32_t GuestHeap::Alloc(uint32_t size, uint32_t align)
    {
        xe::BaseHeap* heap = Heap();
        const uint32_t page = heap->page_size();
        size = (std::max<uint32_t>(size, 1) + page - 1) & ~(page - 1);
        uint32_t addr = 0;
        if (!heap->Alloc(size, std::max(align, page), kReserveCommit, kRW, false, &addr))
        {
            Log("[mem] %s heap: allocation of 0x%X failed", m_name, size);
            return 0;
        }
        memset(g_base + addr, 0, size);
        return addr;
    }

    uint32_t GuestHeap::AllocAt(uint32_t addr, uint32_t size)
    {
        xe::BaseHeap* heap = Heap();
        const uint32_t page = heap->page_size();
        addr &= ~(page - 1);
        size = (std::max<uint32_t>(size, 1) + page - 1) & ~(page - 1);
        if (!heap->AllocFixed(addr, size, page, kReserveCommit, kRW))
            return 0;
        memset(g_base + addr, 0, size);
        return addr;
    }

    bool GuestHeap::Free(uint32_t addr) { return Heap()->Release(addr); }

    uint32_t GuestHeap::SizeOf(uint32_t addr)
    {
        uint32_t base = addr, size = 0;
        if (!Heap()->QueryBaseAndSize(&base, &size) || base != addr)
            return 0;
        return size;
    }

    bool GuestHeap::Find(uint32_t addr, uint32_t& blockBase, uint32_t& blockSize)
    {
        if (!Contains(addr))
            return false;
        xe::HeapAllocationInfo info;
        if (!Heap()->QueryRegionInfo(addr, &info) || !(info.state & xe::kMemoryAllocationCommit))
            return false;
        blockBase = info.allocation_base;
        blockSize = info.allocation_size;
        return true;
    }

    bool GuestHeap::Contains(uint32_t addr)
    {
        xe::BaseHeap* heap = Heap();
        return addr - heap->heap_base() < heap->heap_size();
    }

    uint64_t GuestHeap::BytesInUse()
    {
        xe::BaseHeap* heap = Heap();
        return uint64_t(heap->reserved_page_count()) * heap->page_size();
    }

    uint32_t AllocKernelObject(uint32_t size)
    {
        const uint32_t a = g_memory->SystemHeapAlloc(std::max<uint32_t>(size, 16), 16);
        if (!a)
            Fatal("Out of guest memory allocating a kernel object");
        memset(g_base + a, 0, size);
        return a;
    }
}
