// SPDX-License-Identifier: GPL-3.0-or-later
// ppu_cases: every PPU instruction of runtime/ps3/ppu, on thousands of inputs each, against a referee.
//
// The same file is built twice. For this machine it runs the instructions as runtime/ps3/ppu/ppu_ops.h
// defines them. For 64-bit PowerPC it lets the processor itself run them; QEMU, a program of its own,
// plays that processor (a POWER8, which has every instruction the PS3 shares with other PowerPCs). Both make the
// same inputs from the same random numbers and boil all results of an instruction down to one number.
// The referee's numbers are kept in ppu_referee.inc, so the usual test needs neither QEMU nor a
// PowerPC compiler:
//   recomparch_ps3_ppu_test                    compare with ppu_referee.inc
//   recomparch_ps3_ppu_test --show NAME N      print case N of an instruction (both builds can)
// tools/ps3_test/make_referee.sh makes ppu_referee.inc anew.
//
// Built with PS3_LIBRARY and runtime/ps3/lv2/lv2_code.cpp (tools/tests/test_ps3_translate.py, LibraryTest), the same inputs through a
// program's code library as players have it (runtime/ps3/ppu/ppu_library.cpp and kit), whose results must be the ones compared above:
//   ppu_cases --words                          the instructions to put into a program, 16 bytes for each: "<word> <name>" on a line
//   ppu_cases --library LIBRARY PROGRAM START  runs them there; START: the first one's address, hexadecimal
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(__powerpc64__)
#include <sys/mman.h>
#define REFEREE 1
#else
#define REFEREE 0
#include "../../runtime/ps3/ppu/ppu_run.h"
#include <chrono>
#ifdef PS3_LIBRARY
#include "../../runtime/ps3/lv2/lv2.h"
#include <fstream>
#include <iterator>
#endif
#endif

namespace
{
// ---------------------------------------------------------------- the instructions
struct Entry
{
    const char* name;
    char form; // see ppu_isa.inc: D d(DS) M(MD) X O(XO) S(XS) A V(VA) v(VX) C(VC)
    uint32_t match;
};
const Entry kEntries[] = {
#define D(n, p) { #n, 'D', uint32_t(p) << 26 },
#define DS(n, p, x) { #n, 'd', uint32_t(p) << 26 | x },
#define MD(n, x) { #n, 'M', 30u << 26 | (x < 8 ? x << 2 : x << 1) },
#define X(n, p, x) { #n, 'X', uint32_t(p) << 26 | x << 1 },
#define XO(n, x) { #n, 'O', 31u << 26 | x << 1 },
#define XS(n, x) { #n, 'S', 31u << 26 | x << 2 },
#define A(n, p, x) { #n, 'A', uint32_t(p) << 26 | x << 1 },
#define VA(n, x) { #n, 'V', 4u << 26 | x },
#define VX(n, x) { #n, 'v', 4u << 26 | x },
#define VC(n, x) { #n, 'C', 4u << 26 | x },
#include "../../runtime/ps3/ppu/ppu_isa.inc"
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
};
bool In(const char* name, const char* list) // list: names with a space before and after each
{
    return std::strstr(list, (" " + std::string(name) + " ").c_str()) != nullptr;
}
// Not for the referee: control flow (the translator's test runs whole programs), the clock, hints and
// barriers, the estimates (QEMU gives exact values, as we do; the Cell gives neither) and the Cell's own
const char* const kSkipped = " bc sc b bclr bcctr tdi twi tw td mftb dcbst dcbf dcbtst dcbt icbi sync eieio isync dst dstst dss"
                             " fres frsqrte vrefp vrsqrtefp vexptefp vlogefp lvlx lvlxl lvrx lvrxl stvlx stvlxl stvrx stvrxl ";

// ---------------------------------------------------------------- inputs, the same on both sides
constexpr uint32_t kData = 0x20000000; // where the test's memory lies
constexpr int kMemory = 512;
struct State
{
    uint64_t r[32], f[32];
    alignas(16) uint8_t v[32][16];
    uint64_t ctr, lr, xer, cr, fpscr;
    alignas(16) uint8_t vscr[16];
    uint8_t memory[kMemory];
};
struct Case
{
    State in, out;
    uint32_t before, word; // `before` runs first (0: nothing)
};

struct Random
{
    uint64_t s;
    uint64_t Next()
    {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s * 0x2545F4914F6CDD1Dull;
    }
    uint32_t Below(uint32_t n) { return uint32_t((Next() >> 32) * n >> 32); }
};
uint64_t RandomWhole(Random& q)
{
    const uint64_t v = q.Next();
    switch (q.Below(8))
    {
    case 0: return 0;
    case 1: return ~0ull;
    case 2: return 1ull << 63;
    case 3: return uint64_t(int64_t(int32_t(v)));
    case 4: return v & 0xFF;
    case 5: return 0xFFFFFFFF80000000ull + (v & 1);
    case 6: return 0x7FFFFFFFFFFFFFFFull - (v & 1);
    default: return v;
    }
}
uint32_t RandomSingle(Random& q)
{
    const uint32_t v = uint32_t(q.Next() >> 32);
    switch (q.Below(10))
    {
    case 0: return v & 0x80000000u;
    case 1: return (v & 0x80000000u) | 0x7F800000u;
    case 2: return v | 0x7F800000u;                     // not a number, quiet or signalling
    case 3: return v & 0x807FFFFFu;                     // too small to be normal
    case 4: return (v & 0x80FFFFFFu) | 0x3F000000u;     // about 1
    case 5: return (v & 0x81FFFFFFu) | 0x4A000000u;     // where fractions end
    case 6: return (v & 0x81F00000u) | 0x3F000000u;     // few bits
    case 7: return (v & 0x81FFFFFFu) | 0x4E000000u;     // about 2^31
    default: return v;
    }
}
uint64_t RandomDouble(Random& q)
{
    const uint64_t v = q.Next(), sign = v & 1ull << 63;
    switch (q.Below(12))
    {
    case 0: return sign;
    case 1: return sign | 0x7FFull << 52;
    case 2: return v | 0x7FFull << 52;
    case 3: return v & 0x800FFFFFFFFFFFFFull;
    case 4: return (v & 0x801FFFFFFFFFFFFFull) | 0x3FE0000000000000ull;
    case 5: return (v & 0x803FFFFFE0000000ull) | 0x3FC0000000000000ull; // a single-precision number about 1
    case 6: return (v & 0x801FFFFFE0000000ull) | 0x3FE0000010000000ull; // halfway between two of them
    case 7: return (v & 0x80F0000000000000ull) | 0x3F00000000000000ull;
    case 8: return (v & 0x803FFFFFFFFFFFFFull) | 0x4180000000000000ull | (v & 7) << 54; // where whole numbers end
    case 9: return sign | (0x380ull - q.Below(28)) << 52 | (v & 0xFFFFFFFFFFFFFull);    // tiny as a single
    default: return v;
    }
}
// general registers a test may use: not the stack (1), nor the two the system keeps (2, 13)
uint32_t AnyReg(Random& q)
{
    static const uint8_t k[] = { 0, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31 };
    return k[q.Below(sizeof k)];
}

void MakeCase(int entry, int number, Case& c)
{
    const Entry& e = kEntries[entry];
    const char* n = e.name;
    std::memset(&c, 0, sizeof c);
    Random q{ 0x9E3779B97F4A7C15ull * uint64_t(entry * 4096 + number + 1) };
    for (int k = 0; k < 4; k++) q.Next();
    const bool vector = e.form == 'V' || e.form == 'v' || e.form == 'C' || In(n, " lvsl lvsr ") || std::strncmp(n, "lv", 2) == 0 || std::strncmp(n, "stv", 3) == 0;
    const bool vector_float = vector && (std::strstr(n, "fp") || std::strncmp(n, "vrfi", 4) == 0 || std::strncmp(n, "vct", 3) == 0);
    for (int k = 0; k < 32; k++)
    {
        c.in.r[k] = RandomWhole(q);
        c.in.f[k] = RandomDouble(q);
        for (int j = 0; j < 4; j++)
        {
            const uint64_t v = q.Next();
            uint32_t w = vector_float ? RandomSingle(q) : q.Below(4) ? uint32_t(v >> 32) : uint32_t(RandomWhole(q));
            for (int b = 0; b < 4; b++) c.in.v[k][4 * j + b] = uint8_t(w >> (24 - 8 * b));
        }
    }
    // comparisons should meet equal parts now and then
    if (vector && q.Below(2))
        for (int k = 0; k < 32; k += 1 + int(q.Below(2)))
        {
            const uint32_t to = 4 * q.Below(3), from = 4 * q.Below(3); // (in this order with every compiler)
            std::memcpy(c.in.v[k] + to, c.in.v[(k + 7) & 31] + from, 4);
        }
    if (e.form == 'C' && q.Below(4) == 0)
        for (int k = 1; k < 32; k++) std::memcpy(c.in.v[k], c.in.v[0], 16);
    c.in.ctr = q.Next();
    c.in.lr = q.Next();
    c.in.xer = (q.Next() & 7) << 29;
    c.in.cr = uint32_t(q.Next());
    c.in.vscr[13] = vector_float ? uint8_t(q.Below(2)) : 0; // the flush bit
    for (uint8_t& b : c.in.memory) b = uint8_t(q.Next() >> 40);

    uint32_t rt = AnyReg(q), ra = AnyReg(q), rb = AnyReg(q), rc = q.Below(32);
    const uint32_t random = uint32_t(q.Next() >> 32), rcbit = random & 1;
    uint32_t w = e.match;
    const auto put = [&](uint32_t t, uint32_t a, uint32_t b) { w |= t << 21 | a << 16 | b << 11; };

    // ---- memory: work out registers so that the address falls into the test's memory
    const bool load = n[0] == 'l', store = n[0] == 's' && n[1] == 't';
    if (load || store || std::strcmp(n, "dcbz") == 0)
    {
        const size_t len = std::strlen(n);
        const bool indexed = e.form == 'X';
        const bool update = n[len - 1] == 'u' || (indexed && len > 2 && n[len - 2] == 'u' && n[len - 1] == 'x');
        const bool string = std::strncmp(n, "lsw", 3) == 0 || std::strncmp(n, "stsw", 4) == 0;
        const bool many = string || In(n, " lmw stmw ");
        const bool reserve = In(n, " lwarx ldarx stwcx stdcx ");
        uint32_t ea = kData + 128 + q.Below(192);
        if (reserve) ea &= ~7u;
        if (many) ea = (ea & ~3u) - 64;
        if (std::strncmp(n, "lf", 2) == 0 || std::strncmp(n, "stf", 3) == 0 || vector) rt = q.Below(32);
        if (many)
        {
            rt = string ? 14 + q.Below(11) : 14 + q.Below(18);
            ra = 3 + q.Below(5);
            rb = 8 + q.Below(5);
        }
        if (update || (!indexed && !many)) do ra = AnyReg(q); while (ra == 0 || (ra == rt && update));
        if (std::strcmp(n, "lswi") == 0 || std::strcmp(n, "stswi") == 0)
        {
            c.in.r[ra] = ea;
            rb = 1 + q.Below(28);
        }
        else if (indexed)
        {
            if (ra == 0) c.in.r[rb] = ea; // (rb may be register 0 as well)
            else if (ra == rb) c.in.r[ra] = ea / 2, ea = ea / 2 * 2;
            else
            {
                c.in.r[rb] = q.Below(2) ? q.Below(4096) : uint64_t(-int64_t(q.Below(4096)));
                c.in.r[ra] = ea - c.in.r[rb];
            }
            c.in.xer |= q.Below(29);
        }
        else
        {
            uint32_t d = random & 0xFFFF;
            if (e.form == 'd') d &= ~3u;
            c.in.r[ra] = uint64_t(ea) - uint64_t(int64_t(int16_t(d)));
            w |= d;
        }
        put(rt, ra, 0);
        if (indexed) w |= rb << 11;
        if (In(n, " stwcx stdcx "))
        {
            w |= 1;
            // first the matching load, now and then none (another size or place: TestReservations)
            const uint32_t kind = q.Below(6);
            const uint32_t target = rt == 31 || ra == 31 || rb == 31 ? (rt == 30 || ra == 30 || rb == 30 ? (rt == 29 || ra == 29 || rb == 29 ? 28 : 29) : 30) : 31;
            if (kind) c.before = 31u << 26 | target << 21 | ra << 16 | rb << 11 | (std::strcmp(n, "stwcx") == 0 ? 20u : 84u) << 1;
        }
        if (std::strcmp(n, "dcbz") == 0) w &= ~(31u << 21);
        c.word = w;
        return;
    }

    // ---- everything else: which fields an instruction has (those it hasn't must stay 0)
    switch (e.form)
    {
    case 'D':
        put(rt, ra, 0);
        if (In(n, " rlwimi rlwinm rlwnm "))
        {
            w |= (std::strcmp(n, "rlwnm") == 0 ? rb : q.Below(32)) << 11 | (random & 0x7FE) | rcbit;
        }
        else w |= random & 0xFFFF;
        if (In(n, " cmpi cmpli ")) w &= ~(2u << 21);
        break;
    case 'M':
        put(rt, ra, w & 16 ? rb : q.Below(32));
        w |= (random & 0x7E0) | rcbit;
        if (!(w & 16)) w |= random & 2;
        break;
    case 'O':
        put(rt, ra, In(n, " neg addze addme subfze subfme ") ? 0 : rb);
        if (std::strncmp(n, "mulh", 4) != 0) w |= random & 0x400;
        w |= rcbit;
        if (In(n, " mulhw mulhwu divw divwu ")) w &= ~1u; // (the upper half is open, and CR0 with it)
        if (std::strncmp(n, "div", 3) == 0)
        {
            const bool word = n[3] == 'w';
            if (rb == ra) c.in.r[ra] |= 1;
            else if (word ? uint32_t(c.in.r[rb]) == 0 : c.in.r[rb] == 0) c.in.r[rb] = 7;
            if (rb != ra && (word ? uint32_t(c.in.r[rb]) == ~0u : c.in.r[rb] == ~0ull)) c.in.r[rb] = uint64_t(-3);
        }
        break;
    case 'S': put(rt, ra, q.Below(32)); w |= (random & 2) | rcbit; break;
    case 'A':
        if (In(n, " fsqrt fsqrts ")) put(rt, 0, rb);
        else if (In(n, " fmul fmuls ")) put(rt, ra, 0), w |= rc << 6;
        else if (In(n, " fadd fadds fsub fsubs fdiv fdivs ")) put(rt, ra, rb);
        else put(rt, ra, rb), w |= rc << 6;
        if (q.Below(4) == 0) c.in.f[rb] = c.in.f[ra] ^ (random & 1 ? 0 : 1ull << 63); // sums that cancel
        else if (e.match >> 26 == 59 && std::strchr("mn", n[1]) && ra != rb && rc != rb && ra != rc && q.Below(2))
        {
            // a * c + b that comes out next to the middle between two single-precision numbers
            const uint64_t one = (q.Next() & 0x801FFFFFFFFFFFFFull) | 0x3FE0000000000000ull, two = (q.Next() & 0x801FFFFFFFFFFFFFull) | 0x3FE0000000000000ull;
            const uint64_t middle = (q.Next() & 0x801FFFFFE0000000ull) | 0x3FF0000010000000ull;
            double x, y, z;
            std::memcpy(&x, &one, 8);
            std::memcpy(&y, &two, 8);
            std::memcpy(&z, &middle, 8);
            const volatile double product = x * y; // (volatile: rounded here, on every machine)
            z -= product;
            c.in.f[ra] = one;
            c.in.f[rc] = two;
            std::memcpy(&c.in.f[rb], &z, 8);
            if (random & 1) c.in.f[rb] ^= 1ull << 63, c.in.f[ra] ^= 1ull << 63;
        }
        break;
    case 'V':
        put(rt, ra, rb);
        w |= std::strcmp(n, "vsldoi") == 0 ? (rc & 15) << 6 : rc << 6;
        break;
    case 'v':
        if (std::strcmp(n, "mfvscr") == 0) put(rt, 0, 0), c.in.vscr[13] = 1, c.in.vscr[15] = uint8_t(random & 1);
        else if (std::strcmp(n, "mtvscr") == 0) put(0, 0, rb);
        else if (std::strncmp(n, "vspltis", 7) == 0) put(rt, rc, 0);
        else if (std::strncmp(n, "vsplt", 5) == 0) put(rt, rc & (n[5] == 'b' ? 15 : n[5] == 'h' ? 7 : 3), rb);
        else if (std::strncmp(n, "vcf", 3) == 0 || std::strncmp(n, "vct", 3) == 0) put(rt, rc, rb);
        else if (std::strncmp(n, "vupk", 4) == 0 || std::strncmp(n, "vrfi", 4) == 0) put(rt, 0, rb);
        else put(rt, ra, rb);
        if (In(n, " vsl vsr ")) // the count has to stand in every byte
            for (int k = 1; k < 16; k++) c.in.v[rb][k] = uint8_t((c.in.v[rb][k] & ~7) | (c.in.v[rb][0] & 7));
        break;
    case 'C': put(rt, ra, rb); w |= random & 0x400; break;
    case 'X':
        if (std::strncmp(n, "cr", 2) == 0) put(random & 31, random >> 5 & 31, random >> 10 & 31);
        else if (std::strcmp(n, "mcrf") == 0) put(random & 28, random >> 5 & 28, 0);
        else if (std::strcmp(n, "mfcr") == 0) put(rt, 0, 0);
        else if (std::strcmp(n, "mtcrf") == 0) w |= rt << 21 | (random & 0xFF) << 12;
        else if (In(n, " mfspr mtspr "))
        {
            static const uint32_t spr[] = { 1, 8, 9 };
            const uint32_t s = spr[q.Below(3)];
            put(rt, s & 31, s >> 5);
            if (s == 1) c.in.r[rt] &= 0xE000007Full;
        }
        else if (In(n, " cmp cmpl ")) put(rt & ~2u, ra, rb);
        else if (In(n, " cntlzw cntlzd extsb extsh extsw ")) put(rt, ra, 0), w |= rcbit;
        else if (std::strcmp(n, "srawi") == 0) put(rt, ra, q.Below(32)), w |= rcbit;
        else if (In(n, " fcmpu fcmpo ")) put(rt & 28, ra, rb), c.in.f[rb] = q.Below(4) ? c.in.f[rb] : c.in.f[ra];
        else if (std::strcmp(n, "mffs") == 0) put(rt, 0, 0);
        else if (std::strcmp(n, "mtfsf") == 0) w |= (random & 1 ? 0xFFu : 1u) << 17 | rb << 11, c.in.f[rb] &= 3;
        else if (std::strcmp(n, "mtfsfi") == 0) put(28, 0, random & 6);
        else if (In(n, " mtfsb0 mtfsb1 ")) put(30 + (random & 1), 0, 0);
        else if (std::strcmp(n, "mcrfs") == 0) put(rt & 28, 28, 0);
        else if (e.match >> 26 == 63) put(rt, 0, rb);
        else put(rt, ra, rb), w |= rcbit;
        if (e.match >> 26 == 63) c.in.fpscr = In(n, " fctiw fctid mffs mtfsf mtfsfi mtfsb0 mtfsb1 mcrfs ") ? random >> 8 & 3 : 0;
        break;
    }
    c.word = w;
}

// ---------------------------------------------------------------- running one
#if REFEREE
// Machine code that loads all registers from a Case, runs the instructions and stores all registers
uint32_t* s_code;
void RunCase(Case& c)
{
    uint32_t* p = s_code;
    const auto emit = [&](uint32_t w) { *p++ = w; };
    const auto d_form = [&](uint32_t op, uint32_t t, uint32_t a, size_t d) { emit(op << 26 | t << 21 | a << 16 | uint32_t(d & 0xFFFF)); };
    const auto x_form = [&](uint32_t t, uint32_t a, uint32_t b, uint32_t x) { emit(31u << 26 | t << 21 | a << 16 | b << 11 | x << 1); };
    const auto li = [&](uint32_t t, size_t v) { d_form(14, t, 0, v); };
    const auto ld = [&](uint32_t t, uint32_t a, size_t d) { d_form(58, t, a, d); };
    const auto std_ = [&](uint32_t t, uint32_t a, size_t d) { d_form(62, t, a, d); };
    const auto spr = [&](uint32_t t, uint32_t s, bool to) { emit(31u << 26 | t << 21 | s << 16 | (to ? 467u : 339u) << 1); };
    const auto usable = [](int n) { return n != 1 && n != 2 && n != 13; };
    const size_t in = offsetof(Case, in), out = offsetof(Case, out);
    // keep what the caller owns, below a new stack frame's start
    spr(0, 8, false);
    std_(0, 1, 16);
    emit(62u << 26 | 1u << 21 | 1u << 16 | (uint32_t(-2048) & 0xFFFC) | 1); // stdu r1,-2048(r1)
    x_form(0, 0, 0, 19); // mfcr r0
    std_(0, 1, 120);
    for (int k = 14; k < 32; k++) std_(uint32_t(k), 1, 128 + 8 * size_t(k));
    for (int k = 14; k < 32; k++) d_form(54, uint32_t(k), 1, 384 + 8 * size_t(k));
    for (int k = 20; k < 32; k++) li(4, 640 + 16 * size_t(k)), x_form(uint32_t(k), 1, 4, 231);
    std_(3, 1, 64);
    // load
    li(4, in + offsetof(State, vscr));
    x_form(0, 3, 4, 103);
    emit(4u << 26 | 1604); // mtvscr v0
    for (int k = 0; k < 32; k++) li(4, in + offsetof(State, v) + 16 * size_t(k)), x_form(uint32_t(k), 3, 4, 103);
    d_form(50, 0, 3, in + offsetof(State, fpscr));
    emit(63u << 26 | 0xFFu << 17 | 711u << 1);
    for (int k = 0; k < 32; k++) d_form(50, uint32_t(k), 3, in + offsetof(State, f) + 8 * size_t(k));
    ld(4, 3, in + offsetof(State, ctr));
    spr(4, 9, true);
    ld(4, 3, in + offsetof(State, lr));
    spr(4, 8, true);
    ld(4, 3, in + offsetof(State, xer));
    spr(4, 1, true);
    ld(4, 3, in + offsetof(State, cr));
    emit(31u << 26 | 4u << 21 | 0xFFu << 12 | 144u << 1);
    for (int k = 0; k < 32; k++)
        if (usable(k) && k != 3) ld(uint32_t(k), 3, in + offsetof(State, r) + 8 * size_t(k));
    ld(3, 3, in + offsetof(State, r) + 24);
    if (c.before) emit(c.before);
    emit(c.word);
    // store
    std_(31, 1, 72);
    ld(31, 1, 64);
    for (int k = 0; k < 31; k++)
        if (usable(k)) std_(uint32_t(k), 31, out + offsetof(State, r) + 8 * size_t(k));
    ld(4, 1, 72);
    std_(4, 31, out + offsetof(State, r) + 8 * 31);
    x_form(4, 0, 0, 19);
    std_(4, 31, out + offsetof(State, cr));
    spr(4, 1, false);
    std_(4, 31, out + offsetof(State, xer));
    spr(4, 9, false);
    std_(4, 31, out + offsetof(State, ctr));
    spr(4, 8, false);
    std_(4, 31, out + offsetof(State, lr));
    for (int k = 0; k < 32; k++) d_form(54, uint32_t(k), 31, out + offsetof(State, f) + 8 * size_t(k));
    emit(63u << 26 | 583u << 1); // mffs f0
    d_form(54, 0, 31, out + offsetof(State, fpscr));
    for (int k = 0; k < 32; k++) li(4, out + offsetof(State, v) + 16 * size_t(k)), x_form(uint32_t(k), 31, 4, 231);
    emit(4u << 26 | 1540); // mfvscr v0
    li(4, out + offsetof(State, vscr));
    x_form(0, 31, 4, 231);
    // back
    for (int k = 20; k < 32; k++) li(4, 640 + 16 * size_t(k)), x_form(uint32_t(k), 1, 4, 103);
    for (int k = 14; k < 32; k++) d_form(50, uint32_t(k), 1, 384 + 8 * size_t(k));
    for (int k = 14; k < 32; k++) ld(uint32_t(k), 1, 128 + 8 * size_t(k));
    ld(0, 1, 120);
    emit(31u << 26 | 0xFFu << 12 | 144u << 1);
    ld(1, 1, 0);
    ld(0, 1, 16);
    spr(0, 8, true);
    emit(0x4E800020); // blr
    __builtin___clear_cache(reinterpret_cast<char*>(s_code), reinterpret_cast<char*>(p));

    std::memcpy(reinterpret_cast<void*>(uintptr_t(kData)), c.in.memory, kMemory);
    const uint64_t descriptor[3] = { uint64_t(s_code), 0, 0 };
    void (*run)(Case*);
    const void* const at = descriptor;
    std::memcpy(&run, &at, sizeof run);
    run(&c);
    std::memcpy(c.out.memory, reinterpret_cast<void*>(uintptr_t(kData)), kMemory);
}
#else
using namespace ps3;
using OpFunction = void (*)(Ppu&, uint32_t);
#define PPU_NONE(n)
template <typename F> constexpr OpFunction Take(F f) { return f; }
// (control flow has no op_ function; a stand-in keeps the lists in step)
[[maybe_unused]] void op_bc(Ppu&, uint32_t) {}
[[maybe_unused]] void op_sc(Ppu&, uint32_t) {}
[[maybe_unused]] void op_b(Ppu&, uint32_t) {}
[[maybe_unused]] void op_bclr(Ppu&, uint32_t) {}
[[maybe_unused]] void op_bcctr(Ppu&, uint32_t) {}
[[maybe_unused]] void op_tdi(Ppu&, uint32_t) {}
[[maybe_unused]] void op_twi(Ppu&, uint32_t) {}
[[maybe_unused]] void op_tw(Ppu&, uint32_t) {}
[[maybe_unused]] void op_td(Ppu&, uint32_t) {}
const OpFunction kFunctions[] = {
#define D(n, p) Take([](Ppu& c, uint32_t i) { op_##n(c, i); }),
#define DS(n, p, x) D(n, p)
#define MD(n, x) D(n, x)
#define X(n, p, x) D(n, p)
#define XO(n, x) D(n, x)
#define XS(n, x) D(n, x)
#define A(n, p, x) D(n, p)
#define VA(n, x) D(n, x)
#define VX(n, x) D(n, x)
#define VC(n, x) D(n, x)
#include "../../runtime/ps3/ppu/ppu_isa.inc"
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
};
int s_entry; // which instruction RunCase runs
void RunCase(Case& c, uint32_t compiled = 0) // compiled: the address of a function that holds just this one
{
    static Ppu s;
    std::memset(static_cast<void*>(&s), 0, sizeof s);
    alignas(16) static uint8_t memory[kMemory];
    std::memcpy(memory, c.in.memory, kMemory);
    s.memory = reinterpret_cast<uint8_t*>(uintptr_t(memory) - kData);
    for (int k = 0; k < 32; k++)
    {
        s.r[k] = c.in.r[k];
        s.f[k].u = c.in.f[k];
        for (int b = 0; b < 16; b++) s.v[k].byte(b) = c.in.v[k][b];
    }
    s.ctr = c.in.ctr;
    s.lr = c.in.lr;
    s.xer_so = c.in.xer >> 31 & 1;
    s.xer_ov = c.in.xer >> 30 & 1;
    s.xer_ca = c.in.xer >> 29 & 1;
    s.xer_count = c.in.xer & 127;
    for (int k = 0; k < 8; k++) s.cr[k] = uint8_t(c.in.cr >> (28 - 4 * k) & 15);
    s.fpscr = uint32_t(c.in.fpscr);
    s.vscr = uint32_t(c.in.vscr[13]) << 16 | c.in.vscr[15];
    if (c.before)
    {
        if ((c.before >> 1 & 1023) == 20) op_lwarx(s, c.before);
        else op_ldarx(s, c.before);
    }
    if (compiled)
    {
        constexpr uint32_t kStop = 0xFFFFFFF0;
        s.budget = 1 << 20;
        s.lr = kStop; // (it returns there; what the instruction reads or writes itself isn't this one: see WordFor)
        Run(s, compiled, kStop);
        s.lr = c.in.lr;
    }
    else kFunctions[s_entry](s, c.word);
    for (int k = 0; k < 32; k++)
    {
        c.out.r[k] = s.r[k];
        c.out.f[k] = s.f[k].u;
        for (int b = 0; b < 16; b++) c.out.v[k][b] = s.v[k].byte(b);
    }
    c.out.ctr = s.ctr;
    c.out.lr = s.lr;
    c.out.xer = uint64_t(s.xer_so) << 31 | uint64_t(s.xer_ov) << 30 | uint64_t(s.xer_ca) << 29 | s.xer_count;
    c.out.cr = ReadCr(s);
    c.out.fpscr = s.fpscr;
    c.out.vscr[13] = uint8_t(s.vscr >> 16);
    c.out.vscr[15] = uint8_t(s.vscr);
    std::memcpy(c.out.memory, memory, kMemory);
}
#endif

// ---------------------------------------------------------------- the results, without what is left open
void Settle(const Entry& e, Case& c)
{
    for (int k : { 1, 2, 13 }) c.out.r[k] = 0;
    const uint32_t t = c.word >> 21 & 31;
    if (In(e.name, " mulhw mulhwu divw divwu ")) c.out.r[t] &= 0xFFFFFFFFu;
    if (In(e.name, " fctiw fctiwz ")) c.out.f[t] &= 0xFFFFFFFFu;
    if (std::strcmp(e.name, "mffs") == 0) c.out.f[t] &= 3;
    // only the rounding mode: the flags calculations leave behind aren't kept (ppu_state.h)
    c.out.fpscr &= 3;
    for (int k = 0; k < 16; k++) c.out.vscr[k] &= k == 13 || k == 15 ? 1 : 0;
}
uint64_t Boil(const Case& c)
{
    uint64_t h = 0xCBF29CE484222325ull;
    const auto add = [&](uint64_t v) {
        h = (h ^ v) * 0x100000001B3ull;
        h ^= h >> 29;
    };
    for (uint64_t v : c.out.r) add(v);
    for (uint64_t v : c.out.f) add(v);
    for (const auto& v : c.out.v)
        for (uint8_t b : v) add(b);
    for (uint64_t v : { c.out.ctr, c.out.lr, c.out.xer, c.out.cr, c.out.fpscr }) add(v);
    for (uint8_t b : c.out.vscr) add(b);
    for (uint8_t b : c.out.memory) add(b);
    return h;
}

constexpr int kCases = 500;
constexpr int kCount = int(sizeof kEntries / sizeof *kEntries);
uint64_t BoilAll(int entry)
{
    static Case c;
    uint64_t h = 0;
    for (int n = 0; n < kCases; n++)
    {
        MakeCase(entry, n, c);
        RunCase(c);
        Settle(kEntries[entry], c);
        h = (h ^ Boil(c)) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 32;
    }
    return h;
}

void Show(int entry, int number)
{
    static Case c;
    MakeCase(entry, number, c);
    RunCase(c);
    Settle(kEntries[entry], c);
    std::printf("%s case %d word %08X before %08X boiled %016llX\n", kEntries[entry].name, number, c.word, c.before, (unsigned long long)Boil(c));
    const auto line = [](const std::string& what, unsigned long long a, unsigned long long b, bool all) {
        if (all || a != b) std::printf("  %-5s %016llX -> %016llX\n", what.c_str(), a, b);
    };
    const uint32_t t = c.word >> 21 & 31, a = c.word >> 16 & 31, b = c.word >> 11 & 31, x = c.word >> 6 & 31;
    for (uint32_t k = 0; k < 32; k++)
    {
        const bool named = k == t || k == a || k == b || k == x;
        if (k != 1 && k != 2 && k != 13) line("r" + std::to_string(k), c.in.r[k], c.out.r[k], named);
        line("f" + std::to_string(k), c.in.f[k], c.out.f[k], named);
        if (named || std::memcmp(c.in.v[k], c.out.v[k], 16))
        {
            std::printf("  v%-4u ", k);
            for (uint8_t y : c.in.v[k]) std::printf("%02X", y);
            std::printf(" -> ");
            for (uint8_t y : c.out.v[k]) std::printf("%02X", y);
            std::printf("\n");
        }
    }
    line("ctr", c.in.ctr, c.out.ctr, false);
    line("lr", c.in.lr, c.out.lr, false);
    line("xer", c.in.xer, c.out.xer, true);
    line("cr", c.in.cr, c.out.cr, true);
    line("fpscr", c.in.fpscr, c.out.fpscr, true);
    line("vscr", c.in.vscr[13] * 256u + c.in.vscr[15], c.out.vscr[13] * 256u + c.out.vscr[15], true);
    for (int k = 0; k < kMemory; k += 8)
        if (std::memcmp(c.in.memory + k, c.out.memory + k, 8))
        {
            std::printf("  mem+%03X ", k);
            for (int y = 0; y < 8; y++) std::printf("%02X", c.in.memory[k + y]);
            std::printf(" -> ");
            for (int y = 0; y < 8; y++) std::printf("%02X", c.out.memory[k + y]);
            std::printf("\n");
        }
}
int Find(const char* name)
{
    for (int k = 0; k < kCount; k++)
        if (std::strcmp(kEntries[k].name, name) == 0) return k;
    std::printf("no instruction called %s\n", name);
    std::exit(2);
}
} // namespace

#if REFEREE
int main(int argc, char** argv)
{
    s_code = static_cast<uint32_t*>(mmap(nullptr, 65536, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    void* const data = mmap(reinterpret_cast<void*>(uintptr_t(kData)), 65536, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (s_code == MAP_FAILED || data == MAP_FAILED) return 2;
    if (argc > 3 && std::strcmp(argv[1], "--show") == 0) return Show(Find(argv[2]), std::atoi(argv[3])), 0;
    if (argc > 2 && std::strcmp(argv[1], "--each") == 0) // one number per case, to find the first that differs
    {
        static Case c;
        const int e = Find(argv[2]);
        for (int n = 0; n < kCases; n++) MakeCase(e, n, c), RunCase(c), Settle(kEntries[e], c), std::printf("%016llX\n", (unsigned long long)Boil(c));
        return 0;
    }
    for (int k = 0; k < kCount; k++)
        if (!In(kEntries[k].name, kSkipped)) std::printf("{ \"%s\", 0x%016llXull },\n", kEntries[k].name, (unsigned long long)BoilAll(k)), std::fflush(stdout);
    return 0;
}
#else
int TestProgramFiles(); // file_test.cpp

namespace
{
struct Expected
{
    const char* name;
    uint64_t boiled;
};
const Expected kExpected[] = {
#include "ppu_referee.inc"
};

int s_failures = 0;
void Check(bool ok, const std::string& what)
{
    if (ok) return;
    s_failures++;
    std::printf("FAIL: %s\n", what.c_str());
}

// What the referee can't answer, worked out by hand
void TestTheRest()
{
    static uint8_t memory[256];
    static Ppu s;
    for (int k = 0; k < 256; k++) memory[k] = uint8_t(k);
    s.memory = memory;
    // an address that isn't a multiple of 16: the two halves together are the 16 bytes from there on
    for (uint32_t at = 32; at < 48; at++)
    {
        s.r[4] = at;
        s.r[5] = at + 16;
        op_lvlx(s, 31u << 26 | 1u << 21 | 4u << 11);
        op_lvrx(s, 31u << 26 | 2u << 21 | 5u << 11);
        op_vor(s, 3u << 21 | 1u << 16 | 2u << 11);
        bool same = true;
        for (int k = 0; k < 16; k++) same = same && s.v[3].byte(k) == at + uint32_t(k);
        Check(same, "lvlx + lvrx at " + std::to_string(at));
        // and stored again somewhere else, touching nothing around it
        static uint8_t other[96];
        std::memset(other, 0xEE, sizeof other);
        s.memory = other;
        op_stvlx(s, 31u << 26 | 3u << 21 | 4u << 11);
        op_stvrx(s, 31u << 26 | 3u << 21 | 5u << 11);
        s.memory = memory;
        same = true;
        for (uint32_t k = 0; k < 96; k++) same = same && other[k] == (k >= at && k < at + 16 ? k : 0xEE);
        Check(same, "stvlx + stvrx at " + std::to_string(at));
    }
    s.f[1].d = 4;
    op_fres(s, 59u << 26 | 2u << 21 | 1u << 11);
    op_frsqrte(s, 63u << 26 | 3u << 21 | 1u << 11);
    Check(s.f[2].d == 0.25 && s.f[3].d == 0.5, "fres, frsqrte");
    for (int k = 0; k < 4; k++) s.v[1].f[k] = 4;
    op_vrefp(s, 2u << 21 | 1u << 11);
    op_vrsqrtefp(s, 3u << 21 | 1u << 11);
    op_vexptefp(s, 4u << 21 | 1u << 11);
    op_vlogefp(s, 5u << 21 | 1u << 11);
    Check(s.v[2].f[0] == 0.25f && s.v[3].f[1] == 0.5f && s.v[4].f[2] == 16 && s.v[5].f[3] == 2, "vrefp, vrsqrtefp, vexptefp, vlogefp");
    const uint64_t t0 = g_timebase();
    op_mftb(s, 31u << 26 | 6u << 21 | 12u << 16 | 8u << 11);
    Check(s.r[6] >= t0 && s.r[6] - t0 < 79800000, "mftb runs with the clock");
    s.ctr = 1;
    Check(!BranchTaken(s, 16u << 21) && s.ctr == 0, "bdnz stops at 0");
    s.cr[0] = kEqual;
    Check(BranchTaken(s, 12u << 21 | 2u << 16) && !BranchTaken(s, 4u << 21 | 2u << 16) && s.ctr == 0, "beq, bne");
    Check(TrapStrikes(1, -1, 5) && !TrapStrikes(8, -1, 5) && TrapStrikes(4, 7, 7), "traps");
    Check(TrapStrikes(2, 1, -1) && !TrapStrikes(2, -1, 1) && !TrapStrikes(1, 1, -1), "traps without a sign");
    // the 32-bit ones look at the lower half only, the 64-bit ones at everything
    s.r[4] = 0x100000005;
    s.r[5] = 5;
    Check(TrapStrikesHere(s, 31u << 26 | 4u << 21 | 4u << 16 | 5u << 11 | 4u << 1) && !TrapStrikesHere(s, 31u << 26 | 4u << 21 | 4u << 16 | 5u << 11 | 68u << 1),
          "tw, td");
    Check(TrapStrikesHere(s, 3u << 26 | 4u << 21 | 4u << 16 | 5) && !TrapStrikesHere(s, 2u << 26 | 4u << 21 | 4u << 16 | 5), "twi, tdi");
    s.ctr = 0x100000001;
    Check(BranchTaken(s, 16u << 21) && s.ctr == 0x100000000, "bdnz counts in 64 bits");

    // dividing where the result is open: it must not stop the PC, and says "overflow" when asked
    const auto divide = [](void (*op)(Ppu&, uint32_t), uint64_t a, uint64_t b) {
        s.r[4] = a;
        s.r[5] = b;
        s.xer_ov = 0;
        op(s, 3u << 21 | 4u << 16 | 5u << 11 | 0x400);
        return s.xer_ov == 1 && s.r[3] == 0;
    };
    Check(divide(op_divw, 0x80000000, ~0ull) && divide(op_divw, 7, 0) && divide(op_divwu, 7, 0), "divw: the smallest number by -1, and by 0");
    Check(divide(op_divd, 1ull << 63, ~0ull) && divide(op_divd, 7, 0) && divide(op_divdu, 7, 0), "divd: the smallest number by -1, and by 0");
    Check(!divide(op_divw, 1, ~0ull) && s.r[3] == 0xFFFFFFFF && !divide(op_divwu, 0x80000000, ~0ull), "divw: 1 by -1, divwu");

    s.fpscr = 0xA0000000;
    op_fadd(s, 63u << 26 | 1u << 21 | 1u << 16 | 1u << 11 | 21u << 1 | 1);
    Check(s.cr[1] == 0xA, "fadd. shows the exception bits in CR1");
    s.fpscr = 0;
    s.r[4] = 0x12345678;
    op_mtspr(s, 31u << 26 | 4u << 21 | 8u << 11 | 467u << 1);
    op_mfspr(s, 31u << 26 | 6u << 21 | 8u << 11 | 339u << 1);
    Check(s.r[6] == 0x12345678, "VRSAVE");

    // the clock: 79,800,000 a second, and its two halves
    using namespace std::chrono;
    const auto ticks = [] { return uint64_t((unsigned __int128)(steady_clock::now().time_since_epoch() / nanoseconds(1)) * 798 / 10000); };
    bool right = true;
    for (int k = 0; k < 1000; k++)
    {
        const uint64_t before = ticks(), now = g_timebase(), after = ticks();
        right = right && now + 1 >= before && now <= after;
    }
    Check(right, "the clock's speed");
    const auto clock = g_timebase;
    g_timebase = [] { return uint64_t(0x0123456789ABCDEF); };
    op_mftb(s, 31u << 26 | 6u << 21 | 12u << 16 | 8u << 11);
    op_mftb(s, 31u << 26 | 7u << 21 | 13u << 16 | 8u << 11);
    Check(s.r[6] == 0x0123456789ABCDEF && s.r[7] == 0x01234567, "mftb, mftbu");
    g_timebase = clock;
}

// lwarx and ldarx with the store that follows: it may only happen where nothing came between
void TestReservations()
{
    alignas(8) static uint8_t memory[64];
    static Ppu s;
    s.memory = memory;
    constexpr uint32_t kLoadW = 31u << 26 | 3u << 21 | 4u << 11 | 20u << 1, kLoadD = 31u << 26 | 3u << 21 | 4u << 11 | 84u << 1;
    constexpr uint32_t kStoreW = 31u << 26 | 5u << 21 | 4u << 11 | 150u << 1 | 1, kStoreD = 31u << 26 | 5u << 21 | 4u << 11 | 214u << 1 | 1;
    const auto stored = [](uint32_t load, uint32_t store, uint32_t load_at, uint32_t store_at, int change = -1, int times = 1) {
        std::memset(memory, 0, sizeof memory);
        s.reserved_size = 0;
        s.r[4] = load_at;
        load == kLoadW ? op_lwarx(s, load) : op_ldarx(s, load);
        if (change >= 0) memory[change] = 1;
        s.r[4] = store_at;
        s.r[5] = times == 1 ? 0x1122334455667788 : 0; // (twice: what is there already, or the second would fail for that alone)
        for (int k = 0; k < times; k++) store == kStoreW ? op_stwcx(s, store) : op_stdcx(s, store);
        const bool there = store == kStoreW ? Load<uint32_t>(s, store_at) == 0x55667788 : Load<uint64_t>(s, store_at) == s.r[5];
        const bool said = s.cr[0] & kEqual;
        if (times == 1) Check(there == said, "a conditional store says what it did");
        return said;
    };
    Check(stored(kLoadW, kStoreW, 8, 8) && stored(kLoadD, kStoreD, 8, 8), "reserved and stored");
    Check(!stored(kLoadW, kStoreW, 8, 16) && !stored(kLoadD, kStoreD, 8, 16), "reserved somewhere else");
    Check(!stored(kLoadD, kStoreW, 8, 8) && !stored(kLoadW, kStoreD, 8, 8), "reserved with another size");
    Check(!stored(kLoadW, kStoreW, 8, 8, 11) && !stored(kLoadD, kStoreD, 8, 8, 15), "somebody else stored there meanwhile");
    Check(!stored(kLoadW, kStoreW, 8, 8, -1, 2) && !stored(kLoadD, kStoreD, 8, 8, -1, 2), "a reservation counts once");
}

// The interpreter's jumps, faults and tables of functions, on a few instructions put together by hand
uint32_t s_fault_at;
void TestRunning()
{
    constexpr uint32_t kCode = 0x1000, kStop = 0xFFFFFFF0;
    static uint8_t memory[0x2000];
    static Ppu s;
    s.memory = memory;
    const auto run = [&](std::initializer_list<uint32_t> code) {
        uint32_t at = kCode;
        for (uint32_t w : code) Store<uint32_t>(s, at, w), at += 4;
        Run(s, kCode, kStop);
    };
    constexpr uint32_t kBlr = 0x4E800020, kLrToR0 = 0x7C0802A6, kR0ToLr = 0x7C0803A6;
    run({ kLrToR0, 0x60000003, kR0ToLr, kBlr }); // ori r0,r0,3: the last two bits of a return address don't count
    Check(s.next == kStop, "a return address whose last two bits are set");
    s.cr[0] = kEqual;
    run({ kLrToR0, 0x40820009, 0x7C8802A6, kR0ToLr, kBlr }); // bnel, not taken; mflr r4
    Check(s.r[4] == kCode + 8, "a call that isn't taken sets the link register too");
    const auto fault = g_ppu_fault;
    g_ppu_fault = [](Ppu&, uint32_t at, PpuFault) { s_fault_at = at; };
    run({ 0x60000000, 0, kBlr });
    Check(s_fault_at == kCode + 4, "the place of what isn't an instruction");
    g_ppu_fault = fault;

    // three sets of functions, one after the other: side by side, far apart, and into the middle of the first
    const PpuFunction one = [](Ppu& c) { c.next = 1; }, two = [](Ppu& c) { c.next = 2; };
    const PpuFunctionEntry first[] = { { 0x20000, one }, { 0x20010, one } }, second[] = { { 0xF0000000, two }, { 0xFFFFFFFC, two } }, third[] = { { 0x20008, two } };
    AddPpuFunctions(first, 2);
    AddPpuFunctions(second, 2);
    AddPpuFunctions(third, 1);
    AddPpuFunctions(nullptr, 0);
    Check(FindPpuFunction(0x20000) == one && FindPpuFunction(0x20010) == one && FindPpuFunction(0x20008) == two, "functions added later leave the others");
    Check(FindPpuFunction(0xF0000000) == two && FindPpuFunction(0xFFFFFFFC) == two, "functions at the other end of memory");
    Check(!FindPpuFunction(0x20004) && !FindPpuFunction(0x1FFFC) && !FindPpuFunction(0x20014) && !FindPpuFunction(0x80000000) && !FindPpuFunction(0), "and none between");
}
#ifdef PS3_LIBRARY
// Which words stand for an instruction in the program: those of its first cases. Loads and stores get more of them, because each only
// fits the addresses of its own case. 0: none (one that moves the link register: the function couldn't return)
bool OnlyItsOwn(const Entry& e) { return e.name[0] == 'l' || std::strncmp(e.name, "st", 2) == 0 || std::strcmp(e.name, "dcbz") == 0; }
int WordsOf(const Entry& e) { return OnlyItsOwn(e) ? 24 : 6; }
uint32_t WordFor(int entry, int n)
{
    static Case c;
    MakeCase(entry, n, c);
    return In(kEntries[entry].name, " mfspr mtspr ") && (c.word >> 16 & 31) == 8 ? 0 : c.word;
}
template <typename Work> void EachWord(Work work)
{
    // (of those the referee can't answer, the ones that calculate or load and store)
    const char* const more = " fres frsqrte vrefp vrsqrtefp vexptefp vlogefp lvlx lvlxl lvrx lvrxl stvlx stvlxl stvrx stvrxl ";
    for (int entry = 0; entry < kCount; entry++)
        for (int n = 0; n < WordsOf(kEntries[entry]) && (!In(kEntries[entry].name, kSkipped) || In(kEntries[entry].name, more)); n++)
            if (const uint32_t w = WordFor(entry, n)) work(entry, n, w);
}
int TestLibrary(const char* library, const char* program, uint32_t at)
{
    std::ifstream f(program, std::ios::binary);
    const std::vector<uint8_t> file((std::istreambuf_iterator<char>(f)), {});
    std::string why;
    if (!lv2::LoadCode(library, file, why)) return std::printf("FAIL: %s\n", why.c_str()), 1;
    int words = 0, runs = 0;
    EachWord([&](int entry, int own, uint32_t w) {
        const Entry& e = kEntries[entry];
        static Case one, two;
        s_entry = entry;
        Check(FindPpuFunction(at), std::string(e.name) + " is not in the library");
        for (int n = OnlyItsOwn(e) ? own : 0; n < (OnlyItsOwn(e) ? own + 1 : 200) && FindPpuFunction(at); n++, runs++)
        {
            MakeCase(entry, n, one);
            one.word = w;
            two = one;
            RunCase(one), RunCase(two, at);
            if (std::memcmp(&one.out, &two.out, sizeof one.out) == 0) continue;
            Check(false, std::string(e.name) + " " + std::to_string(own) + " differs in the library, input " + std::to_string(n));
            break;
        }
        at += 16, words++;
    });
    Check(g_ppu_interpreted.load() == 0, "all of it ran in the library");
    std::printf("PPU library: %d instructions, %d runs; %d failed\n", words, runs, s_failures);
    return s_failures ? 1 : 0;
}
#endif
} // namespace

int main(int argc, char** argv)
{
#ifdef PS3_LIBRARY
    if (argc > 1 && std::strcmp(argv[1], "--words") == 0)
        return EachWord([](int entry, int, uint32_t w) { std::printf("%08X %s\n", w, kEntries[entry].name); }), 0;
    if (argc > 4 && std::strcmp(argv[1], "--library") == 0) return TestLibrary(argv[2], argv[3], uint32_t(std::strtoul(argv[4], nullptr, 16)));
#endif
    if (argc > 3 && std::strcmp(argv[1], "--show") == 0)
    {
        s_entry = Find(argv[2]);
        Show(s_entry, std::atoi(argv[3]));
        return 0;
    }
    if (argc > 2 && std::strcmp(argv[1], "--each") == 0)
    {
        static Case c;
        s_entry = Find(argv[2]);
        for (int n = 0; n < kCases; n++) MakeCase(s_entry, n, c), RunCase(c), Settle(kEntries[s_entry], c), std::printf("%016llX\n", (unsigned long long)Boil(c));
        return 0;
    }
    int compared = 0;
    for (const Expected& e : kExpected)
    {
        s_entry = Find(e.name);
        compared++;
        Check(BoilAll(s_entry) == e.boiled, std::string(e.name) + " differs from the referee");
    }
    int skipped = 0;
    for (const Entry& e : kEntries) skipped += In(e.name, kSkipped);
    Check(compared + skipped == kCount, "every instruction is either compared or on the list of those that can't be");
    TestTheRest();
    TestReservations();
    TestRunning();
    s_failures += TestProgramFiles();
    std::printf("PPU: %d instructions, %d compared with the referee on %d inputs each, %d not; %d failed\n", kCount, compared, kCases, skipped, s_failures);
    return s_failures ? 1 : 0;
}
#endif
