#include "kernel.h"
#include "../memory.h"

using namespace smr;

namespace
{
    constexpr uint32_t MEM_COMMIT = 0x1000, MEM_RESERVE = 0x2000, MEM_DECOMMIT = 0x4000, MEM_RELEASE = 0x8000;
    constexpr uint32_t MEM_LARGE_PAGES = 0x20000000, MEM_16MB_PAGES = 0x80000000;
    constexpr uint32_t PAGE_READWRITE = 0x04, PAGE_EXECUTE_READ = 0x20;

    GuestHeap& HeapFor(uint32_t addr)
    {
        return g_physicalHeap.Contains(addr) ? g_physicalHeap : g_virtualHeap;
    }
}

SMR_IMPORT(NtAllocateVirtualMemory)
{
    // (PVOID* BaseAddress, PSIZE_T RegionSize, ULONG AllocationType, ULONG Protect, BOOLEAN DebugMemory)
    const uint32_t pBase = Arg32(ctx, 0), pSize = Arg32(ctx, 1), type = Arg32(ctx, 2);
    uint32_t addr = Ld32(pBase), size = Ld32(pSize);
    if (!size) { Ret(ctx, STATUS_INVALID_PARAMETER); return; }

    const uint32_t granule = (type & (MEM_LARGE_PAGES | MEM_16MB_PAGES)) ? 0x10000 : 0x1000;
    size = (size + granule - 1) & ~(granule - 1);

    if (addr)
    {
        // Committing inside an existing reservation, or reserving at a fixed address.
        uint32_t blockBase, blockSize;
        if (g_virtualHeap.Find(addr, blockBase, blockSize))
        {
            St32(pSize, size);
            Ret(ctx, STATUS_SUCCESS);
            return;
        }
        if (!g_virtualHeap.AllocAt(addr, size))
        {
            Log("[mem] NtAllocateVirtualMemory at %08X size %X failed", addr, size);
            Ret(ctx, STATUS_NO_MEMORY);
            return;
        }
    }
    else
    {
        addr = g_virtualHeap.Alloc(size, 0x10000);
        if (!addr) { Ret(ctx, STATUS_NO_MEMORY); return; }
    }
    St32(pBase, addr);
    St32(pSize, size);
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(NtFreeVirtualMemory)
{
    // (PVOID* BaseAddress, PSIZE_T RegionSize, ULONG FreeType, BOOLEAN DebugMemory)
    const uint32_t addr = Ld32(Arg32(ctx, 0));
    if (Arg32(ctx, 2) & MEM_RELEASE)
        g_virtualHeap.Free(addr);
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(NtQueryVirtualMemory)
{
    // (PVOID BaseAddress, PMEMORY_BASIC_INFORMATION)
    const uint32_t addr = Arg32(ctx, 0), info = Arg32(ctx, 1);
    uint32_t blockBase = addr & ~0xFFFu, blockSize = 0x1000;
    const bool found = HeapFor(addr).Find(addr, blockBase, blockSize);
    St32(info + 0x00, addr & ~0xFFFu);               // BaseAddress
    St32(info + 0x04, blockBase);                     // AllocationBase
    St32(info + 0x08, PAGE_READWRITE);                // AllocationProtect
    St32(info + 0x0C, blockBase + blockSize - (addr & ~0xFFFu)); // RegionSize
    St32(info + 0x10, found ? MEM_COMMIT : 0x10000);  // State (MEM_FREE)
    St32(info + 0x14, found ? PAGE_READWRITE : 1);    // Protect
    St32(info + 0x18, 0x20000);                       // Type: MEM_PRIVATE
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(MmAllocatePhysicalMemoryEx)
{
    // (ULONG Flags, SIZE_T Size, ULONG Protect, ULONG_PTR MinAddress, ULONG_PTR MaxAddress, ULONG Alignment)
    const uint32_t size = Arg32(ctx, 1), align = Arg32(ctx, 5);
    const uint32_t addr = g_physicalHeap.Alloc(size, std::max<uint32_t>(align, 0x1000));
    if (!addr)
        Log("[mem] MmAllocatePhysicalMemoryEx(%X) failed", size);
    Ret(ctx, addr);
}

SMR_IMPORT(MmFreePhysicalMemory)
{
    // (ULONG Type, PVOID BaseAddress)
    g_physicalHeap.Free(Arg32(ctx, 1));
    Ret(ctx, 0);
}

SMR_IMPORT(MmGetPhysicalAddress)
{
    Ret(ctx, Arg32(ctx, 0) & 0x1FFFFFFF);
}

SMR_IMPORT(MmMapIoSpace)
{
    LogImport("MmMapIoSpace", "addr %08X size %X", Arg32(ctx, 0), Arg32(ctx, 1));
    Ret(ctx, 0);
}

SMR_IMPORT(MmQueryAddressProtect)
{
    const uint32_t a = Arg32(ctx, 0);
    if (a >= g_module.imageBase && a < g_module.imageBase + g_module.imageSize)
    {
        Ret(ctx, PAGE_EXECUTE_READ);
        return;
    }
    uint32_t b, s;
    Ret(ctx, HeapFor(a).Find(a, b, s) ? PAGE_READWRITE : 0);
}

SMR_IMPORT(MmQueryAllocationSize)
{
    const uint32_t a = Arg32(ctx, 0);
    Ret(ctx, HeapFor(a).SizeOf(a));
}

SMR_IMPORT(MmQueryStatistics)
{
    // MM_STATISTICS: Length then page counts (u32 each)
    const uint32_t p = Arg32(ctx, 0);
    if (Ld32(p) < 0x68) { Ret(ctx, STATUS_BUFFER_TOO_SMALL); return; }
    memset(G(p + 4), 0, 0x64);
    const uint32_t totalPages = 512 * 1024 * 1024 / 4096;
    const uint32_t usedPages = uint32_t((g_virtualHeap.BytesInUse() + g_physicalHeap.BytesInUse()) / 4096);
    St32(p + 0x04, totalPages);                                            // TotalPhysicalPages
    St32(p + 0x08, 0x2000);                                                // KernelPages
    St32(p + 0x0C, usedPages < totalPages ? totalPages - usedPages : 0);   // AvailablePages
    St32(p + 0x14, usedPages);                                             // TitleTotalPages
    Ret(ctx, STATUS_SUCCESS);
}

// -------------------------------------------------------------- pools / XAM heap
SMR_IMPORT(ExAllocatePoolWithTag)
{
    // (SIZE_T, ULONG Tag) -> PVOID
    Ret(ctx, g_virtualHeap.Alloc(Arg32(ctx, 0), 16));
}

SMR_IMPORT(ExFreePool)
{
    g_virtualHeap.Free(Arg32(ctx, 0));
    Ret(ctx, 0);
}

SMR_IMPORT(XamAlloc)
{
    // (DWORD Flags, DWORD Size, PVOID* Out) -> HRESULT/Win32
    const uint32_t a = g_virtualHeap.Alloc(Arg32(ctx, 1), 16);
    St32(Arg32(ctx, 2), a);
    Ret(ctx, a ? ERROR_SUCCESS : 0x8007000E /* E_OUTOFMEMORY */);
}

SMR_IMPORT(XamFree)
{
    g_virtualHeap.Free(Arg32(ctx, 0));
    Ret(ctx, ERROR_SUCCESS);
}
