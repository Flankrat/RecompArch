// SPDX-License-Identifier: GPL-3.0-or-later
//
// The vector units, on small programs put together here: when results can be seen, which of two
// instructions side by side wins, flags lane by lane. The expected values are worked out by hand from the
// rules in runtime/ps2/vu.h. The elementary functions are checked against a real console here, the rest by
// ps2autotests' programs (main.cpp --program).
#include <cstdio>
#include <cstring>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include "ps2/vu.h"

void Check(bool ok, const std::string& what);

namespace
{
enum : uint32_t { X = 8, Y = 4, Z = 2, W = 1, XYZW = 15 };
constexpr uint32_t ONE = 0x3F800000, TWO = 0x40000000, END = 0x40000000, NUMBER = 0x80000000;

struct Named
{
    const char* name;
    uint32_t word;
    bool special;
};
constexpr uint32_t SpecialWord(uint32_t n) { return n < 0x40 ? n : (n & 3) | 0x3C | ((n - 0x40) & 0x7C) << 4; }
const Named kNames[] = {
#define VU_SPECIAL(n, name, ...) {#name, SpecialWord(n), true},
#define VU_LOWER(n, name, ...) {#name, (uint32_t)(n) << 25, false},
#include "ps2/vu_isa.inc"
#undef VU_SPECIAL
#undef VU_LOWER
};
uint32_t Word(const std::string& name)
{
    for (const Named& n : kNames)
        if (name == n.name)
            return n.word;
    Check(false, "no instruction " + name);
    return 0;
}
uint32_t Op(const std::string& name, uint32_t dest = 0, uint32_t d = 0, uint32_t s = 0, uint32_t t = 0)
{
    return Word(name) | dest << 21 | t << 16 | s << 11 | d << 6;
}
uint32_t Lo(const std::string& name, uint32_t dest = 0, uint32_t d = 0, uint32_t s = 0, uint32_t t = 0)
{
    return Op(name, dest, d, s, t) | 0x80000000; // main code 0x40
}
uint32_t Li(const std::string& name, uint32_t t, uint32_t s, uint32_t imm) { return Word(name) | t << 16 | s << 11 | (imm & 0x7FF); }

struct Bench
{
    std::vector<uint8_t> mem = std::vector<uint8_t>(0x4000), code = std::vector<uint8_t>(0x4000), mem1 = mem, code1 = code;
    vu::Machine m, m1;
    uint32_t at = 0;
    const uint32_t nop = Op("nop"), idle = Lo("move");
    explicit Bench(int unit = 1)
    {
        vu::Reset(m, unit, mem.data(), code.data());
        vu::Reset(m1, 1, mem1.data(), code1.data());
        if (unit == 0)
            m.other = &m1;
    }
    Bench& Pair(uint32_t upper, uint32_t lower)
    {
        std::memcpy(&code[at], &lower, 4);
        std::memcpy(&code[at + 4], &upper, 4);
        at += 8;
        return *this;
    }
    Bench& Up(uint32_t w) { return Pair(w, idle); }
    Bench& Low(uint32_t w) { return Pair(nop, w); }
    Bench& Wait(int n)
    {
        while (n-- > 0)
            Pair(nop, idle);
        return *this;
    }
    void Go()
    {
        Pair(nop | END, idle).Pair(nop, idle);
        vu::Start(m, 0);
        vu::Run(m, 100000);
        Check(!m.running && !m.problem, "a test program for the vector unit didn't end");
        at = 0;
    }
};
void Is(uint32_t got, uint32_t want, const std::string& what)
{
    char t[64];
    std::snprintf(t, sizeof t, ": %08x, wanted %08x", got, want);
    Check(got == want, "vector unit, " + what + t);
}

void Rows()
{
    for (const Named& n : kNames)
    {
        const vu::OpInfo* o = n.special ? vu::FindSpecial(n.word) : vu::FindLower(n.word);
        Check(o && !std::strcmp(o->name, n.name), std::string("vector unit table: ") + n.name);
        const bool upper = vu::FindUpper(n.word) != nullptr, lower = vu::FindLower(n.word | 0x80000000) != nullptr;
        Check(!n.special || upper != lower, std::string("vector unit table, upper or lower: ") + n.name);
    }
}

void FlagsAndTime()
{
    {   // x too big, y exactly zero, z negative, w not asked for
        Bench b;
        b.m.vf[1] = {.w = {0x7FFFFFFF, ONE, ONE, ONE}};
        b.m.vf[2] = {.w = {0x7FFFFFFF, ONE ^ ee::FSIGN, TWO ^ ee::FSIGN, ONE}};
        b.m.vf[3].w[3] = 77;
        b.Up(Op("add", X | Y | Z, 3, 1, 2)).Go();
        Is(b.m.vf[3].w[0], 0x7FFFFFFF, "too big a sum");
        Is(b.m.vf[3].w[2], ONE ^ ee::FSIGN, "1 - 2");
        Is(b.m.vf[3].w[3], 77, "a lane that wasn't asked for");
        Is(b.m.mac, 0x8000 | 0x0020 | 0x0004, "the flags of the lanes");
        Is(b.m.status, 0x2CB, "the status flags"); // zero, sign, overflow, now and since
    }
    {   // too small: zero, and both flags
        Bench b;
        b.m.vf[1] = vu::All(0x00800000);
        b.m.vf[2] = vu::All(0x3F000000);
        b.Up(Op("mul", W, 3, 1, 2)).Go();
        Is(b.m.vf[3].w[3], 0, "half of the smallest number");
        Is(b.m.mac, 0x0101, "flags of a result that is too small");
    }
    for (int gap = 1; gap <= 6; gap++) // a flag can be read four pairs after the calculation, not earlier
    {
        Bench b;
        b.Up(Op("sub", XYZW, 3, 0, 0)); // all zero
        b.Wait(gap - 1).Low(Li("fmor", 5, 0, 0)).Go();
        Is(b.m.vi[5], gap >= 4 ? 0xF : 0, "flags read after " + std::to_string(gap) + " pairs");
    }
    {   // a calculation waits for its operand: 1 + 1 + 1 through the same register
        Bench b;
        b.m.vf[1] = vu::All(ONE);
        b.Up(Op("add", XYZW, 2, 1, 1)).Up(Op("add", XYZW, 3, 2, 1)).Go();
        Is(b.m.vf[3].w[1], 0x40400000, "a result used by the next pair");
        Bench c;
        c.Up(Op("add", XYZW, 2, 1, 1)).Up(Op("add", X, 3, 4, 1)).Go();
        Is((uint32_t)(b.m.cycles - c.m.cycles), 3, "how long the next pair waits for it");
    }
    {   // the "since" flags stay until they are cleared
        Bench b;
        b.Up(Op("sub", X, 3, 0, 0)).Wait(4).Up(Op("add", W, 3, 0, 0)).Wait(4).Low(Word("fsor") | 6 << 16).Low(Word("fsset")).Go();
        Is(b.m.vi[6], 0x40, "an old zero flag");
        Is(b.m.status, 0, "cleared flags");
    }
    {   // the accumulator, and a cross product
        Bench b;
        b.m.vf[1] = {.w = {ONE, 0, 0, 9}};
        b.m.vf[2] = {.w = {0, ONE, 0, 9}};
        b.m.vf[3].w[3] = 77;
        b.Up(Op("opmula", X | Y | Z, 0, 1, 2)).Up(Op("opmsub", X | Y | Z, 3, 2, 1)).Go();
        Check(b.m.vf[3].w[0] == 0 && b.m.vf[3].w[1] == 0 && b.m.vf[3].w[2] == ONE && b.m.vf[3].w[3] == 77, "x cross y is z");
    }
    {   // what a division ran into stays in the "since" flags when the next one is fine
        Bench b;
        b.m.vf[1] = vu::All(ONE);
        const uint32_t w_by_x = Lo("div") | 3 << 21 | 1 << 11;
        b.Low(w_by_x | 0 << 23 | 0 << 16).Low(Lo("waitq")).Low(w_by_x | 0 << 23 | 1 << 16).Low(Lo("waitq")).Go();
        Is(b.m.q, ONE, "1 / 1");
        Is(b.m.status, 0x800, "the flags after 1 / 0 and 1 / 1");
    }
    {   // an operand lane that nobody wrote doesn't wait; mr32 reads the lane beside the one it writes
        int64_t took[3];
        const uint32_t lanes[3] = {W, X, Y}; // reads x (just written), y, z
        for (int k = 0; k < 3; k++)
        {
            Bench b;
            b.m.vf[1] = vu::All(ONE);
            b.Up(Op("add", X, 2, 1, 1)).Low(Lo("mr32", lanes[k], 0, 2, 3)).Wait(4).Go();
            took[k] = b.m.cycles;
        }
        Check(took[0] == took[1] + 3 && took[1] == took[2], "vector unit, which lanes mr32 waits for");
    }
    {   // the elementary function unit is free again one cycle before its result would show
        Bench b, c;
        b.Low(Lo("esadd", 0, 0, 0)).Low(Lo("waitp")).Go();
        c.Low(Lo("esadd", 0, 0, 0)).Wait(1).Go();
        // the first pair runs at 1, its result shows at 12, waitp goes on at 11; two pairs follow
        Is((uint32_t)b.m.cycles, 13, "waiting for the elementary function unit");
        Is((uint32_t)c.m.cycles, 12, "the end of a program waits for it too");
    }
    {   // the same for an operand of which one lane counts for all
        int64_t took[2];
        for (int k = 0; k < 2; k++)
        {
            Bench b;
            b.Up(Op("add", X, 2, 0, 0)).Up(Op(k ? "addy" : "addx", W, 3, 0, 2)).Wait(4).Go();
            took[k] = b.m.cycles;
        }
        Check(took[0] == took[1] + 3, "vector unit, which lane of a broadcast operand is waited for");
    }
    {   // an accumulator that got too big stays the answer, whatever is added
        Bench b;
        b.m.vf[1] = vu::All(0x7FFFFFFF);
        b.m.vf[2] = vu::All(ONE);
        b.Up(Op("adda", X, 0, 1, 1)).Up(Op("msub", X | Y, 3, 1, 2)).Go();
        Is(b.m.vf[3].w[0], 0x7FFFFFFF, "too big an accumulator");
        Is(b.m.vf[3].w[1], 0xFFFFFFFF, "0 - the biggest number");
        Is(b.m.mac & 0x8000, 0x8000, "its flag");
        Is(b.m.mac & 0x4000, 0, "no flag in the lane beside it");
    }
    {   // lanes turned, whole numbers with bits after the point
        Bench b;
        b.m.vf[1] = {.w = {1, 2, 3, 4}};
        b.m.vf[2] = {.w = {0x3FC00000, 0xBFC00000, 0x4F000000, 0x00000001}}; // 1.5, -1.5, 2^31, next to nothing
        b.Low(Lo("mr32", XYZW, 0, 1, 3)).Up(Op("ftoi4", XYZW, 0, 2, 4)).Up(Op("ftoi0", XYZW, 0, 2, 5));
        b.Up(Op("itof4", XYZW, 0, 4, 6)).Up(Op("itof15", X, 0, 1, 7)).Go();
        Check(b.m.vf[3].w[0] == 2 && b.m.vf[3].w[1] == 3 && b.m.vf[3].w[2] == 4 && b.m.vf[3].w[3] == 1, "vector unit, mr32");
        Check(b.m.vf[4].w[0] == 24 && b.m.vf[4].sw[1] == -24 && b.m.vf[4].w[2] == 0x7FFFFFFF && b.m.vf[4].w[3] == 0, "vector unit, ftoi4");
        Check(b.m.vf[5].w[0] == 1 && b.m.vf[5].sw[1] == -1, "vector unit, ftoi0 cuts off");
        Check(b.m.vf[6].w[0] == 0x3FC00000 && b.m.vf[6].w[1] == 0xBFC00000, "vector unit, itof4 undoes ftoi4");
        Is(b.m.vf[7].w[0], 0x38000000, "1 / 32768");
    }
    {   // the random numbers: 23 bits that move up
        Bench b;
        b.m.vf[1].w[0] = 0x10;
        b.Low(Lo("rinit", 0, 0, 1)).Low(Lo("rnext", X, 0, 0, 2)).Low(Lo("rnext", X, 0, 0, 3)).Go();
        Is(b.m.vf[2].w[0], ONE | 0x21, "the next random number");
        Is(b.m.vf[3].w[0], ONE | 0x42, "and the one after it");
    }
    {   // one lane for all, the number in the lower word
        Bench b;
        b.m.vf[1] = {.w = {ONE, TWO, 0x40400000, 0x40800000}};
        b.Pair(Op("nop") | NUMBER, 0x40A00000).Up(Op("muli", XYZW, 4, 1)).Up(Op("mulw", X, 5, 1, 1)).Go();
        Is(b.m.vf[4].w[1], 0x41200000, "2 * I");
        Is(b.m.vf[5].w[0], 0x40800000, "x * w");
    }
}

void SideBySide()
{
    {   // the lower one reads the old value, though the upper one writes the register
        Bench b;
        b.m.vf[1] = vu::All(ONE);
        b.m.vf[2] = vu::All(7);
        b.Pair(Op("add", XYZW, 2, 1, 1), Lo("move", XYZW, 0, 2, 3)).Go();
        Is(b.m.vf[3].w[0], 7, "a lower instruction beside one that writes what it reads");
        Is(b.m.vf[2].w[0], TWO, "the upper result");
    }
    {   // both write the same one
        Bench b;
        b.m.vf[1] = vu::All(ONE);
        b.m.vf[4] = vu::All(9);
        b.Pair(Op("add", X, 2, 1, 1), Lo("move", XYZW, 0, 4, 2)).Go();
        Is(b.m.vf[2].w[0], TWO, "two results for one register");
        Is(b.m.vf[2].w[1], 0, "the losing instruction doesn't run at all");
    }
    {   // clipping: beyond +w in x, beyond -w in y, inside in z; then once more
        Bench b;
        b.m.vf[1] = {.w = {TWO, TWO ^ ee::FSIGN, 0, 0}};
        b.Up(Op("clip", X | Y | Z, 0, 1, 0)).Up(Op("clip", X | Y | Z, 0, 0, 0)).Go();
        Is(b.m.clip, 0x09 << 6, "two clip judgements");
        Bench c; // a number too small for the format counts as zero, on both sides
        c.m.vf[1] = {.w = {0x007FFFFF, 0x807FFFFF, 0x00800000, 5}};
        c.Up(Op("clip", X | Y | Z, 0, 1, 1)).Go();
        Is(c.m.clip, 0x10, "clipping next to zero");
    }
}

void WholeNumbersAndBranches()
{
    for (int gap = 0; gap < 3; gap++) // a branch right behind the calculation still sees the old value
    {
        Bench b;
        b.Low(Li("iaddiu", 1, 0, 5)).Wait(gap).Low(Li("ibne", 1, 0, 2)).Wait(1); // over the next one
        b.Low(Li("iaddiu", 2, 0, 1)).Go();
        Is(b.m.vi[2], gap ? 0 : 1, "a branch " + std::to_string(gap) + " pairs after a calculation");
    }
    {   // unless the branch had to wait for something else meanwhile
        Bench b;
        b.Pair(Op("add", X, 2, 0, 0), Li("iaddiu", 1, 0, 5)).Pair(Op("add", X, 3, 2, 0), Li("ibne", 1, 0, 2)).Wait(1);
        b.Low(Li("iaddiu", 2, 0, 1)).Go();
        Is(b.m.vi[2], 0, "a branch held up beside a calculation that waits");
    }
    {   // but it waits for a load
        Bench b;
        b.mem[0x20] = 5;
        b.Low(Li("ilw", 1, 0, 2) | X << 21).Low(Li("ibne", 1, 0, 2)).Wait(1).Low(Li("iaddiu", 2, 0, 1)).Go();
        Is(b.m.vi[1], 5, "a loaded whole number");
        Is(b.m.vi[2], 0, "a branch behind a load");
    }
    {   // the pair behind a branch runs; so does the one behind the end bit
        Bench b;
        b.Low(Li("b", 0, 0, 2)).Low(Li("iaddiu", 1, 0, 1)).Low(Li("iaddiu", 2, 0, 1));
        b.Pair(b.nop | END, b.idle).Low(Li("iaddiu", 3, 0, 1)).Low(Li("iaddiu", 4, 0, 1));
        vu::Start(b.m, 0), vu::Run(b.m, 1000);
        Check(b.m.vi[1] == 1 && b.m.vi[2] == 0 && b.m.vi[3] == 1 && b.m.vi[4] == 0 && b.m.pc == 5 * 8, "delay slots of a branch and of the end");
    }
    {   // a call and the way back; the call's own slot runs first
        Bench b;
        b.Low(Li("bal", 5, 0, 3)).Low(Li("iaddiu", 1, 0, 1)).Low(Li("iaddiu", 2, 0, 1)).Low(Li("b", 0, 0, 3));
        b.Low(Li("jr", 0, 5, 0)).Low(Li("iaddiu", 3, 0, 1)).Wait(1).Go();
        Check(b.m.vi[5] == 2 && b.m.vi[1] == 1 && b.m.vi[2] == 1 && b.m.vi[3] == 1, "vector unit, a call and its return");
    }
    {   // how long the divider takes: a waiting instruction goes on in the cycle the result is there
        const std::pair<const char*, uint32_t> takes[] = {{"div", 7}, {"sqrt", 7}, {"rsqrt", 13}};
        for (const auto& [name, cycles] : takes)
        {
            Bench b;
            b.Low(Lo(name)).Low(Lo("waitq")).Go();
            Is((uint32_t)b.m.cycles, 1 + cycles + 2, std::string("the time of ") + name); // (and the two pairs of the end)
        }
    }
    {   // counting addresses, one lane of memory
        Bench b;
        b.m.vi[1] = 0x3FF;
        b.m.vf[1] = {.w = {1, 2, 3, 4}};
        b.Low(Lo("sqi", Y, 0, 1, 1)).Low(Lo("sqd", W, 0, 1, 2)).Go();
        uint32_t v[2];
        std::memcpy(&v[0], &b.mem[0x3FF4], 4), std::memcpy(&v[1], &b.mem[0x3FFC], 4);
        Check(v[0] == 2 && b.m.vi[1] == 0x400 && v[1] == 4 && b.m.vi[2] == 0xFFFF, "stores that count their address");
    }
    {   // unit 0 reaches unit 1's registers
        Bench b(0);
        b.m1.vf[3] = {.w = {5, 6, 7, 8}};
        b.m1.vi[2] = 0x1234;
        b.m.vi[1] = 0x400;
        b.Low(Word("lq") | XYZW << 21 | 4 << 16 | 1 << 11 | 3).Low(Word("ilw") | X << 21 | 5 << 16 | 1 << 11 | 0x22);
        b.Low(Word("isw") | X << 21 | 1 << 16 | 1 << 11 | 0x27).Low(Word("isw") | X << 21 | 1 << 16 | 1 << 11 | 0x20).Go();
        Check(b.m.vf[4].w[3] == 8 && b.m.vi[5] == 0x1234 && b.m1.vi[7] == 0x400 && b.m1.vi[0] == 0, "unit 1's registers in unit 0's memory");
    }
}

// The elementary functions, against a real console (vu/lower/efu of ps2autotests).
const struct
{
    const char* function;
    uint32_t from[4], result;
} kHardware[] = {
#include "vu_hardware.inc"
};
void Elementary()
{
    for (const auto& h : kHardware)
    {
        Bench b;
        std::memcpy(&b.m.vf[1], h.from, 16);
        b.Low(Lo(h.function, Z, 0, 1)).Low(Lo("waitp")).Low(Lo("mfp", X, 0, 0, 2)).Go(); // (lane 2 for those of one number)
        Is(b.m.vf[2].w[0], h.result, h.function);
    }
}

// Anything may lie in a unit's memory when it is started. It must end, stop with a problem, or run on; never
// leave its memories (the sanitizer build looks) or change the registers that are constant.
void Anything()
{
    std::mt19937 rng(20261222);
    uint64_t ran = 0;
    for (int n = 0; n < 300; n++)
    {
        Bench b(n & 1);
        for (uint32_t at = 0; at < 0x4000; at += 8)
        {
            const Named* pick[2];
            do
                pick[0] = &kNames[rng() % std::size(kNames)];
            while (!pick[0]->special || !vu::FindUpper(pick[0]->word));
            do
                pick[1] = &kNames[rng() % std::size(kNames)];
            while (!vu::FindLower(pick[1]->word | (pick[1]->special ? 0x80000000 : 0)));
            // free bits: the registers, lanes and numbers the row leaves open
            uint32_t up = pick[0]->word | (rng() & ((pick[0]->word & 0x3C) == 0x3C ? 0x01FFF800u : 0x01FFFFC0u));
            uint32_t lo = pick[1]->word | (pick[1]->special ? 0x80000000 | (rng() & ((pick[1]->word & 0x3C) == 0x3C ? 0x01FFF800u : 0x01FFFFC0u)) : rng() & 0x01FFFFFF);
            if (rng() % 50 == 0)
                up |= NUMBER;
            if (rng() % 2000 == 0)
                lo = rng(), up = rng();
            std::memcpy(&b.code[at], &lo, 4), std::memcpy(&b.code[at + 4], &up, 4);
        }
        for (auto& v : b.mem)
            v = (uint8_t)rng();
        vu::Start(b.m, rng());
        vu::Run(b.m, 20000);
        ran += (uint64_t)b.m.cycles;
        const vu::Vec& zero = b.m.vf[0];
        Check(zero.w[0] == 0 && zero.w[1] == 0 && zero.w[2] == 0 && zero.w[3] == ONE && b.m.vi[0] == 0, "register 0 of a vector unit changed");
        bool fits = true;
        for (uint32_t v : b.m.vi)
            fits &= v <= 0xFFFF;
        Check(fits, "a whole-number register of a vector unit got too big");
    }
    std::printf("vector units: %llu cycles of random programs\n", (unsigned long long)ran);
}
} // namespace

void TestVectorUnits()
{
    Rows();
    FlagsAndTime();
    SideBySide();
    WholeNumbersAndBranches();
    Elementary();
    Anything();
}
