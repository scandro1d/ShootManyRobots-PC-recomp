// File system: guest paths -> host paths, Nt* file APIs.
#include "objects.h"
#include "threads.h"
#include "../memory.h"

#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <map>

namespace fs = std::filesystem;
using namespace smr;

namespace
{
    struct FileObject : KObject
    {
        FileObject() : KObject(ObjType::File) {}
        ~FileObject() override { if (host != INVALID_HANDLE_VALUE) ::CloseHandle(host); }

        HANDLE host = INVALID_HANDLE_VALUE;
        std::string guestPath;   // normalised guest path (for relative opens)
        fs::path hostPath;
        bool isDirectory = false;
        bool writable = false;
        uint64_t position = 0;
        std::mutex lock;

        // directory enumeration
        std::vector<fs::directory_entry> entries;
        size_t nextEntry = 0;
        bool enumerated = false;
    };

    std::mutex g_linkLock;
    std::map<std::string, std::string> g_symlinks; // lower-case "name:" -> target guest path

    std::string Lower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(tolower(c)); });
        return s;
    }

    std::wstring Widen(const std::string& s)
    {
        std::wstring w(MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), int(w.size()));
        return w;
    }

    struct Resolved
    {
        fs::path host;
        bool writable = false;
        std::string guest;
    };

    // Translates a guest path; returns false for devices we do not map.
    bool ResolvePath(std::string path, Resolved& out)
    {
        std::replace(path.begin(), path.end(), '/', '\\');
        if (path.rfind("\\??\\", 0) == 0)
            path = path.substr(4);

        for (int depth = 0; depth < 4; depth++)
        {
            bool replaced = false;
            std::lock_guard l(g_linkLock);
            const std::string low = Lower(path);
            for (auto& [name, target] : g_symlinks)
            {
                if (low.rfind(name, 0) == 0)
                {
                    path = target + path.substr(name.size());
                    replaced = true;
                    break;
                }
            }
            if (!replaced)
                break;
        }
        out.guest = path;

        struct Device { const char* prefix; bool writable; const char* sub; };
        static const Device devices[] = {
            { "game:", false, "" },
            { "d:", false, "" },
            { "\\device\\cdrom0", false, "" },
            { "\\device\\harddisk0\\partition1\\devkit", false, "" },
            { "cache:", true, "cache" },
            { "\\device\\harddisk0\\cache0", true, "cache" },
            { "\\device\\harddisk0\\cache1", true, "cache" },
            { "update:", true, "update" },
            { "\\device\\content", true, "content" }, // save games (XamContentCreateEx)
            { "\\device\\harddisk0\\partition1", true, "hdd" },
            { "\\device\\harddisk0\\systempartition", true, "system" },
        };

        const std::string low = Lower(path);
        for (const auto& d : devices)
        {
            const size_t n = strlen(d.prefix);
            if (low.compare(0, n, d.prefix) != 0)
                continue;
            std::string rest = path.substr(n);
            while (!rest.empty() && rest.front() == '\\')
                rest.erase(rest.begin());
            fs::path root = d.writable ? fs::path(Widen(WritableDirectory())) / d.sub : fs::path(Widen(GameDirectory()));
            out.host = rest.empty() ? root : root / fs::path(Widen(rest));
            out.writable = d.writable;
            return true;
        }
        return false;
    }

    // OBJECT_ATTRIBUTES { HANDLE RootDirectory; PANSI_STRING ObjectName; ULONG Attributes; }
    std::string ObjectAttributesPath(uint32_t pAttr)
    {
        const uint32_t root = Ld32(pAttr + 0);
        std::string name = ReadAnsiString(Ld32(pAttr + 4));
        if (root && root != 0xFFFFFFFD)
        {
            if (auto dir = LookupHandleAs<FileObject>(root))
                name = dir->guestPath + "\\" + name;
        }
        return name;
    }

    uint64_t ToFileTime(const fs::file_time_type& t)
    {
        // file_time_type on MSVC/clang-cl is FILETIME-based (100 ns since 1601).
        return uint64_t(t.time_since_epoch().count());
    }

    void SetIoStatus(uint32_t io, uint32_t status, uint32_t info)
    {
        if (!io)
            return;
        St32(io + 0, status);
        St32(io + 4, info);
    }

    void CompleteIo(PPCContext& ctx, uint32_t event, uint32_t apcRoutine, uint32_t apcContext, uint32_t io)
    {
        if (event)
        {
            if (auto ev = LookupHandleAs<Event>(event))
            {
                std::lock_guard l(g_dispatchLock);
                ev->Put(true);
                NotifyDispatchersLocked();
            }
        }
        if (apcRoutine)
        {
            if (auto* t = CurrentThread())
                QueueApc(*t, Apc{ apcRoutine, apcContext, io, 0, 0, 0 });
        }
    }

    // FILE_NETWORK_OPEN_INFORMATION (0x38 bytes)
    void WriteNetworkOpenInfo(uint32_t p, const fs::path& path)
    {
        std::error_code ec;
        const bool dir = fs::is_directory(path, ec);
        const uint64_t size = dir ? 0 : fs::file_size(path, ec);
        const uint64_t time = ToFileTime(fs::last_write_time(path, ec));
        St64(p + 0x00, time);
        St64(p + 0x08, time);
        St64(p + 0x10, time);
        St64(p + 0x18, time);
        St64(p + 0x20, (size + 0xFFF) & ~0xFFFull);
        St64(p + 0x28, size);
        St32(p + 0x30, dir ? 0x10 : 0x80);
        St32(p + 0x34, 0);
    }
}

// ================================================================ imports
static uint32_t OpenFileCommon(PPCContext& ctx, uint32_t pHandle, uint32_t access, uint32_t pAttr, uint32_t io,
                               uint32_t disposition, uint32_t options)
{
    const std::string guestPath = ObjectAttributesPath(pAttr);
    Resolved r;
    if (!ResolvePath(guestPath, r))
    {
        Log("[file] unmapped device in path '%s'", guestPath.c_str());
        SetIoStatus(io, STATUS_OBJECT_PATH_NOT_FOUND, 0);
        return STATUS_OBJECT_PATH_NOT_FOUND;
    }

    // dispositions: 0 SUPERSEDE, 1 OPEN, 2 CREATE, 3 OPEN_IF, 4 OVERWRITE, 5 OVERWRITE_IF
    std::error_code ec;
    const bool exists = fs::exists(r.host, ec);
    const bool wantDir = (options & 0x1) != 0;          // FILE_DIRECTORY_FILE
    const bool wantFile = (options & 0x40) != 0;        // FILE_NON_DIRECTORY_FILE
    const bool creates = disposition != 1 && disposition != 4;

    if (!exists && !creates)
    {
        SetIoStatus(io, STATUS_OBJECT_NAME_NOT_FOUND, 0);
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    if (exists && disposition == 2)
    {
        SetIoStatus(io, STATUS_OBJECT_NAME_COLLISION, 0);
        return STATUS_OBJECT_NAME_COLLISION;
    }
    if (!r.writable && (!exists || disposition == 0 || disposition == 4 || disposition == 5))
    {
        Log("[file] write access to read-only game path '%s' denied", guestPath.c_str());
        SetIoStatus(io, STATUS_ACCESS_DENIED, 0);
        return STATUS_ACCESS_DENIED;
    }

    auto f = std::make_shared<FileObject>();
    f->guestPath = r.guest;
    f->hostPath = r.host;
    f->writable = r.writable;

    uint32_t info = 1; // FILE_OPENED
    if (wantDir || (exists && fs::is_directory(r.host, ec)))
    {
        if (wantFile) { SetIoStatus(io, STATUS_FILE_IS_A_DIRECTORY, 0); return STATUS_FILE_IS_A_DIRECTORY; }
        if (!exists)
        {
            fs::create_directories(r.host, ec);
            info = 2; // FILE_CREATED
        }
        f->isDirectory = true;
    }
    else
    {
        if (wantDir) { SetIoStatus(io, STATUS_NOT_A_DIRECTORY, 0); return STATUS_NOT_A_DIRECTORY; }
        if (r.writable)
            fs::create_directories(r.host.parent_path(), ec);
        DWORD create = OPEN_EXISTING;
        switch (disposition)
        {
        case 0: create = CREATE_ALWAYS; info = 0; break;     // FILE_SUPERSEDED
        case 2: create = CREATE_NEW; info = 2; break;
        case 3: create = OPEN_ALWAYS; info = exists ? 1 : 2; break;
        case 4: create = TRUNCATE_EXISTING; info = 3; break; // FILE_OVERWRITTEN
        case 5: create = CREATE_ALWAYS; info = exists ? 3 : 2; break;
        }
        const DWORD hostAccess = r.writable ? (GENERIC_READ | GENERIC_WRITE) : GENERIC_READ;
        f->host = CreateFileW(r.host.c_str(), hostAccess, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, create, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f->host == INVALID_HANDLE_VALUE)
        {
            Log("[file] CreateFileW failed for '%s' (%lu)", guestPath.c_str(), GetLastError());
            SetIoStatus(io, STATUS_OBJECT_NAME_NOT_FOUND, 0);
            return STATUS_OBJECT_NAME_NOT_FOUND;
        }
    }

    St32(pHandle, CreateHandle(f));
    SetIoStatus(io, STATUS_SUCCESS, info);
    Log("[file] open '%s'%s", guestPath.c_str(), f->isDirectory ? " (dir)" : "");
    return STATUS_SUCCESS;
}

SMR_IMPORT(NtCreateFile)
{
    // (PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, PLARGE_INTEGER AllocationSize,
    //  ULONG FileAttributes, ULONG ShareAccess, ULONG CreateDisposition, ULONG CreateOptions)
    Ret(ctx, OpenFileCommon(ctx, Arg32(ctx, 0), Arg32(ctx, 1), Arg32(ctx, 2), Arg32(ctx, 3), Arg32(ctx, 7), Arg32(ctx, 8)));
}

SMR_IMPORT(NtOpenFile)
{
    // (PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, ULONG ShareAccess, ULONG OpenOptions)
    Ret(ctx, OpenFileCommon(ctx, Arg32(ctx, 0), Arg32(ctx, 1), Arg32(ctx, 2), Arg32(ctx, 3), 1, Arg32(ctx, 5)));
}

static uint64_t IoOffset(FileObject& f, uint32_t pOffset)
{
    if (pOffset)
    {
        const uint64_t off = Ld64(pOffset);
        // FILE_USE_FILE_POINTER_POSITION: high part 0xFFFFFFFF, low 0xFFFFFFFE
        if (off != 0xFFFFFFFFFFFFFFFEull)
            return off;
    }
    return f.position;
}

SMR_IMPORT(NtReadFile)
{
    // (HANDLE, HANDLE Event, PIO_APC_ROUTINE, PVOID ApcContext, PIO_STATUS_BLOCK, PVOID Buffer,
    //  ULONG Length, PLARGE_INTEGER ByteOffset)
    auto f = LookupHandleAs<FileObject>(Arg32(ctx, 0));
    const uint32_t io = Arg32(ctx, 4), buffer = Arg32(ctx, 5), length = Arg32(ctx, 6);
    if (!f || f->isDirectory) { SetIoStatus(io, STATUS_INVALID_HANDLE, 0); Ret(ctx, STATUS_INVALID_HANDLE); return; }

    DWORD read = 0;
    {
        std::lock_guard l(f->lock);
        const uint64_t off = IoOffset(*f, Arg32(ctx, 7));
        OVERLAPPED ov{};
        ov.Offset = DWORD(off);
        ov.OffsetHigh = DWORD(off >> 32);
        if (!ReadFile(f->host, G(buffer), length, &read, &ov) && GetLastError() != ERROR_HANDLE_EOF)
            Log("[file] ReadFile failed (%lu)", GetLastError());
        f->position = off + read;
    }
    const uint32_t status = (read == 0 && length != 0) ? STATUS_END_OF_FILE : STATUS_SUCCESS;
    SetIoStatus(io, status, read);
    CompleteIo(ctx, Arg32(ctx, 1), Arg32(ctx, 2), Arg32(ctx, 3), io);
    Ret(ctx, status);
}

SMR_IMPORT(NtWriteFile)
{
    // same layout as NtReadFile
    auto f = LookupHandleAs<FileObject>(Arg32(ctx, 0));
    const uint32_t io = Arg32(ctx, 4), buffer = Arg32(ctx, 5), length = Arg32(ctx, 6);
    if (!f || f->isDirectory || !f->writable) { SetIoStatus(io, STATUS_ACCESS_DENIED, 0); Ret(ctx, STATUS_ACCESS_DENIED); return; }

    DWORD written = 0;
    {
        std::lock_guard l(f->lock);
        const uint64_t off = IoOffset(*f, Arg32(ctx, 7));
        OVERLAPPED ov{};
        ov.Offset = DWORD(off);
        ov.OffsetHigh = DWORD(off >> 32);
        WriteFile(f->host, G(buffer), length, &written, &ov);
        f->position = off + written;
    }
    SetIoStatus(io, STATUS_SUCCESS, written);
    CompleteIo(ctx, Arg32(ctx, 1), Arg32(ctx, 2), Arg32(ctx, 3), io);
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(NtReadFileScatter)
{
    LogImport("NtReadFileScatter", "not implemented");
    Ret(ctx, STATUS_NOT_IMPLEMENTED);
}

SMR_IMPORT(NtFlushBuffersFile)
{
    if (auto f = LookupHandleAs<FileObject>(Arg32(ctx, 0)); f && f->host != INVALID_HANDLE_VALUE)
        FlushFileBuffers(f->host);
    SetIoStatus(Arg32(ctx, 1), STATUS_SUCCESS, 0);
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(NtQueryInformationFile)
{
    // (HANDLE, PIO_STATUS_BLOCK, PVOID Info, ULONG Length, FILE_INFORMATION_CLASS)
    auto f = LookupHandleAs<FileObject>(Arg32(ctx, 0));
    const uint32_t io = Arg32(ctx, 1), info = Arg32(ctx, 2), length = Arg32(ctx, 3), cls = Arg32(ctx, 4);
    if (!f) { Ret(ctx, STATUS_INVALID_HANDLE); return; }

    std::error_code ec;
    const uint64_t size = f->isDirectory ? 0 : fs::file_size(f->hostPath, ec);
    uint32_t written = 0;
    switch (cls)
    {
    case 5: // FileStandardInformation
        St64(info + 0x00, (size + 0xFFF) & ~0xFFFull);
        St64(info + 0x08, size);
        St32(info + 0x10, 1);
        St8(info + 0x14, 0);
        St8(info + 0x15, f->isDirectory ? 1 : 0);
        written = 0x18;
        break;
    case 14: // FilePositionInformation
        St64(info, f->position);
        written = 8;
        break;
    case 34: // FileNetworkOpenInformation
        WriteNetworkOpenInfo(info, f->hostPath);
        written = 0x38;
        break;
    case 4: // FileBasicInformation
    {
        const uint64_t t = ToFileTime(fs::last_write_time(f->hostPath, ec));
        St64(info + 0x00, t); St64(info + 0x08, t); St64(info + 0x10, t); St64(info + 0x18, t);
        St32(info + 0x20, f->isDirectory ? 0x10 : 0x80);
        written = 0x28;
        break;
    }
    default:
        LogImport("NtQueryInformationFile", "unhandled class %u", cls);
        SetIoStatus(io, STATUS_INVALID_INFO_CLASS, 0);
        Ret(ctx, STATUS_INVALID_INFO_CLASS);
        return;
    }
    if (written > length) { SetIoStatus(io, STATUS_INFO_LENGTH_MISMATCH, 0); Ret(ctx, STATUS_INFO_LENGTH_MISMATCH); return; }
    SetIoStatus(io, STATUS_SUCCESS, written);
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(NtSetInformationFile)
{
    // (HANDLE, PIO_STATUS_BLOCK, PVOID Info, ULONG Length, FILE_INFORMATION_CLASS)
    auto f = LookupHandleAs<FileObject>(Arg32(ctx, 0));
    const uint32_t io = Arg32(ctx, 1), info = Arg32(ctx, 2), cls = Arg32(ctx, 4);
    if (!f) { Ret(ctx, STATUS_INVALID_HANDLE); return; }
    switch (cls)
    {
    case 14: // FilePositionInformation
        f->position = Ld64(info);
        break;
    case 20: // FileEndOfFileInformation
        if (f->writable && f->host != INVALID_HANDLE_VALUE)
        {
            LARGE_INTEGER li; li.QuadPart = LONGLONG(Ld64(info));
            SetFilePointerEx(f->host, li, nullptr, FILE_BEGIN);
            SetEndOfFile(f->host);
        }
        break;
    default:
        LogImport("NtSetInformationFile", "ignored class %u", cls);
        break;
    }
    SetIoStatus(io, STATUS_SUCCESS, 0);
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(NtQueryFullAttributesFile)
{
    // (POBJECT_ATTRIBUTES, PFILE_NETWORK_OPEN_INFORMATION)
    const std::string guestPath = ObjectAttributesPath(Arg32(ctx, 0));
    Resolved r;
    std::error_code ec;
    if (!ResolvePath(guestPath, r) || !fs::exists(r.host, ec))
    {
        Ret(ctx, STATUS_OBJECT_NAME_NOT_FOUND);
        return;
    }
    WriteNetworkOpenInfo(Arg32(ctx, 1), r.host);
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(NtQueryVolumeInformationFile)
{
    // (HANDLE, PIO_STATUS_BLOCK, PVOID Info, ULONG Length, FS_INFORMATION_CLASS)
    const uint32_t io = Arg32(ctx, 1), info = Arg32(ctx, 2), length = Arg32(ctx, 3), cls = Arg32(ctx, 4);
    switch (cls)
    {
    case 1: // FileFsVolumeInformation
        memset(G(info), 0, std::min<uint32_t>(length, 0x18));
        St32(info + 0x08, 0x534D5231); // serial
        SetIoStatus(io, STATUS_SUCCESS, 0x18);
        break;
    case 3: // FileFsSizeInformation
        St64(info + 0x00, 0x100000);   // total allocation units
        St64(info + 0x08, 0x80000);    // available
        St32(info + 0x10, 32);         // sectors per unit
        St32(info + 0x14, 512);        // bytes per sector
        SetIoStatus(io, STATUS_SUCCESS, 0x18);
        break;
    case 5: // FileFsAttributeInformation
    {
        static const char name[] = "FATX";
        St32(info + 0x00, 0x2);       // case preserved names
        St32(info + 0x04, 42);        // max component length
        St32(info + 0x08, 4 * 2);
        for (int i = 0; i < 4; i++)
            St16(info + 0x0C + i * 2, uint16_t(name[i]));
        SetIoStatus(io, STATUS_SUCCESS, 0x14);
        break;
    }
    default:
        LogImport("NtQueryVolumeInformationFile", "unhandled class %u", cls);
        Ret(ctx, STATUS_INVALID_INFO_CLASS);
        return;
    }
    Ret(ctx, STATUS_SUCCESS);
}

static bool MatchMask(const std::string& name, const std::string& mask)
{
    if (mask.empty() || mask == "*" || mask == "*.*")
        return true;
    // simple '*' / '?' wildcard match, case-insensitive
    const std::string n = Lower(name), m = Lower(mask);
    size_t ni = 0, mi = 0, star = std::string::npos, mark = 0;
    while (ni < n.size())
    {
        if (mi < m.size() && (m[mi] == '?' || m[mi] == n[ni])) { ni++; mi++; }
        else if (mi < m.size() && m[mi] == '*') { star = mi++; mark = ni; }
        else if (star != std::string::npos) { mi = star + 1; ni = ++mark; }
        else return false;
    }
    while (mi < m.size() && m[mi] == '*') mi++;
    return mi == m.size();
}

SMR_IMPORT(NtQueryDirectoryFile)
{
    // (HANDLE, HANDLE Event, PIO_APC_ROUTINE, PVOID ApcContext, PIO_STATUS_BLOCK, PVOID FileInformation,
    //  ULONG Length, PANSI_STRING FileMask, BOOLEAN RestartScan)
    auto f = LookupHandleAs<FileObject>(Arg32(ctx, 0));
    const uint32_t io = Arg32(ctx, 4), out = Arg32(ctx, 5), length = Arg32(ctx, 6);
    if (!f || !f->isDirectory) { Ret(ctx, STATUS_INVALID_HANDLE); return; }
    const std::string mask = Arg32(ctx, 7) ? ReadAnsiString(Arg32(ctx, 7)) : "";

    std::lock_guard l(f->lock);
    if (!f->enumerated || Arg32(ctx, 8))
    {
        f->entries.clear();
        std::error_code ec;
        for (auto& e : fs::directory_iterator(f->hostPath, ec))
            if (MatchMask(e.path().filename().string(), mask))
                f->entries.push_back(e);
        f->nextEntry = 0;
        f->enumerated = true;
        if (f->entries.empty())
        {
            SetIoStatus(io, STATUS_NO_SUCH_FILE, 0);
            Ret(ctx, STATUS_NO_SUCH_FILE);
            return;
        }
    }
    if (f->nextEntry >= f->entries.size())
    {
        SetIoStatus(io, STATUS_NO_MORE_FILES, 0);
        Ret(ctx, STATUS_NO_MORE_FILES);
        return;
    }

    // FILE_DIRECTORY_INFORMATION with an ANSI name (one entry per call).
    const auto& e = f->entries[f->nextEntry];
    const std::string name = e.path().filename().string();
    const uint32_t needed = 0x40 + uint32_t(name.size());
    if (needed > length) { SetIoStatus(io, STATUS_BUFFER_TOO_SMALL, 0); Ret(ctx, STATUS_BUFFER_TOO_SMALL); return; }
    std::error_code ec;
    const bool dir = e.is_directory(ec);
    const uint64_t size = dir ? 0 : e.file_size(ec);
    const uint64_t t = ToFileTime(e.last_write_time(ec));
    St32(out + 0x00, 0);
    St32(out + 0x04, uint32_t(f->nextEntry));
    St64(out + 0x08, t); St64(out + 0x10, t); St64(out + 0x18, t); St64(out + 0x20, t);
    St64(out + 0x28, size);
    St64(out + 0x30, (size + 0xFFF) & ~0xFFFull);
    St32(out + 0x38, dir ? 0x10 : 0x80);
    St32(out + 0x3C, uint32_t(name.size()));
    memcpy(G(out + 0x40), name.data(), name.size());
    f->nextEntry++;
    SetIoStatus(io, STATUS_SUCCESS, needed);
    CompleteIo(ctx, Arg32(ctx, 1), Arg32(ctx, 2), Arg32(ctx, 3), io);
    Ret(ctx, STATUS_SUCCESS);
}

namespace smr
{
    // Used by XAM content (save game) mounting: link is "name:" in lower case.
    void SetSymbolicLink(const std::string& link, const std::string& target)
    {
        Log("[file] symlink '%s' -> '%s'", link.c_str(), target.c_str());
        std::lock_guard l(g_linkLock);
        g_symlinks[Lower(link)] = target;
    }

    bool RemoveSymbolicLink(const std::string& link)
    {
        std::lock_guard l(g_linkLock);
        return g_symlinks.erase(Lower(link)) != 0;
    }
}

SMR_IMPORT(ObCreateSymbolicLink)
{
    // (PANSI_STRING LinkName, PANSI_STRING Target)
    std::string link = Lower(ReadAnsiString(Arg32(ctx, 0)));
    std::string target = ReadAnsiString(Arg32(ctx, 1));
    if (link.rfind("\\??\\", 0) == 0)
        link = link.substr(4);
    Log("[file] symlink '%s' -> '%s'", link.c_str(), target.c_str());
    std::lock_guard l(g_linkLock);
    g_symlinks[link] = target;
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(ObDeleteSymbolicLink)
{
    std::string link = Lower(ReadAnsiString(Arg32(ctx, 0)));
    if (link.rfind("\\??\\", 0) == 0)
        link = link.substr(4);
    std::lock_guard l(g_linkLock);
    g_symlinks.erase(link);
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(FscSetCacheElementCount) { Ret(ctx, STATUS_SUCCESS); }
