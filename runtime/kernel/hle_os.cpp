// SPDX-License-Identifier: GPL-2.0-or-later
#include "memory.h"
#include "../log.h"
#include "../game_addrs.h"
#include <string>
#include "scheduler.h"
#include "../cpu/cpu.h"
#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <optional>

// ------------------------------------------------------------- reading the guest's memory

// A guest address in RAM (MEM1 or MEM2, through any of their mirrors), so reading it can't
// touch an unmapped host page
static bool InGuestRam(uint32_t addr)
{
    const uint32_t seg = addr >> 28;
    if (seg != 0x8 && seg != 0x9 && seg != 0xC && seg != 0xD) return false;
    return PhysRangeOk(addr & 0x1FFFFFFFu, 1);
}

// A guest C string: up to its NUL, maxLen bytes (0: no limit) or the end of RAM. A null
// pointer, or one outside RAM, gives a marker instead of the text.
static std::string GuestString(uint32_t addr, uint32_t maxLen = 0)
{
    if (addr == 0) return "(null)";
    if (!InGuestRam(addr)) return std::format("(bad pointer {:08x})", addr);
    std::string s;
    for (uint32_t a = addr; (maxLen == 0 || s.size() < maxLen) && InGuestRam(a); a++)
    {
        const char c = (char)Read8(a);
        if (!c) break;
        s += c;
    }
    return s;
}

// A guest string of 16-bit big-endian characters (UTF-16), as UTF-8 text
static std::string GuestU16String(uint32_t addr, uint32_t maxLen = 0)
{
    if (addr == 0) return "(null)";
    if (!InGuestRam(addr)) return std::format("(bad pointer {:08x})", addr);
    std::u16string w;
    for (uint32_t a = addr; (maxLen == 0 || w.size() < maxLen) && InGuestRam(a + 1); a += 2)
    {
        const char16_t c = (char16_t)Read16(a);
        if (!c) break;
        w += c;
    }
    // (UTF-16 to UTF-8: surrogate pairs joined, a lone surrogate kept as its own code point)
    std::string s;
    for (size_t i = 0; i < w.size(); i++)
    {
        uint32_t cp = w[i];
        if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < w.size() && w[i + 1] >= 0xDC00 && w[i + 1] < 0xE000)
            cp = 0x10000 + ((cp - 0xD800) << 10) + (w[++i] - 0xDC00);
        if (cp < 0x80) s += (char)cp;
        else if (cp < 0x800) { s += (char)(0xC0 | cp >> 6); s += (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000)
        {
            s += (char)(0xE0 | cp >> 12);
            s += (char)(0x80 | ((cp >> 6) & 0x3F));
            s += (char)(0x80 | (cp & 0x3F));
        }
        else
        {
            s += (char)(0xF0 | cp >> 18);
            s += (char)(0x80 | ((cp >> 12) & 0x3F));
            s += (char)(0x80 | ((cp >> 6) & 0x3F));
            s += (char)(0x80 | (cp & 0x3F));
        }
    }
    return s;
}

// A guest word on the stack, or 0 where nothing is mapped
static uint32_t StackRead32(uint32_t addr) { return InGuestRam(addr) && InGuestRam(addr + 3) ? Read32(addr) : 0; }
static uint64_t StackRead64(uint32_t addr) { return InGuestRam(addr) && InGuestRam(addr + 7) ? Read64(addr) : 0; }

namespace
{
// The variable arguments of a guest call, taken in order as the PowerPC EABI passes them:
// words in GPRs up to r10, doubles in f1..f8, and the rest in the caller's parameter area on
// the stack (r1 + 8). A 64-bit integer takes an odd-even GPR pair or 8 aligned stack bytes.
class GuestArgs
{
public:
    GuestArgs(const PPCContext& ctx, uint32_t variadicRegisterStart) : m_ctx(ctx), m_gpr(variadicRegisterStart), m_stack(ctx.r[1] + 8) {}

    // a 32-bit integer or pointer
    uint32_t Word()
    {
        if (m_gpr <= 10) return m_ctx.r[m_gpr++];
        m_stack = (m_stack + 3) & ~3u;
        const uint32_t v = StackRead32(m_stack);
        m_stack += 4;
        return v;
    }
    // a 64-bit integer (long long)
    uint64_t DoubleWord()
    {
        if (m_gpr % 2 == 0) m_gpr++;   // (pairs start at an odd register)
        if (m_gpr < 10)
        {
            const uint64_t v = (uint64_t)m_ctx.r[m_gpr] << 32 | m_ctx.r[m_gpr + 1];
            m_gpr += 2;
            return v;
        }
        m_stack = (m_stack + 7) & ~7u;
        const uint64_t v = StackRead64(m_stack);
        m_stack += 8;
        return v;
    }
    // a double (floats are promoted to double in a variadic call)
    double Real()
    {
        if (m_fpr <= 8) return m_ctx.f[m_fpr++].f64;
        m_stack = (m_stack + 7) & ~7u;
        const uint64_t bits = StackRead64(m_stack);
        m_stack += 8;
        double d;
        memcpy(&d, &bits, sizeof d);
        return d;
    }
    // a string pointer argument, read as text (maxLen 0: no limit). A zero maximum reads
    // nothing at all, the pointer included.
    std::string String(std::optional<uint32_t> maxLen)
    {
        return maxLen == 0u ? std::string() : GuestString(Word(), maxLen.value_or(0));
    }
    std::string U16String(std::optional<uint32_t> maxLen)
    {
        return maxLen == 0u ? std::string() : GuestU16String(Word(), maxLen.value_or(0));
    }

private:
    const PPCContext& m_ctx;
    uint32_t m_gpr;
    uint32_t m_fpr = 1;
    uint32_t m_stack;
};

// printf of one value with a conversion built at run time
template <class T> std::string FormatOne(const std::string& spec, T value)
{
    char buf[512];
    int n = std::snprintf(buf, sizeof buf, spec.c_str(), value);
    if (n < 0) return {};
    if ((size_t)n < sizeof buf) return std::string(buf, (size_t)n);
    std::string big((size_t)n + 1, '\0');   // (a wide field: the exact size)
    std::snprintf(big.data(), big.size(), spec.c_str(), value);
    big.resize((size_t)n);
    return big;
}

// text padded with spaces to a field width, on the left or (left-justified) on the right
std::string Pad(const std::string& s, uint32_t width, bool left)
{
    if (s.size() >= width) return s;
    return left ? s + std::string(width - s.size(), ' ') : std::string(width - s.size(), ' ') + s;
}
}  // namespace

// ------------------------------------------------------------- GuestFormat
// Copyright 2008 Dolphin Emulator Project
// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Modified for RecompArch (used here under GPL-2.0-or-later; see CREDITS.md): ported from Dolphin's
// Source/Core/Core/HLE/HLE_OS.cpp GetStringVA (commit 44f6a70), with the argument reading of
// Core/HLE/HLE_VarArgs.h VAList. Changes: arguments come from a PPCContext and guest memory
// (GuestArgs) instead of Dolphin's PPC state and MMU; printf from the C library instead of
// fmt::sprintf; the format string is read up to 4096 characters; a field width or precision
// (written out or taken from the arguments with '*') is at most 4096 too, so a format asking
// for billions of characters can't exhaust the host's memory; %s of a null or unmapped
// pointer prints a marker; wide strings and characters (%ls, %lc) become UTF-8 instead of
// Shift-JIS; an unknown conversion is copied through as its own text (Dolphin's copy length
// there is reversed and repeats the rest of the string). Kept from Dolphin on purpose: a zero
// precision on a string (%.0s, %.0ls) reads nothing and takes no argument from the list.

// printf-style formatting of the guest string at controlStringAddress, the arguments starting at GPR
// variadicRegisterStart (then the stack) and, for floating-point conversions, at f1
std::string GuestFormat(const PPCContext& ctx, uint32_t controlStringAddress, uint32_t variadicRegisterStart);
std::string GuestFormat(const PPCContext& ctx, uint32_t controlStringAddress, uint32_t variadicRegisterStart)
{
    const std::string string = GuestString(controlStringAddress, 4096);   // (the hard stop)
    GuestArgs args(ctx, variadicRegisterStart);
    std::string result;
    for (size_t i = 0; i < string.size(); ++i)
    {
        // plain text is copied
        if (string[i] != '%')
        {
            result += string[i];
            continue;
        }

        // "%%" is a percent sign
        const size_t start = i;
        ++i;
        if (i < string.size() && string[i] == '%')
        {
            result += '%';
            continue;
        }

        // flags
        bool leftJustify = false, plusSign = false, spaceSign = false, altForm = false, zeroPad = false;
        for (; i < string.size(); ++i)
        {
            if (string[i] == '-') leftJustify = true;
            else if (string[i] == '+') plusSign = true;
            else if (string[i] == ' ') spaceSign = true;
            else if (string[i] == '#') altForm = true;
            else if (string[i] == '0') zeroPad = true;
            else break;
        }

        // a field width or precision: digits, or '*' for the next integer argument (a negative
        // width means left-justified; a negative precision gives none here, which the caller
        // takes as 0). Either is at most kMaxField: a larger one is taken as kMaxField
        constexpr uint32_t kMaxField = 4096;
        auto takeNumber = [&](bool* leftJustifyFlag) -> std::optional<uint32_t> {
            if (i >= string.size()) return std::nullopt;
            if (string[i] == '*')
            {
                ++i;
                const int32_t v = (int32_t)args.Word();
                if (v >= 0) return std::min((uint32_t)v, kMaxField);
                if (leftJustifyFlag)
                {
                    *leftJustifyFlag = true;
                    return (uint32_t)std::min(-(int64_t)v, (int64_t)kMaxField);
                }
                return std::nullopt;
            }
            const size_t digits = i;
            while (i < string.size() && string[i] >= '0' && string[i] <= '9') ++i;
            if (digits == i) return std::nullopt;
            uint32_t v = 0;
            for (size_t k = digits; k < i && v <= kMaxField; k++) v = v * 10 + (uint32_t)(string[k] - '0');
            return std::min(v, kMaxField);
        };
        const std::optional<uint32_t> width = takeNumber(&leftJustify);
        std::optional<uint32_t> precision;
        if (i < string.size() && string[i] == '.')
        {
            ++i;
            precision = takeNumber(nullptr).value_or(0);
        }

        // length modifier: hh, h, l, ll, L
        enum class Length { None, hh, h, l, ll, L } length = Length::None;
        if (i < string.size() && (string[i] == 'h' || string[i] == 'l' || string[i] == 'L'))
        {
            const char m = string[i++];
            if (m == 'h' && i < string.size() && string[i] == 'h') { ++i; length = Length::hh; }
            else if (m == 'l' && i < string.size() && string[i] == 'l') { ++i; length = Length::ll; }
            else length = m == 'h' ? Length::h : m == 'l' ? Length::l : Length::L;
        }

        // the string ended inside the conversion: the rest goes out as it is
        if (i >= string.size())
        {
            result += string.substr(start);
            break;
        }

        // the options as printf spells them, for the numeric conversions
        auto options = [&](bool withAlt, bool withPrecision) {
            std::string o;
            if (leftJustify) o += '-';
            if (plusSign) o += '+';
            if (spaceSign) o += ' ';
            if (withAlt && altForm) o += '#';
            if (zeroPad) o += '0';
            if (width) o += std::to_string(*width);
            if (withPrecision && precision) o += "." + std::to_string(*precision);
            return o;
        };

        const char conv = string[i];
        switch (conv)
        {
        case 's':
            // a string pointer; the precision limits how much of it is read
            result += Pad(length == Length::l ? args.U16String(precision) : args.String(precision), width.value_or(0), leftJustify);
            break;
        case 'c':
        {
            const int32_t v = (int32_t)args.Word();
            if (length == Length::l)
            {
                // a 16-bit character, as UTF-8
                const char16_t wc = (char16_t)v;
                std::string utf8;
                if (wc < 0x80) utf8 = (char)wc;
                else if (wc < 0x800) { utf8 += (char)(0xC0 | wc >> 6); utf8 += (char)(0x80 | (wc & 0x3F)); }
                else
                {
                    utf8 += (char)(0xE0 | wc >> 12);
                    utf8 += (char)(0x80 | ((wc >> 6) & 0x3F));
                    utf8 += (char)(0x80 | (wc & 0x3F));
                }
                result += Pad(utf8, width.value_or(0), leftJustify);
            }
            else
                result += Pad(std::string(1, (char)v), width.value_or(0), leftJustify);
            break;
        }
        case 'd':
        case 'i':
            // signed: 64-bit for ll, else a word narrowed for h and hh
            if (length == Length::ll)
                result += FormatOne("%" + options(false, true) + PRId64, (int64_t)args.DoubleWord());
            else
            {
                int32_t v = (int32_t)args.Word();
                if (length == Length::h) v = (int16_t)v;
                else if (length == Length::hh) v = (int8_t)v;
                result += FormatOne("%" + options(false, true) + PRId32, v);
            }
            break;
        case 'o':
        case 'x':
        case 'X':
        case 'u':
        {
            // unsigned: the same widths; only octal and hex know the alternative form
            const bool alt = conv != 'u';
            const char* c64 = conv == 'o' ? PRIo64 : conv == 'x' ? PRIx64 : conv == 'X' ? PRIX64 : PRIu64;
            const char* c32 = conv == 'o' ? PRIo32 : conv == 'x' ? PRIx32 : conv == 'X' ? PRIX32 : PRIu32;
            if (length == Length::ll)
                result += FormatOne("%" + options(alt, true) + c64, args.DoubleWord());
            else
            {
                uint32_t v = args.Word();
                if (length == Length::h) v = (uint16_t)v;
                else if (length == Length::hh) v = (uint8_t)v;
                result += FormatOne("%" + options(alt, true) + c32, v);
            }
            break;
        }
        case 'f':
        case 'F':
        case 'e':
        case 'E':
        case 'a':
        case 'A':
        case 'g':
        case 'G':
            // floating point, always a double (L is read the same way)
            result += FormatOne("%" + options(true, true) + conv, args.Real());
            break;
        case 'n':
            // writes nothing and takes no argument here: the game's own code (the original)
            // does the store
            break;
        case 'p':
            // a pointer, as hex digits without a prefix
            result += FormatOne("%" + options(false, false) + PRIx32, args.Word());
            break;
        default:
            // not a conversion this formatter knows: its text goes out untouched
            result.append(string, start, i - start + 1);
            break;
        }
    }
    return result;
}

// Shortens text past any run of trailing CR/LF characters; the logger ends lines itself
static void TrimLineEnd(std::string& text)
{
    std::size_t keptLength = text.size();
    for (; keptLength > 0; --keptLength)
    {
        const char lastCharacter = text[keptLength - 1];
        if (lastCharacter != '\n' && lastCharacter != '\r') break;
    }
    text.resize(keptLength);
}

PPC_OVERRIDE(OSReport)
{
    // OSReport(format, ...): debug output of the game, sent to our log when it has any text
    auto reportText = GuestFormat(ctx, ctx.r[3], 4);
    TrimLineEnd(reportText);
    if (reportText.size() != 0) LOG_INFO("[game report] {}", reportText);
}

PPC_OVERRIDE(OSPanic)
{
    // OSPanic(file, line, format, ...): the game halts by its own decision; we stop with it
    const std::string sourceFile = GuestString(ctx.r[3], 256);
    const auto sourceLine = ctx.r[4];
    auto panicText = GuestFormat(ctx, ctx.r[5], 6);
    TrimLineEnd(panicText);
    FATAL("the game stopped itself through OSPanic ({}, line {}): {}", sourceFile, sourceLine, panicText);
}

PPC_OVERRIDE(OSFatal)
{
    // OSFatal(foreground, background, message): the game shows a fatal error screen. The two
    // colours are pointers into RAM and the message is text; anything else means this address
    // is some other function the recipe took for OSFatal (Xenoblade's is a font routine)
    const uint32_t fg = ctx.r[3], bg = ctx.r[4], msg = ctx.r[5];
    bool looksRight = InGuestRam(fg) && InGuestRam(bg) && InGuestRam(msg);
    uint32_t len = 0;
    if (looksRight)
    {
        // text: no control bytes but tab, CR and LF (bytes from 0x80 up are Shift-JIS and
        // fine), and either a NUL after at least 2 characters or no NUL at all in the first 512
        // bytes (the look stops there, and a message that long is still a message)
        looksRight = false;
        for (; len < 512 && InGuestRam(msg + len); len++)
        {
            const uint8_t c = Read8(msg + len);
            if (c == 0)
            {
                looksRight = len >= 2;
                break;
            }
            if (c < 0x20 && c != '\t' && c != '\r' && c != '\n') break;
        }
        if (len == 512) looksRight = true;
    }
    if (looksRight)
    {
        std::string text = GuestString(msg, len);
        TrimLineEnd(text);
        FATAL("the game stopped with a fatal error (OSFatal, called from {:08x}): {}", ctx.lr, text);
    }
    static bool warned = false;
    if (!warned)
    {
        warned = true;
        LOG_WARN("OSFatal at this address was called with arguments that don't fit it ({:08x}, {:08x}, {:08x}, from {:08x}): "
                 "running the game's own function", fg, bg, msg, ctx.lr);
    }
    PPC_ORIGINAL(OSFatal);
}

PPC_OVERRIDE(VIGetRetraceCount)
{
    // VIGetRetraceCount(): the game reads the field counter. A game that polls it in a loop
    // until the next field waits for frame pacing: with interrupts on, the game thread sleeps
    // until the next event (the VI's) instead of spinning
    PPC_ORIGINAL(VIGetRetraceCount);
    // (no answer before the first: all ones, which the counter is not, so a first 0 is a change)
    static uint32_t lastCount = 0xFFFFFFFFu;
    static uint32_t repeats = 0;
    if (ctx.r[3] != lastCount)
    {
        lastCount = ctx.r[3];
        repeats = 0;
        return;
    }
    if (++repeats > 64 && (ctx.msr & MSR_EE)) Sched_IdleWait();
}
