// Guest printf family (DbgPrint, sprintf, _snprintf, _vsnprintf).
// Variadic arguments on the Xbox 360 occupy consecutive 8-byte slots (r3..r10, then
// the caller's parameter area); doubles are passed as raw bits in those slots.
#include "kernel.h"

#include <cstring>

using namespace smr;

namespace
{
    struct ArgReader
    {
        const PPCContext* ctx = nullptr;
        int next = 0;          // register/stack argument index
        uint32_t vaList = 0;   // or: guest va_list (array of 8-byte slots)

        uint64_t Next()
        {
            if (vaList)
            {
                const uint64_t v = Ld64(vaList);
                vaList += 8;
                return v;
            }
            const int i = next++;
            if (i < 8)
                return Arg(*ctx, i);
            // stack slots are 8 bytes; read the full doubleword
            return Ld64(ctx->r1.u32 + 0x50 + (i - 8) * 8);
        }
        double NextDouble()
        {
            const uint64_t bits = Next();
            double d;
            memcpy(&d, &bits, 8);
            return d;
        }
    };

    std::string Format(uint32_t fmtAddr, ArgReader& args)
    {
        const std::string fmt = ReadGuestString(fmtAddr, 0x10000);
        std::string out;
        char buf[512];
        for (size_t i = 0; i < fmt.size(); i++)
        {
            if (fmt[i] != '%')
            {
                out.push_back(fmt[i]);
                continue;
            }
            if (i + 1 < fmt.size() && fmt[i + 1] == '%')
            {
                out.push_back('%');
                i++;
                continue;
            }

            // %[flags][width][.precision][length]conv
            std::string spec = "%";
            size_t j = i + 1;
            while (j < fmt.size() && strchr("-+ #0", fmt[j])) spec.push_back(fmt[j++]);
            if (j < fmt.size() && fmt[j] == '*') { spec += std::to_string(int32_t(args.Next())); j++; }
            else while (j < fmt.size() && isdigit((unsigned char)fmt[j])) spec.push_back(fmt[j++]);
            if (j < fmt.size() && fmt[j] == '.')
            {
                spec.push_back(fmt[j++]);
                if (j < fmt.size() && fmt[j] == '*') { spec += std::to_string(int32_t(args.Next())); j++; }
                else while (j < fmt.size() && isdigit((unsigned char)fmt[j])) spec.push_back(fmt[j++]);
            }
            enum { LNone, LH, LHH, LL, LLL, LW } len = LNone;
            for (bool more = true; more && j < fmt.size();)
            {
                switch (fmt[j])
                {
                case 'h': len = len == LH ? LHH : LH; j++; break;
                case 'l': len = len == LL ? LLL : LL; j++; break;
                case 'w': len = LW; j++; break;
                case 'z': case 't': case 'j': j++; break;
                case 'I':
                    if (fmt.compare(j, 3, "I64") == 0) { len = LLL; j += 3; }
                    else if (fmt.compare(j, 3, "I32") == 0) { j += 3; }
                    else j++;
                    break;
                default: more = false; break;
                }
            }
            if (j >= fmt.size())
                break;
            const char conv = fmt[j];
            i = j;

            switch (conv)
            {
            case 'd': case 'i':
            {
                const uint64_t v = args.Next();
                const long long s = len == LLL ? (long long)v : len == LH ? (short)v : len == LHH ? (signed char)v : (int32_t)v;
                snprintf(buf, sizeof(buf), (spec + "lld").c_str(), s);
                out += buf;
                break;
            }
            case 'u': case 'x': case 'X': case 'o':
            {
                const uint64_t v = args.Next();
                const unsigned long long u = len == LLL ? v : len == LH ? (uint16_t)v : len == LHH ? (uint8_t)v : (uint32_t)v;
                snprintf(buf, sizeof(buf), (spec + "ll" + conv).c_str(), u);
                out += buf;
                break;
            }
            case 'p':
                snprintf(buf, sizeof(buf), "%08X", uint32_t(args.Next()));
                out += buf;
                break;
            case 'c': case 'C':
                out.push_back(char(args.Next()));
                break;
            case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A':
                snprintf(buf, sizeof(buf), (spec + conv).c_str(), args.NextDouble());
                out += buf;
                break;
            case 's': case 'S':
            {
                const uint32_t p = uint32_t(args.Next());
                std::string s;
                if (!p)
                    s = "(null)";
                else if (conv == 'S' || len == LL || len == LW)
                    for (char16_t c : ReadGuestWString(p)) s.push_back(c < 0x80 ? char(c) : '?');
                else
                    s = ReadGuestString(p, 0x10000);
                // apply width/precision via the host formatter
                std::string host(s.size() + 256, '\0');
                const int n = snprintf(host.data(), host.size(), (spec + "s").c_str(), s.c_str());
                host.resize(n > 0 ? size_t(n) : 0);
                out += host;
                break;
            }
            case 'n':
                args.Next();
                break;
            default:
                out.push_back('%');
                out.push_back(conv);
                break;
            }
        }
        return out;
    }

    // MS _snprintf semantics: returns -1 when truncated, no terminator in that case.
    uint32_t WriteOut(uint32_t buf, uint32_t count, const std::string& s, bool bounded)
    {
        if (!bounded)
        {
            memcpy(G(buf), s.data(), s.size());
            St8(buf + uint32_t(s.size()), 0);
            return uint32_t(s.size());
        }
        if (s.size() > count)
        {
            memcpy(G(buf), s.data(), count);
            return 0xFFFFFFFF;
        }
        memcpy(G(buf), s.data(), s.size());
        if (s.size() < count)
            St8(buf + uint32_t(s.size()), 0);
        return uint32_t(s.size());
    }
}

SMR_IMPORT(DbgPrint)
{
    ArgReader a{ &ctx, 1 };
    std::string s = Format(Arg32(ctx, 0), a);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
        s.pop_back();
    Log("[guest] %s", s.c_str());
    Ret(ctx, STATUS_SUCCESS);
}

SMR_IMPORT(sprintf)
{
    ArgReader a{ &ctx, 2 };
    Ret(ctx, WriteOut(Arg32(ctx, 0), 0, Format(Arg32(ctx, 1), a), false));
}

SMR_IMPORT(_snprintf)
{
    ArgReader a{ &ctx, 3 };
    Ret(ctx, WriteOut(Arg32(ctx, 0), Arg32(ctx, 1), Format(Arg32(ctx, 2), a), true));
}

SMR_IMPORT(_vsnprintf)
{
    ArgReader a{ &ctx, 0, Arg32(ctx, 3) };
    Ret(ctx, WriteOut(Arg32(ctx, 0), Arg32(ctx, 1), Format(Arg32(ctx, 2), a), true));
}
