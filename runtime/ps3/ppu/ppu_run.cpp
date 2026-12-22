// SPDX-License-Identifier: GPL-3.0-or-later
#include "ppu_run.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

namespace ps3
{
namespace
{
void NoSystem(Ppu& c)
{
    std::fprintf(stderr, "PPU: system call %llu, but no system is there\n", (unsigned long long)c.r[11]);
    std::abort();
}
void NoFault(Ppu&, uint32_t address, PpuFault fault)
{
    std::fprintf(stderr, "PPU: %s at %08X\n", fault == PpuFault::Trap ? "trap" : "not an instruction", address);
    std::abort();
}

void MoreTime(Ppu& c) { c.budget = INT64_MAX / 2; }
void NoNative(Ppu& c)
{
    std::fprintf(stderr, "PPU: a system library's function (%08X), but no system is there\n", c.next);
    std::abort();
}

// Which C++ function an address has: one place per instruction over the span of the code
std::vector<PpuFunction> s_functions;
uint32_t s_first = 0;

// ---------------------------------------------------------------- from instruction word to meaning
using Work = void (*)(Ppu&, uint32_t);
enum class Flow : uint8_t { None, Unknown, Branch, Conditional, ToLink, ToCount, System, Trap };
struct Meaning
{
    Work work = nullptr;
    Flow flow = Flow::Unknown;
};
// The control flow entries have no op_ function; these stand in for them and are never called
#define PPU_FLOW(name) [[maybe_unused]] void op_##name(Ppu&, uint32_t) {}
PPU_FLOW(b) PPU_FLOW(bc) PPU_FLOW(bclr) PPU_FLOW(bcctr) PPU_FLOW(sc) PPU_FLOW(tdi) PPU_FLOW(twi) PPU_FLOW(tw) PPU_FLOW(td)
#undef PPU_FLOW

// The leftmost 6 and the last 11 bits settle what an instruction is
struct Decoder
{
    std::unique_ptr<Meaning[]> table{ new Meaning[64 * 2048] };

    void Add(const char* name, uint32_t primary, uint32_t value, uint32_t mask, Work work)
    {
        static const struct { const char* name; Flow flow; } kFlow[] = {
            { "b", Flow::Branch }, { "bc", Flow::Conditional }, { "bclr", Flow::ToLink }, { "bcctr", Flow::ToCount },
            { "sc", Flow::System }, { "tdi", Flow::Trap }, { "twi", Flow::Trap }, { "tw", Flow::Trap }, { "td", Flow::Trap },
        };
        Meaning m{ work, Flow::None };
        for (const auto& f : kFlow)
            if (std::strcmp(f.name, name) == 0) m.flow = f.flow;
        for (uint32_t low = 0; low < 2048; low++)
            if ((low & mask) == value) table[primary * 2048 + low] = m;
    }
    Decoder()
    {
#define PPU_ADD(n, primary, value, mask) Add(#n, primary, value, mask, [](Ppu& c, uint32_t i) { op_##n(c, i); });
#define D(n, p) PPU_ADD(n, p, 0, 0)
#define DS(n, p, x) PPU_ADD(n, p, x, 3)
#define MD(n, x) PPU_ADD(n, 30, (x < 8 ? x << 2 : x << 1), (x < 8 ? 0x1C : 0x1E))
#define X(n, p, x) PPU_ADD(n, p, x << 1, 0x7FE)
#define XO(n, x) PPU_ADD(n, 31, x << 1, 0x3FE)
#define XS(n, x) PPU_ADD(n, 31, x << 2, 0x7FC)
#define A(n, p, x) PPU_ADD(n, p, x << 1, 0x3E)
#define VA(n, x) PPU_ADD(n, 4, x, 0x3F)
#define VX(n, x) PPU_ADD(n, 4, x, 0x7FF)
#define VC(n, x) PPU_ADD(n, 4, x, 0x3FF)
#include "ppu_isa.inc"
#undef D
#undef DS
#undef MD
#undef X
#undef XO
#undef XS
#undef A
#undef VA
#undef VX
#undef VC
#undef PPU_ADD
    }
    const Meaning& operator[](uint32_t i) const { return table[(i >> 26) * 2048 + (i & 2047)]; }
};
} // namespace

void (*g_ppu_system_call)(Ppu&) = NoSystem;
void (*g_ppu_fault)(Ppu&, uint32_t, PpuFault) = NoFault;
void (*g_ppu_out_of_time)(Ppu&) = MoreTime;
void (*g_ppu_native)(Ppu&) = NoNative;
std::atomic<uint64_t> g_ppu_interpreted{ 0 };

void AddPpuFunctions(const PpuFunctionEntry* entries, size_t count)
{
    if (count == 0) return;
    const auto [low, high] = std::minmax_element(entries, entries + count, [](const auto& a, const auto& b) { return a.address < b.address; });
    uint32_t first = low->address, last = high->address;
    if (!s_functions.empty())
    {
        first = std::min(first, s_first);
        last = std::max(last, s_first + uint32_t(s_functions.size() - 1) * 4);
    }
    std::vector<PpuFunction> all((last - first) / 4 + 1);
    std::copy(s_functions.begin(), s_functions.end(), all.begin() + (s_functions.empty() ? 0 : (s_first - first) / 4));
    for (size_t k = 0; k < count; k++) all[(entries[k].address - first) / 4] = entries[k].function;
    s_functions = std::move(all);
    s_first = first;
}

PpuFunction FindPpuFunction(uint32_t address)
{
    const uint32_t place = (address - s_first) / 4; // (below s_first: a huge number)
    if (place < s_functions.size()) return s_functions[place];
    return address >= kPpuNativeFirst && address <= kPpuNativeLast ? g_ppu_native : nullptr;
}

void GoNext(Ppu& c)
{
    if (const PpuFunction f = FindPpuFunction(c.next)) PPU_TAIL f(c);
    PPU_TAIL InterpretNext(c);
}

void InterpretNext(Ppu& c)
{
    static const Decoder decoder;
    uint32_t at = c.next;
    uint64_t done = 0;
    const auto count = [&c, &done] {
        c.budget -= int64_t(done);
        g_ppu_interpreted.fetch_add(done, std::memory_order_relaxed);
        done = 0;
    };
    for (;;)
    {
        const uint32_t i = Load<uint32_t>(c, at), behind = at + 4;
        const Meaning& m = decoder[i];
        done++;
        bool go = true;
        uint32_t target = 0;
        switch (m.flow)
        {
        case Flow::None:
            if (IsReadingTime(i)) count();
            m.work(c, i);
            at = behind;
            continue;
        case Flow::Unknown: count(); g_ppu_fault(c, at, PpuFault::NotAnInstruction); at = behind; continue;
        case Flow::System: count(); g_ppu_system_call(c); at = behind; continue;
        case Flow::Trap:
            count();
            if (TrapStrikesHere(c, i)) g_ppu_fault(c, at, PpuFault::Trap);
            at = behind;
            continue;
        case Flow::Branch: target = uint32_t(int32_t(i << 6) >> 6 & ~3) + (i & 2 ? 0 : at); break;
        case Flow::Conditional:
            target = uint32_t(int32_t(int16_t(i & 0xFFFC))) + (i & 2 ? 0 : at);
            go = BranchTaken(c, i);
            break;
        case Flow::ToLink:
            target = uint32_t(c.lr) & ~3u;
            go = BranchTaken(c, i);
            if (go && !(i & 1))
            {
                c.next = target;
                count();
                return;
            }
            break;
        case Flow::ToCount:
            target = uint32_t(c.ctr) & ~3u;
            go = BranchTaken(c, i);
            break;
        }
        count();
        if (go && target != behind && ((i & 1) || target <= at)) PPU_STOP_POINT // (the translator puts them at the same places)
        if (i & 1) c.lr = behind; // (whether it goes or not)
        if (!go) at = behind;
        else if (!(i & 1))
        {
            if (const PpuFunction f = FindPpuFunction(target))
            {
                c.next = target;
                PPU_TAIL f(c);
            }
            at = target;
        }
        else if (target == behind) at = behind; // how code asks where it is
        else
        {
            Go(c, target);
            if (c.next != behind) return;
            at = behind;
        }
    }
}

void Run(Ppu& c, uint32_t address, uint32_t stop)
{
    c.lr = stop;
    c.next = address;
    do Go(c, c.next);
    while (c.next != stop);
}
} // namespace ps3
