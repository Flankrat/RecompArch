// SPDX-License-Identifier: GPL-3.0-or-later
// The part of sysPrxForUser that is a small C library: texts, memory, printf, malloc, qsort. Bought games call these from the system's own
// parts that are linked into them. Which functions there are and their numbers: PSL1GHT's liblv2 export list (MIT, 44970be); what they
// do is what the C standard says for the names. Not here: the functions for heaps and pools of memory, whose arguments PSL1GHT doesn't name.
#include "../lv2/lv2.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>

namespace ps3::lv2
{
namespace
{
uint8_t Byte(uint32_t at) { return Read<uint8_t>(at); }
uint32_t Length(uint32_t at)
{
    uint32_t n = 0;
    while (Byte(at + n)) n++;
    return n;
}
void Copy(uint32_t to, uint32_t from, uint64_t size) // they may lie in each other
{
    if (!size) return;
    if (!Memory_Usable(to, size) || !Memory_Usable(from, size)) throw BadAddress();
    std::memmove(g_memory + to, g_memory + from, size);
}
uint8_t Lower(uint8_t c) { return c >= 'A' && c <= 'Z' ? uint8_t(c + 32) : c; }
// The first difference decides; zero ends texts
int32_t Compare(uint32_t a, uint32_t b, uint64_t most, bool text, bool any_case)
{
    for (uint64_t k = 0; k < most; k++)
    {
        const uint8_t x = any_case ? Lower(Byte(uint32_t(a + k))) : Byte(uint32_t(a + k)), y = any_case ? Lower(Byte(uint32_t(b + k))) : Byte(uint32_t(b + k));
        if (x != y) return x < y ? -1 : 1;
        if (text && !x) return 0;
    }
    return 0;
}
void AnswerInt(Ppu& c, int32_t v) { Answer(c, uint64_t(int64_t(v))); }

void StrLen(Ppu& c) { Answer(c, Length(uint32_t(c.r[3]))); }
void StrCmp(Ppu& c) { AnswerInt(c, Compare(uint32_t(c.r[3]), uint32_t(c.r[4]), ~0ull, true, false)); }
void StrNCmp(Ppu& c) { AnswerInt(c, Compare(uint32_t(c.r[3]), uint32_t(c.r[4]), c.r[5], true, false)); }
void StrNCaseCmp(Ppu& c) { AnswerInt(c, Compare(uint32_t(c.r[3]), uint32_t(c.r[4]), c.r[5], true, true)); }
void MemCmp(Ppu& c) { AnswerInt(c, Compare(uint32_t(c.r[3]), uint32_t(c.r[4]), c.r[5], false, false)); }
// (these give back their first argument, which stands in the answer's place already)
void StrCpy(Ppu& c) { Copy(uint32_t(c.r[3]), uint32_t(c.r[4]), uint64_t(Length(uint32_t(c.r[4]))) + 1); }
void StrCat(Ppu& c) { Copy(uint32_t(c.r[3]) + Length(uint32_t(c.r[3])), uint32_t(c.r[4]), uint64_t(Length(uint32_t(c.r[4]))) + 1); }
void StrNCpy(Ppu& c)
{
    bool over = false;
    for (uint64_t k = 0; k < c.r[5]; k++) // what is left is filled with zeros
    {
        const uint8_t v = over ? 0 : Byte(uint32_t(c.r[4] + k));
        over = over || !v;
        Write<uint8_t>(uint32_t(c.r[3] + k), v);
    }
}
void StrNCat(Ppu& c)
{
    uint32_t to = uint32_t(c.r[3]) + Length(uint32_t(c.r[3]));
    for (uint64_t k = 0; k < c.r[5]; k++)
    {
        const uint8_t v = Byte(uint32_t(c.r[4] + k));
        if (!v) break;
        Write<uint8_t>(to++, v);
    }
    Write<uint8_t>(to, 0);
}
template <bool Last> void StrChr(Ppu& c)
{
    uint32_t found = 0;
    for (uint32_t at = uint32_t(c.r[3]);; at++)
    {
        const uint8_t v = Byte(at);
        if (v == uint8_t(c.r[4]))
        {
            found = at;
            if (!Last) break;
        }
        if (!v) break;
    }
    Answer(c, found);
}
void MemChr(Ppu& c)
{
    for (uint64_t k = 0; k < c.r[5]; k++)
        if (Byte(uint32_t(c.r[3] + k)) == uint8_t(c.r[4])) return Answer(c, uint32_t(c.r[3] + k));
    Answer(c, 0);
}
void MemCpy(Ppu& c) { Copy(uint32_t(c.r[3]), uint32_t(c.r[4]), c.r[5]); }
void MemSet(Ppu& c)
{
    if (!c.r[5]) return;
    if (!Memory_Usable(uint32_t(c.r[3]), c.r[5])) throw BadAddress();
    std::memset(g_memory + uint32_t(c.r[3]), int(c.r[4] & 255), c.r[5]);
}
void ToLower(Ppu& c) { AnswerInt(c, c.r[3] <= 255 ? Lower(uint8_t(c.r[3])) : int32_t(c.r[3])); }
void ToUpper(Ppu& c) { AnswerInt(c, c.r[3] >= 'a' && c.r[3] <= 'z' ? int32_t(c.r[3]) - 32 : int32_t(c.r[3])); }

// ---- printf. Its arguments are 64 bits each, the first in registers and the others on the stack; a list of them ("va_list") is the
// address of the next one. Numbers with a point come the same way, as doubles
struct Arguments
{
    Ppu& c;
    uint32_t next;     // the register's number, counted from r3, or
    uint32_t list = 0; // the address of a list
    uint64_t Take()
    {
        if (list) return list += 8, Read<uint64_t>(list - 8);
        const uint32_t n = next++;
        return n < 8 ? c.r[3 + n] : Read<uint64_t>(uint32_t(c.r[1]) + 48 + 8 * n);
    }
};
std::string Format(uint32_t at, Arguments a)
{
    std::string out;
    while (const uint8_t ch = Byte(at++))
    {
        if (out.size() > 1 << 20) break;
        if (ch != '%')
        {
            out += char(ch);
            continue;
        }
        std::string how = "%";
        int width = 0, precision = -1, longs = 0, shorts = 0;
        uint8_t v = Byte(at);
        for (; v && std::strchr("-+ #0", v); v = Byte(++at)) how += char(v);
        const auto number = [&] {
            if (v == '*')
            {
                v = Byte(++at);
                return int(int32_t(a.Take()));
            }
            int n = 0;
            for (; v >= '0' && v <= '9'; v = Byte(++at)) n = std::min(n * 10 + v - '0', 4096);
            return n;
        };
        width = std::clamp(number(), -4096, 4096);
        if (width < 0) how += '-', width = -width;
        if (v == '.') v = Byte(++at), precision = std::min(number(), 4096);
        for (; v && std::strchr("hlLjzt", v); v = Byte(++at)) v == 'h' ? shorts++ : longs++;
        if (!v) break;
        at++;
        how += std::to_string(width);
        if (precision >= 0) how += "." + std::to_string(precision);
        char text[8300];
        switch (v)
        {
        case '%': out += '%'; continue;
        case 'c': std::snprintf(text, sizeof text, (how + "c").c_str(), int(a.Take() & 255)); break;
        case 's':
        {
            const uint32_t from = uint32_t(a.Take());
            const std::string s = from ? ReadText(from, precision >= 0 ? size_t(precision) : 1 << 20) : "(null)";
            if (s.size() < size_t(width)) std::snprintf(text, sizeof text, (how + "s").c_str(), s.c_str());
            else
            {
                out += s;
                continue;
            }
            break;
        }
        case 'd': case 'i':
        {
            const uint64_t raw = a.Take();
            const int64_t n = longs ? int64_t(raw) : shorts > 1 ? int8_t(raw) : shorts ? int16_t(raw) : int32_t(raw);
            std::snprintf(text, sizeof text, (how + "lld").c_str(), static_cast<long long>(n));
            break;
        }
        case 'u': case 'x': case 'X': case 'o':
        {
            const uint64_t raw = a.Take(), n = longs ? raw : shorts > 1 ? uint8_t(raw) : shorts ? uint16_t(raw) : uint32_t(raw);
            std::snprintf(text, sizeof text, (how + "ll" + char(v)).c_str(), static_cast<unsigned long long>(n));
            break;
        }
        case 'p': std::snprintf(text, sizeof text, "%x", unsigned(a.Take())); break; // (how it looks is unsettled)
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': std::snprintf(text, sizeof text, (how + char(v)).c_str(), std::bit_cast<double>(a.Take())); break;
        case 'n': a.Take(); continue; // (nothing is written through it)
        default: out += '%', out += char(v); continue;
        }
        out += text;
    }
    return out;
}
void Out(const std::string& text)
{
    if (g_options.print) g_options.print(0, text.data(), text.size());
}
// size counts the 0 at the end; what doesn't fit is left out, and still counted
void Put(Ppu& c, uint32_t to, uint64_t size, const std::string& text)
{
    if (size)
    {
        const size_t n = std::min<uint64_t>(text.size(), size - 1);
        if (!Memory_Usable(to, n + 1)) throw BadAddress();
        std::memcpy(g_memory + to, text.data(), n);
        g_memory[to + n] = 0;
    }
    AnswerInt(c, int32_t(text.size()));
}
template <bool List> void Printf(Ppu& c)
{
    const std::string t = Format(uint32_t(c.r[3]), { c, 1, List ? uint32_t(c.r[4]) : 0 });
    Out(t);
    AnswerInt(c, int32_t(t.size()));
}
template <bool List> void Sprintf(Ppu& c)
{
    const uint32_t to = uint32_t(c.r[3]);
    Put(c, to, 1ull << 31, Format(uint32_t(c.r[4]), { c, 2, List ? uint32_t(c.r[5]) : 0 }));
}
template <bool List> void Snprintf(Ppu& c)
{
    const uint32_t to = uint32_t(c.r[3]);
    const uint64_t size = c.r[4];
    Put(c, to, size, Format(uint32_t(c.r[5]), { c, 3, List ? uint32_t(c.r[6]) : 0 }));
}
void PutChar(Ppu& c)
{
    Out(std::string(1, char(c.r[3])));
    AnswerError(c, kOk);
}
void ConsoleWrite(Ppu& c)
{
    const uint32_t from = uint32_t(c.r[3]), size = uint32_t(c.r[4]);
    if (size && !Memory_Usable(from, size)) throw BadAddress();
    Out(std::string(reinterpret_cast<const char*>(g_memory) + from, size));
    AnswerError(c, kOk);
}

// ---- malloc: pieces in blocks of a MiB or more, which stay
constexpr uint32_t kBlock = 0x100000;
std::map<uint32_t, uint32_t> s_free, s_used; // address and size
void Allocate(Ppu& c, uint64_t size, uint64_t align)
{
    if (align < 16) align = 16;
    size = (std::max<uint64_t>(size, 1) + 15) & ~15ull;
    if (size > 0x0D000000 || align & (align - 1) || align > kBlock) return Answer(c, 0);
    for (int turn = 0; turn < 2; turn++)
    {
        for (const auto& [at, room] : s_free)
        {
            const uint64_t to = (at + align - 1) & ~(align - 1), before = to - at;
            if (before + size > room) continue;
            const uint32_t rest = uint32_t(room - before - size), start = at;
            s_free.erase(start);
            if (before) s_free[start] = uint32_t(before);
            if (rest) s_free[uint32_t(to + size)] = rest;
            s_used[uint32_t(to)] = uint32_t(size);
            return Answer(c, to);
        }
        const uint32_t block = uint32_t((size + align + kBlock - 1) / kBlock * kBlock), at = Memory_NewStack(block);
        if (!at) break;
        s_free[at] = block;
    }
    Answer(c, 0);
}
void Malloc(Ppu& c) { Allocate(c, c.r[3], 16); }
void MemAlign(Ppu& c) { Allocate(c, c.r[4], c.r[3]); }
void Free(Ppu& c)
{
    const auto piece = s_used.find(uint32_t(c.r[3]));
    if (piece == s_used.end()) return; // (nothing, or not one of ours)
    auto [at, size] = *piece;
    s_used.erase(piece);
    if (const auto after = s_free.find(at + size); after != s_free.end()) size += after->second, s_free.erase(after);
    if (auto before = s_free.lower_bound(at); before != s_free.begin() && (--before, before->first + before->second == at)) before->second += size;
    else s_free[at] = size;
}

// ---- sorting, with the program's own function that compares two
void QSort(Ppu& c)
{
    const uint32_t base = uint32_t(c.r[3]), function = uint32_t(c.r[6]);
    const uint64_t count = c.r[4], size = c.r[5];
    if (count < 2 || !size) return;
    if (count > 1u << 28 || size > 1u << 20 || !Memory_Usable(base, count * size)) throw BadAddress();
    // (a heap in place: no memory of its own, never slow, and safe with a function that contradicts itself)
    const auto at = [&](uint64_t k) { return uint32_t(base + k * size); };
    const auto less = [&](uint64_t a, uint64_t b) { return int32_t(CallProgram(c, function, { at(a), at(b) })) < 0; };
    const auto swap = [&](uint64_t a, uint64_t b) { std::swap_ranges(g_memory + at(a), g_memory + at(a) + size, g_memory + at(b)); };
    const auto sink = [&](uint64_t top, uint64_t end) {
        for (uint64_t child; (child = 2 * top + 1) < end; top = child)
        {
            if (child + 1 < end && less(child, child + 1)) child++;
            if (!less(top, child)) return;
            swap(top, child);
        }
    };
    for (uint64_t k = count / 2; k-- > 0;) sink(k, count);
    for (uint64_t end = count - 1; end > 0; end--) swap(0, end), sink(0, end);
}

uint64_t s_random = 0;
uint32_t RandomNumber(uint32_t at, uint64_t size) // the same ones in every run: a program must run the same each time
{
    if (size > 4096 || !Memory_Usable(at, size)) return kInvalid; // (the most is unsettled)
    for (uint64_t k = 0; k < size; k++)
    {
        s_random += 0x9E3779B97F4A7C15ull; // SplitMix64
        uint64_t v = s_random;
        v = (v ^ v >> 30) * 0xBF58476D1CE4E5B9ull;
        v = (v ^ v >> 27) * 0x94D049BB133111EBull;
        g_memory[at + k] = uint8_t((v ^ v >> 31) >> 24);
    }
    return kOk;
}
void IsStack(Ppu& c) { Answer(c, c.r[3] >= Self().stack && c.r[3] < uint64_t(Self().stack) + Self().stack_size); }
} // namespace

void Basics_Start()
{
    s_free.clear(), s_used.clear();
    s_random = 0;
    AddLibrary({ { "sysPrxForUser", 0x2D36462B, StrLen }, { "sysPrxForUser", 0x459B4393, StrCmp }, { "sysPrxForUser", 0x04E83D2C, StrNCmp },
                 { "sysPrxForUser", 0x1CA525A2, StrNCaseCmp }, { "sysPrxForUser", 0x99C88692, StrCpy }, { "sysPrxForUser", 0xD3039D4D, StrNCpy },
                 { "sysPrxForUser", 0x052D29A6, StrCat }, { "sysPrxForUser", 0x996F7CF8, StrNCat }, { "sysPrxForUser", 0x7498887B, StrChr<false> },
                 { "sysPrxForUser", 0x191F0C4A, StrChr<true> }, { "sysPrxForUser", 0xFB5DB080, MemCmp }, { "sysPrxForUser", 0x3BD53C7B, MemChr },
                 { "sysPrxForUser", 0x6BF66EA7, MemCpy }, { "sysPrxForUser", 0x27427742, MemCpy }, { "sysPrxForUser", 0x68B9B011, MemSet },
                 { "sysPrxForUser", 0x4B2F301A, ToLower }, { "sysPrxForUser", 0xEEF75113, ToUpper } });
    AddLibrary({ { "sysPrxForUser", 0x9F04F7AF, Printf<false> }, { "sysPrxForUser", 0xFA7F693D, Printf<true> }, { "sysPrxForUser", 0xA1F9EAFE, Sprintf<false> },
                 { "sysPrxForUser", 0x791B9219, Sprintf<true> }, { "sysPrxForUser", 0x06574237, Snprintf<false> }, { "sysPrxForUser", 0x0618936B, Snprintf<true> },
                 { "sysPrxForUser", 0xE66BAC36, PutChar }, { "sysPrxForUser", 0xF57E1D6F, ConsoleWrite }, { "sysPrxForUser", 0xBDB18F83, Malloc },
                 { "sysPrxForUser", 0x318F17E1, MemAlign }, { "sysPrxForUser", 0xF7F7FB20, Free }, { "sysPrxForUser", 0xC4FD6121, QSort },
                 { "sysPrxForUser", 0x71A8472A, LV2_CALL(RandomNumber) }, { "sysPrxForUser", 0x4F7172C9, IsStack } });
}
} // namespace ps3::lv2
