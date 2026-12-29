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

#include "ps2/ee_ops.h"
#include "ps2/vu_built.h"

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

// Corners that tests with friendlier numbers missed.
void Corners()
{
    {   // (1, 2, 3) x (4, 5, 6) = (-3, 6, -3): the second half is subtracted
        Bench b;
        b.m.vf[1] = {.w = {ONE, TWO, 0x40400000, 9}};
        b.m.vf[2] = {.w = {0x40800000, 0x40A00000, 0x40C00000, 9}};
        b.Up(Op("opmula", X | Y | Z, 0, 1, 2)).Up(Op("opmsub", X | Y | Z, 3, 2, 1)).Go();
        Check(b.m.vf[3].w[0] == 0xC0400000 && b.m.vf[3].w[1] == 0x40C00000 && b.m.vf[3].w[2] == 0xC0400000, "vector unit, a cross product");
    }
    {   // small numbers with a sign, big ones without
        Bench b;
        b.m.vi[1] = 10;
        b.Low(Lo("iaddi", 0, 0x1F, 1, 2)).Low(Lo("iaddi", 0, 0x0F, 1, 3)).Low(Li("isubiu", 4, 1, 3) | 0xF << 21).Go();
        Is(b.m.vi[2], 9, "10 + -1");
        Is(b.m.vi[3], 25, "10 + 15");
        Is(b.m.vi[4], 0x8807, "10 - 0x7803");
    }
    {   // loads that count their address: down before, up after
        Bench b;
        b.mem[0x20] = 2, b.mem[0x30] = 3;
        b.m.vi[1] = b.m.vi[2] = 3;
        b.Low(Lo("lqd", X, 0, 1, 4)).Low(Lo("lqi", X, 0, 2, 5)).Go();
        Check(b.m.vf[4].w[0] == 2 && b.m.vi[1] == 2 && b.m.vf[5].w[0] == 3 && b.m.vi[2] == 4, "loads that count their address");
    }
    for (uint32_t bit : {0u, 11u, 12u, 23u}) // all 24 bits of the clip judgements can be asked for
    {
        Bench b;
        b.m.clip = 1u << bit;
        b.Low(Word("fcand") | 1u << bit).Low(Li("iaddiu", 2, 1, 0)).Low(Word("fcand") | (0xFFFFFF & ~(1u << bit))).Go();
        Check(b.m.vi[2] == 1 && b.m.vi[1] == 0, "fcand, bit " + std::to_string(bit));
    }
    const struct
    {
        const char* name;
        bool minus, zero, plus;
    } signs[] = {{"ibltz", true, false, false}, {"ibgtz", false, false, true}, {"iblez", true, true, false}, {"ibgez", false, true, true}};
    for (const auto& t : signs)
        for (int v = -1; v <= 1; v++)
        {
            Bench b;
            b.m.vi[1] = (uint32_t)v & 0xFFFF;
            b.Low(Li(t.name, 0, 1, 2)).Wait(1).Low(Li("iaddiu", 2, 0, 1)).Go();
            Is(b.m.vi[2], (v < 0 ? t.minus : v ? t.plus : t.zero) ? 0 : 1, std::string(t.name) + " of " + std::to_string(v));
        }
    {   // the random numbers' new bit comes from bits 4 and 22, whichever is set alone
        Bench b;
        b.m.vf[1] = {.w = {0x400000, 0x400010, 0x10, 0xFF800005}};
        for (uint32_t n = 0; n < 4; n++)
            b.Low(Lo("rinit", n, 0, 1)).Low(Lo("rnext", X, 0, 0, 2 + n));
        b.Low(Lo("rinit", 0, 0, 1)).Low(Lo("rxor", 3, 0, 1)).Low(Lo("rget", Y, 0, 0, 6)).Go();
        const uint32_t want[4] = {1, 0x20, 0x21, 0xA};
        for (uint32_t n = 0; n < 4; n++)
            Is(b.m.vf[2 + n].w[0], ONE | want[n], "random number " + std::to_string(n));
        Is(b.m.vf[6].w[1], ONE | 0x400005, "a random number mixed with another");
    }
    {   // a branch in another's slot: one pair at the first target, then the second one counts. A call there
        // comes back behind that pair
        Bench b;
        b.Low(Li("b", 0, 0, 3)).Low(Li("bal", 5, 0, 5)); // to 4; from there to 7
        for (uint32_t n = 2; n <= 7; n++)
            b.Low(Li("iaddiu", n + 6, 0, 1));
        b.Go();
        uint32_t ran = 0;
        for (uint32_t n = 2; n <= 7; n++)
            ran |= b.m.vi[n + 6] << n;
        Is(ran, 1 << 4 | 1 << 7, "the pairs that run after a branch in a branch's slot");
        Is(b.m.vi[5], 5, "the way back of a call in a branch's slot");
    }
    for (uint32_t side = 0; side < 2; side++) // a branch waits until a loaded number is there, but only for its own two
    {
        int64_t took[2];
        for (uint32_t k = 0; k < 2; k++)
        {
            Bench b;
            b.Low(Li("ilw", 1 + k, 0, 2) | X << 21).Low(Li("ibne", side ? 1 : 0, side ? 0 : 1, 1)).Wait(1).Go();
            took[k] = b.m.cycles;
        }
        Is((uint32_t)(took[0] - took[1]), 3, "how long a branch waits for a load");
    }
    {   // unit 0 has 4 KB of each memory, and they repeat; a start address counts whole pairs
        Bench b(0);
        b.m.vi[1] = 0x101;
        b.m.vf[1] = vu::All(7);
        b.Low(Li("sq", 1, 1, 1) | XYZW << 21).Go();
        Check(b.mem[0x20] == 7 && b.mem[0x1020] == 0, "unit 0's memory repeats after 4 KB");
        vu::Start(b.m, 0x1045);
        Is(b.m.pc, 0x40, "where a program starts");
        vu::Start(b.m1, 0x1045);
        Is(b.m1.pc, 0x1040, "the same in unit 1");
    }
}

// Unit 0 writes unit 1's registers through its memory: each keeps only the bits it has, and the constant ones
// stay, at every place where they repeat.
void OtherUnit()
{
    Bench b(0);
    b.m.vf[1] = vu::All(~0u);
    b.m.vi[2] = 0x1234;
    for (uint32_t quad = 0; quad < 0x1000; quad++)
    {
        b.m.vi[1] = quad;
        vu::op_iswr(b.m, Lo("iswr", XYZW, 0, 1, 2));
        vu::op_sq(b.m, Li("sq", 1, 1, 0) | XYZW << 21);
        const vu::Vec& zero = b.m1.vf[0];
        if (b.m1.vi[0] || zero.d[0] || zero.w[2] || zero.w[3] != ONE)
            return Check(false, "unit 0 changed a constant register of unit 1 at quadword " + std::to_string(quad));
    }
    Check(b.m1.vi[1] == 0xFFFF && b.m1.vi[15] == 0xFFFF && b.m1.vf[31].w[3] == ~0u, "unit 0 writes unit 1's registers");
    Is(b.m1.status, 0xFFF, "unit 1's status, all ones");
    Is(b.m1.mac, 0xFFFF, "unit 1's MAC flags, all ones");
    Is(b.m1.clip, 0xFFFFFF, "unit 1's clip judgements, all ones");
    Is(b.m1.clip_new, 0xFFFFFF, "and what the next judgement is pushed into");
    Is(b.m1.r, 0x3FFFFFFF, "unit 1's random number, all ones");
}

// --- the main processor's side (runtime/ps2/ee_vu.cpp) ---
struct MainBench : Bench
{
    std::vector<uint8_t> ram = std::vector<uint8_t>(ee::RAM_SIZE);
    ee::State s{};
    int traps = 0;
    MainBench() : Bench(0)
    {
        s.bus.ram = ram.data();
        s.user = this;
        s.trap = [](ee::State& st, ee::Trap, uint32_t) { ((MainBench*)st.user)->traps++; };
        s.vu[0] = &m, s.vu[1] = &m1;
        s.cycles = 1000;
    }
    static uint32_t Move(uint32_t kind, uint32_t rt, uint32_t rd, bool wait = false) { return 0x48000000 | kind << 21 | rt << 16 | rd << 11 | (uint32_t)wait; }
    uint32_t Get(uint32_t reg, bool wait = false) // cfc2
    {
        ee::op_cfc2(s, Move(2, 8, reg, wait));
        return s.r[8].w[0];
    }
    void Set(uint32_t reg, uint32_t v, bool wait = false) // ctc2
    {
        s.r[9].d[0] = v;
        ee::op_ctc2(s, Move(6, 9, reg, wait));
    }
    void Call(uint32_t address) { ee::op_vu0_macro(s, 0x4A000038 | address / 8 << 6); }
    // From 0x80 on: seven pairs, one with the M bit, five more, vi3 = 7, the end. 16 cycles in all.
    void LongProgram()
    {
        at = 0;
        Low(Li("iaddiu", 4, 0, 1)).Pair(nop | END, idle).Wait(1); // (what runs when it is started at 0)
        at = 0x80;
        Low(Lo("move", XYZW, 0, 1, 2)).Wait(6).Pair(nop | 0x20000000, idle).Wait(5).Low(Li("iaddiu", 3, 0, 7));
        Pair(nop | END, idle).Wait(1);
        m.vf[1] = vu::All(5);
    }
};
void MainProcessor()
{
    {   // without the wait bit nobody waits, with it: to the end, or for a write to the next M bit
        MainBench b;
        b.LongProgram();
        b.Call(0x80);
        Check(b.m.running && b.s.cycles == 1000 && b.Get(vu::VPU_STAT) == 1, "a program starts beside the main processor");
        Is(b.Get(3), 0, "a register read without waiting");
        Check(b.s.cycles == 1000, "reading without the wait bit takes time");
        b.Set(6, 1, true);
        Check(b.m.running && b.s.cycles == 1008 && b.m.vi[6] == 1, "a write waits until the M bit: " + std::to_string(b.s.cycles));
        Is(b.Get(3, true), 7, "a register read at the program's end");
        Check(!b.m.running && b.s.cycles == 1016, "how long the main processor waited: " + std::to_string(b.s.cycles));
        Is(b.m.vi[4], 0, "vcallms starts at its own address");
        b.Get(3, true);
        Check(b.s.cycles == 1016 && b.traps == 0, "nothing to wait for");
    }
    {   // the units run on with the main processor's clock; the other two moves wait as well
        MainBench b;
        b.LongProgram();
        b.Set(vu::CMSAR0, 0x10);
        ee::op_vu0_macro(b.s, 0x4A000039); // vcallmsr
        b.s.cycles += 13;
        Is(b.Get(3), 0, "after 13 cycles");
        b.s.cycles += 1;
        Is(b.Get(3), 7, "after 14 cycles");
        b.Call(0x80);
        ee::op_qmtc2(b.s, MainBench::Move(5, 0, 1, true));
        Check(b.m.running && b.m.vf[1].w[0] == 0 && b.m.vf[2].w[0] == 5, "qmtc2 waits until the M bit");
        ee::op_qmfc2(b.s, MainBench::Move(1, 8, 2, true));
        Check(!b.m.running && b.s.r[8].w[3] == 5, "qmfc2 waits until the end");
        b.Call(0x80);
        b.Call(0); // waits for the first
        Check(b.m.vi[3] == 7 && b.m.running && b.Get(4, true) == 1, "a call waits for the program before it");
    }
    {   // what the registers keep
        MainBench b;
        b.m.status = 0x15;
        b.Set(vu::STATUS, ~0u);
        Is(b.m.status, 0xFD5, "only the upper status bits can be written");
        b.Set(vu::CLIP, ~0u);
        Is(b.m.clip, 0xFFFFFF, "the clip judgements");
        b.Set(5, 0x12345678), b.Set(0, 5);
        Check(b.m.vi[5] == 0x5678 && b.m.vi[0] == 0, "whole-number registers of 16 bits");
        for (int n = 0; n < 16; n++)
            b.ram[0x2000 + n] = (uint8_t)(n + 1);
        b.s.r[9].d[0] = 0x2010;
        for (uint32_t reg : {0u, 5u})
            ee::op_lqc2(b.s, 0xD8000000 | 9 << 21 | reg << 16 | 0xFFF0);
        b.s.r[9] = {.w = {8, 8, 8, 8}};
        ee::op_qmtc2(b.s, MainBench::Move(5, 9, 0));
        Check(b.m.vf[0].d[0] == 0 && b.m.vf[0].w[2] == 0 && b.m.vf[0].w[3] == ONE, "vf0 stays as it is");
        Check(b.m.vf[5].w[0] == 0x04030201 && b.m.vf[5].w[3] == 0x100F0E0D, "lqc2 loads four numbers");
        b.s.r[9].d[0] = 0x3000;
        ee::op_sqc2(b.s, 0xF8000000 | 9 << 21 | 5 << 16);
        Check(!std::memcmp(&b.ram[0x3000], &b.ram[0x2000], 16), "sqc2 stores them");
    }
    for (int unit = 0; unit < 2; unit++) // each unit has its own reset and break bits
        for (uint32_t bit : {1u, 2u})
        {
            MainBench b;
            b.LongProgram();
            b.code1 = b.code;
            vu::Start(b.m, 0x80), vu::Start(b.m1, 0x80);
            b.m.main_ahead = b.s.cycles - b.m.cycles, b.m1.main_ahead = b.s.cycles - b.m1.cycles;
            b.Set(vu::FBRST, bit << (unit * 8));
            Check(b.m.running == (unit == 1) && b.m1.running == (unit == 0), "FBRST stops unit " + std::to_string(unit) + " alone");
            Is(b.Get(vu::VPU_STAT), unit ? 1 : 0x100, "which unit runs");
        }
    {   // review #147, 3: a program that the rest of the machine starts meanwhile (as VIF0's MSCAL does) is seen by the next
        // COP2 order, because Ready brings the whole machine up first; before, only the unit was brought up and vi3 read 0
        MainBench b;
        b.LongProgram();
        static bool started;
        started = false;
        b.s.bus.user = &b;
        b.s.bus.catch_up = [](void* user) {
            auto& t = *(MainBench*)user;
            if (!started)
                started = true, vu::StartAt(t.m, 0x80, t.s.cycles);
        };
        Is(b.Get(3, true), 7, "a program started by the machine is waited for");
        Check(started && b.s.cycles == 1016 && !b.m.running, "until its end: " + std::to_string(b.s.cycles));
    }
    {   // rev-ps2c: cfc2 with the wait bit on VPU_STAT; while it waits, the machine (VIF0 behind FLUSHE) starts unit 0 again
        MainBench b;
        b.LongProgram();
        b.Call(0x80);
        static bool again;
        again = false;
        b.s.bus.user = &b;
        b.s.bus.catch_up = [](void* user) {
            auto& t = *(MainBench*)user;
            if (!again && !t.m.running && t.s.cycles >= 1016)
                again = true, vu::StartAt(t.m, 0x80, t.s.cycles);
        };
        const uint32_t first = b.Get(vu::VPU_STAT, true), second = b.Get(vu::VPU_STAT);
        Check(again && b.s.cycles == 1016 && first == second, "rev-ps2c: VPU_STAT after the wait, then again at the same time: " + std::to_string(first) + " " + std::to_string(second));
    }
    {   // rev-ps2c: the same without the wait bit: a program the machine starts is seen by cfc2 20 cycles later
        MainBench b;
        b.LongProgram();
        static bool started2;
        started2 = false;
        b.s.bus.user = &b;
        b.s.bus.catch_up = [](void* user) {
            auto& t = *(MainBench*)user;
            if (!started2)
                started2 = true, vu::StartAt(t.m, 0x80, t.s.cycles);
        };
        b.Get(3);
        b.s.cycles += 20;
        Is(b.Get(3), 7, "rev-ps2c: without the wait bit, 20 cycles later");
    }
    for (const bool alone : {false, true})
    {   // the machine is brought up only when somebody else can do something to the unit, or the unit runs
        MainBench b;
        b.LongProgram();
        static int ups;
        static bool nobody;
        ups = 0, nobody = alone;
        b.s.bus.user = &b;
        b.s.bus.catch_up = [](void*) { ups++; };
        b.s.bus.vu0_alone = [](void*) { return nobody; };
        b.Get(3), b.Get(3);
        const int resting = ups;
        b.Call(0x80), ups = 0;
        b.Get(3);
        Check(resting == (alone ? 0 : 2) && ups > 0, "bringing the machine up: " + std::to_string(resting) + " " + std::to_string(ups));
    }
    {   // a second program for unit 1 waits for the first
        MainBench b;
        b.LongProgram();
        b.code1 = b.code;
        b.Set(vu::CMSAR1, 0x10);
        Check(b.m1.running && b.s.cycles == 1000 && !b.m.running, "CMSAR1 starts unit 1");
        b.Set(vu::CMSAR1, 0);
        Check(b.m1.vi[3] == 7 && b.m1.running && b.m1.vi[4] == 0 && b.s.cycles == 1016,
              "the next start waits for the program before it: " + std::to_string(b.s.cycles));
    }
    for (int unit = 0; unit < 2; unit++) // a program without an end: one trap, then the unit stands still
    {
        MainBench b;
        b.Low(Li("b", 0, 0, 0x7FF)).Wait(1);
        b.code1 = b.code;
        vu::Machine& m = unit ? b.m1 : b.m;
        m.longest = 5000;
        vu::StartAt(m, 0, b.s.cycles);
        const auto wait = [&] { unit ? b.Set(vu::CMSAR1, 0) : (void)b.Get(3, true); };
        wait();
        Check(b.traps == 1 && !m.running && m.problem && b.s.cycles == 6000, "a program that never ends is stopped");
        wait();
        Check(b.traps == 1 && b.s.cycles == 6000, "and costs its time only once");
        b.LongProgram();
        vu::StartAt(b.m, 0x80, b.s.cycles);
        Check(b.Get(3, true) == 7 && b.traps == 1 && !b.m.problem, "the next program runs as usual");
    }
    for (int64_t meanwhile : {0, 100}) // a word that is no instruction, met while waiting or before: told once either way
    {
        MainBench b;
        b.Wait(3).Low(0x7FFFFFFF);
        b.Call(0);
        b.s.cycles += meanwhile;
        (void)b.Get(3, true);
        Check(b.traps == 1 && b.m.problem, "a broken program after " + std::to_string(meanwhile) + " cycles: " + std::to_string(b.traps));
        (void)b.Get(3, true);
        Check(b.traps == 1, "a broken program is told once");
    }
    for (int unit = 0; unit < 2; unit++) // what went wrong before a reset or a break is over: the next program starts, without a trap
        for (uint32_t bit : {1u, 2u})
        {
            MainBench b;
            b.LongProgram();
            b.at = 0;
            b.Low(0x7FFFFFFF);
            b.code1 = b.code;
            vu::Machine& m = unit ? b.m1 : b.m;
            const auto start = [&](uint32_t address) { unit ? b.Set(vu::CMSAR1, address / 8) : b.Call(address); };
            start(0);
            b.s.cycles += 100;
            (void)b.Get(vu::VPU_STAT);
            Check(!m.running && m.problem && b.traps == 0, "a broken program stops");
            b.Set(vu::FBRST, bit << (unit * 8));
            start(0x80);
            Check(m.running && m.pc == 0x80 && b.traps == 0, "a start after a reset, unit " + std::to_string(unit));
        }
    {   // writing program memory: past the end it goes on at the beginning; a start that isn't built is told once for each change
        Bench b(0);
        static std::vector<uint32_t> told;
        told.clear();
        b.m.unbuilt = [](vu::Machine&, uint32_t start) { told.push_back(start); };
        const uint8_t six[6] = {1, 2, 3, 4, 5, 6};
        vu::Upload(b.m, 0xFFC, six, 6);
        Check(b.code[0xFFF] == 4 && b.code[0] == 5 && b.code[1] == 6 && b.code[0x1000] == 0, "program memory written past its end");
        vu::Start(b.m, 8), vu::Start(b.m, 8), vu::Start(b.m, 16), vu::Start(b.m, 8);
        vu::Upload(b.m, 0xFFC, six, 6); // (nothing changes)
        vu::Start(b.m, 8);
        Check(told == std::vector<uint32_t>{8, 16}, "programs that aren't built are told once");
        vu::Upload(b.m, 0, six, 1);
        vu::Start(b.m, 8);
        Check(told.size() == 3, "and again after a change");
    }
    {   // where a jump by a register goes is told once for each place while the same program runs
        Bench b(0);
        static std::vector<uint32_t> told;
        told.clear();
        b.m.jumped = [](vu::Machine&, uint32_t start, uint32_t to) { told.push_back(start), told.push_back(to); };
        const uint32_t nop[2] = {0x8000033C, 0x2FF}, end[2] = {0x8000033C, 0x400002FF}, jump[2] = {0x48000000 | 3 << 11, 0x2FF}, near[2] = {0x40000000 | 5, 0x2FF};
        for (uint32_t at = 0; at < 0x400; at += 8)
            vu::Upload(b.m, at, nop, 8);
        vu::Upload(b.m, 0x10, jump, 8), vu::Upload(b.m, 0x80, near, 8), vu::Upload(b.m, 0xB0, end, 8), vu::Upload(b.m, 0x100, end, 8); // (0x80 goes on at 0xB0)
        for (const uint32_t to : {0x80u, 0x100u, 0x80u})
            b.m.vi[3] = to / 8, vu::Start(b.m, 8), vu::Run(b.m, 1000);
        Check(!b.m.running && told == std::vector<uint32_t>{8, 0x80, 8, 0x100}, "jumps by a register are told once for each place: " + std::to_string(told.size()));
        // The memory changes, somewhere: that may be another program now, though it starts at the same place.
        vu::Upload(b.m, 0x200, end, 8), vu::Start(b.m, 8), vu::Run(b.m, 1000);
        Check(!b.m.running && told == std::vector<uint32_t>{8, 0x80, 8, 0x100, 8, 0x80}, "and again after a change: " + std::to_string(told.size()));
    }
}

// A built program may only run in place of the stepper when the memory holds all of its words, for its own unit, and
// when exactly what it was built for is on its way. Here with one that only notes that it ran.
int noted;
void NoteThatItRan(vu::Machine& m, const vu::Piece&, uint32_t at, int64_t, bool) { noted = (int)at, m.cycles++, m.running = false; }
void WhenBuiltCodeRuns()
{
    const uint32_t first[4] = {1, 2, 3, 4}, second[2] = {5, 6};
    const vu::Stretch stretches[] = {{0x20, 16, first}, {0x100, 8, second}};
    // Moment 0: nothing on its way. 1: something of every kind (from there on the pair at 0x28).
    const vu::Late late[] = {{5, X | W, 3}, {32 + 7, 0, 2}};
    const vu::Moment moments[] = {{0x20, 0, 0, 0, 0, {}, {}, 0, 0, 0, 0}, {0x28, 0, 2, 3, 2, {1, 4}, {vu::SETS_MAC, vu::SETS_CLIP}, 6, 9, 4, 2}};
    const uint16_t entry_at[] = {0, 1};
    const vu::Piece pieces[2] = {{0, 0x20, stretches, 2, moments, 2, entry_at, 4, 2, late, nullptr, nullptr, nullptr, NoteThatItRan},
                                 {1, 0x20, stretches, 2, moments, 2, entry_at, 4, 2, late, nullptr, nullptr, nullptr, NoteThatItRan}};
    const vu::Piece* const list[2][2] = {{&pieces[0], &pieces[1]}, {&pieces[1], &pieces[0]}};
    for (int unit = 0; unit < 2; unit++)
        for (int order = 0; order < 2; order++)
        {
            Bench b(unit);
            const vu::Library library = {list[order], 2}, other = {&list[1 - unit][0], 1};
            b.m.library = &library;
            vu::Upload(b.m, 0x20, first, 16), vu::Upload(b.m, 0x100, second, 8);
            vu::Start(b.m, 0x20);
            Check(b.m.piece == &pieces[unit], "a built program is found for its own unit");
            for (uint32_t at : {0x20u, 0x2Cu, 0x100u, 0x104u}) // one bit of any of its words
            {
                b.code[at] ^= 0x80;
                b.m.found_count = 0;
                vu::Start(b.m, 0x20);
                Check(!b.m.piece, "a built program isn't used when its words changed at " + std::to_string(at));
                b.code[at] ^= 0x80;
            }
            b.m.found_count = 0;
            b.m.library = &other;
            vu::Start(b.m, 0x20);
            Check(!b.m.piece, "a built program isn't used for the other unit");
        }
    const auto ran = [&](uint32_t pc, void (*change)(vu::Machine&)) {
        Bench b;
        b.m.piece = &pieces[1];
        b.m.running = true;
        b.m.pc = pc;
        b.m.cycles = 100;
        b.m.vf_ready[9][1] = 101; // (ready for the next pair: the same as nothing)
        if (pc == 0x28)
        {
            b.m.vf_ready[5][0] = b.m.vf_ready[5][3] = 103, b.m.vi_ready[7] = 102;
            b.m.flags_first = 3, b.m.flags_count = 2; // (the ring goes on at its beginning)
            b.m.flags_coming[3] = {101, 0, 0, 0, vu::SETS_MAC}, b.m.flags_coming[0] = {104, 0, 0, 0, vu::SETS_CLIP};
            b.m.q_coming = b.m.p_coming = true, b.m.q_at = 106, b.m.p_at = 109;
            b.m.old_reg = 4, b.m.old_left = 2;
        }
        change(b.m);
        noted = -1;
        vu::Run(b.m, 1);
        return noted;
    };
    using M = vu::Machine;
    const auto none = [](M&) {};
    Check(ran(0x20, none) == 0 && ran(0x28, none) == 1, "built code runs when what it was built for is on its way");
    Check(ran(0x20, [](M& m) { m.old_left = 1; }) == 0, "an old value that is over before the next pair doesn't count");
    const struct
    {
        const char* what;
        void (*change)(M&);
    } nothing[] = {{"a late lane", [](M& m) { m.vf_ready[3][2] = 102; }}, {"a late whole number", [](M& m) { m.vi_ready[3] = 102; }},
                   {"flags", [](M& m) { m.flags_count = 1, m.flags_coming[0] = {102, 0, 0, 0, vu::SETS_MAC}; }},
                   {"Q", [](M& m) { m.q_coming = true, m.q_at = 102; }}, {"P", [](M& m) { m.p_coming = true, m.p_at = 102; }},
                   {"an old value", [](M& m) { m.old_left = 2; }}, {"a branch", [](M& m) { m.branch = 1; }}, {"the end", [](M& m) { m.ending = 1; }}},
      other[] = {{"a lane later", [](M& m) { m.vf_ready[5][3]++; }}, {"a lane more", [](M& m) { m.vf_ready[5][1] = 103; }},
                 {"another lane", [](M& m) { m.vf_ready[5][3] = 0, m.vf_ready[5][2] = 103; }}, {"another register", [](M& m) { m.vi_ready[7] = 0, m.vi_ready[8] = 102; }},
                 {"a whole number later", [](M& m) { m.vi_ready[7]++; }}, {"flags later", [](M& m) { m.flags_coming[0].at--; }},
                 {"flags of another kind", [](M& m) { m.flags_coming[3].which = vu::SETS_STATUS; }}, {"flags fewer", [](M& m) { m.flags_count = 1; }},
                 {"Q later", [](M& m) { m.q_at++; }}, {"no Q", [](M& m) { m.q_coming = false; }}, {"P later", [](M& m) { m.p_at++; }},
                 {"no P", [](M& m) { m.p_coming = false; }}, {"another old value", [](M& m) { m.old_reg = 5; }}, {"no old value", [](M& m) { m.old_left = 0; }},
                 {"an old value for longer", [](M& m) { m.old_left = 3; }}};
    for (const auto& c : nothing)
        Check(ran(0x20, c.change) == -1, std::string("built code runs though something is on its way: ") + c.what);
    for (const auto& c : other)
        Check(ran(0x28, c.change) == -1, std::string("built code runs though something else is on its way: ") + c.what);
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
    Corners();
    OtherUnit();
    MainProcessor();
    WhenBuiltCodeRuns();
    Elementary();
    Anything();
}
