// Loads default.xex into guest memory and prepares everything the recompiled code expects:
// the image, the indirect-call lookup table, kernel variable imports, the module's LDR entry
// and a guest copy of the XEX header.
#include "kernel/kernel.h"
#include "kernel/threads.h"
#include "memory.h"

#include <file.h>
#include <image.h>
#include <xex.h>

#include <windows.h>

#include <thread>
#include <unordered_map>

namespace smr
{
    ModuleInfo g_module{};

    namespace
    {
        enum ExportType { kFunction, kVariable };
        struct ExportInfo { const char* name; ExportType type; };

#define XE_EXPORT(module, ordinal, name, type) { ordinal, { #name, type } } // table lines end in ','
        const std::unordered_map<uint32_t, ExportInfo> kKernelExports = {
#include "xbox/xboxkrnl_table.inc"
        };
        const std::unordered_map<uint32_t, ExportInfo> kXamExports = {
#include "xbox/xam_table.inc"
        };
#undef XE_EXPORT

        uint32_t g_timeStampBundle = 0;

        // Every table slot without a recompiled function points here, so a bad indirect
        // call reports its guest target instead of jumping to address 0.
        PPC_FUNC(UnmappedIndirectCall)
        {
            Fatal("Indirect call to guest %08X, which is not a recompiled function (lr %08llX, thread %u)",
                  ctx.ctr.u32, (unsigned long long)ctx.lr, CurrentThreadId());
        }

        uint32_t AllocString(const std::string& s)
        {
            const uint32_t p = AllocKernelObject(uint32_t(s.size() + 1));
            memcpy(G(p), s.c_str(), s.size() + 1);
            return p;
        }

        // Returns the guest address the import thunk should point at.
        uint32_t SetupVariable(const std::string& name)
        {
            if (name == "XexExecutableModuleHandle")
            {
                const uint32_t p = AllocKernelObject(4);
                St32(p, g_module.ldrEntry);
                return p;
            }
            if (name == "KeTimeStampBundle")
            {
                g_timeStampBundle = AllocKernelObject(0x18);
                return g_timeStampBundle;
            }
            if (name == "XboxHardwareInfo")
            {
                const uint32_t p = AllocKernelObject(0x10);
                St32(p + 0, 0x00000020); // flags
                St8(p + 4, 6);           // hardware threads
                return p;
            }
            if (name == "XboxKrnlVersion" || name == "XboxKrnlBaseVersion")
            {
                const uint32_t p = AllocKernelObject(8);
                St16(p + 0, 2); St16(p + 2, 0); St16(p + 4, 17559); St16(p + 6, 0);
                return p;
            }
            if (name == "ExLoadedImageName")
                return AllocString("\\Device\\Cdrom0\\default.xex");
            if (name == "ExLoadedCommandLine")
                return AllocString("\"default.xex\"");
            if (name == "ExConsoleGameRegion")
            {
                const uint32_t p = AllocKernelObject(4);
                St32(p, 0xFFFFFFFF);
                return p;
            }
            if (name == "VdGpuClockInMHz")
            {
                const uint32_t p = AllocKernelObject(4);
                St32(p, 500);
                return p;
            }
            if (name == "VdHSIOCalibrationLock")
            {
                // An RTL_CRITICAL_SECTION the GPU driver locks during init: must start out free.
                const uint32_t p = AllocKernelObject(0x20);
                St8(p + 0, 1);                // synchronization event header
                St32(p + 8, p + 8);
                St32(p + 12, p + 8);
                St32(p + 0x10, 0xFFFFFFFF);   // LockCount = -1 (free)
                return p;
            }
            if (name == "VdGlobalDevice" || name == "VdGlobalXamDevice")
                return AllocKernelObject(4);  // pointer the driver fills in
            if (name == "KeDebugMonitorData" || name == "KeCertMonitorData")
                return AllocKernelObject(0x100); // no debug monitor attached
            if (name.size() > 10 && name.compare(name.size() - 10, 10, "ObjectType") == 0)
                return AllocKernelObject(0x40); // Ex*ObjectType / Ob*ObjectType: only identity matters

            Log("[loader] variable import %s: zero-filled placeholder", name.c_str());
            return AllocKernelObject(0x100);
        }

        void ResolveImports(const std::vector<uint8_t>& file)
        {
            auto* imports = reinterpret_cast<const Xex2ImportHeader*>(getOptHeaderPtr(file.data(), XEX_HEADER_IMPORT_LIBRARIES));
            if (!imports)
                return;

            std::vector<std::string> libNames;
            const char* strTable = reinterpret_cast<const char*>(imports + 1);
            size_t off = 0;
            for (uint32_t i = 0; i < imports->numImports; i++)
            {
                libNames.emplace_back(strTable + off);
                off += ((libNames.back().size() + 1) + 3) & ~size_t(3);
            }

            auto* lib = reinterpret_cast<const Xex2ImportLibrary*>(reinterpret_cast<const uint8_t*>(imports) +
                                                                   sizeof(Xex2ImportHeader) + imports->sizeOfStringTable);
            uint32_t variables = 0, records = 0, unknown = 0;
            for (uint32_t li = 0; li < libNames.size(); li++)
            {
                const auto& table = libNames[li] == "xam.xex" ? kXamExports : kKernelExports;
                auto* desc = reinterpret_cast<const Xex2ImportDescriptor*>(lib + 1);
                const uint32_t n = lib->numberOfImports;

                // Image::ParseImage byte-swapped each record in place and replaced function
                // thunks with stub code. Read the original records from the file-backed values.
                // ParseImage's replacement thunk: nop; nop; nop; blr (stored as host-order words).
                static const uint32_t kStubThunk[4] = { 0x00000060, 0x00000060, 0x00000060, 0x2000804E };
                auto isThunk = [](uint32_t addr) { return memcmp(G(addr), kStubThunk, sizeof(kStubThunk)) == 0; };

                std::unordered_map<uint32_t, uint32_t> thunkForOrdinal;
                std::vector<std::pair<uint32_t, uint32_t>> dataRecords; // (address, ordinal)
                for (uint32_t i = 0; i < n; i++)
                {
                    const uint32_t addr = desc[i].firstThunk;
                    if (isThunk(addr))
                    {
                        // A function thunk directly follows its own data record.
                        if (!dataRecords.empty() && i > 0 && dataRecords.back().first == desc[i - 1].firstThunk)
                            thunkForOrdinal.emplace(dataRecords.back().second, addr);
                        continue;
                    }
                    uint32_t raw;
                    memcpy(&raw, G(addr), 4); // host order == original record value
                    dataRecords.push_back({ addr, raw & 0xFFFF });
                }

                for (auto [addr, ordinal] : dataRecords)
                {
                    auto it = table.find(ordinal);
                    if (it == table.end())
                    {
                        Log("[loader] %s ordinal %u is unknown", libNames[li].c_str(), ordinal);
                        St32(addr, 0);
                        unknown++;
                        continue;
                    }
                    if (it->second.type == kVariable)
                    {
                        St32(addr, SetupVariable(it->second.name));
                        variables++;
                    }
                    else
                    {
                        // Function import record (IAT slot): point it at the recompiled thunk.
                        auto t = thunkForOrdinal.find(ordinal);
                        St32(addr, t != thunkForOrdinal.end() && t->second != addr ? t->second : 0);
                        records++;
                    }
                }
                lib = reinterpret_cast<const Xex2ImportLibrary*>(reinterpret_cast<const uint8_t*>(lib + 1) +
                                                                 n * sizeof(Xex2ImportDescriptor));
            }
            Log("[loader] imports: %u variables, %u function records, %u unknown", variables, records, unknown);
        }

        uint32_t OptHeaderValue(const std::vector<uint8_t>& file, uint32_t key, uint32_t fallback)
        {
            const void* p = getOptHeaderPtr(file.data(), key);
            if (!p)
                return fallback;
            // For inline keys (low byte 0) getOptHeaderPtr points at the value field itself.
            return __builtin_bswap32(*static_cast<const uint32_t*>(p));
        }

        void TimeStampThread()
        {
            for (;;)
            {
                if (g_timeStampBundle)
                {
                    const uint64_t it = InterruptTime();
                    St64(g_timeStampBundle + 0x00, it);
                    St64(g_timeStampBundle + 0x08, HostFileTime());
                    St32(g_timeStampBundle + 0x10, uint32_t(it / 10000));
                }
                Sleep(1);
            }
        }
    }

    bool LoadGame(const std::string& xexPath)
    {
        std::vector<uint8_t> file = LoadFile(xexPath);
        if (file.empty())
        {
            Log("[loader] could not read %s", xexPath.c_str());
            return false;
        }

        Image image = Image::ParseImage(file.data(), file.size());
        if (image.base != PPC_IMAGE_BASE || image.size != PPC_IMAGE_SIZE)
        {
            Log("[loader] image %llX+%X does not match the recompiled code (%llX+%llX) - wrong default.xex?",
                (unsigned long long)image.base, image.size, PPC_IMAGE_BASE, PPC_IMAGE_SIZE);
            return false;
        }
        CommitGuest(uint32_t(image.base), image.size);
        memcpy(G(uint32_t(image.base)), image.data.get(), image.size);
        g_module.imageBase = uint32_t(image.base);
        g_module.imageSize = image.size;
        g_module.entryPoint = uint32_t(image.entry_point);

        // Indirect call table: one host pointer per guest code word.
        const uint32_t tableBase = uint32_t(PPC_IMAGE_BASE + PPC_IMAGE_SIZE);
        CommitGuest(tableBase, uint32_t(PPC_CODE_SIZE * 2));
        for (uint32_t a = uint32_t(PPC_CODE_BASE); a < uint32_t(PPC_CODE_BASE + PPC_CODE_SIZE); a += 4)
            PPC_LOOKUP_FUNC(g_base, a) = UnmappedIndirectCall;
        uint32_t mapped = 0;
        for (PPCFuncMapping* m = PPCFuncMappings; m->guest; m++, mapped++)
            PPC_LOOKUP_FUNC(g_base, m->guest) = m->host;
        Log("[loader] mapped %u recompiled functions", mapped);

        // Guest copy of the XEX header (RtlImageXexHeaderField, XamGetExecutionId).
        const uint32_t headerSize = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(file.data() + 8));
        g_module.xexHeaderSize = headerSize;
        g_module.xexHeader = AllocKernelObject(headerSize);
        memcpy(G(g_module.xexHeader), file.data(), headerSize);

        // LDR_DATA_TABLE_ENTRY for the title module.
        g_module.ldrEntry = AllocKernelObject(0x100);
        const uint32_t ldr = g_module.ldrEntry;
        for (uint32_t links = 0; links < 0x18; links += 8)
        {
            St32(ldr + links, ldr + links);
            St32(ldr + links + 4, ldr + links);
        }
        St32(ldr + 0x18, g_module.imageBase);
        St32(ldr + 0x1C, g_module.imageBase);
        St32(ldr + 0x20, g_module.imageSize);
        St32(ldr + 0x3C, g_module.entryPoint);
        St32(ldr + 0x58, g_module.xexHeader);

        // TLS: { slot count, raw data address, data size, raw data size }
        if (auto* tls = static_cast<const uint32_t*>(getOptHeaderPtr(file.data(), 0x00020104)))
        {
            g_module.tlsSlotCount = __builtin_bswap32(tls[0]);
            g_module.tlsRawAddress = __builtin_bswap32(tls[1]);
            g_module.tlsDataSize = __builtin_bswap32(tls[2]);
            g_module.tlsRawSize = __builtin_bswap32(tls[3]);
        }
        g_module.stackSize = OptHeaderValue(file, 0x00020200, 0x40000);
        Log("[loader] entry %08X, stack %X, TLS raw %08X+%X (data %X, slots %u)", g_module.entryPoint,
            g_module.stackSize, g_module.tlsRawAddress, g_module.tlsRawSize, g_module.tlsDataSize, g_module.tlsSlotCount);

        ResolveImports(file);

        std::thread(TimeStampThread).detach();
        return true;
    }
}
